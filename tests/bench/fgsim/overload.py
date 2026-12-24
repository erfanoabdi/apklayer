#!/usr/bin/env python3
"""overload.py: frame generation where a game fills the GPU, and where it does not: a fixed table of fgsim cases (gpu.h: SIM_GAME) over seeds, any number of schedulers side by side.

  tests/bench/fgsim/overload.py                                  this tree
  tests/bench/fgsim/overload.py old=~/tree-a new=~/tree-b        two source trees: their bridge/shell/framegen*.c, all with this directory's fgsim.c
  tests/bench/fgsim/overload.py old=~/tree-a new=/path/fgsim     a built simulator
  tests/bench/fgsim/overload.py a=. b=.,APKLAYER_FRAMEGEN_AHEAD=1    variables for one of them
  --seeds 8  --first 1 (use others than those you tuned on: --first 101)  --secs 60  -j 4  --only REGEX (case names)  --json FILE

Columns, means over the seeds: holds and jumps a 10 s and judder (fgsim.c's head; with x2 a refresh without a new picture is a hold and the next step a jump, by design); uns = "unsteady", how far
the content on screen lies off an even motion, rms ms (holds, jumps and too few pictures all raise it, so drawing less does not hide a stutter); latency p50 and p95, ms;
new pictures a second; the game's fps; ready: refreshes a 10 s that showed an older picture although one due by then was drawn a ms before. From the second simulator on, + or - after a figure: better or worse than the first one's, on the same seeds, by more than twice the
standard error of the difference and more than noise (NOISE below).

A group's figure, lower is better: the geometric mean over its cases of
    (unsteady + 0.5 ms)^0.6 * (latency p50)^0.2 * (1000 / game fps)^0.2
in ms, from each case's means over the seeds. So 10 % less unsteady weighs as much as 30 % less latency or 30 % more game fps; the 0.5 keeps a motion that is even already from
counting. "worse" lists the group's cases with a - in any column: for the group "free" there should be none."""
import argparse, concurrent.futures, glob, json, math, os, re, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
PROTO = ["stable/xdg-shell/xdg-shell", "staging/cursor-shape/cursor-shape-v1", "stable/linux-dmabuf/linux-dmabuf-v1", "stable/viewporter/viewporter",
         "staging/fractional-scale/fractional-scale-v1"]
COLS = ["holds", "jumps", "judder", "uns", "p50", "p95", "pics", "game", "ready"]
NOISE = dict(holds=1, jumps=1, judder=0.01, uns=0.1, p50=0.5, p95=0.5, pics=0.3, game=0.2, ready=1)
MORE = {"pics", "game"}  # more is better

def cases():
    """(group, name, variables)"""
    out = []
    # x4: ~33 fps with the GPU always full; else 45 fps with GPU to spare, 1.5 s of every 5 s 2.5 times as dear, or growing to that over the run.
    # x2: a slower game, 22 and 30 fps (at 33 fps and more x2 and x4 draw the same pictures on most displays)
    for kind in ("constant", "burst", "rise"):
        for hz in (60, 120, 144):
            for n, full, spare, cap in ((2, 38, 17, 30), (4, 25, 12, 45)):
                v = f"SIM_GAME={full}" if kind == "constant" else f"SIM_GAME={spare} SIM_GCAP={cap} SIM_GKIND={kind} SIM_GX=2.5"
                out.append(("overload", f"{kind} {hz} Hz x{n}", f"{v} SIM_HZ={hz} APKLAYER_FRAMEGEN={n}"))
    for name, v in (("game in 1 job", "SIM_GJOBS=1"), ("fifo", "SIM_SCHED=fifo"), ("preempt 1 ms", "SIM_SCHED=preempt"), ("slices 2 ms", "SIM_SCHED=slice SIM_GRAN=2")):
        for hz, n in ((60, 2), (120, 4)):
            out.append(("other GPUs", f"{name} {hz} Hz x{n}", f"SIM_GAME=25 {v} SIM_HZ={hz} APKLAYER_FRAMEGEN={n}"))
    # pictures too dear for the GPU: mp100 with an upscaled 3440x1440 picture; the UHD 630 at 1080p (CHANGELOG 2026-12-12, 2026-12-15)
    out.append(("other GPUs", "dear pictures 100 Hz x4", "SIM_GAME=13.3 SIM_GCPU=22.9 SIM_GCJ=0.12 SIM_FIRST=7.5 SIM_OTHER=6.25 SIM_HZ=100 APKLAYER_FRAMEGEN=4"))
    out.append(("other GPUs", "slow GPU 60 Hz x2", "SIM_GAME=45 SIM_GJOBS=4 SIM_FIRST=22 SIM_OTHER=11 SIM_HZ=60 APKLAYER_FRAMEGEN=2"))
    # full from the first frame on, before a refresh was ever seen: a group of its own, it can be 30 times worse than the rest
    for sched in ("ring", "fifo"):
        for hz, n in ((60, 2), (120, 4)):
            out.append(("full at start", f"{sched} {hz} Hz x{n}", f"SIM_GAME=25 SIM_GWARM=0 SIM_SCHED={sched} SIM_HZ={hz} APKLAYER_FRAMEGEN={n}"))
    for hz in (60, 120, 144):
        for n in (2, 4):
            out.append(("free", f"30 fps {hz} Hz x{n}", f"SIM_GAME=10 SIM_GCAP=30 SIM_HZ={hz} APKLAYER_FRAMEGEN={n}"))
        out.append(("free", f"uneven 40 fps {hz} Hz x4", f"SIM_GAME=8 SIM_GCPU=25 SIM_GCJ=0.15 SIM_HZ={hz} APKLAYER_FRAMEGEN=4"))
    out.append(("free", "60 fps 120 Hz x2", "SIM_GAME=6 SIM_GCAP=60 SIM_HZ=120 APKLAYER_FRAMEGEN=2"))
    return out

def build(path, out, inc):
    """a source tree's scheduler in this fgsim.c"""
    shell = os.path.join(path, "bridge/shell")
    src = sorted(glob.glob(os.path.join(shell, "framegen*.c")))
    if not src: sys.exit(f"{path}: neither a simulator nor a source tree")
    flags = subprocess.run(["pkg-config", "--cflags", "wayland-client"], capture_output=True, text=True).stdout.split()
    r = subprocess.run(["cc", "-O2", "-DHAVE_SHARPEN", "-I" + shell, "-I" + inc, *flags, "-o", out, os.path.join(HERE, "fgsim.c"), *src, "-lm"], capture_output=True, text=True)
    if r.returncode: sys.exit(f"{path}: does not build with {HERE}/fgsim.c (a new call to stub there?)\n{r.stderr}")

def headers(inc):
    d = subprocess.run(["pkg-config", "--variable=pkgdatadir", "wayland-protocols"], capture_output=True, text=True, check=True).stdout.strip()
    for p in PROTO:
        subprocess.run(["wayland-scanner", "client-header", f"{d}/{p}.xml", f"{inc}/{os.path.basename(p)}-client-protocol.h"], check=True)

def run(job):
    exe, extra, var, seed, secs = job
    env = {k: v for k, v in os.environ.items() if not k.startswith(("SIM_", "APKLAYER_FRAMEGEN"))}
    env.update({"APKLAYER_FRAMEGEN_DEBUG": "0", "SIM_SEED": str(seed), "SIM_SECS": str(secs), **dict(x.split("=", 1) for x in var.split() + extra)})
    r = subprocess.run([exe], env=env, capture_output=True, text=True)
    m = re.search(r"holds ([\d.]+)/10s, jumps ([\d.]+)/10s, judder ([\d.]+), latency p50 ([\d.]+) ms p95 ([\d.]+)", r.stdout)
    g = re.search(r"game: ([\d.]+) fps, new pictures ([\d.]+)/s, unsteady ([\d.]+).* held although ready ([\d.]+)", r.stdout)
    if r.returncode or not m or not g: return f"{var} SIM_SEED={seed}: exit {r.returncode}\n{r.stdout}{r.stderr}"
    return dict(zip(COLS, map(float, (m[1], m[2], m[3], g[3], m[4], m[5], g[2], g[1], g[4]))))

def mean(v): return sum(v) / len(v)

def mark(col, a, b):
    """b against a, seed by seed: '+' better, '-' worse, ' ' neither"""
    d = [y - x for x, y in zip(a, b)]; m = mean(d)
    se = math.sqrt(sum((x - m) ** 2 for x in d) / max(1, len(d) - 1) / len(d))
    if abs(m) <= NOISE[col] or abs(m) <= 2 * se: return " "
    return "+" if (m > 0) == (col in MORE) else "-"

def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("sims", nargs="*", metavar="[name=]path[,VAR=value...]")
    ap.add_argument("--seeds", type=int, default=8); ap.add_argument("--first", type=int, default=1); ap.add_argument("--secs", type=int, default=60)
    ap.add_argument("-j", type=int, default=4); ap.add_argument("--only", default=""); ap.add_argument("--json")
    a = ap.parse_args()
    if a.seeds < 1 or a.secs < 10 or a.j < 1: ap.error("at least 1 seed, 10 s and 1 process")
    tab = [c for c in cases() if re.search(a.only, c[1])]
    if not tab: ap.error("no such case")
    with tempfile.TemporaryDirectory(prefix="fgsim-") as tmp:
        sims = []
        for i, s in enumerate(a.sims or ["this=" + os.path.join(HERE, "../../..")]):
            path, *extra = s.split(",")
            name, path = path.split("=", 1) if "=" in path else (os.path.basename(os.path.normpath(os.path.abspath(path))), path)
            path = os.path.abspath(os.path.expanduser(path))
            if os.path.isdir(path):
                if not os.path.exists(f"{tmp}/{os.path.basename(PROTO[0])}-client-protocol.h"): headers(tmp)
                build(path, f"{tmp}/sim{i}", tmp); path = f"{tmp}/sim{i}"
            sims.append((name[:12], path, extra))
        seeds = range(a.first, a.first + a.seeds)
        jobs = [(exe, extra, var, seed, a.secs) for _, _, var in tab for _, exe, extra in sims for seed in seeds]
        with concurrent.futures.ThreadPoolExecutor(a.j) as ex: res = list(ex.map(run, jobs))
    bad = [r for r in res if isinstance(r, str)]
    if bad: sys.exit(f"{len(bad)} of {len(res)} runs failed, the first:\n{bad[0]}")
    it = iter(res)
    data = [[[next(it) for _ in seeds] for _ in sims] for _ in tab]  # [case][simulator][seed]
    print(f"{len(tab)} cases, seeds {seeds[0]} to {seeds[-1]}, {a.secs} s each")
    group = None; score = {}; worse = {}
    for (g, name, _), per in zip(tab, data):
        if g != group:
            group = g; print(f"\n{g:<27}{'':<13}" + "".join(f"{c:>9} " for c in COLS))
        for i, (sn, _, _) in enumerate(sims):
            v = {c: [r[c] for r in per[i]] for c in COLS}; m = {c: mean(v[c]) for c in COLS}
            marks = {c: mark(c, [r[c] for r in per[0]], v[c]) if i else " " for c in COLS}
            print(f"{name if not i else '':<27}{sn:<13}" + "".join(f"{m[c]:>9.{3 if c == 'judder' else 2 if c == 'uns' else 1}f}{marks[c]}" for c in COLS))
            score.setdefault((g, i), []).append(0.6 * math.log(m["uns"] + 0.5) + 0.2 * math.log(m["p50"]) + 0.2 * math.log(1000 / m["game"]))
            if "-" in marks.values(): worse.setdefault((g, i), []).append(name + " (" + " ".join(c for c in COLS if marks[c] == "-") + ")")
    print("\nfigure, ms, lower is better: geometric mean of (uns + 0.5)^0.6 * p50^0.2 * (1000 / game)^0.2")
    for g in dict.fromkeys(c[0] for c in tab):
        s = [math.exp(mean(score[g, i])) for i in range(len(sims))]
        print(f"  {g:<15}" + "   ".join(f"{sn} {x:.2f}" + (f" ({100 * (x / s[0] - 1):+.1f} %)" if i else "") for i, ((sn, _, _), x) in enumerate(zip(sims, s))))
        for i in range(1, len(sims)):
            if worse.get((g, i)): print(f"    worse in {sims[i][0]}: " + ", ".join(worse[g, i]))
    if a.json:
        with open(a.json, "w") as f: json.dump([dict(group=g, case=n, sim=sims[i][0], seeds=per[i]) for (g, n, _), per in zip(tab, data) for i in range(len(sims))], f)

if __name__ == "__main__": main()
