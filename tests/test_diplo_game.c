/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "test_util.h"

#include <string.h>

#include "../src/core/diplo_game.h"
#include "../src/core/diplomacy.h"
#include "../src/core/game.h"
#include "../src/core/stack.h"
#include "../src/core/codepatch.h"

/* T-M5-04e: the diplomacy <-> live-game bridge (src/core/diplo_game). Pure C11,
 * no SDL, no game data: every game fixture is a synthetic realmrun_game built in
 * the test (the bridge reads only side_count + the stack pool, so the handle is
 * assembled by hand -- no scenario / map / fog needed).
 *
 * Asserts: snapshot per-side army (unit) totals, the documented-0 fields (hero
 * counts, all city matrices), side_count clamping and NULL/empty handling; the
 * on-attack treachery + war flip from peace AND from allied; the already-at-war
 * no-op; neutral/out-of-range/self attacker guards and NULL-safety; and that
 * end_turn is deterministic and byte-equals a manual snapshot + update_all. */

/* ---- synthetic game: add `units` units to a fresh stack for `side` ------- */
static void add_stack(realmrun_game *g, int side, int units)
{
    int idx = realmrun_stack_spawn(&g->stacks, side, 0, 0, 0);
    realmrun_stack *s;
    CHECK(idx >= 0);
    s = realmrun_stack_at(&g->stacks, idx);
    CHECK(s != NULL);
    for (int u = 0; u < units; u++) {
        realmrun_unit unit;
        memset(&unit, 0, sizeof(unit));
        unit.move_points = 2;
        unit.move_max = 2;
        unit.kind = 0;
        CHECK(realmrun_stack_add_unit(s, unit) == REALMRUN_OK);
    }
}

static void build_game(realmrun_game *g)
{
    memset(g, 0, sizeof(*g));
    g->side_count = REALMRUN_GAME_MAX_SIDES; /* 8 */
    realmrun_stack_pool_init(&g->stacks);
    /* side 1: two stacks, 3 + 2 = 5 units. side 2: one stack, 1 unit.
     * side 3: no stacks (0). neutral side 0: one stack, 4 units. */
    add_stack(g, 1, 3);
    add_stack(g, 1, 2);
    add_stack(g, 2, 1);
    add_stack(g, 0, 4);
}

/* === snapshot ============================================================ */

static void test_snapshot_counts(void)
{
    realmrun_game g;
    realmrun_diplo_snapshot snap;
    build_game(&g);

    /* dirty the snapshot first to prove the bridge zeroes it. */
    memset(&snap, 0x5a, sizeof(snap));
    realmrun_diplo_game_snapshot(&g, &snap);

    CHECK(snap.side_count == REALMRUN_GAME_MAX_SIDES);

    /* army_count = total UNITS per side (summed over its stacks). */
    CHECK(snap.army_count[0] == 4);
    CHECK(snap.army_count[1] == 5);
    CHECK(snap.army_count[2] == 1);
    CHECK(snap.army_count[3] == 0);
    for (int s = 4; s < REALMRUN_DIPLO_MAX_SIDES; s++) {
        CHECK(snap.army_count[s] == 0);
    }

    /* documented-0 fields: hero counts and every city matrix stay 0 (?). */
    for (int s = 0; s < REALMRUN_DIPLO_MAX_SIDES; s++) {
        CHECK(snap.hero_count[s] == 0);
        for (int m = 0; m < REALMRUN_DIPLO_MAX_SIDES; m++) {
            CHECK(snap.linked_cities[s][m] == 0);
            CHECK(snap.cities_pref_dead[s][m] == 0);
            CHECK(snap.cities_prefer_other[s][m] == 0);
            CHECK(snap.cities_prefer_target_other_owner[s][m] == 0);
            CHECK(snap.cities_pref_owner_is_target_ally[s][m] == 0);
        }
    }
}

static void test_snapshot_edges(void)
{
    realmrun_game g;
    realmrun_diplo_snapshot snap;
    build_game(&g);

    /* NULL out: no-op (no crash). */
    realmrun_diplo_game_snapshot(&g, NULL);

    /* NULL game: fully zeroed, side_count 0. */
    memset(&snap, 0x5a, sizeof(snap));
    realmrun_diplo_game_snapshot(NULL, &snap);
    CHECK(snap.side_count == 0);
    CHECK(snap.army_count[1] == 0);

    /* empty game (no stacks): clamps side_count, all counts 0. */
    memset(&g, 0, sizeof(g));
    g.side_count = REALMRUN_GAME_MAX_SIDES;
    realmrun_stack_pool_init(&g.stacks);
    realmrun_diplo_game_snapshot(&g, &snap);
    CHECK(snap.side_count == REALMRUN_GAME_MAX_SIDES);
    for (int s = 0; s < REALMRUN_DIPLO_MAX_SIDES; s++) {
        CHECK(snap.army_count[s] == 0);
    }

    /* over-large side_count is clamped to MAX. */
    memset(&g, 0, sizeof(g));
    g.side_count = 99;
    realmrun_stack_pool_init(&g.stacks);
    realmrun_diplo_game_snapshot(&g, &snap);
    CHECK(snap.side_count == REALMRUN_DIPLO_MAX_SIDES);

    /* side_count below 1 is clamped up to 1. */
    memset(&g, 0, sizeof(g));
    g.side_count = 0;
    realmrun_stack_pool_init(&g.stacks);
    realmrun_diplo_game_snapshot(&g, &snap);
    CHECK(snap.side_count == 1);
}

/* === on-attack =========================================================== */

static void test_attack_from_peace(void)
{
    realmrun_diplo_state st;
    realmrun_diplo_init(&st, 4); /* all pairs PEACE */

    CHECK(realmrun_diplo_relation_of(&st, 1, 2) == REALMRUN_DIPLO_PEACE);
    realmrun_diplo_game_on_attack(&st, 1, 2);
    /* peace -> treachery recorded (attacker=perp 1, victim 2) + flip to WAR. */
    CHECK(st.treachery[1][2] == 1);
    CHECK(realmrun_diplo_relation_of(&st, 1, 2) == REALMRUN_DIPLO_WAR);
    CHECK(realmrun_diplo_relation_of(&st, 2, 1) == REALMRUN_DIPLO_WAR); /* symmetric */
}

static void test_attack_from_allied(void)
{
    realmrun_diplo_state st;
    realmrun_diplo_init(&st, 4);
    realmrun_diplo_ally(&st, 1, 3);
    realmrun_diplo_offer_alliance(&st, 1, 3); /* a pending offer to clear */
    CHECK(realmrun_diplo_relation_of(&st, 1, 3) == REALMRUN_DIPLO_ALLIED);

    realmrun_diplo_game_on_attack(&st, 1, 3);
    /* allied victim is still treachery + war; declare_war clears the offer. */
    CHECK(st.treachery[1][3] == 1);
    CHECK(realmrun_diplo_relation_of(&st, 1, 3) == REALMRUN_DIPLO_WAR);
    CHECK(realmrun_diplo_offer_pending(&st, 1, 3) == 0);
}

static void test_attack_already_at_war_noop(void)
{
    realmrun_diplo_state st;
    realmrun_diplo_init(&st, 4);
    realmrun_diplo_declare_war(&st, 1, 2);
    CHECK(realmrun_diplo_relation_of(&st, 1, 2) == REALMRUN_DIPLO_WAR);
    CHECK(st.treachery[1][2] == 0);

    realmrun_diplo_game_on_attack(&st, 1, 2);
    /* already at war: nothing changes -- no fresh treachery. */
    CHECK(st.treachery[1][2] == 0);
    CHECK(realmrun_diplo_relation_of(&st, 1, 2) == REALMRUN_DIPLO_WAR);
}

static void test_attack_guards(void)
{
    realmrun_diplo_state st;
    realmrun_diplo_init(&st, 4);

    /* NULL st: no crash. */
    realmrun_diplo_game_on_attack(NULL, 1, 2);

    /* neutral side (0) either role: ignored. */
    realmrun_diplo_game_on_attack(&st, 0, 2);
    realmrun_diplo_game_on_attack(&st, 1, 0);
    /* out of range (>= side_count) and negative: ignored. */
    realmrun_diplo_game_on_attack(&st, 1, 4);
    realmrun_diplo_game_on_attack(&st, 4, 1);
    realmrun_diplo_game_on_attack(&st, -1, 2);
    /* self: ignored. */
    realmrun_diplo_game_on_attack(&st, 2, 2);

    /* none of the above touched any relation or counter. */
    for (int a = 0; a < st.side_count; a++) {
        for (int b = 0; b < st.side_count; b++) {
            CHECK(st.treachery[a][b] == 0);
            CHECK(realmrun_diplo_relation_of(&st, a, b) == REALMRUN_DIPLO_PEACE);
        }
    }
}

/* === end-turn ============================================================ */

/* Deep-equal the cached disposition table of two states. */
static int disp_tables_equal(const realmrun_diplo_state *a, const realmrun_diplo_state *b)
{
    if (a->side_count != b->side_count) {
        return 0;
    }
    for (int s = 0; s < a->side_count; s++) {
        for (int m = 0; m < a->side_count; m++) {
            if (realmrun_diplo_disposition(a, s, m) != realmrun_diplo_disposition(b, s, m)) {
                return 0;
            }
        }
    }
    return 1;
}

static void test_end_turn_matches_manual(void)
{
    realmrun_game g;
    realmrun_codepatch cfg;
    realmrun_diplo_state bridge, manual;
    realmrun_diplo_snapshot snap;

    build_game(&g);
    realmrun_codepatch_defaults(&cfg);

    /* two identically-seeded states with some relation/counter content so the
     * update has non-trivial work (war + a treachery + the army-count term). */
    realmrun_diplo_init(&bridge, 4);
    realmrun_diplo_declare_war(&bridge, 1, 2);
    realmrun_diplo_record_treachery(&bridge, 2, 1);
    memcpy(&manual, &bridge, sizeof(manual));

    /* bridge path. */
    realmrun_diplo_game_end_turn(&bridge, &g, &cfg);

    /* manual path: explicit snapshot + update_all with the same cfg. */
    realmrun_diplo_game_snapshot(&g, &snap);
    realmrun_diplo_update_all(&manual, &snap, &cfg);

    CHECK(disp_tables_equal(&bridge, &manual));

    /* the army-count term actually fired: side 1 (5 units) vs side 2 (1 unit)
     * differ, so at least one of these dispositions is non-zero. */
    CHECK(realmrun_diplo_disposition(&bridge, 1, 2) != 0 ||
          realmrun_diplo_disposition(&bridge, 2, 1) != 0);
}

static void test_end_turn_deterministic(void)
{
    realmrun_game g;
    realmrun_diplo_state a, b;

    build_game(&g);

    realmrun_diplo_init(&a, 4);
    realmrun_diplo_declare_war(&a, 1, 2);
    memcpy(&b, &a, sizeof(b));

    /* NULL cfg (vanilla) on both; identical inputs -> identical disp tables. */
    realmrun_diplo_game_end_turn(&a, &g, NULL);
    realmrun_diplo_game_end_turn(&b, &g, NULL);
    CHECK(disp_tables_equal(&a, &b));

    /* re-running end_turn on an unchanged game is idempotent on the disp table. */
    realmrun_diplo_game_end_turn(&a, &g, NULL);
    CHECK(disp_tables_equal(&a, &b));

    /* NULL st and NULL game are no-ops (no crash). */
    realmrun_diplo_game_end_turn(NULL, &g, NULL);
    realmrun_diplo_game_end_turn(&a, NULL, NULL);
}

int main(void)
{
    test_snapshot_counts();
    test_snapshot_edges();
    test_attack_from_peace();
    test_attack_from_allied();
    test_attack_already_at_war_noop();
    test_attack_guards();
    test_end_turn_matches_manual();
    test_end_turn_deterministic();
    TEST_EXIT();
}
