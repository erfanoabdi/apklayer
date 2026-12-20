#!/usr/bin/env python3
"""Credential Manager (HubCredentials): tests/apps/hello-credentials-provider is the chosen provider (`apklayer settings set credential-provider`),
tests/apps/hello-credentials-app a relying party using the platform CredentialManager. The hub's picker (a dialog outside the app) offers the provider's entries,
the picked entry's PendingIntent runs through the hub, and its credential goes back to the app: create and get of a password, a passkey made and then used
(the signature is checked against the public key the creation returned), the provider's CallingAppInfo (package and signing certificate equal the app's own),
a canceled picker and a missing provider."""
import os
import selectors
import subprocess
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'lib'))
from instance import ENV, LOGDIR, inject, stop  # noqa: E402

APP, PROVIDER = 'hello.credapp', 'hello.credprovider'
log = Path(LOGDIR)


def settings(*args):
    assert subprocess.run(['bin/apklayer', 'settings', *args], env=ENV, stdout=subprocess.DEVNULL).returncode == 0, args


def hubtext(): return (log / 'hub.log').read_text(errors='replace') if (log / 'hub.log').exists() else ''


def providerlog():
    out = ''
    for f in log.glob('*'):
        if f.is_file() and f.stat().st_size < 5_000_000: out += f.read_text(errors='replace')
    return out


def run(act, answers, seconds, wait_for):
    """One run of the client with `act`: the i-th dialog the hub shows is answered by the clicks `answers[i]`; stops at `wait_for` in the app's output."""
    (log / 'hub.log').unlink(missing_ok=True)
    lines, questions = [], []
    intent = Path('/tmp/cred-intent-%s.properties' % os.getpid())
    intent.write_text('component=hello.credapp.Main\nextra.act=%s\n' % act)
    env = dict(ENV, APKLAYER_JOPTS='-Dapklayer.runms=%d' % (seconds * 1000), APKLAYER_INTENT_FILE=str(intent))
    proc = subprocess.Popen(['bin/apklayer', 'run', APP], env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, start_new_session=True)
    try:
        end, pending = time.monotonic() + seconds, b''
        with selectors.DefaultSelector() as events:
            events.register(proc.stdout, selectors.EVENT_READ)
            while time.monotonic() < end and not any(wait_for in l for l in lines):
                if events.select(0.5):
                    chunk = os.read(proc.stdout.fileno(), 65536)
                    if not chunk: break
                    parts = (pending + chunk).split(b'\n'); pending = parts.pop()
                    for raw in parts:
                        lines.append(raw.decode(errors='replace'))
                        if '[cred]' in lines[-1]: print(lines[-1], flush=True)
                shown = [l.split('dialog shown: ')[1] for l in hubtext().split('\n') if 'dialog shown:' in l]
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
    finally:
        stop()
        proc.wait()
        intent.unlink(missing_ok=True)
    hub = hubtext().split('\n')
    start = next((i for i, l in enumerate(hub) if 'credprovider' in l), len(hub))
    for l in hub[start:start + 30]: print('HUB ' + l[:300], flush=True)
    for l in providerlog().split('\n'):
        if '[cp]' in l or 'libbinder' in l or 'Exception' in l or 'Caught' in l or '\tat ' in l: print('PROV ' + l[:250], flush=True)
    return lines, questions


results = {}
stop()
try:
    settings('set', 'credential-provider', PROVIDER)
    lines, qs = run('password-create', [['yes']], 60, 'CREATE')
    results['password create: picker names app and provider, provider saved it, the app got the response'] = (
        len(qs) == 1 and 'credential-client' in qs[0] and 'credential-provider' in qs[0] and '[cred] CREATED password carol@example.com' in lines and '[cp] SAVED password carol@example.com' in providerlog())
    lines, qs = run('password-get', [['yes']], 60, 'GOT')
    cert = next((l.split('cert=')[1] for l in lines if l.startswith('[cred] cert=')), 'none')
    results['password get: the provider\'s password reaches the app'] = len(qs) == 1 and ' password=' in qs[0] and '[cred] GOT password alice@example.com/s3cret!' in lines
    results['CallingAppInfo: package and signing certificate are the app\'s own'] = (
        cert != 'none' and '[cp] begin get caller=%s cert=%s' % (APP, cert) in providerlog() and '[cp] ENTRY get password calling=%s app=%s cert=%s' % (APP, APP, cert) in providerlog())
    lines, qs = run('passkey', [['yes'], ['yes']], 90, 'GOT')
    results['passkey: created by the provider, then used: the signature verifies'] = (
        len(qs) == 2 and any(l.startswith('[cred] CREATED passkey') for l in lines) and '[cred] GOT passkey verified=true' in lines)
    lines, qs = run('password-get', [['no']], 40, 'GET FAILED')
    results['canceled picker: the app gets USER_CANCELED'] = len(qs) == 1 and any('GET FAILED' in l and 'USER_CANCELED' in l for l in lines)
    settings('unset', 'credential-provider')
    lines, qs = run('password-get', [], 30, 'GET FAILED')
    results['no provider: NO_CREDENTIAL, no picker'] = not qs and any('GET FAILED' in l and 'NO_CREDENTIAL' in l for l in lines)
finally:
    stop()
    subprocess.run(['bin/apklayer', 'settings', 'unset', 'credential-provider'], env=ENV, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
for name, ok in results.items(): print('%s %s' % ('PASS' if ok else 'FAIL', name))
sys.exit(0 if results and all(results.values()) else 1)
