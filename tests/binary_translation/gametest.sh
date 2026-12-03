#!/bin/bash
# gametest.sh: cheap, consistent Endfield A/B on mp100. Runs locally; re-executes itself on wesley-mp100 over ssh.
#   start <label> <libfile> [ENV=val ...] [TASKSET=nosmt|<cpulist>]
#                                           stop, install lib (rename), launch the game, record launch time, start the spin watchdog (r14).
#                                           TASKSET=nosmt = taskset -c 0,2,4,6,8,10,12,14 (one thread per core); checked/repaired by the watchdog
#   status                                  surface? uptime, last telemetry, alive?
#   measure <label> [fps|stat|ustat|record|smaps|misc|all]   (default all, ~55 s; parts can be run one by one)
#       fps = one SurfaceFlinger dump per step (all: before stat, after stat, after ustat, after record = 4 windows >= 10 s apart)
#       stat = perf stat of the whole process (cycles, instructions, ..., task-clock); ustat = same on the UnityMain thread only
#       WARNING printed if uptime < 270 s or not settled (settled(): last 6 telemetry lines: median p99-p50 <= 8 ms = one vsync step,
#       p50 range <= 2 ms, lite regions growing < 0.05%/10 s). all = fps, STAT_REP x stat, STAT_REP x ustat, smaps, misc, record;
#       ab = the same without record (perf record -F 999 slows the game ~5%: its dump must not count)
#   stop                                    stop, restore the ORIGINAL lib (83126a8b), verify, check no game process
#   compare <label1> <label2>               side by side: summary.txt + derived per-frame metrics (works on old run dirs)
#   frames <label>...                       telemetry p50/p99 series, settle time, vsync histogram of the dump (no game needed)
#   fps <dir>                               fps of the ft*.txt dumps in <dir> (for old runs)
#   ab [--pairs N] <labelA> <libA> [ENV..] -- <labelB> <libB> [ENV..]     (an arm may carry TASKSET=nosmt: arm option for the SMT question)
#   ab --aa [--pairs N] <label> <lib> [ENV..]   A/A calibration: the same lib/settings as both arms (labels <label>-A.k, <label>-B.k); the report says it is noise
#                                           queue N pairs (default 3) in ABBA order (labelA.1, labelB.1, labelB.2, labelA.2, ...)
#   ab next                                 one step, never waits: starts the first session; later calls: if the running session is
#                                           not at AB_UP s (default 600) and settled, prints how long to wait and exits 3; else measure
#                                           all, stop, start the next. Call it again later (the lead decides when). Last output line is machine readable:
#                                           "AB: wait N" (exit 3) | "AB: started|advanced|retry <why> <n>|done" (exit 0)
#                                           r14: a session with a spin thread (SPIN file) or a dead game is stopped, kept as <label>.spin1/.dead1 and restarted
#                                           (AB_RETRY=2 times, then skipped); the measure ends with a tick check that also finds a spin thread of < 10 s age.
#   ab status | ab report | ab abort        queue state | paired table (per-pair ratio B/A, mean, sd, se) | drop the queue
# Methodology: fix/METHOD-drift.md; r13: (same-session ABBA pairs, per-frame metrics, settled, 600 s). r14: README-gametest-r14.md.
# Env knobs: AB_UP AB_MAXUP AB_RETRY STAT_REP SPIN_PCT SPIN_SECS SPIN_POLL SPIN_COMM GT_SPIN_ANY PERF_EVENTS; GT_* = test overrides (host, T, perf, sudo, comm).
if [ -z "$GT_REMOTE" ]; then
  tmo=120; [ "$1" = measure ] && tmo=170; [ "$1" = ab ] && tmo=300   # r13: 3 stat + 3 ustat windows; r14: ab next may also restart a session
  exec timeout -s KILL $tmo ssh -n ${GT_HOST:-wesley-mp100} "GT_REMOTE=1 bash -c $(printf '%q' "$(cat "$0")") gametest $(printf '%q ' "$@")"
fi
exec 2>&1
export WAYLAND_DISPLAY=wayland-1 LC_ALL=C
T=${GT_T:-$HOME/apklayer-merged-0100-test}
ORIG=$T/lib-original-83126a8b.so
ORIG_SHA=${GT_ORIG_SHA:-83126a8b}
LIB=$(readlink -f $HOME/.local/share/apklayer/runtime/current/android-libs)/libberberis_arm64.so
PERF=${GT_PERF:-/usr/lib/linux-tools/7.0.0-44-generic/perf}
SUDO=${GT_SUDO-sudo -n}   # tests replace both with fakes
# 6 hardware counters + task-clock: no multiplexing (Zen 3 has 6). cache-misses (the 7th) caused 85% scaling; add it with PERF_EVENTS=... if wanted.
EVENTS=${PERF_EVENTS:-cycles,instructions,branches,branch-misses,L1-icache-load-misses,iTLB-load-misses,task-clock}
AB_UP=${AB_UP:-600}
AB_MAXUP=${AB_MAXUP:-1500}   # r14: not settled by then: measured anyway (flagged settled=NO) instead of waiting for ever
AB_RETRY=${AB_RETRY:-2}      # r14: a session aborted (spin thread, dead game, failed start) is restarted at most this often, then skipped
SPIN_PCT=${SPIN_PCT:-60}     # r14: a thread above this % of one core for SPIN_SECS s is "hot"
SPIN_SECS=${SPIN_SECS:-10}
# SPIN_POLL (default 2): seconds between samples
SPIN_COMM=${SPIN_COMM:-UnityMain}   # SPIN = a hot thread of this comm that is not the first (lowest tid) one: round 13's 2nd UnityMain
SPIN_OK=${SPIN_OK:-UnityMain}       # only with GT_SPIN_ANY=1: any hot thread whose comm is not listed here is a SPIN too
NOSMT=0,2,4,6,8,10,12,14     # TASKSET=nosmt (or TASKSET=<cpu list>) as an ENV word of an arm: one hardware thread per core
STAT_REP=${STAT_REP:-3}   # 10 s perf windows per session (stat, stat.2, ...; derive pools them and prints the within-session sd)
AP="timeout -s KILL 30 apklayer --instance default"
sha12() { sha256sum "$1" | cut -c1-12; }
GAMECOMM=${GT_COMM:-java}   # tests run a fake game under another name
gamepid() { ps -eo pid,rss,comm --sort=-rss | awk -v c=$GAMECOMM '$3==c{print $1; exit}'; }
rd() { echo "$T/runs/$1"; }

# fps of one dump: 63 / ((last Expected present - first)/1000). NOTE: display frames at the panel vsync (8.33 ms): a staircase
# metric (2, 3, 4 vsyncs per frame), one dump = 64 frames (~1.8 s). Dumps taken < 1.8 s apart overlap (85-98%): not independent.
dumpfps() { awk -F'|' '/^Expected/{p=$4+0; if(!n)f=p; l=p; n++} END{if(n>1&&l>f)printf "%.2f", 63/((l-f)/1000); else printf "NA"}' "$1"; }
dirfps() {
  local d=$1 v all="" a b
  for f in $(ls "$d"/ft*.txt | sort -V); do v=$(dumpfps "$f"); echo "  $(basename $f) $v fps"; all="$all $v"; done
  a=$(stat -c %Y $(ls "$d"/ft*.txt | sort -V | head -1)); b=$(stat -c %Y $(ls "$d"/ft*.txt | sort -V | tail -1))
  [ $((b-a)) -lt 3 ] && [ $(ls "$d"/ft*.txt | wc -l) -gt 1 ] && echo "  NOTE: dumps span only $((b-a)) s: windows overlap, n is not independent"
  echo $all | tr ' ' '\n' | awk '$1!="NA"{s+=$1;n++; if(!m||$1<m)m=$1; if($1>x)x=$1} END{if(n)printf "FPS mean=%.2f min=%.2f max=%.2f n=%d\n", s/n,m,x,n; else print "FPS none"}'
}
takedump() { # takedump <dir>: next ftN.txt
  local n=$(( $(ls $1/ft*.txt 2>/dev/null | wc -l) + 1 ))
  timeout -s KILL 20 apklayer --instance default exec libapklayer_servicetool.so dump SurfaceFlinger --frametimeline -all > $1/ft$n.txt 2>&1 </dev/null
}
sysinfo() { # sysinfo <file> <tag>: system state (read-only)
  local f=$1 t=$2 h
  for h in /sys/class/hwmon/hwmon*; do [ "$(cat $h/name)" = k10temp ] && echo "tctl_c $(( $(cat $h/temp1_input) / 1000 ))" >> $f; done
  echo "top4_mhz $(cat /sys/devices/system/cpu/cpu*/cpufreq/scaling_cur_freq | sort -rn | head -4 | awk '{s+=$1} END{printf "%.0f", s/NR/1000}')" >> $f
  echo "gpu_sclk $(grep '\*' /sys/class/drm/card0/device/pp_dpm_sclk | awk '{print $2}')" >> $f
  echo "gpu_mclk $(grep '\*' /sys/class/drm/card0/device/pp_dpm_mclk | awk '{print $2}')" >> $f
  echo "gpu_busy $(cat /sys/class/drm/card0/device/gpu_busy_percent)" >> $f
  echo "governor $(cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_governor)" >> $f
  echo "boost $(cat /sys/devices/system/cpu/cpufreq/boost)" >> $f
  echo "load1 $(cut -d' ' -f1 /proc/loadavg)" >> $f
  # invariants that changed numbers before: RAM config (1 vs 2 channels), page cache left by the previous session, swap, online cpus
  awk '/^(MemTotal|MemAvailable|SwapTotal|SwapFree):/{printf "%s_mb %d\n", tolower(substr($1,1,length($1)-1)), $2/1024}' /proc/meminfo >> $f
  echo "cpus_online $(cat /sys/devices/system/cpu/online)" >> $f
} 2>/dev/null
spinsrc() { cat <<'PYEOF'
# SPINWATCH_R14: sampler of the game's threads; started by gametest start, ends with the game (or when it finds the spin thread)
import sys, os, time, subprocess, collections
R, ts, pct, secs, comm, anyc, ok, perf, sudo, gcomm, poll = sys.argv[1:12]; poll = float(poll)
pct = float(pct); secs = float(secs); anyc = anyc == '1'; ok = set(ok.split(','))
tck = os.sysconf('SC_CLK_TCK')
def log(m):
    with open(R + '/spin.log', 'a') as f: f.write('%s %s\n' % (time.strftime('%T'), m))
def launch():
    try: return int(open(R + '/launch.time').read().split()[0])
    except Exception: return int(time.time())
def rd(p, n=600):
    try: return open(p, errors='replace').read(n).strip()
    except OSError as e: return '(%s)' % e.strerror
def gamepid():
    best = None
    for d in os.listdir('/proc'):
        if not d.isdigit(): continue
        try:
            if rd('/proc/%s/comm' % d) != gcomm: continue
            rss = 0
            for l in open('/proc/%s/status' % d):
                if l.startswith('VmRSS:'): rss = int(l.split()[1])
            if best is None or rss > best[0]: best = (rss, int(d))
        except OSError: pass
    return best[1] if best else None
def sample(pid):
    out = {}
    try: tids = os.listdir('/proc/%d/task' % pid)
    except OSError: return None
    for t in tids:
        try:
            s = open('/proc/%d/task/%s/stat' % (pid, t)).read()
            c = s[s.index('(') + 1:s.rindex(')')]; r = s[s.rindex(')') + 2:].split()
            out[int(t)] = (c, int(r[11]) + int(r[12]))   # utime + stime in ticks
        except (OSError, ValueError): pass
    return out
def cpuset(x):
    r = set()
    for p in x.split(','):
        if '-' in p: a, b = p.split('-'); r.update(range(int(a), int(b) + 1))
        elif p: r.add(int(p))
    return r
def pin(pid, why):
    # the game inherits the mask from taskset on the launch line; this checks every thread and repairs a mismatch (apklayer may start it through a daemon)
    want = cpuset(ts) & os.sched_getaffinity(0); bad = 0; n = 0   # cpus that do not exist here (a shorter list on a smaller box) are ignored
    for t in os.listdir('/proc/%d/task' % pid):
        for l in rd('/proc/%d/task/%s/status' % (pid, t), 4000).splitlines():
            if l.startswith('Cpus_allowed_list:'):
                n += 1
                if cpuset(l.split()[1]) != want: bad += 1
    if bad:
        r = subprocess.run(['taskset', '-a', '-pc', ts, str(pid)], capture_output=True, text=True)
        log('%s: affinity: %d of %d threads not on %s, repinned (taskset rc %d)' % (why, bad, n, ts, r.returncode))
    elif why == 'start': log('start: affinity ok, %d threads on %s' % (n, ts))
def record(pid, tid, p):
    L = launch(); f = open(R + '/SPIN', 'w')
    w = lambda m: f.write(m + '\n')
    w('SPIN thread tid %d comm %s cpu %.0f%% for >= %.0f s, at up_s %d (epoch %d), game pid %d' % (tid, p[0], p[1], secs, time.time() - L, time.time(), pid))
    for n in ('stat', 'status', 'wchan', 'syscall'):
        x = rd('/proc/%d/task/%d/%s' % (pid, tid, n), 4000)
        if n == 'status': x = '\n'.join(l for l in x.splitlines() if l.split(':')[0] in ('Name', 'State', 'Cpus_allowed_list', 'voluntary_ctxt_switches', 'nonvoluntary_ctxt_switches'))
        w('--- /proc/%d/task/%d/%s\n%s' % (pid, tid, n, x))
    w('--- all threads (tid comm ticks)')
    s = sample(pid) or {}
    for t in sorted(s, key=lambda t: -s[t][1])[:15]: w('%d %s %d' % (t, s[t][0], s[t][1]))
    d = R + '/spin.perf.data'
    try:
        subprocess.run(['timeout', '-s', 'KILL', '25'] + sudo.split() + [perf, 'record', '-F', '999', '-t', str(tid), '-o', d, '--', 'sleep', '1'], capture_output=True, stdin=subprocess.DEVNULL)
        subprocess.run(sudo.split() + ['chown', str(os.getuid()), d], capture_output=True)
        o = subprocess.run(['timeout', '-s', 'KILL', '25', perf, 'script', '-i', d, '-F', 'ip'], capture_output=True, text=True).stdout.split()
        ips = collections.Counter(int(x, 16) for x in o if all(c in '0123456789abcdef' for c in x))
        pages = collections.Counter()
        for ip, c in ips.items(): pages[ip >> 12] += c
        tot = sum(ips.values()); w('--- perf samples %d (1 s, tid %d): top pc pages' % (tot, tid))
        for pg, c in pages.most_common(6):
            m = ''
            for l in rd('/proc/%d/maps' % pid, 10000000).splitlines():
                a, b = l.split()[0].split('-')
                if int(a, 16) <= pg << 12 < int(b, 16): m = l; break
            w('page 0x%x000 %d (%.0f%%)  %s' % (pg, c, 100.0 * c / max(1, tot), m))
        w('--- top pcs'); [w('0x%x %d' % (ip, c)) for ip, c in ips.most_common(8)]
    except Exception as e: w('perf failed: %r' % e)
    f.close(); log('SPIN written: tid %d comm %s' % (tid, p[0]))
pid = None; hist = collections.deque(); last = (); n = 0
while True:
    if pid is None:
        pid = gamepid()
        if pid is None:
            if time.time() - launch() > 1800: log('no game process within 30 min, watcher ends'); break
            time.sleep(poll); continue
        log('game pid %d' % pid)
        if ts: time.sleep(1); pin(pid, 'start')
    s = sample(pid)
    if s is None: log('game gone'); break
    now = time.time(); hist.append((now, s)); n += 1
    if ts and n % 30 == 0: pin(pid, 'recheck')
    while len(hist) > 1 and now - hist[1][0] >= secs: hist.popleft()
    t0, s0 = hist[0]; dt = now - t0
    if dt >= secs - 0.5:
        hot = {}
        for t, (c, tk) in s.items():
            if t in s0 and s0[t][0] == c:
                q = (tk - s0[t][1]) / float(tck) / dt * 100
                if q >= pct: hot[t] = (c, q)
        key = tuple(sorted(hot))
        if key != last: log('hot (>= %d%% over %d s): %s' % (pct, secs, ' '.join('%d/%s/%.0f%%' % (t, hot[t][0], hot[t][1]) for t in key) or 'none')); last = key
        main = min([t for t, v in s.items() if v[0] == comm] or [0])   # the first UnityMain is the saturated main thread: not a spin
        c = [t for t in hot if hot[t][0] == comm and t != main]
        x = [t for t in hot if hot[t][0] not in ok] if anyc else []
        sp = max(c + x) if c + x else None
        if sp: record(pid, sp, hot[sp]); break
    time.sleep(poll)
PYEOF
}
spinwatch() { # spinwatch <rundir> <cpulist or empty>: background sampler of the game's threads (r14), ends with the game
  ( setsid nohup python3 -I -c "$(spinsrc)" "$1" "$2" $SPIN_PCT $SPIN_SECS $SPIN_COMM ${GT_SPIN_ANY:-0} $SPIN_OK "$PERF" "$SUDO" $GAMECOMM ${SPIN_POLL:-2} > $1/spinwatch.out 2>&1 < /dev/null & echo $! > $1/watch.pid )
}
killwatch() { local f p; for f in $T/runs/*/watch.pid; do [ -f $f ] || continue; p=$(cat $f); tr '\0' ' ' < /proc/$p/cmdline 2>/dev/null | grep -q SPINWATCH_R14 && kill $p 2>/dev/null; rm -f $f; done; }
helper() { python3 -I - "$@" <<'PYEOF'
# derive.py <mode> <rundir> [more rundirs]   modes: derive | frames
import sys, os, re, glob, statistics as st
def tel(R):
    rows = []
    try:
        for l in open(R + '/game.log', errors='replace'):
            if 'berberis-telemetry' in l:
                g = dict(re.findall(r'(\w+)=(\d+)', l))
                if 'up_s' in g and 'p50_ms' in g:
                    rows.append((int(g['up_s']), int(g['p50_ms']), int(g['p99_ms']), int(g.get('max_ms', 0)), int(g.get('lite', 0)), int(g.get('heavy', 0)), int(g['up_ms']) if 'up_ms' in g else None, int(g['ftot']) if 'ftot' in g else None))
    except OSError:
        pass
    return rows
def launch(R):
    try: return int(open(R + '/launch.time').read().split()[0])
    except Exception: return None
def mt(p):
    try: return int(os.path.getmtime(p))
    except OSError: return None
def perf(path):
    d = {}
    try:
        for l in open(path):
            f = l.replace(',', '').split()
            if len(f) >= 2 and re.match(r'^[0-9.]+$', f[0]):
                if f[1] == 'msec': d[f[2]] = float(f[0]) * 1e6   # task-clock in ns
                elif f[1] in ('cycles', 'instructions', 'branches', 'branch-misses', 'L1-icache-load-misses', 'iTLB-load-misses', 'cache-misses'): d[f[1]] = float(f[0].replace('.', '')) if f[0].count('.') > 1 else float(f[0])
            m = re.match(r'^\s*([0-9.]+) seconds time elapsed', l)
            if m: d['elapsed'] = float(m.group(1))
    except OSError:
        return None
    return d
def dumpdt(R):
    for f in sorted(glob.glob(R + '/dumps/ft*.txt'), key=lambda x: int(re.findall(r'\d+', os.path.basename(x))[-1])):
        p = [float(l.split('|')[3]) for l in open(f, errors='replace') if l.startswith('Expected')]
        if len(p) > 2:
            dl = [p[i + 1] - p[i] for i in range(len(p) - 1)]
            yield f, dl
def windowtel(rows, s, e):
    return [r for r in rows if s - 5 <= r[0] <= e + 5]
def is_settled(w):
    # last 6 telemetry lines (10 s each) BEFORE the measured window. Steady state of b32 has p99-p50 = 3-5 ms (integer ms; one vsync step is 8.3 ms),
    # warm-up 40-400 ms; the old rule "all 4 lines <= 4 ms" failed 37% of the steady lines. Also needs a flat p50 and no translation burst.
    if len(w) < 6: return False
    w = w[-6:]; d = sorted(r[2] - r[1] for r in w); p = [r[1] for r in w]
    dt = max(1, w[-1][0] - w[0][0]); growth = (w[-1][4] - w[0][4]) * 100.0 / max(1, w[0][4]) * 10.0 / dt   # % of lite regions per 10 s
    return (d[2] + d[3]) / 2.0 <= 8 and max(p) - min(p) <= 2 and growth < 0.05
def frames_in(rows, s, e):
    # frames of [s, e] from the cumulative ftot of the telemetry lines 10+ s before and after (rate over that span x window length;
    # the window position is only known to +-5 s, the rate is steady). None when the library prints no ftot.
    a = [r for r in rows if r[7] is not None and r[0] <= s - 10]; b = [r for r in rows if r[7] is not None and r[0] >= e + 10]
    if not a or not b:
        # r14: the last windows of a session end within 10 s of the last telemetry line (the game is stopped right after the measure):
        # take the rate of the last 60 s of lines instead, so every window of the pool uses the same frame source
        t = [r for r in rows if r[7] is not None]
        if len(t) < 7 or t[-1][0] < s - 5: return None
        a, b = t[-7], t[-1]
    else: a = a[-1]; b = b[0]
    if b[6] <= a[6]: return None
    return (b[7] - a[7]) * (e - s) * 1000.0 / (b[6] - a[6])
def pooled(v):
    return st.mean(v), (st.stdev(v) if len(v) > 1 else 0.0)
def derive(R):
    out = []
    L = launch(R); rows = tel(R)
    def put(k, v): out.append('%s %s' % (k, v))
    # per-dump vsync pattern (display frames; a dump is 64 frames, dumps taken <1 s apart overlap)
    vs = []; dts = []
    for f, dl in dumpdt(R):
        dts.append(sum(dl) / len(dl)); vs.append(sum(1 for x in dl if x > 3.5 * 8.333) / len(dl))
    if dts:
        put('dump_dt_ms', '%.2f' % st.mean(dts)); put('dump_slow_share', '%.2f' % st.mean(vs))
        sp = [mt(f) for f in glob.glob(R + '/dumps/ft*.txt')]
        put('dump_span_s', max(sp) - min(sp))
    for pat, tag in (('stat', ''), ('ustat', 'ut_')):
        files = sorted(glob.glob('%s/%s.txt' % (R, pat)) + glob.glob('%s/%s.[0-9].txt' % (R, pat)))
        acc = {}; srcs = set()
        for name in files:
            P = perf(name); E = mt(name)
            if not P or L is None or E is None or 'cycles' not in P: continue
            el = P.get('elapsed', 10.0); e_up = E - L; s_up = e_up - el
            def add(k, v): acc.setdefault(k, []).append(v)
            add('up', s_up)
            w = windowtel(rows, s_up, e_up)
            before = [r for r in rows if r[0] <= s_up]   # lines before the window: not perturbed by this window's perf / dump
            add('settled', (1 if s_up >= 600 else 0) if not rows else (1 if is_settled(before) and s_up >= 150 else 0))   # no telemetry (original lib): uptime only
            fr = frames_in(rows, s_up, e_up); 
            if fr is not None: srcs.add('ftot')
            if w:
                p50 = st.mean(r[1] for r in w); add('p50', p50); add('p99', st.mean(r[2] for r in w))
                if fr is None: fr = el * 1000.0 / p50; srcs.add('p50')
            if fr:
                add('fr', fr); add('instr', P['instructions'] / fr / 1e6); add('cyc', P['cycles'] / fr / 1e6)
            if dts:
                frd = el * 1000.0 / st.mean(dts); add('instr_d', P['instructions'] / frd / 1e6); add('cyc_d', P['cycles'] / frd / 1e6)
            if 'task-clock' in P and P['task-clock'] > 0:
                add('ghz', P['cycles'] / P['task-clock']); add('busy', P['task-clock'] / 1e9 / el)
            add('ipc', P['instructions'] / P['cycles'])
        if not acc: continue
        def o(k, key, fmt, sd=False):
            if key in acc:
                m, s_ = pooled(acc[key]); put(tag + k, fmt % m)
                if sd and len(acc[key]) > 1: put(tag + k + '_sd', fmt % s_)
        if tag == '': put('up_meas_s', '%d' % round(acc['up'][0]))
        put(tag + 'nwin', len(acc['up']))
        o('tel_p50_ms', 'p50', '%.1f'); o('tel_p99_ms', 'p99', '%.1f')
        put(tag + 'settled', 'yes' if all(acc['settled']) else 'NO')
        if 'fr' in acc: put(tag + 'frames_src', '+'.join(sorted(srcs))); o('frames_est', 'fr', '%.0f')
        o('instr_per_frame_M', 'instr', '%.1f', True); o('cycles_per_frame_M', 'cyc', '%.1f', True)
        o('instr_per_dispframe_M', 'instr_d', '%.1f'); o('cycles_per_dispframe_M', 'cyc_d', '%.1f')
        o('ghz', 'ghz', '%.3f'); o('cpus_busy', 'busy', '%.2f'); o('ipc', 'ipc', '%.3f', True)
        if tag == '':
            r60 = [r for r in rows if acc['up'][-1] + 10 - 70 <= r[0] <= acc['up'][-1] + 10]
            if r60: put("tel_p50_60s", "%.1f" % st.median(r[1] for r in r60))
    # system state recorded by measure
    try:
        sysd = {}
        for l in open(R + '/sys.txt'):
            k = l.split()
            if k and k[0] in ('tctl_c', 'gpu_sclk', 'gpu_mclk', 'gpu_busy', 'top4_mhz', 'governor', 'boost', 'load1', 'memtotal_mb', 'memavailable_mb', 'swapfree_mb'): sysd[k[0]] = ' '.join(k[1:]).replace(' ', '_')   # the end-of-measure line wins
        for k, v in sysd.items(): put(k, v)
    except OSError:
        pass
    return out
def frames(R):
    L = launch(R); rows = tel(R)
    print('run %s  telemetry lines %d' % (os.path.basename(R.rstrip('/')), len(rows)))
    settle = None
    for i in range(5, len(rows)):
        if rows[i][0] > 100 and is_settled(rows[:i + 1]): settle = rows[i][0]; break
    print('settled (6 lines: median p99-p50 <= 8 ms, p50 range <= 2, lite growth < 0.05%%/10 s) from up_s=%s' % settle)
    if settle:
        s = [r[1] for r in rows if r[0] >= settle]
        print('after settle: p50 mean %.2f sd %.2f min %d max %d over %d lines (60 s = 6 lines)' % (st.mean(s), st.pstdev(s), min(s), max(s), len(s)))
    print('up_s p50 p99 max lite heavy:')
    for r in rows[::3]: print('  %d %d %d %d %d %d' % tuple(r[:6]))
    for f, dl in dumpdt(R):
        h = {}
        for x in dl: h[round(x / 8.333)] = h.get(round(x / 8.333), 0) + 1
        print('%s: mean %.2f ms (%.2f fps), vsync multiples %s' % (os.path.basename(f), st.mean(dl), 1000 / st.mean(dl), dict(sorted(h.items()))))
        break
    print('dumps: %d, mtime span %s s (a dump is the last 64 display frames; dumps < 1.8 s apart overlap)' % (len(glob.glob(R + '/dumps/ft*.txt')), (lambda a: max(a) - min(a) if a else '?')([mt(f) for f in glob.glob(R + '/dumps/ft*.txt')])))
if __name__ == '__main__':
    mode = sys.argv[1]
    for R in sys.argv[2:]:
        if mode == 'derive': print('\n'.join(derive(R)))
        else: frames(R)
PYEOF
}
do_start() {
  label=$1; lib=$2; shift 2
  [ -n "$label" ] && [ -f "$lib" ] || { echo "usage: start <label> <libfile> [ENV=val... | TASKSET=nosmt|<cpulist>]"; return 2; }
  case $label in *[!A-Za-z0-9._-]*) echo "bad label"; return 2;; esac
  ts=""; envw=(); for a in "$@"; do case $a in TASKSET=nosmt) ts=$NOSMT;; TASKSET=*) ts=${a#TASKSET=};; *) envw+=("$a");; esac; done
  case $ts in *[!0-9,-]*) echo "bad TASKSET $ts"; return 2;; esac
  [ -z "$ts" ] || taskset -c $ts true || { echo "TASKSET $ts not usable here"; return 2; }
  [ -d "$(rd $label)" ] && { echo "label $label exists, pick a new one"; return 2; }
  $AP stop </dev/null
  cur=$(sha12 $LIB)
  if [ "$cur" != "$ORIG_SHA" ] && [ "$cur" != "$(sha12 $ORIG | cut -c1-12)" ]; then echo "NOTE: installed lib was $cur, not the original"; fi
  [ -f "$ORIG" ] && [ "$(sha12 $ORIG | cut -c1-8)" = "$ORIG_SHA" ] || { echo "saved original is not $ORIG_SHA"; return 1; }
  mkdir -p "$(rd $label)"; R=$(rd $label)
  cp "$lib" "$LIB.new.$$" && chmod --reference="$LIB" "$LIB.new.$$" && mv -f "$LIB.new.$$" "$LIB" || { echo "install failed"; return 1; }
  echo "installed $(sha12 $LIB) (source $(sha12 $lib)) into $LIB"
  echo "$label $(sha12 $LIB) env: ${envw[*]} taskset: ${ts:-none}" > $R/start.txt
  date +%s > $R/launch.time
  ( cd $HOME; setsid nohup ${ts:+taskset -c $ts} env "${envw[@]}" apklayer --instance default run com.gryphline.endfield.gp > $R/game.log 2>&1 < /dev/null & )
  spinwatch $R "$ts"
  echo "launched $label at $(date +%T) env: ${envw[*]} taskset: ${ts:-none} (spin watch pid $(cat $R/watch.pid))"
}
do_stop() {
  killwatch
  $AP stop </dev/null
  cp "$ORIG" "$LIB.new.$$" && chmod --reference="$LIB" "$LIB.new.$$" && mv -f "$LIB.new.$$" "$LIB"
  s=$(sha12 $LIB); case $s in $ORIG_SHA*) echo "original restored: $s";; *) echo "ERROR: lib is $s, expected $ORIG_SHA"; return 1;; esac
  l=$(ps -eo pid,rss,comm | awk -v c=$GAMECOMM '$3==c||$3=="apklayer-shell"||$3=="apklayer"{print}')
  if [ -n "$l" ]; then echo "still running (check, may be foreign):"; echo "$l"; else echo "no game process left"; fi
}
# last telemetry: prints "up p50 p99" of the newest line and whether the last 4 lines are settled
settled() { # settled <label> -> "up=N settled=yes|NO p50=.. spread=.. range=.. lite=..": last 6 lines, rule as in is_settled() above
  # the original library prints no telemetry: nothing to judge, "n/a" passes (the caller's uptime gate, AB_UP, is all there is)
  grep -aq berberis-telemetry $(rd $1)/game.log 2>/dev/null || { echo "up=? settled=n/a(no telemetry: uptime only)"; return; }
  # r14: fields are read by name (the order in the telemetry line is not relied on)
  grep -a berberis-telemetry $(rd $1)/game.log 2>/dev/null | tail -6 | \
    awk 'function g(k,  r){ if (match($0, " " k "=[0-9]+")) { r=substr($0, RSTART+length(k)+2, RLENGTH-length(k)-2); return r+0 } return -1 }
      {n++; up[n]=g("up_s"); li[n]=g("lite"); p[n]=g("p50_ms"); d[n]=g("p99_ms")-p[n]; if(n==1||p[n]<mn)mn=p[n]; if(n==1||p[n]>mx)mx=p[n]}
      END{for(i=1;i<=n;i++)for(j=i+1;j<=n;j++)if(d[j]<d[i]){t=d[i];d[i]=d[j];d[j]=t}
          dt=up[n]-up[1]; gr=(dt>0&&li[1]>0)?(li[n]-li[1])*100.0/li[1]*10/dt:99; sp=(d[3]+d[4])/2
          ok=(n>=6&&sp<=8&&mx-mn<=2&&gr<0.05); printf "up=%d settled=%s p50=%d spread=%.0f range=%d lite_growth=%.3f%%/10s", up[n], ok?"yes":"NO", p[n], sp, mx-mn, gr}'
}
ticks() { # ticks <pid>: "tid comm cpu-ticks" of every thread (comm has no spaces for the threads that matter)
  for f in /proc/$1/task/*/stat; do cat $f 2>/dev/null; done | sed 's/^\([0-9]*\) (\(.*\)) \(.*\)$/\1 \2 \3/' | awk '{print $1, $2, $14+$15}'
}
spin_by_ticks() { # spin_by_ticks <run> <secs>: a later UnityMain that used >= 50% of a core over the whole measure = the spin thread, also when the watcher (10 s window) was too late
  awk -v secs=$2 -v ck=$(getconf CLK_TCK) -v c=$SPIN_COMM 'FNR==NR{a[$1]=$3; next} $2==c{if(!m||$1<m)m=$1; t[$1]=$3} END{for(x in t) if(x!=m&&(x in a)){p=(t[x]-a[x])/ck/secs*100; if(p>=50)printf "%s %.0f\n", x, p}}' $1/ticks.start $1/ticks.end | head -1
}
do_measure() {
  label=$1; part=${2:-all}; R=$(rd $label); [ -d "$R" ] || { echo "no run $label"; return 2; }
  P=$(gamepid); [ -n "$P" ] || { echo "no game process"; return 1; }
  echo "label $label pid $P part $part"
  l=$(cat $R/launch.time); up=$(( $(date +%s) - l ))
  rm -f $R/uptime.txt; mark() { echo "$1 $(( $(date +%s) - l ))" >> $R/uptime.txt; }   # r14: uptime (s since launch) at every step, into summary.txt as up_<step>
  mark measure_start
  echo "proc_age_s $(awk -v st=$(awk '{print $22}' /proc/$P/stat) -v ck=$(getconf CLK_TCK) '{printf "%d", $1-st/ck}' /proc/uptime)" >> $R/uptime.txt   # cross-check: age of the java process
  echo "uptime at measure start: $up s; telemetry $(settled $label)"
  [ -f $R/SPIN ] && echo "WARNING: SPIN thread detected before this measure ($(head -1 $R/SPIN)): do not use this session"
  ticks $P > $R/ticks.start; t_start=$(date +%s)
  echo "affinity: $(cat /proc/$P/task/*/status 2>/dev/null | awk '/^Cpus_allowed_list/{c[$2]++} END{for(k in c)printf "%s x%d ", k, c[k]}')" | tee $R/affinity.txt
  case "$(settled $label)" in *settled=NO*) echo "WARNING: telemetry not settled (spread > 8 ms, p50 moving, lite still growing or < 6 lines): warm-up, do not compare";; esac
  [ $up -lt 270 ] && echo "WARNING: uptime < 270 s"
  every=0; [ $part = all ] || [ $part = ab ] && every=1
  grep -a berberis-telemetry $R/game.log | tail -1 | sed 's/^.*berberis-telemetry //' > $R/telemetry.start.txt   # before any perf/dump: not perturbed by them
  rm -f $R/sys.txt; sysinfo $R/sys.txt start
  if [ $part = fps ] || [ $every = 1 ]; then rm -rf $R/dumps; mkdir -p $R/dumps; takedump $R/dumps; fi
  # STAT_REP windows of 10 s each, whole process (stat, stat.2, ...) and UnityMain thread (ustat, ustat.2, ...), alternating; dumps (>= 10 s apart)
  # go after stat 1, stat 2 and ustat 1 (not after perf record: that one slows the game and its window is dropped). derive pools the windows.
  tid=$(ps -L -p $P -o tid=,comm= | awk '$2=="UnityMain"{print $1}' | sort -n | head -1)   # r14: the first (lowest tid) UnityMain, never a later spin thread
  if [ $part = stat ] || [ $part = ustat ] || [ $every = 1 ]; then rm -f $R/stat.txt $R/stat.[0-9].txt $R/ustat.txt $R/ustat.[0-9].txt; fi
  for k in $(seq 1 $STAT_REP); do
    sfx=.$k.txt; [ $k = 1 ] && sfx=.txt
    if [ $part = stat ] || [ $every = 1 ]; then
      [ $k = 1 ] && awk '/^cpu MHz/{s+=$4;n++} END{printf "MHZ_before %.0f\n", s/n}' /proc/cpuinfo | tee $R/mhz.txt
      mark stat${k}_start; timeout -s KILL 30 $SUDO $PERF stat -p $P -e $EVENTS -o $R/stat$sfx -- sleep 10 </dev/null >/dev/null 2>&1; mark stat${k}_end
      [ $k = 1 ] && { awk '/^cpu MHz/{s+=$4;n++} END{printf "MHZ_after %.0f\n", s/n}' /proc/cpuinfo | tee -a $R/mhz.txt
        sed 's/\.//g' $R/stat.txt | awk '$2=="cycles"{c=$1} $2=="instructions"{i=$1} {if($2~/^[a-zA-Z]/&&$2!="msec")print "  " $2, $1} END{if(c)printf "IPC %.2f  cycles %.1f G\n", i/c, c/1e9}' | tee $R/stat-summary.txt; }
      [ $every = 1 ] && [ $k -le 2 ] && takedump $R/dumps
    fi
    if [ $part = ustat ] || [ $every = 1 ]; then # the UnityMain thread alone (the saturated one): cycles/frame there is the frame cost
      if [ -n "$tid" ]; then
        mark ustat${k}_start; timeout -s KILL 30 $SUDO $PERF stat -t $tid -e cycles,instructions,task-clock -o $R/ustat$sfx -- sleep 10 </dev/null >/dev/null 2>&1; mark ustat${k}_end
        [ $k = 1 ] && { echo "ustat: UnityMain tid $tid"; grep -E 'cycles|instructions|task-clock' $R/ustat.txt; [ $every = 1 ] && takedump $R/dumps; }
      else echo "no UnityMain thread found"; break; fi
    fi
  done
  if [ $part = record ] || [ $part = all ]; then   # last: it slows the game ~5%, so no dump after it
    mark record_start; timeout -s KILL 40 $SUDO timeout -s INT 10 $PERF record -F 999 -p $P -o $R/rec.data </dev/null >$R/rec.log 2>&1
    $SUDO chown $USER $R/rec.data 2>/dev/null
    timeout -s KILL 60 $PERF report -i $R/rec.data --stdio --sort dso 2>/dev/null | grep -v '^#' | grep -v '^$' | head -8 > $R/rec-dso.txt
    timeout -s KILL 60 $PERF report -i $R/rec.data --stdio --comm UnityMain,NativeThread --sort comm,dso 2>/dev/null | grep -v '^#' | grep -v '^$' | head -8 >> $R/rec-dso.txt
    echo "perf record: $(ls -l $R/rec.data | awk '{print $5}') bytes; top dso:"; head -5 $R/rec-dso.txt
  fi
  if [ $part = smaps ] || [ $every = 1 ] || [ $part = all ]; then
    awk '/^[0-9a-f]+-[0-9a-f]+ /{inm=($0 ~ /memfd:exec/); if(inm)nm++; next} inm&&$1=="Rss:"{r+=$2} inm&&$1=="Size:"{z+=$2} END{printf "MEMFD_EXEC maps=%d rss_mb=%.1f size_mb=%.1f\n", nm, r/1024, z/1024}' /proc/$P/smaps | tee $R/smaps.txt
    echo "PROC_RSS_MB $(awk '/VmRSS/{printf "%.0f",$2/1024}' /proc/$P/status)" | tee -a $R/smaps.txt
  fi
  if [ $part = misc ] || [ $every = 1 ] || [ $part = all ]; then
    grep berberis-telemetry $R/game.log | tail -1 | sed 's/^.*berberis-telemetry //' > $R/telemetry.txt
    echo "TELEMETRY $(cat $R/telemetry.txt | cut -c1-600)"
  fi
  sysinfo $R/sys.txt end; mark measure_end
  ticks $P > $R/ticks.end; sp=$(spin_by_ticks $R $(( $(date +%s) - t_start + 1 )))
  if [ -n "$sp" ] && [ ! -f $R/SPIN ]; then echo "SPIN thread tid ${sp% *} comm $SPIN_COMM cpu ${sp#* }% averaged over the measure (found by tick delta, up_s $(( $(date +%s) - l )))" > $R/SPIN; fi
  [ -f $R/SPIN ] && echo "WARNING: SPIN thread detected during this session: $(head -1 $R/SPIN)"
  [ -d $R/dumps ] && { dirfps $R/dumps | tee $R/fps.txt; }
  # compact summary file for compare
  { echo "label $label"; cat $R/start.txt 2>/dev/null | sed 's/^/start /'
    sed -n 's/^FPS mean=\(.*\) min=\(.*\) max=\(.*\) n=.*/fps_mean \1\nfps_min \2\nfps_max \3/p' $R/fps.txt 2>/dev/null
    sed -n 's/^IPC /ipc /p' $R/stat-summary.txt 2>/dev/null
    cat $R/mhz.txt 2>/dev/null | tr ' ' '=' | sed 's/=/ /'
    sed 's/^/up_/' $R/uptime.txt 2>/dev/null; sed 's/^/affinity /' $R/affinity.txt 2>/dev/null | sed 's/affinity affinity: /affinity /'
    [ -f $R/SPIN ] && echo "spin_detected 1" || echo "spin_detected 0"
    sed -n 's/^MEMFD_EXEC /memfd /p;s/^PROC_RSS_MB /rss_mb /p' $R/smaps.txt 2>/dev/null
    # tel_*: the line before the first perf/dump (telemetry.start.txt); the end line (telemetry.txt) is perturbed by perf record
    [ -s $R/telemetry.start.txt ] && sed 's/^/ /' $R/telemetry.start.txt | grep -o ' \(up_s\|up_ms\|ftot\|heavy\|lite\|p50_ms\|p99_ms\|frames\)=[0-9]*' | sed 's/^ /tel /;s/=/ /'
    [ -s $R/stat.txt ] && sed 's/\.//g' $R/stat.txt | awk '$2~/^[a-zA-Z]/&&$2!="seconds"&&$2!="counter"&&$2!="Performance"&&$2!="msec"{print "stat " $2, $1}'
  } > $R/summary.txt
  echo "--- summary ($R/summary.txt)"; cat $R/summary.txt
  echo "--- derived (per frame, see fix/METHOD-drift.md)"; helper derive $R
}
# ---- ab queue: $T/runs/.ab/{items,idx,phase,pairs}; one step per call, no waiting
AB=$T/runs/.ab
ab_item() { sed -n "$(( $1 + 1 ))p" $AB/items; }  # label|lib|env...
ab_start_cur() {
  local i=$(cat $AB/idx) it label lib env
  it=$(ab_item $i); label=${it%%|*}; it=${it#*|}; lib=${it%%|*}; env=${it#*|}; env=${env%|*}
  do_start "$label" "$lib" $env && echo started > $AB/phase || echo failed > $AB/phase
}
ab_advance() { # ab_advance: next item (try counter reset), start it, or finish the queue
  local i=$(cat $AB/idx); echo $((i+1)) > $AB/idx; echo none > $AB/phase; echo 0 > $AB/try
  if [ $((i+1)) -lt $(wc -l < $AB/items) ]; then ab_start_cur; echo "AB: advanced, started $(ab_item $((i+1)) | cut -d'|' -f1)"; else echo "queue done"; ab_report; echo "AB: done"; fi
}
ab_retry() { # ab_retry <label> <why>: stop, keep the bad session as <label>.<why><n> (evidence, not used), restart the same item; after AB_RETRY tries skip it
  local label=$1 why=$2 c
  do_stop; c=$(( $(cat $AB/try 2>/dev/null || echo 0) + 1 ))
  [ -d $(rd $label) ] && mv $(rd $label) $(rd $label).$why$c
  if [ $c -gt $AB_RETRY ]; then echo "$label: $why $c times, SKIPPED (the pair is missing in the report)"; ab_advance
  else echo $c > $AB/try; echo "$label: $why, discarded as $label.$why$c; restarting (try $c of $AB_RETRY)"; ab_start_cur; echo "AB: retry $why $c"; fi
}
ab_report() {
  [ -d $AB ] || { echo "no queue"; return 2; }
  local n=$(wc -l < $AB/items) i it label
  echo "session           up  settled p50  instr/frame(M) cycles/frame(M)  GHz   ut_cyc/frame(M)  fps   tctl gpu_busy"
  for i in $(seq 0 $((n-1))); do it=$(ab_item $i); label=${it%%|*}
    [ -f $(rd $label)/stat.txt ] || { echo "$label (not measured)"; continue; }
    { helper derive $(rd $label); sed -n 's/^fps_mean /fps /p' $(rd $label)/summary.txt; } | awk -v L=$label '{v[$1]=$2} END{printf "%-16s %4s %5s %6s %10s %12s %8s %12s %8s %4s %s\n", L, v["up_meas_s"], v["settled"], v["tel_p50_ms"], v["instr_per_frame_M"], v["cycles_per_frame_M"], v["ghz"], v["ut_cycles_per_frame_M"], v["fps"], v["tctl_c"], v["gpu_busy"]}'
  done
  # paired ratios B/A per metric (pair k = first A.k and first B.k in the queue)
  local pairs=$(cat $AB/pairs) k
  for k in $(seq 1 $pairs); do
    for v in A B; do
      lab=$(awk -F'|' -v v=$v -v k=$k '{split($1,a,"."); if(a[length(a)]==k && $4==v){print $1; exit}}' $AB/items)
      helper derive $(rd $lab) | sed "s/^/$v $k /"
    done
  done | awk -v aa=$(cat $AB/aa 2>/dev/null || echo 0) '{m=$3; val=$4+0; x[$1,$2,m]=val; seen[m]=1; if($2>np)np=$2}
    END{n=split("tel_p50_ms tel_p50_60s instr_per_frame_M cycles_per_frame_M ut_instr_per_frame_M ut_cycles_per_frame_M ghz ut_ghz ipc ut_ipc",ms," ");
      printf "\npaired ratio B/A (per pair), mean, sd, se; |mean-1| > 2*se means a difference beyond session noise\n";
      for(j=1;j<=n;j++){m=ms[j]; c=0; s=0; ss=0; for(k=1;k<=np;k++){a=x["A",k,m]; b=x["B",k,m]; if(a>0&&b>0){r=b/a; c++; s+=r; ss+=r*r; rs=rs sprintf(" %.3f",r)}}
        if(c>0){mean=s/c; sd=(c>1)?sqrt((ss-c*mean*mean)/(c-1)):0; sdu=(c<4&&sd<0.04)?0.04:sd; printf "%-24s n=%d mean=%.3f sd=%.3f se=%.3f  detectable(80%% power) %.1f%% [%s ]\n",m,c,mean,sd,sd/sqrt(c),280*sdu/sqrt(c),rs}; rs=""}
      if(aa) printf "\nA/A CALIBRATION: both arms are the same library and settings, the true ratio is 1.000. mean-1 = order/position/session bias, sd = the noise floor of ONE pair (se = sd/sqrt(n)).\n  Use it: a later A/B difference counts only if |ratio-1| is above 2x this sd/sqrt(npairs) AND above this |mean-1|.\n";
      printf "\nuptime check (pairs measured more than 120 s apart in uptime differ in warm-up state; ABBA cancels a trend only if both arms are measured at about the same uptime):\n";
      for(k=1;k<=np;k++){d=x["B",k,"up_meas_s"]-x["A",k,"up_meas_s"]; printf "  pair %d: A %ds  B %ds%s\n",k,x["A",k,"up_meas_s"],x["B",k,"up_meas_s"],(d>120||d<-120)?"  WARNING uptime differs":""}
      printf "\nscene check (gpu_busy %% at measure; pairs whose A and B differ by > 8 points are not the same scene, drop or repeat them):\n";
      for(k=1;k<=np;k++){d=x["B",k,"gpu_busy"]-x["A",k,"gpu_busy"]; printf "  pair %d: A %d  B %d%s\n",k,x["A",k,"gpu_busy"],x["B",k,"gpu_busy"],(d>8||d<-8)?"  WARNING scene differs":""}}'
}
cmd=$1; shift
case $cmd in
start) do_start "$@";;
status)
  R=$(ls -dt $T/runs/*/ 2>/dev/null | head -1); [ -n "$R" ] || { echo "no run"; exit 0; }
  echo "run: $(basename $R)  $(cat $R/start.txt)"
  now=$(date +%s); l=$(cat $R/launch.time); echo "uptime: $((now-l)) s"
  if grep -q 'Creating surface for consumer VRI\[U8UnityContext\]' $R/game.log; then echo "surface: created"; else echo "surface: NOT yet"; fi
  grep -a 'berberis-telemetry' $R/game.log | tail -1 | grep -o 'up_s=[0-9]* \(up_ms=[0-9]* ftot=[0-9]* \)\?lite=[0-9]* heavy=[0-9]*\|gearup=[^ ]*\|frames=[0-9]* p50_ms=[0-9]* p99_ms=[0-9]* max_ms=[0-9]*' | tr '\n' ' '; echo
  echo "$(settled $(basename $R))"
  p=$(gamepid); [ -n "$p" ] && echo "java pid $p rss $(awk '/VmRSS/{print $2/1024" MB"}' /proc/$p/status)" || echo "no java process"
  tail -2 $R/game.log | cut -c1-160
  ;;
measure) do_measure "$@";;
stop) do_stop;;
compare)
  [ -f $(rd $1)/summary.txt ] && [ -f $(rd $2)/summary.txt ] || { echo "need measure run for both ($(rd $1) $(rd $2))"; exit 2; }
  for x in $1 $2; do { cat $(rd $x)/summary.txt; helper derive $(rd $x); } > /tmp/gt-cmp.$$.$x; done
  awk -v A="$1" -v B="$2" 'FNR==1{f++} $1=="start"{next} {k=$1; v=$0; sub(/^[^ ]+ /,"",v); if($1=="stat"||$1=="tel"){k=$1" "$2; v=$3} if(!(k in o)){o[k]=++n; key[n]=k} val[f,k]=v}
    END{printf "%-26s %-18s %-18s %s\n","",A,B,"ratio B/A"; for(i=1;i<=n;i++){k=key[i]; x=val[1,k]; y=val[2,k]; r=""; if(x+0>0&&y ~ /^[0-9.]+$/&&x ~ /^[0-9.]+$/) r=sprintf("%.2f",y/x); printf "%-26s %-18s %-18s %s\n",k,x,y,r}}' /tmp/gt-cmp.$$.$1 /tmp/gt-cmp.$$.$2
  rm -f /tmp/gt-cmp.$$.$1 /tmp/gt-cmp.$$.$2
  echo "(compare per-frame rows: instr_per_frame_M, cycles_per_frame_M, ghz, up_meas_s, settled; fps_* is a vsync staircase)"
  ;;
frames) for x in "$@"; do helper frames $(rd $x); done;;
fps) dirfps "${1/#\~/$HOME}";;
ab)
  case $1 in
  next)
    [ -d $AB ] || { echo "no queue (ab [--pairs N] A... -- B...)"; exit 2; }
    n=$(wc -l < $AB/items); i=$(cat $AB/idx); ph=$(cat $AB/phase)
    [ $i -ge $n ] && { echo "queue done"; ab_report; echo "AB: done"; exit 0; }
    it=$(ab_item $i); label=${it%%|*}; R=$(rd $label)
    if [ $ph = failed ]; then ab_retry $label startfail; exit 0; fi
    if [ $ph != started ]; then ab_start_cur; echo "next call: when uptime >= $AB_UP s and settled (ab status)"; echo "AB: started $label, wait $AB_UP"; exit 0; fi
    l=$(cat $R/launch.time); up=$(( $(date +%s) - l ))
    if [ -f $R/SPIN ]; then echo "$label: SPIN thread: $(head -1 $R/SPIN)"; ab_retry $label spin; exit 0; fi
    { [ -f $R/watch.pid ] && kill -0 $(cat $R/watch.pid) 2>/dev/null; } || echo "NOTE: spin watcher is not running ($(tail -1 $R/spinwatch.out 2>/dev/null)); the tick check at the end of the measure still looks for a spin thread"
    if [ $up -gt 90 ] && [ -z "$(gamepid)" ]; then echo "$label: game process is gone at uptime $up s"; ab_retry $label dead; exit 0; fi
    s=$(settled $label)
    if [ $up -lt $AB_UP ] || { [ -z "${s##*settled=NO*}" ] && [ $up -lt $AB_MAXUP ]; }; then
      w=$((AB_UP - up)); [ $w -lt 30 ] && w=30
      echo "$label: uptime $up s (need $AB_UP and settled, give up waiting at $AB_MAXUP); $s: call again later"; echo "AB: wait $w"; exit 3
    fi
    [ -z "${s##*settled=NO*}" ] && echo "NOTE: measured unsettled after $AB_MAXUP s (flagged settled=NO in the report)"
    do_measure $label ab | tail -40
    if [ -f $R/SPIN ]; then echo "$label: SPIN thread appeared during the measure: session discarded"; ab_retry $label spin; exit 0; fi
    do_stop; ab_advance
    ;;
  status)
    [ -d $AB ] || { echo "no queue"; exit 0; }
    echo "idx $(cat $AB/idx)/$(wc -l < $AB/items) phase $(cat $AB/phase) pairs $(cat $AB/pairs) mode $([ "$(cat $AB/aa)" = 1 ] && echo A/A-calibration || echo A/B) retries-this-item $(cat $AB/try)/$AB_RETRY"; cut -d'|' -f1,4 $AB/items | tr '\n' ' '; echo
    i=$(cat $AB/idx); [ $i -lt $(wc -l < $AB/items) ] && { it=$(ab_item $i); label=${it%%|*}; [ -f $(rd $label)/launch.time ] && echo "$label uptime $(( $(date +%s) - $(cat $(rd $label)/launch.time) )) s; $(settled $label); spin: $([ -f $(rd $label)/SPIN ] && head -1 $(rd $label)/SPIN || echo none; tail -1 $(rd $label)/spin.log 2>/dev/null)"; }
    ;;
  report) ab_report;;
  abort) rm -rf $AB; echo "queue dropped (a running game is NOT stopped: gametest stop)";;
  *)
    pairs=3; aa=0
    while :; do case $1 in --pairs) pairs=$2; shift 2;; --aa) aa=1; shift;; *) break;; esac; done
    if [ $aa = 1 ]; then   # A/A calibration: one library + settings run as both arms (labels <label>-A.k, <label>-B.k)
      [ $# -ge 2 ] || { echo "usage: ab --aa [--pairs N] <label> <lib> [ENV..]"; exit 2; }
      la=$1-A; lb=$1-B; liba=$2; libb=$2; shift 2; enva=("$@"); envb=("$@")
    else
    la=$1; liba=$2; shift 2; enva=(); while [ $# -gt 0 ] && [ "$1" != -- ]; do enva+=("$1"); shift; done
    [ "$1" = -- ] || { echo "usage: ab [--pairs N] <labelA> <libA> [ENV..] -- <labelB> <libB> [ENV..]   |   ab --aa [--pairs N] <label> <lib> [ENV..]"; exit 2; }
    shift; lb=$1; libb=$2; shift 2; envb=("$@")
    fi
    case $pairs in ''|*[!0-9]*) echo "bad --pairs"; exit 2;; esac
    [ -f "$liba" ] && [ -f "$libb" ] || { echo "lib file missing"; exit 2; }
    [ -d $AB ] && { echo "a queue exists (ab status / ab abort)"; exit 2; }
    mkdir -p $AB; : > $AB/items
    for k in $(seq 1 $pairs); do
      if [ $((k % 2)) -eq 1 ]; then o="A B"; else o="B A"; fi
      for v in $o; do
        if [ $v = A ]; then echo "$la.$k|$liba|${enva[*]}|A" >> $AB/items; else echo "$lb.$k|$libb|${envb[*]}|B" >> $AB/items; fi
      done
    done
    echo 0 > $AB/idx; echo none > $AB/phase; echo $pairs > $AB/pairs; echo $aa > $AB/aa; echo 0 > $AB/try
    echo "queued $((2*pairs)) sessions (ABBA order):"; cut -d'|' -f1,3 $AB/items; echo "run: gametest ab next (starts the first), then again every few minutes"
    ;;
  esac;;
*) sed -n '2,24p' "$0" 2>/dev/null; echo "unknown command"; exit 2;;
esac
