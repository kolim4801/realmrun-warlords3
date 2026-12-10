/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "touch_ui.h"

/* Gesture -> UI action wiring (T-M3-touch). Pure C11, no SDL, no heap: a thin
 * translator between the core recogniser (touch.*) and the screen engine (ui.*),
 * with viewport coordinate mapping + letterbox rejection. See touch_ui.h for the
 * full gesture->action table and the ARCHITECTURE / D-015 rationale. */

void realmrun_touch_ui_view_init(realmrun_touch_ui_view *v,
                                 const realmrun_viewport_config *cfg)
{
    if (!v || !cfg)
        return;
    v->win_w = cfg->win_w;
    v->win_h = cfg->win_h;
    realmrun_viewport_compute(cfg, &v->vp);
}

int realmrun_touch_ui_map(const realmrun_touch_ui_view *v, float nx, float ny,
                          int *out_gx, int *out_gy)
{
    int gx = 0, gy = 0, inside = 0;
    if (v) {
        /* SDL_FINGER* coords are normalised to the window; denormalise to window
         * pixels, then let the viewport map (and letterbox-test + clamp) them.
         * The viewport handles any 90/180/270 rotation, so this stays
         * rotation-safe without extra maths here. */
        int win_x = (int)(nx * (float)v->win_w);
        int win_y = (int)(ny * (float)v->win_h);
        inside = realmrun_viewport_window_to_game(&v->vp, win_x, win_y, &gx, &gy);
    }
    if (out_gx) *out_gx = gx;
    if (out_gy) *out_gy = gy;
    return inside;
}

const char *realmrun_touch_ui_kind_name(realmrun_touch_ui_kind k)
{
    switch (k) {
    case REALMRUN_TOUCH_UI_NONE:     return "none";
    case REALMRUN_TOUCH_UI_ACTIVATE: return "activate";
    case REALMRUN_TOUCH_UI_BACK:     return "back";
    case REALMRUN_TOUCH_UI_DRAG:     return "drag";
    }
    return "none";
}

/* Route one pointer event to the screen (no-op when `in` is NULL) and return the
 * hit node index at (x,y). */
static int route(realmrun_ui_input *in, const realmrun_ui *ui,
                 const realmrun_ui_screen *scr, realmrun_ui_ptr_event ev,
                 int x, int y)
{
    if (in)
        return realmrun_ui_input_pointer(in, ui, scr, ev, x, y);
    return realmrun_ui_hit(ui, scr, x, y);
}

realmrun_touch_ui_result realmrun_touch_ui_handle(const realmrun_touch_ui_view *v,
                                                  realmrun_ui_input *in,
                                                  const realmrun_ui *ui,
                                                  const realmrun_ui_screen *scr,
                                                  const realmrun_touch_action *act)
{
    realmrun_touch_ui_result r;
    r.kind = REALMRUN_TOUCH_UI_NONE;
    r.reason = REALMRUN_TOUCH_UI_IGN_NONE;
    r.node = -1;
    r.game_x = 0;
    r.game_y = 0;
    r.inside = 0;
    r.source = act ? act->kind : REALMRUN_TOUCH_NONE;

    if (!v || !ui || !scr || !act)
        return r;

    r.inside = realmrun_touch_ui_map(v, act->x, act->y, &r.game_x, &r.game_y);

    switch (act->kind) {
    case REALMRUN_TOUCH_TAP:
    case REALMRUN_TOUCH_DOUBLE_TAP:
        /* A tap/double tap in a letterbox bar is ignored (D-015: touch stays in
         * the UI, but a bar press is not a widget press). Otherwise route a
         * DOWN+UP over the point and activate the node released over — the same
         * down/up-activate path the menu pointer API uses on a click. */
        if (!r.inside) {
            r.reason = REALMRUN_TOUCH_UI_IGN_LETTERBOX;
            break;
        }
        route(in, ui, scr, REALMRUN_UI_PTR_DOWN, r.game_x, r.game_y);
        r.node = route(in, ui, scr, REALMRUN_UI_PTR_UP, r.game_x, r.game_y);
        if (r.node >= 0) {
            r.kind = REALMRUN_TOUCH_UI_ACTIVATE;
            r.reason = REALMRUN_TOUCH_UI_OK;
        } else {
            r.reason = REALMRUN_TOUCH_UI_IGN_EMPTY; /* tapped empty canvas */
        }
        break;

    case REALMRUN_TOUCH_LONG_PRESS:
    case REALMRUN_TOUCH_TWO_FINGER_TAP:
        /* Right-click-equivalent gestures: the documented realmrun menu action is
         * back/cancel (see touch_ui.h / HANDOFF-LOG). A bar press is ignored. The
         * node under the finger is reported for context; routing the pointer is
         * not needed (back acts on the screen stack, not a widget). */
        if (!r.inside) {
            r.reason = REALMRUN_TOUCH_UI_IGN_LETTERBOX;
            break;
        }
        r.node = realmrun_ui_hit(ui, scr, r.game_x, r.game_y);
        r.kind = REALMRUN_TOUCH_UI_BACK;
        r.reason = REALMRUN_TOUCH_UI_OK;
        break;

    case REALMRUN_TOUCH_DRAG_BEGIN:
        /* A drag that starts in a bar is ignored; otherwise capture the press. */
        if (!r.inside) {
            r.reason = REALMRUN_TOUCH_UI_IGN_LETTERBOX;
            break;
        }
        r.node = route(in, ui, scr, REALMRUN_UI_PTR_DOWN, r.game_x, r.game_y);
        r.kind = REALMRUN_TOUCH_UI_DRAG;
        r.reason = REALMRUN_TOUCH_UI_OK;
        break;

    case REALMRUN_TOUCH_DRAG_MOVE:
        /* A drag in progress keeps going even if it wanders into a bar: the
         * coordinates are clamped to the nearest edge (window_to_game), so the
         * scroll-focus target stays the edge widget. Pointer MOVE updates hover. */
        r.node = route(in, ui, scr, REALMRUN_UI_PTR_MOVE, r.game_x, r.game_y);
        r.kind = REALMRUN_TOUCH_UI_DRAG;
        r.reason = REALMRUN_TOUCH_UI_OK;
        break;

    case REALMRUN_TOUCH_DRAG_END:
        /* Release ends the drag; it never activates (that is a tap's job). */
        r.node = route(in, ui, scr, REALMRUN_UI_PTR_UP, r.game_x, r.game_y);
        r.kind = REALMRUN_TOUCH_UI_DRAG;
        r.reason = REALMRUN_TOUCH_UI_OK;
        break;

    case REALMRUN_TOUCH_PINCH_BEGIN:
    case REALMRUN_TOUCH_PINCH_MOVE:
    case REALMRUN_TOUCH_PINCH_END:
        /* Pinch is a map-only zoom (ARCHITECTURE); ignored in menus, reported so
         * the platform can log it. */
        r.reason = REALMRUN_TOUCH_UI_IGN_PINCH;
        break;

    case REALMRUN_TOUCH_CANCEL:
        r.reason = REALMRUN_TOUCH_UI_IGN_CANCEL;
        break;

    case REALMRUN_TOUCH_NONE:
    default:
        r.reason = REALMRUN_TOUCH_UI_IGN_NONE;
        break;
    }

    return r;
}
