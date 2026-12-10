#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Release packaging (T-M7-03): build realmrun (optimized) for x86_64 (native) and
# aarch64 (cross, via cmake/toolchain-aarch64-linux-gnu.cmake like
# tools/ci-arm64.sh) into out-of-tree build dirs, `cmake --install` each into a
# staging dir, and produce a deterministic
#   realmrun-<version>-linux-<arch>.tar.gz
# plus a SHA256SUMS file, under --out DIR (default build-package/, gitignored).
#
# The SDL front-end (the `realmrun` engine exe + `realmrun-view`) is included
# only when SDL2 for that arch was present at configure time; otherwise the
# archive is the core command-line tools only and the script says so.
#
# LEGAL.md §2/§5: an archive may contain ONLY our own binaries and the
# licence/credit/notice text. This script enforces that with an explicit
# allowlist of installed files AND a post-pack audit that fails if the archive
# holds anything outside the allowlist or any LEGAL §5 forbidden marker
# (forbidden extensions / gamedata or rea paths / decompiler artefacts). It
# NEVER includes game data, manifests with private paths, assets or originals.
#
# Determinism: sorted member names, fixed mtime (SOURCE_DATE_EPOCH or the last
# commit time), numeric owner/group 0, GNU format (no atime/ctime), gzip -n
# (no embedded name/timestamp), and reproducible compiles (-ffile-prefix-map,
# Release => NDEBUG). Two runs over the same source produce the same sha256.
#
# Build type: MinSizeRel by default. BACKLOG item 22 fixed the gcc 14 Release
# build warning-free. Re-evaluated against D-019 (size <= 2 MiB):
# Measured stripped sizes (x86_64 host / aarch64 cross):
#   - x86_64 realmrun:       MinSizeRel 162,808 B (159 KiB) vs Release 285,648 B (279 KiB, +75%)
#   - x86_64 realmrun-view:  MinSizeRel  23,024 B ( 22 KiB) vs Release  27,112 B ( 26 KiB)
#   - aarch64 realmrun-scn:  MinSizeRel 133,592 B (130 KiB) vs Release 199,096 B (194 KiB, +49%)
#   - aarch64 realmrun-campaign/ui: MinSizeRel 68,008 B vs Release 133,528 B (+96%)
# Both build types fit well within the D-019 budget (<= 2 MiB), but Release is
# significantly larger. MinSizeRel (-Os, NDEBUG/optimized) is retained as the default
# per D-019's size-first requirement (keep MinSizeRel if Release exceeds or is equal-
# but-larger). Override with --build-type or REALMRUN_BUILD_TYPE.
#
# Usage:
#   tools/package.sh [--out DIR] [--arch "x86_64 aarch64"] [--version VER]
#                    [--build-type TYPE]
#
# Env overrides: REALMRUN_VERSION, REALMRUN_BUILD_TYPE, SOURCE_DATE_EPOCH,
#                CC/CXX (e.g. clang), CMAKE_BUILD_PARALLEL_LEVEL.
set -eu

root=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd -P)
toolchain="$root/cmake/toolchain-aarch64-linux-gnu.cmake"

out=build-package
arch_list=
version=${REALMRUN_VERSION:-}
build_type=${REALMRUN_BUILD_TYPE:-MinSizeRel}
audit_only_tb=
audit_only_pkg=

while [ $# -gt 0 ]; do
    case $1 in
        --out)     out=$2; shift 2;;
        --out=*)   out=${1#--out=}; shift;;
        --arch)    arch_list=$2; shift 2;;
        --arch=*)  arch_list=${1#--arch=}; shift;;
        --version) version=$2; shift 2;;
        --version=*) version=${1#--version=}; shift;;
        --build-type) build_type=$2; shift 2;;
        --build-type=*) build_type=${1#--build-type=}; shift;;
        # Audit an existing tarball against the allowlist + forbidden markers
        # and exit (used by tests/test_package.sh to exercise the real guard).
        --audit)   audit_only_tb=$2; audit_only_pkg=$3; shift 3;;
        -h|--help)
            sed -n '3,44p' "$0"; exit 0;;
        *) echo "package: unknown argument: $1" >&2; exit 2;;
    esac
done

# Absolute --out so `cd` into staging dirs during packing stays correct.
mkdir -p "$out"
out=$(CDPATH='' cd -- "$out" && pwd -P)

# --- version ----------------------------------------------------------------
# --version / $REALMRUN_VERSION win; otherwise git describe (tags, else short
# commit), else "unknown". (The CMake project() carries no VERSION today.)
if [ -z "$version" ]; then
    if version=$(cd "$root" && git describe --tags --always --dirty 2>/dev/null) \
       && [ -n "$version" ]; then
        :
    else
        version=unknown
    fi
fi

# --- deterministic timestamp ------------------------------------------------
if [ -z "${SOURCE_DATE_EPOCH:-}" ]; then
    SOURCE_DATE_EPOCH=$(cd "$root" && git log -1 --format=%ct 2>/dev/null || true)
    [ -n "${SOURCE_DATE_EPOCH:-}" ] || SOURCE_DATE_EPOCH=0
fi
export SOURCE_DATE_EPOCH

# --- host arch + default arch list ------------------------------------------
host_arch=$(uname -m)
case $host_arch in
    x86_64|amd64)  host_arch=x86_64;;
    aarch64|arm64) host_arch=aarch64;;
esac
[ -n "$arch_list" ] || arch_list="x86_64 aarch64"

: "${CMAKE_BUILD_PARALLEL_LEVEL:=2}"
export CMAKE_BUILD_PARALLEL_LEVEL

# --- allowlist (paths relative to the archive top directory) ----------------
# Core CLIs + docs are required; the SDL front-end is optional (present only
# when SDL2 was found). The archive must be a SUBSET of this list.
core_files="bin/realmrun-manifest-check bin/realmrun-records bin/realmrun-rules \
bin/realmrun-combat bin/realmrun-res bin/realmrun-ui bin/realmrun-scn \
bin/realmrun-campaign bin/realmrun-probe bin/realmrun-mapview"
doc_files="LICENSE LICENSE-docs README.md CREDITS.md THIRD-PARTY-NOTICES.txt"
sdl_files="bin/realmrun bin/realmrun-view"
allow_dirs=" bin "   # permitted directory members (plus the top dir itself)

allowlist="$core_files $doc_files $sdl_files"

# Forbidden markers (LEGAL §5): game/binary extensions + gamedata/rea paths.
forbidden_ext='\.(exe|dll|pcx|ogg|wav|smk|res|w3c|dat|rul|bmp|sav|eml|arm|itm|her|cit|pgs|flg|rar|zip|gog|snap|gzf|ttf)$'
forbidden_path='(^|/)(gamedata|rea)/'

sha256_of() {
    if command -v sha256sum >/dev/null 2>&1; then sha256sum "$1"
    else shasum -a 256 "$1"; fi | awk '{print $1}'
}

in_list() {  # in_list NEEDLE "space separated list"
    for _w in $2; do [ "$_w" = "$1" ] && return 0; done
    return 1
}

# audit_archive TARBALL PKGNAME  -> non-zero on any violation
audit_archive() {
    _tb=$1; _pkg=$2
    _bad=
    _missing=
    _seen=
    # List members to a temp file; `while IFS= read` keeps names with spaces
    # intact and does not disturb IFS for the in_list() calls in the body.
    # (GNU tar lists directories with a trailing slash.)
    _list=$(mktemp "${TMPDIR:-/tmp}/realmrun-pkg-audit.XXXXXX")
    tar tzf "$_tb" > "$_list"
    while IFS= read -r _m; do
        [ -n "$_m" ] || continue
        # strip the top-dir prefix; the top dir itself lists as "$_pkg/"
        case $_m in
            "$_pkg/") continue;;
            "$_pkg/"*) _rel=${_m#"$_pkg"/};;
            *) _bad="$_bad outside-topdir:$_m"; continue;;
        esac
        # forbidden markers apply to every member, dirs included
        if printf '%s\n' "$_rel" | grep -Eiq "$forbidden_ext" \
           || printf '%s\n' "$_rel" | grep -Eiq "$forbidden_path"; then
            _bad="$_bad forbidden:$_rel"
            continue
        fi
        case $_rel in
            */)  # directory member
                _d=${_rel%/}
                in_list "$_d" "$allow_dirs" || _bad="$_bad dir-not-allowed:$_rel"
                ;;
            *)   # file member
                if in_list "$_rel" "$allowlist"; then
                    _seen="$_seen $_rel"
                else
                    _bad="$_bad not-in-allowlist:$_rel"
                fi
                ;;
        esac
    done < "$_list"
    rm -f "$_list"
    # required files must all be present
    for _r in $core_files $doc_files; do
        in_list "$_r" "$_seen" || _missing="$_missing $_r"
    done
    if [ -n "$_bad" ] || [ -n "$_missing" ]; then
        echo "package: AUDIT FAILED for $_tb" >&2
        [ -n "$_bad" ] && { echo "  violations:" >&2; for _x in $_bad; do echo "    $_x" >&2; done; }
        [ -n "$_missing" ] && { echo "  missing required:" >&2; for _x in $_missing; do echo "    $_x" >&2; done; }
        return 1
    fi
    return 0
}

# Defence-in-depth: scan staged non-binary, non-doc files for decompiler
# artefacts (LEGAL §5). grep -I skips binaries; docs are excluded like
# tools/check-clean.sh. Our archives ship only binaries + docs, so this is a
# belt-and-braces net that should always pass.
audit_staged_text() {
    _stage=$1
    _hits=$(find "$_stage" -type f ! -name '*.md' ! -name '*.txt' \
            ! -name 'LICENSE*' ! -name 'README*' -exec \
            grep -lIE '\bFUN_[0-9a-fA-F]{6,}|\bDAT_00[0-9a-fA-F]+|\bundefined[1248]\b|_{2}thiscall' {} + 2>/dev/null || true)
    if [ -n "$_hits" ]; then
        echo "package: decompiler artefacts found in staged files:" >&2
        echo "$_hits" >&2
        return 1
    fi
    return 0
}

# Audit-only mode (tests): check an existing tarball against the real guard.
if [ -n "$audit_only_tb" ]; then
    if audit_archive "$audit_only_tb" "$audit_only_pkg"; then
        echo "package: audit OK for $audit_only_tb"
        exit 0
    fi
    exit 1
fi

echo "package: version=$version  out=$out  arch='$arch_list'  build=$build_type  SOURCE_DATE_EPOCH=$SOURCE_DATE_EPOCH"

tarballs=

for arch in $arch_list; do
    cross=0
    cmake_extra=
    case $arch in
        "$host_arch") cross=0;;
        aarch64)
            cross=1
            cmake_extra="-DCMAKE_TOOLCHAIN_FILE=$toolchain"
            if ! command -v aarch64-linux-gnu-gcc >/dev/null 2>&1; then
                echo "package: aarch64-linux-gnu-gcc not found; install gcc-aarch64-linux-gnu libc6-dev-arm64-cross" >&2
                exit 1
            fi
            ;;
        x86_64)
            echo "package: cannot cross-build x86_64 from $host_arch" >&2
            exit 1;;
        *)
            echo "package: unsupported arch '$arch'" >&2
            exit 2;;
    esac

    pkg="realmrun-$version-linux-$arch"
    build_dir="$out/build-$arch"
    stage_root="$out/stage-$arch"
    stage="$stage_root/$pkg"

    echo "package: === $arch (cross=$cross) -> $pkg ==="
    rm -rf "$build_dir" "$stage_root"
    mkdir -p "$stage"

    # Reproducible compiles: map the source + build paths to '.' so the output
    # does not depend on where this script was run from.
    repro="-ffile-prefix-map=$root=. -ffile-prefix-map=$build_dir=."

    # shellcheck disable=SC2086
    cmake -S "$root" -B "$build_dir" -G Ninja \
          -DCMAKE_BUILD_TYPE="$build_type" \
          -DCMAKE_C_FLAGS="$repro" \
          $cmake_extra
    cmake --build "$build_dir"
    cmake --install "$build_dir" --prefix "$stage" >/dev/null

    # SDL front-end present only if the engine exe got installed.
    if [ -f "$stage/bin/realmrun" ]; then
        echo "package: $arch: SDL front-end INCLUDED (realmrun + realmrun-view)"
    else
        echo "package: $arch: SDL front-end absent -> core CLIs only (SDL2 for $arch not found)"
    fi

    # Append short INSTALL-ON-DEVICE note to the staged archive README.md
    cat >> "$stage/README.md" << 'EOF'

## Install on device

1. Verify archive integrity:
   sha256sum -c --ignore-missing SHA256SUMS
   (Note: GPG release signing remains open; requires the maintainer's key.)
2. Unpack the release archive:
   tar xzf realmrun-<version>-linux-<arch>.tar.gz
   cd realmrun-<version>-linux-<arch>
3. Run hardware probe (installer step 1, docs/INSTALLER.md):
   ./bin/realmrun-probe
EOF

    audit_staged_text "$stage"

    tarball="$out/$pkg.tar.gz"
    rm -f "$tarball"
    # Deterministic tar: sorted names, fixed mtime, numeric owner 0, GNU format
    # (no atime/ctime), piped through gzip -n (no embedded name/mtime).
    ( cd "$stage_root" && tar \
        --sort=name \
        --format=gnu \
        --mtime="@$SOURCE_DATE_EPOCH" \
        --owner=0 --group=0 --numeric-owner \
        -cf - "$pkg" ) | gzip -n -9 > "$tarball"

    audit_archive "$tarball" "$pkg"
    echo "package: $arch: wrote $tarball ($(sha256_of "$tarball"))"

    tarballs="$tarballs $pkg.tar.gz"

    # build/staging are scratch; keep only the archives under --out.
    rm -rf "$build_dir" "$stage_root"
done

# --- SHA256SUMS over the produced archives ----------------------------------
( cd "$out"
  : > SHA256SUMS
  for t in $tarballs; do
      printf '%s  %s\n' "$(sha256_of "$t")" "$t" >> SHA256SUMS
  done )
echo "package: wrote $out/SHA256SUMS"
echo "package: Install-on-device instructions (archive README.md):"
echo "  1. sha256sum -c --ignore-missing SHA256SUMS (GPG release signing open; requires the maintainer's key)"
echo "  2. tar xzf realmrun-<version>-linux-<arch>.tar.gz"
echo "  3. cd realmrun-<version>-linux-<arch> && ./bin/realmrun-probe"
echo "package: OK"
