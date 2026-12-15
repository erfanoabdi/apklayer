/* The guest's address space: a 4 GB window reserved once, a page table of what the guest mapped in it. */
#include "guest.h"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <sys/mman.h>
#include <unistd.h>

namespace arm32 {
u8* base;
static std::vector<u8> pages;
static std::recursive_mutex lock;
constexpr u32 kPage = 4096, kLow = 0x10000 / kPage, kHigh = 0xff000000u / kPage;
static u32 pageUp(u64 n) { return (u32)((n + kPage - 1) / kPage); }
static int hostProt(int p) { return (p & (kRead | kExec) ? PROT_READ : 0) | (p & kWrite ? PROT_READ | PROT_WRITE : 0); }  // guest code is data here

void memoryInit()
{
    if (base) return;
    // 64 KB past the end: an access at the top that runs over stays in the window
    void* p = mmap(nullptr, (1ull << 32) + 0x10000, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (p == MAP_FAILED) abort();
    base = (u8*)p;
    pages.assign(1u << 20, 0);
}

bool allowed(u32 a, u32 size, int prot)
{
    for (u64 p = a / kPage; p <= ((u64)a + size - 1) / kPage; p++)
        if (p >= pages.size() || !(pages[p] & kMapped) || (pages[p] & prot) != prot) return false;
    return true;
}

static void mark(u32 page, u32 n, int v) { std::memset(&pages[page], v, n); }

struct FileMap { u32 at, size; u64 offset; std::string path; };
static std::vector<FileMap> files;
static void noteFile(u32 at, u32 size, int fd, u64 offset)
{
    char path[512];
    ssize_t n = readlink(("/proc/self/fd/" + std::to_string(fd)).c_str(), path, sizeof path);
    if (n > 0) files.push_back({at, size, offset, std::string(path, (size_t)n)});
}
std::string whereIs(u32 a)
{
    std::lock_guard<std::recursive_mutex> g(lock);
    for (auto i = files.rbegin(); i != files.rend(); ++i)
        if (a - i->at < i->size) { char b[32]; snprintf(b, sizeof b, "+0x%llx", (unsigned long long)(a - i->at + i->offset)); return i->path.substr(i->path.rfind('/') + 1) + b + " (file offset)"; }
    return "?";
}

s64 map(u32 hint, u32 size, int prot, int flags, int fd, u64 offset)
{
    std::lock_guard<std::recursive_mutex> g(lock);
    u32 n = pageUp(size), at = hint / kPage;
    if (!n) return -EINVAL;
    constexpr int kFixedNoReplace = 0x100000;
    auto isFree = [&](u32 p) { for (u32 i = 0; i < n; i++) if (pages[p + i]) return false; return true; };
    if (flags & (MAP_FIXED | kFixedNoReplace)) {
        if (hint % kPage || (u64)at + n > pages.size()) return -EINVAL;
        if ((flags & kFixedNoReplace) && !isFree(at)) return -EEXIST;
    } else if (!(hint && at >= kLow && (u64)at + n < kHigh && isFree(at))) {
        u32 end = kHigh, run = 0;  // the highest free range, as the kernel places them
        at = 0;
        for (u32 p = end; p-- > kLow;) {
            run = pages[p] ? 0 : run + 1;
            if (run == n) { at = p; break; }
        }
        if (!at) return -ENOMEM;
    }
    int f = (flags & (MAP_SHARED | MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE)) | MAP_FIXED;
    if (mmap(base + (u64)at * kPage, (u64)n * kPage, hostProt(prot), f, fd, (off_t)offset) == MAP_FAILED) return -errno;
    mark(at, n, kMapped | (prot & 7));
    if (prot & kExec) { invalidate(at * kPage, n * kPage); if (fd >= 0) noteFile(at * kPage, n * kPage, fd, offset); }
    return at * kPage;
}

int unmap(u32 a, u32 size)
{
    std::lock_guard<std::recursive_mutex> g(lock);
    u32 n = pageUp(size), at = a / kPage;
    if (a % kPage || !n || (u64)at + n > pages.size()) return -EINVAL;
    bool code = false;
    for (u32 i = 0; i < n; i++) code |= pages[at + i] & kExec;
    if (mmap(base + a, (u64)n * kPage, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, -1, 0) == MAP_FAILED) return -errno;
    mark(at, n, 0);
    if (code) invalidate(a, n * kPage);
    return 0;
}

int protect(u32 a, u32 size, int prot)
{
    std::lock_guard<std::recursive_mutex> g(lock);
    u32 n = pageUp(size), at = a / kPage;
    if (a % kPage) return -EINVAL;
    if (!n) return 0;
    if ((u64)at + n > pages.size()) return -ENOMEM;
    for (u32 i = 0; i < n; i++) if (!(pages[at + i] & kMapped)) return -ENOMEM;
    if (mprotect(base + a, (u64)n * kPage, hostProt(prot)) != 0) return -errno;
    mark(at, n, kMapped | (prot & 7));
    if (prot & kExec) invalidate(a, n * kPage);
    return 0;
}

s64 remap(u32 old, u32 oldSize, u32 size, int flags, u32 to)
{
    std::lock_guard<std::recursive_mutex> g(lock);
    u32 n = pageUp(size), o = pageUp(oldSize), at = old / kPage;
    if (old % kPage || !n || !o || (flags & MREMAP_FIXED)) return -EINVAL;  // shortcut: no caller in bionic moves to a fixed address
    (void)to;
    if (n <= o) { if (n < o) unmap(old + n * kPage, (o - n) * kPage); return old; }
    int prot = pages[at] & 7;
    if (!(flags & MREMAP_MAYMOVE)) return -ENOMEM;
    s64 r = map(0, size, prot | kWrite, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);  // shortcut: a copy; a shared mapping would lose its sharing
    if (r < 0) return r;
    std::memcpy(base + r, base + old, (u64)o * kPage);
    protect((u32)r, size, prot);
    unmap(old, oldSize);
    return r;
}
}  // namespace arm32
