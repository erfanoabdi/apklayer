#!/usr/bin/env python3
"""The key mapping with a real gamepad (bridge/shell/gamepad.c hook, keymap.c): a uinput Xbox 360 pad (tests/lib/uinput_pad.py, as root) read by the shell
from its evdev node. Mapped: the left stick as a joystick wheel finger, the right stick as a camera finger that keeps dragging and is put down again at
the centre, a trigger and a button as taps, Start as the toggle. Off, the same stick motion reaches the app as a joystick (the control: the hook is what
eats it)."""
import re
import shutil
import subprocess
import sys
import tempfile

from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'lib'))
from kmapp import *  # noqa: E402,F401,F403
import instance  # noqa: E402

instance.stop()
DIR = tempfile.mkdtemp(prefix='apklayer-kmpad-', dir=instance.ROOT)
app = helper = None


def pad(*lines):
    helper.stdin.write(''.join(l + '\n' for l in lines).encode())
    helper.stdin.flush()


try:
    cli('clear')
    cli('set', 'toggle', 'pad-start')
    cli('set', 'stick', 'pad-l', '0.3', '0.7', '0.1')
    cli('set', 'look', 'pad-r', '0.7', '0.5', '0.15', '1.0')
    cli('set', 'tap', 'pad-lt', '0.9', '0.9')
    cli('set', 'tap', 'pad-a', '0.5', '0.5')
    helper = subprocess.Popen(['sudo', '-n', 'python3', 'tests/lib/uinput_pad.py', DIR], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, start_new_session=True)
    pad('create Xbox_360_Test_Pad 045e 028e')
    assert b'created' in helper.stdout.readline(), 'no pad'
    app = App(env=dict(ENV, APKLAYER_INPUT_DIR=DIR))
    app.expect('ready'); app.expect('size')
    instance.inject(PKG, 'focus')
    # control: mapping off, the stick is the app's
    n = len(app.seen)
    pad('abs 0 20000', 'sync')
    app.expect('generic src=1000010', n)
    pad('abs 0 0', 'sync')
    # Start toggles the mapping on
    n = len(app.seen)
    pad('key 315 1', 'sync', 'key 315 0', 'sync', 'abs 0 20000', 'sync')
    line = app.expect('ACTION_DOWN', n)
    near(pointers(line)[0], (0.3, 0.7), 'wheel start')
    line = app.expect('ACTION_MOVE', n)
    near(pointers(line)[0], (0.3 + 0.61 * 0.1, 0.7), 'wheel pushed 61% right')
    assert not [l for l in app.seen[n:] if 'generic' in l], 'the stick also reached the app'
    n = len(app.seen)
    pad('abs 0 0', 'sync')
    app.expect('ACTION_UP', n)
    print('PASS left stick: wheel finger at the centre, moved 61 percent of the radius, up at rest', flush=True)
    # right stick: a camera finger, dragged on and on, put down again past the radius
    n = len(app.seen)
    pad('abs 3 20000', 'sync')
    near(pointers(app.expect('ACTION_DOWN', n))[0], (0.7, 0.5), 'look start')
    line = app.expect('ACTION_MOVE', n)
    app.expect('ACTION_UP', n)
    near(pointers(app.expect('ACTION_DOWN', app.at))[0], (0.7, 0.5), 'look recentred')
    xs = [pointers(l)[0][0] for l in app.seen[n:] if 'ACTION_MOVE' in l]
    assert max(xs) > 0.75 and all(x >= 0.699 for x in xs), xs
    n = len(app.seen)
    pad('abs 3 0', 'sync')
    app.expect('ACTION_UP', n)
    print('PASS right stick: the camera finger drags and is put down again at the centre', flush=True)
    # trigger and button are taps
    n = len(app.seen)
    pad('abs 2 255', 'sync')
    near(pointers(app.expect('ACTION_DOWN', n))[0], (0.9, 0.9), 'trigger tap')
    app.expect('ACTION_UP', n)
    pad('abs 2 0', 'sync', 'key 304 1', 'sync', 'key 304 0', 'sync')
    near(pointers(app.expect('ACTION_DOWN', app.at))[0], (0.5, 0.5), 'button tap')
    app.expect('ACTION_UP', app.at)
    print('PASS trigger and button taps', flush=True)
    # off again: the stick is the app's, no finger
    n = len(app.seen)
    pad('key 315 1', 'sync', 'key 315 0', 'sync', 'abs 0 20000', 'sync')
    app.expect('generic src=1000010', n)
    assert not app.touches(n), app.seen[n:]
    pad('abs 0 0', 'sync')
    print('PASS with the mapping off the stick reaches the app again', flush=True)
finally:
    try: cli('clear')
    except Exception: pass
    if helper:
        try: pad('destroy', 'quit')
        except Exception: pass
        helper.wait(10)
    if app: app.close()
    else: instance.stop()
    shutil.rmtree(DIR, ignore_errors=True)
    left = instance.mine('[a]pklayer.host.Main|[b]tload|[a]pklayer-shell')
    assert not left, left
