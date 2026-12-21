#!/usr/bin/env python3
"""android-auto-audio (docs/ANDROID-AUTO.md "Audio"): another app of the phone plays a 440 Hz sine (hello.tone, AudioTrack, USAGE_MEDIA); AARE captures the phone's playback
and sends it to the car as AAP media audio; the headless head unit plays it (javax.sound). No speaker is involved: a private PipeWire daemon (its own runtime dir, as
audio-swap.py) has two null sinks, `aaud_phone` (the instance's audio HAL plays there, and its capture reads that sink's monitor: APKLAYER_AUDIO_TARGET/_IN) and `aaud_car`
(the private server's default: the head unit's ALSA output lands there). parec on aaud_car's monitor is the car's loudspeaker; zero crossings and a Goertzel filter give
its frequency. Needs java, ffmpeg, pipewire, wireplumber, pipewire-pulse (the private daemon) and pactl/parec."""
import array
import math
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import threading
import xml.etree.ElementTree as ET
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'lib'))
import aare  # noqa: E402

work = Path(tempfile.mkdtemp(prefix='apklayer-aaud-'))
PHONE, CAR, RATE = 'aaud_phone', 'aaud_car', 48000
server = dict(os.environ, PIPEWIRE_RUNTIME_DIR=str(work), XDG_RUNTIME_DIR=str(work), PULSE_RUNTIME_PATH=str(work), DBUS_SESSION_BUS_ADDRESS='unix:path=%s/bus' % work)  # a private bus: WirePlumber ends without one
procs = []
pulse = ['--server', 'unix:' + str(work / 'native')]


def until(condition, what, seconds=30):
    end = time.monotonic() + seconds
    while not condition():  # each check is a process start: no sleep
        assert time.monotonic() < end, 'timed out: ' + what


def pactl(*args):
    r = subprocess.run(['pactl', *pulse, *args], env=server, capture_output=True, text=True)
    assert r.returncode == 0, 'pactl %s: %s' % (' '.join(args), r.stderr)
    return r.stdout


def goertzel(samples, hz):
    c = 2 * math.cos(2 * math.pi * hz / RATE)
    a = b = 0.0
    for v in samples:
        a, b = v + c * a - b, a
    return a * a + b * b - c * a * b


def crossings_hz(samples):
    """Frequency from the rising zero crossings of the loudest second (a clean sine; the first crossing's phase does not matter)."""
    rising = [i for i in range(1, len(samples)) if samples[i - 1] < 0 <= samples[i]]
    return (len(rising) - 1) * RATE / (rising[-1] - rising[0]) if len(rising) > 2 else 0.0


headunit = shots = hu_dir = app = tone = recorder = None
pcm, phone_pcm = bytearray(), bytearray()
try:
    procs.append(subprocess.Popen(['dbus-daemon', '--session', '--address=unix:path=%s/bus' % work, '--nofork', '--nopidfile'], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, start_new_session=True))
    until(lambda: (work / 'bus').exists(), 'the private D-Bus')
    # WirePlumber on a copy of its configuration without the device monitors (ALSA, Bluetooth, V4L2, libcamera): it must not touch the machine's sound card, BlueZ or cameras
    shutil.copytree('/usr/share/wireplumber', work / 'wp')
    shutil.rmtree(work / 'wp/bluetooth.lua.d')
    (work / 'wp/bluetooth.lua.d').mkdir()
    (work / 'wp/bluetooth.lua.d/00-none.lua').write_text('-- no Bluetooth in the private server\n')
    for monitor in ('alsa', 'libcamera', 'v4l2'):
        for part in ('30-%s-monitor', '50-%s-config'): (work / 'wp/main.lua.d' / (part % monitor + '.lua')).unlink()
    enable = work / 'wp/main.lua.d/90-enable-all.lua'
    enable.write_text(''.join(l for l in enable.read_text().splitlines(True) if '_monitor.enable()' not in l))
    server.update(WIREPLUMBER_CONFIG_DIR=str(work / 'wp'), WIREPLUMBER_DATA_DIR=str(work / 'wp'))
    for name in ('pipewire', 'wireplumber', 'pipewire-pulse'):  # WirePlumber links the streams
        procs.append(subprocess.Popen([name], env=server, stdout=(work / (name + '.log')).open('wb'), stderr=subprocess.STDOUT, start_new_session=True))
    until(lambda: subprocess.run(['pactl', *pulse, 'info'], env=server, capture_output=True).returncode == 0, 'the private server\'s pulse socket')
    for sink in (PHONE, CAR): pactl('load-module', 'module-null-sink', 'sink_name=' + sink, 'rate=%d' % RATE, 'channels=2')
    subprocess.run(['pw-metadata', '-n', 'default', '0', 'default.configured.audio.sink', '{"name":"%s"}' % CAR], env=server, check=True, capture_output=True)  # pactl cannot without D-Bus
    def record(sink, buffer):  # parec of a sink's monitor: what that sink was sent
        p = subprocess.Popen(['parec', *pulse, '--device=%s.monitor' % sink, '--format=s16le', '--rate=%d' % RATE, '--channels=2', '--latency-msec=20', '--raw'],
                             env=server, stdout=subprocess.PIPE, stderr=subprocess.PIPE, start_new_session=True)
        threading.Thread(target=lambda: [buffer.extend(c) for c in iter(lambda: p.stdout.read(4096), b'')], daemon=True).start()
        procs.append(p)
        return p
    recorder = record(CAR, pcm)
    record(PHONE, phone_pcm)
    print('PASS private PipeWire server with null sinks %s (phone) and %s (car, the default)' % (PHONE, CAR), flush=True)
    # what the instance (audio HAL) and the head unit use: the private server only, the phone plays into aaud_phone and records its monitor
    aare.ENV.update(PIPEWIRE_RUNTIME_DIR=str(work), PULSE_SERVER='unix:' + str(work / 'native'), APKLAYER_AUDIO_TARGET=PHONE, APKLAYER_AUDIO_TARGET_IN=PHONE)
    headunit, shots, hu_dir = aare.prepare()
    app = aare.start_app()
    print('PASS AARE runs, head unit server listening on TCP 5277', flush=True)
    ui = lambda *a, **k: aare.cli('ui', *a[:1], aare.PKG, *a[1:], **k)
    ui('wait', 'timeout=30000', 'text~=Car audio')
    ui('tap', 'text~=Car audio')  # the home screen's check row opens the audio page
    for _ in range(6):  # the page is a scrolling list: the row is below the fold
        if subprocess.run(['bin/apklayer', 'ui', 'wait', aare.PKG, 'timeout=1500', 'text~=Screen-capture permission'], env=aare.ENV, capture_output=True).returncode == 0: break
        ui('swipe', '160', '450', '160', '120')
    dump = work / 'ui.xml'  # the row's button is the "Set up" below its title; a flinging list is looked at until it stands still
    def button():
        ui('dump', '-o', str(dump))
        nodes = [(n.get('text'), [int(v) for v in re.findall(r'\d+', n.get('bounds'))]) for n in ET.parse(dump).iter('node') if n.get('text')]
        title = next(b for t, b in nodes if t == 'Screen-capture permission')
        b = next(b for t, b in nodes if t == 'Set up' and b[1] > title[3])
        return (b[0] + b[2]) // 2, (b[1] + b[3]) // 2
    x, y = button()
    for _ in range(10):
        again = button()
        if again == (x, y): break
        x, y = again
    for attempt in range(3):  # the first touch on a list that has just scrolled may only stop it
        ui('tap', str(x), str(y))  # the consent: apklayer answers it (HostProjection) and AARE enables car audio
        try: aare.instance.wait_file(aare.APPLOG, 'car audio enabled', 5); break
        except AssertionError: assert attempt < 2, 'no screen-capture consent after 3 taps at %d,%d' % (x, y)
    print('PASS the screen-capture consent was answered, AARE: car audio enabled', flush=True)
    ui('back')
    tone = subprocess.Popen(['bin/apklayer', 'run', 'hello.tone'], env=aare.ENV, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, start_new_session=True)
    aare.instance.wait_file(Path(aare.instance.LOGDIR, 'app-hello.tone.log'), 'playing 440 Hz', 60)
    out = aare.run_headunit(headunit, shots, '--route', 'none', '--script', 'bye@30', timeout=60, env=dict(aare.ENV, PIPEWIRE_NODE=CAR, PULSE_SINK=CAR))  # the head unit's ALSA output (pipewire-alsa) goes to the car sink
    log = aare.APPLOG.read_text(errors='replace')
    assert re.search(r'video started', out) and 'car audio: Screen-capture permission' in log and 'playback capture unavailable' not in log, 'AARE did not start the playback capture:\n' + out[-800:] + log[-1500:]
    print('PASS AARE chose "car audio: Screen-capture permission" (playback capture) and the head unit connected', flush=True)

    def analyse(name, data):
        """The loudest second of the left channel: (peak, frames above 1 % of full scale, frequency by zero crossings, power at 440 Hz against the best of 220/660/880/1000 Hz)."""
        left = array.array('h', bytes(data[:len(data) // 4 * 4]))[::2]
        loud = max((left[k:k + RATE] for k in range(0, max(len(left) - RATE, 1), RATE // 2)), key=lambda w: sum(abs(v) for v in w), default=left)
        active = sum(abs(v) > 300 for v in left)
        other = max((goertzel(loud, hz) for hz in (220, 660, 880, 1000)), default=0)
        print('INFO %s: %d frames, %d above 1%%, peak %d, %.1f Hz by zero crossings, 440 Hz power %.3g vs other %.3g' % (name, len(left), active, max(map(abs, loud), default=0), crossings_hz(loud), goertzel(loud, 440), other), flush=True)
        return active, crossings_hz(loud), goertzel(loud, 440) > 50 * (other + 1)
    active, hz, pure = analyse('phone sink (what hello.tone played)', phone_pcm)
    assert active > 10 * RATE and abs(hz - 440) < 3 and pure, 'the tone did not reach the phone sink'
    print('PASS hello.tone: 440 Hz in the phone sink', flush=True)
    active, hz, pure = analyse('car loudspeaker (what the head unit played)', pcm)
    assert active > 8 * RATE and abs(hz - 440) < 3 and pure, 'the head unit did not play the 440 Hz tone (frames above 1%%: %d, %.1f Hz)' % (active, hz)
    print('PASS car audio: the head unit played the phone\'s 440 Hz tone (AARE playback capture, AAP media channel)', flush=True)
except BaseException:
    for n in ('pipewire', 'wireplumber', 'pipewire-pulse'):
        f = work / (n + '.log')
        if f.exists(): print('INFO %s.log: %s' % (n, f.read_text(errors='replace')[-800:]), flush=True)
    raise
finally:
    aare.finish(app, hu_dir)
    for p in [tone, recorder, *reversed(procs)]:
        if p is not None and p.poll() is None:
            os.killpg(p.pid, 15)
            try: p.wait(timeout=5)
            except subprocess.TimeoutExpired: os.killpg(p.pid, 9)
    shutil.rmtree(work, ignore_errors=True)
