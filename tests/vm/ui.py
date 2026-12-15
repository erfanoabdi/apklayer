#!/usr/bin/env python3
"""`apklayer ui` (cli/ui.cpp, HubUi, HostUiAutomation, HostUiTree): what a CI job does with an app, through the CLI only. hello.input runs;
`ui wait` until its first screen, `ui dump` is uiautomator XML with its field and buttons, `ui tap` by selector focuses the field, `ui text`
types into it (the field's text in the next dump), `ui tap` on a button runs its click listener, `ui key`/`ui back` reach the activity,
`ui find`/`ui gone`, and a selector that matches nothing fails with exit status 1. No shell test input: the commands go to the app itself."""
import os
from pathlib import Path
import signal
import subprocess
import sys
import threading
import xml.etree.ElementTree as ET

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'lib'))
import instance  # noqa: E402  (changes into the repo root)
PKG = 'hello.input'
ENV = dict(instance.ENV, APKLAYER_DISPLAY_WIDTH='480', APKLAYER_DISPLAY_HEIGHT='600', APKLAYER_JOPTS='-Dhello.backlog=1 -Dapklayer.runms=120000')
seen = []
arrived = threading.Condition()


def ui(*args, ok=True):
    r = subprocess.run(['bin/apklayer', 'ui', args[0], PKG, *args[1:]], env=ENV, capture_output=True, text=True, timeout=60)
    print('$ apklayer ui %s -> %d %s%s' % (' '.join(args), r.returncode, r.stdout[:300].strip(), (' | ' + r.stderr.strip()) if r.stderr else ''), flush=True)
    assert (r.returncode == 0) == ok, 'apklayer ui %s: exit %d (%s)' % (' '.join(args), r.returncode, r.stderr.strip())
    return r.stdout


def logged(text, seconds=10):
    """The app printed a line with text (its own output, read by the reader thread)."""
    with arrived:
        return arrived.wait_for(lambda: any(text in line for line in seen), timeout=seconds)


def read(stream):
    for raw in stream:
        line = raw.decode(errors='replace').rstrip('\n')
        if '[hello-input]' in line or 'ui:' in line or 'Exception' in line:
            print(line, flush=True)
        with arrived:
            seen.append(line)
            arrived.notify_all()


app = subprocess.Popen(['bin/apklayer', 'run', PKG], env=ENV, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, start_new_session=True)
threading.Thread(target=read, args=(app.stdout,), daemon=True).start()
try:
    ui('wait', 'timeout=60000')  # its first window, through the hub while the app starts
    ui('wait', 'timeout=20000', 'text=Copy Android text')
    xml = ui('dump')
    root = ET.fromstring(xml)
    assert root.tag == 'hierarchy', root.tag
    nodes = list(root.iter('node'))
    fields = [n for n in nodes if n.get('class') == 'android.widget.EditText']
    buttons = {n.get('text') for n in nodes if n.get('class') == 'android.widget.Button'}
    assert fields, 'no EditText in the dump'
    assert {'Copy Android text', 'Hide keyboard'} <= buttons, 'buttons missing: %s' % buttons
    assert all(n.get('package') == PKG for n in fields), [n.get('package') for n in fields]
    out = Path(instance.OUT) / 'ui-dump.xml'
    ui('dump', '-o', str(out))
    assert ET.parse(out).getroot().tag == 'hierarchy'

    ui('tap', 'class=EditText', 'index=0')  # the frontmost window's first field: the main field
    ui('wait', 'timeout=5000', 'class=EditText', 'focused=true')
    ui('text', 'hello ci')
    assert logged('[hello-input] text=') and logged('hello ci'), 'typed text did not reach the field'
    ui('wait', 'timeout=5000', 'text~=hello ci')  # and the dump shows it
    assert 'hello ci' in ui('find', 'class=EditText', 'focused=true')

    ui('tap', 'text=Hide keyboard')
    assert logged('[hello-input] hide='), 'the button tap did not run its click listener'
    ui('back')
    assert logged('[hello-input] back pressed'), 'Back did not reach the activity'

    ui('tap', 'text=No such button', ok=False)
    ui('find', 'text=No such button', ok=False)
    ui('gone', 'timeout=500', 'text=No such button')
    ui('wait', 'timeout=500', 'text=No such button', ok=False)
    ui('tap', 'colour=red', ok=False)  # a bad selector key
    assert app.poll() is None, 'the app ended'
    print('PASS apklayer ui: wait, dump (uiautomator XML), tap by selector, text, key Back, find, gone, failures', flush=True)
finally:
    subprocess.run(['bin/apklayer', 'stop', PKG], env=ENV, capture_output=True)
    instance.stop()
    if app.poll() is None: os.killpg(app.pid, signal.SIGKILL)
    app.wait()
    left = instance.mine('[a]pklayer.host.Main|[b]tload|[a]pklayer-shell')
    assert not left, left
