# SPDX-License-Identifier: GPL-3.0-or-later
#
# CMake toolchain file: cross-compile realmrun for aarch64 Linux from an
# x86_64 host, running the test binaries under qemu-aarch64 user-mode
# emulation. This is the CI / quick-functional proxy for the Khadas VIM1S
# (D-019); it is NOT valid for perf numbers (no GPU, skewed timing) — budget
# sign-off happens on the L4-perf VM and the real board (docs/VIM1S.md).
#
# Usage:
#   cmake -S . -B build-arm64 -G Ninja \
#         -DCMAKE_TOOLCHAIN_FILE=cmake/toolchain-aarch64-linux-gnu.cmake
#
# Expects the Debian/Ubuntu cross packages on the host:
#   gcc-aarch64-linux-gnu  libc6-dev-arm64-cross  qemu-user-static (or
#   qemu-aarch64-static). SDL2 for aarch64 is optional — when absent the SDL
#   frontend (realmrun, realmrun-view) is skipped and the core library, its
#   tests and the no-SDL CLIs still build and run (root CMakeLists.txt).

set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)

set(CMAKE_C_COMPILER   aarch64-linux-gnu-gcc)
set(CMAKE_CXX_COMPILER aarch64-linux-gnu-g++)

# The cross gcc knows its own sysroot; we only steer find_package/library
# lookup at the aarch64 multiarch tree so an accidental host SDL2 is never
# picked up for the target.
set(CMAKE_FIND_ROOT_PATH /usr/aarch64-linux-gnu)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)   # use host tools (cmake, ninja)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)    # target libs only
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)    # target headers only
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

# Run cross-built test binaries through qemu-aarch64 so `ctest` works on the
# x86_64 host. -L points the emulator at the target dynamic loader / libc.
find_program(REALMRUN_QEMU_AARCH64 NAMES qemu-aarch64-static qemu-aarch64)
if(REALMRUN_QEMU_AARCH64)
    set(CMAKE_CROSSCOMPILING_EMULATOR
        "${REALMRUN_QEMU_AARCH64};-L;/usr/aarch64-linux-gnu")
endif()
