/* SPDX-License-Identifier: GPL-3.0-or-later */
/* P2-NAVAL-EMBARK-UI tests: the explicit embark/debark state flips. Synthetic
 * scenario (MAP + CITY + SIDES per the S-M4-01d fixture recipe, no game bytes)
 * with a friendly port city next to open water and an enemy port across the
 * bay; a synthetic cost table (land 2 / naval 2 on water, land impassable on
 * water and vice versa). Covers boarding from the port footprint onto the
 * cheapest adjacent water tile, landing back on the quay, the refusals (no
 * port, no pier, enemy port, 0 MP, wrong move type, occupied pier) and the
 * save/load round-trip of the embarked move_type. */
#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE
#include "test_util.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../src/core/game.h"
#include "../src/core/map_render.h"
#include "../src/core/movement.h"
#include "../src/core/scenario.h"

#define GW 8
#define GH 8
#define GSTRIDE 8
#define GMAP_FILE (REALMRUN_MAP_HEADER + GSTRIDE * GH * REALMRUN_MAP_CELL)

static void put_u16le(uint8_t *buf, size_t off, uint16_t v)
{
    buf[off + 0] = (uint8_t)(v & 0xFF);
    buf[off + 1] = (uint8_t)(v >> 8);
}

/* Water column at x=5, rows 2..5, plus the enemy-pier pocket (7,6)/(7,7).
 * Alpha (side 1, the friendly port) sits at (3,3) with footprint x=3..4 /
 * y=3..4, so (5,3), (5,4) and (5,5) are the pier tiles of footprint tile
 * (4,4). Bravo (side 2, enemy) sits at (5,6) with footprint x=5..6 / y=6..7:
 * the pocket water (7,6)/(7,7) borders ONLY Bravo, never Alpha. */
static void build_map(uint8_t *buf)
{
    memset(buf, 0, GMAP_FILE);
    put_u16le(buf, 0, GW);
    put_u16le(buf, 2, GH);
    put_u16le(buf, 4, GSTRIDE);
    put_u16le(buf, 6, 3);
    put_u16le(buf, 8, GSTRIDE * GH);
    put_u16le(buf, 10, REALMRUN_MAP_MINI_H);
    put_u16le(buf, 12, REALMRUN_MAP_MINI_W);
    for (unsigned y = 2; y <= 5; y++) {
        uint8_t *c = buf + REALMRUN_MAP_HEADER +
                     ((size_t)y * GSTRIDE + 5u) * REALMRUN_MAP_CELL;
        c[REALMRUN_CELL_GRAPHIC] = 1u; /* slot0 class nibble: water */
        c[REALMRUN_CELL_CLASS]   = 1u; /* terrain class: water */
    }
    for (unsigned k = 0; k < 2u; k++) {
        uint8_t *c = buf + REALMRUN_MAP_HEADER +
                     ((size_t)(6u + k) * GSTRIDE + 7u) * REALMRUN_MAP_CELL;
        c[REALMRUN_CELL_GRAPHIC] = 1u;
        c[REALMRUN_CELL_CLASS]   = 1u;
    }
}

static void build_city_record(uint8_t *r, const char *name, uint16_t x,
                              uint16_t y, int side)
{
    memset(r, 0, REALMRUN_CITY_STRIDE);
    if (name) { size_t n = strlen(name); memcpy(r, name, n); }
    put_u16le(r, REALMRUN_CITY_X, x);
    put_u16le(r, REALMRUN_CITY_Y, y);
    r[REALMRUN_CITY_OFF_DEFENCE] = 100;
    r[REALMRUN_CITY_OFF_LEVEL]   = 2;
    r[REALMRUN_CITY_OFF_INCOME]  = 5;
    r[REALMRUN_CITY_OFF_STYLE]   = 0;
    r[REALMRUN_CITY_OFF_OWNER]   = (uint8_t)side;
}

static void write_file(const char *dir, const char *name,
                       const uint8_t *data, size_t len)
{
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    FILE *f = fopen(path, "wb");
    if (!f) { fprintf(stderr, "fixture setup failed: %s\n", path); exit(2); }
    if (len) fwrite(data, 1, len, f);
    fclose(f);
}

static realmrun_scenario *open_fixture(char *dir_out)
{
    const char *tbase = getenv("TMPDIR");
    char tmpl[1024];
    if (!tbase || !*tbase) tbase = "/srv/storage/tmp";
    snprintf(tmpl, sizeof(tmpl), "%s/realmrun-embark-XXXXXX", tbase);
    char *dir = mkdtemp(tmpl);
    CHECK(dir != NULL);
    if (!dir) return NULL;
    strcpy(dir_out, dir);

    uint8_t mapbuf[GMAP_FILE];
    build_map(mapbuf);
    write_file(dir, "MAP.DAT", mapbuf, sizeof(mapbuf));

    const int N = 2;
    size_t clen = 2 + (size_t)N * REALMRUN_CITY_STRIDE;
    uint8_t *city = calloc(1, clen);
    put_u16le(city, 0, (uint16_t)N);
    build_city_record(city + 2 + 0 * REALMRUN_CITY_STRIDE, "Alpha", 3, 3, 1);
    build_city_record(city + 2 + 1 * REALMRUN_CITY_STRIDE, "Bravo", 5, 6, 2);
    write_file(dir, "CITY.DAT", city, clen);
    free(city);

    uint8_t sides[REALMRUN_SIDES_SIZE];
    memset(sides, 0, sizeof(sides));
    sides[1 * REALMRUN_SIDES_RECORD] = 1;
    sides[2 * REALMRUN_SIDES_RECORD] = 1;
    write_file(dir, "SIDES.DAT", sides, sizeof(sides));

    realmrun_scenario *scn = NULL;
    CHECK(realmrun_scenario_open(&scn, dir) == REALMRUN_OK);
    return scn;
}

static void cleanup_fixture(const char *dir)
{
    const char *names[] = {"MAP.DAT", "CITY.DAT", "SIDES.DAT"};
    char path[1024];
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        snprintf(path, sizeof(path), "%s/%s", dir, names[i]);
        unlink(path);
    }
    rmdir(dir);
}

static realmrun_game_config base_cfg(void)
{
    realmrun_game_config cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.seed = 42;
    cfg.start_treasury = 100;
    cfg.lookup = NULL;
    cfg.sight = 0;
    cfg.victory = NULL;
    return cfg;
}

/* land: plain 2, water impassable / naval: water 2, plain impassable /
 * flying: 1 everywhere. */
static void build_costs(realmrun_move_cost_table *t)
{
    memset(t, 0, sizeof(*t));
    for (unsigned c = 0; c < 256u; c++) {
        t->enter[REALMRUN_MOVE_LAND][c]   = REALMRUN_COST_IMPASSABLE;
        t->enter[REALMRUN_MOVE_NAVAL][c]  = REALMRUN_COST_IMPASSABLE;
        t->enter[REALMRUN_MOVE_FLYING][c] = 1u;
    }
    t->enter[REALMRUN_MOVE_LAND][0]  = 2u;
    t->enter[REALMRUN_MOVE_NAVAL][1] = 2u;
    t->road_cost[REALMRUN_MOVE_LAND] = 1u;
}

static int spawn_army(realmrun_game *g, int side, unsigned x, unsigned y,
                      int move_type, uint16_t mp)
{
    int idx = realmrun_stack_spawn(&g->stacks, side, x, y, move_type);
    CHECK(idx >= 0);
    realmrun_stack *s = realmrun_stack_at(&g->stacks, idx);
    realmrun_unit u = {mp, mp, 1u, 0u, 0, 0, 0, 0};
    CHECK(realmrun_stack_add_unit(s, u) == REALMRUN_OK);
    return idx;
}

/* Both cost modes must agree: the fixture writes the water class into the
 * slot0 graphic nibble and the plain class byte alike. */
static void test_embark_debark(const realmrun_scenario *scn, int slot0)
{
    realmrun_game *g = calloc(1, sizeof(*g));
    realmrun_game_config cfg = base_cfg();
    cfg.sight = 1;
    CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);
    realmrun_move_cost_table t;
    build_costs(&t);

    /* Regression coverage for the committed paid-bump rule (src/core/game.c):
     * a hidden enemy on the chosen pier landing tile must NOT cause a free
     * pre-check error or silently reroute around the unseen blocker; embark
     * and debark return REALMRUN_OK, charge 2 MP, stay put, and leave the
     * hidden stack unrevealed. Keep blockers in fog (adjacency reveals an
     * invisible enemy on a visible tile); both ports have other landing tiles. */
    int traveler = spawn_army(g, 1, 4, 4, REALMRUN_MOVE_LAND, 10);
    realmrun_stack *s = realmrun_stack_at(&g->stacks, traveler);
    int hidden = spawn_army(g, 2, 5, 3, REALMRUN_MOVE_NAVAL, 10);
    realmrun_stack *enemy = realmrun_stack_at(&g->stacks, hidden);
    enemy->ench_mask |= REALMRUN_ENCH_INVISIBLE;
    realmrun_fog_begin_turn(&g->fog, 1);
    CHECK(!realmrun_game_stack_visible_to(g, enemy, 1, 0));
    CHECK(realmrun_game_stack_embark(g, &t, slot0, traveler) == REALMRUN_OK);
    CHECK(s->x == 4u && s->y == 4u && s->move_type == REALMRUN_MOVE_LAND);
    CHECK(realmrun_stack_move_points(s) == 8u);
    CHECK(!realmrun_game_stack_visible_to(g, enemy, 1, 0));

    realmrun_stack_free(&g->stacks, hidden);
    CHECK(realmrun_game_stack_embark(g, &t, slot0, traveler) == REALMRUN_OK);
    CHECK(s->x == 5u && s->y == 3u && s->move_type == REALMRUN_MOVE_NAVAL);
    CHECK(realmrun_stack_move_points(s) == 6u);
    hidden = spawn_army(g, 2, 4, 3, REALMRUN_MOVE_LAND, 10);
    enemy = realmrun_stack_at(&g->stacks, hidden);
    enemy->ench_mask |= REALMRUN_ENCH_INVISIBLE;
    realmrun_fog_begin_turn(&g->fog, 1);
    CHECK(!realmrun_game_stack_visible_to(g, enemy, 1, 0));
    CHECK(realmrun_game_stack_debark(g, &t, slot0, traveler) == REALMRUN_OK);
    CHECK(s->x == 5u && s->y == 3u && s->move_type == REALMRUN_MOVE_NAVAL);
    CHECK(realmrun_stack_move_points(s) == 4u);
    CHECK(!realmrun_game_stack_visible_to(g, enemy, 1, 0));
    realmrun_stack_free(&g->stacks, hidden);
    realmrun_stack_free(&g->stacks, traveler);

    /* Board from the Alpha footprint: land stack at (4,4) -> cheapest pier
     * water tile (5,3), NAVAL, 2 MP paid. */
    int a = spawn_army(g, 1, 4, 4, REALMRUN_MOVE_LAND, 10);
    /* Only the land stack sees (3,5), beyond the city and pier sight. */
    realmrun_fog_begin_turn(&g->fog, 1);
    CHECK(!realmrun_fog_visible(&g->fog, 1, 6, 3));
    realmrun_fog_reveal(&g->fog, 1, 4, 4, 1);
    CHECK(realmrun_fog_visible(&g->fog, 1, 3, 5));
    CHECK(realmrun_game_stack_embark(g, &t, slot0, a) == REALMRUN_OK);
    CHECK(!realmrun_fog_visible(&g->fog, 1, 3, 5));
    CHECK(realmrun_fog_visible(&g->fog, 1, 6, 3));
    realmrun_stack *sa = realmrun_stack_at(&g->stacks, a);
    CHECK(sa->move_type == REALMRUN_MOVE_NAVAL);
    CHECK(sa->x == 5u && sa->y == 3u);
    CHECK(realmrun_stack_move_points(sa) == 8u);

    /* Land back at Alpha: NAVAL stack at (5,3) -> quay on the city footprint,
     * LAND again, 2 MP paid (total 6 of 10 left). */
    CHECK(realmrun_fog_visible(&g->fog, 1, 3, 2));
    CHECK(realmrun_fog_visible(&g->fog, 1, 6, 3));
    CHECK(realmrun_game_stack_debark(g, &t, slot0, a) == REALMRUN_OK);
    CHECK(realmrun_fog_visible(&g->fog, 1, 3, 2));
    CHECK(!realmrun_fog_visible(&g->fog, 1, 6, 3));
    CHECK(sa->move_type == REALMRUN_MOVE_LAND);
    CHECK(sa->x >= 3u && sa->x <= 4u && sa->y >= 3u && sa->y <= 4u);
    CHECK(realmrun_stack_move_points(sa) == 6u);

    /* Refusals. */
    CHECK(g->current == 1);
    int opponent = spawn_army(g, 2, 6, 6, REALMRUN_MOVE_LAND, 10);
    const realmrun_stack *os = realmrun_stack_at_const(&g->stacks, opponent);
    CHECK(realmrun_game_stack_embark(g, &t, slot0, opponent) ==
          REALMRUN_E_INVALID);
    CHECK(os->x == 6u && os->y == 6u && os->move_type == REALMRUN_MOVE_LAND);
    CHECK(realmrun_stack_move_points(os) == 10u);

    g->current = 2;
    CHECK(realmrun_game_stack_embark(g, &t, slot0, opponent) == REALMRUN_OK);
    g->current = 1;
    unsigned pier_x = os->x, pier_y = os->y;
    CHECK(realmrun_game_stack_debark(g, &t, slot0, opponent) ==
          REALMRUN_E_INVALID);
    CHECK(os->x == pier_x && os->y == pier_y &&
          os->move_type == REALMRUN_MOVE_NAVAL);
    CHECK(realmrun_stack_move_points(os) == 8u);
    realmrun_stack_free(&g->stacks, opponent);

    CHECK(realmrun_game_stack_debark(g, &t, slot0, a) ==
          REALMRUN_E_INVALID); /* land stack cannot debark */

    int native_ship = spawn_army(g, 1, 5, 3, REALMRUN_MOVE_NAVAL, 10);
    CHECK(realmrun_game_stack_debark(g, &t, slot0, native_ship) ==
          REALMRUN_E_INVALID);
    const realmrun_stack *ns = realmrun_stack_at_const(&g->stacks, native_ship);
    CHECK(ns && ns->move_type == REALMRUN_MOVE_NAVAL &&
          ns->x == 5u && ns->y == 3u);
    realmrun_stack_free(&g->stacks, native_ship);

    int inland = spawn_army(g, 1, 0, 0, REALMRUN_MOVE_LAND, 10);
    CHECK(realmrun_game_stack_embark(g, &t, slot0, inland) ==
          REALMRUN_E_INVALID); /* not inside any port city */

    int tired = spawn_army(g, 1, 3, 3, REALMRUN_MOVE_LAND, 0);
    CHECK(realmrun_game_stack_embark(g, &t, slot0, tired) ==
          REALMRUN_E_INVALID); /* out of move points */
    int short_legs = spawn_army(g, 1, 4, 4, REALMRUN_MOVE_LAND, 1);
    CHECK(realmrun_game_stack_embark(g, &t, slot0, short_legs) ==
          REALMRUN_E_INVALID); /* pier (5,3) costs 2 MP, only 1 left */

    int flyer = spawn_army(g, 1, 0, 7, REALMRUN_MOVE_FLYING, 10);
    CHECK(realmrun_game_stack_embark(g, &t, slot0, flyer) ==
          REALMRUN_E_INVALID); /* flying never boards */

    /* The pocket water (7,6) borders ONLY the enemy port Bravo (never a
     * friendly/neutral footprint tile): debarking there must be refused
     * because the sole quay is foreign, independent of occupancy. */
    int raider = spawn_army(g, 1, 0, 0, REALMRUN_MOVE_LAND, 10);
    realmrun_stack *sr = realmrun_stack_at(&g->stacks, raider);
    realmrun_stack_set_pos(sr, 7, 6);
    sr->move_type = REALMRUN_MOVE_NAVAL;
    CHECK(realmrun_game_stack_debark(g, &t, slot0, raider) ==
          REALMRUN_E_NOT_FOUND);

    /* An occupied pier blocks boarding: with a live stack on (5,3) the Alpha
     * stack at (4,4) must take (5,4) instead; with all three pier tiles of
     * (4,4) — (5,3), (5,4), (5,5) — held, boarding is impossible. */
    int blocker = spawn_army(g, 1, 5, 3, REALMRUN_MOVE_NAVAL, 10);
    int b2 = spawn_army(g, 1, 4, 4, REALMRUN_MOVE_LAND, 10);
    CHECK(realmrun_game_stack_embark(g, &t, slot0, b2) == REALMRUN_OK);
    realmrun_stack *sb2 = realmrun_stack_at(&g->stacks, b2);
    CHECK(sb2->x == 5u && sb2->y == 4u);
    int blocker2 = spawn_army(g, 1, 5, 5, REALMRUN_MOVE_NAVAL, 10);
    int b3 = spawn_army(g, 1, 4, 4, REALMRUN_MOVE_LAND, 10);
    CHECK(realmrun_game_stack_embark(g, &t, slot0, b3) ==
          REALMRUN_E_NOT_FOUND);

    realmrun_game_free(g);
    free(g);
    (void)blocker;
    (void)blocker2;
}

/* The boarded move_type is ordinary save state: an embarked stack must stay
 * afloat across a save/load round-trip. */
static void test_save_load_embarked(const realmrun_scenario *scn)
{
    realmrun_game *g = calloc(1, sizeof(*g));
    realmrun_game_config cfg = base_cfg();
    CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);
    realmrun_move_cost_table t;
    build_costs(&t);

    int a = spawn_army(g, 1, 4, 4, REALMRUN_MOVE_LAND, 10);
    CHECK(realmrun_game_stack_embark(g, &t, 0, a) == REALMRUN_OK);

    size_t len = realmrun_game_save_size(g);
    uint8_t *buf = malloc(len ? len : 1u);
    CHECK(buf != NULL);
    size_t wrote = 0;
    CHECK(realmrun_game_save(g, buf, len, &wrote) == REALMRUN_OK);

    realmrun_game *g2 = calloc(1, sizeof(*g2));
    CHECK(realmrun_game_load(g2, buf, wrote, g->map, &cfg) == REALMRUN_OK);
    int found = 0;
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        const realmrun_stack *s = realmrun_stack_at_const(&g2->stacks, i);
        if (s && s->count > 0 && s->x == 5u && s->y == 3u) {
            CHECK(s->move_type == REALMRUN_MOVE_NAVAL);
            CHECK(realmrun_stack_move_points(s) == 8u);
            found = 1;
        }
    }
    CHECK(found == 1);

    realmrun_game_free(g2);
    free(g2);
    free(buf);
    realmrun_game_free(g);
    free(g);
}

/* Negative args are total no-ops. */
static void test_negatives(const realmrun_scenario *scn)
{
    realmrun_game *g = calloc(1, sizeof(*g));
    realmrun_game_config cfg = base_cfg();
    CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);
    realmrun_move_cost_table t;
    build_costs(&t);
    CHECK(realmrun_game_stack_embark(NULL, &t, 0, 0) == REALMRUN_E_INVALID);
    CHECK(realmrun_game_stack_embark(g, NULL, 0, 0) == REALMRUN_E_INVALID);
    CHECK(realmrun_game_stack_embark(g, &t, 0, -1) == REALMRUN_E_INVALID);
    CHECK(realmrun_game_stack_embark(g, &t, 0, REALMRUN_STACK_POOL) ==
          REALMRUN_E_INVALID);
    CHECK(realmrun_game_stack_debark(NULL, &t, 0, 0) == REALMRUN_E_INVALID);
    CHECK(realmrun_game_stack_debark(g, NULL, 0, 0) == REALMRUN_E_INVALID);
    CHECK(realmrun_game_stack_debark(g, &t, 0, -1) == REALMRUN_E_INVALID);
    realmrun_game_free(g);
    free(g);
}

static void test_razed_port(const realmrun_scenario *scn)
{
    realmrun_game *g = calloc(1, sizeof(*g));
    realmrun_game_config cfg = base_cfg();
    CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);
    realmrun_move_cost_table t;
    build_costs(&t);

    realmrun_city_raze(realmrun_city_at(&g->cities, 0)); /* Alpha */
    int a = spawn_army(g, 1, 4, 4, REALMRUN_MOVE_LAND, 10);
    CHECK(realmrun_game_stack_embark(g, &t, 0, a) == REALMRUN_E_INVALID);

    int ship = spawn_army(g, 1, 5, 3, REALMRUN_MOVE_LAND, 10);
    realmrun_stack *ship_st = realmrun_stack_at(&g->stacks, ship);
    CHECK(ship_st != NULL);
    if (ship_st) ship_st->move_type = REALMRUN_MOVE_NAVAL;
    CHECK(realmrun_game_stack_debark(g, &t, 0, ship) == REALMRUN_E_NOT_FOUND);
    const realmrun_stack *s = realmrun_stack_at(&g->stacks, ship);
    CHECK(s && s->move_type == REALMRUN_MOVE_NAVAL && s->x == 5u && s->y == 3u);

    realmrun_game_free(g);
    free(g);
}

int main(void)
{
    char dir[1024];
    realmrun_scenario *scn = open_fixture(dir);
    if (!scn) return 2;

    test_embark_debark(scn, 0);
    test_embark_debark(scn, 1); /* slot0 cost variant */
    test_save_load_embarked(scn);
    test_negatives(scn);
    test_razed_port(scn);

    realmrun_scenario_close(scn);
    cleanup_fixture(dir);
    if (g_test_failures == 0) printf("embark: all tests passed\n");
    TEST_EXIT();
}
