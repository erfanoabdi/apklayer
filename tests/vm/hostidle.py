#!/usr/bin/env python3
"""Which processes without a window end (ComponentHost, HubTrim), with the idle window at 4 s. While the app's window is up: a started service and one the
window binds stay, two processes that only bind each other end together. Window closed: the one it had bound ends; the foreground service's process, the one
it binds and (the app counting as foreground) the started service stay. Foreground service stopped: the started service is stopped (onDestroy) and every
process ends. Nothing that ended is started again."""
import os
import signal
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'lib'))
import instance  # noqa: E402  (changes into the repo root)
from instance import ENV, LOGDIR, stop  # noqa: E402

APP = 'hello.idle'
ALL = ('started', 'fg', 'held', 'bound', 'a', 'b')
LOGS = Path(LOGDIR)
ENDED = 'component-host idle for 4000 ms (nothing needs it): exiting'
env = dict(ENV, APKLAYER_DISPLAY_WIDTH='480', APKLAYER_DISPLAY_HEIGHT='400', APKLAYER_HOST_LIBS=instance.HOST_LIBS,
           APKLAYER_JOPTS='-Dapklayer.hostidlems=4000 -Dapklayer.runms=28000')


def log(process): return LOGS / ('component-%s-%s:%s.log' % (APP, APP, process))


def text(process): return log(process).read_text(errors='replace') if log(process).exists() else ''


def alive(process):
    pid = text(process).split('[idle] created ')[1].split('pid=')[1].split()[0]
    return Path('/proc/' + pid).exists() and instance.belongs(pid)


def hub_wait(process): instance.wait_file(LOGS / 'hub.log', 'host %s#%s:%s exited' % (APP, APP, process), 30)


stop()
for old in LOGS.glob('component-%s*' % APP): old.unlink()
proc = None
try:
    proc = subprocess.Popen(['bin/apklayer', 'run', APP], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, start_new_session=True)
    for process in ('a', 'b'): hub_wait(process)
    assert ENDED in text('a') + text('b'), 'the cycle did not end as unneeded'
    # the window is still up: what it started or bound has said that it stays
    for process in ('started', 'bound'): instance.wait_file(log(process), 'component-host stays: needed through its bindings or app', 20)
    assert proc.poll() is None, 'the window ended too early'
    for process in ('started', 'bound', 'fg', 'held'): assert alive(process), '%s ended while the window was up' % process
    print('[idle] window up: the cycle ended, the started and the bound service stay', flush=True)
    proc.wait(60)
    hub_wait('bound')
    instance.wait_file(log('fg'), 'component-host stays: of its own', 20)
    instance.wait_file(log('fg'), '[idle] foreground work done', 60)
    assert '[idle] destroyed Started' not in text('started').split('component-host stays')[0], 'stopped early'
    print('[idle] window closed: the bound service ended, the foreground service stayed to its end', flush=True)
    for process in ('fg', 'held', 'started'): hub_wait(process)
    assert '[idle] destroyed Started' in text('started') and ENDED in text('started'), 'the background service was not stopped:\n' + text('started')[-1500:]
    hub = (LOGS / 'hub.log').read_text(errors='replace')
    # a sticky or auto-create restart comes within a second of the process's end
    for process in ALL:
        assert not alive(process), process + ' is back'
        if process not in ('a', 'b'): assert hub.count('starting %s#%s:%s ' % (APP, APP, process)) == 1, process + ' was started again:\n' + hub[-3000:]
    order = [hub.index('host %s#%s:%s exited' % (APP, APP, process)) for process in ('bound', 'fg', 'started')]
    assert order == sorted(order), 'ended out of order (the started service goes after the foreground one):\n' + hub[-3000:]
    print('PASS processes without a window end when nothing needs them; a foreground service keeps its process, what it binds and its app\'s services', flush=True)
finally:
    if proc is not None and proc.poll() is None: os.killpg(proc.pid, signal.SIGTERM)
    stop()
