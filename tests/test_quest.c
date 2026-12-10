/* SPDX-License-Identifier: GPL-3.0-or-later */
/* L1 tests for W3CP F-15 (quest-penalty), F-16 (quest-communism) and F-17
 * (quest reward dice), reimplemented from FORMATS §S-M5-W3CP on top of
 * quest.{c,h} + codepatch.{c,h} + rng.{c,h} (BACKLOG 12j). Each fix is tested
 * on / group-off / master-off / NULL cfg; codepatch_fixes=off (the master) and a
 * NULL cfg must give vanilla exactly. All fixtures synthetic — no gamedata, no
 * W3CP files, no original numbers (the F-17 dice are the spec row's stated
 * values; the cancel-penalty mapping and one-per-turn scope are documented
 * open-(?) choices). */
#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE
#include "test_util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../src/core/codepatch.h"
#include "../src/core/game.h"
#include "../src/core/hero.h"
#include "../src/core/quest.h"
#include "../src/core/records.h"
#include "../src/core/rng.h"
#include "../src/core/rules.h"
#include "../src/core/scenario.h"
#include "../src/core/session.h"

/* ------------------------------------------------------------------ */
/* cfg builders                                                        */
/* ------------------------------------------------------------------ */

/* Defaults (every W3CP group on except production-time): F-15/16/17 all active. */
static realmrun_codepatch cfg_on(void)
{
    realmrun_codepatch c;
    realmrun_codepatch_defaults(&c);
    return c;
}

/* Master off => every fix vanilla. */
static realmrun_codepatch cfg_master_off(void)
{
    realmrun_codepatch c = cfg_on();
    c.master = 0;
    return c;
}

/* Master on, one group off. */
static realmrun_codepatch cfg_group_off(realmrun_codepatch_group g)
{
    realmrun_codepatch c = cfg_on();
    c.group[g] = 0;
    return c;
}

/* ------------------------------------------------------------------ */
/* lifecycle + accessor edges                                          */
/* ------------------------------------------------------------------ */

static void test_init_and_edges(void)
{
    realmrun_quest_side s;
    realmrun_quest_side_init(&s);
    CHECK(s.block_until == 0);
    CHECK(s.last_take_turn == -1);
    for (int i = 0; i < REALMRUN_QUEST_SLOTS; i++)
        CHECK(!s.quests[i].active);

    CHECK(realmrun_quest_at(&s, -1) == NULL);
    CHECK(realmrun_quest_at(&s, REALMRUN_QUEST_SLOTS) == NULL);
    CHECK(realmrun_quest_at(&s, 0) == &s.quests[0]);
    CHECK(realmrun_quest_at_const(&s, 0) == &s.quests[0]);
    CHECK(realmrun_quest_at(NULL, 0) == NULL);

    /* NULL-side / bad-arg safety. */
    realmrun_quest_side_init(NULL); /* no crash */
    int slot = 7;
    CHECK(realmrun_quest_take(NULL, REALMRUN_QUEST_TYPE_GOLD, REALMRUN_QUEST_EASY,
                              0, 0, NULL, &slot) == REALMRUN_QUEST_TAKE_INVALID);
    CHECK(slot == -1);
    CHECK(realmrun_quest_take(&s, REALMRUN_QUEST_TYPE_GOLD, REALMRUN_QUEST_EASY,
                              -1, 0, NULL, NULL) == REALMRUN_QUEST_TAKE_INVALID);
    CHECK(realmrun_quest_cancel(&s, 0, 0, NULL) == REALMRUN_E_INVALID); /* empty */
    CHECK(realmrun_quest_fail(&s, 0) == REALMRUN_E_INVALID);            /* empty */
    CHECK(realmrun_quest_advance(&s, 0, 0, NULL) == REALMRUN_E_INVALID);/* empty */
    CHECK(realmrun_quest_hero_died(NULL, 0, NULL) == 0);
}

/* ------------------------------------------------------------------ */
/* basic take binds the quest + fills slots                            */
/* ------------------------------------------------------------------ */

static void test_take_basic(void)
{
    realmrun_quest_side s;
    realmrun_quest_side_init(&s);
    realmrun_codepatch on = cfg_on();

    int slot = -1;
    CHECK(realmrun_quest_take(&s, REALMRUN_QUEST_TYPE_HUNT, REALMRUN_QUEST_HARD,
                              3, 5, &on, &slot) == REALMRUN_QUEST_TAKE_OK);
    CHECK(slot == 0);
    const realmrun_quest *q = realmrun_quest_at_const(&s, 0);
    CHECK(q->active && q->type == REALMRUN_QUEST_TYPE_HUNT &&
          q->difficulty == REALMRUN_QUEST_HARD && q->hero == 3 &&
          q->taken_turn == 5 && q->progress == 0);
    CHECK(s.last_take_turn == 5);
}

static void test_take_full(void)
{
    /* Vanilla (no one-per-turn limit): fill every slot the same turn, then FULL. */
    realmrun_quest_side s;
    realmrun_quest_side_init(&s);
    for (int i = 0; i < REALMRUN_QUEST_SLOTS; i++)
        CHECK(realmrun_quest_take(&s, REALMRUN_QUEST_TYPE_GOLD, REALMRUN_QUEST_EASY,
                                  i, 1, NULL, NULL) == REALMRUN_QUEST_TAKE_OK);
    CHECK(realmrun_quest_take(&s, REALMRUN_QUEST_TYPE_GOLD, REALMRUN_QUEST_EASY,
                              0, 1, NULL, NULL) == REALMRUN_QUEST_TAKE_FULL);
}

/* ------------------------------------------------------------------ */
/* F-15 one-quest-per-turn (refusal message per FORMATS F-15)                    */
/* ------------------------------------------------------------------ */

static void test_f15_one_per_turn(void)
{
    realmrun_codepatch on = cfg_on();

    /* ON: one take per turn; a second take the same turn is refused; next turn OK. */
    realmrun_quest_side s;
    realmrun_quest_side_init(&s);
    CHECK(realmrun_quest_take(&s, REALMRUN_QUEST_TYPE_GOLD, REALMRUN_QUEST_EASY,
                              0, 10, &on, NULL) == REALMRUN_QUEST_TAKE_OK);
    CHECK(realmrun_quest_take(&s, REALMRUN_QUEST_TYPE_GOLD, REALMRUN_QUEST_EASY,
                              1, 10, &on, NULL) == REALMRUN_QUEST_TAKE_LIMIT);
    CHECK(realmrun_quest_take(&s, REALMRUN_QUEST_TYPE_GOLD, REALMRUN_QUEST_EASY,
                              1, 11, &on, NULL) == REALMRUN_QUEST_TAKE_OK);

    /* "completing is not limited": complete the turn-11 quest then still cannot
     * take again on turn 11 (the one take was used), but may next turn. */
    realmrun_rng rng;
    realmrun_rng_seed(&rng, 1);
    CHECK(realmrun_quest_complete(&s, 1, 1, &on, &rng, NULL) == REALMRUN_OK);
    CHECK(realmrun_quest_take(&s, REALMRUN_QUEST_TYPE_GOLD, REALMRUN_QUEST_EASY,
                              1, 11, &on, NULL) == REALMRUN_QUEST_TAKE_LIMIT);
    CHECK(realmrun_quest_take(&s, REALMRUN_QUEST_TYPE_GOLD, REALMRUN_QUEST_EASY,
                              1, 12, &on, NULL) == REALMRUN_QUEST_TAKE_OK);

    /* OFF (group off / master off / NULL): no one-per-turn limit — vanilla. */
    realmrun_codepatch variants[3];
    variants[0] = cfg_group_off(REALMRUN_CODEPATCH_G_QUEST_PENALTY);
    variants[1] = cfg_master_off();
    for (int v = 0; v < 2; v++) {
        realmrun_quest_side t;
        realmrun_quest_side_init(&t);
        CHECK(realmrun_quest_take(&t, REALMRUN_QUEST_TYPE_GOLD, REALMRUN_QUEST_EASY,
                                  0, 4, &variants[v], NULL) == REALMRUN_QUEST_TAKE_OK);
        CHECK(realmrun_quest_take(&t, REALMRUN_QUEST_TYPE_GOLD, REALMRUN_QUEST_EASY,
                                  1, 4, &variants[v], NULL) == REALMRUN_QUEST_TAKE_OK);
    }
    realmrun_quest_side t;
    realmrun_quest_side_init(&t);
    CHECK(realmrun_quest_take(&t, REALMRUN_QUEST_TYPE_GOLD, REALMRUN_QUEST_EASY,
                              0, 4, NULL, NULL) == REALMRUN_QUEST_TAKE_OK);
    CHECK(realmrun_quest_take(&t, REALMRUN_QUEST_TYPE_GOLD, REALMRUN_QUEST_EASY,
                              1, 4, NULL, NULL) == REALMRUN_QUEST_TAKE_OK);
}

/* ------------------------------------------------------------------ */
/* F-15 cancel penalty: vanilla 2/3/4 turns vs W3CP cancel-turn-only   */
/* ------------------------------------------------------------------ */

static void test_cancel_penalty_mapping(void)
{
    CHECK(realmrun_quest_cancel_penalty_turns(REALMRUN_QUEST_EASY) == 2);
    CHECK(realmrun_quest_cancel_penalty_turns(REALMRUN_QUEST_AVERAGE) == 3);
    CHECK(realmrun_quest_cancel_penalty_turns(REALMRUN_QUEST_HARD) == 4);
}

/* Cancel on turn T; take must be refused BLOCKED until the penalty expires. */
static void expect_block_window(const realmrun_codepatch *cfg,
                                realmrun_quest_difficulty diff, int cancel_turn,
                                int blocked_turns)
{
    realmrun_quest_side s;
    realmrun_quest_side_init(&s);

    /* Take on an earlier turn so the one-per-turn limit never masks the block. */
    int slot = -1;
    CHECK(realmrun_quest_take(&s, REALMRUN_QUEST_TYPE_GOLD, diff, 0,
                              cancel_turn - 1, cfg, &slot) == REALMRUN_QUEST_TAKE_OK);
    CHECK(realmrun_quest_cancel(&s, slot, cancel_turn, cfg) == REALMRUN_OK);
    CHECK(!s.quests[slot].active); /* slot freed */

    /* Turns [cancel_turn, cancel_turn+blocked_turns) are blocked; next is free. */
    for (int dt = 0; dt < blocked_turns; dt++)
        CHECK(realmrun_quest_take(&s, REALMRUN_QUEST_TYPE_GOLD, diff, 0,
                                  cancel_turn + dt, cfg, NULL) == REALMRUN_QUEST_TAKE_BLOCKED);
    CHECK(realmrun_quest_take(&s, REALMRUN_QUEST_TYPE_GOLD, diff, 0,
                              cancel_turn + blocked_turns, cfg, NULL) == REALMRUN_QUEST_TAKE_OK);
}

static void test_cancel_penalty_window(void)
{
    realmrun_codepatch on = cfg_on();
    realmrun_codepatch grp = cfg_group_off(REALMRUN_CODEPATCH_G_QUEST_PENALTY);
    realmrun_codepatch moff = cfg_master_off();

    /* F-15 ON: blocked only for the cancel turn (1 turn), any difficulty. */
    expect_block_window(&on, REALMRUN_QUEST_EASY, 10, 1);
    expect_block_window(&on, REALMRUN_QUEST_HARD, 10, 1);

    /* Vanilla (group off / master off / NULL): 2 / 3 / 4 turns by difficulty. */
    const realmrun_codepatch *vanilla[3] = {&grp, &moff, NULL};
    for (int v = 0; v < 3; v++) {
        expect_block_window(vanilla[v], REALMRUN_QUEST_EASY, 10, 2);
        expect_block_window(vanilla[v], REALMRUN_QUEST_AVERAGE, 10, 3);
        expect_block_window(vanilla[v], REALMRUN_QUEST_HARD, 10, 4);
    }
}

/* ------------------------------------------------------------------ */
/* F-16 quest-communism: ownership + hero death                        */
/* ------------------------------------------------------------------ */

static void test_f16_vanilla_ownership_and_death(void)
{
    /* Vanilla (F-16 off): only the owner may advance/complete; owner's death
     * fails the quest; a different hero's death does not. */
    const realmrun_codepatch grp = cfg_group_off(REALMRUN_CODEPATCH_G_QUEST_COMMUNISM);
    const realmrun_codepatch moff = cfg_master_off();
    const realmrun_codepatch *vanilla[3] = {&grp, &moff, NULL};

    for (int v = 0; v < 3; v++) {
        const realmrun_codepatch *cfg = vanilla[v];
        realmrun_quest_side s;
        realmrun_quest_side_init(&s);
        int slot = -1;
        CHECK(realmrun_quest_take(&s, REALMRUN_QUEST_TYPE_HUNT, REALMRUN_QUEST_HARD,
                                  2, 1, cfg, &slot) == REALMRUN_QUEST_TAKE_OK);

        /* Non-owner cannot advance. */
        CHECK(realmrun_quest_advance(&s, slot, 5, cfg) == REALMRUN_E_INVALID);
        /* Owner can; hero stays bound to the owner. */
        CHECK(realmrun_quest_advance(&s, slot, 2, cfg) == REALMRUN_OK);
        CHECK(s.quests[slot].hero == 2);

        /* A different hero's death does not touch it. */
        CHECK(realmrun_quest_hero_died(&s, 5, cfg) == 0);
        CHECK(s.quests[slot].active);
        /* The owner's death fails it. */
        CHECK(realmrun_quest_hero_died(&s, 2, cfg) == 1);
        CHECK(!s.quests[slot].active);
    }
}

static void test_f16_communism(void)
{
    /* F-16 ON: any hero advances/completes (quest rebinds to the active hero);
     * the bound hero's death does NOT fail the quest. */
    realmrun_codepatch on = cfg_on();
    realmrun_quest_side s;
    realmrun_quest_side_init(&s);
    int slot = -1;
    CHECK(realmrun_quest_take(&s, REALMRUN_QUEST_TYPE_HUNT, REALMRUN_QUEST_HARD,
                              2, 1, &on, &slot) == REALMRUN_QUEST_TAKE_OK);

    /* Another hero advances it and it rebinds to that active hero. */
    CHECK(realmrun_quest_advance(&s, slot, 7, &on) == REALMRUN_OK);
    CHECK(s.quests[slot].hero == 7);

    /* The original hero (2) "dies": no effect under communism. */
    CHECK(realmrun_quest_hero_died(&s, 2, &on) == 0);
    CHECK(s.quests[slot].active);
    /* Even the currently-bound hero (7) dying does not fail it. */
    CHECK(realmrun_quest_hero_died(&s, 7, &on) == 0);
    CHECK(s.quests[slot].active);

    /* And yet another hero can complete it. */
    realmrun_rng rng;
    realmrun_rng_seed(&rng, 1);
    realmrun_quest_reward r;
    CHECK(realmrun_quest_complete(&s, slot, 9, &on, &rng, &r) == REALMRUN_OK);
    CHECK(!s.quests[slot].active);
}

/* fail() drops a quest regardless of owner/fix, with no penalty. */
static void test_fail(void)
{
    realmrun_quest_side s;
    realmrun_quest_side_init(&s);
    int slot = -1;
    CHECK(realmrun_quest_take(&s, REALMRUN_QUEST_TYPE_GOLD, REALMRUN_QUEST_AVERAGE,
                              1, 2, NULL, &slot) == REALMRUN_QUEST_TAKE_OK);
    CHECK(realmrun_quest_fail(&s, slot) == REALMRUN_OK);
    CHECK(!s.quests[slot].active);
    CHECK(s.block_until == 0); /* no cancel penalty from a fail */
}

/* ------------------------------------------------------------------ */
/* F-17 reward dice: vanilla vs W3CP ranges + determinism              */
/* ------------------------------------------------------------------ */

/* Roll a completed reward for (type,difficulty) under cfg with seed. */
static long roll_reward(realmrun_quest_type type, realmrun_quest_difficulty diff,
                        const realmrun_codepatch *cfg, uint64_t seed)
{
    realmrun_quest_side s;
    realmrun_quest_side_init(&s);
    int slot = -1;
    CHECK(realmrun_quest_take(&s, type, diff, 0, 0, cfg, &slot) == REALMRUN_QUEST_TAKE_OK);
    realmrun_rng rng;
    realmrun_rng_seed(&rng, seed);
    realmrun_quest_reward r;
    CHECK(realmrun_quest_complete(&s, slot, 0, cfg, &rng, &r) == REALMRUN_OK);
    CHECK(r.type == type);
    return r.amount;
}

/* Assert every seed's reward lands in [lo,hi] and that both bounds are hit. */
static void expect_range(realmrun_quest_type type, realmrun_quest_difficulty diff,
                         const realmrun_codepatch *cfg, long lo, long hi)
{
    long seen_lo = hi + 1, seen_hi = lo - 1;
    for (uint64_t seed = 0; seed < 4000; seed++) {
        long a = roll_reward(type, diff, cfg, seed);
        CHECK(a >= lo && a <= hi);
        if (a < seen_lo) seen_lo = a;
        if (a > seen_hi) seen_hi = a;
    }
    CHECK(seen_lo == lo); /* min of the die reached */
    CHECK(seen_hi == hi); /* max of the die reached */
}

static void test_f17_ranges(void)
{
    realmrun_codepatch on = cfg_on();
    realmrun_codepatch moff = cfg_master_off();
    realmrun_codepatch grp = cfg_group_off(REALMRUN_CODEPATCH_G_QUESTS);

    /* W3CP (F-17 on): gold 1d100+100 / 1d200+300; hunt 1d5+5 / 1d6+11. */
    expect_range(REALMRUN_QUEST_TYPE_GOLD, REALMRUN_QUEST_EASY, &on, 101, 200);
    expect_range(REALMRUN_QUEST_TYPE_GOLD, REALMRUN_QUEST_AVERAGE, &on, 301, 500);
    expect_range(REALMRUN_QUEST_TYPE_HUNT, REALMRUN_QUEST_AVERAGE, &on, 6, 10);
    expect_range(REALMRUN_QUEST_TYPE_HUNT, REALMRUN_QUEST_HARD, &on, 12, 17);

    /* Vanilla (master off / group off / NULL): gold 1d400+200 / 1d600+600;
     * hunt 1d10+10 / 1d20+20. */
    const realmrun_codepatch *vanilla[3] = {&moff, &grp, NULL};
    for (int v = 0; v < 3; v++) {
        expect_range(REALMRUN_QUEST_TYPE_GOLD, REALMRUN_QUEST_EASY, vanilla[v], 201, 600);
        expect_range(REALMRUN_QUEST_TYPE_GOLD, REALMRUN_QUEST_AVERAGE, vanilla[v], 601, 1200);
        expect_range(REALMRUN_QUEST_TYPE_HUNT, REALMRUN_QUEST_AVERAGE, vanilla[v], 11, 20);
        expect_range(REALMRUN_QUEST_TYPE_HUNT, REALMRUN_QUEST_HARD, vanilla[v], 21, 40);
    }
}

/* Unpriced (type,difficulty) pairs + OTHER yield amount 0, no reward dice. */
static void test_f17_unpriced(void)
{
    realmrun_codepatch on = cfg_on();
    long n, m, k;

    CHECK(realmrun_quest_reward_dice(REALMRUN_QUEST_TYPE_GOLD, REALMRUN_QUEST_HARD,
                                     &on, &n, &m, &k) == 0);
    CHECK(realmrun_quest_reward_dice(REALMRUN_QUEST_TYPE_HUNT, REALMRUN_QUEST_EASY,
                                     &on, &n, &m, &k) == 0);
    CHECK(realmrun_quest_reward_dice(REALMRUN_QUEST_TYPE_OTHER, REALMRUN_QUEST_AVERAGE,
                                     &on, &n, &m, &k) == 0);

    /* A completed OTHER quest pays 0 (but still clears the slot). */
    CHECK(roll_reward(REALMRUN_QUEST_TYPE_OTHER, REALMRUN_QUEST_AVERAGE, &on, 3) == 0);
    /* Priced pair reports its dice. */
    CHECK(realmrun_quest_reward_dice(REALMRUN_QUEST_TYPE_GOLD, REALMRUN_QUEST_EASY,
                                     &on, &n, &m, &k) == 1);
    CHECK(n == 1 && m == 100 && k == 100); /* W3CP gold easy: 1d100+100 */
    CHECK(realmrun_quest_reward_dice(REALMRUN_QUEST_TYPE_GOLD, REALMRUN_QUEST_AVERAGE,
                                     &on, &n, &m, &k) == 1);
    CHECK(n == 1 && m == 200 && k == 300); /* W3CP gold average: 1d200+300 (301..500) */
    CHECK(realmrun_quest_reward_dice(REALMRUN_QUEST_TYPE_GOLD, REALMRUN_QUEST_AVERAGE,
                                     NULL, &n, &m, &k) == 1);
    CHECK(n == 1 && m == 600 && k == 600); /* Vanilla gold average: 1d600+600 (601..1200) */
}

static void test_f17_determinism(void)
{
    realmrun_codepatch on = cfg_on();
    for (uint64_t seed = 0; seed < 200; seed++) {
        long a = roll_reward(REALMRUN_QUEST_TYPE_GOLD, REALMRUN_QUEST_AVERAGE, &on, seed);
        long b = roll_reward(REALMRUN_QUEST_TYPE_GOLD, REALMRUN_QUEST_AVERAGE, &on, seed);
        CHECK(a == b);
    }
    /* Vanilla and W3CP ranges are disjoint for gold-average (W3CP <=500 < 601
     * vanilla), so the same seed gives a strictly smaller W3CP reward. */
    long vanilla = roll_reward(REALMRUN_QUEST_TYPE_GOLD, REALMRUN_QUEST_AVERAGE, NULL, 42);
    long w3cp = roll_reward(REALMRUN_QUEST_TYPE_GOLD, REALMRUN_QUEST_AVERAGE, &on, 42);
    CHECK(w3cp < vanilla);
}

/* complete() argument edges. */
static void test_complete_edges(void)
{
    realmrun_codepatch on = cfg_on();
    realmrun_quest_side s;
    realmrun_quest_side_init(&s);
    int slot = -1;
    CHECK(realmrun_quest_take(&s, REALMRUN_QUEST_TYPE_GOLD, REALMRUN_QUEST_EASY,
                              0, 0, &on, &slot) == REALMRUN_QUEST_TAKE_OK);

    realmrun_rng rng;
    realmrun_rng_seed(&rng, 1);
    realmrun_quest_reward r = {REALMRUN_QUEST_TYPE_HUNT, 999};
    /* NULL rng -> INVALID, out zeroed. */
    CHECK(realmrun_quest_complete(&s, slot, 0, &on, NULL, &r) == REALMRUN_E_INVALID);
    CHECK(r.type == REALMRUN_QUEST_TYPE_GOLD && r.amount == 0);
    CHECK(s.quests[slot].active); /* untouched */
    /* bad hero / bad slot. */
    CHECK(realmrun_quest_complete(&s, slot, -1, &on, &rng, &r) == REALMRUN_E_INVALID);
    CHECK(realmrun_quest_complete(&s, 99, 0, &on, &rng, &r) == REALMRUN_E_INVALID);
    /* out may be NULL. */
    CHECK(realmrun_quest_complete(&s, slot, 0, &on, &rng, NULL) == REALMRUN_OK);
}

/* ------------------------------------------------------------------ */
/* T-M5-05 12-wire2: game-loop quest wiring (F-15, F-16, F-17)         */
/* ------------------------------------------------------------------ */

static void put_u16le(uint8_t *buf, size_t off, uint16_t v)
{
    buf[off + 0] = (uint8_t)(v & 0xFF);
    buf[off + 1] = (uint8_t)(v >> 8);
}

static void write_qfile(const char *dir, const char *name,
                        const uint8_t *data, size_t len)
{
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    FILE *f = fopen(path, "wb");
    if (!f) { fprintf(stderr, "fixture setup failed: %s\n", path); exit(2); }
    if (len) fwrite(data, 1, len, f);
    fclose(f);
}

static realmrun_scenario *open_quest_scn(char *dir_out, unsigned W, unsigned H)
{
    char tmpl[] = "/tmp/realmrun-quest-XXXXXX";
    char *dir = mkdtemp(tmpl);
    CHECK(dir != NULL);
    if (!dir) return NULL;
    strcpy(dir_out, dir);

    unsigned stride = 1;
    while (stride < W) stride <<= 1;
    uint16_t log2s = 0;
    while ((1u << log2s) < stride) log2s++;

    size_t mapfile = REALMRUN_MAP_HEADER + (size_t)stride * H * REALMRUN_MAP_CELL;
    uint8_t *mapbuf = calloc(1, mapfile);
    put_u16le(mapbuf, 0, (uint16_t)W);
    put_u16le(mapbuf, 2, (uint16_t)H);
    put_u16le(mapbuf, 4, (uint16_t)stride);
    put_u16le(mapbuf, 6, log2s);
    put_u16le(mapbuf, 8, (uint16_t)(stride * H));
    put_u16le(mapbuf, 10, REALMRUN_MAP_MINI_H);
    put_u16le(mapbuf, 12, REALMRUN_MAP_MINI_W);
    write_qfile(dir, "MAP.DAT", mapbuf, mapfile);
    free(mapbuf);

    size_t clen = 2 + 2 * REALMRUN_CITY_STRIDE;
    uint8_t *city = calloc(1, clen);
    put_u16le(city, 0, 2);
    for (int i = 0; i < 2; i++) {
        uint8_t *r = city + 2 + (size_t)i * REALMRUN_CITY_STRIDE;
        memcpy(r, i == 0 ? "One" : "Two", 3);
        put_u16le(r, REALMRUN_CITY_X, (uint16_t)(i == 0 ? 1 : (W - 2)));
        put_u16le(r, REALMRUN_CITY_Y, (uint16_t)(i == 0 ? 1 : (H - 2)));
        r[REALMRUN_CITY_OFF_DEFENCE] = 100;
        r[REALMRUN_CITY_OFF_LEVEL]   = 2;
        r[REALMRUN_CITY_OFF_INCOME]  = 0;
        r[REALMRUN_CITY_OFF_OWNER]   = (uint8_t)(i + 1);
        memcpy(r + REALMRUN_CITY_OFF_PROD, "sct1", 4);
    }
    write_qfile(dir, "CITY.DAT", city, clen);
    free(city);

    uint8_t sides[REALMRUN_SIDES_SIZE];
    memset(sides, 0, sizeof(sides));
    sides[1 * REALMRUN_SIDES_RECORD] = 1;
    sides[2 * REALMRUN_SIDES_RECORD] = 1;
    write_qfile(dir, "SIDES.DAT", sides, sizeof(sides));

    realmrun_scenario *scn = NULL;
    CHECK(realmrun_scenario_open(&scn, dir) == REALMRUN_OK);
    return scn;
}

static void cleanup_quest_scn(realmrun_scenario *scn, const char *dir)
{
    realmrun_scenario_close(scn);
    const char *names[] = {"MAP.DAT", "CITY.DAT", "SIDES.DAT"};
    char path[1024];
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        snprintf(path, sizeof(path), "%s/%s", dir, names[i]);
        unlink(path);
    }
    rmdir(dir);
}

static void test_recipe_data_driven(void)
{
    /* Base recipes: no rules (and unloaded/UNSET tier) -> the former fixed
     * per-difficulty frontend recipes, now canonical defaults. */
    realmrun_quest_recipe r;
    CHECK(realmrun_quest_recipe_for(REALMRUN_QUEST_EASY, NULL, &r) == 1);
    CHECK(r.kind == REALMRUN_QUEST_KIND_RUIN &&
          r.battle_goal == 1 && r.fallback_goal == 1);
    CHECK(realmrun_quest_recipe_for(REALMRUN_QUEST_AVERAGE, NULL, &r) == 1);
    CHECK(r.kind == REALMRUN_QUEST_KIND_CITY &&
          r.battle_goal == 1 && r.fallback_goal == 2);
    CHECK(realmrun_quest_recipe_for(REALMRUN_QUEST_HARD, NULL, &r) == 1);
    CHECK(r.kind == REALMRUN_QUEST_KIND_BATTLES &&
          r.battle_goal == 3 && r.fallback_goal == 3);

    /* Edges: NULL out / out-of-range difficulty -> 0, no write. */
    CHECK(realmrun_quest_recipe_for(REALMRUN_QUEST_AVERAGE, NULL, NULL) == 0);
    memset(&r, 0xAA, sizeof(r));
    CHECK(realmrun_quest_recipe_for((realmrun_quest_difficulty)7, NULL, &r) == 0);
    CHECK(realmrun_quest_recipe_for((realmrun_quest_difficulty)-1, NULL, &r) == 0);
    CHECK(r.kind == 0xAA); /* untouched on refusal */

    /* QuestDifficulty tier shifts the objective band one step (saturating):
     * High biases towards the next-harder recipe, Low towards the
     * next-easier; a MISSING key never biases. */
    realmrun_rules rules;
    memset(&rules, 0, sizeof(rules));
    rules.quests.questdifficulty.shape  = REALMRUN_RULE_SHAPE_TIER;
    rules.quests.questdifficulty.status = REALMRUN_RULE_OK;

    rules.quests.questdifficulty.v.tier = REALMRUN_TIER_HIGH;
    CHECK(realmrun_quest_recipe_for(REALMRUN_QUEST_EASY, &rules, &r) == 1);
    CHECK(r.kind == REALMRUN_QUEST_KIND_CITY);   /* easy shifted up */
    CHECK(realmrun_quest_recipe_for(REALMRUN_QUEST_AVERAGE, &rules, &r) == 1);
    CHECK(r.kind == REALMRUN_QUEST_KIND_BATTLES && r.battle_goal == 3);
    CHECK(realmrun_quest_recipe_for(REALMRUN_QUEST_HARD, &rules, &r) == 1);
    CHECK(r.kind == REALMRUN_QUEST_KIND_BATTLES && r.battle_goal == 3); /* sat. */

    rules.quests.questdifficulty.v.tier = REALMRUN_TIER_VERYLOW;
    CHECK(realmrun_quest_recipe_for(REALMRUN_QUEST_HARD, &rules, &r) == 1);
    CHECK(r.kind == REALMRUN_QUEST_KIND_CITY);   /* hard shifted down 1 */
    CHECK(realmrun_quest_recipe_for(REALMRUN_QUEST_EASY, &rules, &r) == 1);
    CHECK(r.kind == REALMRUN_QUEST_KIND_RUIN);   /* saturated */

    rules.quests.questdifficulty.v.tier = REALMRUN_TIER_AVERAGE;
    CHECK(realmrun_quest_recipe_for(REALMRUN_QUEST_HARD, &rules, &r) == 1);
    CHECK(r.kind == REALMRUN_QUEST_KIND_BATTLES); /* no bias */

    rules.quests.questdifficulty.status = REALMRUN_RULE_MISSING;
    CHECK(realmrun_quest_recipe_for(REALMRUN_QUEST_AVERAGE, &rules, &r) == 1);
    CHECK(r.kind == REALMRUN_QUEST_KIND_CITY);    /* unloaded -> base */

    /* QuestGenerosity biases rewards (F-17 dice), never the objective: with
     * the key loaded the recipe is still the base one. */
    rules.quests.questdifficulty.status = REALMRUN_RULE_MISSING;
    rules.quests.questgenerosity.shape  = REALMRUN_RULE_SHAPE_TIER;
    rules.quests.questgenerosity.status = REALMRUN_RULE_OK;
    rules.quests.questgenerosity.v.tier = REALMRUN_TIER_VERYHIGH;
    CHECK(realmrun_quest_recipe_for(REALMRUN_QUEST_EASY, &rules, &r) == 1);
    CHECK(r.kind == REALMRUN_QUEST_KIND_RUIN);
}

static void test_game_loop_wiring_f15_f16_f17(void)
{
    char dir[1024];
    realmrun_scenario *scn = open_quest_scn(dir, 8, 8);
    realmrun_codepatch on  = cfg_on();
    realmrun_codepatch moff = cfg_master_off();
    realmrun_codepatch off15 = cfg_group_off(REALMRUN_CODEPATCH_G_QUEST_PENALTY);
    realmrun_codepatch off16 = cfg_group_off(REALMRUN_CODEPATCH_G_QUEST_COMMUNISM);
    realmrun_codepatch off17 = cfg_group_off(REALMRUN_CODEPATCH_G_QUESTS);

    realmrun_rules rules;
    memset(&rules, 0, sizeof(rules));
    rules.quests.easyquests.shape    = REALMRUN_RULE_SHAPE_ONOFF;
    rules.quests.easyquests.status   = REALMRUN_RULE_OK;
    rules.quests.easyquests.v.onoff  = 1;
    rules.quests.averagequests.shape   = REALMRUN_RULE_SHAPE_ONOFF;
    rules.quests.averagequests.status  = REALMRUN_RULE_OK;
    rules.quests.averagequests.v.onoff = 1;
    rules.quests.hardquests.shape    = REALMRUN_RULE_SHAPE_ONOFF;
    rules.quests.hardquests.status   = REALMRUN_RULE_OK;
    rules.quests.hardquests.v.onoff  = 0; /* Hard quests disabled by rules */
    rules.heroes.xpforeasyquest.shape    = REALMRUN_RULE_SHAPE_INTEGER;
    rules.heroes.xpforeasyquest.status   = REALMRUN_RULE_OK;
    rules.heroes.xpforeasyquest.v.integer = 15;
    rules.heroes.xpforaveragequest.shape    = REALMRUN_RULE_SHAPE_INTEGER;
    rules.heroes.xpforaveragequest.status   = REALMRUN_RULE_OK;
    rules.heroes.xpforaveragequest.v.integer = 25;

    /* 1. F-15 (`quest-penalty`): 1-per-turn take limit + 1-turn cancel penalty
     *    vs vanilla (NULL, master-off, group-off) unlimited takes + 2/3/4-turn
     *    cancel penalty across `realmrun_game_advance` turn boundaries. */
    const realmrun_codepatch *f15_cfgs[4] = { NULL, &moff, &off15, &on };
    for (int ci = 0; ci < 4; ci++) {
        realmrun_game_config gcfg;
        memset(&gcfg, 0, sizeof(gcfg));
        gcfg.seed           = 77;
        gcfg.start_treasury = 500;
        gcfg.codepatch      = f15_cfgs[ci];
        gcfg.rules          = &rules;

        realmrun_session sess;
        memset(&sess, 0, sizeof(sess));
        CHECK(realmrun_session_init(&sess, scn, &gcfg) == REALMRUN_OK);
        realmrun_game *g = &sess.game;

        /* Hard quests are disabled in `rules` -> BLOCKED regardless of F-15. */
        int slot_hard = -1;
        CHECK(realmrun_game_quest_take(g, 1, REALMRUN_QUEST_TYPE_HUNT,
                                       REALMRUN_QUEST_HARD, 0, &slot_hard) ==
              REALMRUN_QUEST_TAKE_BLOCKED);
        CHECK(slot_hard == -1);

        /* First AVERAGE quest on turn 1 succeeds. */
        int slot0 = -1, slot1 = -1;
        CHECK(realmrun_game_quest_take(g, 1, REALMRUN_QUEST_TYPE_GOLD,
                                       REALMRUN_QUEST_AVERAGE, 0, &slot0) ==
              REALMRUN_QUEST_TAKE_OK);
        CHECK(slot0 == 0);
        CHECK(realmrun_game_quest_at_const(g, 1, slot0)->active == 1);

        if (ci < 3) {
            /* Vanilla (NULL / master-off / group-off): 2nd take on same turn OK! */
            CHECK(realmrun_game_quest_take(g, 1, REALMRUN_QUEST_TYPE_GOLD,
                                           REALMRUN_QUEST_EASY, 1, &slot1) ==
                  REALMRUN_QUEST_TAKE_OK);
            CHECK(slot1 == 1);
            CHECK(realmrun_game_quest_fail(g, 1, slot1) == REALMRUN_OK);
        } else {
            /* F-15 ON: 2nd take on same turn (turn 1) refused with LIMIT! */
            CHECK(realmrun_game_quest_take(g, 1, REALMRUN_QUEST_TYPE_GOLD,
                                           REALMRUN_QUEST_EASY, 1, &slot1) ==
                  REALMRUN_QUEST_TAKE_LIMIT);
            CHECK(slot1 == -1);
            /* Advancing a full round to turn 2 clears the 1-per-turn gate. */
            realmrun_game_advance(g); /* side 1 -> side 2 */
            realmrun_game_advance(g); /* side 2 -> side 1, turn 2 */
            CHECK(g->turn == 2);
            CHECK(realmrun_game_quest_take(g, 1, REALMRUN_QUEST_TYPE_GOLD,
                                           REALMRUN_QUEST_EASY, 1, &slot1) ==
                  REALMRUN_QUEST_TAKE_OK);
            CHECK(slot1 == 1);
            CHECK(realmrun_game_quest_fail(g, 1, slot1) == REALMRUN_OK);
        }

        /* Cancel `slot0` (AVERAGE difficulty):
         * - Vanilla: blocks for 3 turns (blocked on turns t, t+1, t+2; OK on t+3).
         * - F-15 ON: blocks for 1 turn  (blocked on turn t; OK on t+1). */
        int pen = 0;
        CHECK(realmrun_game_quest_cancel(g, 1, slot0, &pen) == REALMRUN_OK);
        if (ci < 3) {
            CHECK(pen == REALMRUN_QUEST_PENALTY_AVERAGE); /* 3 */
            CHECK(realmrun_game_quest_take(g, 1, REALMRUN_QUEST_TYPE_GOLD,
                                           REALMRUN_QUEST_EASY, 0, NULL) ==
                  REALMRUN_QUEST_TAKE_BLOCKED);
            for (int r = 0; r < 2; r++) {
                realmrun_game_advance(g);
                realmrun_game_advance(g);
                CHECK(realmrun_game_quest_take(g, 1, REALMRUN_QUEST_TYPE_GOLD,
                                               REALMRUN_QUEST_EASY, 0, NULL) ==
                      REALMRUN_QUEST_TAKE_BLOCKED);
            }
            realmrun_game_advance(g);
            realmrun_game_advance(g);
            CHECK(realmrun_game_quest_take(g, 1, REALMRUN_QUEST_TYPE_GOLD,
                                           REALMRUN_QUEST_EASY, 0, NULL) ==
                  REALMRUN_QUEST_TAKE_OK);
        } else {
            CHECK(pen == REALMRUN_QUEST_PENALTY_W3CP); /* 1 */
            CHECK(realmrun_game_quest_take(g, 1, REALMRUN_QUEST_TYPE_GOLD,
                                           REALMRUN_QUEST_EASY, 0, NULL) ==
                  REALMRUN_QUEST_TAKE_BLOCKED);
            realmrun_game_advance(g);
            realmrun_game_advance(g);
            CHECK(realmrun_game_quest_take(g, 1, REALMRUN_QUEST_TYPE_GOLD,
                                           REALMRUN_QUEST_EASY, 0, NULL) ==
                  REALMRUN_QUEST_TAKE_OK);
        }

        realmrun_session_free(&sess);
    }

    /* 2. F-16 (`quest-communism`) + F-17 (`quests` reward dice & XP) in game
     *    loop, including automatic hero-death notification inside
     *    `realmrun_game_attack` when a hero unit dies in combat! */
    const realmrun_codepatch *f16_cfgs[4] = { NULL, &moff, &off16, &on };
    for (int ci = 0; ci < 4; ci++) {
        realmrun_hero heroes[2];
        realmrun_hero_init(&heroes[0], "HeroZero");
        realmrun_hero_init(&heroes[1], "HeroOne");
        int hero_sides[2] = { 1, 1 };

        /* Strong enemy .ARM so HeroZero (1 HP, str 1) dies reliably in combat. */
        uint8_t boss_buf[REALMRUN_ARM_SIZE];
        memset(boss_buf, 0, sizeof(boss_buf));
        memcpy(boss_buf + 0x00, "Boss", 4);
        memcpy(boss_buf + 0x90, "bos1", 4);
        boss_buf[REALMRUN_ARM_OFF_STATS + REALMRUN_ARM_STAT_STRENGTH] = 9;
        boss_buf[REALMRUN_ARM_OFF_STATS + REALMRUN_ARM_STAT_MOVE]     = 12;
        boss_buf[REALMRUN_ARM_OFF_STATS + REALMRUN_ARM_STAT_HITS]     = 4;
        boss_buf[REALMRUN_ARM_OFF_STATS + REALMRUN_ARM_STAT_BUILD]    = 1;
        realmrun_arm boss_arm;
        CHECK(realmrun_arm_read(boss_buf, sizeof(boss_buf), &boss_arm) == REALMRUN_OK);

        /* Weak 1-HP .HER for HeroZero so it perishes against the boss stack. */
        uint8_t her_buf[REALMRUN_HER_SIZE];
        memset(her_buf, 0, sizeof(her_buf));
        memcpy(her_buf + 0x00, "HeroZero", 8);
        her_buf[REALMRUN_HER_OFF_BASE_HITS] = 1;
        realmrun_her her_rec;
        CHECK(realmrun_her_read(her_buf, sizeof(her_buf), &her_rec) == REALMRUN_OK);

        realmrun_game_config gcfg;
        memset(&gcfg, 0, sizeof(gcfg));
        gcfg.seed           = 42;
        gcfg.start_treasury = 100;
        gcfg.codepatch      = f16_cfgs[ci];
        gcfg.rules          = &rules;
        gcfg.arms           = &boss_arm;
        gcfg.arm_count      = 1;
        gcfg.her_records    = &her_rec;
        gcfg.her_count      = 1;
        gcfg.heroes         = heroes;
        gcfg.hero_count     = 2;
        gcfg.hero_sides     = hero_sides;

        realmrun_session sess;
        memset(&sess, 0, sizeof(sess));
        CHECK(realmrun_session_init(&sess, scn, &gcfg) == REALMRUN_OK);
        realmrun_game *g = &sess.game;

        int slot = -1;
        CHECK(realmrun_game_quest_take(g, 1, REALMRUN_QUEST_TYPE_GOLD,
                                       REALMRUN_QUEST_AVERAGE, 0, &slot) ==
              REALMRUN_QUEST_TAKE_OK);
        CHECK(slot == 0);

        if (ci < 3) {
            /* Vanilla: non-owner hero 1 cannot advance or complete hero 0's quest. */
            CHECK(realmrun_game_quest_advance(g, 1, slot, 1) == REALMRUN_E_INVALID);
            CHECK(realmrun_game_quest_complete(g, 1, slot, 1, NULL) == REALMRUN_E_INVALID);
            /* Owner hero 0 can advance. */
            CHECK(realmrun_game_quest_advance(g, 1, slot, 0) == REALMRUN_OK);
            CHECK(realmrun_game_quest_at_const(g, 1, slot)->progress == 1);
        } else {
            /* F-16 ON: hero 1 can advance hero 0's quest and rebinds ownership! */
            CHECK(realmrun_game_quest_advance(g, 1, slot, 1) == REALMRUN_OK);
            CHECK(realmrun_game_quest_at_const(g, 1, slot)->hero == 1);
            /* Rebind back to hero 0 before testing hero 0's death in combat. */
            CHECK(realmrun_game_quest_advance(g, 1, slot, 0) == REALMRUN_OK);
            CHECK(realmrun_game_quest_at_const(g, 1, slot)->hero == 0);
        }

        /* Spawn HeroZero (kind = REALMRUN_GAME_HERO_KIND_BASE + 0) at (3,3) for
         * side 1 and a 4-unit Boss stack at (4,3) for side 2, then attack! */
        realmrun_unit hu = { 12, 12, (uint8_t)(REALMRUN_GAME_HERO_KIND_BASE + 0), 0, 0, 0, 0 };
        int hstack = realmrun_stack_spawn(&g->stacks, 1, 3, 3, 0);
        CHECK(hstack >= 0);
        CHECK(realmrun_stack_add_unit(realmrun_stack_at(&g->stacks, hstack), hu) ==
              REALMRUN_OK);
        int bstack = realmrun_stack_spawn(&g->stacks, 2, 4, 3, 0);
        CHECK(bstack >= 0);
        for (int u = 0; u < 4; u++) {
            realmrun_unit bu = { 12, 12, 0, 0, 0, 0, 0, 0 };
            CHECK(realmrun_stack_add_unit(realmrun_stack_at(&g->stacks, bstack), bu) ==
                  REALMRUN_OK);
        }

        realmrun_game_attack_result outc;
        realmrun_game_refresh_side_fog(g, 1);
        CHECK(realmrun_game_attack(g, hstack, 4, 3, &g->rng, &outc) == REALMRUN_OK);
        CHECK(outc.outcome == REALMRUN_COMBAT_DEFENDER_WINS);

        if (ci < 3) {
            /* Vanilla: HeroZero dying in combat automatically fails its quest! */
            CHECK(realmrun_game_quest_at_const(g, 1, slot)->active == 0);
        } else {
            /* F-16 ON: HeroZero dying in combat does NOT fail the quest, and
             * surviving HeroOne (hero_id 1) can complete it! */
            CHECK(realmrun_game_quest_at_const(g, 1, slot)->active == 1);
            realmrun_quest_reward rew;
            CHECK(realmrun_game_quest_complete(g, 1, slot, 1, &rew) == REALMRUN_OK);
            CHECK(rew.type == REALMRUN_QUEST_TYPE_GOLD);
            CHECK(rew.amount >= 301 && rew.amount <= 500); /* F-17 1d200+300 */
            CHECK(g->sides[1].treasury == 100 + (int32_t)rew.amount);
            CHECK(heroes[1].xp == 25); /* AverageQuestExperience credited */
        }

        realmrun_session_free(&sess);
    }

    /* 3. F-17 (`quests` reward dice) in game loop: verify treasury credit,
     *    hero XP credit, and reward dice query under NULL, master-off,
     *    group-off (`off17`), and F-17 ON (`on`). */
    const realmrun_codepatch *f17_cfgs[4] = { NULL, &moff, &off17, &on };
    for (int ci = 0; ci < 4; ci++) {
        realmrun_hero hero0;
        realmrun_hero_init(&hero0, "Quester");
        int hsides[1] = { 1 };

        realmrun_game_config gcfg;
        memset(&gcfg, 0, sizeof(gcfg));
        gcfg.seed           = 42;
        gcfg.start_treasury = 100;
        gcfg.codepatch      = f17_cfgs[ci];
        gcfg.rules          = &rules;
        gcfg.heroes         = &hero0;
        gcfg.hero_count     = 1;
        gcfg.hero_sides     = hsides;

        realmrun_session sess;
        memset(&sess, 0, sizeof(sess));
        CHECK(realmrun_session_init(&sess, scn, &gcfg) == REALMRUN_OK);
        realmrun_game *g = &sess.game;

        long n = 0, m = 0, k = 0;
        CHECK(realmrun_game_quest_reward_dice(
                  g, REALMRUN_QUEST_TYPE_GOLD, REALMRUN_QUEST_AVERAGE,
                  &n, &m, &k) == 1);
        if (ci < 3) {
            CHECK(n == 1 && m == 600 && k == 600);
        } else {
            CHECK(n == 1 && m == 200 && k == 300);
        }

        int slot = -1;
        CHECK(realmrun_game_quest_take(g, 1, REALMRUN_QUEST_TYPE_GOLD,
                                       REALMRUN_QUEST_AVERAGE, 0, &slot) ==
              REALMRUN_QUEST_TAKE_OK);
        realmrun_quest_reward rew;
        CHECK(realmrun_game_quest_complete(g, 1, slot, 0, &rew) == REALMRUN_OK);
        if (ci < 3) {
            CHECK(rew.amount >= 601 && rew.amount <= 1200);
        } else {
            CHECK(rew.amount >= 301 && rew.amount <= 500);
        }
        CHECK(g->sides[1].treasury == 100 + (int32_t)rew.amount);
        CHECK(hero0.xp == 25);

        realmrun_session_free(&sess);
    }

    /* 4. Fix 4: `realmrun_game_quest_take`, `realmrun_game_quest_advance`, and
     *    `realmrun_game_quest_complete` validate `hero_id` / `active_hero_id`
     *    against `g->hero_count` and `g->hero_sides[id] == side` when heroes
     *    are attached (rejecting out-of-range or foreign heroes with no state
     *    change and no XP awarded to foreign heroes, even under F-16 ON). */
    for (int ci = 0; ci < 4; ci++) {
        realmrun_hero heroes_fb[2];
        realmrun_hero_init(&heroes_fb[0], "Side1Hero");
        realmrun_hero_init(&heroes_fb[1], "Side2Hero");
        int hsides_fb[2] = { 1, 2 }; /* hero 0 belongs to side 1, hero 1 to side 2 */

        realmrun_game_config gcfg;
        memset(&gcfg, 0, sizeof(gcfg));
        gcfg.seed           = 88;
        gcfg.start_treasury = 100;
        gcfg.codepatch      = f16_cfgs[ci];
        gcfg.rules          = &rules;
        gcfg.heroes         = heroes_fb;
        gcfg.hero_count     = 2;
        gcfg.hero_sides     = hsides_fb;

        realmrun_session sess;
        memset(&sess, 0, sizeof(sess));
        CHECK(realmrun_session_init(&sess, scn, &gcfg) == REALMRUN_OK);
        realmrun_game *g = &sess.game;

        /* Take: out-of-range (-1, 2) and foreign hero (1, owned by side 2) rejected. */
        int slot = -1;
        CHECK(realmrun_game_quest_take(g, 1, REALMRUN_QUEST_TYPE_GOLD,
                                       REALMRUN_QUEST_AVERAGE, -1, &slot) ==
              REALMRUN_QUEST_TAKE_INVALID);
        CHECK(realmrun_game_quest_take(g, 1, REALMRUN_QUEST_TYPE_GOLD,
                                       REALMRUN_QUEST_AVERAGE, 2, &slot) ==
              REALMRUN_QUEST_TAKE_INVALID);
        CHECK(realmrun_game_quest_take(g, 1, REALMRUN_QUEST_TYPE_GOLD,
                                       REALMRUN_QUEST_AVERAGE, 1, &slot) ==
              REALMRUN_QUEST_TAKE_INVALID);
        CHECK(slot == -1);

        /* Valid take by side 1's own hero 0 succeeds. */
        CHECK(realmrun_game_quest_take(g, 1, REALMRUN_QUEST_TYPE_GOLD,
                                       REALMRUN_QUEST_AVERAGE, 0, &slot) ==
              REALMRUN_QUEST_TAKE_OK);
        CHECK(slot == 0);

        /* Advance: out-of-range (-1, 2) and foreign hero (1) rejected even under F-16. */
        CHECK(realmrun_game_quest_advance(g, 1, slot, -1) == REALMRUN_E_INVALID);
        CHECK(realmrun_game_quest_advance(g, 1, slot, 2)  == REALMRUN_E_INVALID);
        CHECK(realmrun_game_quest_advance(g, 1, slot, 1)  == REALMRUN_E_INVALID);
        CHECK(realmrun_game_quest_at_const(g, 1, slot)->hero == 0);
        CHECK(realmrun_game_quest_at_const(g, 1, slot)->progress == 0);

        /* Complete: out-of-range (-1, 2) and foreign hero (1) rejected even under
         * F-16; quest stays active, treasury unchanged, RNG untouched, and
         * foreign hero receives 0 XP! */
        realmrun_rng rng_before = g->rng;
        realmrun_quest_reward rew;
        CHECK(realmrun_game_quest_complete(g, 1, slot, -1, &rew) ==
              REALMRUN_E_INVALID);
        CHECK(realmrun_game_quest_complete(g, 1, slot, 2, &rew) ==
              REALMRUN_E_INVALID);
        CHECK(realmrun_game_quest_complete(g, 1, slot, 1, &rew) ==
              REALMRUN_E_INVALID);
        CHECK(realmrun_game_quest_at_const(g, 1, slot)->active == 1);
        CHECK(g->sides[1].treasury == 100);
        CHECK(heroes_fb[0].xp == 0 && heroes_fb[1].xp == 0);
        CHECK(memcmp(&g->rng, &rng_before, sizeof(rng_before)) == 0);

        /* Side 1's own hero 0 can still advance and complete normally. */
        CHECK(realmrun_game_quest_advance(g, 1, slot, 0) == REALMRUN_OK);
        CHECK(realmrun_game_quest_complete(g, 1, slot, 0, &rew) == REALMRUN_OK);
        CHECK(heroes_fb[0].xp == 25 && heroes_fb[1].xp == 0);

        realmrun_session_free(&sess);
    }

    cleanup_quest_scn(scn, dir);
}

int main(void)
{
    test_recipe_data_driven();
    test_init_and_edges();
    test_take_basic();
    test_take_full();
    test_f15_one_per_turn();
    test_cancel_penalty_mapping();
    test_cancel_penalty_window();
    test_f16_vanilla_ownership_and_death();
    test_f16_communism();
    test_fail();
    test_f17_ranges();
    test_f17_unpriced();
    test_f17_determinism();
    test_complete_edges();
    test_game_loop_wiring_f15_f16_f17();
    TEST_EXIT();
}
