/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_VIEWPORT_H
#define REALMRUN_VIEWPORT_H

/* Aspect-fit viewport + pointer mapping (docs/ARCHITECTURE.md "video",
 * docs/DECISIONS.md D-008/D-010/D-019, docs/MASTER-PLAN.md T-M2-01). Pure C11,
 * no SDL.
 *
 * The game renders a fixed 640x480 (D-008) indexed framebuffer. It is scaled to
 * the window with nearest filtering, letterboxed, keeping aspect ratio:
 *   - NEAREST: largest fractional scale that fits (the default, "2.5x = 1600x1200
 *     on the Claw");
 *   - INTEGER: largest whole-number multiple that fits, with a border ("2x =
 *     1280x960 + border"), never below 1x.
 * Any 90/180/270 rotation is supported (portrait panels, rotated handhelds).
 *
 * All input devices become pointer events in 640x480 game coordinates
 * (ARCHITECTURE "Input model"); window_to_game() is that transform, and
 * game_to_window() its inverse (e.g. to place the hardware cursor or for the
 * round-trip tests). No <math.h>/libm dependency: the maths stays in the
 * non-negative in-image range where truncation equals floor. */

typedef enum {
    REALMRUN_FIT_NEAREST = 0, /* fractional aspect-fit (default, D-010) */
    REALMRUN_FIT_INTEGER,    /* largest integer multiple that fits, >= 1 */
    REALMRUN_FIT_FILL,       /* SDL: stretch to fill the output */
    REALMRUN_FIT_LINEAR      /* SDL: fractional aspect-fit with linear filtering */
} realmrun_fit_mode;

/* Clockwise rotation applied to the game image for display. */
typedef enum {
    REALMRUN_ROT_0 = 0,
    REALMRUN_ROT_90,
    REALMRUN_ROT_180,
    REALMRUN_ROT_270
} realmrun_rotation;

typedef struct {
    int game_w, game_h;          /* source framebuffer (e.g. 640x480) */
    int win_w, win_h;            /* window / renderer output size */
    realmrun_fit_mode fit;
    realmrun_rotation rotation;
} realmrun_viewport_config;

typedef struct {
    int game_w, game_h;
    realmrun_rotation rotation;
    double scale;                /* game pixel -> window pixel */
    /* Destination rectangle in window coords: the on-screen (already rotated)
     * image, centred and letterboxed. For a 90/180/270 rotation dst_w/dst_h are
     * the rotated dimensions (dst_w scales game_h for 90/270). */
    int dst_x, dst_y, dst_w, dst_h;
} realmrun_viewport;

/* Compute the viewport from a config. Safe for degenerate sizes (clamps scale
 * to a positive value); win smaller than one game pixel still yields scale >0
 * (nearest) or 1 (integer). */
void realmrun_viewport_compute(const realmrun_viewport_config *cfg, realmrun_viewport *out);

/* Map a window-space point to game framebuffer pixel coords (clamped to
 * [0,game_w-1] x [0,game_h-1]). Returns 1 if the point lies inside the game
 * image, 0 if it is in the letterbox border (out coords are still clamped into
 * range so callers can fall back to the nearest edge pixel). */
int realmrun_viewport_window_to_game(const realmrun_viewport *vp, int win_x, int win_y,
                                     int *out_game_x, int *out_game_y);

/* Map a game pixel to its centre in window-space coords. Inverse of
 * window_to_game(): window_to_game(game_to_window(g)) == g for scale >= 1. */
void realmrun_viewport_game_to_window(const realmrun_viewport *vp, int game_x, int game_y,
                                      int *out_win_x, int *out_win_y);

#endif
