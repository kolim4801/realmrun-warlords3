/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_TOUCH_UI_H
#define REALMRUN_TOUCH_UI_H

#include "../core/touch.h"
#include "../core/viewport.h"
#include "ui.h"

/* Touch UI wiring (T-M3-touch, next slice after the T-M2-02 recogniser +
 * T-M3-04a menu flow). Pure C11, no SDL, no heap.
 *
 * Connects the pure gesture recogniser (src/core/touch.*) to the SAGE screen
 * engine (src/ui/ui.*): it converts a recognised gesture's window-space position
 * into 640x480 logical coordinates through the aspect-fit viewport (rotation-safe
 * letterbox mapping, src/core/viewport.*), rejects touches that fall in the
 * letterbox bars, and maps the gesture to a UI action, driving the screen's
 * pointer/focus state through the existing ui.h pointer API
 * (realmrun_ui_input_pointer), exactly as the menu pointer routing uses it.
 *
 * Gesture -> UI action (ARCHITECTURE "Input model" + D-015 lock-out guard):
 *   - tap               -> ACTIVATE  (routes pointer DOWN then UP, activating the
 *                                      node released over — the documented left
 *                                      click = activate on the hit node)
 *   - double tap        -> ACTIVATE  (settings-inventory documents no double tap
 *                                      and the game meaning is an open question —
 *                                      see HANDOFF-LOG; the realmrun default is to
 *                                      treat it as an activate, same as a tap)
 *   - long press        -> BACK      (ARCHITECTURE maps long press to a right
 *                                      click, equivalent to a two-finger tap; a
 *                                      right click has no documented menu meaning,
 *                                      so the documented realmrun default is the
 *                                      same as the two-finger tap: back/cancel —
 *                                      logged as an open question in HANDOFF-LOG)
 *   - two-finger tap    -> BACK      (back / cancel)
 *   - drag              -> DRAG      (routes pointer DOWN/MOVE/UP; moves the hover
 *                                      / scroll-focus target, never activates)
 *   - pinch             -> NONE      (ignored in menus, reason = IGN_PINCH so the
 *                                      platform can log it — ARCHITECTURE: pinch is
 *                                      map-only zoom)
 *   - cancel            -> NONE      (a pending one-finger gesture was dropped)
 *
 * D-015 lock-out guard: touch stays usable in UI screens at all times; this layer
 * never touches the map. It carries no device-selection state — whether touch is
 * delivered at all is the platform/input-backends decision (T-M2-08); once a
 * touch gesture reaches here it is always handled so the UI is never unreachable.
 *
 * The recogniser's actions carry normalised (0..1) positions in the SDL_FINGER*
 * convention (relative to the window), so this layer needs both the window size
 * (to denormalise) and the viewport (to map + letterbox). Both live in the view
 * below; it owns no gesture state (that is the caller's realmrun_touch_state). */

typedef struct {
    int win_w, win_h;          /* window / renderer output size in pixels */
    realmrun_viewport vp;      /* aspect-fit letterbox viewport (rotation-safe) */
} realmrun_touch_ui_view;

/* Build the view from a viewport config: computes the viewport and keeps the
 * window size for denormalising SDL_FINGER* coordinates. */
void realmrun_touch_ui_view_init(realmrun_touch_ui_view *v,
                                 const realmrun_viewport_config *cfg);

/* Map a normalised window touch point (nx,ny in 0..1, SDL_FINGER* convention) to
 * clamped 640x480 game coordinates. Returns 1 if the point lies inside the game
 * image, 0 if it falls in a letterbox bar (out coords are still clamped to the
 * nearest edge pixel, matching realmrun_viewport_window_to_game). */
int realmrun_touch_ui_map(const realmrun_touch_ui_view *v, float nx, float ny,
                          int *out_gx, int *out_gy);

/* High-level UI action a gesture maps to. */
typedef enum {
    REALMRUN_TOUCH_UI_NONE = 0,   /* nothing: letterbox, pinch, cancel, unmapped */
    REALMRUN_TOUCH_UI_ACTIVATE,   /* tap / double tap: activate node under finger */
    REALMRUN_TOUCH_UI_BACK,       /* long press / two-finger tap: back / cancel */
    REALMRUN_TOUCH_UI_DRAG        /* drag begin/move/end: pointer move / scroll-focus */
} realmrun_touch_ui_kind;

/* Why a NONE result happened (so the platform can log it — D-015 keeps touch in
 * the UI, pinch/letterbox are reported rather than silently dropped). */
typedef enum {
    REALMRUN_TOUCH_UI_OK = 0,        /* result is an action (kind != NONE) */
    REALMRUN_TOUCH_UI_IGN_LETTERBOX, /* touch landed in a letterbox bar */
    REALMRUN_TOUCH_UI_IGN_PINCH,     /* pinch ignored in menus (map-only zoom) */
    REALMRUN_TOUCH_UI_IGN_CANCEL,    /* a pending one-finger gesture was cancelled */
    REALMRUN_TOUCH_UI_IGN_EMPTY,     /* tap on empty canvas (no node hit) */
    REALMRUN_TOUCH_UI_IGN_NONE       /* no mappable gesture (REALMRUN_TOUCH_NONE) */
} realmrun_touch_ui_reason;

typedef struct {
    realmrun_touch_ui_kind kind;
    realmrun_touch_ui_reason reason;   /* OK when kind != NONE, else why ignored */
    int node;                          /* hit node index on scr, or -1 */
    int game_x, game_y;                /* mapped 640x480 coords (clamped) */
    int inside;                        /* 1 inside the game image, 0 letterbox */
    realmrun_touch_action_kind source; /* the gesture that produced this result */
} realmrun_touch_ui_result;

/* Translate one recognised touch action into a UI action against screen `scr`,
 * driving the screen's pointer state `in` via realmrun_ui_input_pointer:
 *   - TAP / DOUBLE_TAP route DOWN then UP and ACTIVATE the node released over
 *     (NONE / IGN_EMPTY on empty canvas);
 *   - DRAG_BEGIN/MOVE/END route DOWN/MOVE/UP and report DRAG (never activate);
 *   - LONG_PRESS / TWO_FINGER_TAP map to BACK (node = the node under the finger);
 *   - PINCH_* and CANCEL are ignored (reason set);
 * Coordinates are mapped through the view's viewport; a touch in a letterbox bar
 * is ignored (IGN_LETTERBOX) for taps / long press / two-finger tap, while a drag
 * already in progress continues with coordinates clamped to the nearest edge.
 * `in` may be NULL (the coordinates and kind are still computed; no pointer state
 * is kept). `v`, `ui`, `scr` and `act` must be non-NULL. */
realmrun_touch_ui_result realmrun_touch_ui_handle(const realmrun_touch_ui_view *v,
                                                  realmrun_ui_input *in,
                                                  const realmrun_ui *ui,
                                                  const realmrun_ui_screen *scr,
                                                  const realmrun_touch_action *act);

/* Short static name for a result kind (for platform logging). Never NULL. */
const char *realmrun_touch_ui_kind_name(realmrun_touch_ui_kind k);

#endif
