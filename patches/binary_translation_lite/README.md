# binary_translation_lite: the lite-translator series (rounds 7 to 14)

257 patches (`git format-patch`, one per commit of the working copies `m7`..`m13`) that turn the merged lite-translator tree of build 22
into the source of build 37 (libberberis_arm64 + proxy libs): captured rounds 7 to 14 (build 23 merge, cap/predictors/tiering, cold split,
quiescence, recovery tables, atomics, round-10 fixes, boot-crash diagnostics, round 12 and 13 overhead fixes, the round-14 diffs).

* Paths are relative to `frameworks/libs/binary_translation` (`git apply` / `git am` there, in file-name order).
* Base = the working-copy commit `e3ca829` (tree of build 22: patches 0001-0208 of `patches/aosp/frameworks/libs/binary_translation`, the
  0209-0230 changes and rounds 1 to 6 that are only in `docs/wip/binary_translation-*.diff`). The series is NOT in `patches/aosp/...`, because
  `patches/apply` would stop on a tree that does not have that base. Checked: `git am` of all 257 onto `e3ca829` gives exactly the tree of the
  final working copy (same tree hash `672d1a41`).
* The default-ON switches of round 12/13/14 are listed in `docs/PATCHES.md` ("binary_translation rounds 12-14"); `BERBERIS_YIELD_PAUSE` and
  `BERBERIS_LITE_NEON_EXTRA` are default OFF. Unit tests ran on mp100 for build 33 only (65 known baseline failures, 0 new).
* Build the proxy libs together with libberberis_arm64: `libberberis_proxy_*.so` read `ThreadState` offsets (a stale proxy crashed the boot
  of builds 24-32); patch r12 `statelayout` adds an ABI hash check that aborts with a message.

## 0258 on: performance fixes of 2026-12-04, UNBUILT

Made against the reconstructed build 37 tree (`abefbe2b` + patches 0001-0099 + this series 0001-0257, tree `672d1a41`) and checked there
with `git apply --check` in order. **No berberis library has been built or run with them.** Each has a switch that restores the old code
(environment variable, or the property in brackets where one exists).

| Patch | Change | Switch | Checked |
|---|---|---|---|
| 0258 | translation cache tables: 4 MB memfd regions (8 MB shmem per process, was 128 MB) | `BERBERIS_TABLE_SMALL=off` (`berberis.table_small`) | real header + memfd code on the host: construction 7-9 ms, was 110-204 ms |
| 0259 | guest map shadow scanned and cleared a 64-page word at a time | `BERBERIS_SHADOW_WORDS=off` (`berberis.shadow_words`) | real file and its test on the host (gtest shim): 32 GiB scan 6 ms -> 0.1-0.3 ms, clear 14 ms -> 0.2-0.3 ms |
| 0260 | proxy libc free check: arena heaps in a direct-mapped table, not a 64-entry list (module `libberberis_proxy_libc`) | `BERBERIS_ARENA_TABLE=off` | lookup cut out on the host: 96 heaps 395 ns -> 4 ns per check, no more mincore |
| 0261 | arm64 guest: a thread reaching a pc under translation interprets a block instead of spinning | `BERBERIS_TRANSLATING_INTERP=off` (`berberis.translating_interp`) | only the new file compiled; not run, not measured |

## 0262 on: translation and translated-code overhead

Built for gsi_x86_64 with 0270-0271 on the server (2026-12-04, CHANGELOG "Build log"): host suite 66 failures before and after, the same names, new tests pass. Not run in any app or game. The paragraph below describes the checks made before that build.

Made against the build server's working tree of 2026-12-04 (build 37 + 0258-0261); `git apply --check` and apply in number order on a fresh
copy of the server's `cpu_emulation/{backend,heavy_optimizer,lite_translator}`. The device library was not built and nothing was built on
the server. Tests ran in a host test binary linked on the NVIDIA PC from the server's static libraries (clang r596125, the server's flags)
with the lite translator, heavy optimizer, backend and arm64 runtime sources of this tree recompiled: unchanged relink 4359 tests, 70
failures; with 0262-0264 4369 tests, the same 70 failures, none new.

| Patch | Change | Switch | Measured (Ryzen 5 5600, host binary) |
|---|---|---|---|
| 0262 | lite (default tier): in-region loops keep the mapped vector registers in XMM across the back edge | `BERBERIS_LITE_XMM_LOOP=off` (`berberis.lite_xmm_loop`) | DigitalisBench neon, lite-translate-or-interpret: 2008 -> 3157 Mips; int, mem, fp, syscall unchanged |
| 0263 | heavy tier (two-gear): the local guest-context optimizer visits the mapped CPU-state slots, not all 816 | `BERBERIS_HEAVY_CTX_SLOTS=off` (`berberis.heavy_ctx_slots`) | 2687 functions of the arm64 libicui18n.so: same host bytes, heavy compile time 1490 -> 1201 ms |
| 0264 | lite: the XMM planner counts the read of an accumulating form's destination (needs 0262 to pay off) | `BERBERIS_LITE_XMM_ACC=off` (`berberis.lite_xmm_acc`) | FMLA reduction loop (temporary kernel): 1698 -> 5520 Mips with 0262; this switch off 1702 |

## 0272: huge pages for the translator under the guest's THP disable

Built for gsi_x86_64 with 0288 on the rebuilt server tree (2026-12-05, CHANGELOG "Build log"): `libberberis_arm64.so` f165e250; host suite: the same 66 failures as before, new tests pass; not run in any app.

Made against the eight files as copied from the server's tree (build 37 + 0258-0264 + 0270-0271) on 2026-12-05; the tree was lost before it
could be built (CHANGELOG). Tested locally only, with older headers (CHANGELOG).

| Patch | Change | Switch | Checked |
|---|---|---|---|
| 0272 | THP=always hosts: the guest's `PR_SET_THP_DISABLE` stays, but is cleared while a code region is created and fully populated or a dense-table chunk is filled | `BERBERIS_THP_GUEST=pass` (`berberis.thp_guest`); `pool` forces it | `ThpPolicy` 10/10, `ExecRegionAnonymous` 6/6 on the host; region under the flag 0 -> 4 MB huge, 32 MB table 0 -> 32 MB huge |

## 0270 on: second performance round of 2026-12-04

Built on the server with 0262-0264 (see above): no new host-suite failure, `JniEnvCacheTest` and `GuestVarStoreTest` pass there; not run in any app. Only `libberberis_arm64.so` changes, the proxy libs stay byte-identical. The paragraph below describes the checks made before that build.

Made against the server's current source (build 37 + 0258-0261) and checked on a fresh copy of it with `git apply --check` in number order.
Numbers 0262-0269 are not used by this branch. **Not built for Android, not run in libberberis or any app.** Host checks used the real source
files, linked with stubs by the clang of the ANGLE checkout (glibc, not bionic). The new unit tests sit in
`libberberis_guest_os_primitives_arm64_unit_tests` (part of `berberis_arm64_host_tests`). Build the proxy libs with the library as usual.

| Patch | Change | Switch | Checked |
|---|---|---|---|
| 0270 | JNI: each thread keeps its last JNIEnv pair; no JNI mutex, gettid syscall or map walk on a hit; JavaVM read from an atomic | `BERBERIS_JNI_ENV_CACHE=off` (`berberis.jni_env_cache`) | real `jni_trampolines.cc` on the host: behaviour checks pass before and after; ToHostJNIEnv 376 -> 2.3 ns (1 thread), 7145 -> 4.4 ns (8 threads, back to back); `JniEnvCacheTest` 5/5 |
| 0271 | proxied variables: a writable slot is stored with process_vm_writev; `/proc/self/maps` is read only for a slot that refuses it | `BERBERIS_VAR_STORE_PROBE=off` (`berberis.var_store_probe`) | real `proxy_library_builder.cc` on the host: 162 variables at 3043 mappings 79 -> 0.23 ms; `GuestVarStoreTest` 4/4 |

## 0288: third performance round (2026-12-05)

Made against the server's `cpu_emulation/lite_translator` (build 37 + 0258-0264 + 0270-0271). Built with 0272 on 2026-12-05 after a fix to its unit test (it copied a `ThreadState`, which holds atomics, and ignored a `[[nodiscard]]` result); host suite: no new failure; not run in any app. The owner (its author) OKed shipping it once it builds (2026-12-05).

| Patch | Change | Switch | Checked |
|---|---|---|---|
| 0288 | lite: no fall-through exit behind an unconditional region end; a split region keeps the jmp that ends its hot chunk | `BERBERIS_LITE_DEAD_EXIT=on` (`berberis.lite_dead_exit=on`) emits the exit again; `=trap` emits UD2 | `patch` applies; nothing else |
| 0289 | a guest's sched_setaffinity is accepted and not applied (Unity pinned ten busy threads to cpus 0-7 = 4 SMT cores on mp100) | `BERBERIS_GUEST_AFFINITY=keep` (`berberis.guest_affinity=keep`) applies it again | built 2026-12-05 for gsi_x86_64 (server 270b5767 on e58bb010; libberberis_arm64 01399324); host suite: the known 66 failures, nothing new; mp100, hello-vulkan-arm64's probe: a guest sched_setaffinity to cpu 0 reads back 16 cpus (stock and `=keep`: 1 cpu); not run in a game |

## 0290 on: perf4 round (2026-12-06/07), items 4, 5, 7 and 6 of `docs/PERF-REVIEW-2026-12-06.md`

Made and built on the build server (`gsi_x86_64 userdebug`, `APKLAYER_NATIVE_BRIDGE=arm64`) on 0289 (`270b5767`); `git am` of 0290-0303 onto
`270b5767` gives the server's tree (tree `6fd63dd6`). Each step built and the host suite run (`tests/binary_translation/run-hosttests.sh`);
after 0291 the suite has ~60 more tests (the translation-cache and hot-order tests). Final library (0303): `facb45ed`. Not run in any app.
Micro-benchmarks: `berberis_arm64_host_tests --gtest_also_run_disabled_tests --gtest_filter='Arm64LiteBench.*:Arm64AttachFastPath.*'`.

| Patch | Change | Switch | Checked |
|---|---|---|---|
| 0290 | IC IVAU invalidation cancels only the translations in flight whose span meets the range (invalidation log + range-aware cancel; was: every in-flight translation) | `BERBERIS_INVAL_TRANSLATING=all` | new cache tests; suite: known failures only |
| 0291 | the translation-cache and hot-order tests run in `berberis_arm64_host_tests` (they were in no arm64 binary) | - | they pass, except the hash test fixed by 0292 |
| 0292 | fix: the guest content hash dropped the top 13 bits of a chunk's 7th word (a rewritten opcode at offset 52 of a 64-byte chunk could revalidate a stale region) | - | 13 of 512 single-bit flips undetected before, 0 after; suite: known only |
| 0293 | settles and hot-order pulls go to the background gear-up worker, not the game thread | `BERBERIS_BG_SETTLE=off` | new bg_gearup tests; suite: known only |
| 0294 | lite fuses `ldxr; subs; stlxr` (refcount release) and the try-lock loop; the exclusive-monitor index hashes address bits 10+ | `BERBERIS_LITE_ATOMICS_FLAGS=off`, `BERBERIS_LITE_ATOMICS_TRYLOCK` (off since 0303), `BERBERIS_EXCL_HASH=off` | release sequence 8.7 -> 6.5 ns (one thread); suite: known only |
| 0295 | lite XMM map: by-element FMLA/FMUL on mapped registers; FMLS/FRECPS/FRSQRTS borrow mapped XMMs instead of dropping the region's whole map | `BERBERIS_LITE_XMM_LEND=off` | by-element FMLA x4 loop 3.44 -> 1.06 ns; FADD/FMLS loop with 8 mapped 6.38 -> 3.98 ns |
| 0296 | test fix: planner test arrays aligned (a page end cut the scan; layout-dependent failure seen in the 0295 build) | - | passes |
| 0297 | an attached thread finds its GuestThread in its pthread key (no gettid per host-to-guest call) | `BERBERIS_SYS_CACHE=off` | GetCurrentGuestThread 7.4 ns; the gettid it skips: 530 ns on the server |
| 0298 | arm64 epoll_pwait converts the returned events only (was maxevents, rewriting the guest array past them); dispatch watchdog logs at powers of two (was every 10000th dispatch) | - | new epoll test |
| 0299 | the 10 s `berberis-telemetry` line and the exit line only with `BERBERIS_TELEMETRY` set | `BERBERIS_TELEMETRY=on` prints them | builds; suite: known only |
| 0300-0302 | tests only: micro-benchmarks (disabled by default), the attach test in the arm64 binary | - | - |
| 0303 | `BERBERIS_LITE_XMM_SCALAR` and `BERBERIS_LITE_FP_FLAGS` default ON (measured, suite with each on: known only); try-lock fusion default OFF (slower uncontended: 4.4 vs 1.9 ns); `NEON_EXTRA` stays off (needs a game A/B) | `=off` / `=on` | scalar FP loop 3.48 -> 2.15 ns, FCMP loop 2.56 -> 1.15 ns; suite: known only |

## 0304 on: perf5 round, agent bt2 (2026-12-07)

Made and built on the build server (`gsi_x86_64 userdebug`, `APKLAYER_NATIVE_BRIDGE=arm64`) on 0303 (`5b821110`), one commit per patch;
`git am` of 0304-0308 onto `5b821110` gives the server's tree (`87e06c07`, tree `434d3ac9`, checked). Final library (0308): `2ae61545`. Each step was built and the host suite run (`tests/binary_translation/run-hosttests.sh`;
4467-4487 tests, 66 failed = the 65 baseline entries + `Arm64LiteCycleMergeTest.HotCycleIsOneLoop`, which fails the same way on 0303).
Not run in any app.

| patch | change | switch (old behaviour) | measured |
|---|---|---|---|
| 0304 | STLR without a fence: a per-thread `ThreadState::release_pending` byte (ABI padding, offsets unchanged) is set by STLR; LDAR/LDAXR/LDAXP fence and clear it only when set (interpreter, lite, heavy); lite knows the flag on straight-line code and at an in-region loop head | `BERBERIS_STLR_LAZY=off` | stlr loop 1.93 -> 0.53 ns, stlr+ldr 1.79 -> 0.53, stlr+ldar 1.76 -> 2.00 (the fence it needs), ldar loop 0.26 -> 0.53 (same body, loop head lost its alignment pad); SB litmus (STLR/LDAR, lite/heavy/interpreter mixes) never r0=r1=0 in 100k rounds each |
| 0305 | dense table: a settled lite region (keep-lite, settle in place) and a second-gear/heavy publish go to entry 0 of the pc's line; cap 2^19 -> 2^20 lines (64 MB) | `BERBERIS_DENSE_PROMOTE=off` (promotion only) | 1.28 M pcs: hot pcs first-probe 37.5% -> 94.1%, load 0.60 -> 0.30, overflow 8452 -> 2781 |
| 0306 | a vfork/posix_spawn child turns the lock-free thread lookup and the cached pid off only until the parent's clone returns (was: for good) | `BERBERIS_VFORK_FAST=off` | counter test; no guest posix_spawn run |
| 0307 | JNI `Call*MethodV`: va_list args to a 16-entry stack array (was a std::vector per call) | - | builds; suite |
| 0308 | proxy libraries: name -> index hash map per library for symbol interception (was a strcmp scan of the whole table per symbol) | - | builds; suite |

## 0309 on: heavy tier round (2026-12-12)

Six heavy-tier (two-gear) patches written in parallel against 0308 (`87e06c07`), applied with `git am` on the build server in order 0309-0314
(0310 needed a one-line include conflict in `heavy_differential_fuzz_tests.cc` resolved), plus three follow-ups made while testing (0315-0317).
Built `gsi_x86_64 userdebug`, `APKLAYER_NATIVE_BRIDGE=arm64`, `m libberberis_arm64 berberis_arm64_host_tests`: built at the first attempt; final
tree `f6ee5827` (tree `b423aa1d`), library `773c8858`, test binary `a1a932e3`. Host suite (`tests/binary_translation/run-hosttests.sh`, 4504 tests):
66 failed = the 65 baseline entries + `Arm64LiteCycleMergeTest.HotCycleIsOneLoop` (as on 0308). The new tests of 0309-0314 also pass with each
switch off (heavy, bg_gearup, precheck, translator and differential-fuzz suites; only the known baseline entries fail). Not run in any app.

Measured on the server (one core, `setarch -R`). Compile: `HeavyCostCalibration.DISABLED_CompileTime` (0317) over the `.text` of the arm64
`libicui18n.so`, 5692 regions (5683 translated), best of 5 rounds of thread CPU time. Run time: `DigitalisBench` in two-gear mode (cores 8-15, so
the gear-up worker runs; Mips, 3 runs). All seven switches off together: compile 543 -> 486 ms (-10.5 %), heavy host bytes 1853027 -> 1766050
(-4.7 %); Digitalis int 9560 -> 9790, branch 5465 -> 5745, call 9157 -> 9358, fp 936 -> 1989, mem 4511 -> 4831 Mips.

| patch | change | switch (old behaviour) | checked / measured |
|---|---|---|---|
| 0309 | heavy scalar FP reads of V registers are a 16-byte context get + MOVQ (was an 8-byte MOVSD load): the loop pass keeps a scalar FP accumulator in an XMM, the local pass forwards a V write to the next scalar read | `BERBERIS_HEAVY_SCALAR_GET16=off` (`berberis.heavy_scalar_get16`) | Digitalis fp 937 -> 1988 Mips (two-gear was below lite's 1677, now above); compile same (492 ms), +458 host bytes; new loop/forwarding/fuzz tests pass |
| 0310 | heavy CSEL/CSINC/CSINV/CSNEG, CCMP/CCMN, FCSEL, FCMP/FCMPE/FCCMP without basic blocks or branches (CMOV; FCMP NZCV word built with three CMOVs, lite 0227) | `BERBERIS_HEAVY_CMOV=off`, `BERBERIS_HEAVY_FCMP_CMOV=off` | compile 507 -> 493 ms (CMOV), host bytes -6389 (CMOV) and -4222 (FCMP); Digitalis unchanged (no CSEL in its kernels); fuzz vs interpreter, all 16 conditions, FCMP specials: pass |
| 0311 | heavy direct exits are RegionChains chain sites (lite's chainable exit, patched to a jump once the target is published) | `BERBERIS_HEAVY_CHAIN=off` (`berberis.heavy_chain`) | host bytes -76997 (-4.2 %), compile 502 -> 493 ms (emit); Digitalis unchanged (loop kernels); HeavyChainExit tests pass |
| 0312 | heavy backend: RegLifetimeCounter, DefMap and ContextAccessInfo reset only the entries a block set (were vreg-sized clears per block); CheckMachineIR finds blocks by id | `BERBERIS_HEAVY_SPARSE_TABLES=off` | same bytes (hash equal); compile 525 -> 493 ms (-6 %: check1+check2 63 -> 21, local 221 -> 167, fold 145 -> 88 ms) |
| 0313 | heavy LL/SC idiom fusion on by default; the pre-check no longer sends fusable LDXR/STXR regions to lite; bitmask-immediate and ADDS/SUBS forms | `BERBERIS_HEAVY_ATOMICS=off` (`berberis.heavy_atomics`); sub-forms follow `BERBERIS_LITE_ATOMICS_LOGIMM`/`_FLAGS` | heavy_llsc tests (NZCV vs interpreter) and precheck test pass; not measured (no LL/SC in the bench corpus as compiled here); compile cost on Unity titles needs a game A/B |
| 0314 | gear-up: a region already queued on the worker re-arms its counter and leaves (lock-free pending set) instead of running the whole threshold handler | `BERBERIS_BG_PENDING_FAST=off` (`berberis.bg_pending_fast`) | Digitalis two-gear branch 5460 -> 5750, mem 4515 -> 4820, int 9540 -> 9730, call 9110 -> 9345 Mips; with the worker starved (bench pinned to one core) 1600 -> 9400 Mips branch |
| 0315 | test fix: FCSEL never branched, so it stays flat with `BERBERIS_HEAVY_CMOV=off` | - | the test passes with the switch off |
| 0316 | the "keep the longer lite candidate" rule of 0314 required a scorable lite candidate, which a region ending in RET/BL/BR never is: it never fired and its test failed. Condition dropped; the rule is opt-in now (moves regions from heavy to lite, unmeasured in games) | `BERBERIS_GEARUP_LITE_LONGER=on` enables it | test passes |
| 0317 | test: `HeavyCostCalibration.DISABLED_CompileTime` (heavy compile time, host bytes and their hash over a raw code corpus) | - | used for the numbers above |

Seen on the way, not fixed: in two-gear the heavy code of Digitalis branch and mem loops runs at 5750 and 4830 Mips, against 14700 and 12560 in
lite-only mode (`BERBERIS_MODE=lite-translate-or-interpret`); heavy wins on neon (7270 vs 2880) and now fp (1988 vs 1677).

## 0318 on: heavy tier round 2 (2026-12-12)

Ten heavy-tier (two-gear) patches written as one stack against round 1 (0318-0327), applied with `git am -3` onto `f6ee5827` (0317) on the
build server without conflicts (the stack's scalar-get16 rebase was dropped: 0309 is that patch), plus five made while testing (0328-0332).
Built `gsi_x86_64 userdebug`, `APKLAYER_NATIVE_BRIDGE=arm64`, `m libberberis_arm64 berberis_arm64_host_tests`; final tree `cac6e509`, library
`f7ae255c`. Host suite in place (`out/`, the corpora sit next to the binary; 4797 tests): 66 failed = the 65 baseline entries + `HotCycleIsOneLoop`
(as 0308). Fault matrix (memory fuzz, region replay of 5602 heavy regions dumped from `libicui18n.so`, differential fuzz, loop-context,
chain, IC, host-call, LL/SC, scalar-get16, the new fault fuzz, sink, regalloc and local-context tests) with all switches on, `PUT_SINK`
off, `SPILL_WEIGHT` off, both off, `GLOBAL_CTX_LOOPS` off, `LIVE_PRUNE` off: only baseline entries fail, plus one replay region
(`adrp; mov; add; ldr x1,[x1,#0x1d8]; bl`) that round 1's binary reports the same way. Not run in any app.

Measured on the server (AMD EPYC 9454P). Run time: `DigitalisBench` two-gear on cpus 8-15, median of 3 runs, Mips; compile: `DISABLED_CompileTime`
over the `.text` of the arm64 `libicui18n.so` (5692 regions) on cpu 7, best of 5 rounds. Other jobs ran on other cores during the compile runs,
so the ms are comparable only within this table. Round 1 (its test binary): int 9782, branch 5735, call 9355, neon 7270, fp 1989, mem 4825.
All round-2 switches on: int 9703, branch **9718**, call 9349, neon **7770**, fp 1981, mem **6700**; compile 939 ms, 1783161 host bytes. All round-2
switches off: branch 5760, mem 4945, neon 7092; compile 850 ms, 1766050 bytes (the same bytes as round 1). Lite only
(`BERBERIS_MODE=lite-translate-or-interpret`): branch 11743, mem 12538, neon 2880, fp 1678.

| patch | change | switch (old behaviour) | checked / measured (that switch off, vs all on) |
|---|---|---|---|
| 0318 | backend hygiene: O(1) worklist membership in ContextLivenessAnalyzer, id lookup in PlaceBlocksBeforeBranchTargets, CheckSuccessorNode edges initialised (UB fix) | `BERBERIS_HEAVY_SPARSE_TABLES=off` (shared with 0312) | new tests pass; compile only |
| 0319 | loop-depth and use-count aware spill weights (8^min(depth,3) per access), spill slot allocated lazily and reused | `BERBERIS_HEAVY_SPILL_WEIGHT=off` | no Digitalis change (936 ms, -16 bytes); fault fuzz and replay pass on and off |
| 0320 | the local context pass forwards register mappings into single-predecessor blocks inside loops | `BERBERIS_HEAVY_GLOBAL_CTX_LOOPS=off` | no Digitalis change; fuzz/replay pass on and off |
| 0321 | in-region loop heads aligned to 32 bytes | `BERBERIS_HEAVY_LOOP_ALIGN=off` | branch 8396 off (+16 % with it), +1895 bytes |
| 0322 | recovery blocks and forward out-of-region B.cond exits laid out after the hot body (second MoveColdBlocksToEnd after allocation) | `BERBERIS_HEAVY_COLD_LAST=off` | mem 4468 off (+50 % with it), 83870 bytes fewer |
| 0323 | a guest-register PUT overwritten later before any read is sunk into the recovery blocks of the faulting accesses in between | `BERBERIS_HEAVY_PUT_SINK=off` | Digitalis unchanged; +13161 bytes, +16 ms compile; fault fuzz (0329) and replay pass on and off, also with 0319 off |
| 0324 | register-offset LDR/STR as one `[base+index*scale]` access (lazy TBI unmasked, shift <= 3); ADD (extended register) as extend + LEA | `BERBERIS_HEAVY_ADDR_FOLD=off` | -1399 bytes; fault fuzz passes on and off |
| 0325 | a bail exits through a chainable direct exit at the bail pc | `BERBERIS_HEAVY_BAIL_CHAIN=off` | branch 8390 off (the bench region ends in a bail): +16 % |
| 0326 | BL and tail B to a wrapped libc leaf take lite's direct host call (0164) | `BERBERIS_HEAVY_HOST_CALL=off` | HeavyHostCall tests pass; not in the bench corpus |
| 0327 | heavy BR/BLR/RET exits use lite's 2-way patched inline cache (0150) | `BERBERIS_HEAVY_IC=off` | +86654 host bytes (+5.1 %) for the IC sites; Digitalis unchanged (no BR in its loops) |
| 0328 | test wiring: the backend unit tests of both heavy rounds (and the MachineIR corpus they link) run in `berberis_arm64_host_tests` | - | 10 backend test files now run in the arm64 suite |
| 0329 | test: `Arm64HeavyFaultDifferentialFuzz`: regions with one access off an unmapped base run heavy with a SIGSEGV handler that continues at the recovery code, state compared with the interpreter stopped at that access; straight and loop shapes, lazy TBI off and on | - | 12000 cases per configuration, 0 divergences with every switch above on or off |
| 0330 | diagnostic test: `HeavyDump.FromEnv` writes the heavy host code of a region; `BERBERIS_DUMP_RUN=<x0>` times it against the lite code of the same region | - | used for the gap diagnosis below |
| 0331 | test fixes: `Arm64HeavyCtxSlots` compares two compiles with the IC off (IC entry addresses differ per compile); `LimitRegisters` checks its riscv64-only SIMD half only in the riscv64 build | - | both pass |
| 0332 | after RemoveDeadCode, a fresh liveness analysis shrinks the blocks' live_in/live_out lists (RenameVRegs wrote them before the context passes deleted PUTs) and RemoveDeadCode runs again: the LAHF+SETO of every fused compare-and-branch whose NZCV store was deleted goes | `BERBERIS_HEAVY_LIVE_PRUNE=off` (`BERBERIS_HEAVY_SKIP=prune`) | branch 5777 off -> 9718 on (+68 %); heavy branch code alone 6.35 -> 3.17 ms per 3M iterations (lite: 3.17); compile +52 ms (+6 %) |

The heavy-vs-lite gap of round 1 (branch, mem), timed with `HeavyDump.FromEnv` and `BERBERIS_DUMP_RUN=3000000` (the code alone, no gear-up):
branch heavy 6.35 ms vs lite 3.17 ms before 0332, equal after it; mem heavy 4.50 ms vs lite 2.64 ms. What remains in mem, from the objdump of
both: about three register copies per load/store pair (34 x86 instructions per iteration against lite's 14; `RenameCopyUses` is compiled out
for the arm64 frontend's non-SSA IR and the allocator does not coalesce them), and the NZCV word packed and stored on every back edge through
an out-of-line block (a second taken jump per iteration), because the loop context pass never keeps the flags slot in a register (an older
comment there ties that to blank frames in Unity titles). The rest of the bench gap (mem 6700 two-gear vs about 6670 for the heavy code alone,
branch 9718 vs 11350) is gear-up timing: the bench invalidates the range on each of its 5 runs.

## 0333 on: heavy tier round 3 (2026-12-12)

Round 3's series (7 patches made on the round-2 tree with its test wiring, never built by its authors) plus the region-replay test fix, applied
with `git am -3` after 0332 on the build server; two fixes made while testing (0340, 0341). Round 3's first patch, a global DCE with pruned
live sets, is not applied: it is the same pass as 0332 (same function name, same algorithm), so there is nothing left for it to remove.
0334's code_gen.cc and Android.bp hunks were applied by hand (its base had that DCE next to them); its test is in both test lists.
Built `gsi_x86_64 userdebug`, `APKLAYER_NATIVE_BRIDGE=arm64`; final tree `c11c5246`, library `e84e4db6`. Host suite in place (4824 tests):
66 failed = the 65 baseline entries + `HotCycleIsOneLoop` (as 0308). Fault matrix (as in "0318 on", region replay of 5602 regions dumped
from `libicui18n.so`) with all switches on and with each round-3 switch off (7 configurations): only the baseline entries fail (2 SIMD memory
fuzz, 2 FP differential fuzz); replay 0 divergent of 5076 replayed in all 7 (the replay fix 0339; before it one region diverged in every
build); fault fuzz 0 of 12000 in all 7. Not run in any app.

Measured as in "0318 on" (test binary b7, `measure.sh`, median of 3 rounds; `DigitalisBench` two-gear on cpus 8-15, Mips; compile on cpu 7).
All round-3 switches off together give round 2's code (1783161 host bytes, same as "0318 on"): int 9702, branch 10156, call 9334, neon 7798,
fp 1983, mem 6705; compile 934 ms. All on: int 9530, branch 10691, call 9355, neon 7849, fp **2524** (+27 %), mem **11403** (+70 %); compile
**835 ms** (-11 %), 1714263 host bytes (-3.9 %). Lite only: branch 13038, mem 12565, fp 1678, neon 2883. Each switch off alone (vs all on):
`PLACE_KEEP_COLD` branch 8939; `COPY_FWD` mem 7460, compile 906 ms, +24421 bytes; `CMP_NODEF` mem 11075, +6928 bytes; `NZCV_DEAD` mem 9712,
+38311 bytes; `FP_NOMERGE` fp 1984; `JOIN_CTX` no bench change; `LIVE_PRUNE` (0332) no bench change and compile 790 ms (-45 ms): with 0336 the
flags stores that 0332 removed are no longer emitted, so 0332 now only costs compile time here (left on; not checked on game code).

| patch | change | switch (old behaviour) | checked / measured |
|---|---|---|---|
| 0333 | PlaceBlocksBeforeBranchTargets keeps the cold tail of 0322 apart (no moves of or into cold blocks) and sinks a loop-exit block that falls out of a latch to the end, so the back edge falls through | `BERBERIS_HEAVY_PLACE_KEEP_COLD=off` | 2 layout tests; P_KEEP_COLD |
| 0334 | same-block forwarding of single-def GReg64/XMM copies (not in any live set, pure uses, source not redefined before the last use), in the arm64 (non-SSA) branch where `RenameCopyUses` is compiled out | `BERBERIS_HEAVY_COPY_FWD=off` (`BERBERIS_HEAVY_SKIP=cfwd`) | 8 tests; P_COPY_FWD |
| 0335 | CMP/TST (Rd = XZR) as flag-only CMPQ/CMPL/TESTQ/TESTL on the sources, without the copy+copy+SUB | `BERBERIS_HEAVY_CMP_NODEF=off` | 4 frontend tests; P_CMP_NODEF |
| 0336 | guest NZCV liveness in the heavy frontend (lite's scan moved to the shared `nzcv_scan.h`, lite unchanged): no NZCV store for a setter whose flags are overwritten before any reader, the store tail of a fused B.cond only on the side where NZCV is live, the ReadFlags gone when both sides are dead (back edge included). The installed guest size grows to max(stop_pc, scan end) - pc | `BERBERIS_HEAVY_NZCV_DEAD=off` | 6 tests; P_NZCV_DEAD |
| 0337 | scalar FADD/FSUB/FMUL/FDIV/FNMUL and the FMADD family (S, D) read the first operand (Ra) with zero upper lanes and store the result with one MOVDQA, without the PXOR+MOVSS/MOVSD merge; the FMA accumulates into the Ra temp | `BERBERIS_HEAVY_FP_NOMERGE=off` | 5 loop-context tests (failed before 0340); P_FP_NOMERGE |
| 0338 | non-loop join blocks inherit the context mappings all predecessors agree on, through copies on the incoming edges | `BERBERIS_HEAVY_JOIN_CTX=off` | 2 tests; fault fuzz, memory fuzz and replay clean on and off; P_JOIN_CTX |
| 0339 | test: `HeavyRegionReplay` keeps its buffers out of ADRP reach of the replayed code | - | replay 0 divergent (was 1 region) |
| 0340 | fix of 0337: the second operand is read upper-zero too. The assembler encodes VADDSS/VMULSS/VADDSD/VMULSD with the sources swapped when that gives the 2-byte VEX prefix (`insn_def_x86.json` "optimizable_using_commutation"), so the result can carry the second operand's upper lanes; for S, bits 32-63 of the second operand reached Vd (host code `vaddss %xmm7,%xmm8,%xmm7`, xmm8 = s16). D unchanged (both gets zero 64-127), S: PXOR+MOVSS instead of MOVQ | (with 0337) | `ScalarFpDirtyUpperLanesNoMerge(Get16Off)` pass |
| 0341 | test: the fault fuzz does not compare NZCV for a run that faulted with 0336 on | - | see below |

Checked for 0336 (the round's loud risk): every user of a translation-cache entry's `guest_size` is a range check (invalidation, the low-slot
table, RegionChains sources and published ranges, the content hash) or a gear-up feature; lookup is by exact entry pc, so a wider span only
makes invalidation more conservative (code written into the scanned bytes after stop_pc drops the region too). Lite 0193 keeps its own span.
The fault fuzz diverged with 0336 on (268 / 3000 straight, 702 / 3000 loop), 0 with it off; every first divergence was NZCV only: 0336 counts
plain loads and stores as non-readers (lite 0131's rule), so a fault between two setters leaves the stale NZCV in the context, by design and
as in lite. 0341 skips only that compare (registers, v0-v31, memory, pc and NZCV at exits still compared): 0 divergences.

DUMP_RUN of the heavy code alone (b6, ms per 3M iterations, `HeavyDump.FromEnv` with `BERBERIS_DUMP_RUN=3000000`; lite: mem 2.63, branch 3.17):
all on mem 2.64, branch 3.17; `NZCV_DEAD` off mem 3.03, branch 2.38; `COPY_FWD` off mem 3.97, branch 2.64; `PLACE_KEEP_COLD` off branch 3.98;
`CMP_NODEF` off as all on; `LIVE_PRUNE` off branch 2.49. Mem now equals lite. Branch: with everything on, the heavy loop is the same code as
lite's, and both run slower than the more spread-out variants with a switch off: 5 branches in 64 bytes on this EPYC 9454P.

Leads for a later patch (not applied):
- A separate agent found that making the in-loop successor of the exiting B.cond the fall-through is worth about 0.3 ns per iteration on
  k-branch (1.33-1.59 -> 1.06 ns).
- A default-off patch that keeps NZCV in a register across loops (the loop pass never maps the flags slot) is in the lead's scratchpad
  (`nzcv-loop-patch`), not applied.

## 0342 on: heavy tier round 4 (2026-12-12/13), two-gear the default

Round 4: 20 agents, one topic each, each on its own clone of the round-3 tree (`c11c5246`), four builds at most through one queue on the
build server, timing on the lead's PC (Ryzen 5 5600, Zen 3) and mp100. Their 78 commits were applied with `git cherry-pick -x` in the order
of this list. Conflicts were resolved by hand where two agents touched the same code:
- 0349 and 0343 both rewrote LivenessAnalyzer: both are kept (0349's sparse analyzer, 0343's word scan for its fallback).
- 0351 and 0346 made the same forwarder change: 0346's is kept.
- 0358 (cross-block copy forwarding) edits live sets, so 0351's reuse of the access counts is off while it is on (the counts are taken
  again before each round).
- 0393's fixed-register guard is combined with 0358's cross-block forwarding.
- 0392 and 0399 fixed the same read-flags copy-chain bug: 0399's switch (`BERBERIS_HEAVY_RFLAGS_CHAIN`) is the one.
- 0387 and 0397 fixed the same interpreter fixed-point conversions: 0387's code (also XZR, one rounding) with 0397's tests.
- 0398 is 0362's vector UCVTF again: 0362's code, 0398's test under `BERBERIS_HEAVY_NEON_OPS`.
- 0391 made decline tests out of frontend tests whose instructions 0362 now translates exactly: those keep 0362's value checks, and
  `FrecpsFrsqrtsVector` expects translation while `NEON_RECIP` is on.

Two patches were made while testing:
- 0422: removes the device CPU profiles (`berberis.cpuinfo`, 0020/0021/0086): the owner removed every Pixel identity from apklayer the same day.
- 0424: the guest CPU is a Cortex-A76 r4p1 in /proc/cpuinfo and MIDR_EL1 alike (owner). Before, /proc/cpuinfo said A55 and MIDR_EL1 said A53.
- 0425: `berberis.heavy_shadow` on by default (heavy BL/BLR/RET keep the lite shadow stack; `=off` disables) and the gear-up threshold `GearUpMinInsns` 6 (was 20). Endfield on mp100: 52.0 -> 58.1 fps with framegen, 60 (cap) without. Host suite and fault matrix (three configurations) only baseline failures.
- 0426: `berberis.ret_drain` on by default (`=off` disables): after a return-stack resync the stub pops the host RSB entries of the discarded frames. Endfield on mp100 with 0425: 48.6 -> 51.1 fps (heavier preset, no framegen). Host suite and fault matrix with it on: only baseline failures.
- 0427: `berberis.lite_inline_cont` on (BL and BLR) by default (`=off` disables): a call's continuation stays in the caller's lite region. Endfield on mp100 with 0426: 51.1 -> 51.9 fps. Host suite and fault matrix (with the lite suites) with it on: identical failure lists to off.
- 0423: fixes 0379 with 0415. The loop-head flush lowered a parked cell, and after 2^31 iterations such a loop would have left at every back
  edge. `SettleUncount.ParkedRegionStopsCounting` caught it.

Built `gsi_x86_64 userdebug`, `APKLAYER_NATIVE_BRIDGE=arm64`; final tree `19de85a3` (0427), library 4759936 bytes, sha256 `591ff1a4` (0426: `90d46f60`, `df13f1b4`; 0425: `0f0cf06f`, `004a013b`; 0424: `270548b0`, `be08d12b`).

Checks:
- Host suite (4929 tests): 43 failed. That is 42 baseline entries plus `HotCycleIsOneLoop` (known since 0308); 23 old baseline entries now
  pass (0391's decline tests, 0362).
- Fault matrix (`~/r4/matrix.sh`, with the new suites `Arm64HeavyRegionFuzz`, `Arm64HeavyFaultSimdFuzz`, `Arm64HeavyAsyncSignal`,
  `Arm64HeavyInlineLeafFuzz`, `Arm64HeavyInlineFarTest`, `Arm64HeavyJumpTableTest`, `Arm64HeavyNeonExact`, `Arm64HeavyNzcvLoopRun`, `HeavyFp`),
  run three ways: all on, every round-4 switch off, and the four opt-ins on. In each, only `LoopRegionsSimdWide` and `FpSimdFiniteSweep` fail
  (baseline); replay is 0 divergent of 5076; fault fuzz is 0 diverged.
- Every agent also ran the matrix with its own switches on and off, and the suite, on its own build.
- Not run in any app.

DigitalisBench two-gear, lead's PC (`~/r4-bench/bench.sh`, test binary i2 = this series without 0422/0423, medians of 3, Mips; compile over
the icu corpus on cpu 5):

| configuration | int | branch | call | neon | fp | mem | heavy bytes | compile |
|---|---|---|---|---|---|---|---|---|
| round 4 default | **13128** | 14303 | **15280** | **9560** | **2593** | 14203 | **1224770** | 207 ms |
| every round-4 switch off (= round 3) | 12009 | 13068 | 11046 | 9483 | 2257 | 12239 | 1714263 | 199 ms |
| lite only | 11563 | 14518 | 11132 | 3163 | 2010 | 14749 | - | - |
| + `HEAVY_JCC_RELAX=on` | 13206 | 14307 | 15355 | 9568 | 2593 | 14260 | 1195482 | 212 ms |
| + `HEAVY_LOOP_HEAD_MOD64=16` | 13170 | 14326 | 15309 | 9557 | 2595 | 14426 | 1229914 | 207 ms |

Two-gear against lite only: int +14 %, call +37 %, neon 3x, fp +29 %, branch -1.5 %, mem -3.7 %. Round 3 was -11 % on branch and -22 % on mem.

Compile times are only comparable within one binary. 0342 found that every earlier compile number was about 3x too high:
- Soong builds the host gtest libraries with -O0, and lld kept their copies of the shared templates. So the compile bench ran -O0 code
  (round 3's 768 ms is 244 ms with the link fixed).
- `libberberis_arm64.so` was never affected.

The compile passes of 0343-0351 take it from 244 to about 190 ms (same bytes). The default compile above includes the code that 0362
(NEON), 0372/0373 (inlining) and 0412 (csel-fuse) now generate.

| patch | change | switch (old behaviour) |
|---|---|---|
| 0342 | tests: the test binary links the translator libraries before the -O0 unit-test libraries (compile bench 771 -> 244 ms, same bytes) | - |
| 0343-0348 | compile-ir: liveness bit sets in 64-bit words with a reused scratch set; RenameVRegs (block, vreg) map as a hash table; the recovery-split forwarder made on demand; worklist membership by block id; the PLT probe of a host call remembered per thread (lite 0164). -21 % compile, same code | `BERBERIS_HEAVY_COMPILE_DS=off` (the bit sets have no switch) |
| 0349-0351 | compile-passes: sparse liveness (upward-exposed vregs only), context liveness on per-block gen/kill, forwarder and copy forwarding without redundant bookkeeping. -25 % compile, same code | `BERBERIS_HEAVY_SPARSE_LIVENESS=off`, `BERBERIS_HEAVY_PASS_FAST=off` |
| 0352-0356 | code-size: direct recovery points (fault handler sets rax = pc from lite's r9 table), one store-only recovery block per distinct body + a shared tail (recovery code 468693 -> 48450 bytes, heavy code -25 %); an IC site tests the pending signals once; heavy size statistics (`BERBERIS_HEAVY_SIZE_STATS=1`); branch relaxation, opt-in | `BERBERIS_HEAVY_DIRECT_RECOVERY=off`, `BERBERIS_HEAVY_IC_SIGNAL_ONCE=off`; `BERBERIS_HEAVY_JCC_RELAX=on` (off by default) |
| 0357-0358 | mem-ops: the signed offset of LDP/STP is the access displacement (22 % of icu's accesses); copy forwarding across block ends (recovery splits). mem +14 % | `BERBERIS_HEAVY_PAIR_FOLD=off`, `BERBERIS_HEAVY_COPY_FWD_XBLOCK=off` |
| 0359 | boundary: full vector values forwarded across recovery splits (jxl regions -5 %) | `BERBERIS_HEAVY_FWD_VEC=off` |
| 0360-0361 | fp: upper-bit clearing of scalar FP operands known clean is elided (`ElideFpUpperZeroing`); scalar FMAX/FMIN(NM) fast path when no operand is a NaN. fp +14 % | `BERBERIS_HEAVY_FP_ZEXT=off`, `BERBERIS_HEAVY_FP_MINMAX=off` |
| 0362-0366 | neon: FRECPS/FRSQRTS, FRECPE/FRSQRTE (FP32), UCVTF, FMAXP/FMINP, FMLS (vector) and FP16 FCVTL/FCVTN in lite's exact recipes instead of a bail (libunity regions translated whole: 336 -> 1946 of 1994; 35k-case test vs the interpreter) | `BERBERIS_HEAVY_NEON_RECIP=off`, `BERBERIS_HEAVY_NEON_OPS=off` |
| 0367-0369 | nzcv-loop: the NZCV slot may be mapped across in-region loops, opt-in (stored at every loop exit); a 16-bit NZCV get is not folded into a wider memory operand (store-forwarding stall) | `BERBERIS_HEAVY_NZCV_LOOP=on` (off by default); `BERBERIS_HEAVY_NARROW_NOFOLD=off` |
| 0370-0371 | indirect: a switch's jump-table BR dispatches inside the region (table read at compile time, exact pc compare per case, a miss takes the IC); Switch/Vcall bench kernels | `BERBERIS_HEAVY_JUMP_TABLE=off` |
| 0372-0375 | calls: short leaf callees of BL (at most 24 insns, straight-line, RET x30) inlined in heavy regions, far ones too on read-only file pages (GuestRoMap); the gear-up predictor no longer skips such regions. call +37 % over lite, callfar 1002 -> 13469 | `BERBERIS_HEAVY_INLINE_LEAF=off`, `BERBERIS_HEAVY_INLINE_FAR=off` |
| 0376-0378 | region-form: region formation follows a forward B, opt-in (compile +21 %, no run-time gain); CallLoop bench kernel | `BERBERIS_HEAVY_FOLLOW_B=on` (off by default) |
| 0379-0380 | ctr-cost: the first tier's loop counter in ThreadState (rbp-relative, renamed by Zen 2-4) instead of `dec [rip+cell]` (not renamed by Zen 4: 1.65 vs 0.53 ns per iteration), flushed at the next loop head | `BERBERIS_LITE_LOOP_COUNT_LOCAL=off` |
| 0381-0382 | switch-latency: after a publish the old lite counter is set to trip so the running loop leaves at its next back edge; a queued region is re-armed for 32 thresholds; gear-up timeline diagnostic | `BERBERIS_HEAVY_PUBLISH_KICK=off`, `BERBERIS_HEAVY_PENDING_REARM=1`; `BERBERIS_BG_TIMELINE=on` |
| 0383-0386 | gearup-policy: straight-line regions need 2000 executions, straight ones under 20 insns settle on lite (heavy compiles -44 %, worker CPU -21 % on GameLikeBench, main thread unchanged) | `BERBERIS_HEAVY_POLICY4=off` |
| 0387-0394 | fuzz-correct: interpreter fixed-point conversions per the ARM ARM; heavy DUP (general) element size; `Arm64HeavyRegionFuzz`; `BERBERIS_HEAVY_DUMP_IR`; decline tests; fixes: read-flags copy chain (wrong guest NZCV), copy forwarding of fixed-register defs (allocator abort), XMM spills and reloads whole (garbage in V registers) | `BERBERIS_HEAVY_CFWD_FIXED=off`, `BERBERIS_HEAVY_SPILL_WIDE=off` |
| 0395-0404 | replay-corpus: replay harness (interpreter leg in its own process, TBI, NaN-sign class, in-region exits); fixes: scalar UCVTF rounds once, read-flags copy chain (this switch) | `BERBERIS_HEAVY_UCVTF_S_EXACT=off`, `BERBERIS_HEAVY_RFLAGS_CHAIN=off` |
| 0405-0410 | fault-simd: LSE CMPXCHG-loop atomics recover a fault of their first load; LDADD/SWP/CAS/CASP keep their recovery through LowerSSAInstructions; SIMD/pair/structure/atomic/writeback fault fuzz; async signal in a heavy loop | - |
| 0411-0414 | int-call: copied adds of carried registers become LEA; CSEL/CSINC/CSINV/CSNEG after a setter CMOV on the host flags (csel-fuse, with its fix 0413); no MOVL before 32-bit ops; NZCV scan of 24 insns at a taken target | `BERBERIS_HEAVY_LEA_COPIES=off`, `BERBERIS_HEAVY_CSEL_FUSE=off`, `BERBERIS_HEAVY_W_NOMOVL=off`, `BERBERIS_HEAVY_NZCV_TARGET24=off` |
| 0415-0418 | settle-lite: a parked first-tier region stops counting (its counter sites jump over themselves; `test` form where the 2 bytes straddle an 8-byte word); `BERBERIS_TIERING_FORCE_SETTLE=on` diagnostic | `BERBERIS_HEAVY_SETTLE_UNCOUNT=off` (`=test`: test form only) |
| 0419-0421 | loop-layout: the in-loop arm of a B.cond that falls out of the loop is pulled up, one taken jump less per iteration; loop heads at a chosen 64-byte offset, opt-in; `BERBERIS_CALIB_CODE_OUT` | `BERBERIS_HEAVY_LOOP_FALLTHROUGH=off`; `BERBERIS_HEAVY_LOOP_HEAD_MOD64=<n>` (unset by default) |
| 0422 | no device CPU profile: /proc/cpuinfo lists the instance's online CPUs (one block each); `berberis.cpuinfo` no longer read | - |
| 0423 | fix of 0379 with 0415: the loop-head flush skips a parked cell (>= 2^30) | - |
| 0424 | guest CPU: every /proc/cpuinfo core is a Cortex-A76 r4p1 (0x41/0x4/0xd0b/1), MIDR_EL1 0x414FD0B1 in the interpreter and lite (was A55 in cpuinfo, A53 in MIDR) | - |
| 0425 | defaults: heavy_shadow on, gear-up threshold 6 guest insns (was off, 20) | - |
| 0426 | default: ret_drain on (was off) | - |
| 0427 | default: lite_inline_cont 2 (BL and BLR; was 0) | - |

Known and open:
- Heavy FADD/FSUB/FMUL/FMADD give x86's negative default NaN on invalid operands (Arm: positive). Only FDIV/FSQRT are fixed, and the fuzzers compare NaNs leniently.
- With two NaN inputs, FADD/FMUL return the second operand's payload.
- FP16 FMAXNM/FMINNM with a signalling NaN; BFDOT/BFMMLA 1 ulp.
- `FP_ZEXT` is 4 % slower on the EPYC (Zen 4) fp loop, 13 % faster on Zen 3.
- The opt-ins need a game A/B: `NZCV_LOOP` (the old Unity blank-frame report has no known cause), `FOLLOW_B`, `JCC_RELAX`, `LOOP_HEAD_MOD64`.
- `BERBERIS_LITE_PATCH_IC=4` gives Vcall +7 % (code size in games unmeasured).
- The cost model re-translates every non-loop heavy region with lite.

## 0428 (2026-12-15)

| patch | change | measured |
|---|---|---|
| 0428 | lite loop head pads up to 31 bytes to the 32 byte block (was 24; pad runs once per entry) | ldar loop (lazy on) 0.53 -> 0.26/0.30 ns; stlr loops unchanged; test binary only |

## 0429 (2026-12-26)

| patch | change | checked |
|---|---|---|
| 0429 | mem-elim (0144): a load pair whose destination is its own base leaves no fact (`BERBERIS_LITE_MEM_ELIM=off` turns the whole pass off) | new unit test fails without the fix, passes with it; host tests `Arm64*` (without HltDeliversSigtrap): 43 fail with it, 46 without, none new; Pomodorot draws; native-bridge passes (baseline and v3) |
