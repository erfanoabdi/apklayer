/* apklayer graphics HAL, host side: persistent CPU copies of tiled buffers this process draws with the CPU.
 *
 * A software-rendered window on a GPU that samples LINEAR only as an external texture (NVIDIA) is tiled (graphics.c alloc_flags), and the
 * driver maps no tiled buffer: every lock read the whole buffer back through the GPU (a draw, glFinish, glReadPixels into a fresh malloc)
 * and every unlock wrote it in again. Only this process's CPU writes such a buffer (its producer; SurfaceFlinger only samples it), so the
 * CPU copy made at its first write lock stays right: later locks, read or write, return it without any GPU work, and an unlock only
 * uploads it (readback.c). The entry holds a dup of the dma-buf, so its inode is not reused while the copy exists, and the import cache
 * of readback.c keeps the large GL import of a buffer that has a copy. Bounded by entries and bytes; copies in use are never evicted.
 * APKLAYER_GFX_SHADOW=0 turns it off (every lock reads through the GPU again). */
#define _GNU_SOURCE
#include "readback.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define MAX_SHADOWS 6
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

void *apklayer_gfx_shadow_get(struct gbm_device *gbm, int fd, uint32_t width, uint32_t height, uint32_t fourcc, uint32_t stride,
                              uint32_t offset, uint64_t modifier, bool create, void **token)
{
    struct stat st;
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
    *s = (struct shadow){ st.st_dev, st.st_ino, dup_fd, width, height, fourcc, stride, offset, modifier, ++clock_, pixels, bytes, 1, false };
    total_bytes += bytes;
    pthread_mutex_unlock(&lock);
    /* the one readback of this buffer (outside the lock: it takes the GL context's); readback.c keeps the import, as the copy exists */
    int r = apklayer_gfx_readback(gbm, fd, width, height, fourcc, stride, offset, modifier, pixels, stride);
    pthread_mutex_lock(&lock);
    if (r) { s->users = 0; drop(s); s = NULL; } else s->ready = true;
    pthread_mutex_unlock(&lock);
    if (!s) { errno = -r; return NULL; }
    *token = s;
    return pixels;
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
