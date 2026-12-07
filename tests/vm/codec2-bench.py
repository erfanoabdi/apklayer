#!/usr/bin/env python3
"""codec2-bench.py INSTANCE FILE [component] [tool-lib]: runs `bin/apklayer --instance INSTANCE stack <tool-lib> --bench FILE [component]`
(aosp/hals/media/codec2/BenchProbe.h; FILE from codec2-bench-fixture.py) and prints its BENCH line, the store's copy-time lines, and the
scheduling of the instance's audio and codec2 processes (policy, nice, se.slice of every thread) seen while the store runs. tool-lib: the
library the tool runs (default libapklayer_codec2.so; a copy under another name runs a newer probe against an older store)."""
import os
import re
import selectors
import subprocess
import sys
import time

inst, fixture = sys.argv[1], sys.argv[2]
component = sys.argv[3:4]
tool = sys.argv[4] if len(sys.argv) > 4 else 'libapklayer_codec2.so'
logs = os.path.expanduser('~/.local/state/apklayer/' + inst)
NAMES = {'libapklayer_audio.so': 'audio', 'libapklayer_audioserver.so': 'audio-services', 'libapklayer_codec2.so': 'codec2',
         'libapklayer_surfaceflinger.so': 'surfaceflinger'}


def processes():
    for pid in filter(str.isdigit, os.listdir('/proc')):
        try:
            env = open('/proc/%s/environ' % pid, 'rb').read().split(b'\0')
            args = open('/proc/%s/cmdline' % pid, 'rb').read().split(b'\0')
        except OSError: continue
        if ('APKLAYER_INSTANCE=' + inst).encode() not in env or len(args) < 3: continue
        name = NAMES.get(os.path.basename(args[2].decode(errors='replace')))
        if name and not (name == 'codec2' and b'--bench' in args) and not (name == 'audio' and b'--effects' in args): yield name, pid


def sched(pid):
    out = {}
    for tid in os.listdir('/proc/%s/task' % pid):
        try:
            text = open('/proc/%s/task/%s/sched' % (pid, tid)).read()
            comm = open('/proc/%s/task/%s/comm' % (pid, tid)).read().strip()
            policy = os.sched_getscheduler(int(tid))
        except OSError: continue
        m = re.search(r'se\.slice\s*:\s*(\d+)', text)
        key = ({0: 'OTHER', 1: 'FIFO', 2: 'RR', 3: 'BATCH', 5: 'IDLE'}.get(policy, policy), os.getpriority(os.PRIO_PROCESS, int(tid)), m and int(m.group(1)))
        out.setdefault(key, []).append(comm)
    return out


proc = subprocess.Popen(['bin/apklayer', '--instance', inst, 'stack', tool, '--bench', fixture, *component],
                        stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
seen = False
end = time.monotonic() + 120
with selectors.DefaultSelector() as events:
    events.register(proc.stdout, selectors.EVENT_READ)
    while proc.poll() is None and time.monotonic() < end:
        events.select(1)
        if proc.stdout.read1(65536) == b'' and proc.poll() is not None: break
        if not seen and any(n == 'codec2' for n, _ in processes()):
            seen = True
            for name, pid in sorted(processes()):
                for (policy, nice, slice_ns), threads in sorted(sched(pid).items(), key=str):
                    print('sched %s pid %s: %s nice %s slice %s us: %d threads (%s)' % (name, pid, policy, nice, slice_ns and slice_ns // 1000,
                          len(threads), ' '.join(sorted(set(threads))[:8])))
if proc.poll() is None: proc.kill()
for f in ('tool.log', 'codec2.log'):
    try:
        for line in open(os.path.join(logs, f), errors='replace'):
            if 'BENCH' in line or 'FAIL' in line or '60 frames in' in line: print(f, line.rstrip())
    except OSError: pass
