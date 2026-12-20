#!/usr/bin/env python3
"""Autofill (HubAutofill, HostAutofill): tests/apps/hello-autofill-service is the chosen autofill service (`apklayer settings set autofill-service`),
tests/apps/hello-autofill-app a sign-in form. Its focused username field asks the hub; the hub's picker (a dialog outside the app) offers the service's two
datasets; the test clicks "bob" and "Fill" and the form must hold bob/hunter2 (also seen through `apklayer ui`). A second run without a chosen service must
report AutofillManager disabled and ask nothing. The picker must say the app's registered package."""
import os
import selectors
import subprocess
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'lib'))
from instance import ENV, LOGDIR, inject, stop  # noqa: E402

APP, SERVICE = 'hello.autofill', 'hello.autofillservice'
log = Path(LOGDIR)


def settings(*args):
    assert subprocess.run(['bin/apklayer', 'settings', *args], env=ENV, stdout=subprocess.DEVNULL).returncode == 0, args


def run(wait_for, answer, seconds):
    """One run of the form; every output line; the picker the hub showed (answered by clicks `answer`: names on the line) when `answer`."""
    (log / 'hub.log').unlink(missing_ok=True)
    lines, question, ui = [], None, ''
    proc = subprocess.Popen(['bin/apklayer', 'run', APP], env=dict(ENV, APKLAYER_JOPTS='-Dapklayer.runms=%d' % (seconds * 1000)), stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, start_new_session=True)
    try:
        end, pending = time.monotonic() + seconds, b''
        with selectors.DefaultSelector() as events:
            events.register(proc.stdout, selectors.EVENT_READ)
            while time.monotonic() < end and not (wait_for and any(wait_for in l for l in lines)):
                if events.select(0.5):
                    chunk = os.read(proc.stdout.fileno(), 65536)
                    if not chunk: break
                    parts = (pending + chunk).split(b'\n'); pending = parts.pop()
                    for raw in parts:
                        lines.append(raw.decode(errors='replace'))
                        if '[af' in lines[-1] or 'utofill' in lines[-1]: print(lines[-1], flush=True)
                hub = (log / 'hub.log').read_text(errors='replace').split('\n') if (log / 'hub.log').exists() else []
                shown = [l for l in hub if 'dialog shown:' in l]
                if answer and shown and question is None:
                    question = shown[0].split('dialog shown: ')[1]
                    print('QUESTION ' + question, flush=True)
                    for click in answer:
                        xy = question.split(' %s=' % click)[1].split()[0]
                        for attempt in range(20):  # the window takes input once the compositor configured it
                            try: inject('apklayer.installer', 'click:' + xy); break
                            except AssertionError as missing:
                                if 'no such window' not in str(missing) or attempt == 19: raise
                                time.sleep(0.5)
        if wait_for and answer:
            ui = subprocess.run(['bin/apklayer', 'ui', 'dump', APP], env=ENV, capture_output=True, text=True).stdout
    finally:
        stop()
        proc.wait()
    return lines, question, ui


results = {}
stop()
try:
    settings('set', 'autofill-service', SERVICE)
    lines, question, ui = run('[af] FILLED', ['bob', 'yes'], 60)
    hub = (log / 'hub.log').read_text(errors='replace') if (log / 'hub.log').exists() else ''
    results['autofill enabled in the app'] = '[af] enabled=true' in lines
    results['picker names the registered app and offers both accounts'] = question is not None and 'autofill-login' in question and ' alice=' in question and ' bob=' in question
    results['hub log: 2 datasets, bob picked'] = 'autofill for %s: 2 datasets, picked bob' % APP in hub
    results['form holds the picked account'] = '[af] FILLED bob/hunter2' in lines
    results['apklayer ui shows the filled username'] = 'text="bob"' in ui
    settings('unset', 'autofill-service')
    lines, question, ui = run(None, [], 12)
    results['no service: disabled, no picker'] = '[af] enabled=false' in lines and question is None and not any('[af] FILLED' in l for l in lines)
finally:
    stop()
    subprocess.run(['bin/apklayer', 'settings', 'unset', 'autofill-service'], env=ENV, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
for name, ok in results.items(): print('%s %s' % ('PASS' if ok else 'FAIL', name))
sys.exit(0 if results and all(results.values()) else 1)
