#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Synthetic fixtures only. Every invocation must leave the sandbox unchanged.
set -eu
LC_ALL=C
export LC_ALL
source_dir=${1:-$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd -P)}
root=$(mktemp -d "${TMPDIR:-/tmp}/realmrun-install-test.XXXXXX")
trap 'rm -rf "$root"' EXIT HUP INT TERM
sandbox=$root/sandbox
mkdir -p "$sandbox/source/tools" "$sandbox/source/manifests" "$sandbox/data/Army" \
    "$sandbox/archives" "$sandbox/home" "$sandbox/xdg-data/applications" \
    "$sandbox/xdg-config" "$sandbox/xdg-cache" "$sandbox/prefix" "$root/bin" "$root/logs"
cp "$source_dir/tools/install.sh" "$sandbox/source/tools/install.sh"
script=$sandbox/source/tools/install.sh
HOME=$sandbox/home
XDG_DATA_HOME=$sandbox/xdg-data
XDG_CONFIG_HOME=$sandbox/xdg-config
XDG_CACHE_HOME=$sandbox/xdg-cache
export HOME XDG_DATA_HOME XDG_CONFIG_HOME XDG_CACHE_HOME
unset REALMRUN_MANIFEST_DIR
printf 'synthetic native data\n' > "$sandbox/data/Army/Example.TXT"
printf 'synthetic rules\n' > "$sandbox/data/Default.RUL"
printf 'synthetic frontier archive\n' > "$sandbox/archives/Frontier.fixture"
printf 'synthetic huge wars archive\n' > "$sandbox/archives/Giants.fixture"
printf 'synthetic elves archive\n' > "$sandbox/archives/Elves.fixture"
printf 'existing launcher sentinel\n' > "$XDG_DATA_HOME/applications/realmrun.desktop"
printf 'offline installer fixture\n' > "$sandbox/offline.fixture"
printf 'ID=void\n' > "$sandbox/os-void"
printf 'ID=arch\n' > "$sandbox/os-arch"
printf 'ID=debian\n' > "$sandbox/os-debian"
printf 'ID=fedora\n' > "$sandbox/os-fedora"
hash() {
    if command -v sha256sum >/dev/null 2>&1; then sha256sum < "$1"
    else shasum -a 256 < "$1"; fi | awk '{print $1}'
}
data_hash=$(hash "$sandbox/data/Army/Example.TXT")
rules_hash=$(hash "$sandbox/data/Default.RUL")
frontier_hash=$(hash "$sandbox/archives/Frontier.fixture")
huge_hash=$(hash "$sandbox/archives/Giants.fixture")
elves_hash=$(hash "$sandbox/archives/Elves.fixture")
write_manifests() {
    # Includes the annotated format and a spaced filename. No real game hashes.
    cat > "$sandbox/source/manifests/native.sha256.txt" <<EOF
# Generated synthetic hash list
$data_hash  army/example.txt  base
$rules_hash  default.rul  mod (synthetic annotation)
$data_hash  a file with spaces.txt  base?
$data_hash  unused.exe  base
$data_hash  unused.dll  mod
$data_hash  unused-wrapper.txt  shim
EOF
    cat > "$sandbox/source/manifests/mod-archives.sha256.txt" <<EOF
$frontier_hash  Frontier 1.4.3 (synthetic test archive)
$huge_hash  Giants.rar (synthetic test archive)
$elves_hash  Elves.zip (synthetic test archive)
$data_hash  Code Patch 1.q10.3 (never fetched or read)
EOF
}
cp "$sandbox/data/Army/Example.TXT" "$sandbox/data/A File With Spaces.TXT"
write_manifests
cat > "$sandbox/probe.json" <<'EOF'
{"schema":"realmrun-probe/1","cpu":{"arch":"aarch64","model":"fake \"controllers\":99"},
 "input_classes":{"keyboard":1,"mouse":1,"touch":1,"pen":0,"joystick":1},
 "sdl":{"present":true,"controllers":2,"touch_devices":1}}
EOF
for command_name in curl wget innoextract apt apt-get pacman dnf xbps-install; do
    cat > "$root/bin/$command_name" <<'EOF'
#!/bin/sh
printf '%s\n' "$0" >> "$INSTALL_FORBIDDEN_CALLS"
exit 98
EOF
    chmod +x "$root/bin/$command_name"
done
INSTALL_FORBIDDEN_CALLS=$root/logs/forbidden
export INSTALL_FORBIDDEN_CALLS
PATH=$root/bin:$PATH
export PATH
fake_tools=$root/fake-tools
mkdir -p "$fake_tools"
for bin_dir in /bin /usr/bin; do
    for tool in "$bin_dir"/*; do
        [ -x "$tool" ] && [ ! -d "$tool" ] || continue
        base=${tool##*/}
        case $base in
            cmake*|cc|gcc*|clang*|pkg-config*|*sdl2*|apt*|pacman*|dnf*|xbps*) ;;
            *) [ -e "$fake_tools/$base" ] || ln -s "$tool" "$fake_tools/$base" 2>/dev/null || : ;;
        esac
    done
done
cat > "$fake_tools/cc" <<'EOF'
#!/bin/sh
exit 0
EOF
chmod +x "$fake_tools/cc"
cat > "$fake_tools/cmake" <<'EOF'
#!/bin/sh
exit 0
EOF
chmod +x "$fake_tools/cmake"
cat > "$fake_tools/pkg-config" <<'EOF'
#!/bin/sh
case " $* " in
    *" sdl2 "*) [ "${FAKE_SDL2:-0}" = "1" ] && exit 0; exit 1 ;;
    *" SDL2_ttf "*) [ "${FAKE_SDL2_TTF:-0}" = "1" ] && exit 0; exit 1 ;;
    *) exit 1 ;;
esac
EOF
chmod +x "$fake_tools/pkg-config"
count=0
snapshot() {
    find "$sandbox" -print | sort
    find "$sandbox" -type f -exec cksum {} \; | sort
    find "$sandbox" -type l -exec ls -ld {} \; | sort
}
invoke() {
    "${INSTALL_TEST_SHELL:-sh}" "$script" --prefix "$sandbox/prefix" "$@"
}
install_data() {
    invoke --dry-run --data-dir "$sandbox/data" --probe-json "$sandbox/probe.json" \
        --mod-archive "frontier=$sandbox/archives/frontier.FIXTURE" \
        --mod-archive "huge-wars=$sandbox/archives/Giants.fixture" \
        --mod-archive "elves-return=$sandbox/archives/Elves.fixture" "$@"
}
check() {
    label=$1 expected_status=$2
    shift 2
    snapshot > "$root/logs/before"
    status=0
    "$@" > "$root/logs/output" 2>&1 || status=$?
    snapshot > "$root/logs/after"
    if ! cmp -s "$root/logs/before" "$root/logs/after"; then
        printf 'FAIL: %s changed sandbox\n' "$label" >&2; exit 1
    fi
    case $expected_status:$status in
        ok:0|fail:[1-9]*|two:2) ;;
        *) cat "$root/logs/output" >&2; printf 'FAIL: %s: exit %s\n' "$label" "$status" >&2; exit 1 ;;
    esac
    [ ! -e "$INSTALL_FORBIDDEN_CALLS" ] || { printf 'FAIL: forbidden network/extraction call\n' >&2; exit 1; }
    count=$((count + 1))
}
contains() { grep -F -- "$1" "$root/logs/output" >/dev/null || { cat "$root/logs/output" >&2; printf 'FAIL: missing %s\n' "$1" >&2; exit 1; }; }
excludes() { if grep -F -- "$1" "$root/logs/output" >/dev/null; then printf 'FAIL: unexpected %s\n' "$1" >&2; exit 1; fi; }

check 'full dry-run' ok install_data
for step in '1. Detect' '1a. Chosen' '2. Locate' '3. Full mod' '4. Build' '5. Preset' '5a. Offer' '6. Launcher' '7. Uninstall'; do contains "$step"; done
contains 'input=controller,touch,mouse,keyboard,joystick'
for key in 'rules=Frontier.rul' 'campaigns=all' 'codepatch_fixes=on' 'render_width=640' \
    'render_height=480' 'scale=nearest' 'pause_when_hidden=true' 'music=on' \
    'controller_layout=claw-default' 'setup_prefill=controllers' 'setup_ai_level=3' 'setup_remember=on'; do contains "$key"; done
contains '[Desktop Entry]'
contains 'Existing launcher: leave untouched'
excludes 'fps'
check 'lock-out fallback' ok install_data --input controller,keyboard
contains 'input=controller,keyboard'
contains 'touch and mouse remain lock-out fallback'
check 'class normalisation' ok install_data --input ' PEN, touch,pen,JOYSTICK '
contains 'input=pen,touch,joystick'
check 'mouse suppresses removal note' ok install_data --input mouse
excludes 'touch and mouse remain lock-out fallback'
contains 'Mapper not offered'
for invalid in gamepad auto 'controller,' ',touch' 'mouse,,pen'; do
    check "reject input $invalid" fail install_data --input "$invalid"
    contains 'invalid input class/list'
done
check 'missing argument' fail invoke --input
check 'unknown option' fail invoke --skip-mods
check 'conflicting sources' fail install_data --gog-installer "$sandbox/offline.fixture"

printf 'corrupted synthetic data\n' > "$sandbox/data/Army/Example.TXT"
rm "$sandbox/data/Default.RUL"
printf 'corrupted synthetic archive\n' > "$sandbox/archives/Giants.fixture"
check 'all mismatches and missing files, unchanged sandbox' fail install_data
contains 'MISMATCH: army/example.txt'
contains 'MISSING (or ambiguous/unsafe): default.rul'
contains 'MISMATCH archive: huge-wars'
contains 'stopped before any write'
excludes '4. Build'
printf 'synthetic native data\n' > "$sandbox/data/Army/Example.TXT"
printf 'synthetic rules\n' > "$sandbox/data/Default.RUL"
printf 'synthetic huge wars archive\n' > "$sandbox/archives/Giants.fixture"

check 'missing mods' fail invoke --dry-run --data-dir "$sandbox/data" --probe-json "$sandbox/probe.json"
for mod in frontier huge-wars elves-return; do contains "Missing mod $mod: fetch it yourself and pass --mod-archive"; done
excludes '4. Build'
check 'missing archive file' fail invoke --dry-run --data-dir "$sandbox/data" --probe-json "$sandbox/probe.json" \
    --mod-archive "frontier=$sandbox/archives/absent.fixture"
contains 'MISSING archive: frontier'

printf '{"schema":"realmrun-probe/1","input_classes":{"touch":2,"pen":1},"sdl":{"present":true,"touch_devices":0}}\n' > "$sandbox/probe.json"
check 'SDL touch count authoritative' ok install_data
contains 'input=pen'
printf '{broken json\n' > "$sandbox/probe.json"
check 'malformed probe rejected' fail install_data
contains 'invalid probe JSON'
printf '{"schema":"realmrun-probe/1","input_classes":{},"sdl":{"present":false}}\n' > "$sandbox/probe.json"
check 'unknown devices fallback' ok install_data
contains 'input=keyboard,mouse'

# Automatic probe discovery must use stdout, never the optional OUT filename.
mkdir -p "$sandbox/prefix/bin"
cat > "$sandbox/prefix/bin/realmrun-probe" <<'EOF'
#!/bin/sh
[ "$#" -eq 1 ] && [ "$1" = '-' ] || exit 97
printf '{"schema":"realmrun-probe/1","input_classes":{"keyboard":1,"pen":1},"sdl":{"present":true,"controllers":1,"touch_devices":0}}\n'
EOF
chmod +x "$sandbox/prefix/bin/realmrun-probe"
check 'automatic probe discovery' ok invoke --dry-run --data-dir "$sandbox/data" \
    --mod-archive "frontier=$sandbox/archives/Frontier.fixture" --mod-archive "huge-wars=$sandbox/archives/Giants.fixture" \
    --mod-archive "elves-return=$sandbox/archives/Elves.fixture"
contains 'Would run probe:'
contains 'input=controller,keyboard,pen'
rm "$sandbox/prefix/bin/realmrun-probe"

cat > "$sandbox/prefix/bin/realmrun" <<'EOF'
#!/bin/sh
case "$*" in *--map-controller*) exit 0 ;; esac
EOF
chmod +x "$sandbox/prefix/bin/realmrun"
check 'mapper hint present when binary supports it' ok install_data --input controller
contains 'Optional controller-mapper hint:'
contains 'realmrun --map-controller'
excludes '(?) mapper not built yet'
rm "$sandbox/prefix/bin/realmrun"

check 'mapper hint absent when binary not built' ok install_data --input controller
contains '(?) mapper not built yet'
excludes 'Optional controller-mapper hint:'

check 'offline extraction is reported only' ok invoke --dry-run --gog-installer "$sandbox/offline.fixture" \
    --probe-json "$sandbox/probe.json" --mod-archive "frontier=$sandbox/archives/Frontier.fixture" \
    --mod-archive "huge-wars=$sandbox/archives/Giants.fixture" --mod-archive "elves-return=$sandbox/archives/Elves.fixture"
contains 'innoextract: available'
contains 'DEFERRED: verify extracted native data'

check 'uninstall dry-run' ok invoke --dry-run --uninstall
contains "$XDG_DATA_HOME/realmrun"
contains "$XDG_CONFIG_HOME/realmrun"
contains "$sandbox/prefix/lib/realmrun/build"
excludes "$sandbox/data"
excludes "$sandbox/source"
awk '/^  remove / && $0 !~ /realmrun/ {exit 1}' "$root/logs/output"
check 'uninstall without a manifest fails cleanly' fail invoke --uninstall
contains 'nothing to uninstall'

check 'XDG overrides' ok install_data --xdg-data-home "$sandbox/alternate-data" \
    --xdg-config-home "$sandbox/alternate-config" --xdg-cache-home "$sandbox/alternate-cache"
contains "$sandbox/alternate-config/realmrun/presets/frontier-claw.toml"
contains "$sandbox/alternate-data/applications/realmrun.desktop"
check 'repository write destination rejected' fail install_data --prefix "$sandbox/source/output"
contains 'destination must be outside the repo'
ln -s "$sandbox/source" "$sandbox/repo-alias"
check 'repository destination symlink rejected' fail install_data --prefix "$sandbox/repo-alias/output"
contains 'destination must be outside the repo'
rm "$sandbox/repo-alias"
check 'Proton source rejected before access' fail invoke --dry-run --data-dir "$sandbox/steamapps/compatdata/fake"
contains 'Proton/Wine path is forbidden'

# Case collisions cannot be created on the usual macOS filesystem.
# On a case-insensitive filesystem cp reports these as the same file.
cp "$sandbox/data/Army/Example.TXT" "$sandbox/data/Army/example.txt" 2>/dev/null || :
if [ "$(find "$sandbox/data/Army" -type f | wc -l | tr -d ' ')" -gt 1 ]; then
    check 'case collision rejected' fail install_data
    contains 'MISSING (or ambiguous/unsafe): army/example.txt'
    rm "$sandbox/data/Army/example.txt"
fi
ln -s "$sandbox/data/Army/Example.TXT" "$sandbox/data/link.txt"
printf '%s  link.txt  base\n' "$data_hash" >> "$sandbox/source/manifests/native.sha256.txt"
check 'symlink data entry rejected' fail install_data
contains 'MISSING (or ambiguous/unsafe): link.txt'
rm "$sandbox/data/link.txt"
write_manifests
printf 'malformed hash  bad.txt  base\n' >> "$sandbox/source/manifests/native.sha256.txt"
check 'malformed manifest rejected' fail install_data
contains 'missing or malformed hash manifests'
check 'help' ok invoke --help

write_manifests          # a malformed row was appended above; restore clean lists
fake_install_data() {
    f_os=$1; f_sdl2=$2; f_ttf=${3:-0}
    env REALMRUN_OS_RELEASE="$f_os" PATH="$fake_tools" FAKE_SDL2="$f_sdl2" FAKE_SDL2_TTF="$f_ttf" \
        "${INSTALL_TEST_SHELL:-sh}" "$script" --prefix "$sandbox/prefix" --dry-run \
        --data-dir "$sandbox/data" --probe-json "$sandbox/probe.json" \
        --mod-archive "frontier=$sandbox/archives/frontier.FIXTURE" \
        --mod-archive "huge-wars=$sandbox/archives/Giants.fixture" \
        --mod-archive "elves-return=$sandbox/archives/Elves.fixture"
}

# Step 4 build preflight with fake PATH and distro hints
rm -f "$fake_tools/cmake"
check 'preflight missing cmake on void shows xbps-install hint and aborts' fail \
    fake_install_data "$sandbox/os-void" 1 0
contains 'Preflight miss: missing cmake'
contains 'xbps-install -S cmake'
contains 'stopped before any write'

cat > "$fake_tools/cmake" <<'EOF'
#!/bin/sh
exit 0
EOF
chmod +x "$fake_tools/cmake"

check 'preflight missing sdl2 void shows xbps-install hint and aborts' fail \
    fake_install_data "$sandbox/os-void" 0 0
contains 'Preflight miss: missing sdl2'
contains 'xbps-install -S SDL2-devel'
contains 'stopped before any write'

check 'preflight missing sdl2 arch shows pacman hint and aborts' fail \
    fake_install_data "$sandbox/os-arch" 0 0
contains 'Preflight miss: missing sdl2'
contains 'pacman -S sdl2'
contains 'stopped before any write'

check 'preflight missing sdl2 debian shows apt hint and aborts' fail \
    fake_install_data "$sandbox/os-debian" 0 0
contains 'Preflight miss: missing sdl2'
contains 'apt install libsdl2-dev'
contains 'stopped before any write'

check 'preflight missing sdl2 fedora shows dnf hint and aborts' fail \
    fake_install_data "$sandbox/os-fedora" 0 0
contains 'Preflight miss: missing sdl2'
contains 'dnf install SDL2-devel'
contains 'stopped before any write'

rm -f "$fake_tools/pkg-config"
check 'preflight missing pkg-config' fail \
    fake_install_data "$sandbox/os-debian" 0 0
contains 'Preflight miss: missing pkg-config'
contains 'apt install'

cat > "$fake_tools/pkg-config" <<'EOF'
#!/bin/sh
case " $* " in
    *" sdl2 "*) [ "${FAKE_SDL2:-0}" = "1" ] && exit 0; exit 1 ;;
    *" SDL2_ttf "*) [ "${FAKE_SDL2_TTF:-0}" = "1" ] && exit 0; exit 1 ;;
    *) exit 1 ;;
esac
EOF
chmod +x "$fake_tools/pkg-config"

rm -f "$fake_tools/cc"
check 'preflight missing compiler' fail \
    fake_install_data "$sandbox/os-debian" 1 0
contains 'Preflight miss: missing compiler'
contains 'apt install'

cat > "$fake_tools/cc" <<'EOF'
#!/bin/sh
exit 0
EOF
chmod +x "$fake_tools/cc"

check 'preflight success with sdl2 and optional ttf' ok \
    fake_install_data "$sandbox/os-debian" 1 1
contains 'Preflight: cmake, cc, pkg-config, SDL2 found (SDL2_ttf optional: found)'

check 'preflight success with sdl2 and optional ttf missing' ok \
    fake_install_data "$sandbox/os-debian" 1 0
contains 'Preflight: cmake, cc, pkg-config, SDL2 found (SDL2_ttf optional: not found'

# ---------------------------------------------------------------------------
# Real (writing) install into an isolated prefix + XDG roots. These mutate the
# sandbox, so they run after every read-only `check` case and use their own
# dedicated directories; `check`'s unchanged-sandbox invariant does not apply.
# ---------------------------------------------------------------------------
write_manifests          # a malformed row was appended above; restore clean lists
rhome=$sandbox/real-home
rprefix=$sandbox/real-prefix
rdata=$sandbox/real-xdg-data
rconfig=$sandbox/real-xdg-config
rcache=$sandbox/real-xdg-cache
mkdir -p "$rhome" "$rdata/applications"
real_base() {            # prefix extra-args... (always --no-build, synthetic inputs)
    rp=$1; shift
    env HOME="$rhome" "${INSTALL_TEST_SHELL:-sh}" "$script" --prefix "$rp" --no-build \
        --data-dir "$sandbox/data" --probe-json "$sandbox/probe.json" \
        --xdg-data-home "$rdata" --xdg-config-home "$rconfig" --xdg-cache-home "$rcache" \
        --mod-archive "frontier=$sandbox/archives/Frontier.fixture" \
        --mod-archive "huge-wars=$sandbox/archives/Giants.fixture" \
        --mod-archive "elves-return=$sandbox/archives/Elves.fixture" "$@"
}
real_run() {             # label expected-status cmd...
    label=$1 expected=$2; shift 2
    rstatus=0
    "$@" > "$root/logs/output" 2>&1 || rstatus=$?
    case $expected:$rstatus in ok:0|fail:[1-9]*) ;; *) cat "$root/logs/output" >&2
        printf 'FAIL: %s: exit %s\n' "$label" "$rstatus" >&2; exit 1 ;; esac
    [ ! -e "$INSTALL_FORBIDDEN_CALLS" ] || { printf 'FAIL: forbidden call during %s\n' "$label" >&2; exit 1; }
    count=$((count + 1))
}
exists() { [ -e "$1" ] || { printf 'FAIL: expected path missing: %s\n' "$1" >&2; exit 1; }; }
absent() { [ ! -e "$1" ] || { printf 'FAIL: unexpected path present: %s\n' "$1" >&2; exit 1; }; }

# A foreign launcher already occupies the default name -> never overwritten.
printf 'foreign launcher sentinel\n' > "$rdata/applications/realmrun.desktop"
real_run 'real install (foreign launcher present)' ok real_base "$rprefix"
contains '(?) mod/overlay extraction NOT performed'
rpreset=$rconfig/realmrun/presets/frontier-claw.toml
rdesktop=$rdata/applications/realmrun-2.desktop
rprobe=$rcache/realmrun/probe.json
rman=$rprefix/lib/realmrun/manifest.txt
exists "$rpreset"; exists "$rdesktop"; exists "$rprobe"; exists "$rman"
grep -Fq 'rules=Frontier.rul' "$rpreset" || { printf 'FAIL: preset content\n' >&2; exit 1; }
grep -Fq "Exec=\"$rprefix/bin/realmrun\"" "$rdesktop" || { printf 'FAIL: launcher Exec\n' >&2; exit 1; }
grep -Fq 'foreign launcher sentinel' "$rdata/applications/realmrun.desktop" || { printf 'FAIL: foreign launcher touched\n' >&2; exit 1; }
absent "$rprefix/bin/realmrun"            # --no-build installs no engine binary
# the manifest records exactly the paths that exist; each listed path is present
while IFS=' ' read -r _ target; do exists "$target"; done < "$rman"

# Idempotent re-run: identical manifest, no new launcher, foreign still intact.
cp "$rman" "$root/logs/manifest1"
real_run 'idempotent re-run' ok real_base "$rprefix"
cmp -s "$rman" "$root/logs/manifest1" || { printf 'FAIL: manifest changed on re-run\n' >&2; exit 1; }
exists "$rdesktop"; absent "$rdata/applications/realmrun-3.desktop"
grep -Fq 'foreign launcher sentinel' "$rdata/applications/realmrun.desktop" || { printf 'FAIL: foreign launcher touched on re-run\n' >&2; exit 1; }

# Refusals (all abort before any write).
real_run 'real refuses without --prefix' fail \
    env HOME="$rhome" "${INSTALL_TEST_SHELL:-sh}" "$script" --no-build \
    --data-dir "$sandbox/data" --probe-json "$sandbox/probe.json" \
    --mod-archive "frontier=$sandbox/archives/Frontier.fixture" \
    --mod-archive "huge-wars=$sandbox/archives/Giants.fixture" \
    --mod-archive "elves-return=$sandbox/archives/Elves.fixture"
contains 'requires an explicit --prefix'
real_run 'real refuses HOME directory as prefix' fail real_base "$rhome"
contains 'refusing to install directly into'
real_run 'real refuses filesystem root' fail real_base /
contains 'filesystem root'
mkdir -p "$sandbox/foreign"; printf 'unrelated\n' > "$sandbox/foreign/other.txt"
real_run 'real refuses non-empty foreign prefix' fail real_base "$sandbox/foreign"
contains 'without a realmrun install marker'
exists "$sandbox/foreign/other.txt"
real_run 'real refuses --gog-installer' fail \
    env HOME="$rhome" "${INSTALL_TEST_SHELL:-sh}" "$script" --prefix "$sandbox/real-gog" --no-build \
    --gog-installer "$sandbox/offline.fixture" --probe-json "$sandbox/probe.json" \
    --xdg-config-home "$rconfig" \
    --mod-archive "frontier=$sandbox/archives/Frontier.fixture" \
    --mod-archive "huge-wars=$sandbox/archives/Giants.fixture" \
    --mod-archive "elves-return=$sandbox/archives/Elves.fixture"
contains 'FAIL-CLOSED'
absent "$sandbox/real-gog"

# Hash mismatch aborts before any write into a fresh prefix.
printf 'corrupted archive\n' > "$sandbox/archives/Giants.fixture"
real_run 'real hash mismatch aborts' fail \
    env HOME="$rhome" "${INSTALL_TEST_SHELL:-sh}" "$script" --prefix "$sandbox/real-abort" --no-build \
    --data-dir "$sandbox/data" --probe-json "$sandbox/probe.json" \
    --xdg-config-home "$sandbox/real-abort-config" \
    --mod-archive "frontier=$sandbox/archives/Frontier.fixture" \
    --mod-archive "huge-wars=$sandbox/archives/Giants.fixture" \
    --mod-archive "elves-return=$sandbox/archives/Elves.fixture"
contains 'stopped before any write'
absent "$sandbox/real-abort"; absent "$sandbox/real-abort-config"
printf 'synthetic huge wars archive\n' > "$sandbox/archives/Giants.fixture"   # restore

# Uninstall removes exactly the recorded set and nothing else.
installed_paths=$(awk '{print $2}' "$rman")
real_run 'real uninstall' ok \
    env HOME="$rhome" "${INSTALL_TEST_SHELL:-sh}" "$script" --prefix "$rprefix" --uninstall
for p in $installed_paths; do absent "$p"; done
absent "$rprefix/lib/realmrun"
grep -Fq 'foreign launcher sentinel' "$rdata/applications/realmrun.desktop" || { printf 'FAIL: uninstall removed foreign launcher\n' >&2; exit 1; }
exists "$rdata/applications"              # pre-existing dir with the foreign entry survives
exists "$sandbox/data/Army/Example.TXT"   # user game data untouched
real_run 'uninstall again fails cleanly' fail \
    env HOME="$rhome" "${INSTALL_TEST_SHELL:-sh}" "$script" --prefix "$rprefix" --uninstall
contains 'nothing to uninstall'

# Probe auto-run in real mode with stub realmrun-probe (no --probe-json passed)
real_base_noprobe() {
    rp=$1; shift
    env HOME="$rhome" "${INSTALL_TEST_SHELL:-sh}" "$script" --prefix "$rp" --no-build \
        --data-dir "$sandbox/data" \
        --xdg-data-home "$rdata" --xdg-config-home "$rconfig" --xdg-cache-home "$rcache" \
        --mod-archive "frontier=$sandbox/archives/Frontier.fixture" \
        --mod-archive "huge-wars=$sandbox/archives/Giants.fixture" \
        --mod-archive "elves-return=$sandbox/archives/Elves.fixture" "$@"
}
cat > "$root/bin/realmrun-probe" <<'EOF'
#!/bin/sh
[ "$#" -eq 1 ] && [ "$1" = '-' ] || exit 97
printf '{"schema":"realmrun-probe/1","input_classes":{"keyboard":1,"mouse":1},"sdl":{"present":true,"controllers":0,"touch_devices":0}}\n'
EOF
chmod +x "$root/bin/realmrun-probe"
rprobe_prefix=$sandbox/real-probe-prefix
real_run 'real probe auto-run with stub realmrun-probe' ok real_base_noprobe "$rprobe_prefix"
contains 'Running probe: realmrun-probe -'
exists "$rcache/realmrun/probe.json"
grep -Fq '"schema":"realmrun-probe/1"' "$rcache/realmrun/probe.json" || { printf 'FAIL: probe.json content\n' >&2; exit 1; }
rm "$root/bin/realmrun-probe"
env HOME="$rhome" "${INSTALL_TEST_SHELL:-sh}" "$script" --prefix "$rprobe_prefix" --uninstall >/dev/null 2>&1 || :

printf 'installer: %s cases passed; read-only checks + isolated real install/uninstall; no network/extraction calls\n' "$count"
