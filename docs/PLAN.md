# apklayer: open work

Done items leave this file (CHANGELOG has them). Parked: `docs/NOTPLAN.md`, `docs/ART-DEFERRED.md`. The full list before the 2026-12-15 cleanup: `docs/history/PLAN-2026-12-15.md`.

## Rules
- GitHub releases only (debs, RPMs, click, Flatpak, Arch).
- No per-app hacks. `tests/corpus/` measures compatibility.
- Hardware only through Android's own interfaces.
- Replace a mapped library by temp file and `mv`, never `cp`.
- No cached app processes. Always-on only for push.

## Open
- A package's main process can run twice (a headless component host, then the launch). Fix: split `AppHost.run` into boot and windowing, so a launch joins the running process.
- `apklayer ui`: a Compose app and a very large dump are untested.
- AIDA64 aborts at render scale 200 (berberis code pool `mmap` ENOMEM).
- Minecraft crashes in Google's PairIP check.
- Next release: 0.5.20 with `apklayer ui` (runtime bump).
