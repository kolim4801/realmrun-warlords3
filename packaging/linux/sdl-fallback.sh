# SPDX-License-Identifier: GPL-3.0-or-later
# Sourced by setup-gui and by the installed launcher.
# Handhelds / SBCs may keep libraries outside the default library path. Expose only
# missing libraries through a private directory, never a whole foreign rootfs.
sdl_fallback() {
    fb_added=0
    fb=
    for lib in libSDL2-2.0.so.0 libvorbisfile.so.3 libvorbis.so.0 libogg.so.0 libXss.so.1 libdecor-0.so.0; do
        found=0
        for d in /usr/lib /usr/lib64 /lib /usr/lib/x86_64-linux-gnu /usr/lib/aarch64-linux-gnu \
                 /lib/x86_64-linux-gnu /lib/aarch64-linux-gnu /usr/local/lib; do
            if [ -e "$d/$lib" ]; then found=1; break; fi
        done
        [ "$found" -eq 1 ] && continue
        for d in /opt/claw-app-runtime/usr/lib /run/claw/apps/usr/lib \
                 /mnt/programs/usr/lib/aarch64-linux-gnu /mnt/programs/usr/lib; do
            if [ -e "$d/$lib" ]; then
                if [ -z "$fb" ]; then
                    fb="${XDG_RUNTIME_DIR:-/tmp}/realmrun-sdl.$(id -u)"
                    # Check each write bit separately so either one rejects the directory.
                    if ! mkdir -m 700 "$fb" 2>/dev/null &&
                       ! { [ -d "$fb" ] && [ ! -L "$fb" ] && [ -O "$fb" ] &&
                           fb_writable=$(find "$fb" -maxdepth 0 \( -perm -020 -o -perm -002 \) -print 2>/dev/null) &&
                           [ -z "$fb_writable" ]; }; then
                        fb=$(mktemp -d "${fb}.XXXXXX" 2>/dev/null) || return 0
                    fi
                fi
                if ln -sf "$d/$lib" "$fb/$lib" 2>/dev/null; then
                    fb_added=1
                fi
                break
            fi
        done
    done
    if [ "$fb_added" -eq 1 ]; then
        case ":${LD_LIBRARY_PATH:-}:" in
            *":$fb:"*) ;;
            *) LD_LIBRARY_PATH="$fb${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" ;;
        esac
        export LD_LIBRARY_PATH
    fi
    return 0
}
