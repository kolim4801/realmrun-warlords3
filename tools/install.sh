#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# T-M7-01: read-only installer planning. No temporary files, extraction or network.
set -eu
LC_ALL=C
export LC_ALL

die() { printf 'install: %s\n' "$*" >&2; exit 1; }
usage() {
    cat <<'EOF'
Usage: install.sh --dry-run (--data-dir DIR | --gog-installer FILE) [options]
       install.sh --prefix DIR (--data-dir DIR) [--no-build] [options]   (real install)
       install.sh --prefix DIR --uninstall                               (real uninstall)
       install.sh --dry-run --uninstall [path options]
  --mod-archive NAME=PATH   Repeat for frontier, huge-wars, elves-return (required)
  --probe-json FILE        realmrun-probe/1 JSON; otherwise discover a built probe
  --input LIST             Override detected classes (comma-separated):
                           controller,touch,mouse,keyboard,pen,joystick
  --prefix DIR             Binary/build prefix (default: $HOME/.local for dry-run;
                           REQUIRED and explicit for a real install/uninstall)
  --xdg-data-home DIR       Override XDG_DATA_HOME (default: $HOME/.local/share)
  --xdg-config-home DIR     Override XDG_CONFIG_HOME (default: $HOME/.config)
  --xdg-cache-home DIR      Override XDG_CACHE_HOME (default: $HOME/.cache)
  --no-build               Real install: skip the cmake build (no engine binary)
  --uninstall              Remove only manifest-recorded realmrun paths
  --dry-run                Print all steps and generated content; write nothing
  --help                   Show help
Real install writes only the fully-specified components (preset, NEW launcher,
probe.json, optional cmake build + engine binary) under --prefix and the XDG
roots, staged then moved atomically, recording every path in an install
manifest for an exact --uninstall; a re-run is idempotent. It refuses /, $HOME
itself, and a non-empty foreign directory without a realmrun install marker.
Mod/overlay extraction and --gog-installer extraction stay FAIL-CLOSED: the
per-archive allowlist/stock inventory is an open spec item (never guessed).
LEGAL section 6 Q8 is open: fetch it yourself and pass --mod-archive.
REALMRUN_MANIFEST_DIR may select a custom trusted manifest directory, e.g. for
synthetic tests. Default: manifests/ beside this source tree (hash lists only).
Native data rows are verified; exe/DLL/shim/batch rows are never used. Current
manifests describe a combined installed tree, not a complete stock GOG inventory.
EOF
}

repo=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd -P)
dry_run=0 uninstall=0 data_dir='' gog_installer='' probe_file='' chosen='' input_override=0
no_build=0 prefix_explicit=0
frontier='' huge_wars='' elves_return=''
prefix=${HOME:?HOME must be set}/.local
data_home=${XDG_DATA_HOME:-$HOME/.local/share}
config_home=${XDG_CONFIG_HOME:-$HOME/.config}
cache_home=${XDG_CACHE_HOME:-$HOME/.cache}
while [ "$#" -gt 0 ]; do
    case $1 in
        --help|-h) usage; exit 0 ;;
        --dry-run) dry_run=1; shift; continue ;;
        --no-build) no_build=1; shift; continue ;;
        --uninstall) uninstall=1; shift; continue ;;
        --data-dir|--gog-installer|--mod-archive|--probe-json|--input|--prefix|--xdg-data-home|--xdg-config-home|--xdg-cache-home)
            [ "$#" -ge 2 ] && [ -n "$2" ] || die "missing value for $1"
            case $2 in --*) die "missing value for $1" ;; esac ;;
        *) die "unknown option: $1 (see --help)" ;;
    esac
    case $1 in
        --data-dir) data_dir=$2 ;;
        --gog-installer) gog_installer=$2 ;;
        --probe-json) probe_file=$2 ;;
        --input) chosen=$2; input_override=1 ;;
        --prefix) prefix=$2; prefix_explicit=1 ;;
        --xdg-data-home) data_home=$2 ;;
        --xdg-config-home) config_home=$2 ;;
        --xdg-cache-home) cache_home=$2 ;;
        --mod-archive)
            case $2 in *=?*) ;; *) die 'expected --mod-archive NAME=PATH' ;; esac
            name=${2%%=*}; archive=${2#*=}
            case $name in
                frontier) [ -z "$frontier" ] || die 'duplicate frontier archive'; frontier=$archive ;;
                huge-wars) [ -z "$huge_wars" ] || die 'duplicate huge-wars archive'; huge_wars=$archive ;;
                elves-return) [ -z "$elves_return" ] || die 'duplicate elves-return archive'; elves_return=$archive ;;
                *) die "unknown mod: $name (use frontier, huge-wars, elves-return)" ;;
            esac ;;
    esac
    shift 2
done

# Normalise an absolute path lexically, then resolve its existing ancestor.
# This also catches a destination symlink pointing back into the source tree.
absolute_path() (
    case $1 in /*) path=$1 ;; *) path=$PWD/$1 ;; esac
    path=$(printf '%s\n' "$path" | awk -F/ '{
        for(i=1;i<=NF;i++) if($i!="" && $i!=".") {
            if($i=="..") {if(n) n--} else a[++n]=$i
        }
        for(i=1;i<=n;i++) printf "/%s",a[i]; if(!n) printf "/"; print ""
    }')
    tail_path=
    while [ ! -d "$path" ]; do
        [ ! -L "$path" ] || exit 1
        tail_path=/${path##*/}$tail_path
        path=${path%/*}; [ -n "$path" ] || path=/
    done
    path=$(CDPATH='' cd -- "$path" && pwd -P) || exit 1
    printf '%s%s\n' "${path%/}" "$tail_path"
)
safe_path() {
    # Never inspect a Proton/Wine installation, even when passed explicitly.
    lower=$(printf '%s' "$1" | tr '[:upper:]' '[:lower:]')
    case $lower in
        */steamapps/*|*/compatdata/*|*/.steam/*|*/proton/*|*/.wine*|*/wineprefix/*)
            die "Proton/Wine path is forbidden: $1" ;;
    esac
}

# --- real install/uninstall ---------------------------------------------------
# Every write happens through these helpers, which record each created path in a
# manifest; --uninstall removes exactly that set (files/trees first, then rmdir
# of realmrun-owned directories only when empty). Writes land under --prefix and
# the XDG roots only; user game data (--data-dir) is never written.
MANIFEST=''
record() { MANIFEST=${MANIFEST}$1' '$2'
'; }
ensure_dir() {
    [ -d "$1" ] && return 0
    parent=${1%/*}; [ -n "$parent" ] || parent=/
    [ "$parent" = "$1" ] || ensure_dir "$parent"
    mkdir "$1" || die "cannot create directory: $1"
    record d "$1"
}
commit_file() {  # staged-source final-destination (source is consumed)
    dest_dir=${2%/*}; [ -n "$dest_dir" ] || dest_dir=/
    ensure_dir "$dest_dir"
    mv -f -- "$1" "$2" || die "cannot install file: $2"
    record f "$2"
}
copy_file() {    # source final-destination (source is kept, e.g. the built exe)
    dest_dir=${2%/*}; [ -n "$dest_dir" ] || dest_dir=/
    ensure_dir "$dest_dir"
    cp -- "$1" "$2" || die "cannot install file: $2"
    record f "$2"
}
remove_manifest_paths() {  # manifest-text
    printf '%s\n' "$1" | awk 'NF{a[++n]=$0} END{for(i=n;i>=1;i--) print a[i]}' | \
    while IFS=' ' read -r kind target; do
        [ -n "$target" ] || continue
        # Review hardening: never act on a manifest path outside the realmrun
        # roots (a tampered manifest must not widen what uninstall removes).
        case $target in */../*|*/..|*/./*|*/.) continue ;; esac
        if [ "$kind" != d ]; then
            case $target in
                "$prefix"/*|/*/realmrun/*) ;;
                /*/applications/realmrun.desktop|/*/applications/realmrun-[0-9]*.desktop) ;;
                *) printf 'install: skipping manifest path outside realmrun roots: %s\n' "$target" >&2; continue ;;
            esac
        fi
        case $kind in
            f) rm -f -- "$target" ;;
            r) rm -rf -- "$target" ;;
            d) rmdir -- "$target" 2>/dev/null || : ;;
        esac
    done
}
guard_install_prefix() {
    [ "$prefix_explicit" -eq 1 ] || die 'real install requires an explicit --prefix DIR'
    case $prefix in /) die 'refusing to install into the filesystem root /' ;; esac
    pc=$(absolute_path "$prefix") || die "cannot resolve --prefix: $prefix"
    case ${pc:-/} in /) die 'refusing to install into the filesystem root /' ;; esac
    hc=$(absolute_path "$HOME" 2>/dev/null) || hc=$HOME
    # shellcheck disable=SC2016  # the literal text names the HOME variable
    [ "$pc" != "$hc" ] || die 'refusing to install directly into $HOME; pass a dedicated --prefix subdirectory'
    if [ -e "$prefix" ]; then
        [ -d "$prefix" ] || die "--prefix exists and is not a directory: $prefix"
        if [ -n "$(ls -A -- "$prefix" 2>/dev/null)" ] && [ ! -f "$prefix/lib/realmrun/manifest.txt" ]; then
            die "--prefix is a non-empty directory without a realmrun install marker; refusing: $prefix"
        fi
    fi
}
real_uninstall() {
    [ "$prefix_explicit" -eq 1 ] || die 'real uninstall requires an explicit --prefix DIR'
    m=$prefix/lib/realmrun/manifest.txt
    [ -f "$m" ] || die "no realmrun install manifest under $prefix; nothing to uninstall"
    text=$(cat -- "$m") || die 'cannot read install manifest'
    n=$(printf '%s\n' "$text" | awk 'END{print NR}')
    remove_manifest_paths "$text"
    printf 'install: uninstalled %s recorded path(s) under %s; user game files untouched\n' "$n" "$prefix"
}
detect_distro() {
    if [ -n "${REALMRUN_DISTRO:-}" ]; then
        printf '%s\n' "$REALMRUN_DISTRO"
        return 0
    fi
    os_rel=${REALMRUN_OS_RELEASE:-/etc/os-release}
    if [ -r "$os_rel" ]; then
        d_id=$(awk -F= '$1=="ID"{gsub(/["'\''\r]/,"",$2); print tolower($2)}' "$os_rel" 2>/dev/null || :)
        d_like=$(awk -F= '$1=="ID_LIKE"{gsub(/["'\''\r]/,"",$2); print tolower($2)}' "$os_rel" 2>/dev/null || :)
        case " $d_id $d_like " in
            *" void "*) printf 'void\n'; return 0 ;;
            *" arch "*) printf 'arch\n'; return 0 ;;
            *" debian "*|*" ubuntu "*) printf 'debian\n'; return 0 ;;
            *" fedora "*) printf 'fedora\n'; return 0 ;;
        esac
    fi
    printf 'unknown\n'
}
distro_hint() {
    target_distro=$1
    misses=$2
    case $target_distro in
        void)
            pkgs=""
            case " $misses " in *" cmake "*) pkgs="$pkgs cmake" ;; esac
            case " $misses " in *" compiler "*) pkgs="$pkgs base-devel" ;; esac
            case " $misses " in *" pkg-config "*) pkgs="$pkgs pkg-config" ;; esac
            case " $misses " in *" sdl2 "*) pkgs="$pkgs SDL2-devel" ;; esac
            [ -n "$pkgs" ] || pkgs=" cmake base-devel pkg-config SDL2-devel"
            printf '  Package hint (Void): xbps-install -S%s\n' "$pkgs"
            ;;
        arch)
            pkgs=""
            case " $misses " in *" cmake "*) pkgs="$pkgs cmake" ;; esac
            case " $misses " in *" compiler "*) pkgs="$pkgs base-devel" ;; esac
            case " $misses " in *" pkg-config "*) pkgs="$pkgs pkgconf" ;; esac
            case " $misses " in *" sdl2 "*) pkgs="$pkgs sdl2" ;; esac
            [ -n "$pkgs" ] || pkgs=" cmake base-devel pkgconf sdl2"
            printf '  Package hint (Arch): pacman -S%s\n' "$pkgs"
            ;;
        debian|ubuntu)
            pkgs=""
            case " $misses " in *" cmake "*) pkgs="$pkgs cmake" ;; esac
            case " $misses " in *" compiler "*) pkgs="$pkgs build-essential" ;; esac
            case " $misses " in *" pkg-config "*) pkgs="$pkgs pkg-config" ;; esac
            case " $misses " in *" sdl2 "*) pkgs="$pkgs libsdl2-dev" ;; esac
            [ -n "$pkgs" ] || pkgs=" cmake build-essential pkg-config libsdl2-dev"
            printf '  Package hint (Debian/Ubuntu): apt install%s\n' "$pkgs"
            ;;
        fedora)
            pkgs=""
            case " $misses " in *" cmake "*) pkgs="$pkgs cmake" ;; esac
            case " $misses " in *" compiler "*) pkgs="$pkgs gcc" ;; esac
            case " $misses " in *" pkg-config "*) pkgs="$pkgs pkgconf" ;; esac
            case " $misses " in *" sdl2 "*) pkgs="$pkgs SDL2-devel" ;; esac
            [ -n "$pkgs" ] || pkgs=" cmake gcc pkgconf SDL2-devel"
            printf '  Package hint (Fedora): dnf install%s\n' "$pkgs"
            ;;
        *)
            printf '  Package hints:\n'
            printf '    Void: xbps-install -S cmake base-devel pkg-config SDL2-devel\n'
            printf '    Arch: pacman -S cmake base-devel pkgconf sdl2\n'
            printf '    Debian/Ubuntu: apt install cmake build-essential pkg-config libsdl2-dev\n'
            printf '    Fedora: dnf install cmake gcc pkgconf SDL2-devel\n'
            ;;
    esac
}
build_preflight() {
    missing=''
    command -v cmake >/dev/null 2>&1 || missing="$missing cmake"
    c_compiler=''
    if [ -n "${CC:-}" ] && command -v "$CC" >/dev/null 2>&1; then
        c_compiler=$CC
    elif command -v cc >/dev/null 2>&1; then
        c_compiler=cc
    elif command -v gcc >/dev/null 2>&1; then
        c_compiler=gcc
    elif command -v clang >/dev/null 2>&1; then
        c_compiler=clang
    fi
    [ -n "$c_compiler" ] || missing="$missing compiler"

    have_pkg_config=0
    if command -v pkg-config >/dev/null 2>&1; then
        have_pkg_config=1
    else
        missing="$missing pkg-config"
    fi

    have_sdl2=0
    have_sdl2_ttf=0
    if [ "$have_pkg_config" -eq 1 ]; then
        if pkg-config --exists sdl2 2>/dev/null; then
            have_sdl2=1
        fi
        if pkg-config --exists SDL2_ttf 2>/dev/null; then
            have_sdl2_ttf=1
        fi
    fi
    [ "$have_sdl2" -eq 1 ] || missing="$missing sdl2"

    if [ -n "$missing" ]; then
        distro=$(detect_distro)
        printf '  Preflight miss: missing%s\n' "$missing" >&2
        distro_hint "$distro" "$missing" >&2
        die "build preflight failed; install missing dependencies or pass --no-build; stopped before any write"
    fi

    ttf_note='not found (optional)'
    [ "$have_sdl2_ttf" -eq 0 ] || ttf_note='found'
    printf '  Preflight: cmake, %s, pkg-config, SDL2 found (SDL2_ttf optional: %s)\n' "$c_compiler" "$ttf_note"
}
real_install() {
    # guard_install_prefix already ran (before any write). Data stays read-only
    # where the user keeps it; the mod/overlay extraction is NOT performed.
    printf 'install: committing fully-specified components (staged, then atomic move).\n'
    printf '  (?) mod/overlay extraction NOT performed: the per-archive allowlist/stock inventory is an open spec item (INSTALLER.md step 3, LEGAL section 6 Q8); overlay left unpopulated. See docs/research/HANDOFF-LOG.md.\n'

    stage=$(mktemp -d "${TMPDIR:-/tmp}/realmrun-install.XXXXXX") || die 'cannot create staging directory'
    trap 'rm -rf "$stage"' EXIT HUP INT TERM

    m=$prefix/lib/realmrun/manifest.txt
    old=''
    if [ -f "$m" ]; then old=$(cat -- "$m") || old=''; fi

    # Launcher filename: reuse our own prior entry; otherwise the first free
    # realmrun[-N].desktop. A foreign launcher is never overwritten.
    apps=$data_home/applications
    target_desktop=''
    while IFS=' ' read -r kind p; do
        [ "$kind" = f ] || continue
        case $p in "$apps/realmrun.desktop"|"$apps/realmrun-"[0-9]*.desktop) target_desktop=$p ;; esac
    done <<EOF_OLD
$old
EOF_OLD
    if [ -z "$target_desktop" ]; then
        target_desktop=$apps/realmrun.desktop; dn=1
        while [ -e "$target_desktop" ] || [ -L "$target_desktop" ]; do
            dn=$((dn + 1)); target_desktop=$apps/realmrun-$dn.desktop
        done
    fi

    # Stage the generated artefacts (no destination touched yet).
    printf '%s\n' "$probe" > "$stage/probe.json"
    printf '%s\n' "$preset_content" > "$stage/preset"
    printf '%s\n' "$desktop_content" > "$stage/desktop"

    # Optional build before touching the install tree.
    built_binary=''
    if [ "$no_build" -eq 0 ]; then
        command -v cmake >/dev/null 2>&1 || die 'cmake not found; install it or re-run with --no-build'
        printf '  cmake configure + build into %s\n' "$build_dir"
        cmake -S "$repo" -B "$build_dir" -G Ninja -DCMAKE_BUILD_TYPE=Release >&2 || die 'cmake configure failed'
        cmake --build "$build_dir" --parallel 2 >&2 || die 'build failed'
        [ ! -x "$build_dir/realmrun" ] || built_binary=$build_dir/realmrun
    else
        printf '  --no-build: skipping cmake build; %s/bin/realmrun not installed this run\n' "$prefix"
    fi

    # Commit: drop the previously recorded set, then move the fresh one in and
    # record every created path.
    remove_manifest_paths "$old"
    MANIFEST=''
    ensure_dir "$prefix/lib/realmrun"
    if [ "$no_build" -eq 0 ]; then record r "$build_dir"; fi
    [ -z "$built_binary" ] || copy_file "$built_binary" "$prefix/bin/realmrun"
    commit_file "$stage/probe.json" "$cache_home/realmrun/probe.json"
    commit_file "$stage/preset" "$preset"
    commit_file "$stage/desktop" "$target_desktop"

    # The manifest lists itself last so --uninstall removes it too.
    record f "$m"
    printf '%s' "$MANIFEST" > "$stage/manifest"
    mv -f -- "$stage/manifest" "$m" || die "cannot write install manifest: $m"

    printf 'install: wrote preset   %s\n' "$preset"
    printf 'install: wrote launcher %s\n' "$target_desktop"
    printf 'install: wrote probe    %s\n' "$cache_home/realmrun/probe.json"
    [ -z "$built_binary" ] || printf 'install: installed engine %s\n' "$prefix/bin/realmrun"
    printf 'install: manifest %s (re-run idempotently; remove with --prefix %s --uninstall)\n' "$m" "$prefix"
}

for path in "$prefix" "$data_home" "$config_home" "$cache_home"; do
    case $path in /*) ;; *) die "destination must be absolute: $path" ;; esac
    safe_path "$path"
    canonical=$(absolute_path "$path") || die "cannot resolve destination: $path"
    safe_path "$canonical"
    case $canonical/ in "$repo/"*) die "destination must be outside the repo: $path" ;; esac
done
build_dir=$prefix/lib/realmrun/build
preset=$config_home/realmrun/presets/frontier-claw.toml
desktop=$data_home/applications/realmrun.desktop

uninstall_plan() {
    printf '7. Uninstall plan (only realmrun paths; user game files untouched):\n'
    printf '  remove %s\n' "$data_home/realmrun" "$config_home/realmrun" \
        "$cache_home/realmrun" "$desktop" "$prefix/bin/realmrun" "$build_dir"
}
if [ "$uninstall" -eq 1 ]; then
    if [ "$dry_run" -eq 1 ]; then uninstall_plan; exit 0; fi
    real_uninstall
    exit 0
fi
# Real install guards run before any write (and before the slower verification).
[ "$dry_run" -eq 1 ] || guard_install_prefix
[ -z "$data_dir" ] || [ -z "$gog_installer" ] || die 'choose --data-dir OR --gog-installer'
[ -n "$data_dir$gog_installer" ] || die 'provide --data-dir or --gog-installer'

if [ "$dry_run" -eq 1 ]; then
    printf 'Dry-run plan: no files changed; no downloads or extraction.\n'
else
    printf 'Real install: verify everything first, then staged commit; no downloads or extraction.\n'
fi
printf '1. Detect hardware\n'
if [ -n "$probe_file" ]; then
    safe_path "$probe_file"
    probe=$(cat -- "$probe_file") || die "cannot read probe: $probe_file"
else
    probe_bin='' probe_arg=''
    # Invoke only the stdout probe interface. Never pass an output filename.
    for binary in "$repo/build/tools/realmrun-probe" "$repo/build-ci/tools/realmrun-probe" \
        "$prefix/bin/realmrun-probe"; do
        if [ -x "$binary" ]; then
            probe_bin=$binary; probe_arg='-'
            break
        fi
    done
    if [ -z "$probe_bin" ] && command -v realmrun-probe >/dev/null 2>&1; then
        probe_bin=realmrun-probe; probe_arg='-'
    fi
    if [ -z "$probe_bin" ]; then
        for candidate in "$repo/build/realmrun" "$repo/build-ci/realmrun" "$prefix/bin/realmrun"; do
            if [ -x "$candidate" ]; then probe_bin=$candidate; probe_arg='--probe'; break; fi
        done
        if [ -z "$probe_bin" ] && command -v realmrun >/dev/null 2>&1; then
            probe_bin=realmrun; probe_arg='--probe'
        fi
    fi
    probe=
    if [ -n "$probe_bin" ]; then
        if [ "$dry_run" -eq 1 ]; then
            printf '  Would run probe: %s %s\n' "$probe_bin" "$probe_arg"
        else
            printf '  Running probe: %s %s\n' "$probe_bin" "$probe_arg"
        fi
        probe=$("$probe_bin" "$probe_arg") || die "probe failed: $probe_bin $probe_arg"
    else
        arch=$(uname -m)
        case $arch in x86_64|aarch64|arm64|i?86|arm*) ;; *) arch=unknown ;; esac
        probe=$(printf '{"schema":"realmrun-probe/1","cpu":{"arch":"%s"},"input_classes":{},"sdl":{"present":false}}' "$arch")
        printf '  Minimal uname/sys detection; display/input counts unknown.\n'
        for vendor in /sys/class/drm/card*/device/vendor; do
            [ -r "$vendor" ] || continue
            printf '  GPU vendor: %s\n' "$(cat "$vendor")"
        done
    fi
fi
printf '  probe.json (stdout only; future destination %s):\n%s\n' "$cache_home/realmrun/probe.json" "$probe"

# A small JSON reader, not a line/regex search: escaped strings and nesting must
# not turn a CPU model string into a fictitious input device. No external JSON dep.
detected=$(printf '%s\n' "$probe" | awk '
function fail() { bad=1; exit 1 }
function ws() { while(substr(s,p,1) ~ /[ \t\r\n]/ && p<=length(s)) p++ }
function string(    c,r,e,i) {
    if(substr(s,p++,1)!="\"") fail()
    r=""
    while(p<=length(s)) {
        c=substr(s,p++,1)
        if(c=="\"") return r
        if(c=="\\") {
            e=substr(s,p++,1)
            if(e=="u") {
                for(i=0;i<4;i++) if(substr(s,p+i,1)!~/[[:xdigit:]]/) fail()
                p+=4; r=r "?"
            } else if(e ~ /["\\\/bfnrt]/) r=r "?"; else fail()
        } else { if(c ~ /[[:cntrl:]]/) fail(); r=r c }
    }
    fail()
}
function value(path,depth,    c,k,v,t,n) {
    if(depth>32) fail()
    ws(); c=substr(s,p,1)
    if(c=="{" || c=="[") {
        p++; ws(); t=(c=="{" ? "}" : "]")
        if(substr(s,p,1)==t) {p++; return}
        while(1) {
            if(c=="{") {ws(); k=string(); ws(); if(substr(s,p++,1)!=":") fail()}
            else k="[]"
            value(path "/" k,depth+1); ws(); v=substr(s,p++,1)
            if(v==t) return
            if(v!=",") fail()
        }
    } else if(c=="\"") {v=string(); if(path=="/schema") schema=v}
    else {
        n=substr(s,p)
        if(match(n,/^(true|false|null|-?(0|[1-9][0-9]*)(\.[0-9]+)?([eE][+-]?[0-9]+)?)/)!=1) fail()
        v=substr(n,1,RLENGTH); p+=RLENGTH
        if(path ~ /^\/input_classes\// || path ~ /^\/sdl\//) fields[path]=v
    }
}
{s=s $0 "\n"}
END {
    if(bad) exit 1
    p=1; value("",0); ws(); if(p<=length(s) || schema!="realmrun-probe/1") fail()
    split("controller touch mouse keyboard pen joystick",classes," ")
    for(i=1;i<=6;i++) {
        k=classes[i]; n=fields["/input_classes/" k]+0
        if(k=="controller") n=fields["/sdl/controllers"]+0
        if(k=="touch" && fields["/sdl/present"]=="true") n=fields["/sdl/touch_devices"]+0
        if(n>0) {printf "%s%s",sep,k; sep=","}
    }
    print ""
}') || die 'invalid probe JSON (expected realmrun-probe/1)'
if [ "$input_override" -eq 0 ]; then
    chosen=$detected
    if [ -z "$chosen" ]; then
        chosen=keyboard,mouse
        printf '  No detected input classes; proposing keyboard,mouse fallback (override with --input).\n'
    fi
fi
chosen=$(printf '%s\n' "$chosen" | awk -F, '{
    for(i=1;i<=NF;i++) {
        t=tolower($i); sub(/^[ \t]+/,"",t); sub(/[ \t]+$/,"",t)
        if(t !~ /^(controller|touch|mouse|keyboard|pen|joystick)$/) exit 1
        if(!seen[t]++) {printf "%s%s",sep,t; sep=","}
    }
    if(NF==0) exit 1; print ""
}') || die 'invalid input class/list; use controller,touch,mouse,keyboard,pen,joystick'
printf '1a. Chosen input=%s (all detected classes pre-selected; --input replaces the set)\n' "$chosen"
case ,$chosen, in
    *,touch,*|*,mouse,*) ;;
    *) printf '  Note: touch and mouse remain lock-out fallback in UI; when no selected device is present, touch + mouse + keyboard Esc/Enter work everywhere.\n' ;;
esac

printf '2. Locate user files and verify SHA-256 (read-only)\n'
if [ -n "$data_dir" ]; then
    safe_path "$data_dir"
    data_dir=$(CDPATH='' cd -- "$data_dir" && pwd -P) || die 'data directory unavailable'
    safe_path "$data_dir"
    printf '  Keep user data read-only at %s\n' "$data_dir"
else
    [ "$dry_run" -eq 1 ] || die 'real install from --gog-installer is FAIL-CLOSED: offline-installer extraction (allowlist/stock inventory) is an open spec item; extract the data yourself and re-run with --data-dir'
    safe_path "$gog_installer"
    [ -f "$gog_installer" ] && [ -r "$gog_installer" ] || die 'GOG installer is not a readable file'
    data_dir=$data_home/realmrun/data
    if command -v innoextract >/dev/null 2>&1; then availability=available; else availability='missing; required for real extraction'; fi
    printf '  innoextract: %s; would extract %s into %s\n' "$availability" "$gog_installer" "$data_dir"
    printf '  DEFERRED: verify extracted native data before installation; archive is not a pinned offline-installer hash.\n'
fi

if command -v sha256sum >/dev/null 2>&1; then hash_tool=sha256sum
elif command -v shasum >/dev/null 2>&1; then hash_tool=shasum
else die 'SHA-256 needs sha256sum or shasum (no download attempted)'; fi
hash_file() {
    if [ "$hash_tool" = sha256sum ]; then sha256sum < "$1"
    else shasum -a 256 < "$1"; fi | awk '{print tolower($1)}'
}
# Walk one path component at a time; no recursive scan, symlink traversal or
# glob interpretation of a manifest filename. Ambiguous case collisions fail.
lookup() (
    parent=$1; remaining=$2
    case $remaining in ''|/*|*'|'*) exit 1 ;; esac
    while :; do
        part=${remaining%%/*}
        case $part in ''|.|..) exit 1 ;; esac
        key=$(printf '%s' "$part" | tr '[:upper:]' '[:lower:]')
        match='' count=0
        for candidate in "$parent"/* "$parent"/.[!.]* "$parent"/..?*; do
            [ -e "$candidate" ] || [ -L "$candidate" ] || continue
            leaf=$(printf '%s' "${candidate##*/}" | tr '[:upper:]' '[:lower:]')
            if [ "$leaf" = "$key" ]; then match=$candidate; count=$((count + 1)); fi
        done
        [ "$count" -eq 1 ] && [ ! -L "$match" ] || exit 1
        case $remaining in
            */*) [ -d "$match" ] || exit 1; parent=$match; remaining=${remaining#*/} ;;
            *) [ -f "$match" ] && [ -r "$match" ] || exit 1; printf '%s\n' "$match"; exit 0 ;;
        esac
    done
)

manifest_dir=${REALMRUN_MANIFEST_DIR:-$repo/manifests}
printf '  Trusted hash lists: %s\n' "$manifest_dir"
# Fields: hash | kind | filename/archive label. Preserve spaces in filenames;
# annotations use the existing manifest format (two spaces before kind).
rows=$(awk '
    /^[ \t]*(#|$)/ {next}
    {
        sub(/\r$/,""); sub(/[ \t]+$/,""); hash=$1
        if(length(hash)!=64 || hash ~ /[^[:xdigit:]]/) exit 1
        sub(/^[^ \t]+[ \t]+/,"")
        kind="archive"
        if(match($0,/[ \t][ \t]+(base|mod|shim)\??([ \t]|$)/)) {
            name=substr($0,1,RSTART-1); rest=substr($0,RSTART)
            sub(/^[ \t]+/,"",rest); split(rest,a,/[ \t]+/); kind=a[1]; sub(/\?$/,"",kind)
        } else { name=$0; sub(/[ \t]+\(.*/,"",name) }
        if(name=="" || name ~ /\|/) exit 1
        print tolower(hash) "|" kind "|" name
    }
' "$manifest_dir"/*.sha256.txt) || die 'missing or malformed hash manifests'
[ -n "$rows" ] || die 'empty hash manifests'
failures=0 checked=0 frontier_hash='' huge_hash='' elves_hash=''
while IFS='|' read -r expected kind name; do
    if [ "$kind" = archive ]; then
        case $name in
            'Frontier 1.4.3') frontier_hash=$expected ;;
            Giants.rar) huge_hash=$expected ;;
            Elves.zip) elves_hash=$expected ;;
        esac
        continue
    fi
    lower=$(printf '%s' "$name" | tr '[:upper:]' '[:lower:]')
    case $kind:$lower in shim:*|*.exe|*.dll|*.bat) continue ;; esac
    if [ -n "$gog_installer" ]; then
        printf '  DEFERRED native hash: %s\n' "$name"
        continue
    fi
    checked=$((checked + 1))
    actual_path=$(lookup "$data_dir" "$name") || {
        printf '  MISSING (or ambiguous/unsafe): %s\n' "$name" >&2
        failures=$((failures + 1)); continue
    }
    actual=$(hash_file "$actual_path")
    if [ "$actual" != "$expected" ]; then
        printf '  MISMATCH: %s (expected %s, got %s)\n' "$name" "$expected" "$actual" >&2
        failures=$((failures + 1))
    fi
done <<EOF
$rows
EOF
printf '  Checked %s native data entries (exe/DLL/shim/batch rows excluded).\n' "$checked"
[ "$checked" -gt 0 ] || [ -n "$gog_installer" ] || die 'no native data entries in manifests'
printf '3. Full mod set: Frontier, The Huge Wars, The Elves Return (always active)\n'
for mod in frontier huge-wars elves-return; do
    case $mod in
        frontier) archive=$frontier; expected=$frontier_hash ;;
        huge-wars) archive=$huge_wars; expected=$huge_hash ;;
        elves-return) archive=$elves_return; expected=$elves_hash ;;
    esac
    if [ -z "$archive" ]; then
        printf '  Missing mod %s: fetch it yourself and pass --mod-archive %s=PATH (LEGAL section 6 Q8 open).\n' "$mod" "$mod" >&2
        failures=$((failures + 1)); continue
    fi
    safe_path "$archive"
    parent=$(CDPATH='' cd -- "$(dirname -- "$archive")" && pwd -P) || parent=
    if [ -n "$parent" ]; then safe_path "$parent"; fi
    actual_path=
    if [ -n "$parent" ]; then
        actual_path=$(lookup "$parent" "${archive##*/}") || actual_path=
    fi
    if [ -z "$expected" ]; then
        printf '  MISSING archive hash: %s\n' "$mod" >&2; failures=$((failures + 1))
    elif [ -z "$actual_path" ]; then
        printf '  MISSING archive: %s (%s)\n' "$mod" "$archive" >&2; failures=$((failures + 1))
    elif actual=$(hash_file "$actual_path") && [ "$actual" = "$expected" ]; then
        printf '  Verified %s: %s\n' "$mod" "$actual_path"
    else
        printf '  MISMATCH archive: %s (%s)\n' "$mod" "$archive" >&2; failures=$((failures + 1))
    fi
done
[ "$failures" -eq 0 ] || die "$failures verification/missing-mod failure(s); stopped before any write"
printf '  Plan overlay at %s: only mod-owned native data; exclude exe, all DLLs, MUSIC/ and batch files.\n' "$data_home/realmrun/overlay"
printf '  Code Patch fixes: from-scratch engine code, on by default; never fetch patch files.\n'
printf '4. Build locally outside the repository\n  cmake -S "%s" -B "%s" -G Ninja -DCMAKE_BUILD_TYPE=Release\n  cmake --build "%s" --parallel 2\n' "$repo" "$build_dir" "$build_dir"
printf '  Dependencies (install yourself): cmake, Ninja, C compiler, SDL2 development package.\n  Void: SDL2-devel; Arch: sdl2; Debian/Ubuntu: libsdl2-dev; Fedora: SDL2-devel.\n'
if [ "$no_build" -eq 1 ]; then
    printf '  --no-build: skipping build preflight\n'
else
    build_preflight
fi
printf '5. Preset content for %s (stdout only):\n' "$preset"
# TOML literal strings preserve paths containing backslashes and double quotes.
for path in "$data_dir" "$data_home/realmrun/overlay"; do
    case $path in *"'"*|*'
'*|*''*) die 'preset paths cannot contain single quotes or line breaks' ;; esac
done
preset_content=$(cat <<EOF
# frontier-claw.toml -- planned content
data='$data_dir'
overlay='$data_home/realmrun/overlay'
rules=Frontier.rul
campaigns=all
codepatch_fixes=on
render_width=640
render_height=480
scale=nearest
pause_when_hidden=true
music=on
input=$chosen
controller_layout=claw-default
setup_prefill=controllers
# Provisional installer default; original factory AI level remains an open question.
setup_ai_level=3
setup_remember=on
EOF
)
printf '%s\n' "$preset_content"
printf '  Plan import of user OPTIONS/PREF into realmrun configuration only.\n'
case ,$chosen, in
    *,controller,*|*,joystick,*)
        printf '5a. Offer optional realmrun --map-controller per connected device; skip keeps claw-default; reset available.\n  Save per GUID at %s; touch/mouse stay active in mapper.\n' "$config_home/realmrun/controllers/<guid>.toml"
        mapper_bin=''
        for candidate in "$prefix/bin/realmrun" "$build_dir/realmrun" "$repo/build/realmrun" "$repo/build-ci/realmrun"; do
            if [ -x "$candidate" ]; then mapper_bin=$candidate; break; fi
        done
        if [ -z "$mapper_bin" ] && command -v realmrun >/dev/null 2>&1; then
            mapper_bin=$(command -v realmrun)
        fi
        mapper_supported=0
        if [ -n "$mapper_bin" ]; then
            if grep -F -q -- '--map-controller' "$mapper_bin" 2>/dev/null || \
               (command -v strings >/dev/null 2>&1 && strings "$mapper_bin" 2>/dev/null | grep -F -q -- '--map-controller'); then
                mapper_supported=1
            fi
        fi
        if [ "$mapper_supported" -eq 1 ]; then
            printf '  Optional controller-mapper hint: %s --map-controller\n' "$mapper_bin"
        else
            printf '  (?) mapper not built yet\n'
        fi
        ;;
    *)
        printf '5a. Mapper not offered for this input set.\n'
        ;;
esac
printf '6. Launcher: NEW file only at %s; never replace an existing entry.\n' "$desktop"
if [ -e "$desktop" ] || [ -L "$desktop" ]; then
    printf '  Existing launcher: leave untouched; real installation must choose a new filename.\n'
fi
# Escape desktop-entry reserved Exec characters, including the % field-code marker.
desktop_quote() {
    # Literal dollar/backtick patterns must reach sed without shell expansion.
    # shellcheck disable=SC2016
    printf '%s' "$1" | sed 's/\\/\\\\\\\\/g; s/"/\\\\"/g; s/`/\\\\`/g; s/\$/\\\\$/g; s/%/%%/g'
}
desktop_content=$(cat <<EOF
[Desktop Entry]
Type=Application
Name=realmrun
Exec="$(desktop_quote "$prefix/bin/realmrun")" --preset "$(desktop_quote "$preset")"
Terminal=false
Categories=Game;StrategyGame;
EOF
)
printf '%s\n' "$desktop_content"
printf '  Optional handheld game-list registration: new entry only (manual in this slice).\n'
uninstall_plan
if [ "$dry_run" -ne 1 ]; then
    real_install
    exit 0
fi
