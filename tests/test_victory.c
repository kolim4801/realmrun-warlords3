/* SPDX-License-Identifier: GPL-3.0-or-later */
/* P1-VICTORY tests: the built-in alternative victory conditions (turn limit,
 * gold amount, city share, victory points) on realmrun_victory_builtin, the
 * default last-side-standing behaviour, the RRGS v5 save round-trip of the
 * condition (plus the exact-save-buffer regression for the v4 vector_to
 * sizing), and the setup-screen victory preset cycler. Condition parameters
 * and tie-breaks are the documented realmrun-own (?) engine choices, NOT
 * original Warlords balance numbers. */
#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE
#include "test_util.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/core/city.h"
#include "../src/core/fog.h"
#include "../src/core/game.h"
#include "../src/core/scenario.h"
#include "../src/ui/setup_screen.h"

static void put_u16le(uint8_t *buf, size_t off, uint16_t v)
{
    buf[off + 0] = (uint8_t)(v & 0xFF);
    buf[off + 1] = (uint8_t)(v >> 8);
}

static void make_city(realmrun_city *c, int side, uint8_t income)
{
    uint8_t r[REALMRUN_CITY_STRIDE];
    memset(r, 0, sizeof(r));
    put_u16le(r, REALMRUN_CITY_X, 1);
    put_u16le(r, REALMRUN_CITY_Y, 1);
    r[REALMRUN_CITY_OFF_DEFENCE] = 100;
    r[REALMRUN_CITY_OFF_LEVEL]   = 1;
    r[REALMRUN_CITY_OFF_INCOME]  = income;
    r[REALMRUN_CITY_OFF_OWNER]   = (uint8_t)side;
    CHECK(realmrun_city_from_record(r, "V", 1, 1, c) == REALMRUN_OK);
}

/* Minimal caller-owned game: sides 1..2 active, 2 cities (side 1 income 30,
 * side 2 income 25), builtin victory hook with the NULL-user fallback. */
static realmrun_game *make_game(void)
{
    realmrun_game *g = calloc(1, sizeof(*g));
    CHECK(g != NULL);
    g->side_count = REALMRUN_GAME_MAX_SIDES;
    g->current = 1;
    g->sides[1].active = 1;
    g->sides[2].active = 1;
    g->sides[1].treasury = 100;
    g->sides[2].treasury = 100;
    make_city(&g->cities.cities[0], 1, 30);
    make_city(&g->cities.cities[1], 2, 25);
    g->cities.count = 2;
    g->victory = realmrun_victory_builtin;
    g->victory_user = NULL; /* builtin falls back to &g->victory_cond */
    return g;
}

static void test_last_side_default(void)
{
    realmrun_game *g = make_game();
    memset(&g->victory_cond, 0, sizeof(g->victory_cond));
    CHECK(realmrun_game_winner(g) < 0); /* two sides alive */
    g->sides[2].active = 0;
    CHECK(realmrun_game_winner(g) == 1);
    free(g);
}

static void test_turn_limit(void)
{
    realmrun_game *g = make_game();
    g->victory_cond.type = REALMRUN_VICTORY_TURN_LIMIT;
    g->victory_cond.turn_limit = 10;
    g->turn = 10;
    CHECK(realmrun_game_winner(g) < 0); /* limit inclusive */
    g->turn = 11;
    /* city tie 1:1 -> treasury tie -> lowest id wins */
    CHECK(realmrun_game_winner(g) == 1);
    g->sides[2].treasury = 500; /* treasury tie-break */
    CHECK(realmrun_game_winner(g) == 2);
    g->sides[1].treasury = 500;
    g->cities.cities[1].side = 1; /* city majority beats treasury */
    CHECK(realmrun_game_winner(g) == 1);
    g->victory_cond.turn_limit = 0; /* param 0 => condition inert */
    CHECK(realmrun_game_winner(g) < 0);
    free(g);
}

static void test_gold(void)
{
    realmrun_game *g = make_game();
    g->victory_cond.type = REALMRUN_VICTORY_GOLD;
    g->victory_cond.gold_amount = 200;
    CHECK(realmrun_game_winner(g) < 0);
    g->sides[2].treasury = 200; /* >= target, checked in side order */
    CHECK(realmrun_game_winner(g) == 2);
    g->sides[1].treasury = 250;
    CHECK(realmrun_game_winner(g) == 1);
    free(g);
}

static void test_cities_pct(void)
{
    realmrun_game *g = make_game();
    g->victory_cond.type = REALMRUN_VICTORY_CITIES_PCT;
    g->victory_cond.cities_pct = 60; /* ceil(2*0.6) = 2 of 2 cities */
    CHECK(realmrun_game_winner(g) < 0);
    g->cities.cities[1].side = 1;
    CHECK(realmrun_game_winner(g) == 1);
    g->victory_cond.cities_pct = 50; /* ceil(2*0.5) = 1 city suffices */
    g->cities.cities[1].side = 2;
    CHECK(realmrun_game_winner(g) == 1);
    free(g);
}

static void test_points(void)
{
    realmrun_game *g = make_game();
    g->victory_cond.type = REALMRUN_VICTORY_POINTS;
    CHECK(realmrun_game_side_points(g, 1) == 30);
    CHECK(realmrun_game_side_points(g, 2) == 25);
    g->victory_cond.points_amount = 31;
    CHECK(realmrun_game_winner(g) < 0);
    g->victory_cond.points_amount = 30;
    CHECK(realmrun_game_winner(g) == 1);
    free(g);
}

/* Exact-size save (v4 vector_to sizing regression) + RRGS v5 condition
 * round-trip through realmrun_game_load. */
static void test_save_roundtrip(void)
{
    realmrun_game *g = make_game();
    g->victory_cond.type = REALMRUN_VICTORY_GOLD;
    g->victory_cond.gold_amount = 7777;
    g->cities.cities[0].vector_to = 1; /* v4 per-city route field */
    CHECK(realmrun_fog_init(&g->fog, g->side_count, 4, 4) == REALMRUN_OK);

    size_t sz = realmrun_game_save_size(g);
    uint8_t *buf = malloc(sz);
    size_t out_len = 0;
    CHECK(buf != NULL);
    CHECK(realmrun_game_save(g, buf, sz, &out_len) == REALMRUN_OK);
    CHECK(out_len == sz); /* exact buffer, no overrun */

    realmrun_map map;
    memset(&map, 0, sizeof(map));
    map.width = 4;
    map.height = 4;
    realmrun_game_config cfg;
    memset(&cfg, 0, sizeof(cfg));

    realmrun_game *g2 = calloc(1, sizeof(*g2));
    CHECK(g2 != NULL);
    CHECK(realmrun_game_load(g2, buf, out_len, &map, &cfg) == REALMRUN_OK);
    CHECK(g2->victory_cond.type == REALMRUN_VICTORY_GOLD);
    CHECK(g2->victory_cond.gold_amount == 7777);
    CHECK(g2->victory == realmrun_victory_builtin); /* hook re-installed */
    g2->sides[1].treasury = 7777;
    CHECK(realmrun_game_winner(g2) == 1); /* condition live after load */
    CHECK(g2->cities.cities[0].vector_to == 1);

    realmrun_game_free(g2);
    free(g2);
    free(buf);
    realmrun_fog_free(&g->fog);
    free(g);
}

static void test_setup_victory(void)
{
    realmrun_setup_screen s;
    memset(&s, 0, sizeof(s));
    realmrun_setup_set_victory(&s, 1, 0); /* preset defaults */
    CHECK(s.victory_preset == 1 && s.victory_param == 30);
    realmrun_setup_cycle_victory(&s, 1);
    CHECK(s.victory_preset == 2 && s.victory_param == 10000);
    realmrun_setup_cycle_victory(&s, -1);
    CHECK(s.victory_preset == 1 && s.victory_param == 30);
    realmrun_setup_set_victory(&s, 99, -5); /* clamps */
    CHECK(s.victory_preset == 4 && s.victory_param == 500);
    realmrun_setup_cycle_victory(&s, 1); /* wraps to default */
    CHECK(s.victory_preset == 0 && s.victory_param == 0);
    realmrun_setup_set_victory(&s, 3, 75); /* explicit param kept */
    CHECK(s.victory_preset == 3 && s.victory_param == 75);
}

int main(void)
{
    test_last_side_default();
    test_turn_limit();
    test_gold();
    test_cities_pct();
    test_points();
    test_save_roundtrip();
    test_setup_victory();
    printf("test_victory: %d failure(s)\n", g_test_failures);
    TEST_EXIT();
}
