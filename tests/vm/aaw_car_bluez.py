#!/usr/bin/env python3
"""The car of wireless Android Auto on REAL hardware (docs/ANDROID-AUTO.md "Wireless on a real phone"): a Linux machine's own BlueZ adapter publishes the Android
Auto wireless service (RFCOMM, root) and sends the phone the given Wi-Fi network (an access point the caller made) and the address of the AAP server, which is
relayed to AARE's desktop head unit on 127.0.0.1:--hu-port (TEST SHIM). Pairing, the access point and the head unit are the caller's. Needs python3-dbus, gi."""
import argparse
import asyncio
import os
import threading

import dbus
import dbus.mainloop.glib
import dbus.service
from gi.repository import GLib

from aaw_wpp import AA_UUID, Wpp, log, relay


class Dlc:
    """What Wpp needs of an RFCOMM channel, over the socket BlueZ hands out."""
    def __init__(self, fd):
        self.fd, self.sink = fd, None
        os.set_blocking(fd, True)
        GLib.io_add_watch(fd, GLib.IO_IN | GLib.IO_HUP | GLib.IO_ERR, self.ready)

    def write(self, data):
        while data: data = data[os.write(self.fd, data):]

    def ready(self, fd, condition):
        try: data = os.read(fd, 4096)
        except OSError: data = b''
        if data: self.sink(data)
        else:
            log('RFCOMM closed')
            os.close(fd)
        return bool(data)


class Profile(dbus.service.Object):
    @dbus.service.method('org.bluez.Profile1', in_signature='oha{sv}', out_signature='')
    def NewConnection(self, device, fd, properties):
        log('RFCOMM channel accepted from the phone', str(device).rsplit('/', 1)[1])
        self.wpp = Wpp(Dlc(fd.take()), args)

    @dbus.service.method('org.bluez.Profile1', in_signature='o', out_signature='')
    def RequestDisconnection(self, device): pass

    @dbus.service.method('org.bluez.Profile1', in_signature='', out_signature='')
    def Release(self): pass


p = argparse.ArgumentParser()
for name in ('ssid', 'key', 'bssid', 'ip'): p.add_argument('--' + name, required=True)
p.add_argument('--port', type=int, default=5288)
p.add_argument('--hu-port', type=int, default=5289)
p.add_argument('--seconds', type=int, default=600)
args = p.parse_args()
args.bind = args.ip
dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
bus = dbus.SystemBus()
profile = Profile(bus, '/apklayer/aawcar')
manager = dbus.Interface(bus.get_object('org.bluez', '/org/bluez'), 'org.bluez.ProfileManager1')
manager.RegisterProfile('/apklayer/aawcar', AA_UUID, {'Name': 'Android Auto Wireless', 'Role': 'server', 'Channel': dbus.UInt16(8),
                                                      'RequireAuthentication': True, 'RequireAuthorization': False})
threading.Thread(target=lambda: asyncio.run(relay(args)), daemon=True).start()
log('READY car SDP service %s on RFCOMM channel 8, AAP server %s:%d' % (AA_UUID, args.ip, args.port))
loop = GLib.MainLoop()
GLib.timeout_add_seconds(args.seconds, loop.quit)
loop.run()
