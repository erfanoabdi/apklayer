#!/usr/bin/env python3
"""`apklayer adb on` (cli/adb*.cpp): the instance as an adb device, driven by the system `adb` client (its own adb server port, so no other adb server of
the host is touched). The host's adb server finds the emulator-<n> serial by itself and `adb connect` reaches it too, authorizes with ~/.android/adbkey;
install, shell_v2 (exit status, stderr apart), an interactive shell (pipe and pty), getprop/settings/dumpsys/wm, push/pull, screencap, logcat (followed),
forward/reverse, jdwp and `am instrument` (the real am output) work through it. A second key is refused."""
import os
import re
import socket
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'lib'))
import instance  # noqa: E402  (changes into the repo root)
PKG = 'hello.input'
APK = Path('.tests/apks/hello-input.apk')
ENV = dict(instance.ENV, ANDROID_ADB_SERVER_PORT=str(5400 + os.getuid() % 100 + sum(map(ord, instance.INSTANCE)) % 90))


def cli(*args):
    return subprocess.run(['bin/apklayer', *args], env=ENV, capture_output=True, text=True, timeout=120)


def adb(*args, ok=True, binary=False, serial=None, stdin=None):
    r = subprocess.run(['adb', *(['-s', serial] if serial else []), *args], env=ENV, capture_output=True, text=not binary, timeout=120, stdin=stdin)
    shown = r.stdout if not binary else '(%d bytes)' % len(r.stdout)
    print('$ adb %s -> %d %s%s' % (' '.join(args), r.returncode, shown[:300].strip() if not binary else shown, (' | ' + r.stderr.strip()[-900:]) if r.stderr and not binary else ''), flush=True)
    assert (r.returncode == 0) == ok, 'adb %s: exit %d' % (' '.join(args), r.returncode)
    return r.stdout


def tidy():
    adb_off = cli('adb', 'off')
    subprocess.run(['adb', 'kill-server'], env=ENV, capture_output=True, timeout=30)
    instance.stop()
    return adb_off


try:
    subprocess.run(['adb', 'start-server'], env=ENV, capture_output=True, timeout=60)  # also makes ~/.android/adbkey(.pub) on a host that has none
    cli('adb', 'off')
    assert cli('adb', 'status').stdout.strip() == 'adb off', 'adb is on after `adb off`'
    on = cli('adb', 'on')
    print(on.stdout.strip(), flush=True)
    serial = re.search(r'emulator-\d+', on.stdout).group(0)
    port = int(re.search(r'127\.0\.0\.1:(\d+)', on.stdout).group(1))
    assert 'on: ' + serial in cli('adb', 'status').stdout
    adb('wait-for-device', serial=serial)  # the adb server's own emulator scan
    devices = adb('devices')
    assert re.search(r'^%s\s+device$' % serial, devices, re.M), 'no %s in adb devices:\n%s' % (serial, devices)
    assert adb('shell', 'getprop', 'ro.product.model', serial=serial).strip() == 'Pixel 6 Pro'
    assert adb('shell', 'getprop', 'ro.build.version.sdk', serial=serial).strip().isdigit()
    # shell_v2 through the adb server's smart socket (Debian's adb server does not negotiate shell_v2 itself: `adb features` lacks it, so its client speaks the
    # legacy shell; the server still passes any service string on): packets 1 stdout, 2 stderr, 3 exit status; stdin packets 0, close 4
    def v2(service, stdin=b'', timeout=60):
        c = socket.create_connection(('127.0.0.1', int(ENV['ANDROID_ADB_SERVER_PORT'])), timeout=timeout)
        for req in ('host:transport:' + serial, service):
            c.sendall(b'%04x' % len(req) + req.encode())
            assert c.recv(4) == b'OKAY', req
        if stdin: c.sendall(struct.pack('<BI', 0, len(stdin)) + stdin)
        got, buf, code = {1: b'', 2: b''}, b'', None
        while code is None:
            while len(buf) < 5 or len(buf) < 5 + struct.unpack('<I', buf[1:5])[0]:
                chunk = c.recv(65536)
                assert chunk, 'stream ended without an exit packet: %r' % got
                buf += chunk
            kind, n = buf[0], struct.unpack('<I', buf[1:5])[0]
            data, buf = buf[5:5 + n], buf[5 + n:]
            if kind == 3: code = data[0]
            else: got[kind] += data
        c.close()
        return code, got[1], got[2]
    code, so, se = v2('shell,v2,raw:frobnicate')
    assert code == 127 and so == b'' and b'not supported' in se, (code, so, se)
    assert v2('shell,v2,raw:exit 7')[0] == 7 and v2('shell,v2,raw:getprop ro.product.model')[:2] == (0, b'Pixel 6 Pro\n')
    code, so, se = v2('shell,v2,raw:', stdin=b'getprop ro.product.model\nexit 3\n')
    assert code == 3 and b'Pixel 6 Pro' in so, (code, so, se)
    code, so, se = v2('shell,v2,TERM=xterm,pty:', stdin=b'getprop ro.product.model\nexit 4\n')
    assert code == 4 and b'Pixel 6 Pro' in so and b'apklayer:/ $' in so and b'getprop ro.product.model' in so, (code, so, se)  # prompt and the terminal's echo
    print('PASS shell_v2: exit status 127/7/0/3/4, stderr apart, raw interactive shell on stdin packets, pty shell (prompt, echo)', flush=True)
    assert 'not supported' in adb('shell', 'frobnicate', serial=serial)  # the client's legacy shell: the text, no status

    # install: `adb install` streams through `cmd package install -S`, then the package list shows it; uninstall through pm
    adb('shell', 'pm', 'uninstall', PKG, serial=serial)
    assert PKG not in adb('shell', 'pm', 'list', 'packages', serial=serial)
    assert 'Success' in adb('install', str(APK), serial=serial)
    assert 'package:' + PKG in adb('shell', 'pm', 'list', 'packages', '-3', serial=serial)
    assert 'Success' in adb('install', '-r', str(APK), serial=serial)

    # the streamed path (what newer clients use with the `cmd` feature) and a split-style session, the bytes on stdin
    size = str(APK.stat().st_size)
    with open(APK, 'rb') as f:
        assert 'Success' in adb('shell', 'cmd', 'package', 'install', '-S', size, serial=serial, stdin=f)
    session = re.search(r'\[(\d+)\]', adb('shell', 'pm', 'install-create', '-S', size, serial=serial)).group(1)
    with open(APK, 'rb') as f:
        assert 'Success' in adb('shell', 'pm', 'install-write', '-S', size, session, 'base.apk', '-', serial=serial, stdin=f)
    assert 'Success' in adb('shell', 'pm', 'install-commit', session, serial=serial)

    # files: push/pull through sync: (/data/local/tmp is the instance's own, /sdcard its emulated storage)
    with tempfile.TemporaryDirectory() as tmp:
        src, back = Path(tmp) / 'in.bin', Path(tmp) / 'out.bin'
        src.write_bytes(os.urandom(300000))
        adb('push', str(src), '/data/local/tmp/adbtest.bin', serial=serial)
        adb('push', str(src), '/sdcard/adbtest.bin', serial=serial)
        adb('pull', '/data/local/tmp/adbtest.bin', str(back), serial=serial)
        assert back.read_bytes() == src.read_bytes(), 'pulled file differs'
        adb('pull', '/etc/passwd', str(back), ok=False, serial=serial)  # nothing outside the instance's own directories

    # an app, input, screenshot, log
    out = adb('shell', 'am', 'start', '-n', PKG + '/.Main', serial=serial)
    assert 'Starting' in out
    assert 'hello.input' in cli('ui', 'dump', PKG).stdout, 'am start did not show the app'
    adb('shell', 'input', 'tap', '100', '100', serial=serial)
    adb('shell', 'input', 'keyevent', 'KEYCODE_BACK', serial=serial)
    png = adb('exec-out', 'screencap', '-p', binary=True, serial=serial)
    assert png[:8] == b'\x89PNG\r\n\x1a\n' and len(png) > 200, 'screencap is no PNG'
    log = adb('logcat', '-d', serial=serial)
    assert len(log.strip()) > 0 and 'not supported' not in log, 'logcat is empty or refused'
    adb('shell', 'am', 'force-stop', PKG, serial=serial)

    # system commands over the instance's real state
    assert 'package' in adb('shell', 'dumpsys', '-l', serial=serial) or 'Currently running services' in adb('shell', 'dumpsys', '-l', serial=serial)
    assert 'versionName=' in adb('shell', 'dumpsys', 'package', PKG, serial=serial)
    assert re.search(r'Physical size: \d+x\d+', adb('shell', 'wm', 'size', serial=serial))
    assert re.search(r'Physical density: \d+', adb('shell', 'wm', 'density', serial=serial))
    adb('shell', 'settings', 'put', 'global', 'adb_test_key', 'v1', serial=serial)
    assert adb('shell', 'settings', 'get', 'global', 'adb_test_key', serial=serial).strip() == 'v1'
    assert 'adb_test_key=v1' in adb('shell', 'settings', 'list', 'global', serial=serial)
    adb('shell', 'settings', 'delete', 'global', 'adb_test_key', serial=serial)
    assert adb('shell', 'settings', 'get', 'global', 'adb_test_key', serial=serial).strip() == 'null'
    print('PASS dumpsys, wm size/density, settings get/put/list/delete (the hub\'s Settings provider), getprop', flush=True)

    # logcat follows: a line appended to the log reaches a running `adb logcat`
    import time
    follow = subprocess.Popen(['adb', '-s', serial, 'logcat'], env=ENV, stdout=subprocess.PIPE, text=True)
    marker = 'ADBFOLLOW-%d' % os.getpid()
    time.sleep(1)
    last = Path(instance.LOGDIR, 'adb.last').read_text().strip()
    log = Path(instance.LOGDIR, 'app-%s.log' % last)
    with open(log if log.exists() else Path(instance.LOGDIR, 'hub.log'), 'a') as f: f.write(marker + '\n')
    seen = ''
    for _ in range(100):
        line = follow.stdout.readline()
        seen += line
        if marker in line: break
    follow.terminate(); follow.wait(timeout=30)
    assert marker in seen, 'logcat did not follow'
    print('PASS logcat follows the log', flush=True)

    # forward / reverse: a host echo server through the device's tcp: streams
    import threading
    def echo_server(port):
        srv = socket.socket(); srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1); srv.bind(('127.0.0.1', port)); srv.listen(4)
        def serve():
            while True:
                try: c, _ = srv.accept()
                except OSError: return
                def one(c=c):
                    while (d := c.recv(4096)): c.sendall(d.upper())
                    c.close()
                threading.Thread(target=one, daemon=True).start()
        threading.Thread(target=serve, daemon=True).start()
        return srv
    def free_port():
        t = socket.socket(); t.bind(('127.0.0.1', 0)); p = t.getsockname()[1]; t.close(); return p
    def ask(port, text):
        c = socket.create_connection(('127.0.0.1', port), timeout=20); c.sendall(text); got = c.recv(4096); c.close(); return got
    srv_port, fwd_port, rev_port = free_port(), free_port(), free_port()
    srv = echo_server(srv_port)
    adb('forward', 'tcp:%d' % fwd_port, 'tcp:%d' % srv_port, serial=serial)
    assert 'tcp:%d' % fwd_port in adb('forward', '--list')
    assert ask(fwd_port, b'forward') == b'FORWARD', 'adb forward does not carry data'
    adb('forward', '--remove', 'tcp:%d' % fwd_port, serial=serial)
    adb('reverse', 'tcp:%d' % rev_port, 'tcp:%d' % srv_port, serial=serial)
    assert 'tcp:%d' % rev_port in adb('reverse', '--list', serial=serial)
    assert ask(rev_port, b'reverse') == b'REVERSE', 'adb reverse does not carry data'
    adb('reverse', '--remove', 'tcp:%d' % rev_port, serial=serial)
    adb('reverse', 'tcp:%d' % srv_port, 'tcp:%d' % srv_port, ok=False, serial=serial)  # one loopback: the same port would loop
    srv.close()
    print('PASS forward and reverse carry data (echo server); same-port reverse refused', flush=True)

    # adb connect: the TCP route of the same endpoint
    assert 'connected' in adb('connect', '127.0.0.1:%d' % port)
    assert adb('-s', '127.0.0.1:%d' % port, 'shell', 'getprop', 'ro.product.model').strip() == 'Pixel 6 Pro'
    adb('disconnect', '127.0.0.1:%d' % port)
    print('PASS adb connect 127.0.0.1:%d (shell through it), disconnect' % port, flush=True)

    # jdwp: the launched JVM has the debug agent; its pid is listed and a handshake goes through forward jdwp:
    adb('shell', 'am', 'start', '-n', PKG + '/.Main', serial=serial)
    pids = adb('jdwp', serial=serial).split()
    assert pids, 'adb jdwp lists nothing'
    jport = free_port()
    adb('forward', 'tcp:%d' % jport, 'jdwp:%s' % pids[0], serial=serial)
    assert ask(jport, b'JDWP-Handshake') == b'JDWP-Handshake', 'no JDWP handshake'
    adb('forward', '--remove', 'tcp:%d' % jport, serial=serial)
    adb('shell', 'am', 'force-stop', PKG, serial=serial)
    print('PASS jdwp: pid %s listed, handshake through forward jdwp:' % pids[0], flush=True)

    # am instrument: hello.instr/.Run runs in hello.input's process; its status and result come back as `am` prints them
    assert 'Success' in adb('install', str(Path('.tests/apks/hello-instr.apk')), serial=serial)
    raw = adb('shell', 'am', 'instrument', '-w', '-r', '-e', 'who', 'apklayer', 'hello.instr/.Run', serial=serial)
    for want in ('INSTRUMENTATION_STATUS: test=targetPackage', 'INSTRUMENTATION_STATUS_CODE: 1', 'INSTRUMENTATION_STATUS_CODE: 0', 'INSTRUMENTATION_STATUS: class=hello.instr.Run',
                 'INSTRUMENTATION_RESULT: stream=', 'OK (2 tests)', 'INSTRUMENTATION_CODE: -1'):
        assert want in raw, '%r missing in:\n%s' % (want, raw)
    assert 'INSTRUMENTATION_STATUS_CODE: -2' not in raw
    plain = adb('shell', 'am', 'instrument', '-w', '-e', 'who', 'apklayer', 'hello.instr/.Run', serial=serial)
    assert 'OK (2 tests)' in plain and 'INSTRUMENTATION_STATUS' not in plain, plain
    print('PASS am instrument -w -r (INSTRUMENTATION_STATUS/_CODE lines, RESULT, CODE -1) and without -r (the stream text)', flush=True)

    # a client with another key is refused (a fresh ADB_VENDOR_KEYS-only client cannot sign for adbkey.pub)
    s = socket.create_connection(('127.0.0.1', port), timeout=10)
    s.sendall(struct.pack('<6I', 0x4e584e43, 0x01000001, 4096, 0, 0, 0x4e584e43 ^ 0xffffffff))
    head = s.recv(24)
    assert struct.unpack('<6I', head)[0] == 0x48545541, 'no AUTH challenge'
    s.recv(20)
    bogus = os.urandom(256)
    s.sendall(struct.pack('<6I', 0x48545541, 2, 0, 256, 0, 0x48545541 ^ 0xffffffff) + bogus)
    s.recv(24); s.recv(20)  # a new challenge: the bad signature did not open the device
    s.sendall(struct.pack('<6I', 0x48545541, 3, 0, 8, 0, 0x48545541 ^ 0xffffffff) + b'otherkey')
    assert s.recv(24) == b'', 'a public key other than adbkey.pub was answered'
    s.close()
    assert cli('adb', 'off').returncode == 0
    assert cli('adb', 'status').stdout.strip() == 'adb off'
    print('PASS apklayer adb: devices, getprop, install, push/pull, am start, input, screencap, logcat, shell_v2, shell, forward/reverse, connect, jdwp, am instrument; foreign key refused', flush=True)
finally:
    tidy()
    left = instance.mine('[a]pklayer.host.Main|[b]tload|[a]pklayer-shell')
    assert not left, left
