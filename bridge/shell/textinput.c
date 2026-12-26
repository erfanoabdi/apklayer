/* Input method (zwp_text_input_v3): preedit/commit text from the compositor's IME to the focused app. Compositors without it (Lipstick,
 * Lomiri) show their on-screen keyboard through Maliit's D-Bus (maliit.c), which delivers through text_input_send. */
#include "shell.h"
#include <gio/gio.h>
#include "text-input-v3-client-protocol.h"
#include "utf16.h"

struct zwp_text_input_manager_v3 *text_mgr;

static struct zwp_text_input_v3 *text_input;
static struct window *entered_window;
static struct window *ime_window;           /* window whose field has the IME enabled */
static char *pending_commit, *pending_preedit;
static int pending_before, pending_after;
static uint32_t ti_serial;                  /* number of commit requests we made */

static void apply_enabled(void);
static void ti_enter(void *d, struct zwp_text_input_v3 *t, struct wl_surface *s)
{
    (void)d; (void)t;
    entered_window = window_for_surface(s);
    apply_enabled();
}
static void ti_leave(void *d, struct zwp_text_input_v3 *t, struct wl_surface *s)
{
    (void)d; (void)t; (void)s;
    entered_window = ime_window = NULL;
}
static void ti_preedit(void *d, struct zwp_text_input_v3 *t, const char *text, int32_t b, int32_t e)
{
    (void)d; (void)t; (void)b; (void)e;
    free(pending_preedit);
    pending_preedit = text ? strdup(text) : NULL;
}
static void ti_commit(void *d, struct zwp_text_input_v3 *t, const char *text)
{
    (void)d; (void)t;
    free(pending_commit);
    pending_commit = text ? strdup(text) : NULL;
}
static void ti_delete(void *d, struct zwp_text_input_v3 *t, uint32_t before, uint32_t after)
{ (void)d; (void)t; pending_before = (int)before; pending_after = (int)after; }

/* One IME message to w. Payload: {i32 id, i32 delete_before, i32 delete_after} utf8 commit "\0" utf8 preedit */
void text_input_send(struct window *w, int before, int after, const char *commit, const char *preedit)
{
    const char *c = commit ? commit : "", *p = preedit ? preedit : "";
    size_t cl = strlen(c), pl = strlen(p), n = 12 + cl + 1 + pl;
    if (n >= 60000) return;
    char *buf = malloc(n);
    int32_t head[3] = { W_ID(w), before, after };
    memcpy(buf, head, 12);
    memcpy(buf + 12, c, cl + 1);
    memcpy(buf + 12 + cl + 1, p, pl);
    send_bytes(W_TARGET(w), MSG_IME, buf, n);
    free(buf);
}

/* All pending changes arrive together: forward them as one IME message. */
static void ti_done(void *d, struct zwp_text_input_v3 *t, uint32_t serial)
{
    (void)d; (void)t; (void)serial;
    /* delete_surrounding_text counts UTF-8 bytes around the cursor, the host's InputConnection UTF-16 units (Cyrillic, Arabic: 2 bytes, 1 unit) */
    int before = pending_before, after = pending_after;
    const char *sur_text = ime_window ? ime_window->sur_text : NULL;
    if (sur_text) {
        size_t len = strlen(sur_text), c = ime_window->sur_cursor < len ? ime_window->sur_cursor : len;
        size_t from = (size_t)before < c ? c - (size_t)before : 0, to = c + (size_t)after < len ? c + (size_t)after : len;
        before = utf8_units(sur_text, from, c);
        after = utf8_units(sur_text, c, to);
    }
    if (ime_window) text_input_send(ime_window, before, after, pending_commit, pending_preedit);
    free(pending_commit); free(pending_preedit);
    pending_commit = pending_preedit = NULL;
    pending_before = pending_after = 0;
}
static const struct zwp_text_input_v3_listener ti_listener = {
    .enter = ti_enter, .leave = ti_leave, .preedit_string = ti_preedit, .commit_string = ti_commit,
    .delete_surrounding_text = ti_delete, .done = ti_done };

/* No enter key hint: text-input-v3 (content_type) has only hint and purpose; the Enter key's label or icon is the on-screen keyboard's own (GNOME's
 * OSK derives it from purpose and hints). What the protocol can say of the EditorInfo's imeOptions action: MULTILINE (Enter is a newline) only where
 * Enter does not run the action, so a keyboard shows its action/send key for a single-line or an action field. The action's words reach only Maliit
 * (maliit.c actionKey). */
/* Android's EditorInfo.inputType (class, variation, flags: android.text.InputType) as text-input-v3's content hint and purpose. */
void text_input_kind(const struct window *w, uint32_t *hint, uint32_t *purpose)
{
    int t = w->input_type, cls = t & 0xf, var = t & 0xff0;
    int password = cls == 1 && (var == 0x80 || var == 0x90 || var == 0xe0);  /* TYPE_TEXT_VARIATION_(VISIBLE_,WEB_)PASSWORD */
    *hint = 0;
    *purpose = ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_NORMAL;
    if (cls == 0) *purpose = ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_TERMINAL;  /* TYPE_NULL: a raw key editor */
    else if (cls == 2) *purpose = var == 0x10 ? ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_PIN : t & 0x3000 ? ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_NUMBER
                                                                                        : ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_DIGITS;
    else if (cls == 3) *purpose = ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_PHONE;
    else if (cls == 4) *purpose = var == 0x10 ? ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_DATE : var == 0x20 ? ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_TIME
                                                                                       : ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_DATETIME;
    else if (password) {
        *purpose = ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_PASSWORD;
        *hint = ZWP_TEXT_INPUT_V3_CONTENT_HINT_SENSITIVE_DATA | (var == 0x90 ? 0 : ZWP_TEXT_INPUT_V3_CONTENT_HINT_HIDDEN_TEXT);
    } else {
        if (var == 0x20 || var == 0xd0) *purpose = ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_EMAIL;
        else if (var == 0x10) *purpose = ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_URL;
        else if (var == 0x60) *purpose = ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_NAME;
        if (!(t & 0x80000)) *hint |= ZWP_TEXT_INPUT_V3_CONTENT_HINT_COMPLETION | ZWP_TEXT_INPUT_V3_CONTENT_HINT_SPELLCHECK;  /* no NO_SUGGESTIONS */
        if (t & 0x1000) *hint |= ZWP_TEXT_INPUT_V3_CONTENT_HINT_UPPERCASE;  /* CAP_CHARACTERS */
        else if (t & 0x2000) *hint |= ZWP_TEXT_INPUT_V3_CONTENT_HINT_TITLECASE;  /* CAP_WORDS */
        else if (t & 0x4000) *hint |= ZWP_TEXT_INPUT_V3_CONTENT_HINT_AUTO_CAPITALIZATION;  /* CAP_SENTENCES */
        int action = w->ime_options & 0xff;
        if (t & 0x20000 && (w->ime_options & 0x40000000 || action <= 1)) *hint |= ZWP_TEXT_INPUT_V3_CONTENT_HINT_MULTILINE;  /* IME_FLAG_NO_ENTER_ACTION, or no action */
    }
}

/* The cursor rectangle in the surface's logical coordinates (the title bar is a subsurface above it): window_px backwards. */
static void cursor_rectangle(const struct window *w)
{
    if (w->cur_bottom <= w->cur_top || w->w <= 0 || w->shown_lw <= 0) return;
    int x = (int)((long)w->cur_x * w->shown_lw / w->w), y = (int)((long)w->cur_top * w->shown_lw / w->w);
    int h = (int)((long)w->cur_bottom * w->shown_lw / w->w) - y;
    if (w == ime_window) zwp_text_input_v3_set_cursor_rectangle(text_input, x, y, 1, h);
    if (debug_input) fprintf(stderr, "[shell] text input cursor rectangle %d,%d 1x%d%s\n", x, y, h, w == ime_window ? "" : " (not forwarded: no input focus)");
}

void text_input_cursor(struct window *w, int x, int top, int bottom)
{
    w->cur_x = x; w->cur_top = top; w->cur_bottom = bottom;
    cursor_rectangle(w);
    if (!text_input || w != ime_window) return;
    zwp_text_input_v3_commit(text_input);
    ti_serial++;
}

static void apply_enabled(void)
{
    if (!text_input) return;
    int enable = entered_window && entered_window->text_input_enabled && !entered_window->ime_hidden;
    ime_window = enable ? entered_window : NULL;
    uint32_t hint = 0, purpose = 0;
    if (enable) {
        text_input_kind(entered_window, &hint, &purpose);
        zwp_text_input_v3_enable(text_input);
        zwp_text_input_v3_set_content_type(text_input, hint, purpose);
        cursor_rectangle(ime_window);  /* enable reset it */
    } else zwp_text_input_v3_disable(text_input);
    zwp_text_input_v3_commit(text_input);
    ti_serial++;
    if (debug_input) fprintf(stderr, "[shell] text input %s (hint 0x%x, purpose %u)\n", enable ? "enabled" : "disabled", hint, purpose);
}

/* The field's text around the cursor ({UTF-16 units} from the host) as set_surrounding_text (byte offsets); the protocol's text limit is 4000 bytes. */
void text_input_surrounding(struct window *w, int cursor, int anchor, const char *text, size_t len)
{
    if (!text_input || len > 4000) return;
    char *t = strndup(text, len);
    if (!t) return;
    int c = (int)utf16_to_byte(t, len, cursor), a = (int)utf16_to_byte(t, len, anchor);
    /* logged on receipt: the compositor may have moved the keyboard focus elsewhere (another window of the session), then nothing is forwarded */
    if (debug_input) fprintf(stderr, "[shell] text input surrounding cursor %d anchor %d of %zu bytes%s\n", c, a, len, w == ime_window ? "" : " (not forwarded: no input focus)");
    free(w->sur_text);  /* kept per window: a window without input focus (test input, or the compositor moved the focus) still converts its deletes by it */
    w->sur_text = strdup(t);
    w->sur_cursor = (size_t)c;
    if (w != ime_window) { free(t); return; }
    zwp_text_input_v3_set_surrounding_text(text_input, t, c, a);
    zwp_text_input_v3_set_text_change_cause(text_input, ZWP_TEXT_INPUT_V3_CHANGE_CAUSE_OTHER);
    zwp_text_input_v3_commit(text_input);
    ti_serial++;
    free(t);
}

/* Track fields per window: an inactive JVM must not replace the focused IME. */
void text_input_enable(struct window *w, int enable)
{
    if (enable == 2) {  /* showSoftInput: a tap in the focused field brings back a keyboard the user closed
                         * shortcut: text-input-v3 has no show request (compositors show theirs on enable); re-enable if a touch desktop needs it */
        if (debug_input) fprintf(stderr, "[shell] text input show request%s\n", w->text_input_enabled ? "" : " without a field");
        if (!text_mgr && w->text_input_enabled) maliit_enable(w, 2);
        if (text_mgr && w->ime_hidden) { w->ime_hidden = 0; if (entered_window == w) apply_enabled(); }  /* the enable brings the compositor's keyboard back */
        return;
    }
    if (enable == 4) {  /* hideSoftInputFromWindow: the keyboard goes, the field keeps focus (a later showSoftInput brings it back).
                         * text-input-v3 has no hide request: a disable (compositors hide their keyboard on it; it also ends a desktop input method's composing) until a show or a new field */
        if (debug_input) fprintf(stderr, "[shell] text input hide request%s\n", w->text_input_enabled ? "" : " without a field");
        if (!text_mgr && w->text_input_enabled) maliit_enable(w, 4);
        if (text_mgr && w->text_input_enabled && !w->ime_hidden) { w->ime_hidden = 1; if (entered_window == w) apply_enabled(); }
        return;
    }
    w->text_input_enabled = enable;
    w->ime_hidden = 0;
    w->cur_bottom = 0;  /* the last field's cursor; this one's follows */
    if (!text_mgr) { maliit_enable(w, enable); return; }
    if (!seat) return;
    if (!text_input) {
        text_input = zwp_text_input_manager_v3_get_text_input(text_mgr, seat);
        zwp_text_input_v3_add_listener(text_input, &ti_listener, NULL);
    }
    if (entered_window == w) apply_enabled();
}

/* Android's Back with the keyboard up takes the keyboard down and stops there. Maliit reports its area (ime_px); the text-input-v3 keyboards of
 * phones (phosh-osk-stub, Squeekboard) say whether they show on the session bus. A desktop has neither: Back goes to the app. */
int text_input_back(struct window *w)
{
    if (!w->text_input_enabled) return 0;
    int up = w->ime_px > 0;
    if (text_mgr && w == ime_window) {
        GDBusConnection *bus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, NULL);
        GVariant *r = bus ? g_dbus_connection_call_sync(bus, "sm.puri.OSK0", "/sm/puri/OSK0", "org.freedesktop.DBus.Properties", "Get",
            g_variant_new("(ss)", "sm.puri.OSK0", "Visible"), G_VARIANT_TYPE("(v)"), G_DBUS_CALL_FLAGS_NO_AUTO_START, 200, NULL, NULL) : NULL;
        if (r) {
            GVariant *v;
            g_variant_get(r, "(v)", &v);
            up = g_variant_is_of_type(v, G_VARIANT_TYPE_BOOLEAN) && g_variant_get_boolean(v);
            g_variant_unref(v);
            g_variant_unref(r);
        }
        if (bus) g_object_unref(bus);
    }
    if (up) text_input_enable(w, 4);
    return up;
}

void text_input_forget_window(struct window *w)
{
    w->text_input_enabled = 0;
    if (!text_mgr) maliit_enable(w, 0);
    if (entered_window == w) {
        apply_enabled();
        entered_window = ime_window = NULL;
    }
}

/* Test input: what an input method sends to w's enabled field (commit, preedit, or 2: delete text chars before the cursor, then done),
 * through the text-input-v3 handlers. */
int text_input_inject(struct window *w, const char *text, int preedit)
{
    if (!w->text_input_enabled) return -2;
    struct window *was = ime_window;   /* the real IME's window stays what it was */
    ime_window = w;
    if (preedit == 2) ti_delete(NULL, NULL, (uint32_t)atoi(text), 0);
    else if (preedit) ti_preedit(NULL, NULL, text, 0, 0);
    else ti_commit(NULL, NULL, text);
    ti_done(NULL, NULL, ti_serial);
    ime_window = was;
    return 0;
}
