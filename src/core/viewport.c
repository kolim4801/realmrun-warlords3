/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "viewport.h"

/* Whether a rotation swaps the on-screen width/height. */
static int rotation_swaps(realmrun_rotation r)
{
    return r == REALMRUN_ROT_90 || r == REALMRUN_ROT_270;
}

static int clampi(int v, int lo, int hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

void realmrun_viewport_compute(const realmrun_viewport_config *cfg, realmrun_viewport *out)
{
    out->game_w = cfg->game_w;
    out->game_h = cfg->game_h;
    out->rotation = cfg->rotation;

    /* Displayed (rotated) source dimensions: 90/270 swap width and height. */
    int disp_w = rotation_swaps(cfg->rotation) ? cfg->game_h : cfg->game_w;
    int disp_h = rotation_swaps(cfg->rotation) ? cfg->game_w : cfg->game_h;

    double scale = 1.0;
    if (disp_w > 0 && disp_h > 0 && cfg->win_w > 0 && cfg->win_h > 0) {
        double sx = (double)cfg->win_w / disp_w;
        double sy = (double)cfg->win_h / disp_h;
        scale = sx < sy ? sx : sy;
    }
    if (scale <= 0.0)
        scale = 1.0;
    if (cfg->fit == REALMRUN_FIT_INTEGER) {
        int s = (int)scale; /* floor for positive scale */
        scale = s < 1 ? 1.0 : (double)s;
    }

    out->scale = scale;
    out->dst_w = (int)(disp_w * scale);
    out->dst_h = (int)(disp_h * scale);
    out->dst_x = (cfg->win_w - out->dst_w) / 2;
    out->dst_y = (cfg->win_h - out->dst_h) / 2;
}

/* The displayed (rotated) source pixel grid dimensions. */
static void disp_dims(const realmrun_viewport *vp, int *dw, int *dh)
{
    if (rotation_swaps(vp->rotation)) {
        *dw = vp->game_h;
        *dh = vp->game_w;
    } else {
        *dw = vp->game_w;
        *dh = vp->game_h;
    }
}

/* Integer rotation is an exact bijection on pixel indices, so the round trip is
 * lossless for every scale >= 1 (no sub-pixel flip errors). (spx,spy) are
 * indices in the displayed source grid (disp_dims); (gx,gy) in the game grid. */
static void src_pixel_to_game(const realmrun_viewport *vp, int spx, int spy, int *gx, int *gy)
{
    int gw = vp->game_w, gh = vp->game_h;
    switch (vp->rotation) {
    case REALMRUN_ROT_90:  *gx = spy;            *gy = gh - 1 - spx;   break;
    case REALMRUN_ROT_180: *gx = gw - 1 - spx;   *gy = gh - 1 - spy;   break;
    case REALMRUN_ROT_270: *gx = gw - 1 - spy;   *gy = spx;            break;
    case REALMRUN_ROT_0:
    default:               *gx = spx;            *gy = spy;            break;
    }
}

static void game_to_src_pixel(const realmrun_viewport *vp, int gx, int gy, int *spx, int *spy)
{
    int gw = vp->game_w, gh = vp->game_h;
    switch (vp->rotation) {
    case REALMRUN_ROT_90:  *spx = gh - 1 - gy;   *spy = gx;            break;
    case REALMRUN_ROT_180: *spx = gw - 1 - gx;   *spy = gh - 1 - gy;   break;
    case REALMRUN_ROT_270: *spx = gy;            *spy = gw - 1 - gx;   break;
    case REALMRUN_ROT_0:
    default:               *spx = gx;            *spy = gy;            break;
    }
}

/* Source/window mappings along one axis, both using pixel-centre sampling off
 * the integer destination/source dimensions (D = dst pixels, N = source
 * pixels). Forward picks the window pixel holding the centre of source pixel sp:
 *   f(sp) = floor((sp + 0.5) * D / N)
 * Inverse maps a window pixel back to the source pixel whose span its centre
 * falls in:
 *   g(f)  = floor((f + 0.5) * N / D)
 * For D >= N >= 1 (scale >= 1) these are exact left-inverses -- g(f(sp)) == sp
 * for every sp -- because both round the *same* pixel-centre convention. (The
 * old code mixed centre sampling forward with top-left sampling back, which
 * dropped ~1/5 of the columns at a 1.25x scale.) All operands stay non-negative
 * so integer division is floor; no libm, no sub-pixel float drift. */
static int src_to_win(int sp, int dst_dim, int disp_dim)
{
    if (disp_dim <= 0 || dst_dim <= 0)
        return sp;
    return ((2 * sp + 1) * dst_dim) / (2 * disp_dim);
}

static int win_to_src(int f, int dst_dim, int disp_dim)
{
    if (dst_dim <= 0 || disp_dim <= 0)
        return f;
    if (f < 0)
        return -1; /* left/above the image: nearest edge after clamping */
    return ((2 * f + 1) * disp_dim) / (2 * dst_dim);
}

int realmrun_viewport_window_to_game(const realmrun_viewport *vp, int win_x, int win_y,
                                     int *out_game_x, int *out_game_y)
{
    int fx = win_x - vp->dst_x;
    int fy = win_y - vp->dst_y;

    int inside = fx >= 0 && fx < vp->dst_w && fy >= 0 && fy < vp->dst_h;

    int dw, dh;
    disp_dims(vp, &dw, &dh);

    /* Window pixel -> displayed-source pixel index (clamp into grid). */
    int spx = clampi(win_to_src(fx, vp->dst_w, dw), 0, dw - 1);
    int spy = clampi(win_to_src(fy, vp->dst_h, dh), 0, dh - 1);

    src_pixel_to_game(vp, spx, spy, out_game_x, out_game_y);
    *out_game_x = clampi(*out_game_x, 0, vp->game_w - 1);
    *out_game_y = clampi(*out_game_y, 0, vp->game_h - 1);
    return inside;
}

void realmrun_viewport_game_to_window(const realmrun_viewport *vp, int game_x, int game_y,
                                      int *out_win_x, int *out_win_y)
{
    int spx, spy;
    game_to_src_pixel(vp, game_x, game_y, &spx, &spy);

    int dw, dh;
    disp_dims(vp, &dw, &dh);

    /* Centre of that source pixel, so the round trip lands back on it. */
    *out_win_x = vp->dst_x + src_to_win(spx, vp->dst_w, dw);
    *out_win_y = vp->dst_y + src_to_win(spy, vp->dst_h, dh);
}
