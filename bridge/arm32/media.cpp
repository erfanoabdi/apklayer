/* libmediandk's functions with buffers or callbacks. A codec's buffers and an image's planes lie outside the window: the guest gets copies, written back when an
 * input buffer is queued. */
#include "ndk.h"

#include <map>
#include <mutex>

namespace arm32 {
#include "ndk_index.inc"
using P = void*;
constexpr int kUnknown = -10000;  // AMEDIA_ERROR_UNKNOWN
#define SPECIAL(name) void special_##name(Cpu& c)
#define W(i) (i < 4 ? c.r(i) : load<u32>(c.r(13) + (i - 4) * 4))
#define GET(name) void* f = ndkHost(i_##name); if (!f) return missing(c, i_##name, kUnknown)

static std::mutex lock;
struct Copy { void* bits = nullptr; u32 guest = 0; size_t size = 0; };
static std::map<std::pair<P, u64>, Copy> copies;  // of an object (codec, image, format), by buffer or plane
static u32 copyOf(P object, u64 key, void* bits, size_t size, bool fill)
{
    std::lock_guard<std::mutex> g(lock);
    Copy& k = copies[{object, key}];
    if (k.size < size || !k.guest) { guestFree(k.guest); k.guest = guestAlloc((u32)size + 1); k.size = size; }
    k.bits = bits;
    if (fill) memcpy(host(k.guest), bits, size);
    return k.guest;
}
static void forget(P object)
{
    std::lock_guard<std::mutex> g(lock);
    for (auto i = copies.lower_bound({object, 0}); i != copies.end() && i->first.first == object; i = copies.erase(i)) guestFree(i->second.guest);
}
constexpr u64 kInput = 1ull << 32;

static void buffer(Cpu& c, void* f, bool input)
{
    P codec = valueOf<P>(c.r(0));
    u32 i = c.r(1), to = c.r(2);
    size_t n = 0;
    void* p = ((P(*)(P, size_t, size_t*))f)(codec, i, &n);
    if (to) store<u32>(to, (u32)n);
    c.r(0) = p ? copyOf(codec, input ? kInput | i : i, p, n, !input) : 0;
}
SPECIAL(AMediaCodec_getInputBuffer) { GET(AMediaCodec_getInputBuffer); buffer(c, f, true); }
SPECIAL(AMediaCodec_getOutputBuffer) { GET(AMediaCodec_getOutputBuffer); buffer(c, f, false); }
SPECIAL(AMediaCodec_queueInputBuffer)  // codec, index, offset, size, time (on the stack, 8 bytes), flags
{
    GET(AMediaCodec_queueInputBuffer);
    P codec = valueOf<P>(c.r(0));
    u32 i = c.r(1), offset = c.r(2), n = c.r(3);
    {
        std::lock_guard<std::mutex> g(lock);
        auto k = copies.find({codec, kInput | i});
        if (k != copies.end() && (u64)offset + n <= k->second.size) memcpy((u8*)k->second.bits + offset, host(k->second.guest + offset), n);
    }
    c.r(0) = (u32)((int (*)(P, size_t, off_t, size_t, u64, u32))f)(codec, i, offset, n, load<u64>(c.r(13)), W(6));
}
SPECIAL(AMediaCodec_delete) { GET(AMediaCodec_delete); P codec = valueOf<P>(c.r(0)); c.r(0) = (u32)((int (*)(P))f)(codec); forget(codec); }

struct CodecCallbacks { u32 input, output, format, error, data; };
struct HostCallbacks { void *input, *output, *format, *error; };  // by value in memory, as the host's struct of 32 bytes
static void onInput(P codec, void* user, int i) { auto* k = (CodecCallbacks*)user; current().call(k->input, {handleOf(codec), k->data, (u32)i}); }
static void onOutput(P codec, void* user, int i, void* info)  // AMediaCodecBufferInfo: the same 24 bytes
{
    auto* k = (CodecCallbacks*)user;
    u32 g = guestAlloc(24);
    memcpy(host(g), info, 24);
    current().call(k->output, {handleOf(codec), k->data, (u32)i, g});
    guestFree(g);
}
static void onFormat(P codec, void* user, P format) { auto* k = (CodecCallbacks*)user; current().call(k->format, {handleOf(codec), k->data, handleOf(format)}); }
static void onError(P codec, void* user, int error, int action, const char* detail) { auto* k = (CodecCallbacks*)user; current().call(k->error, {handleOf(codec), k->data, (u32)error, (u32)action, text(detail)}); }
SPECIAL(AMediaCodec_setAsyncNotifyCallback)
{
    GET(AMediaCodec_setAsyncNotifyCallback);
    auto* k = new CodecCallbacks{c.r(1), c.r(2), c.r(3), W(4), W(5)};
    HostCallbacks h{k->input ? (P)onInput : nullptr, k->output ? (P)onOutput : nullptr, k->format ? (P)onFormat : nullptr, k->error ? (P)onError : nullptr};
    c.r(0) = (u32)((int (*)(P, HostCallbacks, void*))f)(valueOf<P>(c.r(0)), h, k);
}
static void onRendered(P codec, void* user, s64 media, s64 system) { auto* k = (Callback*)user; current().call(k->fn, {handleOf(codec), k->data, (u32)media, (u32)((u64)media >> 32), (u32)system, (u32)((u64)system >> 32)}); }
SPECIAL(AMediaCodec_setOnFrameRenderedCallback)
{
    GET(AMediaCodec_setOnFrameRenderedCallback);
    c.r(0) = (u32)((int (*)(P, void*, void*))f)(valueOf<P>(c.r(0)), c.r(1) ? (P)onRendered : nullptr, c.r(1) ? new Callback{c.r(1), c.r(2)} : nullptr);
}

SPECIAL(AMediaFormat_getBuffer)
{
    GET(AMediaFormat_getBuffer);
    P format = valueOf<P>(c.r(0));
    void* p = nullptr;
    size_t n = 0;
    u32 to = c.r(2), size = c.r(3);
    const char* name = host<char>(c.r(1));
    bool ok = ((bool (*)(P, const char*, void**, size_t*))f)(format, name, &p, &n);
    if (ok) { store<u32>(to, copyOf(format, std::hash<std::string>()(name), p, n, true)); store<u32>(size, (u32)n); }
    c.r(0) = ok;
}
SPECIAL(AMediaFormat_delete) { GET(AMediaFormat_delete); P format = valueOf<P>(c.r(0)); c.r(0) = (u32)((int (*)(P))f)(format); forget(format); }

// a data source of the app's: its functions share one word of context, set apart from them
struct Source { u32 data = 0, readAt = 0, size = 0, close = 0, available = 0; };
static Source& source(P s) { static std::map<P, Source*> made; std::lock_guard<std::mutex> g(lock); Source*& k = made[s]; if (!k) k = new Source; return *k; }
static ssize_t readAt(void* user, s64 offset, void* to, size_t n)
{
    auto* k = (Source*)user;
    u32 g = guestAlloc((u32)n + 1);
    s32 r = (s32)current().call(k->readAt, {k->data, 0, (u32)offset, (u32)((u64)offset >> 32), g, (u32)n});
    if (r > 0 && (size_t)r <= n) memcpy(to, host(g), (size_t)r);
    guestFree(g);
    return r;
}
static ssize_t sizeOf(void* user) { auto* k = (Source*)user; return (s32)current().call(k->size, {k->data}); }
static void closed(void* user) { auto* k = (Source*)user; current().call(k->close, {k->data}); }
static ssize_t available(void* user, s64 offset) { auto* k = (Source*)user; return (s32)current().call(k->available, {k->data, 0, (u32)offset, (u32)((u64)offset >> 32)}); }
SPECIAL(AMediaDataSource_setUserdata) { GET(AMediaDataSource_setUserdata); P s = valueOf<P>(c.r(0)); auto& k = source(s); k.data = c.r(1); ((void (*)(P, void*))f)(s, &k); }
static void setSource(Cpu& c, void* f, u32 Source::*slot, void* callback)
{
    P s = valueOf<P>(c.r(0));
    auto& k = source(s);
    k.*slot = c.r(1);
    if (void* user = ndkHost(i_AMediaDataSource_setUserdata)) ((void (*)(P, void*))user)(s, &k);  // an app may set none
    ((void (*)(P, void*))f)(s, c.r(1) ? callback : nullptr);
}
SPECIAL(AMediaDataSource_setReadAt) { GET(AMediaDataSource_setReadAt); setSource(c, f, &Source::readAt, (P)readAt); }
SPECIAL(AMediaDataSource_setGetSize) { GET(AMediaDataSource_setGetSize); setSource(c, f, &Source::size, (P)sizeOf); }
SPECIAL(AMediaDataSource_setClose) { GET(AMediaDataSource_setClose); setSource(c, f, &Source::close, (P)closed); }
SPECIAL(AMediaDataSource_setGetAvailableSize) { GET(AMediaDataSource_setGetAvailableSize); setSource(c, f, &Source::available, (P)available); }

SPECIAL(AImage_getPlaneData)
{
    GET(AImage_getPlaneData);
    P image = valueOf<P>(c.r(0));
    u32 plane = c.r(1), to = c.r(2), size = c.r(3);
    void* p = nullptr;
    int n = 0, r = ((int (*)(P, int, void**, int*))f)(image, (int)plane, &p, &n);
    if (!r) { store<u32>(to, copyOf(image, plane, p, (size_t)n, true)); store<u32>(size, (u32)n); }
    c.r(0) = (u32)r;
}
SPECIAL(AImage_delete) { GET(AImage_delete); P image = valueOf<P>(c.r(0)); forget(image); ((void (*)(P))f)(image); }
SPECIAL(AImage_deleteAsync) { GET(AImage_deleteAsync); P image = valueOf<P>(c.r(0)); forget(image); ((void (*)(P, int))f)(image, (int)c.r(1)); }

struct Listener { void *user, *callback; };
static void onImage(void* user, P reader) { auto* k = (Callback*)user; current().call(k->fn, {k->data, handleOf(reader)}); }
static void onRemoved(void* user, P reader, P hardware) { auto* k = (Callback*)user; current().call(k->fn, {k->data, handleOf(reader), handleOf(hardware)}); }
static void listen(Cpu& c, void* f, void* callback)
{
    u32 l = c.r(1), fn = l ? load<u32>(l + 4) : 0;
    Listener h{fn ? new Callback{fn, load<u32>(l)} : nullptr, fn ? callback : nullptr};
    c.r(0) = (u32)((int (*)(P, void*))f)(valueOf<P>(c.r(0)), l ? &h : nullptr);
}
SPECIAL(AImageReader_setImageListener) { GET(AImageReader_setImageListener); listen(c, f, (P)onImage); }
SPECIAL(AImageReader_setBufferRemovedListener) { GET(AImageReader_setBufferRemovedListener); listen(c, f, (P)onRemoved); }
}  // namespace arm32
