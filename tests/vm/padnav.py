#!/usr/bin/env python3
"""Controller navigation of apklayer-manager (manager/src/padnav.cpp, Game Mode without keyboard): a uinput Xbox 360 pad (tests/lib/uinput_pad.py) in a
directory of its own drives the app list: D-pad and left stick move the highlight, A selects the app and then opens it (the app runs), B goes back,
X stops it. The manager is the build in manager/b (APKLAYER_MANAGER_BUILD overrides)."""
import os
from pathlib import Path
import re
import selectors
import shutil
import signal
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'lib'))
import instance  # noqa: E402  (changes into the repo root)
PKG = 'com.android.test.uibench'
MANAGER = os.path.join(os.environ.get('APKLAYER_MANAGER_BUILD', 'manager/b'), 'apklayer-manager')
DIR = tempfile.mkdtemp(prefix='apklayer-padnav-', dir=instance.ROOT)  # not /tmp: nodev there
ENV = dict(instance.ENV, APKLAYER_PADNAV='1', APKLAYER_INPUT_DIR=DIR, APKLAYER_CLI=str(instance.ROOT / 'bin/apklayer'), APKLAYER_INSTANCE=instance.INSTANCE)
marker = Path(ENV.get('XDG_DATA_HOME', Path.home() / '.local/share')) / 'apklayer/setup-done'  # else the first-run checklist covers the pages
made_marker = not marker.exists()
if made_marker:
    marker.parent.mkdir(parents=True, exist_ok=True)
    marker.touch()
instance.stop()
mgr = subprocess.Popen([MANAGER], env=ENV, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, start_new_session=True)
helper = subprocess.Popen(['sudo', '-n', 'python3', 'tests/lib/uinput_pad.py', DIR], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, start_new_session=True)
sel = selectors.DefaultSelector()
sel.register(mgr.stdout, selectors.EVENT_READ)
seen, pending = [], b''


def expect(what, after=0, seconds=60):
    global pending
    end = time.monotonic() + seconds
    while not any(what in l for l in seen[after:]):
        assert time.monotonic() < end and sel.select(5) is not None, 'no "%s"; seen: %s' % (what, seen[-8:])
        if not sel.select(1): continue
        data = os.read(mgr.stdout.fileno(), 65536)
        assert data, 'the manager ended without "%s"; seen: %s' % (what, seen[-8:])
        pending += data
        *lines, pending = pending.split(b'\n')
        for raw in lines:
            line = raw.decode(errors='replace')
            if 'apklayer-manager: pad' in line:
                seen.append(line)
                print(line, flush=True)
    return next(l for l in seen[after:] if what in l)


def pad(*lines):
    helper.stdin.write(''.join(l + '\n' for l in lines).encode())
    helper.stdin.flush()


def running():
    out = subprocess.run(['bin/apklayer', 'list', '--tsv'], env=instance.ENV, capture_output=True, text=True).stdout
    return next((l.split('\t')[5] for l in out.splitlines() if l.split('\t')[0] == PKG), None)


def press(code):
    pad('key %d 1' % code, 'sync', 'key %d 0' % code, 'sync')


try:
    time.sleep(8)  # the manager's first refresh (its window and apps list) and the pad node: the loop below retries presses instead of trusting this
    pad('create Xbox_360_Test_Pad 045e 028e')
    n = len(seen)
    # the manager finds the pad within a second; presses before the list is loaded do nothing, so press until the first row answers
    end = time.monotonic() + 60
    while not any('pad row' in l for l in seen[n:]) and time.monotonic() < end:
        pad('abs 17 1', 'sync', 'abs 17 0', 'sync')
        try: expect('pad row', n, 3)
        except AssertionError: pass
    first = expect('pad row', n)
    assert ' pad row 0 ' in first, first
    # D-pad down moves to the next row, the left stick up back (the list is in the CLI's order and shows every app of this tree: walk down to the app first)
    rows = [first]
    down, up = ('abs 17 1', 'sync', 'abs 17 0', 'sync'), ('abs 1 -32768', 'sync', 'abs 1 0', 'sync')
    while PKG not in rows[-1]:
        n = len(seen)
        pad(*down)
        rows.append(expect('pad row', n))
        assert ' pad row %d ' % (len(rows) - 1) in rows[-1] and len(rows) < 60, rows
    at = len(rows) - 1
    first_move, back = (down, up) if at == 0 else (up, down)  # at the first row: down and up again; else up and down again
    n = len(seen)
    pad(*first_move)
    other = expect('pad row', n)
    assert ' pad row %d ' % (1 if at == 0 else at - 1) in other and PKG not in other, other
    n = len(seen)
    pad(*back)
    assert ' pad row %d ' % at in expect('pad row', n) and PKG in seen[-1], seen[-1]
    n = len(seen)
    press(304)  # A: select
    assert PKG in expect('pad select', n)
    n = len(seen)
    press(305)  # B: back to the list
    expect('pad back', n)
    n = len(seen)
    press(304)  # A: select again
    expect('pad select', n)
    assert running() == '0', running()
    n = len(seen)
    press(304)  # A: open
    assert PKG in expect('pad open', n)
    end = time.monotonic() + 90
    while running() != '1' and time.monotonic() < end: time.sleep(1)
    assert running() == '1', 'the app did not start'
    n = len(seen)
    press(307)  # X: stop
    assert PKG in expect('pad stop', n)
    end = time.monotonic() + 60
    while running() != '0' and time.monotonic() < end: time.sleep(1)
    assert running() == '0', 'the app did not stop'
    print('PASS padnav: D-pad and stick move the highlight over %d rows, A selects, B goes back, A opens (the app runs), X stops it' % len(rows), flush=True)
finally:
    try:
        pad('quit')
        helper.stdin.close()
        helper.wait(10)
    except Exception:
        pass
    if mgr.poll() is None: os.killpg(mgr.pid, signal.SIGKILL)
    mgr.wait()
    if helper.poll() is None: subprocess.run(['sudo', '-n', 'kill', '-9', str(helper.pid)])
    helper.wait()
    instance.stop()
    shutil.rmtree(DIR, ignore_errors=True)
    if made_marker: marker.unlink(missing_ok=True)
    left = instance.mine('[a]pklayer-manager|[a]pklayer.host.Main|[b]tload|[a]pklayer-shell|[u]input_pad')
    assert not left, left
