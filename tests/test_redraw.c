/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "test_util.h"

#include "../src/core/redraw.h"

/* Attempt N presents without a new wake; return how many actually fired. */
static int present_burst(realmrun_redraw *s, int n)
{
    int fired = 0;
    for (int i = 0; i < n; i++)
        fired += realmrun_redraw_should_present(s);
    return fired;
}

static void test_idle_and_wake_guard(void)
{
    realmrun_redraw s;
    realmrun_redraw_init(&s, NULL);

    /* idle: no wake, nothing dirty -> never present */
    CHECK(present_burst(&s, 100) == 0);

    /* a wake with no visible change still does not present */
    realmrun_redraw_wake(&s);
    CHECK(realmrun_redraw_should_present(&s) == 0);

    /* a visible change presents exactly once, never twice for the same wake */
    realmrun_redraw_wake(&s);
    realmrun_redraw_mark_all(&s);
    CHECK(present_burst(&s, 1000) == 1);

    /* a fresh change needs a fresh wake to present */
    realmrun_redraw_mark_all(&s);
    CHECK(realmrun_redraw_should_present(&s) == 0); /* no new wake yet */
    realmrun_redraw_wake(&s);
    CHECK(present_burst(&s, 1000) == 1);

    realmrun_redraw_stats st;
    realmrun_redraw_get_stats(&s, &st);
    CHECK(st.presents == 2);
    CHECK(st.wakes == 3);
    CHECK(st.frames_skipped == 0);
}

static void test_hidden(void)
{
    realmrun_redraw s;
    realmrun_redraw_init(&s, NULL);

    /* change arrives while hidden: pending, never presented, counted skipped */
    realmrun_redraw_set_hidden(&s, 1);
    realmrun_redraw_wake(&s);
    realmrun_redraw_mark_all(&s);
    CHECK(present_burst(&s, 100) == 0);

    realmrun_redraw_stats st;
    realmrun_redraw_get_stats(&s, &st);
    CHECK(st.presents == 0);
    CHECK(st.frames_skipped == 1); /* counted once for the generation, not 100x */

    /* shown again: the pending change is presented without needing a new wake */
    realmrun_redraw_set_hidden(&s, 0);
    CHECK(realmrun_redraw_should_present(&s) == 1);
    realmrun_redraw_get_stats(&s, &st);
    CHECK(st.presents == 1);
    CHECK(st.frames_skipped == 1);
}

static void test_dirty_rects(void)
{
    realmrun_redraw_config cfg = { .fb_w = 640, .fb_h = 480, .timer_period_ms = 0 };
    realmrun_redraw s;
    realmrun_redraw_init(&s, &cfg);

    realmrun_redraw_wake(&s);
    realmrun_redraw_mark_rect(&s, 10, 10, 20, 20);
    realmrun_redraw_mark_rect(&s, 100, 100, 5, 5);
    /* contained in the first rect -> ignored */
    realmrun_redraw_mark_rect(&s, 12, 12, 4, 4);

    CHECK(realmrun_redraw_should_present(&s) == 1);

    realmrun_redraw_region r;
    realmrun_redraw_take_region(&s, &r);
    CHECK(r.full == 0);
    CHECK(r.nrects == 2);

    /* take_region resets the accumulator */
    realmrun_redraw_region r2;
    realmrun_redraw_wake(&s);
    realmrun_redraw_mark_rect(&s, 0, 0, 1, 1);
    CHECK(realmrun_redraw_should_present(&s) == 1);
    realmrun_redraw_take_region(&s, &r2);
    CHECK(r2.nrects == 1);
}

static void test_rect_clip_and_empty(void)
{
    realmrun_redraw_config cfg = { .fb_w = 640, .fb_h = 480, .timer_period_ms = 0 };
    realmrun_redraw s;
    realmrun_redraw_init(&s, &cfg);

    realmrun_redraw_wake(&s);
    realmrun_redraw_mark_rect(&s, 0, 0, 0, 10);   /* empty -> ignored */
    realmrun_redraw_mark_rect(&s, -100, -100, 50, 50); /* fully off-screen -> clips to empty */
    CHECK(realmrun_redraw_should_present(&s) == 0); /* nothing marked dirty */

    /* a rect straddling the edge clips into bounds */
    realmrun_redraw_wake(&s);
    realmrun_redraw_mark_rect(&s, 630, 470, 100, 100);
    CHECK(realmrun_redraw_should_present(&s) == 1);
    realmrun_redraw_region r;
    realmrun_redraw_take_region(&s, &r);
    CHECK(r.nrects == 1);
    CHECK(r.rects[0].x == 630 && r.rects[0].y == 470);
    CHECK(r.rects[0].w == 10 && r.rects[0].h == 10);
}

static void test_rect_overflow_collapses(void)
{
    realmrun_redraw s;
    realmrun_redraw_init(&s, NULL);
    realmrun_redraw_wake(&s);

    /* more distinct rects than the cap: the set never exceeds the cap (it
     * collapses overflow into a bounding box) yet still covers everything. */
    int n = REALMRUN_REDRAW_MAX_RECTS + 4;
    for (int i = 0; i < n; i++)
        realmrun_redraw_mark_rect(&s, i * 20, 0, 5, 5);

    CHECK(realmrun_redraw_should_present(&s) == 1);
    realmrun_redraw_region r;
    realmrun_redraw_take_region(&s, &r);
    CHECK(r.full == 0);
    CHECK(r.nrects >= 1 && r.nrects <= REALMRUN_REDRAW_MAX_RECTS);

    /* the union of the kept rects still spans the whole marked area */
    int min_x = r.rects[0].x, max_x = r.rects[0].x + r.rects[0].w;
    for (int i = 1; i < r.nrects; i++) {
        if (r.rects[i].x < min_x) min_x = r.rects[i].x;
        if (r.rects[i].x + r.rects[i].w > max_x) max_x = r.rects[i].x + r.rects[i].w;
    }
    CHECK(min_x == 0);
    CHECK(max_x == (n - 1) * 20 + 5);
}

static void test_mark_all_wins(void)
{
    realmrun_redraw s;
    realmrun_redraw_init(&s, NULL);
    realmrun_redraw_wake(&s);

    realmrun_redraw_mark_rect(&s, 10, 10, 5, 5);
    realmrun_redraw_mark_all(&s);          /* whole frame subsumes the rect */
    realmrun_redraw_mark_rect(&s, 99, 99, 5, 5); /* ignored while full */

    CHECK(realmrun_redraw_should_present(&s) == 1);
    realmrun_redraw_region r;
    realmrun_redraw_take_region(&s, &r);
    CHECK(r.full == 1);
    CHECK(r.nrects == 0);
}

static void test_wait_timeout(void)
{
    realmrun_redraw_config cfg = { .fb_w = 0, .fb_h = 0, .timer_period_ms = 40 };
    realmrun_redraw s;
    realmrun_redraw_init(&s, &cfg);

    /* no timer armed -> block forever */
    CHECK(realmrun_redraw_wait_timeout_ms(&s, 1000) == -1);

    /* arm next tick from the cadence config */
    CHECK(realmrun_redraw_arm_next_tick(&s, 1000) == 1);
    CHECK(realmrun_redraw_wait_timeout_ms(&s, 1000) == 40); /* due in one period */
    CHECK(realmrun_redraw_wait_timeout_ms(&s, 1030) == 10);
    CHECK(realmrun_redraw_wait_timeout_ms(&s, 1050) == 0);  /* already due */

    /* wrap-safe across the 32-bit SDL_GetTicks boundary */
    realmrun_redraw_arm_timer(&s, 0x10u);
    CHECK(realmrun_redraw_wait_timeout_ms(&s, 0xFFFFFFF0u) == 0x20);

    /* hidden -> never wake for a visual timer */
    realmrun_redraw_arm_timer(&s, 2000);
    realmrun_redraw_set_hidden(&s, 1);
    CHECK(realmrun_redraw_wait_timeout_ms(&s, 1000) == -1);
    realmrun_redraw_set_hidden(&s, 0);
    CHECK(realmrun_redraw_wait_timeout_ms(&s, 1000) == 1000);

    realmrun_redraw_disarm_timer(&s);
    CHECK(realmrun_redraw_wait_timeout_ms(&s, 1000) == -1);
}

static void test_timer_cadence_unset(void)
{
    /* Default NULL config is purely event-driven; S-M2-01 base timer is 100 ms. */
    realmrun_redraw s;
    realmrun_redraw_init(&s, NULL);
    CHECK(s.cfg.timer_period_ms == REALMRUN_REDRAW_TIMER_UNSET);
    CHECK(REALMRUN_REDRAW_BASE_TIMER_MS == 100u);
    CHECK(realmrun_redraw_arm_next_tick(&s, 1234) == 0); /* nothing to arm */
    CHECK(realmrun_redraw_wait_timeout_ms(&s, 1234) == -1);

    realmrun_redraw_config bcfg = { .fb_w = 640, .fb_h = 480,
                                    .timer_period_ms = REALMRUN_REDRAW_BASE_TIMER_MS };
    realmrun_redraw_init(&s, &bcfg);
    CHECK(realmrun_redraw_arm_next_tick(&s, 1000) == 1);
    CHECK(realmrun_redraw_wait_timeout_ms(&s, 1000) == 100);
}

int main(void)
{
    test_idle_and_wake_guard();
    test_hidden();
    test_dirty_rects();
    test_rect_clip_and_empty();
    test_rect_overflow_collapses();
    test_mark_all_wins();
    test_wait_timeout();
    test_timer_cadence_unset();
    TEST_EXIT();
}
