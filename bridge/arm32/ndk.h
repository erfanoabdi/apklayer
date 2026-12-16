/* Shared by the generated NDK functions and those written by hand (gl.cpp, ndk.cpp). */
#pragma once
#include "abi.h"

namespace arm32 {
inline void* handle(Args& a) { return valueOf<void*>(a.word()); }
inline float real(Args& a) { u32 w = a.word(); float f; memcpy(&f, &w, 4); return f; }
inline double realWide(Args& a) { u64 w = a.wide(); double f; memcpy(&f, &w, 8); return f; }
inline void giveReal(Cpu& c, float f) { u32 w; memcpy(&w, &f, 4); c.r(0) = w; }
inline void wide(Cpu& c, long v) { c.r(0) = (u32)v; c.r(1) = (u32)((u64)v >> 32); }
u32 text(const char* s);                    // a host string in guest memory, one copy per distinct text (never freed)
void missing(Cpu& c, u32 index, int answer = 0);  // the host has no such function: said once, answer returned
void* hostSymbol(const char* name);         // a function or variable of the host's NDK libraries, or null
u32 ndkAddress(const char* name);           // eglGetProcAddress: a guest function for it, 0 when the host has none
// a guest function and its word of context behind a host callback. Shortcut: never freed, as a late callback may still use it
struct Callback { u32 fn, data; };
int onLooperEvent(int fd, int events, void* record);  // looper.cpp: the host's looper callback for a guest one, and what it takes
void* looperRecord(u32 fn, u32 data);
inline u32 guestOf(const void* p) { u64 a = (u64)p - (u64)base; return a >> 32 ? 0 : (u32)a; }  // 0: not in the window
}  // namespace arm32
