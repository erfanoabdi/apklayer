#!/usr/bin/env python3
"""A finished print job's PDF to the desktop (HostPrint). Usage: print.py FILE.pdf|- TITLE (- : the PDF on stdin).
Order: the Print portal (PreparePrint: the desktop's print dialog, then Print with the PDF's fd), else `lp` (CUPS' default printer), else xdg-open of the PDF.
Last line printed: `printed portal|lp|xdg-open`, `cancelled` (the person closed the dialog) or `unavailable <why>`."""
import os
import shutil
import subprocess
import sys

pdf, title = sys.argv[1], sys.argv[2] if len(sys.argv) > 2 else 'apklayer'
if pdf == '-':  # a sandboxed app's path is not the user's: the PDF comes on stdin (apklayer portal helper passes it on)
    import tempfile
    keep = tempfile.NamedTemporaryFile(prefix='apklayer-print-', suffix='.pdf', delete=False)
    keep.write(sys.stdin.buffer.read())
    keep.close()
    pdf = keep.name
    import atexit
    atexit.register(os.unlink, pdf)


def portal():
    from gi.repository import Gio, GLib
    bus = Gio.bus_get_sync(Gio.BusType.SESSION, None)
    loop, answer = GLib.MainLoop(), {}
    sender = bus.get_unique_name()[1:].replace('.', '_')

    def request(method, params, fds=None):
        token = 'apklayer%d' % GLib.random_int_range(0, 1 << 30)
        params[-1]['handle_token'] = GLib.Variant('s', token)
        handle = '/org/freedesktop/portal/desktop/request/%s/%s' % (sender, token)
        answer.clear()

        def on_response(connection, who, path, interface, signal, parameters, data):
            answer['code'], answer['results'] = parameters.unpack()
            loop.quit()
        subscription = bus.signal_subscribe('org.freedesktop.portal.Desktop', 'org.freedesktop.portal.Request', 'Response', handle, None, Gio.DBusSignalFlags.NONE, on_response, None)
        signature = '(ssa{sv}a{sv}a{sv})' if method == 'PreparePrint' else '(ssha{sv})'
        bus.call_with_unix_fd_list_sync('org.freedesktop.portal.Desktop', '/org/freedesktop/portal/desktop', 'org.freedesktop.portal.Print', method,
                                        GLib.Variant(signature, tuple(params)), None, Gio.DBusCallFlags.NONE, -1, fds, None)
        loop.run()
        bus.signal_unsubscribe(subscription)
        return answer['code'], answer['results']

    code, prepared = request('PreparePrint', ['', title, {}, {}, {}])
    if code != 0:
        return 'cancelled'
    fd = os.open(pdf, os.O_RDONLY)
    # the fd list owns the descriptor once made (it closes it): no os.close here
    code, _ = request('Print', ['', title, 0, {'token': GLib.Variant('u', prepared['token'])}], Gio.UnixFDList.new_from_array([fd]))
    return 'printed portal' if code == 0 else 'cancelled'


why = 'no desktop portal'
try:
    print(portal(), flush=True)
    sys.exit(0)
except Exception as error:  # no PyGObject, no bus, no Print portal backend: the next way
    why = str(error).splitlines()[0] if str(error) else error.__class__.__name__
if shutil.which('lp') and subprocess.run(['lp', '-t', title, pdf], capture_output=True).returncode == 0:
    print('printed lp', flush=True)
elif shutil.which('xdg-open'):  # the viewer outlives the job's temp file: a copy in the user's cache
    keep = os.path.join(os.environ.get('XDG_CACHE_HOME', os.path.expanduser('~/.cache')), 'apklayer', 'print')
    os.makedirs(keep, exist_ok=True)
    shutil.copyfile(pdf, os.path.join(keep, ''.join(c if c.isalnum() or c in '._-' else '_' for c in title) + '.pdf'))
    subprocess.run(['xdg-open', os.path.join(keep, ''.join(c if c.isalnum() or c in '._-' else '_' for c in title) + '.pdf')], capture_output=True)
    print('printed xdg-open', flush=True)
else:
    print('unavailable ' + why, flush=True)
    sys.exit(3)
