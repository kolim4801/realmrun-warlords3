#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Wrap a warlords3-native-port-<ver>-linux-<arch>.tar.gz (tools/make-release.sh) into the self-extracting
# GUI setup <name>.run: a POSIX sh header that checks the arch, verifies the payload SHA-256, unpacks to a
# temp dir and starts bin/warlords3-setup-gui (or forwards --cli / any args to ./install).
# Usage: tools/make-run.sh TARBALL OUT.run
set -eu
tb=$1; run=$2
base=$(basename "$tb" .tar.gz)
ver=$(printf '%s\n' "$base" | sed -n 's/^warlords3-native-port-\(.*\)-linux-\(x86_64\|aarch64\)$/\1/p')
arch=$(printf '%s\n' "$base" | sed -n 's/^warlords3-native-port-.*-linux-\(x86_64\|aarch64\)$/\1/p')
if [ -z "$ver" ] || [ -z "$arch" ]; then
    echo "make-run: unexpected tarball name $base" >&2
    exit 2
fi
sha=$(sha256sum "$tb" | awk '{print $1}')
hdr=$(mktemp); trap 'rm -f "$hdr"' EXIT
cat > "$hdr" <<HDR
#!/bin/sh
# ============================================================================
# Warlords III: Darklords Rising — Native 64-Bit Port (realmrun v$ver)
# Interface-Only (Windows-Style GUI) Setup Wizard for Linux ($arch)
#
# Usage (Graphical Setup Wizard - Default):
#   chmod +x $base.run && ./$base.run
#   (or: sh $base.run)
#
# Usage (Headless / CLI Fallback):
#   sh $base.run --cli --original "/path/to/Warlords3-Frontier"
# ============================================================================
set -eu

ARCH="$arch"
VERSION="$ver"
EXPECTED_SHA256="$sha"
PAYLOAD_LINE=@PAYLOAD_LINE@
HDR
cat >> "$hdr" <<'HDR'

# 1. Architecture check
HOST_ARCH=$(uname -m 2>/dev/null || echo unknown)
case "$HOST_ARCH" in
  arm64) HOST_ARCH="aarch64" ;;
  amd64) HOST_ARCH="x86_64" ;;
esac
if [ "$HOST_ARCH" != "$ARCH" ] && [ "${WARLORDS3_IGNORE_ARCH:-0}" != "1" ]; then
  printf "ERROR: This installer is for Linux %s, but your machine is %s.\n" "$ARCH" "$HOST_ARCH" >&2
  printf "Please download warlords3-native-port-%s-linux-%s.run from https://goodoldgames.dev/page/warlords-iii\n" "$VERSION" "$HOST_ARCH" >&2
  exit 1
fi

# 2. Extract embedded tar.gz payload
WORK_DIR=$(mktemp -d "${TMPDIR:-/tmp}/warlords3-installer.XXXXXX")
cleanup() { rm -rf "$WORK_DIR"; }
trap cleanup EXIT
trap 'cleanup; exit 130' INT TERM

LC_ALL=C tail -n +"$PAYLOAD_LINE" "$0" > "$WORK_DIR/payload.tar.gz"

if command -v sha256sum >/dev/null 2>&1; then
  ACTUAL_SHA=$(sha256sum "$WORK_DIR/payload.tar.gz" | awk '{print $1}')
elif command -v shasum >/dev/null 2>&1; then
  ACTUAL_SHA=$(shasum -a 256 "$WORK_DIR/payload.tar.gz" | awk '{print $1}')
else
  printf "ERROR: sha256sum or shasum is required to verify the payload.\n" >&2
  exit 1
fi

if [ "$ACTUAL_SHA" != "$EXPECTED_SHA256" ]; then
  printf "ERROR: Payload SHA-256 mismatch (expected %s, got %s).\n" "$EXPECTED_SHA256" "$ACTUAL_SHA" >&2
  exit 1
fi

gzip -dc "$WORK_DIR/payload.tar.gz" | tar xf - -C "$WORK_DIR"
PKG_DIR="$WORK_DIR/warlords3-native-port-${VERSION}-linux-${ARCH}"

# 3. If user explicitly requested CLI flags (--cli or -- ...), forward to ./install
#    (not exec'd, so the temp dir is still removed afterwards)
if [ "${1:-}" = "--cli" ] || [ "${1:-}" = "--" ]; then
  shift
  rc=0; "$PKG_DIR/install" "$@" || rc=$?; exit "$rc"
elif [ $# -gt 0 ] && [ "${1:-}" != "--gui" ]; then
  rc=0; "$PKG_DIR/install" "$@" || rc=$?; exit "$rc"
fi

# 4. Launch the Windows-Style Graphical Setup Wizard (Interface-Only Mode)
if [ -x "$PKG_DIR/bin/warlords3-setup-gui" ]; then
  export WARLORDS3_PKG_DIR="$PKG_DIR"
  if "$PKG_DIR/bin/warlords3-setup-gui"; then
    exit 0
  fi
fi

printf "Note: Could not open SDL2 window (no active X11/Wayland display or libsdl2-2.0-0 missing).\n" >&2
printf "Install libsdl2-2.0-0 and innoextract (e.g. sudo apt install libsdl2-2.0-0 innoextract) and re-run.\n" >&2
exit 1
__PAYLOAD_BELOW__
HDR
n=$(( $(wc -l < "$hdr") + 1 ))
sed "s/@PAYLOAD_LINE@/$n/" "$hdr" > "$run.tmp"
cat "$tb" >> "$run.tmp"
chmod 755 "$run.tmp"; mv -f "$run.tmp" "$run"
tail -n +"$n" "$run" | cmp -s - "$tb" || { echo "make-run: payload check failed" >&2; exit 1; }
echo "make-run: $run (payload line $n, sha256 $sha)"
