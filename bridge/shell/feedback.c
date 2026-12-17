/* What the compositor imports through zwp_linux_dmabuf_v1: from v4 its default feedback (main device: the GPU it renders on, and
 * tranches of format/modifier pairs from a shared table), before v4 the format/modifier events. Kept: the formats it takes with the
 * LINEAR modifier (dmabuf.c) and the main device (`apklayer-shell --compositor-gpu`, read by the CLI: cli/gpus.cpp). */
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/sysmacros.h>
#include "shell.h"
#ifdef HAVE_SHARPEN_ZFG  /* the Vulkan headers come with ZeroFG (meson.build); libvulkan itself is loaded at run time */
#include <dlfcn.h>
#include <vulkan/vulkan.h>
#endif

uint32_t dmabuf_linear[DMABUF_LINEAR_MAX];
int dmabuf_linear_n;
dev_t dmabuf_main_device;
int dmabuf_have_main_device;

static void add_linear(uint32_t fmt)
{
    for (int i = 0; i < dmabuf_linear_n; i++) if (dmabuf_linear[i] == fmt) return;
    if (dmabuf_linear_n < DMABUF_LINEAR_MAX) dmabuf_linear[dmabuf_linear_n++] = fmt;
}

/* the modifiers the compositor takes for XRGB8888 (sharpen_win.c allocates its output with one of them, never one it was not told about) */
uint64_t dmabuf_xrgb_mods[DMABUF_MODS_MAX];
int dmabuf_xrgb_n;
/* every 8888 format/modifier pair it takes: an explicit modifier it did not list must not reach create_immed (dmabuf.c); printed for the
 * graphics HAL, which gives GPU-render buffers a tiled modifier from these (APKLAYER_SHELL_QUERY=modifiers on --compositor-gpu, cli/gpus.cpp) */
struct dmabuf_pair dmabuf_pairs[DMABUF_PAIRS_MAX];
int dmabuf_pairs_n;
int dmabuf_tracked_format(uint32_t fmt) { return fmt == 0x34324241u || fmt == 0x34324258u || fmt == 0x34325241u || fmt == 0x34325258u; }  /* AB24 XB24 AR24 XR24 */
static void add_pair(uint32_t fmt, uint64_t mod)
{
    if (!dmabuf_tracked_format(fmt)) return;
    for (int i = 0; i < dmabuf_pairs_n; i++) if (dmabuf_pairs[i].format == fmt && dmabuf_pairs[i].modifier == mod) return;
    if (dmabuf_pairs_n < DMABUF_PAIRS_MAX) dmabuf_pairs[dmabuf_pairs_n++] = (struct dmabuf_pair){ fmt, mod };
}
int dmabuf_compositor_lists(uint32_t fmt, uint64_t mod)
{
    for (int i = 0; i < dmabuf_pairs_n; i++) if (dmabuf_pairs[i].format == fmt && dmabuf_pairs[i].modifier == mod) return 1;
    return 0;
}

static void add_xrgb(uint32_t fmt, uint64_t mod)
{
    add_pair(fmt, mod);
    if (fmt != 0x34325258u) return;  /* DRM_FORMAT_XRGB8888 */
    for (int i = 0; i < dmabuf_xrgb_n; i++) if (dmabuf_xrgb_mods[i] == mod) return;
    if (dmabuf_xrgb_n < DMABUF_MODS_MAX) dmabuf_xrgb_mods[dmabuf_xrgb_n++] = mod;
}

/* before v4 */
static void dmabuf_format(void *d, struct zwp_linux_dmabuf_v1 *m, uint32_t fmt) { (void)d; (void)m; (void)fmt; }
static void dmabuf_modifier(void *d, struct zwp_linux_dmabuf_v1 *m, uint32_t fmt, uint32_t hi, uint32_t lo)
{
    (void)d; (void)m;
    if (hi == 0 && lo == 0) add_linear(fmt);  /* DRM_FORMAT_MOD_LINEAR is accepted for this format */
    add_xrgb(fmt, ((uint64_t)hi << 32) | lo);
}
static const struct zwp_linux_dmabuf_v1_listener dmabuf_listener = { dmabuf_format, dmabuf_modifier };

/* v4 feedback */
struct table_entry { uint32_t format, pad; uint64_t modifier; };
static const struct table_entry *table;
static size_t table_n;

static void fb_done(void *d, struct zwp_linux_dmabuf_feedback_v1 *f)
{
    (void)d; (void)f;
    if (getenv("APKLAYER_RUNTIME_DEBUG"))
        fprintf(stderr, "[shell] dmabuf feedback: main device %u:%u, %d formats with LINEAR\n", major(dmabuf_main_device), minor(dmabuf_main_device), dmabuf_linear_n);
    if (getenv("APKLAYER_RUNTIME_DEBUG")) {
        fprintf(stderr, "[shell] dmabuf feedback: XRGB8888 modifiers (%d):", dmabuf_xrgb_n);
        for (int i = 0; i < dmabuf_xrgb_n; i++) fprintf(stderr, " 0x%llx", (unsigned long long)dmabuf_xrgb_mods[i]);
        fprintf(stderr, "\n");
    }
}
static void fb_table(void *d, struct zwp_linux_dmabuf_feedback_v1 *f, int32_t fd, uint32_t size)
{
    (void)d; (void)f;
    if (table) munmap((void *)table, table_n * sizeof *table);
    table = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
    table_n = table == MAP_FAILED ? 0 : size / sizeof *table;
    if (table == MAP_FAILED) table = NULL;
    close(fd);
}
static void fb_main_device(void *d, struct zwp_linux_dmabuf_feedback_v1 *f, struct wl_array *dev)
{
    (void)d; (void)f;
    if (dev->size != sizeof(dev_t)) return;
    memcpy(&dmabuf_main_device, dev->data, sizeof(dev_t));
    dmabuf_have_main_device = 1;
}
static void fb_tranche_done(void *d, struct zwp_linux_dmabuf_feedback_v1 *f) { (void)d; (void)f; }
static void fb_tranche_target(void *d, struct zwp_linux_dmabuf_feedback_v1 *f, struct wl_array *dev) { (void)d; (void)f; (void)dev; }
static void fb_tranche_formats(void *d, struct zwp_linux_dmabuf_feedback_v1 *f, struct wl_array *indices)
{
    (void)d; (void)f;
    const uint16_t *idx;
    wl_array_for_each(idx, indices)
        if (table && *idx < table_n) {
            if (table[*idx].modifier == 0) add_linear(table[*idx].format);
            add_xrgb(table[*idx].format, table[*idx].modifier);
        }
}
static void fb_tranche_flags(void *d, struct zwp_linux_dmabuf_feedback_v1 *f, uint32_t flags) { (void)d; (void)f; (void)flags; }
static const struct zwp_linux_dmabuf_feedback_v1_listener feedback_listener = {
    fb_done, fb_table, fb_main_device, fb_tranche_done, fb_tranche_target, fb_tranche_formats, fb_tranche_flags,
};

void dmabuf_bind(struct wl_registry *r, uint32_t name, uint32_t ver)
{
    dmabuf_mgr = wl_registry_bind(r, name, &zwp_linux_dmabuf_v1_interface, ver < 4 ? ver : 4);
    if (ver >= 4)  /* v4 compositors no longer send format/modifier events */
        zwp_linux_dmabuf_feedback_v1_add_listener(zwp_linux_dmabuf_v1_get_default_feedback(dmabuf_mgr), &feedback_listener, NULL);
    else
        zwp_linux_dmabuf_v1_add_listener(dmabuf_mgr, &dmabuf_listener, NULL);
}

/* The compositor's GPU as its sysfs device directory (the same for its primary and render node); 1 when unknown. */
int print_compositor_gpu(void)
{
    if (!dmabuf_have_main_device) { fprintf(stderr, "[shell] the compositor gives no dmabuf feedback (linux-dmabuf v4)\n"); return 1; }
    char link[64], path[PATH_MAX];
    snprintf(link, sizeof link, "/sys/dev/char/%u:%u/device", major(dmabuf_main_device), minor(dmabuf_main_device));
    if (!realpath(link, path)) { fprintf(stderr, "[shell] %s: %s\n", link, strerror(errno)); return 1; }
    printf("%s\n", path);
    return 0;
}

/* The compositor's 8888 format/modifier pairs as "fourcc:modifier" hex words (APKLAYER_SHELL_QUERY=modifiers on --compositor-gpu, read by the CLI:
 * cli/gpus.cpp). */
int print_compositor_modifiers(void)
{
    for (int i = 0; i < dmabuf_pairs_n; i++) printf("%s%x:%llx", i ? " " : "", dmabuf_pairs[i].format, (unsigned long long)dmabuf_pairs[i].modifier);
    printf("\n");
    return dmabuf_pairs_n ? 0 : 1;
}

/* The machine's GPUs by Vulkan device type, for the CLI's default upscaler (cli/run.cpp): "integrated" only when every GPU is integrated -- a machine
 * with no dedicated GPU (a handheld, a thin laptop, mp100's Vega 8), where SGSR 1 (render-filter fast: one pass) is the cheap default; "discrete" as soon
 * as any dedicated GPU is present, so a hybrid laptop keeps FSR 1. Not matched to the compositor's device: the rule needs only "is there a dedicated GPU
 * worth FSR 1's four passes". "other" (only a CPU or virtual device): FSR 1 keeps. APKLAYER_SHELL_QUERY=devtype on --compositor-gpu; needs no Wayland. */
int print_compositor_devtype(void)
{
#ifdef HAVE_SHARPEN_ZFG
    void *lib = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
    PFN_vkGetInstanceProcAddr gipa = lib ? (PFN_vkGetInstanceProcAddr)dlsym(lib, "vkGetInstanceProcAddr") : NULL;
    PFN_vkCreateInstance create = gipa ? (PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance") : NULL;
    if (create) {
        VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .pApplicationName = "apklayer-shell devtype", .apiVersion = VK_API_VERSION_1_0 };
        VkInstanceCreateInfo ic = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app };
        VkInstance inst = VK_NULL_HANDLE;
        if (create(&ic, NULL, &inst) == VK_SUCCESS) {
            PFN_vkEnumeratePhysicalDevices enumd = (PFN_vkEnumeratePhysicalDevices)gipa(inst, "vkEnumeratePhysicalDevices");
            PFN_vkGetPhysicalDeviceProperties getp = (PFN_vkGetPhysicalDeviceProperties)gipa(inst, "vkGetPhysicalDeviceProperties");
            uint32_t n = 0;
            VkPhysicalDevice pds[8];
            if (enumd && getp && enumd(inst, &n, NULL) >= 0) {
                if (n > 8) n = 8;
                if (enumd(inst, &n, pds) >= 0) {
                    int integrated = 0, discrete = 0;
                    for (uint32_t i = 0; i < n; i++) {
                        VkPhysicalDeviceProperties pr;
                        getp(pds[i], &pr);
                        if (pr.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) discrete = 1;
                        else if (pr.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) integrated = 1;
                    }
                    printf("%s\n", discrete ? "discrete" : integrated ? "integrated" : "other");
                    return 0;
                }
            }
        }
    }
#endif
    fprintf(stderr, "[shell] cannot read the GPU type (no Vulkan): the CLI keeps FSR 1\n");
    return 1;  /* the CLI reads a failed query as not-integrated */
}
