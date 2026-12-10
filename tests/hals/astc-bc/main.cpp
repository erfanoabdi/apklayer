// vulkan-astc-bc-test: the HAL's ASTC emulation, RGBA8 against BC3 output (APKLAYER_VULKAN_TEXTURE_BC), on the host's GPU.
//   vulkan-astc-bc-test [--gpu NAME] [--image PNG/JPG] [--hal vulkan.apklayer.so] [-v] check [quick]
//   vulkan-astc-bc-test [--gpu NAME] [--image PNG/JPG] [--hal vulkan.apklayer.so] bench [size N] [block BXxBY] [taps T] [screen WxH] [reps R] [srgb]
// check: correctness against astcenc (check.h); bench: decode and sampling GPU time (bench.h). Emulation is forced on a GPU that has ASTC.
// --hal: the texture emulation of a built vulkan.apklayer.so loaded with bionic_translation (hal-so.h) instead of the sources compiled in.
// Built by tests/hals/astc-bc/build.sh (astcenc and stb_image from an astc-encoder source tree).
#include "check.h"
#include "bench.h"
#include "hal-so.h"

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#if __has_include("ThirdParty/stb_image.h")  // astc-encoder 4 and later; 2.x and 3.x keep it beside the sources
#include "ThirdParty/stb_image.h"
#else
#include "stb_image.h"
#endif

static Picture loadPhoto(const char* path) {
    Picture p;
    int w, h, n;
    uint8_t* data = stbi_load(path, &w, &h, &n, 4);
    if (!data) { printf("FAIL cannot read %s\n", path); exit(1); }
    p.w = w;
    p.h = h;
    p.rgba.assign(data, data + size_t(w) * h * 4);
    stbi_image_free(data);
    return p;
}

int main(int argc, char** argv) {
    const char *gpu = nullptr, *image = nullptr, *hal = nullptr;
    bool verbose = false;
    int i = 1;
    for (; i < argc && argv[i][0] == '-'; i++) {
        if (!strcmp(argv[i], "--gpu") && i + 1 < argc) gpu = argv[++i];
        else if (!strcmp(argv[i], "--image") && i + 1 < argc) image = argv[++i];
        else if (!strcmp(argv[i], "--hal") && i + 1 < argc) hal = argv[++i];
        else if (!strcmp(argv[i], "-v")) verbose = true;
    }
    if (i >= argc) { printf("usage: vulkan-astc-bc-test [--gpu NAME] [--image FILE] [--hal LIB] [-v] check [quick] | bench [size N] [block BXxBY] [taps T] [screen WxH] [reps R] [srgb]\n"); return 2; }
    setenv("APKLAYER_VULKAN_TEXTURE_EMULATION", "force", 0);
    Vk vk;
    if (!(hal ? loadHal(hal, &vk.hal) : linkedHal(&vk.hal))) return 1;
    if (int r = vk.init(gpu)) return r;
    Picture photo;
    if (image) photo = loadPhoto(image);
    int result;
    if (!strcmp(argv[i], "check")) {
        result = check(vk, image ? &photo : nullptr, verbose, i + 1 < argc && !strcmp(argv[i + 1], "quick"));
    } else if (!strcmp(argv[i], "bench")) {
        BenchOptions o;
        for (int j = i + 1; j < argc; j++) {
            const char* v = j + 1 < argc ? argv[j + 1] : "";
            if (!strcmp(argv[j], "size")) o.size = atoi(v), j++;
            else if (!strcmp(argv[j], "block")) sscanf(v, "%ux%u", &o.bx, &o.by), j++;
            else if (!strcmp(argv[j], "taps")) o.taps = atoi(v), j++;
            else if (!strcmp(argv[j], "screen")) sscanf(v, "%ux%u", &o.screenW, &o.screenH), j++;
            else if (!strcmp(argv[j], "reps")) o.reps = atoi(v), j++;
            else if (!strcmp(argv[j], "srgb")) o.srgb = true;
        }
        result = bench(vk, image ? &photo : nullptr, o);
    } else {
        printf("unknown mode %s\n", argv[i]);
        return 2;
    }
    vk.finish();
    return result;
}
