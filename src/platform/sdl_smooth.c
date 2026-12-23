/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "sdl_smooth.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

int sdl_cursor_fallback(const realmrun_hud_view_model *hud)
{
    const realmrun_pcx *art = hud->cursors_art;
    return !(art && art->pixels && art->width >= 288 && art->height >= 200);
}

static void sdl_mark_cursor_rect(realmrun_redraw *rd, int cx, int cy, int game_w, int game_h,
                                 uint8_t kind, uint8_t anim)
{
    int hx, hy;
    realmrun_hud_cursor_geom(kind, anim, NULL, NULL, &hx, &hy);
    int x = cx - hx - 2, y = cy - hy - 2;
    int right = SDL_min(game_w, x + 36), bottom = SDL_min(game_h, y + 29);
    x = SDL_max(0, x);
    y = SDL_max(0, y);
    if (right > x && bottom > y)
        realmrun_redraw_mark_rect(rd, x, y, right - x, bottom - y);
}

/* Transient presentation state; gameplay positions remain tile based. */
static struct { int active, stack_idx, turn; uint64_t stack_gen; Uint32 start_ms, dur_ms; int from_ox, from_oy; } g_march_interp;
static struct { int active; Uint32 start_ms, dur_ms; int from_x, from_y, to_x, to_y; } g_cam_glide;
static float g_pan_vx, g_pan_vy, g_pan_accum_x, g_pan_accum_y;
static Uint32 g_pan_last_ms;
int g_pan_inertia_active;
int g_stick_mag_active, g_stick_was_active;
static Uint32 g_stick_mag_start_ms;
static float g_stick_mag_from_x, g_stick_mag_from_y, g_stick_mag_to_x, g_stick_mag_to_y;

void sdl_cam_glide_cancel(void) { g_cam_glide.active = 0; }
void sdl_pan_cancel(void) { g_pan_inertia_active = 0; g_pan_vx = g_pan_vy = g_pan_accum_x = g_pan_accum_y = 0.0f; }
void sdl_pan_velocity(float vx, float vy)
{
    if (vx > 1800.0f) vx = 1800.0f;
    if (vx < -1800.0f) vx = -1800.0f;
    if (vy > 1800.0f) vy = 1800.0f;
    if (vy < -1800.0f) vy = -1800.0f;
    g_pan_vx = g_pan_vx * 0.4f + vx * 0.6f;
    g_pan_vy = g_pan_vy * 0.4f + vy * 0.6f;
}
void sdl_pan_release(void)
{
    if (g_active_options.smooth_motion && (fabsf(g_pan_vx) >= 30.0f || fabsf(g_pan_vy) >= 30.0f)) {
        g_pan_inertia_active = 1; g_pan_last_ms = SDL_GetTicks();
    } else sdl_pan_cancel();
}
void sdl_start_march_interp(realmrun_hud_view_model *hud, int idx, int turn, uint64_t gen, int px, int py, int nx, int ny, int tp, int dur)
{
    g_march_interp.active = 0;
    if (hud) hud->march_interp_active = 0;
    if (!g_active_options.smooth_motion || dur <= 0 || tp <= 0 || (px == nx && py == ny)) return;
    if (dur < 16) dur = 16;
    if (dur > 120) dur = 120;
    g_march_interp.active = 1; g_march_interp.turn = turn; g_march_interp.stack_idx = idx; g_march_interp.stack_gen = gen;
    g_march_interp.start_ms = SDL_GetTicks(); g_march_interp.dur_ms = (Uint32)dur;
    g_march_interp.from_ox = (px - nx) * tp; g_march_interp.from_oy = (py - ny) * tp;
    if (hud) {
        hud->march_interp_active = 1; hud->march_interp_stack = idx;
        hud->march_interp_ox = g_march_interp.from_ox; hud->march_interp_oy = g_march_interp.from_oy;
    }
}
void sdl_cancel_march_interp(realmrun_hud_view_model *hud)
{ g_march_interp.active = 0; if (hud) hud->march_interp_active = 0; }
void sdl_cam_glide_to(realmrun_frontend_session *fs, realmrun_redraw *rd, int x, int y)
{
    if (!fs || !fs->scene.map) return;
    int tp = (int)(fs->view.tile_px ? fs->view.tile_px : 48u);
    int mx = (int)fs->scene.map->width * tp - (int)fs->view.view_w;
    int my = (int)fs->scene.map->height * tp - (int)fs->view.view_h;
    if (mx < 0) mx = 0;
    if (my < 0) my = 0;
    if (x < 0) x = 0;
    if (x > mx) x = mx;
    if (y < 0) y = 0;
    if (y > my) y = my;
    int sx = (int)fs->view.scroll_x, sy = (int)fs->view.scroll_y;
    sdl_pan_cancel();
    if (!g_active_options.smooth_motion || (abs(x-sx) <= 2 && abs(y-sy) <= 2)) {
        sdl_cam_glide_cancel();
        if (x != sx || y != sy) { realmrun_frontend_session_scroll(fs, x-sx, y-sy); if (rd) realmrun_redraw_mark_all(rd); }
    } else {
        g_cam_glide.active = 1; g_cam_glide.start_ms = SDL_GetTicks(); g_cam_glide.dur_ms = 150;
        g_cam_glide.from_x = sx; g_cam_glide.from_y = sy; g_cam_glide.to_x = x; g_cam_glide.to_y = y;
    }
}
int sdl_smooth_active_timeout_ms(Uint32 now)
{
    (void)now;
    return g_active_options.smooth_motion && (g_march_interp.active || g_cam_glide.active || g_pan_inertia_active || g_stick_mag_active) ? 16 : -1;
}
void sdl_tick_smooth(realmrun_frontend_session *fs, realmrun_hud_view_model *hud, realmrun_redraw *rd, int blocked, int mdx, int mdy, int vw, int vh)
{
    Uint32 now = SDL_GetTicks(); int changed = 0;
    if (!fs || !fs->opened || !g_active_options.smooth_motion) {
        if (hud->march_interp_active) changed = 1;
        sdl_cancel_march_interp(hud); sdl_cam_glide_cancel(); sdl_pan_cancel(); g_stick_mag_active = g_stick_was_active = 0;
        if (changed) realmrun_redraw_mark_all(rd);
        return;
    }
    if (blocked) { sdl_cam_glide_cancel(); sdl_pan_cancel(); g_stick_mag_active = g_stick_was_active = 0; }
    if (g_march_interp.active) {
        int i = g_march_interp.stack_idx; Uint32 elapsed = now - g_march_interp.start_ms;
        if (blocked || i < 0 || i >= REALMRUN_STACK_POOL || fs->session.game.turn != g_march_interp.turn ||
            !fs->session.game.stacks.stacks[i].used || fs->session.game.stacks.slot_gen[i] != g_march_interp.stack_gen || elapsed >= g_march_interp.dur_ms) {
            changed |= hud->march_interp_active; sdl_cancel_march_interp(hud);
        } else {
            int ox = (int)((float)g_march_interp.from_ox * (1.0f - (float)elapsed / (float)g_march_interp.dur_ms));
            int oy = (int)((float)g_march_interp.from_oy * (1.0f - (float)elapsed / (float)g_march_interp.dur_ms));
            if (!hud->march_interp_active || hud->march_interp_stack != i || hud->march_interp_ox != ox || hud->march_interp_oy != oy) changed = 1;
            hud->march_interp_active = 1; hud->march_interp_stack = i; hud->march_interp_ox = ox; hud->march_interp_oy = oy;
        }
    }
    if (g_cam_glide.active) {
        float t = (float)(now - g_cam_glide.start_ms) / (float)g_cam_glide.dur_ms;
        if (t >= 1.0f) { t = 1.0f; g_cam_glide.active = 0; }
        float q = 1.0f - t; t = 1.0f - q*q*q;
        int x = g_cam_glide.from_x + (int)((g_cam_glide.to_x-g_cam_glide.from_x)*t);
        int y = g_cam_glide.from_y + (int)((g_cam_glide.to_y-g_cam_glide.from_y)*t);
        int dx = x-(int)fs->view.scroll_x, dy = y-(int)fs->view.scroll_y;
        if (dx || dy) { realmrun_frontend_session_scroll(fs, dx, dy); changed = 1; }
    }
    if (g_pan_inertia_active) {
        Uint32 dt = now - g_pan_last_ms; if (dt > 50) dt = 50; g_pan_last_ms = now;
        g_pan_accum_x += g_pan_vx * (float)dt / 1000.0f; g_pan_accum_y += g_pan_vy * (float)dt / 1000.0f;
        int dx = (int)g_pan_accum_x, dy = (int)g_pan_accum_y;
        g_pan_accum_x -= dx; g_pan_accum_y -= dy;
        if (dx || dy) {
            int x = (int)fs->view.scroll_x, y = (int)fs->view.scroll_y;
            realmrun_frontend_session_scroll(fs, dx, dy);
            if (x == (int)fs->view.scroll_x && y == (int)fs->view.scroll_y) sdl_pan_cancel(); else changed = 1;
        }
        float decay = powf(0.86f, (float)dt / 16.0f); g_pan_vx *= decay; g_pan_vy *= decay;
        if (fabsf(g_pan_vx) < 30.0f && fabsf(g_pan_vy) < 30.0f) sdl_pan_cancel();
    }
    if (!blocked && sdl_left_stick_deflected(NULL, NULL)) { g_stick_was_active = 1; g_stick_mag_active = 0; }
    else if (!blocked && g_stick_was_active) {
        g_stick_was_active = 0;
        int tp = (int)(fs->view.tile_px ? fs->view.tile_px : 48u);
        if (g_cursor_x >= mdx && g_cursor_x < mdx+vw && g_cursor_y >= mdy && g_cursor_y < mdy+vh && vw > 0 && vh > 0) {
            int x = ((g_cursor_x-mdx+(int)fs->view.scroll_x)/tp)*tp+tp/2-(int)fs->view.scroll_x+mdx;
            int y = ((g_cursor_y-mdy+(int)fs->view.scroll_y)/tp)*tp+tp/2-(int)fs->view.scroll_y+mdy;
            if (x < mdx) x = mdx;
            if (x >= mdx+vw) x = mdx+vw-1;
            if (y < mdy) y = mdy;
            if (y >= mdy+vh) y = mdy+vh-1;
            g_stick_mag_from_x = g_cursor_fx; g_stick_mag_from_y = g_cursor_fy;
            g_stick_mag_to_x = (float)x; g_stick_mag_to_y = (float)y; g_stick_mag_start_ms = now; g_stick_mag_active = 1;
        }
    }
    if (g_stick_mag_active) {
        float t = (float)(now-g_stick_mag_start_ms)/80.0f; if (t >= 1.0f) { t = 1.0f; g_stick_mag_active = 0; }
        t = 1.0f-(1.0f-t)*(1.0f-t);
        g_cursor_fx = g_stick_mag_from_x+(g_stick_mag_to_x-g_stick_mag_from_x)*t;
        g_cursor_fy = g_stick_mag_from_y+(g_stick_mag_to_y-g_stick_mag_from_y)*t;
        int x = (int)g_cursor_fx, y = (int)g_cursor_fy;
        if (x != g_cursor_x || y != g_cursor_y) { g_cursor_x = hud->cursor_x = x; g_cursor_y = hud->cursor_y = y; changed = 1; }
    }
    if (changed) realmrun_redraw_mark_all(rd);
}

void sdl_smooth_reset(void)
{
    g_march_interp.active = 0; g_cam_glide.active = 0; sdl_pan_cancel();
}

uint64_t sdl_hud_path_hash(const realmrun_hud_view_model *hud)
{
    uint64_t path_hash = UINT64_C(14695981039346656037);
    for (int k = hud->path_start; k < hud->path_len; k++) {
        const uint16_t point[] = {hud->path_x[k], hud->path_y[k]};
        const unsigned char *bytes = (const unsigned char *)point;
        for (size_t j = 0; j < sizeof(point); j++)
            path_hash = (path_hash ^ bytes[j]) * UINT64_C(1099511628211);
    }
    return path_hash;
}

sdl_cursor_state sdl_cursor_snapshot(const realmrun_hud_view_model *hud,
                                             const realmrun_frontend_session *fs)
{
    sdl_cursor_state state = {
        hud->path_len, hud->path_start, hud->hover_visible, hud->cursor_visible,
        hud->cursor_x, hud->cursor_y, hud->cursor_kind, hud->cursor_anim,
        g_path_gen, sdl_hud_path_hash(hud), fs ? fs->view.scroll_x : 0, fs ? fs->view.scroll_y : 0,
        hud->hover_x, hud->hover_y, {0}
    };
    if (hud->hover_visible)
        memcpy(state.hover_tooltip, hud->hover_tooltip, sizeof(state.hover_tooltip));
    return state;
}

void sdl_cursor_damage(realmrun_redraw *rd, const realmrun_hud_view_model *hud,
                              const realmrun_frontend_session *fs, const game_fb *fb,
                              sdl_cursor_state prev, int force_full, int use_gpu_cursor,
                              int can_cursor_only, int *cursor_only_dirty)
{
    sdl_cursor_state cur = sdl_cursor_snapshot(hud, fs);
    if (force_full || (use_gpu_cursor && !can_cursor_only) ||
        prev.len != cur.len || prev.start != cur.start || prev.gen != cur.gen ||
        prev.path_hash != cur.path_hash || prev.hover != cur.hover || prev.kind != cur.kind ||
        ((prev.hover || cur.hover) &&
         (prev.hover_x != cur.hover_x || prev.hover_y != cur.hover_y ||
          strcmp(prev.hover_tooltip, cur.hover_tooltip) != 0)) ||
        (cur.hover && g_active_options.hover_tooltips &&
         (prev.x != cur.x || prev.y != cur.y)) ||
        prev.visible != cur.visible || prev.sx != cur.sx || prev.sy != cur.sy) {
        realmrun_redraw_mark_all(rd);
        *cursor_only_dirty = 0;
    } else if (prev.x != cur.x || prev.y != cur.y || prev.anim != cur.anim) {
        if (can_cursor_only) {
            *cursor_only_dirty = 1;
        } else {
            /* The fallback crosshair always uses (4,4), independent of sprite kind. */
            if (sdl_cursor_fallback(hud)) {
                prev.kind = cur.kind = REALMRUN_HUD_CURSOR_ARROW;
                prev.x -= 4; prev.y -= 4;
                cur.x -= 4; cur.y -= 4;
            }
            sdl_mark_cursor_rect(rd, prev.x, prev.y, fb->w, fb->h, prev.kind, prev.anim);
            sdl_mark_cursor_rect(rd, cur.x, cur.y, fb->w, fb->h, cur.kind, cur.anim);
        }
    }
}

void sdl_blit_cursor_pcx(game_fb *fb, const realmrun_pcx *pcx,
                                int cx, int cy, int col, int row, int hx, int hy)
{
    if (!fb || !fb->pixels || !pcx || !pcx->pixels ||
        pcx->width < 288 || pcx->height < 200)
        return;
    int src_x = col * 32;
    int src_y = row * 25;
    if (src_x < 0 || src_y < 0 ||
        src_x + 32 > (int)pcx->width || src_y + 25 > (int)pcx->height)
        return;

    uint8_t lut[256];
    uint8_t key[256];
    memset(key, 0, sizeof(key));
    key[11] = 1; /* Cursors.pcx uses index 11 (255,0,255) for background; index 10 (pixels[0]) is black outline */
    for (int i = 0; i < 256; i++) {
        uint8_t r = pcx->palette[3 * i + 0];
        uint8_t g = pcx->palette[3 * i + 1];
        uint8_t b = pcx->palette[3 * i + 2];
        if ((r >= 248 && g <= 8 && b >= 248) ||
            (r <= 20 && g >= 248 && b <= 20))
            key[i] = 1;
        lut[i] = sdl_nearest_rgb(fb->palette, r, g, b);
    }

    int dst_x = cx - hx;
    int dst_y = cy - hy;
    for (int ry = 0; ry < 25; ry++) {
        int dy = dst_y + ry;
        if (dy < 0 || dy >= fb->h) continue;
        const uint8_t *srow = pcx->pixels + (size_t)(src_y + ry) * pcx->width + (size_t)src_x;
        uint8_t *drow = fb->pixels + (size_t)dy * (size_t)fb->w;
        for (int rx = 0; rx < 32; rx++) {
            int dx = dst_x + rx;
            if (dx < 0 || dx >= fb->w) continue;
            uint8_t idx = srow[rx];
            if (key[idx]) continue;
            drow[dx] = lut[idx];
        }
    }
}

