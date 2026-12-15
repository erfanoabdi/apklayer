#!/usr/bin/env python3
"""`apklayer ui` on a page in the real Chromium WebView (hello.wvprobe -Dhello.wvinput: a text field filling the page): the dump holds the WebView node (not the
page's own nodes: Chromium's accessibility tree is off), and a tap by coordinates and `ui text` are accepted. Whether the text reaches the page is not checked."""
import os
from pathlib import Path
import signal
import subprocess
import sys
import xml.etree.ElementTree as ET

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'lib'))
import instance  # noqa: E402  (changes into the repo root)
PKG = 'hello.wvprobe'
ENV = dict(instance.ENV, APKLAYER_DISPLAY_WIDTH='480', APKLAYER_DISPLAY_HEIGHT='400', APKLAYER_HOST_LIBS=instance.HOST_LIBS,
           APKLAYER_WEBVIEW_PROVIDER='com.android.webview', APKLAYER_JOPTS='-Dapklayer.runms=120000 -Dhello.wvinput=1')


def ui(*args, ok=True):
    r = subprocess.run(['bin/apklayer', 'ui', args[0], PKG, *args[1:]], env=ENV, capture_output=True, text=True, timeout=90)
    print('$ apklayer ui %s -> %d %s' % (' '.join(args), r.returncode, r.stdout[:600].strip()), flush=True)
    assert (r.returncode == 0) == ok, 'apklayer ui %s: exit %d (%s)' % (' '.join(args), r.returncode, r.stderr.strip()[-300:])
    return r.stdout


app = subprocess.Popen(['bin/apklayer', 'run', PKG], env=ENV, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, start_new_session=True)
try:
    ui('wait', 'timeout=90000')
    ui('wait', 'timeout=60000', 'class=WebView')
    root = ET.fromstring(ui('dump'))
    nodes = list(root.iter('node'))
    print('nodes: %s' % [(n.get('class'), n.get('text'), n.get('package')) for n in nodes], flush=True)
    assert any(n.get('class', '').endswith('WebView') for n in nodes), 'no WebView node'
    ui('wait', 'timeout=15000', 'text=page never shows this', ok=False)  # the page's field takes focus ~15 s after the window (Chromium starts): the CLI's own wait as the delay
    ui('tap', '30', '150')  # the page's field fills the page
    ui('text', 'web ci')
    print('PASS apklayer ui: WebView page (WebView node, tap X Y, text accepted)', flush=True)
finally:
    subprocess.run(['bin/apklayer', 'stop', PKG], env=ENV, capture_output=True)
    instance.stop()
    if app.poll() is None: os.killpg(app.pid, signal.SIGKILL)
    app.wait()
    left = instance.mine('[a]pklayer.host.Main|[b]tload|[a]pklayer-shell')
    assert not left, left
