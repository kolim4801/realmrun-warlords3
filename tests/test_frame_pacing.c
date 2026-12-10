/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "test_util.h"

#include "../src/core/frame_pacing.h"

int main(void)
{
    realmrun_redraw_state s;
    realmrun_redraw_init(&s);

    /* idle: nothing to present */
    CHECK(realmrun_redraw_should_present(&s, 0) == 0);

    /* wake with change -> present once, never twice for the same wake */
    realmrun_redraw_wake(&s, 1);
    CHECK(realmrun_redraw_should_present(&s, 0) == 1);
    CHECK(realmrun_redraw_should_present(&s, 0) == 0);

    /* wake without visible change (e.g. cursor motion on hw cursor) -> no present */
    realmrun_redraw_wake(&s, 0);
    CHECK(realmrun_redraw_should_present(&s, 0) == 0);

    /* hidden: change is kept pending, presented after shown + new wake */
    realmrun_redraw_wake(&s, 1);
    CHECK(realmrun_redraw_should_present(&s, 1) == 0);
    realmrun_redraw_wake(&s, 0); /* SDL_WINDOWEVENT_SHOWN */
    CHECK(realmrun_redraw_should_present(&s, 0) == 1);

    /* runaway guard: many presents attempted without a wake -> none */
    realmrun_redraw_wake(&s, 1);
    int n = 0;
    for (int i = 0; i < 1000; i++)
        n += realmrun_redraw_should_present(&s, 0);
    CHECK(n == 1);

    /* wait policy: no timer -> block forever; timer -> ms until due, wrap-safe */
    CHECK(realmrun_wait_timeout_ms(0, 100, 200) == -1);
    CHECK(realmrun_wait_timeout_ms(1, 100, 250) == 150);
    CHECK(realmrun_wait_timeout_ms(1, 300, 250) == 0);
    CHECK(realmrun_wait_timeout_ms(1, 0xFFFFFFF0u, 0x10u) == 0x20);
    TEST_EXIT();
}
