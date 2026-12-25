/* SPDX-License-Identifier: GPL-3.0-or-later */
/* T-M6-03a..03f + T-M6-03 parity AI tests (FORMATS.md §S-M6-02). All fixtures
 * are synthetic scenario directories built at test time from the S-M4-01d
 * recipe (MAP with terrain classes + CITY production records + active SIDES
 * slots) — no game bytes, names or numbers. Covers:
 *   - production picked for idle cities (Target 6),
 *   - stack capturing adjacent and multi-turn-distant neutral cities,
 *   - path finder keeping the AI off impassable tiles (detour + walled target),
 *   - P2-NAVAL-AI-L3 amphibious play (S-M6-02 §"Naval embarkation", High):
 *     port walk + embark + channel sail + debark-capture of a neutral city,
 *     amphibious attack on a defended enemy port under the per-level strength
 *     ratio gate, and the no-port inland idler (never walks water, never
 *     sails land),
 *   - two same-seed AI-driven games saving byte-identical blobs + baseline golden,
 *   - empty-side no-op, scratch validation, and NULL-safety,
 *   - Target 1 (S-M6-02 §3 / §9, High): per-level neutral expansion pace
 *     (`Warlord` d3 > `Lord` d2 > `Knight` d1), counting a neutral task only
 *     when a stack actually advances toward or attacks/captures that neutral
 *     city and never letting two stacks claim the same neutral city in one
 *     turn, plus `Knight` d1 war declaration, enemy-city targeting, and >= 2:1
 *     combat-strength attack vs 1:1 hold-back,
 *   - Target 2 (S-M6-02 §6 / §9, High): single-enemy war preference & 1-on-1
 *     war partitioning across multiple AI sides (skipping rivals already at WAR
 *     with another active side, even when the only top-ire rival is engaged),
 *   - Target 3 (S-M6-02 §6 / §9, High): alliances accepted/offered ONLY when
 *     disposition `ire == 0` (rejecting `ire` 1..4 in vanilla UI band 0),
 *   - Target 4 (S-M6-02 §6 / §9, High): peace offer/accept when ire is low or
 *     clearly losing, plus side-index-order independence across WAR peace
 *     resolution, PEACE alliance evaluation, and PEACE war declaration,
 *   - Target 5 (S-M6-02 §6 / §9, High): PEACE/ALLIED cities and defenders are
 *     never targeted or attacked during `realmrun_ai_take_turn`.
 * Note: W3CP `F-07` (`ai-skills`, S-M6-02 §4 & S-M5-W3CP-b Q4) hero upgrade
 * weight/randomness helpers live in `src/core/codepatch_misc.h` and are tested
 * in `tests/test_codepatch_misc.c`. Target 7 (`<= 2 s/turn` AI turn budget,
 * S-M6-02 §8 / §9) is verified structurally by `tests/test_ai_onesearch.c`
 * (single-flood search per stack) and by the opt-in `tools/perf-budget.sh`
 * harness (`tests/test_perf.sh`); wall-clock thresholds are omitted from
 * default `ctest` unit tests because they are non-deterministic under
 * ASan/UBSan and `qemu-aarch64` emulation. */
#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE
#include "test_util.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../src/core/ai.h"
#include "../src/core/diplo_bribe.h"
#include "../src/core/game.h"
#include "../src/core/map_render.h" /* REALMRUN_CELL_CLASS */
#include "../src/core/movement.h"
#include "../src/core/scenario.h"
#include "../src/core/session.h"

/* ------------------------------------------------------------------ */
/* Synthetic scenario fixture                                           */
/* ------------------------------------------------------------------ */

typedef struct {
    const char *name;
    uint16_t    x, y;
    uint8_t     income;
    const char *tag;    /* single produced-army tag, or NULL for none */
    int         side;   /* REALMRUN_SIDE_NEUTRAL or a side id */
} city_spec;

static void put_u16le(uint8_t *buf, size_t off, uint16_t v)
{
    buf[off + 0] = (uint8_t)(v & 0xFF);
    buf[off + 1] = (uint8_t)(v >> 8);
}

static void build_city_record(uint8_t *r, const city_spec *c)
{
    memset(r, 0, REALMRUN_CITY_STRIDE);
    if (c->name) { size_t n = strlen(c->name); memcpy(r, c->name, n); }
    put_u16le(r, REALMRUN_CITY_X, c->x);
    put_u16le(r, REALMRUN_CITY_Y, c->y);
    r[REALMRUN_CITY_OFF_DEFENCE] = 100;
    r[REALMRUN_CITY_OFF_LEVEL]   = 2;
    r[REALMRUN_CITY_OFF_INCOME]  = c->income;
    r[REALMRUN_CITY_OFF_STYLE]   = 0;
    r[REALMRUN_CITY_OFF_OWNER]   = (uint8_t)c->side;
    if (c->tag) {
        size_t n = strlen(c->tag);
        memcpy(r + REALMRUN_CITY_OFF_PROD, c->tag, n);
    }
}

static void write_file(const char *dir, const char *name, const uint8_t *data, size_t len)
{
    char path[4096];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    FILE *f = fopen(path, "wb");
    if (!f) { fprintf(stderr, "fixture setup failed: %s\n", path); exit(2); }
    if (len) fwrite(data, 1, len, f);
    fclose(f);
}

/* Builds MAP (with per-tile terrain class from `cls`, row-major W*H, NULL = all
 * class 0) + CITY + SIDES into a fresh temp dir and opens it. `active[]` lists
 * the side ids (1..7) to mark active. */
static realmrun_scenario *open_fixture(char *dir_out, unsigned W, unsigned H, unsigned stride,
                                       const uint8_t *cls,
                                       const city_spec *cities, int ncities,
                                       const int *active, int nactive)
{
    char tmpl[1024];
    const char *tmpdir = getenv("TMPDIR");
    int len = snprintf(tmpl, sizeof(tmpl), "%s/realmrun-ai-XXXXXX",
                       tmpdir && *tmpdir ? tmpdir : ".");
    CHECK(len >= 0 && (size_t)len < sizeof(tmpl));
    if (len < 0 || (size_t)len >= sizeof(tmpl)) return NULL;
    char *dir = mkdtemp(tmpl);
    CHECK(dir != NULL);
    if (!dir) return NULL;
    strcpy(dir_out, dir);

    size_t mapfile = REALMRUN_MAP_HEADER + (size_t)stride * H * REALMRUN_MAP_CELL;
    uint8_t *mapbuf = calloc(1, mapfile);
    put_u16le(mapbuf, 0, (uint16_t)W);
    put_u16le(mapbuf, 2, (uint16_t)H);
    put_u16le(mapbuf, 4, (uint16_t)stride);
    /* log2(stride): stride is a power of two (nextPow2(W)). */
    uint16_t log2s = 0;
    while ((1u << log2s) < stride) log2s++;
    put_u16le(mapbuf, 6, log2s);
    put_u16le(mapbuf, 8, (uint16_t)(stride * H));
    put_u16le(mapbuf, 10, REALMRUN_MAP_MINI_H);
    put_u16le(mapbuf, 12, REALMRUN_MAP_MINI_W);
    if (cls) {
        for (unsigned y = 0; y < H; y++)
            for (unsigned x = 0; x < W; x++) {
                uint8_t *cell = mapbuf + REALMRUN_MAP_HEADER +
                                ((size_t)y * stride + x) * REALMRUN_MAP_CELL;
                cell[REALMRUN_CELL_CLASS] = cls[y * W + x];
            }
    }
    write_file(dir, "MAP.DAT", mapbuf, mapfile);
    free(mapbuf);

    size_t clen = 2 + (size_t)ncities * REALMRUN_CITY_STRIDE;
    uint8_t *city = calloc(1, clen);
    put_u16le(city, 0, (uint16_t)ncities);
    for (int i = 0; i < ncities; i++)
        build_city_record(city + 2 + (size_t)i * REALMRUN_CITY_STRIDE, &cities[i]);
    write_file(dir, "CITY.DAT", city, clen);
    free(city);

    uint8_t sides[REALMRUN_SIDES_SIZE];
    memset(sides, 0, sizeof(sides));
    for (int i = 0; i < nactive; i++)
        sides[active[i] * REALMRUN_SIDES_RECORD] = 1;
    write_file(dir, "SIDES.DAT", sides, sizeof(sides));

    realmrun_scenario *scn = NULL;
    CHECK(realmrun_scenario_open(&scn, dir) == REALMRUN_OK);
    return scn;
}

static void cleanup_fixture(const char *dir)
{
    const char *names[] = {"MAP.DAT", "CITY.DAT", "SIDES.DAT"};
    char path[4096];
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
    cfg.seed = 7;
    cfg.start_treasury = 100;
    return cfg;
}

/* A cost table where terrain class 2 is an impassable wall to land; everything
 * else is the placeholder cost 2; roads cost 1. Mirrors the movement-test table
 * so the path finder treats class-2 tiles as walls. */
static void build_wall_table(realmrun_move_cost_table *t)
{
    realmrun_move_cost_table_neutral(t);
    t->enter[REALMRUN_MOVE_LAND][2]   = REALMRUN_COST_IMPASSABLE;
    t->enter[REALMRUN_MOVE_NAVAL][2]  = REALMRUN_COST_IMPASSABLE;
    t->enter[REALMRUN_MOVE_FLYING][2] = REALMRUN_COST_IMPASSABLE;
}

static int city_index_at(const realmrun_game *g, unsigned x, unsigned y)
{
    for (int i = 0; i < g->cities.count; i++)
        if (g->cities.cities[i].x == x && g->cities.cities[i].y == y) return i;
    return -1;
}

/* Spawn one land stack of `side` at (x,y) with a single unit of move allowance
 * `mv`. Returns the stack index. */
static int spawn_land_stack(realmrun_game *g, int side, unsigned x, unsigned y, uint16_t mv)
{
    int idx = realmrun_stack_spawn(&g->stacks, side, x, y, REALMRUN_MOVE_LAND);
    CHECK(idx >= 0);
    realmrun_stack *s = realmrun_stack_at(&g->stacks, idx);
    realmrun_unit u = {0};
    u.move_points = mv;
    u.move_max = mv;
    u.kind = 0;
    CHECK(realmrun_stack_add_unit(s, u) == REALMRUN_OK);
    return idx;
}

/* ------------------------------------------------------------------ */
/* Tests                                                                */
/* ------------------------------------------------------------------ */

static void test_threatened_city_walls(void)
{
    char dir[1024];
    const city_spec cs[] = {
        {"Home", 1, 1, 10, "foot", 1},
        {"Other", 1, 2, 10, "foot", 1},
    };
    const int active[] = {1, 2};
    realmrun_scenario *scn = open_fixture(dir, 16, 16, 16, NULL, cs, 2, active, 2);
    if (scn) {
        /* Nearby, outside radius, low difficulty, and peaceful neighbour. */
        for (int test = 0; test < 4; test++) {
            realmrun_game *g = calloc(1, sizeof(*g));
            realmrun_game_config cfg = base_cfg();
            cfg.lookup = realmrun_unit_spec_neutral;
            CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);
            g->sides[1].treasury = 500;
            int ci = city_index_at(g, 1, 1);
            int other = city_index_at(g, 1, 2);
            unsigned before = g->cities.cities[ci].defence;
            unsigned other_before = g->cities.cities[other].defence;
            spawn_land_stack(g, 2, test == 1 ? 8 : 7, 1, 0);
            realmrun_diplo_state diplo;
            realmrun_diplo_init(&diplo, g->side_count);
            realmrun_ai_config ai = {.difficulty = test == 2 ? 1 : 2,
                                     .diplo = test == 3 ? &diplo : NULL};
            CHECK(realmrun_ai_take_turn(g, 1, &ai, &g->rng, NULL) == REALMRUN_OK);
            CHECK(g->cities.cities[ci].defence ==
                  (test == 0 ? (before + 100u > 255u ? 255u : before + 100u) : before));
            CHECK(g->cities.cities[other].defence == other_before);
            CHECK(g->sides[1].treasury == (test == 0 ? 400 : 500));
            realmrun_game_free(g);
            free(g);
        }
        realmrun_scenario_close(scn);
    }
    cleanup_fixture(dir);
}

/* Production is selected for idle owned cities; nothing moves with no stacks. */
static void test_production(void)
{
    char dir[1024];
    const city_spec cs[] = {
        {"Home", 1, 1, 10, "foot", 1},
        {"Nez",  4, 4, 5,  "foot", REALMRUN_SIDE_NEUTRAL},
    };
    const int active[] = {1};

    realmrun_scenario *scn = open_fixture(dir, 8, 8, 8, NULL, cs, 2, active, 1);
    if (scn) {
        realmrun_game *g = calloc(1, sizeof(*g));
        realmrun_game_config cfg = base_cfg();
        CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);

        int ci = city_index_at(g, 1, 1);
        CHECK(ci >= 0 && g->cities.cities[ci].selected == -1);

        realmrun_ai_config ai = {1, NULL, NULL, NULL, NULL, NULL};
        realmrun_ai_report rep;
        CHECK(realmrun_ai_take_turn(g, 1, &ai, &g->rng, &rep) == REALMRUN_OK);

        CHECK(rep.production_selected == 1);
        CHECK(rep.stacks_moved == 0 && rep.cities_captured == 0 && rep.blocked == 0);
        CHECK(g->cities.cities[ci].selected >= 0);
        /* The neutral city is never given a production order by side 1. */
        int nz = city_index_at(g, 4, 4);
        CHECK(nz >= 0 && g->cities.cities[nz].selected == -1);
        /* A second call does not re-select (idempotent on an already-producing city). */
        CHECK(realmrun_ai_take_turn(g, 1, &ai, &g->rng, &rep) == REALMRUN_OK);
        CHECK(rep.production_selected == 0);

        realmrun_game_free(g);
        free(g);
        realmrun_scenario_close(scn);
    }
    cleanup_fixture(dir);
}

/* A stack reaches and captures a multi-turn-distant neutral city. */
static void test_capture_neutral(void)
{
    char dir[1024];
    const city_spec cs[] = {
        {"Home", 1, 1, 10, "foot", 1},
        {"Nez",  2, 1, 5,  "foot", REALMRUN_SIDE_NEUTRAL},
    };
    const int active[] = {1};

    realmrun_scenario *scn = open_fixture(dir, 8, 8, 8, NULL, cs, 2, active, 1);
    if (scn) {
        realmrun_game *g = calloc(1, sizeof(*g));
        realmrun_game_config cfg = base_cfg();
        CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);

        /* Stack four tiles south of the neutral city; move 2 => one step/turn. */
        spawn_land_stack(g, 1, 2, 5, 2);
        int nz = city_index_at(g, 2, 1);
        CHECK(nz >= 0 && g->cities.cities[nz].side == REALMRUN_SIDE_NEUTRAL);

        realmrun_ai_config ai = {1, NULL, NULL, NULL, NULL, NULL};
        int captured = 0, moved_turns = 0;
        for (int t = 0; t < 8 && !captured; t++) {
            realmrun_game_begin_turn(g); /* refresh move points, keep side 1 current */
            realmrun_ai_report rep;
            CHECK(realmrun_ai_take_turn(g, 1, &ai, &g->rng, &rep) == REALMRUN_OK);
            if (rep.stacks_moved) moved_turns++;
            if (g->cities.cities[nz].side == 1) captured = 1;
        }
        CHECK(captured);
        CHECK(moved_turns >= 2); /* genuinely multi-turn travel */
        CHECK(realmrun_game_side_city_count(g, 1) == 2);

        realmrun_game_free(g);
        free(g);
        realmrun_scenario_close(scn);
    }
    cleanup_fixture(dir);
}

/* With a wall between the stack and a reachable neutral city, the AI detours
 * through the gap and NEVER stands on an impassable (class-2) tile. */
static void test_no_impassable_detour(void)
{
    char dir[1024];
    /* W=6,H=5: wall column x=3 on rows 0..3, gap at (3,4). */
    static const uint8_t CLS[5 * 6] = {
        0,0,0,2,0,0,
        0,0,0,2,0,0,
        0,0,0,2,0,0,
        0,0,0,2,0,0,
        0,0,0,0,0,0,
    };
    const city_spec cs[] = {
        {"Home", 0, 0, 10, "foot", 1},
        {"Nez",  4, 1, 5,  "foot", REALMRUN_SIDE_NEUTRAL},
    };
    const int active[] = {1};

    realmrun_scenario *scn = open_fixture(dir, 6, 5, 8, CLS, cs, 2, active, 1);
    if (scn) {
        realmrun_game *g = calloc(1, sizeof(*g));
        realmrun_game_config cfg = base_cfg();
        CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);
        const realmrun_map *m = realmrun_scenario_map(scn);

        int sidx = spawn_land_stack(g, 1, 2, 1, 2); /* left of the wall */
        int nz = city_index_at(g, 4, 1);

        realmrun_move_cost_table wall;
        build_wall_table(&wall);
        realmrun_ai_config ai = {1, &wall, NULL, NULL, NULL, NULL};

        int captured = 0;
        for (int t = 0; t < 20 && !captured; t++) {
            realmrun_game_begin_turn(g);
            realmrun_ai_report rep;
            CHECK(realmrun_ai_take_turn(g, 1, &ai, &g->rng, &rep) == REALMRUN_OK);
            const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, sidx);
            CHECK(s != NULL);
            /* Never on a wall tile, and x=3 only ever at the gap row y=4. */
            const uint8_t *cell = realmrun_map_cell(m, s->x, s->y);
            CHECK(cell && cell[REALMRUN_CELL_CLASS] != 2);
            if (s->x == 3) CHECK(s->y == 4);
            if (g->cities.cities[nz].side == 1) captured = 1;
        }
        CHECK(captured); /* the detour still reaches the city */

        realmrun_game_free(g);
        free(g);
        realmrun_scenario_close(scn);
    }
    cleanup_fixture(dir);
}

/* A neutral city walled off completely is unreachable: the stack never moves and
 * never steps onto the impassable barrier. */
static void test_no_impassable_unreachable(void)
{
    char dir[1024];
    /* W=5,H=3: solid wall column x=2 (no gap) splits the map. */
    static const uint8_t CLS[3 * 5] = {
        0,0,2,0,0,
        0,0,2,0,0,
        0,0,2,0,0,
    };
    const city_spec cs[] = {
        {"Home", 0, 1, 10, "foot", 1},
        {"Nez",  4, 1, 5,  "foot", REALMRUN_SIDE_NEUTRAL},
    };
    const int active[] = {1};

    realmrun_scenario *scn = open_fixture(dir, 5, 3, 8, CLS, cs, 2, active, 1);
    if (scn) {
        realmrun_game *g = calloc(1, sizeof(*g));
        realmrun_game_config cfg = base_cfg();
        CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);

        int sidx = spawn_land_stack(g, 1, 1, 1, 10); /* plenty of move points */
        int nz = city_index_at(g, 4, 1);

        realmrun_move_cost_table wall;
        build_wall_table(&wall);
        realmrun_ai_config ai = {2, &wall, NULL, NULL, NULL, NULL}; /* d2 would target it if reachable */

        realmrun_game_begin_turn(g);
        realmrun_ai_report rep;
        CHECK(realmrun_ai_take_turn(g, 1, &ai, &g->rng, &rep) == REALMRUN_OK);

        const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, sidx);
        CHECK(s && s->x == 1 && s->y == 1); /* did not move toward the walled target */
        CHECK(rep.stacks_moved == 0 && rep.cities_captured == 0);
        CHECK(g->cities.cities[nz].side == REALMRUN_SIDE_NEUTRAL);

        realmrun_game_free(g);
        free(g);
        realmrun_scenario_close(scn);
    }
    cleanup_fixture(dir);
}

/* ------------------------------------------------------------------ */
/* P2-NAVAL-AI-L3: amphibious embark/debark (S-M6-02 §"Naval           */
/* embarkation and water transit", High)                               */
/* ------------------------------------------------------------------ */

static int spawn_land_army(realmrun_game *g, int side, unsigned x, unsigned y,
                           uint16_t mv, int n); /* defined below */

/* A sea table: terrain class 2 is water (land blocked, boats pass at the
 * placeholder cost), classes 0/1 are land (boats blocked, land passes). */
static void build_sea_table(realmrun_move_cost_table *t)
{
    realmrun_move_cost_table_neutral(t);
    t->enter[REALMRUN_MOVE_LAND][2]  = REALMRUN_COST_IMPASSABLE;
    t->enter[REALMRUN_MOVE_NAVAL][0] = REALMRUN_COST_IMPASSABLE;
    t->enter[REALMRUN_MOVE_NAVAL][1] = REALMRUN_COST_IMPASSABLE;
}

/* W=9,H=5 two-island board: land x=0..3, one water column x=4, land x=5..8.
 * A port city on the left island (footprint 2x3..boardable from x=3) and a
 * neutral city across the channel (footprint 5..6, approach water x=4). */
static const uint8_t SEA_CLS[5 * 9] = {
    0,0,0,0,2,0,0,0,0,
    0,0,0,0,2,0,0,0,0,
    0,0,0,0,2,0,0,0,0,
    0,0,0,0,2,0,0,0,0,
    0,0,0,0,2,0,0,0,0,
};

/* A land stack cut off by water walks to its own port, boards, sails the
 * channel and debarks onto the neutral city, capturing it. It never walks
 * on water nor sails on land, and ends the invasion as a LAND stack. */
static void test_naval_amphibious_capture(void)
{
    char dir[1024];
    const city_spec cs[] = {
        {"Home", 2, 1, 10, "foot", 1},
        {"Nez",  5, 1, 5,  "foot", REALMRUN_SIDE_NEUTRAL},
    };
    const int active[] = {1};

    realmrun_scenario *scn = open_fixture(dir, 9, 5, 16, SEA_CLS, cs, 2, active, 1);
    if (scn) {
        realmrun_game *g = calloc(1, sizeof(*g));
        realmrun_game_config cfg = base_cfg();
        CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);
        const realmrun_map *m = realmrun_scenario_map(scn);

        int sidx = spawn_land_stack(g, 1, 0, 3, 20);
        int nz = city_index_at(g, 5, 1);

        realmrun_move_cost_table sea;
        build_sea_table(&sea);
        realmrun_ai_config ai = {3, &sea, NULL, NULL, NULL, NULL};

        int captured = 0;
        for (int t = 0; t < 12 && !captured; t++) {
            realmrun_game_begin_turn(g);
            realmrun_ai_report rep;
            CHECK(realmrun_ai_take_turn(g, 1, &ai, &g->rng, &rep) == REALMRUN_OK);
            const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, sidx);
            CHECK(s != NULL);
            /* layer discipline: land stacks never stand on water tiles. */
            const uint8_t *cell = realmrun_map_cell(m, s->x, s->y);
            CHECK(cell && (s->move_type != REALMRUN_MOVE_LAND ||
                           cell[REALMRUN_CELL_CLASS] != 2));
            if (g->cities.cities[nz].side == 1) captured = 1;
        }
        CHECK(captured);
        CHECK(realmrun_game_side_city_count(g, 1) == 2);
        const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, sidx);
        CHECK(s && s->move_type == REALMRUN_MOVE_LAND); /* debarked again */

        realmrun_game_free(g);
        free(g);
        realmrun_scenario_close(scn);
    }
    cleanup_fixture(dir);
}

/* An amphibious attack: a strong stack boards, sails across and attacks the
 * defended enemy port city from the water under the same d3 1:1 strength
 * ratio gate as land attacks, capturing it on a win. */
static void test_naval_amphibious_attack(void)
{
    char dir[1024];
    const city_spec cs[] = {
        {"Home", 2, 1, 10, "foot", 1},
        {"Foe",  5, 1, 5,  "foot", 2},
    };
    const int active[] = {1, 2};

    int captured_once = 0, attacked_every = 1;
    for (uint64_t seed = 0; seed < 8; seed++) {
        realmrun_scenario *scn = open_fixture(dir, 9, 5, 16, SEA_CLS, cs, 2, active, 2);
        if (!scn) { cleanup_fixture(dir); continue; }
        realmrun_game *g = calloc(1, sizeof(*g));
        realmrun_game_config cfg = base_cfg();
        cfg.seed = seed;
        CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);
        int fc = city_index_at(g, 5, 1);
        g->cities.cities[fc].defence = 0; /* reliable win for the 4-vs-1 attack */

        int atk = spawn_land_army(g, 1, 0, 3, 20, 4); /* amphibious attacker */
        spawn_land_army(g, 2, 5, 1, 2, 1);  /* lone defender on Foe anchor */

        realmrun_move_cost_table sea;
        build_sea_table(&sea);
        realmrun_ai_config ai = {3, &sea, NULL, NULL, NULL, NULL};

        int attacked = 0, captured = 0;
        for (int t = 0; t < 10 && !captured; t++) {
            realmrun_game_begin_turn(g);
            realmrun_ai_report rep;
            CHECK(realmrun_ai_take_turn(g, 1, &ai, &g->rng, &rep) == REALMRUN_OK);
            if (rep.attacks > 0) attacked = 1;
            if (g->cities.cities[fc].side == 1) captured = 1;
        }
        if (!attacked) attacked_every = 0;
        if (captured) {
            captured_once = 1;
            /* the warship grounds after taking the port: the winner left the
             * naval layer and stands on the captured land city tile */
            const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, atk);
            CHECK(s && s->move_type == REALMRUN_MOVE_LAND);
            CHECK(s->x == 5 && s->y == 1);
        }

        realmrun_game_free(g);
        free(g);
        realmrun_scenario_close(scn);
        cleanup_fixture(dir);
    }
    CHECK(attacked_every);
    CHECK(captured_once);
}

/* Tiny-MP fleets WAIT afloat instead of ping-ponging: when the neutral quay
 * is unaffordable but an own-side quay would be affordable (cheap home
 * terrain), the stack must not debark home every turn — it holds position on
 * the water and lands at the neutral city next turn. */
static void test_naval_waits_for_neutral_quay(void)
{
    char dir[1024];
    /* Left island cheap (class 1, land cost 1), right island class 0
     * (land cost 2): with 1 MP after boarding, the own quay (1) would be
     * affordable while the neutral quay (2) is not. */
    static const uint8_t CLS[5 * 9] = {
        1,1,1,1,2,0,0,0,0,
        1,1,1,1,2,0,0,0,0,
        1,1,1,1,2,0,0,0,0,
        1,1,1,1,2,0,0,0,0,
        1,1,1,1,2,0,0,0,0,
    };
    const city_spec cs[] = {
        {"Home", 2, 1, 10, "foot", 1},
        {"Nez",  5, 1, 5,  "foot", REALMRUN_SIDE_NEUTRAL},
    };
    const int active[] = {1};

    realmrun_scenario *scn = open_fixture(dir, 9, 5, 16, CLS, cs, 2, active, 1);
    if (scn) {
        realmrun_game *g = calloc(1, sizeof(*g));
        realmrun_game_config cfg = base_cfg();
        CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);

        /* 3 MP: boarding (2) leaves 1 — too little for the neutral quay (2),
         * enough for Home's own quay (1). */
        int sidx = spawn_land_stack(g, 1, 3, 1, 3);
        int nz = city_index_at(g, 5, 1);

        realmrun_move_cost_table sea;
        build_sea_table(&sea);
        sea.enter[REALMRUN_MOVE_LAND][1] = 1; /* cheap home terrain */
        realmrun_ai_config ai = {3, &sea, NULL, NULL, NULL, NULL};

        realmrun_game_begin_turn(g);
        realmrun_ai_report rep;
        CHECK(realmrun_ai_take_turn(g, 1, &ai, &g->rng, &rep) == REALMRUN_OK);
        const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, sidx);
        /* boarded and waits ON THE WATER beside the neutral port */
        CHECK(s && s->move_type == REALMRUN_MOVE_NAVAL && s->x == 4);
        CHECK(g->cities.cities[nz].side == REALMRUN_SIDE_NEUTRAL);

        int captured = 0;
        for (int t = 0; t < 3 && !captured; t++) {
            realmrun_game_begin_turn(g);
            realmrun_ai_report rep2;
            CHECK(realmrun_ai_take_turn(g, 1, &ai, &g->rng, &rep2) == REALMRUN_OK);
            if (g->cities.cities[nz].side == 1) captured = 1;
        }
        CHECK(captured); /* landed and took the neutral port next turn */
        s = realmrun_stack_at_const(&g->stacks, sidx);
        CHECK(s && s->move_type == REALMRUN_MOVE_LAND);

        realmrun_game_free(g);
        free(g);
        realmrun_scenario_close(scn);
    }
    cleanup_fixture(dir);
}

/* No port, no navy: with boardable water on the map but the only own city
 * inland, a cut-off land stack still idles (nothing to embark from). */
static void test_naval_no_port_no_move(void)
{
    char dir[1024];
    /* Same channel, but Home sits inland (footprint x1..2, ring x0..3: no
     * water), so it is not a port. */
    static const uint8_t CLS[5 * 9] = {
        0,0,0,0,2,0,0,0,0,
        0,0,0,0,2,0,0,0,0,
        0,0,0,0,2,0,0,0,0,
        0,0,0,0,2,0,0,0,0,
        0,0,0,0,2,0,0,0,0,
    };
    const city_spec cs[] = {
        {"Home", 1, 1, 10, "foot", 1},
        {"Nez",  5, 1, 5,  "foot", REALMRUN_SIDE_NEUTRAL},
    };
    const int active[] = {1};

    realmrun_scenario *scn = open_fixture(dir, 9, 5, 16, CLS, cs, 2, active, 1);
    if (scn) {
        realmrun_game *g = calloc(1, sizeof(*g));
        realmrun_game_config cfg = base_cfg();
        CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);

        int sidx = spawn_land_stack(g, 1, 1, 2, 10); /* on Home footprint */
        int nz = city_index_at(g, 5, 1);

        realmrun_move_cost_table sea;
        build_sea_table(&sea);
        realmrun_ai_config ai = {3, &sea, NULL, NULL, NULL, NULL};

        realmrun_game_begin_turn(g);
        realmrun_ai_report rep;
        CHECK(realmrun_ai_take_turn(g, 1, &ai, &g->rng, &rep) == REALMRUN_OK);

        const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, sidx);
        CHECK(s && s->x == 1 && s->y == 2); /* no port -> no move at all */
        CHECK(s->move_type == REALMRUN_MOVE_LAND);
        CHECK(rep.stacks_moved == 0 && rep.cities_captured == 0);
        CHECK(g->cities.cities[nz].side == REALMRUN_SIDE_NEUTRAL);

        realmrun_game_free(g);
        free(g);
        realmrun_scenario_close(scn);
    }
    cleanup_fixture(dir);
}

/* Run an AI-vs-AI game for `k` side-turns and return its save blob. */
static uint8_t *run_ai_game(const realmrun_scenario *scn, int k, int difficulty, size_t *out_len)
{
    realmrun_game *g = calloc(1, sizeof(*g));
    realmrun_game_config cfg = base_cfg();
    CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);

    /* Identical opening armies for both players (deterministic setup). */
    spawn_land_stack(g, 1, 1, 2, 2);
    spawn_land_stack(g, 2, 6, 5, 2);

    realmrun_ai_config ai = {difficulty, NULL, NULL, NULL, NULL, NULL};
    int winner = -1;
    for (int step = 0; step < k && winner < 0 && g->current >= 0; step++) {
        realmrun_game_begin_turn(g);
        realmrun_ai_take_turn(g, g->current, &ai, &g->rng, NULL);
        winner = realmrun_game_end_turn(g);
    }

    size_t sz = realmrun_game_save_size(g);
    uint8_t *b = malloc(sz);
    CHECK(realmrun_game_save(g, b, sz, out_len) == REALMRUN_OK);
    CHECK(*out_len == sz);

    realmrun_game_free(g);
    free(g);
    return b;
}

/* As run_ai_game, but drives the AI through a caller-owned path scratch so the
 * turn is heap-free. Sized for the map and the neutral placeholder costs (what the
 * AI uses with cfg.costs NULL), over every move type. */
static uint8_t *run_ai_game_scratch(const realmrun_scenario *scn, int k, int difficulty,
                                    size_t *out_len)
{
    realmrun_game *g = calloc(1, sizeof(*g));
    realmrun_game_config cfg = base_cfg();
    CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);

    spawn_land_stack(g, 1, 1, 2, 2);
    spawn_land_stack(g, 2, 6, 5, 2);

    realmrun_move_cost_table neutral;
    realmrun_move_cost_table_neutral(&neutral);
    size_t cells = (size_t)g->map->width * g->map->height;
    uint32_t ms = 0;
    for (int mt = 0; mt < REALMRUN_MOVE_TYPE_COUNT; mt++) {
        uint32_t v = realmrun_move_cost_table_max_step(&neutral, (realmrun_move_type)mt);
        if (v > ms) ms = v;
    }
    size_t need = realmrun_path_scratch_bytes(cells, ms);
    void *buf = malloc(need);
    CHECK(buf != NULL);
    realmrun_path_scratch sc = { buf, need };

    realmrun_ai_config ai = {difficulty, NULL, &sc, NULL, NULL, NULL};
    int winner = -1;
    for (int step = 0; step < k && winner < 0 && g->current >= 0; step++) {
        realmrun_game_begin_turn(g);
        realmrun_ai_take_turn(g, g->current, &ai, &g->rng, NULL);
        winner = realmrun_game_end_turn(g);
    }

    size_t sz = realmrun_game_save_size(g);
    uint8_t *b = malloc(sz);
    CHECK(realmrun_game_save(g, b, sz, out_len) == REALMRUN_OK);
    CHECK(*out_len == sz);

    free(buf);
    realmrun_game_free(g);
    free(g);
    return b;
}

/* The heap-free (scratch) AI produces byte-identical results to the allocating
 * AI over the same game. */
static void test_scratch_identical(void)
{
    char dir[1024];
    const city_spec cs[] = {
        {"Aaa", 1, 1, 10, "foot",  1},
        {"Bbb", 6, 6, 20, "rider", 2},
        {"Nez", 3, 3, 5,  "foot",  REALMRUN_SIDE_NEUTRAL},
    };
    const int active[] = {1, 2};

    realmrun_scenario *scn = open_fixture(dir, 8, 8, 8, NULL, cs, 3, active, 2);
    if (scn) {
        size_t lh = 0, ls = 0;
        uint8_t *bh = run_ai_game(scn, 10, 2, &lh);
        uint8_t *bs = run_ai_game_scratch(scn, 10, 2, &ls);
        CHECK(lh == ls && memcmp(bh, bs, lh) == 0);
        free(bh);
        free(bs);
        realmrun_scenario_close(scn);
    }
    cleanup_fixture(dir);
}

/* A foreign stack on the corridor is never entered or passed: the stack halts on
 * the tile before it and does not capture past it. */
static void test_occupancy_corridor(void)
{
    char dir[1024];
    /* W=5,H=1 open corridor; target neutral city at the far end (4,0). */
    const city_spec cs[] = {
        {"Home", 0, 0, 10, "foot", 1},
        {"Nez",  4, 0, 5,  "foot", REALMRUN_SIDE_NEUTRAL},
    };
    const int active[] = {1, 2};

    realmrun_scenario *scn = open_fixture(dir, 5, 1, 8, NULL, cs, 2, active, 2);
    if (scn) {
        realmrun_game *g = calloc(1, sizeof(*g));
        realmrun_game_config cfg = base_cfg();
        CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);

        int sidx = spawn_land_stack(g, 1, 0, 0, 10); /* enough to reach (4,0) */
        spawn_land_stack(g, 2, 2, 0, 2);             /* enemy blocks the corridor */
        int nz = city_index_at(g, 4, 0);

        realmrun_ai_config ai = {1, NULL, NULL, NULL, NULL, NULL};
        realmrun_game_begin_turn(g);
        realmrun_ai_report rep;
        CHECK(realmrun_ai_take_turn(g, 1, &ai, &g->rng, &rep) == REALMRUN_OK);

        const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, sidx);
        CHECK(s && s->x == 1 && s->y == 0);     /* stopped before the enemy at (2,0) */
        CHECK(rep.stacks_moved == 1);
        CHECK(rep.cities_captured == 0);        /* never reached/passed the far city */
        CHECK(g->cities.cities[nz].side == REALMRUN_SIDE_NEUTRAL);

        realmrun_game_free(g);
        free(g);
        realmrun_scenario_close(scn);
    }
    cleanup_fixture(dir);
}

/* A target city defended by a foreign stack is not captured: the stack halts
 * adjacent and the attempt is reported as blocked. */
static void test_occupancy_defended_city(void)
{
    char dir[1024];
    /* W=3,H=1; neutral target city at (2,0) occupied by an enemy stack. */
    const city_spec cs[] = {
        {"Home", 0, 0, 10, "foot", 1},
        {"Nez",  2, 0, 5,  "foot", REALMRUN_SIDE_NEUTRAL},
    };
    const int active[] = {1, 2};

    realmrun_scenario *scn = open_fixture(dir, 3, 1, 4, NULL, cs, 2, active, 2);
    if (scn) {
        realmrun_game *g = calloc(1, sizeof(*g));
        realmrun_game_config cfg = base_cfg();
        CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);

        int sidx = spawn_land_stack(g, 1, 0, 0, 10);
        spawn_land_stack(g, 2, 2, 0, 2);     /* defender on the city tile */
        int nz = city_index_at(g, 2, 0);

        realmrun_ai_config ai = {1, NULL, NULL, NULL, NULL, NULL};
        realmrun_game_begin_turn(g);
        realmrun_ai_report rep;
        CHECK(realmrun_ai_take_turn(g, 1, &ai, &g->rng, &rep) == REALMRUN_OK);

        const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, sidx);
        CHECK(s && s->x == 1 && s->y == 0);  /* halted adjacent to the defended city */
        CHECK(rep.cities_captured == 0);
        CHECK(rep.blocked == 1);
        CHECK(g->cities.cities[nz].side == REALMRUN_SIDE_NEUTRAL);

        realmrun_game_free(g);
        free(g);
        realmrun_scenario_close(scn);
    }
    cleanup_fixture(dir);
}

/* Spawn a land stack of `side` at (x,y) with `n` units (move allowance `mv`). */
static int spawn_land_army(realmrun_game *g, int side, unsigned x, unsigned y,
                           uint16_t mv, int n)
{
    int idx = realmrun_stack_spawn(&g->stacks, side, x, y, REALMRUN_MOVE_LAND);
    CHECK(idx >= 0);
    realmrun_stack *s = realmrun_stack_at(&g->stacks, idx);
    for (int i = 0; i < n; i++) {
        realmrun_unit u = {0};
        u.move_points = mv;
        u.move_max = mv;
        u.kind = 0;
        CHECK(realmrun_stack_add_unit(s, u) == REALMRUN_OK);
    }
    return idx;
}

/* d2: a stack halting adjacent to a weaker foreign-defended enemy city ATTACKS
 * (not just `blocked`) and, winning, captures the city. d1 on the same board
 * still only reports `blocked`. */
static void test_ai_d2_attack_captures(void)
{
    char dir[1024];
    /* W=3,H=1; enemy city at (2,0) held by a lone defender, zero defence so a
     * strong attacker reliably wins. */
    const city_spec cs[] = {
        {"Home", 0, 0, 10, "foot", 1},
        {"Enemy", 2, 0, 5, "foot", 2},
    };
    const int active[] = {1, 2};

    /* Many seeds: d2 attacks every time; a win captures. Scan a few to land a
     * deterministic win (8-vs-1, zero defence => defender almost never wins). */
    int captured_once = 0, attacked_every = 1;
    for (uint64_t seed = 0; seed < 16; seed++) {
        realmrun_scenario *scn = open_fixture(dir, 3, 1, 4, NULL, cs, 2, active, 2);
        if (!scn) { cleanup_fixture(dir); continue; }
        /* Override the city defence to 0 on the parsed table (own placeholder). */
        realmrun_game *g = calloc(1, sizeof(*g));
        realmrun_game_config cfg = base_cfg();
        cfg.seed = seed;
        CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);
        int ec = city_index_at(g, 2, 0);
        g->cities.cities[ec].defence = 0;

        int sidx = spawn_land_army(g, 1, 0, 0, 10, 8); /* strong attacker */
        spawn_land_army(g, 2, 2, 0, 2, 1);             /* lone defender on city */

        realmrun_ai_config ai = {2, NULL, NULL, NULL, NULL, NULL};
        realmrun_game_begin_turn(g);
        realmrun_ai_report rep;
        CHECK(realmrun_ai_take_turn(g, 1, &ai, &g->rng, &rep) == REALMRUN_OK);

        if (rep.attacks != 1) attacked_every = 0;
        CHECK(rep.blocked == 0); /* an attack is never also counted as blocked */
        if (g->cities.cities[ec].side == 1) {
            captured_once = 1;
            CHECK(rep.cities_captured == 1);
            const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, sidx);
            CHECK(s && s->x == 2 && s->y == 0); /* moved onto the captured city */
        }
        realmrun_game_free(g);
        free(g);
        realmrun_scenario_close(scn);
        cleanup_fixture(dir);
    }
    CHECK(attacked_every);
    CHECK(captured_once);
}

/* d1 (`Knight`, S-M6-02 §3 / §9 Target 1): holds back (`blocked`) when combat
 * strength is only 1:1 (below `REALMRUN_AI_D1_ATTACK_RATIO` = 2), whereas d1
 * WITH a >= 2:1 advantage attacks and can capture both neutral and enemy cities. */
static void test_ai_d1_still_blocked(void)
{
    char dir[1024];
    const city_spec cs[] = {
        {"Home", 0, 0, 10, "foot", 1},
        {"Enemy", 2, 0, 5, "foot", 2},
    };
    const int active[] = {1, 2};

    realmrun_scenario *scn = open_fixture(dir, 3, 1, 4, NULL, cs, 2, active, 2);
    if (scn) {
        /* 1) 1-vs-1 at d1: below 2:1 threshold -> blocked, no attack. */
        realmrun_game *g = calloc(1, sizeof(*g));
        realmrun_game_config cfg = base_cfg();
        CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);

        spawn_land_army(g, 1, 0, 0, 10, 1); /* 1:1 odds: d2 attacks, d1 holds back */
        spawn_land_army(g, 2, 2, 0, 2, 1);
        int ec = city_index_at(g, 2, 0);

        realmrun_ai_config ai = {1, NULL, NULL, NULL, NULL, NULL};
        realmrun_game_begin_turn(g);
        realmrun_ai_report rep;
        CHECK(realmrun_ai_take_turn(g, 1, &ai, &g->rng, &rep) == REALMRUN_OK);

        CHECK(rep.attacks == 0);
        CHECK(rep.blocked == 1);
        CHECK(rep.cities_captured == 0);
        CHECK(g->cities.cities[ec].side == 2);

        realmrun_game_free(g);
        free(g);

        /* 2) 8-vs-1 at d1: meets >= 2:1 threshold -> d1 targets enemy city and attacks. */
        g = calloc(1, sizeof(*g));
        cfg = base_cfg();
        CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);
        g->cities.cities[ec].defence = 0;
        spawn_land_army(g, 1, 0, 0, 10, 8);
        spawn_land_army(g, 2, 2, 0, 2, 1);

        realmrun_game_begin_turn(g);
        CHECK(realmrun_ai_take_turn(g, 1, &ai, &g->rng, &rep) == REALMRUN_OK);
        CHECK(rep.attacks == 1);
        CHECK(rep.blocked == 0);

        realmrun_game_free(g);
        free(g);
        realmrun_scenario_close(scn);
    }
    cleanup_fixture(dir);
}

/* d2 but too weak: a 1-unit attacker vs a 3-unit defender does NOT meet the
 * strength heuristic, so it reports `blocked` and never fights. */
static void test_ai_d2_too_weak_blocks(void)
{
    char dir[1024];
    const city_spec cs[] = {
        {"Home", 0, 0, 10, "foot", 1},
        {"Enemy", 2, 0, 5, "foot", 2},
    };
    const int active[] = {1, 2};

    realmrun_scenario *scn = open_fixture(dir, 3, 1, 4, NULL, cs, 2, active, 2);
    if (scn) {
        realmrun_game *g = calloc(1, sizeof(*g));
        realmrun_game_config cfg = base_cfg();
        CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);

        spawn_land_army(g, 1, 0, 0, 10, 1); /* weaker: 1 unit  */
        int def = spawn_land_army(g, 2, 2, 0, 2, 3); /* stronger: 3 units */
        int ec = city_index_at(g, 2, 0);

        realmrun_ai_config ai = {2, NULL, NULL, NULL, NULL, NULL};
        realmrun_game_begin_turn(g);
        realmrun_ai_report rep;
        CHECK(realmrun_ai_take_turn(g, 1, &ai, &g->rng, &rep) == REALMRUN_OK);

        CHECK(rep.attacks == 0);
        CHECK(rep.blocked == 1);
        CHECK(g->cities.cities[ec].side == 2);
        CHECK(realmrun_stack_at_const(&g->stacks, def)->count == 3); /* untouched */

        realmrun_game_free(g);
        free(g);
        realmrun_scenario_close(scn);
    }
    cleanup_fixture(dir);
}

/* Two same-seed AI-driven runs produce byte-identical save blobs. */
static void test_determinism(void)
{
    char dir[1024];
    const city_spec cs[] = {
        {"Aaa", 1, 1, 10, "foot",  1},
        {"Bbb", 6, 6, 20, "rider", 2},
        {"Nez", 3, 3, 5,  "foot",  REALMRUN_SIDE_NEUTRAL},
    };
    const int active[] = {1, 2};

    realmrun_scenario *scn = open_fixture(dir, 8, 8, 8, NULL, cs, 3, active, 2);
    if (scn) {
        size_t l1 = 0, l2 = 0;
        uint8_t *b1 = run_ai_game(scn, 10, 2, &l1);
        uint8_t *b2 = run_ai_game(scn, 10, 2, &l2);
        CHECK(l1 == l2 && memcmp(b1, b2, l1) == 0);
        /* Synthetic pre-T-M6-03d save, recorded before adding diplomacy;
         * regenerated for RRGS v11 (9 side slots).
         * Updated for city_defence / 100 in ai_effective_stack_strength.
         * Regenerate after a format OR gameplay change:
         * REALMRUN_DUMP_BASELINE=1 ./tests/test_ai */
        /* Regenerated after AI capture began checking the 2x2 city footprint
         * for defenders, matching city_defended in game.c.
         * Regenerated for RRGS v14 with spent_zero_cap and the dedicated legacy_vis plane.
         * Reflects the v14 2x2 city footprint production fix. When the anchor
         * (cx, cy) is occupied, produced stacks land on a free city footprint tile. */
static const uint8_t baseline[] = {
0x52, 0x52, 0x47, 0x53, 0x0e, 0x00, 0x09, 0x00, 0x05, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00,
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
0x86, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0xba,
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1c, 0x6c, 0xbc, 0x58, 0x2e, 0x82, 0x73, 0xc3, 0x60,
0xb0, 0x56, 0x93, 0x13, 0xeb, 0x21, 0x80, 0x7c, 0x94, 0x5a, 0x29, 0x97, 0xed, 0xa6, 0xca, 0xf8,
0x0b, 0x7e, 0x7b, 0x25, 0xbf, 0xb6, 0xf3, 0x08, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00,
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3f, 0x3f, 0x7f, 0x7f, 0x7f, 0x7e, 0x7c, 0x00, 0x1f,
0xff, 0xff, 0xff, 0xff, 0xfe, 0xfc, 0xf8, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1f, 0x3f, 0x7f, 0x7f, 0xff, 0xfe, 0xfc, 0xf0, 0x00,
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3f, 0x3f, 0x7f, 0x7f, 0x7f, 0x7e, 0x7c, 0x00, 0x1f,
0xff, 0xff, 0xff, 0xff, 0xfe, 0xfc, 0xf8, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1f, 0x3f, 0x7f, 0x7f, 0xff, 0xfe, 0xfc, 0xf0, 0x00,
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
0x03, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x02, 0x64, 0x0a, 0x00, 0x01, 0xff,
0xff, 0xff, 0xff, 0x00, 0x00, 0x00, 0x00, 0xff, 0xff, 0xff, 0xff, 0x00, 0x41, 0x61, 0x61, 0x00,
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x66, 0x6f, 0x6f,
0x74, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00,
0x00, 0x06, 0x00, 0x06, 0x00, 0x02, 0x64, 0x14, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00,
0x00, 0x00, 0xff, 0xff, 0xff, 0xff, 0x00, 0x42, 0x62, 0x62, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x72, 0x69, 0x64, 0x65, 0x72, 0x00, 0x00, 0x00,
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x03, 0x00, 0x03, 0x00,
0x02, 0x64, 0x05, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0xff, 0xff, 0xff,
0xff, 0x00, 0x4e, 0x65, 0x7a, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
0x00, 0x00, 0x00, 0x66, 0x6f, 0x6f, 0x74, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
0x00, 0x00, 0x00, 0x03, 0x00, 0x02, 0x00, 0x00, 0x00, 0x02, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00,
0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x06, 0x00, 0x06, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00,
0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02,
0x00, 0x00, 0x00, 0x04, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00,
0x00, 0x02, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
0x00, };
        /* Maintainer utility: dump the freshly generated blob as a C array
         * (see the baseline comment above). */
        if (getenv("REALMRUN_DUMP_BASELINE")) {
            printf("static const uint8_t baseline[] = {\n");
            for (size_t i = 0; i < l1; i++)
                printf(i % 16 == 15 ? "0x%02x,\n" : "0x%02x, ", b1[i]);
            printf("};\n");
        }
        CHECK(l1 == sizeof(baseline) && memcmp(b1, baseline, l1) == 0);
        free(b1);
        free(b2);
        realmrun_scenario_close(scn);
    }
    cleanup_fixture(dir);
}

/* T-M6-03d + S-M6-02 §9 Targets 1 & 5: all AI levels 1..3 respect diplomacy
 * during stack targeting and combat (WAR and neutral cities are targets,
 * PEACE/ALLIED cities and defenders are never targeted or attacked). Cities
 * and defenders deliberately have different owners to exercise both
 * independent gates. */
static void test_diplo_policy(void)
{
    const city_spec cs[] = {
        {"Home", 0, 0, 0, NULL, 1},
        {"Peace", 2, 0, 0, NULL, 2},
        {"War", 0, 3, 0, NULL, 3},
        {"Neutral", 4, 4, 0, NULL, REALMRUN_SIDE_NEUTRAL},
    };
    const int active[] = {1, 2, 3};
    char dir[1024];
    realmrun_scenario *scn = open_fixture(dir, 5, 5, 8, NULL, cs, 4, active, 3);
    if (scn) {
        for (int d = 1; d <= 3; d++) {
            for (int allied = 0; allied <= 1; allied++) {
                for (int neutral_city = 0; neutral_city <= 1; neutral_city++) {
                    for (int defender = 2; defender <= 3; defender++) {
                        uint8_t *previous = NULL;
                        uint8_t *previous_fog = NULL, *previous_own_fog = NULL;
                        uint8_t *previous_spell_vis = NULL;
                        uint8_t *previous_legacy_vis = NULL;
                        size_t previous_fog_len = 0;
                        size_t previous_spell_vis_len = 0;
                        size_t previous_len = 0;
                        struct {
                            int turn, current, side_count, city_count;
                            int conquest_seq;
                            int has_legacy_vis;
                            realmrun_side_state sides[REALMRUN_GAME_MAX_SIDES];
                            realmrun_city cities[REALMRUN_CITY_POOL];
                            struct {
                                int used, side, count;
                                uint8_t spent_zero_cap;
                                uint16_t x, y, move_points;
                                uint32_t ench_mask;
                                int move_type, summoned;
                                struct {
                                    uint16_t move_points, move_max;
                                    uint8_t kind, hits_bonus, blessed, medal_rank;
                                    int8_t strength_delta, hits_delta;
                                    int move_type;
                                } units[REALMRUN_STACK_MAX_UNITS];
                            } stacks[REALMRUN_STACK_POOL];
                            uint8_t ally_matrix[REALMRUN_GAME_MAX_SIDES * REALMRUN_GAME_MAX_SIDES];
                            realmrun_ai_report rep;
                            uint64_t rng_words[REALMRUN_RNG_STATE_WORDS];
                            uint8_t diplo_blob[4096];
                            size_t diplo_len;
                        } snap, prev_snap = {0}; int have_prev_snap = 0;
                        realmrun_ai_report prev_rep = {0}; int have_prev_rep = 0;
                        for (int repeat = 0; repeat < 2; repeat++) {
                            realmrun_game *g = calloc(1, sizeof(*g));
                            CHECK(g != NULL);
                            realmrun_game_config gc = base_cfg();
                            realmrun_err ie = g ? realmrun_game_init(g, scn, &gc) : REALMRUN_E_NOMEM;
                            CHECK(ie == REALMRUN_OK);
                            if (ie == REALMRUN_OK) {
                                if (neutral_city) {
                                    int c03 = city_index_at(g, 0, 3);
                                    CHECK(c03 >= 0);
                                    if (c03 >= 0)
                                        g->cities.cities[c03].side = REALMRUN_SIDE_NEUTRAL;
                                }
                                realmrun_diplo_state diplo;
                                realmrun_diplo_init(&diplo, g->side_count);
                                realmrun_diplo_declare_war(&diplo, 1, 3);
                                if (allied) realmrun_diplo_ally(&diplo, 1, 2);
                                uint8_t diplo_before[4096];
                                size_t diplo_before_len = 0;
                                CHECK(realmrun_diplo_save(&diplo, diplo_before, sizeof(diplo_before),
                                                         &diplo_before_len) == REALMRUN_OK);
                                int attacker = spawn_land_army(g, 1, 0, 0, 10, 8);
                                int def_idx = spawn_land_army(g, defender, 0, 3, 2, 1);
                                realmrun_ai_config ai = {d, NULL, NULL, &diplo, NULL, NULL};
                                realmrun_move_cost_table costs;
                                realmrun_move_cost_table_neutral(&costs);
                                size_t need = realmrun_path_scratch_bytes(25,
                                    realmrun_move_cost_table_max_step(&costs, REALMRUN_MOVE_LAND));
                                void *scratch_buf = malloc(need);
                                CHECK(scratch_buf != NULL);
                                realmrun_path_scratch scratch = {scratch_buf, need};
                                if (repeat && scratch_buf) ai.path_scratch = &scratch;
                                realmrun_game_begin_turn(g);
                                realmrun_ai_report rep = {0};
                                realmrun_err te = realmrun_ai_take_turn(g, 1, &ai, &g->rng, &rep);
                                CHECK(te == REALMRUN_OK);
                                if (te == REALMRUN_OK) {
                                    if (repeat == 0) {
                                        prev_rep = rep;
                                        have_prev_rep = 1;
                                    } else if (repeat == 1) {
                                        CHECK(have_prev_rep);
                                        if (have_prev_rep) {
                                            CHECK(rep.production_selected == prev_rep.production_selected);
                                            CHECK(rep.stacks_moved == prev_rep.stacks_moved);
                                            CHECK(rep.cities_captured == prev_rep.cities_captured);
                                            CHECK(rep.blocked == prev_rep.blocked);
                                            CHECK(rep.attacks == prev_rep.attacks);
                                        }
                                    }
                                uint8_t diplo_after[4096];
                                size_t diplo_after_len = 0;
                                CHECK(realmrun_diplo_save(&diplo, diplo_after, sizeof(diplo_after),
                                                         &diplo_after_len) == REALMRUN_OK);
                                CHECK(diplo_before_len <= sizeof(diplo_before) &&
                                      diplo_after_len == diplo_before_len &&
                                      memcmp(diplo_after, diplo_before, diplo_after_len) == 0);
                                int c20 = city_index_at(g, 2, 0);
                                CHECK(c20 >= 0 && g->cities.cities[c20].side == 2);
                                CHECK(rep.attacks == (defender == 3));
                                if (defender == 2) {
                                    const realmrun_stack *a = realmrun_stack_at_const(&g->stacks, attacker);
                                    CHECK(a && a->x == 0 && a->y == 2);
                                    CHECK(rep.blocked == 1);
                                }
                                size_t len = realmrun_game_save_size(g), written = 0;
                                uint8_t *blob = malloc(len);
                                CHECK(blob != NULL);
                                realmrun_err se = (neutral_city || defender == 3) && blob != NULL
                                    ? realmrun_game_save(g, blob, len, &written) : REALMRUN_E_NOMEM;
                                if (neutral_city || defender == 3) {
                                    CHECK(se == REALMRUN_OK);
                                    if (se == REALMRUN_OK) {
                                        CHECK(written == len);
                                        if (repeat == 1)
                                            CHECK(written == len && written <= len && previous != NULL &&
                                                  written == previous_len && memcmp(blob, previous, written) == 0);
                                    } else {
                                        free(blob);
                                        blob = NULL;
                                        written = 0;
                                    }
                                }
                                /* Intentional synthetic fixture: peace-side 2 stands on war-side 3's city, which RRGS v14 (src/core/game.c) rejects at save; verify that rejection AND full in-memory state determinism across repeats (all serializable combinations verify byte-identical save blobs below). */
                                if (!neutral_city && defender == 2) {
                                    int c03 = city_index_at(g, 0, 3);
                                    CHECK(c03 >= 0 && g->cities.cities[c03].side == 3);
                                    size_t fog_len = (size_t)g->side_count * 2u * g->fog.stride;
                                    size_t spell_vis_len = (size_t)g->side_count * g->fog.stride;
                                    if (repeat == 0) {
                                        previous_fog_len = fog_len;
                                        previous_spell_vis_len = spell_vis_len;
                                        previous_fog = malloc(fog_len);
                                        previous_own_fog = malloc(fog_len);
                                        previous_spell_vis = malloc(spell_vis_len);
                                        CHECK(previous_fog != NULL && previous_own_fog != NULL && previous_spell_vis != NULL);
                                        if (previous_fog) memcpy(previous_fog, g->fog.bits, fog_len);
                                        if (previous_own_fog) memcpy(previous_own_fog, g->fog.own_bits, fog_len);
                                        if (previous_spell_vis) memcpy(previous_spell_vis, g->spell_vis, spell_vis_len);
                                        if (g->legacy_vis) {
                                            previous_legacy_vis = malloc(spell_vis_len);
                                            CHECK(previous_legacy_vis != NULL);
                                            if (previous_legacy_vis)
                                                memcpy(previous_legacy_vis, g->legacy_vis, spell_vis_len);
                                        }
                                    } else {
                                        CHECK(fog_len == previous_fog_len);
                                        CHECK(spell_vis_len == previous_spell_vis_len);
                                        if (fog_len == previous_fog_len && previous_fog) {
                                            CHECK(memcmp(g->fog.bits, previous_fog, fog_len) == 0);
                                        }
                                        if (fog_len == previous_fog_len && previous_own_fog) {
                                            CHECK(memcmp(g->fog.own_bits, previous_own_fog, fog_len) == 0);
                                        }
                                        if (spell_vis_len == previous_spell_vis_len && previous_spell_vis) {
                                            CHECK(memcmp(g->spell_vis, previous_spell_vis, spell_vis_len) == 0);
                                        }
                                        if (spell_vis_len == previous_spell_vis_len && g->legacy_vis && previous_legacy_vis)
                                            CHECK(memcmp(g->legacy_vis, previous_legacy_vis, spell_vis_len) == 0);
                                    }
                                    memset(&snap, 0, sizeof(snap));
                                    CHECK(realmrun_diplo_save_size(&diplo) <= sizeof(snap.diplo_blob));
                                    CHECK(realmrun_diplo_save(&diplo, snap.diplo_blob,
                                                             sizeof(snap.diplo_blob), &snap.diplo_len) == REALMRUN_OK);
                                    snap.turn = g->turn;
                                    snap.current = g->current;
                                    snap.side_count = g->side_count;
                                    snap.conquest_seq = g->conquest_seq;
                                    snap.has_legacy_vis = g->legacy_vis != NULL;
                                    CHECK(g->side_count <= REALMRUN_GAME_MAX_SIDES);
                                    if (g->side_count <= REALMRUN_GAME_MAX_SIDES) {
                                        memcpy(snap.ally_matrix, g->fog.ally_matrix,
                                               (size_t)g->side_count * (size_t)g->side_count);
                                        for (int i = 0; i < g->side_count; i++)
                                            snap.sides[i] = g->sides[i];
                                    }
                                    snap.city_count = g->cities.count;
                                    CHECK(g->cities.count <= REALMRUN_CITY_POOL);
                                    if (g->cities.count <= REALMRUN_CITY_POOL) {
                                        for (int i = 0; i < g->cities.count; i++)
                                            snap.cities[i] = g->cities.cities[i];
                                    }
                                    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
                                        const realmrun_stack *s = &g->stacks.stacks[i];
                                        snap.stacks[i].used = s->used;
                                        snap.stacks[i].spent_zero_cap = s->spent_zero_cap;
                                        if (!s->used) continue;
                                        snap.stacks[i].side = s->side;
                                        snap.stacks[i].x = s->x;
                                        snap.stacks[i].y = s->y;
                                        snap.stacks[i].count = s->count;
                                        CHECK(s->count <= REALMRUN_STACK_MAX_UNITS);
                                        if (s->count > REALMRUN_STACK_MAX_UNITS) continue;
                                        snap.stacks[i].move_points = realmrun_stack_move_points(s);
                                        snap.stacks[i].ench_mask = s->ench_mask;
                                        snap.stacks[i].move_type = s->move_type;
                                        snap.stacks[i].summoned = s->summoned;
                                        for (int u = 0; u < s->count; u++) {
                                            snap.stacks[i].units[u].move_points = s->units[u].move_points;
                                            snap.stacks[i].units[u].move_max = s->units[u].move_max;
                                            snap.stacks[i].units[u].kind = s->units[u].kind;
                                            snap.stacks[i].units[u].hits_bonus = s->units[u].hits_bonus;
                                            snap.stacks[i].units[u].blessed = s->units[u].blessed;
                                            snap.stacks[i].units[u].medal_rank = s->units[u].medal_rank;
                                            snap.stacks[i].units[u].strength_delta = s->units[u].strength_delta;
                                            snap.stacks[i].units[u].hits_delta = s->units[u].hits_delta;
                                            snap.stacks[i].units[u].move_type = s->unit_move_types[u];
                                        }
                                    }
                                    snap.rep = rep;
                                    realmrun_rng_save(&g->rng, snap.rng_words);
                                    se = blob != NULL
                                        ? realmrun_game_save(g, blob, len, &written) : REALMRUN_E_NOMEM;
                                    CHECK(se == REALMRUN_E_INVALID);
                                    if (repeat == 1) { CHECK(have_prev_snap); if (have_prev_snap) {
                                        CHECK(snap.turn == prev_snap.turn);
                                        CHECK(snap.current == prev_snap.current);
                                        CHECK(snap.side_count <= REALMRUN_GAME_MAX_SIDES &&
                                              snap.side_count == prev_snap.side_count);
                                        CHECK(snap.conquest_seq == prev_snap.conquest_seq);
                                        CHECK(snap.has_legacy_vis == prev_snap.has_legacy_vis);
                                        CHECK(snap.diplo_len <= sizeof(snap.diplo_blob) && snap.diplo_len == prev_snap.diplo_len);
                                        if (snap.diplo_len <= sizeof(snap.diplo_blob) && snap.diplo_len == prev_snap.diplo_len)
                                            CHECK(memcmp(snap.diplo_blob, prev_snap.diplo_blob, snap.diplo_len) == 0);
                                        if (snap.side_count <= REALMRUN_GAME_MAX_SIDES &&
                                            snap.side_count == prev_snap.side_count) {
                                            CHECK(memcmp(snap.ally_matrix, prev_snap.ally_matrix,
                                                         (size_t)snap.side_count * (size_t)snap.side_count) == 0);
                                            for (int i = 0; i < snap.side_count; i++) {
                                                CHECK(snap.sides[i].active == prev_snap.sides[i].active);
                                                CHECK(snap.sides[i].treasury == prev_snap.sides[i].treasury);
                                                CHECK(snap.sides[i].mana == prev_snap.sides[i].mana);
                                                CHECK(snap.sides[i].unit_bonus.strength == prev_snap.sides[i].unit_bonus.strength);
                                                CHECK(snap.sides[i].unit_bonus.hits == prev_snap.sides[i].unit_bonus.hits);
                                                CHECK(snap.sides[i].unit_bonus.view == prev_snap.sides[i].unit_bonus.view);
                                                CHECK(snap.sides[i].unit_bonus.move == prev_snap.sides[i].unit_bonus.move);
                                                CHECK(snap.sides[i].unit_bonus.production == prev_snap.sides[i].unit_bonus.production);
                                                CHECK(snap.sides[i].applied_move_bonus == prev_snap.sides[i].applied_move_bonus);
                                            }
                                        }
                                        CHECK(snap.city_count <= REALMRUN_CITY_POOL &&
                                              snap.city_count == prev_snap.city_count);
                                        if (snap.city_count <= REALMRUN_CITY_POOL &&
                                            snap.city_count == prev_snap.city_count) {
                                            for (int i = 0; i < snap.city_count; i++) {
                                                CHECK(snap.cities[i].side == prev_snap.cities[i].side);
                                                CHECK(snap.cities[i].x == prev_snap.cities[i].x);
                                                CHECK(snap.cities[i].y == prev_snap.cities[i].y);
                                                CHECK(snap.cities[i].level == prev_snap.cities[i].level);
                                                CHECK(snap.cities[i].income == prev_snap.cities[i].income);
                                                CHECK(snap.cities[i].style == prev_snap.cities[i].style);
                                                CHECK(snap.cities[i].prod_count <= (int)(sizeof(snap.cities[i].prod) / sizeof(snap.cities[i].prod[0])) &&
                                                      snap.cities[i].prod_count == prev_snap.cities[i].prod_count);
                                                CHECK(memchr(snap.cities[i].name, '\0', sizeof(snap.cities[i].name)) != NULL && memchr(prev_snap.cities[i].name, '\0', sizeof(prev_snap.cities[i].name)) != NULL && strncmp(snap.cities[i].name, prev_snap.cities[i].name, sizeof(snap.cities[i].name)) == 0);
                                                if (snap.cities[i].prod_count <= (int)(sizeof(snap.cities[i].prod) / sizeof(snap.cities[i].prod[0])) &&
                                                    snap.cities[i].prod_count == prev_snap.cities[i].prod_count) {
                                                    for (int p = 0; p < snap.cities[i].prod_count; p++)
                                                        CHECK(memchr(snap.cities[i].prod[p], '\0', sizeof(snap.cities[i].prod[p])) != NULL && memchr(prev_snap.cities[i].prod[p], '\0', sizeof(prev_snap.cities[i].prod[p])) != NULL && strncmp(snap.cities[i].prod[p], prev_snap.cities[i].prod[p], sizeof(snap.cities[i].prod[p])) == 0);
                                                }
                                                CHECK(snap.cities[i].razed == prev_snap.cities[i].razed);
                                                CHECK(snap.cities[i].defence == prev_snap.cities[i].defence);
                                                CHECK(snap.cities[i].selected == prev_snap.cities[i].selected);
                                                CHECK(snap.cities[i].vector_to == prev_snap.cities[i].vector_to);
                                                CHECK(snap.cities[i].turns_left == prev_snap.cities[i].turns_left);
                                            }
                                        }
                                        for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
                                            CHECK(snap.stacks[i].used == prev_snap.stacks[i].used);
                                            CHECK(snap.stacks[i].spent_zero_cap == prev_snap.stacks[i].spent_zero_cap);
                                            if (!snap.stacks[i].used) continue;
                                            CHECK(snap.stacks[i].side == prev_snap.stacks[i].side);
                                            CHECK(snap.stacks[i].x == prev_snap.stacks[i].x);
                                            CHECK(snap.stacks[i].y == prev_snap.stacks[i].y);
                                            CHECK(snap.stacks[i].count <= REALMRUN_STACK_MAX_UNITS &&
                                                  snap.stacks[i].count == prev_snap.stacks[i].count);
                                            CHECK(snap.stacks[i].move_points == prev_snap.stacks[i].move_points);
                                            CHECK(snap.stacks[i].ench_mask == prev_snap.stacks[i].ench_mask);
                                            CHECK(snap.stacks[i].move_type == prev_snap.stacks[i].move_type);
                                            CHECK(snap.stacks[i].summoned == prev_snap.stacks[i].summoned);
                                            if (snap.stacks[i].count <= REALMRUN_STACK_MAX_UNITS &&
                                                snap.stacks[i].count == prev_snap.stacks[i].count) {
                                                for (int u = 0; u < snap.stacks[i].count; u++) {
                                                    CHECK(snap.stacks[i].units[u].move_points == prev_snap.stacks[i].units[u].move_points);
                                                    CHECK(snap.stacks[i].units[u].move_max == prev_snap.stacks[i].units[u].move_max);
                                                    CHECK(snap.stacks[i].units[u].kind == prev_snap.stacks[i].units[u].kind);
                                                    CHECK(snap.stacks[i].units[u].hits_bonus == prev_snap.stacks[i].units[u].hits_bonus);
                                                    CHECK(snap.stacks[i].units[u].blessed == prev_snap.stacks[i].units[u].blessed);
                                                    CHECK(snap.stacks[i].units[u].medal_rank == prev_snap.stacks[i].units[u].medal_rank);
                                                    CHECK(snap.stacks[i].units[u].strength_delta == prev_snap.stacks[i].units[u].strength_delta);
                                                    CHECK(snap.stacks[i].units[u].hits_delta == prev_snap.stacks[i].units[u].hits_delta);
                                                    CHECK(snap.stacks[i].units[u].move_type == prev_snap.stacks[i].units[u].move_type);
                                                }
                                            }
                                        }
                                        CHECK(snap.rep.production_selected == prev_snap.rep.production_selected);
                                        CHECK(snap.rep.stacks_moved == prev_snap.rep.stacks_moved);
                                        CHECK(snap.rep.attacks == prev_snap.rep.attacks);
                                        CHECK(snap.rep.blocked == prev_snap.rep.blocked);
                                        CHECK(snap.rep.cities_captured == prev_snap.rep.cities_captured);
                                        for (int i = 0; i < REALMRUN_RNG_STATE_WORDS; i++)
                                            CHECK(snap.rng_words[i] == prev_snap.rng_words[i]);
                                    }
                                    } else { prev_snap = snap; have_prev_snap = 1; }
                                    free(blob);
                                    blob = NULL;
                                    const realmrun_stack *ds = realmrun_stack_at_const(&g->stacks, def_idx);
                                    int def_ok = (ds && ds->side == 2 && ds->x == 0 && ds->y == 3 && ds->count == 1 && realmrun_stack_move_points(ds) == 2u);
                                    CHECK(def_ok);
                                    CHECK(c03 >= 0 && g->cities.cities[c03].side == 3);
                                    se = REALMRUN_E_INVALID;
                                    written = 0;
                                    if (def_ok) {
                                        realmrun_stack_free(&g->stacks, def_idx);
                                        size_t len2 = realmrun_game_save_size(g), written2 = 0;
                                        uint8_t *blob2 = malloc(len2);
                                        CHECK(blob2 != NULL);
                                        realmrun_err se2 = blob2 ? realmrun_game_save(g, blob2, len2, &written2) : REALMRUN_E_NOMEM;
                                        se = se2;
                                        len = len2;
                                        CHECK(se2 == REALMRUN_OK);
                                        if (se2 == REALMRUN_OK) {
                                            CHECK(written2 == len2);
                                            if (repeat == 1)
                                                CHECK(written2 == len2 && written2 <= len2 && previous != NULL &&
                                                      written2 == previous_len && memcmp(blob2, previous, written2) == 0);
                                            blob = blob2;
                                            written = written2;
                                        } else {
                                            free(blob2);
                                            written = 0;
                                        }
                                    }
                                }
                                free(previous);
                                previous = NULL;
                                previous_len = 0;
                                if (se == REALMRUN_OK && written == len) {
                                    previous = blob;
                                    previous_len = written;
                                } else {
                                    free(blob);
                                }
                                }
                                free(scratch_buf);
                            }
                            if (g) realmrun_game_free(g);
                            free(g);
                        }
                        free(previous);
                        free(previous_fog);
                        free(previous_own_fog);
                        free(previous_spell_vis);
                        free(previous_legacy_vis);
                    }
                }
            }
        }
        realmrun_scenario_close(scn);
    }
    cleanup_fixture(dir);
}

/* T-M6-03e / S-M6-02 §9 Target 4 realmrun_ai_peace_policy: ire-driven
 * offer/accept/decline. A NULL game isolates the ire threshold from the
 * "clearly losing" metric (always false with NULL g). */
static void test_peace_policy_ire(void)
{
    realmrun_diplo_state st;

    /* at peace: never touched, regardless of ire. */
    realmrun_diplo_init(&st, 3);
    st.disp[1][2] = 0;
    realmrun_ai_peace_policy(NULL, 1, &st);
    CHECK(realmrun_diplo_peace_offer_pending(&st, 1, 2) == 0);

    /* at war, low ire (band <= REALMRUN_AI_PEACE_IRE_BAND_MAX) -> offers peace,
     * still at war (offering alone never changes the relation). */
    realmrun_diplo_init(&st, 3);
    realmrun_diplo_declare_war(&st, 1, 2);
    st.disp[1][2] = 9; /* band 1 */
    realmrun_ai_peace_policy(NULL, 1, &st);
    CHECK(realmrun_diplo_peace_offer_pending(&st, 1, 2) == 1);
    CHECK(realmrun_diplo_relation_of(&st, 1, 2) == REALMRUN_DIPLO_WAR);

    /* at war, high ire, NULL game (never "clearly losing") -> no offer. */
    realmrun_diplo_init(&st, 3);
    realmrun_diplo_declare_war(&st, 1, 2);
    st.disp[1][2] = 50; /* band 6 */
    realmrun_ai_peace_policy(NULL, 1, &st);
    CHECK(realmrun_diplo_peace_offer_pending(&st, 1, 2) == 0);

    /* receiving a pending offer: low ire toward the offerer -> accepts (peace,
     * both directions of the offer cleared). */
    realmrun_diplo_init(&st, 3);
    realmrun_diplo_declare_war(&st, 1, 2);
    realmrun_diplo_offer_peace(&st, 2, 1);
    st.disp[1][2] = 5; /* band 1 */
    realmrun_ai_peace_policy(NULL, 1, &st);
    CHECK(realmrun_diplo_relation_of(&st, 1, 2) == REALMRUN_DIPLO_PEACE);
    CHECK(realmrun_diplo_peace_offer_pending(&st, 2, 1) == 0);
    CHECK(realmrun_diplo_peace_offer_pending(&st, 1, 2) == 0);

    /* receiving a pending offer: high ire -> leaves it pending (never
     * auto-accepts), and does not counter-offer either. */
    realmrun_diplo_init(&st, 3);
    realmrun_diplo_declare_war(&st, 1, 2);
    realmrun_diplo_offer_peace(&st, 2, 1);
    st.disp[1][2] = 80; /* band 7 */
    realmrun_ai_peace_policy(NULL, 1, &st);
    CHECK(realmrun_diplo_relation_of(&st, 1, 2) == REALMRUN_DIPLO_WAR);
    CHECK(realmrun_diplo_peace_offer_pending(&st, 2, 1) == 1);
    CHECK(realmrun_diplo_peace_offer_pending(&st, 1, 2) == 0);

    /* only WAR pairs are touched; a PEACE pair is left alone even at the same
     * (low) cached ire. */
    realmrun_diplo_init(&st, 4);
    realmrun_diplo_declare_war(&st, 1, 2);
    st.disp[1][2] = 0;
    st.disp[1][3] = 0; /* 1-3 stays PEACE */
    realmrun_ai_peace_policy(NULL, 1, &st);
    CHECK(realmrun_diplo_peace_offer_pending(&st, 1, 2) == 1);
    CHECK(realmrun_diplo_peace_offer_pending(&st, 1, 3) == 0);

    /* NULL / out-of-range safety: no mutation, no crash. */
    realmrun_diplo_init(&st, 3);
    realmrun_diplo_declare_war(&st, 1, 2);
    realmrun_diplo_state before = st;
    realmrun_ai_peace_policy(NULL, REALMRUN_SIDE_NEUTRAL, &st);
    realmrun_ai_peace_policy(NULL, 99, &st);
    realmrun_ai_peace_policy(NULL, -1, &st);
    CHECK(memcmp(&before, &st, sizeof(st)) == 0);
    realmrun_ai_peace_policy(NULL, 1, NULL);
    realmrun_ai_peace_policy(NULL, 1, NULL); /* repeat: still no crash */
}

/* T-M6-03e / S-M6-02 §9 Target 4: the "clearly losing" trigger
 * (REALMRUN_AI_LOSING_RATIO), isolated from ire by pinning the cached
 * disposition high. */
/* W3CP F-03 (diplomacy-mod, BACKLOG 12-wire3a audit item 6): the AI peace and
 * alliance policy consults the perm_bias eligibility of the F-03 coloured
 * Diplomatic Report: peace needs perm_bias[m][side] <= 0, alliance < 0;
 * vanilla (no codepatch) is unchanged at any bias. */
static void test_peace_policy_f03_perm_bias(void)
{
    realmrun_codepatch on;
    realmrun_codepatch_defaults(&on);

    const city_spec cs[] = {
        {"Home", 0, 0, 0, NULL, 1},
        {"A",    2, 0, 0, NULL, 2},
        {"B",    0, 2, 0, NULL, 2},
    };
    const int active[] = {1, 2};
    char dir[1024];
    realmrun_scenario *scn = open_fixture(dir, 3, 3, 4, NULL, cs, 3, active, 2);
    CHECK(scn != NULL);
    if (!scn) return;

    /* WAR pair at lowest ire: F-03 gates the peace offer on perm_bias[1][2]:
     * 0 (blue) and -1 (green) still offer peace, +1 offers nothing. */
    static const int pb[3] = {0, -1, 1};
    for (int i = 0; i < 3; i++) {
        realmrun_game *g = calloc(1, sizeof(*g));
        realmrun_game_config gc = base_cfg();
        gc.codepatch = &on;
        CHECK(realmrun_game_init(g, scn, &gc) == REALMRUN_OK);
        realmrun_diplo_state st;
        realmrun_diplo_init(&st, g->side_count);
        realmrun_diplo_declare_war(&st, 1, 2);
        st.disp[1][2] = 0; /* lowest ire: vanilla offers peace here */
        realmrun_diplo_set_bias(&st, 1, 2, pb[i]);
        realmrun_ai_peace_policy(g, 1, &st);
        CHECK(realmrun_diplo_peace_offer_pending(&st, 1, 2) == (pb[i] > 0 ? 0 : 1));
        realmrun_game_free(g);
        free(g);
    }

    /* Vanilla game (NULL codepatch): a +1 bias does NOT block the offer. */
    {
        realmrun_game *g = calloc(1, sizeof(*g));
        realmrun_game_config gc = base_cfg();
        CHECK(realmrun_game_init(g, scn, &gc) == REALMRUN_OK);
        realmrun_diplo_state st;
        realmrun_diplo_init(&st, g->side_count);
        realmrun_diplo_declare_war(&st, 1, 2);
        st.disp[1][2] = 0;
        realmrun_diplo_set_bias(&st, 1, 2, 1);
        realmrun_ai_peace_policy(g, 1, &st);
        CHECK(realmrun_diplo_peace_offer_pending(&st, 1, 2) == 1);
        realmrun_game_free(g);
        free(g);
    }

    /* PEACE pair at ire 0 with a shared war enemy: the alliance offer needs
     * perm_bias[1][2] < 0 (green); 0 (blue, peace-eligible) stays peace-only. */
    for (int i = 0; i < 2; i++) {
        realmrun_game *g = calloc(1, sizeof(*g));
        realmrun_game_config gc = base_cfg();
        gc.codepatch = &on;
        CHECK(realmrun_game_init(g, scn, &gc) == REALMRUN_OK);
        realmrun_diplo_state st;
        realmrun_diplo_init(&st, g->side_count);
        realmrun_diplo_declare_war(&st, 1, 3);
        realmrun_diplo_declare_war(&st, 2, 3);
        st.disp[1][2] = 0; /* ire 0: the alliance ire gate is open */
        st.disp[1][3] = 90; /* keep the shared war alive through Pass 1 */
        realmrun_diplo_set_bias(&st, 1, 2, i == 0 ? 0 : -1);
        realmrun_ai_peace_policy(g, 1, &st);
        CHECK(realmrun_diplo_offer_pending(&st, 1, 2) == (i == 0 ? 0 : 1));
        realmrun_game_free(g);
        free(g);
    }

    /* Reverse bias allows peace. A bribe then makes side 1 alliance-eligible. */
    {
        realmrun_game *g = calloc(1, sizeof(*g));
        realmrun_game_config gc = base_cfg();
        gc.codepatch = &on;
        CHECK(realmrun_game_init(g, scn, &gc) == REALMRUN_OK);
        realmrun_diplo_state st;
        realmrun_diplo_init(&st, g->side_count);
        realmrun_diplo_declare_war(&st, 1, 2);
        st.disp[1][2] = 0;
        realmrun_diplo_set_bias(&st, 2, 1, 1);
        CHECK(realmrun_diplo_perm_bias(&st, 1, 2) == 0);
        realmrun_ai_peace_policy(g, 1, &st);
        CHECK(realmrun_diplo_peace_offer_pending(&st, 1, 2) == 1);

        realmrun_diplo_accept_peace(&st, 2, 1);
        realmrun_diplo_declare_war(&st, 1, 3);
        realmrun_diplo_declare_war(&st, 2, 3);
        g->sides[2].treasury = 1000;
        CHECK(realmrun_diplo_bribe_apply(&st, g, &on, 2, 1, 1000) ==
              REALMRUN_DIPLO_BRIBE_OK);
        CHECK(st.bias[1][2] < 0);
        CHECK(realmrun_diplo_perm_bias(&st, 1, 2) < 0);
        realmrun_ai_peace_policy(g, 1, &st);
        CHECK(realmrun_diplo_offer_pending(&st, 1, 2) == 1);
        realmrun_game_free(g);
        free(g);
    }

    realmrun_scenario_close(scn);
    cleanup_fixture(dir);
}

static void test_peace_policy_losing(void)
{
    const city_spec cs[] = {
        {"Home", 0, 0, 0, NULL, 1},
        {"A",    2, 0, 0, NULL, 2},
        {"B",    0, 2, 0, NULL, 2},
        {"C",    2, 2, 0, NULL, 2},
    };
    const int active[] = {1, 2};
    char dir[1024];
    realmrun_scenario *scn = open_fixture(dir, 3, 3, 4, NULL, cs, 4, active, 2);
    CHECK(scn != NULL);
    if (!scn) return;

    /* side 1: 1 city + 1 unit = strength 2; side 2: 3 cities + 1 unit = 4.
     * 4 >= 2 * REALMRUN_AI_LOSING_RATIO(2) -> clearly losing -> offers peace
     * despite the pinned-high ire. */
    realmrun_game *g = calloc(1, sizeof(*g));
    realmrun_game_config gc = base_cfg();
    CHECK(realmrun_game_init(g, scn, &gc) == REALMRUN_OK);
    spawn_land_army(g, 1, 0, 0, 2, 1);
    spawn_land_army(g, 2, 2, 0, 2, 1);
    realmrun_diplo_state st;
    realmrun_diplo_init(&st, g->side_count);
    realmrun_diplo_declare_war(&st, 1, 2);
    st.disp[1][2] = 50;
    realmrun_ai_peace_policy(g, 1, &st);
    CHECK(realmrun_diplo_peace_offer_pending(&st, 1, 2) == 1);
    realmrun_game_free(g);
    free(g);

    /* Side 2 one city lighter (3 strength): no longer AT LEAST double side 1's
     * 2 -> not "clearly losing" -> no offer. */
    g = calloc(1, sizeof(*g));
    gc = base_cfg();
    CHECK(realmrun_game_init(g, scn, &gc) == REALMRUN_OK);
    g->cities.cities[city_index_at(g, 2, 2)].side = REALMRUN_SIDE_NEUTRAL;
    spawn_land_army(g, 1, 0, 0, 2, 1);
    spawn_land_army(g, 2, 2, 0, 2, 1);
    realmrun_diplo_init(&st, g->side_count);
    realmrun_diplo_declare_war(&st, 1, 2);
    st.disp[1][2] = 50;
    realmrun_ai_peace_policy(g, 1, &st);
    CHECK(realmrun_diplo_peace_offer_pending(&st, 1, 2) == 0);
    realmrun_game_free(g);
    free(g);

    realmrun_scenario_close(scn);
    cleanup_fixture(dir);
}

/* S-M6-02 §6 / §9 Target 3 (High; supersedes T-M6-03f ire < 5 band gate):
 * accept a pending alliance offer from a PEACE side ONLY when own ire == 0
 * (`REALMRUN_AI_ALLY_IRE_MAX = 0`); offer alliance to a PEACE side ONLY when
 * own ire == 0 AND both share a WAR enemy. Any non-zero ire (including 1..4
 * inside vanilla UI band 0) is rejected. */
static void test_diplo_policy_alliance(void)
{
    realmrun_diplo_state st;

    /* 1) Pending alliance offer from PEACE side 2: accepted when ire == 0
     *    across all AI levels 1..3. */
    for (int d = 1; d <= 3; d++) {
        realmrun_diplo_init(&st, 4);
        realmrun_diplo_offer_alliance(&st, 2, 1);
        st.disp[1][2] = 0; /* exact ire == 0 required */
        realmrun_ai_diplo_policy(NULL, 1, d, &st);
        CHECK(realmrun_diplo_relation_of(&st, 1, 2) == REALMRUN_DIPLO_ALLIED);
        CHECK(realmrun_diplo_offer_pending(&st, 2, 1) == 0);
        CHECK(realmrun_diplo_offer_pending(&st, 1, 2) == 0);
    }

    /* 2) Pending alliance offer from PEACE side 2: NOT accepted for any
     *    non-zero ire, including ire 1..4 inside vanilla UI band 0 ("Trust")
     *    as well as ire 5 (band 1). Offer stays pending, relation stays PEACE. */
    const uint8_t nonzero_ires[] = {1, 2, 4, 5};
    for (size_t k = 0; k < sizeof(nonzero_ires) / sizeof(nonzero_ires[0]); k++) {
        realmrun_diplo_init(&st, 4);
        realmrun_diplo_offer_alliance(&st, 2, 1);
        st.disp[1][2] = nonzero_ires[k];
        realmrun_ai_diplo_policy(NULL, 1, 2, &st);
        CHECK(realmrun_diplo_relation_of(&st, 1, 2) == REALMRUN_DIPLO_PEACE);
        CHECK(realmrun_diplo_offer_pending(&st, 2, 1) == 1);
        CHECK(realmrun_diplo_offer_pending(&st, 1, 2) == 0);
    }

    /* 3) Offer alliance: PEACE side 2 with ire == 0 AND a shared WAR enemy
     *    (side 3 at WAR with both 1 and 2) -> offers alliance across d = 1..3. */
    for (int d = 1; d <= 3; d++) {
        realmrun_diplo_init(&st, 4);
        realmrun_diplo_declare_war(&st, 1, 3);
        realmrun_diplo_declare_war(&st, 2, 3);
        st.disp[1][2] = 0;
        st.disp[1][3] = 50;
        realmrun_ai_diplo_policy(NULL, 1, d, &st);
        CHECK(realmrun_diplo_offer_pending(&st, 1, 2) == 1);
        CHECK(realmrun_diplo_relation_of(&st, 1, 2) == REALMRUN_DIPLO_PEACE);
    }

    /* 4) No shared WAR enemy (1 at WAR with 3, but 2 at PEACE with 3) -> does
     *    NOT offer alliance even at ire 0. */
    realmrun_diplo_init(&st, 4);
    realmrun_diplo_declare_war(&st, 1, 3);
    st.disp[1][2] = 0;
    st.disp[1][3] = 50;
    realmrun_ai_diplo_policy(NULL, 1, 2, &st);
    CHECK(realmrun_diplo_offer_pending(&st, 1, 2) == 0);

    /* 5) Shared WAR enemy, but ire toward 2 is non-zero (1, 4, or 5) -> does
     *    NOT offer alliance. */
    for (size_t k = 0; k < sizeof(nonzero_ires) / sizeof(nonzero_ires[0]); k++) {
        realmrun_diplo_init(&st, 4);
        realmrun_diplo_declare_war(&st, 1, 3);
        realmrun_diplo_declare_war(&st, 2, 3);
        st.disp[1][2] = nonzero_ires[k];
        st.disp[1][3] = 50;
        realmrun_ai_diplo_policy(NULL, 1, 2, &st);
        CHECK(realmrun_diplo_offer_pending(&st, 1, 2) == 0);
    }
}

/* S-M6-02 §3, §6 & §9 Targets 1 & 2 (High; supersedes T-M6-03f d2/d3-only war
 * rule): all AI levels 1..3 (`Knight`, `Lord`, `Warlord`) can declare war in
 * `realmrun_ai_diplo_policy` on a PEACE (never ALLIED) neighbour when not
 * already at WAR with any active side (Target 2 single-enemy war preference),
 * top ire band (band 8, ire >= 90) AND own strength >= REALMRUN_AI_WAR_RATIO(2)
 * * rival's, at most one war declaration per AI turn (ascending side order),
 * while `realmrun_ai_peace_policy` remains the no-war peace/alliance subset. */
static void test_diplo_policy_war(void)
{
    const city_spec cs[] = {
        {"A1", 0, 0, 0, NULL, 1},
        {"A2", 1, 0, 0, NULL, 1},
        {"A3", 2, 0, 0, NULL, 1},
        {"B1", 0, 2, 0, NULL, 2},
        {"C1", 2, 2, 0, NULL, 3},
    };
    const int active[] = {1, 2, 3};
    char dir[1024];
    realmrun_scenario *scn = open_fixture(dir, 3, 3, 4, NULL, cs, 5, active, 3);
    CHECK(scn != NULL);
    if (!scn) return;

    realmrun_game *g = calloc(1, sizeof(*g));
    realmrun_game_config gc = base_cfg();
    CHECK(realmrun_game_init(g, scn, &gc) == REALMRUN_OK);
    /* Side 1: 3 cities + 1 unit = strength 4.
     * Side 2: 1 city + 1 unit   = strength 2 (4 >= 2 * 2 -> meets ratio).
     * Side 3: 1 city + 0 units  = strength 1 (4 >= 1 * 2 -> also meets ratio). */
    spawn_land_army(g, 1, 0, 0, 2, 1);
    spawn_land_army(g, 2, 0, 2, 2, 1);

    realmrun_diplo_state st;

    /* 1) Target 1: War declared across ALL AI levels d = 1..3 (`Knight`, `Lord`,
     *    `Warlord`) when PEACE + not already at war + top ire band (>= 90) +
     *    strength >= 2x. */
    for (int d = 1; d <= 3; d++) {
        realmrun_diplo_init(&st, g->side_count);
        st.disp[1][2] = 90; /* band 8 (top band) */
        realmrun_ai_diplo_policy(g, 1, d, &st);
        CHECK(realmrun_diplo_relation_of(&st, 1, 2) == REALMRUN_DIPLO_WAR);
    }

    /* 2) realmrun_ai_peace_policy (3-arg peace/alliance-only subset) never
     *    declares war even at ire 100. */
    realmrun_diplo_init(&st, g->side_count);
    st.disp[1][2] = 100; /* band 8 */
    realmrun_ai_peace_policy(g, 1, &st);
    CHECK(realmrun_diplo_relation_of(&st, 1, 2) == REALMRUN_DIPLO_PEACE);

    /* 3) Ire gate: band 7 (ire == 89 < 90) does NOT declare war even with 2x
     *    strength at d3. */
    realmrun_diplo_init(&st, g->side_count);
    st.disp[1][2] = 89; /* band 7 */
    realmrun_ai_diplo_policy(g, 1, 3, &st);
    CHECK(realmrun_diplo_relation_of(&st, 1, 2) == REALMRUN_DIPLO_PEACE);

    /* 4) Strength gate: when side 1 loses one city to neutral (strength 3, so
     *    side 1's 3 < 2 * 2 = 4), does NOT declare war even at ire 100, d3. */
    int a3 = city_index_at(g, 2, 0);
    g->cities.cities[a3].side = REALMRUN_SIDE_NEUTRAL;
    realmrun_diplo_init(&st, g->side_count);
    st.disp[1][2] = 100;
    realmrun_ai_diplo_policy(g, 1, 3, &st);
    CHECK(realmrun_diplo_relation_of(&st, 1, 2) == REALMRUN_DIPLO_PEACE);
    g->cities.cities[a3].side = 1;

    /* 5) Never vs ALLIED: even with ire pinned to 100 and strength 4 vs 2 at
     *    d1..d3, an ALLIED neighbour is never declared war on. */
    for (int d = 1; d <= 3; d++) {
        realmrun_diplo_init(&st, g->side_count);
        realmrun_diplo_ally(&st, 1, 2);
        st.disp[1][2] = 100;
        realmrun_ai_diplo_policy(g, 1, d, &st);
        CHECK(realmrun_diplo_relation_of(&st, 1, 2) == REALMRUN_DIPLO_ALLIED);
    }

    /* 6) Target 2 (single-enemy war preference): both side 2 (strength 2) and
     *    side 3 (strength 1) are PEACE and in top ire band (95). First call
     *    declares war on side 2 only; while side 2 remains an active WAR enemy,
     *    subsequent calls do NOT open a second concurrent war on side 3. Once
     *    peace is restored with side 2, the next call declares war on side 3. */
    realmrun_diplo_init(&st, g->side_count);
    st.disp[1][2] = 95;
    st.disp[1][3] = 95;
    realmrun_ai_diplo_policy(g, 1, 2, &st);
    CHECK(realmrun_diplo_relation_of(&st, 1, 2) == REALMRUN_DIPLO_WAR);
    CHECK(realmrun_diplo_relation_of(&st, 1, 3) == REALMRUN_DIPLO_PEACE);
    /* While still at WAR with active side 2, side 1 refuses to open a second war. */
    realmrun_ai_diplo_policy(g, 1, 2, &st);
    CHECK(realmrun_diplo_relation_of(&st, 1, 3) == REALMRUN_DIPLO_PEACE);
    /* Once peace is accepted with side 2 (and disp[1][2] drops below war band),
     * side 1 has no active war and declares war on side 3. */
    realmrun_diplo_offer_peace(&st, 2, 1);
    st.disp[1][2] = 5;
    realmrun_ai_diplo_policy(g, 1, 2, &st);
    CHECK(realmrun_diplo_relation_of(&st, 1, 2) == REALMRUN_DIPLO_PEACE);
    CHECK(realmrun_diplo_relation_of(&st, 1, 3) == REALMRUN_DIPLO_WAR);

    /* 7) Order independence across rival side indices (Pass 1 WAR peace ->
     *    Pass 2 PEACE alliance -> Pass 3 PEACE war declaration):
     *    (a) Accepting a pending peace offer from `w_side` and declaring war on
     *        `p_side` produces the same result whether `(w_side, p_side)` is
     *        `(2, 3)` (`w_side < p_side`) or `(3, 2)` (`w_side > p_side`).
     *    (b) Accepting peace with `w_side` in Pass 1 ends the shared war before
     *        Pass 2 evaluates `ally_side`, so no stale shared-enemy alliance
     *        offer is sent for either `(2, 3)` or `(3, 2)`; when `w_side` did
     *        not offer peace (`disp[1][w_side] = 50`), the shared war remains
     *        active and side 1 offers alliance to `ally_side` in both orders. */
    for (int swap = 0; swap < 2; swap++) {
        int w_side = swap ? 3 : 2;
        int p_side = swap ? 2 : 3;

        realmrun_diplo_init(&st, g->side_count);
        realmrun_diplo_declare_war(&st, 1, w_side);
        realmrun_diplo_offer_peace(&st, w_side, 1);
        st.disp[1][w_side] = 5;  /* low ire: accept peace in Pass 1 */
        st.disp[1][p_side] = 95; /* top ire: declare war in Pass 3 */
        realmrun_ai_diplo_policy(g, 1, 2, &st);
        CHECK(realmrun_diplo_relation_of(&st, 1, w_side) == REALMRUN_DIPLO_PEACE);
        CHECK(realmrun_diplo_relation_of(&st, 1, p_side) == REALMRUN_DIPLO_WAR);

        /* Shared war ended in Pass 1 -> no alliance offer in Pass 2 in either order. */
        realmrun_diplo_init(&st, g->side_count);
        realmrun_diplo_declare_war(&st, 1, w_side);
        realmrun_diplo_declare_war(&st, p_side, w_side);
        realmrun_diplo_offer_peace(&st, w_side, 1);
        st.disp[1][w_side] = 5;
        st.disp[1][p_side] = 0;
        realmrun_ai_diplo_policy(g, 1, 2, &st);
        CHECK(realmrun_diplo_relation_of(&st, 1, w_side) == REALMRUN_DIPLO_PEACE);
        CHECK(realmrun_diplo_offer_pending(&st, 1, p_side) == 0);

        /* Shared war kept active in Pass 1 -> alliance offered in Pass 2 in both orders. */
        realmrun_diplo_init(&st, g->side_count);
        realmrun_diplo_declare_war(&st, 1, w_side);
        realmrun_diplo_declare_war(&st, p_side, w_side);
        st.disp[1][w_side] = 50;
        st.disp[1][p_side] = 0;
        realmrun_ai_diplo_policy(g, 1, 2, &st);
        CHECK(realmrun_diplo_relation_of(&st, 1, w_side) == REALMRUN_DIPLO_WAR);
        CHECK(realmrun_diplo_offer_pending(&st, 1, p_side) == 1);
    }

    /* 8) Post-peace protection (same turn + next round via session):
     *    accepting peace in the turn never transitions back to WAR in the same
     *    turn, and after session_end_turn recomputes disposition for the newly
     *    peaceful pair, the next round's AI turn keeps PEACE as well. */
    realmrun_session sess = {0};
    CHECK(realmrun_session_init(&sess, scn, &gc) == REALMRUN_OK);
    spawn_land_army(&sess.game, 1, 0, 0, 2, 1);
    spawn_land_army(&sess.game, 2, 0, 2, 2, 1);
    realmrun_diplo_declare_war(&sess.diplomacy, 1, 2);
    realmrun_diplo_offer_peace(&sess.diplomacy, 2, 1);
    sess.diplomacy.disp[1][2] = 5; /* band 1: accepts peace */
    realmrun_game_begin_turn(&sess.game);
    CHECK(realmrun_session_ai_turn(&sess, 3, NULL, NULL, NULL) == REALMRUN_OK);
    CHECK(realmrun_diplo_relation_of(&sess.diplomacy, 1, 2) == REALMRUN_DIPLO_PEACE);
    /* Advance full round back to side 1 and run side 1's next AI turn at d3. */
    while (sess.game.turn < 2 || sess.game.current != 1) {
        CHECK(realmrun_session_end_turn(&sess) == -1);
        realmrun_game_begin_turn(&sess.game);
        if (sess.game.turn < 2 || sess.game.current != 1) {
            CHECK(realmrun_session_ai_turn(&sess, 3, NULL, NULL, NULL) == REALMRUN_OK);
        }
    }
    CHECK(realmrun_session_ai_turn(&sess, 3, NULL, NULL, NULL) == REALMRUN_OK);
    CHECK(realmrun_diplo_relation_of(&sess.diplomacy, 1, 2) == REALMRUN_DIPLO_PEACE);
    realmrun_session_free(&sess);

    realmrun_game_free(g);
    free(g);
    realmrun_scenario_close(scn);
    cleanup_fixture(dir);
}

/* T-M6-03f + S-M6-02 §9 Targets 1–3: two same-seed session-driven runs
 * exercising both war declaration and alliance offer/accept (at ire == 0)
 * produce byte-identical save blobs. */
static uint8_t *run_diplo_war_session(const realmrun_scenario *scn, size_t *out_len)
{
    realmrun_session s = {0};
    realmrun_game_config gc = base_cfg();
    CHECK(realmrun_session_init(&s, scn, &gc) == REALMRUN_OK);

    /* Side 1 (3 cities + 4-unit army) starts at PEACE with everyone; disp[1][3]
     * = 95 (top ire band) so on Turn 1 step 0 side 1 declares war on unengaged
     * side 3 (Target 2: single war). Then before side 4's Turn 1 (step 3),
     * side 4 also enters WAR with side 3; with disp[1][4] = disp[4][1] = 0
     * (Target 3: exact ire == 0) and shared WAR enemy side 3, side 4 offers
     * alliance to side 1 on step 3, and side 1 accepts on Turn 2 step 4. */
    spawn_land_army(&s.game, 1, 0, 0, 8, 4);
    spawn_land_army(&s.game, 2, 2, 0, 2, 1);
    s.diplomacy.disp[1][4] = 0;
    s.diplomacy.disp[4][1] = 0;
    s.diplomacy.disp[1][2] = 50;
    s.diplomacy.disp[1][3] = 95;
    s.diplomacy.disp[4][3] = 50;

    for (int step = 0; step < 5; step++) {
        if (step == 3) {
            realmrun_diplo_declare_war(&s.diplomacy, 4, 3);
            s.diplomacy.disp[4][1] = 0;
            s.diplomacy.disp[4][3] = 50;
        }
        if (step == 4) {
            s.diplomacy.disp[1][4] = 0;
        }
        realmrun_game_begin_turn(&s.game);
        realmrun_ai_report rep;
        CHECK(realmrun_session_ai_turn(&s, 2, NULL, NULL, &rep) == REALMRUN_OK);
        if (step == 0) {
            /* After side 1's turn 1: declared war on unengaged side 3, peaceful with 2. */
            CHECK(realmrun_diplo_relation_of(&s.diplomacy, 1, 3) == REALMRUN_DIPLO_WAR);
            CHECK(realmrun_diplo_relation_of(&s.diplomacy, 1, 2) == REALMRUN_DIPLO_PEACE);
        }
        if (step == 3) {
            /* After side 4's turn 1: offered alliance to side 1 (shared WAR enemy 3). */
            CHECK(realmrun_diplo_offer_pending(&s.diplomacy, 4, 1) == 1);
        }
        if (step == 4) {
            /* After side 1's turn 2: accepted side 4's alliance offer. */
            CHECK(realmrun_diplo_relation_of(&s.diplomacy, 1, 4) == REALMRUN_DIPLO_ALLIED);
        }
        CHECK(realmrun_session_end_turn(&s) == -1);
    }

    size_t cap = realmrun_session_save_size(&s);
    CHECK(cap > 0);
    uint8_t *buf = malloc(cap);
    CHECK(buf != NULL);
    CHECK(realmrun_session_save(&s, buf, cap, out_len) == REALMRUN_OK);
    CHECK(*out_len == cap);
    realmrun_session_free(&s);
    return buf;
}

static void test_diplo_war_determinism(void)
{
    const city_spec cs[] = {
        {"A1", 0, 0, 10, "foot", 1},
        {"A2", 0, 1, 10, "foot", 1},
        {"A3", 0, 2, 10, "foot", 1},
        {"B1", 2, 0, 5,  "foot", 2},
        {"C1", 3, 3, 5,  "foot", 3},
        {"D1", 0, 3, 5,  "foot", 4},
    };
    const int active[] = {1, 2, 3, 4};
    char dir[1024];
    realmrun_scenario *scn = open_fixture(dir, 4, 4, 4, NULL, cs, 6, active, 4);
    CHECK(scn != NULL);
    if (!scn) return;

    size_t l1 = 0, l2 = 0;
    uint8_t *b1 = run_diplo_war_session(scn, &l1);
    uint8_t *b2 = run_diplo_war_session(scn, &l2);
    CHECK(l1 > 0 && l1 == l2 && memcmp(b1, b2, l1) == 0);
    free(b1);
    free(b2);
    realmrun_scenario_close(scn);
    cleanup_fixture(dir);
}

/* S-M6-02 §3 / §9 Target 1 (High) + Target 6 (High):
 * L1 check on per-level neutral-task caps and attack-strength ratios, and L3
 * check on a multi-neutral + WAR-enemy scenario across AI levels 1..3
 * (`Knight` = 1, `Lord` = 2, `Warlord` = 3):
 *   - All 3 levels select production in idle owned cities on Turn 1 (Target 6).
 *   - `Warlord` (d3) captures all 4 adjacent neutral cities in parallel on
 *     Turn 1 (`cities_captured == 4`).
 *   - `Lord` (d2) caps neutral-expansion tasks to 2 per turn (`cities_captured == 2`
 *     on Turn 1 while its remaining stacks march toward `WarE`, and `3` neutral
 *     cities captured after Turn 2 as stack 0 captures `N3` and stack 1 advances
 *     partway toward `N4`).
 *   - `Knight` (d1) caps neutral-expansion tasks to 1 per turn (`cities_captured == 1`
 *     on Turn 1, leaving 3 adjacent neutral cities uncaptured longer), while an
 *     extra `Knight` stack still advances on and attacks a `WAR` enemy city
 *     when meeting the 2:1 combat-strength threshold.
 *   - A neutral task is counted ONLY when the stack actually advances toward or
 *     attacks/captures that neutral city this turn (a stack with 0 MP or holding
 *     back at 1:1 combat odds does not consume the neutral task cap), and two
 *     stacks never spend neutral tasks on the same neutral city in one turn. */
static void test_parity_expansion_pace_and_d1_combat(void)
{
    /* L1 helper checks (clamping + per-level constants). */
    CHECK(realmrun_ai_neutral_task_cap(0) == REALMRUN_AI_D1_NEUTRAL_TASK_CAP);
    CHECK(realmrun_ai_neutral_task_cap(REALMRUN_AI_LEVEL_KNIGHT)  == 1);
    CHECK(realmrun_ai_neutral_task_cap(REALMRUN_AI_LEVEL_LORD)    == 2);
    CHECK(realmrun_ai_neutral_task_cap(REALMRUN_AI_LEVEL_WARLORD) == 0);
    CHECK(realmrun_ai_neutral_task_cap(99) == REALMRUN_AI_D3_NEUTRAL_TASK_CAP);

    CHECK(realmrun_ai_attack_strength_ratio(0) == REALMRUN_AI_D1_ATTACK_RATIO);
    CHECK(realmrun_ai_attack_strength_ratio(REALMRUN_AI_LEVEL_KNIGHT)  == 2);
    CHECK(realmrun_ai_attack_strength_ratio(REALMRUN_AI_LEVEL_LORD)    == 1);
    CHECK(realmrun_ai_attack_strength_ratio(REALMRUN_AI_LEVEL_WARLORD) == 1);
    CHECK(realmrun_ai_attack_strength_ratio(99) == REALMRUN_AI_D3_ATTACK_RATIO);

    const city_spec cs[] = {
        {"Home", 0, 0, 10, "foot", 1},
        {"N1",   1, 0, 5,  "foot", REALMRUN_SIDE_NEUTRAL},
        {"N2",   0, 2, 5,  "foot", REALMRUN_SIDE_NEUTRAL},
        {"N3",   2, 2, 5,  "foot", REALMRUN_SIDE_NEUTRAL},
        {"N4",   4, 0, 5,  "foot", REALMRUN_SIDE_NEUTRAL},
        {"WarE", 6, 6, 5,  "foot", 2},
    };
    const int active[] = {1, 2};
    char dir[1024];
    realmrun_scenario *scn = open_fixture(dir, 8, 8, 8, NULL, cs, 6, active, 2);
    CHECK(scn != NULL);
    if (!scn) return;

    int turn1_cities[4] = {0};
    int turn2_cities[4] = {0};
    int turn1_attacks[4] = {0};

    for (int d = 1; d <= 3; d++) {
        realmrun_game *g = calloc(1, sizeof(*g));
        realmrun_game_config gc = base_cfg();
        CHECK(realmrun_game_init(g, scn, &gc) == REALMRUN_OK);
        int war_ci = city_index_at(g, 6, 6);
        g->cities.cities[war_ci].defence = 0;

        /* 4 stacks adjacent to N1..N4 + 1 strong stack (4 units) adjacent to
         * defended WAR city WarE (1 defender unit). */
        spawn_land_army(g, 1, 0, 0, 4, 1); /* 1 step to N1 (1,0) */
        spawn_land_army(g, 1, 0, 1, 4, 1); /* 1 step to N2 (0,2) */
        spawn_land_army(g, 1, 2, 1, 4, 1); /* 1 step to N3 (2,2) */
        spawn_land_army(g, 1, 3, 0, 4, 1); /* 1 step to N4 (4,0) */
        spawn_land_army(g, 1, 5, 6, 4, 4); /* 1 step to WarE (6,6), 4 vs 1 >= 2:1 */
        spawn_land_army(g, 2, 6, 6, 2, 1); /* defender on WarE */

        realmrun_diplo_state diplo;
        realmrun_diplo_init(&diplo, g->side_count);
        realmrun_diplo_declare_war(&diplo, 1, 2);

        realmrun_ai_config ai = {d, NULL, NULL, &diplo, NULL, NULL};
        realmrun_ai_report rep1 = {0}, rep2 = {0};

        /* Turn 1 for side 1. */
        realmrun_game_begin_turn(g);
        CHECK(realmrun_ai_take_turn(g, 1, &ai, &g->rng, &rep1) == REALMRUN_OK);
        CHECK(rep1.production_selected == 1); /* Target 6: Turn-1 idle city production */
        turn1_attacks[d] = rep1.attacks;
        /* Count neutral cities captured on Turn 1 (N1..N4 are indices 1..4). */
        for (int ci = 1; ci <= 4; ci++) {
            if (g->cities.cities[ci].side == 1) turn1_cities[d]++;
        }

        /* Turn 2 for side 1. */
        realmrun_game_begin_turn(g);
        CHECK(realmrun_ai_take_turn(g, 1, &ai, &g->rng, &rep2) == REALMRUN_OK);
        for (int ci = 1; ci <= 4; ci++) {
            if (g->cities.cities[ci].side == 1) turn2_cities[d]++;
        }

        realmrun_game_free(g);
        free(g);
    }

    /* Target 1 L3 verification:
     * - Turn 1 neutral captures strictly ordered: Warlord (4) > Lord (2) > Knight (1).
     * - Turn 2 neutral captures strictly ordered: Warlord (4) > Lord (3) > Knight (2).
     * - All 3 levels (including Knight d1) attacked the defended WAR enemy city! */
    CHECK(turn1_cities[1] == 1);
    CHECK(turn1_cities[2] == 2);
    CHECK(turn1_cities[3] == 4);
    CHECK(turn1_cities[3] > turn1_cities[2] && turn1_cities[2] > turn1_cities[1]);
    CHECK(turn2_cities[1] == 2);
    CHECK(turn2_cities[2] == 3);
    CHECK(turn2_cities[3] == 4);
    CHECK(turn2_cities[3] > turn2_cities[2] && turn2_cities[2] > turn2_cities[1]);
    CHECK(turn1_attacks[1] == 1 && turn1_attacks[2] == 1 && turn1_attacks[3] == 1);

    /* Sub-check (a): a stack that cannot advance or attack (0 move points, or
     * holding back at 1:1 combat odds on Knight d1) does NOT consume a neutral
     * expansion task, so a second stack still gets the d1 neutral task and
     * captures N2. */
    for (int mode = 0; mode < 2; mode++) {
        realmrun_game *g = calloc(1, sizeof(*g));
        realmrun_game_config gc = base_cfg();
        CHECK(realmrun_game_init(g, scn, &gc) == REALMRUN_OK);
        int s0 = spawn_land_army(g, 1, 0, 0, 4, 1); /* 1 step from N1 (1,0) */
        spawn_land_army(g, 1, 0, 3, 4, 1);          /* 1 step from N2 (0,2), 3 steps from N1 */
        if (mode == 0) {
            /* Stack 0 has 1:1 odds vs a neutral defender on N1 (holds back at d1). */
            spawn_land_army(g, REALMRUN_SIDE_NEUTRAL, 1, 0, 2, 1);
        }
        realmrun_game_begin_turn(g);
        if (mode == 1) {
            /* Stack 0 has 0 move points left after begin_turn. */
            realmrun_stack *st0 = realmrun_stack_at(&g->stacks, s0);
            realmrun_stack_spend(st0, realmrun_stack_move_points(st0));
        }
        realmrun_ai_config ai = {REALMRUN_AI_LEVEL_KNIGHT, NULL, NULL, NULL, NULL, NULL};
        realmrun_ai_report rep = {0};
        CHECK(realmrun_ai_take_turn(g, 1, &ai, &g->rng, &rep) == REALMRUN_OK);
        CHECK(g->cities.cities[city_index_at(g, 1, 0)].side == REALMRUN_SIDE_NEUTRAL);
        CHECK(g->cities.cities[city_index_at(g, 0, 2)].side == 1);
        CHECK(rep.cities_captured == 1);
        realmrun_game_free(g);
        free(g);
    }

    /* Sub-check (b): two stacks never spend neutral tasks on the same neutral
     * city in one turn. On Lord (d2, neutral_cap == 2), when two stacks start
     * at (0,0) and the nearest neutral N1 is moved to (3,0) (3 steps away,
     * budget 2 steps -> stack 0 advances toward N1 without capturing it this
     * turn), stack 1 skips N1 (`neutral_claimed`) and instead targets and
     * captures N2 at (0,2) on the same turn. */
    {
        realmrun_game *g = calloc(1, sizeof(*g));
        realmrun_game_config gc = base_cfg();
        CHECK(realmrun_game_init(g, scn, &gc) == REALMRUN_OK);
        int n1 = city_index_at(g, 1, 0);
        g->cities.cities[n1].x = 3;
        g->cities.cities[n1].y = 0;
        /* Both stacks at (0,0) with 2-step move budget (mp == 4, cost 2/step):
         * N2 at (0,2) costs 4 (reachable in 1 turn, city index 2);
         * N1 at (3,0) costs 6, or move N1 to (0,3) and N2 to (2,0) so N1 is
         * lower city index (1 < 2) if tied, or keep N1 at (0,3) cost 6 and put
         * stack 0 at (0,1) so N1 at (0,3) is 2 steps away if budget is 1 step. */
        g->cities.cities[n1].x = 2;
        g->cities.cities[n1].y = 0; /* N1 at (2,0): 2 steps from (0,0) */
        spawn_land_army(g, 1, 0, 0, 2, 1); /* stack 0: 1 step budget -> moves to (1,0) toward N1 */
        spawn_land_army(g, 1, 0, 1, 4, 1); /* stack 1 at (0,1): N1(2,0) and N2(0,2) -> N1 claimed, captures N2 */
        realmrun_game_begin_turn(g);
        realmrun_ai_config ai = {REALMRUN_AI_LEVEL_LORD, NULL, NULL, NULL, NULL, NULL};
        realmrun_ai_report rep = {0};
        CHECK(realmrun_ai_take_turn(g, 1, &ai, &g->rng, &rep) == REALMRUN_OK);
        CHECK(rep.stacks_moved == 2);
        CHECK(rep.cities_captured == 1);
        CHECK(g->cities.cities[n1].side == REALMRUN_SIDE_NEUTRAL);
        CHECK(g->cities.cities[city_index_at(g, 0, 2)].side == 1);
        realmrun_game_free(g);
        free(g);
    }

    realmrun_scenario_close(scn);
    cleanup_fixture(dir);
}

/* S-M6-02 §6 / §9 Target 2 (High): single-enemy war preference & 1-on-1 war
 * partitioning across multiple AI sides. On a 6-side scenario where sides 1..3
 * each have >= 2x strength and top-band ire toward ALL three rivals 4..6,
 * running `realmrun_ai_diplo_policy` across all sides partitions wars into
 * disjoint 1-on-1 pairs (`1<->4`, `2<->5`, `3<->6`), skipping rivals already
 * at WAR with another active side, and no AI side ever opens a second
 * concurrent unprovoked war (including when its only top-ire rival is already
 * engaged in a war). */
static void test_parity_single_enemy_war_partition(void)
{
    const city_spec cs[] = {
        {"S1a", 0, 0, 10, "foot", 1}, {"S1b", 0, 1, 10, "foot", 1},
        {"S2a", 1, 0, 10, "foot", 2}, {"S2b", 1, 1, 10, "foot", 2},
        {"S3a", 2, 0, 10, "foot", 3}, {"S3b", 2, 1, 10, "foot", 3},
        {"S4",  0, 3, 5,  "foot", 4},
        {"S5",  1, 3, 5,  "foot", 5},
        {"S6",  2, 3, 5,  "foot", 6},
    };
    const int active[] = {1, 2, 3, 4, 5, 6};
    char dir[1024];
    realmrun_scenario *scn = open_fixture(dir, 4, 4, 4, NULL, cs, 9, active, 6);
    CHECK(scn != NULL);
    if (!scn) return;

    for (int d = 1; d <= 3; d++) {
        realmrun_game *g = calloc(1, sizeof(*g));
        realmrun_game_config gc = base_cfg();
        CHECK(realmrun_game_init(g, scn, &gc) == REALMRUN_OK);

        realmrun_diplo_state st;
        realmrun_diplo_init(&st, g->side_count);
        /* Sides 1, 2, 3 all have top-band ire (95) toward all three targets 4, 5, 6.
         * Side 1 declares on 4; Side 2 skips engaged 4 and declares on 5; Side 3
         * skips engaged 4 & 5 and declares on 6. */
        for (int s = 1; s <= 3; s++) {
            st.disp[s][4] = 95;
            st.disp[s][5] = 95;
            st.disp[s][6] = 95;
        }
        /* Keep wartime ire high so nobody offers peace during the 3 rounds. */
        st.disp[4][1] = 80; st.disp[5][2] = 80; st.disp[6][3] = 80;

        for (int round = 0; round < 3; round++) {
            for (int side = 1; side <= 6; side++) {
                realmrun_ai_diplo_policy(g, side, d, &st);
            }
        }

        /* Disjoint 1-on-1 war pairs: 1<->4, 2<->5, 3<->6. */
        CHECK(realmrun_diplo_relation_of(&st, 1, 4) == REALMRUN_DIPLO_WAR);
        CHECK(realmrun_diplo_relation_of(&st, 2, 5) == REALMRUN_DIPLO_WAR);
        CHECK(realmrun_diplo_relation_of(&st, 3, 6) == REALMRUN_DIPLO_WAR);

        /* Every side 1..6 has at most (and here, exactly) 1 WAR relation. */
        for (int s = 1; s <= 6; s++) {
            int war_count = 0;
            for (int m = 1; m <= 6; m++) {
                if (m != s && realmrun_diplo_relation_of(&st, s, m) == REALMRUN_DIPLO_WAR)
                    war_count++;
            }
            CHECK(war_count == 1);
        }

        /* When the ONLY top-ire rival (side 4) is already engaged in an active
         * war (with side 2), side 1 skips engaged side 4 and declares 0 wars. */
        realmrun_diplo_init(&st, g->side_count);
        realmrun_diplo_declare_war(&st, 2, 4);
        st.disp[1][4] = 95; /* only top-ire rival, but already at war with side 2 */
        st.disp[1][5] = 0;
        st.disp[1][6] = 0;
        realmrun_ai_diplo_policy(g, 1, d, &st);
        CHECK(realmrun_diplo_relation_of(&st, 1, 4) == REALMRUN_DIPLO_PEACE);
        CHECK(realmrun_diplo_relation_of(&st, 1, 5) == REALMRUN_DIPLO_PEACE);
        CHECK(realmrun_diplo_relation_of(&st, 1, 6) == REALMRUN_DIPLO_PEACE);

        realmrun_game_free(g);
        free(g);
    }

    realmrun_scenario_close(scn);
    cleanup_fixture(dir);
}


/* A side with no cities and no stacks is a valid no-op turn. */
static void test_empty_side_noop(void)
{
    char dir[1024];
    const city_spec cs[] = {
        {"Home", 1, 1, 10, "foot", 1},
        {"Nez",  4, 4, 5,  "foot", REALMRUN_SIDE_NEUTRAL},
    };
    const int active[] = {1, 2}; /* side 2 active but owns nothing */

    realmrun_scenario *scn = open_fixture(dir, 8, 8, 8, NULL, cs, 2, active, 2);
    if (scn) {
        realmrun_game *g = calloc(1, sizeof(*g));
        realmrun_game_config cfg = base_cfg();
        CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);
        CHECK(realmrun_game_side_city_count(g, 2) == 0);
        CHECK(realmrun_game_side_stack_count(g, 2) == 0);

        realmrun_ai_config ai = {1, NULL, NULL, NULL, NULL, NULL};
        realmrun_ai_report rep;
        CHECK(realmrun_ai_take_turn(g, 2, &ai, &g->rng, &rep) == REALMRUN_OK);
        CHECK(realmrun_ai_report_actions(&rep) == 0);

        realmrun_game_free(g);
        free(g);
        realmrun_scenario_close(scn);
    }
    cleanup_fixture(dir);
}

/* A path scratch too small for the map is rejected up front (E_NOMEM) with the
 * game state untouched, report zeroed — never misread as "every target unreachable".
 * The check runs before any mutation, so production is NOT selected and the
 * stack does NOT move. */
static void test_scratch_too_small(void)
{
    char dir[1024];
    const city_spec cs[] = {
        {"Home", 1, 1, 10, "foot", 1},
        {"Nez",  4, 4, 5,  "foot", REALMRUN_SIDE_NEUTRAL},
    };
    const int active[] = {1};

    realmrun_scenario *scn = open_fixture(dir, 8, 8, 8, NULL, cs, 2, active, 1);
    if (scn) {
        realmrun_game *g = calloc(1, sizeof(*g));
        realmrun_game_config cfg = base_cfg();
        CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);

        int sidx = spawn_land_stack(g, 1, 2, 2, 4);
        int ci = city_index_at(g, 1, 1);
        CHECK(ci >= 0 && g->cities.cities[ci].selected == -1);

        /* One byte cannot back any real query for this map. */
        uint8_t tiny_buf[1];
        realmrun_path_scratch tiny = { tiny_buf, sizeof(tiny_buf) };
        realmrun_ai_config ai = {1, NULL, &tiny, NULL, NULL, NULL};
        realmrun_ai_report rep;
        CHECK(realmrun_ai_take_turn(g, 1, &ai, &g->rng, &rep) == REALMRUN_E_NOMEM);

        /* Report zeroed and nothing mutated. */
        CHECK(realmrun_ai_report_actions(&rep) == 0);
        CHECK(g->cities.cities[ci].selected == -1);
        const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, sidx);
        CHECK(s && s->x == 2 && s->y == 2);

        /* A NULL buffer in the scratch is likewise rejected up front. */
        realmrun_path_scratch nullbuf = { NULL, 1 << 20 };
        ai.path_scratch = &nullbuf;
        CHECK(realmrun_ai_take_turn(g, 1, &ai, &g->rng, &rep) == REALMRUN_E_NOMEM);
        CHECK(g->cities.cities[ci].selected == -1);

        realmrun_game_free(g);
        free(g);
        realmrun_scenario_close(scn);
    }
    cleanup_fixture(dir);
}

typedef struct {
    int calls;
    int *abort_flag;
} think_test_ctx;

static void test_on_think(void *ctx)
{
    think_test_ctx *think = ctx;
    think->calls++;
    if (think->abort_flag) *think->abort_flag = 1;
}

static void test_think_callback(void)
{
    char dir[1024];
    const city_spec cs[] = {{"Home", 1, 1, 10, "foot", 1}};
    const int active[] = {1};
    realmrun_scenario *scn = open_fixture(dir, 8, 8, 8, NULL, cs, 1, active, 1);
    if (scn) {
        realmrun_game *g = calloc(1, sizeof(*g));
        realmrun_game_config cfg = base_cfg();
        CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);
        int abort_flag = 0;
        think_test_ctx think = {0, &abort_flag};
        realmrun_ai_config ai = {0};
        realmrun_ai_report rep;
        ai.difficulty = 1;
        ai.abort_flag = &abort_flag;
        ai.on_think = test_on_think;
        ai.on_think_ctx = &think;

        CHECK(realmrun_ai_take_turn(g, 1, &ai, &g->rng, &rep) == REALMRUN_OK);
        CHECK(think.calls > 0);
        CHECK(rep.aborted == 1);
        CHECK(rep.production_selected == 0);
        CHECK(g->cities.cities[0].selected == -1);

        abort_flag = 0;
        think.calls = 0;
        think.abort_flag = NULL;
        CHECK(realmrun_ai_take_turn(g, 1, &ai, &g->rng, &rep) == REALMRUN_OK);
        CHECK(think.calls > 0);
        CHECK(rep.aborted == 0);
        CHECK(rep.production_selected == 1);

        realmrun_game_free(g);
        free(g);
        realmrun_scenario_close(scn);
    }
    cleanup_fixture(dir);
}

/* NULL-safety + argument validation. */
static void test_null_safety(void)
{
    char dir[1024];
    const city_spec cs[] = {
        {"Home", 1, 1, 10, "foot", 1},
    };
    const int active[] = {1};

    realmrun_scenario *scn = open_fixture(dir, 8, 8, 8, NULL, cs, 1, active, 1);
    if (scn) {
        realmrun_game *g = calloc(1, sizeof(*g));
        realmrun_game_config cfg = base_cfg();
        CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);

        realmrun_ai_config ai = {1, NULL, NULL, NULL, NULL, NULL};
        realmrun_ai_report rep;

        /* NULL game, neutral side, out-of-range side => E_INVALID. */
        CHECK(realmrun_ai_take_turn(NULL, 1, &ai, &g->rng, &rep) == REALMRUN_E_INVALID);
        CHECK(realmrun_ai_take_turn(g, REALMRUN_SIDE_NEUTRAL, &ai, &g->rng, &rep) == REALMRUN_E_INVALID);
        CHECK(realmrun_ai_take_turn(g, g->side_count, &ai, &g->rng, &rep) == REALMRUN_E_INVALID);
        CHECK(realmrun_ai_take_turn(g, -1, &ai, &g->rng, &rep) == REALMRUN_E_INVALID);
        /* On an invalid call the report is still zeroed (not left garbage). */
        CHECK(realmrun_ai_report_actions(&rep) == 0);

        /* NULL cfg, NULL rng, NULL report all tolerated. */
        CHECK(realmrun_ai_take_turn(g, 1, NULL, NULL, NULL) == REALMRUN_OK);
        CHECK(realmrun_ai_report_actions(NULL) == 0);

        realmrun_game_free(g);
        free(g);
        realmrun_scenario_close(scn);
    }
    cleanup_fixture(dir);
}

int main(void)
{
    test_threatened_city_walls();
    test_production();
    test_capture_neutral();
    test_no_impassable_detour();
    test_no_impassable_unreachable();
    test_naval_amphibious_capture();
    test_naval_amphibious_attack();
    test_naval_no_port_no_move();
    test_naval_waits_for_neutral_quay();
    test_scratch_identical();
    test_occupancy_corridor();
    test_occupancy_defended_city();
    test_ai_d2_attack_captures();
    test_ai_d1_still_blocked();
    test_ai_d2_too_weak_blocks();
    test_determinism();
    test_diplo_policy();
    test_peace_policy_ire();
    test_peace_policy_losing();
    test_peace_policy_f03_perm_bias();
    test_diplo_policy_alliance();
    test_diplo_policy_war();
    test_diplo_war_determinism();
    test_parity_expansion_pace_and_d1_combat();
    test_parity_single_enemy_war_partition();
    test_empty_side_noop();
    test_scratch_too_small();
    test_think_callback();
    test_null_safety();
    TEST_EXIT();
}
