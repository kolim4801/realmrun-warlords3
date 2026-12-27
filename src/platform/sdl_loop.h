/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_SDL_LOOP_H
#define REALMRUN_SDL_LOOP_H

/* SDL2 front-end for the event-driven render loop (docs/MASTER-PLAN.md T-M2-01
 * part B, docs/DECISIONS.md D-016/D-019). This is the ONLY layer that touches
 * SDL; the policy lives in src/core/redraw.* and src/core/viewport.* (pure C,
 * no SDL). Built only when find_package(SDL2) succeeds (see CMakeLists.txt).
 *
 * The loop:
 *   - forces SDL_HINT_RENDER_DRIVER=opengles2 first (Mali-G31 is GLES 2/3 only,
 *     D-019), with the software renderer as the automatic fallback; an explicit
 *     SDL_RENDER_DRIVER in the environment overrides that (operator knob);
 *   - keeps one 640x480 8bpp indexed framebuffer + 256-entry palette, uploaded
 *     to a single streaming RGBA texture, converting + uploading only the dirty
 *     rects (whole frame on a palette change);
 *   - blocks in SDL_WaitEventTimeout driven by realmrun_redraw_wait_timeout_ms,
 *     presents at most once per wake, never while hidden/minimised;
 *   - shows the mouse as a hardware cursor (moves at input rate, no redraw). */

#include <stdint.h>

#include "../core/codepatch.h"  /* realmrun_codepatch (pure core, no SDL) */
#include "../core/movie.h"      /* realmrun_movie_backend (cutscene test seam) */
#include "../core/mapper.h"     /* REALMRUN_MAP_PATH_MAX */
#include "../core/options.h"    /* realmrun_options (pure core, no SDL) */
#include "../core/viewport.h"   /* realmrun_fit_mode (pure core, no SDL) */

#define REALMRUN_SDL_INPUT_CONTROLLER (1u << 0)
#define REALMRUN_SDL_INPUT_TOUCH      (1u << 1)
#define REALMRUN_SDL_INPUT_MOUSE      (1u << 2)
#define REALMRUN_SDL_INPUT_KEYBOARD   (1u << 3)
#define REALMRUN_SDL_INPUT_PEN        (1u << 4)
#define REALMRUN_SDL_INPUT_JOYSTICK   (1u << 5)

/* Optional playable-session hook (T-M6-05a). NULL (the default) keeps the
 * byte-unchanged scaffold below; non-NULL makes the loop render this session's
 * map (via the SDL-free src/core/frontend_session glue) and treat the end-turn
 * key/button + scroll/zoom as gameplay input. Forward-declared so the pure-C
 * glue header is only pulled in by the .c that drives it. */
struct realmrun_frontend_session;

typedef struct {
    int stats;             /* print the redraw counters at exit (--stats) */
    int fullscreen;
    int window_w, window_h; /* initial window size; 0 => a default multiple */
    /* Launch-preset driven (T-M7-02b, via src/core/preset_apply.h). All fields
     * zero-initialise to the pre-preset behaviour: 0 logical size => the 640x480
     * default (D-008), fit 0 => REALMRUN_FIT_NEAREST (D-010). pause_when_hidden
     * must be set explicitly (1 = the default D-016 pause); src/main.c fills
     * these from the effective realmrun_frontend_config. */
    int logical_w, logical_h; /* game framebuffer size; <=0 => 640x480 */
    realmrun_fit_mode fit;     /* launch scaling override when non-default */
    int pause_when_hidden;     /* 1 = no redraw while the window is hidden (D-016) */
    realmrun_codepatch codepatch; /* W3CP config when have_codepatch != 0 (12-wire3a) */
    int have_codepatch;        /* 1 when populated by realmrun_sdl_opts_from_preset */
    int      have_preset;           /* 1 when populated by realmrun_sdl_opts_from_preset */
    int      preset_music;          /* 1 = music on, 0 = music off (when have_preset) */
    uint32_t preset_input_mask;     /* REALMRUN_SDL_INPUT_* bitmask; 0 = all inputs enabled */
    char     preset_data[256];      /* preset data= path */
    char     preset_overlay[256];   /* preset overlay= path */
    char     preset_rules[64];      /* preset rules= file name */
    char     preset_campaigns[64];  /* preset campaigns= filter/selection */
    char     preset_controller[REALMRUN_MAP_PATH_MAX]; /* preset controller= layout id */

    /* Optional playable session (T-M6-05a). NULL => the scaffold placeholder
     * frame; non-NULL => the loop renders this session's map and handles the
     * end-turn / scroll / zoom input. The session is borrowed and must outlive
     * the call (src/main.c opens it, runs the loop, then saves/closes it). */
    struct realmrun_frontend_session *session;
    const char *save_path;     /* optional: quick-save target on F5 (T-M6-05b) */

    /* Interactive new-game setup phase (T-M4-06 slice 2 wiring): when session
     * is NULL and setup_scenario_dir is set, the loop FIRST runs the D-018
     * setup screen (src/ui/setup_screen.c over SIDES.DAT-prefilled seats with
     * live controller hotplug) and, on Start, opens the frontend session itself
     * (seats -> realmrun_newgame_setup_from_seats -> frontend open) and
     * continues into the normal gameplay loop. Backing out of the screen ends
     * the run cleanly (return 0, no session opened). The remaining fields are
     * the launch parameters for the started game; all zero-initialise. */
    const char *setup_scenario_dir;   /* required for the phase: scenario DIR */
    uint64_t    setup_seed;           /* game RNG seed (0 => 1, like realmrun-scn) */
    int32_t     setup_start_treasury; /* per-player starting gold (0 => 100) */
    int         setup_ai_difficulty;  /* AI difficulty 1..3 for AI sides (0 => default) */
    const char *setup_save_path;      /* optional save-on-quit target */
    /* Game-data attach for the setup-started game (T-M5-05 audit item 2):
     * forwarded into realmrun_frontend_opts (see frontend_session.h). */
    const char *setup_data_dir;
    const char *setup_overlay_dir;  /* optional mod overlay root for VFS */
    const char *setup_rules_name;

    /* Optional audio device (T-M2-04 runtime wiring): borrowed, opened and
     * closed by the caller (src/main.c). Non-NULL => the loop pauses the
     * device while the window is hidden and resumes it when shown (D-016:
     * no mixing and no music decode while hidden). NULL keeps the loop
     * byte-identical without audio. */
    struct realmrun_sdl_audio *audio;

    /* Optional Smacker movie played BEFORE everything else (T-M2-05 screen
     * integration, intro/briefing semantics): user-supplied file through a
     * VFS over its directory; any key / click / pad button skips; missing
     * file or absent/disabled libav decode only warns and the run continues
     * (graceful degrade, R9). Video only — movie audio is discarded (the
     * mixer music-slot bridge stays a (?) follow-up). Needs the 640x480
     * default logical size; skipped with a warning otherwise. */
    const char *movie_path;

    /* Loaded user options (volumes, speeds, combat mode, autosave, grid/arrows,
     * W3CP toggles). Zero-init-safe (have_game_options=0 uses defaults). */
    realmrun_options game_options;
    int              have_game_options;
    int              codepatch_cli_override;

    /* Network TCP/IP LAN & PBEM launch state (Phase 4). Zero-init-safe. */
    int              net_mode;       /* 0=none, 1=host, 2=client */
    const char      *net_host;       /* server host/IP when joining */
    uint16_t         net_port;       /* TCP port (0 => 7733 default) */
    const char      *pbem_load_path; /* --pbem-load FILE: restore .rrpbem */
    const char      *pbem_pass;      /* --pbem-pass PASS: optional password */
    const char      *pbem_out_path;  /* --pbem-out FILE: export on End Turn */

    /* Built-in clean-room Scenario / Map Editor (Phase 5). Zero-init-safe. */
    int              editor_mode;    /* non-zero: --editor launch into map editor */
    const char      *editor_dir;     /* optional initial scenario dir for --editor */
    realmrun_rotation rotation;      /* clockwise display rotation */
} realmrun_sdl_loop_opts;

/* Runs the scaffold loop until quit/Esc. Returns 0 on clean exit, non-zero on a
 * setup failure. No game content yet: it presents the (cleared) framebuffer and
 * exercises the real redraw/viewport/upload path. */
int realmrun_sdl_loop_run(const realmrun_sdl_loop_opts *opts);

/* Optional phase observer for the headless GUI-loop harness
 * (P2-CAMPAIGN-GUI-LOOP-TEST, tests/test_campaign_gui_loop.c). NULL (the
 * default) keeps the loop byte-identical; when set BEFORE
 * realmrun_sdl_loop_run, the loop thread reports every phase transition:
 *   "menu"    main menu phase entered (detail: NULL)
 *   "setup"   setup screen entered (detail: the scenario dir about to run)
 *   "session" gameplay loop of an opened session (detail: scenario dir)
 *   "endgame" endgame screen about to show (detail: NULL)
 *   "cutscene" between-episodes campaign cutscene about to play (detail: the
 *             resolved INTRO.SMK path)
 *   "reopen"  won episode reopen decided: next setup screen follows (detail:
 *             the next episode's scenario dir)
 * The callback runs on the loop thread and must not call back into the loop. */
typedef void (*realmrun_sdl_phase_observer)(void *user, const char *phase,
                                            const char *detail);
void realmrun_sdl_loop_set_phase_observer(realmrun_sdl_phase_observer fn,
                                          void *user);

/* P2-CUTSCENE-QUIT-SEAM: override the movie backend used by every cutscene
 * playback (sdl_movie_phase, i.e. --movie AND the campaign between-episodes
 * chain). NULL (the default) keeps the system libav backend — production
 * binaries never call this; the headless GUI-loop harness installs a synthetic
 * frame source so a quit during cutscene playback is scriptable without
 * decodable game data. Set BEFORE realmrun_sdl_loop_run. */
void realmrun_sdl_loop_set_movie_backend(const realmrun_movie_backend *backend,
                                         void *user);

#endif
