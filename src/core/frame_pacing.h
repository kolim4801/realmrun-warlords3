/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_FRAME_PACING_H
#define REALMRUN_FRAME_PACING_H

/* Redraw policy (docs/DECISIONS.md D-016): no frame-rate cap, event-driven only.
 * The loop blocks in SDL_WaitEvent / SDL_WaitEventTimeout and wakes only for
 * input, a state change, or a scheduled game timer (animation tick etc.,
 * cadence from spec S-M2-01). Nothing is drawn while idle or hidden. The cursor
 * is an SDL hardware cursor and never needs a redraw.
 *
 * Safety limit (not a rate cap): a frame is presented at most once per wake
 * generation, so a bug can never spin in a redraw loop without a new event,
 * change or timer. */

#include <stdint.h>

/* Every input event, state change or fired timer bumps the generation. */
typedef struct {
    uint64_t generation;     /* bumped by realmrun_redraw_wake() */
    uint64_t presented_gen;  /* generation of the last presented frame */
    int dirty;               /* something visible changed since last present */
} realmrun_redraw_state;

static inline void realmrun_redraw_init(realmrun_redraw_state *s)
{
    s->generation = 0;
    s->presented_gen = 0;
    s->dirty = 0;
}

/* Call for each wake source; visible_change != 0 marks the frame dirty. */
static inline void realmrun_redraw_wake(realmrun_redraw_state *s, int visible_change)
{
    s->generation++;
    if (visible_change)
        s->dirty = 1;
}

/* 1 = present now, 0 = skip. Never twice for the same generation, never while
 * hidden, never without a visible change. */
static inline int realmrun_redraw_should_present(realmrun_redraw_state *s, int hidden)
{
    if (hidden || !s->dirty || s->presented_gen == s->generation)
        return 0;
    s->presented_gen = s->generation;
    s->dirty = 0;
    return 1;
}

/* Timeout for SDL_WaitEventTimeout: -1 = wait forever (use SDL_WaitEvent, zero
 * CPU), else ms until the next scheduled game timer (0 if already due). While
 * hidden, timers that only drive visuals are not scheduled, so pass has_timer=0. */
static inline int32_t realmrun_wait_timeout_ms(int has_timer, uint32_t now_ms, uint32_t due_ms)
{
    if (!has_timer)
        return -1;
    int32_t d = (int32_t)(due_ms - now_ms); /* wrap-safe for SDL_GetTicks */
    return d > 0 ? d : 0;
}

#endif
