# SPDX-License-Identifier: GPL-3.0-or-later
cmake_minimum_required(VERSION 3.16)
project(realmrun C)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

option(REALMRUN_SANITIZE "Build with ASan/UBSan" OFF)

# Headers only: never import a pkg-config link target or link a libav library.
# Cross builds deliberately use the stub rather than host headers/libraries.
option(REALMRUN_HAVE_LIBAV_HEADERS "Enable optional runtime libav backend when headers exist" ON)
set(REALMRUN_LIBAV_INCLUDE_DIR "" CACHE PATH "Directory containing libavformat, libavcodec and libavutil headers")
set(REALMRUN_MOVIE_LIBAV OFF)
if(REALMRUN_HAVE_LIBAV_HEADERS AND NOT WIN32 AND NOT CMAKE_CROSSCOMPILING)
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND AND NOT REALMRUN_LIBAV_INCLUDE_DIR)
        pkg_check_modules(MOVIE_LIBAV QUIET libavformat libavcodec libavutil)
    endif()
    if(REALMRUN_LIBAV_INCLUDE_DIR)
        set(REALMRUN_LIBAV_HEADER_PATH ${REALMRUN_LIBAV_INCLUDE_DIR})
    else()
        find_path(REALMRUN_LIBAV_HEADER_PATH libavformat/avformat.h
            HINTS ${MOVIE_LIBAV_INCLUDE_DIRS})
    endif()
    if(REALMRUN_LIBAV_HEADER_PATH)
        include(CheckCSourceCompiles)
        set(CMAKE_REQUIRED_INCLUDES ${REALMRUN_LIBAV_HEADER_PATH} ${MOVIE_LIBAV_INCLUDE_DIRS})
        check_c_source_compiles("#include <libavformat/avformat.h>
            #include <libavcodec/avcodec.h>
            #include <libavutil/version.h>
            int main(void) { AVChannelLayout layout = {0}; return layout.nb_channels; }"
            REALMRUN_LIBAV_HEADERS_WORK)
        unset(CMAKE_REQUIRED_INCLUDES)
        if(REALMRUN_LIBAV_HEADERS_WORK)
            set(REALMRUN_MOVIE_LIBAV ON)
        endif()
    endif()
endif()
if(WIN32 AND REALMRUN_LIBAV_INCLUDE_DIR)
    message(WARNING "REALMRUN_LIBAV_INCLUDE_DIR is ignored on Win32 because the runtime libav backend is unavailable")
endif()
if(WIN32 AND REALMRUN_HAVE_LIBAV_HEADERS)
    message(STATUS "Movie runtime libav backend: OFF (Win32 runtime dlopen backend not implemented; using stub)")
else()
    message(STATUS "Movie runtime libav backend: ${REALMRUN_MOVIE_LIBAV} (no libav link dependency)")
endif()

# Optional Cortex-A35 tuning for the D-019 reference board (Khadas VIM1S).
# OFF by default so the generic aarch64 (and every other) build stays portable;
# only turn on when building specifically for an A35-class SoC. Applied to all
# realmrun targets via realmrun_apply_tune() below.
option(REALMRUN_TUNE_A35 "Tune for ARM Cortex-A35 (-mcpu=cortex-a35)" OFF)
option(REALMRUN_MTUNE_A35 "Schedule portable ARM64 builds for Cortex-A35 (-mtune=cortex-a35)" OFF)
option(REALMRUN_LTO "Enable link-time optimization in Release builds" ON)

if(REALMRUN_LTO AND NOT REALMRUN_SANITIZE)
    include(CheckIPOSupported)
    check_ipo_supported(RESULT REALMRUN_IPO_OK OUTPUT REALMRUN_IPO_ERR LANGUAGES C)
    if(REALMRUN_IPO_OK)
        message(STATUS "Release LTO: supported")
    else()
        message(STATUS "Release LTO: unavailable (${REALMRUN_IPO_ERR})")
    endif()
endif()

include(CheckCCompilerFlag)
set(_rr_tune_flag "")
if(REALMRUN_TUNE_A35 AND REALMRUN_MTUNE_A35)
    message(FATAL_ERROR "REALMRUN_TUNE_A35 and REALMRUN_MTUNE_A35 are mutually exclusive; set at most one to ON")
endif()
if(REALMRUN_TUNE_A35)
    check_c_compiler_flag("-mcpu=cortex-a35" REALMRUN_HAVE_MCPU_A35)
    if(NOT REALMRUN_HAVE_MCPU_A35)
        message(FATAL_ERROR "REALMRUN_TUNE_A35=ON requested, but C compiler ${CMAKE_C_COMPILER} rejected -mcpu=cortex-a35")
    endif()
    set(_rr_tune_flag "-mcpu=cortex-a35")
elseif(REALMRUN_MTUNE_A35)
    check_c_compiler_flag("-mtune=cortex-a35" REALMRUN_HAVE_MTUNE_A35)
    if(NOT REALMRUN_HAVE_MTUNE_A35)
        message(FATAL_ERROR "REALMRUN_MTUNE_A35=ON requested, but C compiler ${CMAKE_C_COMPILER} rejected -mtune=cortex-a35")
    endif()
    set(_rr_tune_flag "-mtune=cortex-a35")
endif()

# Applies -mcpu=cortex-a35 (REALMRUN_TUNE_A35) or -mtune=cortex-a35 (REALMRUN_MTUNE_A35)
# to `target` when explicitly requested and accepted by the configured C compiler.
function(realmrun_apply_tune target)
    if(_rr_tune_flag)
        target_compile_options(${target} PRIVATE
            $<$<COMPILE_LANGUAGE:C>:${_rr_tune_flag}>)
    endif()
    if(REALMRUN_LTO AND NOT REALMRUN_SANITIZE AND REALMRUN_IPO_OK)
        set_property(TARGET ${target} PROPERTY INTERPROCEDURAL_OPTIMIZATION_RELEASE TRUE)
    endif()
endfunction()

# Applies the REALMRUN_SANITIZE flags to `target` directly. realmrun_core's
# own PUBLIC flags only reach targets that link it - src/main.c (the
# `realmrun` exe) does not, so every shipped binary must opt in explicitly.
function(realmrun_apply_sanitize target)
    if(REALMRUN_SANITIZE)
        target_compile_options(${target} PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer -g)
        target_link_options(${target} PRIVATE -fsanitize=address,undefined)
        add_test(NAME sanitize_${target}
                 COMMAND ${CMAKE_COMMAND} "-DBIN=$<TARGET_FILE:${target}>"
                         -P "${CMAKE_SOURCE_DIR}/cmake/check_sanitized.cmake")
    endif()
endfunction()

enable_testing()

# SDL2 is optional: the core library, its tests and the headless CLIs
# build without it.
find_package(SDL2)
set(REALMRUN_BUILD_SDL_APPS OFF)
if(SDL2_FOUND AND (NOT WIN32 OR TARGET SDL2::SDL2main))
    set(REALMRUN_BUILD_SDL_APPS ON)
elseif(SDL2_FOUND)
    message(STATUS "SDL2::SDL2main not found on Windows: skipping SDL executables (non-SDL targets still build)")
else()
    message(STATUS "SDL2 not found: skipping SDL executables")
endif()

# SDL2_ttf is OPTIONAL and independent of SDL2: the T-M3-04a font layer's
# TrueType backend (src/platform/font_sdl_ttf.*) is built only when it is found
# (the Linux CI box has none, the owner's Mac does). The pure-C fixed-cell
# fallback (src/ui/font.c) covers CI / headless and every automated test, so a
# missing SDL2_ttf never fails the build. Detected via pkg-config (the SDL2
# ecosystem ships an SDL2_ttf.pc); skipped when cross-compiling.
option(REALMRUN_ENABLE_SDL2_TTF "Enable optional SDL2_ttf backend" ON)
set(REALMRUN_HAVE_SDL2_TTF OFF)
if(REALMRUN_ENABLE_SDL2_TTF AND SDL2_FOUND AND NOT CMAKE_CROSSCOMPILING)
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(SDL2_TTF QUIET IMPORTED_TARGET SDL2_ttf)
        if(SDL2_TTF_FOUND)
            set(REALMRUN_HAVE_SDL2_TTF ON)
        endif()
    endif()
endif()
if(REALMRUN_HAVE_SDL2_TTF)
    message(STATUS "SDL2_ttf ${SDL2_TTF_VERSION} found: TrueType font backend enabled")
elseif(NOT REALMRUN_ENABLE_SDL2_TTF)
    message(STATUS "SDL2_ttf disabled by REALMRUN_ENABLE_SDL2_TTF")
else()
    message(STATUS "SDL2_ttf not found: TrueType font backend disabled (fixed-cell fallback only)")
endif()

# OGG music decode (T-M2-04) is OPTIONAL: the system libvorbisfile is linked
# dynamically when present (DECISIONS D-020 proposed), otherwise src/core/music.c
# compiles to graceful stubs - music is disabled and skipped, sfx still work.
# Cross builds can supply target Vorbis headers and libraries explicitly.
# VORBISENC (encoder) is only needed to build a synthetic OGG in tests/test_music.c.
set(REALMRUN_VORBIS_INCLUDE_DIR "" CACHE PATH "Target Vorbis include directory")
set(REALMRUN_VORBIS_LIBRARIES "" CACHE STRING "Target Vorbis libraries in link order")
set(REALMRUN_VORBIS_EXPLICIT OFF)
if(REALMRUN_VORBIS_INCLUDE_DIR AND REALMRUN_VORBIS_LIBRARIES)
    set(REALMRUN_VORBIS_EXPLICIT ON)
elseif(REALMRUN_VORBIS_INCLUDE_DIR OR REALMRUN_VORBIS_LIBRARIES)
    message(FATAL_ERROR "Both REALMRUN_VORBIS_INCLUDE_DIR and REALMRUN_VORBIS_LIBRARIES must be set together")
endif()
if(NOT REALMRUN_VORBIS_EXPLICIT AND NOT CMAKE_CROSSCOMPILING)
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(VORBISFILE IMPORTED_TARGET vorbisfile)
        pkg_check_modules(VORBISENC IMPORTED_TARGET vorbisenc vorbis ogg)
    endif()
else()
    # Mask any encoder discovery cached by an earlier native configure.
    set(VORBISENC_FOUND FALSE)
endif()
if(REALMRUN_VORBIS_EXPLICIT)
    message(STATUS "Using explicit target Vorbis libraries: OGG music enabled")
elseif(TARGET PkgConfig::VORBISFILE)
    message(STATUS "libvorbisfile ${VORBISFILE_VERSION} found: OGG music enabled")
else()
    message(STATUS "libvorbisfile not found: OGG music disabled (sfx still work)")
endif()

add_subdirectory(src/core)
add_subdirectory(src/ui)
add_subdirectory(tools)
add_subdirectory(tests)

if(REALMRUN_BUILD_SDL_APPS)
    # Optional SDL2 glue: controller (T-M2-03) + audio device (T-M2-04) +
    # probe (T-M2-06) SDL halves, the only code that touches SDL. Pure-C11
    # src/core builds and tests without it; this only builds with SDL2.
    add_library(realmrun_platform_sdl STATIC
        src/platform/sdl_controller.c
        src/platform/sdl_mapper.c
        src/platform/sdl_audio.c
        src/platform/probe_sdl.c)
    target_link_libraries(realmrun_platform_sdl PUBLIC realmrun_core SDL2::SDL2)
    target_include_directories(realmrun_platform_sdl PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_compile_options(realmrun_platform_sdl PRIVATE -Wall -Wextra -Werror)
    realmrun_apply_sanitize(realmrun_platform_sdl)
    realmrun_apply_tune(realmrun_platform_sdl)

    add_subdirectory(src/platform)
    add_executable(realmrun src/main.c)
    if(WIN32)
        target_link_libraries(realmrun PRIVATE SDL2::SDL2main)
    endif()
    target_link_libraries(realmrun PRIVATE realmrun_platform realmrun_platform_sdl realmrun_ui SDL2::SDL2)
    target_compile_options(realmrun PRIVATE -Wall -Wextra)
    realmrun_apply_sanitize(realmrun)
    realmrun_apply_tune(realmrun)
    add_test(NAME version COMMAND realmrun --version)

    # Headless SDL audio-device test (audit item P0-WIRE-SFX): drives the
    # play_sfx/play_music/hidden-pause paths of src/platform/sdl_audio.c on
    # the dummy audio driver - no sound hardware needed. Skips (ctest SKIP
    # return code 77) when even the dummy driver cannot open a device.
    add_executable(test_sdl_audio_dummy tests/test_sdl_audio_dummy.c)
    target_link_libraries(test_sdl_audio_dummy PRIVATE realmrun_platform_sdl SDL2::SDL2)
    target_compile_options(test_sdl_audio_dummy PRIVATE -Wall -Wextra)
    realmrun_apply_sanitize(test_sdl_audio_dummy)
    realmrun_apply_tune(test_sdl_audio_dummy)
    add_test(NAME sdl_audio_dummy COMMAND test_sdl_audio_dummy)
    set_tests_properties(sdl_audio_dummy PROPERTIES
        SKIP_RETURN_CODE 77
        ENVIRONMENT "SDL_AUDIODRIVER=dummy;SDL_VIDEODRIVER=dummy")

    # P2-CAMPAIGN-GUI-LOOP-TEST: headless GUI-loop regression. Drives the REAL
    # realmrun_sdl_loop_run in-process on the SDL dummy video + software
    # renderer: setup screen -> forced GOLD endgame win -> endgame ack ->
    # in-process next-episode reopen (phase-observer-keyed scripted events
    # pushed from a helper thread), plus the endgame-quit abort walk and the
    # cutscene-quit abort walk (P2-CUTSCENE-QUIT-SEAM: injected synthetic
    # movie backend + dummy audio device play a real INTRO.SMK cutscene).
    # Skips (77) when the SDL event subsystem cannot start.
    add_executable(test_campaign_gui_loop tests/test_campaign_gui_loop.c)
    target_link_libraries(test_campaign_gui_loop PRIVATE
        realmrun_platform realmrun_platform_sdl realmrun_ui SDL2::SDL2)
    target_compile_options(test_campaign_gui_loop PRIVATE -Wall -Wextra)
    realmrun_apply_sanitize(test_campaign_gui_loop)
    realmrun_apply_tune(test_campaign_gui_loop)
    find_package(Threads REQUIRED)
    target_link_libraries(test_campaign_gui_loop PRIVATE Threads::Threads)
    add_test(NAME campaign_gui_loop COMMAND test_campaign_gui_loop)
    set_tests_properties(campaign_gui_loop PROPERTIES
        SKIP_RETURN_CODE 77
        TIMEOUT 180
        ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_RENDER_DRIVER=software;SDL_AUDIODRIVER=dummy")

    # Virtual-controller test harness (T-M2-10, COUCH-COOP-PLAN §8): drives SDL
    # virtual game controllers through the controller glue into the seat manager.
    # Needs SDL_JoystickAttachVirtualEx (SDL >= 2.24); when the installed SDL2 is
    # older the target is not built and the suite is considered skipped. Even when
    # built, the test returns 77 (ctest SKIP) if the virtual driver is unavailable
    # at runtime. Headless: dummy video/audio, no window.
    if(NOT SDL2_VERSION VERSION_LESS "2.24.0")
        add_executable(test_vpad tests/test_vpad.c tests/vpad_harness.c)
        target_link_libraries(test_vpad PRIVATE realmrun_platform_sdl SDL2::SDL2)
        target_include_directories(test_vpad PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
        target_compile_options(test_vpad PRIVATE -Wall -Wextra)
        realmrun_apply_sanitize(test_vpad)
        realmrun_apply_tune(test_vpad)
        add_test(NAME vpad COMMAND test_vpad)
        set_tests_properties(vpad PROPERTIES
            LABELS vpad
            SKIP_RETURN_CODE 77
            ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_AUDIODRIVER=dummy")
    else()
        message(STATUS "SDL2 ${SDL2_VERSION} < 2.24: vpad harness (T-M2-10) not built")
    endif()
endif()

if(MINGW)
    foreach(target IN ITEMS realmrun realmrun-view realmrun-mapview)
        if(TARGET ${target})
            target_link_options(${target} PRIVATE -static-libgcc)
        endif()
    endforeach()
endif()

# --- Release packaging install rules (T-M7-03) ------------------------------
# Additive, used by tools/package.sh via `cmake --install`. Installs ONLY our
# own binaries and licence/credit/notice text — NEVER game data, manifests with
# private paths, assets or original files (LEGAL.md §2/§5). SDL executables
# are installed when enabled for this build.
# tools/package.sh keeps a matching allowlist and fails the pack if anything
# outside it — or any LEGAL §5 forbidden marker — appears in the archive.
include(GNUInstallDirs)

# Always-built command-line tools (tools/CMakeLists.txt).
install(TARGETS
        realmrun-manifest-check
        realmrun-records
        realmrun-rules
        realmrun-combat
        realmrun-res
        realmrun-ui
        realmrun-scn
        realmrun-campaign
        realmrun-probe
        realmrun-mapview
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

if(REALMRUN_BUILD_SDL_APPS)
    install(TARGETS realmrun realmrun-view
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

# Licence, credit and third-party notices shipped at the archive root (LEGAL §2).
install(FILES
        ${CMAKE_SOURCE_DIR}/LICENSE
        ${CMAKE_SOURCE_DIR}/LICENSE-docs
        ${CMAKE_SOURCE_DIR}/README.md
        ${CMAKE_SOURCE_DIR}/THIRD-PARTY-NOTICES.txt
        ${CMAKE_SOURCE_DIR}/docs/CREDITS.md
    DESTINATION .)
