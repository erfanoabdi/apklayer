/* AAudio's functions with callbacks: the stream's buffer lies outside the window, so the guest works on a copy. */
#include "ndk.h"

namespace arm32 {
#include "ndk_index.inc"
using P = void*;
#define SPECIAL(name) void special_##name(Cpu& c)
struct AudioCallback { u32 fn, data, buffer, size; };
static int number(P stream, u32 index) { void* f = ndkHost(index); return f ? ((int (*)(P))f)(stream) : 0; }
static int onData(P stream, void* user, void* audio, int frames)
{
    auto* k = (AudioCallback*)user;  // one stream's, and its callbacks do not overlap
    static const int bytes[] = {2, 2, 4, 3, 4};  // AAUDIO_FORMAT_UNSPECIFIED, PCM_I16, PCM_FLOAT, PCM_I24_PACKED, PCM_I32
    int format = number(stream, i_AAudioStream_getFormat);
    u32 n = (u32)(frames * number(stream, i_AAudioStream_getChannelCount) * (format >= 0 && format < 5 ? bytes[format] : 1));
    bool input = number(stream, i_AAudioStream_getDirection) == 1;
    if (n > k->size) { guestFree(k->buffer); k->buffer = guestAlloc(n); k->size = n; }
    if (input) memcpy(host(k->buffer), audio, n);
    else memset(host(k->buffer), 0, n);
    int r = (int)current().call(k->fn, {handleOf(stream), k->data, k->buffer, (u32)frames});
    if (!input) memcpy(audio, host(k->buffer), n);
    return r;
}
static void onError(P stream, void* user, int error) { auto* k = (AudioCallback*)user; current().call(k->fn, {handleOf(stream), k->data, (u32)error}); }
static void set(Cpu& c, u32 index, void* callback)
{
    void* f = ndkHost(index);
    if (!f) return missing(c, index);
    ((void (*)(P, void*, void*))f)(valueOf<P>(c.r(0)), c.r(1) ? callback : nullptr, c.r(1) ? new AudioCallback{c.r(1), c.r(2), 0, 0} : nullptr);
}
SPECIAL(AAudioStreamBuilder_setDataCallback) { set(c, i_AAudioStreamBuilder_setDataCallback, (void*)onData); }
SPECIAL(AAudioStreamBuilder_setErrorCallback) { set(c, i_AAudioStreamBuilder_setErrorCallback, (void*)onError); }
}  // namespace arm32
