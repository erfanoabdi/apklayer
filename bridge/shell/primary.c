/* The primary selection (zwp_primary_selection_v1, X11's PRIMARY through 12to11): text only. The app's text selection becomes it (MSG_PRIMARY_SET 63);
 * a middle click reads it and sends it to the app under the pointer (MSG_PRIMARY_PASTE 133), which inserts it there (HostPrimary). */
#include "shell.h"
#include "primary-selection-unstable-v1-client-protocol.h"

#define MAX_PRIMARY 60000  /* fits one shell message */

struct zwp_primary_selection_device_manager_v1 *primary_mgr;
static struct zwp_primary_selection_device_v1 *device;
static struct zwp_primary_selection_offer_v1 *current;  /* the selection (our own too), or NULL */
static struct zwp_primary_selection_source_v1 *ours;
static struct { int fd, pid, id, x, y; struct client *c; size_t len; char text[12 + MAX_PRIMARY]; } in = { .fd = -1 };

static void offer_mime(void *d, struct zwp_primary_selection_offer_v1 *o, const char *mime)
{
    const char **best = d;
    (void)o;
    if (!strcmp(mime, "text/plain;charset=utf-8")) *best = "text/plain;charset=utf-8";
    else if (!*best && !strcmp(mime, "UTF8_STRING")) *best = "UTF8_STRING";
    else if (!*best && !strcmp(mime, "text/plain")) *best = "text/plain";
}
static const struct zwp_primary_selection_offer_v1_listener offer_listener = { .offer = offer_mime };

static void data_offer(void *d, struct zwp_primary_selection_device_v1 *dev, struct zwp_primary_selection_offer_v1 *o)
{
    (void)d; (void)dev;
    zwp_primary_selection_offer_v1_add_listener(o, &offer_listener, calloc(1, sizeof(const char *)));
}
static void selection(void *d, struct zwp_primary_selection_device_v1 *dev, struct zwp_primary_selection_offer_v1 *o)
{
    (void)d; (void)dev;
    if (o == current) return;
    if (current) {
        free(zwp_primary_selection_offer_v1_get_user_data(current));
        zwp_primary_selection_offer_v1_destroy(current);
    }
    current = o;
}
static const struct zwp_primary_selection_device_v1_listener device_listener = { .data_offer = data_offer, .selection = selection };

void primary_init(void)
{
    if (device || !primary_mgr || !seat) return;
    device = zwp_primary_selection_device_manager_v1_get_device(primary_mgr, seat);
    zwp_primary_selection_device_v1_add_listener(device, &device_listener, NULL);
}

static void source_send(void *d, struct zwp_primary_selection_source_v1 *s, const char *mime, int32_t fd)
{
    (void)s;
    clipboard_source_send(d, mime, fd);  /* the clipboard's outgoing queue */
}
static void source_cancelled(void *d, struct zwp_primary_selection_source_v1 *s)
{
    if (s == ours) ours = NULL;
    zwp_primary_selection_source_v1_destroy(s);
    clipboard_source_drop(d);
}
static const struct zwp_primary_selection_source_v1_listener source_listener = { .send = source_send, .cancelled = source_cancelled };

void primary_set(struct client *c, const char *text, size_t len)
{
    if (!device || !len || len > MAX_PRIMARY || !keyboard_focus || W_TARGET(keyboard_focus) != c) return;  /* only the focused app's selection */
    struct source_clip *src = clipboard_source_text(text, len);
    if (!src) return;
    struct zwp_primary_selection_source_v1 *s = zwp_primary_selection_device_manager_v1_create_source(primary_mgr);
    zwp_primary_selection_source_v1_add_listener(s, &source_listener, src);
    zwp_primary_selection_source_v1_offer(s, "text/plain;charset=utf-8");
    zwp_primary_selection_source_v1_offer(s, "text/plain");
    zwp_primary_selection_source_v1_offer(s, "UTF8_STRING");
    zwp_primary_selection_device_v1_set_selection(device, s, last_input_serial);
    ours = s;  /* the replaced source gets `cancelled` */
}

static void stop_read(void)
{
    if (in.fd >= 0) close(in.fd);
    in.fd = -1;
    in.c = NULL;
}

void primary_client_drop(struct client *c)
{
    if (in.c == c) stop_read();
}

/* A middle press on w at (x, y): ask the selection for its text, sent once it is read (it may be this shell's own app's). */
void primary_paste(struct window *w, int x, int y)
{
    const char **mime = current ? zwp_primary_selection_offer_v1_get_user_data(current) : NULL;
    int fds[2];
    if (!w->client || !mime || !*mime || pipe2(fds, O_CLOEXEC) < 0) return;
    stop_read();
    fcntl(fds[0], F_SETFL, fcntl(fds[0], F_GETFL) | O_NONBLOCK);
    zwp_primary_selection_offer_v1_receive(current, *mime, fds[1]);
    close(fds[1]);
    wl_display_flush(display);
    window_to_app(w, &x, &y);
    in.fd = fds[0];
    in.c = W_TARGET(w);
    in.pid = in.c->pid;
    in.id = W_ID(w);
    in.x = window_px(w, x);
    in.y = window_px(w, y);
    in.len = 0;
}

void primary_pollfd(struct pollfd *p)
{
    *p = (struct pollfd){ .fd = in.fd, .events = POLLIN };
}

void primary_dispatch(struct pollfd *p)
{
    if (in.fd < 0 || p->fd != in.fd || !p->revents) return;
    ssize_t n = read(in.fd, in.text + 12 + in.len, MAX_PRIMARY - in.len);
    if (n > 0 && (in.len += (size_t)n) < MAX_PRIMARY) return;
    if (n < 0 && (errno == EAGAIN || errno == EINTR)) return;
    if (n >= 0 && in.len && in.c->fd >= 0 && in.c->pid == in.pid) {  /* a longer text is cut */
        int32_t head[3] = { in.id, in.x, in.y };
        memcpy(in.text, head, 12);
        send_bytes(in.c, MSG_PRIMARY_PASTE, in.text, 12 + in.len);
    }
    stop_read();
}
