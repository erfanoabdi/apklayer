#!/bin/sh
# fgsim: frame generation's scheduler (bridge/shell/framegen.c + framegen_clock.c, the real files) on a simulated clock: a display, a GPU and a game.
#   tests/bench/fgsim/run.sh <meson build dir> [VAR=value...]   e.g. run.sh b SIM_MODE=combat SIM_HZ=100
# The build dir supplies the generated Wayland protocol headers. Knobs: SIM_MODE steady|combat|burst (uneven 18-30 fps with stalls), SIM_FPS and SIM_DJ (steady: its frame-time spread, 0.02),
# SIM_HZ, SIM_SECS, SIM_SEED, SIM_FIRST / SIM_OTHER (a pair's first / other picture's GPU ms), SIM_COPY (a frame alone), SIM_RENDER / SIM_RJ (frame arrival after its content
# time, ms, and its jitter), SIM_SIG (combat's frame-time spread); SIM_STILL (s: moves so long, then stands still so long; SIM_MODE=steady SIM_HZ=180 SIM_FPS=30 SIM_STILL=6 SIM_SECS=60 must end with "back-offs 0"),
# SIM_FPS2 / SIM_ALT (steady: SIM_FPS for SIM_ALT s, then SIM_FPS2 for as long, in turn), SIM_WALK (0.1: the rate wanders between SIM_FPS and SIM_FPS2 by about 10 % a second), SIM_HITCH (then: 50 ms hitches a second),
# SIM_LIGHT (0.6: the cheaper pictures of fgc_light cost so much of the others; "cheap" is the share of the time they were on), SIM_OBJ (ms the search for small objects adds to a full picture),
# SIM_LOAD (GPU times x so much, from SIM_LOAD_AT = 4 s for SIM_LOAD_S = 4 s), SIM_PJ (s: the display's phase jumps half a refresh so often), SIM_FAIL (that draw fails, and SIM_FAILS - 1 = 0 more after it: framegen must be on again 2 s, 8 s, ... later),
# SIM_LATCH (ms: a commit made less than so long before a refresh shows one later), SIM_CB (ms: the spread by which frame callbacks come late, as KWin's do when a commit comes mid-refresh),
# SIM_CJ (ms: the compositor composes and calls back this unevenly round its refreshes; the hidden KWin of a loaded PC: 2 to 3), SIM_SKIP (%: refreshes it lets go by), SIM_PASS (ms: the neural pass on each frame, no picture can be drawn while it runs),
# SIM_BUSY (ms: another program's pass holds the GPU so long, every SIM_BUSYP = 16.7 ms: our draws and the game's frames wait for its end),
# SIM_MODE=burst (SIM_BN = 2 frames SIM_BD = 8 ms apart, then SIM_GAP = 3 s idle, SIM_BUFS = 8 app buffers): how long the last frame of each takes to the screen,
# SIM_STEPS=60,30 or 60@120,60@240 (the game's rate and the display's, in turn, SIM_STEP_S = 8 s each; per phase its first second and the rest, and when the stride settled),
# SIM_GAME (ms: a game that fills the GPU and that our pictures share it with, in place of SIM_MODE's; its knobs SIM_SCHED, SIM_G*, SIM_RING: gpu.h; old against new over a table of cases: overload.py),
# SIM_PROMPT (ms: a compositor with nothing to show takes a commit at once and calls back so long after it, as KWin does),
# SIM_SAYS (the rate the output claims, where the display runs at another), SIM_TRACE (a file: the content's place on screen per refresh); APKLAYER_FRAMEGEN (2, 4 or 6, default 4). Prints stills and skips of the motion on screen, then the work: pictures drawn, never shown, late, commits.
set -e
B=$1; shift
D=$(cd "$(dirname "$0")/../../.." && pwd)
OUT=${TMPDIR:-/tmp}/fgsim.$$
cc -O1 -DHAVE_SHARPEN -I"$D/bridge/shell" -I"$B/bridge/shell" $(pkg-config --cflags wayland-client) -o "$OUT" "$D/tests/bench/fgsim/fgsim.c" \
   "$D/bridge/shell/framegen.c" "$D/bridge/shell/framegen_clock.c" -lm
env APKLAYER_FRAMEGEN=${APKLAYER_FRAMEGEN:-4} APKLAYER_FRAMEGEN_DEBUG=0 "$@" "$OUT"
rm -f "$OUT"
