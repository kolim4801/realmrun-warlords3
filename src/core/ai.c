/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "ai.h"

#include <limits.h>
#include <stdlib.h> /* malloc/free (allocating fallback when no scratch) */
#include <string.h> /* memcpy */

#include "codepatch_misc.h" /* W3CP F-07 AI hero upgrade weight helpers */
#include "codepatch.h"       /* W3CP F-03 gate (diplomacy-mod) in the diplo policy */

static int ai_ci_eq(const char *a, const char *b)
{
    while (*a && *b) {
        unsigned char ca = (unsigned char)*a++;
        unsigned char cb = (unsigned char)*b++;
        if (ca >= 'A' && ca <= 'Z') ca = (unsigned char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (unsigned char)(cb - 'A' + 'a');
        if (ca != cb) return 0;
    }
    return *a == '\0' && *b == '\0';
}

static uint16_t ai_tile_cost(const realmrun_move_cost_table *t,
                             realmrun_move_type mt, const realmrun_map *m,
                             unsigned x, unsigned y, int use_slot0)
{
    return use_slot0 ? realmrun_move_tile_cost_slot0(t, mt, m, x, y)
                     : realmrun_move_tile_cost(t, mt, m, x, y);
}

static realmrun_err ai_path_flood(const realmrun_map *m,
                                  const realmrun_move_cost_table *t,
                                  realmrun_move_type mt,
                                  unsigned sx, unsigned sy,
                                  realmrun_path_scratch *sc,
                                  realmrun_path_flood *flood,
                                  int use_slot0)
{
    return use_slot0
               ? realmrun_path_flood_scratch_slot0(m, t, mt, sx, sy, 0, sc, flood)
               : realmrun_path_flood_scratch(m, t, mt, sx, sy, 0, sc, flood);
}

static size_t ai_turn_reach(const realmrun_map *m,
                            const realmrun_move_cost_table *t,
                            realmrun_move_type mt,
                            const realmrun_point *path, size_t len,
                            uint32_t budget, int use_slot0)
{
    return use_slot0
               ? realmrun_path_turn_reach_slot0(m, t, mt, path, len, budget)
               : realmrun_path_turn_reach(m, t, mt, path, len, budget);
}

/* Deterministic AI player (T-M6-03a..03f + T-M6-03 parity update consuming
 * FORMATS.md §"Original AI behaviour spec (S-M6-02)").
 * See ai.h for the full design note distinguishing S-M6-02 Medium/High-confidence
 * parity targets from documented `(?)` own choices (note: W3CP `F-07` hero
 * skill/spell upgrade weight helpers live in codepatch_misc.h). Production and
 * movement draw nothing from the rng; only a stack-vs-stack attack (through
 * realmrun_game_attack) consumes it, so a NULL rng
 * simply disables attacks (the stack reports `blocked` as before). */

int realmrun_ai_report_actions(const realmrun_ai_report *r)
{
    if (!r) return 0;
    return r->production_selected + r->stacks_moved + r->cities_captured +
           r->blocked + r->attacks;
}

static int clamp_difficulty(int d)
{
    if (d < REALMRUN_AI_DIFFICULTY_MIN) return REALMRUN_AI_DIFFICULTY_MIN;
    if (d > REALMRUN_AI_DIFFICULTY_MAX) return REALMRUN_AI_DIFFICULTY_MAX;
    return d;
}

int realmrun_ai_neutral_task_cap(int difficulty)
{
    int d = clamp_difficulty(difficulty);
    if (d == REALMRUN_AI_LEVEL_KNIGHT) return REALMRUN_AI_D1_NEUTRAL_TASK_CAP;
    if (d == REALMRUN_AI_LEVEL_LORD)   return REALMRUN_AI_D2_NEUTRAL_TASK_CAP;
    return REALMRUN_AI_D3_NEUTRAL_TASK_CAP;
}

int realmrun_ai_attack_strength_ratio(int difficulty)
{
    int d = clamp_difficulty(difficulty);
    if (d == REALMRUN_AI_LEVEL_KNIGHT) return REALMRUN_AI_D1_ATTACK_RATIO;
    if (d == REALMRUN_AI_LEVEL_LORD)   return REALMRUN_AI_D2_ATTACK_RATIO;
    return REALMRUN_AI_D3_ATTACK_RATIO;
}

/* Cost of the army-type tag in production slot `slot`, via the game's
 * production spec resolution (`g->lookup`, else `g->arms`, else neutral). */
static uint16_t slot_gold_cost(const realmrun_game *g, const realmrun_city *c, int slot)
{
    realmrun_unit_spec spec;
    realmrun_game_unit_spec(g, c->prod[slot], slot, &spec);
    return spec.gold_cost;
}

/* Choose a production slot for a city: cheapest tag (difficulty 1/2) or most
 * expensive (difficulty 3); ties keep the lowest slot. -1 if the city builds
 * nothing. */
static int pick_production_slot(const realmrun_game *g, const realmrun_city *c, int difficulty)
{
    int best = -1;
    uint16_t best_cost = 0;
    int best_score = -1;
    const int tactical = (g && (g->arms != NULL || g->lookup != NULL));

    for (int s = 0; s < c->prod_count; s++) {
        if (!(tactical && difficulty >= 2)) {
            uint16_t cost = slot_gold_cost(g, c, s);
            if (best < 0) { best = s; best_cost = cost; continue; }
            if (difficulty >= 3) { if (cost > best_cost) { best = s; best_cost = cost; } }
            else                 { if (cost < best_cost) { best = s; best_cost = cost; } }
            continue;
        }
        realmrun_unit_spec spec;
        realmrun_game_unit_spec(g, c->prod[s], s, &spec);
        int str = REALMRUN_GAME_UNIT_STRENGTH;
        int hits = REALMRUN_GAME_UNIT_HITS;
        if (g->arms && g->arm_count > 0 && c->prod[s][0]) {
            for (size_t k = 0; k < g->arm_count; k++) {
                if (ai_ci_eq(g->arms[k].id, c->prod[s]) ||
                    ai_ci_eq(g->arms[k].name, c->prod[s])) {
                    if (g->arms[k].stats[REALMRUN_ARM_STAT_STRENGTH] > 0)
                        str = (int)g->arms[k].stats[REALMRUN_ARM_STAT_STRENGTH];
                    if (g->arms[k].stats[REALMRUN_ARM_STAT_HITS] > 0)
                        hits = (int)g->arms[k].stats[REALMRUN_ARM_STAT_HITS];
                    break;
                }
            }
        }
        int turns = spec.build_turns > 0 ? (int)spec.build_turns : 1;
        int mv = (int)spec.move_max;
        if (mv <= 0) mv = 12;
        int score = (str * 4 + hits * 6 + mv / 3) * 10 / turns;
        if (spec.move_type == REALMRUN_MOVE_FLYING)
            score += 8;
        if (c->side >= 1 && c->side < g->side_count &&
            (int32_t)spec.gold_cost > g->sides[c->side].treasury + (int32_t)c->income * 2) {
            score /= 2;
        }
        if (best < 0 || score > best_score) {
            best = s;
            best_score = score;
        }
    }
    return best;
}

/* Diplomacy hostility check: neutral stays hostile regardless of relations;
 * when diplo is non-NULL, only WAR sides are hostile (Target 5). */
static int side_is_hostile(const realmrun_diplo_state *diplo, int side, int other)
{
    return !diplo || other == REALMRUN_SIDE_NEUTRAL ||
           realmrun_diplo_relation_of(diplo, side, other) == REALMRUN_DIPLO_WAR;
}

/* Non-owned city filter (S-M6-02 §3 / §9 Targets 1 & 5): all AI levels 1..3
 * target hostile non-owned cities (neutral + enemy/WAR); neutral cities are
 * gated by `allow_neutral` so per-level neutral task caps differentiate
 * expansion pace across Knight (1), Lord (2), and Warlord (unlimited). */
static int city_is_target(const realmrun_city *c, int side, int allow_neutral,
                          const realmrun_diplo_state *diplo)
{
    if (!c || c->razed) return 0;
    if (c->side == side) return 0;
    if (c->side == REALMRUN_SIDE_NEUTRAL && !allow_neutral) return 0;
    return side_is_hostile(diplo, side, c->side);
}

/* 1 if a live stack NOT owned by `side` stands on (x,y) — a defended tile. */
static int tile_has_foreign_stack(const realmrun_game *g, int side, unsigned x, unsigned y)
{
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, i);
        if (s && s->side != side && s->x == x && s->y == y) return 1;
    }
    return 0;
}

static int ai_tile_has_visible_foreign_stack(const realmrun_game *g, int side, unsigned x, unsigned y)
{
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, i);
        if (s && s->side != side && s->x == x && s->y == y &&
            realmrun_game_stack_visible_to(g, s, side, 0)) return 1;
    }
    return 0;
}

static int ai_city_has_foreign_stack(const realmrun_game *g, int side, int city_idx)
{
    const realmrun_city *c = &g->cities.cities[city_idx];
    for (unsigned fy = c->y; fy <= c->y + 1u; fy++)
        for (unsigned fx = c->x; fx <= c->x + 1u; fx++)
            if (tile_has_foreign_stack(g, side, fx, fy))
                return 1;
    return 0;
}

static int ai_city_has_visible_foreign_stack(const realmrun_game *g, int side, int city_idx)
{
    const realmrun_city *c = &g->cities.cities[city_idx];
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, i);
        if (s && s->count > 0 && s->side != side &&
            s->x >= c->x && s->x <= c->x + 1u &&
            s->y >= c->y && s->y <= c->y + 1u &&
            realmrun_game_stack_visible_to(g, s, side, 0))
            return 1;
    }
    return 0;
}

static unsigned ai_chebyshev(unsigned x1, unsigned y1, unsigned x2, unsigned y2)
{
    unsigned dx = (x1 > x2) ? (x1 - x2) : (x2 - x1);
    unsigned dy = (y1 > y2) ? (y1 - y2) : (y2 - y1);
    return dx > dy ? dx : dy;
}

/* Own combat strength of a live stack: unit count x the game's neutral
 * placeholder per-unit strength (game.h). Compared against the defender's
 * strength times `realmrun_ai_attack_strength_ratio(difficulty)` (T-M6-03b +
 * S-M6-02 §3 / §9 Target 1). */
static int stack_combat_strength(const realmrun_stack *s)
{
    return (s ? s->count : 0) * REALMRUN_GAME_UNIT_STRENGTH;
}

/* First foreign defender, matching the attack bridge: strength if hostile,
 * -1 if diplomacy protects it, or 0 if none. */
static int foreign_stack_strength(const realmrun_game *g, int side, unsigned x, unsigned y,
                                  const realmrun_diplo_state *diplo)
{
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, i);
        if (s && s->side != side && s->x == x && s->y == y &&
            realmrun_game_stack_visible_to(g, s, side, 0))
            return side_is_hostile(diplo, side, s->side) ? stack_combat_strength(s) : -1;
    }
    return 0;
}

static int ai_effective_stack_strength(const realmrun_game *g, const realmrun_stack *s,
                                       int city_idx)
{
    if (!s || s->count <= 0) return 0;
    if (!g) return stack_combat_strength(s);
    int def_bonus = 0;
    if (city_idx >= 0 && city_idx < g->cities.count &&
        !g->cities.cities[city_idx].razed &&
        g->cities.cities[city_idx].side == s->side) {
        def_bonus = g->cities.cities[city_idx].defence / REALMRUN_COMBAT_PH_CITY_DIVISOR;
    }
    if (!g->arms && !g->lookup && !g->combat_lookup)
        return stack_combat_strength(s) + s->count * def_bonus;
    int total = 0;
    for (int u = 0; u < s->count; u++) {
        realmrun_combat_unit cu;
        realmrun_game_combat_unit_for_unit(g, &s->units[u], &cu);
        int hero_bonus = (s->units[u].kind >= REALMRUN_GAME_HERO_KIND_BASE) ? 3 : 0;
        total += cu.strength + cu.hits * 2 + hero_bonus + def_bonus;
    }
    return total;
}

static int ai_effective_foreign_strength(const realmrun_game *g, int side,
                                         unsigned x, unsigned y, int city_idx,
                                         const realmrun_diplo_state *diplo)
{
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, i);
        if (s && s->side != side && s->x == x && s->y == y &&
            realmrun_game_stack_visible_to(g, s, side, 0))
            return side_is_hostile(diplo, side, s->side)
                       ? ai_effective_stack_strength(g, s, city_idx)
                       : -1;
    }
    return 0;
}

/* Pick the weakest adjacent hostile defender, breaking ties in row order. */
static int ai_adjacent_city_defender(const realmrun_game *g, int side,
                                     const realmrun_diplo_state *diplo,
                                     int tactical, int city_idx,
                                     const realmrun_city *c, unsigned x, unsigned y,
                                     unsigned *atx, unsigned *aty)
{
    int found = 0, best_str = 0;
    for (unsigned fy = c->y; fy <= c->y + 1u; fy++) {
        for (unsigned fx = c->x; fx <= c->x + 1u; fx++) {
            if (ai_chebyshev(x, y, fx, fy) != 1u) continue;
            int strength = tactical
                ? ai_effective_foreign_strength(g, side, fx, fy, city_idx, diplo)
                : foreign_stack_strength(g, side, fx, fy, diplo);
            if (strength <= 0) continue;
            if (!found || strength < best_str) {
                found = 1;
                best_str = strength;
                *atx = fx;
                *aty = fy;
            }
        }
    }
    return found;
}

/* T-M6-03e / S-M6-02 §9 Target 4 peace policy helpers. */

/* (?) "Low ire" per REALMRUN_AI_PEACE_IRE_BAND_MAX -- disposition() and band()
 * are both NULL/out-of-range-safe, so this is too. */
static int ai_ire_low(const realmrun_diplo_state *diplo, int s, int m)
{
    return realmrun_diplo_band(realmrun_diplo_disposition(diplo, s, m)) <=
           REALMRUN_AI_PEACE_IRE_BAND_MAX;
}

/* cities owned + total live army units for `side` (the "city/army counts" the
 * losing metric is documented to use). `g` must be non-NULL (checked by the
 * caller). */
static int ai_side_strength(const realmrun_game *g, int side)
{
    int total = realmrun_game_side_city_count(g, side);
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, i);
        if (s && s->side == side) total += s->count;
    }
    return total;
}

/* 1 iff `other`'s strength is at least REALMRUN_AI_LOSING_RATIO times `side`'s
 * (and positive, so a 0-vs-0 standoff never counts). NULL `g` -> never losing
 * (no map state to measure it from). */
static int ai_side_is_losing_to(const realmrun_game *g, int side, int other)
{
    if (!g) {
        return 0;
    }
    int rival = ai_side_strength(g, other);
    int own = ai_side_strength(g, side);
    return rival > 0 && rival >= own * REALMRUN_AI_LOSING_RATIO;
}

/* T-M6-03f + S-M6-02 §6 / §9 Targets 1–3 alliance & war policy helpers. */

/* S-M6-02 §6 / §9 Target 3 (High; supersedes T-M6-03f ire < 5 band gate):
 * alliances are accepted or offered ONLY when disposition ire == 0
 * (`REALMRUN_AI_ALLY_IRE_MAX = 0`) in both vanilla and W3CP. */
static int ai_ire_lowest(const realmrun_diplo_state *diplo, int s, int m)
{
    int ire = realmrun_diplo_disposition(diplo, s, m);
    return ire >= 0 && ire <= REALMRUN_AI_ALLY_IRE_MAX;
}

/* W3CP F-03 ("Warlords III Code Patch by trixy", `diplomacy-mod`, BACKLOG
 * 12-wire3a audit item 6): consult the perm_bias eligibility the F-03
 * Diplomatic Report colours (FORMATS S-M5-W3CP-b Q2 [P]): the deciding
 * side's permanent bias toward the other side -- perm_bias(side->m) == 0 is
 * PEACE-eligible (blue), < 0 ALLIANCE-eligible (green), > 0 neither. Own
 * engine choice for the (?) FORMATS Q2 residual ("how the AI acceptance roll
 * combines perm_bias <= 0 with ire"): peace needs perm_bias <= 0, alliance
 * needs perm_bias < 0. Vanilla (NULL cfg / F-03 off): always 1, no gate. */
static int ai_f03_peace_eligible(const realmrun_codepatch *cfg,
                                 const realmrun_diplo_state *diplo,
                                 int side, int m)
{
    if (!cfg || !realmrun_codepatch_enabled(cfg, REALMRUN_CODEPATCH_F03))
        return 1;
    return realmrun_diplo_perm_bias(diplo, side, m) <= 0;
}

static int ai_f03_alliance_eligible(const realmrun_codepatch *cfg,
                                    const realmrun_diplo_state *diplo,
                                    int side, int m)
{
    if (!cfg || !realmrun_codepatch_enabled(cfg, REALMRUN_CODEPATCH_F03))
        return 1;
    return realmrun_diplo_perm_bias(diplo, side, m) < 0;
}

/* (?) "Top ire band" per REALMRUN_AI_WAR_IRE_BAND_MIN (band 8, ire >= 90). */
static int ai_ire_top(const realmrun_diplo_state *diplo, int s, int m)
{
    return realmrun_diplo_band(realmrun_diplo_disposition(diplo, s, m)) >=
           REALMRUN_AI_WAR_IRE_BAND_MIN;
}

/* (?) 1 iff `side` and `m` are both at WAR with at least one common third
 * side `e` in [1, diplo->side_count). Fixed ascending scan, no RNG. */
static int ai_shares_war_enemy(const realmrun_diplo_state *diplo, int side, int m)
{
    for (int e = 1; e < diplo->side_count; e++) {
        if (e == side || e == m) continue;
        if (realmrun_diplo_relation_of(diplo, side, e) == REALMRUN_DIPLO_WAR &&
            realmrun_diplo_relation_of(diplo, m, e) == REALMRUN_DIPLO_WAR) {
            return 1;
        }
    }
    return 0;
}

/* S-M6-02 §6 / §9 Target 2 (High): 1 iff `side` is already at WAR with at
 * least one active or populated side `e`. Prevents opening a second unprovoked
 * war while an active war is in progress (1-on-1 war partitioning). */
static int ai_has_active_war(const realmrun_game *g,
                             const realmrun_diplo_state *diplo, int side)
{
    for (int e = 1; e < diplo->side_count; e++) {
        if (e == side) continue;
        if (realmrun_diplo_relation_of(diplo, side, e) != REALMRUN_DIPLO_WAR)
            continue;
        if (!g) return 1;
        if (e < g->side_count &&
            (g->sides[e].active || ai_side_strength(g, e) > 0)) {
            return 1;
        }
    }
    return 0;
}

/* (?) 1 iff `side`'s strength (cities + live army units) is positive and at
 * least REALMRUN_AI_WAR_RATIO times `other`'s, and `other` is an active or
 * populated game side (never an unused slot). NULL `g` -> 0. */
static int ai_side_can_declare_war_on(const realmrun_game *g, int side, int other)
{
    if (!g || side <= REALMRUN_SIDE_NEUTRAL || side >= g->side_count ||
        other <= REALMRUN_SIDE_NEUTRAL || other >= g->side_count) {
        return 0;
    }
    int rival = ai_side_strength(g, other);
    if (!g->sides[other].active && rival <= 0) {
        return 0;
    }
    int own = ai_side_strength(g, side);
    return own > 0 && own >= rival * REALMRUN_AI_WAR_RATIO;
}

/* Index of a target city standing on (x,y), or -1 (fixed city-index order).
 * Neutral cities already acted on this turn (`neutral_claimed[i] != 0`) are
 * skipped so two stacks never spend neutral tasks on the same neutral city in
 * one turn. */
static int target_city_at(const realmrun_game *g, int side, int allow_neutral,
                          const uint8_t *neutral_claimed, unsigned x, unsigned y,
                          const realmrun_diplo_state *diplo)
{
    for (int i = 0; i < g->cities.count; i++) {
        const realmrun_city *c = &g->cities.cities[i];
        if (c->x != x || c->y != y) continue;
        if (c->side == REALMRUN_SIDE_NEUTRAL && neutral_claimed && neutral_claimed[i])
            continue;
        if (city_is_target(c, side, allow_neutral, diplo)) return i;
    }
    return -1;
}

/* Total enter cost of path points [1, reach) (the start tile is never charged).
 * Mirrors realmrun_path_turn_reach's accounting, so the sum never exceeds the
 * budget that produced `reach`. */
static uint32_t prefix_cost(const realmrun_map *m, const realmrun_move_cost_table *t,
                            realmrun_move_type mt, const realmrun_point *path,
                            size_t reach, int use_slot0)
{
    uint32_t cost = 0;
    for (size_t i = 1; i < reach; i++)
        cost += ai_tile_cost(t, mt, m, path[i].x, path[i].y, use_slot0);
    return cost;
}

static inline unsigned ai_tile_bucket(unsigned x, unsigned y)
{
    return ((x * 73856093u) ^ (y * 19349663u)) & 511u;
}

static int ai_tile_is_nonhostile_foreign_city(const realmrun_game *g, int side,
                                             int allow_neutral, const uint8_t *neutral_claimed,
                                             const realmrun_diplo_state *diplo,
                                             const uint8_t *skip_cities, int target_city,
                                             unsigned x, unsigned y)
{
    for (int i = 0; i < g->cities.count; i++) {
        const realmrun_city *c = &g->cities.cities[i];
        /* Engine rules forbid entering empty tiles of a defended foreign city; only the defender's own tile (route endpoint) is attackable. */
        if (!c->razed && x >= c->x && x <= c->x + 1u &&
            y >= c->y && y <= c->y + 1u && c->side != side &&
            ((skip_cities && skip_cities[i]) ||
             (i != target_city && c->side == REALMRUN_SIDE_NEUTRAL &&
              (!allow_neutral || (neutral_claimed && neutral_claimed[i]))) ||
             (c->side != REALMRUN_SIDE_NEUTRAL && !side_is_hostile(diplo, side, c->side)) ||
             (i != target_city && ai_city_has_visible_foreign_stack(g, side, i)))) return 1;
    }
    return 0;
}

static int ai_path_hits_nonhostile_city(const realmrun_game *g, int side,
                                        int allow_neutral, const uint8_t *neutral_claimed,
                                        const realmrun_diplo_state *diplo,
                                        const uint8_t *skip_cities, int target_city,
                                        const realmrun_point *path, size_t plen)
{
    for (size_t k = 1; k < plen; k++)
        if (ai_tile_is_nonhostile_foreign_city(g, side, allow_neutral, neutral_claimed,
                                              diplo, skip_cities,
                                              k < plen - 1 ? -1 : target_city,
                                              path[k].x, path[k].y)) return 1;
    return 0;
}

static int ai_path_exceeds_step_mp(const realmrun_map *m, const realmrun_move_cost_table *t, realmrun_move_type mt, const realmrun_point *path, size_t end_idx, int use_slot0, uint16_t max_step_mp, uint16_t cur_mp)
{
    uint32_t acc = 0;
    if (max_step_mp != UINT16_MAX) for (size_t k = 1; k <= end_idx; k++) {
        uint16_t s = ai_tile_cost(t, mt, m, path[k].x, path[k].y, use_slot0);
        acc += s;
        if (s > max_step_mp && acc > cur_mp) return 1;
    }
    return 0;
}

static int ai_city_footprint_at(const realmrun_game *g, unsigned x, unsigned y);

static int ai_tile_is_visible_blocker(const realmrun_game *g, int side, int can_attack,
                                      int allow_neutral, const uint8_t *neutral_claimed,
                                      const realmrun_diplo_state *diplo,
                                      realmrun_move_type mt, unsigned x, unsigned y,
                                      int atk_str, int atk_ratio_x10)
{
    if (!ai_tile_has_visible_foreign_stack(g, side, x, y)) return 0;
    if (!can_attack) return 1;
    int bci = ai_city_footprint_at(g, x, y);
    if (bci >= 0 && g->cities.cities[bci].side == REALMRUN_SIDE_NEUTRAL &&
        (!allow_neutral || (neutral_claimed && neutral_claimed[bci])))
        return 1;
    if (mt == REALMRUN_MOVE_NAVAL) return 1;
    if (!g->arms && !g->lookup) return 1;
    int bs = ai_effective_foreign_strength(g, side, x, y, bci, diplo);
    return (bs <= 0 || (atk_str > 0 && atk_ratio_x10 > 0 &&
                       atk_str * 10 < bs * atk_ratio_x10)) ? 1 : 0;
}

struct ai_detour_flood {
    int ok;
    size_t w, h;
    uint32_t start;
    uint32_t *dist;
    int32_t *prev;
    uint8_t *blocked;
};

struct ai_bumped_tiles { realmrun_point pts[8]; int n; };

static int ai_bumped_tiles_has(const struct ai_bumped_tiles *bt, unsigned x, unsigned y) {
    for (int k = 0; k < bt->n; k++) if (bt->pts[k].x == x && bt->pts[k].y == y) return 1;
    return 0;
}
static void ai_bumped_tiles_add(struct ai_bumped_tiles *bt, unsigned x, unsigned y) {
    if (!ai_bumped_tiles_has(bt, x, y) && bt->n < 8)
        bt->pts[bt->n++] = (realmrun_point){x, y};
}

static int ai_detour_flood_build(struct ai_detour_flood *df, realmrun_path_scratch *sc,
                                const realmrun_game *g, int side,
                                const realmrun_diplo_state *diplo,
                                const realmrun_move_cost_table *costs,
                                realmrun_move_type mt, int use_slot0, uint16_t max_step_mp, uint16_t cur_mp,
                                unsigned sx, unsigned sy, int avoid_all_visible, int can_attack,
                                int atk_str, int atk_ratio_x10, int allow_neutral,
                                const uint8_t *neutral_claimed, const uint8_t *skip_cities,
                                const struct ai_bumped_tiles *bumped_tiles)
{
    *df = (struct ai_detour_flood){0};
    if (!sc || !sc->buf) return 0;
    size_t w = g->map->width, h = g->map->height;
    if (!w || !h || sx >= w || sy >= h || w > SIZE_MAX / h) return 0;
    size_t n = w * h;
    if (n > (size_t)INT32_MAX || n > (SIZE_MAX - 3u) / 17u ||
        /* Always fits any scratch accepted by realmrun_path_flood: src/core/movement.c:261-275 allocates 18*n + 8*(max_step+1) + 3 bytes > 17*n + 3. */
        sc->size < 17u * n + 3u) return 0;
    uintptr_t aligned = ((uintptr_t)sc->buf + 3u) & ~(uintptr_t)3u;
    uint32_t *dist = (uint32_t *)aligned;
    int32_t *prev = (int32_t *)(dist + n);
    uint32_t *heap = (uint32_t *)(prev + n);
    uint32_t *pos = heap + n;
    uint8_t *blocked = (uint8_t *)(pos + n);
    uint32_t start = (uint32_t)((size_t)sy * w + sx);
    for (size_t i = 0; i < n; i++) {
        dist[i] = UINT32_MAX;
        prev[i] = -1;
        pos[i] = UINT32_MAX;
        blocked[i] = 0;
    }
    for (int ci = 0; ci < g->cities.count; ci++) {
        const realmrun_city *c = &g->cities.cities[ci];
        if (c->razed || c->side == side ||
            !(avoid_all_visible || (skip_cities && skip_cities[ci]) ||
              (c->side == REALMRUN_SIDE_NEUTRAL &&
               (!allow_neutral || (neutral_claimed && neutral_claimed[ci]))) ||
              (c->side != REALMRUN_SIDE_NEUTRAL && !side_is_hostile(diplo, side, c->side)) ||
              ai_city_has_visible_foreign_stack(g, side, ci)))
            continue;
        for (unsigned fy = c->y; fy <= c->y + 1u && fy < h; fy++)
            for (unsigned fx = c->x; fx <= c->x + 1u && fx < w; fx++)
                blocked[fy * w + fx] = 1;
    }
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        const realmrun_stack *st = realmrun_stack_at_const(&g->stacks, i);
        if (!st || st->count <= 0 || st->side == side ||
            st->x >= w || st->y >= h ||
            !realmrun_game_stack_visible_to(g, st, side, 0))
            continue;
        if (avoid_all_visible || mt == REALMRUN_MOVE_NAVAL ||
            ai_tile_is_visible_blocker(g, side, can_attack, allow_neutral, neutral_claimed, diplo, mt, st->x, st->y,
                                       atk_str, atk_ratio_x10))
            blocked[st->y * w + st->x] = 1;
    }
    if (bumped_tiles) for (int i = 0; i < bumped_tiles->n; i++) {
        const realmrun_point *bt = &bumped_tiles->pts[i];
        blocked[(size_t)bt->y * w + bt->x] = 1;
    }
    blocked[start] = 0;
    uint32_t count = 1;
    heap[0] = start;
    pos[start] = 0;
    dist[start] = 0;
    while (count) {
        uint32_t u = heap[0], tail = heap[--count];
        pos[u] = UINT32_MAX;
        if (count) {
            uint32_t p = 0;
            while (p < count / 2) {
                uint32_t c = p * 2 + 1;
                if (c + 1 < count && dist[heap[c + 1]] < dist[heap[c]]) c++;
                if (dist[tail] <= dist[heap[c]]) break;
                heap[p] = heap[c]; pos[heap[p]] = p;
                p = c;
            }
            heap[p] = tail; pos[tail] = p;
        }
        unsigned x = (unsigned)(u % w), y = (unsigned)(u / w);
        for (int dy = -1; dy <= 1; dy++) {
            for (int dx = -1; dx <= 1; dx++) {
                if ((!dx && !dy) || (dx < 0 && !x) || (dy < 0 && !y))
                    continue;
                unsigned nx = x + dx, ny = y + dy;
                if (nx >= w || ny >= h) continue;
                uint32_t v = (uint32_t)((size_t)ny * w + nx);
                if (blocked[v]) continue;
                uint16_t step = ai_tile_cost(costs, mt, g->map, nx, ny, use_slot0);
                if (step == REALMRUN_COST_IMPASSABLE ||
                    (max_step_mp != UINT16_MAX && step > max_step_mp && dist[u] + step > (uint32_t)cur_mp) || dist[u] >= UINT32_MAX - step)
                    continue;
                uint32_t nd = dist[u] + step;
                if (nd >= dist[v]) continue;
                dist[v] = nd; prev[v] = (int32_t)u;
                uint32_t p = pos[v];
                if (p == UINT32_MAX) p = count++;
                while (p && dist[heap[(p - 1) / 2]] > nd) {
                    heap[p] = heap[(p - 1) / 2]; pos[heap[p]] = p;
                    p = (p - 1) / 2;
                }
                heap[p] = v; pos[v] = p;
            }
        }
    }
    df->ok = 1;
    df->w = w;
    df->h = h;
    df->start = start;
    df->dist = dist;
    df->prev = prev;
    df->blocked = blocked;
    return 1;
}

static int ai_path_hits_bumped_tile(const struct ai_bumped_tiles *bt, const realmrun_point *path, size_t plen)
{
    if (bt) for (size_t k = 1; k < plen; k++) for (int i = 0; i < bt->n; i++) if (path[k].x == bt->pts[i].x && path[k].y == bt->pts[i].y) return 1;
    return 0; }

static int ai_detour_flood_query(const struct ai_detour_flood *df,
                                const realmrun_game *g,
                                const realmrun_move_cost_table *costs,
                                realmrun_move_type mt, int use_slot0,
                                unsigned gx, unsigned gy,
                                realmrun_point *out_path, size_t max_path,
                                size_t *out_len, uint32_t *out_cost,
                                int allow_blocked_goal)
{
    (void)g; (void)costs; (void)mt; (void)use_slot0;
    *out_len = 0;
    *out_cost = 0;
    if (!df->ok) return 0;
    if (gx >= df->w || gy >= df->h) return 0;
    size_t goal = (size_t)gy * df->w + gx;
    if (goal == df->start) {
        if (max_path < 1) return 0;
        out_path[0].x = (uint16_t)(df->start % df->w);
        out_path[0].y = (uint16_t)(df->start / df->w);
        *out_len = 1;
        *out_cost = 0;
        return 1;
    }
    if (!df->blocked[goal]) {
        if (df->dist[goal] == UINT32_MAX) return 0;
        size_t len = 1;
        int32_t u = (int32_t)goal;
        while (u != (int32_t)df->start && df->prev[u] >= 0) {
            len++; u = df->prev[u];
        }
        if (u != (int32_t)df->start) return 0;
        /* Per src/core/ai.h:136,236, shortest-cost routes longer than REALMRUN_AI_MAX_PATH (4096) are intentionally skipped. */
        if (len > max_path) return 0;
        u = (int32_t)goal;
        for (size_t k = len; k > 0; k--) {
            out_path[k - 1].x = (uint16_t)(u % df->w);
            out_path[k - 1].y = (uint16_t)(u / df->w);
            if (k > 1) u = df->prev[u];
        }
        *out_len = len;
        *out_cost = df->dist[goal];
        return 1;
    } else if (allow_blocked_goal) {
        const uint32_t atk_step = 1u;
        size_t best_u = SIZE_MAX;
        for (int dy = -1; dy <= 1; dy++) {
            for (int dx = -1; dx <= 1; dx++) {
                if ((!dx && !dy) || (dx < 0 && !gx) || (dy < 0 && !gy))
                    continue;
                unsigned nx = gx + dx, ny = gy + dy;
                if (nx >= df->w || ny >= df->h) continue;
                size_t u = (size_t)ny * df->w + nx;
                if (df->dist[u] == UINT32_MAX ||
                    df->dist[u] >= UINT32_MAX - atk_step)
                    continue;
                size_t plen = 1;
                int32_t p = (int32_t)u;
                while (p != (int32_t)df->start && df->prev[p] >= 0 &&
                       plen + 1 <= max_path) {
                    plen++; p = df->prev[p];
                }
                if (p != (int32_t)df->start || plen + 1 > max_path)
                    continue;
                if (best_u == SIZE_MAX || df->dist[u] < df->dist[best_u])
                    best_u = u;
            }
        }
        if (best_u == SIZE_MAX || df->dist[best_u] >= UINT32_MAX - atk_step)
            return 0;
        size_t plen = 1;
        int32_t u = (int32_t)best_u;
        while (u != (int32_t)df->start && df->prev[u] >= 0) {
            plen++; u = df->prev[u];
        }
        if (u != (int32_t)df->start) return 0;
        if (plen + 1 > max_path) return 0;
        u = (int32_t)best_u;
        for (size_t k = plen; k > 0; k--) {
            out_path[k - 1].x = (uint16_t)(u % df->w);
            out_path[k - 1].y = (uint16_t)(u / df->w);
            if (k > 1) u = df->prev[u];
        }
        out_path[plen] = (realmrun_point){(uint16_t)gx, (uint16_t)gy};
        *out_len = plen + 1;
        *out_cost = df->dist[best_u] + atk_step;
        return 1;
    }
    return 0;
}

struct ai_route_index {
    int any_vis_foreign;
    int any_blocked_city;
    int stack_head[512];
    int stack_next[REALMRUN_STACK_POOL];
    uint8_t stack_is_blocker[REALMRUN_STACK_POOL];
    int city_head[512];
    int city_next[REALMRUN_CITY_POOL * 4];
    int16_t city_id[REALMRUN_CITY_POOL * 4];
    uint16_t city_x[REALMRUN_CITY_POOL * 4];
    uint16_t city_y[REALMRUN_CITY_POOL * 4];
    int city_entries;
};

static int ai_ridx_path_hits_city(const struct ai_route_index *ridx,
                                 const realmrun_game *g, int side,
                                 int allow_neutral, const uint8_t *neutral_claimed,
                                 const realmrun_diplo_state *diplo,
                                 const uint8_t *skip_cities, int target_city,
                                 const realmrun_point *cand, size_t len)
{
    if (!ridx->any_blocked_city) return 0;
    for (size_t k = 1; k < len; k++) {
        unsigned x = cand[k].x, y = cand[k].y;
        int allow_ci = k < len - 1 ? -1 : target_city;
        for (int e = ridx->city_head[ai_tile_bucket(x, y)]; e >= 0;
             e = ridx->city_next[e]) {
            if (ridx->city_x[e] != x || ridx->city_y[e] != y) continue;
            int ci = ridx->city_id[e];
            const realmrun_city *c = &g->cities.cities[ci];
            if ((skip_cities && skip_cities[ci]) ||
                (c->side != REALMRUN_SIDE_NEUTRAL &&
                 !side_is_hostile(diplo, side, c->side)) ||
                ci != allow_ci) return 1;
        }
    }
    /* Neutral eligibility and defense were evaluated when building the index. */
    (void)allow_neutral;
    (void)neutral_claimed;
    return 0;
}

static int ai_ridx_route_blocked(const struct ai_route_index *ridx,
                                 const realmrun_game *g,
                                 const realmrun_point *cand, size_t end_idx)
{
    if (!ridx->any_vis_foreign) return 0;
    for (size_t k = 1; k <= end_idx; k++) {
        unsigned x = cand[k].x, y = cand[k].y;
        for (int si = ridx->stack_head[ai_tile_bucket(x, y)]; si >= 0;
             si = ridx->stack_next[si]) {
            const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, si);
            if (s->x == x && s->y == y && ridx->stack_is_blocker[si]) return 1;
        }
    }
    return 0;
}

/* Beatable enemies on the shortest route are intentionally engaged rather than detoured around (tests/test_ai_tactics.c:212-228); transit count is a tie-breaker between competing targets, while unbeatable blockers trigger a detour. */
static uint32_t ai_ridx_transit_enemies(const struct ai_route_index *ridx,
                                       const realmrun_game *g,
                                       const realmrun_point *path, size_t end_idx)
{
    if (!ridx->any_vis_foreign) return 0;
    uint32_t enemies = 0;
    for (size_t k = 1; k <= end_idx; k++) {
        unsigned x = path[k].x, y = path[k].y;
        for (int si = ridx->stack_head[ai_tile_bucket(x, y)]; si >= 0;
             si = ridx->stack_next[si]) {
            const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, si);
            if (s->x == x && s->y == y) {
                enemies++;
                break;
            }
        }
    }
    return enemies;
}

/* Nearest target city for `side` from (sx,sy): the least total path cost, ties
 * to the lowest city index. Returns the city index (>=0) and fills `best_path`
 * [0,*best_len) with its route and `*best_cost` with its cost, or -1 if none is
 * reachable. Neutral cities with `neutral_claimed[ci] != 0` are skipped so two
 * stacks never spend neutral tasks on the same neutral city in one turn.
 *
 * ONE single-source flood per stack (realmrun_path_flood_scratch): the per-cell
 * cost/predecessor table it fills answers every candidate at once, so each target
 * is a cheap route reconstruction (realmrun_path_flood_route) rather than its own
 * full search. The decision is bit-identical to the old per-target search: that
 * search was uncapped (max_cost 0), so it already ran the identical whole-map
 * flood for every target and only the destination it reconstructed differed. The
 * flood runs over the caller's heap-free scratch when one is supplied, else over
 * a block allocated here and freed before return (the allocating fallback). */
static int nearest_target_city(const realmrun_game *g, int side, int allow_neutral, int can_attack,
                               const uint8_t *neutral_claimed, const uint8_t *skip_cities,
                               const struct ai_bumped_tiles *bumped_tiles,
                               const realmrun_ai_config *cfg,
                               const realmrun_move_cost_table *costs,
                               realmrun_move_type mt, unsigned sx, unsigned sy,
                               int atk_str, int atk_ratio_x10,
                               uint16_t max_land_mp, uint16_t cur_mp,
                               realmrun_point *best_path, size_t *best_len,
                               uint32_t *best_cost, int *out_attackable)
{
    *best_len = 0;
    *best_cost = 0;
    if (out_attackable) *out_attackable = 0;

    /* Scratch for the flood: the caller's (heap-free) or a local block sized for
     * this map/cost table and move type. A failed fallback allocation means no
     * target is searchable this turn — the same outcome the old per-target finder
     * produced when its own malloc failed (E_NOMEM => target skipped). */
    realmrun_path_scratch local = {NULL, 0};
    realmrun_path_scratch *sc = (cfg && cfg->path_scratch) ? cfg->path_scratch : &local;
    void *owned = NULL;
    if (sc == &local) {
        size_t cells = (size_t)g->map->width * g->map->height;
        uint32_t ms = realmrun_move_cost_table_max_step(costs, mt);
        size_t need = realmrun_path_scratch_bytes(cells, ms);
        owned = need ? malloc(need) : NULL;
        if (!owned) return -1;
        local.buf = owned;
        local.size = need;
    }

    const int use_slot0 = (cfg && cfg->use_slot0) ? 1 : 0;
    realmrun_path_flood flood;
    realmrun_err fe = ai_path_flood(g->map, costs, mt, sx, sy, sc, &flood, use_slot0);
    if (fe != REALMRUN_OK) { free(owned); return -1; }

    struct ai_route_index ridx;
    const realmrun_diplo_state *diplo = cfg ? cfg->diplo : NULL;
    ridx.any_vis_foreign = 0;
    ridx.any_blocked_city = 0;
    ridx.city_entries = 0;
    for (int b = 0; b < 512; b++) {
        ridx.stack_head[b] = -1;
        ridx.city_head[b] = -1;
    }
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, i);
        if (!s || s->count <= 0 || s->side == side ||
            !realmrun_game_stack_visible_to(g, s, side, 0)) continue;
        ridx.any_vis_foreign = 1;
        unsigned b = ai_tile_bucket(s->x, s->y);
        ridx.stack_next[i] = ridx.stack_head[b];
        ridx.stack_head[b] = i;
        ridx.stack_is_blocker[i] = (uint8_t)ai_tile_is_visible_blocker(
            g, side, can_attack, allow_neutral, neutral_claimed, diplo, mt,
            s->x, s->y, atk_str, atk_ratio_x10);
    }
    for (int ci = 0; ci < g->cities.count; ci++) {
        const realmrun_city *c = &g->cities.cities[ci];
        if (c->razed || c->side == side) continue;
        if (!((skip_cities && skip_cities[ci]) ||
              (c->side == REALMRUN_SIDE_NEUTRAL &&
               (!allow_neutral || (neutral_claimed && neutral_claimed[ci]))) ||
              (c->side != REALMRUN_SIDE_NEUTRAL &&
               !side_is_hostile(diplo, side, c->side)) ||
              ai_city_has_visible_foreign_stack(g, side, ci))) continue;
        ridx.any_blocked_city = 1;
        for (unsigned fy = c->y; fy <= c->y + 1u && fy < g->map->height; fy++) {
            for (unsigned fx = c->x; fx <= c->x + 1u && fx < g->map->width; fx++) {
                int e = ridx.city_entries++;
                unsigned b = ai_tile_bucket(fx, fy);
                ridx.city_id[e] = (int16_t)ci;
                ridx.city_x[e] = (uint16_t)fx;
                ridx.city_y[e] = (uint16_t)fy;
                ridx.city_next[e] = ridx.city_head[b];
                ridx.city_head[b] = e;
            }
        }
    }

    size_t map_cells = (size_t)g->map->width * (size_t)g->map->height;
    int can_detour = (sc && sc->buf && map_cells <= (size_t)INT32_MAX &&
        map_cells <= (SIZE_MAX - 3u) / 17u && sc->size >= 17u * map_cells + 3u);

    int need_detour = 0;
    struct ai_detour_flood detour_flood = {0};
    uint8_t anchor_ok[REALMRUN_CITY_POOL] = {0};
    uint8_t anchor_deferred[REALMRUN_CITY_POOL] = {0};
    realmrun_point cand[REALMRUN_AI_MAX_PATH];
    int best = -1;
    int best_attackable = -2;
    uint32_t best_transit = UINT32_MAX;
    const int tactical = (g->arms != NULL || g->lookup != NULL);
    for (int pass = 0; pass < 2; pass++) {
        if (pass == 1) {
            if (!need_detour) break;
            if (!ai_detour_flood_build(&detour_flood, sc, g, side,
                    cfg ? cfg->diplo : NULL, costs, mt, use_slot0, max_land_mp, cur_mp, sx, sy,
                    0, can_attack, atk_str, atk_ratio_x10, allow_neutral, neutral_claimed, skip_cities, bumped_tiles))
                break;
        }
        for (int ci = 0; ci < g->cities.count; ci++) {
            if (skip_cities && skip_cities[ci]) continue;
            const realmrun_city *c = &g->cities.cities[ci];
            if (c->side == REALMRUN_SIDE_NEUTRAL && neutral_claimed && neutral_claimed[ci])
                continue;
            if (!city_is_target(c, side, allow_neutral, cfg ? cfg->diplo : NULL)) continue;
            int defended = ai_city_has_visible_foreign_stack(g, side, ci);
            for (unsigned fy = c->y; fy <= c->y + 1u && fy < g->map->height; fy++) {
                for (unsigned fx = c->x; fx <= c->x + 1u && fx < g->map->width; fx++) {
                    if (!defended && max_land_mp != UINT16_MAX) {
                        uint16_t entry = ai_tile_cost(costs, mt, g->map, fx, fy, use_slot0);
                        if (entry == REALMRUN_COST_IMPASSABLE ||
                            (entry > max_land_mp && entry > cur_mp)) continue;
                    }
                    /* Undefended cities intentionally target their anchor (c->x, c->y) when reachable (tests/test_ai.c:1970-1987); other footprint tiles are fallback only when the anchor is unreachable or blocked. */
                    if (!defended && anchor_ok[ci] && (fx != c->x || fy != c->y))
                        continue;
                    if (pass == 0 && !defended && anchor_deferred[ci] &&
                        (fx != c->x || fy != c->y))
                        continue;
                    int attackable = 1;
                    if (defended) {
                        int visible = 0;
                        for (int j = 0; j < REALMRUN_STACK_POOL; j++) {
                            const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, j);
                            if (s && s->count > 0 && s->side != side &&
                                s->x == fx && s->y == fy &&
                                realmrun_game_stack_visible_to(g, s, side, 0)) {
                                visible = 1;
                                break;
                            }
                        }
                        if (!visible) continue;
                        int def_str = tactical
                            ? ai_effective_foreign_strength(g, side, fx, fy, ci,
                                                            cfg ? cfg->diplo : NULL)
                            : foreign_stack_strength(g, side, fx, fy,
                                                      cfg ? cfg->diplo : NULL);
                        if (def_str < 0) continue; /* diplomacy protects this occupier; never target it even as fallback */
                        attackable = can_attack ? ((atk_str <= 0 || atk_ratio_x10 <= 0) ? 1 :
                            ((def_str > 0 && atk_str * 10 >= def_str * atk_ratio_x10) ? 1 : 0)) : 0;
                    }
                    size_t len = 0;
                    uint32_t cost = 0;
                    int cand_attackable = attackable;
                    if (defended && attackable && ai_chebyshev(sx, sy, fx, fy) == 1u) {
                        if (pass != 0) continue;
                        /* realmrun_game_attack() (src/core/game.c:4020-4033) attacks any adjacent visible defender for 1 MP regardless of target-tile terrain passability, so this 2-point route is directly executable via path[reach]. */
                        cand[0] = (realmrun_point){(uint16_t)sx, (uint16_t)sy};
                        cand[1] = (realmrun_point){(uint16_t)fx, (uint16_t)fy};
                        len = 2;
                        cost = 1u;
                        uint32_t transit = 0u;
                        if (cand_attackable > best_attackable ||
                            (cand_attackable == best_attackable && (best < 0 ||
                             cost < *best_cost ||
                             (cost == *best_cost &&
                              (transit < best_transit || (transit == best_transit && ci < best)))))) {
                            best = ci;
                            best_attackable = cand_attackable;
                            best_transit = transit;
                            *best_cost = cost;
                            *best_len = len;
                            memcpy(best_path, cand, len * sizeof(*best_path));
                        }
                        continue;
                    }
                    int got;
                    if (pass == 0) {
                        realmrun_err e = realmrun_path_flood_route(&flood, fx, fy, cand,
                                REALMRUN_AI_MAX_PATH, &len, &cost);
                        if (e == REALMRUN_E_OVERRUN) {
                            need_detour = 1;
                            if (can_detour && !defended && fx == c->x && fy == c->y)
                                anchor_deferred[ci] = 1;
                            continue;
                        }
                        got = (e == REALMRUN_OK);
                        if (got && ai_path_hits_bumped_tile(bumped_tiles, cand, len)) {
                            need_detour = 1;
                            if (can_detour && !defended && fx == c->x && fy == c->y) anchor_deferred[ci] = 1;
                            continue;
                        }
                        if (got && len > 1 && (ai_ridx_path_hits_city(
                                &ridx, g, side, allow_neutral, neutral_claimed, diplo, skip_cities, ci, cand, len) ||
                                ai_path_exceeds_step_mp(g->map, costs, mt, cand,
                                    defended ? (len - 2) : (len - 1), use_slot0, max_land_mp, cur_mp))) {
                            need_detour = 1;
                            if (can_detour && !defended && fx == c->x && fy == c->y)
                                anchor_deferred[ci] = 1;
                            /* Defer to pass 1 detour flood, which tries both direct detour and the 8-neighbor staging fallback on !got while preserving the byte-exact baseline in tests/test_ai.c:1106. */
                            continue;
                        }
                    } else {
                        got = ai_detour_flood_query(&detour_flood, g, costs, mt, use_slot0,
                                fx, fy, cand, REALMRUN_AI_MAX_PATH, &len, &cost,
                                defended ? 1 : 0);
                    }
                    if (pass == 0 && got && len > 1 &&
                        ai_ridx_route_blocked(&ridx, g, cand,
                            defended ? (len - 2) : (len - 1))) {
                        /* Required fallback when no detour exists (tests/test_ai.c:756-792 test_occupancy_corridor): march to the tile before the blocker and halt; ranked -1 so any clear detour (0/1) wins. */
                        cand_attackable = -1;
                        if (defended && len >= 2) {
                            uint16_t last_step = ai_tile_cost(costs, mt, g->map, fx, fy, use_slot0);
                            if (last_step != REALMRUN_COST_IMPASSABLE && cost >= last_step)
                                cost = cost - last_step + 1u;
                        }
                        size_t check_end = defended ? len - 2 : len - 1;
                        uint32_t transit = ai_ridx_transit_enemies(&ridx, g, cand, check_end);
                        if (cand_attackable > best_attackable ||
                            (cand_attackable == best_attackable && (best < 0 ||
                             cost < *best_cost ||
                             (cost == *best_cost &&
                              (transit < best_transit || (transit == best_transit && ci < best)))))) {
                            best = ci;
                            best_attackable = cand_attackable;
                            best_transit = transit;
                            *best_cost = cost;
                            *best_len = len;
                            memcpy(best_path, cand, len * sizeof(*best_path));
                        }
                        need_detour = 1;
                        if (can_detour && !defended && fx == c->x && fy == c->y)
                            anchor_deferred[ci] = 1;
                        continue;
                    }
                    if (!got) {
                        if (defended && ai_chebyshev(sx, sy, fx, fy) > 1u) {
                            for (int dy = -1; dy <= 1; dy++) {
                                for (int dx = -1; dx <= 1; dx++) {
                                    if (dx == 0 && dy == 0) continue;
                                    int nx = (int)fx + dx, ny = (int)fy + dy;
                                    if (nx < 0 || ny < 0 || nx >= (int)g->map->width ||
                                        ny >= (int)g->map->height)
                                        continue;
                                    if ((unsigned)nx == sx && (unsigned)ny == sy) continue;
                                    int fci = ai_city_footprint_at(g, (unsigned)nx, (unsigned)ny);
                                    if (fci >= 0 && skip_cities && skip_cities[fci]) continue;
                                    if (fci >= 0 && g->cities.cities[fci].side == REALMRUN_SIDE_NEUTRAL &&
                                        (!allow_neutral || (neutral_claimed && neutral_claimed[fci])))
                                        continue;
                                    if (fci >= 0 && g->cities.cities[fci].side != side &&
                                        (ai_city_has_visible_foreign_stack(g, side, fci) ||
                                         (g->cities.cities[fci].side != REALMRUN_SIDE_NEUTRAL && !side_is_hostile(cfg ? cfg->diplo : NULL, side, g->cities.cities[fci].side))))
                                        continue;
                                    if (ai_tile_has_visible_foreign_stack(g, side, (unsigned)nx, (unsigned)ny))
                                        continue;
                                    int stage_got;
                                    if (pass == 0) {
                                        realmrun_err ne = realmrun_path_flood_route(&flood,
                                                (unsigned)nx, (unsigned)ny, cand,
                                                REALMRUN_AI_MAX_PATH, &len, &cost);
                                        if (ne == REALMRUN_E_OVERRUN) {
                                            need_detour = 1;
                                            continue;
                                        }
                                        stage_got = (ne == REALMRUN_OK);
                                    } else {
                                        stage_got = ai_detour_flood_query(&detour_flood, g,
                                                costs, mt, use_slot0, (unsigned)nx, (unsigned)ny,
                                                cand, REALMRUN_AI_MAX_PATH, &len, &cost, 0);
                                    }
                                    if (!stage_got || len <= 1) continue;
                                    if (pass == 0 && ai_path_hits_bumped_tile(bumped_tiles, cand, len)) {
                                        need_detour = 1;
                                        if (can_detour && !defended && fx == c->x && fy == c->y) anchor_deferred[ci] = 1;
                                        continue;
                                    }
                                    if (pass == 0 && len > 1 && (ai_ridx_path_hits_city(
                                            &ridx, g, side, allow_neutral, neutral_claimed, diplo, skip_cities, -1, cand, len) ||
                                            ai_path_exceeds_step_mp(g->map, costs, mt, cand, len - 1, use_slot0, max_land_mp, cur_mp))) {
                                        need_detour = 1;
                                        continue;
                                    }
                                    int cand_attackable = attackable;
                                    if (pass == 0 && len > 1 &&
                                        ai_ridx_route_blocked(&ridx, g, cand, len - 1)) {
                                        need_detour = 1;
                                        continue;
                                    }
                                    size_t check_end = len > 1 ? len - 1 : 0;
                                    uint32_t transit = ai_ridx_transit_enemies(&ridx, g, cand, check_end);
                                    if (cand_attackable) {
                                        if (len >= REALMRUN_AI_MAX_PATH) continue;
                                        cand[len].x = (uint16_t)fx;
                                        cand[len].y = (uint16_t)fy;
                                        len++;
                                    }
                                    uint32_t stage_cost = cand_attackable ? ((cost < UINT32_MAX) ? (cost + 1u) : UINT32_MAX) : cost;
                                    if (cand_attackable > best_attackable ||
                                        (cand_attackable == best_attackable && (best < 0 ||
                                         stage_cost < *best_cost ||
                                         (stage_cost == *best_cost &&
                                          (transit < best_transit || (transit == best_transit && ci < best)))))) {
                                        best = ci;
                                        best_attackable = cand_attackable;
                                        best_transit = transit;
                                        *best_cost = stage_cost;
                                        *best_len = len;
                                        memcpy(best_path, cand, len * sizeof(*best_path));
                                    }
                                }
                            }
                        }
                        continue;
                    }
                    if (defended && len >= 2) {
                        if (pass == 0) {
                            uint16_t last_step = ai_tile_cost(costs, mt, g->map, fx, fy, use_slot0);
                            if (last_step != REALMRUN_COST_IMPASSABLE && cost >= last_step)
                                cost = cost - last_step + (cand_attackable ? 1u : 0u);
                        } else if (pass == 1 && !cand_attackable && cost >= 1u) {
                            cost -= 1u;
                        }
                    }
                    if (!defended && fx == c->x && fy == c->y && cand_attackable)
                        anchor_ok[ci] = 1;
                    size_t check_end = len > 1 ? (defended ? len - 2 : len - 1) : 0;
                    uint32_t transit = ai_ridx_transit_enemies(&ridx, g, cand, check_end);
                    if (cand_attackable > best_attackable ||
                        (cand_attackable == best_attackable && (best < 0 ||
                         cost < *best_cost ||
                         (cost == *best_cost &&
                          (transit < best_transit || (transit == best_transit && ci < best)))))) {
                        best = ci;
                        best_attackable = cand_attackable;
                        best_transit = transit;
                        *best_cost = cost;
                        *best_len = len;
                        memcpy(best_path, cand, len * sizeof(*best_path));
                    }
                }
            }
        }
    }
    free(owned);
    if (out_attackable) *out_attackable = best_attackable > 0 ? 1 : 0;
    return best;
}

/* ------------------------------------------------------------------ */
/* P2-NAVAL-AI-L3: amphibious embark/debark in the turn loop             */
/* (S-M6-02 §"Naval embarkation and water transit", High confidence:    */
/* computer stacks embark at ports and cross water channels to reach    */
/* neutral/enemy targets). The AI consumes the explicit embark/debark   */
/* bridges (game.h) and therefore inherits their documented `(?)` port  */
/* rule choices at L3 parity: every city footprint adjacent to          */
/* passable water is a port, ANY land stack may board (no siege-engine  */
/* filter — the original boarding restrictions are unmeasured `(?)`),   */
/* and there are no beach landings (debark targets friendly/neutral     */
/* port city footprints only). Enemy port cities are taken by the       */
/* amphibious attack below, matching "landing in a foreign port is an   */
/* attack, not a debark".                                              */
/* ------------------------------------------------------------------ */

/* City whose 2x2 footprint covers (x,y), or -1 — the port test the embark
 * bridge uses (game.c): every city footprint is a port, no per-city harbor
 * flag exists in the measured formats (`(?)` original port rules). */
static int ai_city_footprint_at(const realmrun_game *g, unsigned x, unsigned y)
{
    for (int i = 0; i < g->cities.count; i++) {
        const realmrun_city *c = &g->cities.cities[i];
        if (c->razed) continue;
        if (x >= c->x && x <= c->x + 1u && y >= c->y && y <= c->y + 1u)
            return i;
    }
    return -1;
}

/* 1 when in-map tile (x,y) is WATER under `costs`: naval-open (finite,
 * non-zero NAVAL enter cost) AND land-blocked (IMPASSABLE for LAND) — the
 * surface-water naval layer of movement.h. Requiring the land block keeps
 * placeholder tables (where boats nominally enter everything) from turning
 * ordinary grass into "ports": with no land-blocked tile anywhere there is
 * no naval layer to board onto and the amphibious plan never starts. */
static int ai_tile_is_naval_water(const realmrun_map *m,
                                  const realmrun_move_cost_table *t,
                                  unsigned x, unsigned y, int use_slot0)
{
    if (!m || x >= m->width || y >= m->height) return 0;
    uint16_t n = ai_tile_cost(t, REALMRUN_MOVE_NAVAL, m, x, y, use_slot0);
    if (n == REALMRUN_COST_IMPASSABLE || n == 0u) return 0;
    return ai_tile_cost(t, REALMRUN_MOVE_LAND, m, x, y, use_slot0) ==
           REALMRUN_COST_IMPASSABLE;
}

static realmrun_err ai_flood_acquire(const realmrun_game *g,
                                     const realmrun_ai_config *cfg,
                                     const realmrun_move_cost_table *costs,
                                     realmrun_move_type mt, unsigned sx, unsigned sy,
                                     realmrun_path_scratch *local, void **owned,
                                     realmrun_path_flood *flood)
{
    *owned = NULL;
    realmrun_path_scratch *sc = (cfg && cfg->path_scratch) ? cfg->path_scratch : local;
    if (sc == local) {
        size_t cells = (size_t)g->map->width * g->map->height;
        uint32_t ms = realmrun_move_cost_table_max_step(costs, mt);
        size_t need = realmrun_path_scratch_bytes(cells, ms);
        *owned = need ? malloc(need) : NULL;
        if (!*owned) return REALMRUN_E_NOMEM;
        local->buf = *owned;
        local->size = need;
    }
    return ai_path_flood(g->map, costs, mt, sx, sy, sc, flood,
                         (cfg && cfg->use_slot0) ? 1 : 0);
}

static int ai_tile_has_any_stack(const realmrun_game *g, unsigned x, unsigned y);
static int ai_pick_pier(const realmrun_game *g, const realmrun_move_cost_table *t,
                        unsigned x, unsigned y, int use_slot0,
                        unsigned *px, unsigned *py);
static int nearest_naval_approach(const realmrun_game *g, int side,
                                  int allow_neutral, int can_attack, int can_debark, realmrun_move_type land_mt,
                                  const uint8_t *neutral_claimed, const uint8_t *skip_cities,
                               const struct ai_bumped_tiles *bumped_tiles,
                                  const realmrun_ai_config *cfg,
                                  const realmrun_move_cost_table *costs,
                                  unsigned sx, unsigned sy,
                                  int atk_str, int atk_ratio_x10,
                                  uint16_t max_land_mp, uint16_t cur_mp,
                                  realmrun_point *best_path, size_t *best_len,
                                  uint32_t *best_cost);

/* The city realmrun_game_stack_debark WILL land a NAVAL stack standing on
 * (x,y) onto: a bridge-exact replication of its quay scan (neutral cities
 * first, then own-side; per city the cheapest unoccupied, land-passable
 * footprint tile 8-adjacent to the stack, ties to scan order) so the AI can
 * refuse a debark whose actual landing is NOT the unclaimed neutral target —
 * claimed neutral quays and home ports must not silently receive a fleet
 * that validated its route against a different city. Returns the city index
 * (>= 0) and its landing cost via *out_cost, or -1 when the bridge would
 * find no quay (E_NOT_FOUND). */
static int ai_stack_spotted(const realmrun_game *g, const realmrun_stack *s, int side);

static int ai_predict_debark_city(const realmrun_game *g,
                                  const realmrun_move_cost_table *costs,
                                  int side, unsigned x, unsigned y,
                                  int use_slot0, realmrun_move_type land_mt,
                                  uint16_t *out_cost)
{
    if (out_cost) *out_cost = REALMRUN_COST_IMPASSABLE;
    if (!g || !g->map) return -1;
    for (int pass = 0; pass < 2; pass++) {
        const int want_neutral = (pass == 0);
        int best = -1;
        uint16_t best_c = REALMRUN_COST_IMPASSABLE;
        for (int ci = 0; ci < g->cities.count; ci++) {
            const realmrun_city *c = &g->cities.cities[ci];
            if (c->razed) continue;
            if (c->side != side && c->side != REALMRUN_SIDE_NEUTRAL)
                continue; /* foreign port: the bridge never lands there */
            if ((c->side == REALMRUN_SIDE_NEUTRAL) != want_neutral)
                continue;
            for (unsigned ty = c->y; ty <= c->y + 1u; ty++) {
                for (unsigned tx = c->x; tx <= c->x + 1u; tx++) {
                    int dx = (int)tx - (int)x, dy = (int)ty - (int)y;
                    if (dx < -1 || dx > 1 || dy < -1 || dy > 1 ||
                        (dx == 0 && dy == 0))
                        continue;
                    if (tx >= g->map->width || ty >= g->map->height)
                        continue;
                    int occupied = 0;
                    /* Matches realmrun_game_stack_debark() (src/core/game.c:4407, tests/test_embark.c:185-215): debark also selects the quay by visible occupancy only and paid-bumps in place on a hidden blocker rather than rerouting to another city. */
                    for (int si = 0; si < REALMRUN_STACK_POOL; si++) {
                        const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, si);
                        if (s && s->count && s->x == tx && s->y == ty &&
                            (s->side == side || ai_stack_spotted(g, s, side))) {
                            occupied = 1;
                            break;
                        }
                    }
                    if (occupied) continue;
                    uint16_t cc = ai_tile_cost(
                        costs, land_mt, g->map, tx, ty, use_slot0);
                    if (cc == REALMRUN_COST_IMPASSABLE || cc == 0u)
                        continue;
                    if (best < 0 || cc < best_c) {
                        best = ci;
                        best_c = cc;
                    }
                }
            }
        }
        if (best >= 0) {
            if (out_cost) *out_cost = best_c;
            return best;
        }
    }
    return -1;
}

/* Nearest OWN port for a land stack cut off from every land target: the
 * least-cost land route to a footprint tile of an own-side city whose PIER
 * (the exact tile the embark bridge boards onto, ai_pick_pier) leads to an
 * actionable naval approach this turn (nearest_naval_approach probe — a
 * boarding tile over a dead lake is never a walk destination the stack
 * would idle on forever), ties to the lowest city index then footprint scan
 * order. Returns the city index and fills best_path[0..*best_len) +
 * *best_cost, or -1 when no own city qualifies or none is land-reachable. */
static int nearest_port_city(const realmrun_game *g, int side,
                             int allow_neutral, int can_attack, int can_debark,
                             realmrun_move_type land_mt,
                             const uint8_t *neutral_claimed,
                             const uint8_t *skip_cities,
                               const struct ai_bumped_tiles *bumped_tiles,
                             const realmrun_ai_config *cfg,
                             const realmrun_move_cost_table *costs,
                             unsigned sx, unsigned sy,
                             int atk_str, int atk_ratio_x10,
                             uint16_t max_land_mp, uint16_t cur_mp,
                             realmrun_point *best_path, size_t *best_len,
                             uint32_t *best_cost)
{
    *best_len = 0;
    *best_cost = 0;

    realmrun_path_scratch local = {NULL, 0};
    void *owned = NULL;
    realmrun_path_flood flood;
    if (ai_flood_acquire(g, cfg, costs, REALMRUN_MOVE_LAND, sx, sy,
                         &local, &owned, &flood) != REALMRUN_OK) {
        free(owned);
        return -1;
    }

    realmrun_path_scratch *sc = (cfg && cfg->path_scratch) ? cfg->path_scratch : &local;
    const int use_slot0 = (cfg && cfg->use_slot0) ? 1 : 0;
    uint32_t walk_cost[REALMRUN_CITY_POOL][4];
    uint8_t walk_detour[REALMRUN_CITY_POOL][4] = {{0}};
    for (int ci = 0; ci < REALMRUN_CITY_POOL; ci++)
        for (int k = 0; k < 4; k++) walk_cost[ci][k] = UINT32_MAX;
    int need_detour = 0;
    struct ai_detour_flood detour_flood = {0};
    realmrun_point cand[REALMRUN_AI_MAX_PATH];
    /* Finish land searches before naval probes reuse the scratch. */
    for (int pass = 0; pass < 2; pass++) {
        if (pass == 1) {
            if (!need_detour) break;
            if (!ai_detour_flood_build(&detour_flood, sc, g, side,
                    cfg ? cfg->diplo : NULL, costs, REALMRUN_MOVE_LAND,
                    (cfg && cfg->use_slot0) ? 1 : 0, max_land_mp, cur_mp, sx, sy,
                    1, 1, 0, 0, 0, NULL, skip_cities, bumped_tiles)) break;
        }
        for (int ci = 0; ci < g->cities.count && ci < REALMRUN_CITY_POOL; ci++) {
            const realmrun_city *c = &g->cities.cities[ci];
            if (c->razed || c->side != side) continue;
            int k = 0;
            for (unsigned ty = c->y; ty <= c->y + 1u; ty++) {
                for (unsigned tx = c->x; tx <= c->x + 1u; tx++) {
                    if (k >= 4) break;
                    int tile = k++;
                    if (tx >= g->map->width || ty >= g->map->height) continue;
                    int boardable = 0;
                    for (int dy = -1; dy <= 1 && !boardable; dy++) {
                        for (int dx = -1; dx <= 1 && !boardable; dx++) {
                            if (dx == 0 && dy == 0) continue;
                            int wx = (int)tx + dx, wy = (int)ty + dy;
                            if (wx < 0 || wy < 0) continue;
                            if (ai_city_footprint_at(g, (unsigned)wx,
                                                     (unsigned)wy) >= 0)
                                continue;
                            if (ai_tile_is_naval_water(g->map, costs,
                                    (unsigned)wx, (unsigned)wy, use_slot0))
                                boardable = 1;
                        }
                    }
                    unsigned px = 0u, py = 0u;
                    if (!boardable || !ai_pick_pier(g, costs, tx, ty,
                                                    use_slot0, &px, &py) ||
                        ai_bumped_tiles_has(bumped_tiles, px, py))
                        continue;
                    size_t len = 0;
                    uint32_t cost = 0;
                    if (pass == 0) {
                        realmrun_err e = realmrun_path_flood_route(&flood, tx, ty,
                                                      cand, REALMRUN_AI_MAX_PATH,
                                                      &len, &cost);
                        if (e == REALMRUN_E_OVERRUN) {
                            need_detour = 1;
                            continue;
                        }
                        if (e != REALMRUN_OK) continue;
                        if (ai_path_hits_bumped_tile(bumped_tiles, cand, len)) {
                            need_detour = 1;
                            continue;
                        }
                        int blocked = 0;
                        for (size_t j = 1; j < len; j++) {
                            int fci = ai_city_footprint_at(g, cand[j].x, cand[j].y);
                            if (fci >= 0 && g->cities.cities[fci].side != side)
                                blocked = 1;
                            if (ai_tile_has_visible_foreign_stack(g, side, cand[j].x, cand[j].y)) {
                                blocked = 1;
                                break;
                            }
                        }
                        if (len > 1 && (ai_path_hits_nonhostile_city(
                                            g, side, 0, NULL, cfg ? cfg->diplo : NULL, skip_cities, -1, cand, len) || blocked ||
                                            ai_path_exceeds_step_mp(g->map, costs, REALMRUN_MOVE_LAND, cand, len - 1,
                                                (cfg && cfg->use_slot0) ? 1 : 0, max_land_mp, cur_mp))) {
                            need_detour = 1;
                            continue;
                        }
                    } else {
                        if (!ai_detour_flood_query(&detour_flood, g, costs, REALMRUN_MOVE_LAND,
                                (cfg && cfg->use_slot0) ? 1 : 0, tx, ty,
                                cand, REALMRUN_AI_MAX_PATH, &len, &cost, 0))
                            continue;
                    }
                    if (cost < walk_cost[ci][tile]) {
                        walk_cost[ci][tile] = cost;
                        walk_detour[ci][tile] = (uint8_t)pass;
                    }
                }
            }
        }
    }
    int best_ci = -1;
    unsigned best_tx = 0u, best_ty = 0u;
    uint32_t best_cost_v = UINT32_MAX;
    uint8_t best_detour = 0;
    realmrun_point npath[REALMRUN_AI_MAX_PATH];
    for (int ci = 0; ci < g->cities.count && ci < REALMRUN_CITY_POOL; ci++) {
        const realmrun_city *c = &g->cities.cities[ci];
        if (c->razed || c->side != side) continue;
        for (int k = 0; k < 4; k++) {
            if (walk_cost[ci][k] == UINT32_MAX) continue;
            if (best_ci >= 0 && (walk_cost[ci][k] > best_cost_v ||
                (walk_cost[ci][k] == best_cost_v && ci >= best_ci))) continue;
            unsigned tx = c->x + (unsigned)(k % 2);
            unsigned ty = c->y + (unsigned)(k / 2);
            unsigned px = 0u, py = 0u;
            if (!ai_pick_pier(g, costs, tx, ty, use_slot0, &px, &py) ||
                ai_bumped_tiles_has(bumped_tiles, px, py)) continue;
            uint16_t pier_cost = ai_tile_cost(costs, REALMRUN_MOVE_NAVAL,
                                              g->map, px, py, use_slot0);
            uint16_t rem_after_walk = (walk_cost[ci][k] < (uint32_t)cur_mp)
                ? (uint16_t)(cur_mp - (uint16_t)walk_cost[ci][k]) : 0u;
            if (pier_cost == REALMRUN_COST_IMPASSABLE ||
                !(max_land_mp == UINT16_MAX || pier_cost <= max_land_mp ||
                  pier_cost <= rem_after_walk)) continue;
            uint16_t rem_after_embark = (rem_after_walk > pier_cost)
                ? (uint16_t)(rem_after_walk - pier_cost) : 0u;
            size_t nlen = 0;
            uint32_t ncost = 0;
            if (nearest_naval_approach(g, side, allow_neutral, can_attack,
                    can_debark, land_mt, neutral_claimed, skip_cities,
                    bumped_tiles, cfg, costs, px, py, atk_str, atk_ratio_x10,
                    max_land_mp, rem_after_embark, npath, &nlen, &ncost) < 0)
                continue;
            best_ci = ci;
            best_tx = tx;
            best_ty = ty;
            best_cost_v = walk_cost[ci][k];
            best_detour = walk_detour[ci][k];
        }
    }
    if (best_ci >= 0) {
        if (!best_detour) {
            if (ai_path_flood(g->map, costs, REALMRUN_MOVE_LAND, sx, sy,
                             sc, &flood, use_slot0) != REALMRUN_OK ||
                realmrun_path_flood_route(&flood, best_tx, best_ty, best_path,
                    REALMRUN_AI_MAX_PATH, best_len, best_cost) != REALMRUN_OK)
                best_ci = -1;
        } else {
            if (!ai_detour_flood_build(&detour_flood, sc, g, side,
                    cfg ? cfg->diplo : NULL, costs, REALMRUN_MOVE_LAND,
                    use_slot0, max_land_mp, cur_mp, sx, sy,
                    1, 1, 0, 0, 0, NULL, skip_cities, bumped_tiles) ||
                !ai_detour_flood_query(&detour_flood, g, costs,
                    REALMRUN_MOVE_LAND, use_slot0, best_tx, best_ty, best_path,
                    REALMRUN_AI_MAX_PATH, best_len, best_cost, 0))
                best_ci = -1;
        }
    }
    free(owned);
    return best_ci;
}

/* Nearest amphibious destination for a NAVAL stack: the least-cost water
 * route to a "pier approach" tile that the NAVAL flood actually reaches (so
 * it is sail-passage water; the stack's own start tile counts when it already
 * sits alongside a target). Actionable approaches only:
 *   - NEUTRAL cities: any off-footprint tile of the FULL footprint ring —
 *     debark lands on a footprint tile and the anchor-step below reaches the
 *     anchor from anywhere on the footprint, so east/south water works too;
 *   - ENEMY cities: tiles 8-neighbour-adjacent to a defended footprint tile,
 *     or to the anchor for undefended ports when allowed.
 * can_debark is realmrun_stack_naval_kind(s) == 0: native naval stacks cannot
 * debark onto undefended neutral or enemy ports, matching
 * realmrun_game_stack_debark().
 * Same target filter as the land finder
 * (neutral task caps + diplomacy). Ties: lowest city index, then ring scan
 * order. Returns the city index and fills best_path[0..*best_len) +
 * *best_cost, or -1 when no target has a naval-reachable approach. */
static int nearest_naval_approach(const realmrun_game *g, int side,
                                  int allow_neutral, int can_attack, int can_debark, realmrun_move_type land_mt,
                                  const uint8_t *neutral_claimed, const uint8_t *skip_cities,
                               const struct ai_bumped_tiles *bumped_tiles,
                                  const realmrun_ai_config *cfg,
                                  const realmrun_move_cost_table *costs,
                                  unsigned sx, unsigned sy,
                                  int atk_str, int atk_ratio_x10,
                                  uint16_t max_land_mp, uint16_t cur_mp,
                                  realmrun_point *best_path, size_t *best_len,
                                  uint32_t *best_cost)
{
    *best_len = 0;
    *best_cost = 0;
    realmrun_path_scratch local = {NULL, 0};
    void *owned = NULL;
    realmrun_path_flood flood;
    if (ai_flood_acquire(g, cfg, costs, REALMRUN_MOVE_NAVAL, sx, sy,
                         &local, &owned, &flood) != REALMRUN_OK) {
        free(owned);
        return -1;
    }

    realmrun_path_scratch *sc = (cfg && cfg->path_scratch) ? cfg->path_scratch : &local;
    int need_detour = 0;
    struct ai_detour_flood detour_flood = {0};
    realmrun_point cand[REALMRUN_AI_MAX_PATH];
    int best = -1;
    int best_attackable = -1;
    int best_ring = INT_MAX;
    const int tactical = g->arms != NULL || g->lookup != NULL;
    for (int pass = 0; pass < 2; pass++) {
        if (pass == 1) {
            if (!need_detour) break;
            if (!ai_detour_flood_build(&detour_flood, sc, g, side,
                    cfg ? cfg->diplo : NULL, costs, REALMRUN_MOVE_NAVAL,
                    (cfg && cfg->use_slot0) ? 1 : 0, max_land_mp, cur_mp, sx, sy,
                    1, 1, atk_str, atk_ratio_x10, allow_neutral, neutral_claimed, skip_cities, bumped_tiles)) break;
        }
        for (int ci = 0; ci < g->cities.count; ci++) {
            if (skip_cities && skip_cities[ci]) continue;
            const realmrun_city *c = &g->cities.cities[ci];
            if (c->side == REALMRUN_SIDE_NEUTRAL && neutral_claimed &&
                neutral_claimed[ci])
                continue;
            if (!city_is_target(c, side, allow_neutral, cfg ? cfg->diplo : NULL))
                continue;
            const int neutral = (c->side == REALMRUN_SIDE_NEUTRAL);
            const int defended = ai_city_has_visible_foreign_stack(g, side, ci);
            if (!can_debark && !defended) continue;
            const int anchor_visible = !g->fog.bits || realmrun_fog_visible(&g->fog, side, c->x, c->y);
            uint16_t anchor_cost = 0;
            /* Undefended enemy amphibious capture intentionally targets the city anchor (c->x, c->y) only (tests/test_ai_tactics.c:628-728). */
            if (!neutral && !defended) {
                if (!can_debark) {
                    continue;
                } else {
                    anchor_cost = ai_tile_cost(costs, land_mt, g->map, c->x, c->y,
                                                 (cfg && cfg->use_slot0) ? 1 : 0);
                    if (anchor_cost == REALMRUN_COST_IMPASSABLE ||
                        (max_land_mp != UINT16_MAX && anchor_cost > max_land_mp && anchor_cost > cur_mp))
                        continue;
                    if (anchor_visible) {
                        int visible_anchor_stack = 0;
                        for (int j = 0; j < REALMRUN_STACK_POOL; j++) {
                            const realmrun_stack *q = realmrun_stack_at_const(&g->stacks, j);
                            if (q && q->count > 0 && q->x == c->x && q->y == c->y &&
                                realmrun_game_stack_visible_to(g, q, side, 0)) {
                                visible_anchor_stack = 1;
                                break;
                            }
                        }
                        if (visible_anchor_stack)
                            continue;
                    }
                }
            }
            const int rx2 = (int)c->x + 1 + (neutral || defended);
            const int ry2 = (int)c->y + 1 + (neutral || defended);
            for (int ty = (int)c->y - 1; ty <= ry2; ty++) {
                if (ty < 0 || ty >= (int)g->map->height) continue;
                for (int tx = (int)c->x - 1; tx <= rx2; tx++) {
                    int ring_ord = (ty - ((int)c->y - 1)) * 4 + (tx - ((int)c->x - 1));
                    if (tx < 0 || tx >= (int)g->map->width) continue;
                    if (tx >= (int)c->x && tx <= (int)c->x + 1 &&
                        ty >= (int)c->y && ty <= (int)c->y + 1)
                        continue; /* on the footprint itself */
                    int attackable = 1;
                    uint16_t landing_cost = anchor_cost;
                    if (neutral && !defended) {
                        /* Actionable landing, checked with the SAME predicate the
                         * debark decision uses (ai_predict_debark_city): the
                         * bridge-exact quay pick from this approach tile must
                         * land on an UNCLAIMED neutral city — a cheaper claimed
                         * quay or a home port beside the tile would have the
                         * fleet stall at an approach that validation accepted. */
                        uint16_t pc = 0;
                        int lc = ai_predict_debark_city(g, costs, side,
                                                        (unsigned)tx, (unsigned)ty,
                                                        (cfg && cfg->use_slot0) ? 1 : 0,
                                                        land_mt, &pc);
                        if (lc != ci || ai_city_has_visible_foreign_stack(g, side, ci) ||
                            (max_land_mp != UINT16_MAX && pc > max_land_mp && pc > cur_mp))
                            continue;
                        landing_cost = pc;
                    } else if (defended) {
                        if (!can_attack) continue;
                        unsigned atx, aty;
                        if (!ai_adjacent_city_defender(g, side, cfg ? cfg->diplo : NULL,
                                                       g->arms != NULL || g->lookup != NULL,
                                                       ci, c, (unsigned)tx, (unsigned)ty,
                                                       &atx, &aty))
                            continue;
                        if (atk_str > 0 && atk_ratio_x10 > 0) {
                            int def_str = tactical
                                ? ai_effective_foreign_strength(g, side, atx, aty, ci,
                                                                cfg ? cfg->diplo : NULL)
                                : foreign_stack_strength(g, side, atx, aty,
                                                          cfg ? cfg->diplo : NULL);
                            attackable = (def_str > 0 && atk_str * 10 >=
                                          def_str * atk_ratio_x10) ? 1 : 0;
                            if (!attackable)
                                continue;
                        }
                    }
                    size_t len = 0;
                    uint32_t cost = 0;
                    if (pass == 0) {
                        realmrun_err e = realmrun_path_flood_route(&flood, (unsigned)tx, (unsigned)ty,
                                                      cand, REALMRUN_AI_MAX_PATH,
                                                      &len, &cost);
                        if (e == REALMRUN_E_OVERRUN) {
                            need_detour = 1;
                            continue;
                        }
                        if (e != REALMRUN_OK) continue;
                        if (ai_path_hits_bumped_tile(bumped_tiles, cand, len)) {
                            need_detour = 1;
                            continue;
                        }
                        int blocked = 0;
                        for (size_t j = 1; j < len; j++) {
                            int fci = ai_city_footprint_at(g, cand[j].x, cand[j].y);
                            if (fci >= 0 && g->cities.cities[fci].side != side)
                                blocked = 1;
                            if (ai_tile_has_visible_foreign_stack(g, side, cand[j].x, cand[j].y)) {
                                blocked = 1;
                                break;
                            }
                        }
                        if (len > 1 && (blocked || ai_path_hits_nonhostile_city(
                                            g, side, allow_neutral, neutral_claimed, cfg ? cfg->diplo : NULL, skip_cities, -1, cand, len) ||
                                            ai_path_exceeds_step_mp(g->map, costs, REALMRUN_MOVE_NAVAL, cand, len - 1,
                                                (cfg && cfg->use_slot0) ? 1 : 0, max_land_mp, cur_mp))) {
                            need_detour = 1;
                            continue;
                        }
                    } else {
                        if (!ai_detour_flood_query(&detour_flood, g, costs, REALMRUN_MOVE_NAVAL,
                                (cfg && cfg->use_slot0) ? 1 : 0, (unsigned)tx, (unsigned)ty,
                                cand, REALMRUN_AI_MAX_PATH, &len, &cost, 0))
                            continue;
                    }
                    if (max_land_mp != UINT16_MAX && landing_cost > max_land_mp &&
                        cost + landing_cost > (uint32_t)cur_mp) continue;
                    if (attackable > best_attackable ||
                        (attackable == best_attackable &&
                         (cost < *best_cost ||
                          (cost == *best_cost && best >= 0 &&
                           (ci < best || (ci == best && ring_ord < best_ring)))))) {
                        best = ci;
                        best_ring = ring_ord;
                        best_attackable = attackable;
                        *best_cost = cost;
                        *best_len = len;
                        memcpy(best_path, cand, len * sizeof(*best_path));
                    }
                }
            }
        }
    }
    free(owned);
    return best;
}

/* A neutral target city whose footprint is 8-neighbour-adjacent to (x,y) —
 * the debark quay — honoring the same neutral-task filters as the target
 * scan, or -1. Fixed city-index order (deterministic). */
static int adjacent_neutral_target_city(const realmrun_game *g, int side,
                                        int cur_allow_neutral, int reserved_neutral,
                                        const uint8_t *neutral_claimed,
                                        const uint8_t *skip_cities,
                                        const realmrun_diplo_state *diplo,
                                        unsigned x, unsigned y)
{
    for (int i = 0; i < g->cities.count; i++) {
        const realmrun_city *c = &g->cities.cities[i];
        if (c->razed || c->side != REALMRUN_SIDE_NEUTRAL ||
            ai_city_has_visible_foreign_stack(g, side, i)) continue;
        if (!((!neutral_claimed || !neutral_claimed[i]) &&
              (i == reserved_neutral || cur_allow_neutral))) continue;
        if (skip_cities && skip_cities[i]) continue;
        (void)side; (void)diplo; /* neutral is always a hostile target */
        for (unsigned ty = c->y; ty <= c->y + 1u; ty++) {
            for (unsigned tx = c->x; tx <= c->x + 1u; tx++) {
                int dx = (int)tx - (int)x, dy = (int)ty - (int)y;
                if (dx >= -1 && dx <= 1 && dy >= -1 && dy <= 1 && (dx || dy))
                    return i;
            }
        }
    }
    return -1;
}

/* First hostile city with an adjacent defender,
 * or an adjacent undefended anchor when allowed. */
static int adjacent_enemy_target_city(const realmrun_game *g, int side,
                                      int allow_neutral, const uint8_t *neutral_claimed,
                                      int reserved_neutral,
                                      int allow_undef_enemy, int can_attack,
                                      int preferred_city,
                                      const uint8_t *skip_cities, realmrun_move_type land_mt,
                                      int atk_str, int atk_ratio_x10,
                                      const realmrun_diplo_state *diplo,
                                      unsigned x, unsigned y,
                                      const realmrun_move_cost_table *costs,
                                      int use_slot0, uint16_t move_points)
{
    const int have_preferred = preferred_city >= 0 && preferred_city < g->cities.count;
    int fallback = -1;
    for (int scan = -have_preferred; scan < g->cities.count; scan++) {
        int i = scan < 0 ? preferred_city : scan;
        if (scan >= 0 && have_preferred && i == preferred_city) continue;
        if (skip_cities && skip_cities[i]) continue;
        const realmrun_city *c = &g->cities.cities[i];
        if (c->razed) continue;
        if (c->side == REALMRUN_SIDE_NEUTRAL) {
            if (!ai_city_has_visible_foreign_stack(g, side, i) ||
                (neutral_claimed && neutral_claimed[i]) ||
                (i != reserved_neutral && !allow_neutral)) continue;
        } else if (!city_is_target(c, side, 0, diplo)) continue;
        if (ai_city_has_visible_foreign_stack(g, side, i)) {
            if (!can_attack) continue;
            unsigned atx, aty;
            if (ai_adjacent_city_defender(g, side, diplo,
                                          g->arms != NULL || g->lookup != NULL,
                                          i, c, x, y, &atx, &aty)) {
                int def_str = (g->arms != NULL || g->lookup != NULL)
                    ? ai_effective_foreign_strength(g, side, atx, aty, i, diplo)
                    : foreign_stack_strength(g, side, atx, aty, diplo);
                if (def_str > 0 && (atk_str <= 0 || atk_ratio_x10 <= 0 ||
                                   atk_str * 10 >= def_str * atk_ratio_x10))
                    return i;
                if (fallback < 0)
                    fallback = i;
            }
        /* Undefended enemy amphibious capture intentionally targets the city anchor (c->x, c->y) only (tests/test_ai_tactics.c:628-728). */
        } else if (allow_undef_enemy && ai_chebyshev(x, y, c->x, c->y) == 1u) {
            const int anchor_visible = !g->fog.bits || realmrun_fog_visible(&g->fog, side, c->x, c->y);
            if (anchor_visible) {
                int visible_anchor_stack = 0;
                for (int j = 0; j < REALMRUN_STACK_POOL; j++) {
                    const realmrun_stack *q = realmrun_stack_at_const(&g->stacks, j);
                    if (q && q->count > 0 && q->x == c->x && q->y == c->y &&
                        realmrun_game_stack_visible_to(g, q, side, 0)) {
                        visible_anchor_stack = 1;
                        break;
                    }
                }
                if (visible_anchor_stack)
                    continue;
            }
            uint16_t step = ai_tile_cost(costs, land_mt, g->map,
                                         c->x, c->y, use_slot0);
            if (step != REALMRUN_COST_IMPASSABLE && move_points >= step)
                return i;
        }
    }
    return fallback;
}

/* 1 when ANY live stack (own side included — the debark bridge's
 * game_live_stack_at_tile predicate: used AND count > 0) stands on (x,y). */
static int ai_tile_has_any_stack(const realmrun_game *g, unsigned x, unsigned y)
{
    for (int j = 0; j < REALMRUN_STACK_POOL; j++) {
        const realmrun_stack *q = realmrun_stack_at_const(&g->stacks, j);
        if (q && q->count > 0 && q->x == x && q->y == y) return 1;
    }
    return 0;
}

/* The pier tile realmrun_game_stack_embark boards onto from footprint tile
 * (x,y): the cheapest 8-neighbour tile that is in-map, off every city
 * footprint, unoccupied (any live stack) and real WATER (ai_tile_is_naval_
 * water: naval-open AND land-blocked — the AI never boards onto land, even
 * under placeholder tables where boats nominally enter everything) —
 * replicating the bridge's dy/dx scan order and strict cheaper-than
 * tie-break so the AI probes the water component it will actually enter
 * (a port between two disconnected lakes must not probe one and board into
 * the other). Returns 1 and fills *px,*py, else 0. */
static int ai_pick_pier(const realmrun_game *g, const realmrun_move_cost_table *t,
                        unsigned x, unsigned y, int use_slot0,
                        unsigned *px, unsigned *py)
{
    int best_dx = 0, best_dy = 0, have = 0;
    uint16_t best = REALMRUN_COST_IMPASSABLE;
    for (int dy = -1; dy <= 1; dy++) {
        for (int dx = -1; dx <= 1; dx++) {
            if (dx == 0 && dy == 0) continue;
            int nx = (int)x + dx, ny = (int)y + dy;
            if (nx < 0 || ny < 0 ||
                nx >= (int)g->map->width || ny >= (int)g->map->height)
                continue;
            if (ai_city_footprint_at(g, (unsigned)nx, (unsigned)ny) >= 0)
                continue;
            if (ai_tile_has_any_stack(g, (unsigned)nx, (unsigned)ny))
                continue;
            if (!ai_tile_is_naval_water(g->map, t, (unsigned)nx, (unsigned)ny, use_slot0))
                continue;
            uint16_t c = ai_tile_cost(t, REALMRUN_MOVE_NAVAL,
                                      g->map, (unsigned)nx,
                                      (unsigned)ny, use_slot0);
            if (c == REALMRUN_COST_IMPASSABLE || c == 0u) continue;
            if (!have || c < best) {
                have = 1;
                best = c;
                best_dx = dx;
                best_dy = dy;
            }
        }
    }
    if (!have) return 0;
    *px = (unsigned)((int)x + best_dx);
    *py = (unsigned)((int)y + best_dy);
    return 1;
}

static int ai_stack_spotted(const realmrun_game *g, const realmrun_stack *s, int side)
{
    return realmrun_game_stack_visible_to(g, s, side, 0);
}
static int ai_city_threatened(const realmrun_game *g, int side,
                              unsigned cx, unsigned cy,
                              const realmrun_diplo_state *diplo)
{
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, i);
        if (!s || s->side == side || !side_is_hostile(diplo, side, s->side) ||
            !ai_stack_spotted(g, s, side))
            continue;
        if (ai_chebyshev(s->x, s->y, cx, cy) <= 6u)
            return 1;
    }
    return 0;
}

static int ai_stack_has_hero(const realmrun_stack *s)
{
    if (!s) return 0;
    for (int u = 0; u < s->count; u++) {
        if (s->units[u].kind >= REALMRUN_GAME_HERO_KIND_BASE)
            return 1;
    }
    return 0;
}

static int ai_has_defended_enemy_city_near(const realmrun_game *g, int side,
                                         unsigned x, unsigned y,
                                         const realmrun_diplo_state *diplo)
{
    for (int ci = 0; ci < g->cities.count; ci++) {
        const realmrun_city *c = &g->cities.cities[ci];
        if (c->razed || c->side == side || c->side == REALMRUN_SIDE_NEUTRAL)
            continue;
        if (!side_is_hostile(diplo, side, c->side))
            continue;
        if (ai_chebyshev(x, y, c->x, c->y) > 8u)
            continue;
        for (int si = 0; si < REALMRUN_STACK_POOL; si++) {
            const realmrun_stack *st = realmrun_stack_at_const(&g->stacks, si);
            if (st && st->side != side && st->count > 0 &&
                ai_city_footprint_at(g, st->x, st->y) == ci)
                return 1;
        }
    }
    return 0;
}

static uint32_t ai_trace_merge_cost(const realmrun_game *g, int side,
                                    const realmrun_move_cost_table *costs,
                                    realmrun_move_type mt, int use_slot0,
                                    unsigned sx, unsigned sy,
                                    unsigned dx, unsigned dy)
{
    uint32_t total = 0u;
    unsigned cx = sx, cy = sy;
    for (int step = 0; step < 3 && (cx != dx || cy != dy); step++) {
        if (cx < dx) cx++;
        else if (cx > dx) cx--;
        if (cy < dy) cy++;
        else if (cy > dy) cy--;
        uint16_t c = ai_tile_cost(costs, mt, g->map, cx, cy, use_slot0);
        if (c == REALMRUN_COST_IMPASSABLE)
            return REALMRUN_COST_IMPASSABLE;
        if ((cx != dx || cy != dy) && tile_has_foreign_stack(g, side, cx, cy))
            return REALMRUN_COST_IMPASSABLE;
        total += (uint32_t)c;
    }
    return (cx == dx && cy == dy) ? total : REALMRUN_COST_IMPASSABLE;
}

static void ai_pre_march_merge(realmrun_game *g, int side, int difficulty,
                               const realmrun_move_cost_table *costs,
                               int use_slot0,
                               const realmrun_diplo_state *diplo)
{
    if (!g || !g->map || !costs) return;
    for (int si = 0; si < REALMRUN_STACK_POOL; si++) {
        realmrun_stack *s = realmrun_stack_at(&g->stacks, si);
        if (!s || s->side != side || s->count <= 0 || s->count >= REALMRUN_STACK_MAX_UNITS)
            continue;
        uint16_t budget = realmrun_stack_move_points(s);
        if (budget == 0u) continue;

        /* Do not pull the sole garrison out of an owned city under nearby threat. */
        int on_city = ai_city_footprint_at(g, s->x, s->y);
        if (on_city >= 0 && g->cities.cities[on_city].side == side &&
            ai_city_threatened(g, side, g->cities.cities[on_city].x,
                               g->cities.cities[on_city].y, diplo)) {
            int other_here = 0;
            for (int oj = 0; oj < REALMRUN_STACK_POOL; oj++) {
                if (oj == si) continue;
                const realmrun_stack *os = realmrun_stack_at_const(&g->stacks, oj);
                if (os && os->side == side && os->count > 0 &&
                    ai_city_footprint_at(g, os->x, os->y) == on_city) {
                    other_here = 1;
                    break;
                }
            }
            if (!other_here)
                continue;
        }

        int s_hero = ai_stack_has_hero(s);
        int best_di = -1;
        uint32_t best_cost = UINT32_MAX;
        realmrun_move_type mt = (realmrun_move_type)s->move_type;
        unsigned max_merge_dist = (difficulty >= 2 &&
                                   ai_has_defended_enemy_city_near(
                                       g, side, s->x, s->y, diplo))
                                      ? 3u
                                      : 2u;

        for (int di = 0; di < REALMRUN_STACK_POOL; di++) {
            if (di == si) continue;
            const realmrun_stack *d = realmrun_stack_at_const(&g->stacks, di);
            if (!d || d->side != side || d->count <= 0 || d->move_type != s->move_type)
                continue;
            if (d->count + s->count > REALMRUN_STACK_MAX_UNITS)
                continue;
            unsigned dist = ai_chebyshev(s->x, s->y, d->x, d->y);
            if (dist > max_merge_dist)
                continue;
            int d_hero = ai_stack_has_hero(d);
            /* Avoid oscillating back and forth between symmetric pairs:
             * merge smaller into hero-led / larger, or higher index into lower. */
            if (!d_hero && s_hero) continue;
            if (d_hero == s_hero) {
                if (d->count < s->count) continue;
                if (d->count == s->count && di > si) continue;
            }
            if (dist == 0u) {
                best_di = di;
                best_cost = 0u;
                break;
            }
            uint32_t mcost = ai_trace_merge_cost(g, side, costs, mt, use_slot0,
                                                 s->x, s->y, d->x, d->y);
            if (mcost < REALMRUN_COST_IMPASSABLE && mcost <= budget && mcost < best_cost) {
                best_di = di;
                best_cost = mcost;
            }
        }
        if (best_di >= 0) {
            unsigned orig_x = s->x, orig_y = s->y;
            uint16_t orig_mp[REALMRUN_STACK_MAX_UNITS] = {0};
            uint8_t orig_spent = s->spent_zero_cap;
            for (int k = 0; k < s->count; k++) orig_mp[k] = s->units[k].move_points;
            const realmrun_stack *d = realmrun_stack_at_const(&g->stacks, best_di);
            unsigned dx = d->x, dy = d->y;
            if (best_cost > 0u) {
                realmrun_stack_set_pos(s, dx, dy);
                realmrun_stack_spend_with_bonus(s, (uint16_t)best_cost, realmrun_game_side_bonus(g, side)->move);
            }
            if (realmrun_game_merge_stacks(g, costs, use_slot0, best_di, si) == REALMRUN_OK) {
                if (best_cost > 0u)
                    realmrun_fog_reveal(&g->fog, side, dx, dy,
                                        realmrun_game_stack_sight(g,
                                            realmrun_stack_at_const(&g->stacks, best_di)));
            } else {
                realmrun_stack_set_pos(s, orig_x, orig_y);
                for (int k = 0; k < s->count; k++) s->units[k].move_points = orig_mp[k];
                s->spent_zero_cap = orig_spent;
            }
        }
    }
}

static int ai_tag_power_score(const realmrun_game *g, const char *tag)
{
    if (!g || !tag || !tag[0]) return 0;
    realmrun_unit_spec spec;
    realmrun_game_unit_spec(g, tag, 0, &spec);
    int str = REALMRUN_GAME_UNIT_STRENGTH;
    int hits = REALMRUN_GAME_UNIT_HITS;
    if (g->arms && g->arm_count > 0) {
        for (size_t k = 0; k < g->arm_count; k++) {
            if (ai_ci_eq(g->arms[k].id, tag) || ai_ci_eq(g->arms[k].name, tag)) {
                if (g->arms[k].stats[REALMRUN_ARM_STAT_STRENGTH] > 0)
                    str = (int)g->arms[k].stats[REALMRUN_ARM_STAT_STRENGTH];
                if (g->arms[k].stats[REALMRUN_ARM_STAT_HITS] > 0)
                    hits = (int)g->arms[k].stats[REALMRUN_ARM_STAT_HITS];
                break;
            }
        }
    }
    int turns = spec.build_turns > 0 ? (int)spec.build_turns : 1;
    int mv = (int)spec.move_max;
    if (mv <= 0) mv = 12;
    return (str * 4 + hits * 6 + mv / 3) * 10 / turns +
           (spec.move_type == REALMRUN_MOVE_FLYING ? 8 : 0);
}

static int ai_city_has_tag(const realmrun_city *c, const char *tag)
{
    for (int s = 0; s < c->prod_count; s++) {
        if (ai_ci_eq(c->prod[s], tag)) return 1;
    }
    return 0;
}

static void ai_buy_stronger_slot_if_rich(realmrun_game *g, int side,
                                         const realmrun_diplo_state *diplo)
{
    if (!g || g->sides[side].treasury < 600) return;
    for (int ci = 0; ci < g->cities.count; ci++) {
        const realmrun_city *c = &g->cities.cities[ci];
        if (c->razed || c->side != side || c->level < 2u ||
            c->prod_count <= 0 || c->prod_count >= REALMRUN_CITY_PROD_SLOTS)
            continue;
        if (ai_city_threatened(g, side, c->x, c->y, diplo))
            continue;

        int cur_best = 0;
        for (int s = 0; s < c->prod_count; s++) {
            int sc = ai_tag_power_score(g, c->prod[s]);
            if (sc > cur_best) cur_best = sc;
        }

        const char *best_tag = NULL;
        int best_sc = cur_best;
        for (int oci = 0; oci < g->cities.count; oci++) {
            const realmrun_city *oc = &g->cities.cities[oci];
            if (oc->razed || oc->side != side) continue;
            for (int os = 0; os < oc->prod_count; os++) {
                if (!oc->prod[os][0] || ai_city_has_tag(c, oc->prod[os])) continue;
                int sc = ai_tag_power_score(g, oc->prod[os]);
                if (sc > best_sc) {
                    best_sc = sc;
                    best_tag = oc->prod[os];
                }
            }
        }
        if (g->arms && g->arm_count > 0) {
            for (size_t k = 0; k < g->arm_count; k++) {
                const realmrun_arm *a = &g->arms[k];
                const char *tag = a->id[0] ? a->id : a->name;
                if (!tag[0] || strlen(tag) >= REALMRUN_CITY_TAG_MAX) continue;
                uint16_t cost = (uint16_t)((unsigned)a->raw[REALMRUN_ARM_OFF_COST] |
                                           ((unsigned)a->raw[REALMRUN_ARM_OFF_COST + 1] << 8));
                uint8_t bld = a->stats[REALMRUN_ARM_STAT_BUILD];
                if (cost == 0u || cost > 500u || bld < 1u || bld > 3u)
                    continue;
                realmrun_unit_spec spec;
                realmrun_game_unit_spec(g, tag, 0, &spec);
                if (spec.move_type == REALMRUN_MOVE_NAVAL)
                    continue;
                if (ai_city_has_tag(c, tag)) continue;
                int sc = ai_tag_power_score(g, tag);
                if (sc > best_sc) {
                    best_sc = sc;
                    best_tag = tag;
                }
            }
        }
        if (best_tag &&
            realmrun_game_buy_prod_slot(g, ci, best_tag) == REALMRUN_OK) {
            return;
        }
    }
}

static void ai_manage_cities_tactical(realmrun_game *g, int side, int difficulty,
                                      const realmrun_diplo_state *diplo)
{
    if (!g || difficulty < 2) return;

    /* Upgrade at most 1 unthreatened level-1/2 owned city when treasury >= 650 */
    if (g->sides[side].treasury >= 650) {
        int up_ci = -1;
        for (int ci = 0; ci < g->cities.count; ci++) {
            const realmrun_city *c = &g->cities.cities[ci];
            if (c->razed || c->side != side || c->level < 1u || c->level >= 3u) continue;
            if (ai_city_threatened(g, side, c->x, c->y, diplo)) continue;
            up_ci = ci;
            if (c->level == 1u) break;
        }
        if (up_ci >= 0)
            (void)realmrun_game_upgrade_city(g, up_ci);
    }

    /* Reinforce at most one city with a nearby hostile stack. */
    if (g->sides[side].treasury >= 500) {
        for (int ci = 0; ci < g->cities.count; ci++) {
            const realmrun_city *c = &g->cities.cities[ci];
            if (c->razed || c->side != side || c->defence == 255u) continue;
            for (int si = 0; si < REALMRUN_STACK_POOL; si++) {
                const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, si);
                if (!s || s->side == side || !side_is_hostile(diplo, side, s->side) ||
                    ai_chebyshev(s->x, s->y, c->x, c->y) > 6u) continue;
                (void)realmrun_game_upgrade_walls(g, ci);
                goto walls_done;
            }
        }
    }
walls_done:
    /* Buy a stronger production unit slot when still wealthy (>= 600g). */
    ai_buy_stronger_slot_if_rich(g, side, diplo);

    /* Vector safe rear cities (>16 tiles from hostile targets) to frontline city */
    int own_count = realmrun_game_side_city_count(g, side);
    if (own_count < 3) return;
    int frontline_ci = -1;
    unsigned front_dist = UINT32_MAX;
    for (int ci = 0; ci < g->cities.count; ci++) {
        const realmrun_city *c = &g->cities.cities[ci];
        if (c->razed || c->side != side) continue;
        unsigned best_hd = UINT32_MAX;
        for (int hi = 0; hi < g->cities.count; hi++) {
            const realmrun_city *hc = &g->cities.cities[hi];
            if (!city_is_target(hc, side, 1, diplo)) continue;
            unsigned hd = ai_chebyshev(c->x, c->y, hc->x, hc->y);
            if (hd < best_hd) best_hd = hd;
        }
        if (best_hd < front_dist) {
            front_dist = best_hd;
            frontline_ci = ci;
        }
    }
    if (frontline_ci < 0) return;

    for (int ci = 0; ci < g->cities.count; ci++) {
        const realmrun_city *c = &g->cities.cities[ci];
        if (c->razed || c->side != side || ci == frontline_ci) continue;
        unsigned best_hd = UINT32_MAX;
        for (int hi = 0; hi < g->cities.count; hi++) {
            const realmrun_city *hc = &g->cities.cities[hi];
            if (!city_is_target(hc, side, 1, diplo)) continue;
            unsigned hd = ai_chebyshev(c->x, c->y, hc->x, hc->y);
            if (hd < best_hd) best_hd = hd;
        }
        if (best_hd > 16u && c->vector_to != frontline_ci)
            (void)realmrun_city_set_vector(&g->cities, ci, frontline_ci);
        else if (best_hd <= 10u && c->vector_to >= 0)
            (void)realmrun_city_set_vector(&g->cities, ci, -1);
    }
}

static realmrun_capture_disposition ai_pick_capture_disposition(
    const realmrun_game *g, int side, const realmrun_city *c,
    int prev_owner, int difficulty, const realmrun_diplo_state *diplo)
{
    if (!g || !c || difficulty <= 1 || prev_owner == REALMRUN_SIDE_NEUTRAL)
        return REALMRUN_CAPTURE_OCCUPY;
    int own_cities = realmrun_game_side_city_count(g, side);
    if (own_cities < 4 || c->level >= 3u)
        return REALMRUN_CAPTURE_OCCUPY;
    if (difficulty >= 3 && own_cities >= 5 && c->level <= 1u &&
        ai_city_threatened(g, side, c->x, c->y, diplo) &&
        diplo && realmrun_diplo_disposition(diplo, side, prev_owner) >= 80)
        return REALMRUN_CAPTURE_RAZE;
    if (c->level <= 1u && g->sides[side].treasury < 200)
        return REALMRUN_CAPTURE_SACK;
    return REALMRUN_CAPTURE_OCCUPY;
}

static void ai_apply_post_capture_disposition(
    realmrun_game *g, int side, int city_idx, int prev_owner,
    int difficulty, const realmrun_ai_config *cfg)
{
    if (!g || city_idx < 0 || city_idx >= g->cities.count) return;
    realmrun_city *c = &g->cities.cities[city_idx];
    if (c->razed || c->side != side) return;
    realmrun_capture_disposition disp = ai_pick_capture_disposition(
        g, side, c, prev_owner, difficulty, cfg ? cfg->diplo : NULL);
    if (disp == REALMRUN_CAPTURE_SACK) {
        int32_t gold = 0;
        realmrun_city_sack(c, &gold);
        if (gold > 0 && side >= 1 && side < g->side_count) {
            int64_t t = (int64_t)g->sides[side].treasury + gold;
            if (t > INT32_MAX) t = INT32_MAX;
            g->sides[side].treasury = (int32_t)t;
        }
    } else if (disp == REALMRUN_CAPTURE_RAZE) {
        int32_t gold = 0;
        realmrun_city_sack(c, &gold);
        realmrun_city_raze(c);
        for (int ci = 0; ci < g->cities.count; ci++) {
            if (g->cities.cities[ci].vector_to == city_idx)
                g->cities.cities[ci].vector_to = -1;
        }
        if (gold > 0 && side >= 1 && side < g->side_count) {
            int64_t t = (int64_t)g->sides[side].treasury + gold;
            if (t > INT32_MAX) t = INT32_MAX;
            g->sides[side].treasury = (int32_t)t;
        }
        if (prev_owner >= 1 && prev_owner != side && cfg && cfg->diplo_mut)
            realmrun_diplo_record_razing(cfg->diplo_mut, side, prev_owner, 1);
    }
}

static int ai_hero_search_nearby_ruin(realmrun_game *g, int side, int stack_idx,
                                      const realmrun_ai_config *cfg,
                                      const realmrun_move_cost_table *costs,
                                      int use_slot0, int *counted,
                                      realmrun_ai_report *rep, int stationary_only,
                                      struct ai_bumped_tiles *bumped_tiles)
{
    if (!g || !cfg || !cfg->scn || !cfg->ruin_search) return 0;
    realmrun_stack *s = realmrun_stack_at(&g->stacks, stack_idx);
    if (!s || s->side != side || !ai_stack_has_hero(s)) return 0;

    /* 1. Already standing on an unsearched ruin: search immediately. */
    int here = realmrun_ruin_search_index_at(cfg->scn, s->x, s->y);
    if (here >= 0 && !realmrun_ruin_search_done(cfg->ruin_search, here)) {
        realmrun_ruin_search_outcome rr;
        unsigned rx = s->x, ry = s->y;
        if (cfg->on_sage_ruin &&
            cfg->on_sage_ruin(cfg->on_sage_ruin_ctx, side, stack_idx, here)) {
            if (cfg->on_ruin_search)
                cfg->on_ruin_search(cfg->on_ruin_search_ctx, side, stack_idx, rx, ry);
            return 1;
        }
        if (realmrun_ruin_search_apply(cfg->ruin_search, cfg->scn, g, side,
                                       stack_idx, NULL, &rr) == REALMRUN_RUIN_SEARCH_OK &&
            cfg->on_ruin_search) {
            cfg->on_ruin_search(cfg->on_ruin_search_ctx, side, stack_idx, rx, ry);
        }
        return 1;
    }

    if (stationary_only) return 0;
    if (!g->map || s->move_type == REALMRUN_MOVE_NAVAL) return 0;
    uint16_t budget = realmrun_stack_move_points(s);
    if (budget == 0u) return 0;

    const realmrun_placement_table *rt = realmrun_scenario_ruins(cfg->scn);
    if (!rt || rt->count == 0u) return 0;

    realmrun_path_scratch local = {NULL, 0};
    void *owned = NULL;
    realmrun_path_flood flood;
    if (ai_flood_acquire(g, cfg, costs, (realmrun_move_type)s->move_type,
                         s->x, s->y, &local, &owned, &flood) != REALMRUN_OK) {
        free(owned);
        return 0;
    }

    realmrun_point cand[REALMRUN_AI_MAX_PATH];
    realmrun_point best_path[REALMRUN_AI_MAX_PATH];
    size_t best_len = 0;
    uint32_t best_cost = UINT32_MAX;
    realmrun_path_scratch *sc = cfg->path_scratch ? cfg->path_scratch : &local;
    int need_detour = 0;
    struct ai_detour_flood detour_flood = {0};
    for (int pass = 0; pass < 2; pass++) {
        if (pass == 1) {
            if (!need_detour) break;
            if (!ai_detour_flood_build(&detour_flood, sc, g, side,
                    cfg->diplo, costs, (realmrun_move_type)s->move_type,
                    use_slot0, UINT16_MAX, budget, s->x, s->y,
                    1, 0, 0, 0, 0, NULL, NULL, NULL)) break;
        }
        for (unsigned ri = 0; ri < rt->count; ri++) {
            if (realmrun_ruin_search_done(cfg->ruin_search, (int)ri)) continue;
            realmrun_placement rp;
            if (realmrun_placement_get(rt, (uint16_t)ri, &rp) != REALMRUN_OK) continue;
            if (ai_chebyshev(s->x, s->y, rp.x, rp.y) > 6u) continue;
            if (ai_tile_has_visible_foreign_stack(g, side, rp.x, rp.y)) continue;
            size_t len = 0;
            uint32_t cost = 0;
            if (pass == 0) {
                realmrun_err e = realmrun_path_flood_route(&flood, rp.x, rp.y, cand,
                                              REALMRUN_AI_MAX_PATH, &len, &cost);
                if (e == REALMRUN_E_OVERRUN) {
                    need_detour = 1;
                    continue;
                }
                if (e != REALMRUN_OK) continue;
                int blocked = 0;
                for (size_t k = 1; k < len; k++) {
                    if (ai_tile_has_visible_foreign_stack(g, side, cand[k].x, cand[k].y)) {
                        blocked = 1;
                        break;
                    }
                    int pci = ai_city_footprint_at(g, cand[k].x, cand[k].y);
                    if (pci >= 0 && g->cities.cities[pci].side != side) {
                        blocked = 1;
                        break;
                    }
                }
                if (blocked) {
                    need_detour = 1;
                    continue;
                }
            } else {
                if (!ai_detour_flood_query(&detour_flood, g, costs,
                        (realmrun_move_type)s->move_type, use_slot0, rp.x, rp.y,
                        cand, REALMRUN_AI_MAX_PATH, &len, &cost, 0))
                    continue;
            }
            if (len < 2 || cost > budget) continue;
            if (cost < best_cost) {
                best_cost = cost;
                best_len = len;
                memcpy(best_path, cand, len * sizeof(*best_path));
            }
        }
    }
    free(owned);

    if (best_len < 2) return 0;
    for (size_t st = 1; st < best_len; st++) {
        uint16_t step = ai_tile_cost(costs, (realmrun_move_type)s->move_type,
                                     g->map, best_path[st].x, best_path[st].y, use_slot0);
        int rci = ai_city_footprint_at(g, best_path[st].x, best_path[st].y);
        if (tile_has_foreign_stack(g, side, best_path[st].x, best_path[st].y) || (rci >= 0 && g->cities.cities[rci].side != side)) {
            uint16_t mp = realmrun_stack_move_points(s);
            if (step > mp) step = mp;
            realmrun_stack_spend_with_bonus(s, step, realmrun_game_side_bonus(g, side)->move);
            realmrun_fog_reveal(&g->fog, side, s->x, s->y,
                                realmrun_game_stack_sight(g, s));
            rep->blocked++;
            if (bumped_tiles) ai_bumped_tiles_add(bumped_tiles, best_path[st].x, best_path[st].y);
            return 0;
        }
        realmrun_stack_set_pos(s, best_path[st].x, best_path[st].y);
        realmrun_stack_spend_with_bonus(s, step, realmrun_game_side_bonus(g, side)->move);
        realmrun_fog_reveal(&g->fog, side, s->x, s->y,
                            realmrun_game_stack_sight(g, s));
        if (cfg->on_move)
            cfg->on_move(cfg->on_move_ctx, side, stack_idx,
                         best_path[st].x, best_path[st].y);
        if (counted && !*counted) { rep->stacks_moved++; *counted = 1; }
    }
    realmrun_ruin_search_outcome rr;
    unsigned rx = s->x, ry = s->y;
    int ri = realmrun_ruin_search_index_at(cfg->scn, rx, ry);
    if (ri >= 0 && !realmrun_ruin_search_done(cfg->ruin_search, ri) &&
        cfg->on_sage_ruin &&
        cfg->on_sage_ruin(cfg->on_sage_ruin_ctx, side, stack_idx, ri)) {
        if (cfg->on_ruin_search)
            cfg->on_ruin_search(cfg->on_ruin_search_ctx, side, stack_idx, rx, ry);
        return 1;
    }
    if (realmrun_ruin_search_apply(cfg->ruin_search, cfg->scn, g, side,
                                   stack_idx, NULL, &rr) == REALMRUN_RUIN_SEARCH_OK &&
        cfg->on_ruin_search) {
        cfg->on_ruin_search(cfg->on_ruin_search_ctx, side, stack_idx, rx, ry);
    }
    return 1;
}

static realmrun_err ai_cast_best_spell_rng(realmrun_game *g, int side,
                                           int hero_id,
                                           unsigned target_x, unsigned target_y,
                                           realmrun_rng *rng,
                                           int *out_spell_idx,
                                           realmrun_spell_cast_result *out_result);

static uint32_t ai_spell_enchantment(uint16_t effect)
{
    switch (effect) {
    case REALMRUN_EFFECT_GROUP_FLIGHT: return REALMRUN_ENCH_FLY;
    case REALMRUN_EFFECT_GROUP_WALLS: return REALMRUN_ENCH_SHIELD;
    case REALMRUN_EFFECT_LEADERSHIP:
    case REALMRUN_EFFECT_MORALE: return REALMRUN_ENCH_MORALE;
    case REALMRUN_EFFECT_INVISIBILITY: return REALMRUN_ENCH_INVISIBLE;
    case REALMRUN_EFFECT_GROUP_MOVE: return REALMRUN_ENCH_HASTE;
    case REALMRUN_EFFECT_FEAR: return REALMRUN_ENCH_FEAR;
    case REALMRUN_EFFECT_CHAOS: return REALMRUN_ENCH_CHAOS;
    case REALMRUN_EFFECT_ENEMY_CURSE:
    case REALMRUN_EFFECT_ENEMY_DISEASE: return REALMRUN_ENCH_CURSE;
    case REALMRUN_EFFECT_ENEMY_MOVE_PENALTY: return REALMRUN_ENCH_MOVE_PEN_MASK;
    case REALMRUN_EFFECT_ENEMY_SLOW: return REALMRUN_ENCH_SLOW;
    default: return 0u;
    }
}

static int ai_stack_needs_buff(const realmrun_stack *s, uint16_t effect,
                               uint32_t enchantment)
{
    if (effect == REALMRUN_EFFECT_BLESS) {
        for (int i = 0; i < s->count; i++)
            if (!s->units[i].blessed) return 1;
        return 0;
    }
    return (s->ench_mask & enchantment) == 0u;
}

static int ai_stack_has_dispellable(const realmrun_game *g, const realmrun_stack *s)
{
    if ((s->ench_mask & ~REALMRUN_ENCH_DEBUFF_MASK) != 0u) return 1;
    for (int u = 0; u < s->count; u++) {
        if (s->units[u].move_points >
            realmrun_game_unit_move_allowance(g, s->side, s->units[u].move_max))
            return 1;
    }
    return 0;
}

static int ai_stack_has_hero_item(const realmrun_game *g, const realmrun_stack *s)
{
    if (!g->heroes || g->hero_count == 0) return 0;
    for (int u = 0; u < s->count; u++) {
        int hid = realmrun_game_unit_hero_id(g, s->units[u].kind);
        if (hid >= 0 && (size_t)hid < g->hero_count &&
            g->heroes[hid].items.count > 0)
            return 1;
    }
    return 0;
}

struct ai_spell_scan_ctx {
    int tile_head[512];
    int stack_next[REALMRUN_STACK_POOL];
    int peace_head[512];
    int peace_next[REALMRUN_STACK_POOL];
    int cand_stacks[REALMRUN_STACK_POOL];
    int cand_stack_n;
    int peaceful_stacks[REALMRUN_STACK_POOL];
    int peaceful_stack_n;
    int live_cities[REALMRUN_CITY_POOL];
    int live_city_n;
};

static int ai_spell_city_threatened(const realmrun_game *g, int side,
                                    unsigned cx, unsigned cy,
                                    const struct ai_spell_scan_ctx *sctx)
{
    for (int i = 0; i < sctx->cand_stack_n; i++) {
        const realmrun_stack *s = realmrun_stack_at_const(
            &g->stacks, sctx->cand_stacks[i]);
        if (s->side != side && ai_chebyshev(s->x, s->y, cx, cy) <= 6u)
            return 1;
    }
    return 0;
}

static int ai_pick_spell_target_for_slot(const realmrun_game *g, int side,
                                         uint16_t effect, unsigned ox, unsigned oy,
                                         const struct ai_spell_scan_ctx *sctx,
                                         const realmrun_diplo_state *diplo,
                                         unsigned *tx, unsigned *ty)
{
    *tx = ox;
    *ty = oy;
    unsigned best = (unsigned)-1;
    uint32_t enchantment = ai_spell_enchantment(effect);
    switch (effect) {
    case REALMRUN_EFFECT_SIEGE:
    case REALMRUN_EFFECT_FORTIFY:
        for (int j = 0; j < sctx->live_city_n; j++) {
            const realmrun_city *c = &g->cities.cities[sctx->live_cities[j]];
            if (effect == REALMRUN_EFFECT_SIEGE) {
                if (c->defence == 0 || !city_is_target(c, side, 0, diplo) ||
                    (g->fog.bits && !realmrun_fog_visible(&g->fog, side, c->x, c->y)))
                    continue;
                unsigned dist = ai_chebyshev(ox, oy, c->x, c->y);
                if (dist >= best) continue;
                best = dist;
                *tx = c->x;
                *ty = c->y;
            } else {
                if (c->razed || c->side != side || c->defence == 255u) continue;
                for (int i = 0; i < sctx->cand_stack_n; i++) {
                    const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, sctx->cand_stacks[i]);
                    if (!s || s->count == 0 || s->side == side ||
                        !side_is_hostile(diplo, side, s->side) ||
                        !ai_stack_spotted(g, s, side))
                        continue;
                    unsigned dist = ai_chebyshev(c->x, c->y, s->x, s->y);
                    if (dist > 6u || dist >= best) continue;
                    best = dist;
                    *tx = c->x;
                    *ty = c->y;
                }
            }
        }
        break;
    case REALMRUN_EFFECT_ENEMY_CURSE:
    case REALMRUN_EFFECT_ENEMY_MOVE_PENALTY:
    case REALMRUN_EFFECT_ENEMY_DISEASE:
    case REALMRUN_EFFECT_ENEMY_SLOW:
    case REALMRUN_EFFECT_LIFE_DRAIN:
    case REALMRUN_EFFECT_MANA_DRAIN:
    case REALMRUN_EFFECT_BANISH_SUMMONS:
    case REALMRUN_EFFECT_SHATTER_ITEM:
    case REALMRUN_EFFECT_DISPEL:
        for (int i = 0; i < sctx->cand_stack_n; i++) {
            const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, sctx->cand_stacks[i]);
            if (!s || s->count == 0 || s->side == side ||
                !side_is_hostile(diplo, side, s->side) ||
                !ai_stack_spotted(g, s, side))
                continue;
            if ((s->ench_mask & enchantment) != 0u ||
                (effect == REALMRUN_EFFECT_MANA_DRAIN && (s->side < 0 || s->side >= g->side_count || g->sides[s->side].mana <= 0)) ||
                (effect == REALMRUN_EFFECT_BANISH_SUMMONS && !s->summoned) ||
                (effect == REALMRUN_EFFECT_SHATTER_ITEM && !ai_stack_has_hero_item(g, s)) ||
                (effect == REALMRUN_EFFECT_DISPEL && !ai_stack_has_dispellable(g, s)))
                continue;
            unsigned dist = ai_chebyshev(ox, oy, s->x, s->y);
            if (dist >= best) continue;
            best = dist;
            *tx = s->x;
            *ty = s->y;
        }
        break;
    default:
        if (enchantment == 0u && effect != REALMRUN_EFFECT_BLESS) return 1;
        {
            const realmrun_stack *best_stack = NULL;
            int best_garrison = 0;
            for (int i = 0; i < sctx->cand_stack_n; i++) {
                const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, sctx->cand_stacks[i]);
                if (!s || s->count == 0 || s->side != side ||
                    !ai_stack_needs_buff(s, effect, enchantment))
                    continue;
                int garrison = 0;
                if (effect == REALMRUN_EFFECT_GROUP_WALLS) {
                    int ci = ai_city_footprint_at(g, s->x, s->y);
                    if (ci >= 0) {
                        const realmrun_city *c = &g->cities.cities[ci];
                        garrison = c->side == side &&
                            ai_spell_city_threatened(g, side, c->x, c->y, sctx);
                    }
                }
                unsigned dist = ai_chebyshev(ox, oy, s->x, s->y);
                if (garrison > best_garrison ||
                    (garrison == best_garrison && dist < best)) {
                    best_stack = s;
                    best_garrison = garrison;
                    best = dist;
                }
            }
            if (!best_stack) return 0;
            *tx = best_stack->x;
            *ty = best_stack->y;
        }
        break;
    }
    return best != (unsigned)-1;
}

static int ai_spell_effect_is_offensive(uint16_t effect)
{
    switch (effect) {
    case REALMRUN_EFFECT_SIEGE:
    case REALMRUN_EFFECT_ENEMY_CURSE:
    case REALMRUN_EFFECT_ENEMY_MOVE_PENALTY:
    case REALMRUN_EFFECT_ENEMY_DISEASE:
    case REALMRUN_EFFECT_ENEMY_SLOW:
    case REALMRUN_EFFECT_LIFE_DRAIN:
    case REALMRUN_EFFECT_MANA_DRAIN:
    case REALMRUN_EFFECT_BANISH_SUMMONS:
    case REALMRUN_EFFECT_SHATTER_ITEM:
    case REALMRUN_EFFECT_DISPEL:
        return 1;
    default:
        return 0;
    }
}

static int ai_spell_effect_has_specific_target(uint16_t effect)
{
    switch (effect) {
    case REALMRUN_EFFECT_SIEGE:
    case REALMRUN_EFFECT_FORTIFY:
    case REALMRUN_EFFECT_GROUP_WALLS:
    case REALMRUN_EFFECT_ENEMY_CURSE:
    case REALMRUN_EFFECT_ENEMY_MOVE_PENALTY:
    case REALMRUN_EFFECT_ENEMY_DISEASE:
    case REALMRUN_EFFECT_ENEMY_SLOW:
    case REALMRUN_EFFECT_LIFE_DRAIN:
    case REALMRUN_EFFECT_MANA_DRAIN:
    case REALMRUN_EFFECT_BANISH_SUMMONS:
    case REALMRUN_EFFECT_SHATTER_ITEM:
    case REALMRUN_EFFECT_DISPEL:
        return 1;
    default:
        return 0;
    }
}

static int ai_spell_effect_applies_at(const realmrun_game *g, int side,
                                      uint16_t effect,
                                      const struct ai_spell_scan_ctx *sctx,
                                      const realmrun_diplo_state *diplo,
                                      unsigned tx, unsigned ty)
{
    uint32_t ench = ai_spell_enchantment(effect);
    switch (effect) {
    case REALMRUN_EFFECT_SIEGE:
    case REALMRUN_EFFECT_FORTIFY: {
        int ci = ai_city_footprint_at(g, tx, ty);
        if (ci < 0) return 0;
        const realmrun_city *c = &g->cities.cities[ci];
        if (effect == REALMRUN_EFFECT_SIEGE)
            return c->defence > 0 && city_is_target(c, side, 0, diplo) &&
                (!g->fog.bits || realmrun_fog_visible(&g->fog, side, c->x, c->y));
        return !c->razed && c->side == side && c->defence < 255u &&
            ai_spell_city_threatened(g, side, c->x, c->y, sctx);
    }
    case REALMRUN_EFFECT_ENEMY_CURSE:
    case REALMRUN_EFFECT_ENEMY_MOVE_PENALTY:
    case REALMRUN_EFFECT_ENEMY_DISEASE:
    case REALMRUN_EFFECT_ENEMY_SLOW:
    case REALMRUN_EFFECT_LIFE_DRAIN:
    case REALMRUN_EFFECT_MANA_DRAIN:
    case REALMRUN_EFFECT_BANISH_SUMMONS:
    case REALMRUN_EFFECT_SHATTER_ITEM:
    case REALMRUN_EFFECT_DISPEL:
        for (int si = sctx->tile_head[ai_tile_bucket(tx, ty)]; si >= 0; si = sctx->stack_next[si]) {
            const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, si);
            if (!s || s->count == 0 || s->x != tx || s->y != ty ||
                s->side == side || !side_is_hostile(diplo, side, s->side) ||
                !ai_stack_spotted(g, s, side))
                continue;
            if ((s->ench_mask & ench) != 0u ||
                (effect == REALMRUN_EFFECT_MANA_DRAIN && (s->side < 0 || s->side >= g->side_count || g->sides[s->side].mana <= 0)) ||
                (effect == REALMRUN_EFFECT_BANISH_SUMMONS && !s->summoned) ||
                (effect == REALMRUN_EFFECT_SHATTER_ITEM && !ai_stack_has_hero_item(g, s)) ||
                (effect == REALMRUN_EFFECT_DISPEL && !ai_stack_has_dispellable(g, s)))
                continue;
            return 1;
        }
        return 0;
    default:
        if (ench != 0u || effect == REALMRUN_EFFECT_BLESS) {
            for (int si = sctx->tile_head[ai_tile_bucket(tx, ty)]; si >= 0; si = sctx->stack_next[si]) {
                const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, si);
                if (s && s->count > 0 && s->side == side &&
                    s->x == tx && s->y == ty && ai_stack_needs_buff(s, effect, ench))
                    return 1;
            }
            return 0;
        }
        return !ai_spell_effect_has_specific_target(effect);
    }
}


enum { AI_SPELL_MAX_CANDS = REALMRUN_SPL_EFFECT_SLOTS +
                            REALMRUN_STACK_POOL + REALMRUN_CITY_POOL };

struct ai_spell_target_cand { unsigned x, y, dist; int garr; };

static int ai_spell_eval_at_ceiling(const realmrun_game *g, int side,
                              const realmrun_hero *hero, size_t i,
                              unsigned tx, unsigned ty, unsigned ox, unsigned oy,
                              const realmrun_diplo_state *diplo,
                              const struct ai_spell_scan_ctx *sctx,
                              int max_w, int exact_w, int want_spec,
                              struct ai_spell_target_cand *out_list,
                              int out_cap, int *out_count,
                              int *out_cand_idx, int *out_w,
                              unsigned *out_tx, unsigned *out_ty)
{
    if (out_count) *out_count = 0;
    *out_cand_idx = -1;
    *out_w = 0;
    *out_tx = tx;
    *out_ty = ty;
    const realmrun_spl *spl = &g->spells[i];
    if (spl->mana_cost == 0 || spl->mana_cost > g->sides[side].mana)
        return 0;
    if (hero && hero->has_class) {
        const char *stem =
            (g->spell_stems && g->spell_stems[i] && g->spell_stems[i][0] != '\0')
                ? g->spell_stems[i]
                : spl->name;
        if (!realmrun_hero_knows_spell(hero, stem))
            return 0;
    }
    int active_slots[REALMRUN_SPL_EFFECT_SLOTS];
    int slot_weights[REALMRUN_SPL_EFFECT_SLOTS];
    int specific_targets[REALMRUN_SPL_EFFECT_SLOTS];
    int active_count = 0;
    int slot_limit = spl->effect_count < REALMRUN_SPL_EFFECT_SLOTS ? (int)spl->effect_count : REALMRUN_SPL_EFFECT_SLOTS;
    for (int s = 0; s < slot_limit; s++) {
        const realmrun_effect_slot *slot = &spl->effects[s];
        int weight = realmrun_spell_ai_slot_weight(slot, g->codepatch);
        if (slot->effect_code == REALMRUN_EFFECT_NONE) continue;

        int specific = ai_spell_effect_has_specific_target(slot->effect_code);
        slot_weights[s] = weight;
        specific_targets[s] = specific;
        /* Insert in priority order, keeping earlier slots first on ties. */
        int pos = active_count;
        while (pos > 0) {
            int prev = active_slots[pos - 1];
            if (specific_targets[prev] > specific ||
                (specific_targets[prev] == specific && slot_weights[prev] >= weight))
                break;
            active_slots[pos--] = prev;
        }
        active_slots[pos] = s;
        active_count++;
    }
    int avail_w = 0;
    int best_cand_w = 0;
    int best_garr = 0;
    unsigned best_dist = (unsigned)-1;
    unsigned cand_tx = tx, cand_ty = ty;
    int candidate_count = active_count + sctx->cand_stack_n + sctx->live_city_n;
    if (candidate_count > AI_SPELL_MAX_CANDS) candidate_count = AI_SPELL_MAX_CANDS;
    for (int candidate = 0; candidate < candidate_count; candidate++) {
        unsigned slot_tx = tx, slot_ty = ty;
        if (candidate < active_count) {
            int slot = active_slots[candidate];
            if (!ai_pick_spell_target_for_slot(g, side,
                    spl->effects[slot].effect_code, ox, oy, sctx, diplo, &slot_tx, &slot_ty))
                continue;
        } else if (candidate < active_count + sctx->cand_stack_n) {
            const realmrun_stack *s = realmrun_stack_at_const(
                &g->stacks, sctx->cand_stacks[candidate - active_count]);
            slot_tx = s->x;
            slot_ty = s->y;
        } else {
            const realmrun_city *c = &g->cities.cities[
                sctx->live_cities[candidate - active_count - sctx->cand_stack_n]];
            slot_tx = c->x;
            slot_ty = c->y;
        }
        {
            int cand_w = 0;
            int generic_w = 0;
            int spec = 0;
            int cand_garr = 0;
            int unsafe = 0;
            for (int k = 0; k < slot_limit; k++) {
                uint16_t ec = spl->effects[k].effect_code;
                if (ec == REALMRUN_EFFECT_NONE) continue;
                if (!ai_spell_effect_has_specific_target(ec) &&
                    ec != REALMRUN_EFFECT_BLESS && ai_spell_enchantment(ec) == 0u) {
                    generic_w += slot_weights[k];
                    continue;
                }
                /* Matches realmrun_game_cast_spell() (src/core/game.c:3076,3104,3136,3231,3267): the engine itself skips unspotted stacks and fogged tiles for offensive effects, so hidden peaceful occupants are never harmed and AI never peeks through fog/invisibility. */
                if (ai_spell_effect_is_offensive(ec)) {
                    if (ec == REALMRUN_EFFECT_SIEGE) {
                        int sci = ai_city_footprint_at(g, slot_tx, slot_ty);
                        if (sci >= 0 && !g->cities.cities[sci].razed &&
                            (!g->fog.bits || realmrun_fog_visible(&g->fog, side, slot_tx, slot_ty)) &&
                            g->cities.cities[sci].side != side &&
                            g->cities.cities[sci].side != REALMRUN_SIDE_NEUTRAL &&
                            !side_is_hostile(diplo, side, g->cities.cities[sci].side)) {
                            unsafe = 1;
                            break;
                        }
                    } else {
                        for (int pi = sctx->peace_head[ai_tile_bucket(slot_tx, slot_ty)]; pi >= 0; pi = sctx->peace_next[pi]) {
                            const realmrun_stack *s = realmrun_stack_at_const(
                                &g->stacks, pi);
                            if (s->x == slot_tx && s->y == slot_ty) {
                                unsafe = 1;
                                break;
                            }
                        }
                        if (unsafe) break;
                    }
                }
                if (ai_spell_effect_applies_at(g, side, spl->effects[k].effect_code,
                                              sctx, diplo, slot_tx, slot_ty)) {
                    cand_w += slot_weights[k];
                    if (slot_weights[k] > 0 && specific_targets[k]) spec = 1;
                    if (spl->effects[k].effect_code == REALMRUN_EFFECT_GROUP_WALLS) {
                        int gci = ai_city_footprint_at(g, slot_tx, slot_ty);
                        if (gci >= 0 && !g->cities.cities[gci].razed &&
                            g->cities.cities[gci].side == side &&
                            ai_spell_city_threatened(g, side, g->cities.cities[gci].x,
                                               g->cities.cities[gci].y, sctx))
                            cand_garr = 1;
                    }
                }
            }
            if (unsafe) continue;
            if (want_spec >= 0 && spec != want_spec) continue;
            if (cand_w > 0 || (slot_tx == ox && slot_ty == oy)) cand_w += generic_w;
            if (exact_w ? cand_w != max_w : (cand_w <= 0 || cand_w > max_w))
                continue;
            unsigned dist = ai_chebyshev(ox, oy, slot_tx, slot_ty);
            if (exact_w && out_list && out_count) {
                int n = *out_count;
                int duplicate = 0;
                for (int j = 0; j < n; j++) {
                    if (out_list[j].x == slot_tx && out_list[j].y == slot_ty) {
                        duplicate = 1;
                        break;
                    }
                }
                if (duplicate || n >= out_cap) continue;
                int pos = n;
                while (pos > 0 &&
                       (out_list[pos - 1].garr < cand_garr ||
                        (out_list[pos - 1].garr == cand_garr &&
                         out_list[pos - 1].dist > dist))) {
                    out_list[pos] = out_list[pos - 1];
                    pos--;
                }
                out_list[pos] = (struct ai_spell_target_cand){slot_tx, slot_ty, dist, cand_garr};
                *out_count = n + 1;
                continue;
            }
            if (cand_w > 0 && (cand_w > best_cand_w ||
                (cand_w == best_cand_w && (cand_garr > best_garr ||
                 (cand_garr == best_garr && dist < best_dist))))) {
                best_cand_w = cand_w;
                best_garr = cand_garr;
                best_dist = dist;
                cand_tx = slot_tx;
                cand_ty = slot_ty;
                avail_w = cand_w;
                *out_cand_idx = candidate;
            }
        }
        if (!exact_w && want_spec < 0 && candidate == active_count - 1 &&
            active_count == 1 && avail_w > 0) break;
    }
    *out_w = avail_w;
    *out_tx = cand_tx;
    *out_ty = cand_ty;
    return (exact_w && out_list && out_count) ? *out_count > 0 : avail_w > 0;
}

static realmrun_err ai_cast_tactical_spell(realmrun_game *g, int side,
                                           const realmrun_hero *hero, int hero_id,
                                           unsigned tx, unsigned ty,
                                           const realmrun_diplo_state *diplo,
                                           realmrun_rng *rng)
{
    if (!g->spells || g->spell_count == 0 || g->sides[side].mana <= 0)
        return REALMRUN_E_NOT_FOUND;

    struct ai_spell_scan_ctx sctx = {0};
    for (int b = 0; b < 512; b++) {
        sctx.tile_head[b] = -1;
        sctx.peace_head[b] = -1;
    }
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, i);
        if (!s || s->count == 0) continue;
        if (s->side == side || (side_is_hostile(diplo, side, s->side) &&
                               ai_stack_spotted(g, s, side))) {
            sctx.cand_stacks[sctx.cand_stack_n++] = i;
            unsigned b = ai_tile_bucket(s->x, s->y);
            sctx.stack_next[i] = sctx.tile_head[b];
            sctx.tile_head[b] = i;
        } else if (s->side != REALMRUN_SIDE_NEUTRAL &&
                 !side_is_hostile(diplo, side, s->side) &&
                 ai_stack_spotted(g, s, side)) {
            sctx.peaceful_stacks[sctx.peaceful_stack_n++] = i;
            unsigned b = ai_tile_bucket(s->x, s->y);
            sctx.peace_next[i] = sctx.peace_head[b];
            sctx.peace_head[b] = i;
        }
    }
    for (int ci = 0; ci < g->cities.count; ci++) {
        if (!g->cities.cities[ci].razed)
            sctx.live_cities[sctx.live_city_n++] = ci;
    }

    if (g->sides[side].mana <= 0 ||
        (sctx.cand_stack_n == 0 && sctx.live_city_n == 0))
        return REALMRUN_E_NOT_FOUND;

    unsigned ox = tx, oy = ty;
    int found_caster = 0;
    for (int j = 0; g->heroes && g->hero_count > 0 &&
                    !found_caster && j < REALMRUN_STACK_POOL; j++) {
        const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, j);
        if (!s || s->side != side) continue;
        for (int u = 0; u < s->count; u++) {
            if (realmrun_game_unit_hero_id(g, s->units[u].kind) == hero_id) {
                ox = s->x;
                oy = s->y;
                found_caster = 1;
                break;
            }
        }
    }

    for (int phase_spec = 1; phase_spec >= 0; phase_spec--) {
        size_t cached_n = g->spell_count < 512u ? g->spell_count : 512u;
        int spell_w[512];
        for (size_t i = 0; i < cached_n; i++) {
            int cidx, cw;
            unsigned ctx, cty;
            int ok = ai_spell_eval_at_ceiling(g, side, hero, i,
                    tx, ty, ox, oy, diplo, &sctx, INT_MAX, 0, phase_spec, NULL,
                    0, NULL, &cidx, &cw, &ctx, &cty);
            spell_w[i] = ok ? cw : 0;
        }
        int ceil_w = INT_MAX;
        size_t after_i = 0;
        for (;;) {
            int best_idx = -1;
            int best_w = 0;
            for (size_t i = 0; i < cached_n; i++) {
                if (spell_w[i] <= 0) continue;
                if (best_idx < 0 || spell_w[i] > best_w) {
                    best_idx = (int)i;
                    best_w = spell_w[i];
                }
            }
            for (size_t i = 512u; i < g->spell_count; i++) {
                int limit_w = (i < after_i) ? (ceil_w - 1) : ceil_w;
                if (limit_w <= 0) continue;
                int cidx, cw;
                unsigned ctx, cty;
                if (ai_spell_eval_at_ceiling(g, side, hero, i,
                        tx, ty, ox, oy, diplo, &sctx, limit_w, 0, phase_spec, NULL,
                        0, NULL,
                        &cidx, &cw, &ctx, &cty) &&
                    (best_idx < 0 || cw > best_w)) {
                    best_idx = (int)i;
                    best_w = cw;
                }
            }
            if (best_idx < 0) break;

            struct ai_spell_target_cand matches[AI_SPELL_MAX_CANDS];
            int mn = 0;
            int cidx, cw;
            unsigned ctx, cty;
            ai_spell_eval_at_ceiling(g, side, hero,
                    (size_t)best_idx, tx, ty, ox, oy, diplo, &sctx, best_w,
                    1, phase_spec, matches, AI_SPELL_MAX_CANDS, &mn,
                    &cidx, &cw, &ctx, &cty);
            for (int k = 0; k < mn; k++) {
                realmrun_err cast_err = realmrun_game_cast_spell_rng(
                    g, side, hero_id, &g->spells[best_idx],
                    matches[k].x, matches[k].y, rng, NULL);
                if (cast_err == REALMRUN_OK) return REALMRUN_OK;
            }
            if ((size_t)best_idx < cached_n) {
                if (best_w <= 1) {
                    spell_w[best_idx] = 0;
                } else {
                    int ok = ai_spell_eval_at_ceiling(g, side, hero,
                            (size_t)best_idx, tx, ty, ox, oy, diplo, &sctx,
                            best_w - 1, 0, phase_spec, NULL, 0, NULL,
                            &cidx, &cw, &ctx, &cty);
                    spell_w[best_idx] = ok ? cw : 0;
                }
            }
            ceil_w = best_w;
            after_i = (size_t)best_idx + 1u;
        }
    }
    return REALMRUN_E_NOT_FOUND;
}

static inline void ai_record_neutral_acted(int *neutral_acted, uint8_t *neutral_claimed,
                                         int *neutral_tasks, int ci)
{
    if (*neutral_acted >= 0 && *neutral_acted != ci && !neutral_claimed[*neutral_acted]) {
        neutral_claimed[*neutral_acted] = 1;
        (*neutral_tasks)++;
    }
    *neutral_acted = ci;
}

static int ai_stack_must_hold_garrison(const realmrun_game *g, int side, int stack_idx,
                                       const realmrun_diplo_state *diplo)
{
    const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, stack_idx);
    if (s && s->side == side && s->count > 0) {
        int on_city = ai_city_footprint_at(g, s->x, s->y);
        if (on_city >= 0) {
            const realmrun_city *city = &g->cities.cities[on_city];
            if (!city->razed && city->side == side &&
                ai_city_threatened(g, side, city->x, city->y, diplo)) {
                int other_here = 0;
                int max_threat_str = 0;
                for (int j = 0; j < REALMRUN_STACK_POOL; j++) {
                    const realmrun_stack *other = realmrun_stack_at_const(&g->stacks, j);
                    if (j == stack_idx || !other || other->count == 0) continue;
                    if (other->side == side) {
                        other_here = ai_city_footprint_at(g, other->x, other->y) == on_city;
                    } else if (side_is_hostile(diplo, side, other->side) &&
                               ai_stack_spotted(g, other, side)) {
                        int oci = ai_city_footprint_at(g, other->x, other->y);
                        int ts = ai_effective_stack_strength(g, other, oci);
                        if (ai_chebyshev(city->x, city->y, other->x, other->y) <= 6u) {
                            if (ts > max_threat_str) max_threat_str = ts;
                        }
                    }
                    if (other_here) break;
                }
                /* Overwhelmingly stronger garrisons (>= 2x strongest nearby threat) intentionally sally out to press the offensive (tests/test_ai_tactics.c:212-230); weaker or evenly matched sole garrisons hold the city walls. */
                if (!other_here &&
                    ai_effective_stack_strength(g, s, -1) < max_threat_str * 2)
                    return 1;
            }
        }
    }
    return 0;
}

static int ai_probe_perimeter(realmrun_game *g, int side, int stack_idx,
                              const realmrun_ai_config *cfg,
                              const realmrun_move_cost_table *costs,
                              realmrun_move_type mt, int use_slot0,
                              int min_x, int max_x, int min_y, int max_y,
                              struct ai_bumped_tiles *bumped_tiles,
                              int *counted, realmrun_ai_report *rep)
{
    realmrun_stack *s = realmrun_stack_at(&g->stacks, stack_idx);
    int cx2 = min_x + max_x, cy2 = min_y + max_y;
    int rx = (int)(s->x * 2u) - cx2, ry = (int)(s->y * 2u) - cy2;
    struct { int x, y, cw, ac; uint16_t step; } pcands[8];
    int pcnt = 0;
    for (int dy = -1; dy <= 1; dy++) {
        for (int dx = -1; dx <= 1; dx++) {
            if (dx == 0 && dy == 0) continue;
            int nx = (int)s->x + dx, ny = (int)s->y + dy;
            if (nx < 0 || ny < 0 || nx >= (int)g->map->width ||
                ny >= (int)g->map->height) continue;
            if (ai_bumped_tiles_has(bumped_tiles, (unsigned)nx, (unsigned)ny)) continue;
            if (nx < min_x - 1 || nx > max_x + 1 ||
                ny < min_y - 1 || ny > max_y + 1 ||
                (nx >= min_x && nx <= max_x &&
                 ny >= min_y && ny <= max_y)) continue;
            int cross = rx * dy - ry * dx;
            if (cross == 0) continue;
            int cw = (cross > 0);
            int abs_cross = cross > 0 ? cross : -cross;
            int ncity = ai_city_footprint_at(g, (unsigned)nx, (unsigned)ny);
            if (ncity >= 0 && g->cities.cities[ncity].side != side) continue;
            int occupied = 0;
            for (int j = 0; j < REALMRUN_STACK_POOL; j++) {
                const realmrun_stack *d = realmrun_stack_at_const(&g->stacks, j);
                if (d && d->count > 0 && d->x == (unsigned)nx &&
                    d->y == (unsigned)ny &&
                    (d->side == side || ai_stack_spotted(g, d, side))) {
                    occupied = 1;
                    break;
                }
            }
            if (occupied) continue;
            uint16_t step = ai_tile_cost(costs, mt, g->map,
                                        (unsigned)nx, (unsigned)ny, use_slot0);
            if (step == REALMRUN_COST_IMPASSABLE ||
                step > realmrun_stack_move_points(s)) continue;
            int k = pcnt++;
            while (k > 0 && (cw > pcands[k - 1].cw ||
                   (cw == pcands[k - 1].cw && (abs_cross > pcands[k - 1].ac ||
                    (abs_cross == pcands[k - 1].ac && step < pcands[k - 1].step))))) {
                pcands[k] = pcands[k - 1];
                k--;
            }
            pcands[k].x = nx;
            pcands[k].y = ny;
            pcands[k].cw = cw;
            pcands[k].ac = abs_cross;
            pcands[k].step = step;
        }
    }
    for (int k = 0; k < pcnt; k++) {
        if (pcands[k].step > realmrun_stack_move_points(s)) continue;
        if (!ai_tile_has_any_stack(g, (unsigned)pcands[k].x, (unsigned)pcands[k].y)) {
            realmrun_stack_set_pos(s, (unsigned)pcands[k].x, (unsigned)pcands[k].y);
            realmrun_stack_spend_with_bonus(s, pcands[k].step, realmrun_game_side_bonus(g, side)->move);
            realmrun_fog_reveal(&g->fog, side, s->x, s->y, realmrun_game_stack_sight(g, s));
            if (cfg && cfg->on_move)
                cfg->on_move(cfg->on_move_ctx, side, stack_idx, (unsigned)pcands[k].x, (unsigned)pcands[k].y);
            if (!*counted) { rep->stacks_moved++; *counted = 1; }
            return 1;
        }
        ai_bumped_tiles_add(bumped_tiles, (unsigned)pcands[k].x, (unsigned)pcands[k].y);
        uint16_t paid = pcands[k].step;
        uint16_t available = realmrun_stack_move_points(s);
        if (paid > available) paid = available;
        realmrun_stack_spend_with_bonus(s, paid, realmrun_game_side_bonus(g, side)->move);
        rep->blocked++;
        if (realmrun_stack_move_points(s) == 0u) break;
    }
    return 0;
}

static void ai_think_tick(const realmrun_ai_config *cfg)
{
    if (cfg && cfg->on_think)
        cfg->on_think(cfg->on_think_ctx);
}

static int ai_aborted(const realmrun_ai_config *cfg) { return cfg && cfg->abort_flag && *cfg->abort_flag != 0; }

realmrun_err realmrun_ai_take_turn(realmrun_game *g, int side,
                                   const realmrun_ai_config *cfg,
                                   realmrun_rng *rng,
                                   realmrun_ai_report *out_report)
{
    realmrun_ai_report rep = {0};
    if (out_report) *out_report = rep;

    if (!g) return REALMRUN_E_INVALID;
    if (side <= REALMRUN_SIDE_NEUTRAL || side >= g->side_count) return REALMRUN_E_INVALID;

    const int tactical = (g->arms != NULL || g->lookup != NULL);
    const realmrun_diplo_state *diplo = cfg ? cfg->diplo : NULL;
    const int use_slot0 = (cfg && cfg->use_slot0) ? 1 : 0;
    int difficulty = clamp_difficulty(cfg ? cfg->difficulty : REALMRUN_AI_DIFFICULTY_MIN);
    int neutral_cap = tactical
                          ? (difficulty <= 1 ? 3 : 0)
                          : realmrun_ai_neutral_task_cap(difficulty);
    int neutral_tasks = 0;
    uint8_t neutral_claimed[REALMRUN_CITY_POOL] = {0};
    int atk_ratio = realmrun_ai_attack_strength_ratio(difficulty);
    int atk_ratio_x10 = (difficulty <= 1) ? 13 : (difficulty == 2 ? 10 : 9);

    /* Cost table: the caller's, or the neutral placeholder built in fixed scratch
     * (no heap — the header note's "no heap in the turn path"). */
    realmrun_move_cost_table local_costs;
    const realmrun_move_cost_table *costs = cfg ? cfg->costs : NULL;
    if (!costs) { realmrun_move_cost_table_neutral(&local_costs); costs = &local_costs; }

    /* A caller-supplied path scratch must be valid and big enough for this map
     * and cost table (over every move type a stack might use) BEFORE the turn
     * mutates anything: otherwise a too-small scratch makes every path query
     * return E_NOMEM, which the movement loop below would misread as "target
     * unreachable" and silently stall. Reject it up front: state untouched, report zeroed. */
    if (cfg && cfg->path_scratch && g->map) {
        size_t cells = (size_t)g->map->width * g->map->height;
        uint32_t ms = 0;
        for (int mt = 0; mt < REALMRUN_MOVE_TYPE_COUNT; mt++) {
            uint32_t v = realmrun_move_cost_table_max_step(costs, (realmrun_move_type)mt);
            if (v > ms) ms = v;
        }
        size_t need = realmrun_path_scratch_bytes(cells, ms);
        if (!cfg->path_scratch->buf || need == 0 || cfg->path_scratch->size < need)
            return REALMRUN_E_NOMEM;
    }

    if (!g->sides[side].active) return REALMRUN_OK;

    ai_think_tick(cfg);
    if (ai_aborted(cfg)) goto ai_done;

    /* 1) Production: a cheapest/strongest order for every idle owned city. */
    for (int i = 0; i < g->cities.count; i++) {
        realmrun_city *c = &g->cities.cities[i];
        if (c->razed || c->side != side) continue;
        if (c->selected >= 0) continue;   /* already producing */
        if (c->prod_count <= 0) continue; /* builds nothing */
        int slot = pick_production_slot(g, c, difficulty);
        if (slot < 0) continue;
        if (realmrun_game_select_production(g, i, slot) == REALMRUN_OK)
            rep.production_selected++;
    }

    /* 1b) Hero skill/spell learning (W3CP F-07 `ai-skills` + F-05
     *     `spell-weighing-bug`) and overland spell casting (W3CP F-05 + F-06
     *     `spells`, "Warlords III Code Patch by trixy"). Runs only when
     *     `g->heroes` or `g->spells` is attached; NULL/0 => zero operations
     *     and zero RNG draws. */
    if ((g->heroes && g->hero_count > 0) ||
        (g->spells && g->spell_count > 0 && g->sides[side].mana > 0)) {
        unsigned cast_x = 0, cast_y = 0;
        int have_cast_pos = 0;
        for (int si = 0; si < REALMRUN_STACK_POOL; si++) {
            const realmrun_stack *st = realmrun_stack_at_const(&g->stacks, si);
            if (st && st->side == side) {
                cast_x = st->x;
                cast_y = st->y;
                have_cast_pos = 1;
                break;
            }
        }
        if (!have_cast_pos) {
            for (int ci = 0; ci < g->cities.count; ci++) {
                if (g->cities.cities[ci].side == side) {
                    cast_x = g->cities.cities[ci].x;
                    cast_y = g->cities.cities[ci].y;
                    have_cast_pos = 1;
                    break;
                }
            }
        }

        if (g->heroes && g->hero_count > 0) {
            for (size_t h = 0; h < g->hero_count; h++) {
                int hside = g->hero_sides ? g->hero_sides[h] : 1;
                if (hside != side) continue;
                int hmove = g->hero_moves ? g->hero_moves[h] : 0;
                uint16_t wbits = g->hero_warding_bits ? g->hero_warding_bits[h] : 0u;
                if (g->heroes[h].has_class && g->heroes[h].ap > 0) {
                    uint8_t prev_learned_mask[REALMRUN_HERO_LEVELS];
                    memcpy(prev_learned_mask, g->heroes[h].skill_learned,
                           sizeof(prev_learned_mask));
                    int prev_learned = (int)g->heroes[h].learned_skill_count;
                    (void)realmrun_ai_hero_learn_skills(
                        &g->heroes[h], hmove, wbits, g->ai_skill_min_weight,
                        g->spells, g->spell_stems, g->spell_count,
                        g->codepatch, rng);
                    if (g->hero_moves &&
                        (int)g->heroes[h].learned_skill_count > prev_learned) {
                        for (int t = 0; t < REALMRUN_HERO_LEVELS; t++) {
                            if (prev_learned_mask[t] ||
                                !g->heroes[h].skill_learned[t])
                                continue;
                            uint16_t sc = g->heroes[h].class_skills[t].effect_code;
                            if (sc == REALMRUN_EFFECT_PERSONAL_MOVE ||
                                sc == REALMRUN_EFFECT_GROUP_MOVE) {
                                hmove += (int)g->heroes[h].class_skills[t].param1;
                            }
                        }
                        g->hero_moves[h] = hmove;
                    }
                }
                if (have_cast_pos && g->spells && g->spell_count > 0) {
                    while (g->sides[side].mana > 0) {
                        realmrun_err err = tactical
                            ? ai_cast_tactical_spell(g, side, &g->heroes[h], (int)h,
                                                     cast_x, cast_y, diplo, rng)
                            : ai_cast_best_spell_rng(
                                g, side, (int)h, cast_x, cast_y, rng,
                                NULL, NULL);
                        if (err != REALMRUN_OK) break;
                    }
                }
            }
        } else if (have_cast_pos && g->spells && g->spell_count > 0) {
            while (g->sides[side].mana > 0) {
                realmrun_err err = tactical
                    ? ai_cast_tactical_spell(g, side, NULL, 1, cast_x, cast_y, diplo, rng)
                    : ai_cast_best_spell_rng(
                        g, side, 1, cast_x, cast_y, rng,
                        NULL, NULL);
                if (err != REALMRUN_OK) break;
            }
        }
    }

    /* 2) Tactical pre-march merges, city upgrades/vectoring, and movement */
    if (tactical) {
        /* ai_pre_march_merge() already keeps every sole garrison on a threatened city in place so nearby peers merge into it instead of leaving the city undefended. */
        ai_pre_march_merge(g, side, difficulty, costs, use_slot0, cfg ? cfg->diplo : NULL);
        ai_manage_cities_tactical(g, side, difficulty, cfg ? cfg->diplo : NULL);
    }

    realmrun_point path[REALMRUN_AI_MAX_PATH];
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        ai_think_tick(cfg);
        if (ai_aborted(cfg)) goto ai_done;
        int counted = 0; /* stacks_moved counted at most once per stack-turn */
        int stack_neutral = -1;
        int hold_garr = tactical && ai_stack_must_hold_garrison(g, side, i, cfg ? cfg->diplo : NULL);
        struct ai_bumped_tiles bumped_tiles = {0};
        if (tactical && cfg && cfg->scn && cfg->ruin_search) {
            (void)ai_hero_search_nearby_ruin(g, side, i, cfg, costs, use_slot0,
                                             &counted, &rep, hold_garr, &bumped_tiles);
        }
        if (hold_garr) continue;
        uint8_t bumped_cities[REALMRUN_CITY_POOL];
        memset(bumped_cities, 0, sizeof(bumped_cities));
        int max_hops = tactical ? 3 : 1;
        for (int hop = 0; hop < max_hops; hop++) {
            ai_think_tick(cfg);
            if (ai_aborted(cfg)) goto ai_done;
            realmrun_stack *s = realmrun_stack_at(&g->stacks, i);
            if (!s || s->side != side) break;
            if (tactical && ai_stack_must_hold_garrison(g, side, i, cfg ? cfg->diplo : NULL)) break;
            if (!g->map) break;
            if (hop > 0 && realmrun_stack_move_points(s) == 0u) break;
            unsigned sx_pre = s->x, sy_pre = s->y;
            realmrun_move_type mt = (realmrun_move_type)s->move_type;
            int allow_neutral = (neutral_cap == 0 || neutral_tasks < neutral_cap);
            int naval = (mt == REALMRUN_MOVE_NAVAL);
            int port_walk = 0;
            uint16_t max_land_mp = UINT16_MAX;
            for (int u = 0; u < s->count; u++) {
                uint16_t allowance = realmrun_game_unit_move_allowance(g, side, s->units[u].move_max);
                if (u == 0 || allowance < max_land_mp) max_land_mp = allowance;
            }

            size_t plen = 0;
            uint32_t pcost = 0;
            int tgt;
            int land_attackable = 0;
            realmrun_stack preview = *s;
            preview.move_type = REALMRUN_MOVE_LAND;
            realmrun_game_recompute_stack_move_type(g, &preview);
            realmrun_move_type stack_land_mt = (realmrun_move_type)preview.move_type;
            int can_land = (realmrun_stack_naval_kind(s) == 0);
            if (naval) {
                tgt = nearest_naval_approach(g, side, allow_neutral, rng != NULL, can_land, stack_land_mt, neutral_claimed, bumped_cities, &bumped_tiles,
                                             cfg, costs, s->x, s->y,
                                             tactical ? ai_effective_stack_strength(g, s, -1) : stack_combat_strength(s),
                                             tactical ? atk_ratio_x10 : atk_ratio * 10,
                                             max_land_mp, realmrun_stack_move_points(s),
                                             path, &plen, &pcost);
            } else {
                tgt = nearest_target_city(g, side, allow_neutral, rng != NULL, neutral_claimed, bumped_cities, &bumped_tiles,
                                          cfg, costs, mt, s->x, s->y,
                                          tactical ? ai_effective_stack_strength(g, s, -1) : stack_combat_strength(s),
                                          tactical ? atk_ratio_x10 : atk_ratio * 10,
                                          max_land_mp, realmrun_stack_move_points(s),
                                          path, &plen, &pcost, &land_attackable);
            }
            if (mt == REALMRUN_MOVE_LAND && (tgt < 0 || !land_attackable)) {
                int land_tgt = tgt;
                size_t land_plen = plen;
                uint32_t land_pcost = pcost;
                realmrun_point land_path[REALMRUN_AI_MAX_PATH];
                if (land_tgt >= 0)
                    memcpy(land_path, path, land_plen * sizeof(*path));
                int boarded = 0;
                unsigned pier_x = 0u, pier_y = 0u;
                if (ai_city_footprint_at(g, s->x, s->y) >= 0 &&
                    ai_pick_pier(g, costs, s->x, s->y, use_slot0, &pier_x, &pier_y) &&
                    !ai_bumped_tiles_has(&bumped_tiles, pier_x, pier_y)) {
                    uint16_t cur_mp = realmrun_stack_move_points(s);
                    uint16_t pier_cost = ai_tile_cost(costs, REALMRUN_MOVE_NAVAL, g->map, pier_x, pier_y, use_slot0);
                    uint16_t post_embark_mp = (cur_mp > pier_cost) ? (uint16_t)(cur_mp - pier_cost) : 0u;
                    if (pier_cost != REALMRUN_COST_IMPASSABLE && cur_mp >= pier_cost &&
                        nearest_naval_approach(g, side, allow_neutral, rng != NULL, can_land, stack_land_mt, neutral_claimed, bumped_cities, &bumped_tiles,
                                               cfg, costs, pier_x, pier_y,
                                               tactical ? ai_effective_stack_strength(g, s, -1) : stack_combat_strength(s),
                                               tactical ? atk_ratio_x10 : atk_ratio * 10,
                                               max_land_mp, post_embark_mp,
                                               path, &plen, &pcost) >= 0 &&
                        realmrun_game_stack_embark(g, costs, use_slot0, i) == REALMRUN_OK) {
                        if (s->move_type == REALMRUN_MOVE_NAVAL) {
                            if (!counted) { rep.stacks_moved++; counted = 1; }
                            naval = 1;
                            mt = REALMRUN_MOVE_NAVAL;
                            tgt = nearest_naval_approach(g, side, allow_neutral, rng != NULL, can_land, stack_land_mt,
                                                         neutral_claimed, bumped_cities, &bumped_tiles, cfg, costs,
                                                         s->x, s->y,
                                                         tactical ? ai_effective_stack_strength(g, s, -1) : stack_combat_strength(s),
                                                         tactical ? atk_ratio_x10 : atk_ratio * 10,
                                                         max_land_mp, realmrun_stack_move_points(s),
                                                         path, &plen, &pcost);
                            boarded = 1;
                        } else {
                            rep.blocked++;
                            ai_bumped_tiles_add(&bumped_tiles, pier_x, pier_y);
                        }
                    }
                }
                if (!boarded && s->move_type == REALMRUN_MOVE_NAVAL &&
                    !ai_tile_is_naval_water(g->map, costs, s->x, s->y, use_slot0)) {
                    s->move_type = REALMRUN_MOVE_LAND;
                }
                if (!boarded) {
                    tgt = nearest_port_city(g, side, allow_neutral, rng != NULL, can_land, stack_land_mt,
                                            neutral_claimed, bumped_cities, &bumped_tiles, cfg, costs,
                                            s->x, s->y,
                                            tactical ? ai_effective_stack_strength(g, s, -1) : stack_combat_strength(s),
                                            tactical ? atk_ratio_x10 : atk_ratio * 10,
                                            max_land_mp, realmrun_stack_move_points(s),
                                            path, &plen, &pcost);
                    port_walk = (tgt >= 0);
                }
                if (!boarded && !port_walk && land_tgt >= 0) {
                    tgt = land_tgt;
                    plen = land_plen;
                    pcost = land_pcost;
                    memcpy(path, land_path, plen * sizeof(*path));
                }
            }
            const realmrun_city *c = (tgt >= 0) ? &g->cities.cities[tgt] : NULL;
            int tgt_is_neutral = (c && c->side == REALMRUN_SIDE_NEUTRAL);
            int neutral_acted = -1;
            int fought = 0;
            int combat_won = 0;
            int cap_now = 0;
            int stop_hops = 0;
            int reroute_bumped = 0;
            int unseen_city_bump = 0;
            if (c && plen > 1) {
                uint16_t budget = realmrun_stack_move_points(s);
                size_t reach = ai_turn_reach(g->map, costs, mt, path, plen, budget, use_slot0);

                size_t stop = reach;
                size_t block = 0;
                int block_city = -1;
                int stopped_on_city = -1;
                uint16_t bump_cost = 0;
                /* reach is the exclusive prefix length of path[0..reach-1], so k < reach checks every affordable step including the final tile path[reach-1]. */
                for (size_t k = 1; k < reach; k++) {
                    int pci = ai_city_footprint_at(g, path[k].x, path[k].y);
                    if (pci >= 0 && g->cities.cities[pci].side == REALMRUN_SIDE_NEUTRAL &&
                        pci != stack_neutral && (!allow_neutral || neutral_claimed[pci])) {
                        stop = k;
                        break;
                    }
                    if (pci >= 0 && g->cities.cities[pci].side != side &&
                        g->cities.cities[pci].side != REALMRUN_SIDE_NEUTRAL &&
                        !side_is_hostile(cfg ? cfg->diplo : NULL, side,
                                         g->cities.cities[pci].side)) {
                        stop = k;
                        break;
                    }
                    if (tile_has_foreign_stack(g, side, path[k].x, path[k].y)) {
                        block = k;
                        stop = k;
                        break;
                    }
                    if (pci >= 0 && g->cities.cities[pci].side != side &&
                        ai_city_has_foreign_stack(g, side, pci)) {
                        stop = k;
                        block_city = pci;
                        bump_cost = ai_tile_cost(costs, mt, g->map, path[k].x, path[k].y, use_slot0);
                        break;
                    }
                    if (pci >= 0 && g->cities.cities[pci].side != side) {
                        if (naval || port_walk) {
                            stop = k;
                            break;
                        }
                        /* Stop on the first tile of an eligible undefended foreign city so capture runs immediately rather than marching past it. */
                        stop = k + 1;
                        stopped_on_city = pci;
                        break;
                    }
                }
                if (stop > 1) {
                    uint32_t spent = prefix_cost(g->map, costs, mt, path, stop, use_slot0);
                    if (cfg && cfg->on_move) {
                        for (size_t st = 1; st < stop; st++) {
                            realmrun_stack_set_pos(s, path[st].x, path[st].y);
                            realmrun_fog_reveal(&g->fog, side, s->x, s->y,
                                                realmrun_game_stack_sight(g, s));
                            cfg->on_move(cfg->on_move_ctx, side, i,
                                         path[st].x, path[st].y);
                        }
                    }
                    realmrun_stack_set_pos(s, path[stop - 1].x, path[stop - 1].y);
                    realmrun_stack_spend_with_bonus(s, (uint16_t)spent, realmrun_game_side_bonus(g, side)->move);
                    realmrun_fog_reveal(&g->fog, side, s->x, s->y, realmrun_game_stack_sight(g, s));
                    if (!counted) { rep.stacks_moved++; counted = 1; }
                    /* S-M6-02 expansion-pace cap (tests/test_ai.c): marching toward a neutral target claims that task unless stopped early on a different incidental city. */
                    if (tgt_is_neutral && (stopped_on_city < 0 || stopped_on_city == tgt)) ai_record_neutral_acted(&neutral_acted, neutral_claimed, &neutral_tasks, tgt);
                }
                if (stop == 1 && (block > 0 || block_city >= 0))
                    realmrun_fog_reveal(&g->fog, side, s->x, s->y, realmrun_game_stack_sight(g, s));
                int bumped_city = -1;
                if (block_city >= 0 && !ai_city_has_visible_foreign_stack(g, side, block_city)) {
                    bumped_city = block_city;
                    unseen_city_bump = 1;
                    block_city = -1;
                }
                if (block > 0 && !ai_tile_has_visible_foreign_stack(g, side, path[block].x, path[block].y)) {
                    int bci = ai_city_footprint_at(g, path[block].x, path[block].y);
                    if (bci >= 0 && g->cities.cities[bci].side != side) bumped_city = bci;
                    bump_cost = ai_tile_cost(costs, mt, g->map, path[block].x, path[block].y, use_slot0);
                    unseen_city_bump = 1;
                }
                if (unseen_city_bump) {
                    int probed = 0;
                    /* Pay for the blocked step, then probe clockwise around its footprint. */
                    uint16_t available = realmrun_stack_move_points(s);
                    if (bump_cost > available) bump_cost = available;
                    realmrun_stack_spend_with_bonus(s, bump_cost, realmrun_game_side_bonus(g, side)->move);
                    rep.blocked++;
                    if ((bumped_city >= 0 || block > 0) && realmrun_stack_move_points(s) > 0u) {
                        int min_x, max_x, min_y, max_y;
                        if (bumped_city >= 0) {
                            const realmrun_city *bc = &g->cities.cities[bumped_city];
                            min_x = (int)bc->x; max_x = min_x + 1;
                            min_y = (int)bc->y; max_y = min_y + 1;
                        } else {
                            min_x = max_x = (int)path[block].x;
                            min_y = max_y = (int)path[block].y;
                        }
                        probed = ai_probe_perimeter(g, side, i, cfg, costs, mt, use_slot0,
                                                    min_x, max_x, min_y, max_y,
                                                    &bumped_tiles, &counted, &rep);
                    }
                    if (bumped_city >= 0 &&
                        (!probed || !ai_city_has_visible_foreign_stack(g, side, bumped_city))) {
                        bumped_cities[bumped_city] = 1;
                        if (realmrun_stack_move_points(s) > 0u)
                            reroute_bumped = 1;
                    }
                    if (bumped_city < 0 && block > 0) {
                        int seen = 0;
                        for (int k = 0; k < bumped_tiles.n; k++)
                            if (bumped_tiles.pts[k].x == path[block].x &&
                                bumped_tiles.pts[k].y == path[block].y) seen = 1;
                        if (!seen && bumped_tiles.n < 8)
                            bumped_tiles.pts[bumped_tiles.n++] = path[block];
                        stop_hops = (realmrun_stack_move_points(s) == 0u) ? 1 : 0;
                        if (!stop_hops) reroute_bumped = 1;
                    } else {
                        stop_hops = (bumped_city < 0 || realmrun_stack_move_points(s) == 0u) ? 1 : 0;
                    }
                }
                if (!unseen_city_bump && !stop_hops) {
                unsigned bx = path[block].x, by = path[block].y;
                int bci = (block != 0) ? ai_city_footprint_at(g, path[block].x, path[block].y) : -1;
                int cur_allow_neutral = (neutral_cap == 0 || (neutral_tasks + (neutral_acted >= 0 && !neutral_claimed[neutral_acted] ? 1 : 0)) < neutral_cap);
                int have_blocker = (!unseen_city_bump && block != 0 &&
                    (tactical || bci == tgt) &&
                    !(bci >= 0 && g->cities.cities[bci].side == REALMRUN_SIDE_NEUTRAL &&
                      !(bci == neutral_acted || bci == stack_neutral || (cur_allow_neutral && !neutral_claimed[bci]))) &&
                    !(bci >= 0 && g->cities.cities[bci].side != side &&
                      g->cities.cities[bci].side != REALMRUN_SIDE_NEUTRAL &&
                      !side_is_hostile(cfg ? cfg->diplo : NULL, side, g->cities.cities[bci].side)));
                if (!have_blocker && !stop_hops && !naval && !port_walk && stop == reach && stopped_on_city < 0 && reach < plen &&
                    ai_chebyshev(s->x, s->y, path[reach].x, path[reach].y) == 1u &&
                    ai_tile_has_visible_foreign_stack(g, side, path[reach].x, path[reach].y) &&
                    realmrun_stack_move_points(s) > 0u) {
                    int rci = ai_city_footprint_at(g, path[reach].x, path[reach].y);
                    if (!(rci >= 0 && g->cities.cities[rci].side == REALMRUN_SIDE_NEUTRAL &&
                          !(rci == neutral_acted || rci == stack_neutral || (cur_allow_neutral && !neutral_claimed[rci]))) &&
                        !(rci >= 0 && g->cities.cities[rci].side != side &&
                          g->cities.cities[rci].side != REALMRUN_SIDE_NEUTRAL &&
                          !side_is_hostile(cfg ? cfg->diplo : NULL, side, g->cities.cities[rci].side))) {
                        bx = path[reach].x; by = path[reach].y;
                        have_blocker = (tactical || rci == tgt);
                    }
                }
                if (!have_blocker && !naval && !port_walk && block_city >= 0 && !(g->cities.cities[block_city].side == REALMRUN_SIDE_NEUTRAL && !(block_city == neutral_acted || block_city == stack_neutral || (cur_allow_neutral && !neutral_claimed[block_city])))) {
                    if (ai_adjacent_city_defender(g, side, cfg ? cfg->diplo : NULL,
                                                 tactical, block_city,
                                                 &g->cities.cities[block_city],
                                                 s->x, s->y, &bx, &by))
                        have_blocker = 1;
                    if (!have_blocker) {
                        int best_x = -1, best_y = -1;
                        unsigned best_dist = (unsigned)-1;
                        int best_sq = 0;
                        uint16_t best_step = 0;
                        for (int ny = (int)s->y - 1; ny <= (int)s->y + 1; ny++) {
                            for (int nx = (int)s->x - 1; nx <= (int)s->x + 1; nx++) {
                                if (nx < 0 || ny < 0 || nx >= (int)g->map->width ||
                                    ny >= (int)g->map->height)
                                    continue;
                                if (ai_bumped_tiles_has(&bumped_tiles, (unsigned)nx, (unsigned)ny)) continue;
                                int occupied = 0;
                                for (int j = 0; j < REALMRUN_STACK_POOL; j++) {
                                    const realmrun_stack *d = realmrun_stack_at_const(&g->stacks, j);
                                    if (d && d->count > 0 && d->x == (unsigned)nx &&
                                        d->y == (unsigned)ny &&
                                        (d->side == side || realmrun_game_stack_visible_to(g, d, side, 0))) {
                                        occupied = 1;
                                        break;
                                    }
                                }
                                if (occupied) continue;
                                int ncity = ai_city_footprint_at(g, (unsigned)nx, (unsigned)ny);
                                if (ncity >= 0 && g->cities.cities[ncity].side != side)
                                    continue;
                                uint16_t step = ai_tile_cost(costs, mt, g->map,
                                                             (unsigned)nx, (unsigned)ny, use_slot0);
                                if (step == REALMRUN_COST_IMPASSABLE ||
                                    step > realmrun_stack_move_points(s))
                                    continue;
                                for (int j = 0; j < REALMRUN_STACK_POOL; j++) {
                                    const realmrun_stack *d = realmrun_stack_at_const(&g->stacks, j);
                                    if (!d || d->count == 0 || d->side == side ||
                                        !side_is_hostile(cfg ? cfg->diplo : NULL, side, d->side) ||
                                        ai_city_footprint_at(g, d->x, d->y) != block_city ||
                                        !realmrun_game_stack_visible_to(g, d, side, 0))
                                        continue;
                                    unsigned old_dist = ai_chebyshev(s->x, s->y, d->x, d->y);
                                    unsigned dist = ai_chebyshev((unsigned)nx, (unsigned)ny, d->x, d->y);
                                    int dx = nx - (int)d->x, dy = ny - (int)d->y;
                                    int ox = (int)s->x - (int)d->x, oy = (int)s->y - (int)d->y;
                                    int sq = dx * dx + dy * dy;
                                    if (dist > old_dist || (dist == old_dist && sq >= ox * ox + oy * oy))
                                        continue;
                                    if (best_x < 0 || dist < best_dist ||
                                        (dist == best_dist && sq < best_sq)) {
                                        best_x = nx; best_y = ny;
                                        best_dist = dist; best_sq = sq; best_step = step;
                                    }
                                }
                            }
                        }
                        if (best_x >= 0 && ai_tile_has_any_stack(g, (unsigned)best_x, (unsigned)best_y)) {
                            ai_bumped_tiles_add(&bumped_tiles, (unsigned)best_x, (unsigned)best_y);
                            uint16_t available = realmrun_stack_move_points(s);
                            if (best_step > available) best_step = available;
                            realmrun_stack_spend_with_bonus(s, best_step, realmrun_game_side_bonus(g, side)->move);
                            rep.blocked++;
                            stop_hops = (realmrun_stack_move_points(s) == 0u) ? 1 : 0;
                            if (!stop_hops) reroute_bumped = 1;
                        } else if (best_x >= 0) {
                            realmrun_stack_set_pos(s, (unsigned)best_x, (unsigned)best_y);
                            realmrun_stack_spend_with_bonus(s, best_step, realmrun_game_side_bonus(g, side)->move);
                            realmrun_fog_reveal(&g->fog, side, s->x, s->y, realmrun_game_stack_sight(g, s));
                            if (cfg && cfg->on_move)
                                cfg->on_move(cfg->on_move_ctx, side, i, s->x, s->y);
                            if (!counted) { rep.stacks_moved++; counted = 1; }
                        }
                    }
                }
                int can_atk = 0;
                if (!naval && !port_walk && have_blocker) {
                    int strength;
                    if (tactical) {
                        int bcity = ai_city_footprint_at(g, bx, by);
                        strength = ai_effective_foreign_strength(
                            g, side, bx, by, bcity, cfg ? cfg->diplo : NULL);
                        if (strength == 0 && ai_chebyshev(s->x, s->y, bx, by) == 1u) {
                            realmrun_fog_reveal(&g->fog, side, s->x, s->y,
                                               realmrun_game_stack_sight(g, s));
                            strength = ai_effective_foreign_strength(
                                g, side, bx, by, bcity, cfg ? cfg->diplo : NULL);
                        }
                        can_atk = (strength > 0 && rng &&
                                   ai_effective_stack_strength(g, s, -1) * 10 >=
                                       strength * atk_ratio_x10);
                    } else {
                        strength = foreign_stack_strength(g, side, bx, by,
                                                          cfg ? cfg->diplo : NULL);
                        if (strength == 0 && ai_chebyshev(s->x, s->y, bx, by) == 1u) {
                            realmrun_fog_reveal(&g->fog, side, s->x, s->y,
                                               realmrun_game_stack_sight(g, s));
                            strength = foreign_stack_strength(g, side, bx, by,
                                                              cfg ? cfg->diplo : NULL);
                        }
                        can_atk = (strength > 0 && rng &&
                                   stack_combat_strength(s) >= strength * atk_ratio);
                    }
                }
                if (!naval && !port_walk && have_blocker) {
                    if (can_atk) {
                        int defender_side = -1, defender_idx = -1;
                        for (int j = 0; j < REALMRUN_STACK_POOL; ++j) {
                            const realmrun_stack *d = realmrun_stack_at_const(&g->stacks, j);
                            if (d && d->side != side && d->x == bx && d->y == by &&
                                realmrun_game_stack_visible_to(g, d, side, 0)) {
                                defender_side = d->side;
                                defender_idx = j;
                                break;
                            }
                        }
                        int atk_city_idx = ai_city_footprint_at(g, bx, by);
                        int atk_city_prev = (atk_city_idx >= 0) ? g->cities.cities[atk_city_idx].side : 0;
                        if (cfg && cfg->on_battle && defender_idx >= 0)
                            cfg->on_battle(cfg->on_battle_ctx, i, defender_idx);
                        realmrun_game_attack_result ar;
                        int atk_ci = ai_city_footprint_at(g, bx, by);
                        int atk_was_neutral = (atk_ci >= 0 && g->cities.cities[atk_ci].side == REALMRUN_SIDE_NEUTRAL);
                        if (realmrun_game_attack(g, i, bx, by, rng, &ar) == REALMRUN_OK) {
                            if (atk_was_neutral) ai_record_neutral_acted(&neutral_acted, neutral_claimed, &neutral_tasks, atk_ci);
                            if (tactical && ar.city_captured && atk_city_idx >= 0) {
                                ai_apply_post_capture_disposition(
                                    g, side, atk_city_idx, atk_city_prev,
                                    difficulty, cfg);
                            }
                            if (cfg && cfg->on_attack)
                                cfg->on_attack(cfg->on_attack_ctx, side, defender_side, &ar);
                            rep.attacks++;
                            if (ar.city_captured) rep.cities_captured++;
                            fought = 1;
                            combat_won = (ar.outcome == REALMRUN_COMBAT_ATTACKER_WINS);
                            if (ar.city_captured && tgt_is_neutral && atk_city_idx == tgt) {
                                if (!neutral_claimed[tgt]) {
                                    neutral_claimed[tgt] = 1;
                                    neutral_tasks++;
                                }
                                neutral_acted = -1;
                                if (stack_neutral == tgt) stack_neutral = -1;
                            } else if (tgt_is_neutral && atk_city_idx == tgt) {
                                ai_record_neutral_acted(&neutral_acted, neutral_claimed, &neutral_tasks, tgt);
                            }
                            ai_think_tick(cfg);
                            if (ai_aborted(cfg)) goto ai_done;
                        }
                    }
                    if (!fought)
                        rep.blocked++;
                }
                }
            }

            s = realmrun_stack_at(&g->stacks, i);
            if (!stop_hops && !naval && !port_walk && c && plen == 1 && !fought &&
                s && s->used && s->side == side) {
                unsigned atx = c->x, aty = c->y;
                if (ai_adjacent_city_defender(g, side, diplo, tactical, tgt, c,
                                             s->x, s->y, &atx, &aty)) {
                    int strength = tactical
                        ? ai_effective_foreign_strength(g, side, atx, aty, tgt, diplo)
                        : foreign_stack_strength(g, side, atx, aty, diplo);
                    int can_atk = tactical
                        ? (strength > 0 && rng && realmrun_stack_move_points(s) > 0u &&
                           ai_effective_stack_strength(g, s, -1) * 10 >= strength * atk_ratio_x10)
                        : (strength > 0 && rng && realmrun_stack_move_points(s) > 0u &&
                           stack_combat_strength(s) >= strength * atk_ratio);
                    if (can_atk) {
                        int defender_side = -1, defender_idx = -1;
                        for (int j = 0; j < REALMRUN_STACK_POOL; j++) {
                            const realmrun_stack *d = realmrun_stack_at_const(&g->stacks, j);
                            if (d && d->count > 0 && d->side != side &&
                                d->x == atx && d->y == aty &&
                                realmrun_game_stack_visible_to(g, d, side, 0)) {
                                defender_side = d->side;
                                defender_idx = j;
                                break;
                            }
                        }
                        int prev_owner = c->side;
                        if (cfg && cfg->on_battle && defender_idx >= 0)
                            cfg->on_battle(cfg->on_battle_ctx, i, defender_idx);
                        realmrun_game_attack_result ar;
                        if (realmrun_game_attack(g, i, atx, aty, rng, &ar) == REALMRUN_OK) {
                            if (tactical && ar.city_captured)
                                ai_apply_post_capture_disposition(g, side, tgt, prev_owner,
                                                                  difficulty, cfg);
                            if (cfg && cfg->on_attack)
                                cfg->on_attack(cfg->on_attack_ctx, side, defender_side, &ar);
                            rep.attacks++;
                            fought = 1;
                            combat_won = (ar.outcome == REALMRUN_COMBAT_ATTACKER_WINS);
                            if (prev_owner == REALMRUN_SIDE_NEUTRAL) ai_record_neutral_acted(&neutral_acted, neutral_claimed, &neutral_tasks, tgt);
                            if (ar.city_captured) {
                                rep.cities_captured++;
                                cap_now = 1;
                                if (prev_owner == REALMRUN_SIDE_NEUTRAL) ai_record_neutral_acted(&neutral_acted, neutral_claimed, &neutral_tasks, tgt);
                            }
                            s = realmrun_stack_at(&g->stacks, i);
                            if (s && s->used && s->side == side)
                                realmrun_fog_reveal(&g->fog, side, s->x, s->y,
                                                    realmrun_game_stack_sight(g, s));
                            ai_think_tick(cfg);
                            if (ai_aborted(cfg)) goto ai_done;
                        }
                    }
                    if (!fought) rep.blocked++;
                }
            }
            if (!unseen_city_bump && !stop_hops && naval && !fought && s && s->used && s->side == side) {
                int can_land = (realmrun_stack_naval_kind(s) == 0);
                int cur_allow_neutral = (neutral_cap == 0 || (neutral_tasks + (neutral_acted >= 0 && !neutral_claimed[neutral_acted] ? 1 : 0)) < neutral_cap);
                realmrun_stack preview = *s;
                preview.move_type = REALMRUN_MOVE_LAND;
                realmrun_game_recompute_stack_move_type(g, &preview);
                realmrun_move_type land_mt = (realmrun_move_type)preview.move_type;
                int planned_foe = (tgt >= 0 &&
                    (g->cities.cities[tgt].side != REALMRUN_SIDE_NEUTRAL ||
                     ai_city_has_visible_foreign_stack(g, side, tgt)))
                    ? adjacent_enemy_target_city(g, side,
                        cur_allow_neutral, neutral_claimed, neutral_acted,
                        can_land, rng != NULL, tgt, bumped_cities, land_mt,
                        tactical ? ai_effective_stack_strength(g, s, -1) : stack_combat_strength(s),
                        tactical ? atk_ratio_x10 : atk_ratio * 10,
                        diplo, s->x, s->y, costs, use_slot0, realmrun_stack_move_points(s)) : -1;
                int planned_foe_adj = 0;
                if (tgt >= 0 && planned_foe == tgt) {
                    if (!ai_city_has_visible_foreign_stack(g, side, tgt)) {
                        planned_foe_adj = can_land;
                    } else if (rng != NULL && realmrun_stack_move_points(s) > 0u) {
                        unsigned ptx, pty;
                        if (ai_adjacent_city_defender(g, side, diplo, tactical, tgt,
                                                     &g->cities.cities[tgt], s->x, s->y, &ptx, &pty)) {
                            int pstr = tactical
                                ? ai_effective_foreign_strength(g, side, ptx, pty, tgt, diplo)
                                : foreign_stack_strength(g, side, ptx, pty, diplo);
                            planned_foe_adj = tactical
                                ? ai_effective_stack_strength(g, s, -1) * 10 >= pstr * atk_ratio_x10
                                : stack_combat_strength(s) >= pstr * atk_ratio;
                        }
                    }
                }
                int quay = (!planned_foe_adj && can_land) ? adjacent_neutral_target_city(g, side, cur_allow_neutral, neutral_acted,
                                                        neutral_claimed, bumped_cities,
                                                        cfg ? cfg->diplo : NULL,
                                                        s->x, s->y) : -1;
                uint16_t need = REALMRUN_COST_IMPASSABLE;
                int landing = (quay >= 0)
                                  ? ai_predict_debark_city(g, costs, side,
                                                           s->x, s->y, use_slot0, land_mt, &need)
                                  : -1;
                int neutral_landing =
                    (landing >= 0 &&
                     g->cities.cities[landing].side == REALMRUN_SIDE_NEUTRAL &&
                     !ai_city_has_visible_foreign_stack(g, side, landing) &&
                     (landing == neutral_acted || landing == stack_neutral ||
                      (cur_allow_neutral && !neutral_claimed[landing])) &&
                     !bumped_cities[landing] &&
                     need != REALMRUN_COST_IMPASSABLE);
                int debarked = 0;
                if (quay >= 0 && neutral_landing &&
                    realmrun_stack_move_points(s) >= need &&
                    realmrun_game_stack_debark(g, costs, use_slot0, i) == REALMRUN_OK) {
                    if (s->move_type != REALMRUN_MOVE_NAVAL) {
                        debarked = 1; naval = 0;
                        if (!counted) { rep.stacks_moved++; counted = 1; }
                        int landed = ai_city_footprint_at(g, s->x, s->y);
                        int landed_neutral =
                            (landed >= 0 &&
                             g->cities.cities[landed].side == REALMRUN_SIDE_NEUTRAL &&
                             !neutral_claimed[landed]);
                        if (landed_neutral) {
                            ai_record_neutral_acted(&neutral_acted, neutral_claimed, &neutral_tasks, landed);
                        }
                    } else {
                        rep.blocked++;
                        bumped_cities[landing] = 1;
                        debarked = 1;
                        stop_hops = (realmrun_stack_move_points(s) == 0u) ? 1 : 0;
                        if (!stop_hops) reroute_bumped = 1;
                    }
                } else if (!debarked) {
                    int foe = planned_foe_adj ? planned_foe : adjacent_enemy_target_city(g, side,
                                                         cur_allow_neutral, neutral_claimed, neutral_acted,
                                                         can_land, rng != NULL, tgt,
                                                         bumped_cities, land_mt,
                                                         tactical ? ai_effective_stack_strength(g, s, -1) : stack_combat_strength(s),
                                                         tactical ? atk_ratio_x10 : atk_ratio * 10,
                                                         diplo, s->x, s->y, costs,
                                                         use_slot0, realmrun_stack_move_points(s));
                    if (foe >= 0) {
                        const realmrun_city *fc = &g->cities.cities[foe];
                        if (can_land && !ai_city_has_visible_foreign_stack(g, side, foe)) {
                            uint16_t step = ai_tile_cost(
                                costs, land_mt, g->map, fc->x, fc->y, use_slot0);
                            if (step != REALMRUN_COST_IMPASSABLE &&
                                realmrun_stack_move_points(s) >= step) {
                                int prev_owner = fc->side;
                                realmrun_capture_disposition disp =
                                    tactical ? ai_pick_capture_disposition(g, side, fc, prev_owner,
                                                                difficulty, diplo) : REALMRUN_CAPTURE_OCCUPY;
                                if (ai_city_has_foreign_stack(g, side, foe) ||
                                    ai_tile_has_any_stack(g, fc->x, fc->y)) {
                                    int probed = 0;
                                    realmrun_stack_spend_with_bonus(s, step, realmrun_game_side_bonus(g, side)->move);
                                    realmrun_fog_reveal(&g->fog, side, s->x, s->y, realmrun_game_stack_sight(g, s));
                                    rep.blocked++;
                                    if (realmrun_stack_move_points(s) > 0u) {
                                        probed = ai_probe_perimeter(g, side, i, cfg, costs, REALMRUN_MOVE_NAVAL, use_slot0,
                                                                    (int)fc->x, (int)fc->x + 1, (int)fc->y, (int)fc->y + 1,
                                                                    &bumped_tiles, &counted, &rep);
                                    }
                                    if (!probed || !ai_city_has_visible_foreign_stack(g, side, foe)) {
                                        bumped_cities[foe] = 1;
                                        if (realmrun_stack_move_points(s) > 0u)
                                            reroute_bumped = 1;
                                    }
                                    stop_hops = (realmrun_stack_move_points(s) == 0u) ? 1 : 0;
                                } else if (realmrun_game_capture_city_disposition(
                                        g, foe, side, disp, NULL) == REALMRUN_OK) {
                                    if (disp == REALMRUN_CAPTURE_RAZE &&
                                        prev_owner >= 1 && prev_owner != side &&
                                        cfg && cfg->diplo_mut) {
                                        realmrun_diplo_record_razing(cfg->diplo_mut, side,
                                                                     prev_owner, 1);
                                    }
                                    realmrun_stack_set_pos(s, fc->x, fc->y);
                                    realmrun_stack_spend_with_bonus(s, step, realmrun_game_side_bonus(g, side)->move);
                                    s->move_type = REALMRUN_MOVE_LAND;
                                    realmrun_game_recompute_stack_move_type(g, s);
                                    realmrun_fog_reveal(&g->fog, side, s->x, s->y,
                                                        realmrun_game_stack_sight(g, s));
                                    if (cfg && cfg->on_move)
                                        cfg->on_move(cfg->on_move_ctx, side, i, fc->x, fc->y);
                                    if (!counted) { rep.stacks_moved++; counted = 1; }
                                    rep.cities_captured++;
                                    cap_now = 1;
                                } else {
                                    rep.blocked++;
                                }
                            }
                        } else {
                            unsigned atx = fc->x, aty = fc->y;
                            int strength = -1;
                            if (ai_adjacent_city_defender(g, side, diplo, tactical,
                                                          foe, fc, s->x, s->y,
                                                          &atx, &aty)) {
                                strength = tactical
                                    ? ai_effective_foreign_strength(g, side, atx, aty, foe, diplo)
                                    : foreign_stack_strength(g, side, atx, aty, diplo);
                            }
                            int can_amp = tactical
                                              ? (strength >= 0 && rng &&
                                                 realmrun_stack_move_points(s) > 0u &&
                                                 ai_effective_stack_strength(g, s, -1) * 10 >=
                                                     strength * atk_ratio_x10)
                                              : (strength >= 0 && rng &&
                                                 realmrun_stack_move_points(s) > 0u &&
                                                 stack_combat_strength(s) >= strength * atk_ratio);
                            if (can_amp) {
                                int defender_side = -1, defender_idx = -1;
                                for (int j = 0; j < REALMRUN_STACK_POOL; ++j) {
                                    const realmrun_stack *d =
                                        realmrun_stack_at_const(&g->stacks, j);
                                    if (d && d->side != side &&
                                        d->x == atx && d->y == aty &&
                                        realmrun_game_stack_visible_to(g, d, side, 0)) {
                                        defender_side = d->side;
                                        defender_idx = j;
                                        break;
                                    }
                                }
                                int amp_prev = fc->side;
                                if (cfg && cfg->on_battle && defender_idx >= 0)
                                    cfg->on_battle(cfg->on_battle_ctx, i, defender_idx);
                                realmrun_game_attack_result ar;
                                if (realmrun_game_attack(g, i, atx, aty, rng,
                                                         &ar) == REALMRUN_OK) {
                                    if (amp_prev == REALMRUN_SIDE_NEUTRAL)
                                        ai_record_neutral_acted(&neutral_acted, neutral_claimed,
                                                                &neutral_tasks, foe);
                                    if (tactical && ar.city_captured) {
                                        ai_apply_post_capture_disposition(
                                            g, side, foe, amp_prev, difficulty, cfg);
                                    }
                                    if (cfg && cfg->on_attack)
                                        cfg->on_attack(cfg->on_attack_ctx, side,
                                                       defender_side, &ar);
                                    rep.attacks++;
                                    if (ar.city_captured) rep.cities_captured++;
                                    fought = 1;
                                    combat_won = (ar.outcome == REALMRUN_COMBAT_ATTACKER_WINS);
                                    if (ar.city_captured) {
                                        realmrun_stack *w =
                                            realmrun_stack_at(&g->stacks, i);
                                        if (w && w->move_type == REALMRUN_MOVE_NAVAL &&
                                            !ai_tile_is_naval_water(g->map, costs,
                                                                    w->x, w->y, use_slot0))
                                            w->move_type = REALMRUN_MOVE_LAND;
                                    }
                                    ai_think_tick(cfg);
                                    if (ai_aborted(cfg)) goto ai_done;
                                }
                            }
                            if (!fought)
                                rep.blocked++;
                        }
                    }
                }
            }

            s = realmrun_stack_at(&g->stacks, i);
            if (!reroute_bumped && !stop_hops && !fought && !cap_now && s && s->used && s->side == side) {
                int cidx = target_city_at(g, side, allow_neutral, neutral_claimed,
                                          s->x, s->y, cfg ? cfg->diplo : NULL);
                if (!naval) {
                    int footprint = ai_city_footprint_at(g, s->x, s->y);
                    if (footprint >= 0 &&
                        city_is_target(&g->cities.cities[footprint], side, allow_neutral,
                                       cfg ? cfg->diplo : NULL) &&
                        !ai_city_has_foreign_stack(g, side, footprint))
                        cidx = footprint;
                }
                if (cidx < 0 && !naval) {
                    int footprint = ai_city_footprint_at(g, s->x, s->y);
                    if (footprint >= 0 &&
                        city_is_target(&g->cities.cities[footprint], side,
                                       allow_neutral || footprint == neutral_acted ||
                                       footprint == stack_neutral, diplo) &&
                        ai_city_has_foreign_stack(g, side, footprint))
                        cidx = footprint;
                }
                if (cidx >= 0 && g->cities.cities[cidx].side == REALMRUN_SIDE_NEUTRAL &&
                    neutral_claimed[cidx] && cidx != stack_neutral && cidx != neutral_acted)
                    cidx = -1;
                if (cidx >= 0) {
                    int was_neutral = (g->cities.cities[cidx].side == REALMRUN_SIDE_NEUTRAL);
                    int prev_owner = g->cities.cities[cidx].side;
                    if (tile_has_foreign_stack(g, side, s->x, s->y) ||
                        ai_city_has_foreign_stack(g, side, cidx)) {
                        const realmrun_city *c = &g->cities.cities[cidx];
                        unsigned atx = c->x, aty = c->y;
                        int strength = -1;
                        realmrun_fog_reveal(&g->fog, side, s->x, s->y,
                                            realmrun_game_stack_sight(g, s));
                        if (!naval && ai_adjacent_city_defender(g, side, diplo, tactical,
                                cidx, c, s->x, s->y, &atx, &aty)) {
                            strength = tactical
                                ? ai_effective_foreign_strength(g, side, atx, aty, cidx, diplo)
                                : foreign_stack_strength(g, side, atx, aty, diplo);
                        }
                        int can_atk = tactical
                            ? (strength > 0 && rng && realmrun_stack_move_points(s) > 0u &&
                               ai_effective_stack_strength(g, s, -1) * 10 >= strength * atk_ratio_x10)
                            : (strength > 0 && rng && realmrun_stack_move_points(s) > 0u &&
                               stack_combat_strength(s) >= strength * atk_ratio);
                        if (can_atk) {
                            int defender_side = -1, defender_idx = -1;
                            for (int j = 0; j < REALMRUN_STACK_POOL; j++) {
                                const realmrun_stack *d = realmrun_stack_at_const(&g->stacks, j);
                                if (d && d->count > 0 && d->side != side &&
                                    d->x == atx && d->y == aty &&
                                    realmrun_game_stack_visible_to(g, d, side, 0)) {
                                    defender_side = d->side;
                                    defender_idx = j;
                                    break;
                                }
                            }
                            if (cfg && cfg->on_battle && defender_idx >= 0)
                                cfg->on_battle(cfg->on_battle_ctx, i, defender_idx);
                            realmrun_game_attack_result ar;
                            if (realmrun_game_attack(g, i, atx, aty, rng, &ar) == REALMRUN_OK) {
                                if (was_neutral) ai_record_neutral_acted(&neutral_acted, neutral_claimed, &neutral_tasks, cidx);
                                if (tactical && ar.city_captured)
                                    ai_apply_post_capture_disposition(
                                        g, side, cidx, prev_owner, difficulty, cfg);
                                if (cfg && cfg->on_attack)
                                    cfg->on_attack(cfg->on_attack_ctx, side, defender_side, &ar);
                                rep.attacks++;
                                fought = 1;
                                combat_won = (ar.outcome == REALMRUN_COMBAT_ATTACKER_WINS);
                                if (ar.city_captured) {
                                    rep.cities_captured++;
                                    cap_now = 1;
                                    if (was_neutral) ai_record_neutral_acted(&neutral_acted, neutral_claimed, &neutral_tasks, cidx);
                                }
                                s = realmrun_stack_at(&g->stacks, i);
                                if (s && s->used && s->side == side)
                                    realmrun_fog_reveal(&g->fog, side, s->x, s->y,
                                                        realmrun_game_stack_sight(g, s));
                                ai_think_tick(cfg);
                                if (ai_aborted(cfg)) goto ai_done;
                            }
                        }
                        if (!fought) rep.blocked++;
                    } else if (tactical) {
                        realmrun_capture_disposition disp =
                            ai_pick_capture_disposition(
                                g, side, &g->cities.cities[cidx], prev_owner,
                                difficulty, cfg ? cfg->diplo : NULL);
                        if (realmrun_game_capture_city_disposition(
                                g, cidx, side, disp, NULL) == REALMRUN_OK) {
                            if (disp == REALMRUN_CAPTURE_RAZE &&
                                prev_owner >= 1 && prev_owner != side &&
                                cfg && cfg->diplo_mut) {
                                realmrun_diplo_record_razing(cfg->diplo_mut, side,
                                                             prev_owner, 1);
                            }
                            rep.cities_captured++;
                            cap_now = 1;
                            if (was_neutral)
                                ai_record_neutral_acted(&neutral_acted, neutral_claimed, &neutral_tasks, cidx);
                        }
                    } else if (realmrun_game_capture_city(g, cidx, side) == REALMRUN_OK) {
                        rep.cities_captured++;
                        cap_now = 1;
                        if (was_neutral)
                            ai_record_neutral_acted(&neutral_acted, neutral_claimed, &neutral_tasks, cidx);
                    }
                }
            }

            if (neutral_acted >= 0 && neutral_acted < REALMRUN_CITY_POOL) {
                if (cap_now && g->cities.cities[neutral_acted].side == side) {
                    if (!neutral_claimed[neutral_acted]) {
                        neutral_claimed[neutral_acted] = 1;
                        neutral_tasks++;
                    }
                    if (stack_neutral == neutral_acted)
                        stack_neutral = -1;
                } else {
                    stack_neutral = neutral_acted;
                }
            }

            s = realmrun_stack_at(&g->stacks, i);
            if (reroute_bumped && hop + 1 >= max_hops && max_hops < 8)
                max_hops++;
            if (stop_hops || (!tactical && !reroute_bumped) || !s || s->side != side || s->count <= 0)
                break; /* exit hop loop for stack i only */
            if (!reroute_bumped && !cap_now && !combat_won && s->x == sx_pre && s->y == sy_pre)
                break;
        }
        if (stack_neutral >= 0 && stack_neutral < REALMRUN_CITY_POOL &&
            g->cities.cities[stack_neutral].side == REALMRUN_SIDE_NEUTRAL &&
            !neutral_claimed[stack_neutral]) {
            neutral_claimed[stack_neutral] = 1;
            neutral_tasks++;
        }
    }

ai_done:
    rep.aborted = ai_aborted(cfg) ? 1 : 0;
    if (out_report) *out_report = rep;
    return REALMRUN_OK;
}

static int ai_can_declare_war_pair(const realmrun_game *g,
                                   const realmrun_diplo_state *diplo,
                                   int side, int m)
{
    return realmrun_diplo_relation_of(diplo, side, m) == REALMRUN_DIPLO_PEACE &&
           !realmrun_diplo_peace_offer_pending(diplo, side, m) &&
           !realmrun_diplo_peace_offer_pending(diplo, m, side) &&
           ai_ire_top(diplo, side, m) &&
           ai_side_can_declare_war_on(g, side, m);
}

static void diplo_policy_impl(const realmrun_game *g, int side, int difficulty,
                              int allow_war, realmrun_diplo_state *diplo)
{
    (void)difficulty; /* S-M6-02 §3 / §9 Target 1: all AI levels 1..3 can declare war */
    if (!diplo || side <= REALMRUN_SIDE_NEUTRAL || side >= diplo->side_count) {
        return;
    }

    /* Evaluate WAR peace resolution, PEACE alliance accept/offer, and PEACE
     * war declarations in three sequential passes over 1..side_count-1 so the
     * outcome does not depend on rival side-index ordering. `was_war[m]`
     * records pairs that began this policy call at WAR so a newly accepted
     * peace is never re-evaluated as a PEACE pair in Passes 2–3 on the same
     * turn (post-peace no-new-saved-state rule). */
    uint8_t was_war[REALMRUN_DIPLO_MAX_SIDES] = {0};

    /* W3CP F-03 (diplomacy-mod): perm_bias eligibility gate; NULL `g` or fix
     * off => vanilla, byte-identical policy (no perm_bias consultation). */
    const realmrun_codepatch *cp = g ? g->codepatch : NULL;

    /* Pass 1: resolve WAR pairs (peace accept / peace offer) across all `m`. */
    for (int m = 1; m < diplo->side_count; m++) {
        if (m == side) {
            continue;
        }
        if (realmrun_diplo_relation_of(diplo, side, m) != REALMRUN_DIPLO_WAR) {
            continue;
        }
        was_war[m] = 1;
        if (realmrun_diplo_peace_offer_pending(diplo, m, side) &&
            ai_ire_low(diplo, side, m) &&
            ai_f03_peace_eligible(cp, diplo, side, m)) {
            realmrun_diplo_accept_peace(diplo, side, m);
            continue; /* now at peace; no fresh offer needed */
        }
        if ((ai_ire_low(diplo, side, m) || ai_side_is_losing_to(g, side, m)) &&
            ai_f03_peace_eligible(cp, diplo, side, m)) {
            realmrun_diplo_offer_peace(diplo, side, m);
        }
    }

    /* Pass 2: resolve PEACE alliance accept / offer across all `m` that did
     * not start this call at WAR. Target 3: ire == 0 (`ai_ire_lowest`) only. */
    for (int m = 1; m < diplo->side_count; m++) {
        if (m == side || was_war[m]) {
            continue;
        }
        if (realmrun_diplo_relation_of(diplo, side, m) != REALMRUN_DIPLO_PEACE) {
            continue;
        }
        if (realmrun_diplo_offer_pending(diplo, m, side) &&
            ai_ire_lowest(diplo, side, m) &&
            ai_f03_alliance_eligible(cp, diplo, side, m)) {
            realmrun_diplo_ally(diplo, side, m);
            continue;
        }
        if (ai_ire_lowest(diplo, side, m) && ai_shares_war_enemy(diplo, side, m) &&
            ai_f03_alliance_eligible(cp, diplo, side, m)) {
            realmrun_diplo_offer_alliance(diplo, side, m);
        }
    }

    /* Pass 3: at most one PEACE war declaration (Targets 1 & 2, all AI levels
     * 1..3 when allow_war is set). Single-enemy war preference: neither `side`
     * nor candidate `m` may already have an active war with any active or
     * populated side, and `m` must not have just exited WAR in Pass 1. */
    if (allow_war && !ai_has_active_war(g, diplo, side)) {
        for (int m = 1; m < diplo->side_count; m++) {
            if (m == side || was_war[m]) {
                continue;
            }
            if (ai_can_declare_war_pair(g, diplo, side, m) &&
                !ai_has_active_war(g, diplo, m)) {
                realmrun_diplo_declare_war(diplo, side, m);
                break;
            }
        }
    }
}

void realmrun_ai_diplo_policy(const realmrun_game *g, int side, int difficulty,
                              realmrun_diplo_state *diplo)
{
    diplo_policy_impl(g, side, clamp_difficulty(difficulty), 1, diplo);
}

void realmrun_ai_peace_policy(const realmrun_game *g, int side,
                              realmrun_diplo_state *diplo)
{
    diplo_policy_impl(g, side, REALMRUN_AI_DIFFICULTY_MIN, 0, diplo);
}

/* ------------------------------------------------------------------ */
/* AI hero skill/spell learning & spell casting (12-wire2: W3CP        */
/* "Warlords III Code Patch by trixy" F-05, F-06, F-07)                */
/* ------------------------------------------------------------------ */

int realmrun_ai_hero_next_tier(const realmrun_hero *h)
{
    if (!h || !h->has_class) return 0;
    for (int t = 1; t <= REALMRUN_HERO_LEVELS; t++) {
        const realmrun_effect_slot *s = &h->class_skills[t - 1];
        if (s->effect_code != REALMRUN_EFFECT_NONE && !h->skill_learned[t - 1])
            return t;
    }
    return 0;
}

static const realmrun_spl *find_spell_by_stem(const char *stem,
                                              const realmrun_spl *spells,
                                              const char *const *spell_stems,
                                              size_t spell_count)
{
    if (!stem || stem[0] == '\0' || !spells || spell_count == 0) return NULL;
    for (size_t i = 0; i < spell_count; i++) {
        const char *cand = (spell_stems && spell_stems[i]) ? spell_stems[i]
                                                           : spells[i].name;
        if (cand && realmrun_spell_stem_equals(cand, stem))
            return &spells[i];
        if (realmrun_spell_stem_equals(spells[i].name, stem))
            return &spells[i];
    }
    return NULL;
}

int realmrun_ai_hero_skill_base_weight(const realmrun_effect_slot *slot,
                                       int hero_move, uint16_t warding_bits,
                                       const realmrun_spl *spells,
                                       const char *const *spell_stems,
                                       size_t spell_count,
                                       const realmrun_codepatch *cfg)
{
    if (!slot || slot->effect_code == REALMRUN_EFFECT_NONE) return 0;
    uint16_t code = slot->effect_code;
    int base = slot->param1 > 0 ? (int)slot->param1 : 1;

    if (code == REALMRUN_EFFECT_PERSONAL_MOVE ||
        code == REALMRUN_EFFECT_GROUP_MOVE) {
        return realmrun_move_upgrade_weight(cfg, base, hero_move);
    }

    if (code == REALMRUN_EFFECT_PERSONAL_RESIST || code == REALMRUN_EFFECT_GROUP_WALLS) {
        realmrun_warding_tier tier = realmrun_warding_tier_from_bits(warding_bits);
        int w_tier = realmrun_warding_upgrade_weight(cfg, base, tier);
        int w_bits = realmrun_warding_upgrade_weight_from_bits(cfg, base, warding_bits);
        return w_tier == w_bits ? w_tier : w_bits;
    }

    if (code == REALMRUN_EFFECT_LEARN_SPELL) {
        const realmrun_spl *spl = find_spell_by_stem(
            slot->ref_code, spells, spell_stems, spell_count);
        int spell_base = 1;
        if (spl) {
            int sw = realmrun_spell_ai_weight(spl, cfg);
            if (sw > 0) spell_base = sw;
        }
        return realmrun_caster_spell_upgrade_weight(cfg, spell_base);
    }

    return base * REALMRUN_AI_SKILL_DEFAULT_MULT;
}

int realmrun_ai_hero_skill_weight(const realmrun_effect_slot *slot,
                                  int hero_move, uint16_t warding_bits,
                                  const realmrun_spl *spells,
                                  const char *const *spell_stems,
                                  size_t spell_count,
                                  const realmrun_codepatch *cfg,
                                  realmrun_rng *rng)
{
    if (!slot || slot->effect_code == REALMRUN_EFFECT_NONE) return 0;
    int w = realmrun_ai_hero_skill_base_weight(
        slot, hero_move, warding_bits, spells, spell_stems, spell_count, cfg);
    if (rng)
        return realmrun_randomize_upgrade_weight(cfg, w, rng);
    int neutral_roll = (cfg &&
                        realmrun_codepatch_enabled(cfg, REALMRUN_CODEPATCH_F07))
                           ? 11
                           : 20;
    return realmrun_randomize_upgrade_weight_roll(cfg, w, neutral_roll);
}

int realmrun_ai_hero_best_affordable_tier(const realmrun_hero *h, int hero_move,
                                          uint16_t warding_bits,
                                          const realmrun_spl *spells,
                                          const char *const *spell_stems,
                                          size_t spell_count,
                                          const realmrun_codepatch *cfg,
                                          realmrun_rng *rng, int *out_weight)
{
    if (out_weight) *out_weight = 0;
    if (!h || !h->has_class) return 0;
    int best_tier = 0;
    int best_w = 0;
    /* Free-order choice like the human DLG_ABIL screen: every unlearned,
     * non-empty slot whose AP cost fits the current pool is a candidate,
     * regardless of whether lower tiers were learned. Ties keep the lower
     * tier so the scan stays deterministic for a given RNG stream. */
    for (int t = 1; t <= REALMRUN_HERO_LEVELS; t++) {
        const realmrun_effect_slot *s = &h->class_skills[t - 1];
        if (s->effect_code == REALMRUN_EFFECT_NONE || h->skill_learned[t - 1])
            continue;
        uint16_t cost = h->skill_ap_costs[t - 1];
        if (cost < 1 || h->ap < (int)cost) continue;
        int w = realmrun_ai_hero_skill_weight(
            s, hero_move, warding_bits, spells, spell_stems, spell_count,
            cfg, rng);
        if (w > best_w) {
            best_w = w;
            best_tier = t;
        }
    }
    if (out_weight) *out_weight = best_w;
    return best_tier;
}

int realmrun_ai_hero_learn_skills(realmrun_hero *h, int hero_move,
                                  uint16_t warding_bits, int min_weight,
                                  const realmrun_spl *spells,
                                  const char *const *spell_stems,
                                  size_t spell_count,
                                  const realmrun_codepatch *cfg,
                                  realmrun_rng *rng)
{
    if (!h || !h->has_class) return 0;
    int learned = 0;
    for (;;) {
        int w = 0;
        int tier = realmrun_ai_hero_best_affordable_tier(
            h, hero_move, warding_bits, spells, spell_stems, spell_count,
            cfg, rng, &w);
        if (tier <= 0) break;
        /* Below the AI threshold: keep the AP banked for a later level. */
        if (w <= 0 || w < min_weight) break;

        const realmrun_effect_slot *slot = &h->class_skills[tier - 1];
        if (realmrun_hero_learn_skill_free(h, tier) != REALMRUN_OK) break;
        if (slot->effect_code == REALMRUN_EFFECT_PERSONAL_MOVE ||
            slot->effect_code == REALMRUN_EFFECT_GROUP_MOVE) {
            hero_move += (int)slot->param1;
        }
        learned++;
    }
    return learned;
}

realmrun_err realmrun_ai_side_learn_best_skill(realmrun_game *g, int side,
                                               realmrun_rng *rng,
                                               int *out_hero_id, int *out_tier,
                                               int *out_weight)
{
    if (out_hero_id) *out_hero_id = -1;
    if (out_tier) *out_tier = 0;
    if (out_weight) *out_weight = 0;
    if (!g || !g->heroes || g->hero_count == 0) return REALMRUN_E_INVALID;
    if (side < 1 || side >= g->side_count) return REALMRUN_E_INVALID;

    int best_hero = -1;
    int best_tier = 0;
    int best_w = 0;

    for (size_t i = 0; i < g->hero_count; i++) {
        int hside = g->hero_sides ? g->hero_sides[i] : 1;
        if (hside != side) continue;
        const realmrun_hero *h = &g->heroes[i];
        int hmove = g->hero_moves ? g->hero_moves[i] : 0;
        uint16_t wbits = g->hero_warding_bits ? g->hero_warding_bits[i] : 0u;
        int w = 0;
        int tier = realmrun_ai_hero_best_affordable_tier(
            h, hmove, wbits, g->spells, g->spell_stems, g->spell_count,
            g->codepatch, rng, &w);
        if (tier <= 0) continue;
        if (w <= 0 || w < g->ai_skill_min_weight) continue;
        if (best_hero < 0 || w > best_w) {
            best_hero = (int)i;
            best_tier = tier;
            best_w = w;
        }
    }

    if (best_hero < 0) return REALMRUN_E_NOT_FOUND;
    realmrun_err err = realmrun_hero_learn_skill_free(&g->heroes[best_hero],
                                                      best_tier);
    if (err != REALMRUN_OK) return err;
    if (g->hero_moves) {
        const realmrun_effect_slot *ls =
            &g->heroes[best_hero].class_skills[best_tier - 1];
        if (ls->effect_code == REALMRUN_EFFECT_PERSONAL_MOVE ||
            ls->effect_code == REALMRUN_EFFECT_GROUP_MOVE) {
            g->hero_moves[best_hero] += (int)ls->param1;
        }
    }
    if (out_hero_id) *out_hero_id = best_hero;
    if (out_tier) *out_tier = best_tier;
    if (out_weight) *out_weight = best_w;
    return REALMRUN_OK;
}

int realmrun_ai_pick_spell(const realmrun_hero *hero,
                           const realmrun_spl *spells,
                           const char *const *spell_stems,
                           size_t spell_count, int available_mana,
                           const realmrun_codepatch *cfg, int *out_weight)
{
    if (out_weight) *out_weight = 0;
    if (!spells || spell_count == 0 || available_mana <= 0) return -1;

            int best_idx = -1;
            int best_w = 0;
            for (size_t i = 0; i < spell_count; i++) {
                const realmrun_spl *spl = &spells[i];
                if (spl->mana_cost == 0 || (int)spl->mana_cost > available_mana)
                    continue;
                if (hero && hero->has_class) {
                    const char *stem =
                        (spell_stems && spell_stems[i] && spell_stems[i][0] != '\0')
                            ? spell_stems[i]
                            : spl->name;
                    if (!stem || !realmrun_hero_knows_spell(hero, stem))
                        continue;
                }
                int slot_sum = 0;
                for (int s = 0; s < REALMRUN_SPL_EFFECT_SLOTS; s++)
                    slot_sum += realmrun_spell_ai_slot_weight(&spl->effects[s], cfg);
                int w = realmrun_spell_ai_weight(spl, cfg);
                if (w != slot_sum) w = slot_sum;
                if (w <= 0) continue;
                if (best_idx < 0 || w > best_w) {
                    best_idx = (int)i;
                    best_w = w;
                }
            }
            if (best_idx >= 0 && out_weight)
                *out_weight = best_w;
            return best_idx;
        }

        static realmrun_err ai_cast_best_spell_rng(realmrun_game *g, int side,
                                                   int hero_id,
                                                   unsigned target_x, unsigned target_y,
                                                   realmrun_rng *rng,
                                                   int *out_spell_idx,
                                                   realmrun_spell_cast_result *out_result)
        {
            if (out_spell_idx) *out_spell_idx = -1;
            if (out_result) memset(out_result, 0, sizeof(*out_result));
            if (!g || !g->spells || g->spell_count == 0) return REALMRUN_E_INVALID;
            if (side < 1 || side >= g->side_count || !g->sides[side].active)
                return REALMRUN_E_INVALID;

            const realmrun_hero *hero = NULL;
            if (g->heroes && g->hero_count > 0) {
                if (hero_id < 0 || (size_t)hero_id >= g->hero_count)
                    return REALMRUN_E_INVALID;
                if ((g->hero_sides ? g->hero_sides[hero_id] : 1) != side)
                    return REALMRUN_E_INVALID;
                hero = &g->heroes[hero_id];
            }

            int idx = realmrun_ai_pick_spell(hero, g->spells, g->spell_stems,
                                             g->spell_count, (int)g->sides[side].mana,
                                             g->codepatch, NULL);
            if (idx < 0) return REALMRUN_E_NOT_FOUND;

            realmrun_err err = realmrun_game_cast_spell_rng(
                g, side, hero_id, &g->spells[idx], target_x, target_y, rng, out_result);
            if (err != REALMRUN_OK) return err;
            if (out_spell_idx) *out_spell_idx = idx;
            return REALMRUN_OK;
        }

        realmrun_err realmrun_ai_cast_best_spell(realmrun_game *g, int side,
                                                 int hero_id,
                                                 unsigned target_x, unsigned target_y,
                                                 int *out_spell_idx,
                                                 realmrun_spell_cast_result *out_result)
        {
            return ai_cast_best_spell_rng(g, side, hero_id, target_x, target_y,
                                          g ? &g->rng : NULL, out_spell_idx,
                                          out_result);
        }

