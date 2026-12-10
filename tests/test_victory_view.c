/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "test_util.h"

#include <string.h>

#include "../src/ui/victory_view.h"
#include "../src/core/codepatch.h"
#include "../src/core/city.h"

/* BACKLOG 12g / FORMATS §S-M5-W3CP F-08 (print-conquered-city), MASTER-PLAN
 * T-M5-05: the city-conquest Victory view-model. Pure C11, no SDL, no game
 * data -- every conquest is a plain struct built here.
 *
 * What is asserted: the F-08 gate (NULL / master-off / group-off => vanilla, on
 * => level line); that the vanilla view is exactly 3 lines with no level line
 * and F-08 adds a 4th level line; the level edge cases (1..3 numbered, 0 /
 * out-of-range "unknown"); neutral vs player owner wording; the unnamed-city
 * fallback; NULL / bounds safety of every entry point; and that a long name is
 * truncated into the bounded buffer without overflow (ASan/UBSan). */

/* === F-08 gate: NULL / master-off / group-off vs on ===================== */

static void test_shows_level_gate(void)
{
    realmrun_codepatch on, moff, goff;
    realmrun_codepatch_defaults(&on);         /* master + print-conquered-city on */
    CHECK(realmrun_victory_view_shows_level(&on) == 1);
    CHECK(realmrun_codepatch_enabled(&on, REALMRUN_CODEPATCH_F08) == 1);

    realmrun_codepatch_defaults(&moff);
    moff.master = 0;                          /* master off => vanilla exactly */
    CHECK(realmrun_victory_view_shows_level(&moff) == 0);

    realmrun_codepatch_defaults(&goff);
    goff.group[REALMRUN_CODEPATCH_G_PRINT_CONQUERED_CITY] = 0; /* group off */
    CHECK(realmrun_victory_view_shows_level(&goff) == 0);

    /* NULL cfg is vanilla too (and must not crash). */
    CHECK(realmrun_victory_view_shows_level(NULL) == 0);
}

/* === vanilla build: 3 lines, no level line ============================== */

static void test_build_vanilla(void)
{
    realmrun_victory_conquest c = {
        .city_index = 7,
        .city_name  = "Marthos",
        .new_owner  = 2,
        .prev_owner = 1,
        .level      = 3,
    };

    /* NULL cfg == F-08 off == master-off cfg: all vanilla (no level line). */
    realmrun_codepatch off;
    realmrun_codepatch_defaults(&off);
    off.master = 0;

    realmrun_victory_view vnull, voff;
    realmrun_victory_view_build(&vnull, &c, NULL);
    realmrun_victory_view_build(&voff, &c, &off);

    CHECK(vnull.line_count == 3);
    CHECK(vnull.shows_level == 0);
    CHECK(realmrun_victory_view_line_count(&vnull) == 3);
    CHECK(voff.line_count == 3);
    CHECK(voff.shows_level == 0);

    /* city line names the city; owner lines name the sides. */
    CHECK(strstr(realmrun_victory_view_line_text(&vnull, 0), "Marthos") != NULL);
    CHECK(strstr(realmrun_victory_view_line_text(&vnull, 1), "side 2") != NULL);
    CHECK(strstr(realmrun_victory_view_line_text(&vnull, 2), "side 1") != NULL);

    /* no level line exists in the vanilla view. */
    CHECK(realmrun_victory_view_line_text(&vnull, 3)[0] == '\0');
    for (int i = 0; i < vnull.line_count; i++)
        CHECK(strstr(realmrun_victory_view_line_text(&vnull, i), "level") == NULL);
}

/* === F-08 on: 4th line states the level ================================= */

static void test_build_f08(void)
{
    realmrun_codepatch on;
    realmrun_codepatch_defaults(&on);

    realmrun_victory_conquest c = {
        .city_index = 0, .city_name = "Ironford",
        .new_owner = 3, .prev_owner = 0 /* neutral */, .level = 2,
    };

    realmrun_victory_view v;
    realmrun_victory_view_build(&v, &c, &on);

    CHECK(v.shows_level == 1);
    CHECK(v.line_count == 4);
    CHECK(realmrun_victory_view_line_count(&v) == 4);

    /* the first 3 lines are identical to vanilla; the 4th is the level line. */
    CHECK(strstr(realmrun_victory_view_line_text(&v, 0), "Ironford") != NULL);
    CHECK(strcmp(realmrun_victory_view_line_text(&v, 3), "City level: 2") == 0);

    /* a neutral previous owner reads "neutral", not "side 0". */
    CHECK(strstr(realmrun_victory_view_line_text(&v, 2), "neutral") != NULL);
    CHECK(strstr(realmrun_victory_view_line_text(&v, 2), "side") == NULL);
}

/* === level edge cases: 1..3 numbered, 0 / out-of-range "unknown" ======== */

static void test_level_edges(void)
{
    realmrun_codepatch on;
    realmrun_codepatch_defaults(&on);

    struct { uint8_t level; const char *want; } cases[] = {
        { 1,   "City level: 1" },
        { 2,   "City level: 2" },
        { 3,   "City level: 3" },
        { 0,   "City level: unknown" },   /* 0 rare / undefined (FORMATS open) */
        { 4,   "City level: unknown" },   /* out of the 1..3 tier range */
        { 255, "City level: unknown" },
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        realmrun_victory_conquest c = {
            .city_index = 0, .city_name = "C", .new_owner = 1,
            .prev_owner = 2, .level = cases[i].level,
        };
        realmrun_victory_view v;
        realmrun_victory_view_build(&v, &c, &on);
        CHECK(v.line_count == 4);
        CHECK(strcmp(realmrun_victory_view_line_text(&v, 3), cases[i].want) == 0);
    }
}

/* === unnamed-city fallback (NULL / "" name) ============================= */

static void test_unnamed_fallback(void)
{
    realmrun_victory_conquest cn = {
        .city_index = 0, .city_name = NULL, .new_owner = 1, .prev_owner = 2, .level = 1,
    };
    realmrun_victory_conquest ce = {
        .city_index = 0, .city_name = "", .new_owner = 1, .prev_owner = 2, .level = 1,
    };

    realmrun_victory_view vn, ve;
    realmrun_victory_view_build(&vn, &cn, NULL);
    realmrun_victory_view_build(&ve, &ce, NULL);

    /* both fall back to the same realmrun-own placeholder, never empty. */
    CHECK(vn.line_count == 3);
    CHECK(realmrun_victory_view_line_text(&vn, 0)[0] != '\0');
    CHECK(strcmp(realmrun_victory_view_line_text(&vn, 0),
                 realmrun_victory_view_line_text(&ve, 0)) == 0);
    /* the placeholder is NOT the literal string "(null)" from a bad %s. */
    CHECK(strstr(realmrun_victory_view_line_text(&vn, 0), "(null)") == NULL);
}

/* === apply: CLOSE -> CLOSE, others / NULL -> NONE ======================= */

static void test_apply(void)
{
    realmrun_victory_conquest c = {
        .city_index = 0, .city_name = "X", .new_owner = 1, .prev_owner = 0, .level = 1,
    };
    realmrun_victory_view v;
    realmrun_victory_view_build(&v, &c, NULL);

    CHECK(realmrun_victory_view_apply(&v, REALMRUN_VICTORY_ACT_CLOSE) ==
          REALMRUN_VICTORY_RESULT_CLOSE);
    CHECK(realmrun_victory_view_apply(NULL, REALMRUN_VICTORY_ACT_CLOSE) ==
          REALMRUN_VICTORY_RESULT_NONE);
}

/* === NULL / invalid safety ============================================== */

static void test_null_safety(void)
{
    /* build: NULL view is a no-op. */
    realmrun_victory_view_build(NULL, NULL, NULL);   /* no crash */

    /* NULL conquest -> empty view, but the gate still fills shows_level. */
    realmrun_codepatch on;
    realmrun_codepatch_defaults(&on);
    realmrun_victory_view v;
    realmrun_victory_view_build(&v, NULL, &on);
    CHECK(v.line_count == 0);
    CHECK(v.shows_level == 1);
    CHECK(realmrun_victory_view_line_count(&v) == 0);

    /* line_count / line_text tolerate NULL + out-of-range. */
    CHECK(realmrun_victory_view_line_count(NULL) == 0);
    CHECK(realmrun_victory_view_line_text(NULL, 0)[0] == '\0');
    CHECK(realmrun_victory_view_line_text(&v, 0)[0] == '\0');   /* empty view */
    CHECK(realmrun_victory_view_line_text(&v, -1)[0] == '\0');
    CHECK(realmrun_victory_view_line_text(&v, 999)[0] == '\0');
}

/* === bounds: a long name truncates into the fixed buffer, no overflow ==== */

static void test_bounds(void)
{
    /* A name far longer than REALMRUN_VICTORY_LINE_MAX must be truncated and
     * every line NUL-terminated within its buffer (ASan/UBSan catch overflow). */
    char big[256];
    memset(big, 'A', sizeof(big) - 1);
    big[sizeof(big) - 1] = '\0';

    realmrun_codepatch on;
    realmrun_codepatch_defaults(&on);
    realmrun_victory_conquest c = {
        .city_index = 0, .city_name = big, .new_owner = 123456,
        .prev_owner = 654321, .level = 3,
    };
    realmrun_victory_view v;
    realmrun_victory_view_build(&v, &c, &on);

    CHECK(v.line_count == 4);
    for (int i = 0; i < v.line_count; i++) {
        size_t n = strlen(v.line[i]);
        CHECK(n < (size_t)REALMRUN_VICTORY_LINE_MAX);   /* fits + NUL-terminated */
    }
    /* the level line is unaffected by the oversized name. */
    CHECK(strcmp(realmrun_victory_view_line_text(&v, 3), "City level: 3") == 0);
}

int main(void)
{
    test_shows_level_gate();
    test_build_vanilla();
    test_build_f08();
    test_level_edges();
    test_unnamed_fallback();
    test_apply();
    test_null_safety();
    test_bounds();
    TEST_EXIT();
}
