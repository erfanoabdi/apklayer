#!/usr/bin/env python3
"""android-auto-wired-car (docs/ANDROID-AUTO.md "Wired on a real cable"): the CAR half, on a host whose USB port is cabled to the phone running
tests/vm/android-auto-wired-phone.py. Usage: android-auto-wired-car.py <vid:pid of the phone's accessory gadget, 1d6b:0104>. The libusb shim
(tests/vm/aoa-car.c, root: sudo -n) probes and switches ONLY that device (AOA requests 51/52/53), waits for the re-enumeration as 18d1:2d00 and relays the bulk
endpoints to a local TCP port; AARE's desktop head unit (java; ffmpeg decodes) connects, with a tap and a key sent."""
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import time
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'lib'))
import aare  # noqa: E402  (changes into the repo root)
VIDPID, PORT = sys.argv[1], 5281
work = Path(tempfile.mkdtemp(prefix='aa-wired-car-'))
hu_zip = aare.fetch(json.loads(Path('data/downloads.json').read_text())['aare']['headunit'])
zipfile.ZipFile(hu_zip).extractall(work / 'hu')
headunit = next((work / 'hu').glob('*/bin/aare-headunit'))
headunit.chmod(0o755)
shots = work / 'shots'
shots.mkdir()
car = work / 'aoa-car'
subprocess.run(['gcc', '-O2', '-o', str(car), 'tests/vm/aoa-car.c', '-lusb-1.0', '-lpthread'], check=True)
log = work / 'car.log'
carp = subprocess.Popen(['sudo', '-n', str(car), str(PORT), VIDPID], stdout=open(log, 'w'), stderr=subprocess.STDOUT, start_new_session=True)
try:
    end = time.monotonic() + 60
    while time.monotonic() < end and 'accessory 18d1:2d00 attached' not in log.read_text(): time.sleep(0.3)
    text = log.read_text()
    assert 'AOA protocol 2' in text and 'strings and START sent' in text and 'accessory 18d1:2d00 attached' in text, text
    print('PASS car: AOA protocol 2 answered, strings and START sent (real cable), re-enumerated as 18d1:2d00', flush=True)
    time.sleep(8)  # the phone's side answers the attach offer, AARE opens the accessory
    for attempt in range(2):  # AARE refuses a new head-unit certificate once, until "Trust" is tapped on the phone
        p = subprocess.Popen([str(headunit), '--headless', str(shots), '--route', 'none', '--res', '800x480', '--port', str(PORT), '--script', 'tap:400,240@12 key:4@16 bye@22'],
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        try: out = p.communicate(timeout=60)[0]
        except subprocess.TimeoutExpired:
            p.kill(); out = p.communicate()[0]
        print(out[-1500:], flush=True)
        if 'video started' in out: break
    print(log.read_text()[-600:], flush=True)
    for pattern in (r'Phone speaks protocol 1\.7', r'Authenticated \(TLS', r'video started 800x480'):
        assert re.search(pattern, out), 'head unit: no %r' % pattern
    print('PASS head unit over the real cable: AAP version, TLS, video started 800x480', flush=True)

    def average(png):
        raw = subprocess.run(['ffmpeg', '-v', 'error', '-i', str(png), '-vf', 'scale=1:1', '-f', 'rawvideo', '-pix_fmt', 'rgb24', '-'], capture_output=True).stdout
        return tuple(raw[:3]) if len(raw) >= 3 else (0, 0, 0)
    pngs = sorted(shots.glob('*.png'))
    assert pngs and any(max(average(f)) > 12 for f in pngs), 'no non-black decoded frame (%d snapshots)' % len(pngs)
    print('PASS video: non-black decoded frame of AARE\'s car screen over the real cable (%d snapshots)' % len(pngs), flush=True)
    shutil.copy(pngs[-1], Path.home() / 'aa-wired-last.png')
finally:
    subprocess.run(['sudo', '-n', 'kill', '--', '-%d' % carp.pid], capture_output=True)
    carp.wait()
    shutil.rmtree(work, ignore_errors=True)
