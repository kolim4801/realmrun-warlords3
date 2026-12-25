/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_MOVEMENT_H
#define REALMRUN_MOVEMENT_H

#include <stddef.h>
#include <stdint.h>
#include "error.h"
#include "scenario.h" /* realmrun_map + cell accessors */

/* Strategic-map movement model and path finder (T-M4-04, docs/FORMATS.md
 * §"Movement, city and side fields (S-M4-01d)"). Pure C11, no SDL.
 *
 * Cost model. Movement cost is keyed by TERRAIN CLASS (MAP cell +1) and MOVE
 * TYPE (land / swim-naval / flying, the three movement-type tokens S-M4-01d
 * found in the TERRAIN sub-table), with the ROAD nibble (MAP cell +9) as a
 * cheaper-path modifier. S-M4-01d proves these keys but leaves the NUMERIC
 * per-class × per-move-type cost cells (?) — so the cost cells live in a
 * pluggable realmrun_move_cost_table, NEVER hard-coded game numbers. Callers
 * either (a) populate the table from a parsed TERRAIN sub-table once the numeric
 * encoding is confirmed, or (b) use realmrun_move_cost_table_neutral(), a
 * documented placeholder (uniform cost, roads cheaper, nothing impassable) that
 * is explicitly NOT the original's numbers.
 *
 * Path finder. 8-neighbour Dijkstra (A* with a zero heuristic) over the in-map
 * tile grid. Deterministic: neighbours are expanded in a fixed order and ties
 * break by insertion order (FIFO within equal distance). The open list is a
 * bounded integer-bucket priority queue (Dial's algorithm) sized to the max step
 * cost, so the search HOT PATH performs NO heap/priority-heap operations and NO
 * allocation — one working block is allocated up front and reused across the
 * whole search. Diagonal and orthogonal steps cost the same (the destination
 * tile's enter cost); the spec pins no diagonal surcharge, so none is invented. */

/* ------------------------------------------------------------------ */
/* Move types (S-M4-01d TERRAIN movement-type sub-table).               */
/* ------------------------------------------------------------------ */
typedef enum {
    REALMRUN_MOVE_LAND   = 0, /* foot / mounted: land terrain, uses roads */
    REALMRUN_MOVE_NAVAL  = 1, /* swim / naval: water terrain */
    REALMRUN_MOVE_FLYING = 2, /* flying: crosses most terrain, ignores roads */
    REALMRUN_MOVE_TYPE_COUNT
} realmrun_move_type;

/* Sentinel enter-cost meaning "this terrain class is not traversable by this
 * move type" (a wall / impassable tile). */
#define REALMRUN_COST_IMPASSABLE 0xFFFFu

/* Neutral placeholder step cost (NOT a game value — see the header note). */
#define REALMRUN_MOVE_STEP_PLACEHOLDER 2u

typedef struct {
    /* enter[mt][class] = move-point cost to STEP ONTO a tile of terrain class
     * `class` using move type `mt`, or REALMRUN_COST_IMPASSABLE. */
    uint16_t enter[REALMRUN_MOVE_TYPE_COUNT][256];
    /* road_cost[mt]: if nonzero AND cheaper than the terrain cost, entering a
     * tile whose road nibble (MAP +9) is nonzero costs this instead — the road
     * modifier. 0 disables roads for that move type (flying ignores roads). A
     * road never makes an impassable tile passable. */
    uint16_t road_cost[REALMRUN_MOVE_TYPE_COUNT];
    uint8_t from_terrain; /* Nonzero when built from TERRAIN.DAT (callers use _slot0). */
} realmrun_move_cost_table;

/* Fills `t` with the documented NEUTRAL placeholder: every terrain class is
 * passable at REALMRUN_MOVE_STEP_PLACEHOLDER for all move types; roads cost 1
 * for land and are ignored by naval/flying. These are placeholders, not the
 * original Warlords cost cells (which S-M4-01d leaves (?)). */
void realmrun_move_cost_table_neutral(realmrun_move_cost_table *t);

/* Builds `t` from a real TERRAIN.DAT blob — the movement layer the live game
 * runs on (audit P1-MOVE-DATA; replaces the SDL front-end's former graphic-stem
 * substring cost classes and their hard-coded 2/3/4 cells). Reads ONLY the
 * structure measurement pinned (docs/FORMATS.md S-M4-01d/-01e):
 *   - `u16 count`@0 = terrain-type count (10..22 across 112/112) with
 *     NUL-terminated type tags 9-byte-spaced from offset 6: a slot WITHOUT a
 *     tag is not a terrain of this set and stays IMPASSABLE for every move
 *     type (count must not exceed the 22-slot measured bound nor the tags
 *     actually present — the S-M4-01d negative fixture);
 *   - a flying-capability token at offset 443 (112/112): tagged types are
 *     enterable by flying only while that token's tag is printable — a
 *     blob too short to carry the token, or an unprintable one, leaves
 *     flying entering nothing. A naval token at offset 434 validates the
 *     tail sub-table.
 * Per-slot movement COST CELLS are measured (P2-TERRAIN-MASKS, 25/25
 * owner-corpus files, 5 distinct terrain sets): a fixed 22-entry u16-LE
 * small-int table at offset 204, indexed by the same slot as the type
 * tags (values 0..9: plains/floor 0, water 1, hills 2, forest/peaks 4,
 * marsh/desert 6, walls 5, animated 8); a zero/unparsable cell falls back
 * to the documented REALMRUN_MOVE_STEP_PLACEHOLDER. The 0xFF tail masks
 * (448..507) measured corpus-CONSTANT (only @464 8/9 and @507 1/0 vary
 * with the city/cave sets) and carry NO per-type passability, so
 * per-family blocking still derives from the file's own type-tag text:
 * walls/high rock/animated block everything; peaks/lava and underground
 * chasm water block land+naval unless a measured cell proves the slot
 * enterable; surface water is the naval layer — land cannot enter it,
 * naval may while the measured ship token @434 is printable (flying
 * stays gated by the wings token @443). Roads keep the neutral modifier
 * (land 1, naval 0, flying 0).
 * Returns 1 when count + tags parsed plausibly; on 0 (or a NULL table) the
 * table is left as realmrun_move_cost_table_neutral filled it, so callers
 * may treat 0 as "no scenario table" and fall back. */
int realmrun_move_cost_table_from_terrain(realmrun_move_cost_table *t,
                                          const uint8_t *trn, size_t tlen);

/* Cost to step onto in-map tile (x,y) with move type `mt`, reading the terrain
 * class (+1) and road nibble (+9) from the map and applying the road modifier.
 * Returns REALMRUN_COST_IMPASSABLE for an out-of-map tile, a bad move type, or
 * an impassable class. The START tile of a path is never charged this cost. */
uint16_t realmrun_move_tile_cost(const realmrun_move_cost_table *t,
                                 realmrun_move_type mt, const realmrun_map *m,
                                 unsigned x, unsigned y);

/* Variant for live Warlords III MAP.DAT + TERRAIN.DAT scenarios: reads the
 * 5-bit terrain slot `cell[0] & 0x1Fu` and permits land movement across
 * road-bearing mountain passes. */
uint16_t realmrun_move_tile_cost_slot0(const realmrun_move_cost_table *t,
                                       realmrun_move_type mt, const realmrun_map *m,
                                       unsigned x, unsigned y);

/* A tile coordinate on a path. */
typedef struct {
    uint16_t x, y;
} realmrun_point;

/* Finds the least-cost path from (sx,sy) to (dx,dy) for move type `mt`. The
 * start tile is always allowed (the stack already stands on it, whatever its
 * terrain); every subsequent tile must be enter-able. `max_cost` caps the search
 * (0 = uncapped). On success fills `out[0..*out_len)` with the tile sequence
 * START..DEST inclusive and `*out_cost` with the total enter cost.
 *
 * REALMRUN_OK on a path found; REALMRUN_E_NOT_FOUND if the destination is
 * unreachable (or beyond max_cost); REALMRUN_E_OVERRUN if the path needs more
 * than `out_cap` points (nothing is written past the cap); REALMRUN_E_INVALID on
 * bad args / out-of-map endpoints; REALMRUN_E_NOMEM on allocation failure. */
realmrun_err realmrun_path_find(const realmrun_map *m,
                                const realmrun_move_cost_table *t,
                                realmrun_move_type mt,
                                unsigned sx, unsigned sy,
                                unsigned dx, unsigned dy,
                                uint32_t max_cost,
                                realmrun_point *out, size_t out_cap,
                                size_t *out_len, uint32_t *out_cost);

realmrun_err realmrun_path_find_slot0(const realmrun_map *m,
                                      const realmrun_move_cost_table *t,
                                      realmrun_move_type mt,
                                      unsigned sx, unsigned sy,
                                      unsigned dx, unsigned dy,
                                      uint32_t max_cost,
                                      realmrun_point *out, size_t out_cap,
                                      size_t *out_len, uint32_t *out_cost);

/* ------------------------------------------------------------------ */
/* Heap-free path finder (caller-owned scratch).                        */
/*                                                                      */
/* realmrun_path_find above allocates its working block internally. For the       */
/* turn hot path (ARCHITECTURE: no heap), size a scratch once with                */
/* realmrun_path_scratch_bytes() and reuse it across every query: the search then */
/* performs ZERO heap allocation.                                                 */
/* ------------------------------------------------------------------ */

/* Caller-owned working memory for realmrun_path_find_scratch. Point `buf` at a
 * block of at least realmrun_path_scratch_bytes(cells, max_step) bytes; `size`
 * records how many bytes are available there. A single block may back many
 * queries and move types as long as it is sized for the largest (cells, max_step)
 * pair in use. The search reads and rewrites the whole block each call, so it
 * holds no state between calls. */
typedef struct {
    void  *buf;
    size_t size;
} realmrun_path_scratch;

/* Largest finite per-tile enter cost in `t` for move type `mt` (terrain or the
 * road modifier); 0 if the move type can enter nothing. Feed it to
 * realmrun_path_scratch_bytes to size a scratch. */
uint32_t realmrun_move_cost_table_max_step(const realmrun_move_cost_table *t,
                                           realmrun_move_type mt);

/* Bytes of working memory realmrun_path_find_scratch needs for a `cells`-tile map
 * (width*height) whose largest finite step cost for the move type is `max_step`
 * (realmrun_move_cost_table_max_step). Size for the max over the move types a
 * shared buffer will serve. */
size_t realmrun_path_scratch_bytes(size_t cells, uint32_t max_step);

/* As realmrun_path_find, but carves its working arrays out of caller-owned
 * `scratch` instead of allocating — it performs NO heap allocation. Produces
 * byte-identical results to realmrun_path_find for the same inputs. Returns
 * REALMRUN_E_NOMEM if `scratch` is NULL or too small for this map/cost table
 * (size it with realmrun_path_scratch_bytes); REALMRUN_E_INVALID / _NOT_FOUND /
 * _OVERRUN exactly as realmrun_path_find. */
realmrun_err realmrun_path_find_scratch(const realmrun_map *m,
                                        const realmrun_move_cost_table *t,
                                        realmrun_move_type mt,
                                        unsigned sx, unsigned sy,
                                        unsigned dx, unsigned dy,
                                        uint32_t max_cost,
                                        realmrun_point *out, size_t out_cap,
                                        size_t *out_len, uint32_t *out_cost,
                                        realmrun_path_scratch *scratch);

typedef int (*realmrun_tile_explored_fn)(const void *ctx, unsigned x, unsigned y);
typedef realmrun_tile_explored_fn realmrun_tile_blocked_fn;

/* Fog-aware shortest path with early-exit on destination settlement.
 * When `is_explored` is non-NULL, tiles where `is_explored(explored_ctx, x, y)`
 * returns 0 are priced with `unk_cost` inline without copying the map; when
 * `is_explored` is NULL, behaves identically to normal pathfinding with
 * `slot0_mode`. `unk_cost` must be > 0 when `is_explored` is non-NULL
 * (`REALMRUN_COST_IMPASSABLE` treats unexplored tiles as impassable).
 * When `scratch` is non-NULL, performs zero heap allocation (returns
 * REALMRUN_E_NOMEM if scratch is too small); when `scratch` is NULL, allocates
 * and frees a temporary scratch buffer internally. */
realmrun_err realmrun_path_find_fog_scratch(const realmrun_map *m,
                                            const realmrun_move_cost_table *t,
                                            realmrun_move_type mt,
                                            int slot0_mode,
                                            realmrun_tile_explored_fn is_explored,
                                            const void *explored_ctx,
                                            uint16_t unk_cost,
                                            unsigned sx, unsigned sy,
                                            unsigned dx, unsigned dy,
                                            uint32_t max_cost,
                                            realmrun_point *out, size_t out_cap,
                                            size_t *out_len, uint32_t *out_cost,
                                            realmrun_path_scratch *scratch);

/* Like realmrun_path_find_fog_scratch, with an additional optional `is_blocked`
 * predicate: when non-NULL and `is_blocked(blocked_ctx, x, y)` returns non-zero,
 * entering tile (x, y) is treated as REALMRUN_COST_IMPASSABLE (e.g. visible
 * allied occupants) without altering `is_explored` semantics. Just like
 * realmrun_path_find, the start tile (sx, sy) is never checked or charged
 * (so a zero-step path with sx==dx && sy==dy always succeeds). */
realmrun_err realmrun_path_find_fog_blocked_scratch(
    const realmrun_map *m,
    const realmrun_move_cost_table *t,
    realmrun_move_type mt,
    int slot0_mode,
    realmrun_tile_explored_fn is_explored,
    const void *explored_ctx,
    uint16_t unk_cost,
    realmrun_tile_explored_fn is_blocked,
    const void *blocked_ctx,
    unsigned sx, unsigned sy,
    unsigned dx, unsigned dy,
    uint32_t max_cost,
    realmrun_point *out, size_t out_cap,
    size_t *out_len, uint32_t *out_cost,
    realmrun_path_scratch *scratch);

/* max_cost == 0 is uncapped; source == destination yields one point at cost 0. */
realmrun_err realmrun_path_find_fog_blocked_turn_scratch(
    const realmrun_map *m,
    const realmrun_move_cost_table *t,
    realmrun_move_type mt,
    int slot0_mode,
    realmrun_tile_explored_fn is_explored,
    const void *explored_ctx,
    uint16_t unk_cost,
    realmrun_tile_explored_fn is_blocked,
    const void *blocked_ctx,
    realmrun_tile_blocked_fn is_turn_blocked,
    const void *turn_blocked_ctx,
    uint32_t turn_budget,
    uint32_t turn_max_mp,
    unsigned sx, unsigned sy,
    unsigned dx, unsigned dy,
    uint32_t max_cost,
    realmrun_point *out, size_t out_cap,
    size_t *out_len, uint32_t *out_cost,
    realmrun_path_scratch *scratch);

/* ------------------------------------------------------------------ */
/* Single-source flood (one search, every destination).                 */
/*                                                                      */
/* realmrun_path_find_scratch answers ONE (src,dst) query. When a caller needs    */
/* the route to MANY destinations from the same source (the AI turn: one stack vs */
/* every candidate city), running it per destination repeats the identical full   */
/* Dijkstra flood each time — the destination never changes dist[]/prev[]. Flood  */
/* ONCE instead: realmrun_path_flood_scratch runs the search and exposes the       */
/* per-cell cost/predecessor tables (carved from the same caller scratch, NO heap),*/
/* then realmrun_path_flood_route reconstructs the route to any destination from   */
/* those tables. The route is byte-identical to realmrun_path_find_scratch's for   */
/* the same (src,dst): same cost, same tile sequence, same error codes.            */
/* ------------------------------------------------------------------ */

/* A completed single-source flood: a READ-ONLY view into the caller's scratch
 * (filled by realmrun_path_flood_scratch). It owns nothing and stays valid only
 * until that scratch block is reused by another search. Pass it to
 * realmrun_path_flood_route to read the route to any destination. */
typedef struct {
    const uint32_t *dist;    /* [width*height] least cost per cell, UINT32_MAX = unreached */
    const int32_t  *prev;    /* [width*height] predecessor cell index, -1 = none */
    const uint8_t  *settled; /* [width*height] 1 = final cost known (reachable within cap) */
    unsigned width, height;  /* map dimensions (cell index = y*width + x) */
    unsigned sx, sy;         /* flood source tile */
} realmrun_path_flood;

/* Runs a single-source least-cost flood from (sx,sy) for move type `mt` over
 * caller-owned `scratch` — carves its working arrays from `scratch` and performs
 * NO heap allocation, exactly like realmrun_path_find_scratch. `max_cost` caps
 * the search (0 = uncapped). On success fills `*out` with a read-only view of the
 * per-cell cost/predecessor tables (valid until `scratch` is reused), so a single
 * flood answers the route to EVERY destination via realmrun_path_flood_route.
 *
 * REALMRUN_E_NOMEM if `scratch` is NULL or too small for this map/cost table
 * (size it with realmrun_path_scratch_bytes); REALMRUN_E_INVALID on bad args, an
 * out-of-map source, or an empty map; REALMRUN_OK otherwise. */
realmrun_err realmrun_path_flood_scratch(const realmrun_map *m,
                                         const realmrun_move_cost_table *t,
                                         realmrun_move_type mt,
                                         unsigned sx, unsigned sy,
                                         uint32_t max_cost,
                                         realmrun_path_scratch *scratch,
                                         realmrun_path_flood *out);

realmrun_err realmrun_path_flood_scratch_slot0(const realmrun_map *m,
                                               const realmrun_move_cost_table *t,
                                               realmrun_move_type mt,
                                               unsigned sx, unsigned sy,
                                               uint32_t max_cost,
                                               realmrun_path_scratch *scratch,
                                               realmrun_path_flood *out);

/* Fog, occupancy and turn-aware flood. Scratch must accommodate the largest
 * finite terrain/unknown step plus max(turn_budget, turn_max_mp), with a
 * minimum step of 1 when turn-aware. max_cost == 0 is uncapped. */
realmrun_err realmrun_path_flood_fog_blocked_turn_scratch(
    const realmrun_map *m, const realmrun_move_cost_table *t,
    realmrun_move_type mt, int slot0_mode,
    realmrun_tile_explored_fn is_explored, const void *explored_ctx,
    uint16_t unk_cost, realmrun_tile_explored_fn is_blocked,
    const void *blocked_ctx, realmrun_tile_blocked_fn is_turn_blocked,
    const void *turn_blocked_ctx, uint32_t turn_budget, uint32_t turn_max_mp,
    unsigned sx, unsigned sy, uint32_t max_cost,
    realmrun_path_scratch *scratch, realmrun_path_flood *out);

/* Reconstructs the least-cost route from the flood source to (dx,dy) out of a
 * completed flood (`fl`, from realmrun_path_flood_scratch). On success fills
 * `out[0..*out_len)` with the tile sequence SOURCE..DEST inclusive and `*out_cost`
 * (optional) with the total enter cost. Byte-identical to the route
 * realmrun_path_find_scratch would return for (source, dst):
 * REALMRUN_E_NOT_FOUND if the destination was not reached within the flood's cap,
 * REALMRUN_E_OVERRUN if the route needs more than `out_cap` points (nothing is
 * written past the cap), REALMRUN_E_INVALID on NULL args or an out-of-map
 * destination, REALMRUN_OK otherwise. */
realmrun_err realmrun_path_flood_route(const realmrun_path_flood *fl,
                                       unsigned dx, unsigned dy,
                                       realmrun_point *out, size_t out_cap,
                                       size_t *out_len, uint32_t *out_cost);

/* Computes the reachable set from (sx,sy) for move type `mt` within `budget`
 * move points. `out_reachable` (width*height bytes, index y*width+x) is set to 1
 * for every in-map tile reachable within budget (the start tile included), else
 * 0. `out_dist` (optional, width*height uint32) gets each tile's least cost, or
 * UINT32_MAX if unreachable within budget. REALMRUN_E_INVALID on bad args,
 * REALMRUN_E_NOMEM on allocation failure. */
realmrun_err realmrun_reachable(const realmrun_map *m,
                                const realmrun_move_cost_table *t,
                                realmrun_move_type mt,
                                unsigned sx, unsigned sy,
                                uint32_t budget,
                                uint8_t *out_reachable, uint32_t *out_dist);

/* Turn-limited path splitting. Walks `path[0..len)` (as produced by
 * realmrun_path_find) spending at most `budget` move points this turn, and
 * returns the number of path POINTS the stack can occupy by turn end (>=1: it
 * always keeps the start). A step is taken only if its full enter cost fits in
 * the remaining budget (no fractional tiles). Call repeatedly from each reached
 * point with the next turn's budget to split a long path across turns. */
size_t realmrun_path_turn_reach(const realmrun_map *m,
                                const realmrun_move_cost_table *t,
                                realmrun_move_type mt,
                                const realmrun_point *path, size_t len,
                                uint32_t budget);

size_t realmrun_path_turn_reach_slot0(const realmrun_map *m,
                                      const realmrun_move_cost_table *t,
                                      realmrun_move_type mt,
                                      const realmrun_point *path, size_t len,
                                      uint32_t budget);

#endif
