#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Optional, opt-in resource-budget contract test for tools/perf-budget.sh
# (T-E-05a + T-E-05b + T-E-05c, D-019). It runs the NATIVE harness and asserts
# the budgets the harness gates on: the stripped engine binary <= 2 MiB, peak
# RSS of the headless synthetic-input runs <= 128 MiB, and the average AI turn
# wall time of the T-E-05b AI turn-time workload and the T-E-05c diplomacy
# workload (same budgets, --diplomacy layered on) <= 2 s (the tool exits
# nonzero on a breach).
#
# It does a full MinSizeRel build, so it is SKIPPED (exit 77 = ctest SKIP)
# unless opted in with REALMRUN_TEST_PERF=1 and the toolchain / time budget is
# available (cmake, ninja, a C compiler). It is never part of the default ctest
# run and needs no cross toolchain (the arm64 proxy is opt-in via --arch arm64
# on the tool itself, informational only).
set -eu
LC_ALL=C
export LC_ALL

source_dir=${1:-$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd -P)}
tool="$source_dir/tools/perf-budget.sh"

skip() { echo "test_perf: SKIP: $1"; exit 77; }
fail() { echo "test_perf: FAIL: $1" >&2; exit 1; }

[ "${REALMRUN_TEST_PERF:-0}" = "1" ] \
    || skip "opt-in only (set REALMRUN_TEST_PERF=1; full build / time budget)"
[ -f "$tool" ] || skip "tools/perf-budget.sh not found at $tool"
for t in cmake ninja; do
    command -v "$t" >/dev/null 2>&1 || skip "missing host tool: $t"
done
if ! command -v cc >/dev/null 2>&1 && ! command -v gcc >/dev/null 2>&1 \
   && ! command -v clang >/dev/null 2>&1 && [ -z "${CC:-}" ]; then
    skip "no C compiler found"
fi

work=$(mktemp -d "${TMPDIR:-/tmp}/realmrun-perf-test.XXXXXX")
trap 'rm -rf "$work"' EXIT HUP INT TERM

# --- guard: --build-dir must refuse unsafe paths and NOT delete them ---------
# These exit before any build (cheap). The repo root must still be intact after.
for bad in . .. / "" "$source_dir"; do
    if sh "$tool" --build-dir "$bad" --turns 1 >/dev/null 2>&1; then
        fail "perf-budget.sh accepted unsafe --build-dir '$bad'"
    fi
done
[ -f "$source_dir/CMakeLists.txt" ] || fail "the --build-dir guard test deleted the checkout"

# Zero AI work must be rejected before building, including padded zero.
for zero in 0 000; do
    if sh "$tool" --ai-turns "$zero" >"$work/zero.out" 2>"$work/zero.err"; then
        fail "perf-budget.sh accepted --ai-turns $zero"
    fi
    grep -q 'must be >= 1' "$work/zero.err" || fail "zero rejection missing"
    [ ! -s "$work/zero.out" ] || fail "zero AI work emitted measurements"
done

# --- guard: perf_mkscn must reject dimensions that overflow the 16-bit tile
# count (e.g. 256x256 -> stride*h = 65536 > 65535), yet accept a valid size ----
cc_bin=${CC:-}
if [ -z "$cc_bin" ]; then
    for c in cc gcc clang; do
        if command -v "$c" >/dev/null 2>&1; then cc_bin=$c; break; fi
    done
fi
if "$cc_bin" -O2 -std=c11 -Wall -Wextra -I"$source_dir" \
        "$source_dir/tools/perf_mkscn.c" -o "$work/perf-mkscn" 2>"$work/cc.log"; then
    mkdir -p "$work/scn-ovf" "$work/scn-ok" "$work/scn-ai"
    if "$work/perf-mkscn" "$work/scn-ovf" 256 256 >/dev/null 2>&1; then
        fail "perf-mkscn accepted 256x256 (overflows the 16-bit padded tile count)"
    fi
    "$work/perf-mkscn" "$work/scn-ok" 128 128 >/dev/null 2>&1 \
        || fail "perf-mkscn rejected a valid 128x128 scenario"
    # T-E-05b: the larger AI-workload form (--sides/--cities) must build, and must
    # reject out-of-range flag values.
    "$work/perf-mkscn" "$work/scn-ai" 160 160 --sides 3 --cities 9 >/dev/null 2>&1 \
        || fail "perf-mkscn rejected a valid AI-workload scenario (160x160 --sides 3 --cities 9)"
    if "$work/perf-mkscn" "$work/scn-ai" 160 160 --sides 8 >/dev/null 2>&1; then
        fail "perf-mkscn accepted --sides 8 (only player slots 1..7 exist)"
    fi
else
    cat "$work/cc.log" >&2
    fail "could not compile perf_mkscn.c for the overflow self-test"
fi

# Exercise the production measurement function with controlled CLI output:
# early victory, workload failure (both modes), and a successful empty run.
"$cc_bin" -O2 -std=c11 -Wall -Wextra "$source_dir/tools/rss_run.c" -o "$work/rss-run"
sed -n '/^run_ai_workload() {/,/^}/p' "$tool" >"$work/ai-function.sh"
# shellcheck disable=SC1091
. "$work/ai-function.sh"
# Used by the sourced production function.
# shellcheck disable=SC2034
rss_run=$work/rss-run
# shellcheck disable=SC2034
RSS_BUDGET_KIB=131072
# shellcheck disable=SC2034
AI_TURN_BUDGET_MS=2000
# shellcheck disable=SC2034
AI_TURN_BUDGET_US=2000000
# shellcheck disable=SC2329
emit() { printf '%s\n' "$1"; }
# shellcheck disable=SC2329
note() { printf '%s\n' "$1" >&2; }
breach=0
run_ai_workload assert sample 100 sh -c '
    sleep 1
    printf "  round 1 side 1: treasury 0, ai_actions 1 (prod 1)\n"
    printf "  round 1 side 2: treasury 0, ai_actions 0 (prod 0)\n"
    printf "  winner: side 2\n"
' >"$work/early"
grep -q '^sample.ai_side_turns=2$' "$work/early" || fail "early completion miscounted"
wall=$(sed -n 's/^sample.wall_ms=//p' "$work/early")
avg=$(sed -n 's/^sample.avg_turn_us=//p' "$work/early")
[ "$avg" -eq "$((wall * 1000 / 2))" ] || fail "average used requested turns"
for mode in info assert; do
    breach=0
    run_ai_workload "$mode" sample 100 sh -c 'echo workload-error >&2; exit 7' \
        >"$work/failed" 2>"$work/failed.err"
    grep -q '^sample.status=failed$' "$work/failed" || fail "missing failed status"
    grep -q 'workload-error' "$work/failed.err" || fail "workload stderr lost"
    if grep -q '^sample.avg_' "$work/failed"; then fail "failed run emitted average"; fi
    if [ "$mode" = assert ]; then
        [ "$breach" -eq 1 ] || fail "assert mode accepted failed workload"
    else
        [ "$breach" -eq 0 ] || fail "informational failure breached budget"
    fi
    breach=0
    run_ai_workload "$mode" sample 100 sh -c ':' >"$work/empty" 2>"$work/empty.err"
    grep -q '^sample.status=unmeasured$' "$work/empty" || fail "missing unmeasured status"
    if grep -q '^sample.avg_' "$work/empty"; then fail "empty run emitted average"; fi
    if [ "$mode" = assert ]; then
        [ "$breach" -eq 1 ] || fail "assert mode accepted empty workload"
    else
        [ "$breach" -eq 0 ] || fail "informational empty run breached budget"
    fi
done

echo "test_perf: running native resource-budget harness (this builds MinSizeRel)"

# The tool exits nonzero on any budget breach; capture its key=value summary.
if sh "$tool" --build-dir "$work/build-perf" --turns 008 --ai-turns 08 >"$work/summary" 2>"$work/log"; then
    :
else
    cat "$work/log" >&2
    cat "$work/summary" >&2
    fail "perf-budget.sh reported a budget breach (see summary above)"
fi

# Sanity-check the summary shape: both asserted budgets must be present + passing.
grep -q '^budget.breach=0$' "$work/summary" || { cat "$work/summary" >&2; fail "no budget.breach=0 in summary"; }
grep -q '^engine.native.size_pass=1$' "$work/summary" \
    || grep -q '^engine.native.status=absent-no-sdl$' "$work/summary" \
    || { cat "$work/summary" >&2; fail "engine size neither passed nor explained"; }
grep -q '^native.scn_turns.rss_pass=1$' "$work/summary" \
    || { cat "$work/summary" >&2; fail "scenario-turn peak-RSS budget not passed"; }

# Padded decimal arguments must reach the CLI as decimal and execute AI work.
for expected in 'turns=8' 'ai.turns=8' 'native.ai_turns.status=measured' \
    'native.ai_turns.requested_ai_side_turns=8' 'native.ai_turns.ai_side_turns=8'; do
    grep -q "^$expected\$" "$work/summary" || fail "missing $expected"
done

# T-E-05b: the AI turn-time workload must pass both its asserted budgets.
grep -q '^native.ai_turns.rss_pass=1$' "$work/summary" \
    || { cat "$work/summary" >&2; fail "AI turn-loop peak-RSS budget not passed"; }
grep -q '^native.ai_turns.avg_pass=1$' "$work/summary" \
    || { cat "$work/summary" >&2; fail "AI turn-time (avg <= 2 s) budget not passed"; }

# T-E-05c: the diplomacy workload runs by default (distinct ai_diplo.* keys)
# and must pass both its asserted budgets too.
grep -q '^ai.diplo=1$' "$work/summary" || fail "missing ai.diplo=1"
grep -q '^native.ai_diplo.status=measured$' "$work/summary" \
    || { cat "$work/summary" >&2; fail "diplomacy workload did not measure AI turns"; }
grep -q '^native.ai_diplo.rss_pass=1$' "$work/summary" \
    || { cat "$work/summary" >&2; fail "diplomacy workload peak-RSS budget not passed"; }
grep -q '^native.ai_diplo.avg_pass=1$' "$work/summary" \
    || { cat "$work/summary" >&2; fail "diplomacy workload AI turn-time (avg <= 2 s) budget not passed"; }

echo "test_perf: OK (engine size + peak RSS + AI turn-time + diplomacy budgets pass)"
exit 0
