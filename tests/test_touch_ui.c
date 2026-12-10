/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "test_util.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "../src/core/sage_res.h"
#include "../src/core/touch.h"
#include "../src/core/viewport.h"
#include "../src/ui/ui.h"
#include "../src/ui/touch_ui.h"

/* T-M3-touch: wiring the pure gesture recogniser (src/core/touch.*) to the SAGE
 * screen engine (src/ui/ui.*). Synthetic gesture sequences -> expected UI
 * actions/activations on a synthetic screen built with the S-M3-01b fixture
 * recipe (the same recipe tests/test_ui.c uses); viewport coordinate mapping
 * (aspect-fit letterbox, rotation/scale), letterbox rejection, and the D-015
 * lock-out guard (touch stays usable in UI screens). Pure C11, no SDL, no game
 * bytes. */

#define GAME_W 640
#define GAME_H 480
#define FILL   0xAA

/* ---- synthetic SAGE fixture (S-M3-01b recipe, mirrors test_ui.c) ---------- */

static void put_u32(uint8_t *b, size_t off, uint32_t v)
{
    b[off + 0] = (uint8_t)(v & 0xFF);
    b[off + 1] = (uint8_t)((v >> 8) & 0xFF);
    b[off + 2] = (uint8_t)((v >> 16) & 0xFF);
    b[off + 3] = (uint8_t)((v >> 24) & 0xFF);
}

static void put_node(uint8_t *b, size_t off, const uint32_t cols[11])
{
    for (unsigned k = 0; k < 11; k++)
        put_u32(b, off + k * 4u, cols[k]);
}

static size_t put_hdr(uint8_t *b, size_t *p, uint32_t recsize, uint32_t nbytes)
{
    put_u32(b, *p, recsize);
    put_u32(b, *p + 4, nbytes);
    *p += 8;
    size_t rec_off = *p;
    *p += nbytes;
    return rec_off;
}

static void put_trailer(uint8_t *b, size_t *p)
{
    memset(b + *p, FILL, REALMRUN_SAGE_SECTION_TRAILER);
    *p += REALMRUN_SAGE_SECTION_TRAILER;
}

static void cols_container(uint32_t c[11], uint32_t id)
{
    memset(c, 0, 11 * sizeof(uint32_t));
    c[0] = 1;   c[1] = id;
    c[2] = 0;   c[3] = 0;
    c[9] = 640; c[10] = 480;   /* class-1 w,h in cols 9,10 (documented) */
}

static void cols_widget19(uint32_t c[11], uint32_t id, uint32_t x, uint32_t y,
                          uint32_t w, uint32_t h)
{
    memset(c, 0, 11 * sizeof(uint32_t));
    c[0] = 19;  c[1] = id;
    c[2] = x;   c[3] = y;
    c[5] = w;   c[6] = h;       /* class-19 w,h in cols 5,6 (documented) */
    c[8] = 1;                   /* font id */
}

/* One screen: a 640x480 container + two non-overlapping button rows.
 * Button A: (100,100,160,40) centre (180,120); Button B: (100,300,160,40)
 * centre (180,320). */
static size_t build_screen(uint8_t *b)
{
    size_t p = 0;
    memset(b, FILL, 1024);

    /* header (40 B) */
    memcpy(b, "[SAGE40]", 8);
    put_u32(b, 0x08, 1);        /* version */
    put_u32(b, 0x0c, 0);
    put_u32(b, 0x10, 2);        /* font count */
    put_u32(b, 0x14, 40);       /* font recsize */
    put_u32(b, 0x18, 80);       /* font dir bytes == 2*40 */
    put_u32(b, 0x1c, 0);
    put_u32(b, 0x20, 0x8200);
    put_u32(b, 0x24, 0x5f80abcd);
    p = 40;

    /* font dir (2 x 40 B) */
    put_u32(b, 0x28 + 0x1c, 1);
    memcpy(b + 0x28 + 0x20, "Arial", 6);
    put_u32(b, 0x28 + 40 + 0x1c, 2);
    memcpy(b + 0x28 + 40 + 0x20, "Uncial A", 8);
    p = 40 + 80;

    /* five multi-record lookup sections (0-4): nrec != 1 -> excluded by the walk */
    put_hdr(b, &p, 60, 120); put_trailer(b, &p);
    put_hdr(b, &p, 52, 104); put_trailer(b, &p);
    put_hdr(b, &p, 32, 64);  put_trailer(b, &p);
    size_t s3 = put_hdr(b, &p, 20, 40);
    put_u32(b, s3 + 8, 640); put_u32(b, s3 + 12, 480);
    put_trailer(b, &p);
    put_hdr(b, &p, 32, 64);  put_trailer(b, &p);

    /* a 2-record canvas table (excluded: not single-record) */
    size_t cvs = put_hdr(b, &p, 20, 40);
    put_u32(b, cvs + 0, 0); put_u32(b, cvs + 4, 0);
    put_u32(b, cvs + 8, 640); put_u32(b, cvs + 12, 480);
    put_trailer(b, &p);

    /* the one screen blob: single-record section (recsize == nbytes) */
    {
        uint32_t c[11];
        uint32_t nbytes = 44u * 3u; /* container + 2 buttons */
        size_t r = put_hdr(b, &p, nbytes, nbytes);
        size_t o = r;
        cols_container(c, 1);                    put_node(b, o, c); o += 44;
        cols_widget19(c, 2, 100, 100, 160, 40);  put_node(b, o, c); o += 44;
        cols_widget19(c, 3, 100, 300, 160, 40);  put_node(b, o, c); o += 44;
        (void)o;
        put_trailer(b, &p);
    }

    /* (0,0) chain terminator + a small string pool */
    put_u32(b, p, 0); put_u32(b, p + 4, 0); p += 8;
    b[p++] = 0x07;
    memcpy(b + p, "TOUCHPOOL", 9); p += 9; b[p++] = 0x00;

    return p;
}

/* Parse + build the fixture into `ui`, returning the first (only) screen. */
static const realmrun_ui_screen *build_ui(realmrun_ui *ui, realmrun_sage_res *res,
                                          uint8_t *b)
{
    size_t len = build_screen(b);
    CHECK(realmrun_sage_res_parse(b, len, res) == REALMRUN_OK);
    CHECK(realmrun_ui_build(ui, res, NULL) == REALMRUN_OK);
    CHECK(ui->screen_count == 1);
    CHECK(ui->screens[0].node_count == 3);
    return &ui->screens[0];
}

/* ---- helpers -------------------------------------------------------------- */

static realmrun_touch_action mk(realmrun_touch_action_kind k, float x, float y)
{
    realmrun_touch_action a;
    memset(&a, 0, sizeof(a));
    a.kind = k;
    a.x = x;
    a.y = y;
    return a;
}

/* Normalised window touch coordinate that maps back to game pixel (gx,gy) under
 * view `v` (inverse of the viewport mapping; round-trips exactly for scale>=1). */
static void game_to_touch(const realmrun_touch_ui_view *v, int gx, int gy,
                          float *nx, float *ny)
{
    int wx, wy;
    realmrun_viewport_game_to_window(&v->vp, gx, gy, &wx, &wy);
    *nx = (float)wx / (float)v->win_w;
    *ny = (float)wy / (float)v->win_h;
}

static int node_index(const realmrun_ui_screen *scr, int local)
{
    return scr->node_begin + local;
}

/* ---- coordinate mapping --------------------------------------------------- */

static void test_map_identity(void)
{
    /* 640x480 window, no scale, no rotation: normalised -> game is a plain
     * multiply; a centre touch lands on the centre pixel. */
    realmrun_touch_ui_view v;
    realmrun_viewport_config cfg = { GAME_W, GAME_H, 640, 480,
                                     REALMRUN_FIT_NEAREST, REALMRUN_ROT_0 };
    realmrun_touch_ui_view_init(&v, &cfg);

    int gx, gy;
    CHECK(realmrun_touch_ui_map(&v, 0.5f, 0.5f, &gx, &gy) == 1);
    CHECK(gx == 320 && gy == 240);
    CHECK(realmrun_touch_ui_map(&v, 0.0f, 0.0f, &gx, &gy) == 1);
    CHECK(gx == 0 && gy == 0);
}

static void test_map_scaled_letterbox(void)
{
    /* 1920x1200 window, game 640x480: aspect-fit 2.5x -> 1600x1200 with 160 px
     * pillarbox either side. A touch in the left bar is outside the image; a
     * touch in the image maps and reports inside. */
    realmrun_touch_ui_view v;
    realmrun_viewport_config cfg = { GAME_W, GAME_H, 1920, 1200,
                                     REALMRUN_FIT_NEAREST, REALMRUN_ROT_0 };
    realmrun_touch_ui_view_init(&v, &cfg);
    CHECK(v.vp.dst_x == 160 && v.vp.dst_w == 1600);

    int gx, gy;
    /* nx=0.02 -> win_x=38 < 160 -> letterbox bar */
    CHECK(realmrun_touch_ui_map(&v, 0.02f, 0.5f, &gx, &gy) == 0);
    /* centre of the window is the centre of the image */
    CHECK(realmrun_touch_ui_map(&v, 0.5f, 0.5f, &gx, &gy) == 1);
    CHECK(gx == 320 && gy == 240);
}

static void test_map_rotation_roundtrip(void)
{
    /* For every rotation, a touch synthesised from a game pixel (via the inverse
     * viewport mapping) maps back to that same pixel: the layer is rotation-safe
     * because it defers to realmrun_viewport_*. */
    const realmrun_rotation rots[4] = { REALMRUN_ROT_0, REALMRUN_ROT_90,
                                        REALMRUN_ROT_180, REALMRUN_ROT_270 };
    const int gxs[3] = { 0, 180, 639 };
    const int gys[3] = { 0, 120, 479 };

    for (int ri = 0; ri < 4; ri++) {
        realmrun_touch_ui_view v;
        /* square window so no rotation degenerates the fit */
        realmrun_viewport_config cfg = { GAME_W, GAME_H, 1280, 1280,
                                         REALMRUN_FIT_NEAREST, rots[ri] };
        realmrun_touch_ui_view_init(&v, &cfg);
        for (int xi = 0; xi < 3; xi++) {
            for (int yi = 0; yi < 3; yi++) {
                float nx, ny;
                game_to_touch(&v, gxs[xi], gys[yi], &nx, &ny);
                int gx, gy;
                int inside = realmrun_touch_ui_map(&v, nx, ny, &gx, &gy);
                CHECK(inside == 1);
                CHECK(gx == gxs[xi] && gy == gys[yi]);
            }
        }
    }
}

/* ---- gesture -> UI action ------------------------------------------------- */

static void test_tap_activates(realmrun_ui *ui)
{
    uint8_t b[1024];
    realmrun_sage_res res;
    const realmrun_ui_screen *scr = build_ui(ui, &res, b);

    realmrun_touch_ui_view v;
    realmrun_viewport_config cfg = { GAME_W, GAME_H, 640, 480,
                                     REALMRUN_FIT_NEAREST, REALMRUN_ROT_0 };
    realmrun_touch_ui_view_init(&v, &cfg);

    realmrun_ui_input in;
    realmrun_ui_input_init(&in);

    /* A tap at the centre of button A (game 180,120) activates button A. */
    float nx, ny;
    game_to_touch(&v, 180, 120, &nx, &ny);
    realmrun_touch_action a = mk(REALMRUN_TOUCH_TAP, nx, ny);
    realmrun_touch_ui_result r = realmrun_touch_ui_handle(&v, &in, ui, scr, &a);
    CHECK(r.kind == REALMRUN_TOUCH_UI_ACTIVATE);
    CHECK(r.reason == REALMRUN_TOUCH_UI_OK);
    CHECK(r.node == node_index(scr, 1)); /* button A */
    CHECK(r.inside == 1);
    CHECK(r.game_x == 180 && r.game_y == 120);
    /* the pointer API was driven: focus followed the press, press released */
    CHECK(in.focused == node_index(scr, 1));
    CHECK(in.pressed == -1);

    /* A double tap is also an activate (documented realmrun default; the game
     * meaning of a double tap is an open question). Hit button B this time. */
    game_to_touch(&v, 180, 320, &nx, &ny);
    a = mk(REALMRUN_TOUCH_DOUBLE_TAP, nx, ny);
    r = realmrun_touch_ui_handle(&v, &in, ui, scr, &a);
    CHECK(r.kind == REALMRUN_TOUCH_UI_ACTIVATE);
    CHECK(r.node == node_index(scr, 2)); /* button B */
    CHECK(in.focused == node_index(scr, 2));
}

static void test_tap_empty_and_letterbox(realmrun_ui *ui)
{
    uint8_t b[1024];
    realmrun_sage_res res;
    const realmrun_ui_screen *scr = build_ui(ui, &res, b);

    realmrun_ui_input in;
    realmrun_ui_input_init(&in);

    /* Tap on empty canvas (inside the image, but between the buttons, on the
     * bare container) activates the container — it is a hit node. A tap in a
     * region with NO node would be IGN_EMPTY; here the container covers all, so
     * use a letterboxed view to exercise the bar rejection. */
    realmrun_touch_ui_view v;
    realmrun_viewport_config cfg = { GAME_W, GAME_H, 1920, 1200,
                                     REALMRUN_FIT_NEAREST, REALMRUN_ROT_0 };
    realmrun_touch_ui_view_init(&v, &cfg);

    /* A tap in the left pillarbox is ignored (D-015: still handled, but a bar
     * press is not a widget press). */
    realmrun_touch_action a = mk(REALMRUN_TOUCH_TAP, 0.02f, 0.5f);
    realmrun_touch_ui_result r = realmrun_touch_ui_handle(&v, &in, ui, scr, &a);
    CHECK(r.kind == REALMRUN_TOUCH_UI_NONE);
    CHECK(r.reason == REALMRUN_TOUCH_UI_IGN_LETTERBOX);
    CHECK(r.inside == 0);
    CHECK(in.pressed == -1 && in.focused == -1); /* nothing routed */
}

static void test_back_gestures(realmrun_ui *ui)
{
    uint8_t b[1024];
    realmrun_sage_res res;
    const realmrun_ui_screen *scr = build_ui(ui, &res, b);

    realmrun_touch_ui_view v;
    realmrun_viewport_config cfg = { GAME_W, GAME_H, 640, 480,
                                     REALMRUN_FIT_NEAREST, REALMRUN_ROT_0 };
    realmrun_touch_ui_view_init(&v, &cfg);

    realmrun_ui_input in;
    realmrun_ui_input_init(&in);

    float nx, ny;
    game_to_touch(&v, 180, 120, &nx, &ny);

    /* Long press -> back (right-click equivalent; documented menu default). */
    realmrun_touch_action a = mk(REALMRUN_TOUCH_LONG_PRESS, nx, ny);
    realmrun_touch_ui_result r = realmrun_touch_ui_handle(&v, &in, ui, scr, &a);
    CHECK(r.kind == REALMRUN_TOUCH_UI_BACK);
    CHECK(r.reason == REALMRUN_TOUCH_UI_OK);
    CHECK(r.node == node_index(scr, 1)); /* node under the finger reported */
    /* back does not capture a widget press */
    CHECK(in.pressed == -1);

    /* Two-finger tap -> back. */
    a = mk(REALMRUN_TOUCH_TWO_FINGER_TAP, nx, ny);
    r = realmrun_touch_ui_handle(&v, &in, ui, scr, &a);
    CHECK(r.kind == REALMRUN_TOUCH_UI_BACK);

    /* A long press in a letterbox bar is ignored. */
    realmrun_viewport_config lb = { GAME_W, GAME_H, 1920, 1200,
                                    REALMRUN_FIT_NEAREST, REALMRUN_ROT_0 };
    realmrun_touch_ui_view_init(&v, &lb);
    a = mk(REALMRUN_TOUCH_LONG_PRESS, 0.02f, 0.5f);
    r = realmrun_touch_ui_handle(&v, &in, ui, scr, &a);
    CHECK(r.kind == REALMRUN_TOUCH_UI_NONE);
    CHECK(r.reason == REALMRUN_TOUCH_UI_IGN_LETTERBOX);
}

static void test_drag_scroll_focus(realmrun_ui *ui)
{
    uint8_t b[1024];
    realmrun_sage_res res;
    const realmrun_ui_screen *scr = build_ui(ui, &res, b);

    realmrun_touch_ui_view v;
    realmrun_viewport_config cfg = { GAME_W, GAME_H, 640, 480,
                                     REALMRUN_FIT_NEAREST, REALMRUN_ROT_0 };
    realmrun_touch_ui_view_init(&v, &cfg);

    realmrun_ui_input in;
    realmrun_ui_input_init(&in);

    float nx, ny;
    /* Drag begins on button A, moves down to button B, releases there. */
    game_to_touch(&v, 180, 120, &nx, &ny);
    realmrun_touch_action a = mk(REALMRUN_TOUCH_DRAG_BEGIN, nx, ny);
    realmrun_touch_ui_result r = realmrun_touch_ui_handle(&v, &in, ui, scr, &a);
    CHECK(r.kind == REALMRUN_TOUCH_UI_DRAG);
    CHECK(r.node == node_index(scr, 1));
    CHECK(in.pressed == node_index(scr, 1)); /* DOWN captured the press */

    game_to_touch(&v, 180, 320, &nx, &ny);
    a = mk(REALMRUN_TOUCH_DRAG_MOVE, nx, ny);
    r = realmrun_touch_ui_handle(&v, &in, ui, scr, &a);
    CHECK(r.kind == REALMRUN_TOUCH_UI_DRAG);
    CHECK(r.node == node_index(scr, 2));     /* scroll-focus target follows */
    CHECK(in.hovered == node_index(scr, 2));
    CHECK(in.pressed == node_index(scr, 1)); /* press still held mid-drag */

    a = mk(REALMRUN_TOUCH_DRAG_END, nx, ny);
    r = realmrun_touch_ui_handle(&v, &in, ui, scr, &a);
    CHECK(r.kind == REALMRUN_TOUCH_UI_DRAG); /* a drag release never activates */
    CHECK(in.pressed == -1);                 /* UP released the press */
}

static void test_pinch_and_cancel_ignored(realmrun_ui *ui)
{
    uint8_t b[1024];
    realmrun_sage_res res;
    const realmrun_ui_screen *scr = build_ui(ui, &res, b);

    realmrun_touch_ui_view v;
    realmrun_viewport_config cfg = { GAME_W, GAME_H, 640, 480,
                                     REALMRUN_FIT_NEAREST, REALMRUN_ROT_0 };
    realmrun_touch_ui_view_init(&v, &cfg);

    realmrun_ui_input in;
    realmrun_ui_input_init(&in);

    const realmrun_touch_action_kind pinch[3] = {
        REALMRUN_TOUCH_PINCH_BEGIN, REALMRUN_TOUCH_PINCH_MOVE, REALMRUN_TOUCH_PINCH_END
    };
    for (int i = 0; i < 3; i++) {
        realmrun_touch_action a = mk(pinch[i], 0.5f, 0.5f);
        realmrun_touch_ui_result r = realmrun_touch_ui_handle(&v, &in, ui, scr, &a);
        CHECK(r.kind == REALMRUN_TOUCH_UI_NONE);
        CHECK(r.reason == REALMRUN_TOUCH_UI_IGN_PINCH); /* ignored in menus */
    }

    realmrun_touch_action a = mk(REALMRUN_TOUCH_CANCEL, 0.5f, 0.5f);
    realmrun_touch_ui_result r = realmrun_touch_ui_handle(&v, &in, ui, scr, &a);
    CHECK(r.kind == REALMRUN_TOUCH_UI_NONE);
    CHECK(r.reason == REALMRUN_TOUCH_UI_IGN_CANCEL);

    /* pinch/cancel never disturbed the pointer state */
    CHECK(in.pressed == -1 && in.focused == -1);
}

/* D-015 lock-out guard: a full recognised gesture sequence driven end-to-end
 * through the real recogniser (touch.c) stays usable on a UI screen — a tap
 * activates even on a rotated, letterboxed display. */
static void test_lockout_guard_end_to_end(realmrun_ui *ui)
{
    uint8_t b[1024];
    realmrun_sage_res res;
    const realmrun_ui_screen *scr = build_ui(ui, &res, b);

    /* A rotated, letterboxed display (portrait panel). */
    realmrun_touch_ui_view v;
    realmrun_viewport_config cfg = { GAME_W, GAME_H, 800, 1280,
                                     REALMRUN_FIT_NEAREST, REALMRUN_ROT_90 };
    realmrun_touch_ui_view_init(&v, &cfg);

    realmrun_ui_input in;
    realmrun_ui_input_init(&in);

    /* Drive the real recogniser: finger down then up within slop + time = TAP. */
    realmrun_touch_state ts;
    realmrun_touch_init(&ts, NULL);
    realmrun_touch_action acts[8];

    float nx, ny;
    game_to_touch(&v, 180, 120, &nx, &ny); /* button A centre, in display space */

    int n = realmrun_touch_finger_down(&ts, 1, nx, ny, 0, acts, 8);
    for (int i = 0; i < n; i++)
        realmrun_touch_ui_handle(&v, &in, ui, scr, &acts[i]);
    n = realmrun_touch_finger_up(&ts, 1, nx, ny, 80, acts, 8);
    CHECK(n >= 1);

    realmrun_touch_ui_kind got = REALMRUN_TOUCH_UI_NONE;
    int got_node = -1;
    for (int i = 0; i < n; i++) {
        realmrun_touch_ui_result r = realmrun_touch_ui_handle(&v, &in, ui, scr, &acts[i]);
        if (r.kind == REALMRUN_TOUCH_UI_ACTIVATE) { got = r.kind; got_node = r.node; }
    }
    CHECK(got == REALMRUN_TOUCH_UI_ACTIVATE);
    CHECK(got_node == node_index(scr, 1)); /* button A, through rotation+letterbox */
}

static void test_null_and_names(realmrun_ui *ui)
{
    uint8_t b[1024];
    realmrun_sage_res res;
    const realmrun_ui_screen *scr = build_ui(ui, &res, b);

    realmrun_touch_ui_view v;
    realmrun_viewport_config cfg = { GAME_W, GAME_H, 640, 480,
                                     REALMRUN_FIT_NEAREST, REALMRUN_ROT_0 };
    realmrun_touch_ui_view_init(&v, &cfg);

    /* NULL `in`: coords + kind still computed, no crash (no pointer state kept). */
    float nx, ny;
    game_to_touch(&v, 180, 120, &nx, &ny);
    realmrun_touch_action a = mk(REALMRUN_TOUCH_TAP, nx, ny);
    realmrun_touch_ui_result r = realmrun_touch_ui_handle(&v, NULL, ui, scr, &a);
    CHECK(r.kind == REALMRUN_TOUCH_UI_ACTIVATE);
    CHECK(r.node == node_index(scr, 1));

    /* bad args: a defensive NONE, never a crash. */
    r = realmrun_touch_ui_handle(NULL, NULL, NULL, NULL, &a);
    CHECK(r.kind == REALMRUN_TOUCH_UI_NONE);

    /* map / view NULL safety */
    int gx = 7, gy = 7;
    CHECK(realmrun_touch_ui_map(NULL, 0.5f, 0.5f, &gx, &gy) == 0);
    CHECK(gx == 0 && gy == 0);
    realmrun_touch_ui_view_init(NULL, &cfg); /* no crash */
    realmrun_touch_ui_view_init(&v, NULL);   /* no crash */

    /* names are stable, never NULL */
    CHECK(strcmp(realmrun_touch_ui_kind_name(REALMRUN_TOUCH_UI_ACTIVATE), "activate") == 0);
    CHECK(strcmp(realmrun_touch_ui_kind_name(REALMRUN_TOUCH_UI_BACK), "back") == 0);
    CHECK(strcmp(realmrun_touch_ui_kind_name(REALMRUN_TOUCH_UI_DRAG), "drag") == 0);
    CHECK(strcmp(realmrun_touch_ui_kind_name(REALMRUN_TOUCH_UI_NONE), "none") == 0);
}

int main(void)
{
    /* the engine context is ~2 MiB: heap-allocate it once and reuse. */
    realmrun_ui *ui = malloc(sizeof(*ui));
    CHECK(ui != NULL);
    if (!ui) { TEST_EXIT(); }

    test_map_identity();
    test_map_scaled_letterbox();
    test_map_rotation_roundtrip();
    test_tap_activates(ui);
    test_tap_empty_and_letterbox(ui);
    test_back_gestures(ui);
    test_drag_scroll_focus(ui);
    test_pinch_and_cancel_ignored(ui);
    test_lockout_guard_end_to_end(ui);
    test_null_and_names(ui);

    free(ui);
    TEST_EXIT();
}
