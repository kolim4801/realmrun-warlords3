/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_VICTORY_VIEW_H
#define REALMRUN_VICTORY_VIEW_H

#include <stddef.h>
#include <stdint.h>

#include "../core/codepatch.h" /* W3CP F-08 gate (print-conquered-city) */
#include "../core/city.h"      /* read-only: REALMRUN_SIDE_NEUTRAL + level semantics */

/* City-conquest VICTORY VIEW view-model (BACKLOG 12g / FORMATS §S-M5-W3CP F-08,
 * MASTER-PLAN T-M5-05). A layout-agnostic model for the view the game shows
 * after a city is conquered: it flattens a caller-filled conquest description
 * into a small set of fixed text lines plus a single CLOSE action, exactly the
 * way src/ui/credits_screen.{c,h} and src/ui/diplo_report.{c,h} expose their
 * models (pure C11, no SDL, no heap -- the lines live in the caller-owned view
 * struct, nothing allocates).
 *
 * ===================== NO ORIGINAL STRINGS (LEGAL §3/§4) =================
 * The line wording below is realmrun-OWN neutral English invented for this
 * engine ("City conquered: ...", "New owner: ...", "City level: ..."). The
 * original game's Victory-view strings are NEVER reproduced: the FORMATS prose
 * (F-08 row) names only the SHAPE of the change -- the view "also shows the
 * conquered city's level" -- not any string. This is a clean-room substitute,
 * not a translation or copy.
 *
 * ============================ W3CP F-08 HOOK =============================
 * F-08 (`print-conquered-city`, active iff the codepatch master AND its group
 * are on) adds ONE thing to the vanilla Victory view: an extra line stating the
 * conquered city's level. realmrun_victory_view_shows_level(cfg) is exactly
 * realmrun_codepatch_enabled(cfg, REALMRUN_CODEPATCH_F08); a NULL cfg /
 * master-off / group-off is VANILLA exactly (no level line), on adds the line.
 * This is the module's only divergence from vanilla.
 *
 * Plain values, no attack API. The view takes a caller-filled plain struct and
 * does NOT reach into the (not-yet-merged) attack/combat path: the caller passes
 * the city index + name it already holds, the new and previous owner side ids
 * and the city level exactly as the game model (realmrun_city.level) holds it. */

/* Line buffer width (fits "City conquered: " + a 16-char scenario name, with
 * slack; snprintf truncates anything longer, always NUL-terminated). */
#define REALMRUN_VICTORY_LINE_MAX  64

/* Maximum lines the view can hold: 3 vanilla (city / new owner / previous owner)
 * plus the one F-08 level line. */
#define REALMRUN_VICTORY_MAX_LINES 4

/* Caller-filled description of a just-finished city conquest. Plain values only
 * (see header banner): `city_name` is BORROWED and copied into the built view,
 * so it need not outlive the build; NULL or "" renders a neutral fallback.
 * `level` is the city level tier exactly as realmrun_city.level holds it (0..3);
 * 1..3 are the real tiers, 0 / out-of-range mean "unknown" (documented: FORMATS
 * leaves the Victory-view level wording for level 0 open). */
typedef struct {
    int         city_index;   /* caller's city-table index (informational) */
    const char *city_name;    /* borrowed; NULL / "" => neutral fallback name */
    int         new_owner;    /* side taking the city (REALMRUN_SIDE_NEUTRAL = 0) */
    int         prev_owner;   /* side that held it before (0 = neutral) */
    uint8_t     level;        /* city level tier, like realmrun_city.level */
} realmrun_victory_conquest;

/* The built view: a flattened, caller-owned set of text lines. `shows_level` is
 * the F-08 gate result (1 => the last line is the city-level line). No borrowed
 * state -- the lines are copied in at build time. */
typedef struct {
    int  line_count;
    int  shows_level;                                   /* F-08 gate result */
    char line[REALMRUN_VICTORY_MAX_LINES][REALMRUN_VICTORY_LINE_MAX];
} realmrun_victory_view;

/* Abstract UI actions for the modal Victory view. */
typedef enum {
    REALMRUN_VICTORY_ACT_CLOSE = 0,   /* dismiss the view */
} realmrun_victory_action;

/* Result of a single action (an intent for the caller, like credits_screen). */
typedef enum {
    REALMRUN_VICTORY_RESULT_NONE = 0, /* nothing happened */
    REALMRUN_VICTORY_RESULT_CLOSE,    /* CLOSE chosen -> caller dismisses */
} realmrun_victory_result;

/* F-08 (print-conquered-city) gate: 1 iff the extra city-level line is shown.
 * Exactly realmrun_codepatch_enabled(cfg, REALMRUN_CODEPATCH_F08), with a NULL
 * cfg treated as off (vanilla). NULL / master-off / group-off => 0 (no level
 * line); master + group on => 1. */
int realmrun_victory_view_shows_level(const realmrun_codepatch *cfg);

/* Build the Victory view for conquest `c` under `cfg`. NULL `v` is a no-op; a
 * NULL `c` yields an empty view (line_count 0) with `shows_level` still set from
 * `cfg`. The vanilla view is 3 lines (city / new owner / previous owner); when
 * F-08 is active a 4th line states the city level ("City level: N" for level
 * 1..3, "City level: unknown" for level 0 / out of range). Every line is
 * NUL-terminated and never overflows its buffer (no heap). */
void realmrun_victory_view_build(realmrun_victory_view *v,
                                 const realmrun_victory_conquest *c,
                                 const realmrun_codepatch *cfg);

/* Lines in the built view (0 for NULL). */
int realmrun_victory_view_line_count(const realmrun_victory_view *v);

/* Text of line `i` (0..line_count-1). Returns a borrowed pointer into `v`; ""
 * for an out-of-range `i` or a NULL view. */
const char *realmrun_victory_view_line_text(const realmrun_victory_view *v, int i);

/* Apply one abstract action and return the resulting intent (credits_screen
 * semantics): CLOSE returns CLOSE; any other action returns NONE. NONE for a
 * NULL view. The view carries no mutable state -- apply only maps the action. */
realmrun_victory_result
realmrun_victory_view_apply(const realmrun_victory_view *v,
                            realmrun_victory_action act);

#endif
