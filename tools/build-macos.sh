#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
set -euo pipefail
unset CDPATH

die() { printf '%s\n' "$*" >&2; exit 1; }

VERSION=1.11.0
out=dist-macos
while [ "$#" -gt 0 ]; do
    case "$1" in
        --version) VERSION=${2:?Missing version}; shift 2 ;;
        --out) out=${2:?Missing output directory}; shift 2 ;;
        -h|--help) printf '%s\n' 'Usage: tools/build-macos.sh [--version V] [--out DIR]'; exit 0 ;;
        *) die "Unknown option: $1" ;;
    esac
done
case "$VERSION" in
    [!0-9]*|*[!0-9A-Za-z._-]*) die "Invalid version: $VERSION" ;;
esac
BUNDLE_VERSION="${VERSION%%-*}"
[[ $BUNDLE_VERSION =~ ^[0-9]+(\.[0-9]+){0,2}$ ]] ||
    die "Invalid bundle version: $BUNDLE_VERSION"
[ "$(uname -s)" = Darwin ] && [ "$(uname -m)" = arm64 ] ||
    die 'Run this script on macOS arm64.'

cd "$(dirname "$0")/.."
root=$PWD
export PATH="/opt/homebrew/bin:/usr/local/bin:$PATH"
for tool in brew cmake ninja pkg-config realpath; do
    command -v "$tool" >/dev/null || die "Missing required tool: $tool"
done

BREW_PREFIX="$(brew --prefix 2>/dev/null || true)"
sdl=
for formula in sdl2 sdl2-compat; do
    prefix=$(brew --prefix "$formula" 2>/dev/null) || continue
    if [ -f "$prefix/lib/pkgconfig/sdl2.pc" ]; then
        sdl=$prefix
        sdl_formula=$formula
        break
    fi
done
[ -n "$sdl" ] || die 'Install Homebrew sdl2 or sdl2-compat.'
SDL3_PREFIX=$(brew --prefix sdl3 2>/dev/null || true)
vorbis=$(brew --prefix libvorbis)
ogg=$(brew --prefix libogg)
export PKG_CONFIG_PATH="$sdl/lib/pkgconfig:$vorbis/lib/pkgconfig:$ogg/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
pkg-config --exists vorbisfile vorbisenc vorbis ogg || die 'Install Homebrew libvorbis and libogg.'

case "$out" in -*) out="./$out" ;; esac
mkdir -p "$out" "$root/build"
out=$(cd -- "$out" && pwd)
work=$(mktemp -d "$root/build/macos-arm64.XXXXXXXX")
trap 'rm -rf "$work"' EXIT
trap 'exit 1' HUP INT TERM
cat > "$work/dyld-check.c" <<'EOF'
#include <stdbool.h>
extern bool _dyld_shared_cache_contains_path(const char *path);

int main(int argc, char **argv) {
    return (argc == 2 && _dyld_shared_cache_contains_path(argv[1])) ? 0 : 1;
}
EOF
/usr/bin/cc -o "$work/dyld-check" "$work/dyld-check.c"
mkdir "$work/resolutions"
export TMPDIR="$work"

build=$work/build
deployment_target=${MACOS_DEPLOYMENT_TARGET:-11.0}
[[ $deployment_target =~ ^[0-9]+(\.[0-9]+){0,2}$ ]] ||
    die "Invalid macOS deployment target: $deployment_target"
cmake -S "$root" -B "$build" -G Ninja \
    -DCMAKE_C_COMPILER=/usr/bin/cc -DCMAKE_OSX_ARCHITECTURES=arm64 \
    -DCMAKE_OSX_DEPLOYMENT_TARGET="$deployment_target" \
    -DCMAKE_BUILD_TYPE=Release -DCMAKE_EXE_LINKER_FLAGS=-Wl,-headerpad_max_install_names \
    "-DCMAKE_PREFIX_PATH=$sdl;$vorbis;$ogg" \
    -DREALMRUN_ENABLE_SDL2_TTF=OFF -DREALMRUN_HAVE_LIBAV_HEADERS=ON
cmake --build "$build"
(cd "$build" && ctest --output-on-failure)

name=warlords3-native-port-$VERSION-macos-arm64
stage=$work/$name
lib=$stage/Frameworks
mkdir -p "$stage/bin" "$lib" "$stage/docs" "$stage/share/campaign_art" "$work/sources"
cp "$build/realmrun" "$stage/bin/realmrun"
strip -S "$stage/bin/realmrun"

# Read load commands separately so a dylib's own install ID is never
# mistaken for a dependency. Keep paths with spaces intact.
rpaths() {
    commands=$(otool -arch arm64 -l "$1") || return 1
    printf '%s\n' "$commands" | awk '
        $1 == "cmd" { rpath = ($2 == "LC_RPATH") }
        rpath && $1 == "path" {
            sub(/^[[:space:]]*path /, "")
            sub(/ \(offset [0-9]+\)$/, "")
            print
        }'
}

expand_rpaths() (
    paths=$(rpaths "$1") || exit 1
    while IFS= read -r dir; do
        case "$dir" in
            @loader_path) printf '%s\n' "${1%/*}" ;;
            @loader_path/*) printf '%s/%s\n' "${1%/*}" "${dir#@loader_path/}" ;;
            @executable_path) printf '%s\n' "$build" ;;
            @executable_path/*) printf '%s/%s\n' "$build" "${dir#@executable_path/}" ;;
            /*) printf '%s\n' "$dir" ;;
        esac
    done <<EOF
$paths
EOF
)

resolve_dep() (
    dep=$1
    origin=$2
    case "$dep" in
        /*) cand=$dep ;;
        @loader_path/*) cand=${origin%/*}/${dep#@loader_path/} ;;
        @executable_path/*) cand=$build/${dep#@executable_path/} ;;
        @rpath/*) suffix=${dep#@rpath/} ;;
        *) die "Unsupported dependency in $origin: $dep" ;;
    esac
    if [ "${dep#@rpath/}" = "$dep" ]; then
        [ -f "$cand" ] || "$work/dyld-check" "$cand" ||
            die "Cannot resolve $dep in $origin"
        printf '%s\n' "$cand"
        exit 0
    fi

    while IFS= read -r dir; do
        [ -n "$dir" ] || continue
        cand=${dir%/}/$suffix
        if { [ -f "$cand" ] &&
            lipo -archs "$cand" 2>/dev/null | tr ' ' '\n' | grep -qx arm64; } ||
            "$work/dyld-check" "$cand"; then
            printf '%s\n' "$cand"
            exit 0
        fi
    done <<EOF
$3
EOF
    die "Cannot resolve $dep in $origin"
)

allowed_dependency_path() (
    candidate=$(realpath "$1") || return 1
    for allowed_prefix in /opt/homebrew /usr/local "$BREW_PREFIX" "$sdl" "$SDL3_PREFIX" "$ogg" "$vorbis" "$build"; do
        [ -n "$allowed_prefix" ] || continue
        allowed_prefix=$(realpath "$allowed_prefix" 2>/dev/null) || continue
        case "$candidate" in
            "$allowed_prefix"/*) return 0 ;;
        esac
    done
    return 1
)

bundle_dylib() (
    source=$1
    base=$2
    target=$lib/$base
    [ -f "$source" ] || die "Missing dylib: $source"
    canonical_source=$(realpath "$source") || die "Cannot canonicalize dylib: $source"
    allowed_dependency_path "$canonical_source" || die "Unexpected dependency location: $source ($canonical_source)"
    # Keep the loader's directory for relative paths without accumulating ".." in cycles.
    loader_dir=$(realpath "${source%/*}/") || die "Cannot canonicalize loader directory: $source"
    source=${loader_dir%/}/${source##*/}
    if [ -f "$target" ]; then
        previous=$(cat "$work/sources/$base")
        [ "$previous" = "$canonical_source" ] ||
            die "Conflicting dylibs named $base: $previous and $canonical_source"
        rewrite_deps "$target" "$source" '@rpath' 3 "$3" verify
        exit 0
    fi

    printf '%s\n' "$canonical_source" > "$work/sources/$base"
    if [ "$(/usr/bin/lipo -archs "$canonical_source")" = arm64 ]; then
        cp "$canonical_source" "$target"
    else
        /usr/bin/lipo "$canonical_source" -thin arm64 -output "$target"
    fi
    chmod u+w "$target"
    rewrite_deps "$target" "$source" '@rpath' 3 "$3"
    ids=$(otool -arch arm64 -D "$target")
    current_id=$(printf '%s\n' "$ids" | sed -n '2p')
    if [ "$current_id" != "@rpath/$base" ]; then
        install_name_tool -id "@rpath/$base" "$target"
    fi
)

rewrite_deps() (
    target=$1
    origin=$2
    install_dir=$3
    first_dep=$4
    # Search the current loader's rpaths before those inherited from its chain.
    search_paths=$(expand_rpaths "$origin")
    # Keep search order and remove duplicates so dependency cycles stabilize.
    search_paths=$(printf '%s\n' "$search_paths" "${5-}" | awk 'NF && !seen[$0]++')
    if [ "$first_dep" -eq 3 ]; then
        walks=$work/walks/${target##*/}
        mkdir -p "$walks"
        # The original loader path also affects @loader_path resolution.
        context=$(printf '%s\n' "$origin" "$search_paths")
        for walked in "$walks/"*; do
            [ -f "$walked" ] || continue
            [ "$(cat "$walked")" != "$context" ] || exit 0
        done
        # Record before descending so cyclic dependencies can be revisited safely.
        walked=$(mktemp "$walks/context.XXXXXXXX")
        printf '%s\n' "$context" > "$walked"
    fi
    loads=$(otool -arch arm64 -l "$origin")
    deps=$(printf '%s\n' "$loads" | awk '
        $1 == "cmd" {
            kind = ""
            if ($2 == "LC_LOAD_WEAK_DYLIB")
                kind = "weak"
            else if ($2 == "LC_LOAD_DYLIB" || $2 == "LC_REEXPORT_DYLIB" ||
                     $2 == "LC_LOAD_UPWARD_DYLIB")
                kind = "req"
        }
        kind && $1 == "name" {
            sub(/^[[:space:]]*name /, "")
            sub(/ \(offset [0-9]+\)$/, "")
            printf "%s\t%s\n", kind, $0
        }')
    while IFS=$'\t' read -r kind dep; do
        [ -n "$dep" ] || continue
        if [ "$kind" = weak ]; then
            source=$(resolve_dep "$dep" "$origin" "$search_paths" 2>/dev/null) || continue
        else
            source=$(resolve_dep "$dep" "$origin" "$search_paths")
        fi
        case "$dep" in
            */libav*.dylib|*/libswscale*.dylib|*/libswresample*.dylib|*/libpostproc*.dylib)
                die "Unexpected linked FFmpeg library: $dep" ;;
        esac
        if [ ! -e "$source" ] || ! src=$(realpath "$source" 2>/dev/null); then
            case "$source" in
                # Libraries in the dyld shared cache may have no on-disk file.
                /System/*|/usr/lib/*)
                    "$work/dyld-check" "$source" || die "Cannot resolve $dep in $origin"
                    src=$source
                    ;;
                *) die "Cannot canonicalize dylib: $source" ;;
            esac
        fi
        key=$(printf '%s\0%s\0' "$target" "$dep" | shasum -a 256 | awk '{print $1}')
        resolution=$work/resolutions/$key
        newly_resolved=no
        if [ -f "$resolution" ]; then
            printf '%s\0' "$src" | cmp -s "$resolution" - ||
                die "Conflicting resolutions for $dep in $target: $src (loader $origin)"
        else
            printf '%s\0' "$src" > "$resolution"
            newly_resolved=yes
        fi
        case "$src" in
            /System/*|/usr/lib/*)
                if { [ "${6-}" != verify ] || [ "$newly_resolved" = yes ]; } && [ "$dep" != "$src" ]; then
                    install_name_tool -change "$dep" "$src" "$target"
                fi
                continue ;;
        esac
        base=${dep##*/}
        bundle_dylib "$source" "$base" "$search_paths"
        if { [ "${6-}" != verify ] || [ "$newly_resolved" = yes ]; } && [ "$dep" != "$install_dir/$base" ]; then
            install_name_tool -change "$dep" "$install_dir/$base" "$target"
        fi
    done <<EOF
$deps
EOF
    if [ "${6-}" != verify ]; then
        paths=$(rpaths "$target")
        while IFS= read -r rp; do
            [ -n "$rp" ] || continue
            install_name_tool -delete_rpath "$rp" "$target"
        done <<EOF
$paths
EOF
    fi
)

rewrite_deps "$stage/bin/realmrun" "$build/realmrun" '@executable_path/../Frameworks' 2
install_name_tool -add_rpath '@executable_path/../Frameworks' "$stage/bin/realmrun"

# Bundled innoextract (zlib licence, see THIRD-PARTY-NOTICES.txt): offline GOG installer extraction.
inno_src=$(realpath "$(brew --prefix innoextract)/bin/innoextract") ||
    die 'Install Homebrew innoextract (brew install innoextract) to bundle it.'
cp "$inno_src" "$stage/bin/innoextract"
chmod u+w "$stage/bin/innoextract"
strip -S "$stage/bin/innoextract"
rewrite_deps "$stage/bin/innoextract" "$inno_src" '@executable_path/../Frameworks' 2
install_name_tool -add_rpath '@executable_path/../Frameworks' "$stage/bin/innoextract"

# sdl2-compat can load SDL3 at runtime without a Mach-O load command.
if [ ! -f "$lib/libSDL3.0.dylib" ] &&
   [ -f "$lib/libSDL2-2.0.0.dylib" ] &&
   strings "$lib/libSDL2-2.0.0.dylib" | grep 'sdl2-compat' >/dev/null; then
    for candidate in "${BREW_PREFIX:+$BREW_PREFIX/opt/sdl3/lib/libSDL3.0.dylib}" \
        /opt/homebrew/opt/sdl3/lib/libSDL3.0.dylib \
        /usr/local/opt/sdl3/lib/libSDL3.0.dylib; do
        [ -f "$candidate" ] || continue
        bundle_dylib "$candidate" libSDL3.0.dylib "$(expand_rpaths "$build/realmrun")"
        break
    done
    if [ ! -f "$lib/libSDL3.0.dylib" ]; then
        [ -n "$SDL3_PREFIX" ] || die 'Install Homebrew sdl3.'
        bundle_dylib "$SDL3_PREFIX/lib/libSDL3.0.dylib" libSDL3.0.dylib "$(expand_rpaths "$build/realmrun")"
    fi
fi
if [ -f "$lib/libSDL3.0.dylib" ] && [ ! -e "$lib/libSDL3.dylib" ]; then
    ln -s libSDL3.0.dylib "$lib/libSDL3.dylib"
fi

version_gt() {
    local major minor patch other_major other_minor other_patch
    IFS=. read -r major minor patch <<< "$1"
    IFS=. read -r other_major other_minor other_patch <<< "$2"
    (( 10#$major > 10#$other_major ||
       (10#$major == 10#$other_major && 10#${minor:-0} > 10#${other_minor:-0}) ||
       (10#$major == 10#$other_major && 10#${minor:-0} == 10#${other_minor:-0} &&
        10#${patch:-0} > 10#${other_patch:-0}) ))
}

minimum_macos=
for binary in "$stage/bin/realmrun" "$stage/bin/innoextract" "$lib/"*.dylib; do
    [ -L "$binary" ] && continue
    commands=$(otool -arch arm64 -l "$binary")
    versions=$(printf '%s\n' "$commands" | awk '
        $1 == "cmd" { command = $2 }
        command == "LC_BUILD_VERSION" && $1 == "minos" { print $2 }
        command == "LC_VERSION_MIN_MACOSX" && $1 == "version" { print $2 }
    ')
    while IFS= read -r version; do
        if [ -z "$minimum_macos" ] || version_gt "$version" "$minimum_macos"; then
            minimum_macos=$version
        fi
    done <<< "${versions:-$deployment_target}"
    paths=$(rpaths "$binary")
    if [ "$binary" = "$stage/bin/realmrun" ] || [ "$binary" = "$stage/bin/innoextract" ]; then
        [ "$paths" = '@executable_path/../Frameworks' ] || die "Unexpected rpaths in $binary"
    else
        [ -z "$paths" ] || die "Unexpected rpaths in $binary"
    fi
    loads=$(otool -L "$binary")
    case "$loads" in
        *'/opt/homebrew/'*|*'/usr/local/'*) die "Unbundled dependency in $binary" ;;
    esac
    codesign --force --sign - "$binary"
done

cp LICENSE LICENSE-docs README.md THIRD-PARTY-NOTICES.txt "$stage/"
# Preserve the credit while removing its upstream URL from the packaged copy.
sed -E 's@https?://github[.]com/[^[:space:]|]+@@g' docs/CREDITS.md > "$stage/docs/CREDITS.md"
for art in Elves Giants; do
    asset=stage/campaign_art/${art}_Campaign.pcx
    if [ -f "$asset" ]; then
        cp "$asset" "$stage/share/campaign_art/"
    fi
done

dmg_root=$work/dmg
app="$dmg_root/Warlords III (realmrun).app"
contents=$app/Contents
mkdir -p "$contents/MacOS" "$contents/Resources"
cp "$stage/bin/realmrun" "$stage/bin/innoextract" "$contents/MacOS/"
cp -RP "$lib" "$stage/share" "$contents/"
cp -R "$stage/docs" "$contents/Resources/"
cp "$stage/LICENSE" "$stage/LICENSE-docs" "$stage/README.md" \
    "$stage/THIRD-PARTY-NOTICES.txt" "$contents/Resources/"

cat > "$contents/Info.plist" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>CFBundleName</key><string>Warlords III (realmrun)</string>
    <key>CFBundleExecutable</key><string>warlords3-launcher</string>
    <key>CFBundleIdentifier</key><string>dev.goodoldgames.realmrun</string>
    <key>CFBundlePackageType</key><string>APPL</string>
    <key>CFBundleShortVersionString</key><string>$BUNDLE_VERSION</string>
    <key>CFBundleVersion</key><string>$BUNDLE_VERSION</string>
    <key>CFBundleGetInfoString</key><string>$VERSION</string>
    <key>LSMinimumSystemVersion</key><string>$minimum_macos</string>
    <key>NSHighResolutionCapable</key><true/>
</dict>
</plist>
EOF

launcher=$contents/MacOS/warlords3-launcher
cat > "$launcher" <<'LAUNCHER'
#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
set -eu
HERE=$(CDPATH= cd -- "$(dirname "$0")" && pwd)
if [ -x "$HERE/bin/realmrun" ]; then
    HERE=$HERE/bin
fi
cd "$HERE/.."

BIN=$HERE/realmrun
FW=$PWD/Frameworks
export DYLD_FALLBACK_LIBRARY_PATH="$FW:${DYLD_FALLBACK_LIBRARY_PATH:-}"
if [ -f "$FW/libSDL3.0.dylib" ]; then
    export SDL2COMPAT_SDL3_PATH="$FW/libSDL3.0.dylib"
fi

for arg do
    shift
    case "$arg" in
        -psn_*) ;;
        *) set -- "$@" "$arg" ;;
    esac
done
if [ "$#" -gt 0 ]; then exec "$BIN" "$@"; fi

config="$HOME/Library/Application Support/realmrun"
conf="$config/data_dir.nul"
DATA_DIR=
choose=no
for marker in "$config/choose_data_next" "${XDG_CONFIG_HOME:-$HOME/.config}/realmrun/choose_data_next"; do
    if [ -f "$marker" ]; then
        rm -f "$marker"
        choose=yes
    fi
done

option=$(/usr/bin/osascript -l JavaScript 2>/dev/null <<'JXA' || :
ObjC.import('AppKit');
($.NSEvent.modifierFlags & (1 << 19)) !== 0;
JXA
)
[ "$option" != true ] || choose=yes

valid_data() {
    [ -d "$1" ] || return 1
    for marker in "$1"/[Dd][Ee][Ff][Aa][Uu][Ll][Tt].[Rr][Uu][Ll]; do
        [ ! -f "$marker" ] || return 0
    done
    for scenario in "$1"/[Ss][Cc][Ee][Nn][Aa][Rr][Ii][Oo]; do
        [ -d "$scenario" ] || continue
        for marker in "$1"/[Aa][Rr][Mm][Yy] "$1"/[Tt][Ee][Rr][Rr][Aa][Ii][Nn] "$1"/[Cc][Ii][Tt][Yy]; do
            [ ! -d "$marker" ] || return 0
        done
    done
    return 1
}

missing_data_summary() {
    local dir=$1 missing= item pattern type entry found
    for item in Default.rul War3.RES SCENARIO/ ARMY/ TERRAIN/; do
        type=d
        case "$item" in
            Default.rul) type=f; pattern='[Dd][Ee][Ff][Aa][Uu][Ll][Tt].[Rr][Uu][Ll]' ;;
            War3.RES) type=f; pattern='[Ww][Aa][Rr]3.[Rr][Ee][Ss]' ;;
            SCENARIO/) pattern='[Ss][Cc][Ee][Nn][Aa][Rr][Ii][Oo]' ;;
            ARMY/) pattern='[Aa][Rr][Mm][Yy]' ;;
            TERRAIN/) pattern='[Tt][Ee][Rr][Rr][Aa][Ii][Nn]' ;;
        esac
        found=no
        for entry in "$dir"/$pattern; do
            if [ "-$type" "$entry" ]; then
                found=yes
                break
            fi
        done
        if [ "$found" = no ]; then
            missing="${missing}${missing:+, }${item}"
        fi
    done
    printf '%s\n' "$missing"
}

show_data_alert() {
    /usr/bin/osascript - "$@" <<'APPLESCRIPT'
on run argv
    display alert (item 1 of argv) message (item 2 of argv)
end run
APPLESCRIPT
}

try_extract_gog_dir() {
    local dir=$1 gog_exe innoextract response candidate dest="$config/gamedata"
    for gog_exe in "$dir"/setup_warlords_iii*.exe "$dir"/setup_warlords_3*.exe; do
        [ -f "$gog_exe" ] && break
    done
    [ -f "$gog_exe" ] || return 1

    for innoextract in "$HERE/innoextract" /opt/homebrew/bin/innoextract /usr/local/bin/innoextract; do
        [ -x "$innoextract" ] && [ -f "$innoextract" ] && break
    done
    if [ ! -x "$innoextract" ] || [ ! -f "$innoextract" ]; then
        innoextract=$(command -v innoextract) || return 1
    fi

    response=$(/usr/bin/osascript - "$gog_exe" "$dest" <<'APPLESCRIPT'
on run argv
    set promptText to "Found GOG Warlords III installer:" & linefeed & (item 1 of argv) & linefeed & linefeed & "Extract game data automatically into " & (item 2 of argv) & "?"
    return button returned of (display dialog promptText buttons {"Skip", "Extract"} default button "Extract" cancel button "Skip")
end run
APPLESCRIPT
    ) || return 1
    [ "$response" = Extract ] || return 1

    if ! mkdir -p "$dest" || ! "$innoextract" -e -d "$dest" "$gog_exe"; then
        show_data_alert "GOG extraction failed" "Could not extract the installer into $dest. Keep all installer files together." || :
        return 1
    fi
    for candidate in "$dest/app" "$dest"; do
        if valid_data "$candidate"; then
            DATA_DIR=$candidate
            return 0
        fi
    done
    show_data_alert "Game data not found" "Extraction completed, but no valid Warlords III game data was found in $dest or $dest/app." || :
    return 1
}

saved_data=
if [ -r "$conf" ]; then
    IFS= read -r -d '' saved_data < "$conf" || saved_data=
elif [ -r "$config/data_dir.txt" ]; then
    IFS= read -r saved_data < "$config/data_dir.txt" || :
fi
if [ "$choose" = no ]; then
    DATA_DIR=$saved_data
    if ! valid_data "$DATA_DIR"; then
        DATA_DIR=
        for candidate in "$HOME"/Games/GOG/Warlords3* "$HOME"/Games/Warlords3*; do
            if valid_data "$candidate"; then
                DATA_DIR=$candidate
                break
            fi
        done
    fi
    if ! valid_data "$DATA_DIR"; then
        try_extract_gog_dir "$HOME/Downloads" || :
    fi
fi

while ! valid_data "$DATA_DIR"; do
    DATA_DIR=$(/usr/bin/osascript <<'APPLESCRIPT'
POSIX path of (choose folder with prompt "Select your Warlords III: Darklords Rising game data folder")
APPLESCRIPT
    ) || exit 0
    if ! valid_data "$DATA_DIR" && ! try_extract_gog_dir "$DATA_DIR"; then
        missing=$(missing_data_summary "$DATA_DIR")
        if [ -n "$missing" ]; then
            detail="Missing: $missing"
        else
            detail="Select an accessible Warlords III game data folder."
        fi
        show_data_alert "Game data not found" "$(printf 'The selected folder does not appear to be a complete Warlords III installation:\n%s\n\n%s' "$DATA_DIR" "$detail")" || :
    fi
done
if [ "$DATA_DIR" != "$saved_data" ] || [ ! -r "$conf" ]; then
    if mkdir -p "$config" && tmp=$(mktemp "${config}/data_dir.nul.XXXXXX"); then
        if ! { printf '%s\0' "$DATA_DIR" > "$tmp" && mv -f "$tmp" "$conf"; }; then
            rm -f "$tmp" || true
        fi
    fi
fi
exec "$BIN" --data "$DATA_DIR"
LAUNCHER
cp "$launcher" "$stage/launch.sh"
chmod +x "$launcher" "$stage/launch.sh"
codesign --force --deep --sign - "$app"

ln -s /Applications "$dmg_root/Applications"
legacy_gatekeeper=
if version_gt 13.0 "$minimum_macos"; then
    legacy_gatekeeper=$'\n  macOS 11–12: System Preferences -> Security & Privacy -> General'
fi
cat > "$dmg_root/README-MACOS.txt" <<README
Warlords III (realmrun) for macOS arm64

Requires macOS $minimum_macos or later.

Drag Warlords III (realmrun).app to Applications. The app is ad-hoc
signed and has no Apple Developer ID signature or Apple notarization.

Try opening the app once. If Gatekeeper blocks it, dismiss the prompt,
then click Open Anyway in the appropriate settings pane and confirm:

  macOS 13 or later: System Settings -> Privacy & Security$legacy_gatekeeper

You can also compile directly from the GPL-3.0-or-later realmrun source
release (realmrun-${VERSION}-src.tar.gz) available on goodoldgames.dev.
Public source repository (GPL-3.0-or-later)
https://github.com/kolim4801/realmrun-warlords3

Select your existing Warlords III: Darklords Rising game data folder
when prompted.
Hold Option while opening the app or use Options -> "Change Data Folder
on Restart" in the game to select a different folder.

A bundled innoextract is included: the launcher extracts a GOG offline
installer (setup_warlords_iii*.exe) from Downloads or from the folder you
select, no extra installs and no internet needed.

Display filter (default CRT scanlines, like our JA2 port): Shift+F11 cycles
Linear Smooth / Sharp Pixel / Integer 2x / CRT Scanlines / Curved CRT /
xBR Smooth (Ctrl+Shift+F11 backwards). Gamepad: hold Back (Select) and press
RB / LB. Cmd+Enter or F11 toggles fullscreen.

Shift+F12 (gamepad Back + X) toggles widescreen side panels. Unit info is
on the left and the protocol log is on the right. Panels auto-hide at 4:3.
README

tar -czf "$work/$name.tar.gz" -C "$work" "$name"
hdiutil create -volname "Warlords III (realmrun)" -srcfolder "$dmg_root" \
    -format UDZO "$work/$name.dmg"

publish_artifacts() (
    # Both artifact filenames are versioned per release.
    tarball=$name.tar.gz
    disk_image=$name.dmg
    tarball_tmp=$out/.$tarball.tmp.$$
    disk_image_tmp=$out/.$disk_image.tmp.$$

    for artifact in "$tarball" "$disk_image"; do
        if [ -d "$out/$artifact" ]; then
            die "Output is a directory: $out/$artifact"
        fi
    done

    trap 'rm -f "$out/.$tarball.tmp.$$" "$out/.$disk_image.tmp.$$"' EXIT
    trap 'exit 1' HUP INT TERM
    mv -f "$work/$tarball" "$tarball_tmp"
    mv -f "$work/$disk_image" "$disk_image_tmp"
    mv -f "$tarball_tmp" "$out/$tarball"
    mv -f "$disk_image_tmp" "$out/$disk_image"
)

publish_artifacts
