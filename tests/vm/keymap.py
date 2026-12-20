#!/usr/bin/env python3
"""The key mapping of touch-only games (bridge/shell/keymap.c, cli/keymap.cpp, docs/KEYMAP.md) through the shell's test input (instance.inject):
a mapped key is a tap, a swipe, a held finger, or a joystick finger that moves with four keys, next to each other as separate pointers; a key with no
binding still reaches the app; the toggle key turns it all off and on; the editor (Ctrl+F8: click a spot, press a key; right click deletes) writes the
file the CLI lists. hello.keymap prints every touch as pointer ids and shares of its view, so the checks do not depend on the window's size."""
import os
from pathlib import Path
import re
import selectors
import signal
import subprocess
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'lib'))
import instance  # noqa: E402  (changes into the repo root)
PKG = 'hello.keymap'
ENV = dict(instance.ENV, APKLAYER_NAVBAR='off', APKLAYER_DEBUG_INPUT='1', APKLAYER_DISPLAY_WIDTH='480', APKLAYER_DISPLAY_HEIGHT='600',
           APKLAYER_JOPTS='-Dapklayer.runms=60000')
Q, E, W, A, S, D, X, R, SPACE, F8, ESC = 16, 18, 17, 30, 31, 32, 45, 19, 57, 66, 1
seen = []
at = 0  # index in seen of the line expect() found
instance.stop()


def cli(*args):
    return subprocess.run(['bin/apklayer', 'keymap', PKG, *args], env=ENV, check=True, capture_output=True, text=True).stdout


app = None
try:
    cli('clear')
    cli('set', 'tap', 'q', '0.25', '0.5')
    cli('set', 'swipe', 'e', '0.2', '0.2', '0.8', '0.2')
    cli('set', 'hold', 'space', '0.75', '0.25')
    cli('set', 'joystick', 'w', 's', 'a', 'd', '0.5', '0.8', '0.1')
    assert len(cli('list').splitlines()) == 4, cli('list')
    assert subprocess.run(['bin/apklayer', 'keymap', PKG, 'set', 'tap', 'q', '2', '0'], env=ENV, capture_output=True).returncode != 0, 'a position outside 0..1 was accepted'

    app = subprocess.Popen(['bin/apklayer', 'run', PKG], env=ENV, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, start_new_session=True)
    selector = selectors.DefaultSelector()
    selector.register(app.stdout, selectors.EVENT_READ)
    pending = b''
    log = open(instance.OUT / 'keymap.log', 'wb')

    def expect(what, after=0):
        """Reads the app's output until a line from index `after` on contains `what`; returns it."""
        global pending
        end = time.monotonic() + 90
        while not any(what in l for l in seen[after:]):
            assert selector.select(30) and time.monotonic() < end, 'no "%s"; last lines: %s' % (what, seen[-6:])
            data = os.read(app.stdout.fileno(), 65536)
            assert data, 'the app ended without "%s"' % what
            log.write(data)
            pending += data
            *lines, pending = pending.split(b'\n')
            for raw in lines:
                line = raw.decode(errors='replace')
                if '[hello-keymap]' in line:
                    seen.append(line)
                    print(line, flush=True)
        global at
        at = next(i for i in range(after, len(seen)) if what in seen[i])
        return seen[at]

    def pointers(line):
        return {int(i): (float(x), float(y)) for i, x, y in re.findall(r'p(\d+)=([\d.]+),([\d.]+)', line)}

    def near(got, want, what):
        assert abs(got[0] - want[0]) < 0.01 and abs(got[1] - want[1]) < 0.01, '%s: %s, expected %s' % (what, got, want)

    def step(*steps, wait):
        n = len(seen)
        instance.inject(PKG, *steps)
        return n, expect(wait, n)

    expect('ready')
    expect('size')
    instance.inject(PKG, 'focus')
    shell = (Path(instance.LOGDIR) / 'shell.log').read_text()
    cw, ch = [int(v) for v in re.findall(r'configure content (\d+)x(\d+)', shell)[-1]]

    # off: a key is a key
    n, line = step('key:%d' % Q, wait='key 45')
    assert not any('touch' in l for l in seen[n:]), seen[n:]
    # on: the toggle key is the shell's, not the app's
    n, _ = step('key:%d' % F8, 'key:%d' % X, wait='key 52')
    assert not any('touch' in l or 'key 139' in l for l in seen[n:]), 'toggle reached the app or touched: %s' % seen[n:]
    # an unmapped key still types, a mapped one is a tap at its place
    n, line = step('key:%d' % Q, wait='ACTION_UP')
    down = next(l for l in seen[n:] if 'ACTION_DOWN' in l)
    near(pointers(down)[0], (0.25, 0.5), 'tap')
    assert not any('key 45' in l for l in seen[n:]), 'the mapped key reached the app too'
    # a swipe: down at the start, moves, up at the end
    n, line = step('key:%d' % E, wait='ACTION_UP')
    moves = [pointers(l)[0] for l in seen[n:] if 'ACTION_MOVE' in l]
    near(pointers(next(l for l in seen[n:] if 'ACTION_DOWN' in l))[0], (0.2, 0.2), 'swipe start')
    steps = sum(int(re.search(r' h=(\d+)', l).group(1)) + 1 for l in seen[n:] if 'ACTION_MOVE' in l)  # the app batches moves between frames: count the samples
    assert steps >= 8, (steps, moves)
    near(pointers(line)[0], (0.8, 0.2), 'swipe end')
    # a held finger and a joystick finger together: two pointers, the joystick's moves with the keys
    n, line = step('keydown:%d' % SPACE, wait='ACTION_DOWN')
    near(pointers(line)[0], (0.75, 0.25), 'hold')
    n, line = step('keydown:%d' % W, wait='ACTION_POINTER_DOWN')
    assert len(pointers(line)) == 2, line
    near(pointers(line)[1], (0.5, 0.8), 'joystick start')
    instance.inject(PKG, 'keydown:%d' % D)
    mark = len(seen)
    while True:  # up and right: the joystick finger ends up-right of its centre, by 0.1 of the shorter side
        line = expect('ACTION_MOVE', mark)
        mark = at + 1
        if len(pointers(line)) == 2 and pointers(line)[1][0] > 0.55: break
    assert pointers(line)[1][1] < 0.77, line
    near(pointers(line)[0], (0.75, 0.25), 'the held finger stays')
    mark = len(seen)
    instance.inject(PKG, 'keyup:%d' % W, 'keyup:%d' % D)
    line = expect('ACTION_POINTER_UP', mark)
    near(pointers(line)[1], (0.6, 0.8), 'joystick: with up released only right is left (0.1 of the shorter side = 48 px of 480)')  # an up keeps the last position
    mark = len(seen)
    instance.inject(PKG, 'keyup:%d' % SPACE)
    expect('ACTION_UP', mark)

    # off again: the key is a key
    n, _ = step('key:%d' % F8, 'key:%d' % Q, wait='key 45')
    assert not any('touch' in l for l in seen[n:]), seen[n:]

    # the editor: Ctrl+F8, click a spot, press a key (saved), right click on a spot deletes it, Esc ends; then the mapping works
    instance.inject(PKG, 'combo:ctrl+%d' % F8, 'click:%d,%d' % (cw * 6 // 10, ch * 4 // 10), 'key:%d' % R,
                    'rclick:%d,%d' % (cw // 4, ch // 2), 'key:%d' % ESC)
    listed = cli('list')
    assert re.search(r'^tap r 0\.[56]\d* 0\.[34]\d*$', listed, re.M), 'the editor did not save the spot: ' + listed
    assert not re.search(r'^tap q ', listed, re.M), 'right click did not delete: ' + listed
    n, _ = step('key:%d' % F8, 'key:%d' % R, wait='ACTION_UP')
    near(pointers(next(l for l in seen[n:] if 'ACTION_DOWN' in l))[0], (0.6, 0.4), 'edited tap')
    n, _ = step('key:%d' % Q, wait='key 45')  # q is unmapped now
    print('PASS tap, swipe, hold, joystick with two fingers, unmapped keys, toggle, editor and CLI', flush=True)
finally:
    try: cli('clear')
    except Exception: pass
    instance.stop()
    if app and app.poll() is None: os.killpg(app.pid, signal.SIGKILL)
    if app: app.wait()
    left = instance.mine('[a]pklayer.host.Main|[b]tload|[a]pklayer-shell')
    assert not left, left
