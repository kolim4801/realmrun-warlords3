/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_SDL_SMOOTH_H
#define REALMRUN_SDL_SMOOTH_H

#include <stdint.h>
#include <SDL.h>
#include "../core/options.h"
#include "../core/redraw.h"
#include "../core/frontend_session.h"
#include "../core/pcx.h"
#include "../ui/hud.h"

typedef struct {
    int w, h;
    uint8_t *pixels;
    uint8_t palette[768];
} game_fb;

typedef struct {
    int len, start, hover, visible, x, y;
    uint8_t kind, anim;
    uint64_t gen, path_hash;
    long sx, sy;
    int hover_x, hover_y;
    char hover_tooltip[sizeof(((realmrun_hud_view_model *)0)->hover_tooltip)];
} sdl_cursor_state;

extern realmrun_options g_active_options;
extern uint64_t g_path_gen;
uint64_t sdl_hud_path_hash(const realmrun_hud_view_model *hud);
sdl_cursor_state sdl_cursor_snapshot(const realmrun_hud_view_model *hud, const realmrun_frontend_session *fs);
void sdl_cursor_damage(realmrun_redraw *rd, const realmrun_hud_view_model *hud,
                       const realmrun_frontend_session *fs, const game_fb *fb,
                       sdl_cursor_state prev, int force_full, int use_gpu_cursor,
                       int can_cursor_only, int *cursor_only_dirty);

int sdl_cursor_fallback(const realmrun_hud_view_model *hud);
uint8_t sdl_nearest_rgb(const uint8_t pal[768], uint8_t r, uint8_t g, uint8_t b);
void sdl_blit_cursor_pcx(game_fb *fb, const realmrun_pcx *pcx,
                         int cx, int cy, int col, int row, int hx, int hy);

extern float g_cursor_fx, g_cursor_fy;
extern int g_cursor_x, g_cursor_y;
extern int g_pan_inertia_active, g_stick_mag_active, g_stick_was_active;
int sdl_left_stick_deflected(int *out_ax, int *out_ay);
double sdl_smooth_now_sec(void);
void sdl_smooth_note_present(void);
void sdl_smooth_reset(void);
void sdl_cam_glide_cancel(void);
void sdl_pan_cancel(void);
void sdl_pan_velocity(float vx, float vy);
void sdl_pan_release(void);
void sdl_start_march_interp(realmrun_hud_view_model *hud, int idx, int turn, uint64_t gen, int px, int py, int nx, int ny, int tp, int dur);
void sdl_cancel_march_interp(realmrun_hud_view_model *hud);
void sdl_cam_glide_to(realmrun_frontend_session *fs, realmrun_redraw *rd, int x, int y);
int sdl_edge_scroll_tick(realmrun_frontend_session *fs, realmrun_redraw *rd, int gx, int gy, int active, int mdx, int mdy, int vw, int vh, double dt);
int sdl_edge_scroll_active(void);
void sdl_arrow_glide_nudge(realmrun_frontend_session *fs, realmrun_redraw *rd, int dx_px, int dy_px);
void sdl_smooth_ai_step_pace(SDL_Window *win, int vsync_active, double step_start_sec, double target_step_sec);
int sdl_smooth_active_timeout_ms(SDL_Window *win, int vsync_active);
void sdl_tick_smooth(realmrun_frontend_session *fs, realmrun_hud_view_model *hud, realmrun_redraw *rd, int blocked, int mdx, int mdy, int vw, int vh, const game_fb *fb, int use_gpu_cursor, int can_cursor_only, int *cursor_only_dirty);
int sdl_zoom_ease_start(realmrun_frontend_session *fs, realmrun_redraw *rd, int delta, int anchor_gx, int anchor_gy, int mdx, int mdy, int vw, int vh);
void sdl_tile_flash_trigger(int tx, int ty, int is_capture);
int sdl_tile_flash_active(void);
int sdl_tile_flash_rect(const realmrun_frontend_session *fs, int mdx, int mdy, int vw, int vh, SDL_Rect *out_game_rect, Uint8 *out_r, Uint8 *out_g, Uint8 *out_b, Uint8 *out_a);

#endif
