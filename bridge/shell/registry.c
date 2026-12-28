/* Wayland globals: seat, output (HiDPI scale), registry binding. */
#include "shell.h"
#include "primary-selection-unstable-v1-client-protocol.h"
#include "text-input-v3-client-protocol.h"
#include "xdg-activation-v1-client-protocol.h"
#include "surface-extension-client-protocol.h"
#include "xdg-decoration-unstable-v1-client-protocol.h"

int seat_touch;
static void seat_caps(void *d, struct wl_seat *st, uint32_t caps)
{
    (void)d;
    static int have_ptr, have_kb;
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !have_ptr) {
        have_ptr = 1;
        struct wl_pointer *pointer = wl_seat_get_pointer(st);
        wl_pointer_add_listener(pointer, &ptr_listener, NULL);
        pointer_set_object(pointer);
    }
    if ((caps & WL_SEAT_CAPABILITY_TOUCH) && !seat_touch) {
        seat_touch = 1;
        wl_touch_add_listener(wl_seat_get_touch(st), &touch_listener, NULL);
    }
    if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !have_kb) {
        have_kb = 1;
        wl_keyboard_add_listener(wl_seat_get_keyboard(st), &kb_listener, NULL);
    }
}
static void seat_name(void *d, struct wl_seat *st, const char *n)
{ (void)d; (void)st; (void)n; }
static const struct wl_seat_listener seat_listener = { .capabilities = seat_caps, .name = seat_name };

/* ---- outputs: every wl_output is tracked (a VM's display change replaces its output); the largest scale and size are the fallback
 * for compositors without wp_fractional_scale_v1 and configure_bounds ---- */

struct wp_viewporter *viewporter;
struct wp_fractional_scale_manager_v1 *fscale_mgr;
#define MAX_OUTPUTS 8
static struct out { struct wl_output *o; uint32_t name; int w, h, scale, mm_w, mm_h, tf, refresh_mhz; } outs[MAX_OUTPUTS];
int output_tf;
int output_px_w, output_px_h, output_mm_w, output_mm_h;

static void outputs_changed(void)
{
    int scale = 0, mw = 0, mh = 0;
    output_refresh_mhz = 60000;
    output_px_w = output_px_h = output_mm_w = output_mm_h = 0;
    for (int i = 0; i < MAX_OUTPUTS; i++) {
        if (!outs[i].o) continue;
        int s = outs[i].scale > 0 ? outs[i].scale : 1;
        if (s * 100 > scale) scale = s * 100;
        if (outs[i].w / s * (outs[i].h / s) > mw * mh) {
            mw = outs[i].w / s; mh = outs[i].h / s;
            output_tf = outs[i].tf;
            if (outs[i].refresh_mhz > 0) output_refresh_mhz = outs[i].refresh_mhz;
            else output_refresh_mhz = 60000;
            output_px_w = outs[i].w; output_px_h = outs[i].h; output_mm_w = outs[i].mm_w; output_mm_h = outs[i].mm_h;
        }
    }
    output_scale = scale ? scale : 100;
    output_mode_w = mw;
    output_mode_h = mh;
    for (int i = 0; i < MAX_WINDOWS; i++)
        if (windows[i].client && windows[i].shell_surface) wlshell_orient(&windows[i]);
    for (int i = 0; i < MAX_WINDOWS; i++)   /* style (auto), density, scale (without a per-surface preferred one) follow the outputs */
        if (windows[i].client && !windows[i].parked) window_display_changed(&windows[i]);
    display_refresh_changed();
}

static int mode_refresh_mhz(const struct window *w)
{
    if (w && w->out) for (int i = 0; i < MAX_OUTPUTS; i++)
        if (outs[i].o == w->out && outs[i].refresh_mhz > 0) return outs[i].refresh_mhz;
    return output_refresh_mhz;
}

int window_refresh_mhz(const struct window *w)
{
    int mhz = mode_refresh_mhz(w), cap = refresh_cap_mhz();
    return cap && mhz > cap ? cap : mhz;
}

/* The output w is on (its pixels and integer scale in percent), else the largest. */
void window_output(const struct window *w, int *px_w, int *px_h, int *scale)
{
    *px_w = output_px_w; *px_h = output_px_h; *scale = output_scale;
    for (int i = 0; i < MAX_OUTPUTS && w->out; i++)
        if (outs[i].o == w->out && outs[i].w > 0) { *px_w = outs[i].w; *px_h = outs[i].h; *scale = (outs[i].scale > 0 ? outs[i].scale : 1) * 100; }
}

/* wl_surface.enter and leave. A window across two monitors is on both: leaving the one it entered last (dragged back before it left the other)
 * leaves it on the other, not on none, which fell back to the largest monitor's size, scale and refresh rate. */
void window_output_changed(struct window *w, struct wl_output *o, int entered)
{
    for (int i = 0; i < MAX_OUTPUTS; i++)
        if (outs[i].o == o) w->outputs = entered ? w->outputs | 1u << i : w->outputs & ~(1u << i);
    if (entered) w->out = o;
    else if (w->out != o) return;
    else {
        w->out = NULL;
        for (int i = 0; i < MAX_OUTPUTS && !w->out; i++)
            if (w->outputs & 1u << i) w->out = outs[i].o;
    }
    if (w->out) window_display_changed(w);  /* on none (minimized): the app keeps its screen until the window is shown again */
    display_refresh_changed();
}

/* Test input: the compositor says w entered the index-th live output (wl_surface.enter), -1 it left them all. 0 done, -2 no such output. */
int window_output_inject(struct window *w, int index)
{
    struct wl_output *o = NULL;
    for (int i = 0, n = 0; i < MAX_OUTPUTS && index >= 0; i++)
        if (outs[i].o && n++ == index) o = outs[i].o;
    if (index >= 0 && !o) return -2;
    w->out = o;
    w->outputs = 0;
    for (int i = 0; i < MAX_OUTPUTS && o; i++) if (outs[i].o == o) w->outputs = 1u << i;
    window_display_changed(w);
    display_refresh_changed();
    return 0;
}

static void out_geometry(void *d, struct wl_output *o, int32_t x, int32_t y, int32_t pw,
                         int32_t ph, int32_t sub, const char *make, const char *model,
                         int32_t tf)
{ (void)o; (void)x; (void)y; (void)sub; (void)make; (void)model; ((struct out *)d)->tf = tf; ((struct out *)d)->mm_w = pw; ((struct out *)d)->mm_h = ph; }  /* mobile.c: density */
static void out_mode(void *d, struct wl_output *o, uint32_t f, int32_t w, int32_t h,
                     int32_t refresh)
{
    if (!(f & WL_OUTPUT_MODE_CURRENT)) return;
    struct out *out = d;
    out->w = w;
    out->h = h;
    out->refresh_mhz = refresh;
    if (wl_output_get_version(o) < WL_OUTPUT_DONE_SINCE_VERSION) outputs_changed();
}
static void out_scale(void *d, struct wl_output *o, int32_t s)
{ (void)o; ((struct out *)d)->scale = s; }
static void out_done(void *d, struct wl_output *o)
{
    (void)d; (void)o;
    outputs_changed();
}
static const struct wl_output_listener out_listener = {
    .geometry = out_geometry, .mode = out_mode, .done = out_done, .scale = out_scale };

/* ---- globals ---- */

static void wm_ping(void *d, struct xdg_wm_base *wm, uint32_t s)
{ (void)d; xdg_wm_base_pong(wm, s); }
static const struct xdg_wm_base_listener wm_listener = { wm_ping };

static void registry(void *d, struct wl_registry *r, uint32_t name, const char *iface, uint32_t ver)
{
    (void)d;
    if (debug_input) fprintf(stderr, "[shell] global %s v%u\n", iface, ver);
    if (!strcmp(iface, wl_compositor_interface.name))
        compositor = wl_registry_bind(r, name, &wl_compositor_interface, ver < 4 ? ver : 4);  /* Lipstick: 3 */
    /* APKLAYER_SUBSURFACES=0: a compositor without subsurfaces (Lipstick) simulated (tests/vm/mobile.py --no-subsurfaces) */
    else if (!strcmp(iface, wl_subcompositor_interface.name) && !(getenv("APKLAYER_SUBSURFACES") && !strcmp(getenv("APKLAYER_SUBSURFACES"), "0")))
        subcompositor = wl_registry_bind(r, name, &wl_subcompositor_interface, 1);
    else if (!strcmp(iface, wp_cursor_shape_manager_v1_interface.name))
        cursor_mgr = wl_registry_bind(r, name, &wp_cursor_shape_manager_v1_interface, 1);
    else if (!strcmp(iface, wl_data_device_manager_interface.name))
        data_mgr = wl_registry_bind(r, name, &wl_data_device_manager_interface, ver < 3 ? ver : 3);
    else if (!strcmp(iface, zwp_primary_selection_device_manager_v1_interface.name))
        primary_mgr = wl_registry_bind(r, name, &zwp_primary_selection_device_manager_v1_interface, 1);
    else if (!strcmp(iface, zwp_text_input_manager_v3_interface.name))
        text_mgr = wl_registry_bind(r, name, &zwp_text_input_manager_v3_interface, 1);
    else if (!strcmp(iface, zwp_linux_dmabuf_v1_interface.name))
        dmabuf_bind(r, name, ver);
    else if (!strcmp(iface, qt_surface_extension_interface.name))
        qt_surface_ext = wl_registry_bind(r, name, &qt_surface_extension_interface, 1);
    else if (!strcmp(iface, "android_wlegl"))
        wlegl_bind(r, name, ver);
    else if (!strcmp(iface, wl_shm_interface.name))
        shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
    else if (!strcmp(iface, xdg_wm_base_interface.name)) {
        /* v4: configure_bounds; v5: wm_capabilities; v6: the suspended state (a hidden window's app is stopped, geometry.c). The listeners fill every slot. */
        uint32_t known = xdg_wm_base_interface.version < 6 ? (uint32_t)xdg_wm_base_interface.version : 6;
        wm_base = wl_registry_bind(r, name, &xdg_wm_base_interface, ver < known ? ver : known);
        xdg_wm_base_add_listener(wm_base, &wm_listener, NULL);
    } else if (!strcmp(iface, wl_shell_interface.name))
        wl_shell_global = wl_registry_bind(r, name, &wl_shell_interface, 1);
    else if (!strcmp(iface, wl_seat_interface.name) && !seat) {
        /* v5: pointer frame/axis events; v8 (libwayland 1.21): axis_value120 of hi-res wheels; every listener slot is filled. */
        uint32_t known = wl_seat_interface.version < 8 ? wl_seat_interface.version : 8;
        seat = wl_registry_bind(r, name, &wl_seat_interface, ver < known ? ver : known);
        wl_seat_add_listener(seat, &seat_listener, NULL);
        tablet_seat_try();
    } else if (!strcmp(iface, wl_output_interface.name)) {
        for (int i = 0; i < MAX_OUTPUTS; i++)
            if (!outs[i].o) {
                outs[i] = (struct out){ .o = wl_registry_bind(r, name, &wl_output_interface, ver < 2 ? ver : 2), .name = name, .scale = 1 };
                wl_output_add_listener(outs[i].o, &out_listener, &outs[i]);
                break;
            }
    } else if (!strcmp(iface, wp_viewporter_interface.name))
        viewporter = wl_registry_bind(r, name, &wp_viewporter_interface, 1);
    else if (!strcmp(iface, wp_fractional_scale_manager_v1_interface.name))
        fscale_mgr = wl_registry_bind(r, name, &wp_fractional_scale_manager_v1_interface, 1);
    else if (!strcmp(iface, xdg_activation_v1_interface.name))
        activation = wl_registry_bind(r, name, &xdg_activation_v1_interface, 1);
    else if (!strcmp(iface, zxdg_decoration_manager_v1_interface.name))
        deco_mgr = wl_registry_bind(r, name, &zxdg_decoration_manager_v1_interface, 1);
    else { tablet_bind(r, name, iface, ver); pointerlock_bind(r, name, iface); }
}
static void registry_rm(void *d, struct wl_registry *r, uint32_t n)
{
    (void)d; (void)r;
    for (int i = 0; i < MAX_OUTPUTS; i++)
        if (outs[i].o && outs[i].name == n) {
            for (int k = 0; k < MAX_WINDOWS; k++) {
                windows[k].outputs &= ~(1u << i);
                if (windows[k].out == outs[i].o) windows[k].out = NULL;  /* no dangling proxy (its address may be reused) */
            }
            wl_output_destroy(outs[i].o);
            outs[i] = (struct out){ 0 };
            outputs_changed();
        }
}
const struct wl_registry_listener registry_listener = { registry, registry_rm };

