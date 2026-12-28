/* Clipboard: the Wayland selection (wl_data_device) <-> the app's ClipboardManager: text, HTML and one image. Text alone keeps the old messages
 * (MSG_CLIPBOARD 109 / MSG_CLIPBOARD_SET 5, < 60 KB inline); a selection with HTML or an image moves as ONE MSG_CLIPBOARD_RICH 130 /
 * MSG_CLIPBOARD_SET_RICH 60 whose HTML and image bytes are files (clipboard_rich.c). */
#include "shell.h"
#include <limits.h>

#define MAX_CLIP 60000 /* fits one shell message */

struct wl_data_device_manager *data_mgr;
uint32_t last_input_serial;     /* serial of the last key/button event, needed for set_selection */

static struct wl_data_device *data_dev;
static struct wl_data_offer *cur_offer;      /* current selection of another client, or NULL */
static struct wl_data_source *our_source;    /* our selection (the app copied something) */
/* what our selection offers; shared by the source and the transfers still writing it (refs), so no copy per paste */
struct source_clip { int refs; uint64_t sig; char *text, *html, *img, *uris, *files_dir; size_t tlen, hlen, ilen, ulen; char img_mime[64]; };
enum { ST_TEXT, ST_HTML, ST_IMAGE, ST_URIS, ST_END };
/* One incoming read at a time, one mime per stage: text (in memory), then HTML and the image (streamed into files of the clip directory). A selection
 * with only text is the old path: `rich` stays 0 and the stage after the text is the end. */
static struct {
    int fd, out, stage, rich, pid;
    struct wl_data_offer *offer;  /* being read: the selection's (cur_offer) or a drop's */
    int drop, id, x, y;           /* a drag and drop's drop, at x, y (the app's pixels) */
    char mime[64];                /* a drop's image type */
    struct client *target;
    size_t len, got;
    uint64_t h[4];           /* clip_fnv of text, html, image, uri-list */
    size_t n[4];             /* their sizes (html, image, uri-list: 0 when absent or over the cap) */
    char html[PATH_MAX], img[PATH_MAX], txt[PATH_MAX];  /* txt: a rich selection's text over MAX_CLIP spills into this file */
    int spill;               /* the text stage writes into txt */
    size_t ulen;
    char uris[CLIP_URIS_MAX + 1];
    char text[MAX_CLIP + 1];
} incoming = { .fd = -1, .out = -1 };
static void source_unref(struct source_clip *s);
static struct { int fd; struct source_clip *src; const char *data; size_t len, offset; } outgoing[CLIPBOARD_FDS - 1];

/* The drag over one of our windows, until it leaves or drops (then the offer is incoming.offer). shortcut: a source that never writes keeps selection
 * updates waiting until the next drag; a timeout if that is ever seen */
static struct { struct wl_data_offer *offer; struct window *w; int x, y, over; const char *mime; } drag;

struct offer_info { const char *text; char *html, *image; int uris; };  /* user data of every wl_data_offer: what it offers (the mime names to ask for) */

static void offer_mime(void *d, struct wl_data_offer *o, const char *mime)
{
    (void)o;
    struct offer_info *info = d;
    if (!strcmp(mime, "text/plain;charset=utf-8")) info->text = "text/plain;charset=utf-8";
    else if (!strcmp(mime, "UTF8_STRING")) { if (!info->text) info->text = "UTF8_STRING"; }
    else if (!strcmp(mime, "text/plain")) { if (!info->text) info->text = "text/plain"; }
    else if (!info->html && !strncmp(mime, "text/html", 9)) info->html = strdup(mime);
    else if (!strcmp(mime, "text/uri-list")) info->uris = 1;
    else if (!strncmp(mime, "image/", 6) && (!info->image || !strcmp(mime, "image/png"))) { free(info->image); info->image = strdup(mime); }  /* png preferred */
}
static void offer_free(struct wl_data_offer *o)
{
    struct offer_info *info = wl_data_offer_get_user_data(o);
    if (info) { free(info->html); free(info->image); free(info); }
}
/* version 3 offers also say which drag actions they allow and which was chosen: an event without a listener function aborts libwayland (KWin sends source_actions
 * for the clipboard selection too, klipper's: the shell died with the lock screen's unlock) */
static void offer_source_actions(void *d, struct wl_data_offer *o, uint32_t actions) { (void)d; (void)o; (void)actions; }
static void offer_action(void *d, struct wl_data_offer *o, uint32_t action) { (void)d; (void)o; (void)action; }
static const struct wl_data_offer_listener offer_listener = { .offer = offer_mime, .source_actions = offer_source_actions, .action = offer_action };

static void dd_data_offer(void *d, struct wl_data_device *dev, struct wl_data_offer *o)
{
    (void)d; (void)dev;
    struct offer_info *info = calloc(1, sizeof *info);
    wl_data_offer_add_listener(o, &offer_listener, info);
}

/* Selection reads and writes share the main event loop. Blocking here would
 * deadlock when the offered text is owned by another app in this same shell. */
static void drop_files(void)
{
    if (incoming.html[0]) unlink(incoming.html);
    if (incoming.img[0]) unlink(incoming.img);
    if (incoming.txt[0]) unlink(incoming.txt);
    incoming.html[0] = incoming.img[0] = incoming.txt[0] = 0;
}

static void end_drop(int done)
{
    if (!incoming.drop) return;
    if (done && wl_data_offer_get_version(incoming.offer) >= WL_DATA_OFFER_FINISH_SINCE_VERSION) wl_data_offer_finish(incoming.offer);
    offer_free(incoming.offer);
    wl_data_offer_destroy(incoming.offer);
    incoming.offer = NULL;
    incoming.drop = 0;
}

static void cancel_read(void) {
    end_drop(0);
    if (incoming.fd >= 0) { close(incoming.fd); drop_files(); }  /* cut short: the files it started are no use */
    if (incoming.out >= 0) close(incoming.out);
    incoming.fd = incoming.out = -1;
    incoming.target = NULL;
}

static void remember(struct client *c, const char *text, size_t len)
{
    free(c->last_clipboard);
    c->last_clipboard = malloc(len + 1);
    c->last_clipboard_len = len;
    if (c->last_clipboard) {
        memcpy(c->last_clipboard, text, len);
        c->last_clipboard[len] = 0;
    }
}

void clipboard_client_drop(struct client *c)
{
    if (incoming.target == c) cancel_read();
    if (drag.w && W_TARGET(drag.w) == c) drag.w = NULL;
    free(c->last_clipboard);
    c->last_clipboard = NULL;
}

/* Ask the offer for the first stage from `st` on that it has; 0 when none is left. */
static int start_stage(int st)
{
    struct offer_info *info = incoming.offer ? wl_data_offer_get_user_data(incoming.offer) : NULL;
    if (!info) return 0;
    for (; st < ST_END; st++) {
        const char *mime = st == ST_TEXT ? info->text : st == ST_HTML ? info->html : st == ST_IMAGE ? info->image :
                           info->uris ? "text/uri-list" : NULL;
        if (!mime) continue;
        if (st == ST_HTML || st == ST_IMAGE) {
            char *path = st == ST_HTML ? incoming.html : incoming.img;
            incoming.out = clip_new_file(st == ST_HTML ? ".html" : ".img", path, PATH_MAX);
            if (incoming.out < 0) { path[0] = 0; continue; }
        }
        int fds[2];
        if (pipe2(fds, O_CLOEXEC) < 0) continue;
        fcntl(fds[0], F_SETFL, fcntl(fds[0], F_GETFL) | O_NONBLOCK);
        incoming.fd = fds[0];
        incoming.stage = st;
        incoming.got = 0;
        if (st == ST_TEXT) { incoming.len = 0; incoming.spill = 0; }
        if (st == ST_URIS) incoming.ulen = 0;
        if (st == ST_IMAGE) snprintf(incoming.mime, sizeof incoming.mime, "%s", mime);
        wl_data_offer_receive(incoming.offer, mime, fds[1]);
        close(fds[1]);
        wl_display_flush(display);
        return 1;
    }
    return 0;
}

void clipboard_push(struct window *w)
{
    if (!w || incoming.drop) return;  /* a drop is being read: pushed after it */
    static char hub[MAX_CLIP];
    size_t hl = lomiri_clip_text(hub, sizeof hub);
    if (hl) {  /* copied in a Lomiri app: newer than any selection Mir still has */
        struct client *c = W_TARGET(w);
        cancel_read();
        if (c->fd >= 0 && (!c->last_clipboard || c->last_clipboard_len != hl || memcmp(c->last_clipboard, hub, hl))) {
            send_bytes(c, MSG_CLIPBOARD, hub, hl);
            remember(c, hub, hl);
            c->last_rich_sig = 0;
        }
        return;
    }
    if (!cur_offer) return;
    struct offer_info *info = wl_data_offer_get_user_data(cur_offer);
    if (!info || !(info->text || info->html || info->image || info->uris)) return;
    cancel_read();
    drop_files();  /* the previous selection's files, if the app did not take them */
    incoming.offer = cur_offer;
    incoming.target = W_TARGET(w);
    incoming.pid = incoming.target->pid;
    incoming.rich = info->html || info->image || info->uris;
    for (int i = 0; i < 4; i++) { incoming.h[i] = CLIP_FNV_INIT; incoming.n[i] = 0; }
    incoming.len = 0;
    if (!start_stage(ST_TEXT)) cancel_read();
}

void clipboard_pollfds(struct pollfd *p)
{
    p[0] = (struct pollfd){ .fd = incoming.fd, .events = POLLIN };
    for (int i = 0; i < CLIPBOARD_FDS - 1; i++)
        p[i + 1] = (struct pollfd){ .fd = outgoing[i].src ? outgoing[i].fd : -1, .events = POLLOUT };
}

/* the last stage is done: hand the selection to the app */
static void deliver(void)
{
    struct client *c = incoming.target;
    if (!c || c->fd < 0 || c->pid != incoming.pid) return;
    int drop = incoming.drop;
    if (!incoming.rich) {
        if (!c->last_clipboard || c->last_clipboard_len != incoming.len || memcmp(c->last_clipboard, incoming.text, incoming.len)) {
            send_bytes(c, MSG_CLIPBOARD, incoming.text, incoming.len);
            remember(c, incoming.text, incoming.len);
            c->last_rich_sig = 0;
        }
        return;
    }
    uint64_t sig = clip_sig(incoming.h, incoming.n);
    if ((!drop && sig == c->last_rich_sig) || (!incoming.n[0] && !incoming.n[1] && !incoming.n[2] && !incoming.n[3])) return;  /* an echo of the app's own copy, or nothing readable */
    char dir[PATH_MAX] = "";
    if (incoming.n[3] && !clip_copy_in(incoming.uris, incoming.ulen, dir, sizeof dir) && !incoming.n[0] && !incoming.n[1] && !incoming.n[2]) return;  /* no file readable */
    int spilled = incoming.spill && incoming.txt[0];
    size_t hl = incoming.n[1] ? strlen(incoming.html) : 0, il = incoming.n[2] ? strlen(incoming.img) : 0, tp = spilled ? strlen(incoming.txt) : 0, dl = strlen(dir);
    size_t inline_len = spilled ? 0 : incoming.len;
    const char *mime = incoming.n[2] ? incoming.mime : "";
    size_t mime_len = strlen(mime), head = drop ? 12 : 0, size = head + 4 + inline_len + hl + 1 + mime_len + 1 + il + 1 + tp + 1 + dl + 1;
    char *body = malloc(size), *at = body;
    if (!body) return;
    if (drop) {
        int32_t at_drop[3] = { incoming.id, incoming.x, incoming.y };
        memcpy(at, at_drop, 12); at += 12;
    }
    uint32_t tl = (uint32_t)inline_len;
    memcpy(at, &tl, 4); at += 4;
    memcpy(at, incoming.text, inline_len); at += inline_len;
    memcpy(at, incoming.n[1] ? incoming.html : "", hl + 1); at += hl + 1;
    memcpy(at, mime, mime_len + 1); at += mime_len + 1;
    memcpy(at, incoming.n[2] ? incoming.img : "", il + 1); at += il + 1;
    memcpy(at, spilled ? incoming.txt : "", tp + 1); at += tp + 1;
    memcpy(at, dir, dl + 1);
    send_bytes(c, drop ? MSG_DROP : MSG_CLIPBOARD_RICH, body, size);
    free(body);
    if (!drop) c->last_rich_sig = sig;
    if (!incoming.n[1]) incoming.html[0] = 0;  /* unlinked at the next push; an empty one was cut by its cap */
    if (!incoming.n[2]) incoming.img[0] = 0;
    incoming.txt[0] = 0;  /* the app takes a spilled text */
    if (drop) incoming.html[0] = incoming.img[0] = 0;
}

/* a stage is over (end of data, its cap, or an error): the next one, or the end */
static void stage_done(void)
{
    close(incoming.fd);
    incoming.fd = -1;
    if (incoming.out >= 0) { close(incoming.out); incoming.out = -1; }
    if (incoming.stage == ST_TEXT && !incoming.spill) {
        incoming.text[incoming.len] = 0;
        incoming.h[0] = clip_fnv(CLIP_FNV_INIT, incoming.text, incoming.len);
        incoming.n[0] = incoming.len;
    }
    if (incoming.stage == ST_URIS) {
        incoming.uris[incoming.ulen] = 0;
        incoming.h[3] = clip_fnv(CLIP_FNV_INIT, incoming.uris, incoming.ulen);
        incoming.n[3] = incoming.ulen;
    }
    if (start_stage(incoming.stage + 1)) return;
    int dropped = incoming.drop;
    deliver();
    end_drop(1);
    cancel_read();  /* fd is -1: the files stay for the app (or the next push) */
    if (dropped && keyboard_focus) clipboard_push(keyboard_focus);
}

static void stage_cap(void)  /* an HTML, image or spilled text over its cap: left out */
{
    char *path = incoming.stage == ST_HTML ? incoming.html : incoming.stage == ST_TEXT ? incoming.txt : incoming.img;
    unlink(path);
    path[0] = 0;
    incoming.n[incoming.stage] = 0;
    incoming.h[incoming.stage] = CLIP_FNV_INIT;
}

void clipboard_dispatch(struct pollfd *p)
{
    if (incoming.fd >= 0 && p[0].fd == incoming.fd && p[0].revents) {
        if (incoming.stage == ST_TEXT && incoming.spill) {  /* a rich selection's text past MAX_CLIP: into a file, up to CLIP_HTML_MAX */
            char buf[65536];
            ssize_t n = read(incoming.fd, buf, sizeof buf);
            if (n > 0) {
                incoming.got += (size_t)n;
                incoming.h[0] = clip_fnv(incoming.h[0], buf, (size_t)n);
                if (incoming.got > CLIP_HTML_MAX || write(incoming.out, buf, (size_t)n) != n) { stage_cap(); incoming.n[0] = 0; incoming.len = 0; stage_done(); }
                else incoming.n[0] = incoming.got;
            } else if (n == 0) stage_done();
            else if (errno != EAGAIN && errno != EINTR) cancel_read();
        } else if (incoming.stage == ST_TEXT) {
            ssize_t n = read(incoming.fd, incoming.text + incoming.len,
                             incoming.len < MAX_CLIP ? MAX_CLIP - incoming.len : 0);
            if (n > 0) incoming.len += (size_t)n;
            if (incoming.len == MAX_CLIP && incoming.rich && n > 0) {  /* more may follow: keep it all, in a file */
                incoming.out = clip_new_file(".txt", incoming.txt, PATH_MAX);
                if (incoming.out >= 0 && write(incoming.out, incoming.text, incoming.len) == (ssize_t)incoming.len) {
                    incoming.spill = 1;
                    incoming.got = incoming.len;
                    incoming.n[0] = incoming.len;
                    incoming.h[0] = clip_fnv(CLIP_FNV_INIT, incoming.text, incoming.len);
                } else stage_done();  /* no file: the old cut at MAX_CLIP */
            } else if (n == 0 || incoming.len == MAX_CLIP) stage_done();
            else if (n < 0 && errno != EAGAIN && errno != EINTR) cancel_read();
        } else if (incoming.stage == ST_URIS) {
            ssize_t n = read(incoming.fd, incoming.uris + incoming.ulen, CLIP_URIS_MAX - incoming.ulen);
            if (n > 0) incoming.ulen += (size_t)n;
            if (n == 0 || incoming.ulen == CLIP_URIS_MAX) stage_done();
            else if (n < 0 && errno != EAGAIN && errno != EINTR) cancel_read();
        } else {
            char buf[65536];
            size_t cap = incoming.stage == ST_HTML ? CLIP_HTML_MAX : CLIP_IMAGE_MAX;
            ssize_t n = read(incoming.fd, buf, sizeof buf);
            if (n > 0) {
                int s = incoming.stage;
                incoming.got += (size_t)n;
                incoming.h[s] = clip_fnv(incoming.h[s], buf, (size_t)n);
                if (incoming.got > cap) { stage_cap(); stage_done(); }  /* shortcut: a clip over the cap is dropped, not truncated */
                else if (write(incoming.out, buf, (size_t)n) != n) { stage_cap(); stage_done(); }  /* a local file: a short write is a full disk */
            } else if (n == 0) {
                if (!incoming.got) stage_cap();  /* the owner offered the type but gave nothing */
                else incoming.n[incoming.stage] = incoming.got;
                stage_done();
            } else if (errno != EAGAIN && errno != EINTR) cancel_read();
        }
    }
    for (int i = 0; i < CLIPBOARD_FDS - 1; i++) {
        if (!outgoing[i].src || p[i + 1].fd != outgoing[i].fd || !p[i + 1].revents) continue;
        ssize_t n = write(outgoing[i].fd, outgoing[i].data + outgoing[i].offset,
                          outgoing[i].len - outgoing[i].offset);
        if (n > 0) outgoing[i].offset += (size_t)n;
        if (outgoing[i].offset == outgoing[i].len ||
            (n < 0 && errno != EAGAIN && errno != EINTR)) {
            close(outgoing[i].fd);
            source_unref(outgoing[i].src);
            outgoing[i].src = NULL;
        }
    }
}

static void dd_selection(void *d, struct wl_data_device *dev, struct wl_data_offer *o)
{
    (void)d; (void)dev;
    if (o == cur_offer) return;
    if (!incoming.drop) cancel_read();
    if (cur_offer) {
        offer_free(cur_offer);
        wl_data_offer_destroy(cur_offer);
    }
    cur_offer = o;
    if (debug_input) fprintf(stderr, "[shell] clipboard selection %s\n", o ? "offered" : "cleared");
    if (o && keyboard_focus) clipboard_push(keyboard_focus);
}

static void drag_send(int over)  /* hover feedback: the app's DragEvent STARTED / LOCATION / ENDED while the pointer is over its window */
{
    if ((!over && !drag.over) || !drag.w || !drag.w->client) return;
    drag.over = over;
    char body[16 + 256];
    int32_t head[4] = { W_ID(drag.w), over, drag.x, drag.y };
    size_t n = strnlen(drag.mime ? drag.mime : "", sizeof body - 16);
    memcpy(body, head, 16);
    if (n) memcpy(body + 16, drag.mime, n);
    send_bytes(W_TARGET(drag.w), MSG_DRAG, body, 16 + n);
}
static void drag_over(wl_fixed_t x, wl_fixed_t y)  /* as send_input: the app's pixels */
{
    int a = wl_fixed_to_int(x), b = wl_fixed_to_int(y);
    window_to_app(drag.w, &a, &b);
    b = window_px(drag.w, b);
    a = window_px(drag.w, a);
    if (drag.over && a == drag.x && b == drag.y) return;
    drag.x = a;
    drag.y = b;
    drag_send(1);
}
static void drag_end(void)
{
    drag_send(0);
    if (drag.offer) { offer_free(drag.offer); wl_data_offer_destroy(drag.offer); }
    drag.offer = NULL;
}
static void dd_enter(void *d, struct wl_data_device *dev, uint32_t serial, struct wl_surface *s,
                     wl_fixed_t x, wl_fixed_t y, struct wl_data_offer *o)
{
    (void)d; (void)dev;
    drag_end();
    if (incoming.drop) cancel_read();  /* the last drop's source never finished writing */
    drag.offer = o;
    drag.over = 0;
    drag.w = s ? window_for_surface(s) : NULL;
    if (!o) return;
    struct offer_info *info = wl_data_offer_get_user_data(o);
    const char *mime = !info ? NULL : info->uris ? "text/uri-list" : info->image ? info->image : info->html ? info->html : info->text;
    if (!drag.w || !drag.w->client || drag.w->surface != s) mime = NULL;  /* not on a title bar or a navigation bar */
    wl_data_offer_accept(o, serial, mime);
    if (wl_data_offer_get_version(o) >= WL_DATA_OFFER_SET_ACTIONS_SINCE_VERSION) {  /* copy only: never a move, the source would delete the original */
        uint32_t act = mime ? WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY : WL_DATA_DEVICE_MANAGER_DND_ACTION_NONE;
        wl_data_offer_set_actions(o, act, act);
    }
    drag.mime = mime;
    if (!mime) drag.w = NULL;
    else drag_over(x, y);
    if (debug_input) fprintf(stderr, "[shell] dnd enter %s\n", mime ? mime : "refused");
}
static void dd_leave(void *d, struct wl_data_device *dev) { (void)d; (void)dev; drag_end(); }
static void dd_motion(void *d, struct wl_data_device *dev, uint32_t t, wl_fixed_t x, wl_fixed_t y)
{ (void)d; (void)dev; (void)t; if (drag.w) drag_over(x, y); }
static void dd_drop(void *d, struct wl_data_device *dev)
{
    (void)d; (void)dev;
    if (!drag.offer || !drag.w || !drag.w->client) return;  /* leave destroys the offer */
    drag_send(0);  /* the drop is its own sequence, sent once the data is read */
    cancel_read();
    drop_files();
    incoming.offer = drag.offer;
    drag.offer = NULL;  /* a leave after the drop must not destroy it */
    incoming.drop = incoming.rich = 1;
    incoming.id = W_ID(drag.w);
    incoming.x = drag.x;
    incoming.y = drag.y;
    incoming.target = W_TARGET(drag.w);
    incoming.pid = incoming.target->pid;
    for (int i = 0; i < 4; i++) { incoming.h[i] = CLIP_FNV_INIT; incoming.n[i] = 0; }
    incoming.len = 0;
    if (debug_input) fprintf(stderr, "[shell] dnd drop at %d,%d\n", drag.x, drag.y);
    if (!start_stage(ST_TEXT)) cancel_read();
}
static const struct wl_data_device_listener dd_listener = {
    .data_offer = dd_data_offer, .enter = dd_enter, .leave = dd_leave, .motion = dd_motion,
    .drop = dd_drop, .selection = dd_selection };

/* ---- our own selection ---- */

static void source_unref(struct source_clip *s)
{
    if (--s->refs > 0) return;
    free(s->text); free(s->html); free(s->img); free(s->uris);
    if (s->files_dir) { clip_rmdir(s->files_dir); free(s->files_dir); }
    free(s);
}

/* what a source offers under a mime name (NULL: nothing) */
static const char *source_data(struct source_clip *src, const char *mime, size_t *len)
{
    const char *data = NULL;
    if (!strncmp(mime, "text/plain", 10) || !strcmp(mime, "UTF8_STRING")) { data = src->text; *len = src->tlen; }
    else if (!strcmp(mime, "text/html")) { data = src->html; *len = src->hlen; }
    else if (src->uris && !strcmp(mime, "text/uri-list")) { data = src->uris; *len = src->ulen; }
    else if (src->img && !strcmp(mime, src->img_mime)) { data = src->img; *len = src->ilen; }
    return data && *len ? data : NULL;
}
static void src_target(void *d, struct wl_data_source *s, const char *m) { (void)d; (void)s; (void)m; }
static void src_send(void *d, struct wl_data_source *s, const char *mime, int32_t fd)
{
    (void)s;
    struct source_clip *src = d;
    size_t len = 0;
    const char *data = source_data(src, mime, &len);
    for (int i = 0; data && len && i < CLIPBOARD_FDS - 1; i++) {
        if (outgoing[i].src) continue;
        src->refs++;
        outgoing[i].src = src;
        outgoing[i].data = data;
        outgoing[i].len = len;
        outgoing[i].offset = 0;
        outgoing[i].fd = fd;
        fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
        return;
    }
    close(fd);
}
struct source_clip *clipboard_source_text(const char *text, size_t len)
{
    struct source_clip *s = calloc(1, sizeof *s);
    if (!s || !(s->text = strndup(text, len))) { free(s); return NULL; }
    s->refs = 1; s->tlen = strlen(s->text);
    return s;
}
void clipboard_source_send(struct source_clip *s, const char *mime, int32_t fd) { src_send(s, NULL, mime, fd); }
void clipboard_source_drop(struct source_clip *s) { source_unref(s); }
static void source_destroy(struct wl_data_source *s)
{
    source_unref(wl_data_source_get_user_data(s));
    wl_data_source_destroy(s);
}
static void src_cancelled(void *d, struct wl_data_source *s)
{
    (void)d;
    if (s == our_source) our_source = NULL;
    else dragicon_done();  /* a cancelled drag */
    source_destroy(s);
}
static void src_dnd_drop(void *d, struct wl_data_source *s) { (void)d; (void)s; }
static void src_dnd_finished(void *d, struct wl_data_source *s) { (void)d; dragicon_done(); source_destroy(s); }  /* drags only: a selection's source never gets it */
static void src_action(void *d, struct wl_data_source *s, uint32_t a) { (void)d; (void)s; (void)a; }
static const struct wl_data_source_listener src_listener = {
    .target = src_target, .send = src_send, .cancelled = src_cancelled,
    .dnd_drop_performed = src_dnd_drop, .dnd_finished = src_dnd_finished, .action = src_action };

static struct wl_surface *drag_from;  /* set while the publish below is a drag, not a copy */
void clipboard_drag_out(struct client *c, const uint8_t *p, size_t len)
{
    drag_from = pointer_drag_origin(c);
    if (drag_from) clipboard_set_rich(c, p, len);
    drag_from = NULL;
}

/* The app copied something: become the selection owner. Takes the buffers. */
void clipboard_publish(struct client *c, char *text, size_t tlen, char *html, size_t hlen, char *img, size_t ilen, const char *img_mime, char *uris, size_t ulen, const char *files_dir)
{
    uint64_t h[4] = { clip_fnv(CLIP_FNV_INIT, text, tlen), html ? clip_fnv(CLIP_FNV_INIT, html, hlen) : CLIP_FNV_INIT, img ? clip_fnv(CLIP_FNV_INIT, img, ilen) : CLIP_FNV_INIT,
                      uris ? clip_fnv(CLIP_FNV_INIT, uris, ulen) : CLIP_FNV_INIT };
    size_t n[4] = { tlen, html ? hlen : 0, img ? ilen : 0, uris ? ulen : 0 };
    uint64_t sig = clip_sig(h, n);
    struct source_clip *old = our_source ? wl_data_source_get_user_data(our_source) : NULL;
    struct source_clip *src = (data_dev && data_mgr && (tlen || html || img || uris)) ? calloc(1, sizeof *src) : NULL;
    if (drag_from) old = NULL;  /* a drag is no copy: the selection stays */
    else if (html || img || uris) c->last_rich_sig = sig;  /* suppress an echo to the source JVM only */
    else { c->last_rich_sig = 0; if (tlen) remember(c, text, tlen); }
    if (!drag_from) lomiri_clip_publish(text, tlen, html, n[1], img, n[2], img_mime);
    if (!src || (old && old->sig == sig)) {
        free(src); free(text); free(html); free(img); free(uris);
        if (files_dir) clip_rmdir(files_dir);
        return;
    }
    src->refs = 1; src->sig = sig;
    src->text = text; src->tlen = tlen; src->html = html; src->hlen = html ? hlen : 0; src->img = img; src->ilen = img ? ilen : 0;
    if (img) snprintf(src->img_mime, sizeof src->img_mime, "%s", img_mime);
    src->uris = uris; src->ulen = uris ? ulen : 0; src->files_dir = uris && files_dir ? strdup(files_dir) : NULL;
    struct wl_data_source *s = wl_data_device_manager_create_data_source(data_mgr);
    wl_data_source_add_listener(s, &src_listener, src);
    if (tlen) {
        wl_data_source_offer(s, "text/plain;charset=utf-8");
        wl_data_source_offer(s, "text/plain");
        wl_data_source_offer(s, "UTF8_STRING");
    }
    if (html) wl_data_source_offer(s, "text/html");
    if (img) wl_data_source_offer(s, src->img_mime);
    if (uris) wl_data_source_offer(s, "text/uri-list");
    if (drag_from) {  /* destroyed when the compositor says finished or cancelled */
        if (wl_data_source_get_version(s) >= WL_DATA_SOURCE_SET_ACTIONS_SINCE_VERSION) wl_data_source_set_actions(s, WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY);
        int scale = pointer_drag_scale();
        wl_data_device_start_drag(data_dev, s, drag_from, dragicon_surface(), last_input_serial);
        dragicon_show(scale);
        pointer_drag_taken();
        if (debug_input) fprintf(stderr, "[shell] drag from app (%zu bytes text)\n", tlen);
        return;
    }
    wl_data_device_set_selection(data_dev, s, last_input_serial);
    if (our_source) source_destroy(our_source);
    our_source = s;
    if (debug_input) fprintf(stderr, "[shell] clipboard set from app (%zu bytes text, %zu html, %zu image)\n", tlen, src->hlen, src->ilen);
}

void clipboard_set(struct client *c, const char *text, size_t len)
{
    char *copy = len ? malloc(len + 1) : NULL;
    if (!copy) return;
    memcpy(copy, text, len);
    copy[len] = 0;
    clipboard_publish(c, copy, len, NULL, 0, NULL, 0, NULL, NULL, 0, NULL);
}

/* Called once the seat and the data-device manager are bound. */
void clipboard_init(void)
{
    if (data_dev || !data_mgr || !seat) return;
    data_dev = wl_data_device_manager_get_data_device(data_mgr, seat);
    wl_data_device_add_listener(data_dev, &dd_listener, NULL);
}
