# SPDX-License-Identifier: GPL-3.0-or-later
# Sourced by setup-gui and by the installed launcher.
# Handhelds / SBCs (MSI Claw Buildroot, Khadas VIM1S) keep libSDL2 outside the default
# library path. If the system has no libSDL2 we expose ONLY that one library (never a whole
# foreign rootfs, which would shadow glibc) through a private LD_LIBRARY_PATH directory.
sdl_fallback() {
    for d in /usr/lib /usr/lib64 /lib /usr/lib/x86_64-linux-gnu /usr/lib/aarch64-linux-gnu \
             /lib/x86_64-linux-gnu /lib/aarch64-linux-gnu /usr/local/lib; do
        [ -e "$d/libSDL2-2.0.so.0" ] && return 0
    done
    for d in /opt/claw-app-runtime/usr/lib /mnt/programs/usr/lib/aarch64-linux-gnu /mnt/programs/usr/lib; do
        if [ -e "$d/libSDL2-2.0.so.0" ]; then
            fb="${XDG_RUNTIME_DIR:-/tmp}/realmrun-sdl.$(id -u)"
            mkdir -p "$fb" 2>/dev/null && ln -sf "$d/libSDL2-2.0.so.0" "$fb/libSDL2-2.0.so.0" 2>/dev/null &&
                LD_LIBRARY_PATH="$fb${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" && export LD_LIBRARY_PATH
            return 0
        fi
    done
    return 0
}
