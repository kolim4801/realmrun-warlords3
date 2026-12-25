#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
set -eu

usage() {
    printf '%s\n' 'Usage: tools/build-windows.sh [--version V] [--out DIR]'
}

ver=1.10.0
out=dist-win64
while [ "$#" -gt 0 ]; do
    case "$1" in
        --version|--out)
            if [ "$#" -lt 2 ] || [ -z "$2" ]; then
                usage >&2
                exit 2
            fi
            case "$1" in
                --version) ver=$2 ;;
                --out) out=$2 ;;
            esac
            shift 2 ;;
        -h|--help) usage; exit 0 ;;
        *) usage >&2; exit 2 ;;
    esac
done
case "$ver" in
    [!0-9]*|*[!0-9A-Za-z._-]*) printf 'Invalid version: %s\n' "$ver" >&2; exit 2 ;;
esac

cd "$(dirname "$0")/.."
case "$out" in
    /*) ;;
    *) out="$PWD/$out" ;;
esac

cc=x86_64-w64-mingw32-gcc-posix
cxx=x86_64-w64-mingw32-g++-posix
strip=x86_64-w64-mingw32-strip
objdump=x86_64-w64-mingw32-objdump
for tool in "$cc" "$cxx" "$strip" "$objdump" cmake ninja makensis zip curl tar sha256sum flock; do
    command -v "$tool" >/dev/null 2>&1 || {
        printf 'Missing tool: %s\n' "$tool" >&2
        exit 3
    }
done

export TMPDIR="${TMPDIR:-/tmp}"
deps="${REALMRUN_WIN64_DEPS:-$PWD/build/win64-deps}"
while [ "$deps" != / ] && [ "${deps%/}" != "$deps" ]; do
    deps=${deps%/}
done
(umask 077; mkdir -p -m 700 -- "$deps")
if [ -L "$deps" ] || [ ! -d "$deps" ]; then
    printf 'Invalid dependency directory: %s\n' "$deps" >&2
    exit 1
fi
metadata=$(stat -c '%u %a' -- "$deps")
mode=${metadata#* }
if [ "${metadata%% *}" != "$(id -u)" ] || [ "$((0$mode & 022))" -ne 0 ]; then
    printf 'Unsafe dependency directory ownership or permissions: %s\n' "$deps" >&2
    exit 1
fi
deps="$(CDPATH= cd -- "$deps" && pwd -P)"
exec 9>"$deps/.build.lock"
# Keep the shared dependencies stable through packaging and publication.
flock 9

work=$(mktemp -d "$TMPDIR/rr-win64-package.XXXXXXXX")
trap 'rm -rf "$work"' EXIT
trap 'exit 1' HUP INT TERM

toolchain="$deps/mingw64-toolchain.cmake"
cat > "$toolchain" <<EOF
set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR AMD64)
set(CMAKE_C_COMPILER $cc)
set(CMAKE_CXX_COMPILER $cxx)
EOF

verify_sha256() {
    printf '%s  %s\n' "$2" "$1" | sha256sum --check --status
}

fetch() {
    if [ ! -f "$deps/$2" ]; then
        if [ -n "${4:-}" ] && [ -f "$4" ] && verify_sha256 "$4" "$3"; then
            cp "$4" "$deps/$2.part"
        else
            curl -fLsS "$1" -o "$deps/$2.part"
        fi
        if ! verify_sha256 "$deps/$2.part" "$3"; then
            printf 'SHA-256 mismatch: %s\n' "$2" >&2
            rm -f -- "$deps/$2.part"
            return 1
        fi
        mv "$deps/$2.part" "$deps/$2"
    elif ! verify_sha256 "$deps/$2" "$3"; then
        printf 'SHA-256 mismatch: %s\n' "$deps/$2" >&2
        return 1
    fi
}

configure() {
    cmake -G Ninja -DCMAKE_TOOLCHAIN_FILE="$toolchain" -DCMAKE_BUILD_TYPE=Release "$@"
}

sdl_archive=SDL2-devel-2.30.11-mingw.tar.gz
ogg_archive=libogg-1.3.5.tar.gz
vorbis_archive=libvorbis-1.3.7.tar.gz
fetch "https://www.libsdl.org/release/$sdl_archive" "$sdl_archive" \
    0590db0a47b564aab92499ed03eaa75db9aee17c371080caa3b05df9d49d9ff9 \
    "$TMPDIR/ja2-win64-deps/$sdl_archive"
fetch "https://downloads.xiph.org/releases/ogg/$ogg_archive" "$ogg_archive" \
    0eb4b4b9420a0f51db142ba3f9c64b333f826532dc0f48c6410ae51f4799b664
fetch "https://downloads.xiph.org/releases/vorbis/$vorbis_archive" "$vorbis_archive" \
    0e982409a9c3fc82ee06e08205b1355e5c6aa4c36bca58146ef399621b0ce5ab

sdl="$deps/sdl2-unpack/SDL2-2.30.11/x86_64-w64-mingw32"
audio="$deps/ogg-1.3.5-vorbis-1.3.7-install"
ogg="$audio"
vorbis="$audio"
rm -rf -- "$deps/sdl2-unpack" "$audio" "$deps/libogg-1.3.5" "$deps/libvorbis-1.3.7" \
    "$deps/ogg-1.3.5-build" "$deps/vorbis-1.3.7-build"
mkdir -p "$deps/sdl2-unpack"
tar -xzf "$deps/$sdl_archive" -C "$deps/sdl2-unpack"
tar -xzf "$deps/$ogg_archive" -C "$deps"
tar -xzf "$deps/$vorbis_archive" -C "$deps"

configure -S "$deps/libogg-1.3.5" -B "$deps/ogg-1.3.5-build" \
    -DCMAKE_INSTALL_PREFIX="$ogg" -DCMAKE_INSTALL_LIBDIR=lib \
    -DBUILD_SHARED_LIBS=OFF -DBUILD_TESTING=OFF -DCMAKE_POLICY_VERSION_MINIMUM=3.5
cmake --build "$deps/ogg-1.3.5-build" --parallel
cmake --install "$deps/ogg-1.3.5-build"

configure -S "$deps/libvorbis-1.3.7" -B "$deps/vorbis-1.3.7-build" \
    -DCMAKE_INSTALL_PREFIX="$vorbis" -DCMAKE_INSTALL_LIBDIR=lib \
    -DBUILD_SHARED_LIBS=OFF -DBUILD_TESTING=OFF -DCMAKE_POLICY_VERSION_MINIMUM=3.5 \
    -DOGG_INCLUDE_DIR="$ogg/include" -DOGG_LIBRARY="$ogg/lib/libogg.a"
cmake --build "$deps/vorbis-1.3.7-build" --parallel
cmake --install "$deps/vorbis-1.3.7-build"

build="$work/realmrun-build"
configure -S . -B "$build" -DSDL2_DIR="$sdl/lib/cmake/SDL2" \
    -DCMAKE_EXE_LINKER_FLAGS=-static-libgcc \
    -DREALMRUN_VORBIS_INCLUDE_DIR="$vorbis/include" \
    -DREALMRUN_VORBIS_LIBRARIES="$vorbis/lib/libvorbisfile.a;$vorbis/lib/libvorbis.a;$ogg/lib/libogg.a"
cmake --build "$build" --target realmrun --parallel

name="warlords3-native-port-${ver}-win64"
stage="$work/$name"
mkdir -p "$stage/docs"
cp "$build/realmrun.exe" "$sdl/bin/SDL2.dll" "$stage/"
"$cc" -O2 -Wall -Wextra -Werror -mwindows -static-libgcc \
    packaging/windows/warlords3_launcher.c -o "$stage/warlords3-launcher.exe" \
    -lole32 -lshell32 -lshlwapi
"$strip" "$stage/realmrun.exe" "$stage/warlords3-launcher.exe"

for binary in "$stage/realmrun.exe" "$stage/warlords3-launcher.exe" "$stage/SDL2.dll"; do
    "$objdump" -p "$binary" > "$work/imports.txt"
    awk -v binary="$binary" '
        /DLL Name:/ {
            dll = tolower($NF)
            if (dll ~ /^(libgcc_s_seh-1|libstdc\+\+-6|libwinpthread-1)\.dll$/ ||
                dll !~ /^(advapi32|bcrypt|cfgmgr32|combase|comctl32|comdlg32|dinput8|dwmapi|gdi32|hid|imm32|kernel32|kernelbase|msvcrt|ntdll|ole32|oleaut32|opengl32|powrprof|psapi|rpcrt4|sdl2|setupapi|shell32|shlwapi|ucrtbase|user32|uxtheme|version|winmm|ws2_32|api-ms-win-[a-z0-9-]+|ext-ms-win-[a-z0-9-]+)\.dll$/) {
                print binary ": unexpected DLL import " $NF
                failed = 1
            }
        }
        END { exit failed }
    ' "$work/imports.txt" >&2
done

cp LICENSE LICENSE-docs README.md THIRD-PARTY-NOTICES.txt "$stage/"
cp docs/CREDITS.md "$stage/docs/"
# Bundled innoextract (zlib licence, see THIRD-PARTY-NOTICES.txt): offline GOG installer extraction.
cp stage/innoextract/win64/innoextract.exe "$stage/"
for art in Elves Giants; do
    file="${art}_Campaign.pcx"
    if [ -f "stage/campaign_art/$file" ]; then
        mkdir -p "$stage/share/campaign_art"
        cp "stage/campaign_art/$file" "$stage/share/campaign_art/"
    fi
done
cat > "$stage/README-WINDOWS.txt" <<'EOF'
Realmrun for 64-bit Windows

Install Warlords III: Darklords Rising from your own copy.
Open warlords3-launcher.exe and select your game folder if prompted.
For the portable ZIP, extract the entire archive before opening the launcher.

Offline GOG setup: if you only have the GOG installer (setup_warlords_iii_*.exe),
keep it in your Downloads folder or pick its folder in the launcher - the bundled
innoextract.exe unpacks the game data for you, no internet needed.

Display filter (default: CRT scanlines, like our JA2 port):
  Shift+F11 cycles Linear Smooth / Sharp Pixel / Integer 2x / CRT Scanlines /
  Curved CRT / xBR Smooth
  Ctrl+Shift+F11 cycles backwards; F11 or Alt+Enter toggles fullscreen
  Gamepad: hold Back (Select) and press RB / LB
  The choice is also in the in-game Options menu (F10) and saved automatically.

Shift+F12 (gamepad Back + X) toggles widescreen side panels. Unit info is
on the left and the protocol log is on the right. Panels auto-hide at 4:3.

Public source repository (GPL-3.0-or-later)
https://github.com/kolim4801/realmrun-warlords3
EOF

cat > "$work/setup.nsi" <<'NSIS'
Unicode true
Name "Warlords III Native Port ${RR_VERSION}"
OutFile "${RR_INSTALLER}"
InstallDir "$LOCALAPPDATA\Programs\Warlords3-realmrun"
InstallDirRegKey HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\Warlords3-realmrun" "InstallLocation"
RequestExecutionLevel user

Page directory
Page instfiles
UninstPage uninstConfirm
UninstPage instfiles

!define UNINSTALL_KEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\Warlords3-realmrun"

Var InstallerLock
Var StageDir

!macro AcquireInstallerLock
    System::Call 'kernel32::CreateMutexW(p 0, i 0, w "Local\realmrun_installer_lock") p .r0 ?e'
    Pop $1
    StrCmp $0 0 lock_failed
    StrCpy $InstallerLock $0
    StrCmp $1 183 0 lock_acquired
    !insertmacro ReleaseInstallerLock
    MessageBox MB_OK|MB_ICONEXCLAMATION "Another realmrun installer or uninstaller is already running." /SD IDOK
    Abort
lock_failed:
    Abort "Could not acquire the realmrun installer lock."
lock_acquired:
!macroend

!macro ReleaseInstallerLock
    System::Call 'kernel32::CloseHandle(p $InstallerLock)'
!macroend

!macro AbortInstall MESSAGE
    !insertmacro ReleaseInstallerLock
    Abort "${MESSAGE}"
!macroend

Function .onVerifyInstDir
    Call VerifyInstallDirectory
    IfErrors 0 +2
    Abort
FunctionEnd

Function VerifyInstallDirectory
    IfFileExists "$INSTDIR\.realmrun-install-v1" done
    ClearErrors
    FindFirst $0 $1 "$INSTDIR\*"
    IfErrors done
scan:
    StrCmp $1 "." next
    StrCmp $1 ".." next
    FindClose $0
    SetErrors
    Return
next:
    FindNext $0 $1
    IfErrors empty scan
empty:
    FindClose $0
done:
    ClearErrors
FunctionEnd

!macro RemovePayload
    Delete "$INSTDIR\LICENSE"
    Delete "$INSTDIR\LICENSE-docs"
    Delete "$INSTDIR\README.md"
    Delete "$INSTDIR\README-WINDOWS.txt"
    Delete "$INSTDIR\innoextract.exe"
    Delete "$INSTDIR\THIRD-PARTY-NOTICES.txt"
    Delete "$INSTDIR\docs\CREDITS.md"
    RMDir "$INSTDIR\docs"
    Delete "$INSTDIR\share\campaign_art\Elves_Campaign.pcx"
    Delete "$INSTDIR\share\campaign_art\Giants_Campaign.pcx"
    RMDir "$INSTDIR\share\campaign_art"
    RMDir "$INSTDIR\share"
    RMDir /r "$INSTDIR\assets"
!macroend

!macro MovePayloadFile PATH
    IfFileExists "$INSTDIR\${PATH}" 0 +3
    System::Call 'kernel32::MoveFileExW(w "$INSTDIR\${PATH}", w "$INSTDIR\.rr-bak\${PATH}", i 0) i.r0'
    StrCmp $0 0 promotion_failed
    Push "${PATH}"
    System::Call 'kernel32::MoveFileExW(w "$StageDir\${PATH}", w "$INSTDIR\${PATH}", i 0) i.r0'
    StrCmp $0 0 promotion_failed
!macroend

!macro MovePayloadDirectory PATH
    IfFileExists "$INSTDIR\${PATH}\." 0 +3
    System::Call 'kernel32::MoveFileExW(w "$INSTDIR\${PATH}", w "$INSTDIR\.rr-bak\${PATH}", i 0) i.r0'
    StrCmp $0 0 promotion_failed
    Push "${PATH}"
    IfFileExists "$StageDir\${PATH}\." 0 +3
    System::Call 'kernel32::MoveFileExW(w "$StageDir\${PATH}", w "$INSTDIR\${PATH}", i 0) i.r0'
    StrCmp $0 0 promotion_failed
!macroend

Section "Install"
    !insertmacro AcquireInstallerLock
    SetShellVarContext current
    IfFileExists "$INSTDIR\.rr-bak" backup_exists
    IfFileExists "$INSTDIR\.rr-bak\." backup_exists
    IfFileExists "$INSTDIR\.rr-stage" stage_exists
    IfFileExists "$INSTDIR\.rr-stage\." stage_exists
    Call VerifyInstallDirectory
    IfErrors invalid_install_directory
    System::Call 'kernel32::GetCurrentProcessId() i.r0'
    StrCpy $StageDir "$INSTDIR\.rr-stage-$0"
    ClearErrors
    CreateDirectory "$INSTDIR"
    IfErrors stage_exists
    System::Call 'kernel32::CreateDirectoryW(w "$StageDir", p 0) i.r0'
    StrCmp $0 0 stage_exists
    SetOverwrite try
    ClearErrors
    SetOutPath "$StageDir"
    IfErrors extraction_failed
    File /r "${RR_STAGE}/*"
    IfErrors extraction_failed

    SetOutPath "$INSTDIR"
    ClearErrors
    FileOpen $0 "$StageDir\.realmrun-install-v1" w
    IfErrors marker_failed
    FileClose $0
    WriteUninstaller "$StageDir\Uninstall.exe"
    IfErrors uninstaller_failed

    System::Call 'kernel32::CreateDirectoryW(w "$INSTDIR\.rr-bak", p 0) i.r0'
    StrCmp $0 0 backup_create_failed
    Push ""
    ClearErrors
    CreateDirectory "$INSTDIR\.rr-bak\docs"
    CreateDirectory "$INSTDIR\.rr-bak\share"
    CreateDirectory "$INSTDIR\docs"
    IfErrors promotion_failed
    !insertmacro MovePayloadFile "realmrun.exe"
    !insertmacro MovePayloadFile "warlords3-launcher.exe"
    !insertmacro MovePayloadFile "SDL2.dll"
    !insertmacro MovePayloadFile "LICENSE"
    !insertmacro MovePayloadFile "LICENSE-docs"
    !insertmacro MovePayloadFile "README.md"
    !insertmacro MovePayloadFile "README-WINDOWS.txt"
    !insertmacro MovePayloadFile "innoextract.exe"
    !insertmacro MovePayloadFile "THIRD-PARTY-NOTICES.txt"
    !insertmacro MovePayloadFile "docs\CREDITS.md"
    IfFileExists "$StageDir\share\campaign_art\." 0 campaign_art
    CreateDirectory "$INSTDIR\share\campaign_art"
    IfErrors promotion_failed
campaign_art:
    !insertmacro MovePayloadDirectory "share\campaign_art"
    !insertmacro MovePayloadDirectory "assets"
    !insertmacro MovePayloadFile "Uninstall.exe"
    !insertmacro MovePayloadFile ".realmrun-install-v1"
discard_journal:
    Pop $1
    StrCmp $1 "" +2
    Goto discard_journal
    RMDir /r "$INSTDIR\.rr-bak"
    RMDir /r "$StageDir"
    CreateDirectory "$SMPROGRAMS\Warlords3-realmrun"
    CreateShortcut "$SMPROGRAMS\Warlords3-realmrun\Warlords III (realmrun).lnk" "$INSTDIR\warlords3-launcher.exe"
    CreateShortcut "$DESKTOP\Warlords III (realmrun).lnk" "$INSTDIR\warlords3-launcher.exe"
    WriteRegStr HKCU "${UNINSTALL_KEY}" "DisplayName" "Warlords III Native Port"
    WriteRegStr HKCU "${UNINSTALL_KEY}" "DisplayVersion" "${RR_VERSION}"
    WriteRegStr HKCU "${UNINSTALL_KEY}" "DisplayIcon" "$INSTDIR\warlords3-launcher.exe"
    WriteRegStr HKCU "${UNINSTALL_KEY}" "InstallLocation" "$INSTDIR"
    WriteRegStr HKCU "${UNINSTALL_KEY}" "UninstallString" '"$INSTDIR\Uninstall.exe"'
    WriteRegDWORD HKCU "${UNINSTALL_KEY}" "NoModify" 1
    WriteRegDWORD HKCU "${UNINSTALL_KEY}" "NoRepair" 1
    Goto install_done
extraction_failed:
    SetOutPath "$INSTDIR"
    RMDir /r "$StageDir"
    !insertmacro AbortInstall "Could not extract the realmrun installation files."
marker_failed:
    RMDir /r "$StageDir"
    !insertmacro AbortInstall "Could not create the realmrun installation marker."
promotion_failed:
    StrCpy $2 0
rollback_next:
    Pop $1
    StrCmp $1 "" rollback_done
    StrCmp $1 "assets" rollback_directory
    StrCmp $1 "share\campaign_art" rollback_directory
    IfFileExists "$INSTDIR\.rr-bak\$1" restore_backup
    ; A file still in staging was never moved into the destination.
    IfFileExists "$StageDir\$1" rollback_next
    ClearErrors
    Delete "$INSTDIR\$1"
    IfErrors rollback_error rollback_next
rollback_directory:
    IfFileExists "$StageDir\$1\." restore_directory
    IfFileExists "$INSTDIR\$1\." 0 restore_directory
    System::Call 'kernel32::MoveFileExW(w "$INSTDIR\$1", w "$StageDir\$1", i 0) i.r0'
    StrCmp $0 0 rollback_error
restore_directory:
    IfFileExists "$INSTDIR\.rr-bak\$1\." 0 rollback_next
    System::Call 'kernel32::MoveFileExW(w "$INSTDIR\.rr-bak\$1", w "$INSTDIR\$1", i 0) i.r0'
    StrCmp $0 0 rollback_error rollback_next
restore_backup:
    System::Call 'kernel32::MoveFileExW(w "$INSTDIR\.rr-bak\$1", w "$INSTDIR\$1", i 1) i.r0'
    StrCmp $0 0 rollback_error rollback_next
rollback_error:
    StrCpy $2 1
    Goto rollback_next
rollback_done:
    RMDir /r "$StageDir"
    StrCmp $2 1 rollback_incomplete
    RMDir /r "$INSTDIR\.rr-bak"
    RMDir "$INSTDIR\docs"
    RMDir "$INSTDIR\share"
    !insertmacro AbortInstall "Could not move the staged realmrun installation files into place."
rollback_incomplete:
    !insertmacro AbortInstall "Could not fully restore the previous installation. Close Warlords III and recover the remaining files from $INSTDIR\.rr-bak."
backup_exists:
    !insertmacro AbortInstall "An installation backup already exists at $INSTDIR\.rr-bak."
backup_create_failed:
    RMDir /r "$StageDir"
    !insertmacro AbortInstall "Could not create the installation backup at $INSTDIR\.rr-bak."
stage_exists:
    !insertmacro AbortInstall "Could not reserve a staging directory in $INSTDIR."
invalid_install_directory:
    !insertmacro AbortInstall "Select an empty directory or an existing realmrun installation."
uninstaller_failed:
    RMDir /r "$StageDir"
    !insertmacro AbortInstall "Could not write the realmrun uninstaller."
install_done:
    !insertmacro ReleaseInstallerLock
SectionEnd

!macro CheckUninstallFile PATH
    IfFileExists "$INSTDIR\${PATH}" 0 +4
    System::Call 'kernel32::CreateFileW(w "$INSTDIR\${PATH}", i 0x40010000, i 0, p 0, i 3, i 0, p 0) p .r0'
    StrCmp $0 -1 uninstall_blocked
    System::Call 'kernel32::CloseHandle(p r0)'
!macroend

Section "Uninstall"
    !insertmacro AcquireInstallerLock
    SetShellVarContext current
    !insertmacro CheckUninstallFile "realmrun.exe"
    !insertmacro CheckUninstallFile "warlords3-launcher.exe"
    !insertmacro CheckUninstallFile "SDL2.dll"
    ClearErrors
    IfFileExists "$INSTDIR\realmrun.exe" 0 +2
    Delete "$INSTDIR\realmrun.exe"
    IfFileExists "$INSTDIR\warlords3-launcher.exe" 0 +2
    Delete "$INSTDIR\warlords3-launcher.exe"
    IfFileExists "$INSTDIR\SDL2.dll" 0 +2
    Delete "$INSTDIR\SDL2.dll"
    IfErrors uninstall_blocked
    IfFileExists "$INSTDIR\Uninstall.exe" 0 +2
    Delete "$INSTDIR\Uninstall.exe"
    IfErrors uninstall_blocked
    Delete "$SMPROGRAMS\Warlords3-realmrun\Warlords III (realmrun).lnk"
    RMDir "$SMPROGRAMS\Warlords3-realmrun"
    Delete "$DESKTOP\Warlords III (realmrun).lnk"
    !insertmacro RemovePayload
    Delete "$INSTDIR\.realmrun-install-v1"
    RMDir "$INSTDIR"
    DeleteRegKey HKCU "${UNINSTALL_KEY}"
    Goto uninstall_done
uninstall_blocked:
    MessageBox MB_OK|MB_ICONEXCLAMATION "Please close Warlords III before uninstalling." /SD IDOK
    !insertmacro ReleaseInstallerLock
    Abort
uninstall_done:
    !insertmacro ReleaseInstallerLock
SectionEnd
NSIS

(cd "$work" && zip -qr "$name.zip" "$name")
makensis -V2 "-DRR_VERSION=$ver" "-DRR_STAGE=$stage" \
    "-DRR_INSTALLER=$work/$name-setup.exe" "$work/setup.nsi"
mkdir -p "$out"
mv "$work/$name.zip" "$work/$name-setup.exe" "$out/"
printf '%s\n' "$out/$name.zip" "$out/$name-setup.exe"
