/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "test_util.h"

#include "../src/core/viewport.h"

#define GAME_W 640
#define GAME_H 480

static void test_fit_sizes(void)
{
    realmrun_viewport vp;

    /* nearest, exact fit: 640x480 -> 1600x1200 is 2.5x, no border (the Claw) */
    realmrun_viewport_config a = { GAME_W, GAME_H, 1600, 1200, REALMRUN_FIT_NEAREST, REALMRUN_ROT_0 };
    realmrun_viewport_compute(&a, &vp);
    CHECK(vp.scale == 2.5);
    CHECK(vp.dst_w == 1600 && vp.dst_h == 1200);
    CHECK(vp.dst_x == 0 && vp.dst_y == 0);

    /* nearest, wider window: letterboxed left/right, aspect kept */
    realmrun_viewport_config b = { GAME_W, GAME_H, 1920, 1200, REALMRUN_FIT_NEAREST, REALMRUN_ROT_0 };
    realmrun_viewport_compute(&b, &vp);
    CHECK(vp.scale == 2.5);
    CHECK(vp.dst_w == 1600 && vp.dst_h == 1200);
    CHECK(vp.dst_x == 160 && vp.dst_y == 0);

    /* integer, exact 2x */
    realmrun_viewport_config c = { GAME_W, GAME_H, 1280, 960, REALMRUN_FIT_INTEGER, REALMRUN_ROT_0 };
    realmrun_viewport_compute(&c, &vp);
    CHECK(vp.scale == 2.0);
    CHECK(vp.dst_w == 1280 && vp.dst_h == 960);

    /* integer, non-exact window: floors to 2x with a border */
    realmrun_viewport_config d = { GAME_W, GAME_H, 1400, 1000, REALMRUN_FIT_INTEGER, REALMRUN_ROT_0 };
    realmrun_viewport_compute(&d, &vp);
    CHECK(vp.scale == 2.0);
    CHECK(vp.dst_w == 1280 && vp.dst_h == 960);
    CHECK(vp.dst_x == 60 && vp.dst_y == 20);

    /* integer never drops below 1x even when the window is too small */
    realmrun_viewport_config e = { GAME_W, GAME_H, 320, 240, REALMRUN_FIT_INTEGER, REALMRUN_ROT_0 };
    realmrun_viewport_compute(&e, &vp);
    CHECK(vp.scale == 1.0);
    CHECK(vp.dst_w == 640 && vp.dst_h == 480);

    /* rotation swaps the displayed dimensions for the fit */
    realmrun_viewport_config f = { GAME_W, GAME_H, 480, 640, REALMRUN_FIT_NEAREST, REALMRUN_ROT_90 };
    realmrun_viewport_compute(&f, &vp);
    CHECK(vp.scale == 1.0);
    CHECK(vp.dst_w == 480 && vp.dst_h == 640); /* portrait */

    realmrun_viewport_config g = { GAME_W, GAME_H, 1200, 1600, REALMRUN_FIT_INTEGER, REALMRUN_ROT_270 };
    realmrun_viewport_compute(&g, &vp);
    CHECK(vp.scale == 2.0); /* min(1200/480, 1600/640) = min(2.5, 2.5) */
    CHECK(vp.dst_w == 960 && vp.dst_h == 1280);
}

/* game -> window -> game recovers the original pixel, for every rotation. */
static void roundtrip_all(int win_w, int win_h, realmrun_fit_mode fit)
{
    const realmrun_rotation rots[4] = { REALMRUN_ROT_0, REALMRUN_ROT_90, REALMRUN_ROT_180,
                                        REALMRUN_ROT_270 };
    const int xs[5] = { 0, 1, 320, 638, 639 };
    const int ys[5] = { 0, 1, 240, 478, 479 };

    for (int ri = 0; ri < 4; ri++) {
        realmrun_viewport vp;
        realmrun_viewport_config cfg = { GAME_W, GAME_H, win_w, win_h, fit, rots[ri] };
        realmrun_viewport_compute(&cfg, &vp);
        CHECK(vp.scale >= 1.0);

        for (int xi = 0; xi < 5; xi++) {
            for (int yi = 0; yi < 5; yi++) {
                int wx, wy, gx, gy;
                realmrun_viewport_game_to_window(&vp, xs[xi], ys[yi], &wx, &wy);
                int inside = realmrun_viewport_window_to_game(&vp, wx, wy, &gx, &gy);
                CHECK(inside == 1);
                CHECK(gx == xs[xi]);
                CHECK(gy == ys[yi]);
            }
        }
    }
}

static void test_pointer_roundtrip(void)
{
    roundtrip_all(1280, 960, REALMRUN_FIT_INTEGER);  /* 2x */
    roundtrip_all(2000, 2000, REALMRUN_FIT_INTEGER); /* 3x, offset border */
    roundtrip_all(1600, 1200, REALMRUN_FIT_NEAREST); /* 2.5x fractional */
}

/* Exhaustive game -> window -> game over EVERY game pixel. At fractional scales
 * the window->game map used to floor fx/scale while game->window sampled the
 * pixel centre, so a 1.25x scale lost ~1/5 of the columns (800x600 regression).
 * Only scales >= 1 are invertible (downscaling is many-to-one), so we assert the
 * recovery exactly there and merely require no crash/out-of-range otherwise. */
static void roundtrip_exhaustive(int win_w, int win_h, realmrun_fit_mode fit)
{
    const realmrun_rotation rots[4] = { REALMRUN_ROT_0, REALMRUN_ROT_90, REALMRUN_ROT_180,
                                        REALMRUN_ROT_270 };
    for (int ri = 0; ri < 4; ri++) {
        realmrun_viewport vp;
        realmrun_viewport_config cfg = { GAME_W, GAME_H, win_w, win_h, fit, rots[ri] };
        realmrun_viewport_compute(&cfg, &vp);

        for (int gy = 0; gy < GAME_H; gy++) {
            for (int gx = 0; gx < GAME_W; gx++) {
                int wx, wy, rx, ry;
                realmrun_viewport_game_to_window(&vp, gx, gy, &wx, &wy);
                int inside = realmrun_viewport_window_to_game(&vp, wx, wy, &rx, &ry);
                if (vp.scale >= 1.0) {
                    CHECK(inside == 1);
                    CHECK(rx == gx && ry == gy);
                } else {
                    CHECK(rx >= 0 && rx < GAME_W && ry >= 0 && ry < GAME_H);
                }
            }
        }
    }
}

static void test_pointer_roundtrip_exhaustive(void)
{
    /* 800x600: scale 1.25 -- the exact case the finding flagged. */
    roundtrip_exhaustive(800, 600, REALMRUN_FIT_NEAREST);
    /* 1600x1200 image on a 1920x1200 panel (2.5x, letterboxed). */
    roundtrip_exhaustive(1920, 1200, REALMRUN_FIT_NEAREST);
    /* Common handheld panels with fractional scales. */
    roundtrip_exhaustive(1024, 600, REALMRUN_FIT_NEAREST);
    roundtrip_exhaustive(1280, 800, REALMRUN_FIT_NEAREST);
}

/* The rotation actually reorients: the game top-left maps to a different window
 * corner for each rotation. */
static void test_rotation_orientation(void)
{
    int wx0, wy0, wx90, wy90, wx180, wy180, wx270, wy270;
    realmrun_viewport vp;

    realmrun_viewport_config c0 = { GAME_W, GAME_H, 1280, 960, REALMRUN_FIT_INTEGER, REALMRUN_ROT_0 };
    realmrun_viewport_compute(&c0, &vp);
    realmrun_viewport_game_to_window(&vp, 0, 0, &wx0, &wy0);
    CHECK(wx0 < vp.dst_x + vp.dst_w / 2 && wy0 < vp.dst_y + vp.dst_h / 2); /* top-left */

    realmrun_viewport_config c90 = { GAME_W, GAME_H, 960, 1280, REALMRUN_FIT_INTEGER, REALMRUN_ROT_90 };
    realmrun_viewport_compute(&c90, &vp);
    realmrun_viewport_game_to_window(&vp, 0, 0, &wx90, &wy90);
    CHECK(wx90 > vp.dst_x + vp.dst_w / 2 && wy90 < vp.dst_y + vp.dst_h / 2); /* top-right */

    realmrun_viewport_config c180 = { GAME_W, GAME_H, 1280, 960, REALMRUN_FIT_INTEGER, REALMRUN_ROT_180 };
    realmrun_viewport_compute(&c180, &vp);
    realmrun_viewport_game_to_window(&vp, 0, 0, &wx180, &wy180);
    CHECK(wx180 > vp.dst_x + vp.dst_w / 2 && wy180 > vp.dst_y + vp.dst_h / 2); /* bottom-right */

    realmrun_viewport_config c270 = { GAME_W, GAME_H, 960, 1280, REALMRUN_FIT_INTEGER, REALMRUN_ROT_270 };
    realmrun_viewport_compute(&c270, &vp);
    realmrun_viewport_game_to_window(&vp, 0, 0, &wx270, &wy270);
    CHECK(wx270 < vp.dst_x + vp.dst_w / 2 && wy270 > vp.dst_y + vp.dst_h / 2); /* bottom-left */
}

static void test_letterbox_outside(void)
{
    realmrun_viewport vp;
    realmrun_viewport_config cfg = { GAME_W, GAME_H, 1920, 1200, REALMRUN_FIT_NEAREST, REALMRUN_ROT_0 };
    realmrun_viewport_compute(&cfg, &vp);
    CHECK(vp.dst_x == 160);

    int gx, gy;
    /* left border */
    CHECK(realmrun_viewport_window_to_game(&vp, 10, 600, &gx, &gy) == 0);
    CHECK(gx == 0);
    /* right border, clamps to the last column */
    CHECK(realmrun_viewport_window_to_game(&vp, 1900, 600, &gx, &gy) == 0);
    CHECK(gx == GAME_W - 1);
    /* inside */
    CHECK(realmrun_viewport_window_to_game(&vp, 960, 600, &gx, &gy) == 1);
    CHECK(gx >= 0 && gx < GAME_W && gy >= 0 && gy < GAME_H);
}

static void test_edge_pixels(void)
{
    realmrun_viewport vp;
    realmrun_viewport_config cfg = { GAME_W, GAME_H, 1280, 960, REALMRUN_FIT_INTEGER, REALMRUN_ROT_0 };
    realmrun_viewport_compute(&cfg, &vp);

    int gx, gy;
    /* the very first and last window pixels of the image map to edge columns/rows */
    CHECK(realmrun_viewport_window_to_game(&vp, vp.dst_x, vp.dst_y, &gx, &gy) == 1);
    CHECK(gx == 0 && gy == 0);
    CHECK(realmrun_viewport_window_to_game(&vp, vp.dst_x + vp.dst_w - 1, vp.dst_y + vp.dst_h - 1,
                                          &gx, &gy) == 1);
    CHECK(gx == GAME_W - 1 && gy == GAME_H - 1);
}

int main(void)
{
    test_fit_sizes();
    test_pointer_roundtrip();
    test_pointer_roundtrip_exhaustive();
    test_rotation_orientation();
    test_letterbox_outside();
    test_edge_pixels();
    TEST_EXIT();
}
