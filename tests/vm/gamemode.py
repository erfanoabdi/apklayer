#!/usr/bin/env python3
"""SteamOS Game Mode (cli/gamemode.cpp, cli/steam_shortcut.cpp, bridge/shell/window.c): `apklayer gamemode <package>` gives a fullscreen window with no
title bar from its first configure, also when a desktop-mode shell (and the app) is running already; `--steam-shortcut` prints Steam's Target and Launch
Options; `--add-to-steam` writes the shortcut into a fixture shortcuts.vdf (backup first, no duplicate, an unknown file untouched). The output is the
desktop's: gamescope itself cannot nest on the VM (its Vulkan compute pipelines fail on llvmpipe), see tests/vm/gamescope.sh for the real GPU."""
import os
from pathlib import Path
import re
import shutil
import signal
import struct
import subprocess
import sys
import tempfile
import time
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'lib'))
import instance  # noqa: E402  (changes into the repo root)
PKG = 'com.android.test.uibench'
checks = []
CLI = ['bin/apklayer']


def run_cli(*args, **kw):
    return subprocess.run(CLI + list(args), env=instance.ENV, capture_output=True, text=True, **kw)


out = run_cli('gamemode', '--steam-shortcut', PKG, check=True).stdout
f = dict(l.split(':\t', 1) for l in out.splitlines() if l.split(':\t')[0] in ('Target', 'Launch Options', 'Exec'))  # other lines: the runtime's own
assert f['Target'].endswith('apklayer') and f['Launch Options'] == 'gamemode ' + PKG and f['Exec'] == f['Target'] + ' gamemode ' + PKG, out
assert run_cli('gamemode', '--steam-shortcut', 'bad name; rm').returncode == 2
checks.append('shortcut output')


def parse_vdf(data):
    """A Steam binary vdf: nested maps of (0 map, 1 string, 2 int32, 8 end) as dicts."""
    pos = 0

    def cstr():
        nonlocal pos
        end = data.index(b'\0', pos)
        s, pos = data[pos:end].decode(), end + 1
        return s

    def parse_map():
        nonlocal pos
        d = {}
        while True:
            t = data[pos]
            pos += 1
            if t == 8: return d
            key = cstr()
            if t == 0: d[key] = parse_map()
            elif t == 1: d[key] = cstr()
            elif t == 2: d[key], pos = struct.unpack_from('<I', data, pos)[0], pos + 4
            else: raise AssertionError('type %d' % t)

    return parse_map()


def entry(index, name, exe, options):
    """An entry as Steam itself writes it (a tags map with one tag), for the fixture: other tools' entries must survive."""
    e = b'\0%d\0' % index
    e += b'\2appid\0' + struct.pack('<I', zlib.crc32((exe + name).encode()) | 0x80000000)
    for k, v in (('AppName', name), ('Exe', exe), ('StartDir', '"/home/deck"'), ('icon', ''), ('ShortcutPath', ''), ('LaunchOptions', options)):
        e += b'\1' + k.encode() + b'\0' + v.encode() + b'\0'
    e += b'\2IsHidden\0' + struct.pack('<I', 0) + b'\0tags\0\1' + b'0\0favorite\0' + b'\x08' + b'\x08'
    return e


STEAM = Path(tempfile.mkdtemp(prefix='apklayer-gamemode-steam-', dir=instance.ROOT))
try:
    config = STEAM / 'userdata/4242/config'
    config.mkdir(parents=True)
    (STEAM / 'userdata/0').mkdir()  # Steam's anonymous user: skipped
    vdf = config / 'shortcuts.vdf'
    original = b'\0shortcuts\0' + entry(0, 'Other', '"/usr/bin/other"', '--x') + entry(1, 'Other2', '"/usr/bin/other2"', '') + b'\x08\x08'
    vdf.write_bytes(original)
    r = run_cli('gamemode', '--add-to-steam', PKG, '--name', 'UiBench', '--steam-dir', str(STEAM))
    assert r.returncode == 0 and 'added %s' % PKG in r.stdout, r.stdout + r.stderr
    data = vdf.read_bytes()
    assert data.startswith(original[:-2]) and data.endswith(b'\x08\x08'), 'the existing entries are not kept byte for byte'
    backups = sorted(config.glob('shortcuts.vdf.apklayer-*'))
    assert len(backups) == 1 and backups[0].read_bytes() == original, backups
    tree = parse_vdf(data)['shortcuts']
    assert sorted(tree) == ['0', '1', '2'] and tree['0']['AppName'] == 'Other', tree.keys()
    new = tree['2']
    exe = f['Target']
    assert new['AppName'] == 'UiBench' and new['Exe'] == '"%s"' % exe and new['LaunchOptions'] == f['Launch Options'], new
    assert new['appid'] == zlib.crc32(('"%s"UiBench' % exe).encode()) | 0x80000000 and new['AllowOverlay'] == 1 and new['tags'] == {}, new
    again = run_cli('gamemode', '--add-to-steam', PKG, '--name', 'UiBench', '--steam-dir', str(STEAM))
    assert again.returncode == 0 and 'already in' in again.stdout and vdf.read_bytes() == data, again.stdout
    vdf.write_bytes(b'not a vdf file')  # a file this version does not understand is never rewritten
    bad = run_cli('gamemode', '--add-to-steam', PKG, '--steam-dir', str(STEAM))
    assert bad.returncode == 1 and vdf.read_bytes() == b'not a vdf file', bad.stderr
    vdf.unlink()  # no shortcuts yet: created
    for b in config.glob('shortcuts.vdf.apklayer-*'): b.unlink()
    assert run_cli('gamemode', '--add-to-steam', PKG, '--steam-dir', str(STEAM)).returncode == 0
    assert parse_vdf(vdf.read_bytes())['shortcuts']['0']['AppName'] == PKG
    checks.append('--add-to-steam: appended, backup, no duplicate, unknown file kept, new file')
finally:
    shutil.rmtree(STEAM, ignore_errors=True)

ENV = dict(instance.ENV)
ENV['APKLAYER_JOPTS'] = '-Dapklayer.debugkeys=true -Dapklayer.runms=14000 -Dapklayer.script=5000:navinset'
instance.stop()
log = instance.STATE / 'shell.log'
log.unlink(missing_ok=True)


def shell_log():
    return log.read_text(errors='replace') if log.exists() else ''


def wait_log(pattern, since, seconds=90):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        if re.search(pattern, shell_log()[since:]): return
        time.sleep(0.5)
    raise AssertionError('no "%s" in the shell log: %s' % (pattern, shell_log()[since:][-800:]))


def configures(since):
    return [m.groups() for m in re.finditer(r'configure content (\d+)x(\d+) @(\d+)% \((\d+)x(\d+) px\), title bar (\d+) logical', shell_log()[since:])]


def stdout_of(proc):
    text = proc.communicate(timeout=90)[0].decode(errors='replace')
    assert proc.returncode == 0, 'app failed: %s' % text[-500:]
    return text


apps = []
try:
    # a desktop-mode run first: the shell it starts outlives the app (window shell of the instance) and was started without game mode
    apps.append(subprocess.Popen(CLI + ['run', PKG], env=dict(ENV, APKLAYER_JOPTS='-Dapklayer.debugkeys=true -Dapklayer.runms=6000'), stdout=subprocess.PIPE, stderr=subprocess.STDOUT, start_new_session=True))
    stdout_of(apps[-1])
    assert 'fullscreen on' not in shell_log() and instance.mine('[a]pklayer-shell'), 'a plain run: shell alive, no fullscreen'
    checks.append('desktop-mode shell running')

    # gamemode against that running shell (the setting is not read once at the shell's start)
    since = len(shell_log())
    apps.append(subprocess.Popen(CLI + ['gamemode', PKG], env=ENV, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, start_new_session=True))
    (instance.OUT / 'gamemode.log').write_text(stdout_of(apps[-1]))
    sl = shell_log()[since:]
    assert 'game mode on' in sl and 'fullscreen on' in sl, 'the running shell was not asked for fullscreen: %s' % sl[-600:]
    c = configures(since)
    assert c and all(x[5] == '0' for x in c), 'a configure with a title bar: %s' % c
    checks.append('fullscreen, no title bar, configure %sx%s from a running desktop shell' % c[-1][:2])

    # a plain run afterwards is a desktop window again (the shell is told "off")
    since = len(shell_log())
    apps.append(subprocess.Popen(CLI + ['run', PKG], env=dict(ENV, APKLAYER_JOPTS='-Dapklayer.runms=6000'), stdout=subprocess.PIPE, stderr=subprocess.STDOUT, start_new_session=True))
    stdout_of(apps[-1])
    assert 'game mode off' in shell_log()[since:] and 'fullscreen on' not in shell_log()[since:], shell_log()[since:][-600:]
    checks.append('plain run switches it off again')

    # the app runs in a desktop window, then gamemode: the launch is handed to the running app and its window goes fullscreen
    since = len(shell_log())
    apps.append(subprocess.Popen(CLI + ['run', PKG], env=dict(ENV, APKLAYER_JOPTS='-Dapklayer.runms=40000'), stdout=subprocess.PIPE, stderr=subprocess.STDOUT, start_new_session=True))
    wait_log(r'window \d+ ', since)
    assert 'fullscreen on' not in shell_log()[since:]
    relaunch = run_cli('gamemode', PKG, timeout=90)
    assert relaunch.returncode == 0 and 'launch handed to it' in relaunch.stdout, relaunch.stdout + relaunch.stderr
    wait_log(r'fullscreen on', since, 30)
    wait_log(r'configure content \d+x\d+ @\d+% \(\d+x\d+ px\), title bar 0', since, 30)
    checks.append('running app: its window goes fullscreen')
    print('PASS gamemode: %s' % (', '.join(checks)), flush=True)
finally:
    instance.stop()
    for a in apps:
        if a.poll() is None: os.killpg(a.pid, signal.SIGKILL)
    left = instance.mine('[a]pklayer.host.Main|[b]tload|[a]pklayer-shell')
    assert not left, left
