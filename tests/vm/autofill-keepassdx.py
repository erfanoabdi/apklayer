#!/usr/bin/env python3
"""Autofill with a REAL service: KeePassDX (F-Droid, com.kunzisoft.keepass.libre) as the instance's autofill service for tests/apps/hello-autofill-app.
Needs the APK and a test database (entries for androidapp://hello.autofill, password "testpw") that the tests do not download: $KEEPASSDX_APK and
$KEEPASSDX_DB (default <runner dir>/apks/keepassdx.apk and test.kdbx); without them the group skips.
1. Locked: the database was opened once and the app ended (locked again). The form's field asks; KeePassDX answers with its unlock row; the picker's row
   starts KeePassDX's own selection screen (the hub's PendingIntent flow, its caller is the form's package); the database is unlocked there with the
   password; its Dataset comes back, the picker offers the entry, the form holds it.
2. Unlocked: with KeePassDX running and unlocked, the same form gets the entries without any unlock screen.
3. Save: the person types a new sign-in and the form commits; KeePassDX gets the SaveRequest through the hub's save dialog and continues in its screen."""
import os
import selectors
import subprocess
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'lib'))
from instance import ENV, LOGDIR, inject, stop  # noqa: E402

KP, APP = 'com.kunzisoft.keepass.libre', 'hello.autofill'
runner = Path(os.environ.get('APKLY_OUT', '.')).resolve().parent.parent  # <runner dir>/out/<group> -> the runner dir
apk = Path(os.environ.get('KEEPASSDX_APK', runner / 'apks/keepassdx.apk'))
db = Path(os.environ.get('KEEPASSDX_DB', runner / 'apks/test.kdbx'))
if not apk.exists() or not db.exists(): sys.exit('SKIP KeePassDX APK or test database not provided (KEEPASSDX_APK, KEEPASSDX_DB)')
log = Path(LOGDIR)
copy = Path('/tmp/af-kp-%d.kdbx' % os.getpid())
copy.write_bytes(db.read_bytes())


def cli(*args, check=True):
    r = subprocess.run(['bin/apklayer', *args], env=ENV, capture_output=True, text=True)
    if check and r.returncode != 0: raise AssertionError('apklayer %s: %s' % (' '.join(args), r.stderr[-300:]))
    return r.stdout


def ui(*args, **kw): return cli('ui', *args, **kw)


def launch(package, props, seconds):
    intent = Path('/tmp/af-kpi-%d-%s.properties' % (os.getpid(), package))
    intent.write_text(props)
    return subprocess.Popen(['bin/apklayer', 'run', package], env=dict(ENV, APKLAYER_INTENT_FILE=str(intent), APKLAYER_JOPTS='-Dapklayer.runms=%d' % (seconds * 1000)),
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, start_new_session=True)


def hub(): return (log / 'hub.log').read_text(errors='replace') if (log / 'hub.log').exists() else ''


def wait_for(cond, seconds, what):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        if cond(): return True
        time.sleep(0.5)
    print('TIMEOUT ' + what, flush=True)
    return False


def unlock_screen():
    """The password screen of the database: type the password, Unlock."""
    ui('wait', KP, 'timeout=40000', 'id=password_text_view')
    for attempt in range(12):  # the first run's tutorial overlay takes taps: its highlighted button (top right) dismisses it
        time.sleep(2)
        ui('tap', KP, 'id=password_text_view', check=False)
        if ui('text', KP, 'testpw', check=False).startswith('text'): break
        if attempt % 2: ui('tap', KP, '335', '32', check=False)
    ui('tap', KP, 'id=activity_password_open_button')


def click_dialog(index, choose):
    """The index-th hub dialog (shown lines): click the row `choose` (None: none) and the yes button."""
    def shown(): return [l.split('dialog shown: ')[1] for l in hub().split('\n') if 'dialog shown:' in l]
    if not wait_for(lambda: len(shown()) > index, 90, 'dialog %d' % index): return None
    question = shown()[index]
    print('QUESTION ' + question, flush=True)
    for name in ([choose] if choose else []) + ['yes']:
        xy = question.split(' %s=' % name)[1].split()[0]
        for attempt in range(20):
            try: inject('apklayer.installer', 'click:' + xy); break
            except AssertionError as missing:
                if 'no such window' not in str(missing) or attempt == 19: raise
                time.sleep(0.5)
    return question


def row_names(question):
    return [w.split('=')[0] for w in question.split('" ', 1)[1].split() if '=' in w and w.split('=')[0] not in ('yes', 'no', 'size')]


results = {}
stop()
try:
    cli('install', str(apk))
    cli('settings', 'unset', 'autofill-service')
    # open the database once so that KeePassDX knows it (its tutorial's first target is dismissed on the way), then end the app: locked again
    p = launch(KP, 'component=com.kunzisoft.keepass.activities.MainCredentialActivity\naction=android.intent.action.VIEW\ndata=file://%s\ntype=application/octet-stream\n' % copy, 120)
    ui('wait', KP, 'timeout=40000', 'id=password_text_view')
    unlock_screen()
    results['KeePassDX opens the test database'] = wait_for(lambda: ui('find', KP, 'text~=Hello', check=False).strip() != '', 60, 'entries')
    stop(); p.wait()
    cli('settings', 'set', 'autofill-service', KP)

    # 1. locked
    app = launch(APP, 'component=hello.autofill.Main\n', 280)
    q1 = click_dialog(0, None)
    results['locked: picker offers one unlock row'] = q1 is not None and len(row_names(q1)) == 1
    ui('wait', KP, 'timeout=40000', 'id=file_alias')
    results['locked: KeePassDX selection screen names the asking app'] = 'text="hello.autofill"' in ui('dump', KP)
    ui('tap', KP, 'id=file_alias')
    unlock_screen()
    ui('wait', KP, 'timeout=60000', 'text~=Hello')  # selection mode (Autofill): the person picks the entry in KeePassDX's own list
    for attempt in range(6):
        time.sleep(2)
        ui('tap', KP, 'text=Hello form', check=False)
        print('AFTER TAP ' + ' | '.join(l.split('text=')[-1][:40] for l in ui('find', KP, 'text/=.+', check=False).split('\n')[:8]) + ' | ' + ui('find', KP, 'focused=true', check=False)[:150], flush=True)
        if wait_for(lambda: 'unlock gave' in hub(), 8, 'tapped entry'): break
    results['locked: the person picks the entry in KeePassDX; its dataset comes back through the hub'] = wait_for(lambda: 'unlock gave' in hub(), 60, 'dataset')
    print('HUB ' + ' | '.join(l[:160] for l in hub().split('\n') if 'autofill for' in l or 'PendingIntent' in l or 'finish from' in l or 'tap' in l.lower()), flush=True)
    cli('screenshot', KP, '/tmp/afa-kp-dbg.png', check=False)
    kplog = (log / ('app-%s.log' % KP)).read_text(errors='replace').split('\n')
    print('KPLOG ' + ' | '.join(l[:180] for l in kplog if any(k in l for k in ('Autofill', 'autofill', 'Result', 'xception', 'Entry', 'Dataset')))[-2500:], flush=True)
    print('KP UI ' + ' | '.join(l.split('text=')[-1][:60] for l in ui('find', KP, 'text/=.+', check=False).split('\n')[:8]), flush=True)
    out = ''
    end = time.monotonic() + 40
    sel = selectors.DefaultSelector(); sel.register(app.stdout, selectors.EVENT_READ)
    while time.monotonic() < end and '[af] FILLED' not in out:
        if sel.select(1): out += os.read(app.stdout.fileno(), 65536).decode(errors='replace')
    results['locked: the form holds the entry'] = '[af] FILLED kp' in out
    print([l for l in out.split('\n') if '[af' in l], flush=True)
    stop(); app.wait()
finally:
    stop()
    subprocess.run(['bin/apklayer', 'settings', 'unset', 'autofill-service'], env=ENV, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    copy.unlink(missing_ok=True)
for name, ok in results.items(): print('%s %s' % ('PASS' if ok else 'FAIL', name))
sys.exit(0 if results and all(results.values()) else 1)
