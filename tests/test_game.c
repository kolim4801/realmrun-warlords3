/* SPDX-License-Identifier: GPL-3.0-or-later */
/* T-M4-05 game-state + hotseat turn-loop tests. A synthetic scenario directory
 * is built at test time per the S-M4-01d fixture recipe (MAP + CITY production
 * records + active SIDES slots) — no game bytes/names/numbers. Covers income,
 * production -> new unit, turn order, capture, elimination/victory, save->load
 * round-trip and determinism. */
#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE
#include "test_util.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../src/core/combat_effects.h"
#include "game.h"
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
}

static void build_city_record(uint8_t *r, const char *name, uint16_t x, uint16_t y,
                              int side, uint8_t income, const char *const *tags, int ntags)
{
    memset(r, 0, REALMRUN_CITY_STRIDE);
    if (name) { size_t n = strlen(name); memcpy(r, name, n); }
    put_u16le(r, REALMRUN_CITY_X, x);
    put_u16le(r, REALMRUN_CITY_Y, y);
    r[REALMRUN_CITY_OFF_DEFENCE] = 100;
    r[REALMRUN_CITY_OFF_LEVEL]   = 2;
    r[REALMRUN_CITY_OFF_INCOME]  = income;
    r[REALMRUN_CITY_OFF_STYLE]   = 0;
    r[REALMRUN_CITY_OFF_OWNER]   = (uint8_t)side;
    size_t off = REALMRUN_CITY_OFF_PROD;
    for (int i = 0; i < ntags; i++) {
        size_t n = strlen(tags[i]);
        memcpy(r + off, tags[i], n);
        off += n + 1;
    }
}

static void write_file(const char *dir, const char *name, const uint8_t *data, size_t len)
{
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    FILE *f = fopen(path, "wb");
    if (!f) { fprintf(stderr, "fixture setup failed: %s\n", path); exit(2); }
    if (len) fwrite(data, 1, len, f);
    fclose(f);
}

/* Writes MAP/CITY/SIDES into a fresh temp dir; returns the opened scenario.
 * Cities: 0 = side 1 @(1,1) income 10, 1 = side 2 @(6,6) income 20,
 * 2 = neutral @(3,3) income 5. Players = SIDES slots 1 and 2. */
static realmrun_scenario *open_fixture(char *dir_out)
{
    char tmpl[] = "/tmp/realmrun-game-XXXXXX";
    char *dir = mkdtemp(tmpl);
    CHECK(dir != NULL);
    if (!dir) return NULL;
    strcpy(dir_out, dir);

    uint8_t mapbuf[GMAP_FILE];
    build_map(mapbuf);
    write_file(dir, "MAP.DAT", mapbuf, sizeof(mapbuf));

    const int N = 3;
    size_t clen = 2 + (size_t)N * REALMRUN_CITY_STRIDE;
    uint8_t *city = calloc(1, clen);
    put_u16le(city, 0, (uint16_t)N);
    const char *foot[] = {"foot"};
    const char *rider[] = {"rider"};
    build_city_record(city + 2 + 0 * REALMRUN_CITY_STRIDE, "Alpha", 1, 1, 1, 10, foot, 1);
    build_city_record(city + 2 + 1 * REALMRUN_CITY_STRIDE, "Bravo", 6, 6, 2, 20, rider, 1);
    build_city_record(city + 2 + 2 * REALMRUN_CITY_STRIDE, "Nez", 3, 3, REALMRUN_SIDE_NEUTRAL, 5, foot, 1);
    write_file(dir, "CITY.DAT", city, clen);
    free(city);

    uint8_t sides[REALMRUN_SIDES_SIZE];
    memset(sides, 0, sizeof(sides));
    sides[1 * REALMRUN_SIDES_RECORD] = 1; /* slot 1 active */
    sides[2 * REALMRUN_SIDES_RECORD] = 1; /* slot 2 active */
    write_file(dir, "SIDES.DAT", sides, sizeof(sides));

    realmrun_scenario *scn = NULL;
    CHECK(realmrun_scenario_open(&scn, dir) == REALMRUN_OK);
    return scn;
}

static void cleanup_fixture(const char *dir)
{
    const char *names[] = {"MAP.DAT", "CITY.DAT", "SIDES.DAT"};
    char path[1024 + sizeof("/SIDES.DAT")];
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        snprintf(path, sizeof(path), "%s/%s", dir, names[i]);
        unlink(path);
    }
    rmdir(dir);
}

static int city_of_side(const realmrun_game *g, int side)
{
    for (int i = 0; i < g->cities.count; i++)
        if (g->cities.cities[i].side == side) return i;
    return -1;
}

static realmrun_game_config base_cfg(void)
{
    realmrun_game_config cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.seed = 42;
    cfg.start_treasury = 100;
    cfg.lookup = NULL;        /* neutral placeholder cost/turns */
    cfg.sight = 0;            /* default radius */
    cfg.victory = NULL;       /* default last-side-standing */
    return cfg;
}

static void test_turn_loop(const realmrun_scenario *scn)
{
    realmrun_game *g = calloc(1, sizeof(*g));
    realmrun_game_config cfg = base_cfg();
    CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);

    CHECK(g->turn == 1 && g->current == 1);
    CHECK(g->sides[1].active && g->sides[2].active);
    CHECK(!g->sides[0].active && !g->sides[3].active);
    CHECK(realmrun_game_side_city_count(g, 1) == 1);
    CHECK(realmrun_game_side_city_count(g, 2) == 1);
    CHECK(realmrun_game_side_city_count(g, REALMRUN_SIDE_NEUTRAL) == 1);

    /* Select production at side 1's city (slot 0 = "foot", 2 turns). */
    int c1 = city_of_side(g, 1);
    CHECK(c1 >= 0);
    CHECK(realmrun_city_select(realmrun_city_at(&g->cities, c1), 0, NULL, NULL) == REALMRUN_OK);

    /* Turn 1, side 1: income 10 -> 110; production ticks (not ready); fog reveals. */
    realmrun_game_begin_turn(g);
    CHECK(g->sides[1].treasury == 110);
    CHECK(realmrun_fog_explored(&g->fog, 1, 1, 1));
    CHECK(realmrun_game_side_stack_count(g, 1) == 0); /* nothing delivered yet */
    CHECK(realmrun_game_end_turn(g) == -1);
    CHECK(g->current == 2 && g->turn == 1); /* hotseat: side 2 next, same round */

    /* Turn 1, side 2: income 20 -> 120. */
    realmrun_game_begin_turn(g);
    CHECK(g->sides[2].treasury == 120);
    CHECK(realmrun_game_end_turn(g) == -1);
    CHECK(g->current == 1 && g->turn == 2); /* wrapped -> round 2 */

    /* Turn 2, side 1: income 10 -> 120; production ready -> deliver a unit, pay 10. */
    realmrun_game_begin_turn(g);
    CHECK(g->sides[1].treasury == 120 - (int)REALMRUN_PROD_GOLD);
    CHECK(realmrun_game_side_stack_count(g, 1) == 1);
    /* the produced unit sits on the city tile */
    int found = 0;
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, i);
        if (s && s->side == 1) { CHECK(s->x == 1 && s->y == 1 && s->count == 1); found = 1; }
    }
    CHECK(found);

    realmrun_game_free(g);
    free(g);
}

static void test_direct_prod_city_footprint_anchor_blocked(const realmrun_scenario *scn)
{
    realmrun_game *g = calloc(1, sizeof(*g));
    realmrun_game_config cfg = base_cfg();
    CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);
    realmrun_city *c = realmrun_city_at(&g->cities, city_of_side(g, 1));
    CHECK(realmrun_city_select(c, 0, NULL, NULL) == REALMRUN_OK);

    int blockers[4];
    for (unsigned tile = 0; tile < 4u; tile++) {
        blockers[tile] = realmrun_stack_spawn(&g->stacks, 2, c->x + (tile & 1u),
                                              c->y + (tile >> 1), REALMRUN_MOVE_LAND);
        CHECK(blockers[tile] >= 0);
        CHECK(realmrun_stack_add_unit(realmrun_stack_at(&g->stacks, blockers[tile]),
                                      (realmrun_unit){.move_max = 7, .move_points = 7}) == REALMRUN_OK);
        if (tile != 0) continue;

        c->turns_left = 1;
        realmrun_game_begin_turn(g);
        CHECK(realmrun_game_side_stack_count(g, 1) == 1);
        for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
            const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, i);
            if (!s || s->side != 1) continue;
            CHECK(s->x == c->x + 1 && s->y == c->y && s->count == 1);
            realmrun_stack_free(&g->stacks, i);
        }
    }

    c->turns_left = 1;
    realmrun_game_begin_turn(g);
    CHECK(realmrun_game_side_stack_count(g, 1) == 0);
    CHECK(c->turns_left == 0);

    realmrun_stack *anchor = realmrun_stack_at(&g->stacks, blockers[0]);
    realmrun_stack *adjacent = realmrun_stack_at(&g->stacks, blockers[1]);
    anchor->side = 1;
    adjacent->side = 1;
    const realmrun_unit foot = {.move_max = 7, .move_points = 7};
    for (int i = 1; i < REALMRUN_STACK_MAX_UNITS; i++)
        CHECK(realmrun_stack_add_unit(anchor, foot) == REALMRUN_OK);
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        if (realmrun_stack_at(&g->stacks, i)) continue;
        int slot = realmrun_stack_spawn(&g->stacks, 2, 0, 0, REALMRUN_MOVE_LAND);
        CHECK(slot >= 0);
        CHECK(realmrun_stack_add_unit(realmrun_stack_at(&g->stacks, slot), foot) == REALMRUN_OK);
    }

    c->turns_left = 1;
    realmrun_game_begin_turn(g);
    CHECK(anchor->count == REALMRUN_STACK_MAX_UNITS);
    CHECK(adjacent->x == c->x + 1 && adjacent->y == c->y && adjacent->count == 2);

    realmrun_game_free(g);
    free(g);
}

static void test_turn_income_saturates_treasury(const realmrun_scenario *scn)
{
    realmrun_game *g = calloc(1, sizeof(*g));
    realmrun_game_config cfg = base_cfg();
    CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);

    int side = g->current;
    const realmrun_city *city = realmrun_city_at_const(&g->cities, city_of_side(g, side));
    CHECK(city && !city->razed && realmrun_city_income_scaled(city, g->codepatch) > 0);
    g->sides[side].treasury = INT32_MAX;
    realmrun_game_begin_turn(g);
    CHECK(g->sides[side].treasury == INT32_MAX);

    realmrun_game_free(g);
    free(g);
}

static void test_capture_and_victory(const realmrun_scenario *scn)
{
    realmrun_game *g = calloc(1, sizeof(*g));
    realmrun_game_config cfg = base_cfg();
    CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);

    /* Side 1 captures side 2's only city; side 2 then holds nothing. */
    int c2 = city_of_side(g, 2);
    CHECK(c2 >= 0);
    CHECK(realmrun_game_capture_city(g, c2, 1) == REALMRUN_OK);
    CHECK(g->cities.cities[c2].side == 1);
    CHECK(realmrun_game_side_city_count(g, 2) == 0);

    /* No winner yet is reported only via end-turn's elimination pass. */
    realmrun_game_begin_turn(g);
    realmrun_fog_reveal(&g->fog, 1, 0, 6, 0);
    realmrun_fog_share(&g->fog, 2, 1);
    realmrun_fog_share(&g->fog, 1, 2);
    CHECK(realmrun_fog_visible(&g->fog, 2, 0, 6));
    CHECK(!realmrun_fog_explored(&g->fog, 2, 0, 7));
    int w = realmrun_game_end_turn(g);
    CHECK(!g->sides[2].active);          /* eliminated: no cities, no stacks */
    CHECK(realmrun_game_capture_city(g, c2, 2) == REALMRUN_E_INVALID);
    CHECK(realmrun_game_capture_city_disposition(g, c2, 2, REALMRUN_CAPTURE_OCCUPY, NULL) ==
          REALMRUN_E_INVALID);
    CHECK(g->cities.cities[c2].side == 1);
    size_t ns = (size_t)g->fog.side_count;
    for (size_t k = 0; k < ns; k++) {
        CHECK(g->fog.ally_matrix[2u * ns + k] == 0u);
        CHECK(g->fog.ally_matrix[k * ns + 2u] == 0u);
    }
    CHECK(!realmrun_fog_visible(&g->fog, 2, 0, 6));
    realmrun_fog_reveal(&g->fog, 1, 0, 7, 0);
    CHECK(realmrun_fog_visible(&g->fog, 1, 0, 7));
    CHECK(!realmrun_fog_visible(&g->fog, 2, 0, 7));
    CHECK(!realmrun_fog_explored(&g->fog, 2, 0, 7));
    CHECK(w == 1);                        /* last side standing */
    CHECK(realmrun_game_winner(g) == 1);

    realmrun_game_free(g);
    free(g);
}

static void test_cities_pct_after_raze(const realmrun_scenario *scn)
{
    realmrun_game *g = calloc(1, sizeof(*g));
    realmrun_game_config cfg = base_cfg();
    cfg.victory_cond.type = REALMRUN_VICTORY_CITIES_PCT;
    cfg.victory_cond.cities_pct = 100;
    CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);

    CHECK(realmrun_game_winner(g) == -1);
    realmrun_city_raze(&g->cities.cities[2]); /* neutral */
    CHECK(realmrun_game_winner(g) == -1);
    realmrun_city_raze(&g->cities.cities[1]); /* side 2 */
    CHECK(realmrun_game_side_city_count(g, 1) == 1);
    CHECK(realmrun_game_winner(g) == 1);

    realmrun_game_free(g);
    free(g);
}

/* Drive a game through a fixed script (select production on every player city,
 * then advance K side-turns) so two runs / a reload are byte-comparable. */
static void script(realmrun_game *g, int k)
{
    for (int i = 0; i < g->cities.count; i++) {
        realmrun_city *c = &g->cities.cities[i];
        if (c->side != REALMRUN_SIDE_NEUTRAL && c->prod_count > 0)
            realmrun_city_select(c, 0, g->lookup, g->lookup_user);
    }
    realmrun_game_begin_turn(g);
    for (int i = 0; i < k; i++)
        if (realmrun_game_advance(g) >= 0) break;
}

static uint8_t *save_blob(const realmrun_game *g, size_t *out_len)
{
    size_t sz = realmrun_game_save_size(g);
    uint8_t *b = malloc(sz);
    CHECK(realmrun_game_save(g, b, sz, out_len) == REALMRUN_OK);
    CHECK(*out_len == sz);
    return b;
}

static void test_save_load(const realmrun_scenario *scn)
{
    const realmrun_map *map = realmrun_scenario_map(scn);
    const uint8_t persisted_terrain[16] = {[0] = 1u, [6] = 'H', 'i', 'l', 'l', 's'};
    const uint8_t terrain[16] = {[0] = 1u, [6] = 'P', 'l', 'a', 'i', 'n', 's'};

    realmrun_game *g1 = calloc(1, sizeof(*g1));
    realmrun_game_config cfg = base_cfg();
    cfg.terrain_blob = persisted_terrain;
    cfg.terrain_len = sizeof(persisted_terrain);
    CHECK(realmrun_game_init(g1, scn, &cfg) == REALMRUN_OK);
    cfg.terrain_blob = NULL;
    cfg.terrain_len = 0;
    script(g1, 4);

    size_t len1 = 0;
    uint8_t *b1 = save_blob(g1, &len1);

    const uint8_t bad_trn[] = {0x12, 0x34, 0x56};
    realmrun_game *g_t = calloc(1, sizeof(*g_t));
    realmrun_game_config tcfg = base_cfg();
    tcfg.terrain_blob = bad_trn;
    tcfg.terrain_len = sizeof(bad_trn);
    CHECK(realmrun_game_init(g_t, scn, &tcfg) == REALMRUN_E_INVALID);
    CHECK(realmrun_game_load(g_t, b1, len1, map, &tcfg) == REALMRUN_E_INVALID);
    tcfg.terrain_blob = terrain;
    tcfg.terrain_len = sizeof(terrain);
    CHECK(realmrun_game_init(g_t, scn, &tcfg) == REALMRUN_OK &&
          g_t->terrain_len == sizeof(terrain) &&
          memcmp(g_t->terrain_blob, terrain, sizeof(terrain)) == 0);
    realmrun_game_free(g_t);
    free(g_t);

    /* RRGS v14 preserves g1's terrain and re-saves byte-identically. */
    realmrun_game *g2 = calloc(1, sizeof(*g2));
    CHECK(realmrun_game_load(g2, b1, len1, map, &cfg) == REALMRUN_OK);
    CHECK(g2->terrain_len == g1->terrain_len);
    size_t len2 = 0;
    uint8_t *b2 = save_blob(g2, &len2);
    CHECK(len1 == len2 && memcmp(b1, b2, len1) == 0);

    /* Add allied-only sight at (0,7) for side 1. */
    CHECK(!realmrun_fog_visible(&g2->fog, 1, 0, 7));
    g2->sides[2].active = 1;
    int slot = realmrun_stack_spawn(&g2->stacks, 2, 0, 7, REALMRUN_MOVE_LAND);
    CHECK(slot >= 0);
    CHECK(realmrun_stack_add_unit_typed(
        realmrun_stack_at(&g2->stacks, slot),
        (realmrun_unit){.move_max = 10, .move_points = 10},
        REALMRUN_MOVE_LAND, 0) == REALMRUN_OK);
    realmrun_fog_reveal(&g2->fog, 2, 0, 7, 0);
    realmrun_fog_share(&g2->fog, 1, 2);
    CHECK(realmrun_fog_visible(&g2->fog, 1, 0, 7));
    size_t allied_len = 0, reloaded_len = 0;
    uint8_t *allied = save_blob(g2, &allied_len);
    CHECK(realmrun_game_load(g2, allied, allied_len, map, &cfg) == REALMRUN_OK);
    uint8_t *reloaded = save_blob(g2, &reloaded_len);
    CHECK(allied_len == reloaded_len && memcmp(allied, reloaded, allied_len) == 0);
    free(reloaded);

    /* Set an unbacked combined visibility bit on an explored tile. */
    CHECK(!realmrun_fog_visible(&g2->fog, 1, 0, 6));
    CHECK(!realmrun_fog_visible(&g2->fog, 2, 0, 6));
    size_t sides = (size_t)g2->side_count;
    size_t fog_off = 16u + 15u * sides + 8u * REALMRUN_RNG_STATE_WORDS + 8u;
    size_t tile = 6u * g2->fog.width + 0u;
    size_t explored = fog_off + g2->fog.stride + (tile >> 3);
    size_t visible = explored + sides * g2->fog.stride;
    uint8_t mask = (uint8_t)(1u << (tile & 7u));
    allied[explored] |= mask;
    allied[visible] |= mask;
    CHECK(realmrun_game_load(g2, allied, allied_len, map, &cfg) == REALMRUN_OK);
    CHECK(!realmrun_fog_visible(&g2->fog, 1, 0, 6));
    CHECK(realmrun_fog_visible(&g2->fog, 1, 0, 7));
    free(allied);

    /* Caller terrain supplies a fallback for terrainless saves. */
    cfg.terrain_blob = terrain;
    cfg.terrain_len = sizeof(terrain);
    CHECK(realmrun_game_load(g2, b1, len1, map, &cfg) == REALMRUN_OK);
    CHECK(g2->terrain_len == g1->terrain_len &&
          memcmp(g2->terrain_blob, g1->terrain_blob, g1->terrain_len) == 0);
    realmrun_game *g0 = calloc(1, sizeof(*g0));
    realmrun_game_config tless_cfg = base_cfg();
    CHECK(realmrun_game_init(g0, scn, &tless_cfg) == REALMRUN_OK);
    CHECK(g0->terrain_len == 0);
    /* Terrain slot 1 becomes impassable when the slot-0-only fallback loads. */
    uint8_t cells[GSTRIDE * GH * REALMRUN_MAP_CELL];
    memcpy(cells, map->cells, sizeof(cells));
    cells[REALMRUN_CELL_GRAPHIC] = 1u;
    realmrun_map fallback_map = *map;
    fallback_map.cells = cells;
    g0->map = &fallback_map;
    int stranded = realmrun_stack_spawn(&g0->stacks, 1, 0, 0, REALMRUN_MOVE_LAND);
    CHECK(stranded >= 0);
    CHECK(realmrun_stack_add_unit_typed(
        realmrun_stack_at(&g0->stacks, stranded),
        (realmrun_unit){.move_max = 10, .move_points = 10},
        REALMRUN_MOVE_LAND, 0) == REALMRUN_OK);
    size_t l0 = 0; uint8_t *b0 = save_blob(g0, &l0);
    CHECK(realmrun_game_load(g2, b0, l0, &fallback_map, &cfg) == REALMRUN_OK);
    CHECK(g2->terrain_len == sizeof(terrain) &&
          memcmp(g2->terrain_blob, terrain, sizeof(terrain)) == 0);
    const realmrun_stack *relocated = realmrun_stack_at_const(&g2->stacks, stranded);
    CHECK(relocated && relocated->count == 1 && relocated->move_type == REALMRUN_MOVE_LAND &&
          (relocated->x != 0u || relocated->y != 0u));
    cfg.terrain_blob = NULL; cfg.terrain_len = 0;
    CHECK(realmrun_game_load(g2, b0, l0, &fallback_map, &cfg) == REALMRUN_OK &&
          g2->terrain_len == 0);
    free(b0); realmrun_game_free(g0); free(g0);
    CHECK(realmrun_game_load(g2, b1, len1, map, &cfg) == REALMRUN_OK);

    /* State survived the round-trip. */
    CHECK(g2->turn == g1->turn && g2->current == g1->current);
    CHECK(g2->sides[1].treasury == g1->sides[1].treasury);

    /* Determinism after load: both advance identically. */
    realmrun_game_advance(g1);
    realmrun_game_advance(g2);
    size_t la = 0, lb = 0;
    uint8_t *a = save_blob(g1, &la);
    uint8_t *b = save_blob(g2, &lb);
    CHECK(la == lb && memcmp(a, b, la) == 0);

    /* Truncated / bad-magic blobs are rejected, not crashed on. */
    realmrun_game *g3 = calloc(1, sizeof(*g3));
    CHECK(realmrun_game_load(g3, b1, len1 - 1, map, &cfg) == REALMRUN_E_TRUNCATED);
    uint8_t bad[8] = {0};
    CHECK(realmrun_game_load(g3, bad, sizeof(bad), map, &cfg) == REALMRUN_E_INVALID);
    free(g3);

    CHECK(a != NULL);
    /* Re-save with one city permanently razed (RRGS v10) and verify round-trip. */
    CHECK(g2->cities.count > 0);
    realmrun_city_raze(&g2->cities.cities[0]);
    size_t lrz = 0;
    uint8_t *brz = save_blob(g2, &lrz);
    realmrun_game *g4 = calloc(1, sizeof(*g4));
    CHECK(g4 != NULL && realmrun_game_load(g4, brz, lrz, map, &cfg) == REALMRUN_OK);
    CHECK(g4->cities.cities[0].razed == 1 &&
          g4->cities.cities[0].side == REALMRUN_SIDE_NEUTRAL &&
          g4->cities.cities[0].level == 0);
    realmrun_game_free(g4); free(g4);
    free(brz);

    free(a); free(b); free(b1); free(b2);
    realmrun_game_free(g1); free(g1);
    realmrun_game_free(g2); free(g2);
}

static void check_invalid_save(const realmrun_game *g, realmrun_game *loaded,
                               const realmrun_game_config *cfg)
{
    size_t len = 0;
    uint8_t *buf = save_blob(g, &len);
    CHECK(realmrun_game_load(loaded, buf, len, g->map, cfg) == REALMRUN_E_INVALID);
    realmrun_game_free(loaded);
    free(buf);
}

static void test_load_invalid_city_and_stack(const realmrun_scenario *scn)
{
    realmrun_game *g = calloc(1, sizeof(*g));
    realmrun_game *loaded = calloc(1, sizeof(*loaded));
    realmrun_game_config cfg = base_cfg();
    CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);
    realmrun_city *city = &g->cities.cities[0];
    CHECK(realmrun_city_select(city, 0, NULL, NULL) == REALMRUN_OK);

    const int current = g->current;
    g->sides[current].active = 0;
    {
        size_t sz = realmrun_game_save_size(g), out = 0;
        uint8_t *buf = malloc(sz);
        CHECK(buf != NULL);
        if (buf) CHECK(realmrun_game_save(g, buf, sz, &out) == REALMRUN_E_INVALID);
        free(buf);
    }
    g->sides[current].active = 1;

    city->selected = city->prod_count;
    check_invalid_save(g, loaded, &cfg);
    city->selected = 0;

    int turns = city->turns_left;
    city->turns_left = -1;
    check_invalid_save(g, loaded, &cfg);
    city->turns_left = turns;

    int idx = realmrun_stack_spawn(&g->stacks, 1, 1, 1, REALMRUN_MOVE_LAND);
    realmrun_stack *stack = realmrun_stack_at(&g->stacks, idx);
    CHECK(stack != NULL);
    if (stack) {
        CHECK(realmrun_stack_add_unit(stack, (realmrun_unit){0}) == REALMRUN_OK);
        stack->move_type = REALMRUN_MOVE_TYPE_COUNT;
        size_t len = 0;
        size_t size = realmrun_game_save_size(g);
        uint8_t *buf = malloc(size);
        CHECK(buf != NULL);
        if (buf) {
            CHECK(realmrun_game_save(g, buf, size, &len) == REALMRUN_E_INVALID);
            stack->move_type = REALMRUN_MOVE_FLYING;
            stack->ench_mask = 0;
            stack->unit_move_types[0] = REALMRUN_MOVE_LAND;
            stack->unit_move_types_valid = 1;
            CHECK(realmrun_game_save(g, buf, size, &len) == REALMRUN_E_INVALID);
            free(buf);
        }

        stack->move_type = REALMRUN_MOVE_LAND;
        len = 0;
        buf = save_blob(g, &len);
        const size_t sides = (size_t)g->side_count;
        const size_t city_rec = 26u + (REALMRUN_SCN_NAME + 1u) +
                                REALMRUN_CITY_PROD_SLOTS * REALMRUN_CITY_TAG_MAX;
        /* RRGS v14 header, sides, RNG, fog dimensions, planes, and ally matrix. */
        size_t pos = 16u + 15u * sides + 8u * REALMRUN_RNG_STATE_WORDS + 8u +
                     6u * sides * g->fog.stride + sides * sides;
        /* Skip the city section and the stack count, then walk earlier slots. */
        pos += 2u + (size_t)g->cities.count * city_rec + 2u;
        for (int i = 0; i < idx; i++) {
            const realmrun_stack *prior = realmrun_stack_at_const(&g->stacks, i);
            if (prior) pos += 18u + 11u * (size_t)prior->count;
        }
        CHECK(buf != NULL && pos + 12u <= len);
        if (buf && pos + 12u <= len) {
            CHECK(buf[pos + 8u] == REALMRUN_MOVE_LAND);
            CHECK(buf[pos + 9u] == 0 && buf[pos + 10u] == 0 && buf[pos + 11u] == 0);
            buf[pos + 8u] = REALMRUN_MOVE_TYPE_COUNT;
            CHECK(realmrun_game_load(loaded, buf, len, g->map, &cfg) == REALMRUN_E_INVALID);
            realmrun_game_free(loaded);
            buf[pos + 8u] = REALMRUN_MOVE_FLYING;
            CHECK(realmrun_game_load(loaded, buf, len, g->map, &cfg) == REALMRUN_E_INVALID);
            realmrun_game_free(loaded);
        }
        free(buf);
    }

    realmrun_game_free(g);
    free(g);
    free(loaded);
}

/* Strip fields introduced after v1 from a v14 save with an empty transit queue. */
static size_t v1_downgrade(const realmrun_game *g, const uint8_t *b, size_t len,
                           uint8_t *out)
{
    size_t rd = 0, wr = 0;
    memcpy(out, b, 16);      /* magic + version + side_count + turn + current */
    out[4] = 1; out[5] = 0;  /* patch the version field down to v1 */
    rd = wr = 16;
    for (int s = 0; s < REALMRUN_GAME_MAX_SIDES; s++) {
        memcpy(out + wr, b + rd, 5); wr += 5; rd += 5; /* active + treasury */
        rd += 4;                                       /* drop v2 mana */
        rd += 5;                                       /* drop v8 unit-bonus layer */
        rd += 1;                                       /* drop v14 applied_move_bonus */
    }
    size_t rng_bytes = (size_t)REALMRUN_RNG_STATE_WORDS * 8;
    memcpy(out + wr, b + rd, rng_bytes); wr += rng_bytes; rd += rng_bytes;
    size_t fog_bytes = (size_t)REALMRUN_GAME_MAX_SIDES * 2u * g->fog.stride;
    memcpy(out + wr, b + rd, 8 + fog_bytes); wr += 8 + fog_bytes; rd += 8 + fog_bytes;
    rd += fog_bytes + 2u * (size_t)REALMRUN_GAME_MAX_SIDES * g->fog.stride; /* drop own_bits, spell_vis, legacy_vis */
    rd += (size_t)REALMRUN_GAME_MAX_SIDES * (size_t)REALMRUN_GAME_MAX_SIDES; /* drop ally_matrix */
    size_t city_head = 4 + 2 + 2 + 1 + 1 + 1 + 1 + 1 + 4 + 4; /* .. turns_left */
    size_t city_tail = (REALMRUN_SCN_NAME + 1) +
                       (REALMRUN_CITY_PROD_SLOTS * REALMRUN_CITY_TAG_MAX);
    uint16_t ccount = (uint16_t)(b[rd] | ((uint16_t)b[rd + 1] << 8));
    memcpy(out + wr, b + rd, 2); wr += 2; rd += 2;
    for (uint16_t i = 0; i < ccount; i++) {
        memcpy(out + wr, b + rd, city_head); wr += city_head; rd += city_head;
        rd += 4; /* drop the v4 city vector_to */
        rd += 1; /* drop the v10 city razed */
        memcpy(out + wr, b + rd, city_tail); wr += city_tail; rd += city_tail;
    }
    uint16_t scount = (uint16_t)(b[rd] | ((uint16_t)b[rd + 1] << 8));
    memcpy(out + wr, b + rd, 2); wr += 2; rd += 2;
    for (uint16_t i = 0; i < scount; i++) {
        memcpy(out + wr, b + rd, 13); wr += 13; rd += 13; /* side,x,y,mt,count */
        uint8_t units = b[rd - 1];
        rd += 1;                                          /* drop v3 summoned */
        rd += 4; /* drop v11 ench_mask */
        for (uint8_t u = 0; u < units; u++) {
            memcpy(out + wr, b + rd, 5); wr += 5; rd += 5; /* mp,mm,kind */
            rd += 1;                                      /* drop hits_bonus */
            rd += 1;                                      /* drop v6 blessed */
            rd += 1;                                      /* drop v7 medal_rank */
            rd += 2; /* drop v9 strength_delta + hits_delta */
            rd += 1; /* drop v14 unit_move_types entry */
        }
    }
    rd += 17; /* drop the v5 victory_cond tail (P1-VICTORY) */
    rd += 2; /* drop the v12 empty vector queue count */
    uint16_t tlen = (uint16_t)(b[rd] | ((uint16_t)b[rd + 1] << 8));
    rd += 2u + tlen;
    CHECK(rd == len);
    return wr;
}

static size_t v10_downgrade(const realmrun_game *g, const uint8_t *b, size_t len,
                            uint8_t *out)
{
    size_t rd = 0, wr = 0;
    memcpy(out, b, 16u);
    out[4] = 10; out[5] = 0;
    wr = rd = 16u;
    for (int s = 0; s < REALMRUN_GAME_MAX_SIDES; s++) {
        memcpy(out + wr, b + rd, 14u); wr += 14u; rd += 14u;
        rd += 1u; /* drop v14 applied_move_bonus */
    }
    size_t fog_bits_bytes = (size_t)REALMRUN_GAME_MAX_SIDES * 2u * g->fog.stride;
    size_t rng_fog = (size_t)REALMRUN_RNG_STATE_WORDS * 8u + 8u + fog_bits_bytes;
    memcpy(out + wr, b + rd, rng_fog);
    wr += rng_fog;
    rd += rng_fog + fog_bits_bytes + 2u * (size_t)REALMRUN_GAME_MAX_SIDES * g->fog.stride; /* drop own_bits, spell_vis, legacy_vis */
    rd += (size_t)REALMRUN_GAME_MAX_SIDES * (size_t)REALMRUN_GAME_MAX_SIDES; /* drop ally_matrix */
    size_t city_rec = 4u + 2u + 2u + 1u + 1u + 1u + 1u + 1u + 4u + 4u + 4u + 1u +
                      (REALMRUN_SCN_NAME + 1u) +
                      (REALMRUN_CITY_PROD_SLOTS * REALMRUN_CITY_TAG_MAX);
    uint16_t ccount = (uint16_t)(b[rd] | ((uint16_t)b[rd + 1] << 8));
    size_t cities_bytes = 2u + (size_t)ccount * city_rec;
    memcpy(out + wr, b + rd, cities_bytes);
    wr += cities_bytes; rd += cities_bytes;
    uint16_t scount = (uint16_t)(b[rd] | ((uint16_t)b[rd + 1] << 8));
    memcpy(out + wr, b + rd, 2u); wr += 2u; rd += 2u;
    for (uint16_t i = 0; i < scount; i++) {
        memcpy(out + wr, b + rd, 14u);
        uint8_t units = b[rd + 12u];
        wr += 14u; rd += 18u; /* drop v14 ench_mask */
        for (uint8_t u = 0; u < units; u++) {
            memcpy(out + wr, b + rd, 10u); wr += 10u; rd += 11u; /* drop v14 unit_move_types[u] */
        }
    }
    memcpy(out + wr, b + rd, 17u); wr += 17u; rd += 19u; /* victory; drop v14 empty vector_queue */
    uint16_t tlen = (uint16_t)(b[rd] | ((uint16_t)b[rd + 1] << 8));
    rd += 2u + tlen;
    CHECK(rd == len);
    return wr;
}

static void test_prev14_flying_hero_stack(const realmrun_scenario *scn)
{
    realmrun_game_config cfg = base_cfg();
    CHECK(cfg.arms == NULL);
    realmrun_game *g = calloc(1, sizeof(*g));
    realmrun_game *loaded = calloc(1, sizeof(*loaded));
    CHECK(g != NULL && loaded != NULL);
    CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);
    realmrun_stack_pool_init(&g->stacks);
    int slot = realmrun_stack_spawn(&g->stacks, 1, 1, 1, REALMRUN_MOVE_FLYING);
    realmrun_stack *hero = realmrun_stack_at(&g->stacks, slot);
    const realmrun_unit unit = {
        .kind = REALMRUN_GAME_HERO_KIND_BASE, .move_max = 10, .move_points = 10,
    };
    CHECK(hero != NULL);
    hero->ench_mask = 0;
    CHECK(realmrun_stack_add_unit_typed(hero, unit, REALMRUN_MOVE_FLYING, 0) == REALMRUN_OK);

    size_t len = 0;
    uint8_t *blob = save_blob(g, &len);
    uint8_t *v10 = malloc(len);
    CHECK(v10 != NULL);
    size_t v10_len = v10_downgrade(g, blob, len, v10);
    CHECK(realmrun_game_load(loaded, v10, v10_len, realmrun_scenario_map(scn), &cfg)
          == REALMRUN_OK);
    const realmrun_stack *saved = realmrun_stack_at_const(&loaded->stacks, slot);
    CHECK(saved && saved->x == 1u && saved->y == 1u && saved->count == 1u);
    CHECK(saved && saved->move_type == REALMRUN_MOVE_FLYING &&
          (saved->ench_mask & REALMRUN_ENCH_FLY) != 0u &&
          saved->unit_move_types[0] == REALMRUN_MOVE_LAND);

    free(v10);
    free(blob);
    realmrun_game_free(loaded);
    free(loaded);
    realmrun_game_free(g);
    free(g);
}

static void test_save_v14_and_v1_migration(const realmrun_scenario *scn)
{
    const realmrun_map *map = realmrun_scenario_map(scn);

    realmrun_game *g1 = calloc(1, sizeof(*g1));
    realmrun_game_config cfg = base_cfg();
    CHECK(realmrun_game_init(g1, scn, &cfg) == REALMRUN_OK);
    script(g1, 2);

    /* Distinctive state introduced after RRGS v1. */
    g1->sides[1].mana = 33;
    g1->sides[1].unit_bonus.strength = 2; /* v8 per-side bonus layer */
    realmrun_unit un;
    memset(&un, 0, sizeof(un));
    un.move_points = un.move_max = 4;
    un.kind = 1;
    un.hits_bonus = 1; /* W3CP F-13 level-3 produced bonus */
    un.medal_rank = 2; /* v7 battlefield medal rank round-trip */
    un.strength_delta = -2; /* v9 poison/disease permanent drops */
    un.hits_delta = -1;
    int sp = realmrun_stack_spawn(&g1->stacks, 1, 1, 1, 0);
    CHECK(sp >= 0);
    realmrun_stack *sm = realmrun_stack_at(&g1->stacks, sp);
    CHECK(realmrun_stack_add_unit(sm, un) == REALMRUN_OK);
    sm->summoned = 1; /* effect-22 provenance (plain add clears the mark) */
    sm->ench_mask = REALMRUN_ENCH_FLY | REALMRUN_ENCH_SHIELD;
    sm->move_type = REALMRUN_MOVE_FLYING;

    size_t len = 0;
    uint8_t *b = save_blob(g1, &len);
    CHECK(REALMRUN_GAME_SAVE_VERSION == 14);
    CHECK(len >= 6 && b[4] == 14 && b[5] == 0);

    /* Round-trip preserves fields added after v1. */
    realmrun_game *g2 = calloc(1, sizeof(*g2));
    CHECK(realmrun_game_load(g2, b, len, map, &cfg) == REALMRUN_OK);
    CHECK(realmrun_stack_at(&g2->stacks, sp)->ench_mask == (REALMRUN_ENCH_FLY | REALMRUN_ENCH_SHIELD));
    CHECK(g2->sides[1].mana == 33);
    CHECK(g2->sides[1].unit_bonus.strength == 2); /* v8 */
    CHECK(realmrun_stack_at(&g2->stacks, sp)->units[0].hits_bonus == 1);
    CHECK(realmrun_stack_at(&g2->stacks, sp)->units[0].medal_rank == 2); /* v7 */
    CHECK(realmrun_stack_at(&g2->stacks, sp)->units[0].strength_delta == -2); /* v9 */
    CHECK(realmrun_stack_at(&g2->stacks, sp)->units[0].hits_delta == -1); /* v9 */
    CHECK(realmrun_stack_at(&g2->stacks, sp)->summoned == 1);
    realmrun_game_free(g2); free(g2);

    /* A newer-than-current version is still rejected. */
    uint8_t *newer = malloc(len);
    memcpy(newer, b, len);
    newer[4] = (uint8_t)(REALMRUN_GAME_SAVE_VERSION + 1);
    realmrun_game *g4 = calloc(1, sizeof(*g4));
    CHECK(realmrun_game_load(g4, newer, len, map, &cfg) == REALMRUN_E_UNSUPPORTED);
    newer[4] = 0;
    CHECK(realmrun_game_load(g4, newer, len, map, &cfg) == REALMRUN_E_INVALID);
    for (uint8_t dv = 11; dv <= 13; dv++) {
        newer[4] = dv;
        CHECK(realmrun_game_load(g4, newer, len, map, &cfg) == REALMRUN_E_UNSUPPORTED);
    }
    realmrun_game_free(g4); free(g4);
    free(newer);

    /* A genuine v1 blob migrates with neutral defaults. */
    uint8_t *v1 = malloc(len);
    size_t v1_len = v1_downgrade(g1, b, len, v1);
    CHECK(v1_len < len && v1[4] == 1);

    realmrun_game_config cfgm = cfg;
    cfgm.start_mana = 7;
    realmrun_game *g3 = calloc(1, sizeof(*g3));
    CHECK(realmrun_game_load(g3, v1, v1_len, map, &cfgm) == REALMRUN_OK);
    for (int s = 0; s < REALMRUN_GAME_MAX_SIDES; s++)
        CHECK(g3->sides[s].mana == (g3->sides[s].active ? 7 : 0));
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        const realmrun_stack *st = realmrun_stack_at_const(&g3->stacks, i);
        if (st) {
            for (int u = 0; u < st->count; u++) {
                CHECK(st->units[u].hits_bonus == 0);
                CHECK(st->units[u].strength_delta == 0); /* v9 drops lost */
                CHECK(st->units[u].hits_delta == 0);
            }
            CHECK(st->summoned == 0);
            CHECK(st->ench_mask == 0u);
        }
    }

    /* The migrated game upgrades on re-save: with the runtime-only state
     * re-applied, it reproduces the original v14 blob byte-for-byte. */
    for (int s = 0; s < REALMRUN_GAME_MAX_SIDES; s++)
        g3->sides[s].mana = g1->sides[s].mana;
    realmrun_stack *sm3 = realmrun_stack_at(&g3->stacks, sp);
    sm3->units[0].hits_bonus = 1;
    sm3->units[0].medal_rank = 2; /* v7 state the v1 blob could not carry */
    sm3->units[0].strength_delta = -2; /* v9 state the v1 blob dropped */
    sm3->units[0].hits_delta = -1;
    g3->sides[1].unit_bonus.strength = 2; /* v8 state the v1 blob dropped */
    sm3->summoned = 1;
    sm3->ench_mask = REALMRUN_ENCH_FLY | REALMRUN_ENCH_SHIELD;
    sm3->move_type = REALMRUN_MOVE_FLYING;
    sm3->unit_move_types[0] = REALMRUN_MOVE_LAND; /* v1 blob cannot carry per-unit move types */
    memcpy(g3->terrain_blob, g1->terrain_blob, sizeof(g1->terrain_blob));
    g3->terrain_len = g1->terrain_len;
    size_t l3 = 0;
    uint8_t *b3 = save_blob(g3, &l3);
    CHECK(l3 == len && memcmp(b, b3, len) == 0);

    free(b); free(b3); free(v1);
    realmrun_game_free(g1); free(g1);
    realmrun_game_free(g3); free(g3);
}

static void test_save_unit_move_types(const realmrun_scenario *scn)
{
    realmrun_game_config cfg = base_cfg();
    realmrun_game *g = calloc(1, sizeof(*g));
    realmrun_game *loaded = calloc(1, sizeof(*loaded));
    CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);

    int land = realmrun_stack_spawn(&g->stacks, 1, 0, 0, REALMRUN_MOVE_LAND);
    int flyer = realmrun_stack_spawn(&g->stacks, 1, 0, 0, REALMRUN_MOVE_FLYING);
    CHECK(realmrun_stack_add_unit(realmrun_stack_at(&g->stacks, land),
                                 (realmrun_unit){.kind = 0}) == REALMRUN_OK);
    CHECK(realmrun_stack_add_unit(realmrun_stack_at(&g->stacks, flyer),
                                 (realmrun_unit){.kind = 1}) == REALMRUN_OK);
    CHECK(realmrun_game_merge_stacks(g, NULL, 0, land, flyer) == REALMRUN_OK);

    size_t len = 0;
    uint8_t *blob = save_blob(g, &len);
    CHECK(realmrun_game_load(loaded, blob, len, g->map, &cfg) == REALMRUN_OK);
    int split = realmrun_stack_split(&loaded->stacks, land, 1);
    const realmrun_stack *ground = realmrun_stack_at_const(&loaded->stacks, land);
    const realmrun_stack *air = realmrun_stack_at_const(&loaded->stacks, split);
    CHECK(ground && ground->count == 1 && ground->units[0].kind == 0 &&
          ground->move_type == REALMRUN_MOVE_LAND);
    CHECK(air && air->count == 1 && air->units[0].kind == 1 &&
          air->move_type == REALMRUN_MOVE_FLYING);

    free(blob);
    realmrun_game_free(loaded); free(loaded);
    realmrun_game_free(g); free(g);
}

static void test_terrain_token(void)
{
    const uint8_t cells[4 * REALMRUN_MAP_CELL] = {
        [REALMRUN_CELL_STRUCTURE] = 0x40u,
        [3 * REALMRUN_MAP_CELL + REALMRUN_CELL_STRUCTURE] = 0x40u,
    };
    const realmrun_map map = {
        .width = 3, .height = 1, .row_stride = 4,
        .log2_stride = 2, .padded_tiles = 4,
        .cells = cells, .cell_bytes = sizeof(cells),
    };
    realmrun_game *g = calloc(1, sizeof(*g));
    g->map = &map;
    char token[16];
    realmrun_game_terrain_token_at(g, 0, 0, token, sizeof(token));
    CHECK(strcmp(token, "Forest") == 0);
    realmrun_game_terrain_token_at(g, map.width, 0, token, sizeof(token));
    CHECK(strcmp(token, "") == 0);
    g->terrain_blob[0] = 1u;
    memcpy(g->terrain_blob + 6u, "Ice", 3u);
    g->terrain_len = 9u; /* Truncated-record rejection: < 6 + 9 bytes. */
    realmrun_game_terrain_token_at(g, 1, 0, token, sizeof(token));
    CHECK(strcmp(token, "") == 0);
    g->terrain_len = 15u;
    realmrun_game_terrain_token_at(g, 1, 0, token, sizeof(token));
    CHECK(strcmp(token, "Ice") == 0);
    /* Prefix/separator anchoring must never match mid-word substrings. */
    memcpy(g->terrain_blob + 6u, "spice", 6u);
    realmrun_game_terrain_token_at(g, 1, 0, token, sizeof(token));
    CHECK(strcmp(token, "spice") == 0);
    free(g);
}

static void test_save_owned_fog(const realmrun_scenario *scn)
{
    realmrun_game *g = calloc(1, sizeof(*g));
    realmrun_game *loaded = calloc(1, sizeof(*loaded));
    realmrun_game_config cfg = base_cfg();
    CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);
    g->sides[3].active = 1;
    realmrun_game_refresh_side_fog(g, 1);

    /* Side 1 explored the far corner earlier. Side 2 shares a different tile. */
    realmrun_fog_reveal(&g->fog, 1, 7, 0, 0);
    realmrun_fog_begin_turn(&g->fog, 1);
    realmrun_fog_reveal(&g->fog, 2, 0, 7, 0);
    uint8_t allies[REALMRUN_GAME_MAX_SIDES][REALMRUN_GAME_MAX_SIDES] = {{0}};
    allies[1][2] = allies[2][1] = 1;
    realmrun_fog_sync_allies(&g->fog, &allies[0][0], g->side_count);
    CHECK(realmrun_fog_explored(&g->fog, 1, 0, 7));
    CHECK(!realmrun_fog_visible(&g->fog, 1, 7, 0));

    size_t len = 0;
    uint8_t *buf = save_blob(g, &len);
    CHECK(realmrun_game_load(loaded, buf, len, g->map, &cfg) == REALMRUN_OK);
    CHECK(realmrun_fog_explored(&loaded->fog, 1, 0, 7));
    CHECK(!realmrun_fog_explored(&loaded->fog, 3, 7, 0));
    allies[1][3] = allies[3][1] = 1;
    realmrun_fog_sync_allies(&loaded->fog, &allies[0][0], loaded->side_count);
    CHECK(realmrun_fog_explored(&loaded->fog, 3, 7, 0));
    CHECK(!realmrun_fog_visible(&loaded->fog, 3, 7, 0));
    CHECK(!realmrun_fog_explored(&loaded->fog, 3, 0, 7));
    CHECK(!realmrun_fog_visible(&loaded->fog, 3, 0, 7));

    uint8_t *v1 = malloc(len);
    realmrun_game *v1_loaded = calloc(1, sizeof(*v1_loaded));
    CHECK(v1 != NULL && v1_loaded != NULL);
    size_t v1_len = v1_downgrade(g, buf, len, v1);
    CHECK(realmrun_game_load(v1_loaded, v1, v1_len, g->map, &cfg) == REALMRUN_OK);
    memset(allies, 0, sizeof(allies));
    allies[1][3] = allies[3][1] = 1;
    realmrun_fog_sync_allies(&v1_loaded->fog, &allies[0][0], v1_loaded->side_count);
    CHECK(!realmrun_fog_visible(&v1_loaded->fog, 1, 0, 7));
    CHECK(!realmrun_fog_visible(&v1_loaded->fog, 3, 0, 7));
    CHECK(realmrun_fog_explored(&v1_loaded->fog, 1, 7, 0));
    CHECK(!realmrun_fog_explored(&v1_loaded->fog, 3, 0, 7));
    CHECK(!realmrun_fog_explored(&v1_loaded->fog, 3, 7, 0));
    CHECK(!realmrun_fog_visible(&v1_loaded->fog, 3, 7, 0));
    int city_index;
    for (city_index = 0; city_index < v1_loaded->cities.count; city_index++) {
        const realmrun_city *c = &v1_loaded->cities.cities[city_index];
        if (!c->razed && c->side == 1) {
            CHECK(realmrun_fog_explored(&v1_loaded->fog, 3, c->x, c->y));
            break;
        }
    }
    CHECK(city_index < v1_loaded->cities.count);
    free(v1);
    realmrun_game_free(v1_loaded);
    free(v1_loaded);

    free(buf);
    realmrun_city *side2_city = realmrun_city_at(&g->cities, city_of_side(g, 2));
    side2_city->x = 1;
    memset(allies, 0, sizeof(allies));
    realmrun_fog_sync_allies(&g->fog, &allies[0][0], g->side_count);
    realmrun_game_refresh_side_fog(g, 2);
    CHECK(!realmrun_fog_visible(&g->fog, 1, 6, 6));
    CHECK(!realmrun_fog_visible(&g->fog, 2, 6, 6));
    CHECK(realmrun_game_sage_reveal(g, 1, 6, 6, 0) == REALMRUN_OK);
    buf = save_blob(g, &len);
    uint8_t *v10 = malloc(len);
    CHECK(v10 != NULL);
    size_t v10_len = v10_downgrade(g, buf, len, v10);
    CHECK(realmrun_game_load(loaded, v10, v10_len, g->map, &cfg) == REALMRUN_OK);
    CHECK(realmrun_fog_visible(&loaded->fog, 1, 6, 6));
    size_t re_len;
    uint8_t *re_buf = save_blob(loaded, &re_len);
    realmrun_game *reloaded = calloc(1, sizeof(*reloaded));
    CHECK(reloaded != NULL);
    CHECK(realmrun_game_load(reloaded, re_buf, re_len, g->map, &cfg) == REALMRUN_OK);
    CHECK(realmrun_fog_visible(&reloaded->fog, 1, 6, 6));
    size_t reveal_byte = reloaded->fog.stride + ((6u * reloaded->fog.width + 6u) >> 3);
    uint8_t reveal_bit = (uint8_t)(1u << ((6u * reloaded->fog.width + 6u) & 7u));
    CHECK((reloaded->legacy_vis[reveal_byte] & reveal_bit) != 0);
    CHECK((reloaded->spell_vis[reveal_byte] & reveal_bit) == 0);
    free(re_buf);

    int slot = realmrun_stack_spawn(&loaded->stacks, 1, 6, 6, REALMRUN_MOVE_LAND);
    CHECK(slot >= 0);
    CHECK(realmrun_stack_add_unit_typed(
        realmrun_stack_at(&loaded->stacks, slot),
        (realmrun_unit){.move_max = 10, .move_points = 10},
        REALMRUN_MOVE_LAND, 0) == REALMRUN_OK);
    realmrun_fog_reveal(&loaded->fog, 1, 6, 6, 0);
    CHECK((loaded->legacy_vis[reveal_byte] & reveal_bit) != 0);
    re_buf = save_blob(loaded, &re_len);
    CHECK(realmrun_game_load(reloaded, re_buf, re_len, g->map, &cfg) == REALMRUN_OK);
    CHECK(realmrun_fog_visible(&reloaded->fog, 1, 6, 6));
    CHECK((reloaded->spell_vis[reveal_byte] & reveal_bit) == 0);
    CHECK((reloaded->legacy_vis[reveal_byte] & reveal_bit) != 0);
    CHECK((reloaded->fog.own_bits[(size_t)reloaded->side_count * reloaded->fog.stride +
                                reveal_byte] & reveal_bit) != 0);
    realmrun_game_free(reloaded);
    free(reloaded);
    free(re_buf);
    free(v10);
    free(buf);
    realmrun_game_free(loaded);
    realmrun_game_free(g);
    free(loaded);
    free(g);
}

static void test_v14_reload_sight(const realmrun_scenario *scn)
{
    realmrun_game_config cfg = base_cfg();
    cfg.sight = 4;
    realmrun_game *g = calloc(1, sizeof(*g));
    realmrun_game *loaded = calloc(1, sizeof(*loaded));
    CHECK(g != NULL && loaded != NULL);
    CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);
    const unsigned x[] = {0, 1, 3};
    int slots[3];
    for (int i = 0; i < 3; i++) {
        slots[i] = realmrun_stack_spawn(&g->stacks, i == 0 ? 1 : 2, x[i], 7,
                                       REALMRUN_MOVE_LAND);
        CHECK(slots[i] >= 0);
        CHECK(realmrun_stack_add_unit_typed(
            realmrun_stack_at(&g->stacks, slots[i]),
            (realmrun_unit){.move_max = 10, .move_points = 10},
            REALMRUN_MOVE_LAND, 0) == REALMRUN_OK);
    }
    realmrun_game_refresh_side_fog(g, 1);
    CHECK(realmrun_fog_visible(&g->fog, 1, 3, 7));
    CHECK(realmrun_game_stack_visible_to(
        g, realmrun_stack_at_const(&g->stacks, slots[2]), 1, 0));

    size_t len = 0;
    uint8_t *blob = save_blob(g, &len);
    cfg.sight = 1;
    CHECK(realmrun_game_load(loaded, blob, len, g->map, &cfg) == REALMRUN_OK);
    const realmrun_stack *near = realmrun_stack_at_const(&loaded->stacks, slots[1]);
    const realmrun_stack *far = realmrun_stack_at_const(&loaded->stacks, slots[2]);
    CHECK(near && near->side == 2 && near->x == 1 && near->y == 7);
    CHECK(far && far->side == 2 && far->x == 3 && far->y == 7);
    CHECK(realmrun_fog_visible(&loaded->fog, 1, 3, 7) == 0);
    CHECK(realmrun_game_stack_visible_to(loaded, far, 1, 0) == 0);
    CHECK(realmrun_fog_explored(&loaded->fog, 1, 3, 7));
    CHECK(realmrun_fog_visible(&loaded->fog, 1, 1, 7));
    CHECK(realmrun_game_stack_visible_to(loaded, near, 1, 0));

    free(blob);
    realmrun_game_free(loaded);
    realmrun_game_free(g);
    free(loaded);
    free(g);
}

static void test_prev14_fog_does_not_expand(const realmrun_scenario *scn)
{
    realmrun_game_config cfg = base_cfg();
    cfg.sight = 1;
    realmrun_game *g = calloc(1, sizeof(*g));
    CHECK(g != NULL);
    CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);
    size_t stride = g->fog.stride;
    size_t explored = stride, visible = ((size_t)g->side_count + 1u) * stride;
    uint8_t expected[(GW * GH + 7) / 8] = {[1] = 1u << 1}; /* Alpha at (1,1). */
    CHECK(stride == sizeof(expected));
    memset(g->fog.bits + explored, 0, stride);
    memset(g->fog.bits + visible, 0, stride);
    realmrun_fog_reveal(&g->fog, 1, 1, 1, 0);

    size_t len;
    uint8_t *blob = save_blob(g, &len);
    uint8_t *legacy = malloc(len);
    CHECK(legacy != NULL);
    size_t legacy_len = v10_downgrade(g, blob, len, legacy);
    CHECK(realmrun_game_load(g, legacy, legacy_len, realmrun_scenario_map(scn), &cfg)
          == REALMRUN_OK);
    CHECK(memcmp(g->fog.bits + visible, expected, stride) == 0);
    CHECK(memcmp(g->fog.bits + explored, expected, stride) == 0);
    CHECK(memcmp(g->fog.own_bits + visible, expected, stride) == 0);
    CHECK(memcmp(g->fog.own_bits + explored, expected, stride) == 0);
    CHECK((g->legacy_vis[explored + 1u] & expected[1]) == 0);

    free(legacy);
    free(blob);
    realmrun_game_free(g);
    free(g);
}

static void test_prev14_relocation_to_neutral_city(const realmrun_scenario *scn)
{
    realmrun_game_config cfg = base_cfg();
    cfg.sight = 1;
    realmrun_game *g = calloc(1, sizeof(*g));
    CHECK(g != NULL);
    CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);
    realmrun_stack_pool_init(&g->stacks);
    int slot = realmrun_stack_spawn(&g->stacks, 1, 4, 2, REALMRUN_MOVE_LAND);
    CHECK(slot >= 0);
    CHECK(realmrun_stack_add_unit_typed(realmrun_stack_at(&g->stacks, slot),
        (realmrun_unit){.move_max = 10, .move_points = 10}, REALMRUN_MOVE_LAND, 0)
          == REALMRUN_OK);
    realmrun_fog_begin_turn(&g->fog, 1);
    realmrun_fog_reveal(&g->fog, 1, 1, 1, 0);

    size_t len;
    uint8_t *blob = save_blob(g, &len);
    uint8_t *legacy = malloc(len);
    CHECK(legacy != NULL);
    size_t legacy_len = v10_downgrade(g, blob, len, legacy);

    uint8_t terrain[REALMRUN_TERRAIN_SIZE] = {0};
    terrain[0] = 1u;
    memcpy(terrain + 6u, "pln", sizeof("pln"));
    cfg.terrain_blob = terrain;
    cfg.terrain_len = sizeof(terrain);
    realmrun_map map = *g->map;
    uint8_t cells[GMAP_FILE - REALMRUN_MAP_HEADER] = {0};
    /* Only the neutral city's (4,3) tile is passable around (4,2). */
    for (unsigned y = 1; y <= 3; y++)
        for (unsigned x = 3; x <= 5; x++)
            cells[(y * map.row_stride + x) * REALMRUN_MAP_CELL] = 1u;
    cells[(3u * map.row_stride + 4u) * REALMRUN_MAP_CELL] = 0u;
    map.cells = cells;

    CHECK(realmrun_game_load(g, legacy, legacy_len, &map, &cfg) == REALMRUN_OK);
    const realmrun_stack *stack = realmrun_stack_at_const(&g->stacks, slot);
    CHECK(stack && stack->count == 1 && stack->move_type == REALMRUN_MOVE_LAND &&
          stack->x == 4u && stack->y == 3u);
    CHECK(realmrun_fog_visible(&g->fog, 1, 1, 1));
    CHECK(!realmrun_fog_visible(&g->fog, 1, 4, 3));

    free(legacy);
    free(blob);
    realmrun_game_free(g);
    free(g);
}

static void test_v10_relocation_fog(const realmrun_scenario *scn)
{
    uint8_t trn[REALMRUN_TERRAIN_SIZE] = {0};
    trn[0] = 2u;
    memcpy(trn + 6u, "pln", sizeof("pln"));
    memcpy(trn + 15u, "wtr", sizeof("wtr"));
    memcpy(trn + 434u, "nvl", sizeof("nvl"));
    memcpy(trn + 443u, "fly", sizeof("fly"));
    memset(trn + 448u, 0xFFu, 20u);

    realmrun_game_config cfg = base_cfg();
    cfg.sight = 1;
    realmrun_game *g = calloc(1, sizeof(*g));
    realmrun_game *loaded = calloc(1, sizeof(*loaded));
    CHECK(g != NULL && loaded != NULL);
    CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);
    int slot = realmrun_stack_spawn(&g->stacks, 1, 4, 7, REALMRUN_MOVE_LAND);
    realmrun_stack *stack = realmrun_stack_at(&g->stacks, slot);
    CHECK(realmrun_stack_add_unit_typed(
        stack, (realmrun_unit){.move_max = 10, .move_points = 10},
        REALMRUN_MOVE_LAND, 0) == REALMRUN_OK);
    realmrun_game_refresh_side_fog(g, 1);
    CHECK(realmrun_fog_visible(&g->fog, 1, 5, 7));
    CHECK(!realmrun_fog_visible(&g->fog, 1, 7, 0));
    CHECK(realmrun_game_sage_reveal(g, 1, 7, 0, NULL) == REALMRUN_OK);

    size_t len = 0;
    uint8_t *blob = save_blob(g, &len);
    uint8_t *v10 = malloc(len);
    CHECK(v10 != NULL);
    size_t v10_len = v10_downgrade(g, blob, len, v10);

    realmrun_map wmap = *g->map;
    uint8_t cells[GMAP_FILE - REALMRUN_MAP_HEADER];
    memcpy(cells, wmap.cells, sizeof(cells));
    cells[(7u * wmap.row_stride + 4u) * REALMRUN_MAP_CELL] = 1u;
    wmap.cells = cells;
    cfg.terrain_blob = trn;
    cfg.terrain_len = sizeof(trn);
    CHECK(realmrun_game_load(loaded, v10, v10_len, &wmap, &cfg) == REALMRUN_OK);
    const realmrun_stack *relocated = realmrun_stack_at_const(&loaded->stacks, slot);
    CHECK(relocated && relocated->x == 3 && relocated->y == 6);
    CHECK(realmrun_fog_explored(&loaded->fog, 1, 5, 7));
    CHECK(!realmrun_fog_visible(&loaded->fog, 1, 5, 7));
    CHECK(realmrun_fog_visible(&loaded->fog, 1, 7, 0));

    size_t own_exp_off = loaded->fog.stride;
    size_t own_vis_off = (size_t)(loaded->fog.side_count + 1) * loaded->fog.stride;
    CHECK(loaded->legacy_vis != NULL && loaded->spell_vis != NULL);
    CHECK((loaded->legacy_vis[own_exp_off] & (1u << 7)) != 0);
    CHECK((loaded->spell_vis[own_exp_off] & (1u << 7)) == 0);
    realmrun_game_refresh_side_fog(loaded, 1);
    CHECK(realmrun_fog_visible(&loaded->fog, 1, 7, 0));
    CHECK((loaded->fog.own_bits[own_exp_off] & (1u << 7)) == 0);
    CHECK((loaded->fog.own_bits[own_vis_off] & (1u << 7)) == 0);

    uint8_t allies[REALMRUN_GAME_MAX_SIDES][REALMRUN_GAME_MAX_SIDES] = {{0}};
    allies[1][3] = allies[3][1] = 1;
    realmrun_fog_sync_allies(&loaded->fog, &allies[0][0], loaded->side_count);
    CHECK(!realmrun_fog_explored(&loaded->fog, 3, 7, 0));
    CHECK(!realmrun_fog_visible(&loaded->fog, 3, 7, 0));
    realmrun_game_refresh_side_fog(loaded, 1);
    CHECK((loaded->legacy_vis[own_exp_off] & (1u << 7)) == 0);

    CHECK(realmrun_game_load(loaded, v10, v10_len, &wmap, &cfg) == REALMRUN_OK);
    CHECK(realmrun_fog_visible(&loaded->fog, 1, 7, 0));
    memset(allies, 0, sizeof(allies));
    allies[1][2] = allies[2][1] = 1;
    realmrun_fog_reveal(&loaded->fog, 2, 7, 0, 0);
    realmrun_fog_sync_allies(&loaded->fog, &allies[0][0], loaded->side_count);
    realmrun_game_refresh_side_fog(loaded, 2);
    CHECK(!realmrun_fog_visible(&loaded->fog, 2, 7, 0));
    CHECK(realmrun_fog_visible(&loaded->fog, 1, 7, 0));
    CHECK((loaded->legacy_vis[own_exp_off] & (1u << 7)) != 0);

    CHECK(loaded->current == 1);
    realmrun_game_begin_turn(loaded);
    CHECK(!realmrun_fog_visible(&loaded->fog, 1, 7, 0));
    CHECK((loaded->legacy_vis[own_exp_off] & (1u << 7)) == 0);

    free(v10);
    free(blob);
    realmrun_game_free(loaded);
    realmrun_game_free(g);
    free(loaded);
    free(g);
}

static void test_v10_naval_city_relocation(const realmrun_scenario *scn)
{
    realmrun_game_config cfg = base_cfg();
    realmrun_game *g = calloc(1, sizeof(*g));
    realmrun_game *loaded = calloc(1, sizeof(*loaded));
    CHECK(g != NULL && loaded != NULL);
    CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);
    const realmrun_city *city = realmrun_city_at_const(&g->cities, city_of_side(g, 1));
    int slot = realmrun_stack_spawn(&g->stacks, 1, city->x, city->y, REALMRUN_MOVE_LAND);
    realmrun_stack *fleet = realmrun_stack_at(&g->stacks, slot);
    for (int u = 0; u < 2; u++) {
        CHECK(realmrun_stack_add_unit_typed(fleet,
            (realmrun_unit){.kind = 0, .move_max = 10, .move_points = 10},
            REALMRUN_MOVE_LAND, 0) == REALMRUN_OK);
    }
    fleet->move_type = REALMRUN_MOVE_NAVAL;

    size_t len = 0;
    uint8_t *blob = save_blob(g, &len);
    uint8_t *v10 = malloc(len);
    CHECK(v10 != NULL);
    size_t v10_len = v10_downgrade(g, blob, len, v10);

    uint8_t trn[REALMRUN_TERRAIN_SIZE] = {0};
    trn[0] = 2u;
    memcpy(trn + 6u, "pln", sizeof("pln"));
    memcpy(trn + 15u, "wtr", sizeof("wtr"));
    memcpy(trn + 434u, "nvl", sizeof("nvl"));
    memcpy(trn + 443u, "fly", sizeof("fly"));
    memset(trn + 448u, 0xFFu, 20u);
    cfg.terrain_blob = trn;
    cfg.terrain_len = sizeof(trn);
    realmrun_map map = *g->map;
    uint8_t cells[GMAP_FILE - REALMRUN_MAP_HEADER] = {0};
    unsigned launch_x = city->x + 2u, launch_y = city->y + 1u;
    cells[(launch_y * map.row_stride + launch_x) * REALMRUN_MAP_CELL] = 1u;
    map.cells = cells;

    CHECK(realmrun_game_load(loaded, v10, v10_len, &map, &cfg) == REALMRUN_OK);
    const realmrun_stack *relocated = realmrun_stack_at_const(&loaded->stacks, slot);
    CHECK(relocated && relocated->x == launch_x && relocated->y == launch_y &&
          relocated->move_type == REALMRUN_MOVE_NAVAL && relocated->count == 2 &&
          relocated->unit_move_types[0] == REALMRUN_MOVE_LAND &&
          relocated->unit_move_types[1] == REALMRUN_MOVE_LAND);

    free(v10);
    free(blob);
    realmrun_game_free(loaded);
    realmrun_game_free(g);
    free(loaded);
    free(g);
}

static void test_attack_surviving_flyer(const realmrun_scenario *scn)
{
    realmrun_arm arms[2] = {
        {.raw_len = sizeof(arms[0].raw)},
        {.raw_len = sizeof(arms[1].raw)},
    };
    arms[0].stats[REALMRUN_ARM_STAT_STRENGTH] = 1;
    arms[0].stats[REALMRUN_ARM_STAT_HITS] = 1;
    arms[1].stats[REALMRUN_ARM_STAT_STRENGTH] = 9;
    arms[1].stats[REALMRUN_ARM_STAT_HITS] = 1;
    memcpy(arms[1].raw + REALMRUN_COMBAT_ARM_ABILITY_OFF, "fly", sizeof("fly"));

    realmrun_game *g = calloc(1, sizeof(*g));
    realmrun_game_config cfg = base_cfg();
    cfg.arms = arms;
    cfg.arm_count = 2;
    CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);
    int atk = realmrun_stack_spawn(&g->stacks, 1, 5, 0, REALMRUN_MOVE_LAND);
    int def = realmrun_stack_spawn(&g->stacks, 2, 6, 0, REALMRUN_MOVE_LAND);
    realmrun_stack *attacker = realmrun_stack_at(&g->stacks, atk);
    realmrun_stack *defender = realmrun_stack_at(&g->stacks, def);
    CHECK(realmrun_stack_add_unit(attacker, (realmrun_unit){.kind = 0, .move_points = 10, .move_max = 10}) == REALMRUN_OK);
    CHECK(realmrun_stack_add_unit(defender, (realmrun_unit){.kind = 0}) == REALMRUN_OK);
    CHECK(realmrun_stack_add_unit(defender, (realmrun_unit){.kind = 1}) == REALMRUN_OK);
    realmrun_game_recompute_stack_move_type(g, defender);
    CHECK(defender->move_type == REALMRUN_MOVE_LAND);

    /* This seed lets the attacker kill the ground unit before the flyer strikes. */
    realmrun_rng_seed(&g->rng, 42);
    realmrun_game_refresh_side_fog(g, 1);
    CHECK(realmrun_game_attack(g, atk, 6, 0, &g->rng, NULL) == REALMRUN_OK);
    defender = realmrun_stack_at(&g->stacks, def);
    CHECK(defender && defender->count == 1 && defender->units[0].kind == 1 &&
          defender->move_type == REALMRUN_MOVE_FLYING);

    realmrun_game_free(g);
    free(g);
}

static void test_mapless_vector_coordinate_overflow(void)
{
    realmrun_game *g = calloc(1, sizeof(*g));
    CHECK(g != NULL);
    g->side_count = 3;
    g->current = 1;
    g->sides[1].active = 1;
    g->sides[2].active = 1;
    g->cities.count = 2;
    g->cities.cities[0] = (realmrun_city){ .side = 1, .selected = -1 };
    g->cities.cities[1] = (realmrun_city){ .x = UINT16_MAX, .side = 1, .selected = -1 };
    realmrun_stack_pool_init(&g->stacks);

    realmrun_unit unit = { .kind = 3, .move_max = 7 };
    CHECK(realmrun_game_enqueue_vector(g, 0, 1, unit, REALMRUN_MOVE_LAND, 1) == REALMRUN_OK);
    g->cities.cities[0].side = 2;
    const uint16_t blockers[][2] = {{0, 0}, {UINT16_MAX, 0}, {UINT16_MAX, 1}};
    for (size_t i = 0; i < sizeof(blockers) / sizeof(blockers[0]); i++) {
        int idx = realmrun_stack_spawn(&g->stacks, 2, blockers[i][0], blockers[i][1],
                                      REALMRUN_MOVE_LAND);
        CHECK(idx >= 0);
        CHECK(realmrun_stack_add_unit(realmrun_stack_at(&g->stacks, idx), unit) == REALMRUN_OK);
    }

    realmrun_game_begin_turn(g);
    CHECK(g->vector_queue[0].active && g->vector_queue[0].retry_turns == 1u);
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, i);
        CHECK(!s || s->side == 2);
    }
    free(g);
}

static void test_save_vector_queue_fifo(const realmrun_scenario *scn)
{
    realmrun_game_config cfg = base_cfg();
    realmrun_game *g = calloc(1, sizeof(*g));
    realmrun_game *loaded = calloc(1, sizeof(*loaded));
    CHECK(g != NULL && loaded != NULL);
    CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);
    g->cities.cities[0].side = 1;
    g->cities.cities[0].razed = 0;
    g->cities.cities[1].side = 1;
    g->cities.cities[1].razed = 0;
    realmrun_stack_pool_init(&g->stacks);

    realmrun_unit unit = {.kind = 3, .move_max = 7};
    CHECK(realmrun_game_enqueue_vector(g, 0, 1, unit, REALMRUN_MOVE_LAND, 1)
          == REALMRUN_OK);
    unit.kind = 4;
    CHECK(realmrun_game_enqueue_vector(g, 0, 1, unit, REALMRUN_MOVE_LAND, 2)
          == REALMRUN_OK);
    g->current = 1;
    realmrun_game_begin_turn(g);
    int pending = 0;
    for (int i = 0; i < REALMRUN_VECTOR_QUEUE_MAX; i++) {
        const realmrun_vector_transit *entry = &g->vector_queue[i];
        if (entry->active) {
            CHECK(entry->kind == 4 && entry->turns_left == 1);
            pending++;
        }
    }
    CHECK(pending == 1);
    unit.kind = 5;
    CHECK(realmrun_game_enqueue_vector(g, 0, 1, unit, REALMRUN_MOVE_LAND, 1)
          == REALMRUN_OK);
    CHECK(g->vector_queue[0].kind == 4 && g->vector_queue[1].kind == 5);

    size_t len = 0;
    uint8_t *blob = save_blob(g, &len);
    CHECK(realmrun_game_load(loaded, blob, len, realmrun_scenario_map(scn), &cfg)
          == REALMRUN_OK);
    CHECK(loaded->vector_queue[0].kind == 4 && loaded->vector_queue[1].kind == 5);

    free(blob);
    realmrun_game_free(loaded);
    free(loaded);
    realmrun_game_free(g);
    free(g);
}

static void flying_production_lookup(const char *tag, realmrun_unit_spec *out, void *user)
{
    realmrun_unit_spec_neutral(tag, out, user);
    out->move_type = REALMRUN_MOVE_FLYING;
    out->build_turns = 3;
}

static void naval_production_lookup(const char *tag, realmrun_unit_spec *out, void *user)
{
    realmrun_unit_spec_neutral(tag, out, user);
    out->move_type = REALMRUN_MOVE_NAVAL;
}

static void test_naval_production_without_terrain(const realmrun_scenario *scn)
{
    realmrun_game_config cfg = base_cfg();
    cfg.lookup = naval_production_lookup;
    realmrun_game *g = calloc(1, sizeof(*g));
    CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);
    CHECK(g->terrain_len == 0);
    realmrun_city *c = realmrun_city_at(&g->cities, city_of_side(g, g->current));
    CHECK(realmrun_city_select(c, 0, cfg.lookup, NULL) == REALMRUN_OK);
    c->turns_left = 1;

    realmrun_game_begin_turn(g);
    CHECK(realmrun_game_side_stack_count(g, c->side) == 1);
    int delivered = 0;
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, i);
        if (s && s->side == c->side && s->x == c->x && s->y == c->y &&
            s->move_type == REALMRUN_MOVE_NAVAL && realmrun_stack_naval_kind(s) == 1)
            delivered = 1;
    }
    CHECK(delivered);
    realmrun_game_free(g);
    free(g);
}

static void test_vector_lookup_overrides_arm(const realmrun_scenario *scn)
{
    const realmrun_arm arm = {0};
    realmrun_game_config cfg = base_cfg();
    cfg.arms = &arm;
    cfg.arm_count = 1;
    cfg.lookup = flying_production_lookup;
    realmrun_game *g = calloc(1, sizeof(*g));
    CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);
    realmrun_city *src = &g->cities.cities[0];
    g->cities.cities[1].side = src->side;
    src->vector_to = 1;
    src->selected = 0;
    src->turns_left = 1;

    realmrun_game_begin_turn(g);
    CHECK(g->vector_queue[0].active && g->vector_queue[0].turns_left == 2);
    CHECK(g->vector_queue[0].move_type == REALMRUN_MOVE_FLYING);
    CHECK(src->turns_left == 3);

    size_t len = 0;
    uint8_t *blob = save_blob(g, &len);
    CHECK(realmrun_game_load(g, blob, len, realmrun_scenario_map(scn), &cfg) == REALMRUN_OK);
    CHECK(g->vector_queue[0].active && g->vector_queue[0].move_type == REALMRUN_MOVE_FLYING);
    realmrun_game_begin_turn(g);
    CHECK(g->vector_queue[0].turns_left == 1);
    CHECK(g->cities.cities[0].turns_left == 2);

    free(blob);
    realmrun_game_free(g);
    free(g);
}

static void test_save_vector_queue(const realmrun_scenario *scn)
{
    realmrun_game *g = calloc(1, sizeof(*g));
    realmrun_game *loaded = calloc(1, sizeof(*loaded));
    realmrun_game_config cfg = base_cfg();
    CHECK(g != NULL && loaded != NULL);
    CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);
    g->cities.cities[1].side = g->cities.cities[0].side;

    const realmrun_unit unit = {.kind = 3, .move_max = 7, .blessed = 1, .medal_rank = 3, .strength_delta = -2, .hits_delta = -1};
    CHECK(g->terrain_len == 0);
    CHECK(realmrun_game_enqueue_vector(g, 0, 1, unit, REALMRUN_MOVE_NAVAL, 1)
          == REALMRUN_E_INVALID);
    CHECK(realmrun_game_enqueue_vector(
              g, 0, 1,
              (realmrun_unit){.kind = REALMRUN_GAME_HERO_KIND_BASE, .move_max = 7},
              REALMRUN_MOVE_NAVAL, 1) == REALMRUN_E_INVALID);
    CHECK(realmrun_game_enqueue_vector(g, 0, 1, unit, REALMRUN_MOVE_LAND, 2)
          == REALMRUN_OK);

    size_t len = 0;
    uint8_t *blob = save_blob(g, &len);
    CHECK(realmrun_game_load(loaded, blob, len, realmrun_scenario_map(scn), &cfg)
          == REALMRUN_OK);
    const realmrun_vector_transit *entry = &loaded->vector_queue[0];
    CHECK(entry->active == 1);
    CHECK(entry->turns_left == 2);
    CHECK(entry->src_city == 0);
    CHECK(entry->dst_city == 1);
    CHECK(entry->kind == unit.kind);
    CHECK(entry->move_max == unit.move_max);
    CHECK(entry->blessed == 1);
    CHECK(entry->medal_rank == 3);
    CHECK(entry->strength_delta == -2);
    CHECK(entry->hits_delta == -1);
    {
        uint8_t *bad_blob = malloc(len);
        CHECK(bad_blob != NULL);
        memcpy(bad_blob, blob, len);
        size_t ttail = 2u + (g->terrain_len <= REALMRUN_TERRAIN_SIZE ? g->terrain_len : REALMRUN_TERRAIN_SIZE);
        size_t entry_off = len - ttail - 16u;
        bad_blob[entry_off + 10u] = bad_blob[entry_off + 8u];
        bad_blob[entry_off + 11u] = bad_blob[entry_off + 9u];

        realmrun_game *bad_loaded = calloc(1, sizeof(*bad_loaded));
        CHECK(bad_loaded != NULL);
        CHECK(realmrun_game_load(bad_loaded, bad_blob, len, realmrun_scenario_map(scn), &cfg)
              == REALMRUN_E_INVALID);
        free(bad_loaded);
        free(bad_blob);
    }

    for (int i = 0; i < g->cities.count; i++)
        if (g->cities.cities[i].side == 1) g->cities.cities[i].side = 2;
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        realmrun_stack *s = realmrun_stack_at(&g->stacks, i);
        if (s && s->side == 1) realmrun_stack_free(&g->stacks, i);
    }
    realmrun_game_end_turn(g);
    CHECK(g->sides[1].active == 0);
    for (int q = 0; q < REALMRUN_VECTOR_QUEUE_MAX; q++)
        CHECK(g->vector_queue[q].active == 0);

    loaded->sides[1].active = 0;
    realmrun_game_begin_turn(loaded);
    CHECK(loaded->vector_queue[0].active == 0);

    realmrun_game *gv = calloc(1, sizeof(*gv));
    CHECK(gv != NULL && realmrun_game_init(gv, scn, &cfg) == REALMRUN_OK);
    for (int i = 0; i < gv->cities.count; i++)
        if (i > 1 && gv->cities.cities[i].side == 1) gv->cities.cities[i].side = 2;
    gv->cities.cities[0].side = 1;
    gv->cities.cities[0].razed = 0;
    gv->cities.cities[1].side = 1;
    gv->cities.cities[1].razed = 0;
    CHECK(realmrun_game_enqueue_vector(gv, 0, 1, unit, REALMRUN_MOVE_LAND, 1) == REALMRUN_OK);
    gv->cities.cities[0].side = 2;
    for (int i = 0; i < REALMRUN_STACK_POOL; i++)
        realmrun_stack_free(&gv->stacks, i);
    const unsigned c0x = gv->cities.cities[0].x;
    const unsigned c0y = gv->cities.cities[0].y;
    const unsigned cx = gv->cities.cities[1].x;
    const unsigned cy = gv->cities.cities[1].y;
    int block[4];
    for (int k = 0; k < 4; k++) {
        unsigned bx = cx + (unsigned)(k & 1);
        unsigned by = cy + (unsigned)(k >> 1);
        block[k] = realmrun_stack_spawn(&gv->stacks, 2, bx, by, REALMRUN_MOVE_LAND);
        CHECK(block[k] >= 0);
        CHECK(realmrun_stack_add_unit(realmrun_stack_at(&gv->stacks, block[k]),
                                      (realmrun_unit){.kind = 0, .move_max = 7, .move_points = 7}) == REALMRUN_OK);
    }
    gv->current = 1;
    realmrun_game_begin_turn(gv);
    CHECK(gv->vector_queue[0].active == 1 && gv->vector_queue[0].turns_left == 1);
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        const realmrun_stack *s = realmrun_stack_at_const(&gv->stacks, i);
        CHECK(!s || s->side != 1);
    }
    realmrun_stack_free(&gv->stacks, block[1]);
    gv->current = 1;
    realmrun_game_begin_turn(gv);
    CHECK(gv->vector_queue[0].active == 0);
    int delivered = 0;
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        const realmrun_stack *s = realmrun_stack_at_const(&gv->stacks, i);
        if (s && s->side == 1) {
            CHECK(s->x == cx + 1u && s->y == cy);
            CHECK(s->units[0].blessed == 1);
            CHECK(s->units[0].medal_rank == 3);
            CHECK(s->units[0].strength_delta == -2);
            CHECK(s->units[0].hits_delta == -1);
            delivered = 1;
        }
    }
    CHECK(delivered == 1);
    {
        uint8_t trn[REALMRUN_TERRAIN_SIZE] = {0};
        trn[0] = 2u;
        memcpy(trn + 6u, "pln", 4u);
        memcpy(trn + 15u, "wtr", 4u);
        memcpy(trn + 434u, "nvl", 4u);
        memcpy(trn + 443u, "fly", 4u);
        memset(trn + 448u, 0xFFu, 20u);
        memcpy(gv->terrain_blob, trn, sizeof(trn));
        gv->terrain_len = sizeof(trn);
        const realmrun_map *orig_vmap = gv->map;
        realmrun_map nmap = *orig_vmap;
        uint8_t *ncells = calloc(1, nmap.cell_bytes);
        CHECK(ncells != NULL);
        nmap.cells = ncells;
        gv->map = &nmap;
        for (int i = 0; i < REALMRUN_STACK_POOL; i++)
            realmrun_stack_free(&gv->stacks, i);
        gv->cities.cities[0].side = 1;
        CHECK(realmrun_game_enqueue_vector(gv, 0, 1, unit, REALMRUN_MOVE_NAVAL, 1) == REALMRUN_E_INVALID);
        unsigned wx = (cx + 2u < nmap.width) ? (cx + 2u) : (cx > 0u ? cx - 1u : 0u);
        ncells[(cy * nmap.row_stride + wx) * REALMRUN_MAP_CELL] = 1u;
        CHECK(realmrun_game_enqueue_vector(gv, 0, 1, unit, REALMRUN_MOVE_NAVAL, 1) == REALMRUN_E_INVALID);
        CHECK(c0x > 0u);
        const unsigned src_wx = c0x - 1u;
        for (int i = 0; i < gv->cities.count; i++) {
            const realmrun_city *city = &gv->cities.cities[i];
            CHECK(src_wx < city->x || src_wx > city->x + 1u ||
                  c0y < city->y || c0y > city->y + 1u);
        }
        ncells[(c0y * nmap.row_stride + src_wx) * REALMRUN_MAP_CELL] = 1u;
        int blocker = realmrun_stack_spawn(&gv->stacks, 2, wx, cy, REALMRUN_MOVE_NAVAL);
        CHECK(blocker >= 0);
        CHECK(realmrun_stack_add_unit(realmrun_stack_at(&gv->stacks, blocker),
                                      (realmrun_unit){.kind = 0, .move_max = 7, .move_points = 7}) == REALMRUN_OK);
        CHECK(realmrun_game_enqueue_vector(gv, 0, 1, unit, REALMRUN_MOVE_NAVAL, 1) == REALMRUN_OK);
        gv->cities.cities[0].side = 2;
        CHECK(cy > 0u);
        const unsigned transport_y = cy - 1u;
        ncells[(transport_y * nmap.row_stride + cx) * REALMRUN_MAP_CELL] = 1u;
        int transport = realmrun_stack_spawn(&gv->stacks, 1, cx, transport_y, REALMRUN_MOVE_LAND);
        CHECK(transport >= 0);
        realmrun_stack *passengers = realmrun_stack_at(&gv->stacks, transport);
        CHECK(realmrun_stack_add_unit_typed(passengers,
                  (realmrun_unit){.move_max = 7, .move_points = 7},
                  REALMRUN_MOVE_LAND, 0) == REALMRUN_OK);
        passengers->move_type = REALMRUN_MOVE_NAVAL;
        gv->current = 1;
        realmrun_game_begin_turn(gv);
        CHECK(gv->vector_queue[0].active == 1);
        for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
            const realmrun_stack *s = realmrun_stack_at_const(&gv->stacks, i);
            CHECK(!s || s->side != 1 || i == transport);
        }
        realmrun_stack_free(&gv->stacks, blocker);
        gv->current = 1;
        realmrun_game_begin_turn(gv);
        CHECK(gv->vector_queue[0].active == 0);
        size_t naval_len;
        uint8_t *naval_blob = save_blob(gv, &naval_len);
        realmrun_game *naval_loaded = calloc(1, sizeof(*naval_loaded));
        CHECK(naval_loaded != NULL);
        CHECK(realmrun_game_load(naval_loaded, naval_blob, naval_len, &nmap, &cfg) == REALMRUN_OK);
        const realmrun_game *games[] = {gv, naval_loaded};
        for (size_t j = 0; j < sizeof(games) / sizeof(games[0]); j++) {
            int ships = 0, transports = 0;
            for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
                const realmrun_stack *s = realmrun_stack_at_const(&games[j]->stacks, i);
                if (!s || s->side != 1) continue;
                CHECK(s->count == 1 && s->move_type == REALMRUN_MOVE_NAVAL);
                if (s->x == wx && s->y == cy && realmrun_stack_naval_kind(s) == 1)
                    ships++;
                else if (s->x == cx && s->y == transport_y && realmrun_stack_naval_kind(s) == 0)
                    transports++;
                else
                    CHECK(0);
            }
            CHECK(ships == 1 && transports == 1);
        }
        realmrun_game_free(naval_loaded);
        free(naval_loaded);
        free(naval_blob);
        gv->map = orig_vmap;
        gv->terrain_len = 0;
        free(ncells);
    }
    {
        for (int slot = 0; slot < REALMRUN_STACK_POOL; slot++)
            realmrun_stack_free(&gv->stacks, slot);
        memset(gv->vector_queue, 0, sizeof(gv->vector_queue));

        int active_sides = 0;
        for (int s = 1; s < gv->side_count; s++)
            if (gv->sides[s].active) active_sides++;
        int side_cap = REALMRUN_VECTOR_QUEUE_MAX / (active_sides > 0 ? active_sides : 1);
        if (side_cap < 1) side_cap = 1;

        gv->cities.cities[0].side = 1;
        gv->cities.cities[0].razed = 0;
        gv->cities.cities[1].side = 1;
        gv->cities.cities[1].razed = 0;
        for (int queued = 0; queued < side_cap; queued++)
            CHECK(realmrun_game_enqueue_vector(gv, 0, 1, unit, REALMRUN_MOVE_LAND, 2)
                  == REALMRUN_OK);
        CHECK(realmrun_game_enqueue_vector(gv, 0, 1, unit, REALMRUN_MOVE_LAND, 2)
              == REALMRUN_E_OVERRUN);
        if (gv->cities.count >= 4 && gv->side_count > 2 && gv->sides[2].active) {
            gv->cities.cities[2].side = 2;
            gv->cities.cities[2].razed = 0;
            gv->cities.cities[3].side = 2;
            gv->cities.cities[3].razed = 0;
            CHECK(realmrun_game_enqueue_vector(gv, 2, 3, unit, REALMRUN_MOVE_LAND, 2)
                  == REALMRUN_OK);
        }

        memset(gv->vector_queue, 0, sizeof(gv->vector_queue));
        for (int slot = 0; slot < REALMRUN_STACK_POOL; slot++)
            realmrun_stack_free(&gv->stacks, slot);
        for (int city = 0; city < gv->cities.count; city++)
            gv->cities.cities[city].side = 2;
        gv->cities.cities[0].side = 1;
        gv->cities.cities[0].razed = 0;
        gv->cities.cities[1].side = 1;
        gv->cities.cities[1].razed = 0;
        CHECK(realmrun_game_enqueue_vector(gv, 0, 1, unit, REALMRUN_MOVE_LAND, 1)
              == REALMRUN_OK);
        gv->cities.cities[0].side = 2;
        gv->cities.cities[1].selected = -1;

        /* Friendly land stacks legally share city tiles (stack_tile_conflict only forbids foreign or naval overlaps). */
        for (int slot = 0; slot < REALMRUN_STACK_POOL; slot++) {
            int blocker = realmrun_stack_spawn(&gv->stacks, 1, cx + ((unsigned)slot & 1u),
                                               cy + (((unsigned)slot >> 1) & 1u), REALMRUN_MOVE_LAND);
            if (blocker < 0) break;
            realmrun_stack *bs = realmrun_stack_at(&gv->stacks, blocker);
            for (int u = 0; u < REALMRUN_STACK_MAX_UNITS; u++) {
                CHECK(realmrun_stack_add_unit(bs,
                    (realmrun_unit){.kind = 0, .move_max = 7, .move_points = 7}) == REALMRUN_OK);
            }
        }
        gv->current = 1;
        realmrun_game_begin_turn(gv);
        CHECK(gv->vector_queue[0].active == 1 && gv->vector_queue[0].turns_left == 1 &&
              gv->vector_queue[0].retry_turns == 1);

        size_t retry_len = 0;
        uint8_t *retry_blob = save_blob(gv, &retry_len);
        realmrun_game *rloaded = calloc(1, sizeof(*rloaded));
        CHECK(rloaded != NULL);
        CHECK(realmrun_game_load(rloaded, retry_blob, retry_len, realmrun_scenario_map(scn), &cfg)
              == REALMRUN_OK);
        CHECK(rloaded->vector_queue[0].active == 1 && rloaded->vector_queue[0].retry_turns == 1);
        realmrun_game_free(rloaded);
        free(rloaded);
        free(retry_blob);

        for (unsigned r = 1; r < REALMRUN_VECTOR_RETRY_MAX; r++) {
            gv->current = 1;
            realmrun_game_begin_turn(gv);
            CHECK(gv->vector_queue[0].active == 1 &&
                  gv->vector_queue[0].retry_turns == (uint8_t)(r + 1));
        }
        gv->current = 1;
        realmrun_game_begin_turn(gv);
        CHECK(gv->vector_queue[0].active == 0);
    }
    realmrun_game_free(gv);
    free(gv);

    free(blob);
    realmrun_game_free(loaded);
    free(loaded);
    realmrun_game_free(g);
    free(g);
}

static void test_determinism(const realmrun_scenario *scn)
{
    realmrun_game *g1 = calloc(1, sizeof(*g1));
    realmrun_game *g2 = calloc(1, sizeof(*g2));
    realmrun_game_config cfg = base_cfg();
    CHECK(realmrun_game_init(g1, scn, &cfg) == REALMRUN_OK);
    CHECK(realmrun_game_init(g2, scn, &cfg) == REALMRUN_OK);
    script(g1, 6);
    script(g2, 6);
    size_t l1 = 0, l2 = 0;
    uint8_t *b1 = save_blob(g1, &l1);
    uint8_t *b2 = save_blob(g2, &l2);
    CHECK(l1 == l2 && memcmp(b1, b2, l1) == 0);
    free(b1); free(b2);
    realmrun_game_free(g1); free(g1);
    realmrun_game_free(g2); free(g2);
}

static void test_init_negatives(const realmrun_scenario *scn)
{
    realmrun_game g;
    realmrun_game_config cfg = base_cfg();
    CHECK(realmrun_game_init(NULL, scn, &cfg) == REALMRUN_E_INVALID);
    CHECK(realmrun_game_init(&g, NULL, &cfg) == REALMRUN_E_INVALID);
    CHECK(realmrun_game_init(&g, scn, NULL) == REALMRUN_E_INVALID);
    realmrun_game_free(NULL); /* safe */
}

/* W3CP F-08 feed ("Warlords III Code Patch by trixy"): the capture path must
 * journal every conquest with the previous owner, the acting side and a
 * monotonic sequence, and the bounded ring must keep the newest record. */
static void test_conquest_journal(const realmrun_scenario *scn)
{
    realmrun_game *g = calloc(1, sizeof(*g));
    realmrun_game_config cfg = base_cfg();
    CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);

    realmrun_conquest cq;
    CHECK(realmrun_game_last_conquest(g, &cq) == 0); /* nothing captured yet */

    /* Side 1 (the current side at init) captures side 2's city. */
    int c2 = city_of_side(g, 2);
    CHECK(c2 >= 0);
    uint8_t lvl = g->cities.cities[c2].level;
    CHECK(g->cities.cities[c2].side == 2);
    CHECK(realmrun_game_capture_city(g, c2, 1) == REALMRUN_OK);
    CHECK(realmrun_game_last_conquest(g, &cq) == 1);
    CHECK(cq.seq == 1);
    CHECK(cq.city_index == c2);
    CHECK(cq.prev_owner == 2);
    CHECK(cq.new_owner == 1);
    CHECK(cq.level == lvl);
    CHECK(cq.turn == g->turn);
    CHECK(cq.by_side == g->current);

    /* Recapturing the same city journals the flipped ownership with seq 2. */
    CHECK(realmrun_game_capture_city(g, c2, 2) == REALMRUN_OK);
    CHECK(realmrun_game_last_conquest(g, &cq) == 1);
    CHECK(cq.seq == 2);
    CHECK(cq.prev_owner == 1);
    CHECK(cq.new_owner == 2);

    /* Ring wrap: after more than REALMRUN_GAME_CONQUESTS_MAX captures the
     * newest record still reads back correctly and the seq keeps counting. */
    for (int i = 0; i < REALMRUN_GAME_CONQUESTS_MAX + 2; i++)
        CHECK(realmrun_game_capture_city(g, c2, 1) == REALMRUN_OK);
    CHECK(realmrun_game_last_conquest(g, &cq) == 1);
    CHECK(cq.seq == REALMRUN_GAME_CONQUESTS_MAX + 4);
    CHECK(cq.new_owner == 1);
    CHECK(g->conquest_seq == REALMRUN_GAME_CONQUESTS_MAX + 4);

    /* Bad index still rejected without journaling. */
    int before = g->conquest_seq;
    CHECK(realmrun_game_capture_city(g, -1, 1) == REALMRUN_E_INVALID);
    CHECK(realmrun_game_capture_city(g, g->cities.count, 1) == REALMRUN_E_INVALID);
    CHECK(g->conquest_seq == before);
    CHECK(realmrun_game_last_conquest(NULL, &cq) == 0);
    CHECK(realmrun_game_last_conquest(g, NULL) == 0);

    realmrun_game_free(g);
    free(g);
}

/* P1-FOW-SIGHT: the game resolves per-move-type reveal radii from the plugged
 * sights table (?), the shared cfg.sight override still wins, and the neutral
 * default (no table) keeps REALMRUN_FOG_SIGHT for every move type. */
static void test_per_move_type_sight(const realmrun_scenario *scn)
{
    realmrun_fog_sight_table sights;
    realmrun_fog_sight_table_neutral(&sights);
    sights.radius[REALMRUN_MOVE_LAND] = 1;
    sights.radius[REALMRUN_MOVE_NAVAL] = 2;
    sights.radius[REALMRUN_MOVE_FLYING] = 3;

    realmrun_game *g = calloc(1, sizeof(*g));
    realmrun_game_config cfg = base_cfg();
    cfg.sights = &sights;
    CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);
    CHECK(realmrun_game_sight_for(g, REALMRUN_MOVE_LAND) == 1);
    CHECK(realmrun_game_sight_for(g, REALMRUN_MOVE_NAVAL) == 2);
    CHECK(realmrun_game_sight_for(g, REALMRUN_MOVE_FLYING) == 3);
    CHECK(realmrun_game_city_sight(g) == REALMRUN_FOG_SIGHT); /* (?) default */
    CHECK(realmrun_game_sight_for(NULL, REALMRUN_MOVE_LAND) == REALMRUN_FOG_SIGHT);
    CHECK(realmrun_game_city_sight(NULL) == REALMRUN_FOG_SIGHT);

    /* A spawned stack resolves through its own move type. */
    int c1 = city_of_side(g, 1);
    CHECK(c1 >= 0);
    const realmrun_city *city = realmrun_city_at(&g->cities, c1);
    int si = realmrun_stack_spawn(&g->stacks, 1, city->x, city->y,
                                  REALMRUN_MOVE_FLYING);
    CHECK(si >= 0);
    const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, si);
    CHECK(s && realmrun_game_stack_sight(g, s) == 3);
    CHECK(realmrun_game_stack_sight(g, NULL) == realmrun_game_city_sight(g));

    int mixed_idx = realmrun_stack_spawn(&g->stacks, 1, 0, 7, REALMRUN_MOVE_LAND);
    realmrun_stack *mixed = realmrun_stack_at(&g->stacks, mixed_idx);
    realmrun_unit unit = {.move_max = 10, .move_points = 10};
    CHECK(mixed != NULL);
    CHECK(realmrun_stack_add_unit_typed(mixed, unit, REALMRUN_MOVE_LAND, 0) == REALMRUN_OK);
    CHECK(realmrun_stack_add_unit_typed(mixed, unit, REALMRUN_MOVE_FLYING, 0) == REALMRUN_OK);
    realmrun_game_refresh_side_fog(g, 1);
    CHECK(!realmrun_fog_visible(&g->fog, 1, 3, 7));
    uint8_t land_terrain[REALMRUN_TERRAIN_SIZE] = {[0] = 1, [6] = 'p'};
    realmrun_game_config land_cfg = cfg;
    land_cfg.terrain_blob = land_terrain;
    land_cfg.terrain_len = sizeof(land_terrain);
    realmrun_game *gland = calloc(1, sizeof(*gland));
    CHECK(gland != NULL);
    CHECK(realmrun_game_init(gland, scn, &land_cfg) == REALMRUN_OK);
    int land_idx = realmrun_stack_spawn(&gland->stacks, 1, 0, 7, REALMRUN_MOVE_LAND);
    realmrun_stack *land = realmrun_stack_at(&gland->stacks, land_idx);
    CHECK(land != NULL);
    *land = *mixed;
    realmrun_stack before;
    memcpy(&before, land, sizeof(before));
    CHECK(realmrun_game_split_stack(gland, land_idx, 1) == -1);
    CHECK(memcmp(land, &before, sizeof(before)) == 0);
    realmrun_game_free(gland);
    free(gland);
    int split_idx = realmrun_game_split_stack(g, mixed_idx, 1);
    const realmrun_stack *split = realmrun_stack_at_const(&g->stacks, split_idx);
    CHECK(mixed && mixed->move_type == REALMRUN_MOVE_LAND);
    CHECK(split && split->move_type == REALMRUN_MOVE_FLYING);
    CHECK(realmrun_fog_visible(&g->fog, 1, 3, 7));
    realmrun_game_free(g);
    free(g);

    /* No table attached: neutral (?) placeholder everywhere; a nonzero shared
     * cfg.sight override wins over every per-move-type slot. */
    g = calloc(1, sizeof(*g));
    cfg = base_cfg(); /* sights == NULL */
    CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);
    for (int mt = 0; mt < REALMRUN_MOVE_TYPE_COUNT; mt++)
        CHECK(realmrun_game_sight_for(g, mt) == REALMRUN_FOG_SIGHT);
    realmrun_game_free(g);
    free(g);

    g = calloc(1, sizeof(*g));
    cfg = base_cfg();
    cfg.sights = &sights;
    cfg.sight = 5; /* explicit shared override */
    CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);
    for (int mt = 0; mt < REALMRUN_MOVE_TYPE_COUNT; mt++)
        CHECK(realmrun_game_sight_for(g, mt) == 5);
    CHECK(realmrun_game_city_sight(g) == 5);
    realmrun_game_free(g);
    free(g);

    g = calloc(1, sizeof(*g));
    realmrun_fog_sight_table low_sights;
    realmrun_fog_sight_table_neutral(&low_sights);
    low_sights.radius[REALMRUN_MOVE_FLYING] = 1;
    realmrun_arm arm;
    memset(&arm, 0, sizeof(arm));
    cfg = base_cfg();
    cfg.sights = &low_sights;
    cfg.arms = &arm;
    cfg.arm_count = 1;
    CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);
    int fi = realmrun_stack_spawn(&g->stacks, 1, 0, 0, REALMRUN_MOVE_FLYING);
    CHECK(fi >= 0);
    CHECK(realmrun_game_stack_sight(g, realmrun_stack_at_const(&g->stacks, fi)) == 1);
    realmrun_game_free(g);
    free(g);
}

/* P3-COMBAT-STRATEGIC-EFFECTS: the survivor aftermath folds the measured
 * battle effects onto the live stack unit (S-P3-COMBAT-MEASURE-GUI, edtext.tex
 * ba53bfe8): Paralysis "dropping their Movement by 3" (permanent move_max -3,
 * floored at 1, remaining points capped), Curse "permanently removing a medal
 * & blessing" (blessing half — the medal half is stripped by the resolver),
 * plus the medal-rank persistence. No fixture needed: pure per-unit copy. */
static void test_unit_apply_battle(void)
{
    /* Medal promotion + paralysis + curse on a blessed mover. */
    realmrun_unit live;
    memset(&live, 0, sizeof(live));
    live.move_points = 10;
    live.move_max = 10;
    live.blessed = 1;
    live.medal_rank = 2;

    realmrun_combat_unit fought = realmrun_combat_unit_make("Vet", 5, 3, 0);
    fought.medal_rank = 3;
    fought.paralyzed_ever = 1;
    fought.cursed = 1;

    realmrun_game_unit_apply_battle(&live, &fought);
    CHECK(live.medal_rank == 3);  /* promotion persists */
    CHECK(live.move_max == 7);    /* measured Movement -3 */
    CHECK(live.move_points == 7); /* remaining capped to the new rating */
    CHECK(live.blessed == 0);     /* curse strips the blessing */

    /* Floor at 1: a slow army never drops to 0 (and is never RAISED). */
    live.move_max = 3;
    live.move_points = 3;
    realmrun_game_unit_apply_battle(&live, &fought);
    CHECK(live.move_max == 1 && live.move_points == 1);
    live.move_max = 1;
    live.move_points = 1;
    realmrun_game_unit_apply_battle(&live, &fought);
    CHECK(live.move_max == 1 && live.move_points == 1);
    live.move_max = 0;
    live.move_points = 0;
    realmrun_game_unit_apply_battle(&live, &fought);
    CHECK(live.move_max == 0 && live.move_points == 0);

    /* Nothing landed: rank still copies, movement/blessing untouched. */
    realmrun_unit calm;
    memset(&calm, 0, sizeof(calm));
    calm.move_points = 6;
    calm.move_max = 6;
    calm.blessed = 1;
    realmrun_combat_unit clean = realmrun_combat_unit_make("Green", 3, 2, 0);
    clean.medal_rank = 1;
    realmrun_game_unit_apply_battle(&calm, &clean);
    CHECK(calm.medal_rank == 1);
    CHECK(calm.move_max == 6 && calm.move_points == 6);
    CHECK(calm.blessed == 1);

    /* Curse alone (re-bless genuinely restores the flag, stack.h). */
    realmrun_combat_unit hexed = realmrun_combat_unit_make("Hexed", 4, 2, 0);
    hexed.cursed = 1;
    realmrun_game_unit_apply_battle(&calm, &hexed);
    CHECK(calm.blessed == 0);
    CHECK(calm.move_max == 6); /* no paralysis -> no movement loss */

    /* NULL edges are no-ops. */
    realmrun_game_unit_apply_battle(NULL, &fought);
    realmrun_game_unit_apply_battle(&calm, NULL);

    /* Poison Str-1 / Disease Hits-1: one step per landed effect onto the
     * runtime-only live carriers, clamped at the int8-safe floor
     * (P3-STRATEGIC-POISON-DISEASE). */
    realmrun_unit sick;
    memset(&sick, 0, sizeof(sick));
    sick.move_points = sick.move_max = 6;
    realmrun_combat_unit venomed = realmrun_combat_unit_make("Sick", 4, 3, 0);
    venomed.poison_str_lost = 1;
    venomed.disease_hits_lost = 1;
    realmrun_game_unit_apply_battle(&sick, &venomed);
    CHECK(sick.strength_delta == -1 && sick.hits_delta == -1);
    realmrun_game_unit_apply_battle(&sick, &venomed);
    CHECK(sick.strength_delta == -2 && sick.hits_delta == -2); /* stacks */
    sick.strength_delta = (int8_t)-100;
    sick.hits_delta = (int8_t)-100;
    realmrun_game_unit_apply_battle(&sick, &venomed);
    CHECK(sick.strength_delta == -100 && sick.hits_delta == -100);

    /* The deltas ride the battle-copy derivation: resolved on top of the
     * ARM base and floored at 1 — a deep drop weakens but never kills. */
    realmrun_arm arm;
    memset(&arm, 0, sizeof(arm));
    arm.stats[REALMRUN_COMBAT_ARM_STRENGTH_IDX] = 5;
    arm.stats[REALMRUN_COMBAT_ARM_HITS_IDX] = 4;
    arm.raw_len = REALMRUN_ARM_SIZE;
    realmrun_game *pg = calloc(1, sizeof(*pg));
    CHECK(pg != NULL);
    pg->arms = &arm;
    pg->arm_count = 1;
    realmrun_unit pu;
    memset(&pu, 0, sizeof(pu));
    pu.kind = 0;
    pu.strength_delta = -1;
    pu.hits_delta = -2;
    realmrun_combat_unit pcu;
    realmrun_game_combat_unit_for_unit(pg, &pu, &pcu);
    CHECK(pcu.strength == 4);                     /* ARM 5 - 1 poison */
    CHECK(pcu.hits == 2 && pcu.hits_left == 2);   /* ARM 4 - 2 disease */
    pu.strength_delta = (int8_t)-99;              /* floor at 1, alive */
    pu.hits_delta = (int8_t)-99;
    realmrun_game_combat_unit_for_unit(pg, &pu, &pcu);
    CHECK(pcu.strength == 1 && pcu.hits == 1 && pcu.hits_left == 1);

    const char *const innate[] = {"Forest", "Hills", "Marsh", "Desert"};
    for (int i = 0; i < 4; i++)
        memcpy(arm.raw + 0xb2 + 9 * i, innate[i], strlen(innate[i]) + 1);
    realmrun_stack enchanted = {
        .count = 1, .ench_mask = REALMRUN_ENCH_FLY | REALMRUN_ENCH_SHIELD,
    };
    realmrun_combat_stack combat;
    realmrun_game_build_combat_stack(pg, &enchanted, &combat);
    CHECK(combat.count == 1 && combat.units[0].token_count == 4);
    for (int i = 0; i < 4; i++)
        CHECK(strcmp(combat.units[0].tokens[i], innate[i]) == 0);
    CHECK(realmrun_combat_unit_has_token(&combat.units[0], "fly"));
    CHECK(realmrun_combat_unit_has_token(&combat.units[0], REALMRUN_COMBAT_EFFECT_SHIELD));
    free(pg);
}

static void test_hero_personal_strength_once(void)
{
    uint8_t buf[REALMRUN_HER_SIZE] = {0};
    put_u16le(buf, REALMRUN_HER_STARTING_AP_OFF, 1);
    put_u16le(buf, REALMRUN_HER_AP_COSTS_OFF, 1);
    put_u16le(buf, REALMRUN_HER_SKILLS_OFF, REALMRUN_EFFECT_PERSONAL_STR);
    put_u16le(buf, REALMRUN_HER_SKILLS_OFF + 2, 2); /* EffectSlot param1 */
    realmrun_her her;
    realmrun_hero hero;
    CHECK(realmrun_her_read(buf, sizeof(buf), &her) == REALMRUN_OK);
    CHECK(realmrun_hero_from_her(&her, &hero) == REALMRUN_OK);
    CHECK(realmrun_hero_learn_skill_free(&hero, 1) == REALMRUN_OK);

    realmrun_game *g = calloc(1, sizeof(*g));
    g->heroes = &hero;
    g->hero_count = 1;
    g->her_records = &her;
    g->her_count = 1;
    realmrun_stack stack = {
        .side = 1, .count = 1, .units = {{.kind = REALMRUN_GAME_HERO_KIND_BASE}}
    };
    realmrun_combat_unit unit;
    realmrun_game_combat_unit_for_unit(g, &stack.units[0], &unit);
    CHECK(unit.strength == REALMRUN_GAME_UNIT_STRENGTH + 2);

    realmrun_combat_stack combat;
    realmrun_game_build_combat_stack(g, &stack, &combat);
    CHECK(combat.count == 1);
    CHECK(combat.units[0].strength == REALMRUN_GAME_UNIT_STRENGTH + 2);
    free(g);
}

static void test_slayer_effect_slots(void)
{
    const char *const tokens[] = {
        REALMRUN_COMBAT_EFFECT_SLAY_DRAGON, REALMRUN_COMBAT_EFFECT_SLAY_MONSTER,
        REALMRUN_COMBAT_EFFECT_SLAY_EVIL, REALMRUN_COMBAT_EFFECT_SLAY_HUMAN,
        REALMRUN_COMBAT_EFFECT_SLAY_HUMAN, REALMRUN_COMBAT_EFFECT_SLAY_ELF,
        REALMRUN_COMBAT_EFFECT_SLAY_EVIL, REALMRUN_COMBAT_EFFECT_SLAY_ELF,
    };
    const realmrun_map map = {.width = GW, .height = GH};
    realmrun_hero hero;
    realmrun_hero_init(&hero, "Slayer");
    realmrun_game *g = calloc(1, sizeof(*g));
    CHECK(g != NULL);
    if (!g) return;
    g->map = &map;
    g->heroes = &hero;
    g->hero_count = 1;
    g->side_count = 2;
    g->sides[1].active = 1;
    g->current = 1;
    g->sides[1].mana = 10;
    int idx = realmrun_stack_spawn(&g->stacks, 1, 4, 4, REALMRUN_MOVE_LAND);
    realmrun_stack *stack = realmrun_stack_at(&g->stacks, idx);
    CHECK(stack != NULL);
    if (!stack) {
        free(g);
        return;
    }
    CHECK(realmrun_stack_add_unit(stack, (realmrun_unit){
        .kind = REALMRUN_GAME_HERO_KIND_BASE
    }) == REALMRUN_OK);
    CHECK(realmrun_stack_add_unit(stack, (realmrun_unit){0}) == REALMRUN_OK);

    for (uint16_t code = 44; code <= 51; code++) {
        /* Codes 48..51 are passive item/hero group-slayer effect slots (not
         * castable stack enchantments). Casting a synthetic spell here only
         * guards against the old regression that mapped them to SHIELD. */
        if (code >= 48) {
            const realmrun_spl spell = {
                .mana_cost = 1, .effect_count = 1,
                .effects = {{.effect_code = code, .param1 = 1}},
            };
            CHECK(realmrun_game_cast_spell(g, 1, 0, &spell, 4, 4, NULL) == REALMRUN_OK);
            CHECK(stack->ench_mask == 0u);
        }
        const realmrun_item item = {
            .effect_count = 1,
            .effects = {{.effect_code = code, .param1 = 1}},
        };
        int slot = -1;
        CHECK(realmrun_item_equip(&hero.items, &item, &slot) == REALMRUN_OK);
        realmrun_combat_stack combat;
        realmrun_game_build_combat_stack(g, stack, &combat);
        CHECK((stack->ench_mask & REALMRUN_ENCH_SHIELD) == 0);
        CHECK(combat.count == 2);
        CHECK(realmrun_combat_unit_has_token(&combat.units[0], tokens[code - 44]));
        CHECK(realmrun_combat_unit_has_token(&combat.units[1], tokens[code - 44]) ==
              (code >= 48));
        for (int u = 0; u < combat.count; u++) {
            CHECK(!realmrun_combat_unit_has_token(&combat.units[u], REALMRUN_COMBAT_EFFECT_SHIELD));
            CHECK(!realmrun_combat_unit_has_token(&combat.units[u], REALMRUN_COMBAT_EFFECT_REGEN));
            CHECK(!realmrun_combat_unit_has_token(&combat.units[u], REALMRUN_COMBAT_EFFECT_IMMUNE));
        }
        CHECK(realmrun_item_drop(&hero.items, slot, NULL) == REALMRUN_OK);
    }
    free(g);
}

static void test_merge_stacks_tile_passability(void)
{
    enum { PLAINS = 0, WATER = 1 };
    const uint8_t cells[4 * REALMRUN_MAP_CELL] = {
        [REALMRUN_MAP_CELL + 0] = WATER,
        [REALMRUN_MAP_CELL + REALMRUN_CELL_CLASS] = WATER,
        [2 * REALMRUN_MAP_CELL + 0] = WATER,
        [2 * REALMRUN_MAP_CELL + REALMRUN_CELL_CLASS] = WATER,
        [2 * REALMRUN_MAP_CELL + REALMRUN_CELL_STRUCTURE] = REALMRUN_STRUCT_CITY,
    };
    const realmrun_map map = {
        .width = 4, .height = 1, .row_stride = 4, .log2_stride = 2,
        .padded_tiles = 4, .cells = cells, .cell_bytes = sizeof(cells),
    };
    realmrun_move_cost_table mct = {0};
    mct.enter[REALMRUN_MOVE_LAND][PLAINS] = 2;
    mct.enter[REALMRUN_MOVE_LAND][WATER] = REALMRUN_COST_IMPASSABLE;
    mct.enter[REALMRUN_MOVE_FLYING][PLAINS] = 2;
    mct.enter[REALMRUN_MOVE_FLYING][WATER] = 2;

    realmrun_game g = {0};
    g.map = &map;
    g.side_count = 3;
    g.current = 1;
    g.sides[1].active = 1;
    g.cities.count = 1;
    g.cities.cities[0] = (realmrun_city){ .side = 1, .x = 2, .y = 0 };
    realmrun_stack *enchanted = &g.stacks.stacks[0];
    realmrun_stack *natural = &g.stacks.stacks[1];
    CHECK(g.arms == NULL);
    realmrun_stack mixed = {
        .used = 1, .count = 2, .move_type = REALMRUN_MOVE_LAND,
        .units = { { .kind = 0 }, { .kind = 1 } },
        .unit_move_types = { REALMRUN_MOVE_LAND, REALMRUN_MOVE_FLYING },
        .unit_move_types_valid = 3u,
    };
    mixed.units[0] = mixed.units[1];
    mixed.unit_move_types[0] = mixed.unit_move_types[1];
    mixed.count = 1;
    realmrun_game_recompute_stack_move_type(&g, &mixed);
    CHECK(mixed.move_type == REALMRUN_MOVE_FLYING);

    for (uint16_t x = 0; x < 3; x++) {
        *enchanted = (realmrun_stack){
            .used = 1, .side = 1, .x = x, .count = 1, .move_type = REALMRUN_MOVE_FLYING,
            .ench_mask = REALMRUN_ENCH_FLY, .unit_move_types = { REALMRUN_MOVE_LAND },
            .unit_move_types_valid = 1u,
        };
        *natural = (realmrun_stack){
            .used = 1, .side = 1, .x = x, .count = 1, .move_type = REALMRUN_MOVE_FLYING,
            .unit_move_types = { REALMRUN_MOVE_FLYING },
            .unit_move_types_valid = 1u,
        };

        natural->ench_mask = REALMRUN_ENCH_FLY;
        int rc = realmrun_game_merge_stacks(&g, &mct, 0, 0, 1);
        CHECK(rc == REALMRUN_OK);
        CHECK(enchanted->count == 2);
        CHECK(enchanted->move_type == REALMRUN_MOVE_FLYING);
        CHECK((enchanted->ench_mask & REALMRUN_ENCH_FLY) != 0);

        *enchanted = (realmrun_stack){
            .used = 1, .side = 1, .x = x, .count = 1, .move_type = REALMRUN_MOVE_FLYING,
            .ench_mask = REALMRUN_ENCH_FLY, .unit_move_types = { REALMRUN_MOVE_LAND },
            .unit_move_types_valid = 1u,
        };
        *natural = (realmrun_stack){
            .used = 1, .side = 1, .x = x, .count = 1, .move_type = REALMRUN_MOVE_FLYING,
            .unit_move_types = { REALMRUN_MOVE_FLYING },
            .unit_move_types_valid = 1u,
        };

        rc = realmrun_game_merge_stacks(&g, &mct, 0, 0, 1);
        if (x == 1) {
            CHECK(rc == REALMRUN_E_INVALID);
            CHECK(enchanted->used && enchanted->count == 1);
            CHECK(natural->used && natural->count == 1);
            CHECK(enchanted->x == x && enchanted->y == 0);
            CHECK(natural->x == x && natural->y == 0);
            CHECK(enchanted->ench_mask == REALMRUN_ENCH_FLY);
            CHECK(natural->ench_mask == 0);
            CHECK(enchanted->move_type == REALMRUN_MOVE_FLYING);
            CHECK(natural->move_type == REALMRUN_MOVE_FLYING);
        } else {
            CHECK(rc == REALMRUN_OK);
            CHECK(enchanted->count == 2);
            CHECK(enchanted->move_type == REALMRUN_MOVE_LAND);
            CHECK((enchanted->ench_mask & REALMRUN_ENCH_FLY) == 0);
        }
    }
    uint8_t trn[REALMRUN_TERRAIN_SIZE] = {0};
    trn[0] = 2u;
    memcpy(trn + 6u, "pln", 4u);
    memcpy(trn + 15u, "wtr", 4u);
    memcpy(trn + 434u, "nvl", 4u);
    memcpy(trn + 443u, "fly", 4u);
    memset(trn + 448u, 0xFFu, 20u);
    memcpy(g.terrain_blob, trn, sizeof(trn));
    g.terrain_len = sizeof(trn);
    g.cities.cities[0].side = 2;
    *enchanted = (realmrun_stack){
        .used = 1, .side = 1, .count = 1, .move_type = REALMRUN_MOVE_FLYING,
        .ench_mask = REALMRUN_ENCH_FLY, .unit_move_types = { REALMRUN_MOVE_LAND },
        .unit_move_types_valid = 1u,
    };
    *natural = (realmrun_stack){
        .used = 1, .side = 1, .count = 1, .move_type = REALMRUN_MOVE_FLYING,
        .unit_move_types = { REALMRUN_MOVE_FLYING },
        .unit_move_types_valid = 1u,
    };

    for (uint16_t x = 1; x <= 2; x++) {
        enchanted->x = natural->x = x;
        uint8_t enchanted_before[sizeof(*enchanted)];
        uint8_t natural_before[sizeof(*natural)];
        memcpy(enchanted_before, enchanted, sizeof(enchanted_before));
        memcpy(natural_before, natural, sizeof(natural_before));
        CHECK(realmrun_game_merge_stacks(&g, NULL, 0, 0, 1) == REALMRUN_E_INVALID);
        CHECK(memcmp(enchanted, enchanted_before, sizeof(enchanted_before)) == 0);
        CHECK(memcmp(natural, natural_before, sizeof(natural_before)) == 0);
    }

    g.cities.cities[0].side = 1;
    g.sides[2].active = 1;
    g.current = 2;
    CHECK(realmrun_game_merge_stacks(&g, NULL, 0, 0, 1) == REALMRUN_E_INVALID);
    g.current = 1;
    CHECK(realmrun_game_merge_stacks(&g, NULL, 0, 0, 1) == REALMRUN_OK);
    CHECK(enchanted->count == 2);
    CHECK(enchanted->move_type == REALMRUN_MOVE_LAND);
    g.current = 2;
    CHECK(realmrun_game_split_stack(&g, 0, 1) == -1);
}

static void test_prev14_naval_migration(const realmrun_scenario *scn)
{
    const realmrun_map *map = realmrun_scenario_map(scn);
    realmrun_game_config cfg = base_cfg();
    CHECK(cfg.arms == NULL);
    realmrun_game *g1 = calloc(1, sizeof(*g1));
    CHECK(realmrun_game_init(g1, scn, &cfg) == REALMRUN_OK);

    realmrun_unit unit = {.kind = 0, .move_max = 10, .move_points = 10};
    int slot = realmrun_stack_spawn(&g1->stacks, 1, 4, 4, REALMRUN_MOVE_LAND);
    CHECK(slot >= 0);
    realmrun_stack *spawned = realmrun_stack_at(&g1->stacks, slot);
    if (spawned) {
        CHECK(realmrun_stack_add_unit_typed(spawned, unit, REALMRUN_MOVE_LAND, 0) == REALMRUN_OK);
        CHECK(realmrun_stack_add_unit_typed(spawned, unit, REALMRUN_MOVE_LAND, 0) == REALMRUN_OK);
        spawned->move_type = REALMRUN_MOVE_NAVAL;

        size_t len = 0;
        uint8_t *b = save_blob(g1, &len);
        realmrun_game *gv14 = calloc(1, sizeof(*gv14));
        CHECK(realmrun_game_load(gv14, b, len, map, &cfg) == REALMRUN_OK);
        const realmrun_stack *sv14 = NULL;
        for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
            const realmrun_stack *candidate = realmrun_stack_at_const(&gv14->stacks, i);
            if (candidate && candidate->x == 4 && candidate->y == 4) {
                sv14 = candidate;
                break;
            }
        }
        CHECK(sv14 && sv14->count == 2 && sv14->move_type == REALMRUN_MOVE_NAVAL &&
              sv14->unit_move_types[0] == REALMRUN_MOVE_LAND &&
              sv14->unit_move_types[1] == REALMRUN_MOVE_LAND);
        realmrun_game_free(gv14);
        free(gv14);

        uint8_t *v1 = malloc(len);
        size_t v1_len = v1_downgrade(g1, b, len, v1);
        realmrun_game *g2 = calloc(1, sizeof(*g2));
        CHECK(realmrun_game_load(g2, v1, v1_len, map, &cfg) == REALMRUN_OK);
        const realmrun_stack *rs = NULL;
        for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
            const realmrun_stack *candidate = realmrun_stack_at_const(&g2->stacks, i);
            if (candidate && candidate->x == 4 && candidate->y == 4) {
                rs = candidate;
                break;
            }
        }
        CHECK(rs && rs->count == 2 && rs->move_type == REALMRUN_MOVE_NAVAL &&
              rs->unit_move_types[0] == REALMRUN_MOVE_LAND &&
              rs->unit_move_types[1] == REALMRUN_MOVE_LAND);
        realmrun_game_free(g2);
        free(g2);
        free(v1);
        free(b);
    }
    realmrun_game_free(g1);
    free(g1);
    realmrun_game *gfly = calloc(1, sizeof(*gfly));
    CHECK(realmrun_game_init(gfly, scn, &cfg) == REALMRUN_OK);
    int fslot = realmrun_stack_spawn(&gfly->stacks, 1, 3, 3, REALMRUN_MOVE_FLYING);
    realmrun_stack *fst = realmrun_stack_at(&gfly->stacks, fslot);
    CHECK(fst != NULL);
    if (fst) {
        fst->ench_mask = REALMRUN_ENCH_FLY;
        CHECK(realmrun_stack_add_unit_typed(
            fst, (realmrun_unit){.kind = 0, .move_max = 10, .move_points = 10},
            REALMRUN_MOVE_LAND, 0) == REALMRUN_OK);
        realmrun_game_recompute_stack_move_type(gfly, fst);
        size_t lf = 0; uint8_t *bf = save_blob(gfly, &lf);
        realmrun_game *gf2 = calloc(1, sizeof(*gf2));
        CHECK(realmrun_game_load(gf2, bf, lf, map, &cfg) == REALMRUN_OK);
        realmrun_stack *ls = NULL;
        for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
            realmrun_stack *c = realmrun_stack_at(&gf2->stacks, i);
            if (c && c->x == 3 && c->y == 3) { ls = c; break; }
        }
        CHECK(ls && ls->move_type == REALMRUN_MOVE_FLYING &&
              (ls->ench_mask & REALMRUN_ENCH_FLY) &&
              ls->unit_move_types[0] == REALMRUN_MOVE_LAND);
        if (ls) {
            ls->ench_mask &= ~REALMRUN_ENCH_FLY;
            realmrun_game_recompute_stack_move_type(gf2, ls);
            CHECK(ls->move_type == REALMRUN_MOVE_LAND);
        }
        realmrun_game_free(gf2); free(gf2);
        free(bf);
    }
    realmrun_game_free(gfly); free(gfly);
    {
        realmrun_game *gs = calloc(1, sizeof(*gs));
        CHECK(realmrun_game_init(gs, scn, &cfg) == REALMRUN_OK);
        int summoned_slot = realmrun_stack_spawn(&gs->stacks, 1, 4, 4, REALMRUN_MOVE_LAND);
        realmrun_stack *ss = realmrun_stack_at(&gs->stacks, summoned_slot);
        CHECK(ss != NULL);
        if (ss) {
            ss->summoned = 1;
            CHECK(realmrun_stack_add_unit_typed(
                ss, (realmrun_unit){.kind = 0, .move_max = 10, .move_points = 10},
                REALMRUN_MOVE_LAND, 1) == REALMRUN_OK);
            ss->move_type = REALMRUN_MOVE_NAVAL;
            size_t ls = 0;
            uint8_t *bs = save_blob(gs, &ls);
            uint8_t *v10s = malloc(ls);
            size_t v10_len = v10_downgrade(gs, bs, ls, v10s);
            realmrun_game *gls = calloc(1, sizeof(*gls));
            CHECK(realmrun_game_load(gls, v10s, v10_len, map, &cfg) == REALMRUN_OK);
            const realmrun_stack *rs = NULL;
            for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
                const realmrun_stack *candidate = realmrun_stack_at_const(&gls->stacks, i);
                if (candidate && candidate->x == 4 && candidate->y == 4) {
                    rs = candidate;
                    break;
                }
            }
            CHECK(rs && rs->summoned == 1 && rs->count == 1 &&
                  rs->move_type == REALMRUN_MOVE_NAVAL &&
                  rs->unit_move_types[0] == REALMRUN_MOVE_LAND);
            realmrun_game_free(gls);
            free(gls);
            free(v10s);
            free(bs);
        }
        realmrun_game_free(gs);
        free(gs);
    }
    {
        realmrun_game *gh = calloc(1, sizeof(*gh));
        CHECK(realmrun_game_init(gh, scn, &cfg) == REALMRUN_OK);
        int hero_slot = realmrun_stack_spawn(&gh->stacks, 1, 4, 4, REALMRUN_MOVE_LAND);
        realmrun_stack *hs = realmrun_stack_at(&gh->stacks, hero_slot);
        CHECK(hs != NULL);
        if (hs) {
            CHECK(realmrun_stack_add_unit_typed(
                hs, (realmrun_unit){.kind = REALMRUN_GAME_HERO_KIND_BASE,
                                     .move_max = 10, .move_points = 10},
                REALMRUN_MOVE_LAND, 0) == REALMRUN_OK);
            hs->move_type = REALMRUN_MOVE_NAVAL;
            size_t lh = 0;
            uint8_t *bh = save_blob(gh, &lh);
            uint8_t *v10h = malloc(lh);
            size_t v10_len = v10_downgrade(gh, bh, lh, v10h);
            realmrun_game *glh = calloc(1, sizeof(*glh));
            CHECK(realmrun_game_load(glh, v10h, v10_len, map, &cfg) == REALMRUN_OK);
            const realmrun_stack *hero = realmrun_stack_at_const(&glh->stacks, hero_slot);
            CHECK(hero && hero->count == 1 && hero->move_type == REALMRUN_MOVE_NAVAL &&
                  hero->unit_move_types[0] == REALMRUN_MOVE_LAND);
            realmrun_game_free(glh);
            free(glh);
            free(v10h);
            free(bh);

            hs->move_type = REALMRUN_MOVE_LAND;
            CHECK(realmrun_stack_add_unit_typed(hs, unit, REALMRUN_MOVE_LAND, 0) ==
                  REALMRUN_OK);
            hs->move_type = REALMRUN_MOVE_NAVAL;
            bh = save_blob(gh, &lh);
            v10h = malloc(lh);
            v10_len = v10_downgrade(gh, bh, lh, v10h);
            realmrun_game *glh2 = calloc(1, sizeof(*glh2));
            CHECK(glh2 != NULL);
            CHECK(realmrun_game_load(glh2, v10h, v10_len, map, &cfg) == REALMRUN_OK);
            const realmrun_stack *mixed = realmrun_stack_at_const(&glh2->stacks, hero_slot);
            CHECK(mixed && mixed->count == 2 && mixed->move_type == REALMRUN_MOVE_NAVAL &&
                  mixed->unit_move_types[0] == REALMRUN_MOVE_LAND &&
                  mixed->unit_move_types[1] == REALMRUN_MOVE_LAND);
            realmrun_game_free(glh2);
            free(glh2);
            free(v10h);
            free(bh);
        }
        realmrun_game_free(gh);
        free(gh);
    }
    {
        uint8_t ltinf_raw[REALMRUN_ARM_SIZE] = {[0x9b] = 12, [0x9d] = 1};
        uint8_t ship_raw[REALMRUN_ARM_SIZE] = {[0x9b] = 18, [0x9d] = 1};
        memcpy(ltinf_raw, "Infantry", sizeof("Infantry"));
        memcpy(ltinf_raw + 0x90, "ltinf", sizeof("ltinf"));
        memcpy(ship_raw, "Boneship", sizeof("Boneship"));
        memcpy(ship_raw + 0x90, "boneship", sizeof("boneship"));
        memcpy(ship_raw + 0xa0, "ship", sizeof("ship"));
        realmrun_arm arms[2];
        CHECK(realmrun_arm_read(ltinf_raw, REALMRUN_ARM_SIZE, &arms[0]) == REALMRUN_OK);
        CHECK(realmrun_arm_read(ship_raw, REALMRUN_ARM_SIZE, &arms[1]) == REALMRUN_OK);
        realmrun_game_config acfg = base_cfg();
        acfg.arms = arms;
        acfg.arm_count = 2;

        realmrun_game *ga = calloc(1, sizeof(*ga));
        CHECK(realmrun_game_init(ga, scn, &acfg) == REALMRUN_OK);
        int sl0 = realmrun_stack_spawn(&ga->stacks, 1, 4, 4, REALMRUN_MOVE_LAND);
        int sl1 = realmrun_stack_spawn(&ga->stacks, 1, 5, 4, REALMRUN_MOVE_NAVAL);
        CHECK(sl0 >= 0 && sl1 >= 0);
        realmrun_stack *s0_pre = realmrun_stack_at(&ga->stacks, sl0);
        CHECK(realmrun_stack_add_unit_typed(s0_pre,
                                            (realmrun_unit){.kind = 0, .move_max = 10, .move_points = 10},
                                            REALMRUN_MOVE_LAND, 0) == REALMRUN_OK);
        if (s0_pre) s0_pre->move_type = REALMRUN_MOVE_NAVAL;
        CHECK(realmrun_stack_add_unit_typed(realmrun_stack_at(&ga->stacks, sl1),
                                            (realmrun_unit){.kind = 1, .move_max = 10, .move_points = 10},
                                            REALMRUN_MOVE_NAVAL, 0) == REALMRUN_OK);
        realmrun_stack *s1_pre = realmrun_stack_at(&ga->stacks, sl1);
        if (s1_pre) s1_pre->summoned = 1;
        size_t lb = 0; uint8_t *bb = save_blob(ga, &lb);
        uint8_t *lv1 = malloc(lb);
        size_t llv1 = v1_downgrade(ga, bb, lb, lv1);
        realmrun_game *gl = calloc(1, sizeof(*gl));
        CHECK(realmrun_game_load(gl, lv1, llv1, map, &acfg) == REALMRUN_OK);
        const realmrun_stack *rs0 = NULL, *rs1 = NULL;
        for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
            const realmrun_stack *c = realmrun_stack_at_const(&gl->stacks, i);
            if (!c) continue;
            if (c->x == 4 && c->y == 4) rs0 = c;
            if (c->x == 5 && c->y == 4) rs1 = c;
        }
        CHECK(rs0 && rs0->unit_move_types[0] == REALMRUN_MOVE_LAND);
        CHECK(rs1 && rs1->summoned == 0 && rs1->move_type == REALMRUN_MOVE_NAVAL && rs1->unit_move_types[0] == REALMRUN_MOVE_NAVAL);

        uint8_t *lv10 = malloc(lb);
        size_t llv10 = v10_downgrade(ga, bb, lb, lv10);
        realmrun_game *gl10 = calloc(1, sizeof(*gl10));
        CHECK(realmrun_game_load(gl10, lv10, llv10, map, &acfg) == REALMRUN_OK);
        const realmrun_stack *rs1_10 = NULL;
        for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
            const realmrun_stack *c = realmrun_stack_at_const(&gl10->stacks, i);
            if (c && c->x == 5 && c->y == 4) {
                rs1_10 = c;
                break;
            }
        }
        CHECK(rs1_10 && rs1_10->summoned == 1 && rs1_10->move_type == REALMRUN_MOVE_NAVAL && rs1_10->unit_move_types[0] == REALMRUN_MOVE_NAVAL);
        realmrun_game_free(gl10);
        free(gl10);
        free(lv10);

        realmrun_game *gmix = calloc(1, sizeof(*gmix));
        CHECK(realmrun_game_init(gmix, scn, &cfg) == REALMRUN_OK);
        int mi = realmrun_stack_spawn(&gmix->stacks, 1, 2, 2, REALMRUN_MOVE_LAND);
        realmrun_stack *ms = realmrun_stack_at(&gmix->stacks, mi);
        CHECK(ms != NULL);
        CHECK(realmrun_stack_add_unit_typed(ms, (realmrun_unit){.kind = 0, .move_max = 10, .move_points = 10},
                                            REALMRUN_MOVE_LAND, 0) == REALMRUN_OK);
        CHECK(realmrun_stack_add_unit_typed(ms, (realmrun_unit){.kind = 1, .move_max = 10, .move_points = 10},
                                            REALMRUN_MOVE_LAND, 0) == REALMRUN_OK);
        ms->move_type = REALMRUN_MOVE_NAVAL;
        size_t lmx = 0; uint8_t *bmx = save_blob(gmix, &lmx);
        uint8_t *mix_v10 = malloc(lmx);
        CHECK(mix_v10 != NULL);
        size_t mix_v10_len = v10_downgrade(gmix, bmx, lmx, mix_v10);
        realmrun_game *gok10 = calloc(1, sizeof(*gok10));
        CHECK(gok10 != NULL);
        CHECK(realmrun_game_load(gok10, mix_v10, mix_v10_len, map, &acfg) == REALMRUN_OK);
        size_t migrated_len = 0;
        uint8_t *migrated = save_blob(gok10, &migrated_len);
        realmrun_game *roundtrip = calloc(1, sizeof(*roundtrip));
        CHECK(roundtrip != NULL);
        CHECK(realmrun_game_load(roundtrip, migrated, migrated_len, map, &acfg) == REALMRUN_OK);
        const realmrun_game *loaded[] = {gok10, roundtrip};
        for (size_t k = 0; k < sizeof(loaded) / sizeof(loaded[0]); k++) {
            int embarked = 0, ships = 0;
            int emb_x = -1, emb_y = -1;
            int ship_x = -1, ship_y = -1;
            for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
                const realmrun_stack *st = realmrun_stack_at_const(&loaded[k]->stacks, i);
                if (!st || st->side != 1 || st->count <= 0) continue;
                CHECK(st->count == 1 && st->move_type == REALMRUN_MOVE_NAVAL);
                if (st->units[0].kind == 0 && st->unit_move_types[0] == REALMRUN_MOVE_LAND) {
                    embarked++;
                    emb_x = st->x;
                    emb_y = st->y;
                }
                if (st->units[0].kind == 1 && st->unit_move_types[0] == REALMRUN_MOVE_NAVAL) {
                    ships++;
                    ship_x = st->x;
                    ship_y = st->y;
                }
            }
            CHECK(embarked == 1 && ships == 1 && (emb_x != ship_x || emb_y != ship_y));
        }
        realmrun_game_free(roundtrip);
        free(roundtrip);
        free(migrated);
        realmrun_game_free(gok10);
        free(gok10);
        free(mix_v10);
        free(bmx);
        realmrun_game_free(gmix); free(gmix);

        realmrun_game *gfake = calloc(1, sizeof(*gfake));
        CHECK(realmrun_game_init(gfake, scn, &cfg) == REALMRUN_OK);
        int fi = realmrun_stack_spawn(&gfake->stacks, 1, 2, 2, REALMRUN_MOVE_LAND);
        realmrun_stack *fs = realmrun_stack_at(&gfake->stacks, fi);
        CHECK(fs != NULL);
        CHECK(realmrun_stack_add_unit_typed(
            fs, (realmrun_unit){.kind = 0, .move_max = 10, .move_points = 10},
            REALMRUN_MOVE_LAND, 0) == REALMRUN_OK);
        fs->move_type = REALMRUN_MOVE_NAVAL;
        fs->unit_move_types[0] = REALMRUN_MOVE_NAVAL;
        size_t lbad = 0; uint8_t *bbad = save_blob(gfake, &lbad);
        realmrun_game *gbad = calloc(1, sizeof(*gbad));
        CHECK(realmrun_game_load(gbad, bbad, lbad, map, &acfg) == REALMRUN_E_INVALID);
        free(gbad);
        free(bbad);
        realmrun_game_free(gfake); free(gfake);

        realmrun_game_free(gl); free(gl);
        free(lv1); free(bb);
        realmrun_game_free(ga); free(ga);

        {
            uint8_t trn[REALMRUN_TERRAIN_SIZE] = {0};
            trn[0] = 2u;
            memcpy(trn + 6u, "pln", 4u);
            memcpy(trn + 15u, "wtr", 4u);
            memcpy(trn + 434u, "nvl", 4u);
            memcpy(trn + 443u, "fly", 4u);
            memset(trn + 448u, 0xFFu, 20u);

            realmrun_map wmap = *map;
            uint8_t *wcells = malloc(map->cell_bytes);
            CHECK(wcells != NULL);
            memcpy(wcells, map->cells, map->cell_bytes);
            wcells[(7u * map->row_stride + 0u) * REALMRUN_MAP_CELL] = 1u;
            wmap.cells = wcells;

            realmrun_game_config fly_cfg = base_cfg();
            realmrun_game *gfly2 = calloc(1, sizeof(*gfly2));
            CHECK(gfly2 != NULL);
            CHECK(realmrun_game_init(gfly2, scn, &fly_cfg) == REALMRUN_OK);
            int fly_slot = realmrun_stack_spawn(&gfly2->stacks, 1, 0, 7, REALMRUN_MOVE_FLYING);
            realmrun_stack *st = realmrun_stack_at(&gfly2->stacks, fly_slot);
            CHECK(st != NULL);
            CHECK(realmrun_stack_add_unit_typed(
                st, (realmrun_unit){.kind = 0, .move_max = 10, .move_points = 10},
                REALMRUN_MOVE_FLYING, 0) == REALMRUN_OK);
            st->move_type = REALMRUN_MOVE_FLYING;
            st->ench_mask = 0;

            size_t blob_len = 0;
            uint8_t *blob = save_blob(gfly2, &blob_len);
            uint8_t *v10 = malloc(blob_len);
            CHECK(v10 != NULL);
            size_t legacy_len = v10_downgrade(gfly2, blob, blob_len, v10);
            realmrun_game_config wcfg = acfg;
            wcfg.terrain_blob = trn;
            wcfg.terrain_len = sizeof(trn);
            realmrun_game *glfly2 = calloc(1, sizeof(*glfly2));
            CHECK(glfly2 != NULL);
            CHECK(realmrun_game_load(glfly2, v10, legacy_len, &wmap, &wcfg) == REALMRUN_OK);

            const realmrun_stack *rflt = NULL;
            for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
                const realmrun_stack *candidate = realmrun_stack_at_const(&glfly2->stacks, i);
                if (candidate && candidate->x == 0 && candidate->y == 7) {
                    rflt = candidate;
                    break;
                }
            }
            CHECK(rflt != NULL && rflt->move_type == REALMRUN_MOVE_FLYING &&
                  (rflt->ench_mask & REALMRUN_ENCH_FLY) != 0);

            realmrun_game_free(glfly2);
            free(glfly2);
            realmrun_game_free(gfly2);
            free(gfly2);
            free(v10);
            free(blob);
            free(wcells);
        }
    }
}

static void test_spawn_reward_allies_skips_naval(const realmrun_scenario *scn)
{
    realmrun_arm naval_first[2] = {
        {.name = "Barge", .id = "barge", .type_name = "naval",
         .raw_len = REALMRUN_ARM_SIZE},
        {.name = "Infantry", .id = "ltinf", .raw_len = REALMRUN_ARM_SIZE},
    };
    realmrun_game_config cfg = {.arms = naval_first, .arm_count = 2};
    realmrun_game *g = calloc(1, sizeof(*g));
    CHECK(g != NULL);
    if (g) {
        realmrun_err err = realmrun_game_init(g, scn, &cfg);
        CHECK(err == REALMRUN_OK);
        if (err == REALMRUN_OK) {
            CHECK(realmrun_game_spawn_reward_allies(g, 1, 2, 2, 1, 0, 1) > 0);
            const realmrun_stack *s = NULL;
            for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
                const realmrun_stack *candidate = realmrun_stack_at_const(&g->stacks, i);
                if (candidate && candidate->side == 1 && candidate->x == 2 && candidate->y == 2) {
                    s = candidate;
                    break;
                }
            }
            CHECK(s != NULL);
            if (s) {
                CHECK(s->move_type == REALMRUN_MOVE_LAND);
                CHECK(s->units[0].kind == 1);
                CHECK(s->unit_move_types[0] == REALMRUN_MOVE_LAND);
            }
            realmrun_stack_pool_init(&g->stacks);
            g->cities.count = 1;
            memset(&g->cities.cities[0], 0, sizeof(g->cities.cities[0]));
            g->cities.cities[0].x = 4;
            g->cities.cities[0].y = 4;
            g->cities.cities[0].side = 2;
            CHECK(realmrun_game_spawn_reward_allies(g, 1, 4, 4, 1, 0, 1) == 0);
            realmrun_game_free(g);
        }
        free(g);
    }

    realmrun_game_config cfg2 = {.arms = &naval_first[0], .arm_count = 1};
    realmrun_game *g2 = calloc(1, sizeof(*g2));
    CHECK(g2 != NULL);
    if (g2) {
        realmrun_err err = realmrun_game_init(g2, scn, &cfg2);
        CHECK(err == REALMRUN_OK);
        if (err == REALMRUN_OK) {
            CHECK(realmrun_game_spawn_reward_allies(g2, 1, 2, 2, 1, 0, 1) == 0);
            realmrun_game_free(g2);
        }
        free(g2);
    }
}

static void test_load_rejects_arm_naval_on_land_stack(const realmrun_scenario *scn)
{
    realmrun_game_config cfg = base_cfg();
    realmrun_game *g = calloc(1, sizeof(*g));
    realmrun_game *loaded = calloc(1, sizeof(*loaded));
    realmrun_game *rt = calloc(1, sizeof(*rt));
    CHECK(g != NULL && loaded != NULL && rt != NULL);
    if (g && loaded && rt && realmrun_game_init(g, scn, &cfg) == REALMRUN_OK) {
        int si = realmrun_stack_spawn(&g->stacks, 1, 1, 1, REALMRUN_MOVE_LAND);
        realmrun_stack *s = realmrun_stack_at(&g->stacks, si);
        CHECK(s != NULL);
        if (s) {
            CHECK(realmrun_stack_add_unit(s, (realmrun_unit){.kind = 0}) == REALMRUN_OK);
            CHECK(realmrun_stack_add_unit(s, (realmrun_unit){.kind = 1}) == REALMRUN_OK);
        }
        size_t len = 0;
        uint8_t *blob = save_blob(g, &len);
        uint8_t *v10 = malloc(len);
        CHECK(v10 != NULL);
        size_t v10_len = v10_downgrade(g, blob, len, v10);
        const realmrun_arm arms[2] = {
            {.name = "Infantry", .id = "ltinf", .raw_len = REALMRUN_ARM_SIZE},
            {.name = "Barge", .id = "barge", .raw_len = REALMRUN_ARM_SIZE},
        };
        realmrun_game_config lcfg = base_cfg();
        lcfg.arms = arms;
        lcfg.arm_count = 2;
        CHECK(realmrun_game_load(loaded, v10, v10_len, g->map, &lcfg) == REALMRUN_OK);
        const realmrun_stack *rs = realmrun_stack_at_const(&loaded->stacks, si);
        CHECK(rs && rs->move_type == REALMRUN_MOVE_LAND && rs->count == 2 &&
              rs->unit_move_types[0] == REALMRUN_MOVE_LAND &&
              rs->unit_move_types[1] == REALMRUN_MOVE_LAND);
        size_t rt_len = 0;
        uint8_t *rt_blob = save_blob(loaded, &rt_len);
        CHECK(realmrun_game_load(rt, rt_blob, rt_len, g->map, &lcfg) == REALMRUN_OK);
        const realmrun_stack *rrt = realmrun_stack_at_const(&rt->stacks, si);
        CHECK(rrt && rrt->move_type == REALMRUN_MOVE_LAND && rrt->count == 2 &&
              rrt->unit_move_types[0] == REALMRUN_MOVE_LAND &&
              rrt->unit_move_types[1] == REALMRUN_MOVE_LAND);

        realmrun_game *gfake = calloc(1, sizeof(*gfake));
        realmrun_game *gbad = calloc(1, sizeof(*gbad));
        CHECK(gfake && gbad && realmrun_game_init(gfake, scn, &cfg) == REALMRUN_OK);
        int fi = realmrun_stack_spawn(&gfake->stacks, 1, 3, 3, REALMRUN_MOVE_LAND);
        realmrun_stack *fs = realmrun_stack_at(&gfake->stacks, fi);
        CHECK(fs != NULL &&
              realmrun_stack_add_unit_typed(fs, (realmrun_unit){.kind = 0},
                                            REALMRUN_MOVE_LAND, 0) == REALMRUN_OK);
        fs->move_type = REALMRUN_MOVE_NAVAL;
        fs->unit_move_types[0] = REALMRUN_MOVE_NAVAL;
        size_t lbad = 0;
        uint8_t *bbad = save_blob(gfake, &lbad);
        CHECK(realmrun_game_load(gbad, bbad, lbad, g->map, &lcfg) == REALMRUN_E_INVALID);
        free(bbad);
        realmrun_game_free(gbad); free(gbad);
        realmrun_game_free(gfake); free(gfake);
        free(rt_blob);
        free(v10);
        free(blob);
    }
    realmrun_game_free(rt);
    realmrun_game_free(loaded);
    realmrun_game_free(g);
    free(rt);
    free(loaded);
    free(g);
}

static void test_save_current_side(void)
{
    realmrun_game *g = calloc(1, sizeof(*g));
    CHECK(g != NULL);
    uint8_t buf[256];
    g->side_count = 3;
    g->sides[0].active = 1;
    g->sides[1].active = 1;
    g->current = 0;
    CHECK(realmrun_game_save(g, buf, sizeof(buf), NULL) == REALMRUN_E_INVALID);
    g->current = 2;
    CHECK(realmrun_game_save(g, buf, sizeof(buf), NULL) == REALMRUN_E_INVALID);
    g->current = -1;
    CHECK(realmrun_game_save(g, buf, sizeof(buf), NULL) == REALMRUN_E_INVALID);
    g->sides[1].active = 0;
    CHECK(realmrun_game_save(g, buf, sizeof(buf), NULL) == REALMRUN_OK);
    free(g);
}

static void test_save_applied_move_bonus_roundtrip(const realmrun_scenario *scn)
{
    realmrun_game_config cfg = base_cfg();
    realmrun_game *g = calloc(1, sizeof(*g));
    realmrun_game *loaded = calloc(1, sizeof(*loaded));
    realmrun_game *v10_loaded = calloc(1, sizeof(*v10_loaded));
    CHECK(g != NULL && loaded != NULL && v10_loaded != NULL);
    CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);
    CHECK(g->current == 1);

    int slot = realmrun_stack_spawn(&g->stacks, 1, 1, 1, REALMRUN_MOVE_LAND);
    realmrun_stack *stack = realmrun_stack_at(&g->stacks, slot);
    CHECK(stack != NULL);
    CHECK(realmrun_stack_add_unit(stack, (realmrun_unit){
        .kind = 0, .move_max = 10, .move_points = 10,
    }) == REALMRUN_OK);
    g->sides[1].unit_bonus.move = 3;
    CHECK(g->sides[1].applied_move_bonus == 0);

    size_t len = 0;
    uint8_t *blob = save_blob(g, &len);
    CHECK(realmrun_game_load(loaded, blob, len, g->map, &cfg) == REALMRUN_OK);
    CHECK(loaded->sides[1].unit_bonus.move == 3);
    CHECK(loaded->sides[1].applied_move_bonus == 0);
    const realmrun_stack *saved = realmrun_stack_at_const(&loaded->stacks, slot);
    CHECK(saved && saved->side == 1 && saved->x == 1 && saved->y == 1 &&
          saved->count == 1 && saved->units[0].move_points == 10);

    realmrun_game_refresh_side_derived(loaded);
    CHECK(loaded->sides[1].applied_move_bonus == 3);
    CHECK(saved && saved->units[0].move_points == 13);

    uint8_t *v10 = malloc(len);
    CHECK(v10 != NULL);
    if (v10 && blob && len) {
        size_t v10_len = v10_downgrade(g, blob, len, v10);
        CHECK(realmrun_game_load(v10_loaded, v10, v10_len, g->map, &cfg) == REALMRUN_OK);
        CHECK(v10_loaded->sides[1].applied_move_bonus == 3);
    }

    stack->units[0].move_points = 0;
    g->sides[1].applied_move_bonus = -10;
    g->sides[1].unit_bonus.move = -5;
    realmrun_game_refresh_side_derived(g);
    CHECK(stack->spent_zero_cap == 0u && stack->units[0].move_points == 5);
    CHECK(realmrun_stack_add_unit(stack, (realmrun_unit){
        .kind = 0, .move_max = 10, .move_points = 2,
    }) == REALMRUN_OK);
    g->sides[1].unit_bonus.move = -10;
    realmrun_game_refresh_side_derived(g);
    CHECK(stack->spent_zero_cap == 2u && stack->units[0].move_points == 0 &&
          stack->units[1].move_points == 0);
    free(blob);
    blob = save_blob(g, &len);
    CHECK(realmrun_game_load(loaded, blob, len, g->map, &cfg) == REALMRUN_OK);
    saved = realmrun_stack_at_const(&loaded->stacks, slot);
    CHECK(saved && saved->count == 2 && saved->spent_zero_cap == 2u &&
          saved->units[0].move_points == 0 && saved->units[1].move_points == 0);
    loaded->sides[1].unit_bonus.move = -5;
    realmrun_game_refresh_side_derived(loaded);
    CHECK(saved && saved->spent_zero_cap == 0u && saved->units[0].move_points == 5 &&
          saved->units[1].move_points == 0);

    for (int i = 0; i < REALMRUN_STACK_POOL; i++)
        realmrun_stack_free(&loaded->stacks, i);
    loaded->sides[1].applied_move_bonus = 0;
    loaded->sides[1].unit_bonus.move = 4;
    loaded->current = 1;
    realmrun_game_refresh_side_derived(loaded);
    CHECK(loaded->sides[1].applied_move_bonus == 4);

    for (int i = 0; i < loaded->cities.count; i++)
        loaded->cities.cities[i].side = 2;
    realmrun_fog_begin_turn(&loaded->fog, 1);
    realmrun_fog_begin_turn(&loaded->fog, 2);
    realmrun_fog_share(&loaded->fog, 2, 1);
    const realmrun_spl rev_spl = {
        .mana_cost = 1,
        .effect_count = 1,
        .effects = {{.effect_code = REALMRUN_EFFECT_REVEAL_MAP, .param1 = 2}},
    };
    loaded->sides[1].mana = 10;
    CHECK(realmrun_game_cast_spell(loaded, 1, 1, &rev_spl, 0, 7, NULL) == REALMRUN_OK);
    CHECK(realmrun_fog_visible(&loaded->fog, 1, 0, 7) == 1 &&
          realmrun_fog_visible(&loaded->fog, 2, 0, 7) == 1);
    realmrun_game_end_turn(loaded);
    CHECK(loaded->sides[1].active == 0 &&
          realmrun_fog_visible(&loaded->fog, 2, 0, 7) == 0);

    free(v10);
    free(blob);
    realmrun_game_free(v10_loaded);
    realmrun_game_free(loaded);
    realmrun_game_free(g);
    free(v10_loaded);
    free(loaded);
    free(g);
}

static void test_v14_arm_downgrade_relocates_flyer(const realmrun_scenario *scn)
{
    uint8_t trn[REALMRUN_TERRAIN_SIZE] = {0};
    trn[0] = 2u;
    memcpy(trn + 6u, "pln", sizeof("pln"));
    memcpy(trn + 15u, "wtr", sizeof("wtr"));
    memcpy(trn + 434u, "nvl", sizeof("nvl"));
    memcpy(trn + 443u, "fly", sizeof("fly"));
    memset(trn + 448u, 0xFFu, 20u);

    const realmrun_map *map = realmrun_scenario_map(scn);
    realmrun_map wmap = *map;
    uint8_t *wcells = malloc(map->cell_bytes);
    CHECK(wcells != NULL);
    if (!wcells) return;
    memcpy(wcells, map->cells, map->cell_bytes);
    wcells[(7u * map->row_stride) * REALMRUN_MAP_CELL] = 1u;
    wcells[(6u * map->row_stride) * REALMRUN_MAP_CELL] = 1u;
    wcells[(6u * map->row_stride + 1u) * REALMRUN_MAP_CELL] = 1u;
    wcells[(7u * map->row_stride + 1u) * REALMRUN_MAP_CELL] = 0u;
    wmap.cells = wcells;

    uint8_t land_raw[REALMRUN_ARM_SIZE] = {[0x9b] = 10, [0x9d] = 1};
    uint8_t fly_raw[REALMRUN_ARM_SIZE];
    memcpy(fly_raw, land_raw, sizeof(fly_raw));
    memcpy(fly_raw + 0xa9u, "flying", sizeof("flying"));
    realmrun_arm arm_fly, arm_land;
    CHECK(realmrun_arm_read(fly_raw, sizeof(fly_raw), &arm_fly) == REALMRUN_OK);
    CHECK(realmrun_arm_read(land_raw, sizeof(land_raw), &arm_land) == REALMRUN_OK);

    realmrun_game_config cfg = base_cfg();
    cfg.arms = &arm_fly;
    cfg.arm_count = 1;
    cfg.terrain_blob = trn;
    cfg.terrain_len = sizeof(trn);
    realmrun_game *g = calloc(1, sizeof(*g));
    realmrun_game *gl = calloc(1, sizeof(*gl));
    CHECK(g != NULL && gl != NULL);
    CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);
    for (int i = 0; i < g->cities.count; i++)
        g->cities.cities[i].side = 2;

    g->map = &wmap;
    int slot = realmrun_stack_spawn(&g->stacks, 1, 0, 7, REALMRUN_MOVE_FLYING);
    realmrun_stack *flyer = realmrun_stack_at(&g->stacks, slot);
    CHECK(flyer != NULL);
    CHECK(realmrun_stack_add_unit_typed(
        flyer, (realmrun_unit){.kind = 0, .move_max = 10, .move_points = 10},
        REALMRUN_MOVE_FLYING, 0) == REALMRUN_OK);
    realmrun_game_refresh_side_fog(g, 1);
    CHECK(realmrun_fog_visible(&g->fog, 1, 0, 4) == 1);

    size_t len = 0;
    uint8_t *blob = save_blob(g, &len);
    cfg.arms = &arm_land;
    CHECK(realmrun_game_load(gl, blob, len, &wmap, &cfg) == REALMRUN_OK);
    const realmrun_stack *relocated = NULL;
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        const realmrun_stack *candidate = realmrun_stack_at_const(&gl->stacks, i);
        if (candidate && candidate->side == 1) {
            relocated = candidate;
            break;
        }
    }
    CHECK(relocated && relocated->x == 1 && relocated->y == 7);
    CHECK(relocated && relocated->move_type == REALMRUN_MOVE_LAND);
    CHECK(relocated && relocated->unit_move_types[0] == REALMRUN_MOVE_LAND);
    CHECK(realmrun_fog_visible(&gl->fog, 1, 0, 4) == 0);
    CHECK(realmrun_fog_visible(&gl->fog, 1, 1, 7) == 1);

    free(blob);
    g->map = map;
    g->terrain_len = 0;
    g->arms = &arm_land;
    realmrun_stack_free(&g->stacks, slot);
    int land_slot = realmrun_stack_spawn(&g->stacks, 1, 0, 7, REALMRUN_MOVE_LAND);
    realmrun_stack *land = realmrun_stack_at(&g->stacks, land_slot);
    CHECK(land != NULL);
    CHECK(realmrun_stack_add_unit_typed(
        land, (realmrun_unit){.kind = 0, .move_max = 10, .move_points = 10},
        REALMRUN_MOVE_LAND, 0) == REALMRUN_OK);
    realmrun_game_refresh_side_fog(g, 1);
    CHECK(realmrun_fog_visible(&g->fog, 1, 0, 5) == 1);
    CHECK(realmrun_fog_visible(&g->fog, 1, 3, 7) == 0);

    blob = save_blob(g, &len);
    CHECK(realmrun_game_load(gl, blob, len, &wmap, &cfg) == REALMRUN_OK);
    const realmrun_stack *relocated2 = realmrun_stack_at_const(&gl->stacks, land_slot);
    CHECK(relocated2 && relocated2->side == 1 && relocated2->x == 1 &&
          relocated2->y == 7 && relocated2->move_type == REALMRUN_MOVE_LAND);
    CHECK(realmrun_fog_visible(&gl->fog, 1, 3, 7) == 1);

    realmrun_game_free(gl);
    free(blob);
    memcpy(g->terrain_blob, trn, sizeof(trn));
    g->terrain_len = sizeof(trn);
    g->cities.cities[2].x = 0;
    g->cities.cities[2].y = 6;
    size_t bad_sz = realmrun_game_save_size(g);
    uint8_t *bad_buf = malloc(bad_sz);
    CHECK(bad_buf != NULL);
    size_t bad_len = 0;
    CHECK(realmrun_game_save(g, bad_buf, bad_sz, &bad_len) == REALMRUN_E_INVALID);
    free(bad_buf);

    g->cities.cities[2].side = REALMRUN_SIDE_NEUTRAL;
    blob = save_blob(g, &len);
    CHECK(blob && blob[4] == 14u);
    g->map = &wmap;
    size_t invalid_size = realmrun_game_save_size(g);
    uint8_t *invalid_blob = malloc(invalid_size);
    CHECK(invalid_blob != NULL);
    size_t invalid_len = 0;
    CHECK(realmrun_game_save(g, invalid_blob, invalid_size, &invalid_len) == REALMRUN_E_INVALID);
    CHECK(realmrun_game_load(gl, blob, len, &wmap, &cfg) == REALMRUN_E_INVALID);
    free(invalid_blob);
    free(blob);

    g->cities.cities[2].side = 2;
    CHECK(realmrun_game_capture_city_disposition(
        g, 2, 1, REALMRUN_CAPTURE_RAZE, NULL) == REALMRUN_OK);
    CHECK(land->used && land->count == 1 && land->x == 1 && land->y == 7);
    CHECK(realmrun_fog_visible(&g->fog, 1, 3, 7) == 1);
    blob = save_blob(g, &len);
    CHECK(blob && blob[4] == 14u);
    CHECK(realmrun_game_load(gl, blob, len, &wmap, &cfg) == REALMRUN_OK);
    CHECK(gl->cities.cities[2].razed);

    realmrun_game_free(gl);
    free(gl);
    realmrun_game_free(g);
    free(g);
    free(blob);
    free(wcells);
}

static void test_capture_evacuation_fog(const realmrun_scenario *scn)
{
    realmrun_fog_sight_table sights;
    realmrun_fog_sight_table_neutral(&sights);
    sights.radius[REALMRUN_MOVE_LAND] = 2;
    sights.radius[REALMRUN_MOVE_FLYING] = 3;
    realmrun_game_config cfg = base_cfg();
    cfg.sights = &sights;
    realmrun_game *g = calloc(1, sizeof(*g));
    CHECK(g != NULL);
    CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);
    int city = city_of_side(g, 1);
    CHECK(city >= 0);
    g->cities.cities[city].x = 0;
    g->sides[3].active = 1;

    int src = realmrun_stack_spawn(&g->stacks, 1, 0, 1, REALMRUN_MOVE_LAND);
    realmrun_stack *mixed = realmrun_stack_at(&g->stacks, src);
    realmrun_unit unit = {.move_max = 10, .move_points = 10};
    CHECK(realmrun_stack_add_unit_typed(mixed, unit, REALMRUN_MOVE_FLYING, 0) == REALMRUN_OK);
    CHECK(realmrun_stack_add_unit_typed(mixed, unit, REALMRUN_MOVE_LAND, 0) == REALMRUN_OK);
    CHECK(realmrun_game_stack_sight(g, mixed) == 2);

    /* The city footprint blocks the other exits after capture. */
    int dst = realmrun_stack_spawn(&g->stacks, 1, 0, 0, REALMRUN_MOVE_LAND);
    int block = realmrun_stack_spawn(&g->stacks, 1, 1, 0, REALMRUN_MOVE_LAND);
    realmrun_stack *receiver = realmrun_stack_at(&g->stacks, dst);
    realmrun_stack *blocker = realmrun_stack_at(&g->stacks, block);
    for (int i = 0; i < REALMRUN_STACK_MAX_UNITS; i++) {
        if (i > 0)
            CHECK(realmrun_stack_add_unit_typed(receiver, unit, REALMRUN_MOVE_LAND, 0) == REALMRUN_OK);
        CHECK(realmrun_stack_add_unit_typed(blocker, unit, REALMRUN_MOVE_LAND, 0) == REALMRUN_OK);
    }

    realmrun_game_refresh_side_fog(g, 1);
    uint8_t allies[REALMRUN_GAME_MAX_SIDES][REALMRUN_GAME_MAX_SIDES] = {{0}};
    allies[1][3] = allies[3][1] = 1;
    realmrun_fog_sync_allies(&g->fog, &allies[0][0], g->side_count);
    CHECK(realmrun_fog_visible(&g->fog, 1, 3, 2));
    CHECK(realmrun_fog_visible(&g->fog, 3, 3, 2));

    CHECK(realmrun_game_capture_city(g, city, 2) == REALMRUN_OK);
    CHECK(receiver && receiver->count == REALMRUN_STACK_MAX_UNITS);
    CHECK(receiver && receiver->move_type == REALMRUN_MOVE_LAND);
    CHECK(realmrun_stack_at_const(&g->stacks, src) == NULL);
    for (unsigned y = 0; y <= 4; y++) {
        for (unsigned x = 0; x <= 3; x++) {
            if (x != 3 && y != 4) continue;
            int visible = y <= 2;
            CHECK(realmrun_fog_visible(&g->fog, 1, x, y) == visible);
            CHECK(realmrun_fog_visible(&g->fog, 3, x, y) == visible);
        }
    }
    realmrun_game_free(g);
    free(g);
}

int main(void)
{
    test_save_current_side();
    test_mapless_vector_coordinate_overflow();
    char dir[1024];
    realmrun_scenario *scn = open_fixture(dir);
    if (scn) {
        test_turn_loop(scn);
        test_direct_prod_city_footprint_anchor_blocked(scn);
        test_naval_production_without_terrain(scn);
        test_turn_income_saturates_treasury(scn);
        test_capture_and_victory(scn);
        test_capture_evacuation_fog(scn);
        test_cities_pct_after_raze(scn);
        test_conquest_journal(scn);
        test_save_load(scn);
        test_load_invalid_city_and_stack(scn);
        test_load_rejects_arm_naval_on_land_stack(scn);
        test_save_applied_move_bonus_roundtrip(scn);
        test_save_v14_and_v1_migration(scn);
        test_v14_arm_downgrade_relocates_flyer(scn);
        test_prev14_naval_migration(scn);
        test_prev14_flying_hero_stack(scn);
        test_save_unit_move_types(scn);
        test_save_owned_fog(scn);
        test_v14_reload_sight(scn);
        test_prev14_fog_does_not_expand(scn);
        test_prev14_relocation_to_neutral_city(scn);
        test_v10_relocation_fog(scn);
        test_v10_naval_city_relocation(scn);
        test_attack_surviving_flyer(scn);
        test_save_vector_queue(scn);
        test_vector_lookup_overrides_arm(scn);
        test_save_vector_queue_fifo(scn);
        test_determinism(scn);
        test_init_negatives(scn);
        test_per_move_type_sight(scn);
        test_spawn_reward_allies_skips_naval(scn);
        realmrun_scenario_close(scn);
    }
    cleanup_fixture(dir);
    test_terrain_token();
    test_unit_apply_battle();
    test_hero_personal_strength_once();
    test_slayer_effect_slots();
    test_merge_stacks_tile_passability();
    TEST_EXIT();
}
