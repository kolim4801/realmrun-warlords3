/* SPDX-License-Identifier: GPL-3.0-or-later */
/* P1-CITY-OPS tests: city level upgrade, production-slot purchase, vectoring
 * and the capture dispositions occupy / pillage / sack (FORMATS.md S-M4-02
 * "Production choices, city upgrades, raze/rebuild & vectoring" + "Capture
 * disposition"), on the city.{c,h} ops and their game.{c,h} treasury wiring.
 * All fixtures synthetic (built via realmrun_city_from_record recipes); the
 * (?) engine choices (pillage/sack income penalty, sack multiplier, slot
 * price, fallback upgrade cost) are the documented invented placeholders,
 * NOT original Warlords balance numbers. */
#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE
#include "test_util.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/core/city.h"
#include "../src/core/game.h"
#include "../src/core/rules.h"
#include "../src/core/stack.h"

static void put_u16le(uint8_t *buf, size_t off, uint16_t v)
{
    buf[off + 0] = (uint8_t)(v & 0xFF);
    buf[off + 1] = (uint8_t)(v >> 8);
}

/* One 208-byte synthetic CITY record with economy fields + packed prod tags. */
static void make_city(realmrun_city *c, const char *name, uint16_t x, uint16_t y,
                      int side, uint8_t level, uint8_t income,
                      const char *const *tags, int ntags)
{
    uint8_t r[REALMRUN_CITY_STRIDE];
    memset(r, 0, sizeof(r));
    put_u16le(r, REALMRUN_CITY_X, x);
    put_u16le(r, REALMRUN_CITY_Y, y);
    r[REALMRUN_CITY_OFF_DEFENCE] = 100;
    r[REALMRUN_CITY_OFF_LEVEL]   = level;
    r[REALMRUN_CITY_OFF_INCOME]  = income;
    r[REALMRUN_CITY_OFF_STYLE]   = 0;
    r[REALMRUN_CITY_OFF_OWNER]   = (uint8_t)side;
    size_t off = REALMRUN_CITY_OFF_PROD;
    for (int i = 0; i < ntags; i++) {
        memcpy(r + off, tags[i], strlen(tags[i]));
        off += strlen(tags[i]) + 1;
    }
    CHECK(realmrun_city_from_record(r, name, x, y, c) == REALMRUN_OK);
}

/* A minimal caller-owned game: sides 1..2 active, two cities, no scenario. */
static realmrun_game *make_game(realmrun_city *a, realmrun_city *b)
{
    realmrun_game *g = calloc(1, sizeof(*g));
    CHECK(g != NULL);
    g->side_count = 3;
    g->current = 1;
    g->turn = 1;
    for (int s = 0; s < 3; s++) {
        g->sides[s].active = (s >= 1);
        g->sides[s].treasury = 100;
    }
    g->cities.count = 2;
    g->cities.cities[0] = *a;
    g->cities.cities[1] = *b;
    return g;
}

/* ------------------------------------------------------------------ */
/* city.c ops                                                           */
/* ------------------------------------------------------------------ */

static void test_pillage_sack(void)
{
    realmrun_city c;
    make_city(&c, "T", 0, 0, 1, 2, 25, NULL, 0);

    realmrun_city_pillage(&c);
    CHECK(c.income == 12); /* (?) halve, floor */
    realmrun_city_pillage(&c);
    CHECK(c.income == 6);  /* cumulative */
    realmrun_city_pillage(NULL); /* no-op */

    realmrun_city s;
    make_city(&s, "S", 0, 0, 1, 1, 25, NULL, 0);
    int32_t gold = -1;
    realmrun_city_sack(&s, &gold);
    CHECK(gold == 25 * REALMRUN_CITY_SACK_INCOME_MULT); /* windfall first */
    CHECK(s.income == 12);                              /* then the penalty */
    realmrun_city_sack(NULL, &gold);
    CHECK(gold == 0);
}

static void test_upgrade(void)
{
    realmrun_city c;
    make_city(&c, "T", 0, 0, 1, 1, 10, NULL, 0);
    realmrun_city_upgrade(&c);
    CHECK(c.level == 2);
    realmrun_city_upgrade(&c);
    CHECK(c.level == 3);
    realmrun_city_upgrade(&c);
    CHECK(c.level == 3); /* max tier: no-op */

    realmrun_city r;
    make_city(&r, "R", 0, 0, 0, 0, 0, NULL, 0);
    realmrun_city_upgrade(&r);
    CHECK(r.level == 0); /* ruin sites cannot upgrade */
    realmrun_city_upgrade(NULL);
}

static void test_buy_prod_slot(void)
{
    const char *tags[] = {"foot", "rider"};
    realmrun_city c;
    make_city(&c, "T", 0, 0, 1, 1, 10, tags, 2);

    CHECK(realmrun_city_buy_prod_slot(&c, "knight") == REALMRUN_OK);
    CHECK(c.prod_count == 3 && strcmp(c.prod[2], "knight") == 0);
    CHECK(realmrun_city_buy_prod_slot(&c, "foot") == REALMRUN_E_INVALID); /* dup */
    CHECK(c.prod_count == 3);
    CHECK(realmrun_city_buy_prod_slot(&c, "bowman") == REALMRUN_OK);
    CHECK(c.prod_count == 4);
    CHECK(realmrun_city_buy_prod_slot(&c, "pike") == REALMRUN_E_INVALID); /* full */
    CHECK(realmrun_city_buy_prod_slot(&c, "") == REALMRUN_E_INVALID);
    CHECK(realmrun_city_buy_prod_slot(NULL, "x") == REALMRUN_E_INVALID);
}

static void test_vector(void)
{
    const char *tags[] = {"foot"};
    realmrun_city a, b;
    make_city(&a, "A", 0, 0, 1, 1, 10, tags, 1);
    make_city(&b, "B", 5, 5, 1, 1, 10, tags, 1);
    realmrun_city_table t;
    memset(&t, 0, sizeof(t));
    t.count = 2;
    t.cities[0] = a;
    t.cities[1] = b;

    CHECK(a.vector_to == -1); /* parsed cities start unrouted */
    CHECK(realmrun_city_set_vector(&t, 0, 1) == REALMRUN_OK);
    CHECK(t.cities[0].vector_to == 1);
    CHECK(realmrun_city_set_vector(&t, 0, 0) == REALMRUN_E_INVALID); /* self */
    CHECK(realmrun_city_set_vector(&t, 0, 5) == REALMRUN_E_INVALID); /* range */
    CHECK(realmrun_city_set_vector(NULL, 0, 1) == REALMRUN_E_INVALID);

    t.cities[1].side = 2; /* destination lost to another side */
    CHECK(realmrun_city_set_vector(&t, 0, 1) == REALMRUN_E_INVALID);
    t.cities[1].side = 0; /* neutral destination */
    CHECK(realmrun_city_set_vector(&t, 0, 1) == REALMRUN_E_INVALID);
    t.cities[1].side = 1;
    CHECK(realmrun_city_set_vector(&t, 0, -1) == REALMRUN_OK); /* clear */
    CHECK(t.cities[0].vector_to == -1);

    CHECK(realmrun_city_set_vector(&t, 0, 1) == REALMRUN_OK);
    realmrun_city_capture(&t.cities[0], 2); /* conquest resets the route */
    CHECK(t.cities[0].vector_to == -1);
}

static void test_spawn_vectored(void)
{
    const char *tags[] = {"foot"};
    realmrun_city a, b;
    make_city(&a, "A", 0, 0, 1, 1, 10, tags, 1);
    make_city(&b, "B", 5, 5, 1, 1, 10, tags, 1);
    CHECK(realmrun_city_select(&a, 0, NULL, NULL) == REALMRUN_OK);

    realmrun_stack_pool pool;
    memset(&pool, 0, sizeof(pool));
    int idx = realmrun_city_spawn_vectored(&a, &b, &pool, NULL, NULL, NULL);
    CHECK(idx >= 0);
    realmrun_stack *s = realmrun_stack_at(&pool, idx);
    CHECK(s && s->used && s->side == 1 && s->x == 5 && s->y == 5);
    CHECK(s->count == 1);

    /* NULL dest: identical to the home-tile spawn. */
    int idx2 = realmrun_city_spawn_vectored(&a, NULL, &pool, NULL, NULL, NULL);
    CHECK(idx2 >= 0);
    realmrun_stack *s2 = realmrun_stack_at(&pool, idx2);
    CHECK(s2 && s2->x == 0 && s2->y == 0);
}

/* ------------------------------------------------------------------ */
/* game.c treasury wiring                                               */
/* ------------------------------------------------------------------ */

static void test_game_upgrade(void)
{
    realmrun_city a, b;
    make_city(&a, "A", 0, 0, 1, 1, 10, NULL, 0);
    make_city(&b, "B", 5, 5, 2, 1, 10, NULL, 0);
    realmrun_game *g = make_game(&a, &b);

    /* No .rul attached: the documented invented fallback is charged. */
    CHECK(realmrun_game_upgrade_city(g, 0) == REALMRUN_OK);
    CHECK(g->cities.cities[0].level == 2);
    CHECK(g->sides[1].treasury == 100 - REALMRUN_GAME_UPGRADE_COST_FALLBACK);

    /* Attached .rul with a loaded [BUILDING] BuildLevel3 drives the cost. */
    realmrun_rules rules;
    memset(&rules, 0, sizeof(rules));
    rules.building.buildlevel3.status = REALMRUN_RULE_OK;
    rules.building.buildlevel3.v.integer = 25;
    g->rules = &rules;
    CHECK(realmrun_game_upgrade_city(g, 0) == REALMRUN_OK);
    CHECK(g->cities.cities[0].level == 3);
    CHECK(g->sides[1].treasury == 60 - 25);

    /* A negative .rul integer must not mint gold: clamp to the fallback. */
    realmrun_city n;
    make_city(&n, "N", 9, 9, 1, 2, 10, NULL, 0);
    g->cities.cities[0] = n;
    rules.building.buildlevel3.v.integer = -1;
    g->sides[1].treasury = 100;
    CHECK(realmrun_game_upgrade_city(g, 0) == REALMRUN_OK);
    CHECK(g->cities.cities[0].level == 3);
    CHECK(g->sides[1].treasury == 100 - REALMRUN_GAME_UPGRADE_COST_FALLBACK);

    CHECK(realmrun_game_upgrade_city(g, 0) == REALMRUN_E_INVALID); /* max tier */
    CHECK(g->sides[1].treasury == 100 - REALMRUN_GAME_UPGRADE_COST_FALLBACK);

    /* Too poor: rejected, nothing charged, no partial state. */
    realmrun_city poor;
    make_city(&poor, "P", 9, 9, 2, 2, 10, NULL, 0);
    g->cities.cities[1] = poor;
    g->sides[2].treasury = 5;
    CHECK(realmrun_game_upgrade_city(g, 1) == REALMRUN_E_INVALID);
    CHECK(g->cities.cities[1].level == 2 && g->sides[2].treasury == 5);

    CHECK(realmrun_game_upgrade_city(g, 7) == REALMRUN_E_INVALID);
    CHECK(realmrun_game_upgrade_city(NULL, 0) == REALMRUN_E_INVALID);
    free(g);
}

static void test_game_buy_slot(void)
{
    const char *tags[] = {"foot"};
    realmrun_city a, b;
    make_city(&a, "A", 0, 0, 1, 1, 10, tags, 1);
    make_city(&b, "B", 5, 5, 2, 1, 10, tags, 1);
    realmrun_game *g = make_game(&a, &b);

    CHECK(realmrun_game_buy_prod_slot(g, 0, "rider") == REALMRUN_OK);
    CHECK(g->cities.cities[0].prod_count == 2);
    CHECK(g->sides[1].treasury == 100 - REALMRUN_GAME_PROD_SLOT_COST);

    CHECK(realmrun_game_buy_prod_slot(g, 0, "foot") == REALMRUN_E_INVALID);
    CHECK(g->sides[1].treasury == 100 - REALMRUN_GAME_PROD_SLOT_COST); /* no charge */

    g->sides[1].treasury = 2;
    CHECK(realmrun_game_buy_prod_slot(g, 0, "pikes") == REALMRUN_E_INVALID);
    CHECK(g->cities.cities[0].prod_count == 2);
    CHECK(realmrun_game_buy_prod_slot(NULL, 0, "x") == REALMRUN_E_INVALID);
    free(g);
}

static void test_game_vector(void)
{
    const char *tags[] = {"foot"};
    realmrun_city a, b;
    make_city(&a, "A", 0, 0, 1, 1, 10, tags, 1);
    make_city(&b, "B", 5, 5, 2, 1, 10, tags, 1);
    realmrun_game *g = make_game(&a, &b);

    CHECK(realmrun_game_set_vector(g, 0, 1) == REALMRUN_E_INVALID); /* other side */
    g->cities.cities[1].side = 1;
    CHECK(realmrun_game_set_vector(g, 0, 1) == REALMRUN_OK);
    CHECK(g->cities.cities[0].vector_to == 1);
    CHECK(realmrun_game_set_vector(g, 0, -1) == REALMRUN_OK);
    CHECK(realmrun_game_set_vector(NULL, 0, 1) == REALMRUN_E_INVALID);
    free(g);
}

static void test_game_capture_disposition(void)
{
    const char *tags[] = {"foot"};
    realmrun_city a, b;
    make_city(&a, "A", 0, 0, 1, 1, 10, tags, 1);
    make_city(&b, "B", 5, 5, 2, 2, 20, tags, 1);
    realmrun_game *g = make_game(&a, &b);
    CHECK(realmrun_game_select_production(g, 1, 0) == REALMRUN_OK);
    g->cities.cities[1].vector_to = 0;

    /* SACK: windfall 2x20 into the new owner's treasury, income halved,
     * production + route reset, conquest journaled with the previous owner. */
    int32_t wind = -1;
    CHECK(realmrun_game_capture_city_disposition(g, 1, 1, REALMRUN_CAPTURE_SACK,
                                                 &wind) == REALMRUN_OK);
    CHECK(wind == 40);
    CHECK(g->sides[1].treasury == 140);
    CHECK(g->cities.cities[1].income == 10);
    CHECK(g->cities.cities[1].side == 1);
    CHECK(g->cities.cities[1].selected == -1);
    CHECK(g->cities.cities[1].vector_to == -1);
    realmrun_conquest q;
    CHECK(realmrun_game_last_conquest(g, &q) == 1);
    CHECK(q.prev_owner == 2 && q.new_owner == 1 && q.city_index == 1);
    CHECK(q.level == 2);

    /* PILLAGE: income penalty only, no windfall. */
    g->cities.cities[1].side = 2;
    g->cities.cities[1].income = 20;
    wind = -1;
    CHECK(realmrun_game_capture_city_disposition(g, 1, 1, REALMRUN_CAPTURE_PILLAGE,
                                                 &wind) == REALMRUN_OK);
    CHECK(wind == 0);
    CHECK(g->sides[1].treasury == 140);
    CHECK(g->cities.cities[1].income == 10);

    /* OCCUPY: plain transfer, income untouched. */
    g->cities.cities[1].side = 2;
    g->cities.cities[1].income = 20;
    CHECK(realmrun_game_capture_city_disposition(g, 1, 1, REALMRUN_CAPTURE_OCCUPY,
                                                 &wind) == REALMRUN_OK);
    CHECK(g->cities.cities[1].income == 20);

    CHECK(realmrun_game_capture_city_disposition(
              g, 1, 1, (realmrun_capture_disposition)9, &wind) == REALMRUN_E_INVALID);
    CHECK(realmrun_game_capture_city_disposition(g, 9, 1,
                                                 REALMRUN_CAPTURE_SACK,
                                                 &wind) == REALMRUN_E_INVALID);
    CHECK(realmrun_game_capture_city_disposition(NULL, 0, 1,
                                                 REALMRUN_CAPTURE_SACK,
                                                 &wind) == REALMRUN_E_INVALID);
    free(g);
}

static void test_vectored_delivery(void)
{
    const char *tags[] = {"foot"};
    realmrun_city a, b;
    make_city(&a, "A", 0, 0, 1, 1, 10, tags, 1);
    make_city(&b, "B", 5, 5, 1, 1, 10, tags, 1);
    realmrun_game *g = make_game(&a, &b);
    CHECK(realmrun_game_select_production(g, 0, 0) == REALMRUN_OK);
    CHECK(realmrun_game_set_vector(g, 0, 1) == REALMRUN_OK);

    /* Two begin-turns walk the neutral 2-turn build down; the unit must be
     * delivered on the VECTORED tile (5,5), not the producing city tile. */
    realmrun_game_begin_turn(g);
    CHECK(g->cities.cities[0].turns_left == 1);
    realmrun_game_begin_turn(g);
    int found = 0;
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, i);
        if (s && s->used && s->count > 0 && s->side == 1) {
            CHECK(s->x == 5 && s->y == 5);
            found = 1;
        }
    }
    CHECK(found == 1);
    CHECK(g->cities.cities[0].turns_left == 2); /* continuous production */
    /* 2 cities x 2 turns x 10 income, minus the one delivered unit (10). */
    CHECK(g->sides[1].treasury == 100 + 20 + 20 - 10);
    free(g);
}

static void test_vector_transit(void)
{
    realmrun_city a, b;
    make_city(&a, "A", 0, 0, 1, 1, 10, NULL, 0);
    make_city(&b, "B", 5, 5, 1, 1, 10, NULL, 0);
    realmrun_game *g = make_game(&a, &b);
    const realmrun_unit unit = {.kind = 3, .move_max = 7};
    CHECK(realmrun_game_enqueue_vector(g, 0, 1, unit, REALMRUN_MOVE_LAND, 2)
          == REALMRUN_OK);

    realmrun_game_begin_turn(g);
    CHECK(g->vector_queue[0].active == 1);
    CHECK(g->vector_queue[0].turns_left == 1);
    for (int i = 0; i < REALMRUN_STACK_POOL; i++)
        CHECK(realmrun_stack_at_const(&g->stacks, i) == NULL);

    realmrun_game_begin_turn(g);
    CHECK(g->vector_queue[0].active == 0);
    int delivered = 0;
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, i);
        if (!s || s->side != b.side || s->x != b.x || s->y != b.y)
            continue;
        CHECK(s->count == 1);
        CHECK(s->units[0].kind == unit.kind);
        CHECK(s->units[0].move_max == unit.move_max);
        delivered++;
    }
    CHECK(delivered == 1);
    free(g);
}

static void test_game_rebuild_city(void)
{
    realmrun_city a, b;
    make_city(&a, "A", 0, 0, 1, 2, 20, NULL, 0);
    make_city(&b, "B", 5, 5, REALMRUN_SIDE_NEUTRAL, 2, 20, NULL, 0);
    realmrun_game *g = make_game(&a, &b);
    const int cur = g->current;
    realmrun_city *city = &g->cities.cities[0];
    realmrun_city_raze(city);
    CHECK(city->razed == 1);

    CHECK(REALMRUN_GAME_REBUILD_COST == 200);
    g->sides[cur].treasury = REALMRUN_GAME_REBUILD_COST;
    g->sides[2].treasury = REALMRUN_GAME_REBUILD_COST;
    CHECK(realmrun_game_rebuild_city(g, 0, cur) == REALMRUN_E_INVALID);

    const realmrun_unit unit = {.kind = 1, .move_max = 7};
    int friendly = realmrun_stack_spawn(&g->stacks, cur, 0, 0, REALMRUN_MOVE_LAND);
    CHECK(realmrun_stack_add_unit(realmrun_stack_at(&g->stacks, friendly), unit)
          == REALMRUN_OK);
    CHECK(realmrun_game_rebuild_city(g, 0, 2) == REALMRUN_E_INVALID);
    /* Give side 2 sole occupancy to isolate the current-side check. */
    g->stacks.stacks[friendly].side = 2;
    CHECK(realmrun_game_rebuild_city(g, 0, 2) == REALMRUN_E_INVALID);
    g->stacks.stacks[friendly].side = cur;

    int foreign = realmrun_stack_spawn(&g->stacks, 2, 1, 1, REALMRUN_MOVE_LAND);
    CHECK(realmrun_stack_add_unit(realmrun_stack_at(&g->stacks, foreign), unit)
          == REALMRUN_OK);
    CHECK(realmrun_game_rebuild_city(g, 0, cur) == REALMRUN_E_INVALID);
    realmrun_stack_free(&g->stacks, foreign);

    int naval = realmrun_stack_spawn(&g->stacks, cur, 1, 0, REALMRUN_MOVE_NAVAL);
    CHECK(realmrun_stack_add_unit(realmrun_stack_at(&g->stacks, naval), unit)
          == REALMRUN_OK);
    CHECK(realmrun_game_rebuild_city(g, 0, cur) == REALMRUN_E_INVALID);
    CHECK(city->razed == 1);
    CHECK(g->sides[cur].treasury == REALMRUN_GAME_REBUILD_COST);
    realmrun_stack_free(&g->stacks, naval);

    g->sides[cur].treasury = REALMRUN_GAME_REBUILD_COST - 1;
    CHECK(realmrun_game_rebuild_city(g, 0, cur) == REALMRUN_E_INVALID);
    CHECK(g->sides[cur].treasury == REALMRUN_GAME_REBUILD_COST - 1);
    CHECK(city->razed == 1);
    CHECK(city->side == REALMRUN_SIDE_NEUTRAL);

    g->sides[cur].treasury = REALMRUN_GAME_REBUILD_COST;
    CHECK(realmrun_game_rebuild_city(g, 0, cur) == REALMRUN_OK);
    CHECK(g->sides[cur].treasury == 0);
    CHECK(city->razed == 0);
    CHECK(city->side == cur);
    CHECK(city->level == 1);
    CHECK(city->defence == 100);
    CHECK(city->income == 15);
    CHECK(city->prod_count >= 1);

    const realmrun_arm arms[] = {
        {.id = "cutter", .type_name = "ship"},
        {.id = "foot"},
    };
    g->arms = arms;
    g->arm_count = sizeof(arms) / sizeof(arms[0]);
    realmrun_city_raze(city);
    g->sides[cur].treasury = REALMRUN_GAME_REBUILD_COST;
    CHECK(realmrun_game_rebuild_city(g, 0, cur) == REALMRUN_OK);
    CHECK(strcmp(city->prod[0], "foot") == 0);
    free(g);
}

static void test_game_upgrade_walls(void)
{
    realmrun_city a, b;
    make_city(&a, "A", 0, 0, 1, 1, 10, NULL, 0);
    make_city(&b, "B", 5, 5, 2, 1, 10, NULL, 0);
    realmrun_game *g = make_game(&a, &b);
    const int cur = g->current;
    const realmrun_city *city = &g->cities.cities[0];
    CHECK(REALMRUN_GAME_WALL_UPGRADE_COST == 100);
    g->sides[cur].treasury = 3 * REALMRUN_GAME_WALL_UPGRADE_COST;

    CHECK(cur == 1);
    g->sides[2].treasury = REALMRUN_GAME_WALL_UPGRADE_COST;
    CHECK(realmrun_game_upgrade_walls(g, 1) == REALMRUN_E_INVALID);
    CHECK(g->sides[2].treasury == REALMRUN_GAME_WALL_UPGRADE_COST);
    CHECK(g->cities.cities[1].defence == b.defence);

    CHECK(city->defence == 100);
    g->sides[cur].active = 0;
    CHECK(realmrun_game_upgrade_walls(g, 0) == REALMRUN_E_INVALID);
    CHECK(g->sides[cur].treasury == 3 * REALMRUN_GAME_WALL_UPGRADE_COST);
    CHECK(city->defence == 100);
    g->sides[cur].active = 1;
    CHECK(realmrun_game_upgrade_walls(g, 0) == REALMRUN_OK);
    CHECK(city->defence == 200);
    CHECK(g->sides[cur].treasury == 2 * REALMRUN_GAME_WALL_UPGRADE_COST);
    CHECK(realmrun_game_upgrade_walls(g, 0) == REALMRUN_OK);
    CHECK(city->defence == 255);
    CHECK(g->sides[cur].treasury == REALMRUN_GAME_WALL_UPGRADE_COST);
    CHECK(realmrun_game_upgrade_walls(g, 0) == REALMRUN_E_INVALID);
    CHECK(city->defence == 255);
    CHECK(g->sides[cur].treasury == REALMRUN_GAME_WALL_UPGRADE_COST);
    free(g);
}

static void test_game_raze_city(void)
{
    const char *tags[] = {"foot"};
    realmrun_city a, b;
    make_city(&a, "A", 0, 0, 1, 1, 10, tags, 1);
    make_city(&b, "B", 5, 5, 2, 2, 20, tags, 1);
    realmrun_game *g = make_game(&a, &b);
    CHECK(realmrun_game_select_production(g, 0, 0) == REALMRUN_OK);
    CHECK(realmrun_game_select_production(g, 1, 0) == REALMRUN_OK);
    g->cities.cities[1].side = 1;
    CHECK(realmrun_game_set_vector(g, 0, 1) == REALMRUN_OK);
    g->cities.cities[1].side = 2;

    int32_t wind = -1;
    CHECK(realmrun_game_capture_city_disposition(g, 1, 1, REALMRUN_CAPTURE_RAZE,
                                                 &wind) == REALMRUN_OK);
    CHECK(wind == 40);
    CHECK(g->sides[1].treasury == 140);
    CHECK(g->cities.cities[1].razed == 1);
    CHECK(g->cities.cities[1].side == REALMRUN_SIDE_NEUTRAL);
    CHECK(g->cities.cities[1].level == 0);
    CHECK(g->cities.cities[1].income == 0);
    CHECK(g->cities.cities[1].prod_count == 0);
    CHECK(g->cities.cities[1].selected == -1);
    CHECK(g->cities.cities[1].vector_to == -1);
    CHECK(g->cities.cities[0].vector_to == -1); /* inbound vector cleared */

    realmrun_conquest q;
    CHECK(realmrun_game_last_conquest(g, &q) == 1);
    CHECK(q.prev_owner == 2 && q.new_owner == 1 && q.city_index == 1);

    /* Razed site stays dead permanently: rejected for capture/prod/upgrade/income. */
    CHECK(realmrun_city_tick(&g->cities.cities[1]) == 0);
    CHECK(realmrun_city_income_scaled(&g->cities.cities[1], NULL) == 0);
    CHECK(realmrun_game_capture_city(g, 1, 1) == REALMRUN_E_INVALID);
    CHECK(realmrun_game_capture_city_disposition(
              g, 1, 1, REALMRUN_CAPTURE_OCCUPY, &wind) == REALMRUN_E_INVALID);
    CHECK(realmrun_game_select_production(g, 1, 0) == REALMRUN_E_INVALID);
    CHECK(realmrun_game_buy_prod_slot(g, 1, "rider") == REALMRUN_E_INVALID);
    CHECK(realmrun_game_upgrade_city(g, 1) == REALMRUN_E_INVALID);
    free(g);
}

int main(void)
{
    test_pillage_sack();
    test_upgrade();
    test_buy_prod_slot();
    test_vector();
    test_spawn_vectored();
    test_game_upgrade();
    test_game_buy_slot();
    test_game_vector();
    test_game_capture_disposition();
    test_game_raze_city();
    test_vectored_delivery();
    test_vector_transit();
    test_game_rebuild_city();
    test_game_upgrade_walls();
    TEST_EXIT();
}
