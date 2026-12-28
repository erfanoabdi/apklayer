/* Pointer input: title bar clicks, edge resize, wheel, cursors. */
#include <math.h>
#include <time.h>
#include "shell.h"

static void update_cursor(void);

static struct wp_cursor_shape_device_v1 *cursor_dev; /* shape of the pointer, set per region */
static uint32_t ptr_enter_serial;
static struct wl_cursor_theme *cursor_theme;  /* fallback when the compositor has no cursor-shape */
static struct wl_surface *cursor_surface;
static struct wl_pointer *the_pointer;
static const char *cursor_name_cur;
static int ptr_x, ptr_y, ptr_down;   /* surface-local logical coordinates */

/* ---- input ---- */

static struct window *pointer_decor_win; /* window whose title bar the pointer is over, if any */
static struct window *pointer_nav_win;   /* window whose navigation bar the pointer is over, if any */

/* Pointer motion to the app, coalesced (apklayer patch): a 1000 Hz mouse sent 1000 hover/move events a second, each a message, a wakeup and a
 * MotionEvent for the app that draws at the display's rate. The first motion after a pause goes at once; the ones within the next display frame
 * wait and only the newest goes, at the frame's end (main loop: pointer_motion_timeout / pointer_motion_due) or before any other event of the
 * pointer or the keyboard (buttons, wheel, leave, keys keep their order after the motion). APKLAYER_POINTER_COALESCE=0: every motion as before. */
static struct { struct window *w; int32_t type; int x, y, pending; long long last_us; } mot;

static long long mono_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

static long long motion_interval_us(void)
{
    int mhz = output_refresh_mhz > 0 ? output_refresh_mhz : 60000;
    long long us = 1000000000LL / mhz;
    return us < 4000 ? 4000 : us;  /* at most 250 a second on a fast display */
}

void pointer_motion_flush(void)
{
    if (!mot.pending) return;
    mot.pending = 0;
    mot.last_us = mono_us();
    perf_motion(1);
    send_input(mot.w, mot.type, mot.x, mot.y);
}

static void motion_queue(struct window *w, int32_t type, int x, int y)
{
    static int on = -1;
    if (on < 0) { const char *e = getenv("APKLAYER_POINTER_COALESCE"); on = !(e && !strcmp(e, "0")); }
    if (mot.pending && (mot.w != w || mot.type != type)) pointer_motion_flush();  /* another window, or hover becomes a drag: both go */
    mot.w = w; mot.type = type; mot.x = x; mot.y = y; mot.pending = 1;
    if (!on || mono_us() - mot.last_us >= motion_interval_us()) pointer_motion_flush();
}

/* the main loop's poll timeout for a waiting motion (ms, -1: none), and its send when due */
int pointer_motion_timeout(void)
{
    if (!mot.pending) return -1;
    long long left = mot.last_us + motion_interval_us() - mono_us();
    return left <= 0 ? 0 : (int)((left + 999) / 1000);
}

void pointer_motion_due(void)
{
    if (mot.pending && mono_us() - mot.last_us >= motion_interval_us()) pointer_motion_flush();
}

void pointer_forget_window(struct window *w)
{
    tablet_forget_window(w);
    pointerlock_forget_window(w);
    if (mot.w == w) mot.pending = 0, mot.w = NULL;
    if (pointer_focus != w && pointer_decor_win != w && pointer_nav_win != w) return;
    pointer_focus = pointer_decor_win = pointer_nav_win = NULL;
    ptr_down = 0;
    cursor_name_cur = NULL;
}

static void bar_set_hover(struct window *w, int hover)
{
    if (!w || w->bar_hover == hover) return;
    w->bar_hover = hover;
    window_layout(w);
    wl_surface_commit(w->surface); /* geometry/position apply with the parent commit */
}


static void ptr_enter(void *d, struct wl_pointer *p, uint32_t s, struct wl_surface *sf,
                      wl_fixed_t x, wl_fixed_t y)
{
    (void)d;
    pointer_motion_flush();
    ptr_enter_serial = s;
    cursor_name_cur = NULL; /* every enter needs the cursor set again */
    the_pointer = p;
    if (!cursor_dev && cursor_mgr && p) cursor_dev = wp_cursor_shape_manager_v1_get_pointer(cursor_mgr, p);
    struct window *w = window_for_surface(sf);
    ptr_x = wl_fixed_to_int(x); ptr_y = wl_fixed_to_int(y);
    pointer_decor_win = pointer_nav_win = pointer_focus = NULL;
    if (w && sf == w->decor.surface) pointer_decor_win = w;
    else if (w && sf == w->nav.surface) pointer_nav_win = w;
    else pointer_focus = w;
    if (debug_input) fprintf(stderr, "[shell] pointer enter %s at %d,%d\n",
                             pointer_decor_win ? "title bar" : pointer_nav_win ? "navigation bar" : w ? "content" : "?", ptr_x, ptr_y);
    update_cursor();
}
/* A navigation bar button held (NAV_*) or let go (NAV_NONE): its ripple. */
static void nav_press(struct window *w, int button)
{
    if (w->nav.pressed == button) return;
    w->nav.pressed = button;
    window_layout(w);
    wl_surface_commit(w->surface);
}

/* The strip where the display composes the navigation bar itself (Lipstick, nav.remote) is on the window's own surface: the pointer over it is the bar's, not the app's. */
static int in_remote_strip(const struct window *w)
{
    return w && W_NAVBAR(w) && w->nav.remote && w->nav.shown && ptr_y >= w->cfg_h - w->nav_h;
}

static void ptr_leave(void *d, struct wl_pointer *p, uint32_t s, struct wl_surface *sf)
{
    (void)d; (void)p; (void)s; (void)sf;
    pointer_motion_flush();
    if (ptr_down) { ptr_down = 0; send_input(pointer_focus, EV_UP, ptr_x, ptr_y); }
    if (pointer_decor_win) bar_set_hover(pointer_decor_win, DECOR_NONE);
    if (pointer_nav_win) nav_press(pointer_nav_win, NAV_NONE);
    pointer_focus = NULL;
    pointer_decor_win = pointer_nav_win = NULL;
}
struct wl_surface *pointer_drag_origin(struct client *c)
{
    return ptr_down && pointer_focus && W_TARGET(pointer_focus) == c ? pointer_focus->surface : NULL;
}
int pointer_drag_scale(void) { return pointer_focus ? pointer_focus->scale : 100; }
void pointer_drag_taken(void) { ptr_down = 0; }  /* no release will come, and the leave must not send the app one */
static void ptr_motion(void *d, struct wl_pointer *p, uint32_t t, wl_fixed_t x, wl_fixed_t y)
{
    (void)d; (void)p; (void)t;
    ptr_x = wl_fixed_to_int(x); ptr_y = wl_fixed_to_int(y);
    if (keymap_pointer(pointer_focus, ptr_x, ptr_y)) return;  /* an editor drag of a mark (keymap.c) */
    update_cursor();
    if (pointer_decor_win) {
        bar_set_hover(pointer_decor_win, decor_hit(&pointer_decor_win->decor, ptr_x, ptr_y));
        return;
    }
    if (pointer_nav_win || (!ptr_down && in_remote_strip(pointer_focus))) return;
    perf_motion(0);
    if (ptr_down) motion_queue(pointer_focus, EV_MOVE, ptr_x, ptr_y);
    else if (pointer_focus) motion_queue(pointer_focus, EV_HOVER, ptr_x, ptr_y);
}


/* xdg_toplevel resize edge under (x, y) given in window geometry coordinates (bar included). */
static uint32_t resize_edge(const struct window *w, int x, int y)
{
    const int E = 8;
    int lw = w->cfg_w, lh = w->cfg_h + W_BAR(w);
    uint32_t e = 0;
    if (x < E) e |= XDG_TOPLEVEL_RESIZE_EDGE_LEFT;
    if (x >= lw - E) e |= XDG_TOPLEVEL_RESIZE_EDGE_RIGHT;
    if (y < E) e |= XDG_TOPLEVEL_RESIZE_EDGE_TOP;
    if (y >= lh - E) e |= XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM;
    return w->maximized || w->mobile || w->ssd ? 0 : e;  /* server-side: the compositor's frame resizes */
}

/* Cursor names (xcursor) for a resize edge; NULL = the default arrow. */
static const char *edge_cursor_name(uint32_t edge)
{
    switch (edge) {
    case XDG_TOPLEVEL_RESIZE_EDGE_TOP: return "top_side";
    case XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM: return "bottom_side";
    case XDG_TOPLEVEL_RESIZE_EDGE_LEFT: return "left_side";
    case XDG_TOPLEVEL_RESIZE_EDGE_RIGHT: return "right_side";
    case XDG_TOPLEVEL_RESIZE_EDGE_TOP_LEFT: return "top_left_corner";
    case XDG_TOPLEVEL_RESIZE_EDGE_TOP_RIGHT: return "top_right_corner";
    case XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM_LEFT: return "bottom_left_corner";
    case XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM_RIGHT: return "bottom_right_corner";
    default: return "left_ptr";
    }
}

/* Themed cursor through wl_pointer.set_cursor (no cursor-shape protocol on this compositor). */
static void set_themed_cursor(const char *name)
{
    if (!the_pointer) return;
    if (!cursor_theme) {
        int size = 24 * ((output_scale + 50) / 100);
        cursor_theme = wl_cursor_theme_load(NULL, size, shm);
        cursor_surface = wl_compositor_create_surface(compositor);
        if (!cursor_theme) { fprintf(stderr, "[shell] no cursor theme\n"); return; }
    }
    struct wl_cursor *c = wl_cursor_theme_get_cursor(cursor_theme, name);
    if (!c && !strcmp(name, "left_ptr")) c = wl_cursor_theme_get_cursor(cursor_theme, "default");
    if (!c) return;
    struct wl_cursor_image *img = c->images[0];
    int scale = (output_scale + 50) / 100;
    wl_surface_set_buffer_scale(cursor_surface, scale);
    wl_surface_attach(cursor_surface, wl_cursor_image_get_buffer(img), 0, 0);
    surface_damage(cursor_surface, 0, 0, (int)img->width, (int)img->height);
    wl_surface_commit(cursor_surface);
    wl_pointer_set_cursor(the_pointer, ptr_enter_serial, cursor_surface,
                          (int32_t)img->hotspot_x / scale, (int32_t)img->hotspot_y / scale);
}

/* Resize cursor over the window edges and corners, the default arrow elsewhere. */
static void update_cursor(void)
{
    struct window *w = pointer_decor_win ? pointer_decor_win : pointer_focus;
    if (pointerlock_active(pointer_focus)) {  /* captured: no cursor */
        cursor_name_cur = NULL;
        if (the_pointer) wl_pointer_set_cursor(the_pointer, ptr_enter_serial, NULL, 0, 0);
        return;
    }
    uint32_t edge = 0;
    if (w) edge = resize_edge(w, ptr_x, ptr_y + (pointer_decor_win ? 0 : W_BAR(w)));
    const char *name = edge_cursor_name(edge);
    if (name == cursor_name_cur) return; /* string literals: identity compare is enough */
    cursor_name_cur = name;
    if (debug_input) fprintf(stderr, "[shell] cursor %s\n", name);
    if (cursor_dev) {
        int shape;
        switch (edge) {
        case XDG_TOPLEVEL_RESIZE_EDGE_TOP: shape = WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_N_RESIZE; break;
        case XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM: shape = WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_S_RESIZE; break;
        case XDG_TOPLEVEL_RESIZE_EDGE_LEFT: shape = WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_W_RESIZE; break;
        case XDG_TOPLEVEL_RESIZE_EDGE_RIGHT: shape = WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_E_RESIZE; break;
        case XDG_TOPLEVEL_RESIZE_EDGE_TOP_LEFT: shape = WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_NW_RESIZE; break;
        case XDG_TOPLEVEL_RESIZE_EDGE_TOP_RIGHT: shape = WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_NE_RESIZE; break;
        case XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM_LEFT: shape = WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_SW_RESIZE; break;
        case XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM_RIGHT: shape = WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_SE_RESIZE; break;
        default: shape = WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT; break;
        }
        wp_cursor_shape_device_v1_set_shape(cursor_dev, ptr_enter_serial, (uint32_t)shape);
    } else {
        set_themed_cursor(name);
    }
}

struct wl_pointer *pointer_object(void) { return the_pointer; }
void pointer_set_object(struct wl_pointer *p) { the_pointer = p; }
void pointer_cursor_changed(void) { cursor_name_cur = NULL; update_cursor(); }

static void toggle_maximize(struct window *w)
{
    if (w->maximized) xdg_toplevel_unset_maximized(w->toplevel);
    else xdg_toplevel_set_maximized(w->toplevel);
}

static void bar_button(struct window *w, uint32_t serial, uint32_t time)
{
    int hit = decor_hit(&w->decor, ptr_x, ptr_y);
    uint32_t edge = resize_edge(w, ptr_x, ptr_y);
    if (edge) { xdg_toplevel_resize(w->toplevel, seat, serial, edge); return; }
    switch (hit) {
    case DECOR_BACK: window_send_back(w, 0); break;
    case DECOR_MIN: window_minimize(w); break;
    case DECOR_MAX: toggle_maximize(w); break;
    case DECOR_CLOSE: {
        int32_t v[1] = { W_ID(w) };
        send_msg(W_TARGET(w), MSG_CLOSE, v, 1);
        break;
    }
    case DECOR_BAR:
        if ((int)time - w->last_click_ms < 400) { toggle_maximize(w); w->last_click_ms = 0; }
        else { w->last_click_ms = (int)time; xdg_toplevel_move(w->toplevel, seat, serial); }
        break;
    default: break;
    }
}

static void ptr_button(void *d, struct wl_pointer *p, uint32_t s, uint32_t t, uint32_t b, uint32_t st)
{
    (void)d; (void)p;
    pointer_motion_flush();
    last_input_serial = s;
    int pressed = st == WL_POINTER_BUTTON_STATE_PRESSED;
    if (keymap_button(pointer_focus, b, pressed, ptr_x, ptr_y)) return;  /* a mapped button is a finger (keymap.c) */
    if (pointerlock_active(pointer_focus)) {  /* captured: every button is the app's, as a mouse's */
        pointer_send_button(pointer_focus, b, pressed, ptr_x, ptr_y);
        return;
    }
    if (b == 0x113 || b == 0x116) {  /* BTN_SIDE / BTN_BACK: the mouse's back button is Android's Back (the title bar has none under server-side decorations) */
        if (pressed && pointer_focus) window_send_back(pointer_focus, 0);
        return;
    }
    if (pressed && pointer_decor_win && b == 0x110) { bar_button(pointer_decor_win, s, t); return; }
    if (pressed && b == 0x110 && !ptr_down && in_remote_strip(pointer_focus)) pointer_nav_win = pointer_focus;
    if (pointer_nav_win) {  /* a navigation bar button acts when let go over it, as Android's */
        struct window *w = pointer_nav_win;
        int hit = navbar_hit(&w->nav, ptr_x);
        if (b != 0x110) return;
        if (pressed) { nav_press(w, hit == NAV_BAR ? NAV_NONE : hit); return; }
        int held = w->nav.pressed;
        nav_press(w, NAV_NONE);
        if (w->nav.remote) pointer_nav_win = NULL;  /* the strip is part of the window's surface: no leave comes */
        if (held != NAV_NONE && held == hit) window_nav_action(w, held);
        return;
    }
    if (pressed && pointer_focus && pointer_focus->toplevel && (b == 0x110 || b == 0x111)) {
        if (kb_android_meta() & 0x02) {
            /* Alt+left-drag moves, Alt+right-drag resizes (also without the title bar). */
            if (b == 0x110) xdg_toplevel_move(pointer_focus->toplevel, seat, s);
            else xdg_toplevel_resize(pointer_focus->toplevel, seat, s,
                                     XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM_RIGHT);
            return;
        }
        /* Content edges resize the window instead of reaching the app. */
        uint32_t edge = b == 0x110 ? resize_edge(pointer_focus, ptr_x, ptr_y + W_BAR(pointer_focus)) : 0;
        if (edge) { xdg_toplevel_resize(pointer_focus->toplevel, seat, s, edge); return; }
    }
    if (pressed && b == 0x112 && pointer_focus) primary_paste(pointer_focus, ptr_x, ptr_y);  /* BTN_MIDDLE: the app gets the button too */
    if (b >= 0x111 && b <= 0x115) { /* right, middle, extra, forward: mouse buttons (an unhandled right click is a long press) */
        if (pointer_focus) pointer_send_button(pointer_focus, b, pressed, ptr_x, ptr_y);
        return;
    }
    if (b != 0x110 /* BTN_LEFT */ || pointer_decor_win) return;
    if (!pressed && !ptr_down) return; /* release of a press the shell consumed (resize edge) */
    ptr_down = pressed;
    send_input(pointer_focus, ptr_down ? EV_DOWN : EV_UP, ptr_x, ptr_y);
}
/* Wheel and touchpad scrolling, flushed on the pointer frame. 1.0 = one wheel notch of Android's AXIS_VSCROLL/AXIS_HSCROLL (the view applies its
 * scroll factor); wl_pointer v8's axis_value120 (hi-res wheels, 120 per notch) and a finger's continuous axis are fractions of it. */
static double axis_v, axis_h;              /* wl_pointer.axis: ~10 per wheel notch, ~15 per notch-equivalent for a finger; + = down/right */
static int v120_v, v120_h, disc_v, disc_h; /* axis_value120 / axis_discrete since the last frame */
static uint32_t axis_src = WL_POINTER_AXIS_SOURCE_WHEEL;
static int scroll_meta = -1;               /* test input: the Android meta state the scroll carries (-1: the keyboard's) */
static void ptr_axis(void *d, struct wl_pointer *p, uint32_t t, uint32_t a, wl_fixed_t v)
{
    (void)d; (void)p; (void)t;
    double val = wl_fixed_to_double(v);
    if (debug_input) fprintf(stderr, "[shell] axis %u %.1f (focus %s)\n", a, val, pointer_focus ? "content" : pointer_decor_win ? "bar" : "none");
    if (a == WL_POINTER_AXIS_VERTICAL_SCROLL) axis_v += val;
    else if (a == WL_POINTER_AXIS_HORIZONTAL_SCROLL) axis_h += val;
}
static void ptr_axis_source(void *d, struct wl_pointer *p, uint32_t s)
{ (void)d; (void)p; axis_src = s; }
/* A finger left the touchpad: Android has no scroll fling (a view scrolls by what ACTION_SCROLL carries), so there is nothing to stop. */
static void ptr_axis_stop(void *d, struct wl_pointer *p, uint32_t t, uint32_t a)
{ (void)d; (void)p; (void)t; (void)a; }
static void ptr_axis_discrete(void *d, struct wl_pointer *p, uint32_t a, int32_t n)
{
    (void)d; (void)p;
    if (a == WL_POINTER_AXIS_VERTICAL_SCROLL) disc_v += n; else disc_h += n;
}
static void ptr_axis_value120(void *d, struct wl_pointer *p, uint32_t a, int32_t n)
{
    (void)d; (void)p;
    if (a == WL_POINTER_AXIS_VERTICAL_SCROLL) v120_v += n; else v120_h += n;
}
/* Notches of one axis: the hi-res value, else the wheel's discrete steps, else the continuous value. */
static double notches(double axis, int v120, int disc)
{
    return v120 ? v120 / 120.0 : disc ? disc : axis / (axis_src == WL_POINTER_AXIS_SOURCE_FINGER ? 15 : 10);
}
static void ptr_frame(void *d, struct wl_pointer *p)
{
    (void)d; (void)p;
    double nv = notches(axis_v, v120_v, disc_v), nh = notches(axis_h, v120_h, disc_h);
    if ((nv != 0 || nh != 0) && pointer_focus) {
        /* Android: AXIS_VSCROLL + = up (Wayland: down), AXIS_HSCROLL + = right; sent *10000, with the meta state (Shift+wheel is the app's) */
        struct window *w = pointer_focus;
        if (debug_input) fprintf(stderr, "[shell] scroll v=%.3f h=%.3f notches at %d,%d\n", nv, nh, ptr_x, ptr_y);
        pointer_motion_flush();
        int sx = ptr_x, sy = ptr_y;
        window_to_app(w, &sx, &sy);
        int32_t v[6] = { W_ID(w), window_px(w, sx), window_px(w, sy), (int32_t)lround(-nv * 10000), (int32_t)lround(nh * 10000),
                         scroll_meta >= 0 ? scroll_meta : (int32_t)kb_android_meta() };
        send_msg(W_TARGET(pointer_focus), MSG_SCROLL, v, 6);
    }
    axis_v = axis_h = 0;
    v120_v = v120_h = disc_v = disc_h = 0;
    axis_src = WL_POINTER_AXIS_SOURCE_WHEEL;
}
const struct wl_pointer_listener ptr_listener = {
    .enter = ptr_enter, .leave = ptr_leave, .motion = ptr_motion, .button = ptr_button,
    .axis = ptr_axis, .frame = ptr_frame, .axis_source = ptr_axis_source,
    .axis_stop = ptr_axis_stop, .axis_discrete = ptr_axis_discrete,
#ifdef WL_POINTER_AXIS_VALUE120_SINCE_VERSION
    .axis_value120 = ptr_axis_value120,
#endif
};

/* Test input: the pointer over w at (x, y) (logical content pixels; y < 0 = the title bar; in mobile style the bottom nav_h pixels are the
 * navigation bar over the content), then a button: 0 none, +code press, -code release (BTN_LEFT 0x110, BTN_RIGHT 0x111). Leave, enter,
 * motion and button go through the wl_pointer handlers. */
void pointer_inject(struct window *w, int x, int y, int button)
{
    int bar = y < 0 && !w->mobile && w->decor.surface, nav = W_NAVBAR(w) && w->nav.shown && !w->nav.remote && y >= w->cfg_h - w->nav_h;  /* shortcut: a remote bar takes touch only, not the pointer */
    struct wl_surface *sf = bar ? w->decor.surface : nav ? w->nav.surface : w->surface;
    wl_fixed_t fx = wl_fixed_from_int(x), fy = wl_fixed_from_int(bar ? y + DECOR_H : nav ? y - (w->cfg_h - w->nav_h) : y);
    if ((bar ? pointer_decor_win : nav ? pointer_nav_win : pointer_focus) != w) {
        if (pointer_focus || pointer_decor_win || pointer_nav_win) ptr_leave(NULL, the_pointer, 0, NULL);
        ptr_enter(NULL, the_pointer, ptr_enter_serial, sf, fx, fy);
    }
    if (pointerlock_wanted(w)) {  /* captured: x, y are the motion, a button needs no grant of the compositor's */
        if (x || y) pointerlock_motion(w, x, y);
        if (button) pointer_send_button(w, (uint32_t)abs(button), button > 0, 0, 0);
        return;
    }
    ptr_motion(NULL, the_pointer, 0, fx, fy);
    if (button) ptr_button(NULL, the_pointer, last_input_serial, (uint32_t)now_ms(), (uint32_t)abs(button),
                           button > 0 ? WL_POINTER_BUTTON_STATE_PRESSED : WL_POINTER_BUTTON_STATE_RELEASED);
}

/* Test input: a wheel over w as a v8 compositor sends it (the pointer is moved over w first). dx, dy: + = right/down, in notches; flags &1: in
 * 1/120 notches (a hi-res wheel), &2: a finger's continuous scroll (15 units a notch), &4: Shift held. */
int pointer_inject_wheel(struct window *w, int dx, int dy, int flags)
{
    if (pointer_focus != w) pointer_inject(w, w->cfg_w / 2, w->cfg_h / 2, 0);
    if (pointer_focus != w) return -2;
    scroll_meta = flags & 4 ? 1 : 0;
    ptr_axis_source(NULL, the_pointer, flags & 2 ? WL_POINTER_AXIS_SOURCE_FINGER : WL_POINTER_AXIS_SOURCE_WHEEL);
    for (int a = 0; a < 2; a++) {
        int n = a ? dx : dy;
        uint32_t axis = a ? WL_POINTER_AXIS_HORIZONTAL_SCROLL : WL_POINTER_AXIS_VERTICAL_SCROLL;
        if (!n) continue;
        ptr_axis(NULL, the_pointer, 0, axis, wl_fixed_from_double(flags & 1 ? n / 12.0 : flags & 2 ? n : n * 10));
        if (flags & 1) ptr_axis_value120(NULL, the_pointer, axis, n);
        else if (!(flags & 2)) ptr_axis_discrete(NULL, the_pointer, axis, n);
    }
    ptr_frame(NULL, the_pointer);
    scroll_meta = -1;
    return 0;
}
