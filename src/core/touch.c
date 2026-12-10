/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "touch.h"

#include <math.h>
#include <string.h>

void realmrun_touch_config_default(realmrun_touch_config *cfg)
{
    /* slop 10 px + long press 500 ms: ARCHITECTURE Input model ("long press
     * >=500 ms, <10 px move"). double_tap_ms: not documented in
     * settings-inventory, 300 ms is the conventional value (flagged in
     * HANDOFF-LOG). Reference 640x480: the game's fixed render size. */
    cfg->slop_px = 10.0f;
    cfg->long_press_ms = 500;
    cfg->double_tap_ms = 300;
    cfg->ref_width = 640.0f;
    cfg->ref_height = 480.0f;
}

void realmrun_touch_init(realmrun_touch_state *st, const realmrun_touch_config *cfg)
{
    memset(st, 0, sizeof(*st));
    if (cfg)
        st->cfg = *cfg;
    else
        realmrun_touch_config_default(&st->cfg);
    st->phase = REALMRUN_TOUCH_PHASE_IDLE;
}

/* --- small helpers ------------------------------------------------------- */

static float dist_px(const realmrun_touch_state *st, float ax, float ay, float bx, float by)
{
    float dx = (bx - ax) * st->cfg.ref_width;
    float dy = (by - ay) * st->cfg.ref_height;
    return sqrtf(dx * dx + dy * dy);
}

static float finger_dist_px(const realmrun_touch_state *st)
{
    return dist_px(st, st->f[0].x, st->f[0].y, st->f[1].x, st->f[1].y);
}

static void centroid(const realmrun_touch_state *st, float *cx, float *cy)
{
    *cx = (st->f[0].x + st->f[1].x) * 0.5f;
    *cy = (st->f[0].y + st->f[1].y) * 0.5f;
}

static realmrun_touch_action *emit(realmrun_touch_action *out, int max, int *n,
                                   realmrun_touch_action_kind kind)
{
    if (*n >= max)
        return NULL; /* caller-provided buffer full; drop (never overrun) */
    realmrun_touch_action *a = &out[*n];
    memset(a, 0, sizeof(*a));
    a->kind = kind;
    (*n)++;
    return a;
}

/* Index of the tracked slot holding `id`, or -1. */
static int find_finger(const realmrun_touch_state *st, int64_t id)
{
    for (int i = 0; i < 2; i++)
        if (st->f[i].active && st->f[i].id == id)
            return i;
    return -1;
}

static void clear_all_fingers(realmrun_touch_state *st)
{
    st->f[0].active = 0;
    st->f[1].active = 0;
}

/* --- events -------------------------------------------------------------- */

int realmrun_touch_finger_down(realmrun_touch_state *st, int64_t id, float x, float y,
                               uint32_t now_ms, realmrun_touch_action *out, int max)
{
    int n = 0;

    switch (st->phase) {
    case REALMRUN_TOUCH_PHASE_IDLE:
        /* First finger: begin the one-finger candidate. Slot 0 is free after
         * every all-up (clear_all_fingers), so an id reused from a prior
         * gesture lands cleanly. */
        st->f[0].active = 1;
        st->f[0].id = id;
        st->f[0].x = st->f[0].x0 = x;
        st->f[0].y = st->f[0].y0 = y;
        st->f[0].t_down = now_ms;
        st->phase = REALMRUN_TOUCH_PHASE_DOWN;
        break;

    case REALMRUN_TOUCH_PHASE_DOWN:
    case REALMRUN_TOUCH_PHASE_DRAG: {
        /* Second finger lands: the one-finger gesture is cancelled. A drag in
         * progress is finalised with DRAG_END; a pending tap/long-press is
         * dropped with CANCEL. Then enter the two-finger candidate. */
        realmrun_touch_action *a;
        if (st->phase == REALMRUN_TOUCH_PHASE_DRAG) {
            a = emit(out, max, &n, REALMRUN_TOUCH_DRAG_END);
            if (a) { a->x = st->f[0].x; a->y = st->f[0].y; }
        } else {
            emit(out, max, &n, REALMRUN_TOUCH_CANCEL);
        }
        st->f[1].active = 1;
        st->f[1].id = id;
        st->f[1].x = st->f[1].x0 = x;
        st->f[1].y = st->f[1].y0 = y;
        st->f[1].t_down = now_ms;
        st->pinch_prev = finger_dist_px(st);
        st->phase = REALMRUN_TOUCH_PHASE_TWO;
        st->have_last_tap = 0; /* a cancelled tap cannot seed a double tap */
        break;
    }

    case REALMRUN_TOUCH_PHASE_LONGPRESS:
    case REALMRUN_TOUCH_PHASE_TWO:
    case REALMRUN_TOUCH_PHASE_PINCH:
    case REALMRUN_TOUCH_PHASE_DEAD:
        /* A third (or post-long-press) finger: we track at most two. Ignore it;
         * the active gesture keeps running until its fingers lift. */
        break;
    }

    return n;
}

int realmrun_touch_finger_move(realmrun_touch_state *st, int64_t id, float x, float y,
                               uint32_t now_ms, realmrun_touch_action *out, int max)
{
    int n = 0;
    int idx = find_finger(st, id);
    (void)now_ms;
    if (idx < 0)
        return 0; /* untracked finger (e.g. the ignored 3rd) */

    float px = st->f[idx].x, py = st->f[idx].y; /* previous position */
    st->f[idx].x = x;
    st->f[idx].y = y;

    switch (st->phase) {
    case REALMRUN_TOUCH_PHASE_DOWN:
        if (dist_px(st, st->f[0].x0, st->f[0].y0, x, y) > st->cfg.slop_px) {
            /* Crossed the slop radius -> promote to a drag. */
            realmrun_touch_action *a = emit(out, max, &n, REALMRUN_TOUCH_DRAG_BEGIN);
            if (a) { a->x = st->f[0].x0; a->y = st->f[0].y0; }
            a = emit(out, max, &n, REALMRUN_TOUCH_DRAG_MOVE);
            if (a) {
                a->x = x; a->y = y;
                a->dx = x - st->f[0].x0; a->dy = y - st->f[0].y0;
            }
            st->phase = REALMRUN_TOUCH_PHASE_DRAG;
        }
        break;

    case REALMRUN_TOUCH_PHASE_DRAG: {
        realmrun_touch_action *a = emit(out, max, &n, REALMRUN_TOUCH_DRAG_MOVE);
        if (a) {
            a->x = x; a->y = y;
            a->dx = x - px; a->dy = y - py;
        }
        break;
    }

    case REALMRUN_TOUCH_PHASE_TWO: {
        float d = finger_dist_px(st);
        if (fabsf(d - st->pinch_prev) > st->cfg.slop_px) {
            /* Inter-finger distance changed enough -> pinch. */
            float cx, cy;
            centroid(st, &cx, &cy);
            realmrun_touch_action *a = emit(out, max, &n, REALMRUN_TOUCH_PINCH_BEGIN);
            if (a) { a->x = cx; a->y = cy; }
            a = emit(out, max, &n, REALMRUN_TOUCH_PINCH_MOVE);
            if (a) { a->x = cx; a->y = cy; a->pinch_delta = d - st->pinch_prev; }
            st->pinch_prev = d;
            st->phase = REALMRUN_TOUCH_PHASE_PINCH;
        }
        break;
    }

    case REALMRUN_TOUCH_PHASE_PINCH: {
        float d = finger_dist_px(st);
        float cx, cy;
        centroid(st, &cx, &cy);
        realmrun_touch_action *a = emit(out, max, &n, REALMRUN_TOUCH_PINCH_MOVE);
        if (a) { a->x = cx; a->y = cy; a->pinch_delta = d - st->pinch_prev; }
        st->pinch_prev = d;
        break;
    }

    case REALMRUN_TOUCH_PHASE_LONGPRESS:
    case REALMRUN_TOUCH_PHASE_DEAD:
    case REALMRUN_TOUCH_PHASE_IDLE:
        /* Movement after the gesture is decided (or none pending) is ignored. */
        break;
    }

    return n;
}

/* Did this finger stay inside the slop radius since it went down? */
static int within_slop(const realmrun_touch_state *st, int idx)
{
    return dist_px(st, st->f[idx].x0, st->f[idx].y0, st->f[idx].x, st->f[idx].y)
           <= st->cfg.slop_px;
}

int realmrun_touch_finger_up(realmrun_touch_state *st, int64_t id, float x, float y,
                             uint32_t now_ms, realmrun_touch_action *out, int max)
{
    int n = 0;
    int idx = find_finger(st, id);
    if (idx < 0)
        return 0; /* untracked finger lifting: nothing to do */

    st->f[idx].x = x;
    st->f[idx].y = y;

    switch (st->phase) {
    case REALMRUN_TOUCH_PHASE_DOWN:
        /* Released within slop and before the long-press deadline -> tap. */
        if (within_slop(st, 0) && (uint32_t)(now_ms - st->f[0].t_down) < st->cfg.long_press_ms) {
            realmrun_touch_action *a = emit(out, max, &n, REALMRUN_TOUCH_TAP);
            if (a) { a->x = x; a->y = y; }
            /* A second tap close in time and space -> also a double tap. */
            if (st->have_last_tap &&
                (uint32_t)(now_ms - st->last_tap_ms) <= st->cfg.double_tap_ms &&
                dist_px(st, st->last_tap_x, st->last_tap_y, x, y) <= st->cfg.slop_px) {
                a = emit(out, max, &n, REALMRUN_TOUCH_DOUBLE_TAP);
                if (a) { a->x = x; a->y = y; }
                st->have_last_tap = 0; /* consumed; a 3rd tap starts fresh */
            } else {
                st->have_last_tap = 1;
                st->last_tap_ms = now_ms;
                st->last_tap_x = x;
                st->last_tap_y = y;
            }
        } else {
            st->have_last_tap = 0;
        }
        clear_all_fingers(st);
        st->phase = REALMRUN_TOUCH_PHASE_IDLE;
        break;

    case REALMRUN_TOUCH_PHASE_DRAG: {
        realmrun_touch_action *a = emit(out, max, &n, REALMRUN_TOUCH_DRAG_END);
        if (a) { a->x = x; a->y = y; }
        st->have_last_tap = 0;
        clear_all_fingers(st);
        st->phase = REALMRUN_TOUCH_PHASE_IDLE;
        break;
    }

    case REALMRUN_TOUCH_PHASE_LONGPRESS:
        /* Long press already fired on its deadline; the release just ends it. */
        clear_all_fingers(st);
        st->phase = REALMRUN_TOUCH_PHASE_IDLE;
        break;

    case REALMRUN_TOUCH_PHASE_TWO: {
        /* First of the two fingers lifts. If neither moved beyond slop and the
         * pair was down briefly, it is a two-finger tap (right click). Either
         * way the remaining finger is consumed, not restarted as a new
         * one-finger gesture (DEAD until all up). */
        uint32_t down0 = st->f[0].t_down, down1 = st->f[1].t_down;
        uint32_t first_down = down0 < down1 ? down0 : down1;
        if (within_slop(st, 0) && within_slop(st, 1) &&
            (uint32_t)(now_ms - first_down) < st->cfg.long_press_ms) {
            float cx, cy;
            centroid(st, &cx, &cy);
            realmrun_touch_action *a = emit(out, max, &n, REALMRUN_TOUCH_TWO_FINGER_TAP);
            if (a) { a->x = cx; a->y = cy; }
        }
        st->f[idx].active = 0;
        st->phase = (st->f[0].active || st->f[1].active) ? REALMRUN_TOUCH_PHASE_DEAD
                                                         : REALMRUN_TOUCH_PHASE_IDLE;
        if (st->phase == REALMRUN_TOUCH_PHASE_IDLE)
            clear_all_fingers(st);
        break;
    }

    case REALMRUN_TOUCH_PHASE_PINCH: {
        float cx, cy;
        centroid(st, &cx, &cy);
        realmrun_touch_action *a = emit(out, max, &n, REALMRUN_TOUCH_PINCH_END);
        if (a) { a->x = cx; a->y = cy; }
        st->f[idx].active = 0;
        st->phase = (st->f[0].active || st->f[1].active) ? REALMRUN_TOUCH_PHASE_DEAD
                                                         : REALMRUN_TOUCH_PHASE_IDLE;
        if (st->phase == REALMRUN_TOUCH_PHASE_IDLE)
            clear_all_fingers(st);
        break;
    }

    case REALMRUN_TOUCH_PHASE_DEAD:
        /* Remaining finger(s) of a consumed gesture lifting. */
        st->f[idx].active = 0;
        if (!st->f[0].active && !st->f[1].active) {
            clear_all_fingers(st);
            st->phase = REALMRUN_TOUCH_PHASE_IDLE;
        }
        break;

    case REALMRUN_TOUCH_PHASE_IDLE:
        break;
    }

    return n;
}

int realmrun_touch_next_deadline(const realmrun_touch_state *st, uint32_t *out_due_ms)
{
    /* The long press is the only time-driven gesture: due once the single
     * candidate finger has been down for long_press_ms. */
    if (st->phase == REALMRUN_TOUCH_PHASE_DOWN) {
        if (out_due_ms)
            *out_due_ms = st->f[0].t_down + st->cfg.long_press_ms;
        return 1;
    }
    return 0;
}

int realmrun_touch_tick(realmrun_touch_state *st, uint32_t now_ms,
                        realmrun_touch_action *out, int max)
{
    int n = 0;
    if (st->phase == REALMRUN_TOUCH_PHASE_DOWN &&
        (uint32_t)(now_ms - st->f[0].t_down) >= st->cfg.long_press_ms &&
        within_slop(st, 0)) {
        realmrun_touch_action *a = emit(out, max, &n, REALMRUN_TOUCH_LONG_PRESS);
        if (a) { a->x = st->f[0].x; a->y = st->f[0].y; }
        st->have_last_tap = 0; /* a long press is not a tap */
        st->phase = REALMRUN_TOUCH_PHASE_LONGPRESS;
    }
    return n;
}
