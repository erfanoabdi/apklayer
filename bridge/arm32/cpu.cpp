/* One guest thread: a Dynarmic JIT over the shared window. System calls, host functions and faults stop the JIT and are handled outside it, so
 * they may call the guest again (a JNI call into Java that calls native code). */
#include "abi.h"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <thread>
#include <set>
#include <unistd.h>

#include <dynarmic/interface/A32/coprocessor.h>
#include <dynarmic/interface/exclusive_monitor.h>

namespace arm32 {
namespace A32 = Dynarmic::A32;
static const char* trace = getenv("APKLAYER_ARM32_TRACE");  // "ndk": the NDK functions only (EGL, GLES...); anything else: all
static const bool traceNdk = trace != nullptr;
bool traceCalls = trace && strcmp(trace, "ndk");
// what the guest drew, said before it is shown: how many of 64 samples of the back buffer are not black
static void traceFrame()
{
    void (*read)(int, int, int, int, u32, u32, void*) = nullptr; void (*integer)(u32, int*) = nullptr; u32 (*error)() = nullptr;
    for (u32 i = 0; i < ndkCount; i++) {
        if (!strcmp(ndkCalls[i].name, "glReadPixels")) read = (decltype(read))ndkHost(i);
        if (!strcmp(ndkCalls[i].name, "glGetIntegerv")) integer = (decltype(integer))ndkHost(i);
        if (!strcmp(ndkCalls[i].name, "glGetError")) error = (decltype(error))ndkHost(i);
    }
    if (!read || !integer || !error) return;
    int v[4] = {}, lit = 0; u32 p = 0, last = 0, e = error();
    integer(0xba2 /* GL_VIEWPORT */, v);
    for (int i = 0; i < 64; i++) { read(v[0] + v[2] * (i % 8 * 2 + 1) / 16, v[1] + v[3] * (i / 8 * 2 + 1) / 16, 1, 1, 0x1908, 0x1401, &p); if (p & 0xffffff) lit++, last = p; }
    fprintf(stderr, "arm32: frame %dx%d: %d of 64 samples lit (%08x), GL error %x then %x\n", v[2], v[3], lit, last, e, error());
}
constexpr size_t kMaxCpus = 256;
static auto& monitor = *new Dynarmic::ExclusiveMonitor(kMaxCpus);  // never destroyed: threads outlive exit()
static std::mutex cpusLock;
static std::array<Cpu*, kMaxCpus> cpus{};

// cp15: the thread pointer registers and the old barrier encodings
struct Cp15 final : A32::Coprocessor {
    u32 *tls, writable = 0, sink = 0;
    explicit Cp15(u32* t) : tls(t) {}
    using R = A32::CoprocReg;
    std::optional<Callback> CompileInternalOperation(bool, unsigned, R, R, R, unsigned) override { return std::nullopt; }
    CallbackOrAccessOneWord CompileSendOneWord(bool two, unsigned op1, R n, R m, unsigned op2) override {
        if (!two && op1 == 0 && n == R::C13 && m == R::C0 && op2 == 2) return &writable;
        if (!two && op1 == 0 && n == R::C7) return &sink;  // CP15DMB/DSB/ISB: x86's order is stronger but for store-load
        return {};
    }
    CallbackOrAccessTwoWords CompileSendTwoWords(bool, unsigned, R) override { return {}; }
    CallbackOrAccessOneWord CompileGetOneWord(bool two, unsigned op1, R n, R m, unsigned op2) override {
        if (!two && op1 == 0 && n == R::C13 && m == R::C0 && op2 == 3) return tls;
        if (!two && op1 == 0 && n == R::C13 && m == R::C0 && op2 == 2) return &writable;
        return {};
    }
    CallbackOrAccessTwoWords CompileGetTwoWords(bool, unsigned, R) override { return {}; }
    std::optional<Callback> CompileLoadWords(bool, bool, R, std::optional<u8>) override { return std::nullopt; }
    std::optional<Callback> CompileStoreWords(bool, bool, R, std::optional<u8>) override { return std::nullopt; }
};

Cpu::Cpu()
{
    {
        std::lock_guard<std::mutex> g(cpusLock);
        for (id = 0; id < kMaxCpus && cpus[id]; id++) {}
        if (id == kMaxCpus) { fprintf(stderr, "arm32: more than %zu threads\n", kMaxCpus); abort(); }
        cpus[id] = this;
    }
    A32::UserConfig c;
    c.callbacks = this;
    c.processor_id = id;
    c.global_monitor = &monitor;
    c.fastmem_pointer = (uintptr_t)base;
    c.fastmem_exclusive_access = true;
    c.check_halt_on_memory_access = true;  // a refused access stops at its instruction (a guest SIGSEGV)
    c.enable_cycle_counting = false;
    c.always_little_endian = true;
    c.define_unpredictable_behaviour = true;
    c.code_cache_size = 32 << 20;
    c.coprocessors[15] = std::make_shared<Cp15>(&tls);
    auto made = std::make_unique<A32::Jit>(c);
    made->SetCpsr(0x10);  // user mode
    std::lock_guard<std::mutex> g(cpusLock);  // invalidate() looks at it from other threads
    jit = std::move(made);
}

Cpu::~Cpu()
{
    std::lock_guard<std::mutex> g(cpusLock);
    monitor.ClearProcessor(id);
    cpus[id] = nullptr;
}

// A new JIT writes its memory stubs for every register first: 12 ms, too long for an audio callback's thread. So two CPUs are always made ahead.
static std::atomic<Cpu*> spares[2];
void makeSpare()
{
    std::thread([] {
        for (auto& s : spares) {
            if (s) continue;
            Cpu *c = new Cpu, *none = nullptr;
            if (!s.compare_exchange_strong(none, c)) delete c;
        }
    }).detach();
}
std::unique_ptr<Cpu> newCpu()
{
    for (auto& s : spares) if (Cpu* c = s.exchange(nullptr)) { makeSpare(); return std::unique_ptr<Cpu>(c); }
    return std::make_unique<Cpu>();
}

s32 Cpu::hostThread(s32 tid)
{
    std::lock_guard<std::mutex> g(cpusLock);
    u32 i = (u32)(tid - kPid);
    return tid == 0 ? gettid() : i < kMaxCpus && cpus[i] ? cpus[i]->hostTid.load() : 0;
}

void invalidate(u32 a, u32 size)
{
    std::lock_guard<std::mutex> g(cpusLock);
    for (Cpu* c : cpus) if (c && c->jit) c->jit->InvalidateCacheRange(a, size);  // thread-safe: a running JIT does it when it stops
}

std::optional<u32> Cpu::MemoryReadCode(u32 a)
{
    if (!allowed(a, 4, kExec)) return std::nullopt;
    return load<u32>(a);
}

void Cpu::fault(u32 a, bool write)
{
    signal = SIGSEGV; faultAddress = a; faultWrite = write;
    jit->HaltExecution(Dynarmic::HaltReason::MemoryAbort);
}

void Cpu::CallSVC(u32 n)
{
    if (n >= kNdkCalls && n - kNdkCalls < ndkCount && ndkCalls[n - kNdkCalls].leaf && !traceNdk) { ndkCalls[n - kNdkCalls].run(*this); return; }
    if (n >= kVkCalls && n - kVkCalls < vkCount && vkLeaf(n - kVkCalls) && !traceNdk) { vkRun(*this, n - kVkCalls); return; }
    svc = n; pending = true;
    jit->HaltExecution(Dynarmic::HaltReason::UserDefined1);
}

void Cpu::InterpreterFallback(u32 pc, size_t)
{
    signal = SIGILL; faultAddress = pc; r(15) = pc;
    jit->HaltExecution(Dynarmic::HaltReason::UserDefined2);
}

void Cpu::ExceptionRaised(u32 pc, A32::Exception e)
{
    using E = A32::Exception;
    if (e == E::Yield || e == E::SendEvent || e == E::SendEventLocal || e == E::WaitForEvent || e == E::WaitForInterrupt || e == E::PreloadData ||
        e == E::PreloadDataWithIntentToWrite || e == E::PreloadInstruction) return;
    signal = e == E::NoExecuteFault ? SIGSEGV : e == E::Breakpoint ? SIGTRAP : SIGILL;
    faultAddress = pc; r(15) = pc;
    jit->HaltExecution(Dynarmic::HaltReason::UserDefined2);
}

void Cpu::raise(int sig)
{
    u32 a = faultAddress;
    if (traceNdk || sig == SIGILL || sig == SIGABRT) {
        fprintf(stderr, "arm32: at %s, called from %s\n", whereIs(r(15)).c_str(), whereIs(r(14)).c_str());
        for (u32 p = r(13), n = 0; n < 24 && p < r(13) + 2048 && allowed(p, 4, kRead); p += 4)  // likely return addresses on the stack
            if (u32 v = load<u32>(p); allowed(v, 4, kExec)) { fprintf(stderr, "arm32:   stack %s\n", whereIs(v).c_str()); n++; }
    }
    if (traceNdk || sig == SIGILL) fprintf(stderr, "arm32: signal %d at pc %08x %s [%08x] address %08x lr %08x\n", sig, r(15), jit->Cpsr() & 0x20 ? "thumb" : "arm", allowed(r(15), 4, kRead) ? load<u32>(r(15)) : 0, a, r(14));
    if (deliver(*this, sig, a, sig == SIGSEGV ? (allowed(a, 1, 0) ? 2 : 1) : 1)) return;
    fprintf(stderr, "arm32: signal %d at pc %08x (%s), address %08x%s, no guest handler\n", sig, r(15), jit->Cpsr() & 0x20 ? "thumb" : "arm", a, faultWrite ? " (write)" : "");
    for (int i = 0; i < 16; i++) fprintf(stderr, "  r%-2d %08x%s", i, r(i), i % 4 == 3 ? "\n" : "");
    abort();
}

static std::vector<std::pair<std::function<void(Cpu&)>, const char*>>& hostCalls() { static std::vector<std::pair<std::function<void(Cpu&)>, const char*>> v; return v; }
static std::mutex hostCallsLock;

static u32 stub(u32 number)  // a guest function: svc #number, return. Under hostCallsLock
{
    static u32 at, left;
    if (left < 8) {
        at = (u32)map(0, 0x10000, kRead | kWrite | kExec, 0x22 /* private, anonymous */, -1, 0);
        left = 0x10000;
    }
    u32 a = at;
    at += 8; left -= 8;
    store<u32>(a, 0xef000000u | number);
    store<u32>(a + 4, 0xe12fff1eu);  // bx lr
    return a;
}
u32 svcStub(u32 number) { std::lock_guard<std::mutex> g(hostCallsLock); return stub(number); }
u32 ndkStub(u32 index) { return svcStub(kNdkCalls + index); }

u32 hostCall(std::function<void(Cpu&)> f, const char* name)
{
    std::lock_guard<std::mutex> g(hostCallsLock);
    auto& v = hostCalls();
    if (v.capacity() == 0) v.reserve(4096);  // never moves: run() reads without the lock
    if (v.size() == v.capacity()) abort();
    u32 a = stub(kHostCalls + (u32)v.size());
    v.emplace_back(std::move(f), name);
    return a;
}

void Cpu::run()
{
    if (!hostTid) hostTid = gettid();
    while (!ended) {
        Dynarmic::HaltReason h = jit->Run();
        jit->ClearHalt(h);
        if (signal) { int s = signal; signal = 0; pending = false; raise(s); continue; }
        if (!pending) continue;
        pending = false;
        u32 n = svc;
        if (n == 0) systemCall(*this);
        else if (n == kReturn) return;
        else if (n == kPark) { parked = true; return; }
        else if (n >= kNdkCalls && n - kNdkCalls < ndkCount) {
            auto& f = ndkCalls[n - kNdkCalls];
            if (traceNdk) fprintf(stderr, "arm32: %s(%x, %x, %x, %x)\n", f.name, r(0), r(1), r(2), r(3));
            if (traceNdk && !strcmp(f.name, "eglSwapBuffers")) traceFrame();
            f.run(*this);
        } else if (n >= kVkCalls && n - kVkCalls < vkCount) {
            if (traceNdk) fprintf(stderr, "arm32: %s(%x, %x, %x, %x)\n", vkName(n - kVkCalls), r(0), r(1), r(2), r(3));
            vkRun(*this, n - kVkCalls);
            if (traceNdk) fprintf(stderr, "arm32:   = %d\n", (s32)r(0));
        } else if (n >= kHostCalls && n - kHostCalls < hostCalls().size()) {
            auto& c = hostCalls()[n - kHostCalls];
            if (traceCalls) fprintf(stderr, "arm32: %s(%x, %x, %x, %x)\n", c.second, r(0), r(1), r(2), r(3));
            if (bool cls = !strcmp(c.second, "FindClass"); traceNdk && (cls || !strcmp(c.second, "GetMethodID") || !strcmp(c.second, "GetStaticMethodID"))) fprintf(stderr, "arm32: %s %s\n", c.second, host<char>(r(cls ? 1 : 2)));
            c.first(*this);
        } else if (n == 0x9f0005) tls = r(0);  // OABI spelling of set_tls
        else { faultAddress = r(15); raise(SIGILL); }
    }
}

u64 Cpu::call(u32 fn, const u32* args, int n)
{
    static u32 back = [] { u32 a = (u32)map(0, 4096, kRead | kWrite | kExec, 0x22, -1, 0); store<u32>(a, 0xef000000u | kReturn); return a; }();
    if (traceCalls) fprintf(stderr, "arm32 %d: call %s(%x, %x, %x, %x)\n", gettid(), whereIs(fn).c_str(), n > 0 ? args[0] : 0, n > 1 ? args[1] : 0, n > 2 ? args[2] : 0, n > 3 ? args[3] : 0);  // a host call into guest code (JNI natives, callbacks)
    auto regs = jit->Regs();
    auto ext = jit->ExtRegs();
    u32 cpsr = jit->Cpsr(), fpscr = jit->Fpscr();
    u32 stack = n > 4 ? (u32)(n - 4) : 0, sp = (r(13) - stack * 4) & ~7u;
    for (int i = 0; i < n; i++) if (i < 4) r(i) = args[i]; else store<u32>(sp + (i - 4) * 4, args[i]);
    r(13) = sp;
    r(14) = back;
    setPc(fn);
    run();
    u64 result = r(0) | (u64)r(1) << 32;
    if (ended) return result;  // the thread is gone: nothing to come back to
    jit->Regs() = regs;
    jit->ExtRegs() = ext;
    jit->SetCpsr(cpsr);
    jit->SetFpscr(fpscr);
    return result;
}

static thread_local Cpu* mine;
static thread_local std::unique_ptr<Cpu> adopted;  // shortcut: freed with the host thread, its guest stack and pthread_t are not
void useCurrent(Cpu* cpu) { mine = cpu; }
Cpu& current()
{
    if (!mine) { adopted = adopt(); mine = adopted.get(); }
    return *mine;
}
}  // namespace arm32
