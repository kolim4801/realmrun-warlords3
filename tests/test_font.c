/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "test_util.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "../src/ui/font.h"

/* T-M3-04a font layer: the pure-C fixed-cell fallback font — deterministic
 * metrics, measuring, single-line layout (left/centre/right), clip + ellipsis,
 * the registry, and drawing into the 8-bit indexed framebuffer. No SDL, no game
 * bytes: everything is synthetic. */

#define W REALMRUN_UI_CANVAS_W
#define H REALMRUN_UI_CANVAS_H

static void test_metrics(void)
{
    realmrun_font f;
    realmrun_font_fallback(&f, 3, 8, 12);
    CHECK(f.id == 3);
    CHECK(f.metrics.max_advance == 8);
    CHECK(f.metrics.line_height == 12);
    CHECK(f.metrics.descent == 12 / 5);          /* 2 */
    CHECK(f.metrics.ascent == 12 - 12 / 5);      /* 10 */
    CHECK(f.ops && f.ops->glyph_advance && f.ops->draw_glyph);
    CHECK(f.ops->glyph_advance(&f, 'A') == 8);
    CHECK(f.ops->glyph_advance(&f, ' ') == 8);   /* space advances too */

    /* Degenerate cell sizes are clamped to >= 1 (no divide-by-zero / 0-advance). */
    realmrun_font z;
    realmrun_font_fallback(&z, 0, 0, 0);
    CHECK(z.metrics.max_advance == 1 && z.metrics.line_height == 1);
}

static void test_measure(void)
{
    realmrun_font f;
    realmrun_font_fallback(&f, 1, 8, 12);
    CHECK(realmrun_font_measure(&f, "AB", 2) == 16);
    CHECK(realmrun_font_text_width(&f, "ABC") == 24);
    CHECK(realmrun_font_text_width(&f, "") == 0);
    /* Measuring stops at an embedded NUL even if len says more. */
    CHECK(realmrun_font_measure(&f, "A\0CDE", 5) == 8);
}

static void test_layout_align(void)
{
    realmrun_font f;
    realmrun_font_fallback(&f, 1, 8, 12);
    realmrun_ui_rect rect = { 0, 0, 100, 12 };
    char out[64];

    realmrun_font_line l = realmrun_font_layout(&f, "ABC", rect,
                                                REALMRUN_FONT_ALIGN_LEFT, out, sizeof(out));
    CHECK(l.width == 24 && !l.ellipsized);
    CHECK(l.x == 0);
    CHECK(strcmp(out, "ABC") == 0);
    CHECK(l.length == 3);
    CHECK(l.y_top == 0 && l.baseline == 10); /* centred: (12-12)/2=0, +ascent */

    l = realmrun_font_layout(&f, "ABC", rect, REALMRUN_FONT_ALIGN_CENTER, out, sizeof(out));
    CHECK(l.x == (100 - 24) / 2); /* 38 */

    l = realmrun_font_layout(&f, "ABC", rect, REALMRUN_FONT_ALIGN_RIGHT, out, sizeof(out));
    CHECK(l.x == 100 - 24); /* 76 */

    /* Vertical centring within a taller rect. */
    realmrun_ui_rect tall = { 0, 100, 100, 40 };
    l = realmrun_font_layout(&f, "A", tall, REALMRUN_FONT_ALIGN_LEFT, out, sizeof(out));
    CHECK(l.y_top == 100 + (40 - 12) / 2);
    CHECK(l.baseline == l.y_top + 10);
}

static void test_ellipsis(void)
{
    realmrun_font f;
    realmrun_font_fallback(&f, 1, 8, 12);
    char out[64];

    /* 40px rect = 5 cells. "ABCDEFGH" (64px) overflows; "..." is 24px (3 cells),
     * leaving 16px = 2 cells -> "AB" + "..." = "AB..." (40px). */
    realmrun_ui_rect rect = { 0, 0, 40, 12 };
    realmrun_font_line l = realmrun_font_layout(&f, "ABCDEFGH", rect,
                                                REALMRUN_FONT_ALIGN_LEFT, out, sizeof(out));
    CHECK(l.ellipsized == 1);
    CHECK(strcmp(out, "AB...") == 0);
    CHECK(l.width == 40);
    CHECK(l.length == 5);

    /* A string that exactly fits is not ellipsised. */
    l = realmrun_font_layout(&f, "ABCDE", rect, REALMRUN_FONT_ALIGN_LEFT, out, sizeof(out));
    CHECK(!l.ellipsized && strcmp(out, "ABCDE") == 0 && l.width == 40);

    /* Too narrow for even "..." -> empty output. */
    realmrun_ui_rect tiny = { 0, 0, 16, 12 };
    l = realmrun_font_layout(&f, "ABCDEFGH", tiny, REALMRUN_FONT_ALIGN_LEFT, out, sizeof(out));
    CHECK(l.length == 0 && out[0] == '\0' && !l.ellipsized);

    /* Short output buffer is still NUL-terminated and never overruns. */
    char small[4];
    l = realmrun_font_layout(&f, "ABCDE", rect, REALMRUN_FONT_ALIGN_LEFT, small, sizeof(small));
    CHECK(small[3] == '\0' && strlen(small) <= 3);
}

static void test_registry(void)
{
    realmrun_font_registry r;
    realmrun_font_registry_init(&r);
    CHECK(realmrun_font_get(&r, 0) == NULL); /* empty */

    realmrun_font a, b;
    realmrun_font_fallback(&a, 3, 8, 12);
    realmrun_font_fallback(&b, 7, 6, 10);
    CHECK(realmrun_font_register(&r, &a) == REALMRUN_OK);
    CHECK(realmrun_font_register(&r, &b) == REALMRUN_OK);
    CHECK(r.count == 2);

    const realmrun_font *g = realmrun_font_get(&r, 7);
    CHECK(g && g->id == 7 && g->metrics.max_advance == 6);
    /* Unmapped id -> first registered font (never NULL once non-empty). */
    g = realmrun_font_get(&r, 99);
    CHECK(g && g->id == 3);

    /* Re-registering the same id replaces in place (count unchanged). */
    realmrun_font a2;
    realmrun_font_fallback(&a2, 3, 16, 20);
    CHECK(realmrun_font_register(&r, &a2) == REALMRUN_OK);
    CHECK(r.count == 2);
    g = realmrun_font_get(&r, 3);
    CHECK(g && g->metrics.max_advance == 16);

    /* Fill to capacity then overflow. */
    realmrun_font_registry full;
    realmrun_font_registry_init(&full);
    for (uint32_t i = 0; i < REALMRUN_FONT_MAX; i++) {
        realmrun_font fi;
        realmrun_font_fallback(&fi, i, 8, 12);
        CHECK(realmrun_font_register(&full, &fi) == REALMRUN_OK);
    }
    realmrun_font over;
    realmrun_font_fallback(&over, 999, 8, 12);
    CHECK(realmrun_font_register(&full, &over) == REALMRUN_E_OVERRUN);

    CHECK(realmrun_font_register(&r, NULL) == REALMRUN_E_INVALID);
}

static void test_draw(void)
{
    realmrun_font f;
    realmrun_font_fallback(&f, 1, 8, 12);
    uint8_t *fb = calloc((size_t)W * H, 1);
    CHECK(fb != NULL);
    if (!fb) return;

    realmrun_ui_rect rect = { 0, 0, 100, 12 };
    realmrun_font_line l = realmrun_font_draw(&f, fb, W, H, "A B", rect,
                                              REALMRUN_FONT_ALIGN_LEFT, 42);
    CHECK(l.length == 3);
    /* 'A' box is the inset [1,7) x [1,11): an interior pixel is coloured. */
    CHECK(fb[(size_t)5 * W + 3] == 42);
    /* The cell border / corner is left as background. */
    CHECK(fb[0] == 0);
    /* The space (cell index 1, x in [8,16)) draws nothing. */
    CHECK(fb[(size_t)5 * W + 12] == 0);
    /* The third glyph 'B' (cell 2, x in [16,24)) is drawn again. */
    CHECK(fb[(size_t)5 * W + 19] == 42);

    /* Drawing hard against the right edge stays inside the framebuffer (ASan
     * catches any over-write; the layout also truncates to the rect width). */
    memset(fb, 0, (size_t)W * H);
    realmrun_ui_rect edge = { W - 40, 0, 40, 12 };
    realmrun_font_draw(&f, fb, W, H, "ABCDEFGH", edge, REALMRUN_FONT_ALIGN_LEFT, 7);
    int any = 0;
    for (int x = W - 40; x < W; x++) if (fb[(size_t)5 * W + x] == 7) any = 1;
    CHECK(any == 1);

    free(fb);
}

int main(void)
{
    test_metrics();
    test_measure();
    test_layout_align();
    test_ellipsis();
    test_registry();
    test_draw();
    TEST_EXIT();
}
