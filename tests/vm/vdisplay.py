#!/usr/bin/env python3
"""vdisplay: DisplayManager.createVirtualDisplay over an ImageReader's Surface, a Presentation with a coloured view on it (hello.vdisplay): SurfaceFlinger
composes the display's windows into the reader's Surface (runtime HostVirtualDisplays, bridge/native/display_runtime.c), the app reads the colour back,
then again after the view changes colour."""
import os
from pathlib import Path
import re
import signal
import subprocess
import sys
import threading

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'lib'))
import instance  # noqa: E402  (changes into the repo root)
ENV = dict(instance.ENV)

app = subprocess.Popen(['bin/apklayer', 'run', 'hello.vdisplay'], env=ENV, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, start_new_session=True)
timer = threading.Timer(120, lambda: os.killpg(app.pid, signal.SIGKILL))  # the app has no end of its own: ended at its last line
timer.start()
lines = []
for line in app.stdout:
    if '[vdisplay]' in line: lines.append(line.rstrip()); print(lines[-1], flush=True)
    if '[vdisplay] end' in line: break
timer.cancel()
subprocess.run(['bin/apklayer', 'stop', 'hello.vdisplay'], env=ENV, capture_output=True)
instance.stop()
if app.poll() is None: os.killpg(app.pid, signal.SIGKILL)
app.wait()
assert any(re.search(r'\[vdisplay\] PASS blue Presentation', l) for l in lines), 'blue frame'
print('PASS vdisplay: the Presentation on the VirtualDisplay arrives in the app\'s ImageReader at the display size', flush=True)
assert any(re.search(r'\[vdisplay\] PASS green Presentation', l) for l in lines), 'green frame'
print('PASS vdisplay: a change of the view reaches the next frames', flush=True)
left = instance.mine('[a]pklayer.host.Main|[b]tload|[a]pklayer-shell')
assert not left, left
