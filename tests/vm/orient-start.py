#!/usr/bin/env python3
"""A landscape-locked activity without configChanges starts already turned, as on Android: one onCreate, a landscape configuration (no relaunch);
a later portrait request while it runs still recreates it once, in a portrait configuration (hello-orient)."""
import selectors, subprocess, sys, time
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'lib'))
import instance  # noqa: E402

instance.stop()
app = subprocess.Popen(['bin/apklayer', 'run', 'hello.orient'], env=instance.ENV, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, start_new_session=True)
creates = []
try:
    with selectors.DefaultSelector() as sel:
        sel.register(app.stdout, selectors.EVENT_READ)
        end = time.monotonic() + 60
        while len(creates) < 2 and time.monotonic() < end and sel.select(10):
            line = app.stdout.readline()
            if not line: break
            if '[orient] onCreate' in line: creates.append(line.strip()); print(line.rstrip(), flush=True)
finally:
    instance.stop()
    if app.poll() is None: app.kill(); app.wait()
ok = len(creates) == 2 and ' landscape ' in creates[0] and ' portrait ' in creates[1]
print('PASS' if ok else 'FAIL', creates)
sys.exit(0 if ok else 1)
