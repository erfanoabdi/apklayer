/* SurfaceFlinger virtual displays for apps (DisplayControl.nativeCreateVirtualDisplay of libandroid_servers, which an app process does not have):
 * natives of apklayer.host.HostVirtualDisplays, over libgui's SurfaceComposerClient. The device libraries are C++:
 * std::string arguments are built by hand in libc++'s layout (checked in libbinder's Parcel::writeUtf8AsUtf16: bit 0 of byte 0 is the long flag; libc++.so's
 * own string functions are weak symbols, which bionic_translation's dlsym does not return), the sp<IBinder> results come back through the hidden result
 * pointer (a C struct over 16 bytes is returned the same way on aarch64 and x86_64). */
#include <jni.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern void *bionic_dlopen(const char *, int);
extern void *bionic_dlsym(void *, const char *);

struct sp_result { void *ptr; void *pad[2]; };
typedef struct sp_result (*create_fn)(const void *name, bool secure, bool power, const void *unique_id, unsigned owner_uid, float refresh);
typedef void (*destroy_fn)(void *const *token);
typedef jobject (*to_java_fn)(JNIEnv *, void *const *token);
typedef struct sp_result (*from_java_fn)(JNIEnv *, jobject);

static create_fn sf_create;
static destroy_fn sf_destroy;
static to_java_fn to_java;
static from_java_fn from_java;

/* a libc++ std::string (24 bytes) holding the text: short (up to 22 bytes inside) or long (capacity | 1, size, pointer; the caller frees) */
static char *make_string(void *s, const char *text)
{
    unsigned char *b = s;
    size_t len = strlen(text);
    memset(b, 0, 24);
    if (len <= 22) { b[0] = (unsigned char)(len << 1); memcpy(b + 1, text, len); return NULL; }
    char *copy = strdup(text);
    ((size_t *)s)[0] = (len + 1) | 1; ((size_t *)s)[1] = len; ((char **)s)[2] = copy;
    return copy;
}

static jobject native_create(JNIEnv *env, jclass c, jstring jname, jboolean secure)
{
    const char *name = (*env)->GetStringUTFChars(env, jname, NULL);
    long long a[3], b[3];
    char *long_name = make_string(a, name);
    make_string(b, "");
    (*env)->ReleaseStringUTFChars(env, jname, name);
    struct sp_result token = sf_create(a, secure, true, b, (unsigned)-1 /* gui::Uid::INVALID */, 0);
    free(long_name);
    return token.ptr ? to_java(env, &token.ptr) : NULL;  /* the sp's reference stays: the display lives until destroyed */
}

static void native_destroy(JNIEnv *env, jclass c, jobject binder)
{
    struct sp_result token = from_java(env, binder);
    /* shortcut: the sp's strong reference is not dropped (RefBase is a virtual base): one BpBinder per display until exit */
    if (token.ptr) sf_destroy(&token.ptr);
}

int apklayer_register_vdisplays(JNIEnv *env, void *runtime, jclass target)
{
    void *gui = bionic_dlopen("libgui.so", 2);
    if (!gui) return -1;
    sf_create = bionic_dlsym(gui, "_ZN7android21SurfaceComposerClient20createVirtualDisplayERKNSt3__112basic_stringIcNS1_11char_traitsIcEENS1_9allocatorIcEEEEbbS9_jf");
    sf_destroy = bionic_dlsym(gui, "_ZN7android21SurfaceComposerClient21destroyVirtualDisplayERKNS_2spINS_7IBinderEEE");
    to_java = bionic_dlsym(runtime, "_ZN7android20javaObjectForIBinderEP7_JNIEnvRKNS_2spINS_7IBinderEEE");
    from_java = bionic_dlsym(runtime, "_ZN7android20ibinderForJavaObjectEP7_JNIEnvP8_jobject");
    if (!sf_create || !sf_destroy || !to_java || !from_java) {
        fprintf(stderr, "[runtime] virtual display functions missing: create %p destroy %p tojava %p fromjava %p\n",
            (void *)sf_create, (void *)sf_destroy, (void *)to_java, (void *)from_java);
        return -1;
    }
    JNINativeMethod methods[] = {
        {"nativeCreate", "(Ljava/lang/String;Z)Landroid/os/IBinder;", (void *)native_create},
        {"nativeDestroy", "(Landroid/os/IBinder;)V", (void *)native_destroy},
    };
    return (*env)->RegisterNatives(env, target, methods, 2) == 0 ? 0 : -1;
}
