/* The picture under the pointer while an app's drag is on the desktop: the app's drag shadow (MSG_DRAG_ICON, before its MSG_DRAG_OUT) as the drag's
 * icon surface. One drag at a time: the pixels wait here for start_drag, the surface lives until the next one or the drag's end. */
#include "shell.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define ICON_MAX 1024  /* pixels per side */

static struct { int32_t w, h, x, y; char *pixels; } pending;  /* x, y: where the pointer holds it */
static struct wl_surface *icon;
static struct wl_buffer *buffer;
static struct wp_viewport *view;

/* {i32 w, i32 h, i32 hot x, i32 hot y} + the path of w * h premultiplied RGBA pixels in the clip directory */
void dragicon_set(const uint8_t *p, size_t len)
{
    int32_t v[4];
    free(pending.pixels);
    pending.pixels = NULL;
    if (len <= sizeof v || p[len - 1]) return;
    memcpy(v, p, sizeof v);
    size_t got = 0;
    char *pixels = clip_take_file((const char *)p + sizeof v, (size_t)ICON_MAX * ICON_MAX * 4, &got);
    if (!pixels || v[0] <= 0 || v[1] <= 0 || v[0] > ICON_MAX || v[1] > ICON_MAX || got != (size_t)v[0] * (size_t)v[1] * 4) { free(pixels); return; }
    for (size_t i = 0; i < got; i += 4) { char r = pixels[i]; pixels[i] = pixels[i + 2]; pixels[i + 2] = r; }  /* wl_shm ARGB8888 is BGRA in memory */
    pending.w = v[0]; pending.h = v[1]; pending.x = v[2]; pending.y = v[3]; pending.pixels = pixels;
}

void dragicon_done(void)
{
    if (view) wp_viewport_destroy(view);
    if (icon) wl_surface_destroy(icon);
    if (buffer) wl_buffer_destroy(buffer);
    view = NULL; icon = NULL; buffer = NULL;
}

/* The surface to start the drag with (NULL: no picture). */
struct wl_surface *dragicon_surface(void)
{
    dragicon_done();
    return pending.pixels ? (icon = wl_compositor_create_surface(compositor)) : NULL;
}

/* After start_drag, which gives the surface its role. scale: the source window's buffer pixels per 100 logical ones. */
void dragicon_show(int scale)
{
    if (!icon || !pending.pixels) return;
    size_t len = (size_t)pending.w * (size_t)pending.h * 4;
    int fd = memfd_create("apklayer-dragicon", MFD_CLOEXEC);
    if (fd >= 0 && write(fd, pending.pixels, len) == (ssize_t)len) {
        struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, (int32_t)len);
        buffer = wl_shm_pool_create_buffer(pool, 0, pending.w, pending.h, pending.w * 4, WL_SHM_FORMAT_ARGB8888);
        wl_shm_pool_destroy(pool);
        if (scale <= 0) scale = 100;
        if (viewporter) {
            view = wp_viewporter_get_viewport(viewporter, icon);
            wp_viewport_set_destination(view, (pending.w * 100 + scale - 1) / scale, (pending.h * 100 + scale - 1) / scale);
        }
        int x = -pending.x * 100 / scale, y = -pending.y * 100 / scale;
        if (wl_surface_get_version(icon) >= 5) { wl_surface_attach(icon, buffer, 0, 0); wl_surface_offset(icon, x, y); }
        else wl_surface_attach(icon, buffer, x, y);
        wl_surface_damage(icon, 0, 0, INT32_MAX, INT32_MAX);
        wl_surface_commit(icon);
        if (debug_input) fprintf(stderr, "[shell] drag icon %dx%d\n", pending.w, pending.h);
    }
    if (fd >= 0) close(fd);
    free(pending.pixels);
    pending.pixels = NULL;
}
