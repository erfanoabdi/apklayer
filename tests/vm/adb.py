#!/usr/bin/env python3
"""`apklayer adb on` (cli/adb.cpp, adb_services.cpp, adb_auth.cpp): the instance as an adb device, driven by the system `adb` client (its own adb server
port, so no other adb server of the host is touched). The host's adb server finds the emulator-<n> serial by itself (no `adb connect`), authorizes with
~/.android/adbkey, and install, shell (getprop, pm, am start, input), push/pull, exec-out screencap and logcat work through it. A second key is refused."""
import os
import re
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
    print('$ adb %s -> %d %s%s' % (' '.join(args), r.returncode, shown[:300].strip() if not binary else shown, (' | ' + r.stderr.strip()[:200]) if r.stderr and not binary else ''), flush=True)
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
    adb('shell', 'frobnicate', ok=True, serial=serial)  # legacy shell: no exit status, the text says it
    assert 'not supported' in adb('shell', 'frobnicate', serial=serial)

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
    assert png[:8] == b'\x89PNG\r\n\x1a\n' and len(png) > 1000, 'screencap is no PNG'
    log = adb('logcat', '-d', serial=serial)
    assert len(log.strip()) > 0 and 'not supported' not in log, 'logcat is empty or refused'
    adb('shell', 'am', 'force-stop', PKG, serial=serial)

    # a client with another key is refused (a fresh ADB_VENDOR_KEYS-only client cannot sign for adbkey.pub)
    import socket, struct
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
    print('PASS apklayer adb: devices (emulator serial), getprop, install (push, streamed, session), pm list, push/pull, am start, input, screencap, logcat; foreign key refused', flush=True)
finally:
    tidy()
    left = instance.mine('[a]pklayer.host.Main|[b]tload|[a]pklayer-shell')
    assert not left, left
