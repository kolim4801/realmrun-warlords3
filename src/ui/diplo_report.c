/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "diplo_report.h"

#include <stdio.h>  /* snprintf */

/* --- realmrun-own band labels (NOT the original mood texts, LEGAL §3/§4) ---
 * Nine labels for band 0 (least ire, "best") .. band 8 (most ire, "worst"),
 * invented for this engine. The original game shows its own 9 mood strings here;
 * those are never reproduced (the FORMATS prose names the SHAPE -- 9 bands best
 * to worst -- not the strings). Keep this array length in lockstep with
 * REALMRUN_DIPLO_BAND_COUNT. */
static const char *const g_band_label[REALMRUN_DIPLO_BAND_COUNT] = {
    "Calm",        /* 0: ire < 5 (vanilla) / == 0 (F-03) */
    "Cordial",     /* 1 */
    "Guarded",     /* 2 */
    "Uneasy",      /* 3 */
    "Wary",        /* 4 */
    "Irritated",   /* 5 */
    "Resentful",   /* 6 */
    "Belligerent", /* 7 */
    "Hostile",     /* 8: ire >= 90 */
};

int realmrun_diplo_report_band(const realmrun_codepatch *cfg, int ire)
{
    /* Vanilla bands come straight from the read-only core module. */
    int band = realmrun_diplo_band(ire);

    /* F-03 ("Warlords III Code Patch by trixy", `diplomacy-mod`): the first
     * ("best") band means ire 0 EXACTLY -- band edge < 1 (vanilla first edge
     * is < 5). So ire 1..4 (vanilla band 0) move up into band 1; every other
     * edge is unchanged. A NULL cfg / inactive F-03 leaves vanilla bands. */
    if (cfg && realmrun_codepatch_enabled(cfg, REALMRUN_CODEPATCH_F03)) {
        if (ire > 0 && band < 1) {
            band = 1;
        }
    }
    return band;
}

realmrun_diplo_report_eligibility
realmrun_diplo_report_eligibility_for(const realmrun_codepatch *cfg, int perm_bias)
{
    if (!cfg || !realmrun_codepatch_enabled(cfg, REALMRUN_CODEPATCH_F03)) {
        return REALMRUN_DIPLO_REPORT_ELIG_NONE;
    }
    if (perm_bias > 0) {
        return REALMRUN_DIPLO_REPORT_ELIG_NONE;
    }
    if (perm_bias == 0) {
        return REALMRUN_DIPLO_REPORT_ELIG_PEACE;
    }
    return REALMRUN_DIPLO_REPORT_ELIG_ALLIANCE;
}

uint8_t realmrun_diplo_report_color(int band, realmrun_diplo_report_eligibility elig)
{
    int b = band;
    if (b < 0) {
        b = 0;
    } else if (b >= REALMRUN_DIPLO_BAND_COUNT) {
        b = REALMRUN_DIPLO_BAND_COUNT - 1;
    }
    switch (elig) {
        case REALMRUN_DIPLO_REPORT_ELIG_PEACE:
            return (uint8_t)REALMRUN_DIPLO_REPORT_COLOR_PEACE;
        case REALMRUN_DIPLO_REPORT_ELIG_ALLIANCE:
            return (uint8_t)REALMRUN_DIPLO_REPORT_COLOR_ALLIANCE;
        case REALMRUN_DIPLO_REPORT_ELIG_NONE:
        default:
            return (uint8_t)(REALMRUN_DIPLO_REPORT_COLOR_BAND0 - (unsigned int)b);
    }
}

const char *realmrun_diplo_report_band_label(int band)
{
    if (band < 0 || band >= REALMRUN_DIPLO_BAND_COUNT) {
        return "";
    }
    return g_band_label[band];
}

const char *realmrun_diplo_report_relation_label(realmrun_diplo_relation rel)
{
    switch (rel) {
        case REALMRUN_DIPLO_PEACE:  return "Peace";
        case REALMRUN_DIPLO_WAR:    return "War";
        case REALMRUN_DIPLO_ALLIED: return "Allied";
    }
    return "";
}

const char *realmrun_diplo_report_eligibility_label(realmrun_diplo_report_eligibility e)
{
    switch (e) {
        case REALMRUN_DIPLO_REPORT_ELIG_NONE:     return "none";
        case REALMRUN_DIPLO_REPORT_ELIG_PEACE:    return "peace";
        case REALMRUN_DIPLO_REPORT_ELIG_ALLIANCE: return "alliance";
    }
    return "";
}

/* --- build ------------------------------------------------------------- */

void realmrun_diplo_report_build(realmrun_diplo_report *rep,
                                 const realmrun_diplo_state *st,
                                 int viewer,
                                 const unsigned char *live,
                                 const realmrun_codepatch *cfg)
{
    if (!rep) {
        return;
    }
    rep->viewer = viewer;
    rep->row_count = 0;

    /* An invalid viewer / NULL state yields an empty report. relation_of and
     * disposition are themselves NULL/out-of-range safe, but gating here keeps
     * the row set honest (no rows against a non-existent viewer). */
    if (!st || viewer < 0 || viewer >= st->side_count ||
        viewer >= REALMRUN_DIPLO_MAX_SIDES) {
        return;
    }

    for (int m = 0; m < st->side_count && m < REALMRUN_DIPLO_MAX_SIDES; m++) {
        if (m == viewer) {
            continue;                       /* skip self */
        }
        if (live && !live[m]) {
            continue;                       /* skip a side the caller marks dead */
        }

        realmrun_diplo_report_row *r = &rep->rows[rep->row_count];
        int perm_bias = realmrun_diplo_perm_bias(st, m, viewer); /* listed_side -> viewer_side */
        r->side = m;
        r->relation = realmrun_diplo_relation_of(st, viewer, m);
        r->ire = realmrun_diplo_disposition(st, viewer, m);
        r->band = realmrun_diplo_report_band(cfg, r->ire);
        r->label = realmrun_diplo_report_band_label(r->band);
        r->eligibility = realmrun_diplo_report_eligibility_for(cfg, perm_bias);
        r->color = realmrun_diplo_report_color(r->band, r->eligibility);
        rep->row_count++;
    }
}

int realmrun_diplo_report_row_count(const realmrun_diplo_report *rep)
{
    return rep ? rep->row_count : 0;
}

void realmrun_diplo_report_row_text(const realmrun_diplo_report *rep, int i,
                                    char *buf, size_t cap)
{
    if (!buf || cap == 0) {
        return;
    }
    buf[0] = '\0';
    if (!rep || i < 0 || i >= rep->row_count) {
        return;
    }
    const realmrun_diplo_report_row *r = &rep->rows[i];
    /* All-ASCII, realmrun-own layout; snprintf never overflows `buf`. */
    snprintf(buf, cap, "Side %d: %s - %s (ire %d)",
             r->side,
             realmrun_diplo_report_relation_label(r->relation),
             realmrun_diplo_report_band_label(r->band),
             r->ire);
}

/* --- screen (credits_screen.* pattern) --------------------------------- */

void realmrun_diplo_report_screen_init(realmrun_diplo_report_screen *s,
                                       const realmrun_diplo_report *rep,
                                       int visible_lines)
{
    if (!s) {
        return;
    }
    s->rep = rep;
    s->visible = visible_lines < 1 ? 1 : visible_lines;
    s->top = 0;
}

int realmrun_diplo_report_screen_line_count(const realmrun_diplo_report_screen *s)
{
    if (!s || !s->rep) {
        return 0;
    }
    return s->rep->row_count;
}

int realmrun_diplo_report_screen_top(const realmrun_diplo_report_screen *s)
{
    return s ? s->top : 0;
}

int realmrun_diplo_report_screen_max_top(const realmrun_diplo_report_screen *s)
{
    if (!s) {
        return 0;
    }
    int m = realmrun_diplo_report_screen_line_count(s) - s->visible;
    return m > 0 ? m : 0;
}

void realmrun_diplo_report_screen_visible_line(const realmrun_diplo_report_screen *s,
                                               int row, char *buf, size_t cap)
{
    if (!buf || cap == 0) {
        return;
    }
    buf[0] = '\0';
    if (!s || row < 0 || row >= s->visible) {
        return;
    }
    realmrun_diplo_report_row_text(s->rep, s->top + row, buf, cap);
}

void realmrun_diplo_report_screen_scroll(realmrun_diplo_report_screen *s, int delta)
{
    if (!s) {
        return;
    }
    /* Widen before adding: an extreme delta must clamp, not overflow int. */
    long long next = (long long)s->top + (long long)delta;
    int max = realmrun_diplo_report_screen_max_top(s);
    if (next < 0) {
        next = 0;
    }
    if (next > max) {
        next = max;
    }
    s->top = (int)next;
}

realmrun_diplo_report_result
realmrun_diplo_report_screen_apply(realmrun_diplo_report_screen *s,
                                   realmrun_diplo_report_action act)
{
    if (!s) {
        return REALMRUN_DIPLO_REPORT_RESULT_NONE;
    }
    switch (act) {
        case REALMRUN_DIPLO_REPORT_ACT_UP:
        case REALMRUN_DIPLO_REPORT_ACT_DOWN: {
            int before = s->top;
            realmrun_diplo_report_screen_scroll(
                s, act == REALMRUN_DIPLO_REPORT_ACT_DOWN ? 1 : -1);
            return s->top != before ? REALMRUN_DIPLO_REPORT_RESULT_SCROLL
                                    : REALMRUN_DIPLO_REPORT_RESULT_NONE;
        }
        case REALMRUN_DIPLO_REPORT_ACT_BACK:
            return REALMRUN_DIPLO_REPORT_RESULT_BACK;
    }
    return REALMRUN_DIPLO_REPORT_RESULT_NONE;
}
