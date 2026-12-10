/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_EDITOR_H
#define REALMRUN_EDITOR_H

#include <stddef.h>
#include <stdint.h>

#include "city.h"
#include "error.h"

/* Built-in clean-room Scenario / Map Editor core model (Phase 5).
 *
 * Writes complete 12-file Warlords III scenario directories using the measured
 * S-M4-01 / S-M4-02 container invariants (atomic openat/renameat + flock) plus
 * EDITOR.TXT provenance marker. Supports creating new maps, loading existing
 * scenario directories, painting terrain with automatic water/shore coast
 * transition, toggling roads, placing cities/ruins/sites, validating
 * playability invariants, and discovering user scenarios under
 * $XDG_DATA_HOME/realmrun/scenarios. */

#define REALMRUN_EDITOR_MIN_DIM     16u
#define REALMRUN_EDITOR_MAX_DIM     160u
#define REALMRUN_EDITOR_MAX_CITIES  128
#define REALMRUN_EDITOR_MAX_RUINS   64
#define REALMRUN_EDITOR_MAX_SITES   64

typedef enum {
    REALMRUN_ED_PLAINS = 0,
    REALMRUN_ED_FOREST = 1,
    REALMRUN_ED_HILLS  = 2,
    REALMRUN_ED_MOUNT  = 3,
    REALMRUN_ED_SWAMP  = 4,
    REALMRUN_ED_DESERT = 5,
    REALMRUN_ED_WATER  = 6,
    REALMRUN_ED_SHORE  = 7,
    REALMRUN_ED_TERR_COUNT = 8
} realmrun_editor_terrain;

typedef struct {
    char     name[17];
    uint16_t x;
    uint16_t y;
    uint8_t  owner;   /* 0 = neutral, 1..7 = side */
    uint8_t  level;   /* 1..4 */
    uint8_t  defence; /* defence percentage (base 100, matching CITY.DAT @160) */
    uint8_t  income;
    char     prod[9];
    char     extra_prod[REALMRUN_CITY_PROD_SLOTS - 1][REALMRUN_CITY_TAG_MAX];
} realmrun_editor_city;

typedef struct {
    char     name[17];
    uint16_t x;
    uint16_t y;
    uint8_t  type;
} realmrun_editor_ruin;

typedef struct {
    char     name[17];
    uint16_t x;
    uint16_t y;
    uint8_t  type;
} realmrun_editor_site;

typedef struct {
    unsigned width;
    unsigned height;
    char     title[64];
    int      side_count; /* active playable sides 2..7 */
    char     side_names[8][32];
    uint8_t *terrain; /* width * height entries in 0..7 */
    uint8_t *roads;   /* width * height flags 0/1 */

    realmrun_editor_city cities[REALMRUN_EDITOR_MAX_CITIES];
    int                  city_count;
    realmrun_editor_ruin ruins[REALMRUN_EDITOR_MAX_RUINS];
    int                  ruin_count;
    realmrun_editor_site sites[REALMRUN_EDITOR_MAX_SITES];
    int                  site_count;
} realmrun_editor;

/* Initialize a clean editable map of size `width` x `height` with 2 starter
 * capitals (side 1 and side 2) and 2 active sides. */
realmrun_err realmrun_editor_new(realmrun_editor *ed, unsigned width,
                                 unsigned height, const char *title);

/* Load an existing Warlords III / realmrun scenario directory into `ed`. */
realmrun_err realmrun_editor_load(realmrun_editor *ed, const char *dir);

void realmrun_editor_free(realmrun_editor *ed);

/* Paint terrain slot `terr_slot` (0..7) at (cx, cy) with Manhattan square
 * radius (0 = 1x1, 1 = 3x3), automatically updating nearby water/shore edges. */
realmrun_err realmrun_editor_paint_terrain(realmrun_editor *ed, unsigned cx,
                                           unsigned cy, int radius,
                                           uint8_t terr_slot);

realmrun_err realmrun_editor_toggle_road(realmrun_editor *ed, unsigned x,
                                         unsigned y, int on);

realmrun_err realmrun_editor_place_city(realmrun_editor *ed, unsigned x,
                                        unsigned y, uint8_t owner,
                                        uint8_t level, const char *name);
int realmrun_editor_remove_city_at(realmrun_editor *ed, unsigned x, unsigned y);

realmrun_err realmrun_editor_place_ruin(realmrun_editor *ed, unsigned x,
                                        unsigned y, uint8_t type,
                                        const char *name);
int realmrun_editor_remove_ruin_at(realmrun_editor *ed, unsigned x, unsigned y);

realmrun_err realmrun_editor_place_site(realmrun_editor *ed, unsigned x,
                                        unsigned y, uint8_t type,
                                        const char *name);
int realmrun_editor_remove_site_at(realmrun_editor *ed, unsigned x, unsigned y);

/* Validate playability invariants (bounds, >= 2 active sides, every active side
 * owns >= 1 city, valid 2x2 land footprints, no overlapping features). Writes
 * human-readable message into err_buf on failure (if non-NULL). */
realmrun_err realmrun_editor_validate(const realmrun_editor *ed, char *err_buf,
                                      size_t err_cap);

/* Atomically validate and save all 12 scenario files + minimaps + EDITOR.TXT
 * into `out_dir` (creating parent directories if needed). */
realmrun_err realmrun_editor_save(const realmrun_editor *ed, const char *out_dir);

/* Resolve "$XDG_DATA_HOME/realmrun/scenarios" (fallback
 * "$HOME/.local/share/realmrun/scenarios") into `out_buf`. Returns 1 if valid. */
int realmrun_editor_user_scenarios_dir(char *out_buf, size_t cap);

#endif
