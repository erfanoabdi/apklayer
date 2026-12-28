/* Frame generation's lifetimes: the real dmabuf.c, sharpen_win.c, framegen*.c and sharpen*.c on the GPU, without a compositor. A fake Wayland layer shows
 * and releases buffers and fires frame callbacks as a compositor does (a buffer is released at the refresh after it was replaced), an app draws into
 * 4 buffers a window. Counted: an app buffer that came back although the shell did not hold it, or while the compositor still shows it, or never; file
 * descriptors and memory left after the windows closed. Exit 77: no GPU for it.
 *   framegen-life [VAR=value...]: LIFE_WINDOWS 2, LIFE_SECS 3 (one round), LIFE_ROUNDS 2 (open, run, close), LIFE_HZ 240, LIFE_FPS 60, LIFE_FILTER 0|1,
 *   LIFE_NEURAL, LIFE_RESIZE (every so many frames), LIFE_CLOSE (ms: every window closed after so long, at random up to 2 x), LIFE_KEEP=1 (window 0 stays open), LIFE_STOP (ms: no callbacks from then on),
 *   LIFE_VK (Vulkan failures under ZeroFG: vk-fault.c), LIFE_SLOW (ms: a longer pass of the main loop fails), LIFE_STARVED (half seconds without a buffer that are fine: a hang costs one),
 *   LIFE_STAND (so many pictures at least by the stand-in process of sharpen_stand.c) */
#include <fcntl.h>
#include <gbm.h>
#include <dirent.h>
#include <poll.h>
#include <stdarg.h>
#include <time.h>
#include "../../bridge/shell/shell.h"
#include "../../bridge/shell/sharpen.h"
#include "../../bridge/shell/sharpen_stand.h"
#ifdef HAVE_SHARPEN_ZFG
#include "vk-fault.h"
int zfg_closing(void) __attribute__((weak));
#else
static int vkf_report(void) { return 0; }
#endif

enum { O_SURFACE = 1, O_BUFFER, O_PARAMS, O_CALLBACK, O_MGR };
struct obj { int kind, gone, busy, win; void (**l)(void); void *data; struct obj *next; };
static struct obj mgr_obj = { .kind = O_MGR }, *cbs;
#define NW 8
static struct { struct obj surf, *attached, *shown, *old[32]; int nold, commits; } S[NW];
enum { APP, SHELL };
static struct { struct gbm_bo *bo[4]; int st[4], sent[4], w, h, frames, resizes, starved; long long next, close_at, last; } A[NW];
static struct client cl[NW];
static int errs_twice, errs_shown, errs_gone;
static long total_frames, total_commits, live_objs;

uint32_t wl_proxy_get_version(struct wl_proxy *p) { (void)p; return 4; }
void wl_proxy_destroy(struct wl_proxy *p)
{
    struct obj *o = (struct obj *)p;
    if (o->gone) { errs_gone++; return; }
    o->gone = 1; live_objs--;
    for (struct obj **q = &cbs; *q; q = &(*q)->next) if (*q == o) { *q = o->next; free(o); return; }
    for (int i = 0; i < NW; i++) {
        if (S[i].attached == o) S[i].attached = NULL;
        if (S[i].shown == o) S[i].shown = NULL;
        for (int k = 0; k < S[i].nold; k++) if (S[i].old[k] == o) S[i].old[k--] = S[i].old[--S[i].nold];
    }
    if (o->kind != O_SURFACE) free(o);
}
int wl_proxy_add_listener(struct wl_proxy *p, void (**impl)(void), void *data) { struct obj *o = (struct obj *)p; o->l = impl; o->data = data; return 0; }
static struct obj *mk(int kind, int win) { struct obj *o = calloc(1, sizeof *o); o->kind = kind; o->win = win; live_objs++; return o; }
struct wl_proxy *wl_proxy_marshal_flags(struct wl_proxy *p, uint32_t op, const struct wl_interface *iface, uint32_t ver, uint32_t flags, ...)
{
    struct obj *o = (struct obj *)p, *ret = NULL;
    va_list a;
    (void)ver;
    va_start(a, flags);
    if (o->gone) errs_gone++;
    if (o->kind == O_SURFACE) {
        int i = o->win;
        if (op == WL_SURFACE_ATTACH) { S[i].attached = va_arg(a, struct obj *); if (!S[i].attached || S[i].attached->gone) errs_gone++; }
        if (op == WL_SURFACE_FRAME) { ret = mk(O_CALLBACK, i); ret->busy = 0; ret->next = cbs; cbs = ret; }
        if (op == WL_SURFACE_COMMIT) {
            S[i].commits++; total_commits++;
            for (struct obj *c = cbs; c; c = c->next) if (c->win == i) c->busy = 1;  /* fires at the next refresh */
            if (S[i].attached && S[i].attached != S[i].shown) { if (S[i].shown && S[i].nold < 32) S[i].old[S[i].nold++] = S[i].shown; S[i].shown = S[i].attached; }
        }
    } else if (iface == &zwp_linux_buffer_params_v1_interface) ret = mk(O_PARAMS, 0);
    else if (iface == &wl_buffer_interface) ret = mk(O_BUFFER, 0);
    else if (flags & WL_MARSHAL_FLAG_DESTROY) wl_proxy_destroy(p);
    va_end(a);
    return (struct wl_proxy *)ret;
}

/* a refresh: the replaced buffers go back, the callbacks fire */
static void refresh(int stop)
{
    for (int i = 0; i < NW; i++)
        while (S[i].nold) { struct obj *b = S[i].old[--S[i].nold]; int again = b == S[i].shown; if (!again && b->l) ((const struct wl_buffer_listener *)b->l)->release(b->data, (struct wl_buffer *)b); }
    if (stop) return;
    for (struct obj *c = cbs; c; c = c->next) if (c->busy) c->busy = 2;  /* those a callback asks for now: at the next one */
    for (int more = 1; more;) {
        more = 0;
        for (struct obj *c = cbs; c; c = c->next) if (c->busy == 2) { c->busy = 0; ((const struct wl_callback_listener *)c->l)->done(c->data, (struct wl_callback *)c, 0); more = 1; break; }
    }
}

/* the rest of the shell, as far as these files call it */
struct window windows[MAX_WINDOWS];
uint64_t dmabuf_xrgb_mods[DMABUF_MODS_MAX] = { 0x300000000e08014, 0x300000000606010, 0 };
dev_t dmabuf_main_device;
int dmabuf_have_main_device;
int dmabuf_xrgb_n = 3, dmabuf_linear_n, dmabuf_pairs_n, hz;
uint32_t dmabuf_linear[DMABUF_LINEAR_MAX];
int dmabuf_tracked_format(uint32_t f) { (void)f; return 0; }
int dmabuf_compositor_lists(uint32_t f, uint64_t m) { (void)f; (void)m; return 1; }
void dshm_destroy(struct window *w) { (void)w; }
int dshm_import(struct window *w, const int32_t *m, int fd) { (void)w; (void)m; (void)fd; return -1; }
void dshm_show(struct window *w, int buf, const int32_t *d) { (void)w; (void)buf; (void)d; }
void window_task_settle(struct window *w) { (void)w; }
void window_layout(struct window *w) { (void)w; }
int window_refresh_mhz(const struct window *w) { (void)w; return hz * 1000; }
int window_scale(const struct window *w) { (void)w; return 100; }
void window_output_px(const struct window *w, int lw, int lh, int *ow, int *oh) { (void)w; *ow = lw; *oh = lh; }
void vsync_buffer_commit(struct window *w) { (void)w; }
double perf_now(void) { return 0; }
void perf_filter(double t0) { (void)t0; }
static long long us(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000000LL + t.tv_nsec / 1000; }
long long now_ms(void) { return us() / 1000; }
int send_msg(struct client *c, uint32_t type, const int32_t *v, int n)
{
    int i = (int)(c - cl), b = n > 1 ? v[1] : -1;
    if (type != MSG_DMABUF_RELEASE || b < 0 || b >= 4) return 0;
    if (A[i].st[b] == APP) { errs_twice++; if (getenv("LIFE_V")) fprintf(stderr, "window %d buffer %d frame %d: back twice\n", i, b, A[i].frames); }
    if (S[i].shown && S[i].shown == (struct obj *)windows[i].dbufs[b]) { errs_shown++; if (getenv("LIFE_V")) fprintf(stderr, "window %d buffer %d frame %d: back while it is on screen\n", i, b, A[i].frames); }
    A[i].st[b] = APP;
    return 0;
}

static int env(const char *n, int d) { const char *e = getenv(n); return e && *e ? atoi(e) : d; }
static int fds(void) { int n = 0; DIR *d = opendir("/proc/self/fd"); while (readdir(d)) n++; closedir(d); return n; }
static long rss(void) { long a = 0, r = 0; FILE *f = fopen("/proc/self/statm", "r"); if (f) { if (fscanf(f, "%ld %ld", &a, &r) != 2) r = 0; fclose(f); } return r * 4; }
static int threads(void) { int n = 0; DIR *d = opendir("/proc/self/task"); while (readdir(d)) n++; closedir(d); return n - 2; }

static struct gbm_device *gbm;
static int alloc(int i, int w, int h)
{
    for (int b = 0; b < 4; b++) {
        if (A[i].bo[b]) gbm_bo_destroy(A[i].bo[b]);
        A[i].bo[b] = NULL; A[i].sent[b] = 0;
        for (int n = 128; n < 136 && !A[i].bo[b]; n++) {
            char path[32];
            if (!gbm) { snprintf(path, sizeof path, "/dev/dri/renderD%d", n); int fd = open(path, O_RDWR | O_CLOEXEC); if (fd < 0) continue; gbm = gbm_create_device(fd); }
            if (gbm) A[i].bo[b] = gbm_bo_create(gbm, (uint32_t)w, (uint32_t)h, GBM_FORMAT_XRGB8888, GBM_BO_USE_RENDERING);
            if (!A[i].bo[b]) gbm = NULL;
        }
        if (!A[i].bo[b]) return -1;
    }
    A[i].w = w; A[i].h = h;
    return 0;
}

static int filter, neural, gw = 640, gh = 360, ww = 960, wh = 540;
static void win_open(int i)
{
    struct window *w = &windows[i];
    memset(w, 0, sizeof *w); memset(&S[i], 0, sizeof S[i]);
    S[i].surf.kind = O_SURFACE; S[i].surf.win = i;
    snprintf(w->title, sizeof w->title, "window %d", i);
    cl[i].fd = -1;
    w->client = &cl[i]; w->id = i; w->surface = (struct wl_surface *)&S[i].surf; w->configured = 1; w->plain_buf = w->pending_dbuf = -1;
    w->filter = filter; w->neural = neural; w->framegen = 4; w->cfg_w = ww; w->cfg_h = wh;
    for (int b = 0; b < 4; b++) A[i].st[b] = APP, A[i].sent[b] = 0;
    A[i].next = A[i].last = us();
    A[i].frames = 0;
    int c = env("LIFE_CLOSE", 0);
    A[i].close_at = c && !(i == 0 && env("LIFE_KEEP", 0)) ? us() + (long long)(rand() % (2 * c * 1000)) : 0;
}

static void win_close(int i)
{
    long long t = us();
    window_dmabuf_destroy(&windows[i]);
    t = us() - t;
    if (getenv("LIFE_V")) fprintf(stderr, "window %d closed after %d frames in %.1f ms\n", i, A[i].frames, t / 1000.0);
    for (struct obj *c = cbs; c; c = c->next) if (c->win == i) errs_gone++;  /* a callback of a window that is gone */
    memset(&windows[i], 0, sizeof windows[i]);
}

static void app_frame(int i)
{
    int b = -1;
    for (int k = 0; k < 4 && b < 0; k++) if (A[i].st[(A[i].frames + k) % 4] == APP) b = (A[i].frames + k) % 4;
    if (b < 0) { if (us() - A[i].last > 500000) { A[i].starved++; A[i].last = us(); } return; }
    if (S[i].shown && S[i].shown == (struct obj *)windows[i].dbufs[b]) errs_shown++;  /* drawn into while on screen */
    struct gbm_bo *bo = A[i].bo[b];
    uint64_t mod = gbm_bo_get_modifier(bo);
    int32_t m[21] = { i, b, GBM_FORMAT_XRGB8888, A[i].w, A[i].h, 1, (int32_t)(uint32_t)mod, (int32_t)(mod >> 32), (int32_t)gbm_bo_get_stride(bo) };
    m[12] = (int32_t)gbm_bo_get_offset(bo, 0); m[18] = m[19] = INT32_MAX;
    int fd = A[i].sent[b] ? -1 : gbm_bo_get_fd(bo);
    A[i].st[b] = SHELL; A[i].sent[b] = 1; A[i].last = us(); A[i].frames++; total_frames++;
    window_dmabuf_frame(&windows[i], m, &fd, fd >= 0);
    if (fd >= 0) close(fd);
}

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "--stand-in")) return sharpen_stand_main(argc, argv);  /* as the shell's main */
    for (int i = 1; i < argc; i++) putenv(argv[i]);
    dmabuf_mgr = (void *)&mgr_obj;
    setenv("APKLAYER_FRAMEGEN_STILL", "off", 0);  /* the app's pictures are all alike */
    int n = env("LIFE_WINDOWS", 2), secs = env("LIFE_SECS", 3), rounds = env("LIFE_ROUNDS", 2), fps = env("LIFE_FPS", 60), rs = env("LIFE_RESIZE", 0), stop = env("LIFE_STOP", 0);
    hz = env("LIFE_HZ", 240); filter = env("LIFE_FILTER", 1); neural = env("LIFE_NEURAL", 0);
    if (!filter) { ww = gw; wh = gh; }
    srand((unsigned)env("LIFE_SEED", 1));
    long long worst = 0;
    int bad = 0, starved = 0, fd0 = 0, fd1 = 0, opened = 0;
    for (int i = 0; i < n; i++) if (alloc(i, gw, gh) < 0) { puts("SKIP: no GPU"); return 77; }
    for (int r = 0; r < rounds; r++) {
        for (int i = 0; i < n; i++) win_open(i), opened++;
        long long t0 = us(), vs = t0, end = t0 + secs * 1000000LL, mark = t0 + 10000000;
        long long slow = 0, held = 0;
        while (us() < end) {
            struct pollfd pf = { sharpen_win_fd(), POLLIN, 0 };
            int t = sharpen_win_timeout();
            long long left = vs - us();
            for (int i = 0; i < n; i++) if (A[i].next - us() < left) left = A[i].next - us();
            int ms = left <= 0 ? 0 : (int)(left / 1000);
            if (t >= 0 && t < ms) ms = t;
            poll(&pf, pf.fd >= 0, ms);
            long long a = us();
            sharpen_win_poll();
            if (us() >= vs) { refresh(stop && us() - t0 > stop * 1000LL); vs += 1000000 / hz; if (vs < us()) vs = us(); }
            for (int i = 0; i < n; i++) if (us() >= A[i].next) {
                if (rs && A[i].frames && A[i].frames % rs == 0 && !A[i].resizes) {
                    A[i].resizes = 1;
                    int k = rand() % 5;
                    alloc(i, gw + 32 * k, gh + 18 * k);
                    if (!filter) { windows[i].cfg_w = A[i].w; windows[i].cfg_h = A[i].h; } else { windows[i].cfg_w = ww + 48 * k; windows[i].cfg_h = wh + 27 * k; }
                } else if (rs && A[i].frames % rs) A[i].resizes = 0;
                app_frame(i);
                A[i].next += 1000000 / fps;
                if (A[i].next < us() - 100000) A[i].next = us();
            }
            for (int i = 0; i < n; i++) if (A[i].close_at && us() >= A[i].close_at) { win_close(i); win_open(i); opened++; }
            if (us() - a > slow) slow = us() - a;
            if (us() - a > 16000) held += us() - a;
            if (us() > mark) { printf("  %3d s: %ld frames, %ld commits, %d fds, %ld kB, %d threads\n", (int)((us() - t0) / 1000000), total_frames, total_commits, fds(), rss(), threads()); mark += 10000000; }
        }
        for (int i = 0; i < n; i++) starved += A[i].starved;
        for (int i = 0; i < n; i++) win_close(i);
        /* the teardown is not waited for: it ends on the filter's worker thread, and exit() must not run the GL driver's end beside it */
        for (int i = 0; sharpen_jobs() && i < 3000; i++) usleep(10000);
#ifdef HAVE_SHARPEN_ZFG
        for (int i = 0; zfg_closing && zfg_closing() && i < 3000; i++) usleep(10000);  /* an engine whose GPU work hangs is freed when that ends */
#endif
        printf("round %d: %d fds, %ld kB, %d threads, longest pass of the main loop %.0f ms, %.0f ms in passes over 16 ms\n", r, fds(), rss(), threads(), slow / 1000.0, held / 1000.0);
        if (slow > worst) worst = slow;
        if (r == 0) fd0 = fds();
        fd1 = fds();
    }
    printf("%d windows opened, %ld frames, %ld commits; buffers back twice %d, back or drawn into while on screen %d, app starved (0.5 s) %d, objects used after their end %d, objects left %ld, fds %d -> %d\n",
           opened, total_frames, total_commits, errs_twice, errs_shown, starved, errs_gone, live_objs, fd0, fd1);
    if (!total_commits) { puts("SKIP: nothing shown"); return 77; }
    bad = errs_twice || errs_shown || errs_gone || starved > env("LIFE_STARVED", 0) || live_objs || fd1 > fd0;
    int most = env("LIFE_SLOW", 0), vk = vkf_report();  /* LIFE_SLOW: a longer pass of the main loop (ms) fails */
    if (stand_pictures() < env("LIFE_STAND", 0)) { printf("the stand-in drew %d pictures\n", stand_pictures()); bad = 1; }
    if (most && worst > most * 1000LL) { printf("the main loop stood still for %.0f ms\n", worst / 1000.0); bad = 1; }
    return bad ? bad : vk;
}
