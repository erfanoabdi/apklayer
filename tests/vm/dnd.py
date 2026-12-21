#!/usr/bin/env python3
"""Drag and drop from the desktop into an app (docs/X11.md): an X11 drag source (dnd-source.py, XDND) -> 12to11 -> wl_data_device -> the shell ->
Android's DragEvent. A private Xvfb + openbox (APKLAYER_X11_DISPLAY=:N uses an existing X server; it moves that server's pointer). Text, a file and a
PNG dropped on a view with an OnDragListener, text on a plain EditText. Needs 12to11 (PATH), xdotool, python3-gi with Gtk 3, Xvfb, openbox."""
import hashlib
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import threading
import time
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'lib'))
import instance  # noqa: E402  (changes into the repo root)

EXT = os.environ.get('APKLAYER_X11_DISPLAY')
missing = [t for t in ([] if EXT else ['Xvfb', 'openbox']) + ['12to11', 'xdotool', 'xprop', 'xwininfo'] if not shutil.which(t)]
if missing or subprocess.run([sys.executable, '-c', 'import gi'], capture_output=True).returncode:
    sys.exit('SKIP needs ' + ' '.join(missing or ['python3-gi']))
DISP = EXT or ':%d' % (60 + os.getpid() % 30)
XENV = dict(os.environ, DISPLAY=DISP, GDK_BACKEND='x11', GDK_SCALE='1', GTK_MODULES='', NO_AT_BRIDGE='1')
instance.ENV.pop('WAYLAND_DISPLAY', None)
instance.ENV.update(DISPLAY=DISP, APKLAYER_BACKEND='auto', APKLAYER_NESTED='12to11', RENDERER='picture')  # no DRI3 on Xvfb: wl_shm (docs/X11.md)
ENV = dict(instance.ENV, APKLAYER_RUNTIME_DEBUG='1', APKLAYER_DEBUG_INPUT='1', APKLAYER_DISPLAY_WIDTH='480', APKLAYER_DISPLAY_HEIGHT='600',
           APKLAYER_JOPTS='-Dapklayer.runms=90000')
SHELL_LOG = Path(instance.LOGDIR) / 'shell.log'
procs, seen = [], []
tmp = Path(tempfile.mkdtemp(prefix='apklayer-dnd-'))


def x(*cmd):
    return subprocess.run(cmd, env=XENV, capture_output=True, text=True).stdout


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


def app_window():
    for i in x('xprop', '-root', '_NET_CLIENT_LIST').replace(',', ' ').split():
        if i.startswith('0x') and '"hello.drop"' in x('xprop', '-id', i, 'WM_CLASS'): return i


def geometry(win):
    info = dict(l.strip().split(':', 1) for l in x('xwininfo', '-id', win).splitlines() if ':' in l)
    return tuple(int(info[k]) for k in ('Absolute upper-left X', 'Absolute upper-left Y', 'Width', 'Height'))


def log():
    return SHELL_LOG.read_text(errors='replace') if SHELL_LOG.exists() else ''


def drag(box, down, expect):
    """From the source's box (0 text, 1 file, 2 png) into the app's window, `down` its height; then a line of the app containing `expect`."""
    enters, mark = log().count('dnd enter'), len(seen)
    ax, ay, aw, ah = geometry(win)
    sx, sy, sw, sh = geometry(source)
    fx, fy, tx, ty = sx + sw // 2, sy + sh * (2 * box + 1) // 6, ax + aw // 2, ay + int(ah * down)
    x('xdotool', 'mousemove', str(fx), str(fy), 'mousedown', '1')
    for i in range(1, 9):  # XDND needs motion: the source starts the drag past a threshold
        x('xdotool', 'mousemove', str(fx + (tx - fx) * i // 8), str(fy + (ty - fy) * i // 8))
        time.sleep(0.05)
    try:
        def over():
            x('xdotool', 'mousemove_relative', '1', '0', 'mousemove_relative', '--', '-1', '0')
            return log().count('dnd enter') > enters
        until('the drag entering the app', over, 10)
    finally:
        x('xdotool', 'mouseup', '1')
    until('the app logging ' + expect, lambda: any(expect in l for l in seen[mark:]))


try:
    instance.stop()
    if not EXT:
        procs.append(subprocess.Popen(['Xvfb', DISP, '-screen', '0', '1600x1000x24', '-nolisten', 'tcp'], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL))
        until('Xvfb', lambda: subprocess.run(['xwininfo', '-root'], env=XENV, capture_output=True).returncode == 0)
        procs.append(subprocess.Popen(['openbox'], env=XENV, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL))
        until('openbox', lambda: 'window id' in x('xprop', '-root', '_NET_SUPPORTING_WM_CHECK'))
    app = subprocess.Popen(['bin/apklayer', 'run', 'hello.drop'], env=ENV, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    procs.append(app)
    threading.Thread(target=lambda: [seen.append(l.rstrip()) for l in app.stdout], daemon=True).start()
    until('hello-drop ready', lambda: any('[hello-drop] ready' in l for l in seen) and app_window(), 90)
    win = app_window()
    x('xdotool', 'windowmove', '--sync', win, '40', '60')
    time.sleep(2)  # the first frame and the layout
    data = tmp / 'a file.bin'
    data.write_bytes(os.urandom(70000))
    image = tmp / 'image.png'
    image.write_bytes(png())
    procs.append(subprocess.Popen([sys.executable, 'tests/vm/dnd-source.py', str(data), str(image)], env=XENV))
    def source_window():
        return x('xdotool', 'search', '--onlyvisible', '--pid', str(procs[-1].pid)).split()
    until('the drag source window', source_window)
    source = source_window()[0]
    ax, ay, aw, ah = geometry(win)
    x('xdotool', 'windowmove', '--sync', source, str(ax + aw + 100), str(ay + 100))  # beside the app, whatever the desktop's scale
    x('xdotool', 'windowraise', source)
    time.sleep(1)
    drag(0, 0.25, 'item 0 text=dragged text')
    print('PASS desktop text -> OnDragListener', flush=True)
    drag(1, 0.25, 'len=70000 sha=' + hashlib.sha1(data.read_bytes()).hexdigest())
    print('PASS desktop file -> content Uri with the same bytes', flush=True)
    b = image.read_bytes()
    drag(2, 0.25, 'type=image/png len=%d sha=%s' % (len(b), hashlib.sha1(b).hexdigest()))
    print('PASS desktop PNG -> content Uri with the same bytes', flush=True)
    drag(0, 0.75, '[hello-drop] edit=dragged text')
    print('PASS desktop text -> EditText (no listener)', flush=True)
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
