#!/usr/bin/env python3
"""android-auto-usb (docs/ANDROID-AUTO.md "Wired"): Android Auto over USB with no phone. This machine is both ends of one USB cable:
- the phone side: `apklayer car usb on` (bridge/aoa/apklayer-aoa as root: a configfs gadget with a FunctionFS function on the test host's only USB device
  controller, usbip's virtual one, usbip-vudc) and the hub's accessory support (HubUsbAccessory, ShadowHostUsbManager.openAccessory) under AARE (unmodified);
- the car: tests/vm/aoa-car.c (libusb on the host side of the same cable, through usbip's vhci-hcd): the AOA probe, strings, START, the re-enumeration as
  18d1:2d00, then the bulk endpoints relayed to a TCP port that AARE's JVM desktop head unit connects to. The car shim is a TEST SHIM (a real head unit
  speaks AAP over the endpoints itself; the bytes are the same); the usbip session is attached again after START by the shim (usbip's virtual controller drops it
  when the gadget unbinds; a real port re-enumerates by itself).
Needs sudo -n, the usbip tools (linux-tools-generic), libusb-1.0-0-dev and gcc, java and ffmpeg; AARE from data/downloads.json as tests/vm/android-auto.py."""
import glob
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
ENV = dict(instance.ENV)
CACHE = Path(os.environ.get('XDG_CACHE_HOME', Path.home() / '.cache')) / 'apklayer' / 'aare'
APPLOG = Path(instance.LOGDIR, 'app-%s.log' % PKG)
HUBLOG = Path(instance.LOGDIR, 'hub.log')
PORT = 5281
RUN = Path(ENV['XDG_RUNTIME_DIR'])
SOCK = RUN / ('apklayer-aoa-%s.sock' % instance.INSTANCE)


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


assert shutil.which('java') and shutil.which('ffmpeg') and shutil.which('gcc') and shutil.which('usbip'), 'needs java, ffmpeg, gcc, usbip (apt: linux-tools-generic) and libusb-1.0-0-dev'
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
car = instance.OUT / 'aoa-car'
sh('gcc', '-O2', '-o', str(car), 'tests/vm/aoa-car.c', '-lusb-1.0', '-lpthread')
daemon = Path(ENV['APKLAYER_NATIVE']) / 'bin/apklayer-aoa'
assert daemon.exists(), 'apklayer-aoa is not built into %s' % daemon

SUDO = ['sudo', '-n']
# Ubuntu's /usr/bin/usbip* wrappers refuse a kernel without its own linux-tools (xanmod): any installed linux-tools' binaries work
USBIP, USBIPD = (max(glob.glob('/usr/lib/linux-tools/*/' + t), default=t) for t in ('usbip', 'usbipd'))
for module in ('libcomposite', 'usb_f_fs', 'usbip-vudc', 'vhci-hcd'): sh(*SUDO, 'modprobe', module)
pidfile = '/run/apklayer-aoa-test-usbipd.pid'
if not Path(pidfile).exists(): sh(*SUDO, USBIPD, '-D', '--device', '--pid', pidfile)
instance.stop()
HUBLOG.unlink(missing_ok=True)
cli('install', str(apk))
app = carp = hu = None
try:
    # the phone side: the daemon through the CLI (what a user runs), the app that will get the accessory
    cli('car', 'usb', 'on')
    wait(SOCK.exists, 10, 'the daemon socket %s' % SOCK)
    app = subprocess.Popen(['bin/apklayer', 'run', PKG], env=ENV, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, start_new_session=True)
    threading.Thread(target=lambda: [None for _ in app.stdout], daemon=True).start()
    wait(lambda: HUBLOG.exists() and APPLOG.exists(), 60, 'AARE and the hub started')
    assert cli('car', 'usb', 'status').strip() == 'car-usb\ton'
    print('PASS the daemon runs (apklayer car usb on), AARE started', flush=True)

    carlog = instance.OUT / 'car.log'
    answered = []

    def plug():
        """One cable plugged in: the car (the probe and START need the phone's controller attached to the host side first), then the attach offer
        (a dialog as UsbConfirmActivity) answered: the hub starts AARE's UsbAccessoryActivity with the permission, which opens the accessory."""
        global carp
        sh(*SUDO, USBIP, 'attach', '-r', '127.0.0.1', '-d', 'usbip-vudc.0')
        carp = subprocess.Popen(SUDO + ['env', 'AOA_CAR_USBIP=' + USBIP, str(car), str(PORT)], stdout=open(carlog, 'w'), stderr=subprocess.STDOUT, start_new_session=True)
        wait(lambda: 'accessory 18d1:2d00 attached' in carlog.read_text(), 40, 'the car sees the accessory 18d1:2d00')
        text = carlog.read_text()
        assert 'AOA protocol 2' in text and 'strings and START sent' in text, text
        print('PASS car: AOA protocol 2 answered, strings and START sent, re-enumerated as 18d1:2d00', flush=True)
        n = len(answered)

        def answer():
            end = time.monotonic() + 60
            while time.monotonic() < end and len(answered) == n:
                hub = HUBLOG.read_text(errors='replace').split('\n') if HUBLOG.exists() else []
                shown = [l for l in hub if 'dialog shown:' in l and ' to handle ' in l]
                if len(shown) > n:
                    xy = shown[n].split(' yes=')[1].split()[0]
                    for attempt in range(20):
                        try: instance.inject('apklayer.installer', 'click:' + xy); answered.append(shown[n]); return
                        except AssertionError as missing:
                            if 'no such window' not in str(missing): raise
                            time.sleep(0.5)
                time.sleep(0.3)
        threading.Thread(target=answer, daemon=True).start()
        wait(lambda: len(answered) > n, 60, 'the attach offer dialog')
        wait(lambda: HUBLOG.read_text(errors='replace').count('opened the accessory') > n, 60, 'AARE opens the accessory')
        hub = HUBLOG.read_text(errors='replace')
        assert re.search(r'usb: accessory attached', hub) and 'the accessory opens net.prototux.aare/' in hub, hub[-800:]
        print('PASS hub: accessory attached, the attach offer opened AARE, openAccessory handed it the byte stream', flush=True)

    def unplug():
        subprocess.run(SUDO + ['kill', '--', '-%d' % carp.pid], capture_output=True)
        carp.wait()
        subprocess.run(SUDO + ['sh', '-c', 'for p in $(%s port | sed -n "s/^Port \\([0-9]*\\):.*/\\1/p"); do %s detach -p $p; done' % (USBIP, USBIP)], capture_output=True)
        cli('car', 'usb', 'off')
        wait(lambda: not SOCK.exists(), 10, 'the daemon ended')
        cli('car', 'usb', 'on')
        wait(SOCK.exists, 10, 'the daemon socket again')
        time.sleep(1)  # the hub's inotify watch connects to the new socket

    def trust():  # the pinned head-unit certificate, tapped once on AARE's home screen
        r = subprocess.run(['bin/apklayer', 'ui', 'wait', PKG, 'timeout=60000', 'text~=Trust this'], env=ENV, capture_output=True)
        if r.returncode == 0: subprocess.run(['bin/apklayer', 'ui', 'tap', PKG, 'text~=Trust this'], env=ENV, capture_output=True)
    threading.Thread(target=trust, daemon=True).start()
    out = ''
    for attempt in range(2):  # the first session pins the head unit's new certificate (AARE refuses until the tap above, and ends the session): the cable is replugged
        plug()
        hu = subprocess.Popen([str(headunit), '--headless', str(shots), '--res', '800x480', '--port', str(PORT), '--script', 'key:4@12 bye@16'], env=ENV, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        try: out = hu.communicate(timeout=60)[0]
        except subprocess.TimeoutExpired:
            hu.kill(); out = hu.communicate()[0]
        print(out[-1200:], flush=True)
        if re.search(r'Authenticated \(TLS', out): break
        unplug()
    for pattern in (r'Phone speaks protocol 1\.7', r'Authenticated \(TLS', r'Connected to ', r'video started 800x480'):
        assert re.search(pattern, out), 'head unit: no %r' % pattern
    print('PASS head unit over USB: AAP version, TLS, authenticated, connected, video started 800x480', flush=True)
    log = APPLOG.read_text(errors='replace')
    assert 'channel 1 (video) open' in log and re.search(r'AareVideoEnc: encoder c2\.android\.avc\.encoder 800x480@30', log), 'app: video channel/encoder'
    assert re.search(r'AareSession: input key: code=4 down=true', log), 'the head unit key did not arrive over USB'
    print('PASS app: video channel open and encoder started, the head unit key arrived, all over the accessory endpoints', flush=True)
    pngs = sorted(shots.glob('*.png'))
    assert pngs, 'the head unit wrote no snapshot'

    def average(png):
        raw = subprocess.run(['ffmpeg', '-v', 'error', '-i', str(png), '-vf', 'scale=1:1', '-f', 'rawvideo', '-pix_fmt', 'rgb24', '-'], capture_output=True).stdout
        return tuple(raw[:3]) if len(raw) >= 3 else (0, 0, 0)
    assert any(max(average(f)) > 12 for f in pngs), 'every decoded head unit frame is black'
    print('PASS video: the head unit decoded a non-black frame of AARE\'s car screen over USB', flush=True)
    daemon_log = Path(os.environ.get('XDG_DATA_HOME', Path.home() / '.local/share'), 'apklayer', instance.INSTANCE, 'aoa.log')
    dlog = daemon_log.read_text(errors='replace') if daemon_log.exists() else ''
    print(dlog, flush=True)
    for want in ('SEND_STRING 0 = Android', 'SEND_STRING 1 = Android Auto', 'SEND_STRING 5 = HU-0001', 'START: re-enumerating as 18d1:2d00', 'accessory enabled'):
        assert want in dlog, 'daemon log: no %r' % want
    print('PASS daemon: GET_PROTOCOL, the six strings and START captured on ep0, accessory enabled', flush=True)
finally:
    subprocess.run(['bin/apklayer', 'stop', PKG], env=ENV, capture_output=True)
    if carp is not None:
        subprocess.run(SUDO + ['kill', '--', '-%d' % carp.pid], capture_output=True)
        carp.wait()
    subprocess.run(['bin/apklayer', 'car', 'usb', 'off'], env=ENV, capture_output=True)
    instance.stop()
    if app is not None and app.poll() is None: os.killpg(app.pid, signal.SIGKILL)
    if app is not None: app.wait()
    subprocess.run(SUDO + ['sh', '-c', 'for p in $(%s port | sed -n "s/^Port \\([0-9]*\\):.*/\\1/p"); do %s detach -p $p; done' % (USBIP, USBIP)], capture_output=True)
    shutil.rmtree(hu_dir, ignore_errors=True)
