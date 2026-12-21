#!/usr/bin/env python3
"""aoa-gadget (docs/ANDROID-AUTO.md "Wired"): bridge/aoa/apklayer-aoa and the car side without apklayer or an app. One USB cable on this machine: the daemon's gadget
(configfs + FunctionFS, on usbip's virtual controller usbip-vudc) and tests/vm/aoa-car.c (libusb over vhci-hcd, TEST SHIM: the car's AOA probe, strings, START and
the bulk endpoints bridged to a TCP port). Asserts: GET_PROTOCOL answered with 2, the six strings captured on ep0, the re-enumeration as 18d1:2d00 that the
host kernel names an Android Open Accessory device, the daemon's events connection told "attach" with the strings, and bytes both ways through the bulk
endpoints and the daemon's data connection (what the hub hands an app as openAccessory's descriptor). Needs sudo -n, usbip tools, libusb-1.0-0-dev, gcc."""
import glob
import os
from pathlib import Path
import signal
import socket
import subprocess
import sys
import time

REPO = Path(__file__).resolve().parents[2]
OUT = Path(os.environ.get('APKLY_OUT', '/tmp/apklayer-test-aoa-gadget'))
OUT.mkdir(parents=True, exist_ok=True)
SUDO = ['sudo', '-n']
# Ubuntu's /usr/bin/usbip* wrappers refuse a kernel without its own linux-tools (xanmod): any installed linux-tools' binaries work
USBIP, USBIPD = (max(glob.glob('/usr/lib/linux-tools/*/' + t), default=t) for t in ('usbip', 'usbipd'))
SOCK, PORT = str(OUT / 'aoa.sock'), 5282


def run(*cmd, **kw):
    return subprocess.run(list(cmd), capture_output=True, text=True, **kw)


def wait(predicate, seconds, what):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        if predicate(): return
        time.sleep(0.2)
    raise AssertionError('timeout: ' + what)


for tool in ('gcc', 'usbip'): assert run('which', tool).returncode == 0, 'needs ' + tool
for source, binary, libs in (('bridge/aoa/apklayer-aoa.c', 'aoad', ['-lpthread']), ('tests/vm/aoa-car.c', 'car', ['-lusb-1.0', '-lpthread'])):
    r = run('gcc', '-O2', '-o', str(OUT / binary), str(REPO / source), *libs)
    assert r.returncode == 0, r.stderr[-600:]
for module in ('libcomposite', 'usb_f_fs', 'usbip-vudc', 'vhci-hcd'): assert run(*SUDO, 'modprobe', module).returncode == 0, module
pidfile = '/run/apklayer-aoa-test-usbipd.pid'
if not Path(pidfile).exists(): assert run(*SUDO, USBIPD, '-D', '--device', '--pid', pidfile).returncode == 0

daemon = car = None
events = data = tcp = None
try:
    dlog, clog = OUT / 'daemon.log', OUT / 'car.log'
    daemon = subprocess.Popen(SUDO + [str(OUT / 'aoad'), '--socket', SOCK, '--owner', str(os.getuid())], stdout=open(dlog, 'w'), stderr=subprocess.STDOUT, start_new_session=True)
    wait(lambda: Path(SOCK).exists() and 'waiting for a car' in dlog.read_text(), 10, 'the daemon is up')
    events = socket.socket(socket.AF_UNIX); events.connect(SOCK); events.sendall(b'events\n')
    assert run(*SUDO, USBIP, 'attach', '-r', '127.0.0.1', '-d', 'usbip-vudc.0').returncode == 0, 'usbip attach'
    car = subprocess.Popen(SUDO + ['env', 'AOA_CAR_USBIP=' + USBIP, str(OUT / 'car'), str(PORT)], stdout=open(clog, 'w'), stderr=subprocess.STDOUT, start_new_session=True)
    wait(lambda: 'accessory 18d1:2d00 attached' in clog.read_text(), 40, 'the car sees the accessory')
    carlog, text = clog.read_text(), dlog.read_text()
    assert 'AOA protocol 2' in carlog, carlog
    for want in ('GET_PROTOCOL -> 2', 'SEND_STRING 0 = Android', 'SEND_STRING 1 = Android Auto', 'SEND_STRING 2 = Android Auto', 'SEND_STRING 3 = 1.0',
                 'SEND_STRING 4 = https://developer.android.com/auto', 'SEND_STRING 5 = HU-0001', 'START: re-enumerating as 18d1:2d00', 'accessory enabled'):
        assert want in text, 'daemon log: no %r\n%s' % (want, text)
    print('PASS ep0: GET_PROTOCOL answered with 2, six strings and START captured, accessory enabled', flush=True)
    lsusb = run('lsusb').stdout
    assert '18d1:2d00' in lsusb and 'Android Open Accessory' in lsusb, lsusb
    print('PASS the host kernel enumerates 18d1:2d00 "Android Open Accessory device"', flush=True)
    events.settimeout(5)
    line = events.recv(4096).decode().split('\n')[0]
    assert line == 'attach\tAndroid\tAndroid Auto\tAndroid Auto\t1.0\thttps://developer.android.com/auto\tHU-0001', repr(line)
    print('PASS events connection: attach with the six strings', flush=True)
    data = socket.socket(socket.AF_UNIX); data.connect(SOCK); data.sendall(b'data\n')
    for _ in range(50):  # the car shim listens once the accessory is up
        tcp = socket.socket()
        try: tcp.connect(('127.0.0.1', PORT)); break
        except OSError: tcp.close(); time.sleep(0.2)
    data.settimeout(10); tcp.settimeout(10)
    payload = bytes(range(256)) * 200  # 51200 bytes: many bulk packets
    tcp.sendall(payload)  # car (host) to accessory: bulk OUT, ep2, the daemon's reader thread, the data connection
    got = b''
    while len(got) < len(payload): got += data.recv(65536)
    assert got == payload, 'car to phone: %d of %d bytes' % (len(got), len(payload))
    data.sendall(payload[::-1])  # accessory to car: the data connection, ep1, bulk IN
    back = b''
    while len(back) < len(payload): back += tcp.recv(65536)
    assert back == payload[::-1], 'phone to car: %d of %d bytes' % (len(back), len(payload))
    print('PASS data: 51200 bytes each way through the bulk endpoints and the data connection', flush=True)
finally:
    for s in (events, data, tcp):
        if s: s.close()
    if car is not None:
        run(*SUDO, 'kill', '--', '-%d' % car.pid); car.wait()
    if daemon is not None:
        run(*SUDO, 'kill', '-TERM', '--', '-%d' % daemon.pid); daemon.wait()  # unbinds and removes the gadget
    run(*SUDO, 'sh', '-c', 'for p in $(%s port | sed -n "s/^Port \\([0-9]*\\):.*/\\1/p"); do %s detach -p $p; done' % (USBIP, USBIP))
    if daemon is not None: print(dlog.read_text()[-600:], flush=True)
    for name in ('aoad', 'car'): (OUT / name).unlink(missing_ok=True)
    left = [p.name for p in Path('/sys/kernel/config/usb_gadget').iterdir() if p.name == 'apklayer-aoa'] if Path('/sys/kernel/config/usb_gadget').exists() else []
    assert not left, 'the gadget is still there'
