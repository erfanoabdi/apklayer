#!/usr/bin/env python3
"""The key mapping beyond taps (docs/KEYMAP.md) through the shell's test input: a timed swipe takes its time, a macro taps in sequence with waits, a
pinch moves two fingers apart, mouse look turns a locked mouse's motion into a held finger that drags and is put down again at the centre (with a
sensitivity), the mapping stays on for its window when another window had the focus (and the fingers lift at the focus loss), and a resize keeps the
positions as shares of the view."""
import os
import re
import subprocess
import sys
import time

from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'lib'))
from kmapp import *  # noqa: E402,F401,F403
import instance  # noqa: E402

instance.stop()
app = other = None


def t(line): return int(re.search(r' t=(\d+)', line).group(1))


try:
    subprocess.run(['bin/apklayer', 'settings', 'set', 'window-open.' + PKG, 'normal'], env=instance.ENV, check=True, stdout=subprocess.DEVNULL)  # pinch and look assume the 480 px window (x86 opens maximized)
    cli('clear')
    cli('set', 'look', 'mouse', '0.5', '0.4', '0.1', '1.0')
    cli('set', 'swipe', 'e', '0.2', '0.2', '0.8', '0.2', '600')
    cli('set', 'macro', 'm', '0.1', '0.1', '200', '0.2', '0.2', '200', '0.3', '0.3', '100')
    cli('set', 'pinch', 'p', '0.5', '0.5', '0.05', '0.25', '400')
    cli('set', 'tap', 'q', '0.25', '0.5')
    cli('set', 'hold', 'h', '0.75', '0.25')
    app = App()
    app.expect('ready'); app.expect('size')
    instance.inject(PKG, 'focus')
    n, _ = app.step('key:%d' % F8, 'key:%d' % X, wait='key 52')
    assert not any('touch' in l for l in app.seen[n:]), app.seen[n:]

    # timed swipe: down at the start, up at the end 600 ms later
    n, up = app.step('key:%d' % E, wait='ACTION_UP')
    down = next(l for l in app.seen[n:] if 'ACTION_DOWN' in l)
    dt = t(up) - t(down)
    assert 500 <= dt <= 1100, 'swipe of 600 ms took %d ms' % dt
    near(pointers(down)[0], (0.2, 0.2), 'swipe start'); near(pointers(up)[0], (0.8, 0.2), 'swipe end')
    print('PASS timed swipe: %d ms for 600' % dt, flush=True)

    # macro: three taps, 200 ms and 200 ms apart
    n = len(app.seen)
    instance.inject(PKG, 'key:%d' % M)
    d1 = app.expect('ACTION_DOWN', n); d2 = app.expect('ACTION_DOWN', app.at + 1); d3 = app.expect('ACTION_DOWN', app.at + 1)
    app.expect('ACTION_UP', app.at)  # the last tap's finger lifts
    for d, want in ((d1, (0.1, 0.1)), (d2, (0.2, 0.2)), (d3, (0.3, 0.3))): near(pointers(d)[0], want, 'macro tap')
    assert 150 <= t(d2) - t(d1) <= 450 and 150 <= t(d3) - t(d2) <= 450, (t(d2) - t(d1), t(d3) - t(d2))
    print('PASS macro: three taps %d and %d ms apart' % (t(d2) - t(d1), t(d3) - t(d2)), flush=True)

    # pinch: two fingers from 0.05 to 0.25 of the shorter side (480 px) either side of the centre
    n, first = app.step('key:%d' % P, wait='ACTION_POINTER_DOWN')
    xs = sorted(x for x, _ in pointers(first).values())
    assert len(xs) == 2 and abs(xs[0] - 0.45) < 0.02 and abs(xs[1] - 0.55) < 0.02, first
    app.expect('ACTION_UP', n)
    moves = [l for l in app.seen[n:app.at] if 'ACTION_MOVE' in l and len(pointers(l)) == 2]
    xs = sorted(x for x, _ in pointers(moves[-1]).values())
    assert abs(xs[0] - 0.25) < 0.04 and abs(xs[1] - 0.75) < 0.04, moves[-1]
    print('PASS pinch: fingers %s -> %s' % ([0.45, 0.55], [round(x, 2) for x in xs]), flush=True)

    # mouse look: motion of the locked mouse drags a finger from the centre; past the radius (48 px) it is put down at the centre again
    n, line = app.step('rel:30,0', wait='ACTION_DOWN')
    near(pointers(line)[0], (0.5, 0.4), 'look start')
    line = app.expect('ACTION_MOVE', n)
    near(pointers(line)[0], (0.5625, 0.4), 'look 30 counts')
    n = len(app.seen)
    instance.inject(PKG, 'rel:30,0')
    app.expect('ACTION_UP', n)
    line = app.expect('ACTION_DOWN', app.at)
    near(pointers(line)[0], (0.5, 0.4), 'look recentred')
    assert not [l for l in app.seen if 'generic' in l and 'src=2002' in l], 'the mouse reached the app'
    print('PASS mouse look: drag, recentre', flush=True)
    # sensitivity 2: 20 counts are 40 px; the file is read again at the next key
    cli('set', 'look', 'mouse', '0.5', '0.4', '0.1', '2.0')
    n, _ = app.step('key:%d' % Z, wait='ACTION_UP')
    n, _ = app.step('rel:20,0', wait='ACTION_DOWN')
    line = app.expect('ACTION_MOVE', n)
    near(pointers(line)[0], (0.5 + 40 / 480, 0.4), 'look sensitivity 2')
    print('PASS mouse look sensitivity', flush=True)
    # off: the lock goes and the finger lifts, motion is no touch
    app.step('key:%d' % F8, wait='ACTION_UP')
    n = len(app.seen)
    instance.inject(PKG, 'rel:30,0')
    app.quiet(n)
    n, _ = app.step('key:%d' % F8, 'key:%d' % X, wait='key 52')

    # per window: held finger lifts when the focus leaves, the mapping is still on when it comes back
    other = subprocess.Popen(['bin/apklayer', 'run', 'hello.input'], env=ENV, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, start_new_session=True)
    end = time.monotonic() + 90
    while True:
        try: instance.inject('hello.input', 'blur'); break
        except AssertionError:
            assert time.monotonic() < end, 'no hello.input window'
            time.sleep(1)  # the window of the second app: no event to wait on from here
    n, line = app.step('keydown:%d' % H, wait='ACTION_DOWN')
    near(pointers(line)[0], (0.75, 0.25), 'hold')
    instance.inject(PKG, 'blur')
    app.expect('ACTION_UP', n)
    instance.inject('hello.input', 'focus', 'key:%d' % Q, 'blur')
    n = len(app.seen)
    instance.inject(PKG, 'focus', 'keyup:%d' % H)
    app.quiet(n)
    n, _ = app.step('key:%d' % Q, wait='ACTION_UP')
    near(pointers(next(l for l in app.seen[n:] if 'ACTION_DOWN' in l))[0], (0.25, 0.5), 'tap after the focus came back')
    print('PASS the mapping stays on for its window across a focus change; fingers lift at the loss', flush=True)

    # resize: the same shares
    # the app's size is in its pixels: the logical 360 times the window's scale (150% on a HiDPI desktop)
    scale = int(re.findall(r'configure content \d+x\d+ @(\d+)%', (Path(instance.LOGDIR) / 'shell.log').read_text())[-1])
    n, _ = app.step('resize:360,500', wait='size %d' % (360 * scale // 100))
    for attempt in range(8):  # the app's view settles to the new size a moment after its size line: the share is 0.25, 0.5 once it has
        n, _ = app.step('key:%d' % Q, wait='ACTION_UP')
        got = pointers(next(l for l in app.seen[n:] if 'ACTION_DOWN' in l))[0]
        if abs(got[0] - 0.25) < 0.012 and abs(got[1] - 0.5) < 0.012: break
    near(got, (0.25, 0.5), 'tap after the resize (%d tries)' % (attempt + 1))
    print('PASS resize with the mapping on keeps the positions', flush=True)
finally:
    try: cli('clear')
    except Exception: pass
    if other: os.killpg(other.pid, 9)
    if app: app.close()
    else: instance.stop()
    left = instance.mine('[a]pklayer.host.Main|[b]tload|[a]pklayer-shell')
    assert not left, left
