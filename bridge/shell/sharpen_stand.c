/* A stand-in for the render filter while a window's own pass is still being made (apklayer patch). With frame generation that takes NVIDIA's driver 3 to 10 s when its
 * shader cache is empty (the first start on a PC, or after a driver update), and each other GL call of the process waits for the compiler meanwhile: the window was
 * shown unfiltered for so long. So another process, `apklayer-shell --stand-in` with a driver of its own, draws SGSR 1 (sharpen.c, three programs) until the pass is
 * there: it gets the app's dmabufs and hands out its own over a socket. The main loop never waits for it, and whatever goes wrong with it only means the app's own
 * picture. A helper that only fills the driver's cache is no way out: NVIDIA reads that once a process, at its first use of GL (RTX 5060 Ti, 620.70.10), and a program
 * from glGetProgramBinary is compiled again at its first draw (1.8 s in all).
 * One request at a time is answered (STAND_READY, STAND_DRAW), when its work on the GPU is over. sharpen_win.c does the rest. */
#define _GNU_SOURCE
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <sys/wait.h>
#include <unistd.h>
#include "sharpen_int.h"
#include "sharpen_stand.h"

#ifndef SYS_close_range
#define SYS_close_range 436  /* old headers (Sailfish); a kernel without it answers ENOSYS */
#endif

enum { STAND_IMPORT, STAND_FORGET, STAND_READY, STAND_DRAW, STAND_RELEASE };
struct ask { int op, buf, w, h, n; uint32_t fourcc, stride[4], offset[4]; uint64_t mod; float sharp; };  /* buf: STAND_RELEASE's slot; w, h: also the output's size */
struct stand { int fd; pid_t pid; };

#define GONE 16
extern char **environ;
static pid_t gone[GONE];  /* ended, not reaped yet */
static int pictures;

/* one message with up to four file descriptors: 0, or -1 (the other side is gone, or does not read) */
static int put(int fd, const void *p, size_t n, const int *fds, int nfds, int flags)
{
    union { struct cmsghdr h; char b[CMSG_SPACE(4 * sizeof(int))]; } c = { 0 };
    struct iovec v = { (void *)p, n };
    struct msghdr m = { .msg_iov = &v, .msg_iovlen = 1 };
    if (nfds > 0) {
        m.msg_control = &c; m.msg_controllen = CMSG_SPACE((size_t)nfds * sizeof(int));
        c.h.cmsg_level = SOL_SOCKET; c.h.cmsg_type = SCM_RIGHTS; c.h.cmsg_len = CMSG_LEN((size_t)nfds * sizeof(int));
        memcpy(CMSG_DATA(&c.h), fds, (size_t)nfds * sizeof(int));
    }
    ssize_t r;
    while ((r = sendmsg(fd, &m, MSG_NOSIGNAL | flags)) < 0 && errno == EINTR) {}
    return r == (ssize_t)n ? 0 : -1;
}

/* the same, received: the descriptors' number, or -1 (nothing whole came: the other side is gone). fds: room for four */
static int get(int fd, void *p, size_t n, int *fds, int flags)
{
    union { struct cmsghdr h; char b[CMSG_SPACE(4 * sizeof(int))]; } c;
    struct iovec v = { p, n };
    struct msghdr m = { .msg_iov = &v, .msg_iovlen = 1, .msg_control = &c, .msg_controllen = sizeof c };
    ssize_t r;
    int k = 0;
    while ((r = recvmsg(fd, &m, MSG_CMSG_CLOEXEC | flags)) < 0 && errno == EINTR) {}
    struct cmsghdr *h = r >= 0 ? CMSG_FIRSTHDR(&m) : NULL;
    if (h && h->cmsg_level == SOL_SOCKET && h->cmsg_type == SCM_RIGHTS) { k = (int)((h->cmsg_len - CMSG_LEN(0)) / sizeof(int)); memcpy(fds, CMSG_DATA(h), (size_t)k * sizeof(int)); }
    if (r == (ssize_t)n) return k;
    while (k > 0) close(fds[--k]);
    return -1;
}

/* the shell's side */

/* APKLAYER_FILTER_STANDIN=<0 never, 1 on any GPU>[,<ms before it starts>[,<ms the pass takes longer>]], and in its own process APKLAYER_FILTER_STANDIN_FAIL=die|hang@<nth
 * picture>: test knobs */
int stand_knob(int field, int otherwise)
{
    const char *e = getenv("APKLAYER_FILTER_STANDIN");
    for (; e && field > 0; field--) if ((e = strchr(e, ','))) e++;
    return e && *e ? atoi(e) : otherwise;
}

/* Only NVIDIA's: Mesa compiles sooner, and no other call waits for it */
int stand_wanted(const dev_t *gpu)
{
    const char *b;
    int on = stand_knob(0, -1);
    char path[80], drv[256];
    ssize_t n;
    if (on >= 0) return on;
    if (!gpu) return 0;
    snprintf(path, sizeof path, "/sys/dev/char/%u:%u/device/driver", major(*gpu), minor(*gpu));
    if ((n = readlink(path, drv, sizeof drv - 1)) <= 0) return 0;
    drv[n] = 0;
    b = strrchr(drv, '/');
    return !strcmp(b ? b + 1 : drv, "nvidia");
}

struct stand *stand_start(const uint64_t *mods, int n)
{
    char exe[4096], list[64 * 17 + 1] = "";
    ssize_t l = readlink("/proc/self/exe", exe, sizeof exe - 1);
    int sv[2], k = 0;
    struct stand *st = l > 0 ? calloc(1, sizeof *st) : NULL;
    if (!st || socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv) < 0) { free(st); return NULL; }
    exe[l] = 0;
    for (int i = 0; i < n && i < 64; i++) k += snprintf(list + k, sizeof list - (size_t)k, "%s%llx", i ? "," : "", (unsigned long long)mods[i]);
    char *argv[] = { exe, "--stand-in", list, NULL };
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, sv[1], 0);  /* its standard input: the socket */
    int bad = posix_spawn(&st->pid, exe, &fa, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    close(sv[1]);
    st->fd = sv[0];
    if (bad) { close(st->fd); free(st); return NULL; }
    return st;
}

int stand_pictures(void) { return pictures; }
int stand_fd(const struct stand *st) { return st->fd; }

int stand_import(struct stand *st, int buf, uint32_t fourcc, int w, int h, int n, const int *fds, const uint32_t *strides, const uint32_t *offsets, uint64_t mod)
{
    struct ask a = { .op = STAND_IMPORT, .buf = buf, .w = w, .h = h, .n = n, .fourcc = fourcc, .mod = mod };
    memcpy(a.stride, strides, sizeof a.stride); memcpy(a.offset, offsets, sizeof a.offset);
    return put(st->fd, &a, sizeof a, fds, n, MSG_DONTWAIT);
}

static int ask(struct stand *st, int op, int buf, int w, int h, float sharp)
{
    struct ask a = { .op = op, .buf = buf, .w = w, .h = h, .sharp = sharp };
    return put(st->fd, &a, sizeof a, NULL, 0, MSG_DONTWAIT);
}

int stand_forget(struct stand *st, int buf) { return ask(st, STAND_FORGET, buf, 0, 0, 0); }
int stand_ready(struct stand *st, int buf, int ow, int oh, float sharp) { return ask(st, STAND_READY, buf, ow, oh, sharp); }
int stand_draw(struct stand *st, int buf, int ow, int oh, float sharp) { return ask(st, STAND_DRAW, buf, ow, oh, sharp); }
void stand_release(struct stand *st, int slot) { ask(st, STAND_RELEASE, slot, 0, 0, 0); }

int stand_take(struct stand *st, struct stand_picture *p)
{
    struct pollfd pf = { st->fd, POLLIN, 0 };
    int fds[4];
    if (poll(&pf, 1, 0) <= 0) return 0;
    int n = get(st->fd, p, sizeof *p, fds, MSG_DONTWAIT);
    if (n < 0) return -1;
    while (n > 1) close(fds[--n]);
    p->out.fd = n > 0 ? fds[0] : -1;
    pictures++;
    if (p->rc != 0 || (p->slot >= 0 && p->slot < SLOTS && (!p->fresh || p->out.fd >= 0))) return 1;
    if (p->out.fd >= 0) close(p->out.fd);
    return -1;
}

void stand_end(struct stand *st, int hung)
{
    if (!st) return;
    close(st->fd);  /* it ends itself then */
    if (hung) kill(st->pid, SIGKILL);
    for (int i = 0; i < GONE; i++) if (!gone[i]) { gone[i] = st->pid; break; }
    free(st);
}

void stand_reap(void) { for (int i = 0; i < GONE; i++) if (gone[i] > 0 && waitpid(gone[i], NULL, WNOHANG) != 0) gone[i] = 0; }

/* the other process */

static unsigned sent;  /* the slots whose buffer the shell has */

static void draw(struct sharpen *s, const struct ask *a, struct stand_picture *p)
{
    static int n;
    const char *f = getenv("APKLAYER_FILTER_STANDIN_FAIL"), *at = f ? strchr(f, '@') : NULL;
    int fence = -1, fresh = 0;
    if (at && ++n == atoi(at + 1)) { if (*f == 'd') _exit(1); for (;;) pause(); }
    p->rc = a->buf < 0 || a->buf >= BUFS || !s->in[a->buf].image ? -1 : sharpen_render_async(s, a->buf, a->w, a->h, a->sharp, &p->slot, &fresh, &fence);
    if (p->rc < 0) return;
    if (fence >= 0) {
        struct pollfd pf = { fence, POLLIN, 0 };
        while (poll(&pf, 1, -1) < 0 && errno == EINTR) {}  /* a hang: the shell ends this process */
        close(fence);
        sharpen_render_done(s);
    }
    if (fresh) sent &= ~(1u << p->slot);
    if (a->op == STAND_READY) { sharpen_slot_release(s, p->slot); p->slot = 0; return; }  /* drawn for the compiler, not to be shown */
    p->fresh = !(sent & 1u << p->slot);
    if (p->fresh && sharpen_slot_info(s, p->slot, &p->out) < 0) { sharpen_slot_release(s, p->slot); p->rc = -1; return; }
    sent |= 1u << p->slot;
}

int sharpen_stand_main(int argc, char **argv)
{
    uint64_t mods[64];
    int n = 0, fds[4], k;
    struct ask a;
    prctl(PR_SET_PDEATHSIG, SIGKILL);
    syscall(SYS_close_range, 3u, ~0u, 0u);  /* nothing of the shell's */
    if (argc != 3) return 2;
    for (char *e = argv[2], *end; *e && n < 64; e = *end ? end + 1 : end) mods[n++] = strtoull(e, &end, 16);
    struct sharpen *s = sharpen_open();
    if (!s) return 1;
    sharpen_plain(s);
    sharpen_accept(s, mods, n);
    while ((k = get(0, &a, sizeof a, fds, 0)) >= 0) {
        struct stand_picture p = { .rc = -1, .out.fd = -1 };
        if (a.op == STAND_IMPORT && k > 0 && k == a.n) sharpen_import(s, a.buf, a.fourcc, a.w, a.h, a.n, fds, a.stride, a.offset, a.mod);
        while (k > 0) close(fds[--k]);
        if (a.op == STAND_FORGET) sharpen_forget(s, a.buf);
        if (a.op == STAND_RELEASE) sharpen_slot_release(s, a.buf);
        if (a.op != STAND_READY && a.op != STAND_DRAW) continue;
        draw(s, &a, &p);
        int bad = put(0, &p, sizeof p, &p.out.fd, p.out.fd >= 0, 0);
        if (p.out.fd >= 0) close(p.out.fd);
        if (bad) break;
    }
    _exit(0);  /* sooner than the driver's own end */
}
