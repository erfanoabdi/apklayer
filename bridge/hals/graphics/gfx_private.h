/* apklayer graphics HAL, host side: what graphics.c (allocation) and map.c (CPU access) share. Not exported. */
#pragma once
#include "apklayer/graphics.h"

#include <gbm.h>
#include <stdbool.h>
#include <stdint.h>

#pragma GCC visibility push(hidden)

struct apklayer_gfx {
    int fd;
    struct gbm_device *gbm;
    bool other_gpu;  /* not the compositor's GPU: window buffers must be importable there */
    bool angle;      /* ANGLE handles GPU transfers when a CPU buffer needs staging */
    bool amd;        /* amdgpu: GBM's implicit-modifier layout (pitch aligned its own way) is not what RADV or ANGLE derive from "LINEAR" */
    bool intel;      /* i915 / xe: Mesa GBM's implicit tiled layout, same trap as amd */
    bool shadowed;   /* virtio-gpu: a dma-buf's mmap is the guest's shadow copy, not what the host GPU drew (GBM maps through a transfer) */
    bool tiled_unmappable;  /* GBM imported a tiled buffer but did not map it (NVIDIA): later maps go to the GPU transfer at once */
};

/* YUV plane geometry when GBM lacks native multi-planar allocation (graphics.c packs[]). */
struct pack_spec {
    uint32_t fourcc, base;  /* base: DRM_FORMAT_R8 or DRM_FORMAT_R16 */
    int planes;
    struct { int num, den; int stride_div; } plane[3]; /* plane height = h * num / den; stride = luma stride / stride_div */
};
const struct pack_spec *find_pack(uint32_t fourcc);
/* the DRM format of plane p's own R/RG resource */
uint32_t plane_format(const struct pack_spec *sp, int p);

#pragma GCC visibility pop
