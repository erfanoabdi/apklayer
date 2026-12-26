#!/usr/bin/env python3
"""fg-hud-through.py <sharpen-test>: a half see-through HUD (crosses, bars, digits' strokes) that stays over a panning world, with ZeroFG alone as on an integrated GPU
(fg-hud.py has the opaque one). The truth is known: the world half a step on, the HUD where it is. Plain Python, no numpy. SHARPEN_MODIFIER as in shimmer.py."""
import os, random, subprocess, sys, tempfile

W, H, V, N = 1280, 720, 24, 7
WIDE = W + V * N
rng = random.Random(5)
rows = [bytearray(WIDE * 4) for _ in range(H)]
layers = []
for cell, amp in ((160, 80), (40, 60), (12, 60), (4, 40)):  # value noise: the lattice stretched along x once, then blended along y
    lat = []
    for _ in range(H // cell + 2):
        k = [[rng.random() * amp for _ in range(3)] for _ in range(WIDE // cell + 2)]
        lat.append([a * (1 - f) + b * f for x in range(WIDE) for f in ((x % cell) / cell,) for a, b in zip(k[x // cell], k[x // cell + 1])])
    layers.append((cell, lat))
for y in range(H):
    s = [0.0] * (WIDE * 3)
    for cell, lat in layers:
        g = y % cell / cell
        s = [p + a * (1 - g) + b * g for p, a, b in zip(s, lat[y // cell], lat[y // cell + 1])]
    for c in range(3):
        rows[y][c::4] = bytes(min(int(v), 255) for v in s[c::3])
    rows[y][3::4] = b'\xff' * WIDE
hud = {}


def box(x, y, w, h, col):
    for j in range(y, y + h):
        for i in range(x, x + w):
            hud[i, j] = col


for x, y in ((640, 360), (300, 360), (980, 200)):  # B, G, R
    for a, b, w, h in ((-22, -1, 16, 2), (6, -1, 16, 2), (-1, -22, 2, 16), (-1, 6, 2, 16)):
        box(x + a, y + b, w, h, (0, 255, 0))
for x, y in ((40, 40), (900, 60), (480, 600)):
    box(x, y + 30, 180, 8, (50, 60, 220))
    for i in range(14):  # strokes of small text
        box(x + 13 * i, y, 2, 16, (255, 255, 255))
        box(x + 13 * i + 2, y + (0, 7, 14)[i % 3], 6, 2, (255, 255, 255))


def frame(x):
    f = bytearray().join(r[x * 4:(x + W) * 4] for r in rows)
    for (i, j), col in hud.items():
        o = (j * W + i) * 4
        for c in range(3):
            f[o + c] = (f[o + c] + col[c] + 1) // 2
    return f


with tempfile.TemporaryDirectory(prefix='apklayer-hud-') as tmp:
    ri, ro = tmp + '/in.raw', tmp + '/out.raw'
    with open(ri, 'wb') as f:
        for i in range(N):
            f.write(frame(i * V))
    args = [sys.argv[1], ri, str(W), str(H), ro, str(W), str(H), '0.5'] + ([os.environ['SHARPEN_MODIFIER']] if os.environ.get('SHARPEN_MODIFIER') else [])
    light = {'APKLAYER_FRAMEGEN_HYBRID': '0', 'APKLAYER_FRAMEGEN_ZFG_LIGHT': '1', 'APKLAYER_FRAMEGEN_ZFG_HALO': '0', 'APKLAYER_FRAMEGEN_ZFG_WAIT': '1'}
    p = subprocess.run(args, env={**os.environ, **light, 'SHARPEN_SEQ': str(N), 'SHARPEN_FG_SEQ': '0.5', 'SHARPEN_FG_WARM': '28'}, capture_output=True, text=True)
    if p.returncode:
        sys.exit(f'exit {p.returncode}: {p.stderr[-400:]}')
    if 'ZeroFG' not in p.stderr:
        sys.exit('ZeroFG does not run here: nothing tested')
    out = open(ro, 'rb').read()
off = total = 0
for i in range(N - 1):
    t = frame(i * V + V // 2)
    for x, y in hud:
        o = (y * W + x) * 4
        off += sum(abs(out[i * W * H * 4 + o + c] - t[o + c]) for c in range(3)) > 72
        total += 1
r, most = 100 * off / total, 12.0  # 21.2 without the see-through part of the HUD hold (df_final.comp hud_share), 9.4 with it
print(f'{"ok  " if r <= most else "FAIL"} a see-through HUD: {r:.2f} % of its pixels wrong (at most {most})')
sys.exit(r > most)
