#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Site release packaging for goodoldgames.dev (the warlords3-native-port downloads).
# Produces, under --out DIR (default build-release/, gitignored):
#   warlords3-native-port-<ver>-linux-<arch>.tar.gz   (port archive / online-wizard payload)
#   warlords3-native-port-<ver>-linux-<arch>.run      (self-extracting GUI setup, via tools/make-run.sh)
#   warlords3-setup-wizard-linux-<arch>               (standalone online GUI setup wizard)
#   SHA256SUMS-<arch>
# Layout of the archive top dir warlords3-native-port-<ver>-linux-<arch>/ (exact allowlist):
#   LICENSE LICENSE-docs README.md THIRD-PARTY-NOTICES.txt VERSION install setup-gui cover.png
#   bin/realmrun bin/warlords3-setup-gui share/campaign_art/{Elves,Giants}_Campaign.pcx
# install + setup-gui + warlords3_online_setup_gui.cpp come from packaging/linux/, cover.png (VIM1S
# Games tile, 309x156 PNG, original Pixellab art) from packaging/vim1s/ and is copied verbatim. The two
# campaign PCX portraits are original Pixellab art too, but .pcx never goes into git (LEGAL §5), so they
# are an input (--campaign-art DIR, defaulting to stage/campaign_art if present). When --setup-gui BIN is
# omitted on a native host, packaging/linux/warlords3_online_setup_gui.cpp is compiled automatically for
# WARLORDS3_SETUP_VERSION=<ver>. NO game data is ever packed: the archive is audited against the allowlist
# + LEGAL §5 markers and fails otherwise.
#
# The engine is built here (Release (-O3), reproducible flags) for the HOST arch; the stripped binary stays
# well under the D-019 budget. An existing binary may be supplied with --engine BIN instead.
# aarch64: run this script natively on arm64 (board-class Debian, an arm64 chroot under
# qemu-user, or the Mac's Lima VM) - the cross toolchain build has no libvorbisfile (music) by design.
#
# Usage: tools/make-release.sh --version VER [--setup-gui BIN] [--campaign-art DIR]
#                              [--arch x86_64|aarch64] [--engine BIN] [--out DIR] [--no-run]
set -eu
root=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd -P)
ver='' arch='' engine='' gui='' art='' inno='' out=build-release no_run=0
while [ $# -gt 0 ]; do
    case $1 in
        --version) ver=$2; shift 2;;
        --arch) arch=$2; shift 2;;
        --engine) engine=$2; shift 2;;
        --setup-gui) gui=$2; shift 2;;
        --campaign-art) art=$2; shift 2;;
        --innoextract) inno=$2; shift 2;;
        --out) out=$2; shift 2;;
        --no-run) no_run=1; shift;;
        -h|--help) sed -n '3,26p' "$0"; exit 0;;
        *) echo "make-release: unknown argument: $1" >&2; exit 2;;
    esac
done
if [ -z "$art" ] && [ -d "$root/stage/campaign_art" ]; then
    art="$root/stage/campaign_art"
fi
if [ -z "$ver" ] || [ -z "$art" ]; then
    echo "make-release: --version and --campaign-art (or stage/campaign_art) are required" >&2
    exit 2
fi
host=$(uname -m); case $host in amd64) host=x86_64;; arm64) host=aarch64;; esac
[ -n "$arch" ] || arch=$host
case $arch in x86_64|aarch64) ;; *) echo "make-release: unsupported arch $arch" >&2; exit 2;; esac
if [ -z "$inno" ] && [ -d "$root/stage/innoextract/$arch" ]; then
    inno="$root/stage/innoextract/$arch"
fi

src_ver=$(sed -n 's/^#define REALMRUN_VERSION "\(.*\)"$/\1/p' "$root/src/main.c")
[ "$src_ver" = "$ver" ] || { echo "make-release: src/main.c REALMRUN_VERSION is '$src_ver', not '$ver'" >&2; exit 1; }
for f in Elves_Campaign.pcx Giants_Campaign.pcx; do [ -f "$art/$f" ] || { echo "make-release: missing $art/$f" >&2; exit 1; }; done

if [ -z "${SOURCE_DATE_EPOCH:-}" ]; then
    SOURCE_DATE_EPOCH=$(cd "$root" && git log -1 --format=%ct 2>/dev/null || echo 0)
fi
export SOURCE_DATE_EPOCH
mkdir -p "$out"; out=$(CDPATH='' cd -- "$out" && pwd -P)

# --- engine & setup-gui -------------------------------------------------------
if [ -z "$engine" ]; then
    [ "$arch" = "$host" ] || { echo "make-release: building $arch needs an $arch host (or pass --engine)" >&2; exit 1; }
    bdir="$out/build-$arch"
    repro="-ffile-prefix-map=$root=. -ffile-prefix-map=$bdir=."
    mtune_opt=OFF
    [ "$arch" != aarch64 ] || mtune_opt=ON
    cmake -S "$root" -B "$bdir" -G Ninja -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_C_FLAGS="$repro" -DREALMRUN_TUNE_A35=OFF -DREALMRUN_MTUNE_A35="$mtune_opt" >/dev/null
    cmake --build "$bdir" --target realmrun
    engine="$bdir/realmrun"
fi
if [ -z "$gui" ]; then
    [ "$arch" = "$host" ] || { echo "make-release: building $arch setup-gui needs an $arch host (or pass --setup-gui)" >&2; exit 1; }
    mkdir -p "$out/build-$arch"
    gui="$out/build-$arch/warlords3-setup-gui"
    cxx_static=''
    [ "$(uname -s)" = Linux ] && cxx_static="-static-libstdc++ -static-libgcc"
    # shellcheck disable=SC2046,SC2086
    "${CXX:-c++}" -std=c++17 -O2 -Wall -Wextra $cxx_static \
        "-ffile-prefix-map=$root=." "-ffile-prefix-map=$out/build-$arch=." \
        -DWARLORDS3_SETUP_VERSION="\"$ver\"" \
        "$root/packaging/linux/warlords3_online_setup_gui.cpp" \
        $(pkg-config --cflags --libs sdl2) -lpthread -o "$gui"
fi
grep -q "realmrun v$ver" "$gui" || { echo "make-release: $gui does not say 'realmrun v$ver'" >&2; exit 1; }
file -b "$engine" | grep -q "$( [ "$arch" = x86_64 ] && echo x86-64 || echo aarch64 )" || { echo "make-release: $engine is not an $arch ELF" >&2; exit 1; }
file -b "$gui" | grep -q "$( [ "$arch" = x86_64 ] && echo x86-64 || echo aarch64 )" || { echo "make-release: $gui is not an $arch ELF" >&2; exit 1; }

# --- stage --------------------------------------------------------------------
pkg="warlords3-native-port-$ver-linux-$arch"
stage="$out/stage-$arch"; rm -rf "$stage"; mkdir -p "$stage/$pkg/bin" "$stage/$pkg/share/campaign_art"
p="$stage/$pkg"
for d in LICENSE LICENSE-docs README.md THIRD-PARTY-NOTICES.txt; do install -m 644 "$root/$d" "$p/$d"; done
printf '%s linux-%s\n' "$ver" "$arch" > "$p/VERSION"; chmod 644 "$p/VERSION"
install -m 755 "$root/packaging/linux/install" "$p/install"
install -m 755 "$root/packaging/linux/setup-gui" "$p/setup-gui"
install -m 644 "$root/packaging/linux/sdl-fallback.sh" "$p/sdl-fallback.sh"
install -m 644 "$root/packaging/vim1s/cover.png" "$p/cover.png"
strip_tool="strip"
if [ "$arch" != "$host" ]; then
    if [ "$arch" = aarch64 ] && command -v aarch64-linux-gnu-strip >/dev/null 2>&1; then
        strip_tool="aarch64-linux-gnu-strip"
    elif command -v llvm-strip >/dev/null 2>&1; then
        strip_tool="llvm-strip"
    else
        strip_tool=":"
    fi
fi
install -m 755 "$engine" "$p/bin/realmrun"; $strip_tool "$p/bin/realmrun"
install -m 755 "$gui" "$p/bin/warlords3-setup-gui"; $strip_tool "$p/bin/warlords3-setup-gui"
wiz="$out/warlords3-setup-wizard-linux-$arch"
install -m 755 "$p/bin/warlords3-setup-gui" "$wiz"
for f in Elves_Campaign.pcx Giants_Campaign.pcx; do install -m 644 "$art/$f" "$p/share/campaign_art/$f"; done
# Bundled innoextract (zlib license, offline GOG .exe extraction) with its private boost libraries.
nlibs=0
if [ -n "$inno" ]; then
    [ -x "$inno/innoextract" ] && [ -x "$inno/innoextract.bin" ] || { echo "make-release: $inno lacks innoextract + innoextract.bin" >&2; exit 1; }
    mkdir -p "$p/tools/innoextract/lib"
    install -m 755 "$inno/innoextract" "$p/tools/innoextract/innoextract"
    install -m 755 "$inno/innoextract.bin" "$p/tools/innoextract/innoextract.bin"
    for l in "$inno"/lib/*.so*; do
        [ -f "$l" ] || continue
        install -m 644 "$l" "$p/tools/innoextract/lib/"
        nlibs=$((nlibs + 1))
    done
fi
cmp -s "$root/packaging/vim1s/cover.png" "$p/cover.png" || { echo "make-release: cover.png changed while staging" >&2; exit 1; }

# --- deterministic archive ----------------------------------------------------
tb="$out/$pkg.tar.gz"
( cd "$stage" && find "$pkg" -exec touch -h -d "@$SOURCE_DATE_EPOCH" {} + && \
  tar --sort=name --format=gnu --owner=0 --group=0 --numeric-owner --mtime="@$SOURCE_DATE_EPOCH" -cf - "$pkg" ) \
  | gzip -9n > "$tb"
( cd "$out" && sha256sum "$pkg.tar.gz" | awk '{print $1}' > "$pkg.tar.gz.sha256" )

# --- audit: exact allowlist + LEGAL §5 markers (no game data) -----------------
allow="LICENSE LICENSE-docs README.md THIRD-PARTY-NOTICES.txt VERSION install setup-gui sdl-fallback.sh cover.png bin/realmrun bin/warlords3-setup-gui share/campaign_art/Elves_Campaign.pcx share/campaign_art/Giants_Campaign.pcx tools/innoextract/innoextract tools/innoextract/innoextract.bin"
dirs="bin share share/campaign_art tools tools/innoextract tools/innoextract/lib"
bad=''
for m in $(tar tzf "$tb"); do
    case $m in "$pkg/") continue;; "$pkg/"*) r=${m#"$pkg"/};; *) bad="$bad outside:$m"; continue;; esac
    r=${r%/}
    case $r in tools/innoextract/lib/lib*.so*) continue;; esac   # bundled innoextract runtime libs
    ok=0; for a in $allow $dirs; do [ "$a" = "$r" ] && ok=1; done
    [ $ok = 1 ] || bad="$bad not-allowed:$r"
    case $r in share/campaign_art/*_Campaign.pcx) continue;; esac   # our own Pixellab portraits (exact paths)
    printf '%s\n' "$r" | grep -Eiq '\.(exe|dll|pcx|ogg|wav|smk|res|w3c|dat|rul|bmp|sav|eml|arm|itm|her|cit|pgs|flg|rar|zip|gog|snap|gzf|ttf)$|(^|/)(gamedata|rea)/' && bad="$bad forbidden:$r"
done
n=$(tar tzf "$tb" | grep -vc '/$'); exp=13; [ -n "$inno" ] && exp=$((13 + 2 + nlibs)); [ "$n" -eq "$exp" ] || bad="$bad file-count:$n(expected $exp)"
[ -z "$bad" ] || { echo "make-release: AUDIT FAILED for $tb:$bad" >&2; exit 1; }
tar xzOf "$tb" "$pkg/cover.png" | cmp -s - "$root/packaging/vim1s/cover.png" || { echo "make-release: cover.png in archive differs" >&2; exit 1; }

sums="$out/SHA256SUMS-$arch"
( cd "$out" && sha256sum "$pkg.tar.gz" "warlords3-setup-wizard-linux-$arch" ) > "$sums"
if [ "$no_run" -eq 0 ]; then
    sh "$root/tools/make-run.sh" "$tb" "$out/$pkg.run"
    ( cd "$out" && sha256sum "$pkg.run" ) >> "$sums"
fi
cat "$sums"
