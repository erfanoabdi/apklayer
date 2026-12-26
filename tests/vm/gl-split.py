#!/usr/bin/env python3
"""gl-split: ANGLE with a long render pass submitted in pieces (patches/angle 0009) draws the same pictures as without, bit for bit (tests/hals/gl-split-test.c: depth,
stencil, blending, a clear in the middle, a query, transform feedback, two targets, multisampling), down to a piece a draw. No window, a few seconds of GPU.
  BUILD=<meson build dir> gl-split.py [<directory of the Linux ANGLE>]     PASS, FAIL or SKIP (no NVIDIA GPU, or an ANGLE without the patch)"""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
ROOT = Path(__file__).resolve().parents[2]
TEST = Path(os.environ.get('BUILD', ROOT / 'b')).resolve() / 'bridge/hals/graphics/gl-split-test'
angle = Path(sys.argv[1] if len(sys.argv) > 1 else ROOT / 'runtime/angle/host').resolve()
lib = angle / 'libGLESv2_angle.so'
if not TEST.exists(): sys.exit('FAIL no %s' % TEST)
nodes = [d for d in Path('/sys/class/drm').glob('renderD*') if (d / 'device/vendor').read_text().strip() == '0x10de']
if not nodes: print('SKIP no NVIDIA GPU'); sys.exit(0)
if not lib.exists() or b'ANGLE_SPLIT_RENDER_PASS_MS' not in lib.read_bytes(): print('SKIP the ANGLE in %s has no patch 0009' % angle); sys.exit(0)


def run(piece):
    with tempfile.TemporaryDirectory(prefix='gl-split-') as t:
        for want, have in ('libEGL.so.1', 'libEGL_angle.so'), ('libGLESv2.so.2', 'libGLESv2_angle.so'), ('libGLESv2_angle.so', 'libGLESv2_angle.so'): (Path(t) / want).symlink_to(angle / have)
        (Path(t) / 'icd.json').write_text('{"file_format_version": "1.0.0", "ICD": {"library_path": "libEGL_nvidia.so.0", "api_version": "1.4.300"}}')  # libGLX_nvidia needs an X display
        out = subprocess.run([TEST, '/dev/dri/' + nodes[0].name], capture_output=True, text=True, timeout=60, env={**{k: v for k, v in os.environ.items() if k not in ('DISPLAY', 'WAYLAND_DISPLAY')},
            'LD_LIBRARY_PATH': t, 'VK_DRIVER_FILES': t + '/icd.json', 'ANGLE_DEFAULT_PLATFORM': 'vulkan', 'ANGLE_SPLIT_RENDER_PASS_MS': piece}).stdout.splitlines()
        return [l for l in out if l.startswith('picture')], [int(l.split()[1]) for l in out if l.startswith('frames')]


want, plain = run('0')
if len(want) != 4 or any('error 0x0' not in l for l in want): sys.exit('FAIL without pieces: %s' % want)
bad = 0
for piece in '0.001', '0.05', '2':
    got, frames = run(piece)
    bad += got != want
    print('%s pieces of %s ms: %s, frames in 0.6 s %s (without: %s)' % ('ok  ' if got == want else 'FAIL', piece, 'the same pictures' if got == want else got, frames, plain))
print('FAIL' if bad else 'PASS')
sys.exit(bad > 0)
