#!/usr/bin/env python3
"""Mouse look with a real mouse: uinput devices (tests/vm/uinput-keys.c: a keyboard, an absolute pointer to put the pointer into the window, and a relative
mouse) go through the kernel and the compositor (Mutter). F8 turns the mapping on, the shell locks the pointer (zwp_pointer_constraints, the compositor
grants it: "pointer locked"), the mouse's relative motion (zwp_relative_pointer) drags a finger and a mapped mouse button taps; F8 again unlocks. Runs
alone: real input goes to the focused window."""
import sys

from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'lib'))
from kmapp import *  # noqa: E402,F401,F403
import instance  # noqa: E402

instance.stop()
app = None
LOG = Path(instance.LOGDIR) / 'shell.log'
try:
    cli('clear')
    cli('set', 'look', 'mouse', '0.5', '0.5', '0.08', '1.0')
    cli('set', 'tap', 'mouse1', '0.25', '0.75')
    app = App()
    app.expect('ready'); app.expect('size')
    instance.wait_file(LOG, '" activated', 30)  # the compositor placed and focused the window
    n = len(app.seen)
    instance.keys('abs:500,500', 'click')  # the pointer into the window (a new window is centred): the click reaches the app
    app.expect('touch', n)
    instance.keys('key:%d' % F8)
    instance.wait_file(LOG, 'pointer locked', 30)
    print('PASS the compositor locked the pointer for the mapping', flush=True)
    n = len(app.seen)
    instance.keys('rel:20,0')
    near(pointers(app.expect('ACTION_DOWN', n))[0], (0.5, 0.5), 'look start')
    x = pointers(app.expect('ACTION_MOVE', n))[0][0]
    assert 0.5 < x < 0.5 + 38 / 480, 'a real mouse moved 20 counts to %s' % x
    n = len(app.seen)
    instance.keys('rel:300,0')  # past the radius (38 px; the compositor scales a mouse's counts): the finger is put down at the centre again
    app.expect('ACTION_UP', n)
    near(pointers(app.expect('ACTION_DOWN', app.at))[0], (0.5, 0.5), 'recentred')
    n = len(app.seen)
    instance.keys('rbtn:272:1', 'rbtn:272:0')  # the mouse's left button is mapped: a tap
    near(pointers(app.expect('ACTION_POINTER_DOWN', n))[1], (0.25, 0.75), 'mouse1 tap beside the look finger')
    assert not [l for l in app.seen if 'generic' in l and 'ACTION_BUTTON' in l], 'the mapped button reached the app'
    print('PASS real mouse: relative motion drags the look finger, recentres, a button taps', flush=True)
    n = len(app.seen)
    instance.keys('key:%d' % F8)
    app.expect('ACTION_UP', n)  # the look finger lifts
    n = len(app.seen)
    instance.keys('rel:30,0')
    app.quiet(n)
    print('PASS F8 again: the finger lifts and the mouse is no touch', flush=True)
finally:
    try: cli('clear')
    except Exception: pass
    if app: app.close()
    else: instance.stop()
    left = instance.mine('[a]pklayer.host.Main|[b]tload|[a]pklayer-shell')
    assert not left, left
