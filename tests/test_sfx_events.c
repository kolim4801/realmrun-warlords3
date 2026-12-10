/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "test_util.h"

#include <string.h>

#include "../src/core/frontend_session.h"

/* Gameplay SFX event bus (audit item P0-WIRE-SFX): notify bumps a saturating
 * per-event counter, poll returns and clears it, and every combination of
 * NULL session / out-of-range event id is a safe no-op. This is the core half
 * of the wiring - no SDL, no audio device (the SDL half lives in
 * tests/test_sdl_audio_dummy.c and runs on the dummy audio driver). */
int main(void)
{
    /* session_open() memsets the whole struct, so a zeroed one matches the
     * post-open state for the counter round-trip. */
    realmrun_frontend_session fs;
    memset(&fs, 0, sizeof(fs));

    /* NULL / out-of-range safety: no writes, no crash, poll reports 0. */
    realmrun_frontend_notify_sfx(NULL, REALMRUN_SFX_COMBAT);
    realmrun_frontend_notify_sfx(&fs, (realmrun_sfx_event)-1);
    realmrun_frontend_notify_sfx(&fs, REALMRUN_SFX_COUNT);
    realmrun_frontend_notify_sfx(&fs, (realmrun_sfx_event)99);
    CHECK(realmrun_frontend_poll_sfx(NULL, REALMRUN_SFX_COMBAT) == 0);
    CHECK(realmrun_frontend_poll_sfx(&fs, REALMRUN_SFX_COUNT) == 0);
    CHECK(realmrun_frontend_poll_sfx(&fs, (realmrun_sfx_event)-1) == 0);
    for (int ev = 0; ev < REALMRUN_SFX_COUNT; ev++)
        CHECK(fs.sfx_pending[ev] == 0);

    /* notify accumulates per event; poll drains only that event. */
    for (int i = 0; i < 3; i++)
        realmrun_frontend_notify_sfx(&fs, REALMRUN_SFX_COMBAT);
    realmrun_frontend_notify_sfx(&fs, REALMRUN_SFX_QUEST_DONE);
    CHECK(fs.sfx_pending[REALMRUN_SFX_COMBAT] == 3);
    CHECK(realmrun_frontend_poll_sfx(&fs, REALMRUN_SFX_COMBAT) == 3);
    CHECK(realmrun_frontend_poll_sfx(&fs, REALMRUN_SFX_COMBAT) == 0); /* cleared */
    CHECK(fs.sfx_pending[REALMRUN_SFX_QUEST_DONE] == 1);              /* untouched */
    CHECK(realmrun_frontend_poll_sfx(&fs, REALMRUN_SFX_QUEST_DONE) == 1);

    /* counter saturates at 255 instead of wrapping (a whole AI turn of
     * combats queued into one frame must not look like 0). */
    for (int i = 0; i < 300; i++)
        realmrun_frontend_notify_sfx(&fs, REALMRUN_SFX_CITY_CAPTURE);
    CHECK(fs.sfx_pending[REALMRUN_SFX_CITY_CAPTURE] == 255);
    CHECK(realmrun_frontend_poll_sfx(&fs, REALMRUN_SFX_CITY_CAPTURE) == 255);
    realmrun_frontend_notify_sfx(&fs, REALMRUN_SFX_CITY_CAPTURE);
    CHECK(realmrun_frontend_poll_sfx(&fs, REALMRUN_SFX_CITY_CAPTURE) == 1);

    /* every event id is wired and independent. */
    for (int ev = 0; ev < REALMRUN_SFX_COUNT; ev++) {
        realmrun_frontend_notify_sfx(&fs, (realmrun_sfx_event)ev);
        for (int other = 0; other < REALMRUN_SFX_COUNT; other++)
            CHECK(fs.sfx_pending[other] == (other == ev ? 1 : 0));
        CHECK(realmrun_frontend_poll_sfx(&fs, (realmrun_sfx_event)ev) == 1);
    }
    CHECK(REALMRUN_SFX_COUNT >= 5);

    TEST_EXIT();
}
