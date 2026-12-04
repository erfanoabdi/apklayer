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
