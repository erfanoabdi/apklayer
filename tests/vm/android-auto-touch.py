#!/usr/bin/env python3
"""android-auto-touch (docs/ANDROID-AUTO.md "Touch"): a tap on the head unit's screen reaches AARE's car UI, which is a Presentation on a VirtualDisplay.
AARE maps the head unit's touch (800x480 car pixels) onto its layout and dispatches it to the Presentation's decor view. The headless head unit taps
first a dead spot (the navigation card, `tap:300,250`), then a button of AARE's rail (`tap:48,237`, the music button: with no media app on the phone it
opens the app list); its decoded snapshots must show no change after the first tap (and none between two snapshots without a tap) and a changed
content area after the second: the touch lands where it was sent. `--route none`: no simulated drive moving the navigation card."""
from pathlib import Path
import re
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'lib'))
import aare  # noqa: E402

DEAD, BUTTON = (300, 250), (48, 237)
AREA = '690:330:110:140'  # w:h:x:y of the content, below AARE's notices and right of the rail (the clock is in the rail)
headunit, shots, hu_dir = aare.prepare()
app = None
try:
    app = aare.start_app()
    print('PASS AARE runs, head unit server listening on TCP 5277', flush=True)
    stamps = {'script: tap:%d,%d' % DEAD: None, 'script: tap:%d,%d' % BUTTON: None, 'script: key': None}
    # 12 s first: AARE turns from its night to its day colours after the first frames, the two control snapshots must both be after that
    script = 'tap:%d,%d@12 tap:%d,%d@19 key:4@26 bye@30' % (DEAD + BUTTON)
    out = aare.run_headunit(headunit, shots, '--route', 'none', '--script', script, timeout=60, stamps=stamps)
    print('\n'.join(l for l in out.splitlines() if re.match(r'(script|Connected|video|Authenticated)', l)), flush=True)
    t_dead, t_button, t_key = stamps['script: tap:%d,%d' % DEAD], stamps['script: tap:%d,%d' % BUTTON], stamps['script: key']
    assert re.search(r'video started 800x480', out) and t_dead and t_button and t_key, 'head unit: no video, or the script did not run'
    mtime = lambda f: f.stat().st_mtime
    pngs = sorted(shots.glob('*.png'), key=mtime)
    first = [f for f in pngs if mtime(f) < t_dead - 0.2]  # the home cards
    dead = [f for f in pngs if t_dead + 2.5 < mtime(f) < t_button - 0.2]  # after the dead-spot tap
    pressed = [f for f in pngs if t_button + 2.5 < mtime(f) < t_key - 0.2]  # BACK (below) would return to the home cards
    assert len(first) >= 2 and dead and pressed, 'snapshots: %d / %d / %d' % (len(first), len(dead), len(pressed))
    g = lambda f: aare.gray(f, AREA)
    control, after_dead, after_button = aare.difference(g(first[-2]), g(first[-1])), aare.difference(g(first[-1]), g(dead[-1])), aare.difference(g(dead[-1]), g(pressed[-1]))
    print('INFO content difference (mean grey levels): no tap %.2f, dead spot %.2f, rail button %.2f (%s %s %s)' % (control, after_dead, after_button, first[-1].name, dead[-1].name, pressed[-1].name), flush=True)
    assert control < 2 and after_dead < 2, 'the home cards changed without a button tapped'  # the end of the theme switch is still within 1.1; a tapped button is over 4
    assert after_button > 4, 'the UI did not change after the tap on the rail button'
    print('PASS touch: a head unit tap on the rail button changed the car UI in the Presentation; a tap beside it and no tap did not', flush=True)
    assert re.search(r'input key: code=4 down=true', aare.APPLOG.read_text(errors='replace')), 'the key after the taps did not arrive'
    print('PASS input: BACK after the taps arrived too', flush=True)
    assert not list(aare.DATA.parent.parent.parent.parent.joinpath('apps', aare.PKG).glob('hs_err*')), 'AARE crashed (hs_err)'
finally:
    aare.finish(app, hu_dir)
left = aare.instance.mine('[a]pklayer.host.Main|[b]tload|[a]pklayer-shell')
assert not left, left
