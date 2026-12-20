#!/usr/bin/env python3
"""HTML and image clips both ways between the desktop's selection (wl-copy / wl-paste) and an app's ClipboardManager (hello-clip), through the shell
(bridge/shell/clipboard.c, clipboard_rich.c) and the host (HostClipboard). Needs wl-clipboard on the host (apt install wl-clipboard)."""
import hashlib
import os
import random
import selectors
import shutil
import struct
import subprocess
import sys
import time
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'lib'))
import instance  # noqa: E402  (changes into the repo root)

if not shutil.which('wl-copy'):
    sys.exit('SKIP wl-clipboard (wl-copy) is not installed')
ENV = dict(instance.ENV, APKLAYER_RUNTIME_DEBUG='1', APKLAYER_DEBUG_INPUT='1', APKLAYER_DISPLAY_WIDTH='480', APKLAYER_DISPLAY_HEIGHT='600',
           APKLAYER_JOPTS='-Dapklayer.runms=60000')
selector = selectors.DefaultSelector()
children = []
buffers = {}
lines = []


def png():
    """A 200x200 RGB PNG of seeded noise (~120 KB, over the inline message size)."""
    w = 200
    rng = random.Random(5)
    raw = b''.join(b'\0' + bytes(rng.randrange(256) for _ in range(w * 3)) for _ in range(w))

    def chunk(kind, data):
        return struct.pack('>I', len(data)) + kind + data + struct.pack('>I', zlib.crc32(kind + data))
    return b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, w, 8, 2, 0, 0, 0)) + chunk(b'IDAT', zlib.compress(raw)) + chunk(b'IEND', b'')


def watch(proc, name):
    selector.register(proc.stdout, selectors.EVENT_READ, name)
    buffers[name] = b''


def wait(name, text, timeout=20):
    """The next line of `name` (an app or the clipboard watcher) containing `text`; the lines before it are dropped."""
    end = time.monotonic() + timeout
    while True:
        for i, (who, line) in enumerate(lines):
            if who == name and text in line:
                del lines[:i + 1]
                return line
        assert time.monotonic() < end, 'timeout waiting for %s: %s' % (name, text)
        for key, _ in selector.select(2):
            data = os.read(key.fd, 65536)
            assert data, '%s ended' % key.data
            parts = (buffers[key.data] + data).split(b'\n')
            buffers[key.data] = parts.pop()
            for raw in parts:
                line = raw.decode(errors='replace')
                if key.data == 'app' and not line.startswith('[hello-clip]') and '[apklayer]' not in line:
                    continue
                print(key.data, line, flush=True)
                lines.append((key.data, line))


def wl(*args, data=None):
    return subprocess.run(['wl-paste', *args], env=ENV, input=data, capture_output=True, check=True).stdout


def listed(mime):
    """wl-paste --list-types once the shell owns the selection: the host logs before it sends, and the compositor needs a moment to switch owners
    (each wl-paste is itself a round trip, no sleep: retried up to 10 s)."""
    end = time.monotonic() + 10
    while True:
        types = wl('--list-types').decode().split()
        if mime in types or time.monotonic() > end:
            break
    assert mime in types, 'the selection does not offer %s: %s' % (mime, types)
    return types


def copy(mime, data):
    owner = subprocess.Popen(['wl-copy', '--foreground', '--type', mime], env=ENV, stdin=subprocess.PIPE)
    children.append(owner)
    owner.stdin.write(data)
    owner.stdin.close()
    return owner


def stop():
    subprocess.run(['bin/apklayer', 'stop'], env=ENV, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


NONCE = str(os.getpid()).encode()  # the desktop's selection is shared: a trigger text left by another run must not fire this one
subprocess.run(['wl-copy', '--clear'], env=ENV)
stop()
try:
    app = subprocess.Popen(['bin/apklayer', 'run', 'hello.clip'], env=ENV, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, start_new_session=True)
    children.append(app)
    watch(app, 'app')
    wait('app', '[hello-clip] ready', 60)

    # desktop -> app: HTML
    copy('text/html', b'<b>hello-html</b>')
    got = wait('app', 'html=<b>hello-html</b>')  # (the desktop's earlier selection arrives first)
    assert 'html=<b>hello-html</b>' in got and 'text/html' in got and 'hello-html' in got.split('text=')[1], got
    print('PASS desktop HTML -> app', flush=True)

    # desktop -> app: an image (about 120 KB, through a file)
    image = png()
    copy('image/png', image)
    got = wait('app', '[hello-clip] got types=image/png')
    assert 'image=%d sha=%s' % (len(image), hashlib.sha1(image).hexdigest()) in got and 'image/png' in got and 'content/image/png' in got, got
    print('PASS desktop image -> app (%d bytes)' % len(image), flush=True)

    # desktop -> app: plain text still the old path (and the trigger of the next step)
    copy('text/plain;charset=utf-8', b'go-html-' + NONCE)
    wait('app', 'text=go-html-' + NONCE.decode())  # (what the desktop had selected before is skipped)
    wait('app', '[hello-clip] armed html')
    instance.keys('key:30', stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=True)  # a real key: the compositor takes a selection only after an input serial
    wait('app', '[hello-clip] set html')
    # app -> desktop: HTML
    wait('app', 'clipboard to the system (rich')
    types = listed('text/html')
    assert 'text/plain' in types, types
    assert wl('--no-newline', '--type', 'text/html') == b'<b>app bold</b>', 'html'
    assert wl('--type', 'text/plain', '--no-newline') == b'app bold', 'plain text of the HTML clip'
    print('PASS app HTML -> desktop', flush=True)

    copy('text/plain;charset=utf-8', b'go-image-' + NONCE)
    wait('app', 'text=go-image-' + NONCE.decode())
    wait('app', '[hello-clip] armed image')
    instance.keys('key:30', stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=True)
    done = wait('app', '[hello-clip] set image')
    sha = done.split('sha=')[1].strip()
    length = int(done.split('len=')[1].split()[0])
    wait('app', 'clipboard to the system (rich')
    listed('image/png')
    pasted = wl('--type', 'image/png')
    assert len(pasted) == length and hashlib.sha1(pasted).hexdigest() == sha, 'image bytes differ (%d vs %d)' % (len(pasted), length)
    print('PASS app image -> desktop (%d bytes)' % length, flush=True)
    print('PASS clipboard-rich', flush=True)
finally:
    stop()
    for child in children:
        if child.poll() is None:
            child.terminate()
        child.wait()
    selector.close()
    left = instance.mine('[a]pklayer.host.Main|[b]tload|[a]pklayer-shell')
    assert not left, left
