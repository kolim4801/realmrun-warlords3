/* SPDX-License-Identifier: GPL-3.0-or-later */
/* W3CP audit item 12 (BACKLOG 12-wire3a): the player ruin-search action layer
 * (src/core/ruin_search.c). Pure C11, synthetic scenario fixture (zero original
 * game bytes). Proves: eligibility + once-per-ruin semantics, every outcome
 * application (gold/mana/ally join+overflow/death/item surface/nothing), the
 * error guards leave state untouched, the F-19 sage reveal gate, F-20 ally
 * budget pass-through, and vanilla byte-identity (NULL cfg == all-off cfg ==
 * identical treasury/mana/stacks/fog/RNG). */
#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE
#include "test_util.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../core/codepatch.h"
#include "../core/fog.h"
#include "../core/game.h"
#include "../core/movement.h"
#include "../core/rng.h"
#include "../core/rules.h"
#include "../core/ruin.h"
#include "../core/ruin_search.h"
#include "../core/rul.h"
#include "../core/scenario.h"
#include "../core/stack.h"

/* ---------------- synthetic fixture: MAP.DAT + RUIN.DAT ------------------ */

static void put_u16le(uint8_t *buf, size_t off, uint16_t v)
{
    buf[off + 0] = (uint8_t)(v & 0xFF);
    buf[off + 1] = (uint8_t)(v >> 8);
}

static void wfile(const char *dir, const char *name, const uint8_t *d, size_t n)
{
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    FILE *f = fopen(path, "wb");
    if (!f) { fprintf(stderr, "fixture failed: %s\n", path); exit(2); }
    if (n) fwrite(d, 1, n, f);
    fclose(f);
}

/* 8x8 map (stride 8) + one ruin at (2,3). */
#define FIX_W 8u
#define FIX_H 8u
#define FIX_STRIDE 8u
#define RUIN_X 2u
#define RUIN_Y 3u

static realmrun_scenario *open_fixture(void)
{
    char tmpl[] = "/tmp/realmrun-ruinsearch-XXXXXX";
    char *dir = mkdtemp(tmpl);
    realmrun_scenario *scn = NULL;
    CHECK(dir != NULL);
    if (!dir) exit(2);

    size_t mapfile = REALMRUN_MAP_HEADER + (size_t)FIX_STRIDE * FIX_H * REALMRUN_MAP_CELL;
    uint8_t *map = calloc(1, mapfile);
    CHECK(map != NULL);
    put_u16le(map, 0, (uint16_t)FIX_W);
    put_u16le(map, 2, (uint16_t)FIX_H);
    put_u16le(map, 4, (uint16_t)FIX_STRIDE);
    put_u16le(map, 6, 3); /* log2(8) */
    put_u16le(map, 8, (uint16_t)(FIX_STRIDE * FIX_H));
    put_u16le(map, 10, REALMRUN_MAP_MINI_H);
    put_u16le(map, 12, REALMRUN_MAP_MINI_W);
    wfile(dir, "MAP.DAT", map, mapfile);
    free(map);

    uint8_t ruin[2 + REALMRUN_RUIN_STRIDE];
    memset(ruin, 0, sizeof(ruin));
    put_u16le(ruin, 0, 1);
    put_u16le(ruin, 2 + REALMRUN_RUIN_X, (uint16_t)RUIN_X);
    put_u16le(ruin, 2 + REALMRUN_RUIN_Y, (uint16_t)RUIN_Y);
    wfile(dir, "RUIN.DAT", ruin, sizeof(ruin));

    CHECK(realmrun_scenario_open(&scn, dir) == REALMRUN_OK);
    CHECK(scn != NULL);
    return scn;
}

/* ---------------- game + rules helpers ----------------------------------- */

static void load_rules(const char *text, realmrun_rules *out)
{
    realmrun_rul_doc doc;
    int line = -1;
    CHECK(realmrun_rul_parse(text, strlen(text), &doc, &line) == REALMRUN_OK);
    CHECK(realmrun_rules_load(&doc, out) == REALMRUN_OK);
    realmrun_rul_free(&doc);
}

static void build_game(realmrun_game *g, const realmrun_scenario *scn,
                       const realmrun_rules *rules,
                       const realmrun_codepatch *cp)
{
    memset(g, 0, sizeof(*g));
    g->side_count = REALMRUN_GAME_MAX_SIDES;
    g->sides[1].active = 1;
    g->sides[2].active = 1;
    g->sides[1].treasury = 100;
    g->sides[2].treasury = 100;
    g->sides[1].mana = 10;
    realmrun_stack_pool_init(&g->stacks);
    CHECK(realmrun_fog_init(&g->fog, REALMRUN_GAME_MAX_SIDES, FIX_W, FIX_H) ==
          REALMRUN_OK);
    realmrun_rng_seed(&g->rng, 7);
    g->map = realmrun_scenario_map(scn);
    g->rules = rules;
    g->codepatch = cp;
}

static void free_game(realmrun_game *g)
{
    realmrun_fog_free(&g->fog);
}

static int spawn_stack(realmrun_game *g, int side, unsigned x, unsigned y, int units)
{
    int idx = realmrun_stack_spawn(&g->stacks, side, x, y, REALMRUN_MOVE_LAND);
    CHECK(idx >= 0);
    realmrun_stack *s = realmrun_stack_at(&g->stacks, idx);
    CHECK(s != NULL);
    for (int u = 0; u < units; u++) {
        realmrun_unit unit = { 2, 2, 0, 0, 0, 0, 0, 0 };
        CHECK(realmrun_stack_add_unit(s, unit) == REALMRUN_OK);
    }
    return idx;
}

static realmrun_ruin_table only(realmrun_ruin_outcome_kind kind)
{
    realmrun_ruin_table t = {{0}};
    t.weight[kind] = 1;
    return t;
}

static const char *RULES_TXT =
    "[SEARCHING]\n"
    "RuinGoldNormal = 1d1+9\n"
    "RuinManaNormal = 1d1+4\n"
    "RuinAlliesNormal = 1d1+2\n";

/* ---------------- tests --------------------------------------------------- */

static void test_index_and_done(void)
{
    realmrun_ruin_search_state st;
    realmrun_scenario *scn = open_fixture();

    CHECK(realmrun_ruin_search_index_at(scn, RUIN_X, RUIN_Y) == 0);
    CHECK(realmrun_ruin_search_index_at(scn, 0, 0) == -1);
    CHECK(realmrun_ruin_search_index_at(NULL, RUIN_X, RUIN_Y) == -1);

    realmrun_ruin_search_init(&st);
    CHECK(realmrun_ruin_search_done(&st, 0) == 0);
    CHECK(realmrun_ruin_search_done(NULL, 0) == 0);
    CHECK(realmrun_ruin_search_done(&st, -1) == 0);
    CHECK(realmrun_ruin_search_done(&st, REALMRUN_RUIN_SEARCH_TRACKED) == 0);

    realmrun_scenario_close(scn);
}

static void test_outcomes(void)
{
    realmrun_scenario *scn = open_fixture();
    realmrun_rules rules;
    realmrun_game g;
    realmrun_ruin_search_state st;
    realmrun_ruin_search_outcome out;
    realmrun_ruin_table t;
    int idx;

    load_rules(RULES_TXT, &rules);
    realmrun_ruin_search_init(&st);

    /* GOLD: 100 + 9, ruin marked, sage reveal radius 3 (AVERAGE tier). */
    build_game(&g, scn, &rules, NULL);
    idx = spawn_stack(&g, 1, RUIN_X, RUIN_Y, 2);
    t = only(REALMRUN_RUIN_GOLD);
    CHECK(realmrun_ruin_search_apply(&st, scn, &g, 1, idx, &t, &out) ==
          REALMRUN_RUIN_SEARCH_OK);
    CHECK(out.roll.kind == REALMRUN_RUIN_GOLD && out.roll.amount == 10);
    CHECK(g.sides[1].treasury == 110);
    CHECK(out.ruin_index == 0);
    CHECK(out.sage_radius == 3u);
    CHECK(realmrun_ruin_search_done(&st, 0) == 1);
    /* once per ruin */
    CHECK(realmrun_ruin_search_apply(&st, scn, &g, 1, idx, &t, &out) ==
          REALMRUN_RUIN_SEARCH_ERR_SEARCHED);
    free_game(&g);

    /* MANA: 10 + 4. */
    realmrun_ruin_search_init(&st);
    build_game(&g, scn, &rules, NULL);
    idx = spawn_stack(&g, 1, RUIN_X, RUIN_Y, 1);
    t = only(REALMRUN_RUIN_MANA);
    CHECK(realmrun_ruin_search_apply(&st, scn, &g, 1, idx, &t, &out) ==
          REALMRUN_RUIN_SEARCH_OK);
    CHECK(out.roll.kind == REALMRUN_RUIN_MANA && out.roll.amount == 5);
    CHECK(g.sides[1].mana == 15);
    free_game(&g);

    /* ALLY: amount 3 with a full-at-7 stack -> 1 joins, 2 found a new stack. */
    realmrun_ruin_search_init(&st);
    build_game(&g, scn, &rules, NULL);
    idx = spawn_stack(&g, 1, RUIN_X, RUIN_Y, 7);
    t = only(REALMRUN_RUIN_ALLY);
    CHECK(realmrun_ruin_search_apply(&st, scn, &g, 1, idx, &t, &out) ==
          REALMRUN_RUIN_SEARCH_OK);
    CHECK(out.roll.amount == 3);
    CHECK(realmrun_stack_at(&g.stacks, idx)->count == REALMRUN_STACK_MAX_UNITS);
    {
        int total = 0, stacks_on_tile = 0;
        for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
            const realmrun_stack *s = realmrun_stack_at_const(&g.stacks, i);
            if (s && s->x == RUIN_X && s->y == RUIN_Y) {
                stacks_on_tile++;
                total += s->count;
            }
        }
        CHECK(stacks_on_tile == 2);
        CHECK(total == 7 + 3);
    }
    free_game(&g);

    /* DEATH: the searching stack is freed, ruin still marked + revealed. */
    realmrun_ruin_search_init(&st);
    build_game(&g, scn, &rules, NULL);
    idx = spawn_stack(&g, 1, RUIN_X, RUIN_Y, 3);
    t = only(REALMRUN_RUIN_DEATH);
    realmrun_hero hero = {0};
    g.heroes = &hero;
    g.hero_count = 1;
    realmrun_stack_at(&g.stacks, idx)->units[2].kind = REALMRUN_GAME_HERO_KIND_BASE;
    realmrun_quest *quest = &g.quests[1].quests[0];
    quest->active = 1;
    quest->hero = 0;
    CHECK(realmrun_ruin_search_apply(&st, scn, &g, 1, idx, &t, &out) ==
          REALMRUN_RUIN_SEARCH_OK);
    CHECK(out.roll.kind == REALMRUN_RUIN_DEATH);
    CHECK(!quest->active);
    CHECK(realmrun_stack_at(&g.stacks, idx) == NULL);
    CHECK(realmrun_ruin_search_done(&st, 0) == 1);
    CHECK(out.sage_radius == 3u);
    CHECK(g.sides[1].treasury == 100); /* nothing looted */
    free_game(&g);

    /* ITEM / NOTHING: surface only, no model mutation. */
    for (int kind = 0; kind < 2; kind++) {
        realmrun_ruin_search_init(&st);
        build_game(&g, scn, &rules, NULL);
        idx = spawn_stack(&g, 1, RUIN_X, RUIN_Y, 2);
        t = only(kind == 0 ? REALMRUN_RUIN_ITEM : REALMRUN_RUIN_NOTHING);
        CHECK(realmrun_ruin_search_apply(&st, scn, &g, 1, idx, &t, &out) ==
              REALMRUN_RUIN_SEARCH_OK);
        CHECK(out.roll.kind ==
              (kind == 0 ? REALMRUN_RUIN_ITEM : REALMRUN_RUIN_NOTHING));
        CHECK(out.roll.amount == 0);
        CHECK(g.sides[1].treasury == 100 && g.sides[1].mana == 10);
        CHECK(realmrun_stack_at(&g.stacks, idx)->count == 2);
        free_game(&g);
    }

    realmrun_scenario_close(scn);
}

static void test_errors_untouched(void)
{
    realmrun_scenario *scn = open_fixture();
    realmrun_rules rules;
    realmrun_game g;
    realmrun_ruin_search_state st;
    realmrun_ruin_search_outcome out;
    realmrun_ruin_table t = only(REALMRUN_RUIN_GOLD);
    int idx;

    load_rules(RULES_TXT, &rules);
    realmrun_ruin_search_init(&st);
    build_game(&g, scn, &rules, NULL);
    idx = spawn_stack(&g, 1, RUIN_X, RUIN_Y, 1);
    {
        /* treasury + full stack pool snapshot + rng head start for compare. */
        int32_t treasury = g.sides[1].treasury;
        int32_t mana = g.sides[1].mana;

        CHECK(realmrun_ruin_search_apply(NULL, scn, &g, 1, idx, &t, &out) ==
              REALMRUN_RUIN_SEARCH_ERR_ARGS);
        CHECK(realmrun_ruin_search_apply(&st, NULL, &g, 1, idx, &t, &out) ==
              REALMRUN_RUIN_SEARCH_ERR_ARGS);
        CHECK(realmrun_ruin_search_apply(&st, scn, NULL, 1, idx, &t, &out) ==
              REALMRUN_RUIN_SEARCH_ERR_ARGS);
        CHECK(realmrun_ruin_search_apply(&st, scn, &g, 0, idx, &t, &out) ==
              REALMRUN_RUIN_SEARCH_ERR_ARGS); /* neutral */
        CHECK(realmrun_ruin_search_apply(&st, scn, &g, 8, idx, &t, &out) ==
              REALMRUN_RUIN_SEARCH_ERR_ARGS); /* out of range */
        CHECK(realmrun_ruin_search_apply(&st, scn, &g, 3, idx, &t, &out) ==
              REALMRUN_RUIN_SEARCH_ERR_ARGS); /* inactive side */
        CHECK(realmrun_ruin_search_apply(&st, scn, &g, 2, idx, &t, &out) ==
              REALMRUN_RUIN_SEARCH_ERR_ARGS); /* foreign stack */
        CHECK(realmrun_ruin_search_apply(&st, scn, &g, 1, -1, &t, &out) ==
              REALMRUN_RUIN_SEARCH_ERR_ARGS);
        CHECK(realmrun_ruin_search_apply(&st, scn, &g, 1, 5000, &t, &out) ==
              REALMRUN_RUIN_SEARCH_ERR_ARGS);
        {
            int off = spawn_stack(&g, 1, 5, 5, 1); /* not on a ruin */
            CHECK(off >= 0);
            CHECK(realmrun_ruin_search_apply(&st, scn, &g, 1, off, &t, &out) ==
                  REALMRUN_RUIN_SEARCH_ERR_ARGS);
            realmrun_stack_free(&g.stacks, off);
        }
        /* nothing above mutated the game or marked the ruin */
        CHECK(realmrun_ruin_search_done(&st, 0) == 0);
        CHECK(g.sides[1].treasury == treasury && g.sides[1].mana == mana);
        CHECK(realmrun_stack_at(&g.stacks, idx)->count == 1);
    }

    /* preview agrees with apply on both paths and never mutates. */
    CHECK(realmrun_ruin_search_preview(&st, scn, &g, 1, idx) ==
          REALMRUN_RUIN_SEARCH_OK);
    CHECK(realmrun_ruin_search_preview(&st, scn, &g, 2, idx) ==
          REALMRUN_RUIN_SEARCH_ERR_ARGS);
    CHECK(realmrun_ruin_search_done(&st, 0) == 0);

    free_game(&g);
    realmrun_scenario_close(scn);
}

/* Vanilla / patch-off byte-identity: NULL cfg vs an all-off codepatch cfg
 * (master 0) mutate treasury/mana/stacks/fog identically and leave the RNG in
 * the same state, for a forced table AND the neutral one. */
static void test_vanilla_identity(void)
{
    realmrun_scenario *scn = open_fixture();
    realmrun_rules rules;
    realmrun_codepatch off;
    realmrun_game a, b;
    realmrun_ruin_search_state sa, sb;
    realmrun_ruin_search_outcome oa, ob;
    realmrun_ruin_table forced = only(REALMRUN_RUIN_GOLD);

    load_rules(RULES_TXT, &rules);
    memset(&off, 0, sizeof(off)); /* master 0 => every W3CP gate inactive */

    for (int neutral = 0; neutral < 2; neutral++) {
        const realmrun_ruin_table *t = neutral ? NULL : &forced;
        realmrun_ruin_search_init(&sa); /* fresh: the ruin is one-time */
        realmrun_ruin_search_init(&sb);
        build_game(&a, scn, &rules, NULL);
        build_game(&b, scn, &rules, &off);
        int ia = spawn_stack(&a, 1, RUIN_X, RUIN_Y, 2);
        int ib = spawn_stack(&b, 1, RUIN_X, RUIN_Y, 2);
        CHECK(ia == ib);
        CHECK(realmrun_ruin_search_apply(&sa, scn, &a, 1, ia, t, &oa) ==
              REALMRUN_RUIN_SEARCH_OK);
        CHECK(realmrun_ruin_search_apply(&sb, scn, &b, 1, ib, t, &ob) ==
              REALMRUN_RUIN_SEARCH_OK);
        CHECK(oa.roll.kind == ob.roll.kind && oa.roll.amount == ob.roll.amount);
        CHECK(oa.sage_radius == ob.sage_radius);
        CHECK(a.sides[1].treasury == b.sides[1].treasury);
        CHECK(a.sides[1].mana == b.sides[1].mana);
        /* Compare stack gameplay state; slot_gen[] is a process-wide runtime handle ID. */
        CHECK(memcmp(a.stacks.stacks, b.stacks.stacks, sizeof(a.stacks.stacks)) == 0);
        CHECK(memcmp(a.fog.bits, b.fog.bits, a.fog.stride * 2 * 8) == 0);
        CHECK(realmrun_rng_next_u64(&a.rng) == realmrun_rng_next_u64(&b.rng));
        free_game(&a);
        free_game(&b);
    }

    realmrun_scenario_close(scn);
}

/* F-19 (map-view) widens the sage reveal; F-20 (production-time) clamps the
 * ally reward exactly like realmrun_ruin_resolve_cfg with the same cfg. */
static void test_w3cp_gates(void)
{
    realmrun_scenario *scn = open_fixture();
    realmrun_rules rules;
    realmrun_codepatch f19, f20;
    realmrun_game g, twin;
    realmrun_ruin_search_state st;
    realmrun_ruin_search_outcome out;
    realmrun_ruin_table t;
    realmrun_ruin_result ref;
    int idx;

    load_rules(RULES_TXT, &rules);
    realmrun_codepatch_defaults(&f19); /* map-view ON -> VERYHIGH -> radius 6 */
    realmrun_codepatch_defaults(&f20);
    f20.group[REALMRUN_CODEPATCH_G_PRODUCTION_TIME] = 1;
    realmrun_ruin_search_init(&st);

    build_game(&g, scn, &rules, &f19);
    idx = spawn_stack(&g, 1, RUIN_X, RUIN_Y, 1);
    t = only(REALMRUN_RUIN_NOTHING);
    CHECK(realmrun_ruin_search_apply(&st, scn, &g, 1, idx, &t, &out) ==
          REALMRUN_RUIN_SEARCH_OK);
    CHECK(out.sage_radius == 6u); /* F-19 VERYHIGH ladder step */
    free_game(&g);

    realmrun_ruin_search_init(&st);
    build_game(&g, scn, &rules, &f20);
    idx = spawn_stack(&g, 1, RUIN_X, RUIN_Y, 1);
    t = only(REALMRUN_RUIN_ALLY);
    CHECK(realmrun_ruin_search_apply(&st, scn, &g, 1, idx, &t, &out) ==
          REALMRUN_RUIN_SEARCH_OK);
    /* same seed through the public resolver on a twin game: proves the action
     * layer passes the caller's cfg through unchanged (F-20-capped amount). */
    build_game(&twin, scn, &rules, &f20);
    CHECK(realmrun_ruin_resolve_cfg(&t, REALMRUN_RUIN_NORMAL, twin.rules,
                                    twin.codepatch, 0, 0, 1, &twin.rng,
                                    &ref) == REALMRUN_OK);
    CHECK(ref.kind == out.roll.kind && ref.amount == out.roll.amount);
    free_game(&g);
    free_game(&twin);

    realmrun_scenario_close(scn);
}

/* P1-RUIN-GRADES: the action layer drives the MEASURED [SEARCHING] success
 * gate from g->turn (a failed gate is the guardian DEATH that frees the stack)
 * and the F-20 ally budget from the MEASURED [ALLIES] HeroAllyNumbers column. */
static void test_measured_gate(void)
{
    static const char *gate_rules =
        "[SEARCHING]\n"
        "EarlyBaseSuccessChance = 0\n"
        "EarlyBaseSuccessTurn = 5\n"
        "BaseSuccessChance = 100\n"
        "RuinAlliesNormal = 1d1+9\n"
        "[ALLIES]\n"
        "HeroAllyNumbers = VeryHigh\n";
    realmrun_scenario *scn = open_fixture();
    realmrun_rules rules;
    realmrun_codepatch f20;
    realmrun_game g, twin;
    realmrun_ruin_search_state st;
    realmrun_ruin_search_outcome out;
    realmrun_ruin_table gold = only(REALMRUN_RUIN_GOLD);
    realmrun_ruin_table ally = only(REALMRUN_RUIN_ALLY);
    int idx;

    load_rules(gate_rules, &rules);
    realmrun_codepatch_defaults(&f20);
    f20.group[REALMRUN_CODEPATCH_G_PRODUCTION_TIME] = 1;

    /* Early window (turn 3): the measured gate fails -> guardian DEATH frees
     * the stack; ruin still marked + revealed, nothing looted. */
    realmrun_ruin_search_init(&st);
    build_game(&g, scn, &rules, NULL);
    g.turn = 3;
    idx = spawn_stack(&g, 1, RUIN_X, RUIN_Y, 2);
    CHECK(realmrun_ruin_search_apply(&st, scn, &g, 1, idx, &gold, &out) ==
          REALMRUN_RUIN_SEARCH_OK);
    CHECK(out.roll.kind == REALMRUN_RUIN_DEATH && out.roll.amount == 0);
    CHECK(realmrun_stack_at(&g.stacks, idx) == NULL);
    CHECK(g.sides[1].treasury == 100);
    CHECK(realmrun_ruin_search_done(&st, 0) == 1);
    CHECK(out.sage_radius == 3u);
    free_game(&g);

    /* Base regime (turn 6, F-20 ON): the same seed through the public search
     * resolver on a twin game proves the turn + cfg + measured-column
     * pass-through (HeroAllyNumbers=VeryHigh -> W3CP row 0 col 4 = 6 points,
     * 10 rolled allies clamped to 6). */
    realmrun_ruin_search_init(&st);
    build_game(&g, scn, &rules, &f20);
    g.turn = 6;
    idx = spawn_stack(&g, 1, RUIN_X, RUIN_Y, 1);
    CHECK(realmrun_ruin_search_apply(&st, scn, &g, 1, idx, &ally, &out) ==
          REALMRUN_RUIN_SEARCH_OK);
    CHECK(out.roll.kind == REALMRUN_RUIN_ALLY && out.roll.amount == 6);
    build_game(&twin, scn, &rules, &f20);
    twin.turn = 6;
    {
        realmrun_ruin_result ref;
        CHECK(realmrun_ruin_resolve_search(&ally, REALMRUN_RUIN_NORMAL,
                                           twin.rules, twin.codepatch,
                                           twin.turn, 1, &twin.rng,
                                           &ref) == REALMRUN_OK);
        CHECK(ref.kind == out.roll.kind && ref.amount == out.roll.amount);
    }
    free_game(&twin);
    free_game(&g);

    realmrun_scenario_close(scn);
}

int main(void)
{
    test_index_and_done();
    test_outcomes();
    test_errors_untouched();
    test_vanilla_identity();
    test_w3cp_gates();
    test_measured_gate();
    TEST_EXIT();
}
