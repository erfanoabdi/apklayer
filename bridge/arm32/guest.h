/* arm32 trial (docs/ARM32.md): 32-bit ARM code in this 64-bit process. The guest has a 4 GB window of host memory (a guest address is an offset
 * into it), Android's own arm32 linker and libc run inside it (loader.cpp, syscalls.cpp), Dynarmic executes the code (cpu.cpp). */
#pragma once
#include <atomic>
#include <csignal>
#include <cstdint>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <memory>
#include <string>
#include <vector>
#include <sys/socket.h>

#include <dynarmic/interface/A32/a32.h>
#include <dynarmic/interface/A32/config.h>

namespace arm32 {
using u8 = std::uint8_t; using u16 = std::uint16_t; using u32 = std::uint32_t; using u64 = std::uint64_t; using s32 = std::int32_t; using s64 = std::int64_t;

// --- memory.cpp
extern u8* base;  // the window; host address = base + guest address
enum { kRead = 1, kWrite = 2, kExec = 4, kMapped = 8 };
void memoryInit();
template <class T = void> T* host(u32 a) { return reinterpret_cast<T*>(base + a); }
template <class T = void> T* hostOrNull(u32 a) { return a ? reinterpret_cast<T*>(base + a) : nullptr; }
template <class T> T load(u32 a) { T v; std::memcpy(&v, base + a, sizeof v); return v; }
template <class T> void store(u32 a, T v) { std::memcpy(base + a, &v, sizeof v); }
bool allowed(u32 a, u32 size, int prot);                                       // every page of it is mapped with prot
s64 map(u32 hint, u32 size, int prot, int flags, int fd, u64 offset);  // the guest address or -errno
int unmap(u32 a, u32 size);
int protect(u32 a, u32 size, int prot);
std::string whereIs(u32 a);  // "libfoo.so+0x1234" for an address in a file the guest mapped, for crash reports
s64 remap(u32 old, u32 oldSize, u32 size, int flags, u32 to);

// --- cpu.cpp
struct Exit { int code; };
class Cpu final : public Dynarmic::A32::UserCallbacks {
public:
    Cpu();
    ~Cpu() override;
    Cpu(const Cpu&) = delete;
    u32& r(int i) { return jit->Regs()[i]; }
    void setPc(u32 a) { r(15) = a & ~1u; jit->SetCpsr((jit->Cpsr() & ~0x20u) | (a & 1 ? 0x20 : 0)); }
    void run();  // until the guest leaves through kReturn or kPark, or its thread ends (ended)
    // a guest function called from the host: core registers and stack by AAPCS (args: words; the caller splits and aligns 64-bit values), soft float
    u64 call(u32 fn, const u32* args, int n);
    u64 call(u32 fn, std::initializer_list<u32> args) { return call(fn, args.begin(), (int)args.size()); }

    // the guest's thread id: a small number, as bionic's 32-bit mutexes hold ids up to 65535 only and the host's go beyond; kPid is the main thread's
    static constexpr s32 kPid = 1000;
    s32 tid() const { return kPid + (s32)id; }
    std::atomic<s32> hostTid{0};
    static s32 hostThread(s32 tid);  // the host's id for a guest thread id (0: the caller), 0 when there is none

    std::unique_ptr<Dynarmic::A32::Jit> jit;
    u32 tls = 0, clearTid = 0;
    u64 blocked = 0;  // the guest's signal mask
    u32 altStack = 0, altSize = 0;  // sigaltstack
    bool ended = false, parked = false;
    int exitCode = 0;

    // Dynarmic's callbacks: a memory one runs only for an access the window refused (a fault), or an exclusive one
    std::optional<u32> MemoryReadCode(u32 a) override;
    u8 MemoryRead8(u32 a) override { return read<u8>(a); }
    u16 MemoryRead16(u32 a) override { return read<u16>(a); }
    u32 MemoryRead32(u32 a) override { return read<u32>(a); }
    u64 MemoryRead64(u32 a) override { return read<u64>(a); }
    void MemoryWrite8(u32 a, u8 v) override { write(a, v); }
    void MemoryWrite16(u32 a, u16 v) override { write(a, v); }
    void MemoryWrite32(u32 a, u32 v) override { write(a, v); }
    void MemoryWrite64(u32 a, u64 v) override { write(a, v); }
    bool MemoryWriteExclusive8(u32 a, u8 v, u8 e) override { return exchange(a, v, e); }
    bool MemoryWriteExclusive16(u32 a, u16 v, u16 e) override { return exchange(a, v, e); }
    bool MemoryWriteExclusive32(u32 a, u32 v, u32 e) override { return exchange(a, v, e); }
    bool MemoryWriteExclusive64(u32 a, u64 v, u64 e) override { return exchange(a, v, e); }
    void InterpreterFallback(u32 pc, size_t n) override;
    void CallSVC(u32 n) override;
    void ExceptionRaised(u32 pc, Dynarmic::A32::Exception e) override;
    void AddTicks(u64) override {}
    u64 GetTicksRemaining() override { return 1u << 30; }

private:
    template <class T> T read(u32 a) { if (allowed(a, sizeof(T), kRead)) return load<T>(a); fault(a, false); return 0; }
    template <class T> void write(u32 a, T v) { if (allowed(a, sizeof(T), kWrite)) store(a, v); else fault(a, true); }
    template <class T> bool exchange(u32 a, T v, T e) {
        if (!allowed(a, sizeof(T), kWrite)) { fault(a, true); return true; }
        return __sync_bool_compare_and_swap(host<T>(a), e, v);
    }
    void fault(u32 a, bool write);
    void raise(int sig);
    size_t id;
    u32 svc = 0, faultAddress = 0;
    bool pending = false, faultWrite = false;
    int signal = 0;
};
constexpr u32 kHostCalls = 0x10000, kReturn = 0xfffffe, kPark = 0xfffffd;  // svc numbers: the host's functions (hostCall), and the two ways out of run()
u32 hostCall(std::function<void(Cpu&)> f, const char* name);  // a guest function (its address) that runs f on the calling CPU and returns
std::unique_ptr<Cpu> newCpu();       // for a new thread: one made ahead when there is one
void makeSpare();
Cpu& current();                     // the calling host thread's CPU; a thread without one (a JVM thread) gets a guest thread of its own
void useCurrent(Cpu* cpu);
void invalidate(u32 a, u32 size);  // code changed (every CPU)
int deliver(Cpu& cpu, int sig, u32 address, u32 code);  // signals.cpp: enters the guest's handler; 0 when it has none
void signalReturn(Cpu& cpu);
extern bool traceCalls;             // $APKLAYER_ARM32_TRACE

// --- syscalls.cpp, signals.cpp, loader.cpp
void systemCall(Cpu& cpu);
s32 signalAction(int sig, u32 act, u32 old);
bool connectResolver(int fd, const sockaddr* to, u32 size, int& result);  // dns.cpp
std::string guestPath(const char* path);  // /system/lib/..., the program: the host's file
extern u32 guestFreeFn;
bool start(const std::string& libs, const std::string& program, std::string& error, const std::string& appLibs = "");  // runs the guest linker and the helper program up to its park
u32 guestOpen(const char* path, std::string& error);  // dlopen in the guest
u32 guestSymbol(u32 handle, const char* name);
u32 guestAlloc(u32 size);           // memory of the host's for the guest (never freed)
std::unique_ptr<Cpu> adopt();       // a guest thread (stack, TLS) for a host thread the guest did not make
extern std::string libraryDir, programPath;
}  // namespace arm32
