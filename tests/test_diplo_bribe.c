/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "test_util.h"

#include <string.h>

#include "../src/core/codepatch.h"
#include "../src/core/diplo_bribe.h"
#include "../src/core/diplo_game.h"
#include "../src/core/diplomacy.h"
#include "../src/core/game.h"

/* W3CP audit item 5 (BACKLOG 12-wire3a): the player bribery ACTION layer
 * (src/core/diplo_bribe). Pure C11, no SDL, no game data: synthetic
 * realmrun_game + realmrun_diplo_state fixtures built by hand (the layer reads
 * only side_count, per-side active/treasury and the stack pool via the
 * diplo_game snapshot).
 *
 * Asserts: the amount ladder; the OK path (treasury debit, diplomacy.bribe[][]
 * accumulation, full-table recompute EQUAL to a manual record_bribe +
 * snapshot + update_all reference -- for the F-01/F-02 patch AND for cfg NULL,
 * which is the vanilla/patch-off byte-identity guarantee); the F-01 immediate
 * -floor(gp/50) ire drop and the F-02 -1-per-1000gp permanent-bias fold; the
 * pure preview; and every ERR_* guard leaving state and treasury untouched. */

/* ---- fixtures ------------------------------------------------------------ */

static void build_game(realmrun_game *g)
{
    memset(g, 0, sizeof(*g));
    g->side_count = 4;
    for (int s = 0; s < REALMRUN_GAME_MAX_SIDES; s++) {
        g->sides[s].active = (s == 1 || s == 2) ? 1 : 0; /* side 3: inactive */
        g->sides[s].treasury = 0;
    }
    g->sides[1].treasury = 2000;
    g->sides[2].treasury = 100;
    g->sides[3].treasury = 0;
    realmrun_stack_pool_init(&g->stacks);
}

static void build_state(realmrun_diplo_state *st)
{
    realmrun_diplo_init(st, 4);
}

/* ---- ladder --------------------------------------------------------------- */

static void test_amount_ladder(void)
{
    int count = 0;
    const int32_t *a = realmrun_diplo_bribe_amounts(&count);
    CHECK(a != NULL);
    CHECK(count == 6);
    for (int i = 0; i < count; i++) {
        CHECK(a[i] > 0);
        if (i > 0)
            CHECK(a[i] > a[i - 1]); /* strictly ascending */
    }
    CHECK(a[0] == 50);
    /* NULL out_count is tolerated. */
    CHECK(realmrun_diplo_bribe_amounts(NULL) != NULL);
}

/* ---- OK path: equivalence with the public core entries ------------------- */

/* Reference: what the vanilla turn path (record + snapshot + update_all)
 * produces for the same bribe. The ACTION layer must equal it EXACTLY, both
 * with the W3CP gate on and with cfg NULL (vanilla / patch-off). */
static void reference_bribe(realmrun_diplo_state *st, const realmrun_game *g,
                            const realmrun_codepatch *cfg,
                            int briber, int target, int32_t amount)
{
    realmrun_diplo_snapshot snap;
    realmrun_diplo_record_bribe(st, briber, target, (long)amount);
    realmrun_diplo_game_snapshot(g, &snap);
    realmrun_diplo_update_all(st, &snap, cfg);
}

static void check_equiv(const realmrun_codepatch *cfg)
{
    realmrun_game g_act, g_ref;
    realmrun_diplo_state st_act, st_ref;

    build_game(&g_act);
    build_game(&g_ref);
    build_state(&st_act);
    build_state(&st_ref);

    CHECK(realmrun_diplo_bribe_apply(&st_act, &g_act, cfg, 1, 2, 500) ==
          REALMRUN_DIPLO_BRIBE_OK);
    reference_bribe(&st_ref, &g_ref, cfg, 1, 2, 500);

    CHECK(g_act.sides[1].treasury == 1500); /* 2000 - 500 debited */
    CHECK(g_act.sides[2].treasury == 600); /* 100 + 500 credited to target */
    CHECK(g_ref.sides[1].treasury == 2000); /* reference pays nothing */
    CHECK(st_act.bribe[1][2] == st_ref.bribe[1][2]);
    CHECK(st_act.bribe[1][2] == 500);
    for (int s = 0; s < 4; s++) {
        for (int m = 0; m < 4; m++) {
            CHECK(st_act.disp[s][m] == st_ref.disp[s][m]);
            CHECK(st_act.relation[s][m] == st_ref.relation[s][m]);
        }
    }
}

static void test_apply_equivalence_vanilla(void)
{
    /* cfg NULL == vanilla / patch-off: the action layer adds NO own maths, it
     * must byte-equal the plain core path (golden-save safety). */
    check_equiv(NULL);
}

static void test_apply_equivalence_w3cp(void)
{
    realmrun_codepatch cfg;
    realmrun_codepatch_defaults(&cfg);
    check_equiv(&cfg);
}

/* ---- F-01 / F-02 semantics ---------------------------------------------- */

static void test_f01_immediate_ire_drop(void)
{
    realmrun_game g;
    realmrun_diplo_state st;
    realmrun_codepatch cfg;
    realmrun_diplo_snapshot snap;

    build_game(&g);
    build_state(&st);
    realmrun_codepatch_defaults(&cfg);

    /* Seed d(2 -> 1) = 10 via target's permanent bias toward the briber. */
    realmrun_diplo_set_bias(&st, 2, 1, 10);
    realmrun_diplo_game_snapshot(&g, &snap);
    realmrun_diplo_update_all(&st, &snap, &cfg);
    CHECK(realmrun_diplo_disposition(&st, 2, 1) == 10);

    /* 500 gp with F-01 -> immediate -floor(500/50) = -10 -> ire 0. */
    CHECK(realmrun_diplo_bribe_apply(&st, &g, &cfg, 1, 2, 500) ==
          REALMRUN_DIPLO_BRIBE_OK);
    CHECK(realmrun_diplo_disposition(&st, 2, 1) == 0);
    CHECK(g.sides[1].treasury == 1500);
}

static void test_f02_permanent_bias_fold(void)
{
    realmrun_game g;
    realmrun_diplo_state st;
    realmrun_codepatch cfg;

    build_game(&g);
    build_state(&st);
    realmrun_codepatch_defaults(&cfg);

    /* Cumulative 1000 gp folds -1 into target's permanent bias (F-02 core). */
    CHECK(realmrun_diplo_bribe_apply(&st, &g, &cfg, 1, 2, 600) ==
          REALMRUN_DIPLO_BRIBE_OK);
    CHECK(realmrun_diplo_perm_bias(&st, 2, 1) == 0); /* 600 < 1000: no step */
    CHECK(realmrun_diplo_bribe_apply(&st, &g, &cfg, 1, 2, 400) ==
          REALMRUN_DIPLO_BRIBE_OK); /* cumulative 1000 */
    CHECK(realmrun_diplo_perm_bias(&st, 2, 1) == -1);
    CHECK(realmrun_diplo_bias_steps(&st, 2, 1) == 1);
    CHECK(st.bribe[1][2] == 1000);
    CHECK(g.sides[1].treasury == 1000); /* 2000 - 600 - 400 */
}

static void test_vanilla_direction_bug_untouched(void)
{
    /* Vanilla (cfg NULL): the update keeps the ORIGINAL direction bug -- the
     * immediate -floor(gp/50) lands on the BRIBER's OWN ire toward the target
     * (update reads bribe[observer][subject]), while the target's ire toward
     * the briber stays put. This documents that the action layer reproduces
     * vanilla exactly instead of "fixing" it. */
    realmrun_game g;
    realmrun_diplo_state st;
    realmrun_diplo_snapshot snap;

    build_game(&g);
    build_state(&st);
    /* Seed d(1 -> 2) = 25: the VANILLA bias term reads bias[m][s] = bias[2][1]. */
    realmrun_diplo_set_bias(&st, 2, 1, 25);
    realmrun_diplo_game_snapshot(&g, &snap);
    realmrun_diplo_update_all(&st, &snap, NULL);
    CHECK(realmrun_diplo_disposition(&st, 1, 2) == 25);

    CHECK(realmrun_diplo_bribe_apply(&st, &g, NULL, 1, 2, 500) ==
          REALMRUN_DIPLO_BRIBE_OK);
    CHECK(realmrun_diplo_disposition(&st, 1, 2) == 15); /* wrong side, -10 */
    CHECK(realmrun_diplo_disposition(&st, 2, 1) == 0);
}

/* ---- preview -------------------------------------------------------------- */

static void test_preview_pure_and_exact(void)
{
    realmrun_game g;
    realmrun_diplo_state st;
    realmrun_codepatch cfg;
    int ire = -1, after = -1;

    build_game(&g);
    build_state(&st);
    realmrun_codepatch_defaults(&cfg);
    realmrun_diplo_set_bias(&st, 2, 1, 25);
    {
        realmrun_diplo_snapshot snap;
        realmrun_diplo_game_snapshot(&g, &snap);
        realmrun_diplo_update_all(&st, &snap, &cfg);
    }

    realmrun_diplo_bribe_preview(&st, &g, &cfg, 1, 2, 500, &ire, &after);
    CHECK(ire == 25);
    CHECK(after == 15); /* 25 - floor(500/50) */

    ire = after = -1;
    realmrun_diplo_bribe_preview(&st, NULL, &cfg, 1, 2, 500, &ire, &after);
    CHECK(ire == 25 && after == 15);

    ire = after = -1;
    realmrun_diplo_bribe_preview(&st, &g, &cfg, 1, 2, 500, &ire, NULL);
    CHECK(ire == 25);
    realmrun_diplo_bribe_preview(&st, &g, &cfg, 1, 2, 500, NULL, &after);
    CHECK(after == 15);

    /* Pure: state, counters and treasury untouched by the preview. */
    CHECK(st.bribe[1][2] == 0);
    CHECK(realmrun_diplo_perm_bias(&st, 2, 1) == 25);
    CHECK(realmrun_diplo_disposition(&st, 2, 1) == 25);
    CHECK(g.sides[1].treasury == 2000);

    /* The real apply lands exactly on the previewed value. */
    CHECK(realmrun_diplo_bribe_apply(&st, &g, &cfg, 1, 2, 500) ==
          REALMRUN_DIPLO_BRIBE_OK);
    CHECK(realmrun_diplo_disposition(&st, 2, 1) == after);

    /* Invalid args leave the outputs 0. */
    ire = after = -1;
    realmrun_diplo_bribe_preview(&st, &g, &cfg, 1, 1, 500, &ire, &after);
    CHECK(ire == 0 && after == 0);
    ire = after = -1;
    realmrun_diplo_bribe_preview(NULL, &g, &cfg, 1, 2, 500, &ire, &after);
    CHECK(ire == 0 && after == 0);
    ire = after = -1;
    realmrun_diplo_bribe_preview(&st, &g, &cfg, 1, 2, 0, &ire, &after);
    CHECK(ire == 0 && after == 0);
}

/* ---- guards ---------------------------------------------------------------- */

static void test_apply_guards(void)
{
    realmrun_game g;
    realmrun_diplo_state st;
    realmrun_diplo_state before;

    build_game(&g);
    build_state(&st);
    before = st;

#define CHECK_REFUSED(call, expect)                                           \
    do {                                                                      \
        CHECK((call) == (expect));                                            \
        CHECK(g.sides[1].treasury == 2000);                                   \
        CHECK(g.sides[2].treasury == 100);                                    \
        CHECK(memcmp(&st, &before, sizeof(st)) == 0);                         \
    } while (0)

    CHECK_REFUSED(realmrun_diplo_bribe_apply(NULL, &g, NULL, 1, 2, 100),
                  REALMRUN_DIPLO_BRIBE_ERR_ARGS);
    CHECK_REFUSED(realmrun_diplo_bribe_apply(&st, NULL, NULL, 1, 2, 100),
                  REALMRUN_DIPLO_BRIBE_ERR_ARGS);
    CHECK_REFUSED(realmrun_diplo_bribe_apply(&st, &g, NULL, 0, 2, 100),
                  REALMRUN_DIPLO_BRIBE_ERR_ARGS); /* neutral briber */
    CHECK_REFUSED(realmrun_diplo_bribe_apply(&st, &g, NULL, 1, 0, 100),
                  REALMRUN_DIPLO_BRIBE_ERR_ARGS); /* neutral target */
    CHECK_REFUSED(realmrun_diplo_bribe_apply(&st, &g, NULL, 4, 2, 100),
                  REALMRUN_DIPLO_BRIBE_ERR_ARGS); /* >= side_count */
    CHECK_REFUSED(realmrun_diplo_bribe_apply(&st, &g, NULL, 1, 1, 100),
                  REALMRUN_DIPLO_BRIBE_ERR_ARGS); /* self */
    CHECK_REFUSED(realmrun_diplo_bribe_apply(&st, &g, NULL, 1, 3, 100),
                  REALMRUN_DIPLO_BRIBE_ERR_ARGS); /* side 3 inactive */
    CHECK_REFUSED(realmrun_diplo_bribe_apply(&st, &g, NULL, 1, 2, 0),
                  REALMRUN_DIPLO_BRIBE_ERR_AMOUNT);
    CHECK_REFUSED(realmrun_diplo_bribe_apply(&st, &g, NULL, 1, 2, -50),
                  REALMRUN_DIPLO_BRIBE_ERR_AMOUNT);
    CHECK_REFUSED(realmrun_diplo_bribe_apply(&st, &g, NULL, 2, 1, 150),
                  REALMRUN_DIPLO_BRIBE_ERR_GOLD); /* treasury 100 < 150 */
#undef CHECK_REFUSED

    /* The OK path still works after all the refusals. */
    CHECK(realmrun_diplo_bribe_apply(&st, &g, NULL, 2, 1, 100) ==
          REALMRUN_DIPLO_BRIBE_OK);
    CHECK(g.sides[2].treasury == 0);
    CHECK(st.bribe[2][1] == 100);
}

int main(void)
{
    test_amount_ladder();
    test_apply_equivalence_vanilla();
    test_apply_equivalence_w3cp();
    test_f01_immediate_ire_drop();
    test_f02_permanent_bias_fold();
    test_vanilla_direction_bug_untouched();
    test_preview_pure_and_exact();
    test_apply_guards();
    TEST_EXIT();
}
