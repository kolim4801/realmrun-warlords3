/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_PRESET_APPLY_H
#define REALMRUN_PRESET_APPLY_H

#include "preset.h"     /* realmrun_preset, scaling enum, bounds, realmrun_input_set */
#include "viewport.h"   /* realmrun_fit_mode (pure core, no SDL) */

/* Preset -> SDL front-end config mapping (T-M7-02b), pure C11, no SDL, no heap.
 *
 * realmrun_preset_parse (preset.c) produces a validated preset; this module maps
 * it onto the plain, platform-ready struct the SDL front-end consumes, so the
 * mapping is unit-testable WITHOUT an SDL window and the platform side stays a
 * thin reader (src/platform/sdl_loop.c, src/main.c). It touches no SDL and
 * allocates nothing: the whole struct is fixed size with bounded, NUL-terminated
 * copies of the carried strings.
 *
 * The front-end acts on the first group (logical resolution D-008, scaling ->
 * viewport fit mode D-010, pause-when-hidden D-016). The second group holds the
 * keys the front-end cannot act on yet (the data/overlay mount, ruleset,
 * campaigns, controller layout) plus the validated input selection (D-015): they
 * are carried verbatim so src/main.c can log them once at startup -- they are
 * never errors. Music (D-010/D-016) is mapped too; its runtime wiring into
 * sdl_audio waits on the front-end's audio pipeline (see the HANDOFF-LOG note). */

/* Largest logical framebuffer edge the front-end accepts (review fix: keeps
 * w*h and the default 2x window size far from int overflow). A preset
 * resolution outside 1..MAX on either axis falls back to the 640x480 default. */
#define REALMRUN_FRONTEND_MAX_DIM 4096

typedef struct {
    /* --- applied by the front-end today --- */
    int logical_w, logical_h;   /* resolution[] -> game framebuffer size (D-008) */
    realmrun_fit_mode fit;       /* scaling= -> viewport fit mode (D-010) */
    int pause_when_hidden;       /* D-016: no redraw while the window is hidden */
    realmrun_codepatch codepatch;/* W3CP master + per-group switches (12-wire3a) */
    int music;                   /* music on/off (sdl_audio; runtime wiring TBD) */
    realmrun_input_set input;    /* D-015 selected input classes (routing TBD) */

    /* --- carried through, logged once, never an error --- */
    char data[REALMRUN_PRESET_PATH_MAX];       /* read-only base mount */
    char overlay[REALMRUN_PRESET_PATH_MAX];    /* always-mounted overlay */
    char rules[REALMRUN_PRESET_NAME_MAX];      /* ruleset file name */
    char campaigns[REALMRUN_PRESET_NAME_MAX];  /* campaigns selection */
    char controller[REALMRUN_PRESET_CTRL_MAX]; /* controller layout id (D-014) */
} realmrun_frontend_config;

/* Map a preset scaling mode onto the viewport fit mode: nearest -> fractional
 * aspect-fit (REALMRUN_FIT_NEAREST, the default), integer -> largest whole
 * multiple (REALMRUN_FIT_INTEGER). Any out-of-range value falls back to the
 * nearest default (D-010). Texture sampling stays nearest either way. */
realmrun_fit_mode realmrun_preset_scaling_fit(realmrun_preset_scaling s);

/* Set `out` to the documented launch defaults (mirrors realmrun_preset_init
 * mapped: 640x480, nearest fit, pause+music on, empty input/paths, controller
 * "claw-default"). No-op if `out` is NULL. */
void realmrun_frontend_config_init(realmrun_frontend_config *out);

/* Map a validated preset `p` onto `out`. `out` is reset to the launch defaults
 * first, so a NULL `p` leaves those defaults (NULL-safe). No-op if `out` is
 * NULL. No heap, no SDL; carried strings are bounded and NUL-terminated. */
void realmrun_preset_apply(const realmrun_preset *p, realmrun_frontend_config *out);

#endif
