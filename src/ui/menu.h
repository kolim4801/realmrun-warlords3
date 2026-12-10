/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_MENU_H
#define REALMRUN_MENU_H

#include <stddef.h>
#include <stdint.h>
#include "../core/error.h"
#include "../core/codepatch.h"
#include "ui.h"
#include "font.h"

/* Menu flow (T-M3-04a) on top of the SAGE UI engine (T-M3-03) + the font layer.
 *
 * A small state machine over three screens — main menu -> options / scenario
 * select -> back — with a back stack, pad/keyboard focus and pointer routing
 * (via the ui.h event/rect vocabulary), a scenario list, and an options model
 * bound to existing settings keys (docs/settings-inventory.md).
 *
 * Synthetic vs parsed screens. S-M3-01b leaves the per-class field map of a
 * parsed .RES screen (?), and T-M3-04a is the *first* slice (the L3 Proton
 * compare that would resolve that mapping stays open). So these three screens
 * use a SYNTHETIC built-in layout with deterministic row rects — we never guess
 * a real screen's per-class fields. Once the mapping is known, a parsed
 * realmrun_ui_screen can drive the same row model; the parse side is deliberately
 * out of scope here (documented in the HANDOFF-LOG).
 *
 * Scenario list. The list is INJECTED by the caller (realmrun_menu_add_scenario)
 * rather than scanned here: directory listing belongs to src/core (vfs/scenario,
 * which use POSIX) and the ui layer stays pure C11. The headless tool and the
 * tests do the directory walk and feed the names in.
 *
 * Pure C11, no SDL, no heap: the whole menu lives in the caller-allocated struct
 * (~10 KiB — allocate once on the heap or as static storage), and nothing in the
 * render / routing path allocates. */

#define REALMRUN_MENU_MAX_SCENARIOS 128
#define REALMRUN_MENU_NAME_MAX      64    /* scenario name slot (chars + NUL) */
#define REALMRUN_MENU_STACK_MAX     8
#define REALMRUN_MENU_VISIBLE       8     /* scenario rows shown at once */

typedef enum {
    REALMRUN_MENU_MAIN = 0,
    REALMRUN_MENU_SCENARIO,
    REALMRUN_MENU_OPTIONS,
    REALMRUN_MENU_SCREEN_COUNT
} realmrun_menu_screen;

/* Option rows (OPTIONS screen), each bound to a settings key. */
typedef enum {
    REALMRUN_MENU_OPT_CODEPATCH = 0,  /* codepatch_fixes   on|off  (master switch) */
    REALMRUN_MENU_OPT_SCALE,          /* scale             nearest|integer */
    REALMRUN_MENU_OPT_MUSIC,          /* music             on|off */
    REALMRUN_MENU_OPT_PAUSE_HIDDEN,   /* pause_when_hidden  on|off */
    REALMRUN_MENU_OPT_COUNT
} realmrun_menu_opt;

/* The settings the OPTIONS screen edits. codepatch_fixes is the real master
 * switch owned by src/core/codepatch (so toggling it stays faithful to that
 * module's semantics); the rest are the documented preset booleans/enum. */
typedef struct {
    realmrun_codepatch codepatch;   /* .master == codepatch_fixes */
    int scale_integer;              /* key `scale`: 0 = nearest, 1 = integer */
    int music_on;                   /* key `music` */
    int pause_when_hidden;          /* key `pause_when_hidden` */
} realmrun_menu_options;

/* Outcome of an activate / back / pointer-up action. */
typedef enum {
    REALMRUN_MENU_RESULT_NONE = 0,  /* nothing happened (e.g. moved focus only) */
    REALMRUN_MENU_RESULT_NAV,       /* pushed or popped a screen */
    REALMRUN_MENU_RESULT_OPTION,    /* toggled / cycled an option */
    REALMRUN_MENU_RESULT_SCENARIO,  /* a scenario was chosen (selected_scenario) */
    REALMRUN_MENU_RESULT_QUIT       /* quit requested */
} realmrun_menu_result;

typedef struct {
    realmrun_menu_screen cur;
    realmrun_menu_screen stack[REALMRUN_MENU_STACK_MAX];
    int depth;                      /* screens on the back stack (0 at root) */

    int focus;                      /* focused logical row on the current screen */

    realmrun_menu_options options;

    char scenarios[REALMRUN_MENU_MAX_SCENARIOS][REALMRUN_MENU_NAME_MAX];
    int scenario_count;
    int scenario_top;               /* first scenario row of the scroll window */
    int selected_scenario;          /* last chosen scenario (-1 = none yet) */
} realmrun_menu;

/* ---- lifecycle + scenario list ------------------------------------------ */

/* Reset `m` to defaults (options = codepatch defaults + nearest/music-on/pause-
 * on), empty scenario list, start on the main menu. */
void realmrun_menu_init(realmrun_menu *m);

void realmrun_menu_clear_scenarios(realmrun_menu *m);

/* Append a scenario directory name. Names are kept in insertion order (the
 * caller sorts if it wants). Returns the new index, or -1 if full / bad args /
 * empty name. Duplicate names are allowed (two dirs can differ only by case). */
int realmrun_menu_add_scenario(realmrun_menu *m, const char *name);

/* ---- queries ------------------------------------------------------------- */

realmrun_menu_screen realmrun_menu_screen_id(const realmrun_menu *m);

/* Number of logical rows on the current screen (MAIN/OPTIONS: fixed; SCENARIO:
 * scenario_count + 1, the extra row being "Back"). */
int realmrun_menu_item_count(const realmrun_menu *m);

/* Label + value string of logical row `i` on the current screen. `value` is set
 * to "" for rows with no value (e.g. navigation rows). Either out pointer may be
 * NULL. Both are always NUL-terminated when non-NULL with capacity > 0. */
void realmrun_menu_item_text(const realmrun_menu *m, int i,
                             char *label, size_t label_n,
                             char *value, size_t value_n);

int realmrun_menu_focus(const realmrun_menu *m);

/* On-canvas rect of logical row `i`, or an empty rect {0,0,0,0} if the row is
 * scrolled out of view (SCENARIO) or `i` is out of range. */
realmrun_ui_rect realmrun_menu_item_rect(const realmrun_menu *m, int i);

/* Last chosen scenario index (set on a RESULT_SCENARIO), or -1. */
int realmrun_menu_selected_scenario(const realmrun_menu *m);

/* Scenario name for index `i`, or "" if out of range. */
const char *realmrun_menu_scenario_name(const realmrun_menu *m, int i);

/* Mutable options (for persistence round-trip / inspection). */
realmrun_menu_options *realmrun_menu_opts(realmrun_menu *m);

/* ---- navigation + input -------------------------------------------------- */

/* Move focus to the next / previous row on the current screen, wrapping; scrolls
 * the scenario window to keep the focused row visible. */
void realmrun_menu_focus_next(realmrun_menu *m);
void realmrun_menu_focus_prev(realmrun_menu *m);

/* Activate the focused row (A / Enter / confirm). */
realmrun_menu_result realmrun_menu_activate(realmrun_menu *m);

/* Go back (B / Esc): pop the back stack. Returns NAV, or NONE if already at the
 * root main menu (the caller decides whether that means "quit" or "ignore"). */
realmrun_menu_result realmrun_menu_back(realmrun_menu *m);

/* Logical row under canvas point (x,y), or -1 if none (point clamped to canvas). */
int realmrun_menu_hit(const realmrun_menu *m, int x, int y);

/* Route a pointer event. MOVE/DOWN over a row set focus to it; UP over the row
 * still under the pointer activates it (same as realmrun_menu_activate). Returns
 * the action result (NONE for MOVE/DOWN, or the activation result on UP). */
realmrun_menu_result realmrun_menu_pointer(realmrun_menu *m,
                                           realmrun_ui_ptr_event ev, int x, int y);

/* ---- options model ------------------------------------------------------- */

void realmrun_menu_options_defaults(realmrun_menu_options *o);

/* Toggle / cycle option `opt` in place. */
void realmrun_menu_option_activate(realmrun_menu_options *o, realmrun_menu_opt opt);

/* Current value string of option `opt` ("on"/"off"/"nearest"/"integer"). */
void realmrun_menu_option_value(const realmrun_menu_options *o,
                                realmrun_menu_opt opt, char *out, size_t out_n);

/* Human-readable label of option `opt` ("Code Patch fixes", ...). */
const char *realmrun_menu_option_label(realmrun_menu_opt opt);

/* Settings key of option `opt` ("codepatch_fixes", "scale", ...). */
const char *realmrun_menu_option_key(realmrun_menu_opt opt);

/* Credit line shown on the OPTIONS screen (D-011 / CREDITS.md §4:
 * realmrun_credits_settings_line(), unconditionally shown on REALMRUN_MENU_OPTIONS
 * even when codepatch.master is 0; "" on other screens or when m is NULL). */
const char *realmrun_menu_options_credit_line(const realmrun_menu *m);

/* ---- rendering ----------------------------------------------------------- */

/* Render the current screen into the 8-bit indexed 640x480 framebuffer `fb`
 * (REALMRUN_UI_CANVAS_W * REALMRUN_UI_CANVAS_H bytes) using `fonts` for text:
 * a title, each visible row (label left, value right) with the focused row
 * highlighted. `fonts` may be NULL (boxes only, no text). Never writes outside
 * the canvas; allocates nothing. */
void realmrun_menu_render(const realmrun_menu *m, uint8_t *fb,
                          const realmrun_font_registry *fonts);

#endif
