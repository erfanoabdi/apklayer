#!/bin/bash
# run-hosttests.sh: run the berberis_arm64_host_tests suite one test per process and print only the NEW failures.
#
# usage (on mp100, from ~/apklayer-merged-0100-test):
#   run-hosttests.sh LIB TESTBIN [-j JOBS] [-t SECS] [-T SLOWSECS] [-b BASELINEFILE]
#   LIB      library under test (informational: its sha256 is printed; the test binary is statically linked
#            and does NOT load it, so the binary must come from the same source tree/build as LIB)
#   TESTBIN  test binary: a path, or a bare name such as b33 (looked up in host/nativetest64/berberis_arm64_host_tests/)
#   -j       parallel processes (default 12; mp100 has 16 cpus)
#   -t       timeout per test, seconds (default 300, as one30.sh)
#   -T       timeout for the slow tests (default 900): HostFunctionWrapperTest.WrapReturnedFunction (EXPECT_DEATH,
#            forks, slow when the process is big); these start first so they overlap the rest
#   -b       baseline file (one Suite.Test per line) instead of the built-in one
# Exit status: 0 = no new failure, 1 = new failures, 2 = usage/setup error.
# Everything is kept in one mktemp dir under $TMPDIR (tests get TMPDIR there too) that is removed on exit,
# also on Ctrl-C/TERM; all children run in one process group that the trap kills. BERBERIS_* variables of the
# calling shell are unset (tests assume the switches are unset).
#
# Built-in baseline = /tmp/f23 on mp100 = failing set of build 23 (65 tests); the same set failed in builds 25 to 30
# (+ Arm64LiteInlineContTest.RegionSize in b30, fixed in 31, deliberately NOT in the baseline). Classification:
#  ENV/known-not-a-bug on mp100 (x86 hardware, not mp100 specifically): the FP estimate and half-precision family (Frecpe/Frecps/
#    Frsqrte/Frsqrts, Fmls H, Ucvtf vec, the *FpSimdFiniteSweep/FrecpsFrsqrtsVector/ScalarFpMatchesInterpreter/LoopRegionsSimd
#    fuzzers): x86 has no FRECPE/FRSQRTE estimate tables or half-precision FMA, results differ from the ARM interpreter.
#    Seen identically on the Ryzen 5600 PC (62 failures there, CHANGELOG). Lite: 47 Frecp/Frsqrt/Fmls tests, Heavy: 15 + 2 fuzz + 1 RegMapping.
#  REAL but old (present in the unmodified lite/heavy merge, not env): Arm64HeavyOptimizerFrontendTest Ldxr/Ldaxr/Stxr/Stlxr x8
#    (STXR/LDXR reservation tests of the heavy frontend: fail on every host, same list in fix/failures*.txt of builds 1-3).
#  KILLS THE PROCESS (SIGILL, rc 132): Arm64LiteTranslateRegionTest.HltDeliversSigtrap (interprets HLT, upstream bug); isolated by
#    one-process-per-test, so harmless here.
# Anything not in this list that fails is new.
set -u
J=12; T=300; TS=900; BASE=""
POS=()
while [ $# -gt 0 ]; do
  case "$1" in
    -j) J=$2; shift 2;; -t) T=$2; shift 2;; -T) TS=$2; shift 2;; -b) BASE=$2; shift 2;;
    -h|--help) sed -n '2,20p' "$0"; exit 0;;
    *) POS+=("$1"); shift;;
  esac
done
[ ${#POS[@]} -eq 2 ] || { sed -n '2,8p' "$0" >&2; exit 2; }
LIB=${POS[0]}; BIN=${POS[1]}
D=$HOME/apklayer-merged-0100-test
[ -e "$LIB" ] || [ ! -e "$D/$LIB" ] || LIB=$D/$LIB
case "$BIN" in */*) ;; *) [ -x "$BIN" ] && [ ! -d "$BIN" ] || BIN=$D/host/nativetest64/berberis_arm64_host_tests/$BIN;; esac
[ -x "$BIN" ] || { echo "no test binary: $BIN" >&2; exit 2; }
if [ -e "$LIB" ]; then echo "lib:  $LIB $(sha256sum "$LIB" | cut -c1-16)"; else echo "lib:  $LIB (not found, informational)"; fi
echo "bin:  $BIN $(sha256sum "$BIN" | cut -c1-16)  jobs=$J timeout=${T}s slow=${TS}s"
LIBS=$(dirname "$BIN"); LIBS=${LIBS%/nativetest64/*}/lib64
[ -d "$LIBS" ] || LIBS=$D/host/lib64
export LD_LIBRARY_PATH=$LIBS${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}
for v in $(compgen -e | grep '^BERBERIS_'); do unset "$v"; done

W=$(mktemp -d "${TMPDIR:-/tmp}/hosttests.XXXXXX") || exit 2
export TMPDIR=$W
PG=""
cleanup() { [ -n "$PG" ] && kill -KILL -- "-$PG" 2>/dev/null; rm -rf "$W"; }
trap 'cleanup; exit 130' INT TERM HUP
trap cleanup EXIT

if [ -n "$BASE" ]; then sort -u "$BASE" > "$W/base"; else
sort -u > "$W/base" <<'BASELINE'
Arm64HeavyDifferentialFuzz.FpSimdFiniteSweep
Arm64HeavyDifferentialFuzz.FrecpsFrsqrtsVector
Arm64HeavyMemoryDifferentialFuzz.LoopRegionsSimd
Arm64HeavyMemoryDifferentialFuzz.LoopRegionsSimdWide
Arm64HeavyOptimizerFrontendTest.FmlsVecH4H
Arm64HeavyOptimizerFrontendTest.FrecpeVec2D
Arm64HeavyOptimizerFrontendTest.FrecpeVec4S
Arm64HeavyOptimizerFrontendTest.FrecpsScalarD
Arm64HeavyOptimizerFrontendTest.FrecpsScalarS
Arm64HeavyOptimizerFrontendTest.FrecpsScalarSNaN
Arm64HeavyOptimizerFrontendTest.FrecpsScalarSZeroInf
Arm64HeavyOptimizerFrontendTest.FrsqrteVec2DNaN
Arm64HeavyOptimizerFrontendTest.FrsqrteVec4S
Arm64HeavyOptimizerFrontendTest.FrsqrtsScalarD
Arm64HeavyOptimizerFrontendTest.FrsqrtsScalarS
Arm64HeavyOptimizerFrontendTest.FrsqrtsScalarSZeroInf
Arm64HeavyOptimizerFrontendTest.LdaxrStlxrRoundTrip
Arm64HeavyOptimizerFrontendTest.LdxrbStxrb8RoundTrip
Arm64HeavyOptimizerFrontendTest.LdxrhStxrh16RoundTrip
Arm64HeavyOptimizerFrontendTest.LdxrStxr32RoundTrip
Arm64HeavyOptimizerFrontendTest.LdxrStxr64RoundTrip
Arm64HeavyOptimizerFrontendTest.StxrStaleValueFails
Arm64HeavyOptimizerFrontendTest.StxrWithoutReservationFails
Arm64HeavyOptimizerFrontendTest.UcvtfVec2S
Arm64HeavyOptimizerFrontendTest.UcvtfVec4S
Arm64LiteTranslateRegionTest.FmlsVec4HAllLanes
Arm64LiteTranslateRegionTest.FmlsVec8HTwoPassRegular
Arm64LiteTranslateRegionTest.FrecpeDdDn_FourToQuarter
Arm64LiteTranslateRegionTest.FrecpeDdDn_NegZeroToNegInf
Arm64LiteTranslateRegionTest.FrecpeDdDn_PosInfToPosZero
Arm64LiteTranslateRegionTest.FrecpeDdDn_PosZeroToPosInf
Arm64LiteTranslateRegionTest.FrecpeDdDn_TwoToHalf
Arm64LiteTranslateRegionTest.FrecpeVec2DAllLanes
Arm64LiteTranslateRegionTest.FrecpsScalarHFixedPoint
Arm64LiteTranslateRegionTest.FrecpsScalarHInPlace
Arm64LiteTranslateRegionTest.FrecpsScalarHNaNInput
Arm64LiteTranslateRegionTest.FrecpsScalarHNegInfTimesZero
Arm64LiteTranslateRegionTest.FrecpsScalarHNegZeroTimesInf
Arm64LiteTranslateRegionTest.FrecpsScalarHRegular
Arm64LiteTranslateRegionTest.FrecpsScalarHZeroTimesFinite
Arm64LiteTranslateRegionTest.FrecpsScalarHZeroTimesInf
Arm64LiteTranslateRegionTest.FrecpsScalarSNaNInput
Arm64LiteTranslateRegionTest.FrecpsVec4HAllLanes
Arm64LiteTranslateRegionTest.FrecpsVec4HNaNInputDefaultsToQnan
Arm64LiteTranslateRegionTest.FrecpsVec4HZeroTimesInfSaturation
Arm64LiteTranslateRegionTest.FrecpsVec8HTwoPassMixed
Arm64LiteTranslateRegionTest.FrsqrteDdDn_FourToHalf
Arm64LiteTranslateRegionTest.FrsqrteDdDn_NegativeToQNan
Arm64LiteTranslateRegionTest.FrsqrteDdDn_PosInfToPosZero
Arm64LiteTranslateRegionTest.FrsqrteDdDn_PosZeroToQNan
Arm64LiteTranslateRegionTest.FrsqrteDdDn_SixteenToQuarter
Arm64LiteTranslateRegionTest.FrsqrteVec2DMixed
Arm64LiteTranslateRegionTest.FrsqrteVec2DNegative
Arm64LiteTranslateRegionTest.FrsqrtsScalarHFixedPoint
Arm64LiteTranslateRegionTest.FrsqrtsScalarHInPlace
Arm64LiteTranslateRegionTest.FrsqrtsScalarHNaNInput
Arm64LiteTranslateRegionTest.FrsqrtsScalarHNegInfTimesZero
Arm64LiteTranslateRegionTest.FrsqrtsScalarHRegular
Arm64LiteTranslateRegionTest.FrsqrtsScalarHZeroTimesFinite
Arm64LiteTranslateRegionTest.FrsqrtsScalarHZeroTimesInf
Arm64LiteTranslateRegionTest.FrsqrtsVec4HAllLanes
Arm64LiteTranslateRegionTest.FrsqrtsVec4HZeroTimesInfSaturation
Arm64LiteTranslateRegionTest.FrsqrtsVec8HTwoPassRegular
Arm64LiteTranslateRegionTest.HltDeliversSigtrap
Arm64RegMappingDifferentialTest.ScalarFpMatchesInterpreter
BASELINE
fi

"$BIN" --gtest_list_tests 2>/dev/null | awk '
  /^[^ ]/ { s=$1; next }
  /^  / { t=$1; print s t }' | sort -u > "$W/all"
N=$(wc -l < "$W/all")
[ "$N" -gt 100 ] || { echo "only $N tests listed: binary broken?" >&2; exit 2; }
SLOW='^HostFunctionWrapperTest\.WrapReturnedFunction$'
{ grep -E "$SLOW" "$W/all"; grep -vE "$SLOW" "$W/all"; } > "$W/order"

export BIN T TS SLOW W
echo "tests: $N"
# one process per test; "rc name" per line; slow ones first. setsid: one process group for the trap.
setsid bash -c '
  tr "\n" "\0" < "$W/order" | xargs -0 -P'"$J"' -n1 bash -c '"'"'
    n=$1; t=$T; echo "$n" | grep -qE "$SLOW" && t=$TS
    timeout -s KILL "$t" "$BIN" --gtest_filter="$n" >/dev/null 2>&1; echo "$? $n"
  '"'"' _ > "$W/res"
' &
PG=$!
wait "$PG"; PG=""

awk '$1!=0 {print $2}' "$W/res" | sort -u > "$W/fail"
DONE=$(wc -l < "$W/res"); NF=$(wc -l < "$W/fail")
comm -23 "$W/fail" "$W/base" > "$W/new"
comm -13 "$W/fail" "$W/base" > "$W/fixed"
comm -12 "$W/fail" "$W/base" > "$W/known"
echo "ran $DONE of $N; failed $NF (known baseline $(wc -l < "$W/known"), new $(wc -l < "$W/new")); baseline entries passing now: $(wc -l < "$W/fixed")"
[ "$DONE" -eq "$N" ] || echo "WARNING: $((N-DONE)) tests produced no result"

# rerun every new failure once alone (flaky filter), show the first gtest lines of a real one
: > "$W/real"
if [ -s "$W/new" ]; then
  while read -r n; do
    rc=$(grep -m1 " $n\$" "$W/res" | cut -d' ' -f1)
    t=$T; echo "$n" | grep -qE "$SLOW" && t=$TS
    timeout -s KILL "$t" "$BIN" --gtest_filter="$n" > "$W/out.txt" 2>&1; rc2=$?
    if [ $rc2 -eq 0 ]; then echo "FLAKY (passes alone, first rc $rc): $n"; continue; fi
    echo "NEW FAILURE rc=$rc2 (first run $rc; 124/137=timeout, 132/134/139=SIGILL/ABRT/SEGV): $n"
    echo "$n" >> "$W/real"
    grep -E -m1 -B1 -A5 'Failure|Expected|FATAL|CHECK|Check failed|Segmentation' "$W/out.txt" | head -8 | sed 's/^/    /'
  done < "$W/new"
fi
[ -s "$W/fixed" ] && { echo "baseline failures that now PASS:"; sed 's/^/  /' "$W/fixed"; }
if [ -s "$W/real" ]; then echo "RESULT: $(wc -l < "$W/real") new failure(s)"; exit 1; fi
echo "RESULT: no new failures"
