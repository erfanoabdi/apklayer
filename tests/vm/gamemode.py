#!/usr/bin/env python3
"""SteamOS Game Mode (cli/gamemode.cpp, bridge/shell/window.c): `apklayer gamemode <package>` gives a fullscreen window with no title bar from
its first configure (the whole output, the app's picture that size); `--steam-shortcut` prints Steam's Target and Launch Options. The output is the
desktop's: gamescope itself cannot nest on the VM (its Vulkan compute pipelines fail on llvmpipe), so GAMESCOPE_WAYLAND_DISPLAY is untested."""
import os
from pathlib import Path
import re
import signal
import subprocess
import sys

from PIL import Image

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'lib'))
import instance  # noqa: E402  (changes into the repo root)
PKG = 'com.android.test.uibench'
checks = []

out = subprocess.run(['bin/apklayer', 'gamemode', '--steam-shortcut', PKG], env=instance.ENV, capture_output=True, text=True, check=True).stdout
f = dict(l.split(':\t', 1) for l in out.splitlines() if l.split(':\t')[0] in ('Target', 'Launch Options', 'Exec'))  # other lines: the runtime's own
assert f['Target'].endswith('apklayer') and f['Launch Options'] == 'gamemode ' + PKG and f['Exec'] == f['Target'] + ' gamemode ' + PKG, out
assert subprocess.run(['bin/apklayer', 'gamemode', '--steam-shortcut', 'bad name; rm'], env=instance.ENV, capture_output=True).returncode == 2
checks.append('shortcut output')

ENV = dict(instance.ENV)
ENV['APKLAYER_JOPTS'] = '-Dapklayer.debugkeys=true -Dapklayer.runms=14000 -Dapklayer.script=5000:navinset'
instance.stop()
log = instance.STATE / 'shell.log'
log.unlink(missing_ok=True)
cmd = ['bin/apklayer', 'gamemode', PKG]
app = subprocess.Popen(cmd, env=ENV, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, start_new_session=True)
try:
    text = app.communicate(timeout=90)[0].decode(errors='replace')  # the run ends by itself (runms)
    (instance.OUT / 'gamemode.log').write_text(text)
    assert app.returncode == 0, 'app failed: %s' % text[-500:]
    sl = log.read_text(errors='replace')
    assert 'fullscreen on' in sl, 'the shell was not asked for fullscreen'
    c = [m.groups() for m in re.finditer(r'configure content (\d+)x(\d+) @(\d+)% \((\d+)x(\d+) px\), title bar (\d+) logical', sl)]
    assert c and all(x[5] == '0' for x in c), 'a configure with a title bar: %s' % c
    checks.append('fullscreen, no title bar, configure %sx%s' % c[-1][:2])
    print('PASS gamemode: %s' % (', '.join(checks)), flush=True)
finally:
    instance.stop()
    if app.poll() is None: os.killpg(app.pid, signal.SIGKILL)
    left = instance.mine('[a]pklayer.host.Main|[b]tload|[a]pklayer-shell')
    assert not left, left
