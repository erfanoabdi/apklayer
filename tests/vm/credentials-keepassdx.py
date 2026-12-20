#!/usr/bin/env python3
"""Credential Manager with a REAL provider: KeePassDX (F-Droid, com.kunzisoft.keepass.libre) as the instance's credential provider for
tests/apps/hello-credentials-app (password-get). The database was opened once and the app ended (locked). KeePassDX answers with its unlock entry; the picker's
row starts KeePassDX's own screen through the hub's PendingIntent flow; the database is unlocked there with the password, the entry picked in its list, and the
GetCredentialResponse goes back through the hub to the app, which must hold the entry's user name and password. Skips without $KEEPASSDX_APK / $KEEPASSDX_DB
(the same files as tests/vm/autofill-keepassdx.py, whose helpers this file takes)."""
import sys
from pathlib import Path

src = (Path(__file__).resolve().parent / 'autofill-keepassdx.py').read_text()
exec(compile(src[:src.index('results = {}')], 'autofill-keepassdx-head', 'exec'))  # the helpers: cli, ui, launch, hub, wait_for, unlock_screen, click_dialog, row_names

CLIENT = 'hello.credapp'
results = {}
stop()
try:
    cli('install', str(apk))
    cli('settings', 'unset', 'credential-provider')
    p = launch(KP, 'component=com.kunzisoft.keepass.activities.MainCredentialActivity\naction=android.intent.action.VIEW\ndata=file://%s\ntype=application/octet-stream\n' % copy, 120)
    ui('wait', KP, 'timeout=40000', 'id=password_text_view')
    unlock_screen()
    results['KeePassDX opens the test database'] = wait_for(lambda: ui('find', KP, 'text~=Hello', check=False).strip() != '', 60, 'entries')
    stop(); p.wait()
    cli('settings', 'set', 'credential-provider', KP)
    app = launch(CLIENT, 'component=hello.credapp.Main\nextra.act=password-get\n', 280)
    q1 = click_dialog(0, None)
    results['locked: the picker offers KeePassDX\'s unlock entry'] = q1 is not None and 'KeePassDX' in q1 and len(row_names(q1)) == 1
    ui('wait', KP, 'timeout=40000', 'id=file_alias')
    ui('tap', KP, 'id=file_alias')
    unlock_screen()
    ui('wait', KP, 'timeout=60000', 'text~=Hello')
    out = ''
    end = time.monotonic() + 90
    sel = selectors.DefaultSelector(); sel.register(app.stdout, selectors.EVENT_READ)
    while time.monotonic() < end and '[cred] GOT' not in out and '[cred] GET FAILED' not in out:
        ui('tap', KP, 'text=Hello form', check=False)  # the person picks the entry in KeePassDX's own list
        if sel.select(3): out += os.read(app.stdout.fileno(), 65536).decode(errors='replace')
    print([l for l in out.split('\n') if '[cred]' in l], flush=True)
    print('HUB ' + ' | '.join(l[:200] for l in hub().split('\n') if 'credential' in l and 'lock screen' not in l), flush=True)
    results['locked: unlocked and picked in KeePassDX, the app gets the entry\'s user name and password'] = '[cred] GOT password kpalice/kp-s3cret' in out
    stop(); app.wait()
finally:
    stop()
    subprocess.run(['bin/apklayer', 'settings', 'unset', 'credential-provider'], env=ENV, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    copy.unlink(missing_ok=True)
for name, ok in results.items(): print('%s %s' % ('PASS' if ok else 'FAIL', name))
sys.exit(0 if results and all(results.values()) else 1)
