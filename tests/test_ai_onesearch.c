/* SPDX-License-Identifier: GPL-3.0-or-later */
/* T-M6-03c proof: the single-source AI path flood is BIT-IDENTICAL to the old
 * per-target path search it replaces.
 *
 * The AI's "nearest reachable target city" step is the only logic that changed:
 * it used to run one realmrun_path_find per candidate city; it now runs ONE
 * realmrun_path_flood_scratch per stack and reconstructs each candidate's route
 * from the shared cost/predecessor table. Because the old per-target search was
 * uncapped (max_cost 0), it already flooded the whole reachable map for every
 * candidate and only the reconstructed destination differed — so the single
 * flood must pick the SAME target, with the SAME cost and the SAME path bytes.
 *
 * Two checks, on several synthetic maps/seeds (synthetic MAP/CITY/SIDES built at
 * test time from the S-M4-01d recipe — no game bytes, names or numbers):
 *   1. test_onesearch_matches_per_target: an independent OLD per-target search
 *      (realmrun_path_find, the public API) and the NEW flood selection are run
 *      side by side from many start tiles, over several cost tables, move types
 *      and difficulties; the chosen target index, cost, path length and every
 *      path tile must match exactly.
 *   2. test_onesearch_full_game_log: full AI-vs-AI games (the real engine) driven
 *      both through the allocating finder and through a caller scratch produce a
 *      byte-identical per-turn action log AND final save blob — the whole turn,
 *      not just targeting, stays deterministic in both heap modes.
 * Together with the existing test_ai / test_game_attack suites (which assert the
 * full action report of the real turn) this pins the behaviour. */
#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE
#include "test_util.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../src/core/ai.h"
#include "../src/core/game.h"
#include "../src/core/map_render.h" /* REALMRUN_CELL_CLASS */
#include "../src/core/movement.h"
#include "../src/core/scenario.h"

/* ------------------------------------------------------------------ */
/* Synthetic scenario fixture (same recipe as test_ai.c).               */
/* ------------------------------------------------------------------ */

typedef struct {
    const char *name;
    uint16_t    x, y;
    uint8_t     income;
    const char *tag;
    int         side;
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
    char path[1024];
    int n = snprintf(path, sizeof(path), "%s/%s", dir, name);
    if (n < 0 || (size_t)n >= sizeof(path)) { fprintf(stderr, "path too long\n"); exit(2); }
    FILE *f = fopen(path, "wb");
    if (!f) { fprintf(stderr, "fixture setup failed: %s\n", path); exit(2); }
    if (len) fwrite(data, 1, len, f);
    fclose(f);
}

static realmrun_scenario *open_fixture(char *dir_out, unsigned W, unsigned H, unsigned stride,
                                       const uint8_t *cls,
                                       const city_spec *cities, int ncities,
                                       const int *active, int nactive)
{
    char tmpl[] = "/tmp/realmrun-ai1s-XXXXXX";
    char *dir = mkdtemp(tmpl);
    CHECK(dir != NULL);
    if (!dir) return NULL;
    strcpy(dir_out, dir);

    size_t mapfile = REALMRUN_MAP_HEADER + (size_t)stride * H * REALMRUN_MAP_CELL;
    uint8_t *mapbuf = calloc(1, mapfile);
    put_u16le(mapbuf, 0, (uint16_t)W);
    put_u16le(mapbuf, 2, (uint16_t)H);
    put_u16le(mapbuf, 4, (uint16_t)stride);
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
    char path[1024];
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        int n = snprintf(path, sizeof(path), "%s/%s", dir, names[i]);
        if (n < 0 || (size_t)n >= sizeof(path)) continue;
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

/* Class-2 tiles impassable to every move type (a wall); everything else the
 * placeholder cost. Mirrors test_ai.c / test_movement.c. */
static void build_wall_table(realmrun_move_cost_table *t)
{
    realmrun_move_cost_table_neutral(t);
    t->enter[REALMRUN_MOVE_LAND][2]   = REALMRUN_COST_IMPASSABLE;
    t->enter[REALMRUN_MOVE_NAVAL][2]  = REALMRUN_COST_IMPASSABLE;
    t->enter[REALMRUN_MOVE_FLYING][2] = REALMRUN_COST_IMPASSABLE;
}

#define MAXPATH REALMRUN_AI_MAX_PATH

/* 1 if city `c` is an AI target for `side` under `(allow_neutral, diplo)`
 * (`ai.c`'s `city_is_target` rule, reproduced here so the reference matches the
 * engine's S-M6-02 §3 / §9 Targets 1 & 5 targeting rule exactly). */
static int is_target(const realmrun_city *c, int side, int allow_neutral,
                     const realmrun_diplo_state *diplo)
{
    if (c->side == side) return 0;
    if (c->side == REALMRUN_SIDE_NEUTRAL && !allow_neutral) return 0;
    return !diplo || c->side == REALMRUN_SIDE_NEUTRAL ||
           realmrun_diplo_relation_of(diplo, side, c->side) == REALMRUN_DIPLO_WAR;
}

/* OLD algorithm: one realmrun_path_find per candidate target, least cost, ties
 * to the lowest city index. Returns the chosen city index (or -1) and fills the
 * winning route. This is the per-target search the flood replaces. */
static int ref_nearest(const realmrun_game *g, int side, int allow_neutral,
                       const realmrun_diplo_state *diplo,
                       const realmrun_move_cost_table *costs, realmrun_move_type mt,
                       unsigned sx, unsigned sy,
                       realmrun_point *path, size_t *plen, uint32_t *pcost)
{
    realmrun_point cand[MAXPATH];
    int best = -1;
    *plen = 0;
    *pcost = 0;
    for (int ci = 0; ci < g->cities.count; ci++) {
        const realmrun_city *c = &g->cities.cities[ci];
        if (!is_target(c, side, allow_neutral, diplo)) continue;
        size_t len = 0;
        uint32_t cost = 0;
        realmrun_err e = realmrun_path_find(g->map, costs, mt, sx, sy, c->x, c->y, 0,
                                            cand, MAXPATH, &len, &cost);
        if (e != REALMRUN_OK) continue;
        if (best < 0 || cost < *pcost) {
            best = ci;
            *pcost = cost;
            *plen = len;
            memcpy(path, cand, len * sizeof(*path));
        }
    }
    return best;
}

/* NEW algorithm: ONE flood per start tile, each candidate a route reconstruction.
 * Same selection rule. Mirrors ai.c's nearest_target_city. */
static int flood_nearest(const realmrun_game *g, int side, int allow_neutral,
                         const realmrun_diplo_state *diplo,
                         const realmrun_move_cost_table *costs, realmrun_move_type mt,
                         unsigned sx, unsigned sy,
                         realmrun_point *path, size_t *plen, uint32_t *pcost)
{
    realmrun_point cand[MAXPATH];
    int best = -1;
    *plen = 0;
    *pcost = 0;

    size_t cells = (size_t)g->map->width * g->map->height;
    uint32_t ms = realmrun_move_cost_table_max_step(costs, mt);
    size_t need = realmrun_path_scratch_bytes(cells, ms);
    void *buf = malloc(need);
    CHECK(buf != NULL);
    realmrun_path_scratch sc = { buf, need };

    realmrun_path_flood flood;
    CHECK(realmrun_path_flood_scratch(g->map, costs, mt, sx, sy, 0, &sc, &flood) == REALMRUN_OK);

    for (int ci = 0; ci < g->cities.count; ci++) {
        const realmrun_city *c = &g->cities.cities[ci];
        if (!is_target(c, side, allow_neutral, diplo)) continue;
        size_t len = 0;
        uint32_t cost = 0;
        realmrun_err e = realmrun_path_flood_route(&flood, c->x, c->y, cand, MAXPATH, &len, &cost);
        if (e != REALMRUN_OK) continue;
        if (best < 0 || cost < *pcost) {
            best = ci;
            *pcost = cost;
            *plen = len;
            memcpy(path, cand, len * sizeof(*path));
        }
    }
    free(buf);
    return best;
}

/* Run the old and new target search from every in-map start tile over the given
 * cost table / move type / allow_neutral / diplo, asserting the choice and route match. */
static void compare_all_starts(const realmrun_game *g, int side, int allow_neutral,
                               const realmrun_diplo_state *diplo,
                               const realmrun_move_cost_table *costs, realmrun_move_type mt)
{
    unsigned W = g->map->width, H = g->map->height;
    for (unsigned y = 0; y < H; y++) {
        for (unsigned x = 0; x < W; x++) {
            /* Skip starts standing on an impassable tile: the AI never does. */
            if (realmrun_move_tile_cost(costs, mt, g->map, x, y) == REALMRUN_COST_IMPASSABLE)
                continue;
            realmrun_point rp[MAXPATH], fp[MAXPATH];
            size_t rl = 0, fl = 0;
            uint32_t rc = 0, fc = 0;
            int rt = ref_nearest(g, side, allow_neutral, diplo, costs, mt, x, y, rp, &rl, &rc);
            int ft = flood_nearest(g, side, allow_neutral, diplo, costs, mt, x, y, fp, &fl, &fc);
            CHECK(rt == ft);
            CHECK(rc == fc);
            CHECK(rl == fl);
            if (rt >= 0)
                CHECK(memcmp(rp, fp, rl * sizeof(rp[0])) == 0);
        }
    }
}

/* ------------------------------------------------------------------ */
/* Check 1: old per-target search == new flood, on several maps.        */
/* ------------------------------------------------------------------ */
static void test_onesearch_matches_per_target(void)
{
    realmrun_move_cost_table neutral, wall;
    realmrun_move_cost_table_neutral(&neutral);
    build_wall_table(&wall);

    /* Map A: open 8x8, mixed-owner cities (neutral + both players). */
    {
        char dir[1024];
        const city_spec cs[] = {
            {"Aaa", 1, 1, 10, "foot",  1},
            {"Bbb", 6, 6, 20, "rider", 2},
            {"Ccc", 3, 5, 5,  "foot",  REALMRUN_SIDE_NEUTRAL},
            {"Ddd", 7, 0, 5,  "foot",  REALMRUN_SIDE_NEUTRAL},
        };
        const int active[] = {1, 2};
        realmrun_scenario *scn = open_fixture(dir, 8, 8, 8, NULL, cs, 4, active, 2);
        if (scn) {
            realmrun_game *g = calloc(1, sizeof(*g));
            realmrun_game_config cfg = base_cfg();
            CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);
            realmrun_diplo_state peace_diplo, war_diplo;
            realmrun_diplo_init(&peace_diplo, g->side_count);
            realmrun_diplo_init(&war_diplo, g->side_count);
            realmrun_diplo_declare_war(&war_diplo, 1, 2);
            for (int allow_neutral = 0; allow_neutral <= 1; allow_neutral++) {
                for (int s = 1; s <= 2; s++) {
                    compare_all_starts(g, s, allow_neutral, NULL, &neutral, REALMRUN_MOVE_LAND);
                    compare_all_starts(g, s, allow_neutral, NULL, &neutral, REALMRUN_MOVE_FLYING);
                    compare_all_starts(g, s, allow_neutral, &peace_diplo, &neutral, REALMRUN_MOVE_LAND);
                    compare_all_starts(g, s, allow_neutral, &war_diplo, &neutral, REALMRUN_MOVE_LAND);
                }
            }
            realmrun_game_free(g);
            free(g);
            realmrun_scenario_close(scn);
        }
        cleanup_fixture(dir);
    }

    /* Map B: 6x5 with a wall column (gap at the bottom) — detours and one
     * fully-blocked region, so some targets are unreachable from some starts. */
    {
        char dir[1024];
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
            {"Far",  5, 0, 5,  "foot", 2},
        };
        const int active[] = {1, 2};
        realmrun_scenario *scn = open_fixture(dir, 6, 5, 8, CLS, cs, 3, active, 2);
        if (scn) {
            realmrun_game *g = calloc(1, sizeof(*g));
            realmrun_game_config cfg = base_cfg();
            CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);
            for (int allow_neutral = 0; allow_neutral <= 1; allow_neutral++)
                for (int s = 1; s <= 2; s++) {
                    compare_all_starts(g, s, allow_neutral, NULL, &wall, REALMRUN_MOVE_LAND);
                    /* Flying ignores walls (class 2 passable): different topology. */
                    compare_all_starts(g, s, allow_neutral, NULL, &neutral, REALMRUN_MOVE_FLYING);
                }
            realmrun_game_free(g);
            free(g);
            realmrun_scenario_close(scn);
        }
        cleanup_fixture(dir);
    }

    /* Map C: fully split map (solid wall, no gap) — targets across the wall are
     * unreachable to land (both searches must agree on -1). */
    {
        char dir[1024];
        static const uint8_t CLS[3 * 5] = {
            0,0,2,0,0,
            0,0,2,0,0,
            0,0,2,0,0,
        };
        const city_spec cs[] = {
            {"West", 0, 1, 10, "foot", 1},
            {"East", 4, 1, 5,  "foot", REALMRUN_SIDE_NEUTRAL},
        };
        const int active[] = {1};
        realmrun_scenario *scn = open_fixture(dir, 5, 3, 8, CLS, cs, 2, active, 1);
        if (scn) {
            realmrun_game *g = calloc(1, sizeof(*g));
            realmrun_game_config cfg = base_cfg();
            CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);
            compare_all_starts(g, 1, 0, NULL, &wall, REALMRUN_MOVE_LAND);
            compare_all_starts(g, 1, 1, NULL, &wall, REALMRUN_MOVE_LAND);
            realmrun_game_free(g);
            free(g);
            realmrun_scenario_close(scn);
        }
        cleanup_fixture(dir);
    }
}

/* ------------------------------------------------------------------ */
/* Check 2: full-game per-turn action log is identical whether the real */
/* engine runs through the allocating finder or a caller scratch.       */
/* ------------------------------------------------------------------ */

typedef struct { int prod, moved, cap, blocked, atk, cur; } turn_log;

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

/* Play a k-step AI-vs-AI game, logging each turn's report. use_scratch picks the
 * heap-free path (caller scratch) vs the allocating finder. Returns the save blob
 * and the per-turn log. */
static uint8_t *play_game(const realmrun_scenario *scn, int k, int difficulty, int use_scratch,
                          turn_log *log, int *nlog, size_t *out_len)
{
    realmrun_game *g = calloc(1, sizeof(*g));
    realmrun_game_config cfg = base_cfg();
    CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);

    spawn_land_army(g, 1, 1, 2, 2, 3);
    spawn_land_army(g, 2, 6, 5, 2, 3);

    realmrun_path_scratch sc = { NULL, 0 };
    void *buf = NULL;
    if (use_scratch && g->map) {
        realmrun_move_cost_table neutral;
        realmrun_move_cost_table_neutral(&neutral);
        uint32_t ms = 0;
        for (int mt = 0; mt < REALMRUN_MOVE_TYPE_COUNT; mt++) {
            uint32_t v = realmrun_move_cost_table_max_step(&neutral, (realmrun_move_type)mt);
            if (v > ms) ms = v;
        }
        size_t cells = (size_t)g->map->width * g->map->height;
        size_t need = realmrun_path_scratch_bytes(cells, ms);
        buf = malloc(need);
        CHECK(buf != NULL);
        sc.buf = buf; sc.size = need;
    }

    *nlog = 0;
    int winner = -1;
    for (int step = 0; step < k && winner < 0 && g->current >= 0; step++) {
        realmrun_game_begin_turn(g);
        int side = g->current;
        realmrun_ai_config ai = {difficulty, NULL, use_scratch ? &sc : NULL, NULL, NULL, NULL};
        realmrun_ai_report rep;
        memset(&rep, 0, sizeof(rep));
        realmrun_ai_take_turn(g, side, &ai, &g->rng, &rep);
        turn_log *l = &log[*nlog];
        l->prod = rep.production_selected;
        l->moved = rep.stacks_moved;
        l->cap = rep.cities_captured;
        l->blocked = rep.blocked;
        l->atk = rep.attacks;
        l->cur = side;
        (*nlog)++;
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

static void run_log_case(unsigned W, unsigned H, const uint8_t *cls,
                         const city_spec *cs, int ncities, const int *active, int nactive,
                         int turns, int difficulty)
{
    char dir[1024];
    realmrun_scenario *scn = open_fixture(dir, W, H, 8, cls, cs, ncities, active, nactive);
    if (scn) {
        turn_log la[64], lb[64];
        int na = 0, nb = 0;
        size_t llen = 0, slen = 0;
        uint8_t *alloc_blob = play_game(scn, turns, difficulty, 0, la, &na, &llen);
        uint8_t *scr_blob   = play_game(scn, turns, difficulty, 1, lb, &nb, &slen);
        CHECK(na == nb);
        CHECK(na <= 64);
        CHECK(memcmp(la, lb, (size_t)na * sizeof(turn_log)) == 0);
        CHECK(llen == slen && memcmp(alloc_blob, scr_blob, llen) == 0);
        free(alloc_blob);
        free(scr_blob);
        realmrun_scenario_close(scn);
    }
    cleanup_fixture(dir);
}

static void test_onesearch_full_game_log(void)
{
    /* Open board, neutral + enemy cities: production, movement, capture, attacks. */
    const city_spec cs1[] = {
        {"Aaa", 1, 1, 10, "foot",  1},
        {"Bbb", 6, 6, 20, "rider", 2},
        {"Nez", 3, 3, 5,  "foot",  REALMRUN_SIDE_NEUTRAL},
        {"Nzw", 0, 7, 5,  "foot",  REALMRUN_SIDE_NEUTRAL},
    };
    const int act[] = {1, 2};
    for (int d = REALMRUN_AI_DIFFICULTY_MIN; d <= REALMRUN_AI_DIFFICULTY_MAX; d++)
        run_log_case(8, 8, NULL, cs1, 4, act, 2, 24, d);

    /* A second, differently-shaped board (the engine runs on neutral placeholder
     * costs here, so class-2 tiles are passable — wall detours are covered by
     * check 1; this just varies the city layout for the determinism log). */
    static const uint8_t CLS[8 * 8] = {
        0,0,0,2,0,0,0,0,
        0,0,0,2,0,0,0,0,
        0,0,0,2,0,0,0,0,
        0,0,0,2,0,0,0,0,
        0,0,0,2,0,0,0,0,
        0,0,0,0,0,0,0,0,
        0,0,0,2,0,0,0,0,
        0,0,0,2,0,0,0,0,
    };
    const city_spec cs2[] = {
        {"Aaa", 0, 0, 10, "foot",  1},
        {"Bbb", 7, 7, 20, "rider", 2},
        {"Nez", 5, 1, 5,  "foot",  REALMRUN_SIDE_NEUTRAL},
    };
    for (int d = REALMRUN_AI_DIFFICULTY_MIN; d <= REALMRUN_AI_DIFFICULTY_MAX; d++)
        run_log_case(8, 8, CLS, cs2, 3, act, 2, 24, d);
}

int main(void)
{
    test_onesearch_matches_per_target();
    test_onesearch_full_game_log();
    TEST_EXIT();
}
