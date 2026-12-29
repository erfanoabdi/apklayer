/* apklayer-shell entry point: Wayland connection, listening socket, event loop. */
#include "shell.h"
#include "appinfo.h"

/* state shared between the modules (declared in shell.h) */
struct wl_display *display;
struct wl_compositor *compositor;
struct wl_subcompositor *subcompositor;
struct client clients[MAX_CLIENTS];
struct wp_cursor_shape_manager_v1 *cursor_mgr;
struct wl_shm *shm;
struct xdg_wm_base *wm_base;
struct wl_seat *seat;
int output_refresh_mhz = 60000;
int output_mode_w, output_mode_h;  /* logical size of the largest output, 0 until known */
int output_scale = 100;            /* percent: 100 = 1x, 200 = 2x (P2 HiDPI) */
struct window windows[MAX_WINDOWS];
struct window *pointer_focus, *keyboard_focus;
int debug_input;               /* APKLAYER_DEBUG_INPUT=1: log focus changes and key codes */
int repeat_rate = 25, repeat_delay = 400;   /* keys/s, ms (wl_keyboard.repeat_info) */
int repeat_key = -1;                        /* evdev code of the held repeating key */
long long repeat_next_ms;

static int listen_socket(const char *path)
{
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct sockaddr_un addr = { .sun_family = AF_UNIX };
    if (strlen(path) >= sizeof addr.sun_path) {
        fprintf(stderr, "[shell] socket path too long: %s\n", path);
        exit(1);
    }
    strcpy(addr.sun_path, path);
    unlink(path);
    if (fd < 0 || bind(fd, (struct sockaddr *)&addr, sizeof addr) < 0 || listen(fd, 8) < 0) {
        fprintf(stderr, "[shell] cannot listen on %s: %s\n", path, strerror(errno));
        exit(1);
    }
    chmod(path, 0666);  /* sandboxed apps (their own uids) connect too: the runtime directory (0700) is the gate, as for Wayland's socket */
    return fd;
}

int main(int argc, char **argv)
{
#ifdef HAVE_SHARPEN
    if (argc > 1 && !strcmp(argv[1], "--stand-in")) return sharpen_stand_main(argc, argv);  /* another process of the render filter (sharpen_stand.c) */
#endif
    int query_gpu = argc == 2 && !strcmp(argv[1], "--compositor-gpu");  /* print the compositor's GPU and exit (cli/gpus.cpp) */
    /* print its 8888 modifiers instead and exit (cli/gpus.cpp): asked by an environment variable on --compositor-gpu, so that a shell without this
     * query answers with its GPU and exits too (an unknown argument would start it in full, and the CLI would wait for it for ever) */
    const char *qenv = getenv("APKLAYER_SHELL_QUERY");
    int query_mods = query_gpu && qenv && !strcmp(qenv, "modifiers");
    int query_display = argc == 2 && !strcmp(argv[1], "--display-info");  /* print the density and style apps get, and exit (cli/stack.cpp) */
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (!rt) { fprintf(stderr, "[shell] XDG_RUNTIME_DIR is not set\n"); return 1; }
    char dir[512], path[600];
    snprintf(dir, sizeof dir, "%s/apklayer", rt);
    mkdir(dir, 0700);
    snprintf(path, sizeof path, "%s/shell.sock", dir);
    const char *own = getenv("APKLAYER_SHELL");  /* a Lomiri drawer launch's own shell (cli/halium.cpp startLomiriAppShell) */
    if (own && *own) snprintf(path, sizeof path, "%s", own);

    signal(SIGPIPE, SIG_IGN);
    const char *dbg = getenv("APKLAYER_DEBUG_INPUT");
    debug_input = dbg && !strcmp(dbg, "1");
    for (int i = 0; i < MAX_CLIENTS; i++) clients[i].fd = -1;  /* before any Wayland event: the clipboard writes to every client with fd >= 0 (0 is stdin) */
    display = wl_display_connect(NULL);
    if (!display) { fprintf(stderr, "[shell] no Wayland compositor\n"); return 1; }
    struct wl_registry *reg = wl_display_get_registry(display);
    wl_registry_add_listener(reg, &registry_listener, NULL);
    wl_display_roundtrip(display);
    wl_display_roundtrip(display); /* bound wl_output objects deliver their initial mode/scale, the dmabuf feedback its events */
    if (query_mods) return print_compositor_modifiers();
    if (query_gpu) return print_compositor_gpu();
    if (query_display) return print_display_info();
    decor_setup(compositor, subcompositor, shm, viewporter);
    navbar_setup(compositor, subcompositor, shm, viewporter);
    /* Lipstick (Sailfish 5.2 adds xdg_wm_base): its screen turns follow the window only through the wl_shell route (wlshell.c) */
    if (wl_shell_global && qt_surface_ext) wm_base = NULL;
    if (!compositor || !shm || (!wm_base && !wl_shell_global)) { fprintf(stderr, "[shell] missing Wayland globals\n"); return 1; }

    clipboard_init();
    primary_init();
    gamepad_init();
    int lfd = listen_socket(path);
    fprintf(stderr, "[shell] listening on %s\n", path);
    const char *ready = getenv("APKLAYER_SHELL_READY_FD");  /* the launcher (cli ensureShell) waits on this pipe: clients may connect now */
    if (ready) {
        int rfd = atoi(ready);
        if (write(rfd, "1", 1) < 0) fprintf(stderr, "[shell] readiness pipe: %s\n", strerror(errno));
        close(rfd);
        unsetenv("APKLAYER_SHELL_READY_FD");
    }

    for (;;) {
        struct pollfd pfd[5 + CLIPBOARD_FDS + MALIIT_FDS + GAMEPAD_FDS + MAX_CLIENTS];
        struct client *who[5 + CLIPBOARD_FDS + MALIIT_FDS + GAMEPAD_FDS + MAX_CLIENTS];
        int n = 0;
        while (wl_display_prepare_read(display) != 0) wl_display_dispatch_pending(display);
        wl_display_flush(display);
        pfd[n++] = (struct pollfd){ .fd = wl_display_get_fd(display), .events = POLLIN };
        pfd[n++] = (struct pollfd){ .fd = lfd, .events = POLLIN };
        clipboard_pollfds(pfd + n);
        n += CLIPBOARD_FDS;
        primary_pollfd(pfd + n++);
        int timeout = maliit_pollfds(pfd + n);
        n += MALIIT_FDS;
        gamepad_pollfds(pfd + n);
        n += GAMEPAD_FDS;
        { int wfd = sharpen_win_fd(); if (wfd >= 0) pfd[n++] = (struct pollfd){ .fd = wfd, .events = POLLIN }; }  /* the render filter's job is done (drained by sharpen_win_poll) */
        int cbase = n;
        for (int i = 0; i < MAX_CLIENTS; i++) {
            if (clients[i].fd < 0) continue;
            who[n] = &clients[i];
            pfd[n++] = (struct pollfd){ .fd = clients[i].fd, .events = (short)(POLLIN | (clients[i].pend_len ? POLLOUT : 0)) };
        }
        { int st = sharpen_win_timeout(); if (st >= 0 && (timeout < 0 || st < timeout)) timeout = st; }  /* the render filter's helper */
        { int vt = vsync_timeout(); if (vt >= 0 && (timeout < 0 || vt < timeout)) timeout = vt; }  /* requests the compositor does not answer */
        { int pt = pointer_motion_timeout(); if (pt >= 0 && (timeout < 0 || pt < timeout)) timeout = pt; }  /* a coalesced pointer motion waits for the frame's end */
        { int nt = wlegl_nudge_timeout(); if (nt >= 0 && (timeout < 0 || nt < timeout)) timeout = nt; }
        { int kt = keymap_timeout(); if (kt >= 0 && (timeout < 0 || kt < timeout)) timeout = kt; }  /* timed fingers of the key mapping */
        if (repeat_key >= 0) {
            long long wait = repeat_next_ms - now_ms();
            if (timeout < 0 || wait < timeout) timeout = wait > 0 ? (int)wait : 0;
        }
        perf_turn_end();
        if (poll(pfd, (nfds_t)n, timeout) < 0 && errno != EINTR) { wl_display_cancel_read(display); break; }
        perf_turn_begin();

        if (pfd[0].revents & POLLIN) {
            if (wl_display_read_events(display) < 0) break;
        } else {
            wl_display_cancel_read(display);
        }
        wl_display_dispatch_pending(display);
        sharpen_win_poll();
        pointer_motion_due();
        keymap_tick();
        vsync_due();
        wlegl_nudge_due();
        clipboard_dispatch(pfd + 2);
        primary_dispatch(pfd + 2 + CLIPBOARD_FDS);
        maliit_dispatch(pfd + 3 + CLIPBOARD_FDS);
        gamepad_dispatch(pfd + 3 + CLIPBOARD_FDS + MALIIT_FDS);
        if (repeat_key >= 0 && now_ms() >= repeat_next_ms) {
            key_event((uint32_t)repeat_key, 1);
            repeat_next_ms += 1000 / repeat_rate;
        }

        if (pfd[1].revents & POLLIN) {
            int cfd = accept4(lfd, NULL, NULL, SOCK_CLOEXEC);
            struct client *c = NULL;
            for (int i = 0; i < MAX_CLIENTS && !c; i++)
                if (clients[i].fd < 0) c = &clients[i];
            if (c && cfd >= 0) { memset(c, 0, sizeof *c); c->fd = cfd; c->foreign = appinfo_peer_foreign(cfd); }
            else if (cfd >= 0) close(cfd);
        }
        for (int i = cbase; i < n; i++) {
            if (who[i]->fd >= 0 && (pfd[i].revents & POLLOUT)) client_flush(who[i]);
            if (who[i]->fd >= 0 && (pfd[i].revents & (POLLIN | POLLHUP | POLLERR))) client_read(who[i]);
        }
    }
    fprintf(stderr, "[shell] Wayland connection lost\n");
    fflush(NULL);
    _exit(1);  /* no exit handlers: the GL driver's crashed beside a filter being prepared on its thread */
}

