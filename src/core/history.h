/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_HISTORY_H
#define REALMRUN_HISTORY_H

#include <stddef.h>
#include <stdint.h>

#include "error.h"
#include "game.h"

/* Turn-by-turn empire history tracker (cities, armies, treasury, score) for
 * the Reports History graph and RRSV save section 10. Pure C11, no SDL,
 * zero heap allocations. */

#define REALMRUN_HISTORY_MAX_TURNS 256
#define REALMRUN_HISTORY_VERSION   2

typedef struct {
    uint16_t turn;
    uint16_t cities[REALMRUN_GAME_MAX_SIDES];
    uint16_t armies[REALMRUN_GAME_MAX_SIDES];
    int32_t  gold[REALMRUN_GAME_MAX_SIDES];
    uint32_t score[REALMRUN_GAME_MAX_SIDES];
} realmrun_history_sample;

typedef struct {
    uint16_t                count;
    uint16_t                side_count;
    realmrun_history_sample samples[REALMRUN_HISTORY_MAX_TURNS];
} realmrun_history;

/* Initialize/clear history for `side_count` sides (clamped 1..MAX_SIDES). */
void realmrun_history_init(realmrun_history *h, int side_count);

/* Compute and record per-side metrics for `g->turn`. If the most recent
 * sample already has `g->turn`, updates it in place; otherwise appends (when
 * full at REALMRUN_HISTORY_MAX_TURNS, preserves Turn 1 and rolls recent turns). */
void realmrun_history_record(realmrun_history *h, const realmrun_game *g);

/* Canonical little-endian serialization size ("RRHT"), 0 if invalid. */
size_t realmrun_history_save_size(const realmrun_history *h);

realmrun_err realmrun_history_save(const realmrun_history *h, uint8_t *buf,
                                   size_t cap, size_t *out_len);

/* Atomic load into a local temporary first; rejects bad magic/version/bounds. */
realmrun_err realmrun_history_load(realmrun_history *h, const uint8_t *buf,
                                   size_t len);

#endif /* REALMRUN_HISTORY_H */
