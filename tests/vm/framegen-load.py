#!/usr/bin/env python3
"""framegen-load: how even frame generation's pictures are in the real shell while the GPU is overloaded, and where a late picture's time goes. A measurement,
no pass or fail (that is framegen-window.py, whose hidden KWin and test game this uses; the desktop is not touched, no Android). The load is real GPU work:
of a process of its own (tests/hals/gpu-load.c: a share of the time, in long or short passes) and / or of the test game itself (framegen-client.c). Both ask for
the low priority an app's GL context has (aosp/hals/graphics/GpuPriority.h). At most 45 s of load for one command.
  BUILD=<meson build dir> framegen-load.py [--runs N] [--seconds S] [--fg N] [--fps N] [--filter F] [--size WxH] [--normal] [--no-trace] [--raw DIR] [--flush N] [--shell DIR] [--angle DIR] [--k K] [case ...]
    a case game<ms> (game16): the test game draws a real game's render passes (tests/hals/gpu-scene.h), so many ms of GPU work a frame, 15 % more or less over 4 s;
      --fps is then the game's own limit, and "held" counts against the frames it really gets done. vk<ms>: by Vulkan (gpu-scene-vk.h: one vkQueueSubmit a frame). +load behind it: with the load process of "half" beside it
    --shell DIR: the shell of another build dir (old against new under the very same game)   --k K: the scene's amount of work, not measured anew
    --angle DIR: the test game draws through the Linux ANGLE there (Vulkan), as an Android game does on NVIDIA; ANGLE_* of the environment reach it
    --flush N: both loads submit every N passes; else a frame of theirs is one submission, and on NVIDIA nobody else gets the GPU before its end (a real game's
      frame is a submission a render target or finer)
    --no-trace: only the shell's own statistics (12 s or more), to see what the trace itself costs
    --normal: the load process at the normal priority     --raw DIR: keep the traces and logs there     APKLAYER_* of the environment reach the shell
  --hz 144: the virtual display's rate (tests/native/kwin-nvidia.c)
APKLAYER_TEST_COMPOSITOR=sway|labwc|cage|mutter: under that one (tests/lib/compositors.py).
Needs kwin_wayland, qdbus6, dbus-daemon and a GPU of the host; nothing else on that GPU. One line a run, then each case's mean and spread:
  interval   between new pictures on screen (the frame callback after each commit): avg, sd, p95, worst; "held": the share over 1.5 x the refreshes a picture is meant for
  motion off, gaps   the same two by the refreshes the shell drew for: how many ms the motion between two pictures differs from the time between them, and the share of gaps
  unsteady   how far what is on screen lies off an even motion, rms ms, by those refreshes and by the callbacks; few pictures raise it as gaps do
  age        from the place on the game's clock a picture shows to that callback (a frame and the margin by design)
  buffer     the game's longest wait for a free buffer, and its waits over 1 ms a second
and for the pictures that were committed (medians / p95, ms): gpu: submitted until the GPU really ended it (behind the game; GPU timestamps, set to our clock by the soonest
fence), also of a pair's first picture (it has the motion estimate) and of the others; own: its GPU time (the time
other processes had the GPU between its parts included); fence: that end until its fence signalled; wake: the signal until the main loop knew. refreshes a picture was on screen: sway, labwc and cage only, by their output's own page flips (a repeated picture counts as one).
late: committed for a later
refresh than it was drawn for; missed: committed in time (1 ms before its refresh), but called back a refresh later: the compositor's doing; dropped: drawn for nothing"""
import argparse
import bisect
import os
from pathlib import Path
import re
import shutil
import statistics as st
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'tests/lib'))
import compositors  # noqa: E402
import headless  # noqa: E402
if compositors.NAME == 'kwin' and not shutil.which('kwin_wayland'): sys.exit('SKIP kwin_wayland is not installed')
BUILD = Path(os.environ.get('BUILD', ROOT / 'b')).resolve()
CLIENT, LOAD = BUILD / 'bridge/hals/graphics/framegen-client', BUILD / 'bridge/hals/graphics/gpu-load'
for f in (CLIENT, LOAD):
    if not f.exists(): sys.exit('FAIL no %s: ninja -C %s' % (f, BUILD))
W, H, HZ = 1920, 1080, 60
WARM = 2           # seconds of pictures before the measurement: the game's median, the margin
START = 3          # what the first picture takes at most, nearly always (framegen's programs), with the game's load on already
#          name            the load process: share %, ms a pass   the game's own work a frame: passes, ms a pass
CASES = {'spare':          (None, None),
         'half':           ((50, 2), None),
         'full-short':     ((100, 0.5), None),
         'full-long':      ((100, 8), None),
         'bound-short':    (None, (80, 0.5)),
         'bound-long':     (None, (5, 8)),
         'one-draw':       (None, (1, 40)),
         'both':           ((100, 2), (10, 2))}


STATS = re.compile(r'framegen: app .*? ([\d.]+) pictures/s, .*? (\d+) late pictures, .*?picture interval avg ([\d.]+) ms sd ([\d.]+) max ([\d.]+), .*?margin ([\d.]+) ms')
RATE = re.compile(r'redrawn every [\d.]+ ms \(([\d.]+) Hz\), its output says ([\d.]+) Hz: pacing on the measured')


SCENE = re.compile(r'(?:game|vk)(\d+)(\+load)?$')
def pct(v, p): return sorted(v)[min(len(v) - 1, int(len(v) * p))] if v else float('nan')
def ms(v): return [x / 1000 for x in v]


def analyse(trace, client, t0, t1, per, fps, fg):
    """The figures of the time t0..t1 (us)."""
    cb, app, pics, ends, dropped = [], [], [], [], 0
    for line in trace.splitlines():
        f = line.split()
        try:
            if f[0] == 'C': cb.append(int(f[1]))
            elif f[0] == 'A': app.append(int(f[1]))
            elif f[0] == 'G': ends.append((int(f[1]), int(f[2])))
            elif f[0] == 'P': pics.append([float(x) for x in f[1:]])
            elif f[0] == 'D' and t0 <= int(f[2]) < t1: dropped += 1
        except (IndexError, ValueError): pass  # the last line, cut off
    shown, k = [], 0
    for p in pics:  # each commit asks for a callback: the first one after it
        while k < len(cb) and cb[k] <= p[5]: k += 1
        if k < len(cb) and t0 <= p[5] < t1: shown.append((cb[k], p))
    if len(shown) < 3: return None
    iv = ms([b[0] - a[0] for a, b in zip(shown, shown[1:])])
    secs = (t1 - t0) / 1e6
    r = {'pictures': len(shown) / secs, 'app': sum(t0 <= a < t1 for a in app) / secs, 'avg': st.mean(iv), 'sd': st.pstdev(iv), 'p95': pct(iv, .95), 'worst': max(iv)}
    want = 1000 / min(HZ, (fps or r['app']) * fg)
    r['held'] = 100 * sum(i > 1.5 * want for i in iv) / len(iv)
    # by the refreshes the shell meant, whatever the compositor's callbacks did behind the GPU (a virtual KWin calls back when it has drawn): how far the motion between two
    # pictures is from the time between them, and the share of pictures over 1.5 x their distance after the one before
    due = [((b[9] - a[9]) / 1000, (b[7] - a[7]) / 1000) for (_, a), (_, b) in zip(shown, shown[1:]) if a[9] and b[9]]
    r['off'], r['gaps'] = (st.mean(abs(m - d) for d, m in due), 100 * sum(d > 1.5 * max(want, 1000 / HZ) for d, _ in due) / len(due)) if due else (float('nan'),) * 2
    r['uns'], r['unscb'] = unsteady([(p[9], p[7]) for _, p in shown if p[9]]), unsteady([(c, p[7]) for c, p in shown])
    age = ms([c - p[7] for c, p in shown])
    r['age'], r['age95'] = st.mean(age), pct(age, .95)
    ends.sort()
    at = [e[0] for e in ends]
    gpu = {}  # a picture: its last pass is the newest one submitted before it, at most 5 ms before
    for _, p in shown:
        i = bisect.bisect_right(at, p[2]) - 1
        if i >= 0 and p[2] - at[i] < 5000: gpu[p[2]] = ends[i][1]
    # the GPU's clock has its own zero: the fence that signalled soonest after its picture's end is taken as signalled at once
    zero = min((p[3] - gpu[p[2]] for _, p in shown if p[2] in gpu), default=0)
    gpu = {k: v + zero for k, v in gpu.items()}
    own = [p[6] / 1000 for _, p in shown if p[6] >= 0]
    queue = [(gpu[p[2]] - p[2]) / 1000 for _, p in shown if p[2] in gpu]
    fence = [(p[3] - gpu[p[2]]) / 1000 for _, p in shown if p[2] in gpu]
    wake = ms([p[4] - p[3] for _, p in shown])
    for n, v in (('own', own), ('gpu', queue), ('fence', fence), ('wake', wake)): r[n], r[n + '95'] = st.median(v) if v else float('nan'), pct(v, .95)
    late = [p for _, p in shown if p[1] > p[0]]
    r['late'] = 100 * len(late) / len(shown)
    r['missed'] = 100 * sum(p[9] and p[5] < p[9] - 1000 and c > p[9] + per * 500 for c, p in shown) / len(shown)
    r['dropped'] = dropped / secs
    for n, f in (('first', 1), ('other', 0)): r[n] = pct([(gpu[p[2]] - p[2]) / 1000 for _, p in shown if p[2] in gpu and p[8] == f], .5)
    waits = [float(b) for a, b in re.findall(r'^buffer ([\d.]+) ([\d.]+)$', client, re.M) if t0 / 1e6 <= float(a) < t1 / 1e6]
    r['bufmax'], r['bufs'] = max(waits, default=0), len(waits) / secs
    return r


def unsteady(shown):
    """shown: (time, place on the app's clock) of each picture, us: how far what is on screen lies off an even motion, rms ms (fgsim's "uns"; few pictures raise it too)."""
    s0 = s1 = s2 = 0
    for (a, p), (b, _) in zip(shown, shown[1:]):
        if b <= a: continue
        x, y = (a - p) / 1000, (b - p) / 1000
        s0 += y - x; s1 += (y * y - x * x) / 2; s2 += (y ** 3 - x ** 3) / 3
    return max(0, s2 / s0 - (s1 / s0) ** 2) ** 0.5 if s0 else float('nan')


def show(name, r):
    print('%-12s app %5.1f fps  pictures %5.1f/s  interval avg %5.1f sd %5.2f p95 %5.1f worst %5.1f held %4.1f%%  motion off %4.2f gaps %4.1f%%  unsteady %.2f (callbacks %.2f)  age %5.1f p95 %5.1f  buffer max %3.0f ms, %4.1f/s | '
          'gpu %.1f/%.1f (a pair\'s first %.0f, others %.0f) own %.2f/%.2f fence %.1f/%.1f wake %.1f/%.1f late %.0f%% missed %.1f%% dropped %.1f/s'
          % (name, r['app'], r['pictures'], r['avg'], r['sd'], r['p95'], r['worst'], r['held'], r['off'], r['gaps'], r['uns'], r['unscb'], r['age'], r['age95'], r['bufmax'], r['bufs'], r['gpu'], r['gpu95'], r['first'], r['other'],
             r['own'], r['own95'], r['fence'], r['fence95'], r['wake'], r['wake95'], r['late'], r['missed'], r['dropped']), flush=True)


def run(name, a, rate, keep, scene):
    game = SCENE.match(name)
    load, burn = CASES['half' if game[2] else 'spare'] if game else CASES[name]
    size = tuple(map(int, a.size.split('x')))
    trace = keep / 'trace'
    trace.unlink(missing_ok=True)
    env = {k: v for k, v in os.environ.items() if k.startswith('APKLAYER_')}
    session = headless.Session(a.shell or BUILD, W, H, 'fgload', dict(env, APKLAYER_TEST_HZ=str(HZ), APKLAYER_FRAMEGEN=str(a.fg), APKLAYER_FRAMEGEN_TRACE='' if a.no_trace else str(trace), __GL_SHADER_DISK_CACHE_PATH=str(keep), MESA_SHADER_CACHE_DIR=str(keep)))
    client = burner = None
    busy = ''
    try:
        env = dict(session.env, **{k: v for k, v in os.environ.items() if k.startswith('FG_')}, APKLAYER_WINDOW_OPEN='fullscreen', APKLAYER_NAVBAR='off', APKLAYER_RENDER_FILTER=a.filter, **({'FG_SCENE': scene[name.split('+')[0]]} if game else {}), **({'FG_SCENE_VK': '1'} if name.startswith('vk') else {}))
        if a.angle:  # by the names the client was linked to
            libs = session.run / 'angle'
            libs.mkdir()
            for want, have in ('libEGL.so.1', 'libEGL_angle.so'), ('libGLESv2.so.2', 'libGLESv2_angle.so'), ('libGLESv2_angle.so', 'libGLESv2_angle.so'): (libs / want).symlink_to(Path(a.angle).resolve() / have)
            env.update({k: v for k, v in os.environ.items() if k.startswith('ANGLE_')}, LD_LIBRARY_PATH=str(libs), ANGLE_DEFAULT_PLATFORM='vulkan', VK_DRIVER_FILES=str(libs / 'icd.json'))
            (libs / 'icd.json').write_text('{"file_format_version": "1.0.0", "ICD": {"library_path": "libEGL_nvidia.so.0", "api_version": "1.4.300"}}')  # NVIDIA's other entry (libGLX_nvidia) needs an X display
        total = a.seconds + WARM + 1
        cmd = [str(CLIENT), 'fg.test', str(a.fps), str(total + 26), *map(str, size), '6', '8'] + ([str(int(burn[1] * rate)), str(burn[0])] if burn else ['0', '0'] if game else [])
        with open(session.run / 'client.log', 'w') as out: client = subprocess.Popen(cmd, env=env, stdout=out, stderr=subprocess.STDOUT)
        try: session.until('picture', lambda: 'framegen: ' in session.log() if a.no_trace else trace.exists() and '\nP ' in trace.read_text(), 25)
        except BaseException: print('the test game: %s %s' % (client.poll(), (session.run / 'client.log').read_text()[-1500:])); raise
        if load:
            with open(session.run / 'load.log', 'w') as out:
                burner = subprocess.Popen([str(LOAD), str(rate), str(load[0]), str(load[1]), str(total)] + ([] if a.normal else ['low']), stdout=out, stderr=subprocess.STDOUT)
        time.sleep(WARM)
        t0 = time.monotonic()
        while time.monotonic() - t0 < a.seconds and client.poll() is None and session.shell.poll() is None: time.sleep(0.1)
        t1 = time.monotonic()
        if client.poll() is not None or session.shell.poll() is not None: print('%s: the client (%s) or the shell (%s) ended' % (name, client.poll(), session.shell.poll()))
        if burner: burner.terminate(); burner.wait(5); busy = (session.run / 'load.log').read_text().split('\n')[1]
        text = (session.run / 'client.log').read_text()
        r = None if a.no_trace else analyse(trace.read_text(), text, t0 * 1e6, t1 * 1e6, 1e6 / HZ, 0 if game else a.fps, a.fg)
        if r: show(name, r)
        elif not a.no_trace: print('%s: no pictures\n%s' % (name, session.log()[-1500:]))
        beats = session.run / 'vblanks'
        if r and beats.exists():
            v = [int(x) for x in beats.read_text().split()]
            v = [(b - a) * HZ / 1e6 for a, b in zip(v, v[1:]) if t0 * 1e6 <= a < t1 * 1e6]
            print('%-12s refreshes a picture was on screen: %s' % ('', ', '.join('%d (%d times)' % (n, sum(round(x) == n for x in v)) for n in sorted({round(x) for x in v}))))
        m = STATS.findall(session.log())
        for was, now in RATE.findall(session.log()): print('%-12s the shell took the display for one of %s Hz (it has %s)' % ('', was, now))
        said = re.findall(r'framegen: (.*(?:late or missed|for the GPU).*)', session.log())
        for l in said[:6]: print('%-12s the shell: %s' % ('', l))
        if m: print('%-12s the shell\'s own statistics: %s pictures/s, late %s, interval avg %s sd %s max %s ms, margin %s ms' % (('',) + m[-1]))
        if busy: print('%-12s the load process: %s' % ('', '%s ms of work a second done, a frame of it %s ms, at most %s' % tuple(busy.split()[1:4])))
        if a.raw:
            for f in (session.run / 'client.log', session.run / 'shell.log', trace): f.exists() and shutil.copy(f, Path(a.raw) / ('%s-%d-%s' % (name, int(t0), f.name)))
        return r
    finally:
        for p in (burner, client):
            if p and p.poll() is None: p.terminate(); p.wait(5)
        session.close()


ap = argparse.ArgumentParser()
ap.add_argument('--runs', type=int, default=1); ap.add_argument('--seconds', type=float, default=8); ap.add_argument('--fg', type=int, default=2)
ap.add_argument('--fps', type=float, default=30); ap.add_argument('--filter', default='sgsr1'); ap.add_argument('--size', default='1280x720')
ap.add_argument('--hz', type=int, default=60); ap.add_argument('--normal', action='store_true'); ap.add_argument('--no-trace', action='store_true'); ap.add_argument('--raw'); ap.add_argument('--flush', type=int, default=0); ap.add_argument('--shell'); ap.add_argument('--angle'); ap.add_argument('--k'); ap.add_argument('case', nargs='*')
a = ap.parse_args()
HZ = a.hz
if a.shell and (BUILD / 'bridge/hals/graphics/libkwin-nvidia.so').exists() and not (Path(a.shell) / 'bridge/hals/graphics/libkwin-nvidia.so').exists():
    sys.exit('no libkwin-nvidia.so in %s: its KWin would show nothing, at 60 Hz' % a.shell)
if a.flush: os.environ['FG_FLUSH'] = str(a.flush)
wanted = a.case or list(CASES)
wrong = [c for c in wanted if c not in CASES and not SCENE.match(c)]
if wrong: sys.exit('no case %s; there are %s, game<ms>[+load], vk<ms>[+load]' % (', '.join(wrong), ', '.join(CASES)))
loaded = sum(any(CASES.get(c, (1,))) for c in wanted) * a.runs * (a.seconds + WARM + 1 + START)
if loaded > 45: sys.exit('%.0f s of load; at most 45 in one command: fewer cases, runs or seconds' % loaded)
rate = float(re.search(r'rate ([\d.]+)', subprocess.run([str(LOAD), 'rate'], capture_output=True, text=True).stdout)[1])
scene = {}  # game<ms>, vk<ms>: the amount of work that takes so long
for kind, mode in ('game', 'scene'), ('vk', 'scene-vk'):
    sizes = sorted({SCENE.match(c)[1] for c in wanted if c.startswith(kind)}, key=int)
    if not sizes: continue
    out = '' if a.k else subprocess.run([str(LOAD), mode, *sizes], capture_output=True, text=True).stdout
    print(out, end='')
    scene.update({kind + m: k for m, k in ([(m, a.k) for m in sizes] if a.k else re.findall(r'^scene (\d+) ([\d.]+)', out, re.M))})
print('CPU load %.1f; ' % os.getloadavg()[0], end='')
print('the GPU does %.0f iterations a ms; game %g fps %s, x%d, %s, %dx%d at %d Hz' % (rate, a.fps, a.size, a.fg, a.filter, W, H, HZ))
with tempfile.TemporaryDirectory(prefix='apklayer-fgload-') as keep:
    for c in wanted:
        rs = [r for r in (run(c, a, rate, Path(keep), scene) for _ in range(a.runs)) if r]
        if len(rs) > 1: print('%-12s mean (min to max) of %d: ' % (c, len(rs)) + ', '.join('%s %.1f (%.1f to %.1f)' % (n, st.mean(r[n] for r in rs), min(r[n] for r in rs), max(r[n] for r in rs))
                                                                                          for n in ('app', 'pictures', 'avg', 'sd', 'p95', 'worst', 'held', 'off', 'gaps', 'uns', 'unscb', 'age', 'bufmax', 'gpu', 'own', 'fence', 'wake', 'late', 'missed')))
