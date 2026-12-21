/* X CLIPBOARD <-> the nested compositor's selection (docs/X11.md). weston's x11 backend bridges nothing and has no data-control protocol, and only the client
 * with keyboard focus (this shell) sees the Wayland selection, so the bridge lives here: an X owner change (XFIXES) is read (text, text/html, image/png)
 * and published as our Wayland selection (clipboard_publish: the focused app gets it by the usual path); an app's copy makes us the X owner, served on request.
 * Only with APKLAYER_XCLIP=1 (cli/nested.cpp sets it for the nested route) and libxcb at build time. */
#include "shell.h"
#ifdef HAVE_XCB
#include <xcb/xcb.h>
#include <xcb/xfixes.h>

static xcb_connection_t *xc;
static xcb_window_t xwin;
static xcb_atom_t A_CLIP, A_TARGETS, A_UTF8, A_STRING, A_PLAIN, A_HTML, A_PNG, A_INCR, A_PROP;
static int xfixes_event, owned;
static uint32_t x_serial;
static struct client xclient = { .fd = -1 };  /* the "app" of a selection that came from X */

static xcb_atom_t atom(const char *name)
{
    xcb_intern_atom_reply_t *r = xcb_intern_atom_reply(xc, xcb_intern_atom(xc, 0, (uint16_t)strlen(name), name), NULL);
    xcb_atom_t a = r ? r->atom : XCB_ATOM_NONE;
    free(r);
    return a;
}

static xcb_generic_event_t *wait_event(int ms)
{
    for (;;) {
        xcb_generic_event_t *e = xcb_poll_for_event(xc);
        if (e) return e;
        struct pollfd p = { .fd = xcb_get_file_descriptor(xc), .events = POLLIN };
        if (xcb_connection_has_error(xc) || poll(&p, 1, ms) <= 0) return NULL;
    }
}

/* ---- serving: an X client asks for what the app copied ---- */
static void serve(xcb_selection_request_event_t *q)
{
    xcb_selection_notify_event_t n = { .response_type = XCB_SELECTION_NOTIFY, .time = q->time, .requestor = q->requestor, .selection = q->selection, .target = q->target,
                                       .property = XCB_ATOM_NONE };
    xcb_atom_t prop = q->property ? q->property : q->target;
    size_t len = 0;
    if (q->selection == A_CLIP && owned) {
        if (q->target == A_TARGETS) {
            xcb_atom_t t[8] = { A_TARGETS };
            uint32_t k = 1;
            if (clipboard_source_data("text/plain", &len)) { t[k++] = A_UTF8; t[k++] = A_STRING; t[k++] = A_PLAIN; }
            if (clipboard_source_data("text/html", &len)) t[k++] = A_HTML;
            if (clipboard_source_data("image/png", &len)) t[k++] = A_PNG;
            xcb_change_property(xc, XCB_PROP_MODE_REPLACE, q->requestor, prop, XCB_ATOM_ATOM, 32, k, t);
            n.property = prop;
        } else {
            const char *mime = q->target == A_UTF8 || q->target == A_STRING || q->target == A_PLAIN ? "text/plain" : q->target == A_HTML ? "text/html" :
                               q->target == A_PNG ? "image/png" : NULL;
            const char *d = mime ? clipboard_source_data(mime, &len) : NULL;
            /* shortcut: no INCR when serving, a clip over the server's request size is refused; upgrade when an app copies images that large */
            if (d && len < (size_t)xcb_get_maximum_request_length(xc) * 4 - 64) {
                xcb_change_property(xc, XCB_PROP_MODE_REPLACE, q->requestor, prop, q->target, 8, (uint32_t)len, d);
                n.property = prop;
            }
        }
    }
    char ev[32] = { 0 };  /* xcb_send_event copies 32 bytes */
    memcpy(ev, &n, sizeof n);
    xcb_send_event(xc, 0, q->requestor, XCB_EVENT_MASK_NO_EVENT, ev);
    xcb_flush(xc);
}

/* ---- reading: one target of the X owner, INCR included; NULL when refused, absent, over cap or too slow ---- */
static char *fetch(xcb_atom_t target, size_t cap, size_t *len)
{
    xcb_convert_selection(xc, xwin, A_CLIP, target, A_PROP, XCB_CURRENT_TIME);
    xcb_flush(xc);
    int ok = 0;
    for (xcb_generic_event_t *e; (e = wait_event(1000)); ) {
        int t = e->response_type & 0x7f;
        if (t == XCB_SELECTION_REQUEST) serve((xcb_selection_request_event_t *)e);
        if (t == XCB_SELECTION_NOTIFY) ok = ((xcb_selection_notify_event_t *)e)->property != XCB_ATOM_NONE;
        free(e);
        if (t == XCB_SELECTION_NOTIFY) break;
    }
    if (!ok) return NULL;
    xcb_get_property_reply_t *r = xcb_get_property_reply(xc, xcb_get_property(xc, 1, xwin, A_PROP, XCB_ATOM_ANY, 0, 0x1000000), NULL);
    if (!r) return NULL;
    char *out = NULL;
    size_t n = 0;
    if (r->type != A_INCR) {
        n = (size_t)xcb_get_property_value_length(r);
        if (n <= cap && (out = malloc(n + 1))) memcpy(out, xcb_get_property_value(r), n);
        free(r);
    } else {  /* the owner sends chunks, each announced by a PropertyNotify; an empty one ends it */
        free(r);
        for (xcb_generic_event_t *e; (e = wait_event(1000)); ) {
            xcb_property_notify_event_t *p = (xcb_property_notify_event_t *)e;
            int mine = (e->response_type & 0x7f) == XCB_PROPERTY_NOTIFY && p->atom == A_PROP && p->state == XCB_PROPERTY_NEW_VALUE;
            free(e);
            if (!mine) continue;
            r = xcb_get_property_reply(xc, xcb_get_property(xc, 1, xwin, A_PROP, XCB_ATOM_ANY, 0, 0x1000000), NULL);
            size_t k = r ? (size_t)xcb_get_property_value_length(r) : 0;
            char *bigger = r && k && n + k <= cap ? realloc(out, n + k + 1) : NULL;
            if (!r || (k && !bigger)) { free(r); free(out); out = NULL; break; }
            if (!k) { free(r); if (!out) out = malloc(1); break; }
            out = bigger;
            memcpy(out + n, xcb_get_property_value(r), k);
            n += k;
            free(r);
        }
    }
    if (out) { out[n] = 0; *len = n; }
    return out;
}

/* the X owner changed: its text, HTML and PNG become our Wayland selection */
static void pull(void)
{
    size_t tn = 0, hn = 0, in = 0, kn = 0;
    xcb_atom_t *t = (xcb_atom_t *)fetch(A_TARGETS, 4096, &kn);
    int utf8 = 0, str = 0, html = 0, png = 0;
    for (size_t i = 0; t && i < kn / 4; i++) { utf8 |= t[i] == A_UTF8; str |= t[i] == A_STRING; html |= t[i] == A_HTML; png |= t[i] == A_PNG; }
    free(t);
    char *text = utf8 || str ? fetch(utf8 ? A_UTF8 : A_STRING, CLIP_HTML_MAX, &tn) : NULL;
    char *h = html ? fetch(A_HTML, CLIP_HTML_MAX, &hn) : NULL;
    char *img = png ? fetch(A_PNG, CLIP_IMAGE_MAX, &in) : NULL;
    if (!tn) { free(text); text = NULL; }
    if (!hn) { free(h); h = NULL; }
    if (!in) { free(img); img = NULL; }
    if (!text && !h && !img) return;
    if (debug_input) fprintf(stderr, "[shell] X clipboard -> Wayland (%zu bytes text, %zu html, %zu image)\n", tn, hn, in);
    clipboard_publish(&xclient, text, tn, h, hn, img, in, "image/png", NULL, 0, NULL);
}

static void handle(xcb_generic_event_t *e)
{
    int t = e->response_type & 0x7f;
    if (t == XCB_SELECTION_REQUEST) serve((xcb_selection_request_event_t *)e);
    else if (t == XCB_SELECTION_CLEAR) owned = 0;
    else if (t == xfixes_event + XCB_XFIXES_SELECTION_NOTIFY) {
        xcb_xfixes_selection_notify_event_t *n = (xcb_xfixes_selection_notify_event_t *)e;
        if (n->selection == A_CLIP && n->owner != xwin && n->owner != XCB_WINDOW_NONE) { owned = 0; pull(); }
    }
}

void xclip_init(void)
{
    const char *on = getenv("APKLAYER_XCLIP");
    if (!on || strcmp(on, "1") || !getenv("DISPLAY")) return;
    xc = xcb_connect(NULL, NULL);
    const xcb_query_extension_reply_t *ext = xcb_connection_has_error(xc) ? NULL : xcb_get_extension_data(xc, &xcb_xfixes_id);
    if (!ext || !ext->present) { xcb_disconnect(xc); xc = NULL; return; }
    xcb_screen_t *s = xcb_setup_roots_iterator(xcb_get_setup(xc)).data;
    xwin = xcb_generate_id(xc);
    uint32_t mask = XCB_EVENT_MASK_PROPERTY_CHANGE;
    xcb_create_window(xc, XCB_COPY_FROM_PARENT, xwin, s->root, 0, 0, 1, 1, 0, XCB_WINDOW_CLASS_INPUT_ONLY, XCB_COPY_FROM_PARENT, XCB_CW_EVENT_MASK, &mask);
    xfixes_event = ext->first_event;
    free(xcb_xfixes_query_version_reply(xc, xcb_xfixes_query_version(xc, 5, 0), NULL));
    A_CLIP = atom("CLIPBOARD"); A_TARGETS = atom("TARGETS"); A_UTF8 = atom("UTF8_STRING"); A_STRING = XCB_ATOM_STRING; A_PLAIN = atom("text/plain");
    A_HTML = atom("text/html"); A_PNG = atom("image/png"); A_INCR = atom("INCR"); A_PROP = atom("APKLAYER_CLIP");
    xcb_xfixes_select_selection_input(xc, xwin, A_CLIP, XCB_XFIXES_SELECTION_EVENT_MASK_SET_SELECTION_OWNER);
    xcb_flush(xc);
    xcb_get_selection_owner_reply_t *o = xcb_get_selection_owner_reply(xc, xcb_get_selection_owner(xc, A_CLIP), NULL);
    if (o && o->owner) pull();  /* what is on the clipboard already */
    free(o);
}

int xclip_fd(void) { return xc ? xcb_get_file_descriptor(xc) : -1; }

void xclip_poll(void)
{
    if (!xc) return;
    for (xcb_generic_event_t *e; (e = xcb_poll_for_event(xc)); free(e)) handle(e);
    if (xcb_connection_has_error(xc)) { xcb_disconnect(xc); xc = NULL; }
}

/* a publish: an app's copy makes us the X owner (a selection read from X is not ours to claim) */
void xclip_own(struct client *c)
{
    if (!xc || c == &xclient) return;
    xcb_set_selection_owner(xc, xwin, A_CLIP, XCB_CURRENT_TIME);
    xcb_flush(xc);
    owned = 1;
}

/* a serial newer than the compositor's last selection serial: set_selection is refused with an older or equal one, and two copies without input between share one */
uint32_t xclip_serial(uint32_t input_serial)
{
    if (!xc) return input_serial;
    x_serial = input_serial > x_serial ? input_serial : x_serial + 1;
    return x_serial;
}
#else
void xclip_init(void) {}
int xclip_fd(void) { return -1; }
void xclip_poll(void) {}
void xclip_own(struct client *c) { (void)c; }
uint32_t xclip_serial(uint32_t input_serial) { return input_serial; }
#endif
