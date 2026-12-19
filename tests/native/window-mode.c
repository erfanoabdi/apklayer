/* WM_AUTO's choice (bridge/shell/mobile.c display_mobile): a known desktop session is a desktop whatever the panel size (issue #8: an 8" 1600x2560
 * tablet-PC under KDE took the phone style), mobile sessions are mobile, an unknown session follows the panel. mobile.c is included, the rest of the
 * shell is not linked (its unresolved symbols are never called). */
#include "mobile.c"
#include <assert.h>
#include <stdlib.h>

int output_mode_w, output_mode_h, output_scale = 100, output_px_w, output_px_h, output_mm_w, output_mm_h;

static int mobile_in(const char *session)
{
    unsetenv("APKLAYER_OUTPUT_MM"); unsetenv("PLASMA_PLATFORM"); unsetenv("XDG_SESSION_DESKTOP"); unsetenv("DESKTOP_SESSION");
    if (session) setenv("XDG_CURRENT_DESKTOP", session, 1); else unsetenv("XDG_CURRENT_DESKTOP");
    return display_mobile();
}

int main(void)
{
    output_px_w = 1600; output_px_h = 2560; output_mm_w = 108; output_mm_h = 172; output_mode_w = 800; output_mode_h = 1280;  /* a small high-dpi panel */
    assert(mobile_in("KDE") == 0 && mobile_in("GNOME") == 0 && mobile_in("ubuntu:GNOME") == 0);
    assert(mobile_in("Lomiri") == 1 && mobile_in("Phosh") == 1);
    assert(mobile_in("sway") == 1 && mobile_in(NULL) == 1);  /* a bare compositor or no session: the panel says handheld */
    setenv("APKLAYER_OUTPUT_MM", "108x172", 1); setenv("XDG_CURRENT_DESKTOP", "KDE", 1);
    assert(display_mobile() == 1);  /* the simulated phone of tests/vm/mobile.py */
    output_px_w = 1920; output_px_h = 1080; output_mm_w = 530; output_mm_h = 300; output_mode_w = 1920; output_mode_h = 1080;  /* a monitor */
    assert(mobile_in(NULL) == 0);
    return 0;
}
