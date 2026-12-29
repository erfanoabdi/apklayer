#!/usr/bin/env python3
"""fg-cuts.py <sharpen-test>: frame generation over a cut. Pairs of blotched pictures that do not belong together (another scene, a picture gone white or black, a dialogue over a
third of it) must come out as the newer frame, whole; a camera turn (150 of 1280 pixels) and a brightness step must not. With ZeroFG and our motion pass (the
default on a dedicated GPU), ZeroFG alone, our motion pass alone and Feather; an engine that does not run here falls back to our motion pass. SHARPEN_MODIFIER as in shimmer.py."""
import os, subprocess, sys, tempfile
import numpy as np
from PIL import Image

W, H = 1280, 720


def scene(seed, w=W + 200):
    rng, a = np.random.default_rng(seed), 0
    for cell, amp in ((160, 90), (40, 70), (10, 50)):
        n = rng.random((H // cell + 1, w // cell + 1, 3)) * amp
        a = a + np.stack([np.asarray(Image.fromarray(n[..., c].astype(np.float32)).resize((w, H), Image.BICUBIC)) for c in range(3)], 2)
    return np.clip(a, 0, 255)


a, b = scene(1), scene(2)
menu = a[:, :W].copy()
menu[140:580, 280:1000] = 20
menu[200:230, 340:900] = menu[300:320, 340:940] = 230
cases = [('another scene', a[:, :W], b[:, :W], True), ('to white', a[:, :W], np.full((H, W, 3), 255), True), ('from black', np.zeros((H, W, 3)), a[:, :W], True),
         ('a dialogue opens', a[:, :W], menu, True), ('a camera turn', a[:, :W], a[:, 150:150 + W], False), ('a brightness step', a[:, :W], a[:, 4:4 + W] * 0.7, False)]
bad = 0
for name, env in (('default', {}), ('ZeroFG alone', {'APKLAYER_FRAMEGEN_HYBRID': '0'}), ('our motion pass', {'APKLAYER_FRAMEGEN_ENGINE': 'apklayer'}), ('Feather', {'APKLAYER_FRAMEGEN_ENGINE': 'feather'})):
    for what, x, y, cut in cases:
        with tempfile.TemporaryDirectory(prefix='apklayer-cuts-') as tmp:
            ri, ro = tmp + '/in.raw', tmp + '/out.raw'
            np.dstack([np.concatenate([x, y]), np.full((2 * H, W), 255)]).astype(np.uint8).tofile(ri)
            args = [sys.argv[1], ri, str(W), str(H), ro, str(W), str(H), '0.5'] + ([os.environ['SHARPEN_MODIFIER']] if os.environ.get('SHARPEN_MODIFIER') else [])
            p = subprocess.run(args, env={**os.environ, **env, 'SHARPEN_SEQ': '2', 'SHARPEN_FG_SEQ': '0.5'}, capture_output=True, text=True)
            if p.returncode:
                sys.exit(f'{name}, {what}: exit {p.returncode}: {p.stderr[-400:]}')
            o = np.fromfile(ro, np.uint8).reshape(-1, H, W, 4)[0, ..., :3].astype(float)
        off = float(np.abs(o - y.astype(np.uint8)).mean())
        ok = (off < 0.6) == cut
        bad += not ok
        print(f'{"ok  " if ok else "FAIL"} {name}: {what}: {off:.2f} levels from the newer frame ({"it" if cut else "not it"} expected)')
sys.exit(1 if bad else 0)
