#!/usr/bin/env python3
"""apklayer on an X11 desktop with no Wayland compositor (docs/X11.md): a private Xvfb with openbox, WAYLAND_DISPLAY unset, so cli/nested.cpp starts
a nested Wayland compositor: 12to11 (one X window per app window) when it is on PATH, else
weston's x11 backend (APKLAYER_NESTED picks one). Checks the window on the X side (xwininfo), the app's own picture (`apklayer screenshot`) and the
X side's (ImageMagick import), keys and a click through xdotool into the app, resize, and `apklayer status` naming the backend; with 12to11 also two apps in two windows of their own and a resize by the
window manager.
Needs Xvfb, openbox, xdotool, xwininfo, import and weston on the host (apt install xvfb openbox xdotool x11-utils imagemagick weston)."""
import os
import re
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
NESTED = os.environ.get('APKLAYER_NESTED') or ('12to11' if shutil.which('12to11') else 'weston')
DESKTOP = bool(EXT) and os.environ.get('APKLAYER_X11_DESKTOP') == '1'  # EXT is a real desktop (KDE X11: a window manager, a root picture), not a rootless Xwayland
XWL = bool(EXT) and not DESKTOP
ROOTLESS = NESTED == '12to11'  # each app window is an X window of its own, framed by the window manager
missing = [t for t in (() if EXT else ('Xvfb', 'openbox')) + ('xprop', 'xdotool', 'xwininfo', 'import', NESTED) if not shutil.which(t)]
if missing:
    sys.exit('SKIP needs ' + ' '.join(missing))
PKG = 'hello.input'
DISP = EXT or ':%d' % (60 + os.getpid() % 30)
instance.ENV.pop('WAYLAND_DISPLAY', None)  # no desktop compositor: the nested route
instance.ENV['DISPLAY'] = DISP
instance.ENV['APKLAYER_BACKEND'] = 'auto'
instance.ENV['APKLAYER_NESTED'] = NESTED
instance.ENV.setdefault('APKLAYER_NESTED_RENDERER', 'pixman')  # the Xvfb has no DRI3
XENV = dict(os.environ, DISPLAY=DISP)


def desktop_scale():
    """The window scale of the X server as KDE publishes it: Xft.dpi / 96 (192 = 200 %), whole numbers (the nested compositors scale by whole factors); 1 on a private Xvfb."""
    m = re.search(r'Xft\.dpi:\s*(\d+)', subprocess.run(['xprop', '-root', 'RESOURCE_MANAGER'], env=XENV, capture_output=True, text=True).stdout.replace('\\n', '\n').replace('\\t', '\t'))
    return max(1, round(int(m.group(1)) / 96)) if m else 1


S = int(os.environ.get('APKLAYER_X11_SCALE') or desktop_scale())  # X coordinates and captures are physical pixels: logical sizes times S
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


def app_window(pkg):
    """12to11: the X window of an app (WM_CLASS is its package)."""
    for i in x('xprop', '-root', '_NET_CLIENT_LIST').replace(',', ' ').split():
        if i.startswith('0x') and '"%s"' % pkg in x('xprop', '-id', i, 'WM_CLASS'): return [i]
    return []


def geometry(win):
    info = dict(l.strip().split(':', 1) for l in x('xwininfo', '-id', win).splitlines() if ':' in l)
    return tuple(int(info[k]) for k in ('Absolute upper-left X', 'Absolute upper-left Y', 'Width', 'Height'))


def xshot(name):
    path = instance.OUT / (name + '.png')
    # a rootless server (Xwayland) cannot give its root's picture: the compositor's own window then
    subprocess.run(['import', '-window', weston_window()[0] if XWL and not ROOTLESS else 'root', str(path)], env=XENV, check=True)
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
        # the window manager must run before weston maps its window: framed after, the window stayed unviewable and the root capture black in about half of the runs
        until('openbox', lambda: 'window id' in x('xprop', '-root', '_NET_SUPPORTING_WM_CHECK'))
    print('INFO scale %d (Xft.dpi, whole window scale)' % S, flush=True)
    DRI3 = 'DRI3' in x('xdpyinfo') and 'Present' in x('xdpyinfo')
    print('INFO X server: DRI3+Present %s' % DRI3, flush=True)
    app = subprocess.Popen(['bin/apklayer', 'run', PKG], env=ENV, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    procs.append(app)
    threading.Thread(target=reader, args=(app,), daemon=True).start()
    first = (lambda: app_window(PKG)) if ROOTLESS else weston_window
    until('the %s window on the X server' % ('app' if ROOTLESS else 'nested compositor'), first, 90)
    win = first()[0]
    print('PASS X window: ' + x('xdotool', 'getwindowname', win).strip(), flush=True)
    status = subprocess.run(['bin/apklayer', 'status'], env=ENV, capture_output=True, text=True).stdout
    line = [l for l in status.splitlines() if l.startswith('display\t')]
    assert line and 'nested' in line[0], 'status: ' + str(line)
    print('PASS status: ' + line[0].replace('\t', ' '), flush=True)
    # the app drew: its own picture, then the X server's (the compositor window is inside it)
    shot = None
    for _ in range(60):
        try: shot = instance.capture('x11-app', PKG) if instance.mine('[a]pklayer-shell') else None
        except AssertionError: shot = None  # the app has not drawn yet
        if shot and pixels.colors(shot) > 50: break
        time.sleep(1)
    assert shot and pixels.colors(shot) > 50, 'flat app window (apklayer screenshot)'
    print('PASS apklayer screenshot: %d colors' % pixels.colors(shot), flush=True)
    # the X server's picture: the shell's own title bar (shm, drawn by the shell: 236 grey, 480 wide) inside the compositor window. The app's content
    # needs a buffer the compositor can read: on this VM's virtio GPU the app's dmabufs are not (Xvfb has no DRI3), so only the bar is asserted; a real
    # X server with DRI3 shows the content (an INFO line says which)
    if ROOTLESS:  # server-side decorations, no title bar of the shell: the whole window is the app's content
        cx, cy, cw, ch = geometry(win)
        assert (cw, ch) == (480 * S, 600 * S), 'app window size %dx%d at scale %d' % (cw, ch, S)
        print('PASS X window %dx%d, framed by the window manager (%s)' % (cw, ch, x('xprop', '-id', win, '_NET_FRAME_EXTENTS').strip()), flush=True)
        for _ in range(20):
            ncol = len(pixels.Image.open(xshot('x11-root')).convert('RGB').crop((cx, cy, cx + cw, cy + ch)).getcolors(1 << 20))
            if ncol > 50 or not DRI3: break
            time.sleep(1)
    else:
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
                if len(xs_) >= 470 * S and xs_[-1] - xs_[0] < 500 * S:
                    bar = (xs_[0], yy)
                    break
            n = pixels.count(xs, lambda r, g, b: (r, g, b) == BAR)
            # the app's area under the bar (the picture may still be its splash): many colours = drawn, one = black or flat
            ncol = len(im.crop((bar[0], bar[1] + 46 * S, bar[0] + 480 * S, bar[1] + 500 * S)).getcolors(1 << 20)) if bar else 0
            if n > 15000 * S * S and bar and (ncol > 50 or not DRI3): break
            time.sleep(1)
        assert n > 15000 * S * S, 'the shell window is not in the X capture (%d title-bar pixels)' % n
        print('PASS X capture: shell title bar %d pixels, its top left at %s' % (n, bar), flush=True)
        cx, cy = bar[0], bar[1] + 46 * S  # content origin in root coordinates: the bar's top left, 46 px below it
    # with DRI3 and a GL renderer the app's dmabufs are imported: the content shows; on Xvfb (pixman) or without DRI3 it is only reported
    print('%s app content in the X capture: %d colors' % ('PASS' if DRI3 and ncol > 50 else 'INFO', ncol), flush=True)
    assert ncol > 50 or not DRI3 or instance.ENV.get('APKLAYER_NESTED_RENDERER') == 'pixman', 'app content black on a DRI3 X server'
    if XWL and os.environ.get('APKLAYER_X11_INPUT') != '1':
        # a headless weston parent has no seat: any XTEST/XWarpPointer on its Xwayland ends the server (seen 2026-12-21, weston 13 / Xwayland 23.2)
        print('INFO X input steps skipped: the external X server (rootless Xwayland under a headless compositor) has no seat', flush=True)
        raise SystemExit(0)

    def text():
        return [l[l.index('text=') + 5:] for l in seen if '[hello-input] text=' in l]

    def click(px, py, *extra):
        x('xdotool', *MV, str(cx + px * S), str(cy + py * S), 'click', *extra, '1')

    x('xdotool', 'windowfocus', '--sync', win)
    MV = ('mousemove', '--window', win) if XWL else ('mousemove',)  # rootless Xwayland: root coordinates are not the window's; the capture's are
    KEY = ('key', '--window', win) if XWL else ('key',)  # rootless Xwayland has no keyboard focus from a seat: send to the compositor's window
    click(240, 82)  # the field
    x('xdotool', *KEY, 'h', 'i', 'period', 'minus', 'slash')
    until('typed text through X key events', lambda: any(t.endswith('hi.-/') for t in text()), 20)
    print('PASS keyboard: xdotool typed %r into the app' % text()[-1], flush=True)
    x('xdotool', *KEY, 'ctrl+a')
    x('xdotool', *KEY, 'Z')
    until('Ctrl+A then a key replaces the text', lambda: text()[-1] == 'Z', 20)
    print('PASS keyboard: ctrl+a, Z -> %r' % text()[-1], flush=True)
    click(240, 154)  # "Copy Android text"
    until('a pointer click on a button', lambda: any('clip=android-copy' in l for l in seen), 20)
    print('PASS pointer click on the Copy button', flush=True)
    # drag: press at the field's left edge, drag over the whole text, release; the selection is replaced by the next key
    x('xdotool', *KEY, 'ctrl+a', 'a', 'b', 'c', 'd', 'e', 'f')
    until('typed abcdef', lambda: text()[-1] == 'abcdef', 20)
    before = len(seen)
    x('xdotool', *MV, str(cx + 6 * S), str(cy + 82 * S), 'mousedown', '1')
    time.sleep(1.2)  # a long press selects the word (as tests/vm/input-inject.py)
    x('xdotool', 'mousemove_relative', str(40 * S), '0', 'mousemove_relative', str(40 * S), '0', 'mouseup', '1')  # the drag part: motion with the button down, then release
    x('xdotool', *KEY, 'Q')
    time.sleep(2)
    until('a long press and drag selected the word, Q replaced it', lambda: text()[-1] == 'Q', 20)
    print('PASS pointer press, hold and drag selected the text, Q replaced it', flush=True)
    if not ROOTLESS: print('INFO XDND (drag and drop from the desktop) not checked: weston\'s x11 backend has none; group dnd needs 12to11', flush=True)
    # the X clipboard both ways (12to11's own bridge; with weston bridge/shell/xclip.c, its x11 backend bridges nothing). Needs xclip.
    if not shutil.which('xclip'):
        print('INFO X clipboard not checked: no xclip', flush=True)
    else:
        def xclip(*args, data=None):  # -i forks a daemon that keeps stdout open: no pipes for it
            quiet = dict(stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL) if '-i' in args else dict(capture_output=True)
            return subprocess.run(['xclip', '-selection', 'clipboard', *args], input=data, env=XENV, timeout=10, **quiet)
        # app -> X: the Copy button put "android-copy" on the clipboard before; the shell owns CLIPBOARD now
        got = None
        for _ in range(20):
            got = xclip('-o').stdout
            if got == b'android-copy': break
            time.sleep(0.3)
        assert got == b'android-copy', 'xclip -o after the app copied: %r' % got
        print('PASS clipboard app -> X: xclip -o returned %r' % got.decode(), flush=True)
        # X -> app: xclip owns CLIPBOARD (it forks and serves), the app sees it and a Ctrl+V pastes it into the field
        xclip('-i', data=b'from-x11')
        until('the X text reaching the app', lambda: any('other clip length=8' in l for l in seen), 20)
        click(240, 82)
        x('xdotool', *KEY, 'ctrl+a')
        x('xdotool', *KEY, 'ctrl+v')
        until('Ctrl+V pasting the X text', lambda: text()[-1] == 'from-x11', 20)
        print('PASS clipboard X -> app: xclip -i, Ctrl+V pasted %r' % text()[-1], flush=True)
        # HTML and PNG both ways with the clip-logging app (the same rules as group clipboard-rich, through xclip instead of wl-copy)
        import hashlib, tempfile
        seen_clip = []
        clip = subprocess.Popen(['bin/apklayer', 'run', 'hello.clip'], env=ENV, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        procs.append(clip)
        threading.Thread(target=lambda: [seen_clip.append(l.rstrip()) for l in clip.stdout], daemon=True).start()
        until('hello-clip ready', lambda: any('[hello-clip] ready' in l for l in seen_clip), 90)
        time.sleep(3)
        if ROOTLESS:
            until('a second app window', lambda: app_window('hello.clip'), 30)
            two = app_window(PKG) + app_window('hello.clip')
            assert len(set(two)) == 2, 'windows: %s' % two
            print('PASS two apps in two X windows: %s' % [x('xdotool', 'getwindowname', i).strip() for i in two], flush=True)
        xshot('x11-all-' + NESTED)  # the whole X screen with both apps
        if ROOTLESS:
            w2 = app_window('hello.clip')[0]
            x('xdotool', 'windowsize', w2, str(640 * S), str(500 * S))
            until('the resize reaching the shell', lambda: 'toplevel configure 640x500' in (Path(instance.LOGDIR) / 'shell.log').read_text(errors='replace'), 20)
            until('the X window at its new size', lambda: geometry(w2)[2:] == (640 * S, 500 * S), 20)
            print('PASS resize by the window manager: the shell configured 640x500', flush=True)
            xshot('x11-resized-' + NESTED)
        subprocess.run(['bin/apklayer', 'stop', 'hello.input'], env=ENV, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)  # one app left: the focus is hello-clip's
        time.sleep(2)
        if ROOTLESS: x('xdotool', 'windowactivate', '--sync', app_window('hello.clip')[0])
        xclip('-i', '-t', 'text/html', data=b'<b>hello-html</b>')
        until('X HTML reaching the app', lambda: any('html=<b>hello-html</b>' in l for l in seen_clip), 20)
        print('PASS clipboard X HTML -> app', flush=True)
        png = Path(tempfile.mkdtemp(prefix='x11c-')) / 'x.png'
        subprocess.run(['convert', '-size', '200x200', 'plasma:fractal', str(png)], check=True)
        data = png.read_bytes()
        xclip('-i', '-t', 'image/png', data=data)
        until('X PNG reaching the app', lambda: any('image=%d sha=%s' % (len(data), hashlib.sha1(data).hexdigest()) in l for l in seen_clip), 20)
        print('PASS clipboard X PNG -> app (%d bytes)' % len(data), flush=True)
        subprocess.run(['convert', '-size', '1100x1100', 'xc:gray', '+noise', 'random', '-depth', '8', str(png)], check=True)  # a few MB: more than one request's worth
        data = png.read_bytes()
        if DESKTOP:  # a Qt owner, as a KDE app is one: on KDE's session xclip 0.13 stays stuck on another requestor's INCR (docs/X11.md)
            own = ('import sys; from PyQt5.QtCore import QMimeData; from PyQt5.QtGui import QGuiApplication; a = QGuiApplication([]); m = QMimeData(); '
                   'm.setData("image/png", open(sys.argv[1], "rb").read()); a.clipboard().setMimeData(m); a.exec_()')
            procs.append(subprocess.Popen(['/usr/bin/python3', '-c', own, str(png)], env=XENV))  # needs python3-pyqt5
        else:
            xclip('-i', '-t', 'image/png', data=data)
        until('a large X PNG reaching the app', lambda: any('image=%d sha=%s' % (len(data), hashlib.sha1(data).hexdigest()) in l for l in seen_clip), 30)
        print('PASS clipboard X large PNG -> app (%d bytes, %s)' % (len(data), 'Qt source' if DESKTOP else 'xclip'), flush=True)
        shutil.rmtree(png.parent)

        def app_copy(kind):  # a text clip arms the app, one key press makes it copy (the app's own onKeyDown)
            xclip('-i', data=('go-%s-x11' % kind).encode())
            until('armed ' + kind, lambda: any('armed ' + kind in l for l in seen_clip), 20)
            x('xdotool', *KEY, 'a')
            until('set ' + kind, lambda: any('[hello-clip] set ' + kind in l for l in seen_clip), 20)
        app_copy('html')
        got = None
        for _ in range(20):
            got = xclip('-o', '-t', 'text/html').stdout
            if got == b'<b>app bold</b>': break
            time.sleep(0.3)
        assert got == b'<b>app bold</b>', 'xclip -o text/html: %r' % got
        print('PASS clipboard app HTML -> X', flush=True)
        app_copy('image')
        line = [l for l in seen_clip if '[hello-clip] set image' in l][-1]
        want = line.split('sha=')[1].strip()
        got = b''
        for _ in range(20):
            got = xclip('-o', '-t', 'image/png').stdout
            if hashlib.sha1(got).hexdigest() == want: break
            time.sleep(0.3)
        assert hashlib.sha1(got).hexdigest() == want, 'xclip -o image/png: %d bytes' % len(got)
        print('PASS clipboard app PNG -> X (%d bytes)' % len(got), flush=True)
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
