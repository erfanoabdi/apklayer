#!/usr/bin/env python3
"""A touch-only game on a gamepad (Steam Deck): the profile templates of `apklayer keymap template`, the D-pad (hat) and the back paddles as controls, the
pad editor (Back+Start, D-pad moves the cursor, A places or grabs, Y deletes: no keyboard), a Steam-launched app that starts mapped, and the Deck's own
controller (28de:1205) hidden beside Steam Input's virtual Xbox pad. uinput pads (tests/lib/uinput_pad.py, as root) read by the shell from their evdev nodes."""
import re
import shutil
import subprocess
import sys
import tempfile

from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'lib'))
from kmapp import *  # noqa: E402,F401,F403
import instance  # noqa: E402
from PIL import Image  # noqa: E402

instance.stop()
DIR = tempfile.mkdtemp(prefix='apklayer-gpprof-', dir=instance.ROOT)
app = helper = None
A_, B_, X_, Y_, BACK, START, MODE, P1 = 304, 305, 307, 308, 314, 315, 316, 548


def pad(*lines):
    helper.stdin.write(''.join(l + '\n' for l in lines).encode())
    helper.stdin.flush()


def press(code):
    pad('key %d 1' % code, 'sync', 'key %d 0' % code, 'sync')


def hat(axis, v):  # axis 16 x, 17 y
    pad('abs %d %d' % (axis, v), 'sync', 'abs %d 0' % axis, 'sync')


def last(line):
    return list(pointers(line).values())[-1]


def conf(*args):
    return cli(*args).stdout


def entries():
    out = {}
    for l in conf('list').splitlines():
        w = l.split()
        out[w[0] + ' ' + w[1]] = [float(v) for v in w[2:] if re.fullmatch(r'[\d.]+', v)]
    return out


def until(cond):
    """The mapping file after the shell handled the pad's events (they come on another path than the CLI's: the file is read again a few times)."""
    for _ in range(20):
        e = entries()
        if cond(e): return e
    raise AssertionError(conf('list'))


def tap_at(n, what, want):
    near(last(app.expect('DOWN', n)), want, what)
    app.expect('ACTION_UP', app.at)


def start_app(**env):
    global app
    app = App(env=dict(ENV, APKLAYER_INPUT_DIR=DIR, **env))
    app.expect('ready'); app.expect('size')
    instance.inject(PKG, 'focus')


try:
    # 1. the templates: written, refused over bindings, forced, exported and imported again (each line checked as `set` checks it)
    cli('clear')
    r = subprocess.run(['bin/apklayer', 'keymap', 'template', 'list'], env=ENV, capture_output=True, text=True)
    names = r.stdout.split()
    assert sorted(names) == ['fps', 'moba', 'platformer', 'racing'], r
    assert cli('template', 'nosuch', check=False).returncode != 0
    for t in names:
        cli('clear')
        r = subprocess.run(['bin/apklayer', 'keymap', 'template', PKG, t], env=ENV, capture_output=True, text=True)  # the documented form: template <package> <name>
        assert r.returncode == 0, r.stderr
        lines = conf('list').splitlines()
        assert 'auto on' in lines and 'toggle pad-start' in lines and 8 <= len(lines) <= 30, lines
        assert cli('template', t, check=False).returncode != 0, 'a template over bindings'
        cli('template', t, '--force')
        out = DIR + '/' + t + '.conf'
        cli('export', out)
        cli('clear')
        cli('import', out)
        assert conf('list').splitlines() == lines, t
    print('PASS templates fps moba racing platformer: written, refused over bindings, forced, exported and imported (checked) again', flush=True)

    # 2. the fps template, live: starts on (auto on), the hat, a back paddle, a trigger as controls
    cli('clear')
    cli('template', 'fps')
    helper = subprocess.Popen(['sudo', '-n', 'python3', 'tests/lib/uinput_pad.py', DIR], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, start_new_session=True)
    pad('create Deck_Test_Pad 045e 028e 0 paddles')
    assert b'created' in helper.stdout.readline(), 'no pad'
    start_app()
    n = len(app.seen)
    pad('abs 16 1', 'sync')  # D-pad right: weapon slot at (0.55, 0.08)
    tap_at(n, 'dpad right', (0.55, 0.08))
    pad('abs 16 0', 'sync', 'abs 17 -1', 'sync')
    tap_at(app.at, 'dpad up', (0.45, 0.08))
    pad('abs 17 0', 'sync')
    settled = len(app.seen)  # a first, empty report of a new pad reaches the app as one joystick move: nothing mapped may follow it
    n = len(app.seen)
    press(P1)  # the paddle L4
    tap_at(n, 'paddle p1', (0.92, 0.80))
    n = len(app.seen)
    pad('abs 2 255', 'sync', 'abs 2 0', 'sync')  # the left trigger
    tap_at(n, 'left trigger', (0.80, 0.78))
    n = len(app.seen)
    pad('abs 5 255', 'sync')  # the right trigger is held: fire
    near(last(app.expect('DOWN', n)), (0.90, 0.60), 'fire held')
    assert not [l for l in app.seen[n:] if 'ACTION_UP' in l], 'fire let go'
    pad('abs 5 0', 'sync')
    app.expect('ACTION_UP', n)
    n = len(app.seen)
    pad('abs 3 20000', 'sync')  # the right stick: the camera finger
    near(last(app.expect('DOWN', n)), (0.72, 0.45), 'camera finger')
    pad('abs 3 0', 'sync')
    app.expect('ACTION_UP', n)
    assert not [l for l in app.seen[settled:] if 'generic' in l], 'a mapped axis reached the app'
    print('PASS fps template live: it starts on by itself (auto on), D-pad directions, a back paddle and the triggers are taps and a hold, the stick the camera', flush=True)

    # 3. the platformer template: the D-pad is the joystick finger
    cli('template', 'platformer', '--force')
    press(MODE)  # any pad key makes the shell read the new file
    n = len(app.seen)
    pad('abs 16 -1', 'sync')
    near(last(app.expect('DOWN', n)), (0.14, 0.72), 'dpad joystick centre')
    line = app.expect('ACTION_MOVE', n)
    assert last(line)[0] < 0.135, line
    pad('abs 16 0', 'sync')
    app.expect('ACTION_UP', n)
    print('PASS platformer template: the D-pad drives a joystick finger left of its centre and lets go', flush=True)

    # 4. the pad editor: Back+Start, the D-pad moves the cursor 8 px a step, A places (then a button names the control) or grabs and drags, Y deletes
    cli('clear')
    press(MODE)
    n = len(app.seen)
    pad('key %d 1' % BACK, 'sync', 'key %d 1' % START, 'sync', 'key %d 0' % START, 'sync', 'key %d 0' % BACK, 'sync')
    assert not [l for l in app.seen[n:] if 'key 108' in l], 'Start reached the app'
    overlay_png = instance.OUT / 'gpprof-overlay.png'
    overlay_png.unlink(missing_ok=True)
    instance.inject(PKG, 'overlay:%s' % overlay_png)
    print('CAPTURED ' + str(overlay_png), flush=True)

    def white_x():
        im = Image.open(overlay_png).convert('RGBA')
        xs = [x for x in range(im.width) for y in range(30, im.height) if min(im.getpixel((x, y))) > 200]  # opaque white: the cursor's cross
        assert xs, 'no cursor in the overlay'
        return sum(xs) / len(xs) / im.width
    x0 = white_x()
    assert abs(x0 - 0.5) < 0.02, x0
    for _ in range(3): hat(16, 1)
    pad('key %d 1' % A_, 'sync', 'key %d 0' % A_, 'sync')
    press(X_)  # the placed control gets the key X
    e = until(lambda e: 'tap pad-x' in e)
    x1, y1 = e['tap pad-x'][:2]
    assert x1 > 0.5 and abs(y1 - 0.5) < 0.02, e
    aw = 24 / (x1 - 0.5)  # the area's width in the editor's pixels (3 steps of 8)
    for _ in range(4): hat(17, 1)  # 32 px down: clear of the first mark
    pad('key %d 1' % A_, 'sync', 'key %d 0' % A_, 'sync')
    press(B_)
    e = until(lambda e: 'tap pad-b' in e)
    assert 'tap pad-b' in e and e['tap pad-b'][1] > y1, e
    press(Y_)  # delete the mark under the cursor
    until(lambda e: 'tap pad-b' not in e and 'tap pad-x' in e)
    for _ in range(4): hat(17, -1)  # back on the X mark: hold A, push the D-pad twice, let go: dragged 16 px
    pad('key %d 1' % A_, 'sync')
    for _ in range(2): hat(16, 1)
    pad('key %d 0' % A_, 'sync')
    x2 = until(lambda e: abs(e['tap pad-x'][0] - x1) > 0.005)['tap pad-x'][0]
    assert abs((x2 - x1) - 16 / aw) < 0.01, (x1, x2, aw)
    instance.inject(PKG, 'overlay:%s' % overlay_png)
    assert white_x() > x0 + 0.02, 'the cursor did not move'
    n = len(app.seen)
    pad('key %d 1' % START, 'sync', 'key %d 0' % START, 'sync')  # Start ends the editor
    press(A_)
    app.expect('key 96', n)  # the mapping is off again: A reaches the app, no touch
    assert not app.touches(n)
    print('PASS pad editor: Back+Start opens it, the D-pad moves a cursor (drawn in the overlay), A places and A held drags a control, a button names it, Y deletes, Start ends', flush=True)
    pad('destroy', 'quit')
    helper.wait(10)
    helper = None
    app.close(); app = None

    # 5. Steam: an app Steam launched (SteamGameId) starts mapped; the Deck's raw controller is hidden beside Steam Input's virtual pad
    cli('clear')
    cli('set', 'tap', 'pad-a', '0.5', '0.5')
    helper = subprocess.Popen(['sudo', '-n', 'python3', 'tests/lib/uinput_pad.py', DIR], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, start_new_session=True)
    pad('create Steam_Virtual_Pad 045e 028e virt')
    assert b'created' in helper.stdout.readline()
    pad('create Steam_Deck_Controller 28de 1205 raw')
    assert b'created' in helper.stdout.readline()
    start_app()  # not from Steam: the mapping is off until the toggle
    n = len(app.seen)
    pad('use virt')
    press(A_)
    app.expect('key 96', n)
    assert not app.touches(n), 'mapped without Steam and without the toggle'
    app.close(); app = None
    start_app(SteamGameId='4242')
    n = len(app.seen)
    pad('use raw')
    press(A_)
    app.step('key:%d' % X, wait='key 52')  # the raw pad is not read: neither a touch nor a key
    assert not [l for l in app.seen[n:] if 'touch' in l or 'key 96' in l], app.seen[n:]
    n = len(app.seen)
    pad('use virt')
    press(A_)
    tap_at(n, 'steam-launched tap', (0.5, 0.5))
    print('PASS Steam: an app launched by Steam starts mapped, the Deck controller 28de:1205 is hidden while the virtual pad is there (no double input)', flush=True)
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
