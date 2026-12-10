#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
#
# ARM64 cross-build CI: configure + build the core library, no-SDL CLIs and
# the ctest suite for aarch64 Linux with the cross toolchain, run every test
# under qemu-aarch64 user-mode emulation, then print a size report against the
# D-019 engine-binary budget (docs/ARCHITECTURE.md "Resource budget").
#
# This is a functional / portability proxy for the Khadas VIM1S (D-019) — it
# exercises the aarch64 code paths (unsigned char, LE readers) that an x86_64
# build cannot. It is NOT a perf measurement: qemu has no GPU and skewed
# timing, so CPU/RSS/startup budgets are signed off only on the L4-perf VM and
# the real board (docs/VIM1S.md), never here.
#
# Requires on the host: aarch64-linux-gnu-gcc, qemu-aarch64-static (or
# qemu-aarch64), cmake, ninja. SDL2 for aarch64 is optional — when absent the
# SDL frontend is skipped and the core + tests + CLIs still build and run.
#
# Options (env):
#   REALMRUN_TUNE_A35=1   pass -DREALMRUN_TUNE_A35=ON (-mcpu=cortex-a35)
#   REALMRUN_SANITIZE=1   pass -DREALMRUN_SANITIZE=ON (ASan/UBSan under qemu)
set -eu

cd "$(dirname "$0")/.."

toolchain=cmake/toolchain-aarch64-linux-gnu.cmake
build_dir=build-arm64

# --- host prerequisites -----------------------------------------------------
missing=
command -v aarch64-linux-gnu-gcc >/dev/null 2>&1 || missing="$missing aarch64-linux-gnu-gcc"
command -v cmake                 >/dev/null 2>&1 || missing="$missing cmake"
command -v ninja                 >/dev/null 2>&1 || missing="$missing ninja"
if ! command -v qemu-aarch64-static >/dev/null 2>&1 \
   && ! command -v qemu-aarch64 >/dev/null 2>&1; then
    missing="$missing qemu-aarch64-static"
fi
if [ -n "$missing" ]; then
    echo "ci-arm64: missing host tools:$missing" >&2
    echo "ci-arm64: install gcc-aarch64-linux-gnu libc6-dev-arm64-cross qemu-user-static" >&2
    exit 1
fi

cmake_opts="-DCMAKE_BUILD_TYPE=MinSizeRel"
if [ "${REALMRUN_TUNE_A35:-0}" = "1" ]; then
    cmake_opts="$cmake_opts -DREALMRUN_TUNE_A35=ON"
    echo "ci-arm64: Cortex-A35 tuning ON (-mcpu=cortex-a35)"
fi
if [ "${REALMRUN_SANITIZE:-0}" = "1" ]; then
    cmake_opts="$cmake_opts -DREALMRUN_SANITIZE=ON"
    echo "ci-arm64: sanitizers ON (ASan/UBSan under qemu)"
fi

# --- configure + build ------------------------------------------------------
rm -rf "$build_dir"
# shellcheck disable=SC2086
cmake -S . -B "$build_dir" -G Ninja \
      -DCMAKE_TOOLCHAIN_FILE="$toolchain" $cmake_opts
cmake --build "$build_dir"

# --- test under qemu --------------------------------------------------------
# CMAKE_CROSSCOMPILING_EMULATOR (set by the toolchain file) makes ctest run
# each aarch64 binary through qemu-aarch64 transparently.
ctest --test-dir "$build_dir" --output-on-failure

# --- size report vs D-019 engine-binary budget -----------------------------
echo
echo "=== ARM64 size report (D-019 engine-binary budget: stripped engine <= 2 MiB) ==="
echo "note: the shipped 'engine' is the SDL2 'realmrun' exe (dynamically linked);"
echo "      it is not built here when aarch64 SDL2 is absent. The figures below are"
echo "      the aarch64 core static lib + the no-SDL test/CLI binaries for tracking."
echo

strip_bin=aarch64-linux-gnu-strip
size_bin=aarch64-linux-gnu-size
budget_bytes=$((2 * 1024 * 1024))

report_one() {
    f=$1
    [ -f "$f" ] || return 0
    raw=$(wc -c < "$f" | tr -d ' ')
    stripped="(n/a)"
    if command -v "$strip_bin" >/dev/null 2>&1; then
        cp "$f" "$f.stripped" 2>/dev/null && "$strip_bin" "$f.stripped" 2>/dev/null \
            && stripped=$(wc -c < "$f.stripped" | tr -d ' ')
        rm -f "$f.stripped"
    fi
    printf '  %-28s raw=%-10s stripped=%s bytes\n' "$(basename "$f")" "$raw" "$stripped"
}

# section sizes (text/data/bss) of the core lib + binaries, if `size` is present
if command -v "$size_bin" >/dev/null 2>&1; then
    echo "-- section sizes ($size_bin) --"
    # shellcheck disable=SC2046
    "$size_bin" $(find "$build_dir" \( -name '*.a' -o -name 'test_*' -o -name 'realmrun-*' \) \
                 -type f 2>/dev/null | sort) 2>/dev/null || true
    echo
fi

echo "-- file sizes (raw / stripped) --"
for a in "$build_dir"/src/core/*.a; do report_one "$a"; done
for t in "$build_dir"/tools/realmrun-records "$build_dir"/tools/realmrun-manifest-check; do
    report_one "$t"
done
# the SDL2 engine exe only exists when aarch64 SDL2 was found
if [ -f "$build_dir/realmrun" ]; then
    echo
    echo "-- engine exe vs D-019 budget --"
    report_one "$build_dir/realmrun"
    sz=$(wc -c < "$build_dir/realmrun" | tr -d ' ')
    if [ "$sz" -le "$budget_bytes" ]; then
        echo "  PASS: realmrun (unstripped) ${sz} bytes <= ${budget_bytes} (2 MiB)"
    else
        echo "  NOTE: realmrun (unstripped) ${sz} bytes > 2 MiB; check the stripped size above"
    fi
else
    echo
    echo "  (realmrun engine exe not built: aarch64 SDL2 absent — core/tests/CLIs only)"
fi

echo
echo "ci-arm64: OK"
