/* The host functions behind the guest's NDK libraries (libEGL, libGLES*, liblog, libandroid, libjnigraphics): where the host's are found, and those
 * of libandroid and libjnigraphics that hand out memory, which the guest gets as a copy. */
#include "ndk.h"

#include <atomic>
#include <cstdio>
#include <dlfcn.h>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>

namespace arm32 {
#include "ndk_index.inc"
using P = void*;
#define SPECIAL(name) void special_##name(Cpu& c)

u32 text(const char* s)
{
    static std::mutex lock;
    static std::unordered_map<std::string, u32> known;
    if (!s) return 0;
    { std::lock_guard<std::mutex> g(lock); auto i = known.find(s); if (i != known.end()) return i->second; }
    u32 p = guestAlloc((u32)strlen(s) + 1);
    strcpy(host<char>(p), s);
    std::lock_guard<std::mutex> g(lock);
    return known.try_emplace(s, p).first->second;
}

void missing(Cpu& c, u32 index, int answer)
{
    static std::mutex lock;
    static std::set<u32> said;
    std::lock_guard<std::mutex> g(lock);
    if (said.insert(index).second) fprintf(stderr, "arm32: %s: not here\n", ndkCalls[index].name);
    c.r(0) = (u32)answer;
}
template <u32 I, int Answer> static void unsupported(Cpu& c) { missing(c, I, Answer); }

// Android's libraries through bionic_translation in an apklayer process; without it (bridge/arm32/test) the desktop's own EGL and GLES
static void* findHost(const char* name)
{
    static auto open = (void* (*)(const char*, int))dlsym(RTLD_DEFAULT, "bionic_dlopen");
    static auto sym = (void* (*)(void*, const char*))dlsym(RTLD_DEFAULT, "bionic_dlsym");
    static const std::vector<void*> libs = [] {
        std::vector<void*> v;
        const char* const android[] = {"libEGL.so", "libGLESv3.so", "libGLESv2.so", "libGLESv1_CM.so", "liblog.so", "libandroid.so", "libjnigraphics.so", "libaaudio.so", "libOpenSLES.so", "libvulkan.so", "libmediandk.so", "libcamera2ndk.so"};
        const char* const desktop[] = {"libEGL.so.1", "libGLESv2.so.2", "libGLESv1_CM.so.1", "libvulkan.so.1"};
        if (open && sym) { for (const char* n : android) if (void* h = open(n, 2 /* RTLD_NOW */)) v.push_back(h); else fprintf(stderr, "arm32: the host has no %s\n", n); }
        else for (const char* n : desktop) if (void* h = dlopen(n, RTLD_NOW)) v.push_back(h);
        return v;
    }();
    for (void* h : libs) if (void* f = open && sym ? sym(h, name) : dlsym(h, name)) return f;
    if (strncmp(name, "gl", 2) && strncmp(name, "egl", 3)) return nullptr;
    static auto proc = libs.empty() ? nullptr : (void* (*)(const char*))(open && sym ? sym(libs[0], "eglGetProcAddress") : dlsym(libs[0], "eglGetProcAddress"));
    return proc ? proc(name) : nullptr;
}
void* hostSymbol(const char* name) { return findHost(name); }
static std::atomic<void*> found[4096];
void* ndkHost(u32 i)
{
    void* f = found[i].load(std::memory_order_acquire);
    if (!f) { f = findHost(ndkCalls[i].name); found[i].store(f ? f : (void*)1, std::memory_order_release); }
    return f == (void*)1 ? nullptr : f;
}

u32 ndkAddress(const char* name)
{
    static std::mutex lock;
    static std::unordered_map<std::string, u32> made;
    static const auto index = [] { std::unordered_map<std::string, u32> m; for (u32 i = 0; i < ndkCount; i++) m[ndkCalls[i].name] = i; return m; }();
    auto i = index.find(name);
    if (i == index.end() || !ndkHost(i->second)) return 0;
    std::lock_guard<std::mutex> g(lock);
    u32& a = made[name];
    if (!a) a = ndkStub(i->second);
    return a;
}

// --- libandroid: an asset's buffer, and offsets that are 32-bit in the guest
static std::mutex lock;
static std::unordered_map<void*, u32> buffers;  // asset -> its copy
SPECIAL(AAsset_getBuffer)
{
    auto a = valueOf<P>(c.r(0));
    { std::lock_guard<std::mutex> g(lock); auto i = buffers.find(a); if (i != buffers.end()) { c.r(0) = i->second; return; } }
    void *f = ndkHost(i_AAsset_getBuffer), *p = f ? ((P(*)(P))f)(a) : nullptr;
    if (!p) { c.r(0) = 0; return; }
    u32 n = (u32)((long (*)(P))ndkHost(i_AAsset_getLength))(a), g = guestAlloc(n + 1);
    memcpy(host(g), p, n);
    std::lock_guard<std::mutex> l(lock);
    buffers[a] = c.r(0) = g;
}
SPECIAL(AAsset_close)
{
    auto a = valueOf<P>(c.r(0));
    u32 p = 0;
    { std::lock_guard<std::mutex> g(lock); auto i = buffers.find(a); if (i != buffers.end()) p = i->second, buffers.erase(i); }
    guestFree(p);
    if (void* f = ndkHost(i_AAsset_close)) ((void (*)(P))f)(a);
}
SPECIAL(AAsset_openFileDescriptor)
{
    long start = 0, length = 0;
    void* f = ndkHost(i_AAsset_openFileDescriptor);
    s32 fd = f ? ((s32(*)(P, long*, long*))f)(valueOf<P>(c.r(0)), &start, &length) : -1;
    if (fd >= 0) { store<s32>(c.r(1), (s32)start); store<s32>(c.r(2), (s32)length); }
    c.r(0) = (u32)fd;
}

// --- libjnigraphics: the pixels as a copy between lock and unlock
struct Info { u32 width, height, stride; s32 format; u32 flags; };
struct Pixels { void* host; u32 guest, size; };
static thread_local std::vector<Pixels> locked;  // shortcut: locks nest on one thread
SPECIAL(AndroidBitmap_lockPixels)
{
    auto b = valueOf<jobject>(c.r(1));
    u32 out = c.r(2);
    Info i{};
    void *p = nullptr, *f = ndkHost(i_AndroidBitmap_lockPixels), *g = ndkHost(i_AndroidBitmap_getInfo);
    s32 r = f && g ? ((s32(*)(P, jobject, Info*))g)(env(), b, &i) : -1;
    if (!r) r = ((s32(*)(P, jobject, void**))f)(env(), b, &p);
    if (!r) { u32 n = i.stride * i.height, m = guestAlloc(n + 1); memcpy(host(m), p, n); locked.push_back({p, m, n}); if (out) store<u32>(out, m); }
    c.r(0) = (u32)r;
}
SPECIAL(AndroidBitmap_unlockPixels)
{
    auto b = valueOf<jobject>(c.r(1));
    if (!locked.empty()) { Pixels p = locked.back(); locked.pop_back(); memcpy(p.host, host(p.guest), p.size); guestFree(p.guest); }
    void* f = ndkHost(i_AndroidBitmap_unlockPixels);
    c.r(0) = f ? (u32)((s32(*)(P, jobject))f)(env(), b) : (u32)-1;
}

#include "ndk_special.inc"
#include "ndk_gen.inc"
}  // namespace arm32
