/* Key mapping for touch-only games (docs/KEYMAP.md). ~/.config/apklayer/keymap/<package>.conf binds keys, mouse buttons and gamepad buttons to
 * fingers: tap (down+up), hold (down while pressed), swipe, joystick (four keys move one finger around a centre). Positions are 0..1 of the
 * app's area, so a resize or a scale change keeps them. The toggle key (default F8) turns the mapping on or off for the focused window, Ctrl+toggle
 * is the editor: click a spot in the window, press a key (saved at once), right click on a spot deletes it, Esc leaves.
 * The fingers are MSG_TOUCH with ids 1000 + the binding's index: they never meet the compositor's touch ids (touch.c). */
#define _GNU_SOURCE
#include "shell.h"
#include <cairo.h>
#include <math.h>
#include <sys/stat.h>

void keymap_overlay_draw(struct window *w, void (*draw)(cairo_t *, int, int, void *), void *ctx);  /* keymap_overlay.c */
void keymap_overlay_hide(void);
void keymap_overlay_forget(struct window *w);

#define MAXB 48
enum { B_TAP, B_HOLD, B_SWIPE, B_JOY };
struct bind { int type, key[4]; double x, y, x2, y2, r; int mask, down; };  /* joystick keys: up, down, left, right = mask bits 1, 2, 4, 8 */
static struct {
    struct window *win;
    char path[512];
    long long stamp;
    int toggle, n, on, edit, pending;
    double px, py;
    struct bind b[MAXB];
} km = { .toggle = 66 /* KEY_F8 */ };
static unsigned char eaten[1024];  /* keys and buttons whose press the mapping took: their repeats and release too */

/* Key names: letters and digits by row, a few named ones, f1..f12, mouse1..5, pad-*, else k<evdev>. */
static const char *ROWS[] = { "1234567890", "qwertyuiop", "asdfghjkl", "zxcvbnm" };
static const int ROW0[] = { 2, 16, 30, 44 };
static const struct { const char *n; int c; } NAMED[] = {
    { "esc", 1 }, { "tab", 15 }, { "enter", 28 }, { "space", 57 }, { "lshift", 42 }, { "lctrl", 29 }, { "lalt", 56 },
    { "up", 103 }, { "left", 105 }, { "right", 106 }, { "down", 108 },
    { "mouse1", 0x110 }, { "mouse2", 0x111 }, { "mouse3", 0x112 }, { "mouse4", 0x113 }, { "mouse5", 0x114 },
    { "pad-a", 0x130 }, { "pad-b", 0x131 }, { "pad-x", 0x133 }, { "pad-y", 0x134 }, { "pad-lb", 0x136 }, { "pad-rb", 0x137 },
    { "pad-back", 0x13a }, { "pad-start", 0x13b }, { "pad-l3", 0x13d }, { "pad-r3", 0x13e } };

static int fkey(int n) { return n <= 10 ? 58 + n : 76 + n; }  /* f1..f10 59..68, f11 87, f12 88 */

static int key_code(const char *n)
{
    if (!n[0]) return -1;
    if (!n[1]) for (int r = 0; r < 4; r++) { const char *p = strchr(ROWS[r], n[0]); if (p) return ROW0[r] + (int)(p - ROWS[r]); }
    int v;
    if (n[0] == 'f' && (v = atoi(n + 1)) >= 1 && v <= 12) return fkey(v);
    for (size_t i = 0; i < sizeof NAMED / sizeof *NAMED; i++) if (!strcmp(n, NAMED[i].n)) return NAMED[i].c;
    if (n[0] == 'k' && (v = atoi(n + 1)) > 0 && v < 1024) return v;
    return -1;
}

static void key_name(int c, char *out, size_t len)
{
    for (int r = 0; r < 4; r++) if (c >= ROW0[r] && c < ROW0[r] + (int)strlen(ROWS[r])) { snprintf(out, len, "%c", ROWS[r][c - ROW0[r]]); return; }
    for (int f = 1; f <= 12; f++) if (c == fkey(f)) { snprintf(out, len, "f%d", f); return; }
    for (size_t i = 0; i < sizeof NAMED / sizeof *NAMED; i++) if (NAMED[i].c == c) { snprintf(out, len, "%s", NAMED[i].n); return; }
    snprintf(out, len, "k%d", c);
}

/* One finger of the mapping: action 0 down, 1 up, 2 move; position 0..1 of the app's area. */
static void finger(int action, int slot, double nx, double ny)
{
    struct window *w = km.win;
    int aw, ah;
    window_app_size(w, &aw, &ah);
    int32_t v[5] = { W_ID(w), action, 1000 + slot, window_px(w, (int)(fmin(fmax(nx, 0), 1) * aw)), window_px(w, (int)(fmin(fmax(ny, 0), 1) * ah)) };
    send_msg(W_TARGET(w), MSG_TOUCH, v, 5);
}

static void joy(int i)
{
    struct bind *b = &km.b[i];
    int dx = !!(b->mask & 8) - !!(b->mask & 4), dy = !!(b->mask & 2) - !!(b->mask & 1);
    if (!dx && !dy) { if (b->down) finger(1, i, b->x, b->y); b->down = 0; return; }
    int aw, ah;
    window_app_size(km.win, &aw, &ah);
    double n = dx && dy ? M_SQRT1_2 : 1, m = fmin(aw, ah);  /* the radius is a share of the shorter side */
    if (!b->down) { finger(0, i, b->x, b->y); b->down = 1; }
    finger(2, i, b->x + dx * n * b->r * m / aw, b->y + dy * n * b->r * m / ah);
}

/* Whether binding i is for key code: its finger moves. */
static int press(int i, int code, int down)
{
    struct bind *b = &km.b[i];
    if (b->type == B_JOY) {
        for (int k = 0; k < 4; k++) if (b->key[k] == code) { b->mask = down ? b->mask | 1 << k : b->mask & ~(1 << k); joy(i); return 1; }
        return 0;
    }
    if (b->key[0] != code) return 0;
    if (b->type == B_TAP && down) { finger(0, i, b->x, b->y); finger(1, i, b->x, b->y); }
    else if (b->type == B_HOLD) {
        if (down && !b->down) finger(0, i, b->x, b->y);
        else if (!down && b->down) finger(1, i, b->x, b->y);
        b->down = down;
    } else if (b->type == B_SWIPE && down) {  /* instant: 8 steps, no timing (a game that reads the speed sees a flick) */
        finger(0, i, b->x, b->y);
        for (int s = 1; s <= 8; s++) finger(2, i, b->x + (b->x2 - b->x) * s / 8, b->y + (b->y2 - b->y) * s / 8);
        finger(1, i, b->x2, b->y2);
    }
    return 1;
}

static void release_all(void)
{
    if (!km.win) return;
    for (int i = 0; i < km.n; i++) {
        if (km.b[i].type == B_JOY) { km.b[i].mask = 0; joy(i); }
        else if (km.b[i].type == B_HOLD && km.b[i].down) { finger(1, i, km.b[i].x, km.b[i].y); km.b[i].down = 0; }
    }
}

static void parse(const char *line)
{
    char k[4][24];
    struct bind *b = &km.b[km.n];
    if (sscanf(line, "toggle %23s", k[0]) == 1) { if (key_code(k[0]) > 0) km.toggle = key_code(k[0]); return; }
    if (km.n >= MAXB) return;
    memset(b, 0, sizeof *b);
    int keys = 1;
    if (sscanf(line, "tap %23s %lf %lf", k[0], &b->x, &b->y) == 3) b->type = B_TAP;
    else if (sscanf(line, "hold %23s %lf %lf", k[0], &b->x, &b->y) == 3) b->type = B_HOLD;
    else if (sscanf(line, "swipe %23s %lf %lf %lf %lf", k[0], &b->x, &b->y, &b->x2, &b->y2) == 5) b->type = B_SWIPE;
    else if (sscanf(line, "joystick %23s %23s %23s %23s %lf %lf %lf", k[0], k[1], k[2], k[3], &b->x, &b->y, &b->r) == 7) { b->type = B_JOY; keys = 4; }
    else return;
    for (int i = 0; i < keys; i++) if ((b->key[i] = key_code(k[i])) <= 0) return;
    km.n++;
}

/* Binds the window's package's file: read again when it changed (the CLI and the editor write it). Returns whether there are bindings. */
static int load(struct window *w)
{
    if (km.win != w) {
        release_all();
        keymap_overlay_hide();
        km.win = w;
        km.on = km.edit = km.pending = km.n = 0;
        km.stamp = -1;
        const char *cfg = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");
        snprintf(km.path, sizeof km.path, "%s%s/apklayer/keymap/%s.conf", cfg && *cfg ? cfg : home ? home : "", cfg && *cfg ? "" : "/.config", W_TARGET(w)->pkg);
    }
    struct stat st;
    long long stamp = stat(km.path, &st) == 0 ? st.st_mtim.tv_sec * 1000000000LL + st.st_mtim.tv_nsec : 0;
    if (stamp == km.stamp) return km.n > 0;
    km.stamp = stamp;
    release_all();
    km.n = 0;
    km.toggle = 66;
    FILE *f = fopen(km.path, "r");
    char line[256];
    while (f && fgets(line, sizeof line, f)) parse(line);
    if (f) fclose(f);
    return km.n > 0;
}

static void save(void)
{
    for (char *p = km.path + 1; *p; p++)  /* the directories */
        if (*p == '/') { *p = 0; mkdir(km.path, 0700); *p = '/'; }
    char tmp[540];
    snprintf(tmp, sizeof tmp, "%s.tmp", km.path);
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    char n[4][24];
    if (km.toggle != 66) { key_name(km.toggle, n[0], sizeof n[0]); fprintf(f, "toggle %s\n", n[0]); }
    for (int i = 0; i < km.n; i++) {
        struct bind *b = &km.b[i];
        for (int k = 0; k < (b->type == B_JOY ? 4 : 1); k++) key_name(b->key[k], n[k], sizeof n[k]);
        if (b->type == B_TAP) fprintf(f, "tap %s %.4f %.4f\n", n[0], b->x, b->y);
        else if (b->type == B_HOLD) fprintf(f, "hold %s %.4f %.4f\n", n[0], b->x, b->y);
        else if (b->type == B_SWIPE) fprintf(f, "swipe %s %.4f %.4f %.4f %.4f\n", n[0], b->x, b->y, b->x2, b->y2);
        else fprintf(f, "joystick %s %s %s %s %.4f %.4f %.4f\n", n[0], n[1], n[2], n[3], b->x, b->y, b->r);
    }
    if (fclose(f) == 0 && rename(tmp, km.path) == 0) {
        struct stat st;
        if (stat(km.path, &st) == 0) km.stamp = st.st_mtim.tv_sec * 1000000000LL + st.st_mtim.tv_nsec;  /* ours: no reload */
    }
}

static void text(cairo_t *cr, double x, double y, const char *s, double size)
{
    cairo_text_extents_t e;
    cairo_set_font_size(cr, size);
    cairo_text_extents(cr, s, &e);
    cairo_move_to(cr, x - e.width / 2 - e.x_bearing, y + e.height / 2 - (e.height + e.y_bearing));
    cairo_show_text(cr, s);
}

static void draw(cairo_t *cr, int lw, int lh, void *ctx)
{
    (void)ctx;
    char name[24];
    cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
    cairo_set_source_rgba(cr, 0, 0, 0, 0.55);
    cairo_rectangle(cr, 0, 0, lw, 22);
    cairo_fill(cr);
    cairo_set_source_rgb(cr, 1, 1, 1);
    text(cr, lw / 2.0, 11, km.pending ? "now press the key for this spot" : "click a spot, then press its key; right click deletes; Esc ends", 12);
    for (int i = 0; i < km.n; i++) {
        struct bind *b = &km.b[i];
        double r = b->type == B_JOY ? b->r * fmin(lw, lh) : 16;
        cairo_set_source_rgba(cr, 0.1, 0.5, 1, 0.35);
        cairo_arc(cr, b->x * lw, b->y * lh, r, 0, 2 * M_PI);
        cairo_fill_preserve(cr);
        cairo_set_source_rgba(cr, 1, 1, 1, 0.9);
        cairo_stroke(cr);
        if (b->type == B_SWIPE) { cairo_move_to(cr, b->x * lw, b->y * lh); cairo_line_to(cr, b->x2 * lw, b->y2 * lh); cairo_stroke(cr); }
        if (b->type == B_JOY) {
            static const double D[4][2] = { { 0, -1 }, { 0, 1 }, { -1, 0 }, { 1, 0 } };
            for (int k = 0; k < 4; k++) { key_name(b->key[k], name, sizeof name); text(cr, b->x * lw + D[k][0] * r * 0.65, b->y * lh + D[k][1] * r * 0.65, name, 12); }
        } else { key_name(b->key[0], name, sizeof name); text(cr, b->x * lw, b->y * lh, name, 12); }
    }
    if (km.pending) {
        cairo_set_source_rgba(cr, 1, 0.2, 0.2, 0.9);
        cairo_arc(cr, km.px * lw, km.py * lh, 18, 0, 2 * M_PI);
        cairo_stroke(cr);
    }
}

static void redraw(void)
{
    if (km.edit && km.win) keymap_overlay_draw(km.win, draw, NULL);
    else keymap_overlay_hide();
}

static void set_edit(int on)
{
    release_all();
    km.edit = on;
    km.on = 0;
    km.pending = 0;
    redraw();
}

static int modifier(int c) { return c == 29 || c == 42 || c == 54 || c == 56 || c == 97 || c == 100 || c == 125 || c == 126; }

static void remove_bind(int i) { memmove(&km.b[i], &km.b[i + 1], (size_t)(km.n - i - 1) * sizeof km.b[0]); km.n--; }

int keymap_key(struct window *w, int code, int down)
{
    if (!w || code < 0 || code >= 1024) return 0;
    int have = load(w);
    if (down == 2) return eaten[code];
    if (!down) {
        if (!eaten[code]) return 0;
        eaten[code] = 0;
        for (int i = 0; i < km.n; i++) press(i, code, 0);
        return 1;
    }
    int ctrl = kb_android_meta() & 0x1000;
    if (code == km.toggle && (ctrl || have || km.on || km.edit)) {  /* a window without a mapping keeps its F8 */
        if (ctrl) set_edit(!km.edit);
        else { int on = !km.on && !km.edit; set_edit(0); km.on = on; if (debug_input) fprintf(stderr, "[shell] keymap %s\n", on ? "on" : "off"); }
        eaten[code] = 1;
        return 1;
    }
    if (km.edit) {
        if (modifier(code)) return 0;  /* the keyboard's own state keeps them */
        eaten[code] = 1;
        if (code == 1) { if (km.pending) km.pending = 0; else km.edit = 0; }
        else if (km.pending) {
            int i = 0;
            while (i < km.n && !(km.b[i].type != B_JOY && km.b[i].key[0] == code)) i++;
            if (i == km.n && km.n < MAXB) km.n++;
            if (i < km.n) { km.b[i] = (struct bind){ .type = B_TAP, .key = { code }, .x = km.px, .y = km.py }; save(); }
            km.pending = 0;
        }
        redraw();
        return 1;
    }
    if (!km.on) return 0;
    int hit = 0;
    for (int i = 0; i < km.n; i++) hit |= press(i, code, 1);
    if (hit) eaten[code] = 1;
    return hit;
}

int keymap_button(struct window *w, uint32_t b, int pressed, int x, int y)
{
    if (!w) return 0;
    if (!km.edit || km.win != w) return keymap_key(w, (int)b, pressed);
    if (pressed) {
        int ax = x, ay = y, aw, ah;
        window_to_app(w, &ax, &ay);
        window_app_size(w, &aw, &ah);
        double nx = aw > 0 ? (double)ax / aw : 0, ny = ah > 0 ? (double)ay / ah : 0;
        if (b == 0x110) { km.pending = 1; km.px = nx; km.py = ny; }
        else if (b == 0x111) {  /* the nearest spot within 24 px goes */
            int best = -1;
            double bd = 24 * 24;
            for (int i = 0; i < km.n; i++) {
                double dx = (km.b[i].x - nx) * aw, dy = (km.b[i].y - ny) * ah, d = dx * dx + dy * dy;
                if (d < bd) { bd = d; best = i; }
            }
            if (best >= 0) { remove_bind(best); save(); }
            km.pending = 0;
        }
        redraw();
    }
    return 1;
}

void keymap_leave(void) { release_all(); }

void keymap_window_gone(struct window *w)
{
    keymap_overlay_forget(w);
    if (km.win != w) return;
    km.win = NULL;
    km.n = km.on = km.edit = km.pending = 0;
}
