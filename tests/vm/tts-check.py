"""tts-check.py <app log> <capture.raw> <capture start epoch ms>: the assertions of tests/vm/tts.sh. The capture is the null sink's monitor (s16le, 22050 Hz, mono),
the log the "[tts] T=<epoch ms> ..." lines of hello.tts; both use the VM's clock, so events and samples are compared in time."""
import array
import re
import sys

log, raw, t0 = open(sys.argv[1], errors='replace').read(), sys.argv[2], int(sys.argv[3])
RATE = 22050
pcm = array.array('h')
pcm.frombytes(open(raw, 'rb').read())
ev = [(int(m.group(1)), m.group(2).strip()) for m in re.finditer(r'\[tts\] T=(\d+) (.*)', log)]
status = 0


def fail(msg):
    global status
    status = 1
    print('FAIL ' + msg)


def at(prefix, nth=0):
    """Epoch ms of the nth event starting with prefix, or None."""
    hits = [t for t, e in ev if e.startswith(prefix)]
    return hits[nth] if len(hits) > nth else None


def loud(a, b):
    """Number of 50 ms windows between epoch times a and b whose peak is above 500 (the null sink is exactly 0 when nothing plays)."""
    n, w = 0, RATE // 20
    i0, i1 = max(0, int((a - t0) * RATE / 1000)), min(len(pcm), int((b - t0) * RATE / 1000))
    for i in range(i0, i1, w):
        if max((abs(x) for x in pcm[i:min(i + w, i1)]), default=0) > 500: n += 1
    return n


def last_loud(a, b):
    w, last = RATE // 20, None
    i0, i1 = max(0, int((a - t0) * RATE / 1000)), min(len(pcm), int((b - t0) * RATE / 1000))
    for i in range(i0, i1, w):
        if max((abs(x) for x in pcm[i:min(i + w, i1)]), default=0) > 500: last = t0 + (i + w) * 1000 / RATE
    return last


def check(ok, msg):
    if not ok: fail(msg)
    return ok


# DONE and the voice side: languages and voices from the daemon
check(at('DONE') is not None, 'the walk did not finish')
check(at('init status=0') is not None and 'engine=org.apklayer.tts' in log, 'init or the system engine')
m = re.search(r'languages=(\d+)', log); check(m and int(m.group(1)) >= 20, 'getAvailableLanguages: %s' % (m and m.group(1)))
m = re.search(r'voices=(\d+)', log); check(m and int(m.group(1)) >= 50, 'getVoices: %s' % (m and m.group(1)))
for tag, lang in (('en-US', 'en'), ('de-DE', 'de'), ('fr-FR', 'fr'), ('es-ES', 'es'), ('it-IT', 'it'), ('ja-JP', 'ja')):
    check(re.search(r'setLanguage %s=ok voice=%s' % (tag, lang), log), 'setLanguage %s' % tag)
check('setLanguage tlh=unsupported' in log, 'setLanguage of an unsupported language')

# real speech: samples while each utterance runs, from the null sink
for u in ('u1', 'u2'):
    a, b = at('onStart ' + u), at('onDone ' + u)
    if check(a and b, '%s start/done' % u): check(loud(a, b) >= 8, '%s: no audible samples between onStart and onDone (%d loud windows)' % (u, loud(a, b)))

# per-word progress: the marks' ranges, in order, while the speech runs
def ranges(u): return [tuple(map(int, r)) for r in re.findall(r'onRangeStart %s (\d+) (\d+)' % u, log)]
check(ranges('u1') == [(0, 3), (4, 9), (10, 15), (16, 20)], 'u1 ranges %s' % ranges('u1'))
check(ranges('u2') == [(0, 5), (6, 10), (11, 14), (15, 19), (20, 22), (23, 27)], 'u2 ranges %s' % ranges('u2'))
ts = [t for t, e in ev if e.startswith('onRangeStart u1')]
if check(len(ts) == 4, 'u1 range count'): check(ts == sorted(ts) and ts[-1] - ts[0] >= 300, 'u1 ranges are spread over the speech: %s' % [t - ts[0] for t in ts])

# synthesizeToFile: a real WAV
m = re.search(r'file bytes=(\d+) riff=(\w+) peak=(\d+)', log)
check(m and int(m.group(1)) > 20000 and m.group(2) == 'true' and int(m.group(3)) > 1000, 'synthesizeToFile: %s' % (m and m.group(0)))
check(at('onDone f1') is not None, 'synthesizeToFile onDone')

# stop: speaking stops at once, the rest is not spoken
s = at('stop=')
if check(s and at('onStop u4') and at('onStart u4'), 'stop events'):
    check(loud(at('onStart u4') + 300, s) >= 8, 'u4 was audible before stop')
    check(loud(s + 800, s + 2300) == 0, 'audio goes on %d windows after stop' % loud(s + 800, s + 2300))

# QUEUE_FLUSH: the running utterance is stopped, the new one is heard and nothing of the old one follows
f = at('flush=')
if check(f and at('onStop u5') and at('onDone u6'), 'flush events'):
    d6 = at('onDone u6')
    check(loud(f + 100, d6) >= 3, 'the flushing utterance was not audible')
    end = last_loud(f + 100, d6 + 6000)
    check(end is not None and end <= d6 + 1200, 'speech goes on after the flushed queue finished (%s ms after onDone)' % (end and int(end - d6)))

if status == 0: print('PASS tts: languages/voices, real audible speech (default sink monitor samples), per-word onRangeStart, synthesizeToFile WAV, stop, QUEUE_FLUSH')
sys.exit(status)
