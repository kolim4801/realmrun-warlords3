/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "test_util.h"

#include <math.h>

#include "../src/core/touch.h"

/* Reference 640x480 (the default): slop 10 px. In normalised units 10 px is
 * 10/640 = 0.015625 horizontally, 10/480 = 0.02083 vertically. Test moves use
 * clearly-above (>=0.05) or clearly-below (<=0.005) deltas so float fuzz near
 * the boundary never flips a result. */

#define MAXACT 8

static int find_kind(const realmrun_touch_action *a, int n, realmrun_touch_action_kind k)
{
    for (int i = 0; i < n; i++)
        if (a[i].kind == k)
            return i;
    return -1;
}

static int has_kind(const realmrun_touch_action *a, int n, realmrun_touch_action_kind k)
{
    return find_kind(a, n, k) >= 0;
}

static int approx(float a, float b) { return fabsf(a - b) < 1e-3f; }

static void test_tap(void)
{
    realmrun_touch_state st;
    realmrun_touch_action out[MAXACT];
    realmrun_touch_init(&st, NULL);

    int n = realmrun_touch_finger_down(&st, 1, 0.5f, 0.5f, 0, out, MAXACT);
    CHECK(n == 0);
    n = realmrun_touch_finger_up(&st, 1, 0.5f, 0.5f, 100, out, MAXACT);
    CHECK(n == 1);
    CHECK(has_kind(out, n, REALMRUN_TOUCH_TAP));
    int i = find_kind(out, n, REALMRUN_TOUCH_TAP);
    CHECK(approx(out[i].x, 0.5f) && approx(out[i].y, 0.5f));
    /* back to idle */
    CHECK(realmrun_touch_next_deadline(&st, NULL) == 0);
}

static void test_slop_jitter(void)
{
    /* A finger that wiggles within the slop radius still taps, never drags. */
    realmrun_touch_state st;
    realmrun_touch_action out[MAXACT];
    realmrun_touch_init(&st, NULL);

    realmrun_touch_finger_down(&st, 1, 0.5f, 0.5f, 0, out, MAXACT);
    int n = realmrun_touch_finger_move(&st, 1, 0.503f, 0.498f, 10, out, MAXACT); /* ~2 px */
    CHECK(n == 0);
    CHECK(!has_kind(out, n, REALMRUN_TOUCH_DRAG_BEGIN));
    n = realmrun_touch_finger_up(&st, 1, 0.504f, 0.497f, 40, out, MAXACT);
    CHECK(has_kind(out, n, REALMRUN_TOUCH_TAP));
}

static void test_long_press(void)
{
    realmrun_touch_state st;
    realmrun_touch_action out[MAXACT];
    realmrun_touch_init(&st, NULL);

    realmrun_touch_finger_down(&st, 1, 0.3f, 0.3f, 0, out, MAXACT);

    /* deadline API: due at down + 500 ms */
    uint32_t due = 0;
    CHECK(realmrun_touch_next_deadline(&st, &due) == 1);
    CHECK(due == 500);

    /* not yet */
    int n = realmrun_touch_tick(&st, 499, out, MAXACT);
    CHECK(n == 0);
    /* fires exactly at the deadline */
    n = realmrun_touch_tick(&st, 500, out, MAXACT);
    CHECK(n == 1 && has_kind(out, n, REALMRUN_TOUCH_LONG_PRESS));
    int i = find_kind(out, n, REALMRUN_TOUCH_LONG_PRESS);
    CHECK(approx(out[i].x, 0.3f) && approx(out[i].y, 0.3f));
    /* once consumed there is no further deadline and no second fire */
    CHECK(realmrun_touch_next_deadline(&st, &due) == 0);
    CHECK(realmrun_touch_tick(&st, 900, out, MAXACT) == 0);
    /* release after a long press is NOT a tap */
    n = realmrun_touch_finger_up(&st, 1, 0.3f, 0.3f, 950, out, MAXACT);
    CHECK(!has_kind(out, n, REALMRUN_TOUCH_TAP));
}

static void test_long_press_cancelled_by_drag(void)
{
    /* Moving past slop before the deadline turns it into a drag, not a press. */
    realmrun_touch_state st;
    realmrun_touch_action out[MAXACT];
    realmrun_touch_init(&st, NULL);

    realmrun_touch_finger_down(&st, 1, 0.3f, 0.3f, 0, out, MAXACT);
    int n = realmrun_touch_finger_move(&st, 1, 0.6f, 0.3f, 100, out, MAXACT);
    CHECK(has_kind(out, n, REALMRUN_TOUCH_DRAG_BEGIN));
    /* no long-press deadline while dragging */
    CHECK(realmrun_touch_next_deadline(&st, NULL) == 0);
    CHECK(realmrun_touch_tick(&st, 600, out, MAXACT) == 0);
}

static void test_drag(void)
{
    realmrun_touch_state st;
    realmrun_touch_action out[MAXACT];
    realmrun_touch_init(&st, NULL);

    realmrun_touch_finger_down(&st, 1, 0.2f, 0.2f, 0, out, MAXACT);
    int n = realmrun_touch_finger_move(&st, 1, 0.5f, 0.2f, 20, out, MAXACT);
    CHECK(has_kind(out, n, REALMRUN_TOUCH_DRAG_BEGIN));
    CHECK(has_kind(out, n, REALMRUN_TOUCH_DRAG_MOVE));
    int i = find_kind(out, n, REALMRUN_TOUCH_DRAG_MOVE);
    CHECK(approx(out[i].dx, 0.3f) && approx(out[i].dy, 0.0f));

    n = realmrun_touch_finger_move(&st, 1, 0.6f, 0.2f, 30, out, MAXACT);
    CHECK(n == 1 && out[0].kind == REALMRUN_TOUCH_DRAG_MOVE);
    CHECK(approx(out[0].dx, 0.1f)); /* delta since the previous move */

    n = realmrun_touch_finger_up(&st, 1, 0.6f, 0.2f, 40, out, MAXACT);
    CHECK(n == 1 && out[0].kind == REALMRUN_TOUCH_DRAG_END);
    CHECK(approx(out[0].x, 0.6f));
}

static void test_two_finger_tap_and_cancel(void)
{
    realmrun_touch_state st;
    realmrun_touch_action out[MAXACT];
    realmrun_touch_init(&st, NULL);

    realmrun_touch_finger_down(&st, 1, 0.4f, 0.5f, 0, out, MAXACT);
    /* the second finger cancels the pending one-finger gesture */
    int n = realmrun_touch_finger_down(&st, 2, 0.6f, 0.5f, 10, out, MAXACT);
    CHECK(n == 1 && has_kind(out, n, REALMRUN_TOUCH_CANCEL));

    /* lifting the first finger (nothing moved) -> right click at the centroid */
    n = realmrun_touch_finger_up(&st, 1, 0.4f, 0.5f, 60, out, MAXACT);
    CHECK(n == 1 && has_kind(out, n, REALMRUN_TOUCH_TWO_FINGER_TAP));
    int i = find_kind(out, n, REALMRUN_TOUCH_TWO_FINGER_TAP);
    CHECK(approx(out[i].x, 0.5f) && approx(out[i].y, 0.5f));

    /* the remaining finger is consumed, not a new tap */
    n = realmrun_touch_finger_up(&st, 2, 0.6f, 0.5f, 70, out, MAXACT);
    CHECK(n == 0);
    CHECK(realmrun_touch_next_deadline(&st, NULL) == 0);
}

static void test_drag_cancelled_by_second_finger(void)
{
    realmrun_touch_state st;
    realmrun_touch_action out[MAXACT];
    realmrun_touch_init(&st, NULL);

    realmrun_touch_finger_down(&st, 1, 0.2f, 0.2f, 0, out, MAXACT);
    realmrun_touch_finger_move(&st, 1, 0.5f, 0.2f, 20, out, MAXACT); /* dragging */
    int n = realmrun_touch_finger_down(&st, 2, 0.7f, 0.2f, 30, out, MAXACT);
    CHECK(n == 1 && has_kind(out, n, REALMRUN_TOUCH_DRAG_END));
}

static void test_pinch_sign(void)
{
    realmrun_touch_state st;
    realmrun_touch_action out[MAXACT];
    realmrun_touch_init(&st, NULL);

    realmrun_touch_finger_down(&st, 1, 0.4f, 0.5f, 0, out, MAXACT);
    realmrun_touch_finger_down(&st, 2, 0.5f, 0.5f, 0, out, MAXACT); /* start dist 0.1 -> 64 px */

    /* spread the fingers apart -> zoom in, positive delta */
    int n = realmrun_touch_finger_move(&st, 2, 0.7f, 0.5f, 20, out, MAXACT);
    CHECK(has_kind(out, n, REALMRUN_TOUCH_PINCH_BEGIN));
    int i = find_kind(out, n, REALMRUN_TOUCH_PINCH_MOVE);
    CHECK(i >= 0 && out[i].pinch_delta > 0.0f);

    /* bring them back together -> zoom out, negative delta */
    n = realmrun_touch_finger_move(&st, 2, 0.55f, 0.5f, 30, out, MAXACT);
    CHECK(n == 1 && out[0].kind == REALMRUN_TOUCH_PINCH_MOVE);
    CHECK(out[0].pinch_delta < 0.0f);

    n = realmrun_touch_finger_up(&st, 1, 0.4f, 0.5f, 40, out, MAXACT);
    CHECK(has_kind(out, n, REALMRUN_TOUCH_PINCH_END));
}

static void test_finger_id_reuse(void)
{
    /* The same id, released then pressed again, must start a fresh gesture. */
    realmrun_touch_state st;
    realmrun_touch_action out[MAXACT];
    realmrun_touch_init(&st, NULL);

    realmrun_touch_finger_down(&st, 7, 0.5f, 0.5f, 0, out, MAXACT);
    int n = realmrun_touch_finger_up(&st, 7, 0.5f, 0.5f, 30, out, MAXACT);
    CHECK(has_kind(out, n, REALMRUN_TOUCH_TAP));

    /* id 7 reused as a drag; must not be confused with the finished tap */
    realmrun_touch_finger_down(&st, 7, 0.2f, 0.8f, 1000, out, MAXACT);
    n = realmrun_touch_finger_move(&st, 7, 0.6f, 0.8f, 1010, out, MAXACT);
    CHECK(has_kind(out, n, REALMRUN_TOUCH_DRAG_BEGIN));
    n = realmrun_touch_finger_up(&st, 7, 0.6f, 0.8f, 1020, out, MAXACT);
    CHECK(has_kind(out, n, REALMRUN_TOUCH_DRAG_END));
}

static void test_double_tap(void)
{
    realmrun_touch_state st;
    realmrun_touch_action out[MAXACT];
    realmrun_touch_init(&st, NULL);

    /* first tap */
    realmrun_touch_finger_down(&st, 1, 0.5f, 0.5f, 0, out, MAXACT);
    int n = realmrun_touch_finger_up(&st, 1, 0.5f, 0.5f, 50, out, MAXACT);
    CHECK(n == 1 && has_kind(out, n, REALMRUN_TOUCH_TAP));
    CHECK(!has_kind(out, n, REALMRUN_TOUCH_DOUBLE_TAP));

    /* second tap, close in time and place -> TAP + DOUBLE_TAP */
    realmrun_touch_finger_down(&st, 1, 0.5f, 0.5f, 100, out, MAXACT);
    n = realmrun_touch_finger_up(&st, 1, 0.5f, 0.5f, 150, out, MAXACT);
    CHECK(has_kind(out, n, REALMRUN_TOUCH_TAP));
    CHECK(has_kind(out, n, REALMRUN_TOUCH_DOUBLE_TAP));

    /* a slow follow-up tap is a single tap, not a double */
    realmrun_touch_finger_down(&st, 1, 0.5f, 0.5f, 2000, out, MAXACT);
    n = realmrun_touch_finger_up(&st, 1, 0.5f, 0.5f, 2050, out, MAXACT);
    CHECK(has_kind(out, n, REALMRUN_TOUCH_TAP));
    CHECK(!has_kind(out, n, REALMRUN_TOUCH_DOUBLE_TAP));
}

static void test_custom_config(void)
{
    /* Thresholds are configurable; a 200 ms long press fires earlier. */
    realmrun_touch_config cfg;
    realmrun_touch_config_default(&cfg);
    CHECK(cfg.slop_px == 10.0f && cfg.long_press_ms == 500 && cfg.double_tap_ms == 300);
    cfg.long_press_ms = 200;

    realmrun_touch_state st;
    realmrun_touch_action out[MAXACT];
    realmrun_touch_init(&st, &cfg);
    realmrun_touch_finger_down(&st, 1, 0.5f, 0.5f, 0, out, MAXACT);
    uint32_t due = 0;
    CHECK(realmrun_touch_next_deadline(&st, &due) == 1 && due == 200);
    CHECK(realmrun_touch_tick(&st, 200, out, MAXACT) == 1);
}

int main(void)
{
    test_tap();
    test_slop_jitter();
    test_long_press();
    test_long_press_cancelled_by_drag();
    test_drag();
    test_two_finger_tap_and_cancel();
    test_drag_cancelled_by_second_finger();
    test_pinch_sign();
    test_finger_id_reuse();
    test_double_tap();
    test_custom_config();
    TEST_EXIT();
}
