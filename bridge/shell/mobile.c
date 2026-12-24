/* Window style and density. Desktop style: a floating window under apklayer's title bar (decor.c). Mobile style: maximized in the work
 * area, no title bar, Android's navigation bar over the bottom of the content (navbar.c), told to the app as its navigation bar inset.
 * WM_AUTO picks mobile in a mobile session (Lomiri, Phosh, Plasma Mobile, Sailfish), desktop in a desktop one (Plasma, GNOME, ...), else by
 * the output's size (a phone-sized one is mobile).
 * Density: on a handheld (the output's physical size says so) the app gets the Android density bucket nearest the panel's real dpi, as a
 * phone's own ro.sf.lcd_density is (a 6.1" 720x1560 panel: 282 dpi -> 280; 6.4" 1080x2400: 411 -> 420), so apps have the size they have
 * on an Android phone; elsewhere 160 * the compositor's scale, desktop logical pixels being Android's dp. */
#include "shell.h"
#include <math.h>
#include <strings.h>

/* The largest output's physical size, or APKLAYER_OUTPUT_MM=<w>x<h> (a phone simulated on a desktop compositor, tests/vm/mobile.py). */
static void output_mm(int *w, int *h)
{
    const char *sim = getenv("APKLAYER_OUTPUT_MM");
    *w = output_mm_w; *h = output_mm_h;
    if (sim && sscanf(sim, "%dx%d", w, h) != 2) *w = *h = 0;
}

/* The largest output's mode in pixels, or APKLAYER_OUTPUT_PX=<w>x<h> with the physical size above (tests/vm/mobile.py). */
static void output_px(int *w, int *h)
{
    const char *sim = getenv("APKLAYER_OUTPUT_PX");
    *w = output_px_w; *h = output_px_h;
    if (sim && sscanf(sim, "%dx%d", w, h) != 2) *w = *h = 0;
}

/* The physical density of a handheld's panel (dpi), 0 when the output is not one (a monitor, a laptop) or reports no usable size. */
static double handheld_dpi(void)
{
    int mw, mh;
    int pw, ph;
    output_mm(&mw, &mh);
    output_px(&pw, &ph);
    if (mw < 20 || mh < 20 || pw <= 0 || ph <= 0) return 0;  /* none, or a placeholder (1x1, 16x9 "mm") */
    double inches = hypot(mw, mh) / 25.4;
    if (inches < 3 || inches > 9.5) return 0;  /* beyond a small tablet: a desktop screen, its logical pixels are the user's chosen size */
    /* pixels per mm alike on both axes, whichever way the mode is turned against the panel: else the size is made up */
    double a = (double)pw / mw, b = (double)ph / mh, c = (double)ph / mw, d = (double)pw / mh;
    if (fabs(a - b) > 0.2 * fmax(a, b) && fabs(c - d) > 0.2 * fmax(c, d)) return 0;
    return hypot(pw, ph) / inches;
}

/* Android's density buckets (DisplayMetrics.DENSITY_*): the one nearest the panel's dpi. */
static int bucket(double dpi)
{
    static const int dpis[] = { 120, 140, 160, 180, 200, 213, 220, 240, 260, 280, 300, 320, 340, 360, 400, 420, 440, 450, 480, 560, 600, 640 };
    int best = dpis[0];
    for (size_t i = 0; i < sizeof dpis / sizeof dpis[0]; i++) if (fabs(dpis[i] - dpi) < fabs(best - dpi)) best = dpis[i];
    return best;
}

int display_density(int scale)
{
    double dpi = handheld_dpi();
    const char *xft = getenv("APKLAYER_XFT_DPI");  /* 12to11 (cli/nested.cpp): X scales windows by whole numbers only, a 150 % desktop is in Xft.dpi */
    if (xft && atoi(xft) > 0) return 160 * atoi(xft) / 96;
    return dpi > 0 ? bucket(dpi) : 160 * (scale > 0 ? scale : 100) / 100;
}

/* A mobile shell's session: its desktop names, or Sailfish's release file (lipstick sets none). */
static int mobile_session(void)
{
    static const char *names[] = { "lomiri", "unity8", "ubuntu-touch", "phosh", "plasma-mobile", "plasmamobile", "sailfish", "lipstick", "gnome-mobile" };
    const char *vars[] = { getenv("XDG_CURRENT_DESKTOP"), getenv("XDG_SESSION_DESKTOP"), getenv("DESKTOP_SESSION") };
    for (size_t v = 0; v < 3; v++) {
        if (!vars[v]) continue;
        char list[256];
        snprintf(list, sizeof list, "%s", vars[v]);
        for (char *save = NULL, *t = strtok_r(list, ":", &save); t; t = strtok_r(NULL, ":", &save))
            for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) if (!strcasecmp(t, names[i])) return 1;
    }
    const char *plasma = getenv("PLASMA_PLATFORM");  /* Plasma Mobile: KDE desktop, "phone:handset" */
    return (plasma && !strncmp(plasma, "phone", 5)) || access("/etc/sailfish-release", F_OK) == 0;
}

/* A desktop shell's session (KDE Plasma, GNOME, ...; a mobile one answered first): its window manager stacks and moves windows, so a small
 * high-dpi panel (a 8" 1600x2560 tablet-PC under Plasma, issue #8) is still a desktop. A simulated phone (APKLAYER_OUTPUT_MM) is not. */
static int desktop_session(void)
{
    static const char *names[] = { "kde", "gnome", "gnome-classic", "gnome-flashback", "xfce", "x-cinnamon", "cinnamon", "mate", "lxqt", "lxde",
                                   "budgie", "budgie-desktop", "unity", "cosmic", "pantheon", "deepin" };  /* not bare compositors: sway also runs Sxmo on phones */
    if (getenv("APKLAYER_OUTPUT_MM")) return 0;
    const char *vars[] = { getenv("XDG_CURRENT_DESKTOP"), getenv("XDG_SESSION_DESKTOP"), getenv("DESKTOP_SESSION") };
    for (size_t v = 0; v < 3; v++) {
        if (!vars[v]) continue;
        char list[256];
        snprintf(list, sizeof list, "%s", vars[v]);
        for (char *save = NULL, *t = strtok_r(list, ":", &save); t; t = strtok_r(NULL, ":", &save))
            for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) if (!strcasecmp(t, names[i])) return 1;
    }
    return 0;
}

int display_mobile(void)
{
    if (mobile_session()) return 1;
    if (desktop_session()) return 0;  /* the density still follows the panel (display_density) */
    if (handheld_dpi() > 0) return 1;
    int mw, mh;
    output_mm(&mw, &mh);
    int shortest = output_mode_w < output_mode_h ? output_mode_w : output_mode_h;
    return mw <= 0 && shortest > 0 && shortest < 600;  /* no physical size: a logical width below Android's sw600dp (a tablet's) */
}

/* The bar's pixels to the window's owner, which composes them (navbar.h, MSG_NAVBAR_PIXELS). */
static void nav_send(void *ctx, int fd, int pw, int ph)
{
    struct window *w = ctx;
    send_msg_fd(w->client, MSG_NAVBAR_PIXELS, (int32_t[]){ w->id, pw, ph }, 3, fd);
}

/* The density and the navigation bar height (Android's 48 dp at that density) of w at its scale. */
static void metrics(struct window *w)
{
    int s = window_scale(w);
    w->dpi = display_density(s);
    int px = (48 * w->dpi + 80) / 160;
    w->nav_h = W_NAVBAR(w) && (w->nav.surface || w->nav.remote) ? (px * 100 + s / 2) / s : 0;
}

void window_set_mode(struct window *w, int mode)
{
    w->mode = mode;
    int mobile = mode == WM_MOBILE || (mode == WM_AUTO && display_mobile()), bar = !mobile && !w->ssd, was_mobile = w->mobile;
    /* the navigation bar on a desktop window: where the compositor draws the title bar (it has no Back button), or when asked for */
    int deskbar = !mobile && w->toplevel && (w->navbar_pref == NB_ON || (w->navbar_pref == NB_AUTO && w->ssd));
    int created = w->styled;
    if (created && mobile == w->mobile && bar == !!w->decor.surface && deskbar == w->deskbar) { window_display_changed(w); return; }
    pointer_forget_window(w);
    if (created) fprintf(stderr, "[shell] %s: %s style%s\n", w->title, mobile ? "mobile" : "desktop", bar || mobile ? "" : ", the compositor's title bar");
    if (mobile) {
        decor_destroy(&w->decor);
        if (!w->nav.surface && !w->nav.remote) navbar_create(&w->nav, w->surface);
        if (w->nav_layer) navbar_set_remote(&w->nav, nav_send, w);
    } else {
        if (deskbar && !w->nav.surface) navbar_create(&w->nav, w->surface);
        else if (!deskbar) navbar_destroy(&w->nav);
        if (!bar) decor_destroy(&w->decor);
        else if (!w->decor.surface) {
            decor_create(&w->decor, w->surface);
            w->decor.dark = w->dark;
            decor_set_title(&w->decor, w->label);
        }
    }
    w->mobile = mobile;
    w->deskbar = deskbar;
    w->styled = 1;
    if (created) fprintf(stderr, "[shell] %s: navigation bar %s\n", w->title, W_NAVBAR(w) ? "on" : "off");
    metrics(w);
    if (w->toplevel) {
        xdg_toplevel_set_min_size(w->toplevel, 160, 160 + W_BAR(w));
        if (mobile) xdg_toplevel_set_maximized(w->toplevel);  /* the work area; the compositor's configure brings its size */
        else if (created && was_mobile && w->maximized) xdg_toplevel_unset_maximized(w->toplevel);
    }
    if (!w->configured) return;  /* the first configure lays it out */
    window_layout(w);
    wl_surface_commit(w->surface);
    window_send_configure(w);
}

void window_display_changed(struct window *w)
{
    if (w->mode == WM_AUTO && w->styled && w->mobile != display_mobile()) { window_set_mode(w, WM_AUTO); return; }
    metrics(w);
    int opw, oph, os;
    window_output(w, &opw, &oph, &os);  /* a hotplug or a mode change reaches the app now (its display's size), not at its next configure */
    if (!w->configured || (w->told_dpi == w->dpi && w->told_nav == window_nav(w) && w->told_scale == window_scale(w) && w->told_px_w == opw && w->told_px_h == oph)) return;
    window_layout(w);
    wl_surface_commit(w->surface);
    window_send_configure(w);
}

void window_nav_visible(struct window *w, int visible)
{
    if (w->nav_hidden == !visible) return;
    w->nav_hidden = !visible;
    fprintf(stderr, "[shell] %s: navigation bar %s\n", w->title, visible ? "shown" : "hidden");
    if (!w->configured || !W_NAVBAR(w)) return;
    window_layout(w);
    wl_surface_commit(w->surface);
    if (w->turn) window_send_configure(w);  /* turned, the bar is beside the app's content (geometry.c): its width changes */
}

/* Android's fullscreen (the app hid the status bar): the compositor's fullscreen state, which brings the output's size and hides its panels
 * (GNOME's top bar, Lomiri's indicators); its configure drops our title bar (W_BAR). Leaving it, a mobile window is maximized again and
 * a floating one gets its size back (geometry.c). wl_shell (Lipstick) shows every window full screen already. */
void window_set_fullscreen(struct window *w, int on)
{
    if (w->want_fullscreen == !!on) return;
    w->want_fullscreen = !!on;
    fprintf(stderr, "[shell] %s: fullscreen %s\n", w->title, on ? "on" : "off");
    if (!w->toplevel) return;
    if (on) xdg_toplevel_set_fullscreen(w->toplevel, NULL);
    else {
        xdg_toplevel_unset_fullscreen(w->toplevel);
        if (w->mobile) xdg_toplevel_set_maximized(w->toplevel);
    }
}

/* The default (owner, 2026-12-24): maximized on a PC (x86) and on a tablet, a device with a touchscreen (a phone's windows are in the mobile style, maximized anyway); at the
 * app's own size on other ARM computers */
static int opens_maximized(void)
{
#if defined(__x86_64__) || defined(__i386__)
    return 1;
#else
    return seat_touch;
#endif
}

/* How a new window opens (setting window-open), asked before its first commit: the first configure brings the size. dialog: a question over an app's window */
void window_open_state(struct window *w, int open, int dialog)
{
    if (!w->toplevel) return;
    if (open == WO_AUTO) open = opens_maximized() && !dialog ? WO_MAXIMIZED : WO_NORMAL;
    if (open == WO_MAXIMIZED && !w->mobile) xdg_toplevel_set_maximized(w->toplevel);  /* mobile style is maximized already */
    else if (open == WO_FULLSCREEN) { w->keep_fullscreen = 1; window_set_fullscreen(w, 1); }
}

/* The window's owner can compose the bar: without subsurfaces (Lipstick) it does, and the app gets the bar's inset. */
void window_nav_layer(struct window *w)
{
    if (w->nav_layer) return;
    w->nav_layer = 1;
    if (!w->mobile) return;
    navbar_set_remote(&w->nav, nav_send, w);
    if (w->nav.remote) fprintf(stderr, "[shell] %s: navigation bar composed by the display (no subsurfaces)\n", w->title);
    window_display_changed(w);
}

void window_nav_action(struct window *w, int button)
{
    if (debug_input) fprintf(stderr, "[shell] navigation bar %s\n", button == NAV_BACK ? "back" : "bar");
    if (button == NAV_BACK) window_send_back(w, 1);
}

/* --display-info: what apps get on this display, for the stack's ro.sf.lcd_density (cli/stack.cpp). */
int print_display_info(void)
{
    int mw, mh;
    output_mm(&mw, &mh);
    printf("density %d\nmobile %d\noutput %dx%d px %dx%d mm scale %d%%\n", display_density(output_scale), display_mobile(),
           output_px_w, output_px_h, mw, mh, output_scale);
    return 0;
}
