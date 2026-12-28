#!/usr/bin/env python3
"""A resized window and configChanges, as Android: an activity that does not declare the size changes is recreated once the size has settled (a
burst of sizes: once), with its saved state and without the old instance's dialog; a size that comes back before it settles recreates nothing;
one that declares them only gets onConfigurationChanged. The stopped first activity is relaunched when Back returns to it (hello-resize)."""
import re, selectors, subprocess, sys, time
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'lib'))
import instance  # noqa: E402

PKG = 'hello.resize'
# (ms, inject steps); every group of resizes is sent at once, the script's hover markers give the settling time between them
STEPS = [(6000, ['resize:1200,700']), (8500, ['resize:500,800', 'resize:700,600', 'resize:450,800']),
         (11000, ['resize:1100,700', 'resize:450,800']), (13500, ['key:28']), (16500, ['resize:1200,700']), (19500, ['key:158']), (23000, [])]
env = dict(instance.ENV, APKLAYER_JOPTS='-Dapklayer.debugkeys=true -Dapklayer.runms=24000 -Dapklayer.script='
           + '+'.join('%d:hover:%d,0' % (ms, i + 1) for i, (ms, _) in enumerate(STEPS)))
instance.stop()
app = subprocess.Popen(['bin/apklayer', 'run', PKG], env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, start_new_session=True)
events, at = [], {}
try:
    sel = selectors.DefaultSelector()
    sel.register(app.stdout, selectors.EVENT_READ)
    end, pending = time.monotonic() + 80, b''
    while True:
        assert sel.select(20) and time.monotonic() < end, 'resize-relaunch test stalled: %s' % events
        data = app.stdout.read1(65536)
        if not data: break
        pending += data
        *lines, pending = pending.split(b'\n')
        for line in (l.decode(errors='replace') for l in lines):
            if line.startswith('[resize] '):
                events.append(line[9:].strip())
                print(line, flush=True)
            m = re.search(r'script: hover:(\d+),0', line)
            if m:
                n = int(m[1])
                at[n] = len(events)
                if STEPS[n - 1][1]: instance.inject(PKG, *STEPS[n - 1][1])
finally:
    instance.stop()
    if app.poll() is None: app.kill()
    app.wait()


def between(n):
    """The app's lines from marker n's input to the next marker."""
    return events[at[n]:at.get(n + 1, len(events))]


def creates(lines): return [l for l in lines if l.startswith('onCreate')]


assert creates(between(1)) == [] or creates(between(1)) == ['onCreate #2 1200x700 landscape'], between(1)
first = len(creates(events[:at[2]]))
assert creates(between(2)) == ['onCreate #%d 450x800 portrait' % (first + 1)], 'a burst of sizes: one relaunch at its end: %s' % between(2)
assert 'old dialog attached=false' in between(2), between(2)
assert creates(between(3)) == [], 'a size that came back recreated: %s' % between(3)
assert [l for l in between(4) if l.startswith('Handled onCreate')], between(4)
handled = between(5)
assert 'Handled onConfigurationChanged 1200x700 landscape' in handled and not [l for l in handled if 'onCreate' in l], handled
assert creates(between(6)) == ['onCreate #%d 1200x700 landscape' % (first + 2)], 'Back to the stopped activity: %s' % between(6)
print('PASS resize-relaunch', flush=True)
