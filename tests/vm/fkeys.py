#!/usr/bin/env python3
"""F1-F10 and F12 reach the app as KEYCODE_F1..F12 (131..142); F11 is the window's fullscreen key (keyboard.c) and never reaches it: evdev keys 59-68, 87, 88 injected into the shell's seat (instance.inject), through its xkb
(bridge/shell/keyboard.c keysym_to_android)."""
import os
from pathlib import Path
import signal
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'lib'))
import instance  # noqa: E402  (changes into the repo root)
PKG = 'hello.input'
EVDEV = list(range(59, 69)) + [87, 88]
ENV = dict(instance.ENV, APKLAYER_DISPLAY_WIDTH='480', APKLAYER_DISPLAY_HEIGHT='600', APKLAYER_JOPTS='-Dapklayer.runms=60000')
instance.stop()
app = subprocess.Popen(['bin/apklayer', 'run', PKG], env=ENV, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, start_new_session=True)
try:
    got, sent, seen = [], False, []
    for line in app.stdout:  # the app ends itself after apklayer.runms
        seen.append(line)
        if '[hello-input] plain keys at' in line and not sent:
            sent = True
            instance.inject(PKG, 'focus', *['key:%d' % k for k in EVDEV])
        if '[hello-input] fkey code=' in line:
            got.append(int(line.split('code=')[1]))
            if len(got) == len(EVDEV) - 1: break
    print('F-key codes seen: %s' % got, flush=True)
    if not got: print(''.join(seen[-25:]), flush=True)
    assert got == [c for c in range(131, 143) if c != 141], 'want KEYCODE_F1..F10, F12 in order'
    print('PASS F1-F10, F12 arrive as KEYCODE_F1..F12 (F11 = fullscreen)', flush=True)
finally:
    subprocess.run(['bin/apklayer', 'stop', PKG], env=ENV, capture_output=True)
    instance.stop()
    if app.poll() is None: os.killpg(app.pid, signal.SIGKILL)
