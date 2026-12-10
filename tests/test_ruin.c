/* SPDX-License-Identifier: GPL-3.0-or-later */
/* T-M5-03a ruin/quest outcome-resolver tests. Synthetic in-test data only (no
 * game bytes). Covers: the weighted outcome table, reward magnitudes rolled
 * from the real [SEARCHING] dice keys (normal vs A-grade), determinism per
 * seed, outcome-distribution sanity, the [QUESTS] switch + quest-XP readers,
 * and the invalid-argument / degenerate-table edges. */
#include "test_util.h"

#include <string.h>

#include "../src/core/ruin.h"
#include "../src/core/rul.h"
#include "../src/core/rules.h"

static void load_rules(const char *text, realmrun_rules *out)
{
    realmrun_rul_doc doc;
    int line = -1;
    realmrun_err e = realmrun_rul_parse(text, strlen(text), &doc, &line);
    CHECK(e == REALMRUN_OK);
    CHECK(realmrun_rules_load(&doc, out) == REALMRUN_OK);
    realmrun_rul_free(&doc);
}

/* A table that forces a single outcome kind (weight 1 on that kind only). */
static realmrun_ruin_table only(realmrun_ruin_outcome_kind kind)
{
    realmrun_ruin_table t = {{0}};
    t.weight[kind] = 1;
    return t;
}

static void test_neutral_table(void)
{
    realmrun_ruin_table t = realmrun_ruin_table_neutral();
    long sum = 0;
    for (int i = 0; i < REALMRUN_RUIN_KIND_COUNT; i++) {
        CHECK(t.weight[i] >= 0);
        sum += t.weight[i];
    }
    CHECK(sum > 0);
}

static void test_invalid(void)
{
    realmrun_rng rng;
    realmrun_rng_seed(&rng, 1);
    realmrun_ruin_result out;
    realmrun_ruin_table t = realmrun_ruin_table_neutral();

    CHECK(realmrun_ruin_resolve(&t, REALMRUN_RUIN_NORMAL, NULL, NULL, &out) ==
          REALMRUN_E_INVALID); /* NULL rng */
    CHECK(realmrun_ruin_resolve(&t, REALMRUN_RUIN_NORMAL, NULL, &rng, NULL) ==
          REALMRUN_E_INVALID); /* NULL out */

    realmrun_ruin_table zero = {{0}};
    CHECK(realmrun_ruin_resolve(&zero, REALMRUN_RUIN_NORMAL, NULL, &rng, &out) ==
          REALMRUN_E_INVALID); /* weights sum 0 */

    realmrun_ruin_table neg = realmrun_ruin_table_neutral();
    neg.weight[REALMRUN_RUIN_GOLD] = -1;
    CHECK(realmrun_ruin_resolve(&neg, REALMRUN_RUIN_NORMAL, NULL, &rng, &out) ==
          REALMRUN_E_INVALID); /* negative weight */

    /* NULL table falls back to the neutral table (valid). */
    CHECK(realmrun_ruin_resolve(NULL, REALMRUN_RUIN_NORMAL, NULL, &rng, &out) == REALMRUN_OK);
}

static void test_determinism(void)
{
    static const char *rul =
        "[SEARCHING]\n"
        "RuinGoldNormal = 2d6+3\n"
        "RuinAlliesNormal = 1d3+0\n";
    realmrun_rules rules;
    load_rules(rul, &rules);
    realmrun_ruin_table t = realmrun_ruin_table_neutral();

    for (uint64_t seed = 0; seed < 50; seed++) {
        realmrun_rng r1, r2;
        realmrun_rng_seed(&r1, seed);
        realmrun_rng_seed(&r2, seed);
        realmrun_ruin_result o1, o2;
        CHECK(realmrun_ruin_resolve(&t, REALMRUN_RUIN_NORMAL, &rules, &r1, &o1) == REALMRUN_OK);
        CHECK(realmrun_ruin_resolve(&t, REALMRUN_RUIN_NORMAL, &rules, &r2, &o2) == REALMRUN_OK);
        CHECK(o1.kind == o2.kind && o1.amount == o2.amount);
    }
}

static void test_magnitudes_and_grade(void)
{
    /* Normal gold = always 10 (1d1+9); A-grade = always 110 (1d1+109). */
    static const char *rul =
        "[SEARCHING]\n"
        "RuinGoldNormal = 1d1+9\n"
        "RuinGoldAGrade = 1d1+109\n"
        "RuinManaNormal = 2d6+3\n";
    realmrun_rules rules;
    load_rules(rul, &rules);
    realmrun_ruin_table gold = only(REALMRUN_RUIN_GOLD);

    for (uint64_t seed = 0; seed < 20; seed++) {
        realmrun_rng rng;
        realmrun_rng_seed(&rng, seed);
        realmrun_ruin_result o;
        CHECK(realmrun_ruin_resolve(&gold, REALMRUN_RUIN_NORMAL, &rules, &rng, &o) == REALMRUN_OK);
        CHECK(o.kind == REALMRUN_RUIN_GOLD);
        CHECK(o.amount == 10); /* normal grade dice */

        realmrun_rng_seed(&rng, seed);
        CHECK(realmrun_ruin_resolve(&gold, REALMRUN_RUIN_AGRADE, &rules, &rng, &o) == REALMRUN_OK);
        CHECK(o.amount == 110); /* A-grade dice */
    }

    /* Mana within its 2d6+3 = [5,15] band. */
    realmrun_ruin_table mana = only(REALMRUN_RUIN_MANA);
    for (uint64_t seed = 0; seed < 100; seed++) {
        realmrun_rng rng;
        realmrun_rng_seed(&rng, seed + 1000);
        realmrun_ruin_result o;
        CHECK(realmrun_ruin_resolve(&mana, REALMRUN_RUIN_NORMAL, &rules, &rng, &o) == REALMRUN_OK);
        CHECK(o.kind == REALMRUN_RUIN_MANA);
        CHECK(o.amount >= 5 && o.amount <= 15);
    }

    /* A reward kind with no rules (or a MISSING key) yields amount 0, not a
     * guessed value. */
    realmrun_ruin_table ally = only(REALMRUN_RUIN_ALLY);
    realmrun_rng rng;
    realmrun_rng_seed(&rng, 7);
    realmrun_ruin_result o;
    CHECK(realmrun_ruin_resolve(&ally, REALMRUN_RUIN_NORMAL, NULL, &rng, &o) == REALMRUN_OK);
    CHECK(o.kind == REALMRUN_RUIN_ALLY && o.amount == 0);
}

static void test_distribution(void)
{
    realmrun_ruin_table t = realmrun_ruin_table_neutral();
    /* Neutral weights: NOTHING 10, GOLD 40, MANA 15, ALLY 20, ITEM 10, DEATH 5. */
    realmrun_rng rng;
    realmrun_rng_seed(&rng, 424242);
    int counts[REALMRUN_RUIN_KIND_COUNT] = {0};
    const int N = 20000;
    for (int i = 0; i < N; i++) {
        realmrun_ruin_result o;
        CHECK(realmrun_ruin_resolve(&t, REALMRUN_RUIN_NORMAL, NULL, &rng, &o) == REALMRUN_OK);
        CHECK(o.kind >= 0 && o.kind < REALMRUN_RUIN_KIND_COUNT);
        counts[o.kind]++;
    }
    /* Every weighted kind appears; ordering by weight holds (gold dominant,
     * death rarest). Loose bounds - sanity, not an exact distribution test. */
    for (int i = 0; i < REALMRUN_RUIN_KIND_COUNT; i++) CHECK(counts[i] > 0);
    CHECK(counts[REALMRUN_RUIN_GOLD] > counts[REALMRUN_RUIN_ALLY]);
    CHECK(counts[REALMRUN_RUIN_ALLY] > counts[REALMRUN_RUIN_DEATH]);
    CHECK(counts[REALMRUN_RUIN_GOLD] > counts[REALMRUN_RUIN_DEATH]);
}

static void test_quests(void)
{
    static const char *rul =
        "[HEROES]\n"
        "XPForEasyQuest = 5\n"
        "XPForAverageQuest = 12\n"
        "XPForHardQuest = 25\n"
        "[QUESTS]\n"
        "EasyQuests = On\n"
        "AverageQuests = On\n"
        "HardQuests = Off\n";
    realmrun_rules rules;
    load_rules(rul, &rules);

    CHECK(realmrun_quest_enabled(&rules, REALMRUN_QUEST_EASY) == 1);
    CHECK(realmrun_quest_enabled(&rules, REALMRUN_QUEST_AVERAGE) == 1);
    CHECK(realmrun_quest_enabled(&rules, REALMRUN_QUEST_HARD) == 0);
    CHECK(realmrun_quest_enabled(NULL, REALMRUN_QUEST_EASY) == 0);

    CHECK(realmrun_quest_xp(&rules, REALMRUN_QUEST_EASY) == 5);
    CHECK(realmrun_quest_xp(&rules, REALMRUN_QUEST_AVERAGE) == 12);
    CHECK(realmrun_quest_xp(&rules, REALMRUN_QUEST_HARD) == 25);
    CHECK(realmrun_quest_xp(NULL, REALMRUN_QUEST_HARD) == 0);
}

/* P1-RUIN-GRADES: the MEASURED [SEARCHING] success gate, the measured F-20
 * column reader ([ALLIES] HeroAllyNumbers) and the two-stage search resolver
 * (gate failure -> guardian DEATH; DEATH weight inert post-success; legacy
 * bit-identity without gate keys). */
static void test_search_gate(void)
{
    static const char *nogate =
        "[SEARCHING]\n"
        "RuinGoldNormal = 1d1+9\n";
    realmrun_rules nr;
    load_rules(nogate, &nr);
    CHECK(realmrun_ruin_success_chance(NULL, 1) == 100);
    CHECK(realmrun_ruin_success_chance(&nr, 1) == 100);
    CHECK(realmrun_ruin_ally_reward_col(NULL) == 0);
    CHECK(realmrun_ruin_ally_reward_col(&nr) == 0);

    /* Full measured gate: early 0% through turn 5, base 100% after. */
    static const char *gate =
        "[SEARCHING]\n"
        "EarlyBaseSuccessChance = 0\n"
        "EarlyBaseSuccessTurn = 5\n"
        "BaseSuccessChance = 100\n"
        "RuinGoldNormal = 1d1+9\n"
        "RuinGoldAGrade = 1d1+109\n"
        "RuinAlliesNormal = 1d1+9\n"
        "[ALLIES]\n"
        "HeroAllyNumbers = VeryHigh\n";
    realmrun_rules gr;
    load_rules(gate, &gr);
    CHECK(realmrun_ruin_success_chance(&gr, 1) == 0);
    CHECK(realmrun_ruin_success_chance(&gr, 5) == 0);   /* last early turn */
    CHECK(realmrun_ruin_success_chance(&gr, 6) == 100); /* base regime */
    CHECK(realmrun_ruin_ally_reward_col(&gr) == 4);     /* VeryHigh -> col 4 */

    /* Chance clamps to 0..100 (over-100 early key). */
    static const char *clamp =
        "[SEARCHING]\n"
        "EarlyBaseSuccessChance = 150\n"
        "EarlyBaseSuccessTurn = 2\n"
        "BaseSuccessChance = 100\n";
    realmrun_rules cr;
    load_rules(clamp, &cr);
    CHECK(realmrun_ruin_success_chance(&cr, 1) == 100);

    realmrun_ruin_table gold = only(REALMRUN_RUIN_GOLD);
    realmrun_ruin_table dead = only(REALMRUN_RUIN_DEATH);
    realmrun_ruin_result o;
    realmrun_rng rng;

    /* Early window: the measured gate fails -> guardian DEATH, amount 0. */
    realmrun_rng_seed(&rng, 3);
    CHECK(realmrun_ruin_resolve_search(&gold, REALMRUN_RUIN_NORMAL, &gr, NULL,
                                       3, 1, &rng, &o) == REALMRUN_OK);
    CHECK(o.kind == REALMRUN_RUIN_DEATH && o.amount == 0);

    /* Base regime: gate passes (chance 100, no rng draw) -> gold 10; the
     * DEATH weight is inert even when it dominates the table. */
    realmrun_ruin_table mostly_death = gold;
    mostly_death.weight[REALMRUN_RUIN_DEATH] = 99;
    realmrun_rng_seed(&rng, 3);
    CHECK(realmrun_ruin_resolve_search(&mostly_death, REALMRUN_RUIN_NORMAL,
                                       &gr, NULL, 6, 1, &rng, &o) ==
          REALMRUN_OK);
    CHECK(o.kind == REALMRUN_RUIN_GOLD && o.amount == 10);

    /* A gated success needs a positive non-DEATH weight. */
    realmrun_rng_seed(&rng, 3);
    CHECK(realmrun_ruin_resolve_search(&dead, REALMRUN_RUIN_NORMAL, &gr, NULL,
                                       6, 1, &rng, &o) == REALMRUN_E_INVALID);

    /* Invalid reward tables must be rejected before a 50% gate draws RNG. */
    cr.searching.earlybasesuccesschance.v.integer = 50;
    realmrun_ruin_table negative = gold;
    negative.weight[REALMRUN_RUIN_DEATH] = -1;
    const realmrun_ruin_table empty = {0};
    const realmrun_ruin_table *invalid[] = { &negative, &empty, &dead };
    CHECK(realmrun_ruin_success_chance(&cr, 1) == 50);
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++) {
        realmrun_rng_seed(&rng, 3);
        const realmrun_rng before = rng;
        CHECK(realmrun_ruin_resolve_search(invalid[i], REALMRUN_RUIN_NORMAL,
                                           &cr, NULL, 1, 1, &rng, &o) ==
              REALMRUN_E_INVALID);
        CHECK(memcmp(rng.s, before.s, sizeof(rng.s)) == 0);
    }

    /* The grade flows through the search resolver (A-grade dice). */
    realmrun_rng_seed(&rng, 3);
    CHECK(realmrun_ruin_resolve_search(&gold, REALMRUN_RUIN_AGRADE, &gr, NULL,
                                       6, 1, &rng, &o) == REALMRUN_OK);
    CHECK(o.kind == REALMRUN_RUIN_GOLD && o.amount == 110);

    /* F-20 ally budget with the MEASURED column: HeroAllyNumbers=VeryHigh ->
     * col 4 (W3CP row 0 = 2,3,4,5,6), RuinAllies 1d1+9 = 10 clamped to 6. */
    realmrun_codepatch f20;
    realmrun_codepatch_defaults(&f20);
    f20.group[REALMRUN_CODEPATCH_G_PRODUCTION_TIME] = 1;
    realmrun_ruin_table ally = only(REALMRUN_RUIN_ALLY);
    realmrun_rng_seed(&rng, 3);
    CHECK(realmrun_ruin_resolve_search(&ally, REALMRUN_RUIN_NORMAL, &gr, &f20,
                                       6, 1, &rng, &o) == REALMRUN_OK);
    CHECK(o.kind == REALMRUN_RUIN_ALLY && o.amount == 6);

    /* Without gate keys the search resolver stays bit-identical to
     * realmrun_ruin_resolve_cfg at (0, measured col, cost) per seed. */
    for (uint64_t seed = 0; seed < 25; seed++) {
        realmrun_rng r1, r2;
        realmrun_rng_seed(&r1, seed);
        realmrun_rng_seed(&r2, seed);
        realmrun_ruin_result a, b;
        realmrun_ruin_table t = realmrun_ruin_table_neutral();
        CHECK(realmrun_ruin_resolve_search(&t, REALMRUN_RUIN_NORMAL, &nr, &f20,
                                           2, 1, &r1, &a) == REALMRUN_OK);
        CHECK(realmrun_ruin_resolve_cfg(&t, REALMRUN_RUIN_NORMAL, &nr, &f20, 0,
                                        realmrun_ruin_ally_reward_col(&nr), 1,
                                        &r2, &b) == REALMRUN_OK);
        CHECK(a.kind == b.kind && a.amount == b.amount);
    }
}

int main(void)
{
    test_neutral_table();
    test_invalid();
    test_determinism();
    test_magnitudes_and_grade();
    test_distribution();
    test_quests();
    test_search_gate();
    TEST_EXIT();
}
