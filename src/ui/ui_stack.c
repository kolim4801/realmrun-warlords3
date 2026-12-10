/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "ui.h"

/* Screen stack (T-M3-03 d): push/pop/top + a modal flag per entry. A modal top
 * blocks the screens beneath it; the caller (T-M3-04 app loop) routes input and
 * draws accordingly. Fixed depth, no allocation. */

void realmrun_ui_stack_init(realmrun_ui_stack *s)
{
    if (!s) return;
    s->count = 0;
    for (int i = 0; i < REALMRUN_UI_STACK_MAX; i++)
        s->items[i] = NULL;
}

int realmrun_ui_stack_push(realmrun_ui_stack *s, realmrun_ui_screen *scr, int modal)
{
    if (!s || !scr) return -1;
    if (s->count >= REALMRUN_UI_STACK_MAX) return -1;
    scr->modal = modal ? 1 : 0;
    s->items[s->count++] = scr;
    return 0;
}

realmrun_ui_screen *realmrun_ui_stack_pop(realmrun_ui_stack *s)
{
    if (!s || s->count == 0) return NULL;
    realmrun_ui_screen *top = s->items[--s->count];
    s->items[s->count] = NULL;
    return top;
}

realmrun_ui_screen *realmrun_ui_stack_top(const realmrun_ui_stack *s)
{
    if (!s || s->count == 0) return NULL;
    return s->items[s->count - 1];
}

int realmrun_ui_stack_top_is_modal(const realmrun_ui_stack *s)
{
    const realmrun_ui_screen *top = realmrun_ui_stack_top(s);
    return top && top->modal ? 1 : 0;
}
