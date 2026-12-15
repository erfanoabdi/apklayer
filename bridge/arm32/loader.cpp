/* Starts Android's arm32 linker and libc in the window as the kernel would: the helper program and the linker mapped, argv, environment and
 * auxv on the stack. The helper hands back dlopen, dlsym and malloc and parks; its CPU then only makes guest threads for host threads. */
#include "guest.h"

#include <elf.h>
#include <fcntl.h>
#include <mutex>
#include <sys/mman.h>
#include <sys/stat.h>
#include <dlfcn.h>
#include <unistd.h>

namespace arm32 {
std::string libraryDir, programPath;
thread_local std::unique_ptr<Cpu>* adopting;
static Cpu* mainCpu;  // lives as long as the process
static std::mutex mainLock;
static u32 fDlopen, fDlsym, fDlerror, fMalloc, fSpawn;
u32 guestFreeFn;

std::string guestPath(const char* p)
{
    std::string s = p;
    if (s == "/proc/self/exe") return programPath;
    for (const char* d : {"/system/lib/", "/apex/com.android.runtime/lib/bionic/", "/system/bin/"})
        if (s.rfind(d, 0) == 0) return libraryDir + "/" + s.substr(strlen(d));
    // apklayer's view of Android's other paths (paths.c: /system/fonts, /data/user/0/<package>, what an app must not see), as for arm64 apps; absent in test/run.sh
    static const auto view = (bool (*)(char**))dlsym(RTLD_DEFAULT, "apklayer_guest_path_overrides");
    char* q = s.data();
    if (view && s[0] == '/' && view(&q)) { std::string mapped = q; free(q); return mapped; }
    return s;
}

struct Image { u32 bias = 0, entry = 0, phdr = 0, phnum = 0; };
static bool loadElf(const std::string& path, Image& im, std::string& error)
{
    int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    Elf32_Ehdr h;
    if (fd < 0 || pread(fd, &h, sizeof h, 0) != sizeof h || memcmp(h.e_ident, ELFMAG, 4) || h.e_machine != EM_ARM) { error = path + ": not an arm32 ELF file"; if (fd >= 0) close(fd); return false; }
    std::vector<Elf32_Phdr> ph(h.e_phnum);
    bool ok = pread(fd, ph.data(), ph.size() * sizeof ph[0], h.e_phoff) == (ssize_t)(ph.size() * sizeof ph[0]);
    u32 top = 0;
    for (auto& p : ph) if (p.p_type == PT_LOAD) top = std::max(top, p.p_vaddr + p.p_memsz);
    s64 at = map(0, top, 0, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    ok = ok && at > 0;
    im = {(u32)at, (u32)at + h.e_entry, (u32)at + h.e_phoff, h.e_phnum};
    for (auto& p : ph) {
        if (!ok || p.p_type != PT_LOAD) continue;
        int prot = (p.p_flags & PF_R ? PROT_READ : 0) | (p.p_flags & PF_W ? PROT_WRITE : 0) | (p.p_flags & PF_X ? PROT_EXEC : 0);
        u32 start = p.p_vaddr & ~4095u, file = p.p_vaddr + p.p_filesz, end = (p.p_vaddr + p.p_memsz + 4095) & ~4095u, mid = (file + 4095) & ~4095u;
        if (p.p_filesz) ok = map(im.bias + start, file - start, prot, MAP_PRIVATE | MAP_FIXED, fd, p.p_offset & ~4095u) >= 0;
        if (ok && end > mid) ok = map(im.bias + mid, end - mid, prot, MAP_PRIVATE | MAP_FIXED | MAP_ANONYMOUS, -1, 0) >= 0;
        if (ok && p.p_memsz > p.p_filesz && mid > file && (prot & PROT_WRITE)) memset(host(im.bias + file), 0, mid - file);
    }
    close(fd);
    if (!ok) error = path + ": cannot be mapped";
    return ok;
}

// the page of helper routines arm kernels map at 0xffff0000 (Documentation/arch/arm/kernel_user_helpers.rst), which code built for ARMv6 and older cores
// jumps to (Flutter's engine): from 0xffff0f60 compare-and-swap of 64 bits, barrier (0fa0), compare-and-swap (0fc0), thread pointer (0fe0), version 5 (0ffc)
static bool kernelHelpers()
{
    static const u32 code[] = {
        0xe92d00f0, 0xe1c040d0, 0xe1c160d0, 0xf57ff05b, 0xe1b20f9f, 0xe0303004, 0x00313005, 0x01a23f96, 0x03330001, 0x0afffff9,
        0xf57ff05b, 0xe2730000, 0xe8bd00f0, 0xe12fff1e, 0xe320f000, 0xe320f000, 0xf57ff05b, 0xe12fff1e, 0x00000000, 0x00000000,
        0x00000000, 0x00000000, 0x00000000, 0x00000000, 0xf57ff05b, 0xe1923f9f, 0xe0533000, 0x01823f91, 0x03330001, 0x0afffffa,
        0xe2730000, 0xeaffffef, 0xee1d0f70, 0xe12fff1e, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000005};
    if (map(0xffff0000u, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) < 0) return false;
    memcpy(host(0xffff1000u - sizeof code), code, sizeof code);
    return protect(0xffff0000u, 4096, PROT_READ | PROT_EXEC) == 0;
}

bool start(const std::string& libs, const std::string& program, std::string& error, const std::string& appLibs)
{
    std::lock_guard<std::mutex> g(mainLock);
    if (fDlopen) return true;
    memoryInit();
    libraryDir = libs;
    programPath = program;
    Image exe, linker;
    if (!kernelHelpers()) { error = "no room for the kernel's helper page"; return false; }
    if (!loadElf(program, exe, error) || !loadElf(libs + "/linker", linker, error)) return false;
    constexpr u32 kStack = 8 << 20;
    u32 stack = (u32)map(0, kStack, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0), sp = stack + kStack - 64;
    auto push = [&](const std::string& s) { sp -= (u32)s.size() + 1; memcpy(host(sp), s.c_str(), s.size() + 1); return sp; };
    u32 name = push(program), path = push("LD_LIBRARY_PATH=" + (appLibs.empty() ? "" : appLibs + ":") + libs), platform = push("v8l");
    // Android's own variables with a device's values (init.environ.rc): Skia finds the fonts through ANDROID_ROOT; guestPath maps the paths. The host's stay out
    std::vector<u32> v = {1, name, 0, path};
    for (const char* e : {"ANDROID_ROOT=/system", "ANDROID_DATA=/data", "ANDROID_STORAGE=/storage", "ANDROID_ASSETS=/system/app", "EXTERNAL_STORAGE=/sdcard", "ANDROID_ART_ROOT=/apex/com.android.art",
                          "ANDROID_I18N_ROOT=/apex/com.android.i18n", "ANDROID_TZDATA_ROOT=/apex/com.android.tzdata", "PATH=/system/bin"}) v.push_back(push(e));
    sp = (sp - 16) & ~15u;
    u32 random = sp;
    if (getentropy(host(random), 16) != 0) { error = "no random bytes"; return false; }
    constexpr u32 kHwcap = 2 | 4 | 16 | 64 | 128 | 1 << 12 | 1 << 13 | 1 << 15 | 1 << 16 | 1 << 17 | 1 << 18;  // half thumb fastmult vfp edsp neon vfpv3 tls vfpv4 idiva idivt
    v.insert(v.end(), {0,
        AT_PHDR, exe.phdr, AT_PHENT, sizeof(Elf32_Phdr), AT_PHNUM, exe.phnum, AT_PAGESZ, 4096, AT_BASE, linker.bias, AT_ENTRY, exe.entry, AT_UID, getuid(), AT_EUID, geteuid(),
        AT_GID, getgid(), AT_EGID, getegid(), AT_SECURE, 0, AT_RANDOM, random, AT_HWCAP, kHwcap, AT_HWCAP2, 0, AT_CLKTCK, 100, AT_PLATFORM, platform, AT_EXECFN, name, AT_NULL, 0});
    sp = (sp - (u32)v.size() * 4) & ~15u;
    memcpy(host(sp), v.data(), v.size() * 4);
    mainCpu = new Cpu;
    mainCpu->r(13) = sp;
    mainCpu->setPc(linker.entry);
    mainCpu->run();
    if (!mainCpu->parked) { error = "the guest program ended early"; return false; }
    u32 t = mainCpu->r(0);
    fDlsym = load<u32>(t + 4); fDlerror = load<u32>(t + 8); fMalloc = load<u32>(t + 12); guestFreeFn = load<u32>(t + 16); fSpawn = load<u32>(t + 20);
    fDlopen = load<u32>(t);
    makeSpare();
    return true;
}

std::unique_ptr<Cpu> adopt()
{
    std::unique_ptr<Cpu> c;
    {
        std::lock_guard<std::mutex> g(mainLock);
        adopting = &c;
        u32 r = (u32)mainCpu->call(fSpawn, {});
        adopting = nullptr;
        if (r || !c) { fprintf(stderr, "arm32: no guest thread (%u)\n", r); abort(); }
    }
    c->run();  // to its park
    return c;
}

u32 guestAlloc(u32 size) { return (u32)current().call(fMalloc, {size}); }
u32 guestOpen(const char* path, std::string& error)
{
    u32 p = guestAlloc((u32)strlen(path) + 1);
    strcpy(host<char>(p), path);
    u32 h = (u32)current().call(fDlopen, {p, 2 /* RTLD_NOW */});
    if (!h) { u32 e = (u32)current().call(fDlerror, {}); error = e ? host<char>(e) : "dlopen failed"; }
    return h;
}
u32 guestSymbol(u32 handle, const char* name)
{
    u32 p = guestAlloc((u32)strlen(name) + 1);
    strcpy(host<char>(p), name);
    return (u32)current().call(fDlsym, {handle, p});
}
}  // namespace arm32
