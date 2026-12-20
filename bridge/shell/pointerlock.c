/* Mouse capture (View.requestPointerCapture): the pointer locked to the window (zwp_pointer_constraints_v1), its motion as deltas
 * (zwp_relative_pointer_v1) and the cursor hidden, from the compositor's grant until the app lets go. */
#include "shell.h"
#include "pointer-constraints-v1-client-protocol.h"
#include "relative-pointer-v1-client-protocol.h"

static struct zwp_pointer_constraints_v1 *constraints;
static struct zwp_relative_pointer_manager_v1 *relative_mgr;
static struct zwp_locked_pointer_v1 *lock;
static struct zwp_relative_pointer_v1 *relative;
static struct window *wanted;  /* the window whose app asked for the capture */
static int active;             /* the compositor holds the lock */

void pointerlock_bind(struct wl_registry *r, uint32_t name, const char *iface)
{
    if (!strcmp(iface, zwp_pointer_constraints_v1_interface.name))
        constraints = wl_registry_bind(r, name, &zwp_pointer_constraints_v1_interface, 1);
    else if (!strcmp(iface, zwp_relative_pointer_manager_v1_interface.name))
        relative_mgr = wl_registry_bind(r, name, &zwp_relative_pointer_manager_v1_interface, 1);
}

int pointerlock_wanted(const struct window *w) { return w && wanted == w; }
int pointerlock_active(const struct window *w) { return active && pointerlock_wanted(w); }

static void send_mouse(struct window *w, int32_t kind, int32_t a, int32_t b, int32_t x, int32_t y)
{
    int32_t v[6] = { W_ID(w), kind, a, b, x, y };
    send_msg(W_TARGET(w), MSG_MOUSE, v, 6);
}

/* A button of the mouse (evdev code); x, y: logical content pixels. */
void pointer_send_button(struct window *w, uint32_t button, int pressed, int x, int y)
{
    window_to_app(w, &x, &y);
    send_mouse(w, MOUSE_BUTTON, (int32_t)button, pressed, window_px(w, x), window_px(w, y));
}

/* Captured motion in 1/100 of a count, + = right/down. */
void pointerlock_motion(struct window *w, double dx, double dy)
{
    if (keymap_motion(w, dx, dy)) return;  /* mouse look: a finger drags, the app sees no mouse (keymap.c) */
    send_mouse(w, MOUSE_MOTION, (int32_t)(dx * 100), (int32_t)(dy * 100), 0, 0);
}

static void relative_motion(void *d, struct zwp_relative_pointer_v1 *p, uint32_t hi, uint32_t lo,
                            wl_fixed_t dx, wl_fixed_t dy, wl_fixed_t udx, wl_fixed_t udy)
{
    (void)d; (void)p; (void)hi; (void)lo; (void)dx; (void)dy;
    if (active && wanted) pointerlock_motion(wanted, wl_fixed_to_double(udx), wl_fixed_to_double(udy));
}
static const struct zwp_relative_pointer_v1_listener relative_listener = { .relative_motion = relative_motion };

static void locked(void *d, struct zwp_locked_pointer_v1 *l)
{ (void)d; (void)l; active = 1; if (debug_input) fprintf(stderr, "[shell] pointer locked\n"); pointer_cursor_changed(); }
static void unlocked(void *d, struct zwp_locked_pointer_v1 *l)
{ (void)d; (void)l; active = 0; if (debug_input) fprintf(stderr, "[shell] pointer unlocked\n"); pointer_cursor_changed(); }
static const struct zwp_locked_pointer_v1_listener lock_listener = { .locked = locked, .unlocked = unlocked };

static void release(void)
{
    if (relative) zwp_relative_pointer_v1_destroy(relative);
    if (lock) zwp_locked_pointer_v1_destroy(lock);
    relative = NULL;
    lock = NULL;
    wanted = NULL;
    active = 0;
}

void pointerlock_forget_window(const struct window *w)
{
    if (wanted == w) release();
}

void pointerlock_set(struct window *w, int on)
{
    if (!on) {
        if (wanted == w) { release(); pointer_cursor_changed(); }
        return;
    }
    if (wanted == w) return;
    release();
    struct wl_pointer *p = pointer_object();
    if (!constraints || !relative_mgr || !p) {
        fprintf(stderr, "[shell] pointer capture: not offered by this compositor\n");
        send_mouse(w, MOUSE_CAPTURE_LOST, 0, 0, 0, 0);
        return;
    }
    wanted = w;
    if (debug_input) fprintf(stderr, "[shell] pointer capture asked\n");
    relative = zwp_relative_pointer_manager_v1_get_relative_pointer(relative_mgr, p);
    zwp_relative_pointer_v1_add_listener(relative, &relative_listener, NULL);
    lock = zwp_pointer_constraints_v1_lock_pointer(constraints, w->surface, p, NULL, ZWP_POINTER_CONSTRAINTS_V1_LIFETIME_PERSISTENT);
    zwp_locked_pointer_v1_add_listener(lock, &lock_listener, NULL);
}
