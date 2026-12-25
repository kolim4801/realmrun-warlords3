#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Optional, opt-in packaging contract test for tools/package.sh (T-M7-03).
#
# It runs a NATIVE-ONLY package into a temp dir and checks:
#   1. the archive + SHA256SUMS are produced;
#   2. the licence/credit/notice files are shipped (LEGAL §2);
#   3. the allowlist audit holds (no forbidden markers, no stray files) and the
#      real guard in package.sh rejects a tampered archive;
#   4. determinism: two independent runs produce the same sha256.
#
# It does a full build, so it is SKIPPED (exit 77 = ctest SKIP) unless opted in
# with REALMRUN_TEST_PACKAGE=1 and the toolchain / time budget is available
# (cmake, ninja, a C compiler, tar, gzip, and a supported native arch). It is
# never part of the default ctest run and does not need the cross toolchain.
set -eu
LC_ALL=C
export LC_ALL

source_dir=${1:-$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd -P)}
pkg_sh="$source_dir/tools/package.sh"

skip() { echo "test_package: SKIP: $1"; exit 77; }

# --- opt-in + prerequisites -------------------------------------------------
[ "${REALMRUN_TEST_PACKAGE:-0}" = "1" ] \
    || skip "opt-in only (set REALMRUN_TEST_PACKAGE=1; full build / time budget)"
[ -f "$pkg_sh" ] || skip "tools/package.sh not found at $pkg_sh"
for tool in cmake ninja tar gzip; do
    command -v "$tool" >/dev/null 2>&1 || skip "missing host tool: $tool"
done
if ! command -v cc >/dev/null 2>&1 && ! command -v gcc >/dev/null 2>&1 \
   && ! command -v clang >/dev/null 2>&1 && [ -z "${CC:-}" ]; then
    skip "no C compiler found"
fi

arch=$(uname -m)
case $arch in
    x86_64|amd64)  arch=x86_64;;
    aarch64|arm64) arch=aarch64;;
    *) skip "unsupported native arch for packaging: $arch";;
esac

sha256_of() {
    if command -v sha256sum >/dev/null 2>&1; then sha256sum "$1"
    else shasum -a 256 "$1"; fi | awk '{print $1}'
}

fail() { echo "test_package: FAIL: $1" >&2; exit 1; }

work=$(mktemp -d "${TMPDIR:-/tmp}/realmrun-pkg-test.XXXXXX")
trap 'rm -rf "$work"' EXIT HUP INT TERM

ver=test0

echo "test_package: native arch=$arch; running two package runs under $work"

# --- run 1 ------------------------------------------------------------------
sh "$pkg_sh" --arch "$arch" --version "$ver" --out "$work/out1" >"$work/log1" 2>&1 \
    || { cat "$work/log1" >&2; fail "package run 1 failed"; }

pkg="realmrun-$ver-linux-$arch"
tb1="$work/out1/$pkg.tar.gz"
[ -f "$tb1" ] || fail "run 1 did not produce $tb1"
[ -f "$work/out1/SHA256SUMS" ] || fail "run 1 did not produce SHA256SUMS"
grep -q "$pkg.tar.gz" "$work/out1/SHA256SUMS" || fail "SHA256SUMS missing archive entry"

# --- contents + notices -----------------------------------------------------
mkdir -p "$work/x1"
tar xzf "$tb1" -C "$work/x1"
top="$work/x1/$pkg"
[ -d "$top" ] || fail "archive top directory $pkg missing"

for f in LICENSE LICENSE-docs CREDITS.md README.md THIRD-PARTY-NOTICES.txt; do
    [ -f "$top/$f" ] || fail "licence/notice file missing from archive: $f"
done
# notices must actually name a component + its licence source
grep -q 'SDL2' "$top/THIRD-PARTY-NOTICES.txt" || fail "THIRD-PARTY-NOTICES.txt does not mention SDL2"
grep -q 'zlib' "$top/THIRD-PARTY-NOTICES.txt" || fail "THIRD-PARTY-NOTICES.txt does not mention zlib"
grep -q 'BSD-3-Clause' "$top/THIRD-PARTY-NOTICES.txt" || fail "THIRD-PARTY-NOTICES.txt does not mention BSD-3-Clause"

# Archive README must include the INSTALL-ON-DEVICE note (T-M7-03b)
grep -q 'Install on device' "$top/README.md" || fail "README.md missing Install on device section"
grep -q 'sha256sum -c' "$top/README.md" || fail "README.md missing sha256sum -c instruction"
grep -q 'realmrun-probe' "$top/README.md" || fail "README.md missing realmrun-probe instruction"
grep -q 'Ziji' "$top/README.md" || fail "README.md missing Ziji GPG key note"

for c in realmrun-manifest-check realmrun-records realmrun-rules realmrun-combat \
         realmrun-res realmrun-ui realmrun-scn realmrun-campaign realmrun-probe \
         realmrun-mapview; do
    [ -x "$top/bin/$c" ] || fail "core CLI missing/not executable: bin/$c"
done

# independent allowlist / forbidden-marker check on the extracted tree
forb=$(find "$top" -type f \
        | grep -Ei '\.(exe|dll|pcx|ogg|wav|smk|res|w3c|dat|rul|bmp|sav|ttf|rar|zip)$' || true)
[ -z "$forb" ] || fail "forbidden file type(s) in archive: $forb"
paths=$(find "$top" \( -name gamedata -o -name rea \) -print || true)
[ -z "$paths" ] || fail "forbidden path(s) in archive: $paths"

# --- the real guard rejects a tampered archive ------------------------------
# Rebuild a tarball with an injected game-art file and confirm package.sh's own
# --audit mode fails on it (so the guard is exercised, not just re-implemented).
mkdir -p "$work/tamper/$pkg/bin"
cp "$top/LICENSE" "$work/tamper/$pkg/LICENSE"
printf 'not real art\n' > "$work/tamper/$pkg/sneaky.pcx"
( cd "$work/tamper" && tar czf "$work/tamper.tar.gz" "$pkg" )
if sh "$pkg_sh" --audit "$work/tamper.tar.gz" "$pkg" >"$work/auditlog" 2>&1; then
    cat "$work/auditlog" >&2
    fail "package --audit accepted a tampered archive (sneaky.pcx)"
fi
grep -q 'AUDIT FAILED' "$work/auditlog" || fail "audit did not report AUDIT FAILED"

# --- run 2 + determinism ----------------------------------------------------
sh "$pkg_sh" --arch "$arch" --version "$ver" --out "$work/out2" >"$work/log2" 2>&1 \
    || { cat "$work/log2" >&2; fail "package run 2 failed"; }
tb2="$work/out2/$pkg.tar.gz"
[ -f "$tb2" ] || fail "run 2 did not produce $tb2"

h1=$(sha256_of "$tb1")
h2=$(sha256_of "$tb2")
[ "$h1" = "$h2" ] || fail "non-deterministic archive: $h1 != $h2"

echo "test_package: OK (arch=$arch sha256=$h1, notices + allowlist audit + determinism verified)"
exit 0
