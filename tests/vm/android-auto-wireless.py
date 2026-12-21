#!/usr/bin/env python3
"""android-auto-wireless (docs/ANDROID-AUTO.md "Wireless"): wireless Android Auto with no phone and no car. AARE (unmodified) is the phone; this machine is both ends:
- Bluetooth: two VIRTUAL controllers of bumble (google/bumble, python venv) share one virtual link; one is handed to the kernel through /dev/vhci (the next free hciN: bluetoothd,
  the kernel's RFCOMM and apklayer's BlueZ client see an ordinary controller), the other carries the TEST CAR (tests/vm/aaw_car.py: a bumble host stack,
  classic, SSP just-works pairing, the Android Auto wireless SDP service, an RFCOMM server speaking the WPP messages). Everything above HCI is real: bluetoothd's
  pairing and SDP, the kernel's L2CAP/RFCOMM, bluez.py's Profile API connect, ShadowHostBluetoothDevice/Socket, AARE's WirelessConnector. The controllers' LMP
  (encryption on the paired link) is bumble's/ours, not a radio.
- Wi-Fi: TEST MODE (APKLAYER_WIFI=test, HubWifi): no access point exists, the "car's network" is the loopback interface, so the car's AAP server on 127.0.0.1:5288
  is reached over TCP; the join request itself (WifiNetworkSpecifier, ssid, key, bssid) is checked in the hub log. The car relays its AAP server to AARE's JVM
  desktop head unit (the relay is a TEST SHIM: a real head unit speaks AAP itself).
Needs sudo -n, bluetoothd, the hci_vhci module, java and ffmpeg, and APKLAYER_BUMBLE_PYTHON: a python with bumble (python3 -m venv V && V/bin/pip install bumble);
AARE from data/downloads.json as tests/vm/android-auto.py."""
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import signal
import subprocess
import sys
import threading
import time
import urllib.request
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'lib'))
import instance  # noqa: E402  (changes into the repo root)
PKG = 'net.prototux.aare'
ENV = dict(instance.ENV, APKLAYER_WIFI='test', APKLAYER_PERMISSIONS='grant')
CACHE = Path(os.environ.get('XDG_CACHE_HOME', Path.home() / '.cache')) / 'apklayer' / 'aare'
APPLOG = Path(instance.LOGDIR, 'app-%s.log' % PKG)
HUBLOG = Path(instance.LOGDIR, 'hub.log')
CAR, PHONE = 'C0:FF:EE:00:00:01', 'C0:FF:EE:00:00:02'
AA_UUID = '4de17a00-52cb-11e6-bdf4-0800200c9a66'
SSID, KEY, BSSID = 'AAW-Test-Car', 'aawtest1234', '02:00:00:aa:00:01'
PORT, HU_PORT = 5288, 5289
SUDO = ['sudo', '-n']
BUMBLE = os.environ.get('APKLAYER_BUMBLE_PYTHON', str(Path.home() / 'apklayer-aaw/venv/bin/python'))


def sh(*cmd, ok=True, timeout=60):
    r = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout)
    assert r.returncode == 0 or not ok, '%s: %s' % (' '.join(cmd), (r.stdout + r.stderr)[-400:])
    return r


def cli(*args, ok=True, timeout=120):
    r = subprocess.run(['bin/apklayer', *args], env=ENV, capture_output=True, text=True, timeout=timeout)
    assert (r.returncode == 0) == ok, 'apklayer %s: exit %d %s' % (' '.join(args), r.returncode, r.stderr[-300:])
    return r.stdout


def fetch(entry):
    f = CACHE / entry['url'].rsplit('/', 1)[1]
    if not f.exists():
        CACHE.mkdir(parents=True, exist_ok=True)
        urllib.request.urlretrieve(entry['url'], f.with_suffix('.part'))
        f.with_suffix('.part').rename(f)
    assert hashlib.sha256(f.read_bytes()).hexdigest() == entry['sha256'], 'sha256 of %s' % f
    return f


def wait(predicate, seconds, what):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        if predicate(): return
        time.sleep(0.3)
    raise AssertionError('timeout: ' + what)


def text(path):
    return Path(path).read_text(errors='replace') if Path(path).exists() else ''


assert shutil.which('java') and shutil.which('ffmpeg') and shutil.which('bluetoothctl') and shutil.which('busctl'), 'needs java, ffmpeg, bluez (bluetoothctl), busctl'
assert Path(BUMBLE).exists(), 'APKLAYER_BUMBLE_PYTHON: a python with bumble (python3 -m venv V && V/bin/pip install bumble), not at %s' % BUMBLE
sh(*SUDO, BUMBLE, '-I', '-c', 'import bumble')
dl = json.loads(Path('data/downloads.json').read_text())['aare']
apk, hu_zip = fetch(dl['apk']), fetch(dl['headunit'])
hu_dir = instance.OUT / 'hu'
shutil.rmtree(hu_dir, ignore_errors=True)
zipfile.ZipFile(hu_zip).extractall(hu_dir)
headunit = next(hu_dir.glob('*/bin/aare-headunit'))
headunit.chmod(0o755)
shots = instance.OUT / 'shots'
shutil.rmtree(shots, ignore_errors=True)
shots.mkdir()
carlog = instance.OUT / 'car.log'

# what this test changes on the host, to be put back: bluetoothd, hci_vhci
bluetoothd_was = sh('systemctl', 'is-active', 'bluetooth', ok=False).stdout.strip() == 'active'
vhci_was = 'hci_vhci' in text('/proc/modules')
if not bluetoothd_was: sh(*SUDO, 'systemctl', 'start', 'bluetooth')
sh(*SUDO, 'modprobe', 'hci_vhci')
instance.stop()
HUBLOG.unlink(missing_ok=True)
cli('install', str(apk))
data = Path(os.environ.get('XDG_DATA_HOME', Path.home() / '.local/share')) / 'apklayer' / instance.INSTANCE / 'app-data' / PKG / 'app'
app = car = hu = agent = hci = None


# the machine may have a real controller too (never touched): everything below names the virtual one, by its BlueZ path
def adapter():
    for p in sh('busctl', 'tree', '--list', 'org.bluez').stdout.split():
        if re.fullmatch(r'/org/bluez/hci\d+', p) and PHONE in prop(p, 'Adapter1', 'Address'): return p
    return None


def prop(path, iface, name):
    return sh('busctl', 'get-property', 'org.bluez', path, 'org.bluez.' + iface, name, ok=False).stdout


def car_is(name):
    return prop(hci + '/dev_' + CAR.replace(':', '_'), 'Device1', name)


def forget_car():
    sh(*SUDO, 'busctl', 'call', 'org.bluez', hci, 'org.bluez.Adapter1', 'RemoveDevice', 'o', hci + '/dev_' + CAR.replace(':', '_'), ok=False)


def car_says(what):
    car.stdin.write(what.encode() + b'\n')
    car.stdin.flush()


try:
    # ---- the car and the phone's controller
    car = subprocess.Popen(SUDO + [BUMBLE, '-u', 'tests/vm/aaw_car.py', '--seconds', '600', '--ssid', SSID, '--key', KEY, '--bssid', BSSID, '--port', str(PORT), '--hu-port', str(HU_PORT)],
                           stdin=subprocess.PIPE, stdout=open(carlog, 'w'), stderr=subprocess.STDOUT, start_new_session=True)
    wait(lambda: 'READY car' in text(carlog), 30, 'the test car')
    wait(adapter, 30, 'the virtual controller in bluetoothd')
    hci = adapter()
    if 'true' not in prop(hci, 'Adapter1', 'Powered'): sh(*SUDO, 'busctl', 'set-property', 'org.bluez', hci, 'org.bluez.Adapter1', 'Powered', 'b', 'true')
    wait(lambda: 'true' in prop(hci, 'Adapter1', 'Powered'), 30, 'the virtual controller powered')
    # a phone's BlueZ is connectable while a profile is registered; bluetoothd alone leaves page scan off (Discoverable turns it on, on this adapter only)
    for name, kind, value in (('DiscoverableTimeout', 'u', '0'), ('Discoverable', 'b', 'true')):
        sh(*SUDO, 'busctl', 'set-property', 'org.bluez', hci, 'org.bluez.Adapter1', name, kind, value)
    forget_car()
    print('PASS bluetooth: a virtual controller (bumble through /dev/vhci) is %s of bluetoothd; the car is the other one on the same virtual link' % hci.rsplit('/', 1)[1], flush=True)

    # ---- pairing: the person pairing the car (the car's end asks, bluetoothd's agent says yes); BlueZ browses the car's SDP records
    sh(*SUDO, 'busctl', 'set-property', 'org.bluez', hci, 'org.bluez.Adapter1', 'Pairable', 'b', 'true')
    agent = subprocess.Popen(SUDO + ['bluetoothctl', '--agent', 'NoInputNoOutput', '--timeout', '40'], stdin=subprocess.PIPE, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, start_new_session=True)
    time.sleep(2)
    agent.stdin.write(b'default-agent\n')  # before a desktop's own agent (KDE's bluedevil would ask the person)
    agent.stdin.flush()
    time.sleep(1)
    wait(lambda: 'true' in prop(hci, 'Adapter1', 'Pairable'), 20, 'pairable')
    car_says('pair')
    wait(lambda: 'link encrypted' in text(carlog) or 'FAILED' in text(carlog), 30, 'the car pairs with the phone')
    assert 'PAIRED: authenticated' in text(carlog) and 'FAILED' not in text(carlog), text(carlog)[-800:]
    wait(lambda: 'true' in car_is('Paired'), 20, 'bluetoothd lists the car as paired')
    wait(lambda: AA_UUID in car_is('UUIDs'), 20, 'SDP: the service UUID of the car')
    sh(*SUDO, 'kill', '--', '-%d' % agent.pid, ok=False)
    agent.wait()
    agent = None
    print('PASS bluetooth: the car paired (SSP just works, bonded) and bluetoothd resolved its SDP record: service %s discoverable by UUID' % AA_UUID, flush=True)
    wait(lambda: 'false' in car_is('Connected'), 30, 'the link after pairing ends')

    # ---- the phone: AARE (the wireless switch is on by default)
    def trust():  # the pinned head-unit certificate, tapped once on AARE's home screen
        r = subprocess.run(['bin/apklayer', 'ui', 'wait', PKG, 'timeout=150000', 'text~=Trust this'], env=ENV, capture_output=True)
        if r.returncode == 0: subprocess.run(['bin/apklayer', 'ui', 'tap', PKG, 'text~=Trust this'], env=ENV, capture_output=True)
    app = subprocess.Popen(['bin/apklayer', 'run', PKG], env=ENV, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, start_new_session=True)
    threading.Thread(target=lambda: [None for _ in app.stdout], daemon=True).start()
    wait(lambda: HUBLOG.exists() and APPLOG.exists(), 90, 'AARE and the hub started')
    threading.Thread(target=trust, daemon=True).start()
    wait(lambda: instance.mine('[b]luez.py'), 60, 'the hub\'s BlueZ watcher (AARE\'s first look at the adapter)')
    out = ''
    for attempt in range(2):  # the first session pins the head unit's new certificate (AARE refuses until the tap above and ends the session): the car's link comes up again
        shutil.rmtree(shots, ignore_errors=True)
        shots.mkdir()
        car_says('acl')  # the car comes into range: ACL_CONNECTED reaches AARE's manifest receiver, it connects wirelessly
        hu = subprocess.Popen([str(headunit), '--headless', str(shots), '--res', '800x480', '--port', str(HU_PORT), '--script', 'key:4@20 bye@25'], env=ENV, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        try: out = hu.communicate(timeout=90)[0]
        except subprocess.TimeoutExpired:
            hu.kill(); out = hu.communicate()[0]
        print(out[-1200:], flush=True)
        if re.search(r'Authenticated \(TLS', out): break
        car_says('drop')
        wait(lambda: text(HUBLOG).count('ACL disconnected %s' % CAR) > attempt, 30, 'the link ends')
    hub, log, car_text = text(HUBLOG), text(APPLOG), text(carlog)
    print(car_text[-3000:], flush=True)

    # Bluetooth link: the hub's ACL broadcast, AARE's RFCOMM connect to the service UUID
    assert re.search(r'bluetooth: ACL connected %s' % CAR, hub), 'hub: no ACL_CONNECTED broadcast'
    assert 'RFCOMM channel accepted from the phone' in car_text, 'the car: no RFCOMM connection from the phone'
    print('PASS bluetooth: the car\'s link came up (hub: ACL_CONNECTED), AARE connected RFCOMM to the SDP service %s (car: RFCOMM channel accepted)' % AA_UUID, flush=True)
    # the WPP exchange over RFCOMM, both directions
    for want in ('WPP tx WifiVersionRequest', 'WPP tx WifiStartRequest', 'WPP rx WifiVersionResponse', 'WPP rx WifiInfoRequest', 'WPP tx WifiInfoResponse', 'WPP rx WifiStartResponse', 'WPP rx WifiConnectionStatus', 'WifiConnectionStatus status=0'):
        assert want in car_text, 'car log: no %r' % want
    print('PASS wpp: over RFCOMM the car sent WifiVersionRequest, WifiStartRequest (127.0.0.1:%d) and WifiInfoResponse (ssid %s, WPA2); the phone answered WifiVersionResponse, WifiInfoRequest, WifiStartResponse, WifiConnectionStatus 0' % (PORT, SSID), flush=True)
    assert re.search(r'wireless: credentials ssid="%s" bssid=%s security=WPA2_PERSONAL' % (SSID, BSSID.upper()), log), 'AARE did not receive the credentials'
    print('PASS wifi info: WifiInfoResponse reached the phone (AARE: ssid, bssid, WPA2, key of %d chars)' % len(KEY), flush=True)
    assert re.search(r'wifi: TEST MODE .*ssid=%s bssid=%s key=%d chars' % (SSID, BSSID, len(KEY)), hub), 'hub: no join request for the car\'s network'
    assert 'wireless: "%s" available as' % SSID in log and 'wireless: joined "%s" as 127.0.0.1' % SSID in log, 'AARE: the network did not come up'
    print('PASS wifi: AARE\'s WifiNetworkSpecifier request reached the hub (WifiNetworkSpecifier -> ssid, bssid, key); TEST MODE answered with the loopback network (no access point on this host)', flush=True)
    assert 'TCP phone connected' in car_text, 'the car: no TCP connection from the phone'
    assert 'wireless: connected, wifi "%s" 127.0.0.1:%d' % (SSID, PORT) in log, 'AARE: no TCP connection'
    print('PASS tcp: the phone connected to the car\'s AAP server on %d (AARE: connected, wifi "%s" 127.0.0.1:%d)' % (PORT, SSID, PORT), flush=True)
    for pattern in (r'Phone speaks protocol 1\.7', r'Authenticated \(TLS', r'Connected to ', r'video started 800x480'):
        assert re.search(pattern, out), 'head unit: no %r' % pattern
    print('PASS head unit over wireless: Phone speaks protocol 1.7, TLS, authenticated, connected, video started 800x480', flush=True)
    assert 'channel 1 (video) open' in log and re.search(r'AareVideoEnc: encoder c2\.android\.avc\.encoder 800x480@30', log), 'app: video channel/encoder'
    assert re.search(r'AareSession: input key: code=4 down=true', log), 'the head unit key did not arrive'
    print('PASS app: video channel open and encoder started, the head unit key arrived, over the wireless transport', flush=True)
    pngs = sorted(shots.glob('*.png'))
    assert pngs, 'the head unit wrote no snapshot'

    def average(png):
        raw = subprocess.run(['ffmpeg', '-v', 'error', '-i', str(png), '-vf', 'scale=1:1', '-f', 'rawvideo', '-pix_fmt', 'rgb24', '-'], capture_output=True).stdout
        return tuple(raw[:3]) if len(raw) >= 3 else (0, 0, 0)
    assert any(max(average(f)) > 12 for f in pngs), 'every decoded head unit frame is black'
    print('PASS video: the head unit decoded a non-black frame of AARE\'s car screen over Bluetooth + Wi-Fi (test mode)', flush=True)
    assert not list((data.parent.parent.parent.parent / 'apps' / PKG).glob('hs_err*')), 'AARE crashed (hs_err)'
finally:
    subprocess.run(['bin/apklayer', 'stop', PKG], env=ENV, capture_output=True)
    instance.stop()
    if app is not None and app.poll() is None: os.killpg(app.pid, signal.SIGKILL)
    if app is not None: app.wait()
    for p in (hu,):
        if p is not None and p.poll() is None: p.kill()
    for p in (agent, car):
        if p is not None and p.poll() is None:
            subprocess.run(SUDO + ['kill', '--', '-%d' % p.pid], capture_output=True)
            p.wait()
    if hci: forget_car()
    if not vhci_was: subprocess.run(SUDO + ['modprobe', '-r', 'hci_vhci'], capture_output=True)
    if not bluetoothd_was: subprocess.run(SUDO + ['systemctl', 'stop', 'bluetooth'], capture_output=True)
    shutil.rmtree(hu_dir, ignore_errors=True)
left = instance.mine('[a]pklayer.host.Main|[b]tload|[a]pklayer-shell')
assert not left, left
