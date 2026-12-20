#!/usr/bin/env python3
"""The real Orca reads an app (docs/SCREEN-READER.md), in a throwaway D-Bus session (the group's run line: dbus-run-session with its own accessibility bus and
memory gsettings; Orca's settings go to a temp dir; the desktop's session is not touched). Nobody starts the helper: Orca switches org.a11y.Status on,
the hub starts bridge/portal/atspi.py. What Orca speaks is read from its debug log ("SPEECH OUTPUT: '...'"): the focused button, text field (with its
label), the caret moves in the field, a typed character and the label text Orca is asked to present."""
import glob
import os
from pathlib import Path
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import threading
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'lib'))
import instance  # noqa: E402  (changes into the repo root)
import gi  # noqa: E402
gi.require_version('Atspi', '2.0')
from gi.repository import Atspi, Gio, GLib  # noqa: E402

PKG = 'hello.a11y'
ENV = dict(instance.ENV, APKLAYER_DISPLAY_WIDTH='480', APKLAYER_DISPLAY_HEIGHT='600', APKLAYER_JOPTS='-Dapklayer.runms=240000')
os.environ['DBUS_SESSION_BUS_ADDRESS'] = ENV['DBUS_SESSION_BUS_ADDRESS']
assert ENV['DBUS_SESSION_BUS_ADDRESS'] != 'unix:path=%s/bus' % instance.SESSION, 'run inside a private dbus-run-session'
work = tempfile.mkdtemp(prefix='a11y-orca-')
log = work + '/orca.log'
seen = []
arrived = threading.Condition()


def cli(*args):
    r = subprocess.run(['bin/apklayer', *args], env=ENV, capture_output=True, text=True, timeout=60)
    assert r.returncode == 0, '%s: %s' % (args, r.stderr)
    return r.stdout


def read(stream):
    for raw in stream:
        with arrived:
            seen.append(raw.decode(errors='replace'))
            arrived.notify_all()


def spoken():
    return re.findall(r"SPEECH OUTPUT: '(.*?)'", Path(log).read_text(errors='replace')) if os.path.exists(log) else []


def until(cond, seconds, what):
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        GLib.MainContext.default().iteration(False)
        r = cond()
        if r: return r
        time.sleep(0.1)
    raise AssertionError('timeout: %s; speech so far: %s' % (what, spoken()[-12:]))


def application():
    desktop = Atspi.get_desktop(0)
    return next((desktop.get_child_at_index(i) for i in range(desktop.get_child_count()) if desktop.get_child_at_index(i).get_name() == PKG), None)


def walk(a):
    yield a
    for i in range(a.get_child_count()): yield from walk(a.get_child_at_index(i))


def said(text, after):
    """The first thing Orca spoke after index `after` that contains text (any case)."""
    return next((s for s in spoken()[after:] if text.lower() in s.lower()), None)


def orca(method, *args, signature='()'):
    session = Gio.bus_get_sync(Gio.BusType.SESSION, None)
    return session.call_sync('org.gnome.Orca.Service', '/org/gnome/Orca/Service', 'org.gnome.Orca.Service', method, GLib.Variant(signature, args), None,
                             Gio.DBusCallFlags.NONE, 10000, None).unpack()


session = Gio.bus_get_sync(Gio.BusType.SESSION, None)
address = session.call_sync('org.a11y.Bus', '/org/a11y/bus', 'org.a11y.Bus', 'GetAddress', None, GLib.VariantType('(s)'), Gio.DBusCallFlags.NONE, 5000, None).unpack()[0]
os.environ['AT_SPI_BUS_ADDRESS'] = address
app = subprocess.Popen(['bin/apklayer', 'run', PKG], env=ENV, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, start_new_session=True)
threading.Thread(target=read, args=(app.stdout,), daemon=True).start()
screen = None
try:
    cli('ui', 'wait', PKG, 'timeout=60000', 'text=Focus me')
    Atspi.init()
    # Orca needs a display for its keyboard device (the desktop's Xwayland, only read); everything else is private
    xauth = next(iter(glob.glob('/run/user/%d/.mutter-Xwaylandauth.*' % os.getuid())), '')
    oenv = dict(os.environ, DISPLAY=':0', XAUTHORITY=xauth, XDG_DATA_HOME=work + '/data', XDG_CONFIG_HOME=work + '/config', XDG_CACHE_HOME=work + '/cache',
                AT_SPI_BUS_ADDRESS=address, GSETTINGS_BACKEND='memory')
    oenv.pop('WAYLAND_DISPLAY', None)
    screen = subprocess.Popen(['orca', '--debug', '--debug-file=' + log], env=oenv, stdout=subprocess.DEVNULL,
                              stderr=open(work + '/orca.err', 'w'), start_new_session=True)
    t0 = time.monotonic()
    until(lambda: application() is not None, 40, 'the app did not appear on the AT-SPI bus after Orca started (helper auto-start)')
    print('PASS Orca running (%.1f s): ScreenReaderEnabled switched on by Orca, hub started the atspi helper, "%s" is on the bus' % (time.monotonic() - t0, PKG), flush=True)
    until(lambda: spoken(), 30, 'Orca spoke nothing')
    root = application()
    nodes = list(walk(root))
    field = next(a for a in nodes if a.get_role() == Atspi.Role.ENTRY and a.get_name() == 'Your name')
    second = next(a for a in nodes if a.get_role() == Atspi.Role.ENTRY and a.get_name() == '')
    label = next(a for a in nodes if a.get_role() == Atspi.Role.LABEL and a.get_name() == 'Your name')
    button = next(a for a in nodes if a.get_name() == 'Focus me')
    mark = len(spoken())
    # focus changes the way a person's Tab would: Orca speaks the new object (name, role)
    print('speech after startup:', spoken(), flush=True)
    assert second.get_component_iface().grab_focus()
    s = until(lambda: said('edit', mark) or said('text', mark), 15, 'Orca did not speak the focused second field')
    print('PASS Orca speaks the focused text field: %r' % s, flush=True)
    mark = len(spoken())
    assert field.get_component_iface().grab_focus()
    s = until(lambda: said('Your name', mark), 15, 'Orca did not speak the first field with its label')
    print('PASS Orca speaks the labelled field: %r' % s, flush=True)
    mark = len(spoken())
    cli('ui', 'text', PKG, 'Z')
    s = until(lambda: said('Z', mark), 15, 'Orca did not echo the typed character')
    print('PASS Orca echoes the typed character: %r' % s, flush=True)
    mark = len(spoken())
    Atspi.Text.set_caret_offset(field, 0)
    s = until(lambda: spoken()[mark:], 15, 'Orca did not speak the caret move')
    print('PASS Orca speaks the caret move to offset 0: %r' % spoken()[mark:], flush=True)
    mark = len(spoken())
    # the push button and the label: Orca's own commands present the object under its flat review / the focus
    button.get_component_iface().grab_focus()
    until(lambda: said('Focus me', mark), 15, 'Orca did not speak the button (focusable in touch mode?)')
    print('PASS Orca speaks the push button: %r' % said('Focus me', mark), flush=True)
    mark = len(spoken())
    orca('PresentMessage', Atspi.Text.get_text(label, 0, -1), signature='(s)')
    until(lambda: said('Your name', mark), 10, 'Orca did not speak the label text')
    print('PASS Orca speaks the label text through its service: %r' % said('Your name', mark), flush=True)
    print('PASS Orca reads the app: button, labelled field, caret, typed text, label', flush=True)
finally:
    if screen:
        try: orca('Quit')
        except Exception: pass
        try: screen.wait(10)
        except subprocess.TimeoutExpired: os.killpg(screen.pid, signal.SIGKILL)
    subprocess.run(['bin/apklayer', 'stop', PKG], env=ENV, capture_output=True)
    instance.stop()
    if app.poll() is None: os.killpg(app.pid, signal.SIGKILL)
    app.wait()
    print('--- orca stderr tail', open(work + '/orca.err').read()[-600:], flush=True)
    shutil.rmtree(work, ignore_errors=True)
    left = instance.mine('[a]pklayer.host.Main|[b]tload|[a]pklayer-shell|[a]tspi.py')
    assert not left, left
