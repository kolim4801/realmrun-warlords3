/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "test_util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/ui/credits_screen.h"

/* BACKLOG 12l credits screen + settings attribution: the static docs/CREDITS.md-
 * mirroring table, its scrollable window, the settings credit line and the
 * permission obligation (W3CP attribution + ModDB URL, shown regardless of the
 * codepatch_fixes switch). Pure C11, no SDL, no game data (D-006). */

/* Does any flattened credit line contain `needle`? */
static int any_line_has(const char *needle)
{
    int n = realmrun_credits_line_count();
    for (int i = 0; i < n; i++)
        if (strstr(realmrun_credits_line_text(i), needle)) return 1;
    return 0;
}

/* === permission obligation: W3CP attribution + URL ===================== */

static void test_w3cp_attribution_present(void)
{
    /* In the in-game credits screen rows: both the exact attribution and the
     * ModDB URL appear (entry 2). */
    CHECK(any_line_has(REALMRUN_CREDITS_W3CP_ATTRIB));
    CHECK(any_line_has(REALMRUN_CREDITS_W3CP_URL));

    /* In the settings-screen credit line: attribution AND URL on one line. */
    const char *sl = realmrun_credits_settings_line();
    CHECK(sl != NULL);
    CHECK(strstr(sl, REALMRUN_CREDITS_W3CP_ATTRIB) != NULL);
    CHECK(strstr(sl, REALMRUN_CREDITS_W3CP_URL) != NULL);
}

static void test_shown_regardless_of_codepatch(void)
{
    /* The attribution is an unconditional obligation: the settings line is shown
     * whether codepatch_fixes is on or off (the module carries no codepatch
     * state; the line and flag are constant). */
    CHECK(realmrun_credits_settings_shown_always() == 1);
    /* "codepatch off" case: the flag still reports shown, and the line still
     * carries the attribution + URL. */
    const char *sl = realmrun_credits_settings_line();
    CHECK(strstr(sl, REALMRUN_CREDITS_W3CP_ATTRIB) != NULL);
    CHECK(strstr(sl, REALMRUN_CREDITS_W3CP_URL) != NULL);
}

/* === table shape + line flattening ===================================== */

static void test_table_and_lines(void)
{
    size_t count = 0;
    const realmrun_credit_entry *e = realmrun_credits_entries(&count);
    CHECK(e != NULL);
    CHECK(count == 6);                         /* docs/CREDITS.md entries 1..6 */

    /* line_count = one per entry text + one per non-NULL url. */
    int expect = 0;
    for (size_t i = 0; i < count; i++)
        expect += e[i].url ? 2 : 1;
    CHECK(realmrun_credits_line_count() == expect);

    /* entry 2 (W3CP) contributes a text line then a url line. */
    CHECK(strstr(realmrun_credits_line_text(1), REALMRUN_CREDITS_W3CP_ATTRIB) != NULL);
    CHECK(strcmp(realmrun_credits_line_text(2), REALMRUN_CREDITS_W3CP_URL) == 0);

    /* out-of-range line indices are the empty string, never NULL. */
    CHECK(realmrun_credits_line_text(-1)[0] == '\0');
    CHECK(realmrun_credits_line_text(realmrun_credits_line_count())[0] == '\0');
    CHECK(realmrun_credits_line_text(9999)[0] == '\0');
}

/* === scrolling + clamping ============================================== */

static void test_scroll_clamping(void)
{
    int total = realmrun_credits_line_count();

    /* a small window so there is something to scroll. */
    realmrun_credits_screen s;
    realmrun_credits_init(&s, 3);
    CHECK(s.visible == 3);
    CHECK(realmrun_credits_top(&s) == 0);
    CHECK(realmrun_credits_max_top(&s) == total - 3);

    /* scrolling up at the top is clamped (no move) and reports NONE. */
    CHECK(realmrun_credits_apply(&s, REALMRUN_CREDITS_ACT_UP) ==
          REALMRUN_CREDITS_RESULT_NONE);
    CHECK(realmrun_credits_top(&s) == 0);

    /* one line down moves and reports SCROLL; the window follows top. */
    CHECK(realmrun_credits_apply(&s, REALMRUN_CREDITS_ACT_DOWN) ==
          REALMRUN_CREDITS_RESULT_SCROLL);
    CHECK(realmrun_credits_top(&s) == 1);
    CHECK(strcmp(realmrun_credits_visible_line(&s, 0),
                 realmrun_credits_line_text(1)) == 0);

    /* run off the bottom: top clamps at max_top, extra DOWN reports NONE. */
    for (int i = 0; i < total + 5; i++)
        realmrun_credits_apply(&s, REALMRUN_CREDITS_ACT_DOWN);
    CHECK(realmrun_credits_top(&s) == total - 3);
    CHECK(realmrun_credits_apply(&s, REALMRUN_CREDITS_ACT_DOWN) ==
          REALMRUN_CREDITS_RESULT_NONE);

    /* visible_line past the end of the list is "". */
    realmrun_credits_init(&s, total + 10);     /* window bigger than the list */
    CHECK(realmrun_credits_max_top(&s) == 0);   /* nothing to scroll */
    CHECK(realmrun_credits_visible_line(&s, total)[0] == '\0');
    /* row outside the window is "". */
    CHECK(realmrun_credits_visible_line(&s, total + 10)[0] == '\0');

    /* explicit scroll() clamps both directions. */
    realmrun_credits_init(&s, 2);
    realmrun_credits_scroll(&s, -100);
    CHECK(realmrun_credits_top(&s) == 0);
    realmrun_credits_scroll(&s, 1000);
    CHECK(realmrun_credits_top(&s) == realmrun_credits_max_top(&s));
}

/* === back action ======================================================= */

static void test_back_action(void)
{
    realmrun_credits_screen s;
    realmrun_credits_init(&s, 4);
    CHECK(realmrun_credits_apply(&s, REALMRUN_CREDITS_ACT_BACK) ==
          REALMRUN_CREDITS_RESULT_BACK);
    CHECK(realmrun_credits_top(&s) == 0);      /* back does not scroll */
}

/* === NULL-safety ======================================================= */

static void test_null_safety(void)
{
    /* every function taking a screen tolerates NULL. */
    CHECK(realmrun_credits_top(NULL) == 0);
    CHECK(realmrun_credits_max_top(NULL) == 0);
    CHECK(realmrun_credits_visible_line(NULL, 0)[0] == '\0');
    CHECK(realmrun_credits_apply(NULL, REALMRUN_CREDITS_ACT_DOWN) ==
          REALMRUN_CREDITS_RESULT_NONE);
    realmrun_credits_scroll(NULL, 3);          /* no crash */
    realmrun_credits_init(NULL, 5);            /* no crash */

    /* init clamps a non-positive window to >= 1. */
    realmrun_credits_screen s;
    realmrun_credits_init(&s, 0);
    CHECK(s.visible == 1);
    realmrun_credits_init(&s, -7);
    CHECK(s.visible == 1);
}

/* === sync with docs/CREDITS.md ========================================= */

/* The table must not drift from the spec doc: read docs/CREDITS.md (located via
 * the REALMRUN_SOURCE_DIR compile definition) and assert the W3CP attribution
 * and URL that the credits table/settings line use are present verbatim. */
static void test_in_sync_with_credits_doc(void)
{
#ifdef REALMRUN_SOURCE_DIR
    char path[1024];
    int w = snprintf(path, sizeof(path), "%s/docs/CREDITS.md", REALMRUN_SOURCE_DIR);
    CHECK(w > 0 && (size_t)w < sizeof(path));

    FILE *f = fopen(path, "rb");
    CHECK(f != NULL);
    if (!f) return;

    /* slurp the whole (small) file into a heap buffer. */
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    CHECK(sz > 0);
    char *buf = malloc((size_t)sz + 1);
    CHECK(buf != NULL);
    if (!buf) { fclose(f); return; }
    size_t got = fread(buf, 1, (size_t)sz, f);
    buf[got] = '\0';
    fclose(f);

    /* the permission-mandated attribution + URL appear in the doc. */
    CHECK(strstr(buf, REALMRUN_CREDITS_W3CP_ATTRIB) != NULL);
    CHECK(strstr(buf, REALMRUN_CREDITS_W3CP_URL) != NULL);

    free(buf);
#else
    /* No source dir compiled in: still assert the constants are consistent
     * between the table and the settings line (weaker, build-independent). */
    CHECK(any_line_has(REALMRUN_CREDITS_W3CP_ATTRIB));
    CHECK(strstr(realmrun_credits_settings_line(), REALMRUN_CREDITS_W3CP_URL) != NULL);
#endif
}

int main(void)
{
    test_w3cp_attribution_present();
    test_shown_regardless_of_codepatch();
    test_table_and_lines();
    test_scroll_clamping();
    test_back_action();
    test_null_safety();
    test_in_sync_with_credits_doc();
    TEST_EXIT();
}
