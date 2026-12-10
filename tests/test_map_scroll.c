/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "map_scroll.h"
#include "redraw.h"
#include "map_render.h"
#include "scenario.h"

#include "test_util.h"
#include <stdio.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* item1: 100 ms base timer + animation multiples + (?) defaults      */
/* ------------------------------------------------------------------ */
static void test_defaults_and_constants(void)
{
    CHECK(REALMRUN_REDRAW_BASE_TIMER_MS == 100u);
    CHECK(REALMRUN_MAP_TIMER_BASE_MS == 100u);
    CHECK(REALMRUN_MAP_TIMER_BASE_TICKS_60HZ == 6u);
    CHECK(REALMRUN_MAP_SPRITE_MULT_DEFAULT == 2u);
    CHECK(REALMRUN_MAP_WATER_MULT_DEFAULT == 3u);
    CHECK(REALMRUN_MAP_WATER_PHASES_DEFAULT == 4u);
    CHECK(REALMRUN_MAP_CLOCK_PERIOD_MS == 60000u);
    CHECK(REALMRUN_MAP_TILE_PX_DEFAULT == 48);
    CHECK(REALMRUN_MAP_EDGE_LEFT_PX_DEFAULT == 2);
    CHECK(REALMRUN_MAP_EDGE_TOP_PX_DEFAULT == 2);
    CHECK(REALMRUN_MAP_EDGE_RIGHT_PX_DEFAULT == 8);
    CHECK(REALMRUN_MAP_EDGE_BOTTOM_PX_DEFAULT == 8);
    CHECK(REALMRUN_MAP_RAMP_INIT_PX_DEFAULT == 4);
    CHECK(REALMRUN_MAP_RAMP_STEP_PX_DEFAULT == 3);
    CHECK(REALMRUN_MAP_RAMP_MAX_PX_DEFAULT == 48);

    realmrun_map_scroll ms;
    realmrun_map_scroll_init(&ms, NULL, 0);
    CHECK(ms.cfg.base_timer_ms == 100u);
    CHECK(ms.cfg.sprite_mult == 2u);
    CHECK(ms.cfg.water_mult == 3u);
    CHECK(ms.cfg.water_phases == 4u);
    CHECK(ms.cfg.clock_period_ms == 60000u);
    CHECK(ms.cfg.tile_px == 48);
    CHECK(ms.cfg.key_step_tiles == 1);
    CHECK(ms.cfg.screen_w == 640);
    CHECK(ms.cfg.screen_h == 480);
    CHECK(ms.cfg.view_w_px == 456);
    CHECK(ms.cfg.view_h_px == 356);
    CHECK(ms.cfg.edge_left_px == 2);
    CHECK(ms.cfg.edge_top_px == 2);
    CHECK(ms.cfg.edge_right_px == 8);
    CHECK(ms.cfg.edge_bottom_px == 8);
    CHECK(ms.cfg.ramp_init_px == 4);
    CHECK(ms.cfg.ramp_step_px == 3);
    CHECK(ms.cfg.ramp_max_px == 48);
    CHECK(ms.cfg.shared_base_timer == 1);
    CHECK(ms.cfg.sprite_anim_during_scroll == 1);
    CHECK(ms.cfg.key_repeat_event_driven == 1);
}

static void test_animation_multiples_and_phase_preservation(void)
{
    realmrun_redraw rd;
    realmrun_redraw_init(&rd, NULL);

    realmrun_map_scroll_config cfg;
    realmrun_map_scroll_config_defaults(&cfg);
    cfg.redraw = &rd;

    realmrun_map_scroll ms;
    realmrun_map_scroll_init(&ms, &cfg, 0);

    /* Enable both water (x3 = 300 ms, 4 phases = 1.2 s) and sprite (x2 = 200 ms). */
    realmrun_map_scroll_set_animations_visible(&ms, 1, 1, 0);
    realmrun_map_scroll_set_clock_visible(&ms, 1, 0);

    uint32_t due = 0;
    CHECK(realmrun_map_scroll_timer_armed(&ms, &due) == 1);
    /* Earliest animation tick when not scrolling is sprite at 200 ms (x2). */
    CHECK(due == 200u);

    realmrun_map_scroll_tick_result res;
    /* At 100 ms neither sprite (200 ms) nor water (300 ms) is due. */
    CHECK(realmrun_map_scroll_tick(&ms, 100, &res) == 0);
    CHECK(res.changed == 0);
    CHECK(res.water_steps == 0u && res.sprite_steps == 0u);

    /* At 200 ms sprite advances (x2), water does not. */
    CHECK(realmrun_map_scroll_tick(&ms, 200, &res) == 1);
    CHECK(res.sprite_steps == 1u && res.sprite_phase == 1u);
    CHECK(res.water_steps == 0u && res.water_phase == 0u);
    CHECK(realmrun_map_scroll_timer_armed(&ms, &due) == 1 && due == 300u);

    /* At 300 ms water advances (x3), sprite does not. */
    CHECK(realmrun_map_scroll_tick(&ms, 300, &res) == 1);
    CHECK(res.water_steps == 1u && res.water_phase == 1u);
    CHECK(res.sprite_steps == 0u && res.sprite_phase == 1u);

    /* Single arrow-key tap within a 300 ms window (at t = 320 ms) must NOT
     * reset, pause, or shift the surrounding 300 ms water ticks (next water
     * tick must still land at 600 ms). */
    realmrun_map_scroll_set_animations_visible(&ms, 1, 0, 300);
    CHECK(realmrun_map_scroll_timer_armed(&ms, &due) == 1 && due == 600u);

    realmrun_map_scroll_key_tap(&ms, REALMRUN_SCROLL_DIR_RIGHT, 320);
    /* Next 100 ms redraw slot for the tap is 400 ms. */
    CHECK(realmrun_map_scroll_timer_armed(&ms, &due) == 1 && due == 400u);

    CHECK(realmrun_map_scroll_tick(&ms, 400, &res) == 1);
    CHECK(res.scrolled == 1 && res.dx_px == 48);
    CHECK(res.water_steps == 0u && res.water_phase == 1u);
    /* After the tap's 400 ms redraw completes, the next armed tick is the
     * unshifted 600 ms water tick. */
    CHECK(realmrun_map_scroll_timer_armed(&ms, &due) == 1 && due == 600u);

    /* Complete the 4-phase (1.2 s) water cycle at 600, 900, 1200 ms. */
    CHECK(realmrun_map_scroll_tick(&ms, 600, &res) == 1);
    CHECK(res.water_steps == 1u && res.water_phase == 2u);
    CHECK(realmrun_map_scroll_tick(&ms, 900, &res) == 1);
    CHECK(res.water_steps == 1u && res.water_phase == 3u);
    CHECK(realmrun_map_scroll_tick(&ms, 1200, &res) == 1);
    CHECK(res.water_steps == 1u && res.water_phase == 0u); /* wrapped 4-phase cycle */

    /* While edge-scrolling continuously on the 100 ms grid (1300..1500 ms),
     * every 3rd 100 ms scroll step (1500 ms) simultaneously updates water. */
    realmrun_map_scroll_pointer_move(&ms, 639, 240, 1200);
    CHECK(realmrun_map_scroll_tick(&ms, 1300, &res) == 1);
    CHECK(res.scrolled == 1 && res.water_steps == 0u);
    CHECK(realmrun_map_scroll_tick(&ms, 1400, &res) == 1);
    CHECK(res.scrolled == 1 && res.water_steps == 0u);
    CHECK(realmrun_map_scroll_tick(&ms, 1500, &res) == 1);
    CHECK(res.scrolled == 1 && res.water_steps == 1u && res.water_phase == 1u);
    realmrun_map_scroll_pointer_leave(&ms, 1500);

    /* Top-bar clock advances at 60 000 ms. */
    realmrun_map_scroll_set_animations_visible(&ms, 0, 0, 1500);
    CHECK(realmrun_map_scroll_timer_armed(&ms, &due) == 1 && due == 60000u);
    CHECK(realmrun_map_scroll_tick(&ms, 60000, &res) == 1);
    CHECK(res.clock_steps == 1u && ms.clock_minutes == 1u);
}

/* ------------------------------------------------------------------ */
/* item2: arrow keys (tap, repeat, coalescing, map-bound clamping)    */
/* ------------------------------------------------------------------ */
static void test_arrow_key_tap_repeat_and_coalescing(void)
{
    realmrun_redraw rd;
    realmrun_redraw_init(&rd, NULL);

    realmrun_map_scroll_config cfg;
    realmrun_map_scroll_config_defaults(&cfg);
    cfg.redraw = &rd;

    realmrun_map_scroll ms;
    realmrun_map_scroll_init(&ms, &cfg, 0);

    /* 1. Single tap scrolls 1 tile (48 px) on the next 100 ms redraw and
     *    produces 0 extra steps afterward. */
    realmrun_map_scroll_key_tap(&ms, REALMRUN_SCROLL_DIR_RIGHT, 15);
    CHECK(ms.scroll_x == 0); /* coalesced until the 100 ms redraw */

    realmrun_map_scroll_tick_result res;
    /* Calling tick before the 100 ms slot (at 50 ms) must not fire early. */
    CHECK(realmrun_map_scroll_tick(&ms, 50, &res) == 0);
    CHECK(ms.scroll_x == 0);

    /* At 100 ms the tap fires: +48 px, timer disarms (0 extra steps). */
    CHECK(realmrun_map_scroll_tick(&ms, 100, &res) == 1);
    CHECK(res.scrolled == 1 && res.dx_px == 48 && res.dy_px == 0);
    CHECK(ms.scroll_x == 48 && ms.scroll_y == 0);
    CHECK(realmrun_map_scroll_timer_armed(&ms, NULL) == 0);

    /* Subsequent 100 ms ticks after release do 0 extra steps. */
    CHECK(realmrun_map_scroll_tick(&ms, 200, &res) == 0);
    CHECK(res.scrolled == 0 && ms.scroll_x == 48);

    /* 2. Key-repeat coalescing (FORMATS 25 Hz / 40 ms repeat rate example):
     *    3 events in slot [200..300) -> 3 tiles = 144 px on the 300 ms redraw;
     *    2 events in slot [300..400) -> 2 tiles = 96 px on the 400 ms redraw. */
    realmrun_map_scroll_key_repeat(&ms, REALMRUN_SCROLL_DIR_RIGHT, 210);
    realmrun_map_scroll_key_repeat(&ms, REALMRUN_SCROLL_DIR_RIGHT, 250);
    realmrun_map_scroll_key_repeat(&ms, REALMRUN_SCROLL_DIR_RIGHT, 290);
    CHECK(realmrun_map_scroll_tick(&ms, 300, &res) == 1);
    CHECK(res.dx_px == 3 * 48 && res.dx_px == 144);
    CHECK(ms.scroll_x == 48 + 144);

    realmrun_map_scroll_key_repeat(&ms, REALMRUN_SCROLL_DIR_RIGHT, 330);
    realmrun_map_scroll_key_repeat(&ms, REALMRUN_SCROLL_DIR_RIGHT, 370);
    CHECK(realmrun_map_scroll_tick(&ms, 400, &res) == 1);
    CHECK(res.dx_px == 2 * 48 && res.dx_px == 96);
    CHECK(ms.scroll_x == 48 + 144 + 96);

    /* 3. No acceleration over hold duration: 20单个 repeats one per 100 ms
     *    slot each move by exactly 48 px (1 tile). */
    for (unsigned i = 1; i <= 20; i++) {
        uint32_t t_ev = 400u + (i - 1u) * 100u + 10u;
        uint32_t t_tk = 400u + i * 100u;
        realmrun_map_scroll_key_repeat(&ms, REALMRUN_SCROLL_DIR_DOWN, t_ev);
        CHECK(realmrun_map_scroll_tick(&ms, t_tk, &res) == 1);
        CHECK(res.dy_px == 48);
    }
    CHECK(ms.scroll_y == 20 * 48);

    /* 4. Minimap viewport box helper: round(tiles * 25 / 32), 8x7 px. */
    int mx = 0, my = 0, mw = 0, mh = 0;
    realmrun_map_scroll_minimap_box(&ms, &mx, &my, &mw, &mh);
    /* scroll_x = 288 px = 6 tiles -> round(6 * 25 / 32) = (150 + 16)/32 = 5
     * scroll_y = 960 px = 20 tiles -> round(20 * 25 / 32) = (500 + 16)/32 = 16 */
    CHECK(mx == 5 && my == 16 && mw == 8 && mh == 7);
}

static void test_map_bound_clamping(void)
{
    /* Map of 12x10 tiles = 576x480 px over the 456x356 tactical viewport:
     * max_scroll_x = 576 - 456 = 120 px, max_scroll_y = 480 - 356 = 124 px. */
    realmrun_map_scroll_config cfg;
    realmrun_map_scroll_config_defaults(&cfg);
    cfg.map_w_tiles = 12;
    cfg.map_h_tiles = 10;

    realmrun_map_scroll ms;
    realmrun_map_scroll_init(&ms, &cfg, 0);

    realmrun_map_scroll_tick_result res;

    /* Clamping at top-left (0, 0): tapping LEFT and UP at (0, 0) stays at 0
     * and does NOT mark a scroll change (D-016: redraw only on change). */
    realmrun_map_scroll_key_tap(&ms, REALMRUN_SCROLL_DIR_LEFT, 10);
    realmrun_map_scroll_key_tap(&ms, REALMRUN_SCROLL_DIR_UP, 10);
    CHECK(realmrun_map_scroll_tick(&ms, 100, &res) == 0);
    CHECK(res.scrolled == 0 && res.dx_px == 0 && res.dy_px == 0);
    CHECK(ms.scroll_x == 0 && ms.scroll_y == 0);

    /* Scroll right by 3 coalesced taps (144 px requested -> clamped to 120 px). */
    realmrun_map_scroll_key_tap(&ms, REALMRUN_SCROLL_DIR_RIGHT, 110);
    realmrun_map_scroll_key_tap(&ms, REALMRUN_SCROLL_DIR_RIGHT, 120);
    realmrun_map_scroll_key_tap(&ms, REALMRUN_SCROLL_DIR_RIGHT, 130);
    CHECK(realmrun_map_scroll_tick(&ms, 200, &res) == 1);
    CHECK(res.key_dx_px == 144 && res.dx_px == 120);
    CHECK(ms.scroll_x == 120);

    /* Scroll down by 3 coalesced taps (144 px requested -> clamped to 124 px). */
    realmrun_map_scroll_key_tap(&ms, REALMRUN_SCROLL_DIR_DOWN, 210);
    realmrun_map_scroll_key_tap(&ms, REALMRUN_SCROLL_DIR_DOWN, 220);
    realmrun_map_scroll_key_tap(&ms, REALMRUN_SCROLL_DIR_DOWN, 230);
    CHECK(realmrun_map_scroll_tick(&ms, 300, &res) == 1);
    CHECK(res.key_dy_px == 144 && res.dy_px == 124);
    CHECK(ms.scroll_y == 124);

    /* Map smaller than viewport (e.g. 200x200 px < 456x356 px) pins to (0, 0). */
    realmrun_map_scroll_set_bounds(&ms, 200, 200, 456, 356);
    CHECK(ms.scroll_x == 0 && ms.scroll_y == 0);

    /* Also verify clamping when wired to a realmrun_map_view + realmrun_map. */
    realmrun_map map;
    memset(&map, 0, sizeof(map));
    map.width = 20;
    map.height = 15;
    realmrun_map_view view;
    realmrun_map_view_init(&view, 456, 356, 48);

    realmrun_map_scroll_config vcfg;
    realmrun_map_scroll_config_defaults(&vcfg);
    vcfg.view = &view;
    vcfg.map  = &map;
    realmrun_map_scroll_init(&ms, &vcfg, 0);

    realmrun_map_scroll_set_pos(&ms, 99999, 99999);
    CHECK(ms.scroll_x == 20 * 48 - 456 && view.scroll_x == 20 * 48 - 456);
    CHECK(ms.scroll_y == 15 * 48 - 356 && view.scroll_y == 15 * 48 - 356);
}

/* ------------------------------------------------------------------ */
/* item3: edge bands, 15-step pixel ramp + 48 px cap, reset, focus    */
/* ------------------------------------------------------------------ */
static void test_edge_bands(void)
{
    realmrun_map_scroll_config cfg;
    realmrun_map_scroll_config_defaults(&cfg);

    int dx = 0, dy = 0;

    /* Left band: 0..1 px triggers (width 2 px); >= 2 px (incl. 2, 5 px) does not. */
    CHECK(realmrun_map_scroll_edge_test(&cfg, 0, 240, &dx, &dy) == REALMRUN_EDGE_LEFT && dx == -1 && dy == 0);
    CHECK(realmrun_map_scroll_edge_test(&cfg, 1, 240, &dx, &dy) == REALMRUN_EDGE_LEFT && dx == -1 && dy == 0);
    CHECK(realmrun_map_scroll_edge_test(&cfg, 2, 240, &dx, &dy) == REALMRUN_EDGE_NONE && dx == 0 && dy == 0);
    CHECK(realmrun_map_scroll_edge_test(&cfg, 5, 240, &dx, &dy) == REALMRUN_EDGE_NONE && dx == 0 && dy == 0);

    /* Top band: 0..1 px triggers (width 2 px); >= 2 px (incl. 2, 5 px) does not. */
    CHECK(realmrun_map_scroll_edge_test(&cfg, 320, 0, &dx, &dy) == REALMRUN_EDGE_TOP && dx == 0 && dy == -1);
    CHECK(realmrun_map_scroll_edge_test(&cfg, 320, 1, &dx, &dy) == REALMRUN_EDGE_TOP && dx == 0 && dy == -1);
    CHECK(realmrun_map_scroll_edge_test(&cfg, 320, 2, &dx, &dy) == REALMRUN_EDGE_NONE && dx == 0 && dy == 0);
    CHECK(realmrun_map_scroll_edge_test(&cfg, 320, 5, &dx, &dy) == REALMRUN_EDGE_NONE && dx == 0 && dy == 0);

    /* Right band: 0..7 px from outer edge (x in 632..639, incl. 1, 2, 5, 7 px
     * from edge) triggers; >= 8 px from edge (x <= 631) does not. */
    CHECK(realmrun_map_scroll_edge_test(&cfg, 639, 240, &dx, &dy) == REALMRUN_EDGE_RIGHT && dx == 1 && dy == 0);
    CHECK(realmrun_map_scroll_edge_test(&cfg, 638, 240, &dx, &dy) == REALMRUN_EDGE_RIGHT && dx == 1 && dy == 0);
    CHECK(realmrun_map_scroll_edge_test(&cfg, 637, 240, &dx, &dy) == REALMRUN_EDGE_RIGHT && dx == 1 && dy == 0);
    CHECK(realmrun_map_scroll_edge_test(&cfg, 634, 240, &dx, &dy) == REALMRUN_EDGE_RIGHT && dx == 1 && dy == 0);
    CHECK(realmrun_map_scroll_edge_test(&cfg, 632, 240, &dx, &dy) == REALMRUN_EDGE_RIGHT && dx == 1 && dy == 0);
    CHECK(realmrun_map_scroll_edge_test(&cfg, 631, 240, &dx, &dy) == REALMRUN_EDGE_NONE && dx == 0 && dy == 0);

    /* Bottom band: 0..7 px from outer edge (y in 472..479, incl. 1, 2, 5, 7 px
     * from edge) triggers; >= 8 px from edge (y <= 471) does not. */
    CHECK(realmrun_map_scroll_edge_test(&cfg, 320, 479, &dx, &dy) == REALMRUN_EDGE_BOTTOM && dx == 0 && dy == 1);
    CHECK(realmrun_map_scroll_edge_test(&cfg, 320, 478, &dx, &dy) == REALMRUN_EDGE_BOTTOM && dx == 0 && dy == 1);
    CHECK(realmrun_map_scroll_edge_test(&cfg, 320, 477, &dx, &dy) == REALMRUN_EDGE_BOTTOM && dx == 0 && dy == 1);
    CHECK(realmrun_map_scroll_edge_test(&cfg, 320, 474, &dx, &dy) == REALMRUN_EDGE_BOTTOM && dx == 0 && dy == 1);
    CHECK(realmrun_map_scroll_edge_test(&cfg, 320, 472, &dx, &dy) == REALMRUN_EDGE_BOTTOM && dx == 0 && dy == 1);
    CHECK(realmrun_map_scroll_edge_test(&cfg, 320, 471, &dx, &dy) == REALMRUN_EDGE_NONE && dx == 0 && dy == 0);

    /* Corners combine both bands. */
    CHECK(realmrun_map_scroll_edge_test(&cfg, 0, 0, &dx, &dy) ==
           (REALMRUN_EDGE_LEFT | REALMRUN_EDGE_TOP) && dx == -1 && dy == -1);
    CHECK(realmrun_map_scroll_edge_test(&cfg, 639, 479, &dx, &dy) ==
           (REALMRUN_EDGE_RIGHT | REALMRUN_EDGE_BOTTOM) && dx == 1 && dy == 1);

    /* Out-of-bounds coordinates never trigger. */
    CHECK(realmrun_map_scroll_edge_test(&cfg, -1, 240, &dx, &dy) == REALMRUN_EDGE_NONE);
    CHECK(realmrun_map_scroll_edge_test(&cfg, 640, 240, &dx, &dy) == REALMRUN_EDGE_NONE);
    CHECK(realmrun_map_scroll_edge_test(&cfg, 320, -1, &dx, &dy) == REALMRUN_EDGE_NONE);
    CHECK(realmrun_map_scroll_edge_test(&cfg, 320, 480, &dx, &dy) == REALMRUN_EDGE_NONE);
}

static void test_edge_ramp_reset_and_focus_gating(void)
{
    static const int expected_ramp[15] = {
        4, 7, 10, 13, 16, 19, 22, 25, 28, 31, 34, 37, 40, 43, 46
    };

    realmrun_map_scroll ms;
    realmrun_map_scroll_init(&ms, NULL, 0);

    CHECK(realmrun_map_scroll_ramp_px(&ms.cfg, 0) == 0);

    /* Enter right edge band at t = 0. */
    realmrun_map_scroll_pointer_move(&ms, 635, 240, 0);
    CHECK(ms.edge_band == REALMRUN_EDGE_RIGHT);
    CHECK(realmrun_map_scroll_timer_armed(&ms, NULL) == 1);

    realmrun_map_scroll_tick_result res;
    int cumulative = 0;
    for (unsigned k = 1; k <= 15; k++) {
        /* Moving within the same band does not reset the ramp. */
        if (k == 5)
            realmrun_map_scroll_pointer_move(&ms, 638, 250, (k - 1u) * 100u + 20u);

        CHECK(realmrun_map_scroll_tick(&ms, k * 100u, &res) == 1);
        CHECK(res.ramp_step == k);
        CHECK(res.dx_px == expected_ramp[k - 1]);
        cumulative += res.dx_px;
        CHECK(ms.scroll_x == cumulative);
    }
    CHECK(cumulative == REALMRUN_MAP_RAMP_SUM_15_PX && cumulative == 375);

    /* Steps k >= 16 cap at 48 px (1 tile) per 100 ms step. */
    for (unsigned k = 16; k <= 20; k++) {
        CHECK(realmrun_map_scroll_tick(&ms, k * 100u, &res) == 1);
        CHECK(res.ramp_step == k);
        CHECK(res.dx_px == 48);
        cumulative += 48;
        CHECK(ms.scroll_x == cumulative);
    }

    /* Leaving the edge band resets the ramp to k = 0 and disarms the timer. */
    realmrun_map_scroll_pointer_move(&ms, 320, 240, 2000);
    CHECK(ms.edge_band == REALMRUN_EDGE_NONE && ms.ramp_step == 0u);
    CHECK(realmrun_map_scroll_timer_armed(&ms, NULL) == 0);

    /* Re-entering the band starts the ramp back at k = 1 (4 px). */
    realmrun_map_scroll_pointer_move(&ms, 632, 240, 2000);
    CHECK(realmrun_map_scroll_tick(&ms, 2100, &res) == 1);
    CHECK(res.ramp_step == 1u && res.dx_px == 4);
    CHECK(realmrun_map_scroll_tick(&ms, 2200, &res) == 1);
    CHECK(res.ramp_step == 2u && res.dx_px == 7);

    /* Unfocusing the window disables edge scrolling, resets ramp_step to 0,
     * and disarms the timer. */
    realmrun_map_scroll_set_focused(&ms, 0, 2200);
    CHECK(ms.edge_band == REALMRUN_EDGE_NONE && ms.ramp_step == 0u);
    CHECK(realmrun_map_scroll_timer_armed(&ms, NULL) == 0);
    /* Pointer moves while unfocused do not trigger edge scrolling. */
    realmrun_map_scroll_pointer_move(&ms, 639, 240, 2250);
    CHECK(ms.edge_band == REALMRUN_EDGE_NONE);
    CHECK(realmrun_map_scroll_timer_armed(&ms, NULL) == 0);
    CHECK(realmrun_map_scroll_tick(&ms, 2300, &res) == 0);

    /* Regaining focus and moving into the band starts fresh at k = 1 (4 px). */
    realmrun_map_scroll_set_focused(&ms, 1, 2300);
    realmrun_map_scroll_pointer_move(&ms, 639, 240, 2300);
    CHECK(realmrun_map_scroll_tick(&ms, 2400, &res) == 1);
    CHECK(res.ramp_step == 1u && res.dx_px == 4);

    /* Hiding/minimising the window also disables edge scrolling and resets the ramp. */
    realmrun_map_scroll_set_hidden(&ms, 1, 2400);
    CHECK(ms.edge_band == REALMRUN_EDGE_NONE && ms.ramp_step == 0u);
    CHECK(realmrun_map_scroll_timer_armed(&ms, NULL) == 0);
    CHECK(realmrun_map_scroll_wait_timeout_ms(&ms, 2400) == -1);
}

/* ------------------------------------------------------------------ */
/* item4: idle test with 0 wakeups when not scrolling / no anim due   */
/* ------------------------------------------------------------------ */
static void test_idle_zero_wakeups(void)
{
    realmrun_redraw rd;
    realmrun_redraw_init(&rd, NULL);

    realmrun_map_scroll_config cfg;
    realmrun_map_scroll_config_defaults(&cfg);
    cfg.redraw = &rd;

    realmrun_map_scroll ms;
    realmrun_map_scroll_init(&ms, &cfg, 0);

    /* 1. Completely idle from boot: timer is disarmed, wait_timeout_ms == -1,
     *    and over a 10-second idle interval there are 0 wakeups and 0 presents. */
    CHECK(realmrun_map_scroll_timer_armed(&ms, NULL) == 0);
    CHECK(realmrun_map_scroll_wait_timeout_ms(&ms, 0) == -1);
    CHECK(realmrun_redraw_wait_timeout_ms(&rd, 0) == -1);

    uint32_t now = 0;
    while (now < 10000u) {
        int32_t to = realmrun_redraw_wait_timeout_ms(&rd, now);
        if (to < 0) {
            /* Event loop blocks indefinitely in SDL_WaitEvent -> 0 wakeups! */
            now = 10000u;
            break;
        }
        now += (uint32_t)to;
        realmrun_redraw_wake(&rd);
        realmrun_map_scroll_tick(&ms, now, NULL);
    }

    realmrun_redraw_stats st;
    realmrun_redraw_get_stats(&rd, &st);
    CHECK(st.wakes == 0u);
    CHECK(st.presents == 0u);

    /* 2. Single arrow-key tap at t = 10 000 ms wakes once for the input event
     *    and once for the 100 ms coalesced redraw at t = 10 100 ms, then
     *    immediately disarms the timer so the next 10 seconds produce 0
     *    additional wakeups. */
    realmrun_redraw_wake(&rd); /* input event arrival */
    realmrun_map_scroll_key_tap(&ms, REALMRUN_SCROLL_DIR_RIGHT, 10000u);
    CHECK(realmrun_redraw_wait_timeout_ms(&rd, 10000u) == 100);

    now = 10100u;
    realmrun_redraw_wake(&rd); /* 100 ms timer fire */
    CHECK(realmrun_map_scroll_tick(&ms, now, NULL) == 1);
    CHECK(realmrun_redraw_should_present(&rd) == 1);
    realmrun_redraw_region reg;
    realmrun_redraw_take_region(&rd, &reg);

    /* Timer must now be disarmed again: 0 wakeups across 10 100 .. 20 000 ms. */
    CHECK(realmrun_map_scroll_timer_armed(&ms, NULL) == 0);
    CHECK(realmrun_redraw_wait_timeout_ms(&rd, now) == -1);

    uint64_t wakes_after_tap = rd.stats.wakes;
    while (now < 20100u) {
        int32_t to = realmrun_redraw_wait_timeout_ms(&rd, now);
        if (to < 0) {
            now = 20100u;
            break;
        }
        now += (uint32_t)to;
        realmrun_redraw_wake(&rd);
        realmrun_map_scroll_tick(&ms, now, NULL);
    }
    CHECK(rd.stats.wakes == wakes_after_tap);

    /* 3. When only water (300 ms) is visible and not scrolling, the timer wakes
     *    ONLY on the 300 ms ticks (4 times in 1200 ms from 20 100 .. 21 300 ms),
     *    with 0 wakeups on the intermediate 100 ms / 200 ms slots. */
    realmrun_map_scroll_set_animations_visible(&ms, 1, 0, 20100u);
    uint64_t wakes_before_water = rd.stats.wakes;
    while (now < 21300u) {
        int32_t to = realmrun_redraw_wait_timeout_ms(&rd, now);
        CHECK(to == 300);
        now += (uint32_t)to;
        realmrun_redraw_wake(&rd);
        CHECK(realmrun_map_scroll_tick(&ms, now, NULL) == 1);
        CHECK(realmrun_redraw_should_present(&rd) == 1);
        realmrun_redraw_take_region(&rd, &reg);
    }
    CHECK(rd.stats.wakes - wakes_before_water == 4u);
}

static void test_custom_param_overrides(void)
{
    /* Verify that every (?) parameter in realmrun_map_scroll_config can be
     * overridden while defaulting to FORMATS when 0. */
    realmrun_map_scroll_config cfg;
    realmrun_map_scroll_config_defaults(&cfg);
    cfg.base_timer_ms = 50u;
    cfg.sprite_mult = 3u;
    cfg.water_mult = 4u;
    cfg.edge_left_px = 4;
    cfg.edge_right_px = 6;
    cfg.ramp_init_px = 2;
    cfg.ramp_step_px = 5;
    cfg.ramp_max_px = 20;
    cfg.have_policy_flags = 1;
    cfg.shared_base_timer = 0;
    cfg.sprite_anim_during_scroll = 0;
    cfg.key_repeat_event_driven = 0;

    realmrun_map_scroll ms;
    realmrun_map_scroll_init(&ms, &cfg, 0);

    int dx = 0, dy = 0;
    CHECK(realmrun_map_scroll_edge_test(&ms.cfg, 3, 240, &dx, &dy) == REALMRUN_EDGE_LEFT);
    CHECK(realmrun_map_scroll_edge_test(&ms.cfg, 4, 240, &dx, &dy) == REALMRUN_EDGE_NONE);
    CHECK(realmrun_map_scroll_edge_test(&ms.cfg, 634, 240, &dx, &dy) == REALMRUN_EDGE_RIGHT);
    CHECK(realmrun_map_scroll_edge_test(&ms.cfg, 633, 240, &dx, &dy) == REALMRUN_EDGE_NONE);

    CHECK(realmrun_map_scroll_ramp_px(&ms.cfg, 1) == 2);
    CHECK(realmrun_map_scroll_ramp_px(&ms.cfg, 2) == 7);
    CHECK(realmrun_map_scroll_ramp_px(&ms.cfg, 5) == 20); /* capped at 20 */

    /* With key_repeat_event_driven == 0, key_repeat is ignored while key_tap works. */
    realmrun_map_scroll_key_repeat(&ms, REALMRUN_SCROLL_DIR_RIGHT, 10);
    CHECK(realmrun_map_scroll_timer_armed(&ms, NULL) == 0);
    realmrun_map_scroll_key_tap(&ms, REALMRUN_SCROLL_DIR_RIGHT, 10);
    uint32_t due = 0;
    CHECK(realmrun_map_scroll_timer_armed(&ms, &due) == 1);
    /* With shared_base_timer == 0, scroll timer anchors at tap time (10 + 50 = 60 ms). */
    CHECK(due == 60u);
}

static void test_wraparound_and_out_of_order_now(void)
{
    realmrun_redraw rd;
    realmrun_redraw_init(&rd, NULL);

    realmrun_map_scroll_config cfg;
    realmrun_map_scroll_config_defaults(&cfg);
    cfg.redraw = &rd;

    /* 1. Start 500 ms before UINT32_MAX and step across 2^32 wraparound. */
    uint32_t start = 0xFFFFFFFFu - 499u; /* start + 500u == 0u */
    realmrun_map_scroll ms;
    realmrun_map_scroll_init(&ms, &cfg, start);
    realmrun_map_scroll_set_animations_visible(&ms, 1, 1, start);

    realmrun_map_scroll_key_tap(&ms, REALMRUN_SCROLL_DIR_RIGHT, start + 20u);
    CHECK(realmrun_map_scroll_wait_timeout_ms(&ms, start + 20u) == 80);
    CHECK(realmrun_redraw_wait_timeout_ms(&rd, start + 20u) == 80);

    realmrun_map_scroll_tick_result res;
    for (unsigned i = 1; i <= 12; i++) {
        uint32_t t = start + i * 100u; /* crosses 0 at i == 5 */
        if (i > 1u)
            realmrun_map_scroll_key_tap(&ms, REALMRUN_SCROLL_DIR_RIGHT, t - 50u);
        CHECK(realmrun_map_scroll_tick(&ms, t, &res) == 1);
        CHECK(res.scrolled == 1 && res.dx_px == 48);
        /* Next timer deadline must always be strictly in the future (never 0 ms loop). */
        CHECK(realmrun_map_scroll_wait_timeout_ms(&ms, t) > 0);
        CHECK(realmrun_redraw_wait_timeout_ms(&rd, t) > 0);
    }
    CHECK(ms.scroll_x == 12 * 48);
    CHECK(ms.water_phase == 0u); /* 1200 ms = 4 water steps => wrapped back to 0 */

    /* 2. Advance elapsed time past 2^32 ms (> 49.7 days) and verify slot math
     *    never wraps target_slot back to 0 or wedges in a 0 ms busy-loop. */
    uint32_t now = start + 1200u;
    for (int chunk = 0; chunk < 5; chunk++) {
        now += 1000000000u; /* 5 * 10^9 ms > 2^32 ms */
        realmrun_map_scroll_tick(&ms, now, &res);
        CHECK(realmrun_map_scroll_wait_timeout_ms(&ms, now) > 0);
        CHECK(realmrun_redraw_wait_timeout_ms(&rd, now) > 0);
    }
    long x_before = ms.scroll_x;
    realmrun_map_scroll_key_tap(&ms, REALMRUN_SCROLL_DIR_RIGHT, now + 10u);
    int32_t to = realmrun_map_scroll_wait_timeout_ms(&ms, now + 10u);
    CHECK(to > 0 && to <= 100);
    now = now + 10u + (uint32_t)to;
    CHECK(realmrun_map_scroll_tick(&ms, now, &res) == 1);
    CHECK(res.scrolled == 1 && ms.scroll_x == x_before + 48);
    CHECK(realmrun_map_scroll_wait_timeout_ms(&ms, now) > 0);

    /* 3. Out-of-order now_ms slightly behind origin_ms / last_now_ms must not
     *    underflow elapsed_ms or wedge the timer at 0 ms. */
    realmrun_map_scroll_init(&ms, &cfg, 1000u);
    realmrun_map_scroll_key_tap(&ms, REALMRUN_SCROLL_DIR_RIGHT, 950u);
    CHECK(ms.last_slot == 0u && ms.last_scroll_slot == 0u);
    CHECK(realmrun_map_scroll_wait_timeout_ms(&ms, 950u) == 150);
    CHECK(realmrun_map_scroll_tick(&ms, 950u, &res) == 0);
    CHECK(ms.scroll_x == 0);
    CHECK(realmrun_map_scroll_wait_timeout_ms(&ms, 950u) == 150);
    CHECK(realmrun_map_scroll_tick(&ms, 1100u, &res) == 1);
    CHECK(res.scrolled == 1 && ms.scroll_x == 48);
    CHECK(realmrun_map_scroll_timer_armed(&ms, NULL) == 0);
}

static void test_anim_and_scroll_slot_separation(void)
{
    realmrun_redraw rd;
    realmrun_redraw_init(&rd, NULL);

    realmrun_map_scroll_config cfg;
    realmrun_map_scroll_config_defaults(&cfg);
    cfg.redraw = &rd;

    realmrun_map_scroll ms;
    realmrun_map_scroll_init(&ms, &cfg, 0);
    realmrun_map_scroll_set_animations_visible(&ms, 1, 0, 0); /* water every 300 ms */

    /* Water tick is due at 300 ms (slot 3). An arrow-key tap arrives at 310 ms
     * before tick() has processed the 300 ms water slot. The tap must NOT fire
     * immediately at 310 ms; it must wait for the next 100 ms slot (400 ms). */
    realmrun_map_scroll_key_tap(&ms, REALMRUN_SCROLL_DIR_RIGHT, 310);

    realmrun_map_scroll_tick_result res;
    CHECK(realmrun_map_scroll_tick(&ms, 310, &res) == 1);
    CHECK(res.water_steps == 1u && res.water_phase == 1u);
    CHECK(res.scrolled == 0 && ms.scroll_x == 0);
    /* Timer is now armed for the pending key tap at 400 ms (90 ms in the future). */
    uint32_t due = 0;
    CHECK(realmrun_map_scroll_timer_armed(&ms, &due) == 1 && due == 400u);
    CHECK(realmrun_map_scroll_wait_timeout_ms(&ms, 310) == 90);

    /* At 400 ms the key tap fires and timer re-arms for the 600 ms water tick. */
    CHECK(realmrun_map_scroll_tick(&ms, 400, &res) == 1);
    CHECK(res.scrolled == 1 && res.dx_px == 48 && ms.scroll_x == 48);
    CHECK(res.water_steps == 0u);
    CHECK(realmrun_map_scroll_timer_armed(&ms, &due) == 1 && due == 600u);

    /* Similarly, entering an edge band at t = 910 ms when the 600 ms and 900 ms
     * water ticks have not been ticked yet must not jump edge-ramp steps at 910 ms. */
    realmrun_map_scroll_pointer_move(&ms, 639, 240, 910);
    CHECK(realmrun_map_scroll_tick(&ms, 910, &res) == 1);
    CHECK(res.water_steps == 2u);
    CHECK(res.scrolled == 0 && ms.ramp_step == 0u && ms.scroll_x == 48);
    CHECK(realmrun_map_scroll_timer_armed(&ms, &due) == 1 && due == 1000u);
    CHECK(realmrun_map_scroll_wait_timeout_ms(&ms, 910) == 90);

    CHECK(realmrun_map_scroll_tick(&ms, 1000, &res) == 1);
    CHECK(res.scrolled == 1 && res.ramp_step == 1u && res.dx_px == 4);
    realmrun_map_scroll_pointer_leave(&ms, 1000);

    /* Enabling animations while scrolling is already active (with
     * shared_base_timer == 0) must catch up last_slot so the newly enabled
     * animation is armed in the future, never in the past. */
    cfg.have_policy_flags = 1;
    cfg.shared_base_timer = 0;
    realmrun_map_scroll_init(&ms, &cfg, 0);
    realmrun_map_scroll_key_tap(&ms, REALMRUN_SCROLL_DIR_RIGHT, 550);
    realmrun_map_scroll_set_animations_visible(&ms, 1, 1, 550);
    CHECK(ms.last_slot == 5u);
    CHECK(realmrun_map_scroll_wait_timeout_ms(&ms, 550) > 0);
}

static void test_hidden_pause_and_restore(void)
{
    realmrun_redraw rd;
    realmrun_redraw_init(&rd, NULL);

    realmrun_map_scroll_config cfg;
    realmrun_map_scroll_config_defaults(&cfg);
    cfg.redraw = &rd;

    realmrun_map_scroll ms;
    realmrun_map_scroll_init(&ms, &cfg, 0);
    realmrun_map_scroll_set_animations_visible(&ms, 1, 1, 0);
    realmrun_map_scroll_set_clock_visible(&ms, 1, 0);

    realmrun_map_scroll_tick_result res;
    CHECK(realmrun_map_scroll_tick(&ms, 600, &res) == 1);
    unsigned water_before = ms.water_phase;
    unsigned sprite_before = ms.sprite_phase;
    uint64_t clock_before = ms.clock_minutes;

    /* Queue a key tap and enter an edge band just before hiding at t = 650 ms. */
    realmrun_map_scroll_key_tap(&ms, REALMRUN_SCROLL_DIR_RIGHT, 620);
    realmrun_map_scroll_pointer_move(&ms, 639, 240, 620);
    realmrun_map_scroll_set_hidden(&ms, 1, 650);

    CHECK(ms.pending_key_tiles_x == 0 && ms.pending_key_tiles_y == 0);
    CHECK(ms.edge_band == REALMRUN_EDGE_NONE && ms.ramp_step == 0u);
    CHECK(realmrun_map_scroll_timer_armed(&ms, NULL) == 0);
    CHECK(realmrun_map_scroll_wait_timeout_ms(&ms, 650) == -1);

    /* Restore after a long hidden interval (at t = 70 050 ms):
     * must not arm a 0 ms wakeup in the past or burst-advance animations/clock. */
    realmrun_map_scroll_set_hidden(&ms, 0, 70050);
    CHECK(realmrun_map_scroll_wait_timeout_ms(&ms, 70050) > 0);
    CHECK(realmrun_redraw_wait_timeout_ms(&rd, 70050) > 0);

    CHECK(realmrun_map_scroll_tick(&ms, 70050, &res) == 0);
    CHECK(res.changed == 0 && res.scrolled == 0);
    CHECK(res.water_steps == 0u && res.sprite_steps == 0u && res.clock_steps == 0u);
    CHECK(ms.scroll_x == 0 && ms.scroll_y == 0);
    CHECK(ms.water_phase == water_before);
    CHECK(ms.sprite_phase == sprite_before);
    CHECK(ms.clock_minutes == clock_before);
}

static void test_due_slot_before_new_input(void)
{
    realmrun_map_scroll ms;
    realmrun_map_scroll_init(&ms, NULL, 0);

    /* 1. Tap 1 in slot [0..100) at t = 50 ms; Tap 2 arrives in slot [100..200)
     *    at t = 102 ms when slot 1 (100 ms) is already due. Ticking the due
     *    slot before applying Tap 2 fires Tap 1 at 102 ms and schedules Tap 2
     *    for 200 ms. */
    realmrun_map_scroll_key_tap(&ms, REALMRUN_SCROLL_DIR_RIGHT, 50);
    CHECK(realmrun_map_scroll_wait_timeout_ms(&ms, 102) == 0);

    realmrun_map_scroll_tick_result res;
    if (realmrun_map_scroll_wait_timeout_ms(&ms, 102) == 0)
        CHECK(realmrun_map_scroll_tick(&ms, 102, &res) == 1);
    CHECK(res.dx_px == 48 && ms.scroll_x == 48);

    realmrun_map_scroll_key_tap(&ms, REALMRUN_SCROLL_DIR_RIGHT, 102);
    CHECK(realmrun_map_scroll_wait_timeout_ms(&ms, 102) == 98);
    CHECK(realmrun_map_scroll_tick(&ms, 102, &res) == 0);
    CHECK(ms.scroll_x == 48);

    CHECK(realmrun_map_scroll_tick(&ms, 200, &res) == 1);
    CHECK(res.dx_px == 48 && ms.scroll_x == 96);
    CHECK(realmrun_map_scroll_timer_armed(&ms, NULL) == 0);

    /* 2. Edge-scroll step due at 200 ms -> 300 ms when pointer leaves at 302 ms. */
    realmrun_map_scroll_pointer_move(&ms, 639, 240, 200);
    CHECK(realmrun_map_scroll_wait_timeout_ms(&ms, 302) == 0);
    if (realmrun_map_scroll_wait_timeout_ms(&ms, 302) == 0)
        CHECK(realmrun_map_scroll_tick(&ms, 302, &res) == 1);
    CHECK(res.ramp_step == 1u && res.dx_px == 4 && ms.scroll_x == 100);

    realmrun_map_scroll_pointer_leave(&ms, 302);
    CHECK(ms.edge_band == REALMRUN_EDGE_NONE && ms.ramp_step == 0u);
    CHECK(realmrun_map_scroll_timer_armed(&ms, NULL) == 0);
}

static void test_set_bounds_view_and_unconstrain(void)
{
    /* 1. Initialising with map_w_tiles/map_h_tiles then calling set_bounds with
     *    map_w_px <= 0, map_h_px <= 0 (and cfg.map == NULL) must clear tile
     *    bounds and unconstrain upper scroll bounds. */
    realmrun_map_scroll_config cfg;
    realmrun_map_scroll_config_defaults(&cfg);
    cfg.map_w_tiles = 12;
    cfg.map_h_tiles = 10;

    realmrun_map_scroll ms;
    realmrun_map_scroll_init(&ms, &cfg, 0);
    CHECK(ms.has_upper_bounds == 1);

    realmrun_map_scroll_set_bounds(&ms, 0, 0, 456, 356);
    CHECK(ms.cfg.map_w_tiles == 0 && ms.cfg.map_h_tiles == 0);
    CHECK(ms.has_upper_bounds == 0);

    realmrun_map_scroll_set_pos(&ms, 5000, 4000);
    CHECK(ms.scroll_x == 5000 && ms.scroll_y == 4000);
    realmrun_map_scroll_set_pos(&ms, -100, -50);
    CHECK(ms.scroll_x == 0 && ms.scroll_y == 0);

    /* 2. Calling set_bounds when cfg.view != NULL must also update view->view_w
     *    and view->view_h so clamping reflects the new viewport size. */
    realmrun_map map;
    memset(&map, 0, sizeof(map));
    map.width = 20;  /* 20 * 48 = 960 px */
    map.height = 15; /* 15 * 48 = 720 px */

    realmrun_map_view view;
    realmrun_map_view_init(&view, 456, 356, 48);

    realmrun_map_scroll_config vcfg;
    realmrun_map_scroll_config_defaults(&vcfg);
    vcfg.view = &view;
    vcfg.map  = &map;
    realmrun_map_scroll_init(&ms, &vcfg, 0);

    realmrun_map_scroll_set_bounds(&ms, 960, 720, 640, 480);
    CHECK(view.view_w == 640 && view.view_h == 480);
    CHECK(ms.cfg.view_w_px == 640 && ms.cfg.view_h_px == 480);

    realmrun_map_scroll_set_pos(&ms, 99999, 99999);
    CHECK(ms.scroll_x == 960 - 640 && view.scroll_x == 320);
    CHECK(ms.scroll_y == 720 - 480 && view.scroll_y == 240);
}

static void test_scroll_cancel_on_block_or_turn_end(void)
{
    realmrun_map map;
    memset(&map, 0, sizeof(map));
    map.width = 40;
    map.height = 40;

    realmrun_map_view view;
    realmrun_map_view_init(&view, 640, 480, 48);

    realmrun_redraw rd;
    realmrun_redraw_init(&rd, NULL);

    realmrun_map_scroll_config cfg;
    realmrun_map_scroll_config_defaults(&cfg);
    cfg.redraw = &rd;
    cfg.view = &view;
    cfg.map  = &map;

    realmrun_map_scroll ms;
    realmrun_map_scroll_init(&ms, &cfg, 0);

    /* Safe no-op on NULL. */
    realmrun_map_scroll_cancel(NULL, 0);

    /* Move pointer into right edge band at t = 100 ms and press RIGHT/DOWN at
     * t = 120 ms (arming the 100 ms scroll timer for 200 ms). */
    realmrun_map_scroll_pointer_move(&ms, 639, 240, 100);
    realmrun_map_scroll_key_tap(&ms, REALMRUN_SCROLL_DIR_RIGHT, 120);
    realmrun_map_scroll_key_tap(&ms, REALMRUN_SCROLL_DIR_DOWN, 125);
    CHECK(ms.edge_band == REALMRUN_EDGE_RIGHT);
    CHECK(ms.pending_key_tiles_x == 1 && ms.pending_key_tiles_y == 1);
    CHECK(realmrun_map_scroll_timer_armed(&ms, NULL) == 1);

    /* Simulate end-turn centering `view` on the next human side's capital and
     * raising the hotseat hand-over banner (or opening a modal) at t = 140 ms. */
    view.scroll_x = 240;
    view.scroll_y = 192;
    realmrun_map_scroll_cancel(&ms, 140);

    CHECK(ms.pending_key_tiles_x == 0 && ms.pending_key_tiles_y == 0);
    CHECK(ms.edge_band == REALMRUN_EDGE_NONE);
    CHECK(ms.edge_dx == 0 && ms.edge_dy == 0 && ms.ramp_step == 0u);
    CHECK(ms.scroll_x == 240 && ms.scroll_y == 192);
    CHECK(realmrun_map_scroll_timer_armed(&ms, NULL) == 0);
    CHECK(realmrun_map_scroll_wait_timeout_ms(&ms, 140) == -1);
    CHECK(realmrun_redraw_wait_timeout_ms(&rd, 140) == -1);

    /* Subsequent 100 ms ticks while blocked must never move the viewport off
     * the new side's capital. */
    realmrun_map_scroll_tick_result res;
    CHECK(realmrun_map_scroll_tick(&ms, 200, &res) == 0);
    CHECK(res.scrolled == 0 && res.dx_px == 0 && res.dy_px == 0);
    CHECK(view.scroll_x == 240 && view.scroll_y == 192);
    CHECK(realmrun_map_scroll_tick(&ms, 300, &res) == 0);
    CHECK(view.scroll_x == 240 && view.scroll_y == 192);
}

static void test_independent_water_and_sprite_baselines(void)
{
    realmrun_map_scroll ms;
    realmrun_map_scroll_tick_result res;

    /* 1. Water visible at t = 0 (due at 300 ms), sprite hidden. At t = 450 ms
     *    (slot 4, before tick processes the 300 ms water slot), switch to
     *    water hidden, sprite visible: must NOT arm sprite deadline in the
     *    past (400 ms) or step sprite at 450 ms. */
    realmrun_map_scroll_init(&ms, NULL, 0);
    realmrun_map_scroll_set_animations_visible(&ms, 1, 0, 0);
    realmrun_map_scroll_set_animations_visible(&ms, 0, 1, 450);
    CHECK(realmrun_map_scroll_wait_timeout_ms(&ms, 450) == 150);
    CHECK(realmrun_map_scroll_tick(&ms, 450, &res) == 0);
    CHECK(res.water_steps == 0u && res.sprite_steps == 0u);
    CHECK(realmrun_map_scroll_tick(&ms, 600, &res) == 1);
    CHECK(res.sprite_steps == 1u && res.water_steps == 0u);

    /* 2. Same setup, but at t = 450 ms enable sprite alongside water
     *    (water = 1, sprite = 1) and tick at 450 ms: water steps once for its
     *    due 300 ms slot, while newly-enabled sprite does NOT step at 450 ms. */
    realmrun_map_scroll_init(&ms, NULL, 0);
    realmrun_map_scroll_set_animations_visible(&ms, 1, 0, 0);
    realmrun_map_scroll_set_animations_visible(&ms, 1, 1, 450);
    CHECK(realmrun_map_scroll_tick(&ms, 450, &res) == 1);
    CHECK(res.water_steps == 1u && res.sprite_steps == 0u);
    CHECK(realmrun_map_scroll_wait_timeout_ms(&ms, 450) == 150);

    /* 3. Symmetric case: sprite visible at t = 0 (due at 200 ms), water hidden.
     *    At t = 350 ms (slot 3), switch to water visible, sprite hidden (or both
     *    visible): newly-enabled water must not arm at 300 ms in the past or
     *    step at 350 ms. */
    realmrun_map_scroll_init(&ms, NULL, 0);
    realmrun_map_scroll_set_animations_visible(&ms, 0, 1, 0);
    realmrun_map_scroll_set_animations_visible(&ms, 1, 0, 350);
    CHECK(realmrun_map_scroll_wait_timeout_ms(&ms, 350) == 250);
    CHECK(realmrun_map_scroll_tick(&ms, 350, &res) == 0);
    CHECK(res.water_steps == 0u && res.sprite_steps == 0u);

    realmrun_map_scroll_init(&ms, NULL, 0);
    realmrun_map_scroll_set_animations_visible(&ms, 0, 1, 0);
    realmrun_map_scroll_set_animations_visible(&ms, 1, 1, 350);
    CHECK(realmrun_map_scroll_tick(&ms, 350, &res) == 1);
    CHECK(res.sprite_steps == 1u && res.water_steps == 0u);
    CHECK(realmrun_map_scroll_wait_timeout_ms(&ms, 350) == 50);

    /* 4. With sprite_anim_during_scroll == 0 and shared_base_timer == 0,
     *    stopping scroll at t = 210 ms after slot 2 (200 ms) passed while
     *    scrolling must catch up the sprite slot baseline to slot 2 and arm
     *    the next sprite tick at 400 ms (never 200 ms in the past). */
    realmrun_map_scroll_config cfg;
    realmrun_map_scroll_config_defaults(&cfg);
    cfg.have_policy_flags = 1;
    cfg.shared_base_timer = 0;
    cfg.sprite_anim_during_scroll = 0;

    realmrun_map_scroll_init(&ms, &cfg, 0);
    realmrun_map_scroll_set_animations_visible(&ms, 0, 1, 0);
    realmrun_map_scroll_pointer_move(&ms, 639, 240, 50);
    CHECK(realmrun_map_scroll_tick(&ms, 150, &res) == 1);
    CHECK(res.scrolled == 1 && res.sprite_steps == 0u);
    realmrun_map_scroll_pointer_leave(&ms, 210);
    CHECK(realmrun_map_scroll_wait_timeout_ms(&ms, 210) == 190);
    CHECK(realmrun_map_scroll_tick(&ms, 210, &res) == 0);
    CHECK(res.sprite_steps == 0u);

    /* Same when stopping scroll via set_focused(0) or cancel(). */
    realmrun_map_scroll_init(&ms, &cfg, 0);
    realmrun_map_scroll_set_animations_visible(&ms, 0, 1, 0);
    realmrun_map_scroll_pointer_move(&ms, 639, 240, 50);
    CHECK(realmrun_map_scroll_tick(&ms, 150, &res) == 1);
    realmrun_map_scroll_set_focused(&ms, 0, 210);
    CHECK(realmrun_map_scroll_wait_timeout_ms(&ms, 210) == 190);

    realmrun_map_scroll_init(&ms, &cfg, 0);
    realmrun_map_scroll_set_animations_visible(&ms, 0, 1, 0);
    realmrun_map_scroll_pointer_move(&ms, 639, 240, 50);
    CHECK(realmrun_map_scroll_tick(&ms, 150, &res) == 1);
    realmrun_map_scroll_cancel(&ms, 210);
    CHECK(realmrun_map_scroll_wait_timeout_ms(&ms, 210) == 190);
}

static void test_edge_band_reanchor_while_scrolling(void)
{
    realmrun_map_scroll ms;
    realmrun_map_scroll_tick_result res;

    /* 1. shared_base_timer == 0: switching directly from RIGHT edge band to
     *    LEFT edge band at t = 200 ms (after tick at 120 ms) must re-anchor
     *    the edge-ramp baseline so wait_timeout_ms is 100 ms (due at 300 ms),
     *    not 20 ms (due at 220 ms). */
    realmrun_map_scroll_config cfg;
    realmrun_map_scroll_config_defaults(&cfg);
    cfg.have_policy_flags = 1;
    cfg.shared_base_timer = 0;

    realmrun_map_scroll_init(&ms, &cfg, 0);
    realmrun_map_scroll_set_pos(&ms, 200, 200);
    realmrun_map_scroll_pointer_move(&ms, 639, 240, 20);
    CHECK(realmrun_map_scroll_tick(&ms, 120, &res) == 1);
    CHECK(res.ramp_step == 1u && res.edge_dx_px == 4);

    realmrun_map_scroll_pointer_move(&ms, 0, 240, 200);
    CHECK(realmrun_map_scroll_wait_timeout_ms(&ms, 200) == 100);
    CHECK(realmrun_map_scroll_tick(&ms, 220, &res) == 0);
    CHECK(res.ramp_step == 0u && res.edge_dx_px == 0);
    CHECK(realmrun_map_scroll_tick(&ms, 300, &res) == 1);
    CHECK(res.ramp_step == 1u && res.edge_dx_px == -4);

    /* 2. shared_base_timer == 0: key tap at t = 20 ms (due at 120 ms), then
     *    pointer enters LEFT edge band at t = 100 ms (edge step due at 200 ms).
     *    Tick at 120 ms must fire ONLY the key tap (not the new edge band after
     *    20 ms), and the first edge ramp step fires at 200 ms. */
    realmrun_map_scroll_init(&ms, &cfg, 0);
    realmrun_map_scroll_set_pos(&ms, 200, 200);
    realmrun_map_scroll_key_tap(&ms, REALMRUN_SCROLL_DIR_RIGHT, 20);
    realmrun_map_scroll_pointer_move(&ms, 0, 240, 100);
    CHECK(realmrun_map_scroll_wait_timeout_ms(&ms, 100) == 20);
    CHECK(realmrun_map_scroll_tick(&ms, 120, &res) == 1);
    CHECK(res.key_dx_px == 48 && res.edge_dx_px == 0 && res.ramp_step == 0u);
    CHECK(realmrun_map_scroll_wait_timeout_ms(&ms, 120) == 80);
    CHECK(realmrun_map_scroll_tick(&ms, 200, &res) == 1);
    CHECK(res.key_dx_px == 0 && res.edge_dx_px == -4 && res.ramp_step == 1u);

    /* 3. shared_base_timer == 1: pointer enters RIGHT edge band at t = 10 ms,
     *    then before tick runs, switches to LEFT edge band at t = 250 ms.
     *    Must re-anchor to slot 2 (200 ms) so wait_timeout_ms(250) == 50 ms
     *    and tick(250) does 0 ramp steps; ramp_step = 1 fires at 300 ms. */
    realmrun_map_scroll_init(&ms, NULL, 0);
    realmrun_map_scroll_set_pos(&ms, 200, 200);
    realmrun_map_scroll_pointer_move(&ms, 639, 240, 10);
    realmrun_map_scroll_pointer_move(&ms, 0, 240, 250);
    CHECK(realmrun_map_scroll_wait_timeout_ms(&ms, 250) == 50);
    CHECK(realmrun_map_scroll_tick(&ms, 250, &res) == 0);
    CHECK(res.ramp_step == 0u && res.edge_dx_px == 0);
    CHECK(realmrun_map_scroll_tick(&ms, 300, &res) == 1);
    CHECK(res.ramp_step == 1u && res.edge_dx_px == -4);

    /* 4. shared_base_timer == 1: key tap at t = 10 ms, then before tick runs,
     *    pointer enters LEFT edge band at t = 250 ms. Tick at 250 ms fires
     *    ONLY the pending key tap (+48 px) and 0 edge-ramp steps; the first
     *    LEFT edge-ramp step (-4 px) fires at 300 ms. */
    realmrun_map_scroll_init(&ms, NULL, 0);
    realmrun_map_scroll_set_pos(&ms, 200, 200);
    realmrun_map_scroll_key_tap(&ms, REALMRUN_SCROLL_DIR_RIGHT, 10);
    realmrun_map_scroll_pointer_move(&ms, 0, 240, 250);
    CHECK(realmrun_map_scroll_tick(&ms, 250, &res) == 1);
    CHECK(res.key_dx_px == 48 && res.edge_dx_px == 0 && res.ramp_step == 0u);
    CHECK(ms.scroll_x == 248);
    CHECK(realmrun_map_scroll_wait_timeout_ms(&ms, 250) == 50);
    CHECK(realmrun_map_scroll_tick(&ms, 300, &res) == 1);
    CHECK(res.key_dx_px == 0 && res.edge_dx_px == -4 && res.ramp_step == 1u);
    CHECK(ms.scroll_x == 244);
}

int main(void)
{
    test_defaults_and_constants();
    test_animation_multiples_and_phase_preservation();
    test_arrow_key_tap_repeat_and_coalescing();
    test_map_bound_clamping();
    test_edge_bands();
    test_edge_ramp_reset_and_focus_gating();
    test_idle_zero_wakeups();
    test_custom_param_overrides();
    test_wraparound_and_out_of_order_now();
    test_anim_and_scroll_slot_separation();
    test_hidden_pause_and_restore();
    test_due_slot_before_new_input();
    test_set_bounds_view_and_unconstrain();
    test_scroll_cancel_on_block_or_turn_end();
    test_independent_water_and_sprite_baselines();
    test_edge_band_reanchor_while_scrolling();
    if (g_test_failures == 0)
        printf("test_map_scroll: all checks passed\n");
    TEST_EXIT();
}
