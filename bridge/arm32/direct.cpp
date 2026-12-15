/* Java's off-heap memory (direct ByteBuffers) comes from the guest window, so GetDirectBufferAddress has an address for the guest: jdk.internal.misc.Unsafe's
 * three allocation natives are registered again over the guest's malloc. Memory Java took before the guest started stays where it is. */
#include "guest.h"
#include "abi.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <jni.h>

namespace arm32 {
// 16-byte aligned as glibc's (the guest's malloc gives 8); the words before it: the guest's pointer, the size
static jlong JNICALL take(JNIEnv*, jobject, jlong size)
{
    if (size > 0 && size < 1ll << 30)
        if (u32 p = guestAlloc((u32)size + 24)) {
            u32 at = (p + 8 + 15) & ~15u;
            store<u32>(at - 8, p);
            store<u32>(at - 4, (u32)size);
            return (jlong)host(at);
        }
    return (jlong)malloc((size_t)size);  // too large for the window: the JVM's own memory, which the guest cannot see
}
static bool ours(jlong p) { return (u64)p - (u64)base < 1ull << 32; }
static void JNICALL give(JNIEnv*, jobject, jlong p)
{
    if (ours(p)) guestFree(load<u32>((u32)((u64)p - (u64)base) - 8));
    else free((void*)p);
}
static jlong JNICALL change(JNIEnv* e, jobject o, jlong p, jlong size)
{
    if (!p) return take(e, o, size);
    if (!ours(p)) return (jlong)realloc((void*)p, (size_t)size);
    jlong q = take(e, o, size);
    if (!q) return 0;
    memcpy((void*)q, (void*)p, std::min((size_t)size, (size_t)load<u32>((u32)((u64)p - (u64)base) - 4)));
    give(e, o, p);
    return q;
}

void directBuffers(JNIEnv* e)
{
    JNINativeMethod m[] = {{(char*)"allocateMemory0", (char*)"(J)J", (void*)take}, {(char*)"reallocateMemory0", (char*)"(JJ)J", (void*)change}, {(char*)"freeMemory0", (char*)"(J)V", (void*)give}};
    jclass c = e->FindClass("jdk/internal/misc/Unsafe");
    if (c && !e->RegisterNatives(c, m, 3)) return;
    e->ExceptionClear();
    fprintf(stderr, "arm32: direct buffers stay outside the guest's memory\n");
}
}  // namespace arm32
