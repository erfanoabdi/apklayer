/* keymap.c and keymap_edit.c share this (docs/KEYMAP.md): the mapping state of one window and what the editor needs of the core. */
#pragma once
#include "shell.h"
#include <cairo.h>

#define KM_MAXB 48
/* virtual keys above KEY_MAX (0x2ff), made from axes: a trigger past half is pad-lt / pad-rt, the hat is pad-dup/ddown/dleft/dright */
#define KM_PAD_LT 0x300
#define KM_PAD_RT 0x301
#define KM_PAD_DU 0x302
#define KM_PAD_DD 0x303
#define KM_PAD_DL 0x304
#define KM_PAD_DR 0x305
#define KM_BACK 0x13a
#define KM_START 0x13b
enum { B_TAP, B_HOLD, B_SWIPE, B_JOY, B_LOOK, B_STICK, B_MACRO, B_PINCH };
struct step { double x, y; int ms; };
/* joystick: key[0..3] up down left right; look: key[0] 0 mouse, 1 right stick, r radius (share of the shorter side), sens; stick: key[0] 0 left, 1 right;
 * pinch: x y centre, r start radius, x2 end radius; swipe, pinch: ms duration; macro: m[] taps with the wait after each */
struct bind { int type, key[4], ms, nm, mask, down; double x, y, x2, y2, r, sens, lx, ly; struct step m[8]; };
struct kmw {
    struct window *win;
    char base[480], path[512], prof[48];   /* <dir>/<package>, the profile's file */
    long long stamp, pstamp;
    int toggle, n, on, edit, locked, trig[2], hat[2], auto_on, init, pad;  /* auto_on: the mapping starts on */
    double sx[2], sy[2];                   /* the sticks, -1..1 */
    unsigned char fdown[2 * KM_MAXB];
    double fx[2 * KM_MAXB], fy[2 * KM_MAXB];
    int tool, npt, need, got, keys[4], sel, drag, dmode, moved;  /* the editor */
    double pt[2][2], ox, oy, cx, cy;  /* cx, cy: the editor's pad cursor, 0..1 of the app area */
    struct bind b[KM_MAXB];
};

struct kmw *km_get(struct window *w);
void km_finger(struct kmw *k, int action, int slot, double nx, double ny);
void km_key_name(int c, char *out, size_t len);
void km_save(struct kmw *k);
void km_set_edit(struct kmw *k, int on);
void km_redraw(struct kmw *k);
void km_profile_next(struct kmw *k);
int km_modifier(int c);

void km_edit_draw(cairo_t *cr, int lw, int lh, void *ctx);
int km_edit_key(struct kmw *k, int code);
int km_edit_button(struct kmw *k, uint32_t b, int pressed, int x, int y);
int km_edit_motion(struct kmw *k, int x, int y);
int km_edit_pad(struct kmw *k, int code);  /* a pad button or hat key pressed in the editor */
void km_edit_pad_up(struct kmw *k, int code);
void km_edit_cursor(struct kmw *k, double dx, double dy);  /* the cursor moves by pixels; a held mark follows */
