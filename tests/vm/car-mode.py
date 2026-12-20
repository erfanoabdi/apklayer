#!/usr/bin/env python3
"""car-mode (docs/CAR.md): `apklayer car on|off|driving|launcher` in one instance with hello.car running. Car mode turns Configuration.uiMode's type to
UI_MODE_TYPE_CAR and UiModeManager.getCurrentModeType() to 3, sends ACTION_ENTER_CAR_MODE / EXIT_CAR_MODE, raises the density by car-density (125 %),
and `car driving on` (settings sys.apklayer.driving + the DRIVING_STATE_CHANGED broadcast) makes the hub refuse an activity without the meta-data
distractionOptimized (hello.car.Plain) while hello.car.Safe starts; the car launcher lists the app by its category."""
import os
from pathlib import Path
import re
import signal
import subprocess
import sys
import threading

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'lib'))
import instance  # noqa: E402  (changes into the repo root)
PKG = 'hello.car'
ENV = dict(instance.ENV, APKLAYER_DISPLAY_WIDTH='480', APKLAYER_DISPLAY_HEIGHT='600', APKLAYER_JOPTS='-Dapklayer.runms=120000')
seen = []
arrived = threading.Condition()


def cli(*args, ok=True):
    r = subprocess.run(['bin/apklayer', *args], env=ENV, capture_output=True, text=True, timeout=60)
    print('$ apklayer %s -> %d %s' % (' '.join(args), r.returncode, (r.stdout.strip()[:200] + r.stderr.strip()[:200])), flush=True)
    assert (r.returncode == 0) == ok, 'apklayer %s: exit %d' % (' '.join(args), r.returncode)
    return r.stdout


def logged(pattern, seconds=15):
    """A line of the app's output matches the regular expression (from the start of the run)."""
    with arrived:
        return arrived.wait_for(lambda: any(re.search(pattern, line) for line in seen), timeout=seconds)


def read(stream):
    for raw in stream:
        line = raw.decode(errors='replace').rstrip('\n')
        if '[car]' in line or 'Exception' in line: print(line, flush=True)
        with arrived:
            seen.append(line)
            arrived.notify_all()


def hub_starts(name):
    """How often the hub started hello.car.<name> (its log line: the other process's own output is not on this stream)."""
    try: return Path(instance.LOGDIR, 'hub.log').read_text(errors='replace').count('hello.car starts hello.car/hello.car.' + name)
    except FileNotFoundError: return 0


def dpi_of(pattern):
    with arrived:
        for line in seen:
            m = re.search(pattern + r'.* dpi=(\d+)', line)
            if m: return int(m.group(1))


for key in ('car', 'driving'): subprocess.run(['bin/apklayer', 'settings', 'unset', key], env=ENV, capture_output=True)  # a failed run's settings
app = subprocess.Popen(['bin/apklayer', 'run', PKG], env=ENV, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, start_new_session=True)
threading.Thread(target=read, args=(app.stdout,), daemon=True).start()
try:
    cli('ui', 'wait', PKG, 'timeout=60000')
    assert logged(r'\[car\] created uiType=1 modeType=1 .*driving=0 car=0'), 'not a normal mode at the start'
    base = dpi_of('created')
    print('PASS normal mode: uiType=1, getCurrentModeType()=1, density %d' % base, flush=True)
    # the launcher: the app by its APP_MUSIC filter (written at install), not under maps
    assert PKG in cli('car', 'launcher', 'music'), 'the car launcher does not list hello.car under music'
    assert PKG not in cli('car', 'launcher', 'maps'), 'hello.car listed under maps'
    print('PASS car launcher: hello.car under music, not under maps', flush=True)
    cli('car', 'on')
    assert logged(r'broadcast android.app.action.ENTER_CAR_MODE'), 'no ENTER_CAR_MODE broadcast'
    assert logged(r'configuration uiType=3 modeType=3 .*car=1'), 'uiMode type did not turn to CAR'
    assert 'car\tyes' in cli('car', 'status')
    print('PASS car on: ENTER_CAR_MODE, uiMode type CAR, UiModeManager.getCurrentModeType()=3, sys.apklayer.car=1', flush=True)
    with arrived:
        assert arrived.wait_for(lambda: any(abs(int(m.group(1)) - base * 1.25) <= 1 for m in map(lambda l: re.search(r'uiType=3 .* dpi=(\d+)', l), seen) if m), timeout=20), 'density not raised by 25 %%: base %d' % base
    print('PASS density raised by 25%%: %d -> %d' % (base, dpi_of('uiType=3')), flush=True)
    # not driving: both start
    cli('ui', 'tap', PKG, 'text=start-Plain')
    instance.wait_file(Path(instance.LOGDIR, 'hub.log'), 'hello.car starts hello.car/hello.car.Plain', 20)
    print('PASS parked: the plain activity starts', flush=True)
    cli('ui', 'wait', PKG, 'timeout=30000', 'text=start-Plain')  # Plain and Safe finish themselves: hello.car's window is on top again
    cli('car', 'driving', 'on')
    assert logged(r'broadcast apklayer.intent.action.DRIVING_STATE_CHANGED driving=true'), 'no driving broadcast'
    assert logged(r'after-broadcast uiType=3 .*driving=1'), 'sys.apklayer.driving not 1'
    cli('ui', 'tap', PKG, 'text=start-Safe')
    instance.wait_file(Path(instance.LOGDIR, 'hub.log'), 'hello.car starts hello.car/hello.car.Safe', 20)
    cli('ui', 'wait', PKG, 'timeout=30000', 'text=start-Plain')
    print('PASS driving: the distractionOptimized activity starts', flush=True)
    before = hub_starts('Plain')
    answerer = subprocess.Popen([sys.executable, '-u', 'tests/vm/answer-dialog.py', 'yes', '40'], env=ENV)  # the OK of the driving screen
    cli('ui', 'tap', PKG, 'text=start-Plain')
    instance.wait_file(Path(instance.LOGDIR, 'hub.log'), 'driving: hello.car cannot start hello.car/hello.car.Plain', 20)
    instance.wait_file(Path(instance.LOGDIR, 'hub.log'), 'dialog shown: "Not available while driving"', 20)
    assert hub_starts('Plain') == before, 'the plain activity started while driving'
    assert answerer.wait(timeout=40) == 0, 'the driving screen was not answered'
    print('PASS driving: a non-optimized activity is refused with "Not available while driving"', flush=True)
    cli('car', 'driving', 'off')
    assert logged(r'broadcast apklayer.intent.action.DRIVING_STATE_CHANGED driving=false')
    cli('car', 'off')
    assert logged(r'broadcast android.app.action.EXIT_CAR_MODE'), 'no EXIT_CAR_MODE broadcast'
    assert logged(r'configuration uiType=1 modeType=1 .*car=0'), 'uiMode type did not return to normal'
    print('PASS car off: EXIT_CAR_MODE, uiMode type normal', flush=True)
    assert app.poll() is None, 'the app ended'
finally:
    subprocess.run(['bin/apklayer', 'settings', 'unset', 'car'], env=ENV, capture_output=True)  # the instance's settings file outlives a failed run
    subprocess.run(['bin/apklayer', 'settings', 'unset', 'driving'], env=ENV, capture_output=True)
    subprocess.run(['bin/apklayer', 'stop', PKG], env=ENV, capture_output=True)
    instance.stop()
    if app.poll() is None: os.killpg(app.pid, signal.SIGKILL)
    app.wait()
    left = instance.mine('[a]pklayer.host.Main|[b]tload|[a]pklayer-shell')
    assert not left, left
