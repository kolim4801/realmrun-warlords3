#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Mirrors .github/workflows/ci.yml locally (GitHub Actions is billing-blocked, MASTER-PLAN §8).
# Works on macOS (Homebrew SDL2) and Linux (system SDL2 dev package).
set -eu

cd "$(dirname "$0")/.."

sh tools/check-clean.sh

build_dir=build-ci

if [ "$(uname -s)" = "Darwin" ] && command -v brew >/dev/null 2>&1; then
    sdl2_prefix=$(brew --prefix sdl2)
    export CMAKE_PREFIX_PATH="${sdl2_prefix}${CMAKE_PREFIX_PATH:+:$CMAKE_PREFIX_PATH}"
fi

cmake -S . -B "$build_dir" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build "$build_dir"
ctest --test-dir "$build_dir" --output-on-failure

# Opt-in ARM64 cross build + qemu ctest (D-019 portability proxy). Off by
# default so Mac CI is unaffected; needs the aarch64 cross toolchain + qemu.
if [ "${REALMRUN_CI_ARM64:-0}" = "1" ]; then
    echo "ci-local: REALMRUN_CI_ARM64=1 -> running tools/ci-arm64.sh"
    sh tools/ci-arm64.sh
fi
