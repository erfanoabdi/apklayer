"""scenes.py: synthetic overlays with an exact middle over the fgreal footage. Frame n of the game is footage frame 2n, the truth between is 2n+1; overlays sit at pos(n), pos(n+.5)."""
import numpy as np, math, os
from PIL import Image, ImageDraw, ImageFont, ImageFilter
W, H = 1280, 720
RAW = os.environ.get('FG_FOOTAGE', os.path.expanduser('~/apklayer-work/fgreal/raw')) + '/'  # <game>.ab.raw (7 frames), <game>.gt.raw (the 6 between), 1280x720 BGRA
BGS = ['CSGO', 'GTAV', 'WITCHER3', 'Fallout4', 'RUST', 'MINECRAFT']
BOLD = '/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf'
import os, glob
if not os.path.exists(BOLD): BOLD = sorted(glob.glob('/usr/share/fonts/truetype/noto/NotoSans-Bold.ttf'))[0]
def font(s): return ImageFont.truetype(BOLD, s)
_bg = {}
def footage(g):
    if g not in _bg:
        rd = lambda k, n: np.fromfile(RAW + f'{g}.{k}.raw', np.uint8).reshape(n, H, W, 4)[..., 2::-1].astype(np.float32)
        _bg[g] = rd('ab', 7), rd('gt', 6)
    return _bg[g]
SS = 4
def rgba(w, h, draw):  # a premultiplied-free RGBA patch drawn 4x and reduced
    im = Image.new('RGBA', (w * SS, h * SS), (0, 0, 0, 0)); draw(ImageDraw.Draw(im)); return im
def finish(im):
    a = np.asarray(im).astype(np.float32); al = a[..., 3:] / 255; p = np.dstack([a[..., :3] * al, al])
    h, w = p.shape[0] // SS, p.shape[1] // SS
    p = p.reshape(h, SS, w, SS, 4).mean((1, 3)); return p  # premultiplied
def place(p, x, y):  # the patch at a fractional position (bilinear, as a GPU draws a sprite)
    X, Y = math.floor(x), math.floor(y); fx, fy = x - X, y - Y
    if fx < 1e-3 and fy < 1e-3: return p, X, Y
    q = np.pad(p, ((1, 1), (1, 1), (0, 0))); q = q[:, 1:] * (1 - fx) + q[:, :-1] * fx; q = q[1:] * (1 - fy) + q[:-1] * fy; return q, X, Y
class Obj:  # patch(n) -> premultiplied patch, x, y (int); clip box
    def __init__(s, name, f, clip=None): s.name, s.f, s.clip, s.c = name, f, clip, {}
    def box(s, n):  # patch cut to the picture and the clip box, x0, y0
        if n not in s.c:
            p, x, y = s.f(n); p, x, y = place(p, x, y); x0, y0, x1, y1 = max(x, 0), max(y, 0), min(x + p.shape[1], W), min(y + p.shape[0], H)
            if s.clip: cx0, cy0, cx1, cy1 = s.clip; x0, y0, x1, y1 = max(x0, cx0), max(y0, cy0), min(x1, cx1), min(y1, cy1)
            s.c[n] = (p[y0 - y:y1 - y, x0 - x:x1 - x], x0, y0) if x1 > x0 and y1 > y0 else (np.zeros((1, 1, 4), np.float32), 0, 0)
        return s.c[n]
    def put(s, im, n, off=(0, 0)):  # im (its corner at off) with the object over it, in place
        p, x, y = s.box(n); x -= off[0]; y -= off[1]; r = im[y:y + p.shape[0], x:x + p.shape[1]]; r[:] = r * (1 - p[..., 3:]) + p[..., :3]; return im
    def full(s, n):
        p, x, y = s.f(n); x, y = int(round(x)), int(round(y)); o = np.zeros((H, W, 4), np.float32)
        x0, y0, x1, y1 = max(x, 0), max(y, 0), min(x + p.shape[1], W), min(y + p.shape[0], H)
        if s.clip: cx0, cy0, cx1, cy1 = s.clip; x0, y0, x1, y1 = max(x0, cx0), max(y0, cy0), min(x1, cx1), min(y1, cy1)
        if x1 > x0 and y1 > y0: o[y0:y1, x0:x1] = p[y0 - y:y1 - y, x0 - x:x1 - x]
        return o
def text_patch(s, size, col, outline=3):
    f = font(size * SS); l, t, r, b = f.getbbox(s, stroke_width=outline * SS)
    w, h = (r - l) // SS + 3, (b - t) // SS + 3
    return finish(rgba(w, h, lambda d: d.text((-l + SS, -t + SS), s, font=f, fill=col + (255,), stroke_width=outline * SS, stroke_fill=(0, 0, 0, 255))))
def jit(v, k): return v + math.copysign((0.37 + 0.61 * (abs(v) * k % 1)) if v else 0, v) if FRAC else v
FRAC = os.environ.get('INTPOS') is None
def linear(p, x, y, vx, vy):
    vx, vy = jit(vx, .37), jit(vy, .73)
    return lambda n: (p, x + vx * (n - 3), y + vy * (n - 3))
def numbers(rng):
    out = []
    for i, v in enumerate([6, 10, 16, 24, 36, 50]):
        col = [(255, 230, 60), (255, 255, 255), (255, 90, 40)][i % 3]
        p = text_patch(str(rng.integers(100, 9999)), int(rng.choice([28, 36, 44])), col)
        out.append(Obj(f'num{v}', linear(p, 120 + i * 185, 330 + 40 * (i % 2), int(rng.integers(-2, 3)) * 2, -v)))
    return out
def plates(rng):
    out = []
    for i, (vx, vy) in enumerate([(6, 0), (12, 4), (24, -4), (40, 8), (64, 0)]):
        name = ['Astra Lv.42', 'Guard', 'Bandit Chief', 'Merchant', 'Wolf Lv.7'][i]
        t = text_patch(name, 18, (255, 255, 255), 1); w = max(t.shape[1] + 12, 110); p = np.zeros((46, w, 4), np.float32); p[..., 3] = 0.45
        p[4:4 + t.shape[0], 6:6 + t.shape[1]] = t + p[4:4 + t.shape[0], 6:6 + t.shape[1]] * (1 - t[..., 3:])
        p[34:41, 6:w - 6] = (30, 30, 30, 1); p[34:41, 6:6 + int((w - 12) * rng.uniform(.4, .95))] = (60, 220, 70, 1)
        s = 1 if i % 2 else -1
        out.append(Obj(f'plate{vx}', linear(p, 560 + s * 100, 90 + i * 115, s * vx, vy)))
    return out
def markers(rng):
    out = []
    for i, v in enumerate([8, 16, 28, 44, 60]):
        def dr(d, i=i): d.polygon([(2 * SS, 2 * SS), (30 * SS, 2 * SS), (16 * SS, 28 * SS)], fill=[(255, 60, 60), (80, 200, 255), (255, 220, 40)][i % 3] + (255,), outline=(255, 255, 255, 255), width=2 * SS)
        p = finish(rgba(32, 30, dr)); s = -1 if i % 2 else 1
        out.append(Obj(f'mark{v}', linear(p, 600, 110 + i * 110, s * v, 2 * s)))
    return out
def slider(rng):  # a bar whose fill end moves, the frame fixed
    out = []
    for i, v in enumerate([6, 14, 30, 56]):
        x, y, w = 200, 100 + i * 150, 640; f0 = 330
        def f(n, v=v, i=i, w=w):
            p = np.zeros((22, w, 4), np.float32); p[:] = (20, 20, 20, 1); e = int(f0 + v * (n - 3) * (1 if i % 2 else -1)); p[3:19, 3:e] = [(230, 50, 40, 1), (60, 200, 80, 1), (60, 130, 240, 1), (240, 200, 60, 1)][i]; return p, x, y
        out.append(Obj(f'bar{v}', f))
    return out
WORDS = 'Iron Sword,Health Potion,Leather Boots,Old Map,Silver Ring,Torch,Dragon Scale,Bread,Ancient Key,Rope 10m,Wolf Pelt,Mana Elixir,Bronze Shield,Lockpick,Fur Coat,Blue Gem'.split(',')
def lists(rng, same=False):
    out = []
    for i, v in enumerate([8, 20, 36, 72]):
        w, h, rh = 250, 440, 44; N = 40; p = np.zeros((N * rh, w, 4), np.float32); p[:] = (32, 36, 48, 1)
        for k in range(N):
            y = k * rh; p[y + 2:y + rh - 2, 4:w - 4] = (52, 58, 76, 1); p[y + 8:y + 36, 10:38] = (200, 160, 60, 1) if same else tuple(rng.integers(60, 240, 3)) + (1,)
            t = text_patch('Item slot' if same else WORDS[int(rng.integers(16))], 17, (235, 235, 235), 0); q = p[y + 11:y + 11 + t.shape[0], 48:48 + t.shape[1]]; q[:] = t + q * (1 - t[..., 3:])
        x = 60 + i * 300; out.append(Obj(f'list{v}', linear(p, x, 140 - 600, 0, -v), (x, 140, x + w, 140 + h)))
    return out
def posts(rng):  # a fence / a grid of bars moving as one: repeating, period 24..40
    out = []
    for i, (v, per) in enumerate([(10, 24), (18, 24), (30, 40), (52, 32)]):
        w = 420; p = np.zeros((130, w, 4), np.float32); 
        for x in range(0, w - 6, per): p[:, x:x + 6] = (190, 170, 130, 1)
        p[20:27] = p[95:102] = (150, 130, 100, 1); s = -1 if i % 2 else 1
        out.append(Obj(f'post{v}/{per}', linear(p, 430, 30 + i * 165, s * v, 0)))
    return out
def seg(a, L, wd, col):  # a line patch round its centre
    q = int(L / 2 + wd + 3); 
    def dr(d): dx, dy = math.cos(a) * L / 2 * SS, math.sin(a) * L / 2 * SS; c = q * SS; d.line([(c - dx, c - dy), (c + dx, c + dy)], fill=col + (255,), width=int(wd * SS))
    return finish(rgba(2 * q, 2 * q, dr)), q
def swords(rng):  # swinging and travelling blades
    out = []
    for i, (om, v, wd) in enumerate([(0.10, 10, 5), (0.22, 16, 5), (0.4, 24, 6), (0.1, 40, 4)]):
        c = (180 + i * 300, 200 + (i % 2) * 260); a0 = rng.uniform(0, 3.14); L = 170
        def f(n, om=om, v=v, wd=wd, c=c, a0=a0):
            a = a0 + om * (n - 3); p, q = seg(a, L, wd, (225, 230, 240)); return p, c[0] + v * (n - 3) - q, c[1] - q
        out.append(Obj(f'sword{om}/{v}', f))
    return out
def blades(rng):  # a tapered sword with a guard and a grip, or an axe, swung round the hand
    out = []
    for i, (om, L) in enumerate([(0.15, 150), (0.3, 130), (0.4, 170), (0.5, 110)]):
        c = (190 + i * 300, 230 + (i % 2) * 260); a0 = rng.uniform(0, 6.28); s = 1 if i % 2 else -1; q = L + 8
        def f(n, om=om, L=L, c=c, a0=a0, s=s, q=q, i=i):
            a = a0 + s * om * (n - 3); u, v = math.cos(a), math.sin(a); P = lambda l, w: ((q + l * u - w * v) * SS, (q + l * v + w * u) * SS)
            def dr(d):
                d.polygon([P(0, -3), P(0, 3), P(26, 3), P(26, -3)], fill=(90, 55, 30, 255)); d.polygon([P(24, -13), P(24, 13), P(30, 13), P(30, -13)], fill=(200, 160, 60, 255))
                if i == 3: d.polygon([P(30, -2), P(30, 2), P(L, 2), P(L, -2)], fill=(120, 80, 50, 255)); d.polygon([P(L - 30, 2), P(L - 38, 26), P(L + 2, 26), P(L - 4, 2)], fill=(170, 175, 185, 255))
                else: d.polygon([P(30, -5), P(L - 14, -3), P(L, 0), P(30, 0)], fill=(230, 235, 245, 255)); d.polygon([P(30, 5), P(L - 14, 3), P(L, 0), P(30, 0)], fill=(140, 150, 170, 255))
            return finish(rgba(2 * q, 2 * q, dr)), c[0] + 6 * s * (n - 3) - q, c[1] - q
        out.append(Obj(f'blade{om}', f))
    return out
def wires(rng):
    out = []
    for i, (v, wd) in enumerate([(8, 1.5), (16, 2), (30, 2), (50, 3)]):
        a = [0.2, 1.2, 1.5, 0.9][i]; p, q = seg(a, 330, wd, [(20, 20, 20), (240, 240, 240)][i % 2]); 
        c = [(300, 170), (520, 430), (820, 260), (1000, 460)][i]; out.append(Obj(f'wire{v}', linear(p, c[0] - q, c[1] - q, -v * math.sin(a) // 2 * 2, v * math.cos(a) // 2 * 2)))
    return out
def shots(rng):
    out = []
    for i, (v, L, wd) in enumerate([(24, 14, 5), (44, 24, 4), (70, 34, 4), (100, 44, 4), (60, 8, 8)]):
        a = rng.uniform(-.5, .5); p, q = seg(a, L, wd, [(255, 240, 150), (255, 120, 40)][i % 2]); s = 1 if i % 2 else -1
        out.append(Obj(f'shot{v}', linear(p, 640 - q, 100 + i * 125 - q, s * int(v * math.cos(a) / 2) * 2, s * int(v * math.sin(a) / 2) * 2)))
    return out
SC = {'numbers': numbers, 'plates': plates, 'markers': markers, 'slider': slider, 'lists': lists, 'lists-same': lambda r: lists(r, True), 'posts': posts, 'swords': swords, 'blades': blades, 'wires': wires, 'shots': shots}
GROUP = {'numbers': 1, 'plates': 1, 'markers': 1, 'slider': 1, 'lists': 1, 'lists-same': 'R', 'posts': 'R', 'swords': 3, 'blades': 3, 'wires': 3, 'shots': 3}
def over(bg, o): return bg * (1 - o[..., 3:]) + o[..., :3]
def build(scene, g, seed=0):
    rng = np.random.default_rng(1000 * seed + BGS.index(g)); ab, gt = footage(g); objs = SC[scene](rng)
    A = []
    for n in range(len(ab)):
        im = ab[n].copy()
        for o in objs: o.put(im, n)
        A.append(im)
    return objs, np.stack(A), gt
def dialog(rng, g, opens=True, menu=False, fast=False):
    """a panel 300-460 x 150-230 that is there from frame 3 on (or until it); menu: 35 to 70 % of the picture; fast: every other frame, so twice the motion"""
    ab, gt = footage(g)
    if fast: ab, gt = ab[::2], ab[1::2]
    w, h = (int(rng.integers(800, 1100)), int(rng.integers(410, 580))) if menu else (int(rng.integers(300, 460)), int(rng.integers(150, 230))); x, y = int(rng.integers(80, W - w - 80)), int(rng.integers(60, H - h - 60))
    p = np.zeros((H, W, 4), np.float32); light = rng.random() < .5
    q = p[y:y + h, x:x + w]; al = 1 if rng.random() < .6 else .85; q[:] = [c * al for c in ((225, 225, 230) if light else (28, 32, 44))] + [al]
    q[:2] = q[-2:] = (120, 130, 160, 1); q[:, :2] = q[:, -2:] = (120, 130, 160, 1); c = (20, 20, 20) if light else (235, 235, 235)
    def put(t, X, Y): r = q[Y:Y + t.shape[0], X:X + t.shape[1]]; t = t[:r.shape[0], :r.shape[1]]; r[:] = t + r * (1 - t[..., 3:])
    put(text_patch('Leave the area?', 24, c, 0), 20, 18); put(text_patch('Unsaved progress is lost.', 15, c, 0), 20, 60)
    for X in (20, w - 120): q[h - 48:h - 14, X:X + 100] = (70, 120, 220, 1); put(text_patch('Yes' if X == 20 else 'No', 17, (255, 255, 255), 0), X + 32, h - 40)
    A = np.stack([over(ab[n], p) if (n >= 3) == opens else ab[n] for n in range(len(ab))])
    return A, gt, p, (x, y, w, h)
TURNS = [(-250, -150), (-200, -150), (-300, -100), (-250, 0), (250, 150), (-350, -200), (630, 0), (500, 0), (400, 0), (560, 60), (-630, 0), (600, -100)]
def turn(g, d):
    """a fast turn: the footage twice as large, the picture d pixels further along in frames 2 and 3 (a flick of the camera); pictures 1 and 3 half way. With these TURNS a rule that took any large
    change for a menu showed b whole in 7 of the 144 (error 10 -> 30: Fallout4, GTAV, MINECRAFT)"""
    ab, gt = footage(g); big = lambda f: np.asarray(Image.fromarray(np.clip(f, 0, 255).astype(np.uint8)).resize((2 * W, 2 * H), Image.BICUBIC)).astype(np.float32)
    cut = lambda f, x, y: big(f)[360 + y:360 + y + H, 640 + x:640 + x + W]
    return np.stack([cut(ab[n], *(d if n in (2, 3) else (0, 0))) for n in range(5)]), {k: cut(gt[k], d[0] // 2, d[1] // 2) for k in (1, 3)}
