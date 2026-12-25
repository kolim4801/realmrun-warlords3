/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "sdl_smooth.h"

#include <string.h>

enum { SDL_ZOOM_MIN_TP = 1, SDL_ZOOM_MAX_TP = 128 };

int sdl_cursor_fallback(const realmrun_hud_view_model *hud)
{
    const realmrun_pcx *art = hud->cursors_art;
    return !(art && art->pixels && art->width >= 288 && art->height >= 200);
}

uint8_t sdl_nearest_rgb(const uint8_t pal[768], uint8_t r, uint8_t g, uint8_t b)
{
    int best = 0;
    int best_d = 0x7fffffff;
    for (int i = 0; i < 256; i++) {
        int pr = (int)pal[3 * i + 0];
        int pg = (int)pal[3 * i + 1];
        int pb = (int)pal[3 * i + 2];
        if (i > 0 && ((pr >= 248 && pg <= 8 && pb >= 248) ||
                      (pr <= 20 && pg >= 248 && pb <= 20)))
            continue;
        int dr = (int)r - pr;
        int dg = (int)g - pg;
        int db = (int)b - pb;
        int d = dr * dr + dg * dg + db * db;
        if (d < best_d) {
            best_d = d;
            best = i;
        }
    }
    return (uint8_t)best;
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

    static struct {
        int valid;
        uint8_t src_pal[768], dst_pal[768], lut[256], key[256];
    } cache;
    if (!cache.valid || memcmp(cache.src_pal, pcx->palette, 768) != 0 ||
        memcmp(cache.dst_pal, fb->palette, 768) != 0) {
        memset(cache.key, 0, sizeof(cache.key));
        cache.key[11] = 1; /* Cursors.pcx background; index 10 is black outline. */
        for (int i = 0; i < 256; i++) {
            uint8_t r = pcx->palette[3 * i + 0];
            uint8_t g = pcx->palette[3 * i + 1];
            uint8_t b = pcx->palette[3 * i + 2];
            if ((r >= 248 && g <= 8 && b >= 248) ||
                (r <= 20 && g >= 248 && b <= 20))
                cache.key[i] = 1;
            cache.lut[i] = sdl_nearest_rgb(fb->palette, r, g, b);
        }
        memcpy(cache.src_pal, pcx->palette, 768);
        memcpy(cache.dst_pal, fb->palette, 768);
        cache.valid = 1;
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
            if (cache.key[idx]) continue;
            drow[dx] = cache.lut[idx];
        }
    }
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

uint64_t sdl_hud_path_hash(const realmrun_hud_view_model *hud)
{
    uint64_t path_hash = UINT64_C(14695981039346656037);
    if (!hud || hud->path_start >= hud->path_len) return path_hash;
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

#include <math.h>
#include <stdlib.h>
#include <limits.h>

static struct { int active, idx, turn, ox, oy; uint64_t gen; double start, duration; } march;
static struct { int active, x, y, tx, ty; double start; } camera;
static struct { int active, dx, dy; double ramp, fx, fy; } edge;
static float pan_vx, pan_vy, pan_x, pan_y;
static double pan_last;
int g_pan_inertia_active, g_stick_mag_active, g_stick_was_active;
static struct { double start; float x, y, tx, ty; } stick;
static struct { int active; int64_t from, target, ax, ay, mdx, mdy; double wx, wy, start; } zoom;
static struct { int active, x, y, capture; double start; } flash;
static double g_last_present_sec = 0.0;
static double g_last_present_dt = 0.0;
static int g_presented_since_wait = 0;

double sdl_smooth_now_sec(void)
{
    Uint64 f = SDL_GetPerformanceFrequency();
    return f ? (double)SDL_GetPerformanceCounter() / (double)f : (double)SDL_GetTicks() / 1000.0;
}
void sdl_smooth_note_present(void)
{
    double now = sdl_smooth_now_sec();
    g_last_present_dt = g_last_present_sec > 0.0 ? (now - g_last_present_sec) : 0.0;
    g_last_present_sec = now;
    g_presented_since_wait = 1;
}
void sdl_cam_glide_cancel(void) { camera.active = 0; }
void sdl_pan_cancel(void) { g_pan_inertia_active = 0; pan_vx = pan_vy = pan_x = pan_y = 0; }
void sdl_smooth_reset(void)
{
    memset(&march, 0, sizeof march); memset(&camera, 0, sizeof camera);
    memset(&zoom, 0, sizeof zoom); memset(&flash, 0, sizeof flash);
    memset(&stick, 0, sizeof stick); sdl_pan_cancel();
    memset(&edge, 0, sizeof edge);
    g_stick_mag_active = g_stick_was_active = 0;
    g_last_present_sec = 0.0; g_last_present_dt = 0.0; g_presented_since_wait = 0;
}
void sdl_pan_velocity(float x, float y)
{
    x = SDL_clamp(x, -1800.0f, 1800.0f); y = SDL_clamp(y, -1800.0f, 1800.0f);
    pan_vx = pan_vx * 0.4f + x * 0.6f; pan_vy = pan_vy * 0.4f + y * 0.6f;
}
void sdl_pan_release(void)
{
    if (g_active_options.smooth_motion && (fabsf(pan_vx) >= 30 || fabsf(pan_vy) >= 30)) {
        g_pan_inertia_active = 1; pan_last = sdl_smooth_now_sec();
    } else sdl_pan_cancel();
}
void sdl_start_march_interp(realmrun_hud_view_model *hud, int idx, int turn, uint64_t gen, int px, int py, int nx, int ny, int tp, int dur)
{
    march.active = 0;
    if (!g_active_options.smooth_motion || dur <= 0 || tp <= 0 || (px == nx && py == ny)) {
        if (hud) hud->march_interp_active = 0;
        return;
    }
    march.active = 1; march.idx = idx; march.turn = turn; march.gen = gen;
    march.start = sdl_smooth_now_sec(); march.duration = SDL_clamp(dur, 16, 120) / 1000.0;
    march.ox = (px - nx) * tp; march.oy = (py - ny) * tp;
    if (hud) { hud->march_interp_active = 1; hud->march_interp_stack = idx; hud->march_interp_ox = march.ox; hud->march_interp_oy = march.oy; }
}
void sdl_cancel_march_interp(realmrun_hud_view_model *hud) { march.active = 0; if (hud) hud->march_interp_active = 0; }
void sdl_cam_glide_to(realmrun_frontend_session *fs, realmrun_redraw *rd, int x, int y)
{
    if (!fs || !fs->scene.map) return;
    int tp = fs->view.tile_px ? (int)fs->view.tile_px : 48;
    int mx = SDL_max(0, (int)fs->scene.map->width * tp - (int)fs->view.view_w);
    int my = SDL_max(0, (int)fs->scene.map->height * tp - (int)fs->view.view_h);
    x = SDL_clamp(x, 0, mx); y = SDL_clamp(y, 0, my);
    int sx = (int)fs->view.scroll_x, sy = (int)fs->view.scroll_y;
    sdl_pan_cancel(); zoom.active = 0;
    if (!g_active_options.smooth_motion || (abs(x-sx) <= 2 && abs(y-sy) <= 2)) {
        camera.active = 0;
        if (x != sx || y != sy) { realmrun_frontend_session_scroll(fs, x-sx, y-sy); if (rd) realmrun_redraw_mark_all(rd); }
    } else { camera.active = 1; camera.start = sdl_smooth_now_sec(); camera.x = sx; camera.y = sy; camera.tx = x; camera.ty = y; }
}
int sdl_edge_scroll_active(void) { return edge.active; }
int sdl_edge_scroll_tick(realmrun_frontend_session *fs, realmrun_redraw *rd, int gx, int gy, int active, int mdx, int mdy, int vw, int vh, double dt)
{
    int64_t x = (int64_t)gx - mdx, y = (int64_t)gy - mdy;
    if (!active || !fs || !fs->opened || !fs->scene.map || vw <= 0 || vh <= 0 ||
        x < 0 || y < 0 || x >= vw || y >= vh) {
        memset(&edge, 0, sizeof edge); return 0;
    }
    int mx = SDL_min(12, (vw + 1LL) / 2), my = SDL_min(12, (vh + 1LL) / 2);
    int dx = x < mx ? -1 : (x >= vw - mx ? 1 : 0);
    int dy = y < my ? -1 : (y >= vh - my ? 1 : 0);
    if (!dx && !dy) { memset(&edge, 0, sizeof edge); return 0; }
    if (dx != edge.dx) edge.fx = 0;
    if (dy != edge.dy) edge.fy = 0;
    edge.active = 1; edge.dx = dx; edge.dy = dy;
    sdl_cam_glide_cancel(); sdl_pan_cancel(); zoom.active = 0;
    if (!isfinite(dt) || dt < 0) dt = 0;
    dt = SDL_min(dt, 0.1);
    double old = edge.ramp;
    edge.ramp = SDL_min(1.0, old + dt / 0.18);
    double ramp_time = SDL_min(dt, (1.0 - old) * 0.18);
    double distance = ramp_time * (old + edge.ramp) * 0.5 + (dt - ramp_time);
    double speed = SDL_clamp(14.0 * fs->view.tile_px, 240.0, 960.0);
    edge.fx += dx * speed * distance; edge.fy += dy * speed * distance;
    int ix = (int)edge.fx, iy = (int)edge.fy;
    edge.fx -= ix; edge.fy -= iy;
    if (ix || iy) {
        long sx = fs->view.scroll_x, sy = fs->view.scroll_y;
        realmrun_frontend_session_scroll(fs, ix, iy);
        if ((sx != fs->view.scroll_x || sy != fs->view.scroll_y) && rd) realmrun_redraw_mark_all(rd);
    }
    return 1;
}
void sdl_arrow_glide_nudge(realmrun_frontend_session *fs, realmrun_redraw *rd, int dx_px, int dy_px)
{
    if (!fs || !fs->scene.map) return;
    int64_t x = (camera.active ? camera.tx : fs->view.scroll_x) + (int64_t)dx_px;
    int64_t y = (camera.active ? camera.ty : fs->view.scroll_y) + (int64_t)dy_px;
    sdl_cam_glide_to(fs, rd, (int)SDL_clamp(x, 0, INT_MAX), (int)SDL_clamp(y, 0, INT_MAX));
}
void sdl_smooth_ai_step_pace(SDL_Window *win, int vsync_active, double step_start_sec, double target_step_sec)
{
    SDL_DisplayMode dm;
    int display = win ? SDL_GetWindowDisplayIndex(win) : 0;
    int hz = SDL_GetCurrentDisplayMode(display, &dm) == 0 ? dm.refresh_rate : 0;
    double frame = 1.0 / SDL_clamp(hz > 0 ? hz : 60, 30, 240);
    double rem = target_step_sec - (sdl_smooth_now_sec() - step_start_sec);
    if (vsync_active && g_last_present_dt >= frame * 0.70 && rem <= frame * 0.5) return;
    if (rem > 0.0015) SDL_Delay((Uint32)SDL_min(rem * 1000.0, 50.0));
}
int sdl_smooth_active_timeout_ms(SDL_Window *win, int vsync_active)
{
    if (!(edge.active || (g_active_options.smooth_motion && (march.active || camera.active || g_pan_inertia_active || g_stick_mag_active || zoom.active || flash.active))) ||
        (win && (SDL_GetWindowFlags(win) & (SDL_WINDOW_HIDDEN | SDL_WINDOW_MINIMIZED)))) return -1;
    SDL_DisplayMode dm; int display = win ? SDL_GetWindowDisplayIndex(win) : 0;
    int refresh_hz = SDL_GetCurrentDisplayMode(display, &dm) == 0 ? dm.refresh_rate : 0;
    refresh_hz = SDL_clamp(refresh_hz > 0 ? refresh_hz : 60, 30, 240);
    double frame_sec = 1.0 / (double)refresh_hz;
    int did_present = g_presented_since_wait; g_presented_since_wait = 0;
    double now = sdl_smooth_now_sec();
    if (vsync_active && did_present && g_last_present_dt >= frame_sec * 0.70) return 0;
    if (g_last_present_sec == 0.0) return SDL_clamp((int)lround(frame_sec * 1000.0), 4, 16);
    double target = g_last_present_sec + frame_sec;
    double rem = target - now;
    int ms = rem <= 0.0 ? 1 : (int)ceil(rem * 1000.0);
    return SDL_clamp(ms, 1, 16);
}
int sdl_zoom_ease_start(realmrun_frontend_session *fs, realmrun_redraw *rd, int delta, int ax, int ay, int mdx, int mdy, int vw, int vh)
{
    if (!fs || !fs->opened || !fs->scene.map || !delta) return 0;
    int64_t current = zoom.active && g_active_options.smooth_motion ? zoom.target : (int64_t)fs->view.tile_px;
    int64_t target = current + (int64_t)delta;
    if (target < SDL_ZOOM_MIN_TP) target = SDL_ZOOM_MIN_TP;
    if (target > SDL_ZOOM_MAX_TP) target = SDL_ZOOM_MAX_TP;
    if (!g_active_options.smooth_motion) {
        zoom.active = 0;
        int c = realmrun_map_view_set_zoom(&fs->view, fs->scene.map, (unsigned)target);
        if (c) realmrun_redraw_mark_all(rd);
        return c;
    }
    if (target == current) return 0;
    int64_t anchor_x = SDL_clamp((int64_t)ax, (int64_t)mdx, (int64_t)mdx + SDL_max(vw, 1) - 1);
    int64_t anchor_y = SDL_clamp((int64_t)ay, (int64_t)mdy, (int64_t)mdy + SDL_max(vh, 1) - 1);
    zoom.from = SDL_clamp((int64_t)fs->view.tile_px, SDL_ZOOM_MIN_TP, SDL_ZOOM_MAX_TP);
    zoom.target = target; zoom.ax = anchor_x; zoom.ay = anchor_y; zoom.mdx = mdx; zoom.mdy = mdy;
    zoom.wx = ((double)fs->view.scroll_x + (double)(anchor_x - (int64_t)mdx)) / (double)zoom.from;
    zoom.wy = ((double)fs->view.scroll_y + (double)(anchor_y - (int64_t)mdy)) / (double)zoom.from;
    zoom.start = sdl_smooth_now_sec(); zoom.active = 1; sdl_cam_glide_cancel(); sdl_pan_cancel(); return 1;
}
void sdl_tile_flash_trigger(int tx, int ty, int capture)
{
    if (!g_active_options.smooth_motion) return;
    flash.active = 1; flash.x = tx; flash.y = ty; flash.capture = capture; flash.start = sdl_smooth_now_sec();
}
int sdl_tile_flash_active(void) { return flash.active && sdl_smooth_now_sec() - flash.start < 0.18; }
int sdl_tile_flash_rect(const realmrun_frontend_session *fs, int mdx, int mdy, int vw, int vh, SDL_Rect *out, Uint8 *r, Uint8 *g, Uint8 *b, Uint8 *a)
{
    if (!sdl_tile_flash_active() || !fs || !fs->opened || !out || !r || !g || !b || !a) return 0;
    int tp = (int)fs->view.tile_px;
    SDL_Rect tile = {mdx + flash.x * tp - (int)fs->view.scroll_x, mdy + flash.y * tp - (int)fs->view.scroll_y, tp, tp};
    SDL_Rect view = {mdx, mdy, vw, vh};
    if (!SDL_IntersectRect(&tile, &view, out)) return 0;
    *r = flash.capture ? 255 : 220; *g = flash.capture ? 190 : 20; *b = flash.capture ? 40 : 60;
    *a = (Uint8)(160.0 * SDL_clamp(1.0 - (sdl_smooth_now_sec() - flash.start) / 0.18, 0.0, 1.0)); return 1;
}
void sdl_tick_smooth(realmrun_frontend_session *fs, realmrun_hud_view_model *hud, realmrun_redraw *rd, int blocked, int mdx, int mdy, int vw, int vh, const game_fb *fb, int use_gpu_cursor, int can_cursor_only, int *cursor_only_dirty)
{
    if (!hud) return;
    double now = sdl_smooth_now_sec();
    int camera_changed = 0, march_changed = 0, cursor_changed = 0;
    int oldox = hud->march_interp_active ? hud->march_interp_ox : 0;
    int oldoy = hud->march_interp_active ? hud->march_interp_oy : 0;
    int mi = march.idx;
    sdl_cursor_state prev;
    long prev_sx = fs ? fs->view.scroll_x : 0, prev_sy = fs ? fs->view.scroll_y : 0;
    if (!fs || !fs->opened || !g_active_options.smooth_motion) {
        if (hud->march_interp_active || flash.active) realmrun_redraw_mark_all(rd);
        sdl_cancel_march_interp(hud);
        if (fs && fs->opened) {
            sdl_cam_glide_cancel(); sdl_pan_cancel(); zoom.active = flash.active = 0;
            g_stick_mag_active = g_stick_was_active = 0;
        } else sdl_smooth_reset();
        return;
    }
    if (blocked) { sdl_cam_glide_cancel(); sdl_pan_cancel(); zoom.active = 0; g_stick_mag_active = g_stick_was_active = 0; }
    if (march.active) {
        double t = (now - march.start) / march.duration;
        if (blocked || mi < 0 || mi >= REALMRUN_STACK_POOL || fs->session.game.turn != march.turn ||
            !fs->session.game.stacks.stacks[mi].used || fs->session.game.stacks.slot_gen[mi] != march.gen || t >= 1) {
            march_changed = hud->march_interp_active; sdl_cancel_march_interp(hud);
        } else {
            int x = (int)(march.ox * (1-t)), y = (int)(march.oy * (1-t));
            march_changed = !hud->march_interp_active || hud->march_interp_stack != mi || oldox != x || oldoy != y;
            hud->march_interp_active = 1; hud->march_interp_stack = mi; hud->march_interp_ox = x; hud->march_interp_oy = y;
        }
    }
    if (camera.active) {
        double t = SDL_clamp((now-camera.start)/0.15, 0.0, 1.0); if (t >= 1) camera.active = 0;
        t = 1-(1-t)*(1-t)*(1-t);
        int x = camera.x + (int)((camera.tx-camera.x)*t), y = camera.y + (int)((camera.ty-camera.y)*t);
        if (x != fs->view.scroll_x || y != fs->view.scroll_y) { realmrun_frontend_session_scroll(fs, x-(int)fs->view.scroll_x, y-(int)fs->view.scroll_y); camera_changed = 1; }
    }
    if (g_pan_inertia_active) {
        double dt = SDL_clamp(now-pan_last, 0.0, 0.05); pan_last = now;
        pan_x += pan_vx * (float)dt; pan_y += pan_vy * (float)dt;
        int dx = (int)pan_x, dy = (int)pan_y; pan_x -= dx; pan_y -= dy;
        if (dx || dy) { long x = fs->view.scroll_x, y = fs->view.scroll_y; realmrun_frontend_session_scroll(fs, dx, dy);
            if (x == fs->view.scroll_x && y == fs->view.scroll_y) sdl_pan_cancel(); else camera_changed = 1; }
        float decay = powf(0.86f, (float)dt / 0.016f); pan_vx *= decay; pan_vy *= decay;
        if (fabsf(pan_vx) < 30 && fabsf(pan_vy) < 30) sdl_pan_cancel();
    }
    if (zoom.active) {
        double t = SDL_clamp((now-zoom.start)/0.11, 0.0, 1.0); if (t >= 1) zoom.active = 0;
        t = 1-(1-t)*(1-t)*(1-t);
        int64_t tp = (int64_t)llround((double)zoom.from + (double)(zoom.target - zoom.from)*t);
        if (tp < SDL_ZOOM_MIN_TP) tp = SDL_ZOOM_MIN_TP;
        if (tp > SDL_ZOOM_MAX_TP) tp = SDL_ZOOM_MAX_TP;
        if ((unsigned)tp != fs->view.tile_px) {
            realmrun_map_view_set_zoom(&fs->view, fs->scene.map, (unsigned)tp);
            double x = zoom.wx * (double)tp - (double)(zoom.ax - zoom.mdx);
            double y = zoom.wy * (double)tp - (double)(zoom.ay - zoom.mdy);
            int64_t max_x = (int64_t)fs->scene.map->width * tp;
            int64_t max_y = (int64_t)fs->scene.map->height * tp;
            fs->view.scroll_x = (long)llround(SDL_clamp(x, 0.0, (double)max_x));
            fs->view.scroll_y = (long)llround(SDL_clamp(y, 0.0, (double)max_y));
            realmrun_map_view_clamp(&fs->view, fs->scene.map); fs->view.dirty = 1; camera_changed = 1;
        }
    }
    if (!blocked && sdl_left_stick_deflected(NULL, NULL)) { g_stick_was_active = 1; g_stick_mag_active = 0; }
    else if (!blocked && g_stick_was_active) {
        g_stick_was_active = 0; int tp = fs->view.tile_px ? (int)fs->view.tile_px : 48;
        if (g_cursor_x >= mdx && g_cursor_x < mdx+vw && g_cursor_y >= mdy && g_cursor_y < mdy+vh && vw > 0 && vh > 0) {
            int x = ((g_cursor_x-mdx+(int)fs->view.scroll_x)/tp)*tp+tp/2-(int)fs->view.scroll_x+mdx;
            int y = ((g_cursor_y-mdy+(int)fs->view.scroll_y)/tp)*tp+tp/2-(int)fs->view.scroll_y+mdy;
            stick.x = g_cursor_fx; stick.y = g_cursor_fy; stick.tx = (float)SDL_clamp(x, mdx, mdx+vw-1); stick.ty = (float)SDL_clamp(y, mdy, mdy+vh-1); stick.start = now; g_stick_mag_active = 1;
        }
    }
    if (g_stick_mag_active) {
        double t = SDL_clamp((now-stick.start)/0.08, 0.0, 1.0); if (t >= 1) g_stick_mag_active = 0; t = 1-(1-t)*(1-t);
        g_cursor_fx = stick.x + (float)((stick.tx-stick.x)*t); g_cursor_fy = stick.y + (float)((stick.ty-stick.y)*t);
        int x = (int)g_cursor_fx, y = (int)g_cursor_fy;
        if (x != g_cursor_x || y != g_cursor_y) {
            if (!camera_changed) {
                prev = sdl_cursor_snapshot(hud, fs);
                prev.sx = prev_sx; prev.sy = prev_sy;
            }
            g_cursor_x = hud->cursor_x = x; g_cursor_y = hud->cursor_y = y; cursor_changed = 1;
        }
    }
    if (camera_changed) realmrun_redraw_mark_all(rd);
    else if (march_changed) {
        if (!fb || mi < 0 || mi >= REALMRUN_STACK_POOL || !fs->session.game.stacks.stacks[mi].used || fs->session.game.stacks.slot_gen[mi] != march.gen) realmrun_redraw_mark_all(rd);
        else {
            const realmrun_stack *st = &fs->session.game.stacks.stacks[mi]; int tp = (int)fs->view.tile_px, pad = tp+24;
            int x = mdx + st->x * tp - (int)fs->view.scroll_x, y = mdy + st->y * tp - (int)fs->view.scroll_y;
            int nx = hud->march_interp_active ? hud->march_interp_ox : 0, ny = hud->march_interp_active ? hud->march_interp_oy : 0;
            int l = SDL_max(0, x + SDL_min(oldox, nx) - pad), top = SDL_max(0, y + SDL_min(oldoy, ny) - pad);
            int right = SDL_min(fb->w, x + SDL_max(oldox, nx) + tp + pad), bottom = SDL_min(fb->h, y + SDL_max(oldoy, ny) + tp + pad);
            if (right > l && bottom > top) realmrun_redraw_mark_rect(rd, l, top, right-l, bottom-top);
        }
    }
    if (cursor_changed && !camera_changed) sdl_cursor_damage(rd, hud, fs, fb, prev, 0, use_gpu_cursor, can_cursor_only, cursor_only_dirty);
    if (flash.active) {
        if (now-flash.start >= 0.18) flash.active = 0;
        if (use_gpu_cursor && can_cursor_only) *cursor_only_dirty = 1; else realmrun_redraw_mark_all(rd);
    }
}
