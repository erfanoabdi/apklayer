#!/usr/bin/env python3
"""android-auto-wireless-phone (docs/ANDROID-AUTO.md "Wireless on a real phone"): the PHONE half of wireless Android Auto on real hardware (the car half:
aaw_car_bluez.py and the head unit on another machine). Runs AARE, trusts the head unit's certificate when asked, holds until SECONDS or /tmp/aa-wireless-done.
Bluetooth pairing and the restore of the phone's Wi-Fi are the caller's."""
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
DONE = Path('/tmp/aa-wireless-done')
SECONDS = int(sys.argv[1]) if len(sys.argv) > 1 else 180
apk = aare.fetch(json.loads(Path('data/downloads.json').read_text())['aare']['apk'])
DONE.unlink(missing_ok=True)
instance.stop()
Path(instance.LOGDIR, 'hub.log').unlink(missing_ok=True)
aare.cli('install', str(apk))
app = None
try:
    app = aare.start_app(tuple(os.environ.get('AA_SETTINGS', 'hu_server,hu_server_localhost').split(',')))  # hu_server alone: a head unit elsewhere on the network
    print('PASS phone: AARE running', flush=True)
    end = time.monotonic() + SECONDS
    while time.monotonic() < end and not DONE.exists(): time.sleep(1)
finally:
    subprocess.run(['bin/apklayer', 'stop', aare.PKG], env=aare.ENV, capture_output=True)
    instance.stop()
    if app is not None and app.poll() is None: os.killpg(app.pid, signal.SIGKILL)
    if app is not None: app.wait()
    DONE.unlink(missing_ok=True)
