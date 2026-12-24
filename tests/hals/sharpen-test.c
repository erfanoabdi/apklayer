/* bridge/shell/sharpen.c without a compositor: a raw RGBX picture goes into a dmabuf (a linear gbm buffer on the first render node), through the
 * upscale pass, and back as raw RGBX. tests/vm/sharpen.py compares the result with a bilinear stretch. Usage: sharpen-test in.raw w h out.raw ow oh [sharpness [accepted modifier, hex]]
 * SHARPEN_SEQ=N: in.raw holds N frames of w x h one after the other, out.raw gets N outputs (each frame in its own buffer; the pass keeps no state between frames: tests/vm/shimmer.py).
 * SHARPEN_FRAMEGEN=t (with SHARPEN_SEQ=2): out.raw gets a third picture, framegen_slots_render of the two filtered outputs at t (the frame-generation blend of
 * filtered pictures); with SHARPEN_LOOPS the blend is timed too.
 * SHARPEN_FG_UP=1 (with SHARPEN_SEQ=2): frame generation at the game's size with the filter after it (framegen_up_render_async), checked
 * against the picture drawn at w x h, imported back and filtered as an app frame, and
 * a real frame against the filter alone; out.raw gets both new pictures. SHARPEN_FG_UP_LOOPS=n: n app frames each way, old (the filter on each frame at the
 * window size, framegen over its pictures) and new, interleaved over SHARPEN_FG_UP_ROUNDS rounds (3), SHARPEN_FG_PAIR pictures a frame (2), each waited for.
 * SHARPEN_FG_START=ms (with SHARPEN_SEQ=2, APKLAYER_FRAMEGEN_ZFG_WAIT=0): framegen's start as the shell has it, a picture every ms: 6 real frames, 30 in-between
 * pictures, then the same at a new size (64 lines fewer); prints how long the calling thread (the shell's main thread) stood in the calls. */
#define _GNU_SOURCE
#include <fcntl.h>
#include <gbm.h>
#include <poll.h>
#include <stdio.h>
#include <time.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "../../bridge/shell/sharpen.h"

static struct { int fd; uint32_t stride, off; uint64_t mod; } src[8];  /* the first producer buffers (fg_start uses two; with src[2] and fr < 2 below gcc 14 -O2 gets fr % 8 wrong from frame 8 on) */
static void wait_fd(int fd) { if (fd >= 0) { struct pollfd pf = { fd, POLLIN, 0 }; poll(&pf, 1, 1000); close(fd); } }
static double ms_since(const struct timespec *t0) { struct timespec t1; clock_gettime(CLOCK_MONOTONIC, &t1); return (t1.tv_sec - t0->tv_sec) * 1e3 + (t1.tv_nsec - t0->tv_nsec) / 1e6; }

static int cmp_px(const char *what, const uint8_t *x, const uint8_t *y, size_t n, int tol)
{
    int maxd = 0; size_t off = 0;
    for (size_t i = 0; i < n; i++) { if ((i & 3) == 3) continue; int d = abs((int)x[i] - (int)y[i]); if (d > maxd) maxd = d; off += d > 2; }
    fprintf(stderr, "framegen up: %s: max difference %d, %zu values off by more than 2\n", what, maxd, off);
    return maxd > tol;
}

/* SHARPEN_FG_UP (see the top): 0 passed, else the exit code */
static int fg_up(struct sharpen *s, int w, int h, int ow, int oh, float sharp, uint8_t **out, int *nseq)
{
    int sl, f2, fence, ref, gsl, tol = getenv("SHARPEN_FG_UP_TOL") ? atoi(getenv("SHARPEN_FG_UP_TOL")) : 2;
    float t = getenv("SHARPEN_FG_UP_T") ? (float)atof(getenv("SHARPEN_FG_UP_T")) : 0.5f;
    size_t px = (size_t)ow * oh * 4;
    uint8_t *o2 = realloc(*out, px * (*nseq + 2)), *a = malloc(px), *b = malloc(px);
    if (!o2 || !a || !b) return 2;
    *out = o2;
    framegen_set_pair(s, 1, 2);  /* the new way: the picture at w x h, upscaled after */
    int rc = framegen_up_render_async(s, 0, 1, t, ow, oh, sharp, &sl, &f2, &fence);
    if (rc != 0) { fprintf(stderr, "framegen up failed (%d)\n", rc); return 8; }
    wait_fd(fence);
    if (sharpen_readback(s, sl, a) < 0) return 6;
    sharpen_slot_release(s, sl);
    framegen_set_pair(s, 1, 2);  /* the reference: the same picture at w x h into an output slot, imported back as app buffer 2 and filtered */
    if (framegen_render_async(s, 0, 1, t, w, h, &gsl, &f2, &fence) != 0) { fprintf(stderr, "framegen at the game's size failed\n"); return 8; }
    wait_fd(fence);
    struct sharpen_out g;
    if (sharpen_slot_info(s, gsl, &g) < 0 || sharpen_import(s, 2, g.fourcc, g.w, g.h, 1, &g.fd, &g.stride, &g.offset, g.modifier) < 0) { fprintf(stderr, "reimport failed\n"); return 4; }
    close(g.fd);
    if (sharpen_render(s, 2, ow, oh, sharp, &ref, &f2) < 0 || sharpen_readback(s, ref, b) < 0) { fprintf(stderr, "reference render failed\n"); return 5; }
    sharpen_slot_release(s, ref);
    int bad = cmp_px("generated picture vs generated at the game's size then filtered", a, b, px, tol);
    memcpy(o2 + px * *nseq, a, px);
    if (framegen_up_render_async(s, 1, 1, 1.0f, ow, oh, sharp, &sl, &f2, &fence) != 0) return 8;  /* a real frame: the filter alone */
    wait_fd(fence);
    if (sharpen_readback(s, sl, a) < 0) return 6;
    sharpen_slot_release(s, sl);
    if (sharpen_render(s, 1, ow, oh, sharp, &ref, &f2) < 0 || sharpen_readback(s, ref, b) < 0) return 5;
    sharpen_slot_release(s, ref);
    bad |= cmp_px("real frame vs the filter alone", a, b, px, tol);
    memcpy(o2 + px * (*nseq + 1), a, px);
    *nseq += 2;
    sharpen_slot_release(s, gsl);
    sharpen_forget(s, 2);
    free(a); free(b);
    if (getenv("SHARPEN_FG_UP_LOOPS")) {
        int n = atoi(getenv("SHARPEN_FG_UP_LOOPS")), per = getenv("SHARPEN_FG_PAIR") ? atoi(getenv("SHARPEN_FG_PAIR")) : 2;
        int rounds = getenv("SHARPEN_FG_UP_ROUNDS") ? atoi(getenv("SHARPEN_FG_UP_ROUNDS")) : 3;
        if (per < 1) per = 1;
        double ms[2] = { 0, 0 }, gpu[2] = { 0, 0 }; int gn[2] = { 0, 0 };
        long long id = 100;
        for (int r = 0; r < rounds; r++)
            for (int way = 0; way < 2; way++) {  /* 0: old, 1: new */
                int fs[2] = { -1, -1 };
                if (!way) {  /* the previous frame, filtered (untimed) */
                    if (sharpen_render_async(s, 1, ow, oh, sharp, &fs[1], &f2, &fence) < 0) return 5;
                    wait_fd(fence); sharpen_render_done(s);
                }
                struct timespec t0;
                clock_gettime(CLOCK_MONOTONIC, &t0);
                for (int i = 0; i < n; i++, id++) {
                    if (!way) {  /* the filter on the new frame at the window's size (it stays a blend source for the next frame's pictures) */
                        int k;
                        if (sharpen_render_async(s, i & 1, ow, oh, sharp, &k, &f2, &fence) < 0) { fprintf(stderr, "render failed\n"); return 5; }
                        wait_fd(fence); sharpen_render_done(s);
                        if (fs[0] >= 0) sharpen_slot_release(s, fs[0]);
                        fs[0] = fs[1]; fs[1] = k;
                    }
                    framegen_set_pair(s, id, id + 1);
                    for (int j = 0; j < per; j++) {
                        float tt = (float)(j + 1) / (float)(per + 1);
                        rc = way ? framegen_up_render_async(s, (i + 1) & 1, i & 1, tt, ow, oh, sharp, &sl, &f2, &fence)
                                 : framegen_slots_render_async(s, fs[0], fs[1], tt, ow, oh, &sl, &f2, &fence);
                        if (rc != 0) { fprintf(stderr, "framegen loop failed (%d)\n", rc); return 8; }
                        wait_fd(fence);
                        sharpen_render_done(s);
                        sharpen_slot_release(s, sl);
                        double g = framegen_gpu_us(s);
                        if (g >= 0) { gpu[way] += g; gn[way]++; }
                    }
                }
                ms[way] += ms_since(&t0);
                for (int k = 0; k < 2; k++) if (fs[k] >= 0) sharpen_slot_release(s, fs[k]);
            }
        for (int way = 0; way < 2; way++)
            fprintf(stderr, "framegen up timing %s: %.3f ms per app frame, %.3f ms per shown picture (%d frames x %d pictures x %d rounds, %dx%d -> %dx%d), picture GPU by timer %.3f ms (%d)\n",
                    way ? "new (framegen at the game's size, filter after)" : "old (filter first, framegen at the window's size)", ms[way] / (n * rounds), ms[way] / (n * rounds * per), n, per, rounds, w, h, ow, oh,
                    gn[way] ? gpu[way] / gn[way] / 1000 : -1.0, gn[way]);
    }
    return bad ? 9 : 0;
}

/* SHARPEN_FG_START (see the top) */
static int fg_start(struct sharpen *s, int w, int h, int ms)
{
    for (int size = 0; size < 2; size++) {
        if (size) for (int b = 0; b < 2; b++) if (sharpen_import(s, b, 0x34325258u, w, h -= b ? 0 : 64, 1, &src[b].fd, &src[b].stride, &src[b].off, src[b].mod) < 0) { fprintf(stderr, "import failed\n"); return 4; }
        double sum = 0, worst = 0;
        fprintf(stderr, "framegen start %dx%d: calls over 2 ms:", w, h);
        for (int i = 0; i < 36; i++) {
            int sl, f2, fence = -1, real = i < 6, pair = 100 * size + i / 2;
            struct timespec t0;
            if (real) framegen_set_pair(s, -1, -1); else framegen_set_pair(s, pair, pair + 1);
            clock_gettime(CLOCK_MONOTONIC, &t0);
            int rc = framegen_render_async(s, real ? 1 : 0, 1, real ? 1.0f : i % 2 ? 0.66f : 0.33f, w, h, &sl, &f2, &fence);
            double c = ms_since(&t0);
            if (rc != 0) { fprintf(stderr, " failed (%d)\n", rc); return 8; }
            sum += c; if (c > worst) worst = c;
            if (c > 2) fprintf(stderr, " %s%d %.1f", real ? "real" : "between", real ? i : i - 6, c);
            wait_fd(fence); sharpen_render_done(s);
            sharpen_slot_release(s, sl);
            double left = ms - ms_since(&t0);
            if (left > 0) usleep((useconds_t)(left * 1000));
        }
        fprintf(stderr, "; worst %.1f, all 36 %.1f ms\n", worst, sum);
    }
    return 0;
}

/* SHARPEN_MEM=1: what this process holds on the GPU (each DRM client's drm-total-* less drm-shared-* in /proc/self/fdinfo: msm, amdgpu, i915; NVIDIA gives none) and its RSS */
static void mem_line(const char *what)
{
    if (!getenv("SHARPEN_MEM")) return;
    long long seen[64], gpu = 0, shared = 0, rss = 0;
    int ns = 0;
    for (int fd = 0; fd < 256; fd++) {
        char p[64], l[256];
        snprintf(p, sizeof p, "/proc/self/fdinfo/%d", fd);
        FILE *f = fopen(p, "r");
        if (!f) continue;
        long long id = -1, sum = 0, sh = 0, v;
        char u[8];
        while (fgets(l, sizeof l, f)) {
            if (sscanf(l, "drm-client-id: %lld", &v) == 1) id = v;
            else if (!strncmp(l, "drm-total-", 10) || !strncmp(l, "drm-shared-", 11)) {
                u[0] = 0;
                if (sscanf(strchr(l, ':') + 1, "%lld %7s", &v, u) < 1) continue;
                v = !strcmp(u, "KiB") ? v * 1024 : !strcmp(u, "MiB") ? v << 20 : v;
                if (l[4] == 't') sum += v; else sh += v;
            }
        }
        fclose(f);
        for (int i = 0; i < ns; i++) if (seen[i] == id) id = -1;
        if (id >= 0 && ns < 64) { seen[ns++] = id; gpu += sum - sh; shared += sh; }
    }
    FILE *f = fopen("/proc/self/status", "r");
    char l[256];
    while (f && fgets(l, sizeof l, f)) sscanf(l, "VmRSS: %lld", &rss);
    if (f) fclose(f);
    fprintf(stderr, "mem %-34s GPU %7.1f MB, dmabufs %7.1f MB (once per client), RSS %6.1f MB\n", what, gpu / 1e6, shared / 1e6, rss * 1024 / 1e6);
}

/* n raw pictures of buffers 0 and 1, `held` output slots held at once; the ms of the first one */
static double mem_draw(struct sharpen *s, int n, int held, int ow, int oh)
{
    static int id = 5000;
    int sl[16], nh = 0;
    double first = 0;
    for (int i = 0; i < n; i++) {
        int k = -1, f2, fence = -1;
        struct timespec t0;
        clock_gettime(CLOCK_MONOTONIC, &t0);
        if (nh == held) { sharpen_slot_release(s, sl[0]); memmove(sl, sl + 1, sizeof *sl * (size_t)--nh); }
        framegen_set_pair(s, id, id + 1); id++;
        if (framegen_render_async(s, 0, 1, 0.4f, ow, oh, &k, &f2, &fence) != 0) { fprintf(stderr, "mem: a draw failed\n"); break; }
        if (!i) first = ms_since(&t0);
        if (fence >= 0) { struct pollfd pf = { fence, POLLIN, 0 }; poll(&pf, 1, 1000); close(fence); sharpen_render_done(s); }
        sl[nh++] = k;
    }
    while (nh > 0) sharpen_slot_release(s, sl[--nh]);
    return first;
}

static void mem_test(struct sharpen *s, int ow, int oh)
{
    mem_draw(s, 20, 3, ow, oh); mem_line("3 pictures held");
    mem_draw(s, 20, 11, ow, oh); mem_line("after a peak of 11 held");
    mem_draw(s, 1600, 3, ow, oh); mem_line("1600 pictures later, 3 held");
    mem_draw(s, 20, 3, ow * 3 / 4, oh * 3 / 4); mem_line("another size");
    mem_draw(s, 20, 3, ow, oh);
    for (int off = 0; off < 2; off++) {
        struct timespec t0;
        clock_gettime(CLOCK_MONOTONIC, &t0);
        framegen_release(s, off);
        double r = ms_since(&t0);
        mem_line(off ? "released (off)" : "released (idle)");
        usleep(200000);  /* a real gap is longer: right after the frees the driver is still busy unmapping (msm: 40 ms in the next allocations) */
        double f = mem_draw(s, 1, 1, ow, oh);
        fprintf(stderr, "mem: the release took %.1f ms, the next picture's submit %.1f ms (a running one %.1f)\n", r, f, mem_draw(s, 3, 1, ow, oh));
    }
}

int main(int argc, char **argv)
{
    if (argc < 7) { fprintf(stderr, "usage: sharpen-test in.raw w h out.raw ow oh [sharpness]\n"); return 2; }
    setenv("APKLAYER_FRAMEGEN_ZFG_WAIT", "1", 0);  /* the first pictures too are ZeroFG's (0: real frames until its thread is done, as in the shell) */
    int w = atoi(argv[2]), h = atoi(argv[3]), ow = atoi(argv[5]), oh = atoi(argv[6]);
    float sharp = argc > 7 ? (float)atof(argv[7]) : 0.5f;
    int nseq = getenv("SHARPEN_SEQ") ? atoi(getenv("SHARPEN_SEQ")) : 1;
    if (nseq < 1) nseq = 1;
    FILE *f = fopen(argv[1], "rb");
    uint8_t *in = malloc((size_t)w * h * 4 * nseq);
    if (!f || fread(in, 4, (size_t)w * h * nseq, f) != (size_t)w * h * nseq) { fprintf(stderr, "cannot read %s\n", argv[1]); return 2; }
    fclose(f);
    int fd = -1;
    struct gbm_device *gbm = NULL;
    struct sharpen *s = sharpen_open();
    if (argc > 8) {  /* the accepted modifiers: hex, comma separated */
        uint64_t mods[64];
        int n = 0;
        for (char *tok = strtok(argv[8], ","); tok && n < 64; tok = strtok(NULL, ",")) mods[n++] = strtoull(tok, NULL, 16);
        sharpen_accept(s, mods, n);
    }
    int slot = 0, fresh, slots[64];
    mem_line("opened");
    const char *fge = getenv("SHARPEN_FRAMEGEN");
    if (fge && nseq != 2) { fprintf(stderr, "SHARPEN_FRAMEGEN needs SHARPEN_SEQ=2\n"); return 2; }
    uint8_t *out = malloc((size_t)ow * oh * 4 * (nseq + (fge ? 1 : 0)));
    for (int fr = 0; fr < nseq; fr++) {
        /* the producer's buffer: every render node in turn until one allocates it */
        struct gbm_bo *bo = NULL;
        for (int n = getenv("SHARPEN_RENDER_NODE") ? atoi(getenv("SHARPEN_RENDER_NODE")) : 128; n < 140 && !bo; n++) {  /* SHARPEN_RENDER_NODE=129: start at that node (a two-GPU host) */
            if (!gbm) {
                char path[32];
                snprintf(path, sizeof path, "/dev/dri/renderD%d", n);
                fd = open(path, O_RDWR | O_CLOEXEC);
                if (fd < 0) continue;
                gbm = gbm_create_device(fd);
            }
            if (gbm) bo = gbm_bo_create(gbm, (uint32_t)w, (uint32_t)h, GBM_FORMAT_XRGB8888, GBM_BO_USE_LINEAR | GBM_BO_USE_RENDERING);
            if (gbm && !bo) bo = gbm_bo_create(gbm, (uint32_t)w, (uint32_t)h, GBM_FORMAT_XRGB8888, GBM_BO_USE_LINEAR | GBM_BO_USE_WRITE);  /* NVIDIA's gbm has no linear render target */
            if (gbm && !bo) bo = gbm_bo_create(gbm, (uint32_t)w, (uint32_t)h, GBM_FORMAT_XRGB8888, GBM_BO_USE_RENDERING);  /* Mesa's zink (GBM_BACKEND=dri MESA_LOADER_DRIVER_OVERRIDE=zink): no linear buffers; gbm_bo_map copies */
            if (!bo) { if (gbm) gbm_device_destroy(gbm); gbm = NULL; close(fd); }
        }
        if (!bo) { fprintf(stderr, "no gbm buffer\n"); return 3; }
        uint32_t stride, mapstride;
        void *mapdata = NULL;
        uint8_t *map = gbm_bo_map(bo, 0, 0, (uint32_t)w, (uint32_t)h, GBM_BO_TRANSFER_WRITE, &mapstride, &mapdata);
        if (!map) { fprintf(stderr, "cannot map the buffer\n"); return 3; }
        for (int y = 0; y < h; y++)  /* RGBX bytes in, XRGB8888 (B, G, R, X in memory) out */
            for (int x = 0; x < w; x++) {
                const uint8_t *p = in + (((size_t)fr * h + y) * w + x) * 4;
                uint8_t *q = map + (size_t)y * mapstride + (size_t)x * 4;
                q[0] = p[2]; q[1] = p[1]; q[2] = p[0]; q[3] = 255;
            }
        gbm_bo_unmap(bo, mapdata);
        int dfd = gbm_bo_get_fd(bo);
        stride = gbm_bo_get_stride(bo);
        uint32_t off = gbm_bo_get_offset(bo, 0);
        int buf = fr % 8;
        if (!fr && getenv("SHARPEN_FG_PREPARE")) {  /* SHARPEN_FG_PREPARE=0|1|2 (enum framegen_how): the shell's helper first (framegen_prepare); the pictures come out the same (from slots only once their textures' sampling is set, as the stillness probe does) */
            uint64_t mod = gbm_bo_get_modifier(bo);
            if (sharpen_prepare(s, 0x34325258u, w, h, 1, &dfd, &stride, &off, mod) < 0) { fprintf(stderr, "prepare failed\n"); return 4; }
            framegen_prepare(s, 0x34325258u, w, h, 1, &dfd, &stride, &off, mod, (enum framegen_how)atoi(getenv("SHARPEN_FG_PREPARE")), ow, oh, sharp);
        }
        if (sharpen_import(s, buf, 0x34325258u, w, h, 1, &dfd, &stride, &off, gbm_bo_get_modifier(bo)) < 0) { fprintf(stderr, "import failed\n"); return 4; }
        if (sharpen_render(s, buf, ow, oh, sharp, &slot, &fresh) < 0) { fprintf(stderr, "render failed\n"); return 5; }
        if (getenv("SHARPEN_LOOPS")) {  /* timing: that many more frames, each waited for (ms per frame on stderr) */
            int n = atoi(getenv("SHARPEN_LOOPS"));
            struct timespec t0, t1;
            sharpen_slot_release(s, slot);
            clock_gettime(CLOCK_MONOTONIC, &t0);
            double blocked = 0;  /* SHARPEN_ASYNC=1: sharpen_render_async, the calling thread's time (the submit) apart from the fence wait (the shell's loop polls it) */
            int async = getenv("SHARPEN_ASYNC") && atoi(getenv("SHARPEN_ASYNC"));
            for (int i = 0; i < n; i++) {
                int sl, f2, fence = -1;
                struct timespec b0, b1;
                clock_gettime(CLOCK_MONOTONIC, &b0);
                if ((async ? sharpen_render_async(s, buf, ow, oh, sharp, &sl, &f2, &fence) : sharpen_render(s, buf, ow, oh, sharp, &sl, &f2)) < 0) { fprintf(stderr, "render failed\n"); return 5; }
                clock_gettime(CLOCK_MONOTONIC, &b1);
                blocked += (b1.tv_sec - b0.tv_sec) * 1e3 + (b1.tv_nsec - b0.tv_nsec) / 1e6;
                if (fence >= 0) { struct pollfd pf = { fence, POLLIN, 0 }; poll(&pf, 1, 1000); close(fence); sharpen_render_done(s); }
                sharpen_slot_release(s, sl);
            }
            clock_gettime(CLOCK_MONOTONIC, &t1);
            fprintf(stderr, "timing: %.3f ms per frame (%d frames), the calling thread blocked %.3f ms per frame%s\n", ((t1.tv_sec - t0.tv_sec) * 1e3 + (t1.tv_nsec - t0.tv_nsec) / 1e6) / n, n, blocked / n, async ? " (async)" : "");
        }
        if (sharpen_readback(s, slot, out + (size_t)fr * ow * oh * 4) < 0) { fprintf(stderr, "readback failed\n"); return 6; }
        if (fr < 64) slots[fr] = slot;
        if (fr + 1 < nseq && !fge) sharpen_slot_release(s, slot);  /* frame generation keeps both filtered pictures as its sources */
        if (fr < 8) { src[fr].fd = dup(dfd); src[fr].stride = stride; src[fr].off = off; src[fr].mod = gbm_bo_get_modifier(bo); }
        close(dfd);
    }
    if (getenv("SHARPEN_FG_START") && nseq == 2) { int rc = fg_start(s, w, h, atoi(getenv("SHARPEN_FG_START"))); sharpen_close(s); return rc; }
    mem_line("before frame generation");
    const char *fgr = getenv("SHARPEN_FRAMEGEN_RAW");  /* the blend of the two app buffers themselves (no filter: a game at the window's own pixels) */
    if (getenv("SHARPEN_FG_SHARP")) framegen_set_sharp(s, atoi(getenv("SHARPEN_FG_SHARP")));  /* SHARPEN_FG_SHARP=0: the motion pass's bilinear samples */
    if (fgr && nseq == 2 && !fge) {
        framegen_set_pair(s, 1, 2);  /* two consecutive frames: the motion pass */
        int sl = -1, f2 = 0, fence = -1, rc = framegen_render_async(s, 0, 1, (float)atof(fgr), ow, oh, &sl, &f2, &fence);
        if (rc != 0) { fprintf(stderr, "framegen raw blend failed (%d)\n", rc); return 8; }
        if (fence >= 0) { struct pollfd pf = { fence, POLLIN, 0 }; poll(&pf, 1, 1000); close(fence); sharpen_render_done(s); }
        uint8_t *o2 = realloc(out, (size_t)ow * oh * 4 * 3);
        if (!o2 || sharpen_readback(s, sl, o2 + (size_t)2 * ow * oh * 4) < 0) { fprintf(stderr, "readback failed\n"); return 6; }
        out = o2; nseq = 3;
        fprintf(stderr, "framegen raw blend ok\n");
        if (getenv("SHARPEN_FG_LOOPS")) {  /* SHARPEN_FG_LOOPS (not SHARPEN_LOOPS: the filter loop above may refuse a slow GPU): a new pair every 6 blends (30 fps at 180 Hz): the motion estimate is in the average */
            int n = atoi(getenv("SHARPEN_FG_LOOPS"));
            int per = getenv("SHARPEN_FG_PAIR") ? atoi(getenv("SHARPEN_FG_PAIR")) : 6;  /* SHARPEN_FG_PAIR=N: a new pair every N pictures (3 for 30 fps at 100 Hz) */
            if (per < 1) per = 1;
            struct timespec t0, t1;
            double gsum = 0; int gn = 0;
            sharpen_slot_release(s, sl);
            clock_gettime(CLOCK_MONOTONIC, &t0);
            for (int i = 0; i < n; i++) {
                int s2, f3, fc = -1;
                double g = framegen_gpu_us(s);
                if (g >= 0) { gsum += g; gn++; }
                if (getenv("SHARPEN_FG_TIMED")) framegen_set_timed(s, i % atoi(getenv("SHARPEN_FG_TIMED")) == 0);  /* =n: timer queries on one picture in n, as framegen.c */
                if (getenv("SHARPEN_FG_LIGHT")) framegen_set_light(s, 1);
                framegen_set_pair(s, 1000 + i / per, 1001 + i / per);  /* consecutive frames: each one's luma pyramid is reused by the next pair, so the two buffers take turns (always 0 and 1: from the second pair on both pyramids were buffer 1's, no motion at all) */
                if (framegen_render_async(s, i / per & 1, ~(i / per) & 1, (float)(i % per + 1) / (float)(per + 1), ow, oh, &s2, &f3, &fc) != 0) { fprintf(stderr, "framegen blend failed\n"); return 8; }
                if (fc >= 0) { struct pollfd pf = { fc, POLLIN, 0 }; poll(&pf, 1, 1000); close(fc); sharpen_render_done(s); }
                sharpen_slot_release(s, s2);
            }
            clock_gettime(CLOCK_MONOTONIC, &t1);
            fprintf(stderr, "framegen raw timing: %.3f ms per picture (%d pictures, %dx%d), GPU time by timer query %.3f ms (%d measured)\n", ((t1.tv_sec - t0.tv_sec) * 1e3 + (t1.tv_nsec - t0.tv_nsec) / 1e6) / n, n, ow, oh, gn ? gsum / gn / 1000.0 : -1.0, gn);
        }
    }
    if (getenv("SHARPEN_FG_AHEAD") && nseq >= 2) {  /* SHARPEN_FG_AHEAD=N (<= 9): the N pictures of pair (0, 1) one at a time, then all in flight as framegen.c
                                                     * draws ahead (-3, ZeroFG's contexts full: wait for the oldest): the same pixels, and the time of each way */
        int n = atoi(getenv("SHARPEN_FG_AHEAD")), sl[9], fc[9], f2, up = getenv("SHARPEN_FG_UP") ? atoi(getenv("SHARPEN_FG_UP")) : 0;  /* with SHARPEN_FG_UP: at the game's size, the filter after */
        if (n < 1) n = 1;
        if (n > 9) n = 9;
        size_t px = (size_t)ow * oh * 4;
        unsigned char *ref = malloc(px * n), *got = malloc(px * n);
        double ms[2];
        for (int way = 0; way < 2; way++) {
            struct timespec t0, t1;
            clock_gettime(CLOCK_MONOTONIC, &t0);
            int k0 = 0;  /* the oldest picture still in flight */
            for (int i = 0; i < n; i++) {
                framegen_set_pair(s, 500 + way * 2, 501 + way * 2);  /* a new pair for each way: the motion is estimated in both */
                int rc;
                float tt = (float)(i + 1) / (float)(n + 1);
                while ((rc = up ? framegen_up_render_async(s, 0, 1, tt, ow, oh, sharp, &sl[i], &f2, &fc[i]) : framegen_render_async(s, 0, 1, tt, ow, oh, &sl[i], &f2, &fc[i])) == -3 && k0 < i) {
                    if (fc[k0] >= 0) { struct pollfd pf = { fc[k0], POLLIN, 0 }; poll(&pf, 1, 1000); close(fc[k0]); fc[k0] = -1; }
                    k0++;
                }
                if (rc != 0) { fprintf(stderr, "framegen ahead: draw %d failed (%d)\n", i, rc); return 8; }
                if (!way && fc[i] >= 0) { struct pollfd pf = { fc[i], POLLIN, 0 }; poll(&pf, 1, 1000); close(fc[i]); fc[i] = -1; k0 = i + 1; }
            }
            for (int i = k0; i < n; i++) if (fc[i] >= 0) { struct pollfd pf = { fc[i], POLLIN, 0 }; poll(&pf, 1, 1000); close(fc[i]); }
            clock_gettime(CLOCK_MONOTONIC, &t1);
            ms[way] = (t1.tv_sec - t0.tv_sec) * 1e3 + (t1.tv_nsec - t0.tv_nsec) / 1e6;
            for (int i = 0; i < n; i++) {
                if (sharpen_readback(s, sl[i], (way ? got : ref) + px * i) < 0) { fprintf(stderr, "readback failed\n"); return 6; }
                sharpen_slot_release(s, sl[i]);
            }
        }
        int maxd = 0; size_t diff = 0;
        for (size_t i = 0; i < px * n; i++) { int d = abs((int)ref[i] - (int)got[i]); if (d > maxd) maxd = d; diff += d > 2; }
        fprintf(stderr, "framegen ahead: %d pictures, one at a time %.2f ms, in flight %.2f ms, max difference %d, %zu values off by more than 2\n", n, ms[0], ms[1], maxd, diff);
        free(ref); free(got);
        if (maxd > 2) return 9;
    }
    if (getenv("SHARPEN_FG_STILL")) {  /* SHARPEN_FG_STILL=n: framegen's stillness probe on each consecutive pair (and a frame with itself), then n more of them timed */
        int n = atoi(getenv("SHARPEN_FG_STILL"));
        struct timespec t0, t1;
        fprintf(stderr, "framegen still: blocks changed");
        for (int i = 0; i < nseq + n; i++) {
            int fc = -1, a = i < nseq ? i : 0, b = i < nseq - 1 ? i + 1 : i < nseq ? i : 1;
            if (i == nseq) clock_gettime(CLOCK_MONOTONIC, &t0);
            if (framegen_still_async(s, a, b, 0, &fc) != 0) { fprintf(stderr, " probe failed\n"); return 8; }
            if (fc >= 0) { struct pollfd pf = { fc, POLLIN, 0 }; poll(&pf, 1, 1000); close(fc); }
            double d = framegen_still_take(s);
            if (i < nseq) fprintf(stderr, " %.2f%%", d * 100);
        }
        clock_gettime(CLOCK_MONOTONIC, &t1);
        fprintf(stderr, " (the last: a frame with itself); %.3f ms a probe\n", n ? ((t1.tv_sec - t0.tv_sec) * 1e3 + (t1.tv_nsec - t0.tv_nsec) / 1e6) / n : 0.0);
    }
    if (getenv("SHARPEN_FG_UP") && nseq == 2 && !fge && !fgr) { int rc = fg_up(s, w, h, ow, oh, sharp, &out, &nseq); if (rc) return rc; }
    const char *fgs = getenv("SHARPEN_FG_SEQ");  /* SHARPEN_FG_SEQ=t with SHARPEN_SEQ=N (<= 8): out.raw gets the N - 1 pictures at t between consecutive app buffers, in order (an engine's history acts); SHARPEN_FG_WARM=n: the frames are first played round for n or more pictures (a HUD that has been there for a while) */
    if (fgs && !fge && !fgr) {
        int warm = getenv("SHARPEN_FG_WARM") ? (atoi(getenv("SHARPEN_FG_WARM")) + nseq - 1) / nseq * nseq : 0;
        for (int j = 0; j + 1 < nseq + warm; j++) {
            int i = j % nseq;
            framegen_set_pair(s, 1 + j, 2 + j);
            int sl = -1, f2 = 0, fence = -1;
            if (getenv("SHARPEN_FG_LIGHT") && i) framegen_set_light(s, i >= atoi(getenv("SHARPEN_FG_LIGHT")));  /* =n: from picture n (1 or more) on the hybrid's cheap half */
            if (framegen_render_async(s, i % 8, (i + 1) % nseq, (float)atof(fgs), ow, oh, &sl, &f2, &fence) != 0) { fprintf(stderr, "framegen blend failed\n"); return 8; }
            if (fence >= 0) { struct pollfd pf = { fence, POLLIN, 0 }; poll(&pf, 1, 1000); close(fence); sharpen_render_done(s); }
            if (j >= warm && sharpen_readback(s, sl, out + (size_t)i * ow * oh * 4) < 0) { fprintf(stderr, "readback failed\n"); return 6; }
            sharpen_slot_release(s, sl);
        }
        if (getenv("SHARPEN_FG_LOOPS")) {  /* timing with real neighbours: the frames to and fro, SHARPEN_FG_PAIR pictures a pair (SHARPEN_FG_LOOPS above repeats one pair, which has no history) */
            int n = atoi(getenv("SHARPEN_FG_LOOPS")), per = getenv("SHARPEN_FG_PAIR") ? atoi(getenv("SHARPEN_FG_PAIR")) : 1, gn = 0, m = nseq - 1;
            struct timespec t0, t1;
            double gsum = 0;
            clock_gettime(CLOCK_MONOTONIC, &t0);
            for (int i = 0; i < n; i++) {
                int p = i / per, u = p % (2 * m), v = (p + 1) % (2 * m), sl = -1, f2, fc = -1;
                double g = framegen_gpu_us(s);
                if (g >= 0) { gsum += g; gn++; }
                framegen_set_pair(s, 1000 + p, 1001 + p);
                if (framegen_render_async(s, u > m ? 2 * m - u : u, v > m ? 2 * m - v : v, (float)(i % per + 1) / (float)(per + 1), ow, oh, &sl, &f2, &fc) != 0) { fprintf(stderr, "framegen blend failed\n"); return 8; }
                if (fc >= 0) { struct pollfd pf = { fc, POLLIN, 0 }; poll(&pf, 1, 1000); close(fc); sharpen_render_done(s); }
                sharpen_slot_release(s, sl);
            }
            clock_gettime(CLOCK_MONOTONIC, &t1);
            fprintf(stderr, "framegen sequence timing: %.3f ms per picture (%d pictures, %dx%d), GPU time by timer query %.3f ms (%d measured)\n", ((t1.tv_sec - t0.tv_sec) * 1e3 + (t1.tv_nsec - t0.tv_nsec) / 1e6) / n, n, ow, oh, gn ? gsum / gn / 1000.0 : -1.0, gn);
        }
        nseq--;
    }
    if (fge) {
        float t = (float)atof(fge);
        fprintf(stderr, "framegen: sources slot %d and slot %d, t %.2f\n", slots[0], slots[1], t);
        framegen_set_pair(s, 1, 2);
        int sl = -1, f2 = 0, fence = -1, rc = framegen_slots_render_async(s, slots[0], slots[1], t, ow, oh, &sl, &f2, &fence);
        if (rc != 0) { fprintf(stderr, "framegen blend failed (%d)\n", rc); return 8; }
        if (fence >= 0) { struct pollfd pf = { fence, POLLIN, 0 }; poll(&pf, 1, 1000); close(fence); sharpen_render_done(s); }
        if (sharpen_readback(s, sl, out + (size_t)nseq * ow * oh * 4) < 0) { fprintf(stderr, "readback failed\n"); return 6; }
        if (getenv("SHARPEN_LOOPS")) {
            int n = atoi(getenv("SHARPEN_LOOPS"));
            struct timespec t0, t1;
            sharpen_slot_release(s, sl);
            clock_gettime(CLOCK_MONOTONIC, &t0);
            for (int i = 0; i < n; i++) {
                int s2, f3, fc = -1;
                if (framegen_slots_render_async(s, slots[0], slots[1], (float)(i % 7) / 6.0f, ow, oh, &s2, &f3, &fc) != 0) { fprintf(stderr, "framegen blend failed\n"); return 8; }
                if (fc >= 0) { struct pollfd pf = { fc, POLLIN, 0 }; poll(&pf, 1, 1000); close(fc); sharpen_render_done(s); }
                sharpen_slot_release(s, s2);
            }
            clock_gettime(CLOCK_MONOTONIC, &t1);
            fprintf(stderr, "framegen timing: %.3f ms per blend (%d blends, %dx%d)\n", ((t1.tv_sec - t0.tv_sec) * 1e3 + (t1.tv_nsec - t0.tv_nsec) / 1e6) / n, n, ow, oh);
            sl = -1;
        }
        nseq++;
    }
    if (getenv("SHARPEN_MEM") && nseq >= 2) { sharpen_slot_release(s, slot); mem_test(s, ow, oh); }  /* the frame generation memory */
    struct sharpen_out info;
    if (sharpen_slot_info(s, slot, &info) < 0) { fprintf(stderr, "no slot info\n"); return 7; }
    fprintf(stderr, "ok: %dx%d -> %dx%d, output dmabuf stride %u modifier 0x%llx\n", w, h, ow, oh, info.stride, (unsigned long long)info.modifier);
    close(info.fd);
    f = fopen(argv[4], "wb");
    fwrite(out, 4, (size_t)ow * oh * nseq, f);
    fclose(f);
    sharpen_close(s);
    return 0;
}
