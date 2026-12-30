#!/usr/bin/env python3
"""framegen-window: frame generation in the real shell, end to end on the GPU: tests/hals/framegen-client.c (a steady "game" that draws a scrolling pattern
into dmabufs) in a fullscreen window of the built shell, under a KWin of its own with a 60 Hz virtual output (tests/lib/headless.py; the desktop is not
touched, no Android). The scheduler alone, on a made-up clock, is tests/bench/fgsim. Cases one after the other, each in a shell of its own;
each runs twice: "first" with an empty shader cache (an app's first start on a PC, or the first after a driver update: the driver compiles
framegen's shaders while the game runs), then with the cache that run left. Checked:
  the app gets a free buffer within WAIT_MS and keeps its frame rate; the shell lives
  framegen's own statistics (the shell's log, 10 s of pictures): no picture interval over INTERVAL_MS, the wanted pictures a second (its count of late
  pictures is only printed: at 60 fps x2 it counts pictures done just after the callback that still make their refresh)
  the cases reset-*: the filter's GL context loses everything after a few seconds, as after a GPU reset (injected, no real one): the shell notices, and all the rest holds
  the screen (KWin's ScreenShot2, elsewhere grim, taken after the statistics: a capture costs GPU time): the pattern as one sharp picture, not blank, torn or two frames
  blended; the HUD block still; the picture at most AGE_MS old; the pictures go forward, and with framegen on a game slower than the display some lie between two of its frames
  BUILD=<meson build dir> (default b) framegen-window.py [-v] [case ...]      -v: the shell's log of every case
APKLAYER_TEST_COMPOSITOR=sway|labwc|cage|mutter: under that one (tests/lib/compositors.py).
Needs kwin_wayland, qdbus6, dbus-daemon, python3-gi and a GPU of the host. Timing: do not run it beside another load; the case
"off" (no framegen) is the control: when it fails, the PC was too busy and the other cases' times say nothing."""
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'tests/lib'))
import compositors  # noqa: E402
import headless  # noqa: E402
if compositors.NAME == 'kwin' and not shutil.which('kwin_wayland'): sys.exit('SKIP kwin_wayland is not installed')
try: from gi.repository import Gio, GLib  # noqa: E402
except ImportError: sys.exit('SKIP python3-gi is not installed')
BUILD = Path(os.environ.get('BUILD', ROOT / 'b')).resolve()
CLIENT = BUILD / 'bridge/hals/graphics/framegen-client'
if not CLIENT.exists(): sys.exit('FAIL no %s: ninja -C %s (it needs gbm, libdrm, egl and glesv2)' % (CLIENT, BUILD))
W, H, HZ = 1280, 800, 60
WAIT_MS = 100      # an app that waits longer for a buffer stutters by itself
INTERVAL_MS = 100  # six refreshes: a hitch anyone sees
AGE_MS = 250
SHOTS = 6
STEP = 8           # pixels the pattern moves a frame of the app
BUFFERS = 6        # what the vdisplay HAL keeps acquired at most (aosp/hals/graphics/vdisplay, kSlots - 2)
#        name            filter    framegen  app fps  app's size
CASES = [('off',         'sgsr1',  None,     60,      (768, 480)),
         ('sgsr1-x2-30', 'sgsr1',  2,        30,      (768, 480)),
         ('sgsr1-x4-15', 'sgsr1',  4,        15,      (768, 480)),
         ('neural-x2-30', 'neural', 2,       30,      (768, 480)),
         ('native-x2-30', 'sgsr1', 2,        30,      (W, H)),
         ('sgsr1-x2-60', 'sgsr1',  2,        60,      (768, 480)),
         ('integrated-x2-30', 'sgsr1', 2,    30,      (768, 480)),   # ZeroFG alone, as on an integrated GPU (it never started on NVIDIA until 2026-12-26)
         ('feather-x2-30', 'feather', 2,     30,      (768, 480)),   # Feather for both, as render-filter feather and framegen-engine feather set it
         ('feather-x4-15', 'feather', 4,     15,      (768, 480)),
         ('feather-native-x2-30', 'sgsr1', 2, 30,     (W, H)),
         ('feather-filter', 'feather', None, 60,      (768, 480)),
         ('reset-x2-30', 'sgsr1',  2,        30,      (768, 480)),   # the GL context is lost after a few seconds (injected: bridge/shell/sharpen_reset.c)
         ('reset-filter', 'sgsr1', None,     60,      (768, 480))]
RESET = os.environ.get('RESET', '250')  # APKLAYER_GPU_RESET_TEST of the reset cases
STATS = re.compile(r'framegen: app ([\d.]+) fps .*? ([\d.]+) pictures/s, .*? (\d+) late pictures, .*?picture interval avg ([\d.]+) ms sd ([\d.]+) max ([\d.]+)')
failed = []


def case(name, ok, detail=''):
    if not ok: failed.append(name)
    print('%s %s: %s' % ('OK  ' if ok else 'FAIL', name, detail), flush=True)


def cell(x, y):
    """The colour of a cell of the pattern: cell() of the client's shader."""
    m = 0xffffffff
    h = (x * 0x9E3779B1 ^ y * 0x85EBCA77) & m
    h ^= h >> 15; h = h * 0x2C1B3C6D & m; h ^= h >> 12; h = h * 0x297A2D39 & m; h ^= h >> 15
    return tuple(40 + 24 * (h >> s & 7) for s in (0, 3, 6))


class Screen:
    """Captures of the session's output (KWin's ScreenShot2): raw pixels, no image library."""
    def __init__(self, session):
        self.session = session
        if compositors.NAME != 'kwin': return
        flags = Gio.DBusConnectionFlags.AUTHENTICATION_CLIENT | Gio.DBusConnectionFlags.MESSAGE_BUS_CONNECTION
        self.bus = Gio.DBusConnection.new_for_address_sync(session.env['DBUS_SESSION_BUS_ADDRESS'], flags, None, None)

    def capture(self):
        """(time, pixel(x, y) -> (r, g, b)); the time is the middle of the call that captures."""
        if compositors.NAME != 'kwin':
            t0 = time.monotonic()
            w, h, rgb = compositors.capture(self.session)
            if (w, h) != (W, H): raise SystemExit('FAIL a capture of %dx%d' % (w, h))
            return (t0 + time.monotonic()) / 2, lambda x, y: tuple(rgb[(y * w + x) * 3:(y * w + x) * 3 + 3])
        r, w = os.pipe()
        fds = Gio.UnixFDList.new()
        fds.append(w)
        os.close(w)
        t0 = time.monotonic()
        reply, _ = self.bus.call_with_unix_fd_list_sync('org.kde.KWin', '/org/kde/KWin/ScreenShot2', 'org.kde.KWin.ScreenShot2', 'CaptureWorkspace',
                                                        GLib.Variant('(a{sv}h)', ({}, 0)), GLib.VariantType('(a{sv})'), Gio.DBusCallFlags.NONE, 5000, fds, None)
        t1 = time.monotonic()
        del fds  # our end for writing: the pipe ends when KWin's does
        info = reply.unpack()[0]
        with os.fdopen(r, 'rb') as f: data = f.read()
        if info['format'] not in (4, 5, 6): raise SystemExit('FAIL a capture in QImage format %s' % info['format'])  # (A)RGB32: B G R A in memory
        if (info['width'], info['height']) != (W, H): raise SystemExit('FAIL a capture of %dx%d' % (info['width'], info['height']))
        stride = info['stride']
        return (t0 + t1) / 2, lambda x, y: tuple(data[y * stride + x * 4 + 2 - c] for c in range(3))


def position(pixel, size, about):
    """Where the pattern is on screen: (shift in the app's pixels, share of samples with its colours there). about: the shifts to try, whole pixels.
    Samples 2 pixels or more inside a cell count (the filter softens the edges): one sharp picture has nearly all, a mix of two frames 8 pixels apart half."""
    sx, sy = size[0] / W, size[1] / H
    seen = [((x + 0.5) * sx, cy, pixel(x, int((cy * 16 + 8) / sy))) for cy in range(4, size[1] // 16, 3) for x in range(7, W, 13)]
    memo = {}

    def share(shift, samples):
        good = n = 0
        for x, cy, p in samples:
            at = x + shift
            if not 2 <= at % 16 <= 14: continue
            n += 1
            key = int(at) >> 4, cy
            if key not in memo: memo[key] = cell(*key)
            if max(abs(a - b) for a, b in zip(p, memo[key])) <= 20: good += 1
        return good / n
    rough = max(about, key=lambda s: share(s, seen[::7]))
    fine = {s: share(s, seen) for s in (rough + i / 2 for i in range(-20, 21))}
    top = max(fine.values())
    best = [s for s in fine if fine[s] >= top - 0.002]  # the edges say no more than a range: its middle
    return sum(best) / len(best), top


def look(name, screen, client_log, size, between):
    frames = {}
    shots = []
    for i in range(SHOTS):
        shots.append(screen.capture())
        time.sleep(0.1 + i % 3 / HZ)  # not at one phase of the app's frames each time
    for m in re.finditer(r'^frame (\d+) ([\d.]+)$', client_log.read_text(), re.M): frames[int(m[1])] = float(m[2])
    seen, scores, ages, hud = [], [], [], True
    for t, pixel in shots:
        newest = max((f for f, at in frames.items() if at <= t), default=0)
        shift, score = position(pixel, size, range(max(0, (newest - 60) * STEP), (newest + 1) * STEP + 1))
        f = shift / STEP
        scores.append(score); seen.append(f)
        ages.append((t - frames.get(int(f), 0)) * 1000)
        hud = hud and all(max(abs(a - b) for a, b in zip(pixel(int(x * W / size[0]), int(y * H / size[1])), (255, 255, 0))) <= 20 for x in (8, 48, 88) for y in (8, 24, 40))
    case(name + ' picture', min(scores) >= 0.9, 'the pattern\'s colours in %s of the samples' % ' '.join('%d%%' % (s * 100) for s in scores))
    case(name + ' HUD', hud, 'still and solid' if hud else 'not its colour')
    if min(scores) < 0.9: return print('     %s: no position known, age and order not checked' % name)
    case(name + ' age', max(ages) <= AGE_MS, 'app frame %s, %s ms old (at most %d)' % (' '.join('%.2f' % f for f in seen), ' '.join('%.0f' % a for a in ages), AGE_MS))
    case(name + ' order', all(a < b for a, b in zip(seen, seen[1:])), 'every capture shows a later picture')
    if between: case(name + ' between', any(0.1 < f % 1 < 0.9 for f in seen), 'generated pictures among the captures')


def run(name, filt, fg, fps, size, cache):
    """One case in a session of its own; cache: the directory of the drivers' shader caches."""
    reset = {'APKLAYER_GPU_RESET_TEST': RESET} if name.startswith('reset') else {}
    alone = {'APKLAYER_FRAMEGEN_HYBRID': '0'} if name.startswith('integrated') else {}
    session = headless.Session(BUILD, W, H, 'framegen', {'__GL_SHADER_DISK_CACHE_PATH': cache, 'MESA_SHADER_CACHE_DIR': cache, **reset, **alone})
    client = None
    try:
        env = dict(session.env, APKLAYER_WINDOW_OPEN='fullscreen', APKLAYER_NAVBAR='off', APKLAYER_RENDER_FILTER=filt)
        if fg: env['APKLAYER_FRAMEGEN'] = str(fg)
        if fg and name.startswith('feather'): env['APKLAYER_FRAMEGEN_ENGINE'] = 'feather'
        client_log = session.run / 'client.log'
        with open(client_log, 'w') as out:
            client = subprocess.Popen([str(CLIENT), 'fg.test', str(fps), '40', *map(str, size), str(BUFFERS), str(STEP)], env=env, stdout=out, stderr=subprocess.STDOUT)
        # 10 s of pictures after the filter's start; the statistics come with the first picture after that
        end = time.monotonic() + (30 if fg and reset else 22 if fg else 12)
        while time.monotonic() < end and client.poll() is None and session.shell.poll() is None and not STATS.search(session.log()): time.sleep(0.1)
        text = client_log.read_text()
        case(name + ' runs', client.poll() is None and session.shell.poll() is None, 'client %s, shell %s %s' % (client.poll(), session.shell.poll(), ''.join(re.findall('error.*', text))))
        if client.poll() is not None or session.shell.poll() is not None: return
        if reset: case(name + ' reset', 'the GPU was reset: shown unfiltered' in session.log(), 'seen by the shell' if 'context is lost' in session.log() else 'not noticed')
        if name.startswith('feather'):  # what the app's flags word asked for is what draws (SGSR 1 in a first run: the stand-in while the shaders compile, sharpen_stand.c)
            said = [m for m in ('frame generation: Feather', 'upscaling: Feather', 'frame generation: ZeroFG', 'SGSR 1 reads') if m in session.log()]
            want = (['frame generation: Feather'] if fg else []) + (['upscaling: Feather'] if filt == 'feather' else [])
            case(name + ' engine', set(want) <= set(said) and 'frame generation: ZeroFG' not in said and not (filt == 'feather' and 'SGSR 1 reads' in said and not name.endswith(' first')), ', '.join(said) or 'nothing said')
        times = [float(t) for t in re.findall(r'^frame \d+ ([\d.]+)$', text, re.M)]
        waits = [(float(ms), float(t) - times[0]) for t, ms in re.findall(r'^wait ([\d.]+) ([\d.]+)$', text, re.M)] if times else []
        idle = (time.monotonic() - times[-1]) * 1000 if times else 0  # waiting right now
        if idle > WAIT_MS + 1000 / fps: waits.append((idle, times[-1] - times[0]))
        case(name + ' buffers', max(waits, default=(0,))[0] <= WAIT_MS, 'waits for a free buffer over 50 ms: %s (at most %d ms)' % (', '.join('%.0f ms after %.2f s' % w for w in waits) or 'none', WAIT_MS))
        rate = (len(times) - 1) / (times[-1] - times[0]) if len(times) > 1 else 0
        case(name + ' app', rate >= fps * 0.95, '%.1f fps of %d' % (rate, fps))
        if fg:
            m = STATS.search(session.log())
            if not m: case(name + ' statistics', False, 'none in the shell\'s log: frame generation is not on')
            else:
                pictures, late, avg, sd, worst = float(m[2]), int(m[3]), *(float(m[i]) for i in (4, 5, 6))
                case(name + ' interval', worst <= INTERVAL_MS, 'between new pictures avg %.2f ms, sd %.2f, worst %.0f (at most %d), %d not finished at the callback' % (avg, sd, worst, INTERVAL_MS, late))
                case(name + ' pictures', pictures >= min(HZ, fps * fg) * 0.9, '%.1f a second' % pictures)
        if compositors.NAME == 'mutter': print('     %s: no captures under Mutter, the screen is not checked' % name)
        else: look(name, Screen(session), client_log, size, fg and fps < HZ)  # at the display's own rate there is one picture a refresh, at one phase: it may be the app's frames'
        case(name + ' shell', session.shell.poll() is None, 'lives')
    finally:
        if client and client.poll() is None: client.terminate(); client.wait(5)
        if '-v' in sys.argv: print(session.log())
        session.close()


wanted = [a for a in sys.argv[1:] if a != '-v']
unknown = set(wanted) - {c[0] for c in CASES}
if unknown: sys.exit('no case %s; there are %s' % (', '.join(sorted(unknown)), ', '.join(c[0] for c in CASES)))
for c in CASES:
    if wanted and c[0] not in wanted: continue
    with tempfile.TemporaryDirectory(prefix='apklayer-framegen-') as cache:
        run(c[0] + ' first', *c[1:], cache)
        run(*c, cache)
if any(f.startswith('off ') for f in failed): print('the control without framegen failed: a busy PC, or a fault outside framegen')
sys.exit('FAIL ' + ', '.join(failed) if failed else print('PASS framegen-window'))
