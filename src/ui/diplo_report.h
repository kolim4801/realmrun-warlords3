/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_DIPLO_REPORT_H
#define REALMRUN_DIPLO_REPORT_H

#include <stddef.h>
#include <stdint.h>

#include "../core/diplomacy.h" /* read-only consumer: state, relation, bands */
#include "../core/codepatch.h" /* W3CP F-03 gate (diplomacy-mod) */

/* Diplomatic Report VIEW-MODEL + screen (T-M5-04b + 12c-colours, MASTER-PLAN
 * T-M5-04 / BACKLOG 12c). A layout-agnostic model over the diplomacy state in
 * src/core/diplomacy.{c,h} (consumed read-only): for a chosen viewing side it
 * lists, in side order, each OTHER live side with its relation (war/peace/allied)
 * toward the viewer, the viewer's ire toward it, the Diplomatic-Report ire band
 * index (realmrun_diplo_band, F-03 aware -- see below) and a realmrun-OWN neutral
 * band label. The screen half flattens the model to scrollable text rows exactly
 * the way src/ui/credits_screen.{c,h} does (pure C11, no SDL, no heap).
 *
 * ===================== NO ORIGINAL STRINGS (LEGAL §3/§4) =================
 * FORMATS §S-M5-W3CP F-03 says the vanilla report shows 9 "mood texts" from best
 * to worst. Those original strings are NEVER reproduced here. The band labels
 * below (realmrun_diplo_report_band_label) are realmrun-OWN wording invented for
 * this engine (e.g. "Calm" .. "Hostile"); they are a clean-room substitute, not a
 * translation or copy of the original mood texts. Likewise the relation words are
 * plain English ("War"/"Peace"/"Allied"), not game strings.
 *
 * ============================ W3CP F-03 HOOK =============================
 * F-03 ("Warlords III Code Patch by trixy", `diplomacy-mod`, active iff the
 * codepatch master AND its group are on, BACKLOG 12c / 12c-colours) changes TWO
 * things in the report:
 *   1. coloured eligibility from perm_bias = i8(bias_word[listed_side][viewer_side] & 0xFF):
 *      - perm_bias > 0:  NONE     (normal ire colour 0x4c - band)
 *      - perm_bias == 0: PEACE    (blue palette index 0x2b)
 *      - perm_bias < 0:  ALLIANCE (green palette index 0x3b)
 *   2. band 0 ("Calm") is shown only at ire == 0 (edge < 1 instead of vanilla
 *      < 5), moving ire 1..4 into band 1 ("Cordial").
 * When `cfg` is NULL, master is off, or `diplomacy-mod` is off, vanilla bands
 * are used and eligibility is NONE (normal ire band colour 0x4c - band). */

/* ---- view-model ---------------------------------------------------------- */

/* Palette colour indices for Diplomatic Report rows (FORMATS §S-M5-W3CP-b Q2). */
#define REALMRUN_DIPLO_REPORT_COLOR_BAND0    0x4cu /* 76: band 0; band b is 0x4c - b (0x4c..0x44) */
#define REALMRUN_DIPLO_REPORT_COLOR_PEACE    0x2bu /* 43: blue (peace-eligible under F-03) */
#define REALMRUN_DIPLO_REPORT_COLOR_ALLIANCE 0x3bu /* 59: green (alliance-eligible under F-03) */

/* Peace=blue / alliance=green eligibility for the F-03 coloured report
 * ("Warlords III Code Patch by trixy", 12c-colours). */
typedef enum {
    REALMRUN_DIPLO_REPORT_ELIG_NONE = 0,
    REALMRUN_DIPLO_REPORT_ELIG_UNKNOWN = REALMRUN_DIPLO_REPORT_ELIG_NONE,
    REALMRUN_DIPLO_REPORT_ELIG_PEACE,
    REALMRUN_DIPLO_REPORT_ELIG_ALLIANCE,
} realmrun_diplo_report_eligibility;

/* One report row: another side as seen from the viewer. */
typedef struct {
    int side;                              /* the other side's id (0..MAX-1) */
    realmrun_diplo_relation relation;      /* viewer's relation to this side */
    int ire;                               /* d(viewer->side), 0..100 */
    int band;                              /* report band index 0..8 (F-03 aware) */
    const char *label;                     /* realmrun-own neutral band label */
    realmrun_diplo_report_eligibility eligibility; /* NONE / PEACE / ALLIANCE */
    uint8_t color;                         /* palette index: 0x4c - band, 0x2b, or 0x3b */
} realmrun_diplo_report_row;

/* The built report. Rows are in ascending side order, self and non-live sides
 * skipped; `row_count` <= live sides minus the viewer. Caller-allocated. */
typedef struct {
    int viewer;                            /* the viewing side id */
    int row_count;
    realmrun_diplo_report_row rows[REALMRUN_DIPLO_MAX_SIDES];
} realmrun_diplo_report;

/* The report ire band for `ire`, F-03 aware. Vanilla (NULL `cfg` / F-03 inactive)
 * returns realmrun_diplo_band(ire) unchanged. When F-03 is active the ONLY change
 * is the documented one: the first band means ire 0 exactly (edge <1), so ire
 * 1..4 move from band 0 up into band 1; all other edges are unchanged. */
int realmrun_diplo_report_band(const realmrun_codepatch *cfg, int ire);

/* F-03 eligibility for a row whose listed side has signed permanent bias
 * `perm_bias` toward the viewing side (`i8(bias[listed_side][viewer_side] & 0xFF)`).
 * Returns ELIG_NONE when `cfg` is NULL or F-03 is disabled; when F-03 is enabled,
 * returns ELIG_NONE for perm_bias > 0, ELIG_PEACE for perm_bias == 0, and
 * ELIG_ALLIANCE for perm_bias < 0. */
realmrun_diplo_report_eligibility
realmrun_diplo_report_eligibility_for(const realmrun_codepatch *cfg, int perm_bias);

/* Palette colour byte for `band` (clamped 0..8) and `elig`: 0x2b for PEACE,
 * 0x3b for ALLIANCE, and 0x4c - band for NONE. */
uint8_t realmrun_diplo_report_color(int band, realmrun_diplo_report_eligibility elig);

/* realmrun-OWN neutral label for band index 0..8 (best..worst). Returns a
 * borrowed static string; "" for an out-of-range band. NOT an original mood
 * text (LEGAL §3/§4). */
const char *realmrun_diplo_report_band_label(int band);

/* realmrun-own word for a relation ("War"/"Peace"/"Allied"); "" out of range. */
const char *realmrun_diplo_report_relation_label(realmrun_diplo_relation rel);

/* Human-readable word for an eligibility value ("none"/"peace"/"alliance");
 * "" for out of range. */
const char *realmrun_diplo_report_eligibility_label(realmrun_diplo_report_eligibility e);

/* Build the report for `viewer` from `st` (read-only). `live`, if non-NULL, is a
 * REALMRUN_DIPLO_MAX_SIDES-long mask: side m is included only when live[m] != 0
 * (diplomacy itself has no "eliminated" concept, so the caller supplies which
 * sides are still in play). `live == NULL` treats every side 0..side_count-1 as
 * live. The viewer and any non-live / out-of-range side are skipped. `cfg` gates
 * F-03 (see header banner). NULL `rep` is a no-op; NULL / invalid `st` / invalid
 * `viewer` yield an empty report (row_count 0). */
void realmrun_diplo_report_build(realmrun_diplo_report *rep,
                                 const realmrun_diplo_state *st,
                                 int viewer,
                                 const unsigned char *live,
                                 const realmrun_codepatch *cfg);

/* Rows in the built report (0 for NULL). */
int realmrun_diplo_report_row_count(const realmrun_diplo_report *rep);

/* Format report row `i` into `buf` (always NUL-terminated when cap > 0). Writes
 * "" for an out-of-range `i` / NULL inputs. No heap; never overflows `buf`. */
void realmrun_diplo_report_row_text(const realmrun_diplo_report *rep, int i,
                                    char *buf, size_t cap);

/* ---- screen (credits_screen.* pattern) ----------------------------------- */

/* Abstract UI actions (same vocabulary as credits_screen). */
typedef enum {
    REALMRUN_DIPLO_REPORT_ACT_UP = 0,  /* scroll one line toward the top */
    REALMRUN_DIPLO_REPORT_ACT_DOWN,    /* scroll one line toward the bottom */
    REALMRUN_DIPLO_REPORT_ACT_BACK,    /* leave the screen */
} realmrun_diplo_report_action;

/* Result of a single action (an intent for the caller). */
typedef enum {
    REALMRUN_DIPLO_REPORT_RESULT_NONE = 0, /* nothing happened (scroll at a bound) */
    REALMRUN_DIPLO_REPORT_RESULT_SCROLL,   /* the line offset moved */
    REALMRUN_DIPLO_REPORT_RESULT_BACK,     /* Back chosen -> caller leaves */
} realmrun_diplo_report_result;

/* Scrollable window over a built report's rows (one line per row). `rep` is a
 * BORROWED pointer to a caller-owned report that must outlive the screen; `top`
 * is the first visible line clamped to [0, max_top]; `visible` is the window
 * height in lines (>= 1). No heap. */
typedef struct {
    const realmrun_diplo_report *rep;
    int top;
    int visible;
} realmrun_diplo_report_screen;

/* Bind the screen over `rep` with a window of `visible_lines` (clamped to >= 1).
 * `rep` may be NULL (an empty screen). NULL-safe on `s`. */
void realmrun_diplo_report_screen_init(realmrun_diplo_report_screen *s,
                                       const realmrun_diplo_report *rep,
                                       int visible_lines);

/* Total scrollable lines (= row_count; 0 for NULL / no report). */
int realmrun_diplo_report_screen_line_count(const realmrun_diplo_report_screen *s);

int realmrun_diplo_report_screen_top(const realmrun_diplo_report_screen *s); /* 0 for NULL */

/* Largest valid `top`: max(0, line_count - visible). 0 for NULL. */
int realmrun_diplo_report_screen_max_top(const realmrun_diplo_report_screen *s);

/* Format the `row`-th VISIBLE line (line top+row) into `buf`; "" when `row` is
 * out of the window or past the end, or for NULL. Never overflows `buf`. */
void realmrun_diplo_report_screen_visible_line(const realmrun_diplo_report_screen *s,
                                               int row, char *buf, size_t cap);

/* Scroll by `delta` lines (negative = up), clamping `top` to [0, max_top].
 * No-op (and safe) for NULL. */
void realmrun_diplo_report_screen_scroll(realmrun_diplo_report_screen *s, int delta);

/* Apply one abstract action and return the resulting intent (credits_screen
 * semantics): UP/DOWN scroll one line and return SCROLL only when `top` moved
 * (NONE at a bound); BACK returns BACK. NONE for NULL. */
realmrun_diplo_report_result
realmrun_diplo_report_screen_apply(realmrun_diplo_report_screen *s,
                                   realmrun_diplo_report_action act);

#endif
