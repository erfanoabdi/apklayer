/* libcamera2ndk's functions with callbacks, lists and metadata entries. */
#include "ndk.h"

#include <map>
#include <mutex>

namespace arm32 {
#include "ndk_index.inc"
using P = void*;
constexpr int kUnknown = -10000;  // ACAMERA_ERROR_UNKNOWN
#define SPECIAL(name) void special_##name(Cpu& c)
#define W(i) (i < 4 ? c.r(i) : load<u32>(c.r(13) + (i - 4) * 4))
#define GET(name) void* f = ndkHost(i_##name); if (!f) return missing(c, i_##name, kUnknown)
#define HI(v) (u32)((u64)(v) >> 32)

// a guest struct of callbacks {context, functions...} and the host's made for it. Kept: the manager compares them when one is taken back
struct Callbacks { u32 fn[8]; void* host[8]; };
static std::mutex lock;
static void* callbacks(u32 g, std::initializer_list<void*> functions)
{
    static std::map<std::vector<u32>, Callbacks*> made;
    if (!g) return nullptr;
    std::vector<u32> key(host<u32>(g), host<u32>(g) + functions.size() + 1);
    key.push_back((u32)(uintptr_t)*functions.begin());
    std::lock_guard<std::mutex> l(lock);
    Callbacks*& k = made[key];
    if (k) return k->host;
    k = new Callbacks{};
    memcpy(k->fn, host(g), (functions.size() + 1) * 4);
    k->host[0] = k;
    size_t i = 1;
    for (void* f : functions) { k->host[i] = k->fn[i] ? f : nullptr; i++; }
    return k->host;
}
static Callbacks* of(void* user) { return (Callbacks*)user; }
template <int I> static void one(void* user, P object) { auto* k = of(user); current().call(k->fn[I], {k->fn[0], handleOf(object)}); }
template <int I> static void named(void* user, const char* id) { auto* k = of(user); current().call(k->fn[I], {k->fn[0], text(id)}); }
static void deviceError(void* user, P device, int error) { auto* k = of(user); current().call(k->fn[2], {k->fn[0], handleOf(device), (u32)error}); }

// copies of metadata entries, as long as their owner
static std::map<P, std::vector<u32>> entries;
static void drop(P owner)
{
    std::vector<u32> old;
    { std::lock_guard<std::mutex> l(lock); auto i = entries.find(owner); if (i == entries.end()) return; old = std::move(i->second); entries.erase(i); }
    for (u32 p : old) guestFree(p);
}
static u32 keep(P owner, const void* data, size_t n)
{
    u32 g = guestAlloc((u32)n + 1);
    memcpy(host(g), data, n);
    std::lock_guard<std::mutex> l(lock);
    entries[owner].push_back(g);
    return g;
}
struct Entry { u32 tag; u8 type; u32 count; const void* data; };
static void entry(Cpu& c, void* f)
{
    P owner = valueOf<P>(c.r(0));
    u32 to = c.r(2);
    Entry e{};
    int r = ((int (*)(P, u32, Entry*))f)(owner, c.r(1), &e);
    static const u32 size[] = {1, 4, 4, 8, 8, 8};  // byte, int32, float, int64, double, rational
    if (!r) { store<u32>(to, e.tag); store<u32>(to + 4, e.type); store<u32>(to + 8, e.count); store<u32>(to + 12, e.data ? keep(owner, e.data, (size_t)e.count * (e.type < 6 ? size[e.type] : 1)) : 0); }
    c.r(0) = (u32)r;
}
static void tags(Cpu& c, void* f)
{
    P owner = valueOf<P>(c.r(0));
    u32 count = c.r(1), to = c.r(2);
    int n = 0;
    const u32* t = nullptr;
    int r = ((int (*)(P, int*, const u32**))f)(owner, &n, &t);
    if (!r) { store<u32>(count, (u32)n); store<u32>(to, keep(owner, t, (size_t)n * 4)); }
    c.r(0) = (u32)r;
}
SPECIAL(ACameraMetadata_getConstEntry) { GET(ACameraMetadata_getConstEntry); entry(c, f); }
SPECIAL(ACaptureRequest_getConstEntry) { GET(ACaptureRequest_getConstEntry); entry(c, f); }
SPECIAL(ACameraMetadata_getAllTags) { GET(ACameraMetadata_getAllTags); tags(c, f); }
SPECIAL(ACaptureRequest_getAllTags) { GET(ACaptureRequest_getAllTags); tags(c, f); }
SPECIAL(ACameraMetadata_free) { GET(ACameraMetadata_free); P m = valueOf<P>(c.r(0)); drop(m); ((void (*)(P))f)(m); }
SPECIAL(ACaptureRequest_free) { GET(ACaptureRequest_free); P m = valueOf<P>(c.r(0)); drop(m); ((void (*)(P))f)(m); }

struct IdList { int count; const char** ids; };
static std::map<u32, IdList*> lists;
SPECIAL(ACameraManager_getCameraIdList)
{
    GET(ACameraManager_getCameraIdList);
    u32 to = c.r(1);
    IdList* l = nullptr;
    int r = ((int (*)(P, IdList**))f)(valueOf<P>(c.r(0)), &l);
    if (!r && l) {
        u32 g = guestAlloc(8 + (u32)l->count * 4);
        store<u32>(g, (u32)l->count);
        store<u32>(g + 4, g + 8);
        for (int i = 0; i < l->count; i++) store<u32>(g + 8 + (u32)i * 4, text(l->ids[i]));
        store<u32>(to, g);
        std::lock_guard<std::mutex> k(lock);
        lists[g] = l;
    }
    c.r(0) = (u32)r;
}
SPECIAL(ACameraManager_deleteCameraIdList)
{
    GET(ACameraManager_deleteCameraIdList);
    u32 g = c.r(0);
    IdList* l = nullptr;
    { std::lock_guard<std::mutex> k(lock); auto i = lists.find(g); if (i != lists.end()) { l = i->second; lists.erase(i); } }
    if (l) { ((void (*)(IdList*))f)(l); guestFree(g); }
}
static void availability(Cpu& c, void* f) { u32 g = c.r(1); P m = valueOf<P>(c.r(0)); c.r(0) = (u32)((int (*)(P, void*))f)(m, callbacks(g, {(P)named<1>, (P)named<2>})); }
SPECIAL(ACameraManager_registerAvailabilityCallback) { GET(ACameraManager_registerAvailabilityCallback); availability(c, f); }
SPECIAL(ACameraManager_unregisterAvailabilityCallback) { GET(ACameraManager_unregisterAvailabilityCallback); availability(c, f); }
SPECIAL(ACameraManager_registerExtendedAvailabilityCallback) { missing(c, i_ACameraManager_registerExtendedAvailabilityCallback, kUnknown); }
SPECIAL(ACameraManager_unregisterExtendedAvailabilityCallback) { missing(c, i_ACameraManager_unregisterExtendedAvailabilityCallback, kUnknown); }

SPECIAL(ACameraManager_openCamera)
{
    GET(ACameraManager_openCamera);
    u32 to = c.r(3);
    P device = nullptr;
    int r = ((int (*)(P, const char*, void*, P*))f)(valueOf<P>(c.r(0)), (const char*)hostOrNull(c.r(1)), callbacks(c.r(2), {(P)one<1>, (P)deviceError}), &device);
    if (to) store<u32>(to, handleOf(device));
    c.r(0) = (u32)r;
}
static void* sessionCallbacks(u32 g) { return callbacks(g, {(P)one<1>, (P)one<2>, (P)one<3>}); }
SPECIAL(ACameraDevice_createCaptureSession)
{
    GET(ACameraDevice_createCaptureSession);
    u32 to = c.r(3);
    P s = nullptr;
    int r = ((int (*)(P, P, void*, P*))f)(valueOf<P>(c.r(0)), valueOf<P>(c.r(1)), sessionCallbacks(c.r(2)), &s);
    store<u32>(to, handleOf(s));
    c.r(0) = (u32)r;
}
SPECIAL(ACameraDevice_createCaptureSessionWithSessionParameters)
{
    GET(ACameraDevice_createCaptureSessionWithSessionParameters);
    u32 to = W(4);
    P s = nullptr;
    int r = ((int (*)(P, P, P, void*, P*))f)(valueOf<P>(c.r(0)), valueOf<P>(c.r(1)), valueOf<P>(c.r(2)), sessionCallbacks(c.r(3)), &s);
    store<u32>(to, handleOf(s));
    c.r(0) = (u32)r;
}

static void started(void* user, P session, P request, s64 time) { auto* k = of(user); current().call(k->fn[1], {k->fn[0], handleOf(session), handleOf(request), 0, (u32)time, HI(time)}); }
template <int I> static void result(void* user, P session, P request, P metadata) { auto* k = of(user); current().call(k->fn[I], {k->fn[0], handleOf(session), handleOf(request), handleOf(metadata)}); drop(metadata); }
static void failed(void* user, P session, P request, void* failure)  // ACameraCaptureFailure: the same 24 bytes
{
    auto* k = of(user);
    u32 g = guestAlloc(24);
    memcpy(host(g), failure, 24);
    current().call(k->fn[4], {k->fn[0], handleOf(session), handleOf(request), g});
    guestFree(g);
}
static void sequenceEnd(void* user, P session, int id, s64 frame) { auto* k = of(user); current().call(k->fn[5], {k->fn[0], handleOf(session), (u32)id, 0, (u32)frame, HI(frame)}); }
static void sequenceAbort(void* user, P session, int id) { auto* k = of(user); current().call(k->fn[6], {k->fn[0], handleOf(session), (u32)id}); }
static void bufferLost(void* user, P session, P request, P window, s64 frame) { auto* k = of(user); current().call(k->fn[7], {k->fn[0], handleOf(session), handleOf(request), handleOf(window), (u32)frame, HI(frame)}); }
static void capture(Cpu& c, void* f)
{
    u32 n = c.r(2), list = c.r(3), id = W(4);
    std::vector<P> requests(n);
    for (u32 i = 0; i < n; i++) requests[i] = valueOf<P>(load<u32>(list + i * 4));
    void* k = callbacks(c.r(1), {(P)started, (P)result<2>, (P)result<3>, (P)failed, (P)sequenceEnd, (P)sequenceAbort, (P)bufferLost});
    c.r(0) = (u32)((int (*)(P, void*, int, P*, int*))f)(valueOf<P>(c.r(0)), k, (int)n, requests.data(), (int*)hostOrNull(id));
}
SPECIAL(ACameraCaptureSession_capture) { GET(ACameraCaptureSession_capture); capture(c, f); }
SPECIAL(ACameraCaptureSession_setRepeatingRequest) { GET(ACameraCaptureSession_setRepeatingRequest); capture(c, f); }
SPECIAL(ACameraCaptureSession_captureV2) { missing(c, i_ACameraCaptureSession_captureV2, kUnknown); }
SPECIAL(ACameraCaptureSession_setRepeatingRequestV2) { missing(c, i_ACameraCaptureSession_setRepeatingRequestV2, kUnknown); }
SPECIAL(ACameraCaptureSession_logicalCamera_capture) { missing(c, i_ACameraCaptureSession_logicalCamera_capture, kUnknown); }
SPECIAL(ACameraCaptureSession_logicalCamera_setRepeatingRequest) { missing(c, i_ACameraCaptureSession_logicalCamera_setRepeatingRequest, kUnknown); }
}  // namespace arm32
