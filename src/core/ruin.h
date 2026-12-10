/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_RUIN_H
#define REALMRUN_RUIN_H

#include "codepatch.h" /* W3CP F-19 SageMapSize + F-20 ally/merc reward points */
#include "error.h"
#include "rng.h"   /* all randomness flows through the deterministic RNG */
#include "rules.h" /* [SEARCHING] reward dice + [QUESTS] switches (S-M5-01) */

/* Deterministic ruin-search and quest outcome resolver (T-M5-03, MASTER-PLAN
 * T-M5-03). Pure C11, no SDL, NO heap: every buffer is caller-owned. All
 * randomness flows through rng.h, so a given seed + RNG state reproduce the
 * exact same outcome on x86_64 and arm64. NO city/game coupling: the resolver
 * returns a typed result and never touches the map, a side or a stack (the game
 * hook that applies gold/allies/items comes later).
 *
 * ========================= WHAT THE SPEC PROVES ==========================
 * FORMATS.md §"Rules semantics (S-M5-01)" [SEARCHING] proves the reward DICE
 * for a ruin - RuinGold{Normal,AGrade}, RuinMana{Normal,AGrade},
 * RuinAllies{Normal,AGrade} (and RuinSageGemValue / RuinSageMapSize, not in
 * this first slice) - the two-regime SEARCH-SUCCESS gate
 * (EarlyBaseSuccessChance while turn <= EarlyBaseSuccessTurn, then
 * BaseSuccessChance) - and that "with multiple rewards the engine picks one at
 * random". W3CP F-20 (FORMATS.md Q7) proves the 3x5 ally/merc reward-point
 * table whose 5 columns index the .rul relative tiers VeryLow..VeryHigh (so
 * [ALLIES] HeroAllyNumbers selects the ally-budget column). It does NOT prove
 * which outcome is picked (the weighting), what a FAILED search does, which of
 * the 3 F-20 rows is the allies row, or the rule that makes a ruin "normal"
 * vs "A-grade".
 *
 * So the reward MAGNITUDES and the success GATE below come from the loaded
 * rules' real [SEARCHING]/[ALLIES] keys (the spec linkage, rolled through
 * rng.h); the outcome SELECTION is a weighted table whose weights are NEUTRAL
 * PLACEHOLDERS marked `(?)`, and the ruin grade is a caller INPUT (its
 * selection rule is `(?)`). Swap the weights for the measured distribution at
 * L3 Proton+Frontier quest/ruin parity; the table-driven resolver stays. */

/* The reward-quality grade of a ruin. The rule that assigns a grade is `(?)`
 * (S-M5-01), so the caller supplies it. */
typedef enum {
    REALMRUN_RUIN_NORMAL = 0,
    REALMRUN_RUIN_AGRADE = 1,
} realmrun_ruin_grade;

/* The outcome kinds a ruin search can yield. GOLD/MANA/ALLY carry a magnitude
 * rolled from the matching [SEARCHING] dice key; ITEM signals the caller should
 * grant an item (the item choice is the caller's, no coupling here); DEATH =
 * the guardian killed the searcher; NOTHING = an empty/failed search. Keep
 * NOTHING first so the enum doubles as a weight-table index. */
typedef enum {
    REALMRUN_RUIN_NOTHING = 0,
    REALMRUN_RUIN_GOLD,
    REALMRUN_RUIN_MANA,
    REALMRUN_RUIN_ALLY,
    REALMRUN_RUIN_ITEM,
    REALMRUN_RUIN_DEATH,
    REALMRUN_RUIN_KIND_COUNT, /* number of outcome kinds (table length) */
} realmrun_ruin_outcome_kind;

/* The outcome-selection weight table: one non-negative weight per kind. A
 * caller may supply its own (pluggable, like the combat modifier pipeline);
 * realmrun_ruin_table_neutral() returns the documented `(?)` placeholder. */
typedef struct {
    int weight[REALMRUN_RUIN_KIND_COUNT];
} realmrun_ruin_table;

/* A resolved outcome. `amount` carries the rolled magnitude for GOLD (gold),
 * MANA (mana) and ALLY (ally count); it is 0 for ITEM/DEATH/NOTHING. */
typedef struct {
    realmrun_ruin_outcome_kind kind;
    long                       amount;
} realmrun_ruin_result;

/* The neutral placeholder weight table `(?)` - deliberately round, obviously
 * synthetic weights (a search mostly yields gold/allies, rarely an item, and
 * can occasionally kill the searcher or find nothing), NOT measured odds. In
 * the two-stage search resolver below the DEATH weight is inert (death comes
 * from the measured success gate); it stays reachable here for the legacy
 * single-stage roll and for caller-supplied tables. */
realmrun_ruin_table realmrun_ruin_table_neutral(void);

/* Resolve one ruin search. Draws a weighted outcome from `table` via `rng`,
 * then for GOLD/MANA/ALLY rolls the matching [SEARCHING] dice key (normal vs
 * A-grade per `grade`) from `rules` - a MISSING key (neutral 0d0+0 placeholder)
 * or NULL `rules` yields amount 0. `table` NULL uses the neutral table.
 * REALMRUN_E_INVALID on NULL `rng`/`out` or a table whose weights sum to <= 0. */
realmrun_err realmrun_ruin_resolve(const realmrun_ruin_table *table, realmrun_ruin_grade grade,
                                   const realmrun_rules *rules, realmrun_rng *rng,
                                   realmrun_ruin_result *out);

/* W3CP F-19 (`map-view`, "Warlords III Code Patch by trixy", S-M5-W3CP F-19):
 * effective `RuinSageMapSize` tier for a ruin sage map-reveal under `rules` and
 * `cfg`. Reads `rules->searching.ruinsagemapsize` (defaulting to
 * `REALMRUN_TIER_AVERAGE` when `rules` is NULL or `ruinsagemapsize` is not OK)
 * and passes it through `realmrun_codepatch_sage_map_size(cfg, raw_tier)`
 * (`REALMRUN_TIER_VERYHIGH` when F-19 is active; `raw_tier` when off/NULL). */
realmrun_tier realmrun_ruin_sage_tier(const realmrun_rules *rules,
                                      const realmrun_codepatch *cfg);

/* Map a resolved `RuinSageMapSize` tier (`realmrun_ruin_sage_tier(rules, cfg)`)
 * to a tile fog-reveal radius: `UNSET->0, VERYLOW->1, LOW->2, AVERAGE->3,
 * HIGH->4, VERYHIGH->6` (own clean-room radius ladder `(?)`). */
unsigned realmrun_ruin_sage_radius(const realmrun_rules *rules,
                                   const realmrun_codepatch *cfg);

/* W3CP F-20 (`production-time`, default OFF, "Warlords III Code Patch by
 * trixy", S-M5-W3CP-b Q7): ally/mercenary reward point budget for `(difficulty,
 * col)` (`difficulty` in `0..2` = Knight/Lord/Warlord, `col` in `0..7` where
 * `0..4` index `.rul` tiers `VeryLow..VeryHigh`) via
 * `realmrun_codepatch_reward_points(cfg, difficulty, col)`, and the resulting
 * ally unit count for a unit of `unit_point_cost` points (`pts / unit_point_cost`,
 * 0 if either is <= 0). */
int realmrun_ruin_reward_points(const realmrun_codepatch *cfg,
                                int difficulty, int col);
int realmrun_ruin_allies_for_budget(const realmrun_codepatch *cfg,
                                    int difficulty, int col,
                                    int unit_point_cost);

/* W3CP-aware ruin resolver: when `cfg` is NULL or F-20 (`production-time`) is
 * disabled, behaves identically to `realmrun_ruin_resolve`. When F-20 is
 * active, `out->kind == REALMRUN_RUIN_ALLY`, and `unit_point_cost > 0`,
 * computes the point-budgeted ally cap `pts / unit_point_cost` from
 * `realmrun_codepatch_reward_points(cfg, difficulty, reward_col)` (when
 * `pts >= 0`) and clamps `out->amount` to `cap` (including `cap == 0`, or
 * filling `out->amount = cap` when `rules` had no `RuinAllies*` dice). */
realmrun_err realmrun_ruin_resolve_cfg(const realmrun_ruin_table *table,
                                       realmrun_ruin_grade grade,
                                       const realmrun_rules *rules,
                                       const realmrun_codepatch *cfg,
                                       int difficulty, int reward_col,
                                       int unit_point_cost,
                                       realmrun_rng *rng,
                                       realmrun_ruin_result *out);

/* --------------------- measured search gate (P1) ------------------------- */

/* The MEASURED [SEARCHING] search-success chance in % for a search on turn
 * `turn` (1-based): EarlyBaseSuccessChance while `turn <=
 * EarlyBaseSuccessTurn` (the early window applies only when that key is OK;
 * without it every turn uses the base chance), else BaseSuccessChance;
 * clamped to 0..100. When `rules` is NULL or either chance key is MISSING the
 * neutral placeholder is 100 - a rules-less search never fails - so legacy
 * callers keep the single-stage behaviour (?) . */
int realmrun_ruin_success_chance(const realmrun_rules *rules, int turn);

/* The F-20 ally-budget table column (0..4) selected by the MEASURED [ALLIES]
 * HeroAllyNumbers tier (VeryLow=0 .. VeryHigh=4; FORMATS.md Q7: the 3x5
 * reward table's 5 columns index the .rul relative tiers). 0 (VeryLow) when
 * `rules` is NULL or the key is MISSING/not a tier (?) . */
int realmrun_ruin_ally_reward_col(const realmrun_rules *rules);

/* Two-stage ruin-search resolver driven by the measured [SEARCHING] data:
 *   1. success gate - realmrun_ruin_success_chance(rules, turn); a chance of
 *      0 fails (and 100 passes) WITHOUT drawing from `rng`; anything in
 *      between draws one uniform 1..100. A failed gate yields DEATH (the
 *      guardian is the only proven failure agent; whether the original can
 *      also fail harmlessly is (?)).
 *   2. on success - one weighted pick over the table's non-DEATH kinds (a
 *      surviving searcher cannot draw the guardian), then the same
 *      grade-keyed [SEARCHING] dice magnitude as realmrun_ruin_resolve, and
 *      the same F-20 ally cap as realmrun_ruin_resolve_cfg but with the
 *      column MEASURED via realmrun_ruin_ally_reward_col(rules) and the row
 *      fixed to 0 (which of the 3 rows is the allies row is (?), Q7).
 * When the rules carry NO success keys (or `rules` is NULL) the gate is
 * bypassed and stage 2 runs the LEGACY full-table pick including the DEATH
 * weight - bit-identical to realmrun_ruin_resolve_cfg with the same seed,
 * `difficulty` 0 and `reward_col` = realmrun_ruin_ally_reward_col(rules).
 * REALMRUN_E_INVALID on NULL `rng`/`out`, or a table whose non-DEATH weights
 * sum to <= 0 while the gate is active and passes. */
realmrun_err realmrun_ruin_resolve_search(const realmrun_ruin_table *table,
                                          realmrun_ruin_grade grade,
                                          const realmrun_rules *rules,
                                          const realmrun_codepatch *cfg,
                                          int turn, int unit_point_cost,
                                          realmrun_rng *rng,
                                          realmrun_ruin_result *out);

/* ------------------------------- quests ---------------------------------- */

/* The three quest difficulty bands gated by the [QUESTS] *Quests switches. */
typedef enum {
    REALMRUN_QUEST_EASY,
    REALMRUN_QUEST_AVERAGE,
    REALMRUN_QUEST_HARD,
} realmrun_quest_difficulty;

/* Whether the [QUESTS] switch for `difficulty` is On in the loaded rules
 * (EasyQuests / AverageQuests / HardQuests). 0 when `rules` is NULL or the key
 * is MISSING/Off. */
int realmrun_quest_enabled(const realmrun_rules *rules, realmrun_quest_difficulty difficulty);

/* The hero XP a quest of `difficulty` awards, read from the loaded [HEROES]
 * XPFor{Easy,Average,Hard}Quest key (the real spec linkage; the hero applies it
 * via realmrun_hero_gain_xp). 0 when `rules` is NULL or the key is MISSING.
 * Quest *reward* magnitudes (gold/hunt dice) are not in the .rul (W3CP F-17) →
 * `(?)`, resolved outside this function. */
long realmrun_quest_xp(const realmrun_rules *rules, realmrun_quest_difficulty difficulty);

#endif
