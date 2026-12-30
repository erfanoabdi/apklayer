// Frame generation by ZeroFG (apklayer patch; sharpen_zfg.h). Written here: the glue between the shell's dmabufs and ZeroFG's Vulkan engine; the dmabuf
// import follows the render filter's removed Vulkan backend (modifiers, explicit plane layout, queue family foreign), the engine is ZeroFG's own (zerofg/, unmodified).
#define VK_NO_PROTOTYPES
#include "sharpen_zfg.h"

#include <dlfcn.h>
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <memory>
#include <mutex>

#include "zerofg/zerofg.h"
#include "zcas.h"

#define INST_FNS(X) X(vkDestroyInstance) X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceProperties) X(vkGetPhysicalDeviceProperties2) \
    X(vkGetPhysicalDeviceQueueFamilyProperties) X(vkGetPhysicalDeviceMemoryProperties) X(vkEnumerateDeviceExtensionProperties) X(vkCreateDevice) \
    X(vkGetDeviceProcAddr) X(vkGetPhysicalDeviceFeatures2) X(vkGetPhysicalDeviceImageFormatProperties2)
#define DEV_FNS(X) X(vkDestroyDevice) X(vkGetDeviceQueue) X(vkCreateImage) X(vkDestroyImage) X(vkGetImageMemoryRequirements) X(vkAllocateMemory) \
    X(vkFreeMemory) X(vkBindImageMemory) X(vkCreateImageView) X(vkDestroyImageView) X(vkGetMemoryFdPropertiesKHR) X(vkCreateCommandPool) \
    X(vkDestroyCommandPool) X(vkAllocateCommandBuffers) X(vkBeginCommandBuffer) X(vkEndCommandBuffer) X(vkCmdPipelineBarrier) \
    X(vkCmdBlitImage) X(vkQueueSubmit) X(vkCreateFence) X(vkDestroyFence) X(vkWaitForFences) X(vkResetFences) X(vkGetFenceFdKHR) \
    X(vkCreateSemaphore) X(vkDestroySemaphore) X(vkImportSemaphoreFdKHR) X(vkCreateQueryPool) X(vkDestroyQueryPool) X(vkCmdResetQueryPool) \
    X(vkCmdWriteTimestamp) X(vkGetQueryPoolResults) X(vkCreateShaderModule) X(vkDestroyShaderModule) X(vkCreateSampler) X(vkDestroySampler) \
    X(vkCreateDescriptorSetLayout) X(vkDestroyDescriptorSetLayout) X(vkCreatePipelineLayout) X(vkDestroyPipelineLayout) X(vkCreateComputePipelines) \
    X(vkDestroyPipeline) X(vkCreateDescriptorPool) X(vkDestroyDescriptorPool) X(vkAllocateDescriptorSets) X(vkUpdateDescriptorSets) X(vkCmdBindPipeline) \
    X(vkCmdBindDescriptorSets) X(vkCmdPushConstants) X(vkCmdDispatch)

#define CTXS 8    // frame contexts: pictures drawn ahead (framegen.c, up to 9 a pair; zfg_busy defers the rest) within ZeroFG's limit of 8
#define CACHE 48  // imported dmabufs (app buffers, output slots)
#define WAIT_MS 50  // the main thread's longest wait for our own GPU work
#define MOD_INVALID 0x00ffffffffffffffull

namespace {
struct Ent { ino_t ino; int w, h, out; uint32_t stride, offset; uint64_t mod; VkFormat fmt; VkImage img; VkDeviceMemory mem; VkImageView view; int seen; uint64_t used; };
struct Ctx { VkCommandBuffer cb; VkFence fence; VkSemaphore wait; VkQueryPool qp; VkDescriptorSet cas; int fd, timed, pending, exported_done; double t0; };  // t0: submitted (s)
// a Vulkan device and the windows on it; bad 1: work on it hangs (no new window takes it), 2: lost (every window leaves it)
struct Dev { VkDevice dev; VkPhysicalDevice pd; int refs; std::atomic<int> bad; };
}

struct zfg {
    void *lib;
    PFN_vkGetInstanceProcAddr gipa;
#define X(n) PFN_##n n;
    INST_FNS(X) DEV_FNS(X)
#undef X
    VkInstance inst;
    VkPhysicalDevice pd;
    VkDevice dev;
    Dev *sd;
    int soft;   // no device for now (out of memory, lost), not for good
    int sick;   // a failure the engine does not get over: ended and started again later (zfg_ready's -2)
    int stuck;  // the last wait for our GPU work timed out: the next ones only look
    int late;   // imports forgotten while the GPU still used them
    VkQueue q;
    uint32_t qf;
    VkPhysicalDeviceMemoryProperties mp;
    float ts_period;
    int discrete;  // a dedicated GPU (the hybrid's default, sharpen.c)
    int foreign, fencefd, semfd;
    VkCommandPool cp;
    Ctx c[CTXS];
    int next;
    Ent e[CACHE];
    uint64_t tick;
    std::unique_ptr<zerofg::Interpolator> zi;
    int mode;  // 0 Zero, 1 ReallyZero
    int zw, zh; VkFormat zfmt;
    VkImage mid; VkDeviceMemory midmem; VkImageView midview; int mid_new;  // ZeroFG's output at the input size, blitted or sharpened into the slot
    uint64_t st_mod; VkFormat st_fmt; int st_ok;  // the last output's modifier and format, and whether compute can write them (zfg_draw)
    int store;  // the device writes storage images of no declared format (BGRA8 slots)
    int cas_state;  // zcas.comp's pipeline: 0 not made yet, 1 there, -1 not possible
    VkSampler cas_smp; VkDescriptorSetLayout cas_dl; VkPipelineLayout cas_pl; VkPipeline cas_pipe; VkDescriptorPool cas_dp;
    double gpu_us;
    char name[300];
    // the thread that opens the device or sizes the engine (zfg_start, zfg_ready): while `running` everything above is its own
    pthread_t th;
    int running;                // main thread's: th is to be joined
    std::atomic<int> done;      // th has finished
    std::atomic<int> device;    // 0 being opened, 1 a dedicated GPU's, 2 another's, 3 none
    int failed, jw, jh;         // no device; the size th works on
    uint32_t jfourcc;
    zfg_buf probe;              // to open on (fd -1: open already)
    ino_t gone[64]; int ngone;  // buffers forgotten meanwhile: freed after it (our import keeps the inode from being used again)
};

// One instance and device for every window's framegen, ended with the last of them: NVIDIA's vkCreateDevice and vkDestroyDevice hold each other GL and Vulkan call of
// the process for about 100 ms, so opening or closing one window stopped the pictures of another. A second GPU's window has a device of its own
static struct { std::mutex m; VkInstance inst; int inst_refs; Dev *dev; } common;  // m: all of it
static std::mutex queue_mu;  // a queue takes one thread at a time (the worker sets up or ends one window while another draws)

static std::atomic<int> closing;  // engines ended while their work hangs (zfg_close)

static double now_s(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec + (double)t.tv_nsec / 1e9; }

// r, looked at: a lost device is every window's
static VkResult seen(zfg *z, VkResult r)
{
    if (r != VK_ERROR_DEVICE_LOST) return r;
    z->sick = 1;
    if (z->sd && z->sd->bad.exchange(2) != 2) fprintf(stderr, "[sharpen] ZeroFG: the Vulkan device is lost\n");
    return r;
}

static int out_of(VkResult r) { return r == VK_ERROR_OUT_OF_HOST_MEMORY || r == VK_ERROR_OUT_OF_DEVICE_MEMORY || r == VK_ERROR_TOO_MANY_OBJECTS || r == VK_ERROR_DEVICE_LOST; }

static VkFormat vkfmt(uint32_t fourcc)
{
    switch (fourcc) {
    case 0x34325258u: case 0x34325241u: return VK_FORMAT_B8G8R8A8_UNORM;  // XRGB8888, ARGB8888
    case 0x34324258u: case 0x34324241u: return VK_FORMAT_R8G8B8A8_UNORM;  // XBGR8888, ABGR8888
    }
    return VK_FORMAT_UNDEFINED;
}

static int mem_type(zfg *z, uint32_t bits, VkMemoryPropertyFlags want)
{
    for (uint32_t i = 0; i < z->mp.memoryTypeCount; i++)
        if ((bits & (1u << i)) && (z->mp.memoryTypes[i].propertyFlags & want) == want) return (int)i;
    return -1;
}

static void ent_free(zfg *z, Ent *e)
{
    if (e->view) z->vkDestroyImageView(z->dev, e->view, nullptr);
    if (e->img) z->vkDestroyImage(z->dev, e->img, nullptr);
    if (e->mem) z->vkFreeMemory(z->dev, e->mem, nullptr);
    memset(e, 0, sizeof *e);
}

// the context's work is over: 1, 0 not within ms
static int ctx_wait(zfg *z, Ctx *c, int ms)
{
    if (!c->pending) return 1;
    if (c->fd >= 0) {
        struct pollfd p = { c->fd, POLLIN, 0 };
        int r = poll(&p, 1, ms);
        if (r == 0 || (r < 0 && errno == EINTR)) return 0;
        close(c->fd);
        c->fd = -1;
    } else if (c->exported_done) c->exported_done = 0;
    else {  // (an export has reset it)
        if (seen(z, z->vkWaitForFences(z->dev, 1, &c->fence, VK_TRUE, (uint64_t)ms * 1000000)) == VK_TIMEOUT) return 0;
        z->vkResetFences(z->dev, 1, &c->fence);
    }
    c->pending = 0;
    if (c->timed) {
        uint64_t ts[2];
        if (z->vkGetQueryPoolResults(z->dev, c->qp, 0, 2, sizeof ts, ts, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS && ts[1] > ts[0]) z->gpu_us = (double)(ts[1] - ts[0]) * z->ts_period / 1000.0;
        c->timed = 0;
    }
    return 1;
}

// all of our work is over (what it used may be freed): 1, 0 not within ms: it may hang, so nothing here waits without an end
static int idle(zfg *z, int ms)
{
    double end = now_s() + (z->stuck ? 0 : ms) / 1000.0;
    for (Ctx &c : z->c) {
        double left = (end - now_s()) * 1000.0;
        if (!ctx_wait(z, &c, left > 0 ? (int)left : 0)) { if (ms > 0) z->stuck = 1; return 0; }
    }
    z->stuck = 0;
    if (z->late) { z->late = 0; for (Ent &e : z->e) if (e.img && !e.ino) ent_free(z, &e); }
    return 1;
}

// a dmabuf as an image: out 0 sampled (a picture), 1 a blit destination (an output slot), 2 an output slot written by zcas.comp
static Ent *get(zfg *z, const zfg_buf *b, int out)
{
    struct stat st;
    VkFormat fmt = vkfmt(b->fourcc);
    if (fmt == VK_FORMAT_UNDEFINED || b->modifier == MOD_INVALID || b->fd < 0 || fstat(b->fd, &st) < 0) return nullptr;
    Ent *free_e = nullptr, *lru = nullptr;
    for (Ent &e : z->e) {
        if (e.img && e.ino == st.st_ino && e.out == out && e.w == b->w && e.h == b->h && e.stride == b->stride && e.offset == b->offset && e.mod == b->modifier && e.fmt == fmt) {
            e.used = ++z->tick;
            return &e;
        }
        if (!e.img) { if (!free_e) free_e = &e; }
        else if (!lru || e.used < lru->used) lru = &e;
    }
    if (!free_e) { if (!idle(z, WAIT_MS)) return nullptr; ent_free(z, lru); free_e = lru; }
    Ent *e = free_e;
    VkSubresourceLayout pl = {};
    pl.offset = b->offset; pl.rowPitch = b->stride;
    VkImageDrmFormatModifierExplicitCreateInfoEXT mi = { VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_EXPLICIT_CREATE_INFO_EXT, nullptr, b->modifier, 1, &pl };
    VkExternalMemoryImageCreateInfo ex = { VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO, &mi, VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT };
    VkImageCreateInfo ci = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    ci.pNext = &ex; ci.imageType = VK_IMAGE_TYPE_2D; ci.format = fmt; ci.extent = { (uint32_t)b->w, (uint32_t)b->h, 1 }; ci.mipLevels = 1; ci.arrayLayers = 1;
    ci.samples = VK_SAMPLE_COUNT_1_BIT; ci.tiling = VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT;
    ci.usage = out == 2 ? VK_IMAGE_USAGE_STORAGE_BIT : out ? VK_IMAGE_USAGE_TRANSFER_DST_BIT : VK_IMAGE_USAGE_SAMPLED_BIT; ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkResult r = z->vkCreateImage(z->dev, &ci, nullptr, &e->img);
    if (r != VK_SUCCESS) { z->soft = out_of(r); e->img = VK_NULL_HANDLE; return nullptr; }
    int fd = dup(b->fd);
    VkMemoryFdPropertiesKHR fp = { VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR };
    VkMemoryRequirements rq;
    z->vkGetImageMemoryRequirements(z->dev, e->img, &rq);
    int mt = -1;
    if (fd >= 0 && z->vkGetMemoryFdPropertiesKHR(z->dev, VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, fd, &fp) == VK_SUCCESS) mt = mem_type(z, rq.memoryTypeBits & fp.memoryTypeBits, 0);
    if (mt >= 0) {
        VkMemoryDedicatedAllocateInfo ded = { VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, nullptr, e->img, VK_NULL_HANDLE };
        VkImportMemoryFdInfoKHR imp = { VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR, &ded, VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, fd };
        VkMemoryAllocateInfo ai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &imp, rq.size, (uint32_t)mt };
        r = z->vkAllocateMemory(z->dev, &ai, nullptr, &e->mem);
        if (r == VK_SUCCESS) fd = -1;  // the fd is consumed only on success
        else { z->soft = out_of(r); e->mem = VK_NULL_HANDLE; }
    }
    else if (fd < 0) z->soft = 1;  // no file descriptor left
    if (fd >= 0) close(fd);
    if (!e->mem || z->vkBindImageMemory(z->dev, e->img, e->mem, 0) != VK_SUCCESS) { ent_free(z, e); return nullptr; }
    if (out != 1) {
        VkImageViewCreateInfo vi = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
        vi.image = e->img; vi.viewType = VK_IMAGE_VIEW_TYPE_2D; vi.format = fmt; vi.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        if (z->vkCreateImageView(z->dev, &vi, nullptr, &e->view) != VK_SUCCESS) { e->view = VK_NULL_HANDLE; ent_free(z, e); return nullptr; }
    }
    e->ino = st.st_ino; e->w = b->w; e->h = b->h; e->out = out; e->stride = b->stride; e->offset = b->offset; e->mod = b->modifier; e->fmt = fmt; e->seen = 0;
    e->used = ++z->tick;
    return e;
}

static int has_ext(const VkExtensionProperties *e, uint32_t n, const char *name)
{
    for (uint32_t i = 0; i < n; i++) if (!strcmp(e[i].extensionName, name)) return 1;
    return 0;
}

static void cas_free(zfg *z)
{
    if (z->cas_pipe) z->vkDestroyPipeline(z->dev, z->cas_pipe, nullptr);
    if (z->cas_pl) z->vkDestroyPipelineLayout(z->dev, z->cas_pl, nullptr);
    if (z->cas_dp) z->vkDestroyDescriptorPool(z->dev, z->cas_dp, nullptr);
    if (z->cas_dl) z->vkDestroyDescriptorSetLayout(z->dev, z->cas_dl, nullptr);
    if (z->cas_smp) z->vkDestroySampler(z->dev, z->cas_smp, nullptr);
    z->cas_pipe = VK_NULL_HANDLE; z->cas_pl = VK_NULL_HANDLE; z->cas_dp = VK_NULL_HANDLE; z->cas_dl = VK_NULL_HANDLE; z->cas_smp = VK_NULL_HANDLE;
    z->cas_state = 0;
}

// zcas.comp's pipeline and one descriptor set a frame context: 0, or -1
static int cas_make(zfg *z)
{
    VkSamplerCreateInfo sci = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    sci.magFilter = sci.minFilter = VK_FILTER_LINEAR;
    sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (z->vkCreateSampler(z->dev, &sci, nullptr, &z->cas_smp) != VK_SUCCESS) { z->cas_smp = VK_NULL_HANDLE; return -1; }
    VkDescriptorSetLayoutBinding b[2] = { { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, &z->cas_smp },
                                          { 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr } };
    VkDescriptorSetLayoutCreateInfo dli = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0, 2, b };
    if (z->vkCreateDescriptorSetLayout(z->dev, &dli, nullptr, &z->cas_dl) != VK_SUCCESS) { z->cas_dl = VK_NULL_HANDLE; return -1; }
    VkPushConstantRange pr = { VK_SHADER_STAGE_COMPUTE_BIT, 0, 12 };
    VkPipelineLayoutCreateInfo pli = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 1, &z->cas_dl, 1, &pr };
    if (z->vkCreatePipelineLayout(z->dev, &pli, nullptr, &z->cas_pl) != VK_SUCCESS) { z->cas_pl = VK_NULL_HANDLE; return -1; }
    VkDescriptorPoolSize ps[2] = { { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, CTXS }, { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, CTXS } };
    VkDescriptorPoolCreateInfo dpi = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0, CTXS, 2, ps };
    if (z->vkCreateDescriptorPool(z->dev, &dpi, nullptr, &z->cas_dp) != VK_SUCCESS) { z->cas_dp = VK_NULL_HANDLE; return -1; }
    for (Ctx &c : z->c) {
        VkDescriptorSetAllocateInfo ai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, z->cas_dp, 1, &z->cas_dl };
        if (z->vkAllocateDescriptorSets(z->dev, &ai, &c.cas) != VK_SUCCESS) return -1;
    }
    VkShaderModuleCreateInfo smi = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, nullptr, 0, sizeof zerofg_zcas_spv, zerofg_zcas_spv };
    VkShaderModule m;
    if (z->vkCreateShaderModule(z->dev, &smi, nullptr, &m) != VK_SUCCESS) return -1;
    VkComputePipelineCreateInfo cpi = { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
    cpi.stage = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, m, "main", nullptr };
    cpi.layout = z->cas_pl;
    VkResult r = z->vkCreateComputePipelines(z->dev, VK_NULL_HANDLE, 1, &cpi, nullptr, &z->cas_pipe);
    z->vkDestroyShaderModule(z->dev, m, nullptr);
    if (r != VK_SUCCESS) { z->cas_pipe = VK_NULL_HANDLE; return -1; }
    return 0;
}

static void device_free(zfg *z)  // common.m held, our work over (idle)
{
    if (!z->dev) return;
    for (Ctx &c : z->c) {
        if (c.fd >= 0) close(c.fd);
        if (c.fence) z->vkDestroyFence(z->dev, c.fence, nullptr);
        if (c.wait) z->vkDestroySemaphore(z->dev, c.wait, nullptr);
        if (c.qp) z->vkDestroyQueryPool(z->dev, c.qp, nullptr);
        memset(&c, 0, sizeof c); c.fd = -1;
    }
    z->zi.reset();
    for (Ent &e : z->e) if (e.img) ent_free(z, &e);
    cas_free(z);
    if (z->midview) z->vkDestroyImageView(z->dev, z->midview, nullptr);
    if (z->mid) z->vkDestroyImage(z->dev, z->mid, nullptr);
    if (z->midmem) z->vkFreeMemory(z->dev, z->midmem, nullptr);
    z->midview = VK_NULL_HANDLE; z->mid = VK_NULL_HANDLE; z->midmem = VK_NULL_HANDLE;
    if (z->cp) z->vkDestroyCommandPool(z->dev, z->cp, nullptr);
    z->cp = VK_NULL_HANDLE;
    if (--z->sd->refs == 0) {
        z->vkDestroyDevice(z->dev, nullptr);
        if (common.dev == z->sd) common.dev = nullptr;
        delete z->sd;
    }
    z->dev = VK_NULL_HANDLE; z->sd = nullptr;
}

// a Vulkan 1.3 device on pd that imports the probe buffer, with ZeroFG's required features
#define NO(why) do { fprintf(stderr, "[sharpen] ZeroFG: not on %s: %s\n", pr.deviceName, why); return -1; } while (0)
static int device_make(zfg *z, VkPhysicalDevice pd, const zfg_buf *probe)
{
    VkPhysicalDeviceProperties pr;
    z->vkGetPhysicalDeviceProperties(pd, &pr);
    if (pr.apiVersion < VK_API_VERSION_1_3) NO("Vulkan below 1.3");
    uint32_t ne = 0;
    z->vkEnumerateDeviceExtensionProperties(pd, nullptr, &ne, nullptr);
    VkExtensionProperties *ext = (VkExtensionProperties *)calloc(ne ? ne : 1, sizeof *ext);
    if (!ext) return -1;
    z->vkEnumerateDeviceExtensionProperties(pd, nullptr, &ne, ext);
    const char *want[8];
    int nw = 0;
    int ok = has_ext(ext, ne, "VK_KHR_external_memory_fd") && has_ext(ext, ne, "VK_EXT_external_memory_dma_buf") && has_ext(ext, ne, "VK_EXT_image_drm_format_modifier");
    want[nw++] = "VK_KHR_external_memory_fd"; want[nw++] = "VK_EXT_external_memory_dma_buf"; want[nw++] = "VK_EXT_image_drm_format_modifier";
    if ((z->foreign = has_ext(ext, ne, "VK_EXT_queue_family_foreign"))) want[nw++] = "VK_EXT_queue_family_foreign";
    if ((z->fencefd = has_ext(ext, ne, "VK_KHR_external_fence_fd"))) want[nw++] = "VK_KHR_external_fence_fd";
    if ((z->semfd = has_ext(ext, ne, "VK_KHR_external_semaphore_fd"))) want[nw++] = "VK_KHR_external_semaphore_fd";
    free(ext);
    if (!ok) NO("no dmabuf import with modifiers");
    VkPhysicalDeviceVulkan13Features h13 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES };
    VkPhysicalDeviceVulkan12Features h12 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &h13 };
    VkPhysicalDeviceFeatures2 hf = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &h12 };
    z->vkGetPhysicalDeviceFeatures2(pd, &hf);
    if (!h13.synchronization2 || !hf.features.shaderStorageImageExtendedFormats) NO("no synchronization2 or extended storage formats");
    uint32_t nq = 0;
    z->vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, nullptr);
    VkQueueFamilyProperties qp[16];
    if (nq > 16) nq = 16;
    z->vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, qp);
    uint32_t qf = nq;
    for (uint32_t i = 0; i < nq && qf == nq; i++) if ((qp[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && (qp[i].queueFlags & VK_QUEUE_COMPUTE_BIT) && qp[i].timestampValidBits) qf = i;
    if (qf == nq) NO("no graphics and compute queue with timestamps");
    float prio = 1.0f;
    VkDeviceQueueCreateInfo qi = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, nullptr, 0, qf, 1, &prio };
    VkPhysicalDeviceVulkan13Features f13 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES };
    f13.synchronization2 = VK_TRUE;
    VkPhysicalDeviceVulkan12Features f12 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &f13 };
    f12.shaderFloat16 = h12.shaderFloat16;
    VkPhysicalDeviceFeatures2 f2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f12 };
    f2.features.shaderStorageImageExtendedFormats = VK_TRUE;
    f2.features.shaderStorageImageWriteWithoutFormat = hf.features.shaderStorageImageWriteWithoutFormat;
    z->store = hf.features.shaderStorageImageWriteWithoutFormat == VK_TRUE;
    if (!z->store && z->mode) NO("no writes to storage images without a format");  // apklayer patch: ReallyZero's output (df_common.glsl)
    VkDeviceCreateInfo di = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO };
    di.pNext = &f2; di.queueCreateInfoCount = 1; di.pQueueCreateInfos = &qi; di.enabledExtensionCount = (uint32_t)nw; di.ppEnabledExtensionNames = want;
    if (common.dev && common.dev->bad) common.dev = nullptr;  // its windows end it
    if (common.dev && common.dev->pd == pd) z->sd = common.dev;
    else {
        z->sd = new (std::nothrow) Dev();
        VkResult r = z->sd ? z->vkCreateDevice(pd, &di, nullptr, &z->sd->dev) : VK_ERROR_OUT_OF_HOST_MEMORY;
        if (r != VK_SUCCESS) { delete z->sd; z->sd = nullptr; z->soft = out_of(r); NO("vkCreateDevice failed"); }
        z->sd->pd = pd;
        if (!common.dev) common.dev = z->sd;
    }
    z->sd->refs++;
    z->dev = z->sd->dev;
    z->pd = pd; z->qf = qf; z->ts_period = pr.limits.timestampPeriod; z->discrete = pr.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
#define X(f) z->f = (PFN_##f)z->vkGetDeviceProcAddr(z->dev, #f);
    DEV_FNS(X)
#undef X
    if (!z->fencefd) z->vkGetFenceFdKHR = nullptr;
    if (!z->semfd) z->vkImportSemaphoreFdKHR = nullptr;
    z->vkGetDeviceQueue(z->dev, qf, 0, &z->q);
    z->vkGetPhysicalDeviceMemoryProperties(pd, &z->mp);
    VkCommandPoolCreateInfo cpi = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, qf };
    if (!z->vkGetMemoryFdPropertiesKHR || z->vkCreateCommandPool(z->dev, &cpi, nullptr, &z->cp) != VK_SUCCESS) { z->cp = VK_NULL_HANDLE; z->soft = 1; device_free(z); return -1; }
    for (Ctx &c : z->c) {
        c.fd = -1;
        VkCommandBufferAllocateInfo cai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, z->cp, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1 };
        VkExportFenceCreateInfo xf = { VK_STRUCTURE_TYPE_EXPORT_FENCE_CREATE_INFO, nullptr, VK_EXTERNAL_FENCE_HANDLE_TYPE_SYNC_FD_BIT };
        VkFenceCreateInfo fi = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, z->vkGetFenceFdKHR ? &xf : nullptr, 0 };
        VkSemaphoreCreateInfo si = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
        VkQueryPoolCreateInfo qpi = { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
        qpi.queryType = VK_QUERY_TYPE_TIMESTAMP; qpi.queryCount = 2;
        if (z->vkAllocateCommandBuffers(z->dev, &cai, &c.cb) != VK_SUCCESS || z->vkCreateFence(z->dev, &fi, nullptr, &c.fence) != VK_SUCCESS ||
            z->vkCreateSemaphore(z->dev, &si, nullptr, &c.wait) != VK_SUCCESS || z->vkCreateQueryPool(z->dev, &qpi, nullptr, &c.qp) != VK_SUCCESS) { z->soft = 1; device_free(z); return -1; }
    }
    if (!get(z, probe, 0)) {
        device_free(z);
        char why[96];
        snprintf(why, sizeof why, "the app's buffer (%dx%d, modifier 0x%llx) does not import", probe->w, probe->h, (unsigned long long)probe->modifier);
        NO(why);
    }  // the GL side's buffers are importable here: the same GPU
    VkPhysicalDeviceSubgroupProperties sg = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES };
    VkPhysicalDeviceProperties2 p2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &sg };
    z->vkGetPhysicalDeviceProperties2(pd, &p2);
    zerofg::CreateInfo ci;
    ci.vulkan.instance = z->inst; ci.vulkan.physical_device = pd; ci.vulkan.device = z->dev; ci.vulkan.get_instance_proc_addr = z->gipa;
    ci.mode = z->mode ? zerofg::Mode::kReallyZero : zerofg::Mode::kZero;
    ci.capabilities.effective_api_version = VK_API_VERSION_1_3;
    ci.capabilities.synchronization2_enabled = true;
    ci.capabilities.shader_storage_image_extended_formats_enabled = true;
    ci.capabilities.shader_float16_supported = ci.capabilities.shader_float16_enabled = h12.shaderFloat16 == VK_TRUE;
    ci.capabilities.subgroup_size = ci.capabilities.subgroup_min_size = ci.capabilities.subgroup_max_size = sg.subgroupSize;
    ci.capabilities.subgroup_supported_operations = sg.supportedOperations;
    ci.capabilities.subgroup_supported_stages = sg.supportedStages;
    ci.frame_context_count = CTXS;
    // ReallyZero's motion finer than upstream's phone budget (flow at most 400 px wide, 4 Gauss-Newton steps): 640 px and 6 steps. Xiph game footage
    // 15.61 -> 15.46 on the RTX, 15.58 -> 15.47 on mp100's Vega 8; GPU a picture +0.01 ms on the RTX (2236x936), +0.16 ms on the Vega 8 (1280x720: 1.52 -> 1.67)
    ci.flow_max_width = 640;
    ci.flow_iterations = 6;
    // The same on integrated GPUs: 480 (a 1280 px picture solved at 320) with the coarser patches 6 px apart (flow_coarse_stride) saves 0.3 ms GPU of 2.1 a
    // picture on the Adreno 732, but broke fixed HUD text at 720p (CSGO's place name doubled, Fallout 4's HP label torn); APKLAYER_FRAMEGEN_ZFG_FLOW=480,6,6
    // Where ZeroFG's two warped samples disagree, the neighbours' midpoint motions compete (the light form: 4 at 12 px and zero; at 15 fps 24.05 -> 23.68,
    // sharper): +0.12 ms a 1280x720 picture on the RTX 5060 Ti (0.16 -> 0.28; the full form (2) more for about the same), 2.1 -> 2.9 on mp100's Vega 8. Off
    // for ReallyZero: in the hybrid (the dedicated-GPU default) they are worth 0.2-0.4 % of the score. On for Zero, the quality choice, on a dedicated GPU
    ci.final_candidates = z->discrete && z->mode == 0 ? 1 : 0;
    if (const char *fe = getenv("APKLAYER_FRAMEGEN_ZFG_CAND")) ci.final_candidates = (uint32_t)atoi(fe);  // 0 off (upstream's), 1 light, 2 full: a test knob
    // The halo disguise costs 0.2-0.3 ms a 1280x720 picture on the Adreno 732 and brings nothing in the footage bench (base/g4/g6 15.333/24.053/30.183
    // with it, 15.327/24.041/30.170 without): dedicated GPUs only
    ci.halo_fill = z->discrete;
    if (const char *fe = getenv("APKLAYER_FRAMEGEN_ZFG_HALO")) ci.halo_fill = atoi(fe) != 0;  // a test knob
    // The final pass's light form (Adreno 732: 3.71 -> 3.28 ms GPU a picture, detail -0.02): integrated GPUs only
    ci.final_light = !z->discrete;
    if (const char *fe = getenv("APKLAYER_FRAMEGEN_ZFG_LIGHT")) ci.final_light = atoi(fe) != 0;  // a test knob
    if (const char *fe = getenv("APKLAYER_FRAMEGEN_ZFG_FLOW")) {  // "width,steps[,coarse patch step]" (0: upstream's), e.g. 480,6,6: a test knob
        unsigned fw = 0, fi = 0, fs = 0;
        if (sscanf(fe, "%u,%u,%u", &fw, &fi, &fs) >= 1) { ci.flow_max_width = fw; ci.flow_iterations = fi; ci.flow_coarse_stride = fs; }
    }
    zerofg::Status st;
    z->zi = zerofg::Interpolator::Create(ci, &st);
    if (!z->zi) { fprintf(stderr, "[sharpen] ZeroFG: no engine on %s (status %d)\n", pr.deviceName, (int)st); z->soft = st != zerofg::Status::kUnsupported && st != zerofg::Status::kInvalidArgument; device_free(z); return -1; }
    snprintf(z->name, sizeof z->name, "ZeroFG %s on %s", z->mode ? "ReallyZero" : "Zero", pr.deviceName);
    return 0;
}

static int engine_mode(void)
{
    const char *e = getenv("APKLAYER_FRAMEGEN_ENGINE");
    int mode = 1;  // ReallyZero unless asked: on 1080p60 game recordings (Xiph's, every other frame as the truth) it beats Zero on 5 of 6 games and costs less (CHANGELOG 2026-12-09)
    if (e && *e) {
        if (!strcmp(e, "zero") || !strcmp(e, "zerofg")) mode = 0;
        else if (!strcmp(e, "reallyzero") || !strcmp(e, "feather")) mode = 1;  // feather: where Feather cannot run (sharpen_fg.c)
        else return -1;  // apklayer (ours), or a name we do not know
    }
    return mode;
}

static zfg *zfg_new(void)
{
    int mode = engine_mode();
    zfg *z = mode < 0 ? nullptr : new (std::nothrow) zfg();
    if (!z) return nullptr;
    for (Ctx &c : z->c) c.fd = -1;
    z->gpu_us = -1;
    z->mode = mode;
    z->probe.fd = -1;
    return z;
}

// the instance and the first device that takes the probe buffer: 0, or -1
static int open_device(zfg *z, const zfg_buf *probe)
{
    std::lock_guard<std::mutex> l(common.m);
    z->lib = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
    z->gipa = z->lib ? (PFN_vkGetInstanceProcAddr)dlsym(z->lib, "vkGetInstanceProcAddr") : nullptr;
    PFN_vkCreateInstance create = z->gipa ? (PFN_vkCreateInstance)z->gipa(nullptr, "vkCreateInstance") : nullptr;
    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO };
    app.pApplicationName = "apklayer-shell framegen"; app.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo ic = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
    ic.pApplicationInfo = &app;
    VkResult r = common.inst ? VK_SUCCESS : create ? create(&ic, nullptr, &common.inst) : VK_ERROR_INCOMPATIBLE_DRIVER;
    if (r != VK_SUCCESS) { common.inst = VK_NULL_HANDLE; z->soft = out_of(r); return -1; }
    z->inst = common.inst;
    common.inst_refs++;
#define X(f) z->f = (PFN_##f)z->gipa(z->inst, #f);
    INST_FNS(X)
#undef X
    uint32_t np = 0;
    VkPhysicalDevice pds[8];
    z->vkEnumeratePhysicalDevices(z->inst, &np, nullptr);
    if (np > 8) np = 8;
    if (z->vkEnumeratePhysicalDevices(z->inst, &np, pds) < 0) np = 0;
    for (int pass = 0; pass < 2 && !z->dev; pass++)  // a dedicated GPU first (the one that takes the app's buffers is the GL side's)
        for (uint32_t i = 0; i < np && !z->dev && !z->soft; i++) {  // soft: the right GPU, only not now
            VkPhysicalDeviceProperties pr;
            z->vkGetPhysicalDeviceProperties(pds[i], &pr);
            int discrete = pr.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
            if ((pass == 0) != discrete || pr.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU) continue;
            device_make(z, pds[i], probe);
        }
    if (!z->dev && z->soft) return -1;
    if (!z->dev) { fprintf(stderr, "[sharpen] ZeroFG: no Vulkan 1.3 device takes the app's buffers: our motion pass\n"); return -1; }
    fprintf(stderr, "[sharpen] frame generation: %s\n", z->name);
    return 0;
}

static void job_end(zfg *z);

static void end(zfg *z)
{
    std::lock_guard<std::mutex> l(common.m);
    device_free(z);
    if (z->inst && --common.inst_refs == 0) { z->vkDestroyInstance(z->inst, nullptr); common.inst = VK_NULL_HANDLE; }
    if (z->lib) dlclose(z->lib);
    delete z;
}

static void *end_later(void *arg)
{
    zfg *z = (zfg *)arg;
    z->stuck = 0;
    if (!idle(z, 2000)) {  // it hangs: the next engine gets a device of its own
        int fine = 0;
        z->sd->bad.compare_exchange_strong(fine, 1);
        do z->stuck = 0; while (!idle(z, 1000));
    }
    end(z);
    closing--;
    return nullptr;
}

extern "C" int zfg_closing(void) { return closing; }

extern "C" void zfg_close(struct zfg *z)
{
    if (!z) return;
    job_end(z);
    if (idle(z, WAIT_MS)) { end(z); return; }
    closing++;  // its work hangs, or a full GPU is slow: a thread frees it when that is over
    pthread_t th;
    if (pthread_create(&th, nullptr, end_later, z) == 0) pthread_detach(th);
    else closing--;  // left as it is: the GPU may still write into it
}

// compute can write a buffer of this format and modifier
static int storable(zfg *z, VkFormat fmt, uint64_t modifier)
{
    VkPhysicalDeviceExternalImageFormatInfo xi = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO, nullptr, VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT };
    VkPhysicalDeviceImageDrmFormatModifierInfoEXT mi = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_DRM_FORMAT_MODIFIER_INFO_EXT, &xi, modifier, VK_SHARING_MODE_EXCLUSIVE, 0, nullptr };
    VkPhysicalDeviceImageFormatInfo2 fi = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2, &mi, fmt, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT, VK_IMAGE_USAGE_STORAGE_BIT, 0 };
    VkImageFormatProperties2 fp = { VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2 };
    return z->store && fmt != VK_FORMAT_UNDEFINED && z->vkGetPhysicalDeviceImageFormatProperties2(z->pd, &fi, &fp) == VK_SUCCESS;
}

// out as a storage image: its modifier must allow that usage. -1 is remembered: the slots of a window share one modifier (apklayer patch)
extern "C" int zfg_sharpens(struct zfg *z, const struct zfg_buf *out)
{
    if (!z || !z->dev || !z->store || z->cas_state < 0) return 0;
    if (z->cas_state > 0 && get(z, out, 2)) return 1;
    const char *e = getenv("APKLAYER_FRAMEGEN_ZFG_DIRECT");  // 0: zmid and the GL pass as before (a test knob)
    VkFormat fmt = vkfmt(out->fourcc);
    int ok = !(e && !strcmp(e, "0")) && storable(z, fmt, out->modifier) &&
             (z->cas_pipe || cas_make(z) == 0) && get(z, out, 2);
    if (ok) { z->cas_state = 1; return 1; }
    if (!idle(z, WAIT_MS)) return 0;
    cas_free(z);
    z->cas_state = -1;
    fprintf(stderr, "[sharpen] ZeroFG: output modifier 0x%llx not written by compute: sharpened by GL\n", (unsigned long long)out->modifier);
    return 0;
}

// ReallyZero can write a buffer of ours with this modifier itself (zfg_draw): only pictures it draws unsharpened (apklayer patch)
extern "C" int zfg_writes(struct zfg *z, uint32_t fourcc, uint64_t modifier) { return z && z->dev && z->mode && storable(z, vkfmt(fourcc), modifier); }

static void forget_ino(zfg *z, ino_t ino);

extern "C" void zfg_forget(struct zfg *z, int fd)
{
    struct stat st;
    if (!z || fd < 0 || fstat(fd, &st) < 0) return;
    if (z->running && !z->done.load(std::memory_order_acquire) && z->ngone < (int)(sizeof z->gone / sizeof z->gone[0])) { z->gone[z->ngone++] = st.st_ino; return; }
    job_end(z);
    forget_ino(z, st.st_ino);
}

static void forget_ino(zfg *z, ino_t ino)
{
    int n = 0;
    for (Ent &e : z->e) if (e.img && e.ino == ino) { e.ino = 0; n++; }
    if (!n) return;
    z->late = 1;
    idle(z, WAIT_MS);  // frees them, now or when the GPU is done with them
}

extern "C" double zfg_gpu_us(struct zfg *z)
{
    if (!z || z->running) return -1;
    double r = z->gpu_us;
    z->gpu_us = -1;
    return r;
}

extern "C" const char *zfg_name(struct zfg *z) { return z && !z->running ? z->name : ""; }

static void mid_free(zfg *z)
{
    if (z->midview) z->vkDestroyImageView(z->dev, z->midview, nullptr);
    if (z->mid) z->vkDestroyImage(z->dev, z->mid, nullptr);
    if (z->midmem) z->vkFreeMemory(z->dev, z->midmem, nullptr);
    z->midview = VK_NULL_HANDLE; z->mid = VK_NULL_HANDLE; z->midmem = VK_NULL_HANDLE; z->zw = z->zh = 0;
}

extern "C" void zfg_release(struct zfg *z)
{
    if (!z) return;
    job_end(z);
    if (!z->zi || !z->mid || !idle(z, WAIT_MS)) return;
    z->jw = z->jh = 0;  // zfg_ready sizes the engine again
    mid_free(z);
    z->zi->Release();
}

static int size_engine(zfg *z, int w, int h, VkFormat fmt)
{
    if (z->zi && z->zw == w && z->zh == h && z->zfmt == fmt && z->mid) return 0;
    if (!idle(z, 2000)) return -1;  // on zfg_ready's thread
    mid_free(z);
    if (z->zi->Resize((uint32_t)w, (uint32_t)h, fmt, VK_FORMAT_A2B10G10R10_UNORM_PACK32) != zerofg::Status::kSuccess) return -1;
    VkImageCreateInfo ci = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    ci.imageType = VK_IMAGE_TYPE_2D; ci.format = VK_FORMAT_A2B10G10R10_UNORM_PACK32; ci.extent = { (uint32_t)w, (uint32_t)h, 1 }; ci.mipLevels = 1; ci.arrayLayers = 1;
    ci.samples = VK_SAMPLE_COUNT_1_BIT; ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT; ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (z->vkCreateImage(z->dev, &ci, nullptr, &z->mid) != VK_SUCCESS) { z->mid = VK_NULL_HANDLE; return -1; }
    VkMemoryRequirements rq;
    z->vkGetImageMemoryRequirements(z->dev, z->mid, &rq);
    int mt = mem_type(z, rq.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkMemoryAllocateInfo ai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, rq.size, (uint32_t)mt };
    if (mt < 0 || z->vkAllocateMemory(z->dev, &ai, nullptr, &z->midmem) != VK_SUCCESS) { z->midmem = VK_NULL_HANDLE; return -1; }
    if (z->vkBindImageMemory(z->dev, z->mid, z->midmem, 0) != VK_SUCCESS) return -1;
    VkImageViewCreateInfo vi = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
    vi.image = z->mid; vi.viewType = VK_IMAGE_VIEW_TYPE_2D; vi.format = ci.format; vi.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    if (z->vkCreateImageView(z->dev, &vi, nullptr, &z->midview) != VK_SUCCESS) { z->midview = VK_NULL_HANDLE; return -1; }
    z->zw = w; z->zh = h; z->zfmt = fmt; z->mid_new = 1;
    return 0;
}

// what the thread does: the device when there is none yet, then the engine's working set for the size
static void *job(void *arg)
{
    zfg *z = (zfg *)arg;
    if (z->probe.fd >= 0) {
        if (open_device(z, &z->probe) < 0) z->failed = 1;
        close(z->probe.fd);
        z->probe.fd = -1;
    }
    z->device.store(z->failed ? 3 : z->discrete ? 1 : 2, std::memory_order_release);
    if (!z->failed && size_engine(z, z->jw, z->jh, vkfmt(z->jfourcc)) < 0) z->sick = 1;
    const char *e = getenv("APKLAYER_FRAMEGEN_ZFG_SHARP");  // zcas.comp's pipeline with the rest (zfg_sharpens), where its sharpening is asked for
    if (e && atof(e) > 0 && !z->failed && !z->discrete && z->store && !z->cas_pipe && z->cas_state == 0 && cas_make(z) < 0) cas_free(z);
    z->done.store(1, std::memory_order_release);
    return nullptr;
}

static void job_start(zfg *z, int w, int h, uint32_t fourcc)
{
    z->jw = w; z->jh = h; z->jfourcc = fourcc;
    z->done.store(0, std::memory_order_relaxed);
    if (pthread_create(&z->th, nullptr, job, z) == 0) z->running = 1;
    else job(z);
}

// the thread is waited for (at once when it is done), and what was forgotten meanwhile freed
static void job_end(zfg *z)
{
    if (!z->running) return;
    pthread_join(z->th, nullptr);
    z->running = 0;
    for (int i = 0; i < z->ngone; i++) if (z->dev) forget_ino(z, z->gone[i]);
    z->ngone = 0;
}

extern "C" struct zfg *zfg_start(const struct zfg_buf *probe, int w, int h, uint32_t fourcc)
{
    zfg *z = zfg_new();
    if (!z) return nullptr;
    z->probe = *probe;
    z->probe.fd = dup(probe->fd);
    if (z->probe.fd < 0) { z->failed = z->soft = 1; z->device = 3; return z; }  // no file descriptor left
    job_start(z, w, h, fourcc);
    return z;
}

extern "C" int zfg_device(struct zfg *z)
{
    if (!z) return -1;
    int d;
    while (!(d = z->device.load(std::memory_order_acquire))) usleep(1000);  // no std::atomic wait in Sailfish's libstdc++
    return d == 3 ? -1 : d == 1;
}

extern "C" int zfg_ready(struct zfg *z, int w, int h, uint32_t fourcc, int wait)
{
    if (!z) return -1;
    if (z->running && !wait && !z->done.load(std::memory_order_acquire)) return 0;
    job_end(z);
    if (z->failed) return z->soft ? -2 : -1;
    if (z->sick || z->sd->bad == 2) return -2;
    if ((z->jw != w || z->jh != h || vkfmt(z->jfourcc) != vkfmt(fourcc)) && vkfmt(fourcc) != VK_FORMAT_UNDEFINED) {
        job_start(z, w, h, fourcc);
        if (!wait) return 0;
        job_end(z);
    }
    return z->sick ? -2 : 1;
}

static void barrier(zfg *z, VkCommandBuffer cb, VkImage img, VkImageLayout from, VkImageLayout to, uint32_t srcq, uint32_t dstq, VkAccessFlags sa, VkAccessFlags da)
{
    VkImageMemoryBarrier b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
    b.srcAccessMask = sa; b.dstAccessMask = da; b.oldLayout = from; b.newLayout = to; b.srcQueueFamilyIndex = srcq; b.dstQueueFamilyIndex = dstq; b.image = img;
    b.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    z->vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
}

// the next context still runs (a picture drawn ahead is on the GPU): for how long (s), and the caller draws later instead of blocking here; 0: it is free, and no other hangs (apklayer patch)
extern "C" double zfg_busy(struct zfg *z)
{
    if (!z) return 0;
    for (int i = 0; i < CTXS; i++) {
        Ctx *c = &z->c[(z->next + i) % CTXS];
        double t = now_s() - c->t0;
        if (!c->pending || c->fd < 0 || (i && t < 1)) continue;  // one that ran for over a second: the GPU hangs, also with contexts left
        struct pollfd p = { c->fd, POLLIN, 0 };
        if (poll(&p, 1, 0) == 0) return t > 1e-6 ? t : 1e-6;
    }
    return 0;
}

extern "C" int zfg_draw(struct zfg *z, const struct zfg_buf *a, const struct zfg_buf *b, uint64_t seqa, uint64_t seqb, float t, const struct zfg_buf *out, float amt, int wait_fd, int *fence)
{
    *fence = -1;
    if (!z || !z->zi || !(t > 0.0f && t < 1.0f) || a->w != b->w || a->h != b->h || a->fourcc != b->fourcc) { if (wait_fd >= 0) close(wait_fd); return -1; }
    // apklayer patch: at the pictures' own size ReallyZero (its shaders name no output format) writes into out itself where compute can: the copy from mid cost 11 us of a 1280x720 picture on an RTX 5060 Ti
    static int no_direct = -1;
    if (no_direct < 0) { const char *e = getenv("APKLAYER_FRAMEGEN_ZFG_DIRECT"); no_direct = e && !strcmp(e, "0"); }  // 0: always through mid (a test knob)
    if (z->st_mod != out->modifier || z->st_fmt != vkfmt(out->fourcc)) { z->st_mod = out->modifier; z->st_fmt = vkfmt(out->fourcc); z->st_ok = storable(z, z->st_fmt, z->st_mod); }
    Ent *ea = get(z, a, 0), *eb = get(z, b, 0), *eo = nullptr;
    int into = z->mode && amt <= 0 && !no_direct && z->st_ok && out->w == a->w && out->h == a->h;
    if (into && !(eo = get(z, out, 2))) into = z->st_ok = 0;
    if (!eo) eo = get(z, out, amt > 0 ? 2 : 1);
    if (!ea || !eb || !eo || size_engine(z, a->w, a->h, ea->fmt) < 0) { if (wait_fd >= 0) close(wait_fd); return -1; }
    int ci = z->next;
    Ctx *c = &z->c[ci];
    if (!ctx_wait(z, c, 2000)) { if (wait_fd >= 0) close(wait_fd); return -1; }  // (zfg_busy: not on the main thread)
    if (z->late) idle(z, 0);
    z->next = (z->next + 1) % CTXS;
    VkCommandBufferBeginInfo bg = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    VkCommandBuffer cb = c->cb;
    z->vkBeginCommandBuffer(cb, &bg);
    z->vkCmdResetQueryPool(cb, c->qp, 0, 2);
    z->vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, c->qp, 0);
    uint32_t fq = z->foreign ? VK_QUEUE_FAMILY_FOREIGN_EXT : VK_QUEUE_FAMILY_IGNORED, oq = z->foreign ? z->qf : VK_QUEUE_FAMILY_IGNORED;
    for (int i = 0; i < (ea == eb ? 1 : 2); i++) {  // the pictures: acquired from their producer (the app, or the GL filter) each time
        Ent *e = i ? eb : ea;
        barrier(z, cb, e->img, e->seen ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, fq, oq, 0, VK_ACCESS_SHADER_READ_BIT);
        e->seen = 1;
    }
    if (into) barrier(z, cb, eo->img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, 0, VK_ACCESS_SHADER_WRITE_BIT);
    else barrier(z, cb, z->mid, z->mid_new ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED,
            VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_SHADER_WRITE_BIT);
    if (!into) z->mid_new = 0;
    auto wrap = [&](VkImage im, VkImageView v, VkFormat f, VkImageLayout l, VkImageUsageFlags u, uint64_t seq) {
        zerofg::Image r; r.image = im; r.view = v; r.layout = l; r.format = f; r.width = (uint32_t)a->w; r.height = (uint32_t)a->h; r.usage = u; r.sequence = seq; return r; };
    zerofg::Status st = z->zi->Interpolate(cb, (uint32_t)ci, wrap(ea->img, ea->view, ea->fmt, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_USAGE_SAMPLED_BIT, seqa),
        wrap(eb->img, eb->view, eb->fmt, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_USAGE_SAMPLED_BIT, seqb), t,
        wrap(into ? eo->img : z->mid, into ? eo->view : z->midview, VK_FORMAT_A2B10G10R10_UNORM_PACK32 /* what the engine was sized for; its shaders write any */, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, 0));
    if (st != zerofg::Status::kSuccess) {
        static int said;
        if (!said++) fprintf(stderr, "[sharpen] ZeroFG: Interpolate failed (status %d)\n", (int)st);
        z->vkEndCommandBuffer(cb);
        if (wait_fd >= 0) close(wait_fd);
        z->sick = 1;  // its records count work as done that never ran: not drawn with again
        return -1;
    }
    // ZeroFG's picture (the input size) into the output slot (the window's size), released to its consumer (the compositor)
    if (into) barrier(z, cb, eo->img, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, z->foreign ? z->qf : VK_QUEUE_FAMILY_IGNORED, fq, VK_ACCESS_SHADER_WRITE_BIT, 0);
    else if (amt > 0) {  // apklayer patch: sharpened by zcas.comp in one step (no blit into a dmabuf of 8 bits, no GL pass, no fence between the two APIs)
        barrier(z, cb, z->mid, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT);
        barrier(z, cb, eo->img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, 0, VK_ACCESS_SHADER_WRITE_BIT);
        VkDescriptorImageInfo in = { VK_NULL_HANDLE, z->midview, VK_IMAGE_LAYOUT_GENERAL }, oi = { VK_NULL_HANDLE, eo->view, VK_IMAGE_LAYOUT_GENERAL };
        VkWriteDescriptorSet wr[2] = { { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, c->cas, 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &in, nullptr, nullptr },
                                       { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, c->cas, 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &oi, nullptr, nullptr } };
        z->vkUpdateDescriptorSets(z->dev, 2, wr, 0, nullptr);  // this context's set: its last use is over (ctx_wait)
        struct { int32_t w, h; float amt; } pc = { out->w, out->h, amt };
        z->vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, z->cas_pipe);
        z->vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, z->cas_pl, 0, 1, &c->cas, 0, nullptr);
        z->vkCmdPushConstants(cb, z->cas_pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
        z->vkCmdDispatch(cb, ((uint32_t)out->w + 7) / 8, ((uint32_t)out->h + 7) / 8, 1);
        barrier(z, cb, eo->img, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, z->foreign ? z->qf : VK_QUEUE_FAMILY_IGNORED, fq, VK_ACCESS_SHADER_WRITE_BIT, 0);
    } else {
        barrier(z, cb, z->mid, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
        barrier(z, cb, eo->img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, 0, VK_ACCESS_TRANSFER_WRITE_BIT);
        VkImageBlit bl = {};
        bl.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }; bl.dstSubresource = bl.srcSubresource;
        bl.srcOffsets[1] = { a->w, a->h, 1 }; bl.dstOffsets[1] = { out->w, out->h, 1 };
        z->vkCmdBlitImage(cb, z->mid, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, eo->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bl, VK_FILTER_LINEAR);
        barrier(z, cb, eo->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL, z->foreign ? z->qf : VK_QUEUE_FAMILY_IGNORED, fq, VK_ACCESS_TRANSFER_WRITE_BIT, 0);
        barrier(z, cb, z->mid, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, VK_ACCESS_TRANSFER_READ_BIT, 0);
    }
    z->vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, c->qp, 1);
    if (seen(z, z->vkEndCommandBuffer(cb)) != VK_SUCCESS) { if (wait_fd >= 0) close(wait_fd); z->sick = 1; return -1; }
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
    VkPipelineStageFlags ws = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    if (wait_fd >= 0) {  // the GL filter's pictures: wait for the GL work (a sync fd as a temporary semaphore payload), else for all of it on the CPU
        VkImportSemaphoreFdInfoKHR imp = { VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_FD_INFO_KHR, nullptr, c->wait, VK_SEMAPHORE_IMPORT_TEMPORARY_BIT, VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT, wait_fd };
        if (z->vkImportSemaphoreFdKHR && z->vkImportSemaphoreFdKHR(z->dev, &imp) == VK_SUCCESS) { si.waitSemaphoreCount = 1; si.pWaitSemaphores = &c->wait; si.pWaitDstStageMask = &ws; }
        else { struct pollfd p = { wait_fd, POLLIN, 0 }; poll(&p, 1, 1000); close(wait_fd); }
    }
    si.commandBufferCount = 1; si.pCommandBuffers = &cb;
    {
        std::lock_guard<std::mutex> l(queue_mu);
        if (seen(z, z->vkQueueSubmit(z->q, 1, &si, c->fence)) != VK_SUCCESS) { z->sick = 1; return -1; }
    }
    c->pending = 1; c->timed = 1; c->t0 = now_s();
    if (z->vkGetFenceFdKHR) {
        VkFenceGetFdInfoKHR gi = { VK_STRUCTURE_TYPE_FENCE_GET_FD_INFO_KHR, nullptr, c->fence, VK_EXTERNAL_FENCE_HANDLE_TYPE_SYNC_FD_BIT };
        int fd = -1;
        if (seen(z, z->vkGetFenceFdKHR(z->dev, &gi, &fd)) == VK_SUCCESS) {  // the export resets the fence: the next use of this context waits for our copy
            if (fd < 0) { c->exported_done = 1; return 0; }  // signalled already
            c->fd = fd;
            if ((*fence = dup(fd)) >= 0) return 0;
        }
    }
    return ctx_wait(z, c, 1000) ? 0 : -1;  // no sync fd to hand on: done before the window shows it
}
