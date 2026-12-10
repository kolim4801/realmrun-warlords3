/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_CITY_H
#define REALMRUN_CITY_H

#include <stddef.h>
#include <stdint.h>
#include "error.h"
#include "codepatch.h" /* W3CP fix switches (F-13 city income / production bonus) */
#include "records.h"  /* realmrun_arm (.ARM build-turns/cost/move adapter) */
#include "scenario.h" /* realmrun_placement(_table), REALMRUN_SCN_NAME */
#include "stack.h"    /* produced units land in a stack pool */

/* Runtime city table and production model (T-M4-05, docs/FORMATS.md
 * §"Movement, city and side fields (S-M4-01d)" + §"CITY.DAT — city placements").
 * Pure C11, no SDL, no heap: a fixed city array lives in one caller-owned struct.
 *
 * A city is built from a parsed CITY.DAT record (scenario.h): the measured
 * economy/production fields are at fixed offsets in the 208-byte record —
 *   defence @160 (base 100), size/level tier @166 (0..3), gold/income @167,
 *   graphic style @168 (0..3, indexes the 4 MISC city-style tags), owner @169
 *   (0 = neutral, else a side id), and up to four NUL-terminated produced
 *   army-type name tags packed into @170..205.
 * The flavour-text region @16..159 and the opaque cells (@128..159, @159 mana
 * tier, @206) are left untouched — S-M4-01d marks them (?).
 *
 * Production economy. The per-army-type BUILD COST and BUILD TURNS are NOT in
 * the measured data (S-M4-01d leaves them (?)); they are resolved through an
 * injected realmrun_unit_lookup callback, with realmrun_unit_spec_neutral() a
 * documented NEUTRAL placeholder — invented uniform numbers, explicitly NOT the
 * original Warlords values — so no original balance number is ever hard-coded. */

/* (?) Max produced army-type tags per city: four, per the editor (S-M4-01d). */
#define REALMRUN_CITY_PROD_SLOTS 4

/* Army-type name-tag width (short NUL-terminated tag; measured name len <= 15). */
#define REALMRUN_CITY_TAG_MAX 16

/* (?) Fixed city-table bound. Measured max is 80 cities/scenario; 256 is a
 * placeholder headroom, not a measured cap. */
#define REALMRUN_CITY_POOL 256

/* Measured CITY.DAT record field offsets (S-M4-01d), within the 208-byte record
 * (REALMRUN_CITY_STRIDE). x@162 / y@164 are already exposed by scenario.h. */
#define REALMRUN_CITY_OFF_DEFENCE 160
#define REALMRUN_CITY_OFF_LEVEL   166
#define REALMRUN_CITY_OFF_INCOME  167
#define REALMRUN_CITY_OFF_STYLE   168
#define REALMRUN_CITY_OFF_OWNER   169
#define REALMRUN_CITY_OFF_PROD    170 /* first produced-army tag */
#define REALMRUN_CITY_PROD_END    206 /* production tags live in [170, 206) */
#define REALMRUN_CITY_STYLE_MAX   4   /* @168 must be < 4 (indexes 4 MISC tags) */

/* Owner byte 0 = neutral (S-M4-01d); player side ids are the nonzero owners. */
#define REALMRUN_SIDE_NEUTRAL 0

/* ------------------------------------------------------------------ */
/* Production cost/turns lookup (the (?) numbers, injected).            */
/* ------------------------------------------------------------------ */

/* What a produced army-type tag costs and how it enters the map. All four fields
 * are (?) in S-M4-01d; a caller supplies them (from a rules table, once the
 * encoding is confirmed) or uses the neutral placeholder below. */
typedef struct {
    uint16_t gold_cost;   /* treasury charged when the unit is delivered */
    uint16_t build_turns; /* turns to produce one unit (clamped to >= 1) */
    uint16_t move_max;    /* produced unit's per-turn move allowance */
    int      move_type;   /* realmrun_move_type the unit stacks/travels as */
} realmrun_unit_spec;

/* Resolve the spec for army-type `army_tag` (the NUL-terminated production tag).
 * `out` is always filled. */
typedef void (*realmrun_unit_lookup)(const char *army_tag,
                                     realmrun_unit_spec *out, void *user);

/* Neutral placeholder lookup: every tag costs REALMRUN_PROD_GOLD, takes
 * REALMRUN_PROD_TURNS and spawns a LAND unit with REALMRUN_PROD_MOVE move points.
 * These are invented placeholders, NOT the original Warlords production numbers
 * (S-M4-01d leaves the per-type cost/turns (?)). `user` is ignored. */
void realmrun_unit_spec_neutral(const char *army_tag,
                                realmrun_unit_spec *out, void *user);
#define REALMRUN_PROD_GOLD  10u
#define REALMRUN_PROD_TURNS 2u
#define REALMRUN_PROD_MOVE  2u

/* W3CP-aware `.ARM` -> `realmrun_unit_spec` adapter ("Warlords III Code Patch
 * by trixy", F-20 `production-time`, S-M5-W3CP-b Q7): populates `gold_cost`
 * (`u16@0xe2`, fallback `REALMRUN_PROD_GOLD` if 0), `move_max` (`u8@0x9b`
 * `stats[2]`, fallback `REALMRUN_PROD_MOVE` if 0), and `build_turns` from
 * `u8@0x9d` (`stats[4]`, fallback `REALMRUN_PROD_TURNS` if 0) transformed via
 * `realmrun_codepatch_arm_build_turns(cfg, raw_build_turns)` (skipped when
 * `arm->f20_applied` is set by `realmrun_arm_read_cfg`, preventing a double
 * `+1`) and floored to `realmrun_codepatch_min_production_time(cfg)`. */
void realmrun_unit_spec_from_arm(const realmrun_arm *arm,
                                 const realmrun_codepatch *cfg,
                                 realmrun_unit_spec *out);

/* ------------------------------------------------------------------ */
/* City + city table                                                   */
/* ------------------------------------------------------------------ */

typedef struct {
    char     name[REALMRUN_SCN_NAME + 1]; /* NUL-terminated (from the placement) */
    uint16_t x, y;      /* tile coordinate (@162 / @164) */
    int      side;      /* owner (@169): REALMRUN_SIDE_NEUTRAL or a side id */
    uint8_t  level;     /* size/level tier (@166), 0..3 */
    uint8_t  defence;   /* defence percentage (@160), base 100 */
    uint8_t  income;    /* gold per turn (@167) */
    uint8_t  style;     /* graphic style (@168), 0..3 */
    int      prod_count; /* produced army-type tags, 0..REALMRUN_CITY_PROD_SLOTS */
    char     prod[REALMRUN_CITY_PROD_SLOTS][REALMRUN_CITY_TAG_MAX];
    /* production state */
    int      selected;   /* selected production slot, or -1 for none */
    int      turns_left; /* turns remaining on the selected unit (0 = ready) */
    int      vector_to;  /* city index production is vectored to, or -1 (none) */
    uint8_t  razed;      /* 1 when permanently razed to rubble (S-M4-02) */
} realmrun_city;

typedef struct realmrun_city_table {
    int           count;
    realmrun_city cities[REALMRUN_CITY_POOL];
} realmrun_city_table;

/* Parse one 208-byte CITY.DAT record's economy/production fields into `out`,
 * taking name/x/y from the placement layer (scenario.h). `raw` must point at the
 * full REALMRUN_CITY_STRIDE-byte record.
 *
 * REALMRUN_E_INVALID if style @168 >= 4 (no matching MISC city style), if a
 * production tag has no NUL inside [170, 206), or if a fifth tag begins before
 * offset 206 (the S-M4-01d negative cases). On error `out` is left zeroed. */
realmrun_err realmrun_city_from_record(const uint8_t *raw, const char *name,
                                       uint16_t x, uint16_t y,
                                       realmrun_city *out);

/* Build a runtime city table from the parsed scenario CITY placement table.
 * Each record is parsed with realmrun_city_from_record. REALMRUN_E_INVALID if
 * `cities` is NULL; REALMRUN_E_OVERRUN if count > REALMRUN_CITY_POOL; the parse
 * error of the first bad record otherwise. On error `t->count` is 0. */
realmrun_err realmrun_city_table_build(realmrun_city_table *t,
                                       const realmrun_placement_table *cities);

/* Borrowed pointer to city `i`, or NULL if out of range. */
realmrun_city *realmrun_city_at(realmrun_city_table *t, int i);
const realmrun_city *realmrun_city_at_const(const realmrun_city_table *t, int i);

/* Change a city's owner and reset its production (the new owner must re-select):
 * selected = -1, turns_left = 0. No-op on a NULL city. */
void realmrun_city_capture(realmrun_city *c, int new_side);

/* Permanently raze a city to neutral scorched rubble: sets razed = 1, side = 0,
 * level = 0, income = 0, defence = 0, prod_count = 0, selected = -1,
 * turns_left = 0, vector_to = -1. No-op on a NULL city. */
void realmrun_city_raze(realmrun_city *c);

/* Select production slot `slot` (0..prod_count-1); loads the build timer from
 * `lookup` (NULL => the neutral placeholder). `slot` < 0 cancels production.
 * REALMRUN_E_INVALID on a NULL city or a slot >= prod_count. */
realmrun_err realmrun_city_select(realmrun_city *c, int slot,
                                  realmrun_unit_lookup lookup, void *user);

/* W3CP-aware production selection ("Warlords III Code Patch by trixy", F-20
 * `production-time`): as realmrun_city_select, then clamps `c->turns_left` up
 * to `realmrun_codepatch_min_production_time(cfg)` (`2` when F-20 is active,
 * `1` in vanilla / NULL `cfg`). */
realmrun_err realmrun_city_select_cfg(realmrun_city *c, int slot,
                                      realmrun_unit_lookup lookup, void *user,
                                      const realmrun_codepatch *cfg);

/* Advance the selected unit's build by one turn. Returns 1 when a unit is READY
 * to deliver this turn (turns_left reached 0, including a unit held ready from a
 * prior turn), else 0. Does not spawn or restart — the caller (game.c) delivers
 * and restarts so it can gate delivery on the treasury. No-op (returns 0) if
 * nothing is selected or `c` is NULL. */
int realmrun_city_tick(realmrun_city *c);

/* Restart the build timer for the currently selected slot (continuous
 * production): turns_left = max(1, lookup build_turns). No-op if nothing is
 * selected. */
void realmrun_city_restart(realmrun_city *c, realmrun_unit_lookup lookup, void *user);

/* Spawn one unit of the selected army type into `pool` at the city tile: it
 * merges into a friendly same-move-type non-full stack already standing there,
 * else starts a new stack on the city tile (the pool allows several stacks per
 * tile, so the unit always lands on the city — a true adjacent-tile placement is
 * a (?) left for later). The unit's move_max/move_type come from `lookup` (NULL
 * => neutral) and its opaque `kind` tag is the selected slot index. Returns the
 * stack index (>=0) or -1 if nothing is selected, the pool is full, or the
 * target stack is full. */
int realmrun_city_spawn(const realmrun_city *c, realmrun_stack_pool *pool,
                        realmrun_unit_lookup lookup, void *user);

/* ------------------------------------------------------------------ */
/* W3CP F-13 (group `city`): level income scale + L2/L3 production bonus */
/* ------------------------------------------------------------------ */

/* Produced-army bonuses (spec S-M5-W3CP F-13, reimplemented W3CP constants):
 * a level-2 city gives +4 move; a level-3 city +4 move and +1 hits. */
#define REALMRUN_CITY_L2_MOVE_BONUS 4u
#define REALMRUN_CITY_L3_MOVE_BONUS 4u
#define REALMRUN_CITY_L3_HITS_BONUS 1u

/* F-13: a city's per-turn income scaled by its level under `cfg`. Level 1/2/3 ->
 * x0.5 / x1.0 / x1.5; any other level (0 or >3, which the spec does not define)
 * -> x1.0, a documented engine choice. Returns the raw income unchanged when F-13
 * is inactive (`cfg` NULL or the fix off) -- vanilla, level-independent income.
 * The x0.5 / x1.5 rounding is spec-open (?): realmrun rounds HALF UP in one place
 * (codepatch_scale_half_up in city.c); see HANDOFF-LOG. */
int32_t realmrun_city_income_scaled(const realmrun_city *c,
                                    const realmrun_codepatch *cfg);

/* F-13: the produced-army bonus for a city of `level` under `cfg`. A level-2 city
 * -> *move_bonus = 4; a level-3 city -> *move_bonus = 4, *hits_bonus = 1; other
 * levels and an inactive F-13 -> 0/0. Either out pointer may be NULL. */
void realmrun_city_prod_bonus(uint8_t level, const realmrun_codepatch *cfg,
                              uint16_t *move_bonus, uint16_t *hits_bonus);

/* As realmrun_city_spawn, but applies the F-13 produced-army bonuses for
 * the city level under `cfg` (NULL `cfg` / inactive F-13 => no bonus,
 * identical to realmrun_city_spawn): +move on the delivered unit allowance
 * AND the level-3 +1-hits bonus stored on the unit
 * (realmrun_unit.hits_bonus), which combat resolves via
 * realmrun_game_combat_unit_for_unit -- see HANDOFF-LOG. */
int realmrun_city_spawn_boosted(const realmrun_city *c, realmrun_stack_pool *pool,
                                realmrun_unit_lookup lookup, void *user,
                                const realmrun_codepatch *cfg);

/* As realmrun_city_restart, but applies the W3CP F-20 (group `production-time`,
 * default OFF) minimum production time to the reloaded build timer: the timer is
 * floored to 2 turns when F-20 is active, else the vanilla 1 (realmrun_city_restart
 * already never drops below 1). NULL `cfg` / inactive F-20 is byte-for-byte
 * realmrun_city_restart. This is the single wiring point for F-20's 2-turn
 * minimum (one realmrun_codepatch_clamp_production_time call); the initial
 * realmrun_city_select path is left vanilla by design -- see HANDOFF-LOG. */
void realmrun_city_restart_timed(realmrun_city *c, realmrun_unit_lookup lookup,
                                 void *user, const realmrun_codepatch *cfg);

/* ------------------------------------------------------------------ */
/* City operations (P1-CITY-OPS): level upgrade, production-slot        */
/* purchase, vectoring and the capture dispositions occupy / pillage /  */
/* sack (FORMATS.md S-M4-02 "Production choices, city upgrades, raze/   */
/* rebuild & vectoring" + "Capture disposition -- occupy, pillage,      */
/* sack, raze").                                                       */
/* ------------------------------------------------------------------ */

/* Capture disposition offered when a side takes an enemy city (occupy, pillage,
 * sack, or permanent raze to rubble). */
typedef enum {
    REALMRUN_CAPTURE_OCCUPY  = 0, /* plain transfer (as realmrun_city_capture) */
    REALMRUN_CAPTURE_PILLAGE = 1, /* income penalty, no windfall */
    REALMRUN_CAPTURE_SACK    = 2, /* one-time gold windfall + income penalty */
    REALMRUN_CAPTURE_RAZE    = 3  /* windfall + permanent destruction + diplo ire */
} realmrun_capture_disposition;

/* (?) Pillaged/sacked city income penalties are code constants outside .rul
 * (S-M4-02); realmrun's documented engine choice: the penalty HALVES the
 * city income (rounded down), cumulative across pillage and sack. No-op on a
 * NULL city. */
void realmrun_city_pillage(realmrun_city *c);

/* (?) Sack windfall: REALMRUN_CITY_SACK_INCOME_MULT x the city income at
 * capture time (invented multiplier, NOT an original balance number), then
 * the pillage penalty applies. `out_gold` (optional) receives the windfall
 * actually granted. No-op on a NULL city. */
#define REALMRUN_CITY_SACK_INCOME_MULT 2
void realmrun_city_sack(realmrun_city *c, int32_t *out_gold);

/* Upgrade the size/level tier 1 -> 2 -> 3. No-op on level 0 (ruin sites
 * cannot upgrade) and level 3 (max tier). The [BUILDING] BuildLevel2 /
 * BuildLevel3 gold costs are charged by the game layer
 * (realmrun_game_upgrade_city), not here. */
void realmrun_city_upgrade(realmrun_city *c);

/* Restore a razed city for side >= 1. An empty production list requires a
 * valid fallback tag. Invalid input leaves the city unchanged. */
realmrun_err realmrun_city_rebuild(realmrun_city *c, int side, const char *fallback_tag);

/* Add 100 defence up to 255. No-op on NULL or razed cities. */
void realmrun_city_upgrade_walls(realmrun_city *c);

/* Buy a NEW production slot: appends `army_tag` when the city has a free
 * slot (prod_count < REALMRUN_CITY_PROD_SLOTS) and does not already produce
 * that tag. REALMRUN_E_INVALID on a NULL city / tag, a full slot table or a
 * duplicate tag. The purchase price is charged by the game layer. */
realmrun_err realmrun_city_buy_prod_slot(realmrun_city *c, const char *army_tag);

/* Vectoring: route city `from`'s produced units to city `to`'s tile (both
 * must already belong to the same non-neutral side; the produced unit then
 * merges into / starts a stack on the destination tile). `to` < 0 clears
 * the route. REALMRUN_E_INVALID on a NULL table or bad indices; on a `to`
 * city owned by a different (or neutral) side. Vectoring limits are code
 * constants outside .rul (?) -- realmrun allows one route per city, no
 * transit delay (documented engine choice). */
realmrun_err realmrun_city_set_vector(realmrun_city_table *t, int from, int to);

/* As realmrun_city_spawn_boosted, but the unit is delivered on `dest`'s tile
 * (the vectoring target) instead of the producing city's tile; a NULL `dest`
 * (or dest == c) is byte-for-byte realmrun_city_spawn_boosted. The F-13
 * produced-army bonus still comes from the PRODUCING city's level. */
int realmrun_city_spawn_vectored(const realmrun_city *c, const realmrun_city *dest,
                                 realmrun_stack_pool *pool,
                                 realmrun_unit_lookup lookup, void *user,
                                 const realmrun_codepatch *cfg);

#endif
