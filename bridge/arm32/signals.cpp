/* Guest signals: the guest's own table of handlers. Only signals the guest causes itself are delivered (a fault, raise/abort/tgkill of its own
 * thread); the process' real handlers stay the JVM's. Trial limit: no signals from outside, none between threads. */
#include "guest.h"

#include <cerrno>
#include <mutex>

namespace arm32 {
struct Action { u32 handler, flags, restorer, mask[2]; };  // the kernel's struct sigaction on arm
static Action actions[65];
static std::mutex lock;

s32 signalAction(int sig, u32 act, u32 old)
{
    if (sig < 1 || sig > 64) return -EINVAL;
    std::lock_guard<std::mutex> g(lock);
    Action next{};
    if (act) next = load<Action>(act);
    if (old) store(old, actions[sig]);
    if (act) actions[sig] = next;
    return 0;
}

// struct ucontext on arm: flags, link, stack (3), sigcontext (21: trap, error, oldmask, r0-r15, cpsr, fault address), mask, VFP at 232
constexpr u32 kInfo = 128, kContext = 232 + 8 + 32 * 8 + 24, kRegs = 32, kCpsr = 96, kFault = 100, kMask = 104, kVfp = 232;

int deliver(Cpu& c, int sig, u32 address, u32 code)
{
    Action a;
    { std::lock_guard<std::mutex> g(lock); a = actions[sig]; }
    if (a.handler <= 1 || (c.blocked >> (sig - 1) & 1)) return 0;  // default, ignored or blocked: a fault cannot go on
    u32 sp = c.r(13);
    bool onAlt = c.altSize && sp - c.altStack < c.altSize;
    if ((a.flags & 0x08000000 /* SA_ONSTACK */) && c.altSize && !onAlt) sp = c.altStack + c.altSize;
    u32 info = (sp - kInfo - kContext) & ~7u, uc = info + kInfo;
    if (!allowed(info, kInfo + kContext, kWrite)) return 0;  // the stack itself is gone
    std::memset(host(info), 0, kInfo + kContext);
    store<u32>(info, sig); store<u32>(info + 8, code); store<u32>(info + 12, address);
    for (int i = 0; i < 16; i++) store<u32>(uc + kRegs + i * 4, c.r(i));
    store<u32>(uc + kCpsr, c.jit->Cpsr());
    store<u32>(uc + kFault, address);
    store<u64>(uc + kMask, c.blocked);
    store<u32>(uc + kVfp, 0x56465001); store<u32>(uc + kVfp + 4, 8 + 32 * 8 + 24);
    std::memcpy(host(uc + kVfp + 8), c.jit->ExtRegs().data(), 256);
    store<u32>(uc + kVfp + 264, c.jit->Fpscr());
    c.blocked |= (u64)a.mask[1] << 32 | a.mask[0];
    if (!(a.flags & 0x40000000 /* SA_NODEFER */)) c.blocked |= 1ull << (sig - 1);
    if (a.flags & 0x80000000u /* SA_RESETHAND */) { std::lock_guard<std::mutex> g(lock); actions[sig].handler = 0; }
    c.r(0) = sig; c.r(1) = info; c.r(2) = uc;
    c.r(13) = info;
    c.r(14) = a.restorer;
    c.jit->SetCpsr(c.jit->Cpsr() & ~0x0600fc00u);  // no IT block, little endian
    c.setPc(a.handler);
    return 1;
}

void signalReturn(Cpu& c)
{
    u32 uc = c.r(13) + kInfo;
    for (int i = 0; i < 16; i++) c.r(i) = load<u32>(uc + kRegs + i * 4);
    c.jit->SetCpsr(load<u32>(uc + kCpsr));
    c.blocked = load<u64>(uc + kMask);
    std::memcpy(c.jit->ExtRegs().data(), host(uc + kVfp + 8), 256);
    c.jit->SetFpscr(load<u32>(uc + kVfp + 264));
}
}  // namespace arm32
