#!/usr/bin/env python3
"""Screen reader support (bridge/portal/atspi.py, docs/SCREEN-READER.md): hello.input runs, the helper exports its `apklayer ui dump` tree on the
desktop's AT-SPI bus, and an AT-SPI client (libatspi through gi: what Orca uses) reads it: the application, its frame, the label rows, the button
(name, role, extents, Action) whose DoAction runs the app's click listener, the text field (role, Text.get_text, focused state, text-changed
event after the field gets text)."""
import os
from pathlib import Path
import signal
import subprocess
import sys
import threading

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'lib'))
import instance  # noqa: E402  (changes into the repo root)
import gi  # noqa: E402
gi.require_version('Atspi', '2.0')
from gi.repository import Atspi, GLib  # noqa: E402

PKG = 'hello.input'
ENV = dict(instance.ENV, APKLAYER_DISPLAY_WIDTH='480', APKLAYER_DISPLAY_HEIGHT='600', APKLAYER_JOPTS='-Dhello.many=3 -Dapklayer.runms=120000',
           DBUS_SESSION_BUS_ADDRESS='unix:path=%s/bus' % instance.SESSION)
os.environ['DBUS_SESSION_BUS_ADDRESS'] = ENV['DBUS_SESSION_BUS_ADDRESS']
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


def logged(text, seconds=10):
    with arrived:
        return arrived.wait_for(lambda: any(text in line for line in seen), timeout=seconds)


def walk(a, depth=0):
    yield a, depth
    for i in range(a.get_child_count()): yield from walk(a.get_child_at_index(i), depth + 1)


def find(app, **want):
    return next(a for a, _ in walk(app) if all(getattr(a, 'get_' + k)() == v for k, v in want.items()))


def events_until(kinds, trigger, seconds=10):
    """Registers listeners, runs trigger() once, runs the main loop until one of the events arrives (or the bound): returns [(kind, source name, detail1)]."""
    got, loop = [], GLib.MainLoop()
    def on(e):
        got.append((e.type, e.source.get_name(), e.detail1, e.any_data))
        loop.quit()
    listener = Atspi.EventListener.new(on)
    for k in kinds: listener.register(k)
    GLib.idle_add(lambda: trigger() and False)
    GLib.timeout_add(seconds * 1000, loop.quit)
    loop.run()
    for k in kinds: listener.deregister(k)
    return got


app = subprocess.Popen(['bin/apklayer', 'run', PKG], env=ENV, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, start_new_session=True)
threading.Thread(target=read, args=(app.stdout,), daemon=True).start()
helper = None
try:
    cli('ui', 'wait', PKG, 'timeout=60000', 'text=Hide keyboard')
    helper = subprocess.Popen(['python3', 'bridge/portal/atspi.py', PKG], env=ENV, stdout=subprocess.PIPE, text=True, start_new_session=True)
    assert helper.stdout.readline().strip() == 'ready', 'atspi helper did not start'
    Atspi.init()
    desktop = Atspi.get_desktop(0)
    root = next((desktop.get_child_at_index(i) for i in range(desktop.get_child_count()) if desktop.get_child_at_index(i).get_name() == PKG), None)
    assert root is not None, 'application %s not on the desktop: %s' % (PKG, [desktop.get_child_at_index(i).get_name() for i in range(desktop.get_child_count())])
    assert root.get_role() == Atspi.Role.APPLICATION and root.get_child_count() >= 1
    print('application %s with %d frame(s)' % (PKG, root.get_child_count()), flush=True)
    for a, d in walk(root):
        if d < 4 or a.get_name(): print('  ' * d + '%s "%s"' % (a.get_role_name(), a.get_name()), flush=True)
    frame = root.get_child_at_index(0)
    assert frame.get_role() == Atspi.Role.FRAME and frame.get_name() == PKG

    labels = [a for a, _ in walk(root) if a.get_role() == Atspi.Role.LABEL and a.get_name().startswith('row ')]
    assert len(labels) == 3 and labels[0].get_name().startswith('row 0 of'), [a.get_name() for a in labels]

    button = find(root, name='Hide keyboard')
    assert button.get_role() == Atspi.Role.PUSH_BUTTON
    ext = button.get_component_iface().get_extents(Atspi.CoordType.WINDOW)
    assert ext.width > 0 and ext.height > 0 and ext.x >= 0 and ext.y >= 0, (ext.x, ext.y, ext.width, ext.height)
    assert button.get_state_set().contains(Atspi.StateType.ENABLED) and button.get_state_set().contains(Atspi.StateType.SHOWING)
    action = button.get_action_iface()
    assert action.get_n_actions() == 1 and action.get_action_name(0) == 'click'
    assert action.do_action(0), 'DoAction'
    assert logged('[hello-input] hide='), 'DoAction did not run the click listener'
    print('button "%s": role, extents %s, DoAction ran the app\'s click listener' % (button.get_name(), (ext.x, ext.y, ext.width, ext.height)), flush=True)

    field = next(a for a, _ in walk(root) if a.get_role() == Atspi.Role.ENTRY)
    assert field.get_state_set().contains(Atspi.StateType.EDITABLE)
    before = Atspi.Text.get_text(field, 0, -1)
    assert field.get_state_set().contains(Atspi.StateType.FOCUSED) and field.get_state_set().contains(Atspi.StateType.FOCUSABLE), 'field not focused'
    got = events_until(['object:text-changed:insert'], lambda: cli('ui', 'text', PKG, 'a11y ci') and False)
    assert got and 'a11y ci' in got[0][3], 'no text-changed event: %s' % got
    assert Atspi.Text.get_text(field, 0, -1) == before + 'a11y ci', (before, Atspi.Text.get_text(field, 0, -1))
    print('text field: text-changed event, Text.GetText = %r' % Atspi.Text.get_text(field, 0, -1), flush=True)
    assert app.poll() is None, 'the app ended'
    print('PASS screen reader: AT-SPI application, frame, labels, button (role, extents, Action click), text field (focused state, Text, text-changed event)', flush=True)
finally:
    if helper:
        os.killpg(helper.pid, signal.SIGTERM)
        helper.wait()
    subprocess.run(['bin/apklayer', 'stop', PKG], env=ENV, capture_output=True)
    instance.stop()
    if app.poll() is None: os.killpg(app.pid, signal.SIGKILL)
    app.wait()
    left = instance.mine('[a]pklayer.host.Main|[b]tload|[a]pklayer-shell|[a]tspi.py')
    assert not left, left
