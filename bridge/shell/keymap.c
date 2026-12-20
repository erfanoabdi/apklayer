/* Key mapping for touch-only games (docs/KEYMAP.md). ~/.config/apklayer/keymap/<package>[@profile].conf binds keys, mouse buttons, the mouse's motion,
 * gamepad buttons, triggers and sticks to fingers: tap, hold, swipe (timed), joystick (four keys move one finger around a centre), mouse look and
 * right-stick look (a finger that drags, recentred), left-stick wheel, macro (taps with waits), pinch. Positions are 0..1 of the app's area, so a resize
 * or a scale change keeps them. The toggle key (default F8) turns the mapping on or off for the focused window (each window keeps its own state),
 * Ctrl+toggle is the editor (keymap_edit.c). The fingers are MSG_TOUCH with ids 1000 + the binding's index: they never meet the compositor's ids. */
#define _GNU_SOURCE
#include "keymap.h"
#include <dirent.h>
#include <linux/input.h>
#include <math.h>
#include <sys/ioctl.h>
#include <sys/stat.h>

void keymap_overlay_draw(struct window *w, void (*draw)(cairo_t *, int, int, void *), void *ctx);  /* keymap_overlay.c */
void keymap_overlay_png(struct window *w, void (*draw)(cairo_t *, int, int, void *), void *ctx, const char *path);
void keymap_overlay_forget(struct window *w);

static struct kmw kms[MAX_WINDOWS];
static unsigned char eaten[1024];  /* keys and buttons whose press the mapping took: their repeats and release too */
static struct qev { long long due; struct kmw *k; int act, slot; double x, y; } q[256];  /* fingers that act later: timed swipes, macros, pinches */
static int qn;

static const char *ROWS[] = { "1234567890", "qwertyuiop", "asdfghjkl", "zxcvbnm" };
static const int ROW0[] = { 2, 16, 30, 44 };
static const struct { const char *n; int c; } NAMED[] = {
    { "esc", 1 }, { "tab", 15 }, { "enter", 28 }, { "space", 57 }, { "lshift", 42 }, { "lctrl", 29 }, { "lalt", 56 },
    { "up", 103 }, { "left", 105 }, { "right", 106 }, { "down", 108 },
    { "mouse1", 0x110 }, { "mouse2", 0x111 }, { "mouse3", 0x112 }, { "mouse4", 0x113 }, { "mouse5", 0x114 },
    { "pad-a", 0x130 }, { "pad-b", 0x131 }, { "pad-x", 0x133 }, { "pad-y", 0x134 }, { "pad-lb", 0x136 }, { "pad-rb", 0x137 },
    { "pad-back", KM_BACK }, { "pad-start", KM_START }, { "pad-mode", 0x13c }, { "pad-l3", 0x13d }, { "pad-r3", 0x13e }, { "pad-lt", KM_PAD_LT }, { "pad-rt", KM_PAD_RT },
    { "pad-dup", KM_PAD_DU }, { "pad-ddown", KM_PAD_DD }, { "pad-dleft", KM_PAD_DL }, { "pad-dright", KM_PAD_DR },
    { "pad-p1", 0x224 }, { "pad-p2", 0x225 }, { "pad-p3", 0x226 }, { "pad-p4", 0x227 } };  /* back paddles: BTN_GRIPL, GRIPR, GRIPL2, GRIPR2 (the Deck's L4 R4 L5 R5) */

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

void km_key_name(int c, char *out, size_t len)
{
    for (int r = 0; r < 4; r++) if (c >= ROW0[r] && c < ROW0[r] + (int)strlen(ROWS[r])) { snprintf(out, len, "%c", ROWS[r][c - ROW0[r]]); return; }
    for (int f = 1; f <= 12; f++) if (c == fkey(f)) { snprintf(out, len, "f%d", f); return; }
    for (size_t i = 0; i < sizeof NAMED / sizeof *NAMED; i++) if (NAMED[i].c == c) { snprintf(out, len, "%s", NAMED[i].n); return; }
    snprintf(out, len, "k%d", c);
}

int km_modifier(int c) { return c == 29 || c == 42 || c == 54 || c == 56 || c == 97 || c == 100 || c == 125 || c == 126; }

/* One finger of the mapping: action 0 down, 1 up, 2 move; position 0..1 of the app's area. */
void km_finger(struct kmw *k, int action, int slot, double nx, double ny)
{
    struct window *w = k->win;
    int aw, ah;
    window_app_size(w, &aw, &ah);
    k->fdown[slot] = action != 1;
    k->fx[slot] = nx; k->fy[slot] = ny;
    int pw, ph;  /* the size the app was told, in its pixels: not window_px (the buffer's width, stale until the app draws again after a resize) */
    window_output_px(w, aw, ah, &pw, &ph);
    int32_t v[5] = { W_ID(w), action, 1000 + slot, (int)(fmin(fmax(nx, 0), 1) * pw), (int)(fmin(fmax(ny, 0), 1) * ph) };
    send_msg(W_TARGET(w), MSG_TOUCH, v, 5);
}

static void qpush(struct kmw *k, int delay, int act, int slot, double x, double y)
{
    if (qn < 256) q[qn++] = (struct qev){ now_ms() + delay, k, act, slot, x, y };
}

static void qrun(void)
{
    long long t = now_ms();
    for (int i = 0; i < qn;) {
        if (q[i].due > t) { i++; continue; }
        struct qev e = q[i];
        memmove(q + i, q + i + 1, (size_t)(qn - i - 1) * sizeof *q);
        qn--;
        if (e.act == 3) e.k->b[e.slot].down = 0;
        else if (e.k->win) km_finger(e.k, e.act, e.slot, e.x, e.y);
    }
}

static void qdrop(struct kmw *k)
{
    for (int i = 0; i < qn;) if (q[i].k == k) { memmove(q + i, q + i + 1, (size_t)(qn - i - 1) * sizeof *q); qn--; } else i++;
}

static void joy(struct kmw *k, int i)
{
    struct bind *b = &k->b[i];
    int dx = !!(b->mask & 8) - !!(b->mask & 4), dy = !!(b->mask & 2) - !!(b->mask & 1);
    if (!dx && !dy) { if (b->down) km_finger(k, 1, i, b->x, b->y); b->down = 0; return; }
    int aw, ah;
    window_app_size(k->win, &aw, &ah);
    double n = dx && dy ? M_SQRT1_2 : 1, m = fmin(aw, ah);  /* the radius is a share of the shorter side */
    if (!b->down) { km_finger(k, 0, i, b->x, b->y); b->down = 1; }
    km_finger(k, 2, i, b->x + dx * n * b->r * m / aw, b->y + dy * n * b->r * m / ah);
}

/* A drag by pixels: the finger goes down at the centre on the first motion, and is put down at the centre again when it leaves the radius. */
static void look_move(struct kmw *k, int i, double px, double py)
{
    struct bind *b = &k->b[i];
    int aw, ah;
    window_app_size(k->win, &aw, &ah);
    if (aw <= 0 || ah <= 0) return;
    if (!b->down) { b->lx = b->x; b->ly = b->y; km_finger(k, 0, i, b->lx, b->ly); b->down = 1; }
    b->lx += px / aw; b->ly += py / ah;
    km_finger(k, 2, i, b->lx, b->ly);
    if (hypot((b->lx - b->x) * aw, (b->ly - b->y) * ah) > b->r * fmin(aw, ah)) {
        km_finger(k, 1, i, b->lx, b->ly);
        b->lx = b->x; b->ly = b->y;
        km_finger(k, 0, i, b->lx, b->ly);
    }
}

static void script(struct kmw *k, int i)
{
    struct bind *b = &k->b[i];
    int aw, ah, t = 0;
    window_app_size(k->win, &aw, &ah);
    double m = fmin(aw, ah);
    b->down = 1;
    if (b->type == B_SWIPE) {
        int steps = b->ms > 130 ? (b->ms > 3200 ? 200 : b->ms / 16) : 8;  /* instant: 8 steps, a game that reads the speed sees a flick */
        qpush(k, 0, 0, i, b->x, b->y);
        for (int s = 1; s <= steps; s++) qpush(k, b->ms * s / steps, 2, i, b->x + (b->x2 - b->x) * s / steps, b->y + (b->y2 - b->y) * s / steps);
        qpush(k, b->ms, 1, i, b->x2, b->y2);
        t = b->ms;
    } else if (b->type == B_MACRO) {
        for (int j = 0; j < b->nm; j++) {
            qpush(k, t, 0, i, b->m[j].x, b->m[j].y);
            qpush(k, t + 30, 1, i, b->m[j].x, b->m[j].y);
            t += b->m[j].ms > 40 ? b->m[j].ms : 40;
        }
    } else {  /* pinch: two fingers apart or together along x, around the centre */
        int steps = b->ms > 130 ? (b->ms > 3200 ? 200 : b->ms / 16) : 8, f2 = KM_MAXB + i;
        for (int s = 0; s <= steps; s++) {
            double rr = (b->r + (b->x2 - b->r) * s / steps) * m / aw;
            qpush(k, b->ms * s / steps, s ? 2 : 0, i, b->x - rr, b->y);
            qpush(k, b->ms * s / steps, s ? 2 : 0, f2, b->x + rr, b->y);
        }
        qpush(k, b->ms, 1, i, b->x - b->x2 * m / aw, b->y);
        qpush(k, b->ms, 1, f2, b->x + b->x2 * m / aw, b->y);
        t = b->ms;
    }
    qpush(k, t + 1, 3, i, 0, 0);
    qrun();
}

/* Whether binding i is for key code: its finger moves. */
static int press(struct kmw *k, int i, int code, int down)
{
    struct bind *b = &k->b[i];
    if (b->type == B_JOY) {
        for (int j = 0; j < 4; j++) if (b->key[j] == code) { b->mask = down ? b->mask | 1 << j : b->mask & ~(1 << j); joy(k, i); return 1; }
        return 0;
    }
    if (b->type == B_LOOK || b->type == B_STICK || b->key[0] != code) return 0;
    if (b->type == B_TAP && down) { km_finger(k, 0, i, b->x, b->y); km_finger(k, 1, i, b->x, b->y); }
    else if (b->type == B_HOLD) {
        if (down && !b->down) km_finger(k, 0, i, b->x, b->y);
        else if (!down && b->down) km_finger(k, 1, i, b->x, b->y);
        b->down = down;
    } else if (down && !b->down && (b->type == B_SWIPE || b->type == B_MACRO || b->type == B_PINCH)) script(k, i);
    return 1;
}

static void release_all(struct kmw *k)
{
    if (!k->win) return;
    qdrop(k);
    for (int s = 0; s < 2 * KM_MAXB; s++) if (k->fdown[s]) km_finger(k, 1, s, k->fx[s], k->fy[s]);
    for (int i = 0; i < k->n; i++) k->b[i].mask = k->b[i].down = 0;
    k->trig[0] = k->trig[1] = k->hat[0] = k->hat[1] = 0;
    k->sx[0] = k->sx[1] = k->sy[0] = k->sy[1] = 0;
}

static void sync_lock(struct kmw *k, int focused)  /* mouse look locks the pointer (pointerlock.c) while the mapping is on */
{
    int look = 0;
    for (int i = 0; i < k->n; i++) look |= k->b[i].type == B_LOOK && !k->b[i].key[0];
    int want = k->on && look && focused;
    if (want && !k->locked && !pointerlock_wanted(k->win)) { pointerlock_set(k->win, 1); k->locked = 1; }
    else if (!want && k->locked) { pointerlock_set(k->win, 0); k->locked = 0; }
}

static int parse(struct kmw *k, char *line)
{
    char *w[40], *s;
    int nw = 0;
    for (char *t = strtok_r(line, " \t\r\n", &s); t && nw < 40; t = strtok_r(NULL, " \t\r\n", &s)) w[nw++] = t;
    if (nw < 2 || w[0][0] == '#') return 0;
    if (!strcmp(w[0], "toggle")) { if (key_code(w[1]) > 0) k->toggle = key_code(w[1]); return 0; }
    if (!strcmp(w[0], "auto")) { k->auto_on = !strcmp(w[1], "on"); return 0; }
    if (k->n >= KM_MAXB) return 0;
    struct bind *b = &k->b[k->n];
    memset(b, 0, sizeof *b);
    b->sens = 1;
#define N(i) atof(w[i])
    if ((!strcmp(w[0], "tap") || !strcmp(w[0], "hold")) && nw == 4) { b->type = w[0][0] == 't' ? B_TAP : B_HOLD; b->x = N(2); b->y = N(3); }
    else if (!strcmp(w[0], "swipe") && (nw == 6 || nw == 7)) { b->type = B_SWIPE; b->x = N(2); b->y = N(3); b->x2 = N(4); b->y2 = N(5); b->ms = nw == 7 ? atoi(w[6]) : 0; }
    else if (!strcmp(w[0], "joystick") && nw == 8) {
        b->type = B_JOY;
        for (int j = 0; j < 4; j++) if ((b->key[j] = key_code(w[1 + j])) <= 0) return 0;
        b->x = N(5); b->y = N(6); b->r = N(7);
        k->n++;
        return 1;
    } else if (!strcmp(w[0], "look") && (nw == 5 || nw == 6)) {
        b->type = B_LOOK; b->key[0] = !strcmp(w[1], "pad-r"); b->x = N(2); b->y = N(3); b->r = N(4); b->sens = nw == 6 ? N(5) : 1;
        if (!b->key[0] && strcmp(w[1], "mouse")) return 0;
        k->n++;
        return 1;
    } else if (!strcmp(w[0], "stick") && nw == 5) {
        b->type = B_STICK; b->key[0] = !strcmp(w[1], "pad-r"); b->x = N(2); b->y = N(3); b->r = N(4);
        if (!b->key[0] && strcmp(w[1], "pad-l")) return 0;
        k->n++;
        return 1;
    } else if (!strcmp(w[0], "macro") && nw >= 5 && (nw - 2) % 3 == 0 && (nw - 2) / 3 <= 8) {
        b->type = B_MACRO; b->nm = (nw - 2) / 3;
        for (int j = 0; j < b->nm; j++) b->m[j] = (struct step){ N(2 + 3 * j), N(3 + 3 * j), atoi(w[4 + 3 * j]) };
    } else if (!strcmp(w[0], "pinch") && (nw == 6 || nw == 7)) { b->type = B_PINCH; b->x = N(2); b->y = N(3); b->r = N(4); b->x2 = N(5); b->ms = nw == 7 ? atoi(w[6]) : 300; }
    else return 0;
#undef N
    if ((b->key[0] = key_code(w[1])) <= 0) return 0;
    k->n++;
    return 1;
}

static long long mtime(const char *p)
{
    struct stat st;
    return stat(p, &st) == 0 ? st.st_mtim.tv_sec * 1000000000LL + st.st_mtim.tv_nsec : 0;
}

static void set_path(struct kmw *k) { snprintf(k->path, sizeof k->path, "%s%s%s.conf", k->base, k->prof[0] ? "@" : "", k->prof); }

/* Binds the window's package's active profile: read again when the file or the profile choice changed (the CLI and the editor write them). */
static void load(struct kmw *k)
{
    char pf[500], line[256];
    snprintf(pf, sizeof pf, "%s.profile", k->base);
    long long ps = mtime(pf);
    if (ps != k->pstamp) {
        k->pstamp = ps;
        k->prof[0] = 0;
        FILE *f = fopen(pf, "r");
        if (f) { if (fgets(k->prof, sizeof k->prof, f)) k->prof[strcspn(k->prof, "\r\n")] = 0; fclose(f); }
        if (!strcmp(k->prof, "default") || strpbrk(k->prof, "/ ")) k->prof[0] = 0;
        set_path(k);
        k->stamp = -1;
    }
    long long stamp = mtime(k->path);
    if (stamp == k->stamp) return;
    k->stamp = stamp;
    release_all(k);
    k->n = 0;
    k->toggle = 66;
    k->auto_on = 0;
    FILE *f = fopen(k->path, "r");
    while (f && fgets(line, sizeof line, f)) parse(k, line);
    if (f) fclose(f);
    /* no keyboard to press F8 (Steam Deck): the mapping starts on in game mode, when Steam launched the app, or with `auto on`; once per window */
    if (!k->init && k->n > 0) {
        k->init = 1;
        if (k->auto_on || gamemode_wanted() || getenv("SteamGameId") || getenv("SteamAppId")) k->on = 1;
    }
    if (debug_input) fprintf(stderr, "[shell] keymap loaded %s: %d bindings\n", k->path, k->n);
    sync_lock(k, keyboard_focus == k->win);
}

struct kmw *km_get(struct window *w)
{
    struct kmw *k = &kms[w - windows];
    char base[480];
    const char *cfg = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");
    /* the package of the window is known once its app attached: a window that had another name at its first focus loads again */
    snprintf(base, sizeof base, "%s%s/apklayer/keymap/%s", cfg && *cfg ? cfg : home ? home : "", cfg && *cfg ? "" : "/.config", W_TARGET(w)->pkg);
    if (k->win != w || strcmp(base, k->base)) {
        if (k->win == w) release_all(k);
        memset(k, 0, sizeof *k);
        k->win = w;
        k->toggle = 66;
        k->sel = k->drag = -1;
        k->stamp = k->pstamp = -1;
        snprintf(k->base, sizeof k->base, "%s", base);
    }
    load(k);
    return k;
}

static struct kmw *peek(struct window *w) { return w && kms[w - windows].win == w ? &kms[w - windows] : NULL; }  /* motion events are too many to stat the file */

void km_save(struct kmw *k)
{
    char tmp[540], n[4][24];
    snprintf(tmp, sizeof tmp, "%s.tmp", k->path);
    for (char *p = tmp + 1; *p; p++)  /* the directories */
        if (*p == '/') { *p = 0; mkdir(tmp, 0700); *p = '/'; }
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    if (k->toggle != 66) { km_key_name(k->toggle, n[0], sizeof n[0]); fprintf(f, "toggle %s\n", n[0]); }
    if (k->auto_on) fprintf(f, "auto on\n");
    for (int i = 0; i < k->n; i++) {
        struct bind *b = &k->b[i];
        for (int j = 0; j < 4; j++) km_key_name(b->key[j], n[j], sizeof n[j]);
        switch (b->type) {
        case B_TAP: fprintf(f, "tap %s %.4f %.4f\n", n[0], b->x, b->y); break;
        case B_HOLD: fprintf(f, "hold %s %.4f %.4f\n", n[0], b->x, b->y); break;
        case B_SWIPE: fprintf(f, "swipe %s %.4f %.4f %.4f %.4f %d\n", n[0], b->x, b->y, b->x2, b->y2, b->ms); break;
        case B_JOY: fprintf(f, "joystick %s %s %s %s %.4f %.4f %.4f\n", n[0], n[1], n[2], n[3], b->x, b->y, b->r); break;
        case B_LOOK: fprintf(f, "look %s %.4f %.4f %.4f %.3f\n", b->key[0] ? "pad-r" : "mouse", b->x, b->y, b->r, b->sens); break;
        case B_STICK: fprintf(f, "stick %s %.4f %.4f %.4f\n", b->key[0] ? "pad-r" : "pad-l", b->x, b->y, b->r); break;
        case B_MACRO:
            fprintf(f, "macro %s", n[0]);
            for (int j = 0; j < b->nm; j++) fprintf(f, " %.4f %.4f %d", b->m[j].x, b->m[j].y, b->m[j].ms);
            fprintf(f, "\n");
            break;
        case B_PINCH: fprintf(f, "pinch %s %.4f %.4f %.4f %.4f %d\n", n[0], b->x, b->y, b->r, b->x2, b->ms); break;
        }
    }
    if (fclose(f) == 0 && rename(tmp, k->path) == 0) k->stamp = mtime(k->path);  /* ours: no reload */
}

/* The next profile of the package (default, then the names of <package>@<name>.conf), written as the active one. */
void km_profile_next(struct kmw *k)
{
    char dir[480], *slash, pre[128], names[16][48], pf[500];
    int n = 1, cur = 0;
    snprintf(dir, sizeof dir, "%s", k->base);
    slash = strrchr(dir, '/');
    if (!slash) return;
    snprintf(pre, sizeof pre, "%s@", slash + 1);
    *slash = 0;
    snprintf(names[0], sizeof names[0], "default");
    DIR *d = opendir(dir);
    for (struct dirent *e; d && (e = readdir(d));) {
        size_t l = strlen(e->d_name);
        if (strncmp(e->d_name, pre, strlen(pre)) || l < strlen(pre) + 6 || strcmp(e->d_name + l - 5, ".conf") || n >= 16) continue;
        snprintf(names[n], sizeof names[n], "%.*s", (int)(l - strlen(pre) - 5), e->d_name + strlen(pre));
        n++;
    }
    if (d) closedir(d);
    for (int i = 1; i < n; i++) if (!strcmp(names[i], k->prof)) cur = i;
    snprintf(pf, sizeof pf, "%s.profile", k->base);
    FILE *f = fopen(pf, "w");
    if (f) { fprintf(f, "%s\n", names[(cur + 1) % n]); fclose(f); }
    release_all(k);
    k->pstamp = -1;
    load(k);
}

void km_redraw(struct kmw *k)
{
    if (k->edit && k->win) keymap_overlay_draw(k->win, km_edit_draw, k);
    else keymap_overlay_forget(k->win);
}

void km_set_edit(struct kmw *k, int on)
{
    release_all(k);
    k->edit = on;
    k->on = !on && k->auto_on && k->n > 0;  /* a pad has no F8 to turn it on again */
    k->cx = k->cy = 0.5;
    k->npt = k->need = k->got = 0;
    k->sel = k->drag = -1;
    sync_lock(k, 1);
    km_redraw(k);
}

int keymap_key(struct window *w, int code, int down)
{
    static int pad_back;  /* Back held: Back+Start is the editor, on a pad with no keyboard */
    if (!w || code < 0 || code >= 1024) return 0;
    struct kmw *k = km_get(w);
    if (code == KM_BACK && down != 2) pad_back = down;
    if (down == 2) return eaten[code];
    if (!down) {
        if (!eaten[code]) return 0;
        eaten[code] = 0;
        if (k->edit) km_edit_pad_up(k, code);
        for (int i = 0; i < k->n; i++) press(k, i, code, 0);
        return 1;
    }
    int ctrl = kb_android_meta() & 0x1000;
    if ((code == KM_START && pad_back) || (k->edit && code == KM_START)) { km_set_edit(k, !k->edit); k->pad = k->edit; km_redraw(k); eaten[code] = 1; return 1; }
    if (code == k->toggle && (ctrl || k->n > 0 || k->on || k->edit)) {  /* a window without a mapping keeps its F8 */
        if (ctrl) km_set_edit(k, !k->edit);
        else { int on = !k->on && !k->edit; km_set_edit(k, 0); k->on = on; sync_lock(k, 1); if (debug_input) fprintf(stderr, "[shell] keymap %s\n", on ? "on" : "off"); }
        eaten[code] = 1;
        return 1;
    }
    if (k->edit) {
        if (km_modifier(code)) return 0;  /* the keyboard's own state keeps them */
        eaten[code] = 1;
        if ((code >= 0x130 && code < 0x140) || (code >= KM_PAD_DU && code <= KM_PAD_DR)) km_edit_pad(k, code);
        else km_edit_key(k, code);
        return 1;
    }
    if (!k->on) return 0;
    int hit = 0;
    for (int i = 0; i < k->n; i++) hit |= press(k, i, code, 1);
    if (hit) eaten[code] = 1;
    return hit;
}

int keymap_button(struct window *w, uint32_t b, int pressed, int x, int y)
{
    if (!w) return 0;
    struct kmw *k = km_get(w);
    if (!k->edit) return keymap_key(w, (int)b, pressed);
    return km_edit_button(k, b, pressed, x, y);
}

/* The pointer moved over the window (content pixels): an editor drag. */
int keymap_pointer(struct window *w, int x, int y)
{
    struct kmw *k = peek(w);
    return k && k->edit && km_edit_motion(k, x, y);
}

/* Locked mouse motion in counts (pointerlock.c): the look finger moves; 1 when the mapping took it. */
int keymap_motion(struct window *w, double dx, double dy)
{
    struct kmw *k = peek(w);
    int hit = 0;
    if (!k || !k->on) return 0;
    for (int i = 0; i < k->n; i++)
        if (k->b[i].type == B_LOOK && !k->b[i].key[0]) { look_move(k, i, dx * k->b[i].sens, dy * k->b[i].sens); hit = 1; }
    return hit;
}

static int bound(struct kmw *k, int code)  /* the axis is a stick of a binding (code 0..1: left, 3..4: right), or a trigger's key */
{
    for (int i = 0; i < k->n; i++) {
        struct bind *b = &k->b[i];
        if (code >= 0x100) {
            if (b->type == B_JOY) { for (int j = 0; j < 4; j++) if (b->key[j] == code) return 1; }
            else if (b->type != B_LOOK && b->type != B_STICK && b->key[0] == code) return 1;
        } else if ((b->type == B_STICK || (b->type == B_LOOK && b->key[0])) && b->key[0] == code) return 1;
    }
    return 0;
}

static void stick_update(struct kmw *k, int s)
{
    double vx = k->sx[s], vy = k->sy[s], mag = hypot(vx, vy);
    int aw, ah;
    window_app_size(k->win, &aw, &ah);
    double m = fmin(aw, ah);
    for (int i = 0; i < k->n && aw > 0 && ah > 0; i++) {
        struct bind *b = &k->b[i];
        if (!((b->type == B_STICK && b->key[0] == s) || (b->type == B_LOOK && b->key[0] == 1 && s == 1))) continue;
        if (mag < 0.2) { if (b->down) km_finger(k, 1, i, k->fx[i], k->fy[i]); b->down = 0; continue; }
        if (b->type != B_STICK) continue;  /* the look finger moves in keymap_tick */
        if (mag > 1) { vx /= mag; vy /= mag; }
        if (!b->down) { km_finger(k, 0, i, b->x, b->y); b->down = 1; }
        km_finger(k, 2, i, b->x + vx * b->r * m / aw, b->y + vy * b->r * m / ah);
    }
}

/* The hat (D-pad) as the keys pad-dup/ddown/dleft/dright: the press and release of the direction that changed; 1 when a binding or the editor takes the axis. */
static int hat_abs(struct window *w, struct kmw *k, int h, int value)
{
    int neg = h ? KM_PAD_DU : KM_PAD_DL, pos = h ? KM_PAD_DD : KM_PAD_DR, v = value < 0 ? -1 : value > 0;
    if (!k->edit && !(k->on && (bound(k, neg) || bound(k, pos)))) return 0;
    if (v != k->hat[h]) {
        if (k->hat[h]) keymap_key(w, k->hat[h] < 0 ? neg : pos, 0);
        k->hat[h] = v;
        if (v) keymap_key(w, v < 0 ? neg : pos, 1);
    }
    return 1;
}

/* A gamepad axis (evdev code, raw value; fd: the device, for the axis range): sticks move the wheel and the look finger, a trigger past half is a key,
 * the hat is four keys. In the editor the left stick moves the cursor and every axis stays away from the app. */
int keymap_abs(struct window *w, int code, int value, int fd)
{
    struct kmw *k = peek(w);
    if (k && (code == ABS_HAT0X || code == ABS_HAT0Y)) return hat_abs(w, k, code == ABS_HAT0Y, value);
    if (k && k->edit) {
        struct input_absinfo ai;
        if ((code == ABS_X || code == ABS_Y) && ioctl(fd, EVIOCGABS(code), &ai) >= 0 && ai.maximum > ai.minimum) {
            double v = (value - (ai.minimum + ai.maximum) / 2.0) / ((ai.maximum - ai.minimum) / 2.0);
            if (code == ABS_X) k->sx[0] = v; else k->sy[0] = v;
        }
        return code == ABS_X || code == ABS_Y || code == ABS_RX || code == ABS_RY || code == ABS_Z || code == ABS_RZ;
    }
    int s = code == ABS_X || code == ABS_Y ? 0 : code == ABS_RX || code == ABS_RY ? 1 : -1, t = code == ABS_Z ? 0 : code == ABS_RZ ? 1 : -1;
    if (!k || !k->on || (s < 0 && t < 0)) return 0;
    int vcode = t == 0 ? KM_PAD_LT : KM_PAD_RT;
    if (!bound(k, s >= 0 ? s : vcode)) return 0;
    struct input_absinfo ai;
    if (ioctl(fd, EVIOCGABS(code), &ai) < 0 || ai.maximum <= ai.minimum) return 0;
    if (s >= 0) {
        double v = (value - (ai.minimum + ai.maximum) / 2.0) / ((ai.maximum - ai.minimum) / 2.0);
        if (code == ABS_X || code == ABS_RX) k->sx[s] = v; else k->sy[s] = v;
        stick_update(k, s);
        return 1;
    }
    int down = (value - ai.minimum) * 2 > ai.maximum - ai.minimum;
    if (down != k->trig[t]) { k->trig[t] = down; keymap_key(w, vcode, down); }
    return 1;
}

int keymap_timeout(void)
{
    int ms = -1;
    for (int i = 0; i < qn; i++) { long long d = q[i].due - now_ms(); if (ms < 0 || d < ms) ms = d > 0 ? (int)d : 0; }
    for (int i = 0; i < MAX_WINDOWS; i++)
        if (kms[i].win && (kms[i].on || kms[i].edit) && (hypot(kms[i].sx[kms[i].edit ? 0 : 1], kms[i].sy[kms[i].edit ? 0 : 1]) >= 0.2) && (ms < 0 || ms > 16)) ms = 16;
    return ms;
}

void keymap_tick(void)
{
    static long long last;
    long long t = now_ms();
    double dt = last && t - last < 100 ? (double)(t - last) : 16;
    last = t;
    qrun();
    for (int w = 0; w < MAX_WINDOWS; w++) {
        struct kmw *k = &kms[w];
        double mag = hypot(k->sx[1], k->sy[1]);
        if (k->win && k->edit && hypot(k->sx[0], k->sy[0]) >= 0.2) km_edit_cursor(k, k->sx[0] * 0.6 * dt, k->sy[0] * 0.6 * dt);  /* 600 px/s at full */
        if (!k->win || !k->on || mag < 0.2) continue;
        for (int i = 0; i < k->n; i++)  /* the right stick's deflection is the camera's speed: 500 px/s at full, times sens */
            if (k->b[i].type == B_LOOK && k->b[i].key[0]) look_move(k, i, k->sx[1] * k->b[i].sens * 0.5 * dt, k->sy[1] * k->b[i].sens * 0.5 * dt);
    }
}

void keymap_enter(struct window *w)
{
    if (!w) return;
    struct kmw *k = km_get(w);
    sync_lock(k, 1);
}

void keymap_leave(void)  /* the keyboard focus left: the fingers lift and the pointer lock goes; the mapping stays on for its window */
{
    struct kmw *k = peek(keyboard_focus);
    if (!k) return;
    release_all(k);
    sync_lock(k, 0);
}

void keymap_window_gone(struct window *w)
{
    keymap_overlay_forget(w);
    struct kmw *k = peek(w);
    if (!k) return;
    qdrop(k);
    memset(k, 0, sizeof *k);
}

/* Test input: the editor's overlay as the PNG the compositor would show (the app's screenshot is SurfaceFlinger's and has no shell overlay). */
int keymap_dump(struct window *w, const char *path)
{
    struct kmw *k = km_get(w);
    if (!k->edit) return -2;
    keymap_overlay_png(w, km_edit_draw, k, path);
    return 0;
}
