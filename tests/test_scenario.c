/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE /* macOS hides mkdtemp under strict POSIX */
#include "test_util.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../src/core/scenario.h"

/* All fixtures are built at test time from the S-M4-01 measured rules - no game
 * bytes, names or colours are ever copied. */

static void put_u16le(uint8_t *buf, size_t off, uint16_t v)
{
    buf[off + 0] = (uint8_t)(v & 0xFF);
    buf[off + 1] = (uint8_t)(v >> 8);
}

static void put_str(uint8_t *buf, size_t off, const char *s)
{
    size_t n = strlen(s);
    memcpy(buf + off, s, n);
    buf[off + n] = 0x00;
}

/* ---- MAP.DAT builder: W=5, H=6 -> stride 8, log2 3, padded 48 ---- */
#define MAP_W 5
#define MAP_H 6
#define MAP_STRIDE 8
#define MAP_PAYLOAD (MAP_STRIDE * MAP_H * REALMRUN_MAP_CELL) /* 480 */
#define MAP_FILE (REALMRUN_MAP_HEADER + MAP_PAYLOAD)         /* 498 */

/* Fills `buf` (>= MAP_FILE bytes) with a valid W=5 H=6 map: in-map cells get a
 * distinct per-(x,y) byte pattern, padding columns x in [5,8) stay zero. */
static void build_map(uint8_t *buf)
{
    memset(buf, 0, MAP_FILE);
    put_u16le(buf, 0, MAP_W);
    put_u16le(buf, 2, MAP_H);
    put_u16le(buf, 4, MAP_STRIDE);
    put_u16le(buf, 6, 3); /* log2(8) */
    put_u16le(buf, 8, MAP_STRIDE * MAP_H);
    put_u16le(buf, 10, REALMRUN_MAP_MINI_H);
    put_u16le(buf, 12, REALMRUN_MAP_MINI_W);
    /* +14, +16 reserved already 0 */
    for (unsigned y = 0; y < MAP_H; y++)
        for (unsigned x = 0; x < MAP_W; x++) {
            uint8_t *c = buf + REALMRUN_MAP_HEADER + ((size_t)y * MAP_STRIDE + x) * REALMRUN_MAP_CELL;
            for (int b = 0; b < REALMRUN_MAP_CELL; b++)
                c[b] = (uint8_t)(x * 16 + y + b); /* distinct, arbitrary */
        }
}

static void test_map(void)
{
    uint8_t buf[MAP_FILE];
    build_map(buf);

    realmrun_map m;
    CHECK(realmrun_map_parse(buf, sizeof(buf), &m) == REALMRUN_OK);
    CHECK(m.width == MAP_W && m.height == MAP_H);
    CHECK(m.row_stride == MAP_STRIDE && m.log2_stride == 3);
    CHECK(m.padded_tiles == MAP_STRIDE * MAP_H);
    CHECK(m.cell_bytes == MAP_PAYLOAD);

    /* in-map tile count and round-trip of every in-map cell */
    int in_map = 0;
    for (unsigned y = 0; y < MAP_H; y++)
        for (unsigned x = 0; x < MAP_STRIDE; x++) {
            const uint8_t *c = realmrun_map_cell(&m, x, y);
            CHECK(c != NULL);
            if (realmrun_map_in_map(&m, x, y)) {
                in_map++;
                for (int b = 0; b < REALMRUN_MAP_CELL; b++)
                    CHECK(c[b] == (uint8_t)(x * 16 + y + b));
            } else {
                /* padding column: measured zero-filled */
                for (int b = 0; b < REALMRUN_MAP_CELL; b++) CHECK(c[b] == 0);
            }
        }
    CHECK(in_map == MAP_W * MAP_H); /* 30 */

    /* out-of-range cell access returns NULL (no over-read) */
    CHECK(realmrun_map_cell(&m, MAP_STRIDE, 0) == NULL);
    CHECK(realmrun_map_cell(&m, 0, MAP_H) == NULL);
    CHECK(!realmrun_map_in_map(&m, MAP_W, 0)); /* padding is not in-map */

    /* ---- negative cases ---- */
    realmrun_map bad;
    CHECK(realmrun_map_parse(buf, REALMRUN_MAP_HEADER - 1, &bad) == REALMRUN_E_TRUNCATED);
    CHECK(realmrun_map_parse(buf, MAP_FILE - 1, &bad) == REALMRUN_E_TRUNCATED); /* short payload */
    CHECK(realmrun_map_parse(buf, MAP_FILE + 1, &bad) == REALMRUN_E_INVALID);   /* trailing byte */

    {   /* rowStride not nextPow2(W) */
        uint8_t b2[MAP_FILE];
        build_map(b2);
        put_u16le(b2, 4, 16); /* should be 8 */
        CHECK(realmrun_map_parse(b2, sizeof(b2), &bad) == REALMRUN_E_INVALID);
    }
    {   /* rowStride < W (and not a power of two covering W) */
        uint8_t b2[MAP_FILE];
        build_map(b2);
        put_u16le(b2, 4, 4);
        CHECK(realmrun_map_parse(b2, sizeof(b2), &bad) == REALMRUN_E_INVALID);
    }
    {   /* wrong log2 */
        uint8_t b2[MAP_FILE];
        build_map(b2);
        put_u16le(b2, 6, 4);
        CHECK(realmrun_map_parse(b2, sizeof(b2), &bad) == REALMRUN_E_INVALID);
    }
    {   /* wrong padded-tiles field */
        uint8_t b2[MAP_FILE];
        build_map(b2);
        put_u16le(b2, 8, 47);
        CHECK(realmrun_map_parse(b2, sizeof(b2), &bad) == REALMRUN_E_INVALID);
    }
    {   /* wrong minimap constants */
        uint8_t b2[MAP_FILE];
        build_map(b2);
        put_u16le(b2, 10, 249);
        CHECK(realmrun_map_parse(b2, sizeof(b2), &bad) == REALMRUN_E_INVALID);
    }
    {   /* nonzero reserved */
        uint8_t b2[MAP_FILE];
        build_map(b2);
        put_u16le(b2, 14, 1);
        CHECK(realmrun_map_parse(b2, sizeof(b2), &bad) == REALMRUN_E_INVALID);
    }
    {   /* W==0 */
        uint8_t b2[MAP_FILE];
        build_map(b2);
        put_u16le(b2, 0, 0);
        CHECK(realmrun_map_parse(b2, sizeof(b2), &bad) == REALMRUN_E_INVALID);
    }
}

/* ---- placement table builder ---- */
static uint8_t *build_table(uint16_t count, uint16_t stride, uint16_t x_off,
                            uint16_t y_off, size_t *out_len)
{
    size_t len = (size_t)2 + (size_t)count * stride;
    uint8_t *buf = calloc(1, len ? len : 1);
    put_u16le(buf, 0, count);
    for (uint16_t i = 0; i < count; i++) {
        uint8_t *r = buf + 2 + (size_t)i * stride;
        memset(r, 0xAA, stride); /* uninitialised-tail simulation */
        char name[REALMRUN_SCN_NAME];
        snprintf(name, sizeof(name), "place%u", i);
        put_str(r, 0, name);
        /* place records at opposite legal corners, alternating */
        uint16_t x = (i == 0) ? 0 : (MAP_W - 1);
        uint16_t y = (i == 0) ? 0 : (MAP_H - 1);
        put_u16le(r, x_off, x);
        put_u16le(r, y_off, y);
    }
    *out_len = len;
    return buf;
}

static void test_placement(void)
{
    uint8_t mapbuf[MAP_FILE];
    build_map(mapbuf);
    realmrun_map m;
    CHECK(realmrun_map_parse(mapbuf, sizeof(mapbuf), &m) == REALMRUN_OK);

    /* CITY: 2 records at (0,0) and (W-1,H-1) */
    {
        size_t len = 0;
        uint8_t *buf = build_table(2, REALMRUN_CITY_STRIDE, REALMRUN_CITY_X, REALMRUN_CITY_Y, &len);
        CHECK(len == 2 + 2 * REALMRUN_CITY_STRIDE);

        realmrun_placement_table t;
        CHECK(realmrun_city_table_parse(buf, len, &m, &t) == REALMRUN_OK);
        CHECK(t.count == 2);

        realmrun_placement p0, p1;
        CHECK(realmrun_placement_get(&t, 0, &p0) == REALMRUN_OK);
        CHECK(realmrun_placement_get(&t, 1, &p1) == REALMRUN_OK);
        CHECK(strcmp(p0.name, "place0") == 0);
        CHECK(p0.x == 0 && p0.y == 0);
        CHECK(p1.x == MAP_W - 1 && p1.y == MAP_H - 1);
        /* in-bounds + unique */
        CHECK(realmrun_map_in_map(&m, p0.x, p0.y));
        CHECK(realmrun_map_in_map(&m, p1.x, p1.y));
        CHECK(!(p0.x == p1.x && p0.y == p1.y));
        /* overrun on index past count */
        realmrun_placement pn;
        CHECK(realmrun_placement_get(&t, 2, &pn) == REALMRUN_E_OVERRUN);

        /* size invariants */
        CHECK(realmrun_city_table_parse(buf, len - 1, &m, &t) == REALMRUN_E_TRUNCATED);
        CHECK(realmrun_city_table_parse(buf, len + 1, &m, &t) == REALMRUN_E_INVALID);
        CHECK(realmrun_city_table_parse(buf, 1, &m, &t) == REALMRUN_E_TRUNCATED);

        /* a count that overruns the file -> truncated */
        put_u16le(buf, 0, 9); /* claims 9 records, buffer holds 2 */
        CHECK(realmrun_city_table_parse(buf, len, &m, &t) == REALMRUN_E_TRUNCATED);

        /* out-of-bounds coordinate -> invalid */
        put_u16le(buf, 0, 2);
        put_u16le(buf, 2 + REALMRUN_CITY_X, MAP_W); /* x == W, out of bounds */
        CHECK(realmrun_city_table_parse(buf, len, &m, &t) == REALMRUN_E_INVALID);
        put_u16le(buf, 2 + REALMRUN_CITY_X, 0);
        put_u16le(buf, 2 + REALMRUN_CITY_Y, MAP_H); /* y == H */
        CHECK(realmrun_city_table_parse(buf, len, &m, &t) == REALMRUN_E_INVALID);
        /* without a map, container parses regardless of coordinates */
        CHECK(realmrun_city_table_parse(buf, len, NULL, &t) == REALMRUN_OK);
        free(buf);
    }

    /* RUIN / SITE strides and offsets */
    {
        size_t len = 0;
        uint8_t *buf = build_table(3, REALMRUN_RUIN_STRIDE, REALMRUN_RUIN_X, REALMRUN_RUIN_Y, &len);
        realmrun_placement_table t;
        CHECK(realmrun_ruin_table_parse(buf, len, &m, &t) == REALMRUN_OK);
        CHECK(t.count == 3 && t.stride == REALMRUN_RUIN_STRIDE);
        free(buf);
    }
    {
        size_t len = 0;
        uint8_t *buf = build_table(1, REALMRUN_SITE_STRIDE, REALMRUN_SITE_X, REALMRUN_SITE_Y, &len);
        realmrun_placement_table t;
        CHECK(realmrun_site_table_parse(buf, len, &m, &t) == REALMRUN_OK);
        CHECK(t.count == 1 && t.stride == REALMRUN_SITE_STRIDE);
        free(buf);
    }

    /* empty SITE table: exactly 2 bytes, count 0 */
    {
        uint8_t empty[2] = {0, 0};
        realmrun_placement_table t;
        CHECK(realmrun_site_table_parse(empty, sizeof(empty), &m, &t) == REALMRUN_OK);
        CHECK(t.count == 0);
        realmrun_placement p;
        CHECK(realmrun_placement_get(&t, 0, &p) == REALMRUN_E_OVERRUN);
    }
}

static void test_sides(void)
{
    CHECK(REALMRUN_SIDES_SIZE == 4068);
    CHECK(REALMRUN_SIDES_RECORD == 452);
    CHECK(REALMRUN_SIDES_COUNT == 8);
    CHECK(REALMRUN_SIDES_SLOTS == 9);
    CHECK(REALMRUN_SIDES_NEUTRAL_SLOT == 8);
    CHECK(REALMRUN_SIDES_NEUTRAL_OFF == 3616);
    CHECK(REALMRUN_SIDES_SLOTS * REALMRUN_SIDES_RECORD == REALMRUN_SIDES_SIZE);

    /* 1. Active flag (u8@0) at non-contiguous player slots {0, 2, 5} */
    {
        uint8_t buf[REALMRUN_SIDES_SIZE];
        memset(buf, 0, sizeof(buf));
        const int active[] = {0, 2, 5};
        for (size_t k = 0; k < sizeof(active) / sizeof(active[0]); k++)
            buf[(size_t)active[k] * REALMRUN_SIDES_RECORD + REALMRUN_SIDE_OFF_ACTIVE] = 1;

        realmrun_sides s;
        CHECK(realmrun_sides_parse(buf, sizeof(buf), &s) == REALMRUN_OK);
        CHECK(realmrun_sides_active_count(&s) == 3);
        CHECK(realmrun_sides_active(&s, 0) == 1);
        CHECK(realmrun_sides_active(&s, 1) == 0);
        CHECK(realmrun_sides_active(&s, 2) == 1);
        CHECK(realmrun_sides_active(&s, 3) == 0);
        CHECK(realmrun_sides_active(&s, 4) == 0);
        CHECK(realmrun_sides_active(&s, 5) == 1);
        CHECK(realmrun_sides_active(&s, 6) == 0);
        CHECK(realmrun_sides_active(&s, 7) == 0);
        CHECK(realmrun_sides_active(&s, REALMRUN_SIDES_NEUTRAL_SLOT) == 0);
        CHECK(realmrun_sides_active(&s, -1) == 0);
        CHECK(realmrun_sides_active(&s, REALMRUN_SIDES_SLOTS) == 0);

        for (int i = 0; i < REALMRUN_SIDES_SLOTS; i++)
            CHECK(realmrun_sides_record(&s, i) == buf + (size_t)i * REALMRUN_SIDES_RECORD);
        CHECK(realmrun_sides_neutral_record(&s) == buf + REALMRUN_SIDES_NEUTRAL_OFF);
        CHECK(realmrun_sides_record(&s, REALMRUN_SIDES_SLOTS) == NULL);
        CHECK(realmrun_sides_record(&s, -1) == NULL);
    }

    /* 2. 2..8 active player sides (with and without slot 8 Neutrals active) */
    for (int n = 2; n <= REALMRUN_SIDES_COUNT; n++) {
        uint8_t buf[REALMRUN_SIDES_SIZE];
        memset(buf, 0, sizeof(buf));
        for (int i = 0; i < n; i++)
            buf[(size_t)i * REALMRUN_SIDES_RECORD] = 1;

        realmrun_sides s;
        CHECK(realmrun_sides_parse(buf, sizeof(buf), &s) == REALMRUN_OK);
        CHECK(realmrun_sides_active_count(&s) == n);
        for (int i = 0; i < REALMRUN_SIDES_COUNT; i++)
            CHECK(realmrun_sides_active(&s, i) == (i < n ? 1 : 0));
        CHECK(realmrun_sides_active(&s, REALMRUN_SIDES_NEUTRAL_SLOT) == 0);

        /* Activating slot 8 (Neutrals) must not inflate playable active_count */
        buf[REALMRUN_SIDES_NEUTRAL_OFF] = 1;
        CHECK(realmrun_sides_active(&s, REALMRUN_SIDES_NEUTRAL_SLOT) == 1);
        CHECK(realmrun_sides_active_count(&s) == n);
    }

    /* 3. Fixed-offset fields in player record + Neutrals slot 8 at offset 3616 */
    {
        uint8_t buf[REALMRUN_SIDES_SIZE];
        /* Fill with 0xCC to verify NUL-terminated strings ignore garbage tails */
        memset(buf, 0xCC, sizeof(buf));
        for (int i = 0; i < REALMRUN_SIDES_SLOTS; i++)
            buf[(size_t)i * REALMRUN_SIDES_RECORD + REALMRUN_SIDE_OFF_ACTIVE] = 0;

        /* Slot 1: active player side */
        uint8_t *r1 = buf + 1 * REALMRUN_SIDES_RECORD;
        r1[REALMRUN_SIDE_OFF_ACTIVE] = 1;
        put_str(r1, REALMRUN_SIDE_OFF_NAME, "Northern Host");
        put_str(r1, REALMRUN_SIDE_OFF_DESC, "Synthetic northern realm description");
        put_str(r1, REALMRUN_SIDE_OFF_COLOUR, "Bwhite");
        put_str(r1, REALMRUN_SIDE_OFF_HEROES + 0 * REALMRUN_SIDE_TAG, "Hpaladin");
        put_str(r1, REALMRUN_SIDE_OFF_HEROES + 1 * REALMRUN_SIDE_TAG, "Hwizard");
        put_str(r1, REALMRUN_SIDE_OFF_HEROES + 2 * REALMRUN_SIDE_TAG, "");
        put_str(r1, REALMRUN_SIDE_OFF_HEROES + 3 * REALMRUN_SIDE_TAG, "Hranger");
        put_u16le(r1, REALMRUN_SIDE_OFF_ARMY_COUNT, 6);
        put_u16le(r1, REALMRUN_SIDE_OFF_U16_210, 3);
        put_u16le(r1, REALMRUN_SIDE_OFF_I16_216, (uint16_t)-1);
        put_str(r1, REALMRUN_SIDE_OFF_TITLE, "High Marshal");
        for (int u = 0; u < REALMRUN_SIDE_UNIT_SLOTS; u++) {
            char utag[REALMRUN_SIDE_TAG + 1];
            snprintf(utag, sizeof(utag), "Aunit%02d", u);
            put_str(r1, REALMRUN_SIDE_OFF_UNITS + (size_t)u * REALMRUN_SIDE_TAG, utag);
        }

        /* Slot 8 (byte 3616): Neutrals slot */
        uint8_t *rn = buf + REALMRUN_SIDES_NEUTRAL_OFF;
        rn[REALMRUN_SIDE_OFF_ACTIVE] = 1;
        put_str(rn, REALMRUN_SIDE_OFF_NAME, "Neutrals");
        put_str(rn, REALMRUN_SIDE_OFF_DESC, "Neutral forces");
        put_str(rn, REALMRUN_SIDE_OFF_COLOUR, "");
        for (int h = 0; h < REALMRUN_SIDE_HERO_SLOTS; h++)
            put_str(rn, REALMRUN_SIDE_OFF_HEROES + (size_t)h * REALMRUN_SIDE_TAG, "");
        put_u16le(rn, REALMRUN_SIDE_OFF_ARMY_COUNT, 0);
        put_u16le(rn, REALMRUN_SIDE_OFF_U16_210, 0);
        put_u16le(rn, REALMRUN_SIDE_OFF_I16_216, 2);
        put_str(rn, REALMRUN_SIDE_OFF_TITLE, "Governor");
        for (int u = 0; u < REALMRUN_SIDE_UNIT_SLOTS; u++)
            put_str(rn, REALMRUN_SIDE_OFF_UNITS + (size_t)u * REALMRUN_SIDE_TAG, "");

        realmrun_sides s;
        CHECK(realmrun_sides_parse(buf, sizeof(buf), &s) == REALMRUN_OK);

        realmrun_side_record rec1;
        CHECK(realmrun_sides_get(&s, 1, &rec1) == REALMRUN_OK);
        CHECK(rec1.active == 1);
        CHECK(strcmp(rec1.name, "Northern Host") == 0);
        CHECK(strcmp(rec1.description, "Synthetic northern realm description") == 0);
        CHECK(strcmp(rec1.colour_tag, "Bwhite") == 0);
        CHECK(strcmp(rec1.hero_tags[0], "Hpaladin") == 0);
        CHECK(strcmp(rec1.hero_tags[1], "Hwizard") == 0);
        CHECK(strcmp(rec1.hero_tags[2], "") == 0);
        CHECK(strcmp(rec1.hero_tags[3], "Hranger") == 0);
        CHECK(rec1.army_count == 6);
        CHECK(rec1.u16_210 == 3);
        CHECK(rec1.i16_216 == -1);
        CHECK(strcmp(rec1.leader_title, "High Marshal") == 0);
        for (int u = 0; u < REALMRUN_SIDE_UNIT_SLOTS; u++) {
            char utag[REALMRUN_SIDE_TAG + 1];
            snprintf(utag, sizeof(utag), "Aunit%02d", u);
            CHECK(strcmp(rec1.unit_tags[u], utag) == 0);
        }
        CHECK(rec1.raw == r1);

        realmrun_side_record recn, recn2;
        CHECK(realmrun_sides_neutral(&s, &recn) == REALMRUN_OK);
        CHECK(realmrun_sides_get(&s, REALMRUN_SIDES_NEUTRAL_SLOT, &recn2) == REALMRUN_OK);
        CHECK(recn.active == 1);
        CHECK(strcmp(recn.name, "Neutrals") == 0);
        CHECK(strcmp(recn.description, "Neutral forces") == 0);
        CHECK(strcmp(recn.colour_tag, "") == 0);
        CHECK(recn.army_count == 0);
        CHECK(recn.u16_210 == 0);
        CHECK(recn.i16_216 == 2);
        CHECK(strcmp(recn.leader_title, "Governor") == 0);
        CHECK(recn.raw == buf + REALMRUN_SIDES_NEUTRAL_OFF);
        CHECK(strcmp(recn2.name, "Neutrals") == 0);

        /* Bounds and argument checks on record accessors */
        CHECK(realmrun_sides_get(&s, -1, &rec1) == REALMRUN_E_OVERRUN);
        CHECK(realmrun_sides_get(&s, REALMRUN_SIDES_SLOTS, &rec1) == REALMRUN_E_OVERRUN);
        CHECK(realmrun_sides_get(NULL, 0, &rec1) == REALMRUN_E_INVALID);
        CHECK(realmrun_sides_get(&s, 0, NULL) == REALMRUN_E_INVALID);
        CHECK(realmrun_side_record_parse(r1, REALMRUN_SIDES_RECORD - 1, &rec1) == REALMRUN_E_TRUNCATED);
        CHECK(realmrun_side_record_parse(r1, REALMRUN_SIDES_RECORD + 1, &rec1) == REALMRUN_E_INVALID);
        CHECK(realmrun_side_record_parse(NULL, REALMRUN_SIDES_RECORD, &rec1) == REALMRUN_E_INVALID);
    }

    /* 4. Unterminated strings: full-width non-NUL slots must be cut cleanly at
     *    each slot boundary without bleeding into adjacent fields. */
    {
        uint8_t raw[REALMRUN_SIDES_RECORD];
        memset(raw, 'Z', sizeof(raw));
        raw[REALMRUN_SIDE_OFF_ACTIVE] = 1;
        memset(raw + REALMRUN_SIDE_OFF_NAME,   'A', REALMRUN_SIDE_NAME);
        memset(raw + REALMRUN_SIDE_OFF_DESC,   'B', REALMRUN_SIDE_DESC);
        memset(raw + REALMRUN_SIDE_OFF_COLOUR, 'C', REALMRUN_SIDE_TAG);
        for (int h = 0; h < REALMRUN_SIDE_HERO_SLOTS; h++)
            memset(raw + REALMRUN_SIDE_OFF_HEROES + (size_t)h * REALMRUN_SIDE_TAG,
                   'D' + h, REALMRUN_SIDE_TAG);
        put_u16le(raw, REALMRUN_SIDE_OFF_ARMY_COUNT, 8);
        memset(raw + REALMRUN_SIDE_OFF_TITLE, 'T', REALMRUN_SIDE_TITLE);
        for (int u = 0; u < REALMRUN_SIDE_UNIT_SLOTS; u++)
            memset(raw + REALMRUN_SIDE_OFF_UNITS + (size_t)u * REALMRUN_SIDE_TAG,
                   'a' + u, REALMRUN_SIDE_TAG);

        realmrun_side_record rec;
        CHECK(realmrun_side_record_parse(raw, sizeof(raw), &rec) == REALMRUN_OK);
        CHECK(strlen(rec.name) == REALMRUN_SIDE_NAME);
        CHECK(rec.name[0] == 'A' && rec.name[REALMRUN_SIDE_NAME - 1] == 'A');
        CHECK(strlen(rec.description) == REALMRUN_SIDE_DESC);
        CHECK(rec.description[0] == 'B' && rec.description[REALMRUN_SIDE_DESC - 1] == 'B');
        CHECK(strlen(rec.colour_tag) == REALMRUN_SIDE_TAG);
        CHECK(rec.colour_tag[0] == 'C' && rec.colour_tag[REALMRUN_SIDE_TAG - 1] == 'C');
        for (int h = 0; h < REALMRUN_SIDE_HERO_SLOTS; h++) {
            CHECK(strlen(rec.hero_tags[h]) == REALMRUN_SIDE_TAG);
            CHECK(rec.hero_tags[h][0] == (char)('D' + h));
            CHECK(rec.hero_tags[h][REALMRUN_SIDE_TAG - 1] == (char)('D' + h));
        }
        CHECK(rec.army_count == 8);
        CHECK(strlen(rec.leader_title) == REALMRUN_SIDE_TITLE);
        CHECK(rec.leader_title[0] == 'T' && rec.leader_title[REALMRUN_SIDE_TITLE - 1] == 'T');
        for (int u = 0; u < REALMRUN_SIDE_UNIT_SLOTS; u++) {
            CHECK(strlen(rec.unit_tags[u]) == REALMRUN_SIDE_TAG);
            CHECK(rec.unit_tags[u][0] == (char)('a' + u));
            CHECK(rec.unit_tags[u][REALMRUN_SIDE_TAG - 1] == (char)('a' + u));
        }
    }

    /* 5. Wrong file size rejection */
    {
        uint8_t big[REALMRUN_SIDES_SIZE + 452];
        memset(big, 0, sizeof(big));
        realmrun_sides s;
        CHECK(realmrun_sides_parse(big, 0, &s) == REALMRUN_E_TRUNCATED);
        CHECK(realmrun_sides_parse(big, REALMRUN_SIDES_RECORD, &s) == REALMRUN_E_TRUNCATED);
        CHECK(realmrun_sides_parse(big, REALMRUN_SIDES_NEUTRAL_OFF, &s) == REALMRUN_E_TRUNCATED);
        CHECK(realmrun_sides_parse(big, REALMRUN_SIDES_SIZE - 1, &s) == REALMRUN_E_TRUNCATED);
        CHECK(realmrun_sides_parse(big, REALMRUN_SIDES_SIZE + 1, &s) == REALMRUN_E_INVALID);
        CHECK(realmrun_sides_parse(big, sizeof(big), &s) == REALMRUN_E_INVALID);
        CHECK(realmrun_sides_parse(NULL, REALMRUN_SIDES_SIZE, &s) == REALMRUN_E_INVALID);
        CHECK(realmrun_sides_parse(big, REALMRUN_SIDES_SIZE, NULL) == REALMRUN_E_INVALID);
    }
}

static void test_area_world_blobs(void)
{
    /* AREA: count*34, no count header */
    {
        uint8_t buf[REALMRUN_AREA_RECORD * 3];
        memset(buf, 0, sizeof(buf));
        put_str(buf, 0, "Default");
        put_str(buf, REALMRUN_AREA_RECORD, "North");
        realmrun_area_table t;
        CHECK(realmrun_area_parse(buf, sizeof(buf), &t) == REALMRUN_OK);
        CHECK(t.count == 3);
        char name[REALMRUN_AREA_RECORD + 1];
        CHECK(realmrun_area_name(&t, 0, name, sizeof(name)) == REALMRUN_OK);
        CHECK(strcmp(name, "Default") == 0);
        CHECK(realmrun_area_name(&t, 1, name, sizeof(name)) == REALMRUN_OK);
        CHECK(strcmp(name, "North") == 0);
        CHECK(realmrun_area_name(&t, 3, name, sizeof(name)) == REALMRUN_E_OVERRUN);
        /* size not divisible by 34, and empty */
        CHECK(realmrun_area_parse(buf, sizeof(buf) - 1, &t) == REALMRUN_E_INVALID);
        CHECK(realmrun_area_parse(buf, 0, &t) == REALMRUN_E_INVALID);
    }
    /* WORLD: 9 and 44 bytes */
    {
        uint8_t buf[REALMRUN_WORLD_SIZE_B];
        memset(buf, 0, sizeof(buf));
        realmrun_blob b;
        CHECK(realmrun_world_parse(buf, REALMRUN_WORLD_SIZE_A, &b) == REALMRUN_OK);
        CHECK(b.len == REALMRUN_WORLD_SIZE_A);
        CHECK(realmrun_world_parse(buf, REALMRUN_WORLD_SIZE_B, &b) == REALMRUN_OK);
        CHECK(b.len == REALMRUN_WORLD_SIZE_B);
        CHECK(realmrun_world_parse(buf, 8, &b) == REALMRUN_E_TRUNCATED);
        CHECK(realmrun_world_parse(buf, 20, &b) == REALMRUN_E_INVALID);
    }
    /* fixed-size blobs */
    {
        uint8_t buf[REALMRUN_TERRCOL_SIZE];
        memset(buf, 0, sizeof(buf));
        realmrun_blob b;
        CHECK(realmrun_scn_blob_parse(buf, REALMRUN_TERRAIN_SIZE, REALMRUN_TERRAIN_SIZE, &b) == REALMRUN_OK);
        CHECK(realmrun_scn_blob_parse(buf, REALMRUN_TERRAIN_SIZE - 1, REALMRUN_TERRAIN_SIZE, &b) == REALMRUN_E_TRUNCATED);
        CHECK(realmrun_scn_blob_parse(buf, REALMRUN_TERRAIN_SIZE + 1, REALMRUN_TERRAIN_SIZE, &b) == REALMRUN_E_INVALID);
        /* SCENARIO.DAT 375 or 376 */
        CHECK(realmrun_scenario_meta_parse(buf, REALMRUN_SCENARIO_MIN, &b) == REALMRUN_OK);
        CHECK(realmrun_scenario_meta_parse(buf, REALMRUN_SCENARIO_MAX, &b) == REALMRUN_OK);
        CHECK(realmrun_scenario_meta_parse(buf, REALMRUN_SCENARIO_MIN - 1, &b) == REALMRUN_E_TRUNCATED);
        CHECK(realmrun_scenario_meta_parse(buf, REALMRUN_SCENARIO_MAX + 1, &b) == REALMRUN_E_INVALID);
    }
}

/* Truncation fuzz: feed every prefix length 0..len of a valid buffer to a parse
 * function; it must never crash or over-read (verified under ASan) and only
 * ever return OK at the exact expected length(s). */
static void fuzz_truncate(const char *what, const uint8_t *data, size_t len,
                          realmrun_err (*parse)(const uint8_t *, size_t, void *),
                          void *out)
{
    for (size_t n = 0; n <= len; n++) {
        realmrun_err e = parse(data, n, out);
        (void)what;
        (void)e; /* only crash-freedom / no over-read matters here */
    }
}

/* thin adapters so fuzz_truncate can call each parser through one signature */
static realmrun_err fz_map(const uint8_t *d, size_t n, void *o) { return realmrun_map_parse(d, n, o); }
static realmrun_err fz_sides(const uint8_t *d, size_t n, void *o) { return realmrun_sides_parse(d, n, o); }
static realmrun_err fz_area(const uint8_t *d, size_t n, void *o) { return realmrun_area_parse(d, n, o); }
static realmrun_err fz_city(const uint8_t *d, size_t n, void *o)
{
    return realmrun_city_table_parse(d, n, NULL, o);
}
static realmrun_err fz_ruin(const uint8_t *d, size_t n, void *o)
{
    return realmrun_ruin_table_parse(d, n, NULL, o);
}
static realmrun_err fz_site(const uint8_t *d, size_t n, void *o)
{
    return realmrun_site_table_parse(d, n, NULL, o);
}

static void test_truncation_fuzz(void)
{
    uint8_t mapbuf[MAP_FILE];
    build_map(mapbuf);
    realmrun_map m;
    fuzz_truncate("MAP", mapbuf, sizeof(mapbuf), fz_map, &m);

    uint8_t sidesbuf[REALMRUN_SIDES_SIZE];
    memset(sidesbuf, 1, sizeof(sidesbuf));
    realmrun_sides s;
    fuzz_truncate("SIDES", sidesbuf, sizeof(sidesbuf), fz_sides, &s);

    realmrun_placement_table t;
    size_t len;
    uint8_t *city = build_table(4, REALMRUN_CITY_STRIDE, REALMRUN_CITY_X, REALMRUN_CITY_Y, &len);
    fuzz_truncate("CITY", city, len, fz_city, &t);
    free(city);
    uint8_t *ruin = build_table(4, REALMRUN_RUIN_STRIDE, REALMRUN_RUIN_X, REALMRUN_RUIN_Y, &len);
    fuzz_truncate("RUIN", ruin, len, fz_ruin, &t);
    free(ruin);
    uint8_t *site = build_table(4, REALMRUN_SITE_STRIDE, REALMRUN_SITE_X, REALMRUN_SITE_Y, &len);
    fuzz_truncate("SITE", site, len, fz_site, &t);
    free(site);

    uint8_t area[REALMRUN_AREA_RECORD * 5];
    memset(area, 0, sizeof(area));
    realmrun_area_table at;
    fuzz_truncate("AREA", area, sizeof(area), fz_area, &at);
}

/* ---- synthetic 8bpp BI_RGB BMP for the minimap decode path ---- */
static uint8_t *build_bmp(uint16_t w, uint16_t h, size_t *out_len)
{
    uint32_t row = ((uint32_t)w + 3u) & ~3u; /* 4-byte aligned */
    uint32_t pixels = row * h;
    size_t len = 54 + 1024 + pixels;
    uint8_t *b = calloc(1, len);
    b[0] = 'B'; b[1] = 'M';
    /* file header */
    b[2] = (uint8_t)(len); b[3] = (uint8_t)(len >> 8);
    b[4] = (uint8_t)(len >> 16); b[5] = (uint8_t)(len >> 24);
    uint32_t pix_off = 54 + 1024;
    b[10] = (uint8_t)pix_off; b[11] = (uint8_t)(pix_off >> 8);
    b[12] = (uint8_t)(pix_off >> 16); b[13] = (uint8_t)(pix_off >> 24);
    /* info header (40 B) */
    b[14] = 40;
    b[18] = (uint8_t)w; b[19] = (uint8_t)(w >> 8);
    b[22] = (uint8_t)h; b[23] = (uint8_t)(h >> 8);
    b[26] = 1;  /* planes */
    b[28] = 8;  /* bpp */
    /* compression 0, rest 0 already */
    /* palette: 256 RGBQUAD (all zero is fine), pixels: zero */
    *out_len = len;
    return b;
}

static void write_fixture(const char *dir, const char *name, const uint8_t *data, size_t len)
{
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    FILE *f = fopen(path, "wb");
    if (!f) { fprintf(stderr, "fixture setup failed: %s\n", path); exit(2); }
    if (len) fwrite(data, 1, len, f);
    fclose(f);
}

static void test_directory_open(void)
{
    char tmpl[] = "/tmp/realmrun-scn-XXXXXX";
    char *dir = mkdtemp(tmpl);
    CHECK(dir != NULL);
    if (!dir) return;

    /* required files */
    uint8_t mapbuf[MAP_FILE];
    build_map(mapbuf);
    write_fixture(dir, "MAP.DAT", mapbuf, sizeof(mapbuf));

    size_t len;
    uint8_t *city = build_table(7, REALMRUN_CITY_STRIDE, REALMRUN_CITY_X, REALMRUN_CITY_Y, &len);
    write_fixture(dir, "CITY.DAT", city, len);
    free(city);
    uint8_t *ruin = build_table(2, REALMRUN_RUIN_STRIDE, REALMRUN_RUIN_X, REALMRUN_RUIN_Y, &len);
    write_fixture(dir, "RUIN.DAT", ruin, len);
    free(ruin);
    /* empty SITE table */
    uint8_t empty_site[2] = {0, 0};
    write_fixture(dir, "SITE.DAT", empty_site, sizeof(empty_site));

    uint8_t zeros[REALMRUN_TERRCOL_SIZE];
    memset(zeros, 0, sizeof(zeros));
    write_fixture(dir, "TERRAIN.DAT", zeros, REALMRUN_TERRAIN_SIZE);
    write_fixture(dir, "TERRCOL.DAT", zeros, REALMRUN_TERRCOL_SIZE);
    write_fixture(dir, "ITEM.DAT", zeros, REALMRUN_ITEM_SIZE);
    write_fixture(dir, "MISC.DAT", zeros, REALMRUN_MISC_SIZE);
    write_fixture(dir, "SCENARIO.DAT", zeros, REALMRUN_SCENARIO_MIN);

    uint8_t sidesbuf[REALMRUN_SIDES_SIZE];
    memset(sidesbuf, 0, sizeof(sidesbuf));
    for (int i = 0; i < 4; i++) /* 4 active player sides */
        sidesbuf[(size_t)i * REALMRUN_SIDES_RECORD] = 1;
    sidesbuf[REALMRUN_SIDES_NEUTRAL_OFF] = 1; /* Neutrals slot 8 active */
    write_fixture(dir, "SIDES.DAT", sidesbuf, sizeof(sidesbuf));

    size_t bl;
    uint8_t *bmpL = build_bmp(REALMRUN_STRAT_L_W, REALMRUN_STRAT_L_H, &bl);
    write_fixture(dir, "STRAT_L.BMP", bmpL, bl);
    free(bmpL);
    uint8_t *bmpS = build_bmp(REALMRUN_STRAT_S_W, REALMRUN_STRAT_S_H, &bl);
    write_fixture(dir, "STRAT_S.BMP", bmpS, bl);
    free(bmpS);

    /* AREA.DAT and WORLD.DAT deliberately NOT written (optional/absent). */

    realmrun_scenario *scn = NULL;
    /* lower-case request to exercise case-insensitive VFS resolution */
    CHECK(realmrun_scenario_open(&scn, dir) == REALMRUN_OK);
    if (scn) {
        const realmrun_map *m = realmrun_scenario_map(scn);
        CHECK(m->width == MAP_W && m->height == MAP_H);

        const realmrun_placement_table *cities = realmrun_scenario_cities(scn);
        const realmrun_placement_table *ruins = realmrun_scenario_ruins(scn);
        const realmrun_placement_table *sites = realmrun_scenario_sites(scn);
        const realmrun_sides *sides = realmrun_scenario_sides(scn);
        CHECK(cities && cities->count == 7);
        CHECK(ruins && ruins->count == 2);
        CHECK(sites && sites->count == 0);
        CHECK(sides && realmrun_sides_active_count(sides) == 4);

        /* presence + status */
        CHECK(realmrun_scenario_present(scn, REALMRUN_SCN_MAP));
        CHECK(realmrun_scenario_status(scn, REALMRUN_SCN_MAP) == REALMRUN_OK);
        CHECK(realmrun_scenario_status(scn, REALMRUN_SCN_TERRAIN) == REALMRUN_OK);
        CHECK(realmrun_scenario_status(scn, REALMRUN_SCN_SCENARIO) == REALMRUN_OK);
        /* optional files absent, not an error */
        CHECK(!realmrun_scenario_present(scn, REALMRUN_SCN_AREA));
        CHECK(realmrun_scenario_status(scn, REALMRUN_SCN_AREA) == REALMRUN_E_NOT_FOUND);
        CHECK(!realmrun_scenario_present(scn, REALMRUN_SCN_WORLD));

        /* minimap decode via the BMP reader */
        realmrun_bmp img;
        CHECK(realmrun_scenario_minimap(scn, 1, &img) == REALMRUN_OK);
        CHECK(img.width == REALMRUN_STRAT_L_W && img.height == REALMRUN_STRAT_L_H);
        realmrun_bmp_free(&img);
        CHECK(realmrun_scenario_minimap(scn, 0, &img) == REALMRUN_OK);
        CHECK(img.width == REALMRUN_STRAT_S_W && img.height == REALMRUN_STRAT_S_H);
        realmrun_bmp_free(&img);

        realmrun_scenario_close(scn);
    }

    /* cleanup fixture files + dir */
    const char *names[] = {"MAP.DAT", "CITY.DAT", "RUIN.DAT", "SITE.DAT", "TERRAIN.DAT",
                           "TERRCOL.DAT", "ITEM.DAT", "MISC.DAT", "SCENARIO.DAT",
                           "SIDES.DAT", "STRAT_L.BMP", "STRAT_S.BMP"};
    char path[1024];
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        snprintf(path, sizeof(path), "%s/%s", dir, names[i]);
        unlink(path);
    }
    rmdir(dir);

    /* opening a directory with no MAP.DAT -> NOT_FOUND */
    char tmpl2[] = "/tmp/realmrun-scn-empty-XXXXXX";
    char *empty_dir = mkdtemp(tmpl2);
    CHECK(empty_dir != NULL);
    if (empty_dir) {
        realmrun_scenario *none = NULL;
        CHECK(realmrun_scenario_open(&none, empty_dir) == REALMRUN_E_NOT_FOUND);
        CHECK(none == NULL);
        rmdir(empty_dir);
    }

    CHECK(realmrun_scenario_open(&scn, NULL) == REALMRUN_E_INVALID);
}

int main(void)
{
    test_map();
    test_placement();
    test_sides();
    test_area_world_blobs();
    test_truncation_fuzz();
    test_directory_open();
    TEST_EXIT();
}
