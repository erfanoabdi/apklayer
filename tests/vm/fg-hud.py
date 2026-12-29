#!/usr/bin/env python3
"""fg-hud.py <sharpen-test> [feather]: a fixed HUD (crosshairs, rings) over a panning world, with ZeroFG alone as on an integrated GPU (feather: with Feather): the HUD's pixels must come out whole, and
the picture beside it without copies of it. The truth is known: the world half a step on, the HUD where it is. SHARPEN_MODIFIER as in shimmer.py."""
import os, subprocess, sys, tempfile
import numpy as np
from PIL import Image, ImageDraw

W, H, V, N = 1280, 720, 24, 7
rng, w = np.random.default_rng(5), 0
for cell, amp in ((160, 80), (40, 60), (12, 60), (4, 40)):
    n = rng.random((H // cell + 2, (W + V * N) // cell + 2, 3)) * amp
    w = w + np.stack([np.asarray(Image.fromarray(n[..., c].astype(np.float32)).resize((W + V * N, H), Image.BICUBIC)) for c in range(3)], 2)
hud = Image.new('RGB', (W, H))
d = ImageDraw.Draw(hud)
for x, y in ((640, 360), (300, 360), (980, 200)):
    for a, b, c, e in ((-22, 0, -6, 0), (6, 0, 22, 0), (0, -22, 0, -6), (0, 6, 0, 22)):
        d.line((x + a, y + b, x + c, y + e), (0, 255, 0), 2)
    d.ellipse((x - 40, y - 40, x + 40, y + 40), outline=(255, 255, 255), width=2)
hud = np.asarray(hud)
on = hud.any(2)
near = np.zeros_like(on)
for x, y in ((640, 360), (300, 360), (980, 200)):
    near[y - 80:y + 80, x - 80:x + 80] = True
near &= ~on


def frame(x):
    return np.where(on[..., None], hud, np.clip(w[:, x:x + W], 0, 255)).astype(np.uint8)


bad = 0
with tempfile.TemporaryDirectory(prefix='apklayer-hud-') as tmp:
    ri, ro = tmp + '/in.raw', tmp + '/out.raw'
    np.dstack([np.concatenate([frame(i * V) for i in range(N)]), np.full((N * H, W), 255, np.uint8)]).tofile(ri)
    args = [sys.argv[1], ri, str(W), str(H), ro, str(W), str(H), '0.5'] + ([os.environ['SHARPEN_MODIFIER']] if os.environ.get('SHARPEN_MODIFIER') else [])
    light = {'APKLAYER_FRAMEGEN_HYBRID': '0', 'APKLAYER_FRAMEGEN_ZFG_LIGHT': '1', 'APKLAYER_FRAMEGEN_ZFG_HALO': '0', 'APKLAYER_FRAMEGEN_ZFG_WAIT': '1'}
    feather = 'feather' in sys.argv[2:]
    if feather:
        light = {'APKLAYER_FRAMEGEN_ENGINE': 'feather'}
    p = subprocess.run(args, env={**os.environ, **light, 'SHARPEN_SEQ': str(N), 'SHARPEN_FG_SEQ': '0.5', 'SHARPEN_FG_WARM': '7'}, capture_output=True, text=True)
    if p.returncode:
        sys.exit(f'exit {p.returncode}: {p.stderr[-400:]}')
    if ('Feather' if feather else 'ZeroFG') not in p.stderr:
        sys.exit('the engine does not run here: nothing tested')
    o = np.fromfile(ro, np.uint8).reshape(-1, H, W, 4)[..., :3].astype(int)
off = np.array([np.abs(o[i] - frame(i * V + V // 2)).mean(2) > 24 for i in range(N - 1)])
for what, m, most in (('on the HUD', on, 1.0), ('beside it', near, 3.0)):
    r = 100 * off[:, m].mean()
    bad += r > most
    print(f'{"ok  " if r <= most else "FAIL"} {what}: {r:.2f} % of the pixels wrong (at most {most})')
sys.exit(1 if bad else 0)
