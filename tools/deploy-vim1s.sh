#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Deploy helper for the Khadas VIM1S low-end ARM64 reference device (docs/VIM1S.md, D-019).
# Reads ONLY the env vars VIM1S_HOST and VIM1S_USER. No hosts, users, passwords or keys are
# stored in this file or the repo (key-based SSH only; see docs/VIM1S.md security rule).
set -eu

mode="${1:-src}"           # src = rsync source, build natively on the board, run ctest
                           # bin = scp the already-stripped binary only
remote_src="${VIM1S_REMOTE_SRC:-realmrun-src}"
remote_test="${VIM1S_REMOTE_TEST:-realmrun-test}"

if [ -z "${VIM1S_HOST:-}" ] || [ -z "${VIM1S_USER:-}" ]; then
    echo "deploy-vim1s: set VIM1S_HOST and VIM1S_USER in the environment (key-based SSH)." >&2
    echo "  example: VIM1S_HOST=board.lan VIM1S_USER=khadas sh tools/deploy-vim1s.sh src" >&2
    exit 2
fi

cd "$(dirname "$0")/.."
target="${VIM1S_USER}@${VIM1S_HOST}"

case "$mode" in
    src)
        rsync -az --delete --exclude 'build-*' --exclude '.git' --exclude 'gamedata' ./ "${target}:~/${remote_src}/"
        ssh "$target" "
            cd ~/${remote_src} &&
            cmake -S . -B build-vim1s -G Ninja -DCMAKE_BUILD_TYPE=Release -DREALMRUN_TUNE_A35=ON &&
            cmake --build build-vim1s &&
            ctest --test-dir build-vim1s --output-on-failure"
        ;;
    bin)
        bin="${VIM1S_BIN:-build-vim1s/realmrun}"
        if [ ! -f "$bin" ]; then
            echo "deploy-vim1s: binary '$bin' not found (build + strip first, or set VIM1S_BIN)." >&2
            exit 1
        fi
        ssh "$target" "mkdir -p ~/${remote_test}"
        scp "$bin" "${target}:~/${remote_test}/"
        ;;
    *)
        echo "deploy-vim1s: unknown mode '$mode' (expected 'src' or 'bin')." >&2
        exit 2
        ;;
esac
