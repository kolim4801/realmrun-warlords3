/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "ui.h"

/* Input routing + focus (T-M3-03 g). Pure state over a screen's node tree; the
 * platform layer feeds pointer (touch/mouse) and pad/keyboard focus steps in.
 * A node is "focusable" when its clamped rect is non-empty; focus traverses
 * nodes in tree (pre-order == node) order, which the spec says is the blob's
 * pre-order/sibling walk. (Restricting focus by widget class is deferred to
 * T-M3-04, where the numeric class semantics are resolved vs Proton.) */

void realmrun_ui_input_init(realmrun_ui_input *in)
{
    if (!in) return;
    in->hovered = -1;
    in->focused = -1;
    in->pressed = -1;
}

int realmrun_ui_input_pointer(realmrun_ui_input *in, const realmrun_ui *ui,
                              const realmrun_ui_screen *scr,
                              realmrun_ui_ptr_event ev, int x, int y)
{
    if (!in || !ui || !scr) return -1;
    int hit = realmrun_ui_hit(ui, scr, x, y);

    switch (ev) {
    case REALMRUN_UI_PTR_DOWN:
        in->pressed = hit;
        in->hovered = hit;
        if (hit != -1) in->focused = hit; /* focus follows a press on a widget */
        break;
    case REALMRUN_UI_PTR_MOVE:
        in->hovered = hit;
        break;
    case REALMRUN_UI_PTR_UP:
        in->pressed = -1;
        in->hovered = hit;
        break;
    }
    return hit;
}

static int is_focusable(const realmrun_ui *ui, int node_index)
{
    const realmrun_ui_node *n = &ui->nodes[node_index];
    return n->clamped.w > 0 && n->clamped.h > 0;
}

/* Steps focus by +1 (dir>0) or -1 (dir<0) through the focusable nodes of `scr`,
 * wrapping around. Returns the new focused node index, or -1 if none focusable. */
static int focus_step(realmrun_ui_input *in, const realmrun_ui *ui,
                      const realmrun_ui_screen *scr, int dir)
{
    if (!in || !ui || !scr || scr->node_count <= 0) return -1;

    /* Start just after (before) the current focus, expressed as a local offset
     * 0..node_count-1 within the screen. With no current focus, "next" starts
     * before the first node (-> first) and "prev" starts past the last node
     * (-> last). */
    int cur;
    if (in->focused >= scr->node_begin &&
        in->focused < scr->node_begin + scr->node_count)
        cur = in->focused - scr->node_begin;
    else
        cur = (dir >= 0) ? -1 : scr->node_count;

    for (int step = 1; step <= scr->node_count; step++) {
        int local;
        if (dir >= 0)
            local = (cur + step) % scr->node_count;
        else
            local = ((cur - step) % scr->node_count + scr->node_count) % scr->node_count;
        int idx = scr->node_begin + local;
        if (is_focusable(ui, idx)) {
            in->focused = idx;
            return idx;
        }
    }
    /* No focusable node at all: leave focus unchanged (stays -1 if it was). */
    return in->focused;
}

int realmrun_ui_input_focus_next(realmrun_ui_input *in, const realmrun_ui *ui,
                                 const realmrun_ui_screen *scr)
{
    return focus_step(in, ui, scr, +1);
}

int realmrun_ui_input_focus_prev(realmrun_ui_input *in, const realmrun_ui *ui,
                                 const realmrun_ui_screen *scr)
{
    return focus_step(in, ui, scr, -1);
}
