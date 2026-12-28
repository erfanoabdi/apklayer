/* One window per app, whatever its processes. An activity with an android:process of its own runs in a new `apklayer run`, which brings a virtual display and a window of
 * its own; on Android both activities are one task, one window (Starling opened five windows, one after the other, until its game ran; Pojav's ":game" two). The new
 * display takes over the window the app has: place, size and state stay, and the last picture until its own first frame. The earlier display waits in a slot without a
 * surface role ("parked"; its frames are taken and not shown) and gets the window back when the newer one ends first, as Android goes back to the activity below. */
#include "shell.h"

/* "<instance>:<package>" of a virtual display's title "apklayer:<launcher pid>:<instance>:<package>" (cli/run.cpp), NULL for any other window */
static const char *task_of(const struct window *w)
{
    if (!w->client || strncmp(w->title, "apklayer:", 9)) return NULL;
    const char *p = strchr(w->title + 9, ':');
    return p && p[1] ? p + 1 : NULL;
}

static int same_task(const struct window *a, const struct window *b)
{
    const char *x = task_of(a), *y = task_of(b);
    return x && y && !strcmp(x, y);
}

/* The window that shows w's app: w itself unless it is parked */
struct window *window_task_shown(struct window *w)
{
    if (!w || !w->parked) return w;
    for (int i = 0; i < MAX_WINDOWS; i++)
        if (!windows[i].parked && same_task(&windows[i], w)) return &windows[i];
    return NULL;
}

#define SWAP(f) do { __typeof__(a->f) t_ = a->f; a->f = b->f; b->f = t_; } while (0)
/* What belongs to the display and its app changes places; the surface, its role, its bars and the compositor's state stay */
static void swap_content(struct window *a, struct window *b)
{
    int filtered = a->sharp || a->fg;
    fgwin_destroy(a);  /* releases framegen's slot before the filter is closed, as in window_dmabuf_destroy */
    sharpen_win_destroy(a);
    if (filtered)  /* what the filter kept goes back to its display; the buffer on screen follows with the compositor's release */
        for (int i = 0; i < DBUF_MAX; i++) if (i != a->plain_buf) window_dmabuf_release(a, i);
    SWAP(client); SWAP(id); SWAP(proxy); SWAP(proxy_id);
    SWAP(w); SWAP(h);
    SWAP(dbuf_held); SWAP(plain_buf); SWAP(pending_dbuf);
    SWAP(filter); SWAP(neural); SWAP(framegen); SWAP(fg_said); SWAP(sharpl);
    SWAP(lock); SWAP(input_type); SWAP(ime_options);
    for (int i = 0; i < 4; i++) SWAP(pending_ddamage[i]);
    for (int i = 0; i < DBUF_MAX; i++) {
        SWAP(dbufs[i]);
        if (a->dbufs[i]) wl_buffer_set_user_data(a->dbufs[i], a);
        if (b->dbufs[i]) wl_buffer_set_user_data(b->dbufs[i], b);
    }
    char title[sizeof a->title];
    memcpy(title, a->title, sizeof title); memcpy(a->title, b->title, sizeof title); memcpy(b->title, title, sizeof title);
}

/* w is about to show another app process: what the one before had asked of the input ends */
static void input_reset(struct window *w)
{
    text_input_enable(w, 0);
    pointerlock_set(w, 0);
    keymap_window_gone(w);
}

/* A new display `fresh` (client, id, title and size set, no surface yet): takes over its app's window. 1: done, `fresh` is now the parked one. */
int window_task_adopt(struct window *fresh)
{
    static int order;
    struct window *w = NULL;
    if (!dmabuf_mgr) return 0;
    for (int i = 0; i < MAX_WINDOWS && !w; i++)
        if (&windows[i] != fresh && !windows[i].parked && same_task(&windows[i], fresh)) w = &windows[i];
    if (!w || !w->toplevel || !w->configured || w->buffers[0] || w->nav.remote) return 0;
    fprintf(stderr, "[shell] \"%s\" takes over the window of \"%s\"\n", fresh->title, w->title);
    input_reset(w);
    struct window *old = fresh;
    old->surface = wl_compositor_create_surface(compositor);  /* no role, never shown */
    swap_content(w, old);
    old->parked = ++order;
    old->want_fullscreen = w->want_fullscreen;  /* what it had asked for: given back with the window */
    old->nav_hidden = w->nav_hidden;
    w->settle = (w->want_fullscreen && !w->keep_fullscreen && !gamemode_wanted() ? SETTLE_FULLSCREEN : 0) | (w->nav_hidden ? SETTLE_NAVBAR : 0);
    send_msg(W_TARGET(old), MSG_STATE, (int32_t[]){ W_ID(old), 0 }, 2);
    window_send_configure(w);
    display_refresh_changed();
    vsync_source_changed();
    return 1;
}

/* The first frame of a display that took the window over: fullscreen and hidden bars of the process before end now, unless the new one asked for them too. Not at the
 * take-over: a game that is fullscreen as its launcher was would leave it and come back. */
void window_task_settle(struct window *w)
{
    int s = w->settle;
    w->settle = 0;
    if (s & SETTLE_FULLSCREEN) window_set_fullscreen(w, 0);
    if (s & SETTLE_NAVBAR) window_nav_visible(w, 1);
}

/* w is about to be destroyed: the display parked last gets the window back. 1: done, *dead is the slot to destroy instead. */
int window_task_back(struct window *w, struct window **dead)
{
    struct window *p = NULL;
    if (w->parked || !w->toplevel) return 0;
    for (int i = 0; i < MAX_WINDOWS; i++)
        if (windows[i].parked && same_task(&windows[i], w) && (!p || windows[i].parked > p->parked)) p = &windows[i];
    if (!p) return 0;
    fprintf(stderr, "[shell] \"%s\" gets the window of \"%s\" back\n", p->title, w->title);
    input_reset(w);
    swap_content(w, p);
    w->settle = 0;
    if (!w->keep_fullscreen && !gamemode_wanted()) window_set_fullscreen(w, p->want_fullscreen);
    window_nav_visible(w, !p->nav_hidden);
    window_send_configure(w);
    send_state(w);
    if (w->pending_dbuf >= 0) {  /* the newest frame it sent while it was parked */
        int buf = w->pending_dbuf;
        w->pending_dbuf = -1;
        window_dmabuf_show(w, buf, w->pending_ddamage);
    }
    *dead = p;
    return 1;
}

/* The compositor closes w: the app's processes below it end too, as a task swiped away */
void window_task_close(struct window *w)
{
    for (int i = 0; i < MAX_WINDOWS; i++) {
        struct window *p = &windows[i];
        if (!p->parked || !same_task(p, w)) continue;
        send_msg(W_TARGET(p), MSG_CLOSE, (int32_t[]){ W_ID(p) }, 1);
        window_destroy(p);
    }
}
