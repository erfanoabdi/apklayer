#!/usr/bin/env python3
"""Touch, keyboard, text and Back reach an arm32-only app's native code (tests/apps/hello-arm32-input, the arm32 bridge on x86_64): `apklayer ui`
tap, swipe, key, text and back, and the shell's test input (a mouse click, a finger, evdev keys, IME text, the mouse's back button) arrive as MotionEvents
and KeyEvents in the translated library, on the UI thread and, queued, on the GLSurfaceView's render thread (SDL style); a second finger too."""
import os
from pathlib import Path
import re
import signal
import subprocess
import sys
import threading
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'lib'))
import instance  # noqa: E402  (changes into the repo root)
PKG = 'hello.arm32input'
ENV = dict(instance.ENV, APKLAYER_DISPLAY_WIDTH='480', APKLAYER_DISPLAY_HEIGHT='600', APKLAYER_JOPTS='-Dapklayer.runms=120000')
TOP = 100  # the text field's height: the GL view's origin in the window
seen = []
arrived = threading.Condition()
ACT = {'down': 0, 'up': 1, 'move': 2, 'cancel': 3, 'pdown': 5, 'pup': 6}


def ui(*args):
    r = subprocess.run(['bin/apklayer', 'ui', args[0], PKG, *args[1:]], env=ENV, capture_output=True, text=True, timeout=60)
    print('$ apklayer ui %s -> %d %s' % (' '.join(args), r.returncode, (r.stdout + r.stderr).strip()[:200]), flush=True)
    assert r.returncode == 0, 'apklayer ui %s failed: %s' % (' '.join(args), r.stderr.strip())


def inject(*steps):
    instance.inject(PKG, *steps)


def read(stream):
    for raw in stream:
        line = raw.decode(errors='replace').rstrip('\n')
        if '[arm32-input]' in line or '[hello-arm32-input]' in line or 'Exception' in line or 'SIG' in line: print(line, flush=True)
        with arrived:
            seen.append(line)
            arrived.notify_all()


def wait(pattern, since=0, seconds=15):
    """The first line after index `since` that matches the regex; returns (its match, the index after it)."""
    end = time.monotonic() + seconds
    with arrived:
        while True:
            for i in range(since, len(seen)):
                m = re.search(pattern, seen[i])
                if m: return m, i + 1
            left = end - time.monotonic()
            assert left > 0 and arrived.wait(left), 'timed out waiting for /%s/ after:\n%s' % (pattern, '\n'.join(seen[-15:]))


def touch(since, action, x, y, pointers=1, gl=True):
    """A touch line of that action near (x, y) in the GL view (window y - TOP), on the UI thread and then on the GL thread; returns the index after it."""
    m, i = wait(r'\[arm32-input\] touch action=%d x=(\d+) y=(\d+) pointers=(\d+)' % ACT[action], since)
    got = (int(m[1]), int(m[2]))
    assert abs(got[0] - x) <= 2 and abs(got[1] - (y - TOP)) <= 2, '%s at %s, wanted %s' % (action, got, (x, y - TOP))
    assert int(m[3]) == pointers, '%s with %s pointers, wanted %d' % (action, m[3], pointers)
    if gl: wait(r'\[arm32-input\] gl-thread touch action=%d x=%d y=%d pointers=%d' % (ACT[action], got[0], got[1], pointers), i)
    return i


def key(since, action, code):
    _, i = wait(r'\[arm32-input\] key action=%d code=%d ' % (action, code), since)
    return i


instance.stop()
app = subprocess.Popen(['bin/apklayer', 'run', PKG], env=ENV, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, start_new_session=True)
threading.Thread(target=read, args=(app.stdout,), daemon=True).start()
try:
    m, n = wait(r'\[hello-arm32-input\] created, jvm (\S+)', 0, 90)
    wait(r'\[arm32-input\] surface 480x(\d+)', n, 30)  # the render thread runs in the translated library
    ui('wait')
    # a tap: down, up, at the point (a finger of `apklayer ui`, then the shell's touch, then a mouse click as a touchscreen finger)
    n = len(seen); ui('tap', '200', '300')
    n = touch(n, 'down', 200, 300); touch(n, 'up', 200, 300)
    inject('focus')
    n = len(seen); inject('tap:120,250')
    n = touch(n, 'down', 120, 250); touch(n, 'up', 120, 250)
    n = len(seen); inject('click:300,400')
    n = touch(n, 'down', 300, 400); touch(n, 'up', 300, 400)
    # a drag: down, moves along the path, up at the end; the render thread's clear color followed it (the screenshot is not flat)
    n = len(seen); ui('swipe', '100', '200', '400', '500', '400')
    n = touch(n, 'down', 100, 200)
    wait(r'\[arm32-input\] touch action=2 x=\d+ y=\d+ pointers=1', n)
    touch(n, 'up', 400, 500)
    n = len(seen); inject('press:50,150', 'move:60,170', 'move:70,190', 'release:70,190')
    n = touch(n, 'down', 50, 150); wait(r'\[arm32-input\] touch action=2 x=%d y=%d' % (70, 190 - TOP), n); touch(n, 'up', 70, 190)
    # a second finger: the shell's finger (inject press) stays down while `apklayer ui` swipes with its own: two pointers, the second at the swipe's position
    n = len(seen); inject('press:100,300')
    n = touch(n, 'down', 100, 300)
    ui('swipe', '350', '400', '350', '450', '200')
    wait(r'\[arm32-input\] touch action=5 x=100 y=\d+ pointers=2 x1=3[45]\d y1=3\d\d', n)
    inject('release:100,300')
    # the keyboard: an Android key code, the shell's evdev keys (A = evdev 30), a combo, a text field and Back
    n = len(seen); ui('key', 'DPAD_DOWN')
    n = key(n, 0, 20); key(n, 1, 20)
    n = len(seen); inject('key:30')
    n = key(n, 0, 29); key(n, 1, 29)
    n = len(seen); inject('combo:shift+31')  # S: KEYCODE_S with shift
    m, n = wait(r'\[arm32-input\] key action=0 code=47 unicode=(\d+) meta=(\d+)', n)
    assert int(m[1]) == ord('S') and int(m[2]) & 1, 'Shift+S: unicode %s meta %s' % (m[1], m[2])
    n = len(seen); ui('tap', '200', '50')  # the text field takes focus
    ui('text', 'hello')
    n = wait(r'\[arm32-input\] text=aShello$', n)[1]
    inject('text:wörld')
    wait(r'\[arm32-input\] text=aShellowörld$', n)
    # Back: the key code 4 reaches native code first, then onBackPressed; the desktop's Esc and the mouse's back button are Back too
    n = len(seen); ui('back')
    n = key(n, 0, 4); wait(r'\[arm32-input\] back pressed', n)
    n = len(seen); inject('key:1')
    n = key(n, 0, 4); wait(r'\[arm32-input\] back pressed', n)
    n = len(seen); inject('xclick:200,300')
    n = key(n, 0, 4); wait(r'\[arm32-input\] back pressed', n)
    assert app.poll() is None, 'the app ended'
    shot = instance.capture('arm32 input', PKG)
    assert shot.stat().st_size > 1000
    print('PASS touch (tap, click, drag, a second finger), keys, Shift, text and Back arrive in the arm32 library, on the UI and the GL thread', flush=True)
finally:
    instance.stop()
    if app.poll() is None: os.killpg(app.pid, signal.SIGKILL)
    app.wait()
    left = instance.mine('[a]pklayer.host.Main|[b]tload|[a]pklayer-shell')
    assert not left, left
