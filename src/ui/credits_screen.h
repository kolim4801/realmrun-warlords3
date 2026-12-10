/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_CREDITS_SCREEN_H
#define REALMRUN_CREDITS_SCREEN_H

#include <stddef.h>

/* Credits SCREEN CONTROLLER (BACKLOG 12l, from docs/CREDITS.md).
 *
 * A layout-agnostic view-model over a STATIC credit table that mirrors
 * docs/CREDITS.md (realmrun authorship/licence, the Warlords III Code Patch
 * attribution required by docs/legal/trixy-W3CP-permission-2026-10-30.md, the
 * mod authors, the trademark disclaimer and the third-party libraries). The
 * table is the model of truth; this controller only offers a scrollable window
 * over the flattened text lines plus a back action, exactly the way
 * setup_screen.* exposes the new-game setup rows.
 *
 * Pure C11, no SDL, no heap: the table is static const, every line is a borrowed
 * string literal, and the controller is this small struct. Nothing allocates.
 * A renderer binds line index -> glyph row; the realmrun-ui --credits consumer
 * and the tests just read the lines.
 *
 * W3CP attribution (permission obligation). The wording below must stay EXACTLY
 * "Warlords III Code Patch by trixy" with the ModDB link, unchanged and never
 * translated, in the in-game credits (this screen), the settings screen
 * (realmrun_credits_settings_line) and README.md. It may be preceded/followed by
 * a short description of what was reimplemented (permission §Obligation); it is
 * shown regardless of the codepatch_fixes switch (see
 * realmrun_credits_settings_shown_always). */

/* The permission-required W3CP attribution text and link. These are the only
 * externally-mandated strings in this module; everything else is realmrun-own
 * ASCII. Exposed as macros so the credits table, the settings line and the
 * tests all reference one definition. */
#define REALMRUN_CREDITS_W3CP_ATTRIB "Warlords III Code Patch by trixy"
#define REALMRUN_CREDITS_W3CP_URL    "https://www.moddb.com/mods/warlords-iii-code-patch"

/* One credit entry (mirrors a docs/CREDITS.md row). `url` is NULL when the row
 * has no link. Each entry renders as its `text` line plus, when present, the
 * `url` on its own following line. */
typedef struct {
    const char *text;
    const char *url;    /* NULL = no link row */
} realmrun_credit_entry;

/* Abstract UI actions (same vocabulary as setup_screen). */
typedef enum {
    REALMRUN_CREDITS_ACT_UP = 0,   /* scroll one line toward the top */
    REALMRUN_CREDITS_ACT_DOWN,     /* scroll one line toward the bottom */
    REALMRUN_CREDITS_ACT_BACK,     /* leave the screen */
} realmrun_credits_action;

/* Result of a single action (an intent for the caller, like setup_screen). */
typedef enum {
    REALMRUN_CREDITS_RESULT_NONE = 0, /* nothing happened (scroll already at a bound) */
    REALMRUN_CREDITS_RESULT_SCROLL,   /* the line offset moved */
    REALMRUN_CREDITS_RESULT_BACK,     /* Back chosen -> caller leaves the screen */
} realmrun_credits_result;

/* Scrollable view over the flattened credit lines. `top` is the first visible
 * line (clamped to [0, max_top]); `visible` is the window height in lines. */
typedef struct {
    int top;
    int visible;
} realmrun_credits_screen;

/* ---- static credit table ------------------------------------------------- */

/* The credit entries, in docs/CREDITS.md order. `*count` gets the entry count.
 * Returns a borrowed pointer to static storage (never NULL). */
const realmrun_credit_entry *realmrun_credits_entries(size_t *count);

/* Total number of flattened text lines (one per entry text + one per non-NULL
 * url). Static; independent of any screen. */
int realmrun_credits_line_count(void);

/* Text of flattened line `i` (0..line_count-1); "" for out-of-range `i`. */
const char *realmrun_credits_line_text(int i);

/* ---- settings-screen credit line ----------------------------------------- */

/* The single-line W3CP attribution + URL shown on the settings screen next to
 * the codepatch_fixes switch (docs/settings-inventory.md §"realmrun settings
 * screen - credit"). Contains REALMRUN_CREDITS_W3CP_ATTRIB and
 * REALMRUN_CREDITS_W3CP_URL verbatim. Returns a borrowed static string. */
const char *realmrun_credits_settings_line(void);

/* Whether the settings credit line is shown regardless of codepatch_fixes being
 * on or off. Always returns 1: the attribution is an unconditional permission
 * obligation. The permission doc itself only says "next to the codepatch_fixes
 * switch" (not explicit on the on/off case), but docs/settings-inventory.md
 * §credit IS explicit ("visible whether the switch is on or off"); the
 * permission-doc silence is logged as a (?) question in HANDOFF-LOG. */
int realmrun_credits_settings_shown_always(void);

/* ---- lifecycle ----------------------------------------------------------- */

/* Bind the controller with a window of `visible_lines` (clamped to >= 1).
 * Scroll offset starts at the top. */
void realmrun_credits_init(realmrun_credits_screen *s, int visible_lines);

/* ---- queries ------------------------------------------------------------- */

int realmrun_credits_top(const realmrun_credits_screen *s);      /* 0 for NULL */

/* Largest valid `top`: max(0, line_count - visible). 0 for NULL. */
int realmrun_credits_max_top(const realmrun_credits_screen *s);

/* Text of the `row`-th VISIBLE line (0..visible-1), i.e. line top+row; "" when
 * `row` is out of the window or past the end, or for NULL. */
const char *realmrun_credits_visible_line(const realmrun_credits_screen *s, int row);

/* ---- actions ------------------------------------------------------------- */

/* Scroll by `delta` lines (negative = up), clamping `top` to [0, max_top].
 * No-op (and safe) for NULL. */
void realmrun_credits_scroll(realmrun_credits_screen *s, int delta);

/* Apply one abstract action and return the resulting intent. UP/DOWN scroll one
 * line and return SCROLL only when `top` actually moved (NONE when already at a
 * bound); BACK returns BACK. NONE for NULL. */
realmrun_credits_result realmrun_credits_apply(realmrun_credits_screen *s,
                                               realmrun_credits_action act);

#endif
