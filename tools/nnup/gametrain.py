#!/usr/bin/env python3
"""gametrain.py train OUT.pt STEPS [--from student.bin]   |   gametrain.py eval A.bin [B.bin ...]
Fine-tunes the neural upscaler's student (bridge/native/nn/student.bin) on real game frames: PNGs in $NNUP_GAMES (default ~/apklayer-work/fgreal/png,
1920x1080 frames of six PC games, NAME_frame.png), the game $NNUP_HOLDOUT (default WITCHER3) held out for eval. A crop is the ground truth; the input is the
same crop at a render scale 0.3..0.8, point sampled with a random sub-pixel phase (a game really rendering at that size: aliased) or area filtered (an
antialiased renderer); 15 % of the batches are gamegen's synthetic aliased frames and $NNUP_UI (default 0.3) are synthetic UI pictures (uipics: text in
several fonts and sizes, thin lines, boxes; not the font or text of tests/vm/sharpen.py), mostly area filtered (text a game draws at its render scale). The net (mixtrain.CStudent, the shipped clamp on) gives 2x, resampled
to the crop's size inside the loss (as the shader's final pass does). eval: PSNR of bilinear and each .bin on the held-out game at scales 0.3..0.75."""
import sys, os, glob, random, struct, torch, torch.nn.functional as F, numpy as np
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from PIL import Image
from mixtrain import CStudent
import gamegen

GAMES = os.path.expanduser(os.environ.get('NNUP_GAMES', '~/apklayer-work/fgreal/png'))
HOLD = os.environ.get('NNUP_HOLDOUT', 'WITCHER3')
dev = 'cuda'

def load_bin(path):  # the inverse of export_student.py
    raw = open(path, 'rb').read(); magic, n = struct.unpack_from('<2I', raw)
    assert magic == 0x3153534e, 'not a student file'
    io = struct.unpack_from('<%dI' % (2 * n), raw, 8); f = np.frombuffer(raw, '<f4', offset=8 + 8 * n); p = 0; ch = []; sd = {}
    for l in range(n):
        i4, o4 = io[2 * l], io[2 * l + 1]; cnt = o4 * 9 * i4 * 16
        m = f[p:p + cnt].reshape(o4, 3, 3, i4, 4, 4).transpose(0, 5, 3, 4, 1, 2).reshape(o4 * 4, i4 * 4, 3, 3); p += cnt
        b = f[p:p + o4 * 4]; p += o4 * 4
        ni = 3 if l == 0 else i4 * 4; no = 12 if l == n - 1 else o4 * 4
        if l < n - 1: ch.append(no)
        sd['convs.%d.weight' % l] = torch.from_numpy(m[:no, :ni].copy()); sd['convs.%d.bias' % l] = torch.from_numpy(b[:no].copy())
    net = CStudent(tuple(ch)); net.load_state_dict(sd); net.clamp = True
    return net

def frames(train):
    fs = sorted(f for f in glob.glob(GAMES + '/*.png') if (os.path.basename(f).split('_')[0] == HOLD) != train)
    return [torch.from_numpy(np.array(Image.open(f).convert('RGB'))).permute(2, 0, 1).contiguous().to(dev) for f in fs]

UI_FONTS = [f for f in glob.glob('/usr/share/fonts/truetype/liberation/*.ttf') + glob.glob('/usr/share/fonts/truetype/dejavu/*.ttf') +
            glob.glob('/usr/share/fonts/truetype/noto/NotoSans-*.ttf') + glob.glob('/usr/share/fonts/truetype/noto/NotoSerif-*.ttf') + glob.glob('/usr/share/fonts/truetype/noto/NotoSansMono-*.ttf')
            if not f.endswith('/DejaVuSans.ttf') and 'MathTeX' not in f]
WORDS = ('Settings Inventory Quest Level Health Mana Gold Start Continue Options Audio Video Graphics Resolution Quality Shadows Texture '
         'Mission Complete Reward Daily Login Event Shop Battle Pass Friends Guild Chat Ranking Score Combo Damage Critical Skill Upgrade '
         'Equip Weapon Armor Ally Enemy Boss Stage Chapter Loading Download Server Account Back Confirm Cancel Close Exit OK Yes No').split()

def uipics(n, seed, bgs):  # n synthetic 1280x720 UI pictures (uint8 tensors on the GPU)
    from PIL import ImageDraw, ImageFont
    rng = random.Random(seed); out = []
    for _ in range(n):
        if bgs and rng.random() < 0.5:
            b = rng.choice(bgs); y = rng.randint(0, b.shape[1] - 720); x = rng.randint(0, b.shape[2] - 1280)
            im = Image.fromarray((b[:, y:y + 720, x:x + 1280].permute(1, 2, 0).cpu().numpy() * rng.uniform(0.25, 0.6)).astype(np.uint8))
        else: im = Image.new('RGB', (1280, 720), tuple(rng.randint(0, 255) if rng.random() < 0.3 else rng.randint(0, 50) for _ in range(3)))
        d = ImageDraw.Draw(im); lum = sum(im.resize((1, 1)).getpixel((0, 0))) / 3
        fg = lambda: tuple(rng.randint(180, 255) if lum < 128 else rng.randint(0, 70) for _ in range(3)) if rng.random() < 0.7 else tuple(rng.randint(0, 255) for _ in range(3))
        for _ in range(rng.randint(3, 8)):  # panels and buttons
            x0, y0 = rng.randint(0, 1200), rng.randint(0, 680); x1, y1 = x0 + rng.randint(40, 500), y0 + rng.randint(20, 200)
            if rng.random() < 0.5: d.rectangle((x0, y0, x1, y1), fill=tuple(rng.randint(0, 255) for _ in range(3)) if rng.random() < 0.3 else None, outline=fg(), width=rng.choice((1, 1, 2, 3)))
            else: d.ellipse((x0, y0, x0 + (y1 - y0), y1), outline=fg(), width=rng.choice((1, 2)))
        for _ in range(rng.randint(6, 20)):  # text
            f = ImageFont.truetype(rng.choice(UI_FONTS), rng.choice((10, 11, 12, 13, 14, 16, 18, 20, 22, 26, 30, 36, 48)))
            t = ' '.join(rng.choice(WORDS) for _ in range(rng.randint(1, 5))) if rng.random() < 0.7 else '%d / %d  %d%%' % (rng.randint(0, 99999), rng.randint(0, 99999), rng.randint(0, 100))
            d.text((rng.randint(-20, 1200), rng.randint(-10, 700)), t, font=f, fill=fg())
        for _ in range(rng.randint(0, 3)):  # line patterns (grids, hatching, gauges)
            x0, y0, sp, ln, ang = rng.randint(0, 1100), rng.randint(0, 600), rng.choice((2, 3, 4, 5, 6, 8, 12)), rng.randint(40, 200), rng.choice((0, 1, 2))
            for i in range(0, rng.randint(60, 300), sp):
                d.line((x0 + i, y0, x0 + i + (ln if ang == 2 else 0), y0 + (ln if ang != 1 else 0)) if ang != 1 else (x0, y0 + i, x0 + ln, y0 + i), fill=fg(), width=1)
        out.append(torch.from_numpy(np.array(im)).permute(2, 0, 1).contiguous().to(dev))
    return out

def lowres(hr, L, point):  # hr N,3,C,C in 0..1 -> N,3,L,L
    if not point: return F.interpolate(hr, size=(L, L), mode='area')
    C = hr.shape[-1]; ph = random.random()
    idx = ((torch.arange(L, device=dev).float() + ph) * C / L).floor().long().clamp(max=C - 1)
    return hr[:, :, idx][:, :, :, idx]

def train(out, steps, start):
    imgs = frames(True); ui = uipics(160, 1, imgs); pui = float(os.environ.get('NNUP_UI', '0.3'))
    print(len(imgs), 'training frames, holdout', HOLD, '; UI pictures', len(ui), 'share', pui, flush=True)
    net = load_bin(start).to(dev) if start else CStudent((16, 24, 32, 32, 32)).to(dev)
    net.clamp = os.environ.get('NNUP_CLAMP', '1') == '1'  # the shader's clamp (APKLAYER_NN_CLAMP); NNUP_CLAMP=0 trains without it (an experiment)
    opt = torch.optim.Adam(net.parameters(), 3e-4 if start else 1e-3); sch = torch.optim.lr_scheduler.CosineAnnealingLR(opt, steps, 1e-6)
    anchor = None  # the starting student kept as an anchor on clean (area-filtered) input: NNUP_ANCHOR (default 0.5) x L1 to its output, so the gain on aliased
    aw = float(os.environ.get('NNUP_ANCHOR', '0.5'))  # game frames does not cost the text and UI quality it was distilled for (waifu2x)
    if start and aw > 0:
        anchor = load_bin(start).to(dev).eval()
        for q in anchor.parameters(): q.requires_grad_(False)
    N, L = 24, 72; run = 0.0
    for st in range(steps):
        s = 0.5 if random.random() < 0.1 else random.uniform(0.3, 0.8); C = round(L / s); point = False  # 0.5: the 2x output is shown without the resample
        r = random.random()
        if r < 0.15:
            with torch.no_grad(): low, tgt = gamegen.lr_hr_batch(N, L, s)
        else:
            isui = r < 0.15 + pui; src = ui if isui else imgs
            batch = []
            for _ in range(N):
                im = random.choice(src); y = random.randint(0, im.shape[1] - C); x = random.randint(0, im.shape[2] - C)
                c = im[:, y:y + C, x:x + C]
                if random.random() < 0.5: c = c.flip(-1)
                batch.append(c)
            point = random.random() < (0.3 if isui else 0.6)
            tgt = torch.stack(batch).float() / 255; low = lowres(tgt, L, point)
        o = net(low, tuple(tgt.shape[-2:])); loss = F.l1_loss(o, tgt)
        if anchor is not None and r >= 0.15 and not point:
            with torch.no_grad(): ao = anchor(low, tuple(tgt.shape[-2:]))
            loss = loss + aw * F.l1_loss(o, ao)
        opt.zero_grad(); loss.backward(); opt.step(); sch.step(); run += loss.item()
        if (st + 1) % 500 == 0: print(st + 1, round(run / 500, 5), flush=True); run = 0.0
    torch.save({'ch': net.ch, 'sd': {k: v for k, v in net.state_dict().items()}}, out)

def psnr(a, b): return (10 * torch.log10(1 / F.mse_loss(a, b))).item()

@torch.no_grad()
def evaluate(bins):
    imgs = frames(False); uis = uipics(12, 99, frames(False)); nets = [(os.path.basename(b), load_bin(b).to(dev).eval()) for b in bins]; random.seed(1)
    print('held-out', HOLD, len(imgs), 'frames, 1280x720 centre crops, and 12 held-out UI pictures; PSNR dB (game point sampled / game area filtered / UI area filtered)')
    for s in (0.3, 0.4, 0.5, 0.6, 0.75):
        row = {}
        for point in (True, False):
            for im in imgs:
                hr = im[:, 180:900, 320:1600].float()[None] / 255; L = (round(1280 * s), round(720 * s))
                if point:
                    ix = ((torch.arange(L[0], device=dev).float() + .5) * 1280 / L[0]).floor().long(); iy = ((torch.arange(L[1], device=dev).float() + .5) * 720 / L[1]).floor().long()
                    low = hr[:, :, iy][:, :, :, ix]
                else: low = F.interpolate(hr, size=(L[1], L[0]), mode='area')
                row.setdefault(('bilinear', point), []).append(psnr(F.interpolate(low, size=(720, 1280), mode='bilinear', align_corners=False).clamp(0, 1), hr))
                for n, net in nets: row.setdefault((n, point), []).append(psnr(net(low, (720, 1280)), hr))
        for im in uis:
            hr = im.float()[None] / 255; low = F.interpolate(hr, size=(round(720 * s), round(1280 * s)), mode='area')
            row.setdefault(('bilinear', 'ui'), []).append(psnr(F.interpolate(low, size=(720, 1280), mode='bilinear', align_corners=False).clamp(0, 1), hr))
            for n, net in nets: row.setdefault((n, 'ui'), []).append(psnr(net(low, (720, 1280)), hr))
        print('%.2f  ' % s + '  '.join('%s %.2f/%.2f/%.2f' % (n, np.mean(row[(n, True)]), np.mean(row[(n, False)]), np.mean(row[(n, 'ui')])) for n in ['bilinear'] + [n for n, _ in nets]), flush=True)

if __name__ == '__main__':
    if sys.argv[1] == 'train':
        start = sys.argv[sys.argv.index('--from') + 1] if '--from' in sys.argv else None
        train(sys.argv[2], int(sys.argv[3]), start)
    else: evaluate(sys.argv[2:])
