#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
set -eu
scn=$1
gen=$2
emulator=${3:-}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT HUP INT TERM
# Emulator is a CMake-provided command plus arguments; native builds leave it empty.
run_scn() { $emulator "$scn" "$work" "$@"; }
$emulator "$gen" "$work" 16 16 --sides 2 --cities 6
run_scn --turns 4 > "$work/plain"
run_scn --turns 4 --ai-difficulty 1 > "$work/default"
cmp "$work/plain" "$work/default"
sed -n '1p' "$work/plain" | grep -Eq ': headless simulation, 4 side-turns \(neutral placeholder production\)$'
sed -n '2p' "$work/plain" | grep -Eq '^  round 1 side 1: treasury [0-9]+, cities [0-9]+, stacks [0-9]+$'
if grep -q ', wars ' "$work/plain"; then exit 1; fi
for run in a b; do
    run_scn --turns 8 --ai-sides 1,2 --ai-difficulty 3 --diplomacy --save "$work/$run.save" > "$work/$run.out"
    [ "$(grep -Ec '^  round .*attacks [0-9]+\), wars [0-9]+$' "$work/$run.out")" -eq 8 ]
    [ -s "$work/$run.save" ]
done
cmp "$work/a.save" "$work/b.save"
cmp "$work/a.out" "$work/b.out"
run_scn --turns 4 --diplomacy > "$work/diplo"
sed 's/, wars [0-9][0-9]*$//' "$work/diplo" > "$work/stripped"
cmp "$work/plain" "$work/stripped"
reject() {
    if run_scn "$@" > "$work/out" 2> "$work/err"; then exit 1; fi
    grep -q 'usage:' "$work/err"
}
reject --turns 1 --save "$work/invalid.save"
[ ! -e "$work/invalid.save" ]
reject --turns 1 --diplomacy --save
reject --turns 1 --save --diplomacy
reject --turns --diplomacy
reject --turns 1 --diplomacy --unknown
reject --path 0 0 1 1 land --diplomacy
if run_scn --turns 1 --diplomacy --save "$work/missing/save" > "$work/out" 2> "$work/err"; then exit 1; fi
# /dev/full detects buffered write errors on close where available.
if [ -c /dev/full ]; then
    if run_scn --turns 0 --diplomacy --save /dev/full > "$work/out" 2> "$work/err"; then exit 1; fi
fi

# T-M6-04e: --load resumes a session from a prior --save blob. The printed
# summary's turn count is per-invocation, not cumulative, so a continuous run
# and its resumed-in-two-halves equivalent print different final lines
# literally; this normalises that one count out before comparing, while the
# saved blobs themselves are required to be byte-identical.
final_line() { tail -n1 "$1" | sed -E 's/after [0-9]+ side-turns/after N side-turns/'; }
run_scn --turns 4 --ai-sides 1,2 --ai-difficulty 3 --diplomacy --save "$work/resume-a.save" > "$work/resume-a.out"
run_scn --turns 2 --ai-sides 1,2 --ai-difficulty 3 --diplomacy --save "$work/resume-b.save" > "$work/resume-b.out"
run_scn --turns 2 --ai-sides 1,2 --ai-difficulty 3 --diplomacy --load "$work/resume-b.save" --save "$work/resume-c.save" > "$work/resume-c.out"
cmp "$work/resume-a.save" "$work/resume-c.save"
[ "$(final_line "$work/resume-a.out")" = "$(final_line "$work/resume-c.out")" ]
# the trailing round lines of the continuous run must equal the resumed ones verbatim
# (the summary line's turn count is per-invocation, excluded here; checked via final_line above)
grep '^  round ' "$work/resume-a.out" | tail -n 2 > "$work/resume-a.rounds"
grep '^  round ' "$work/resume-c.out" | tail -n 2 > "$work/resume-c.rounds"
cmp "$work/resume-a.rounds" "$work/resume-c.rounds"
# --load and --save may name the same file
cp "$work/resume-b.save" "$work/resume-d.save"
run_scn --turns 2 --ai-sides 1,2 --ai-difficulty 3 --diplomacy --load "$work/resume-d.save" --save "$work/resume-d.save" > "$work/resume-d.out"
cmp "$work/resume-c.save" "$work/resume-d.save"
[ "$(final_line "$work/resume-c.out")" = "$(final_line "$work/resume-d.out")" ]

reject --turns 1 --diplomacy --load
reject --turns 1 --load --diplomacy
reject --turns 1 --load "$work/resume-b.save"
# missing/corrupt/truncated save files are a load failure (rc!=0), not a usage error
if run_scn --turns 1 --diplomacy --load "$work/no-such.save" > "$work/out" 2> "$work/err"; then exit 1; fi
printf 'not a session blob' > "$work/corrupt.save"
if run_scn --turns 1 --diplomacy --load "$work/corrupt.save" > "$work/out" 2> "$work/err"; then exit 1; fi
head -c 8 "$work/resume-b.save" > "$work/truncated.save"
if run_scn --turns 1 --diplomacy --load "$work/truncated.save" > "$work/out" 2> "$work/err"; then exit 1; fi
truncate -s 16777217 "$work/oversized.save"
if run_scn --turns 1 --diplomacy --load "$work/oversized.save" > "$work/out" 2> "$work/err"; then exit 1; fi

# 12-wire3a: --turns uses codepatch defaults unless overridden by --preset FILE.
printf 'codepatch_fixes = on\n' > "$work/preset-default.toml"
run_scn --turns 4 --preset "$work/preset-default.toml" > "$work/preset-def.out"
cmp "$work/plain" "$work/preset-def.out"

# Disabling F-13 (city level income scaling) via --preset changes level-1 city
# income from (20 * 1) >> 1 = 10 to vanilla 20, so round 1 treasury differs.
printf 'codepatch_fixes = on\ncodepatch.city = off\n' > "$work/preset-nocity.toml"
run_scn --turns 2 --preset "$work/preset-nocity.toml" > "$work/preset-nocity.out"
if cmp -s "$work/plain" "$work/preset-nocity.out"; then exit 1; fi
grep -q '^  round 1 side 1: treasury 120,' "$work/plain"
grep -q '^  round 1 side 1: treasury 140,' "$work/preset-nocity.out"

# Unknown codepatch.<group> in --preset fails the simulation.
printf 'codepatch.unknown-group = on\n' > "$work/preset-bad.toml"
if run_scn --turns 1 --preset "$work/preset-bad.toml" > "$work/out" 2> "$work/err"; then exit 1; fi
reject --turns 1 --preset
