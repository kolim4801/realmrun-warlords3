/* SPDX-License-Identifier: GPL-3.0-or-later */
/* T-M4-04 army-stack tests. Synthetic in-test data only (no game bytes).
 * Covers the fixed pool, per-unit move points + the slowest-member pace rule,
 * merge, split and the unit/pool caps. */
#include "test_util.h"

#include <string.h>

#include "../src/core/stack.h"
#include "../src/core/movement.h" /* REALMRUN_MOVE_LAND */

static realmrun_unit unit(uint16_t mp)
{
    realmrun_unit u = { mp, mp, 0, 0, 0, 0, 0, 0 };
    return u;
}

static void test_spawn_and_units(void)
{
    realmrun_stack_pool pool;
    realmrun_stack_pool_init(&pool);

    int a = realmrun_stack_spawn(&pool, 1, 3, 4, REALMRUN_MOVE_LAND);
    CHECK(a >= 0);
    realmrun_stack *s = realmrun_stack_at(&pool, a);
    CHECK(s != NULL);
    CHECK(s->side == 1 && s->x == 3 && s->y == 4);
    CHECK(s->count == 0);
    CHECK(realmrun_stack_move_points(s) == 0); /* empty = 0 */

    CHECK(realmrun_stack_add_unit(s, unit(12)) == REALMRUN_OK);
    CHECK(realmrun_stack_add_unit(s, unit(8)) == REALMRUN_OK);
    CHECK(realmrun_stack_add_unit(s, unit(20)) == REALMRUN_OK);
    CHECK(s->count == 3);
    /* Stack pace = MIN of members. */
    CHECK(realmrun_stack_move_points(s) == 8);

    /* Spend reduces every unit, clamped at 0; slowest hits 0 first. */
    realmrun_stack_spend(s, 8);
    CHECK(s->units[0].move_points == 4);
    CHECK(s->units[1].move_points == 0);
    CHECK(s->units[2].move_points == 12);
    CHECK(realmrun_stack_move_points(s) == 0);

    /* Refresh restores per-unit maxima. */
    realmrun_stack_refresh(s);
    CHECK(realmrun_stack_move_points(s) == 8);

    realmrun_stack_set_pos(s, 9, 1);
    CHECK(s->x == 9 && s->y == 1);
}

static void test_unit_cap(void)
{
    realmrun_stack_pool pool;
    realmrun_stack_pool_init(&pool);
    int a = realmrun_stack_spawn(&pool, 0, 0, 0, REALMRUN_MOVE_LAND);
    realmrun_stack *s = realmrun_stack_at(&pool, a);
    for (int i = 0; i < REALMRUN_STACK_MAX_UNITS; i++)
        CHECK(realmrun_stack_add_unit(s, unit(5)) == REALMRUN_OK);
    CHECK(s->count == REALMRUN_STACK_MAX_UNITS);
    CHECK(realmrun_stack_add_unit(s, unit(5)) == REALMRUN_E_OVERRUN); /* 9th refused */
    CHECK(s->count == REALMRUN_STACK_MAX_UNITS);
}

static void test_merge(void)
{
    realmrun_stack_pool pool;
    realmrun_stack_pool_init(&pool);
    int a = realmrun_stack_spawn(&pool, 2, 5, 5, REALMRUN_MOVE_LAND);
    int b = realmrun_stack_spawn(&pool, 2, 5, 5, REALMRUN_MOVE_LAND);
    realmrun_stack *sa = realmrun_stack_at(&pool, a);
    realmrun_stack *sb = realmrun_stack_at(&pool, b);
    realmrun_stack_add_unit(sa, unit(10));
    realmrun_stack_add_unit(sa, unit(4));
    realmrun_stack_add_unit(sb, unit(7));

    CHECK(realmrun_stack_merge(&pool, a, b) == REALMRUN_OK);
    CHECK(realmrun_stack_at(&pool, a)->count == 3);
    CHECK(realmrun_stack_at(&pool, b) == NULL);       /* src freed */
    CHECK(realmrun_stack_move_points(realmrun_stack_at(&pool, a)) == 4);

    /* Mismatched side / tile / self-merge rejected, nothing moves. */
    int c = realmrun_stack_spawn(&pool, 3, 5, 5, REALMRUN_MOVE_LAND); /* other side */
    int e = realmrun_stack_spawn(&pool, 2, 6, 5, REALMRUN_MOVE_LAND); /* other tile */
    realmrun_stack_add_unit(realmrun_stack_at(&pool, c), unit(1));
    realmrun_stack_add_unit(realmrun_stack_at(&pool, e), unit(1));
    CHECK(realmrun_stack_merge(&pool, a, c) == REALMRUN_E_INVALID);
    CHECK(realmrun_stack_merge(&pool, a, e) == REALMRUN_E_INVALID);
    CHECK(realmrun_stack_merge(&pool, a, a) == REALMRUN_E_INVALID);

    int f = realmrun_stack_spawn(&pool, 2, 5, 5, REALMRUN_MOVE_FLYING);
    realmrun_stack *sf = realmrun_stack_at(&pool, f);
    CHECK(realmrun_stack_add_unit(sf, unit(9)) == REALMRUN_OK);
    unsigned char before_a[sizeof(*sa)], before_f[sizeof(*sf)];
    memcpy(before_a, sa, sizeof(before_a));
    memcpy(before_f, sf, sizeof(before_f));
    CHECK(realmrun_stack_merge(&pool, a, f) == REALMRUN_E_INVALID);
    CHECK(memcmp(before_a, sa, sizeof(before_a)) == 0);
    CHECK(memcmp(before_f, sf, sizeof(before_f)) == 0);

    int healthy_idx = realmrun_stack_spawn(&pool, 2, 5, 5, REALMRUN_MOVE_LAND);
    int afflicted_idx = realmrun_stack_spawn(&pool, 2, 5, 5, REALMRUN_MOVE_LAND);
    realmrun_stack *healthy = realmrun_stack_at(&pool, healthy_idx);
    realmrun_stack *afflicted = realmrun_stack_at(&pool, afflicted_idx);
    CHECK(realmrun_stack_add_unit(healthy, unit(4)) == REALMRUN_OK);
    CHECK(realmrun_stack_add_unit(afflicted, unit(4)) == REALMRUN_OK);
    afflicted->ench_mask = REALMRUN_ENCH_CURSE | REALMRUN_ENCH_SLOW;
    CHECK(realmrun_stack_merge(&pool, healthy_idx, afflicted_idx) == REALMRUN_OK);
    CHECK((healthy->ench_mask & (REALMRUN_ENCH_CURSE | REALMRUN_ENCH_SLOW)) ==
          (REALMRUN_ENCH_CURSE | REALMRUN_ENCH_SLOW));
    CHECK(healthy->units[0].move_points == 2u);

    int hst_idx = realmrun_stack_spawn(&pool, 2, 5, 5, REALMRUN_MOVE_LAND);
    int pln_idx = realmrun_stack_spawn(&pool, 2, 5, 5, REALMRUN_MOVE_LAND);
    realmrun_stack *hst = realmrun_stack_at(&pool, hst_idx);
    realmrun_stack *pln = realmrun_stack_at(&pool, pln_idx);
    CHECK(realmrun_stack_add_unit(hst, unit(10)) == REALMRUN_OK);
    CHECK(realmrun_stack_add_unit(pln, unit(10)) == REALMRUN_OK);
    hst->ench_mask = REALMRUN_ENCH_HASTE;
    hst->units[0].move_points = 14u;
    CHECK(realmrun_stack_merge(&pool, hst_idx, pln_idx) == REALMRUN_OK);
    CHECK((hst->ench_mask & REALMRUN_ENCH_HASTE) == 0u);
    CHECK(hst->units[0].move_points == 10u);
    realmrun_stack_free(&pool, hst_idx);

    int pen_a_idx = realmrun_stack_spawn(&pool, 2, 5, 5, REALMRUN_MOVE_LAND);
    int pen_b_idx = realmrun_stack_spawn(&pool, 2, 5, 5, REALMRUN_MOVE_LAND);
    realmrun_stack *pen_a = realmrun_stack_at(&pool, pen_a_idx);
    realmrun_stack *pen_b = realmrun_stack_at(&pool, pen_b_idx);
    CHECK(realmrun_stack_add_unit(pen_a, unit(4)) == REALMRUN_OK);
    CHECK(realmrun_stack_add_unit(pen_b, unit(4)) == REALMRUN_OK);
    pen_a->ench_mask = realmrun_ench_set_move_penalty(0u, 3u);
    pen_b->ench_mask = realmrun_ench_set_move_penalty(0u, 4u);
    CHECK(realmrun_stack_merge(&pool, pen_a_idx, pen_b_idx) == REALMRUN_OK);
    CHECK(realmrun_ench_move_penalty(pen_a->ench_mask) == 4u);
    realmrun_stack_free(&pool, pen_a_idx);

    /* Overflow: combined count > cap -> nothing moves. */
    int big1 = realmrun_stack_spawn(&pool, 4, 1, 1, REALMRUN_MOVE_LAND);
    int big2 = realmrun_stack_spawn(&pool, 4, 1, 1, REALMRUN_MOVE_LAND);
    for (int i = 0; i < 5; i++) realmrun_stack_add_unit(realmrun_stack_at(&pool, big1), unit(2));
    for (int i = 0; i < 5; i++) realmrun_stack_add_unit(realmrun_stack_at(&pool, big2), unit(2));
    CHECK(realmrun_stack_merge(&pool, big1, big2) == REALMRUN_E_OVERRUN);
    CHECK(realmrun_stack_at(&pool, big1)->count == 5);
    CHECK(realmrun_stack_at(&pool, big2)->count == 5); /* untouched */

    /* Embarked land stacks merge with embarked land stacks, innate naval merges
     * with innate naval, and mixing embarked land with innate naval is rejected. */
    int emb1 = realmrun_stack_spawn(&pool, 5, 2, 2, REALMRUN_MOVE_LAND);
    int emb2 = realmrun_stack_spawn(&pool, 5, 2, 2, REALMRUN_MOVE_LAND);
    int ship1 = realmrun_stack_spawn(&pool, 5, 2, 2, REALMRUN_MOVE_NAVAL);
    int ship2 = realmrun_stack_spawn(&pool, 5, 2, 2, REALMRUN_MOVE_NAVAL);
    CHECK(realmrun_stack_add_unit_typed(realmrun_stack_at(&pool, emb1), unit(3),
                                        REALMRUN_MOVE_LAND, 0) == REALMRUN_OK);
    CHECK(realmrun_stack_add_unit_typed(realmrun_stack_at(&pool, emb2), unit(3),
                                        REALMRUN_MOVE_LAND, 0) == REALMRUN_OK);
    realmrun_stack_at(&pool, emb1)->move_type = REALMRUN_MOVE_NAVAL;
    realmrun_stack_at(&pool, emb2)->move_type = REALMRUN_MOVE_NAVAL;
    CHECK(realmrun_stack_add_unit_typed(realmrun_stack_at(&pool, ship1), unit(4),
                                        REALMRUN_MOVE_NAVAL, 0) == REALMRUN_OK);
    CHECK(realmrun_stack_add_unit_typed(realmrun_stack_at(&pool, ship2), unit(4),
                                        REALMRUN_MOVE_NAVAL, 0) == REALMRUN_OK);
    CHECK(realmrun_stack_merge(&pool, emb1, ship1) == REALMRUN_E_INVALID);
    CHECK(realmrun_stack_merge(&pool, ship1, emb1) == REALMRUN_E_INVALID);
    CHECK(realmrun_stack_merge(&pool, emb1, emb2) == REALMRUN_OK);
    CHECK(realmrun_stack_at(&pool, emb1)->count == 2 &&
          realmrun_stack_at(&pool, emb1)->unit_move_types[0] == REALMRUN_MOVE_LAND &&
          realmrun_stack_at(&pool, emb1)->unit_move_types[1] == REALMRUN_MOVE_LAND);
    CHECK(realmrun_stack_merge(&pool, ship1, ship2) == REALMRUN_OK);
    CHECK(realmrun_stack_at(&pool, ship1)->count == 2 &&
          realmrun_stack_at(&pool, ship1)->unit_move_types[0] == REALMRUN_MOVE_NAVAL &&
          realmrun_stack_at(&pool, ship1)->unit_move_types[1] == REALMRUN_MOVE_NAVAL);

    int haste_idx = realmrun_stack_spawn(&pool, 2, 5, 5, REALMRUN_MOVE_LAND);
    int slow_idx = realmrun_stack_spawn(&pool, 2, 5, 5, REALMRUN_MOVE_LAND);
    realmrun_stack *haste = realmrun_stack_at(&pool, haste_idx);
    realmrun_stack *slow = realmrun_stack_at(&pool, slow_idx);
    haste->ench_mask = REALMRUN_ENCH_HASTE;
    slow->ench_mask = REALMRUN_ENCH_SLOW;
    CHECK(realmrun_stack_add_unit(haste, unit(10)) == REALMRUN_OK);
    CHECK(realmrun_stack_add_unit(slow, unit(10)) == REALMRUN_OK);
    CHECK(realmrun_stack_add_unit_typed(haste, unit(10),
                                        REALMRUN_MOVE_LAND, 0) == REALMRUN_OK);
    CHECK(realmrun_stack_add_unit_typed(slow, unit(10),
                                        REALMRUN_MOVE_LAND, 0) == REALMRUN_OK);
    CHECK(haste->units[1].move_points == 14u);
    CHECK(slow->units[1].move_points == 5u);

    int empty_src = realmrun_stack_spawn(&pool, 2, 5, 5, REALMRUN_MOVE_LAND);
    haste->ench_mask = REALMRUN_ENCH_HASTE | REALMRUN_ENCH_SHIELD;
    CHECK(realmrun_stack_merge(&pool, haste_idx, empty_src) == REALMRUN_OK);
    CHECK(realmrun_stack_at(&pool, empty_src) == NULL);
    CHECK(haste->ench_mask == (REALMRUN_ENCH_HASTE | REALMRUN_ENCH_SHIELD));
    CHECK(haste->count == 2);
    CHECK(haste->units[0].move_points == 14u);
    CHECK(haste->units[1].move_points == 14u);

    int empty_dst = realmrun_stack_spawn(&pool, 2, 5, 5, REALMRUN_MOVE_LAND);
    int summoned_idx = realmrun_stack_spawn(&pool, 2, 5, 5, REALMRUN_MOVE_LAND);
    realmrun_stack *dst = realmrun_stack_at(&pool, empty_dst);
    realmrun_stack *summoned = realmrun_stack_at(&pool, summoned_idx);
    summoned->ench_mask = REALMRUN_ENCH_HASTE;
    summoned->summoned = 1;
    CHECK(realmrun_stack_add_unit_typed(summoned, unit(10),
                                        REALMRUN_MOVE_LAND, 1) == REALMRUN_OK);
    CHECK(realmrun_stack_merge(&pool, empty_dst, summoned_idx) == REALMRUN_OK);
    CHECK(realmrun_stack_at(&pool, summoned_idx) == NULL);
    CHECK(dst->count == 1);
    CHECK(dst->units[0].move_max == 10u);
    CHECK(dst->units[0].move_points == 14u);
    CHECK(dst->unit_move_types[0] == REALMRUN_MOVE_LAND);
    CHECK(dst->ench_mask == REALMRUN_ENCH_HASTE);
    CHECK(dst->summoned == 1);

    realmrun_unit spent = unit(6);
    spent.move_points = 3u;
    CHECK(realmrun_stack_add_unit_typed(dst, spent,
                                        REALMRUN_MOVE_LAND, 0) == REALMRUN_OK);
    CHECK(dst->units[1].move_points == 7u);

    int plain_idx = realmrun_stack_spawn(&pool, 2, 5, 5, REALMRUN_MOVE_LAND);
    CHECK(realmrun_stack_add_unit(realmrun_stack_at(&pool, plain_idx),
                                  unit(6)) == REALMRUN_OK);
    CHECK(realmrun_stack_merge(&pool, empty_dst, plain_idx) == REALMRUN_OK);
    CHECK((dst->ench_mask & REALMRUN_ENCH_HASTE) == 0u);
    CHECK(dst->units[1].move_points == 3u);

    {
        int bonus_haste = realmrun_stack_spawn(&pool, 2, 6, 6, REALMRUN_MOVE_LAND);
        int bonus_plain = realmrun_stack_spawn(&pool, 2, 6, 6, REALMRUN_MOVE_LAND);
        realmrun_stack *bh = realmrun_stack_at(&pool, bonus_haste);
        bh->ench_mask = REALMRUN_ENCH_HASTE;
        realmrun_unit bu = unit(6);
        bu.move_points = 12u;
        CHECK(realmrun_stack_add_unit_typed(bh, bu, REALMRUN_MOVE_LAND, 0) == REALMRUN_OK);
        /* Restore the banked campaign bonus after the insertion cap. */
        bh->units[0].move_points = 12u;
        CHECK(realmrun_stack_add_unit(realmrun_stack_at(&pool, bonus_plain),
                                      unit(6)) == REALMRUN_OK);
        CHECK(realmrun_stack_merge(&pool, bonus_haste, bonus_plain) == REALMRUN_OK);
        CHECK((bh->ench_mask & REALMRUN_ENCH_HASTE) == 0u && bh->units[0].move_points == 8u);
        realmrun_stack_free(&pool, bonus_haste);
    }

    int ov_idx = realmrun_stack_spawn(&pool, 2, 6, 6, REALMRUN_MOVE_LAND);
    int sl_idx = realmrun_stack_spawn(&pool, 2, 6, 6, REALMRUN_MOVE_LAND);
    realmrun_stack *ov = realmrun_stack_at(&pool, ov_idx);
    realmrun_stack *sl = realmrun_stack_at(&pool, sl_idx);
    sl->ench_mask = REALMRUN_ENCH_SLOW;
    CHECK(realmrun_stack_add_unit(ov, unit(10)) == REALMRUN_OK);
    ov->units[0].move_points = 14u;
    CHECK(realmrun_stack_add_unit(sl, unit(10)) == REALMRUN_OK);
    CHECK(realmrun_stack_merge(&pool, ov_idx, sl_idx) == REALMRUN_OK);
    CHECK(ov->units[0].move_points == 7u);
    realmrun_stack_free(&pool, ov_idx);

    int d_same_idx = realmrun_stack_spawn(&pool, 2, 6, 6, REALMRUN_MOVE_LAND);
    int s_same_idx = realmrun_stack_spawn(&pool, 2, 6, 6, REALMRUN_MOVE_LAND);
    realmrun_stack *d_same = realmrun_stack_at(&pool, d_same_idx);
    realmrun_stack *s_same = realmrun_stack_at(&pool, s_same_idx);
    d_same->ench_mask = REALMRUN_ENCH_SLOW;
    s_same->ench_mask = REALMRUN_ENCH_SLOW;
    CHECK(realmrun_stack_add_unit(d_same, unit(10)) == REALMRUN_OK);
    CHECK(realmrun_stack_add_unit(s_same, unit(10)) == REALMRUN_OK);
    d_same->units[0].move_points = 7u; /* 14 MP with the campaign bonus, halved by Slow. */
    CHECK(realmrun_stack_merge(&pool, d_same_idx, s_same_idx) == REALMRUN_OK);
    CHECK(d_same->units[0].move_points == 7u);
    realmrun_stack_free(&pool, d_same_idx);

    {
        const uint16_t move_max[] = {8u, 11u, 10u, 10u};
        const uint16_t move_points[] = {5u, 5u, 5u, 6u};
        const uint16_t expected_mp[] = {4u, 5u, 4u, 5u};
        for (size_t i = 0; i < sizeof(move_max) / sizeof(move_max[0]); i++) {
            int slow_idx = realmrun_stack_spawn(&pool, 2, 6, 6, REALMRUN_MOVE_LAND);
            int penalty_idx = realmrun_stack_spawn(&pool, 2, 6, 6, REALMRUN_MOVE_LAND);
            realmrun_stack *slow = realmrun_stack_at(&pool, slow_idx);
            realmrun_stack *penalty = realmrun_stack_at(&pool, penalty_idx);
            slow->ench_mask = REALMRUN_ENCH_SLOW;
            penalty->ench_mask = realmrun_ench_set_move_penalty(0u, 1u);
            CHECK(realmrun_stack_add_unit(slow, unit(move_max[i])) == REALMRUN_OK);
            slow->units[0].move_points = move_points[i]; /* 6 MP implies at least 12 before Slow. */
            CHECK(realmrun_stack_add_unit(penalty, unit(6)) == REALMRUN_OK);
            CHECK(realmrun_stack_merge(&pool, slow_idx, penalty_idx) == REALMRUN_OK);
            CHECK(slow->units[0].move_points == expected_mp[i]);
            realmrun_stack_free(&pool, slow_idx);
        }
    }

    /* Empty-destination merge: source HASTE survives and destination CURSE | SLOW apply, halving MP 14 -> 7. */
    int ed_idx = realmrun_stack_spawn(&pool, 2, 6, 6, REALMRUN_MOVE_LAND);
    int hs_idx = realmrun_stack_spawn(&pool, 2, 6, 6, REALMRUN_MOVE_LAND);
    realmrun_stack *ed = realmrun_stack_at(&pool, ed_idx);
    realmrun_stack *hs = realmrun_stack_at(&pool, hs_idx);
    ed->ench_mask = REALMRUN_ENCH_CURSE | REALMRUN_ENCH_SLOW;
    hs->ench_mask = REALMRUN_ENCH_HASTE;
    CHECK(realmrun_stack_add_unit(hs, unit(10)) == REALMRUN_OK);
    CHECK(hs->units[0].move_points == 14u);
    CHECK(realmrun_stack_merge(&pool, ed_idx, hs_idx) == REALMRUN_OK);
    CHECK(ed->ench_mask == (REALMRUN_ENCH_CURSE | REALMRUN_ENCH_SLOW | REALMRUN_ENCH_HASTE));
    CHECK(ed->units[0].move_points == 7u);
    realmrun_stack_free(&pool, ed_idx);

    int ld_idx = realmrun_stack_spawn(&pool, 2, 6, 6, REALMRUN_MOVE_LAND);
    int es_idx = realmrun_stack_spawn(&pool, 2, 6, 6, REALMRUN_MOVE_LAND);
    realmrun_stack *ld = realmrun_stack_at(&pool, ld_idx);
    realmrun_stack *es = realmrun_stack_at(&pool, es_idx);
    CHECK(realmrun_stack_add_unit(ld, unit(10)) == REALMRUN_OK);
    CHECK(ld->units[0].move_points == 10u);
    es->ench_mask = realmrun_ench_set_move_penalty(REALMRUN_ENCH_CURSE, 3u);
    CHECK(realmrun_stack_merge(&pool, ld_idx, es_idx) == REALMRUN_OK);
    CHECK((ld->ench_mask & REALMRUN_ENCH_CURSE) != 0u);
    CHECK(realmrun_ench_move_penalty(ld->ench_mask) == 3u);
    CHECK(ld->units[0].move_points == 7u);
    realmrun_stack_free(&pool, ld_idx);

    for (unsigned penalty = 0u; penalty <= 2u; penalty += 2u) {
        for (int empty_dst = 0; empty_dst <= 1; empty_dst++) {
            int populated_idx = realmrun_stack_spawn(&pool, 2, 6, 6, REALMRUN_MOVE_LAND);
            int empty_idx = realmrun_stack_spawn(&pool, 2, 6, 6, REALMRUN_MOVE_LAND);
            realmrun_stack *populated = realmrun_stack_at(&pool, populated_idx);
            realmrun_stack *empty = realmrun_stack_at(&pool, empty_idx);
            populated->ench_mask = realmrun_ench_set_move_penalty(0u, 5u);
            empty->ench_mask = realmrun_ench_set_move_penalty(REALMRUN_ENCH_CURSE, penalty);
            CHECK(realmrun_stack_add_unit(populated, unit(10)) == REALMRUN_OK);
            int dst = empty_dst ? empty_idx : populated_idx;
            int src = empty_dst ? populated_idx : empty_idx;
            CHECK(realmrun_stack_merge(&pool, dst, src) == REALMRUN_OK);
            CHECK(realmrun_ench_move_penalty(realmrun_stack_at(&pool, dst)->ench_mask) == 5u);
            realmrun_stack_free(&pool, dst);
        }
    }
}

static void test_split(void)
{
    realmrun_stack_pool pool;
    realmrun_stack_pool_init(&pool);
    int a = realmrun_stack_spawn(&pool, 1, 8, 8, REALMRUN_MOVE_NAVAL);
    realmrun_stack *s = realmrun_stack_at(&pool, a);
    for (int i = 0; i < 4; i++) realmrun_stack_add_unit(s, unit((uint16_t)(i + 1)));

    int b = realmrun_stack_split(&pool, a, 1); /* peel the last unit (mp 4) */
    CHECK(b >= 0 && b != a);
    CHECK(realmrun_stack_at(&pool, a)->count == 3);
    CHECK(realmrun_stack_at(&pool, b)->count == 1);
    CHECK(realmrun_stack_at(&pool, b)->side == 1);
    CHECK(realmrun_stack_at(&pool, b)->x == 8 && realmrun_stack_at(&pool, b)->y == 8);
    CHECK(realmrun_stack_at(&pool, b)->move_type == REALMRUN_MOVE_NAVAL);
    CHECK(realmrun_stack_at(&pool, b)->units[0].move_points == 4);

    /* Degenerate splits refused (must leave both non-empty). */
    CHECK(realmrun_stack_split(&pool, a, 0) == -1);
    CHECK(realmrun_stack_split(&pool, a, 3) == -1);
    CHECK(realmrun_stack_split(&pool, a, 99) == -1);

    int land = realmrun_stack_spawn(&pool, 1, 8, 8, REALMRUN_MOVE_LAND);
    int flyer = realmrun_stack_spawn(&pool, 1, 8, 8, REALMRUN_MOVE_FLYING);
    realmrun_stack *enchanted = realmrun_stack_at(&pool, land);
    CHECK(realmrun_stack_add_unit(enchanted, unit(4)) == REALMRUN_OK);
    enchanted->ench_mask = REALMRUN_ENCH_FLY;
    enchanted->move_type = REALMRUN_MOVE_FLYING;
    CHECK(realmrun_stack_add_unit(enchanted, unit(5)) == REALMRUN_OK);
    CHECK(realmrun_stack_add_unit(realmrun_stack_at(&pool, flyer), unit(4)) == REALMRUN_OK);
    CHECK(realmrun_stack_at(&pool, flyer)->ench_mask == 0u);
    CHECK(realmrun_stack_merge(&pool, land, flyer) == REALMRUN_E_INVALID);
    CHECK(enchanted->count == 2);
    CHECK(realmrun_stack_at(&pool, flyer)->count == 1);
    realmrun_stack_at(&pool, flyer)->ench_mask = REALMRUN_ENCH_FLY;
    CHECK(realmrun_stack_merge(&pool, land, flyer) == REALMRUN_OK);
    CHECK((enchanted->ench_mask & REALMRUN_ENCH_FLY) != 0);
    CHECK(realmrun_stack_at(&pool, land)->move_type == REALMRUN_MOVE_FLYING);
    enchanted->ench_mask &= ~REALMRUN_ENCH_FLY;
    int split = realmrun_stack_split(&pool, land, 1);
    CHECK(split >= 0);
    CHECK(realmrun_stack_at(&pool, split)->move_type == REALMRUN_MOVE_FLYING);
    CHECK(realmrun_stack_at(&pool, land)->move_type == REALMRUN_MOVE_LAND);
    int added = realmrun_stack_split(&pool, land, 1);
    CHECK(added >= 0);
    CHECK(realmrun_stack_at(&pool, added)->units[0].move_points == 5);
    CHECK(realmrun_stack_at(&pool, added)->move_type == REALMRUN_MOVE_LAND);

    int other_flyer = realmrun_stack_spawn(&pool, 1, 8, 8, REALMRUN_MOVE_FLYING);
    realmrun_stack *split_flyer = realmrun_stack_at(&pool, split);
    CHECK(realmrun_stack_add_unit(realmrun_stack_at(&pool, other_flyer), unit(4)) ==
          REALMRUN_OK);
    split_flyer->ench_mask = REALMRUN_ENCH_FLY;
    CHECK(realmrun_stack_merge(&pool, split, other_flyer) == REALMRUN_OK);
    CHECK((split_flyer->ench_mask & REALMRUN_ENCH_FLY) == 0u);
    CHECK(split_flyer->move_type == REALMRUN_MOVE_FLYING);

    int mixed = realmrun_stack_spawn(&pool, 1, 8, 8, REALMRUN_MOVE_LAND);
    CHECK(mixed >= 0);
    s = realmrun_stack_at(&pool, mixed);
    CHECK(realmrun_stack_add_unit_marked(s, unit(4), 0) == REALMRUN_OK);
    s->ench_mask = REALMRUN_ENCH_FLY;
    s->move_type = REALMRUN_MOVE_FLYING;
    CHECK(s->unit_move_types[0] == REALMRUN_MOVE_LAND);
    CHECK(realmrun_stack_add_unit_marked(s, unit(5), 0) == REALMRUN_OK);
    CHECK(s->unit_move_types[1] == REALMRUN_MOVE_LAND);
    CHECK(realmrun_stack_add_unit_typed(s, unit(6), REALMRUN_MOVE_FLYING, 0) == REALMRUN_OK);
    CHECK(s->unit_move_types[2] == REALMRUN_MOVE_FLYING);
    CHECK(realmrun_stack_add_unit_typed(s, unit(6), REALMRUN_MOVE_TYPE_COUNT, 0) ==
          REALMRUN_E_INVALID);
    s->ench_mask = 0;
    int innate = realmrun_stack_split(&pool, mixed, 1);
    CHECK(innate >= 0);
    realmrun_stack *innate_flyer = realmrun_stack_at(&pool, innate);
    CHECK(innate_flyer->unit_move_types[0] == REALMRUN_MOVE_FLYING);
    CHECK(innate_flyer->move_type == REALMRUN_MOVE_FLYING);
    innate_flyer->ench_mask = REALMRUN_ENCH_FLY;
    CHECK(realmrun_stack_add_unit_marked(innate_flyer, unit(7), 0) == REALMRUN_OK);
    CHECK(innate_flyer->unit_move_types[1] == REALMRUN_MOVE_FLYING);
    innate_flyer->ench_mask = 0;
    int marked = realmrun_stack_split(&pool, innate, 1);
    CHECK(marked >= 0);
    CHECK(realmrun_stack_at(&pool, marked)->move_type == REALMRUN_MOVE_FLYING);
    CHECK(innate_flyer->move_type == REALMRUN_MOVE_FLYING);
    CHECK(realmrun_stack_add_unit_typed(innate_flyer, unit(4),
                                        REALMRUN_MOVE_LAND, 0) == REALMRUN_OK);
    CHECK(innate_flyer->count == 2 &&
          innate_flyer->move_type == REALMRUN_MOVE_LAND &&
          innate_flyer->unit_move_types[0] == REALMRUN_MOVE_FLYING &&
          innate_flyer->unit_move_types[1] == REALMRUN_MOVE_LAND);

    int fly_first = realmrun_stack_spawn(&pool, 1, 8, 8, REALMRUN_MOVE_LAND);
    realmrun_stack *ff = realmrun_stack_at(&pool, fly_first);
    CHECK(ff != NULL);
    CHECK(realmrun_stack_add_unit_typed(ff, unit(6), REALMRUN_MOVE_FLYING, 0) == REALMRUN_OK);
    CHECK(ff->move_type == REALMRUN_MOVE_FLYING);
    CHECK(realmrun_stack_add_unit_typed(ff, unit(4), REALMRUN_MOVE_LAND, 0) == REALMRUN_OK);
    CHECK(ff->count == 2 && ff->move_type == REALMRUN_MOVE_LAND &&
          ff->unit_move_types[0] == REALMRUN_MOVE_FLYING &&
          ff->unit_move_types[1] == REALMRUN_MOVE_LAND);

    int empty_flyer = realmrun_stack_spawn(&pool, 1, 8, 7, REALMRUN_MOVE_FLYING);
    CHECK(empty_flyer >= 0);
    realmrun_stack *ef = realmrun_stack_at(&pool, empty_flyer);
    CHECK(ef->count == 0);
    ef->ench_mask = REALMRUN_ENCH_FLY;
    CHECK(realmrun_stack_add_unit_marked(ef, unit(4), 0) == REALMRUN_OK);
    CHECK(ef->unit_move_types[0] == REALMRUN_MOVE_FLYING);

    realmrun_stack *naval = realmrun_stack_at(&pool, a);
    CHECK(realmrun_stack_add_unit_typed(naval, unit(6), REALMRUN_MOVE_LAND, 0) ==
          REALMRUN_E_INVALID);
    CHECK(realmrun_stack_add_unit_typed(naval, unit(6), REALMRUN_MOVE_FLYING, 0) ==
          REALMRUN_E_INVALID);
    CHECK(realmrun_stack_add_unit_typed(realmrun_stack_at(&pool, added), unit(6),
                                        REALMRUN_MOVE_NAVAL, 0) == REALMRUN_E_INVALID);
    int emb_mix = realmrun_stack_spawn(&pool, 1, 9, 9, REALMRUN_MOVE_LAND);
    realmrun_stack *em = realmrun_stack_at(&pool, emb_mix);
    CHECK(realmrun_stack_add_unit_typed(em, unit(6), REALMRUN_MOVE_LAND, 0) == REALMRUN_OK);
    em->move_type = REALMRUN_MOVE_NAVAL;
    CHECK(realmrun_stack_add_unit_typed(em, unit(7), REALMRUN_MOVE_NAVAL, 0) ==
          REALMRUN_E_INVALID);
    CHECK(realmrun_stack_add_unit_typed(em, unit(7), REALMRUN_MOVE_LAND, 0) ==
          REALMRUN_OK);
    CHECK(em->count == 2 && em->move_type == REALMRUN_MOVE_NAVAL &&
          em->unit_move_types[1] == REALMRUN_MOVE_LAND);
    CHECK(realmrun_stack_add_unit_marked(em, unit(8), 0) == REALMRUN_OK);
    CHECK(em->count == 3 && em->move_type == REALMRUN_MOVE_NAVAL &&
          em->unit_move_types[2] == REALMRUN_MOVE_LAND);

    int emb_flyers = realmrun_stack_spawn(&pool, 1, 9, 10, REALMRUN_MOVE_FLYING);
    realmrun_stack *efly = realmrun_stack_at(&pool, emb_flyers);
    CHECK(realmrun_stack_add_unit_typed(efly, unit(6), REALMRUN_MOVE_FLYING, 0) == REALMRUN_OK);
    efly->move_type = REALMRUN_MOVE_NAVAL;
    CHECK(realmrun_stack_add_unit_marked(efly, unit(8), 0) == REALMRUN_OK);
    int passenger = realmrun_stack_split(&pool, emb_flyers, 1);
    realmrun_stack *tail = realmrun_stack_at(&pool, passenger);
    CHECK(efly->move_type == REALMRUN_MOVE_NAVAL && tail && tail->move_type == REALMRUN_MOVE_NAVAL);
    CHECK(tail && tail->unit_move_types_valid == 1u &&
          tail->unit_move_types[0] == REALMRUN_MOVE_FLYING);

    int h_bonus = realmrun_stack_spawn(&pool, 1, 9, 11, REALMRUN_MOVE_LAND);
    realmrun_stack *hb = realmrun_stack_at(&pool, h_bonus);
    hb->ench_mask = REALMRUN_ENCH_HASTE;
    realmrun_unit side_bonus_u = unit(6);
    side_bonus_u.move_points = 8u;
    CHECK(realmrun_stack_add_unit_typed(hb, side_bonus_u, REALMRUN_MOVE_LAND, 0) == REALMRUN_OK);
    CHECK(hb->units[0].move_points == 12u);
}

static void test_explicit_turn_allowance(void)
{
    realmrun_stack slow = {.move_type = REALMRUN_MOVE_LAND, .ench_mask = REALMRUN_ENCH_SLOW};
    realmrun_unit spent = unit(4);
    spent.move_points = 3u;
    CHECK(realmrun_stack_add_unit_with_allowance(&slow, spent, REALMRUN_MOVE_LAND, 0, 8u) ==
          REALMRUN_OK);
    CHECK(slow.units[0].move_points == 0u);
    CHECK(slow.units[0].move_max == 4u);
}

static void test_implicit_unit_move_types(void)
{
    realmrun_stack_pool pool;
    realmrun_stack_pool_init(&pool);
    pool.stacks[0] = (realmrun_stack){.used = 1, .count = 2, .move_type = REALMRUN_MOVE_FLYING};
    int split = realmrun_stack_split(&pool, 0, 1);
    CHECK(split >= 0);
    realmrun_stack *tail = realmrun_stack_at(&pool, split);
    CHECK(tail && tail->move_type == REALMRUN_MOVE_FLYING &&
          tail->unit_move_types[0] == REALMRUN_MOVE_FLYING &&
          tail->unit_move_types_valid == 1u);
    CHECK(pool.stacks[0].move_type == REALMRUN_MOVE_FLYING &&
          pool.stacks[0].unit_move_types[0] == REALMRUN_MOVE_FLYING &&
          pool.stacks[0].unit_move_types_valid == 1u);

    int idx = 2;
    realmrun_stack *unknown = &pool.stacks[idx];
    *unknown = (realmrun_stack){.used = 1, .count = 2, .move_type = REALMRUN_MOVE_NAVAL};
    pool.stacks[3] = (realmrun_stack){.used = 1, .count = 1, .move_type = REALMRUN_MOVE_NAVAL,
                                      .unit_move_types_valid = 1u}; /* Explicit land passenger. */
    CHECK(realmrun_stack_add_unit_typed(unknown, unit(4), REALMRUN_MOVE_LAND, 0) ==
          REALMRUN_E_INVALID);
    CHECK(unknown->unit_move_types_valid == 0u);
    CHECK(realmrun_stack_merge(&pool, idx, 3) == REALMRUN_E_INVALID);
    CHECK(unknown->count == 2 && unknown->unit_move_types_valid == 0u);
    CHECK(pool.stacks[3].used && pool.stacks[3].unit_move_types_valid == 1u);
    split = realmrun_stack_split(&pool, idx, 1);
    CHECK(split >= 0);
    tail = realmrun_stack_at(&pool, split);
    CHECK(tail && tail->count == 1 && tail->move_type == REALMRUN_MOVE_NAVAL &&
          tail->unit_move_types_valid == 0u);
    CHECK(unknown->count == 1 && unknown->move_type == REALMRUN_MOVE_NAVAL &&
          unknown->unit_move_types_valid == 0u);

    realmrun_stack hero = {.count = 1, .move_type = REALMRUN_MOVE_NAVAL,
                           .units = {{.kind = REALMRUN_STACK_HERO_KIND_BASE}}};
    CHECK(realmrun_stack_add_unit_typed(&hero, unit(4), REALMRUN_MOVE_LAND, 0) == REALMRUN_OK);
    CHECK(realmrun_stack_add_unit_typed(&hero, unit(4), REALMRUN_MOVE_NAVAL, 0) ==
          REALMRUN_E_INVALID);
}

static void test_spent_zero_cap(void)
{
    realmrun_stack_pool pool;
    realmrun_stack_pool_init(&pool);
    int dst = realmrun_stack_spawn(&pool, 1, 0, 0, REALMRUN_MOVE_LAND);
    int src = realmrun_stack_spawn(&pool, 1, 0, 0, REALMRUN_MOVE_LAND);
    CHECK(dst >= 0 && src >= 0);
    if (dst < 0 || src < 0) return;
    realmrun_stack *d = realmrun_stack_at(&pool, dst);
    realmrun_stack *s = realmrun_stack_at(&pool, src);
    s->spent_zero_cap = 1u;
    CHECK(realmrun_stack_add_unit_marked(s, unit(4), 0) == REALMRUN_OK);
    CHECK(s->spent_zero_cap == 0u);
    CHECK(realmrun_stack_add_unit(s, unit(4)) == REALMRUN_OK);
    s->spent_zero_cap = 2u;

    CHECK(realmrun_stack_merge(&pool, dst, src) == REALMRUN_OK);
    CHECK(d->count == 2 && d->spent_zero_cap == 2u);
    CHECK(!s->used && s->spent_zero_cap == 0u);

    src = realmrun_stack_spawn(&pool, 1, 0, 0, REALMRUN_MOVE_LAND);
    CHECK(src >= 0);
    if (src < 0) return;
    s = realmrun_stack_at(&pool, src);
    CHECK(s->spent_zero_cap == 0u);
    CHECK(realmrun_stack_add_unit(s, unit(4)) == REALMRUN_OK);
    CHECK(realmrun_stack_add_unit(s, unit(4)) == REALMRUN_OK);
    s->spent_zero_cap = 1u;
    CHECK(realmrun_stack_merge(&pool, dst, src) == REALMRUN_OK);
    CHECK(d->count == 4 && d->spent_zero_cap == 6u);

    int split = realmrun_stack_split(&pool, dst, 2);
    CHECK(split >= 0);
    realmrun_stack *tail = realmrun_stack_at(&pool, split);
    CHECK(d->count == 2 && d->spent_zero_cap == 2u);
    CHECK(tail && tail->count == 2 && tail->spent_zero_cap == 1u);
    realmrun_stack_refresh(d);
    CHECK(d->spent_zero_cap == 0u);

    realmrun_stack zero_cap = {.move_type = REALMRUN_MOVE_LAND, .spent_zero_cap = 1u};
    realmrun_unit fresh = unit(4);
    fresh.move_points = 0u;
    CHECK(realmrun_stack_add_unit_with_allowance(&zero_cap, fresh, REALMRUN_MOVE_LAND,
                                                 0, 0u) == REALMRUN_OK);
    CHECK(zero_cap.units[0].move_points == 0u);
    CHECK(zero_cap.spent_zero_cap == 0u);

    int hasted = realmrun_stack_spawn(&pool, 1, 0, 0, REALMRUN_MOVE_LAND);
    int unhasted = realmrun_stack_spawn(&pool, 1, 0, 0, REALMRUN_MOVE_LAND);
    CHECK(hasted >= 0 && unhasted >= 0);
    if (hasted < 0 || unhasted < 0) return;
    realmrun_stack *h = realmrun_stack_at(&pool, hasted);
    realmrun_stack *plain = realmrun_stack_at(&pool, unhasted);
    h->ench_mask = realmrun_ench_set_haste(0u, 4u);
    uint16_t old_cap = realmrun_ench_apply_move(0u, h->ench_mask);
    CHECK(old_cap > 1u);
    CHECK(realmrun_stack_add_unit(h, unit(0)) == REALMRUN_OK);
    CHECK(realmrun_stack_add_unit(h, unit(0)) == REALMRUN_OK);
    h->units[0].move_points = 1u;
    h->units[1].move_points = old_cap;

    /* An empty destination inherits the source's Haste. */
    CHECK(realmrun_stack_add_unit(plain, unit(0)) == REALMRUN_OK);
    CHECK(realmrun_stack_merge(&pool, unhasted, hasted) == REALMRUN_OK);
    CHECK(plain->count == 3);
    CHECK(realmrun_ench_apply_move(0u, plain->ench_mask) == 0u);
    CHECK(plain->units[1].move_points == 0u && plain->units[2].move_points == 0u);
    CHECK(plain->spent_zero_cap == (1u << 1));

    realmrun_stack slowed = {.move_type = REALMRUN_MOVE_LAND};
    slowed.ench_mask = realmrun_ench_set_move_penalty(0u, 4u);
    CHECK(realmrun_ench_apply_move(4u, slowed.ench_mask) == 1u);
    realmrun_unit incoming = unit(4);
    incoming.move_points = 2u;
    CHECK(realmrun_stack_add_unit_with_allowance(&slowed, incoming, REALMRUN_MOVE_LAND,
                                                 0, 4u) == REALMRUN_OK);
    CHECK(slowed.units[0].move_points == 0u && slowed.spent_zero_cap == 0u);
    incoming.move_points = 0u;
    CHECK(realmrun_stack_add_unit_with_allowance(&slowed, incoming, REALMRUN_MOVE_LAND,
                                                 0, 4u) == REALMRUN_OK);
    CHECK(slowed.units[1].move_points == 0u && slowed.spent_zero_cap == 0u);
    incoming.move_points = 4u;
    CHECK(realmrun_stack_add_unit_with_allowance(&slowed, incoming, REALMRUN_MOVE_LAND,
                                                 0, 4u) == REALMRUN_OK);
    CHECK(slowed.units[2].move_points == 1u && slowed.spent_zero_cap == 0u);

    realmrun_stack with_bonus = {.move_type = REALMRUN_MOVE_LAND};
    CHECK(realmrun_stack_add_unit(&with_bonus, unit(0)) == REALMRUN_OK);
    with_bonus.units[0].move_points = 2u;
    realmrun_stack without_bonus = with_bonus;
    realmrun_stack_spend_with_bonus(&with_bonus, 2u, 4);
    CHECK(with_bonus.units[0].move_points == 0u);
    CHECK(with_bonus.spent_zero_cap == 0u);
    realmrun_stack_spend_with_bonus(&without_bonus, 2u, 0);
    CHECK(without_bonus.units[0].move_points == 0u);
    CHECK(without_bonus.spent_zero_cap == 1u);
}

static void test_pool_full(void)
{
    static realmrun_stack_pool pool; /* static: large, avoid a big stack frame */
    realmrun_stack_pool_init(&pool);
    for (int i = 0; i < REALMRUN_STACK_POOL; i++)
        CHECK(realmrun_stack_spawn(&pool, 0, 0, 0, REALMRUN_MOVE_LAND) == i);
    CHECK(realmrun_stack_spawn(&pool, 0, 0, 0, REALMRUN_MOVE_LAND) == -1); /* full */
    realmrun_stack_free(&pool, 7);
    CHECK(realmrun_stack_spawn(&pool, 0, 0, 0, REALMRUN_MOVE_LAND) == 7); /* reuse */
}

int main(void)
{
    test_spawn_and_units();
    test_unit_cap();
    test_merge();
    test_split();
    test_explicit_turn_allowance();
    test_implicit_unit_move_types();
    test_spent_zero_cap();
    test_pool_full();
    TEST_EXIT();
}
