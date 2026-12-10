/* SPDX-License-Identifier: GPL-3.0-or-later */
/* T-M4-03 map renderer tests. All fixtures are built at test runtime from the
 * S-M4-01 / S-M4-01c measured rules - no game bytes, names or palette entries
 * are ever copied. Pure C11, no SDL; renders into an 8-bit indexed buffer. */
#include "test_util.h"

#include <stdint.h>
#include <string.h>

#include "../src/core/map_render.h"
#include "../src/core/scenario.h"

static void put_u16le(uint8_t *buf, size_t off, uint16_t v)
{
    buf[off + 0] = (uint8_t)(v & 0xFF);
    buf[off + 1] = (uint8_t)(v >> 8);
}

/* ---- MAP.DAT builder (W,H -> stride = nextPow2(W)) ---- */
#define MAP_W 5
#define MAP_H 6
#define MAP_STRIDE 8
#define MAP_FILE (REALMRUN_MAP_HEADER + MAP_STRIDE * MAP_H * REALMRUN_MAP_CELL) /* 498 */

/* Three horizontal class bands: rows 0-1 class 0, rows 2-3 class 1, rows 4-5
 * class 2. +0 graphic varies by column; +2 area = row; +3/+9 left zero. */
static void build_map(uint8_t *buf)
{
    memset(buf, 0, MAP_FILE);
    put_u16le(buf, 0, MAP_W);
    put_u16le(buf, 2, MAP_H);
    put_u16le(buf, 4, MAP_STRIDE);
    put_u16le(buf, 6, 3);
    put_u16le(buf, 8, MAP_STRIDE * MAP_H);
    put_u16le(buf, 10, REALMRUN_MAP_MINI_H);
    put_u16le(buf, 12, REALMRUN_MAP_MINI_W);
    for (unsigned y = 0; y < MAP_H; y++)
        for (unsigned x = 0; x < MAP_W; x++) {
            uint8_t *c = buf + REALMRUN_MAP_HEADER + ((size_t)y * MAP_STRIDE + x) * REALMRUN_MAP_CELL;
            c[REALMRUN_CELL_GRAPHIC] = (uint8_t)x;      /* fine variant */
            c[REALMRUN_CELL_CLASS] = (uint8_t)(y / 2);  /* 0,1,2 bands */
            c[REALMRUN_CELL_AREA] = (uint8_t)y;         /* area index */
        }
}

static uint8_t *cell_at(uint8_t *buf, unsigned x, unsigned y)
{
    return buf + REALMRUN_MAP_HEADER + ((size_t)y * MAP_STRIDE + x) * REALMRUN_MAP_CELL;
}

/* ---- TERRCOL.DAT builder: populate `n` records, ramp[s] = base(r)+2*s ---- */
static void build_terrcol(uint8_t *buf, unsigned n)
{
    memset(buf, 0, REALMRUN_TERRCOL_SIZE);
    for (unsigned r = 0; r < n && r < REALMRUN_TERRCOL_RECORDS; r++) {
        uint8_t *rec = buf + REALMRUN_TERRCOL_HEADER + (size_t)r * REALMRUN_TERRCOL_STRIDE;
        for (unsigned s = 0; s < REALMRUN_TERRCOL_RAMP; s++)
            put_u16le(rec, (size_t)s * 2u, (uint16_t)(10 + r * 40 + s * 2)); /* <=255 */
    }
}

static int ramp_val(unsigned r, unsigned s)
{
    return (int)(10 + r * 40 + s * 2);
}

/* ---- a CITY.DAT with one city at (cx,cy) ---- */
static void build_city(uint8_t *buf, size_t *len, uint16_t cx, uint16_t cy)
{
    *len = 2 + REALMRUN_CITY_STRIDE;
    memset(buf, 0, *len);
    put_u16le(buf, 0, 1);
    put_u16le(buf, 2 + REALMRUN_CITY_X, cx);
    put_u16le(buf, 2 + REALMRUN_CITY_Y, cy);
}

/* ================================================================ */
static void test_terrcol(void)
{
    uint8_t buf[REALMRUN_TERRCOL_SIZE];
    build_terrcol(buf, 3);

    realmrun_terrcol tc;
    CHECK(realmrun_terrcol_parse(buf, sizeof(buf), &tc) == REALMRUN_OK);
    CHECK(tc.populated == 3);
    CHECK(realmrun_terrcol_ramp(&tc, 0, 0) == ramp_val(0, 0));
    CHECK(realmrun_terrcol_ramp(&tc, 2, 6) == ramp_val(2, 6));
    /* out-of-range slot / shade, and an unpopulated slot -> -1 */
    CHECK(realmrun_terrcol_ramp(&tc, REALMRUN_TERRCOL_RECORDS, 0) == -1);
    CHECK(realmrun_terrcol_ramp(&tc, 0, REALMRUN_TERRCOL_RAMP) == -1);
    CHECK(realmrun_terrcol_ramp(&tc, 5, 0) == -1); /* populated only 0..2 */

    /* an entry > 255 is not a valid palette index -> -1 for that shade */
    uint8_t over[REALMRUN_TERRCOL_SIZE];
    build_terrcol(over, 1);
    put_u16le(over + REALMRUN_TERRCOL_HEADER, 2u * 2u, 300); /* record 0, shade 2 */
    realmrun_terrcol tc2;
    CHECK(realmrun_terrcol_parse(over, sizeof(over), &tc2) == REALMRUN_OK);
    CHECK(realmrun_terrcol_ramp(&tc2, 0, 2) == -1);
    CHECK(realmrun_terrcol_ramp(&tc2, 0, 1) == ramp_val(0, 1)); /* neighbours fine */

    /* size validation */
    realmrun_terrcol bad;
    CHECK(realmrun_terrcol_parse(buf, REALMRUN_TERRCOL_SIZE - 1, &bad) == REALMRUN_E_TRUNCATED);
    CHECK(realmrun_terrcol_parse(buf, REALMRUN_TERRCOL_SIZE + 1, &bad) == REALMRUN_E_INVALID);
}

static void test_tile_color(void)
{
    uint8_t mbuf[MAP_FILE];
    build_map(mbuf);
    realmrun_map map;
    CHECK(realmrun_map_parse(mbuf, sizeof(mbuf), &map) == REALMRUN_OK);

    uint8_t tbuf[REALMRUN_TERRCOL_SIZE];
    build_terrcol(tbuf, 3);
    realmrun_terrcol tc;
    CHECK(realmrun_terrcol_parse(tbuf, sizeof(tbuf), &tc) == REALMRUN_OK);

    realmrun_map_scene scene;
    memset(&scene, 0, sizeof(scene));
    scene.map = &map;
    scene.terrcol = &tc;

    realmrun_map_view v;
    realmrun_map_view_init(&v, 40, 40, 4);

    /* colour per class: class 0 band vs class 1 band differ (different ramp). */
    uint8_t c0 = realmrun_map_tile_color(&scene, &v, 0, 0); /* class 0 graphic 0 */
    uint8_t c1 = realmrun_map_tile_color(&scene, &v, 0, 2); /* class 1 graphic 0 */
    CHECK(c0 == ramp_val(0, 0));
    CHECK(c1 == ramp_val(1, 0));
    CHECK(c0 != c1);

    /* glyph variation by +0: same class, different graphic -> different shade. */
    uint8_t g0 = realmrun_map_tile_color(&scene, &v, 0, 0); /* graphic 0 -> shade 0 */
    uint8_t g3 = realmrun_map_tile_color(&scene, &v, 3, 0); /* graphic 3 -> shade 3 */
    CHECK(g0 == ramp_val(0, 0));
    CHECK(g3 == ramp_val(0, 3));
    CHECK(g0 != g3);

    /* area shading toggle: shade picked by +2 instead of +0. Tile (0,2): class 1,
     * graphic 0 (shade 0), area 2 (shade 2) -> colour changes when enabled. */
    uint8_t noarea = realmrun_map_tile_color(&scene, &v, 0, 2);
    v.shade_areas = 1;
    uint8_t area = realmrun_map_tile_color(&scene, &v, 0, 2);
    v.shade_areas = 0;
    CHECK(noarea == ramp_val(1, 0));
    CHECK(area == ramp_val(1, 2));
    CHECK(noarea != area);

    /* out-of-range class -> fallback. Set a tile's class to 99 (>=23). */
    *(cell_at(mbuf, 1, 0) + REALMRUN_CELL_CLASS) = 99;
    CHECK(realmrun_map_tile_color(&scene, &v, 1, 0) == v.fallback_color);
    /* unpopulated slot (class 5, slot not populated) -> fallback. */
    *(cell_at(mbuf, 2, 0) + REALMRUN_CELL_CLASS) = 5;
    CHECK(realmrun_map_tile_color(&scene, &v, 2, 0) == v.fallback_color);

    /* no TERRCOL at all -> everything is fallback. */
    scene.terrcol = NULL;
    CHECK(realmrun_map_tile_color(&scene, &v, 0, 0) == v.fallback_color);

    /* padding / out-of-range tiles -> bg. */
    scene.terrcol = &tc;
    CHECK(realmrun_map_tile_color(&scene, &v, MAP_W, 0) == v.bg_color);     /* padding col */
    CHECK(realmrun_map_tile_color(&scene, &v, 0, MAP_H) == v.bg_color);     /* below map */

    /* Packed terrain slot takes precedence over class even without sprites. */
    scene.sprites = NULL;
    v.shade_areas = 0;
    uint8_t *cell = cell_at(mbuf, 2, 0);
    cell[REALMRUN_CELL_GRAPHIC] = (uint8_t)(2u | (3u << 5));
    cell[REALMRUN_CELL_CLASS] = 1u;
    unsigned shade = cell[REALMRUN_CELL_GRAPHIC] % REALMRUN_TERRCOL_RAMP;

    scene.use_slot0 = 1;
    uint8_t slot_color = realmrun_map_tile_color(&scene, &v, 2, 0);
    CHECK(slot_color == ramp_val(2, shade));
    CHECK(slot_color == realmrun_terrcol_ramp(&tc, 2, shade));

    scene.use_slot0 = 0;
    uint8_t class_color = realmrun_map_tile_color(&scene, &v, 2, 0);
    CHECK(class_color == ramp_val(1, shade));
    CHECK(slot_color != class_color);
}

static void test_render_and_overlays(void)
{
    uint8_t mbuf[MAP_FILE];
    build_map(mbuf);
    /* structure +3 at (0,0) = city, road +9 at tile (1,0). */
    *(cell_at(mbuf, 0, 0) + REALMRUN_CELL_STRUCTURE) = REALMRUN_STRUCT_CITY;
    *(cell_at(mbuf, 1, 0) + REALMRUN_CELL_ROAD) = 1;
    realmrun_map map;
    CHECK(realmrun_map_parse(mbuf, sizeof(mbuf), &map) == REALMRUN_OK);

    uint8_t tbuf[REALMRUN_TERRCOL_SIZE];
    build_terrcol(tbuf, 3);
    realmrun_terrcol tc;
    CHECK(realmrun_terrcol_parse(tbuf, sizeof(tbuf), &tc) == REALMRUN_OK);

    /* one city placement at (3,1) with no +3 byte set there. */
    uint8_t cbuf[2 + REALMRUN_CITY_STRIDE];
    size_t clen;
    build_city(cbuf, &clen, 3, 1);
    realmrun_placement_table cities;
    CHECK(realmrun_city_table_parse(cbuf, clen, &map, &cities) == REALMRUN_OK);

    realmrun_map_scene scene;
    memset(&scene, 0, sizeof(scene));
    scene.map = &map;
    scene.terrcol = &tc;
    scene.cities = &cities;

    realmrun_map_view v;
    realmrun_map_view_init(&v, 64, 48, 4); /* map px = 20x24 */

    enum { FB_W = 64, FB_H = 48 };
    uint8_t fb[FB_W * FB_H];
    memset(fb, 0xEE, sizeof(fb)); /* sentinel */

    realmrun_map_render(&v, &scene, fb, FB_W, FB_H, 0, 0);
    CHECK(v.dirty == 0); /* render clears dirty */

#define PIX(x, y) fb[(y) * FB_W + (x)]
    /* base tile fill: tile (0,2) class 1 graphic 0 -> ramp(1,0), px (0..3, 8..11). */
    CHECK(PIX(0, 8) == (uint8_t)ramp_val(1, 0));

    /* +3 city marker at tile (0,0): centred 2x2 at px (1,1). */
    CHECK(PIX(1, 1) == v.city_color);
    /* road at tile (1,0): cross centre px (5,1) (thick 1, off 1) in road colour. */
    CHECK(PIX(5, 1) == v.road_color);
    /* placement-table city at (3,1): tile px origin (12,4), centre marker (13,5). */
    CHECK(PIX(13, 5) == v.city_color);

    /* padding column x>=W is never rendered: map px width is 20 (W*tile_px), so
     * px x=20 inside the viewport stays background, not a class-0 ramp colour. */
    CHECK(PIX(20, 0) == v.bg_color);
    CHECK(PIX(20, 0) != (uint8_t)ramp_val(0, 0));
    /* area below the map (y>=24) is background. */
    CHECK(PIX(0, 24) == v.bg_color);
#undef PIX

    /* determinism: a second render of the same state is byte-identical (the PPM
     * dump is a straight palette lookup over this buffer, so it is deterministic
     * iff the framebuffer is). */
    uint8_t fb2[FB_W * FB_H];
    memset(fb2, 0x11, sizeof(fb2));
    realmrun_map_render(&v, &scene, fb2, FB_W, FB_H, 0, 0);
    CHECK(memcmp(fb, fb2, sizeof(fb)) == 0);

    /* ruin via +3, drawn even without a RUIN.DAT table. */
    *(cell_at(mbuf, 4, 5) + REALMRUN_CELL_STRUCTURE) = REALMRUN_STRUCT_RUIN;
    realmrun_map_render(&v, &scene, fb, FB_W, FB_H, 0, 0);
    /* tile (4,5) origin px (16,20), centre marker (17,21). */
    CHECK(fb[21 * FB_W + 17] == v.ruin_color);
}

static void test_scroll_zoom_clamp(void)
{
    /* bigger map so the viewport can actually scroll: W=20 H=20 stride 32. */
    enum { W = 20, H = 20, STRIDE = 32 };
    size_t mlen = REALMRUN_MAP_HEADER + (size_t)STRIDE * H * REALMRUN_MAP_CELL;
    uint8_t *mbuf = calloc(1, mlen);
    CHECK(mbuf != NULL);
    put_u16le(mbuf, 0, W);
    put_u16le(mbuf, 2, H);
    put_u16le(mbuf, 4, STRIDE);
    put_u16le(mbuf, 6, 5); /* log2(32) */
    put_u16le(mbuf, 8, STRIDE * H);
    put_u16le(mbuf, 10, REALMRUN_MAP_MINI_H);
    put_u16le(mbuf, 12, REALMRUN_MAP_MINI_W);
    realmrun_map map;
    CHECK(realmrun_map_parse(mbuf, mlen, &map) == REALMRUN_OK);

    realmrun_map_view v;
    realmrun_map_view_init(&v, 40, 30, 8); /* map px = 160x160 */

    /* scroll past the far edge clamps to (mpw-view_w, mph-view_h) = (120,130). */
    CHECK(realmrun_map_view_scroll_by(&v, &map, 10000, 10000) == 1);
    CHECK(v.scroll_x == 120 && v.scroll_y == 130);
    CHECK(v.dirty == 1);
    /* already at the edge: a further positive scroll is a no-op (no redraw). */
    CHECK(realmrun_map_view_scroll_by(&v, &map, 10000, 10000) == 0);
    /* scroll back past 0 clamps to 0. */
    CHECK(realmrun_map_view_scroll_by(&v, &map, -10000, -10000) == 1);
    CHECK(v.scroll_x == 0 && v.scroll_y == 0);
    CHECK(realmrun_map_view_scroll_by(&v, &map, -5, -5) == 0); /* already at 0 */

    /* zoom in keeps centre tile and clamps; a no-op zoom returns 0. */
    realmrun_map_view_center_on_tile(&v, &map, 10, 10);
    long before_cx = (v.scroll_x + v.view_w / 2) / v.tile_px;
    CHECK(realmrun_map_view_set_zoom(&v, &map, 16) == 1);
    CHECK(v.tile_px == 16);
    long after_cx = (v.scroll_x + v.view_w / 2) / v.tile_px;
    CHECK(before_cx == after_cx); /* centre tile preserved */
    CHECK(realmrun_map_view_set_zoom(&v, &map, 16) == 0); /* unchanged */

    /* a map smaller than the viewport pins scroll to 0. */
    realmrun_map_view sv;
    realmrun_map_view_init(&sv, 400, 400, 4);
    CHECK(realmrun_map_view_scroll_by(&sv, &map, 100, 100) == 0);
    CHECK(sv.scroll_x == 0 && sv.scroll_y == 0);

    free(mbuf);
}

static void test_minimap(void)
{
    uint8_t mbuf[MAP_FILE];
    build_map(mbuf);
    realmrun_map map;
    CHECK(realmrun_map_parse(mbuf, sizeof(mbuf), &map) == REALMRUN_OK);
    uint8_t tbuf[REALMRUN_TERRCOL_SIZE];
    build_terrcol(tbuf, 3);
    realmrun_terrcol tc;
    CHECK(realmrun_terrcol_parse(tbuf, sizeof(tbuf), &tc) == REALMRUN_OK);

    realmrun_map_scene scene;
    memset(&scene, 0, sizeof(scene));
    scene.map = &map;
    scene.terrcol = &tc;

    realmrun_map_view v;
    realmrun_map_view_init(&v, 40, 30, 8);

    enum { FB_W = 32, FB_H = 32 };
    uint8_t fb[FB_W * FB_H];

    /* synthesized (no STRAT bmp): each minimap pixel = tile_color of its tile. */
    memset(fb, 0, sizeof(fb));
    realmrun_minimap_cfg cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.dst_x = 0;
    cfg.dst_y = 0;
    cfg.dst_w = 10;
    cfg.dst_h = 12;
    realmrun_map_render_minimap(&v, &scene, NULL, &cfg, fb, FB_W, FB_H);
    {
        /* pixel (0,0) -> tile (0,0); pixel (0,11) -> tile (0, 11*6/12=5). */
        unsigned t0x = 0, t0y = 0;
        CHECK(fb[0 * FB_W + 0] == realmrun_map_tile_color(&scene, &v, t0x, t0y));
        CHECK(fb[11 * FB_W + 0] == realmrun_map_tile_color(&scene, &v, 0, 5));
    }

    /* STRAT bmp blit: a 2x2 image scaled into a 4x4 rect, nearest. */
    realmrun_bmp strat;
    memset(&strat, 0, sizeof(strat));
    uint8_t px[4] = {10, 20, 30, 40};
    strat.width = 2;
    strat.height = 2;
    strat.pixels = px;
    memset(fb, 0, sizeof(fb));
    cfg.dst_w = 4;
    cfg.dst_h = 4;
    realmrun_map_render_minimap(&v, &scene, &strat, &cfg, fb, FB_W, FB_H);
    CHECK(fb[0 * FB_W + 0] == 10); /* src (0,0) */
    CHECK(fb[0 * FB_W + 2] == 20); /* src (1,0) */
    CHECK(fb[2 * FB_W + 0] == 30); /* src (0,1) */
    CHECK(fb[2 * FB_W + 2] == 40); /* src (1,1) */

    /* viewport rectangle outline on a scrollable map. */
    enum { BW = 20, BH = 20, BSTRIDE = 32 };
    size_t blen = REALMRUN_MAP_HEADER + (size_t)BSTRIDE * BH * REALMRUN_MAP_CELL;
    uint8_t *bbuf = calloc(1, blen);
    CHECK(bbuf != NULL);
    put_u16le(bbuf, 0, BW);
    put_u16le(bbuf, 2, BH);
    put_u16le(bbuf, 4, BSTRIDE);
    put_u16le(bbuf, 6, 5);
    put_u16le(bbuf, 8, BSTRIDE * BH);
    put_u16le(bbuf, 10, REALMRUN_MAP_MINI_H);
    put_u16le(bbuf, 12, REALMRUN_MAP_MINI_W);
    realmrun_map bmap;
    CHECK(realmrun_map_parse(bbuf, blen, &bmap) == REALMRUN_OK);
    realmrun_map_scene bscene;
    memset(&bscene, 0, sizeof(bscene));
    bscene.map = &bmap;
    realmrun_map_view bv;
    realmrun_map_view_init(&bv, 40, 30, 8); /* map px 160x160 */

    memset(fb, 0, sizeof(fb));
    realmrun_minimap_cfg vc;
    memset(&vc, 0, sizeof(vc));
    vc.dst_x = 0;
    vc.dst_y = 0;
    vc.dst_w = 20;
    vc.dst_h = 20;
    vc.border_color = 200;
    vc.draw_viewport_rect = 1;
    realmrun_map_render_minimap(&bv, &bscene, NULL, &vc, fb, FB_W, FB_H);
    /* at scroll (0,0) the rect's top-left corner is the minimap origin. */
    CHECK(fb[0 * FB_W + 0] == 200);

    /* click-to-jump mapping: corners of the minimap map to tile corners. */
    unsigned tx = 99, ty = 99;
    CHECK(realmrun_map_minimap_pick(&vc, &bmap, 0, 0, &tx, &ty) == 1);
    CHECK(tx == 0 && ty == 0);
    CHECK(realmrun_map_minimap_pick(&vc, &bmap, 19, 19, &tx, &ty) == 1);
    CHECK(tx == 19 && ty == 19);
    CHECK(realmrun_map_minimap_pick(&vc, &bmap, -1, 0, &tx, &ty) == 0);  /* outside */
    CHECK(realmrun_map_minimap_pick(&vc, &bmap, 20, 0, &tx, &ty) == 0);  /* outside */

    free(bbuf);
}

/* render into an undersized framebuffer: must clip, never over-write (ASan). */
static void test_clip_safety(void)
{
    uint8_t mbuf[MAP_FILE];
    build_map(mbuf);
    realmrun_map map;
    CHECK(realmrun_map_parse(mbuf, sizeof(mbuf), &map) == REALMRUN_OK);
    realmrun_map_scene scene;
    memset(&scene, 0, sizeof(scene));
    scene.map = &map;

    realmrun_map_view v;
    realmrun_map_view_init(&v, 100, 100, 8); /* view bigger than fb */

    enum { FB_W = 10, FB_H = 10 };
    uint8_t fb[FB_W * FB_H];
    memset(fb, 0, sizeof(fb));
    /* dst partly off-screen to exercise negative/overflow clipping. */
    realmrun_map_render(&v, &scene, fb, FB_W, FB_H, -4, -4);

    realmrun_minimap_cfg cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.dst_x = 6;
    cfg.dst_y = 6;
    cfg.dst_w = 20; /* runs past the 10x10 fb */
    cfg.dst_h = 20;
    cfg.draw_viewport_rect = 1;
    cfg.border_color = 7;
    realmrun_map_render_minimap(&v, &scene, NULL, &cfg, fb, FB_W, FB_H);
    CHECK(1); /* reached here without an out-of-bounds write */
}

static void test_sprite_road_woods_and_site_bounds(void)
{
    uint8_t mbuf[MAP_FILE];
    build_map(mbuf);
    for (int x = 0; x < 5; x++) {
        uint8_t *cx = cell_at(mbuf, x, 0);
        cx[0] = 0;
        cx[1] = 0;
    }
    /* Tile (0,0): road_p (sc=1, w8=0x0021 -> rsheet=1, rsub=1) */
    uint8_t *c00 = cell_at(mbuf, 0, 0);
    c00[REALMRUN_CELL_STRUCTURE] = 1u;
    c00[8] = 0x21u; c00[9] = 0x00u;

    /* Tile (1,0): city tile (sc=3, w8=0x0240 -> cell[9]=2 != 0, must NOT draw road) */
    uint8_t *c10 = cell_at(mbuf, 1, 0);
    c10[REALMRUN_CELL_STRUCTURE] = REALMRUN_STRUCT_CITY;
    c10[8] = 0x40u; c10[9] = 0x02u;

    /* Tile (2,0): woods overlay (sc=0x40, cell[6]=(2<<3)) */
    uint8_t *c20 = cell_at(mbuf, 2, 0);
    c20[REALMRUN_CELL_STRUCTURE] = 0x40u;
    c20[6] = (uint8_t)(2u << 3);

    realmrun_map map;
    CHECK(realmrun_map_parse(mbuf, sizeof(mbuf), &map) == REALMRUN_OK);

    realmrun_map_sprites sp;
    memset(&sp, 0, sizeof(sp));
    sp.any_loaded = 1;

    uint8_t terr_px[384 * 192];
    memset(terr_px, 10, sizeof(terr_px));
    sp.have_terrain[0] = 1;
    sp.terrain[0].width = 384;
    sp.terrain[0].height = 192;
    sp.terrain[0].pixels = terr_px;
    for (int i = 0; i < 256; i++) sp.terrain_lut[0][i] = (uint8_t)i;

    uint8_t road_px[384 * 192];
    memset(road_px, 20, sizeof(road_px));
    sp.have_road = 1;
    sp.road.width = 384;
    sp.road.height = 192;
    sp.road.pixels = road_px;
    for (int i = 0; i < 256; i++) sp.road_lut[i] = (uint8_t)i;

    uint8_t road_p_px[384 * 192];
    memset(road_p_px, 30, sizeof(road_p_px));
    sp.have_road_p = 1;
    sp.road_p.width = 384;
    sp.road_p.height = 192;
    sp.road_p.pixels = road_p_px;
    for (int i = 0; i < 256; i++) sp.road_p_lut[i] = (uint8_t)i;

    uint8_t woods_px[384 * 192];
    memset(woods_px, 40, sizeof(woods_px));
    sp.have_woods = 1;
    sp.woods.width = 384;
    sp.woods.height = 192;
    sp.woods.pixels = woods_px;
    for (int i = 0; i < 256; i++) sp.woods_lut[i] = (uint8_t)i;

    /* 96x192 site sheet: left 48x48 = 50 (intact), right 48x48 = 60 (razed) */
    uint8_t site_px[96 * 192];
    for (int y = 0; y < 192; y++) {
        for (int x = 0; x < 96; x++)
            site_px[y * 96 + x] = (x < 48) ? 50 : 60;
    }
    sp.have_site[3] = 1;
    sp.site_types[3].width = 96;
    sp.site_types[3].height = 192;
    sp.site_types[3].pixels = site_px;
    for (int i = 0; i < 256; i++) sp.site_lut[3][i] = (uint8_t)i;

    uint8_t site_rec[2 * 154];
    memset(site_rec, 0, sizeof(site_rec));
    site_rec[144] = 3; /* shrine slot */
    put_u16le(site_rec, 148, 3); /* tx = 3 */
    put_u16le(site_rec, 150, 0); /* ty = 0 */
    realmrun_placement_table sites;
    memset(&sites, 0, sizeof(sites));
    sites.count = 1;
    sites.stride = 154;
    sites.x_off = 148;
    sites.y_off = 150;
    sites.records = site_rec;

    realmrun_map_scene scene;
    memset(&scene, 0, sizeof(scene));
    scene.map = &map;
    scene.sprites = &sp;
    scene.sites = &sites;

    realmrun_map_view v;
    realmrun_map_view_init(&v, 240, 48, 48);
    uint8_t fb[240 * 48];
    memset(fb, 0, sizeof(fb));
    realmrun_map_render(&v, &scene, fb, 240, 48, 0, 0);

    /* Tile (0,0) drew road_p (30), NOT road (20) */
    CHECK(fb[10 * 240 + 10] == 30);
    /* Tile (1,0) is sc=3 city with cell[9]=2: must NOT draw road (20) over base terrain (10) */
    CHECK(fb[10 * 240 + 58] == 10);
    /* Tile (2,0) drew woods overlay (40) */
    CHECK(fb[10 * 240 + 106] == 40);
    /* Tile (3,0) drew intact site (50), and tile (4,0) stayed base terrain (10), NOT razed half (60) */
    CHECK(fb[10 * 240 + 154] == 50);
    CHECK(fb[10 * 240 + 202] == 10);

    uint8_t site_razed[1] = {1};
    scene.site_razed = site_razed;
    scene.site_razed_count = sizeof(site_razed);
    site_rec[154 + 144] = 3;
    put_u16le(site_rec, 154 + 148, 4);
    sites.count = 2;
    memset(fb, 0, sizeof(fb));
    realmrun_map_render(&v, &scene, fb, 240, 48, 0, 0);
    CHECK(fb[10 * 240 + 154] == 60);
    CHECK(fb[10 * 240 + 202] == 50);
}

int main(void)
{
    test_terrcol();
    test_tile_color();
    test_render_and_overlays();
    test_scroll_zoom_clamp();
    test_minimap();
    test_clip_safety();
    test_sprite_road_woods_and_site_bounds();
    TEST_EXIT();
}
