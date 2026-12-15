#!/usr/bin/env python3
"""android.app.NativeActivity (HostNativeActivity, libapklayer_nativeloader.so): hello-nativeactivity's library is loaded, draws into its window, takes a
touch through its InputQueue (attached to the main thread's looper) and ends the activity with ANativeActivity_finish."""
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
    tapped = False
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
            if 'window drawn' in line and not tapped:
                instance.inject(PKG, 'focus', 'tap:100,100')
                tapped = True
            assert time.monotonic() < end, 'NativeActivity did not finish'
    text = ''.join(seen)
    for need in ('onCreate sdk=', 'input queue created', 'window created', 'window drawn', 'resumed', 'input touch down 100,100', 'java onDestroy isFinishing=true'):
        assert need in text, 'missing: ' + need
    assert 'Unable to load native library' not in text
    print('PASS NativeActivity: library loaded, window drawn, InputQueue touch, finish()', flush=True)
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
