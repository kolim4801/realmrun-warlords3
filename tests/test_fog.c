/* SPDX-License-Identifier: GPL-3.0-or-later */
/* T-M4-04 fog-of-war tests. Fog is a RUNTIME per-side layer (S-M4-01d: it is NOT
 * in MAP.DAT; the map-constant cell bytes +4/+5/+7 are a theme selector, not
 * per-cell state). All tiles start unexplored; sight reveals them. One test
 * builds a MAP whose +4/+5/+7 bytes are nonzero and confirms the scenario reader
 * exposes no fog field and a fresh fog ignores those bytes. */
#include "test_util.h"

#include <limits.h>
#include <stdint.h>
#include <string.h>

#include "../src/core/fog.h"
#include "../src/core/map_render.h" /* cell byte offsets */
#include "../src/core/scenario.h"

static void test_initial_all_unexplored(void)
{
    realmrun_fog f;
    CHECK(realmrun_fog_init(&f, 3, 8, 8) == REALMRUN_OK);
    for (int s = 0; s < 3; s++)
        for (unsigned y = 0; y < 8; y++)
            for (unsigned x = 0; x < 8; x++) {
                CHECK(!realmrun_fog_explored(&f, s, x, y));
                CHECK(!realmrun_fog_visible(&f, s, x, y));
            }
    realmrun_fog_free(&f);

    /* Bad args rejected / handled. */
    CHECK(realmrun_fog_init(&f, 0, 8, 8) == REALMRUN_E_INVALID);
    CHECK(realmrun_fog_init(&f, 2, 0, 8) == REALMRUN_E_INVALID);
    realmrun_fog_free(&f); /* safe on a zeroed handle */
}

static void test_generation(void)
{
    realmrun_fog f;
    const uint8_t allies[4] = {0, 1, 1, 0};
    uint64_t gen;
    CHECK(realmrun_fog_init(&f, 2, 8, 8) == REALMRUN_OK);
    CHECK(f.gen == 1u);
    gen = f.gen; realmrun_fog_reveal(&f, 0, 1, 1, 0); CHECK(f.gen > gen);
    gen = f.gen; realmrun_fog_reveal_own(&f, 1, 2, 2, 0); CHECK(f.gen > gen);
    gen = f.gen; realmrun_fog_begin_turn(&f, 0); CHECK(f.gen > gen);
    gen = f.gen; realmrun_fog_share(&f, 0, 1); CHECK(f.gen > gen);
    gen = f.gen; realmrun_fog_sync_allies(&f, allies, 2); CHECK(f.gen > gen);
    realmrun_fog_free(&f);
}

static void test_reveal_radius(void)
{
    realmrun_fog f;
    CHECK(realmrun_fog_init(&f, 2, 10, 10) == REALMRUN_OK);

    realmrun_fog_reveal(&f, 0, 3, 3, 1); /* Chebyshev square radius 1 = 3x3 */
    for (unsigned y = 0; y < 10; y++)
        for (unsigned x = 0; x < 10; x++) {
            int inside = (x >= 2 && x <= 4 && y >= 2 && y <= 4);
            CHECK(realmrun_fog_explored(&f, 0, x, y) == inside);
            CHECK(realmrun_fog_visible(&f, 0, x, y) == inside);
        }
    /* Side 1 untouched (per-side independence). */
    CHECK(!realmrun_fog_explored(&f, 1, 3, 3));

    /* Corner clamp: radius 2 around (0,0) only sets the in-bounds quadrant. */
    realmrun_fog_reveal(&f, 1, 0, 0, 2);
    CHECK(realmrun_fog_explored(&f, 1, 0, 0));
    CHECK(realmrun_fog_explored(&f, 1, 2, 2));
    CHECK(!realmrun_fog_explored(&f, 1, 3, 0));
    CHECK(!realmrun_fog_explored(&f, 1, 0, 3));

    /* Out-of-range queries are 0, not a crash. */
    CHECK(!realmrun_fog_explored(&f, 0, 10, 0));
    CHECK(!realmrun_fog_explored(&f, 9, 0, 0));
    realmrun_fog_free(&f);
}

static void test_reveal_unsigned_boundaries(void)
{
    realmrun_fog f = {0};
    realmrun_err err = realmrun_fog_init(&f, 1, 8, 8);
    CHECK(err == REALMRUN_OK);
    if (err != REALMRUN_OK) return;

    realmrun_fog_reveal(&f, 0, UINT_MAX, UINT_MAX, 5);
    for (unsigned y = 0; y < 8; y++)
        for (unsigned x = 0; x < 8; x++) {
            CHECK(!realmrun_fog_explored(&f, 0, x, y));
            CHECK(!realmrun_fog_visible(&f, 0, x, y));
        }

    realmrun_fog_reveal(&f, 0, 7, 7, UINT_MAX);
    for (unsigned y = 0; y < 8; y++)
        for (unsigned x = 0; x < 8; x++) {
            CHECK(realmrun_fog_explored(&f, 0, x, y));
            CHECK(realmrun_fog_visible(&f, 0, x, y));
        }
    realmrun_fog_free(&f);
}

static void test_turn_and_move(void)
{
    realmrun_fog f;
    CHECK(realmrun_fog_init(&f, 2, 12, 12) == REALMRUN_OK);

    /* Reveal around a stack using the default sight radius. */
    realmrun_fog_reveal(&f, 0, 5, 5, REALMRUN_FOG_SIGHT);
    CHECK(realmrun_fog_explored(&f, 0, 5, 5) && realmrun_fog_visible(&f, 0, 5, 5));
    CHECK(realmrun_fog_explored(&f, 0, 7, 5) && realmrun_fog_visible(&f, 0, 7, 5)); /* r=2 edge */

    /* Turn start clears VISIBLE but explored stays sticky. */
    realmrun_fog_begin_turn(&f, 0);
    CHECK(realmrun_fog_explored(&f, 0, 5, 5));   /* still discovered */
    CHECK(!realmrun_fog_visible(&f, 0, 5, 5));   /* no longer in sight */

    /* Update-on-move: reveal at the new position; old tiles stay explored. */
    realmrun_fog_reveal(&f, 0, 9, 9, REALMRUN_FOG_SIGHT);
    CHECK(realmrun_fog_visible(&f, 0, 9, 9));
    CHECK(!realmrun_fog_visible(&f, 0, 5, 5));
    CHECK(realmrun_fog_explored(&f, 0, 5, 5));
    CHECK(realmrun_fog_explored(&f, 0, 9, 9));

    /* Turn start for side 0 does not touch side 1. */
    realmrun_fog_reveal(&f, 1, 1, 1, 1);
    realmrun_fog_begin_turn(&f, 0);
    CHECK(realmrun_fog_visible(&f, 1, 1, 1));
    realmrun_fog_free(&f);
}

static void put_u16le(uint8_t *buf, size_t off, uint16_t v)
{
    buf[off + 0] = (uint8_t)(v & 0xFF);
    buf[off + 1] = (uint8_t)(v >> 8);
}

/* Fog must NOT be derived from the map's theme bytes: build a MAP whose every
 * cell has nonzero +4/+5/+7 and confirm a fresh fog is all-unexplored. (The
 * scenario reader also exposes no per-cell fog accessor, by design.) */
static void test_not_from_map(void)
{
#define FW 5
#define FH 6
#define FSTRIDE 8
#define FFILE (REALMRUN_MAP_HEADER + FSTRIDE * FH * REALMRUN_MAP_CELL)
    uint8_t buf[FFILE];
    memset(buf, 0, sizeof(buf));
    put_u16le(buf, 0, FW);
    put_u16le(buf, 2, FH);
    put_u16le(buf, 4, FSTRIDE);
    put_u16le(buf, 6, 3);
    put_u16le(buf, 8, FSTRIDE * FH);
    put_u16le(buf, 10, REALMRUN_MAP_MINI_H);
    put_u16le(buf, 12, REALMRUN_MAP_MINI_W);
    for (unsigned y = 0; y < FH; y++)
        for (unsigned x = 0; x < FW; x++) {
            uint8_t *c = buf + REALMRUN_MAP_HEADER + ((size_t)y * FSTRIDE + x) * REALMRUN_MAP_CELL;
            c[4] = 7; c[5] = 3; c[7] = 9; /* theme/flag bytes - never fog */
        }
    realmrun_map m;
    CHECK(realmrun_map_parse(buf, sizeof(buf), &m) == REALMRUN_OK);

    realmrun_fog f;
    CHECK(realmrun_fog_init(&f, 2, m.width, m.height) == REALMRUN_OK);
    for (unsigned y = 0; y < m.height; y++)
        for (unsigned x = 0; x < m.width; x++)
            CHECK(!realmrun_fog_explored(&f, 0, x, y));
    realmrun_fog_free(&f);
#undef FW
#undef FH
#undef FSTRIDE
#undef FFILE
}

/* P1-FOW-SIGHT: the per-move-type sight table (?) — neutral placeholder
 * slots, plugged differentiation, robust fallbacks, and a behavioural
 * reveal tied to a per-move-type radius. */
static void test_sight_table(void)
{
    realmrun_fog_sight_table t;
    realmrun_fog_sight_table_neutral(&t);
    for (int mt = 0; mt < REALMRUN_MOVE_TYPE_COUNT; mt++)
        CHECK(realmrun_fog_sight_radius(&t, mt) == REALMRUN_FOG_SIGHT);
    realmrun_fog_sight_table_neutral(NULL); /* safe no-op */

    /* A plugged-in table differentiates per move type (drop-in slot for a
     * future measurement; ARM/RUL carry no sight value today — fog.h). */
    t.radius[REALMRUN_MOVE_LAND] = 2;
    t.radius[REALMRUN_MOVE_NAVAL] = 3;
    t.radius[REALMRUN_MOVE_FLYING] = 4;
    CHECK(realmrun_fog_sight_radius(&t, REALMRUN_MOVE_LAND) == 2);
    CHECK(realmrun_fog_sight_radius(&t, REALMRUN_MOVE_NAVAL) == 3);
    CHECK(realmrun_fog_sight_radius(&t, REALMRUN_MOVE_FLYING) == 4);

    /* Robust fallbacks: NULL table, out-of-range move type, zero slot. */
    CHECK(realmrun_fog_sight_radius(NULL, REALMRUN_MOVE_LAND) == REALMRUN_FOG_SIGHT);
    CHECK(realmrun_fog_sight_radius(&t, -1) == REALMRUN_FOG_SIGHT);
    CHECK(realmrun_fog_sight_radius(&t, REALMRUN_MOVE_TYPE_COUNT) == REALMRUN_FOG_SIGHT);
    t.radius[REALMRUN_MOVE_LAND] = 0;
    CHECK(realmrun_fog_sight_radius(&t, REALMRUN_MOVE_LAND) == REALMRUN_FOG_SIGHT);

    /* Behavioural tie-in: reveal with a per-move-type radius. */
    realmrun_fog f;
    CHECK(realmrun_fog_init(&f, 2, 12, 12) == REALMRUN_OK);
    realmrun_fog_reveal(&f, 0, 6, 6,
                        realmrun_fog_sight_radius(&t, REALMRUN_MOVE_FLYING));
    CHECK(realmrun_fog_visible(&f, 0, 10, 6));
    CHECK(!realmrun_fog_visible(&f, 0, 11, 6));
    realmrun_fog_free(&f);
}

static void test_direct_share_turn_start(void)
{
    realmrun_fog f;
    CHECK(realmrun_fog_init(&f, 2, 8, 8) == REALMRUN_OK);
    realmrun_fog_reveal(&f, 0, 2, 2, 0);
    realmrun_fog_reveal(&f, 1, 5, 5, 0);
    realmrun_fog_share(&f, 1, 0);
    CHECK(realmrun_fog_visible(&f, 1, 2, 2));

    realmrun_fog_begin_turn(&f, 0);
    CHECK(!realmrun_fog_visible(&f, 1, 2, 2));
    CHECK(realmrun_fog_explored(&f, 1, 2, 2));
    CHECK(realmrun_fog_visible(&f, 1, 5, 5));
    realmrun_fog_free(&f);
}

static void test_turn_start_import_marks_explored(void)
{
    const uint8_t allies[] = {
        0, 1, 1,
        1, 0, 1,
        1, 1, 0,
    };
    realmrun_fog f;
    const unsigned x = 3, y = 4;
    CHECK(realmrun_fog_init(&f, 3, 8, 8) == REALMRUN_OK);
    realmrun_fog_sync_allies(&f, allies, 3);
    realmrun_fog_reveal_own(&f, 1, x, y, 0);
    /* Clearing side 0's private sight makes side 2 recompute this tile. */
    realmrun_fog_reveal_own(&f, 0, x, y, 0);

    realmrun_fog_begin_turn(&f, 0);
    CHECK(realmrun_fog_visible(&f, 0, x, y) == 1 &&
          realmrun_fog_explored(&f, 0, x, y) == 1);
    CHECK(realmrun_fog_visible(&f, 2, x, y) == 1 &&
          realmrun_fog_explored(&f, 2, x, y) == 1);
    realmrun_fog_free(&f);
}

static void test_alliance_chain(void)
{
    const uint8_t allies[] = {
        0, 1, 0,
        1, 0, 1,
        0, 1, 0,
    };
    realmrun_fog f;
    CHECK(realmrun_fog_init(&f, 3, 8, 8) == REALMRUN_OK);
    realmrun_fog_reveal_own(&f, 1, 1, 7, 0);
    CHECK(!realmrun_fog_explored(&f, 1, 1, 7));
    CHECK(!realmrun_fog_visible(&f, 1, 1, 7));
    realmrun_fog_sync_allies(&f, allies, 3);
    CHECK(realmrun_fog_explored(&f, 0, 1, 7));
    CHECK(realmrun_fog_visible(&f, 0, 1, 7));

    realmrun_fog_reveal(&f, 2, 6, 6, 0);
    CHECK(realmrun_fog_explored(&f, 1, 6, 6));
    CHECK(realmrun_fog_visible(&f, 1, 6, 6));
    CHECK(!realmrun_fog_explored(&f, 0, 6, 6));
    CHECK(!realmrun_fog_visible(&f, 0, 6, 6));
    realmrun_fog_sync_allies(&f, allies, 3);
    CHECK(!realmrun_fog_explored(&f, 0, 6, 6));
    CHECK(!realmrun_fog_visible(&f, 0, 6, 6));

    realmrun_fog_begin_turn(&f, 2);
    CHECK(!realmrun_fog_visible(&f, 1, 6, 6));
    CHECK(realmrun_fog_explored(&f, 1, 6, 6));
    CHECK(realmrun_fog_visible(&f, 1, 1, 7));

    realmrun_fog_reveal(&f, 2, 5, 5, 0);
    realmrun_fog_begin_turn(&f, 1);
    CHECK(!realmrun_fog_visible(&f, 1, 1, 7));
    CHECK(realmrun_fog_visible(&f, 1, 5, 5) == 1);

    for (unsigned turn = 0; turn < 3; turn++) {
        for (int side = 0; side < 3; side++)
            realmrun_fog_begin_turn(&f, side);
        realmrun_fog_reveal(&f, 0, 0, turn, 0);
        realmrun_fog_reveal(&f, 1, 1, turn, 0);
        realmrun_fog_reveal(&f, 2, 2, turn, 0);

        realmrun_fog_share(&f, 1, 2);
        realmrun_fog_share(&f, 0, 1);
        CHECK(realmrun_fog_visible(&f, 0, 1, turn));
        CHECK(!realmrun_fog_explored(&f, 0, 2, turn));
        CHECK(!realmrun_fog_visible(&f, 0, 2, turn));

        realmrun_fog_sync_allies(&f, allies, 3);
        realmrun_fog_sync_allies(&f, allies, 3);
        CHECK(realmrun_fog_visible(&f, 0, 0, turn));
        CHECK(realmrun_fog_visible(&f, 1, 2, turn));
        for (unsigned y = 0; y <= turn; y++) {
            CHECK(realmrun_fog_explored(&f, 0, 1, y));
            CHECK(realmrun_fog_visible(&f, 0, 1, y) == (y == turn));
            CHECK(!realmrun_fog_explored(&f, 0, 2, y));
            CHECK(!realmrun_fog_visible(&f, 0, 2, y));
        }
    }
    realmrun_fog_reveal(&f, 0, 0, 5, 0);
    realmrun_fog_reveal(&f, 1, 5, 5, 0);
    CHECK(realmrun_fog_visible(&f, 0, 0, 5));
    CHECK(realmrun_fog_visible(&f, 0, 5, 5));
    realmrun_fog_begin_turn(&f, 0);
    CHECK(!realmrun_fog_visible(&f, 0, 0, 5));
    CHECK(realmrun_fog_visible(&f, 0, 5, 5));
    realmrun_fog_free(&f);
}

static void test_high_side_alliance(void)
{
    const uint8_t allies[35 * 35] = {[33 * 35 + 34] = 1, [34 * 35 + 33] = 1};
    realmrun_fog f35;
    CHECK(realmrun_fog_init(&f35, 35, 8, 8) == REALMRUN_OK);
    realmrun_fog_sync_allies(&f35, allies, 35);
    realmrun_fog_reveal(&f35, 33, 4, 4, 0);
    CHECK(realmrun_fog_visible(&f35, 34, 4, 4));
    CHECK(realmrun_fog_explored(&f35, 34, 4, 4));
    realmrun_fog_begin_turn(&f35, 33);
    CHECK(!realmrun_fog_visible(&f35, 34, 4, 4));
    CHECK(realmrun_fog_explored(&f35, 34, 4, 4));
    realmrun_fog_free(&f35);

    realmrun_fog f_ov;
    CHECK(realmrun_fog_init(&f_ov, 10, UINT_MAX, UINT_MAX) == REALMRUN_E_INVALID);
}

int main(void)
{
    test_initial_all_unexplored();
    test_generation();
    test_reveal_radius();
    test_reveal_unsigned_boundaries();
    test_turn_and_move();
    test_not_from_map();
    test_sight_table();
    test_direct_share_turn_start();
    test_turn_start_import_marks_explored();
    test_alliance_chain();
    test_high_side_alliance();
    TEST_EXIT();
}
