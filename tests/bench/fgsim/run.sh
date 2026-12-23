#!/bin/sh
# fgsim: frame generation's scheduler (bridge/shell/framegen.c + framegen_clock.c, the real files) on a simulated clock: a display, a GPU and a game.
#   tests/bench/fgsim/run.sh <meson build dir> [VAR=value...]   e.g. run.sh b SIM_MODE=combat SIM_HZ=100
# The build dir supplies the generated Wayland protocol headers. Knobs: SIM_MODE steady|combat|burst (uneven 18-30 fps with stalls), SIM_FPS and SIM_DJ (steady: its frame-time spread, 0.02),
# SIM_HZ, SIM_SECS, SIM_SEED, SIM_FIRST / SIM_OTHER (a pair's first / other picture's GPU ms), SIM_COPY (a frame alone), SIM_RENDER / SIM_RJ (frame arrival after its content
# time, ms, and its jitter), SIM_SIG (combat's frame-time spread); SIM_STILL (s: moves so long, then stands still so long; SIM_MODE=steady SIM_HZ=180 SIM_FPS=30 SIM_STILL=6 SIM_SECS=60 must end with "back-offs 0"),
# SIM_FPS2 / SIM_ALT (steady: SIM_FPS for SIM_ALT s, then SIM_FPS2 for as long, in turn), SIM_WALK (0.1: the rate wanders between SIM_FPS and SIM_FPS2 by about 10 % a second), SIM_HITCH (then: 50 ms hitches a second),
# SIM_LOAD (GPU times x so much, from SIM_LOAD_AT = 4 s for SIM_LOAD_S = 4 s), SIM_PJ (s: the display's phase jumps half a refresh so often), SIM_FAIL (that draw fails),
# SIM_MODE=burst (SIM_BN = 2 frames SIM_BD = 8 ms apart, then SIM_GAP = 3 s idle, SIM_BUFS = 8 app buffers): how long the last frame of each takes to the screen,
# SIM_TRACE (a file: the content's place on screen per refresh); APKLAYER_FRAMEGEN (2, 4 or 6, default 4). Prints stills and skips of the motion on screen, then the work: pictures drawn, never shown, late, commits.
set -e
B=$1; shift
D=$(cd "$(dirname "$0")/../../.." && pwd)
OUT=${TMPDIR:-/tmp}/fgsim.$$
cc -O1 -DHAVE_SHARPEN -I"$D/bridge/shell" -I"$B/bridge/shell" $(pkg-config --cflags wayland-client) -o "$OUT" "$D/tests/bench/fgsim/fgsim.c" \
   "$D/bridge/shell/framegen.c" "$D/bridge/shell/framegen_clock.c" -lm
env APKLAYER_FRAMEGEN=${APKLAYER_FRAMEGEN:-4} APKLAYER_FRAMEGEN_DEBUG=0 "$@" "$OUT"
rm -f "$OUT"
