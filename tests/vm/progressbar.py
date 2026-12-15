#!/usr/bin/env python3
"""A software-drawn indeterminate ProgressBar (hello.redraw, surface=views, ViewRootImpl.drawSoftware) draws its spinner and keeps turning:
the screenshot's top middle is not the plain background, and differs between two screenshots."""
import os
from pathlib import Path
import signal
import struct
import subprocess
import sys
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'lib'))
import instance  # noqa: E402  (changes into the repo root)
PKG = 'hello.redraw'
ENV = dict(instance.ENV, APKLAYER_DISPLAY_WIDTH='480', APKLAYER_DISPLAY_HEIGHT='600', APKLAYER_JOPTS='-Dhello.redraw.surface=views -Dapklayer.runms=60000')


def corner(png, size=24):
    """The 2*size-wide strip around the middle of the top size rows of an 8-bit RGB/RGBA PNG, as bytes."""
    data, pos, idat = png.read_bytes(), 8, b''
    while pos < len(data):
        n, kind = struct.unpack('>I4s', data[pos:pos + 8])
        if kind == b'IHDR': w, h, depth, ctype, _, _, interlace = struct.unpack('>IIBBBBB', data[pos + 8:pos + 21])
        if kind == b'IDAT': idat += data[pos + 8:pos + 8 + n]
        pos += 12 + n
    assert depth == 8 and ctype in (2, 6) and not interlace, 'PNG format %d/%d' % (depth, ctype)
    bpp, raw, rows, prev = 3 if ctype == 2 else 4, zlib.decompress(idat), [], bytearray(w * (3 if ctype == 2 else 4))
    stride = w * bpp
    for y in range(min(120, h)):
        f, line = raw[y * (stride + 1)], bytearray(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
        for i in range(stride):
            a, b, c = (line[i - bpp] if i >= bpp else 0), prev[i], (prev[i - bpp] if i >= bpp else 0)
            if f == 1: line[i] = (line[i] + a) & 255
            elif f == 2: line[i] = (line[i] + b) & 255
            elif f == 3: line[i] = (line[i] + (a + b) // 2) & 255
            elif f == 4:
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                line[i] = (line[i] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        rows.append(bytes(line[(w // 2 - size) * bpp:(w // 2 + size) * bpp])); prev = line
    return b''.join(rows)


applog = Path(instance.ENV.get('TMPDIR', '/tmp')) / ('progressbar-%d.log' % os.getpid())
app = subprocess.Popen(['bin/apklayer', 'run', PKG], env=ENV, stdout=applog.open('w'), stderr=subprocess.DEVNULL, start_new_session=True)
try:
    r = subprocess.run(['bin/apklayer', 'ui', 'wait', PKG, 'timeout=90000'], env=ENV, capture_output=True, text=True, timeout=120)
    assert r.returncode == 0, 'no window: %s' % r.stderr
    shots = []
    for i in range(4):
        subprocess.run(['bin/apklayer', 'ui', 'wait', PKG, 'timeout=300', 'text=never shown'], env=ENV, capture_output=True, timeout=60)  # a delay between shots
        png = Path(instance.ENV.get('TMPDIR', '/tmp')) / ('progressbar-%d.png' % os.getpid())
        r = subprocess.run(['bin/apklayer', 'screenshot', PKG, str(png)], env=ENV, capture_output=True, text=True, timeout=60)
        assert r.returncode == 0, 'screenshot: %s' % r.stderr
        shots.append(corner(png)); png.unlink()
    print('distinct pixel values per shot: %s, shots differ: %s' % ([len(set(s)) for s in shots], len(set(shots))), flush=True)
    print(''.join(l for l in applog.read_text().splitlines(True) if 'progressbar' in l), end='', flush=True)
    assert all(len(set(s)) > 4 for s in shots), 'the corner is plain: the ProgressBar drew nothing'
    assert len(set(shots)) > 1, 'the ProgressBar does not turn'
    print('PASS the software-drawn ProgressBar draws and turns', flush=True)
finally:
    subprocess.run(['bin/apklayer', 'stop', PKG], env=ENV, capture_output=True)
    instance.stop()
    if app.poll() is None: os.killpg(app.pid, signal.SIGKILL)
