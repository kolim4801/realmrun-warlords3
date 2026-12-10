/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "test_util.h"

#include <limits.h>
#include <string.h>

#include "../src/ui/diplo_report.h"
#include "../src/core/diplomacy.h"
#include "../src/core/codepatch.h"

/* T-M5-04b / BACKLOG 12c: the Diplomatic Report view-model over the read-only
 * src/core/diplomacy state and its credits_screen-style scroll window. Pure C11,
 * no SDL, no game data: every fixture is a synthetic diplomacy state built here.
 *
 * What is asserted: the ire->band mapping (vanilla + the F-03 "Trust only at ire
 * 0" edge), the realmrun-own band/relation labels, that the viewer and non-live
 * sides are skipped and the rest shown in side order with their relation + ire,
 * that the colour eligibility stays UNKNOWN (trixy Q2, never guessed), the
 * NULL-safety of every entry point, and that the screen flattens + scrolls the
 * rows into bounded buffers without overflow. */

/* === bands: vanilla + F-03 edge ======================================== */

static void test_bands_vanilla(void)
{
    /* vanilla (NULL cfg) == the core realmrun_diplo_band, at every edge. */
    for (int ire = -5; ire <= 105; ire++)
        CHECK(realmrun_diplo_report_band(NULL, ire) == realmrun_diplo_band(ire));

    /* spot the documented band edges < 5,<10,<15,<20,<30,<40,<60,<90,>=90. */
    CHECK(realmrun_diplo_report_band(NULL, 0) == 0);
    CHECK(realmrun_diplo_report_band(NULL, 4) == 0);
    CHECK(realmrun_diplo_report_band(NULL, 5) == 1);
    CHECK(realmrun_diplo_report_band(NULL, 9) == 1);
    CHECK(realmrun_diplo_report_band(NULL, 10) == 2);
    CHECK(realmrun_diplo_report_band(NULL, 89) == 7);
    CHECK(realmrun_diplo_report_band(NULL, 90) == 8);
    CHECK(realmrun_diplo_report_band(NULL, 100) == 8);
}

static void test_bands_f03(void)
{
    realmrun_codepatch on, off;
    realmrun_codepatch_defaults(&on);        /* master + diplomacy-mod on => F-03 */
    CHECK(realmrun_codepatch_enabled(&on, REALMRUN_CODEPATCH_F03) == 1);
    realmrun_codepatch_defaults(&off);
    off.master = 0;                          /* master off => vanilla exactly */
    CHECK(realmrun_codepatch_enabled(&off, REALMRUN_CODEPATCH_F03) == 0);

    /* F-03: first band means ire 0 EXACTLY; ire 1..4 move up to band 1. */
    CHECK(realmrun_diplo_report_band(&on, 0) == 0);
    for (int ire = 1; ire <= 4; ire++)
        CHECK(realmrun_diplo_report_band(&on, ire) == 1);
    /* everything from 5 up is unchanged vs vanilla. */
    for (int ire = 5; ire <= 100; ire++)
        CHECK(realmrun_diplo_report_band(&on, ire) == realmrun_diplo_band(ire));

    /* master-off cfg is vanilla: ire 1..4 stay in band 0. */
    for (int ire = 0; ire <= 4; ire++)
        CHECK(realmrun_diplo_report_band(&off, ire) == 0);

    /* a cfg with only the diplomacy-mod GROUP off (master on) is vanilla too. */
    realmrun_codepatch grp;
    realmrun_codepatch_defaults(&grp);
    grp.group[REALMRUN_CODEPATCH_G_DIPLOMACY_MOD] = 0;
    CHECK(realmrun_codepatch_enabled(&grp, REALMRUN_CODEPATCH_F03) == 0);
    CHECK(realmrun_diplo_report_band(&grp, 3) == 0);
}

/* === labels (realmrun-own, non-empty, bounded) ========================= */

static void test_labels(void)
{
    /* one label per band, best..worst; all non-empty, out-of-range -> "". */
    for (int b = 0; b < REALMRUN_DIPLO_BAND_COUNT; b++)
        CHECK(realmrun_diplo_report_band_label(b)[0] != '\0');
    CHECK(realmrun_diplo_report_band_label(-1)[0] == '\0');
    CHECK(realmrun_diplo_report_band_label(REALMRUN_DIPLO_BAND_COUNT)[0] == '\0');

    /* the two documented ends (realmrun-own wording, not the original texts). */
    CHECK(strcmp(realmrun_diplo_report_band_label(0), "Calm") == 0);
    CHECK(strcmp(realmrun_diplo_report_band_label(REALMRUN_DIPLO_BAND_COUNT - 1),
                 "Hostile") == 0);

    CHECK(strcmp(realmrun_diplo_report_relation_label(REALMRUN_DIPLO_WAR), "War") == 0);
    CHECK(strcmp(realmrun_diplo_report_relation_label(REALMRUN_DIPLO_PEACE), "Peace") == 0);
    CHECK(strcmp(realmrun_diplo_report_relation_label(REALMRUN_DIPLO_ALLIED), "Allied") == 0);

    CHECK(strcmp(realmrun_diplo_report_eligibility_label(
                     REALMRUN_DIPLO_REPORT_ELIG_NONE), "none") == 0);
    CHECK(strcmp(realmrun_diplo_report_eligibility_label(
                     REALMRUN_DIPLO_REPORT_ELIG_PEACE), "peace") == 0);
    CHECK(strcmp(realmrun_diplo_report_eligibility_label(
                     REALMRUN_DIPLO_REPORT_ELIG_ALLIANCE), "alliance") == 0);
    CHECK(realmrun_diplo_report_eligibility_label(
              (realmrun_diplo_report_eligibility)99)[0] == '\0');
}

/* Build the shared 5-side fixture: viewer 0 at war with 1, allied with 2, peace
 * with 3; side 4 present but will be marked non-live by the caller. Ire is driven
 * only through PAIR-SPECIFIC linked-city counts (+1 ire each) so no term leaks
 * between sides: ire(0->3)=3 lands in the F-03 edge band, side 1 is pushed high,
 * side 2 is pinned to 0 by the allied -100 term. */
static void make_fixture(realmrun_diplo_state *st)
{
    realmrun_diplo_init(st, 5);
    realmrun_diplo_declare_war(st, 0, 1);
    realmrun_diplo_ally(st, 0, 2);

    realmrun_diplo_snapshot snap;
    memset(&snap, 0, sizeof(snap));
    snap.side_count = 5;
    snap.linked_cities[0][1] = 40;           /* +40; with war +10 => ire 50 */
    snap.linked_cities[0][3] = 3;            /* +3 ire toward side 3 */
    realmrun_diplo_update_all(st, &snap, NULL);
}

/* === build: skip self + non-live, side order, relation + ire =========== */

static void test_build_rows(void)
{
    realmrun_diplo_state st;
    make_fixture(&st);

    unsigned char live[REALMRUN_DIPLO_MAX_SIDES] = { 1, 1, 1, 1, 0, 0, 0, 0 };

    realmrun_diplo_report rep;
    realmrun_diplo_report_build(&rep, &st, 0, live, NULL);

    /* self (0) and the non-live side 4 are skipped; 1,2,3 remain in order. */
    CHECK(rep.viewer == 0);
    CHECK(rep.row_count == 3);
    CHECK(realmrun_diplo_report_row_count(&rep) == 3);
    CHECK(rep.rows[0].side == 1);
    CHECK(rep.rows[1].side == 2);
    CHECK(rep.rows[2].side == 3);

    /* relation is the viewer's relation to each side. */
    CHECK(rep.rows[0].relation == REALMRUN_DIPLO_WAR);
    CHECK(rep.rows[1].relation == REALMRUN_DIPLO_ALLIED);
    CHECK(rep.rows[2].relation == REALMRUN_DIPLO_PEACE);

    /* ire matches the state; allied side 2 is pinned to 0 (allied -100). */
    CHECK(rep.rows[1].ire == 0);
    CHECK(rep.rows[2].ire == 3);
    CHECK(rep.rows[0].ire == realmrun_diplo_disposition(&st, 0, 1));

    /* With NULL cfg (vanilla), eligibility stays NONE and color is 0x4c - band. */
    for (int i = 0; i < rep.row_count; i++) {
        CHECK(rep.rows[i].eligibility == REALMRUN_DIPLO_REPORT_ELIG_NONE);
        CHECK(rep.rows[i].color ==
              (uint8_t)(REALMRUN_DIPLO_REPORT_COLOR_BAND0 - (unsigned int)rep.rows[i].band));
    }

    /* row text shows the relation word + band label + ire. */
    char line[128];
    realmrun_diplo_report_row_text(&rep, 0, line, sizeof(line));
    CHECK(strstr(line, "Side 1") != NULL);
    CHECK(strstr(line, "War") != NULL);
    CHECK(strstr(line, "ire") != NULL);

    /* live == NULL includes every in-range side (still skips self). */
    realmrun_diplo_report_build(&rep, &st, 0, NULL, NULL);
    CHECK(rep.row_count == 4);            /* sides 1,2,3,4 */
    CHECK(rep.rows[3].side == 4);
}

/* === F-03 on/off edge at ire 0 vs 1..4, through the built report ======== */

static void test_build_f03_edge(void)
{
    realmrun_diplo_state st;
    make_fixture(&st);
    unsigned char live[REALMRUN_DIPLO_MAX_SIDES] = { 1, 1, 1, 1, 0, 0, 0, 0 };

    realmrun_codepatch cfg;
    realmrun_codepatch_defaults(&cfg);       /* F-03 on */

    realmrun_diplo_report van, f03;
    realmrun_diplo_report_build(&van, &st, 0, live, NULL);
    realmrun_diplo_report_build(&f03, &st, 0, live, &cfg);

    /* side 3 has ire 3: vanilla band 0 ("Calm"), F-03 band 1. */
    CHECK(van.rows[2].ire == 3);
    CHECK(van.rows[2].band == 0);
    CHECK(strcmp(van.rows[2].label, "Calm") == 0);
    CHECK(f03.rows[2].band == 1);
    CHECK(strcmp(f03.rows[2].label, realmrun_diplo_report_band_label(1)) == 0);

    /* side 2 has ire 0: band 0 ("Calm") under both. */
    CHECK(van.rows[1].ire == 0);
    CHECK(van.rows[1].band == 0);
    CHECK(f03.rows[1].band == 0);
    CHECK(strcmp(f03.rows[1].label, "Calm") == 0);

    /* With F-03 on and fresh perm_bias == 0, every row is PEACE-eligible (blue 0x2b). */
    for (int i = 0; i < f03.row_count; i++) {
        CHECK(f03.rows[i].eligibility == REALMRUN_DIPLO_REPORT_ELIG_PEACE);
        CHECK(f03.rows[i].color == REALMRUN_DIPLO_REPORT_COLOR_PEACE);
    }
}

/* === W3CP F-03 colours + eligibility (12c-colours) ====================== */

static void test_w3cp_12c_colours_f03(void)
{
    realmrun_diplo_state st;
    realmrun_codepatch cfg_on, cfg_master_off, cfg_grp_off;
    realmrun_diplo_report rep;

    realmrun_codepatch_defaults(&cfg_on);
    realmrun_codepatch_defaults(&cfg_master_off);
    cfg_master_off.master = 0;
    realmrun_codepatch_defaults(&cfg_grp_off);
    cfg_grp_off.group[REALMRUN_CODEPATCH_G_DIPLOMACY_MOD] = 0;

    /* (1) With F-03 enabled, ire == 0 maps to band 0 ("Calm") and
     * ire in {1, 2, 3, 4} maps to band 1 ("Cordial"); with F-03 disabled,
     * ire in {0..4} maps to band 0 ("Calm"). */
    CHECK(realmrun_diplo_report_band(&cfg_on, 0) == 0);
    CHECK(strcmp(realmrun_diplo_report_band_label(
                     realmrun_diplo_report_band(&cfg_on, 0)), "Calm") == 0);
    for (int ire = 1; ire <= 4; ire++) {
        int b = realmrun_diplo_report_band(&cfg_on, ire);
        CHECK(b == 1);
        CHECK(strcmp(realmrun_diplo_report_band_label(b), "Cordial") == 0);
    }
    for (int ire = 0; ire <= 4; ire++) {
        CHECK(realmrun_diplo_report_band(NULL, ire) == 0);
        CHECK(realmrun_diplo_report_band(&cfg_master_off, ire) == 0);
        CHECK(realmrun_diplo_report_band(&cfg_grp_off, ire) == 0);
    }

    /* (2) With F-03 enabled, a row whose perm_bias(listed_side -> viewer_side) > 0
     * gets ELIG_NONE (ire colour 0x4c - band), perm_bias == 0 gets ELIG_PEACE
     * (blue 0x2b), and perm_bias < 0 gets ELIG_ALLIANCE (green 0x3b). */
    make_fixture(&st);
    /* viewer is 0; listed sides are 1 (ire 50 -> band 6), 2 (ire 0 -> band 0),
     * 3 (ire 3 -> band 1 under F-03). */
    realmrun_diplo_set_bias(&st, 1, 0, 5);   /* perm_bias(1->0) > 0 => ELIG_NONE */
    realmrun_diplo_set_bias(&st, 2, 0, 0);   /* perm_bias(2->0) == 0 => ELIG_PEACE */
    realmrun_diplo_set_bias(&st, 3, 0, -2);  /* perm_bias(3->0) < 0 => ELIG_ALLIANCE */

    unsigned char live[REALMRUN_DIPLO_MAX_SIDES] = { 1, 1, 1, 1, 0, 0, 0, 0 };
    realmrun_diplo_report_build(&rep, &st, 0, live, &cfg_on);
    CHECK(rep.row_count == 3);

    /* Side 1: perm_bias > 0 => ELIG_NONE, colour 0x4c - band (0x4c - 6 = 0x46) */
    CHECK(rep.rows[0].side == 1);
    CHECK(rep.rows[0].band == 6);
    CHECK(rep.rows[0].eligibility == REALMRUN_DIPLO_REPORT_ELIG_NONE);
    CHECK(rep.rows[0].color == (uint8_t)(0x4cu - 6u));

    /* Side 2: perm_bias == 0 => ELIG_PEACE, colour 0x2b (blue) */
    CHECK(rep.rows[1].side == 2);
    CHECK(rep.rows[1].eligibility == REALMRUN_DIPLO_REPORT_ELIG_PEACE);
    CHECK(rep.rows[1].color == REALMRUN_DIPLO_REPORT_COLOR_PEACE);
    CHECK(rep.rows[1].color == 0x2bu);

    /* Side 3: perm_bias < 0 => ELIG_ALLIANCE, colour 0x3b (green) */
    CHECK(rep.rows[2].side == 3);
    CHECK(rep.rows[2].eligibility == REALMRUN_DIPLO_REPORT_ELIG_ALLIANCE);
    CHECK(rep.rows[2].color == REALMRUN_DIPLO_REPORT_COLOR_ALLIANCE);
    CHECK(rep.rows[2].color == 0x3bu);

    /* Also check all 9 band base colours 0x4c - band (0x4c..0x44) */
    for (int b = 0; b < REALMRUN_DIPLO_BAND_COUNT; b++) {
        CHECK(realmrun_diplo_report_color(b, REALMRUN_DIPLO_REPORT_ELIG_NONE) ==
              (uint8_t)(0x4cu - (unsigned int)b));
    }

    /* (3) Lookup direction is bias[listed_side][viewer_side] (NOT
     * bias[viewer_side][listed_side]). Set opposite signs in the two directions: */
    realmrun_diplo_init(&st, 4);
    realmrun_diplo_set_bias(&st, 1, 0, -5);  /* listed(1) -> viewer(0): < 0 (ALLIANCE) */
    realmrun_diplo_set_bias(&st, 0, 1, +5);  /* viewer(0) -> listed(1): > 0 (NONE) */
    realmrun_diplo_set_bias(&st, 2, 0, +5);  /* listed(2) -> viewer(0): > 0 (NONE) */
    realmrun_diplo_set_bias(&st, 0, 2, -5);  /* viewer(0) -> listed(2): < 0 (ALLIANCE) */
    realmrun_diplo_report_build(&rep, &st, 0, NULL, &cfg_on);
    CHECK(rep.rows[0].side == 1);
    CHECK(rep.rows[0].eligibility == REALMRUN_DIPLO_REPORT_ELIG_ALLIANCE);
    CHECK(rep.rows[0].color == 0x3bu);
    CHECK(rep.rows[1].side == 2);
    CHECK(rep.rows[1].eligibility == REALMRUN_DIPLO_REPORT_ELIG_NONE);
    CHECK(rep.rows[1].color == 0x4cu);

    /* (4) With F-03 disabled (NULL, master off, or diplomacy-mod off),
     * eligibility is not overridden (ELIG_NONE / ire band colour only). */
    make_fixture(&st);
    realmrun_diplo_set_bias(&st, 1, 0, 0);
    realmrun_diplo_set_bias(&st, 2, 0, -3);
    realmrun_diplo_set_bias(&st, 3, 0, -10);

    const realmrun_codepatch *off_cfgs[3] = { NULL, &cfg_master_off, &cfg_grp_off };
    for (int c = 0; c < 3; c++) {
        realmrun_diplo_report_build(&rep, &st, 0, live, off_cfgs[c]);
        for (int i = 0; i < rep.row_count; i++) {
            CHECK(rep.rows[i].eligibility == REALMRUN_DIPLO_REPORT_ELIG_NONE);
            CHECK(rep.rows[i].color ==
                  (uint8_t)(0x4cu - (unsigned int)rep.rows[i].band));
        }
    }

    /* End-to-end F-02 + F-03 ("Warlords III Code Patch by trixy"):
     * listed_side(1) starts with perm_bias(1->0) = +1 (ELIG_NONE, ire colour).
     * Viewer(0) bribes listed_side(1) by 1000 gp -> update moves perm_bias to 0
     * (ELIG_PEACE, 0x2b blue); another 1000 gp (2000 total) moves perm_bias to -1
     * (ELIG_ALLIANCE, 0x3b green). */
    realmrun_diplo_init(&st, 3);
    realmrun_diplo_declare_war(&st, 0, 1);   /* +10 ire */
    realmrun_diplo_set_bias(&st, 1, 0, 1);   /* listed(1) -> viewer(0) = +1 */
    realmrun_diplo_update_all(&st, NULL, &cfg_on);
    realmrun_diplo_report_build(&rep, &st, 0, NULL, &cfg_on);
    CHECK(rep.rows[0].side == 1);
    CHECK(rep.rows[0].eligibility == REALMRUN_DIPLO_REPORT_ELIG_NONE);
    CHECK(rep.rows[0].color == (uint8_t)(0x4cu - (unsigned int)rep.rows[0].band));

    realmrun_diplo_record_bribe(&st, 0, 1, 1000);
    realmrun_diplo_update_all(&st, NULL, &cfg_on);
    CHECK(realmrun_diplo_perm_bias(&st, 1, 0) == 0);
    realmrun_diplo_report_build(&rep, &st, 0, NULL, &cfg_on);
    CHECK(rep.rows[0].eligibility == REALMRUN_DIPLO_REPORT_ELIG_PEACE);
    CHECK(rep.rows[0].color == 0x2bu);

    realmrun_diplo_record_bribe(&st, 0, 1, 1000);
    realmrun_diplo_update_all(&st, NULL, &cfg_on);
    CHECK(realmrun_diplo_perm_bias(&st, 1, 0) == -1);
    realmrun_diplo_report_build(&rep, &st, 0, NULL, &cfg_on);
    CHECK(rep.rows[0].eligibility == REALMRUN_DIPLO_REPORT_ELIG_ALLIANCE);
    CHECK(rep.rows[0].color == 0x3bu);
}

/* === screen: flatten + scroll, no overflow ============================== */

static void test_screen(void)
{
    realmrun_diplo_state st;
    make_fixture(&st);
    realmrun_diplo_report rep;
    realmrun_diplo_report_build(&rep, &st, 0, NULL, NULL);  /* 4 rows */

    realmrun_diplo_report_screen s;
    realmrun_diplo_report_screen_init(&s, &rep, 2);
    CHECK(s.visible == 2);
    CHECK(realmrun_diplo_report_screen_line_count(&s) == rep.row_count);
    CHECK(realmrun_diplo_report_screen_top(&s) == 0);
    CHECK(realmrun_diplo_report_screen_max_top(&s) == rep.row_count - 2);

    /* scrolling up at the top is clamped and reports NONE. */
    CHECK(realmrun_diplo_report_screen_apply(&s, REALMRUN_DIPLO_REPORT_ACT_UP) ==
          REALMRUN_DIPLO_REPORT_RESULT_NONE);
    CHECK(realmrun_diplo_report_screen_top(&s) == 0);

    /* the first visible line is row 0's text. */
    char a[128], b[128];
    realmrun_diplo_report_screen_visible_line(&s, 0, a, sizeof(a));
    realmrun_diplo_report_row_text(&rep, 0, b, sizeof(b));
    CHECK(strcmp(a, b) == 0);

    /* one line down moves and reports SCROLL; the window follows top. */
    CHECK(realmrun_diplo_report_screen_apply(&s, REALMRUN_DIPLO_REPORT_ACT_DOWN) ==
          REALMRUN_DIPLO_REPORT_RESULT_SCROLL);
    CHECK(realmrun_diplo_report_screen_top(&s) == 1);
    realmrun_diplo_report_screen_visible_line(&s, 0, a, sizeof(a));
    realmrun_diplo_report_row_text(&rep, 1, b, sizeof(b));
    CHECK(strcmp(a, b) == 0);

    /* run off the bottom: top clamps at max_top, extra DOWN reports NONE. */
    for (int i = 0; i < rep.row_count + 5; i++)
        realmrun_diplo_report_screen_apply(&s, REALMRUN_DIPLO_REPORT_ACT_DOWN);
    CHECK(realmrun_diplo_report_screen_top(&s) == rep.row_count - 2);
    CHECK(realmrun_diplo_report_screen_apply(&s, REALMRUN_DIPLO_REPORT_ACT_DOWN) ==
          REALMRUN_DIPLO_REPORT_RESULT_NONE);

    /* row past the window / end is "". */
    realmrun_diplo_report_screen_visible_line(&s, 2, a, sizeof(a));
    CHECK(a[0] == '\0');
    realmrun_diplo_report_screen_init(&s, &rep, rep.row_count + 10);
    CHECK(realmrun_diplo_report_screen_max_top(&s) == 0);
    realmrun_diplo_report_screen_visible_line(&s, rep.row_count, a, sizeof(a));
    CHECK(a[0] == '\0');

    /* explicit scroll clamps both directions. */
    realmrun_diplo_report_screen_init(&s, &rep, 1);
    realmrun_diplo_report_screen_scroll(&s, -100);
    CHECK(realmrun_diplo_report_screen_top(&s) == 0);
    realmrun_diplo_report_screen_scroll(&s, 1000);
    CHECK(realmrun_diplo_report_screen_top(&s) ==
          realmrun_diplo_report_screen_max_top(&s));
    /* extreme deltas clamp without signed overflow (UBSan-checked). */
    realmrun_diplo_report_screen_scroll(&s, -INT_MAX);
    realmrun_diplo_report_screen_scroll(&s, 1);
    realmrun_diplo_report_screen_scroll(&s, INT_MAX);
    CHECK(realmrun_diplo_report_screen_top(&s) ==
          realmrun_diplo_report_screen_max_top(&s));
    realmrun_diplo_report_screen_scroll(&s, INT_MIN);
    CHECK(realmrun_diplo_report_screen_top(&s) == 0);

    /* BACK returns BACK and does not scroll. */
    realmrun_diplo_report_screen_init(&s, &rep, 2);
    CHECK(realmrun_diplo_report_screen_apply(&s, REALMRUN_DIPLO_REPORT_ACT_BACK) ==
          REALMRUN_DIPLO_REPORT_RESULT_BACK);
    CHECK(realmrun_diplo_report_screen_top(&s) == 0);

    /* a tiny buffer is always NUL-terminated and never overflows (ASan). */
    char tiny[6];
    memset(tiny, 'X', sizeof(tiny));
    realmrun_diplo_report_screen_visible_line(&s, 0, tiny, sizeof(tiny));
    CHECK(memchr(tiny, '\0', sizeof(tiny)) != NULL);
    CHECK(strlen(tiny) < sizeof(tiny));
}

/* === NULL / invalid safety ============================================= */

static void test_null_safety(void)
{
    char buf[64];

    /* band / label helpers tolerate any input. */
    CHECK(realmrun_diplo_report_band(NULL, 7) == realmrun_diplo_band(7));

    /* build: NULL rep is a no-op; NULL / invalid state -> empty report. */
    realmrun_diplo_report_build(NULL, NULL, 0, NULL, NULL);  /* no crash */

    realmrun_diplo_report rep;
    realmrun_diplo_report_build(&rep, NULL, 0, NULL, NULL);
    CHECK(rep.row_count == 0);

    realmrun_diplo_state st;
    realmrun_diplo_init(&st, 4);
    realmrun_diplo_report_build(&rep, &st, 99, NULL, NULL);  /* bad viewer */
    CHECK(rep.row_count == 0);
    realmrun_diplo_report_build(&rep, &st, -1, NULL, NULL);
    CHECK(rep.row_count == 0);

    CHECK(realmrun_diplo_report_row_count(NULL) == 0);

    /* row_text tolerates NULL / bad index / zero cap. */
    realmrun_diplo_report_row_text(NULL, 0, buf, sizeof(buf));
    CHECK(buf[0] == '\0');
    realmrun_diplo_report_build(&rep, &st, 0, NULL, NULL);
    realmrun_diplo_report_row_text(&rep, -1, buf, sizeof(buf));
    CHECK(buf[0] == '\0');
    realmrun_diplo_report_row_text(&rep, 999, buf, sizeof(buf));
    CHECK(buf[0] == '\0');
    realmrun_diplo_report_row_text(&rep, 0, buf, 0);          /* no crash */
    realmrun_diplo_report_row_text(&rep, 0, NULL, 10);        /* no crash */

    /* screen entry points tolerate NULL screen / NULL report. */
    CHECK(realmrun_diplo_report_screen_top(NULL) == 0);
    CHECK(realmrun_diplo_report_screen_max_top(NULL) == 0);
    CHECK(realmrun_diplo_report_screen_line_count(NULL) == 0);
    realmrun_diplo_report_screen_scroll(NULL, 3);
    realmrun_diplo_report_screen_init(NULL, &rep, 4);
    CHECK(realmrun_diplo_report_screen_apply(NULL, REALMRUN_DIPLO_REPORT_ACT_DOWN) ==
          REALMRUN_DIPLO_REPORT_RESULT_NONE);
    buf[0] = 'X';
    realmrun_diplo_report_screen_visible_line(NULL, 0, buf, sizeof(buf));
    CHECK(buf[0] == '\0');

    realmrun_diplo_report_screen s;
    realmrun_diplo_report_screen_init(&s, NULL, 0);           /* NULL report */
    CHECK(s.visible == 1);                                    /* clamped >= 1 */
    CHECK(realmrun_diplo_report_screen_line_count(&s) == 0);
    CHECK(realmrun_diplo_report_screen_max_top(&s) == 0);
    buf[0] = 'X';
    realmrun_diplo_report_screen_visible_line(&s, 0, buf, sizeof(buf));
    CHECK(buf[0] == '\0');
}

int main(void)
{
    test_bands_vanilla();
    test_bands_f03();
    test_labels();
    test_build_rows();
    test_build_f03_edge();
    test_w3cp_12c_colours_f03();
    test_screen();
    test_null_safety();
    TEST_EXIT();
}
