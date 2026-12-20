#!/usr/bin/env python3
"""apklayer on an X11 desktop with no Wayland compositor (docs/X11.md): a private Xvfb with openbox, WAYLAND_DISPLAY unset, so cli/nested.cpp starts
the nested Wayland compositor (weston, x11 backend). Checks the window on the X side (xwininfo), the app's own picture (`apklayer screenshot`) and the
X side's (ImageMagick import), keys and a click through xdotool into the app, resize, and `apklayer status` naming the backend.
Needs Xvfb, openbox, xdotool, xwininfo, import and weston on the host (apt install xvfb openbox xdotool x11-utils imagemagick weston)."""
import os
import selectors
import shutil
import subprocess
import sys
import threading
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'lib'))
import instance  # noqa: E402  (changes into the repo root)
import pixels  # noqa: E402

EXT = os.environ.get('APKLAYER_X11_DISPLAY')  # an existing X server (a GPU-backed one with DRI3, e.g. rootless Xwayland): no Xvfb/openbox
missing = [t for t in (() if EXT else ('Xvfb', 'openbox')) + ('xdotool', 'xwininfo', 'import', 'weston') if not shutil.which(t)]
if missing:
    sys.exit('SKIP needs ' + ' '.join(missing))
PKG = 'hello.input'
DISP = EXT or ':%d' % (60 + os.getpid() % 30)
instance.ENV.pop('WAYLAND_DISPLAY', None)  # no desktop compositor: the nested route
instance.ENV['DISPLAY'] = DISP
instance.ENV['APKLAYER_BACKEND'] = 'auto'
instance.ENV.setdefault('APKLAYER_NESTED_RENDERER', 'pixman')  # the Xvfb has no DRI3
XENV = dict(os.environ, DISPLAY=DISP)
ENV = dict(instance.ENV, APKLAYER_RUNTIME_DEBUG='1', APKLAYER_DEBUG_INPUT='1', APKLAYER_DISPLAY_WIDTH='480', APKLAYER_DISPLAY_HEIGHT='600',
           APKLAYER_JOPTS='-Dhello.backlog=1 -Dapklayer.runms=90000 -Dapklayer.debugkeys=true')
procs = []
seen = []


def x(*cmd, **kw):
    return subprocess.run(cmd, env=XENV, capture_output=True, text=True, **kw).stdout


def until(what, cond, timeout=30):
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        if cond(): return
        time.sleep(0.3)
    print(x('xwininfo', '-root', '-tree'))
    raise AssertionError('timeout: ' + what)


def weston_window():
    return x('xdotool', 'search', '--class', 'weston').split()[:1]


def xshot(name):
    path = instance.OUT / (name + '.png')
    subprocess.run(['import', '-window', 'root', str(path)], env=XENV, check=True)
    print('CAPTURED ' + str(path), flush=True)
    return path


def reader(proc):
    for line in proc.stdout:
        seen.append(line.rstrip())


try:
    instance.stop()
    if not EXT:
        procs.append(subprocess.Popen(['Xvfb', DISP, '-screen', '0', '1600x1000x24', '-nolisten', 'tcp'], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL))
        until('Xvfb', lambda: subprocess.run(['xwininfo', '-root'], env=XENV, capture_output=True).returncode == 0)
        procs.append(subprocess.Popen(['openbox'], env=XENV, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL))
    DRI3 = 'DRI3' in x('xdpyinfo') and 'Present' in x('xdpyinfo')
    print('INFO X server: DRI3+Present %s' % DRI3, flush=True)
    app = subprocess.Popen(['bin/apklayer', 'run', PKG], env=ENV, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    procs.append(app)
    threading.Thread(target=reader, args=(app,), daemon=True).start()
    until('the nested compositor window on the X server', weston_window, 90)
    win = weston_window()[0]
    print('PASS X window: ' + x('xdotool', 'getwindowname', win).strip(), flush=True)
    status = subprocess.run(['bin/apklayer', 'status'], env=ENV, capture_output=True, text=True).stdout
    line = [l for l in status.splitlines() if l.startswith('display\t')]
    assert line and 'nested' in line[0], 'status: ' + str(line)
    print('PASS status: ' + line[0].replace('\t', ' '), flush=True)
    # the app drew: its own picture, then the X server's (the compositor window is inside it)
    shot = None
    for _ in range(40):
        shot = instance.capture('x11-app', PKG) if instance.mine('[a]pklayer-shell') else None
        if shot and pixels.colors(shot) > 50: break
        time.sleep(1)
    assert shot and pixels.colors(shot) > 50, 'flat app window (apklayer screenshot)'
    print('PASS apklayer screenshot: %d colors' % pixels.colors(shot), flush=True)
    # the X server's picture: the shell's own title bar (shm, drawn by the shell: 236 grey, 480 wide) inside the compositor window. The app's content
    # needs a buffer the compositor can read: on this VM's virtio GPU the app's dmabufs are not (Xvfb has no DRI3), so only the bar is asserted; a real
    # X server with DRI3 shows the content (an INFO line says which)
    BAR = (236, 236, 236)
    bar = None
    for _ in range(30):
        xs = xshot('x11-root')
        im = pixels.Image.open(xs).convert('RGB')
        w, h = im.size
        px = im.load()
        bar = None
        for yy in range(h):  # the bar's top: the first row with a full 480 px run of its grey (rounded corners: a few rows later than its edge)
            xs_ = [xx for xx in range(w) if px[xx, yy] == BAR]
            if len(xs_) >= 470 and xs_[-1] - xs_[0] < 500:
                bar = (xs_[0], yy)
                break
        n = pixels.count(xs, lambda r, g, b: (r, g, b) == BAR)
        if n > 15000 and bar: break
        time.sleep(1)
    assert n > 15000, 'the shell window is not in the X capture (%d title-bar pixels)' % n
    print('PASS X capture: shell title bar %d pixels, its top left at %s' % (n, bar), flush=True)
    bg = max(pixels.Image.open(shot).convert('RGB').getcolors(1 << 20))[1]
    content = pixels.count(xs, lambda r, g, b: (r, g, b) == bg)
    print('%s app content in the X capture: %d pixels of %s' % ('PASS' if DRI3 and content > 5000 else 'INFO', content, bg), flush=True)
    assert content > 5000 or not DRI3 or instance.ENV.get('APKLAYER_NESTED_RENDERER') == 'pixman', 'app content black on a DRI3 X server'
    # content origin in root coordinates: the bar's top left, 46 px below it
    cx, cy = bar[0], bar[1] + 46

    def text():
        return [l[l.index('text=') + 5:] for l in seen if '[hello-input] text=' in l]

    def click(px, py, *extra):
        x('xdotool', 'mousemove', str(cx + px), str(cy + py), 'click', *extra, '1')

    x('xdotool', 'windowfocus', '--sync', win)
    click(240, 82)  # the field
    x('xdotool', 'key', 'h', 'i', 'period', 'minus', 'slash')
    until('typed text through X key events', lambda: any(t.endswith('hi.-/') for t in text()), 20)
    print('PASS keyboard: xdotool typed %r into the app' % text()[-1], flush=True)
    x('xdotool', 'key', 'ctrl+a')
    x('xdotool', 'key', 'Z')
    until('Ctrl+A then a key replaces the text', lambda: text()[-1] == 'Z', 20)
    print('PASS keyboard: ctrl+a, Z -> %r' % text()[-1], flush=True)
    click(240, 154)  # "Copy Android text"
    until('a pointer click on a button', lambda: any('clip=android-copy' in l for l in seen), 20)
    print('PASS pointer click on the Copy button', flush=True)
    # drag: press at the field's left edge, drag over the whole text, release; the selection is replaced by the next key
    x('xdotool', 'key', 'ctrl+a', 'a', 'b', 'c', 'd', 'e', 'f')
    until('typed abcdef', lambda: text()[-1] == 'abcdef', 20)
    before = len(seen)
    x('xdotool', 'mousemove', str(cx + 6), str(cy + 82), 'mousedown', '1')
    time.sleep(1.2)  # a long press selects the word (as tests/vm/input-inject.py)
    x('xdotool', 'mousemove_relative', '40', '0', 'mousemove_relative', '40', '0', 'mouseup', '1')  # the drag part: motion with the button down, then release
    x('xdotool', 'key', 'Q')
    time.sleep(2)
    until('a long press and drag selected the word, Q replaced it', lambda: text()[-1] == 'Q', 20)
    print('PASS pointer press, hold and drag selected the text, Q replaced it', flush=True)
    # the desktop's X clipboard into the app: weston's X11 backend does not bridge X selections to its Wayland clients (docs/X11.md), so this is
    # reported, not asserted; the native X11 backend (xcb selections) closes it
    if shutil.which('xclip'):
        subprocess.run(['xclip', '-selection', 'clipboard', '-i'], input='from-x11', text=True, env=XENV, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=3)
        click(240, 232)  # "Paste host text"
        time.sleep(3)
        print('INFO X clipboard -> app: ' + ('arrived' if any('from-x11' in l for l in seen) else 'not bridged by the nested compositor'), flush=True)
finally:
    unclean = instance.stop()
    for p in reversed(procs):
        p.terminate()
    for p in procs:
        try: p.wait(5)
        except subprocess.TimeoutExpired: p.kill()
    instance.assert_clean()
    print('\n'.join(l for l in seen if 'nested' in l or 'apklayer:' in l)[:2000])
    print('\n'.join(seen[-8:]))
