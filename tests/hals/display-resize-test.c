/* The display HAL's buffer indices over a size change: the shell forgets every other buffer when one of a new size arrives (bridge/shell/dmabuf.c), so a
 * size that comes back must send its old buffers' fds again. A socket of our own stands in for the shell; no GPU and no compositor. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <fcntl.h>
#include "apklayer/display.h"

#define MSG_DMABUF_FRAME 8

static int srv, conn, fails;

/* the fds the next frame announces and carries (they must agree), -1: none came */
static int frame_fds(void)
{
    for (;;) {
        uint32_t head[2];
        int32_t body[256];
        char control[CMSG_SPACE(sizeof(int) * 8)];
        struct iovec iov = { head, sizeof head };
        struct msghdr mh = { .msg_iov = &iov, .msg_iovlen = 1, .msg_control = control, .msg_controllen = sizeof control };
        if (recvmsg(conn, &mh, MSG_WAITALL) != sizeof head || head[1] > sizeof body) return -1;
        if (head[1] && recv(conn, body, head[1], MSG_WAITALL) != (ssize_t)head[1]) return -1;
        int n = 0;
        struct cmsghdr *cm = CMSG_FIRSTHDR(&mh);
        if (cm) {
            n = (int)((cm->cmsg_len - CMSG_LEN(0)) / sizeof(int));
            for (int i = 0; i < n; i++) { int fd; memcpy(&fd, CMSG_DATA(cm) + (size_t)i * sizeof fd, sizeof fd); close(fd); }
        }
        if (head[0] != MSG_DMABUF_FRAME) continue;
        return n == body[5] ? n : -1;
    }
}

static void show(struct apklayer_display *d, int slot, uint32_t w, uint32_t h, int want, const char *what)
{
    struct apklayer_gfx_buffer b = { .width = w, .height = h, .num_planes = 1, .fd = { open("/dev/null", O_RDONLY | O_CLOEXEC) }, .stride = { w * 4 } };
    int r = apklayer_display_present(d, slot, &b, NULL), got = r ? -1 : frame_fds();
    close(b.fd[0]);
    printf("%s %s: slot %d %ux%u, %d fds (want %d)\n", got == want ? "OK  " : "FAIL", what, slot, w, h, got, want);
    fails += got != want;
}

int main(void)
{
    char dir[] = "/tmp/apklayer-display-XXXXXX", path[64];
    if (!mkdtemp(dir)) return 1;
    snprintf(path, sizeof path, "%s/s", dir);
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    snprintf(a.sun_path, sizeof a.sun_path, "%s", path);
    srv = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (bind(srv, (struct sockaddr *)&a, sizeof a) || listen(srv, 1)) return 1;
    setenv("APKLAYER_SHELL", path, 1);
    struct apklayer_display *d = apklayer_display_open("resize.test", 640, 400, NULL);
    conn = d ? accept(srv, NULL, NULL) : -1;
    unlink(path); rmdir(dir);
    if (conn < 0) { puts("FAIL no connection"); return 1; }
    show(d, 0, 640, 400, 1, "a new buffer");
    show(d, 1, 640, 400, 1, "a new buffer");
    show(d, 0, 640, 400, 0, "the same again");
    show(d, 2, 800, 500, 1, "a new size");
    show(d, 1, 640, 400, 1, "the size before, an old buffer");
    show(d, 0, 640, 400, 1, "the size before, another old buffer");
    show(d, 1, 640, 400, 0, "known again");
    show(d, 2, 800, 500, 1, "and the other size");
    close(conn);
    apklayer_display_close(d);
    puts(fails ? "FAIL" : "PASS");
    return fails != 0;
}
