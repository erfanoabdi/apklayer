#!/usr/bin/env python3
"""Drag and drop from the desktop into an app on a real Wayland compositor (GNOME's Mutter): wl_data_device's own drag source (a GTK3 Wayland client,
tests/vm/dnd-source.py) -> the shell -> Android's DragEvent, with no 12to11 (dnd.py is the X11 route). Real pointer input (uinput) on the desktop, so it
runs alone. Super+Left / Super+Right tile the source and the app into the screen's halves: no window geometry is needed, boxes and targets are fractions
of the screen (the top panel is ~4 %). Same checks as dnd.py. Needs python3-gi with Gtk 3, GNOME's tiling shortcuts."""
import hashlib
import os
import shutil
import subprocess
import sys
import struct
import tempfile
import threading
import time
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'lib'))
import instance  # noqa: E402  (changes into the repo root)

if subprocess.run([sys.executable, '-c', 'import gi'], capture_output=True).returncode: sys.exit('SKIP needs python3-gi')
ENV = dict(instance.ENV, APKLAYER_RUNTIME_DEBUG='1', APKLAYER_DEBUG_INPUT='1', APKLAYER_JOPTS='-Dapklayer.runms=120000')
SHELL_LOG = Path(instance.LOGDIR) / 'shell.log'
seen, src_out = [], []
procs = []
tmp = Path(tempfile.mkdtemp(prefix='apklayer-dnd-'))
KEY_LEFT, KEY_RIGHT = 105, 106


def until(what, cond, timeout=20):
    end = time.monotonic() + timeout
    while not cond():
        assert time.monotonic() < end, 'timeout: ' + what
        time.sleep(0.2)


def png():
    w = 64
    raw = b''.join(b'\0' + os.urandom(w * 3) for _ in range(w))

    def chunk(kind, data):
        return struct.pack('>I', len(data)) + kind + data + struct.pack('>I', zlib.crc32(kind + data))
    return b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, w, 8, 2, 0, 0, 0)) + chunk(b'IDAT', zlib.compress(raw)) + chunk(b'IEND', b'')


def log():
    return SHELL_LOG.read_text(errors='replace') if SHELL_LOG.exists() else ''


def pump(proc, into):
    threading.Thread(target=lambda: [into.append(l.rstrip()) for l in proc.stdout], daemon=True).start()


def drag(box, down, expect):
    """From the source's box (0 text, 1 file, 2 png; the left half) to the app (the right half), `down` of the screen's height; then a line of the app with `expect`."""
    enters, mark = log().count('dnd enter'), len(seen)
    y0 = 40 + 960 * (2 * box + 1) // 6
    instance.keys('drag:250,%d,750,%d' % (y0, 40 + int(960 * down)))
    until('the drag entering the app', lambda: log().count('dnd enter') > enters, 5)
    until('the app logging ' + expect, lambda: any(expect in l for l in seen[mark:]), 10)
    return seen[mark:]


try:
    instance.stop()
    assert subprocess.run(['sh', '-c', 'loginctl show-session $(loginctl show-user $(id -u) --value -p Display) --value -p LockedHint'], capture_output=True, text=True).stdout.strip() != 'yes', 'the desktop is locked'
    app = subprocess.Popen(['bin/apklayer', 'run', 'hello.drop'], env=ENV, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    procs.append(app)
    pump(app, seen)
    until('hello-drop ready', lambda: any('[hello-drop] ready' in l for l in seen), 90)
    time.sleep(2)
    instance.keys('combo:super+%d' % KEY_RIGHT)  # the new window has the focus: the right half
    data = tmp / 'a file.bin'
    data.write_bytes(os.urandom(70000))
    image = tmp / 'image.png'
    image.write_bytes(png())
    source = subprocess.Popen([sys.executable, 'tests/vm/dnd-source.py', str(data), str(image)], env=dict(ENV, GDK_BACKEND='wayland', GDK_SCALE='1'),
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    procs.append(source)
    pump(source, src_out)
    until('the drag source window', lambda: 'source ready' in src_out, 20)
    time.sleep(1)
    instance.keys('abs:500,500', 'click', 'combo:super+%d' % KEY_LEFT)  # a click on the source (centred, above the app) focuses it: the left half
    time.sleep(1.5)  # the tiling animation and the apps' resize
    lines = drag(0, 0.25, 'item 0 text=dragged text')
    assert sum('[hello-drop] location' in l for l in lines) > 1, 'no hover: the drop itself gives one location: %r' % lines
    print('PASS desktop drag hovering -> DragEvent locations before the drop', flush=True)
    print('PASS desktop text -> OnDragListener', flush=True)
    drag(1, 0.25, 'len=70000 sha=' + hashlib.sha1(data.read_bytes()).hexdigest())
    print('PASS desktop file -> content Uri with the same bytes', flush=True)
    b = image.read_bytes()
    drag(2, 0.25, 'type=image/png len=%d sha=%s' % (len(b), hashlib.sha1(b).hexdigest()))
    print('PASS desktop PNG -> content Uri with the same bytes', flush=True)
    drag(0, 0.75, '[hello-drop] edit=dragged text')
    print('PASS desktop text -> EditText (no listener)', flush=True)
    mark = len(seen)  # a drag the app starts itself (long press, View.startDragAndDrop), dropped a little further on
    instance.inject('hello.drop', 'press:60,60')
    time.sleep(1)
    instance.inject('hello.drop', 'move:140,120')
    time.sleep(1)
    held = tmp / 'held.png'
    subprocess.run(['bin/apklayer', 'screenshot', 'hello.drop', str(held)], env=ENV, check=True, capture_output=True)
    from PIL import Image
    rgb = Image.open(held).convert('RGB').tobytes()
    magenta = sum(r > 150 and g < 90 and b > 150 for r, g, b in zip(rgb[0::3], rgb[1::3], rgb[2::3]))
    assert magenta > 1000, 'no drag shadow on the window: %d magenta pixels' % magenta
    print('PASS the drag shadow is drawn while dragging (%d px)' % magenta, flush=True)
    instance.inject('hello.drop', 'release:140,120')
    until('the app\'s own drag dropped and ended', lambda: any('item 0 text=local drag' in l for l in seen[mark:]) and any('ended taken=true' in l for l in seen[mark:]), 10)
    print('PASS startDragAndDrop inside the app -> drop on its OnDragListener', flush=True)
    time.sleep(1)  # the popup of that drag is gone
    instance.inject('hello.drop', 'press:60,60')
    time.sleep(1)
    instance.inject('hello.drop', 'move:200,250', 'release:200,250')
    until('the drop on the app\'s popup window', lambda: any('popup got local drag' in l for l in seen), 10)
    print('PASS a drag inside the app drops on another of its windows', flush=True)
    # the app's global drag, long-pressed with the real pointer (the app: right half) and released on the source window (its text box: top left)
    instance.keys('abs:750,250', 'down', 'sleep:1000', 'abs:700,250', 'abs:520,240', 'abs:300,220', 'abs:250,200', 'sleep:500', 'up')
    until('the desktop window receiving the app\'s drag', lambda: 'source got local drag' in src_out, 10)
    assert 'drag icon 48x48' in log(), 'the desktop drag got no icon (the app\'s shadow)'
    print('PASS app drag (DRAG_FLAG_GLOBAL) -> dropped on a desktop window', flush=True)
finally:
    instance.stop()
    for p in reversed(procs):
        p.terminate()
    for p in procs:
        try: p.wait(5)
        except subprocess.TimeoutExpired: p.kill()
    shutil.rmtree(tmp, ignore_errors=True)
    instance.assert_clean()
    print('\n'.join(l for l in seen if 'hello-drop' in l or 'apklayer] drop' in l)[-2000:])
    print('\n'.join(l for l in log().splitlines() if 'dnd' in l)[-1000:])
