#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Resource-budget harness (T-E-05a + T-E-05b + T-E-05c, D-019 / MASTER-PLAN T-E-05).
# Box / headless only - no VM, no cgroup limits, no device. It measures the three
# D-019 budgets that are meaningful without a display or the real board:
#
#   1. stripped engine binary size    -> must be <= 2 MiB  (ASSERTED)
#   2. peak RSS of headless runs on    -> must be <= 128 MiB (ASSERTED)
#      SYNTHETIC inputs only
#   3. avg AI turn wall time on a       -> must be <= 2 s    (ASSERTED, box bound)
#      SYNTHETIC scenario (T-E-05b)
#
# and REPORTS (informational) the raw/stripped sizes of every realmrun* binary
# and the wall time of the other runs.
#
# Why the AI turn wall IS asserted but the other wall budgets are not. The AI
# turn is PURE C11 (the headless `realmrun-scn --ai-sides` loop runs the real
# baseline AI, movement and path finder - no SDL), so its wall time is a genuine
# CLI-measurable property and is gated here as a fast-box REGRESSION BOUND. The
# box is not a Cortex-A35, so passing here is necessary-not-sufficient: the real
# A35 AI-turn sign-off still belongs to L4-perf (the cgroup VM) and L5b (the
# VIM1S). The other D-019 wall budgets (startup -> menu <= 2 s, scenario load <=
# 3 s) are SDL-engine-on-A35 properties, not these CLI proxies, so they stay with
# L4-perf/L5b and are only reported here, never asserted. Steady RSS (menu-idle
# VmHWM over time) likewise needs the running engine + --stats and is out of
# scope; ru_maxrss here is the PEAK of a short run.
#
# What it does NOT measure (yet): CPU % under A35-class cgroup limits, GPU /
# GLES present counts, steady-state idle RSS. See docs/ARCHITECTURE.md
# "Resource budget" and the T-E-05 backlog item for the layers above this one.
#
# Workloads (synthetic fixtures built in a temp dir, exactly like the unit-test
# fixtures - NEVER real game data):
#   - realmrun-probe          (SDL-free host probe; zero input)
#   - realmrun-scn --turns N  (headless hotseat turn loop on a synthetic scenario)
#   - realmrun-ui --menu      (headless menu-flow render pass)
#   - realmrun-scn --ai-sides ALL --ai-difficulty 3  (T-E-05b: the AI turn-time
#                              workload on a LARGER synthetic scenario - every
#                              active side played by the baseline AI, several
#                              cities producing stacks the AI routes/captures;
#                              asserts avg AI turn <= 2 s and peak RSS <= 128 MiB)
#   - realmrun-scn --ai-sides ALL --ai-difficulty 3 --diplomacy  (T-E-05c: the
#                              same AI turn-time workload with session-level
#                              diplomacy layered on - same scenario, same
#                              --ai-turns count; asserts the same two budgets
#                              under distinct ai_diplo.* keys; skip with
#                              --no-diplomacy)
#   - realmrun --probe        (SDL engine, dummy video/audio; informational,
#                              only if the SDL front-end was built)
#
# Build type is MinSizeRel into its own build dir (default build-perf, removed
# unless --keep), matching tools/ci-arm64.sh / tools/package.sh and the D-019
# size-first budget. Output is key=value lines on stdout (the machine-readable
# summary); human progress goes to stderr; exit is nonzero on any budget breach.
#
# Usage:
#   tools/perf-budget.sh [--keep] [--turns N] [--ai-turns N] [--no-diplomacy]
#                        [--build-dir DIR] [--arch arm64]
#
# --turns N    side-turns for the plain hotseat peak-RSS loop (default 200).
# --ai-turns N AI side-turns for the T-E-05b AI turn-time workload (default 40).
#              Kept SEPARATE from --turns because each AI turn is far heavier than
#              a plain end-turn (it path-finds every stack at every non-owned
#              city), so a large N would make a routine run take minutes; 40 is a
#              bounded, representative load. Turn costs vary as stacks grow or
#              are lost in combat. The asserted figure is the AVERAGE over the
#              completed AI side-turns (including process startup overhead).
#              Also used, unchanged, as the side-turn count of the T-E-05c
#              diplomacy workload below.
# --no-diplomacy  skip the T-E-05c diplomacy workload (default: run it).
#
# --arch arm64 ALSO cross-builds for aarch64 (cmake/toolchain-aarch64-linux-gnu
# .cmake, like ci-arm64.sh) and runs the same workloads under qemu-aarch64 -
# INFORMATIONAL ONLY: ru_maxrss is then QEMU's RSS and the timing is emulated,
# so it is neither A35 RSS nor A35 timing (real numbers come from L4-perf/L5b).
#
# Env: CC (host compiler for the two C helpers), STRIP, CMAKE_BUILD_PARALLEL_LEVEL.
set -eu
LC_ALL=C
export LC_ALL

root=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd -P)
cd "$root"

build_dir=build-perf
keep=0
do_arm64=0
turns=200
ai_turns=40
do_diplo=1

while [ $# -gt 0 ]; do
    case $1 in
        --keep)        keep=1; shift;;
        --turns)       turns=$2; shift 2;;
        --turns=*)     turns=${1#--turns=}; shift;;
        --ai-turns)    ai_turns=$2; shift 2;;
        --ai-turns=*)  ai_turns=${1#--ai-turns=}; shift;;
        --no-diplomacy) do_diplo=0; shift;;
        --build-dir)   build_dir=$2; shift 2;;
        --build-dir=*) build_dir=${1#--build-dir=}; shift;;
        --arch)
            [ "${2:-}" = arm64 ] || { echo "perf-budget: --arch only supports arm64" >&2; exit 2; }
            do_arm64=1; shift 2;;
        --arch=*)
            [ "${1#--arch=}" = arm64 ] || { echo "perf-budget: --arch only supports arm64" >&2; exit 2; }
            do_arm64=1; shift;;
        -h|--help)     sed -n '3,78p' "$0"; exit 0;;
        *) echo "perf-budget: unknown argument: $1" >&2; exit 2;;
    esac
done

case $turns in
    ''|*[!0-9]*) echo "perf-budget: --turns must be a non-negative integer" >&2; exit 2;;
esac
case $ai_turns in
    ''|*[!0-9]*) echo "perf-budget: --ai-turns must be a non-negative integer" >&2; exit 2;;
esac

# Normalise leading zeros to plain decimal: POSIX shell arithmetic reads a
# leading-zero string as OCTAL, so "$((08))" aborts with "Illegal number: 08"
# (and "$((010))" would silently mean 8). Strip the zeros now, before any
# arithmetic or integer test ([ -gt ]) sees these values.
strip_leading_zeros() {
    _n=$1
    while :; do
        case $_n in
            0[0-9]*) _n=${_n#0};;   # keep a lone "0"; only strip when a digit follows
            *) break;;
        esac
    done
    printf '%s' "$_n"
}
turns=$(strip_leading_zeros "$turns")
ai_turns=$(strip_leading_zeros "$ai_turns")

# --ai-turns 0 runs no AI side-turns, so there is nothing to measure; a "0-turn
# average" is meaningless and must never be reported as a pass. Reject it here.
if [ "$ai_turns" = 0 ]; then
    echo "perf-budget: --ai-turns must be >= 1 (0 runs no AI work to measure)" >&2
    exit 2
fi

# --build-dir is handed to `rm -rf` (here and in the cleanup trap), so it must
# never be a path we did not create. Reject the obviously dangerous values up
# front (empty, ".", "..", "/", the repo root, $HOME), then only ever rm -rf a
# directory THIS run created - marked with a sentinel file we drop into it.
SENTINEL=.perf-budget-owned

validate_build_dir() {
    _d=$1
    case "$_d" in
        ''|.|./|..|../|/)
            echo "perf-budget: refusing unsafe --build-dir '$_d'" >&2; exit 2;;
        /*) _abs=$_d;;
        *)  _abs=$root/$_d;;
    esac
    _abs=${_abs%/}
    [ -n "$_abs" ] || _abs=/
    if [ "$_abs" = / ] || [ "$_abs" = "$root" ] \
       || { [ -n "${HOME:-}" ] && [ "$_abs" = "${HOME%/}" ]; }; then
        echo "perf-budget: refusing unsafe --build-dir '$_d' (resolves to '$_abs')" >&2
        exit 2
    fi
}

# own_dir DIR: make DIR a build dir owned by this run. A pre-existing DIR is
# wiped only if it carries our sentinel (a leftover from an earlier perf run);
# otherwise we refuse rather than rm -rf a directory we did not create.
own_dir() {
    _d=$1
    if [ -e "$_d" ]; then
        if [ -d "$_d" ] && [ -f "$_d/$SENTINEL" ]; then
            rm -rf "$_d"
        else
            echo "perf-budget: refusing to reuse pre-existing --build-dir '$_d' (not created by this tool; remove it or choose another)" >&2
            exit 2
        fi
    fi
    mkdir -p "$_d"
    : > "$_d/$SENTINEL"
}

# drop_dir DIR: remove DIR only if we own it (sentinel present). Safe for the
# cleanup trap - it never aborts and never touches a dir it cannot prove ours.
# Only reached via the EXIT-trap cleanup(), so shellcheck cannot see the call.
# shellcheck disable=SC2329
drop_dir() {
    _d=${1:-}
    [ -n "$_d" ] || return 0
    if [ -d "$_d" ] && [ -f "$_d/$SENTINEL" ]; then
        rm -rf "$_d"
    fi
    return 0
}

validate_build_dir "$build_dir"

ENGINE_BUDGET=$((2 * 1024 * 1024)) # 2 MiB stripped engine
RSS_BUDGET_KIB=$((128 * 1024))     # 128 MiB peak RSS
AI_TURN_BUDGET_MS=2000             # D-019: <= 2 s per AI turn
AI_TURN_BUDGET_US=$((AI_TURN_BUDGET_MS * 1000))

# T-E-05b AI turn-time workload shape. A LARGER synthetic map than the plain
# peak-RSS loop (still within the u16 padded-tile-count limit: 160 -> rowStride
# 256, 256*160 = 40960 <= 65535) with several active sides and several producing
# cities, so each AI turn routes a growing set of stacks at the non-owned cities
# - a representative path-finding load. All synthetic (perf_mkscn, S-M4-01
# constants only); never game data. --ai-sides is the full active-side list, so
# every side-turn is an AI turn ("ALL-ACTIVE").
ai_map_w=160
ai_map_h=160
ai_sides=3
ai_cities=9
ai_difficulty=3
# full active-side list "1,2,...,ai_sides" (no ALL token in the CLI; perf_mkscn
# activates exactly these slots, so this IS every active side).
ai_side_list=1
_s=2
while [ "$_s" -le "$ai_sides" ]; do ai_side_list="$ai_side_list,$_s"; _s=$((_s + 1)); done
unset _s

cc_bin=${CC:-cc}
command -v cmake >/dev/null 2>&1 || { echo "perf-budget: cmake not found" >&2; exit 1; }
command -v ninja >/dev/null 2>&1 || { echo "perf-budget: ninja not found" >&2; exit 1; }
command -v "$cc_bin" >/dev/null 2>&1 || { echo "perf-budget: C compiler '$cc_bin' not found" >&2; exit 1; }
: "${CMAKE_BUILD_PARALLEL_LEVEL:=2}"
export CMAKE_BUILD_PARALLEL_LEVEL

breach=0
scn_dir=
ai_scn_dir=
got_native=0
got_arm64=0
work=$(mktemp -d "${TMPDIR:-/tmp}/realmrun-perf.XXXXXX")

# invoked by the EXIT/signal trap below (SC2329: not a direct call)
# shellcheck disable=SC2329
cleanup() {
    rm -rf "$work"
    [ -n "$scn_dir" ] && rm -rf "$scn_dir"
    [ -n "$ai_scn_dir" ] && rm -rf "$ai_scn_dir"
    if [ "$keep" -eq 0 ]; then
        # only dirs THIS invocation acquired (a kept arm64 dir from an earlier
        # --keep run is left alone). Concurrent runs on one --build-dir are
        # unsupported: use distinct --build-dir values.
        [ "$got_native" -eq 1 ] && drop_dir "$build_dir"
        [ "$got_arm64" -eq 1 ] && drop_dir "$build_dir-arm64"
    fi
    return 0
}
trap cleanup EXIT HUP INT TERM

emit() { printf '%s\n' "$1"; }                 # key=value -> stdout (the summary)
note() { printf 'perf-budget: %s\n' "$1" >&2; } # progress -> stderr

# stripped_size STRIPTOOL FILE  ->  echoes the stripped byte size (raw on failure)
stripped_size() {
    cp "$2" "$work/strip.bin"
    "$1" "$work/strip.bin" >/dev/null 2>&1 || true
    wc -c < "$work/strip.bin" | tr -d ' '
}

# report_binaries PREFIX BUILDDIR STRIPTOOL
# emits raw+stripped sizes for every realmrun* binary found; prints a note for
# each. Does not assert (the engine assertion is separate).
report_binaries() {
    _pfx=$1; _bd=$2; _strip=$3
    for _b in "$_bd"/realmrun "$_bd"/tools/realmrun-*; do
        [ -f "$_b" ] || continue
        _name=$(basename "$_b")
        _raw=$(wc -c < "$_b" | tr -d ' ')
        _str=$(stripped_size "$_strip" "$_b")
        emit "size.$_pfx.$_name.raw_bytes=$_raw"
        emit "size.$_pfx.$_name.stripped_bytes=$_str"
    done
}

# assert_engine_size PREFIX BUILDDIR STRIPTOOL ASSERT(1/0)
# the shipped "engine" is the SDL2 `realmrun` exe; assert its stripped size when
# it was built and ASSERT=1, otherwise record it as not-checked.
assert_engine_size() {
    _pfx=$1; _bd=$2; _strip=$3; _assert=$4
    _eng="$_bd/realmrun"
    if [ ! -f "$_eng" ]; then
        emit "engine.$_pfx.status=absent-no-sdl"
        note "$_pfx engine (realmrun) not built (SDL2 absent) - size budget not checked"
        return
    fi
    _str=$(stripped_size "$_strip" "$_eng")
    emit "engine.$_pfx.stripped_bytes=$_str"
    emit "engine.$_pfx.budget_bytes=$ENGINE_BUDGET"
    if [ "$_assert" -eq 1 ] && [ "$_str" -gt "$ENGINE_BUDGET" ]; then
        emit "engine.$_pfx.size_pass=0"
        note "$_pfx engine stripped ${_str} B > ${ENGINE_BUDGET} B (2 MiB) - BUDGET BREACH"
        breach=1
    else
        emit "engine.$_pfx.size_pass=1"
        note "$_pfx engine stripped ${_str} B <= 2 MiB (OK)"
    fi
}

# run_workload MODE KEY CMD...
#   MODE=assert       assert RSS<=128 MiB and a zero exit (breach on failure)
#   MODE=info         informational only (never a breach)
# RSS is ru_maxrss (KiB). Wall time is reported, never asserted (see header).
run_workload() {
    _mode=$1; _key=$2; shift 2
    _out=$("$rss_run" "$@" 2>/dev/null) || _out=
    if [ -z "$_out" ]; then
        emit "$_key.status=run-failed"
        note "$_key: rss-run produced no result"
        [ "$_mode" = assert ] && breach=1
        # informational mode must never abort the harness under set -e: a bare
        # `return` would propagate the failed [ = assert ] test's status (1).
        return 0
    fi
    _rss=${_out%% *}; _rest=${_out#* }; _wall=${_rest%% *}; _ec=${_rest##* }
    emit "$_key.rss_kib=$_rss"
    emit "$_key.wall_ms=$_wall"
    emit "$_key.exit=$_ec"
    if [ "$_ec" -ne 0 ]; then
        note "$_key: exit $_ec"
        [ "$_mode" = assert ] && breach=1
    fi
    if [ "$_mode" = assert ]; then
        if [ "$_rss" -gt "$RSS_BUDGET_KIB" ]; then
            emit "$_key.rss_pass=0"
            note "$_key: peak RSS ${_rss} KiB > ${RSS_BUDGET_KIB} KiB (128 MiB) - BUDGET BREACH"
            breach=1
        else
            emit "$_key.rss_pass=1"
            note "$_key: peak RSS ${_rss} KiB <= 128 MiB, wall ${_wall} ms (OK)"
        fi
    else
        note "$_key: peak RSS ${_rss} KiB, wall ${_wall} ms (informational)"
    fi
}

# run_ai_workload MODE KEY TURNS CMD...
#   The T-E-05b AI turn-time workload. Runs CMD (a realmrun-scn --ai-sides loop
#   of TURNS side-turns) under rss_run and, on top of the RSS assert, derives the
#   per-AI-turn wall time from completed ai_actions output rows. Combat can
#   end the simulation early; requested turns are never the denominator.
#   A per-turn maximum is not separable and is not claimed.
#   MODE=assert gates avg AI turn <= 2 s AND peak RSS <= 128 MiB (box regression
#   bound - the box is not an A35). MODE=info (arm64/qemu) never breaches.
run_ai_workload() {
    _mode=$1; _key=$2; _turns=$3; shift 3
    _stdout=$work/ai.stdout
    _stderr=$work/ai.stderr
    # The wrapper expands its own positional arguments.
    # shellcheck disable=SC2016
    _out=$("$rss_run" sh -c 'out=$1; shift; exec "$@" >"$out"' \
        sh "$_stdout" "$@" 2>"$_stderr") || _out=
    if [ -z "$_out" ]; then
        emit "$_key.status=failed"
        note "$_key: rss-run produced no result"
        cat "$_stderr" >&2
        [ "$_mode" = assert ] && breach=1
        return 0
    fi
    _rss=${_out%% *}; _rest=${_out#* }; _wall=${_rest%% *}; _ec=${_rest##* }
    emit "$_key.rss_kib=$_rss"
    emit "$_key.wall_ms=$_wall"
    emit "$_key.exit=$_ec"
    emit "$_key.requested_ai_side_turns=$_turns"
    _completed=$(awk '/^  round [0-9]+ side [0-9]+: .*[, ]ai_actions [0-9]+ / { n++ } END { print n+0 }' "$_stdout")
    emit "$_key.ai_side_turns=$_completed"
    if [ "$_ec" -ne 0 ] || [ "$_completed" -eq 0 ]; then
        if [ "$_ec" -ne 0 ]; then
            emit "$_key.status=failed"
            note "$_key: exit $_ec; AI timing unavailable"
        else
            emit "$_key.status=unmeasured"
            note "$_key: no completed AI side-turns; AI timing unavailable"
        fi
        cat "$_stderr" >&2
        [ "$_mode" = assert ] && breach=1
        return 0
    fi
    emit "$_key.status=measured"
    emit "$_key.timing_method=total_wall_div_completed_ai_side_turns"
    emit "$_key.avg_turn_budget_ms=$AI_TURN_BUDGET_MS"
    _avg_us=$((_wall * 1000 / _completed))
    emit "$_key.avg_turn_us=$_avg_us"
    emit "$_key.avg_turn_ms=$((_avg_us / 1000))"
    if [ "$_mode" = assert ]; then
        if [ "$_rss" -gt "$RSS_BUDGET_KIB" ]; then
            emit "$_key.rss_pass=0"
            note "$_key: peak RSS ${_rss} KiB > ${RSS_BUDGET_KIB} KiB (128 MiB) - BUDGET BREACH"
            breach=1
        else
            emit "$_key.rss_pass=1"
        fi
        if [ "$_avg_us" -gt "$AI_TURN_BUDGET_US" ]; then
            emit "$_key.avg_pass=0"
            note "$_key: avg AI turn $((_avg_us / 1000)) ms > ${AI_TURN_BUDGET_MS} ms (2 s) - BUDGET BREACH"
            breach=1
        else
            emit "$_key.avg_pass=1"
            note "$_key: avg AI turn $((_avg_us / 1000)) ms <= 2 s, peak RSS ${_rss} KiB, wall ${_wall} ms (OK)"
        fi
    else
        note "$_key: avg AI turn $((_avg_us / 1000)) ms, peak RSS ${_rss} KiB, wall ${_wall} ms (informational; qemu is not A35)"
    fi
}

# --------------------------------------------------------------------------
# Native build (MinSizeRel) + the two C helpers
# --------------------------------------------------------------------------
note "native build: MinSizeRel -> $build_dir"
own_dir "$build_dir"
got_native=1
cmake -S "$root" -B "$build_dir" -G Ninja -DCMAKE_BUILD_TYPE=MinSizeRel >/dev/null
cmake --build "$build_dir" >/dev/null

rss_run="$build_dir/rss-run"
mkscn="$build_dir/perf-mkscn"
"$cc_bin" -O2 -std=c11 -Wall -Wextra "$root/tools/rss_run.c" -o "$rss_run"
"$cc_bin" -O2 -std=c11 -Wall -Wextra -I"$root" "$root/tools/perf_mkscn.c" -o "$mkscn"

emit "host.arch=$(uname -m)"
emit "build.type=MinSizeRel"
emit "budget.engine_bytes=$ENGINE_BUDGET"
emit "budget.rss_kib=$RSS_BUDGET_KIB"
emit "budget.ai_turn_ms=$AI_TURN_BUDGET_MS"
emit "turns=$turns"
emit "ai.turns=$ai_turns"
emit "ai.map=${ai_map_w}x${ai_map_h}"
emit "ai.sides=$ai_sides"
emit "ai.side_list=$ai_side_list"
emit "ai.cities=$ai_cities"
emit "ai.difficulty=$ai_difficulty"
emit "ai.diplo=$do_diplo"

# --------------------------------------------------------------------------
# Native size report + engine size budget
# --------------------------------------------------------------------------
native_strip=${STRIP:-strip}
command -v "$native_strip" >/dev/null 2>&1 || native_strip=true
report_binaries native "$build_dir" "$native_strip"
assert_engine_size native "$build_dir" "$native_strip" 1

# --------------------------------------------------------------------------
# Synthetic scenario + native peak-RSS workloads
# --------------------------------------------------------------------------
scn_dir=$(mktemp -d "${TMPDIR:-/tmp}/realmrun-perf-scn.XXXXXX")
"$mkscn" "$scn_dir" 128 128 >/dev/null 2>&1 \
    || { note "could not build synthetic scenario"; breach=1; }

# Larger scenario for the T-E-05b AI turn-time workload (more sides/cities,
# player cities produce stacks). Built once, run native (asserted) + arm64 (info).
ai_scn_dir=$(mktemp -d "${TMPDIR:-/tmp}/realmrun-perf-aiscn.XXXXXX")
"$mkscn" "$ai_scn_dir" "$ai_map_w" "$ai_map_h" --sides "$ai_sides" --cities "$ai_cities" >/dev/null 2>&1 \
    || { note "could not build synthetic AI scenario"; breach=1; }

run_workload assert native.probe     "$build_dir/tools/realmrun-probe" -
run_workload assert native.scn_turns "$build_dir/tools/realmrun-scn" "$scn_dir" --turns "$turns"
run_workload assert native.ui_menu   "$build_dir/tools/realmrun-ui" --menu

# AI turn-time workload: every active side played by the baseline AI, difficulty 3.
run_ai_workload assert native.ai_turns "$ai_turns" \
    "$build_dir/tools/realmrun-scn" "$ai_scn_dir" --turns "$ai_turns" \
    --ai-sides "$ai_side_list" --ai-difficulty "$ai_difficulty"

# T-E-05c: the same AI turn-time workload with session-level diplomacy layered
# on (--diplomacy; same scenario, same --ai-turns count) - distinct ai_diplo.*
# keys, same two asserted budgets. --no-diplomacy skips it.
if [ "$do_diplo" -eq 1 ]; then
    run_ai_workload assert native.ai_diplo "$ai_turns" \
        "$build_dir/tools/realmrun-scn" "$ai_scn_dir" --turns "$ai_turns" \
        --ai-sides "$ai_side_list" --ai-difficulty "$ai_difficulty" --diplomacy
else
    emit "native.ai_diplo.status=skipped-no-diplomacy"
    note "native.ai_diplo: skipped (--no-diplomacy)"
fi

# SDL engine probe: only when the front-end was built; dummy drivers for
# headless. Export in a subshell so the exec'd child definitely sees them
# (info mode never touches `breach`, so the subshell losing it is harmless).
if [ -f "$build_dir/realmrun" ]; then
    (
        export SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy
        run_workload info native.engine_probe "$build_dir/realmrun" --probe
    )
else
    emit "native.engine_probe.status=absent-no-sdl"
fi

# --------------------------------------------------------------------------
# Optional arm64 cross build + qemu runs (informational only)
# --------------------------------------------------------------------------
if [ "$do_arm64" -eq 1 ]; then
    toolchain="$root/cmake/toolchain-aarch64-linux-gnu.cmake"
    qemu=
    if command -v qemu-aarch64-static >/dev/null 2>&1; then qemu='qemu-aarch64-static'
    elif command -v qemu-aarch64 >/dev/null 2>&1; then qemu='qemu-aarch64'; fi
    if ! command -v aarch64-linux-gnu-gcc >/dev/null 2>&1 || [ -z "$qemu" ] || [ ! -f "$toolchain" ]; then
        emit "arm64.status=skipped-no-toolchain"
        note "arm64: aarch64 gcc / qemu / toolchain missing - skipped (install gcc-aarch64-linux-gnu qemu-user-static)"
    else
        note "arm64 cross build: MinSizeRel -> $build_dir-arm64 (informational; qemu is not A35)"
        emit "arm64.status=informational"
        emit "arm64.caveat=qemu-rss-and-timing-are-not-A35"
        own_dir "$build_dir-arm64"
        got_arm64=1
        cmake -S "$root" -B "$build_dir-arm64" -G Ninja \
            -DCMAKE_TOOLCHAIN_FILE="$toolchain" -DCMAKE_BUILD_TYPE=MinSizeRel >/dev/null
        cmake --build "$build_dir-arm64" >/dev/null

        arm_strip=aarch64-linux-gnu-strip
        command -v "$arm_strip" >/dev/null 2>&1 || arm_strip=true
        report_binaries arm64 "$build_dir-arm64" "$arm_strip"
        assert_engine_size arm64 "$build_dir-arm64" "$arm_strip" 0

        # -L points qemu at the target loader/libc, exactly as the toolchain's
        # CMAKE_CROSSCOMPILING_EMULATOR does for ctest.
        qprefix=/usr/aarch64-linux-gnu
        run_workload info arm64.probe     "$qemu" -L "$qprefix" "$build_dir-arm64/tools/realmrun-probe" -
        run_workload info arm64.scn_turns "$qemu" -L "$qprefix" "$build_dir-arm64/tools/realmrun-scn" "$scn_dir" --turns "$turns"
        run_workload info arm64.ui_menu   "$qemu" -L "$qprefix" "$build_dir-arm64/tools/realmrun-ui" --menu
        run_ai_workload info arm64.ai_turns "$ai_turns" \
            "$qemu" -L "$qprefix" "$build_dir-arm64/tools/realmrun-scn" "$ai_scn_dir" \
            --turns "$ai_turns" --ai-sides "$ai_side_list" --ai-difficulty "$ai_difficulty"
        if [ "$do_diplo" -eq 1 ]; then
            run_ai_workload info arm64.ai_diplo "$ai_turns" \
                "$qemu" -L "$qprefix" "$build_dir-arm64/tools/realmrun-scn" "$ai_scn_dir" \
                --turns "$ai_turns" --ai-sides "$ai_side_list" --ai-difficulty "$ai_difficulty" --diplomacy
        else
            emit "arm64.ai_diplo.status=skipped-no-diplomacy"
        fi
    fi
else
    emit "arm64.status=not-requested"
fi

emit "budget.breach=$breach"
if [ "$breach" -eq 0 ]; then
    note "ALL ASSERTED BUDGETS PASS (engine size + peak RSS + avg AI turn time)"
else
    note "BUDGET BREACH - see *_pass=0 / status lines above"
fi
exit "$breach"
