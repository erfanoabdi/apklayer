/* What the host functions of the guest share (jni.cpp, gl.cpp, ndk.cpp): the words of a call, and numbers for 64-bit host values. */
#pragma once
#include "guest.h"
#include <jni.h>

namespace arm32 {
// the words of a call by AAPCS with soft floats: r0-r3, then the stack; 64-bit values start at an even word
struct Args {
    Cpu& c; int i = 1; u32 at = 0;  // at: a va_list in memory in place of registers
    explicit Args(Cpu& cpu, int first = 1) : c(cpu), i(first) {}
    u32 word() { if (at) { u32 v = load<u32>(at); at += 4; return v; } u32 v = i < 4 ? c.r(i) : load<u32>(c.r(13) + (i - 4) * 4); i++; return v; }
    u64 wide() { if (at) at = (at + 7) & ~7u; else i = (i + 1) & ~1; u64 lo = word(); return lo | (u64)word() << 32; }
};
// a guest number for a host pointer or id, and back. Shortcut: never freed, one entry per distinct host value (addresses are reused, so it stays small)
u32 handleOf(const void* p);
u64 handleValue(u32 h);
u64 handleOrNull(u32 h);  // the same for a word that may be anything (a struct to be filled)
template <class T> T valueOf(u32 h) { return (T)handleValue(h); }
JNIEnv* env();
extern JavaVM* vm;
extern u32 guestEnv, guestVm;
bool makeEnv();          // jni.cpp: the guest's JNIEnv and JavaVM, once
void guestFree(u32 p);
void* entryFor(const char* shorty, u32 fn);  // an x86-64 function for a guest JNI function; shorty: parameters, then the return type
void* entryOnLoad(u32 fn);
void* entry(const void* record, void* to);  // an x86-64 function that jumps to `to` with record in r11
void* entryActivity(u32 fn);  // input.cpp: for a library's ANativeActivity_onCreate
extern std::function<std::string(jmethodID)> shortyOf;  // for an id GetMethodID did not give

// functions the generated guest libraries call by a fixed svc number (gen.py)
struct NdkCall { const char* name; void (*run)(Cpu&); bool leaf; };  // leaf: never enters the guest
constexpr u32 kNdkCalls = 0x200000;
extern const NdkCall ndkCalls[];
extern const u32 ndkCount;
constexpr u32 kVkCalls = 0x300000;  // vulkan.cpp's, in the same way
extern const u32 vkCount;
const char* vkName(u32 index);
bool vkLeaf(u32 index);
void vkRun(Cpu& c, u32 index);
u32 svcStub(u32 number);  // a guest function for an svc number
u32 ndkStub(u32 index);  // a guest function for it beside the library's
void* ndkHost(u32 index);  // the host's function of ndkCalls[index], null when it has none
}  // namespace arm32
