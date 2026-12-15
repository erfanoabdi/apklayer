/* The arm EABI system calls bionic makes, done on the host kernel: numbers, 32-bit structures and open flags differ. An unknown one says so once
 * and returns ENOSYS. */
#include "guest.h"

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstdio>
#include <fcntl.h>
#include <linux/futex.h>
#include <poll.h>
#include <sched.h>
#include <set>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <sys/uio.h>
#include <sys/vfs.h>
#include <sys/utsname.h>
#include <thread>
#include <unistd.h>

namespace arm32 {
extern thread_local std::unique_ptr<Cpu>* adopting;  // loader.cpp: the next clone makes this CPU and no host thread
static s32 result(long r) { return r == -1 ? -errno : (s32)r; }
static int flagsIn(u32 f) { return (int)((f & ~0x3c000u) | (f & 0x4000 ? O_DIRECTORY : 0) | (f & 0x8000 ? O_NOFOLLOW : 0) | (f & 0x10000 ? O_DIRECT : 0)); }
static u32 flagsOut(u32 f) { return (f & ~0x3c000u) | (f & O_DIRECTORY ? 0x4000 : 0) | (f & O_NOFOLLOW ? 0x8000 : 0) | (f & O_DIRECT ? 0x10000 : 0) | 0x20000; }
static bool timeIn(u32 a, timespec& t) { if (!a) return false; t = {load<s32>(a), load<s32>(a + 4)}; return true; }
static void timeOut(u32 a, s64 s, s64 n) { if (a) { store<s32>(a, (s32)s); store<s32>(a + 4, (s32)n); } }

static s32 statOut(int r, const struct stat& s, u32 a)
{
    if (r != 0) return -errno;
    if (!allowed(a, 104, kWrite)) return -EFAULT;
    std::memset(host(a), 0, 104);  // struct stat64 on arm
    store<u64>(a, s.st_dev); store<u32>(a + 12, (u32)s.st_ino); store<u32>(a + 16, s.st_mode); store<u32>(a + 20, (u32)s.st_nlink);
    store<u32>(a + 24, s.st_uid); store<u32>(a + 28, s.st_gid); store<u64>(a + 32, s.st_rdev); store<s64>(a + 48, s.st_size);
    store<u32>(a + 56, (u32)s.st_blksize); store<u64>(a + 64, s.st_blocks);
    timeOut(a + 72, s.st_atim.tv_sec, s.st_atim.tv_nsec); timeOut(a + 80, s.st_mtim.tv_sec, s.st_mtim.tv_nsec); timeOut(a + 88, s.st_ctim.tv_sec, s.st_ctim.tv_nsec);
    store<u64>(a + 96, s.st_ino);
    return 0;
}

static s32 statfsOut(int r, const struct statfs& s, u32 size, u32 a)
{
    if (r != 0) return -errno;
    if (size < 84 || !allowed(a, size, kWrite)) return -EINVAL;
    std::memset(host(a), 0, size);  // struct statfs64 on arm
    store<u32>(a, (u32)s.f_type); store<u32>(a + 4, (u32)s.f_bsize);
    const u64 n[] = {s.f_blocks, s.f_bfree, s.f_bavail, s.f_files, s.f_ffree};
    std::memcpy(host(a + 8), n, sizeof n);
    std::memcpy(host(a + 48), &s.f_fsid, 8);
    store<u32>(a + 56, (u32)s.f_namelen); store<u32>(a + 60, (u32)s.f_frsize); store<u32>(a + 64, (u32)s.f_flags);
    return 0;
}

static void threadEnd(Cpu& c)
{
    c.ended = true;
    if (c.clearTid && allowed(c.clearTid, 4, kWrite)) {
        __atomic_store_n(host<u32>(c.clearTid), 0, __ATOMIC_SEQ_CST);
        syscall(SYS_futex, host(c.clearTid), FUTEX_WAKE, 1, nullptr, nullptr, 0);
    }
}

static s32 clone(Cpu& c)
{
    constexpr u32 kVm = 0x100, kThread = 0x10000, kSetTls = 0x80000, kParentTid = 0x100000, kClearTid = 0x200000, kChildTid = 0x1000000;
    u32 flags = c.r(0), parentTid = c.r(2);
    if (!(flags & kVm) || !(flags & kThread)) return -ENOSYS;  // fork and vfork: not in the trial
    auto child = std::make_unique<Cpu>();
    child->jit->Regs() = c.jit->Regs();
    child->jit->ExtRegs() = c.jit->ExtRegs();
    child->jit->SetCpsr(c.jit->Cpsr());
    child->jit->SetFpscr(c.jit->Fpscr());
    child->r(0) = 0;
    if (c.r(1)) child->r(13) = c.r(1);
    child->tls = flags & kSetTls ? c.r(3) : c.tls;
    s32 tid = child->tid();
    if (flags & kParentTid) store<s32>(parentTid, tid);
    if (flags & kChildTid) store<s32>(c.r(4), tid);
    if (flags & kClearTid) child->clearTid = c.r(4);
    child->blocked = c.blocked;
    if (adopting) { *adopting = std::move(child); return tid; }
    std::thread([cpu = std::move(child)] {
        useCurrent(cpu.get());
        cpu->run();
        useCurrent(nullptr);
    }).detach();
    return tid;
}

static s32 vectored(bool write, int fd, u32 v, u32 n)
{
    if (n > IOV_MAX) return -EINVAL;
    std::vector<iovec> iov(n);
    for (u32 i = 0; i < n; i++) iov[i] = {host(load<u32>(v + i * 8)), load<u32>(v + i * 8 + 4)};
    return result(write ? writev(fd, iov.data(), (int)n) : readv(fd, iov.data(), (int)n));
}

static s32 readLink(int dir, const char* path, char* to, u32 size)
{
    if (!strcmp(path, "/proc/self/exe")) {
        u32 n = std::min<u32>(size, (u32)programPath.size());
        std::memcpy(to, programPath.data(), n);
        return (s32)n;
    }
    return result(readlinkat(dir, path, to, size));
}

static s32 doCall(Cpu& c, u32 n)
{
    u32 a = c.r(0), b = c.r(1), d = c.r(2), e = c.r(3), f = c.r(4), g = c.r(5);
    auto path = [](u32 p) { return guestPath(host<char>(p)); };
    timespec t;
    struct stat st;
    struct statfs fs;
    auto thread = [](u32 tid) { s32 h = Cpu::hostThread((s32)tid); return h ? h : INT_MAX; };  // INT_MAX: ESRCH from the kernel
    switch (n) {
    case 1: threadEnd(c); return 0;
    case 248: fflush(nullptr); _exit((int)a);
    case 3: return result(read((int)a, host(b), d));
    case 4: return result(write((int)a, host(b), d));
    case 6: return result(close((int)a));
    case 10: return result(unlink(path(a).c_str()));
    case 20: return Cpu::kPid;
    case 33: return result(access(path(a).c_str(), (int)b));
    case 41: return result(dup((int)a));
    case 45: return 0;  // brk: none
    case 54: return result(ioctl((int)a, b, host(d)));
    case 64: return 1;
    case 78: { timeval v; int r = gettimeofday(&v, nullptr); timeOut(a, v.tv_sec, v.tv_usec); return result(r); }
    case 91: return unmap(a, b);
    case 118: return result(fsync((int)a));
    case 122: { int r = uname(host<utsname>(a)); strcpy(host<utsname>(a)->machine, "armv8l"); return result(r); }
    case 125: return protect(a, b, (int)d);
    case 136: return 8;  // personality: PER_LINUX32
    case 140: { off_t o = lseek((int)a, (off_t)((u64)b << 32 | d), (int)f); if (o < 0) return -errno; store<s64>(e, o); return 0; }
    case 19: return result(lseek((int)a, (s32)b, (int)d));
    case 144: return allowed(a, b, kRead) ? result(msync(host(a), b, (int)d)) : -ENOMEM;
    case 145: return vectored(false, (int)a, b, d);
    case 146: return vectored(true, (int)a, b, d);
    case 154: return result(syscall(SYS_sched_setparam, thread(a), host(b)));
    case 155: return result(syscall(SYS_sched_getparam, thread(a), host(b)));
    case 156: return result(syscall(SYS_sched_setscheduler, thread(a), b, host(d)));
    case 157: return result(syscall(SYS_sched_getscheduler, thread(a)));
    case 159: return result(sched_get_priority_max((int)a));
    case 160: return result(sched_get_priority_min((int)a));
    case 266: return statfsOut(statfs(path(a).c_str(), &fs), fs, b, d);
    case 267: return statfsOut(fstatfs((int)a, &fs), fs, b, d);
    case 158: return result(sched_yield());
    case 162: { timespec rest; if (!timeIn(a, t)) return -EFAULT; int r = nanosleep(&t, &rest); if (r) { int x = errno; timeOut(b, rest.tv_sec, rest.tv_nsec); return -x; } return 0; }
    case 163: return (s32)remap(a, b, d, (int)e, f);
    case 168: return result(poll(host<pollfd>(a), b, (int)d));
    case 172: return a == 15 || a == 16 /* PR_SET_NAME, PR_GET_NAME */ ? result(syscall(SYS_prctl, a, host(b), 0, 0, 0)) : a == 0x53564d41 /* PR_SET_VMA */ || a == 4 || a == 38 ? 0 : -EINVAL;
    case 174: return signalAction((int)a, b, d);
    case 175: {
        u64 old = c.blocked;
        if (b) { u64 m = load<u64>(b); c.blocked = a == 0 ? old | m : a == 1 ? old & ~m : m; }
        if (d) store<u64>(d, old);
        return 0;
    }
    case 180: return result(pread((int)a, host(b), d, (off_t)((u64)g << 32 | f)));
    case 181: return result(pwrite((int)a, host(b), d, (off_t)((u64)g << 32 | f)));
    case 183: return result(syscall(SYS_getcwd, host(a), b));
    case 186: {
        if (b) { store<u32>(b, c.altStack); store<u32>(b + 4, c.altSize ? 0 : 2); store<u32>(b + 8, c.altSize); }
        if (a) { bool off = load<u32>(a + 4) & 2; c.altStack = off ? 0 : load<u32>(a); c.altSize = off ? 0 : load<u32>(a + 8); }
        return 0;
    }
    case 191: { rlimit l; if (getrlimit((int)a, &l)) return -errno; store<u32>(b, (u32)std::min<u64>(l.rlim_cur, ~0u)); store<u32>(b + 4, (u32)std::min<u64>(l.rlim_max, ~0u)); return 0; }
    case 192: return (s32)map(a, b, (int)d, (int)e, (int)f, (u64)g * 4096);
    case 193: case 194: return result(n == 194 ? ftruncate((int)a, (off_t)((u64)e << 32 | d)) : truncate(path(a).c_str(), (off_t)((u64)e << 32 | d)));
    case 195: return statOut(stat(path(a).c_str(), &st), st, b);
    case 196: return statOut(lstat(path(a).c_str(), &st), st, b);
    case 197: return statOut(fstat((int)a, &st), st, b);
    case 199: return (s32)getuid();
    case 200: return (s32)getgid();
    case 201: return (s32)geteuid();
    case 202: return (s32)getegid();
    case 217: return result(syscall(SYS_getdents64, a, host(b), d));
    case 220: return d == 4 /* DONTNEED */ || d == 8 ? result(madvise(host(a), b, (int)d)) : 0;
    case 221: {
        if (b == 3 /* F_GETFL */) { int r = fcntl((int)a, F_GETFL); return r < 0 ? -errno : (s32)flagsOut((u32)r); }
        if (b == 4) return result(fcntl((int)a, F_SETFL, flagsIn(d)));
        if (b >= 12 && b <= 14) return result(fcntl((int)a, (int)b - 7, host(d)));  // F_GETLK64...: same layout as struct flock here
        return result(fcntl((int)a, (int)b, (unsigned long)d));
    }
    case 224: return c.tid();
    case 240: {  // futex: the timeout is a time for wait operations, a count for the others
        int op = (int)b & 0x7f;
        bool waits = op == 0 || op == 9 || op == 6 || op == 11;
        return result(syscall(SYS_futex, host(a), b, d, waits ? (void*)(timeIn(e, t) ? &t : nullptr) : (void*)(uintptr_t)e, hostOrNull(f), g));
    }
    case 241: return result(syscall(SYS_sched_setaffinity, thread(a), b, host(d)));
    case 242: return result(syscall(SYS_sched_getaffinity, thread(a), b, host(d)));
    case 256: c.clearTid = a; return c.tid();
    case 263: { int r = clock_gettime((clockid_t)a, &t); if (r) return -errno; timeOut(b, t.tv_sec, t.tv_nsec); return 0; }
    case 264: { int r = clock_getres((clockid_t)a, &t); if (r) return -errno; timeOut(b, t.tv_sec, t.tv_nsec); return 0; }
    case 265: { timespec rest; if (!timeIn(d, t)) return -EFAULT; int r = clock_nanosleep((clockid_t)a, (int)b, &t, &rest); if (r == EINTR) timeOut(e, rest.tv_sec, rest.tv_nsec); return -r; }
    case 268: case 363: case 238: {  // tgkill(pid, tid, sig), rt_tgsigqueueinfo (the same first), tkill(tid, sig)
        int sig = (int)(n != 238 ? d : b);
        if ((s32)(n != 238 ? b : a) != c.tid()) return -EPERM;  // another thread: not in the trial
        if (!sig) return 0;
        c.r(0) = 0;
        if (deliver(c, sig, 0, (u32)-6)) return INT_MIN;
        fprintf(stderr, "arm32: the guest raised signal %d, no handler\n", sig);
        if (sig == SIGABRT || sig == SIGKILL) _exit(134);
        return 0;
    }
    case 281: return result(syscall(SYS_socket, a, b, d));
    case 283: return result(syscall(SYS_connect, a, host(b), d));
    case 322: return result(openat((int)a, path(b).c_str(), flagsIn(d), e));
    case 323: return result(mkdirat((int)a, path(b).c_str(), d));
    case 327: { std::string p = path(b); return statOut(fstatat((int)a, p.c_str(), &st, (int)e), st, d); }
    case 328: return result(unlinkat((int)a, path(b).c_str(), (int)d));
    case 332: return readLink((int)a, host<char>(b), host<char>(d), e);
    case 334: return result(faccessat((int)a, path(b).c_str(), (int)d, 0));
    case 338: return 0;  // set_robust_list
    case 345: { u32 cpu = (u32)sched_getcpu(); if (a) store(a, cpu); if (b) store<u32>(b, 0); return 0; }
    case 356: return result(syscall(SYS_eventfd2, a, b));
    case 358: return result(dup3((int)a, (int)b, flagsIn(d)));
    case 359: return result(syscall(SYS_pipe2, host(a), flagsIn(b)));
    case 369: return result(syscall(SYS_prlimit64, a == (u32)Cpu::kPid ? 0 : a, b, hostOrNull(d), hostOrNull(e)));
    case 384: return result(syscall(SYS_getrandom, host(a), b, d));
    case 385: return result(syscall(SYS_memfd_create, host(a), b));
    case 389: return result(syscall(SYS_membarrier, a, b, d));
    case 0xf0002: invalidate(a, b - a); return 0;  // cacheflush
    case 0xf0005: c.tls = a; return 0;             // set_tls
    default: {
        static std::set<u32> said;
        if (said.insert(n).second) fprintf(stderr, "arm32: system call %u is not there (ENOSYS)\n", n);
        return -ENOSYS;
    }
    }
}

void systemCall(Cpu& c)
{
    u32 n = c.r(7), a = c.r(0), b = c.r(1), d = c.r(2);
    if (n == 173 || n == 119) { signalReturn(c); return; }
    s32 r = n == 120 ? clone(c) : doCall(c, n);
    if (traceCalls) fprintf(stderr, "arm32 %d: syscall %u(%x, %x, %x) = %d\n", gettid(), n, a, b, d, r);
    if (r != INT_MIN && !c.ended) c.r(0) = (u32)r;  // INT_MIN: a handler was entered, its registers are set
}
}  // namespace arm32
