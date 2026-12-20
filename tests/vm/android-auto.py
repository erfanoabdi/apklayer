#!/usr/bin/env python3
"""android-auto (docs/ANDROID-AUTO.md): AARE 1.6.0 (GPL-3, an unmodified Android Auto phone side) runs as an apklayer app and talks AAP to its desktop head unit
(JVM, headless) over loopback TCP: version, TLS, trust of the head unit's certificate, service discovery, video channel open, H.264 encoder started
(MediaCodec Surface input, c2.android.avc.encoder), a head-unit key press arriving in the app. hello.encsurface: the encoder alone (canvas frames, encoded).
The car screen is a Presentation on a VirtualDisplay composed by SurfaceFlinger into the encoder's Surface (HostVirtualDisplays): a non-black decoded frame at the head unit is asserted.
The test files come from data/downloads.json ("aare"), cached in $XDG_CACHE_HOME/apklayer/aare (sha256 checked); the head unit needs java and ffmpeg."""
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
import urllib.request
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'lib'))
import instance  # noqa: E402  (changes into the repo root)
PKG = 'net.prototux.aare'
ENV = dict(instance.ENV)
CACHE = Path(os.environ.get('XDG_CACHE_HOME', Path.home() / '.cache')) / 'apklayer' / 'aare'
APPLOG = Path(instance.LOGDIR, 'app-%s.log' % PKG)


def cli(*args, ok=True, timeout=120):
    r = subprocess.run(['bin/apklayer', *args], env=ENV, capture_output=True, text=True, timeout=timeout)
    assert (r.returncode == 0) == ok, 'apklayer %s: exit %d %s' % (' '.join(args), r.returncode, r.stderr[-300:])
    return r.stdout


def fetch(entry):
    """The cached file of a downloads.json entry, downloaded and checked on first use."""
    f = CACHE / entry['url'].rsplit('/', 1)[1]
    if not f.exists():
        CACHE.mkdir(parents=True, exist_ok=True)
        urllib.request.urlretrieve(entry['url'], f.with_suffix('.part'))
        f.with_suffix('.part').rename(f)
    assert hashlib.sha256(f.read_bytes()).hexdigest() == entry['sha256'], 'sha256 of %s' % f
    return f


assert shutil.which('java') and shutil.which('ffmpeg'), 'the head unit needs java and ffmpeg (apt install ffmpeg openjdk-25-jre-headless)'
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

cli('install', str(apk))
data = Path(os.environ.get('XDG_DATA_HOME', Path.home() / '.local/share')) / 'apklayer' / instance.INSTANCE / 'app-data' / PKG / 'app'
app = None
try:
    # AARE's head unit server on loopback TCP (settings "hu_server", "hu_server_localhost"): a plain TCP client, no root bridge, no adb
    prefs = data / 'shared_prefs' / 'settings.xml'
    prefs.parent.mkdir(parents=True, exist_ok=True)
    text = prefs.read_text() if prefs.exists() else "<?xml version='1.0' encoding='utf-8' standalone='yes' ?>\n<map>\n</map>\n"
    for key in ('hu_server', 'hu_server_localhost'):
        if 'name="%s"' % key not in text: text = text.replace('<map>', '<map>\n    <boolean name="%s" value="true" />' % key, 1)
    prefs.write_text(text)
    app = subprocess.Popen(['bin/apklayer', 'run', PKG], env=ENV, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, start_new_session=True)
    threading.Thread(target=lambda: [None for _ in app.stdout], daemon=True).start()
    instance.wait_file(APPLOG, 'head unit server listening on @aare_hu (adb) and TCP 5277 (localhost)', 90)
    print('PASS AARE runs, head unit server listening on TCP 5277', flush=True)

    def trust():  # the pinned head-unit certificate: tapped once (AARE asks on its home screen), kept in the settings afterwards
        r = subprocess.run(['bin/apklayer', 'ui', 'wait', PKG, 'timeout=25000', 'text~=Trust this'], env=ENV, capture_output=True)
        if r.returncode == 0: subprocess.run(['bin/apklayer', 'ui', 'tap', PKG, 'text~=Trust this'], env=ENV, capture_output=True)
    threading.Thread(target=trust, daemon=True).start()
    # key:4 = BACK from the car; bye ends the session (the head unit does not exit by itself)
    p = subprocess.Popen([str(headunit), '--headless', str(shots), '--res', '800x480', '--script', 'key:4@12 bye@16'], env=ENV, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    try: out = p.communicate(timeout=45)[0]
    except subprocess.TimeoutExpired:
        p.kill(); out = p.communicate()[0]
    print(out[-1500:], flush=True)
    for pattern in (r'Phone speaks protocol 1\.7', r'Authenticated \(TLS', r'Connected to ', r'video started 800x480'):
        assert re.search(pattern, out), 'head unit: no %r' % pattern
    print('PASS head unit: AAP version, TLS, authenticated, connected, video started 800x480', flush=True)
    log = APPLOG.read_text(errors='replace')
    assert 'channel 1 (video) open' in log and 'video focus: projected' in log, 'app: video channel/focus'
    assert re.search(r'AareVideoEnc: encoder c2\.android\.avc\.encoder 800x480@30', log), 'the H.264 Surface encoder did not start'
    assert not list((data.parent.parent.parent.parent / 'apps' / PKG).glob('hs_err*')), 'AARE crashed (hs_err)'
    assert app.poll() is None, 'AARE ended'
    print('PASS app: video channel open, c2.android.avc.encoder started on an input Surface, no crash', flush=True)
    assert re.search(r'AareSession: input key: code=4 down=true', log), 'the head unit key did not arrive'
    print('PASS input: the head unit key press (BACK) arrived in the app', flush=True)
    # decoded video at the head unit: its snapshots of the last frame; the average colour of one (ffmpeg scales it to a pixel) must not be black
    pngs = sorted(shots.glob('*.png'))
    assert pngs, 'the head unit wrote no snapshot'
    def average(png):
        raw = subprocess.run(['ffmpeg', '-v', 'error', '-i', str(png), '-vf', 'scale=1:1', '-f', 'rawvideo', '-pix_fmt', 'rgb24', '-'], capture_output=True).stdout
        return tuple(raw[:3]) if len(raw) >= 3 else (0, 0, 0)
    colours = [average(f) for f in pngs]
    print('INFO video: %d head unit snapshots, average colours %s' % (len(pngs), colours[-3:]), flush=True)
    assert any(max(c) > 12 for c in colours), 'every decoded head unit frame is black'
    print('PASS video: the head unit decoded a non-black frame of AARE\'s car screen (Presentation on a VirtualDisplay into the encoder)', flush=True)
finally:
    subprocess.run(['bin/apklayer', 'stop', PKG], env=ENV, capture_output=True)
    instance.stop()
    if app is not None and app.poll() is None: os.killpg(app.pid, signal.SIGKILL)
    if app is not None: app.wait()
    shutil.rmtree(hu_dir, ignore_errors=True)

# the encoder alone: configure refused with the device's error, a second configure, 90 canvas frames encoded
enc = subprocess.Popen(['bin/apklayer', 'run', 'hello.encsurface'], env=ENV, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, start_new_session=True)
timer = threading.Timer(90, lambda: os.killpg(enc.pid, signal.SIGKILL))  # the app has no end of its own: ended at its last line
timer.start()
lines = []
for line in enc.stdout:
    if '[encsurface]' in line: lines.append(line.rstrip()); print(lines[-1], flush=True)
    if '[encsurface] end' in line: break
timer.cancel()
subprocess.run(['bin/apklayer', 'stop', 'hello.encsurface'], env=ENV, capture_output=True)
instance.stop()
if enc.poll() is None: os.killpg(enc.pid, signal.SIGKILL)
enc.wait()
assert any(re.search(r'\[encsurface\] PASS canvas frames=90 ', l) for l in lines), 'encoder frames'
print('PASS encoder: H.264 Surface input, 90 frames encoded, prepend-header refusal as on a device', flush=True)
left = instance.mine('[a]pklayer.host.Main|[b]tload|[a]pklayer-shell')
assert not left, left
