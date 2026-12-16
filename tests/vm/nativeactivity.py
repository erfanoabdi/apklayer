#!/usr/bin/env python3
"""android.app.NativeActivity (HostNativeActivity, libapklayer_nativeloader.so): hello-nativeactivity's library is loaded, draws into its window, takes
keys and a finger through its InputQueue (attached to the main thread's looper), leaves one key to Java, which recreates the activity with its saved state;
then the same from a thread's looper, and a touch ends the activity with ANativeActivity_finish."""
import os
from pathlib import Path
import selectors
import signal
import subprocess
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'lib'))
import instance  # noqa: E402  (changes into the repo root)
PKG = 'hello.nativeactivity'
ENV = dict(instance.ENV, APKLAYER_RUNTIME_DEBUG='1', APKLAYER_DEBUG_INPUT='1', APKLAYER_DISPLAY_WIDTH='480', APKLAYER_DISPLAY_HEIGHT='400',
    APKLAYER_JOPTS='-Dapklayer.runms=30000')
seen = []
app = None
try:
    subprocess.run(['bin/apklayer', 'stop'], env=ENV, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    app = subprocess.Popen(['bin/apklayer', 'run', PKG], env=ENV, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, start_new_session=True)
    step = 0
    end = time.monotonic() + 40
    with selectors.DefaultSelector() as events, (instance.OUT / 'nativeactivity.out').open('w') as log:
        events.register(app.stdout, selectors.EVENT_READ)
        while True:
            assert events.select(max(0.1, min(3, end - time.monotonic()))) or time.monotonic() < end, 'NativeActivity test stalled'
            line = app.stdout.readline().decode(errors='replace')
            if not line:
                break  # the JVM ended
            seen.append(line)
            log.write(line)
            if 'hello-nativeactivity' in line: print(line.rstrip(), flush=True)
            if step in (0, 2) and 'window drawn' in line:  # the first activity, then the recreated one
                instance.inject(PKG, 'focus', 'key:30', 'combo:shift+48', 'press:50,60', 'move:70,90', 'release:70,90')
                step += 1
            elif step in (1, 3) and 'input motion action=1 ' in line:
                instance.inject(PKG, 'key:19' if step == 1 else 'tap:100,100')
                step += 1
            assert time.monotonic() < end, 'NativeActivity did not finish'
    text = ''.join(seen)
    for need in ('onCreate sdk=', 'input queue created', 'window created', 'window drawn', 'resumed', 'input touch down 100,100', 'java onDestroy isFinishing=true',
                 'java onKeyDown 46', 'java onDestroy isFinishing=false', 'state=6 restored', 'input queue created, read on a thread', 'focus 1'):
        assert need in text, 'missing: ' + need
    for need in ('input key action=0 code=29 meta=0x0', 'input key action=1 code=29 ', 'input key action=0 code=30 meta=0x1', 'input motion action=0 index=0 source=0x1002 tool=1 0:50,60/100',
                 ' 0:70,90/'):
        assert text.count(need) >= 2, 'not from both loopers: ' + need
    assert 'WRONG' not in text, 'an event time is off'
    assert 'Unable to load native library' not in text
    print('PASS NativeActivity: library loaded, window drawn, InputQueue keys and touch on the main and a thread\'s looper, recreate, finish()', flush=True)
finally:
    subprocess.run(['bin/apklayer', 'stop'], env=ENV, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    if app is not None:
        try:
            os.killpg(app.pid, signal.SIGKILL)
        except ProcessLookupError:
            pass
        app.wait()
        app.stdout.close()
    left = instance.mine('[a]pklayer.host.Main|[b]tload|[a]pklayer-shell')
    assert not left, left
