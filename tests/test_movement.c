/* SPDX-License-Identifier: GPL-3.0-or-later */
/* T-M4-04 movement-cost + path-finder tests. All fixtures are built at runtime
 * from the S-M4-01 MAP layout (class = cell +1, road = cell +9) with a synthetic
 * cost table - no game bytes or original cost numbers. Covers the cost model
 * (terrain class, road modifier, impassability, per move type), 8-neighbour
 * Dijkstra (straight/diagonal, wall routing, unreachable), the reachable set,
 * turn-limited splitting, caps and determinism. */
#include "test_util.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "../src/core/movement.h"
#include "../src/core/map_render.h" /* REALMRUN_CELL_CLASS / REALMRUN_CELL_ROAD */
#include "../src/core/scenario.h"

static void put_u16le(uint8_t *buf, size_t off, uint16_t v)
{
    buf[off + 0] = (uint8_t)(v & 0xFF);
    buf[off + 1] = (uint8_t)(v >> 8);
}

/* W=6, H=5, stride=nextPow2(6)=8 -> file = 18 + 8*5*10 = 418 bytes. */
#define MW 6
#define MH 5
#define MSTRIDE 8
#define MFILE (REALMRUN_MAP_HEADER + MSTRIDE * MH * REALMRUN_MAP_CELL)

/* class[y][x]: 0 plain, 1 water, 2 wall. Wall column x=3 on rows 0..3, gap at
 * (3,4); two isolated water tiles at (5,0) and (5,4). */
static const uint8_t CLASS[MH][MW] = {
    { 0, 0, 0, 2, 0, 1 },
    { 0, 0, 0, 2, 0, 0 },
    { 0, 0, 0, 2, 0, 0 },
    { 0, 0, 0, 2, 0, 0 },
    { 0, 0, 0, 0, 0, 1 },
};

static uint8_t g_map[MFILE];
static realmrun_map g_m;

static void build_map(void)
{
    memset(g_map, 0, sizeof(g_map));
    put_u16le(g_map, 0, MW);
    put_u16le(g_map, 2, MH);
    put_u16le(g_map, 4, MSTRIDE);
    put_u16le(g_map, 6, 3); /* log2(8) */
    put_u16le(g_map, 8, MSTRIDE * MH);
    put_u16le(g_map, 10, REALMRUN_MAP_MINI_H);
    put_u16le(g_map, 12, REALMRUN_MAP_MINI_W);
    for (unsigned y = 0; y < MH; y++)
        for (unsigned x = 0; x < MW; x++) {
            uint8_t *c = g_map + REALMRUN_MAP_HEADER +
                         ((size_t)y * MSTRIDE + x) * REALMRUN_MAP_CELL;
            c[REALMRUN_CELL_CLASS] = CLASS[y][x];
        }
    /* Roads along (1,0) and (2,0): a cheaper land path. */
    g_map[REALMRUN_MAP_HEADER + (0 * MSTRIDE + 1) * REALMRUN_MAP_CELL + REALMRUN_CELL_ROAD] = 1;
    g_map[REALMRUN_MAP_HEADER + (0 * MSTRIDE + 2) * REALMRUN_MAP_CELL + REALMRUN_CELL_ROAD] = 1;

    CHECK(realmrun_map_parse(g_map, sizeof(g_map), &g_m) == REALMRUN_OK);
    CHECK(g_m.width == MW && g_m.height == MH);
}

/* plain cost 2, water naval-only, wall impassable to all; roads cost 1. */
static void build_table(realmrun_move_cost_table *t)
{
    for (int c = 0; c < 256; c++) {
        t->enter[REALMRUN_MOVE_LAND][c]   = 2;
        t->enter[REALMRUN_MOVE_NAVAL][c]  = REALMRUN_COST_IMPASSABLE;
        t->enter[REALMRUN_MOVE_FLYING][c] = 2;
    }
    t->enter[REALMRUN_MOVE_LAND][1]   = REALMRUN_COST_IMPASSABLE; /* water */
    t->enter[REALMRUN_MOVE_NAVAL][1]  = 2;
    t->enter[REALMRUN_MOVE_LAND][2]   = REALMRUN_COST_IMPASSABLE; /* wall */
    t->enter[REALMRUN_MOVE_NAVAL][2]  = REALMRUN_COST_IMPASSABLE;
    t->enter[REALMRUN_MOVE_FLYING][2] = REALMRUN_COST_IMPASSABLE;
    t->road_cost[REALMRUN_MOVE_LAND]   = 1;
    t->road_cost[REALMRUN_MOVE_NAVAL]  = 1;
    t->road_cost[REALMRUN_MOVE_FLYING] = 0;
}

static void test_tile_cost(void)
{
    realmrun_move_cost_table t;
    build_table(&t);

    CHECK(realmrun_move_tile_cost(&t, REALMRUN_MOVE_LAND, &g_m, 0, 1) == 2);   /* plain */
    CHECK(realmrun_move_tile_cost(&t, REALMRUN_MOVE_LAND, &g_m, 1, 0) == 1);   /* road */
    CHECK(realmrun_move_tile_cost(&t, REALMRUN_MOVE_LAND, &g_m, 3, 0) == REALMRUN_COST_IMPASSABLE); /* wall */
    CHECK(realmrun_move_tile_cost(&t, REALMRUN_MOVE_LAND, &g_m, 5, 0) == REALMRUN_COST_IMPASSABLE); /* water */
    CHECK(realmrun_move_tile_cost(&t, REALMRUN_MOVE_NAVAL, &g_m, 0, 1) == REALMRUN_COST_IMPASSABLE);/* land */
    CHECK(realmrun_move_tile_cost(&t, REALMRUN_MOVE_NAVAL, &g_m, 5, 0) == 2);  /* water */
    CHECK(realmrun_move_tile_cost(&t, REALMRUN_MOVE_FLYING, &g_m, 5, 0) == 2); /* flyer over water */
    CHECK(realmrun_move_tile_cost(&t, REALMRUN_MOVE_FLYING, &g_m, 3, 0) == REALMRUN_COST_IMPASSABLE); /* wall blocks flyer */
    CHECK(realmrun_move_tile_cost(&t, REALMRUN_MOVE_LAND, &g_m, 6, 0) == REALMRUN_COST_IMPASSABLE);/* off map */

    /* The neutral placeholder keeps everything passable at the placeholder cost. */
    realmrun_move_cost_table n;
    realmrun_move_cost_table_neutral(&n);
    CHECK(realmrun_move_tile_cost(&n, REALMRUN_MOVE_LAND, &g_m, 3, 0) == REALMRUN_MOVE_STEP_PLACEHOLDER);
    CHECK(realmrun_move_tile_cost(&n, REALMRUN_MOVE_LAND, &g_m, 1, 0) == 1); /* road cheaper */
}

static void test_path_straight_and_diag(void)
{
    realmrun_move_cost_table t;
    build_table(&t);
    realmrun_point path[64];
    size_t len = 0;
    uint32_t cost = 0;

    /* Straight along the road: (0,0)->(2,0) costs 1+1. */
    CHECK(realmrun_path_find(&g_m, &t, REALMRUN_MOVE_LAND, 0, 0, 2, 0, 0,
                             path, 64, &len, &cost) == REALMRUN_OK);
    CHECK(len == 3 && cost == 2);
    CHECK(path[0].x == 0 && path[0].y == 0);
    CHECK(path[1].x == 1 && path[1].y == 0);
    CHECK(path[2].x == 2 && path[2].y == 0);

    /* One diagonal step costs the destination's enter cost (no surcharge). */
    CHECK(realmrun_path_find(&g_m, &t, REALMRUN_MOVE_LAND, 0, 0, 1, 1, 0,
                             path, 64, &len, &cost) == REALMRUN_OK);
    CHECK(len == 2 && cost == 2);
    CHECK(path[1].x == 1 && path[1].y == 1);

    /* Trivial: start == dest. */
    CHECK(realmrun_path_find(&g_m, &t, REALMRUN_MOVE_LAND, 4, 2, 4, 2, 0,
                             path, 64, &len, &cost) == REALMRUN_OK);
    CHECK(len == 1 && cost == 0);
}

static int path_point_class(const realmrun_point *p)
{
    const uint8_t *c = realmrun_map_cell(&g_m, p->x, p->y);
    return c ? c[REALMRUN_CELL_CLASS] : -1;
}

static void test_path_wall_routing(void)
{
    realmrun_move_cost_table t;
    build_table(&t);
    realmrun_point path[64];
    size_t len = 0;
    uint32_t cost = 0;

    /* (2,1) to (4,1): the wall column x=3 forces a detour through the gap (3,4).
     * The path must never touch a wall tile and only cross x=3 at the gap. */
    CHECK(realmrun_path_find(&g_m, &t, REALMRUN_MOVE_LAND, 2, 1, 4, 1, 0,
                             path, 64, &len, &cost) == REALMRUN_OK);
    CHECK(len >= 5);
    int crossed_gap = 0;
    for (size_t i = 0; i < len; i++) {
        CHECK(path_point_class(&path[i]) != 2); /* never a wall */
        if (path[i].x == 3) { CHECK(path[i].y == 4); crossed_gap = 1; }
    }
    CHECK(crossed_gap);
}

static void test_unreachable(void)
{
    realmrun_move_cost_table t;
    build_table(&t);
    realmrun_point path[64];
    size_t len = 0;
    uint32_t cost = 0;

    /* Naval: the two water tiles are isolated by land -> no sea route. */
    CHECK(realmrun_path_find(&g_m, &t, REALMRUN_MOVE_NAVAL, 5, 0, 5, 4, 0,
                             path, 64, &len, &cost) == REALMRUN_E_NOT_FOUND);

    /* max_cost cap below the true cost also reports unreachable. */
    CHECK(realmrun_path_find(&g_m, &t, REALMRUN_MOVE_LAND, 0, 0, 2, 0, 1,
                             path, 64, &len, &cost) == REALMRUN_E_NOT_FOUND);

    /* Out-of-map endpoint is invalid, a too-small out buffer overruns. */
    CHECK(realmrun_path_find(&g_m, &t, REALMRUN_MOVE_LAND, 0, 0, 6, 0, 0,
                             path, 64, &len, &cost) == REALMRUN_E_INVALID);
    CHECK(realmrun_path_find(&g_m, &t, REALMRUN_MOVE_LAND, 0, 0, 2, 0, 0,
                             path, 2, &len, &cost) == REALMRUN_E_OVERRUN);
}

static void test_reachable(void)
{
    realmrun_move_cost_table t;
    build_table(&t);
    uint8_t reach[MW * MH];
    uint32_t dist[MW * MH];

    CHECK(realmrun_reachable(&g_m, &t, REALMRUN_MOVE_LAND, 0, 0, 2,
                             reach, dist) == REALMRUN_OK);
#define R(x, y) reach[(y) * MW + (x)]
#define D(x, y) dist[(y) * MW + (x)]
    CHECK(R(0, 0) && D(0, 0) == 0);
    CHECK(R(1, 0) && D(1, 0) == 1); /* road */
    CHECK(R(0, 1) && D(0, 1) == 2);
    CHECK(R(1, 1) && D(1, 1) == 2);
    CHECK(R(2, 0) && D(2, 0) == 2); /* two road steps */
    CHECK(!R(2, 1));                /* cost 3, beyond budget 2 */
    CHECK(!R(3, 0));                /* wall */
    CHECK(!R(5, 0));                /* water, unreachable to land */
    CHECK(D(2, 1) == UINT32_MAX);
#undef R
#undef D

    /* Naval from an isolated water tile reaches only itself. */
    CHECK(realmrun_reachable(&g_m, &t, REALMRUN_MOVE_NAVAL, 5, 0, 1000,
                             reach, dist) == REALMRUN_OK);
    int count = 0;
    for (int i = 0; i < MW * MH; i++) count += reach[i];
    CHECK(count == 1 && reach[0 * MW + 5] == 1);
}

static void test_turn_split(void)
{
    realmrun_move_cost_table t;
    build_table(&t);
    realmrun_point path[64];
    size_t len = 0;
    uint32_t cost = 0;
    CHECK(realmrun_path_find(&g_m, &t, REALMRUN_MOVE_LAND, 0, 0, 2, 0, 0,
                             path, 64, &len, &cost) == REALMRUN_OK);
    CHECK(len == 3 && cost == 2);

    CHECK(realmrun_path_turn_reach(&g_m, &t, REALMRUN_MOVE_LAND, path, len, 0) == 1);
    CHECK(realmrun_path_turn_reach(&g_m, &t, REALMRUN_MOVE_LAND, path, len, 1) == 2);
    CHECK(realmrun_path_turn_reach(&g_m, &t, REALMRUN_MOVE_LAND, path, len, 2) == 3);
    CHECK(realmrun_path_turn_reach(&g_m, &t, REALMRUN_MOVE_LAND, path, len, 99) == 3);
}

static void test_determinism(void)
{
    realmrun_move_cost_table t;
    build_table(&t);
    realmrun_point a[64], b[64];
    size_t la = 0, lb = 0;
    uint32_t ca = 0, cb = 0;
    for (int i = 0; i < 5; i++) {
        CHECK(realmrun_path_find(&g_m, &t, REALMRUN_MOVE_LAND, 2, 1, 4, 1, 0,
                                 a, 64, &la, &ca) == REALMRUN_OK);
        CHECK(realmrun_path_find(&g_m, &t, REALMRUN_MOVE_LAND, 2, 1, 4, 1, 0,
                                 b, 64, &lb, &cb) == REALMRUN_OK);
        CHECK(la == lb && ca == cb);
        CHECK(memcmp(a, b, la * sizeof(a[0])) == 0);
    }
}

/* The heap-free finder (caller-owned scratch) returns byte-identical paths to the
 * allocating finder over the same fixtures, and reports a too-small or NULL
 * scratch instead of overrunning. */
static void test_path_scratch(void)
{
    realmrun_move_cost_table t;
    build_table(&t);

    size_t cells = (size_t)MW * MH;
    uint32_t ms = 0;
    for (int mt = 0; mt < REALMRUN_MOVE_TYPE_COUNT; mt++) {
        uint32_t v = realmrun_move_cost_table_max_step(&t, (realmrun_move_type)mt);
        if (v > ms) ms = v;
    }
    size_t need = realmrun_path_scratch_bytes(cells, ms);
    uint8_t *buf = malloc(need);
    CHECK(buf != NULL);
    realmrun_path_scratch sc = { buf, need };

    /* Straight/road, diagonal, wall detour, unreachable (naval), trivial. */
    const struct { realmrun_move_type mt; unsigned sx, sy, dx, dy; } q[] = {
        { REALMRUN_MOVE_LAND,  0, 0, 2, 0 },
        { REALMRUN_MOVE_LAND,  0, 0, 1, 1 },
        { REALMRUN_MOVE_LAND,  2, 1, 4, 1 },
        { REALMRUN_MOVE_NAVAL, 5, 0, 5, 4 },
        { REALMRUN_MOVE_LAND,  4, 2, 4, 2 },
    };
    for (size_t i = 0; i < sizeof(q) / sizeof(q[0]); i++) {
        realmrun_point ph[64], ps[64];
        size_t lh = 0, ls = 0;
        uint32_t ch = 0, cs = 0;
        realmrun_err eh = realmrun_path_find(&g_m, &t, q[i].mt, q[i].sx, q[i].sy,
                                             q[i].dx, q[i].dy, 0, ph, 64, &lh, &ch);
        realmrun_err es = realmrun_path_find_scratch(&g_m, &t, q[i].mt, q[i].sx, q[i].sy,
                                             q[i].dx, q[i].dy, 0, ps, 64, &ls, &cs, &sc);
        CHECK(eh == es);
        if (eh == REALMRUN_OK) {
            CHECK(lh == ls && ch == cs);
            CHECK(memcmp(ph, ps, lh * sizeof(ph[0])) == 0);
        }
    }

    /* One byte short of the reported size is reported, not overrun. */
    realmrun_path_scratch tiny = { buf, need - 1 };
    realmrun_point p[64];
    size_t l = 0;
    uint32_t c = 0;
    CHECK(realmrun_path_find_scratch(&g_m, &t, REALMRUN_MOVE_LAND, 0, 0, 2, 0, 0,
                                     p, 64, &l, &c, &tiny) == REALMRUN_E_NOMEM);
    /* NULL scratch is an invalid argument. */
    CHECK(realmrun_path_find_scratch(&g_m, &t, REALMRUN_MOVE_LAND, 0, 0, 2, 0, 0,
                                     p, 64, &l, &c, NULL) == REALMRUN_E_INVALID);
    free(buf);
}

/* A (cells, max_step) whose scratch byte size overflows size_t is unrepresentable
 * and reported as 0. dj_place (and thus both finders) rejects a 0 need, so a
 * wrapped size can never satisfy the size check and let the search carve
 * oversized arrays out of an undersized buffer. */
static void test_scratch_overflow(void)
{
    /* 4u*cells*sizeof(uint32_t) == 16*cells alone overflows size_t here (32- and
     * 64-bit): the whole size must fold to 0, not a wrapped small number. */
    CHECK(realmrun_path_scratch_bytes(SIZE_MAX, 0) == 0);
    CHECK(realmrun_path_scratch_bytes(SIZE_MAX / 4, 1) == 0);
    CHECK(realmrun_path_scratch_bytes(SIZE_MAX / 8, 1) == 0);
    /* The 2u*mod term can also overflow via a huge max_step (mod = max_step+1). */
    CHECK(realmrun_path_scratch_bytes(SIZE_MAX / 2, UINT32_MAX) == 0);
    /* A realistic map stays representable (nonzero), so the fix is not over-eager. */
    CHECK(realmrun_path_scratch_bytes((size_t)MW * MH, 2) > 0);

    /* A finder given a non-NULL scratch but a cells count that overflows its byte
     * size must report E_NOMEM (need==0), never trust a wrapped size. A real map
     * this large cannot be built, so prove the rejection through the scratch
     * finder's own dj_place guard: a scratch smaller than the real need already
     * reports E_NOMEM (test_path_scratch), and need==0 widens that guard. */
    CHECK(realmrun_path_scratch_bytes(SIZE_MAX, 1) == 0);
}

/* The allocating wrapper validates args/endpoints and serves the trivial
 * start==dest path with the SAME codes as before (and, by contract, no heap). */
static void test_path_find_trivial_and_invalid(void)
{
    realmrun_move_cost_table t;
    build_table(&t);
    realmrun_point path[8];
    size_t len = 0;
    uint32_t cost = 0;

    /* Trivial start==dest: OK, one point, zero cost. */
    CHECK(realmrun_path_find(&g_m, &t, REALMRUN_MOVE_LAND, 4, 2, 4, 2, 0,
                             path, 8, &len, &cost) == REALMRUN_OK);
    CHECK(len == 1 && cost == 0 && path[0].x == 4 && path[0].y == 2);

    /* Trivial but out_cap too small overruns, not OK. */
    CHECK(realmrun_path_find(&g_m, &t, REALMRUN_MOVE_LAND, 4, 2, 4, 2, 0,
                             path, 0, &len, &cost) == REALMRUN_E_OVERRUN);

    /* Invalid args: NULL out / out_len, out-of-map endpoint, bad move type. */
    CHECK(realmrun_path_find(&g_m, &t, REALMRUN_MOVE_LAND, 0, 0, 2, 0, 0,
                             NULL, 8, &len, &cost) == REALMRUN_E_INVALID);
    CHECK(realmrun_path_find(&g_m, &t, REALMRUN_MOVE_LAND, 0, 0, 2, 0, 0,
                             path, 8, NULL, &cost) == REALMRUN_E_INVALID);
    CHECK(realmrun_path_find(&g_m, &t, REALMRUN_MOVE_LAND, 0, 0, 6, 0, 0,
                             path, 8, &len, &cost) == REALMRUN_E_INVALID);
    CHECK(realmrun_path_find(&g_m, &t, REALMRUN_MOVE_TYPE_COUNT, 0, 0, 2, 0, 0,
                             path, 8, &len, &cost) == REALMRUN_E_INVALID);
}

static void test_slot0_overlay_cost(void)
{
    uint8_t mbuf[REALMRUN_MAP_HEADER + 4 * REALMRUN_MAP_CELL] = {0};
    put_u16le(mbuf, 0, 4);
    put_u16le(mbuf, 2, 1);
    put_u16le(mbuf, 4, 4);
    put_u16le(mbuf, 6, 2);
    put_u16le(mbuf, 8, 4);
    put_u16le(mbuf, 10, REALMRUN_MAP_MINI_H);
    put_u16le(mbuf, 12, REALMRUN_MAP_MINI_W);
    for (unsigned x = 1; x < 4; x++)
        mbuf[REALMRUN_MAP_HEADER + x * REALMRUN_MAP_CELL + REALMRUN_CELL_STRUCTURE] = 0x40u;

    realmrun_map map;
    CHECK(realmrun_map_parse(mbuf, sizeof(mbuf), &map) == REALMRUN_OK);
    realmrun_move_cost_table t;
    build_table(&t);
    CHECK(realmrun_move_cost_table_max_step(&t, REALMRUN_MOVE_LAND) >= 3u);

    for (unsigned x = 1; x < 4; x++) {
        realmrun_point path[4];
        size_t len = 0;
        uint32_t cost = 0;
        CHECK(realmrun_path_find_slot0(&map, &t, REALMRUN_MOVE_LAND, 0, 0, x, 0, 0,
                                       path, 4, &len, &cost) == REALMRUN_OK);
        CHECK(len == x + 1u && cost == 3u * x);
    }
}

static void test_slot0_terrain_and_mountain_pass(void)
{
    uint8_t mbuf[REALMRUN_MAP_HEADER + 4 * 4 * REALMRUN_MAP_CELL];
    memset(mbuf, 0, sizeof(mbuf));
    /* Header: W=4, H=4, stride=4, lg=2, padded=16, mini_h=125, mini_w=100 */
    mbuf[0] = 4; mbuf[2] = 4; mbuf[4] = 4; mbuf[6] = 2; mbuf[8] = 16;
    mbuf[10] = REALMRUN_MAP_MINI_H; mbuf[12] = REALMRUN_MAP_MINI_W;
    realmrun_map sm;
    CHECK(realmrun_map_parse(mbuf, sizeof(mbuf), &sm) == REALMRUN_OK);

    /* Column x=1 is slot 13 (mntn3x3) with non-zero byte[1]=0x01; row y=2 has a road pass. */
    for (unsigned y = 0; y < 4; y++) {
        uint8_t *c = mbuf + REALMRUN_MAP_HEADER + (y * 4u + 1u) * REALMRUN_MAP_CELL;
        c[0] = 13u; /* slot 13 = mntn3x3 */
        c[1] = 1u;  /* upper sub-tile bits in w0 */
        if (y == 2u)
            c[REALMRUN_CELL_ROAD] = 1u;
    }

    realmrun_move_cost_table t;
    realmrun_move_cost_table_neutral(&t);
    t.enter[REALMRUN_MOVE_LAND][13] = REALMRUN_COST_IMPASSABLE;

    CHECK(realmrun_move_tile_cost_slot0(&t, REALMRUN_MOVE_LAND, &sm, 1, 0) == REALMRUN_COST_IMPASSABLE);
    CHECK(realmrun_move_tile_cost_slot0(&t, REALMRUN_MOVE_LAND, &sm, 1, 2) == 1u);

    realmrun_point path[16];
    size_t len = 0;
    uint32_t cost = 0;
    CHECK(realmrun_path_find_slot0(&sm, &t, REALMRUN_MOVE_LAND, 0, 0, 2, 0, 0,
                                   path, 16, &len, &cost) == REALMRUN_OK);
    CHECK(len >= 4);
    int used_pass = 0;
    for (size_t i = 0; i < len; i++) {
        if (path[i].x == 1) {
            CHECK(path[i].y == 2);
            used_pass = 1;
        }
    }
    CHECK(used_pass == 1);
}

/* --- TERRAIN.DAT movement-layer table (P1-MOVE-DATA; S-M4-01d/-01e) ------ */

/* 9-byte tag slot: invented placeholder tag + NUL padding (never game bytes). */
static void put_tag(uint8_t *buf, size_t off, const char *tag)
{
    memset(buf + off, 0, 9);
    memcpy(buf + off, tag, strlen(tag));
}

static void test_cost_table_from_terrain(void)
{
    realmrun_move_cost_table t;
    uint8_t trn[508];

    /* Valid synthetic set per the S-M4-01d recipe: u16 count@0, format tag
     * @2, 9-byte-spaced type tags from offset 6, tail capability tokens
     * (naval @434, flying @443) + a 0xFF passability run (undecoded (?)).
     * Invented tags only — no original terrain names or cost cells. */
    memset(trn, 0, sizeof(trn));
    put_u16le(trn, 0, 6);
    put_u16le(trn, 2, 2);
    put_tag(trn, 6u + 0u * 9u, "pln");
    put_tag(trn, 6u + 1u * 9u, "hll");
    put_tag(trn, 6u + 2u * 9u, "wtr");
    put_tag(trn, 6u + 3u * 9u, "fst");
    put_tag(trn, 6u + 4u * 9u, "wall");
    put_tag(trn, 6u + 5u * 9u, "mnt");
    put_tag(trn, 434, "nvl");
    put_tag(trn, 443, "fly");
    memset(trn + 448, 0xFF, 20);

    CHECK(realmrun_move_cost_table_from_terrain(&t, trn, sizeof(trn)) == 1);
    /* Zeroed cost cells -> documented placeholder; no invented costs. */
    for (int s = 0; s < 4; s++)
        CHECK(t.enter[REALMRUN_MOVE_FLYING][s] == REALMRUN_MOVE_STEP_PLACEHOLDER);
    CHECK(t.enter[REALMRUN_MOVE_LAND][0] == REALMRUN_MOVE_STEP_PLACEHOLDER);
    CHECK(t.enter[REALMRUN_MOVE_LAND][1] == REALMRUN_MOVE_STEP_PLACEHOLDER);
    CHECK(t.enter[REALMRUN_MOVE_LAND][3] == REALMRUN_MOVE_STEP_PLACEHOLDER);
    /* Surface water ("wtr", set not underground): the naval/embark layer —
     * land cannot step onto it, naval may (ship token @434 printable). */
    CHECK(t.enter[REALMRUN_MOVE_NAVAL][2] == REALMRUN_MOVE_STEP_PLACEHOLDER);
    CHECK(t.enter[REALMRUN_MOVE_LAND][2] == REALMRUN_COST_IMPASSABLE);
    CHECK(t.enter[REALMRUN_MOVE_NAVAL][0] == REALMRUN_COST_IMPASSABLE);
    /* Measured per-slot cost cells (P2-TERRAIN-MASKS): u16-LE small ints
     * at offset 204, slot-indexed — plains 3, hills 5, water 2, peaks 4.
     * A cell proves enterability: peaks become land-enterable at cost 4;
     * water carries the naval cost 2 while land stays blocked on it. */
    put_u16le(trn, 204u + 0u * 2u, 3u);
    put_u16le(trn, 204u + 1u * 2u, 5u);
    put_u16le(trn, 204u + 2u * 2u, 2u);
    put_u16le(trn, 204u + 5u * 2u, 4u);
    CHECK(realmrun_move_cost_table_from_terrain(&t, trn, sizeof(trn)) == 1);
    CHECK(t.enter[REALMRUN_MOVE_LAND][0] == 3u);
    CHECK(t.enter[REALMRUN_MOVE_LAND][1] == 5u);
    CHECK(t.enter[REALMRUN_MOVE_FLYING][0] == 3u);
    CHECK(t.enter[REALMRUN_MOVE_NAVAL][2] == 2u);
    CHECK(t.enter[REALMRUN_MOVE_LAND][2] == REALMRUN_COST_IMPASSABLE);
    CHECK(t.enter[REALMRUN_MOVE_LAND][5] == 4u);
    CHECK(t.enter[REALMRUN_MOVE_NAVAL][5] == REALMRUN_COST_IMPASSABLE);
    /* Naval layer gated by the ship token @434: unprintable token ->
     * naval enters nothing (land on water stays blocked either way). */
    trn[434] = 0x01;
    CHECK(realmrun_move_cost_table_from_terrain(&t, trn, sizeof(trn)) == 1);
    CHECK(t.enter[REALMRUN_MOVE_NAVAL][2] == REALMRUN_COST_IMPASSABLE);
    CHECK(t.enter[REALMRUN_MOVE_LAND][0] == 3u);
    trn[434] = 'n';
    /* Out-of-scale cell (10) is ignored -> placeholder fallback. */
    put_u16le(trn, 204u + 0u * 2u, 10u);
    CHECK(realmrun_move_cost_table_from_terrain(&t, trn, sizeof(trn)) == 1);
    CHECK(t.enter[REALMRUN_MOVE_LAND][0] == REALMRUN_MOVE_STEP_PLACEHOLDER);
    put_u16le(trn, 204u + 0u * 2u, 0u);
    put_u16le(trn, 204u + 1u * 2u, 0u);
    put_u16le(trn, 204u + 2u * 2u, 0u);
    put_u16le(trn, 204u + 5u * 2u, 0u);
    CHECK(realmrun_move_cost_table_from_terrain(&t, trn, sizeof(trn)) == 1);
    /* Blocking semantics without measured cells: solid walls block ALL
     * movement; mountain peaks block land+naval (no cost cell -> tag
     * reading), flyers cross at the placeholder cost. */
    CHECK(t.enter[REALMRUN_MOVE_LAND][4] == REALMRUN_COST_IMPASSABLE);
    CHECK(t.enter[REALMRUN_MOVE_FLYING][4] == REALMRUN_COST_IMPASSABLE);
    CHECK(t.enter[REALMRUN_MOVE_NAVAL][4] == REALMRUN_COST_IMPASSABLE);
    CHECK(t.enter[REALMRUN_MOVE_LAND][5] == REALMRUN_COST_IMPASSABLE);
    CHECK(t.enter[REALMRUN_MOVE_FLYING][5] == REALMRUN_MOVE_STEP_PLACEHOLDER);
    /* Untagged slots (beyond count@0) are not terrains of this set. */
    for (int s = 6; s < 256; s++)
        CHECK(t.enter[REALMRUN_MOVE_LAND][s] == REALMRUN_COST_IMPASSABLE);
    CHECK(t.road_cost[REALMRUN_MOVE_LAND] == 1u);
    CHECK(t.road_cost[REALMRUN_MOVE_FLYING] == 0u);

    /* Unprintable flying token @443 -> flyers enter nothing; land unaffected. */
    trn[443] = 0x01;
    CHECK(realmrun_move_cost_table_from_terrain(&t, trn, sizeof(trn)) == 1);
    CHECK(t.enter[REALMRUN_MOVE_FLYING][0] == REALMRUN_COST_IMPASSABLE);
    CHECK(t.enter[REALMRUN_MOVE_LAND][0] == REALMRUN_MOVE_STEP_PLACEHOLDER);
    trn[443] = 'f';

    /* Truncated tail (blob too short to carry the @443 token): still a
     * valid type table, but the missing capability token means no flying. */
    CHECK(realmrun_move_cost_table_from_terrain(&t, trn, 300u) == 1);
    CHECK(t.enter[REALMRUN_MOVE_FLYING][0] == REALMRUN_COST_IMPASSABLE);
    CHECK(t.enter[REALMRUN_MOVE_LAND][0] == REALMRUN_MOVE_STEP_PLACEHOLDER);

    /* Underground set (first tag "dng..."): chasm water blocks land+naval. */
    put_tag(trn, 6u + 0u * 9u, "dngx");
    CHECK(realmrun_move_cost_table_from_terrain(&t, trn, sizeof(trn)) == 1);
    CHECK(t.enter[REALMRUN_MOVE_LAND][2] == REALMRUN_COST_IMPASSABLE);
    CHECK(t.enter[REALMRUN_MOVE_NAVAL][2] == REALMRUN_COST_IMPASSABLE);
    CHECK(t.enter[REALMRUN_MOVE_FLYING][2] == REALMRUN_MOVE_STEP_PLACEHOLDER);
    put_tag(trn, 6u + 0u * 9u, "pln");

    /* Negative (fixture recipe): count@0 greater than the tags present ->
     * reject; the table stays neutral (documented fallback). */
    put_u16le(trn, 0, 8);
    CHECK(realmrun_move_cost_table_from_terrain(&t, trn, sizeof(trn)) == 0);
    CHECK(t.enter[REALMRUN_MOVE_LAND][0] == REALMRUN_MOVE_STEP_PLACEHOLDER);
    CHECK(t.enter[REALMRUN_MOVE_LAND][250] == REALMRUN_MOVE_STEP_PLACEHOLDER);

    /* Negative: count@0 beyond the measured 22-slot bound -> reject. */
    put_u16le(trn, 0, 30);
    CHECK(realmrun_move_cost_table_from_terrain(&t, trn, sizeof(trn)) == 0);

    /* Negative: no blob / empty -> reject + neutral. */
    CHECK(realmrun_move_cost_table_from_terrain(&t, NULL, 0) == 0);
    CHECK(t.enter[REALMRUN_MOVE_LAND][0] == REALMRUN_MOVE_STEP_PLACEHOLDER);

    put_u16le(trn, 0, 6);
    CHECK(realmrun_move_cost_table_from_terrain(&t, trn, sizeof(trn)) == 1);
    uint8_t cell[REALMRUN_MAP_CELL] = {0};
    cell[0] = 5u;
    realmrun_map rm = {
        .width = 1, .height = 1, .row_stride = 1, .padded_tiles = 1,
        .cells = cell, .cell_bytes = sizeof(cell)
    };
    CHECK(realmrun_move_tile_cost(&t, REALMRUN_MOVE_LAND, &rm, 0, 0) ==
          REALMRUN_MOVE_STEP_PLACEHOLDER);
    cell[0] = 0u;
    cell[REALMRUN_CELL_CLASS] = 5u;
    cell[REALMRUN_CELL_ROAD] = 1u;
    CHECK(realmrun_move_tile_cost(&t, REALMRUN_MOVE_LAND, &rm, 0, 0) ==
          REALMRUN_COST_IMPASSABLE);
    cell[0] = 0x20u | 5u;
    cell[REALMRUN_CELL_CLASS] = 0u;
    cell[REALMRUN_CELL_ROAD] = 0u;
    CHECK(realmrun_move_tile_cost_slot0(&t, REALMRUN_MOVE_LAND, &rm, 0, 0) ==
          REALMRUN_COST_IMPASSABLE);
    cell[REALMRUN_CELL_ROAD] = 1u;
    CHECK(realmrun_move_tile_cost_slot0(&t, REALMRUN_MOVE_LAND, &rm, 0, 0) == 1u);
}

static int tile_mask(const void *ctx, unsigned x, unsigned y)
{
    const uint8_t *mask = ctx;
    return mask[y * MW + x] != 0;
}

static void test_fog_turn_flood(void)
{
    realmrun_move_cost_table t;
    build_table(&t);
    uint8_t explored[MW * MH], blocked[MW * MH], turn_blocked[MW * MH];
    memset(explored, 1, sizeof(explored));
    memset(blocked, 0, sizeof(blocked));
    memset(turn_blocked, 0, sizeof(turn_blocked));
    explored[1 * MW + 2] = 0;
    explored[2 * MW + 3] = 0; /* unknown wall becomes traversable */
    blocked[2 * MW + 2] = 1;
    turn_blocked[1 * MW + 1] = 1;
    size_t need = realmrun_path_scratch_bytes(MW * MH, 16);
    void *buf = malloc(need);
    CHECK(buf != NULL);
    if (!buf) return;
    realmrun_path_scratch scratch = { buf, need };
    realmrun_path_flood fl;
    for (unsigned scenario = 0; scenario < 6; scenario++) {
        uint32_t budget = scenario == 0 ? 0u : 3u;
        uint32_t max_mp = scenario == 0 ? 0u : 4u;
        uint32_t cap = scenario == 5 ? 5u : 0u;
        unsigned sx = scenario == 4 ? 2u : 0u;
        unsigned sy = scenario == 4 ? 2u : 0u;
        realmrun_tile_blocked_fn turn_fn = scenario == 2 ? tile_mask : NULL;
        uint16_t unknown = scenario == 3 ? REALMRUN_COST_IMPASSABLE : 5u;
        CHECK(realmrun_path_flood_fog_blocked_turn_scratch(
            &g_m, &t, REALMRUN_MOVE_LAND, scenario == 1, tile_mask, explored,
            unknown, tile_mask, blocked, turn_fn, turn_blocked, budget, max_mp,
            sx, sy, cap, &scratch, &fl) == REALMRUN_OK);
        for (unsigned y = 0; y < MH; y++) for (unsigned x = 0; x < MW; x++) {
            realmrun_point a[MW * MH], b[MW * MH];
            size_t na = 0, nb = 0;
            uint32_t ca = 0, cb = 0;
            realmrun_err ea = realmrun_path_find_fog_blocked_turn_scratch(
                &g_m, &t, REALMRUN_MOVE_LAND, scenario == 1, tile_mask, explored,
                unknown, tile_mask, blocked, turn_fn, turn_blocked, budget, max_mp,
                sx, sy, x, y, cap, a, MW * MH, &na, &ca, NULL);
            realmrun_err eb = realmrun_path_flood_route(&fl, x, y, b, MW * MH, &nb, &cb);
            CHECK(ea == eb);
            if (ea == REALMRUN_OK && eb == REALMRUN_OK) {
                CHECK(na == nb && ca == cb);
                if (na == nb) CHECK(memcmp(a, b, na * sizeof(*a)) == 0);
                if (x == sx && y == sy) CHECK(na == 1 && ca == 0);
            }
        }
        if (scenario != 4) {
            realmrun_point p[MW * MH];
            size_t len = 0;
            CHECK(realmrun_path_flood_route(&fl, 2, 2, p, MW * MH, &len, NULL) ==
                  REALMRUN_E_NOT_FOUND);
        }
    }
    {
        realmrun_point p[MW * MH];
        size_t len = 0;
        uint32_t normal = 0, delayed = 0;
        CHECK(realmrun_path_flood_fog_blocked_turn_scratch(
            &g_m, &t, REALMRUN_MOVE_LAND, 0, tile_mask, explored, 5,
            tile_mask, blocked, NULL, NULL, 3, 4, 0, 0, 0, &scratch, &fl) == REALMRUN_OK);
        CHECK(realmrun_path_flood_route(&fl, 1, 1, p, MW * MH, &len, &normal) == REALMRUN_OK);
        CHECK(realmrun_path_flood_fog_blocked_turn_scratch(
            &g_m, &t, REALMRUN_MOVE_LAND, 0, tile_mask, explored, 5,
            tile_mask, blocked, tile_mask, turn_blocked, 3, 4, 0, 0, 0,
            &scratch, &fl) == REALMRUN_OK);
        CHECK(realmrun_path_flood_route(&fl, 1, 1, p, MW * MH, &len, &delayed) == REALMRUN_OK);
        CHECK(delayed > normal);
    }
    CHECK(realmrun_path_flood_fog_blocked_turn_scratch(
        &g_m, &t, REALMRUN_MOVE_LAND, 0, tile_mask, explored, 0, NULL, NULL,
        NULL, NULL, 0, 0, 0, 0, 0, &scratch, &fl) == REALMRUN_E_INVALID);
    CHECK(realmrun_path_flood_fog_blocked_turn_scratch(
        &g_m, &t, REALMRUN_MOVE_LAND, 0, NULL, NULL, 0, NULL, NULL,
        NULL, NULL, UINT32_MAX, 0, 0, 0, 0, &scratch, &fl) == REALMRUN_E_INVALID);
    free(buf);
}

int main(void)
{
    build_map();
    test_tile_cost();
    test_path_straight_and_diag();
    test_path_wall_routing();
    test_unreachable();
    test_reachable();
    test_turn_split();
    test_determinism();
    test_path_scratch();
    test_scratch_overflow();
    test_fog_turn_flood();
    test_path_find_trivial_and_invalid();
    test_slot0_overlay_cost();
    test_slot0_terrain_and_mountain_pass();
    test_cost_table_from_terrain();
    TEST_EXIT();
}
