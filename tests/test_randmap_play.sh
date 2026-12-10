#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
set -eu
# P2-RANDOMMAP-PLAY: headless PLAY MAP script gate over realmrun-scn
# --random-map — the six RANDOM MAP screen selections generate a synthetic
# scenario, then the session starts and runs AI side-turns on it. Same seed =>
# byte-identical map files and run output; different seed => different map.
scn=$1
# Emulator is a CMake-provided command plus arguments (cross-compiled runs);
# native builds leave it empty.
emulator=${2:-}
scn_run() { $emulator "$scn" "$@"; }
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT HUP INT TERM
map="$work/map"
mkdir "$map"

# PLAY MAP -> Setup -> Spielstart: middle size, archipelago, mid water/cities,
# 3 sides, fixed seed; all three sides played by the AI so production gets
# selected and units actually spawn on the generated map.
run() { scn_run --random-map 1,1,1,1,3,1234 "$map" --turns 12 \
        --ai-sides 1,2,3 --ai-difficulty 3 --diplomacy "$@"; }

run > "$work/a.out"
sed -n '2p' "$work/a.out" | grep -Eq \
  ': headless simulation, 12 side-turns \(neutral placeholder production, AI sides play themselves\)$'
[ "$(grep -Ec '^  random map: 85x80 landform 1, water 30%, 25 cities, 3 sides, seed 1234$' "$work/a.out")" -eq 1 ]
[ "$(grep -Ec '^  round [0-9]+ side [1-3]: treasury [0-9]+, cities [0-9]+, stacks [0-9]+, ai_actions [0-9]+ \(prod [0-9]+, moved [0-9]+, captured [0-9]+, blocked [0-9]+, attacks [0-9]+\), wars [0-9]+$' "$work/a.out")" -ge 12 ]
# AI sides must have picked productions off the generated CITY.DAT tags
[ "$(grep -Eo 'prod [0-9]+' "$work/a.out" | awk '{s+=$2} END{print s}')" -gt 0 ]

# same seed regenerates byte-identical files and replays identically
map_digest() { cat "$map/MAP.DAT" "$map/CITY.DAT" | sha256sum; }
sum_a=$(map_digest)
run --save "$work/a.save" > "$work/b.out"
sum_b=$(map_digest)
[ "$sum_a" = "$sum_b" ]
sed -n '2,$p' "$work/a.out" > "$work/a.body"
sed -n '2,$p' "$work/b.out" > "$work/b.body"
cmp "$work/a.body" "$work/b.body"
[ -s "$work/a.save" ]

# a different seed must generate a different map
scn_run --random-map 1,1,1,1,3,1235 "$map" --turns 1 --ai-sides 1 > "$work/c.out"
[ "$sum_a" != "$(map_digest)" ]

# invalid specs / usage are rejected
reject() {
    if scn_run --random-map "$1" "$map" --turns 1 > "$work/out" 2> "$work/err"; then exit 1; fi
    grep -q 'usage:' "$work/err"
}
reject ""                 # empty
reject "1,1,1,1,3"        # too few fields
reject "1,1,1,1,3,1234,9" # too many fields
reject "3,1,1,1,3,1234"   # size out of cycler range
reject "1,4,1,1,3,1234"   # landform out of range
reject "1,1,3,1,3,1234"   # water out of cycler range
reject "1,1,1,3,3,1234"   # cities out of cycler range
reject "1,1,1,1,1,1234"   # sides < 2
reject "1,1,1,1,8,1234"   # sides > 7
reject "1,1,1,1,3,abc"    # seed not a number
reject "1,1,1,1,3,-1"     # negative seed
# --random-map needs the --turns flow
if scn_run --random-map 1,1,1,1,3,1234 "$map" > "$work/out" 2> "$work/err"; then exit 1; fi
grep -q 'usage:' "$work/err"

# regeneration into the same directory is allowed, foreign files are not
scn_run --random-map 1,1,1,1,3,1234 "$map" --turns 1 > "$work/regen.out"
if scn_run --random-map 1,1,1,1,3,1234 "$work" --turns 1 > "$work/out" 2> "$work/err"; then exit 1; fi
grep -q 'not a fresh directory' "$work/err"

# provenance: a dir with a generator file name but no RANDMAP.TXT marker is
# foreign (e.g. a real scenario) and must never be regenerated into
mkdir "$work/fake"
: > "$work/fake/MAP.DAT"
if scn_run --random-map 1,1,1,1,3,1234 "$work/fake" --turns 1 > "$work/out" 2> "$work/err"; then exit 1; fi
grep -q 'not a fresh directory' "$work/err"

# a directory symlink (even with a trailing slash) is never a destination;
# it points at $map, a valid generation, so ONLY the symlink check can reject
ln -s "$map" "$work/link"
if scn_run --random-map 1,1,1,1,3,1234 "$work/link/" --turns 1 > "$work/out" 2> "$work/err"; then exit 1; fi
grep -q 'not a fresh directory' "$work/err"
echo "randmap play script gate: OK"
