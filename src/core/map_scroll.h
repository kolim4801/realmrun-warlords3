/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_MAP_SCROLL_H
#define REALMRUN_MAP_SCROLL_H

/* Map timer cadence and tactical viewport scrolling (docs/FORMATS.md
 * §"Redraw timing (S-M2-01, partial)" and §"Original-look screens leftovers
 * (S-M3-02b)" §5, docs/DECISIONS.md D-016, docs/MASTER-PLAN.md T-M2-01).
 *
 * Pure C11, no SDL: drives the shared 100 ms base map timer (6 ticks at 60 Hz,
 * 10.0 Hz), animation timer multiples (sprite x2 = 200 ms, water x3 = 300 ms
 * 4-phase cycle = 1.2 s period, plus the 60 000 ms top-bar minute clock),
 * coalesced arrow-key scrolling (1 tile = 48 px per tap or key-repeat event),
 * and screen-edge scrolling with the per-100 ms pixel ramp (4 + 3*(k-1) px for
 * k = 1..15, capped at 1 tile = 48 px from k = 16 onward).
 *
 * All values come exclusively from docs/FORMATS.md; items marked (?) in
 * FORMATS are exposed as named fields in realmrun_map_scroll_config with the
 * FORMATS values as defaults (via realmrun_map_scroll_config_defaults).
 *
 * D-016 idle discipline:
 *   - 0 wakeups when idle with no animation due;
 *   - timer is only armed while scrolling (pending arrow-key steps or active
 *     edge-scroll band with window focused and not hidden) or while map
 *     animations / clock are visible;
 *   - when only slower animations (e.g. 300 ms water) are visible and no
 *     scroll is active, the timer arms directly for the next due animation
 *     tick rather than waking on intermediate 100 ms base slots. */

#include <stdint.h>

#include "map_render.h"
#include "redraw.h"
#include "scenario.h"

/* ------------------------------------------------------------------ */
/* S-M2-01 default constants (docs/FORMATS.md §"Redraw timing")       */
/* ------------------------------------------------------------------ */

/* Base map timer / scroll redraw tick: 100 ms (6 ticks at 60 Hz, 10.0 Hz) (?). */
#define REALMRUN_MAP_TIMER_BASE_MS          100u
#define REALMRUN_MAP_TIMER_BASE_TICKS_60HZ  6u

/* Animation multiples of the 100 ms base map timer (?). */
#define REALMRUN_MAP_SCROLL_MULT_DEFAULT    1u    /* x1 = 100 ms (6 ticks) */
#define REALMRUN_MAP_SPRITE_MULT_DEFAULT    2u    /* x2 = 200 ms (12 ticks, 5.0 Hz) (?) */
#define REALMRUN_MAP_WATER_MULT_DEFAULT     3u    /* x3 = 300 ms (18 ticks, 3.33 Hz) (?) */
#define REALMRUN_MAP_WATER_PHASES_DEFAULT   4u    /* 4-phase cycle = 1.2 s full period (?) */
#define REALMRUN_MAP_SPRITE_PHASES_DEFAULT  4u    /* (?) */

/* Top-bar clock update period: 60 000 ms (per-minute update). */
#define REALMRUN_MAP_CLOCK_PERIOD_MS        60000u

/* Tactical map geometry and tile step on the 640x480 screen (S-M2-01). */
#define REALMRUN_MAP_SCREEN_W_DEFAULT       640
#define REALMRUN_MAP_SCREEN_H_DEFAULT       480
#define REALMRUN_MAP_TACTICAL_X_DEFAULT     36
#define REALMRUN_MAP_TACTICAL_Y_DEFAULT     84
#define REALMRUN_MAP_TACTICAL_W_DEFAULT     456
#define REALMRUN_MAP_TACTICAL_H_DEFAULT     356
#define REALMRUN_MAP_TILE_PX_DEFAULT        48
#define REALMRUN_MAP_KEY_STEP_TILES_DEFAULT 1

/* Screen edge-scroll active bands on 640x480 (S-M2-01) (?):
 *   Left / Top:    0..1 px (width 2 px; does not trigger at >= 2 px)
 *   Right / Bottom: 0..7 px from outer edge (width 8 px: x in 632..639,
 *                   y in 472..479; does not trigger at >= 8 px from edge) */
#define REALMRUN_MAP_EDGE_LEFT_PX_DEFAULT   2
#define REALMRUN_MAP_EDGE_TOP_PX_DEFAULT    2
#define REALMRUN_MAP_EDGE_RIGHT_PX_DEFAULT  8
#define REALMRUN_MAP_EDGE_BOTTOM_PX_DEFAULT 8

/* Screen edge-scroll pixel ramp per 100 ms step (S-M2-01) (?):
 *   d_k = 4 + 3*(k - 1) px for k = 1..15 (4, 7, 10, ..., 46 px; sum 375 px),
 *   capped at 48 px (1 tile) for k >= 16 (480 px/s = 10 tiles/s ceiling). */
#define REALMRUN_MAP_RAMP_INIT_PX_DEFAULT   4
#define REALMRUN_MAP_RAMP_STEP_PX_DEFAULT   3
#define REALMRUN_MAP_RAMP_MAX_PX_DEFAULT    REALMRUN_MAP_TILE_PX_DEFAULT
#define REALMRUN_MAP_RAMP_STEPS_TO_CAP      15u   /* k = 1..15 ramp, k >= 16 capped */
#define REALMRUN_MAP_RAMP_SUM_15_PX         375   /* cumulative shift over k = 1..15 */

/* Minimap viewport indicator box on the 128x160 minimap at (497, 87) (?):
 *   8x7 px outline box moving by round(tiles * 25 / 32) minimap px (0.78125 px/tile). */
#define REALMRUN_MAP_MINIMAP_X_DEFAULT          497
#define REALMRUN_MAP_MINIMAP_Y_DEFAULT          87
#define REALMRUN_MAP_MINIMAP_W_DEFAULT          128
#define REALMRUN_MAP_MINIMAP_H_DEFAULT          160
#define REALMRUN_MAP_MINIMAP_BOX_W_DEFAULT      8
#define REALMRUN_MAP_MINIMAP_BOX_H_DEFAULT      7
#define REALMRUN_MAP_MINIMAP_SCALE_NUM_DEFAULT  25
#define REALMRUN_MAP_MINIMAP_SCALE_DEN_DEFAULT  32

/* Cardinal scroll directions for arrow-key taps and key-repeat events. */
typedef enum {
    REALMRUN_SCROLL_DIR_LEFT  = 0,
    REALMRUN_SCROLL_DIR_RIGHT = 1,
    REALMRUN_SCROLL_DIR_UP    = 2,
    REALMRUN_SCROLL_DIR_DOWN  = 3
} realmrun_scroll_dir;

/* Bitmask of active screen edge-scroll bands. */
typedef enum {
    REALMRUN_EDGE_NONE   = 0,
    REALMRUN_EDGE_LEFT   = 1 << 0,
    REALMRUN_EDGE_RIGHT  = 1 << 1,
    REALMRUN_EDGE_TOP    = 1 << 2,
    REALMRUN_EDGE_BOTTOM = 1 << 3
} realmrun_edge_band;

/* Configuration for realmrun_map_scroll. Zero-initialise and pass to
 * realmrun_map_scroll_init (or populate with realmrun_map_scroll_config_defaults
 * first and override individual (?) parameters). Every 0 numeric field falls
 * back to its S-M2-01 FORMATS default. */
typedef struct {
    /* Timing parameters (?): base timer in ms and integer multiples. */
    uint32_t base_timer_ms;    /* default: REALMRUN_MAP_TIMER_BASE_MS (100 ms) (?) */
    uint32_t sprite_mult;      /* default: REALMRUN_MAP_SPRITE_MULT_DEFAULT (2 => 200 ms) (?) */
    uint32_t water_mult;       /* default: REALMRUN_MAP_WATER_MULT_DEFAULT (3 => 300 ms) (?) */
    uint32_t water_phases;     /* default: REALMRUN_MAP_WATER_PHASES_DEFAULT (4 => 1.2 s) (?) */
    uint32_t sprite_phases;    /* default: REALMRUN_MAP_SPRITE_PHASES_DEFAULT (4) (?) */
    uint32_t clock_period_ms;  /* default: REALMRUN_MAP_CLOCK_PERIOD_MS (60 000 ms) */

    /* Tile step and screen geometry. */
    int tile_px;               /* default: REALMRUN_MAP_TILE_PX_DEFAULT (48 px) */
    int key_step_tiles;        /* default: REALMRUN_MAP_KEY_STEP_TILES_DEFAULT (1 tile) */
    int screen_w;              /* default: REALMRUN_MAP_SCREEN_W_DEFAULT (640) */
    int screen_h;              /* default: REALMRUN_MAP_SCREEN_H_DEFAULT (480) */
    int view_w_px;             /* default: REALMRUN_MAP_TACTICAL_W_DEFAULT (456) */
    int view_h_px;             /* default: REALMRUN_MAP_TACTICAL_H_DEFAULT (356) */

    /* Optional map dimensions for standalone bound clamping when `map` is NULL.
     * If map_w_px > 0 (or map_w_tiles > 0), scroll_x is clamped to
     * [0, max(0, map_w_px - view_w_px)], and similarly for Y. */
    long map_w_px;
    long map_h_px;
    int  map_w_tiles;
    int  map_h_tiles;

    /* Edge-scroll active band widths in game-screen pixels (?). */
    int edge_left_px;          /* default: REALMRUN_MAP_EDGE_LEFT_PX_DEFAULT (2 px: 0..1) (?) */
    int edge_top_px;           /* default: REALMRUN_MAP_EDGE_TOP_PX_DEFAULT (2 px: 0..1) (?) */
    int edge_right_px;         /* default: REALMRUN_MAP_EDGE_RIGHT_PX_DEFAULT (8 px: 0..7) (?) */
    int edge_bottom_px;        /* default: REALMRUN_MAP_EDGE_BOTTOM_PX_DEFAULT (8 px: 0..7) (?) */

    /* Edge-scroll per-100 ms pixel ramp parameters (?):
     * d_k = min(ramp_init_px + ramp_step_px * (k - 1), ramp_max_px). */
    int ramp_init_px;          /* default: REALMRUN_MAP_RAMP_INIT_PX_DEFAULT (4 px) (?) */
    int ramp_step_px;          /* default: REALMRUN_MAP_RAMP_STEP_PX_DEFAULT (3 px) (?) */
    int ramp_max_px;           /* default: REALMRUN_MAP_RAMP_MAX_PX_DEFAULT (48 px = 1 tile) (?) */

    /* Minimap viewport indicator parameters (?). */
    int minimap_scale_num;     /* default: REALMRUN_MAP_MINIMAP_SCALE_NUM_DEFAULT (25) (?) */
    int minimap_scale_den;     /* default: REALMRUN_MAP_MINIMAP_SCALE_DEN_DEFAULT (32) (?) */
    int minimap_box_w;         /* default: REALMRUN_MAP_MINIMAP_BOX_W_DEFAULT (8) (?) */
    int minimap_box_h;         /* default: REALMRUN_MAP_MINIMAP_BOX_H_DEFAULT (7) (?) */

    /* Policy flags marked (?) in S-M2-01. When have_policy_flags == 0, all
     * three default to 1 per FORMATS. Set have_policy_flags = 1 to override. */
    int have_policy_flags;
    int shared_base_timer;         /* default 1: shared 100 ms phase grid (?) */
    int sprite_anim_during_scroll; /* default 1: 200 ms sprite anim continues while scrolling (?) */
    int key_repeat_event_driven;   /* default 1: key repeat driven by event queue (?) */

    /* When 1 and `view` is non-NULL, arrow-key 1-tile steps use view->tile_px
     * (so zoomed map views still step by 1 tile at their current zoom). */
    int follow_view_tile_px;

    /* Optional borrowed hooks into the redraw scheduler and map viewport. */
    realmrun_redraw     *redraw; /* if non-NULL, timer arm/disarm + dirty rects sync here */
    realmrun_map_view   *view;   /* if non-NULL, scroll_x/scroll_y sync with view */
    const realmrun_map  *map;    /* if non-NULL, map->width/height provide clamping bounds */
} realmrun_map_scroll_config;

/* Outcome of one realmrun_map_scroll_tick() evaluation. */
typedef struct {
    int      changed;       /* 1 if viewport scrolled or any visible animation/clock stepped */
    int      scrolled;      /* 1 if scroll_x or scroll_y changed */
    int      dx_px;         /* actual clamped horizontal shift in pixels on this tick */
    int      dy_px;         /* actual clamped vertical shift in pixels on this tick */
    int      key_dx_px;     /* requested coalesced arrow-key X shift before clamping */
    int      key_dy_px;     /* requested coalesced arrow-key Y shift before clamping */
    int      edge_dx_px;    /* requested edge-scroll ramp X shift before clamping */
    int      edge_dy_px;    /* requested edge-scroll ramp Y shift before clamping */
    unsigned ramp_step;     /* edge-scroll step index k used on this tick (0 if none) */
    unsigned water_steps;   /* number of 300 ms water animation steps advanced */
    unsigned sprite_steps;  /* number of 200 ms sprite animation steps advanced */
    unsigned clock_steps;   /* number of 60 000 ms clock steps advanced */
    unsigned water_phase;   /* current water phase (0 .. water_phases-1) after tick */
    unsigned sprite_phase;  /* current sprite phase (0 .. sprite_phases-1) after tick */
} realmrun_map_scroll_tick_result;

/* Stateful map timer + scroll controller. */
typedef struct {
    realmrun_map_scroll_config cfg;

    /* Viewport top-left in map pixels (clamped to map bounds). */
    long scroll_x;
    long scroll_y;
    int  has_upper_bounds;

    /* Coalesced arrow-key tile steps queued for the next 100 ms redraw slot. */
    int pending_key_tiles_x;
    int pending_key_tiles_y;

    /* Screen edge-scroll state. */
    unsigned edge_band;     /* bitmask of realmrun_edge_band */
    int      edge_dx;       /* -1, 0, +1 */
    int      edge_dy;       /* -1, 0, +1 */
    unsigned ramp_step;     /* k: 0 when outside band, 1..15 ramping, >=16 capped */
    int      pointer_x;
    int      pointer_y;
    int      pointer_inside;

    /* Window state: edge scrolling is disabled and ramp reset when unfocused or hidden. */
    int focused;
    int hidden;

    /* Visibility flags for periodic map animations (item4: no wakeups when idle
     * with no animation due). */
    int water_anim_visible;
    int sprite_anim_visible;
    int clock_visible;

    /* Animation phases and shared base timer tracking. */
    unsigned water_phase;
    unsigned sprite_phase;
    uint64_t clock_minutes;

    uint32_t origin_ms;                /* shared base-timer phase anchor */
    uint32_t scroll_origin_ms;         /* separate scroll anchor only when shared_base_timer == 0 */
    uint32_t last_now_ms;              /* last monotonic 32-bit timestamp observed */
    uint64_t elapsed_ms;               /* monotonic 64-bit elapsed ms from origin_ms */
    uint64_t scroll_origin_elapsed_ms; /* elapsed_ms anchor for key scroll when shared_base_timer == 0 */
    uint64_t edge_origin_elapsed_ms;   /* elapsed_ms anchor for edge ramp when shared_base_timer == 0 */
    uint64_t last_clock_elapsed_ms;    /* elapsed_ms anchor for top-bar minute clock */
    uint64_t last_slot;                /* last processed 100 ms animation slot index from origin_ms */
    uint64_t last_water_slot;          /* last processed 100 ms water animation slot index */
    uint64_t last_sprite_slot;         /* last processed 100 ms sprite animation slot index */
    uint64_t last_scroll_slot;         /* last processed 100 ms key-scroll slot index */
    uint64_t last_edge_slot;           /* last processed 100 ms edge-ramp slot index */
    uint32_t last_clock_ms;

    int      timer_armed;
    uint32_t timer_due_ms;
} realmrun_map_scroll;

/* Populate `cfg` with all S-M2-01 defaults from docs/FORMATS.md. */
void realmrun_map_scroll_config_defaults(realmrun_map_scroll_config *cfg);

/* Initialise `ms` with `cfg` (NULL => all FORMATS defaults) anchored at `now_ms`.
 * Starts focused = 1, hidden = 0, no animations visible, not scrolling, and
 * timer disarmed (0 wakeups while idle). */
void realmrun_map_scroll_init(realmrun_map_scroll *ms,
                              const realmrun_map_scroll_config *cfg,
                              uint32_t now_ms);

/* Configure or update map/viewport pixel bounds for clamping. Pass map_w_px <= 0
 * and map_h_px <= 0 (with cfg.map == NULL) to leave upper bounds unconstrained
 * while still clamping scroll_x >= 0, scroll_y >= 0. Clamps current position. */
void realmrun_map_scroll_set_bounds(realmrun_map_scroll *ms,
                                    long map_w_px, long map_h_px,
                                    int view_w_px, int view_h_px);

/* Set or clamp the current scroll position in map pixels. */
void realmrun_map_scroll_set_pos(realmrun_map_scroll *ms, long scroll_x, long scroll_y);

/* Pure helper: compute the edge-scroll pixel shift d_k for 1-based step `k`
 * (k = 0 => 0 px; k = 1..15 => 4 + 3*(k-1) px; k >= 16 => 48 px by default). */
int realmrun_map_scroll_ramp_px(const realmrun_map_scroll_config *cfg, unsigned k);

/* Pure helper: test whether screen coordinates (x, y) lie inside any edge-scroll
 * active band. Returns a bitmask of realmrun_edge_band and writes (-1, 0, +1)
 * direction signs to `out_dx` and `out_dy` (if non-NULL). Points outside
 * [0, screen_w) x [0, screen_h) return REALMRUN_EDGE_NONE. */
unsigned realmrun_map_scroll_edge_test(const realmrun_map_scroll_config *cfg,
                                       int x, int y,
                                       int *out_dx, int *out_dy);

/* Queue one arrow-key tap (1 tile) or key event (tap when is_repeat == 0,
 * repeat when is_repeat != 0). Multiple taps/repeats within the same 100 ms
 * redraw slot coalesce into a single multi-tile jump on the next 100 ms tick
 * with no acceleration over hold duration. Arms the 100 ms timer if needed. */
void realmrun_map_scroll_key_tap(realmrun_map_scroll *ms,
                                 realmrun_scroll_dir dir,
                                 uint32_t now_ms);
void realmrun_map_scroll_key_repeat(realmrun_map_scroll *ms,
                                    realmrun_scroll_dir dir,
                                    uint32_t now_ms);
void realmrun_map_scroll_key_event(realmrun_map_scroll *ms,
                                   realmrun_scroll_dir dir,
                                   int is_repeat,
                                   uint32_t now_ms);

/* Update pointer position in game-screen coordinates (e.g. 640x480). Entering
 * an edge band while focused and not hidden arms the 100 ms timer; leaving the
 * band (or switching to a different band) resets ramp_step to 0. */
void realmrun_map_scroll_pointer_move(realmrun_map_scroll *ms,
                                      int x, int y,
                                      uint32_t now_ms);

/* Notify that the pointer left the window/game surface: clears the active edge
 * band, resets ramp_step to 0, and disarms the timer if nothing else is due. */
void realmrun_map_scroll_pointer_leave(realmrun_map_scroll *ms, uint32_t now_ms);

/* Cancel any active edge-scroll band/ramp and clear any queued arrow-key tile
 * steps (e.g. when map input becomes blocked by a turn hand-over banner, modal,
 * pause, or defeat, or when a turn ends), syncing scroll position from
 * `cfg.view` if attached and updating the timer. */
void realmrun_map_scroll_cancel(realmrun_map_scroll *ms, uint32_t now_ms);

/* Window focus / hidden state changes. When unfocused (focused == 0) or hidden
 * (hidden != 0), edge scrolling is disabled and ramp_step resets to 0. While
 * hidden, no timer wakeups are scheduled. */
void realmrun_map_scroll_set_focused(realmrun_map_scroll *ms,
                                     int focused,
                                     uint32_t now_ms);
void realmrun_map_scroll_set_hidden(realmrun_map_scroll *ms,
                                    int hidden,
                                    uint32_t now_ms);

/* Set whether water tiles (300 ms = x3), animated on-map sprites (200 ms = x2),
 * or the top-bar minute clock (60 000 ms) are currently visible on screen.
 * When none are visible and no scroll is active, the timer is disarmed so the
 * event loop blocks indefinitely with 0 wakeups (D-016). */
void realmrun_map_scroll_set_animations_visible(realmrun_map_scroll *ms,
                                                int water_visible,
                                                int sprite_visible,
                                                uint32_t now_ms);
void realmrun_map_scroll_set_clock_visible(realmrun_map_scroll *ms,
                                           int clock_visible,
                                           uint32_t now_ms);

/* Advance the map timer state up to `now_ms`. Executes any due 100 ms scroll
 * step (coalesced arrow-key tiles + edge-scroll ramp step) and any due
 * animation multiples (200 ms sprite, 300 ms water, 60 000 ms clock), clamps
 * scroll coordinates to map bounds, marks `cfg.redraw` dirty only when a
 * visible change actually occurred, and re-arms or disarms the next deadline.
 * Returns 1 if a visible change occurred (`out->changed == 1`), else 0. */
int realmrun_map_scroll_tick(realmrun_map_scroll *ms,
                             uint32_t now_ms,
                             realmrun_map_scroll_tick_result *out);

/* 1 if a timer deadline is currently armed (scrolling or visible animation),
 * 0 when idle (no wakeups). Writes the absolute deadline to *out_due_ms if
 * non-NULL and armed. */
int realmrun_map_scroll_timer_armed(const realmrun_map_scroll *ms,
                                    uint32_t *out_due_ms);

/* Timeout in ms for SDL_WaitEventTimeout: -1 when disarmed or hidden (block
 * forever, 0 wakeups), else >= 0 ms until the next due timer tick. */
int32_t realmrun_map_scroll_wait_timeout_ms(const realmrun_map_scroll *ms,
                                            uint32_t now_ms);

/* Compute the minimap viewport outline box offset (in minimap pixels relative
 * to the minimap's top-left) and size (8x7 px default) for the current scroll
 * position using S-M2-01's round(tiles * 25 / 32) scale. */
void realmrun_map_scroll_minimap_box(const realmrun_map_scroll *ms,
                                     int *out_x, int *out_y,
                                     int *out_w, int *out_h);

#endif /* REALMRUN_MAP_SCROLL_H */
