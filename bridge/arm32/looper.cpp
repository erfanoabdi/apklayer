/* libandroid's functions that call back into the guest (event loops, frame callbacks) or hand out arrays and pixels (sensors, window buffers). */
#include "ndk.h"

#include <mutex>
#include <unordered_map>

namespace arm32 {
#include "ndk_index.inc"
using P = void*;
#define SPECIAL(name) void special_##name(Cpu& c)
#define W(i) (i < 4 ? c.r(i) : load<u32>(c.r(13) + (i - 4) * 4))
#define GET(name) void* f = ndkHost(i_##name); if (!f) return missing(c, i_##name)

struct Callback { u32 fn, data; };
static int onEvent(int fd, int events, void* p) { auto* k = (Callback*)p; return (int)current().call(k->fn, {(u32)fd, (u32)events, k->data}); }
// shortcut: an fd's callback record stays (a few bytes per addFd), as the looper may still be running it when it is removed
static void* record(u32 fn, u32 data) { return fn ? new Callback{fn, data} : (void*)(uintptr_t)data; }
SPECIAL(ALooper_addFd)
{
    GET(ALooper_addFd);
    u32 fn = W(4), data = W(5);
    c.r(0) = (u32)((int (*)(P, int, int, int, int (*)(int, int, void*), P))f)(valueOf<P>(c.r(0)), (int)c.r(1), (int)c.r(2), (int)c.r(3), fn ? onEvent : nullptr, record(fn, data));
}
static void poll(Cpu& c, void* f)
{
    u32 fd = c.r(1), events = c.r(2), out = c.r(3);
    int a = 0, b = 0;
    void* data = nullptr;
    int r = ((int (*)(int, int*, int*, void**))f)((int)c.r(0), &a, &b, &data);
    if (fd) store<s32>(fd, a);
    if (events) store<s32>(events, b);
    if (out) store<u32>(out, (u32)(uintptr_t)data);  // what addFd got for an ident: the guest's own word
    c.r(0) = (u32)r;
}
SPECIAL(ALooper_pollOnce) { GET(ALooper_pollOnce); poll(c, f); }
SPECIAL(ALooper_pollAll)
{
    GET(ALooper_pollOnce);  // newer libandroids have no pollAll: the same until it is not a callback's
    u32 timeout = c.r(0), a = c.r(1), b = c.r(2), d = c.r(3);
    do { c.r(0) = timeout; c.r(1) = a; c.r(2) = b; c.r(3) = d; poll(c, f); } while ((s32)c.r(0) == -2 /* ALOOPER_POLL_CALLBACK */ && timeout == ~0u);
}

static void onFrame(long nanos, void* p) { Callback k = *(Callback*)p; delete (Callback*)p; current().call(k.fn, {(u32)nanos, k.data}); }  // long: 32 bits in the guest, as on a device
static void onFrame64(s64 nanos, void* p) { Callback k = *(Callback*)p; delete (Callback*)p; current().call(k.fn, {(u32)nanos, (u32)((u64)nanos >> 32), k.data}); }
SPECIAL(AChoreographer_postFrameCallback) { GET(AChoreographer_postFrameCallback); ((void (*)(P, P, P))f)(valueOf<P>(c.r(0)), (P)onFrame, new Callback{c.r(1), c.r(2)}); }
SPECIAL(AChoreographer_postFrameCallback64) { GET(AChoreographer_postFrameCallback64); ((void (*)(P, P, P))f)(valueOf<P>(c.r(0)), (P)onFrame64, new Callback{c.r(1), c.r(2)}); }
SPECIAL(AChoreographer_postFrameCallbackDelayed) { GET(AChoreographer_postFrameCallbackDelayed); ((void (*)(P, P, P, long))f)(valueOf<P>(c.r(0)), (P)onFrame, new Callback{c.r(1), c.r(2)}, (s32)c.r(3)); }
SPECIAL(AChoreographer_postFrameCallbackDelayed64) { GET(AChoreographer_postFrameCallbackDelayed64); ((void (*)(P, P, P, u32))f)(valueOf<P>(c.r(0)), (P)onFrame64, new Callback{c.r(1), c.r(2)}, c.r(3)); }

// a window drawn by the CPU: the guest draws into a copy, written back at the post
struct Buffer { s32 width, height, stride, format; void* bits; u32 reserved[6]; };
struct Copy { void* bits; u32 guest, size; };
static std::mutex lock;
static std::unordered_map<void*, Copy> copies;
SPECIAL(ANativeWindow_lock)
{
    GET(ANativeWindow_lock);
    auto w = valueOf<P>(c.r(0));
    u32 out = c.r(1), dirty = c.r(2);
    Buffer b{};
    s32 r = ((s32(*)(P, Buffer*, P))f)(w, &b, hostOrNull(dirty));
    if (!r) {
        u32 pixel = b.format == 4 ? 2 : b.format == 3 ? 3 : b.format == 22 ? 8 : 4, n = (u32)(b.stride * b.height) * pixel, g = guestAlloc(n + 1);
        memcpy(host(g), b.bits, n);
        { std::lock_guard<std::mutex> l(lock); copies[w] = {b.bits, g, n}; }
        memcpy(host(out), &b, 16);
        store<u32>(out + 16, g);
    }
    c.r(0) = (u32)r;
}
SPECIAL(ANativeWindow_unlockAndPost)
{
    GET(ANativeWindow_unlockAndPost);
    auto w = valueOf<P>(c.r(0));
    Copy k{};
    { std::lock_guard<std::mutex> l(lock); auto i = copies.find(w); if (i != copies.end()) k = i->second, copies.erase(i); }
    if (k.guest) memcpy(k.bits, host(k.guest), k.size);
    u32 r = (u32)((s32(*)(P))f)(w);
    guestFree(k.guest);
    c.r(0) = r;
}

SPECIAL(ASensorManager_getSensorList)
{
    GET(ASensorManager_getSensorList);
    u32 out = c.r(1);
    void** list = nullptr;
    s32 n = ((s32(*)(P, void***))f)(valueOf<P>(c.r(0)), &list);
    static u32 copy;  // the list is the manager's and does not change
    if (n > 0 && !copy) { copy = guestAlloc((u32)n * 4); for (s32 i = 0; i < n; i++) store<u32>(copy + (u32)i * 4, handleOf(list[i])); }
    if (out) store<u32>(out, n > 0 ? copy : 0);
    c.r(0) = (u32)n;
}
SPECIAL(ASensorManager_createEventQueue)
{
    GET(ASensorManager_createEventQueue);
    u32 fn = c.r(3), data = W(4);
    c.r(0) = handleOf(((P(*)(P, P, int, int (*)(int, int, void*), P))f)(valueOf<P>(c.r(0)), valueOf<P>(c.r(1)), (int)c.r(2), fn ? onEvent : nullptr, record(fn, data)));
}
}  // namespace arm32
