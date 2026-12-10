/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "ruin_search.h"
#include "city.h"
#include "movement.h"

#include <limits.h>

/* Player ruin-search action layer (W3CP audit item 12). See ruin_search.h:
 * this module owns no odds maths -- it validates, rolls through the public
 * resolver (realmrun_ruin_resolve_search: the measured [SEARCHING] success
 * gate by turn + per-grade reward dice + the F-20 ally budget with the
 * measured [ALLIES] HeroAllyNumbers column), applies the typed outcome and
 * marks the ruin searched. Player-triggered only, so patch-off behaviour of
 * the turn/AI path is bit-stable. */

void realmrun_ruin_search_init(realmrun_ruin_search_state *st)
{
    if (st) {
        for (size_t i = 0; i < sizeof(st->searched) / sizeof(st->searched[0]); i++)
            st->searched[i] = 0u;
    }
}

int realmrun_ruin_search_index_at(const realmrun_scenario *scn,
                                  unsigned x, unsigned y)
{
    const realmrun_placement_table *t = scn ? realmrun_scenario_ruins(scn) : NULL;
    if (!t)
        return -1;
    for (uint16_t i = 0; i < t->count; i++) {
        realmrun_placement p;
        if (realmrun_placement_get(t, i, &p) != REALMRUN_OK)
            continue;
        if (p.x == x && p.y == y)
            return (int)i;
    }
    return -1;
}

int realmrun_ruin_search_done(const realmrun_ruin_search_state *st, int ruin_index)
{
    if (!st || ruin_index < 0 || ruin_index >= REALMRUN_RUIN_SEARCH_TRACKED)
        return 0;
    return (st->searched[(unsigned)ruin_index / 32] >> (unsigned)(ruin_index % 32)) & 1u;
}

void realmrun_ruin_search_mark(realmrun_ruin_search_state *st, int ruin_index)
{
    if (!st || ruin_index < 0 || ruin_index >= REALMRUN_RUIN_SEARCH_TRACKED)
        return; /* beyond the bound: never marked -> always searchable (?) */
    st->searched[(unsigned)ruin_index / 32] |= 1u << (unsigned)(ruin_index % 32);
}

/* Shared validation for _preview / _apply (see bribe_ids_valid in diplo_bribe.c):
 * needs a live, unit-carrying stack of an active in-range `side` on a scenario
 * ruin tile that was not searched yet. Returns the matching result enum. */
static realmrun_ruin_search_result search_check(const realmrun_ruin_search_state *st,
                                                const realmrun_scenario *scn,
                                                const realmrun_game *g,
                                                int side, int stack_index,
                                                int *out_ruin)
{
    const realmrun_stack *s;

    if (out_ruin)
        *out_ruin = -1;
    if (!st || !scn || !g)
        return REALMRUN_RUIN_SEARCH_ERR_ARGS;
    if (side < 1 || side >= g->side_count || side >= REALMRUN_GAME_MAX_SIDES)
        return REALMRUN_RUIN_SEARCH_ERR_ARGS;
    if (g->sides[side].active == 0)
        return REALMRUN_RUIN_SEARCH_ERR_ARGS;

    s = realmrun_stack_at_const(&g->stacks, stack_index);
    if (!s || s->side != side || s->count <= 0)
        return REALMRUN_RUIN_SEARCH_ERR_ARGS;
    if (g->heroes != NULL && g->hero_count > 0) {
        int u = 0;
        while (u < s->count && s->units[u].kind < REALMRUN_GAME_HERO_KIND_BASE)
            u++;
        if (u == s->count)
            return REALMRUN_RUIN_SEARCH_ERR_NO_HERO;
    }

    int ruin = realmrun_ruin_search_index_at(scn, s->x, s->y);
    if (ruin < 0)
        return REALMRUN_RUIN_SEARCH_ERR_ARGS;
    if (realmrun_ruin_search_done(st, ruin))
        return REALMRUN_RUIN_SEARCH_ERR_SEARCHED;

    if (out_ruin)
        *out_ruin = ruin;
    return REALMRUN_RUIN_SEARCH_OK;
}

realmrun_ruin_search_result realmrun_ruin_search_preview(
    const realmrun_ruin_search_state *st, const realmrun_scenario *scn,
    const realmrun_game *g, int side, int stack_index)
{
    return search_check(st, scn, g, side, stack_index, NULL);
}

/* Overflow-safe credit: adds `amount` (>= 0) to *value, clamping at INT32_MAX. */
static void credit_clamped(int32_t *value, long amount)
{
    if (!value || amount <= 0)
        return;
    if (amount > (long)INT32_MAX)
        amount = INT32_MAX;
    long v = (long)*value + amount;
    if (v > (long)INT32_MAX)
        v = INT32_MAX;
    *value = (int32_t)v;
}

realmrun_ruin_search_result realmrun_ruin_search_apply(
    realmrun_ruin_search_state *st, const realmrun_scenario *scn,
    realmrun_game *g, int side, int stack_index,
    const realmrun_ruin_table *table, realmrun_ruin_search_outcome *out)
{
    realmrun_ruin_result roll;
    realmrun_ruin_search_outcome res;
    int ruin = -1;
    realmrun_ruin_search_result e =
        search_check(st, scn, g, side, stack_index, &ruin);
    if (e != REALMRUN_RUIN_SEARCH_OK)
        return e;

    /* Grade stays the documented (?) policy NORMAL (the selection rule is
     * unmeasured, FORMATS.md "Ruin grade selection"). The reward roll runs
     * through the MEASURED [SEARCHING] success gate (g->turn selects the
     * early/base regime) and the F-20 ally budget indexes the MEASURED
     * [ALLIES] HeroAllyNumbers column; row 0 and one point per ally stay (?)
     * (ruin_search.h). F-19/F-20 gates flow through g->codepatch. */
    realmrun_err r = realmrun_ruin_resolve_search(table, REALMRUN_RUIN_NORMAL,
                                                  g->rules, g->codepatch,
                                                  g->turn, 1, &g->rng, &roll);
    if (r != REALMRUN_OK)
        return REALMRUN_RUIN_SEARCH_ERR_ARGS;

    res.roll = roll;
    res.ruin_index = ruin;
    res.sage_radius = 0u;

    /* Apply the typed outcome. sx/sy survive a DEATH stack free. */
    realmrun_stack *s = realmrun_stack_at(&g->stacks, stack_index);
    unsigned sx = s->x, sy = s->y;
    switch (roll.kind) {
    case REALMRUN_RUIN_GOLD:
        credit_clamped(&g->sides[side].treasury, roll.amount);
        break;
    case REALMRUN_RUIN_MANA:
        credit_clamped(&g->sides[side].mana, roll.amount);
        break;
    case REALMRUN_RUIN_ALLY: {
        /* (?) Allies join the searching stack; overflow founds a new stack on
         * the same tile (public stack API only). */
        realmrun_unit u = { REALMRUN_PROD_MOVE, REALMRUN_PROD_MOVE, 0, 0, 0, 0, 0, 0 };
        int ally_mt = REALMRUN_MOVE_LAND;
        const int has_arms = g->arms != NULL && g->arm_count > 0;
        realmrun_move_cost_table mct;
        int use_slot0 = (g->terrain_len > 0 && realmrun_move_cost_table_from_terrain(&mct, g->terrain_blob, g->terrain_len)) ? 1 : 0;
        if (!use_slot0)
            realmrun_move_cost_table_neutral(&mct);
        int on_own_city = 0;
        for (int i = 0; i < g->cities.count; i++) {
            const realmrun_city *c = &g->cities.cities[i];
            if (!c->razed && c->side == side &&
                sx >= c->x && sx <= c->x + 1u &&
                sy >= c->y && sy <= c->y + 1u) {
                on_own_city = 1;
                break;
            }
        }
        const int check_tile = g->map && sx < g->map->width &&
                               sy < g->map->height && !on_own_city;
        if (s->move_type == REALMRUN_MOVE_NAVAL) {
            res.roll.kind = REALMRUN_RUIN_NOTHING;
            res.roll.amount = 0;
            break;
        }
        if (has_arms) {
            size_t arm_count = (size_t)g->arm_count;
            if (arm_count > REALMRUN_GAME_HERO_KIND_BASE)
                arm_count = REALMRUN_GAME_HERO_KIND_BASE;
            const size_t start = (size_t)(unsigned)ruin % arm_count;
            size_t k;
            for (k = 0; k < arm_count; k++) {
                const size_t idx = (start + k) % arm_count;
                realmrun_unit_spec spec;
                realmrun_unit_spec_from_arm(&g->arms[idx], g->codepatch, &spec);
                if (spec.move_type == REALMRUN_MOVE_NAVAL ||
                    (check_tile &&
                     (use_slot0 ? realmrun_move_tile_cost_slot0(&mct, spec.move_type, g->map, sx, sy)
                                : realmrun_move_tile_cost(&mct, spec.move_type, g->map, sx, sy)) == REALMRUN_COST_IMPASSABLE))
                    continue;
                u = (realmrun_unit){ spec.move_max, spec.move_max, (uint8_t)idx,
                                     0, 0, 0, 0, 0 };
                ally_mt = spec.move_type;
                break;
            }
            if (k == arm_count) {
                res.roll.kind = REALMRUN_RUIN_NOTHING;
                res.roll.amount = 0;
                break; /* No passable non-naval ally is available. */
            }
        } else if (check_tile &&
                   (use_slot0 ? realmrun_move_tile_cost_slot0(&mct, REALMRUN_MOVE_LAND, g->map, sx, sy)
                              : realmrun_move_tile_cost(&mct, REALMRUN_MOVE_LAND, g->map, sx, sy)) == REALMRUN_COST_IMPASSABLE) {
            res.roll.kind = REALMRUN_RUIN_NOTHING;
            res.roll.amount = 0;
            break;
        }
        long to_spawn = roll.amount;
        if (to_spawn < 0)
            to_spawn = 0;
        while (to_spawn > 0 && s) {
            if (s->count < REALMRUN_STACK_MAX_UNITS &&
                realmrun_stack_add_unit(s, u) == REALMRUN_OK) {
                s->unit_move_types[s->count - 1] = (uint8_t)ally_mt;
                realmrun_game_recompute_stack_move_type(g, s);
                to_spawn--;
                continue;
            }
            int idx = realmrun_stack_spawn(&g->stacks, side, s->x, s->y,
                                           (realmrun_move_type)ally_mt);
            if (idx < 0)
                break; /* pool full: excess allies are lost (?) */
            s = realmrun_stack_at(&g->stacks, idx);
        }
        break;
    }
    case REALMRUN_RUIN_DEATH:
        /* (?) The guardian kills the searcher: the whole stack is lost. */
        for (int u = 0; u < s->count; u++) {
            int hid = realmrun_game_unit_hero_id(g, s->units[u].kind);
            if (hid >= 0) (void)realmrun_game_quest_hero_died(g, side, hid);
        }
        realmrun_stack_free(&g->stacks, stack_index);
        break;
    case REALMRUN_RUIN_ITEM:
    case REALMRUN_RUIN_NOTHING:
    default:
        break; /* surfaced only; the item grant waits on the inventory model */
    }

    /* F-19 sage map reveal around the searched ruin (?): see ruin_search.h. */
    if (g->map && realmrun_game_sage_reveal(g, side, sx, sy,
                                            &res.sage_radius) != REALMRUN_OK)
        res.sage_radius = 0u;

    realmrun_ruin_search_mark(st, ruin);
    if (out)
        *out = res;
    return REALMRUN_RUIN_SEARCH_OK;
}
