#define _GNU_SOURCE  /* pipe2 */
/* Registers the natives of apklayer.host.NativeLoader on the device-library route: the functions are native_loader.c's (the older route builds them into its own
 * libapklayer_native.so, where HotSpot finds them by name; here they are bound with RegisterNatives from the runtime shim). */
#include <jni.h>
#include <jvmti.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/mman.h>
#include <unistd.h>
#include <string.h>

extern void Java_apklayer_host_NativeLoader_setLibraryPath(JNIEnv *, jclass, jstring, jstring);
extern jlong Java_apklayer_host_NativeLoader_dlopen(JNIEnv *, jclass, jstring);
extern jlong Java_apklayer_host_NativeLoader_dlsym(JNIEnv *, jclass, jlong, jstring);
extern jstring Java_apklayer_host_NativeLoader_dlerror(JNIEnv *, jclass);
extern jint Java_apklayer_host_NativeLoader_callOnLoad(JNIEnv *, jclass, jlong, jobject);
extern jint Java_apklayer_host_NativeLoader_registerNative(JNIEnv *, jclass, jclass, jstring, jstring, jlong);
extern void Java_apklayer_host_NativeLoader_skipNativeExitHandlers(JNIEnv *, jclass);
extern void Java_apklayer_host_NativeLoader_exitDeadline(JNIEnv *, jclass, jint);
extern void Java_apklayer_host_NativeLoader_setProcessName(JNIEnv *, jclass, jstring);
extern jstring Java_apklayer_host_NativeLoader_receiveTarget(JNIEnv *, jclass, jint);
extern void apklayer_map_own_data(const char *pkg, long uid, const char *groups, const char *root);  /* paths.c (the preload's copy comes first in lookup) */
extern long apklayer_app_uid(void);

static void map_own_data(JNIEnv *env, jclass cls, jstring pkg, jint uid, jstring groups, jstring root)
{
    (void)cls;
    const char *p = (*env)->GetStringUTFChars(env, pkg, NULL), *g = (*env)->GetStringUTFChars(env, groups, NULL), *r = (*env)->GetStringUTFChars(env, root, NULL);
    if (p && g && r) apklayer_map_own_data(p, uid, g, r);
    if (p) (*env)->ReleaseStringUTFChars(env, pkg, p);
    if (g) (*env)->ReleaseStringUTFChars(env, groups, g);
    if (r) (*env)->ReleaseStringUTFChars(env, root, r);
}

/* Every class the JVM has loaded (JVMTI GetLoadedClasses), for CdsDump: the classes of any loader, an app's own ClassLoader subclass's too; null if JVMTI refuses. */
static jobjectArray loaded_classes(JNIEnv *env, jclass cls)
{
    JavaVM *vm;
    jvmtiEnv *ti;
    jint n;
    jclass *all;
    if ((*env)->GetJavaVM(env, &vm) != JNI_OK || (*vm)->GetEnv(vm, (void **)&ti, JVMTI_VERSION_1_2) != JNI_OK) return NULL;
    jobjectArray out = NULL;
    if ((*ti)->GetLoadedClasses(ti, &n, &all) == JVMTI_ERROR_NONE) {
        jclass class_class = (*env)->GetObjectClass(env, cls);  /* java.lang.Class */
        out = class_class ? (*env)->NewObjectArray(env, n, class_class, NULL) : NULL;
        for (jint i = 0; i < n; i++) {
            if (out) (*env)->SetObjectArrayElement(env, out, i, all[i]);
            (*env)->DeleteLocalRef(env, all[i]);
        }
        (*ti)->Deallocate(ti, (unsigned char *)all);
    }
    (*ti)->DisposeEnvironment(ti);
    return out;
}

/* SharedMemory.map with PROT_EXEC or PROT_NONE: the JDK maps a FileChannel read-only or read-write only, so the mapping's protection is changed afterwards (0 or errno). */
static jint buffer_mprotect(JNIEnv *env, jclass cls, jobject buffer, jint prot)
{
    (void)cls;
    uintptr_t page = (uintptr_t)sysconf(_SC_PAGESIZE), addr = (uintptr_t)(*env)->GetDirectBufferAddress(env, buffer);
    jlong length = (*env)->GetDirectBufferCapacity(env, buffer);
    if (!addr || length < 0) return EINVAL;
    uintptr_t start = addr & ~(page - 1);
    return mprotect((void *)start, (size_t)(addr + (uintptr_t)length - start), prot) == 0 ? 0 : errno;
}

int apklayer_register_nativeloader(JNIEnv *env, jclass loader)
{
    JNINativeMethod methods[] = {
        {"setLibraryPath", "(Ljava/lang/String;Ljava/lang/String;)V", (void *)Java_apklayer_host_NativeLoader_setLibraryPath},
        {"dlopen", "(Ljava/lang/String;)J", (void *)Java_apklayer_host_NativeLoader_dlopen},
        {"dlsym", "(JLjava/lang/String;)J", (void *)Java_apklayer_host_NativeLoader_dlsym},
        {"dlerror", "()Ljava/lang/String;", (void *)Java_apklayer_host_NativeLoader_dlerror},
        {"callOnLoad", "(JLjava/lang/ClassLoader;)I", (void *)Java_apklayer_host_NativeLoader_callOnLoad},
        {"registerNative", "(Ljava/lang/Class;Ljava/lang/String;Ljava/lang/String;J)I", (void *)Java_apklayer_host_NativeLoader_registerNative},
        {"skipNativeExitHandlers", "()V", (void *)Java_apklayer_host_NativeLoader_skipNativeExitHandlers},
        {"exitDeadline", "(I)V", (void *)Java_apklayer_host_NativeLoader_exitDeadline},
        {"setProcessName", "(Ljava/lang/String;)V", (void *)Java_apklayer_host_NativeLoader_setProcessName},
        {"receiveTarget", "(I)Ljava/lang/String;", (void *)Java_apklayer_host_NativeLoader_receiveTarget},
        {"mapOwnData", "(Ljava/lang/String;ILjava/lang/String;Ljava/lang/String;)V", (void *)map_own_data},
        {"mprotect", "(Ljava/nio/ByteBuffer;I)I", (void *)buffer_mprotect},
        {"loadedClasses", "()[Ljava/lang/Class;", (void *)loaded_classes},
    };
    if ((*env)->RegisterNatives(env, loader, methods, sizeof methods / sizeof *methods) != 0) {
        fprintf(stderr, "[runtime] cannot register the NativeLoader natives\n");
        if ((*env)->ExceptionCheck(env)) (*env)->ExceptionDescribe(env);
        return -1;
    }
    return 0;
}

/* apklayer.host.NativeLooper: the thread's native android::Looper (libandroid's ALooper). Chromium's message pump registers its eventfd/timerfd on it; Robolectric's
 * MessageQueue never polls it, so native tasks posted to a Java-looper thread would wait forever unless the host polls it too. */
extern void *bionic_dlopen(const char *filename, int flag);
extern void *bionic_dlsym(void *handle, const char *symbol);
static void *(*p_for_thread)(void);
static void *(*p_prepare)(int);
static int (*p_poll_once)(int, int *, int *, void **);
static void (*p_wake)(void *);

static int looper_symbols(void)
{
    if (p_for_thread) return 1;
    void *lib = bionic_dlopen("libandroid.so", 2);
    if (!lib) return 0;
    p_poll_once = bionic_dlsym(lib, "ALooper_pollOnce");
    p_wake = bionic_dlsym(lib, "ALooper_wake");
    p_for_thread = bionic_dlsym(lib, "ALooper_forThread");
    p_prepare = bionic_dlsym(lib, "ALooper_prepare");
    return p_for_thread && p_prepare && p_poll_once && p_wake;
}

static jlong looper_prepare(JNIEnv *env, jclass cls) { (void)env; (void)cls; return looper_symbols() ? (jlong)(uintptr_t)p_prepare(1 /* ALLOW_NON_CALLBACKS */) : 0; }
static jlong looper_for_thread(JNIEnv *env, jclass cls) { (void)env; (void)cls; return looper_symbols() ? (jlong)(uintptr_t)p_for_thread() : 0; }
static jint looper_poll_once(JNIEnv *env, jclass cls, jint timeout) { (void)env; (void)cls; return looper_symbols() ? p_poll_once(timeout, NULL, NULL, NULL) : -1; }
static void looper_wake(JNIEnv *env, jclass cls, jlong looper) { (void)env; (void)cls; if (looper_symbols() && looper) p_wake((void *)(uintptr_t)looper); }

int apklayer_register_nativelooper(JNIEnv *env, jclass looper)
{
    JNINativeMethod methods[] = {
        {"forThread", "()J", (void *)looper_for_thread},
        {"prepareForThread", "()J", (void *)looper_prepare},
        {"pollOnce", "(I)I", (void *)looper_poll_once},
        {"wake", "(J)V", (void *)looper_wake},
    };
    return (*env)->RegisterNatives(env, looper, methods, sizeof methods / sizeof *methods) == 0 ? 0 : -1;
}

/* libcore.io.Linux's file-descriptor natives (libcore's libjavacore registers a lot more, among it JVM-internal java.lang.invoke natives: too much to load here).
 * Descriptors are OpenJDK FileDescriptor objects (field "fd"); errors are android.system.ErrnoException(function, errno). */
#include <errno.h>
#include <fcntl.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <stddef.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

static jfieldID fd_field(JNIEnv *env)
{
    static jfieldID field;
    if (!field) { jclass cls = (*env)->FindClass(env, "java/io/FileDescriptor"); field = (*env)->GetFieldID(env, cls, "fd", "I"); }
    return field;
}

static jint fd_of(JNIEnv *env, jobject descriptor) { return descriptor ? (*env)->GetIntField(env, descriptor, fd_field(env)) : -1; }

static jobject fd_make(JNIEnv *env, int fd)
{
    jclass cls = (*env)->FindClass(env, "java/io/FileDescriptor");
    jobject object = (*env)->NewObject(env, cls, (*env)->GetMethodID(env, cls, "<init>", "()V"));
    (*env)->SetIntField(env, object, fd_field(env), fd);
    return object;
}

static void throw_errno(JNIEnv *env, const char *function, int error)
{
    jclass cls = (*env)->FindClass(env, "android/system/ErrnoException");
    jmethodID init = (*env)->GetMethodID(env, cls, "<init>", "(Ljava/lang/String;I)V");
    jstring name = (*env)->NewStringUTF(env, function);
    (*env)->Throw(env, (jthrowable)(*env)->NewObject(env, cls, init, name, error));
}

static void linux_close(JNIEnv *env, jobject self, jobject fd)  /* as libcore's Linux_close: the descriptor is cleared first, so a second close cannot hit a reused number */
{
    (void)self;
    if (!fd) return;
    int n = fd_of(env, fd);
    (*env)->SetIntField(env, fd, fd_field(env), -1);
    if (n >= 0 && close(n) < 0) throw_errno(env, "close", errno);
}
static jobject linux_dup(JNIEnv *env, jobject self, jobject fd) { (void)self; int n = dup(fd_of(env, fd)); if (n < 0) { throw_errno(env, "dup", errno); return NULL; } return fd_make(env, n); }
static jobject linux_dup2(JNIEnv *env, jobject self, jobject fd, jint to) { (void)self; int n = dup2(fd_of(env, fd), to); if (n < 0) { throw_errno(env, "dup2", errno); return NULL; } return fd_make(env, n); }
static jint linux_fcntl_int(JNIEnv *env, jobject self, jobject fd, jint cmd, jint arg) { (void)self; int n = fcntl(fd_of(env, fd), cmd, arg); if (n < 0) throw_errno(env, "fcntl", errno); return n; }
static jint linux_fcntl_void(JNIEnv *env, jobject self, jobject fd, jint cmd) { (void)self; int n = fcntl(fd_of(env, fd), cmd); if (n < 0) throw_errno(env, "fcntl", errno); return n; }
static jlong linux_lseek(JNIEnv *env, jobject self, jobject fd, jlong offset, jint whence) { (void)self; off_t n = lseek(fd_of(env, fd), offset, whence); if (n < 0) throw_errno(env, "lseek", errno); return n; }
static jstring linux_strerror(JNIEnv *env, jobject self, jint error) { (void)self; char buf[128]; return (*env)->NewStringUTF(env, strerror_r(error, buf, sizeof buf)); }  /* GNU strerror_r (_GNU_SOURCE) */
static void linux_ftruncate(JNIEnv *env, jobject self, jobject fd, jlong length) { (void)self; if (ftruncate(fd_of(env, fd), length) < 0) throw_errno(env, "ftruncate", errno); }
/* posix_fallocate returns its error number, errno is left alone (as libcore's Linux.cpp: EINTR retried) */
static void linux_posix_fallocate(JNIEnv *env, jobject self, jobject fd, jlong offset, jlong length) { (void)self; int err; while ((err = posix_fallocate(fd_of(env, fd), offset, length)) == EINTR) ; if (err) throw_errno(env, "posix_fallocate", err); }

/* mmap/munmap as libcore's Linux_mmap: Robolectric's stand-in answered 0, and the time zone database (MemoryMappedFile.mmapRO) then read address 0 */
static jlong linux_mmap(JNIEnv *env, jobject self, jlong address, jlong length, jint prot, jint flags, jobject fd, jlong offset)
{
    (void)self;
    void *p = mmap((void *)(uintptr_t)address, (size_t)length, prot, flags, fd_of(env, fd), (off_t)offset);
    if (p == MAP_FAILED) { throw_errno(env, "mmap", errno); return 0; }
    return (jlong)(uintptr_t)p;
}
static void linux_munmap(JNIEnv *env, jobject self, jlong address, jlong length) { (void)self; if (munmap((void *)(uintptr_t)address, (size_t)length) < 0) throw_errno(env, "munmap", errno); }

static jobject linux_open(JNIEnv *env, jobject self, jstring path, jint flags, jint mode)
{
    (void)self;
    const char *p = (*env)->GetStringUTFChars(env, path, NULL);
    int n = open(p, flags, mode);
    int error = errno;
    (*env)->ReleaseStringUTFChars(env, path, p);
    if (n < 0) { throw_errno(env, "open", error); return NULL; }
    return fd_make(env, n);
}

/* SharedMemory's backing (ShadowHostSharedMemory); Robolectric's memfd_create is a temp file another process cannot map */
static jobject linux_memfd_create(JNIEnv *env, jobject self, jstring name, jint flags)
{
    (void)self;
    const char *p = (*env)->GetStringUTFChars(env, name, NULL);
    int n = memfd_create(p, flags);
    int error = errno;
    (*env)->ReleaseStringUTFChars(env, name, p);
    if (n < 0) { throw_errno(env, "memfd_create", error); return NULL; }
    return fd_make(env, n);
}

static jobjectArray linux_pipe2(JNIEnv *env, jobject self, jint flags)
{
    (void)self;
    int fds[2];
    if (pipe2(fds, flags) < 0) { throw_errno(env, "pipe2", errno); return NULL; }
    jclass cls = (*env)->FindClass(env, "java/io/FileDescriptor");
    jobjectArray result = (*env)->NewObjectArray(env, 2, cls, NULL);
    (*env)->SetObjectArrayElement(env, result, 0, fd_make(env, fds[0]));
    (*env)->SetObjectArrayElement(env, result, 1, fd_make(env, fds[1]));
    return result;
}

static void linux_socketpair(JNIEnv *env, jobject self, jint domain, jint type, jint protocol, jobject one, jobject two)
{
    (void)self;
    int fds[2];
    if (socketpair(domain, type, protocol, fds) < 0) { throw_errno(env, "socketpair", errno); return; }
    (*env)->SetIntField(env, one, fd_field(env), fds[0]);
    (*env)->SetIntField(env, two, fd_field(env), fds[1]);
}

/* Os.socket/listen/accept/shutdown: LocalServerSocket and LocalSocket (AF_UNIX) run on these and LocalSocketImpl's own natives (SimpleX's stdout pipe) */
static jobject linux_socket(JNIEnv *env, jobject self, jint domain, jint type, jint protocol)
{
    (void)self;
    int n = socket(domain, type, protocol);
    if (n < 0) { throw_errno(env, "socket", errno); return NULL; }
    return fd_make(env, n);
}
static void linux_listen(JNIEnv *env, jobject self, jobject fd, jint backlog) { (void)self; if (listen(fd_of(env, fd), backlog) < 0) throw_errno(env, "listen", errno); }
static void linux_shutdown(JNIEnv *env, jobject self, jobject fd, jint how) { (void)self; if (shutdown(fd_of(env, fd), how) < 0) throw_errno(env, "shutdown", errno); }
/* libcore's fillSocketAddress: the peer of an accepted connection into the caller's InetSocketAddress (its holder's addr and port; an IPv4-mapped
 * address as the IPv4 one, as sockaddrToInetAddress) or android.system.UnixSocketAddress (sun_path); false with an exception pending otherwise */
static int fill_peer(JNIEnv *env, jobject peer, const struct sockaddr_storage *ss, socklen_t length)
{
    jclass inet = (*env)->FindClass(env, "java/net/InetSocketAddress"), unix_class = (*env)->FindClass(env, "android/system/UnixSocketAddress");
    if (!unix_class) (*env)->ExceptionClear(env);
    if ((*env)->IsInstanceOf(env, peer, inet) && (ss->ss_family == AF_INET || ss->ss_family == AF_INET6)) {
        const struct sockaddr_in *in = (const struct sockaddr_in *)ss;
        const struct sockaddr_in6 *in6 = (const struct sockaddr_in6 *)ss;
        int mapped = ss->ss_family == AF_INET6 && IN6_IS_ADDR_V4MAPPED(&in6->sin6_addr);
        const void *bytes = ss->ss_family == AF_INET ? (const void *)&in->sin_addr : mapped ? (const void *)&in6->sin6_addr.s6_addr[12] : (const void *)&in6->sin6_addr;
        jsize size = ss->ss_family == AF_INET || mapped ? 4 : 16;
        jbyteArray array = (*env)->NewByteArray(env, size);
        (*env)->SetByteArrayRegion(env, array, 0, size, bytes);
        jobject address;
        if (size == 4) {
            jclass cls = (*env)->FindClass(env, "java/net/InetAddress");
            address = (*env)->CallStaticObjectMethod(env, cls, (*env)->GetStaticMethodID(env, cls, "getByAddress", "([B)Ljava/net/InetAddress;"), array);
        } else {
            jclass cls = (*env)->FindClass(env, "java/net/Inet6Address");
            address = (*env)->CallStaticObjectMethod(env, cls, (*env)->GetStaticMethodID(env, cls, "getByAddress", "(Ljava/lang/String;[BI)Ljava/net/Inet6Address;"),
                                                     NULL, array, (jint)in6->sin6_scope_id);
        }
        if ((*env)->ExceptionCheck(env)) return 0;
        jobject holder = (*env)->GetObjectField(env, peer, (*env)->GetFieldID(env, inet, "holder", "Ljava/net/InetSocketAddress$InetSocketAddressHolder;"));
        jclass holder_class = (*env)->GetObjectClass(env, holder);
        (*env)->SetObjectField(env, holder, (*env)->GetFieldID(env, holder_class, "addr", "Ljava/net/InetAddress;"), address);
        (*env)->SetIntField(env, holder, (*env)->GetFieldID(env, holder_class, "port", "I"), ntohs(ss->ss_family == AF_INET ? in->sin_port : in6->sin6_port));
        return 1;
    }
    if (unix_class && (*env)->IsInstanceOf(env, peer, unix_class) && ss->ss_family == AF_UNIX) {
        jsize size = length > offsetof(struct sockaddr_un, sun_path) ? (jsize)(length - offsetof(struct sockaddr_un, sun_path)) : 0;
        jbyteArray path = (*env)->NewByteArray(env, size);
        (*env)->SetByteArrayRegion(env, path, 0, size, (const jbyte *)((const struct sockaddr_un *)ss)->sun_path);
        (*env)->SetObjectField(env, peer, (*env)->GetFieldID(env, unix_class, "sun_path", "[B"), path);
        return 1;
    }
    jclass unsupported = (*env)->FindClass(env, "java/lang/UnsupportedOperationException");
    (*env)->ThrowNew(env, unsupported, "unsupported SocketAddress subclass");
    return 0;
}

static jobject linux_accept(JNIEnv *env, jobject self, jobject fd, jobject peer)
{
    (void)self;
    struct sockaddr_storage ss;
    socklen_t length = sizeof ss;
    memset(&ss, 0, sizeof ss);
    int n;
    do n = accept(fd_of(env, fd), peer ? (struct sockaddr *)&ss : NULL, peer ? &length : NULL); while (n < 0 && errno == EINTR);
    if (n < 0) { throw_errno(env, "accept", errno); return NULL; }
    if (peer && !fill_peer(env, peer, &ss, length)) { close(n); return NULL; }
    return fd_make(env, n);
}

/* Os.poll(StructPollfd[], timeout): what HostFdEvents waits in for a MessageQueue's file descriptor listeners (ParcelFileDescriptor's close listeners among them) */
#include <poll.h>
#include <stdlib.h>
static jint linux_poll(JNIEnv *env, jobject self, jobjectArray array, jint timeout)
{
    (void)self;
    jsize n = (*env)->GetArrayLength(env, array);
    jclass cls = (*env)->FindClass(env, "android/system/StructPollfd");
    jfieldID fd = (*env)->GetFieldID(env, cls, "fd", "Ljava/io/FileDescriptor;"), events = (*env)->GetFieldID(env, cls, "events", "S"), revents = (*env)->GetFieldID(env, cls, "revents", "S");
    struct pollfd *fds = calloc(n ? n : 1, sizeof *fds);
    for (jsize i = 0; i < n; i++) {
        jobject one = (*env)->GetObjectArrayElement(env, array, i);
        fds[i].fd = one ? fd_of(env, (*env)->GetObjectField(env, one, fd)) : -1;
        fds[i].events = one ? (*env)->GetShortField(env, one, events) : 0;
    }
    int r = poll(fds, n, timeout), error = errno;
    if (r < 0) { free(fds); throw_errno(env, "poll", error); return -1; }
    for (jsize i = 0; i < n; i++) {
        jobject one = (*env)->GetObjectArrayElement(env, array, i);
        if (one) (*env)->SetShortField(env, one, revents, fds[i].revents);
    }
    free(fds);
    return r;
}

/* Os.read/Os.write (libcore's readBytes/writeBytes): a byte[] or a direct ByteBuffer. ParcelFileDescriptor's comm channel tells the other side how its descriptor was closed this way. */
static jint linux_rw(JNIEnv *env, jobject fd, jobject buffer, jint offset, jint count, int writing)
{
    jclass bytes = (*env)->FindClass(env, "[B");
    int n, error;
    if ((*env)->IsInstanceOf(env, buffer, bytes)) {
        jbyte *data = (*env)->GetByteArrayElements(env, (jbyteArray)buffer, NULL);
        n = writing ? (int)write(fd_of(env, fd), data + offset, count) : (int)read(fd_of(env, fd), data + offset, count);
        error = errno;
        (*env)->ReleaseByteArrayElements(env, (jbyteArray)buffer, data, writing ? JNI_ABORT : 0);
    } else {
        char *data = (*env)->GetDirectBufferAddress(env, buffer);
        if (!data) { throw_errno(env, writing ? "write" : "read", EINVAL); return -1; }
        n = writing ? (int)write(fd_of(env, fd), data + offset, count) : (int)read(fd_of(env, fd), data + offset, count);
        error = errno;
    }
    if (n < 0) throw_errno(env, writing ? "write" : "read", error);
    return n;
}
static jint linux_read_bytes(JNIEnv *env, jobject self, jobject fd, jobject buffer, jint offset, jint count) { (void)self; return linux_rw(env, fd, buffer, offset, count, 0); }
static jint linux_write_bytes(JNIEnv *env, jobject self, jobject fd, jobject buffer, jint offset, jint count) { (void)self; return linux_rw(env, fd, buffer, offset, count, 1); }

/* The file-system natives (Robolectric's stand-ins never fail: their stat calls a missing path whose canonical form differs a symlink, mkdir is mkdirs,
 * and symlink, rename, remove, chmod do nothing). Paths go through the path layer as every glibc call does. */
static jobject stat_make(JNIEnv *env, struct stat *s)
{
    long app = apklayer_app_uid();  /* the user's files are the app uid's, as bionic code sees them (paths.c) */
    if (app >= 0 && s->st_uid == getuid()) s->st_uid = (uid_t)app;
    if (app >= 0 && s->st_gid == getgid()) s->st_gid = (gid_t)app;
    jclass cls = (*env)->FindClass(env, "android/system/StructStat");
    jmethodID init = cls ? (*env)->GetMethodID(env, cls, "<init>", "(JJIJIIJJJJJJJ)V") : NULL;
    return init ? (*env)->NewObject(env, cls, init, (jlong)s->st_dev, (jlong)s->st_ino, (jint)s->st_mode, (jlong)s->st_nlink, (jint)s->st_uid, (jint)s->st_gid,
                                    (jlong)s->st_rdev, (jlong)s->st_size, (jlong)s->st_atime, (jlong)s->st_mtime, (jlong)s->st_ctime, (jlong)s->st_blksize, (jlong)s->st_blocks) : NULL;
}

/* one or two path arguments: the call's result, errno thrown as ErrnoException(name) */
#define PATH_CALL(name, call, ...) do { \
    const char *p = path ? (*env)->GetStringUTFChars(env, path, NULL) : NULL, *q = other ? (*env)->GetStringUTFChars(env, other, NULL) : NULL; \
    int r_ = p && (!other || q) ? (call) : (errno = EFAULT, -1), e_ = errno; \
    if (p) (*env)->ReleaseStringUTFChars(env, path, p); \
    if (q) (*env)->ReleaseStringUTFChars(env, other, q); \
    if (r_ < 0) throw_errno(env, name, e_); \
    __VA_ARGS__ } while (0)

static jobject linux_stat_any(JNIEnv *env, jstring path, int follow)
{
    struct stat s;
    jstring other = NULL;
    PATH_CALL(follow ? "stat" : "lstat", follow ? stat(p, &s) : lstat(p, &s), if (r_ < 0) return NULL;);
    return stat_make(env, &s);
}
static jobject linux_stat(JNIEnv *env, jobject self, jstring path) { (void)self; return linux_stat_any(env, path, 1); }
static jobject linux_lstat(JNIEnv *env, jobject self, jstring path) { (void)self; return linux_stat_any(env, path, 0); }
static void linux_mkdir(JNIEnv *env, jobject self, jstring path, jint mode) { (void)self; jstring other = NULL; PATH_CALL("mkdir", mkdir(p, (mode_t)mode)); }
static void linux_chmod(JNIEnv *env, jobject self, jstring path, jint mode) { (void)self; jstring other = NULL; PATH_CALL("chmod", chmod(p, (mode_t)mode)); }
static void linux_remove(JNIEnv *env, jobject self, jstring path) { (void)self; jstring other = NULL; PATH_CALL("remove", remove(p)); }
static jboolean linux_access(JNIEnv *env, jobject self, jstring path, jint mode) { (void)self; jstring other = NULL; PATH_CALL("access", access(p, mode), return r_ == 0;); return JNI_FALSE; }
/* (old, new): the new path is `path`, the one Android names in the error */
static void linux_symlink(JNIEnv *env, jobject self, jstring other, jstring path) { (void)self; PATH_CALL("symlink", symlink(q, p)); }
static void linux_link(JNIEnv *env, jobject self, jstring path, jstring other) { (void)self; PATH_CALL("link", link(p, q)); }
static void linux_rename(JNIEnv *env, jobject self, jstring path, jstring other) { (void)self; PATH_CALL("rename", rename(p, q)); }

int apklayer_register_linux(JNIEnv *env, jclass libcore_linux)
{
    JNINativeMethod methods[] = {
        {"close", "(Ljava/io/FileDescriptor;)V", (void *)linux_close},
        {"dup", "(Ljava/io/FileDescriptor;)Ljava/io/FileDescriptor;", (void *)linux_dup},
        {"dup2", "(Ljava/io/FileDescriptor;I)Ljava/io/FileDescriptor;", (void *)linux_dup2},
        {"fcntlInt", "(Ljava/io/FileDescriptor;II)I", (void *)linux_fcntl_int},
        {"fcntlVoid", "(Ljava/io/FileDescriptor;I)I", (void *)linux_fcntl_void},
        {"lseek", "(Ljava/io/FileDescriptor;JI)J", (void *)linux_lseek},
        {"ftruncate", "(Ljava/io/FileDescriptor;J)V", (void *)linux_ftruncate},
        {"posix_fallocate", "(Ljava/io/FileDescriptor;JJ)V", (void *)linux_posix_fallocate},
        {"mmap", "(JJIILjava/io/FileDescriptor;J)J", (void *)linux_mmap},
        {"munmap", "(JJ)V", (void *)linux_munmap},
        {"strerror", "(I)Ljava/lang/String;", (void *)linux_strerror},
        {"open", "(Ljava/lang/String;II)Ljava/io/FileDescriptor;", (void *)linux_open},
        {"pipe2", "(I)[Ljava/io/FileDescriptor;", (void *)linux_pipe2},
        {"memfd_create", "(Ljava/lang/String;I)Ljava/io/FileDescriptor;", (void *)linux_memfd_create},
        {"socketpair", "(IIILjava/io/FileDescriptor;Ljava/io/FileDescriptor;)V", (void *)linux_socketpair},
        {"socket", "(III)Ljava/io/FileDescriptor;", (void *)linux_socket},
        {"listen", "(Ljava/io/FileDescriptor;I)V", (void *)linux_listen},
        {"accept", "(Ljava/io/FileDescriptor;Ljava/net/SocketAddress;)Ljava/io/FileDescriptor;", (void *)linux_accept},
        {"shutdown", "(Ljava/io/FileDescriptor;I)V", (void *)linux_shutdown},
        {"poll", "([Landroid/system/StructPollfd;I)I", (void *)linux_poll},
        {"readBytes", "(Ljava/io/FileDescriptor;Ljava/lang/Object;II)I", (void *)linux_read_bytes},
        {"writeBytes", "(Ljava/io/FileDescriptor;Ljava/lang/Object;II)I", (void *)linux_write_bytes},
        {"stat", "(Ljava/lang/String;)Landroid/system/StructStat;", (void *)linux_stat},
        {"lstat", "(Ljava/lang/String;)Landroid/system/StructStat;", (void *)linux_lstat},
        {"mkdir", "(Ljava/lang/String;I)V", (void *)linux_mkdir},
        {"chmod", "(Ljava/lang/String;I)V", (void *)linux_chmod},
        {"remove", "(Ljava/lang/String;)V", (void *)linux_remove},
        {"access", "(Ljava/lang/String;I)Z", (void *)linux_access},
        {"symlink", "(Ljava/lang/String;Ljava/lang/String;)V", (void *)linux_symlink},
        {"link", "(Ljava/lang/String;Ljava/lang/String;)V", (void *)linux_link},
        {"rename", "(Ljava/lang/String;Ljava/lang/String;)V", (void *)linux_rename},
    };
    return (*env)->RegisterNatives(env, libcore_linux, methods, sizeof methods / sizeof *methods) == 0 ? 0 : -1;
}
