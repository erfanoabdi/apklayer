# Performance findings: full merge 0100-0209 vs the original library, Endfield on mp100 (2026-12-01)

Status: investigation in progress; round-4 fixes are unbuilt (see PATCHES-additions.md, proposed 0211-0225). Sources: CHANGELOG 2026-12-01 entries, the briefs of rounds 1-5, the round-4 diffs. Figures marked (est.) are estimates, not measurements.

## Question
The full merge (patches 0100-0209) runs Endfield at 21.2 fps against 29.3-29.9 fps of the original library (83126a8b), same spot, 100% render scale, `default` instance, one session per side, 8 SurfaceFlinger frame-timeline dumps (64 presents each) per side.

## Measurements (mp100, Ryzen 7 5825U, L1i/L1d 32 KB, L2 512 KB per core, L3 16 MB)
| Library | fps | Notes |
|---|---|---|
| original 83126a8b | 29.91 (29.86-30.00); 29.3-29.4 in the footprint run | UnityMain 82% of a core |
| 0100-0130 merge (36c9d1eb) | 28.43 (28.38-28.51) | UnityMain 90%; -4.9% |
| full merge, ENTRY_SPEC=off, cap 512 MB | 8.7 | pool reached 612 MB at ~300 s, then every new pc interpreted (interp_n 112.9 M dispatches in 329 of 441 s) |
| full merge, ENTRY_SPEC=off, cap off (`BERBERIS_CODE_CAP_MB=0`) | 21.1-21.3 | interp=52, host code 511 MB, p99 frame 743 ms, UnityMain 93%, CPUs 3.08 GHz average |
| full merge with default ENTRY_SPEC (0163) | does not boot | main thread spins at 100% after libmain.so; only `BERBERIS_ENTRY_SPEC=off` boots |

`perf stat`, 10 s at the spot:
| | cycles | instructions | IPC | L1i misses |
|---|---|---|---|---|
| original | 113.9 G | 110.8 G | 0.97 | 123.7 M |
| full merge | 129.6 G | 226.7 G | 1.75 | 130.6 M |
The full merge executes twice the instructions at almost the same L1i miss count: extra work, not worse code locality. Cycles inside translated code are about equal (91 G vs 89.6 G); the rest of the cycle difference is host-side work.

`perf record` by thread and dso:
| | UnityMain in translated code (memfd:exec) | UnityMain in libberberis_arm64.so | NativeThread translated |
|---|---|---|---|
| original | 26% of samples | 0.8% | 6% |
| full merge | 38% | 20.4% (24% of the main thread's own samples) | 18% |
After patch 0210 (profile prof1, build 19 library): UnityMain 35.4k samples, of which 14.5k (24% of the process) in ONE 4 KB page at the start of the hot pool (0x80e01000, ~60 instructions plus two small loops); in the original the top page has 409 samples (2.4%). NativeThread runs 3.2x more translated-code samples (3.4k -> 10.9k), spread flat.

Footprint: the original library holds 653 MB of translated code at the same spot (`/memfd:exec`, 166 maps, 660 MB, 653 MB rss), the full merge 511 MB host code (590 MB default pool + 31 MB hot pool). So code size is not the regression; 1.1-1.28 M lite regions are what demand translation of this game needs (heavy 9.6k).

Telemetry (full merge, `cap0.log`, one line per 10 s): heavy 9.6k regions against 92k gear-ups (~90% of hot regions settle on lite, patches 0147/0199); recov=0 (no lazy-TBI fault ever); inval=5.85 M calls, all in the first 40 s (guest IC IVAU loop, one per 64-byte line); 1.2 M of 1.28 M lite regions are created while loading (first ~210 s); p99 frame 743 ms, cause unknown (trans_ms=0).

## The method that found the first hot loop (0210)
1. `perf record` (by comm, dso, symbol; `-g` for call chains) on the original and the full merge: the full merge showed 20.4% of UnityMain in libberberis_arm64.so, where the original had 0.8%.
2. Symbols of the shipped library are stripped for local functions: the samples showed as an unsymbolised hot loop (one address range).
3. The offset inside the r-xp mapping (mapping start minus the load base) was resolved with `addr2line` on the UNSTRIPPED library with debug info, which exists only on the build server: `std::find` at `region_chain.h:173`, inside `RegionChains::Predecessors`.
4. The call graph (`cg.data`) gave the callers: `HotOrderAfterPromote` (0187) <- `TranslateRegion<second gear>` <- `berberis_HandleLiteCounterThresholdReached`, about 92k calls (the gearup counter).
5. Read the code: `out` deduplicated by `std::find` over a vector, O(n^2) for a target with thousands of sites, under the global `RegionChains` mutex. Cross-check: the extra 116 G instructions per 10 s of the full merge ~= that scan loop at IPC ~4 (matches the 20% of samples). Fixed as 0210 (hash sets in `Predecessors` and `HotOrderBestSuccessor`).
Rule of thumb that worked: look for hidden super-linear work (linear scans, O(n^2), copies, allocation, syscalls, global locks) on paths that run per dispatch, per gear-up, per translated region, per guest call.

## False leads (do not repeat)
- Code footprint / "tiering explosion": the original also holds 653 MB; the earlier CHANGELOG wording "explosion" is wrong in that respect. The region count is demand translation of distinct pcs (`not_trans ~= lite`, ~58 B of guest code per region, speculation <1%), not re-translation or speculation. An all-switches-off run (73 post-0131 switches) grew the same (lite 463k at 30 s).
- The 512 MB cap (0149): real cliff (8.7 fps when hit), but not the cause of 21.2 fps without it. Fixed separately (cap 1024 MB, back-off near the cap: 0222/0224).
- Background threads (NativeThread shows 3.2x translated samples but they are flat; `bgthreads` agent produced no diff) and speculation (<1% of regions).
- Entry-spec (0163): explains the boot hang (likely, from reading: `LiteRelocKey` lacks entry facts), not the slowdown; the run without it is already at 21.2 fps.

## Open items
1. Build 19 (0210 only) is not measured in the game: expected to remove the 20% libberberis share (est.), not the second hot loop.
2. Second hot loop in generated code on UnityMain: 24% of the process in one 4 KB page at the start of the hot pool; no perf map exists for that run (needs `BERBERIS_TELEMETRY=detail`; `/tmp/perf-<pid>.map` lines `host size mod+off_tier_g<guestpc>`). Next step: rerun with the map, disassemble the page, map to the guest pc.
3. NativeThread: 3.2x translated-code samples, cause unknown.
4. p99 frame 743 ms with trans_ms=0: cause unknown.
5. Round-4 diffs (0211-0225) unbuilt and unmeasured; several overlap (conflict list at the end of PATCHES-additions.md). Their gains are estimates from the code, except where tied to a profile figure above.
6. Test debt of the merge: 4033 of 4102 host tests pass; about 45 heavy-tier FP estimate baseline failures, ~11 x86-vs-ARM default-NaN sign failures, HltDeliversSigtrap; no host tests exist for the IC IVAU direct call (0225).
7. Entry-spec boot hang: fix (0223) unverified in the game.

## Result of build 20 (2026-12-02, mp100, Endfield spot, same method)
Build 20 = build 19 (0210) + round-5 merge (diff `patches/binary_translation_lite/history/binary_translation-build20-round5-on-build19.patch`; full tree diff `binary_translation-full-merge-build20-vs-0100-0130.patch`). Library sha256 2744f8fd...; host tests 4033 of 4102 pass (same 69 failures as build 18).
| Run | fps (8 dumps) | Notes |
|---|---|---|
| build 20, ENTRY_SPEC=off, cap 0, game 30 fps limit ON | 29.90 | limited by the game's own 30 fps cap, so not comparable with an uncapped number |
| build 20, ENTRY_SPEC=off, default cap 1024 MB, limit OFF | **43.38** (43.13-43.63) | p50 22 ms, p99 25 ms, max 57 ms; pool 567 MB, cap never reached |
| original 83126a8b, limit OFF | **34.65** (34.50-34.81) | |
| build 20, ENTRY_SPEC default (on) | does not boot | `libc++abi: __cxa_guard_acquire failed to acquire mutex` twice right after "Initialized Berberis"; 0223 did not fix it |
- The 21.2 fps and 29.3-29.9 fps figures above were taken with the game's 30 fps limit on (they were never an uncapped speed). The slowdown of the full merge was real (21.2 < 30), and it is gone: uncapped, build 20 is about 25% faster than the original.
- `perf stat` 10 s (limit on): IPC 1.04, 98.3 G instructions, 94.8 G cycles (full merge before: 226.7 G instructions).
- Which of the build-19/20 changes gave the gain was not separated by A/B (0210 Predecessors dedupe, stalls, r15 mode 0, huge pages on the write alias, inline BL push, straight-line tiering). Switches to bisect: see CHANGELOG 2026-12-02.
- Still open: entry_spec (0163) boot hang; the second hot page and the NativeThread overhead were not re-profiled on build 20.
