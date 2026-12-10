/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "test_util.h"

#include <stdio.h>
#include <string.h>

#include "../src/ui/setup_screen.h"
#include "../src/core/seats.h"

/* T-M3-05a new-game setup screen controller: the D-018 row model + abstract-
 * action navigation/cycling on top of the (already tested) seats manager.
 * Synthetic virtual pads only -- no SDL, no game data (D-006). */

static const char *GUIDS[6]   = { "GUID-A", "GUID-B", "GUID-C",
                                  "GUID-D", "GUID-E", "GUID-F" };
static const char *SERIALS[6] = { "SNA", "SNB", "SNC", "SND", "SNE", "SNF" };

static void add_distinct_pads(realmrun_seats *m, int n)
{
    for (int i = 0; i < n; i++)
        CHECK(realmrun_seats_pad_added(m, 10 + i, GUIDS[i], SERIALS[i], NULL) == REALMRUN_OK);
}

static void view(const realmrun_setup_screen *s, int i, realmrun_setup_row *r)
{
    realmrun_setup_row_view(s, i, r);
}

/* === BACKLOG 8d acceptance ============================================= */

static void test_six_pads_six_humans(void)
{
    realmrun_seats m;
    realmrun_seats_init(&m, 8);
    add_distinct_pads(&m, 6);
    realmrun_seats_prefill(&m, REALMRUN_AI_LORD);

    realmrun_setup_screen s;
    realmrun_setup_init(&s, &m, REALMRUN_AI_KNIGHT);

    CHECK(realmrun_setup_row_count(&s) == 10);        /* 8 sides + 2 commands */
    CHECK(realmrun_setup_human_limit(&s) == 6);
    CHECK(realmrun_setup_human_count(&s) == 6);
    CHECK(realmrun_setup_can_start(&s));
    CHECK(realmrun_setup_start_reason_code(&s) == REALMRUN_SETUP_START_OK);

    for (int i = 0; i < 6; i++) {
        realmrun_setup_row r;
        view(&s, i, &r);
        CHECK(r.kind == REALMRUN_SETUP_ROW_SIDE && r.side == i);
        CHECK(r.type_label == REALMRUN_SETUP_LBL_HUMAN);
        CHECK(r.player == i + 1);                     /* player 1 = first connected */
        CHECK(r.value_label == REALMRUN_SETUP_LBL_DEV_PAD);
        CHECK(!r.flagged && r.human_selectable);
    }
    for (int i = 6; i < 8; i++) {
        realmrun_setup_row r;
        view(&s, i, &r);
        CHECK(r.type_label == REALMRUN_SETUP_LBL_AI_LORD);
        CHECK(r.player == 0 && r.value_label == REALMRUN_SETUP_LBL_NONE);
    }
    /* the two command rows */
    realmrun_setup_row r;
    view(&s, 8, &r);
    CHECK(r.kind == REALMRUN_SETUP_ROW_SAME_AS_LAST &&
          r.type_label == REALMRUN_SETUP_LBL_SAME_AS_LAST && r.side == -1);
    view(&s, 9, &r);
    CHECK(r.kind == REALMRUN_SETUP_ROW_START &&
          r.type_label == REALMRUN_SETUP_LBL_START);
}

static void test_three_pads_max_three(void)
{
    realmrun_seats m;
    realmrun_seats_init(&m, 6);
    add_distinct_pads(&m, 3);
    realmrun_seats_prefill(&m, REALMRUN_AI_KNIGHT);

    realmrun_setup_screen s;
    realmrun_setup_init(&s, &m, REALMRUN_AI_KNIGHT);

    CHECK(realmrun_setup_human_limit(&s) == 3);
    CHECK(realmrun_setup_human_count(&s) == 3);

    /* side 3 is AI and NOT human-selectable (would be the 4th human). */
    realmrun_setup_row r;
    view(&s, 3, &r);
    CHECK(r.type_label == REALMRUN_SETUP_LBL_AI_KNIGHT);
    CHECK(!r.human_selectable);

    /* cycling it never turns it human (human skipped from the ring). */
    for (int k = 0; k < 8; k++) {
        CHECK(realmrun_setup_cycle_type(&s, 3, +1) == REALMRUN_OK);
        CHECK(m.sides[3].type != REALMRUN_SIDE_HUMAN);
    }
    CHECK(realmrun_setup_human_count(&s) == 3);        /* still 3, 4th refused */
}

static void test_zero_pads_one_kmt(void)
{
    realmrun_seats m;
    realmrun_seats_init(&m, 4);
    realmrun_seats_prefill(&m, REALMRUN_AI_KNIGHT);    /* 0 pads */

    realmrun_setup_screen s;
    realmrun_setup_init(&s, &m, REALMRUN_AI_KNIGHT);

    CHECK(realmrun_setup_human_limit(&s) == 1);
    CHECK(realmrun_setup_human_count(&s) == 1);
    CHECK(realmrun_setup_can_start(&s));

    realmrun_setup_row r;
    view(&s, 0, &r);
    CHECK(r.type_label == REALMRUN_SETUP_LBL_HUMAN);
    CHECK(r.player == 1 && r.value_label == REALMRUN_SETUP_LBL_DEV_KMT);
}

static void test_hotplug_live_limit(void)
{
    realmrun_seats m;
    realmrun_seats_init(&m, 4);
    add_distinct_pads(&m, 1);
    realmrun_seats_prefill(&m, REALMRUN_AI_KNIGHT);    /* side0 human on pad 10 */

    realmrun_setup_screen s;
    realmrun_setup_init(&s, &m, REALMRUN_AI_KNIGHT);
    CHECK(realmrun_setup_human_limit(&s) == 1);
    CHECK(realmrun_setup_human_count(&s) == 1);
    CHECK(realmrun_setup_can_start(&s));

    /* plug in two more pads (unclaimed) -> limit grows live. */
    CHECK(realmrun_seats_pad_added(&m, 11, GUIDS[1], SERIALS[1], NULL) == REALMRUN_OK);
    CHECK(realmrun_seats_pad_added(&m, 12, GUIDS[2], SERIALS[2], NULL) == REALMRUN_OK);
    realmrun_setup_refresh(&s);
    CHECK(realmrun_setup_human_limit(&s) == 3);
    CHECK(realmrun_setup_can_start(&s));               /* 1 human <= 3, nothing flagged */

    /* unplug the seated pad -> its seat flags; humans(1) <= limit(2) -> FLAGGED. */
    realmrun_seats_pad_removed(&m, 10);
    realmrun_setup_refresh(&s);
    CHECK(realmrun_setup_human_limit(&s) == 2);
    realmrun_setup_row r;
    view(&s, 0, &r);
    CHECK(r.type_label == REALMRUN_SETUP_LBL_HUMAN && r.flagged);
    CHECK(r.value_label == REALMRUN_SETUP_LBL_DEV_PAD_GONE);
    CHECK(!realmrun_setup_can_start(&s));
    CHECK(realmrun_setup_start_reason_code(&s) == REALMRUN_SETUP_START_FLAGGED);

    /* reconnect the same pad -> rebinds by GUID+serial, ready, startable. */
    CHECK(realmrun_seats_pad_added(&m, 13, GUIDS[0], SERIALS[0], NULL) == REALMRUN_OK);
    realmrun_setup_refresh(&s);
    view(&s, 0, &r);
    CHECK(!r.flagged && r.value_label == REALMRUN_SETUP_LBL_DEV_PAD);
    CHECK(realmrun_setup_can_start(&s));
}

/* === navigation + cycling ============================================== */

static void test_navigation(void)
{
    realmrun_seats m;
    realmrun_seats_init(&m, 3);
    realmrun_seats_prefill(&m, REALMRUN_AI_KNIGHT);

    realmrun_setup_screen s;
    realmrun_setup_init(&s, &m, REALMRUN_AI_KNIGHT);
    int rows = realmrun_setup_row_count(&s);           /* 3 + 2 = 5 */
    CHECK(rows == 5);
    CHECK(realmrun_setup_focus(&s) == 0);

    CHECK(realmrun_setup_apply(&s, REALMRUN_SETUP_ACT_DOWN) == REALMRUN_SETUP_RESULT_FOCUS);
    CHECK(realmrun_setup_focus(&s) == 1);
    /* wrap off the top */
    CHECK(realmrun_setup_apply(&s, REALMRUN_SETUP_ACT_UP) == REALMRUN_SETUP_RESULT_FOCUS);
    CHECK(realmrun_setup_apply(&s, REALMRUN_SETUP_ACT_UP) == REALMRUN_SETUP_RESULT_FOCUS);
    CHECK(realmrun_setup_focus(&s) == rows - 1);
    /* wrap off the bottom */
    CHECK(realmrun_setup_apply(&s, REALMRUN_SETUP_ACT_DOWN) == REALMRUN_SETUP_RESULT_FOCUS);
    CHECK(realmrun_setup_focus(&s) == 0);

    /* left/right on a command row is a no-op */
    s.focus = rows - 1;                                /* Start row */
    CHECK(realmrun_setup_apply(&s, REALMRUN_SETUP_ACT_LEFT) == REALMRUN_SETUP_RESULT_NONE);
    CHECK(realmrun_setup_apply(&s, REALMRUN_SETUP_ACT_RIGHT) == REALMRUN_SETUP_RESULT_NONE);

    /* back is always an intent */
    CHECK(realmrun_setup_apply(&s, REALMRUN_SETUP_ACT_BACK) == REALMRUN_SETUP_RESULT_BACK);
}

static void test_cycle_full_ring(void)
{
    realmrun_seats m;
    realmrun_seats_init(&m, 3);
    add_distinct_pads(&m, 3);                          /* limit 3, nothing seated yet */
    /* no prefill: all AI knight, count 0; side0 allows "not used" */
    CHECK(realmrun_seats_set_side_meta(&m, 0, "Marthos", 2, 1) == REALMRUN_OK);

    realmrun_setup_screen s;
    realmrun_setup_init(&s, &m, REALMRUN_AI_KNIGHT);

    /* side0 ring (all 5 states): AI knight -> lord -> warlord -> not used -> human -> AI knight */
    CHECK(m.sides[0].type == REALMRUN_SIDE_AI && m.sides[0].ai_level == REALMRUN_AI_KNIGHT);
    realmrun_setup_apply(&s, REALMRUN_SETUP_ACT_RIGHT);   /* focus is side 0 */
    CHECK(m.sides[0].type == REALMRUN_SIDE_AI && m.sides[0].ai_level == REALMRUN_AI_LORD);
    realmrun_setup_apply(&s, REALMRUN_SETUP_ACT_RIGHT);
    CHECK(m.sides[0].type == REALMRUN_SIDE_AI && m.sides[0].ai_level == REALMRUN_AI_WARLORD);
    realmrun_setup_apply(&s, REALMRUN_SETUP_ACT_RIGHT);
    CHECK(m.sides[0].type == REALMRUN_SIDE_UNUSED);
    realmrun_setup_apply(&s, REALMRUN_SETUP_ACT_RIGHT);
    CHECK(m.sides[0].type == REALMRUN_SIDE_HUMAN);
    CHECK(m.sides[0].dev_kind == REALMRUN_DEV_KMT && m.sides[0].player == 1);
    realmrun_setup_apply(&s, REALMRUN_SETUP_ACT_RIGHT);
    CHECK(m.sides[0].type == REALMRUN_SIDE_AI && m.sides[0].ai_level == REALMRUN_AI_KNIGHT);

    /* left reverses: AI knight -> human -> not used */
    realmrun_setup_apply(&s, REALMRUN_SETUP_ACT_LEFT);
    CHECK(m.sides[0].type == REALMRUN_SIDE_HUMAN);
    realmrun_setup_apply(&s, REALMRUN_SETUP_ACT_LEFT);
    CHECK(m.sides[0].type == REALMRUN_SIDE_UNUSED);

    /* a side that forbids "not used" skips it in the ring (3 AI + human = 4). */
    CHECK(realmrun_setup_cycle_type(&s, 1, +1) == REALMRUN_OK);
    CHECK(m.sides[1].type == REALMRUN_SIDE_AI && m.sides[1].ai_level == REALMRUN_AI_LORD);
    CHECK(realmrun_setup_cycle_type(&s, 99, +1) == REALMRUN_E_INVALID);  /* bad side */
}

/* === Start gating ====================================================== */

static void test_start_gating(void)
{
    /* no human -> NO_HUMAN */
    realmrun_seats m;
    realmrun_seats_init(&m, 3);                        /* all AI, 0 humans */
    realmrun_setup_screen s;
    realmrun_setup_init(&s, &m, REALMRUN_AI_KNIGHT);
    CHECK(!realmrun_setup_can_start(&s));
    CHECK(realmrun_setup_start_reason_code(&s) == REALMRUN_SETUP_START_NO_HUMAN);
    s.focus = realmrun_setup_row_count(&s) - 1;         /* Start row */
    CHECK(realmrun_setup_apply(&s, REALMRUN_SETUP_ACT_CONFIRM) ==
          REALMRUN_SETUP_RESULT_START_BLOCKED);

    /* over limit: 2 pads prefilled, unplug one -> 2 humans > limit 1 */
    realmrun_seats m2;
    realmrun_seats_init(&m2, 4);
    add_distinct_pads(&m2, 2);
    realmrun_seats_prefill(&m2, REALMRUN_AI_KNIGHT);
    realmrun_setup_screen s2;
    realmrun_setup_init(&s2, &m2, REALMRUN_AI_KNIGHT);
    CHECK(realmrun_setup_can_start(&s2));
    realmrun_seats_pad_removed(&m2, 11);
    realmrun_setup_refresh(&s2);
    CHECK(realmrun_setup_human_count(&s2) == 2 && realmrun_setup_human_limit(&s2) == 1);
    CHECK(!realmrun_setup_can_start(&s2));
    CHECK(realmrun_setup_start_reason_code(&s2) == REALMRUN_SETUP_START_OVER_LIMIT);

    /* startable: confirm on Start returns START */
    realmrun_seats m3;
    realmrun_seats_init(&m3, 2);
    realmrun_seats_prefill(&m3, REALMRUN_AI_KNIGHT);    /* 1 KMT human */
    realmrun_setup_screen s3;
    realmrun_setup_init(&s3, &m3, REALMRUN_AI_KNIGHT);
    s3.focus = realmrun_setup_row_count(&s3) - 1;
    CHECK(realmrun_setup_apply(&s3, REALMRUN_SETUP_ACT_CONFIRM) == REALMRUN_SETUP_RESULT_START);
}

/* === reorder =========================================================== */

static void test_reorder(void)
{
    realmrun_seats m;
    realmrun_seats_init(&m, 4);
    add_distinct_pads(&m, 2);
    realmrun_seats_prefill(&m, REALMRUN_AI_KNIGHT);    /* side0 p1, side1 p2 */

    realmrun_setup_screen s;
    realmrun_setup_init(&s, &m, REALMRUN_AI_KNIGHT);
    CHECK(m.sides[0].player == 1 && m.sides[1].player == 2);
    CHECK(realmrun_setup_reorder(&s, 0, 1) == REALMRUN_OK);
    CHECK(m.sides[0].player == 2 && m.sides[1].player == 1);
    /* reordering a non-human side is refused by seats */
    CHECK(realmrun_setup_reorder(&s, 0, 3) == REALMRUN_E_INVALID);
}

/* === "same as last game" round trip ==================================== */

static void test_same_as_last_roundtrip(void)
{
    const char *path = "test_setup_screen_last.tmp";

    realmrun_seats m;
    realmrun_seats_init(&m, 4);
    add_distinct_pads(&m, 2);
    realmrun_seats_prefill(&m, REALMRUN_AI_KNIGHT);    /* side0,1 human; side2,3 AI */
    CHECK(realmrun_seats_set_side_meta(&m, 2, "Elvallie", 5, 0) == REALMRUN_OK);
    CHECK(realmrun_seats_set_ai(&m, 2, REALMRUN_AI_WARLORD) == REALMRUN_OK);
    CHECK(realmrun_seats_rename(&m, 0, "Ziji") == REALMRUN_OK);

    realmrun_setup_screen s;
    realmrun_setup_init(&s, &m, REALMRUN_AI_KNIGHT);

    /* confirming the "Same as last game" row is an intent for the caller. */
    s.focus = realmrun_setup_row_count(&s) - 2;         /* Same-as-last row */
    CHECK(realmrun_setup_apply(&s, REALMRUN_SETUP_ACT_CONFIRM) ==
          REALMRUN_SETUP_RESULT_SAME_AS_LAST);

    CHECK(realmrun_setup_save_last(&s, path) == REALMRUN_OK);

    /* wipe the live model: everything AI knight, names cleared */
    for (int i = 0; i < 4; i++)
        CHECK(realmrun_seats_set_ai(&m, i, REALMRUN_AI_KNIGHT) == REALMRUN_OK);
    CHECK(realmrun_setup_human_count(&s) == 0);

    /* restore */
    CHECK(realmrun_setup_load_last(&s, path) == REALMRUN_OK);
    CHECK(m.side_count == 4);
    CHECK(m.sides[0].type == REALMRUN_SIDE_HUMAN && m.sides[0].player == 1);
    CHECK(strcmp(m.sides[0].player_name, "Ziji") == 0);
    CHECK(m.sides[1].type == REALMRUN_SIDE_HUMAN && m.sides[1].player == 2);
    CHECK(m.sides[2].type == REALMRUN_SIDE_AI && m.sides[2].ai_level == REALMRUN_AI_WARLORD);
    CHECK(strcmp(m.sides[2].name, "Elvallie") == 0);

    /* human controller seats come back disconnected (flagged) until pads re-add;
     * re-adding pad 0's GUID+serial rebinds side 0 to READY. */
    realmrun_setup_row r;
    view(&s, 0, &r);
    CHECK(r.flagged && r.value_label == REALMRUN_SETUP_LBL_DEV_PAD_GONE);
    CHECK(realmrun_seats_pad_added(&m, 20, GUIDS[0], SERIALS[0], NULL) == REALMRUN_OK);
    realmrun_setup_refresh(&s);
    view(&s, 0, &r);
    CHECK(!r.flagged && r.value_label == REALMRUN_SETUP_LBL_DEV_PAD);

    remove(path);

    /* loading a missing file leaves the model untouched and reports an error. */
    CHECK(realmrun_setup_load_last(&s, "no_such_setup_file.tmp") == REALMRUN_E_NOT_FOUND);
    CHECK(m.side_count == 4);
}

/* === label model + debug dump ========================================== */

static void test_labels_and_dump(void)
{
    CHECK(strcmp(realmrun_setup_label_text(REALMRUN_SETUP_LBL_HUMAN), "human") == 0);
    CHECK(strcmp(realmrun_setup_label_text(REALMRUN_SETUP_LBL_AI_WARLORD), "AI:warlord") == 0);
    CHECK(realmrun_setup_label_text(REALMRUN_SETUP_LBL_NONE)[0] == '\0');

    realmrun_seats m;
    realmrun_seats_init(&m, 3);
    add_distinct_pads(&m, 2);
    realmrun_seats_prefill(&m, REALMRUN_AI_KNIGHT);

    realmrun_setup_screen s;
    realmrun_setup_init(&s, &m, REALMRUN_AI_KNIGHT);

    char buf[1024];
    size_t n = realmrun_setup_debug_dump(&s, buf, sizeof(buf));
    CHECK(n > 0 && n < sizeof(buf));
    CHECK(strstr(buf, "humans=2/2") != NULL);
    CHECK(strstr(buf, "start=yes") != NULL);

    /* a tiny buffer is truncated, still NUL-terminated, never overruns. */
    char tiny[8];
    size_t t = realmrun_setup_debug_dump(&s, tiny, sizeof(tiny));
    CHECK(t < sizeof(tiny) && tiny[t] == '\0');

    /* out-of-range row view is a safe zeroed row. */
    realmrun_setup_row r;
    view(&s, 99, &r);
    CHECK(r.side == -1 && r.name[0] == '\0');
}

#include <stdlib.h>

/* === S-M3-02b / SetupScr.pcx chrome layout, RES override & renderer === */

static void test_chrome_default_layout_and_hit(void)
{
    realmrun_setup_chrome_layout ly;
    realmrun_setup_chrome_default_layout(&ly);
    CHECK(ly.from_res == 0);
    CHECK(ly.title_ribbon.x == 50 && ly.title_ribbon.y == 6 &&
          ly.title_ribbon.w == 362 && ly.title_ribbon.h == 46);
    CHECK(ly.title_text.x == 229 && ly.title_text.y == 16);
    CHECK(ly.slots[0].panel.x == 30  && ly.slots[0].panel.y == 56);
    CHECK(ly.slots[3].panel.x == 30  && ly.slots[3].panel.y == 373);
    CHECK(ly.slots[4].panel.x == 240 && ly.slots[4].panel.y == 56);
    CHECK(ly.slots[7].panel.x == 240 && ly.slots[7].panel.y == 373);
    CHECK(ly.btn_same.x  == 457 && ly.btn_same.y  == 339 && ly.btn_same.w  == 138 && ly.btn_same.h  == 33);
    CHECK(ly.btn_back.x  == 457 && ly.btn_back.y  == 393 && ly.btn_back.w  == 138 && ly.btn_back.h  == 33);
    CHECK(ly.btn_start.x == 457 && ly.btn_start.y == 429 && ly.btn_start.w == 138 && ly.btn_start.h == 33);

    realmrun_seats m;
    realmrun_seats_init(&m, 6);
    realmrun_seats_prefill(&m, REALMRUN_AI_KNIGHT);
    realmrun_setup_screen s;
    realmrun_setup_init(&s, &m, REALMRUN_AI_KNIGHT);

    int is_cyc = 0;
    /* Slot 0 cycler vs panel body */
    CHECK(realmrun_setup_chrome_hit(&s, &ly, 50, 85, &is_cyc) == 0 && is_cyc == 1);
    CHECK(realmrun_setup_chrome_hit(&s, &ly, 150, 85, &is_cyc) == 0 && is_cyc == 0);
    /* Slot 5 (right column, row 1) */
    CHECK(realmrun_setup_chrome_hit(&s, &ly, 265, 190, &is_cyc) == 5 && is_cyc == 1);
    CHECK(realmrun_setup_chrome_hit(&s, &ly, 350, 190, &is_cyc) == 5 && is_cyc == 0);
    /* Slot 7 is >= side_count (6), so not hit-testable */
    CHECK(realmrun_setup_chrome_hit(&s, &ly, 265, 400, &is_cyc) == REALMRUN_SETUP_HIT_NONE);
    /* Command buttons */
    CHECK(realmrun_setup_chrome_hit(&s, &ly, 500, 350, &is_cyc) == 6 && is_cyc == 0); /* same_as_last */
    CHECK(realmrun_setup_chrome_hit(&s, &ly, 500, 440, &is_cyc) == 7 && is_cyc == 0); /* start */
    CHECK(realmrun_setup_chrome_hit(&s, &ly, 500, 405, &is_cyc) == REALMRUN_SETUP_HIT_BACK);
    CHECK(realmrun_setup_chrome_hit(&s, NULL, 5, 5, NULL) == REALMRUN_SETUP_HIT_NONE);

    /* Right-panel difficulty radio presets & checkboxes */
    CHECK(s.difficulty_preset == REALMRUN_SETUP_DIFF_INTERMEDIATE);
    CHECK(s.opt_diplomacy == 1 && s.opt_quests == 1);
    CHECK(realmrun_setup_chrome_hit(&s, &ly, 480, 92, &is_cyc) == REALMRUN_SETUP_HIT_DIFF_BASE - 0);
    CHECK(realmrun_setup_chrome_hit(&s, &ly, 480, 92 + 3 * 17, &is_cyc) == REALMRUN_SETUP_HIT_DIFF_BASE - 3);
    CHECK(realmrun_setup_chrome_hit(&s, &ly, 480, 92 + 4 * 17, &is_cyc) == REALMRUN_SETUP_HIT_DIFF_BASE - 4);
    CHECK(realmrun_setup_chrome_hit(&s, &ly, 480, 265, &is_cyc) == REALMRUN_SETUP_HIT_DIPLOMACY);
    CHECK(realmrun_setup_chrome_hit(&s, &ly, 480, 287, &is_cyc) == REALMRUN_SETUP_HIT_QUESTS);

    realmrun_setup_set_difficulty(&s, REALMRUN_SETUP_DIFF_PSYCHO);
    CHECK(s.difficulty_preset == REALMRUN_SETUP_DIFF_PSYCHO);
    CHECK(s.default_ai == REALMRUN_AI_WARLORD);
    for (int k = 1; k < m.side_count; k++)
        CHECK(m.sides[k].ai_level == REALMRUN_AI_WARLORD);
    realmrun_setup_set_difficulty(&s, REALMRUN_SETUP_DIFF_BEGINNER);
    CHECK(s.difficulty_preset == REALMRUN_SETUP_DIFF_BEGINNER);
    CHECK(s.default_ai == REALMRUN_AI_KNIGHT);
    for (int k = 1; k < m.side_count; k++)
        CHECK(m.sides[k].ai_level == REALMRUN_AI_KNIGHT);
}

static void put_u32_le(uint8_t *b, size_t off, uint32_t v)
{
    b[off + 0] = (uint8_t)(v & 0xFFu);
    b[off + 1] = (uint8_t)((v >> 8) & 0xFFu);
    b[off + 2] = (uint8_t)((v >> 16) & 0xFFu);
    b[off + 3] = (uint8_t)((v >> 24) & 0xFFu);
}

static size_t push_res_sec(uint8_t *b, size_t *p, uint32_t recsize, uint32_t nbytes)
{
    put_u32_le(b, *p, recsize);
    put_u32_le(b, *p + 4, nbytes);
    *p += 8;
    size_t rec = *p;
    *p += nbytes;
    memset(b + *p, 0xAA, REALMRUN_SAGE_SECTION_TRAILER);
    *p += REALMRUN_SAGE_SECTION_TRAILER;
    return rec;
}

static void put_node_cols(uint8_t *b, size_t *o, const uint32_t cols[11], size_t payload_len)
{
    for (unsigned k = 0; k < 11; k++)
        put_u32_le(b, *o + k * 4u, cols[k]);
    *o += 44u;
    if (payload_len > 0) {
        memset(b + *o, 0, payload_len);
        *o += payload_len;
    }
}

static void test_chrome_from_res(void)
{
    /* Build a synthetic War3.RES containing Sections 0..10 and Section 11
     * (Blob 6 / SetupScr.pcx) with multi-class S-M3-02b records:
     * - cls=1  (132 B: 44 + 88) id=1 (slot 0 cycler at 48, 80, 46x45)
     * - cls=4  (176 B: 44 + 132) id=60 (radio button at 462, 40, 140x16)
     * - cls=5  (172 B: 44 + 128) id=64 (checkbox at 462, 130, 140x16)
     * - cls=11 (104 B: 44 + 60)  id=66 (slider at 459, 178, 134x15)
     * - cls=17 (24 B sprite)     id=25 (slot 0 icon -> Sec 2 rec 1: 45x44)
     * - cls=18 (108 B: 44 + 64)  id=58 ("Options" at 466, 22)
     * - cls=19 (44 B dynamic)    id=57 (title centered at 231, 18),
     *                            id=49 (slot 0 name at 98, 76),
     *                            id=65 (help centered at 528, 464)
     * - cls=21 (176 B: 44 + 132) id=69 (btn_start at 458, 430, 136x32),
     *                            id=70 (btn_back  at 458, 394, 136x32),
     *                            id=71 (btn_same  at 458, 340, 136x32)
     */
    uint8_t buf[8192];
    memset(buf, 0, sizeof(buf));
    memcpy(buf, "[SAGE40]", 8);
    put_u32_le(buf, 0x08, 1);
    put_u32_le(buf, 0x10, 1);  /* 1 font */
    put_u32_le(buf, 0x14, 40);
    put_u32_le(buf, 0x18, 40);
    put_u32_le(buf, 0x28 + 0x1c, 1);
    memcpy(buf + 0x28 + 0x20, "Arial", 6);
    size_t p = 40 + 40;

    push_res_sec(buf, &p, 60, 120); /* Sec 0 */
    push_res_sec(buf, &p, 52, 104); /* Sec 1 */
    size_t s2 = push_res_sec(buf, &p, 32, 64); /* Sec 2: 2 sprite records */
    put_u32_le(buf, s2 + 32 + 16, 45);
    put_u32_le(buf, s2 + 32 + 20, 44);
    size_t s3 = push_res_sec(buf, &p, 20, 40); /* Sec 3: canvas 640x480 */
    put_u32_le(buf, s3 + 8, 640);
    put_u32_le(buf, s3 + 12, 480);
    push_res_sec(buf, &p, 32, 64);  /* Sec 4 */
    for (int sec = 5; sec <= 10; sec++)
        push_res_sec(buf, &p, 44, 44); /* Sec 5..10 dummy 1-node screens */

    /* Sec 11: multi-class SetupScr.pcx blob */
    uint32_t sec11_bytes = 132u + 176u + 172u + 104u + 24u + 108u +
                           3u * 44u + 3u * 176u;
    size_t s11 = push_res_sec(buf, &p, sec11_bytes, sec11_bytes);
    size_t o = s11;
    uint32_t c[11];

    /* cls=1 id=1 slot 0 cycler */
    memset(c, 0, sizeof(c));
    c[0] = 1; c[1] = 1; c[2] = 48; c[3] = 80; c[9] = 46; c[10] = 45;
    put_node_cols(buf, &o, c, 88);

    /* cls=4 id=60 radio */
    memset(c, 0, sizeof(c));
    c[0] = 4; c[1] = 60; c[2] = 462; c[3] = 40; c[9] = 140; c[10] = 16;
    put_node_cols(buf, &o, c, 132);

    /* cls=5 id=64 checkbox */
    memset(c, 0, sizeof(c));
    c[0] = 5; c[1] = 64; c[2] = 462; c[3] = 130; c[9] = 140; c[10] = 16;
    put_node_cols(buf, &o, c, 128);

    /* cls=11 id=66 slider */
    memset(c, 0, sizeof(c));
    c[0] = 11; c[1] = 66; c[2] = 459; c[3] = 178; c[9] = 134; c[10] = 15;
    put_node_cols(buf, &o, c, 60);

    /* cls=17 id=25 sprite (24 B: 6 u32s) */
    put_u32_le(buf, o + 0,  17);
    put_u32_le(buf, o + 4,  25);
    put_u32_le(buf, o + 8,  48);
    put_u32_le(buf, o + 12, 80);
    put_u32_le(buf, o + 16, 0);
    put_u32_le(buf, o + 20, 1); /* Sec 2 rec 1 */
    o += 24;

    /* cls=18 id=58 Options header */
    memset(c, 0, sizeof(c));
    c[0] = 18; c[1] = 58; c[2] = 466; c[3] = 22; c[5] = 120; c[6] = 14;
    put_node_cols(buf, &o, c, 64);

    /* cls=19 id=57 title (centered) */
    memset(c, 0, sizeof(c));
    c[0] = 19; c[1] = 57; c[2] = 231; c[3] = 18; c[5] = 200; c[6] = 14; c[9] = 1;
    put_node_cols(buf, &o, c, 0);

    /* cls=19 id=49 slot 0 name */
    memset(c, 0, sizeof(c));
    c[0] = 19; c[1] = 49; c[2] = 98; c[3] = 76; c[5] = 90; c[6] = 12;
    put_node_cols(buf, &o, c, 0);

    /* cls=19 id=65 help bar (centered) */
    memset(c, 0, sizeof(c));
    c[0] = 19; c[1] = 65; c[2] = 528; c[3] = 464; c[5] = 160; c[6] = 12; c[9] = 1;
    put_node_cols(buf, &o, c, 0);

    /* cls=21 id=69, 70, 71 scroll push-buttons (c[5]=1, c[6]=122 sprite idx; w,h in cols 9,10) */
    memset(c, 0, sizeof(c));
    c[0] = 21; c[1] = 69; c[2] = 458; c[3] = 430; c[4] = 1; c[5] = 1; c[6] = 122; c[9] = 136; c[10] = 32;
    put_node_cols(buf, &o, c, 132);
    c[0] = 21; c[1] = 70; c[2] = 458; c[3] = 394; c[4] = 1; c[5] = 1; c[6] = 122; c[9] = 136; c[10] = 32;
    put_node_cols(buf, &o, c, 132);
    c[0] = 21; c[1] = 71; c[2] = 458; c[3] = 340; c[4] = 1; c[5] = 1; c[6] = 122; c[9] = 136; c[10] = 32;
    put_node_cols(buf, &o, c, 132);

    CHECK(o - s11 == sec11_bytes);

    realmrun_sage_res sres;
    CHECK(realmrun_sage_res_parse(buf, p, &sres) == REALMRUN_OK);

    realmrun_ui *ui = calloc(1, sizeof(*ui));
    CHECK(ui != NULL);
    realmrun_ui_opts uopts;
    memset(&uopts, 0, sizeof(uopts));
    uopts.payload_fn = realmrun_ui_s_m3_02b_payload;
    CHECK(realmrun_ui_build(ui, &sres, &uopts) == REALMRUN_OK);

    const realmrun_ui_screen *sec11 =
        realmrun_ui_find_section(ui, REALMRUN_SETUP_SEC11_INDEX);
    CHECK(sec11 != NULL && sec11->node_count == 12);
    CHECK(realmrun_ui_find_node(ui, sec11, 69u) != NULL);
    CHECK(realmrun_ui_find_node(ui, sec11, 999u) == NULL);

    realmrun_setup_chrome_layout ly;
    realmrun_setup_chrome_from_res(&ly, ui, sec11);
    CHECK(ly.from_res == 1);
    CHECK(ly.slots[0].cycler.x == 48 && ly.slots[0].cycler.y == 80 &&
          ly.slots[0].cycler.w == 46 && ly.slots[0].cycler.h == 45);
    CHECK(ly.slots[0].name.x == 98 && ly.slots[0].name.y == 76);
    CHECK(ly.title_text.x == 231 && ly.title_text.y == 18);
    CHECK(ly.options_hdr.x == 466 && ly.options_hdr.y == 22);
    CHECK(ly.help_bar.x == 528 && ly.help_bar.y == 464);
    CHECK(ly.btn_start.x == 458 && ly.btn_start.y == 430 &&
          ly.btn_start.w == 136 && ly.btn_start.h == 32);
    CHECK(ly.btn_back.x  == 458 && ly.btn_back.y  == 394);
    CHECK(ly.btn_same.x  == 458 && ly.btn_same.y  == 340);

    free(ui);
}

static void test_chrome_render_procedural_and_pcx(void)
{
    realmrun_seats m;
    realmrun_seats_init(&m, 6);
    add_distinct_pads(&m, 2);
    realmrun_seats_prefill(&m, REALMRUN_AI_KNIGHT);
    CHECK(realmrun_seats_set_side_meta(&m, 0, "Sirians", 0, 1) == REALMRUN_OK);
    CHECK(realmrun_seats_set_side_meta(&m, 1, "Lord Bane", 7, 1) == REALMRUN_OK);

    realmrun_setup_screen s;
    realmrun_setup_init(&s, &m, REALMRUN_AI_KNIGHT);

    uint8_t *fb = calloc(REALMRUN_SETUP_FB_W * REALMRUN_SETUP_FB_H, 1);
    uint8_t pal[768];
    CHECK(fb != NULL);

    /* 1. Procedural chrome (bg_art == NULL) */
    realmrun_setup_chrome_config cfg = {
        .bg_art = NULL,
        .layout = NULL,
        .scenario_title = "ERYTHEA",
    };
    realmrun_setup_render_chrome(&s, &cfg, fb,
                                 REALMRUN_SETUP_FB_W, REALMRUN_SETUP_FB_H,
                                 REALMRUN_SETUP_FB_W, pal);

    /* Slot 0 colour at palette index 16 is White (235, 235, 235) */
    CHECK(pal[3 * 16 + 0] == 235 && pal[3 * 16 + 1] == 235 && pal[3 * 16 + 2] == 235);
    /* Background pixel at (0, 0) is col_bg (1); panel interior at (35, 65) is non-bg */
    CHECK(fb[0] == 1);
    CHECK(fb[65 * REALMRUN_SETUP_FB_W + 35] != 1);

    /* 2. PCX background chrome (bg_art != NULL) */
    uint8_t *pcx_px = calloc(REALMRUN_SETUP_FB_W * REALMRUN_SETUP_FB_H, 1);
    CHECK(pcx_px != NULL);
    memset(pcx_px, 42, REALMRUN_SETUP_FB_W * REALMRUN_SETUP_FB_H);
    realmrun_pcx art;
    memset(&art, 0, sizeof(art));
    art.width  = REALMRUN_SETUP_FB_W;
    art.height = REALMRUN_SETUP_FB_H;
    art.pixels = pcx_px;
    for (int i = 0; i < 256; i++) {
        art.palette[3 * i + 0] = (uint8_t)i;
        art.palette[3 * i + 1] = (uint8_t)((i * 3) & 0xFF);
        art.palette[3 * i + 2] = (uint8_t)((i * 7) & 0xFF);
    }
    cfg.bg_art = &art;
    memset(pal, 0, sizeof(pal));
    realmrun_setup_render_chrome(&s, &cfg, fb,
                                 REALMRUN_SETUP_FB_W, REALMRUN_SETUP_FB_H,
                                 REALMRUN_SETUP_FB_W, pal);
    CHECK(memcmp(pal, art.palette, 768) == 0);
    /* Top-left corner (0, 0) is untouched PCX background (index 42) */
    CHECK(fb[0] == 42);

    free(pcx_px);
    free(fb);
}

int main(void)
{
    test_six_pads_six_humans();
    test_three_pads_max_three();
    test_zero_pads_one_kmt();
    test_hotplug_live_limit();
    test_navigation();
    test_cycle_full_ring();
    test_start_gating();
    test_reorder();
    test_same_as_last_roundtrip();
    test_labels_and_dump();
    test_chrome_default_layout_and_hit();
    test_chrome_from_res();
    test_chrome_render_procedural_and_pcx();
    TEST_EXIT();
}
