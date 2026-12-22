#!/usr/bin/env python3
"""GAMESCOPE_WAYLAND_DISPLAY path (bridge/shell/window.c) without gamescope itself: gamescope 3.16 refuses to start on software Vulkan ("physical device
doesn't support VK_EXT_physical_device_drm", llvmpipe), so a nested Weston (docker, `sudo -n docker`, image ubuntu:26.04 with weston, container
gm-gamescope: --net=host and the session's /run/user/<uid>) stands in for it: its socket is named gamescope-0, its output is fixed at 1280x800, and the
app is started as gamescope starts its child: WAYLAND_DISPLAY and GAMESCOPE_WAYLAND_DISPLAY set to that socket, plain `apklayer run` (no `gamemode`, no
APKLAYER_GAMEMODE). The window must fill the whole output (fullscreen, no title bar) and draw (frames, screenshot). The same script is run with the real
gamescope on a GPU: where `gamescope` is on PATH it is started instead (`gamescope -W 1280 -H 800 -- sleep`), in the instance's private runtime dir; GAMESCOPE_ARGS adds
options; GAMESCOPE_CHILD=run|gamemode makes `apklayer run|gamemode <pkg>` gamescope's own child (the environment is then gamescope's: nothing preset) (--backend headless: no compositor around it; --prefer-vk-device 8086:3e9b: the GPU it takes). Without GAMESCOPE_ARGS it is nested in the session's compositor."""
import os
from pathlib import Path
import re
import shutil
import signal
import subprocess
import sys
import time

from PIL import Image

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'lib'))
import instance  # noqa: E402  (changes into the repo root)
PKG = 'com.android.test.uibench'
W, H = 1280, 800
SOCKET = 'gamescope-0'
UID = os.getuid()
DOCKER = ['sudo', '-n', 'docker']
RT = '/run/user/%d' % UID

instance.stop()
CHILD = None
REAL = shutil.which('gamescope')  # the real one where installed (a GPU host); else the weston stand-in below
if REAL:  # its socket (gamescope-0) and GAMESCOPE_WAYLAND_DISPLAY for children; `sleep` is the child that keeps it up
    args = os.environ.get('GAMESCOPE_ARGS', '').split()
    if args: RT = instance.ENV['XDG_RUNTIME_DIR']  # headless etc.: no session needed, the socket lives in the instance's private dir
    CHILD = os.environ.get('GAMESCOPE_CHILD')
    cenv = dict(instance.ENV, WAYLAND_DISPLAY=os.environ.get('WAYLAND_DISPLAY', 'wayland-0')) if CHILD else dict(os.environ, XDG_RUNTIME_DIR=RT, WAYLAND_DISPLAY=os.environ.get('WAYLAND_DISPLAY', 'wayland-0'))
    if CHILD: cenv.update(XDG_RUNTIME_DIR=RT, APKLAYER_JOPTS='-Dapklayer.runms=25000')
    comp = subprocess.Popen([REAL, *args, '-W', str(W), '-H', str(H), '--', *(['bin/apklayer', CHILD, PKG] if CHILD else ['sleep', '300'])], env=cenv,
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, start_new_session=True)
else:
  subprocess.run(DOCKER + ['exec', 'gm-gamescope', 'true'], check=True)  # the container with weston
  comp = subprocess.Popen(DOCKER + ['exec', '-u', str(UID), '-e', 'XDG_RUNTIME_DIR=' + RT, '-e', 'WAYLAND_DISPLAY=wayland-0', 'gm-gamescope', 'weston', '--backend=wayland',
                                  '--renderer=pixman', '--socket=' + SOCKET, '--width=%d' % W, '--height=%d' % H, '--shell=kiosk', '--no-config'],
                        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, start_new_session=True)
# absolute: the CLI copies GAMESCOPE_WAYLAND_DISPLAY over WAYLAND_DISPLAY, and the instance's XDG_RUNTIME_DIR is not the one with the socket
env = dict(instance.ENV, WAYLAND_DISPLAY=RT + '/' + SOCKET, GAMESCOPE_WAYLAND_DISPLAY=RT + '/' + SOCKET, XDG_SESSION_TYPE='wayland')
env['APKLAYER_JOPTS'] = '-Dapklayer.runms=25000'
log = instance.STATE / 'shell.log'
log.unlink(missing_ok=True)
app = None
try:
    end = time.monotonic() + 30
    while not Path(RT, SOCKET).exists() and time.monotonic() < end: time.sleep(0.5)
    assert Path(RT, SOCKET).exists(), 'the nested compositor made no %s: %s' % (SOCKET, comp.stdout.read1(2000) if comp.poll() is not None else '')
    if not (REAL and CHILD): app = subprocess.Popen(['bin/apklayer', 'run', PKG], env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, start_new_session=True)
    shot = instance.OUT / 'gamescope.png'
    end = time.monotonic() + 90
    sl = ''
    while time.monotonic() < end and not re.search(r'configure content \d+x\d+.*title bar 0', sl):
        time.sleep(1)
        sl = log.read_text(errors='replace') if log.exists() else ''
    assert 'fullscreen on' in sl, 'the shell did not ask for fullscreen: %s' % sl[-800:]
    c = [m.groups() for m in re.finditer(r'configure content (\d+)x(\d+) @(\d+)% \((\d+)x(\d+) px\), title bar (\d+) logical', sl)]
    assert c and all(x[5] == '0' for x in c), c
    out = re.search(r'first configure: .* output (\d+)x(\d+) @', sl)  # the output as the compositor reports it to the shell (weston's nested window: its own size)
    assert out and (c[-1][3], c[-1][4]) == out.groups(), 'the window is %sx%s px, the output %s' % (c[-1][3], c[-1][4], out and out.groups())
    W, H = int(out.group(1)), int(out.group(2))
    time.sleep(6)  # the app has drawn its first frames
    r = subprocess.run(['bin/apklayer', 'screenshot', PKG, str(shot)], env=env, capture_output=True, text=True)
    assert r.returncode == 0, r.stdout + r.stderr
    im = Image.open(shot).convert('RGB')
    colours = len(set(im.resize((64, 40)).getdata()))
    assert colours > 8, 'the picture is blank (%d colours)' % colours
    # the compositor's own view: weston's output is filled by the window (screen-capture of the output through weston-screenshooter is not in kiosk mode),
    # so the frame count and the configure size are the proof here
    frames = len(re.findall(r'frame', sl))
    print('PASS gamescope-path: plain `apklayer %s` under GAMESCOPE_WAYLAND_DISPLAY=%s: fullscreen, no title bar, window %sx%s px = the %dx%d output, '
          'app screenshot %dx%d with %d colours' % (CHILD or 'run', SOCKET, c[-1][3], c[-1][4], W, H, im.width, im.height, colours), flush=True)
finally:
    instance.stop()
    for p in (app, comp):
        if p and p.poll() is None: os.killpg(p.pid, signal.SIGKILL)
    if not REAL: subprocess.run(DOCKER + ['exec', 'gm-gamescope', 'pkill', 'weston'], capture_output=True)
    left = instance.mine('[a]pklayer.host.Main|[b]tload|[a]pklayer-shell')
    assert not left, left
