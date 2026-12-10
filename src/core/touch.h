/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_TOUCH_H
#define REALMRUN_TOUCH_H

#include <stdint.h>

/* Touch gesture recogniser (T-M2-02), pure C11, no SDL.
 *
 * Fed the three raw touch events (finger down / move / up), each carrying a
 * finger id, a normalised position (0..1, as SDL_FINGER* reports) and a
 * timestamp in milliseconds, it emits higher-level actions:
 *   - tap               -> left click            (docs/settings-inventory.md §Touch)
 *   - long press (hold) -> right click           (ARCHITECTURE: >=500 ms, <10 px)
 *   - two-finger tap    -> right click
 *   - drag begin/move/end -> map pan / UI left-drag
 *   - pinch begin/move/end -> optional zoom (sign: + = fingers spread = zoom in)
 *   - double tap        -> see note below
 *   - cancel            -> a pending one-finger gesture was abandoned because a
 *                          second finger landed
 *
 * The recogniser keeps NO timers of its own (docs/DECISIONS.md D-016,
 * event-driven): the caller passes `now_ms` with every event, asks
 * realmrun_touch_next_deadline() for the next time it must be ticked (the only
 * time-driven gesture is the long press) and calls realmrun_touch_tick() when
 * that deadline is reached or on the next event. The deadline plugs straight
 * into src/core/frame_pacing.h (realmrun_wait_timeout_ms).
 *
 * Positions in actions are normalised (0..1); centroid for two-finger actions.
 * Thresholds that are distances are expressed in game pixels and converted from
 * the normalised delta through the reference resolution in the config, so the
 * recogniser is resolution/rotation independent (ARCHITECTURE Input model).
 *
 * NOTE (double tap): settings-inventory.md §Touch documents tap / long press /
 * two-finger tap / drag / pinch but NOT a double tap, while the task fixes a
 * configurable `double_tap_ms` threshold. A TAP is therefore emitted
 * immediately on every qualifying release (zero latency for the documented
 * left-click), and when a second tap follows within `double_tap_ms` and within
 * slop a DOUBLE_TAP is emitted *in addition* to that second TAP. The game-side
 * meaning of a double tap is an open question (see HANDOFF-LOG).
 *
 * NOTE (on-screen keyboard): no touch gesture for the on-screen keyboard is
 * documented (it is a controller button, settings-inventory §Controller), so
 * none is recognised here. Open question in HANDOFF-LOG if one is ever spec'd. */

typedef enum {
    REALMRUN_TOUCH_NONE = 0,
    REALMRUN_TOUCH_TAP,              /* left click at (x,y) */
    REALMRUN_TOUCH_DOUBLE_TAP,       /* follows a second TAP within double_tap_ms */
    REALMRUN_TOUCH_LONG_PRESS,       /* right click at (x,y), finger still down */
    REALMRUN_TOUCH_TWO_FINGER_TAP,   /* right click at centroid (x,y) */
    REALMRUN_TOUCH_DRAG_BEGIN,       /* (x,y) = start */
    REALMRUN_TOUCH_DRAG_MOVE,        /* (x,y) = current; (dx,dy) = delta since last */
    REALMRUN_TOUCH_DRAG_END,         /* (x,y) = release / last position */
    REALMRUN_TOUCH_PINCH_BEGIN,      /* (x,y) = centroid */
    REALMRUN_TOUCH_PINCH_MOVE,       /* (x,y) = centroid; pinch_delta signed px */
    REALMRUN_TOUCH_PINCH_END,        /* (x,y) = centroid */
    REALMRUN_TOUCH_CANCEL,           /* pending 1-finger gesture dropped (2nd finger) */
} realmrun_touch_action_kind;

typedef struct {
    realmrun_touch_action_kind kind;
    float x, y;          /* normalised 0..1 (centroid for two-finger actions) */
    float dx, dy;        /* DRAG_MOVE: normalised delta since the previous move */
    float pinch_delta;   /* PINCH_*: inter-finger distance change in px since the
                          * previous pinch sample; + = fingers spread (zoom in),
                          * - = fingers pinch together (zoom out) */
} realmrun_touch_action;

typedef struct {
    float slop_px;           /* movement below this (game px) is not a drag/pinch; default 10 */
    uint32_t long_press_ms;  /* finger held still this long -> long press; default 500 */
    uint32_t double_tap_ms;  /* gap below which a 2nd tap is a double tap; default 300 */
    float ref_width;         /* reference resolution for px<->normalised; default 640 */
    float ref_height;        /* default 480 */
} realmrun_touch_config;

/* Internal finger slot. Not part of the API contract; exposed only so callers
 * can stack-allocate the state. */
typedef struct {
    int active;
    int64_t id;
    float x, y;      /* current normalised position */
    float x0, y0;    /* position at finger-down */
    uint32_t t_down;
} realmrun_touch_finger;

typedef enum {
    REALMRUN_TOUCH_PHASE_IDLE = 0,
    REALMRUN_TOUCH_PHASE_DOWN,       /* one finger, candidate tap/long-press/drag */
    REALMRUN_TOUCH_PHASE_DRAG,
    REALMRUN_TOUCH_PHASE_LONGPRESS,  /* long press fired, waiting for release */
    REALMRUN_TOUCH_PHASE_TWO,        /* two fingers, candidate two-finger-tap/pinch */
    REALMRUN_TOUCH_PHASE_PINCH,
    REALMRUN_TOUCH_PHASE_DEAD,       /* gesture consumed, ignore until all fingers up */
} realmrun_touch_phase;

typedef struct {
    realmrun_touch_config cfg;
    realmrun_touch_phase phase;
    realmrun_touch_finger f[2];      /* f[0] = primary, f[1] = secondary */
    float pinch_prev;                /* last sampled inter-finger distance (px) */
    /* double-tap memory */
    int have_last_tap;
    uint32_t last_tap_ms;
    float last_tap_x, last_tap_y;
} realmrun_touch_state;

/* Fill cfg with the defaults (slop 10 px, long press 500 ms, double tap 300 ms,
 * reference 640x480 from settings-inventory / ARCHITECTURE). */
void realmrun_touch_config_default(realmrun_touch_config *cfg);

/* Reset the recogniser. cfg is copied; pass NULL to use the defaults. */
void realmrun_touch_init(realmrun_touch_state *st, const realmrun_touch_config *cfg);

/* Feed one raw event. Actions are written into out[0..max-1]; the return value
 * is the number written (0..max). `out` may be NULL only if max == 0. */
int realmrun_touch_finger_down(realmrun_touch_state *st, int64_t id, float x, float y,
                               uint32_t now_ms, realmrun_touch_action *out, int max);
int realmrun_touch_finger_move(realmrun_touch_state *st, int64_t id, float x, float y,
                               uint32_t now_ms, realmrun_touch_action *out, int max);
int realmrun_touch_finger_up(realmrun_touch_state *st, int64_t id, float x, float y,
                             uint32_t now_ms, realmrun_touch_action *out, int max);

/* 1 and *out_due_ms set if the recogniser must be ticked at an absolute time
 * (the long-press deadline); 0 if it is idle and can block forever
 * (realmrun_wait_timeout_ms with has_timer = 0). */
int realmrun_touch_next_deadline(const realmrun_touch_state *st, uint32_t *out_due_ms);

/* Advance time to now_ms, firing any deadline-driven gesture (long press).
 * Safe to call at any time; returns the number of actions written. */
int realmrun_touch_tick(realmrun_touch_state *st, uint32_t now_ms,
                        realmrun_touch_action *out, int max);

#endif
