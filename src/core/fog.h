/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_FOG_H
#define REALMRUN_FOG_H

#include <stddef.h>
#include <stdint.h>
#include "error.h"
#include "movement.h" /* realmrun_move_type slots of the sight table */

/* Per-side fog of war (T-M4-04, docs/FORMATS.md §"Movement, city and side fields
 * (S-M4-01d)"). Pure C11, no SDL.
 *
 * S-M4-01d proves fog/visibility/explored is NOT in MAP.DAT: the map-constant
 * cell bytes +4/+5/+7 are a terrain-set/theme selector, uniform across the map,
 * and cannot encode per-cell per-player state. So fog is a RUNTIME layer the
 * engine owns, initialised per side at scenario start (all tiles unexplored) and
 * revealed by unit/city sight — it is never read from the scenario. The scenario
 * reader (scenario.h) exposes no per-cell fog field by design.
 *
 * Two sticky/transient bitsets per side over the in-map W*H grid:
 *  - EXPLORED: ever seen (sticky — the dimmed "already discovered" terrain);
 *  - VISIBLE:  seen right now this turn (cleared at turn start, re-revealed by
 *    current sight).
 * Free both layers with realmrun_fog_free. */

/* (?) No data source pins a sight radius: S-M4-01d found none in MAP.DAT, the
 * ARM @0x9c byte once flagged as a "view/sight-range candidate" is measured
 * HITS (FORMATS.md "W3CP details", superseding S-M1-02b), and the 72 documented
 * .rul keys (S-M5-01) contain no sight entry. The only measured sight datum is
 * the SetupScr personality trait "Sight / view radius bonus" (+2/+4 tiles,
 * FORMATS.md SetupScr catalog) — a per-side bonus on top of a base the data
 * files never state. REALMRUN_FOG_SIGHT is therefore the documented neutral
 * placeholder base radius (Chebyshev square) around a stack or city, never a
 * measured value. Per-move-type granularity lives in
 * realmrun_fog_sight_table so a future measurement drops in without API churn. */
#define REALMRUN_FOG_SIGHT 2

/* Per-move-type Chebyshev sight radii, slots keyed by realmrun_move_type
 * (movement.h: LAND / NAVAL / FLYING). ARM/RUL carry no per-unit or
 * per-move-type sight field (proven absent, see REALMRUN_FOG_SIGHT above), so
 * the neutral table fills every slot with REALMRUN_FOG_SIGHT (?) — the slots
 * differentiate only once a measurement lands. The SetupScr per-side sight
 * personality bonus (+2/+4) is not modelled yet (?). */
typedef struct {
    unsigned radius[REALMRUN_MOVE_TYPE_COUNT];
} realmrun_fog_sight_table;

/* Fills `t` with the neutral (?) placeholder table (every move type =
 * REALMRUN_FOG_SIGHT). NULL is a safe no-op. */
void realmrun_fog_sight_table_neutral(realmrun_fog_sight_table *t);

/* Chebyshev sight radius for `move_type` (a realmrun_move_type). Falls back to
 * REALMRUN_FOG_SIGHT for NULL `t`, an out-of-range move type or a zero slot,
 * so a zeroed table can never blind a side entirely. */
unsigned realmrun_fog_sight_radius(const realmrun_fog_sight_table *t,
                                   int move_type);

typedef struct {
    int      side_count;
    unsigned width, height;
    size_t   cells;   /* width*height */
    size_t   stride;  /* bytes per side bitset = (cells+7)/8 */
    uint64_t id;  /* unique instance ID assigned in init */
    uint64_t gen; /* starts at 1 in init; incremented on every mutation */
    uint8_t *bits;    /* owned: explored[side_count] then visible[side_count] */
    uint8_t *own_bits; /* private owned explored[side_count] then visible[side_count], never polluted by ally imports */
    uint8_t *ally_matrix; /* owned: side_count by side_count, rows are destinations */
} realmrun_fog;

/* Initialises `f` for `side_count` sides over a `width` x `height` in-map grid,
 * all tiles unexplored and invisible. REALMRUN_E_INVALID on
 * bad args (side_count<=0, zero dimension), REALMRUN_E_NOMEM on failure. */
realmrun_err realmrun_fog_init(realmrun_fog *f, int side_count,
                               unsigned width, unsigned height);

/* Frees owned allocations and zeroes the handle (safe on a zeroed/freed handle). */
void realmrun_fog_free(realmrun_fog *f);

/* Clears `side`'s own visible layer at turn start while preserving live
 * visibility from active allies. Explored tiles persist. Refreshes allies so
 * `side`'s cleared sight is no longer shared. The caller then re-reveals around
 * the side's stacks and cities. */
void realmrun_fog_begin_turn(realmrun_fog *f, int side);

/* Reveals a Chebyshev square of radius `r` around (cx,cy) for `side`: every
 * in-map tile within the square is marked explored (sticky) and visible (this
 * turn). Out-of-range tiles are skipped. This is also the "update on move" hook
 * — call it at a stack's new position after a move. */
void realmrun_fog_reveal(realmrun_fog *f, int side,
                         unsigned cx, unsigned cy, unsigned r);

/* Seeds private sight while leaving the public layers intact. */
void realmrun_fog_reveal_own(realmrun_fog *f, int side,
                             unsigned cx, unsigned cy, unsigned r);

/* Merges only `src_side`'s own explored and visible layers into `dst_side`,
 * using `own_bits` when initialized and falling back to the full layers
 * otherwise. Direct bilateral alliances remain non-transitive and never leak
 * third-party allied sight. Records dst_side <- src_side in ally_matrix until
 * the next realmrun_fog_sync_allies call so turn starts clear stale shared sight. */
void realmrun_fog_share(realmrun_fog *f, int dst_side, int src_side);

/* Merge owned sight. A nonzero matrix entry [dst][src] shares both layers. */
void realmrun_fog_sync_allies(realmrun_fog *f, const uint8_t *ally_matrix, int side_count);

/* 1 if tile (x,y) is explored / currently visible for `side`, else 0 (also 0 for
 * out-of-range side/tile). */
int realmrun_fog_explored(const realmrun_fog *f, int side, unsigned x, unsigned y);
int realmrun_fog_visible(const realmrun_fog *f, int side, unsigned x, unsigned y);

/* 1 if any tile is currently visible for `side`, else 0. */
int realmrun_fog_has_visible(const realmrun_fog *f, int side);

#endif
