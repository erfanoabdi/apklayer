/* The render filter's window side (bridge/shell/sharpen_win.c, the real file over the real sharpen.c and the GPU) without a compositor: a fake Wayland layer
 * keeps the dmabuf (its inode) behind each wl_buffer, and every commit must attach the buffer its output slot has now. A resize while a frame is in flight:
 * the slot is made again for a picture that is dropped, and its next picture showed the old wl_buffer, on every second frame. Exit 77: no GPU for it.
 * "reset" / "reset-neural": injected GPU resets (sharpen_reset.c) instead: every frame is still shown, unfiltered at first, then through a new instance; no app
 * buffer is kept, no wl_buffer of the lost instance is shown; the fourth reset leaves the window unfiltered.
 * meson test -C b --suite shell; SHARPEN_MODIFIER: the output modifiers (hex, comma separated). */
#include <fcntl.h>
#include <gbm.h>
#include <sys/stat.h>
#include "../../bridge/shell/sharpen_win.c"
#include "../../bridge/shell/sharpen_int.h"

static ino_t inode(int fd) { struct stat st; return fstat(fd, &st) == 0 ? st.st_ino : 0; }

/* the fake Wayland: a params object and the wl_buffer made from it are one struct */
struct fake { ino_t ino; int gone; const struct wl_buffer_listener *l; void *data; };
static struct fake surface_obj, mgr_obj, *attached, *shown;
static int commits, stale, plain, held;
uint32_t wl_proxy_get_version(struct wl_proxy *p) { (void)p; return 4; }
void wl_proxy_destroy(struct wl_proxy *p) { ((struct fake *)p)->gone = 1; }
int wl_proxy_add_listener(struct wl_proxy *p, void (**impl)(void), void *data) { struct fake *f = (struct fake *)p; f->l = (const void *)impl; f->data = data; return 0; }

static void commit(void)
{
    struct swin *sw = windows[0].sharp;
    struct fake *old = shown;
    struct sharpen_out o;
    int slot = -1;
    for (int i = 0; i < OUT_SLOTS; i++) if (sw->wl[i] == (struct wl_buffer *)attached) slot = i;
    commits++;
    if (slot < 0 || attached->gone || sharpen_slot_info(sw->s, slot, &o) < 0) stale++;
    else { stale += inode(o.fd) != attached->ino; close(o.fd); }
    shown = attached;
    if (old && old != shown && !old->gone) old->l->release(old->data, (struct wl_buffer *)old);  /* replaced on screen */
}

struct wl_proxy *wl_proxy_marshal_flags(struct wl_proxy *p, uint32_t op, const struct wl_interface *iface, uint32_t ver, uint32_t flags, ...)
{
    struct wl_proxy *ret = NULL;
    va_list a;
    (void)ver;
    va_start(a, flags);
    if (p == (struct wl_proxy *)&surface_obj) {
        if (op == WL_SURFACE_ATTACH) attached = va_arg(a, struct fake *);
        if (op == WL_SURFACE_COMMIT) commit();
    } else if (iface == &zwp_linux_buffer_params_v1_interface) ret = calloc(1, sizeof(struct fake));
    else if (iface == &wl_buffer_interface) { struct fake *b = calloc(1, sizeof *b); b->ino = ((struct fake *)p)->ino; ret = (struct wl_proxy *)b; }
    else if (!(flags & WL_MARSHAL_FLAG_DESTROY)) ((struct fake *)p)->ino = inode(va_arg(a, int));  /* params.add */
    else ((struct fake *)p)->gone = 1;
    va_end(a);
    return ret;
}

/* the rest of the shell, as far as the filter calls it */
static int out_w, out_h;
struct window windows[MAX_WINDOWS];
struct zwp_linux_dmabuf_v1 *dmabuf_mgr = (void *)&mgr_obj;
uint64_t dmabuf_xrgb_mods[DMABUF_MODS_MAX] = { 0x300000000e08014, 0x300000000606010, 0 };
dev_t dmabuf_main_device;
int dmabuf_have_main_device;
int dmabuf_xrgb_n = 3, dmabuf_linear_n = 0;
uint32_t dmabuf_linear[DMABUF_LINEAR_MAX];
int send_msg(struct client *c, uint32_t type, const int32_t *v, int n) { (void)c; (void)type; (void)v; (void)n; return 0; }
long long now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000LL + t.tv_nsec / 1000000; }
double perf_now(void) { return 0; }
void perf_filter(double t0) { (void)t0; }
int window_scale(const struct window *w) { (void)w; return 100; }
void window_output_px(const struct window *w, int lw, int lh, int *ow, int *oh) { (void)w; (void)lw; (void)lh; *ow = out_w; *oh = out_h; }
void vsync_buffer_commit(struct window *w) { (void)w; }
void window_dmabuf_release(struct window *w, int buf) { (void)w; held &= ~(1 << buf); }
void window_dmabuf_attach(struct window *w, int buf, const int32_t *damage) { (void)damage; plain++; held &= ~(1 << buf); w->plain_buf = -1; }  /* shown, and released at once */
void window_dmabuf_show(struct window *w, int buf, const int32_t *damage) { (void)damage; sharpen_win_show(w, buf); }
int fgwin_want(const struct window *w) { (void)w; return 0; }
int fgwin_set(const struct window *w) { (void)w; return 0; }
int fgwin_upscales(const struct window *w) { (void)w; return 0; }
int fgwin_frame(struct window *w, int buf) { (void)w; (void)buf; return 0; }
int fgwin_picture(struct window *w, int slot, int fresh, int ow, int oh) { (void)w; (void)slot; (void)fresh; (void)ow; (void)oh; return 0; }
void fgwin_poll(struct window *w) { (void)w; }
int fgwin_timeout(struct window *w) { (void)w; return -1; }
int fgwin_idle_ms(const struct window *w) { (void)w; return -1; }
void fgwin_reset(struct window *w) { (void)w; }

/* the app: 4 new buffers of w x h (every render node in turn until one allocates them) */
static int app_buffers(struct window *win, int w, int h)
{
    static struct gbm_device *gbm;
    for (int b = 0; b < 4; b++) {
        struct gbm_bo *bo = NULL;
        for (int n = 128; n < 140 && !bo; n++) {
            char path[32];
            if (!gbm) { snprintf(path, sizeof path, "/dev/dri/renderD%d", n); int fd = open(path, O_RDWR | O_CLOEXEC); if (fd < 0) continue; gbm = gbm_create_device(fd); }
            if (gbm) bo = gbm_bo_create(gbm, (uint32_t)w, (uint32_t)h, GBM_FORMAT_XRGB8888, GBM_BO_USE_RENDERING);
            if (!bo) gbm = NULL;
        }
        if (!bo) return -1;
        uint64_t mod = gbm_bo_get_modifier(bo);
        int fd = gbm_bo_get_fd(bo);
        int32_t m[21] = { 0, b, GBM_FORMAT_XRGB8888, w, h, 0, (int32_t)(uint32_t)mod, (int32_t)(mod >> 32), (int32_t)gbm_bo_get_stride(bo) };
        m[12] = (int32_t)gbm_bo_get_offset(bo, 0);
        sharpen_win_import(win, b, m, &fd, 1);
        close(fd);
        gbm_bo_destroy(bo);
    }
    win->w = w; win->h = h;
    return 0;
}

static void settle(struct swin *sw)  /* the main loop, until nothing is in flight */
{
    while (sw->state == S_PREPARING || sw->fence_fd >= 0 || sw->wstate != 0) {
        struct pollfd pf = { sharpen_win_fd(), POLLIN, 0 };
        poll(&pf, 1, sw->state == S_PREPARING ? 5 : 1000);
        sharpen_win_poll();
    }
}

static int run(int neural)
{
    struct window *w = &windows[0];
    memset(w, 0, sizeof *w);
    strcpy(w->title, neural ? "render thread" : "main thread");
    w->client = (struct client *)&mgr_obj; w->surface = (struct wl_surface *)&surface_obj;
    w->configured = w->filter = 1; w->neural = neural; w->plain_buf = -1;
    attached = shown = NULL; commits = stale = 0;
    w->cfg_w = out_w = 1600; w->cfg_h = out_h = 900;
    if (app_buffers(w, 1280, 720) < 0 || !w->sharp) return -1;
    sharpen_win_show(w, 0);
    settle(w->sharp);
    if (((struct swin *)w->sharp)->state != S_READY) return -1;
    for (int i = 0; i < 12; i++) { sharpen_win_show(w, i % 4); settle(w->sharp); }
    if (!commits) return -1;  /* no output buffer: another GPU's modifiers */
    w->cfg_w = out_w = 1920; w->cfg_h = out_h = 1080;  /* the window grows: one more frame of the old size, dropped in flight by the app's first buffer of the new size (dmabuf.c) */
    sharpen_win_show(w, 0);
    struct swin *sw = w->sharp;
    while (neural && __atomic_load_n(&sw->wstate, __ATOMIC_ACQUIRE) != 3) { struct pollfd pf = { sharpen_win_fd(), POLLIN, 0 }; poll(&pf, 1, 1000); }  /* drawn, not handed over yet */
    for (int b = 0; b < 4; b++) sharpen_win_forget(w, b);
    settle(w->sharp);
    app_buffers(w, 1536, 864);
    int before = commits;
    for (int i = 0; i < 40; i++) { sharpen_win_show(w, i % 4); settle(w->sharp); }
    printf("%s: %d commits after the resize, %d of an old wl_buffer\n", w->title, commits - before, stale);
    int bad = stale > 0 || commits - before != 40;
    sharpen_win_destroy(w);
    return bad;
}

/* silent: resets the context is not told of. Only a plain one (NVIDIA) finds them, by the number that does not come back (sharpen_reset.c), up to 0.5 s later */
static int run_reset(int neural, int silent)
{
    struct window *w = &windows[0];
    strcpy(w->title, silent ? "silent reset" : neural ? "reset, render thread" : "reset, main thread");
    w->client = (struct client *)&mgr_obj; w->surface = (struct wl_surface *)&surface_obj;
    w->configured = w->filter = 1; w->neural = neural; w->plain_buf = -1;
    w->cfg_w = out_w = 1600; w->cfg_h = out_h = 900;
    if (app_buffers(w, 1280, 720) < 0 || !w->sharp) return -1;
    struct swin *sw = w->sharp;
    int bad = 0, seen = 0, filtered = 0, n = 0;  /* filtered: frames through the pass since the last reset */
    for (; n < 2000 && sw->state != S_OFF; n++) {
        if (silent) usleep(5000);
        int c = commits, p = plain;
        held |= 1 << n % 4;
        if (!sharpen_win_show(w, n % 4)) window_dmabuf_attach(w, n % 4, NULL);
        if (sw->fence_fd >= 0) sw->f_ms -= 2 * LATE_MS;  /* a slow frame: a loss while it was in flight is found before it is shown */
        settle(sw);
        sharpen_win_poll();  /* a loss seen by the last call */
        filtered += commits > c;
        if (silent && n == 5 && sw->state == S_READY && !sw->s->mark.on) return -1;
        if (commits + plain == c + p || held) { bad++; printf("frame %d: %s\n", n, held ? "an app buffer was not given back" : "not shown"); held = 0; }
        if (sw->lost_n == seen) continue;
        if (sw->state != S_OFF && (sw->state != S_NONE || sw->again_ms < now_ms() + 500)) { bad++; puts("no wait before the new instance"); }
        if (!filtered) { bad++; printf("nothing filtered before reset %d\n", seen + 1); }
        seen = sw->lost_n; filtered = 0;
        sw->again_ms = 0;  /* not waited for here */
    }
    printf("%s: %d frames, %d resets, %d filtered, %d as they are, %d of an old wl_buffer, %d faults\n", w->title, n, seen, commits, plain, stale, bad);
    if (!commits) return -1;
    sharpen_win_destroy(w);
    return bad || stale || seen != LOST_MAX;
}

int main(int argc, char **argv)
{
    const char *e = getenv("SHARPEN_MODIFIER");
    if (e) { char *end; for (dmabuf_xrgb_n = 0; *e && dmabuf_xrgb_n < 64; e = *end ? end + 1 : end) dmabuf_xrgb_mods[dmabuf_xrgb_n++] = strtoull(e, &end, 16); }
    setenv("APKLAYER_NN_WEIGHTS", "/nonexistent", 1);  /* the render thread runs SGSR 1 then: the same hand-over, no weights needed */
    int reset = argc > 1 && !strncmp(argv[1], "reset", 5);
    if (reset) setenv("APKLAYER_GPU_RESET_TEST", !strcmp(argv[1], "reset-silent") ? "600,4,silent" : "40,4", 1);
    int a = reset ? run_reset(!strcmp(argv[1], "reset-neural"), !strcmp(argv[1], "reset-silent")) : run(0);
    if (a < 0) { puts("SKIP: no GPU here takes the buffers, or (reset-silent) its context is told of resets"); return 77; }
    if (!reset) a |= run(1) != 0;
    for (int i = 0; sharpen_jobs() && i < 3000; i++) usleep(10000);  /* the teardown on the worker thread: exit() must not run beside it */
    return a;
}
