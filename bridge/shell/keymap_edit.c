/* The key mapping editor (docs/KEYMAP.md): Ctrl+F8 shows the controls over the window. Tab picks what a click creates (tap, hold, swipe, joystick, mouse
 * look); click a spot, press its key(s); drag a mark to move it, the ring of a joystick or look to resize it, the end of a swipe to move that; click a
 * mark and press a key to bind it again; right click on a mark deletes it; F9 the next profile; Esc leaves. Everything is saved at once (keymap.c). */
#define _GNU_SOURCE
#include "keymap.h"
#include <math.h>

enum { T_TAP, T_HOLD, T_SWIPE, T_JOY, T_LOOK, T_N };
static const char *TOOLS[T_N] = { "tap", "hold", "swipe", "joystick", "mouse look" };
enum { D_MOVE, D_END, D_SIZE };
static const double COLOR[][3] = { { 0.1, 0.5, 1 }, { 0.2, 0.8, 0.3 }, { 1, 0.6, 0.1 }, { 0.7, 0.3, 1 }, { 1, 0.3, 0.5 }, { 0.7, 0.3, 1 }, { 0.1, 0.5, 1 }, { 1, 0.9, 0.2 } };

static void text(cairo_t *cr, double x, double y, const char *s, double size)
{
    cairo_text_extents_t e;
    cairo_set_font_size(cr, size);
    cairo_text_extents(cr, s, &e);
    cairo_move_to(cr, x - e.width / 2 - e.x_bearing, y + e.height / 2 - (e.height + e.y_bearing));
    cairo_show_text(cr, s);
}

void km_edit_draw(cairo_t *cr, int lw, int lh, void *ctx)
{
    struct kmw *k = ctx;
    char name[24], head[160];
    cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
    cairo_set_source_rgba(cr, 0, 0, 0, 0.55);
    cairo_rectangle(cr, 0, 0, lw, 22);
    cairo_fill(cr);
    cairo_set_source_rgb(cr, 1, 1, 1);
    if (k->need) snprintf(head, sizeof head, "now press the key%s for this %s", k->need > 1 ? "s" : "", TOOLS[k->tool]);
    else if (k->pad) snprintf(head, sizeof head, "%s: D-pad/stick moves, A places or grabs, Y deletes, X: %s, RB profile, B/Start ends", k->prof[0] ? k->prof : "default", TOOLS[k->tool]);
    else snprintf(head, sizeof head, "%s: click for a %s, Tab changes, drag moves, F9 profile, Esc ends", k->prof[0] ? k->prof : "default", TOOLS[k->tool]);
    text(cr, lw / 2.0, 11, head, 11);
    cairo_set_line_width(cr, 2);
    for (int i = 0; i < k->n; i++) {
        struct bind *b = &k->b[i];
        double r = b->type == B_JOY || b->type == B_LOOK || b->type == B_STICK ? b->r * fmin(lw, lh) : 16;
        cairo_set_source_rgba(cr, COLOR[b->type][0], COLOR[b->type][1], COLOR[b->type][2], 0.35);
        cairo_new_sub_path(cr); cairo_arc(cr, b->x * lw, b->y * lh, r, 0, 2 * M_PI);
        cairo_fill_preserve(cr);
        cairo_set_source_rgba(cr, 1, i == k->sel ? 0.2 : 1, i == k->sel ? 0.2 : 1, 0.9);
        cairo_stroke(cr);
        if (b->type == B_SWIPE) {
            cairo_move_to(cr, b->x * lw, b->y * lh);
            cairo_line_to(cr, b->x2 * lw, b->y2 * lh);
            cairo_stroke(cr);
            cairo_new_sub_path(cr); cairo_arc(cr, b->x2 * lw, b->y2 * lh, 8, 0, 2 * M_PI);
            cairo_fill(cr);
        }
        if (b->type == B_JOY) {
            static const double D[4][2] = { { 0, -1 }, { 0, 1 }, { -1, 0 }, { 1, 0 } };
            for (int j = 0; j < 4; j++) { km_key_name(b->key[j], name, sizeof name); text(cr, b->x * lw + D[j][0] * r * 0.65, b->y * lh + D[j][1] * r * 0.65, name, 12); }
        } else if (b->type == B_LOOK || b->type == B_STICK) text(cr, b->x * lw, b->y * lh, b->type == B_LOOK ? (b->key[0] ? "look R" : "look") : (b->key[0] ? "stick R" : "stick L"), 12);
        else { km_key_name(b->key[0], name, sizeof name); text(cr, b->x * lw, b->y * lh, name, 12); }
    }
    if (k->pad) {  /* the pad's cursor: a white cross with a black edge */
        double cx = k->cx * lw, cy = k->cy * lh;
        for (int pass = 0; pass < 2; pass++) {
            cairo_set_source_rgba(cr, pass, pass, pass, 1);
            cairo_set_line_width(cr, pass ? 2 : 5);
            cairo_move_to(cr, cx - 12, cy); cairo_line_to(cr, cx + 12, cy);
            cairo_move_to(cr, cx, cy - 12); cairo_line_to(cr, cx, cy + 12);
            cairo_stroke(cr);
        }
        cairo_set_line_width(cr, 2);
    }
    cairo_set_source_rgba(cr, 1, 0.2, 0.2, 0.9);
    for (int i = 0; i < k->npt; i++) { cairo_new_sub_path(cr); cairo_arc(cr, k->pt[i][0] * lw, k->pt[i][1] * lh, 18, 0, 2 * M_PI); cairo_stroke(cr); }
}

static void clear_pending(struct kmw *k) { k->npt = k->need = k->got = 0; k->sel = k->drag = -1; }

static void commit(struct kmw *k)
{
    struct bind nb = { .type = k->tool == T_TAP ? B_TAP : k->tool == T_HOLD ? B_HOLD : k->tool == T_SWIPE ? B_SWIPE : k->tool == T_JOY ? B_JOY : B_LOOK, .sens = 1,
                       .x = k->pt[0][0], .y = k->pt[0][1], .x2 = k->pt[1][0], .y2 = k->pt[1][1], .r = nb.type == B_LOOK ? 0.2 : 0.1 };
    int i = 0;
    if (nb.type == B_JOY) for (int j = 0; j < 4; j++) nb.key[j] = k->keys[j];
    else if (nb.type != B_LOOK) nb.key[0] = k->keys[0];
    /* the same key again moves its spot; one mouse look */
    while (i < k->n && !(nb.type == B_LOOK ? k->b[i].type == B_LOOK && !k->b[i].key[0]
                         : nb.type != B_JOY && k->b[i].type != B_JOY && k->b[i].type != B_LOOK && k->b[i].type != B_STICK && k->b[i].key[0] == nb.key[0])) i++;
    if (i == k->n && k->n < KM_MAXB) k->n++;
    if (i < k->n) { k->b[i] = nb; km_save(k); }
    clear_pending(k);
}

int km_edit_key(struct kmw *k, int code)
{
    if (code == 1) { if (k->npt || k->need || k->sel >= 0) clear_pending(k); else km_set_edit(k, 0); return 1; }  /* Esc */
    if (code == 15 && !k->need) { k->tool = (k->tool + 1) % T_N; clear_pending(k); }                           /* Tab */
    else if (code == 67 && !k->need) km_profile_next(k);                                                           /* F9 */
    else if (k->need) {
        k->keys[k->got++] = code;
        if (k->got == k->need) { if (k->sel >= 0) { struct bind *b = &k->b[k->sel]; for (int j = 0; j < 4; j++) if (b->type == B_JOY || !j) b->key[j] = k->keys[j]; km_save(k); clear_pending(k); } else commit(k); }
    } else if (k->sel >= 0 && k->sel < k->n) {
        struct bind *b = &k->b[k->sel];
        if (b->type == B_JOY) { k->need = 4; k->got = 0; }  /* a joystick takes its four keys again */
        else if (b->type != B_LOOK && b->type != B_STICK) { b->key[0] = code; km_save(k); k->sel = -1; }
    }
    km_redraw(k);
    return 1;
}

static void area(struct kmw *k, int x, int y, double *nx, double *ny, int *aw, int *ah)
{
    window_to_app(k->win, &x, &y);
    window_app_size(k->win, aw, ah);
    *nx = *aw > 0 ? (double)x / *aw : 0;
    *ny = *ah > 0 ? (double)y / *ah : 0;
}

static int hit(struct kmw *k, double nx, double ny, int aw, int ah, int *mode)
{
    for (int i = k->n - 1; i >= 0; i--) {
        struct bind *b = &k->b[i];
        double d = hypot((b->x - nx) * aw, (b->y - ny) * ah), ring = b->r * fmin(aw, ah);
        if (b->type == B_SWIPE && hypot((b->x2 - nx) * aw, (b->y2 - ny) * ah) <= 20) { *mode = D_END; return i; }
        if ((b->type == B_JOY || b->type == B_LOOK || b->type == B_STICK) && fabs(d - ring) <= 8) { *mode = D_SIZE; return i; }
        if (d <= 20) { *mode = D_MOVE; return i; }
    }
    return -1;
}

/* b 0x110 a click (the left button), 0x111 the delete; the spot nx, ny in 0..1 of the app area */
static void click(struct kmw *k, uint32_t b, int pressed, double nx, double ny, int aw, int ah)
{
    int mode = D_MOVE;
    if (b == 0x110 && !pressed && k->drag >= 0) {  /* a click without a move selects the mark for a new key; a drag was saved as it moved */
        if (k->moved) km_save(k); else k->sel = k->drag;
        k->drag = -1;
    } else if (pressed && b == 0x110) {
        int i = hit(k, nx, ny, aw, ah, &mode);
        if (i >= 0) { k->drag = i; k->dmode = mode; k->moved = 0; k->ox = nx; k->oy = ny; k->need = k->npt = k->got = 0; }
        else {
            k->sel = -1;
            if (k->need) k->npt = k->need = k->got = 0;
            k->pt[k->npt][0] = nx; k->pt[k->npt][1] = ny; k->npt++;
            if (k->tool == T_LOOK) { k->keys[0] = 0; commit(k); }
            else if (k->tool == T_SWIPE ? k->npt == 2 : 1) { k->need = k->tool == T_JOY ? 4 : 1; k->got = 0; }
        }
    } else if (pressed && b == 0x111) {  /* the nearest mark within 24 px goes */
        int best = -1;
        double bd = 24 * 24;
        for (int i = 0; i < k->n; i++) {
            double dx = (k->b[i].x - nx) * aw, dy = (k->b[i].y - ny) * ah, d = dx * dx + dy * dy;
            if (d < bd) { bd = d; best = i; }
        }
        if (best >= 0) { memmove(&k->b[best], &k->b[best + 1], (size_t)(k->n - best - 1) * sizeof k->b[0]); k->n--; km_save(k); }
        clear_pending(k);
    }
}

int km_edit_button(struct kmw *k, uint32_t b, int pressed, int x, int y)
{
    double nx, ny;
    int aw, ah;
    area(k, x, y, &nx, &ny, &aw, &ah);
    k->pad = 0;
    click(k, b, pressed, nx, ny, aw, ah);
    km_redraw(k);
    return 1;
}

static int drag_to(struct kmw *k, double nx, double ny, int aw, int ah)
{
    if (k->drag < 0) return 0;
    struct bind *b = &k->b[k->drag];
    if (hypot((nx - k->ox) * aw, (ny - k->oy) * ah) > 3) k->moved = 1;
    if (!k->moved) return 1;
    nx = fmin(fmax(nx, 0), 1); ny = fmin(fmax(ny, 0), 1);
    if (k->dmode == D_END) { b->x2 = nx; b->y2 = ny; }
    else if (k->dmode == D_SIZE) b->r = fmin(fmax(hypot((nx - b->x) * aw, (ny - b->y) * ah) / fmin(aw, ah), 0.02), 0.5);
    else {
        if (b->type == B_SWIPE) { b->x2 += nx - b->x; b->y2 += ny - b->y; }
        b->x = nx; b->y = ny;
    }
    return 1;
}

int km_edit_motion(struct kmw *k, int x, int y)
{
    double nx, ny;
    int aw, ah;
    if (k->drag < 0) return 0;
    area(k, x, y, &nx, &ny, &aw, &ah);
    drag_to(k, nx, ny, aw, ah);
    km_redraw(k);
    return 1;
}

/* The pad in the editor (no keyboard, no mouse): the cursor is moved by the D-pad (8 px) and the left stick (keymap_tick), A is the left click (down places
 * or grabs a mark, held and moved it drags, up lets go), Y deletes the mark under the cursor, X the next tool, RB the next profile, B (Esc) cancels or ends.
 * While the editor waits for a key (a placed control, a selected mark) every button of the pad is that key. */
void km_edit_cursor(struct kmw *k, double dx, double dy)
{
    int aw, ah;
    window_app_size(k->win, &aw, &ah);
    if (aw <= 0 || ah <= 0) return;
    k->pad = 1;
    k->cx = fmin(fmax(k->cx + dx / aw, 0), 1); k->cy = fmin(fmax(k->cy + dy / ah, 0), 1);
    drag_to(k, k->cx, k->cy, aw, ah);
    km_redraw(k);
}

int km_edit_pad(struct kmw *k, int code)
{
    int aw, ah;
    window_app_size(k->win, &aw, &ah);
    k->pad = 1;
    if (code >= KM_PAD_DU && code <= KM_PAD_DR) {
        km_edit_cursor(k, code == KM_PAD_DL ? -8 : code == KM_PAD_DR ? 8 : 0, code == KM_PAD_DU ? -8 : code == KM_PAD_DD ? 8 : 0);
        return 1;
    }
    if (k->need || k->sel >= 0) return km_edit_key(k, code);  /* a button binds; B only after the control has its key */
    if (code == 0x130) click(k, 0x110, 1, k->cx, k->cy, aw, ah);
    else if (code == 0x134) click(k, 0x111, 1, k->cx, k->cy, aw, ah);
    else if (code == 0x133) return km_edit_key(k, 15);
    else if (code == 0x137) return km_edit_key(k, 67);
    else if (code == 0x131) return km_edit_key(k, 1);
    km_redraw(k);
    return 1;
}

void km_edit_pad_up(struct kmw *k, int code)
{
    int aw, ah;
    window_app_size(k->win, &aw, &ah);
    if (code != 0x130 || k->drag < 0) return;
    click(k, 0x110, 0, k->cx, k->cy, aw, ah);
    km_redraw(k);
}
