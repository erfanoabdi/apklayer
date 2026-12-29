"""run.py <sharpen-test> [-e default|zfg|light|full|feather] [-s scene,..] [-g background,..] [-t 0.5] [--seed N] [-k picture dir] [-v]: generated pictures of small moving
things (scenes.py: damage numbers, plates, markers, a bar, lists, posts, swords, blades, wires, shots, a dialogue, a large menu, also in fast motion, a fast turn of the camera) over real footage, against the exact picture between. Per scene
round the objects: mae, bad (% of pixels over 24 levels), double (% of a second copy), gone (% missing); a dialogue or menu: torn (% of its smaller part); -v: also each one, and the error of the newer frame shown whole. Lower is better."""
import sys, os, subprocess, numpy as np, argparse, tempfile
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from scenes import *
ap = argparse.ArgumentParser(); ap.add_argument('bin'); ap.add_argument('-e', default='default'); ap.add_argument('-s', default=''); ap.add_argument('-g', default=''); ap.add_argument('-k'); ap.add_argument('-v', action='store_true'); ap.add_argument('-t', type=float, default=.5); ap.add_argument('--seed', type=int, default=0); a = ap.parse_args()
ENV = {'default': {}, 'zfg': {'APKLAYER_FRAMEGEN_HYBRID': '0'}, 'light': {'APKLAYER_FRAMEGEN_HYBRID': '1'}, 'full': {'APKLAYER_FRAMEGEN_ENGINE': 'apklayer'}, 'feather': {'APKLAYER_FRAMEGEN_ENGINE': 'feather'}}[a.e]
def run(A, n=6):
    with tempfile.TemporaryDirectory(prefix='mv-') as t:
        x = np.full((len(A), H, W, 4), 255, np.uint8); x[..., :3] = np.clip(A[..., ::-1] + .5, 0, 255).astype(np.uint8); x.tofile(t + '/i')
        for k in range(4):
            p = subprocess.run([a.bin, t + '/i', str(W), str(H), t + '/o', str(W), str(H), str(a.t), '300000000e08014'], env={**os.environ, 'APKLAYER_FRAMEGEN_ENGINE': 'reallyzero', **ENV, 'SHARPEN_SEQ': str(len(A)), 'SHARPEN_FG_SEQ': str(a.t)}, capture_output=True, text=True)
            if p.returncode: sys.exit(p.stderr[-500:])
            o = np.fromfile(t + '/o', np.uint8).reshape(-1, H, W, 4)[:len(A) - 1, ..., 2::-1].astype(np.float32)
            if o.mean((1, 2, 3)).min() > 3: break
        return o
def presence(o, bg, I):  # least squares of o - bg on the object's three places
    X = np.stack([(i - bg).ravel() for i in I], 1).astype(np.float64); y = (o - bg).ravel().astype(np.float64); G = X.T @ X; G += np.eye(3) * (np.trace(G) * 1e-3 + 1e-9)
    return np.clip(np.linalg.solve(G, X.T @ y), 0, 1.2)
if a.t != .5:  # a 15 fps game: footage frames 0, 4, 8, 12, the truth between at t
    import scenes; f0 = scenes.footage
    def footage(g):
        ab, gt = f0(g); q = np.zeros((13, H, W, 3), np.float32); q[::2] = ab; q[1::2] = gt; return q[::4], q[int(4 * a.t + .5)::4]
    scenes.footage = footage
names = a.s.split(',') if a.s else list(SC) + ['dialog', 'dialog-close', 'menu', 'menu-close', 'menu-fast', 'menu-close-fast', 'turn']; bgs = a.g.split(',') if a.g else BGS; tot = {}
for sc in names:
    R = []; per = {}
    for g in bgs:
        if sc == 'turn':  # mae and bad of the whole picture
            for d in TURNS:
                A, gt = turn(g, d); O = run(A)
                for k in gt: e = np.abs(O[k] - gt[k]).mean(2); R.append([e.mean(), 100 * (e > 24).mean(), 0, 0]); per.setdefault(g, []).append(R[-1]); a.v and print(f"  turn {g} {d} {k}: mae {e.mean():.1f} b whole {np.abs(A[k + 1] - gt[k]).mean():.1f}", flush=True)
            continue
        if sc.startswith(('dialog', 'menu')):
            for sd in range(3):
                rng = np.random.default_rng(100 * a.seed + 10 * sd + BGS.index(g)); A, gt, p, (x, y, w, h) = dialog(rng, g, 'close' not in sc, 'menu' in sc, 'fast' in sc); O = run(A); o = O[2]
                m = 6; s = np.s_[max(y - m, 0):y + h + m, max(x - m, 0):x + w + m]; d1, d0 = over(gt[2], p)[s], gt[2][s]; o = o[s]
                e1, e0 = np.abs(o - d1).mean(2), np.abs(o - d0).mean(2); on = (e1 < e0).mean()  # share of the panel shown
                R.append([min(e1.mean(), e0.mean()), 100 * min((e1 > 24).mean(), (e0 > 24).mean()), 100 * min(on, 1 - on), 0]); per.setdefault(g, []).append(R[-1])
                if a.v: print(f"  {sc} {g} {sd}: mae {R[-1][0]:.1f} torn {R[-1][2]:.1f} b whole {min(np.abs(A[3][s] - d1).mean(), np.abs(A[3][s] - d0).mean()):.1f}", flush=True)
                if a.k: Image.fromarray(np.concatenate([np.clip(q, 0, 255).astype(np.uint8) for q in (A[2][s], o, A[3][s])], 1)).save(f'{a.k}/{sc}-{g}-{sd}-{a.e}.png')
            continue
        objs, A, gt = build(sc, g, a.seed); O = run(A)
        for k in (range(1, 5) if a.t == .5 else (1, 2)):
            mid = gt[k].copy()
            for ob in objs: ob.put(mid, k + a.t)
            for ob in objs:
                bx = [ob.box(q) for q in (k, k + a.t, k + 1)]
                x0, y0 = max(min(b[1] for b in bx) - 4, 0), max(min(b[2] for b in bx) - 4, 0); x1, y1 = min(max(b[1] + b[0].shape[1] for b in bx) + 4, W), min(max(b[2] + b[0].shape[0] for b in bx) + 4, H); s = np.s_[y0:y1, x0:x1]
                bg = gt[k][s]; u = np.zeros(bg.shape[:2], bool)
                for p, x, y in bx: u[y - y0:y - y0 + p.shape[0], x - x0:x - x0 + p.shape[1]] |= p[..., 3] > .05
                if sc.startswith('list'): bg = np.full_like(bg, 0); bg[:] = (52, 58, 76)
                I = [ob.put(bg.copy(), q, (x0, y0)) for q in (k, k + a.t, k + 1)]; o = O[k][s]; e = np.abs(o - mid[s]).mean(2); z = np.asarray(Image.fromarray(u).filter(ImageFilter.MaxFilter(9)))  # round the object only
                if sc == 'slider': z = z & np.asarray(Image.fromarray(np.abs(I[0] - I[2]).sum(2) > 0).filter(ImageFilter.MaxFilter(9))); r = [e[z].mean(), 100 * (e[z] > 24).mean(), 0, 0]
                else:
                    P = np.sort(presence(o, bg, I))[::-1]; r = [e[z].mean(), 100 * (e[z] > 24).mean(), 100 * min(P[1], 1), 100 * max(1 - P[0], 0)]
                R.append(r); per.setdefault(ob.name, []).append(r)
        if a.k:
            k = 2; mid = gt[k].copy()
            for ob in objs: ob.put(mid, k + a.t)
            Image.fromarray(np.concatenate([np.clip(q, 0, 255).astype(np.uint8) for q in (np.concatenate([A[k], mid], 1), np.concatenate([O[k], A[k + 1]], 1))])).save(f'{a.k}/{sc}-{g}-{a.e}.png')
    m = np.mean(R, 0); tot[sc] = m
    print(f'{sc:13s} mae {m[0]:6.2f} bad {m[1]:5.1f} {"torn" if sc.startswith(("dialog", "menu")) else "double"} {m[2]:5.1f} gone {m[3]:5.1f}' + (('   ' + '  '.join(f'{k} {np.mean(v, 0)[0]:.1f}/{np.mean(v, 0)[1]:.0f}/{np.mean(v, 0)[2]:.0f}/{np.mean(v, 0)[3]:.0f}' for k, v in per.items())) if a.v else ''), flush=True)
