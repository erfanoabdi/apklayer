#!/usr/bin/env python3
"""Screen reader support (bridge/portal/atspi.py, docs/SCREEN-READER.md), in a throwaway D-Bus session (the group's run line: dbus-run-session with its own
accessibility bus, memory gsettings: the desktop session is not touched). hello.a11y runs; nobody starts the helper: switching org.a11y.Status
ScreenReaderEnabled on makes the hub start it (HubScreenReader), and off ends it. An AT-SPI client (libatspi through gi: what Orca uses) then reads the
tree and uses every interface: roles, relations, Action, focus events and GrabFocus, Text (caret, selections, SetCaretOffset, granularity), EditableText,
Value, Component.ScrollTo, extents in window and screen coordinates of a dialog window; the app sees AccessibilityManager enabled."""
import faulthandler
import os
from pathlib import Path
import signal
import subprocess
import sys
import threading
import time
import xml.etree.ElementTree as ET

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'lib'))
import instance  # noqa: E402  (changes into the repo root)
import gi  # noqa: E402
gi.require_version('Atspi', '2.0')
from gi.repository import Atspi, Gio, GLib  # noqa: E402

faulthandler.enable()
PKG = 'hello.a11y'
ENV = dict(instance.ENV, APKLAYER_DISPLAY_WIDTH='480', APKLAYER_DISPLAY_HEIGHT='600', APKLAYER_JOPTS='-Dhello.dialog=1 -Dapklayer.runms=240000')
assert 'DBUS_SESSION_BUS_ADDRESS' in ENV and ENV['DBUS_SESSION_BUS_ADDRESS'] != 'unix:path=%s/bus' % instance.SESSION, 'run inside a private dbus-run-session'
os.environ['DBUS_SESSION_BUS_ADDRESS'] = ENV['DBUS_SESSION_BUS_ADDRESS']
seen = []
arrived = threading.Condition()
S = Atspi.Text


def cli(*args):
    r = subprocess.run(['bin/apklayer', *args], env=ENV, capture_output=True, text=True, timeout=60)
    assert r.returncode == 0, '%s: %s' % (args, r.stderr)
    return r.stdout


def read(stream):
    for raw in stream:
        with arrived:
            seen.append(raw.decode(errors='replace'))
            arrived.notify_all()


def logged(text, seconds=10, start=0):
    with arrived:
        return arrived.wait_for(lambda: any(text in line for line in seen[start:]), timeout=seconds)


def walk(a, depth=0):
    yield a, depth
    for i in range(a.get_child_count()): yield from walk(a.get_child_at_index(i), depth + 1)


def find(app, **want):
    return next(a for a, _ in walk(app) if all(getattr(a, 'get_' + k)() == v for k, v in want.items()))


def events_until(kinds, trigger, seconds=10, want=lambda e: True):
    """Registers listeners, runs trigger() once in the main loop, runs the loop until a wanted event arrives (or the bound): [(kind, source name, detail1, any_data)]."""
    got, loop = [], GLib.MainLoop()
    def on(e):
        if want(e):
            got.append((e.type, e.source.get_name(), e.detail1, e.any_data))
            loop.quit()
    listener = Atspi.EventListener.new(on)
    for k in kinds: listener.register(k)
    GLib.idle_add(lambda: trigger() and False)
    GLib.timeout_add(seconds * 1000, loop.quit)
    loop.run()
    for k in kinds: listener.deregister(k)
    return got


def a11y_bus():
    session = Gio.bus_get_sync(Gio.BusType.SESSION, None)
    address = session.call_sync('org.a11y.Bus', '/org/a11y/bus', 'org.a11y.Bus', 'GetAddress', None, GLib.VariantType('(s)'), Gio.DBusCallFlags.NONE, 5000, None).unpack()[0]
    return session, address


def screen_reader(on):
    """What Orca does when it starts and ends: org.a11y.Status ScreenReaderEnabled and IsEnabled."""
    session, _ = a11y_bus()
    for name in ('ScreenReaderEnabled', 'IsEnabled'):
        session.call_sync('org.a11y.Bus', '/org/a11y/bus', 'org.freedesktop.DBus.Properties', 'Set',
                          GLib.Variant('(ssv)', ('org.a11y.Status', name, GLib.Variant('b', on))), None, Gio.DBusCallFlags.NONE, 5000, None)


def application():
    desktop = Atspi.get_desktop(0)
    return next((desktop.get_child_at_index(i) for i in range(desktop.get_child_count()) if desktop.get_child_at_index(i).get_name() == PKG), None)


def settle(until, seconds=10, what=''):
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        if until(): return True
        GLib.MainContext.default().iteration(False)
        time.sleep(0.05)
    raise AssertionError('timeout: ' + what)


def fresh(a):
    a.clear_cache()
    return a


def bounds_of(text):
    """The dump's bounds of the node showing text: (x1, y1, x2, y2) in the app's screen pixels."""
    for n in ET.fromstring(cli('ui', 'dump', PKG)).iter('node'):
        if n.get('text') == text:
            return tuple(map(int, n.get('bounds').replace('][', ',').strip('[]').split(',')))


app = subprocess.Popen(['bin/apklayer', 'run', PKG], env=ENV, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, start_new_session=True)
threading.Thread(target=read, args=(app.stdout,), daemon=True).start()
try:
    cli('ui', 'wait', PKG, 'timeout=60000', 'text=Press me')
    assert logged('manager enabled=false'), 'the app starts with accessibility off: %s' % seen[-5:]
    Atspi.init()
    assert application() is None, 'no helper may run before a screen reader is on'

    # 1. auto-start: the flag on starts the helper, the app sees AccessibilityManager enabled
    t0 = time.monotonic()
    screen_reader(True)
    settle(lambda: application() is not None, 20, 'the atspi helper did not start by itself')
    print('PASS auto-start: ScreenReaderEnabled on -> app on the AT-SPI bus after %.1f s, no manual start' % (time.monotonic() - t0), flush=True)
    assert logged('manager state change enabled=true isEnabled=true', 10), 'AccessibilityManager did not follow: %s' % seen[-5:]
    line = next(l for l in seen if 'manager state change enabled=true' in l)
    print('PASS AccessibilityManager: ' + line.strip(), flush=True)
    root = application()
    assert root.get_role() == Atspi.Role.APPLICATION and root.get_child_count() == 1
    main = root.get_child_at_index(0)
    assert fresh(main).get_state_set().contains(Atspi.StateType.ACTIVE), 'the only window is the active one'

    # 2. roles and relations
    kinds = {a.get_role(): a for a, _ in walk(main)}
    for role in (Atspi.Role.LABEL, Atspi.Role.ENTRY, Atspi.Role.PUSH_BUTTON, Atspi.Role.CHECK_BOX, Atspi.Role.SLIDER, Atspi.Role.PROGRESS_BAR, Atspi.Role.SCROLL_PANE):
        assert role in kinds, 'no %s in the tree' % role
    first = find(main, name='Your name', role=Atspi.Role.ENTRY)
    label = find(main, name='Your name', role=Atspi.Role.LABEL)
    related = {r.get_relation_type(): [r.get_target(i).get_name() for i in range(r.get_n_targets())] for r in first.get_relation_set()}
    assert related == {Atspi.RelationType.LABELLED_BY: ['Your name']}, related
    assert {r.get_relation_type() for r in label.get_relation_set()} == {Atspi.RelationType.LABEL_FOR}
    print('PASS roles (label, text, push button, check box, slider, progress bar, scroll pane); relations: field LABELLED_BY "Your name", label LABEL_FOR', flush=True)
    fields = [a for a, _ in walk(main) if a.get_role() == Atspi.Role.ENTRY]
    second = fields[1]
    assert fresh(first).get_state_set().contains(Atspi.StateType.FOCUSED)

    # 3. focus: GrabFocus moves it between the two fields, with events, the app agrees
    mark = len(seen)
    t = time.monotonic()
    got = events_until(['object:state-changed:focused'], lambda: second.get_component_iface().grab_focus() and False, want=lambda e: e.source.get_name() == '' and e.detail1 == 1)
    assert got and logged('focus second=true', 5, mark), 'no focus event for the second field: %s %s' % (got, seen[mark:])
    assert fresh(second).get_state_set().contains(Atspi.StateType.FOCUSED) and not fresh(first).get_state_set().contains(Atspi.StateType.FOCUSED)
    print('PASS focus: GrabFocus first -> second field: state-changed:focused event after %.2f s, app log "focus second=true"' % (time.monotonic() - t), flush=True)
    got = events_until(['object:state-changed:focused'], lambda: first.get_component_iface().grab_focus() and False, want=lambda e: e.detail1 == 1)
    assert got and logged('focus first=true', 5, mark), got
    print('PASS focus back to the first field (event + app log)', flush=True)

    # 4. Text: caret, selections, granularity
    text = S.get_text(first, 0, -1)
    assert text == 'Alice Smith wrote this line', text
    assert S.get_caret_offset(first) == len(text) or S.get_caret_offset(first) >= 0
    got = events_until(['object:text-caret-moved'], lambda: S.set_caret_offset(first, 5) and False)
    assert got and S.get_caret_offset(first) == 5, (got, S.get_caret_offset(first))
    assert S.get_n_selections(first) == 0
    assert S.set_selection(first, 0, 6, 11) is False  # no selection to replace yet
    assert S.add_selection(first, 6, 11)
    settle(lambda: S.get_n_selections(first) == 1, 5, 'selection not seen')
    r = S.get_selection(first, 0)
    assert (r.start_offset, r.end_offset) == (6, 11) and S.get_text(first, r.start_offset, r.end_offset) == 'Smith', (r.start_offset, r.end_offset)
    assert S.set_selection(first, 0, 0, 5)
    settle(lambda: (S.get_selection(first, 0).start_offset, S.get_selection(first, 0).end_offset) == (0, 5), 5, 'set selection')
    assert S.remove_selection(first, 0)
    settle(lambda: S.get_n_selections(first) == 0, 5, 'remove selection')
    print('PASS Text: caret 5 (text-caret-moved event), selection add (6,11) "Smith", set (0,5), remove, counts', flush=True)

    # 5. EditableText: insert, delete, set contents; the app's field changes
    mark = len(seen)
    E = Atspi.EditableText
    assert E.insert_text(first, 5, ' B.', 3)
    assert logged('first text=Alice B. Smith wrote this line', 5, mark) and S.get_text(first, 0, -1) == 'Alice B. Smith wrote this line' or \
        settle(lambda: S.get_text(first, 0, -1) == 'Alice B. Smith wrote this line', 5, 'insert')
    assert E.delete_text(first, 5, 8)
    settle(lambda: S.get_text(first, 0, -1) == text, 5, 'delete')
    assert E.set_text_contents(first, 'one two\nthree four')
    settle(lambda: S.get_text(first, 0, -1) == 'one two\nthree four', 5, 'set contents')
    print('PASS EditableText: InsertText, DeleteText, SetTextContents reached the app\'s EditText', flush=True)
    settle(lambda: S.get_character_count(first) == 18, 5, 'count')
    w = S.get_string_at_offset(first, 5, Atspi.TextGranularity.WORD)
    assert (w.content, w.start_offset, w.end_offset) == ('two\n', 4, 8) or (w.content, w.start_offset) == ('two', 4), (w.content, w.start_offset, w.end_offset)
    w0 = S.get_string_at_offset(first, 0, Atspi.TextGranularity.WORD)
    assert (w0.content, w0.start_offset, w0.end_offset) == ('one ', 0, 4), w0.content
    l2 = S.get_string_at_offset(first, 10, Atspi.TextGranularity.LINE)
    assert (l2.content, l2.start_offset, l2.end_offset) == ('three four', 8, 18), (l2.content, l2.start_offset, l2.end_offset)
    l1 = S.get_string_at_offset(first, 2, Atspi.TextGranularity.LINE)
    assert (l1.content, l1.start_offset, l1.end_offset) == ('one two\n', 0, 8), l1.content
    ch = S.get_string_at_offset(first, 1, Atspi.TextGranularity.CHAR)
    assert ch.content == 'n'
    print('PASS granularity: word "one ", line "one two\\n" / "three four", char "n"', flush=True)

    # 6. Value
    V = Atspi.Value
    slider, progress = kinds[Atspi.Role.SLIDER], kinds[Atspi.Role.PROGRESS_BAR]
    assert (V.get_minimum_value(slider), V.get_current_value(slider), V.get_maximum_value(slider)) == (0.0, 30.0, 100.0)
    assert (V.get_minimum_value(progress), V.get_current_value(progress), V.get_maximum_value(progress)) == (0.0, 50.0, 200.0)
    mark = len(seen)
    got = events_until(['object:property-change:accessible-value'], lambda: V.set_current_value(slider, 70.0) and False)
    assert logged('seek=70', 5, mark) and V.get_current_value(slider) == 70.0 and got, (got, seen[mark:])
    print('PASS Value: slider 0..100 = 30 -> SetCurrentValue(70) reached the SeekBar (app log seek=70, accessible-value event); progress bar 50 of 200', flush=True)

    # 7. ScrollTo: a row outside the scroll view's viewport comes into it
    rows = [a for a, _ in walk(main) if a.get_role() == Atspi.Role.LABEL and a.get_name().startswith('scroll row')]
    pane_ext = kinds[Atspi.Role.SCROLL_PANE].get_component_iface().get_extents(Atspi.CoordType.WINDOW)
    hidden = next(r for r in rows if r.get_component_iface().get_extents(Atspi.CoordType.WINDOW).y >= pane_ext.y + pane_ext.height)
    before = hidden.get_component_iface().get_extents(Atspi.CoordType.WINDOW).y
    assert hidden.get_component_iface().scroll_to(Atspi.ScrollType.ANYWHERE)
    settle(lambda: hidden.get_component_iface().get_extents(Atspi.CoordType.WINDOW).y < before, 5, 'row did not move')
    after = hidden.get_component_iface().get_extents(Atspi.CoordType.WINDOW).y
    print('PASS ScrollTo: "%s" y %d -> %d (inside the pane %d..%d)' % (hidden.get_name(), before, after, pane_ext.y, pane_ext.y + pane_ext.height), flush=True)

    # 8. Action, push-based updates (lag), extents in window and screen coordinates
    mark = len(seen)
    button = find(main, name='Press me')
    assert button.get_action_iface().do_action(0) and logged('[hello-a11y] click', 8, mark), ([l for l in seen[mark:] if 'hello' in l], button.get_component_iface().get_extents(Atspi.CoordType.SCREEN).y)
    t = time.monotonic()
    got = events_until(['object:text-changed:insert'], lambda: cli('ui', 'text', PKG, 'X') and False, want=lambda e: e.source.get_role() == Atspi.Role.ENTRY)
    lag = time.monotonic() - t
    assert got and lag < 3, (got, lag)
    print('PASS Action click ran the listener; a change in the app reached AT-SPI as text-changed in %.2f s (`ui watch`, no 1 s poll)' % lag, flush=True)
    box = find(main, role=Atspi.Role.CHECK_BOX)
    mark = len(seen)
    assert box.get_action_iface().do_action(0) and logged('checked=true', 5, mark)  # the app opens a dialog window
    settle(lambda: application().get_child_count() == 2, 10, 'the dialog window did not appear')
    dialog = application().get_child_at_index(1)
    settle(lambda: fresh(dialog).get_state_set().contains(Atspi.StateType.ACTIVE) and not fresh(main).get_state_set().contains(Atspi.StateType.ACTIVE), 10, 'active window')
    print('PASS second window: checkbox DoAction opened the dialog, frame 2 is ACTIVE, frame 1 is not', flush=True)
    ok = find(dialog, name='Dialog OK')
    win, scr = ok.get_component_iface().get_extents(Atspi.CoordType.WINDOW), ok.get_component_iface().get_extents(Atspi.CoordType.SCREEN)
    dump = bounds_of('Dialog OK')
    assert (scr.x, scr.y, scr.x + scr.width, scr.y + scr.height) == dump, (scr.x, scr.y, scr.width, scr.height, dump)
    assert scr.x > win.x and scr.y > win.y, 'the dialog window sits at an offset'
    print('PASS extents: dialog button window (%d,%d) screen (%d,%d) = dump bounds %s; window offset (%d,%d)' % (win.x, win.y, scr.x, scr.y, dump, scr.x - win.x, scr.y - win.y), flush=True)

    # 9. screen reader off: the helper ends, the app leaves the bus, the app is told
    mark = len(seen)
    screen_reader(False)
    settle(lambda: application() is None, 20, 'the app stays on the AT-SPI bus')
    assert logged('manager state change enabled=false isEnabled=false', 10, mark)
    helpers = instance.mine('[a]tspi.py')
    assert not helpers, helpers
    print('PASS auto-stop: ScreenReaderEnabled off -> helper ended, app off the bus, AccessibilityManager disabled', flush=True)
    assert app.poll() is None, 'the app ended'
    print('PASS screen reader (AT-SPI): auto start/stop, roles, relations, focus, Text, EditableText, Value, ScrollTo, extents, AccessibilityManager', flush=True)
finally:
    subprocess.run(['bin/apklayer', 'stop', PKG], env=ENV, capture_output=True)
    instance.stop()
    if app.poll() is None: os.killpg(app.pid, signal.SIGKILL)
    app.wait()
    left = instance.mine('[a]pklayer.host.Main|[b]tload|[a]pklayer-shell|[a]tspi.py')
    assert not left, left
