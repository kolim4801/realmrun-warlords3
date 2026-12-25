/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include "../src/platform/sdl_smooth.c"

realmrun_options g_active_options;
uint64_t g_path_gen;
float g_cursor_fx, g_cursor_fy;
int g_cursor_x, g_cursor_y;
int sdl_left_stick_deflected(int *x, int *y) { (void)x; (void)y; return 0; }

int main(void)
{
    realmrun_map map = { .width = 100, .height = 100 };
    realmrun_frontend_session fs = {0};
    realmrun_redraw rd = {0};
    fs.opened = 1; fs.scene.map = &map;
    fs.view.tile_px = 32; fs.view.view_w = 200; fs.view.view_h = 200;
    fs.view.scroll_x = fs.view.scroll_y = 100;
    g_active_options.smooth_motion = 1;
    sdl_smooth_reset();
    assert(sdl_edge_scroll_tick(&fs, &rd, 199, 100, 1, 0, 0, 200, 200, 0.001));
    assert(sdl_edge_scroll_active() && fs.view.scroll_x == 100 && !rd.dirty);
    for (int i = 0; i < 180; i++)
        assert(sdl_edge_scroll_tick(&fs, &rd, 199, 100, 1, 0, 0, 200, 200, 0.001));
    assert(fs.view.scroll_x > 130 && fs.view.scroll_x < 150 && rd.dirty);
    assert(sdl_smooth_active_timeout_ms(NULL, 0) >= 0);
    assert(!sdl_edge_scroll_tick(&fs, &rd, 100, 100, 1, 0, 0, 200, 200, 0.01));
    assert(!sdl_edge_scroll_active());
    sdl_arrow_glide_nudge(&fs, &rd, 100, 0);
    int target = camera.tx;
    sdl_arrow_glide_nudge(&fs, &rd, 100, 0);
    assert(camera.active && camera.tx == target + 100);
    sdl_arrow_glide_nudge(&fs, &rd, 100000, -100000);
    assert(camera.tx == 3000 && camera.ty == 0);
    assert(sdl_edge_scroll_tick(&fs, &rd, 199, 100, 1, 0, 0, 200, 200, 0.001));
    assert(!camera.active && sdl_edge_scroll_active());
    sdl_arrow_glide_nudge(&fs, &rd, 100, 0);
    sdl_smooth_reset();
    assert(!camera.active && !sdl_edge_scroll_active());
    assert(sdl_smooth_active_timeout_ms(NULL, 0) == -1);
    g_active_options.smooth_motion = 0;
    sdl_arrow_glide_nudge(&fs, &rd, 10, 0);
    assert(!camera.active && fs.view.scroll_x == target - 90);
    return 0;
}
