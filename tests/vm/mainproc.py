#!/usr/bin/env python3
"""A package has one main process: its service runs in a headless component host (started by another app); the package's own launch then registers
its window process, which replaces that host (HubDirectory.replaceHeadlessHost), so one JVM of the package remains."""
import os
import signal
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'lib'))
import instance  # noqa: E402  (changes into the repo root)
from instance import ENV, HOST_LIBS, LOGDIR, stop  # noqa: E402

TARGET = 'hello.svctarget'
env = dict(ENV, APKLAYER_DISPLAY_WIDTH='480', APKLAYER_DISPLAY_HEIGHT='400', APKLAYER_HOST_LIBS=HOST_LIBS)
hub = Path(LOGDIR) / 'hub.log'
procs = []
caller = Path(LOGDIR) / 'app-hello.svccaller.log'


def start(package, opts):
    p = subprocess.Popen(['bin/apklayer', 'run', package], env=dict(env, APKLAYER_JOPTS=opts), stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, start_new_session=True)
    procs.append(p)
    return p


def registered():
    """The pids of the package's registered processes that still run (the hub's log lines)."""
    pids = [int(line.split('pid=')[1].split()[0]) for line in hub.read_text(errors='replace').splitlines() if ' registered %s ' % TARGET in line]
    return [pid for pid in pids if Path('/proc/%d' % pid).exists() and instance.belongs(pid)]


stop()
hub.unlink(missing_ok=True)  # this run's lines only
caller.unlink(missing_ok=True)
try:
    start('hello.svccaller', '-Dapklayer.runms=60000 -Dhello.svc=hold')  # starts the target's services: its component host
    instance.wait_file(hub, 'registered %s ' % TARGET, 60)
    before = registered()
    assert len(before) == 1, 'expected the one headless host: %s' % before
    print('[mainproc] headless host pid %d' % before[0], flush=True)
    start(TARGET, '-Dapklayer.runms=40000')  # the package's own launch: its window process
    instance.wait_file(hub, '%s: the window process replaces its headless host' % TARGET, 60)
    instance.wait_file(hub, 'host %s exited' % TARGET, 20)
    after = registered()
    assert len(after) == 1 and after != before, 'one new JVM expected: %s -> %s' % (before, after)
    instance.wait_file(caller, '[svc] hold connected 2', 30)  # the binding reached the window process
    print('[mainproc] PASS one main process: pid %d -> %d, the binding connected again' % (before[0], after[0]), flush=True)
finally:
    for p in procs:
        if p.poll() is None: os.killpg(p.pid, signal.SIGKILL)
        p.wait()
    stop()
    left = instance.mine('[a]pklayer.host.Main|[b]tload|[a]pklayer-shell')
    assert not left, left
