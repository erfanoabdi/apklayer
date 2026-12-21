#!/usr/bin/env python3
"""HTML and image clips both ways between the desktop's selection (wl-copy / wl-paste) and an app's ClipboardManager (hello-clip), through the shell
(bridge/shell/clipboard.c, clipboard_rich.c) and the host (HostClipboard). Needs wl-clipboard on the host (apt install wl-clipboard)."""
import hashlib
import os
import random
import selectors
import shutil
import struct
import struct
import socket
import subprocess
import sys
import tempfile
import time
import urllib.parse
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'lib'))
import instance  # noqa: E402  (changes into the repo root)

if sys.argv[1:] == ['sandbox'] and subprocess.run(['sh', str(Path(__file__).with_name('sandbox-ready.sh'))]).returncode:
    print('SKIP sandbox (needs tools/host-setup/sandbox.sh once)')
    sys.exit(0)
if not shutil.which('wl-copy'):
    sys.exit('SKIP wl-clipboard (wl-copy) is not installed')
SANDBOX = sys.argv[1:] == ['sandbox']  # the per-app sandbox (APKLAYER_SANDBOX=1, docs/INSTALL.md; needs tools/host-setup/sandbox.sh once): HTML, image, files, long text both ways
ENV = dict(instance.ENV, APKLAYER_RUNTIME_DEBUG='1', APKLAYER_DEBUG_INPUT='1', APKLAYER_DISPLAY_WIDTH='480', APKLAYER_DISPLAY_HEIGHT='600',
           APKLAYER_JOPTS='-Dapklayer.runms=60000', APKLAYER_SANDBOX='1' if SANDBOX else '0')
selector = selectors.DefaultSelector()
children = []
buffers = {}
lines = []
history = []  # every line seen, for "nothing arrived in between"
UID = os.getuid()
RUNTIME = Path(ENV['XDG_RUNTIME_DIR'])
CLIPDIR = RUNTIME / ('apklayer-clip-shared' if SANDBOX else 'apklayer-clip-%d' % UID)
tmp = Path(tempfile.mkdtemp(prefix='clip-rich-'))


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
                history.append(line)


rich_seen = [0]


def press_until(text):
    """A real key until the app logs `text`: the desktop is shared and its keyboard focus may sit in another window for a moment (the key press is lost then)."""
    for _ in range(8):
        if os.environ.get('APKLY_NESTED_KEYS'): instance.inject('hello.clip', 'focus', 'key:30')  # a private compositor (no libinput): the shell's own key path
        else: instance.keys('key:30', stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=True)
        try: return wait('app', text, 4)
        except AssertionError: pass
    return wait('app', text, 4)


def wait_rich():
    """The host's next 'clipboard to the system (rich' line: its io thread may log it before the app's own "set" line, which wait() would have dropped."""
    end = time.monotonic() + 20
    while sum('clipboard to the system (rich' in l for l in history) <= rich_seen[0]:
        assert time.monotonic() < end, 'no rich copy sent to the system'
        try: wait('app', 'clipboard to the system (rich', 2)
        except AssertionError: pass
    rich_seen[0] += 1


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
    if SANDBOX: instance.reclaim()  # files the apps' uids left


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
    press_until('[hello-clip] set html')
    # app -> desktop: HTML
    wait_rich()
    types = listed('text/html')
    assert 'text/plain' in types, types
    assert wl('--no-newline', '--type', 'text/html') == b'<b>app bold</b>', 'html'
    assert wl('--type', 'text/plain', '--no-newline') == b'app bold', 'plain text of the HTML clip'
    print('PASS app HTML -> desktop', flush=True)

    copy('text/plain;charset=utf-8', b'go-image-' + NONCE)
    wait('app', 'text=go-image-' + NONCE.decode())
    wait('app', '[hello-clip] armed image')
    done = press_until('[hello-clip] set image')
    sha = done.split('sha=')[1].strip()
    length = int(done.split('len=')[1].split()[0])
    wait_rich()
    listed('image/png')
    pasted = wl('--type', 'image/png')
    assert len(pasted) == length and hashlib.sha1(pasted).hexdigest() == sha, 'image bytes differ (%d vs %d)' % (len(pasted), length)
    print('PASS app image -> desktop (%d bytes)' % length, flush=True)

    def sha1(b): return hashlib.sha1(b).hexdigest()

    def app_copy(kind):
        """The app copies `kind` (a text clip from the desktop arms it, a real key triggers the copy): the line it logged."""
        copy('text/plain;charset=utf-8', ('go-%s-' % kind).encode() + NONCE)
        wait('app', 'text=go-%s-%s' % (kind, NONCE.decode()))
        wait('app', '[hello-clip] armed ' + kind)
        mark = len(history)
        done = press_until('[hello-clip] set ' + kind)
        while not any('clipboard to the system (rich' in l for l in history[mark:]):  # the host's io thread may log before the app's own line
            wait_rich()
        return done

    def paste_until(mime, expected, seconds=10):
        """wl-paste of `mime` until it is `expected` (the compositor switches owners a moment after the shell's set)."""
        end = time.monotonic() + seconds
        while True:
            try: got = wl('--type', mime, '--no-newline')
            except subprocess.CalledProcessError: got = None  # not offered (yet)
            if got == expected or time.monotonic() > end: return got

    def watch_clip(done, mime, expected, what):
        assert paste_until(mime, expected) == expected, what

    # desktop -> app: copied files (text/uri-list of three files, one with a space), item per file
    files = tmp / 'files'
    files.mkdir()
    data = {'d1.txt': b'file one\n', 'd2.bin': bytes(random.Random(9).randrange(256) for _ in range(70000)), 'sp ace.txt': b'with a space\n'}
    for name, body in data.items(): (files / name).write_bytes(body)
    copy('text/uri-list', ''.join('file://%s\r\n' % urllib.parse.quote(str(files / n)) for n in data).encode())
    got = wait('app', 'items=3')
    assert 'image=%d sha=%s' % (len(data['d1.txt']), sha1(data['d1.txt'])) in got and 'content/text/plain' in got and 'text/plain' in got, got
    for i, name in ((1, 'd2.bin'), (2, 'sp ace.txt')):
        item = wait('app', '[hello-clip] item %d ' % i)
        assert 'name=%s ' % name in item and 'len=%d sha=%s' % (len(data[name]), sha1(data[name])) in item, item
    print('PASS desktop files -> app (3 items, content Uris, names kept)', flush=True)

    # app -> desktop: text, a provider's content Uri and a file Uri as items: text/uri-list names both files, the bytes match
    done = app_copy('files')
    alpha, beta = done.split('alpha=')[1].split()[0], done.split('beta=')[1].split()[0]
    listed('text/uri-list')
    end = time.monotonic() + 10
    while time.monotonic() < end and len(wl('--type', 'text/uri-list').split()) < 2: pass
    uris = wl('--type', 'text/uri-list').decode().split()
    paths = [urllib.parse.unquote(u[len('file://'):]) for u in uris]
    assert [os.path.basename(p) for p in paths] == ['alpha.txt', 'beta.bin'], uris
    assert [sha1(open(p, 'rb').read()) for p in paths] == [alpha, beta], 'files differ'
    assert wl('--type', 'text/plain', '--no-newline') == b'note text'
    print('PASS app files (content Uri + file Uri) -> desktop', flush=True)

    # app -> desktop: 120 KB of text beside HTML (text over the 60 KB message and the 50 KB inline limit)
    done = app_copy('bigtext')
    length, sha = int(done.split('len=')[1].split()[0]), done.split('sha=')[1].strip()
    end = time.monotonic() + 10
    while True:
        pasted = wl('--type', 'text/plain', '--no-newline')
        if len(pasted) == length or time.monotonic() > end: break
    assert len(pasted) == length and sha1(pasted) == sha and wl('--type', 'text/html', '--no-newline') == b'<b>big text</b>', 'long text differs (%d vs %d)' % (len(pasted), length)
    assert not any(os.path.exists(p) for p in paths), 'the replaced copy kept its files: %s' % paths
    print('PASS app long text (%d bytes) + HTML -> desktop; the replaced files were removed' % length, flush=True)

    # caps: an HTML over 4 MB and an image over 16 MB are left out, the rest of the clip (the text) still goes
    app_copy('bightml')
    watch_clip(None, 'text/plain', b'small text of a big html', 'text of the big HTML clip')
    types = wl('--list-types').decode().split()
    assert 'text/html' not in types, types
    app_copy('bigimage')
    watch_clip(None, 'text/plain', b'small text of a big image', 'text of the big image clip')
    types = wl('--list-types').decode().split()
    assert not [t for t in types if t.startswith('image/')], types
    print('PASS app HTML over 4 MB and image over 16 MB: left out, the text goes', flush=True)

    # the other way: the desktop's 5 MB HTML and 17 MB image never reach the app; the next clip is the text alone
    mark = len(history)
    for mime, body in (('text/html', b'<p>' + b'0123456789abcdef' * (5 << 16)), ('image/png', b'\x89PNG' + bytes(17 << 20))):
        offers = lambda: (Path(instance.LOGDIR) / 'shell.log').read_text(errors='replace').count('clipboard selection offered')
        before, end = offers(), time.monotonic() + 20  # wl-copy reads all of stdin before it takes the selection: a later copy must not overtake it
        copy(mime, body)
        while offers() == before:  # not wl-paste: on GNOME its popup takes the focus wl-copy needs
            assert time.monotonic() < end, mime + ' never became the selection'
            selector.select(0.2)
    copy('text/plain;charset=utf-8', b'after-big-' + NONCE)
    got = wait('app', 'text=after-big-' + NONCE.decode())
    assert 'html=null' in got and 'image=' not in got, got
    assert not [l for l in history[mark:] if 'got types=' in l and ('htmllen' in l or 'image=' in l)], 'an oversize clip reached the app'
    print('PASS desktop HTML over 4 MB and image over 16 MB: not delivered', flush=True)

    if not SANDBOX:
        # the shell refuses every path outside the clip directory: a rogue client names files and a directory elsewhere, a symlink out, a '..'
        outside = tmp / 'outside'
        outside.mkdir()
        (outside / 'secret.html').write_text('<b>secret</b>')
        (outside / 'secret.img').write_bytes(b'\x89PNG' + b'x' * 100)
        (outside / 'secret.txt').write_text('secret text')
        evil = outside / 'files-evil'
        evil.mkdir()
        (evil / 'f.txt').write_text('evil file')
        for n in ('link.html', 'files-link'): (CLIPDIR / n).unlink(missing_ok=True)  # an earlier run's
        (CLIPDIR / 'link.html').symlink_to(outside / 'secret.html')
        (CLIPDIR / 'files-link').symlink_to(evil)

        def rogue(text, html, mime, image, textpath, filesdir):
            s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            s.connect(str(RUNTIME / 'apklayer/shell.sock'))
            def send(t, payload): s.sendall(struct.pack('<II', t, len(payload)) + payload)
            send(1, struct.pack('<i', os.getpid()) + b'hello.rogue')
            body = struct.pack('<I', len(text)) + text.encode() + b''.join(x.encode() + b'\0' for x in (html, mime, image, textpath, filesdir))
            instance.keys('key:30', stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=True)
            send(60, body)
            return s

        for label, args in (('outside paths', ('visible-1', str(outside / 'secret.html'), 'image/png', str(outside / 'secret.img'), '', str(evil))),
                            ('symlinks and ..', ('visible-2', str(CLIPDIR / 'link.html'), 'image/png', str(CLIPDIR) + '/../outside/secret.img', '', str(CLIPDIR / 'files-link')))):
            s = rogue(*args)
            assert paste_until('text/plain', args[0].encode()) == args[0].encode(), 'the valid text of the %s clip did not arrive' % label
            types = wl('--list-types').decode().split()
            assert not [t for t in types if t == 'text/html' or t.startswith('image/') or t == 'text/uri-list'], 'a refused path was offered (%s): %s' % (label, types)
            assert (outside / 'secret.html').read_text() == '<b>secret</b>' and (outside / 'secret.img').exists() and (outside / 'secret.txt').exists() and (evil / 'f.txt').exists(), 'a refused file was touched'
            s.close()
        # a text path outside the clip directory: no text, so nothing is published and the previous selection stays
        s = rogue('', '', '', '', str(outside / 'secret.txt'), '')
        assert paste_until('text/plain', b'visible-2') == b'visible-2' and (outside / 'secret.txt').read_text() == 'secret text', 'a refused text path replaced the selection or was removed'
        s.close()
        # the same message with a real file in the clip directory is taken: the refusals above are the paths', not the message's
        good = CLIPDIR / 'rogue-good.html'
        good.write_text('<i>good</i>')
        good.chmod(0o600)
        s = rogue('visible-3', str(good), '', '', '', '')
        assert paste_until('text/html', b'<i>good</i>') == b'<i>good</i>' and not good.exists(), 'a file in the clip directory was refused'
        s.close()
        for n in ('link.html', 'files-link'): (CLIPDIR / n).unlink(missing_ok=True)
        print('PASS clip paths outside the clip directory (absolute, symlink, .., directory) are refused', flush=True)
    print('PASS clipboard-rich' + (' (sandbox)' if SANDBOX else ''), flush=True)
finally:
    stop()
    shutil.rmtree(tmp, ignore_errors=True)
    for child in children:
        if child.poll() is None:
            child.terminate()
        child.wait()
    selector.close()
    left = instance.mine('[a]pklayer.host.Main|[b]tload|[a]pklayer-shell')
    assert not left, left
