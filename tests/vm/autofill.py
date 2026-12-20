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


def run(wait_for, answers, seconds, extras=None):
    """One run of the form with intent extras; every output line; the dialogs the hub showed (the i-th answered by the clicks `answers[i]`: button names on the line)."""
    (log / 'hub.log').unlink(missing_ok=True)
    lines, questions, ui = [], [], ''
    env = dict(ENV, APKLAYER_JOPTS='-Dapklayer.runms=%d' % (seconds * 1000))
    intent = Path('/tmp/af-intent-%s.properties' % os.getpid())
    intent.write_text('component=hello.autofill.Main\n' + ''.join('extra.%s=%s\n' % kv for kv in (extras or {}).items()))
    env['APKLAYER_INTENT_FILE'] = str(intent)
    proc = subprocess.Popen(['bin/apklayer', 'run', APP], env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, start_new_session=True)
    try:
        end, pending, eof = time.monotonic() + seconds, b'', False
        with selectors.DefaultSelector() as events:
            events.register(proc.stdout, selectors.EVENT_READ)
            while time.monotonic() < end and not (wait_for and any(wait_for in l for l in lines)) and not (eof and len(questions) >= len(answers)):
                if events.select(0.5):
                    chunk = os.read(proc.stdout.fileno(), 65536)
                    if not chunk:  # the app ended (finish): the hub's save question outlives it, answer it
                        events.unregister(proc.stdout)
                        eof = True
                        chunk = b''
                    parts = (pending + chunk).split(b'\n'); pending = parts.pop()
                    for raw in parts:
                        lines.append(raw.decode(errors='replace'))
                        if '[af' in lines[-1]: print(lines[-1], flush=True)
                hub = (log / 'hub.log').read_text(errors='replace').split('\n') if (log / 'hub.log').exists() else []
                shown = [l.split('dialog shown: ')[1] for l in hub if 'dialog shown:' in l]
                while len(questions) < len(shown) and len(questions) < len(answers):
                    question = shown[len(questions)]; questions.append(question)
                    print('QUESTION ' + question, flush=True)
                    for click in answers[len(questions) - 1]:
                        xy = question.split(' %s=' % click)[1].split()[0]
                        for attempt in range(20):  # the window takes input once the compositor configured it
                            try: inject('apklayer.installer', 'click:' + xy); break
                            except AssertionError as missing:
                                if 'no such window' not in str(missing) or attempt == 19: raise
                                time.sleep(0.5)
        if answers:
            ui = subprocess.run(['bin/apklayer', 'ui', 'dump', APP], env=ENV, capture_output=True, text=True).stdout
    finally:
        stop()
        proc.wait()
        intent.unlink(missing_ok=True)
    return lines, questions, ui


def service_log():
    """What the service's process printed (its log in the instance's state dir)."""
    out = ''
    for f in Path(LOGDIR).glob('*%s.log' % SERVICE):  # the service's component host and activity process of this run (not the rotated .log.1)
        out += f.read_text(errors='replace')
    return out


results = {}


def hubtext(): return (log / 'hub.log').read_text(errors='replace') if (log / 'hub.log').exists() else ''


def apptext(): return service_log()


stop()
try:
    settings('set', 'autofill-service', SERVICE)
    lines, qs, ui = run('[af] FILLED', [['bob', 'yes']], 60)
    question = qs[0] if qs else None
    results['autofill enabled in the app'] = '[af] enabled=true' in lines
    results['picker names the registered app and offers both accounts'] = question is not None and 'autofill-login' in question and ' alice=' in question and ' bob=' in question
    results['hub log: 2 datasets, bob picked'] = 'autofill for %s: 2 datasets, picked bob' % APP in hubtext()
    results['form holds the picked account'] = '[af] FILLED bob/hunter2' in lines
    results['apklayer ui shows the filled username'] = 'text="bob"' in ui
    # the whole response needs the service's unlock screen: its own row, the unlock activity gets structure and client state, then the real datasets
    lines, qs, ui = run('[af] FILLED', [['unlock', 'yes'], ['bob', 'yes']], 90, {'mode': 'locked'})
    results['locked response: unlock row, unlock activity got structure + client state, datasets then picked'] = (
        len(qs) == 2 and '[af] FILLED bob/hunter2' in lines and 'unlock gave 2 datasets' in hubtext() and 'unlock response structure=true user=true state=s1' in apptext())
    lines, qs, ui = run('[af] FILLED', [['bob', 'yes']], 90, {'mode': 'dsauth'})
    results['dataset authentication: picked locked dataset is unlocked by the service'] = (
        '[af] FILLED bob/hunter2' in lines and 'dataset unlock gave 2 values' in hubtext() and 'unlock dataset structure=true' in apptext())
    # SaveRequest: no datasets, the person types a new sign-in, the app commits: the hub asks, the service gets onSaveRequest with the typed values
    lines, qs, ui = run(None, [['yes']], 40, {'mode': 'save', 'act': 'commit'})
    results['commit: save question asked, SaveRequest reached the service with typed values and client state'] = (
        '[af] COMMITTED' in lines and len(qs) == 1 and 'Save to' in qs[0] and 'autofill save for %s: saving' % APP in hubtext() and '[afs] SAVE user=newuser password=n3wpass state=s1' in apptext())
    lines, qs, ui = run(None, [['no']], 40, {'mode': 'save', 'act': 'commit'})
    results['declined save: asked, not saved'] = len(qs) == 1 and 'not saved' in hubtext()
    lines, qs, ui = run(None, [['yes']], 40, {'mode': 'save', 'act': 'finish'})
    results['activity finish ends the session and offers the save'] = '[af] TYPED' in lines and len(qs) == 1 and 'autofill save for %s: saving' % APP in hubtext()
    # AutofillManager.requestAutofill asks again after the focus ask
    lines, qs, ui = run(None, [['alice', 'yes'], ['bob', 'yes']], 40, {'act': 'request'})
    results['requestAutofill asks a second time'] = '[af] REQUESTED' in lines and len(qs) == 2 and 'text="bob"' in ui
    # a large structure
    lines, qs, ui = run('[af] FILLED', [['bob', 'yes']], 90, {'fieldcount': '400'})
    results['400-field structure reaches the service and fills'] = '[af] FILLED bob/hunter2' in lines and any(int(l.split('nodes=')[1].split()[0]) >= 400 for l in apptext().split('\n') if '[afs] request' in l and 'nodes=' in l)
    settings('unset', 'autofill-service')
    lines, qs, ui = run(None, [], 12)
    results['no service: disabled, no picker'] = '[af] enabled=false' in lines and not qs and not any('[af] FILLED' in l for l in lines)
finally:
    stop()
    subprocess.run(['bin/apklayer', 'settings', 'unset', 'autofill-service'], env=ENV, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
for name, ok in results.items(): print('%s %s' % ('PASS' if ok else 'FAIL', name))
sys.exit(0 if results and all(results.values()) else 1)
