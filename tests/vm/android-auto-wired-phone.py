#!/usr/bin/env python3
"""android-auto-wired-phone (docs/ANDROID-AUTO.md "Wired on a real cable"): the PHONE half of Android Auto over a real USB cable (a Halium/Ubuntu Touch phone whose USB
port is cabled to a host that runs tests/vm/android-auto-wired-car.py). `apklayer car usb on --take` switches the phone's own UDC to the accessory gadget (the
previous gadget, e.g. usb-moded's or the porting aid's ECM, is bound again by `car usb off`, also in the finally), AARE runs with its loopback head-unit server,
(On a phone in use give XDG_RUNTIME_DIR a directory of its own, with links to the compositor's socket and the bus: the hub's dialog then goes to a shell of this test, which takes its input. AA_DAEMON_EXTERNAL=1: a root session started `apklayer-aoa --take` itself, for a phone user without sudo -n: the script then neither starts nor stops it) the hub's attach offer (UsbConfirmActivity) is answered, and the script holds the session for SECONDS (default 90) or until /tmp/aa-wired-done exists. Needs root or sudo -n."""
import json
import os
from pathlib import Path
import signal
import subprocess
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'lib'))
import instance  # noqa: E402
import aare  # noqa: E402
EXTERNAL = bool(os.environ.get('AA_DAEMON_EXTERNAL'))
DONE = Path('/tmp/aa-wired-done')
SECONDS = int(sys.argv[1]) if len(sys.argv) > 1 else 90
HUBLOG = Path(instance.LOGDIR, 'hub.log')
SOCK = Path(aare.ENV['XDG_RUNTIME_DIR']) / ('apklayer-aoa-%s.sock' % instance.INSTANCE)
cli = aare.cli
apk = aare.fetch(json.loads(Path('data/downloads.json').read_text())['aare']['apk'])
DONE.unlink(missing_ok=True)
instance.stop()
HUBLOG.unlink(missing_ok=True)
cli('install', str(apk))
app = None
try:
    if not EXTERNAL: cli('car', 'usb', 'on', '--take')
    end = time.monotonic() + 15
    while not SOCK.exists() and time.monotonic() < end: time.sleep(0.3)
    assert SOCK.exists(), 'no daemon socket'
    app = aare.start_app()
    print('PASS phone: gadget taken (car usb on --take), AARE running', flush=True)
    answered = 0
    end = time.monotonic() + SECONDS
    while time.monotonic() < end and not DONE.exists():
        hub = HUBLOG.read_text(errors='replace').split('\n') if HUBLOG.exists() else []
        shown = [l for l in hub if 'dialog shown:' in l and ' to handle ' in l]
        if len(shown) > answered:
            try:
                instance.inject('apklayer.installer', 'click:' + shown[answered].split(' yes=')[1].split()[0])
                answered += 1
                print('PASS phone: the attach offer answered yes', flush=True)
            except AssertionError as missing:
                if 'no such window' not in str(missing): raise
        time.sleep(0.5)
    hub = HUBLOG.read_text(errors='replace') if HUBLOG.exists() else ''
    print('hub: accessory attached=%s opened=%s' % ('usb: accessory attached' in hub, hub.count('opened the accessory')), flush=True)
    print(aare.APPLOG.read_text(errors='replace')[-1500:] if aare.APPLOG.exists() else 'no app log', flush=True)
finally:
    subprocess.run(['bin/apklayer', 'stop', aare.PKG], env=aare.ENV, capture_output=True)
    if not EXTERNAL: subprocess.run(['bin/apklayer', 'car', 'usb', 'off'], env=aare.ENV, capture_output=True)
    instance.stop()
    if app is not None and app.poll() is None: os.killpg(app.pid, signal.SIGKILL)
    if app is not None: app.wait()
    DONE.unlink(missing_ok=True)
