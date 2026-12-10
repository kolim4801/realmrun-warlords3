/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "credits_screen.h"

/* --- static credit table (mirrors docs/CREDITS.md, same order) ---------- */

/* Entry 2's attribution text + URL are the permission-mandated wording and must
 * stay verbatim (REALMRUN_CREDITS_W3CP_*). The rest is realmrun-own ASCII that
 * mirrors the docs/CREDITS.md rows; tests/test_credits_screen.c asserts the W3CP
 * row stays in sync with docs/CREDITS.md. No original game strings here. */
static const realmrun_credit_entry g_credits[] = {
    /* 1 */ { "realmrun - unofficial native engine; contributors per git history",
              NULL },                       /* repository URL once public */
    /* 2 */ { REALMRUN_CREDITS_W3CP_ATTRIB " - fixes and tweaks reimplemented natively",
              REALMRUN_CREDITS_W3CP_URL },
    /* 3 */ { "Mod authors of the default set: Frontier - PlanewalkerTanthos; "
              "The Huge Wars / The Elves Return - Stephen Hand",
              NULL },
    /* 4 */ { "Warlords III: Darklords Rising (c) Strategic Studies Group - "
              "\"Warlords\" is a trademark of its owner; realmrun is not affiliated",
              NULL },
    /* 5 */ { "Third-party libraries: SDL2, optional SDL2_ttf, libvorbis, "
              "optional FFmpeg (see licence notices)",
              NULL },
    /* 6 */ { "Liberation Sans (metric-compatible Arial substitute) - "
              "(c) Red Hat, SIL OFL 1.1",
              "https://github.com/liberationfonts" },
};

#define CREDITS_ENTRY_COUNT ((int)(sizeof(g_credits) / sizeof(g_credits[0])))

const realmrun_credit_entry *realmrun_credits_entries(size_t *count)
{
    if (count) *count = (size_t)CREDITS_ENTRY_COUNT;
    return g_credits;
}

int realmrun_credits_line_count(void)
{
    int n = 0;
    for (int i = 0; i < CREDITS_ENTRY_COUNT; i++)
        n += g_credits[i].url ? 2 : 1;      /* text line + optional url line */
    return n;
}

const char *realmrun_credits_line_text(int i)
{
    if (i < 0) return "";
    int line = 0;
    for (int e = 0; e < CREDITS_ENTRY_COUNT; e++) {
        if (line == i) return g_credits[e].text;
        line++;
        if (g_credits[e].url) {
            if (line == i) return g_credits[e].url;
            line++;
        }
    }
    return "";                              /* past the end */
}

/* --- settings-screen credit line --------------------------------------- */

const char *realmrun_credits_settings_line(void)
{
    /* Single plain-text line; the URL is shown verbatim (the engine opens no
     * network connection). Attribution + URL both verbatim per the permission. */
    return REALMRUN_CREDITS_W3CP_ATTRIB " - " REALMRUN_CREDITS_W3CP_URL;
}

int realmrun_credits_settings_shown_always(void)
{
    return 1;   /* unconditional: shown whether codepatch_fixes is on or off */
}

/* --- lifecycle --------------------------------------------------------- */

void realmrun_credits_init(realmrun_credits_screen *s, int visible_lines)
{
    if (!s) return;
    s->visible = visible_lines < 1 ? 1 : visible_lines;
    s->top = 0;
}

/* --- queries ----------------------------------------------------------- */

int realmrun_credits_top(const realmrun_credits_screen *s)
{
    return s ? s->top : 0;
}

int realmrun_credits_max_top(const realmrun_credits_screen *s)
{
    if (!s) return 0;
    int m = realmrun_credits_line_count() - s->visible;
    return m > 0 ? m : 0;
}

const char *realmrun_credits_visible_line(const realmrun_credits_screen *s, int row)
{
    if (!s || row < 0 || row >= s->visible) return "";
    return realmrun_credits_line_text(s->top + row);
}

/* --- actions ----------------------------------------------------------- */

void realmrun_credits_scroll(realmrun_credits_screen *s, int delta)
{
    if (!s) return;
    int next = s->top + delta;
    int max = realmrun_credits_max_top(s);
    if (next < 0) next = 0;
    if (next > max) next = max;
    s->top = next;
}

realmrun_credits_result realmrun_credits_apply(realmrun_credits_screen *s,
                                               realmrun_credits_action act)
{
    if (!s) return REALMRUN_CREDITS_RESULT_NONE;

    switch (act) {
        case REALMRUN_CREDITS_ACT_UP:
        case REALMRUN_CREDITS_ACT_DOWN: {
            int before = s->top;
            realmrun_credits_scroll(s, act == REALMRUN_CREDITS_ACT_DOWN ? 1 : -1);
            return s->top != before ? REALMRUN_CREDITS_RESULT_SCROLL
                                    : REALMRUN_CREDITS_RESULT_NONE;
        }
        case REALMRUN_CREDITS_ACT_BACK:
            return REALMRUN_CREDITS_RESULT_BACK;
    }
    return REALMRUN_CREDITS_RESULT_NONE;
}
