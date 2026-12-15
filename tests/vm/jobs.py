#!/usr/bin/env python3
"""The platform JobScheduler (hello.jobs, one phase per run: `jobs.py all|persist`).
  all      21 no constraints, 22 minimum latency 2 s, 23 cellular + deadline 3 s, 24 periodic listed then cancelled, 25 network ANY, 26 jobFinished(true) then a second run
  persist  a persisted job set by an app that is then closed runs in a new process
  restart  a persisted job (8 s) outlives the whole instance: stopped, started again, it runs in a new process after the time that is left
Every JVM is owned and reaped (this instance's stop)."""
import re
import subprocess
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'lib'))
import instance  # noqa: E402  (changes into the repo root)
from instance import ENV, LOGDIR, stop  # noqa: E402

PHASE, APP, LOGS = sys.argv[1], 'hello.jobs', Path(LOGDIR)
env = dict(ENV, APKLAYER_BOOT_BROADCASTS='0', APKLAYER_DISPLAY_WIDTH='480', APKLAYER_DISPLAY_HEIGHT='400', APKLAYER_HOST_LIBS=instance.HOST_LIBS)
children = []
app_log = LOGS / ('app-%s.log' % APP)


def run_app(phase):
    e = dict(env, APKLAYER_JOPTS='-Dapklayer.runms=60000 -Dhello.jobs=' + phase)
    children.append(subprocess.Popen(['bin/apklayer', 'run', APP], env=e, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, start_new_session=True))


def elapsed(text, job):
    m = re.search(r'\[jobs\] RUN %d elapsed=(\d+)' % job, text)
    return int(m.group(1)) if m else None


stop()
for f in (app_log, LOGS / 'hub.log', LOGS / ('component-%s.log' % APP)): f.unlink(missing_ok=True)
try:
    if PHASE == 'all':
        run_app('all')
        text = instance.wait_file(app_log, '[jobs] SET', 90)
        assert '[jobs] PENDING24 true' in text and '[jobs] CANCELLED24 pending=false listed=false' in text, text
        text = instance.wait_file(app_log, '[jobs] DONE 26', 60)  # the second run comes after the 10 s backoff
        e = {j: elapsed(text, j) for j in (21, 22, 23, 25)}
        assert None not in e.values(), 'a job did not run (network ANY needs the host network):\n' + text
        assert e[22] >= 1900, 'job 22 ran %s ms after its schedule, before its 2 s latency' % e[22]
        assert 2900 <= e[23] < 8000, 'job 23 (cellular, deadline 3 s) ran at %s ms' % e[23]
        assert text.count('[jobs] RUN 26 ') == 2 and '[jobs] RUN 24' not in text, text
        print('PASS jobs: immediate (%d ms), minimum latency (%d ms), deadline (%d ms), periodic listed and cancelled, network ANY, jobFinished(true) ran again' % (e[21], e[22], e[23]), flush=True)
    elif PHASE == 'persist':
        (LOGS / 'autostart').write_text('1\n')  # always-on: the hub holds the job after the app closes (as push.py job)
        run_app('persist')
        instance.wait_file(app_log, '[jobs] PERSIST-SET', 90)
        instance.wait_file(LOGS / 'hub.log', 'job 27 of hello.jobs in', 10)
        subprocess.run(['bin/apklayer', 'stop', APP], env=env, check=True)
        assert not instance.mine(APP, exact=True), instance.mine(APP, exact=True)
        instance.wait_file(LOGS / ('component-%s.log' % APP), '[jobs] RUN 27', 60)
        print('PASS persist: a persisted job of a closed app ran in a new process', flush=True)
    elif PHASE == 'restart':
        run_app('persist8')
        instance.wait_file(app_log, '[jobs] PERSIST-SET', 90)
        instance.wait_file(LOGS / 'hub.log', 'job 27 of hello.jobs in', 10)
        t0 = time.time()
        stop()  # the whole instance: the hub ends
        for f in (app_log, LOGS / 'hub.log', LOGS / ('component-%s.log' % APP)): f.unlink(missing_ok=True)
        run_app('idle')
        instance.wait_file(LOGS / 'hub.log', 'job 27 of hello.jobs restored', 90)
        instance.wait_file(app_log, '[jobs] RUN 27', 60)  # the idle launch is a process of the app: the job runs in it (the hub ended, so it is a new one)
        took = time.time() - t0
        assert took >= 7.5, 'the job ran %.1f s after it was set, before its 8 s latency' % took
        print('PASS restart: a persisted job outlived the hub and ran %.1f s after it was set (8 s latency)' % took, flush=True)
finally:
    stop()
    for c in children:
        try: c.kill()
        except OSError: pass
