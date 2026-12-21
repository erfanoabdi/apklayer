"""Shared by the android-auto groups (docs/ANDROID-AUTO.md): AARE's APK and desktop head unit from data/downloads.json ("aare", sha256 checked, cached in
$XDG_CACHE_HOME/apklayer/aare), AARE started with its loopback head-unit server, the head unit's certificate trusted, the headless head unit run.
Imports tests/lib/instance.py (the instance of the group: ENV, OUT, LOGDIR)."""
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import threading
import time
import urllib.request
import zipfile

import instance

PKG = 'net.prototux.aare'
ENV = dict(instance.ENV)
CACHE = Path(os.environ.get('XDG_CACHE_HOME', Path.home() / '.cache')) / 'apklayer' / 'aare'
APPLOG = Path(instance.LOGDIR, 'app-%s.log' % PKG)
DATA = Path(os.environ.get('XDG_DATA_HOME', Path.home() / '.local/share')) / 'apklayer' / instance.INSTANCE / 'app-data' / PKG / 'app'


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


def prepare():
    """Installs AARE; returns (the head unit's launcher, the folder of its snapshots, the folder it was unpacked in)."""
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
    return headunit, shots, hu_dir


def start_app(booleans=('hu_server', 'hu_server_localhost')):
    """AARE with its head unit server on loopback TCP (settings "hu_server", "hu_server_localhost": a plain TCP client, no root bridge, no adb)
    and any more boolean settings; waits for the server; the head unit's certificate is trusted on AARE's home screen once it asks."""
    prefs = DATA / 'shared_prefs' / 'settings.xml'
    prefs.parent.mkdir(parents=True, exist_ok=True)
    text = prefs.read_text() if prefs.exists() else "<?xml version='1.0' encoding='utf-8' standalone='yes' ?>\n<map>\n</map>\n"
    for key in booleans:
        if 'name="%s"' % key not in text: text = text.replace('<map>', '<map>\n    <boolean name="%s" value="true" />' % key, 1)
    prefs.write_text(text)
    app = subprocess.Popen(['bin/apklayer', 'run', PKG], env=ENV, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, start_new_session=True)
    threading.Thread(target=lambda: [None for _ in app.stdout], daemon=True).start()
    instance.wait_file(APPLOG, 'head unit server listening on @aare_hu (adb) and TCP 5277 (localhost)', 90)

    def trust():
        r = subprocess.run(['bin/apklayer', 'ui', 'wait', PKG, 'timeout=60000', 'text~=Trust this'], env=ENV, capture_output=True)
        if r.returncode == 0: subprocess.run(['bin/apklayer', 'ui', 'tap', PKG, 'text~=Trust this'], env=ENV, capture_output=True)
    threading.Thread(target=trust, daemon=True).start()
    return app


def run_headunit(headunit, shots, *args, timeout=60, stamps=None, env=None):
    """The headless head unit (800x480 unless --res is given) until it ends or `timeout`; its output. `stamps`: a dict that gets the time.time() of
    each output line containing one of its keys (e.g. 'script: tap'), as it arrives."""
    p = subprocess.Popen([str(headunit), '--headless', str(shots), *(args if '--res' in args else ('--res', '800x480') + args)], env=env or ENV,
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    lines = []

    def read():
        for line in p.stdout:
            lines.append(line)
            for key in stamps or ():
                if key in line and stamps[key] is None: stamps[key] = time.time()
    t = threading.Thread(target=read, daemon=True)
    t.start()
    try: p.wait(timeout=timeout)
    except subprocess.TimeoutExpired: p.kill(); p.wait()
    t.join(5)
    return ''.join(lines)


def gray(png, crop=None):
    """The raw 8-bit grey pixels of a snapshot (ffmpeg), `crop` = 'w:h:x:y'."""
    return subprocess.run(['ffmpeg', '-v', 'error', '-i', str(png), '-vf', ('crop=%s,' % crop if crop else '') + 'format=gray', '-f', 'rawvideo', '-'],
                          capture_output=True).stdout


def difference(a, b):
    """The mean absolute difference (0..255) of two equally long raw grey images."""
    assert a and len(a) == len(b), 'snapshots of different sizes'
    return sum(abs(x - y) for x, y in zip(a, b)) / len(a)


def finish(app, hu_dir):
    """Stops AARE and the instance, removes the head unit's files."""
    import signal
    subprocess.run(['bin/apklayer', 'stop', PKG], env=ENV, capture_output=True)
    instance.stop()
    if app is not None and app.poll() is None: os.killpg(app.pid, signal.SIGKILL)
    if app is not None: app.wait()
    shutil.rmtree(hu_dir, ignore_errors=True)
