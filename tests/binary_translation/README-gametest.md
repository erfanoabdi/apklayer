# gametest-r14.sh: fair unattended original-vs-new on mp100 (round 14)

File: `SCR/fix/gametest-r14.sh` (= gametest.sh + gametest-r13.diff + method-telemetry up_ms/ftot + r14 changes; diff: `gametest-r14.diff`).
Run it on the PC (it re-executes itself on `wesley-mp100` over ssh). Library paths are paths ON mp100 (default test dir `~/apklayer-merged-0100-test`,
original = `lib-original-83126a8b.so`). Tested only with fake game/perf/ssh (no game was run, nothing installed on mp100).

## Commands
```
G=SCR/fix/gametest-r14.sh; T=~/apklayer-merged-0100-test      # T as seen on mp100
# 0. A/A calibration (same lib both arms, 2 pairs = 4 sessions, ~50 min): gives the noise floor of one pair and the order bias
$G ab --aa --pairs 2 cal $T/lib-original-83126a8b.so
# 1. the real comparison (original = A, new = B), ABBA order, 3 pairs = 6 sessions, ~75 min
$G ab --pairs 3 orig $T/lib-original-83126a8b.so -- new $T/lib-new.so [ENV=val ...]
# optional SMT arm: B pinned to one thread per core (taskset -c 0,2,4,6,8,10,12,14); also usable on A, or as its own A/B of the same lib
$G ab --pairs 3 smt-off $T/lib-new.so TASKSET=nosmt -- smt-on $T/lib-new.so        # (A = pinned, B = free; ratio B/A)
# 2. drive it: call this again and again (it never waits, the caller decides when). Last output line:
$G ab next      #  "AB: wait N"  (exit 3)  call again in ~N s      "AB: started|advanced ..."  /  "AB: retry spin|dead|startfail n"  (exit 0)  /  "AB: done"
$G ab status    # queue position, mode (A/B or A/A), retries, uptime, settled?, spin state of the running session
$G ab report    # when done (also printed by the last "ab next"): per-session table + paired B/A ratios + uptime check + scene check
$G ab abort     # drop the queue (a running game is NOT stopped: `$G stop`)
$G stop         # stop game, restore the original lib (always safe to run)
```
Driver example for the lead (one call per tick, nothing else needed): `until out=$($G ab next | tail -1); [ "$out" = "AB: done" ]; do w=${out#AB: wait }; ...; done`
(call roughly every 60-120 s; a call during warm-up only prints the wait and exits 3 in about 2 s; a call that measures takes ~90 s, a session start ~10 s).

## What a session is
start (install lib, launch, spin watchdog on) -> wait until uptime >= AB_UP (600 s) and settled (6 telemetry lines flat; the original lib has no telemetry: uptime only) ->
measure `ab` (dump, 3 x perf stat whole process, 3 x perf stat UnityMain (lowest tid), 2 more dumps, smaps, misc; no perf record) -> stop, original lib restored -> next.
Unsettled after AB_MAXUP (1500 s): measured anyway, flagged `settled NO` in the report.

## Spin watchdog (new)
A python sampler (`spinwatch`, started by `start`, ends with the game) reads /proc/PID/task/*/stat every SPIN_POLL (2 s). A thread above SPIN_PCT (60 %) of a core for SPIN_SECS (10 s)
is "hot" (logged to `runs/<label>/spin.log`). SPIN = a hot thread with comm `UnityMain` that is not the first (lowest tid) UnityMain. `GT_SPIN_ANY=1`: also any hot thread whose comm is not in SPIN_OK.
On SPIN it writes `runs/<label>/SPIN` (comm, tid, cpu %, uptime, /proc stat/status/wchan/syscall of the thread, all thread tick counts, a 1 s `perf record -t tid` with the top 6 pc pages
and the /proc/PID/maps line holding each page, top pcs) and `spin.perf.data`, then exits. `ab next` sees the SPIN file, stops the game, renames the dir to `<label>.spin<n>` (evidence)
and restarts the same item; after AB_RETRY (2) tries the item is skipped (its pair drops out of the report). A SPIN found during the measure discards that session the same way.
Backstop: the measure also compares per-thread CPU ticks at its start and end; a later UnityMain with >= 50 % of a core averaged over the whole measure writes the SPIN file too
(catches a thread younger than 10 s). Dead game (no java process at uptime > 90 s) and failed start are retried the same way (`.dead<n>`, `.startfail<n>`).
Standalone `measure` prints a WARNING if a SPIN file exists.

## Logged per session (runs/<label>/)
`uptime.txt` / summary `up_*`: uptime (s since launch) at measure start, before/after every perf window, at the end, plus `up_proc_age_s` (age of the java process, cross-check of launch.time);
`telemetry.start.txt` (telemetry line before any perf/dump), `affinity.txt` (Cpus_allowed_list x thread count), `spin.log`, `spinwatch.out`, `sys.txt` (Tctl, clocks, gpu_busy, governor, RAM, swap),
`ticks.start/.end`, `stat*.txt`, `ustat*.txt`, `dumps/`, `summary.txt` (`compare` input; includes `spin_detected 0|1`).
Frame count per window: telemetry `ftot` (r14: the last windows of a session use the rate of the last 60 s of lines, so all windows of a session use the same source; `frames_src` shows `ftot` or `p50`).

## Reading the report
- Decide on `cycles_per_frame_M`, `instr_per_frame_M`, `ut_cycles_per_frame_M` (B/A mean, sd, se, "detectable (80% power)"). fps is only a sanity check.
- A/A first: its mean-1 is the order/position bias, its sd the noise of one pair. A later A/B difference counts only if it is clearly beyond both.
- `uptime check`: A and B of a pair must be measured within 120 s of uptime of each other (calls to `ab next` late by minutes break this: keep the tick short); `scene check`: gpu_busy differing by > 8 points = different scene, drop the pair.
- Drop/repeat a pair where either session says `settled NO`, or `spin_detected 1` (those are auto-retried; a SKIPPED item leaves a hole).
- The character must stand at the same spot in every session (the lead puts it there; nothing here can).

## Fixes to the r13 script found while testing
- `settled()` parsed telemetry fields by position (breaks if the field order differs); now by name.
- the last stat/ustat windows had no telemetry after them (game stopped right after the measure), so they fell back to p50 while the first used ftot (mixed pool); now one source.
- `ustat` took the first UnityMain in `ps` order; now the lowest tid (never the spin thread).
- `ab next` advanced even when the game had died or the start had failed; now retry/skip. `ab next` waited for ever on a session that never settled: AB_MAXUP.
- derive printed sys.txt twice (start and end); the end values win now. `stat` summary lines had a spurious `counter Performance`.
- ssh timeout for `ab` raised to 300 s (a retry = stop + start inside one call).

## Not covered (needs the real game)
Real `apklayer run` under `taskset` (the watchdog verifies the mask on all threads after launch and repins with `taskset -a -pc`, logged in spin.log);
real `perf record -t` on the spin thread (needs `sudo -n` as the other perf calls); the 10 s/60 % thresholds against the real game (round 13: second UnityMain = 100 % of a core).
