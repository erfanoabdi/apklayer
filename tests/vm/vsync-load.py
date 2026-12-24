#!/usr/bin/env python3
"""vsync-load: how evenly the shell gives an app its vsync (bridge/shell/vsync.c), frame generation off, while the GPU is free or busy: the test game of framegen-load
draws a frame at each vsync, as an app's Choreographer does, in a hidden KWin. A measurement, no pass or fail.
  BUILD=<meson build dir> vsync-load.py [--hz N] [--seconds S] [case ...]     the cases are framegen-load.py's
One line a case (refreshes = the display's): frames/s; the interval between vsyncs, avg, sd, p95, worst, and the share off by over a quarter of a refresh;
step: how far the timestamps are from whole refreshes apart (sd); old: a vsync's age when the app gets it; waits: from its frame to the next vsync, draws: from the vsync to its frame (median/p95, ms); answers by the compositor and by the clock."""
import argparse
import bisect
import os
from pathlib import Path
import re
import statistics as st
import subprocess
import sys
import time

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'tests/lib'))
import headless  # noqa: E402
BUILD = Path(os.environ.get('BUILD', ROOT / 'b')).resolve()
CLIENT, LOAD = BUILD / 'bridge/hals/graphics/framegen-client', BUILD / 'bridge/hals/graphics/gpu-load'
CASES = {'spare': (None, None), 'half': ((50, 2), None), 'full-short': ((100, .5), None), 'full-long': ((100, 8), None), 'bound': (None, (5, 8)), 'both': ((100, 2), (10, 2))}
ap = argparse.ArgumentParser()
ap.add_argument('--hz', type=int, default=60); ap.add_argument('--seconds', type=float, default=5); ap.add_argument('case', nargs='*')
a = ap.parse_args()
wanted = a.case or list(CASES)
if sum(any(CASES[c]) for c in wanted) * (a.seconds + 3) > 45: sys.exit('at most 45 s of load in one command')
rate = float(re.search(r'rate ([\d.]+)', subprocess.run([str(LOAD), 'rate'], capture_output=True, text=True).stdout)[1])
per = 1000 / a.hz


def run(name):
    load, burn = CASES[name]
    s, client, burner = headless.Session(BUILD, 1920, 1080, 'vsync', dict({k: v for k, v in os.environ.items() if k.startswith('APKLAYER_')}, APKLAYER_TEST_HZ=str(a.hz), APKLAYER_VSYNC_DEBUG='1')), None, None
    try:
        cmd = [str(CLIENT), 'vsync.test', '60', str(a.seconds + 20), '1280', '720', '3', '8'] + ([str(int(burn[1] * rate)), str(burn[0])] if burn else [])
        with open(s.run / 'client.log', 'w') as out:
            client = subprocess.Popen(cmd, env=dict(s.env, FG_VSYNC='1', APKLAYER_WINDOW_OPEN='fullscreen', APKLAYER_NAVBAR='off'), stdout=out, stderr=subprocess.STDOUT)
        s.until('frame', lambda: 'frame 5 ' in (s.run / 'client.log').read_text(), 15)
        if load:
            with open(s.run / 'load.log', 'w') as out: burner = subprocess.Popen([str(LOAD), str(rate), str(load[0]), str(load[1]), str(a.seconds + 3), 'low'], stdout=out, stderr=subprocess.STDOUT)
        time.sleep(1.5)
        t0 = time.monotonic(); log0 = len(s.log())
        time.sleep(a.seconds)
        t1 = time.monotonic()
        text, log = (s.run / 'client.log').read_text(), s.log()[log0:]
        v = [(float(x), float(y)) for x, y in re.findall(r'^vsync ([\d.]+) ([\d.]+)$', text, re.M) if t0 <= float(x) < t1]
        n = sum(t0 <= float(x) < t1 for x in re.findall(r'^frame \d+ ([\d.]+)$', text, re.M))
        if len(v) < 5: print('%s: %d vsyncs\n%s\n%s' % (name, len(v), text[-500:], s.log()[-1500:])); return
        fr = [float(x) for x in re.findall(r'^frame \d+ ([\d.]+)$', text, re.M)]
        wait, work = [], []  # the frame before a vsync was presented: until that vsync the app waited, from the vsync on it drew (its GPU work and the wait for a buffer)
        for x, _ in v:
            i = bisect.bisect_right(fr, x)
            if i: wait.append((x - fr[i - 1]) * 1000)
            if i < len(fr): work.append((fr[i] - x) * 1000)
        iv = [(q[0] - p[0]) * 1000 for p, q in zip(v, v[1:])]
        ts = [(q[1] - p[1]) * 1000 / per for p, q in zip(v, v[1:])]
        done = re.findall(r'vsync done \(\d+ requests(, clock)?\)', log)
        print('%-10s %3d Hz  frames %5.1f/s  vsync avg %5.2f sd %5.2f p95 %5.1f worst %5.1f ms, off the beat %4.1f%%  step sd %.2f  old %4.1f ms  waits %4.1f/%4.1f draws %4.1f/%4.1f  compositor %d clock %d'
              % (name, a.hz, n / a.seconds, st.mean(iv), st.pstdev(iv), sorted(iv)[int(len(iv) * .95)], max(iv), 100 * sum(abs(x / per - round(x / per)) > .25 for x in iv) / len(iv),
                 st.pstdev([x - round(x) for x in ts]), st.median((x - y) * 1000 for x, y in v), st.median(wait), sorted(wait)[int(len(wait) * .95)], st.median(work), sorted(work)[int(len(work) * .95)], done.count(''), done.count(', clock')), flush=True)
    finally:
        for p in (burner, client):
            if p and p.poll() is None: p.terminate(); p.wait(5)
        s.close()


for c in wanted: run(c)
