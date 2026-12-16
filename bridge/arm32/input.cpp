/* android.app.NativeActivity and its input queue. The framework (android_app_NativeActivity.cpp) calls the library's ANativeActivity_onCreate with a
 * 64-bit ANativeActivity; the guest gets a 32-bit one, and every callback of the host's goes to what the guest's table holds at that moment.
 * The events' functions (AInputEvent_*, AKeyEvent_*, AMotionEvent_*) are generated from ndk.in. */
#include "ndk.h"

#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <mutex>
#include <unordered_map>

namespace arm32 {
#include "ndk_index.inc"
using P = void*;
#define SPECIAL(name) void special_##name(Cpu& c)
#define W(i) (i < 4 ? c.r(i) : load<u32>(c.r(13) + (i - 4) * 4))
#define GET(name) void* f = ndkHost(i_##name); if (!f) return missing(c, i_##name)

// <android/native_activity.h>, 64-bit as the framework has it; the guest's is the same with 32-bit words
struct Activity { P* callbacks; JavaVM* vm; JNIEnv* env; jobject clazz; const char *internalPath, *externalPath; s32 sdk; P instance, assets; const char* obbPath; };
enum { kCallbacks, kVm, kEnv, kClazz, kInternal, kExternal, kSdk, kInstance, kAssets, kObb, kWords };
enum { onStart, onResume, onSaveInstanceState, onPause, onStop, onDestroy, onWindowFocusChanged, onNativeWindowCreated, onNativeWindowResized, onNativeWindowRedrawNeeded,
       onNativeWindowDestroyed, onInputQueueCreated, onInputQueueDestroyed, onContentRectChanged, onConfigurationChanged, onLowMemory, kCount };
static std::mutex lock;
static std::unordered_map<Activity*, u32> guests;  // and back, below
static std::unordered_map<u32, Activity*> hosts;
static u32 guestFor(Activity* a) { std::lock_guard<std::mutex> g(lock); auto i = guests.find(a); return i == guests.end() ? 0 : i->second; }
static Activity* hostFor(u32 g) { std::lock_guard<std::mutex> l(lock); auto i = hosts.find(g); return i == hosts.end() ? nullptr : i->second; }

static u32 tell(Activity* a, int which, std::initializer_list<u32> more = {})
{
    u32 g = guestFor(a), fn = g ? load<u32>(load<u32>(g + kCallbacks * 4) + (u32)which * 4) : 0;
    if (!fn) return 0;
    u32 args[4] = {g};
    std::copy(more.begin(), more.end(), args + 1);
    return (u32)current().call(fn, args, 1 + (int)more.size());
}
template <int Which> static void plain(Activity* a) { tell(a, Which); }
template <int Which> static void object(Activity* a, P o) { tell(a, Which, {handleOf(o)}); }  // a window or a queue
static void focus(Activity* a, int has) { tell(a, onWindowFocusChanged, {(u32)has}); }
static P save(Activity* a, size_t* size)  // the framework frees the state with free()
{
    Cpu& c = current();
    u32 out = guestAlloc(4);
    store<u32>(out, 0);
    u32 state = tell(a, onSaveInstanceState, {out}), n = load<u32>(out);
    P copy = state && n ? malloc(n) : nullptr;
    if (copy) memcpy(copy, host(state), n);
    *size = copy ? n : 0;
    c.call(guestFreeFn, {out});
    guestFree(state);
    return copy;
}
static void rect(Activity* a, const s32* r)
{
    u32 g = guestAlloc(16);
    memcpy(host(g), r, 16);
    tell(a, onContentRectChanged, {g});
    guestFree(g);
}
static void destroy(Activity* a)
{
    tell(a, onDestroy);
    u32 g = guestFor(a);
    { std::lock_guard<std::mutex> l(lock); guests.erase(a); hosts.erase(g); }
    guestFree(g);
}

struct Create { u32 fn; };
extern "C" __attribute__((visibility("hidden"), used)) void arm32CreateActivity(const Create* k, Activity* a, const void* state, size_t size)
{
    static const P callbacks[kCount] = {(P)plain<onStart>, (P)plain<onResume>, (P)save, (P)plain<onPause>, (P)plain<onStop>, (P)destroy, (P)focus, (P)object<onNativeWindowCreated>,
        (P)object<onNativeWindowResized>, (P)object<onNativeWindowRedrawNeeded>, (P)object<onNativeWindowDestroyed>, (P)object<onInputQueueCreated>, (P)object<onInputQueueDestroyed>,
        (P)rect, (P)plain<onConfigurationChanged>, (P)plain<onLowMemory>};
    constexpr u32 kSize = (u32)kWords * 4 + (u32)kCount * 4;
    u32 g = guestAlloc(kSize), saved = size ? guestAlloc((u32)size) : 0;
    memset(host(g), 0, kSize);
    if (saved) memcpy(host(saved), state, size);
    const u32 words[kWords] = {g + kWords * 4, guestVm, guestEnv, handleOf(a->clazz), text(a->internalPath), text(a->externalPath), (u32)a->sdk, 0, handleOf(a->assets), text(a->obbPath)};
    memcpy(host(g), words, sizeof words);
    { std::lock_guard<std::mutex> l(lock); guests[a] = g; hosts[g] = a; }
    memcpy(a->callbacks, callbacks, sizeof callbacks);
    current().call(k->fn, {g, saved, (u32)size});
    guestFree(saved);
}

extern "C" __attribute__((visibility("hidden"))) void arm32ActivityEntry();
__asm__(R"(
.text
.globl arm32ActivityEntry
.hidden arm32ActivityEntry
.type arm32ActivityEntry, @function
arm32ActivityEntry:
    mov %rdx, %rcx
    mov %rsi, %rdx
    mov %rdi, %rsi
    mov %r11, %rdi
    jmp arm32CreateActivity
.size arm32ActivityEntry, .-arm32ActivityEntry
)");
void* entryActivity(u32 fn) { return entry(new Create{fn}, (void*)arm32ActivityEntry); }

#define ON_ACTIVITY(name, ...) SPECIAL(name) { GET(name); if (Activity* a = hostFor(c.r(0))) __VA_ARGS__; }
ON_ACTIVITY(ANativeActivity_finish, ((void (*)(P))f)(a))
ON_ACTIVITY(ANativeActivity_setWindowFormat, ((void (*)(P, s32))f)(a, (s32)c.r(1)))
ON_ACTIVITY(ANativeActivity_setWindowFlags, ((void (*)(P, u32, u32))f)(a, c.r(1), c.r(2)))
ON_ACTIVITY(ANativeActivity_showSoftInput, ((void (*)(P, u32))f)(a, c.r(1)))
ON_ACTIVITY(ANativeActivity_hideSoftInput, ((void (*)(P, u32))f)(a, c.r(1)))

SPECIAL(AInputQueue_attachLooper)
{
    GET(AInputQueue_attachLooper);
    u32 fn = c.r(3), data = W(4);
    ((void (*)(P, P, int, int (*)(int, int, void*), P))f)(valueOf<P>(c.r(0)), valueOf<P>(c.r(1)), (int)c.r(2), fn ? onLooperEvent : nullptr, looperRecord(fn, data));
}
}  // namespace arm32
