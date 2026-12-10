/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "victory_view.h"

#include <stdio.h>  /* snprintf */

/* Realmrun-own neutral fallback for an unnamed city (NULL / "" name). Not an
 * original string (LEGAL §3/§4). */
#define VICTORY_UNNAMED_CITY "a city"

int realmrun_victory_view_shows_level(const realmrun_codepatch *cfg)
{
    /* realmrun_codepatch_enabled dereferences cfg, so guard NULL here: a NULL
     * cfg is vanilla (F-08 off), exactly like master-off / group-off. */
    return cfg ? realmrun_codepatch_enabled(cfg, REALMRUN_CODEPATCH_F08) : 0;
}

/* Format "<prefix>neutral" for the neutral owner (side 0) or "<prefix>side N"
 * for a player side, into `buf`. snprintf never overflows `buf`. */
static void victory_owner_line(char *buf, size_t cap, const char *prefix, int side)
{
    if (side == REALMRUN_SIDE_NEUTRAL) {
        snprintf(buf, cap, "%sneutral", prefix);
    } else {
        snprintf(buf, cap, "%sside %d", prefix, side);
    }
}

void realmrun_victory_view_build(realmrun_victory_view *v,
                                 const realmrun_victory_conquest *c,
                                 const realmrun_codepatch *cfg)
{
    if (!v) {
        return;
    }
    v->line_count = 0;
    v->shows_level = realmrun_victory_view_shows_level(cfg);

    /* A NULL conquest yields an empty view; shows_level still reflects the gate
     * (a caller can ask the gate without any conquest data). */
    if (!c) {
        return;
    }

    const char *name = (c->city_name && c->city_name[0]) ? c->city_name
                                                          : VICTORY_UNNAMED_CITY;

    /* Vanilla lines: the conquered city and its new / previous owner. All-ASCII,
     * realmrun-own layout; snprintf truncates + NUL-terminates every line. */
    snprintf(v->line[0], REALMRUN_VICTORY_LINE_MAX, "City conquered: %s", name);
    victory_owner_line(v->line[1], REALMRUN_VICTORY_LINE_MAX,
                       "New owner: ", c->new_owner);
    victory_owner_line(v->line[2], REALMRUN_VICTORY_LINE_MAX,
                       "Previous owner: ", c->prev_owner);
    v->line_count = 3;

    /* F-08 (print-conquered-city): one extra line stating the city level. The
     * real tiers are 1..3 (realmrun_city.level); 0 / out-of-range is "unknown"
     * (FORMATS leaves the Victory-view wording for level 0 open -- documented
     * engine choice, not a guessed original string). */
    if (v->shows_level) {
        if (c->level >= 1 && c->level <= 3) {
            snprintf(v->line[3], REALMRUN_VICTORY_LINE_MAX,
                     "City level: %u", (unsigned)c->level);
        } else {
            snprintf(v->line[3], REALMRUN_VICTORY_LINE_MAX, "City level: unknown");
        }
        v->line_count = 4;
    }
}

int realmrun_victory_view_line_count(const realmrun_victory_view *v)
{
    return v ? v->line_count : 0;
}

const char *realmrun_victory_view_line_text(const realmrun_victory_view *v, int i)
{
    if (!v || i < 0 || i >= v->line_count) {
        return "";
    }
    return v->line[i];
}

realmrun_victory_result
realmrun_victory_view_apply(const realmrun_victory_view *v,
                            realmrun_victory_action act)
{
    if (!v) {
        return REALMRUN_VICTORY_RESULT_NONE;
    }
    switch (act) {
        case REALMRUN_VICTORY_ACT_CLOSE:
            return REALMRUN_VICTORY_RESULT_CLOSE;
    }
    return REALMRUN_VICTORY_RESULT_NONE;
}
