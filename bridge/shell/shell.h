#ifndef APKLAYER_SHELL_H
#define APKLAYER_SHELL_H

/*
 * apklayer-shell: the per-session Wayland side of apklayer (PLAN archive D6/D7).
 *
 * App processes (any JVM arch, pure Java) connect to $XDG_RUNTIME_DIR/apklayer/shell.sock.
 * Each app window is one xdg_toplevel. Its pixels live in a file the app creates (two
 * width*height*4 ARGB buffers); the shell maps the same file into a wl_shm_pool, so frames are
 * handed to the compositor without copying. A buffer goes back to the app on wl_buffer.release.
 *
 * Wire format: little-endian {u32 type, u32 payload_len, payload}.
 *   app -> shell   1 HELLO          {i32 pid} utf8 package [\0 requesting package for hub dialogs]
 *                  2 WINDOW_CREATE  {i32 id, i32 w, i32 h} utf8 "shm-path\0title"
 *                  3 FRAME          {i32 id, i32 buf, i32 x, i32 y, i32 w, i32 h}  (damage rect)
 *                  4 WINDOW_DESTROY {i32 id}
 *                  6 TEXT_INPUT     {i32 id, i32 enabled}: a text field gained/lost focus (IME on/off)
 *                  8 DMABUF_FRAME   {i32 id, buf(0..7), fourcc, w, h, nplanes, mod_lo, mod_hi, stride[4], offset[4], damage x,y,w,h[, flags: bit 0 the render filter]}
 *                                   + nplanes dmabuf fds as SCM_RIGHTS. First use of `buf` creates the buffer from the fds (the
 *                                   shell keeps it); nplanes = 0 shows the buffer already created. The window is created with
 *                                   WINDOW_CREATE and an EMPTY shm path (a dmabuf-only window). Zero copy: the compositor gets the
 *                                   dmabufs through zwp_linux_dmabuf_v1.
 *                 14 GRALLOC_FRAME  {i32 id, buf(0..7), w, h, stride (pixels), android format, usage (low 32 bits), num_fds, num_ints,
 *                                   damage x,y,w,h, ints[num_ints]} + num_fds fds as SCM_RIGHTS: a device gralloc buffer's native_handle
 *                                   (Halium: wlegl.c, through libhybris's android_wlegl). As DMABUF_FRAME: first use of `buf` creates
 *                                   the buffer, num_fds = num_ints = 0 shows it again; released with 114 DMABUF_RELEASE.
 *                  7 VSYNC_REQUEST  {i32 id}: tell me when the compositor shows the next frame of this window
 *                  5 CLIPBOARD_SET  utf8 text: the app copied something; the shell owns the selection
 *                 60 CLIPBOARD_SET_RICH  {u32 text len} utf8 text, html path "\0" image mime "\0" image path "\0" text path "\0" files dir "\0" (empty strings
 *                                   when absent; the last two may be missing): a copy with HTML, an image, a text over 50 KB (file) and/or files (a
 *                                   files-* directory of them, offered as text/uri-list). The bodies travel as files in $XDG_RUNTIME_DIR (or /tmp)/apklayer-clip-<uid>/ (0700), which
 *                                   the shell reads and unlinks; a path outside that directory is refused (clipboard_rich.c)
 *                 63 PRIMARY_SET    utf8 text: the app's text selection; the shell owns the primary selection (primary.c)
 *                 11 TEST_INPUT     {i32 kind, a, b, c} utf8 window "\0" utf8 text: test input into a window (testinput.c, only with
 *                                   APKLAYER_TEST_INPUT=1); answered with 115 TEST_DONE {i32 result}
 *   shell -> app 101 INPUT          {i32 id, i32 type, i32 a, i32 b}
 *                    type 0/1/2 = MotionEvent DOWN/UP/MOVE at (a, b); 3 = hover move, 4 = right click (long press); 100 = key (evdev a, pressed b)
 *                103 CLOSE          {i32 id}
 *                104 RELEASE        {i32 id, i32 buf}
 *                105 KEY            {i32 id, i32 action(0 down,1 up), i32 android keycode,
 *                                    i32 unicode (UTF-32), i32 android meta}  (xkb-translated, P2)
 *                106 SCROLL         {i32 id, i32 x, i32 y, i32 vscroll*10000, i32 hscroll*10000, i32 android meta}
 *                                    (x,y in buffer pixels; scroll in notches, fractions for hi-res wheels and touchpads, +vscroll = up)
 *                117 TABLET         {i32 id, i32 android action (0 down, 1 up, 2 move, 7 hover move, 9 hover enter, 10 hover exit), i32 x, i32 y (pixels),
 *                                    i32 tool (Android TOOL_TYPE_*), i32 buttons (Android BUTTON_STYLUS_*), i32 pressure*10000, i32 distance*10000,
 *                                    i32 tilt x deg*100, i32 tilt y deg*100, i32 rotation deg*100, i32 slider*10000}  (tablet.c)
 *                111 TOUCH          {i32 id, i32 action(0 down,1 up,2 move,3 cancel), i32 finger, i32 x, i32 y}  (pixels)
 *                110 IME            {i32 id, i32 delete_before, i32 delete_after} utf8 commit "\0" utf8 preedit
 *                109 CLIPBOARD      utf8 text: the system selection changed (a text-only selection, < 60 KB)
 *                130 CLIPBOARD_RICH the same for a selection with HTML and/or an image: the body of 60; the shell wrote the files into the
 *                                   directory above, the app reads and unlinks them (HTML <= 4 MB, image <= 16 MB)
 *                131 DROP           {i32 id, i32 x, i32 y} (pixels) + the body of 130: a drag from the desktop was dropped here
 *                133 PRIMARY_PASTE  {i32 id, i32 x, i32 y} (pixels) utf8 text: a middle click here; the primary selection's text
 *                108 STATE          {i32 id, i32 flags}  bit0 = window active (focused), bit1 = minimized
 *                                    (apps pause on !active, stop on minimized, resume on active)
 *                114 DMABUF_RELEASE {i32 id, buf}: the compositor is done with that dmabuf buffer (it may be drawn into again)
 *                112 DISPLAY        {i32 refresh in mHz}: the window's output rate, or the active output for the timing anchor
 *                113 VSYNC          {i32 id, i32 ms}: answer to VSYNC_REQUEST, the compositor's frame callback time (ms)
 *                107 CONFIGURE      {i32 id, i32 logical w, i32 logical h, i32 scale*100, i32 density dpi, i32 navigation bar px, i32 mobile style,
 *                                    i32 output w px, i32 output h px, i32 keyboard px}
 *                                    the app renders w*scale x h*scale pixels and re-sends
 *                                    WINDOW_CREATE with the same id to rebuffer in place; density: the dpi the app's resources take
 *                                    (160 * scale on a desktop, the handheld's physical density bucket: mobile.c); navigation bar: the
 *                                    bottom inset the shell's navigation bar covers in mobile style (navbar.c), 0 without one; keyboard:
 *                                    the app pixels the host's on-screen keyboard covers at the bottom (maliit.c), the app's IME inset
 *   app -> shell  15 WINDOW_MODE    {i32 id, i32 mode[, i32 navbar[, i32 open]]}: 0 auto, 1 desktop (floating, title bar), 2 mobile (maximized, navigation bar);
 *                                   navbar: 0 auto, 1 on, 2 off: the navigation bar on a desktop window (auto: where the compositor draws the title bar);
 *                                   open: 0 normal, 1 maximized, 2 fullscreen: how windows created after it open;
 *                                   sent before WINDOW_CREATE it sets the new window's style, later it switches it (mobile.c)
 *                 16 NAVBAR         {i32 id, i32 visible}: the app shows or hides the navigation bar (immersive mode)
 *                 18 FULLSCREEN     {i32 id, i32 on}: the app hides (1) or shows (0) the status bar, Android's fullscreen: the shell asks the
 *                                   compositor for a fullscreen window (xdg_toplevel.set_fullscreen) and leaves it again
 *                 17 NAVBAR_LAYER   {i32 id}: the window's owner (the virtual display, aosp/hals/graphics/vdisplay) composes the navigation bar
 *                                   into its frames; used where the compositor has no wl_subcompositor (Lipstick), answered with
 *   shell -> app 116 NAVBAR_PIXELS  {i32 id, i32 w, i32 h} + a memfd (w x h px XRGB8888, SCM_RIGHTS): the bar to show over the bottom of
 *                                   the frame, sent on every change (size, theme, a held button); 0 x 0 and no fd: hidden
 */

#define _GNU_SOURCE
#include "damage.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#include <time.h>
#include <xkbcommon/xkbcommon.h>
#include <wayland-client.h>
#include <wayland-cursor.h>
#include "xdg-shell-client-protocol.h"
#include "cursor-shape-v1-client-protocol.h"
#include "linux-dmabuf-v1-client-protocol.h"
#include "viewporter-client-protocol.h"
#include "fractional-scale-v1-client-protocol.h"
#include "decor.h"
#include "navbar.h"
enum { MSG_HELLO = 1, MSG_WINDOW_CREATE, MSG_FRAME, MSG_WINDOW_DESTROY,
       MSG_INPUT = 101, MSG_CLOSE = 103, MSG_RELEASE = 104,
       MSG_KEY = 105, MSG_SCROLL = 106, MSG_CONFIGURE = 107, MSG_STATE = 108, MSG_CLIPBOARD = 109, MSG_IME = 110, MSG_TOUCH = 111, MSG_DISPLAY = 112, MSG_VSYNC = 113, MSG_DMABUF_RELEASE = 114 };
#define MSG_DMABUF_FRAME 8
#define MSG_GRALLOC_FRAME 14
#define MSG_ATTACH_INPUT 9   /* app -> shell: {own window id, title of the window whose input, state and size this app takes over} */
#define DBUF_MAX 8
#define CLIENT_MAX_FDS 16
#define MSG_WINDOW_SIZE 10   /* app -> shell: {own window id, logical w, h}: the app's activity is fixed to this shape (orientation); the shell fits it to the screen and answers with CONFIGURE (0 x 0: no fixed orientation) */
#define MSG_VSYNC_REQUEST 7
#define MSG_TEST_INPUT 11    /* test -> shell (testinput.c) */
#define MSG_TEST_DONE 115    /* shell -> test: {i32 result} */
#define MSG_DECOR_DARK 13    /* app -> shell: {own window id, 1 light | 2 dark}: the instance's colour scheme (its host settings), for the title bar */
#define MSG_WINDOW_MODE 15   /* app -> shell: {own window id, WM_*[, NB_*[, WO_*]]} (mobile.c) */
#define MSG_NAVBAR 16        /* app -> shell: {own window id, visible}: the app's navigation bar visibility (immersive mode) */
#define MSG_FULLSCREEN 18    /* app -> shell: {own window id, on}: the app went fullscreen or left it (mobile.c) */
#define MSG_NAVBAR_LAYER 17  /* app -> shell: {own window id}: the window's owner composes the navigation bar (mobile.c) */
#define MSG_NAVBAR_PIXELS 116 /* shell -> app: {id, w, h} + memfd: that bar's pixels */
#define MSG_LAYOUT 118        /* shell -> app: {i32 id} + utf8 language tag of the keyboard layout in use (keyboard.c): the input method subtype */
#define MSG_TABLET 117        /* shell -> app: a pen's event (tablet.c) */
#define MSG_PAD_DEVICE 119    /* shell -> app: {i32 dev, i32 added (0: removed, nothing follows), vendor, product, version, naxes, has rumble, {code, min, max, flat, value}[naxes]} utf8 name (gamepad.c) */
#define MSG_PAD_EVENT 120     /* shell -> app: {i32 dev, {i32 evdev type, code, value}*}: EV_KEY, EV_ABS and SYN_REPORT of a gamepad, to the focused window's app */
#define MSG_DROP 131          /* shell -> app: {i32 id, x, y px} + the body of 130: a drag and drop from the desktop was dropped on the window (clipboard.c) */
#define MSG_DRAG 132          /* shell -> app: {i32 id, over, x, y px} utf8 mime type: a drag from the desktop is over the window (over 0: it left or dropped) */
#define MSG_POINTER_CAPTURE 20 /* app -> shell: {own window id, on}: View.requestPointerCapture (pointerlock.c) */
#define MSG_MOUSE 121         /* shell -> app: {id, MOUSE_*, a, b, x, y}: motion: a, b = captured deltas * 100; button: a = evdev code, b = pressed, x, y px */
enum { MOUSE_MOTION = 0, MOUSE_BUTTON = 1, MOUSE_CAPTURE_LOST = 2 /* no capture on this compositor */ };
#define MSG_PAD_RUMBLE 19     /* app -> shell: {i32 dev, strong 0..65535, weak 0..65535, ms (0: stop)} */
enum { WM_AUTO = 0, WM_DESKTOP = 1, WM_MOBILE = 2 };
enum { WO_NORMAL = 0, WO_MAXIMIZED = 1, WO_FULLSCREEN = 2, WO_AUTO = 3 };  /* how a window opens (setting window-open); auto: window_open_state */
enum { NB_AUTO = 0, NB_ON = 1, NB_OFF = 2 };  /* the navbar setting: a desktop window gets the navigation bar when the compositor draws its title bar (auto), always, never */
#define KEYMETA_NAVBAR 0x40000000  /* MSG_KEY meta bit: the Back key is a navigation bar press (the host gives a haptic tick) */
#define MSG_GAMEMODE 22      /* `apklayer run|gamemode` -> shell: {i32 on}: windows are (not) fullscreen from now on, the running ones too (window.c) */
#define MSG_ACTIVATE 12     /* `apklayer run` of a running app -> shell: {utf8 window title "\0" utf8 xdg-activation token or ""} (activation.c) */
/* TEST_INPUT kinds: focus; key {evdev, down}; pointer {x, y, button (0 move, +code press, -code release)}; touch {action, x, y};
 * text {preedit} + utf8; resize {logical w, h}; scale {percent}: the compositor's preferred scale;
 * maximize {on, w, h}: the compositor's (un)maximize to window geometry w x h (0 = the size is the client's); close: the compositor's close
 * (xdg_toplevel.close, Lipstick's qt_extended_surface.close); ime {app px}: the host keyboard's area as maliit.c sets it. x, y: logical content pixels, y < 0 = the title bar. */
enum { TEST_FOCUS, TEST_KEY, TEST_POINTER, TEST_TOUCH, TEST_TEXT, TEST_RESIZE, TEST_SCALE, TEST_MAXIMIZE, TEST_CLOSE, TEST_IME, TEST_OUTPUT, TEST_LAYOUT,
       TEST_WHEEL /* {dx, dy, flags}: pointer_inject_wheel */, TEST_PEN /* text: tablet_inject */, TEST_SUSPEND /* {on}: window_inject_suspend */, TEST_OVERLAY /* text: keymap_dump */ };
#define MSG_TEXT_INPUT 6
/* app -> shell uses type 5 for MSG_CLIPBOARD_SET (text); shell -> app 109 pushes the selection */
#define MSG_CLIPBOARD_SET 5
#define MSG_PREPARE 23       /* `apklayer run` -> shell: {i32 bit 0 neural, bit 1 Feather upscales, bit 2 Feather generates}: an app with frame generation starts, prepare it now (sharpen_win_ahead) */
#define MSG_CLIPBOARD_SET_RICH 60  /* app -> shell: text, HTML and an image by files (clipboard_rich.c) */
#define MSG_DRAG_OUT 61         /* app -> shell: the body of 60: the app's own drag left its window with the button held, it goes on as a desktop drag */
#define MSG_DRAG_ICON 62        /* app -> shell, before 61: {i32 w, h, hot x, hot y} + path of premultiplied RGBA pixels (dragicon.c) */
#define MSG_CLIPBOARD_RICH 130     /* shell -> app: the same for the system selection */
#define MSG_PRIMARY_SET 63        /* app -> shell: utf8 text (primary.c) */
#define MSG_PRIMARY_PASTE 133     /* shell -> app: {i32 id, x, y px} utf8 text: paste it at (x, y) */
enum { EV_DOWN = 0, EV_UP = 1, EV_MOVE = 2, EV_HOVER = 3, EV_SECONDARY = 4, EV_KEY = 100 };
#define MAX_CLIENTS 32
#define MAX_WINDOWS 64
#define NBUF 2
struct client {
    int fd, pid;
    int stalled;               /* its socket was full and it did not drain it (client_send in client.c) */
    uint8_t *pend;             /* messages waiting for the socket to drain, in order (client_flush) */
    size_t pend_len, pend_cap;
    int refresh_mhz;           /* last output rate sent to this client */
    char pkg[128];
    int foreign, known;        /* runs as another user (a sandboxed app); its HELLO named its own package */
    char dialog_app[256];
    size_t last_clipboard_len;
    char *last_clipboard; /* per receiving JVM; focus changes must not suppress delivery */
    uint64_t last_rich_sig; /* clip_sig of the last rich clip exchanged with this JVM (echo suppression), 0 after plain text */
    uint8_t rx[65536];
    size_t rx_len;
    int fds[CLIENT_MAX_FDS];   /* fds received with SCM_RIGHTS, consumed in order by the messages that declare them */
    int nfds;
    char attach_title[64];     /* MSG_ATTACH_INPUT waiting for a window of that title to appear */
    int attach_id;
    int dark;                  /* MSG_DECOR_DARK: 0 not said (the bar keeps the desktop's), 1 light, 2 dark */
    int window_mode;           /* MSG_WINDOW_MODE before its window exists: WM_* + 1 of the windows it creates or takes over, 0 = not said */
    int navbar_pref;           /* MSG_WINDOW_MODE: the instance's navbar setting for a desktop window (NB_*) */
    int window_open;           /* MSG_WINDOW_MODE: how the windows it creates open (WO_*) */
};
struct window {
    struct client *client;
    int id, w, h, configured;   /* w,h: pixels of the shown buffer */
    int scale;                  /* percent: buffer pixels per logical pixel of what is shown (logs), set by window_layout */
    int shown_lw;               /* the logical width those w pixels are shown at (window_px), 0 = no layout yet */
    unsigned outputs;           /* the outputs the surface is on (wl_surface.enter/leave), a bit per registry.c slot */
    int pref_scale120;          /* the same in 120ths as the compositor sent it (0 = unknown): the buffer the compositor expects is round(logical * this / 120) */
    int sharpl;                    /* the app's render-sharpness (DMABUF_FRAME flags bits 11-13: 0 default, 1 off, 2 low, 3 medium, 4 high) */
    int pref_scale;             /* percent: the compositor's preferred scale for this surface (wp_fractional_scale_v1), 0 = output_scale */
    int told_scale;             /* scale last announced to the app */
    int cfg_w, cfg_h;           /* logical content size (window geometry less the title bar) the app was told, 0 = not yet */
    int pre_w, pre_h;           /* content size before an orientation request turned the window: the way back restores it exactly (fit_size rounds) */
    int open_w, open_h;         /* the size its WINDOW_CREATE asked for: the floating size of a window opened maximized or fullscreen */
    int float_w, float_h;       /* content size before a maximize/fullscreen/tile: restored when the compositor leaves the size to us */
    int lock;                   /* the top activity's fixed orientation (MSG_WINDOW_SIZE): 1 landscape, 2 portrait, 0 none */
    int turn;                   /* mobile style: the app turned against the window, degrees (90, 270; 0 none): the display owner composes it so (geometry.c) */
    int comp_w, comp_h;         /* the window geometry of the compositor's last toplevel configure (0 x 0: none yet): a floating one that repeats it may predate our reshape */
    int bounds_w, bounds_h;     /* xdg_toplevel.configure_bounds: the largest window geometry that fits the work area, 0 = unknown */
    int maximized, activated;   /* xdg toplevel states (maximized: also fullscreen) */
    int fullscreen;             /* the compositor's fullscreen state: no title bar */
    int want_fullscreen;        /* the app asked for fullscreen (MSG_FULLSCREEN) */
    int keep_fullscreen;        /* opened fullscreen by the setting: the app does not leave it, only F11 or the desktop does */
    int test_focus;             /* test input set its activation (testinput.c): the desktop's activation changes are ignored from then on */
    int constrained;            /* maximized, fullscreen or tiled: the compositor decides the size */
    int resized, state_changed; /* what the toplevel configure changed, applied at the xdg_surface configure (geometry.c) */
    int framed;                 /* the app has presented a frame (the splash is gone) */
    long long nudge_ms;         /* wlegl.c: the second commit of the last gralloc frame is due, 0: none */
    struct wp_viewport *viewport;            /* buffer -> logical size (any scale, fractional included) */
    struct wp_fractional_scale_v1 *fscale;
    int text_input_enabled;
    char *sur_text;              /* the field's text as the host last reported it, with the cursor's byte offset: converts delete_surrounding_text (kept while the window has no input focus) */
    size_t sur_cursor;
    int cur_x, cur_top, cur_bottom; /* the text cursor in the app's pixels (bottom 0: not reported yet) */
    int ime_hidden;              /* the app asked to hide the keyboard (hideSoftInputFromWindow): text-input-v3 disabled until a show or a new field */
    int input_type, ime_options; /* the focused field's EditorInfo (MSG_TEXT_INPUT): the keyboard's layout and Enter key */
    int ime_px;                 /* app pixels the host's on-screen keyboard covers at the bottom (maliit.c): the app's IME inset (CONFIGURE) */
    int minimized;              /* set by our Minimize button, cleared when the window is activated again; also while the compositor suspends the window */
    int suspended;              /* xdg_toplevel's suspended state (xdg_wm_base v6): the compositor does not show the window (minimized, another desktop) */
    int suspend_min;            /* minimized was set by the suspended state (not by our button): cleared when the window is shown again */
    int shown_once;             /* a configure without the suspended state came: only then does a suspend stop the app */
    int wm_caps;                /* xdg_toplevel.wm_capabilities (v5) as bits 1 << XDG_TOPLEVEL_WM_CAPABILITIES_*, -1 unknown (all assumed) */
    struct decor decor;         /* title bar subsurface (desktop style without server-side decorations only) */
    struct zxdg_toplevel_decoration_v1 *deco;  /* decoration.c */
    int ssd;                    /* the compositor draws the title bar (decoration.c): no bar of ours */
    int styled;                 /* window_set_mode has applied a style (mobile.c) */
    int mode;                   /* WM_* asked for (WM_AUTO: by the session and the output, mobile.c) */
    int mobile;                 /* mobile style: maximized, no title bar, a navigation bar over the content's bottom (navbar.c) */
    struct navbar nav;
    int deskbar;                /* a floating (desktop style) window has the navigation bar too (mobile.c: server-side decorations, setting navbar) */
    int navbar_pref;            /* NB_AUTO, NB_ON, NB_OFF */
    int nav_hidden;             /* the app hid the navigation bar (immersive) */
    int nav_h;                  /* logical height of the navigation bar, 0 without one */
    int nav_layer;              /* the window's owner composes the bar (MSG_NAVBAR_LAYER): used without subsurfaces */
    struct wl_output *out;      /* the output the surface is on (wl_surface.enter), NULL = unknown: the largest one (registry.c) */
    int told_px_w, told_px_h;   /* the screen size (that output, in pixels) the app was last told */
    int dpi, told_dpi, told_nav;/* density the app is told (mobile.c), and what it was last told */
    char label[64];             /* the app's name: the title bar's text */
    int dark;                   /* the bars' colour scheme: the desktop's, then the instance's (window_set_dark) */
    int last_click_ms;          /* double click on the title bar = maximize */
    int bar_hover;              /* DECOR_* under the pointer, DECOR_NONE if none */
    struct wl_surface *surface;
    struct xdg_surface *xdg_surface;
    struct xdg_toplevel *toplevel;
    struct wl_shell_surface *shell_surface;  /* instead of the two above where the compositor has no xdg-shell (wlshell.c) */
    int tf;                     /* wl_shell: the wl_output transform the window is turned to (wlshell.c), 0 none */
    struct qt_extended_surface *qt_ext;      /* with it, Lipstick's qt_surface_extension (raise, lower) */
    void *map;
    size_t map_len;
    struct wl_buffer *buffers[NBUF];
    struct wl_buffer *initial_buffer; /* blank display frame, freed on release */
    struct wl_buffer *dbufs[DBUF_MAX]; /* imported dmabuf buffers of a dmabuf window */
    struct dshm *dshm;          /* dmabuf frames copied into wl_shm buffers: a compositor without linux-dmabuf (dmabuf_shm.c) */
    int pending_buf;            /* frame received before the first configure */
    int32_t pending_damage[4];
    struct swin *sharp;         /* the upscale pass of this window (sharpen_win.c), NULL until a frame asks for it */
    struct fgwin *fg;           /* the frame-generation scheduler of this window (framegen.c), NULL until APKLAYER_FRAMEGEN engages it */
    int filter;                 /* the app wants the render filter (DMABUF_FRAME flags word, bit 0): SGSR 1 */
    int neural;                 /* ... or the neural upscaler (bit 18) */
    int feather;                /* Feather instead of SGSR 1 (bit 20: FEATHER_UP) and of ZeroFG (bit 21: FEATHER_FG) */
    int fg_said;                /* the framegen value the app's refresh rate was last told for (client.c: a change re-sends the rate, vsync.c) */
    int framegen;               /* the app's frame-generation multiplier (DMABUF_FRAME flags bits 14-16: 0 off, else 2, 4 or 6); APKLAYER_FRAMEGEN overrides it (framegen.c) */
    uint32_t dbuf_held;         /* the app's buffers (bits) that came with a frame and did not go back yet (window_dmabuf_release) */
    int plain_buf;              /* the app buffer on screen as it is (dmabuf.c), -1: none: the filter shows it again once the pass is ready */
    int pending_dbuf;           /* dmabuf frame received before the first configure (committing a buffer earlier is an xdg-shell error) */
    int32_t pending_ddamage[4];
    char title[64];
    struct client *proxy;       /* the app that took over this window's input (MSG_ATTACH_INPUT): the window belongs to the display HAL */
    int proxy_id;               /* the id that app knows the window by */
    int parked;                 /* taskwindow.c: a display whose window a newer process of its app has (the order of parking), 0: shown */
    int settle;                 /* SETTLE_*: states of the process before, ended at this one's first frame */
};
/* who an input, state or size message about a window goes to, and under which window id */
#define W_TARGET(w) ((w)->proxy ? (w)->proxy : (w)->client)
/* Logical content coordinates in the shown buffer's pixels (input). From the two widths, not the percent: 801 logical shown from 1001 px is 124.97 %,
 * and a truncated 124 put a touch at the far edge 8 px off (20 px in a 2560 px wide window). */
static inline int window_px(const struct window *w, int v) { return w->shown_lw > 0 ? (int)((long)v * w->w / w->shown_lw) : v; }
#define SETTLE_FULLSCREEN 1
#define SETTLE_NAVBAR 2
#define W_ID(w) ((w)->proxy ? (w)->proxy_id : (w)->id)
/* logical height of our title bar above the content: none in mobile style or under the compositor's (server-side) bar */
/* the window has the navigation bar: mobile style, or a desktop window under the compositor's title bar (deskbar) */
#define W_NAVBAR(w) ((w)->mobile || (w)->deskbar)
#define W_BAR(w) ((w)->mobile || (w)->ssd || (w)->fullscreen ? 0 : DECOR_H)

/* ---- state shared between the modules (defined in main.c) ---- */
extern struct wl_display *display;
extern struct zwp_text_input_manager_v3 *text_mgr;  /* textinput.c */
extern struct wl_data_device_manager *data_mgr;  /* clipboard.c */
extern uint32_t last_input_serial;  /* clipboard.c: serial of the last key/button, for set_selection */
extern struct wl_compositor *compositor;
extern struct wl_subcompositor *subcompositor;
extern struct wp_cursor_shape_manager_v1 *cursor_mgr;
extern struct wl_shm *shm;
extern struct zwp_linux_dmabuf_v1 *dmabuf_mgr;  /* dmabuf.c */
extern struct xdg_wm_base *wm_base;
extern struct wl_shell *wl_shell_global;  /* wlshell.c: Lipstick up to Sailfish 5.0 has only it */
#define LIPSTICK (wl_shell_global && qt_surface_ext)  /* with xdg_wm_base too (Sailfish 5.2): its screen turns are followed either way */
extern struct qt_surface_extension *qt_surface_ext;  /* wlshell.c */
extern struct wl_seat *seat;
extern struct wp_viewporter *viewporter;                     /* registry.c */
extern struct wp_fractional_scale_manager_v1 *fscale_mgr;
extern int output_refresh_mhz;       /* largest output's refresh rate, 60000 until known */
int window_refresh_mhz(const struct window *w);
int window_app_refresh_mhz(const struct window *w);  /* vsync.c: the rate the app is told and paced at (uncapped under framegen) */
extern int output_tf;  /* the largest output's wl_output transform (Lipstick: its screen orientation) */
extern int output_mode_w, output_mode_h;  /* logical size of the largest output, 0 until known (fallback without configure_bounds) */
extern int output_scale;                  /* percent: the largest integer wl_output scale (fallback without wp_fractional_scale_v1) */
extern int output_px_w, output_px_h, output_mm_w, output_mm_h;  /* the largest output's mode in pixels and its physical size (0: unknown) */
void window_output(const struct window *w, int *px_w, int *px_h, int *scale);
void window_output_changed(struct window *w, struct wl_output *o, int entered);  /* registry.c: wl_surface.enter and leave */
int window_output_inject(struct window *w, int index);  /* registry.c, test input: the surface enters the index-th output (-1: none) */  /* registry.c: the output w is on, else the largest */
extern struct window windows[MAX_WINDOWS];
extern struct window *pointer_focus, *keyboard_focus;
extern int debug_input;               /* APKLAYER_DEBUG_INPUT=1: log focus changes and key codes */
extern int repeat_rate, repeat_delay;   /* keys/s, ms (wl_keyboard.repeat_info) */
extern struct client clients[MAX_CLIENTS];
extern int repeat_key;                        /* evdev code of the held repeating key */
extern long long repeat_next_ms;

/* ---- functions shared between the modules ---- */
void send_state(struct window *w);  /* window.c */
void send_bytes(struct client *c, uint32_t type, const char *data, size_t len);  /* client.c */
void text_input_enable(struct window *w, int enable);  /* enable 2: show the keyboard again, 4: hide it (the field keeps it) */
void text_input_kind(const struct window *w, uint32_t *hint, uint32_t *purpose);  /* the field's text-input-v3 content type */
void text_input_forget_window(struct window *w);  /* textinput.c */
int text_input_back(struct window *w);             /* textinput.c: Back closed the host keyboard (1: the app gets none) */
void clipboard_init(void);
extern const struct wl_touch_listener touch_listener;  /* touch.c */  /* clipboard.c */
void clipboard_push(struct window *w);  /* clipboard.c */
void lomiri_clip_publish(const char *text, size_t tlen, const char *html, size_t hlen, const char *img, size_t ilen, const char *img_mime);  /* lomiri_clip.c */
size_t lomiri_clip_text(char *out, size_t cap);
#define CLIPBOARD_FDS 9 /* one incoming transfer, up to eight outgoing readers */
void clipboard_set(struct client *c, const char *text, size_t len);
void clipboard_client_drop(struct client *c);
/* clipboard_rich.c: files of rich clips, signatures, the app's rich copy */
#define CLIP_HTML_MAX (4u << 20)
#define CLIP_IMAGE_MAX (16u << 20)
#define CLIP_FNV_INIT 14695981039346656037ULL
uint64_t clip_fnv(uint64_t h, const void *p, size_t n);
#define CLIP_URIS_MAX 65536u          /* the uri-list of copied files */
#define CLIP_FILE_MAX (64u << 20)     /* one copied file; a larger one is left out */
#define CLIP_FILES_MAX (128u << 20)   /* all files of one copy */
#define CLIP_FILES_N 32
uint64_t clip_sig(const uint64_t h[4], const size_t n[4]);  /* of text, html, image, uri-list: each a clip_fnv over its bytes and its length */
char *clip_files_uris(const char *dir, size_t *len, char *real, size_t size);  /* the app's copied files (its files-* dir) as a uri-list, NULL when refused */
int clip_copy_in(const char *uris, size_t len, char *dir, size_t size);  /* the desktop's copied files into a new in-files-* dir of the clip directory: how many */
void clip_rmdir(const char *dir);  /* a dir of the clip directory and its files (nothing outside it) */
int clip_new_file(const char *ext, char *path, size_t size);  /* a new 0600 file in the clip directory: fd, its path in `path`; -1 */
void clipboard_set_rich(struct client *c, const uint8_t *p, size_t len);
void clipboard_drag_out(struct client *c, const uint8_t *p, size_t len);  /* clipboard.c */
struct wl_surface *pointer_drag_origin(struct client *c);  /* pointer.c: c's window the left button is held on (NULL: none) */
int pointer_drag_scale(void);  /* pointer.c: that window's buffer pixels per 100 logical ones */
char *clip_take_file(const char *path, size_t cap, size_t *len);  /* clipboard_rich.c */
void dragicon_set(const uint8_t *p, size_t len);  /* dragicon.c, and the rest */
struct wl_surface *dragicon_surface(void);
void dragicon_show(int scale);
void dragicon_done(void);
void pointer_drag_taken(void);  /* pointer.c: the compositor has the button from here on */
/* clipboard.c: become the selection owner with these malloc'ed buffers (taken over; html and img may be NULL) */
void clipboard_publish(struct client *c, char *text, size_t tlen, char *html, size_t hlen, char *img, size_t ilen, const char *img_mime, char *uris, size_t ulen, const char *files_dir);
void clipboard_pollfds(struct pollfd *p);
void clipboard_dispatch(struct pollfd *p);  /* clipboard.c */
struct source_clip;                                                     /* clipboard.c: what a selection of ours holds */
struct source_clip *clipboard_source_text(const char *text, size_t len); /* one of text alone (copied), for the primary selection */
void clipboard_source_send(struct source_clip *s, const char *mime, int32_t fd);
void clipboard_source_drop(struct source_clip *s);
/* primary.c */
extern struct zwp_primary_selection_device_manager_v1 *primary_mgr;
void primary_init(void);
void primary_set(struct client *c, const char *text, size_t len);
void primary_paste(struct window *w, int x, int y);
void primary_client_drop(struct client *c);
void primary_pollfd(struct pollfd *p);
void primary_dispatch(struct pollfd *p);
#define MALIIT_FDS 4 /* maliit.c: its GMainContext's descriptors */
int maliit_pollfds(struct pollfd *p);
void maliit_dispatch(struct pollfd *p);
void maliit_enable(struct window *w, int enable);  /* maliit.c: the host keyboard without zwp_text_input_v3 (enable 2: show it again, 4: hide it) */
void maliit_away(struct window *w);                     /* another app is up */
void maliit_surrounding(struct window *w, int cursor, int anchor, const char *text, size_t len);  /* the field's text around the cursor */
void text_input_surrounding(struct window *w, int cursor, int anchor, const char *text, size_t len);  /* textinput.c: set_surrounding_text */
void text_input_cursor(struct window *w, int x, int top, int bottom);  /* textinput.c: set_cursor_rectangle */
void text_input_send(struct window *w, int before, int after, const char *commit, const char *preedit);  /* textinput.c: one MSG_IME */
void client_flush(struct client *c);  /* client.c: send what waits in the client's queue */
int send_msg(struct client *c, uint32_t type, const int32_t *v, int n);  /* client.c */
void send_msg_fd(struct client *c, uint32_t type, const int32_t *v, int n, int fd);  /* with fd (SCM_RIGHTS) unless it is < 0 */
void send_input(struct window *w, int32_t type, int32_t a, int32_t b);  /* client.c */
void client_read(struct client *c);  /* client.c */
uint32_t kb_android_meta(void);  /* keyboard.c */
long long now_ms(void);  /* keyboard.c */
void perf_turn_begin(void);  /* perf.c: APKLAYER_SHELL_PERF=1 */
void perf_turn_end(void);
void perf_motion(int sent);
void pointer_motion_flush(void);  /* pointer.c: the coalesced pointer motion that waits, sent now */
int pointer_motion_timeout(void);
void pointer_motion_due(void);
double perf_now(void);
void perf_filter(double t0);  /* the render filter's main-thread time of one frame since perf_now() */  /* a pointer motion arrived (0) / went to an app (1) */
void key_event(uint32_t evdev, int down);  /* keyboard.c */
int keyboard_inject_layout(const char *spec);  /* keyboard.c: test input */
struct window *window_for_surface(struct wl_surface *s);  /* window.c */
struct window *window_find(struct client *c, int id);
struct window *window_find_input(struct client *c, int id);  /* window.c */
void window_layout(struct window *w);  /* geometry.c */
void window_set_dark(struct window *w, int dark);  /* the title bar's colour scheme */
/* geometry.c: configures, scale, the app's CONFIGURE */
int window_scale(const struct window *w);  /* the scale the window is drawn at (percent) */
void window_output_px(const struct window *w, int lw, int lh, int *ow, int *oh);  /* the physical pixels of lw x lh logical (what the compositor maps 1:1) */
void window_scale_changed(struct window *w, int pref);  /* the compositor prefers another scale (pref percent, 0 = output_scale) */
void window_send_configure(struct window *w);
void window_app_size(const struct window *w, int *aw, int *ah);  /* the app's logical content size (turned: the window's swapped) */
void window_to_app(const struct window *w, int *x, int *y);      /* window logical coordinates -> the app's (turned) */
void window_geometry_init(struct window *w);
void window_geometry_destroy(struct window *w);
int window_task_adopt(struct window *fresh);  /* taskwindow.c: one window for all processes of an app */
int window_task_back(struct window *w, struct window **dead);
void window_task_settle(struct window *w);
void window_task_close(struct window *w);
struct window *window_task_shown(struct window *w);
void window_show_first(struct window *w);  /* window.c: the frame that came before the first configure, or the splash */
void pointer_forget_window(struct window *w); /* pointer.c: also clear title-bar hover on destroy */
void window_create(struct client *c, int id, int width, int height, const char *path, const char *title);  /* window.c */
void window_destroy(struct window *w);  /* window.c */
void window_close(struct window *w);    /* geometry.c: the compositor's close */
void window_frame(struct window *w, int buf, const int32_t *damage);  /* window.c */
void client_vsync_request(struct client *c, int id); /* vsync.c */
void client_vsync_forget(struct client *c);
void vsync_source_changed(void);
int refresh_cap_mhz(void);  /* 60000 when the screen shows less than its mode says (vsync.c), else 0 */
void vsync_buffer_commit(struct window *w);
int vsync_timeout(void);  /* vsync.c: the main loop's wait for requests the compositor leaves unanswered */
void vsync_due(void);
void display_refresh_changed(void);
void client_display_refresh(struct client *c, int mhz);
#define DMABUF_LINEAR_MAX 64
extern uint32_t dmabuf_linear[DMABUF_LINEAR_MAX]; /* formats the compositor takes with the linear modifier (feedback.c) */
extern int dmabuf_linear_n;
#define DMABUF_MODS_MAX 64
extern uint64_t dmabuf_xrgb_mods[DMABUF_MODS_MAX]; /* the modifiers it takes for XRGB8888 (feedback.c) */
extern int dmabuf_xrgb_n;
extern dev_t dmabuf_main_device;   /* the compositor's GPU (feedback.c), when dmabuf_have_main_device */
extern int dmabuf_have_main_device;
void dmabuf_bind(struct wl_registry *r, uint32_t name, uint32_t ver);  /* feedback.c */
#define DMABUF_PAIRS_MAX 256
struct dmabuf_pair { uint32_t format; uint64_t modifier; };
extern struct dmabuf_pair dmabuf_pairs[DMABUF_PAIRS_MAX]; /* the compositor's 8888 format/modifier pairs (feedback.c) */
extern int dmabuf_pairs_n;
int dmabuf_tracked_format(uint32_t fmt);  /* one of the 8888 formats whose pairs are kept */
int dmabuf_compositor_lists(uint32_t fmt, uint64_t mod);
int print_compositor_modifiers(void);  /* feedback.c: those pairs (APKLAYER_SHELL_QUERY=modifiers on --compositor-gpu) */
int print_compositor_gpu(void);  /* feedback.c: the compositor's main device (--compositor-gpu) */
void window_request_size(struct window *w, int lw, int lh);
void window_attach_input(struct client *c, int own_id, const char *title);  /* window.c */
void window_drop_proxy(struct client *c);  /* window.c */
void window_dmabuf_show(struct window *w, int buf, const int32_t *damage);
void window_dmabuf_attach(struct window *w, int buf, const int32_t *damage);  /* dmabuf.c: without the render filter */
void window_dmabuf_release(struct window *w, int buf);  /* dmabuf.c: DMABUF_RELEASE, once a frame */
void window_dmabuf_frame(struct window *w, const int32_t *m, const int *fds, int nfds);  /* dmabuf.c */
void wlshell_create(struct window *w, const char *label, const char *app_id);  /* wlshell.c */
void wlshell_extend(struct window *w);
void wlshell_first_configure(struct window *w);
void wlshell_first_turn(struct window *w);  /* the turn a new window starts with */
void wlshell_orient(struct window *w);  /* turn to the output's orientation or the app's lock */
void wlshell_lower(struct window *w);
void wlshell_raise(struct window *w);
void wlshell_destroy(struct window *w);
void wlegl_bind(struct wl_registry *r, uint32_t name, uint32_t ver);  /* wlegl.c: libhybris's android_wlegl (Halium compositors) */
void window_gralloc_frame(struct window *w, const int32_t *m, uint32_t len, const int *fds, int nfds);  /* wlegl.c */
int wlegl_nudge_timeout(void);  /* wlegl.c: ms until a still window's last frame is committed again, -1: none */
void wlegl_nudge_due(void);
void window_dmabuf_destroy(struct window *w);  /* dmabuf.c */
void sharpen_win_import(struct window *w, int buf, const int32_t *m, const int *fds, int nfds);  /* sharpen_win.c */
int sharpen_win_show(struct window *w, int buf);
void sharpen_win_new_frame(struct window *w, int buf);
void sharpen_win_poll(void);     /* the main loop: a helper may have prepared the pass */
int sharpen_stand_main(int argc, char **argv);  /* the render filter's other process (sharpen_stand.c) */
void sharpen_win_ahead(int what);  /* frame generation is prepared for a window to come (MSG_PREPARE) */
int sharpen_win_timeout(void);   /* ms the poll may wait while one prepares, -1 */
int sharpen_win_fd(void);        /* readable when a render-filter job has news for sharpen_win_poll (-1: none, the timeout polls instead) */
void sharpen_win_forget(struct window *w, int buf);
void sharpen_win_destroy(struct window *w);
/* frame generation helpers exposed by sharpen_win.c (framegen.c rides the same sharpen instance, slot ring and epoll) */
struct sharpen;
struct sharpen *sharpen_win_ready(struct window *w, int a, int b);  /* the GLES sharpen instance iff the pass is ready and buffers a and b are imported, else NULL */
int sharpen_win_commit_blend(struct window *w, int slot, int fresh, int ow, int oh);  /* attach output slot `slot` to the surface and commit (no app-buffer give-back); -1 if the slot has no dmabuf */
struct sharpen *sharpen_win_sharpen(struct window *w);              /* the GLES sharpen instance while the pass is ready, else NULL */
int sharpen_win_own_pixels(const struct window *w, int bw, int bh, int ow, int oh);  /* 1: a bw x bh buffer is the window's own picture (a rounding pixel off at most): no filter on it */
int sharpen_win_buf_size(struct window *w, int buf, int *bw, int *bh);  /* an imported app buffer's size: 0, or -1 */
float sharpen_win_sharpness(const struct window *w);                 /* the render filter's sharpness for the window's render-sharpness (sharpen_render's) */
void sharpen_win_slot_unbind(struct window *w, int slot);            /* a fresh output slot kept unshown: its next attach makes a new wl_buffer */
void sharpen_win_trim(struct window *w);                             /* drops the wl_buffers of output slots whose memory was given back */
int sharpen_win_busy(const struct window *w);  /* the render filter draws a frame of the app that is not shown yet */
void sharpen_win_ep_add(int fd);  /* add/remove a fence fd to sharpen_win's shared epoll (sharpen_win_fd) so the main loop wakes on it */
void sharpen_win_ep_del(int fd);
/* the frame-generation scheduler (framegen.c) */
int fgwin_want(const struct window *w);       /* frame generation is asked for on this window (the setting or APKLAYER_FRAMEGEN) */
int fgwin_set(const struct window *w);        /* the window's framegen setting is on (whatever its state: paused, latched off) */
void fgwin_rate(struct window *w, int buf);   /* an app frame, before anything else sees it: framegen steps aside while the game runs at a whole multiple (2 or more) of the display's rate */
int fgwin_frame(struct window *w, int buf);   /* 1 = framegen owns this frame, 0 = fall back to the plain present */
int fgwin_upscales(const struct window *w);   /* the render filter runs after frame generation, on each picture at the game's size (1), or before it (0) */
int fgwin_picture(struct window *w, int slot, int fresh, int ow, int oh);  /* the render filter's picture in output slot `slot`: 1 = framegen keeps it (and shows it) */
void fgwin_forget(struct window *w, int buf); /* an app buffer was dropped: clear retention, abort a cycle that used it */
int fgwin_holds(const struct window *w, int buf); /* framegen still needs app buffer buf: a wl_buffer release is not passed on, framegen gives it back */
void fgwin_poll(struct window *w);            /* main loop: commit the tween in flight when its fence signals */
int fgwin_timeout(struct window *w);
void fgwin_reset(struct window *w);  /* the GPU was reset: the app's newest frame is shown as it is, everything goes back, the next frame starts anew */          /* ms the main loop may sleep: to the next picture's refresh, 1000 (the hung-GPU and wedge watchdogs), -1 idle */
int fgwin_idle_ms(const struct window *w);    /* ms until an idle window's frame generation gives its GPU memory back (0: now), -1 nothing to wait for */
void fgwin_destroy(struct window *w);
int dshm_import(struct window *w, const int32_t *m, int fd);  /* dmabuf_shm.c */
void dshm_show(struct window *w, int buf, const int32_t *damage);
void dshm_destroy(struct window *w);
/* test input (testinput.c): the seat's and the compositor's events, injected into one window */
void test_input(struct client *c, const uint8_t *p, uint32_t len);

/* game controllers (gamepad.c) */
#define GAMEPAD_FDS 9  /* the inotify watch and up to eight pads */
void gamepad_init(void);
void gamepad_client_hello(struct client *c);
void gamepad_pollfds(struct pollfd *p);
void gamepad_dispatch(struct pollfd *p);
void gamepad_rumble(const int32_t *v, uint32_t len);
void activate_message(struct client *c, const uint8_t *p, uint32_t len);  /* activation.c */
extern struct xdg_activation_v1 *activation;  /* activation.c */
extern struct zxdg_decoration_manager_v1 *deco_mgr;  /* decoration.c */
void decoration_create(struct window *w);
void decoration_destroy(struct window *w);
void keyboard_inject_focus(struct window *w);  /* keyboard.c */
void keyboard_inject_leave(struct window *w);  /* keyboard.c */
void keyboard_inject_key(struct window *w, uint32_t evdev, int down);  /* keyboard.c */
void pointer_inject(struct window *w, int x, int y, int button);  /* pointer.c */
int pointer_inject_wheel(struct window *w, int dx, int dy, int flags);  /* pointer.c */
void touch_inject(struct window *w, int action, int x, int y);  /* touch.c */
/* tablet.c: zwp_tablet_v2 tools (pens) */
void tablet_bind(struct wl_registry *r, uint32_t name, const char *iface, uint32_t ver);
void tablet_seat_try(void);                      /* once the manager and the seat are both bound */
void tablet_forget_window(struct window *w);
int tablet_inject(struct window *w, const char *text);  /* "x y pressure tilt_x tilt_y rotation distance buttons", "out" */
int text_input_inject(struct window *w, const char *text, int preedit);  /* textinput.c */
void window_inject_configure(struct window *w, int cw, int ch, int activated);  /* geometry.c */
void window_inject_suspend(struct window *w, int on);  /* geometry.c: the suspended state (xdg-shell v6) */
void window_inject_maximize(struct window *w, int on, int gw, int gh);  /* geometry.c */
/* mobile.c: window style (desktop or mobile) and density */
int display_density(int scale);                  /* the dpi apps get at that scale (percent): physical bucket on a handheld, else 160 * scale */
int display_mobile(void);                        /* WM_AUTO's answer: a mobile session or a phone-sized output */
void window_set_mode(struct window *w, int mode); /* WM_*: (re)applies the style, before the first configure or live */
void window_display_changed(struct window *w);   /* the outputs changed: style (auto), density and navigation bar follow */
void window_nav_visible(struct window *w, int visible);  /* MSG_NAVBAR */
void window_nav_layer(struct window *w);  /* MSG_NAVBAR_LAYER */
void window_gamemode(int on);  /* MSG_GAMEMODE */
int gamemode_wanted(void);  /* game mode on: GAMESCOPE_WAYLAND_DISPLAY, APKLAYER_GAMEMODE or `apklayer gamemode` */
void window_set_fullscreen(struct window *w, int on);  /* MSG_FULLSCREEN */
extern int seat_touch;  /* registry.c: the seat has a touchscreen */
void window_open_state(struct window *w, int open, int dialog);  /* WO_*: before the window's first commit */
void window_nav_action(struct window *w, int button);    /* a navigation bar button (NAV_*) was pressed */
void window_send_back(struct window *w, int from_navbar); /* pointer.c: KEYCODE_BACK down and up (from_navbar: KEYMETA_NAVBAR) */
int window_nav(const struct window *w);  /* geometry.c: the navigation bar inset in effect (logical) */
void window_minimize(struct window *w);          /* pointer.c: the app stops, then the compositor minimizes */
int print_display_info(void);                    /* --display-info (cli/stack.cpp: ro.sf.lcd_density) */
struct wl_pointer *pointer_object(void);  /* pointer.c */
void pointer_set_object(struct wl_pointer *p);
void pointer_cursor_changed(void);        /* pointer.c: the capture hides the cursor or gives it back */
void pointerlock_bind(struct wl_registry *r, uint32_t name, const char *iface);  /* pointerlock.c */
void pointerlock_set(struct window *w, int on);
int pointerlock_wanted(const struct window *w);
int pointerlock_active(const struct window *w);
void pointerlock_motion(struct window *w, double dx, double dy);
void pointerlock_forget_window(const struct window *w);
void pointer_send_button(struct window *w, uint32_t button, int pressed, int x, int y);
extern const struct wl_pointer_listener ptr_listener;  /* pointer.c */
extern const struct wl_keyboard_listener kb_listener;  /* keyboard.c */
extern const struct wl_registry_listener registry_listener;  /* registry.c */
/* keymap.c: the key mapping of touch-only games (docs/KEYMAP.md). A mapped key, mouse button or gamepad button of the focused window's app becomes
 * synthetic fingers (MSG_TOUCH with finger ids from 1000) instead of reaching the app; keymap_key/keymap_button return 1 when they took the event.
 * code: evdev key or button; down 0, 1 or 2 (repeat). keymap_leave: the focus left (fingers lift). */
int keymap_key(struct window *w, int code, int down);
int keymap_button(struct window *w, uint32_t button, int pressed, int x, int y);  /* x, y: the pointer on the content (logical) */
void keymap_leave(void);
int keymap_pointer(struct window *w, int x, int y);  /* the pointer moved over the window: an editor drag took it */
int keymap_motion(struct window *w, double dx, double dy);  /* locked mouse motion in counts: the look finger took it */
int keymap_abs(struct window *w, int code, int value, int fd);  /* a gamepad stick or trigger (fd: the device's axis range) */
int keymap_timeout(void);
void keymap_tick(void);  /* main loop: timed swipes, macros, pinches, the right stick's camera */
void keymap_enter(struct window *w);
int keymap_dump(struct window *w, const char *path);
void keymap_window_gone(struct window *w);

#endif
