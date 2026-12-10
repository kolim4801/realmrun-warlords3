/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_SETUP_SCREEN_H
#define REALMRUN_SETUP_SCREEN_H

#include <stddef.h>
#include <stdint.h>
#include "../core/error.h"
#include "../core/pcx.h"
#include "../core/seats.h"
#include "ui.h"

/* New-game setup SCREEN CONTROLLER (T-M3-05a, first slice of T-M3-05 / D-018)
 * and S-M3-02b / SetupScr.pcx CHROME RENDERER (S-M3-02-Setup-Chrome).
 *
 * A layout-agnostic view-model over the D-018 setup API in src/core/seats.*:
 * one row per scenario side (type human seat 1-6 / AI level 1-3 / not used),
 * plus two command rows ("Same as last game" and "Start"). The seats module is
 * the model of truth and owns all seat<->device state, the human limit, the
 * prefill/reorder/reassign rules, flagging on disconnect and the last-setup
 * serialiser; this controller is a thin layer that drives it from abstract UI
 * actions and exposes both a pure label model and the S-M3-02b 640x480 chrome
 * renderer (2x4 side-panel grid + right-hand options/command panel, with
 * optional War3.RES Sec 11 / Blob 6 per-class rect evaluation and optional
 * VFS-loaded PICTS/SETUPSCR.PCX background art).
 *
 * Abstract actions. Navigation mirrors the existing menu flow vocabulary
 * (up/down/left/right/confirm/back): up/down move focus (wrapping), left/right
 * cycle the focused side's type within the D-018 limits, confirm triggers a
 * command row (returned as an INTENT — the caller owns the file path / game
 * start, like menu.c's RESULT_SCENARIO), back requests leaving the screen.
 *
 * Live hotplug. The platform tells seats about pad add/remove
 * (realmrun_seats_pad_added / _pad_removed); the human limit is then just a
 * query (recomputed live) and the removed pad's seat is already FLAGGED by the
 * existing seats rule (D-018 / Q10: stay flagged, Start disabled — no auto-AI).
 * realmrun_setup_refresh() only re-clamps focus after such a change.
 *
 * Pure C11, no SDL, no heap: the whole controller is this small struct (it
 * borrows the caller's realmrun_seats, which must outlive it) and nothing on
 * the action/query/render path allocates. */

typedef enum {
    REALMRUN_SETUP_ACT_UP = 0,
    REALMRUN_SETUP_ACT_DOWN,
    REALMRUN_SETUP_ACT_LEFT,
    REALMRUN_SETUP_ACT_RIGHT,
    REALMRUN_SETUP_ACT_CONFIRM,
    REALMRUN_SETUP_ACT_BACK,
} realmrun_setup_action;

/* Kind of a focusable row. Side rows come first (one per scenario side), then
 * the two command rows, so the focus index is: 0..side_count-1 = sides,
 * side_count = "Same as last game", side_count+1 = "Start". */
typedef enum {
    REALMRUN_SETUP_ROW_SIDE = 0,
    REALMRUN_SETUP_ROW_SAME_AS_LAST,
    REALMRUN_SETUP_ROW_START,
} realmrun_setup_row_kind;

/* Stable label ids for the screen chrome and per-row type/value words. These
 * are NOT the original game strings; a renderer maps them to its own glyphs,
 * and realmrun_setup_label_text gives realmrun-own ASCII. A row's SIDE NAME is
 * data (renamable, from the side meta) and is passed through as a string, not
 * a label id. */
typedef enum {
    REALMRUN_SETUP_LBL_NONE = 0,
    REALMRUN_SETUP_LBL_UNUSED,       /* type: "not used" */
    REALMRUN_SETUP_LBL_HUMAN,        /* type: human seat */
    REALMRUN_SETUP_LBL_AI_KNIGHT,    /* type: AI level 1 */
    REALMRUN_SETUP_LBL_AI_LORD,      /* type: AI level 2 */
    REALMRUN_SETUP_LBL_AI_WARLORD,   /* type: AI level 3 */
    REALMRUN_SETUP_LBL_DEV_KMT,      /* value: keyboard/mouse/touch seat */
    REALMRUN_SETUP_LBL_DEV_PAD,      /* value: controller seat, connected */
    REALMRUN_SETUP_LBL_DEV_PAD_GONE, /* value: controller seat, pad missing (flagged/paused) */
    REALMRUN_SETUP_LBL_SAME_AS_LAST, /* command row */
    REALMRUN_SETUP_LBL_START,        /* command row */
    REALMRUN_SETUP_LBL_COUNT,
} realmrun_setup_label;

/* Why Start is disabled. Checks mirror realmrun_seats_can_start, in order. */
typedef enum {
    REALMRUN_SETUP_START_OK = 0,     /* startable */
    REALMRUN_SETUP_START_NO_HUMAN,   /* no human seat */
    REALMRUN_SETUP_START_OVER_LIMIT, /* humans > connected-controller limit */
    REALMRUN_SETUP_START_FLAGGED,    /* a human seat's pad is gone (flagged/paused) */
} realmrun_setup_start_reason;

/* Result of a single action (an intent for the caller, like menu.c). */
typedef enum {
    REALMRUN_SETUP_RESULT_NONE = 0,    /* nothing happened (e.g. left/right on a command row) */
    REALMRUN_SETUP_RESULT_FOCUS,       /* focus moved */
    REALMRUN_SETUP_RESULT_CYCLE,       /* the focused side's type/level changed */
    REALMRUN_SETUP_RESULT_SAME_AS_LAST,/* "Same as last game" chosen -> caller loads the file */
    REALMRUN_SETUP_RESULT_START,       /* Start chosen and allowed -> caller starts the game */
    REALMRUN_SETUP_RESULT_START_BLOCKED,/* Start chosen but gated (see start_reason) */
    REALMRUN_SETUP_RESULT_BACK,        /* Back chosen -> caller leaves the screen */
} realmrun_setup_result;

/* One focusable row, filled by realmrun_setup_row_view. */
typedef struct {
    realmrun_setup_row_kind kind;
    int side;                       /* side index when kind == SIDE, else -1 */
    realmrun_setup_label type_label;/* UNUSED/HUMAN/AI_* for a side; SAME_AS_LAST/START for a command */
    realmrun_setup_label value_label;/* device word for a human side; LBL_NONE otherwise */
    int player;                     /* 1-based player number for a human side, else 0 */
    int colour;                     /* side colour index (banner/cursor tint), else 0 */
    int flagged;                    /* human seat not READY (pad missing) */
    int human_selectable;           /* a side row can be/stay human under the current limit */
    const char *name;               /* side name (data), or "" for command rows */
} realmrun_setup_row;

typedef enum {
    REALMRUN_SETUP_DIFF_BEGINNER = 0,
    REALMRUN_SETUP_DIFF_INTERMEDIATE = 1,
    REALMRUN_SETUP_DIFF_ADVANCED = 2,
    REALMRUN_SETUP_DIFF_HIDDEN_MAP = 3,
    REALMRUN_SETUP_DIFF_PSYCHO = 4,
    REALMRUN_SETUP_DIFF_COUNT = 5,
} realmrun_setup_difficulty;

typedef struct {
    realmrun_seats *seats;          /* borrowed model of truth; must outlive this struct */
    int focus;                      /* focused row index, 0..row_count-1 */
    realmrun_ai_level default_ai;   /* AI level a side cycles into first */
    int difficulty_preset;          /* 0..4 (Beginner..Psycho), default 1 (Intermediate) */
    int opt_diplomacy;              /* 1 = Diplomacy enabled (default), 0 = off */
    int opt_quests;                 /* 1 = Hero Quests enabled (default), 0 = off */
    int victory_preset;             /* 0..4, mirrors realmrun_victory_type (P1-VICTORY) */
    int victory_param;              /* condition parameter (turns / gold / % / points) */
} realmrun_setup_screen;

/* ---- lifecycle ----------------------------------------------------------- */

/* Bind the controller to `seats` (not reset here — the caller prefills/loads the
 * seats). Focus starts on the first row; default_ai is the level a side takes
 * when first cycled to AI (clamped to a valid level). */
void realmrun_setup_init(realmrun_setup_screen *s, realmrun_seats *seats,
                         realmrun_ai_level default_ai);

/* Select one of the 5 Warlords III SetupScr.pcx difficulty presets (0..4:
 * Beginner -> Knight, Intermediate -> Lord, Advanced/Hidden Map/Psycho -> Warlord),
 * updating `s->default_ai` and every currently AI-controlled side's `ai_level`. */
void realmrun_setup_set_difficulty(realmrun_setup_screen *s, int preset);

/* Select the victory condition preset (0..4, mirroring realmrun_victory_type;
 * out-of-range clamps). param <= 0 installs the realmrun-own default for the
 * preset (turns 30, gold 10000, cities 60 %, points 500 -- invented, original
 * scenario defaults are (?) in S-M4-01d). */
void realmrun_setup_set_victory(realmrun_setup_screen *s, int preset, int param);

/* Cycle the victory preset one step (dir > 0 forward, wrapping) and install
 * its default parameter. */
void realmrun_setup_cycle_victory(realmrun_setup_screen *s, int dir);

/* ---- queries ------------------------------------------------------------- */

/* Number of focusable rows = side_count + 2 (the two command rows). */
int realmrun_setup_row_count(const realmrun_setup_screen *s);
int realmrun_setup_focus(const realmrun_setup_screen *s);

/* Fill *out for focusable row `i`. For out-of-range `i`, *out is a zeroed row
 * with kind SIDE, side -1 and name "". */
void realmrun_setup_row_view(const realmrun_setup_screen *s, int i,
                             realmrun_setup_row *out);

int realmrun_setup_human_limit(const realmrun_setup_screen *s);
int realmrun_setup_human_count(const realmrun_setup_screen *s);

int realmrun_setup_can_start(const realmrun_setup_screen *s);
realmrun_setup_start_reason realmrun_setup_start_reason_code(const realmrun_setup_screen *s);

/* Provisional realmrun-own ASCII for a label id (NOT an original game string);
 * "" for LBL_NONE / out of range. For the debug dump + tests only. */
const char *realmrun_setup_label_text(realmrun_setup_label lbl);

/* ---- actions ------------------------------------------------------------- */

/* Apply one abstract UI action and return the resulting intent. */
realmrun_setup_result realmrun_setup_apply(realmrun_setup_screen *s,
                                            realmrun_setup_action act);

/* Cycle side `side`'s type one step (dir > 0 forward, dir < 0 back) through the
 * states allowed under the current D-018 limit: [not used (if the side allows
 * it)] -> human (only when still within the human limit) -> AI Knight -> AI Lord
 * -> AI Warlord -> wrap. REALMRUN_E_INVALID for a bad side index. */
realmrun_err realmrun_setup_cycle_type(realmrun_setup_screen *s, int side, int dir);

/* Reorder: swap which player number two human sides hold (delegates to
 * realmrun_seats_reorder). Reassign a side's type is realmrun_setup_cycle_type
 * (or the seats set_human/set_ai/set_unused directly). */
realmrun_err realmrun_setup_reorder(realmrun_setup_screen *s, int side_a, int side_b);

/* Re-clamp focus after a live hotplug (the platform having already called
 * realmrun_seats_pad_added/_pad_removed on the seats). The human limit is a
 * query and the gone pad's seat is already flagged by seats, so nothing else is
 * recomputed here. */
void realmrun_setup_refresh(realmrun_setup_screen *s);

/* ---- "same as last game" (last-setup.toml) ------------------------------- */

/* Save the current side/seat assignment (thin wrapper over
 * realmrun_seats_save_file). */
realmrun_err realmrun_setup_save_last(const realmrun_setup_screen *s, const char *path);

/* Restore a saved assignment into the bound seats and re-clamp focus. Human
 * controller seats come back disconnected (FLAGGED): the caller then re-adds the
 * currently connected pads (realmrun_seats_pad_added) to rebind them by
 * GUID+serial; seats whose pad is missing stay flagged per the limit rule. */
realmrun_err realmrun_setup_load_last(realmrun_setup_screen *s, const char *path);

/* ---- provisional debug listing ------------------------------------------- */

/* Write a provisional realmrun-own text listing of the whole setup into `buf`
 * (always NUL-terminated when cap > 0): the limit/count/startable summary and
 * one line per row. Returns the length written (excluding the NUL), or a short
 * count if truncated. */
size_t realmrun_setup_debug_dump(const realmrun_setup_screen *s, char *buf, size_t cap);

/* ---- S-M3-02b / SetupScr.pcx chrome layout & renderer -------------------- */

#define REALMRUN_SETUP_FB_W        640
#define REALMRUN_SETUP_FB_H        480
#define REALMRUN_SETUP_PANEL_SLOTS 8
#define REALMRUN_SETUP_SEC11_INDEX 11u

#define REALMRUN_SETUP_HIT_NONE      (-1)
#define REALMRUN_SETUP_HIT_BACK      (-2)
#define REALMRUN_SETUP_HIT_DIFF_BASE (-10) /* -10 .. -14 for presets 0..4 */
#define REALMRUN_SETUP_HIT_DIPLOMACY (-20)
#define REALMRUN_SETUP_HIT_QUESTS    (-21)
#define REALMRUN_SETUP_HIT_VICTORY  (-22) /* cycles victory_preset/param */

/* Per-slot widget rectangles in 640x480 screen space (S-M3-02b §4.2: Slots 0..3
 * top-to-bottom in the left column, Slots 4..7 top-to-bottom in the right
 * column; 7 widgets per panel in War3.RES Sec 11 / Blob 6). */
typedef struct {
    realmrun_ui_rect panel;  /* enclosing side-panel box */
    realmrun_ui_rect cycler; /* id=1..8 cls=1 hotspot + id=25..32 cls=17 icon */
    realmrun_ui_rect orb;    /* id=9..16 cls=1 top gemstone orb */
    realmrun_ui_rect shield; /* id=17..24 cls=1 + id=33..40 cls=17 large shield */
    realmrun_ui_rect name;   /* id=49..56 cls=19 side name label anchor */
    realmrun_ui_rect level;  /* id=41..48 cls=19 control-tier label anchor */
    realmrun_ui_rect trait;  /* id=81..88 cls=19 + id=89..96 cls=1 trait/seat row */
} realmrun_setup_panel_layout;

/* Full 640x480 SetupScr.pcx screen layout (S-M3-02b §4). Populated either from
 * the measured S-M3-02b defaults (realmrun_setup_chrome_default_layout) or
 * overridden at runtime from a parsed War3.RES Sec 11 / Blob 6 screen
 * (realmrun_setup_chrome_from_res). */
typedef struct {
    realmrun_ui_rect title_ribbon; /* top scenario banner (50, 6, 362, 46) */
    realmrun_ui_rect title_text;   /* id=57 cls=19 centered at (229, 16) */
    realmrun_setup_panel_layout slots[REALMRUN_SETUP_PANEL_SLOTS]; /* 2x4 grid */
    realmrun_ui_rect options_panel;/* right-hand options frame (444, 16, 164, 448) */
    realmrun_ui_rect options_hdr;  /* id=58 cls=18 Options header (464, 20) */
    realmrun_ui_rect btn_same;     /* id=71 cls=21 (457, 339, 138, 33) */
    realmrun_ui_rect btn_back;     /* id=70 cls=21 (457, 393, 138, 33) */
    realmrun_ui_rect btn_start;    /* id=69 cls=21 (457, 429, 138, 33) */
    realmrun_ui_rect help_bar;     /* id=65 cls=19 centered at (526, 463) */
    int from_res;                  /* 1 if any widget was resolved from Sec 11 */
} realmrun_setup_chrome_layout;

struct realmrun_text_renderer;

/* Configuration for realmrun_setup_render_chrome. Zero-initialization is safe:
 * - bg_art == NULL draws procedural S-M3-02b §4 chrome (top ribbon, 2x4 side
 *   panels with 3 slot-coloured border studs, orbs, cyclers, shields, and
 *   right-hand options/command panel); non-NULL blits PICTS/SETUPSCR.PCX and
 *   maps all UI/slot colours to the nearest entries in bg_art->palette.
 * - layout == NULL uses realmrun_setup_chrome_default_layout.
 * - scenario_title == NULL / "" uses "NEW GAME SETUP". */
typedef struct {
    const realmrun_pcx *bg_art;
    const realmrun_setup_chrome_layout *layout;
    const char *scenario_title;
    /* Optional authentic Warlords III widget sprites (SETS/Fantasy, SHIELD) */
    const realmrun_pcx *but_setu;   /* BUT_SETU.PCX: 162x42 (19x19 slot orbs) */
    const realmrun_pcx *lvl_art;    /* LVL.PCX: 300x120 (40x40 control icons) */
    const realmrun_pcx *shield_art; /* SHIELD.PCX: 160x112 (31x36 shields) */
    const realmrun_pcx *but_med;    /* BUT_MED.PCX: 140x140 (138x33 scroll buttons) */
    const realmrun_pcx *butt_std;   /* BUTT_STD.PCX: radio/checkbox/slider widgets */
    const struct realmrun_text_renderer *text_ren; /* optional TTF text renderer */
} realmrun_setup_chrome_config;

/* Populate *out with the measured S-M3-02b §4 640x480 SetupScr.pcx layout. */
void realmrun_setup_chrome_default_layout(realmrun_setup_chrome_layout *out);

/* Populate *out starting from the S-M3-02b §4 defaults and overriding widget
 * coordinates from `sec11` (War3.RES Sec 11 / Blob 6 parsed with
 * realmrun_ui_s_m3_02b_payload). Safe when `ui` or `sec11` is NULL (leaves
 * defaults with out->from_res == 0). */
void realmrun_setup_chrome_from_res(realmrun_setup_chrome_layout *out,
                                    const realmrun_ui *ui,
                                    const realmrun_ui_screen *sec11);

/* Hit-test canvas point (x, y) against the SetupScr.pcx layout:
 * - returns 0 .. side_count-1 when inside an active/configured side panel
 *   (setting *out_is_cycler to 1 if inside that panel's cycler hotspot, else 0),
 * - returns side_count when inside btn_same (REALMRUN_SETUP_ROW_SAME_AS_LAST),
 * - returns side_count + 1 when inside btn_start (REALMRUN_SETUP_ROW_START),
 * - returns REALMRUN_SETUP_HIT_BACK (-2) when inside btn_back,
 * - returns REALMRUN_SETUP_HIT_NONE (-1) otherwise.
 * `layout` may be NULL (uses default layout); `out_is_cycler` may be NULL. */
int realmrun_setup_chrome_hit(const realmrun_setup_screen *s,
                              const realmrun_setup_chrome_layout *layout,
                              int x, int y, int *out_is_cycler);

/* Render the S-M3-02b / SetupScr.pcx setup screen into an 8bpp indexed
 * framebuffer `fb` (fb_w x fb_h, row stride `pitch`; 0 => fb_w) and optional
 * 768-byte RGB `palette_out`. Allocates nothing (D-019). */
void realmrun_setup_render_chrome(const realmrun_setup_screen *s,
                                  const realmrun_setup_chrome_config *cfg,
                                  uint8_t *fb, int fb_w, int fb_h, int pitch,
                                  uint8_t *palette_out);

#endif
