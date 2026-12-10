/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_REDRAW_H
#define REALMRUN_REDRAW_H

/* Redraw policy + loop scheduler (docs/DECISIONS.md D-016, docs/ARCHITECTURE.md
 * "frame"/"video", docs/MASTER-PLAN.md T-M2-01). Pure C11, no SDL: the platform
 * layer (src/platform/sdl_loop.c) drives SDL_WaitEventTimeout from this state.
 *
 * Event-driven, no frame-rate cap. The loop blocks in SDL_WaitEventTimeout and
 * presents only on a visible change: input, a game state change, or a scheduled
 * game timer (animation tick etc.). Nothing is drawn while idle or hidden.
 *
 * This extends the minimal inline guard in src/core/frame_pacing.h (which the
 * decisions cite by name) with a dirty-rect accumulator, the game-timer wait
 * deadline and the counters behind `--stats`.
 *
 * Invariants (the T-M2-01 done-checks):
 *   - 0 presents while idle (no wake, nothing dirty);
 *   - at most one present per wake generation (runaway-loop safety limit);
 *   - no presents while the window is hidden/minimised (the change stays
 *     pending and is presented once the window is shown again);
 *   - the wait timeout is the time until the next game-timer deadline, or
 *     infinite (block forever) when no timer is armed.
 *
 * Usage per loop iteration:
 *   1. block in SDL_WaitEventTimeout(realmrun_redraw_wait_timeout_ms(...));
 *   2. realmrun_redraw_wake() once it returns (event or timer);
 *   3. feed events: set_hidden() on HIDDEN/MINIMIZED/SHOWN/RESTORED,
 *      mark_rect()/mark_all() for whatever the game changed;
 *   4. if realmrun_redraw_should_present(): take_region(); upload; present. */

#include <stdint.h>

/* Up to this many distinct dirty rects are tracked before they collapse into a
 * single bounding box. Small: uploads are cheap and a handful of rects covers
 * the cursor, a widget and a tooltip; the bounding-box fallback keeps the cost
 * bounded for scattered changes. */
#define REALMRUN_REDRAW_MAX_RECTS 8

/* Default game-timer cadence when no timer is configured (0 = no periodic
 * timer; the loop blocks forever when idle). The map/tactical view's shared
 * base timer cadence from S-M2-01 (docs/FORMATS.md §"Redraw timing (S-M2-01,
 * partial)") is REALMRUN_REDRAW_BASE_TIMER_MS (100 ms = 6 ticks at 60 Hz =
 * 10.0 Hz), driven on demand by src/core/map_scroll.h only while scrolling or
 * visible animations are active. */
#define REALMRUN_REDRAW_TIMER_UNSET   0u
#define REALMRUN_REDRAW_BASE_TIMER_MS 100u

typedef struct {
    int x, y, w, h;
} realmrun_rect;

typedef struct {
    /* Game framebuffer size, used only to clip dirty rects. 0 = no clipping
     * (rects are trusted as given). The game runs at 640x480 (D-008). */
    int fb_w, fb_h;
    /* Periodic game-timer cadence in ms (see REALMRUN_REDRAW_TIMER_UNSET). This
     * is a configurable placeholder for the unknown S-M2-01 cadence, never an
     * observed fact; the scheduler itself only ever works with absolute
     * deadlines handed to realmrun_redraw_arm_timer(). */
    uint32_t timer_period_ms;
} realmrun_redraw_config;

typedef struct {
    uint64_t wakes;          /* SDL_WaitEventTimeout returns + timer fires */
    uint64_t presents;       /* frames actually uploaded + presented */
    uint64_t frames_skipped; /* wake generations with a pending change that
                              * produced no present because the window was
                              * hidden/minimised */
} realmrun_redraw_stats;

typedef struct {
    int full;                                   /* 1 = upload the whole frame */
    int nrects;
    realmrun_rect rects[REALMRUN_REDRAW_MAX_RECTS];
} realmrun_redraw_region;

typedef struct {
    realmrun_redraw_config cfg;

    uint64_t generation;      /* bumped by each wake */
    uint64_t presented_gen;   /* generation of the last presented frame */
    uint64_t skipped_gen;     /* last generation already counted as skipped */
    int dirty;                /* a visible change is pending a present */
    int hidden;               /* window hidden/minimised */

    int timer_armed;          /* a game-timer deadline is scheduled */
    uint32_t timer_due_ms;    /* absolute SDL_GetTicks-style deadline */

    int full_dirty;
    int nrects;
    realmrun_rect rects[REALMRUN_REDRAW_MAX_RECTS];

    realmrun_redraw_stats stats;
} realmrun_redraw;

/* cfg may be NULL for all-default config (no clipping, no periodic timer). */
void realmrun_redraw_init(realmrun_redraw *s, const realmrun_redraw_config *cfg);

/* Record one wake (one per SDL_WaitEventTimeout return / timer fire). Bumps the
 * wake generation and the wakes counter; does not itself mark anything dirty. */
void realmrun_redraw_wake(realmrun_redraw *s);

/* Window shown/hidden (SDL_WINDOWEVENT_SHOWN/RESTORED vs HIDDEN/MINIMIZED, or a
 * focus-lost pause policy). While hidden nothing is presented and no visual
 * timer wakes the loop. */
void realmrun_redraw_set_hidden(realmrun_redraw *s, int hidden);

/* Mark the whole visible frame dirty (palette change, scene switch, or an
 * unspecified change). */
void realmrun_redraw_mark_all(realmrun_redraw *s);

/* Mark a sub-rectangle of the game framebuffer dirty. Empty rects are ignored;
 * if fb_w/fb_h are set the rect is clipped to them. Rects coalesce into at most
 * REALMRUN_REDRAW_MAX_RECTS; on overflow they collapse to their bounding box. */
void realmrun_redraw_mark_rect(realmrun_redraw *s, int x, int y, int w, int h);

/* Arm / disarm the next game-timer deadline (absolute SDL_GetTicks ms). */
void realmrun_redraw_arm_timer(realmrun_redraw *s, uint32_t due_ms);
void realmrun_redraw_disarm_timer(realmrun_redraw *s);

/* Convenience: arm the next tick at now_ms + cfg.timer_period_ms. Returns 1 if
 * armed, 0 if the cadence is unset (REALMRUN_REDRAW_TIMER_UNSET) so no periodic
 * timer exists — the caller then relies purely on events. */
int realmrun_redraw_arm_next_tick(realmrun_redraw *s, uint32_t now_ms);

/* 1 = present now. True at most once per wake generation; never while hidden;
 * never without a pending visible change. Clears the pending flag and advances
 * the generation guard; on a hidden skip, counts one frame_skipped per
 * generation and leaves the change pending. Call take_region() right after a
 * return of 1 to get the area to upload. */
int realmrun_redraw_should_present(realmrun_redraw *s);

/* Snapshot and reset the accumulated dirty region. Call immediately after
 * realmrun_redraw_should_present() returns 1. */
void realmrun_redraw_take_region(realmrun_redraw *s, realmrun_redraw_region *out);

/* Timeout for SDL_WaitEventTimeout: -1 = wait forever (block in SDL_WaitEvent,
 * zero CPU), else ms until the next armed game-timer deadline (0 if already
 * due). Wrap-safe for 32-bit SDL_GetTicks. Returns -1 while hidden. */
int32_t realmrun_redraw_wait_timeout_ms(const realmrun_redraw *s, uint32_t now_ms);

void realmrun_redraw_get_stats(const realmrun_redraw *s, realmrun_redraw_stats *out);

#endif
