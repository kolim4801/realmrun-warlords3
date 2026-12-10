/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "diplo_game.h"

#include <string.h> /* memset */

/* Bridge the leaf diplomacy model to the live hotseat game (T-M5-04e). See
 * diplo_game.h for the (?) items: the game model supplies side_count, the
 * per-side army (unit) totals and the hero-pool diff; every city matrix stays 0. */

void realmrun_diplo_game_snapshot(const realmrun_game *g, realmrun_diplo_snapshot *out)
{
    int sc;

    if (!out) {
        return;
    }
    /* Zero everything first: the fields the game cannot supply (all city
     * matrices -- see diplo_game.h (?) items) stay a clean 0. */
    memset(out, 0, sizeof(*out));
    if (!g) {
        return; /* all-zero (side_count 0) snapshot: relation/state terms only */
    }

    /* side_count clamped into [1, MAX] exactly as realmrun_diplo_init does, so a
     * snapshot never names more sides than the diplomacy tables hold. */
    sc = g->side_count;
    if (sc < 1) {
        sc = 1;
    }
    if (sc > REALMRUN_DIPLO_MAX_SIDES) {
        sc = REALMRUN_DIPLO_MAX_SIDES;
    }
    out->side_count = sc;

    /* army_count[side] = total live UNITS the side holds (sum over its stacks).
     * "Armies" = individual units, matching the vanilla "+5 per 5 armies" term
     * (diplo_game.h (?)). The side guard also drops any stray out-of-range side. */
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, i);
        if (!s) {
            continue; /* unused pool slot */
        }
        if (s->side >= 0 && s->side < sc) {
            out->army_count[s->side] += s->count;
        }
    }

    /* hero_count[side] = heroes in the game's borrowed hero pool owned by that
     * side (g->heroes / g->hero_sides / g->hero_count, game.h). The pool wiring
     * has existed since the frontend hero layer landed, but the snapshot ignored
     * it and every hero term stayed 0 (2026-11-15 completeness audit). A NULL
     * hero_sides means "all side 1" exactly as game.h documents; the guard drops
     * out-of-range sides. */
    if (g->heroes && g->hero_count > 0) {
        size_t n = g->hero_count;
        for (size_t i = 0; i < n; i++) {
            int side = g->hero_sides ? g->hero_sides[i] : 1;
            /* side 0 marks an unused/dead pool slot (frontend hero pool) or
             * "no owner"; it is never a neutral-side hero for disposition. */
            if (side >= 1 && side < sc) {
                out->hero_count[side]++;
            }
        }
    }
}

void realmrun_diplo_game_on_attack(realmrun_diplo_state *st, int attacker_side, int defender_side)
{
    if (!st) {
        return;
    }
    /* Neutral (id 0) and out-of-range sides are ignored. The low bound (< 1)
     * covers both neutral and negatives; the high bound guards the tables. */
    if (attacker_side < 1 || defender_side < 1) {
        return;
    }
    if (attacker_side >= st->side_count || defender_side >= st->side_count) {
        return;
    }
    if (attacker_side >= REALMRUN_DIPLO_MAX_SIDES || defender_side >= REALMRUN_DIPLO_MAX_SIDES) {
        return;
    }
    if (attacker_side == defender_side) {
        return;
    }

    /* Already at war: an attack changes nothing (no fresh treachery, no flip). */
    if (realmrun_diplo_relation_of(st, attacker_side, defender_side) == REALMRUN_DIPLO_WAR) {
        return;
    }

    /* At peace or allied: the attack is treachery and starts a war (realmrun-own
     * choice (?)). declare_war sets WAR symmetrically and clears offers both ways. */
    realmrun_diplo_record_treachery(st, attacker_side, defender_side);
    realmrun_diplo_declare_war(st, attacker_side, defender_side);
}

void realmrun_diplo_game_end_turn(realmrun_diplo_state *st, const realmrun_game *g,
                                  const realmrun_codepatch *cfg)
{
    realmrun_diplo_snapshot snap; /* stack-owned: no heap on the turn path */

    if (!st) {
        return;
    }
    realmrun_diplo_game_snapshot(g, &snap);
    /* cfg passed through unchanged; the update still ignores it (12b, trixy Q1). */
    realmrun_diplo_update_all(st, &snap, cfg);
}
