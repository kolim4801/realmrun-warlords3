/* SPDX-License-Identifier: GPL-3.0-or-later */
/* T-M6-05c playable front-end HUD tests (docs/FRONTEND-HUD.md §6).
 * Pure C11, headless software framebuffer, synthetic scenario fixture only
 * (zero original game bytes). */
#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE
#include "test_util.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../src/ui/hud.h"

/* ------------------------------------------------------------------ */
/* Synthetic scenario fixture                                         */
/* ------------------------------------------------------------------ */

typedef struct {
    const char *name;
    uint16_t    x, y;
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
    r[REALMRUN_CITY_OFF_LEVEL]  = 2;
    r[REALMRUN_CITY_OFF_INCOME] = 5;
    r[REALMRUN_CITY_OFF_OWNER]  = (uint8_t)c->side;
    memcpy(r + REALMRUN_CITY_OFF_PROD, "foot", 4);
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

static void make_fixture(char *dir_out, unsigned W, unsigned H, unsigned stride,
                         const city_spec *cities, int ncities,
                         const int *active, int nactive)
{
    const char *tmpdir = getenv("TMPDIR");
    char tmpl[1024];
    int len = snprintf(tmpl, sizeof(tmpl), "%s/realmrun-hud-XXXXXX",
                       tmpdir && *tmpdir ? tmpdir : "/tmp");
    CHECK(len > 0 && (size_t)len < sizeof(tmpl));
    if (len <= 0 || (size_t)len >= sizeof(tmpl)) exit(2);
    char *dir = mkdtemp(tmpl);
    CHECK(dir != NULL);
    if (!dir) exit(2);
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

/* ------------------------------------------------------------------ */
/* Software framebuffer inspection helpers                            */
/* ------------------------------------------------------------------ */

static int count_color_in_rect(const uint8_t *fb, int pitch,
                               int x, int y, int w, int h, uint8_t col)
{
    int n = 0;
    for (int ry = y; ry < y + h; ry++) {
        for (int rx = x; rx < x + w; rx++) {
            if (fb[ry * pitch + rx] == col)
                n++;
        }
    }
    return n;
}

/* Pack the 5x7 glyph cell at (x, y) into a 35-bit mask of `ink` pixels. */
static uint64_t read_cell_5x7(const uint8_t *fb, int pitch, int x, int y, uint8_t ink)
{
    uint64_t mask = 0;
    for (int row = 0; row < 7; row++) {
        for (int col = 0; col < 5; col++) {
            mask <<= 1;
            if (fb[(y + row) * pitch + (x + col)] == ink)
                mask |= 1u;
        }
    }
    return mask;
}

/* Verify that a string rendered at (x, y) has non-empty 5x7 cells for every
 * non-space character, empty 5x7 cells for every space, and an empty cell
 * immediately after the string. */
static void check_text_span(const uint8_t *fb, int pitch, int x, int y,
                            const char *expected, uint8_t ink)
{
    size_t len = strlen(expected);
    for (size_t i = 0; i < len; i++) {
        uint64_t cell = read_cell_5x7(fb, pitch, x + (int)i * 6, y, ink);
        if (expected[i] == ' ') {
            CHECK(cell == 0);
        } else {
            CHECK(cell != 0);
        }
        /* 1px inter-glyph column is never ink. */
        CHECK(count_color_in_rect(fb, pitch, x + (int)i * 6 + 5, y, 1, 7, ink) == 0);
    }
    /* Cell immediately following the string is blank. */
    CHECK(read_cell_5x7(fb, pitch, x + (int)len * 6, y, ink) == 0);
}

/* ------------------------------------------------------------------ */
/* 1. Config & Zero-Init Safe Defaults                                */
/* ------------------------------------------------------------------ */

static void test_config_defaults_and_collision(void)
{
    realmrun_hud_view_model hud;
    realmrun_hud_init(&hud, NULL);
    CHECK(hud.ink == 255);
    CHECK(hud.bg == 0);
    CHECK(hud.frame == 0);
    CHECK(hud.map_dst_x == 0);
    CHECK(hud.map_dst_y == 0);
    CHECK(hud.selected_stack_index == -1);
    for (int i = 0; i < REALMRUN_GAME_MAX_SIDES; i++)
        CHECK(hud.side_colour[i] == (uint8_t)(i + 1));

    realmrun_hud_config zcfg = {0};
    realmrun_hud_init(&hud, &zcfg);
    CHECK(hud.ink == 255);
    CHECK(hud.bg == 0);
    CHECK(hud.frame == 0);
    for (int i = 0; i < REALMRUN_GAME_MAX_SIDES; i++)
        CHECK(hud.side_colour[i] == (uint8_t)(i + 1));

    /* Colliding non-zero ink == bg and ink == frame adjusts bg and frame via ^ 255u. */
    realmrun_hud_config ccfg = {0};
    ccfg.ink = 42;
    ccfg.bg = 42;
    ccfg.frame = 42;
    ccfg.map_dst_x = 8;
    ccfg.map_dst_y = 20;
    ccfg.side_colour[1] = 99;
    realmrun_hud_init(&hud, &ccfg);
    CHECK(hud.ink == 42);
    CHECK(hud.bg == (uint8_t)(42u ^ 255u));
    CHECK(hud.frame == (uint8_t)(42u ^ 255u));
    CHECK(hud.map_dst_x == 8);
    CHECK(hud.map_dst_y == 20);
    CHECK(hud.side_colour[1] == 99);
}

/* ------------------------------------------------------------------ */
/* 2. Strip Values, Side Colours/Icons & Idle Sync = 0 Dirty Rects    */
/* ------------------------------------------------------------------ */

static void test_strip_and_idle_sync(realmrun_frontend_session *fs)
{
    enum { W = REALMRUN_HUD_FB_W, H = REALMRUN_HUD_FB_H };
    uint8_t *fb = calloc((size_t)W * H, 1);
    CHECK(fb != NULL);

    realmrun_redraw rd;
    realmrun_redraw_config rcfg = { .fb_w = W, .fb_h = H,
                                    .timer_period_ms = REALMRUN_REDRAW_TIMER_UNSET };
    realmrun_redraw_init(&rd, &rcfg);

    realmrun_hud_view_model hud;
    realmrun_hud_config hcfg = { .redraw = &rd };
    realmrun_hud_init(&hud, &hcfg);

    /* Initial sync emits 1 dirty rect (the strip). */
    CHECK(realmrun_hud_sync(&hud, fs) == 1);
    CHECK(hud.marks == 1);
    realmrun_redraw_region reg;
    realmrun_redraw_take_region(&rd, &reg);
    CHECK(reg.nrects == 1);
    CHECK(reg.rects[0].x == 0 && reg.rects[0].y == 0 &&
          reg.rects[0].w == W && reg.rects[0].h == REALMRUN_HUD_STRIP_H);

    /* Idle sync with unchanged session state emits 0 dirty rects (D-016). */
    uint64_t marks_before = hud.marks;
    CHECK(realmrun_hud_sync(&hud, fs) == 0);
    CHECK(realmrun_hud_sync(&hud, fs) == 0);
    CHECK(hud.marks == marks_before);
    CHECK(realmrun_redraw_should_present(&rd) == 0);

    /* Round 1, positive gold 150, human side 1 -> "T:01", "SIDE 1 H", "G:150", "[P]PEACE" */
    fs->ai_mask = 0; /* all human */
    fs->session.game.turn = 1;
    fs->session.game.current = 1;
    fs->session.game.sides[1].treasury = 150;
    CHECK(realmrun_hud_sync(&hud, fs) == 1);
    memset(fb, 77, (size_t)W * H);
    realmrun_hud_render(&hud, fs, fb, W, H, W);

    check_text_span(fb, W, 4, 6, "T:01", hud.ink);
    check_text_span(fb, W, 100, 6, "SIDE 1 H", hud.ink);
    check_text_span(fb, W, 324, 6, "G:150", hud.ink);
    check_text_span(fb, W, 482, 6, "[P]PEACE", hud.ink);
    /* Bottom dividing rule at y = 19 is drawn in hud.ink across all 640 cols. */
    CHECK(count_color_in_rect(fb, W, 0, 19, W, 1, hud.ink) == W);

    uint64_t t01_d0 = read_cell_5x7(fb, W, 4 + 2 * 6, 6, hud.ink);
    uint64_t t01_d1 = read_cell_5x7(fb, W, 4 + 3 * 6, 6, hud.ink);

    /* Round 42, zero gold 0 */
    fs->session.game.turn = 42;
    fs->session.game.sides[1].treasury = 0;
    CHECK(realmrun_hud_sync(&hud, fs) == 1);
    realmrun_hud_render(&hud, fs, fb, W, H, W);
    check_text_span(fb, W, 4, 6, "T:42", hud.ink);
    check_text_span(fb, W, 324, 6, "G:0", hud.ink);
    CHECK(read_cell_5x7(fb, W, 4 + 2 * 6, 6, hud.ink) != t01_d0);
    CHECK(read_cell_5x7(fb, W, 4 + 3 * 6, 6, hud.ink) != t01_d1);

    /* Round 999, negative gold -25 */
    fs->session.game.turn = 999;
    fs->session.game.sides[1].treasury = -25;
    CHECK(realmrun_hud_sync(&hud, fs) == 1);
    realmrun_hud_render(&hud, fs, fb, W, H, W);
    check_text_span(fb, W, 4, 6, "T:999", hud.ink);
    check_text_span(fb, W, 324, 6, "G:-25", hud.ink);

    /* Test all human side colours and icon shapes (sides 1..7) vs AI side.
     * For human sides, swatch at (84, 4, 12, 12) contains both side_colour[s]
     * and the procedural icon in hud.ink. For AI sides, swatch has 0 hud.ink
     * pixels inside its interior and text reads "SIDE %d AI". */
    uint64_t icon_sig[8] = {0};
    for (int s = 1; s <= 7; s++) {
        fs->ai_mask = 0;
        fs->session.game.current = s;
        realmrun_hud_sync(&hud, fs);
        realmrun_hud_render(&hud, fs, fb, W, H, W);

        char expected_side[16];
        snprintf(expected_side, sizeof(expected_side), "SIDE %d H", s);
        check_text_span(fb, W, 100, 6, expected_side, hud.ink);
        /* Swatch interior (85, 5, 10, 10) has both side_colour[s] and ink icon pixels. */
        CHECK(count_color_in_rect(fb, W, 85, 5, 10, 10, hud.side_colour[s]) > 0);
        CHECK(count_color_in_rect(fb, W, 85, 5, 10, 10, hud.ink) > 0);
        icon_sig[s] = read_cell_5x7(fb, W, 86, 6, hud.ink);

        /* Now mark side s as AI: swatch interior has 0 ink pixels, label is "SIDE %d AI". */
        fs->ai_mask = (1u << (unsigned)s);
        CHECK(realmrun_hud_sync(&hud, fs) == 1);
        realmrun_hud_render(&hud, fs, fb, W, H, W);
        snprintf(expected_side, sizeof(expected_side), "SIDE %d AI", s);
        check_text_span(fb, W, 100, 6, expected_side, hud.ink);
        CHECK(count_color_in_rect(fb, W, 85, 5, 10, 10, hud.side_colour[s]) == 100);
        CHECK(count_color_in_rect(fb, W, 85, 5, 10, 10, hud.ink) == 0);
    }
    /* Side 7 wraps to icon shape 0 ((7 - 1) % 6 == 0), matching side 1. */
    CHECK(icon_sig[7] == icon_sig[1]);
    /* Shapes 1..6 are distinct from one another. */
    CHECK(icon_sig[1] != icon_sig[2]);
    CHECK(icon_sig[2] != icon_sig[3]);
    CHECK(icon_sig[4] != icon_sig[5]);
    CHECK(icon_sig[5] != icon_sig[6]);

    /* Reset back to round 1, side 1, human. */
    fs->ai_mask = 0;
    fs->session.game.turn = 1;
    fs->session.game.current = 1;
    fs->session.game.sides[1].treasury = 105;
    free(fb);
}

/* ------------------------------------------------------------------ */
/* 3. Stack Markers, Culling, Zoom 8/16/24, Pips, Move Bar, Fog       */
/*    & select_stack Dirty Rects                                      */
/* ------------------------------------------------------------------ */

static void test_stacks_fog_and_selection(realmrun_frontend_session *fs)
{
    enum { W = REALMRUN_HUD_FB_W, H = REALMRUN_HUD_FB_H };
    uint8_t *fb = calloc((size_t)W * H, 1);
    CHECK(fb != NULL);

    realmrun_redraw rd;
    realmrun_redraw_config rcfg = { .fb_w = W, .fb_h = H,
                                    .timer_period_ms = REALMRUN_REDRAW_TIMER_UNSET };
    realmrun_redraw_init(&rd, &rcfg);

    realmrun_hud_view_model hud;
    realmrun_hud_config hcfg = { .redraw = &rd };
    realmrun_hud_init(&hud, &hcfg);

    realmrun_frontend_session_set_viewport(fs, W, H);
    realmrun_game *g = &fs->session.game;
    g->current = 1;
    fs->ai_mask = 0;

    /* Clear all stack slots first. */
    realmrun_stack_pool_init(&g->stacks);

    /* Slot 0: friendly stack (side 1) at (2, 3), count = 5, move = 4 (>0). */
    g->stacks.stacks[0].used = 1;
    g->stacks.stacks[0].side = 1;
    g->stacks.stacks[0].x = 2;
    g->stacks.stacks[0].y = 3;
    g->stacks.stacks[0].count = 5;
    for (int i = 0; i < 5; i++) g->stacks.stacks[0].units[i].move_points = 4;

    /* Slot 1: newly spawned empty slot (used == 1, count == 0) at (3, 3) -> MUST be skipped. */
    g->stacks.stacks[1].used = 1;
    g->stacks.stacks[1].side = 1;
    g->stacks.stacks[1].x = 3;
    g->stacks.stacks[1].y = 3;
    g->stacks.stacks[1].count = 0;

    /* Slot 2: foreign stack (side 2) at (4, 3), count = 2, move = 0 (exhausted). */
    g->stacks.stacks[2].used = 1;
    g->stacks.stacks[2].side = 2;
    g->stacks.stacks[2].x = 4;
    g->stacks.stacks[2].y = 3;
    g->stacks.stacks[2].count = 2;
    g->stacks.stacks[2].units[0].move_points = 0;
    g->stacks.stacks[2].units[1].move_points = 0;

    /* Test under zoom 8, 16, 24 with fog hiding vs revealing foreign stack (4, 3). */
    const unsigned zooms[3] = { 8u, 16u, 24u };
    for (int zi = 0; zi < 3; zi++) {
        unsigned tp = zooms[zi];
        realmrun_map_view_set_zoom(&fs->view, fs->scene.map, tp);
        fs->view.scroll_x = 0;
        fs->view.scroll_y = 0;

        /* Hide (4, 3) from side 1's fog -> foreign stack 2 is NOT drawn. */
        realmrun_fog_begin_turn(&g->fog, 1);
        memset(fb, 99, (size_t)W * H);
        realmrun_hud_sync(&hud, fs);
        realmrun_hud_render(&hud, fs, fb, W, H, W);

        int px0 = 2 * (int)tp, py0 = 3 * (int)tp;
        int px1 = 3 * (int)tp, py1 = 3 * (int)tp;
        int px2 = 4 * (int)tp, py2 = 3 * (int)tp;

        /* Friendly stack at (2, 3) IS drawn even when fog bits are 0. */
        CHECK(count_color_in_rect(fb, W, px0, py0, (int)tp, (int)tp, hud.side_colour[1]) > 0);
        /* Empty slot (used=1, count=0) at (3, 3) is NOT drawn. */
        CHECK(count_color_in_rect(fb, W, px1, py1, (int)tp, (int)tp, hud.side_colour[1]) == 0);
        /* Foreign stack at (4, 3) in fog is NOT drawn. */
        CHECK(count_color_in_rect(fb, W, px2, py2, (int)tp, (int)tp, hud.side_colour[2]) == 0);

        /* Reveal (4, 3) for side 1 -> foreign stack 2 IS now drawn. */
        realmrun_fog_reveal(&g->fog, 1, 4, 3, 0);
        CHECK(realmrun_fog_visible(&g->fog, 1, 4, 3) == 1);
        memset(fb, 99, (size_t)W * H);
        realmrun_hud_render(&hud, fs, fb, W, H, W);
        CHECK(count_color_in_rect(fb, W, px2, py2, (int)tp, (int)tp, hud.side_colour[2]) > 0);

        /* At zoom >= 16, check pips and movement bar:
         * - Stack 0 (move > 0, count = 5): bottom inner row of marker is hud.ink,
         *   and two rows of pips (4 + 1) draw hud.ink inside the banner.
         * - Stack 2 (move == 0, count = 2): bottom inner row of marker is hud.frame (not ink). */
        if (tp >= 16u) {
            int ms = (int)tp - 4;
            if (ms < 12) ms = 12;
            if (ms > 20) ms = 20;
            int mx0 = px0 + ((int)tp - ms) / 2;
            int my0 = py0 + ((int)tp - ms) / 2;
            int mx2 = px2 + ((int)tp - ms) / 2;
            int my2 = py2 + ((int)tp - ms) / 2;

            /* Move bar at my + ms - 2 across width ms - 2: */
            CHECK(count_color_in_rect(fb, W, mx0 + 1, my0 + ms - 2, ms - 2, 1, hud.ink) == ms - 2);
            CHECK(count_color_in_rect(fb, W, mx2 + 1, my2 + ms - 2, ms - 2, 1, hud.ink) == 0);
            CHECK(count_color_in_rect(fb, W, mx2 + 1, my2 + ms - 2, ms - 2, 1, hud.frame) == ms - 2);

            /* Pips: stack 0 has 5 pips (top row of 4 at my0+2, second row of 1 at my0+6). */
            int pip4 = (ms - 4 >= 4 * 4 - 2) ? 2 : 1;
            CHECK(count_color_in_rect(fb, W, mx0 + 2, my0 + 2, ms - 4, 1, hud.ink) == 4 * pip4);
            CHECK(count_color_in_rect(fb, W, mx0 + 2, my0 + 6, ms - 4, 1, hud.ink) == 2);
            /* Stack 2 has 2 pips (single row of 2 at my2+3, second row at my2+6 has 0 ink px). */
            CHECK(count_color_in_rect(fb, W, mx2 + 2, my2 + 3, ms - 4, 1, hud.ink) == 4);
            CHECK(count_color_in_rect(fb, W, mx2 + 2, my2 + 6, ms - 4, 1, hud.ink) == 0);
        }

        int inset = tp < 16u ? 1 : 2;
        int mx0 = px0 + inset, my0 = py0 + inset;
        CHECK(fb[my0 * W + mx0] == hud.frame);
        hud.march_interp_active = 1;
        hud.march_interp_stack = 0;
        hud.march_interp_ox = 3;
        hud.march_interp_oy = -2;
        memset(fb, 99, (size_t)W * H);
        realmrun_hud_render(&hud, fs, fb, W, H, W);
        CHECK(fb[(my0 - 2) * W + mx0 + 3] == hud.frame);
        CHECK(fb[my0 * W + mx0] == 99);
        CHECK(count_color_in_rect(fb, W, px2, py2, (int)tp, (int)tp, hud.side_colour[2]) > 0);
        hud.march_interp_active = 0;
    }

    /* Viewport culling: scroll so tile (2, 3) is off-screen to the left/top;
     * verify stack 0 is culled. */
    realmrun_map_view_set_zoom(&fs->view, fs->scene.map, 16u);
    fs->view.scroll_x = 48; /* tile 2 is at x = 32..47 < scroll_x */
    fs->view.scroll_y = 0;
    memset(fb, 99, (size_t)W * H);
    realmrun_hud_render(&hud, fs, fb, W, H, W);
    CHECK(count_color_in_rect(fb, W, 0, 20, W, H - 20, hud.side_colour[1]) == 0);
    fs->view.scroll_x = 0;

    /* A destination tile outside the viewport can still draw a clipped marker. */
    int view_w = fs->view.view_w;
    fs->view.view_w = 32;
    hud.march_interp_active = 1;
    hud.march_interp_ox = -8;
    hud.march_interp_oy = 0;
    memset(fb, 99, (size_t)W * H);
    realmrun_hud_render(&hud, fs, fb, W, H, W);
    CHECK(fb[51 * W + 31] == hud.side_colour[1]);
    CHECK(fb[51 * W + 32] == 99);
    hud.march_interp_active = 0;
    fs->view.view_w = view_w;

    /* Selected-stack highlight & dirty-rect emission: */
    realmrun_redraw_region reg;
    realmrun_redraw_take_region(&rd, &reg);
    uint64_t marks0 = hud.marks;

    /* Selecting stack 0 emits 1 dirty rect at (32, 48, 16, 16). */
    realmrun_hud_select_stack(&hud, fs, 0);
    CHECK(hud.selected_stack_index == 0);
    CHECK(hud.marks == marks0 + 1);
    realmrun_redraw_take_region(&rd, &reg);
    CHECK(reg.nrects == 1);
    CHECK(reg.rects[0].x == 32 && reg.rects[0].y == 48 &&
          reg.rects[0].w == 16 && reg.rects[0].h == 16);

    /* Re-selecting stack 0 is a no-op (0 dirty rects). */
    realmrun_hud_select_stack(&hud, fs, 0);
    CHECK(hud.marks == marks0 + 1);

    /* Render with stack 0 selected: corner brackets draw hud.ink at tile corners (32, 48) and (47, 63). */
    memset(fb, 99, (size_t)W * H);
    realmrun_hud_render(&hud, fs, fb, W, H, W);
    CHECK(fb[48 * W + 32] == hud.ink);
    CHECK(fb[48 * W + 47] == hud.ink);
    CHECK(fb[63 * W + 32] == hud.ink);
    CHECK(fb[63 * W + 47] == hud.ink);

    /* Switching selection from stack 0 to stack 2 emits 2 dirty rects (old tile + new tile). */
    realmrun_hud_select_stack(&hud, fs, 2);
    CHECK(hud.selected_stack_index == 2);
    CHECK(hud.marks == marks0 + 3);
    realmrun_redraw_take_region(&rd, &reg);
    CHECK(reg.nrects == 2);

    /* Selecting an empty/dead slot (slot 1: used=1, count=0) normalizes to -1 and marks old tile dirty. */
    realmrun_hud_select_stack(&hud, fs, 1);
    CHECK(hud.selected_stack_index == -1);
    CHECK(hud.marks == marks0 + 4);

    realmrun_stack_pool_init(&g->stacks);
    free(fb);
}

/* ------------------------------------------------------------------ */
/* 4. Incoming Peace Queue (Ascending Order), Decline Mask & Pending  */
/* ------------------------------------------------------------------ */

static void test_incoming_peace_queue_and_decline(realmrun_frontend_session *fs)
{
    enum { W = REALMRUN_HUD_FB_W, H = REALMRUN_HUD_FB_H };
    uint8_t *fb = calloc((size_t)W * H, 1);
    CHECK(fb != NULL);

    realmrun_hud_view_model hud;
    realmrun_hud_init(&hud, NULL);

    realmrun_game *g = &fs->session.game;
    realmrun_diplo_state *dip = &fs->session.diplomacy;
    fs->ai_mask = 0; /* human side 1 */
    g->current = 1;
    g->turn = 3;
    g->sides[1].active = 1;
    g->sides[2].active = 1;
    g->sides[3].active = 1;

    /* Sides 2 and 3 both at WAR with side 1 and both offer peace to side 1. */
    realmrun_diplo_declare_war(dip, 1, 2);
    realmrun_diplo_declare_war(dip, 1, 3);
    realmrun_diplo_offer_peace(dip, 3, 1);
    realmrun_diplo_offer_peace(dip, 2, 1);

    /* Sync queues the lowest-numbered offering side first: side 2, then side 3. */
    CHECK(realmrun_hud_sync(&hud, fs) == 1);
    CHECK(hud.peace_pending == 1);
    CHECK(realmrun_hud_blocks_map_input(&hud) == 1);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_INCOMING_PEACE);
    CHECK(hud.dialog.target_side == 2);
    CHECK(hud.dialog.selected_button == 0);

    /* Render incoming modal and verify text + "[!]" badge in strip. */
    realmrun_hud_render(&hud, fs, fb, W, H, W);
    check_text_span(fb, W, 452, 6, "[!]", hud.ink);
    check_text_span(fb, W, 287, 168, "PEACE OFFER", hud.ink);
    check_text_span(fb, W, 218, 202, "SIDE 2 OFFERS PEACE.", hud.ink);

    /* Decline side 2's offer via REALMRUN_HUD_ACT_BACK:
     * - records bit (1 << 2) in declined_peace_mask
     * - relation with side 2 stays WAR
     * - immediately advances modal to side 3's offer! */
    realmrun_hud_result res = REALMRUN_HUD_RES_NONE;
    CHECK(realmrun_hud_apply_action(&hud, fs, REALMRUN_HUD_ACT_BACK, &res) == REALMRUN_OK);
    CHECK(res == REALMRUN_HUD_RES_REDRAW);
    CHECK((hud.declined_peace_mask & (1u << 2)) != 0);
    CHECK(realmrun_diplo_relation_of(dip, 1, 2) == REALMRUN_DIPLO_WAR);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_INCOMING_PEACE);
    CHECK(hud.dialog.target_side == 3);
    CHECK(hud.peace_pending == 1);

    /* Accept side 3's offer via REALMRUN_HUD_ACT_CONFIRM (selected_button == 0):
     * - calls realmrun_diplo_accept_peace(dip, 3, 1) -> relation is PEACE
     * - no more un-declined offers remain -> modal closes and peace_pending becomes 0! */
    CHECK(realmrun_hud_apply_action(&hud, fs, REALMRUN_HUD_ACT_CONFIRM, &res) == REALMRUN_OK);
    CHECK(res == REALMRUN_HUD_RES_PEACE_ACCEPTED);
    CHECK(realmrun_diplo_relation_of(dip, 1, 3) == REALMRUN_DIPLO_PEACE);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_NONE);
    CHECK(realmrun_hud_blocks_map_input(&hud) == 0);
    CHECK(hud.peace_pending == 0);

    /* Calling realmrun_hud_sync again on the SAME turn does NOT re-open side 2's declined offer. */
    CHECK(realmrun_hud_sync(&hud, fs) == 0);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_NONE);
    CHECK(hud.peace_pending == 0);

    /* Advancing to turn 4 clears declined_peace_mask, so side 2's still-pending
     * offer in diplomacy state is surfaced again on the new turn. */
    g->turn = 4;
    CHECK(realmrun_hud_sync(&hud, fs) == 1);
    CHECK(hud.declined_peace_mask == 0);
    CHECK(hud.peace_pending == 1);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_INCOMING_PEACE);
    CHECK(hud.dialog.target_side == 2);

    /* Toggle button focus to [ DECLINE ] (selected_button == 1) and confirm. */
    CHECK(realmrun_hud_apply_action(&hud, fs, REALMRUN_HUD_ACT_RIGHT, &res) == REALMRUN_OK);
    CHECK(hud.dialog.selected_button == 1);
    CHECK(realmrun_hud_apply_action(&hud, fs, REALMRUN_HUD_ACT_CONFIRM, &res) == REALMRUN_OK);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_NONE);
    CHECK(hud.peace_pending == 0);

    /* Clean up peace offer state by accepting peace then resetting. */
    realmrun_diplo_accept_peace(dip, 2, 1);
    free(fb);
}

/* ------------------------------------------------------------------ */
/* 5. Outgoing Peace Dialog, Band Computation & All 9 Band Labels     */
/* ------------------------------------------------------------------ */

static void test_outgoing_peace_dialog_and_bands(realmrun_frontend_session *fs)
{
    enum { W = REALMRUN_HUD_FB_W, H = REALMRUN_HUD_FB_H };
    uint8_t *fb = calloc((size_t)W * H, 1);
    CHECK(fb != NULL);

    realmrun_hud_view_model hud;
    realmrun_hud_init(&hud, NULL);

    realmrun_game *g = &fs->session.game;
    realmrun_diplo_state *dip = &fs->session.diplomacy;
    fs->ai_mask = 0;
    g->current = 1;
    g->turn = 5;
    g->sides[1].active = 1;
    g->sides[2].active = 1;
    g->sides[3].active = 1;

    /* When no sides are at WAR, OPEN_PEACE sets no_war_targets_notice = 1 and opens no modal. */
    realmrun_diplo_make_peace(dip, 1, 2);
    realmrun_diplo_make_peace(dip, 1, 3);
    realmrun_hud_sync(&hud, fs);
    realmrun_hud_result res = REALMRUN_HUD_RES_NONE;
    CHECK(realmrun_hud_apply_action(&hud, fs, REALMRUN_HUD_ACT_OPEN_PEACE, &res) == REALMRUN_OK);
    CHECK(res == REALMRUN_HUD_RES_REDRAW);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_NONE);
    CHECK(hud.no_war_targets_notice == 1);
    realmrun_hud_render(&hud, fs, fb, W, H, W);
    check_text_span(fb, W, 482, 6, "NO TARGETS AT WAR", hud.ink);

    /* Put sides 2 and 3 at WAR with side 1. */
    realmrun_diplo_declare_war(dip, 1, 2);
    realmrun_diplo_declare_war(dip, 1, 3);
    CHECK(realmrun_hud_apply_action(&hud, fs, REALMRUN_HUD_ACT_OPEN_PEACE, &res) == REALMRUN_OK);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_OFFER_PEACE);
    CHECK(hud.dialog.eligible_count == 2);
    CHECK(hud.dialog.eligible_targets[0] == 2);
    CHECK(hud.dialog.eligible_targets[1] == 3);
    CHECK(hud.dialog.target_side == 2);

    /* Cycle targets with RIGHT and LEFT. */
    CHECK(realmrun_hud_apply_action(&hud, fs, REALMRUN_HUD_ACT_RIGHT, &res) == REALMRUN_OK);
    CHECK(hud.dialog.target_side == 3);
    CHECK(realmrun_hud_apply_action(&hud, fs, REALMRUN_HUD_ACT_LEFT, &res) == REALMRUN_OK);
    CHECK(hud.dialog.target_side == 2);

    /* Test all 9 disposition bands (0..8) and verify d(target -> current) direction
     * plus vanilla vs F-03 edge at ire == 4: */
    static const struct {
        int ire;
        const char *expected;
    } band_cases[9] = {
        {  0, "SIDE 2 (CALM)"        },
        {  7, "SIDE 2 (CORDIAL)"     },
        { 12, "SIDE 2 (GUARDED)"     },
        { 17, "SIDE 2 (UNEASY)"      },
        { 25, "SIDE 2 (WARY)"        },
        { 35, "SIDE 2 (IRRITATED)"   },
        { 50, "SIDE 2 (RESENTFUL)"   },
        { 75, "SIDE 2 (BELLIGERENT)" },
        { 95, "SIDE 2 (HOSTILE)"     }
    };
    /* Set d(current -> target) to 95 so we prove the dialog reads d(target -> current), not d(current -> target). */
    dip->disp[1][2] = 95;
    memset(&fs->codepatch, 0, sizeof(fs->codepatch)); /* vanilla */
    for (int b = 0; b < 9; b++) {
        dip->disp[2][1] = band_cases[b].ire;
        realmrun_hud_render(&hud, fs, fb, W, H, W);
        check_text_span(fb, W, 214, 206, band_cases[b].expected, hud.ink);
    }
    /* Verify F-03 edge at ire == 4: CALM (band 0) in vanilla, CORDIAL (band 1) when F-03 is enabled. */
    dip->disp[2][1] = 4;
    memset(&fs->codepatch, 0, sizeof(fs->codepatch));
    realmrun_hud_render(&hud, fs, fb, W, H, W);
    check_text_span(fb, W, 214, 206, "SIDE 2 (CALM)", hud.ink);

    realmrun_codepatch_defaults(&fs->codepatch); /* master=1, diplomacy-mod (F-03)=1 */
    realmrun_hud_render(&hud, fs, fb, W, H, W);
    check_text_span(fb, W, 214, 206, "SIDE 2 (CORDIAL)", hud.ink);
    memset(&fs->codepatch, 0, sizeof(fs->codepatch));

    /* Confirming [ SEND ] (selected_button == 0) offers peace from 1 to 2 and closes the modal. */
    CHECK(realmrun_diplo_peace_offer_pending(dip, 1, 2) == 0);
    CHECK(realmrun_hud_apply_action(&hud, fs, REALMRUN_HUD_ACT_CONFIRM, &res) == REALMRUN_OK);
    CHECK(res == REALMRUN_HUD_RES_PEACE_OFFERED);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_NONE);
    CHECK(realmrun_diplo_peace_offer_pending(dip, 1, 2) == 1);

    /* Re-opening Offer Peace now excludes side 2 (already offered) and lists only side 3. */
    CHECK(realmrun_hud_apply_action(&hud, fs, REALMRUN_HUD_ACT_OPEN_PEACE, &res) == REALMRUN_OK);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_OFFER_PEACE);
    CHECK(hud.dialog.eligible_count == 1);
    CHECK(hud.dialog.target_side == 3);

    /* Cancel via [ CANCEL ] button (UP toggles selected_button to 1, then CONFIRM). */
    CHECK(realmrun_hud_apply_action(&hud, fs, REALMRUN_HUD_ACT_UP, &res) == REALMRUN_OK);
    CHECK(hud.dialog.selected_button == 1);
    CHECK(realmrun_hud_apply_action(&hud, fs, REALMRUN_HUD_ACT_CONFIRM, &res) == REALMRUN_OK);
    CHECK(res == REALMRUN_HUD_RES_REDRAW);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_NONE);
    CHECK(realmrun_diplo_peace_offer_pending(dip, 1, 3) == 0);

    free(fb);
}

/* ------------------------------------------------------------------ */
/* 6. Key & Controller Button Action Table                            */
/* ------------------------------------------------------------------ */

static void test_input_action_table(realmrun_frontend_session *fs)
{
    realmrun_hud_view_model hud;
    realmrun_hud_init(&hud, NULL);

    /* When no modal is open (blocks_map_input == 0): */
    CHECK(realmrun_hud_blocks_map_input(&hud) == 0);
    CHECK(realmrun_hud_key_action(&hud, REALMRUN_KEY_ENTER) == REALMRUN_HUD_ACT_END_TURN);
    CHECK(realmrun_hud_key_action(&hud, REALMRUN_KEY_SPACE) == REALMRUN_HUD_ACT_END_TURN);
    CHECK(realmrun_hud_key_action(&hud, REALMRUN_KEY_ESC)   == REALMRUN_HUD_ACT_BACK);
    CHECK(realmrun_hud_key_action(&hud, 'p')                == REALMRUN_HUD_ACT_OPEN_PEACE);
    CHECK(realmrun_hud_key_action(&hud, 'P')                == REALMRUN_HUD_ACT_OPEN_PEACE);
    CHECK(realmrun_hud_key_action(&hud, REALMRUN_KEY_TAB)   == REALMRUN_HUD_ACT_NONE);
    CHECK(realmrun_hud_key_action(&hud, REALMRUN_KEY_LEFT)  == REALMRUN_HUD_ACT_NONE);
    CHECK(realmrun_hud_key_action(&hud, REALMRUN_KEY_RIGHT) == REALMRUN_HUD_ACT_NONE);
    CHECK(realmrun_hud_key_action(&hud, REALMRUN_KEY_UP)    == REALMRUN_HUD_ACT_NONE);
    CHECK(realmrun_hud_key_action(&hud, REALMRUN_KEY_DOWN)  == REALMRUN_HUD_ACT_NONE);

    CHECK(realmrun_hud_button_action(&hud, REALMRUN_CBTN_START)      == REALMRUN_HUD_ACT_END_TURN);
    CHECK(realmrun_hud_button_action(&hud, REALMRUN_CBTN_Y)          == REALMRUN_HUD_ACT_OPEN_PEACE);
    CHECK(realmrun_hud_button_action(&hud, REALMRUN_CBTN_A)          == REALMRUN_HUD_ACT_NONE);
    CHECK(realmrun_hud_button_action(&hud, REALMRUN_CBTN_B)          == REALMRUN_HUD_ACT_NONE);
    CHECK(realmrun_hud_button_action(&hud, REALMRUN_CBTN_DPAD_LEFT)  == REALMRUN_HUD_ACT_NONE);
    CHECK(realmrun_hud_button_action(&hud, REALMRUN_CBTN_DPAD_RIGHT) == REALMRUN_HUD_ACT_NONE);
    CHECK(realmrun_hud_button_action(&hud, REALMRUN_CBTN_DPAD_UP)    == REALMRUN_HUD_ACT_NONE);
    CHECK(realmrun_hud_button_action(&hud, REALMRUN_CBTN_DPAD_DOWN)  == REALMRUN_HUD_ACT_NONE);

    /* Apply END_TURN when no modal is open returns REALMRUN_HUD_RES_END_TURN. */
    realmrun_hud_result res = REALMRUN_HUD_RES_NONE;
    CHECK(realmrun_hud_apply_action(&hud, fs, REALMRUN_HUD_ACT_END_TURN, &res) == REALMRUN_OK);
    CHECK(res == REALMRUN_HUD_RES_END_TURN);

    /* When a modal IS open (blocks_map_input == 1): */
    hud.dialog.kind = REALMRUN_HUD_MODAL_INCOMING_PEACE;
    hud.dialog.target_side = 2;
    CHECK(realmrun_hud_blocks_map_input(&hud) == 1);
    CHECK(realmrun_hud_key_action(&hud, REALMRUN_KEY_ENTER) == REALMRUN_HUD_ACT_CONFIRM);
    CHECK(realmrun_hud_key_action(&hud, REALMRUN_KEY_SPACE) == REALMRUN_HUD_ACT_NONE);
    CHECK(realmrun_hud_key_action(&hud, REALMRUN_KEY_ESC)   == REALMRUN_HUD_ACT_BACK);
    CHECK(realmrun_hud_key_action(&hud, 'p')                == REALMRUN_HUD_ACT_NONE);
    CHECK(realmrun_hud_key_action(&hud, 'P')                == REALMRUN_HUD_ACT_NONE);
    CHECK(realmrun_hud_key_action(&hud, REALMRUN_KEY_TAB)   == REALMRUN_HUD_ACT_UP);
    CHECK(realmrun_hud_key_action(&hud, REALMRUN_KEY_LEFT)  == REALMRUN_HUD_ACT_LEFT);
    CHECK(realmrun_hud_key_action(&hud, REALMRUN_KEY_RIGHT) == REALMRUN_HUD_ACT_RIGHT);
    CHECK(realmrun_hud_key_action(&hud, REALMRUN_KEY_UP)    == REALMRUN_HUD_ACT_UP);
    CHECK(realmrun_hud_key_action(&hud, REALMRUN_KEY_DOWN)  == REALMRUN_HUD_ACT_DOWN);

    CHECK(realmrun_hud_button_action(&hud, REALMRUN_CBTN_A)          == REALMRUN_HUD_ACT_CONFIRM);
    CHECK(realmrun_hud_button_action(&hud, REALMRUN_CBTN_B)          == REALMRUN_HUD_ACT_BACK);
    CHECK(realmrun_hud_button_action(&hud, REALMRUN_CBTN_START)      == REALMRUN_HUD_ACT_NONE);
    CHECK(realmrun_hud_button_action(&hud, REALMRUN_CBTN_Y)          == REALMRUN_HUD_ACT_NONE);
    CHECK(realmrun_hud_button_action(&hud, REALMRUN_CBTN_DPAD_LEFT)  == REALMRUN_HUD_ACT_LEFT);
    CHECK(realmrun_hud_button_action(&hud, REALMRUN_CBTN_DPAD_RIGHT) == REALMRUN_HUD_ACT_RIGHT);
    CHECK(realmrun_hud_button_action(&hud, REALMRUN_CBTN_DPAD_UP)    == REALMRUN_HUD_ACT_UP);
    CHECK(realmrun_hud_button_action(&hud, REALMRUN_CBTN_DPAD_DOWN)  == REALMRUN_HUD_ACT_DOWN);
}

/* ------------------------------------------------------------------ */
/* 7. Hotseat Banner & Modals Gating                                  */
/* ------------------------------------------------------------------ */

static void test_hotseat_banner_and_modal_blocking(realmrun_frontend_session *fs)
{
    realmrun_seats seats;
    realmrun_seats_init(&seats, 8);
    realmrun_seats_set_hotseat(&seats, 1);
    CHECK(realmrun_seats_assign_human(&seats, 1, "Alice", 1, REALMRUN_INSTANCE_KMT) == REALMRUN_OK);
    CHECK(realmrun_seats_assign_human(&seats, 2, "Bob", 2, REALMRUN_INSTANCE_KMT) == REALMRUN_OK);
    realmrun_frontend_session_attach_seats(fs, &seats);

    /* Queue an incoming peace offer from side 2 to current side 1 while banner is up. */
    realmrun_diplo_state *dip = &fs->session.diplomacy;
    realmrun_diplo_declare_war(dip, 1, 2);
    realmrun_diplo_offer_peace(dip, 2, 1);

    realmrun_hud_view_model hud;
    realmrun_hud_init(&hud, NULL);

    /* While privacy banner is up, realmrun_hud_sync must NOT open INCOMING_PEACE. */
    CHECK(realmrun_seats_banner_up(&seats) == 1);

    /* T-M4-06 slice 2: the turn hand-over banner renders while it is up. The
     * sync that first sees it reports the change (dirty-rect for the band);
     * with bg/ink disambiguated the band interior is filled only while up. */
    realmrun_hud_config bcfg = {0};
    bcfg.ink = 2;
    bcfg.bg = 1;
    realmrun_hud_init(&hud, &bcfg);
    CHECK(realmrun_hud_sync(&hud, fs) == 1); /* banner_up transition */
    CHECK(hud.banner_up == 1);
    CHECK(hud.marks >= 1);
    uint8_t fb[REALMRUN_HUD_FB_W * REALMRUN_HUD_FB_H];
    memset(fb, 0, sizeof(fb));
    realmrun_hud_render(&hud, fs, fb, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H,
                        REALMRUN_HUD_FB_W);
    CHECK(count_color_in_rect(fb, REALMRUN_HUD_FB_W,
                              REALMRUN_HUD_TURN_BANNER_X + 4,
                              REALMRUN_HUD_TURN_BANNER_Y + 4,
                              REALMRUN_HUD_TURN_BANNER_W - 8,
                              REALMRUN_HUD_TURN_BANNER_H - 8,
                              1 /* bg */) > 0);
    CHECK(count_color_in_rect(fb, REALMRUN_HUD_FB_W,
                              REALMRUN_HUD_TURN_BANNER_X, REALMRUN_HUD_TURN_BANNER_Y,
                              REALMRUN_HUD_TURN_BANNER_W, REALMRUN_HUD_TURN_BANNER_H,
                              hud.ink) > 0); /* TURN N / name / hint text */

    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_NONE);

    /* OPEN_PEACE and END_TURN actions are blocked while banner_up == 1. */
    realmrun_hud_result res = REALMRUN_HUD_RES_NONE;
    CHECK(realmrun_hud_apply_action(&hud, fs, REALMRUN_HUD_ACT_OPEN_PEACE, &res) == REALMRUN_OK);
    CHECK(res == REALMRUN_HUD_RES_NONE);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_NONE);
    CHECK(realmrun_hud_apply_action(&hud, fs, REALMRUN_HUD_ACT_END_TURN, &res) == REALMRUN_OK);
    CHECK(res == REALMRUN_HUD_RES_NONE);

    /* Confirming the banner enters MODALS; now realmrun_hud_sync opens INCOMING_PEACE. */
    CHECK(realmrun_frontend_session_confirm(fs) == 1);
    CHECK(realmrun_seats_banner_up(&seats) == 0);
    CHECK(realmrun_seats_modals_up(&seats) == 1);

    /* Banner dismissed: a fresh render no longer paints the band interior
     * (checked before the sync that opens the peace modal, whose rect overlaps
     * the band). The following sync reports the banner_up -> 0 transition. */
    memset(fb, 0, sizeof(fb));
    realmrun_hud_render(&hud, fs, fb, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H,
                        REALMRUN_HUD_FB_W);
    CHECK(count_color_in_rect(fb, REALMRUN_HUD_FB_W,
                              REALMRUN_HUD_TURN_BANNER_X + 4,
                              REALMRUN_HUD_TURN_BANNER_Y + 4,
                              REALMRUN_HUD_TURN_BANNER_W - 8,
                              REALMRUN_HUD_TURN_BANNER_H - 8,
                              1 /* bg */) == 0);
    CHECK(realmrun_hud_sync(&hud, fs) == 1); /* banner_up -> 0 transition */
    CHECK(hud.banner_up == 0);

    /* Even before syncing the peace modal, END_TURN and OPEN_PEACE are blocked in MODALS phase. */
    CHECK(realmrun_hud_apply_action(&hud, fs, REALMRUN_HUD_ACT_END_TURN, &res) == REALMRUN_OK);
    CHECK(res == REALMRUN_HUD_RES_NONE);
    CHECK(realmrun_hud_apply_action(&hud, fs, REALMRUN_HUD_ACT_OPEN_PEACE, &res) == REALMRUN_OK);
    CHECK(res == REALMRUN_HUD_RES_NONE);

    /* Sync opens the queued incoming peace modal during MODALS phase. */
    (void)realmrun_hud_sync(&hud, fs);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_INCOMING_PEACE);
    CHECK(hud.dialog.target_side == 2);

    /* Decline the peace offer and dismiss start-of-turn modals into PLAYING. */
    CHECK(realmrun_hud_apply_action(&hud, fs, REALMRUN_HUD_ACT_BACK, &res) == REALMRUN_OK);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_NONE);
    CHECK(realmrun_frontend_session_confirm(fs) == 1);
    CHECK(realmrun_seats_modals_up(&seats) == 0);

    /* In PLAYING phase, OPEN_PEACE works normally. */
    CHECK(realmrun_hud_apply_action(&hud, fs, REALMRUN_HUD_ACT_OPEN_PEACE, &res) == REALMRUN_OK);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_OFFER_PEACE);
    CHECK(realmrun_hud_apply_action(&hud, fs, REALMRUN_HUD_ACT_BACK, &res) == REALMRUN_OK);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_NONE);

    realmrun_frontend_session_attach_seats(fs, NULL);
}

/* ------------------------------------------------------------------ */
/* 7. City-conquest Victory view modal (W3CP F-08 wiring)             */
/* ------------------------------------------------------------------ */

static void test_victory_modal_f08(realmrun_frontend_session *fs)
{
    /* "Warlords III Code Patch by trixy" F-08: a human side's city conquest
     * raises the Victory view modal (with the extra city-level line only while
     * the fix is enabled), blocks map input, and CLOSE acknowledges the
     * journal so the view does not re-open. */
    realmrun_game *g = &fs->session.game;
    CHECK(g->current == 1); /* human hotseat fixture: ai_mask == 0 */
    /* The outgoing-peace test left fs->codepatch vanilla; this test drives both
     * gate states explicitly: F-08 on (W3CP defaults) first, vanilla later. */
    realmrun_codepatch_defaults(&fs->codepatch);
    CHECK(realmrun_codepatch_enabled(fs->session.codepatch,
                                     REALMRUN_CODEPATCH_F08) == 1);

    realmrun_frontend_conquest cq;
    CHECK(realmrun_frontend_session_pending_conquest(fs, &cq) == 0);
    CHECK(realmrun_frontend_session_pending_conquest(NULL, &cq) == 0);
    CHECK(realmrun_frontend_session_pending_conquest(fs, NULL) == 0);

    /* Side 1 conquers side 2's city "Bravo" (fixture level tier 2). */
    CHECK(g->cities.cities[1].side == 2);
    CHECK(realmrun_game_capture_city(g, 1, 1) == REALMRUN_OK);
    CHECK(realmrun_frontend_session_pending_conquest(fs, &cq) == 1);
    CHECK(cq.seq == 1);
    CHECK(cq.city_index == 1);
    CHECK(cq.prev_owner == 2);
    CHECK(cq.new_owner == 1);
    CHECK(cq.level == 2);
    CHECK(cq.city_name != NULL && strcmp(cq.city_name, "Bravo") == 0);

    /* hud_sync opens the VICTORY modal and it blocks map input. The frontend
     * defaults ship the codepatch master + print-conquered-city group on, so
     * the built view has the 4th (level) line. */
    realmrun_hud_view_model hud;
    realmrun_hud_init(&hud, NULL);
    CHECK(realmrun_hud_sync(&hud, fs) == 1);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_VICTORY);
    CHECK(hud.dialog.target_side == 1);
    CHECK(realmrun_hud_blocks_map_input(&hud) == 1);
    CHECK(hud.victory.shows_level == 1);
    CHECK(realmrun_victory_view_line_count(&hud.victory) == 4);
    CHECK(strstr(realmrun_victory_view_line_text(&hud.victory, 0), "Bravo") != NULL);
    CHECK(strstr(realmrun_victory_view_line_text(&hud.victory, 3), "2") != NULL);

    /* END_TURN cannot pass while the view is up (the conquest must be seen). */
    realmrun_hud_result res = REALMRUN_HUD_RES_NONE;
    CHECK(realmrun_hud_apply_action(&hud, fs, REALMRUN_HUD_ACT_END_TURN, &res) == REALMRUN_OK);
    CHECK(res == REALMRUN_HUD_RES_NONE);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_VICTORY);
    CHECK(fs->session.game.current == 1);

    /* CLOSE dismisses the view and acknowledges the journal. */
    CHECK(realmrun_hud_apply_action(&hud, fs, REALMRUN_HUD_ACT_CONFIRM, &res) == REALMRUN_OK);
    CHECK(res == REALMRUN_HUD_RES_REDRAW);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_NONE);
    CHECK(realmrun_frontend_session_pending_conquest(fs, &cq) == 0);
    CHECK(realmrun_hud_sync(&hud, fs) == 0);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_NONE);

    /* A later conquest raises the view again (per-capture feedback). */
    CHECK(realmrun_game_capture_city(g, 2, 1) == REALMRUN_OK); /* "Charl" */
    CHECK(realmrun_frontend_session_pending_conquest(fs, &cq) == 1);
    CHECK(cq.prev_owner == 3);
    CHECK(realmrun_hud_sync(&hud, fs) == 1);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_VICTORY);
    CHECK(realmrun_hud_apply_action(&hud, fs, REALMRUN_HUD_ACT_BACK, &res) == REALMRUN_OK);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_NONE);
    CHECK(realmrun_frontend_session_pending_conquest(fs, &cq) == 0);

    /* An AI side's conquest never surfaces a view (bit s marks side s). */
    fs->ai_mask |= (1u << 2u); /* side 2 now AI */
    CHECK(realmrun_game_capture_city(g, 0, 2) == REALMRUN_OK); /* "Alpha" */
    CHECK(realmrun_frontend_session_pending_conquest(fs, &cq) == 0);
    CHECK(realmrun_hud_sync(&hud, fs) == 0);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_NONE);
    fs->ai_mask &= ~(1u << 2u);
    realmrun_frontend_session_ack_conquest(fs); /* leave nothing pending */

    /* F-08 off-switch restores vanilla exactly: master off (or the group off)
     * drops the level line, the view keeps the 3 vanilla lines. */
    memset(&fs->codepatch, 0, sizeof(fs->codepatch));
    CHECK(realmrun_codepatch_enabled(fs->session.codepatch,
                                     REALMRUN_CODEPATCH_F08) == 0);
    CHECK(realmrun_game_capture_city(g, 0, 1) == REALMRUN_OK);
    CHECK(realmrun_frontend_session_pending_conquest(fs, &cq) == 1);
    CHECK(realmrun_hud_sync(&hud, fs) == 1);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_VICTORY);
    CHECK(hud.victory.shows_level == 0);
    CHECK(realmrun_victory_view_line_count(&hud.victory) == 3);
    CHECK(realmrun_hud_apply_action(&hud, fs, REALMRUN_HUD_ACT_CONFIRM, &res) == REALMRUN_OK);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_NONE);
    realmrun_codepatch_defaults(&fs->codepatch); /* restore for later tests */

    /* The modal renders: chrome + text pixels inside the victory rect only
     * while it is open, none after CLOSE. */
    uint8_t fb[REALMRUN_HUD_FB_W * REALMRUN_HUD_FB_H];
    memset(fb, 0, sizeof(fb));
    CHECK(realmrun_game_capture_city(g, 0, 1) == REALMRUN_OK); /* recapture */
    CHECK(realmrun_hud_sync(&hud, fs) == 1);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_VICTORY);
    realmrun_hud_render(&hud, fs, fb, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H, REALMRUN_HUD_FB_W);
    CHECK(count_color_in_rect(fb, REALMRUN_HUD_FB_W,
                              REALMRUN_HUD_VICTORY_MODAL_X, REALMRUN_HUD_VICTORY_MODAL_Y,
                              REALMRUN_HUD_VICTORY_MODAL_W, REALMRUN_HUD_VICTORY_MODAL_H,
                              hud.bg) > 0);
    /* Title + view lines + button drawn with ink. */
    CHECK(count_color_in_rect(fb, REALMRUN_HUD_FB_W,
                              REALMRUN_HUD_VICTORY_MODAL_X, REALMRUN_HUD_VICTORY_MODAL_Y,
                              REALMRUN_HUD_VICTORY_MODAL_W, REALMRUN_HUD_VICTORY_MODAL_H,
                              hud.ink) > 0);
    CHECK(realmrun_hud_apply_action(&hud, fs, REALMRUN_HUD_ACT_CONFIRM, &res) == REALMRUN_OK);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_NONE);
}

/* ------------------------------------------------------------------ */
/* Bribery dialog + player action (W3CP audit item 5, F-02 core)      */
/* ------------------------------------------------------------------ */

static void test_bribe_dialog_and_payment(realmrun_frontend_session *fs)
{
    realmrun_hud_view_model hud;
    realmrun_hud_result res = REALMRUN_HUD_RES_NONE;
    realmrun_game *g = &fs->session.game;
    int cur = g->current;

    CHECK(cur >= 1 && cur < g->side_count);
    realmrun_hud_init(&hud, NULL);
    CHECK(realmrun_hud_sync(&hud, fs) >= 0);
    /* Dismiss any modal an earlier test left queued (e.g. incoming peace). */
    for (int i = 0; i < REALMRUN_GAME_MAX_SIDES + 2 &&
                    hud.dialog.kind != REALMRUN_HUD_MODAL_NONE; i++) {
        CHECK(realmrun_hud_apply_action(&hud, fs, REALMRUN_HUD_ACT_BACK, &res) ==
              REALMRUN_OK);
    }
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_NONE);

    /* Key + controller mappings open the bribery dialog (map view only). */
    CHECK(realmrun_hud_key_action(&hud, 'b') == REALMRUN_HUD_ACT_OPEN_BRIBE);
    CHECK(realmrun_hud_key_action(&hud, 'B') == REALMRUN_HUD_ACT_OPEN_BRIBE);
    CHECK(realmrun_hud_button_action(&hud, REALMRUN_CBTN_X) ==
          REALMRUN_HUD_ACT_OPEN_BRIBE);

    /* No bribe outstanding, treasury 100 >= 50: dialog opens on the first
     * other active side with the smallest ladder amount. */
    g->sides[cur].treasury = 100;
    CHECK(realmrun_hud_apply_action(&hud, fs, REALMRUN_HUD_ACT_OPEN_BRIBE, &res) ==
          REALMRUN_OK);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_OFFER_BRIBE);
    int expected_other = 0;
    for (int s = 1; s < g->side_count; s++) {
        if (s != cur && g->sides[s].active) {
            expected_other++;
        }
    }
    CHECK(hud.dialog.eligible_count == expected_other);
    CHECK(hud.dialog.target_side != cur);
    CHECK(hud.dialog.amount_index == 0);

    /* The modal blocks map input. */
    CHECK(realmrun_hud_blocks_map_input(&hud) == 1);
    CHECK(realmrun_hud_key_action(&hud, 'b') == REALMRUN_HUD_ACT_NONE);

    /* RIGHT cycles the target side; UP steps the amount (treasury 100
     * affords 50 and 100 only, so UP lands on 100). */
    CHECK(realmrun_hud_apply_action(&hud, fs, REALMRUN_HUD_ACT_RIGHT, &res) ==
          REALMRUN_OK);
    CHECK(hud.dialog.target_side != cur);
    CHECK(realmrun_hud_apply_action(&hud, fs, REALMRUN_HUD_ACT_UP, &res) ==
          REALMRUN_OK);
    CHECK(hud.dialog.amount_index == 1);

    /* The modal renders chrome + text inside its rect. */
    {
        uint8_t fb[REALMRUN_HUD_FB_W * REALMRUN_HUD_FB_H];
        memset(fb, 0, sizeof(fb));
        realmrun_hud_render(&hud, fs, fb, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H,
                            REALMRUN_HUD_FB_W);
        CHECK(count_color_in_rect(fb, REALMRUN_HUD_FB_W,
                                  REALMRUN_HUD_BRIBE_MODAL_X, REALMRUN_HUD_BRIBE_MODAL_Y,
                                  REALMRUN_HUD_BRIBE_MODAL_W, REALMRUN_HUD_BRIBE_MODAL_H,
                                  hud.bg) > 0);
        CHECK(count_color_in_rect(fb, REALMRUN_HUD_FB_W,
                                  REALMRUN_HUD_BRIBE_MODAL_X, REALMRUN_HUD_BRIBE_MODAL_Y,
                                  REALMRUN_HUD_BRIBE_MODAL_W, REALMRUN_HUD_BRIBE_MODAL_H,
                                  hud.ink) > 0);
    }

    /* CONFIRM pays: treasury debited, diplomacy.bribe[][] populated (F-02
     * core input), modal closed, BRIBE_PAID reported. */
    res = REALMRUN_HUD_RES_NONE;
    CHECK(realmrun_hud_apply_action(&hud, fs, REALMRUN_HUD_ACT_CONFIRM, &res) ==
          REALMRUN_OK);
    CHECK(res == REALMRUN_HUD_RES_BRIBE_PAID);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_NONE);
    CHECK(g->sides[cur].treasury == 0); /* 100 - amount 100 */

    /* The bribe went to the SELECTED target: exactly one other side has it. */
    {
        int hit = 0;
        for (int m = 1; m < g->side_count; m++) {
            if (m != cur && fs->session.diplomacy.bribe[cur][m] == 100)
                hit++;
        }
        CHECK(hit == 1);
    }

    /* Treasury 0 cannot afford the smallest step: notice, no modal. */
    CHECK(realmrun_hud_apply_action(&hud, fs, REALMRUN_HUD_ACT_OPEN_BRIBE, &res) ==
          REALMRUN_OK);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_NONE);
    CHECK(hud.no_bribe_notice == 1);

    /* Funded again: opens, BACK cancels without paying. */
    g->sides[cur].treasury = 200;
    CHECK(realmrun_hud_apply_action(&hud, fs, REALMRUN_HUD_ACT_OPEN_BRIBE, &res) ==
          REALMRUN_OK);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_OFFER_BRIBE);
    CHECK(hud.no_bribe_notice == 0);
    CHECK(realmrun_hud_apply_action(&hud, fs, REALMRUN_HUD_ACT_BACK, &res) ==
          REALMRUN_OK);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_NONE);
    CHECK(g->sides[cur].treasury == 200);
    {
        int hit = 0;
        for (int m = 1; m < g->side_count; m++) {
            if (m != cur && fs->session.diplomacy.bribe[cur][m] != 0)
                hit++;
        }
        CHECK(hit == 1); /* still only the first payment */
    }
}

/* ------------------------------------------------------------------ */
/* Ruin-search dialog + player action (W3CP audit item 12)            */
/* ------------------------------------------------------------------ */

/* Append RUIN.DAT (one ruin at rx,ry) to an existing fixture dir. */
static void write_ruins(const char *dir, unsigned rx, unsigned ry)
{
    uint8_t ruin[2 + 192];
    memset(ruin, 0, sizeof(ruin));
    put_u16le(ruin, 0, 1);
    put_u16le(ruin, 2 + 148, (uint16_t)rx); /* REALMRUN_RUIN_X offset */
    put_u16le(ruin, 2 + 150, (uint16_t)ry); /* REALMRUN_RUIN_Y offset */
    write_file(dir, "RUIN.DAT", ruin, sizeof(ruin));
}

static void test_ruin_search_dialog_and_action(void)
{
    /* Own fixture: the shared one ships no RUIN.DAT, and adding one there
     * could shift other tests' scenario surface. */
    char dir[1024];
    const city_spec cs[] = { { "Alpha", 0, 0, 1 }, { "Bravo", 6, 6, 2 } };
    const int active[] = { 1, 2, 3 };
    make_fixture(dir, 8, 8, 8, cs, 2, active, 3);
    write_ruins(dir, 4, 4);

    realmrun_frontend_opts opts = {0};
    opts.scenario_dir = dir;
    opts.seed = 42;
    opts.start_treasury = 100;
    opts.have_ai_mask = 1;
    opts.ai_mask = 0;

    realmrun_frontend_session fs = {0};
    CHECK(realmrun_frontend_session_open(&fs, &opts) == REALMRUN_OK);

    realmrun_hud_view_model hud;
    realmrun_hud_result res = REALMRUN_HUD_RES_NONE;
    realmrun_game *g = &fs.session.game;
    int cur = g->current;
    CHECK(cur >= 1 && cur < g->side_count);

    realmrun_hud_init(&hud, NULL);
    CHECK(realmrun_hud_sync(&hud, &fs) >= 0);

    /* Key + controller mappings (map view only). */
    CHECK(realmrun_hud_key_action(&hud, 's') == REALMRUN_HUD_ACT_SEARCH_RUIN);
    CHECK(realmrun_hud_key_action(&hud, 'S') == REALMRUN_HUD_ACT_SEARCH_RUIN);
    CHECK(realmrun_hud_button_action(&hud, REALMRUN_CBTN_LB) ==
          REALMRUN_HUD_ACT_SEARCH_RUIN);

    /* Without a selected stack on a ruin: notice chip, no modal. */
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_SEARCH_RUIN,
                                    &res) == REALMRUN_OK);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_NONE);
    CHECK(hud.no_search_notice == 1);

    /* Select the current side's stack on the ruin tile (4,4). */
    {
        int idx = realmrun_stack_spawn(&g->stacks, cur, 4, 4, 0);
        realmrun_stack *s = realmrun_stack_at(&g->stacks, idx);
        realmrun_unit u = { 2, 2, 0, 0, 0, 0, 0, 0 };
        CHECK(idx >= 0 && s != NULL);
        CHECK(realmrun_stack_add_unit(s, u) == REALMRUN_OK);
        realmrun_hud_select_stack(&hud, &fs, idx);
        CHECK(hud.selected_stack_index == idx);
    }

    /* Opening now succeeds (clearing the earlier notice); BACK cancels without
     * searching, so the ruin is still unsearched for the flow below. */
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_SEARCH_RUIN,
                                    &res) == REALMRUN_OK);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_SEARCH_RUIN);
    CHECK(hud.no_search_notice == 0);
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_BACK, &res) ==
          REALMRUN_OK);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_NONE);
    CHECK(realmrun_ruin_search_done(&fs.ruin_search, 0) == 0);

    /* Actionable strip hint appears (default layout stays pinned elsewhere). */
    {
        uint8_t fb[REALMRUN_HUD_FB_W * REALMRUN_HUD_FB_H];
        memset(fb, 0, sizeof(fb));
        realmrun_hud_render(&hud, &fs, fb, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H,
                            REALMRUN_HUD_FB_W);
        check_text_span(fb, REALMRUN_HUD_FB_W, 482, 6, "[S]SEARCH", hud.ink);
    }

    /* Opens the confirm modal; it blocks map input. */
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_SEARCH_RUIN,
                                    &res) == REALMRUN_OK);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_SEARCH_RUIN);
    CHECK(hud.no_search_notice == 0);
    CHECK(realmrun_hud_blocks_map_input(&hud) == 1);
    CHECK(realmrun_hud_key_action(&hud, 's') == REALMRUN_HUD_ACT_NONE);

    /* The modal renders chrome + text inside its rect. */
    {
        uint8_t fb[REALMRUN_HUD_FB_W * REALMRUN_HUD_FB_H];
        memset(fb, 0, sizeof(fb));
        realmrun_hud_render(&hud, &fs, fb, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H,
                            REALMRUN_HUD_FB_W);
        CHECK(count_color_in_rect(fb, REALMRUN_HUD_FB_W,
                                  REALMRUN_HUD_RUIN_MODAL_X, REALMRUN_HUD_RUIN_MODAL_Y,
                                  REALMRUN_HUD_RUIN_MODAL_W, REALMRUN_HUD_RUIN_MODAL_H,
                                  hud.bg) > 0);
        CHECK(count_color_in_rect(fb, REALMRUN_HUD_FB_W,
                                  REALMRUN_HUD_RUIN_MODAL_X, REALMRUN_HUD_RUIN_MODAL_Y,
                                  REALMRUN_HUD_RUIN_MODAL_W, REALMRUN_HUD_RUIN_MODAL_H,
                                  hud.ink) > 0);
    }

    /* LEFT toggles to CANCEL; CONFIRM then closes WITHOUT searching (the ruin
     * is still searchable afterwards). */
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_LEFT, &res) ==
          REALMRUN_OK);
    CHECK(hud.dialog.selected_button == 1);
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_CONFIRM, &res) ==
          REALMRUN_OK);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_NONE);
    CHECK(realmrun_ruin_search_done(&fs.ruin_search, 0) == 0);

    /* Re-open and CONFIRM SEARCH: the core action ran (ruin marked once). */
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_SEARCH_RUIN,
                                    &res) == REALMRUN_OK);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_SEARCH_RUIN);
    res = REALMRUN_HUD_RES_NONE;
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_CONFIRM, &res) ==
          REALMRUN_OK);
    CHECK(res == REALMRUN_HUD_RES_RUIN_SEARCHED);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_NONE);
    CHECK(realmrun_ruin_search_done(&fs.ruin_search, 0) == 1);

    /* Same ruin again (stack still standing there): refused with the chip. */
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_SEARCH_RUIN,
                                    &res) == REALMRUN_OK);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_NONE);
    CHECK(hud.no_search_notice == 1);

    realmrun_frontend_session_close(&fs);
    {
        char path[2048];
        snprintf(path, sizeof(path), "%s/RUIN.DAT", dir);
        unlink(path); /* cleanup_fixture only knows MAP/CITY/SIDES */
    }
    cleanup_fixture(dir);
}

/* TURN.PCX banner art (recon 2026-11-08 GO slice): synthetic art through the
 * HUD — exact placement at the measured fixed (20,53), fb-edge clipping, the
 * D-017 procedural band as underlay/fallback when art is missing, dirty-rect
 * marking across hub/dismiss including the art bounds, and the deterministic
 * nearest-index palette LUT (ties -> lowest session index). Zero original
 * game bytes (LEGAL §3/§4). */
static void test_turn_banner_art(void)
{
    char dir[1024];
    const city_spec cs[] = {
        { "Alpha", 0, 0, 1 },
        { "Bravo", 6, 6, 2 }
    };
    const int active[] = { 1, 2 };
    make_fixture(dir, 8, 8, 8, cs, 2, active, 2);

    realmrun_frontend_opts opts = {0};
    opts.scenario_dir = dir;
    opts.seed = 42;
    opts.start_treasury = 100;
    opts.have_ai_mask = 1;
    opts.ai_mask = 0;
    realmrun_frontend_session fs;
    CHECK(realmrun_frontend_session_open(&fs, &opts) == REALMRUN_OK);

    realmrun_seats seats;
    realmrun_seats_init(&seats, 8);
    realmrun_seats_set_hotseat(&seats, 1);
    CHECK(realmrun_seats_assign_human(&seats, 1, "Alice", 1, REALMRUN_INSTANCE_KMT) == REALMRUN_OK);
    realmrun_frontend_session_attach_seats(&fs, &seats);
    CHECK(realmrun_seats_banner_up(&seats) == 1);

    /* Synthetic TURN-shaped 8x6 art: palette indexes 0..3. */
    realmrun_pcx art;
    memset(&art, 0, sizeof(art));
    uint8_t px[8 * 6];
    for (int i = 0; i < 8 * 6; i++) px[i] = (uint8_t)(i % 4);
    art.width = 8;
    art.height = 6;
    art.pixels = px;
    memset(art.palette, 0, sizeof(art.palette));
    art.palette[3 * 1 + 0] = 250; art.palette[3 * 1 + 1] = 10; art.palette[3 * 1 + 2] = 20;
    art.palette[3 * 2 + 0] = 5;   art.palette[3 * 2 + 1] = 5;   art.palette[3 * 2 + 2] = 5;
    art.palette[3 * 3 + 0] = 128; art.palette[3 * 3 + 1] = 128; art.palette[3 * 3 + 2] = 128;

    /* Session palette: 4 = black, 9 = red, 17/18 equidistant around entry 3. */
    uint8_t spal[768];
    for (int i = 0; i < 256; i++) {
        spal[3 * i + 0] = 200; spal[3 * i + 1] = 200; spal[3 * i + 2] = 200;
    }
    spal[3 * 4 + 0] = 0;   spal[3 * 4 + 1] = 0;   spal[3 * 4 + 2] = 0;
    spal[3 * 9 + 0] = 255; spal[3 * 9 + 1] = 0;   spal[3 * 9 + 2] = 0;
    spal[3 * 17 + 0] = 100; spal[3 * 17 + 1] = 100; spal[3 * 17 + 2] = 100;
    spal[3 * 18 + 0] = 156; spal[3 * 18 + 1] = 156; spal[3 * 18 + 2] = 156;

    realmrun_redraw_config rcfg = { .fb_w = REALMRUN_HUD_FB_W,
                                    .fb_h = REALMRUN_HUD_FB_H,
                                    .timer_period_ms = REALMRUN_REDRAW_TIMER_UNSET };
    realmrun_redraw rd;
    realmrun_redraw_init(&rd, &rcfg);

    realmrun_hud_config hcfg = { .ink = 2, .bg = 1, .turn_art = &art,
                                 .session_palette = spal, .redraw = &rd };
    realmrun_hud_view_model hud;
    realmrun_hud_init(&hud, &hcfg);
    CHECK(hud.turn_art == &art);
    CHECK(hud.turn_art_mapped == 1);
    CHECK(hud.turn_art_lut[0] == 4);  /* (0,0,0) -> nearest black */
    CHECK(hud.turn_art_lut[1] == 9);  /* near-red -> red */
    CHECK(hud.turn_art_lut[2] == 4);  /* near-black -> black */
    CHECK(hud.turn_art_lut[3] == 17); /* exact tie 17/18 -> lowest index */

    /* hub: the banner_up transition dirties the band union the art bounds
     * (20,53) + 8x6  =>  (20,53,500,247). */
    CHECK(realmrun_hud_sync(&hud, &fs) == 1);
    CHECK(hud.banner_up == 1);
    CHECK(hud.marks >= 1);
    {
        int found = 0;
        for (int i = 0; i < rd.nrects; i++)
            if (rd.rects[i].x == 20 && rd.rects[i].y == 53 &&
                rd.rects[i].w == 500 && rd.rects[i].h == 247)
                found = 1;
        CHECK(found);
    }

    uint8_t fb[REALMRUN_HUD_FB_W * REALMRUN_HUD_FB_H];
    memset(fb, 0xAA, sizeof(fb));
    realmrun_hud_render(&hud, &fs, fb, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H,
                        REALMRUN_HUD_FB_W);
    /* Exact placement: art pixel (0,0) -> fb (20,53) through the LUT. */
    CHECK(fb[53 * REALMRUN_HUD_FB_W + 20] == 4);
    CHECK(fb[53 * REALMRUN_HUD_FB_W + 21] == 9);
    /* Last art pixel (7,5) -> fb (27,58); nothing outside the art bounds. */
    CHECK(fb[58 * REALMRUN_HUD_FB_W + 27] == 17); /* px[47] = 47 % 4 = 3 */
    CHECK(fb[53 * REALMRUN_HUD_FB_W + 28] == 0xAA);
    CHECK(fb[52 * REALMRUN_HUD_FB_W + 20] == 0xAA);
    /* D-017 underlay stays leading: band interior outside the art stays bg. */
    CHECK(count_color_in_rect(fb, REALMRUN_HUD_FB_W,
                              REALMRUN_HUD_TURN_BANNER_X + 4,
                              REALMRUN_HUD_TURN_BANNER_Y + 4, 4, 4, 1) == 16);

    /* Clipping at fb edges: a 24x56 target clips the 8x6 art at (20,53) to
     * x 20..23 / y 53..55 (the strip still fills rows 0..19). */
    uint8_t small[24 * 56];
    memset(small, 0xAA, sizeof(small));
    realmrun_hud_render(&hud, &fs, small, 24, 56, 24);
    CHECK(small[53 * 24 + 23] == 17); /* px[3] = 3 -> LUT 17 */
    CHECK(small[55 * 24 + 20] == 4);  /* px[16] = 0 -> LUT 4 */
    CHECK(small[53 * 24 + 19] == 0xAA); /* left of the art */
    CHECK(small[40 * 24 + 5] == 0xAA);  /* below the strip, left of the art */

    /* Fallback: no art attached (missing/undecodable TURN.PCX) keeps the D-017
     * band; nothing is painted at the art origin. */
    realmrun_hud_config fcfg = { .ink = 2, .bg = 1 };
    realmrun_hud_view_model hud2;
    realmrun_hud_init(&hud2, &fcfg);
    CHECK(hud2.turn_art == NULL && hud2.turn_art_mapped == 0);
    memset(fb, 0, sizeof(fb));
    realmrun_hud_render(&hud2, &fs, fb, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H,
                        REALMRUN_HUD_FB_W);
    CHECK(fb[53 * REALMRUN_HUD_FB_W + 20] == 0);
    CHECK(count_color_in_rect(fb, REALMRUN_HUD_FB_W,
                              REALMRUN_HUD_TURN_BANNER_X + 4,
                              REALMRUN_HUD_TURN_BANNER_Y + 4, 4, 4, 1) == 16);

    /* dismiss: the banner_up -> 0 transition marks the same union again. */
    CHECK(realmrun_frontend_session_confirm(&fs) == 1);
    {
        uint64_t marks_before = hud.marks;
        CHECK(realmrun_hud_sync(&hud, &fs) == 1);
        CHECK(hud.banner_up == 0);
        CHECK(hud.marks > marks_before);
    }

    realmrun_frontend_session_close(&fs);
    cleanup_fixture(dir);
}

static void test_path_and_cursor_overlay(realmrun_frontend_session *fs)
{
    static uint8_t mvarrow_px[512 * 256];
    static uint8_t cursors_px[288 * 200];
    memset(mvarrow_px, 11, sizeof(mvarrow_px)); /* index 11 = magenta transparent */
    memset(cursors_px, 11, sizeof(cursors_px)); /* index 11 = magenta transparent */

    /* Paint distinct markers into MVARROW.PCX cells:
     * - Red intermediate arrow (col=2 E, row=6 W): sx=64, sy=192 -> index 20 (red)
     * - Silver destination X (col=0, row=0, grey=1): sx=256, sy=0 -> index 30 (silver) */
    for (int y = 0; y < 32; y++) {
        for (int x = 0; x < 32; x++) {
            mvarrow_px[(192 + y) * 512 + (64 + x)] = 20;
            mvarrow_px[(0 + y) * 512 + (256 + x)]  = 30;
        }
    }

    /* Paint Cursors.pcx cells:
     * - pixel (0,0) = index 10 (black outline, must NOT be keyed out!)
     * - CURSOR_BOOTS frame 0 (col=0, row=2) center (12,12) -> index 40
     * - CURSOR_BOOTS frame 1 (col=1, row=2) center (12,12) -> index 41 */
    cursors_px[0] = 10;
    cursors_px[(2 * 25 + 12) * 288 + (0 * 32 + 12)] = 40;
    cursors_px[(2 * 25 + 12) * 288 + (1 * 32 + 12)] = 41;
    cursors_px[(2 * 25 + 0) * 288 + (0 * 32 + 0)]   = 10;

    realmrun_pcx mv_art;
    memset(&mv_art, 0, sizeof(mv_art));
    mv_art.width = 512;
    mv_art.height = 256;
    mv_art.pixels = mvarrow_px;
    mv_art.palette[3 * 11 + 0] = 255; mv_art.palette[3 * 11 + 1] = 0; mv_art.palette[3 * 11 + 2] = 255;
    mv_art.palette[3 * 20 + 0] = 220; mv_art.palette[3 * 20 + 1] = 40; mv_art.palette[3 * 20 + 2] = 20;
    mv_art.palette[3 * 30 + 0] = 190; mv_art.palette[3 * 30 + 1] = 195; mv_art.palette[3 * 30 + 2] = 205;

    realmrun_pcx cur_art;
    memset(&cur_art, 0, sizeof(cur_art));
    cur_art.width = 288;
    cur_art.height = 200;
    cur_art.pixels = cursors_px;
    cur_art.palette[3 * 10 + 0] = 0;   cur_art.palette[3 * 10 + 1] = 0;   cur_art.palette[3 * 10 + 2] = 0;
    cur_art.palette[3 * 11 + 0] = 255; cur_art.palette[3 * 11 + 1] = 0;   cur_art.palette[3 * 11 + 2] = 255;
    cur_art.palette[3 * 40 + 0] = 240; cur_art.palette[3 * 40 + 1] = 180; cur_art.palette[3 * 40 + 2] = 60;
    cur_art.palette[3 * 41 + 0] = 120; cur_art.palette[3 * 41 + 1] = 210; cur_art.palette[3 * 41 + 2] = 250;

    realmrun_pcx bord_art;
    static uint8_t bord_px[16 * 16];
    memset(bord_px, 243, sizeof(bord_px));
    bord_px[5] = 11;
    memset(&bord_art, 0, sizeof(bord_art));
    bord_art.width = 16;
    bord_art.height = 16;
    bord_art.pixels = bord_px;
    bord_art.palette[3 * 243 + 0] = 0;   bord_art.palette[3 * 243 + 1] = 16;  bord_art.palette[3 * 243 + 2] = 41;
    bord_art.palette[3 * 11 + 0]  = 255; bord_art.palette[3 * 11 + 1]  = 0;   bord_art.palette[3 * 11 + 2]  = 255;

    realmrun_hud_config hcfg;
    memset(&hcfg, 0, sizeof(hcfg));
    hcfg.ink = 250;
    hcfg.bg = 1;
    hcfg.frame = 2;
    hcfg.mvarrow_art = &mv_art;
    hcfg.cursors_art = &cur_art;
    hcfg.bord_t_art  = &bord_art;

    realmrun_hud_view_model hud;
    realmrun_hud_init(&hud, &hcfg);
    CHECK(hud.cursors_key[10] == 0); /* black outline at pixels[0] is NOT transparent */
    CHECK(hud.cursors_key[11] == 1); /* magenta index 11 IS transparent */
    CHECK(hud.mvarrow_key[11] == 1);
    CHECK(hud.bord_t_key[243] == 0); /* midnight-blue outer stone border index 243 is OPAQUE */
    CHECK(hud.bord_t_key[11] == 1);  /* inner map cutout magenta index 11 is transparent */

    fs->view.tile_px = 48;
    fs->view.scroll_x = 0;
    fs->view.scroll_y = 0;
    fs->view.view_w = 640;
    fs->view.view_h = 480;

    /* Path: (1,1) -> (2,1) [red] -> (3,1) [silver X] */
    hud.path_x[0] = 1; hud.path_y[0] = 1; hud.path_grey[0] = 0;
    hud.path_x[1] = 2; hud.path_y[1] = 1; hud.path_grey[1] = 0;
    hud.path_x[2] = 3; hud.path_y[2] = 1; hud.path_grey[2] = 1;
    hud.path_len = 3;
    hud.path_start = 1;
    hud.cursor_visible = 0; /* Touch / D-Pad mode: no cursor drawn */

    static uint8_t fb[REALMRUN_HUD_FB_W * REALMRUN_HUD_FB_H];
    memset(fb, 0, sizeof(fb));
    realmrun_hud_render(&hud, fs, fb, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H, REALMRUN_HUD_FB_W);

    /* Tile (2,1) center at (2*48+24, 1*48+24) = (120, 72) has red arrow index 20 */
    CHECK(fb[72 * REALMRUN_HUD_FB_W + 120] == 20);
    /* Tile (3,1) center at (3*48+24, 1*48+24) = (168, 72) has silver X index 30 */
    CHECK(fb[72 * REALMRUN_HUD_FB_W + 168] == 30);
    /* No cursor pixels anywhere while cursor_visible == 0 */
    CHECK(count_color_in_rect(fb, REALMRUN_HUD_FB_W, 0, 0, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H, 40) == 0);

    /* Advance path_start = 2 (figure stepped onto tile (2,1)): tile (2,1) arrow is gone,
     * tile (3,1) silver X remains! */
    hud.path_start = 2;
    memset(fb, 0, sizeof(fb));
    realmrun_hud_render(&hud, fs, fb, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H, REALMRUN_HUD_FB_W);
    CHECK(fb[72 * REALMRUN_HUD_FB_W + 120] == 0);
    CHECK(fb[72 * REALMRUN_HUD_FB_W + 168] == 30);

    /* Enable cursor (mouse / analog stick mode) at (220, 140) with BOOTS anim 0 and 1 */
    hud.cursor_visible = 1;
    hud.cursor_x = 220;
    hud.cursor_y = 140;
    hud.cursor_kind = REALMRUN_HUD_CURSOR_BOOTS;
    hud.cursor_anim = 0;
    memset(fb, 0, sizeof(fb));
    realmrun_hud_render(&hud, fs, fb, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H, REALMRUN_HUD_FB_W);
    CHECK(fb[140 * REALMRUN_HUD_FB_W + 220] == 40);
    CHECK(fb[(140 - 12) * REALMRUN_HUD_FB_W + (220 - 12)] == 10); /* black outline preserved */

    hud.cursor_anim = 1;
    memset(fb, 0, sizeof(fb));
    realmrun_hud_render(&hud, fs, fb, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H, REALMRUN_HUD_FB_W);
    CHECK(fb[140 * REALMRUN_HUD_FB_W + 220] == 41);

    int sx, sy, hx, hy;
    realmrun_hud_cursor_geom(REALMRUN_HUD_CURSOR_HAND, 0, &sx, &sy, &hx, &hy);
    CHECK(sx == 0 && sy == 25 && hx == 6 && hy == 0);
    realmrun_hud_cursor_geom(REALMRUN_HUD_CURSOR_BOOTS, 2, &sx, &sy, &hx, &hy);
    CHECK(sx == 64 && sy == 50 && hx == 12 && hy == 12);
    realmrun_hud_cursor_geom(REALMRUN_HUD_CURSOR_ARROW, 0, &sx, &sy, &hx, &hy);
    CHECK(sx == 0 && sy == 0 && hx == 0 && hy == 0);
    realmrun_hud_cursor_geom(REALMRUN_HUD_CURSOR_HAND, 0, NULL, NULL, &hx, NULL);
    CHECK(hx == 6);

    hud.cursor_skip_software = 1;
    memset(fb, 99, sizeof(fb));
    realmrun_hud_render(&hud, fs, fb, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H, REALMRUN_HUD_FB_W);
    CHECK(fb[140 * REALMRUN_HUD_FB_W + 220] == 99);

    hud.cursors_art = NULL;
    hud.cursor_skip_software = 0;
    realmrun_hud_render(&hud, fs, fb, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H, REALMRUN_HUD_FB_W);
    CHECK(fb[140 * REALMRUN_HUD_FB_W + 220] == (hud.gold_idx ? hud.gold_idx : hud.ink));
    hud.cursor_skip_software = 1;
    memset(fb, 99, sizeof(fb));
    realmrun_hud_render(&hud, fs, fb, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H, REALMRUN_HUD_FB_W);
    CHECK(fb[140 * REALMRUN_HUD_FB_W + 220] == 99);
}

static void test_hero_satchel_and_ground_items(const char *dir)
{
    realmrun_frontend_opts opts = {0};
    opts.scenario_dir = dir;
    opts.seed = 99;
    opts.start_treasury = 100;
    opts.have_ai_mask = 1;
    opts.ai_mask = 0;

    realmrun_frontend_session fs = {0};
    CHECK(realmrun_frontend_session_open(&fs, &opts) == REALMRUN_OK);

    realmrun_hud_view_model hud;
    realmrun_hud_init(&hud, NULL);
    realmrun_hud_sync(&hud, &fs);
    int cur = fs.session.game.current;

    /* Grant a magical item into the current side's hero satchel */
    realmrun_item got = {0};
    uint8_t icon = 0;
    int dropped = -1;
    CHECK(realmrun_frontend_grant_random_item(&fs, cur, 2, 2, &got, &icon, &dropped) == 1);
    CHECK(dropped == 0);
    CHECK(fs.side_heroes[cur].items.count == 1);

    /* Open Hero Info via 'i', select DROP ITEM (button 0), and drop onto city tile (0, 0) */
    CHECK(realmrun_hud_key_action(&hud, 'i') == REALMRUN_HUD_ACT_OPEN_HERO);
    realmrun_hud_result res = REALMRUN_HUD_RES_NONE;
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_OPEN_HERO, &res) == REALMRUN_OK);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_HERO_INFO);
    CHECK(hud.dialog.selected_button == 1); /* defaults to CLOSE */

    /* Toggle to DROP ITEM and confirm */
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_UP, &res) == REALMRUN_OK);
    CHECK(hud.dialog.selected_button == 0);
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_CONFIRM, &res) == REALMRUN_OK);
    CHECK(fs.side_heroes[cur].items.count == 0);
    CHECK(realmrun_frontend_has_ground_item_at(&fs, 0, 0) == 1);

    /* Close Hero Info */
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_BACK, &res) == REALMRUN_OK);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_NONE);

    /* Step onto (0, 0): pick up ground item pouch and show ITEM_PICKUP popup */
    realmrun_item picked = {0};
    uint8_t picon = 0;
    CHECK(realmrun_frontend_pickup_ground_item(&fs, cur, 0, 0, &picked, &picon) == 1);
    CHECK(realmrun_frontend_has_ground_item_at(&fs, 0, 0) == 0);
    CHECK(fs.side_heroes[cur].items.count == 1);
    realmrun_hud_open_item_pickup(&hud, &picked, picon);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_ITEM_PICKUP);
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_CONFIRM, &res) == REALMRUN_OK);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_NONE);

    /* Diplomacy option off blocks peace/bribe modals */
    fs.opt_diplomacy_off = 1;
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_OPEN_PEACE, &res) == REALMRUN_OK);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_NONE);

    realmrun_frontend_session_close(&fs);
}

/* Original behaviour: when several heroes level up in the same battle, each
 * gets its own Level-Up (DLG_ABIL) screen in turn — none is skipped. */
static void test_two_heroes_level_up_same_battle(const char *dir)
{
    realmrun_frontend_opts opts = {0};
    opts.scenario_dir = dir;
    opts.seed = 4321;
    opts.start_treasury = 2000;
    opts.have_ai_mask = 1;
    opts.ai_mask = 0;

    realmrun_frontend_session fs = {0};
    CHECK(realmrun_frontend_session_open(&fs, &opts) == REALMRUN_OK);
    realmrun_hud_config hcfg = {0};
    hcfg.ink = 250;
    hcfg.bg = 2;
    hcfg.frame = 3;
    realmrun_hud_view_model hud;
    realmrun_hud_init(&hud, &hcfg);
    realmrun_hud_sync(&hud, &fs);

    realmrun_game *g = &fs.session.game;
    int cur = g->current;
    g->sides[cur].treasury = 2000;
    realmrun_hud_result res = REALMRUN_HUD_RES_NONE;

    int hids[2] = { -1, -1 };
    for (int k = 0; k < 2; k++) {
        CHECK(realmrun_frontend_roll_hero_offer(&fs, cur, 1) == 1);
        CHECK(realmrun_frontend_accept_hero_offer(&fs, &hids[k]) == 1);
        CHECK(hids[k] >= 0);
    }
    CHECK(hids[0] != hids[1]);
    CHECK(realmrun_frontend_side_hero_count(&fs, cur) == 2);

    /* Both hired heroes stand in the same stack at the capital. */
    int stack = -1;
    for (int si = 0; si < REALMRUN_STACK_POOL && stack < 0; si++) {
        const realmrun_stack *st = &g->stacks.stacks[si];
        if (!st->used || st->side != cur) continue;
        int found = 0;
        for (int u = 0; u < st->count; u++) {
            int kind = (int)st->units[u].kind - REALMRUN_GAME_HERO_KIND_BASE;
            if (kind == hids[0] || kind == hids[1]) found++;
        }
        if (found == 2) stack = si;
    }
    CHECK(stack >= 0);

    /* One XP short of level 2 each; one open-field victory levels BOTH. */
    for (int k = 0; k < 2; k++)
        fs.hero_pool[hids[k]].xp = (long)fs.hero_pool[hids[k]].xp_thresholds[0] - 1;
    (void)realmrun_frontend_on_battle_won(&fs, cur, stack, 9999u, 9999u);
    CHECK(fs.hero_pool[hids[0]].level == 2);
    CHECK(fs.hero_pool[hids[1]].level == 2);

    /* First Level-Up screen. */
    CHECK(realmrun_hud_sync(&hud, &fs) == 1);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_HERO_LEVELUP);
    int first = realmrun_frontend_pending_levelup_for_side(&fs, cur);
    CHECK(first == hids[0] || first == hids[1]);
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_BACK, &res) == REALMRUN_OK);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_NONE);

    /* Second hero's own Level-Up screen follows. */
    int second = realmrun_frontend_pending_levelup_for_side(&fs, cur);
    CHECK(second >= 0 && second != first);
    CHECK(second == hids[0] || second == hids[1]);
    CHECK(realmrun_hud_sync(&hud, &fs) == 1);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_HERO_LEVELUP);

    /* Learning in the second screen spends THAT hero's AP, not the first's. */
    int ap_first = fs.hero_pool[first].ap;
    int ap_second = fs.hero_pool[second].ap;
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_CONFIRM, &res) == REALMRUN_OK);
    CHECK(fs.hero_pool[first].ap == ap_first);
    CHECK(fs.hero_pool[second].ap < ap_second);

    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_BACK, &res) == REALMRUN_OK);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_NONE);
    CHECK(realmrun_frontend_pending_levelup_for_side(&fs, cur) == -1);
    CHECK(fs.pending_levelup_hero == -1);
    realmrun_hud_sync(&hud, &fs);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_NONE);

    realmrun_frontend_session_close(&fs);
}

static void test_hero_join_levelup_spells_quests_and_death(const char *dir)
{
    realmrun_frontend_opts opts = {0};
    opts.scenario_dir = dir;
    opts.seed = 1234;
    opts.start_treasury = 1200;
    opts.have_ai_mask = 1;
    opts.ai_mask = 0;

    realmrun_frontend_session fs = {0};
    CHECK(realmrun_frontend_session_open(&fs, &opts) == REALMRUN_OK);

    /* Synthetic 510x445 DLG_ABIL and 521x246 HERO sheet to exercise both
     * framed PCX portrait/table blits and procedural text overlays */
    static uint8_t abil_px[510 * 445];
    static uint8_t hsheet_px[521 * 246];
    memset(abil_px, 5, sizeof(abil_px));
    abil_px[0] = 11; /* magenta corner chromakey */
    memset(hsheet_px, 0, sizeof(hsheet_px));
    for (int y = 0; y < 160; y++) {
        for (int x = 0; x < 128; x++)
            hsheet_px[y * 521 + x] = 35; /* team-ramp portrait pixel */
    }
    realmrun_pcx abil_art = {0};
    abil_art.width = 510; abil_art.height = 445; abil_art.pixels = abil_px;
    abil_art.palette[3 * 11 + 0] = 255; abil_art.palette[3 * 11 + 2] = 255;
    abil_art.palette[3 * 5 + 0]  = 40;  abil_art.palette[3 * 5 + 1]  = 35;

    realmrun_pcx hero_art = {0};
    hero_art.width = 521; hero_art.height = 246; hero_art.pixels = hsheet_px;
    hero_art.palette[3 * 32 + 2] = 63; /* standard Warlords III team-ramp marker */
    hero_art.palette[3 * 35 + 0] = 180;

    realmrun_hud_config hcfg = {0};
    hcfg.ink = 250;
    hcfg.bg = 2;
    hcfg.frame = 3;
    hcfg.dlg_abil_art = &abil_art;
    hcfg.hero_male_art[0] = &hero_art;
    hcfg.hero_female_art[0] = &hero_art;

    realmrun_hud_view_model hud;
    realmrun_hud_init(&hud, &hcfg);
    realmrun_hud_sync(&hud, &fs);

    static uint8_t fb[REALMRUN_HUD_FB_W * REALMRUN_HUD_FB_H];
    realmrun_game *g = &fs.session.game;
    int cur = g->current;
    g->sides[cur].treasury = 1200;
    realmrun_hud_result res = REALMRUN_HUD_RES_NONE;

    /* 1. Hero Offers to Join: roll, decline, re-roll, and hire */
    CHECK(realmrun_frontend_side_hero_count(&fs, cur) == 0);
    CHECK(realmrun_frontend_roll_hero_offer(&fs, cur, 1) == 1);
    CHECK(fs.hero_offer.pending == 1);
    CHECK(realmrun_hud_sync(&hud, &fs) == 1);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_HERO_OFFER);
    memset(fb, 0, sizeof(fb));
    realmrun_hud_render(&hud, &fs, fb, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H, REALMRUN_HUD_FB_W);
    CHECK(count_color_in_rect(fb, REALMRUN_HUD_FB_W,
                              REALMRUN_HUD_DLG_HINF_X, REALMRUN_HUD_DLG_HINF_Y,
                              REALMRUN_HUD_DLG_HINF_W, REALMRUN_HUD_DLG_HINF_H, hud.ink) > 0);

    /* Decline preserves treasury and spawns no hero */
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_BACK, &res) == REALMRUN_OK);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_NONE);
    CHECK(fs.hero_offer.pending == 0);
    CHECK(g->sides[cur].treasury == 1200);
    CHECK(realmrun_frontend_side_hero_count(&fs, cur) == 0);

    /* Re-roll and HIRE (CONFIRM on selected_button == 0) */
    CHECK(realmrun_frontend_roll_hero_offer(&fs, cur, 1) == 1);
    int32_t offer_cost = fs.hero_offer.cost;
    CHECK(realmrun_hud_sync(&hud, &fs) == 1);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_HERO_OFFER);
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_CONFIRM, &res) == REALMRUN_OK);
    CHECK(res == REALMRUN_HUD_RES_HERO_HIRED);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_NONE);
    CHECK(g->sides[cur].treasury == 1200 - offer_cost);
    CHECK(realmrun_frontend_side_hero_count(&fs, cur) == 1);
    CHECK(hud.selected_stack_index >= 0);

    int hid = -1;
    const realmrun_hero *ah = realmrun_frontend_active_hero_const(&fs, cur, &hid, NULL);
    CHECK(ah != NULL && hid >= 0);
    CHECK(ah->has_class == 1);
    CHECK(ah->ap == 3);

    /* 2. XP gain -> Level-Up modal (DLG_ABIL) & FREE-ORDER skill/spell choice */
    int gained = realmrun_frontend_award_side_hero_xp(&fs, cur, hud.selected_stack_index, 15);
    CHECK(gained == 1);
    CHECK(ah->level == 2);
    CHECK(ah->ap == 5); /* 3 starting + 2 at level 2 */
    CHECK(fs.pending_levelup_hero == hid);
    CHECK(realmrun_hud_sync(&hud, &fs) == 1);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_HERO_LEVELUP);
    CHECK(hud.dialog.selected_slot == 0);

    memset(fb, 0, sizeof(fb));
    realmrun_hud_render(&hud, &fs, fb, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H, REALMRUN_HUD_FB_W);
    CHECK(count_color_in_rect(fb, REALMRUN_HUD_FB_W,
                              REALMRUN_HUD_DLG_ABIL_X, REALMRUN_HUD_DLG_ABIL_Y,
                              REALMRUN_HUD_DLG_ABIL_W, REALMRUN_HUD_DLG_ABIL_H, hud.ink) > 0);

    /* Skip tier 1 (slot 0) and tier 2 (slot 1); navigate DOWN twice to slot 2
     * (tier 3: LEARN_SPELL "haste", cost 2 AP) and purchase out of order! */
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_DOWN, &res) == REALMRUN_OK);
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_DOWN, &res) == REALMRUN_OK);
    CHECK(hud.dialog.selected_slot == 2);
    CHECK(hud.dialog.selected_button == 0);
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_CONFIRM, &res) == REALMRUN_OK);
    CHECK(realmrun_hero_skill_learned(ah, 3) == 1);
    CHECK(realmrun_hero_skill_learned(ah, 1) == 0); /* tier 1 still unlearned! */
    CHECK(ah->spell_count == 1);
    CHECK(ah->ap == 3); /* 5 - 2 = 3 unspent AP remaining */

    /* Also learn slot 1 (tier 2: PERSONAL_MOVE +4, cost 1 AP) and verify live
     * stack unit movement increases immediately from 16 to 20, while tier 1
     * remains unlearned and 2 AP are saved for future levels! */
    CHECK(hud.dialog.selected_slot == 0); /* auto-focused first affordable */
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_DOWN, &res) == REALMRUN_OK);
    CHECK(hud.dialog.selected_slot == 1);
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_CONFIRM, &res) == REALMRUN_OK);
    CHECK(realmrun_hero_skill_learned(ah, 2) == 1);
    CHECK(realmrun_hero_skill_learned(ah, 1) == 0);
    CHECK(ah->ap == 2);
    {
        const realmrun_stack *hst = realmrun_stack_at_const(&g->stacks, hud.selected_stack_index);
        CHECK(hst != NULL && hst->count >= 1);
        CHECK(hst->units[0].move_max == 20);
        CHECK(hst->units[0].move_points == 20);
    }

    /* Close DLG_ABIL keeping the remaining 2 AP saved across levels */
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_BACK, &res) == REALMRUN_OK);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_NONE);
    CHECK(fs.pending_levelup_hero == -1);
    CHECK(ah->ap == 2);

    /* 3. Hero Spellbook ('m') casting learned spell ("haste") */
    g->sides[cur].mana = 20;
    CHECK(realmrun_hud_key_action(&hud, 'm') == REALMRUN_HUD_ACT_OPEN_SPELLBOOK);
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_OPEN_SPELLBOOK, &res) == REALMRUN_OK);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_SPELLBOOK);
    memset(fb, 0, sizeof(fb));
    realmrun_hud_render(&hud, &fs, fb, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H, REALMRUN_HUD_FB_W);
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_CONFIRM, &res) == REALMRUN_OK);
    CHECK(hud.spell_target_active == 1);
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_CONFIRM, &res) == REALMRUN_OK);
    CHECK(res == REALMRUN_HUD_RES_SPELL_CAST);
    CHECK(hud.spell_target_active == 0);
    CHECK(g->sides[cur].mana == 16);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_NONE);

    enum { SPELL_SLOTS = 8 };
    realmrun_hero *caster = &fs.hero_pool[hid];
    for (int i = 1; i < SPELL_SLOTS; i++)
        snprintf(caster->spellbook[i], sizeof caster->spellbook[i], "spell%d", i);
    caster->spell_count = SPELL_SLOTS;
    hud.dlg_smal_art = NULL;
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_OPEN_SPELLBOOK, &res) == REALMRUN_OK);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_SPELLBOOK);
    const int spell_x = REALMRUN_HUD_DLG_SMAL_X + 40;
    for (int i = 0; i < SPELL_SLOTS; i++) {
        int row_y = REALMRUN_HUD_DLG_SMAL_Y + 76 + i * 11;
        CHECK(hud.dialog.selected_slot == i);
        memset(fb, 0, sizeof(fb));
        realmrun_hud_render(&hud, &fs, fb, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H, REALMRUN_HUD_FB_W);
        CHECK(count_color_in_rect(fb, REALMRUN_HUD_FB_W, spell_x, row_y + 2,
                                  36, 7, hud.white_idx) > 0);
        CHECK(fb[row_y * REALMRUN_HUD_FB_W + spell_x] == hud.gold_idx);
        CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_DOWN, &res) == REALMRUN_OK);
    }
    CHECK(hud.dialog.selected_slot == 0);
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_UP, &res) == REALMRUN_OK);
    CHECK(hud.dialog.selected_slot == SPELL_SLOTS - 1);
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_BACK, &res) == REALMRUN_OK);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_NONE);
    memset(&caster->spellbook[1], 0, sizeof caster->spellbook - sizeof caster->spellbook[0]);
    caster->spell_count = 1;

    /* 4. Hero Quests ('j'): take quest, complete objective, verify QUEST_DONE */
    CHECK(realmrun_hud_key_action(&hud, 'j') == REALMRUN_HUD_ACT_OPEN_QUEST);
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_OPEN_QUEST, &res) == REALMRUN_OK);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_QUEST);
    /* Select AVERAGE quest (slot 1 -> capture foreign city Bravo at (6,6)) */
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_RIGHT, &res) == REALMRUN_OK);
    CHECK(hud.dialog.selected_slot == 1);
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_CONFIRM, &res) == REALMRUN_OK);
    int qslot = realmrun_frontend_active_quest_slot(&fs, cur);
    CHECK(qslot >= 0);
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_BACK, &res) == REALMRUN_OK);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_NONE);

    /* Complete the quest by capturing target city and firing battle-won hook */
    unsigned qtx = fs.quest_target_x[cur][qslot];
    unsigned qty = fs.quest_target_y[cur][qslot];
    for (int ci = 0; ci < g->cities.count; ci++) {
        if (g->cities.cities[ci].x == qtx && g->cities.cities[ci].y == qty)
            g->cities.cities[ci].side = (uint8_t)cur;
    }
    CHECK(realmrun_frontend_on_battle_won(&fs, cur, hud.selected_stack_index, qtx, qty) == 1);
    CHECK(fs.pending_quest_done_side == cur);
    /* The quest XP may level the hero: its Level-Up screen comes first and is
     * closed normally (AP banked), then the QUEST_DONE notice follows. */
    for (int guard = 0; guard < 4; guard++) {
        realmrun_hud_sync(&hud, &fs);
        if (hud.dialog.kind != REALMRUN_HUD_MODAL_HERO_LEVELUP) break;
        CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_BACK, &res) == REALMRUN_OK);
    }
    CHECK(realmrun_frontend_pending_levelup_for_side(&fs, cur) == -1);
    if (hud.dialog.kind == REALMRUN_HUD_MODAL_NONE)
        CHECK(realmrun_hud_sync(&hud, &fs) == 1);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_QUEST_DONE);
    memset(fb, 0, sizeof(fb));
    realmrun_hud_render(&hud, &fs, fb, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H, REALMRUN_HUD_FB_W);
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_CONFIRM, &res) == REALMRUN_OK);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_NONE);
    CHECK(fs.pending_quest_done_side == 0);

    /* 5. Hero Death: equip 2 items, destroy hero stack, sync -> DLG_DETH + dropped bags */
    CHECK(realmrun_frontend_grant_random_item(&fs, cur, 0, 0, NULL, NULL, NULL) == 1);
    CHECK(realmrun_frontend_grant_random_item(&fs, cur, 0, 0, NULL, NULL, NULL) == 1);
    CHECK(ah->items.count == 2);
    unsigned hx = fs.hero_last_x[hid];
    unsigned hy = fs.hero_last_y[hid];
    realmrun_stack_free(&g->stacks, hud.selected_stack_index);
    realmrun_frontend_sync_heroes(&fs);
    CHECK(fs.pending_death_side == cur);
    CHECK(fs.pending_death_dropped == 2);
    CHECK(realmrun_frontend_side_hero_count(&fs, cur) == 0);
    CHECK(realmrun_frontend_has_ground_item_at(&fs, hx, hy) == 1);

    CHECK(realmrun_hud_sync(&hud, &fs) == 1);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_HERO_DEATH);
    memset(fb, 0, sizeof(fb));
    realmrun_hud_render(&hud, &fs, fb, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H, REALMRUN_HUD_FB_W);
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_CONFIRM, &res) == REALMRUN_OK);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_NONE);
    CHECK(fs.pending_death_side == 0);

    realmrun_frontend_session_close(&fs);
}

static void test_reports_and_history_modes(const char *dir)
{
    realmrun_frontend_opts opts = {0};
    opts.scenario_dir = dir;
    opts.seed = 99;
    opts.start_treasury = 250;
    opts.have_ai_mask = 1;
    opts.ai_mask = 0;

    realmrun_frontend_session fs = {0};
    CHECK(realmrun_frontend_session_open(&fs, &opts) == REALMRUN_OK);

    realmrun_hud_view_model hud;
    realmrun_hud_init(&hud, NULL);
    CHECK(realmrun_hud_sync(&hud, &fs) == 1);

    /* Ensure >=2 turns recorded in history for graph path coverage. */
    fs.session.game.turn = 2;
    fs.session.game.sides[1].treasury += 40;
    realmrun_history_record(&fs.session.history, &fs.session.game);

    CHECK(realmrun_hud_key_action(&hud, 'r') == REALMRUN_HUD_ACT_OPEN_REPORT);
    realmrun_hud_result res = REALMRUN_HUD_RES_NONE;
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_OPEN_REPORT, &res) == REALMRUN_OK);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_CITY_REPORT);
    CHECK(hud.dialog.report_kind == REALMRUN_REPORT_CITY);
    CHECK(hud.dialog.report_history_mode == 0);

    /* [h] toggles History mode inside Reports, whereas outside Reports [h] opens Hero Info. */
    CHECK(realmrun_hud_key_action(&hud, 'h') == REALMRUN_HUD_ACT_TOGGLE_HISTORY);
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_TOGGLE_HISTORY, &res) == REALMRUN_OK);
    CHECK(hud.dialog.report_history_mode == 1);

    uint8_t fb[REALMRUN_HUD_FB_W * REALMRUN_HUD_FB_H];
    for (int k = 0; k < REALMRUN_REPORT_COUNT; k++) {
        hud.dialog.report_history_mode = 0;
        memset(fb, 0, sizeof(fb));
        realmrun_hud_render(&hud, &fs, fb, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H, REALMRUN_HUD_FB_W);
        hud.dialog.report_history_mode = 1;
        memset(fb, 0, sizeof(fb));
        realmrun_hud_render(&hud, &fs, fb, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H, REALMRUN_HUD_FB_W);
        CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_RIGHT, &res) == REALMRUN_OK);
    }
    CHECK(hud.dialog.report_kind == REALMRUN_REPORT_CITY);

    /* Switching to Production while History=1 forces History off, DOWN clamps scroll,
     * and Other Reports button resets Done focus so next Confirm closes. */
    hud.dialog.report_history_mode = 1;
    hud.dialog.report_kind = REALMRUN_REPORT_GOLD;
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_RIGHT, &res) == REALMRUN_OK);
    CHECK(hud.dialog.report_kind == REALMRUN_REPORT_PROD);
    CHECK(hud.dialog.report_history_mode == 0);
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_TOGGLE_HISTORY, &res) == REALMRUN_OK);
    CHECK(hud.dialog.report_history_mode == 0);
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_DOWN, &res) == REALMRUN_OK);
    CHECK(hud.dialog.report_scroll == 0); /* 1 owned city <= 11 visible rows */
    hud.dialog.selected_button = 1;
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_CONFIRM, &res) == REALMRUN_OK);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_CITY_REPORT);
    CHECK(hud.dialog.report_kind == REALMRUN_REPORT_HEROES);
    CHECK(hud.dialog.selected_button == 0);

    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_CONFIRM, &res) == REALMRUN_OK);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_NONE);
    realmrun_frontend_session_close(&fs);
}

static void test_options_modal_and_grid_arrows(const char *dir)
{
    realmrun_frontend_opts fopts = {0};
    fopts.scenario_dir = dir;
    fopts.seed = 77;
    fopts.start_treasury = 200;
    fopts.have_ai_mask = 1;
    fopts.ai_mask = 0;

    realmrun_frontend_session fs = {0};
    CHECK(realmrun_frontend_session_open(&fs, &fopts) == REALMRUN_OK);

    realmrun_options opt;
    realmrun_options_default(&opt);

    realmrun_hud_config cfg = {0};
    cfg.ink = 250;
    cfg.bg = 1;
    cfg.frame = 2;
    cfg.options = &opt;

    realmrun_hud_view_model hud;
    realmrun_hud_init(&hud, &cfg);
    CHECK(realmrun_hud_sync(&hud, &fs) == 1);
    fs.view.tile_px = 48;
    fs.view.scroll_x = 0;
    fs.view.scroll_y = 0;
    fs.view.view_w = 640;
    fs.view.view_h = 480;

    /* 'k' opens the in-game Options modal cleanly without shadowing 'o' (naval). */
    CHECK(realmrun_hud_key_action(&hud, 'k') == REALMRUN_HUD_ACT_OPEN_OPTIONS);
    realmrun_hud_result res = REALMRUN_HUD_RES_NONE;
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_OPEN_OPTIONS, &res) == REALMRUN_OK);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_OPTIONS);
    CHECK(res == REALMRUN_HUD_RES_REDRAW);

    /* Row 0: Master Volume 100 -> 90 via LEFT. */
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_LEFT, &res) == REALMRUN_OK);
    CHECK(opt.master_vol == 90);
    CHECK(res == REALMRUN_HUD_RES_OPTIONS_CHANGED);

    CHECK(hud.dialog.options_page == 0);
    CHECK(realmrun_hud_key_action(&hud, REALMRUN_KEY_TAB) == REALMRUN_HUD_ACT_OPTIONS_TAB);
    CHECK(realmrun_hud_key_action(&hud, '\t') == REALMRUN_HUD_ACT_OPTIONS_TAB);
    CHECK(realmrun_hud_button_action(&hud, REALMRUN_CBTN_LB) == REALMRUN_HUD_ACT_OPTIONS_TAB);
    CHECK(realmrun_hud_button_action(&hud, REALMRUN_CBTN_RB) == REALMRUN_HUD_ACT_OPTIONS_TAB);

    for (int i = 0; i < 4; i++)
        CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_DOWN, &res) == REALMRUN_OK);
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_RIGHT, &res) == REALMRUN_OK);
    CHECK(opt.ai_speed == REALMRUN_AI_SPEED_2X);

    for (int i = 0; i < 3; i++)
        CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_DOWN, &res) == REALMRUN_OK);
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_RIGHT, &res) == REALMRUN_OK);
    CHECK(opt.w3cp_core == 0);

    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_DOWN, &res) == REALMRUN_OK);
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_RIGHT, &res) == REALMRUN_OK);
    CHECK(opt.w3cp_tweaks == 1);

    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_DOWN, &res) == REALMRUN_OK);
    CHECK(hud.dialog.selected_slot == 9);
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_RIGHT, &res) == REALMRUN_OK);
    CHECK(res == REALMRUN_HUD_RES_OPTIONS_CHANGED && opt.smooth_motion == 0);

    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_DOWN, &res) == REALMRUN_OK);
    CHECK(hud.dialog.selected_slot == 10);
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_RIGHT, &res) == REALMRUN_OK);
    CHECK(res == REALMRUN_HUD_RES_OPTIONS_CHANGED && opt.vsync == 0);

    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_DOWN, &res) == REALMRUN_OK);
    CHECK(hud.dialog.selected_slot == 11 && opt.audio_mode == REALMRUN_AUDIO_SUBTLE_HALL);
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_RIGHT, &res) == REALMRUN_OK);
    CHECK(res == REALMRUN_HUD_RES_OPTIONS_CHANGED && opt.audio_mode == REALMRUN_AUDIO_EAX_HALL);
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_RIGHT, &res) == REALMRUN_OK);
    CHECK(opt.audio_mode == REALMRUN_AUDIO_CLASSIC);
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_RIGHT, &res) == REALMRUN_OK);
    CHECK(opt.audio_mode == REALMRUN_AUDIO_SUBTLE_HALL);
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_LEFT, &res) == REALMRUN_OK);
    CHECK(opt.audio_mode == REALMRUN_AUDIO_CLASSIC);

    uint8_t fb[REALMRUN_HUD_FB_W * REALMRUN_HUD_FB_H];
    int tab_y = REALMRUN_HUD_DLG_MED_Y + 42;
    int tab_x = REALMRUN_HUD_DLG_MED_X + 34;
    memset(fb, 0, sizeof(fb));
    realmrun_hud_render(&hud, &fs, fb, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H, REALMRUN_HUD_FB_W);
    CHECK(fb[tab_y * REALMRUN_HUD_FB_W + tab_x] == hud.gold_idx);

    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_OPTIONS_TAB, &res) == REALMRUN_OK);
    CHECK(res == REALMRUN_HUD_RES_REDRAW);
    CHECK(hud.dialog.options_page == 1);
    CHECK(hud.dialog.selected_slot == REALMRUN_HUD_OPT_ROW_COUNT - 1);
    for (int row = 0; row < REALMRUN_HUD_OPT_ROW_COUNT - 2; row++) {
        CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_DOWN, &res) == REALMRUN_OK);
        CHECK(hud.dialog.selected_slot == row);
        CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_RIGHT, &res) == REALMRUN_OK);
        CHECK(res == REALMRUN_HUD_RES_OPTIONS_CHANGED);
    }
    CHECK(opt.scale_mode == REALMRUN_SCALE_INTEGER);
    CHECK(opt.crt_scanlines == 0); /* CRT is on by default, one RIGHT press switches it off */
    CHECK(opt.show_grid == 1 && opt.show_arrows == 0);
    CHECK(opt.edge_scroll == 0 && opt.mute_unfocused == 0 && opt.end_turn_confirm == 0);
    CHECK(opt.hover_tooltips == 0);
    CHECK(opt.ruleset_profile == REALMRUN_RULESET_FRONTIER);
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_DOWN, &res) == REALMRUN_OK);
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_RIGHT, &res) == REALMRUN_OK);
    CHECK(res == REALMRUN_HUD_RES_OPTIONS_CHANGED && opt.display_mode == REALMRUN_DISPLAY_CRT);
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_RIGHT, &res) == REALMRUN_OK);
    CHECK(opt.display_mode == REALMRUN_DISPLAY_CURVED && opt.crt_scanlines == 1);
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_RIGHT, &res) == REALMRUN_OK);
    CHECK(opt.display_mode == REALMRUN_DISPLAY_XBR && opt.crt_scanlines == 0);
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_DOWN, &res) == REALMRUN_OK);
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_RIGHT, &res) == REALMRUN_OK);
    CHECK(res == REALMRUN_HUD_RES_OPTIONS_CHANGED && opt.side_panels == 0);
    realmrun_hud_render(&hud, &fs, fb, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H, REALMRUN_HUD_FB_W);
    CHECK(fb[tab_y * REALMRUN_HUD_FB_W + tab_x] == hud.frame);
    CHECK(fb[tab_y * REALMRUN_HUD_FB_W + tab_x + 230] == hud.gold_idx);

    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_OPTIONS_TAB, &res) == REALMRUN_OK);
    CHECK(hud.dialog.options_page == 0);

    /* Defaults button (selected_button == 1) restores defaults without closing and resets Done focus. */
    hud.dialog.selected_button = 1;
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_CONFIRM, &res) == REALMRUN_OK);
    CHECK(res == REALMRUN_HUD_RES_OPTIONS_CHANGED);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_OPTIONS);
    CHECK(hud.dialog.selected_button == 0);
    CHECK(opt.master_vol == 100 && opt.show_grid == 0 && opt.show_arrows == 1 &&
          opt.w3cp_core == 1 && opt.w3cp_tweaks == 0);
    CHECK(opt.smooth_motion == 1 && opt.vsync == 1);

    /* Save & Done button (selected_button == 0) closes the dialog cleanly. */
    hud.dialog.selected_button = 0;
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_CONFIRM, &res) == REALMRUN_OK);
    CHECK(res == REALMRUN_HUD_RES_OPTIONS_CHANGED);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_NONE);

    /* BACK (ESC/F10) closes Options without emitting OPTIONS_CHANGED. */
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_OPEN_OPTIONS, &res) == REALMRUN_OK);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_OPTIONS);
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_BACK, &res) == REALMRUN_OK);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_NONE);
    CHECK(res == REALMRUN_HUD_RES_REDRAW);

    /* Grid and movement-arrow toggles visibly affect tactical viewport rendering. */
    hud.path_len = 3;
    hud.path_start = 1;
    hud.path_x[0] = 1; hud.path_y[0] = 1;
    hud.path_x[1] = 2; hud.path_y[1] = 1;
    hud.path_x[2] = 3; hud.path_y[2] = 1;
    uint8_t fb_a[REALMRUN_HUD_FB_W * REALMRUN_HUD_FB_H];
    uint8_t fb_b[REALMRUN_HUD_FB_W * REALMRUN_HUD_FB_H];
    opt.show_grid = 0; opt.show_arrows = 1;
    memset(fb_a, 0, sizeof(fb_a));
    realmrun_hud_render(&hud, &fs, fb_a, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H, REALMRUN_HUD_FB_W);
    opt.show_grid = 1; opt.show_arrows = 0;
    memset(fb_b, 0, sizeof(fb_b));
    realmrun_hud_render(&hud, &fs, fb_b, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H, REALMRUN_HUD_FB_W);
    CHECK(memcmp(fb_a, fb_b, sizeof(fb_a)) != 0);

    realmrun_frontend_session_close(&fs);
}

static void test_hover_tooltip(void)
{
    enum { W = 80, H = 64 };
    uint8_t fb[W * H];
    realmrun_hud_view_model hud;
    realmrun_hud_init(&hud, NULL);
    hud.gold_idx = 10;
    hud.white_idx = 11;
    hud.dark_idx = 12;
    hud.hover_visible = 1;
    strcpy(hud.hover_tooltip, " A \t|  B  | ignored");
    hud.hover_x = W - 1;
    hud.hover_y = H - 1;
    memset(fb, 0, sizeof(fb));
    realmrun_hud_render(&hud, NULL, fb, W, H, W);

    int x = W - 1 - 16 - 12;
    int y = H - 1 - 28 - 14;
    CHECK(fb[y * W + x] == hud.gold_idx);
    CHECK(fb[(y + 27) * W + x + 15] == hud.gold_idx);
    CHECK(fb[(y + 1) * W + x + 1] == hud.dark_idx);
    CHECK(fb[y * W + x - 1] == 0);
    CHECK(fb[y * W + x + 16] == 0);
    CHECK(fb[(y + 4) * W + x + 6] == hud.gold_idx);
    CHECK(fb[(y + 16) * W + x + 5] == hud.white_idx);

    strcpy(hud.hover_tooltip, "  A long tooltip line  ");
    hud.hover_x = 0;
    hud.hover_y = 0;
    memset(fb, 0, sizeof(fb));
    realmrun_hud_render(&hud, NULL, fb, W, H, W);
    CHECK(fb[14 * W + 4] == hud.gold_idx);
    CHECK(fb[29 * W + W - 5] == hud.gold_idx);
    CHECK(fb[30 * W + 4] == 0);

    hud.options_buf.hover_tooltips = 0;
    memset(fb, 0, sizeof(fb));
    realmrun_hud_render(&hud, NULL, fb, W, H, W);
    CHECK(fb[14 * W + 4] == 0);
}

static void check_input_mode_hint(void *ctx, uint8_t *fb, int fb_w, int fb_h, int pitch,
                                 int x, int y, const char *str, uint8_t color,
                                 int shadow_color, realmrun_text_style style,
                                 realmrun_text_align align)
{
    (void)fb;
    (void)fb_w;
    (void)fb_h;
    (void)pitch;
    (void)color;
    (void)shadow_color;
    (void)style;
    (void)align;
    if (x == 264 && y == 465)
        *(const char **)ctx = str;
}

static void test_input_mode_hints(void)
{
    enum { W = REALMRUN_HUD_FB_W, H = REALMRUN_HUD_FB_H };
    uint8_t fb[W * H];
    const char *hint = NULL;
    const realmrun_text_renderer text_ren = {
        .ctx = &hint,
        .draw_text = check_input_mode_hint,
    };
    const char *const expected[] = {
        NULL,
        "[A]ACT [B]BACK [X]NEXT STACK [Y]PEACE [LB/RB]ZOOM [START]TURN",
        "[TAP]ACT [DRAG]SCROLL [HOLD]INSPECT [END]TURN",
    };
    const realmrun_pcx mainscr = {0};
    realmrun_hud_view_model hud;
    realmrun_hud_init(&hud, NULL);
    hud.mainscr_art = &mainscr;
    hud.text_ren = &text_ren;
    hud.gold_idx = 10;
    hud.dark_idx = 12;

    for (uint8_t mode = 0; mode <= 2; mode++) {
        hud.input_mode = mode;
        hint = NULL;
        memset(fb, 0, sizeof(fb));
        realmrun_hud_render(&hud, NULL, fb, W, H, W);
        CHECK(fb[462 * W + 36] == (mode ? hud.gold_idx : 0));
        CHECK(fb[463 * W + 37] == (mode ? hud.dark_idx : 0));
        CHECK(fb[475 * W + 491] == (mode ? hud.gold_idx : 0));
        CHECK(fb[462 * W + 492] == 0);
        CHECK(expected[mode] ? hint && strcmp(hint, expected[mode]) == 0 : !hint);
    }
}

static void test_capture_modal_raze(const char *dir)
{
    realmrun_frontend_opts fopts = {0};
    fopts.scenario_dir = dir;
    fopts.seed = 88;
    fopts.start_treasury = 100;
    fopts.have_ai_mask = 1;
    fopts.ai_mask = 0;

    realmrun_frontend_session fs = {0};
    CHECK(realmrun_frontend_session_open(&fs, &fopts) == REALMRUN_OK);

    realmrun_hud_view_model hud;
    realmrun_hud_init(&hud, NULL);
    CHECK(realmrun_hud_sync(&hud, &fs) == 1);

    /* Bravo is index 1, owned by side 2. Open the 2x2 Capture modal for side 1. */
    CHECK(fs.session.game.cities.cities[1].side == 2);
    int razed_before = fs.session.diplomacy.razed[1][2];

    hud.dialog.kind = REALMRUN_HUD_MODAL_CITY_CAPTURE;
    hud.dialog.city_index = 1;
    hud.dialog.target_side = 1;
    hud.dialog.selected_button = 0;

    realmrun_hud_result res = REALMRUN_HUD_RES_NONE;
    /* 0 (Occupy) -> RIGHT -> 1 (Pillage) -> DOWN -> 3 (Raze) */
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_RIGHT, &res) == REALMRUN_OK);
    CHECK(hud.dialog.selected_button == 1);
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_DOWN, &res) == REALMRUN_OK);
    CHECK(hud.dialog.selected_button == 3);

    uint8_t fb[REALMRUN_HUD_FB_W * REALMRUN_HUD_FB_H];
    hud.dlg_smal_art = NULL;
    memset(fb, 0, sizeof(fb));
    realmrun_hud_render(&hud, &fs, fb, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H, REALMRUN_HUD_FB_W);
    const int dx = REALMRUN_HUD_DLG_SMAL_X, dy = REALMRUN_HUD_DLG_SMAL_Y;
    CHECK(count_color_in_rect(fb, REALMRUN_HUD_FB_W, dx + 38, dy + 82,
                              90, 7, hud.gold_idx) > 0);

    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_CONFIRM, &res) == REALMRUN_OK);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_NONE);
    CHECK(fs.session.game.cities.cities[1].razed == 1);
    CHECK(fs.session.game.cities.cities[1].side == REALMRUN_SIDE_NEUTRAL);
    CHECK(fs.session.diplomacy.razed[1][2] == razed_before + 1);
    CHECK(realmrun_diplo_term_razing(fs.session.diplomacy.razed[1][2], 0) >= 20);

    hud.dialog.kind = REALMRUN_HUD_MODAL_CITY_OPS;
    hud.dialog.city_index = 0;
    memset(fb, 0, sizeof(fb));
    realmrun_hud_render(&hud, &fs, fb, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H, REALMRUN_HUD_FB_W);
    CHECK(count_color_in_rect(fb, REALMRUN_HUD_FB_W, dx + 48, dy + 56,
                              90, 7, hud.gold_idx) > 0);

    hud.dialog.kind = REALMRUN_HUD_MODAL_SPLIT;
    hud.dialog.split_max = 2;
    hud.dialog.split_take = 1;
    memset(fb, 0, sizeof(fb));
    realmrun_hud_render(&hud, &fs, fb, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H, REALMRUN_HUD_FB_W);
    CHECK(count_color_in_rect(fb, REALMRUN_HUD_FB_W, dx + 48, dy + 66,
                              90, 7, hud.gold_idx) > 0);

    realmrun_frontend_session_close(&fs);
}

static void test_sage_inspect_help_and_spell_target(const char *dir)
{
    realmrun_frontend_opts fopts = {0};
    fopts.scenario_dir = dir;
    fopts.seed = 88;
    fopts.start_treasury = 100;
    fopts.have_ai_mask = 1;
    fopts.ai_mask = 0;

    realmrun_frontend_session fs = {0};
    CHECK(realmrun_frontend_session_open(&fs, &fopts) == REALMRUN_OK);
    realmrun_hud_view_model hud;
    realmrun_hud_init(&hud, NULL);
    CHECK(realmrun_hud_sync(&hud, &fs) == 1);
    uint8_t *fb = calloc(640 * 480, 1);
    CHECK(fb != NULL);
    realmrun_hud_result res = REALMRUN_HUD_RES_NONE;

    realmrun_hud_open_help(&hud);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_HELP);
    realmrun_hud_render(&hud, &fs, fb, 640, 480, 640);
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_BACK, &res) == REALMRUN_OK);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_NONE);

    realmrun_hud_open_inspect(&hud, 0, 0);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_INSPECT);
    realmrun_hud_render(&hud, &fs, fb, 640, 480, 640);
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_BACK, &res) == REALMRUN_OK);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_NONE);

    realmrun_hud_open_sage(&hud, 0);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_SAGE);
    realmrun_hud_render(&hud, &fs, fb, 640, 480, 640);
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_DOWN, &res) == REALMRUN_OK);
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_BACK, &res) == REALMRUN_OK);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_NONE);

    realmrun_hud_set_spell_target_mode(&hud, 1);
    CHECK(hud.spell_target_mode_enabled == 1);
    hud.spell_target_active = 1;
    hud.spell_target_idx = 0;
    hud.spell_target_hero_id = 0;
    realmrun_hud_render(&hud, &fs, fb, 640, 480, 640);
    CHECK(realmrun_hud_apply_action(&hud, &fs, REALMRUN_HUD_ACT_BACK, &res) == REALMRUN_OK);
    CHECK(hud.spell_target_active == 0);
    CHECK(hud.spell_target_hero_id == -1);
    realmrun_hud_set_spell_target_mode(&hud, 0);
    CHECK(hud.spell_target_mode_enabled == -1);

    free(fb);
    realmrun_frontend_session_close(&fs);
}

static void test_framed_cache_and_map_only(const realmrun_frontend_opts *opts)
{
    realmrun_frontend_session fs = {0};
    realmrun_err err = realmrun_frontend_session_open(&fs, opts);
    CHECK(err == REALMRUN_OK);
    if (err != REALMRUN_OK) return;
    realmrun_bmp saved_strat = fs.strat;
    int saved_have_strat = fs.have_strat;
    realmrun_terrcol orig_terrcol = fs.terrcol;
    int orig_have_terrcol = fs.have_terrcol;
    const realmrun_map *orig_scene_map = fs.scene.map;
    realmrun_map_sprites *saved_sprites = fs.sprites;
    int saved_city_count = fs.session.game.cities.count;
    realmrun_hud_view_model hud;
    realmrun_pcx mainscr = {0};
    static uint8_t a[640 * 480], b[640 * 480], strat[16];
    realmrun_hud_init(&hud, NULL);
    hud.mainscr_art = &mainscr;
    hud.map_dst_x = 36; hud.map_dst_y = 84;
    fs.view.view_w = 456; fs.view.view_h = 356;
    fs.hidden_map = 1;
    fs.have_strat = 1; fs.strat.width = 4; fs.strat.height = 4;
    fs.strat.pixels = strat;
    memset(strat, 1, sizeof(strat));
    for (int step = 0; step < 4; step++) {
        if (step == 1) realmrun_fog_reveal(&fs.session.game.fog, 1, 7, 7, 0);
        if (step == 2 && fs.session.game.cities.count)
            fs.session.game.cities.cities[0].side = 2;
        if (step == 3) fs.palette[3] ^= 255;
        memset(a, 77, sizeof(a)); memset(b, 77, sizeof(b));
        realmrun_hud_render(&hud, &fs, a, 640, 480, 640);
        realmrun_hud_render(&hud, &fs, b, 640, 480, 640);
        CHECK(memcmp(a, b, sizeof(a)) == 0);
        /* Force a cache miss, then check that rebuilding yields the same image. */
        hud.dark_idx ^= 1;
        realmrun_hud_render(&hud, &fs, b, 640, 480, 640);
        hud.dark_idx ^= 1;
        memset(b, 77, sizeof(b));
        realmrun_hud_render(&hud, &fs, b, 640, 480, 640);
        CHECK(memcmp(a, b, sizeof(a)) == 0);
    }
    hud.render_map_only = 1;
    memset(b, 77, sizeof(b));
    realmrun_hud_render(&hud, &fs, b, 640, 480, 640);
    for (int y = 0; y < 480; y++) for (int x = 0; x < 640; x++)
        CHECK(b[y * 640 + x] == ((x >= 36 && x < 492 && y >= 84 && y < 440)
                                  ? a[y * 640 + x] : 77));
    /* Nonstandard framebuffer sizes must take the full rendering path. */
    memset(a, 77, sizeof(a)); memset(b, 77, sizeof(b));
    hud.render_map_only = 0;
    realmrun_hud_render(&hud, &fs, a, 639, 480, 640);
    hud.render_map_only = 1;
    realmrun_hud_render(&hud, &fs, b, 639, 480, 640);
    CHECK(memcmp(a, b, sizeof(a)) == 0);

    /* A terrain edit must invalidate the non-strategic minimap cache. */
    {
        uint8_t cells[8 * 8 * REALMRUN_MAP_CELL] = {0};
        uint8_t terrcol[REALMRUN_TERRCOL_SIZE] = {0};
        realmrun_map map = { .width = 8, .height = 8, .row_stride = 8,
                             .cells = cells, .cell_bytes = sizeof(cells) };
        terrcol[REALMRUN_TERRCOL_HEADER + 3 * 2] = 11;
        terrcol[REALMRUN_TERRCOL_HEADER + REALMRUN_TERRCOL_STRIDE + 3 * 2] = 22;
        fs.scene.map = &map;
        fs.scene.use_slot0 = 0;
        fs.sprites = NULL;
        fs.have_strat = 0;
        fs.hidden_map = 0;
        fs.have_terrcol = 1;
        fs.terrcol.data = terrcol;
        fs.session.game.cities.count = 0;
        hud.render_map_only = 0;
        realmrun_hud_render(&hud, &fs, a, 640, 480, 640);
        cells[(4 * 8 + 4) * REALMRUN_MAP_CELL + 1] = 1;
        realmrun_hud_render(&hud, &fs, b, 640, 480, 640);
        CHECK(a[74 * 640 + 590] == 11);
        CHECK(b[74 * 640 + 590] == 22);
    }
    fs.strat = saved_strat;
    fs.have_strat = saved_have_strat;
    fs.sprites = saved_sprites;
    fs.session.game.cities.count = saved_city_count;
    fs.terrcol = orig_terrcol;
    fs.have_terrcol = orig_have_terrcol;
    fs.scene.map = orig_scene_map;
    realmrun_frontend_session_close(&fs);
}

int main(void)
{
    test_config_defaults_and_collision();

    char dir[1024];
    const city_spec cs[] = {
        { "Alpha", 0, 0, 1 },
        { "Bravo", 6, 6, 2 },
        { "Charl", 7, 7, 3 }
    };
    const int active[] = { 1, 2, 3, 4, 5, 6, 7 };
    make_fixture(dir, 8, 8, 8, cs, 3, active, 7);

    realmrun_frontend_opts opts = {0};
    opts.scenario_dir = dir;
    opts.seed = 42;
    opts.start_treasury = 100;
    opts.have_ai_mask = 1;
    opts.ai_mask = 0; /* human hotseat by default */

    realmrun_frontend_session fs = {0};
    CHECK(realmrun_frontend_session_open(&fs, &opts) == REALMRUN_OK);
    test_framed_cache_and_map_only(&opts);

    test_strip_and_idle_sync(&fs);
    test_stacks_fog_and_selection(&fs);
    test_incoming_peace_queue_and_decline(&fs);
    test_outgoing_peace_dialog_and_bands(&fs);
    test_bribe_dialog_and_payment(&fs);
    test_ruin_search_dialog_and_action();
    test_input_action_table(&fs);
    test_victory_modal_f08(&fs);
    test_hotseat_banner_and_modal_blocking(&fs);
    test_turn_banner_art();
    test_path_and_cursor_overlay(&fs);
    test_hero_satchel_and_ground_items(dir);
    test_hero_join_levelup_spells_quests_and_death(dir);
    test_two_heroes_level_up_same_battle(dir);
    test_reports_and_history_modes(dir);
    test_options_modal_and_grid_arrows(dir);
    test_hover_tooltip();
    test_input_mode_hints();
    test_capture_modal_raze(dir);
    test_sage_inspect_help_and_spell_target(dir);

    realmrun_frontend_session_close(&fs);
    cleanup_fixture(dir);
    TEST_EXIT();
}
