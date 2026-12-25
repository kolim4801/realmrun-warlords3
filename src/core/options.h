/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_OPTIONS_H
#define REALMRUN_OPTIONS_H

#include <stddef.h>

#include "codepatch.h"
#include "error.h"

/* User-configurable Preferences persisted in `$XDG_CONFIG_HOME/realmrun/options.toml`
 * (or `$HOME/.config/realmrun/options.toml`). Pure C11, no SDL, zero heap. */

typedef enum {
    REALMRUN_SPEED_SLOW = 0,
    REALMRUN_SPEED_NORMAL,
    REALMRUN_SPEED_FAST,
    REALMRUN_SPEED_INSTANT,
    REALMRUN_SPEED_COUNT
} realmrun_game_speed;

typedef enum {
    REALMRUN_COMBAT_FULL = 0,
    REALMRUN_COMBAT_FAST,
    REALMRUN_COMBAT_SUMMARY,
    REALMRUN_COMBAT_MODE_COUNT
} realmrun_combat_mode;

typedef enum {
    REALMRUN_AUTOSAVE_OFF = 0,
    REALMRUN_AUTOSAVE_EVERY_TURN,
    REALMRUN_AUTOSAVE_EVERY_5_TURNS,
    REALMRUN_AUTOSAVE_COUNT
} realmrun_autosave_mode;

typedef enum {
    REALMRUN_DISPLAY_LINEAR = 0,
    REALMRUN_DISPLAY_SHARP = 1,
    REALMRUN_DISPLAY_INTEGER2X = 2,
    REALMRUN_DISPLAY_CRT = 3,
    REALMRUN_DISPLAY_CURVED = 4,
    REALMRUN_DISPLAY_XBR = 5,
    REALMRUN_DISPLAY_COUNT = 6
} realmrun_display_mode;

typedef enum {
    REALMRUN_SCALE_FIT = 0,
    REALMRUN_SCALE_INTEGER = 1,
    REALMRUN_SCALE_BORDERLESS = 2,
    REALMRUN_SCALE_COUNT = 3
} realmrun_scale_mode;

typedef enum {
    REALMRUN_AI_SPEED_1X = 0,
    REALMRUN_AI_SPEED_2X = 1,
    REALMRUN_AI_SPEED_4X = 2,
    REALMRUN_AI_SPEED_INSTANT = 3,
    REALMRUN_AI_SPEED_COUNT = 4
} realmrun_ai_speed;

typedef enum {
    REALMRUN_RULESET_CLASSIC = 0,
    REALMRUN_RULESET_FRONTIER = 1,
    REALMRUN_RULESET_COUNT = 2
} realmrun_ruleset_profile;

typedef enum {
    REALMRUN_AUDIO_CLASSIC = 0,     /* Dry 1998 mixer */
    REALMRUN_AUDIO_SUBTLE_HALL = 1, /* Subtle hall reverb + pan + humanize + limiter + warmth */
    REALMRUN_AUDIO_EAX_HALL = 2,    /* Richer EAX stone-hall reverb + spatial + limiter + warmth */
    REALMRUN_AUDIO_MODE_COUNT = 3
} realmrun_audio_mode;

typedef struct {
    int master_vol;  /* 0..100 */
    int sfx_vol;     /* 0..100 */
    int music_vol;   /* 0..100 */
    int audio_mode;
    int game_speed;  /* realmrun_game_speed 0..3 */
    int combat_mode; /* realmrun_combat_mode 0..2 */
    int autosave;    /* realmrun_autosave_mode 0..2 */
    int show_grid;   /* 0..1 */
    int show_arrows; /* 0..1 */
    int w3cp_core;   /* 0..1 */
    int w3cp_tweaks; /* 0..1 */
    int scale_mode;
    int crt_scanlines;
    int edge_scroll;
    int mute_unfocused;
    int ai_speed;
    int end_turn_confirm;
    int hover_tooltips;
    int ruleset_profile;
    int win_w;
    int win_h;
    int win_maximized;
    int display_mode;
    int side_panels;
    int vsync;
    int smooth_motion;
} realmrun_options;

void realmrun_options_default(realmrun_options *o);

void realmrun_options_clamp(realmrun_options *o);

/* Writes `$XDG_CONFIG_HOME/realmrun/options.toml` or `$HOME/.config/realmrun/options.toml`.
 * Returns 1 on success, 0 if environment/capacity prevents formatting. */
int realmrun_options_default_path(char *out, size_t cap);

/* Reads options from `path`. Missing file leaves defaults intact and returns
 * REALMRUN_OK; NULL arguments return REALMRUN_E_INVALID. */
realmrun_err realmrun_options_load(realmrun_options *o, const char *path);

/* Writes options atomically via temp file + rename (creating parent dirs). */
realmrun_err realmrun_options_save(const realmrun_options *o, const char *path);

/* Maps w3cp_core / w3cp_tweaks onto `cp` without allocating. */
void realmrun_options_apply_codepatch(const realmrun_options *o,
                                      realmrun_codepatch *cp);

void realmrun_options_apply_display_mode(realmrun_options *o);
int realmrun_options_display_nearest(const realmrun_options *o);
int realmrun_options_display_xbr(const realmrun_options *o);
int realmrun_options_display_curved(const realmrun_options *o);
const char *realmrun_display_mode_name(int mode);
const char *realmrun_audio_mode_name(int mode);

#endif /* REALMRUN_OPTIONS_H */
