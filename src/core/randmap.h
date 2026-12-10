/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_RANDMAP_H
#define REALMRUN_RANDMAP_H

#include <stddef.h>
#include <stdint.h>
#include "error.h"

/* Synthetic random-map generator (P1-RANDOM-MAP).
 *
 * Writes a COMPLETE, playable Warlords III scenario directory (every file the
 * S-M4-01/S-M4-02 reader requires: MAP.DAT, CITY.DAT, RUIN.DAT, SITE.DAT,
 * TERRAIN.DAT, TERRCOL.DAT, ITEM.DAT, MISC.DAT, SIDES.DAT, SCENARIO.DAT,
 * STRAT_L.BMP, STRAT_S.BMP) from scratch — it does not copy or derive from any
 * original scenario. All container invariants are the measured S-M4-01/02
 * constants; every creative value (terrain mix, name syllables, palette) is
 * this port's own design (clean-room, no original data mining).
 *
 * Deterministic: the same options + seed always produce byte-identical files
 * (regression-tested), so a seed fully describes a map. */

/* Landform shapes offered by the random-map screen (Scr_Pln.pcx rows). */
enum {
    REALMRUN_RANDMAP_CONTINENTS  = 0,
    REALMRUN_RANDMAP_ARCHIPELAGO = 1,
    REALMRUN_RANDMAP_PANGAEA     = 2,
    REALMRUN_RANDMAP_HIGHLANDS   = 3
};

typedef struct {
    unsigned width;     /* map width in tiles (1..1024) */
    unsigned height;    /* map height in tiles (1..1024) */
    int landform;       /* REALMRUN_RANDMAP_* (0..3) */
    unsigned water_pct; /* target water coverage in percent (0..90) */
    unsigned cities;    /* total number of cities to place (>= sides) */
    unsigned ruins;     /* ruins to place; 0 derives (cities+1)/2 */
    int sides;          /* active sides 2..7 (SIDES.DAT slots 1..7) */
    uint32_t seed;      /* deterministic generation seed */
} realmrun_randmap_opts;

/* Generates the scenario into `out_dir` (created if absent; existing files in
 * it are NOT removed — callers pass a fresh/emptied directory). Returns
 * REALMRUN_E_INVALID on bad options, REALMRUN_E_NOMEM on allocation failure,
 * REALMRUN_E_IO (see error.h) when a file cannot be written, REALMRUN_OK on
 * success. On any failure the directory may hold a partial write. */
realmrun_err realmrun_randmap_generate(const realmrun_randmap_opts *opts,
                                       const char *out_dir);

/* The scenario title the generator writes into SCENARIO.DAT (landform display
 * name + seed tag), mirroring the random-map screen's summary. Writes at most
 * (cap-1) chars + NUL. */
void realmrun_randmap_title(int landform, uint32_t seed,
                            char *out, size_t cap);

#endif
