# apklayer: open work

Done items leave this file. CHANGELOG has them.
Old full list: `docs/history/PLAN-2026-12-15.md`.
Parked: `docs/NOTPLAN.md`, `docs/ART-DEFERRED.md`.

## Rules
- Releases only on GitHub.
- No per-app hacks.
- Hardware only through Android's own interfaces.
- Replace a mapped library with a temp file and `mv`, never `cp`.
- No cached app processes. Always-on only for push.

## Open (in progress, 2026-12-15)
- Frame generation drops pictures on AMD and Intel.
  165-237 late pictures per 10 s (MacBook), cause not found.
- Audio, storage, VPN, USB checks on UTM.
  Groups: audio-uid, audio-backend-swap, vpn, usb-sandbox.
- Bilibili #6-#9 groups, pendingintents 25 times.
- pthread wrappers (0094) and NativeActivity test.
  Done on a branch, merging after the regression run.

## Not fixed
- AIDA64 abort at render scale 200 (needs the NVIDIA PC).
- Minecraft crash in Google's PairIP check.
