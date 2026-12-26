/* fgsim: a GPU shared with a game that fills it (SIM_GAME > 0; without it none of this runs). Included by fgsim.c alone.
 * The GPU does one job at a time. Two owners hand it work: the game (SIM_GJOBS = 2 jobs a frame, of equal length) and us (one a picture, one a stillness probe). SIM_SCHED says who goes first:
 *   fifo     in the order of submission: a picture waits behind every game frame submitted before it (one priority for all, no preemption)
 *   ring     (default) ours pass the game's jobs, but not those the hardware has taken already: SIM_RING = 2 jobs, the running one included
 *            (the game asks LOW, Vega's ring: CHANGELOG 2026-12-10, "GPU priority")
 *   preempt  ours pass everything, the running job stops at its next SIM_GRAN ms (1)
 *   slice    game and shell in turn, SIM_GRAN ms each, while both have work
 * The game: a frame starts (its content time) when SIM_GCPU ms (8; spread SIM_GCJ, 0.05) or 1000 / SIM_GCAP ms (cap in fps, 0 = none) have passed since the last one's start,
 * fewer than SIM_GQ (3) of its frames are on the GPU and one of its SIM_BUFS (8) buffers is free; it is handed to the GPU SIM_GCPU later, and reaches the shell when drawn.
 * Its GPU time is SIM_GAME ms, spread SIM_GSIG (0.06, half of it from frame to frame, half wandering), times SIM_GX (1): always (SIM_GKIND=constant), for SIM_GON = 1.5 s of every
 * SIM_GEVERY = 5 s (burst), or growing from 1 to it over the run (rise); a fifth of that in the first SIM_GWARM = 1 s (a game does not open at full load). So the game slows down by what our pictures take.
 * SIM_GPACE (ms, off by default): the game hands a frame to the GPU no sooner than so long after its last one is done there (its CPU goes on meanwhile): the gap lets our pictures in.
 * SIM_GVIA (ms, 0): SurfaceFlinger between game and shell: it takes a drawn frame at its next refresh, and the frame is at the shell so long after that.
 * Against real GPUs (2026-12-24; measured -> here): mp100's `prio` tool (CHANGELOG 2026-12-10), a light pass behind 11.4 ms frames, p50: one priority 33.8 -> 35.0 ms (fifo),
 * the game at LOW 22.7 -> 23.6 (ring; both SIM_GJOBS=1, a 0.8 ms pass). Endfield there at 100 Hz: 98-100 pictures/s and 80-100 late a 10 s -> 99.6 and 49 (SIM_GJOBS=2, chosen for
 * that); with dear pictures 29.6 fps -> 29.4, with dearer ones 17 -> 21. UHD 630, 1080p, late pictures a 10 s without / with the draw time in the margin: 120-142 / 41-72 -> 86 / 21 (4 jobs).
 * What it leaves out: the compositor's own work on the same GPU (full, it skips refreshes: SIM_SKIP, SIM_CB), clocks and memory shared with the game, the CPU time of a draw call,
 * SurfaceFlinger's copy, a queue limit for our own pictures. So there are fewer late pictures here than on the machines; compare schedulers with it, do not read it as a forecast. */
#define GJ 256
enum { S_FIFO, S_RING, S_PREEMPT, S_SLICE };
struct job { double left, sub, ct, began; int own, fence, buf; };
static struct job gq[2][GJ]; static int gh[2], gn[2];  /* waiting, [1]: ours */
static struct job hw[GJ]; static int hn;                /* taken by the hardware, hw[0] runs (preempt, slice: only that one) */
static double run_end = 1e18, run_from; static int last_own;
static int g_on, g_sched, g_ring; static double g_gran, g_ms, g_sig, g_x, g_onms, g_every, g_cpu, g_cj, g_cap, g_secs, g_warm; static int g_kind, g_lim, g_flight, g_jobs;
static double busy[2], g_ready, g_sub = 1e18, g_ct, g_slow; static int g_buf = -1, g_next;
static struct { double ct, at; int buf; } g_out[GJ]; static double g_via, g_per; static int go_h, go_n;  /* drawn, on their way to the shell */
static double waits[NF]; static int nwait;
static double g_pace = -1, g_done;  /* SIM_GPACE, the end of the game's last frame */
static long g_frames;
static double gauss(void);
static double env(const char *n, double d);

static struct job *g_head(int o) { return &gq[o][gh[o]]; }
static struct job g_pop(int o) { struct job j = *g_head(o); gh[o] = (gh[o] + 1) % GJ; gn[o]--; return j; }

/* who goes next; -1: nothing waits */
static int g_pick(void)
{
    if (!gn[0] || !gn[1]) return gn[1] ? 1 : gn[0] ? 0 : -1;
    if (g_sched == S_FIFO) return g_head(1)->sub < g_head(0)->sub;
    if (g_sched == S_SLICE) return !last_own;
    return 1;
}

static void g_run(void)  /* the hardware takes what it may, and hw[0] runs until run_end */
{
    int cap = g_sched == S_RING ? g_ring : 1, o;
    while (hn < cap && (o = g_pick()) >= 0) hw[hn++] = g_pop(o);
    if (!hn || run_end < 1e18) return;
    struct job *j = &hw[0];
    run_from = vt; run_end = vt + (g_sched >= S_PREEMPT ? fmin(j->left, g_gran * 1000) : j->left);
    if (j->began < 0) { j->began = vt; if (j->own && j->buf == -2 && nwait < NF && vt > 3e6) waits[nwait++] = vt - j->sub; }
}

static void g_submit(int own, double ms, int fence, double ct, int buf)
{
    if (gn[own] == GJ) { fprintf(stderr, "fgsim: the GPU's queue is full\n"); exit(1); }
    gq[own][(gh[own] + gn[own]++) % GJ] = (struct job){ ms * 1000, vt, ct, -1, own, fence, buf };
    g_run();
}

/* the clock reached run_end: the running job is done, or stops for another */
static void g_step(void)
{
    struct job j = hw[0];
    busy[j.own] += run_end - run_from; j.left -= run_end - run_from; last_own = j.own; run_end = 1e18;
    memmove(hw, hw + 1, sizeof *hw * (size_t)--hn);
    if (j.left > 0.01) { gh[j.own] = (gh[j.own] + GJ - 1) % GJ; gn[j.own]++; *g_head(j.own) = j; }
    else if (j.own) fdone[j.fence - 1000] = vt;
    else if (j.buf >= 0) { { int k = (go_h + go_n++) % GJ; g_out[k].ct = j.ct; g_out[k].at = g_via > 0 ? ceil(vt / g_per) * g_per + g_via : vt; }  g_out[(go_h + go_n - 1) % GJ].buf = j.buf; g_flight--; g_done = vt; if (vt > 3e6) g_frames++; }
    g_run();
}

static double g_cost(void)
{
    double s = (vt - 1e6) / 1e6, x = 1;
    if (g_kind == 0) x = g_x; else if (g_kind == 1) x = fmod(s, g_every) < g_onms ? g_x : 1; else x = 1 + (g_x - 1) * fmin(1, s / g_secs);
    if (s < g_warm) x = 0.2;
    g_slow = 0.97 * g_slow + 0.243 * gauss();  /* of sd 1 */
    return g_ms * x * exp(g_sig * 0.7071 * (gauss() + g_slow));
}

/* the game's own events: a frame starts, or is handed to the GPU. When the next one is due (1e18: it waits for the GPU or a buffer) */
static double g_due(int bufs)
{
    if (g_buf >= 0) return g_pace < 0 ? g_sub : g_flight ? 1e18 : fmax(g_sub, g_done + 1000 * g_pace);
    if (g_flight >= g_lim) return 1e18;
    for (int k = 0; k < bufs; k++) if (app_free[(g_next + k) % bufs]) return fmax(vt, g_ready);
    return 1e18;
}
static void g_game(int bufs)
{
    if (g_buf < 0) {
        while (!app_free[g_next]) g_next = (g_next + 1) % bufs;
        double cpu = g_cpu * 1000 * exp(g_cj * gauss());
        g_buf = g_next; app_free[g_buf] = 0; g_next = (g_next + 1) % bufs;
        /* a cap keeps its own clock while the game keeps up with it */
        double cap = g_cap > 0 ? 1e6 / g_cap : 0, due = g_ready + cap;
        g_ct = vt; g_sub = vt + cpu; g_ready = cap > 0 && vt < due ? fmax(due, vt + cpu) : vt + fmax(cap, cpu);
    } else { g_flight++; int b = g_buf; g_buf = -1; g_sub = 1e18; double ms = g_cost() / g_jobs; for (int i = 1; i <= g_jobs; i++) g_submit(0, ms, -1, g_ct, i < g_jobs ? -1 : b); }
}

static void g_init(double secs)
{
    g_ms = env("SIM_GAME", 0); g_on = g_ms > 0; g_secs = secs;
    const char *s = getenv("SIM_SCHED"), *k = getenv("SIM_GKIND");
    g_sched = !s || !strcmp(s, "ring") ? S_RING : !strcmp(s, "fifo") ? S_FIFO : !strcmp(s, "preempt") ? S_PREEMPT : !strcmp(s, "slice") ? S_SLICE : -1;
    g_kind = !k || !strcmp(k, "constant") ? 0 : !strcmp(k, "burst") ? 1 : !strcmp(k, "rise") ? 2 : -1;
    if (g_sched < 0 || g_kind < 0) { fprintf(stderr, "fgsim: SIM_SCHED=fifo|ring|preempt|slice, SIM_GKIND=constant|burst|rise\n"); exit(2); }
    g_ring = (int)fmax(1, fmin(GJ, env("SIM_RING", 2))); g_gran = fmax(0.05, env("SIM_GRAN", 1)); g_sig = env("SIM_GSIG", 0.06); g_x = env("SIM_GX", 1);
    g_onms = env("SIM_GON", 1.5); g_every = env("SIM_GEVERY", 5); g_cpu = env("SIM_GCPU", 8); g_cj = env("SIM_GCJ", 0.05); g_cap = env("SIM_GCAP", 0);
    g_via = 1000 * env("SIM_GVIA", 0); g_per = 1e6 / env("SIM_HZ", 120);
    g_pace = env("SIM_GPACE", -1);
    g_lim = (int)env("SIM_GQ", 3); g_jobs = (int)fmax(1, fmin(16, env("SIM_GJOBS", 2))); g_ready = vt; g_warm = env("SIM_GWARM", 1);
}
