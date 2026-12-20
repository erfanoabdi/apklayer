#!/usr/bin/env python3
"""A stand-in for the desktop's Print portal (org.freedesktop.portal.Print) on the session bus it is started on: tests/vm/print-desktop.py runs it on a private bus
(the real one's PreparePrint opens a dialog nobody can answer headless). PreparePrint answers at once with a token; Print takes the PDF's fd and queues it on
CUPS (`lp`, as the GTK print backend does for the chosen printer). Prints `ready`, then one line per call."""
import os
import subprocess
import sys
from gi.repository import Gio, GLib

XML = '''<node><interface name="org.freedesktop.portal.Print">
<method name="PreparePrint"><arg type="s" direction="in"/><arg type="s" direction="in"/><arg type="a{sv}" direction="in"/><arg type="a{sv}" direction="in"/><arg type="a{sv}" direction="in"/><arg type="o" direction="out"/></method>
<method name="Print"><arg type="s" direction="in"/><arg type="s" direction="in"/><arg type="h" direction="in"/><arg type="a{sv}" direction="in"/><arg type="o" direction="out"/></method>
</interface></node>'''


def respond(connection, handle, results):
    connection.emit_signal(None, handle, 'org.freedesktop.portal.Request', 'Response', GLib.Variant('(ua{sv})', (0, results)))
    return False


def call(connection, sender, path, interface, method, params, invocation):
    args = params.unpack()
    handle = '/org/freedesktop/portal/desktop/request/%s/%s' % (sender[1:].replace('.', '_'), args[-1]['handle_token'])
    results = {}
    if method == 'PreparePrint':
        results = {'token': GLib.Variant('u', 7)}
        print('PreparePrint title=%s' % args[1], flush=True)
    else:
        assert args[3]['token'] == 7, 'Print without the token PreparePrint gave'
        fd = invocation.get_message().get_unix_fd_list().get(args[2])
        with os.fdopen(fd, 'rb') as pdf:
            data = pdf.read()
        out = subprocess.run(['lp', '-t', args[1]], input=data, capture_output=True)
        print('Print title=%s bytes=%d lp=%d %s' % (args[1], len(data), out.returncode, out.stdout.decode().strip()), flush=True)
    invocation.return_value(GLib.Variant('(o)', (handle,)))
    GLib.idle_add(respond, connection, handle, results)


def acquired(connection, name):
    connection.register_object('/org/freedesktop/portal/desktop', Gio.DBusNodeInfo.new_for_xml(XML).interfaces[0], call, None, None)
    print('ready', flush=True)


Gio.bus_own_name(Gio.BusType.SESSION, 'org.freedesktop.portal.Desktop', Gio.BusNameOwnerFlags.NONE, acquired, None, lambda c, n: sys.exit(1))
GLib.MainLoop().run()
