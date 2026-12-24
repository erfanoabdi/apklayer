#!/usr/bin/env python3
"""window-open: how a window opens (`apklayer settings set window-open normal|maximized|fullscreen`, APKLAYER_WINDOW_OPEN). The built shell and the
graphics HAL's display client alone (no Android), under a KWin of its own (kwin_wayland --virtual, private runtime directory and D-Bus; the desktop is
not touched). Checked in KWin and in the shell's configures: the three states; a maximized and a fullscreen window get a floating size when they
leave the state; an app that shows its bars again or asks for portrait does not leave the setting's fullscreen, F11 does; the CLI's global and per-app
values. BUILD=<meson build dir> (default b). Needs kwin_wayland, qdbus6, dbus-daemon."""
import ctypes
import os
from pathlib import Path
import re
import shutil
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'tests/lib'))
import kwin  # noqa: E402
if not shutil.which('kwin_wayland'): sys.exit('SKIP kwin_wayland is not installed')
BUILD = Path(os.environ.get('BUILD', ROOT / 'b')).resolve()
W, H = 1280, 800
run = Path(tempfile.mkdtemp(prefix='apklayer-open-', dir='/run/user/%d' % os.getuid()))
env = {k: v for k, v in os.environ.items() if not k.startswith('APKLAYER_') and k not in ('DISPLAY', 'WAYLAND_DISPLAY')}
env.update({k: str(run / k.lower()) for k in ('XDG_CONFIG_HOME', 'XDG_DATA_HOME', 'XDG_CACHE_HOME', 'XDG_STATE_HOME')}, XDG_RUNTIME_DIR=str(run), XDG_CURRENT_DESKTOP='KDE')
failed, procs = [], []


def case(name, ok, detail=''):
    if not ok: failed.append(name)
    print('%s %s %s' % ('OK  ' if ok else 'FAIL', name, detail), flush=True)


def until(what, read, seconds=5):
    """The first true value of read(), a bounded wait."""
    end = time.monotonic() + seconds
    while True:
        value = read()
        if value: return value
        if time.monotonic() > end: raise SystemExit('FAIL no %s\n%s' % (what, log()[-3000:]))
        time.sleep(0.05)


def log(): return (run / 'shell.log').read_text(errors='replace') if (run / 'shell.log').exists() else ''


def state(pkg, wanted):
    """KWin's view of the window once wanted(info) holds (else the last one after ~3 s)."""
    for _ in range(12):
        info = kwin.info(pkg, run)
        if info and wanted(info): break
        time.sleep(0.1)
    return info


def content(pkg):
    """The content size of the shell's last configure of the window."""
    found = re.findall(r'%s\S*: configure content (\d+)x(\d+)' % re.escape(pkg), log())
    return [int(n) for n in found[-1]] if found else None


class Raw:
    """An app's connection as a socket: the messages bridge/shell/shell.h lists."""
    def __init__(self, pkg, mode):
        self.s = socket.socket(socket.AF_UNIX)
        self.s.connect(str(run / 'apklayer/shell.sock'))
        self.send(1, struct.pack('i', os.getpid()) + pkg.encode())
        self.send(15, struct.pack('4i', 1, 0, 2, mode))
        self.send(2, struct.pack('3i', 1, 480, 640) + b'\0' + pkg.encode())

    def send(self, kind, data): self.s.sendall(struct.pack('2I', kind, len(data)) + data)


def full(i): return i['fullScreen'] and i['client'][2:] == [W, H]
def maxed(i): return i['maximize'] == 3 and not i['fullScreen']
def floating(i): return i['maximize'] == 0 and not i['fullScreen'] and i['client'][2] < W * 0.9 and i['client'][3] < H * 0.95


try:
    # a bus that starts no services: the shell asks the desktop portal for the colour scheme (decor_draw.c), and one started here would hang without a desktop
    (run / 'bus.conf').write_text('<!DOCTYPE busconfig PUBLIC "-//freedesktop//DTD D-Bus Bus Configuration 1.0//EN" "http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd">'
                                  '<busconfig><type>session</type><listen>unix:dir=%s</listen><policy context="default"><allow send_destination="*" eavesdrop="true"/>'
                                  '<allow eavesdrop="true"/><allow own="*"/></policy></busconfig>' % run)
    bus = subprocess.run(['dbus-daemon', '--config-file=%s' % (run / 'bus.conf'), '--fork', '--print-address=1', '--print-pid=1'], env=env, capture_output=True, text=True, check=True).stdout.split()
    env['DBUS_SESSION_BUS_ADDRESS'] = os.environ['DBUS_SESSION_BUS_ADDRESS'] = bus[0]
    kwin.LOG, kwin.ENV = run / 'kwin.log', dict(env, WAYLAND_DISPLAY='nest', QT_QPA_PLATFORM='wayland')
    procs.append(subprocess.Popen(['kwin_wayland', '--virtual', '--no-lockscreen', '--width', str(W), '--height', str(H), '--socket', 'nest'], env=env,
                                  stdout=open(run / 'kwin.log', 'w'), stderr=subprocess.STDOUT))
    until('KWin socket', lambda: (run / 'nest').exists(), 15)
    until('KWin on D-Bus', lambda: subprocess.run([kwin.QDBUS, 'org.kde.KWin', '/Scripting'], env=kwin.ENV, capture_output=True).returncode == 0, 15)
    (run / 'apklayer').mkdir(exist_ok=True)
    procs.append(subprocess.Popen([str(BUILD / 'bridge/shell/apklayer-shell')], env=dict(env, WAYLAND_DISPLAY='nest'), stdout=open(run / 'shell.log', 'w'), stderr=subprocess.STDOUT))
    until('shell socket', lambda: (run / 'apklayer/shell.sock').exists(), 10)

    # the setting's variable through the real display client (bridge/hals/graphics/display.c)
    hal = ctypes.CDLL(str(BUILD / 'bridge/hals/graphics/libapklayer-hal-graphics.so'))
    hal.apklayer_display_open.restype = ctypes.c_void_p
    libc = ctypes.CDLL(None)
    libc.setenv(b'XDG_RUNTIME_DIR', str(run).encode(), 1); libc.unsetenv(b'APKLAYER_SHELL'); libc.unsetenv(b'APKLAYER_WINDOW_MODE'); libc.setenv(b'APKLAYER_NAVBAR', b'off', 1)
    for value, wanted in ((None, floating), ('auto', maxed if os.uname().machine == 'x86_64' else floating), ('normal', floating), ('maximized', maxed), ('fullscreen', full)):  # auto: this KWin has no touchscreen
        if value: libc.setenv(b'APKLAYER_WINDOW_OPEN', value.encode(), 1)
        pkg = 'open.' + (value or 'unset')
        display = hal.apklayer_display_open(pkg.encode(), 480, 640, None)
        i = state(pkg, wanted)
        case('%s: opens so' % (value or 'normal'), bool(i) and wanted(i) and content(pkg) == i['client'][2:], 'KWin %s, shell %s' % (i, content(pkg)))
        hal.apklayer_display_close(ctypes.c_void_p(display))

    q = Raw('apklayer.installer', 3)  # auto, a question over an app's window (window.c dialog_owner): not maximized
    i = state('apklayer.installer', floating)
    case('auto, a dialog: its own size', floating(i), str(i['client']))
    q.s.close()

    m = Raw('raw.max', 1)
    state('raw.max', maxed)
    kwin.act('raw.max', 'w.setMaximize(false, false);', run)
    i = state('raw.max', floating)
    case('maximized, then restored: a floating size', floating(i) and content('raw.max') == i['client'][2:], 'KWin %s, shell %s' % (i['client'], content('raw.max')))

    f = Raw('raw.full', 2)
    state('raw.full', full)
    f.send(18, struct.pack('2i', 1, 1)); f.send(18, struct.pack('2i', 1, 0))  # the app's own immersive mode, on and off
    f.send(10, struct.pack('3i', 1, 480, 640))  # a portrait activity
    i = state('raw.full', lambda i: not full(i))
    case('fullscreen: the app and a portrait request do not leave it', full(i), str(i['client']))
    kwin.act('raw.full', 'w.fullScreen = false;', run)
    i = state('raw.full', floating)
    case('fullscreen, left from the desktop: a floating size', floating(i) and content('raw.full') == i['client'][2:], 'KWin %s, shell %s' % (i['client'], content('raw.full')))
    f.send(18, struct.pack('2i', 1, 1))
    i = state('raw.full', full)
    f.send(18, struct.pack('2i', 1, 0))
    j = state('raw.full', floating)
    case('then the app\'s own fullscreen works both ways', full(i) and floating(j), '%s %s' % (i['client'], j['client']))
    case('the shell still runs', procs[1].poll() is None)

    # the CLI: an instance's value and an app's own, a wrong one refused
    cli = lambda *a: subprocess.run([str(BUILD / 'cli/apklayer'), '--no-daemon', 'settings', *a], env=dict(env, APKLAYER_ROOT=str(ROOT)), capture_output=True, text=True)
    r = cli('set', 'window-open', 'maximized'); cli('set', 'window-open.a.b', 'normal')
    got = cli('list').stdout.split('\n')[:2]
    case('settings: the instance\'s and an app\'s own', got == ['window-open\tmaximized', 'window-open.a.b\tnormal'] and cli('set', 'window-open', 'huge').returncode != 0, '%s %s' % (got, r))
finally:
    for p in reversed(procs):
        p.terminate()
        try: p.wait(5)
        except subprocess.TimeoutExpired: p.kill()
    if 'bus' in globals(): os.kill(int(bus[1]), signal.SIGTERM)
    if failed: print(log()[-4000:])
    for _ in range(40):  # the private bus's document portal unmounts <run>/doc as it ends
        shutil.rmtree(run, ignore_errors=True)
        if not run.exists(): break
        time.sleep(0.05)
    else: print('left behind: %s' % run)
sys.exit('FAIL ' + ', '.join(failed) if failed else print('PASS window-open'))
