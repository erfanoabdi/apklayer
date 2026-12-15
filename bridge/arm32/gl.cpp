/* The EGL and GLES functions whose arguments need more than a conversion by type (the rest is generated: gen.py). A pointer argument may be an
 * offset into a bound buffer; arrays of pointers have 32-bit elements; the driver's memory lies outside the guest's window, so a mapped buffer is a copy. */
#include "ndk.h"

#include <atomic>
#include <mutex>
#include <string>
#include <unordered_map>

namespace arm32 {
#include "ndk_index.inc"
#define HOST(name, ret, ...) ((ret(*)(__VA_ARGS__))ndkHost(i_##name))
using P = void*;
static s32 integer(u32 what) { s32 v = 0; if (void* f = ndkHost(i_glGetIntegerv)) ((void (*)(u32, s32*))f)(what, &v); return v; }

// --- a pointer, or an offset into the buffer bound there
static std::atomic<bool> pixelBuffers;  // a pixel pack/unpack buffer was ever bound: only then ask (an ES2 context does not know the question)
enum { kArray = 0x8894, kElement = 0x8895, kPack = 0x88ED, kUnpack = 0x88EF };
static void* place(u32 v, u32 binding)
{
    if (!v || !allowed(v, 1, 0)) return (void*)(uintptr_t)v;  // not guest memory: an offset
    if ((binding == kPack || binding == kUnpack) && !pixelBuffers) return host(v);
    return integer(binding) ? (void*)(uintptr_t)v : host(v);
}
void special_glBindBuffer(Cpu& c)
{
    if ((c.r(0) == 0x88EB || c.r(0) == 0x88EC) && c.r(1)) pixelBuffers = true;
    HOST(glBindBuffer, void, u32, u32)(c.r(0), c.r(1));
}
void special_glGetIntegerv(Cpu& c) { HOST(glGetIntegerv, void, u32, P)(c.r(0), hostOrNull(c.r(1))); }

#define W(i) (i < 4 ? c.r(i) : load<u32>(c.r(13) + (i - 4) * 4))
#define SPECIAL(name) void special_##name(Cpu& c)
#define CALLS(name, ...) { void* f = ndkHost(i_##name); if (!f) return missing(c, i_##name); __VA_ARGS__; }
// N words of which number K (0-based) is the pointer or offset
template <int N, int K> static void placed(Cpu& c, u32 index, u32 binding)
{
    void* f = ndkHost(index);
    if (!f) return missing(c, index);
    u64 v[12] = {};
    for (int i = 0; i < N; i++) v[i] = W(i);
    v[K] = (u64)place((u32)v[K], binding);
    ((void (*)(u64, u64, u64, u64, u64, u64, u64, u64, u64, u64, u64, u64))f)(v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8], v[9], v[10], v[11]);
}
#define PLACED(name, n, k, binding) SPECIAL(name) { placed<n, k>(c, i_##name, binding); }
// gen.py reads the SPECIAL(...) names; those made by macros are listed here:
// SPECIAL(glBindBuffer) SPECIAL(glGetIntegerv)
// SPECIAL(glVertexAttribPointer) SPECIAL(glVertexAttribIPointer) SPECIAL(glVertexPointer) SPECIAL(glColorPointer) SPECIAL(glNormalPointer) SPECIAL(glTexCoordPointer)
// SPECIAL(glPointSizePointerOES) SPECIAL(glMatrixIndexPointerOES) SPECIAL(glWeightPointerOES) SPECIAL(glDrawElements) SPECIAL(glDrawRangeElements)
// SPECIAL(glDrawElementsInstanced) SPECIAL(glDrawElementsInstancedEXT) SPECIAL(glDrawElementsInstancedANGLE) SPECIAL(glDrawElementsInstancedNV)
// SPECIAL(glDrawElementsBaseVertex) SPECIAL(glDrawElementsBaseVertexEXT) SPECIAL(glDrawElementsBaseVertexOES) SPECIAL(glDrawElementsInstancedBaseVertex)
// SPECIAL(glDrawElementsInstancedBaseVertexEXT) SPECIAL(glDrawElementsInstancedBaseVertexOES) SPECIAL(glDrawRangeElementsBaseVertex)
// SPECIAL(glDrawRangeElementsBaseVertexEXT) SPECIAL(glDrawRangeElementsBaseVertexOES) SPECIAL(glDrawArraysIndirect) SPECIAL(glDrawElementsIndirect)
// SPECIAL(glMultiDrawArraysIndirectEXT) SPECIAL(glMultiDrawElementsIndirectEXT)
// SPECIAL(glTexImage2D) SPECIAL(glTexSubImage2D) SPECIAL(glTexImage3D) SPECIAL(glTexImage3DOES) SPECIAL(glTexSubImage3D) SPECIAL(glTexSubImage3DOES)
// SPECIAL(glCompressedTexImage2D) SPECIAL(glCompressedTexSubImage2D) SPECIAL(glCompressedTexImage3D) SPECIAL(glCompressedTexImage3DOES)
// SPECIAL(glCompressedTexSubImage3D) SPECIAL(glCompressedTexSubImage3DOES) SPECIAL(glReadPixels) SPECIAL(glReadnPixels) SPECIAL(glReadnPixelsEXT) SPECIAL(glReadnPixelsKHR)
// SPECIAL(glMapBufferRangeEXT) SPECIAL(glUnmapBufferOES) SPECIAL(glFlushMappedBufferRangeEXT) SPECIAL(glGetBufferPointervOES) SPECIAL(glGetPointervKHR)
// SPECIAL(glCreateShaderProgramvEXT) SPECIAL(glMultiDrawElementsBaseVertexEXT) SPECIAL(glDebugMessageCallback) SPECIAL(glDebugMessageCallbackKHR)
// SPECIAL(eglCreatePlatformPixmapSurface)
PLACED(glVertexAttribPointer, 6, 5, kArray) PLACED(glVertexAttribIPointer, 5, 4, kArray) PLACED(glVertexPointer, 4, 3, kArray) PLACED(glColorPointer, 4, 3, kArray)
PLACED(glNormalPointer, 3, 2, kArray) PLACED(glTexCoordPointer, 4, 3, kArray) PLACED(glPointSizePointerOES, 3, 2, kArray) PLACED(glMatrixIndexPointerOES, 4, 3, kArray)
PLACED(glWeightPointerOES, 4, 3, kArray)
PLACED(glDrawElements, 4, 3, kElement) PLACED(glDrawRangeElements, 6, 5, kElement) PLACED(glDrawElementsInstanced, 5, 3, kElement) PLACED(glDrawElementsInstancedEXT, 5, 3, kElement)
PLACED(glDrawElementsInstancedANGLE, 5, 3, kElement) PLACED(glDrawElementsInstancedNV, 5, 3, kElement) PLACED(glDrawElementsBaseVertex, 5, 3, kElement)
PLACED(glDrawElementsBaseVertexEXT, 5, 3, kElement) PLACED(glDrawElementsBaseVertexOES, 5, 3, kElement) PLACED(glDrawElementsInstancedBaseVertex, 6, 3, kElement)
PLACED(glDrawElementsInstancedBaseVertexEXT, 6, 3, kElement) PLACED(glDrawElementsInstancedBaseVertexOES, 6, 3, kElement) PLACED(glDrawRangeElementsBaseVertex, 7, 5, kElement)
PLACED(glDrawRangeElementsBaseVertexEXT, 7, 5, kElement) PLACED(glDrawRangeElementsBaseVertexOES, 7, 5, kElement)
PLACED(glTexImage2D, 9, 8, kUnpack) PLACED(glTexSubImage2D, 9, 8, kUnpack) PLACED(glTexImage3D, 10, 9, kUnpack) PLACED(glTexImage3DOES, 10, 9, kUnpack)
PLACED(glTexSubImage3D, 11, 10, kUnpack) PLACED(glTexSubImage3DOES, 11, 10, kUnpack) PLACED(glCompressedTexImage2D, 8, 7, kUnpack) PLACED(glCompressedTexSubImage2D, 9, 8, kUnpack)
PLACED(glCompressedTexImage3D, 9, 8, kUnpack) PLACED(glCompressedTexImage3DOES, 9, 8, kUnpack) PLACED(glCompressedTexSubImage3D, 11, 10, kUnpack)
PLACED(glCompressedTexSubImage3DOES, 11, 10, kUnpack)
PLACED(glReadPixels, 7, 6, kPack) PLACED(glReadnPixels, 8, 7, kPack) PLACED(glReadnPixelsEXT, 8, 7, kPack) PLACED(glReadnPixelsKHR, 8, 7, kPack)
SPECIAL(glDrawArraysIndirect) CALLS(glDrawArraysIndirect, ((void (*)(u32, u64))f)(c.r(0), c.r(1)))  // ES: always a buffer's offset
SPECIAL(glDrawElementsIndirect) CALLS(glDrawElementsIndirect, ((void (*)(u32, u32, u64))f)(c.r(0), c.r(1), c.r(2)))
SPECIAL(glMultiDrawArraysIndirectEXT) CALLS(glMultiDrawArraysIndirectEXT, ((void (*)(u32, u64, u32, u32))f)(c.r(0), c.r(1), c.r(2), c.r(3)))
SPECIAL(glMultiDrawElementsIndirectEXT) CALLS(glMultiDrawElementsIndirectEXT, ((void (*)(u32, u32, u64, u32, u32))f)(c.r(0), c.r(1), c.r(2), c.r(3), W(4)))

// --- arrays of pointers
static std::vector<void*> pointers(u32 a, u32 n) { std::vector<void*> v(n); for (u32 i = 0; i < n; i++) v[i] = hostOrNull(load<u32>(a + i * 4)); return v; }
SPECIAL(glShaderSource) CALLS(glShaderSource, auto s = pointers(c.r(2), c.r(1)); ((void (*)(u32, u32, P, P))f)(c.r(0), c.r(1), s.data(), hostOrNull(c.r(3))))
SPECIAL(glCreateShaderProgramv) CALLS(glCreateShaderProgramv, auto s = pointers(c.r(2), c.r(1)); c.r(0) = ((u32(*)(u32, u32, P))f)(c.r(0), c.r(1), s.data()))
SPECIAL(glCreateShaderProgramvEXT) CALLS(glCreateShaderProgramvEXT, auto s = pointers(c.r(2), c.r(1)); c.r(0) = ((u32(*)(u32, u32, P))f)(c.r(0), c.r(1), s.data()))
SPECIAL(glTransformFeedbackVaryings) CALLS(glTransformFeedbackVaryings, auto s = pointers(c.r(2), c.r(1)); ((void (*)(u32, u32, P, u32))f)(c.r(0), c.r(1), s.data(), c.r(3)))
SPECIAL(glGetUniformIndices) CALLS(glGetUniformIndices, auto s = pointers(c.r(2), c.r(1)); ((void (*)(u32, u32, P, P))f)(c.r(0), c.r(1), s.data(), host(c.r(3))))
static std::vector<void*> places(u32 a, u32 n) { std::vector<void*> v(n); for (u32 i = 0; i < n; i++) v[i] = place(load<u32>(a + i * 4), kElement); return v; }
SPECIAL(glMultiDrawElementsEXT) CALLS(glMultiDrawElementsEXT, auto s = places(c.r(3), W(4)); ((void (*)(u32, P, u32, P, u32))f)(c.r(0), host(c.r(1)), c.r(2), s.data(), W(4)))
SPECIAL(glMultiDrawElementsBaseVertexEXT)
    CALLS(glMultiDrawElementsBaseVertexEXT, auto s = places(c.r(3), W(4)); ((void (*)(u32, P, u32, P, u32, P))f)(c.r(0), host(c.r(1)), c.r(2), s.data(), W(4), host(W(5))))

// --- mapped buffers: the guest works on a copy, written back at the flush or unmap
struct Mapping { u32 guest, size, access; };
static std::mutex mapLock;
static std::unordered_map<void*, Mapping> mappings;  // by the driver's address
enum { kMapRead = 1, kMapWrite = 2, kInvalidateRange = 4, kInvalidateBuffer = 8, kFlushExplicit = 16, kUnsynchronized = 32 };
static u32 mapped(void* p, u32 size, u32 access, bool fill)
{
    if (!p) return 0;
    u32 g = guestAlloc(size ? size : 1);
    if (fill) memcpy(host(g), p, size);
    std::lock_guard<std::mutex> l(mapLock);
    mappings[p] = {g, size, access};
    return g;
}
static void* driverPointer(u32 target)
{
    void *p = nullptr, *f = ndkHost(i_glGetBufferPointerv);
    if (!f) f = ndkHost(i_glGetBufferPointervOES);
    if (f) ((void (*)(u32, u32, void**))f)(target, 0x88BD /* BUFFER_MAP_POINTER */, &p);
    return p;
}
static void mapRange(Cpu& c, u32 index)
{
    void* f = ndkHost(index);
    if (!f) return missing(c, index);
    u32 access = c.r(3), ask = access;
    bool discards = access & (kInvalidateRange | kInvalidateBuffer), fill = access & kMapRead;
    if (!discards && !(access & (kMapRead | kFlushExplicit))) { ask = (access & ~kUnsynchronized) | kMapRead; fill = true; }  // the whole copy goes back: it must hold what was there
    void* p = ((void* (*)(u32, long, long, u32))f)(c.r(0), (s32)c.r(1), (s32)c.r(2), ask);
    c.r(0) = mapped(p, c.r(2), access, fill);
}
SPECIAL(glMapBufferRange) { mapRange(c, i_glMapBufferRange); }
SPECIAL(glMapBufferRangeEXT) { mapRange(c, i_glMapBufferRangeEXT); }
SPECIAL(glMapBufferOES)
CALLS(glMapBufferOES, s32 size = 0; u32 t = c.r(0); HOST(glGetBufferParameteriv, void, u32, u32, s32*)(t, 0x8764 /* BUFFER_SIZE */, &size);
      // write-only: what the app leaves alone would be lost, unless it can be read: ask for both where ES3 has a way
      void* range = ndkHost(i_glMapBufferRange); void* p = range ? ((void* (*)(u32, long, long, u32))range)(t, 0, size, kMapRead | kMapWrite) : nullptr; bool fill = p;
      if (!p) p = ((void* (*)(u32, u32))f)(t, c.r(1)); c.r(0) = mapped(p, (u32)size, kMapWrite, fill))
static void unmap(Cpu& c, u32 index)
{
    void *f = ndkHost(index), *p = driverPointer(c.r(0));
    if (!f) return missing(c, index);
    Mapping m{};
    { std::lock_guard<std::mutex> l(mapLock); auto i = mappings.find(p); if (i != mappings.end()) m = i->second, mappings.erase(i); }
    if (m.guest && (m.access & kMapWrite) && !(m.access & kFlushExplicit)) memcpy(p, host(m.guest), m.size);
    u32 r = ((u8(*)(u32))f)(c.r(0));
    guestFree(m.guest);
    c.r(0) = r;
}
SPECIAL(glUnmapBuffer) { unmap(c, i_glUnmapBuffer); }
SPECIAL(glUnmapBufferOES) { unmap(c, i_glUnmapBufferOES); }
static void flush(Cpu& c, u32 index)
{
    void *f = ndkHost(index), *p = driverPointer(c.r(0));
    if (!f) return missing(c, index);
    {
        std::lock_guard<std::mutex> l(mapLock);
        auto i = mappings.find(p);
        if (i != mappings.end() && (u64)c.r(1) + c.r(2) <= i->second.size) memcpy((u8*)p + c.r(1), host(i->second.guest + c.r(1)), c.r(2));
    }
    ((void (*)(u32, long, long))f)(c.r(0), (s32)c.r(1), (s32)c.r(2));
}
SPECIAL(glFlushMappedBufferRange) { flush(c, i_glFlushMappedBufferRange); }
SPECIAL(glFlushMappedBufferRangeEXT) { flush(c, i_glFlushMappedBufferRangeEXT); }
static void bufferPointer(Cpu& c) { void* p = driverPointer(c.r(0)); std::lock_guard<std::mutex> l(mapLock); auto i = mappings.find(p); store<u32>(c.r(2), i == mappings.end() ? 0 : i->second.guest); }
SPECIAL(glGetBufferPointerv) { bufferPointer(c); }
SPECIAL(glGetBufferPointervOES) { bufferPointer(c); }

// --- pointers handed back: what the guest set, or an offset
static u32 back(void* p) { u64 d = (u64)p - (u64)base; return d >> 32 ? (u32)(uintptr_t)p : (u32)d; }
SPECIAL(glGetVertexAttribPointerv) CALLS(glGetVertexAttribPointerv, void* p = nullptr; ((void (*)(u32, u32, void**))f)(c.r(0), c.r(1), &p); store<u32>(c.r(2), back(p)))
SPECIAL(glGetPointerv) CALLS(glGetPointerv, void* p = nullptr; ((void (*)(u32, void**))f)(c.r(0), &p); store<u32>(c.r(1), back(p)))
SPECIAL(glGetPointervKHR) CALLS(glGetPointervKHR, void* p = nullptr; ((void (*)(u32, void**))f)(c.r(0), &p); store<u32>(c.r(1), back(p)))
SPECIAL(glDebugMessageCallback) { (void)c; }  // the driver's messages: not passed on
SPECIAL(glDebugMessageCallbackKHR) { (void)c; }

// --- strings. GL_EXT_buffer_storage is hidden: its persistent mappings cannot be copies
constexpr const char* kHidden = "GL_EXT_buffer_storage";
SPECIAL(glGetString)
CALLS(glGetString, u32 what = c.r(0); const char* s = ((const char* (*)(u32))f)(what); std::string t = s ? s : "";
      if (what == 0x1F03 /* EXTENSIONS */) if (size_t i = t.find(kHidden); i != t.npos) t.erase(i, strlen(kHidden));
      c.r(0) = s ? text(t.c_str()) : 0)
SPECIAL(glGetStringi)
CALLS(glGetStringi, const char* s = ((const char* (*)(u32, u32))f)(c.r(0), c.r(1)); c.r(0) = s ? text(strcmp(s, kHidden) ? s : "GL_OES_element_index_uint") : 0)

// --- EGL
static void configs(Cpu& c, bool choose)
{
    u32 d = c.r(0), in = c.r(1), out = choose ? c.r(2) : c.r(1), n = choose ? c.r(3) : c.r(2), count = choose ? W(4) : c.r(3);
    std::vector<void*> v(n + 1);
    s32 got = 0;
    void* to = out ? v.data() : nullptr;
    u32 r = choose ? HOST(eglChooseConfig, u32, P, P, P, s32, s32*)(valueOf<P>(d), hostOrNull(in), to, (s32)n, &got) : HOST(eglGetConfigs, u32, P, P, s32, s32*)(valueOf<P>(d), to, (s32)n, &got);
    if (r && out) for (s32 i = 0; i < got && i < (s32)n; i++) store<u32>(out + (u32)i * 4, handleOf(v[(size_t)i]));
    if (r && count) store<s32>(count, got);
    c.r(0) = r;
}
SPECIAL(eglChooseConfig) { configs(c, true); }
SPECIAL(eglGetConfigs) { configs(c, false); }
static std::vector<long> attributes(u32 a) { std::vector<long> v; if (a) for (;; a += 8) { s32 k = load<s32>(a); v.push_back(k); if (k == 0x3038) break; v.push_back(load<s32>(a + 4)); } return v; }
#define ATTRS(i) auto v = attributes(W(i)); P at = v.empty() ? nullptr : v.data()
SPECIAL(eglCreateImage) CALLS(eglCreateImage, ATTRS(4); c.r(0) = handleOf(((P(*)(P, P, u32, P, P))f)(valueOf<P>(c.r(0)), valueOf<P>(c.r(1)), c.r(2), valueOf<P>(c.r(3)), at)))
SPECIAL(eglGetPlatformDisplay) CALLS(eglGetPlatformDisplay, ATTRS(2); c.r(0) = handleOf(((P(*)(u32, P, P))f)(c.r(0), valueOf<P>(c.r(1)), at)))
SPECIAL(eglCreatePlatformWindowSurface) CALLS(eglCreatePlatformWindowSurface, ATTRS(3); c.r(0) = handleOf(((P(*)(P, P, P, P))f)(valueOf<P>(c.r(0)), valueOf<P>(c.r(1)), valueOf<P>(c.r(2)), at)))
SPECIAL(eglCreatePlatformPixmapSurface) { c.r(0) = 0; }  // Android has no pixmaps
SPECIAL(eglCreatePlatformWindowSurfaceEXT)
CALLS(eglCreatePlatformWindowSurfaceEXT, c.r(0) = handleOf(((P(*)(P, P, P, P))f)(valueOf<P>(c.r(0)), valueOf<P>(c.r(1)), valueOf<P>(c.r(2)), hostOrNull(c.r(3)))))
SPECIAL(eglCreateSync) CALLS(eglCreateSync, ATTRS(2); c.r(0) = handleOf(((P(*)(P, u32, P))f)(valueOf<P>(c.r(0)), c.r(1), at)))
SPECIAL(eglGetSyncAttrib) CALLS(eglGetSyncAttrib, long v = 0; u32 r = ((u32(*)(P, P, s32, long*))f)(valueOf<P>(c.r(0)), valueOf<P>(c.r(1)), (s32)c.r(2), &v); if (r) store<s32>(c.r(3), (s32)v); c.r(0) = r)
SPECIAL(eglGetProcAddress)
{
    const char* name = host<char>(c.r(0));
    c.r(0) = ndkAddress(name);
    if (!c.r(0) && getenv("APKLAYER_ARM32_TRACE")) fprintf(stderr, "arm32: eglGetProcAddress %s: none\n", name);
}
}  // namespace arm32
