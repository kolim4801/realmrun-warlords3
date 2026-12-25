/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "hud.h"

#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../core/diplo_bribe.h"
#include "../core/fog.h"
#include "../core/movement.h"
#include "../core/ruin_search.h"
#include "../core/seat_overlay.h"
#include "../core/stack.h"

/* Default provisional side palette-index table (S-M6-05 §2.2 (?)).
 * Side 0 = neutral; sides 1..7 = player sides. */
static const uint8_t REALMRUN_HUD_DEFAULT_SIDE_COLOURS[REALMRUN_GAME_MAX_SIDES] = {
    1, /* side 0: neutral */
    2, /* side 1 */
    3, /* side 2 */
    4, /* side 3 */
    5, /* side 4 */
    6, /* side 5 */
    7, /* side 6 */
    8, /* side 7 */
    9  /* side 8 */
};

typedef struct {
    uint8_t *pixels;
    int w;
    int h;
    int pitch;
} hud_fb;

static int hud_side_idx(int s) { return (s >= 0 && s < REALMRUN_GAME_MAX_SIDES) ? s : 0; }

static int hud_clamp_i(int v, int lo, int hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static void hud_mark_rect(realmrun_hud_view_model *hud, int x, int y, int w, int h)
{
    if (!hud || w <= 0 || h <= 0)
        return;
    int max_w = (hud->redraw && hud->redraw->cfg.fb_w > 0)
                    ? hud->redraw->cfg.fb_w
                    : REALMRUN_HUD_FB_W;
    int max_h = (hud->redraw && hud->redraw->cfg.fb_h > 0)
                    ? hud->redraw->cfg.fb_h
                    : REALMRUN_HUD_FB_H;
    int64_t x1 = (int64_t)x + w;
    int64_t y1 = (int64_t)y + h;
    int x0 = hud_clamp_i(x, 0, max_w);
    int y0 = hud_clamp_i(y, 0, max_h);
    if (x1 > max_w) x1 = max_w;
    if (y1 > max_h) y1 = max_h;
    if (x1 <= x0 || y1 <= y0)
        return;
    int cw = (int)(x1 - x0);
    int ch = (int)(y1 - y0);
    hud->marks++;
    if (hud->redraw)
        realmrun_redraw_mark_rect(hud->redraw, x0, y0, cw, ch);
}

static void hud_clear_spell_target(realmrun_hud_view_model *hud)
{
    if (hud->spell_target_active)
        hud_mark_rect(hud, 0, 0, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H);
    hud->spell_target_active = 0;
    hud->spell_target_idx = 0;
    hud->spell_target_hero_id = -1;
    hud->spell_target_name[0] = '\0';
    hud->spell_target_error[0] = '\0';
}

static void hud_mark_modal_rect(realmrun_hud_view_model *hud,
                                int x, int y, int w, int h)
{
    if (hud && ((hud->dlg_abil_art && hud->dlg_abil_art->pixels) ||
                (hud->dlg_deth_art && hud->dlg_deth_art->pixels))) {
        int x0 = x < REALMRUN_HUD_DLG_ABIL_X ? x : REALMRUN_HUD_DLG_ABIL_X;
        int y0 = y < REALMRUN_HUD_DLG_ABIL_Y ? y : REALMRUN_HUD_DLG_ABIL_Y;
        int r0 = x + w;
        int r1 = REALMRUN_HUD_DLG_ABIL_X + REALMRUN_HUD_DLG_ABIL_W;
        int b0 = y + h;
        int b1 = REALMRUN_HUD_DLG_ABIL_Y + REALMRUN_HUD_DLG_ABIL_H;
        int x1 = r0 > r1 ? r0 : r1;
        int y1 = b0 > b1 ? b0 : b1;
        hud_mark_rect(hud, x0, y0, x1 - x0, y1 - y0);
        return;
    }
    if (hud && ((hud->dlg_smal_art && hud->dlg_smal_art->pixels) ||
                (hud->dlg_hinf_art && hud->dlg_hinf_art->pixels) ||
                (hud->dlg_ipop_art && hud->dlg_ipop_art->pixels))) {
        int x0 = x < 70 ? x : 70;
        int y0 = y < 104 ? y : 104;
        int r0 = x + w;
        int r1 = 70 + 386;
        int b0 = y + h;
        int b1 = 104 + 304;
        int x1 = r0 > r1 ? r0 : r1;
        int y1 = b0 > b1 ? b0 : b1;
        hud_mark_rect(hud, x0, y0, x1 - x0, y1 - y0);
        return;
    }
    hud_mark_rect(hud, x, y, w, h);
}

/* Banner-transition dirty rect: the procedural band union the TURN.PCX art
 * bounds (art blitted at the measured fixed origin, recon 2026-11-08), so a
 * D-016 caller repaints everything the banner covered. */
static void hud_mark_turn_banner_rect(realmrun_hud_view_model *hud)
{
    int64_t x0 = REALMRUN_HUD_TURN_BANNER_X;
    int64_t y0 = REALMRUN_HUD_TURN_BANNER_Y;
    int64_t x1 = x0 + REALMRUN_HUD_TURN_BANNER_W;
    int64_t y1 = y0 + REALMRUN_HUD_TURN_BANNER_H;
    if (hud->turn_art) {
        int64_t ax0 = REALMRUN_HUD_TURN_ART_X;
        int64_t ay0 = REALMRUN_HUD_TURN_ART_Y;
        int64_t ax1 = ax0 + hud->turn_art->width;
        int64_t ay1 = ay0 + hud->turn_art->height;
        if (ax0 < x0) x0 = ax0;
        if (ay0 < y0) y0 = ay0;
        if (ax1 > x1) x1 = ax1;
        if (ay1 > y1) y1 = ay1;
    }
    hud_mark_rect(hud, (int)x0, (int)y0, (int)(x1 - x0), (int)(y1 - y0));
}

/* --- static procedural drawing helpers (§2.3, matching seat_overlay.c) --- */

static void hud_fb_fill(const hud_fb *fb, int64_t x, int64_t y,
                        int w, int h, uint8_t idx)
{
    if (!fb || !fb->pixels || w <= 0 || h <= 0)
        return;
    int x0 = (int)(x < 0 ? 0 : x > fb->w ? fb->w : x);
    int y0 = (int)(y < 0 ? 0 : y > fb->h ? fb->h : y);
    int64_t right = x + w;
    int64_t bottom = y + h;
    int x1 = (int)(right < 0 ? 0 : right > fb->w ? fb->w : right);
    int y1 = (int)(bottom < 0 ? 0 : bottom > fb->h ? fb->h : bottom);
    for (int yy = y0; yy < y1; yy++) {
        uint8_t *row = fb->pixels + (size_t)yy * (size_t)fb->pitch;
        for (int xx = x0; xx < x1; xx++)
            row[xx] = idx;
    }
}

/* Clipped 8bpp blit with the same int64-clamp conventions as hud_fb_fill:
 * `src` is w x h row-major at `src_pitch`; a non-NULL `lut` maps each source
 * index through a 256-entry lookup (TURN.PCX art -> session palette index,
 * recon 2026-11-08), otherwise raw indexes are copied. */
static void hud_fb_blit(const hud_fb *fb, int64_t x, int64_t y, int w, int h,
                        const uint8_t *src, int src_pitch, const uint8_t *lut)
{
    if (!fb || !fb->pixels || !src || w <= 0 || h <= 0 || src_pitch < w)
        return;
    int x0 = (int)(x < 0 ? 0 : x > fb->w ? fb->w : x);
    int y0 = (int)(y < 0 ? 0 : y > fb->h ? fb->h : y);
    int64_t right = x + w;
    int64_t bottom = y + h;
    int x1 = (int)(right < 0 ? 0 : right > fb->w ? fb->w : right);
    int y1 = (int)(bottom < 0 ? 0 : bottom > fb->h ? fb->h : bottom);
    for (int yy = y0; yy < y1; yy++) {
        const uint8_t *srow = src + (size_t)(yy - (int)y) * (size_t)src_pitch +
                              (size_t)(x0 - (int)x);
        uint8_t *row = fb->pixels + (size_t)yy * (size_t)fb->pitch;
        for (int xx = x0; xx < x1; xx++)
            row[xx] = lut ? lut[srow[xx - x0]] : srow[xx - x0];
    }
}

static void hud_fb_blit_sub(const hud_fb *fb, int dst_x, int dst_y,
                            const realmrun_pcx *pcx,
                            int src_x, int src_y, int src_w, int src_h,
                            const uint8_t *lut, const uint8_t *key)
{
    if (!fb || !fb->pixels || !pcx || !pcx->pixels || src_w <= 0 || src_h <= 0)
        return;
    if (src_x < 0 || src_y < 0 ||
        src_x + src_w > (int)pcx->width ||
        src_y + src_h > (int)pcx->height)
        return;
    for (int ry = 0; ry < src_h; ry++) {
        int dy = dst_y + ry;
        if (dy < 0 || dy >= fb->h) continue;
        const uint8_t *srow = pcx->pixels + (size_t)(src_y + ry) * pcx->width + (size_t)src_x;
        uint8_t *drow = fb->pixels + (size_t)dy * (size_t)fb->pitch;
        for (int rx = 0; rx < src_w; rx++) {
            int dx = dst_x + rx;
            if (dx < 0 || dx >= fb->w) continue;
            uint8_t idx = srow[rx];
            if (key && key[idx]) continue;
            drow[dx] = lut ? lut[idx] : idx;
        }
    }
}

static int hud_is_chroma_rgb(int r, int g, int b)
{
    if (r >= 248 && g <= 8 && b >= 248)
        return 1; /* magenta transparency */
    if (r <= 20 && g >= 248 && b <= 20)
        return 1; /* Warlords III neon-green sprite mask */
    return 0;
}

static void hud_build_lut(const uint8_t src_pal[768],
                          const uint8_t dst_pal[768],
                          uint8_t lut[256])
{
    if (!src_pal || !dst_pal) {
        for (int i = 0; i < 256; i++) lut[i] = (uint8_t)i;
        return;
    }
    for (int i = 0; i < 256; i++) {
        int64_t r = src_pal[3 * i + 0];
        int64_t g = src_pal[3 * i + 1];
        int64_t b = src_pal[3 * i + 2];
        int src_chroma = hud_is_chroma_rgb((int)r, (int)g, (int)b);
        int best = 0;
        int64_t best_d = -1;
        for (int j = 0; j < 256; j++) {
            int dr_c = dst_pal[3 * j + 0];
            int dg_c = dst_pal[3 * j + 1];
            int db_c = dst_pal[3 * j + 2];
            if (!src_chroma && j > 0 && hud_is_chroma_rgb(dr_c, dg_c, db_c))
                continue;
            int64_t dr = r - dr_c;
            int64_t dg = g - dg_c;
            int64_t db = b - db_c;
            int64_t d = dr * dr + dg * dg + db * db;
            if (best_d < 0 || d < best_d) {
                best_d = d;
                best = j;
                if (d == 0) break;
            }
        }
        lut[i] = (uint8_t)best;
    }
}

static const uint8_t *hud_get_strat_lut(const realmrun_frontend_session *fs,
                                        uint64_t *out_gen)
{
    static struct {
        int valid;
        uint64_t gen;
        uint8_t src_pal[768], dst_pal[768], lut[256];
    } cache;
    if (!cache.valid || memcmp(cache.src_pal, fs->strat.palette, 768) != 0 ||
        memcmp(cache.dst_pal, fs->palette, 768) != 0) {
        hud_build_lut(fs->strat.palette, fs->palette, cache.lut);
        memcpy(cache.src_pal, fs->strat.palette, 768);
        memcpy(cache.dst_pal, fs->palette, 768);
        cache.valid = 1;
        cache.gen++;
    }
    if (out_gen) *out_gen = cache.gen;
    return cache.lut;
}

static void hud_build_key(const uint8_t src_pal[768],
                          int zero_transparent, int extra_idx,
                          uint8_t key[256])
{
    memset(key, 0, 256);
    if (zero_transparent) key[0] = 1;
    if (extra_idx >= 0 && extra_idx < 256) key[extra_idx] = 1;
    if (!src_pal) return;
    for (int i = 0; i < 256; i++) {
        int r = src_pal[3 * i + 0];
        int g = src_pal[3 * i + 1];
        int b = src_pal[3 * i + 2];
        if (hud_is_chroma_rgb(r, g, b))
            key[i] = 1;
    }
}

static uint8_t hud_nearest_rgb(const uint8_t pal[768], int r, int g, int b, uint8_t fallback)
{
    if (!pal) return fallback;
    int best = 0;
    int best_d = 0x7fffffff;
    for (int i = 0; i < 256; i++) {
        int pr = (int)pal[3 * i + 0];
        int pg = (int)pal[3 * i + 1];
        int pb = (int)pal[3 * i + 2];
        if (i > 0 && hud_is_chroma_rgb(pr, pg, pb))
            continue;
        int dr = r - pr;
        int dg = g - pg;
        int db = b - pb;
        int d = dr * dr + dg * dg + db * db;
        if (d < best_d) {
            best_d = d;
            best = i;
        }
    }
    return (uint8_t)best;
}

static void hud_fb_px(const hud_fb *fb, int64_t x, int64_t y, uint8_t idx)
{
    if (!fb || !fb->pixels || x < 0 || y < 0 || x >= fb->w || y >= fb->h)
        return;
    fb->pixels[(size_t)y * (size_t)fb->pitch + (size_t)x] = idx;
}

static void hud_fb_dashed_line_clipped(const hud_fb *fb, int x0, int y0,
                                       int x1, int y1,
                                       int cx0, int cy0, int cx1, int cy1,
                                       uint8_t idx, int dash_len)
{
    if (cx1 <= cx0 || cy1 <= cy0)
        return;
    int64_t ddx = (int64_t)x1 - x0, ddy = (int64_t)y1 - y0;
    int64_t adx = ddx >= 0 ? ddx : -ddx, ady = ddy >= 0 ? ddy : -ddy;
    int64_t steps = adx > ady ? adx : ady;
    int dash = dash_len > 0 ? dash_len : 1;
    if (steps == 0) {
        if (x0 >= cx0 && x0 < cx1 && y0 >= cy0 && y0 < cy1)
            hud_fb_px(fb, x0, y0, idx);
        return;
    }

    double t0 = 0.0, t1 = 1.0;
    const double p[4] = { -(double)ddx, (double)ddx,
                          -(double)ddy, (double)ddy };
    const double q[4] = { (double)x0 - ((double)cx0 - 0.5),
                          (double)cx1 - 0.5 - (double)x0,
                          (double)y0 - ((double)cy0 - 0.5),
                          (double)cy1 - 0.5 - (double)y0 };
    for (int i = 0; i < 4; i++) {
        if (p[i] == 0.0) {
            if (q[i] < 0.0)
                return;
        } else {
            double t = q[i] / p[i];
            if (p[i] < 0.0) {
                if (t > t1) return;
                if (t > t0) t0 = t;
            } else {
                if (t < t0) return;
                if (t < t1) t1 = t;
            }
        }
    }
    int64_t s0 = (int64_t)(t0 * (double)steps) - 1;
    if (s0 < 0) s0 = 0;
    int64_t s1 = (int64_t)(t1 * (double)steps) + 2;
    if (s1 > steps) s1 = steps;
    for (int64_t s = s0; s <= s1; s++) {
        if (((s / dash) & 1) != 0)
            continue;
        long double fx = ((long double)ddx * (long double)s) / (long double)steps;
        long double fy = ((long double)ddy * (long double)s) / (long double)steps;
        int64_t px = (int64_t)x0 + (int64_t)(fx >= 0.0L ? fx + 0.5L : fx - 0.5L);
        int64_t py = (int64_t)y0 + (int64_t)(fy >= 0.0L ? fy + 0.5L : fy - 0.5L);
        if (px >= cx0 && px < cx1 && py >= cy0 && py < cy1)
            hud_fb_px(fb, px, py, idx);
    }
}

static void hud_fb_frame(const hud_fb *fb, int64_t x, int64_t y,
                         int w, int h, uint8_t idx)
{
    if (w <= 0 || h <= 0)
        return;
    hud_fb_fill(fb, x, y, w, 1, idx);
    hud_fb_fill(fb, x, y + h - 1, w, 1, idx);
    hud_fb_fill(fb, x, y, 1, h, idx);
    hud_fb_fill(fb, x + w - 1, y, 1, h, idx);
}

static void hud_draw_icon(const hud_fb *fb, int64_t bx, int64_t by, int bs,
                          int shape, uint8_t idx)
{
    if (bs < 3)
        return;
    int64_t cx = bx + bs / 2;
    int64_t cy = by + bs / 2;
    int r = bs / 2 - 1;
    if (r < 1) r = 1;

    int s_mod = shape >= 0 ? (shape % REALMRUN_OVERLAY_ICONS) : 0;
    for (int yy = -r; yy <= r; yy++) {
        for (int xx = -r; xx <= r; xx++) {
            int ax = xx < 0 ? -xx : xx;
            int ay = yy < 0 ? -yy : yy;
            int on = 0;
            switch (s_mod) {
            case 0: on = 1; break;                          /* square (filled) */
            case 1: on = ax <= (yy + r) / 2; break;         /* triangle up */
            case 2: on = (ax + ay) <= r; break;             /* diamond */
            case 3: on = (xx * xx + yy * yy) <= r * r; break; /* circle */
            case 4: on = (ax <= r / 3) || (ay <= r / 3); break; /* plus */
            case 5: on = (ax - ay <= 1 && ay - ax <= 1); break; /* X */
            default: on = 1; break;
            }
            if (on)
                hud_fb_px(fb, cx + xx, cy + yy, idx);
        }
    }
}

static void hud_draw_pips(const hud_fb *fb, int64_t x, int64_t y, int w,
                          int n, uint8_t idx, uint8_t backing)
{
    if (w < n || n < 1)
        return;
    int pip = w >= n * 4 - 2 ? 2 : 1;
    int gap = pip == 2 ? 2 : 0;
    int step = pip + gap;
    int total = n * step - gap;
    int64_t sx = x + (w - total) / 2;
    hud_fb_fill(fb, x, y, w, pip, backing);
    for (int i = 0; i < n; i++)
        hud_fb_fill(fb, sx + i * step, y, pip, pip, idx);
}

/* --- built-in 5x7 uppercase bitmap font (§2.3, 48 glyphs) ---------------- */

typedef struct {
    char ch;
    uint8_t rows[7];
} hud_glyph;

static const hud_glyph HUD_FONT_5X7[] = {
    { ' ', { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 } },
    /* Digits '0'..'9' */
    { '0', { 0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E } },
    { '1', { 0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E } },
    { '2', { 0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F } },
    { '3', { 0x1F, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0E } },
    { '4', { 0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02 } },
    { '5', { 0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E } },
    { '6', { 0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E } },
    { '7', { 0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08 } },
    { '8', { 0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E } },
    { '9', { 0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C } },
    /* Uppercase ASCII 'A'..'Z' */
    { 'A', { 0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11 } },
    { 'B', { 0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E } },
    { 'C', { 0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E } },
    { 'D', { 0x1C, 0x12, 0x11, 0x11, 0x11, 0x12, 0x1C } },
    { 'E', { 0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F } },
    { 'F', { 0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10 } },
    { 'G', { 0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0F } },
    { 'H', { 0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11 } },
    { 'I', { 0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E } },
    { 'J', { 0x07, 0x02, 0x02, 0x02, 0x02, 0x12, 0x0C } },
    { 'K', { 0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11 } },
    { 'L', { 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F } },
    { 'M', { 0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11 } },
    { 'N', { 0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11 } },
    { 'O', { 0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E } },
    { 'P', { 0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10 } },
    { 'Q', { 0x0E, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0D } },
    { 'R', { 0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11 } },
    { 'S', { 0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E } },
    { 'T', { 0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04 } },
    { 'U', { 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E } },
    { 'V', { 0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04 } },
    { 'W', { 0x11, 0x11, 0x11, 0x15, 0x15, 0x1B, 0x11 } },
    { 'X', { 0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11 } },
    { 'Y', { 0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04 } },
    { 'Z', { 0x1F, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F } },
    /* Punctuation (11) */
    { ':', { 0x00, 0x04, 0x04, 0x00, 0x04, 0x04, 0x00 } },
    { '.', { 0x00, 0x00, 0x00, 0x00, 0x00, 0x0C, 0x0C } },
    { '(', { 0x02, 0x04, 0x08, 0x08, 0x08, 0x04, 0x02 } },
    { ')', { 0x08, 0x04, 0x02, 0x02, 0x02, 0x04, 0x08 } },
    { '[', { 0x0E, 0x08, 0x08, 0x08, 0x08, 0x08, 0x0E } },
    { ']', { 0x0E, 0x02, 0x02, 0x02, 0x02, 0x02, 0x0E } },
    { '!', { 0x04, 0x04, 0x04, 0x04, 0x04, 0x00, 0x04 } },
    { '?', { 0x0E, 0x11, 0x01, 0x02, 0x04, 0x00, 0x04 } },
    { '-', { 0x00, 0x00, 0x00, 0x1F, 0x00, 0x00, 0x00 } },
    { '+', { 0x00, 0x04, 0x04, 0x1F, 0x04, 0x04, 0x00 } },
    { '/', { 0x01, 0x01, 0x02, 0x04, 0x08, 0x10, 0x10 } },
    { ',', { 0x00, 0x00, 0x00, 0x00, 0x04, 0x04, 0x08 } },
    { '>', { 0x10, 0x08, 0x04, 0x02, 0x04, 0x08, 0x10 } },
    { '<', { 0x02, 0x04, 0x08, 0x10, 0x08, 0x04, 0x02 } },
    { '\'', { 0x04, 0x04, 0x08, 0x00, 0x00, 0x00, 0x00 } },
    { '"',  { 0x0A, 0x0A, 0x00, 0x00, 0x00, 0x00, 0x00 } },
    { '%',  { 0x18, 0x19, 0x02, 0x04, 0x08, 0x13, 0x03 } },
    { '&',  { 0x08, 0x14, 0x14, 0x08, 0x15, 0x12, 0x0D } },
    { '*',  { 0x00, 0x04, 0x15, 0x0E, 0x15, 0x04, 0x00 } },
    { ';',  { 0x00, 0x04, 0x00, 0x04, 0x04, 0x08, 0x00 } },
    { '=',  { 0x00, 0x00, 0x1F, 0x00, 0x1F, 0x00, 0x00 } },
    { '_',  { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1F } },
    { '^',  { 0x04, 0x0A, 0x11, 0x00, 0x00, 0x00, 0x00 } },
    { '|',  { 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04 } },
    /* Lowercase ASCII 'a'..'z' (5x7 readable fallback) */
    { 'a',  { 0x00, 0x00, 0x0E, 0x01, 0x0F, 0x11, 0x0F } },
    { 'b',  { 0x10, 0x10, 0x1E, 0x11, 0x11, 0x11, 0x1E } },
    { 'c',  { 0x00, 0x00, 0x0E, 0x10, 0x10, 0x11, 0x0E } },
    { 'd',  { 0x01, 0x01, 0x0F, 0x11, 0x11, 0x11, 0x0F } },
    { 'e',  { 0x00, 0x00, 0x0E, 0x11, 0x1F, 0x10, 0x0E } },
    { 'f',  { 0x06, 0x08, 0x1E, 0x08, 0x08, 0x08, 0x08 } },
    { 'g',  { 0x00, 0x0F, 0x11, 0x11, 0x0F, 0x01, 0x0E } },
    { 'h',  { 0x10, 0x10, 0x1E, 0x11, 0x11, 0x11, 0x11 } },
    { 'i',  { 0x04, 0x00, 0x0C, 0x04, 0x04, 0x04, 0x0E } },
    { 'j',  { 0x02, 0x00, 0x06, 0x02, 0x02, 0x12, 0x0C } },
    { 'k',  { 0x10, 0x10, 0x12, 0x14, 0x18, 0x14, 0x12 } },
    { 'l',  { 0x0C, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E } },
    { 'm',  { 0x00, 0x00, 0x1A, 0x15, 0x15, 0x11, 0x11 } },
    { 'n',  { 0x00, 0x00, 0x1E, 0x11, 0x11, 0x11, 0x11 } },
    { 'o',  { 0x00, 0x00, 0x0E, 0x11, 0x11, 0x11, 0x0E } },
    { 'p',  { 0x00, 0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10 } },
    { 'q',  { 0x00, 0x0F, 0x11, 0x11, 0x0F, 0x01, 0x01 } },
    { 'r',  { 0x00, 0x00, 0x16, 0x19, 0x10, 0x10, 0x10 } },
    { 's',  { 0x00, 0x00, 0x0F, 0x10, 0x0E, 0x01, 0x1E } },
    { 't',  { 0x08, 0x08, 0x1E, 0x08, 0x08, 0x09, 0x06 } },
    { 'u',  { 0x00, 0x00, 0x11, 0x11, 0x11, 0x13, 0x0D } },
    { 'v',  { 0x00, 0x00, 0x11, 0x11, 0x11, 0x0A, 0x04 } },
    { 'w',  { 0x00, 0x00, 0x11, 0x11, 0x15, 0x15, 0x0A } },
    { 'x',  { 0x00, 0x00, 0x11, 0x0A, 0x04, 0x0A, 0x11 } },
    { 'y',  { 0x00, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C } },
    { 'z',  { 0x00, 0x00, 0x1F, 0x02, 0x04, 0x08, 0x1F } }
};

static const uint8_t *hud_lookup_glyph(char c)
{
    for (size_t i = 0; i < sizeof(HUD_FONT_5X7) / sizeof(HUD_FONT_5X7[0]); i++) {
        if (HUD_FONT_5X7[i].ch == c)
            return HUD_FONT_5X7[i].rows;
    }
    return HUD_FONT_5X7[0].rows; /* fallback to space */
}

static void hud_draw_text(const hud_fb *fb, int x, int y, const char *str, uint8_t idx)
{
    if (!fb || !str)
        return;
    int cx = x;
    for (const char *p = str; *p != '\0'; p++) {
        const uint8_t *rows = hud_lookup_glyph(*p);
        for (int ry = 0; ry < 7; ry++) {
            uint8_t row_bits = rows[ry];
            if (!row_bits)
                continue;
            for (int rx = 0; rx < 5; rx++) {
                if ((row_bits >> (4 - rx)) & 1u)
                    hud_fb_px(fb, cx + rx, y + ry, idx);
            }
        }
        cx += 6;
    }
}

static void hud_draw_text_ex(const realmrun_hud_view_model *hud,
                             const hud_fb *fb, int x, int y,
                             const char *str, uint8_t idx, int shadow_idx,
                             realmrun_text_style style,
                             realmrun_text_align align)
{
    if (!fb || !fb->pixels || !str || !*str)
        return;
    if (hud && hud->text_ren && hud->text_ren->draw_text) {
        hud->text_ren->draw_text(hud->text_ren->ctx, fb->pixels,
                                 fb->w, fb->h, fb->pitch, x, y,
                                 str, idx, shadow_idx, style, align);
        return;
    }
    int tw = (int)strlen(str) * 6;
    if (tw > 0) tw--;
    int sx = (align == REALMRUN_TEXT_ALIGN_CENTER) ? (x - tw / 2)
           : (align == REALMRUN_TEXT_ALIGN_RIGHT)  ? (x - tw)
                                                   : x;
    if (shadow_idx >= 0)
        hud_draw_text(fb, sx + 1, y + 1, str, (uint8_t)shadow_idx);
    hud_draw_text(fb, sx, y, str, idx);
}

/* --- helpers for diplomacy peace offer queueing (§4.2) ------------------- */

static int hud_find_next_incoming_peace(const realmrun_hud_view_model *hud,
                                        const realmrun_frontend_session *fs,
                                        int current_side,
                                        int after_side)
{
    if (!hud || !fs || !fs->opened || fs->opt_diplomacy_off)
        return -1;
    const realmrun_game *g = &fs->session.game;
    if (current_side < 1 || current_side >= g->side_count ||
        current_side >= REALMRUN_GAME_MAX_SIDES)
        return -1;
    int start = after_side < 1 ? 1 : after_side + 1;
    for (int s = start; s < g->side_count && s < REALMRUN_GAME_MAX_SIDES; s++) {
        if (s == current_side)
            continue;
        if (g->sides[s].active == 0)
            continue;
        if ((hud->declined_peace_mask & (uint16_t)(1u << (unsigned)s)) != 0)
            continue;
        if (realmrun_diplo_peace_offer_pending(&fs->session.diplomacy, s, current_side) != 0)
            return s;
    }
    return -1;
}

static int hud_compute_peace_pending(const realmrun_hud_view_model *hud,
                                     const realmrun_frontend_session *fs,
                                     int current_side)
{
    return hud_find_next_incoming_peace(hud, fs, current_side, 0) >= 1 ? 1 : 0;
}

/* --- public API implementation ------------------------------------------- */

void realmrun_hud_init(realmrun_hud_view_model *hud, const realmrun_hud_config *cfg)
{
    if (!hud)
        return;
    memset(hud, 0, sizeof(*hud));
    hud->spell_target_hero_id = -1;
    hud->current_side = -1;
    hud->selected_stack_index = -1;
    hud->sidebar_unit_sel_mask = 0xFFu;
    hud->ink = 255;
    hud->bg = 0;
    hud->frame = 0;
    memcpy(hud->side_colour, REALMRUN_HUD_DEFAULT_SIDE_COLOURS, sizeof(hud->side_colour));

    if (cfg) {
        hud->ink = cfg->ink;
        hud->bg = cfg->bg;
        hud->frame = cfg->frame;
        hud->map_dst_x = cfg->map_dst_x;
        hud->map_dst_y = cfg->map_dst_y;
        hud->redraw = cfg->redraw;
        hud->text_ren = cfg->text_ren;
        hud->campaign_chapter = cfg->campaign_chapter;
        hud->options_ptr = cfg->options;

        int all_zero = 1;
        for (int i = 0; i < REALMRUN_GAME_MAX_SIDES; i++) {
            if (cfg->side_colour[i] != 0) {
                all_zero = 0;
                break;
            }
        }
        if (!all_zero)
            memcpy(hud->side_colour, cfg->side_colour, sizeof(hud->side_colour));
    }

    /* TURN.PCX banner art (recon 2026-11-08): deterministic nearest-index LUT
     * from the art's own RGB palette into the session palette (squared RGB
     * distance, ties resolved to the lowest session index). Without a session
     * palette the banner blit copies raw art indexes. */
    hud->turn_art = NULL;
    hud->turn_art_mapped = 0;
    memset(hud->turn_art_key, 0, sizeof(hud->turn_art_key));
    if (cfg && cfg->turn_art) {
        hud->turn_art = cfg->turn_art;
        const realmrun_pcx *art = cfg->turn_art;
        int full_turn_art = (art->width >= 300 && art->height >= 200);
        if (full_turn_art) {
            int cidx = (art->pixels) ? (int)art->pixels[0] : 11;
            hud_build_key(art->palette, 0, cidx, hud->turn_art_key);
        }
        if (cfg->session_palette) {
            hud->turn_art_mapped = 1;
            const uint8_t *spal = cfg->session_palette;
            if (full_turn_art) {
                hud_build_lut(art->palette, spal, hud->turn_art_lut);
            } else {
                for (int i = 0; i < 256; i++) {
                    int64_t r = art->palette[3 * i + 0];
                    int64_t g = art->palette[3 * i + 1];
                    int64_t b = art->palette[3 * i + 2];
                    int best = 0;
                    int64_t best_d = -1;
                    for (int j = 0; j < 256; j++) {
                        int64_t dr = r - spal[3 * j + 0];
                        int64_t dg = g - spal[3 * j + 1];
                        int64_t db = b - spal[3 * j + 2];
                        int64_t d = dr * dr + dg * dg + db * db;
                        if (best_d < 0 || d < best_d) {
                            best_d = d;
                            best = j;
                        }
                    }
                    hud->turn_art_lut[i] = (uint8_t)best;
                }
            }
        }
    }

    if (hud->ink == hud->bg) {
        if (hud->bg == 0)
            hud->ink = 255;
        else
            hud->bg = (uint8_t)(hud->ink ^ 255u);
    }
    if (hud->ink == hud->frame)
        hud->frame = (uint8_t)(hud->ink ^ 255u);

    hud->green_idx      = hud_nearest_rgb(cfg ? cfg->session_palette : NULL, 0, 220, 0, hud->ink);
    hud->gold_idx       = hud_nearest_rgb(cfg ? cfg->session_palette : NULL, 255, 220, 100, hud->ink);
    hud->dark_idx       = hud_nearest_rgb(cfg ? cfg->session_palette : NULL, 10, 10, 18, hud->bg);
    hud->white_idx      = hud_nearest_rgb(cfg ? cfg->session_palette : NULL, 240, 240, 248, hud->ink);
    hud->grey_idx       = hud_nearest_rgb(cfg ? cfg->session_palette : NULL, 136, 136, 148, hud->frame);
    hud->scroll_ink_idx = hud_nearest_rgb(cfg ? cfg->session_palette : NULL, 28, 16, 6, hud->bg);
    realmrun_options_default(&hud->options_buf);
    if (hud->options_ptr)
        realmrun_options_clamp(hud->options_ptr);
    memset(hud->stack_dir, 4, sizeof(hud->stack_dir));   /* default facing South (front) */
    memset(hud->stack_anim, 3, sizeof(hud->stack_anim)); /* default standing frame (row 3) */
    for (int i = 0; i < REALMRUN_GAME_MAX_SIDES; i++)
        hud->side_shield_slot[i] = (uint8_t)(i > 0 ? (i - 1) : 8);

    if (cfg) {
        const uint8_t *spal = cfg->session_palette;
        int any_slot = 0;
        for (int i = 0; i < REALMRUN_GAME_MAX_SIDES; i++)
            if (cfg->side_shield_slot[i] != 0) any_slot = 1;
        if (any_slot)
            memcpy(hud->side_shield_slot, cfg->side_shield_slot, sizeof(hud->side_shield_slot));

        if (cfg->mainscr_art) {
            hud->mainscr_art = cfg->mainscr_art;
            hud_build_lut(cfg->mainscr_art->palette, spal, hud->mainscr_lut);
        }
        if (cfg->bord_t_art) {
            hud->bord_t_art = cfg->bord_t_art;
            hud_build_lut(cfg->bord_t_art->palette, spal, hud->bord_t_lut);
            hud_build_key(cfg->bord_t_art->palette, 0, 11, hud->bord_t_key);
        }
        if (cfg->bord_b_art) {
            hud->bord_b_art = cfg->bord_b_art;
            hud_build_lut(cfg->bord_b_art->palette, spal, hud->bord_b_lut);
            hud_build_key(cfg->bord_b_art->palette, 0, 11, hud->bord_b_key);
        }
        if (cfg->bord_l_art) {
            hud->bord_l_art = cfg->bord_l_art;
            hud_build_lut(cfg->bord_l_art->palette, spal, hud->bord_l_lut);
            hud_build_key(cfg->bord_l_art->palette, 0, 11, hud->bord_l_key);
        }
        if (cfg->bord_r_art) {
            hud->bord_r_art = cfg->bord_r_art;
            hud_build_lut(cfg->bord_r_art->palette, spal, hud->bord_r_lut);
            hud_build_key(cfg->bord_r_art->palette, 0, 11, hud->bord_r_key);
        }
        if (cfg->progress_art) {
            hud->progress_art = cfg->progress_art;
            hud_build_lut(cfg->progress_art->palette, spal, hud->progress_lut);
            int gidx = cfg->progress_art->pixels ? cfg->progress_art->pixels[0] : -1;
            hud_build_key(cfg->progress_art->palette, 1, gidx, hud->progress_key);
        }
        if (cfg->shield_art) {
            hud->shield_art = cfg->shield_art;
            hud_build_lut(cfg->shield_art->palette, spal, hud->shield_lut);
            int gidx = cfg->shield_art->pixels ? cfg->shield_art->pixels[0] : 101;
            hud_build_key(cfg->shield_art->palette, 1, gidx, hud->shield_key);
        }
        if (cfg->but_main_art) {
            hud->but_main_art = cfg->but_main_art;
            hud_build_lut(cfg->but_main_art->palette, spal, hud->but_main_lut);
            hud_build_key(cfg->but_main_art->palette, 0, -1, hud->but_main_key);
        }
        if (cfg->mvarrow_art) {
            hud->mvarrow_art = cfg->mvarrow_art;
            hud_build_lut(cfg->mvarrow_art->palette, spal, hud->mvarrow_lut);
            hud_build_key(cfg->mvarrow_art->palette, 0, 11, hud->mvarrow_key);
        }
        if (cfg->cursors_art) {
            hud->cursors_art = cfg->cursors_art;
            hud_build_lut(cfg->cursors_art->palette, spal, hud->cursors_lut);
            hud_build_key(cfg->cursors_art->palette, 0, 11, hud->cursors_key);
        }
        if (cfg->hidden_art) {
            hud->hidden_art = cfg->hidden_art;
            hud_build_lut(cfg->hidden_art->palette, spal, hud->hidden_lut);
            memset(hud->hidden_key, 0, sizeof(hud->hidden_key));
            for (int ki = 0; ki < 256; ki++) {
                uint8_t mr = cfg->hidden_art->palette[3 * ki + 0];
                uint8_t mg = cfg->hidden_art->palette[3 * ki + 1];
                uint8_t mb = cfg->hidden_art->palette[3 * ki + 2];
                if (mr > 200 && mg < 40 && mb > 200)
                    hud->hidden_key[ki] = 1u;
            }
        }
        if (cfg->dlg_smal_art) {
            hud->dlg_smal_art = cfg->dlg_smal_art;
            hud_build_lut(cfg->dlg_smal_art->palette, spal, hud->dlg_smal_lut);
            int cidx = cfg->dlg_smal_art->pixels ? cfg->dlg_smal_art->pixels[0] : 11;
            hud_build_key(cfg->dlg_smal_art->palette, 0, cidx, hud->dlg_smal_key);
        }
        if (cfg->but_med_art) {
            hud->but_med_art = cfg->but_med_art;
            hud_build_lut(cfg->but_med_art->palette, spal, hud->but_med_lut);
            int cidx = cfg->but_med_art->pixels ? cfg->but_med_art->pixels[0] : 11;
            hud_build_key(cfg->but_med_art->palette, 0, cidx, hud->but_med_key);
        }
        if (cfg->but_smal_art) {
            hud->but_smal_art = cfg->but_smal_art;
            hud_build_lut(cfg->but_smal_art->palette, spal, hud->but_smal_lut);
            int cidx = cfg->but_smal_art->pixels ? cfg->but_smal_art->pixels[0] : 11;
            hud_build_key(cfg->but_smal_art->palette, 0, cidx, hud->but_smal_key);
        }
        if (cfg->victory_art) {
            hud->victory_art = cfg->victory_art;
            hud_build_lut(cfg->victory_art->palette, spal, hud->victory_lut);
        }
        if (cfg->bribe_art) {
            hud->bribe_art = cfg->bribe_art;
            hud_build_lut(cfg->bribe_art->palette, spal, hud->bribe_lut);
        }
        if (cfg->sage_art) {
            hud->sage_art = cfg->sage_art;
            hud_build_lut(cfg->sage_art->palette, spal, hud->sage_lut);
        }
        if (cfg->items_art) {
            hud->items_art = cfg->items_art;
            hud_build_lut(cfg->items_art->palette, spal, hud->items_lut);
            int cidx = cfg->items_art->pixels ? cfg->items_art->pixels[0] : 11;
            hud_build_key(cfg->items_art->palette, 0, cidx, hud->items_key);
        }
        if (cfg->dlg_hinf_art) {
            hud->dlg_hinf_art = cfg->dlg_hinf_art;
            hud_build_lut(cfg->dlg_hinf_art->palette, spal, hud->dlg_hinf_lut);
            int cidx = cfg->dlg_hinf_art->pixels ? cfg->dlg_hinf_art->pixels[0] : 11;
            hud_build_key(cfg->dlg_hinf_art->palette, 0, cidx, hud->dlg_hinf_key);
        }
        if (cfg->dlg_ipop_art) {
            hud->dlg_ipop_art = cfg->dlg_ipop_art;
            hud_build_lut(cfg->dlg_ipop_art->palette, spal, hud->dlg_ipop_lut);
            int cidx = cfg->dlg_ipop_art->pixels ? cfg->dlg_ipop_art->pixels[0] : 11;
            hud_build_key(cfg->dlg_ipop_art->palette, 0, cidx, hud->dlg_ipop_key);
        }
        if (cfg->dlg_abil_art) {
            hud->dlg_abil_art = cfg->dlg_abil_art;
            hud_build_lut(cfg->dlg_abil_art->palette, spal, hud->dlg_abil_lut);
            int cidx = cfg->dlg_abil_art->pixels ? cfg->dlg_abil_art->pixels[0] : 11;
            hud_build_key(cfg->dlg_abil_art->palette, 0, cidx, hud->dlg_abil_key);
        }
        if (cfg->dlg_deth_art) {
            hud->dlg_deth_art = cfg->dlg_deth_art;
            hud_build_lut(cfg->dlg_deth_art->palette, spal, hud->dlg_deth_lut);
            int cidx = cfg->dlg_deth_art->pixels ? cfg->dlg_deth_art->pixels[0] : 11;
            hud_build_key(cfg->dlg_deth_art->palette, 0, cidx, hud->dlg_deth_key);
        }
        if (cfg->dlg_big_art) {
            hud->dlg_big_art = cfg->dlg_big_art;
            hud_build_lut(cfg->dlg_big_art->palette, spal, hud->dlg_big_lut);
            int cidx = cfg->dlg_big_art->pixels ? cfg->dlg_big_art->pixels[0] : 11;
            hud_build_key(cfg->dlg_big_art->palette, 0, cidx, hud->dlg_big_key);
        }
        if (cfg->dlg_med_art) {
            hud->dlg_med_art = cfg->dlg_med_art;
            hud_build_lut(cfg->dlg_med_art->palette, spal, hud->dlg_med_lut);
            int cidx = cfg->dlg_med_art->pixels ? cfg->dlg_med_art->pixels[0] : 11;
            hud_build_key(cfg->dlg_med_art->palette, 0, cidx, hud->dlg_med_key);
        }
        if (cfg->butt_std_art) {
            hud->butt_std_art = cfg->butt_std_art;
            hud_build_lut(cfg->butt_std_art->palette, spal, hud->butt_std_lut);
            int cidx = cfg->butt_std_art->pixels ? cfg->butt_std_art->pixels[0] : 0;
            hud_build_key(cfg->butt_std_art->palette, 0, cidx, hud->butt_std_key);
        }
        if (cfg->frame200_art) {
            hud->frame200_art = cfg->frame200_art;
            hud_build_lut(cfg->frame200_art->palette, spal, hud->frame200_lut);
            int cidx = cfg->frame200_art->pixels ? cfg->frame200_art->pixels[0] : 11;
            hud_build_key(cfg->frame200_art->palette, 0, cidx, hud->frame200_key);
        }
        if (cfg->quest_art) {
            hud->quest_art = cfg->quest_art;
            hud_build_lut(cfg->quest_art->palette, spal, hud->quest_lut);
        }
        for (int i = 0; i < 4; i++) {
            const realmrun_pcx *art = cfg->advisor_art[i];
            if (art && art->pixels) {
                hud->advisor_art[i] = art;
                hud_build_lut(art->palette, spal, hud->advisor_lut[i]);
                hud_build_key(art->palette, 0, -1, hud->advisor_key[i]);
            }
        }
        if (cfg->raze_art && cfg->raze_art->pixels) {
            const realmrun_pcx *art = cfg->raze_art;
            hud->raze_art = art;
            hud_build_lut(art->palette, spal, hud->raze_lut);
            hud_build_key(art->palette, 0, art->pixels[0], hud->raze_key);
        }
        for (int hi = 0; hi < REALMRUN_HUD_MAX_HER_ART; hi++) {
            if (cfg->hero_male_art[hi]) {
                hud->hero_male_art[hi] = cfg->hero_male_art[hi];
                hud_build_lut(cfg->hero_male_art[hi]->palette, spal,
                              hud->hero_male_lut[hi]);
                hud_build_key(cfg->hero_male_art[hi]->palette, 0, 14,
                              hud->hero_male_key[hi]);
            }
            if (cfg->hero_female_art[hi]) {
                hud->hero_female_art[hi] = cfg->hero_female_art[hi];
                hud_build_lut(cfg->hero_female_art[hi]->palette, spal,
                              hud->hero_female_lut[hi]);
                hud_build_key(cfg->hero_female_art[hi]->palette, 0, 14,
                              hud->hero_female_key[hi]);
            }
        }
        /* Warlords III master palette 16-shade colour banks per shield slot:
         * 0=White(16), 1=Yellow(128), 2=Orange(80), 3=Red(64),
         * 4=Green(48), 5=Blue(32), 6=Cyan(192), 7=Black(208), 8=Neutral(16). */
        static const uint8_t k_slot_bank_base[9] = {
            16, 128, 80, 64, 48, 32, 192, 208, 16
        };
        if (cfg->ship_art) {
            hud->ship_art = cfg->ship_art;
            hud_build_key(cfg->ship_art->palette, 0, 14, hud->ship_key);
            for (int s = 0; s < REALMRUN_GAME_MAX_SIDES; s++) {
                hud_build_lut(cfg->ship_art->palette, spal, hud->ship_lut[s]);
                if (spal && cfg->ship_art->palette[3 * 32 + 0] == 0 &&
                    cfg->ship_art->palette[3 * 32 + 1] == 0 &&
                    cfg->ship_art->palette[3 * 32 + 2] == 63) {
                    unsigned slot = hud->side_shield_slot[s];
                    if (slot > 8) slot = 8;
                    uint8_t base = k_slot_bank_base[slot];
                    for (int k = 0; k < 16; k++)
                        hud->ship_lut[s][32 + k] = (uint8_t)(base + k);
                }
            }
        }
        for (int s = 0; s < REALMRUN_GAME_MAX_SIDES; s++) {
            if (cfg->unit_art[s]) {
                hud->unit_art[s] = cfg->unit_art[s];
                hud_build_lut(cfg->unit_art[s]->palette, spal, hud->unit_lut[s]);
                hud_build_key(cfg->unit_art[s]->palette, 0, 14, hud->unit_key[s]);
                /* Remap ARMY PCX template team-colour ramp (indices 32..47)
                 * into the side's shield colour bank in the master palette. */
                if (spal && cfg->unit_art[s]->palette[3 * 32 + 0] == 0 &&
                    cfg->unit_art[s]->palette[3 * 32 + 1] == 0 &&
                    cfg->unit_art[s]->palette[3 * 32 + 2] == 63) {
                    unsigned slot = hud->side_shield_slot[s];
                    if (slot > 8) slot = 8;
                    uint8_t base = k_slot_bank_base[slot];
                    for (int k = 0; k < 16; k++)
                        hud->unit_lut[s][32 + k] = (uint8_t)(base + k);
                }
            }
            if (cfg->flag_art[s]) {
                hud->flag_art[s] = cfg->flag_art[s];
                hud_build_lut(cfg->flag_art[s]->palette, spal, hud->flag_lut[s]);
                hud_build_key(cfg->flag_art[s]->palette, 0, 14, hud->flag_key[s]);
            }
        }
        hud->unit_kind_count = cfg->unit_kind_count;
        if (hud->unit_kind_count < 0)
            hud->unit_kind_count = 0;
        if (hud->unit_kind_count > REALMRUN_HUD_MAX_UNIT_KINDS)
            hud->unit_kind_count = REALMRUN_HUD_MAX_UNIT_KINDS;
        hud->unit_kind_lut = cfg->unit_kind_lut;
        hud->unit_kind_key = cfg->unit_kind_key;
        for (int k = 0; k < hud->unit_kind_count; k++) {
            hud->unit_kind_art[k] = cfg->unit_kind_art[k];
            hud->unit_kind_name[k] = cfg->unit_kind_name[k];
            hud->unit_kind_has_fallback_lut[k] = 0u;
            if (spal && cfg->unit_kind_art[k] &&
                !cfg->unit_kind_lut) {
                hud_build_lut(cfg->unit_kind_art[k]->palette, spal,
                              hud->unit_kind_fallback_lut[k]);
                hud->unit_kind_has_fallback_lut[k] = 1u;
            }
            if (cfg->unit_kind_art[k] && !cfg->unit_kind_key)
                hud_build_key(cfg->unit_kind_art[k]->palette, 0, 14,
                              hud->unit_kind_fallback_key[k]);
        }
    }
}

int realmrun_hud_sync(realmrun_hud_view_model *hud, const realmrun_frontend_session *fs)
{
    if (!hud || !fs || !fs->opened)
        return 0;

    const realmrun_game *g = &fs->session.game;
    int turn = g->turn;
    int current_side = g->current;
    int valid_side = (current_side >= 1 && current_side < g->side_count &&
                      current_side < REALMRUN_GAME_MAX_SIDES);
    int32_t gold = valid_side ? g->sides[current_side].treasury : 0;
    int is_ai = valid_side ? (int)((fs->ai_mask >> (unsigned)current_side) & 1u) : 0;

    int strip_changed = 0;
    int modal_changed = 0;

    int session_privacy_or_halted =
        realmrun_frontend_session_banner_up(fs) ||
        realmrun_frontend_session_is_paused(fs) ||
        realmrun_frontend_session_is_defeated(fs);

    /* Reset per-turn decline mask and transient notice on turn/side transition (§4.2). */
    if (!hud->synced || hud->turn != turn || hud->current_side != current_side ||
        session_privacy_or_halted) {
        if (hud->spell_target_active) {
            hud_clear_spell_target(hud);
            hud_mark_rect(hud, 0, 0, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H);
            modal_changed = 1;
        }
        if (!hud->synced || hud->turn != turn || hud->current_side != current_side) {
            hud->declined_peace_mask = 0;
            if (hud->no_war_targets_notice != 0) {
                hud->no_war_targets_notice = 0;
                strip_changed = 1;
            }
            if (hud->no_bribe_notice != 0) {
                hud->no_bribe_notice = 0;
                strip_changed = 1;
            }
            if (hud->no_search_notice != 0) {
                hud->no_search_notice = 0;
                strip_changed = 1;
            }
            if (hud->spell_cast_notice[0] != '\0') {
                hud->spell_cast_notice[0] = '\0';
                strip_changed = 1;
            }
        }
        if (hud->synced && hud->dialog.kind != REALMRUN_HUD_MODAL_NONE) {
            if (hud->dialog.kind == REALMRUN_HUD_MODAL_INCOMING_PEACE) {
                hud_mark_modal_rect(hud, REALMRUN_HUD_INCOMING_MODAL_X, REALMRUN_HUD_INCOMING_MODAL_Y,
                                    REALMRUN_HUD_INCOMING_MODAL_W, REALMRUN_HUD_INCOMING_MODAL_H);
            } else if (hud->dialog.kind == REALMRUN_HUD_MODAL_VICTORY) {
                hud_mark_modal_rect(hud, REALMRUN_HUD_VICTORY_MODAL_X, REALMRUN_HUD_VICTORY_MODAL_Y,
                                    REALMRUN_HUD_VICTORY_MODAL_W, REALMRUN_HUD_VICTORY_MODAL_H);
            } else if (hud->dialog.kind == REALMRUN_HUD_MODAL_OFFER_BRIBE) {
                hud_mark_modal_rect(hud, REALMRUN_HUD_BRIBE_MODAL_X, REALMRUN_HUD_BRIBE_MODAL_Y,
                                    REALMRUN_HUD_BRIBE_MODAL_W, REALMRUN_HUD_BRIBE_MODAL_H);
            } else if (hud->dialog.kind == REALMRUN_HUD_MODAL_SAGE) {
                hud_mark_modal_rect(hud, 130, 80, 380, 310);
            } else if (hud->dialog.kind == REALMRUN_HUD_MODAL_INSPECT) {
                hud_mark_modal_rect(hud, REALMRUN_HUD_DLG_SMAL_X, REALMRUN_HUD_DLG_SMAL_Y,
                                    REALMRUN_HUD_DLG_SMAL_W, REALMRUN_HUD_DLG_SMAL_H);
            } else if (hud->dialog.kind == REALMRUN_HUD_MODAL_HELP) {
                hud_mark_modal_rect(hud, REALMRUN_HUD_DLG_MED_X, REALMRUN_HUD_DLG_MED_Y,
                                    REALMRUN_HUD_DLG_MED_W, REALMRUN_HUD_DLG_MED_H);
            } else if (hud->dialog.kind == REALMRUN_HUD_MODAL_DIPLO ||
                       hud->dialog.kind == REALMRUN_HUD_MODAL_CITY_REPORT ||
                       hud->dialog.kind == REALMRUN_HUD_MODAL_OPTIONS) {
                hud_mark_modal_rect(hud, REALMRUN_HUD_REPORT_MODAL_X, REALMRUN_HUD_REPORT_MODAL_Y,
                                    REALMRUN_HUD_REPORT_MODAL_W, REALMRUN_HUD_REPORT_MODAL_H);
            } else if (hud->dialog.kind == REALMRUN_HUD_MODAL_CITY_OPS) {
                const realmrun_city *cc = realmrun_city_at_const(&g->cities, hud->dialog.city_index);
                int big_city_ops = (hud->dlg_big_art && hud->dlg_big_art->pixels) ||
                                   hud->dialog.city_ops_mode != 0 || (cc && cc->razed);
                if (big_city_ops)
                    hud_mark_modal_rect(hud, REALMRUN_HUD_REPORT_MODAL_X, REALMRUN_HUD_REPORT_MODAL_Y,
                                        REALMRUN_HUD_REPORT_MODAL_W, REALMRUN_HUD_REPORT_MODAL_H);
                else
                    hud_mark_modal_rect(hud, REALMRUN_HUD_DLG_SMAL_X, REALMRUN_HUD_DLG_SMAL_Y,
                                        REALMRUN_HUD_DLG_SMAL_W, REALMRUN_HUD_DLG_SMAL_H);
            } else if (hud->dialog.kind == REALMRUN_HUD_MODAL_HERO_INFO) {
                hud_mark_modal_rect(hud, REALMRUN_HUD_DLG_HINF_X, REALMRUN_HUD_DLG_HINF_Y,
                                    REALMRUN_HUD_DLG_HINF_W, REALMRUN_HUD_DLG_HINF_H);
            } else if (hud->dialog.kind == REALMRUN_HUD_MODAL_HERO_LEVELUP) {
                hud_mark_modal_rect(hud, REALMRUN_HUD_DLG_ABIL_X, REALMRUN_HUD_DLG_ABIL_Y,
                                    REALMRUN_HUD_DLG_ABIL_W, REALMRUN_HUD_DLG_ABIL_H);
            } else if (hud->dialog.kind == REALMRUN_HUD_MODAL_HERO_DEATH) {
                hud_mark_modal_rect(hud, REALMRUN_HUD_DLG_DETH_X, REALMRUN_HUD_DLG_DETH_Y,
                                    REALMRUN_HUD_DLG_DETH_W, REALMRUN_HUD_DLG_DETH_H);
            } else if (hud->dialog.kind == REALMRUN_HUD_MODAL_ITEM_PICKUP) {
                hud_mark_modal_rect(hud, REALMRUN_HUD_DLG_IPOP_X, REALMRUN_HUD_DLG_IPOP_Y,
                                    REALMRUN_HUD_DLG_IPOP_W, REALMRUN_HUD_DLG_IPOP_H);
            } else {
                hud_mark_modal_rect(hud, REALMRUN_HUD_OFFER_MODAL_X, REALMRUN_HUD_OFFER_MODAL_Y,
                                    REALMRUN_HUD_OFFER_MODAL_W, REALMRUN_HUD_OFFER_MODAL_H);
            }
            memset(&hud->dialog, 0, sizeof(hud->dialog));
            hud->dialog.kind = REALMRUN_HUD_MODAL_NONE;
            modal_changed = 1;
        }
    }

    int peace_pending = hud_compute_peace_pending(hud, fs, current_side);

    if (!hud->synced ||
        hud->turn != turn ||
        hud->current_side != current_side ||
        hud->gold != gold ||
        hud->is_ai != is_ai ||
        hud->peace_pending != peace_pending) {
        strip_changed = 1;
    }

    hud->synced = 1;
    hud->turn = turn;
    hud->current_side = current_side;
    hud->gold = gold;
    hud->is_ai = is_ai;
    hud->peace_pending = peace_pending;

    if (strip_changed)
        hud_mark_rect(hud, 0, 0, REALMRUN_HUD_FB_W, REALMRUN_HUD_STRIP_H);

    /* Hand-over banner transitions (raised/dismissed) dirty the banner rect so
     * a D-016 caller repaints exactly the covered region (T-M4-06 slice 2). */
    int banner_changed = 0;
    {
        int banner_up = realmrun_frontend_session_banner_up(fs) ? 1 : 0;
        if (banner_up != hud->banner_up) {
            hud->banner_up = banner_up;
            hud_mark_turn_banner_rect(hud);
            banner_changed = 1;
        }
    }

    /* Auto-open Hero Death, Hero Join Offer, Hero Level-Up, Quest Done, and
     * Incoming Peace modals for human sides (never during privacy hand-over). */
    if (valid_side && !is_ai && !session_privacy_or_halted &&
        hud->dialog.kind == REALMRUN_HUD_MODAL_NONE) {
        int lvl_q = realmrun_frontend_pending_levelup_for_side(fs, current_side);
        int lvl_pending = (lvl_q >= 0) ? 1 : 0;

        if (fs->pending_death_side == current_side) {
            memset(&hud->dialog, 0, sizeof(hud->dialog));
            hud->dialog.kind = REALMRUN_HUD_MODAL_HERO_DEATH;
            hud->dialog.target_side = current_side;
            hud->dialog.selected_button = 0;
            hud_mark_modal_rect(hud, REALMRUN_HUD_DLG_DETH_X, REALMRUN_HUD_DLG_DETH_Y,
                                REALMRUN_HUD_DLG_DETH_W, REALMRUN_HUD_DLG_DETH_H);
            modal_changed = 1;
        } else if (fs->hero_offer.pending && fs->hero_offer.side == current_side) {
            memset(&hud->dialog, 0, sizeof(hud->dialog));
            hud->dialog.kind = REALMRUN_HUD_MODAL_HERO_OFFER;
            hud->dialog.target_side = current_side;
            hud->dialog.selected_button = 0; /* HIRE */
            hud_mark_modal_rect(hud, REALMRUN_HUD_DLG_HINF_X, REALMRUN_HUD_DLG_HINF_Y,
                                REALMRUN_HUD_DLG_HINF_W, REALMRUN_HUD_DLG_HINF_H);
            modal_changed = 1;
        } else if (lvl_pending) {
            const realmrun_hero *lh =
                (lvl_q >= 0 && lvl_q < REALMRUN_FRONTEND_HERO_POOL)
                    ? &fs->hero_pool[lvl_q]
                    : realmrun_frontend_active_hero_const(fs, current_side, NULL, NULL);
            int first_afford = 0;
            int any_afford = 0;
            if (lh && lh->has_class) {
                for (int sl = 0; sl < REALMRUN_HERO_LEVELS; sl++) {
                    uint16_t cost = lh->skill_ap_costs[sl];
                    if (!lh->skill_learned[sl] && cost > 0u && lh->ap >= (int)cost &&
                        lh->class_skills[sl].effect_code != 0) {
                        first_afford = sl;
                        any_afford = 1;
                        break;
                    }
                }
            }
            memset(&hud->dialog, 0, sizeof(hud->dialog));
            hud->dialog.kind = REALMRUN_HUD_MODAL_HERO_LEVELUP;
            hud->dialog.target_side = current_side;
            hud->dialog.selected_slot = first_afford;
            hud->dialog.selected_button = any_afford ? 0 : 1;
            hud_mark_modal_rect(hud, REALMRUN_HUD_DLG_ABIL_X, REALMRUN_HUD_DLG_ABIL_Y,
                                REALMRUN_HUD_DLG_ABIL_W, REALMRUN_HUD_DLG_ABIL_H);
            modal_changed = 1;
        } else if (fs->pending_quest_done_side == current_side) {
            memset(&hud->dialog, 0, sizeof(hud->dialog));
            hud->dialog.kind = REALMRUN_HUD_MODAL_QUEST_DONE;
            hud->dialog.target_side = current_side;
            hud->dialog.selected_button = 0;
            hud_mark_modal_rect(hud, REALMRUN_HUD_DLG_SMAL_X, REALMRUN_HUD_DLG_SMAL_Y,
                                REALMRUN_HUD_DLG_SMAL_W, REALMRUN_HUD_DLG_SMAL_H);
            modal_changed = 1;
        } else {
            int offer_side = hud_find_next_incoming_peace(hud, fs, current_side, 0);
            if (offer_side >= 1) {
                memset(&hud->dialog, 0, sizeof(hud->dialog));
                hud->dialog.kind = REALMRUN_HUD_MODAL_INCOMING_PEACE;
                hud->dialog.target_side = offer_side;
                hud->dialog.selected_button = 0;
                hud_mark_modal_rect(hud, REALMRUN_HUD_INCOMING_MODAL_X, REALMRUN_HUD_INCOMING_MODAL_Y,
                                    REALMRUN_HUD_INCOMING_MODAL_W, REALMRUN_HUD_INCOMING_MODAL_H);
                modal_changed = 1;
            }
        }
    }

    /* City-conquest Victory view (W3CP F-08, "Warlords III Code Patch by
     * trixy"): surface a human side's not-yet-shown conquest the same way.
     * The journal sequence is acknowledged only on CLOSE, so a view dropped
     * by a disconnect pause re-opens (the conqueror has not seen it yet). */
    if (!session_privacy_or_halted &&
        hud->dialog.kind == REALMRUN_HUD_MODAL_NONE) {
        realmrun_frontend_conquest cq;
        if (realmrun_frontend_session_pending_conquest(fs, &cq)) {
            realmrun_victory_conquest desc;
            memset(&desc, 0, sizeof(desc));
            desc.city_index = cq.city_index;
            desc.city_name  = cq.city_name;
            desc.new_owner  = cq.new_owner;
            desc.prev_owner = cq.prev_owner;
            desc.level      = cq.level;
            realmrun_victory_view_build(&hud->victory, &desc,
                                        fs->session.codepatch);
            memset(&hud->dialog, 0, sizeof(hud->dialog));
            hud->dialog.kind = REALMRUN_HUD_MODAL_VICTORY;
            hud->dialog.target_side = cq.new_owner; /* conqueror (render chip) */
            hud->dialog.selected_button = 0;
            hud_mark_modal_rect(hud, REALMRUN_HUD_VICTORY_MODAL_X, REALMRUN_HUD_VICTORY_MODAL_Y,
                                REALMRUN_HUD_VICTORY_MODAL_W, REALMRUN_HUD_VICTORY_MODAL_H);
            modal_changed = 1;
        }
    }

    return (strip_changed || modal_changed || banner_changed) ? 1 : 0;
}

void realmrun_hud_select_stack(realmrun_hud_view_model *hud,
                               const realmrun_frontend_session *fs,
                               int stack_index)
{
    if (!hud)
        return;

    if (stack_index < 0 || stack_index >= REALMRUN_STACK_POOL) {
        stack_index = -1;
    } else if (fs) {
        if (!fs->opened) {
            stack_index = -1;
        } else {
            const realmrun_stack *s = &fs->session.game.stacks.stacks[stack_index];
            if (s->used == 0 || s->count < 1)
                stack_index = -1;
        }
    }

    if (stack_index == hud->selected_stack_index)
        return;

    if (hud->spell_target_active)
        hud_mark_rect(hud, 0, 0, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H);
    if (hud->spell_target_active)
        hud_clear_spell_target(hud);

    if (fs && fs->opened) {
        int tile_px = (int)(fs->view.tile_px > 0 ? fs->view.tile_px : 8u);
        if (hud->selected_stack_index >= 0) {
            int old_px = (int)((int64_t)hud->selected_stack_x * tile_px) -
                         (int)fs->view.scroll_x + hud->map_dst_x;
            int old_py = (int)((int64_t)hud->selected_stack_y * tile_px) -
                         (int)fs->view.scroll_y + hud->map_dst_y;
            hud_mark_rect(hud, old_px, old_py, tile_px, tile_px);
        }
        if (stack_index >= 0) {
            const realmrun_stack *s = &fs->session.game.stacks.stacks[stack_index];
            hud->selected_stack_x = s->x;
            hud->selected_stack_y = s->y;
            int new_px = (int)((int64_t)s->x * tile_px) -
                         (int)fs->view.scroll_x + hud->map_dst_x;
            int new_py = (int)((int64_t)s->y * tile_px) -
                         (int)fs->view.scroll_y + hud->map_dst_y;
            hud_mark_rect(hud, new_px, new_py, tile_px, tile_px);
        }
    }

    hud->selected_stack_index = stack_index;
    hud->sidebar_unit_sel_mask = 0xFFu;
    hud->path_len = 0;
    hud->path_tiers_explicit = 0u;
    hud->path_start = 0;
    if (stack_index < 0) {
        hud->selected_stack_x = 0;
        hud->selected_stack_y = 0;
    }
}

int realmrun_hud_blocks_map_input(const realmrun_hud_view_model *hud)
{
    if (!hud)
        return 0;
    if (hud->spell_target_active != 0)
        return 1;
    switch (hud->dialog.kind) {
    case REALMRUN_HUD_MODAL_NONE:
        return 0;
    case REALMRUN_HUD_MODAL_SAGE:
    default:
        return 1;
    }
}

void realmrun_hud_open_item_pickup(realmrun_hud_view_model *hud,
                                   const realmrun_item *item,
                                   uint8_t icon_idx)
{
    if (!hud || !item)
        return;
    if (hud->spell_target_active) {
        hud_clear_spell_target(hud);
        hud_mark_rect(hud, 0, 0, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H);
    }
    memset(&hud->dialog, 0, sizeof(hud->dialog));
    hud->dialog.kind = REALMRUN_HUD_MODAL_ITEM_PICKUP;
    hud->dialog.selected_button = 0;
    hud->dialog.item_icon = (uint8_t)(icon_idx & 31u);
    hud->dialog.item_value = item->value;
    hud->dialog.item_bonus = (int)item->combat_bonus;
    snprintf(hud->dialog.item_name, sizeof(hud->dialog.item_name),
             "%.32s", item->name[0] ? item->name : "ANCIENT ARTIFACT");
    for (char *p = hud->dialog.item_name; *p; p++) {
        if (*p >= 'a' && *p <= 'z')
            *p = (char)(*p - 32);
    }
    hud_mark_modal_rect(hud, REALMRUN_HUD_DLG_IPOP_X, REALMRUN_HUD_DLG_IPOP_Y,
                        REALMRUN_HUD_DLG_IPOP_W, REALMRUN_HUD_DLG_IPOP_H);
}

void realmrun_hud_open_sage(realmrun_hud_view_model *hud, int ruin_index)
{
    if (!hud)
        return;
    int had_modal = (hud->dialog.kind != REALMRUN_HUD_MODAL_NONE);
    if (hud->spell_target_active) {
        had_modal = 1;
        hud_clear_spell_target(hud);
    }
    memset(&hud->dialog, 0, sizeof(hud->dialog));
    hud->dialog.kind = REALMRUN_HUD_MODAL_SAGE;
    hud->dialog.sage_ruin_index = ruin_index;
    hud->dialog.selected_button = 0;
    if (had_modal)
        hud_mark_rect(hud, 0, 0, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H);
    else
        hud_mark_modal_rect(hud, 130, 80, 380, 310);
}

void realmrun_hud_open_inspect(realmrun_hud_view_model *hud, unsigned tx, unsigned ty)
{
    if (!hud)
        return;
    int had_modal = (hud->dialog.kind != REALMRUN_HUD_MODAL_NONE);
    if (hud->spell_target_active) {
        had_modal = 1;
        hud_clear_spell_target(hud);
    }
    memset(&hud->dialog, 0, sizeof(hud->dialog));
    hud->dialog.kind = REALMRUN_HUD_MODAL_INSPECT;
    hud->dialog.inspect_x = tx > UINT16_MAX ? UINT16_MAX : (uint16_t)tx;
    hud->dialog.inspect_y = ty > UINT16_MAX ? UINT16_MAX : (uint16_t)ty;
    if (had_modal)
        hud_mark_rect(hud, 0, 0, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H);
    else
        hud_mark_modal_rect(hud, REALMRUN_HUD_DLG_SMAL_X, REALMRUN_HUD_DLG_SMAL_Y,
                        REALMRUN_HUD_DLG_SMAL_W, REALMRUN_HUD_DLG_SMAL_H);
}

void realmrun_hud_open_help(realmrun_hud_view_model *hud)
{
    if (!hud)
        return;
    int had_modal = (hud->dialog.kind != REALMRUN_HUD_MODAL_NONE);
    if (hud->spell_target_active) {
        had_modal = 1;
        hud_clear_spell_target(hud);
    }
    memset(&hud->dialog, 0, sizeof(hud->dialog));
    hud->dialog.kind = REALMRUN_HUD_MODAL_HELP;
    if (had_modal)
        hud_mark_rect(hud, 0, 0, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H);
    else
        hud_mark_modal_rect(hud, REALMRUN_HUD_DLG_MED_X, REALMRUN_HUD_DLG_MED_Y,
                        REALMRUN_HUD_DLG_MED_W, REALMRUN_HUD_DLG_MED_H);
}

void realmrun_hud_set_spell_target_mode(realmrun_hud_view_model *hud, int enabled)
{
    if (!hud)
        return;
    hud->spell_target_mode_enabled = enabled ? 1 : -1;
    if (!enabled && hud->spell_target_active) {
        hud_clear_spell_target(hud);
        hud_mark_rect(hud, 0, 0, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H);
    }
}

realmrun_hud_action realmrun_hud_key_action(const realmrun_hud_view_model *hud, int key)
{
    int modal = realmrun_hud_blocks_map_input(hud) || (hud && hud->spell_target_active);
    int targeting = hud && hud->spell_target_active;
    switch (key) {
    case '?':
        return modal ? REALMRUN_HUD_ACT_NONE : REALMRUN_HUD_ACT_OPEN_HELP;
    case 'T':
    case 't':
        return modal ? REALMRUN_HUD_ACT_NONE : REALMRUN_HUD_ACT_OPEN_INSPECT;
    case REALMRUN_KEY_ENTER:
    case '\r':
    case '\n':
        return (modal || targeting) ? REALMRUN_HUD_ACT_CONFIRM : REALMRUN_HUD_ACT_END_TURN;
    case REALMRUN_KEY_SPACE:
    case ' ':
        return modal ? REALMRUN_HUD_ACT_NONE : REALMRUN_HUD_ACT_END_TURN;
    case REALMRUN_KEY_ESC:
    case 27:
        return REALMRUN_HUD_ACT_BACK;
    case REALMRUN_KEY_LEFT:
        return (modal || targeting) ? REALMRUN_HUD_ACT_LEFT : REALMRUN_HUD_ACT_NONE;
    case REALMRUN_KEY_RIGHT:
        return (modal || targeting) ? REALMRUN_HUD_ACT_RIGHT : REALMRUN_HUD_ACT_NONE;
    case REALMRUN_KEY_UP:
        return (modal || targeting) ? REALMRUN_HUD_ACT_UP : REALMRUN_HUD_ACT_NONE;
    case REALMRUN_KEY_DOWN:
        return (modal || targeting) ? REALMRUN_HUD_ACT_DOWN : REALMRUN_HUD_ACT_NONE;
    case REALMRUN_KEY_TAB:
    case '\t':
        if (hud && hud->dialog.kind == REALMRUN_HUD_MODAL_OPTIONS)
            return REALMRUN_HUD_ACT_OPTIONS_TAB;
        return modal ? REALMRUN_HUD_ACT_UP : REALMRUN_HUD_ACT_NONE;
    case 'P':
    case 'p':
        return modal ? REALMRUN_HUD_ACT_NONE : REALMRUN_HUD_ACT_OPEN_PEACE;
    case 'D':
        return modal ? REALMRUN_HUD_ACT_NONE : REALMRUN_HUD_ACT_OPEN_DIPLO;
    case 'd':
        return (modal || targeting) ? REALMRUN_HUD_ACT_NONE : REALMRUN_HUD_ACT_DEFEND;
    case 'B':
    case 'b':
        return modal ? REALMRUN_HUD_ACT_NONE : REALMRUN_HUD_ACT_OPEN_BRIBE;
    case 'S':
    case 's':
        return modal ? REALMRUN_HUD_ACT_NONE : REALMRUN_HUD_ACT_SEARCH_RUIN;
    case 'I':
    case 'i':
    case 'H':
    case 'h':
        if (hud && hud->dialog.kind == REALMRUN_HUD_MODAL_CITY_REPORT)
            return REALMRUN_HUD_ACT_TOGGLE_HISTORY;
        return modal ? REALMRUN_HUD_ACT_NONE : REALMRUN_HUD_ACT_OPEN_HERO;
    case 'L':
    case 'l':
        return modal ? REALMRUN_HUD_ACT_NONE : REALMRUN_HUD_ACT_OPEN_ABILITIES;
    case 'M':
    case 'm':
        return modal ? REALMRUN_HUD_ACT_NONE : REALMRUN_HUD_ACT_OPEN_SPELLBOOK;
    case 'J':
    case 'j':
        return modal ? REALMRUN_HUD_ACT_NONE : REALMRUN_HUD_ACT_OPEN_QUEST;
    case 'C':
    case 'c':
        return modal ? REALMRUN_HUD_ACT_NONE : REALMRUN_HUD_ACT_CITY_OPS;
    case 'G':
    case 'g':
        return modal ? REALMRUN_HUD_ACT_NONE : REALMRUN_HUD_ACT_OPEN_SPLIT;
    case 'R':
    case 'r':
        return modal ? REALMRUN_HUD_ACT_NONE : REALMRUN_HUD_ACT_OPEN_REPORT;
    case 'K':
    case 'k':
        return modal ? REALMRUN_HUD_ACT_NONE : REALMRUN_HUD_ACT_OPEN_OPTIONS;
    case '[':
    case ']':
        return REALMRUN_HUD_ACT_CYCLE_HERO;
    default:
        return REALMRUN_HUD_ACT_NONE;
    }
}

realmrun_hud_action realmrun_hud_button_action(const realmrun_hud_view_model *hud,
                                               realmrun_ctrl_button btn)
{
    int modal = realmrun_hud_blocks_map_input(hud) || (hud && hud->spell_target_active);
    switch (btn) {
    case REALMRUN_CBTN_A:
        return modal ? REALMRUN_HUD_ACT_CONFIRM : REALMRUN_HUD_ACT_NONE;
    case REALMRUN_CBTN_B:
        return modal ? REALMRUN_HUD_ACT_BACK : REALMRUN_HUD_ACT_NONE;
    case REALMRUN_CBTN_START:
        return modal ? REALMRUN_HUD_ACT_NONE : REALMRUN_HUD_ACT_END_TURN;
    case REALMRUN_CBTN_Y:
        return modal ? REALMRUN_HUD_ACT_NONE : REALMRUN_HUD_ACT_OPEN_PEACE;
    case REALMRUN_CBTN_X:
        return modal ? REALMRUN_HUD_ACT_NONE : REALMRUN_HUD_ACT_OPEN_BRIBE;
    case REALMRUN_CBTN_LB:
        if (hud && hud->dialog.kind == REALMRUN_HUD_MODAL_OPTIONS)
            return REALMRUN_HUD_ACT_OPTIONS_TAB;
        return modal ? REALMRUN_HUD_ACT_NONE : REALMRUN_HUD_ACT_SEARCH_RUIN;
    case REALMRUN_CBTN_RB:
        return (hud && hud->dialog.kind == REALMRUN_HUD_MODAL_OPTIONS)
            ? REALMRUN_HUD_ACT_OPTIONS_TAB : REALMRUN_HUD_ACT_NONE;
    case REALMRUN_CBTN_DPAD_LEFT:
        return modal ? REALMRUN_HUD_ACT_LEFT : REALMRUN_HUD_ACT_NONE;
    case REALMRUN_CBTN_DPAD_RIGHT:
        return modal ? REALMRUN_HUD_ACT_RIGHT : REALMRUN_HUD_ACT_NONE;
    case REALMRUN_CBTN_DPAD_UP:
        return modal ? REALMRUN_HUD_ACT_UP : REALMRUN_HUD_ACT_NONE;
    case REALMRUN_CBTN_DPAD_DOWN:
        return modal ? REALMRUN_HUD_ACT_DOWN : REALMRUN_HUD_ACT_NONE;
    default:
        return REALMRUN_HUD_ACT_NONE;
    }
}

/* P1-UI-WIRING: pure split-dialog FSM (no session access — headless
 * testable). LEFT/RIGHT resize the new group between 1 and count-1
 * (realmrun_stack_split moves the LAST n units); UP/DOWN toggle
 * SPLIT/CANCEL focus; CONFIRM reports the split intent. */
realmrun_err realmrun_hud_split_dialog_action(realmrun_hud_view_model *hud,
                                              realmrun_hud_action act,
                                              realmrun_hud_result *out_res)
{
    int mx = REALMRUN_HUD_DLG_SMAL_X;
    int my = REALMRUN_HUD_DLG_SMAL_Y;
    int mw = REALMRUN_HUD_DLG_SMAL_W;
    int mh = REALMRUN_HUD_DLG_SMAL_H;
    if (!hud || hud->dialog.kind != REALMRUN_HUD_MODAL_SPLIT)
        return REALMRUN_E_INVALID;
    switch (act) {
    case REALMRUN_HUD_ACT_LEFT:
        if (hud->dialog.selected_button != 0)
            hud->dialog.selected_button = 0;
        else if (hud->dialog.split_take > 1)
            hud->dialog.split_take--;
        hud_mark_modal_rect(hud, mx, my, mw, mh);
        if (out_res)
            *out_res = REALMRUN_HUD_RES_REDRAW;
        return REALMRUN_OK;
    case REALMRUN_HUD_ACT_RIGHT:
        if (hud->dialog.selected_button != 0)
            hud->dialog.selected_button = 0;
        else if (hud->dialog.split_take + 1 < hud->dialog.split_max)
            hud->dialog.split_take++;
        hud_mark_modal_rect(hud, mx, my, mw, mh);
        if (out_res)
            *out_res = REALMRUN_HUD_RES_REDRAW;
        return REALMRUN_OK;
    case REALMRUN_HUD_ACT_UP:
        hud->dialog.selected_button = 0;
        hud_mark_modal_rect(hud, mx, my, mw, mh);
        if (out_res)
            *out_res = REALMRUN_HUD_RES_REDRAW;
        return REALMRUN_OK;
    case REALMRUN_HUD_ACT_DOWN:
        hud->dialog.selected_button = 1;
        hud_mark_modal_rect(hud, mx, my, mw, mh);
        if (out_res)
            *out_res = REALMRUN_HUD_RES_REDRAW;
        return REALMRUN_OK;
    case REALMRUN_HUD_ACT_CONFIRM:
        hud->dialog.kind = REALMRUN_HUD_MODAL_NONE;
        hud_mark_modal_rect(hud, mx, my, mw, mh);
        if (out_res)
            *out_res = (hud->dialog.selected_button == 0)
                           ? REALMRUN_HUD_RES_STACK_SPLIT
                           : REALMRUN_HUD_RES_REDRAW;
        return REALMRUN_OK;
    case REALMRUN_HUD_ACT_BACK:
        hud->dialog.kind = REALMRUN_HUD_MODAL_NONE;
        hud_mark_modal_rect(hud, mx, my, mw, mh);
        if (out_res)
            *out_res = REALMRUN_HUD_RES_REDRAW;
        return REALMRUN_OK;
    default:
        return REALMRUN_OK;
    }
}

static const realmrun_options *hud_options_const(const realmrun_hud_view_model *hud)
{
    if (!hud) return NULL;
    return hud->options_ptr ? hud->options_ptr : &hud->options_buf;
}

static realmrun_options *hud_options_mut(realmrun_hud_view_model *hud)
{
    if (!hud) return NULL;
    return hud->options_ptr ? hud->options_ptr : &hud->options_buf;
}

static int hud_report_supports_history(uint8_t rkind)
{
    return rkind == REALMRUN_REPORT_CITY ||
           rkind == REALMRUN_REPORT_ARMY ||
           rkind == REALMRUN_REPORT_GOLD ||
           rkind == REALMRUN_REPORT_WINNING;
}

static int hud_report_table_max_scroll(const realmrun_frontend_session *fs,
                                       uint8_t rkind)
{
    if (!fs || !fs->opened) return 0;
    const int max_rows = 11;
    int total = 0;
    const realmrun_game *g = &fs->session.game;
    int cur = g->current;
    if (cur < 1 || cur >= g->side_count) cur = 1;

    if (rkind == REALMRUN_REPORT_PROD) {
        for (int ci = 0; ci < g->cities.count; ci++) {
            if (!g->cities.cities[ci].razed && g->cities.cities[ci].side == cur)
                total++;
        }
    } else if (rkind == REALMRUN_REPORT_HEROES) {
        for (int hi = 0; hi < REALMRUN_FRONTEND_HERO_POOL; hi++) {
            if (fs->hero_sides[hi] == cur && fs->hero_pool[hi].level > 0 &&
                fs->hero_pool[hi].name[0])
                total++;
        }
    } else if (rkind == REALMRUN_REPORT_RUINS || rkind == REALMRUN_REPORT_SITES) {
        const realmrun_placement_table *pt = rkind == REALMRUN_REPORT_SITES
                                                ? fs->scene.sites : fs->scene.ruins;
        for (int i = 0; pt && i < (int)pt->count; i++) {
            realmrun_placement p;
            if (realmrun_placement_get(pt, (uint16_t)i, &p) == REALMRUN_OK &&
                (!fs->hidden_map || realmrun_fog_explored(&g->fog, cur, p.x, p.y)))
                total++;
        }
    }
    return total > max_rows ? (total - max_rows) : 0;
}

static int hud_city_tag_equal(const char *a, const char *b)
{
    while (*a && *b) {
        unsigned char ca = (unsigned char)*a++;
        unsigned char cb = (unsigned char)*b++;
        if (ca >= 'A' && ca <= 'Z') ca += 'a' - 'A';
        if (cb >= 'A' && cb <= 'Z') cb += 'a' - 'A';
        if (ca != cb) return 0;
    }
    return *a == *b;
}

static int hud_arm_index_for_tag(const realmrun_game *g, const char *tag)
{
    for (size_t k = 0; g->arms && k < g->arm_count; k++) {
        const realmrun_arm *arm = &g->arms[k];
        if ((arm->id[0] && hud_city_tag_equal(arm->id, tag)) ||
            (arm->name[0] && hud_city_tag_equal(arm->name, tag)))
            return (int)k;
    }
    return -1;
}

static int hud_city_tag_is_purchasable(const realmrun_game *g, const char *tag)
{
    int ai = hud_arm_index_for_tag(g, tag);
    realmrun_unit_spec spec;
    realmrun_game_unit_spec(g, tag, 0, &spec);
    if (spec.move_type == REALMRUN_MOVE_NAVAL) return 0;
    if (ai >= 0) {
        const realmrun_arm *arm = &g->arms[ai];
        uint16_t cost = (uint16_t)((unsigned)arm->raw[REALMRUN_ARM_OFF_COST] | ((unsigned)arm->raw[REALMRUN_ARM_OFF_COST + 1] << 8));
        uint8_t bld = arm->stats[REALMRUN_ARM_STAT_BUILD];
        return cost > 0u && cost <= 500u && bld >= 1u && bld <= 3u;
    }
    return spec.gold_cost > 0u && spec.gold_cost <= 500u && spec.build_turns >= 1u && spec.build_turns <= 3u;
}

static int hud_same_unit_tag(const realmrun_game *g, const char *a, const char *b)
{
    if (hud_city_tag_equal(a, b)) return 1;
    int ia = hud_arm_index_for_tag(g, a);
    int ib = hud_arm_index_for_tag(g, b);
    return ia >= 0 && ia == ib;
}

static inline int hud_city_slot_arm_kind(const realmrun_game *g,
                                         const realmrun_city *c, int slot)
{
    if (!g->arms || slot < 0 || slot >= c->prod_count) return -1;
    for (size_t k = 0; k < g->arm_count; k++) {
        const realmrun_arm *arm = &g->arms[k];
        if ((arm->id[0] && hud_city_tag_equal(arm->id, c->prod[slot])) ||
            (arm->name[0] && hud_city_tag_equal(arm->name, c->prod[slot])))
            return (int)k;
    }
    return -1;
}

static void hud_raze_city_and_clear(realmrun_game *g, int ci)
{
    realmrun_city_raze(&g->cities.cities[ci]);
    /* Preserve vector_queue for begin-turn rerouting. */
    for (int i = 0; i < g->cities.count; i++) {
        if (i != ci && g->cities.cities[i].vector_to == ci)
            g->cities.cities[i].vector_to = -1;
    }
}

/* Collect non-naval tags: 1..500g, 1..3 turns (ARM or resolved spec). */
static int hud_city_collect_buy_tags(const realmrun_game *g, const realmrun_city *c, const char **out_tags, int cap)
{
    int n = 0;
    if (cap > 128) cap = 128;
    for (int i = 0; i < g->cities.count && n < cap; i++) {
        const realmrun_city *oc = &g->cities.cities[i];
        if (oc == c || oc->razed || oc->side != c->side) continue;
        for (int s = 0; s < oc->prod_count && n < cap; s++) {
            const char *tag = oc->prod[s];
            if (!tag[0] || strlen(tag) >= REALMRUN_CITY_TAG_MAX) continue;
            if (!hud_city_tag_is_purchasable(g, tag)) continue;
            int duplicate = 0;
            for (int p = 0; p < c->prod_count && !duplicate; p++) duplicate = hud_same_unit_tag(g, tag, c->prod[p]);
            for (int p = 0; p < n && !duplicate; p++) duplicate = hud_same_unit_tag(g, tag, out_tags[p]);
            if (!duplicate) out_tags[n++] = tag;
        }
    }
    return n;
}

static int hud_city_buy_list_count(const realmrun_game *g, const realmrun_city *c)
{
    const char *tags[128];
    return hud_city_collect_buy_tags(g, c, tags, 128);
}

static const char *hud_city_buy_tag_at(const realmrun_game *g,
                                      const realmrun_city *c, int index)
{
    const char *tags[128];
    int count = hud_city_collect_buy_tags(g, c, tags, 128);
    return index >= 0 && index < count ? tags[index] : NULL;
}

static int hud_city_vector_dest_count(const realmrun_game *g, int ci)
{
    int count = 1;
    for (int i = 0; i < g->cities.count; i++) {
        const realmrun_city *dest = &g->cities.cities[i];
        if (i != ci && !dest->razed && dest->side == g->cities.cities[ci].side)
            count++;
    }
    return count;
}

static int hud_city_vector_dest_at(const realmrun_game *g, int ci, int index)
{
    if (index <= 0) return -1;
    for (int i = 0; i < g->cities.count; i++) {
        const realmrun_city *dest = &g->cities.cities[i];
        if (i != ci && !dest->razed && dest->side == g->cities.cities[ci].side &&
            --index == 0)
            return i;
    }
    return -1;
}

static int hud_city_vector_index_for_dest(const realmrun_game *g, int ci, int dest)
{
    if (dest < 0 || !g || ci < 0 || ci >= g->cities.count)
        return 0;
    int side = g->cities.cities[ci].side;
    int idx = 1;
    for (int i = 0; i < g->cities.count; i++) {
        const realmrun_city *d = &g->cities.cities[i];
        if (i != ci && !d->razed && d->side == side) {
            if (i == dest) return idx;
            idx++;
        }
    }
    return 0;
}

realmrun_err realmrun_hud_apply_action(realmrun_hud_view_model *hud,
                                       realmrun_frontend_session *fs,
                                       realmrun_hud_action act,
                                       realmrun_hud_result *out_res)
{
    if (out_res)
        *out_res = REALMRUN_HUD_RES_NONE;
    if (!hud || !fs || !fs->opened)
        return REALMRUN_E_INVALID;

    if (realmrun_frontend_session_banner_up(fs) ||
        realmrun_frontend_session_is_paused(fs) ||
        realmrun_frontend_session_is_defeated(fs))
        return REALMRUN_OK;

    if (act != REALMRUN_HUD_ACT_NONE && hud->spell_cast_notice[0] != '\0') {
        hud->spell_cast_notice[0] = '\0';
        hud_mark_rect(hud, 0, 0, REALMRUN_HUD_FB_W, REALMRUN_HUD_STRIP_H);
        hud_mark_rect(hud, 0, 456, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H - 456);
        if (out_res)
            *out_res = REALMRUN_HUD_RES_REDRAW;
    }

    if (act == REALMRUN_HUD_ACT_OPEN_DIPLO &&
        (hud->is_ai || hud->dialog.kind != REALMRUN_HUD_MODAL_NONE))
        return REALMRUN_OK;

    realmrun_game *g = &fs->session.game;
    int cur = g->current;

    if (hud->dialog.kind == REALMRUN_HUD_MODAL_DIPLO) {
        realmrun_hud_peace_dialog *dlg = &hud->dialog;
        int full_redraw = 0;
        switch (act) {
        case REALMRUN_HUD_ACT_UP:
        case REALMRUN_HUD_ACT_DOWN: {
            hud->no_bribe_notice = 0;
            int count = dlg->eligible_count;
            if (count <= 0) return REALMRUN_OK;
            int step = act == REALMRUN_HUD_ACT_DOWN ? 1 : count - 1;
            dlg->eligible_index = (dlg->eligible_index + step) % count;
            dlg->diplo_sel_side = dlg->eligible_targets[dlg->eligible_index];
            dlg->target_side = dlg->diplo_sel_side;
            break;
        }
        case REALMRUN_HUD_ACT_LEFT:
        case REALMRUN_HUD_ACT_RIGHT:
            hud->no_bribe_notice = 0;
            dlg->selected_button = (dlg->selected_button + (act == REALMRUN_HUD_ACT_RIGHT ? 1 : 4)) % 5;
            break;
        case REALMRUN_HUD_ACT_BACK:
            hud->no_bribe_notice = 0; memset(dlg, 0, sizeof(*dlg));
            break;
        case REALMRUN_HUD_ACT_CONFIRM: {
            if (dlg->selected_button == 4) {
                hud->no_bribe_notice = 0; memset(dlg, 0, sizeof(*dlg));
                break;
            }
            int target = dlg->diplo_sel_side;
            if (cur < 1 || cur >= g->side_count || cur >= REALMRUN_GAME_MAX_SIDES || target < 1 || target >= g->side_count || target >= REALMRUN_GAME_MAX_SIDES || target == cur || !g->sides[target].active) return REALMRUN_OK;
            realmrun_diplo_state *diplo = &fs->session.diplomacy;
            realmrun_diplo_relation rel = realmrun_diplo_relation_of(diplo, cur, target);
            switch (dlg->selected_button) {
            case 0:
                if (rel != REALMRUN_DIPLO_WAR) realmrun_diplo_declare_war(diplo, cur, target);
                if (rel == REALMRUN_DIPLO_ALLIED) full_redraw = 1;
                break;
            case 1:
                if (rel == REALMRUN_DIPLO_WAR) {
                    if (realmrun_diplo_peace_offer_pending(diplo, target, cur)) realmrun_diplo_accept_peace(diplo, target, cur);
                    else realmrun_diplo_offer_peace(diplo, cur, target);
                }
                break;
            case 2:
                if (rel == REALMRUN_DIPLO_ALLIED) {
                    realmrun_diplo_make_peace(diplo, cur, target); full_redraw = 1;
                } else if (rel == REALMRUN_DIPLO_PEACE && realmrun_diplo_offer_pending(diplo, target, cur)) {
                    realmrun_diplo_ally(diplo, cur, target); realmrun_fog_share(&g->fog, cur, target); realmrun_fog_share(&g->fog, target, cur); realmrun_frontend_sync_visible_ruins(fs, cur); realmrun_frontend_sync_visible_ruins(fs, target); full_redraw = 1;
                } else if (rel == REALMRUN_DIPLO_PEACE) {
                    realmrun_diplo_offer_alliance(diplo, cur, target);
                }
                break;
            case 3: {
                realmrun_diplo_bribe_result berr = realmrun_diplo_bribe_apply(diplo, g, fs->session.codepatch, cur, target, 200);
                if (berr != REALMRUN_DIPLO_BRIBE_OK) {
                    hud->no_bribe_notice = (berr == REALMRUN_DIPLO_BRIBE_ERR_GOLD) ? 2 : 1;
                    hud_mark_modal_rect(hud, REALMRUN_HUD_REPORT_MODAL_X, REALMRUN_HUD_REPORT_MODAL_Y, REALMRUN_HUD_REPORT_MODAL_W, REALMRUN_HUD_REPORT_MODAL_H);
                    if (out_res) *out_res = REALMRUN_HUD_RES_REDRAW;
                    return REALMRUN_OK;
                }
                hud->no_bribe_notice = 0; full_redraw = 1;
                break;
            }
            default:
                break;
            }
            break;
        }
        default: return REALMRUN_OK;
        }
        if (full_redraw) hud_mark_rect(hud, 0, 0, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H);
        else hud_mark_modal_rect(hud, REALMRUN_HUD_REPORT_MODAL_X, REALMRUN_HUD_REPORT_MODAL_Y, REALMRUN_HUD_REPORT_MODAL_W, REALMRUN_HUD_REPORT_MODAL_H);
        if (out_res) *out_res = REALMRUN_HUD_RES_REDRAW;
        return REALMRUN_OK;
    }

    if (hud->dialog.kind == REALMRUN_HUD_MODAL_OPTIONS) {
        realmrun_options *opt = hud_options_mut(hud);
        int rows = hud->dialog.options_page ? REALMRUN_HUD_OPT_ROW_COUNT : REALMRUN_HUD_OPT_AUDIO_ROWS;
        int row = hud->dialog.selected_slot;
        if (row < 0) row = 0;
        if (row >= rows) row = rows - 1;
        switch (act) {
        case REALMRUN_HUD_ACT_OPTIONS_TAB:
            hud->dialog.options_page ^= 1;
            rows = hud->dialog.options_page ? REALMRUN_HUD_OPT_ROW_COUNT : REALMRUN_HUD_OPT_AUDIO_ROWS;
            hud->dialog.selected_slot = hud_clamp_i(hud->dialog.selected_slot, 0, rows - 1);
            hud_mark_modal_rect(hud, REALMRUN_HUD_DLG_MED_X, REALMRUN_HUD_DLG_MED_Y,
                                REALMRUN_HUD_DLG_MED_W, REALMRUN_HUD_DLG_MED_H);
            if (out_res) *out_res = REALMRUN_HUD_RES_REDRAW;
            return REALMRUN_OK;
        case REALMRUN_HUD_ACT_UP:
            hud->dialog.selected_slot = (row + rows - 1) % rows;
            hud_mark_modal_rect(hud, REALMRUN_HUD_DLG_MED_X, REALMRUN_HUD_DLG_MED_Y,
                                REALMRUN_HUD_DLG_MED_W, REALMRUN_HUD_DLG_MED_H);
            if (out_res) *out_res = REALMRUN_HUD_RES_REDRAW;
            return REALMRUN_OK;
        case REALMRUN_HUD_ACT_DOWN:
            hud->dialog.selected_slot = (row + 1) % rows;
            hud_mark_modal_rect(hud, REALMRUN_HUD_DLG_MED_X, REALMRUN_HUD_DLG_MED_Y,
                                REALMRUN_HUD_DLG_MED_W, REALMRUN_HUD_DLG_MED_H);
            if (out_res) *out_res = REALMRUN_HUD_RES_REDRAW;
            return REALMRUN_OK;
        case REALMRUN_HUD_ACT_LEFT:
        case REALMRUN_HUD_ACT_RIGHT: {
            if (opt) {
                int d = (act == REALMRUN_HUD_ACT_RIGHT) ? 1 : -1;
                if (hud->dialog.options_page == 0) {
                    switch (row) {
                    case 0: opt->master_vol += d * 10; break;
                    case 1: opt->sfx_vol    += d * 10; break;
                    case 2: opt->music_vol  += d * 10; break;
                    case 3: opt->game_speed  = (opt->game_speed + d + REALMRUN_SPEED_COUNT) % REALMRUN_SPEED_COUNT; break;
                    case 4: opt->ai_speed = (opt->ai_speed + d + REALMRUN_AI_SPEED_COUNT) % REALMRUN_AI_SPEED_COUNT; break;
                    case 5: opt->combat_mode = (opt->combat_mode + d + REALMRUN_COMBAT_MODE_COUNT) % REALMRUN_COMBAT_MODE_COUNT; break;
                    case 6: opt->autosave = (opt->autosave + d + REALMRUN_AUTOSAVE_COUNT) % REALMRUN_AUTOSAVE_COUNT; break;
                    case 7: opt->w3cp_core ^= 1; break;
                    case 8: opt->w3cp_tweaks ^= 1; break;
                    case 9: opt->smooth_motion ^= 1; break;
                    case 10: opt->vsync ^= 1; break;
                    case 11: opt->audio_mode = (opt->audio_mode + d + REALMRUN_AUDIO_MODE_COUNT) % REALMRUN_AUDIO_MODE_COUNT; break;
                    default: break;
                    }
                } else {
                    switch (row) {
                    case 0: opt->scale_mode = (opt->scale_mode + d + REALMRUN_SCALE_COUNT) % REALMRUN_SCALE_COUNT; break;
                    case 1: opt->crt_scanlines ^= 1; break;
                    case 2: opt->show_grid ^= 1; break;
                    case 3: opt->show_arrows ^= 1; break;
                    case 4: opt->edge_scroll ^= 1; break;
                    case 5: opt->mute_unfocused ^= 1; break;
                    case 6: opt->end_turn_confirm ^= 1; break;
                    case 7: opt->hover_tooltips ^= 1; break;
                    case 8: opt->ruleset_profile = (opt->ruleset_profile + d + REALMRUN_RULESET_COUNT) % REALMRUN_RULESET_COUNT; break;
                    case 9:
                        opt->display_mode = (opt->display_mode + d + REALMRUN_DISPLAY_COUNT) % REALMRUN_DISPLAY_COUNT;
                        realmrun_options_apply_display_mode(opt);
                        break;
                    case 10: opt->side_panels ^= 1; break;
                    default: break;
                    }
                }
                realmrun_options_clamp(opt);
            }
            hud_mark_rect(hud, 0, 0, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H);
            if (out_res) *out_res = REALMRUN_HUD_RES_OPTIONS_CHANGED;
            return REALMRUN_OK;
        }
        case REALMRUN_HUD_ACT_CONFIRM:
            if (hud->dialog.selected_button == 1) {
                if (opt) realmrun_options_default(opt);
                hud->dialog.selected_button = 0;
                hud_mark_rect(hud, 0, 0, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H);
                if (out_res) *out_res = REALMRUN_HUD_RES_OPTIONS_CHANGED;
                return REALMRUN_OK;
            }
            memset(&hud->dialog, 0, sizeof(hud->dialog));
            hud->dialog.kind = REALMRUN_HUD_MODAL_NONE;
            hud_mark_rect(hud, 0, 0, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H);
            if (out_res) *out_res = REALMRUN_HUD_RES_OPTIONS_CHANGED;
            return REALMRUN_OK;
        case REALMRUN_HUD_ACT_BACK:
            memset(&hud->dialog, 0, sizeof(hud->dialog));
            hud->dialog.kind = REALMRUN_HUD_MODAL_NONE;
            hud_mark_rect(hud, 0, 0, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H);
            if (out_res) *out_res = REALMRUN_HUD_RES_REDRAW;
            return REALMRUN_OK;
        default:
            return REALMRUN_OK;
        }
    }

    if (hud->dialog.kind == REALMRUN_HUD_MODAL_INSPECT ||
        hud->dialog.kind == REALMRUN_HUD_MODAL_HELP) {
        if (act == REALMRUN_HUD_ACT_BACK || act == REALMRUN_HUD_ACT_CONFIRM) {
            memset(&hud->dialog, 0, sizeof(hud->dialog));
            hud->dialog.kind = REALMRUN_HUD_MODAL_NONE;
            hud_mark_rect(hud, 0, 0, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H);
            if (out_res) *out_res = REALMRUN_HUD_RES_REDRAW;
        }
        return REALMRUN_OK;
    }

    if (hud->dialog.kind == REALMRUN_HUD_MODAL_CITY_REPORT) {
        switch (act) {
        case REALMRUN_HUD_ACT_LEFT:
            hud->dialog.report_kind = (uint8_t)((hud->dialog.report_kind +
                REALMRUN_REPORT_COUNT - 1) % REALMRUN_REPORT_COUNT);
            hud->dialog.report_scroll = 0;
            if (!hud_report_supports_history(hud->dialog.report_kind))
                hud->dialog.report_history_mode = 0;
            hud_mark_modal_rect(hud, REALMRUN_HUD_REPORT_MODAL_X,
                                REALMRUN_HUD_REPORT_MODAL_Y,
                                REALMRUN_HUD_REPORT_MODAL_W,
                                REALMRUN_HUD_REPORT_MODAL_H);
            if (out_res)
                *out_res = REALMRUN_HUD_RES_REDRAW;
            return REALMRUN_OK;

        case REALMRUN_HUD_ACT_RIGHT:
            hud->dialog.report_kind = (uint8_t)((hud->dialog.report_kind + 1) %
                REALMRUN_REPORT_COUNT);
            hud->dialog.report_scroll = 0;
            if (!hud_report_supports_history(hud->dialog.report_kind))
                hud->dialog.report_history_mode = 0;
            hud_mark_modal_rect(hud, REALMRUN_HUD_REPORT_MODAL_X,
                                REALMRUN_HUD_REPORT_MODAL_Y,
                                REALMRUN_HUD_REPORT_MODAL_W,
                                REALMRUN_HUD_REPORT_MODAL_H);
            if (out_res)
                *out_res = REALMRUN_HUD_RES_REDRAW;
            return REALMRUN_OK;

        case REALMRUN_HUD_ACT_UP:
            if (!hud_report_supports_history(hud->dialog.report_kind)) {
                hud->dialog.report_history_mode = 0;
                if (hud->dialog.report_scroll > 0)
                    hud->dialog.report_scroll--;
            } else {
                hud->dialog.report_history_mode ^= 1;
            }
            hud_mark_modal_rect(hud, REALMRUN_HUD_REPORT_MODAL_X,
                                REALMRUN_HUD_REPORT_MODAL_Y,
                                REALMRUN_HUD_REPORT_MODAL_W,
                                REALMRUN_HUD_REPORT_MODAL_H);
            if (out_res)
                *out_res = REALMRUN_HUD_RES_REDRAW;
            return REALMRUN_OK;

        case REALMRUN_HUD_ACT_DOWN:
            if (!hud_report_supports_history(hud->dialog.report_kind)) {
                hud->dialog.report_history_mode = 0;
                int max_sc = hud_report_table_max_scroll(fs, hud->dialog.report_kind);
                if (hud->dialog.report_scroll < max_sc)
                    hud->dialog.report_scroll++;
                else
                    hud->dialog.report_scroll = max_sc;
            } else {
                hud->dialog.report_history_mode ^= 1;
            }
            hud_mark_modal_rect(hud, REALMRUN_HUD_REPORT_MODAL_X,
                                REALMRUN_HUD_REPORT_MODAL_Y,
                                REALMRUN_HUD_REPORT_MODAL_W,
                                REALMRUN_HUD_REPORT_MODAL_H);
            if (out_res)
                *out_res = REALMRUN_HUD_RES_REDRAW;
            return REALMRUN_OK;

        case REALMRUN_HUD_ACT_TOGGLE_HISTORY:
            if (hud_report_supports_history(hud->dialog.report_kind))
                hud->dialog.report_history_mode ^= 1;
            else
                hud->dialog.report_history_mode = 0;
            hud_mark_modal_rect(hud, REALMRUN_HUD_REPORT_MODAL_X,
                                REALMRUN_HUD_REPORT_MODAL_Y,
                                REALMRUN_HUD_REPORT_MODAL_W,
                                REALMRUN_HUD_REPORT_MODAL_H);
            if (out_res)
                *out_res = REALMRUN_HUD_RES_REDRAW;
            return REALMRUN_OK;

        case REALMRUN_HUD_ACT_CONFIRM:
            if (hud->dialog.selected_button == 1) {
                /* Other Reports button: advance report type, stay in modal, reset Done focus. */
                hud->dialog.report_kind = (uint8_t)((hud->dialog.report_kind + 1) %
                    REALMRUN_REPORT_COUNT);
                hud->dialog.report_scroll = 0;
                if (!hud_report_supports_history(hud->dialog.report_kind))
                    hud->dialog.report_history_mode = 0;
                hud->dialog.selected_button = 0;
                hud_mark_modal_rect(hud, REALMRUN_HUD_REPORT_MODAL_X,
                                    REALMRUN_HUD_REPORT_MODAL_Y,
                                    REALMRUN_HUD_REPORT_MODAL_W,
                                    REALMRUN_HUD_REPORT_MODAL_H);
                if (out_res)
                    *out_res = REALMRUN_HUD_RES_REDRAW;
                return REALMRUN_OK;
            }
            /* FALLTHROUGH */
        case REALMRUN_HUD_ACT_BACK:
            memset(&hud->dialog, 0, sizeof(hud->dialog));
            hud->dialog.kind = REALMRUN_HUD_MODAL_NONE;
            hud_mark_rect(hud, 0, 0, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H);
            if (out_res)
                *out_res = REALMRUN_HUD_RES_REDRAW;
            return REALMRUN_OK;

        default:
            return REALMRUN_OK;
        }
    }

    if (hud->dialog.kind == REALMRUN_HUD_MODAL_HERO_DEATH) {
        if (act == REALMRUN_HUD_ACT_CONFIRM || act == REALMRUN_HUD_ACT_BACK) {
            if (fs->pending_death_side == cur)
                fs->pending_death_side = 0;
            hud_mark_modal_rect(hud, REALMRUN_HUD_DLG_DETH_X,
                                REALMRUN_HUD_DLG_DETH_Y,
                                REALMRUN_HUD_DLG_DETH_W,
                                REALMRUN_HUD_DLG_DETH_H);
            memset(&hud->dialog, 0, sizeof(hud->dialog));
            hud->dialog.kind = REALMRUN_HUD_MODAL_NONE;
            if (out_res)
                *out_res = REALMRUN_HUD_RES_REDRAW;
        }
        return REALMRUN_OK;
    }

    if (hud->dialog.kind == REALMRUN_HUD_MODAL_QUEST_DONE) {
        if (act == REALMRUN_HUD_ACT_CONFIRM || act == REALMRUN_HUD_ACT_BACK) {
            if (fs->pending_quest_done_side == cur)
                fs->pending_quest_done_side = 0;
            hud_mark_modal_rect(hud, REALMRUN_HUD_DLG_SMAL_X,
                                REALMRUN_HUD_DLG_SMAL_Y,
                                REALMRUN_HUD_DLG_SMAL_W,
                                REALMRUN_HUD_DLG_SMAL_H);
            memset(&hud->dialog, 0, sizeof(hud->dialog));
            hud->dialog.kind = REALMRUN_HUD_MODAL_NONE;
            if (out_res)
                *out_res = REALMRUN_HUD_RES_REDRAW;
        }
        return REALMRUN_OK;
    }

    if (hud->dialog.kind == REALMRUN_HUD_MODAL_HERO_OFFER) {
        switch (act) {
        case REALMRUN_HUD_ACT_LEFT:
        case REALMRUN_HUD_ACT_RIGHT:
        case REALMRUN_HUD_ACT_UP:
        case REALMRUN_HUD_ACT_DOWN:
            hud->dialog.selected_button ^= 1;
            hud_mark_modal_rect(hud, REALMRUN_HUD_DLG_HINF_X,
                                REALMRUN_HUD_DLG_HINF_Y,
                                REALMRUN_HUD_DLG_HINF_W,
                                REALMRUN_HUD_DLG_HINF_H);
            if (out_res)
                *out_res = REALMRUN_HUD_RES_REDRAW;
            return REALMRUN_OK;
        case REALMRUN_HUD_ACT_CONFIRM:
            if (hud->dialog.selected_button == 0) {
                int hid = -1;
                if (realmrun_frontend_accept_hero_offer(fs, &hid)) {
                    uint16_t hkind = (uint16_t)(REALMRUN_GAME_HERO_KIND_BASE + hid);
                    for (int si = 0; si < REALMRUN_STACK_POOL; si++) {
                        const realmrun_stack *st = &g->stacks.stacks[si];
                        if (!st->used || st->side != cur)
                            continue;
                        for (int u = 0; u < st->count; u++) {
                            if (st->units[u].kind == hkind) {
                                realmrun_hud_select_stack(hud, fs, si);
                                si = REALMRUN_STACK_POOL;
                                break;
                            }
                        }
                    }
                    memset(&hud->dialog, 0, sizeof(hud->dialog));
                    hud->dialog.kind = REALMRUN_HUD_MODAL_NONE;
                    hud_mark_rect(hud, 0, 0, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H);
                    if (out_res)
                        *out_res = REALMRUN_HUD_RES_HERO_HIRED;
                    return REALMRUN_OK;
                }
            }
            /* FALLTHROUGH */
        case REALMRUN_HUD_ACT_BACK:
            realmrun_frontend_decline_hero_offer(fs);
            hud_mark_modal_rect(hud, REALMRUN_HUD_DLG_HINF_X,
                                REALMRUN_HUD_DLG_HINF_Y,
                                REALMRUN_HUD_DLG_HINF_W,
                                REALMRUN_HUD_DLG_HINF_H);
            memset(&hud->dialog, 0, sizeof(hud->dialog));
            hud->dialog.kind = REALMRUN_HUD_MODAL_NONE;
            if (out_res)
                *out_res = REALMRUN_HUD_RES_REDRAW;
            return REALMRUN_OK;
        default:
            return REALMRUN_OK;
        }
    }

    if (hud->dialog.kind == REALMRUN_HUD_MODAL_HERO_LEVELUP) {
        int side = hud->dialog.target_side;
        if (side < 1 || side >= REALMRUN_GAME_MAX_SIDES)
            side = cur;
        int lq = realmrun_frontend_pending_levelup_for_side(fs, side);
        const realmrun_hero *lh =
            (lq >= 0 && lq < REALMRUN_FRONTEND_HERO_POOL)
                ? &fs->hero_pool[lq]
                : realmrun_frontend_active_hero_const(fs, side, NULL, NULL);

        switch (act) {
        case REALMRUN_HUD_ACT_CYCLE_HERO:
            hud_clear_spell_target(hud);
            if (lq < 0)
                (void)realmrun_frontend_cycle_active_hero(fs, side, 1);
            hud_mark_modal_rect(hud, REALMRUN_HUD_DLG_ABIL_X,
                                REALMRUN_HUD_DLG_ABIL_Y,
                                REALMRUN_HUD_DLG_ABIL_W,
                                REALMRUN_HUD_DLG_ABIL_H);
            if (out_res)
                *out_res = REALMRUN_HUD_RES_REDRAW;
            return REALMRUN_OK;
        case REALMRUN_HUD_ACT_UP:
        case REALMRUN_HUD_ACT_DOWN:
        case REALMRUN_HUD_ACT_LEFT:
        case REALMRUN_HUD_ACT_RIGHT: {
            int sl = hud->dialog.selected_slot;
            if (sl < 0 || sl > 10)
                sl = 0;
            if (act == REALMRUN_HUD_ACT_UP) {
                sl = (sl == 0) ? 10 : (sl - 1);
            } else if (act == REALMRUN_HUD_ACT_DOWN) {
                sl = (sl + 1) % 11;
            } else {
                if (sl < 5) sl += 5;
                else if (sl < 10) sl -= 5;
                else sl = 0;
            }
            hud->dialog.selected_slot = sl;
            if (sl == 10) {
                hud->dialog.selected_button = 1;
            } else if (lh && lh->has_class && !lh->skill_learned[sl] &&
                       lh->skill_ap_costs[sl] > 0u &&
                       lh->ap >= (int)lh->skill_ap_costs[sl] &&
                       lh->class_skills[sl].effect_code != 0) {
                hud->dialog.selected_button = 0;
            } else {
                hud->dialog.selected_button = 1;
            }
            hud_mark_modal_rect(hud, REALMRUN_HUD_DLG_ABIL_X,
                                REALMRUN_HUD_DLG_ABIL_Y,
                                REALMRUN_HUD_DLG_ABIL_W,
                                REALMRUN_HUD_DLG_ABIL_H);
            if (out_res)
                *out_res = REALMRUN_HUD_RES_REDRAW;
            return REALMRUN_OK;
        }
        case REALMRUN_HUD_ACT_CONFIRM: {
            int sl = hud->dialog.selected_slot;
            if (hud->dialog.selected_button == 0 && sl >= 0 && sl < 10 &&
                lh && lh->has_class && !lh->skill_learned[sl] &&
                lh->skill_ap_costs[sl] > 0u &&
                lh->ap >= (int)lh->skill_ap_costs[sl] &&
                lh->class_skills[sl].effect_code != 0) {
                if (realmrun_frontend_learn_hero_skill(fs, side, sl + 1) == REALMRUN_OK) {
                    int next_afford = -1;
                    for (int k = 0; k < REALMRUN_HERO_LEVELS; k++) {
                        uint16_t c = lh->skill_ap_costs[k];
                        if (!lh->skill_learned[k] && c > 0u && lh->ap >= (int)c &&
                            lh->class_skills[k].effect_code != 0) {
                            next_afford = k;
                            break;
                        }
                    }
                    if (next_afford >= 0) {
                        hud->dialog.selected_slot = next_afford;
                        hud->dialog.selected_button = 0;
                    } else {
                        hud->dialog.selected_button = 1;
                    }
                    hud_mark_rect(hud, 0, 0, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H);
                    if (out_res)
                        *out_res = REALMRUN_HUD_RES_REDRAW;
                    return REALMRUN_OK;
                }
            }
            /* FALLTHROUGH to close & preserve any unspent AP for next level */
        }
        /* FALLTHROUGH */
        case REALMRUN_HUD_ACT_BACK:
            /* Done with this hero (unspent AP stays banked). If another of
             * this player's heroes also levelled up, the next hud_sync opens
             * its own Level-Up screen. */
            realmrun_frontend_finish_levelup(fs, side);
            hud_mark_rect(hud, 0, 0, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H);
            memset(&hud->dialog, 0, sizeof(hud->dialog));
            hud->dialog.kind = REALMRUN_HUD_MODAL_NONE;
            if (out_res)
                *out_res = REALMRUN_HUD_RES_REDRAW;
            return REALMRUN_OK;
        default:
            return REALMRUN_OK;
        }
    }

    if (hud->dialog.kind == REALMRUN_HUD_MODAL_SPELLBOOK) {
        const realmrun_hero *sh =
            realmrun_frontend_active_hero_const(fs, cur, NULL, NULL);
        int scount = (int)realmrun_hero_spell_count(sh);
        switch (act) {
        case REALMRUN_HUD_ACT_UP:
        case REALMRUN_HUD_ACT_DOWN:
            if (scount > 0) {
                int dir = (act == REALMRUN_HUD_ACT_DOWN) ? 1 : (scount - 1);
                hud->dialog.selected_slot = (hud->dialog.selected_slot + dir) % scount;
                hud->dialog.selected_button = 0;
            }
            hud_mark_modal_rect(hud, REALMRUN_HUD_DLG_SMAL_X,
                                REALMRUN_HUD_DLG_SMAL_Y,
                                REALMRUN_HUD_DLG_SMAL_W,
                                REALMRUN_HUD_DLG_SMAL_H);
            if (out_res)
                *out_res = REALMRUN_HUD_RES_REDRAW;
            return REALMRUN_OK;
        case REALMRUN_HUD_ACT_LEFT:
        case REALMRUN_HUD_ACT_RIGHT:
            hud->dialog.selected_button ^= 1;
            hud_mark_modal_rect(hud, REALMRUN_HUD_DLG_SMAL_X,
                                REALMRUN_HUD_DLG_SMAL_Y,
                                REALMRUN_HUD_DLG_SMAL_W,
                                REALMRUN_HUD_DLG_SMAL_H);
            if (out_res)
                *out_res = REALMRUN_HUD_RES_REDRAW;
            return REALMRUN_OK;
        case REALMRUN_HUD_ACT_CONFIRM:
            if (hud->dialog.selected_button == 0 && scount > 0 &&
                hud->dialog.selected_slot >= 0 && hud->dialog.selected_slot < scount) {
                size_t sp_i = (size_t)hud->dialog.selected_slot;
                const char *sstem = realmrun_hero_spell_at(sh, sp_i);
                if (hud->spell_target_mode_enabled >= 0) {
                    const char *spname = sstem ? sstem : "";
                    int mcost = 4;
                    if (sstem && fs->gamedata) {
                        for (size_t sk = 0; sk < fs->gamedata->spl_count; sk++) {
                            const realmrun_spl *sr = &fs->gamedata->spls[sk];
                            if (realmrun_spell_stem_equals(fs->gamedata->spl_stems[sk], sstem) || realmrun_spell_stem_equals(sr->name, sstem)) {
                                if (sr->name[0]) spname = sr->name;
                                mcost = sr->mana_cost;
                                break;
                            }
                        }
                    }
                    if (g->sides[cur].mana < mcost) {
                        snprintf(hud->dialog.item_name, sizeof(hud->dialog.item_name), "NOT ENOUGH MANA TO CAST");
                        hud_mark_modal_rect(hud, REALMRUN_HUD_DLG_SMAL_X, REALMRUN_HUD_DLG_SMAL_Y, REALMRUN_HUD_DLG_SMAL_W, REALMRUN_HUD_DLG_SMAL_H);
                    } else {
                        int act_hid = -1;
                        (void)realmrun_frontend_active_hero_const(fs, cur, &act_hid, NULL);
                        hud->spell_target_hero_id = act_hid;
                        hud->spell_target_active = 1;
                        const realmrun_map_view *v = &fs->view;
                        int64_t tx = 0, ty = 0;
                        int cursor_tile_valid = 0;
                        if (hud->cursor_visible && g->map && v->tile_px > 0) {
                            int64_t x = (int64_t)hud->cursor_x - hud->map_dst_x;
                            int64_t y = (int64_t)hud->cursor_y - hud->map_dst_y;
                            int64_t cx = (x + v->scroll_x) / v->tile_px;
                            int64_t cy = (y + v->scroll_y) / v->tile_px;
                            if (x >= 0 && x < v->view_w && y >= 0 && y < v->view_h &&
                                cx >= 0 && cx < g->map->width && cy >= 0 && cy < g->map->height) {
                                tx = cx;
                                ty = cy;
                                cursor_tile_valid = 1;
                            }
                        }
                        if (!cursor_tile_valid) {
                            const realmrun_stack *sel = realmrun_stack_at_const(&g->stacks, hud->selected_stack_index);
                            if (sel && sel->used && g->map && sel->x < g->map->width && sel->y < g->map->height) {
                                tx = sel->x;
                                ty = sel->y;
                            } else if (g->map && g->map->width > 0 && g->map->height > 0 && v->tile_px > 0) {
                                tx = ((int64_t)v->scroll_x + v->view_w / 2) / v->tile_px;
                                ty = ((int64_t)v->scroll_y + v->view_h / 2) / v->tile_px;
                                if (tx < 0) tx = 0;
                                if (ty < 0) ty = 0;
                                if (tx >= g->map->width) tx = g->map->width - 1;
                                if (ty >= g->map->height) ty = g->map->height - 1;
                            }
                        }
                        hud->spell_target_tx = (uint16_t)tx;
                        hud->spell_target_ty = (uint16_t)ty;
                        hud->spell_target_error[0] = '\0';
                        hud->spell_target_idx = (int)sp_i;
                        snprintf(hud->spell_target_name, sizeof(hud->spell_target_name), "%s", spname);
                        memset(&hud->dialog, 0, sizeof(hud->dialog));
                        hud->dialog.kind = REALMRUN_HUD_MODAL_NONE;
                        hud_mark_rect(hud, 0, 0, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H);
                    }
                    if (out_res) *out_res = REALMRUN_HUD_RES_REDRAW;
                    return REALMRUN_OK;
                }
                unsigned tx = 0, ty = 0;
                const realmrun_stack *sel = realmrun_stack_at_const(&g->stacks, hud->selected_stack_index);
                if (sel && sel->used && sel->side == cur) {
                    tx = sel->x;
                    ty = sel->y;
                } else {
                    for (int si = 0; si < REALMRUN_STACK_POOL; si++) {
                        if (g->stacks.stacks[si].used && g->stacks.stacks[si].side == cur) {
                            tx = g->stacks.stacks[si].x;
                            ty = g->stacks.stacks[si].y;
                            break;
                        }
                    }
                }
                if (sstem && fs->gamedata && fs->gamedata->spl_count > 0) {
                    for (size_t sk = 0; sk < fs->gamedata->spl_count; sk++) {
                        if (realmrun_spell_stem_equals(fs->gamedata->spl_stems[sk], sstem) ||
                            realmrun_spell_stem_equals(fs->gamedata->spls[sk].name, sstem)) {
                            const realmrun_spl *sr = &fs->gamedata->spls[sk];
                            if (sr->effect_count > 0 &&
                                realmrun_spell_classify_effect(sr->effects[0].effect_code) ==
                                    REALMRUN_SPELL_SCOPE_ENEMY) {
                                for (int si = 0; si < REALMRUN_STACK_POOL; si++) {
                                    const realmrun_stack *es = &g->stacks.stacks[si];
                                    if (es->used && es->count > 0 &&
                                        es->side != cur && es->side != 0) {
                                        tx = es->x;
                                        ty = es->y;
                                        break;
                                    }
                                }
                            }
                            break;
                        }
                    }
                }
                realmrun_spell_cast_result cres;
                memset(&cres, 0, sizeof(cres));
                realmrun_err ce = realmrun_frontend_cast_hero_spell(
                    fs, cur, sp_i, tx, ty, &cres);
                if (ce == REALMRUN_OK) {
                    realmrun_frontend_sync_visible_ruins(fs, cur);
                    snprintf(hud->dialog.item_name, sizeof(hud->dialog.item_name),
                             "SPELL CAST! (-%d MANA)", cres.mana_spent);
                    hud_mark_rect(hud, 0, 0, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H);
                    if (out_res)
                        *out_res = REALMRUN_HUD_RES_SPELL_CAST;
                } else {
                    snprintf(hud->dialog.item_name, sizeof(hud->dialog.item_name),
                             "NOT ENOUGH MANA TO CAST");
                    hud_mark_modal_rect(hud, REALMRUN_HUD_DLG_SMAL_X,
                                        REALMRUN_HUD_DLG_SMAL_Y,
                                        REALMRUN_HUD_DLG_SMAL_W,
                                        REALMRUN_HUD_DLG_SMAL_H);
                    if (out_res)
                        *out_res = REALMRUN_HUD_RES_REDRAW;
                }
                return REALMRUN_OK;
            }
            /* FALLTHROUGH */
        case REALMRUN_HUD_ACT_BACK:
            hud_mark_modal_rect(hud, REALMRUN_HUD_DLG_SMAL_X,
                                REALMRUN_HUD_DLG_SMAL_Y,
                                REALMRUN_HUD_DLG_SMAL_W,
                                REALMRUN_HUD_DLG_SMAL_H);
            memset(&hud->dialog, 0, sizeof(hud->dialog));
            hud->dialog.kind = REALMRUN_HUD_MODAL_NONE;
            if (out_res)
                *out_res = REALMRUN_HUD_RES_REDRAW;
            return REALMRUN_OK;
        default:
            return REALMRUN_OK;
        }
    }

    if (hud->dialog.kind == REALMRUN_HUD_MODAL_QUEST) {
        int qslot = realmrun_frontend_active_quest_slot(fs, cur);
        switch (act) {
        case REALMRUN_HUD_ACT_LEFT:
        case REALMRUN_HUD_ACT_RIGHT:
            if (qslot < 0) {
                int dir = (act == REALMRUN_HUD_ACT_RIGHT) ? 1 : 2;
                hud->dialog.selected_slot = (hud->dialog.selected_slot + dir) % 3;
                hud->dialog.selected_button = 0;
            } else {
                int dir = (act == REALMRUN_HUD_ACT_RIGHT) ? 1 : 2;
                hud->dialog.selected_button = (hud->dialog.selected_button + dir) % 3;
            }
            hud_mark_modal_rect(hud, REALMRUN_HUD_DLG_SMAL_X,
                                REALMRUN_HUD_DLG_SMAL_Y,
                                REALMRUN_HUD_DLG_SMAL_W,
                                REALMRUN_HUD_DLG_SMAL_H);
            if (out_res)
                *out_res = REALMRUN_HUD_RES_REDRAW;
            return REALMRUN_OK;
        case REALMRUN_HUD_ACT_UP:
        case REALMRUN_HUD_ACT_DOWN:
            if (qslot < 0)
                hud->dialog.selected_button ^= 1;
            else
                hud->dialog.selected_button = (hud->dialog.selected_button + 1) % 3;
            hud_mark_modal_rect(hud, REALMRUN_HUD_DLG_SMAL_X,
                                REALMRUN_HUD_DLG_SMAL_Y,
                                REALMRUN_HUD_DLG_SMAL_W,
                                REALMRUN_HUD_DLG_SMAL_H);
            if (out_res)
                *out_res = REALMRUN_HUD_RES_REDRAW;
            return REALMRUN_OK;
        case REALMRUN_HUD_ACT_CONFIRM:
            if (qslot < 0) {
                if (hud->dialog.selected_button == 0) {
                    int diff = (hud->dialog.selected_slot >= 0)
                                   ? (hud->dialog.selected_slot % 3)
                                   : 0;
                    if (realmrun_frontend_take_quest_for_side(
                            fs, cur, (realmrun_quest_difficulty)diff, NULL)) {
                        hud->dialog.selected_button = 0; /* LOCATE */
                        hud_mark_modal_rect(hud, REALMRUN_HUD_DLG_SMAL_X,
                                            REALMRUN_HUD_DLG_SMAL_Y,
                                            REALMRUN_HUD_DLG_SMAL_W,
                                            REALMRUN_HUD_DLG_SMAL_H);
                        if (out_res)
                            *out_res = REALMRUN_HUD_RES_REDRAW;
                        return REALMRUN_OK;
                    }
                }
            } else {
                if (hud->dialog.selected_button == 0) {
                    /* LOCATE quest target on the map */
                    int tpx = (int)(fs->view.tile_px > 0 ? fs->view.tile_px : 48u);
                    int cx = (int)fs->quest_target_x[cur][qslot] * tpx -
                             fs->view.view_w / 2 + tpx / 2;
                    int cy = (int)fs->quest_target_y[cur][qslot] * tpx -
                             fs->view.view_h / 2 + tpx / 2;
                    (void)realmrun_frontend_session_scroll(
                        fs, cx - fs->view.scroll_x, cy - fs->view.scroll_y);
                    memset(&hud->dialog, 0, sizeof(hud->dialog));
                    hud->dialog.kind = REALMRUN_HUD_MODAL_NONE;
                    hud_mark_rect(hud, 0, 0, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H);
                    if (out_res)
                        *out_res = REALMRUN_HUD_RES_REDRAW;
                    return REALMRUN_OK;
                } else if (hud->dialog.selected_button == 1) {
                    (void)realmrun_frontend_cancel_side_quest(fs, cur, NULL);
                }
            }
            /* FALLTHROUGH */
        case REALMRUN_HUD_ACT_BACK:
            hud_mark_modal_rect(hud, REALMRUN_HUD_DLG_SMAL_X,
                                REALMRUN_HUD_DLG_SMAL_Y,
                                REALMRUN_HUD_DLG_SMAL_W,
                                REALMRUN_HUD_DLG_SMAL_H);
            memset(&hud->dialog, 0, sizeof(hud->dialog));
            hud->dialog.kind = REALMRUN_HUD_MODAL_NONE;
            if (out_res)
                *out_res = REALMRUN_HUD_RES_REDRAW;
            return REALMRUN_OK;
        default:
            return REALMRUN_OK;
        }
    }

    if (hud->dialog.kind == REALMRUN_HUD_MODAL_RUIN_RESULT) {
        if (act == REALMRUN_HUD_ACT_CONFIRM || act == REALMRUN_HUD_ACT_BACK) {
            hud_mark_modal_rect(hud, REALMRUN_HUD_DLG_SMAL_X,
                                REALMRUN_HUD_DLG_SMAL_Y,
                                REALMRUN_HUD_DLG_SMAL_W,
                                REALMRUN_HUD_DLG_SMAL_H);
            memset(&hud->dialog, 0, sizeof(hud->dialog));
            hud->dialog.kind = REALMRUN_HUD_MODAL_NONE;
            if (out_res)
                *out_res = REALMRUN_HUD_RES_REDRAW;
        }
        return REALMRUN_OK;
    }

    if (hud->dialog.kind == REALMRUN_HUD_MODAL_ITEM_PICKUP) {
        if (act == REALMRUN_HUD_ACT_CONFIRM || act == REALMRUN_HUD_ACT_BACK) {
            hud_mark_modal_rect(hud, REALMRUN_HUD_DLG_IPOP_X,
                                REALMRUN_HUD_DLG_IPOP_Y,
                                REALMRUN_HUD_DLG_IPOP_W,
                                REALMRUN_HUD_DLG_IPOP_H);
            memset(&hud->dialog, 0, sizeof(hud->dialog));
            hud->dialog.kind = REALMRUN_HUD_MODAL_NONE;
            if (out_res)
                *out_res = REALMRUN_HUD_RES_REDRAW;
        }
        return REALMRUN_OK;
    }

    if (hud->dialog.kind == REALMRUN_HUD_MODAL_HERO_INFO) {
        int btn_max = fs->opt_quests_off ? 3 : 4;
        int act_hid = -1;
        (void)realmrun_frontend_active_hero_const(fs, cur, &act_hid, NULL);
        int comp_hid = (act_hid >= 0)
            ? realmrun_frontend_companion_hero_on_tile(fs, cur, act_hid) : -1;
        if (comp_hid >= 0)
            btn_max = 5;
        if (act == REALMRUN_HUD_ACT_CYCLE_HERO ||
            act == REALMRUN_HUD_ACT_LEFT || act == REALMRUN_HUD_ACT_RIGHT ||
            act == REALMRUN_HUD_ACT_UP || act == REALMRUN_HUD_ACT_DOWN)
            hud->dialog.item_name[0] = '\0';
        switch (act) {
        case REALMRUN_HUD_ACT_CYCLE_HERO: {
            hud_clear_spell_target(hud);
            int nhid = realmrun_frontend_cycle_active_hero(fs, cur, 1);
            if (nhid >= 0) {
                uint16_t hk = (uint16_t)(REALMRUN_GAME_HERO_KIND_BASE + nhid);
                for (int si = 0; si < REALMRUN_STACK_POOL; si++) {
                    const realmrun_stack *st = &g->stacks.stacks[si];
                    if (!st->used || st->side != cur) continue;
                    for (int u = 0; u < st->count; u++) {
                        if (st->units[u].kind == hk) {
                            realmrun_hud_select_stack(hud, fs, si);
                            si = REALMRUN_STACK_POOL;
                            break;
                        }
                    }
                }
            }
            hud_mark_modal_rect(hud, REALMRUN_HUD_DLG_HINF_X, REALMRUN_HUD_DLG_HINF_Y,
                                REALMRUN_HUD_DLG_HINF_W, REALMRUN_HUD_DLG_HINF_H);
            if (out_res)
                *out_res = REALMRUN_HUD_RES_REDRAW;
            return REALMRUN_OK;
        }
        case REALMRUN_HUD_ACT_LEFT:
            hud->dialog.selected_slot = (hud->dialog.selected_slot + 3) & 3;
            hud_mark_modal_rect(hud, REALMRUN_HUD_DLG_HINF_X, REALMRUN_HUD_DLG_HINF_Y,
                                REALMRUN_HUD_DLG_HINF_W, REALMRUN_HUD_DLG_HINF_H);
            if (out_res)
                *out_res = REALMRUN_HUD_RES_REDRAW;
            return REALMRUN_OK;
        case REALMRUN_HUD_ACT_RIGHT:
            hud->dialog.selected_slot = (hud->dialog.selected_slot + 1) & 3;
            hud_mark_modal_rect(hud, REALMRUN_HUD_DLG_HINF_X, REALMRUN_HUD_DLG_HINF_Y,
                                REALMRUN_HUD_DLG_HINF_W, REALMRUN_HUD_DLG_HINF_H);
            if (out_res)
                *out_res = REALMRUN_HUD_RES_REDRAW;
            return REALMRUN_OK;
        case REALMRUN_HUD_ACT_UP:
            hud->dialog.selected_button =
                (hud->dialog.selected_button + btn_max - 1) % btn_max;
            if (comp_hid >= 0 && fs->opt_quests_off && hud->dialog.selected_button == 3)
                hud->dialog.selected_button = 2;
            hud_mark_modal_rect(hud, REALMRUN_HUD_DLG_HINF_X, REALMRUN_HUD_DLG_HINF_Y,
                                REALMRUN_HUD_DLG_HINF_W, REALMRUN_HUD_DLG_HINF_H);
            if (out_res)
                *out_res = REALMRUN_HUD_RES_REDRAW;
            return REALMRUN_OK;
        case REALMRUN_HUD_ACT_DOWN:
            hud->dialog.selected_button =
                (hud->dialog.selected_button + 1) % btn_max;
            if (comp_hid >= 0 && fs->opt_quests_off && hud->dialog.selected_button == 3)
                hud->dialog.selected_button = 4;
            hud_mark_modal_rect(hud, REALMRUN_HUD_DLG_HINF_X, REALMRUN_HUD_DLG_HINF_Y,
                                REALMRUN_HUD_DLG_HINF_W, REALMRUN_HUD_DLG_HINF_H);
            if (out_res)
                *out_res = REALMRUN_HUD_RES_REDRAW;
            return REALMRUN_OK;
        case REALMRUN_HUD_ACT_CONFIRM:
            if (hud->dialog.selected_button == 4 && comp_hid >= 0) {
                if (realmrun_frontend_trade_hero_item(fs, cur, act_hid,
                        hud->dialog.selected_slot, comp_hid) <= 0)
                    snprintf(hud->dialog.item_name, sizeof(hud->dialog.item_name),
                             "TRADE FAILED (EMPTY OR FULL)");
                else
                    hud->dialog.item_name[0] = '\0';
                hud_mark_modal_rect(hud, REALMRUN_HUD_DLG_HINF_X, REALMRUN_HUD_DLG_HINF_Y,
                                    REALMRUN_HUD_DLG_HINF_W, REALMRUN_HUD_DLG_HINF_H);
                if (out_res)
                    *out_res = REALMRUN_HUD_RES_REDRAW;
                return REALMRUN_OK;
            }
            if (hud->dialog.selected_button == 2) {
                /* Switch directly to DLG_ABIL Hero Skills / Level-Up */
                const realmrun_hero *ah =
                    realmrun_frontend_active_hero_const(fs, cur, NULL, NULL);
                int first_afford = 0, any_afford = 0;
                if (ah && ah->has_class) {
                    for (int sl = 0; sl < REALMRUN_HERO_LEVELS; sl++) {
                        uint16_t c = ah->skill_ap_costs[sl];
                        if (!ah->skill_learned[sl] && c > 0u && ah->ap >= (int)c &&
                            ah->class_skills[sl].effect_code != 0) {
                            first_afford = sl;
                            any_afford = 1;
                            break;
                        }
                    }
                }
                memset(&hud->dialog, 0, sizeof(hud->dialog));
                hud->dialog.kind = REALMRUN_HUD_MODAL_HERO_LEVELUP;
                hud->dialog.target_side = cur;
                hud->dialog.selected_slot = first_afford;
                hud->dialog.selected_button = any_afford ? 0 : 1;
                hud_mark_modal_rect(hud, REALMRUN_HUD_DLG_ABIL_X, REALMRUN_HUD_DLG_ABIL_Y,
                                    REALMRUN_HUD_DLG_ABIL_W, REALMRUN_HUD_DLG_ABIL_H);
                if (out_res)
                    *out_res = REALMRUN_HUD_RES_REDRAW;
                return REALMRUN_OK;
            }
            if (hud->dialog.selected_button == 3 && !fs->opt_quests_off) {
                memset(&hud->dialog, 0, sizeof(hud->dialog));
                hud->dialog.kind = REALMRUN_HUD_MODAL_QUEST;
                hud->dialog.target_side = cur;
                hud->dialog.selected_slot = 0;
                hud->dialog.selected_button = 0;
                hud_mark_modal_rect(hud, REALMRUN_HUD_DLG_SMAL_X, REALMRUN_HUD_DLG_SMAL_Y,
                                    REALMRUN_HUD_DLG_SMAL_W, REALMRUN_HUD_DLG_SMAL_H);
                if (out_res)
                    *out_res = REALMRUN_HUD_RES_REDRAW;
                return REALMRUN_OK;
            }
            if (hud->dialog.selected_button == 0) {
                unsigned drop_x = 0, drop_y = 0;
                int found_pos = 0;
                const realmrun_stack *sel =
                    realmrun_stack_at_const(&g->stacks, hud->selected_stack_index);
                if (sel && sel->used && sel->count > 0 && sel->side == cur) {
                    drop_x = sel->x;
                    drop_y = sel->y;
                    found_pos = 1;
                }
                for (int i = 0; !found_pos && i < REALMRUN_STACK_POOL; i++) {
                    const realmrun_stack *st = &g->stacks.stacks[i];
                    if (st->used && st->count > 0 && st->side == cur) {
                        drop_x = st->x;
                        drop_y = st->y;
                        found_pos = 1;
                    }
                }
                for (int ci = 0; !found_pos && ci < g->cities.count; ci++) {
                    const realmrun_city *c = &g->cities.cities[ci];
                    if (c->side == cur) {
                        drop_x = c->x;
                        drop_y = c->y;
                        found_pos = 1;
                    }
                }
                if (found_pos &&
                    realmrun_frontend_drop_hero_item(fs, cur,
                                                     hud->dialog.selected_slot,
                                                     drop_x, drop_y)) {
                    hud_mark_rect(hud, 0, 0, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H);
                } else {
                    hud_mark_modal_rect(hud, REALMRUN_HUD_DLG_HINF_X, REALMRUN_HUD_DLG_HINF_Y,
                                        REALMRUN_HUD_DLG_HINF_W, REALMRUN_HUD_DLG_HINF_H);
                }
                if (out_res)
                    *out_res = REALMRUN_HUD_RES_REDRAW;
                return REALMRUN_OK;
            }
            hud_mark_modal_rect(hud, REALMRUN_HUD_DLG_HINF_X, REALMRUN_HUD_DLG_HINF_Y,
                                REALMRUN_HUD_DLG_HINF_W, REALMRUN_HUD_DLG_HINF_H);
            memset(&hud->dialog, 0, sizeof(hud->dialog));
            hud->dialog.kind = REALMRUN_HUD_MODAL_NONE;
            if (out_res)
                *out_res = REALMRUN_HUD_RES_REDRAW;
            return REALMRUN_OK;
        case REALMRUN_HUD_ACT_BACK:
            hud_mark_modal_rect(hud, REALMRUN_HUD_DLG_HINF_X, REALMRUN_HUD_DLG_HINF_Y,
                                REALMRUN_HUD_DLG_HINF_W, REALMRUN_HUD_DLG_HINF_H);
            memset(&hud->dialog, 0, sizeof(hud->dialog));
            hud->dialog.kind = REALMRUN_HUD_MODAL_NONE;
            if (out_res)
                *out_res = REALMRUN_HUD_RES_REDRAW;
            return REALMRUN_OK;
        default:
            return REALMRUN_OK;
        }
    }

    if (hud->dialog.kind == REALMRUN_HUD_MODAL_VICTORY) {
        /* City-conquest Victory view (W3CP F-08): every action except
         * CONFIRM/BACK is ignored; closing acknowledges the journal. */
        if (act == REALMRUN_HUD_ACT_CONFIRM || act == REALMRUN_HUD_ACT_BACK) {
            if (realmrun_victory_view_apply(&hud->victory,
                                            REALMRUN_VICTORY_ACT_CLOSE) ==
                REALMRUN_VICTORY_RESULT_CLOSE) {
                hud_mark_modal_rect(hud, REALMRUN_HUD_VICTORY_MODAL_X,
                                    REALMRUN_HUD_VICTORY_MODAL_Y,
                                    REALMRUN_HUD_VICTORY_MODAL_W,
                                    REALMRUN_HUD_VICTORY_MODAL_H);
                memset(&hud->dialog, 0, sizeof(hud->dialog));
                hud->dialog.kind = REALMRUN_HUD_MODAL_NONE;
                realmrun_frontend_session_ack_conquest(fs);
                if (out_res)
                    *out_res = REALMRUN_HUD_RES_REDRAW;
            }
        }
        return REALMRUN_OK;
    }

    if (hud->dialog.kind == REALMRUN_HUD_MODAL_INCOMING_PEACE) {
        switch (act) {
        case REALMRUN_HUD_ACT_LEFT:
        case REALMRUN_HUD_ACT_RIGHT:
        case REALMRUN_HUD_ACT_UP:
        case REALMRUN_HUD_ACT_DOWN:
            hud->dialog.selected_button ^= 1;
            hud_mark_modal_rect(hud, REALMRUN_HUD_INCOMING_MODAL_X, REALMRUN_HUD_INCOMING_MODAL_Y,
                                REALMRUN_HUD_INCOMING_MODAL_W, REALMRUN_HUD_INCOMING_MODAL_H);
            if (out_res)
                *out_res = REALMRUN_HUD_RES_REDRAW;
            return REALMRUN_OK;

        case REALMRUN_HUD_ACT_CONFIRM:
        case REALMRUN_HUD_ACT_BACK: {
            int s = hud->dialog.target_side;
            int accepted = (act == REALMRUN_HUD_ACT_CONFIRM && hud->dialog.selected_button == 0);
            if (accepted) {
                realmrun_diplo_accept_peace(&fs->session.diplomacy, s, cur);
            } else {
                if (s >= 1 && s < REALMRUN_GAME_MAX_SIDES)
                    hud->declined_peace_mask |= (uint16_t)(1u << (unsigned)s);
            }
            int next_s = hud_find_next_incoming_peace(hud, fs, cur, s);
            if (next_s >= 1) {
                hud->dialog.kind = REALMRUN_HUD_MODAL_INCOMING_PEACE;
                hud->dialog.target_side = next_s;
                hud->dialog.selected_button = 0;
            } else {
                memset(&hud->dialog, 0, sizeof(hud->dialog));
                hud->dialog.kind = REALMRUN_HUD_MODAL_NONE;
            }
            hud->peace_pending = hud_compute_peace_pending(hud, fs, cur);
            hud_mark_modal_rect(hud, REALMRUN_HUD_INCOMING_MODAL_X, REALMRUN_HUD_INCOMING_MODAL_Y,
                                REALMRUN_HUD_INCOMING_MODAL_W, REALMRUN_HUD_INCOMING_MODAL_H);
            hud_mark_rect(hud, 0, 0, REALMRUN_HUD_FB_W, REALMRUN_HUD_STRIP_H);
            if (out_res) {
                *out_res = accepted ? REALMRUN_HUD_RES_PEACE_ACCEPTED
                                    : REALMRUN_HUD_RES_REDRAW;
            }
            return REALMRUN_OK;
        }

        default:
            return REALMRUN_OK;
        }
    }

    if (hud->dialog.kind == REALMRUN_HUD_MODAL_OFFER_PEACE) {
        switch (act) {
        case REALMRUN_HUD_ACT_LEFT:
            if (hud->dialog.eligible_count > 0) {
                hud->dialog.eligible_index =
                    (hud->dialog.eligible_index + hud->dialog.eligible_count - 1) %
                    hud->dialog.eligible_count;
                hud->dialog.target_side =
                    hud->dialog.eligible_targets[hud->dialog.eligible_index];
            }
            hud_mark_modal_rect(hud, REALMRUN_HUD_OFFER_MODAL_X, REALMRUN_HUD_OFFER_MODAL_Y,
                                REALMRUN_HUD_OFFER_MODAL_W, REALMRUN_HUD_OFFER_MODAL_H);
            if (out_res)
                *out_res = REALMRUN_HUD_RES_REDRAW;
            return REALMRUN_OK;

        case REALMRUN_HUD_ACT_RIGHT:
            if (hud->dialog.eligible_count > 0) {
                hud->dialog.eligible_index =
                    (hud->dialog.eligible_index + 1) % hud->dialog.eligible_count;
                hud->dialog.target_side =
                    hud->dialog.eligible_targets[hud->dialog.eligible_index];
            }
            hud_mark_modal_rect(hud, REALMRUN_HUD_OFFER_MODAL_X, REALMRUN_HUD_OFFER_MODAL_Y,
                                REALMRUN_HUD_OFFER_MODAL_W, REALMRUN_HUD_OFFER_MODAL_H);
            if (out_res)
                *out_res = REALMRUN_HUD_RES_REDRAW;
            return REALMRUN_OK;

        case REALMRUN_HUD_ACT_UP:
        case REALMRUN_HUD_ACT_DOWN:
            hud->dialog.selected_button ^= 1;
            hud_mark_modal_rect(hud, REALMRUN_HUD_OFFER_MODAL_X, REALMRUN_HUD_OFFER_MODAL_Y,
                                REALMRUN_HUD_OFFER_MODAL_W, REALMRUN_HUD_OFFER_MODAL_H);
            if (out_res)
                *out_res = REALMRUN_HUD_RES_REDRAW;
            return REALMRUN_OK;

        case REALMRUN_HUD_ACT_CONFIRM:
            if (hud->dialog.selected_button == 0) {
                int target = hud->dialog.target_side;
                realmrun_diplo_offer_peace(&fs->session.diplomacy, cur, target);
                memset(&hud->dialog, 0, sizeof(hud->dialog));
                hud->dialog.kind = REALMRUN_HUD_MODAL_NONE;
                hud_mark_modal_rect(hud, REALMRUN_HUD_OFFER_MODAL_X, REALMRUN_HUD_OFFER_MODAL_Y,
                                    REALMRUN_HUD_OFFER_MODAL_W, REALMRUN_HUD_OFFER_MODAL_H);
                hud_mark_rect(hud, 0, 0, REALMRUN_HUD_FB_W, REALMRUN_HUD_STRIP_H);
                if (out_res)
                    *out_res = REALMRUN_HUD_RES_PEACE_OFFERED;
                return REALMRUN_OK;
            }
            /* fall through for selected_button == 1 (Cancel) */
            /* FALLTHROUGH */
        case REALMRUN_HUD_ACT_BACK:
            memset(&hud->dialog, 0, sizeof(hud->dialog));
            hud->dialog.kind = REALMRUN_HUD_MODAL_NONE;
            hud_mark_modal_rect(hud, REALMRUN_HUD_OFFER_MODAL_X, REALMRUN_HUD_OFFER_MODAL_Y,
                                REALMRUN_HUD_OFFER_MODAL_W, REALMRUN_HUD_OFFER_MODAL_H);
            if (out_res)
                *out_res = REALMRUN_HUD_RES_REDRAW;
            return REALMRUN_OK;

        default:
            return REALMRUN_OK;
        }
    }

    if (hud->dialog.kind == REALMRUN_HUD_MODAL_CITY_CAPTURE) {
        /* 2x2 capture disposition grid (FORMATS S-M4-02):
         *   0 = OCCUPY   1 = PILLAGE
         *   2 = SACK     3 = RAZE
         * LEFT/RIGHT toggles column, UP/DOWN toggles row. BACK defaults to
         * OCCUPY (city is already taken -- there is no cancel). */
        int mx = REALMRUN_HUD_DLG_SMAL_X;
        int my = REALMRUN_HUD_DLG_SMAL_Y;
        int mw = REALMRUN_HUD_DLG_SMAL_W;
        int mh = REALMRUN_HUD_DLG_SMAL_H;
        int side = hud->dialog.target_side;

        switch (act) {
        case REALMRUN_HUD_ACT_LEFT:
        case REALMRUN_HUD_ACT_RIGHT:
            hud->dialog.selected_button ^= 1;
            hud->dialog.selected_button &= 3;
            hud_mark_modal_rect(hud, mx, my, mw, mh);
            if (out_res)
                *out_res = REALMRUN_HUD_RES_REDRAW;
            return REALMRUN_OK;

        case REALMRUN_HUD_ACT_UP:
        case REALMRUN_HUD_ACT_DOWN:
            hud->dialog.selected_button ^= 2;
            hud->dialog.selected_button &= 3;
            hud_mark_modal_rect(hud, mx, my, mw, mh);
            if (out_res)
                *out_res = REALMRUN_HUD_RES_REDRAW;
            return REALMRUN_OK;

        case REALMRUN_HUD_ACT_CONFIRM:
        case REALMRUN_HUD_ACT_BACK: {
            realmrun_capture_disposition disp = (act == REALMRUN_HUD_ACT_CONFIRM)
                ? (realmrun_capture_disposition)(hud->dialog.selected_button & 3)
                : REALMRUN_CAPTURE_OCCUPY;
            const realmrun_city *prev_c =
                realmrun_city_at_const(&g->cities, hud->dialog.city_index);
            int prev_owner = prev_c ? prev_c->side : 0;
            if (realmrun_game_capture_city_disposition(
                    g, hud->dialog.city_index, side, disp, NULL) == REALMRUN_OK &&
                disp == REALMRUN_CAPTURE_RAZE &&
                prev_owner >= 1 && prev_owner != side) {
                realmrun_diplo_record_razing(&fs->session.diplomacy,
                                             side, prev_owner, 1);
            }
            if (prev_c) realmrun_frontend_notify_sfx_at(fs, REALMRUN_SFX_CITY_CAPTURE, prev_c->x, prev_c->y);
            else realmrun_frontend_notify_sfx(fs, REALMRUN_SFX_CITY_CAPTURE);
            memset(&hud->dialog, 0, sizeof(hud->dialog));
            hud->dialog.kind = REALMRUN_HUD_MODAL_NONE;
            hud_mark_rect(hud, 0, 0, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H);
            if (out_res)
                *out_res = REALMRUN_HUD_RES_REDRAW;
            return REALMRUN_OK;
        }

        default:
            return REALMRUN_OK;
        }
    }

    if (hud->dialog.kind == REALMRUN_HUD_MODAL_CITY_OPS) {
        /* P1-CITY-OPS manage screen: rows = the city's production slots, then
         * UPGRADE, BUY SLOT and VECTOR. UP/DOWN move the cursor, CONFIRM runs
         * the highlighted row through the core game layer, BACK closes. */
        int mx = REALMRUN_HUD_DLG_SMAL_X;
        int my = REALMRUN_HUD_DLG_SMAL_Y;
        int mw = REALMRUN_HUD_DLG_SMAL_W;
        int mh = REALMRUN_HUD_DLG_SMAL_H;
        realmrun_city *c = realmrun_city_at(&g->cities, hud->dialog.city_index);
        realmrun_hud_peace_dialog *dlg = &hud->dialog;
        int ci = dlg->city_index;

        if (act == REALMRUN_HUD_ACT_UP || act == REALMRUN_HUD_ACT_DOWN || act == REALMRUN_HUD_ACT_LEFT || act == REALMRUN_HUD_ACT_RIGHT || act == REALMRUN_HUD_ACT_BACK || act == REALMRUN_HUD_ACT_CONFIRM)
            dlg->item_name[0] = '\0';

        int big_art = (hud->dlg_big_art && hud->dlg_big_art->pixels);
        int was_big = big_art || dlg->city_ops_mode != 0 || (c && c->razed);
        if (was_big) {
            int close = !c;
            int full_redraw = 0;
            int vertical = act == REALMRUN_HUD_ACT_UP || act == REALMRUN_HUD_ACT_DOWN;
            int horizontal = act == REALMRUN_HUD_ACT_LEFT || act == REALMRUN_HUD_ACT_RIGHT;
            int step = act == REALMRUN_HUD_ACT_UP ? -1 : 1;

            if (c && (c->razed || dlg->city_ops_mode == 3)) {
                if (vertical || horizontal) {
                    dlg->selected_button ^= 1;
                } else if (c->razed) {
                    if (act == REALMRUN_HUD_ACT_BACK || (act == REALMRUN_HUD_ACT_CONFIRM && dlg->selected_button == 1)) {
                        close = 1;
                    } else if (act == REALMRUN_HUD_ACT_CONFIRM && dlg->selected_button == 0) {
                        if (realmrun_game_rebuild_city(g, ci, g->current) == REALMRUN_OK) {
                            dlg->city_ops_mode = 0;
                            dlg->city_ops_scroll = 0;
                            /* Focus row 0, or UPGRADE LEVEL for empty big art. */
                            dlg->selected_slot = (big_art && c->prod_count == 0) ? -1 : 0;
                            dlg->selected_button = 0;
                            full_redraw = 1;
                        } else {
                            snprintf(dlg->item_name, sizeof(dlg->item_name), "REBUILD FAILED (NEED 200G)");
                        }
                    }
                } else if (act == REALMRUN_HUD_ACT_CONFIRM && dlg->selected_button == 0) {
                    if (c->side == g->current && !c->razed) {
                        hud_raze_city_and_clear(g, ci);
                        full_redraw = 1;
                    }
                    close = 1;
                } else if (act == REALMRUN_HUD_ACT_BACK || act == REALMRUN_HUD_ACT_CONFIRM) {
                    dlg->city_ops_mode = 0;
                    dlg->selected_slot = big_art ? -1 : c->prod_count + 4;
                    dlg->selected_button = big_art ? 4 : 0;
                }
            } else if (c && dlg->city_ops_mode == 0) {
                if (dlg->selected_slot >= c->prod_count)
                    dlg->selected_slot = -1;
                if (act == REALMRUN_HUD_ACT_LEFT) {
                    dlg->selected_slot = c->prod_count > 0 ? 0 : -1;
                } else if (act == REALMRUN_HUD_ACT_RIGHT) {
                    dlg->selected_slot = -1;
                } else if (vertical) {
                    if (dlg->selected_slot >= 0) {
                        int rows = c->prod_count > 0 ? c->prod_count : 1;
                        dlg->selected_slot = (dlg->selected_slot + step + rows) % rows;
                    } else {
                        dlg->selected_button = (dlg->selected_button + step + 6) % 6;
                    }
                } else if (act == REALMRUN_HUD_ACT_BACK) {
                    close = 1;
                } else if (act == REALMRUN_HUD_ACT_CONFIRM) {
                    if (dlg->selected_slot >= 0) {
                        if (realmrun_game_select_production(g, ci, dlg->selected_slot) != REALMRUN_OK)
                            snprintf(dlg->item_name, sizeof(dlg->item_name), "PRODUCTION CHANGE FAILED");
                    } else {
                        switch (dlg->selected_button) {
                        case 0:
                            if (realmrun_game_upgrade_city(g, ci) != REALMRUN_OK)
                                snprintf(dlg->item_name, sizeof(dlg->item_name), "UPGRADE FAILED (GOLD/MAX)");
                            break;
                        case 1:
                            if (realmrun_game_upgrade_walls(g, ci) != REALMRUN_OK)
                                snprintf(dlg->item_name, sizeof(dlg->item_name), "UPGRADE FAILED (GOLD/MAX)");
                            break;
                        case 2:
                        case 3: {
                            dlg->city_ops_mode = dlg->selected_button - 1;
                            int vidx = dlg->city_ops_mode == 2
                                ? hud_city_vector_index_for_dest(g, ci, c->vector_to) : 0;
                            dlg->selected_slot = vidx;
                            dlg->city_ops_scroll = (vidx / 8) * 8;
                            break;
                        }
                        case 4:
                            dlg->city_ops_mode = 3;
                            dlg->selected_button = 1;
                            break;
                        case 5:
                            close = 1;
                            break;
                        }
                    }
                }
            } else if (c) {
                int buy = dlg->city_ops_mode == 1;
                int count = buy ? hud_city_buy_list_count(g, c)
                                : hud_city_vector_dest_count(g, ci);
                if ((vertical || horizontal) && count > 0) {
                    int delta = vertical ? step : (act == REALMRUN_HUD_ACT_LEFT ? -8 : 8);
                    int slot = dlg->selected_slot + delta;
                    if (slot < 0) slot = 0;
                    if (slot >= count) slot = count - 1;
                    dlg->selected_slot = slot;
                    dlg->city_ops_scroll = (slot / 8) * 8;
                } else if (act == REALMRUN_HUD_ACT_BACK || act == REALMRUN_HUD_ACT_CONFIRM) {
                    int done = (act == REALMRUN_HUD_ACT_BACK);
                    if (act == REALMRUN_HUD_ACT_CONFIRM && buy && count == 0) {
                        snprintf(hud->dialog.item_name, sizeof(hud->dialog.item_name), "NO ELIGIBLE UNITS TO PURCHASE");
                        full_redraw = 1;
                    }
                    if (act == REALMRUN_HUD_ACT_CONFIRM && dlg->selected_slot >= 0 && dlg->selected_slot < count) {
                        if (buy) {
                            const char *tag = hud_city_buy_tag_at(g, c, dlg->selected_slot);
                            if (tag) {
                                if (realmrun_game_buy_prod_slot(g, ci, tag) == REALMRUN_OK)
                                    done = 1;
                                else
                                    snprintf(dlg->item_name, sizeof(dlg->item_name), c->prod_count >= REALMRUN_CITY_PROD_SLOTS ? "PRODUCTION SLOTS FULL" : "BUY FAILED (INSUFFICIENT GOLD)");
                            }
                        } else {
                            int dest = hud_city_vector_dest_at(g, ci, dlg->selected_slot);
                            if (realmrun_game_set_vector(g, ci, dest) == REALMRUN_OK) {
                                done = 1;
                                full_redraw = 1;
                            } else snprintf(dlg->item_name, sizeof(dlg->item_name), "VECTOR FAILED");
                        }
                    }
                    if (done) {
                        dlg->city_ops_mode = 0;
                        dlg->city_ops_scroll = 0;
                        dlg->selected_slot = big_art ? -1
                            : (buy ? c->prod_count + 1 : c->prod_count + 2);
                        dlg->selected_button = big_art ? (buy ? 2 : 3) : 0;
                    }
                }
            }

            if (close)
                memset(dlg, 0, sizeof(*dlg));
            if (full_redraw)
                hud_mark_rect(hud, 0, 0, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H);
            else
                hud_mark_modal_rect(hud, 10, 10, 620, 460);
            if (out_res)
                *out_res = REALMRUN_HUD_RES_REDRAW;
            return REALMRUN_OK;
        }

        switch (act) {
        case REALMRUN_HUD_ACT_UP:
        case REALMRUN_HUD_ACT_DOWN: {
            if (!c) break;
            int rows = c->prod_count + 5;
            hud->dialog.item_name[0] = '\0';
            if (act == REALMRUN_HUD_ACT_UP)
                hud->dialog.selected_slot = hud->dialog.selected_slot > 0
                    ? hud->dialog.selected_slot - 1 : rows - 1;
            else
                hud->dialog.selected_slot = (hud->dialog.selected_slot + 1) % rows;
            hud_mark_modal_rect(hud, mx, my, mw, mh);
            if (out_res)
                *out_res = REALMRUN_HUD_RES_REDRAW;
            return REALMRUN_OK;
        }

        case REALMRUN_HUD_ACT_BACK:
            memset(&hud->dialog, 0, sizeof(hud->dialog));
            hud->dialog.kind = REALMRUN_HUD_MODAL_NONE;
            hud_mark_modal_rect(hud, mx, my, mw, mh);
            if (out_res)
                *out_res = REALMRUN_HUD_RES_REDRAW;
            return REALMRUN_OK;

        case REALMRUN_HUD_ACT_CONFIRM: {
            if (!c) break;
            int row = hud->dialog.selected_slot;
            if (row < c->prod_count) {
                if (realmrun_game_select_production(g, hud->dialog.city_index, row) != REALMRUN_OK)
                    snprintf(dlg->item_name, sizeof(dlg->item_name), "PRODUCTION CHANGE FAILED");
            } else if (row == c->prod_count) {
                if (realmrun_game_upgrade_city(g, hud->dialog.city_index) != REALMRUN_OK)
                    snprintf(dlg->item_name, sizeof(dlg->item_name),
                             "UPGRADE FAILED (GOLD/MAX)");
            } else if (row == c->prod_count + 1) {
                dlg->city_ops_mode = 1;
                dlg->city_ops_scroll = 0;
                dlg->selected_slot = 0;
                hud_mark_modal_rect(hud, 10, 10, 620, 460);
            } else if (row == c->prod_count + 2) {
                dlg->city_ops_mode = 2;
                int vidx = hud_city_vector_index_for_dest(g, ci, c->vector_to);
                dlg->selected_slot = vidx;
                dlg->city_ops_scroll = (vidx / 8) * 8;
                hud_mark_modal_rect(hud, 10, 10, 620, 460);
            } else if (row == c->prod_count + 3) {
                if (realmrun_game_upgrade_walls(g, hud->dialog.city_index) != REALMRUN_OK)
                    snprintf(dlg->item_name, sizeof(dlg->item_name),
                             "UPGRADE FAILED (GOLD/MAX)");
            } else if (row == c->prod_count + 4) {
                hud->dialog.city_ops_mode = 3;
                hud->dialog.selected_button = 1;
                hud_mark_modal_rect(hud, 10, 10, 620, 460);
            }
            hud_mark_modal_rect(hud, mx, my, mw, mh);
            if (out_res)
                *out_res = REALMRUN_HUD_RES_REDRAW;
            return REALMRUN_OK;
        }

        default:
            return REALMRUN_OK;
        }

        /* City vanished (bad index): close the dialog. */
        memset(&hud->dialog, 0, sizeof(hud->dialog));
        hud->dialog.kind = REALMRUN_HUD_MODAL_NONE;
        hud_mark_modal_rect(hud, mx, my, mw, mh);
        if (out_res)
            *out_res = REALMRUN_HUD_RES_REDRAW;
        return REALMRUN_OK;
    }

    if (hud->dialog.kind == REALMRUN_HUD_MODAL_SPLIT)
        return realmrun_hud_split_dialog_action(hud, act, out_res);

    if (hud->dialog.kind == REALMRUN_HUD_MODAL_SEARCH_RUIN) {
        /* Ruin-search confirm dialog (W3CP audit item 12): LEFT/RIGHT (and
         * UP/DOWN) toggle SEARCH/CANCEL; CONFIRM runs the core action layer
         * (ruin_search.c), never any model maths here. */
        int mx = REALMRUN_HUD_RUIN_MODAL_X;
        int my = REALMRUN_HUD_RUIN_MODAL_Y;
        int mw = REALMRUN_HUD_RUIN_MODAL_W;
        int mh = REALMRUN_HUD_RUIN_MODAL_H;
        realmrun_ruin_search_outcome outcome;

        switch (act) {
        case REALMRUN_HUD_ACT_LEFT:
        case REALMRUN_HUD_ACT_RIGHT:
        case REALMRUN_HUD_ACT_UP:
        case REALMRUN_HUD_ACT_DOWN:
            hud->dialog.selected_button ^= 1;
            hud_mark_modal_rect(hud, mx, my, mw, mh);
            if (out_res)
                *out_res = REALMRUN_HUD_RES_REDRAW;
            return REALMRUN_OK;

        case REALMRUN_HUD_ACT_CONFIRM:
            if (hud->dialog.selected_button != 0) {
                /* CANCEL selected: behave like BACK. */
                memset(&hud->dialog, 0, sizeof(hud->dialog));
                hud->dialog.kind = REALMRUN_HUD_MODAL_NONE;
                hud_mark_modal_rect(hud, mx, my, mw, mh);
                if (out_res)
                    *out_res = REALMRUN_HUD_RES_REDRAW;
                return REALMRUN_OK;
            }
            {
                unsigned rx = 0, ry = 0;
                const realmrun_stack *pre_sel =
                    realmrun_stack_at_const(&g->stacks, hud->selected_stack_index);
                if (pre_sel && pre_sel->used) {
                    rx = pre_sel->x;
                    ry = pre_sel->y;
                    int ridx = realmrun_ruin_search_index_at(fs->scn, pre_sel->x, pre_sel->y);
                    realmrun_placement rp;
                    if (ridx >= 0 && fs->scene.ruins &&
                        (unsigned)ridx < fs->scene.ruins->count &&
                        !realmrun_ruin_search_done(&fs->ruin_search, ridx) &&
                        realmrun_placement_get(fs->scene.ruins, (uint16_t)ridx, &rp) == REALMRUN_OK &&
                        realmrun_frontend_name_has_sage(rp.name) &&
                        realmrun_ruin_search_preview(&fs->ruin_search, fs->scn, g, cur,
                                                    hud->selected_stack_index) == REALMRUN_RUIN_SEARCH_OK) {
                        realmrun_hud_open_sage(hud, ridx);
                        if (out_res)
                            *out_res = REALMRUN_HUD_RES_REDRAW;
                        return REALMRUN_OK;
                    }
                }
                if (realmrun_ruin_search_apply(&fs->ruin_search, fs->scn, g, cur,
                                               hud->selected_stack_index, NULL,
                                               &outcome) == REALMRUN_RUIN_SEARCH_OK) {
                    realmrun_frontend_mark_ruin_seen_searched(fs, cur, outcome.ruin_index);
                    realmrun_item granted_item;
                    uint8_t granted_icon = 10u;
                    int was_dropped = 0;
                    memset(&granted_item, 0, sizeof(granted_item));
                    realmrun_frontend_notify_sfx_at(fs, REALMRUN_SFX_RUIN_SEARCH, rx, ry);

                    if (cur >= 1 && cur < REALMRUN_GAME_MAX_SIDES) {
                        long sxp = realmrun_hero_xp_for_event(
                            g->rules, REALMRUN_HERO_XP_SEARCHING);
                        if (sxp <= 0) sxp = 2;
                        if (outcome.roll.kind != REALMRUN_RUIN_DEATH) {
                            (void)realmrun_frontend_award_side_hero_xp(
                                fs, cur, hud->selected_stack_index, sxp);
                            (void)realmrun_frontend_check_step_events(
                                fs, cur, hud->selected_stack_index, rx, ry, NULL);
                        }
                    }
                    if (outcome.roll.kind == REALMRUN_RUIN_DEATH) {
                        /* realmrun_frontend_sync_heroes detects the freed hero stack,
                         * drops all of that hero's items at their last tile, and updates
                         * side_active_hero; calling drop_all_hero_items again afterward
                         * would strip another surviving hero or duplicate the drop. */
                        realmrun_frontend_sync_heroes(fs);
                        realmrun_hud_select_stack(hud, fs, -1);
                    } else {
                        int got_preset = realmrun_frontend_claim_ruin_items(
                            fs, outcome.ruin_index, cur, rx, ry,
                            &granted_item, &granted_icon, &was_dropped);
                        if (got_preset > 0) {
                            outcome.roll.kind = REALMRUN_RUIN_ITEM;
                        } else if (outcome.roll.kind == REALMRUN_RUIN_ITEM) {
                            realmrun_frontend_grant_random_item(
                                fs, cur, rx, ry, &granted_item,
                                &granted_icon, &was_dropped);
                        }
                    }

                    memset(&hud->dialog, 0, sizeof(hud->dialog));
                    if (hud->dlg_smal_art && hud->dlg_smal_art->pixels) {
                        hud->dialog.kind = REALMRUN_HUD_MODAL_RUIN_RESULT;
                        hud->dialog.ruin_kind = (int)outcome.roll.kind;
                        hud->dialog.ruin_amount = outcome.roll.amount;
                        hud->dialog.item_dropped = was_dropped;
                        hud->dialog.item_icon = granted_icon;
                        hud->dialog.item_value = granted_item.value;
                        hud->dialog.item_bonus = (int)granted_item.combat_bonus;
                        snprintf(hud->dialog.item_name, sizeof(hud->dialog.item_name),
                                 "%.32s", granted_item.name[0]
                                              ? granted_item.name
                                              : "ANCIENT ARTIFACT");
                        for (char *p = hud->dialog.item_name; *p; p++) {
                            if (*p >= 'a' && *p <= 'z')
                                *p = (char)(*p - 32);
                        }
                    } else {
                        hud->dialog.kind = REALMRUN_HUD_MODAL_NONE;
                    }
                    hud_mark_modal_rect(hud, mx, my, mw, mh);
                    hud_mark_rect(hud, 0, 0, REALMRUN_HUD_FB_W, REALMRUN_HUD_STRIP_H);
                    if (out_res)
                        *out_res = REALMRUN_HUD_RES_RUIN_SEARCHED;
                    return REALMRUN_OK;
                } else {
                    /* e.g. the stack moved/died or the ruin was searched since the
                     * dialog opened: close + chip, exactly like a refused bribe. */
                    memset(&hud->dialog, 0, sizeof(hud->dialog));
                    hud->dialog.kind = REALMRUN_HUD_MODAL_NONE;
                    hud->no_search_notice = 1;
                    hud_mark_modal_rect(hud, mx, my, mw, mh);
                    hud_mark_rect(hud, 0, 0, REALMRUN_HUD_FB_W, REALMRUN_HUD_STRIP_H);
                    if (out_res)
                        *out_res = REALMRUN_HUD_RES_REDRAW;
                }
            }
            return REALMRUN_OK;
        case REALMRUN_HUD_ACT_BACK:
            memset(&hud->dialog, 0, sizeof(hud->dialog));
            hud->dialog.kind = REALMRUN_HUD_MODAL_NONE;
            hud_mark_modal_rect(hud, mx, my, mw, mh);
            if (out_res)
                *out_res = REALMRUN_HUD_RES_REDRAW;
            return REALMRUN_OK;

        default:
            return REALMRUN_OK;
        }
    }

    if (hud->dialog.kind == REALMRUN_HUD_MODAL_SAGE) {
        switch (act) {
        case REALMRUN_HUD_ACT_LEFT:
        case REALMRUN_HUD_ACT_UP:
            hud->dialog.item_name[0] = '\0';
            hud->dialog.selected_button = (hud->dialog.selected_button + 4) % 5;
            break;
        case REALMRUN_HUD_ACT_RIGHT:
        case REALMRUN_HUD_ACT_DOWN:
            hud->dialog.item_name[0] = '\0';
            hud->dialog.selected_button = (hud->dialog.selected_button + 1) % 5;
            break;
        case REALMRUN_HUD_ACT_BACK:
            memset(&hud->dialog, 0, sizeof(hud->dialog));
            hud->dialog.kind = REALMRUN_HUD_MODAL_NONE;
            break;
        case REALMRUN_HUD_ACT_CONFIRM: {
            int choice = hud->dialog.selected_button;
            int ridx = hud->dialog.sage_ruin_index;
            realmrun_placement rp;
            if (ridx < 0 || !fs->scene.ruins || (unsigned)ridx >= fs->scene.ruins->count || realmrun_ruin_search_done(&fs->ruin_search, ridx) || realmrun_placement_get(fs->scene.ruins, (uint16_t)ridx, &rp) != REALMRUN_OK || !realmrun_frontend_name_has_sage(rp.name)) {
                memset(&hud->dialog, 0, sizeof(hud->dialog));
                hud_mark_modal_rect(hud, 130, 80, 380, 310);
                if (out_res) *out_res = REALMRUN_HUD_RES_REDRAW;
                return REALMRUN_OK;
            }
            int sage_stack = -1;
            int selected = hud->selected_stack_index;
            if (selected >= 0 && selected < REALMRUN_STACK_POOL) {
                const realmrun_stack *st = &g->stacks.stacks[selected];
                if (st->used && st->side == cur && st->x == rp.x && st->y == rp.y && realmrun_ruin_search_preview(&fs->ruin_search, fs->scn, g, cur, selected) == REALMRUN_RUIN_SEARCH_OK) sage_stack = selected;
            }
            for (int si = 0; sage_stack < 0 && si < REALMRUN_STACK_POOL; si++) {
                const realmrun_stack *st = &g->stacks.stacks[si];
                if (st->used && st->side == cur && st->x == rp.x && st->y == rp.y && realmrun_ruin_search_preview(&fs->ruin_search, fs->scn, g, cur, si) == REALMRUN_RUIN_SEARCH_OK) sage_stack = si;
            }
            if (sage_stack < 0) {
                memset(&hud->dialog, 0, sizeof(hud->dialog));
                hud_mark_modal_rect(hud, 130, 80, 380, 310);
                if (out_res) *out_res = REALMRUN_HUD_RES_REDRAW;
                return REALMRUN_OK;
            }
            unsigned rx = rp.x, ry = rp.y;
            long lore_delta = 0;
            int lore_levels = 0;
            int nsp = 0;
            realmrun_item git;
            uint8_t gic = 10u;
            int gd = 0;
            const char *sage_err = NULL;
            if (choice == 1) {
                memset(&git, 0, sizeof(git));
                int granted = realmrun_frontend_grant_random_item(fs, cur, rx, ry, &git, &gic, &gd);
                if (granted <= 0) {
                    sage_err = "NO ARTIFACT AVAILABLE";
                }
            }
            if (choice == 2) {
                nsp = realmrun_game_spawn_reward_allies(g, cur, rx, ry, 1, 0, 1);
                if (nsp <= 0) {
                    sage_err = "NO SPACE FOR ALLIES HERE";
                }
            }
            if (choice == 4) {
                int hid = realmrun_frontend_hero_for_stack(fs, sage_stack);
                const realmrun_hero *ah = (hid >= 0 && hid < REALMRUN_FRONTEND_HERO_POOL && fs->hero_sides[hid] == cur) ? &fs->hero_pool[hid] : realmrun_frontend_active_hero_const(fs, cur, NULL, NULL);
                if (!ah) {
                    sage_err = "NO HERO CAN GAIN XP";
                } else {
                    long xp_before = ah->xp;
                    int lvl_before = ah->level;
                    int gained = realmrun_frontend_award_side_hero_xp(fs, cur, sage_stack, 40L);
                    lore_delta = ah->xp - xp_before;
                    lore_levels = (ah->level > lvl_before) ? (ah->level - lvl_before) : gained;
                    if (gained <= 0 && lore_delta <= 0 && ah->level <= lvl_before) {
                        sage_err = "NO HERO CAN GAIN XP";
                    }
                }
            }
            if (choice == 0 && g->sides[cur].treasury >= INT32_MAX) {
                sage_err = "TREASURY FULL - PICK ANOTHER";
            }
            if (sage_err) {
                snprintf(hud->dialog.item_name, sizeof(hud->dialog.item_name), "%s", sage_err);
                hud_mark_modal_rect(hud, 130, 80, 380, 310);
                if (out_res) *out_res = REALMRUN_HUD_RES_REDRAW;
                return REALMRUN_OK;
            }
            memset(&hud->dialog, 0, sizeof(hud->dialog));
            hud->dialog.ruin_kind = REALMRUN_RUIN_NOTHING;
            hud->dialog.ruin_amount = 0;
            hud->dialog.item_name[0] = '\0';
            switch (choice) {
            case 0: {
                long amt = 300L + (long)(realmrun_rng_next_u64(&g->rng) % 301u);
                int32_t treasury = g->sides[cur].treasury;
                int64_t sum = (int64_t)treasury + (int64_t)amt;
                int32_t next_t = sum > INT32_MAX ? INT32_MAX : (int32_t)sum;
                long paid = (long)next_t - (long)treasury;
                g->sides[cur].treasury = next_t;
                hud->dialog.ruin_kind = REALMRUN_RUIN_GOLD;
                hud->dialog.ruin_amount = paid;
                break;
            }
            case 1: {
                hud->dialog.item_dropped = gd;
                hud->dialog.item_icon = gic;
                hud->dialog.item_value = git.value;
                hud->dialog.item_bonus = (int)git.combat_bonus;
                snprintf(hud->dialog.item_name, sizeof(hud->dialog.item_name), "%.32s", git.name[0] ? git.name : "ANCIENT ARTIFACT");
                for (char *p = hud->dialog.item_name; *p; p++) {
                    if (*p >= 'a' && *p <= 'z') *p = (char)(*p - 32);
                }
                hud->dialog.ruin_kind = REALMRUN_RUIN_ITEM;
                hud->dialog.ruin_amount = 1;
                break;
            }
            case 2: {
                hud->dialog.ruin_kind = REALMRUN_RUIN_ALLY;
                hud->dialog.ruin_amount = nsp;
                break;
            }
            case 3:
                if (g->map) realmrun_fog_reveal(&g->fog, cur, rx, ry, 12u);
                if (g->map) realmrun_game_sage_reveal(g, cur, rx, ry, NULL);
                realmrun_frontend_sync_visible_ruins(fs, cur);
                break;
            case 4: {
                hud->dialog.ruin_kind = REALMRUN_RUIN_NOTHING;
                if (lore_delta > 0) {
                    int shown_xp = lore_delta > 999999L ? 999999 : (int)lore_delta;
                    hud->dialog.ruin_amount = lore_delta;
                    snprintf(hud->dialog.item_name, sizeof(hud->dialog.item_name), "ANCIENT LORE (+%d XP)", shown_xp);
                } else {
                    int shown_lvl = lore_levels > 999 ? 999 : lore_levels;
                    hud->dialog.ruin_amount = -(long)lore_levels;
                    snprintf(hud->dialog.item_name, sizeof(hud->dialog.item_name), "ANCIENT LORE (+%d LVL)", shown_lvl);
                }
                break;
            }
            }
            realmrun_ruin_search_mark(&fs->ruin_search, ridx);
            realmrun_frontend_mark_ruin_seen_searched(fs, cur, ridx);
            realmrun_frontend_notify_sfx_at(fs, REALMRUN_SFX_RUIN_SEARCH, rx, ry);
            hud->dialog.kind = REALMRUN_HUD_MODAL_RUIN_RESULT;
            hud->dialog.selected_button = 0;
            hud_mark_rect(hud, 0, 0, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H);
            if (out_res) *out_res = REALMRUN_HUD_RES_RUIN_SEARCHED;
            return REALMRUN_OK;
        }
        default:
            return REALMRUN_OK;
        }
        hud_mark_modal_rect(hud, 130, 80, 380, 310);
        if (out_res) *out_res = REALMRUN_HUD_RES_REDRAW;
        return REALMRUN_OK;
    }

    if (hud->dialog.kind == REALMRUN_HUD_MODAL_OFFER_BRIBE) {
        /* Bribery dialog (W3CP audit item 5): LEFT/RIGHT pick the target side,
         * UP/DOWN step the amount ladder, CONFIRM pays via the core action
         * layer (treasury debit + diplomacy.bribe[][] + full recompute). */
        int ladder_count = 0;
        const int32_t *amounts = realmrun_diplo_bribe_amounts(&ladder_count);
        int32_t gold = g->sides[cur].treasury;

        switch (act) {
        case REALMRUN_HUD_ACT_LEFT:
        case REALMRUN_HUD_ACT_RIGHT:
            if (hud->dialog.eligible_count > 0) {
                hud->dialog.eligible_index =
                    (hud->dialog.eligible_index +
                     (act == REALMRUN_HUD_ACT_RIGHT ? 1
                                                    : hud->dialog.eligible_count - 1)) %
                    hud->dialog.eligible_count;
                hud->dialog.target_side =
                    hud->dialog.eligible_targets[hud->dialog.eligible_index];
            }
            hud_mark_modal_rect(hud, REALMRUN_HUD_BRIBE_MODAL_X, REALMRUN_HUD_BRIBE_MODAL_Y,
                                REALMRUN_HUD_BRIBE_MODAL_W, REALMRUN_HUD_BRIBE_MODAL_H);
            if (out_res)
                *out_res = REALMRUN_HUD_RES_REDRAW;
            return REALMRUN_OK;

        case REALMRUN_HUD_ACT_UP:
        case REALMRUN_HUD_ACT_DOWN: {
            /* Cycle among ladder entries the treasury affords; an empty run
             * (cannot happen while the dialog is open) keeps the index. */
            int dir = (act == REALMRUN_HUD_ACT_UP) ? 1 : -1;
            for (int step = 0; step < ladder_count; step++) {
                int next = (hud->dialog.amount_index + dir * (step + 1) +
                            ladder_count * 2) % ladder_count;
                if (amounts[next] <= gold) {
                    hud->dialog.amount_index = next;
                    break;
                }
            }
            hud_mark_modal_rect(hud, REALMRUN_HUD_BRIBE_MODAL_X, REALMRUN_HUD_BRIBE_MODAL_Y,
                                REALMRUN_HUD_BRIBE_MODAL_W, REALMRUN_HUD_BRIBE_MODAL_H);
            if (out_res)
                *out_res = REALMRUN_HUD_RES_REDRAW;
            return REALMRUN_OK;
        }

        case REALMRUN_HUD_ACT_CONFIRM: {
            int target = hud->dialog.target_side;
            int32_t amount = amounts[hud->dialog.amount_index];
            if (amount > gold)
                return REALMRUN_OK; /* stale index: refuse, keep dialog open */
            realmrun_diplo_bribe_result paid = realmrun_diplo_bribe_apply(
                &fs->session.diplomacy, g, fs->session.codepatch, cur, target,
                amount);
            memset(&hud->dialog, 0, sizeof(hud->dialog));
            hud->dialog.kind = REALMRUN_HUD_MODAL_NONE;
            hud_mark_modal_rect(hud, REALMRUN_HUD_BRIBE_MODAL_X, REALMRUN_HUD_BRIBE_MODAL_Y,
                                REALMRUN_HUD_BRIBE_MODAL_W, REALMRUN_HUD_BRIBE_MODAL_H);
            hud_mark_rect(hud, 0, 0, REALMRUN_HUD_FB_W, REALMRUN_HUD_STRIP_H);
            if (out_res)
                *out_res = (paid == REALMRUN_DIPLO_BRIBE_OK)
                               ? REALMRUN_HUD_RES_BRIBE_PAID
                               : REALMRUN_HUD_RES_REDRAW;
            return REALMRUN_OK;
        }

        case REALMRUN_HUD_ACT_BACK:
            memset(&hud->dialog, 0, sizeof(hud->dialog));
            hud->dialog.kind = REALMRUN_HUD_MODAL_NONE;
            hud_mark_modal_rect(hud, REALMRUN_HUD_BRIBE_MODAL_X, REALMRUN_HUD_BRIBE_MODAL_Y,
                                REALMRUN_HUD_BRIBE_MODAL_W, REALMRUN_HUD_BRIBE_MODAL_H);
            if (out_res)
                *out_res = REALMRUN_HUD_RES_REDRAW;
            return REALMRUN_OK;

        default:
            return REALMRUN_OK;
        }
    }

    /* REALMRUN_HUD_MODAL_NONE */
    if (realmrun_frontend_session_modals_up(fs))
        return REALMRUN_OK;
    if (hud->dialog.kind == REALMRUN_HUD_MODAL_NONE && hud->spell_target_active) {
        if (act == REALMRUN_HUD_ACT_CYCLE_HERO) hud_clear_spell_target(hud);
        else if (act != REALMRUN_HUD_ACT_BACK && act != REALMRUN_HUD_ACT_CONFIRM && act != REALMRUN_HUD_ACT_LEFT && act != REALMRUN_HUD_ACT_RIGHT && act != REALMRUN_HUD_ACT_UP && act != REALMRUN_HUD_ACT_DOWN) return REALMRUN_OK;
        if (act == REALMRUN_HUD_ACT_LEFT || act == REALMRUN_HUD_ACT_RIGHT || act == REALMRUN_HUD_ACT_UP || act == REALMRUN_HUD_ACT_DOWN) {
            const realmrun_map_view *v = &fs->view;
            int dtx = act == REALMRUN_HUD_ACT_LEFT ? -1 : act == REALMRUN_HUD_ACT_RIGHT ? 1 : 0;
            int dty = act == REALMRUN_HUD_ACT_UP ? -1 : act == REALMRUN_HUD_ACT_DOWN ? 1 : 0;
            if (g->map && g->map->width > 0 && g->map->height > 0) {
                int ntx = hud_clamp_i((int)hud->spell_target_tx + dtx, 0, (int)g->map->width - 1);
                int nty = hud_clamp_i((int)hud->spell_target_ty + dty, 0, (int)g->map->height - 1);
                hud->spell_target_tx = (uint16_t)ntx;
                hud->spell_target_ty = (uint16_t)nty;
                int tile_x = ntx * (int)v->tile_px;
                int tile_y = nty * (int)v->tile_px;
                int scroll_dx = tile_x < v->scroll_x ? tile_x - v->scroll_x :
                    tile_x + (int)v->tile_px > v->scroll_x + v->view_w ? tile_x + (int)v->tile_px - (v->scroll_x + v->view_w) : 0;
                int scroll_dy = tile_y < v->scroll_y ? tile_y - v->scroll_y :
                    tile_y + (int)v->tile_px > v->scroll_y + v->view_h ? tile_y + (int)v->tile_px - (v->scroll_y + v->view_h) : 0;
                if (scroll_dx || scroll_dy) (void)realmrun_frontend_session_scroll(fs, scroll_dx, scroll_dy);
            }
            hud->spell_target_error[0] = '\0';
            hud_mark_rect(hud, 0, 0, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H);
            if (out_res) *out_res = REALMRUN_HUD_RES_REDRAW;
            return REALMRUN_OK;
        }
        if (act == REALMRUN_HUD_ACT_BACK) {
            hud_clear_spell_target(hud);
            hud_mark_rect(hud, 0, 0, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H);
            if (out_res) *out_res = REALMRUN_HUD_RES_REDRAW;
            return REALMRUN_OK;
        }
        if (act == REALMRUN_HUD_ACT_CONFIRM) {
            int act_hid = -1;
            (void)realmrun_frontend_active_hero_const(fs, cur, &act_hid, NULL);
            if (hud->spell_target_hero_id >= 0 && act_hid != hud->spell_target_hero_id) {
                hud_clear_spell_target(hud);
                hud_mark_rect(hud, 0, 0, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H);
                if (out_res) *out_res = REALMRUN_HUD_RES_REDRAW;
                return REALMRUN_OK;
            }
            if (g->map && hud->spell_target_tx < g->map->width && hud->spell_target_ty < g->map->height) {
                    realmrun_spell_cast_result cres;
                    memset(&cres, 0, sizeof(cres));
                    realmrun_err cerr = realmrun_frontend_cast_hero_spell(fs, cur, (size_t)hud->spell_target_idx, (unsigned)hud->spell_target_tx, (unsigned)hud->spell_target_ty, &cres);
                    if (cerr == REALMRUN_OK) {
                        realmrun_frontend_sync_visible_ruins(fs, cur);
                        realmrun_frontend_notify_sfx_at(fs, REALMRUN_SFX_SPELL_CAST, (unsigned)hud->spell_target_tx, (unsigned)hud->spell_target_ty);
                        snprintf(hud->spell_cast_notice, sizeof(hud->spell_cast_notice),
                                 "SPELL CAST! (-%d MANA)", cres.mana_spent);
                        hud_clear_spell_target(hud);
                        hud_mark_rect(hud, 0, 0, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H);
                        if (out_res) *out_res = REALMRUN_HUD_RES_SPELL_CAST;
                        return REALMRUN_OK;
                    } else {
                        const realmrun_hero *sh = realmrun_frontend_active_hero_const(fs, cur, NULL, NULL);
                        const char *sstem = sh ? realmrun_hero_spell_at(sh, (size_t)hud->spell_target_idx) : NULL;
                        int mcost = 4;
                        if (sstem && fs->gamedata) {
                            for (size_t sk = 0; sk < fs->gamedata->spl_count; sk++) {
                                const realmrun_spl *sr = &fs->gamedata->spls[sk];
                                if (realmrun_spell_stem_equals(fs->gamedata->spl_stems[sk], sstem) || realmrun_spell_stem_equals(sr->name, sstem)) {
                                    mcost = sr->mana_cost;
                                    break;
                                }
                            }
                        }
                        if (!sh || !sstem) {
                            hud_clear_spell_target(hud);
                        } else if (g->sides[cur].mana < mcost) {
                            snprintf(hud->spell_target_error, sizeof(hud->spell_target_error), "NOT ENOUGH MANA [ESC CANCEL]");
                        } else if (cerr == REALMRUN_E_NOMEM) {
                            snprintf(hud->spell_target_error, sizeof(hud->spell_target_error), "CANNOT CAST (FULL) [ESC]");
                        } else {
                            snprintf(hud->spell_target_error, sizeof(hud->spell_target_error), "CANNOT CAST HERE [ESC]");
                        }
                    }
            } else {
                snprintf(hud->spell_target_error, sizeof(hud->spell_target_error), "PICK MAP TILE [ESC CANCEL]");
            }
        }
        hud_mark_rect(hud, 0, 0, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H);
        if (out_res) *out_res = REALMRUN_HUD_RES_REDRAW;
        if (act != REALMRUN_HUD_ACT_CYCLE_HERO) return REALMRUN_OK;
    }
    switch (act) {
    case REALMRUN_HUD_ACT_OPEN_HELP:
        realmrun_hud_open_help(hud);
        if (out_res)
            *out_res = REALMRUN_HUD_RES_REDRAW;
        return REALMRUN_OK;
    case REALMRUN_HUD_ACT_DEFEND: {
        int sel = hud->selected_stack_index;
        realmrun_stack *s = realmrun_stack_at(&g->stacks, sel);
        if (s && s->used && s->count > 0 && s->side == cur) {
            s->defending ^= 1u;
            if (s->defending) {
                hud->stack_has_goal[sel] = 0u;
                hud->path_len = 0;
                hud->path_tiers_explicit = 0u;
                for (int n = 1; n < REALMRUN_STACK_POOL; n++) {
                    int ni = (sel + n) % REALMRUN_STACK_POOL;
                    const realmrun_stack *ns = &g->stacks.stacks[ni];
                    if (ns->used && ns->count > 0 && ns->side == cur && !ns->defending && !ns->done_turn && realmrun_stack_move_points(ns) > 0u) {
                        realmrun_hud_select_stack(hud, fs, ni);
                        if (fs->scene.map) realmrun_map_view_center_on_tile(&fs->view, fs->scene.map, ns->x, ns->y);
                        break;
                    }
                }
            }
            hud_mark_rect(hud, 0, 0, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H);
            if (out_res) *out_res = REALMRUN_HUD_RES_REDRAW;
        }
        return REALMRUN_OK;
    }
    case REALMRUN_HUD_ACT_OPEN_INSPECT: {
        const realmrun_map_view *v = &fs->view;
        int64_t x = (int64_t)hud->cursor_x - hud->map_dst_x;
        int64_t y = (int64_t)hud->cursor_y - hud->map_dst_y;
        int64_t tx = -1, ty = -1;
        const realmrun_stack *sel = realmrun_stack_at_const(&g->stacks, hud->selected_stack_index);
        if (hud->cursor_visible && v->tile_px > 0 && x >= 0 && y >= 0 && x < v->view_w && y < v->view_h) {
            int64_t cx = (x + v->scroll_x) / v->tile_px;
            int64_t cy = (y + v->scroll_y) / v->tile_px;
            if (g->map && cx >= 0 && cy >= 0 && cx < g->map->width && cy < g->map->height) {
                tx = cx;
                ty = cy;
            }
        }
        if (tx < 0 && sel && sel->used) {
            tx = sel->x;
            ty = sel->y;
        }
        if (tx < 0) {
            for (int ci = 0; ci < g->cities.count; ci++) {
                const realmrun_city *c = &g->cities.cities[ci];
                if (!c->razed && c->side == cur) {
                    tx = c->x;
                    ty = c->y;
                    break;
                }
            }
        }
        if (g->map && tx >= 0 && ty >= 0 && tx < g->map->width && ty < g->map->height) {
            realmrun_hud_open_inspect(hud, tx, ty);
            if (out_res) *out_res = REALMRUN_HUD_RES_REDRAW;
        }
        return REALMRUN_OK;
    }
    case REALMRUN_HUD_ACT_OPEN_DIPLO: {
        if (cur < 1 || cur >= g->side_count || cur >= REALMRUN_GAME_MAX_SIDES || ((fs->ai_mask >> (unsigned)cur) & 1u) != 0) return REALMRUN_OK;
        realmrun_hud_peace_dialog *dlg = &hud->dialog;
        memset(dlg, 0, sizeof(*dlg));
        hud->no_bribe_notice = 0;
        for (int s = 1; s < g->side_count && s < REALMRUN_GAME_MAX_SIDES; s++) {
            if (s != cur && g->sides[s].active) dlg->eligible_targets[dlg->eligible_count++] = s;
        }
        if (fs->opt_diplomacy_off) {
            dlg->eligible_count = 0;
            if (out_res) *out_res = REALMRUN_HUD_RES_NONE;
            return REALMRUN_OK;
        }
        if (dlg->eligible_count == 0) {
            dlg->eligible_count = 0;
            if (out_res) *out_res = REALMRUN_HUD_RES_NONE;
            return REALMRUN_OK;
        }
        hud->no_war_targets_notice = 0;
        dlg->kind = REALMRUN_HUD_MODAL_DIPLO;
        dlg->diplo_sel_side = dlg->eligible_targets[0];
        dlg->target_side = dlg->diplo_sel_side;
        dlg->selected_button = 4;
        hud_mark_modal_rect(hud, REALMRUN_HUD_REPORT_MODAL_X, REALMRUN_HUD_REPORT_MODAL_Y, REALMRUN_HUD_REPORT_MODAL_W, REALMRUN_HUD_REPORT_MODAL_H);
        if (out_res) *out_res = REALMRUN_HUD_RES_REDRAW;
        return REALMRUN_OK;
    }
    case REALMRUN_HUD_ACT_OPEN_PEACE: {
        if (cur < 1 || cur >= g->side_count || cur >= REALMRUN_GAME_MAX_SIDES)
            return REALMRUN_OK;
        if (((fs->ai_mask >> (unsigned)cur) & 1u) != 0)
            return REALMRUN_OK;
        if (fs->opt_diplomacy_off) {
            hud->no_war_targets_notice = 1;
            hud_mark_rect(hud, 0, 0, REALMRUN_HUD_FB_W, REALMRUN_HUD_STRIP_H);
            if (out_res)
                *out_res = REALMRUN_HUD_RES_REDRAW;
            return REALMRUN_OK;
        }

        int targets[REALMRUN_GAME_MAX_SIDES];
        int count = 0;
        for (int m = 1; m < g->side_count && m < REALMRUN_GAME_MAX_SIDES; m++) {
            if (m == cur)
                continue;
            if (g->sides[m].active == 0)
                continue;
            if (realmrun_diplo_relation_of(&fs->session.diplomacy, cur, m) != REALMRUN_DIPLO_WAR)
                continue;
            if (realmrun_diplo_peace_offer_pending(&fs->session.diplomacy, cur, m) != 0)
                continue;
            targets[count++] = m;
        }
        if (count == 0) {
            hud->no_war_targets_notice = 1;
            hud_mark_rect(hud, 0, 0, REALMRUN_HUD_FB_W, REALMRUN_HUD_STRIP_H);
            if (out_res)
                *out_res = REALMRUN_HUD_RES_REDRAW;
            return REALMRUN_OK;
        }
        if (hud->no_war_targets_notice != 0) {
            hud->no_war_targets_notice = 0;
            hud_mark_rect(hud, 0, 0, REALMRUN_HUD_FB_W, REALMRUN_HUD_STRIP_H);
        }
        memset(&hud->dialog, 0, sizeof(hud->dialog));
        hud->dialog.kind = REALMRUN_HUD_MODAL_OFFER_PEACE;
        for (int i = 0; i < count; i++)
            hud->dialog.eligible_targets[i] = targets[i];
        hud->dialog.eligible_count = count;
        hud->dialog.eligible_index = 0;
        hud->dialog.target_side = targets[0];
        hud->dialog.selected_button = 0;
        hud_mark_modal_rect(hud, REALMRUN_HUD_OFFER_MODAL_X, REALMRUN_HUD_OFFER_MODAL_Y,
                            REALMRUN_HUD_OFFER_MODAL_W, REALMRUN_HUD_OFFER_MODAL_H);
        if (out_res)
            *out_res = REALMRUN_HUD_RES_REDRAW;
        return REALMRUN_OK;
    }

    case REALMRUN_HUD_ACT_OPEN_BRIBE: {
        /* Bribery action (W3CP audit item 5): targets are every OTHER active
         * non-neutral side (any relation -- engine-own choice, the original's
         * offer/accept flow is (?)); the treasury must afford the smallest
         * ladder step. */
        if (cur < 1 || cur >= g->side_count || cur >= REALMRUN_GAME_MAX_SIDES)
            return REALMRUN_OK;
        if (((fs->ai_mask >> (unsigned)cur) & 1u) != 0)
            return REALMRUN_OK;
        if (fs->opt_diplomacy_off) {
            hud->no_bribe_notice = 1;
            hud_mark_rect(hud, 0, 0, REALMRUN_HUD_FB_W, REALMRUN_HUD_STRIP_H);
            if (out_res)
                *out_res = REALMRUN_HUD_RES_REDRAW;
            return REALMRUN_OK;
        }

        int ladder_count = 0;
        const int32_t *amounts = realmrun_diplo_bribe_amounts(&ladder_count);

        int targets[REALMRUN_GAME_MAX_SIDES];
        int count = 0;
        for (int m = 1; m < g->side_count && m < REALMRUN_GAME_MAX_SIDES; m++) {
            if (m == cur)
                continue;
            if (g->sides[m].active == 0)
                continue;
            targets[count++] = m;
        }
        if (count == 0 || amounts[0] > g->sides[cur].treasury) {
            hud->no_bribe_notice = 1;
            hud_mark_rect(hud, 0, 0, REALMRUN_HUD_FB_W, REALMRUN_HUD_STRIP_H);
            if (out_res)
                *out_res = REALMRUN_HUD_RES_REDRAW;
            return REALMRUN_OK;
        }
        if (hud->no_bribe_notice != 0) {
            hud->no_bribe_notice = 0;
            hud_mark_rect(hud, 0, 0, REALMRUN_HUD_FB_W, REALMRUN_HUD_STRIP_H);
        }
        memset(&hud->dialog, 0, sizeof(hud->dialog));
        hud->dialog.kind = REALMRUN_HUD_MODAL_OFFER_BRIBE;
        for (int i = 0; i < count; i++)
            hud->dialog.eligible_targets[i] = targets[i];
        hud->dialog.eligible_count = count;
        hud->dialog.eligible_index = 0;
        hud->dialog.target_side = targets[0];
        hud->dialog.amount_index = 0;
        hud->dialog.selected_button = 0;
        hud_mark_modal_rect(hud, REALMRUN_HUD_BRIBE_MODAL_X, REALMRUN_HUD_BRIBE_MODAL_Y,
                            REALMRUN_HUD_BRIBE_MODAL_W, REALMRUN_HUD_BRIBE_MODAL_H);
        if (out_res)
            *out_res = REALMRUN_HUD_RES_REDRAW;
        return REALMRUN_OK;
    }

    case REALMRUN_HUD_ACT_CITY_OPS: {
        /* Prefer city under stack, ruins, nearby owned city, then first intact city. */
        if (cur < 1 || cur >= g->side_count || cur >= REALMRUN_GAME_MAX_SIDES)
            return REALMRUN_OK;
        if (((fs->ai_mask >> (unsigned)cur) & 1u) != 0)
            return REALMRUN_OK;

        int ci = -1;
        const realmrun_stack *sel =
            realmrun_stack_at_const(&g->stacks, hud->selected_stack_index);
        if (sel && sel->count > 0) {
            for (int i = 0; i < g->cities.count; i++) {
                const realmrun_city *c = &g->cities.cities[i];
                if (!c->razed && c->side == cur &&
                    (int)sel->x >= (int)c->x && (int)sel->x <= (int)c->x + 1 &&
                    (int)sel->y >= (int)c->y && (int)sel->y <= (int)c->y + 1) {
                    ci = i;
                    break;
                }
            }
            for (int i = 0; ci < 0 && i < g->cities.count; i++) {
                const realmrun_city *c = &g->cities.cities[i];
                if (c->razed &&
                    (int)sel->x >= (int)c->x && (int)sel->x <= (int)c->x + 1 &&
                    (int)sel->y >= (int)c->y && (int)sel->y <= (int)c->y + 1) {
                    ci = i;
                    break;
                }
            }
            for (int i = 0; ci < 0 && i < g->cities.count; i++) {
                const realmrun_city *c = &g->cities.cities[i];
                if (!c->razed && c->side == cur &&
                    (int)sel->x >= (int)c->x && (int)sel->x <= (int)c->x + 2 &&
                    (int)sel->y >= (int)c->y && (int)sel->y <= (int)c->y + 2) {
                    ci = i;
                    break;
                }
            }
        }
        if (ci < 0) {
            for (int i = 0; i < g->cities.count; i++) {
                if (!g->cities.cities[i].razed && g->cities.cities[i].side == cur) {
                    ci = i;
                    break;
                }
            }
        }
        if (ci < 0) return REALMRUN_OK;

        realmrun_hud_peace_dialog *dlg = &hud->dialog;
        memset(dlg, 0, sizeof(*dlg));
        dlg->kind = REALMRUN_HUD_MODAL_CITY_OPS;
        dlg->city_index = ci;
        dlg->city_ops_mode = 0;
        dlg->city_ops_scroll = 0;
        dlg->selected_button = g->cities.cities[ci].razed ? 1 : 0;
        int big_art = (hud->dlg_big_art && hud->dlg_big_art->pixels);
        dlg->selected_slot = (g->cities.cities[ci].razed ||
                              (big_art && g->cities.cities[ci].prod_count == 0)) ? -1 : 0;
        if (big_art || g->cities.cities[ci].razed)
            hud_mark_modal_rect(hud, 10, 10, 620, 460);
        else
            hud_mark_modal_rect(hud, REALMRUN_HUD_DLG_SMAL_X, REALMRUN_HUD_DLG_SMAL_Y,
                                REALMRUN_HUD_DLG_SMAL_W, REALMRUN_HUD_DLG_SMAL_H);
        if (out_res)
            *out_res = REALMRUN_HUD_RES_REDRAW;
        return REALMRUN_OK;
    }

    case REALMRUN_HUD_ACT_SEARCH_RUIN: {
        /* Ruin search (W3CP audit item 12): the CURRENT side's SELECTED stack
         * must sit on an unsearched scenario ruin (core preview decides, no
         * maths here); otherwise the strip chips CANNOT SEARCH. */
        if (cur < 1 || cur >= g->side_count || cur >= REALMRUN_GAME_MAX_SIDES)
            return REALMRUN_OK;
        if (((fs->ai_mask >> (unsigned)cur) & 1u) != 0)
            return REALMRUN_OK;

        if (realmrun_ruin_search_preview(&fs->ruin_search, fs->scn, g, cur,
                                         hud->selected_stack_index) !=
            REALMRUN_RUIN_SEARCH_OK) {
            hud->no_search_notice = 1;
            hud_mark_rect(hud, 0, 0, REALMRUN_HUD_FB_W, REALMRUN_HUD_STRIP_H);
            if (out_res)
                *out_res = REALMRUN_HUD_RES_REDRAW;
            return REALMRUN_OK;
        }
        if (hud->no_search_notice != 0) {
            hud->no_search_notice = 0;
            hud_mark_rect(hud, 0, 0, REALMRUN_HUD_FB_W, REALMRUN_HUD_STRIP_H);
        }
        memset(&hud->dialog, 0, sizeof(hud->dialog));
        hud->dialog.kind = REALMRUN_HUD_MODAL_SEARCH_RUIN;
        hud->dialog.selected_button = 0; /* SEARCH */
        hud_mark_modal_rect(hud, REALMRUN_HUD_RUIN_MODAL_X, REALMRUN_HUD_RUIN_MODAL_Y,
                            REALMRUN_HUD_RUIN_MODAL_W, REALMRUN_HUD_RUIN_MODAL_H);
        if (out_res)
            *out_res = REALMRUN_HUD_RES_REDRAW;
        return REALMRUN_OK;
    }

    case REALMRUN_HUD_ACT_OPEN_SPLIT: {
        /* P1-UI-WIRING: 'G' opens the stack split / group dialog for the
         * selected party — the frontend caller of realmrun_stack_split. */
        const realmrun_stack *sp = NULL;
        if (cur < 1 || cur >= g->side_count || cur >= REALMRUN_GAME_MAX_SIDES)
            return REALMRUN_OK;
        if (((fs->ai_mask >> (unsigned)cur) & 1u) != 0)
            return REALMRUN_OK;
        sp = fs->opened
            ? realmrun_stack_at_const(&fs->session.game.stacks,
                                      hud->selected_stack_index) : NULL;
        if (!sp || sp->side != cur || sp->count < 2)
            return REALMRUN_OK;
        memset(&hud->dialog, 0, sizeof(hud->dialog));
        hud->dialog.kind = REALMRUN_HUD_MODAL_SPLIT;
        hud->dialog.split_max = sp->count;
        hud->dialog.split_take = 1;
        hud->dialog.selected_button = 0; /* SPLIT */
        hud_mark_modal_rect(hud, REALMRUN_HUD_DLG_SMAL_X, REALMRUN_HUD_DLG_SMAL_Y,
                            REALMRUN_HUD_DLG_SMAL_W, REALMRUN_HUD_DLG_SMAL_H);
        if (out_res)
            *out_res = REALMRUN_HUD_RES_REDRAW;
        return REALMRUN_OK;
    }

    case REALMRUN_HUD_ACT_OPEN_HERO: {
        if (cur < 1 || cur >= g->side_count || cur >= REALMRUN_GAME_MAX_SIDES)
            return REALMRUN_OK;
        if (((fs->ai_mask >> (unsigned)cur) & 1u) != 0)
            return REALMRUN_OK;
        if (hud->selected_stack_index >= 0)
            realmrun_frontend_focus_stack_hero(fs, hud->selected_stack_index);
        memset(&hud->dialog, 0, sizeof(hud->dialog));
        hud->dialog.kind = REALMRUN_HUD_MODAL_HERO_INFO;
        hud->dialog.target_side = cur;
        hud->dialog.selected_slot = 0;
        hud->dialog.selected_button = 1; /* CLOSE focused by default */
        hud_mark_modal_rect(hud, REALMRUN_HUD_DLG_HINF_X, REALMRUN_HUD_DLG_HINF_Y,
                            REALMRUN_HUD_DLG_HINF_W, REALMRUN_HUD_DLG_HINF_H);
        if (out_res)
            *out_res = REALMRUN_HUD_RES_REDRAW;
        return REALMRUN_OK;
    }

    case REALMRUN_HUD_ACT_OPEN_ABILITIES: {
        if (cur < 1 || cur >= g->side_count || cur >= REALMRUN_GAME_MAX_SIDES)
            return REALMRUN_OK;
        if (((fs->ai_mask >> (unsigned)cur) & 1u) != 0)
            return REALMRUN_OK;
        if (hud->selected_stack_index >= 0)
            realmrun_frontend_focus_stack_hero(fs, hud->selected_stack_index);
        const realmrun_hero *ah =
            realmrun_frontend_active_hero_const(fs, cur, NULL, NULL);
        int first_afford = 0, any_afford = 0;
        if (ah && ah->has_class) {
            for (int sl = 0; sl < REALMRUN_HERO_LEVELS; sl++) {
                uint16_t c = ah->skill_ap_costs[sl];
                if (!ah->skill_learned[sl] && c > 0u && ah->ap >= (int)c &&
                    ah->class_skills[sl].effect_code != 0) {
                    first_afford = sl;
                    any_afford = 1;
                    break;
                }
            }
        }
        memset(&hud->dialog, 0, sizeof(hud->dialog));
        hud->dialog.kind = REALMRUN_HUD_MODAL_HERO_LEVELUP;
        hud->dialog.target_side = cur;
        hud->dialog.selected_slot = first_afford;
        hud->dialog.selected_button = any_afford ? 0 : 1;
        hud_mark_modal_rect(hud, REALMRUN_HUD_DLG_ABIL_X, REALMRUN_HUD_DLG_ABIL_Y,
                            REALMRUN_HUD_DLG_ABIL_W, REALMRUN_HUD_DLG_ABIL_H);
        if (out_res)
            *out_res = REALMRUN_HUD_RES_REDRAW;
        return REALMRUN_OK;
    }

    case REALMRUN_HUD_ACT_OPEN_SPELLBOOK: {
        if (cur < 1 || cur >= g->side_count || cur >= REALMRUN_GAME_MAX_SIDES)
            return REALMRUN_OK;
        if (((fs->ai_mask >> (unsigned)cur) & 1u) != 0)
            return REALMRUN_OK;
        if (hud->selected_stack_index >= 0)
            realmrun_frontend_focus_stack_hero(fs, hud->selected_stack_index);
        const realmrun_hero *ah =
            realmrun_frontend_active_hero_const(fs, cur, NULL, NULL);
        memset(&hud->dialog, 0, sizeof(hud->dialog));
        hud->dialog.kind = REALMRUN_HUD_MODAL_SPELLBOOK;
        hud->dialog.target_side = cur;
        hud->dialog.selected_slot = 0;
        hud->dialog.selected_button = realmrun_hero_spell_count(ah) > 0 ? 0 : 1;
        hud_mark_modal_rect(hud, REALMRUN_HUD_DLG_SMAL_X, REALMRUN_HUD_DLG_SMAL_Y,
                            REALMRUN_HUD_DLG_SMAL_W, REALMRUN_HUD_DLG_SMAL_H);
        if (out_res)
            *out_res = REALMRUN_HUD_RES_REDRAW;
        return REALMRUN_OK;
    }

    case REALMRUN_HUD_ACT_OPEN_QUEST: {
        if (cur < 1 || cur >= g->side_count || cur >= REALMRUN_GAME_MAX_SIDES)
            return REALMRUN_OK;
        if (((fs->ai_mask >> (unsigned)cur) & 1u) != 0 || fs->opt_quests_off)
            return REALMRUN_OK;
        if (hud->selected_stack_index >= 0)
            realmrun_frontend_focus_stack_hero(fs, hud->selected_stack_index);
        memset(&hud->dialog, 0, sizeof(hud->dialog));
        hud->dialog.kind = REALMRUN_HUD_MODAL_QUEST;
        hud->dialog.target_side = cur;
        hud->dialog.selected_slot = 0;
        hud->dialog.selected_button = 0;
        hud_mark_modal_rect(hud, REALMRUN_HUD_DLG_SMAL_X, REALMRUN_HUD_DLG_SMAL_Y,
                            REALMRUN_HUD_DLG_SMAL_W, REALMRUN_HUD_DLG_SMAL_H);
        if (out_res)
            *out_res = REALMRUN_HUD_RES_REDRAW;
        return REALMRUN_OK;
    }

    case REALMRUN_HUD_ACT_CYCLE_HERO: {
        if (cur < 1 || cur >= g->side_count || cur >= REALMRUN_GAME_MAX_SIDES)
            return REALMRUN_OK;
        if (hud->spell_target_active) {
            hud_mark_rect(hud, 0, 0, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H);
            if (out_res)
                *out_res = REALMRUN_HUD_RES_REDRAW;
        }
        hud_clear_spell_target(hud);
        int nhid = realmrun_frontend_cycle_active_hero(fs, cur, 1);
        if (nhid >= 0) {
            uint16_t hk = (uint16_t)(REALMRUN_GAME_HERO_KIND_BASE + nhid);
            for (int si = 0; si < REALMRUN_STACK_POOL; si++) {
                const realmrun_stack *st = &g->stacks.stacks[si];
                if (!st->used || st->side != cur) continue;
                for (int u = 0; u < st->count; u++) {
                    if (st->units[u].kind == hk) {
                        realmrun_hud_select_stack(hud, fs, si);
                        int tpx = (int)(fs->view.tile_px > 0 ? fs->view.tile_px : 48u);
                        int cx = (int)st->x * tpx - fs->view.view_w / 2 + tpx / 2;
                        int cy = (int)st->y * tpx - fs->view.view_h / 2 + tpx / 2;
                        (void)realmrun_frontend_session_scroll(
                            fs, cx - fs->view.scroll_x, cy - fs->view.scroll_y);
                        si = REALMRUN_STACK_POOL;
                        break;
                    }
                }
            }
            hud_mark_rect(hud, 0, 0, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H);
            if (out_res)
                *out_res = REALMRUN_HUD_RES_REDRAW;
        }
        return REALMRUN_OK;
    }

    case REALMRUN_HUD_ACT_OPEN_REPORT:
        memset(&hud->dialog, 0, sizeof(hud->dialog));
        hud->dialog.kind = REALMRUN_HUD_MODAL_CITY_REPORT;
        hud->dialog.target_side = cur;
        hud->dialog.selected_button = 0;
        hud_mark_modal_rect(hud, REALMRUN_HUD_REPORT_MODAL_X,
                            REALMRUN_HUD_REPORT_MODAL_Y,
                            REALMRUN_HUD_REPORT_MODAL_W,
                            REALMRUN_HUD_REPORT_MODAL_H);
        if (out_res)
            *out_res = REALMRUN_HUD_RES_REDRAW;
        return REALMRUN_OK;

    case REALMRUN_HUD_ACT_OPEN_OPTIONS:
        memset(&hud->dialog, 0, sizeof(hud->dialog));
        hud->dialog.kind = REALMRUN_HUD_MODAL_OPTIONS;
        hud->dialog.target_side = cur;
        hud->dialog.selected_slot = 0;
        hud->dialog.selected_button = 0;
        hud_mark_modal_rect(hud, REALMRUN_HUD_DLG_MED_X, REALMRUN_HUD_DLG_MED_Y,
                            REALMRUN_HUD_DLG_MED_W, REALMRUN_HUD_DLG_MED_H);
        if (out_res)
            *out_res = REALMRUN_HUD_RES_REDRAW;
        return REALMRUN_OK;

    case REALMRUN_HUD_ACT_END_TURN:
        if (out_res)
            *out_res = REALMRUN_HUD_RES_END_TURN;
        return REALMRUN_OK;

    default:
        return REALMRUN_OK;
    }
}

/* --- rendering (§2, §3, §4) ---------------------------------------------- */

static const realmrun_pcx *hud_hero_art_for_index(
    const realmrun_hud_view_model *hud, int her_index, int female,
    const uint8_t **out_lut, const uint8_t **out_key)
{
    if (out_lut) *out_lut = NULL;
    if (out_key) *out_key = NULL;
    if (!hud || her_index < 0 || her_index >= REALMRUN_HUD_MAX_HER_ART)
        return NULL;
    if (female) {
        if (hud->hero_female_art[her_index] &&
            hud->hero_female_art[her_index]->pixels) {
            if (out_lut) *out_lut = hud->hero_female_lut[her_index];
            if (out_key) *out_key = hud->hero_female_key[her_index];
            return hud->hero_female_art[her_index];
        }
        if (hud->hero_male_art[her_index] &&
            hud->hero_male_art[her_index]->pixels) {
            if (out_lut) *out_lut = hud->hero_male_lut[her_index];
            if (out_key) *out_key = hud->hero_male_key[her_index];
            return hud->hero_male_art[her_index];
        }
    } else {
        if (hud->hero_male_art[her_index] &&
            hud->hero_male_art[her_index]->pixels) {
            if (out_lut) *out_lut = hud->hero_male_lut[her_index];
            if (out_key) *out_key = hud->hero_male_key[her_index];
            return hud->hero_male_art[her_index];
        }
        if (hud->hero_female_art[her_index] &&
            hud->hero_female_art[her_index]->pixels) {
            if (out_lut) *out_lut = hud->hero_female_lut[her_index];
            if (out_key) *out_key = hud->hero_female_key[her_index];
            return hud->hero_female_art[her_index];
        }
    }
    return NULL;
}

static void hud_fill_hero_side_lut(const realmrun_hud_view_model *hud,
                                   const realmrun_pcx *pcx,
                                   const uint8_t *base_lut,
                                   int side,
                                   uint8_t out_lut[256])
{
    static const uint8_t k_slot_bank_base[9] = {
        16, 128, 80, 64, 48, 32, 192, 208, 16
    };
    if (base_lut)
        memcpy(out_lut, base_lut, 256);
    else
        for (int i = 0; i < 256; i++) out_lut[i] = (uint8_t)i;
    if (hud && pcx && pcx->palette[3 * 32 + 0] == 0 &&
        pcx->palette[3 * 32 + 1] == 0 && pcx->palette[3 * 32 + 2] == 63) {
        unsigned slot = hud->side_shield_slot[hud_side_idx(side)];
        if (slot > 8u) slot = 8u;
        uint8_t base = k_slot_bank_base[slot];
        for (int k = 0; k < 16; k++)
            out_lut[32 + k] = (uint8_t)(base + k);
    }
}

static void hud_resolve_unit_sprite(const realmrun_hud_view_model *hud,
                                    uint8_t kind, int side,
                                    uint8_t out_team_lut[256],
                                    const realmrun_pcx **out_art,
                                    const uint8_t **out_lut,
                                    const uint8_t **out_key)
{
    int slot = hud_side_idx(side);
    if (!hud->unit_art[slot])
        slot = 0;
    *out_art = hud->unit_art[slot];
    *out_lut = hud->unit_lut[slot];
    *out_key = hud->unit_key[slot];

    if ((int)kind < hud->unit_kind_count &&
        hud->unit_kind_art[kind] && hud->unit_kind_art[kind]->pixels &&
        ((hud->unit_kind_art[kind]->width >= 177u && hud->unit_kind_art[kind]->height >= 196u) ||
         (hud->unit_kind_art[kind]->width >= 49u && hud->unit_kind_art[kind]->height >= 209u))) {
        const realmrun_pcx *uart = hud->unit_kind_art[kind];
        const uint8_t *ulut = hud->unit_kind_lut ? hud->unit_kind_lut[kind] : NULL;
        const uint8_t *ukey = hud->unit_kind_key ? hud->unit_kind_key[kind] : hud->unit_kind_fallback_key[kind];
        if (!ulut && hud->unit_kind_has_fallback_lut[kind])
            ulut = hud->unit_kind_fallback_lut[kind];
        hud_fill_hero_side_lut(hud, uart, ulut, side, out_team_lut);
        *out_art = uart;
        *out_lut = out_team_lut;
        *out_key = ukey;
    }
}

static void hud_draw_defending_badge(const realmrun_hud_view_model *hud, const hud_fb *fb,
                                     int px, int py, int tile_px,
                                     int vp_x0, int vp_y0, int vp_x1, int vp_y1)
{
    int bx = px + tile_px - 11, by = py + tile_px - 11;
    int vx0 = vp_x0 < 0 ? 0 : vp_x0 > fb->w ? fb->w : vp_x0;
    int vy0 = vp_y0 < 0 ? 0 : vp_y0 > fb->h ? fb->h : vp_y0;
    int vx1 = vp_x1 < 0 ? 0 : vp_x1 > fb->w ? fb->w : vp_x1;
    int vy1 = vp_y1 < 0 ? 0 : vp_y1 > fb->h ? fb->h : vp_y1;
    if (vx0 >= vx1 || vy0 >= vy1) return;
    hud_fb vp = *fb;
    vp.pixels += (size_t)vy0 * (size_t)vp.pitch + (size_t)vx0;
    vp.w = vx1 - vx0;
    vp.h = vy1 - vy0;
    if (tile_px >= 14) {
        hud_fb_fill(&vp, bx - vx0, by - vy0, 9, 9, hud->dark_idx);
        hud_fb_frame(&vp, bx - vx0, by - vy0, 9, 9, hud->gold_idx);
        hud_draw_text(&vp, bx - vx0 + 2, by - vy0 + 1, "D", hud->gold_idx);
    } else {
        hud_fb_fill(&vp, px + tile_px - 3 - vx0,
                    py + tile_px - 3 - vy0, 3, 3, hud->gold_idx);
    }
}

static void hud_render_stacks(const realmrun_hud_view_model *hud,
                              const realmrun_frontend_session *fs,
                              const hud_fb *fb)
{
    if (!fs || !fs->opened)
        return;
    if (realmrun_frontend_session_sprites_hidden(fs))
        return;

    const realmrun_game *g = &fs->session.game;
    const realmrun_map_view *v = &fs->view;
    int tile_px = (int)(v->tile_px > 0 ? v->tile_px : 8u);
    int vp_x0 = hud->map_dst_x;
    int vp_y0 = hud->map_dst_y;
    int vp_x1 = hud->map_dst_x + (v->view_w > 0 ? v->view_w : fb->w);
    int vp_y1 = hud->map_dst_y + (v->view_h > 0 ? v->view_h : fb->h);
    if (vp_x0 < 0) vp_x0 = 0;
    if (vp_y0 < 0) vp_y0 = 0;
    if (vp_x1 > fb->w) vp_x1 = fb->w;
    if (vp_y1 > fb->h) vp_y1 = fb->h;
    if (vp_x1 <= vp_x0 || vp_y1 <= vp_y0)
        return;
    int viewer = realmrun_frontend_session_current_side(fs);
    if (hud->mainscr_art && viewer >= 1 && viewer < g->side_count &&
        ((fs->ai_mask >> (unsigned)viewer) & 1u)) {
        for (int hs = 1; hs < g->side_count; hs++) {
            if (g->sides[hs].active && !((fs->ai_mask >> (unsigned)hs) & 1u)) {
                viewer = hs;
                break;
            }
        }
    }

    for (int gi = 0; gi < REALMRUN_FRONTEND_MAX_GROUND_ITEMS; gi++) {
        const realmrun_ground_item *bag = &fs->ground_items[gi];
        if (!bag->used || !bag->item.occupied)
            continue;
        if (fs->hidden_map && viewer >= 1 && viewer < g->side_count &&
            !realmrun_fog_explored(&g->fog, viewer, bag->x, bag->y))
            continue;
        int px = (int)((int64_t)bag->x * tile_px) - (int)v->scroll_x + hud->map_dst_x;
        int py = (int)((int64_t)bag->y * tile_px) - (int)v->scroll_y + hud->map_dst_y;
        if (px + tile_px <= vp_x0 || px >= vp_x1 ||
            py + tile_px <= vp_y0 || py >= vp_y1)
            continue;
        if (hud->items_art && hud->items_art->pixels &&
            hud->items_art->width >= 256 && hud->items_art->height >= 128) {
            hud_fb_blit_sub(fb, px + (tile_px - 32) / 2, py + (tile_px - 32) / 2,
                            hud->items_art, 0, 0, 32, 32,
                            hud->items_lut, hud->items_key);
        } else {
            hud_fb_fill(fb, px + tile_px / 2 - 5, py + tile_px / 2 - 5,
                        10, 10, hud->gold_idx ? hud->gold_idx : hud->ink);
            hud_fb_frame(fb, px + tile_px / 2 - 5, py + tile_px / 2 - 5,
                         10, 10, hud->frame);
        }
    }

    for (int ci = 0; ci < g->cities.count; ci++) {
        const realmrun_city *c = &g->cities.cities[ci];
        if (c->razed || c->side != viewer ||
            c->vector_to < 0 || c->vector_to >= g->cities.count)
            continue;
        const realmrun_city *dc = &g->cities.cities[c->vector_to];
        if (dc->razed || dc->side != c->side)
            continue;
        int sx0 = (int)((int64_t)(c->x + 1u) * tile_px) - (int)v->scroll_x + hud->map_dst_x;
        int sy0 = (int)((int64_t)(c->y + 1u) * tile_px) - (int)v->scroll_y + hud->map_dst_y;
        int sx1 = (int)((int64_t)(dc->x + 1u) * tile_px) - (int)v->scroll_x + hud->map_dst_x;
        int sy1 = (int)((int64_t)(dc->y + 1u) * tile_px) - (int)v->scroll_y + hud->map_dst_y;
        hud_fb_dashed_line_clipped(fb, sx0, sy0, sx1, sy1,
                                   vp_x0, vp_y0, vp_x1, vp_y1, hud->gold_idx, 4);
    }

    for (int pass = 0; pass < 2; pass++) {
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        if ((i == hud->selected_stack_index) != (pass == 1))
            continue;
        const realmrun_stack *s = &g->stacks.stacks[i];
        if (s->used == 0 || s->count < 1)
            continue;

        /* Fog of war visibility filter (§3.3). */
        if (s->side != viewer && viewer >= 1 && viewer < g->side_count) {
            int allied = realmrun_diplo_relation_of(
                &fs->session.diplomacy, viewer, s->side) == REALMRUN_DIPLO_ALLIED;
            if (!realmrun_game_stack_visible_to(g, s, viewer, allied))
                continue;
        }

        /* Projection & viewport culling (§3.2). */
        int px = (int)((int64_t)s->x * tile_px) - (int)v->scroll_x + hud->map_dst_x;
        int py = (int)((int64_t)s->y * tile_px) - (int)v->scroll_y + hud->map_dst_y;
        int origin_x = 0, origin_y = 0;
        const hud_fb *stack_fb = fb;
        hud_fb clipped;
        if (hud->march_interp_active && i == hud->march_interp_stack) {
            px += hud->march_interp_ox;
            py += hud->march_interp_oy;
            /* Clip the shifted artwork itself, including sprite and flag overhang. */
            origin_x = vp_x0;
            origin_y = vp_y0;
            clipped = (hud_fb){
                fb->pixels + (size_t)vp_y0 * fb->pitch + vp_x0,
                vp_x1 - vp_x0, vp_y1 - vp_y0, fb->pitch
            };
            px -= origin_x;
            py -= origin_y;
            stack_fb = &clipped;
        } else if (px + tile_px <= vp_x0 || px >= vp_x1 ||
                   py + tile_px <= vp_y0 || py >= vp_y1) {
            continue;
        }

        uint8_t colour = hud->side_colour[hud_side_idx(s->side)];
        uint8_t mp_col = realmrun_stack_move_points(s) > 0 ? hud->ink : hud->frame;

        if (hud->mainscr_art) {
            int sside = hud_side_idx(s->side);
            int is_sel = (i == hud->selected_stack_index);
            int on_water = 0;
            if (hud->ship_art && hud->ship_art->pixels &&
                s->move_type != REALMRUN_MOVE_FLYING && fs->scene.map) {
                const uint8_t *tcell = realmrun_map_cell(fs->scene.map, s->x, s->y);
                int has_struct = 0;
                if (tcell && ((tcell[REALMRUN_CELL_STRUCTURE] & 0x3Fu) != 0 ||
                              tcell[REALMRUN_CELL_ROAD] != 0))
                    has_struct = 1;
                for (int ci = 0; !has_struct && ci < g->cities.count; ci++) {
                    const realmrun_city *c = &g->cities.cities[ci];
                    if (s->x >= c->x && s->x <= c->x + 1u &&
                        s->y >= c->y && s->y <= c->y + 1u)
                        has_struct = 1;
                }
                if (tcell && !has_struct) {
                    unsigned tslot = (unsigned)(tcell[0] & 0x1Fu);
                    size_t tlen = 0;
                    const uint8_t *trn = fs->scn
                        ? realmrun_scenario_blob(fs->scn, REALMRUN_SCN_TERRAIN, &tlen)
                        : NULL;
                    size_t soff = 6u + (size_t)tslot * 9u;
                    if (trn && soff + 9u <= tlen && trn[soff] != 0) {
                        const char *st = (const char *)(trn + soff);
                        if ((st[0] == 'w' || st[0] == 'W') &&
                            (st[1] == 'a' || st[1] == 'A'))
                            on_water = 1;
                        else if ((st[0] == 'i' || st[0] == 'I') &&
                                 (st[1] == 'w' || st[1] == 'W'))
                            on_water = 1;
                        else if ((st[0] == 's' || st[0] == 'S') &&
                                 (st[1] == 'h' || st[1] == 'H') &&
                                 (st[2] == 'o' || st[2] == 'O'))
                            on_water = 1;
                    } else if (tslot == 1u || tslot == 10u) {
                        on_water = 1;
                    }
                }
            }
            uint8_t hero_side_lut[256];
            const realmrun_pcx *u_art = on_water
                                            ? hud->ship_art
                                            : (hud->unit_art[sside] ? hud->unit_art[sside] : hud->unit_art[0]);
            const uint8_t *u_lut = on_water
                                       ? hud->ship_lut[sside]
                                       : (hud->unit_art[sside] ? hud->unit_lut[sside] : hud->unit_lut[0]);
            const uint8_t *u_key = on_water
                                       ? hud->ship_key
                                       : (hud->unit_art[sside] ? hud->unit_key[sside] : hud->unit_key[0]);
            if (!on_water) {
                int u;
                for (u = 0; u < s->count; u++) {
                    if (s->units[u].kind >= REALMRUN_GAME_HERO_KIND_BASE) {
                        int hid = (int)(s->units[u].kind - REALMRUN_GAME_HERO_KIND_BASE);
                        if (hid >= 0 && hid < REALMRUN_FRONTEND_HERO_POOL) {
                            const uint8_t *hlut = NULL, *hkey = NULL;
                            const realmrun_pcx *hart = hud_hero_art_for_index(
                                hud, fs->hero_pool[hid].her_index,
                                fs->hero_female[hid], &hlut, &hkey);
                            if (hart && hart->pixels) {
                                hud_fill_hero_side_lut(hud, hart, hlut, sside,
                                                       hero_side_lut);
                                u_art = hart;
                                u_lut = hero_side_lut;
                                u_key = hkey;
                            }
                        }
                        break;
                    }
                }
                if (u == s->count && s->count > 0)
                    hud_resolve_unit_sprite(hud, s->units[0].kind, sside,
                                            hero_side_lut, &u_art, &u_lut, &u_key);
            }
            if (u_art && u_art->pixels) {
                int dir = hud->stack_dir[i] & 7;
                int anim = hud->stack_anim[i] & 3;
                int sx = (int)u_art->width >= 520
                             ? (129 + dir * 49)
                             : ((int)u_art->width >= 177 ? 129 : 1);
                int sy = ((int)u_art->width >= 177 && (int)u_art->height >= 196)
                             ? (1 + anim * 49)
                             : 161;
                hud_fb_blit_sub(stack_fb, px, py, u_art, sx, sy, 48, 48, u_lut, u_key);
            }
            if (is_sel) {
                uint8_t brk = hud->gold_idx ? hud->gold_idx : hud->ink;
                int arm = 8;
                /* Top-left */
                hud_fb_fill(stack_fb, px, py, arm, 2, brk);
                hud_fb_fill(stack_fb, px, py, 2, arm, brk);
                /* Top-right */
                hud_fb_fill(stack_fb, px + tile_px - arm, py, arm, 2, brk);
                hud_fb_fill(stack_fb, px + tile_px - 2, py, 2, arm, brk);
                /* Bottom-left */
                hud_fb_fill(stack_fb, px, py + tile_px - 2, arm, 2, brk);
                hud_fb_fill(stack_fb, px, py + tile_px - arm, 2, arm, brk);
                /* Bottom-right */
                hud_fb_fill(stack_fb, px + tile_px - arm, py + tile_px - 2, arm, 2, brk);
                hud_fb_fill(stack_fb, px + tile_px - 2, py + tile_px - arm, 2, arm, brk);
            }
            int count = 0;
            for (int j = 0; j < REALMRUN_STACK_POOL; j++) {
                const realmrun_stack *sj = &g->stacks.stacks[j];
                if (sj->used && sj->count > 0 && sj->side == s->side &&
                    sj->x == s->x && sj->y == s->y) {
                    count += sj->count;
                }
            }
            if (count < 1) count = s->count > 0 ? s->count : 1;
            if (count > 8) count = 8;
            const realmrun_pcx *f_art = hud->flag_art[sside] ? hud->flag_art[sside] : hud->flag_art[0];
            const uint8_t *f_lut = hud->flag_art[sside] ? hud->flag_lut[sside] : hud->flag_lut[0];
            const uint8_t *f_key = hud->flag_art[sside] ? hud->flag_key[sside] : hud->flag_key[0];
            if (f_art && f_art->pixels && f_art->width >= 145 && f_art->height >= 83) {
                int fx = 1 + (count - 1) * 18;
                int fy = is_sel ? 19 : 1;
                hud_fb_blit_sub(stack_fb, px - 2, py - 2, f_art, fx, fy, 17, 17, f_lut, f_key);
            }
            if (s->defending)
                hud_draw_defending_badge(hud, fb, px + origin_x, py + origin_y, tile_px,
                                         vp_x0, vp_y0, vp_x1, vp_y1);
            continue;
        }

        if (tile_px < 16) {
            int ms = tile_px >= 6 ? tile_px - 2 : tile_px;
            int mx = px + (tile_px - ms) / 2;
            int my = py + (tile_px - ms) / 2;
            hud_fb_fill(stack_fb, mx, my, ms, ms, colour);
            if (ms >= 3)
                hud_fb_frame(stack_fb, mx, my, ms, ms, hud->frame);
            if (ms >= 4)
                hud_fb_fill(stack_fb, mx + 1, my + ms - 2, ms - 2, 1, mp_col);
        } else {
            int ms = tile_px - 4;
            if (ms < 12) ms = 12;
            if (ms > 20) ms = 20;
            int mx = px + (tile_px - ms) / 2;
            int my = py + (tile_px - ms) / 2;
            hud_fb_fill(stack_fb, mx, my, ms, ms, colour);
            hud_fb_frame(stack_fb, mx, my, ms, ms, hud->frame);

            int count = s->count;
            if (count > REALMRUN_STACK_MAX_UNITS)
                count = REALMRUN_STACK_MAX_UNITS;
            if (count <= 4) {
                hud_draw_pips(stack_fb, mx + 2, my + 3, ms - 4, count, hud->ink, hud->frame);
            } else {
                hud_draw_pips(stack_fb, mx + 2, my + 2, ms - 4, 4, hud->ink, hud->frame);
                hud_draw_pips(stack_fb, mx + 2, my + 6, ms - 4, count - 4, hud->ink, hud->frame);
            }
            hud_fb_fill(stack_fb, mx + 1, my + ms - 2, ms - 2, 1, mp_col);
        }

        /* Selected-stack corner brackets (§3.5). */
        if (i == hud->selected_stack_index) {
            int arm = tile_px / 3;
            if (arm > 3) arm = 3;
            if (arm < 1) arm = 1;
            /* Top-left */
            hud_fb_fill(stack_fb, px, py, arm, 1, hud->ink);
            hud_fb_fill(stack_fb, px, py, 1, arm, hud->ink);
            /* Top-right */
            hud_fb_fill(stack_fb, px + tile_px - arm, py, arm, 1, hud->ink);
            hud_fb_fill(stack_fb, px + tile_px - 1, py, 1, arm, hud->ink);
            /* Bottom-left */
            hud_fb_fill(stack_fb, px, py + tile_px - 1, arm, 1, hud->ink);
            hud_fb_fill(stack_fb, px, py + tile_px - arm, 1, arm, hud->ink);
            /* Bottom-right */
            hud_fb_fill(stack_fb, px + tile_px - arm, py + tile_px - 1, arm, 1, hud->ink);
            hud_fb_fill(stack_fb, px + tile_px - 1, py + tile_px - arm, 1, arm, hud->ink);
        }
        if (s->defending)
            hud_draw_defending_badge(hud, fb, px + origin_x, py + origin_y, tile_px,
                                     vp_x0, vp_y0, vp_x1, vp_y1);
    }
    }

    if (fs->hidden_map && fs->scene.map && viewer >= 1 && viewer < g->side_count) {
        unsigned mw = fs->scene.map->width;
        unsigned mh = fs->scene.map->height;
        int tx0 = (int)(v->scroll_x / tile_px);
        int ty0 = (int)(v->scroll_y / tile_px);
        int tx1 = (int)((v->scroll_x + (vp_x1 - vp_x0) + tile_px - 1) / tile_px);
        int ty1 = (int)((v->scroll_y + (vp_y1 - vp_y0) + tile_px - 1) / tile_px);
        if (tx0 < 0) tx0 = 0;
        if (ty0 < 0) ty0 = 0;
        if ((unsigned)tx1 >= mw) tx1 = (int)mw - 1;
        if ((unsigned)ty1 >= mh) ty1 = (int)mh - 1;
        for (int ty = ty0; ty <= ty1; ty++) {
            for (int tx = tx0; tx <= tx1; tx++) {
                int px = tx * tile_px - (int)v->scroll_x + hud->map_dst_x;
                int py = ty * tile_px - (int)v->scroll_y + hud->map_dst_y;
                int rx0 = px < vp_x0 ? vp_x0 : px;
                int ry0 = py < vp_y0 ? vp_y0 : py;
                int rx1 = (px + tile_px) > vp_x1 ? vp_x1 : (px + tile_px);
                int ry1 = (py + tile_px) > vp_y1 ? vp_y1 : (py + tile_px);
                if (rx1 <= rx0 || ry1 <= ry0)
                    continue;
                if (!realmrun_fog_explored(&g->fog, viewer, (unsigned)tx, (unsigned)ty)) {
                    hud_fb_fill(fb, rx0, ry0, rx1 - rx0, ry1 - ry0, hud->dark_idx);
                    continue;
                }
                if (!realmrun_fog_visible(&g->fog, viewer, (unsigned)tx, (unsigned)ty)) {
                    for (int yy = ry0; yy < ry1; yy++) {
                        uint8_t *row = fb->pixels + (size_t)yy * fb->pitch;
                        for (int xx = rx0; xx < rx1; xx++) {
                            if (((xx + yy) & 1) == 0)
                                row[xx] = hud->dark_idx;
                        }
                    }
                }
                if (hud->hidden_art && hud->hidden_art->pixels &&
                    hud->hidden_art->width >= 392 && hud->hidden_art->height >= 196 &&
                    tile_px == 48) {
                    int uN = ty > 0 &&
                        !realmrun_fog_explored(&g->fog, viewer, (unsigned)tx, (unsigned)(ty - 1));
                    int uS = ty + 1 < (int)mh &&
                        !realmrun_fog_explored(&g->fog, viewer, (unsigned)tx, (unsigned)(ty + 1));
                    int uW = tx > 0 &&
                        !realmrun_fog_explored(&g->fog, viewer, (unsigned)(tx - 1), (unsigned)ty);
                    int uE = tx + 1 < (int)mw &&
                        !realmrun_fog_explored(&g->fog, viewer, (unsigned)(tx + 1), (unsigned)ty);
                    int ox = rx0 - px;
                    int oy = ry0 - py;
                    int cw = rx1 - rx0;
                    int ch = ry1 - ry0;
                    int cells[6][2];
                    int cell_count = 0;

                    if (uN) {
                        cells[cell_count][0] = uW ? 0 : (uE ? 2 : 1);
                        cells[cell_count++][1] = 0;
                        if (uW && uE) {
                            cells[cell_count][0] = 2;
                            cells[cell_count++][1] = 0;
                        }
                    }
                    if (uS) {
                        cells[cell_count][0] = uW ? 0 : (uE ? 2 : 1);
                        cells[cell_count++][1] = 1;
                        if (uW && uE) {
                            cells[cell_count][0] = 2;
                            cells[cell_count++][1] = 1;
                        }
                    }
                    if (!uN && !uS) {
                        if (uW) {
                            cells[cell_count][0] = 5;
                            cells[cell_count++][1] = 0;
                        }
                        if (uE) {
                            cells[cell_count][0] = 5;
                            cells[cell_count++][1] = 1;
                        }
                        if (!uW && !uE) {
                            for (int row = 0; row < 2; row++) {
                                int ny = ty + (row == 0 ? 1 : -1);
                                if (ny < 0 || ny >= (int)mh)
                                    continue;
                                for (int col = 3; col <= 4; col++) {
                                    int nx = tx + (col == 3 ? 1 : -1);
                                    if (nx >= 0 && nx < (int)mw &&
                                        !realmrun_fog_explored(&g->fog, viewer,
                                                               (unsigned)nx, (unsigned)ny)) {
                                        cells[cell_count][0] = col;
                                        cells[cell_count++][1] = row;
                                    }
                                }
                            }
                        }
                    }
                    for (int i = 0; i < cell_count; i++) {
                        hud_fb_blit_sub(fb, rx0, ry0, hud->hidden_art,
                                        1 + cells[i][0] * 49 + ox,
                                        1 + cells[i][1] * 49 + oy, cw, ch,
                                        hud->hidden_lut, hud->hidden_key);
                    }
                }
            }
        }
    }
}

static void hud_render_strip(const realmrun_hud_view_model *hud,
                             const realmrun_frontend_session *fs,
                             const hud_fb *fb)
{
    hud_fb_fill(fb, 0, 0, REALMRUN_HUD_FB_W, REALMRUN_HUD_STRIP_H, hud->bg);
    hud_fb_fill(fb, 0, REALMRUN_HUD_STRIP_H - 1, REALMRUN_HUD_FB_W, 1, hud->ink);

    if (hud->spell_target_active && !realmrun_frontend_session_modals_up(fs)) {
        char target[64];
        snprintf(target, sizeof(target), "TARGET: %.14s", hud->spell_target_name);
        for (char *p = target; *p; p++)
            if (*p >= 'a' && *p <= 'z') *p = (char)(*p - 32);
        hud_draw_text(fb, 8, 6, target, hud->gold_idx);
        hud_draw_text(fb, 220, 6,
                      hud->spell_target_error[0] ? hud->spell_target_error :
                          "[ENTER/LMB CAST] [ESC CANCEL]", hud->gold_idx);
        return;
    }

    int turn = hud->turn;
    int side = hud->current_side;
    int32_t gold = hud->gold;
    int is_ai = hud->is_ai;
    int peace_pending = hud->peace_pending;
    int valid_side = (side >= 1 && side < REALMRUN_GAME_MAX_SIDES);

    if (fs && fs->opened) {
        const realmrun_game *g = &fs->session.game;
        turn = g->turn;
        side = g->current;
        valid_side = (side >= 1 && side < g->side_count && side < REALMRUN_GAME_MAX_SIDES);
        gold = valid_side ? g->sides[side].treasury : 0;
        is_ai = valid_side ? (int)((fs->ai_mask >> (unsigned)side) & 1u) : 0;
        peace_pending = hud_compute_peace_pending(hud, fs, side);
    }

    char buf[64];

    /* Zone 1: Turn Counter (x = 4..76) */
    snprintf(buf, sizeof(buf), "T:%02d", turn > 0 ? turn : 0);
    hud_draw_text(fb, 4, 6, buf, hud->ink);

    /* Zone 2: Side & Role (x = 84..316) */
    uint8_t scol = valid_side ? hud->side_colour[hud_side_idx(side)] : hud->side_colour[0];
    hud_fb_fill(fb, 84, 4, 12, 12, scol);
    hud_fb_frame(fb, 84, 4, 12, 12, hud->frame);

    if (valid_side && !is_ai) {
        hud_fb_fill(fb, 86, 6, 8, 8, hud->frame);
        hud_draw_icon(fb, 86, 6, 8, realmrun_seat_overlay_icon_for(side), hud->ink);
        snprintf(buf, sizeof(buf), "SIDE %d H", side);
    } else if (valid_side) {
        snprintf(buf, sizeof(buf), "SIDE %d AI", side);
    } else {
        snprintf(buf, sizeof(buf), "SIDE --");
    }
    hud_draw_text(fb, 100, 6, buf, hud->ink);

    /* Zone 3: Economy / Gold (x = 324..444) */
    if (valid_side)
        snprintf(buf, sizeof(buf), "G:%d", (int)gold);
    else
        snprintf(buf, sizeof(buf), "G:--");
    hud_draw_text(fb, 324, 6, buf, hud->ink);

    /* Zone 4: Status / Hints (x = 452..636) */
    if (peace_pending)
        hud_draw_text(fb, 452, 6, "[!]", hud->ink);

    if (hud->no_war_targets_notice)
        hud_draw_text(fb, 482, 6, "NO TARGETS AT WAR", hud->ink);
    else if (hud->no_bribe_notice)
        hud_draw_text(fb, 482, 6, "CANNOT BRIBE", hud->ink);
    else if (hud->no_search_notice)
        hud_draw_text(fb, 482, 6, "CANNOT SEARCH", hud->ink);
    else if (hud->spell_cast_notice[0])
        hud_draw_text(fb, 482, 6, hud->spell_cast_notice, hud->gold_idx);
    else {
        /* When the selected stack sits on a searchable ruin (item 12), squeeze
         * the [S]SEARCH hint in front; the default layout stays pixel-equal to
         * the pre-search HUD (pinned by the strip tests). */
        int searchable = 0;
        if (fs && fs->opened && hud->selected_stack_index >= 0 &&
            realmrun_ruin_search_preview(&fs->ruin_search, fs->scn,
                                         &fs->session.game,
                                         hud->current_side,
                                         hud->selected_stack_index) ==
                REALMRUN_RUIN_SEARCH_OK)
            searchable = 1;
        if (searchable) {
            hud_draw_text(fb, 482, 6, "[S]SEARCH", hud->ink);
            hud_draw_text(fb, 540, 6, "[P]PEACE", hud->ink);
            hud_draw_text(fb, 592, 6, "[B]BRIBE", hud->ink);
        } else {
            hud_draw_text(fb, 482, 6, "[P]PEACE", hud->ink);
            hud_draw_text(fb, 536, 6, "[B]BRIBE", hud->ink);
        }
    }
}

static void hud_draw_button(const hud_fb *fb, int x, int y, int w, int h,
                            const char *label, int focused,
                            uint8_t ink, uint8_t bg)
{
    int text_len = (int)strlen(label);
    int tx = x + (w - text_len * 6) / 2;
    int ty = y + (h - 7) / 2;
    if (focused) {
        hud_fb_fill(fb, x, y, w, h, ink);
        hud_draw_text(fb, tx, ty, label, bg);
    } else {
        hud_fb_fill(fb, x, y, w, h, bg);
        hud_fb_frame(fb, x, y, w, h, ink);
        hud_draw_text(fb, tx, ty, label, ink);
    }
}

static void hud_draw_text_outlined(const hud_fb *fb, int x, int y,
                                   const char *str, uint8_t fg, uint8_t outline)
{
    hud_draw_text(fb, x - 1, y,     str, outline);
    hud_draw_text(fb, x + 1, y,     str, outline);
    hud_draw_text(fb, x,     y - 1, str, outline);
    hud_draw_text(fb, x,     y + 1, str, outline);
    hud_draw_text(fb, x + 1, y + 1, str, outline);
    hud_draw_text(fb, x,     y,     str, fg);
}

static void hud_side_display_name(const realmrun_frontend_session *fs,
                                  int side, char *out, size_t cap)
{
    if (!out || cap == 0) return;
    if (side <= 0) {
        snprintf(out, cap, "Neutral");
        return;
    }
    if (fs && fs->session.seats && side < fs->session.seats->side_count &&
        fs->session.seats->sides[side].name[0]) {
        snprintf(out, cap, "%.20s", fs->session.seats->sides[side].name);
        return;
    }
    if (fs && fs->scn) {
        const realmrun_sides *sides = realmrun_scenario_sides(fs->scn);
        realmrun_side_record srec;
        int scn_slot = side;
        if (fs->session.seats && side < fs->session.seats->side_count &&
            fs->session.seats->sides[side].colour >= 0 &&
            fs->session.seats->sides[side].colour < 8) {
            scn_slot = fs->session.seats->sides[side].colour;
        }
        if (sides &&
            ((realmrun_sides_get(sides, (size_t)scn_slot, &srec) == REALMRUN_OK &&
              srec.name[0]) ||
             (scn_slot != side &&
              realmrun_sides_get(sides, (size_t)side, &srec) == REALMRUN_OK &&
              srec.name[0]))) {
            snprintf(out, cap, "%.20s", srec.name);
            return;
        }
    }
    snprintf(out, cap, "Side %d", side);
}

static void hud_side_upper_name(const realmrun_frontend_session *fs,
                                int side, char *out, size_t cap)
{
    hud_side_display_name(fs, side, out, cap);
    if (!out || cap == 0) return;
    for (char *p = out; *p; p++)
        if (*p >= 'a' && *p <= 'z') *p = (char)(*p - 32);
}

static void hud_format_victory_line(const realmrun_frontend_session *fs,
                                    const char *line, char *out, size_t cap)
{
    if (!out || cap == 0) return;
    if (!line) {
        out[0] = '\0';
        return;
    }
    static const char *const k_prefixes[2] = {
        "New owner: side ",
        "Previous owner: side "
    };
    static const char *const k_labels[2] = {
        "New owner: ",
        "Previous owner: "
    };
    for (int i = 0; i < 2; i++) {
        size_t plen = strlen(k_prefixes[i]);
        if (strncmp(line, k_prefixes[i], plen) == 0 &&
            line[plen] >= '0' && line[plen] <= '9') {
            int side = 0;
            for (const char *p = line + plen; *p >= '0' && *p <= '9'; p++)
                side = side * 10 + (*p - '0');
            char sname[32];
            hud_side_display_name(fs, side, sname, sizeof(sname));
            snprintf(out, cap, "%s%s", k_labels[i], sname);
            return;
        }
    }
    snprintf(out, cap, "%s", line);
}

static void hud_blit_faction_crest(const realmrun_hud_view_model *hud,
                                   const hud_fb *fb, int x, int y, int side)
{
    if (hud->shield_art && hud->shield_art->pixels &&
        hud->shield_art->width >= 160 && hud->shield_art->height >= 112 &&
        side >= 1 && side < REALMRUN_GAME_MAX_SIDES) {
        unsigned slot = hud->side_shield_slot[side] < 9
                            ? hud->side_shield_slot[side]
                            : (unsigned)(side - 1);
        int col = (int)(slot % 3u);
        int row = (int)(slot / 3u);
        hud_fb_blit_sub(fb, x, y, hud->shield_art,
                        1 + col * 53, 1 + row * 37, 31, 35,
                        hud->shield_lut, hud->shield_key);
    } else {
        uint8_t scol = hud->side_colour[hud_side_idx(side)];
        hud_fb_fill(fb, x + 4, y + 6, 22, 24, scol);
        hud_fb_frame(fb, x + 4, y + 6, 22, 24, hud->gold_idx);
    }
}

static void hud_draw_scroll_button(const realmrun_hud_view_model *hud,
                                   const hud_fb *fb,
                                   int x, int y, const char *label,
                                   int focused, int use_med)
{
    int text_len = (int)strlen(label);
    const realmrun_pcx *art = use_med ? hud->but_med_art : hud->but_smal_art;
    const uint8_t *lut = use_med ? hud->but_med_lut : hud->but_smal_lut;
    const uint8_t *key = use_med ? hud->but_med_key : hud->but_smal_key;
    int bw = use_med ? 138 : 102;
    int bh = 33;

        if (art && art->pixels && (int)art->width >= bw && (int)art->height >= 66) {
        int sy = focused ? 33 : 0;
        hud_fb_blit_sub(fb, x, y, art, 0, sy, bw, bh, lut, key);
        if (hud->text_ren && hud->text_ren->draw_text) {
            hud_draw_text_ex(hud, fb, x + bw / 2, y + 11, label,
                             hud->scroll_ink_idx,
                             focused ? (int)hud->gold_idx : -1,
                             REALMRUN_TEXT_UI_SM, REALMRUN_TEXT_ALIGN_CENTER);
        } else {
            int tx = x + (bw - text_len * 6) / 2;
            int ty = y + 13;
            if (focused)
                hud_draw_text(fb, tx + 1, ty + 1, label, hud->gold_idx);
            hud_draw_text(fb, tx, ty, label, hud->scroll_ink_idx);
        }
    } else {
        hud_draw_button(fb, x, y, bw, 26, label, focused, hud->ink, hud->bg);
    }
}

static void hud_draw_scroll_button_w(const realmrun_hud_view_model *hud,
                                     const hud_fb *fb,
                                     int x, int y, int bw, const char *label,
                                     int focused)
{
    int text_len = (int)strlen(label);
    const realmrun_pcx *art = hud->but_smal_art;
    const uint8_t *lut = hud->but_smal_lut;
    const uint8_t *key = hud->but_smal_key;
    int bh = 33;

    if (art && art->pixels && (int)art->width >= 102 && (int)art->height >= 66 &&
        bw >= 24 && bw <= 102) {
        int sy = focused ? 33 : 0;
        int lw = bw / 2;
        int rw = bw - lw;
        hud_fb_blit_sub(fb, x, y, art, 0, sy, lw, bh, lut, key);
        hud_fb_blit_sub(fb, x + lw, y, art, 102 - rw, sy, rw, bh, lut, key);
        if (hud->text_ren && hud->text_ren->draw_text) {
            hud_draw_text_ex(hud, fb, x + bw / 2, y + 11, label,
                             hud->scroll_ink_idx,
                             focused ? (int)hud->gold_idx : -1,
                             REALMRUN_TEXT_UI_SM, REALMRUN_TEXT_ALIGN_CENTER);
        } else {
            int tx = x + (bw - text_len * 6) / 2;
            int ty = y + 13;
            if (focused)
                hud_draw_text(fb, tx + 1, ty + 1, label, hud->gold_idx);
            hud_draw_text(fb, tx, ty, label, hud->scroll_ink_idx);
        }
    } else {
        hud_draw_button(fb, x, y + 4, bw, 26, label, focused, hud->gold_idx, hud->dark_idx);
    }
}

static void hud_blit_item_icon(const realmrun_hud_view_model *hud,
                               const hud_fb *fb, int x, int y, uint8_t icon)
{
    unsigned idx = icon & 31u;
    if (hud->items_art && hud->items_art->pixels &&
        hud->items_art->width >= 256 && hud->items_art->height >= 128) {
        int sx = (int)(idx & 7u) * 32;
        int sy = (int)(idx >> 3u) * 32;
        hud_fb_blit_sub(fb, x, y, hud->items_art, sx, sy, 32, 32,
                        hud->items_lut, hud->items_key);
    } else {
        hud_fb_fill(fb, x + 6, y + 6, 20, 20, hud->gold_idx ? hud->gold_idx : hud->ink);
        hud_fb_frame(fb, x + 6, y + 6, 20, 20, hud->frame);
    }
}

static void hud_fb_line(const hud_fb *fb, int x0, int y0, int x1, int y1,
                        uint8_t col)
{
    int dx = x1 > x0 ? x1 - x0 : x0 - x1;
    int sx = x0 < x1 ? 1 : -1;
    int dy = -(y1 > y0 ? y1 - y0 : y0 - y1);
    int sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    for (;;) {
        hud_fb_px(fb, x0, y0, col);
        hud_fb_px(fb, x0, y0 + 1, col);
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

/* 9x9 miniature pixel-art battlements castle glyph matching Original 1998 City Report. */
static void hud_draw_mini_castle(const hud_fb *fb, int x, int y,
                                 uint8_t fill_col, uint8_t edge_col,
                                 uint8_t hi_col)
{
    /* Crenellations row 0 */
    hud_fb_fill(fb, x,     y, 2, 1, fill_col);
    hud_fb_fill(fb, x + 3, y, 3, 1, fill_col);
    hud_fb_fill(fb, x + 7, y, 2, 1, fill_col);
    /* Parapet + tower body */
    hud_fb_fill(fb, x,     y + 1, 9, 2, fill_col);
    hud_fb_fill(fb, x + 1, y + 3, 7, 5, fill_col);
    /* Crisp highlights and gatehouse outline */
    hud_fb_px(fb, x, y, hi_col);
    hud_fb_px(fb, x + 3, y, hi_col);
    hud_fb_px(fb, x + 7, y, hi_col);
    hud_fb_fill(fb, x + 1, y + 3, 1, 4, hi_col);
    hud_fb_fill(fb, x,     y + 3, 1, 6, edge_col);
    hud_fb_fill(fb, x + 8, y + 3, 1, 6, edge_col);
    hud_fb_fill(fb, x + 3, y + 5, 3, 4, edge_col);
    hud_fb_fill(fb, x,     y + 8, 9, 1, edge_col);
}

static void hud_draw_radio_orb(const realmrun_hud_view_model *hud,
                               const hud_fb *fb, int x, int y,
                               int selected, const char *label)
{
    if (hud->butt_std_art && hud->butt_std_art->pixels &&
        hud->butt_std_art->width >= 245 && hud->butt_std_art->height >= 100) {
        hud_fb_blit_sub(fb, x, y - 2, hud->butt_std_art,
                        209, selected ? 19 : 0, 15, 18,
                        hud->butt_std_lut, hud->butt_std_key);
    } else {
        hud_fb_frame(fb, x, y + 1, 11, 11, hud->gold_idx);
        if (selected)
            hud_fb_fill(fb, x + 3, y + 4, 5, 5, hud->gold_idx);
        else
            hud_fb_fill(fb, x + 3, y + 4, 5, 5, hud->grey_idx);
    }
    if (label && *label) {
        hud_draw_text_ex(hud, fb, x + 20, y + 1, label,
                         selected ? hud->gold_idx : hud->white_idx,
                         (int)hud->dark_idx,
                         REALMRUN_TEXT_UI_SM, REALMRUN_TEXT_ALIGN_LEFT);
    }
}

static void hud_render_reports_minimap(const realmrun_hud_view_model *hud,
                                       const realmrun_frontend_session *fs,
                                       const hud_fb *fb, int dx, int dy)
{
    const realmrun_game *g = &fs->session.game;
    int cur = g->current;
    if (cur < 1 || cur >= g->side_count) cur = 1;

    const int fx  = dx + 28;
    const int fy  = dy + 94;
    const int mx0 = fx + 10;
    const int my0 = fy + 10;
    const int mw  = 188;
    const int mh  = 254;

    const realmrun_map *map = fs->scene.map;
    if (map && map->width > 0 && map->height > 0) {
        int use_strat = (fs->have_strat && fs->strat.pixels &&
                         fs->strat.width > 0 && fs->strat.height > 0);
        const uint8_t *strat_lut = use_strat ? hud_get_strat_lut(fs, NULL) : NULL;
        for (int py = 0; py < mh; py++) {
            unsigned ty = (unsigned)((py * (int)map->height) / mh);
            for (int px = 0; px < mw; px++) {
                unsigned tx = (unsigned)((px * (int)map->width) / mw);
                if (fs->hidden_map && cur >= 1 && cur < g->side_count &&
                    !realmrun_fog_explored(&g->fog, cur, tx, ty)) {
                    hud_fb_px(fb, mx0 + px, my0 + py, hud->dark_idx);
                    continue;
                }
                uint8_t col = hud->bg;
                if (use_strat) {
                    int sx = (px * (int)fs->strat.width) / mw;
                    int sy = (py * (int)fs->strat.height) / mh;
                    col = strat_lut[fs->strat.pixels[(size_t)sy * (size_t)fs->strat.width + (size_t)sx]];
                } else {
                    const uint8_t *cell = realmrun_map_cell(map, tx, ty);
                    if (cell && fs->have_terrcol) {
                        unsigned tslot = (fs->scene.use_slot0 || (fs->sprites && fs->sprites->any_loaded))
                                             ? (unsigned)(cell[0] & 0x1Fu)
                                             : (unsigned)cell[1];
                        int r = realmrun_terrcol_ramp(&fs->terrcol, tslot, 3);
                        if (r >= 0) col = (uint8_t)r;
                    }
                }
                hud_fb_px(fb, mx0 + px, my0 + py, col);
            }
        }
        for (int ci = 0; ci < g->cities.count; ci++) {
            const realmrun_city *c = &g->cities.cities[ci];
            if (c->razed) continue;
            if (fs->hidden_map && cur >= 1 && cur < g->side_count &&
                !realmrun_fog_explored(&g->fog, cur, c->x, c->y))
                continue;
            int cx = mx0 + ((int)c->x * mw) / (int)map->width;
            int cy = my0 + ((int)c->y * mh) / (int)map->height;
            if (hud->shield_art && hud->shield_art->width >= 160 &&
                hud->shield_art->height >= 112) {
                unsigned slot = (c->side >= 1 && c->side < REALMRUN_GAME_MAX_SIDES)
                                    ? hud->side_shield_slot[c->side]
                                    : 8u;
                if (slot > 8u) slot = 8u;
                hud_fb_blit_sub(fb, cx - 4, cy - 4, hud->shield_art,
                                33 + (int)(slot % 3u) * 53,
                                28 + (int)(slot / 3u) * 37,
                                8, 9, hud->shield_lut, hud->shield_key);
            } else {
                hud_fb_fill(fb, cx - 2, cy - 2, 5, 5, hud->side_colour[hud_side_idx(c->side)]);
                hud_fb_frame(fb, cx - 2, cy - 2, 5, 5, hud->gold_idx);
            }
        }
    }

    if (hud->frame200_art && hud->frame200_art->pixels &&
        hud->frame200_art->width >= 208 && hud->frame200_art->height >= 274) {
        hud_fb_blit_sub(fb, fx, fy, hud->frame200_art, 0, 0, 208, 274,
                        hud->frame200_lut, hud->frame200_key);
    } else {
        hud_fb_frame(fb, mx0 - 2, my0 - 2, mw + 4, mh + 4, hud->gold_idx);
    }
}

static uint32_t hud_history_metric(const realmrun_history_sample *smp, int side,
                                   uint8_t rkind)
{
    if (!smp || side < 1 || side >= REALMRUN_GAME_MAX_SIDES) return 0;
    switch (rkind) {
    case REALMRUN_REPORT_CITY:
        return smp->cities[side];
    case REALMRUN_REPORT_ARMY:
        return smp->armies[side];
    case REALMRUN_REPORT_GOLD:
        return smp->gold[side] > 0 ? (uint32_t)smp->gold[side] : 0u;
    default:
        return smp->score[side];
    }
}

static void hud_render_reports_axes(const realmrun_hud_view_model *hud,
                                    const hud_fb *fb, int gx0, int gy0,
                                    int gy1, int bar_max_w, long max_v,
                                    int is_history, int t0, int t1)
{
    for (int y = gy0; y <= gy1; y++)
        hud_fb_px(fb, gx0, y, hud->white_idx);
    for (int x = gx0; x <= gx0 + bar_max_w + 14; x++)
        hud_fb_px(fb, x, gy1, hud->white_idx);

    if (is_history) {
        /* Y-axis ticks (0, max/2, max) */
        char topbuf[32];
        snprintf(topbuf, sizeof(topbuf), "%ld", max_v);
        hud_draw_text_ex(hud, fb, gx0 - 4, gy0 - 2, topbuf, hud->white_idx,
                         (int)hud->dark_idx, REALMRUN_TEXT_UI_SM, REALMRUN_TEXT_ALIGN_RIGHT);
        hud_draw_text_ex(hud, fb, gx0 - 4, gy1 - 8, "0", hud->white_idx,
                         (int)hud->dark_idx, REALMRUN_TEXT_UI_SM, REALMRUN_TEXT_ALIGN_RIGHT);
        /* X-axis turns */
        char tb0[24], tb1[24];
        snprintf(tb0, sizeof(tb0), "T%d", t0);
        snprintf(tb1, sizeof(tb1), "T%d", t1);
        hud_draw_text_ex(hud, fb, gx0 + 6, gy1 + 3, tb0, hud->white_idx,
                         (int)hud->dark_idx, REALMRUN_TEXT_UI_SM, REALMRUN_TEXT_ALIGN_CENTER);
        if (t1 > t0 + 1) {
            char tbm[24];
            snprintf(tbm, sizeof(tbm), "T%d", (t0 + t1) / 2);
            hud_draw_text_ex(hud, fb, gx0 + bar_max_w / 2, gy1 + 3, tbm,
                             hud->white_idx, (int)hud->dark_idx,
                             REALMRUN_TEXT_UI_SM, REALMRUN_TEXT_ALIGN_CENTER);
        }
        hud_draw_text_ex(hud, fb, gx0 + bar_max_w - 6, gy1 + 3, tb1, hud->white_idx,
                         (int)hud->dark_idx, REALMRUN_TEXT_UI_SM, REALMRUN_TEXT_ALIGN_CENTER);
    } else {
        hud_fb_fill(fb, gx0, gy1 + 1, 1, 3, hud->white_idx);
        hud_draw_text_ex(hud, fb, gx0, gy1 + 6, "0", hud->white_idx, (int)hud->dark_idx,
                         REALMRUN_TEXT_UI_SM, REALMRUN_TEXT_ALIGN_CENTER);
        if (max_v >= 4) {
            long mid_v = max_v / 2;
            int mid_x = gx0 + (int)((mid_v * bar_max_w) / max_v);
            hud_fb_fill(fb, mid_x, gy1 + 1, 1, 3, hud->white_idx);
            char midbuf[32];
            snprintf(midbuf, sizeof(midbuf), "%ld", mid_v);
            hud_draw_text_ex(hud, fb, mid_x, gy1 + 6, midbuf, hud->white_idx,
                             (int)hud->dark_idx, REALMRUN_TEXT_UI_SM, REALMRUN_TEXT_ALIGN_CENTER);
        }
        hud_fb_fill(fb, gx0 + bar_max_w, gy1 + 1, 1, 3, hud->white_idx);
        char maxbuf[32];
        snprintf(maxbuf, sizeof(maxbuf), "%ld", max_v);
        hud_draw_text_ex(hud, fb, gx0 + bar_max_w, gy1 + 6, maxbuf, hud->white_idx,
                         (int)hud->dark_idx, REALMRUN_TEXT_UI_SM, REALMRUN_TEXT_ALIGN_CENTER);
    }
}

static void hud_render_reports_history(const realmrun_hud_view_model *hud,
                                       const realmrun_frontend_session *fs,
                                       const hud_fb *fb, int gx0, int gy0,
                                       int gy1, int bar_max_w)
{
    const realmrun_game *g = &fs->session.game;
    const realmrun_history *ht = &fs->session.history;
    uint8_t rkind = hud->dialog.report_kind;
    int plot_w = bar_max_w - 22;
    int plot_h = gy1 - gy0 - 16;

    if (ht->count == 0) {
        hud_render_reports_axes(hud, fb, gx0, gy0, gy1, bar_max_w, 10, 1, 1, g->turn);
        hud_draw_text_ex(hud, fb, gx0 + plot_w / 2, (gy0 + gy1) / 2,
                         "History builds over turns", hud->white_idx,
                         (int)hud->dark_idx, REALMRUN_TEXT_UI_SM, REALMRUN_TEXT_ALIGN_CENTER);
        return;
    }

    uint32_t max_v = 1;
    for (uint16_t i = 0; i < ht->count; i++) {
        for (int s = 1; s < g->side_count && s < REALMRUN_GAME_MAX_SIDES; s++) {
            uint32_t v = hud_history_metric(&ht->samples[i], s, rkind);
            if (v > max_v) max_v = v;
        }
    }
    int t0 = (int)ht->samples[0].turn;
    int t1 = (int)ht->samples[ht->count - 1].turn;
    hud_render_reports_axes(hud, fb, gx0, gy0, gy1, bar_max_w, (long)max_v, 1, t0, t1);

    for (int s = 1; s < g->side_count && s < REALMRUN_GAME_MAX_SIDES; s++) {
        if (!g->sides[s].active && hud_history_metric(&ht->samples[0], s, rkind) == 0)
            continue;
        uint8_t col = hud->side_colour[hud_side_idx(s)];
        int prev_x = -1, prev_y = -1;
        for (uint16_t i = 0; i < ht->count; i++) {
            uint32_t v = hud_history_metric(&ht->samples[i], s, rkind);
            int px = (ht->count == 1)
                ? (gx0 + 14)
                : (gx0 + 6 + (int)(((long)i * (plot_w - 6)) / (long)(ht->count - 1)));
            int py = gy1 - 3 - (int)(((uint64_t)v * (uint64_t)plot_h) / (uint64_t)max_v);
            if (py < gy0 + 4) py = gy0 + 4;
            if (py > gy1 - 3) py = gy1 - 3;
            if (prev_x >= 0)
                hud_fb_line(fb, prev_x, prev_y, px, py, col);
            if (ht->count <= 24 || i == 0 || i + 1 == ht->count)
                hud_fb_fill(fb, px - 1, py - 1, 3, 3, col);
            prev_x = px;
            prev_y = py;
        }
        if (prev_x >= 0 && hud->shield_art && hud->shield_art->width >= 160 &&
            hud->shield_art->height >= 112) {
            unsigned slot = hud->side_shield_slot[s] < 9 ? hud->side_shield_slot[s] : (unsigned)(s - 1);
            hud_fb_blit_sub(fb, gx0 + bar_max_w - 8, prev_y - 5, hud->shield_art,
                            33 + (int)(slot % 3u) * 53, 1 + (int)(slot / 3u) * 37,
                            11, 14, hud->shield_lut, hud->shield_key);
        }
    }
}

static void hud_render_reports_table(const realmrun_hud_view_model *hud,
                                     const realmrun_frontend_session *fs,
                                     const hud_fb *fb, int dx, int gy0, int gy1)
{
    const realmrun_game *g = &fs->session.game;
    int cur = g->current;
    if (cur < 1 || cur >= g->side_count) cur = 1;
    uint8_t rkind = hud->dialog.report_kind;
    const int tx0 = dx + 252;
    const int max_rows = 11;
    int total = 0;

    if (rkind == REALMRUN_REPORT_PROD) {
        for (int ci = 0; ci < g->cities.count; ci++)
            if (!g->cities.cities[ci].razed && g->cities.cities[ci].side == cur) total++;
        int sc = hud->dialog.report_scroll;
        if (total <= max_rows) sc = 0;
        else if (sc > total - max_rows) sc = total - max_rows;
        hud_draw_text_ex(hud, fb, tx0, gy0, "City (Lvl)        Producing       Turns",
                         hud->gold_idx, (int)hud->dark_idx,
                         REALMRUN_TEXT_UI_SM, REALMRUN_TEXT_ALIGN_LEFT);
        int seen = 0, row = 0;
        for (int ci = 0; ci < g->cities.count && row < max_rows; ci++) {
            const realmrun_city *c = &g->cities.cities[ci];
            if (c->razed || c->side != cur) continue;
            if (seen++ < sc) continue;
            char pbuf[16];
            if (c->selected >= 0 && c->selected < c->prod_count)
                snprintf(pbuf, sizeof(pbuf), "%.12s", c->prod[c->selected]);
            else
                snprintf(pbuf, sizeof(pbuf), "Idle");
            char line[80];
            if (c->selected >= 0)
                snprintf(line, sizeof(line), "%-14.14s L%d  %-12.12s %dt",
                         c->name, (int)c->level, pbuf, c->turns_left);
            else
                snprintf(line, sizeof(line), "%-14.14s L%d  %-12.12s --",
                         c->name, (int)c->level, pbuf);
            hud_draw_text_ex(hud, fb, tx0, gy0 + 18 + row * 19, line,
                             hud->white_idx, (int)hud->dark_idx,
                             REALMRUN_TEXT_UI_SM, REALMRUN_TEXT_ALIGN_LEFT);
            row++;
        }
        if (total == 0)
            hud_draw_text_ex(hud, fb, tx0, gy0 + 36, "No cities currently owned.",
                             hud->white_idx, (int)hud->dark_idx,
                             REALMRUN_TEXT_UI_SM, REALMRUN_TEXT_ALIGN_LEFT);
    } else if (rkind == REALMRUN_REPORT_HEROES) {
        int idxs[REALMRUN_FRONTEND_HERO_POOL];
        for (int hi = 0; hi < REALMRUN_FRONTEND_HERO_POOL && total < REALMRUN_FRONTEND_HERO_POOL; hi++) {
            if (fs->hero_sides[hi] == cur && fs->hero_pool[hi].level > 0 &&
                fs->hero_pool[hi].name[0]) {
                idxs[total++] = hi;
            }
        }
        int sc = hud->dialog.report_scroll;
        if (total <= max_rows) sc = 0;
        else if (sc > total - max_rows) sc = total - max_rows;
        hud_draw_text_ex(hud, fb, tx0, gy0, "Hero              Lvl  Items  Quest",
                         hud->gold_idx, (int)hud->dark_idx,
                         REALMRUN_TEXT_UI_SM, REALMRUN_TEXT_ALIGN_LEFT);
        for (int r = 0; r < max_rows && sc + r < total; r++) {
            const realmrun_hero *h = &fs->hero_pool[idxs[sc + r]];
            int has_q = 0;
            for (int qs = 0; qs < REALMRUN_QUEST_SLOTS; qs++) {
                if (g->quests[cur].quests[qs].active &&
                    g->quests[cur].quests[qs].hero == idxs[sc + r])
                    has_q = 1;
            }
            char line[80];
            snprintf(line, sizeof(line), "%-16.16s  L%-2d  %d/4    %s",
                     h->name, h->level, h->items.count, has_q ? "Active" : "-");
            hud_draw_text_ex(hud, fb, tx0, gy0 + 18 + r * 19, line,
                             hud->white_idx, (int)hud->dark_idx,
                             REALMRUN_TEXT_UI_SM, REALMRUN_TEXT_ALIGN_LEFT);
        }
        if (total == 0)
            hud_draw_text_ex(hud, fb, tx0, gy0 + 36, "No active heroes yet.",
                             hud->white_idx, (int)hud->dark_idx,
                             REALMRUN_TEXT_UI_SM, REALMRUN_TEXT_ALIGN_LEFT);
    } else if (rkind == REALMRUN_REPORT_SITES) {
        const realmrun_placement_table *st = fs->scene.sites;
        int nsites = st ? (int)st->count : 0;
        for (int si = 0; si < nsites; si++) {
            realmrun_placement sp;
            if (realmrun_placement_get(st, (uint16_t)si, &sp) == REALMRUN_OK && (!fs->hidden_map || realmrun_fog_explored(&g->fog, cur, sp.x, sp.y)))
                total++;
        }
        int sc = hud->dialog.report_scroll;
        if (sc < 0 || total <= max_rows) sc = 0;
        else if (sc > total - max_rows) sc = total - max_rows;
        hud_draw_text_ex(hud, fb, tx0, gy0, "Special Sites      Pos       Status", hud->gold_idx, (int)hud->dark_idx, REALMRUN_TEXT_UI_SM, REALMRUN_TEXT_ALIGN_LEFT);
        int shown = 0, discovered = 0;
        for (int si = 0; si < nsites && shown < max_rows; si++) {
            realmrun_placement sp;
            if (realmrun_placement_get(st, (uint16_t)si, &sp) != REALMRUN_OK) continue;
            if (fs->hidden_map && !realmrun_fog_explored(&g->fog, cur, sp.x, sp.y)) continue;
            if (discovered++ < sc) continue;
            int vis = (!fs->hidden_map || realmrun_fog_visible(&g->fog, cur, sp.x, sp.y));
            char side_status[24];
            const char *status = "Open";
            if (!vis) {
                status = "Shrouded";
            } else if (si < REALMRUN_FRONTEND_MAX_SITES && fs->site_razed[si]) {
                status = "Razed";
            } else if (si < REALMRUN_FRONTEND_MAX_SITES && fs->site_owner[si] >= 1) {
                snprintf(side_status, sizeof(side_status), "Side %d", (int)fs->site_owner[si]);
                status = side_status;
            }
            char line[80];
            snprintf(line, sizeof(line), "%-16.16s (%3u,%3u)  %s", sp.name, (unsigned)sp.x, (unsigned)sp.y, status);
            hud_draw_text_ex(hud, fb, tx0, gy0 + 18 + shown * 19, line, hud->white_idx, (int)hud->dark_idx, REALMRUN_TEXT_UI_SM, REALMRUN_TEXT_ALIGN_LEFT);
            shown++;
        }
        if (total == 0)
            hud_draw_text_ex(hud, fb, tx0, gy0 + 36, fs->hidden_map ? "No discovered special sites." : "No special sites in scenario.", hud->white_idx, (int)hud->dark_idx, REALMRUN_TEXT_UI_SM, REALMRUN_TEXT_ALIGN_LEFT);
    } else {
        const realmrun_placement_table *rt = fs->scene.ruins;
        int nruin = rt ? (int)rt->count : 0;
        for (int ri = 0; ri < nruin; ri++) {
            realmrun_placement rp;
            if (realmrun_placement_get(rt, (uint16_t)ri, &rp) == REALMRUN_OK && (!fs->hidden_map || realmrun_fog_explored(&g->fog, cur, rp.x, rp.y)))
                total++;
        }
        int sc = hud->dialog.report_scroll;
        if (sc < 0 || total <= max_rows) sc = 0;
        else if (sc > total - max_rows) sc = total - max_rows;
        hud_draw_text_ex(hud, fb, tx0, gy0, "Ruins & Sites     Pos       Status", hud->gold_idx, (int)hud->dark_idx, REALMRUN_TEXT_UI_SM, REALMRUN_TEXT_ALIGN_LEFT);
        int shown = 0, discovered = 0;
        for (int ri = 0; ri < nruin && shown < max_rows; ri++) {
            realmrun_placement rp;
            if (realmrun_placement_get(rt, (uint16_t)ri, &rp) != REALMRUN_OK) continue;
            if (fs->hidden_map && !realmrun_fog_explored(&g->fog, cur, rp.x, rp.y)) continue;
            if (discovered++ < sc) continue;
            int searched = realmrun_ruin_search_done(&fs->ruin_search, ri);
            int vis = (!fs->hidden_map || realmrun_fog_visible(&g->fog, cur, rp.x, rp.y));
            int known_searched = searched && (vis || realmrun_frontend_ruin_seen_searched(fs, cur, ri));
            char line[80];
            snprintf(line, sizeof(line), "%-16.16s (%3u,%3u)  %s", rp.name, (unsigned)rp.x, (unsigned)rp.y, known_searched ? "Searched" : (!vis ? "Shrouded" : "Open"));
            hud_draw_text_ex(hud, fb, tx0, gy0 + 18 + shown * 19, line, known_searched ? hud->grey_idx : hud->white_idx, (int)hud->dark_idx, REALMRUN_TEXT_UI_SM, REALMRUN_TEXT_ALIGN_LEFT);
            shown++;
        }
        if (total == 0)
            hud_draw_text_ex(hud, fb, tx0, gy0 + 36, fs->hidden_map ? "No discovered ruins." : "No ruins in scenario.", hud->white_idx, (int)hud->dark_idx, REALMRUN_TEXT_UI_SM, REALMRUN_TEXT_ALIGN_LEFT);
    }
    if (total > max_rows) {
        hud_draw_text_ex(hud, fb, tx0, gy1 - 12, "[Up/Down] Scroll rows",
                         hud->gold_idx, (int)hud->dark_idx,
                         REALMRUN_TEXT_UI_SM, REALMRUN_TEXT_ALIGN_LEFT);
    }
}

static void hud_draw_big_dialog(const realmrun_hud_view_model *hud,
                                const hud_fb *fb, const char *title)
{
    const int dx = REALMRUN_HUD_REPORT_MODAL_X;
    const int dy = REALMRUN_HUD_REPORT_MODAL_Y;
    const int dw = REALMRUN_HUD_REPORT_MODAL_W;
    const int dh = REALMRUN_HUD_REPORT_MODAL_H;
    int use_big = (hud->dlg_big_art && hud->dlg_big_art->pixels &&
                   hud->dlg_big_art->width >= (unsigned)dw &&
                   hud->dlg_big_art->height >= (unsigned)dh);
    if (use_big) {
        hud_fb_blit_sub(fb, dx, dy, hud->dlg_big_art, 0, 0, dw, dh,
                        hud->dlg_big_lut, hud->dlg_big_key);
        hud_draw_text_ex(hud, fb, dx + 312, dy + 20, title,
                         hud->scroll_ink_idx, -1,
                         REALMRUN_TEXT_DISPLAY_MD, REALMRUN_TEXT_ALIGN_CENTER);
    } else {
        hud_fb_fill(fb, dx, dy, dw, dh, hud->dark_idx);
        hud_fb_frame(fb, dx, dy, dw, dh, hud->gold_idx);
        hud_fb_frame(fb, dx + 2, dy + 2, dw - 4, dh - 4, hud->frame);
        hud_fb_frame(fb, dx + 4, dy + 4, dw - 8, dh - 8, hud->gold_idx);
        hud_fb_fill(fb, dx + 170, dy - 2, dw - 340, 26, hud->bg);
        hud_fb_frame(fb, dx + 170, dy - 2, dw - 340, 26, hud->gold_idx);
        hud_draw_text_ex(hud, fb, dx + dw / 2, dy + 4, title,
                         hud->gold_idx, (int)hud->dark_idx,
                         REALMRUN_TEXT_DISPLAY_MD, REALMRUN_TEXT_ALIGN_CENTER);
    }
}

static void hud_render_city_report_modal(const realmrun_hud_view_model *hud,
                                         const realmrun_frontend_session *fs,
                                         const hud_fb *fb)
{
    static const char *const k_titles[REALMRUN_REPORT_COUNT] = {
        "City Report", "Army Report", "Gold Report", "Production Report",
        "Hero Report", "Winning Report", "Ruins Report", "Sites Report"
    };
    const int dx = REALMRUN_HUD_REPORT_MODAL_X;
    const int dy = REALMRUN_HUD_REPORT_MODAL_Y;
    uint8_t rkind = hud->dialog.report_kind;
    if (rkind >= REALMRUN_REPORT_COUNT) rkind = REALMRUN_REPORT_CITY;
    hud_draw_big_dialog(hud, fb, k_titles[rkind]);

    if (!fs || !fs->opened)
        return;

    const realmrun_game *g = &fs->session.game;
    int cur = g->current;
    if (cur < 1 || cur >= g->side_count)
        cur = 1;

    int own_cities = 0, own_armies = 0, own_heroes = 0;
    int city_counts[REALMRUN_GAME_MAX_SIDES] = {0};
    int army_counts[REALMRUN_GAME_MAX_SIDES] = {0};
    long gold_vals[REALMRUN_GAME_MAX_SIDES] = {0};
    long win_vals[REALMRUN_GAME_MAX_SIDES] = {0};

    for (int ci = 0; ci < g->cities.count; ci++) {
        if (g->cities.cities[ci].razed) continue;
        int s = g->cities.cities[ci].side;
        if (s >= 1 && s < REALMRUN_GAME_MAX_SIDES) city_counts[s]++;
        if (s == cur) own_cities++;
    }
    for (int si = 0; si < REALMRUN_STACK_POOL; si++) {
        const realmrun_stack *st = &g->stacks.stacks[si];
        if (st->used && st->count > 0 && st->side >= 1 && st->side < REALMRUN_GAME_MAX_SIDES) {
            army_counts[st->side] += st->count;
            if (st->side == cur) own_armies += st->count;
        }
    }
    for (int hi = 0; hi < REALMRUN_FRONTEND_HERO_POOL; hi++) {
        if (fs->hero_sides[hi] == cur && fs->hero_pool[hi].level > 0) own_heroes++;
    }
    for (int s = 1; s < g->side_count && s < REALMRUN_GAME_MAX_SIDES; s++) {
        gold_vals[s] = g->sides[s].treasury > 0 ? (long)g->sides[s].treasury : 0L;
        long gpts = gold_vals[s] / 10L;
        if (gpts > 5000L) gpts = 5000L;
        win_vals[s] = (long)city_counts[s] * 100L + (long)army_counts[s] * 10L + gpts;
    }

    char sub[80];
    switch (rkind) {
    case REALMRUN_REPORT_CITY:
        snprintf(sub, sizeof(sub), "You own %d %s", own_cities, own_cities == 1 ? "city" : "cities");
        break;
    case REALMRUN_REPORT_ARMY:
        snprintf(sub, sizeof(sub), "You command %d %s", own_armies, own_armies == 1 ? "army" : "armies");
        break;
    case REALMRUN_REPORT_GOLD:
        snprintf(sub, sizeof(sub), "Treasury: %ld gold", (long)g->sides[cur].treasury);
        break;
    case REALMRUN_REPORT_PROD:
        snprintf(sub, sizeof(sub), "City Production & Destinations (%d cities)", own_cities);
        break;
    case REALMRUN_REPORT_HEROES:
        snprintf(sub, sizeof(sub), "Active Heroes (%d)", own_heroes);
        break;
    case REALMRUN_REPORT_WINNING:
        snprintf(sub, sizeof(sub), "Empire Power & Victory Standings");
        break;
    case REALMRUN_REPORT_RUINS: {
        unsigned known = 0;
        const realmrun_placement_table *rt = fs->scene.ruins;
        for (unsigned i = 0; rt && i < rt->count; i++) {
            realmrun_placement p;
            if (realmrun_placement_get(rt, (uint16_t)i, &p) == REALMRUN_OK && (!fs->hidden_map || realmrun_fog_explored(&g->fog, cur, p.x, p.y)))
                known++;
        }
        snprintf(sub, sizeof(sub), "Known Ruins (%u)", known);
        break;
    }
    default: {
        unsigned known = 0;
        const realmrun_placement_table *st = fs->scene.sites;
        for (unsigned i = 0; st && i < st->count; i++) {
            realmrun_placement p;
            if (realmrun_placement_get(st, (uint16_t)i, &p) == REALMRUN_OK && (!fs->hidden_map || realmrun_fog_explored(&g->fog, cur, p.x, p.y)))
                known++;
        }
        snprintf(sub, sizeof(sub), "Known Special Sites (%u)", known);
        break;
    }
    }
    hud_draw_text_ex(hud, fb, dx + 312, dy + 64, sub, hud->gold_idx, (int)hud->dark_idx, REALMRUN_TEXT_UI_MD, REALMRUN_TEXT_ALIGN_CENTER);
    hud_render_reports_minimap(hud, fs, fb, dx, dy);
    const int gx0 = dx + 276;
    const int gy0 = dy + 98;
    const int gy1 = dy + 334;
    const int bar_max_w = 270;
    const int can_history = hud_report_supports_history(rkind);
    if (hud->dialog.report_history_mode && can_history) {
        /* Leave clean vertical clearance above the History/Report radio orbs */
        hud_render_reports_history(hud, fs, fb, gx0, gy0, gy1, bar_max_w);
    } else if (!can_history || rkind == REALMRUN_REPORT_PROD ||
               rkind == REALMRUN_REPORT_HEROES ||
               rkind == REALMRUN_REPORT_RUINS ||
               rkind == REALMRUN_REPORT_SITES) {
        hud_render_reports_table(hud, fs, fb, dx, gy0, gy1);
    } else {
        long vals[REALMRUN_GAME_MAX_SIDES] = {0};
        long max_v = 1;
        int active_cnt = 0;
        for (int s = 1; s < g->side_count && s < REALMRUN_GAME_MAX_SIDES; s++) {
            if (!g->sides[s].active) continue;
            active_cnt++;
            if (rkind == REALMRUN_REPORT_CITY) vals[s] = city_counts[s];
            else if (rkind == REALMRUN_REPORT_ARMY) vals[s] = army_counts[s];
            else if (rkind == REALMRUN_REPORT_GOLD) vals[s] = gold_vals[s];
            else vals[s] = win_vals[s];
            if (vals[s] > max_v) max_v = vals[s];
        }
        hud_render_reports_axes(hud, fb, gx0, gy0, gy1, bar_max_w, max_v, 0, 0, 0);
        int row_step = (active_cnt > 0 && active_cnt <= 5) ? 36 : 30;
        int row = 0;
        for (int s = 1; s < g->side_count && s < REALMRUN_GAME_MAX_SIDES; s++) {
            if (!g->sides[s].active) continue;
            int ry = gy0 + 8 + row * row_step;
            if (hud->shield_art && hud->shield_art->width >= 160 && hud->shield_art->height >= 112) {
                unsigned slot = hud->side_shield_slot[s] < 9 ? hud->side_shield_slot[s] : (unsigned)(s - 1);
                hud_fb_blit_sub(fb, gx0 - 20, ry, hud->shield_art, 33 + (int)(slot % 3u) * 53, 1 + (int)(slot / 3u) * 37, 11, 14, hud->shield_lut, hud->shield_key);
            } else {
                hud_fb_fill(fb, gx0 - 16, ry + 1, 10, 12, hud->side_colour[hud_side_idx(s)]);
            }
            if (rkind == REALMRUN_REPORT_CITY) {
                int bw = (int)((vals[s] * bar_max_w) / max_v);
                uint8_t scol = hud->side_colour[hud_side_idx(s)];
                uint8_t hi = (s == cur || scol == hud->dark_idx) ? hud->gold_idx : hud->white_idx;
                if (vals[s] > 0 && bw < 9) bw = 9;
                if (bw > bar_max_w) bw = bar_max_w;
                if (bw > 0) {
                    const int step = 9;
                    int drawn = 0;
                    for (int xoff = 0; xoff + step <= bw; xoff += step) {
                        hud_draw_mini_castle(fb, gx0 + 2 + xoff, ry + 2, scol, hud->dark_idx, hi);
                        drawn++;
                    }
                    int rem = bw - drawn * step;
                    if (rem > 0) {
                        if (drawn == 0) {
                            hud_draw_mini_castle(fb, gx0 + 2, ry + 2, scol, hud->dark_idx, hi);
                        } else {
                            hud_fb_fill(fb, gx0 + 2 + drawn * step, ry + 4, rem, 6, scol);
                            hud_fb_fill(fb, gx0 + 2 + drawn * step, ry + 10, rem, 1, hud->dark_idx);
                        }
                    }
                }
            } else {
                int bw = (int)((vals[s] * bar_max_w) / max_v);
                if (vals[s] > 0 && bw < 4) bw = 4;
                if (bw > 0) {
                    hud_fb_fill(fb, gx0 + 2, ry + 1, bw, 11, hud->side_colour[hud_side_idx(s)]);
                    hud_fb_frame(fb, gx0 + 2, ry + 1, bw, 11, hud->gold_idx);
                }
            }

            char sname[32], info[72];
            hud_side_display_name(fs, s, sname, sizeof(sname));
            if (rkind == REALMRUN_REPORT_CITY)
                snprintf(info, sizeof(info), "%s: %d (%d armies)", sname,
                         city_counts[s], army_counts[s]);
            else if (rkind == REALMRUN_REPORT_ARMY)
                snprintf(info, sizeof(info), "%s: %d armies (%d cities)", sname,
                         army_counts[s], city_counts[s]);
            else if (rkind == REALMRUN_REPORT_GOLD)
                snprintf(info, sizeof(info), "%s: %ld gp", sname, (long)g->sides[s].treasury);
            else
                snprintf(info, sizeof(info), "%s: %ld pts", sname, win_vals[s]);
            hud_draw_text_ex(hud, fb, gx0 + 6, ry + 14, info,
                             s == cur ? hud->gold_idx : hud->white_idx,
                             (int)hud->dark_idx, REALMRUN_TEXT_UI_SM, REALMRUN_TEXT_ALIGN_LEFT);
            row++;
        }
    }

    hud_draw_scroll_button(hud, fb, dx + 64, dy + 382, "Other Reports",
                           hud->dialog.selected_button == 1, 1);
    if (can_history) {
        hud_draw_radio_orb(hud, fb, dx + 276, dy + 362,
                           hud->dialog.report_history_mode == 1, "History");
        hud_draw_radio_orb(hud, fb, dx + 276, dy + 386,
                           hud->dialog.report_history_mode == 0, "Report");
    }
    hud_draw_scroll_button(hud, fb, dx + 430, dy + 382, "Done",
                           hud->dialog.selected_button == 0, 1);
}

static void hud_render_options_modal(const realmrun_hud_view_model *hud,
                                     const hud_fb *fb)
{
    const int dx = REALMRUN_HUD_DLG_MED_X;
    const int dy = REALMRUN_HUD_DLG_MED_Y;
    const int dw = REALMRUN_HUD_DLG_MED_W;
    const int dh = REALMRUN_HUD_DLG_MED_H;

    int use_med = (hud->dlg_med_art && hud->dlg_med_art->pixels &&
                   hud->dlg_med_art->width >= (unsigned)dw &&
                   hud->dlg_med_art->height >= (unsigned)dh);
    if (use_med) {
        hud_fb_blit_sub(fb, dx, dy, hud->dlg_med_art, 0, 0, dw, dh,
                        hud->dlg_med_lut, hud->dlg_med_key);
        hud_draw_text_ex(hud, fb, dx + dw / 2, dy + 19, "Options & Preferences",
                         hud->scroll_ink_idx, -1,
                         REALMRUN_TEXT_DISPLAY_MD, REALMRUN_TEXT_ALIGN_CENTER);
    } else {
        hud_fb_fill(fb, dx, dy, dw, dh, hud->dark_idx);
        hud_fb_frame(fb, dx, dy, dw, dh, hud->gold_idx);
        hud_fb_frame(fb, dx + 2, dy + 2, dw - 4, dh - 4, hud->frame);
        hud_draw_text_ex(hud, fb, dx + dw / 2, dy + 14, "Options & Preferences",
                         hud->gold_idx, (int)hud->dark_idx,
                         REALMRUN_TEXT_DISPLAY_MD, REALMRUN_TEXT_ALIGN_CENTER);
    }

    const realmrun_options *opt = hud_options_const(hud);
    realmrun_options def;
    if (!opt) {
        realmrun_options_default(&def);
        opt = &def;
    }

    static const char *const k_tabs[REALMRUN_HUD_OPT_PAGE_COUNT] = {
        "1. Audio & Gameplay", "2. Display & Controls"
    };
    static const char *const k_labels[REALMRUN_HUD_OPT_PAGE_COUNT][REALMRUN_HUD_OPT_MAX_ROWS] = {
        {
            "Master Volume", "SFX Volume", "Music Volume", "Game Speed",
            "AI Turn Speed", "Combat Display", "Auto-Save",
            "W3CP Core Bug Fixes", "W3CP Balance Tweaks", "Smooth Motion", "VSync", "Audio Acoustics"
        }, {
            "Display Scaling", "CRT Scanlines", "Tactical Tile Grid",
            "Move Path Arrows", "Edge Map Scroll", "Mute When Unfocused",
            "End-Turn Confirm", "Hover Tooltips", "Ruleset Profile",
            "Display Filter", "Side Panels"
        }
    };
    static const char *const k_speeds[] = { "Slow", "Normal", "Fast", "Instant" };
    static const char *const k_ai[] = { "1x", "2x", "4x", "Instant" };
    static const char *const k_combats[] = { "Full Arena", "Fast", "Summary" };
    static const char *const k_autos[] = { "Off", "Every Turn", "Every 5 Turns" };
    static const char *const k_scales[] = { "Fit 4:3", "Integer", "Borderless" };
    static const char *const k_rulesets[] = { "Default.rul", "Frontier.rul" };

    int page = hud_clamp_i(hud->dialog.options_page, 0, REALMRUN_HUD_OPT_PAGE_COUNT - 1);
    for (int p = 0; p < REALMRUN_HUD_OPT_PAGE_COUNT; p++) {
        int tx = dx + 34 + p * 230;
        uint8_t colour = p == page ? hud->gold_idx : hud->white_idx;
        hud_fb_fill(fb, tx, dy + 42, 220, 18, hud->dark_idx);
        hud_fb_frame(fb, tx, dy + 42, 220, 18, p == page ? hud->gold_idx : hud->frame);
        hud_draw_text_ex(hud, fb, tx + 110, dy + 46, k_tabs[p], colour, -1,
                         REALMRUN_TEXT_UI_SM, REALMRUN_TEXT_ALIGN_CENTER);
    }

    const char *const values[REALMRUN_HUD_OPT_PAGE_COUNT][REALMRUN_HUD_OPT_MAX_ROWS] = {
        {
            [3] = k_speeds[hud_clamp_i(opt->game_speed, 0, REALMRUN_SPEED_COUNT - 1)],
            [4] = k_ai[hud_clamp_i(opt->ai_speed, 0, REALMRUN_AI_SPEED_COUNT - 1)],
            [5] = k_combats[hud_clamp_i(opt->combat_mode, 0, REALMRUN_COMBAT_MODE_COUNT - 1)],
            [6] = k_autos[hud_clamp_i(opt->autosave, 0, REALMRUN_AUTOSAVE_COUNT - 1)],
            [11] = realmrun_audio_mode_name(opt->audio_mode)
        }, {
            [0] = k_scales[hud_clamp_i(opt->scale_mode, 0, REALMRUN_SCALE_COUNT - 1)],
            [8] = k_rulesets[hud_clamp_i(opt->ruleset_profile, 0, REALMRUN_RULESET_COUNT - 1)],
            [9] = realmrun_display_mode_name(opt->display_mode)
        }
    };
    const int toggles[REALMRUN_HUD_OPT_PAGE_COUNT][REALMRUN_HUD_OPT_MAX_ROWS] = {
        { [7] = opt->w3cp_core, [8] = opt->w3cp_tweaks,
          [9] = opt->smooth_motion, [10] = opt->vsync },
        { 0, opt->crt_scanlines, opt->show_grid, opt->show_arrows, opt->edge_scroll,
          opt->mute_unfocused, opt->end_turn_confirm, opt->hover_tooltips,
          [10] = opt->side_panels }
    };
    const int volumes[] = { opt->master_vol, opt->sfx_vol, opt->music_vol };

    int sel = hud->dialog.selected_slot;
    int rows = page ? REALMRUN_HUD_OPT_ROW_COUNT : REALMRUN_HUD_OPT_AUDIO_ROWS;
    for (int r = 0; r < rows; r++) {
        int ry = dy + REALMRUN_HUD_OPT_ROW_Y + 2 + r * REALMRUN_HUD_OPT_ROW_H;
        int is_sel = (r == sel);
        if (is_sel)
            hud_fb_frame(fb, dx + 24, ry - 2, dw - 48, 18, hud->gold_idx);
        hud_draw_text_ex(hud, fb, dx + 34, ry + 1, k_labels[page][r],
                         is_sel ? hud->gold_idx : hud->white_idx,
                         (int)hud->dark_idx, REALMRUN_TEXT_UI_SM, REALMRUN_TEXT_ALIGN_LEFT);

        if (page == 0 && r < 3) {
            int val = hud_clamp_i(volumes[r], 0, 100);
            int bx = dx + 244;
            int bw = 150;
            hud_fb_fill(fb, bx, ry + 2, bw, 10, hud->dark_idx);
            hud_fb_frame(fb, bx, ry + 2, bw, 10, hud->gold_idx);
            int fill_w = (val * (bw - 2)) / 100;
            if (fill_w > 0)
                hud_fb_fill(fb, bx + 1, ry + 3, fill_w, 8, hud->green_idx);
            char pbuf[16];
            snprintf(pbuf, sizeof(pbuf), "%d%%", val);
            hud_draw_text_ex(hud, fb, bx + bw + 10, ry + 1, pbuf,
                             is_sel ? hud->gold_idx : hud->white_idx,
                             (int)hud->dark_idx, REALMRUN_TEXT_UI_SM, REALMRUN_TEXT_ALIGN_LEFT);
        } else if (values[page][r]) {
            char cbuf[36];
            snprintf(cbuf, sizeof(cbuf), "< %s >", values[page][r]);
            hud_draw_text_ex(hud, fb, dx + 244, ry + 1, cbuf,
                             is_sel ? hud->gold_idx : hud->white_idx,
                             (int)hud->dark_idx, REALMRUN_TEXT_UI_SM, REALMRUN_TEXT_ALIGN_LEFT);
        } else {
            int on = toggles[page][r];
            hud_draw_radio_orb(hud, fb, dx + 244, ry, on, on ? "Enabled" : "Off");
        }
    }

    hud_draw_text_ex(hud, fb, dx + dw / 2, dy + 286,
                     page == 0 ? "Warlords III Code Patch by trixy"
                               : "Alt+Enter/F11: Fullscreen | Tab: Switch Page",
                     hud->gold_idx, (int)hud->dark_idx,
                     REALMRUN_TEXT_UI_SM, REALMRUN_TEXT_ALIGN_CENTER);

    hud_draw_scroll_button(hud, fb, dx + 68, dy + 310, "Defaults",
                           hud->dialog.selected_button == 1, 1);
    hud_draw_scroll_button(hud, fb, dx + 312, dy + 310, "Save & Done",
                           hud->dialog.selected_button == 0, 1);
}

static void hud_render_modal_frame(const realmrun_hud_view_model *hud,
                                   const realmrun_frontend_session *fs,
                                   const hud_fb *fb, int have_small_art)
{
    char buf[80];
    char sname[32];

    if (hud->dialog.kind == REALMRUN_HUD_MODAL_HERO_LEVELUP) {
        const int ax = REALMRUN_HUD_DLG_ABIL_X;
        const int ay = REALMRUN_HUD_DLG_ABIL_Y;
        const int aw = REALMRUN_HUD_DLG_ABIL_W;
        const int ah = REALMRUN_HUD_DLG_ABIL_H;
        int side = hud->dialog.target_side;
        if (side < 1 || side >= REALMRUN_GAME_MAX_SIDES)
            side = (fs && fs->opened) ? fs->session.game.current : 1;
        if (side < 1 || side >= REALMRUN_GAME_MAX_SIDES)
            side = 1;

        if (hud->dlg_abil_art && hud->dlg_abil_art->pixels &&
            hud->dlg_abil_art->width >= (unsigned)aw &&
            hud->dlg_abil_art->height >= (unsigned)ah) {
            hud_fb_blit_sub(fb, ax, ay, hud->dlg_abil_art, 0, 0, aw, ah,
                            hud->dlg_abil_lut, hud->dlg_abil_key);
        } else {
            hud_fb_fill(fb, ax, ay, aw, ah, hud->dark_idx);
            hud_fb_frame(fb, ax, ay, aw, ah, hud->gold_idx);
            hud_fb_frame(fb, ax + 1, ay + 1, aw - 2, ah - 2, hud->gold_idx);
        }

        int hid = -1, female = 0;
        const realmrun_hero *h = NULL;
        int lvl_q = -1;
        if (fs && fs->opened) {
            lvl_q = realmrun_frontend_pending_levelup_for_side(fs, side);
            if (lvl_q >= 0 && lvl_q < REALMRUN_FRONTEND_HERO_POOL) {
                hid = lvl_q;
                female = (int)fs->hero_female[hid];
                h = &fs->hero_pool[hid];
            } else {
                h = realmrun_frontend_active_hero_const(fs, side, &hid, &female);
            }
        }

        const char *title = (lvl_q >= 0)
                                ? "HERO LEVEL UP! CHOOSE ABILITIES"
                                : "HERO ABILITIES & SKILLS";
        hud_draw_text_outlined(fb, ax + (aw - (int)strlen(title) * 6) / 2,
                               ay + 20, title, hud->gold_idx, hud->dark_idx);

        /* 128x160 painted portrait from HERO/<stem>.PCX */
        hud_fb_fill(fb, ax + 40, ay + 54, 128, 160, hud->dark_idx);
        hud_fb_frame(fb, ax + 39, ay + 53, 130, 162, hud->gold_idx);
        if (h) {
            const uint8_t *plut = NULL;
            const realmrun_pcx *part =
                hud_hero_art_for_index(hud, h->her_index, female, &plut, NULL);
            if (part && part->pixels && part->width >= 128 && part->height >= 160) {
                hud_fb_blit_sub(fb, ax + 40, ay + 54, part, 0, 0, 128, 160,
                                plut, NULL);
            } else {
                hud_blit_faction_crest(hud, fb, ax + 88, ay + 116, side);
            }
        }

        if (h) {
            const char *cname = "COMMANDER";
            if (fs && fs->gamedata && h->her_index >= 0 &&
                (size_t)h->her_index < fs->gamedata->her_count &&
                fs->gamedata->hers[h->her_index].class_name[0]) {
                cname = fs->gamedata->hers[h->her_index].class_name;
            }
            snprintf(buf, sizeof(buf), "%.28s", h->name[0] ? h->name : "COMMANDER");
            for (char *p = buf; *p; p++)
                if (*p >= 'a' && *p <= 'z') *p = (char)(*p - 32);
            hud_draw_text_outlined(fb, ax + 184, ay + 56, buf,
                                   hud->gold_idx, hud->dark_idx);

            const char *rtitle = h->has_class
                                     ? realmrun_hero_title_for_level(h, h->level, female)
                                     : NULL;
            if (!rtitle || !rtitle[0]) rtitle = cname;
            snprintf(buf, sizeof(buf), "LVL %d  %.16s (%.12s)",
                     h->level, rtitle, cname);
            for (char *p = buf; *p; p++)
                if (*p >= 'a' && *p <= 'z') *p = (char)(*p - 32);
            hud_draw_text_outlined(fb, ax + 184, ay + 74, buf,
                                   hud->white_idx, hud->dark_idx);

            long next_xp = (h->has_class && h->level >= 1 &&
                            h->level < REALMRUN_HERO_MAX_LEVEL &&
                            h->xp_thresholds[h->level - 1] > 0)
                               ? (long)h->xp_thresholds[h->level - 1]
                               : (long)(h->level * 10);
            if (h->level >= REALMRUN_HERO_MAX_LEVEL)
                snprintf(buf, sizeof(buf), "XP: %ld   (MAX LEVEL)", h->xp);
            else
                snprintf(buf, sizeof(buf), "XP: %ld / NEXT LVL: %ld", h->xp, next_xp);
            hud_draw_text_outlined(fb, ax + 184, ay + 92, buf,
                                   hud->white_idx, hud->dark_idx);

            snprintf(buf, sizeof(buf), "ABILITY POINTS AVAILABLE: %d", h->ap);
            hud_draw_text_outlined(fb, ax + 184, ay + 112, buf,
                                   h->ap > 0 ? hud->green_idx : hud->white_idx,
                                   hud->dark_idx);

            int sel_sl = hud->dialog.selected_slot;
            if (sel_sl >= 0 && sel_sl < REALMRUN_HERO_LEVELS && h->has_class) {
                char ebuf[48];
                realmrun_frontend_format_effect_slot(
                    fs, &h->class_skills[sel_sl], h->level, ebuf, sizeof(ebuf));
                snprintf(buf, sizeof(buf), "SKILL %d: %.32s", sel_sl + 1, ebuf);
                hud_draw_text_outlined(fb, ax + 184, ay + 134, buf,
                                       hud->gold_idx, hud->dark_idx);

                uint16_t scost = h->skill_ap_costs[sel_sl];
                if (h->skill_learned[sel_sl]) {
                    snprintf(buf, sizeof(buf), "STATUS: ALREADY LEARNED");
                    hud_draw_text_outlined(fb, ax + 184, ay + 152, buf,
                                           hud->gold_idx, hud->dark_idx);
                } else if (scost > 0u && h->ap >= (int)scost) {
                    snprintf(buf, sizeof(buf), "COST: %u AP (CLICK OR ENTER TO LEARN)",
                             (unsigned)scost);
                    hud_draw_text_outlined(fb, ax + 184, ay + 152, buf,
                                           hud->green_idx, hud->dark_idx);
                } else {
                    snprintf(buf, sizeof(buf), "COST: %u AP (SAVE AP FOR NEXT LEVEL)",
                             (unsigned)scost);
                    hud_draw_text_outlined(fb, ax + 184, ay + 152, buf,
                                           hud->grey_idx, hud->dark_idx);
                }
            } else {
                hud_draw_text_outlined(fb, ax + 184, ay + 138,
                                       "UNSPENT AP IS SAVED FOR FUTURE LEVELS.",
                                       hud->white_idx, hud->dark_idx);
            }
        }

        hud_draw_scroll_button(hud, fb, ax + 196, ay + 180, "LEARN",
                               hud->dialog.selected_button == 0, 0);
        hud_draw_scroll_button(hud, fb, ax + 336, ay + 180, "DONE",
                               hud->dialog.selected_button == 1, 0);

        /* 10-slot skill & spell table inside DLG_ABIL's 2x5 recessed dark boxes */
        for (int sl = 0; sl < REALMRUN_HERO_LEVELS; sl++) {
            int col = sl / 5;
            int row = sl % 5;
            int nx = ax + (col == 0 ? 41 : 274);
            int cx = ax + (col == 0 ? 185 : 418);
            int ry = ay + 234 + row * 22;

            if (!(hud->dlg_abil_art && hud->dlg_abil_art->pixels)) {
                hud_fb_fill(fb, nx, ry, 143, 20, hud->dark_idx);
                hud_fb_fill(fb, cx, ry, 52, 20, hud->dark_idx);
                hud_fb_frame(fb, nx, ry, 196, 20, hud->frame);
            }
            if (sl == hud->dialog.selected_slot) {
                hud_fb_frame(fb, nx, ry, 196, 21, hud->gold_idx);
                hud_fb_frame(fb, nx + 1, ry + 1, 194, 19, hud->gold_idx);
            }

            if (h && h->has_class &&
                h->class_skills[sl].effect_code != 0) {
                char ebuf[36];
                realmrun_frontend_format_effect_slot(
                    fs, &h->class_skills[sl], h->level, ebuf, sizeof(ebuf));
                snprintf(buf, sizeof(buf), "%.22s", ebuf);
                uint16_t cost = h->skill_ap_costs[sl];
                uint8_t ncol = hud->grey_idx;
                uint8_t ccol = hud->grey_idx;
                char cbuf[12];
                if (h->skill_learned[sl]) {
                    ncol = hud->gold_idx;
                    ccol = hud->gold_idx;
                    snprintf(cbuf, sizeof(cbuf), "LEARNED");
                } else if (cost > 0u && h->ap >= (int)cost) {
                    ncol = hud->white_idx;
                    ccol = hud->green_idx;
                    snprintf(cbuf, sizeof(cbuf), "%u AP", (unsigned)cost);
                } else {
                    snprintf(cbuf, sizeof(cbuf), "%u AP", (unsigned)cost);
                }
                hud_draw_text(fb, nx + 5, ry + 7, buf, ncol);
                int cw = (int)strlen(cbuf) * 6;
                hud_draw_text(fb, cx + (52 - cw) / 2, ry + 7, cbuf, ccol);
            } else {
                hud_draw_text(fb, nx + 5, ry + 7, "---", hud->grey_idx);
            }
        }

        /* Row 5 (y = ay + 344): active bonuses & spellbook summary */
        if (h) {
            int sy = ay + 344;
            realmrun_effect_slot act_slots[REALMRUN_HERO_LEVELS];
            size_t acnt = realmrun_hero_active_effects(
                h, fs ? fs->session.codepatch : NULL, act_slots,
                REALMRUN_HERO_LEVELS);
            long lead = 0, str = 0, mv = 0, inc = 0;
            for (size_t k = 0; k < acnt; k++) {
                uint16_t ec = act_slots[k].effect_code;
                long p1 = (long)act_slots[k].param1;
                if (ec == REALMRUN_EFFECT_LEADERSHIP) lead += p1;
                else if (ec == REALMRUN_EFFECT_PERSONAL_STR ||
                         ec == REALMRUN_EFFECT_PERSONAL_COMBAT ||
                         ec == REALMRUN_EFFECT_ITEM_GROUP_BONUS ||
                         ec == REALMRUN_EFFECT_COMBAT_MOD_38 ||
                         ec == REALMRUN_EFFECT_COMBAT_MOD_39) str += p1;
                else if (ec == REALMRUN_EFFECT_PERSONAL_MOVE ||
                         ec == REALMRUN_EFFECT_GROUP_MOVE) mv += p1;
                else if (ec == REALMRUN_EFFECT_INCOME) inc += p1;
            }
            snprintf(buf, sizeof(buf), "LEAD:+%ld STR:+%ld MV:+%ld",
                     lead, str, mv);
            hud_draw_text(fb, ax + 45, sy + 7, buf, hud->gold_idx);
            snprintf(buf, sizeof(buf), "GOLD:+%ld/T", inc);
            hud_draw_text(fb, ax + 278, sy + 7, buf, hud->gold_idx);
            snprintf(buf, sizeof(buf), "SPL:%u", (unsigned)h->spell_count);
            hud_draw_text(fb, ax + 424, sy + 7, buf, hud->white_idx);
        }

        const char *hint = "CLICK ANY AFFORDABLE SKILL OR USE ARROWS + ENTER   ESC: SAVE AP";
        hud_draw_text_outlined(fb, ax + (aw - (int)strlen(hint) * 6) / 2,
                               ay + 394, hint, hud->gold_idx, hud->dark_idx);
        return;
    }

    if (hud->dialog.kind == REALMRUN_HUD_MODAL_HERO_OFFER) {
        const int hx = REALMRUN_HUD_DLG_HINF_X;
        const int hy = REALMRUN_HUD_DLG_HINF_Y;
        const int hw = REALMRUN_HUD_DLG_HINF_W;
        const int hh = REALMRUN_HUD_DLG_HINF_H;
        int side = (fs && fs->hero_offer.pending) ? fs->hero_offer.side
                                                  : hud->dialog.target_side;
        if (side < 1 || side >= REALMRUN_GAME_MAX_SIDES) side = 1;

        if (hud->dlg_hinf_art && hud->dlg_hinf_art->pixels &&
            hud->dlg_hinf_art->width >= (unsigned)hw &&
            hud->dlg_hinf_art->height >= (unsigned)hh) {
            hud_fb_blit_sub(fb, hx, hy, hud->dlg_hinf_art, 0, 0, hw, hh,
                            hud->dlg_hinf_lut, hud->dlg_hinf_key);
        } else {
            hud_fb_fill(fb, hx, hy, hw, hh, hud->dark_idx);
            hud_fb_frame(fb, hx, hy, hw, hh, hud->gold_idx);
        }

        const char *title = "HERO OFFERS TO JOIN!";
        hud_draw_text_outlined(fb, hx + (hw - (int)strlen(title) * 6) / 2, hy + 17,
                               title, hud->gold_idx, hud->dark_idx);

        hud_fb_fill(fb, hx + 26, hy + 48, 128, 160, hud->dark_idx);
        hud_fb_frame(fb, hx + 25, hy + 47, 130, 162, hud->gold_idx);
        if (fs && fs->hero_offer.pending) {
            const uint8_t *plut = NULL;
            const realmrun_pcx *part = hud_hero_art_for_index(
                hud, fs->hero_offer.her_index, fs->hero_offer.female, &plut, NULL);
            if (part && part->pixels && part->width >= 128 && part->height >= 160) {
                hud_fb_blit_sub(fb, hx + 26, hy + 48, part, 0, 0, 128, 160,
                                plut, NULL);
            } else {
                hud_blit_faction_crest(hud, fb, hx + 74, hy + 110, side);
            }

            snprintf(buf, sizeof(buf), "%.28s", fs->hero_offer.name);
            for (char *p = buf; *p; p++)
                if (*p >= 'a' && *p <= 'z') *p = (char)(*p - 32);
            hud_draw_text_outlined(fb, hx + 166, hy + 56, buf,
                                   hud->gold_idx, hud->dark_idx);

            snprintf(buf, sizeof(buf), "CLASS: %.20s", fs->hero_offer.class_name);
            for (char *p = buf; *p; p++)
                if (*p >= 'a' && *p <= 'z') *p = (char)(*p - 32);
            hud_draw_text_outlined(fb, hx + 166, hy + 78, buf,
                                   hud->white_idx, hud->dark_idx);

            snprintf(buf, sizeof(buf), "HIRING FEE: %d GOLD",
                     (int)fs->hero_offer.cost);
            hud_draw_text_outlined(fb, hx + 166, hy + 104, buf,
                                   hud->gold_idx, hud->dark_idx);

            int32_t treas = fs->session.game.sides[side].treasury;
            snprintf(buf, sizeof(buf), "TREASURY:   %d GOLD", (int)treas);
            hud_draw_text_outlined(fb, hx + 166, hy + 124, buf,
                                   hud->white_idx, hud->dark_idx);

            if (fs->hero_offer.ally_count > 0) {
                snprintf(buf, sizeof(buf), "+%d ALLIES ACCOMPANY HERO!",
                         fs->hero_offer.ally_count);
                hud_draw_text_outlined(fb, hx + 166, hy + 150, buf,
                                       hud->green_idx, hud->dark_idx);
            } else {
                hud_draw_text_outlined(fb, hx + 166, hy + 150,
                                       "SEEKS GLORY UNDER YOUR BANNER!",
                                       hud->ink, hud->dark_idx);
            }
            int hcnt = realmrun_frontend_side_hero_count(fs, side);
            snprintf(buf, sizeof(buf), "ACTIVE HEROES: %d / %d",
                     hcnt, REALMRUN_FRONTEND_HEROES_PER_SIDE);
            hud_draw_text_outlined(fb, hx + 166, hy + 174, buf,
                                   hud->white_idx, hud->dark_idx);
        }

        hud_draw_scroll_button(hud, fb, hx + 58,  hy + 224, "HIRE",
                               hud->dialog.selected_button == 0, 0);
        hud_draw_scroll_button(hud, fb, hx + 220, hy + 224, "DECLINE",
                               hud->dialog.selected_button == 1, 0);
        return;
    }

    if (hud->dialog.kind == REALMRUN_HUD_MODAL_HERO_DEATH) {
        const int kx = REALMRUN_HUD_DLG_DETH_X;
        const int ky = REALMRUN_HUD_DLG_DETH_Y;
        const int kw = REALMRUN_HUD_DLG_DETH_W;
        const int kh = REALMRUN_HUD_DLG_DETH_H;
        if (hud->dlg_deth_art && hud->dlg_deth_art->pixels &&
            hud->dlg_deth_art->width >= (unsigned)kw &&
            hud->dlg_deth_art->height >= (unsigned)kh) {
            hud_fb_blit_sub(fb, kx, ky, hud->dlg_deth_art, 0, 0, kw, kh,
                            hud->dlg_deth_lut, hud->dlg_deth_key);
        } else {
            hud_fb_fill(fb, kx, ky, kw, kh, hud->dark_idx);
            hud_fb_frame(fb, kx, ky, kw, kh, hud->gold_idx);
            hud_fb_frame(fb, kx + 1, ky + 1, kw - 2, kh - 2, hud->gold_idx);
        }
        const char *title = "A HERO HAS FALLEN!";
        hud_draw_text_outlined(fb, kx + (kw - (int)strlen(title) * 6) / 2, ky + 20,
                               title, hud->gold_idx, hud->dark_idx);

        int tx = kx + 48;
        if (fs) {
            const uint8_t *plut = NULL;
            const realmrun_pcx *part = hud_hero_art_for_index(
                hud, fs->pending_death_her_index, fs->pending_death_female,
                &plut, NULL);
            if (part && part->pixels && part->width >= 128 && part->height >= 120) {
                hud_fb_blit_sub(fb, kx + 32, ky + 48, part, 0, 0, 108, 110,
                                plut, NULL);
                hud_fb_frame(fb, kx + 31, ky + 47, 110, 112, hud->gold_idx);
                tx = kx + 156;
            }
            snprintf(buf, sizeof(buf), "%.28s WAS SLAIN!",
                     fs->pending_death_name[0] ? fs->pending_death_name : "YOUR HERO");
            for (char *p = buf; *p; p++)
                if (*p >= 'a' && *p <= 'z') *p = (char)(*p - 32);
            hud_draw_text_outlined(fb, tx, ky + 62, buf, hud->gold_idx, hud->dark_idx);

            if (fs->pending_death_dropped > 0) {
                snprintf(buf, sizeof(buf), "%d ARTIFACT(S) DROPPED ON THE BATTLEFIELD.",
                         fs->pending_death_dropped);
            } else {
                snprintf(buf, sizeof(buf), "THE REALM MOURNS THIS NOBLE CHAMPION.");
            }
            hud_draw_text_outlined(fb, tx, ky + 88, buf, hud->white_idx, hud->dark_idx);
        }
        hud_draw_scroll_button(hud, fb, kx + (kw - 102) / 2, ky + 144,
                               "CONTINUE", 1, 0);
        return;
    }

    if (hud->dialog.kind == REALMRUN_HUD_MODAL_HERO_INFO) {
        const int hx = REALMRUN_HUD_DLG_HINF_X;
        const int hy = REALMRUN_HUD_DLG_HINF_Y;
        const int hw = REALMRUN_HUD_DLG_HINF_W;
        const int hh = REALMRUN_HUD_DLG_HINF_H;
        int side = hud->dialog.target_side;
        if (side < 1 || side >= REALMRUN_GAME_MAX_SIDES)
            side = (fs && fs->opened) ? fs->session.game.current : 1;
        if (side < 1 || side >= REALMRUN_GAME_MAX_SIDES)
            side = 1;

        if (hud->dlg_hinf_art && hud->dlg_hinf_art->pixels &&
            hud->dlg_hinf_art->width >= (unsigned)hw &&
            hud->dlg_hinf_art->height >= (unsigned)hh) {
            hud_fb_blit_sub(fb, hx, hy, hud->dlg_hinf_art, 0, 0, hw, hh,
                            hud->dlg_hinf_lut, hud->dlg_hinf_key);
        } else if (hud->dlg_smal_art && hud->dlg_smal_art->pixels) {
            hud_fb_blit_sub(fb, REALMRUN_HUD_DLG_SMAL_X, REALMRUN_HUD_DLG_SMAL_Y,
                            hud->dlg_smal_art, 0, 0,
                            REALMRUN_HUD_DLG_SMAL_W, REALMRUN_HUD_DLG_SMAL_H,
                            hud->dlg_smal_lut, hud->dlg_smal_key);
        } else {
            hud_fb_fill(fb, hx, hy, hw, hh, hud->dark_idx);
            hud_fb_frame(fb, hx, hy, hw, hh, hud->gold_idx);
            hud_fb_frame(fb, hx + 1, hy + 1, hw - 2, hh - 2, hud->frame);
        }

        int hid = -1, female = 0;
        const realmrun_hero *h = (fs && fs->opened)
            ? realmrun_frontend_active_hero_const(fs, side, &hid, &female)
            : NULL;
        const uint8_t *icons = (fs && fs->opened)
            ? realmrun_frontend_active_hero_icons_const(fs, side)
            : NULL;
        int hcnt = (fs && fs->opened) ? realmrun_frontend_side_hero_count(fs, side) : 0;

        if (hcnt > 1)
            snprintf(buf, sizeof(buf), "HERO & ARTIFACTS (%d HEROES - [ ] CYCLE)", hcnt);
        else
            snprintf(buf, sizeof(buf), "HERO & ARTIFACTS");
        hud_draw_text_outlined(fb, hx + (hw - (int)strlen(buf) * 6) / 2, hy + 17,
                               buf, hud->gold_idx, hud->dark_idx);

        hud_blit_faction_crest(hud, fb, hx + 32, hy + 56, side);
        uint8_t hero_side_lut[256];
        const realmrun_pcx *u_art = hud->unit_art[hud_side_idx(side)]
                                        ? hud->unit_art[hud_side_idx(side)]
                                        : hud->unit_art[0];
        const uint8_t *u_lut = hud->unit_art[hud_side_idx(side)]
                                   ? hud->unit_lut[hud_side_idx(side)]
                                   : hud->unit_lut[0];
        const uint8_t *u_key = hud->unit_art[hud_side_idx(side)]
                                   ? hud->unit_key[hud_side_idx(side)]
                                   : hud->unit_key[0];
        if (h) {
            const uint8_t *hlut = NULL, *hkey = NULL;
            const realmrun_pcx *hart =
                hud_hero_art_for_index(hud, h->her_index, female, &hlut, &hkey);
            if (hart && hart->pixels) {
                hud_fill_hero_side_lut(hud, hart, hlut, side, hero_side_lut);
                u_art = hart;
                u_lut = hero_side_lut;
                u_key = hkey;
            }
        }
        hud_fb_frame(fb, hx + 69, hy + 49, 51, 51, hud->gold_idx);
        if (u_art && u_art->pixels && u_art->width >= 98 && u_art->height >= 209)
            hud_fb_blit_sub(fb, hx + 71, hy + 51, u_art, 1, 161, 47, 47, u_lut, u_key);
        else
            hud_fb_fill(fb, hx + 70, hy + 50, 49, 49, hud->dark_idx);

        if (h) {
            snprintf(buf, sizeof(buf), "%.24s", h->name[0] ? h->name : "COMMANDER");
            for (char *p = buf; *p; p++)
                if (*p >= 'a' && *p <= 'z') *p = (char)(*p - 32);
            hud_draw_text_outlined(fb, hx + 128, hy + 50, buf, hud->gold_idx, hud->dark_idx);
            const char *rtitle = h->has_class
                                     ? realmrun_hero_title_for_level(h, h->level, female)
                                     : NULL;
            if (!rtitle || !rtitle[0])
                rtitle = "COMMANDER";
            snprintf(buf, sizeof(buf), "LVL %d  %.18s", h->level, rtitle);
            for (char *p = buf; *p; p++)
                if (*p >= 'a' && *p <= 'z') *p = (char)(*p - 32);
            hud_draw_text_outlined(fb, hx + 128, hy + 66, buf, hud->white_idx, hud->dark_idx);
            long nxp = (h->has_class && h->level >= 1 &&
                        h->level < REALMRUN_HERO_MAX_LEVEL &&
                        h->xp_thresholds[h->level - 1] > 0)
                           ? (long)h->xp_thresholds[h->level - 1]
                           : (long)(h->level * 10);
            snprintf(buf, sizeof(buf), "XP:%ld/%ld  AP:%d  CMB:+%ld",
                     h->xp, nxp, h->ap, realmrun_hero_combat_bonus(h));
            hud_draw_text_outlined(fb, hx + 128, hy + 82, buf, hud->ink, hud->dark_idx);
        }

        int sel_slot = hud->dialog.selected_slot & 3;
        for (int sl = 0; sl < REALMRUN_ITEM_SLOTS; sl++) {
            int sx = hx + 76 + sl * 60;
            int sy = hy + 114;
            hud_fb_fill(fb, sx, sy, 44, 44, hud->dark_idx);
            if (sl == sel_slot) {
                hud_fb_frame(fb, sx - 1, sy - 1, 46, 46, hud->gold_idx);
                hud_fb_frame(fb, sx, sy, 44, 44, hud->gold_idx);
            } else {
                hud_fb_frame(fb, sx, sy, 44, 44, hud->frame);
            }
            if (h && h->items.slots[sl].occupied) {
                uint8_t icon = icons ? icons[sl] : 10u;
                hud_blit_item_icon(hud, fb, sx + 6, sy + 6, icon);
            } else {
                hud_draw_text(fb, sx + 16, sy + 18, "--", hud->frame);
            }
        }

        if (h && h->items.slots[sel_slot].occupied) {
            const realmrun_item *it = &h->items.slots[sel_slot];
            snprintf(buf, sizeof(buf), "%.32s", it->name[0] ? it->name : "ARTIFACT");
            int tw = (int)strlen(buf) * 6;
            hud_draw_text_outlined(fb, hx + (hw - tw) / 2, hy + 166,
                                   buf, hud->gold_idx, hud->dark_idx);
            snprintf(buf, sizeof(buf), "+%ld COMBAT   VALUE: %u GOLD",
                     it->combat_bonus, (unsigned)it->value);
            tw = (int)strlen(buf) * 6;
            hud_draw_text_outlined(fb, hx + (hw - tw) / 2, hy + 182,
                                   buf, hud->white_idx, hud->dark_idx);
        } else {
            const char *empty_lbl = "EMPTY SATCHEL SLOT";
            int tw = (int)strlen(empty_lbl) * 6;
            hud_draw_text_outlined(fb, hx + (hw - tw) / 2, hy + 174,
                                   empty_lbl, hud->ink, hud->dark_idx);
        }

        if (fs && fs->opt_quests_off) {
            hud_draw_scroll_button(hud, fb, hx + 24,  hy + 212, "DROP",
                                   hud->dialog.selected_button == 0, 0);
            hud_draw_scroll_button(hud, fb, hx + 139, hy + 212, "SKILLS",
                                   hud->dialog.selected_button == 2, 0);
            hud_draw_scroll_button(hud, fb, hx + 254, hy + 212, "CLOSE",
                                   hud->dialog.selected_button == 1, 0);
        } else {
            hud_draw_scroll_button_w(hud, fb, hx + 24,  hy + 212, 78, "DROP",
                                     hud->dialog.selected_button == 0);
            hud_draw_scroll_button_w(hud, fb, hx + 108, hy + 212, 78, "SKILLS",
                                     hud->dialog.selected_button == 2);
            hud_draw_scroll_button_w(hud, fb, hx + 192, hy + 212, 78, "QUEST",
                                     hud->dialog.selected_button == 3);
            hud_draw_scroll_button_w(hud, fb, hx + 276, hy + 212, 78, "CLOSE",
                                     hud->dialog.selected_button == 1);
        }
        int show_trade = 0;
        if (fs && fs->opened) {
            int act_hid = -1;
            realmrun_frontend_active_hero_const(fs, side, &act_hid, NULL);
            if (act_hid >= 0 &&
                realmrun_frontend_companion_hero_on_tile(fs, side, act_hid) >= 0)
                show_trade = 1;
        }
        if (show_trade)
            hud_draw_scroll_button_w(hud, fb, hx + 145, hy + 184, 96,
                                     "TRADE", hud->dialog.selected_button == 4);

        if (hud->dialog.item_name[0]) {
            int tw = (int)strlen(hud->dialog.item_name) * 6;
            hud_draw_text_outlined(fb, hx + (hw - tw) / 2, hy + 244,
                                   hud->dialog.item_name, hud->gold_idx, hud->dark_idx);
        }

        const char *hint = "[L] Skills   [M] Spells   [J] Quest   [ ] Cycle Hero";
        hud_draw_text_ex(hud, fb, hx + hw / 2, hy + 258, hint,
                         hud->gold_idx, (int)hud->dark_idx,
                         REALMRUN_TEXT_UI_SM, REALMRUN_TEXT_ALIGN_CENTER);
        return;
    }

    if (hud->dialog.kind == REALMRUN_HUD_MODAL_ITEM_PICKUP) {
        const int ix = REALMRUN_HUD_DLG_IPOP_X;
        const int iy = REALMRUN_HUD_DLG_IPOP_Y;
        const int iw = REALMRUN_HUD_DLG_IPOP_W;
        const int ih = REALMRUN_HUD_DLG_IPOP_H;
        if (hud->dlg_ipop_art && hud->dlg_ipop_art->pixels &&
            hud->dlg_ipop_art->width >= (unsigned)iw &&
            hud->dlg_ipop_art->height >= (unsigned)ih) {
            hud_fb_blit_sub(fb, ix, iy, hud->dlg_ipop_art, 0, 0, iw, ih,
                            hud->dlg_ipop_lut, hud->dlg_ipop_key);
        } else {
            hud_fb_fill(fb, ix, iy, iw, ih, hud->dark_idx);
            hud_fb_frame(fb, ix, iy, iw, ih, hud->gold_idx);
            hud_fb_frame(fb, ix + 1, iy + 1, iw - 2, ih - 2, hud->gold_idx);
        }
        const char *title = "ITEM FOUND!";
        hud_draw_text_outlined(fb, ix + (iw - (int)strlen(title) * 6) / 2, iy + 13,
                               title, hud->gold_idx, hud->dark_idx);
        hud_fb_fill(fb, ix + 24, iy + 44, 40, 40, hud->dark_idx);
        hud_fb_frame(fb, ix + 23, iy + 43, 42, 42, hud->gold_idx);
        hud_blit_item_icon(hud, fb, ix + 28, iy + 48, hud->dialog.item_icon);

        snprintf(buf, sizeof(buf), "%.24s",
                 hud->dialog.item_name[0] ? hud->dialog.item_name : "ARTIFACT");
        hud_draw_text_outlined(fb, ix + 74, iy + 46, buf, hud->gold_idx, hud->dark_idx);
        snprintf(buf, sizeof(buf), "+%d COMBAT (%uG)",
                 hud->dialog.item_bonus, (unsigned)hud->dialog.item_value);
        hud_draw_text_outlined(fb, ix + 74, iy + 64, buf, hud->white_idx, hud->dark_idx);
        hud_draw_text_outlined(fb, ix + 74, iy + 80, "EQUIPPED BY HERO",
                               hud->ink, hud->dark_idx);

        hud_draw_scroll_button(hud, fb, ix + (iw - 102) / 2, iy + 106,
                               "CONTINUE", 1, 0);
        return;
    }

    const int dx = REALMRUN_HUD_DLG_SMAL_X;
    const int dy = REALMRUN_HUD_DLG_SMAL_Y;
    const int dw = REALMRUN_HUD_DLG_SMAL_W;

    const int dh = REALMRUN_HUD_DLG_SMAL_H;
    if (have_small_art) {
        hud_fb_blit_sub(fb, dx, dy, hud->dlg_smal_art, 0, 0, dw, dh,
                        hud->dlg_smal_lut, hud->dlg_smal_key);
    } else {
        hud_fb_fill(fb, dx, dy, dw, dh, hud->dark_idx);
        hud_fb_frame(fb, dx, dy, dw, dh, hud->gold_idx);
        hud_fb_frame(fb, dx + 2, dy + 2, dw - 4, dh - 4, hud->frame);
    }

    if (hud->dialog.kind == REALMRUN_HUD_MODAL_INCOMING_PEACE) {
        int s = hud->dialog.target_side;
        hud_side_upper_name(fs, s, sname, sizeof(sname));

        const char *title = "PEACE ENVOY";
        hud_draw_text_outlined(fb, dx + (dw - (int)strlen(title) * 6) / 2, dy + 22,
                               title, hud->gold_idx, hud->dark_idx);

        hud_blit_faction_crest(hud, fb, dx + 44, dy + 86, s);
        snprintf(buf, sizeof(buf), "%s", sname);
        hud_draw_text_outlined(fb, dx + 90, dy + 88, buf, hud->gold_idx, hud->dark_idx);
        hud_draw_text_outlined(fb, dx + 90, dy + 106, "OFFERS A TREATY OF PEACE.",
                               hud->white_idx, hud->dark_idx);
        hud_draw_text_outlined(fb, dx + 90, dy + 132, "WILL YOU ACCEPT PEACE?",
                               hud->ink, hud->dark_idx);

        hud_draw_scroll_button(hud, fb, dx + 34,  dy + 206, "ACCEPT",
                               hud->dialog.selected_button == 0, 1);
        hud_draw_scroll_button(hud, fb, dx + 185, dy + 206, "DECLINE",
                               hud->dialog.selected_button == 1, 1);
    } else if (hud->dialog.kind == REALMRUN_HUD_MODAL_OFFER_PEACE) {
        int m = hud->dialog.target_side;
        hud_side_upper_name(fs, m, sname, sizeof(sname));

        const char *title = "OFFER PEACE";
        hud_draw_text_outlined(fb, dx + (dw - (int)strlen(title) * 6) / 2, dy + 22,
                               title, hud->gold_idx, hud->dark_idx);

        int ire = 0;
        const realmrun_codepatch *cp = NULL;
        if (fs && fs->opened) {
            int cur = fs->session.game.current;
            ire = realmrun_diplo_disposition(&fs->session.diplomacy, m, cur);
            cp = fs->session.codepatch;
        }
        int band = realmrun_diplo_report_band(cp, ire);
        const char *label = realmrun_diplo_report_band_label(band);

        hud_blit_faction_crest(hud, fb, dx + 44, dy + 84, m);
        hud_draw_text_outlined(fb, dx + 90, dy + 86, sname, hud->gold_idx, hud->dark_idx);
        snprintf(buf, sizeof(buf), "DISPOSITION: %s", label);
        hud_draw_text_outlined(fb, dx + 90, dy + 104, buf, hud->white_idx, hud->dark_idx);
        if (hud->dialog.eligible_count > 1) {
            hud_draw_text_outlined(fb, dx + 90, dy + 130,
                                   "LEFT / RIGHT: SELECT FACTION",
                                   hud->ink, hud->dark_idx);
        } else {
            hud_draw_text_outlined(fb, dx + 90, dy + 130,
                                   "DISPATCH PEACE ENVOY?",
                                   hud->ink, hud->dark_idx);
        }

        hud_draw_scroll_button(hud, fb, dx + 34,  dy + 206, "SEND",
                               hud->dialog.selected_button == 0, 1);
        hud_draw_scroll_button(hud, fb, dx + 185, dy + 206, "CANCEL",
                               hud->dialog.selected_button == 1, 1);
    } else if (hud->dialog.kind == REALMRUN_HUD_MODAL_VICTORY) {
        const char *title = "CITY CONQUERED";
        hud_draw_text_outlined(fb, dx + (dw - (int)strlen(title) * 6) / 2, dy + 22,
                               title, hud->gold_idx, hud->dark_idx);

        int text_cx = dx + dw / 2;
        if (hud->victory_art && hud->victory_art->pixels &&
            hud->victory_art->width >= 100 && hud->victory_art->height >= 116) {
            hud_fb_blit_sub(fb, dx + 30, dy + 72, hud->victory_art,
                            0, 0, 100, 116, hud->victory_lut, NULL);
            hud_fb_frame(fb, dx + 29, dy + 71, 102, 118, hud->gold_idx);
            text_cx = dx + 136 + (dw - 166) / 2;
        }

        int lines = realmrun_victory_view_line_count(&hud->victory);
        int base_y = dy + 96 - (lines > 2 ? (lines - 2) * 8 : 0);
        for (int i = 0; i < lines; i++) {
            const char *line = realmrun_victory_view_line_text(&hud->victory, i);
            char vbuf[96];
            hud_format_victory_line(fs, line, vbuf, sizeof(vbuf));
            int len = (int)strlen(vbuf);
            hud_draw_text_outlined(fb, text_cx - (len * 6) / 2, base_y + i * 18,
                                   vbuf, i == 0 ? hud->gold_idx : hud->white_idx,
                                   hud->dark_idx);
        }

        hud_draw_scroll_button(hud, fb, dx + (dw - 138) / 2, dy + 206,
                               "CONTINUE", 1, 1);
    } else if (hud->dialog.kind == REALMRUN_HUD_MODAL_OFFER_BRIBE) {
        int m = hud->dialog.target_side;
        hud_side_upper_name(fs, m, sname, sizeof(sname));
        int ladder_count = 0;
        const int32_t *amounts = realmrun_diplo_bribe_amounts(&ladder_count);
        int32_t amount = amounts[hud->dialog.amount_index];

        const char *title = "SEND TRIBUTE";
        hud_draw_text_outlined(fb, dx + (dw - (int)strlen(title) * 6) / 2, dy + 22,
                               title, hud->gold_idx, hud->dark_idx);

        int ire = 0;
        int ire_after = 0;
        const realmrun_codepatch *cp = NULL;
        if (fs && fs->opened) {
            int cur = fs->session.game.current;
            ire = realmrun_diplo_disposition(&fs->session.diplomacy, m, cur);
            ire_after = ire;
            cp = fs->session.codepatch;
            if (fs->session.game.sides[cur].treasury >= amount) {
                realmrun_diplo_bribe_preview(&fs->session.diplomacy,
                                             &fs->session.game, cp, cur, m,
                                             amount, &ire, &ire_after);
            }
        }
        int band = realmrun_diplo_report_band(cp, ire);
        const char *label = realmrun_diplo_report_band_label(band);

        int tx = dx + 44;
        if (hud->bribe_art && hud->bribe_art->pixels &&
            hud->bribe_art->width >= 128 && hud->bribe_art->height >= 128) {
            int bh = hud->bribe_art->height > 128 ? 128 : (int)hud->bribe_art->height;
            hud_fb_blit_sub(fb, dx + 28, dy + 68, hud->bribe_art,
                            0, (int)hud->bribe_art->height - bh, 128, bh,
                            hud->bribe_lut, NULL);
            hud_fb_frame(fb, dx + 27, dy + 67, 130, bh + 2, hud->gold_idx);
            tx = dx + 166;
        } else {
            hud_blit_faction_crest(hud, fb, dx + 34, dy + 74, m);
            tx = dx + 76;
        }

        hud_draw_text_outlined(fb, tx, dy + 74, sname, hud->gold_idx, hud->dark_idx);
        snprintf(buf, sizeof(buf), "STATUS: %s", label);
        hud_draw_text_outlined(fb, tx, dy + 92, buf, hud->white_idx, hud->dark_idx);
        snprintf(buf, sizeof(buf), "GOLD: %d", (int)amount);
        hud_draw_text_outlined(fb, tx, dy + 114, buf, hud->gold_idx, hud->dark_idx);
        snprintf(buf, sizeof(buf), "IRE: %d > %d", ire, ire_after);
        hud_draw_text_outlined(fb, tx, dy + 132, buf, hud->white_idx, hud->dark_idx);
        hud_draw_text_outlined(fb, tx, dy + 158, "ARROWS: ADJUST",
                               hud->ink, hud->dark_idx);

        hud_draw_scroll_button(hud, fb, dx + 34,  dy + 206, "PAY GOLD",
                               hud->dialog.selected_button == 0, 1);
        hud_draw_scroll_button(hud, fb, dx + 185, dy + 206, "CANCEL",
                               hud->dialog.selected_button == 1, 1);
    } else if (hud->dialog.kind == REALMRUN_HUD_MODAL_SPLIT) {
        /* P1-UI-WIRING: stack split / group dialog. */
        const char *title = "SPLIT GROUP";
        hud_draw_text_outlined(fb, dx + (dw - (int)strlen(title) * 6) / 2, dy + 22,
                               title, hud->gold_idx, hud->dark_idx);

        const realmrun_stack *sel = fs && fs->opened
            ? realmrun_stack_at_const(&fs->session.game.stacks,
                                      hud->selected_stack_index) : NULL;
        if (sel)
            snprintf(buf, sizeof(buf), "PARTY AT (%d, %d)", sel->x, sel->y);
        else
            snprintf(buf, sizeof(buf), "PARTY");
        hud_draw_text_outlined(fb, dx + 48, dy + 66, buf, hud->gold_idx,
                               hud->dark_idx);

        hud_draw_text_outlined(fb, dx + 48, dy + 104, "UNITS TO SPLIT OFF:",
                               hud->ink, hud->dark_idx);
        hud_draw_button(fb, dx + 194, dy + 98, 24, 20, "<", 0,
                        hud->gold_idx, hud->dark_idx);
        hud_draw_button(fb, dx + 258, dy + 98, 24, 20, ">", 0,
                        hud->gold_idx, hud->dark_idx);
        snprintf(buf, sizeof(buf), "%d", hud->dialog.split_take);
        hud_draw_text_outlined(fb, dx + 238 - (int)strlen(buf) * 3, dy + 104,
                               buf, hud->white_idx, hud->dark_idx);
        snprintf(buf, sizeof(buf), "REMAINS %d  -  NEW GROUP %d",
                 hud->dialog.split_max - hud->dialog.split_take,
                 hud->dialog.split_take);
        hud_draw_text_outlined(fb, dx + 48, dy + 132, buf, hud->ink,
                               hud->dark_idx);
        hud_draw_text_outlined(fb, dx + 48, dy + 160, "LEFT/RIGHT TO ADJUST",
                               hud->ink, hud->dark_idx);

        hud_draw_scroll_button(hud, fb, dx + 34,  dy + 206, "SPLIT",
                               hud->dialog.selected_button == 0, 1);
        hud_draw_scroll_button(hud, fb, dx + 185, dy + 206, "CANCEL",
                               hud->dialog.selected_button == 1, 1);
    } else if (hud->dialog.kind == REALMRUN_HUD_MODAL_SEARCH_RUIN) {
        const char *title = "EXPLORE RUIN";
        hud_draw_text_outlined(fb, dx + (dw - (int)strlen(title) * 6) / 2, dy + 22,
                               title, hud->gold_idx, hud->dark_idx);

        int rx = -1, ry = -1, units = 0;
        const realmrun_stack *sel = fs && fs->opened
            ? realmrun_stack_at_const(&fs->session.game.stacks,
                                      hud->selected_stack_index) : NULL;
        if (sel) {
            rx = sel->x;
            ry = sel->y;
            units = sel->count;
        }

        int tx = dx + 48;
        if (hud->sage_art && hud->sage_art->pixels &&
            hud->sage_art->width >= 80 && hud->sage_art->height >= 110) {
            hud_fb_blit_sub(fb, dx + 36, dy + 76, hud->sage_art,
                            0, 0, 80, 110, hud->sage_lut, NULL);
            hud_fb_frame(fb, dx + 35, dy + 75, 82, 112, hud->gold_idx);
            tx = dx + 130;
        }

        if (sel)
            snprintf(buf, sizeof(buf), "ANCIENT SITE (%d, %d)", rx, ry);
        else
            snprintf(buf, sizeof(buf), "ANCIENT SITE");
        hud_draw_text_outlined(fb, tx, dy + 90, buf, hud->gold_idx, hud->dark_idx);
        snprintf(buf, sizeof(buf), "PARTY STRENGTH: %d", units);
        hud_draw_text_outlined(fb, tx, dy + 112, buf, hud->white_idx, hud->dark_idx);
        hud_draw_text_outlined(fb, tx, dy + 138, "ENTER THE RUINS?",
                               hud->ink, hud->dark_idx);

        hud_draw_scroll_button(hud, fb, dx + 34,  dy + 206, "SEARCH",
                               hud->dialog.selected_button == 0, 1);
        hud_draw_scroll_button(hud, fb, dx + 185, dy + 206, "CANCEL",
                               hud->dialog.selected_button == 1, 1);
    } else if (hud->dialog.kind == REALMRUN_HUD_MODAL_CITY_CAPTURE) {
        /* 2x2 occupy / pillage / sack / raze choice on conquest (S-M4-02). */
        static const char *const k_cap_hints[4] = {
            "Keep city & production intact",
            "Halve city income, keep city",
            "Loot gold & halve city income",
            "Destroy forever + diplo ire"
        };
        const char *title = "CITY CAPTURED";
        hud_draw_text_outlined(fb, dx + (dw - (int)strlen(title) * 6) / 2, dy + 22,
                               title, hud->gold_idx, hud->dark_idx);

        const realmrun_city *cc = fs && fs->opened
            ? realmrun_city_at_const(&fs->session.game.cities,
                                     hud->dialog.city_index) : NULL;
        if (cc && cc->name[0])
            snprintf(buf, sizeof(buf), "%s FALLS!", cc->name);
        else
            snprintf(buf, sizeof(buf), "THE CITY FALLS!");
        hud_draw_text_outlined(fb, dx + 38, dy + 82, buf, hud->gold_idx,
                               hud->dark_idx);
        hud_draw_text_outlined(fb, dx + 38, dy + 108, "CHOOSE ITS FATE:",
                               hud->ink, hud->dark_idx);
        hud_draw_text_outlined(fb, dx + 38, dy + 134,
                               k_cap_hints[hud->dialog.selected_button & 3],
                               hud->white_idx, hud->dark_idx);

        hud_draw_scroll_button(hud, fb, dx + 34,  dy + 170, "OCCUPY",
                               hud->dialog.selected_button == 0, 1);
        hud_draw_scroll_button(hud, fb, dx + 185, dy + 170, "PILLAGE",
                               hud->dialog.selected_button == 1, 1);
        hud_draw_scroll_button(hud, fb, dx + 34,  dy + 210, "SACK",
                               hud->dialog.selected_button == 2, 1);
        hud_draw_scroll_button(hud, fb, dx + 185, dy + 210, "RAZE",
                               hud->dialog.selected_button == 3, 1);
    } else if (hud->dialog.kind == REALMRUN_HUD_MODAL_CITY_OPS) {
        /* P1-CITY-OPS: production / upgrade / slot-buy / vector screen. */
        const char *title = "CITY OPERATIONS";
        hud_draw_text_outlined(fb, dx + (dw - (int)strlen(title) * 6) / 2, dy + 22,
                               title, hud->gold_idx, hud->dark_idx);

        const realmrun_game *gg = fs && fs->opened ? &fs->session.game : NULL;
        const realmrun_city *cc = gg
            ? realmrun_city_at_const(&gg->cities, hud->dialog.city_index) : NULL;
        int footer_y = dy + 198;
        if (cc) {
            char row[96];
            snprintf(buf, sizeof(buf), "%s  L%d  INCOME %d", cc->name,
                     (int)cc->level, (int)cc->income);
            hud_draw_text_outlined(fb, dx + 48, dy + 56, buf, hud->gold_idx,
                                   hud->dark_idx);
            int row_step = cc->prod_count >= 4 ? 12 : 13;
            for (int s = 0; s < cc->prod_count; s++) {
                const char *name = cc->prod[s];
                if (gg && gg->arms && gg->arm_count > 0) {
                    for (size_t k = 0; k < (size_t)gg->arm_count; k++) {
                        const char *arm_name = gg->arms[k].name;
                        const char *candidates[] = {gg->arms[k].id, arm_name};
                        int match = 0;
                        for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); i++) {
                            const char *candidate = candidates[i];
                            if (!candidate || !*candidate)
                                continue;
                            const char *prod = cc->prod[s];
                            for (;;) {
                                unsigned char a = (unsigned char)*candidate++;
                                unsigned char b = (unsigned char)*prod++;
                                if (a >= 'A' && a <= 'Z') a += 'a' - 'A';
                                if (b >= 'A' && b <= 'Z') b += 'a' - 'A';
                                if (a != b)
                                    break;
                                if (a == '\0') {
                                    match = 1;
                                    break;
                                }
                            }
                            if (match)
                                break;
                        }
                        if (match) {
                            if (arm_name && *arm_name)
                                name = arm_name;
                            break;
                        }
                    }
                }
                snprintf(row, sizeof(row), "%c PRODUCE %s%s",
                         hud->dialog.selected_slot == s ? '>' : ' ', name,
                         cc->selected == s ? " (BUILDING)" : "");
                hud_draw_text_outlined(fb, dx + 48, dy + 74 + s * row_step, row,
                                       hud->dialog.selected_slot == s
                                           ? hud->white_idx : hud->ink,
                                       hud->dark_idx);
            }
            int ry = dy + 74 + cc->prod_count * row_step;
            snprintf(row, sizeof(row), "%c UPGRADE CITY",
                     hud->dialog.selected_slot == cc->prod_count ? '>' : ' ');
            hud_draw_text_outlined(fb, dx + 48, ry, row,
                                   hud->dialog.selected_slot == cc->prod_count
                                       ? hud->white_idx : hud->ink,
                                   hud->dark_idx);
            snprintf(row, sizeof(row), "%c BUY PROD SLOT",
                     hud->dialog.selected_slot == cc->prod_count + 1 ? '>' : ' ');
            hud_draw_text_outlined(fb, dx + 48, ry + row_step, row,
                                   hud->dialog.selected_slot == cc->prod_count + 1
                                       ? hud->white_idx : hud->ink,
                                   hud->dark_idx);
            if (cc->vector_to >= 0 && cc->vector_to < gg->cities.count) {
                snprintf(row, sizeof(row), "%c VECTOR -> %s",
                         hud->dialog.selected_slot == cc->prod_count + 2 ? '>' : ' ',
                         gg->cities.cities[cc->vector_to].name);
            } else {
                snprintf(row, sizeof(row), "%c VECTOR: OFF",
                         hud->dialog.selected_slot == cc->prod_count + 2 ? '>' : ' ');
            }
            hud_draw_text_outlined(fb, dx + 48, ry + 2 * row_step, row,
                                   hud->dialog.selected_slot == cc->prod_count + 2
                                       ? hud->white_idx : hud->ink,
                                   hud->dark_idx);
            snprintf(row, sizeof(row), "%c WALLS +100 (100G)",
                     hud->dialog.selected_slot == cc->prod_count + 3 ? '>' : ' ');
            hud_draw_text_outlined(fb, dx + 48, ry + 3 * row_step, row,
                                   hud->dialog.selected_slot == cc->prod_count + 3
                                       ? hud->white_idx : hud->ink,
                                   hud->dark_idx);
            snprintf(row, sizeof(row), "%c RAZE CITY",
                     hud->dialog.selected_slot == cc->prod_count + 4 ? '>' : ' ');
            hud_draw_text_outlined(fb, dx + 48, ry + 4 * row_step, row,
                                   hud->dialog.selected_slot == cc->prod_count + 4
                                       ? hud->white_idx : hud->ink,
                                   hud->dark_idx);
            if (cc && ry + 5 * row_step > footer_y) footer_y = ry + 5 * row_step;
            if (!hud->dialog.item_name[0])
                hud_draw_text_outlined(fb, dx + 48, footer_y, "ENTER: DO   ESC: CLOSE",
                                       hud->ink, hud->dark_idx);
        }
        if (hud->dialog.item_name[0])
            hud_draw_text_outlined(fb, dx + 48, footer_y, hud->dialog.item_name,
                                   hud->gold_idx, hud->dark_idx);
        hud_draw_scroll_button(hud, fb, dx + 185, dy + 216, "CLOSE", 0, 1);
    } else if (hud->dialog.kind == REALMRUN_HUD_MODAL_RUIN_RESULT) {
        int rk = hud->dialog.ruin_kind;
        const char *title = (rk == REALMRUN_RUIN_DEATH) ? "GUARDIAN AMBUSH!"
                                                        : "RUIN EXPLORED";
        hud_draw_text_outlined(fb, dx + (dw - (int)strlen(title) * 6) / 2, dy + 22,
                               title, hud->gold_idx, hud->dark_idx);

        int tx = dx + 48;
        if (rk == REALMRUN_RUIN_ITEM || rk == REALMRUN_RUIN_GOLD ||
            rk == REALMRUN_RUIN_MANA || rk == REALMRUN_RUIN_DEATH) {
            uint8_t icon = hud->dialog.item_icon;
            if (rk == REALMRUN_RUIN_GOLD)  icon = 8u;
            if (rk == REALMRUN_RUIN_MANA)  icon = 19u;
            if (rk == REALMRUN_RUIN_DEATH) icon = 24u;
            hud_fb_fill(fb, dx + 38, dy + 88, 52, 52, hud->dark_idx);
            hud_fb_frame(fb, dx + 37, dy + 87, 54, 54, hud->gold_idx);
            hud_fb_frame(fb, dx + 38, dy + 88, 52, 52, hud->gold_idx);
            hud_blit_item_icon(hud, fb, dx + 48, dy + 98, icon);
            tx = dx + 108;
        } else if (hud->sage_art && hud->sage_art->pixels &&
                   hud->sage_art->width >= 80 && hud->sage_art->height >= 110) {
            hud_fb_blit_sub(fb, dx + 34, dy + 74, hud->sage_art,
                            0, 0, 80, 110, hud->sage_lut, NULL);
            hud_fb_frame(fb, dx + 33, dy + 73, 82, 112, hud->gold_idx);
            tx = dx + 128;
        }

        if (rk == REALMRUN_RUIN_GOLD) {
            hud_draw_text_outlined(fb, tx, dy + 88, "TREASURE FOUND!",
                                   hud->gold_idx, hud->dark_idx);
            snprintf(buf, sizeof(buf), "+%ld GOLD COINS", hud->dialog.ruin_amount);
            hud_draw_text_outlined(fb, tx, dy + 110, buf, hud->white_idx, hud->dark_idx);
            hud_draw_text_outlined(fb, tx, dy + 132, "ADDED TO TREASURY.",
                                   hud->ink, hud->dark_idx);
        } else if (rk == REALMRUN_RUIN_MANA) {
            hud_draw_text_outlined(fb, tx, dy + 88, "MANA CRYSTALS!",
                                   hud->gold_idx, hud->dark_idx);
            snprintf(buf, sizeof(buf), "+%ld MANA", hud->dialog.ruin_amount);
            hud_draw_text_outlined(fb, tx, dy + 110, buf, hud->white_idx, hud->dark_idx);
            hud_draw_text_outlined(fb, tx, dy + 132, "CHANNELED TO RESERVES.",
                                   hud->ink, hud->dark_idx);
        } else if (rk == REALMRUN_RUIN_ALLY) {
            hud_draw_text_outlined(fb, tx, dy + 88, "ANCIENT ALLIES!",
                                   hud->gold_idx, hud->dark_idx);
            snprintf(buf, sizeof(buf), "%ld WARRIORS JOIN", hud->dialog.ruin_amount);
            hud_draw_text_outlined(fb, tx, dy + 110, buf, hud->white_idx, hud->dark_idx);
            hud_draw_text_outlined(fb, tx, dy + 132, "YOUR BANNER!",
                                   hud->ink, hud->dark_idx);
        } else if (rk == REALMRUN_RUIN_ITEM) {
            hud_draw_text_outlined(fb, tx, dy + 82, "ARTIFACT DISCOVERED!",
                                   hud->gold_idx, hud->dark_idx);
            snprintf(buf, sizeof(buf), "%.26s",
                     hud->dialog.item_name[0] ? hud->dialog.item_name : "ANCIENT RELIC");
            hud_draw_text_outlined(fb, tx, dy + 102, buf, hud->gold_idx, hud->dark_idx);
            snprintf(buf, sizeof(buf), "+%d COMBAT (%u GOLD)",
                     hud->dialog.item_bonus, (unsigned)hud->dialog.item_value);
            hud_draw_text_outlined(fb, tx, dy + 120, buf, hud->white_idx, hud->dark_idx);
            hud_draw_text_outlined(fb, tx, dy + 140,
                                   hud->dialog.item_dropped ? "SATCHEL FULL - DROPPED"
                                                            : "EQUIPPED BY HERO!",
                                   hud->ink, hud->dark_idx);
        } else if (rk == REALMRUN_RUIN_DEATH) {
            hud_draw_text_outlined(fb, tx, dy + 88, "GUARDIANS ATTACK!",
                                   hud->gold_idx, hud->dark_idx);
            hud_draw_text_outlined(fb, tx, dy + 110, "YOUR PARTY PERISHED",
                                   hud->white_idx, hud->dark_idx);
            hud_draw_text_outlined(fb, tx, dy + 132, "IN THE DARKNESS...",
                                   hud->ink, hud->dark_idx);
        } else if (hud->dialog.ruin_amount > 0) {
            hud_draw_text_outlined(fb, tx, dy + 88, "ANCIENT LORE!",
                                   hud->gold_idx, hud->dark_idx);
            snprintf(buf, sizeof(buf), "+%ld HERO XP", hud->dialog.ruin_amount);
            hud_draw_text_outlined(fb, tx, dy + 110, buf,
                                   hud->white_idx, hud->dark_idx);
            hud_draw_text_outlined(fb, tx, dy + 130, "EXPERIENCE GAINED.",
                                   hud->ink, hud->dark_idx);
        } else if (hud->dialog.ruin_amount < 0) {
            hud_draw_text_outlined(fb, tx, dy + 88, "ANCIENT LORE!",
                                   hud->gold_idx, hud->dark_idx);
            snprintf(buf, sizeof(buf), "+%ld HERO LEVEL", -hud->dialog.ruin_amount);
            hud_draw_text_outlined(fb, tx, dy + 110, buf,
                                   hud->white_idx, hud->dark_idx);
            hud_draw_text_outlined(fb, tx, dy + 130, "LEVEL GAINED.",
                                   hud->ink, hud->dark_idx);
        } else {
            hud_draw_text_outlined(fb, tx, dy + 88, "THE SAGE SPEAKS:",
                                   hud->gold_idx, hud->dark_idx);
            hud_draw_text_outlined(fb, tx, dy + 110, "DISTANT LANDS ARE",
                                   hud->white_idx, hud->dark_idx);
            hud_draw_text_outlined(fb, tx, dy + 130, "REVEALED TO YOU.",
                                   hud->ink, hud->dark_idx);
        }

        hud_draw_scroll_button(hud, fb, dx + (dw - 138) / 2, dy + 206,
                               "CONTINUE", 1, 1);
    } else if (hud->dialog.kind == REALMRUN_HUD_MODAL_SPELLBOOK) {
        int side = (fs && fs->opened) ? fs->session.game.current : 0;
        const realmrun_hero *sh = (fs && fs->opened)
            ? realmrun_frontend_active_hero_const(fs, side, NULL, NULL)
            : NULL;
        int spell_count = (int)realmrun_hero_spell_count(sh);
        int32_t mana_pool = (fs && fs->opened && side >= 1 && side < REALMRUN_GAME_MAX_SIDES)
                                ? fs->session.game.sides[side].mana
                                : 0;
        const char *title = "HERO SPELLBOOK";
        hud_draw_text_outlined(fb, dx + (dw - (int)strlen(title) * 6) / 2, dy + 22,
                               title, hud->gold_idx, hud->dark_idx);

        snprintf(buf, sizeof(buf), "CASTER: %.18s   MANA: %d",
                 (sh && sh->name[0]) ? sh->name : "HERO", (int)mana_pool);
        for (char *p = buf; *p; p++)
            if (*p >= 'a' && *p <= 'z') *p = (char)(*p - 32);
        hud_draw_text_outlined(fb, dx + 34, dy + 56, buf, hud->gold_idx, hud->dark_idx);

        if (spell_count == 0) {
            hud_draw_text_outlined(fb, dx + 42, dy + 104,
                                   "NO SPELLS LEARNED YET.",
                                   hud->white_idx, hud->dark_idx);
            hud_draw_text_outlined(fb, dx + 42, dy + 124,
                                   "LEARN SPELLS WITH AP IN [L] SKILLS!",
                                   hud->ink, hud->dark_idx);
        } else {
            for (int si = 0; si < spell_count; si++) {
                const char *sstem = realmrun_hero_spell_at(sh, (size_t)si);
                const char *spname = (sstem && sstem[0]) ? sstem : "ARCANE SPELL";
                int mcost = 4;
                if (sstem && fs && fs->gamedata) {
                    for (size_t sk = 0; sk < fs->gamedata->spl_count; sk++) {
                        if (realmrun_spell_stem_equals(fs->gamedata->spl_stems[sk], sstem) ||
                            realmrun_spell_stem_equals(fs->gamedata->spls[sk].name, sstem)) {
                            const realmrun_spl *sr = &fs->gamedata->spls[sk];
                            if (sr->name[0]) spname = sr->name;
                            if (sr->mana_cost > 0) mcost = (int)sr->mana_cost;
                            break;
                        }
                    }
                }
                int ry = dy + 76 + si * 11;
                if (si == hud->dialog.selected_slot) {
                    hud_fb_fill(fb, dx + 32, ry, dw - 64, 11, hud->dark_idx);
                    hud_fb_frame(fb, dx + 32, ry, dw - 64, 11, hud->gold_idx);
                }
                snprintf(buf, sizeof(buf), "%.24s (%d MANA)", spname, mcost);
                for (char *p = buf; *p; p++)
                    if (*p >= 'a' && *p <= 'z') *p = (char)(*p - 32);
                hud_draw_text_outlined(fb, dx + 40, ry + 2, buf,
                                       mana_pool >= mcost ? hud->white_idx : hud->grey_idx,
                                       hud->dark_idx);
            }
        }
        if (hud->dialog.item_name[0]) {
            hud_draw_text_outlined(fb, dx + 36, dy + 188, hud->dialog.item_name,
                                   hud->green_idx, hud->dark_idx);
        }
        if (spell_count > 0)
            hud_draw_scroll_button(hud, fb, dx + 34, dy + 206, "CAST",
                                   hud->dialog.selected_button == 0, 1);
        hud_draw_scroll_button(hud, fb, dx + 185, dy + 206, "CLOSE",
                               hud->dialog.selected_button == 1, 1);
    } else if (hud->dialog.kind == REALMRUN_HUD_MODAL_QUEST ||
               hud->dialog.kind == REALMRUN_HUD_MODAL_QUEST_DONE) {
        int side = hud->dialog.target_side;
        if (side < 1 || side >= REALMRUN_GAME_MAX_SIDES)
            side = (fs && fs->opened) ? fs->session.game.current : 1;
        int is_done = (hud->dialog.kind == REALMRUN_HUD_MODAL_QUEST_DONE);
        int qslot = (!is_done && fs) ? realmrun_frontend_active_quest_slot(fs, side) : -1;
        int panel = 0;
        if (qslot >= 0 && fs)
            panel = fs->quest_target_kind[side][qslot] % 3;

        const char *title = is_done ? "QUEST COMPLETED!" : "HERO QUEST";
        hud_draw_text_outlined(fb, dx + (dw - (int)strlen(title) * 6) / 2, dy + 22,
                               title, hud->gold_idx, hud->dark_idx);

        int tx = dx + 36;
        if (hud->quest_art && hud->quest_art->pixels &&
            hud->quest_art->width >= 384 && hud->quest_art->height >= 160) {
            hud_fb_blit_sub(fb, dx + 26, dy + 68, hud->quest_art,
                            panel * 128 + 12, 20, 104, 118, hud->quest_lut, NULL);
            hud_fb_frame(fb, dx + 25, dy + 67, 106, 120, hud->gold_idx);
            tx = dx + 142;
        }

        if (is_done && fs) {
            hud_draw_text_outlined(fb, tx, dy + 78, "VICTORY IN QUEST:",
                                   hud->gold_idx, hud->dark_idx);
            snprintf(buf, sizeof(buf), "%.28s", fs->pending_quest_title);
            hud_draw_text_outlined(fb, tx, dy + 98, buf, hud->white_idx, hud->dark_idx);
            if (fs->pending_quest_reward_type == REALMRUN_QUEST_TYPE_GOLD)
                snprintf(buf, sizeof(buf), "REWARD: +%ld GOLD", fs->pending_quest_reward_amt);
            else if (fs->pending_quest_reward_type == REALMRUN_QUEST_TYPE_HUNT)
                snprintf(buf, sizeof(buf), "REWARD: +%ld GOLD & ARTIFACT",
                         fs->pending_quest_reward_amt);
            else
                snprintf(buf, sizeof(buf), "REWARD: HEROIC RENOWN");
            hud_draw_text_outlined(fb, tx, dy + 122, buf, hud->green_idx, hud->dark_idx);
            snprintf(buf, sizeof(buf), "HERO GAINED +%ld XP!", fs->pending_quest_xp);
            hud_draw_text_outlined(fb, tx, dy + 144, buf, hud->gold_idx, hud->dark_idx);
            hud_draw_scroll_button(hud, fb, dx + (dw - 138) / 2, dy + 206,
                                   "CONTINUE", 1, 1);
        } else if (qslot < 0) {
            static const char *const k_qdiff[3] = {
                "< EASY QUEST >", "< AVERAGE QUEST >", "< HARD QUEST >"
            };
            int ds = hud->dialog.selected_slot % 3;
            if (ds < 0) ds = 0;
            hud_draw_text_outlined(fb, tx, dy + 80, "SEEK A HOLY QUEST:",
                                   hud->gold_idx, hud->dark_idx);
            hud_draw_text_outlined(fb, tx, dy + 104, k_qdiff[ds],
                                   hud->green_idx, hud->dark_idx);
            hud_draw_text_outlined(fb, tx, dy + 128, "LEFT/RIGHT: DIFFICULTY",
                                   hud->white_idx, hud->dark_idx);
            hud_draw_text_outlined(fb, tx, dy + 148, "REWARDS: GOLD, ITEMS & XP",
                                   hud->ink, hud->dark_idx);
            hud_draw_scroll_button(hud, fb, dx + 34,  dy + 206, "ACCEPT",
                                   hud->dialog.selected_button == 0, 1);
            hud_draw_scroll_button(hud, fb, dx + 185, dy + 206, "CLOSE",
                                   hud->dialog.selected_button == 1, 1);
        } else {
            uint8_t qk = fs->quest_target_kind[side][qslot];
            const char *kstr = (qk == 1) ? "CAPTURE CITY:"
                             : (qk == 2) ? "EXPLORE RUIN:"
                                         : "SLAY ENEMIES:";
            hud_draw_text_outlined(fb, tx, dy + 74, kstr, hud->gold_idx, hud->dark_idx);
            snprintf(buf, sizeof(buf), "%.22s", fs->quest_target_name[side][qslot]);
            hud_draw_text_outlined(fb, tx, dy + 94, buf, hud->white_idx, hud->dark_idx);
            if (qk == 0) {
                const realmrun_quest *q =
                    realmrun_quest_at_const(&fs->session.game.quests[side], qslot);
                snprintf(buf, sizeof(buf), "BATTLES WON: %u / %u",
                         (unsigned)(q ? q->progress : 0),
                         (unsigned)fs->quest_target_goal[side][qslot]);
            } else {
                snprintf(buf, sizeof(buf), "LOCATION: (%u, %u)",
                         (unsigned)fs->quest_target_x[side][qslot],
                         (unsigned)fs->quest_target_y[side][qslot]);
            }
            hud_draw_text_outlined(fb, tx, dy + 118, buf, hud->green_idx, hud->dark_idx);
            hud_draw_scroll_button(hud, fb, dx + 16,  dy + 206, "LOCATE",
                                   hud->dialog.selected_button == 0, 0);
            hud_draw_scroll_button(hud, fb, dx + 127, dy + 206, "ABANDON",
                                   hud->dialog.selected_button == 1, 0);
            hud_draw_scroll_button(hud, fb, dx + 238, dy + 206, "CLOSE",
                                   hud->dialog.selected_button == 2, 0);
        }
    }
}

static const char *hud_diplo_relation_label(realmrun_diplo_relation rel)
{
    return rel == REALMRUN_DIPLO_ALLIED ? "ALLIED" :
           rel == REALMRUN_DIPLO_WAR ? "WAR" : "PEACE";
}

static void hud_draw_btn_box(const realmrun_hud_view_model *hud, const hud_fb *fb,
                             int x, int y, int w, int h, const char *label, int focused)
{
    hud_fb_fill(fb, x, y, w, h, hud->dark_idx);
    hud_fb_frame(fb, x, y, w, h, focused ? hud->gold_idx : hud->frame);
    hud_draw_text(fb, x + (w - (int)strlen(label) * 6) / 2, y + (h - 7) / 2,
                  label, focused ? hud->gold_idx : hud->white_idx);
}

static void hud_render_diplo_modal(const realmrun_hud_view_model *hud,
                                   const realmrun_frontend_session *fs,
                                   const hud_fb *fb)
{
    hud_draw_big_dialog(hud, fb, "Diplomacy");
    if (!fs || !fs->opened)
        return;
    const realmrun_game *g = &fs->session.game;
    const realmrun_diplo_state *diplo = &fs->session.diplomacy;
    const realmrun_hud_peace_dialog *dlg = &hud->dialog;
    int side_count = hud_clamp_i(g->side_count, 1, REALMRUN_GAME_MAX_SIDES);
    if (side_count <= 1)
        return;
    int cur = hud_clamp_i(g->current, 1, side_count - 1);
    int city_counts[REALMRUN_GAME_MAX_SIDES] = {0};
    int army_counts[REALMRUN_GAME_MAX_SIDES] = {0};
    for (int c = 0; c < g->cities.count; c++) {
        if (!g->cities.cities[c].razed)
            city_counts[hud_side_idx(g->cities.cities[c].side)]++;
    }
    for (int s = 0; s < REALMRUN_STACK_POOL; s++) {
        const realmrun_stack *st = &g->stacks.stacks[s];
        if (st->used && st->count > 0)
            army_counts[hud_side_idx(st->side)] += st->count;
    }
    char sname[32];
    char line[96];
    hud_draw_text(fb, 36, 71, "EMPIRES", hud->gold_idx);
    for (int i = 0; i < dlg->eligible_count && i < 7; i++) {
        int ts = dlg->eligible_targets[i];
        if (ts < 1 || ts >= side_count)
            continue;
        int ry = 84 + i * 38;
        if (i == dlg->eligible_index) {
            hud_fb_fill(fb, 28, ry, 328, 34, hud->dark_idx);
            hud_fb_frame(fb, 28, ry, 328, 34, hud->gold_idx);
        }
        if (hud->shield_art && hud->shield_art->pixels &&
            hud->shield_art->width >= 160 && hud->shield_art->height >= 112) {
            unsigned slot = hud->side_shield_slot[ts] < 9 ?
                            hud->side_shield_slot[ts] : (unsigned)(ts - 1);
            hud_fb_blit_sub(fb, 34, ry + 10, hud->shield_art, 33 + (int)(slot % 3u) * 53, 1 + (int)(slot / 3u) * 37, 11, 14, hud->shield_lut, hud->shield_key);
        } else {
            hud_fb_fill(fb, 34, ry + 10, 11, 11, hud->side_colour[ts]);
        }
        hud_side_display_name(fs, ts, sname, sizeof(sname));
        realmrun_diplo_relation rel = realmrun_diplo_relation_of(diplo, cur, ts);
        int ire = realmrun_diplo_disposition(diplo, ts, cur);
        snprintf(line, sizeof(line), "%s  %s", sname, hud_diplo_relation_label(rel));
        hud_draw_text(fb, 52, ry + 5, line, hud->white_idx);
        int len;
        if (fs->hidden_map)
            len = snprintf(line, sizeof(line), "CITIES ?  UNITS ?  IRE %d", ire);
        else
            len = snprintf(line, sizeof(line), "CITIES %d  UNITS %d  IRE %d", city_counts[ts], army_counts[ts], ire);
        hud_draw_text(fb, 52, ry + 20, line, hud->white_idx);
        if (realmrun_diplo_peace_offer_pending(diplo, ts, cur) ||
            realmrun_diplo_offer_pending(diplo, ts, cur))
            hud_draw_text(fb, 52 + len * 6, ry + 20, " [OFFER!]", hud->gold_idx);
    }
    int sel = dlg->diplo_sel_side;
    int slot = sel > 0 ? (sel - 1) % 4 : 0;
    const realmrun_pcx *portrait = hud->advisor_art[slot];
    if (portrait && portrait->pixels) {
        int pw = portrait->width < 96u ? (int)portrait->width : 96;
        int ph = portrait->height < 96u ? (int)portrait->height : 96;
        hud_fb_blit_sub(fb, 444 + (96 - pw) / 2, 84 + (96 - ph) / 2, portrait, ((int)portrait->width - pw) / 2, ((int)portrait->height - ph) / 2, pw, ph, hud->advisor_lut[slot], hud->advisor_key[slot]);
    }
    hud_fb_frame(fb, 444, 84, 96, 96, hud->gold_idx);
    const char *peace_label = "PEACE";
    const char *ally_label = "ALLY";
    if (sel > 0 && sel < side_count && sel != cur) {
        realmrun_diplo_relation rel = realmrun_diplo_relation_of(diplo, cur, sel);
        int ire = realmrun_diplo_disposition(diplo, sel, cur);
        int band = realmrun_diplo_report_band(fs->session.codepatch, ire);
        int peace_in = realmrun_diplo_peace_offer_pending(diplo, sel, cur);
        int ally_in = realmrun_diplo_offer_pending(diplo, sel, cur);
        int peace_out = realmrun_diplo_peace_offer_pending(diplo, cur, sel);
        int ally_out = realmrun_diplo_offer_pending(diplo, cur, sel);
        if (peace_in)
            peace_label = "ACCEPT PEACE";
        if (rel == REALMRUN_DIPLO_ALLIED)
            ally_label = "BREAK ALLY";
        else if (rel == REALMRUN_DIPLO_PEACE && ally_in)
            ally_label = "ACCEPT ALLY";
        hud_side_display_name(fs, sel, sname, sizeof(sname));
        hud_draw_text(fb, 378, 190, sname, hud->gold_idx);
        hud_draw_text(fb, 378, 205, hud_diplo_relation_label(rel), hud->white_idx);
        snprintf(line, sizeof(line), "IRE %d  %s", ire, realmrun_diplo_report_band_label(band));
        hud_draw_text(fb, 378, 220, line, hud->white_idx);
        if (peace_in || ally_in)
            hud_draw_text(fb, 378, 235, peace_in && ally_in ? "INCOMING PEACE + ALLIANCE" : peace_in ? "INCOMING PEACE OFFER" : "INCOMING ALLIANCE OFFER", hud->gold_idx);
        if (peace_out || ally_out)
            hud_draw_text(fb, 378, 250, peace_out && ally_out ? "OUTGOING PEACE + ALLIANCE" : peace_out ? "OUTGOING PEACE OFFER" : "OUTGOING ALLIANCE OFFER", hud->white_idx);
        if (fs->hidden_map)
            snprintf(line, sizeof(line), "Treasury: ?");
        else
            snprintf(line, sizeof(line), "Treasury: %ld g", (long)g->sides[sel].treasury);
        hud_draw_text(fb, 378, 265, line, hud->white_idx);
    }
    if (hud->no_bribe_notice)
        hud_draw_text(fb, 378, 278, hud->no_bribe_notice == 2 ? "NEED 200G FOR BRIBE" : "BRIBE REJECTED", hud->gold_idx);
    static const int button_pos[5][2] = {
        {378, 292}, {496, 292}, {378, 328}, {496, 328}, {437, 396}
    };
    const char *const labels[5] = {"WAR", peace_label, ally_label, "BRIBE 200G", "CLOSE"};
    for (int btn = 0; btn < 5; btn++) {
        hud_draw_btn_box(hud, fb, button_pos[btn][0], button_pos[btn][1], 112, 28, labels[btn], dlg->selected_button == btn);
    }
}

static inline void hud_render_city_ops_slots(const realmrun_hud_view_model *hud, const realmrun_game *g, const realmrun_city *c, const hud_fb *fb)
{
    for (int i = 0; i < REALMRUN_CITY_PROD_SLOTS; i++) {
        int rx = 28, ry = 88 + i * 72, rw = 340, rh = 64;
        hud_fb_fill(fb, rx, ry, rw, rh, hud->dark_idx);
        hud_fb_frame(fb, rx, ry, rw, rh, hud->dialog.selected_slot == i ? hud->gold_idx : hud->frame);
        if (i >= c->prod_count) {
            hud_draw_text(fb, rx + 16, ry + 26, "(Empty slot)", hud->grey_idx);
            continue;
        }
        if (c->selected == i)
            hud_draw_text(fb, rx + 278, ry + 8, "PRODUCING", hud->green_idx);
        uint8_t tlut[256];
        const realmrun_pcx *uart = NULL;
        const uint8_t *ulut = NULL, *ukey = NULL;
        int kind = hud_city_slot_arm_kind(g, c, i);
        if (kind >= 0)
            hud_resolve_unit_sprite(hud, (uint8_t)kind, c->side, tlut, &uart, &ulut, &ukey);
        if (kind >= 0 && uart && uart->pixels) {
            if (uart->width >= 49u && uart->height >= 209u) {
                hud_fb_blit_sub(fb, rx + 8, ry + 8, uart, 1, 161, 47, 47, ulut, ukey);
            } else if (uart->width >= 177u && uart->height >= 196u) {
                hud_fb_blit_sub(fb, rx + 8, ry + 8, uart, 129, 1, 47, 47, ulut, ukey);
            } else {
                int sw = uart->width < 48u ? (int)uart->width : 48;
                int sh = uart->height < 48u ? (int)uart->height : 48;
                hud_fb_blit_sub(fb, rx + 8, ry + 8, uart, 0, 0, sw, sh, ulut, ukey);
            }
        }
        realmrun_unit_spec spec;
        char buf[80];
        realmrun_game_unit_spec(g, c->prod[i], i, &spec);
        hud_draw_text(fb, rx + 64, ry + 10, c->prod[i], hud->white_idx);
        if (c->selected == i)
            snprintf(buf, sizeof(buf), "MV:%u  TURNS:%u (%d LEFT)", (unsigned)spec.move_max, (unsigned)spec.build_turns, (int)c->turns_left);
        else
            snprintf(buf, sizeof(buf), "MV:%u  TURNS:%u", (unsigned)spec.move_max, (unsigned)spec.build_turns);
        hud_draw_text(fb, rx + 64, ry + 28, buf, hud->white_idx);
        snprintf(buf, sizeof(buf), "COST:%ug", (unsigned)spec.gold_cost);
        hud_draw_text(fb, rx + 64, ry + 44, buf, hud->white_idx);
    }
}

static inline void hud_render_city_ops_list(const realmrun_hud_view_model *hud, const realmrun_game *g,
                                           const realmrun_city *c, int ci, const hud_fb *fb)
{
    int is_buy = (hud->dialog.city_ops_mode == 1);
    const char *buy_tags[128];
    int total = is_buy ? hud_city_collect_buy_tags(g, c, buy_tags, 128) : hud_city_vector_dest_count(g, ci);
    int start = (hud->dialog.city_ops_scroll / 8) * 8;
    if (start < 0 || start >= total) start = 0;
    if (total == 0)
        hud_draw_text(fb, 46, 108, "NO ELIGIBLE UNITS TO PURCHASE", hud->gold_idx);
    for (int r = 0; r < 8 && start + r < total; r++) {
        int idx = start + r, ry = 88 + r * 36;
        char buf[128];
        hud_fb_fill(fb, 36, ry, 568, 32, hud->dark_idx);
        hud_fb_frame(fb, 36, ry, 568, 32, hud->dialog.selected_slot == idx ? hud->gold_idx : hud->frame);
        if (is_buy) {
            const char *tag = buy_tags[idx];
            realmrun_unit_spec spec;
            realmrun_game_unit_spec(g, tag, 0, &spec);
            snprintf(buf, sizeof(buf), "%s  MV:%u  T:%u  %ug", tag,
                     (unsigned)spec.move_max, (unsigned)spec.build_turns, (unsigned)spec.gold_cost);
        } else {
            int d = hud_city_vector_dest_at(g, ci, idx);
            if (d < 0) {
                hud_draw_text(fb, 46, ry + 12, "NONE (STOP VECTOR)", hud->white_idx);
                continue;
            }
            const realmrun_city *dest = &g->cities.cities[d];
            snprintf(buf, sizeof(buf), "%s (L%u DEF %u%%)%s", dest->name,
                     (unsigned)dest->level, (unsigned)dest->defence, d == c->vector_to ? " [CURRENT]" : "");
        }
        hud_draw_text(fb, 46, ry + 12, buf, hud->white_idx);
    }
    static const int button_pos[3][2] = {{36, 90}, {136, 90}, {494, 110}};
    static const char *const labels[3] = {"[<] PREV", "[>] NEXT", "[ESC] BACK"};
    for (int i = total <= 8 ? 2 : 0; i < 3; i++) {
        hud_draw_btn_box(hud, fb, button_pos[i][0], 404, button_pos[i][1], 28, labels[i], 0);
    }
}

static void hud_render_city_ops_big(const realmrun_hud_view_model *hud, const realmrun_frontend_session *fs, const hud_fb *fb)
{ int ci = hud->dialog.city_index; const realmrun_game *g = (fs && fs->opened) ? &fs->session.game : NULL; const realmrun_city *c = g ? realmrun_city_at_const(&g->cities, ci) : NULL; hud_draw_big_dialog(hud, fb, (c && c->name[0]) ? c->name : "City");
    if (hud->dialog.item_name[0]) hud_draw_text(fb, 36, 442, hud->dialog.item_name, hud->gold_idx);
    if (!g || !c) return;
    int transit = 0;
    for (int q = 0; q < REALMRUN_VECTOR_QUEUE_MAX; q++) { if (!c->razed && g->vector_queue[q].active &&
            (g->vector_queue[q].src_city == ci || g->vector_queue[q].dst_city == ci)) transit++;
    } int cur = hud_clamp_i(g->current, 1, REALMRUN_GAME_MAX_SIDES - 1); char hdr[112]; const char *vname = (c->vector_to >= 0 && c->vector_to < g->cities.count) ? g->cities.cities[c->vector_to].name : NULL;
    if (vname)
        snprintf(hdr, sizeof(hdr), "L%u | DEF %u%% | INC %ug | GOLD %ld | TR %d -> %.16s", (unsigned)c->level, (unsigned)c->defence, (unsigned)c->income, (long)g->sides[cur].treasury, transit, vname);
    else
        snprintf(hdr, sizeof(hdr), "L%u | DEF %u%% | INC %ug | GOLD %ld | TRANSIT %d", (unsigned)c->level, (unsigned)c->defence, (unsigned)c->income, (long)g->sides[cur].treasury, transit);
    hud_draw_text(fb, 36, 73, hdr, hud->gold_idx);
    if (hud->dialog.city_ops_mode == 1 || hud->dialog.city_ops_mode == 2) { hud_render_city_ops_list(hud, g, c, ci, fb);
        return;
    } if (hud->dialog.city_ops_mode == 3 || c->razed) { int raze_cfm = (hud->dialog.city_ops_mode == 3); int bx = raze_cfm ? 180 : 190, by = raze_cfm ? 86 : 96; int bw = raze_cfm ? 280 : 260, bh = raze_cfm ? 180 : 140;
        if (hud->raze_art && hud->raze_art->pixels) { int pw = (int)hud->raze_art->width < bw ? (int)hud->raze_art->width : bw; int ph = (int)hud->raze_art->height < bh ? (int)hud->raze_art->height : bh; hud_fb_blit_sub(fb, bx + (bw - pw) / 2, by + (bh - ph) / 2, hud->raze_art, 0, 0, pw, ph, hud->raze_lut, hud->raze_key);
        } hud_fb_frame(fb, bx, by, bw, bh, hud->gold_idx); hud_draw_text(fb, 190, raze_cfm ? 282 : 256, raze_cfm ? "Raze city to ruins? (Rebuild: 200G)" : "RAZED RUINS - REBUILD FOR 200G?", hud->white_idx); hud_draw_btn_box(hud, fb, raze_cfm ? 180 : 170, raze_cfm ? 340 : 320, raze_cfm ? 130 : 140, 32, raze_cfm ? "RAZE CITY" : "REBUILD (200G)", hud->dialog.selected_button == 0); hud_draw_btn_box(hud, fb, 330, raze_cfm ? 340 : 320, raze_cfm ? 130 : 140, 32, raze_cfm ? "CANCEL" : "CLOSE", hud->dialog.selected_button == 1);
        return;
    } hud_render_city_ops_slots(hud, g, c, fb); static const int btn_y[6] = {96, 138, 180, 222, 264, 396}; static const char *const btn_lbl[6] = { "UPGRADE LEVEL", "WALLS +100 (100G)", "BUY UNIT SLOT", "VECTOR TO...", "RAZE CITY", "CLOSE" };
    for (int i = 0; i < 6; i++) { hud_draw_btn_box(hud, fb, 388, btn_y[i], 210, 34, btn_lbl[i], hud->dialog.selected_slot < 0 && hud->dialog.selected_button == i);
    }
}

static void hud_draw_std_dialog(const realmrun_hud_view_model *hud, const hud_fb *fb,
                                const realmrun_pcx *art, const uint8_t *lut, const uint8_t *key,
                                int dx, int dy, int dw, int dh, const char *title)
{
    int use = art && art->pixels && art->width >= (unsigned)dw && art->height >= (unsigned)dh;
    if (use) {
        hud_fb_blit_sub(fb, dx, dy, art, 0, 0, dw, dh, lut, key);
    } else {
        hud_fb_fill(fb, dx, dy, dw, dh, hud->dark_idx);
        hud_fb_frame(fb, dx, dy, dw, dh, hud->gold_idx);
        hud_fb_frame(fb, dx + 2, dy + 2, dw - 4, dh - 4, hud->frame);
    }
    hud_draw_text_ex(hud, fb, dx + dw / 2, dy + 19, title,
                     use ? hud->scroll_ink_idx : hud->gold_idx, -1,
                     REALMRUN_TEXT_DISPLAY_MD, REALMRUN_TEXT_ALIGN_CENTER);
}

static void hud_render_sage_modal(const realmrun_hud_view_model *hud, const hud_fb *fb)
{ const int sx = 130, sy = 80, sw = 380, sh = 310; hud_fb_fill(fb, sx, sy, sw, sh, hud->dark_idx); hud_fb_frame(fb, sx, sy, sw, sh, hud->gold_idx); hud_fb_frame(fb, sx + 1, sy + 1, sw - 2, sh - 2, hud->frame); hud_fb_frame(fb, sx + 2, sy + 2, sw - 4, sh - 4, hud->gold_idx); hud_draw_text(fb, 284, 98, "ANCIENT SAGE", hud->gold_idx);
    if (hud->sage_art && hud->sage_art->pixels) { int pw = hud->sage_art->width < 88u ? (int)hud->sage_art->width : 88; int ph = hud->sage_art->height < 128u ? (int)hud->sage_art->height : 128; hud_fb_blit_sub(fb, 150 + (88 - pw) / 2, 134 + (128 - ph) / 2, hud->sage_art, 0, 0, pw, ph, hud->sage_lut, NULL);
    } hud_fb_frame(fb, 150, 134, 88, 128, hud->gold_idx); hud_draw_text(fb, 252, 118, "CHOOSE THE SAGE'S GIFT:", hud->white_idx); static const char *const labels[] = { "GOLD TREASURE", "MAGIC ARTIFACT", "SUMMON ALLIES", "REVEAL MAP", "ANCIENT LORE (+XP)" };
    for (int b = 0; b < 5; b++) hud_draw_btn_box(hud, fb, 252, 136 + b * 30, 232, 26, labels[b], hud->dialog.selected_button == b);
    if (hud->dialog.item_name[0]) hud_draw_text(fb, sx + (sw - (int)strlen(hud->dialog.item_name) * 6) / 2, 346, hud->dialog.item_name, hud->gold_idx);
    hud_draw_text(fb, 224, 366, "[ENTER] CHOOSE   [ESC] LEAVE", hud->grey_idx);
}

static void hud_load_move_costs(const realmrun_frontend_session *fs,
                                realmrun_move_cost_table *mct)
{
    const realmrun_game *g = &fs->session.game;
    if (g->terrain_len > 0 &&
        realmrun_move_cost_table_from_terrain(mct, g->terrain_blob, g->terrain_len))
        return;
    if (fs->scn) {
        size_t len = 0;
        const uint8_t *trn = realmrun_scenario_blob(fs->scn, REALMRUN_SCN_TERRAIN, &len);
        if (realmrun_move_cost_table_from_terrain(mct, trn, len))
            return;
    }
    realmrun_move_cost_table_neutral(mct);
}

static void hud_render_inspect_modal(const realmrun_hud_view_model *hud, const realmrun_frontend_session *fs, const hud_fb *fb)
{
    const int dx = REALMRUN_HUD_DLG_SMAL_X, dy = REALMRUN_HUD_DLG_SMAL_Y; const int dw = REALMRUN_HUD_DLG_SMAL_W, dh = REALMRUN_HUD_DLG_SMAL_H;
    const int tx = hud->dialog.inspect_x, ty = hud->dialog.inspect_y;
    const int x = dx + 34;
    char line[80];
    snprintf(line, sizeof(line), "TILE INSPECT (%u,%u)", (unsigned)tx, (unsigned)ty);
    hud_draw_std_dialog(hud, fb, hud->dlg_smal_art, hud->dlg_smal_lut, hud->dlg_smal_key, dx, dy, dw, dh, line);
    if (!fs || !fs->opened || !fs->scene.map || tx >= fs->scene.map->width || ty >= fs->scene.map->height) {
        hud_draw_text(fb, x, dy + 58, "Out of bounds", hud->white_idx);
        return;
    }
    int cur = hud_clamp_i(fs->session.game.current, 1, REALMRUN_GAME_MAX_SIDES - 1);
    const realmrun_game *g = &fs->session.game;
    if (fs->hidden_map && !realmrun_fog_explored(&g->fog, cur, tx, ty)) {
        hud_draw_text(fb, x, dy + 84, "UNEXPLORED TERRITORY", hud->white_idx);
        hud_draw_text(fb, dx + (dw - 18 * 6) / 2, dy + dh - 40, "[ESC / ENTER] CLOSE", hud->gold_idx);
        return;
    }
    int y = dy + 62;
    const int end_y = dy + dh - 56;
    char tok[24] = "PLAINS";
    realmrun_game_terrain_token_at(g, tx, ty, tok, sizeof(tok));
    const char *terrain = tok[0] ? tok : "PLAINS";
    int tile_vis = !fs->hidden_map || realmrun_fog_visible(&g->fog, cur, tx, ty);
    if (!tile_vis) {
        snprintf(line, sizeof(line), "%s  (SHROUDED)", terrain);
    } else {
        const uint8_t *cell = realmrun_map_cell(fs->scene.map, tx, ty);
        const char *road = (cell && (((cell[REALMRUN_CELL_STRUCTURE] & 0x3Fu) == 1u) || cell[REALMRUN_CELL_ROAD] != 0)) ? " +ROAD" : "";
        realmrun_move_cost_table mct;
        hud_load_move_costs(fs, &mct);
        int use_slot0 = fs->scene.use_slot0 || (fs->sprites && fs->sprites->any_loaded);
        unsigned cost = use_slot0 ? realmrun_move_tile_cost_slot0(&mct, REALMRUN_MOVE_LAND, fs->scene.map, tx, ty) : realmrun_move_tile_cost(&mct, REALMRUN_MOVE_LAND, fs->scene.map, tx, ty);
        if (cost == REALMRUN_COST_IMPASSABLE)
            snprintf(line, sizeof(line), "%s%s  IMPASSABLE", terrain, road);
        else
            snprintf(line, sizeof(line), "%s%s  MV %u", terrain, road, cost);
    }
    hud_draw_text(fb, x, y, line, hud->white_idx); y += 16;
    char owner[32];
    for (int i = 0; i < g->cities.count; i++) {
        const realmrun_city *c = &g->cities.cities[i];
        if (tx < c->x || tx > c->x + 1 || ty < c->y || ty > c->y + 1)
            continue;
        int city_vis = tile_vis;
        if (city_vis) {
            hud_side_upper_name(fs, c->side, owner, sizeof(owner));
            snprintf(line, sizeof(line), "%.22s / %.24s", owner, c->name);
        } else {
            snprintf(line, sizeof(line), "CITY: %.26s", c->name);
        }
        hud_draw_text(fb, x, y, line, hud->white_idx); y += 16;
        if (city_vis)
            snprintf(line, sizeof(line), "L%u DEF %u%% INC %ug %s", (unsigned)c->level, (unsigned)c->defence, (unsigned)c->income, c->razed ? "RAZED" : "ACTIVE");
        else
            snprintf(line, sizeof(line), "OUT OF SIGHT (LAST KNOWN)");
        hud_draw_text(fb, x, y, line, hud->white_idx); y += 16;
        break;
    }
    int ridx = realmrun_ruin_search_index_at(fs->scn, tx, ty);
    if (ridx >= 0) {
        const realmrun_placement_table *ruins = realmrun_scenario_ruins(fs->scn);
        realmrun_placement rp;
        if (ruins && realmrun_placement_get(ruins, (uint16_t)ridx, &rp) == REALMRUN_OK) {
            int searched = realmrun_ruin_search_done(&fs->ruin_search, ridx);
            int known_searched = searched && (tile_vis || realmrun_frontend_ruin_seen_searched(fs, cur, ridx));
            snprintf(line, sizeof(line), "RUIN: %.22s (%s)", rp.name, known_searched ? "SEARCHED" : (!tile_vis ? "SHROUDED" : "UNSEARCHED"));
            hud_draw_text(fb, x, y, line, hud->white_idx); y += 16;
        }
    }
    const realmrun_placement_table *sites = realmrun_scenario_sites(fs->scn);
    int site_count = sites ? sites->count : 0;
    for (int i = 0; i < site_count; i++) {
        realmrun_placement sp;
        if (realmrun_placement_get(sites, (uint16_t)i, &sp) != REALMRUN_OK || sp.x != tx || sp.y != ty)
            continue;
        if (tile_vis)
            snprintf(line, sizeof(line), "SITE: %.24s%s", sp.name, (i < REALMRUN_FRONTEND_MAX_SITES && fs->site_razed[i]) ? " [RAZED]" : "");
        else
            snprintf(line, sizeof(line), "SITE: %.24s (SHROUDED)", sp.name);
        hud_draw_text(fb, x, y, line, hud->white_idx); y += 16;
        break;
    }
    int hidden_units=0;
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        const realmrun_stack *s = &g->stacks.stacks[i];
        if (!s->used || !s->count || s->x != tx || s->y != ty)
            continue;
        int allied = (cur >= 1 && cur < g->side_count) && realmrun_diplo_relation_of(&fs->session.diplomacy, cur, s->side) == REALMRUN_DIPLO_ALLIED;
        if (!realmrun_game_stack_visible_to(g, s, cur, allied))
            continue;
        if(y+24>end_y){hidden_units+=s->count;continue;}
        hud_side_upper_name(fs, s->side, owner, sizeof(owner));
        snprintf(line, sizeof(line), "STACK: %s", owner);
        hud_draw_text(fb, x, y, line, hud->white_idx); y += 13;
        for(int u=0;u<s->count;u++){
            if(y+12>end_y||(u+1<s->count&&y+24>end_y)){hidden_units+=s->count-u;break;}
            const realmrun_unit *un = &s->units[u];
            int hid = (int)un->kind - (int)REALMRUN_GAME_HERO_KIND_BASE;
            const char *name = NULL;
            char fallback[24];
            if (hid >= 0 && hid < REALMRUN_FRONTEND_HERO_POOL)
                name = fs->hero_pool[hid].name;
            else if (g->arms && un->kind < g->arm_count)
                name = g->arms[un->kind].name;
            if (!name || !name[0]) {
                snprintf(fallback, sizeof(fallback), "UNIT #%u", (unsigned)un->kind);
                name = fallback;
            }
            realmrun_combat_unit combat;
            realmrun_game_combat_unit_for_unit(g, un, &combat);
            snprintf(line, sizeof(line), "%.24s  STR %d  MV %u", name, combat.strength, (unsigned)un->move_points);
            hud_draw_text(fb, x, y, line, hud->white_idx); y += 11;
        }
    }
    if(hidden_units){snprintf(line,sizeof(line),"+%d MORE UNIT(S)",hidden_units);hud_draw_text(fb,x,y,line,hud->gold_idx);}
    const char *close = "[ESC / ENTER] CLOSE";
    hud_draw_text(fb, dx + (dw - (int)strlen(close) * 6) / 2, dy + dh - 40, close, hud->gold_idx);
}

static void hud_render_help_modal(const realmrun_hud_view_model *hud, const hud_fb *fb)
{
    const int dx = REALMRUN_HUD_DLG_MED_X, dy = REALMRUN_HUD_DLG_MED_Y; const int dw = REALMRUN_HUD_DLG_MED_W, dh = REALMRUN_HUD_DLG_MED_H;
    hud_draw_std_dialog(hud, fb, hud->dlg_med_art, hud->dlg_med_lut, hud->dlg_med_key, dx, dy, dw, dh, "Controls & Hotkeys (keys.w3)");
    static const char *const rows[][2] = {
        {"TAB/N Next stack", "C City Ops"},
        {"SPACE / ENTER End turn", "V Vector units"},
        {"d/INS/G Defend", "O Embark/Debark"},
        {"END Skip turn", "B Bribe"},
        {"A March saved path", "SHIFT+D Diplomacy"},
        {"BKSP Clear path", "P Offer Peace"},
        {"DEL Disband unit", "I Hero / H Trade"},
        {"HOME/0 Capital/Hero", "L Hero Skills"},
        {"SHIFT+G Split stack", "M Spellbook"},
        {"S Search ruin", "J Quest"},
        {"R Raze / Report", "Z Zoom map"},
        {"CTRL+S Quick save", "T Tile Inspect"},
        {"K Options", "? Help / K Options"},
        {"CTRL+Q Quit", "F3-F9 Reports"}
    };
    for (int i = 0; i < (int)(sizeof(rows) / sizeof(rows[0])); i++) {
        int y = dy + 62 + i * 16;
        hud_draw_text(fb, dx + 38, y, rows[i][0], hud->white_idx);
        hud_draw_text(fb, dx + 272, y, rows[i][1], hud->white_idx);
    }
    const char *close = "[ESC / ENTER / CLICK] CLOSE";
    hud_draw_text(fb, dx + (dw - (int)strlen(close) * 6) / 2, dy + dh - 72, close, hud->gold_idx);
}

static void hud_render_modal(const realmrun_hud_view_model *hud,
                             const realmrun_frontend_session *fs,
                             const hud_fb *fb)
{
    char buf[64];

    if (hud->dialog.kind == REALMRUN_HUD_MODAL_NONE)
        return;

    if (hud->dialog.kind == REALMRUN_HUD_MODAL_CITY_REPORT) {
        hud_render_city_report_modal(hud, fs, fb);
        return;
    }
    if (hud->dialog.kind == REALMRUN_HUD_MODAL_OPTIONS) {
        hud_render_options_modal(hud, fb);
        return;
    }
    if (hud->dialog.kind == REALMRUN_HUD_MODAL_DIPLO) {
        hud_render_diplo_modal(hud, fs, fb);
        return;
    }
    if (hud->dialog.kind == REALMRUN_HUD_MODAL_SAGE) {
        hud_render_sage_modal(hud, fb);
        return;
    }
    if (hud->dialog.kind == REALMRUN_HUD_MODAL_INSPECT) {
        hud_render_inspect_modal(hud, fs, fb);
        return;
    }
    if (hud->dialog.kind == REALMRUN_HUD_MODAL_HELP) {
        hud_render_help_modal(hud, fb);
        return;
    }
    if (hud->dialog.kind == REALMRUN_HUD_MODAL_CITY_OPS) {
        const realmrun_city *cc = (fs && fs->opened)
            ? realmrun_city_at_const(&fs->session.game.cities, hud->dialog.city_index)
            : NULL;
        if ((hud->dlg_big_art && hud->dlg_big_art->pixels) ||
            hud->dialog.city_ops_mode != 0 || (cc && cc->razed)) {
            hud_render_city_ops_big(hud, fs, fb);
            return;
        }
    }

    int have_small_art = hud->dlg_smal_art && hud->dlg_smal_art->pixels &&
        hud->dlg_smal_art->width >= REALMRUN_HUD_DLG_SMAL_W &&
        hud->dlg_smal_art->height >= REALMRUN_HUD_DLG_SMAL_H;
    if (have_small_art ||
        hud->dialog.kind == REALMRUN_HUD_MODAL_HERO_INFO ||
        hud->dialog.kind == REALMRUN_HUD_MODAL_CITY_OPS ||
        hud->dialog.kind == REALMRUN_HUD_MODAL_CITY_CAPTURE ||
        hud->dialog.kind == REALMRUN_HUD_MODAL_SPLIT ||
        hud->dialog.kind == REALMRUN_HUD_MODAL_SPELLBOOK ||
        (hud->dlg_abil_art && hud->dlg_abil_art->pixels &&
         hud->dialog.kind == REALMRUN_HUD_MODAL_HERO_LEVELUP) ||
        (hud->dlg_deth_art && hud->dlg_deth_art->pixels &&
         hud->dialog.kind == REALMRUN_HUD_MODAL_HERO_DEATH)) {
        hud_render_modal_frame(hud, fs, fb, have_small_art);
        return;
    }

    if (hud->dialog.kind == REALMRUN_HUD_MODAL_INCOMING_PEACE) {
        int s = hud->dialog.target_side;
        uint8_t scol = hud->side_colour[hud_side_idx(s)];
        int mx = REALMRUN_HUD_INCOMING_MODAL_X;
        int my = REALMRUN_HUD_INCOMING_MODAL_Y;
        int mw = REALMRUN_HUD_INCOMING_MODAL_W;
        int mh = REALMRUN_HUD_INCOMING_MODAL_H;

        hud_fb_fill(fb, mx, my, mw, mh, hud->bg);
        hud_fb_frame(fb, mx, my, mw, mh, scol);
        hud_fb_frame(fb, mx + 1, my + 1, mw - 2, mh - 2, scol);
        hud_fb_frame(fb, mx + 2, my + 2, mw - 4, mh - 4, hud->ink);

        hud_draw_text(fb, mx + (mw - 11 * 6) / 2, my + 18, "PEACE OFFER", hud->ink);

        hud_fb_fill(fb, mx + 40, my + 50, 12, 12, scol);
        hud_fb_frame(fb, mx + 40, my + 50, 12, 12, hud->frame);
        snprintf(buf, sizeof(buf), "SIDE %d OFFERS PEACE.", s);
        hud_draw_text(fb, mx + 58, my + 52, buf, hud->ink);

        hud_draw_button(fb, mx + 30, my + 106, 110, 24, "[ ACCEPT ]",
                        hud->dialog.selected_button == 0, hud->ink, hud->bg);
        hud_draw_button(fb, mx + 180, my + 106, 110, 24, "[ DECLINE ]",
                        hud->dialog.selected_button == 1, hud->ink, hud->bg);
    } else if (hud->dialog.kind == REALMRUN_HUD_MODAL_OFFER_PEACE) {
        int m = hud->dialog.target_side;
        uint8_t mcol = hud->side_colour[hud_side_idx(m)];
        int mx = REALMRUN_HUD_OFFER_MODAL_X;
        int my = REALMRUN_HUD_OFFER_MODAL_Y;
        int mw = REALMRUN_HUD_OFFER_MODAL_W;
        int mh = REALMRUN_HUD_OFFER_MODAL_H;

        hud_fb_fill(fb, mx, my, mw, mh, hud->bg);
        hud_fb_frame(fb, mx, my, mw, mh, mcol);
        hud_fb_frame(fb, mx + 1, my + 1, mw - 2, mh - 2, mcol);
        hud_fb_frame(fb, mx + 2, my + 2, mw - 4, mh - 4, hud->ink);

        hud_draw_text(fb, mx + (mw - 11 * 6) / 2, my + 14, "OFFER PEACE", hud->ink);

        int ire = 0;
        const realmrun_codepatch *cp = NULL;
        if (fs && fs->opened) {
            int cur = fs->session.game.current;
            ire = realmrun_diplo_disposition(&fs->session.diplomacy, m, cur);
            cp = fs->session.codepatch;
        }
        int band = realmrun_diplo_report_band(cp, ire);
        const char *label = realmrun_diplo_report_band_label(band);

        hud_fb_fill(fb, mx + 16, my + 44, 12, 12, mcol);
        hud_fb_frame(fb, mx + 16, my + 44, 12, 12, hud->frame);
        snprintf(buf, sizeof(buf), "SIDE %d (%s)", m, label);
        hud_draw_text(fb, mx + 34, my + 46, buf, hud->ink);

        hud_draw_button(fb, mx + 20, my + 92, 100, 24, "[ SEND ]",
                        hud->dialog.selected_button == 0, hud->ink, hud->bg);
        hud_draw_button(fb, mx + 160, my + 92, 100, 24, "[ CANCEL ]",
                        hud->dialog.selected_button == 1, hud->ink, hud->bg);
    } else if (hud->dialog.kind == REALMRUN_HUD_MODAL_VICTORY) {
        /* City-conquest Victory view (W3CP F-08): the lines come from the
         * victory_view model (realmrun-OWN wording, level line only when the
         * fix is enabled); only the chrome is drawn here. */
        int n = hud->dialog.target_side;
        uint8_t ncol = hud->side_colour[hud_side_idx(n)];
        int mx = REALMRUN_HUD_VICTORY_MODAL_X;
        int my = REALMRUN_HUD_VICTORY_MODAL_Y;
        int mw = REALMRUN_HUD_VICTORY_MODAL_W;
        int mh = REALMRUN_HUD_VICTORY_MODAL_H;

        hud_fb_fill(fb, mx, my, mw, mh, hud->bg);
        hud_fb_frame(fb, mx, my, mw, mh, ncol);
        hud_fb_frame(fb, mx + 1, my + 1, mw - 2, mh - 2, ncol);
        hud_fb_frame(fb, mx + 2, my + 2, mw - 4, mh - 4, hud->ink);

        hud_draw_text(fb, mx + (mw - 15 * 6) / 2, my + 14, "CITY CONQUERED",
                      hud->ink);

        int lines = realmrun_victory_view_line_count(&hud->victory);
        for (int i = 0; i < lines; i++) {
            const char *line = realmrun_victory_view_line_text(&hud->victory, i);
            char vbuf[96];
            hud_format_victory_line(fs, line, vbuf, sizeof(vbuf));
            int len = (int)strlen(vbuf);
            hud_draw_text(fb, mx + (mw - len * 6) / 2, my + 40 + i * 14, vbuf,
                          hud->ink);
        }

        hud_draw_button(fb, mx + (mw - 110) / 2, my + mh - 34, 110, 24,
                        "[ CLOSE ]", 1, hud->ink, hud->bg);
    } else if (hud->dialog.kind == REALMRUN_HUD_MODAL_OFFER_BRIBE) {
        /* Bribery dialog (W3CP audit item 5): target + amount + ire preview,
         * chrome mirroring the offer-peace modal; the actual payment runs
         * through the core action layer (diplo_bribe.c), never here. */
        int m = hud->dialog.target_side;
        uint8_t mcol = hud->side_colour[hud_side_idx(m)];
        int mx = REALMRUN_HUD_BRIBE_MODAL_X;
        int my = REALMRUN_HUD_BRIBE_MODAL_Y;
        int mw = REALMRUN_HUD_BRIBE_MODAL_W;
        int mh = REALMRUN_HUD_BRIBE_MODAL_H;
        int ladder_count = 0;
        const int32_t *amounts = realmrun_diplo_bribe_amounts(&ladder_count);
        int32_t amount = amounts[hud->dialog.amount_index];

        hud_fb_fill(fb, mx, my, mw, mh, hud->bg);
        hud_fb_frame(fb, mx, my, mw, mh, mcol);
        hud_fb_frame(fb, mx + 1, my + 1, mw - 2, mh - 2, mcol);
        hud_fb_frame(fb, mx + 2, my + 2, mw - 4, mh - 4, hud->ink);

        hud_draw_text(fb, mx + (mw - 11 * 6) / 2, my + 12, "SEND BRIBE", hud->ink);

        int ire = 0;
        int ire_after = 0;
        const realmrun_codepatch *cp = NULL;
        if (fs && fs->opened) {
            int cur = fs->session.game.current;
            ire = realmrun_diplo_disposition(&fs->session.diplomacy, m, cur);
            ire_after = ire;
            cp = fs->session.codepatch;
            /* Pure preview (diplo_bribe.c): what d(M -> current) becomes. */
            if (fs->session.game.sides[cur].treasury >= amount) {
                realmrun_diplo_bribe_preview(&fs->session.diplomacy,
                                             &fs->session.game, cp, cur, m,
                                             amount, &ire, &ire_after);
            }
        }
        int band = realmrun_diplo_report_band(cp, ire);
        const char *label = realmrun_diplo_report_band_label(band);

        hud_fb_fill(fb, mx + 16, my + 38, 12, 12, mcol);
        hud_fb_frame(fb, mx + 16, my + 38, 12, 12, hud->frame);
        snprintf(buf, sizeof(buf), "SIDE %d (%s)", m, label);
        hud_draw_text(fb, mx + 34, my + 40, buf, hud->ink);

        snprintf(buf, sizeof(buf), "PAY %d GOLD", (int)amount);
        hud_draw_text(fb, mx + 34, my + 58, buf, hud->ink);
        snprintf(buf, sizeof(buf), "IRE %d > %d", ire, ire_after);
        hud_draw_text(fb, mx + 34, my + 74, buf, hud->ink);

        hud_draw_text(fb, mx + 20, my + 100, "ARROWS: SIDE+AMOUNT", hud->ink);
        hud_draw_button(fb, mx + (mw - 110) / 2, my + mh - 36, 110, 24,
                        "[ PAY ]", 1, hud->ink, hud->bg);
    } else if (hud->dialog.kind == REALMRUN_HUD_MODAL_SEARCH_RUIN) {
        /* Ruin-search confirm (W3CP audit item 12): chrome like the offer
         * modal; the actual search runs through the core action layer
         * (ruin_search.c), never here. */
        int mx = REALMRUN_HUD_RUIN_MODAL_X;
        int my = REALMRUN_HUD_RUIN_MODAL_Y;
        int mw = REALMRUN_HUD_RUIN_MODAL_W;
        int mh = REALMRUN_HUD_RUIN_MODAL_H;
        int rx = -1, ry = -1, units = 0;
        const realmrun_stack *sel = fs && fs->opened
            ? realmrun_stack_at_const(&fs->session.game.stacks,
                                      hud->selected_stack_index) : NULL;
        if (sel) {
            rx = sel->x;
            ry = sel->y;
            units = sel->count;
        }

        hud_fb_fill(fb, mx, my, mw, mh, hud->bg);
        hud_fb_frame(fb, mx, my, mw, mh, hud->frame);
        hud_fb_frame(fb, mx + 1, my + 1, mw - 2, mh - 2, hud->frame);
        hud_fb_frame(fb, mx + 2, my + 2, mw - 4, mh - 4, hud->ink);

        hud_draw_text(fb, mx + (mw - 11 * 6) / 2, my + 12, "SEARCH RUIN", hud->ink);
        if (sel)
            snprintf(buf, sizeof(buf), "RUIN AT %d,%d (%d UNITS)", rx, ry, units);
        else
            snprintf(buf, sizeof(buf), "RUIN AT --");
        hud_draw_text(fb, mx + 34, my + 40, buf, hud->ink);
        hud_draw_text(fb, mx + 34, my + 56, "SEARCHES ONCE", hud->ink);

        hud_draw_button(fb, mx + 16, my + mh - 36, 110, 24, "[ SEARCH ]",
                        hud->dialog.selected_button == 0, hud->ink, hud->bg);
        hud_draw_button(fb, mx + mw - 126, my + mh - 36, 110, 24, "[ CANCEL ]",
                        hud->dialog.selected_button == 1, hud->ink, hud->bg);
    } else if (hud->dialog.kind == REALMRUN_HUD_MODAL_HERO_INFO ||
               hud->dialog.kind == REALMRUN_HUD_MODAL_ITEM_PICKUP ||
               hud->dialog.kind == REALMRUN_HUD_MODAL_RUIN_RESULT ||
               hud->dialog.kind == REALMRUN_HUD_MODAL_HERO_OFFER ||
               hud->dialog.kind == REALMRUN_HUD_MODAL_HERO_LEVELUP ||
               hud->dialog.kind == REALMRUN_HUD_MODAL_HERO_DEATH ||
               hud->dialog.kind == REALMRUN_HUD_MODAL_QUEST ||
               hud->dialog.kind == REALMRUN_HUD_MODAL_QUEST_DONE) {
        int mx = REALMRUN_HUD_RUIN_MODAL_X;
        int my = REALMRUN_HUD_RUIN_MODAL_Y;
        int mw = REALMRUN_HUD_RUIN_MODAL_W;
        int mh = REALMRUN_HUD_RUIN_MODAL_H;
        hud_fb_fill(fb, mx, my, mw, mh, hud->bg);
        hud_fb_frame(fb, mx, my, mw, mh, hud->ink);
        const char *hdr = "HERO";
        if (hud->dialog.kind == REALMRUN_HUD_MODAL_HERO_INFO) hdr = "HERO INFO";
        else if (hud->dialog.kind == REALMRUN_HUD_MODAL_ITEM_PICKUP) hdr = "ITEM FOUND";
        else if (hud->dialog.kind == REALMRUN_HUD_MODAL_RUIN_RESULT) hdr = "RUIN EXPLORED";
        else if (hud->dialog.kind == REALMRUN_HUD_MODAL_HERO_OFFER) hdr = "HERO OFFERS TO JOIN";
        else if (hud->dialog.kind == REALMRUN_HUD_MODAL_HERO_LEVELUP) hdr = "HERO ABILITIES";
        else if (hud->dialog.kind == REALMRUN_HUD_MODAL_HERO_DEATH) hdr = "HERO SLAIN";
        else if (hud->dialog.kind == REALMRUN_HUD_MODAL_QUEST) hdr = "HERO QUEST";
        else if (hud->dialog.kind == REALMRUN_HUD_MODAL_QUEST_DONE) hdr = "QUEST COMPLETE";
        hud_draw_text(fb, mx + (mw - (int)strlen(hdr) * 6) / 2, my + 16, hdr, hud->ink);
        if (hud->dialog.item_name[0])
            hud_draw_text(fb, mx + 24, my + 48, hud->dialog.item_name, hud->ink);
        hud_draw_button(fb, mx + (mw - 110) / 2, my + mh - 36, 110, 24,
                        "[ OK ]", 1, hud->ink, hud->bg);
    }
}

/* Hotseat turn hand-over banner (T-M4-06 slice 2, S-M4-02 §3–§4/§8). The
 * original draws its TURN.PCX art while suppressing city/army sprites and the
 * stack palette; realmrun draws its OWN procedural chrome over the (already
 * sprite-hidden) map with the same state gating — realmrun_hud_render paints
 * this band exactly while realmrun_frontend_session_banner_up() is 1. When
 * TURN.PCX art is attached (recon 2026-11-08) it is blitted over the band
 * underlay; the band stays leading for privacy (D-017) and as the fallback.
 * All wording is realmrun-own neutral English (no original strings, LEGAL §3/§4). */
static void hud_render_turn_banner(const realmrun_hud_view_model *hud,
                                   const realmrun_frontend_session *fs,
                                   const hud_fb *fb)
{
    char buf[96];
    char next_player[96];
    const char *prompt = "[SPACE / ENTER] BEGIN TURN";
    const realmrun_game *g = &fs->session.game;
    int cur = g->current;
    if (cur < 0 || cur >= REALMRUN_GAME_MAX_SIDES)
        cur = 0;
    uint8_t scol = hud->side_colour[hud_side_idx(cur)];

    char side_buf[32];
    snprintf(side_buf, sizeof(side_buf), "SIDE %d", cur);
    const char *side_name = side_buf;
    const char *player = NULL;
    if (fs->session.seats && cur < fs->session.seats->side_count) {
        const realmrun_side *sm = &fs->session.seats->sides[cur];
        if (sm->name[0])
            side_name = sm->name;
        if (sm->type == REALMRUN_SIDE_HUMAN && sm->player_name[0])
            player = sm->player_name;
    }
    if (player && strcmp(player, side_name) != 0)
        snprintf(next_player, sizeof(next_player), "NEXT PLAYER: %s (%s)", player, side_name);
    else
        snprintf(next_player, sizeof(next_player), "NEXT PLAYER: %s", side_name);

    if (hud->turn_art && hud->turn_art->width >= 300 && hud->turn_art->height >= 200) {
        /* Clip TURN.PCX strictly inside the tactical map viewport when framed so
         * the knight/spear never spills onto the right sidebar, and strip the
         * dark-olive anti-alias border halo directly bordering the magenta key. */
        int cx0 = hud->mainscr_art ? REALMRUN_HUD_FRAMED_MAP_X : 0;
        int cy0 = hud->mainscr_art ? REALMRUN_HUD_FRAMED_MAP_Y : 0;
        int cx1 = hud->mainscr_art ? (REALMRUN_HUD_FRAMED_MAP_X + REALMRUN_HUD_FRAMED_MAP_W) : fb->w;
        int cy1 = hud->mainscr_art ? (REALMRUN_HUD_FRAMED_MAP_Y + REALMRUN_HUD_FRAMED_MAP_H) : fb->h;
        if (cx1 > fb->w) cx1 = fb->w;
        if (cy1 > fb->h) cy1 = fb->h;

        const realmrun_pcx *ta = hud->turn_art;
        const int aw = (int)ta->width;
        const int ah = (int)ta->height;
        const uint8_t *tpal = ta->palette;
        const uint8_t *lut = hud->turn_art_mapped ? hud->turn_art_lut : NULL;
        const uint8_t *key = hud->turn_art_key;
        for (int ry = 0; ry < ah; ry++) {
            int dy = REALMRUN_HUD_TURN_ART_Y + ry;
            if (dy < cy0 || dy >= cy1) continue;
            const uint8_t *srow = ta->pixels + (size_t)ry * (size_t)aw;
            uint8_t *drow = fb->pixels + (size_t)dy * (size_t)fb->pitch;
            for (int rx = 0; rx < aw; rx++) {
                int dx = REALMRUN_HUD_TURN_ART_X + rx;
                if (dx < cx0 || dx >= cx1) continue;
                uint8_t idx = srow[rx];
                if (key[idx]) continue;
                /* Strip olive fringe (RGB <= (85,90,35)) within 2px of chroma key */
                if (tpal[3 * idx + 0] <= 85 &&
                    tpal[3 * idx + 1] <= 90 &&
                    tpal[3 * idx + 2] <= 35) {
                    int near_key = 0;
                    for (int oy = -2; oy <= 2 && !near_key; oy++) {
                        int ny = ry + oy;
                        if (ny < 0 || ny >= ah) { near_key = 1; break; }
                        for (int ox = -2; ox <= 2; ox++) {
                            int ad = (ox < 0 ? -ox : ox) + (oy < 0 ? -oy : oy);
                            if (ad == 0 || ad > 2) continue;
                            int nx = rx + ox;
                            if (nx < 0 || nx >= aw || key[ta->pixels[(size_t)ny * aw + (size_t)nx]]) {
                                near_key = 1;
                                break;
                            }
                        }
                    }
                    if (near_key) continue;
                }
                drow[dx] = lut ? lut[idx] : idx;
            }
        }

        /* Top scroll ribbon centered inside map viewport */
        int scroll_cx = hud->mainscr_art ? 320 : 336;
        if (scroll_cx > cx1 - 110) scroll_cx = (cx0 + cx1) / 2;
        snprintf(buf, sizeof(buf), "TURN %d", g->turn);
        hud_draw_text_ex(hud, fb, scroll_cx, 190, buf,
                         hud->gold_idx ? hud->gold_idx : hud->ink,
                         (int)hud->bg, REALMRUN_TEXT_DISPLAY_MD,
                         REALMRUN_TEXT_ALIGN_CENTER);
        hud_draw_text_ex(hud, fb, scroll_cx, 206, next_player,
                         hud->ink, (int)hud->bg,
                         REALMRUN_TEXT_UI_SM, REALMRUN_TEXT_ALIGN_CENTER);

        /* Bottom scroll button centered cleanly */
        hud_draw_text_ex(hud, fb, 316, 302, prompt,
                         hud->ink, (int)hud->bg,
                         REALMRUN_TEXT_UI_SM, REALMRUN_TEXT_ALIGN_CENTER);
        return;
    }

    int mx = REALMRUN_HUD_TURN_BANNER_X;
    int my = REALMRUN_HUD_TURN_BANNER_Y;
    int mw = REALMRUN_HUD_TURN_BANNER_W;
    int mh = REALMRUN_HUD_TURN_BANNER_H;

    /* Solid band: the tactical view must not leak player positions while the
     * incoming player has not confirmed (privacy hand-over, D-017). */
    hud_fb_fill(fb, mx, my, mw, mh, hud->bg);
    hud_fb_frame(fb, mx, my, mw, mh, scol);
    hud_fb_frame(fb, mx + 1, my + 1, mw - 2, mh - 2, scol);
    hud_fb_frame(fb, mx + 2, my + 2, mw - 4, mh - 4, hud->ink);

    if (hud->turn_art)
        hud_fb_blit(fb, REALMRUN_HUD_TURN_ART_X, REALMRUN_HUD_TURN_ART_Y,
                    hud->turn_art->width, hud->turn_art->height,
                    hud->turn_art->pixels, (int)hud->turn_art->width,
                    hud->turn_art_mapped ? hud->turn_art_lut : NULL);

    snprintf(buf, sizeof(buf), "TURN %d", g->turn);
    hud_draw_text(fb, mx + (mw - (int)strlen(buf) * 6) / 2, my + 16, buf, hud->ink);

    hud_fb_fill(fb, mx + 24, my + 44, 14, 14, scol);
    hud_fb_frame(fb, mx + 24, my + 44, 14, 14, hud->frame);
    hud_draw_text_ex(hud, fb, mx + mw / 2, my + 66, next_player, hud->ink, -1,
                     REALMRUN_TEXT_UI_SM, REALMRUN_TEXT_ALIGN_CENTER);
    hud_draw_text_ex(hud, fb, mx + mw / 2, my + mh - 26, prompt, hud->ink, -1,
                     REALMRUN_TEXT_UI_SM, REALMRUN_TEXT_ALIGN_CENTER);
}

static void hud_render_framed_chrome(const realmrun_hud_view_model *hud,
                                     const realmrun_frontend_session *fs,
                                     const hud_fb *fb)
{
    /* 1. Stone borders over the map edges (idx 243 + magenta transparent) */
    if (hud->bord_t_art)
        hud_fb_blit_sub(fb, 0, 0, hud->bord_t_art, 0, 0,
                        (int)hud->bord_t_art->width, (int)hud->bord_t_art->height,
                        hud->bord_t_lut, hud->bord_t_key);
    if (hud->bord_b_art)
        hud_fb_blit_sub(fb, 0, 440, hud->bord_b_art, 0, 0,
                        (int)hud->bord_b_art->width, (int)hud->bord_b_art->height,
                        hud->bord_b_lut, hud->bord_b_key);
    if (hud->bord_l_art)
        hud_fb_blit_sub(fb, 0, 84, hud->bord_l_art, 0, 0,
                        (int)hud->bord_l_art->width, (int)hud->bord_l_art->height,
                        hud->bord_l_lut, hud->bord_l_key);
    if (hud->bord_r_art)
        hud_fb_blit_sub(fb, 492, 84, hud->bord_r_art, 0, 0,
                        (int)hud->bord_r_art->width, (int)hud->bord_r_art->height,
                        hud->bord_r_lut, hud->bord_r_key);

    if (hud->input_mode == 1 || hud->input_mode == 2) {
        const char *hint = hud->input_mode == 1
            ? "[A]ACT [B]BACK [X]NEXT STACK [Y]PEACE [LB/RB]ZOOM [START]TURN"
            : "[TAP]ACT [DRAG]SCROLL [HOLD]INSPECT [END]TURN";
        hud_fb_fill(fb, 36, 462, 456, 14, hud->dark_idx);
        hud_fb_frame(fb, 36, 462, 456, 14, hud->gold_idx);
        hud_draw_text_ex(hud, fb, 264, 465, hint, hud->gold_idx, -1,
                         REALMRUN_TEXT_UI_SM, REALMRUN_TEXT_ALIGN_CENTER);
    }

    /* 2. Right sidebar from MAINSCR.PCX (x=528..639, y=0..479) */
    if (hud->mainscr_art && hud->mainscr_art->width >= 640 &&
        hud->mainscr_art->height >= 480) {
        hud_fb_blit_sub(fb, 528, 0, hud->mainscr_art, 528, 0, 112, 480,
                        hud->mainscr_lut, NULL);
    }

    /* 2b. Command & popup shield buttons from BUT_MAIN.PCX (War3.RES Sec 14) */
    if (hud->but_main_art && hud->but_main_art->width >= 203 &&
        hud->but_main_art->height >= 156) {
        static const int cmd_x[3] = { 530, 557, 584 };
        for (int c = 0; c < 3; c++) {
            hud_fb_blit_sub(fb, cmd_x[c], 133, hud->but_main_art,
                            c * 26, 0, 26, 19,
                            hud->but_main_lut, hud->but_main_key);
            hud_fb_blit_sub(fb, cmd_x[c], 153, hud->but_main_art,
                            c * 26, 76, 26, 19,
                            hud->but_main_lut, hud->but_main_key);
        }
        /* Double-height End Turn shield button at (611, 133, 26, 39) */
        hud_fb_blit_sub(fb, 611, 133, hud->but_main_art,
                        78, 0, 26, 39,
                        hud->but_main_lut, hud->but_main_key);
        /* 3x2 popup-menu shield buttons at (532, 566, 600), y = 174, 207 */
        static const int pop_x[3] = { 532, 566, 600 };
        for (int c = 0; c < 3; c++) {
            hud_fb_blit_sub(fb, pop_x[c], 174, hud->but_main_art,
                            104 + c * 33, 0, 33, 32,
                            hud->but_main_lut, hud->but_main_key);
            hud_fb_blit_sub(fb, pop_x[c], 207, hud->but_main_art,
                            104 + c * 33, 64, 33, 32,
                            hud->but_main_lut, hud->but_main_key);
        }
    }

    int turn = hud->turn;
    int side = hud->current_side;
    int32_t gold = hud->gold;
    int32_t mana = 0;
    int valid_side = (side >= 1 && side < REALMRUN_GAME_MAX_SIDES);

    if (fs && fs->opened) {
        const realmrun_game *g = &fs->session.game;
        turn = g->turn;
        side = g->current;
        valid_side = (side >= 1 && side < g->side_count && side < REALMRUN_GAME_MAX_SIDES);
        gold = valid_side ? g->sides[side].treasury : 0;
        mana = valid_side ? g->sides[side].mana : 0;

        /* 3. Top-bar shields for active sides (11x14 from SHIELD.PCX inside x=58..180, y=17..32) */
        if (hud->shield_art && hud->shield_art->width >= 160 &&
            hud->shield_art->height >= 112) {
            int sidx = 0;
            for (int s = 1; s < g->side_count && s < REALMRUN_GAME_MAX_SIDES; s++) {
                if (!g->sides[s].active) continue;
                unsigned slot = hud->side_shield_slot[s] < 9 ? hud->side_shield_slot[s] : (unsigned)(s - 1);
                int col = (int)(slot % 3u);
                int row = (int)(slot / 3u);
                int dx = 60 + sidx * 15;
                int dy = 18;
                hud_fb_blit_sub(fb, dx, dy, hud->shield_art,
                                33 + col * 53, 1 + row * 37, 11, 14,
                                hud->shield_lut, hud->shield_key);
                if (s == side)
                    hud_fb_frame(fb, dx - 2, dy - 2, 15, 18, hud->ink);
                sidx++;
            }
        }

        /* 4. Center crystal orb (36x36 from PROGRESS.PCX at (242, 22)) */
        if (hud->progress_art && hud->progress_art->width >= 372 &&
            hud->progress_art->height >= 37) {
            int orb = valid_side ? ((side - 1) % 10) : 0;
            hud_fb_blit_sub(fb, 242, 22, hud->progress_art,
                            1 + orb * 37, 1, 36, 36,
                            hud->progress_lut, hud->progress_key);
        }

        /* 5. Strategic minimap at (535, 4, 100, 125) */
        const realmrun_map *map = fs->scene.map;
        if (map && map->width > 0 && map->height > 0) {
            int mm_viewer = side;
            if (mm_viewer >= 1 && mm_viewer < g->side_count &&
                ((fs->ai_mask >> (unsigned)mm_viewer) & 1u)) {
                for (int hs = 1; hs < g->side_count; hs++) {
                    if (g->sides[hs].active && !((fs->ai_mask >> (unsigned)hs) & 1u)) {
                        mm_viewer = hs;
                        break;
                    }
                }
            }
            int use_strat = (fs->have_strat && fs->strat.pixels &&
                             fs->strat.width > 0 && fs->strat.height > 0);
            uint64_t lut_gen = 0;
            const uint8_t *strat_lut = use_strat ? hud_get_strat_lut(fs, &lut_gen) : NULL;
            static uint8_t s_mm_cache[REALMRUN_HUD_MINIMAP_W * REALMRUN_HUD_MINIMAP_H];
            static struct mm_key {
                const void *strat;
                const uint8_t *fog_bits;
                uint64_t fog_id, fog_gen, lut_gen;
                unsigned map_w, map_h, strat_w, strat_h;
                int hidden, viewer, side_count;
                uint8_t dark, bg;
            } previous;
            static int mm_valid;
            struct mm_key key = {0};
            key.strat = fs->strat.pixels; key.fog_bits = g->fog.bits;
            key.fog_id = g->fog.id; key.fog_gen = g->fog.gen;
            key.lut_gen = lut_gen; key.map_w = map->width; key.map_h = map->height;
            key.strat_w = fs->strat.width; key.strat_h = fs->strat.height;
            key.hidden = fs->hidden_map; key.viewer = mm_viewer; key.side_count = g->side_count;
            key.dark = hud->dark_idx; key.bg = hud->bg;
            uint8_t mm_pixels[REALMRUN_HUD_MINIMAP_W * REALMRUN_HUD_MINIMAP_H];
            uint8_t *mm = use_strat ? s_mm_cache : mm_pixels;
            if (!use_strat || !mm_valid || memcmp(&key, &previous, sizeof(key)) != 0) {
            for (int my = 0; my < REALMRUN_HUD_MINIMAP_H; my++) {
                unsigned ty = (unsigned)((my * (int)map->height) / REALMRUN_HUD_MINIMAP_H);
                unsigned prev_tx = UINT_MAX;
                int prev_exp = 0;
                for (int mx = 0; mx < REALMRUN_HUD_MINIMAP_W; mx++) {
                    unsigned tx = (unsigned)((mx * (int)map->width) / REALMRUN_HUD_MINIMAP_W);
                    if (fs->hidden_map && mm_viewer >= 1 && mm_viewer < g->side_count) {
                        if (tx != prev_tx) {
                            prev_exp = realmrun_fog_explored(&g->fog, mm_viewer, tx, ty);
                            prev_tx = tx;
                        }
                        if (!prev_exp) {
                            mm[my * REALMRUN_HUD_MINIMAP_W + mx] = hud->dark_idx;
                            continue;
                        }
                    }
                    uint8_t tcol = hud->bg;
                    if (use_strat) {
                        int sx = (mx * (int)fs->strat.width) / REALMRUN_HUD_MINIMAP_W;
                        int sy = (my * (int)fs->strat.height) / REALMRUN_HUD_MINIMAP_H;
                        uint8_t raw = fs->strat.pixels[(size_t)sy * (size_t)fs->strat.width + (size_t)sx];
                        tcol = strat_lut[raw];
                    } else {
                        const uint8_t *cell = realmrun_map_cell(map, tx, ty);
                        if (cell) {
                            unsigned tc = (fs->scene.use_slot0 || (fs->sprites && fs->sprites->any_loaded))
                                              ? (unsigned)(cell[0] & 0x1Fu)
                                              : cell[1];
                            if (fs->sprites && tc < REALMRUN_TERRCOL_RECORDS &&
                                fs->sprites->have_terrain[tc] &&
                                fs->sprites->terrain[tc].pixels &&
                                fs->sprites->terrain[tc].width > 0 &&
                                fs->sprites->terrain[tc].height > 0) {
                                int px_x = fs->sprites->terrain[tc].width > 24
                                    ? 24 : (int)fs->sprites->terrain[tc].width / 2;
                                int px_y = fs->sprites->terrain[tc].height > 24
                                    ? 24 : (int)fs->sprites->terrain[tc].height / 2;
                                uint8_t raw = fs->sprites->terrain[tc].pixels[
                                    (size_t)px_y * fs->sprites->terrain[tc].width + (size_t)px_x];
                                tcol = fs->sprites->terrain_lut[tc][raw];
                            } else if (fs->have_terrcol) {
                                int r = realmrun_terrcol_ramp(&fs->terrcol, tc, 3);
                                if (r >= 0) tcol = (uint8_t)r;
                            }
                        }
                    }
                    mm[my * REALMRUN_HUD_MINIMAP_W + mx] = tcol;
                }
            }
            if (use_strat) {
                previous = key;
                mm_valid = 1;
            }
            }
            hud_fb_blit(fb, REALMRUN_HUD_MINIMAP_X, REALMRUN_HUD_MINIMAP_Y,
                        REALMRUN_HUD_MINIMAP_W, REALMRUN_HUD_MINIMAP_H,
                        mm, REALMRUN_HUD_MINIMAP_W, NULL);

            /* Mini city shields (15x11 from SHIELD.PCX) on minimap */
            for (int ci = 0; ci < g->cities.count; ci++) {
                const realmrun_city *c = &g->cities.cities[ci];
                if (c->razed) continue;
                if (fs->hidden_map && mm_viewer >= 1 && mm_viewer < g->side_count &&
                    !realmrun_fog_explored(&g->fog, mm_viewer, c->x, c->y))
                    continue;
                int cx = REALMRUN_HUD_MINIMAP_X + ((int)c->x * REALMRUN_HUD_MINIMAP_W) / (int)map->width;
                int cy = REALMRUN_HUD_MINIMAP_Y + ((int)c->y * REALMRUN_HUD_MINIMAP_H) / (int)map->height;
                if (hud->shield_art && hud->shield_art->width >= 160 &&
                    hud->shield_art->height >= 112) {
                    unsigned slot = (c->side >= 1 && c->side < REALMRUN_GAME_MAX_SIDES)
                                        ? hud->side_shield_slot[c->side]
                                        : 8u;
                    if (slot > 8u) slot = 8u;
                    int col = (int)(slot % 3u);
                    int row = (int)(slot / 3u);
                    hud_fb_blit_sub(fb, cx - 4, cy - 4, hud->shield_art,
                                    33 + col * 53, 28 + row * 37, 8, 9,
                                    hud->shield_lut, hud->shield_key);
                } else {
                    hud_fb_fill(fb, cx - 1, cy - 1, 3, 3, hud->side_colour[hud_side_idx(c->side)]);
                }
            }

            for (int ci = 0; ci < g->cities.count; ci++) {
                const realmrun_city *c = &g->cities.cities[ci];
                if (c->razed || c->side != mm_viewer ||
                    c->vector_to < 0 || c->vector_to >= g->cities.count)
                    continue;
                const realmrun_city *dc = &g->cities.cities[c->vector_to];
                if (dc->razed || dc->side != c->side)
                    continue;
                int x0 = REALMRUN_HUD_MINIMAP_X + (((int)c->x + 1) * REALMRUN_HUD_MINIMAP_W) / (int)map->width;
                int y0 = REALMRUN_HUD_MINIMAP_Y + (((int)c->y + 1) * REALMRUN_HUD_MINIMAP_H) / (int)map->height;
                int x1 = REALMRUN_HUD_MINIMAP_X + (((int)dc->x + 1) * REALMRUN_HUD_MINIMAP_W) / (int)map->width;
                int y1 = REALMRUN_HUD_MINIMAP_Y + (((int)dc->y + 1) * REALMRUN_HUD_MINIMAP_H) / (int)map->height;
                if (x0 < REALMRUN_HUD_MINIMAP_X) x0 = REALMRUN_HUD_MINIMAP_X;
                if (x0 >= REALMRUN_HUD_MINIMAP_X + REALMRUN_HUD_MINIMAP_W)
                    x0 = REALMRUN_HUD_MINIMAP_X + REALMRUN_HUD_MINIMAP_W - 1;
                if (x1 < REALMRUN_HUD_MINIMAP_X) x1 = REALMRUN_HUD_MINIMAP_X;
                if (x1 >= REALMRUN_HUD_MINIMAP_X + REALMRUN_HUD_MINIMAP_W)
                    x1 = REALMRUN_HUD_MINIMAP_X + REALMRUN_HUD_MINIMAP_W - 1;
                if (y0 < REALMRUN_HUD_MINIMAP_Y) y0 = REALMRUN_HUD_MINIMAP_Y;
                if (y0 >= REALMRUN_HUD_MINIMAP_Y + REALMRUN_HUD_MINIMAP_H)
                    y0 = REALMRUN_HUD_MINIMAP_Y + REALMRUN_HUD_MINIMAP_H - 1;
                if (y1 < REALMRUN_HUD_MINIMAP_Y) y1 = REALMRUN_HUD_MINIMAP_Y;
                if (y1 >= REALMRUN_HUD_MINIMAP_Y + REALMRUN_HUD_MINIMAP_H)
                    y1 = REALMRUN_HUD_MINIMAP_Y + REALMRUN_HUD_MINIMAP_H - 1;
                if (fs->hidden_map && mm_viewer >= 1 && mm_viewer < g->side_count) {
                    int dx = x1 - x0, dy = y1 - y0;
                    int ax = dx >= 0 ? dx : -dx;
                    int ay = dy >= 0 ? dy : -dy;
                    int steps = ax > ay ? ax : ay;
                    for (int s = 0; s <= steps; s++) {
                        if (((s / 2) & 1) != 0) continue;
                        long double fx = steps ? (long double)dx * s / steps : 0;
                        long double fy = steps ? (long double)dy * s / steps : 0;
                        int px = x0 + (int)(fx >= 0.0L ? fx + 0.5L : fx - 0.5L);
                        int py = y0 + (int)(fy >= 0.0L ? fy + 0.5L : fy - 0.5L);
                        if (px < REALMRUN_HUD_MINIMAP_X ||
                            px >= REALMRUN_HUD_MINIMAP_X + REALMRUN_HUD_MINIMAP_W ||
                            py < REALMRUN_HUD_MINIMAP_Y ||
                            py >= REALMRUN_HUD_MINIMAP_Y + REALMRUN_HUD_MINIMAP_H)
                            continue;
                        unsigned tx = (unsigned)((px - REALMRUN_HUD_MINIMAP_X) *
                                                  map->width / REALMRUN_HUD_MINIMAP_W);
                        unsigned ty = (unsigned)((py - REALMRUN_HUD_MINIMAP_Y) *
                                                  map->height / REALMRUN_HUD_MINIMAP_H);
                        if (tx >= map->width) tx = map->width - 1u;
                        if (ty >= map->height) ty = map->height - 1u;
                        if (!realmrun_fog_explored(&g->fog, mm_viewer, tx, ty))
                            continue;
                        hud_fb_px(fb, px, py, hud->gold_idx);
                    }
                } else {
                    hud_fb_dashed_line_clipped(fb, x0, y0, x1, y1,
                                           REALMRUN_HUD_MINIMAP_X, REALMRUN_HUD_MINIMAP_Y,
                                           REALMRUN_HUD_MINIMAP_X + REALMRUN_HUD_MINIMAP_W,
                                           REALMRUN_HUD_MINIMAP_Y + REALMRUN_HUD_MINIMAP_H,
                                           hud->gold_idx, 2);
                }
            }

            /* White camera viewport box inside minimap */
            int tpx = (int)(fs->view.tile_px > 0 ? fs->view.tile_px : 48u);
            int map_px_w = (int)map->width * tpx;
            int map_px_h = (int)map->height * tpx;
            if (map_px_w > 0 && map_px_h > 0) {
                int vx = REALMRUN_HUD_MINIMAP_X +
                         (int)((fs->view.scroll_x * REALMRUN_HUD_MINIMAP_W) / map_px_w);
                int vy = REALMRUN_HUD_MINIMAP_Y +
                         (int)((fs->view.scroll_y * REALMRUN_HUD_MINIMAP_H) / map_px_h);
                int vw = (fs->view.view_w * REALMRUN_HUD_MINIMAP_W) / map_px_w;
                int vh = (fs->view.view_h * REALMRUN_HUD_MINIMAP_H) / map_px_h;
                if (vw < 6) vw = 6;
                if (vh < 6) vh = 6;
                if (vx + vw > REALMRUN_HUD_MINIMAP_X + REALMRUN_HUD_MINIMAP_W)
                    vw = REALMRUN_HUD_MINIMAP_X + REALMRUN_HUD_MINIMAP_W - vx;
                if (vy + vh > REALMRUN_HUD_MINIMAP_Y + REALMRUN_HUD_MINIMAP_H)
                    vh = REALMRUN_HUD_MINIMAP_Y + REALMRUN_HUD_MINIMAP_H - vy;
                hud_fb_frame(fb, vx, vy, vw, vh, hud->ink);
            }
        }

        /* 6. Selected stack units in the 2x4 sidebar grid */
        if (hud->selected_stack_index >= 0 &&
            !realmrun_frontend_session_stack_palette_hidden(fs)) {
            const realmrun_stack *sel =
                realmrun_stack_at_const(&g->stacks, hud->selected_stack_index);
            if (sel && sel->used && sel->count > 0) {
                static const int k_slot_x[2] = { 533, 587 };
                static const int k_slot_y[4] = { 257, 311, 363, 416 };
                int sside = hud_side_idx(sel->side);
                const realmrun_pcx *u_art = hud->unit_art[sside] ? hud->unit_art[sside] : hud->unit_art[0];
                const uint8_t *u_lut = hud->unit_art[sside] ? hud->unit_lut[sside] : hud->unit_lut[0];
                const uint8_t *u_key = hud->unit_art[sside] ? hud->unit_key[sside] : hud->unit_key[0];
                int n = sel->count > 8 ? 8 : sel->count;
                for (int u = 0; u < n; u++) {
                    int sx = k_slot_x[u & 1];
                    int sy = k_slot_y[u >> 1];
                    int usel = ((hud->sidebar_unit_sel_mask >> (unsigned)u) & 1u) != 0;
                    uint8_t hero_side_lut[256];
                    const realmrun_pcx *slot_art = u_art;
                    const uint8_t *slot_lut = u_lut;
                    const uint8_t *slot_key = u_key;
                    int hero_lvl = 0;
                    if (sel->units[u].kind >= REALMRUN_GAME_HERO_KIND_BASE) {
                        int hid = (int)(sel->units[u].kind - REALMRUN_GAME_HERO_KIND_BASE);
                        if (hid >= 0 && hid < REALMRUN_FRONTEND_HERO_POOL) {
                            hero_lvl = fs->hero_pool[hid].level;
                            const uint8_t *hlut = NULL, *hkey = NULL;
                            const realmrun_pcx *hart = hud_hero_art_for_index(
                                hud, fs->hero_pool[hid].her_index,
                                fs->hero_female[hid], &hlut, &hkey);
                            if (hart && hart->pixels) {
                                hud_fill_hero_side_lut(hud, hart, hlut, sside,
                                                       hero_side_lut);
                                slot_art = hart;
                                slot_lut = hero_side_lut;
                                slot_key = hkey;
                            }
                        }
                    } else {
                        const realmrun_pcx *cand_art = NULL;
                        const uint8_t *cand_lut = NULL, *cand_key = NULL;
                        hud_resolve_unit_sprite(hud, sel->units[u].kind, sside,
                                                hero_side_lut, &cand_art,
                                                &cand_lut, &cand_key);
                        if (cand_art && cand_art->pixels &&
                            ((cand_art->width >= 49u && cand_art->height >= 209u) ||
                             (cand_art->width >= 177u && cand_art->height >= 196u))) {
                            slot_art = cand_art;
                            slot_lut = cand_lut;
                            slot_key = cand_key;
                        }
                    }
                    if (slot_art && slot_art->pixels && slot_art->width >= 49u &&
                        slot_art->height >= 209u) {
                        hud_fb_blit_sub(fb, sx, sy, slot_art, 1, 161, 47, 47,
                                        slot_lut, slot_key);
                    } else if (slot_art && slot_art->pixels && slot_art->width >= 177u &&
                               slot_art->height >= 196u) {
                        hud_fb_blit_sub(fb, sx, sy, slot_art, 129, 1, 47, 47,
                                        slot_lut, slot_key);
                    } else {
                        hud_fb_fill(fb, sx, sy, 47, 47, hud->side_colour[sside]);
                        hud_fb_frame(fb, sx, sy, 47, 47, hud->green_idx);
                    }
                    if (usel) {
                        hud_fb_frame(fb, sx - 1, sy - 1, 49, 49, hud->gold_idx);
                    } else {
                        for (int dy = 0; dy < 47; dy++) {
                            for (int dx = 0; dx < 47; dx++) {
                                if (((dx + dy) & 1) == 0)
                                    hud_fb_px(fb, sx + dx, sy + dy, hud->dark_idx);
                            }
                        }
                    }
                    if (hero_lvl > 0) {
                        char lbuf[12];
                        snprintf(lbuf, sizeof(lbuf), "L%d", hero_lvl);
                        hud_fb_fill(fb, sx + 1, sy + 1, 14, 9, hud->bg);
                        hud_draw_text(fb, sx + 2, sy + 2, lbuf, hud->gold_idx);
                    }
                    char mbuf[16];
                    snprintf(mbuf, sizeof(mbuf), "%u", (unsigned)sel->units[u].move_points);
                    hud_fb_fill(fb, sx + 32, sy + 36, 13, 9, hud->bg);
                    hud_draw_text(fb, sx + 34, sy + 37, mbuf, hud->gold_idx);
                }
            }
        }
    }

    /* 7. Top-right purple banner (BORD_T x=342..470, y=15..32, center=(406, 23)) */
    char buf[96];
    char sname[32];
    if (fs && fs->opened && valid_side)
        hud_side_display_name(fs, side, sname, sizeof(sname));
    else
        snprintf(sname, sizeof(sname), "SIDE %d", side);
    size_t snlen = strlen(sname);
    if (hud->campaign_chapter > 0) {
        if (snlen <= 9u)
            snprintf(buf, sizeof(buf), "%s  Ch. %d", sname, hud->campaign_chapter);
        else
            snprintf(buf, sizeof(buf), "%.12s  Ch.%d", sname, hud->campaign_chapter);
    } else {
        int disp_turn = turn > 0 ? turn : 1;
        if (snlen <= 9u)
            snprintf(buf, sizeof(buf), "%s  Turn %d", sname, disp_turn);
        else
            snprintf(buf, sizeof(buf), "%.12s  T%d", sname, disp_turn);
    }
    hud_draw_text_ex(hud, fb, 406, 17, buf, hud->gold_idx, (int)hud->bg,
                     REALMRUN_TEXT_DISPLAY_SM, REALMRUN_TEXT_ALIGN_CENTER);

    /* 7b. Sidebar Treasury & Mana readout strip (MAINSCR y=244..251, boxes x=544..574 and x=593..625) */
    snprintf(buf, sizeof(buf), "%d", (int)gold);
    int gold_w = (int)strlen(buf) * 6 - 1;
    int gold_x = 559 - gold_w / 2;
    if (gold_x < 544) gold_x = 544;
    hud_draw_text(fb, gold_x + 1, 245, buf, hud->bg);
    hud_draw_text(fb, gold_x, 244, buf, hud->gold_idx);

    snprintf(buf, sizeof(buf), "%d", (int)mana);
    int mana_w = (int)strlen(buf) * 6 - 1;
    int mana_x = 609 - mana_w / 2;
    if (mana_x < 593) mana_x = 593;
    hud_draw_text(fb, mana_x + 1, 245, buf, hud->bg);
    hud_draw_text(fb, mana_x, 244, buf, hud->gold_idx);

    /* 8. Bottom status bar on BORD_B (left recess x=56..228, right recess x=300..472, y=465) */
    if (hud->spell_target_active && !realmrun_frontend_session_modals_up(fs)) {
        snprintf(buf, sizeof(buf), "TARGET: %.14s", hud->spell_target_name);
        for (char *p = buf; *p; p++)
            if (*p >= 'a' && *p <= 'z') *p = (char)(*p - 32);
        hud_draw_text(fb, 58, 465, buf, hud->gold_idx);
        hud_draw_text(fb, 302, 465,
                      hud->spell_target_error[0] ? hud->spell_target_error :
                          "[LMB CAST] [RMB/ESC CANCEL]", hud->gold_idx);
        return;
    }
    if (hud->no_war_targets_notice) {
        hud_draw_text(fb, 58, 465, "NO TARGETS AT WAR", hud->gold_idx);
    } else if (hud->no_bribe_notice) {
        hud_draw_text(fb, 58, 465, "CANNOT BRIBE", hud->gold_idx);
    } else if (hud->no_search_notice) {
        hud_draw_text(fb, 58, 465, "CANNOT SEARCH RUIN HERE", hud->gold_idx);
    } else if (hud->spell_cast_notice[0]) {
        hud_draw_text(fb, 58, 465, hud->spell_cast_notice, hud->gold_idx);
    } else if (fs && fs->opened && hud->selected_stack_index >= 0) {
        const realmrun_stack *sel =
            realmrun_stack_at_const(&fs->session.game.stacks, hud->selected_stack_index);
        if (sel && sel->used) {
            int shid = realmrun_frontend_hero_for_stack(fs, hud->selected_stack_index);
            if (shid >= 0 && fs->hero_pool[shid].name[0]) {
                snprintf(buf, sizeof(buf), "%.13s L%d MV:%u",
                         fs->hero_pool[shid].name, fs->hero_pool[shid].level,
                         (unsigned)realmrun_stack_move_points(sel));
                for (char *p = buf; *p; p++)
                    if (*p >= 'a' && *p <= 'z') *p = (char)(*p - 32);
            } else {
                /* P2-NAVAL-EMBARK-UI: a stack travelling as NAVAL (boarded at
                 * a port via 'O' or an intrinsic ship stack) is the warship. */
                snprintf(buf, sizeof(buf), "%s (%u,%u) U:%d MV:%u",
                         sel->move_type == REALMRUN_MOVE_NAVAL
                             ? "WARSHIP" : "ARMY",
                         (unsigned)sel->x, (unsigned)sel->y, sel->count,
                         (unsigned)realmrun_stack_move_points(sel));
            }
            hud_draw_text(fb, 58, 465, buf, hud->gold_idx);
        }
    } else {
        hud_draw_text(fb, 58, 465, "SELECT STACK TO MOVE", hud->gold_idx);
    }
    hud_draw_text(fb, 302, 465, "[?]HELP [T]INSPECT [C]CITY",
                  hud->gold_idx);
}

static int hud_dir_from_delta(int dx, int dy)
{
    if (dx == 0 && dy < 0) return 0; /* N */
    if (dx > 0 && dy < 0)  return 1; /* NE */
    if (dx > 0 && dy == 0) return 2; /* E */
    if (dx > 0 && dy > 0)  return 3; /* SE */
    if (dx == 0 && dy > 0) return 4; /* S */
    if (dx < 0 && dy > 0)  return 5; /* SW */
    if (dx < 0 && dy == 0) return 6; /* W */
    if (dx < 0 && dy < 0)  return 7; /* NW */
    return 4;
}

static void hud_render_path(const realmrun_hud_view_model *hud,
                            const realmrun_frontend_session *fs,
                            const hud_fb *fb)
{
    if (!hud || !fs || !fs->opened || hud->path_len < 2)
        return;
    if (!hud_options_const(hud)->show_arrows)
        return;
    if (realmrun_frontend_session_sprites_hidden(fs))
        return;
    const realmrun_map_view *v = &fs->view;
    int tile_px = (int)v->tile_px;
    if (tile_px < 8)
        return;
    int vp_x0 = hud->map_dst_x;
    int vp_y0 = hud->map_dst_y;
    int vp_x1 = vp_x0 + (v->view_w > 0 ? v->view_w : fb->w);
    int vp_y1 = vp_y0 + (v->view_h > 0 ? v->view_h : fb->h);
    int start = hud->path_start > 1 ? hud->path_start : 1;
    int len = hud->path_len <= REALMRUN_HUD_PATH_CAP
                  ? hud->path_len
                  : REALMRUN_HUD_PATH_CAP;
    if (start >= len) return;
    uint8_t red_col  = hud_nearest_rgb(fs->palette, 230, 50, 30, hud->ink);
    uint8_t yellow_col = hud_nearest_rgb(fs->palette, 240, 210, 40, hud->gold_idx);
    uint8_t grey_col = hud_nearest_rgb(fs->palette, 190, 195, 205, hud->frame);
    int have_mv = (hud->mvarrow_art && hud->mvarrow_art->pixels &&
                   hud->mvarrow_art->width >= 512 && hud->mvarrow_art->height >= 256);
    uint8_t yellow_lut[256];
    if (have_mv) {
        memcpy(yellow_lut, hud->mvarrow_lut, sizeof(yellow_lut));
        const uint8_t *pal = hud->mvarrow_art->palette;
        for (int i = 0; i < 256; i++) {
            if (hud->mvarrow_key[i])
                continue;
            int r = pal[3 * i];
            int g = pal[3 * i + 1];
            int b = pal[3 * i + 2];
            if (r > g + 35 && r > b + 35)
                yellow_lut[i] = hud_nearest_rgb(fs->palette, r, r,
                                                (uint8_t)(b / 2), hud->gold_idx);
        }
    }
    int explicit_tiers = hud->path_tiers_explicit != 0u;
    const realmrun_stack *sel = NULL;
    unsigned full_mp = 0u;
    realmrun_move_cost_table mct;
    if (!explicit_tiers && fs->scene.map) {
        const realmrun_game *g = &fs->session.game;
        sel = realmrun_stack_at_const(&g->stacks, hud->selected_stack_index);
        if (sel && sel->used && sel->count > 0) {
            for (int u = 0; u < sel->count; u++) {
                unsigned mp = sel->units[u].move_max;
                if (mp && (!full_mp || mp < full_mp))
                    full_mp = mp;
            }
            if (!full_mp) {
                unsigned avail_mp = realmrun_stack_move_points(sel);
                full_mp = avail_mp ? avail_mp : 12u;
            }
            full_mp = realmrun_ench_apply_move((uint16_t)(full_mp > UINT16_MAX ? UINT16_MAX : full_mp), sel->ench_mask);
            if (sel->side >= 1 && sel->side < g->side_count)
                full_mp += realmrun_game_side_bonus(g, sel->side)->move;
        } else {
            sel = NULL;
        }
        hud_load_move_costs(fs, &mct);
    }
    realmrun_move_type mtype = sel ? (realmrun_move_type)sel->move_type : REALMRUN_MOVE_LAND;
    int use_slot0 = fs->scene.use_slot0 || (fs->sprites && fs->sprites->any_loaded);
    if (sel && use_slot0 && mtype == REALMRUN_MOVE_LAND &&
        realmrun_move_tile_cost_slot0(&mct, REALMRUN_MOVE_LAND, fs->scene.map, sel->x, sel->y) == REALMRUN_COST_IMPASSABLE &&
        realmrun_move_tile_cost_slot0(&mct, REALMRUN_MOVE_NAVAL, fs->scene.map, sel->x, sel->y) != REALMRUN_COST_IMPASSABLE)
        mtype = REALMRUN_MOVE_NAVAL;
    int t2_state = 0;
    uint32_t rem2 = full_mp;
    int budget_start = (start > 1 && sel &&
        hud->path_x[start - 1] == sel->x && hud->path_y[start - 1] == sel->y)
        ? start : 1;
    for (int k = budget_start; k < len; k++) {
        int tx = (int)hud->path_x[k];
        int ty = (int)hud->path_y[k];
        uint8_t tier = hud->path_grey[k];
        if (!explicit_tiers && sel && tier == 1u) {
            if (t2_state == 0) {
                t2_state = 1;
                rem2 = full_mp;
            }
            if (t2_state == 1) {
                uint16_t sc;
                if (fs->hidden_map &&
                    !realmrun_fog_explored(&fs->session.game.fog, sel->side, (unsigned)tx, (unsigned)ty)) {
                    sc = 2u;
                } else {
                    sc = use_slot0
                        ? realmrun_move_tile_cost_slot0(&mct, mtype, fs->scene.map, tx, ty)
                        : realmrun_move_tile_cost(&mct, mtype, fs->scene.map, tx, ty);
                }
                if (sc == REALMRUN_COST_IMPASSABLE) {
                    t2_state = 2;
                } else {
                    if (sc == 0u) sc = 2u;
                    if (sc <= rem2) {
                        rem2 -= sc;
                        tier = 2u;
                    } else {
                        t2_state = 2;
                    }
                }
            }
        }
        if (k < start) continue;
        int px = (int)((int64_t)tx * tile_px) - (int)v->scroll_x + hud->map_dst_x;
        int py = (int)((int64_t)ty * tile_px) - (int)v->scroll_y + hud->map_dst_y;
        if (px + tile_px <= vp_x0 || px >= vp_x1 ||
            py + tile_px <= vp_y0 || py >= vp_y1)
            continue;
        if (have_mv) {
            int col = 0;
            int row = 0;
            if (k < len - 1) {
                int prev_x = (int)hud->path_x[k - 1];
                int prev_y = (int)hud->path_y[k - 1];
                int next_x = (int)hud->path_x[k + 1];
                int next_y = (int)hud->path_y[k + 1];
                row = hud_dir_from_delta(prev_x - tx, prev_y - ty);
                col = hud_dir_from_delta(next_x - tx, next_y - ty);
                if (row == col)
                    row = (col + 4) & 7;
            }
            int sx = (tier == 1 ? 256 : 0) + col * 32;
            int sy = row * 32;
            int dx = px + (tile_px - 32) / 2;
            int dy = py + (tile_px - 32) / 2;
            hud_fb_blit_sub(fb, dx, dy, hud->mvarrow_art,
                            sx, sy, 32, 32,
                            (tier == 2) ? yellow_lut : hud->mvarrow_lut,
                            hud->mvarrow_key);
        } else {
            uint8_t col_idx = (tier == 0) ? red_col : ((tier == 2) ? yellow_col : grey_col);
            int cx = px + tile_px / 2;
            int cy = py + tile_px / 2;
            if (k == len - 1) {
                hud_draw_icon(fb, cx - 6, cy - 6, 12, 5, col_idx);
            } else {
                hud_fb_fill(fb, cx - 3, cy - 3, 6, 6, col_idx);
                hud_fb_frame(fb, cx - 4, cy - 4, 8, 8, hud->bg);
            }
        }
    }
}

static char *hud_trim_tooltip_line(char *line)
{
    while (isspace((unsigned char)*line))
        line++;
    char *end = line + strlen(line);
    while (end > line && isspace((unsigned char)end[-1]))
        *--end = '\0';
    return line;
}

static void hud_render_hover_tooltip(const realmrun_hud_view_model *hud,
                                     const hud_fb *fb)
{
    char buf[sizeof(hud->hover_tooltip)];
    memcpy(buf, hud->hover_tooltip, sizeof(buf));
    buf[sizeof(buf) - 1] = '\0';
    char *second = strchr(buf, '|');
    if (second) {
        *second++ = '\0';
        char *end = strchr(second, '|');
        if (end) *end = '\0';
        second = hud_trim_tooltip_line(second);
    }
    const char *first = hud_trim_tooltip_line(buf);
    if (!*first && second) {
        first = second;
        second = NULL;
    }
    if (!*first || fb->w < 19)
        return;
    int first_len = (int)strlen(first);
    int second_len = second ? (int)strlen(second) : 0;
    int w = hud_clamp_i(6 * (first_len > second_len ? first_len : second_len) + 10,
                        0, 320);
    if (w > fb->w - 8) w = fb->w - 8;
    int h = second_len ? 28 : 16;
    if (fb->h < h + 8)
        return;
    int hx = hud_clamp_i(hud->hover_x, 0, fb->w - 1);
    int hy = hud_clamp_i(hud->hover_y, 0, fb->h - 1);
    int max_x = fb->w - w - 4;
    int max_y = fb->h - h - 4;
    int x = hud_clamp_i(hx <= max_x - 12 ? hx + 12 : hx - w - 12, 4, max_x);
    int y = hud_clamp_i(hy <= max_y - 14 ? hy + 14 : hy - h - 14, 4, max_y);
    hud_fb_fill(fb, x, y, w, h, hud->dark_idx);
    hud_fb_frame(fb, x, y, w, h, hud->gold_idx);

    hud_fb text = { fb->pixels + (size_t)y * fb->pitch + x + 5, w - 10, h, fb->pitch };
    hud_draw_text(&text, 0, 4, first, hud->gold_idx);
    if (second_len)
        hud_draw_text(&text, 0, 16, second, hud->white_idx);
}

void realmrun_hud_cursor_geom(uint8_t cursor_kind, uint8_t cursor_anim,
                              int *out_cell_x, int *out_cell_y,
                              int *out_hx, int *out_hy)
{
    int anim = cursor_anim & 3;
    int col = 0;
    int row = 0;
    int hx = 0;
    int hy = 0;

    switch (cursor_kind) {
    case REALMRUN_HUD_CURSOR_HAND:
        col = 0; row = 1; hx = 6; hy = 0;
        break;
    case REALMRUN_HUD_CURSOR_BOOTS:
        col = anim; row = 2; hx = 12; hy = 12;
        break;
    case REALMRUN_HUD_CURSOR_WINGS:
        col = 4 + anim; row = 3; hx = 12; hy = 12;
        break;
    case REALMRUN_HUD_CURSOR_SWORD:
        col = 1; row = 1; hx = 12; hy = 12;
        break;
    case REALMRUN_HUD_CURSOR_ANVIL:
        col = 5 + anim; row = 0; hx = 12; hy = 12;
        break;
    case REALMRUN_HUD_CURSOR_MAGNIFY:
        col = 4; row = 1; hx = 12; hy = 12;
        break;
    case REALMRUN_HUD_CURSOR_STOP:
        col = 6; row = 1; hx = 12; hy = 12;
        break;
    case REALMRUN_HUD_CURSOR_ARROW:
    default:
        col = 0; row = 0; hx = 0; hy = 0;
        break;
    }

    if (out_cell_x) *out_cell_x = col * 32;
    if (out_cell_y) *out_cell_y = row * 25;
    if (out_hx) *out_hx = hx;
    if (out_hy) *out_hy = hy;
}

static void hud_render_cursor(const realmrun_hud_view_model *hud,
                              const hud_fb *fb)
{
    if (!hud || hud->cursor_skip_software || !fb || !hud->cursor_visible)
        return;

    if (hud->cursors_art && hud->cursors_art->pixels &&
        hud->cursors_art->width >= 288 && hud->cursors_art->height >= 200) {
        int src_x, src_y, hx, hy;
        realmrun_hud_cursor_geom(hud->cursor_kind, hud->cursor_anim, &src_x, &src_y, &hx, &hy);
        hud_fb_blit_sub(fb, hud->cursor_x - hx, hud->cursor_y - hy, hud->cursors_art,
                        src_x, src_y, 32, 25,
                        hud->cursors_lut, hud->cursors_key);
    } else {
        uint8_t col_idx = hud->gold_idx ? hud->gold_idx : hud->ink;
        hud_fb_fill(fb, hud->cursor_x - 4, hud->cursor_y, 9, 1, col_idx);
        hud_fb_fill(fb, hud->cursor_x, hud->cursor_y - 4, 1, 9, col_idx);
    }
}

void realmrun_hud_render(const realmrun_hud_view_model *hud,
                         const realmrun_frontend_session *fs,
                         uint8_t *fb, int fb_w, int fb_h, int pitch)
{
    if (!hud || !fb || fb_w <= 0 || fb_h <= 0 || pitch < 0 || (pitch > 0 && pitch < fb_w))
        return;

    hud_fb target;
    target.pixels = fb;
    target.w = fb_w;
    target.h = fb_h;
    target.pitch = pitch > 0 ? pitch : fb_w;
    int map_only = hud->render_map_only && hud->mainscr_art &&
        fb_w == REALMRUN_HUD_FB_W && fb_h == REALMRUN_HUD_FB_H &&
        hud->dialog.kind == REALMRUN_HUD_MODAL_NONE &&
        !(fs && fs->opened && realmrun_frontend_session_banner_up(fs)) &&
        !(hud->hover_visible && hud->hover_tooltip[0] && hud_options_const(hud)->hover_tooltips);
    static uint8_t s_snap_top[REALMRUN_HUD_FB_W * 84];
    static uint8_t s_snap_bot[REALMRUN_HUD_FB_W * 40];
    static uint8_t s_snap_left[36 * 356];
    static uint8_t s_snap_right[148 * 356];
    if (map_only) {
        for (int y = 0; y < 84; y++)
            memcpy(s_snap_top + (size_t)y * fb_w, fb + (size_t)y * target.pitch, (size_t)fb_w);
        for (int y = 0; y < 40; y++)
            memcpy(s_snap_bot + (size_t)y * fb_w, fb + (size_t)(y + 440) * target.pitch, (size_t)fb_w);
        for (int y = 0; y < 356; y++) {
            const uint8_t *src = fb + (size_t)(y + 84) * target.pitch;
            memcpy(s_snap_left + (size_t)y * 36, src, 36);
            memcpy(s_snap_right + (size_t)y * 148, src + 492, 148);
        }
    }

    if (fs && fs->opened && hud_options_const(hud)->show_grid &&
        !realmrun_frontend_session_sprites_hidden(fs) && fs->view.tile_px >= 8u) {
        const realmrun_map_view *gv = &fs->view;
        int tpx = (int)gv->tile_px;
        int vx0 = hud->map_dst_x, vy0 = hud->map_dst_y;
        int vx1 = vx0 + (gv->view_w > 0 ? gv->view_w : fb_w);
        int vy1 = vy0 + (gv->view_h > 0 ? gv->view_h : fb_h);
        if (vx1 > fb_w) vx1 = fb_w;
        if (vy1 > fb_h) vy1 = fb_h;
        int ox = vx0 - (int)(gv->scroll_x % (uint32_t)tpx);
        int oy = vy0 - (int)(gv->scroll_y % (uint32_t)tpx);
        uint8_t gc = hud->grey_idx ? hud->grey_idx : hud->frame;
        for (int gx = ox; gx < vx1; gx += tpx) {
            if (gx < vx0) continue;
            for (int yy = vy0; yy < vy1; yy += 2)
                hud_fb_px(&target, gx, yy, gc);
        }
        for (int gy = oy; gy < vy1; gy += tpx) {
            if (gy < vy0) continue;
            for (int xx = vx0; xx < vx1; xx += 2)
                hud_fb_px(&target, xx, gy, gc);
        }
    }

    hud_render_stacks(hud, fs, &target);
    hud_render_path(hud, fs, &target);
    if (hud->mainscr_art && !map_only)
        hud_render_framed_chrome(hud, fs, &target);
    else if (!hud->mainscr_art)
        hud_render_strip(hud, fs, &target);
    hud_render_modal(hud, fs, &target);
    if (fs && fs->opened && realmrun_frontend_session_banner_up(fs))
        hud_render_turn_banner(hud, fs, &target);
    if (hud->spell_target_active && fs && fs->opened && fs->scene.map &&
        !realmrun_frontend_session_modals_up(fs) &&
        hud->dialog.kind == REALMRUN_HUD_MODAL_NONE) {
        const realmrun_map_view *v = &fs->view;
        int tile_px = (int)v->tile_px;
        if (tile_px > 4 && hud->spell_target_tx < fs->scene.map->width &&
            hud->spell_target_ty < fs->scene.map->height) {
                int64_t px = (int64_t)hud->map_dst_x + (int64_t)hud->spell_target_tx * tile_px - (int64_t)v->scroll_x;
                int64_t py = (int64_t)hud->map_dst_y + (int64_t)hud->spell_target_ty * tile_px - (int64_t)v->scroll_y;
                int64_t vx0 = hud->map_dst_x, vy0 = hud->map_dst_y;
                int64_t vx1 = vx0 + v->view_w, vy1 = vy0 + v->view_h;
                vx0 = vx0 < 0 ? 0 : vx0 > fb_w ? fb_w : vx0;
                vy0 = vy0 < 0 ? 0 : vy0 > fb_h ? fb_h : vy0;
                vx1 = vx1 < 0 ? 0 : vx1 > fb_w ? fb_w : vx1;
                vy1 = vy1 < 0 ? 0 : vy1 > fb_h ? fb_h : vy1;
                if (vx0 < vx1 && vy0 < vy1 &&
                    px < vx1 && px + tile_px > vx0 &&
                    py < vy1 && py + tile_px > vy0) {
                    hud_fb vp = target;
                    vp.pixels += (size_t)vy0 * (size_t)vp.pitch + (size_t)vx0;
                    vp.w = (int)(vx1 - vx0);
                    vp.h = (int)(vy1 - vy0);
                    hud_fb_frame(&vp, (int)px - vx0, (int)py - vy0,
                                 tile_px, tile_px, hud->gold_idx);
                    hud_fb_frame(&vp, (int)px - vx0 + 2, (int)py - vy0 + 2,
                                 tile_px - 4, tile_px - 4, hud->white_idx);
                }
        }
    }
    if (hud->hover_visible && hud->hover_tooltip[0] &&
        hud->dialog.kind == REALMRUN_HUD_MODAL_NONE &&
        !(fs && fs->opened && realmrun_frontend_session_banner_up(fs)) &&
        hud_options_const(hud)->hover_tooltips)
        hud_render_hover_tooltip(hud, &target);
    hud_render_cursor(hud, &target);
    if (map_only) {
        for (int y = 0; y < 84; y++)
            memcpy(fb + (size_t)y * target.pitch, s_snap_top + (size_t)y * fb_w, (size_t)fb_w);
        for (int y = 0; y < 40; y++)
            memcpy(fb + (size_t)(y + 440) * target.pitch, s_snap_bot + (size_t)y * fb_w, (size_t)fb_w);
        for (int y = 0; y < 356; y++) {
            uint8_t *dst = fb + (size_t)(y + 84) * target.pitch;
            memcpy(dst, s_snap_left + (size_t)y * 36, 36);
            memcpy(dst + 492, s_snap_right + (size_t)y * 148, 148);
        }
    }
}

void realmrun_hud_font_text(uint8_t *fb, int fb_w, int fb_h, int pitch,
                            int x, int y, const char *str, uint8_t idx)
{
    if (!fb || !str || fb_w <= 0 || fb_h <= 0 || pitch < 0 ||
        (pitch > 0 && pitch < fb_w))
        return;
    hud_fb target;
    target.pixels = fb;
    target.w = fb_w;
    target.h = fb_h;
    target.pitch = pitch > 0 ? pitch : fb_w;
    hud_draw_text(&target, x, y, str, idx);
}
