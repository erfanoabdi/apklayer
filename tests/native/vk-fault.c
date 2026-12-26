/* Injected failures between ZeroFG and the real Vulkan driver, for framegen-life.c (linked with --wrap=dlsym, eglGetProcAddress and glFinish; the shell's code is untouched
 * and nothing happens to the GPU: work a "lost" device refuses is not submitted, work that "hangs" ran, only its fences do not say so).
 *   LIFE_VK=<fault>@<n>[,<x>][;...], n: the n-th call of its kind in the process (1: the first)
 *   lost: submit n and everything after it on that device answers VK_ERROR_DEVICE_LOST       hang: from submit n on that device's fences signal x ms after it (4000)
 *   submit, alloc, import, device, fencefd: calls n to n+x-1 (x 1) of vkQueueSubmit, vkAllocateMemory, that with a dmabuf, vkCreateDevice, vkGetFenceFdKHR fail
 * Counted: objects left at the end, and fences, images and devices freed while "hanging" work uses them. */
#define _GNU_SOURCE
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>
#include <fcntl.h>
#include <vulkan/vulkan.h>
#include "vk-fault.h"

enum { LOST, HANG, SUBMIT, ALLOC, IMPORT, DEVICE, FENCEFD, KINDS };
static const char *const names[KINDS] = { "lost", "hang", "submit", "alloc", "import", "device", "fencefd" };
static struct { int at, x, n; } F[KINDS];
static struct dev { VkDevice d; VkQueue q; int lost, hung; } D[64];  /* never reused: hung: a timerfd (0: not) */
static VkSemaphore skip[64];
static int nd, nskip, live, in_use, submits, after, said, jam;  /* after: submits on a device that works, since the last failure */
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static PFN_vkGetInstanceProcAddr r_gipa;
static PFN_vkGetDeviceProcAddr r_gdpa;
static VkInstance instance;

static void parse(void)
{
    static int done;
    if (done++) return;
    char *e = getenv("LIFE_VK") ? strdup(getenv("LIFE_VK")) : NULL, *sv = NULL;
    for (char *p = e ? strtok_r(e, ";", &sv) : NULL; p; p = strtok_r(NULL, ";", &sv)) {
        char *at = strchr(p, '@'), *c = at ? strchr(at, ',') : NULL;
        for (int i = 0; at && i < KINDS; i++) if (!strncmp(p, names[i], (size_t)(at - p)) && !names[i][at - p]) { F[i].at = atoi(at + 1); F[i].x = c ? atoi(c + 1) : i == HANG ? 4000 : 1; }
    }
    free(e);
}

/* this call of kind k is one of those that fail */
static int hit(int k)
{
    int n = __atomic_add_fetch(&F[k].n, 1, __ATOMIC_RELAXED), yes = F[k].at && n >= F[k].at && n < F[k].at + (k == LOST || k == HANG ? 1 : F[k].x);
    if (yes) { said++; after = 0; fprintf(stderr, "test: injected %s (call %d)\n", names[k], n); }
    return yes;
}

static struct dev *dev_of(VkDevice d) { for (int i = nd; i-- > 0;) if (D[i].d == d) return &D[i]; return &D[63]; }
static int running(int tfd) { struct pollfd p = { tfd, POLLIN, 0 }; return tfd > 0 && poll(&p, 1, 0) == 0; }
static int wait_end(int tfd, long long ms) { struct pollfd p = { tfd, POLLIN, 0 }; return poll(&p, 1, ms > 100000 ? -1 : (int)ms) != 0; }
static int is_timer(int fd)
{
    char path[40], to[40] = "";
    snprintf(path, sizeof path, "/proc/self/fd/%d", fd);
    return readlink(path, to, sizeof to - 1) > 0 && strstr(to, "timerfd");
}

#define REAL(d, f) ((PFN_##f)r_gdpa(d, #f))
/* what the "hanging" submits use: their fences and the images of their barriers */
static struct { VkCommandBuffer cb; VkImage im[16]; int n; } R[128];
static uint64_t busy[1024];
static int nbusy;
static void freed(VkDevice d, uint64_t o)
{
    if (!running(dev_of(d)->hung)) return;
    pthread_mutex_lock(&mu);
    for (int i = 0; i < nbusy; i++) if (busy[i] == o) { in_use++; break; }
    pthread_mutex_unlock(&mu);
}
static void use(uint64_t o) { if (nbusy < 1024) busy[nbusy++] = o; }
static int rec(VkCommandBuffer cb) { int i = 0; while (i < 127 && R[i].cb && R[i].cb != cb) i++; R[i].cb = cb; return i; }
static VkResult VKAPI_CALL BeginCommandBuffer(VkCommandBuffer cb, const VkCommandBufferBeginInfo *b)
{
    pthread_mutex_lock(&mu); R[rec(cb)].n = 0; pthread_mutex_unlock(&mu);
    return ((PFN_vkBeginCommandBuffer)r_gipa(instance, "vkBeginCommandBuffer"))(cb, b);
}
static void VKAPI_CALL CmdPipelineBarrier(VkCommandBuffer cb, VkPipelineStageFlags a, VkPipelineStageFlags b, VkDependencyFlags f, uint32_t nm, const VkMemoryBarrier *m, uint32_t nb, const VkBufferMemoryBarrier *bb, uint32_t ni, const VkImageMemoryBarrier *im)
{
    pthread_mutex_lock(&mu);
    int i = rec(cb);
    for (uint32_t k = 0; k < ni && R[i].n < 16; k++) R[i].im[R[i].n++] = im[k].image;
    pthread_mutex_unlock(&mu);
    ((PFN_vkCmdPipelineBarrier)r_gipa(instance, "vkCmdPipelineBarrier"))(cb, a, b, f, nm, m, nb, bb, ni, im);
}
#define FREED(d, o) freed(d, (uint64_t)(uintptr_t)(o))
#define COUNTED(T, Info, Name) \
    static VkResult VKAPI_CALL Create##Name(VkDevice d, const Info *i, const VkAllocationCallbacks *a, T *o) { VkResult r = REAL(d, vkCreate##Name)(d, i, a, o); if (r == VK_SUCCESS) __atomic_add_fetch(&live, 1, __ATOMIC_RELAXED); return r; } \
    static void VKAPI_CALL Destroy##Name(VkDevice d, T o, const VkAllocationCallbacks *a) { if (o) { FREED(d, o); __atomic_sub_fetch(&live, 1, __ATOMIC_RELAXED); } REAL(d, vkDestroy##Name)(d, o, a); }
#define ALL(X) X(VkImage, VkImageCreateInfo, Image) X(VkImageView, VkImageViewCreateInfo, ImageView) X(VkBuffer, VkBufferCreateInfo, Buffer) X(VkFence, VkFenceCreateInfo, Fence) \
    X(VkSemaphore, VkSemaphoreCreateInfo, Semaphore) X(VkQueryPool, VkQueryPoolCreateInfo, QueryPool) X(VkCommandPool, VkCommandPoolCreateInfo, CommandPool) X(VkSampler, VkSamplerCreateInfo, Sampler) \
    X(VkShaderModule, VkShaderModuleCreateInfo, ShaderModule) X(VkPipelineLayout, VkPipelineLayoutCreateInfo, PipelineLayout) \
    X(VkDescriptorPool, VkDescriptorPoolCreateInfo, DescriptorPool) X(VkDescriptorSetLayout, VkDescriptorSetLayoutCreateInfo, DescriptorSetLayout)
ALL(COUNTED)

static VkResult VKAPI_CALL AllocateMemory(VkDevice d, const VkMemoryAllocateInfo *i, const VkAllocationCallbacks *a, VkDeviceMemory *o)
{
    int imp = 0;
    for (const VkBaseInStructure *p = i->pNext; p; p = p->pNext) imp |= p->sType == VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR;
    if (hit(ALLOC) || (imp && hit(IMPORT))) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    VkResult r = REAL(d, vkAllocateMemory)(d, i, a, o);
    if (r == VK_SUCCESS) __atomic_add_fetch(&live, 1, __ATOMIC_RELAXED);
    return r;
}
static void VKAPI_CALL FreeMemory(VkDevice d, VkDeviceMemory m, const VkAllocationCallbacks *a)
{
    if (m) { __atomic_sub_fetch(&live, 1, __ATOMIC_RELAXED); }
    REAL(d, vkFreeMemory)(d, m, a);
}

static void VKAPI_CALL GetDeviceQueue(VkDevice d, uint32_t f, uint32_t i, VkQueue *q) { REAL(d, vkGetDeviceQueue)(d, f, i, q); dev_of(d)->q = *q; }

static VkResult VKAPI_CALL QueueSubmit(VkQueue q, uint32_t n, const VkSubmitInfo *si, VkFence f)
{
    struct dev *v = &D[63];
    for (int i = 0; i < nd; i++) if (D[i].q == q && D[i].d) v = &D[i];
    __atomic_add_fetch(&submits, 1, __ATOMIC_RELAXED);
    if (hit(LOST)) v->lost = 1;
    if (v->lost) return VK_ERROR_DEVICE_LOST;
    if (hit(SUBMIT)) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    if (hit(HANG)) {
        int t = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC);
        struct itimerspec ts = { .it_value = { F[HANG].x / 1000, F[HANG].x % 1000 * 1000000L } };
        timerfd_settime(t, 0, &ts, NULL);
        v->hung = t;
    }
    VkSubmitInfo s = *si;
    pthread_mutex_lock(&mu);
    for (int i = 0; s.waitSemaphoreCount && i < nskip; i++) if (skip[i] == s.pWaitSemaphores[0]) { s.waitSemaphoreCount = 0; skip[i] = skip[--nskip]; }
    if (running(v->hung)) { int i = rec(si->pCommandBuffers[0]); use((uint64_t)(uintptr_t)f); for (int k = 0; k < R[i].n; k++) use((uint64_t)(uintptr_t)R[i].im[k]); }
    pthread_mutex_unlock(&mu);
    VkResult r = REAL(v->d, vkQueueSubmit)(q, n, &s, f);
    if (r == VK_SUCCESS && !running(v->hung)) __atomic_add_fetch(&after, 1, __ATOMIC_RELAXED);
    return r;
}
static VkResult VKAPI_CALL QueueWaitIdle(VkQueue q)
{
    struct dev *v = &D[63];
    for (int i = 0; i < nd; i++) if (D[i].q == q && D[i].d) v = &D[i];
    if (running(v->hung)) wait_end(v->hung, 1000000);
    VkResult r = REAL(v->d, vkQueueWaitIdle)(q);
    return v->lost ? VK_ERROR_DEVICE_LOST : r;
}
static VkResult VKAPI_CALL WaitForFences(VkDevice d, uint32_t n, const VkFence *f, VkBool32 all, uint64_t ns)
{
    struct dev *v = dev_of(d);
    if (v->lost) return VK_ERROR_DEVICE_LOST;
    if (running(v->hung) && !wait_end(v->hung, (long long)(ns / 1000000))) return VK_TIMEOUT;
    return REAL(d, vkWaitForFences)(d, n, f, all, ns);
}
static VkResult VKAPI_CALL GetFenceFdKHR(VkDevice d, const VkFenceGetFdInfoKHR *i, int *fd)
{
    struct dev *v = dev_of(d);
    if (v->lost) return VK_ERROR_DEVICE_LOST;
    if (hit(FENCEFD)) return VK_ERROR_TOO_MANY_OBJECTS;
    VkResult r = REAL(d, vkGetFenceFdKHR)(d, i, fd);
    if (r == VK_SUCCESS && running(v->hung)) { if (*fd >= 0) close(*fd); *fd = fcntl(v->hung, F_DUPFD_CLOEXEC, 3); }
    return r;
}
static VkResult VKAPI_CALL ImportSemaphoreFdKHR(VkDevice d, const VkImportSemaphoreFdInfoKHR *i)
{
    if (!is_timer(i->fd)) return REAL(d, vkImportSemaphoreFdKHR)(d, i);
    close(i->fd);  /* a fence of ours: the driver must not wait for it */
    pthread_mutex_lock(&mu);
    if (nskip < 64) skip[nskip++] = i->semaphore;
    pthread_mutex_unlock(&mu);
    return VK_SUCCESS;
}

static void VKAPI_CALL DestroyDevice(VkDevice d, const VkAllocationCallbacks *a)
{
    if (running(dev_of(d)->hung)) __atomic_add_fetch(&in_use, 1, __ATOMIC_RELAXED);
    PFN_vkDestroyDevice f = REAL(d, vkDestroyDevice);
    dev_of(d)->d = VK_NULL_HANDLE;
    __atomic_sub_fetch(&live, 1, __ATOMIC_RELAXED);
    f(d, a);
}
static VkResult VKAPI_CALL CreateDevice(VkPhysicalDevice p, const VkDeviceCreateInfo *i, const VkAllocationCallbacks *a, VkDevice *d);
static void VKAPI_CALL DestroyInstance(VkInstance i, const VkAllocationCallbacks *a) { __atomic_sub_fetch(&live, 1, __ATOMIC_RELAXED); ((PFN_vkDestroyInstance)r_gipa(i, "vkDestroyInstance"))(i, a); }
static VkResult VKAPI_CALL CreateInstance(const VkInstanceCreateInfo *c, const VkAllocationCallbacks *a, VkInstance *i)
{
    VkResult r = ((PFN_vkCreateInstance)r_gipa(NULL, "vkCreateInstance"))(c, a, i);
    if (r == VK_SUCCESS) { instance = *i; r_gdpa = (PFN_vkGetDeviceProcAddr)r_gipa(*i, "vkGetDeviceProcAddr"); __atomic_add_fetch(&live, 1, __ATOMIC_RELAXED); }
    return r;
}

static PFN_vkVoidFunction wrapped(const char *n)
{
#define ONE(f) if (!strcmp(n, "vk" #f)) return (PFN_vkVoidFunction)f;
#define TWO(T, I, N) ONE(Create##N) ONE(Destroy##N)
    ALL(TWO) ONE(BeginCommandBuffer) ONE(CmdPipelineBarrier) ONE(AllocateMemory) ONE(FreeMemory) ONE(GetDeviceQueue) ONE(QueueSubmit) ONE(QueueWaitIdle) ONE(WaitForFences) ONE(GetFenceFdKHR) ONE(ImportSemaphoreFdKHR)
    ONE(DestroyDevice) ONE(CreateDevice) ONE(DestroyInstance) ONE(CreateInstance)
    return NULL;
}
static PFN_vkVoidFunction VKAPI_CALL gdpa(VkDevice d, const char *n) { PFN_vkVoidFunction r = r_gdpa(d, n), w = wrapped(n); return r && w ? w : r; }
static PFN_vkVoidFunction VKAPI_CALL gipa(VkInstance i, const char *n)
{
    PFN_vkVoidFunction r = r_gipa(i, n), w = wrapped(n);
    if (!strcmp(n, "vkGetDeviceProcAddr")) return (PFN_vkVoidFunction)gdpa;
    return r && w ? w : r;
}
static VkResult VKAPI_CALL CreateDevice(VkPhysicalDevice p, const VkDeviceCreateInfo *i, const VkAllocationCallbacks *a, VkDevice *d)
{
    if (hit(DEVICE)) return VK_ERROR_OUT_OF_HOST_MEMORY;
    PFN_vkCreateDevice f = (PFN_vkCreateDevice)r_gipa(instance, "vkCreateDevice");
    VkResult r = f(p, i, a, d);
    if (r == VK_SUCCESS) { __atomic_add_fetch(&live, 1, __ATOMIC_RELAXED); if (nd < 63) D[nd++].d = *d; }
    return r;
}

/* GL's side of a fence that hangs: what GL is told to wait for it does not finish either */
static PFNEGLCREATESYNCKHRPROC r_sync;
static PFNEGLWAITSYNCKHRPROC r_wait;
static PFNEGLDESTROYSYNCKHRPROC r_destroy;
static PFNEGLDUPNATIVEFENCEFDANDROIDPROC r_dup;
static EGLSyncKHR EGLAPIENTRY create_sync(EGLDisplay y, EGLenum t, const EGLint *at)
{
    if (!at || at[0] != EGL_SYNC_NATIVE_FENCE_FD_ANDROID || !is_timer(at[1])) return r_sync(y, t, at);
    return (EGLSyncKHR)(intptr_t)-(at[1] + 16);  /* owns the fd, as the real one */
}
static int fake(EGLSyncKHR s) { return (intptr_t)s < -15 && (intptr_t)s > -100000 ? (int)-(intptr_t)s - 16 : -1; }
static EGLint EGLAPIENTRY wait_sync(EGLDisplay y, EGLSyncKHR s, EGLint f) { int t = fake(s); if (t < 0) return r_wait(y, s, f); if (running(t)) { if (jam) close(jam); jam = dup(t); } return EGL_TRUE; }
static EGLBoolean EGLAPIENTRY destroy_sync(EGLDisplay y, EGLSyncKHR s) { int t = fake(s); if (t < 0) return r_destroy(y, s); close(t); return EGL_TRUE; }
static EGLint EGLAPIENTRY dup_fence(EGLDisplay y, EGLSyncKHR s) { int fd = r_dup(y, s); if (!running(jam)) return fd; if (fd >= 0) close(fd); return fcntl(jam, F_DUPFD_CLOEXEC, 3); }

__eglMustCastToProperFunctionPointerType __real_eglGetProcAddress(const char *n);
__eglMustCastToProperFunctionPointerType __wrap_eglGetProcAddress(const char *n)
{
    __eglMustCastToProperFunctionPointerType r = __real_eglGetProcAddress(n);
    parse();
    if (!r || !F[HANG].at) return r;
    if (!strcmp(n, "eglCreateSyncKHR")) { r_sync = (PFNEGLCREATESYNCKHRPROC)r; return (__eglMustCastToProperFunctionPointerType)create_sync; }
    if (!strcmp(n, "eglWaitSyncKHR")) { r_wait = (PFNEGLWAITSYNCKHRPROC)r; return (__eglMustCastToProperFunctionPointerType)wait_sync; }
    if (!strcmp(n, "eglDestroySyncKHR")) { r_destroy = (PFNEGLDESTROYSYNCKHRPROC)r; return (__eglMustCastToProperFunctionPointerType)destroy_sync; }
    if (!strcmp(n, "eglDupNativeFenceFDANDROID")) { r_dup = (PFNEGLDUPNATIVEFENCEFDANDROIDPROC)r; return (__eglMustCastToProperFunctionPointerType)dup_fence; }
    return r;
}
void __real_glFinish(void);
void __wrap_glFinish(void) { if (running(jam)) wait_end(jam, 1000000); __real_glFinish(); }

void *__real_dlsym(void *lib, const char *n);
void *__wrap_dlsym(void *lib, const char *n)
{
    void *r = __real_dlsym(lib, n);
    parse();
    if (!r || !getenv("LIFE_VK") || strcmp(n, "vkGetInstanceProcAddr")) return r;
    r_gipa = (PFN_vkGetInstanceProcAddr)r;
    return (void *)gipa;
}

/* 0: nothing left and nothing freed too early (and the fault asked for came, and ZeroFG worked again after it: LIFE_VK_BACK=1) */
int vkf_report(void)
{
    if (!getenv("LIFE_VK")) return 0;
    if (!submits) { puts("Vulkan: ZeroFG did not run"); return 77; }
    printf("Vulkan: %d submits, %d devices, %d injected failures, %d submits that worked after the last; objects left %d, freed while in use %d\n", submits, nd, said, after, live, in_use);
    return live || in_use || !said || (getenv("LIFE_VK_BACK") && (!after || nd < atoi(getenv("LIFE_VK_BACK"))));
}
