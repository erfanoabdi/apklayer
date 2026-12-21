/* apklayer graphics HAL, host side: persistent CPU copies of tiled buffers this process draws with the CPU.
 *
 * A software-rendered window on a GPU that samples LINEAR only as an external texture (NVIDIA) is tiled (graphics.c alloc_flags), and the
 * driver maps no tiled buffer: every lock read the whole buffer back through the GPU (a draw, glFinish, glReadPixels into a fresh malloc)
 * and every unlock wrote it in again. Only this process's CPU writes such a buffer (its producer; SurfaceFlinger only samples it), so the
 * CPU copy made at its first write lock stays right: later locks, read or write, return it without any GPU work, and an unlock only
 * uploads it (readback.c). The entry holds a dup of the dma-buf, so its inode is not reused while the copy exists, and the import cache
 * of readback.c keeps the large GL import of a buffer that has a copy. Bounded by entries and bytes; copies in use are never evicted.
 * LINEAR buffers the same way (apklayer_gfx_shadow_linear, for apklayer_gfx_map_cpu_drawn): the driver's mmap of such a dma-buf can be
 * uncached (NVIDIA: reads 30 MB/s, writes GB/s), and Surface::lock(dirty) copies all the window but the dirty rect from the previous buffer
 * on every frame (Android's mDirtyRegion never shrinks), with Skia's blending reading what it draws over: a band redraw of a 736x1310 window
 * took 100+ ms. The copy is made from the mmap once (streaming loads), locks use it, and a write unlock writes its locked rows through the mmap.
 * APKLAYER_GFX_SHADOW=0 turns it off (every lock reads through the GPU again, or the mmap). */
#define _GNU_SOURCE
#include "readback.h"

#include <drm_fourcc.h>

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#if defined(__x86_64__)
#include <immintrin.h>
#endif

#define MAX_SHADOWS 12  /* a few CPU-drawn windows of three buffers */
#define MAX_SHADOW_BYTES ((size_t)160 << 20)   /* three 4K RGBA windows and some */

struct shadow {
    dev_t dev;
    ino_t ino;
    int fd;                      /* a dup: keeps the allocation, and so its inode, alive */
    uint32_t width, height, fourcc, stride, offset;
    uint64_t modifier, used;
    uint8_t *pixels;             /* height rows at stride */
    size_t bytes;
    int users;
    bool ready;                  /* filled from the GPU */
    uint8_t *mapped;             /* a LINEAR buffer's mmap (map_len bytes; its pixels at offset): the copy is read from and written to it */
    size_t map_len;
};

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct shadow shadows[MAX_SHADOWS];
static size_t total_bytes;
static uint64_t clock_;

static bool enabled(void)
{
    static int on = -1;
    if (on < 0) { const char *e = getenv("APKLAYER_GFX_SHADOW"); on = !(e && !strcmp(e, "0")); }
    return on;
}

static void drop(struct shadow *s)  /* lock held, s unused */
{
    if (s->fd >= 0) close(s->fd);
    if (s->mapped) munmap(s->mapped, s->map_len);
    free(s->pixels);
    total_bytes -= s->bytes;
    memset(s, 0, sizeof *s);
    s->fd = -1;
}

static struct shadow *find(const struct stat *st, uint32_t width, uint32_t height, uint32_t fourcc, uint32_t stride, uint32_t offset,
                           uint64_t modifier)
{
    for (int i = 0; i < MAX_SHADOWS; i++) {
        struct shadow *s = &shadows[i];
        if (s->pixels && s->dev == st->st_dev && s->ino == st->st_ino && s->width == width && s->height == height && s->fourcc == fourcc
            && s->stride == stride && s->offset == offset && s->modifier == modifier) return s;
    }
    return NULL;
}

/* A free slot with room for bytes, evicting the least recently used idle copies; NULL when the copies in use leave none. */
static struct shadow *make_room(size_t bytes)
{
    for (;;) {
        struct shadow *empty = NULL, *victim = NULL;
        for (int i = 0; i < MAX_SHADOWS; i++) {
            struct shadow *s = &shadows[i];
            if (!s->pixels) { if (!empty) empty = s; }
            else if (!s->users && (!victim || s->used < victim->used)) victim = s;
        }
        if (empty && total_bytes + bytes <= MAX_SHADOW_BYTES) return empty;
        if (!victim) return NULL;
        drop(victim);
    }
}

/* The copy of the buffer behind fd: one made before (*fill NULL, a new use), or with create a slot reserved for it that the caller fills and
 * passes to finish (*fill set; its pixels are not yet ready); NULL when there is none or no room. */
static void *take(int fd, uint32_t width, uint32_t height, uint32_t fourcc, uint32_t stride, uint32_t offset, uint64_t modifier,
                  bool create, void **token, struct shadow **fill)
{
    struct stat st;
    *fill = NULL;
    if (!enabled() || !height || stride > SIZE_MAX / height || (size_t)stride * height > MAX_SHADOW_BYTES / 2 || fstat(fd, &st) < 0) return NULL;
    size_t bytes = (size_t)stride * height;
    pthread_mutex_lock(&lock);
    struct shadow *s = find(&st, width, height, fourcc, stride, offset, modifier);
    if (s) {
        void *p = s->ready ? s->pixels : NULL;  /* being filled by another thread: that caller's own path */
        if (p) { s->users++; s->used = ++clock_; *token = s; }
        pthread_mutex_unlock(&lock);
        return p;
    }
    if (!create || !(s = make_room(bytes))) { pthread_mutex_unlock(&lock); return NULL; }
    uint8_t *pixels = malloc(bytes);
    int dup_fd = pixels ? fcntl(fd, F_DUPFD_CLOEXEC, 3) : -1;
    if (dup_fd < 0) { free(pixels); pthread_mutex_unlock(&lock); return NULL; }
    *s = (struct shadow){ st.st_dev, st.st_ino, dup_fd, width, height, fourcc, stride, offset, modifier, ++clock_, pixels, bytes, 1, false,
                          NULL, 0 };
    total_bytes += bytes;
    pthread_mutex_unlock(&lock);
    *fill = s;
    return pixels;
}

/* The end of filling s: r 0 makes the copy ready, else it is dropped. */
static void *finish(struct shadow *s, int r, void **token)
{
    pthread_mutex_lock(&lock);
    if (r) { s->users = 0; drop(s); s = NULL; } else s->ready = true;
    pthread_mutex_unlock(&lock);
    if (!s) { errno = -r; return NULL; }
    *token = s;
    return s->pixels;
}

void *apklayer_gfx_shadow_get(struct gbm_device *gbm, int fd, uint32_t width, uint32_t height, uint32_t fourcc, uint32_t stride,
                              uint32_t offset, uint64_t modifier, bool create, void **token)
{
    struct shadow *s;
    void *p = take(fd, width, height, fourcc, stride, offset, modifier, create, token, &s);
    if (!s) return p;
    /* the one readback of this buffer (outside the lock: it takes the GL context's); readback.c keeps the import, as the copy exists */
    return finish(s, apklayer_gfx_readback(gbm, fd, width, height, fourcc, stride, offset, modifier, s->pixels, stride), token);
}

#if defined(__x86_64__)
/* n bytes (a multiple of 64) from 16-byte aligned src to dst with MOVNTDQA: from write-combining memory several times faster than memcpy */
__attribute__((target("sse4.1"))) static void copy_stream(void *dst, const void *src, size_t n)
{
    __m128i *s = (__m128i *)src, *d = dst;
    for (size_t i = 0; i < n / 16; i += 4) {
        __m128i a = _mm_stream_load_si128(s + i), b = _mm_stream_load_si128(s + i + 1);
        __m128i c = _mm_stream_load_si128(s + i + 2), e = _mm_stream_load_si128(s + i + 3);
        _mm_storeu_si128(d + i, a); _mm_storeu_si128(d + i + 1, b); _mm_storeu_si128(d + i + 2, c); _mm_storeu_si128(d + i + 3, e);
    }
}
#endif

/* memcpy from a possibly uncached mapping */
void apklayer_gfx_copy_from_mapping(uint8_t *dst, const uint8_t *src, size_t n)
{
#if defined(__x86_64__)
    if (__builtin_cpu_supports("sse4.1") && !((uintptr_t)src & 15)) {
        size_t bulk = n & ~(size_t)63;
        copy_stream(dst, src, bulk);
        dst += bulk; src += bulk; n -= bulk;
    }
#endif
    memcpy(dst, src, n);
}

void *apklayer_gfx_shadow_linear(int fd, uint32_t width, uint32_t height, uint32_t fourcc, uint32_t stride, uint32_t offset, bool create,
                                 void **token)
{
    struct shadow *s;
    void *p = take(fd, width, height, fourcc, stride, offset, DRM_FORMAT_MOD_LINEAR, create, token, &s);
    if (!s) return p;
    struct stat st;
    size_t len = (size_t)offset + s->bytes;
    int r = fstat(fd, &st) == 0 && (uint64_t)st.st_size >= len ? 0 : -EINVAL;
    void *m = r ? MAP_FAILED : mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (!r && m == MAP_FAILED) r = -errno;
    if (!r) {
        s->mapped = m;  /* dropped with the copy */
        s->map_len = len;
        if (apklayer_gfx_dmabuf_access(s->fd, false, false) < 0) r = -errno;
        else {
            apklayer_gfx_copy_from_mapping(s->pixels, s->mapped + offset, s->bytes);
            apklayer_gfx_dmabuf_access(s->fd, false, true);
        }
    }
    return finish(s, r, token);
}

int apklayer_gfx_shadow_flush(void *token, uint32_t top, uint32_t bottom)
{
    struct shadow *s = token;
    if (!s || !s->mapped) return 0;
    if (bottom <= top || bottom > s->height) { top = 0; bottom = s->height; }
    if (apklayer_gfx_dmabuf_access(s->fd, true, false) < 0) return -errno;
    size_t at = (size_t)top * s->stride;
    memcpy(s->mapped + s->offset + at, s->pixels + at, (size_t)(bottom - top) * s->stride);
    return apklayer_gfx_dmabuf_access(s->fd, true, true) < 0 ? -errno : 0;
}

void apklayer_gfx_shadow_put(void *token, bool stale)
{
    struct shadow *s = token;
    if (!s) return;
    pthread_mutex_lock(&lock);
    if (stale) s->ready = false;  /* the GPU did not take the copy's pixels: no new user takes it, the buffer is read again */
    if (--s->users == 0 && !s->ready) drop(s);
    pthread_mutex_unlock(&lock);
}

bool apklayer_gfx_shadow_owns(dev_t dev, ino_t ino)
{
    bool owns = false;
    pthread_mutex_lock(&lock);
    for (int i = 0; i < MAX_SHADOWS && !owns; i++) owns = shadows[i].pixels && shadows[i].dev == dev && shadows[i].ino == ino;
    pthread_mutex_unlock(&lock);
    return owns;
}

void apklayer_gfx_shadow_close(void)
{
    pthread_mutex_lock(&lock);
    for (int i = 0; i < MAX_SHADOWS; i++) if (shadows[i].pixels && !shadows[i].users) drop(&shadows[i]);
    pthread_mutex_unlock(&lock);
}
