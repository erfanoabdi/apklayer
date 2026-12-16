/* Android's NativeBridge interface (art/libnativebridge/include/nativebridge/native_bridge.h, version 7) over the arm32 guest: bridge/native/native_bridge.c
 * uses it as it uses Berberis's for arm64. A namespace is the app's library directory: the guest starts with it on its library path. */
#include "abi.h"

#include <dlfcn.h>
#include <mutex>

namespace arm32 {
struct RuntimeCallbacks { const char* (*getMethodShorty)(JNIEnv*, jmethodID); u32 (*getNativeMethodCount)(JNIEnv*, jclass); u32 (*getNativeMethods)(JNIEnv*, jclass, JNINativeMethod*, u32); };
static const RuntimeCallbacks* runtime;
static std::mutex lock;
static std::string error, here;
static int theNamespace;  // its address is the handle

static bool initialize(const RuntimeCallbacks* cbs, const char*, const char* isa)
{
    Dl_info i;
    if (strcmp(isa, "arm") || !dladdr((void*)&initialize, &i)) return false;
    here = i.dli_fname;
    here.erase(here.rfind('/'));
    runtime = cbs;
    shortyOf = [](jmethodID m) {  // ART's shorty has the return type first
        const char* s = runtime->getMethodShorty(env(), m);
        return s ? std::string(s + 1) + s[0] : std::string();
    };
    return true;
}
static bool ready(const char* libraries)
{
    static bool up;
    std::lock_guard<std::mutex> g(lock);
    if (up) return true;
    JavaVM* v;
    jsize n = 0;
    auto vms = (jint (*)(JavaVM**, jsize, jsize*))dlsym(RTLD_DEFAULT, "JNI_GetCreatedJavaVMs");
    if (!vms) { void* h = dlopen("libjvm.so", RTLD_NOW | RTLD_NOLOAD); vms = h ? (jint (*)(JavaVM**, jsize, jsize*))dlsym(h, "JNI_GetCreatedJavaVMs") : nullptr; }
    if (!vms || vms(&v, 1, &n) || !n) { error = "no Java VM"; return false; }
    vm = v;
    if (!start(here + "/lib", here + "/helper", error, libraries ? libraries : "")) return false;
    return up = makeEnv();
}
static void* loadLibraryExt(const char* path, int, void*)
{
    if (!ready(nullptr)) return nullptr;
    std::string e;
    u32 h = guestOpen(path, e);
    if (!h) { std::lock_guard<std::mutex> g(lock); error = e; }
    return (void*)(uintptr_t)h;
}
static void* loadLibrary(const char* path, int flag) { return loadLibraryExt(path, flag, nullptr); }
static void* trampoline(u32 fn, const char* shorty, const char* name = "")
{
    if (!fn) return nullptr;
    return shorty ? entryFor((std::string(shorty + 1) + shorty[0]).c_str(), fn) : strncmp(name, "JNI_On", 6) && *name ? entryActivity(fn) : entryOnLoad(fn);  // NativeActivity asks by its manifest's android.app.func_name
}
static void* getTrampolineWithJNICallType(void* h, const char* name, const char* shorty, u32, int) { return trampoline(guestSymbol((u32)(uintptr_t)h, name), shorty, name); }
static void* getTrampoline(void* h, const char* name, const char* shorty, u32 n) { return getTrampolineWithJNICallType(h, name, shorty, n, 1); }
static void* getTrampolineForFunctionPointer(const void* fn, const char* shorty, u32, int) { return trampoline((u32)(uintptr_t)fn, shorty); }
static bool isNativeBridgeFunctionPointer(const void*) { return false; }  // what RegisterNatives gets from jni.cpp is a host function already
static bool isSupported(const char*) { return true; }
static const void* getAppEnv(const char*) { return nullptr; }
static bool isCompatibleWith(u32 version) { return version <= 7; }
static void* getSignalHandler(int) { return nullptr; }
static int unloadLibrary(void*) { return 0; }
static const char* getError() { std::lock_guard<std::mutex> g(lock); static thread_local std::string e; e = error; return e.c_str(); }
static bool initAnonymousNamespace(const char*, const char*) { return true; }
static void* createNamespace(const char*, const char*, const char* libraries, u64, const char*, void*) { return ready(libraries) ? &theNamespace : nullptr; }
static bool linkNamespaces(void*, void*, const char*) { return true; }
static void* getVendorNamespace() { return nullptr; }
static void* getExportedNamespace(const char*) { return &theNamespace; }
static void preZygoteFork() {}
}  // namespace arm32

using namespace arm32;
extern "C" __attribute__((visibility("default"))) const struct {
    u32 version;
    decltype(&initialize) a; decltype(&loadLibrary) b; decltype(&getTrampoline) c; decltype(&isSupported) d; decltype(&getAppEnv) e; decltype(&isCompatibleWith) f;
    decltype(&getSignalHandler) g; decltype(&unloadLibrary) h; decltype(&getError) i; decltype(&isSupported) j; decltype(&initAnonymousNamespace) k;
    decltype(&createNamespace) l; decltype(&linkNamespaces) m; decltype(&loadLibraryExt) n; decltype(&getVendorNamespace) o; decltype(&getExportedNamespace) p;
    decltype(&preZygoteFork) q; decltype(&getTrampolineWithJNICallType) r; decltype(&getTrampolineForFunctionPointer) s; decltype(&isNativeBridgeFunctionPointer) t;
} NativeBridgeItf = {7, initialize, loadLibrary, getTrampoline, isSupported, getAppEnv, isCompatibleWith, getSignalHandler, unloadLibrary, getError, isSupported, initAnonymousNamespace,
    createNamespace, linkNamespaces, loadLibraryExt, getVendorNamespace, getExportedNamespace, preZygoteFork, getTrampolineWithJNICallType, getTrampolineForFunctionPointer, isNativeBridgeFunctionPointer};
