/* Shared by the generated NDK functions and those written by hand (gl.cpp, ndk.cpp). */
#pragma once
#include "abi.h"

namespace arm32 {
inline void* handle(Args& a) { return valueOf<void*>(a.word()); }
inline float real(Args& a) { u32 w = a.word(); float f; memcpy(&f, &w, 4); return f; }
inline void giveReal(Cpu& c, float f) { u32 w; memcpy(&w, &f, 4); c.r(0) = w; }
inline void wide(Cpu& c, long v) { c.r(0) = (u32)v; c.r(1) = (u32)((u64)v >> 32); }
u32 text(const char* s);                    // a host string in guest memory, one copy per distinct text (never freed)
void missing(Cpu& c, u32 index);            // the host has no such function: said once, 0 returned
u32 ndkAddress(const char* name);           // eglGetProcAddress: a guest function for it, 0 when the host has none
}  // namespace arm32
