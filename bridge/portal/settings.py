#!/usr/bin/env python3
"""The desktop's settings for the instance hub (HubHostSettings): the xdg Settings portal (org.freedesktop.appearance, and GNOME's
org.gnome.desktop.interface through it), the system time zone (timedate1) and the session locale. Prints `<key> <value>` lines: every
known setting, then `ready`, then one line per change (the portal's SettingChanged, timedate1's PropertiesChanged).
Keys: color-scheme (0 none, 1 dark, 2 light), accent-color (r,g,b in 0..1), contrast (0, 1 high), reduced-motion (0, 1 reduced),
enable-animations (true|false), text-scaling-factor, clock-format (12h|24h), timezone, locale (the session's LANG), screen-reader (true|false: org.a11y.Status ScreenReaderEnabled), locked-hint (true|false:
logind's LockedHint of the user's graphical session, which the desktop's screen lock sets)."""
import os
from gi.repository import Gio, GLib

PORTAL, PATH, SETTINGS = 'org.freedesktop.portal.Desktop', '/org/freedesktop/portal/desktop', 'org.freedesktop.portal.Settings'
KEYS = {('org.freedesktop.appearance', k) for k in ('color-scheme', 'accent-color', 'contrast', 'reduced-motion')} | \
       {('org.gnome.desktop.interface', k) for k in ('enable-animations', 'text-scaling-factor', 'clock-format')}


def window_scale():
    """KDE on X11 writes the whole font DPI, window scale included, as text-scaling-factor (2.0 at 200%). The nested compositor already scales our
    windows by XSETTINGS' Gdk/WindowScalingFactor, which KDE keeps in xsettingsd.conf: without this division fonts are scaled twice."""
    if not os.environ.get('WAYLAND_DISPLAY', '').endswith('apklayer-nested/wayland-0'):  # 12to11; weston does not scale
        return 1
    try:
        with open(os.path.join(os.environ.get('HOME', ''), '.config/xsettingsd/xsettingsd.conf')) as f:
            return max([int(line.split()[1]) for line in f if line.startswith('Gdk/WindowScalingFactor ')] + [1])
    except (OSError, ValueError, IndexError):
        return 1


def show(key, value):
    if key == 'text-scaling-factor':
        value = value / window_scale()
    if isinstance(value, bool):
        value = 'true' if value else 'false'
    elif isinstance(value, tuple):
        value = ','.join('%.4f' % c for c in value)
    print(key, value, flush=True)


def on_setting(connection, sender, path, interface, signal, parameters, data):
    namespace, key, value = parameters.unpack()
    if (namespace, key) in KEYS:
        show(key, value)


def on_timedate(connection, sender, path, interface, signal, parameters, data):
    changed = parameters.unpack()[1]
    if 'Timezone' in changed:
        show('timezone', changed['Timezone'])


session = Gio.bus_get_sync(Gio.BusType.SESSION, None)
session.signal_subscribe(PORTAL, SETTINGS, 'SettingChanged', PATH, None, Gio.DBusSignalFlags.NONE, on_setting, None)
try:
    every = session.call_sync(PORTAL, PATH, SETTINGS, 'ReadAll', GLib.Variant('(as)', (sorted({n for n, _ in KEYS}),)),
                              None, Gio.DBusCallFlags.NONE, 5000, None).unpack()[0]
    for namespace, values in every.items():
        for key, value in values.items():
            if (namespace, key) in KEYS:
                show(key, value)
except GLib.Error as error:
    print('unavailable portal ' + error.message, flush=True)  # no portal: the system's settings stay as they are
try:
    system = Gio.bus_get_sync(Gio.BusType.SYSTEM, None)
    system.signal_subscribe('org.freedesktop.timedate1', 'org.freedesktop.DBus.Properties', 'PropertiesChanged', '/org/freedesktop/timedate1',
                            None, Gio.DBusSignalFlags.NONE, on_timedate, None)
    zone = system.call_sync('org.freedesktop.timedate1', '/org/freedesktop/timedate1', 'org.freedesktop.DBus.Properties', 'Get',
                            GLib.Variant('(ss)', ('org.freedesktop.timedate1', 'Timezone')), None, Gio.DBusCallFlags.NONE, 5000, None)
    show('timezone', zone.unpack()[0])
except GLib.Error as error:
    print('unavailable timedate1 ' + error.message, flush=True)


def on_session(connection, sender, path, interface, signal, parameters, data):
    changed = parameters.unpack()[1]
    if 'LockedHint' in changed:
        show('locked-hint', changed['LockedHint'])


try:
    LOGIN = 'org.freedesktop.login1'
    system = Gio.bus_get_sync(Gio.BusType.SYSTEM, None)
    _, session_path = system.call_sync(LOGIN, '/org/freedesktop/login1/user/self', 'org.freedesktop.DBus.Properties', 'Get',
                                       GLib.Variant('(ss)', (LOGIN + '.User', 'Display')), None, Gio.DBusCallFlags.NONE, 5000, None).unpack()[0]
    if session_path != '/':  # no graphical session: nothing locks
        system.signal_subscribe(LOGIN, 'org.freedesktop.DBus.Properties', 'PropertiesChanged', session_path, None, Gio.DBusSignalFlags.NONE, on_session, None)
        show('locked-hint', system.call_sync(LOGIN, session_path, 'org.freedesktop.DBus.Properties', 'Get', GLib.Variant('(ss)', (LOGIN + '.Session', 'LockedHint')),
                                             None, Gio.DBusCallFlags.NONE, 5000, None).unpack()[0])
except GLib.Error as error:
    print('unavailable login1 ' + error.message, flush=True)
try:  # a desktop screen reader (Orca) switches the accessibility bus's status on: apps see accessibility enabled (docs/SCREEN-READER.md)
    A11Y = ('org.a11y.Bus', '/org/a11y/bus', 'org.a11y.Status')
    session.signal_subscribe(A11Y[0], 'org.freedesktop.DBus.Properties', 'PropertiesChanged', A11Y[1], None, Gio.DBusSignalFlags.NONE,
                             lambda c, s, p, i, n, parameters, d: show('screen-reader', parameters.unpack()[1]['ScreenReaderEnabled']) if 'ScreenReaderEnabled' in parameters.unpack()[1] else None, None)
    show('screen-reader', session.call_sync(A11Y[0], A11Y[1], 'org.freedesktop.DBus.Properties', 'Get', GLib.Variant('(ss)', (A11Y[2], 'ScreenReaderEnabled')),
                                            None, Gio.DBusCallFlags.NONE, 5000, None).unpack()[0])
except GLib.Error as error:
    print('unavailable a11y ' + error.message, flush=True)
locale = os.environ.get('LC_ALL') or os.environ.get('LC_MESSAGES') or os.environ.get('LANG')
if locale:
    show('locale', locale)
print('ready', flush=True)
loop = GLib.MainLoop()
# the hub's end closes our stdin (its pipe): where setpriv's death signal is missing (the Flatpak's Platform) nothing else ends this
GLib.unix_fd_add_full(GLib.PRIORITY_DEFAULT, 0, GLib.IOCondition.IN | GLib.IOCondition.HUP, lambda *a: loop.quit())
loop.run()
