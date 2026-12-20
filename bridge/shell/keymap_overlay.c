/* The key mapping editor's overlay (keymap.c, docs/KEYMAP.md): a subsurface over a window's content that takes no input (empty input region), its
 * pixels drawn by the caller with cairo. One at a time: the window being edited. */
#define _GNU_SOURCE
#include "shell.h"
#include <cairo.h>
#include <sys/mman.h>

static struct wl_surface *surf;
static struct wl_subsurface *sub;
static struct wp_viewport *vp;
static struct wl_buffer *buf;
static struct window *owner;
static const char *png;  /* tests: also write the pixels to this file */

void keymap_overlay_hide(void)
{
    if (buf) wl_buffer_destroy(buf);
    if (vp) wp_viewport_destroy(vp);
    if (sub) wl_subsurface_destroy(sub);
    if (surf) wl_surface_destroy(surf);
    buf = NULL; vp = NULL; sub = NULL; surf = NULL; owner = NULL;
}

void keymap_overlay_draw(struct window *w, void (*draw)(cairo_t *, int, int, void *), void *ctx)
{
    if (!viewporter || !subcompositor || !compositor || !shm || !w->surface || w->cfg_w <= 0 || w->cfg_h <= 0) return;
    if (owner != w) {
        keymap_overlay_hide();
        surf = wl_compositor_create_surface(compositor);
        struct wl_region *none = wl_compositor_create_region(compositor);  /* empty: the pointer and touches reach the window below */
        wl_surface_set_input_region(surf, none);
        wl_region_destroy(none);
        sub = wl_subcompositor_get_subsurface(subcompositor, surf, w->surface);
        wl_subsurface_set_desync(sub);
        vp = wp_viewporter_get_viewport(viewporter, surf);
        owner = w;
    }
    int lw = w->cfg_w, lh = w->cfg_h, s = w->scale > 0 ? w->scale : 100;
    int pw = (lw * s + 99) / 100, ph = (lh * s + 99) / 100;
    size_t len = (size_t)pw * ph * 4;
    int fd = memfd_create("apklayer-keymap", MFD_CLOEXEC);
    if (fd < 0 || ftruncate(fd, (off_t)len) < 0) { if (fd >= 0) close(fd); return; }
    void *map = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (map == MAP_FAILED) { close(fd); return; }
    cairo_surface_t *sf = cairo_image_surface_create_for_data(map, CAIRO_FORMAT_ARGB32, pw, ph, pw * 4);
    cairo_t *cr = cairo_create(sf);
    cairo_scale(cr, (double)pw / lw, (double)ph / lh);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0, 0, 0, 0);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    draw(cr, lw, lh, ctx);
    cairo_destroy(cr);
    if (png) cairo_surface_write_to_png(sf, png);
    cairo_surface_destroy(sf);
    struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, (int32_t)len);
    struct wl_buffer *nb = wl_shm_pool_create_buffer(pool, 0, pw, ph, pw * 4, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);
    munmap(map, len);
    wp_viewport_set_destination(vp, lw, lh);
    wl_surface_attach(surf, nb, 0, 0);
    wl_surface_damage_buffer(surf, 0, 0, pw, ph);
    wl_surface_commit(surf);
    if (buf) wl_buffer_destroy(buf);
    buf = nb;
}

void keymap_overlay_forget(struct window *w) { if (owner == w) keymap_overlay_hide(); }

void keymap_overlay_png(struct window *w, void (*draw)(cairo_t *, int, int, void *), void *ctx, const char *path)
{
    png = path;
    keymap_overlay_draw(w, draw, ctx);
    png = NULL;
}
