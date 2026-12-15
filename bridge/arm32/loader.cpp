/* Starts Android's arm32 linker and libc in the window as the kernel would: the helper program and the linker mapped, argv, environment and
 * auxv on the stack. The helper hands back dlopen, dlsym and malloc and parks; its CPU then only makes guest threads for host threads. */
#include "guest.h"

#include <elf.h>
#include <fcntl.h>
#include <mutex>
#include <sys/mman.h>
#include <sys/stat.h>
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

bool start(const std::string& libs, const std::string& program, std::string& error, const std::string& appLibs)
{
    std::lock_guard<std::mutex> g(mainLock);
    if (fDlopen) return true;
    memoryInit();
    libraryDir = libs;
    programPath = program;
    Image exe, linker;
    if (!loadElf(program, exe, error) || !loadElf(libs + "/linker", linker, error)) return false;
    constexpr u32 kStack = 8 << 20;
    u32 stack = (u32)map(0, kStack, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0), sp = stack + kStack - 64;
    auto push = [&](const std::string& s) { sp -= (u32)s.size() + 1; memcpy(host(sp), s.c_str(), s.size() + 1); return sp; };
    u32 name = push(program), path = push("LD_LIBRARY_PATH=" + (appLibs.empty() ? "" : appLibs + ":") + libs), platform = push("v8l");
    sp = (sp - 16) & ~15u;
    u32 random = sp;
    if (getentropy(host(random), 16) != 0) { error = "no random bytes"; return false; }
    constexpr u32 kHwcap = 2 | 4 | 16 | 64 | 128 | 1 << 12 | 1 << 13 | 1 << 15 | 1 << 16 | 1 << 17 | 1 << 18;  // half thumb fastmult vfp edsp neon vfpv3 tls vfpv4 idiva idivt
    std::vector<u32> v = {1, name, 0, path, 0,
        AT_PHDR, exe.phdr, AT_PHENT, sizeof(Elf32_Phdr), AT_PHNUM, exe.phnum, AT_PAGESZ, 4096, AT_BASE, linker.bias, AT_ENTRY, exe.entry, AT_UID, getuid(), AT_EUID, geteuid(),
        AT_GID, getgid(), AT_EGID, getegid(), AT_SECURE, 0, AT_RANDOM, random, AT_HWCAP, kHwcap, AT_HWCAP2, 0, AT_CLKTCK, 100, AT_PLATFORM, platform, AT_EXECFN, name, AT_NULL, 0};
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
