/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "redraw.h"

#include <string.h>

void realmrun_redraw_init(realmrun_redraw *s, const realmrun_redraw_config *cfg)
{
    memset(s, 0, sizeof(*s));
    if (cfg)
        s->cfg = *cfg;
}

void realmrun_redraw_wake(realmrun_redraw *s)
{
    s->generation++;
    s->stats.wakes++;
}

void realmrun_redraw_set_hidden(realmrun_redraw *s, int hidden)
{
    s->hidden = hidden ? 1 : 0;
}

void realmrun_redraw_mark_all(realmrun_redraw *s)
{
    s->dirty = 1;
    s->full_dirty = 1;
    s->nrects = 0;
}

/* Smallest rectangle covering both a and b. */
static realmrun_rect rect_union(realmrun_rect a, realmrun_rect b)
{
    int x0 = a.x < b.x ? a.x : b.x;
    int y0 = a.y < b.y ? a.y : b.y;
    int ax1 = a.x + a.w, ay1 = a.y + a.h;
    int bx1 = b.x + b.w, by1 = b.y + b.h;
    int x1 = ax1 > bx1 ? ax1 : bx1;
    int y1 = ay1 > by1 ? ay1 : by1;
    realmrun_rect r = { x0, y0, x1 - x0, y1 - y0 };
    return r;
}

/* 1 if outer fully contains inner. */
static int rect_contains(realmrun_rect outer, realmrun_rect inner)
{
    return inner.x >= outer.x && inner.y >= outer.y &&
           inner.x + inner.w <= outer.x + outer.w &&
           inner.y + inner.h <= outer.y + outer.h;
}

void realmrun_redraw_mark_rect(realmrun_redraw *s, int x, int y, int w, int h)
{
    if (w <= 0 || h <= 0)
        return;

    /* Clip to the framebuffer when a size is configured. */
    if (s->cfg.fb_w > 0 && s->cfg.fb_h > 0) {
        int x1 = x + w, y1 = y + h;
        if (x < 0) x = 0;
        if (y < 0) y = 0;
        if (x1 > s->cfg.fb_w) x1 = s->cfg.fb_w;
        if (y1 > s->cfg.fb_h) y1 = s->cfg.fb_h;
        w = x1 - x;
        h = y1 - y;
        if (w <= 0 || h <= 0)
            return;
    }

    s->dirty = 1;
    if (s->full_dirty)
        return; /* whole frame already covers it */

    realmrun_rect nr = { x, y, w, h };

    /* Skip if an existing rect already covers it; drop existing rects it
     * covers. */
    for (int i = 0; i < s->nrects; i++) {
        if (rect_contains(s->rects[i], nr))
            return;
    }
    int keep = 0;
    for (int i = 0; i < s->nrects; i++) {
        if (!rect_contains(nr, s->rects[i]))
            s->rects[keep++] = s->rects[i];
    }
    s->nrects = keep;

    if (s->nrects < REALMRUN_REDRAW_MAX_RECTS) {
        s->rects[s->nrects++] = nr;
        return;
    }

    /* Full: collapse everything (existing + new) into one bounding box. */
    realmrun_rect bb = nr;
    for (int i = 0; i < s->nrects; i++)
        bb = rect_union(bb, s->rects[i]);
    s->rects[0] = bb;
    s->nrects = 1;
}

void realmrun_redraw_arm_timer(realmrun_redraw *s, uint32_t due_ms)
{
    s->timer_armed = 1;
    s->timer_due_ms = due_ms;
}

void realmrun_redraw_disarm_timer(realmrun_redraw *s)
{
    s->timer_armed = 0;
}

int realmrun_redraw_arm_next_tick(realmrun_redraw *s, uint32_t now_ms)
{
    if (s->cfg.timer_period_ms == REALMRUN_REDRAW_TIMER_UNSET) {
        s->timer_armed = 0;
        return 0;
    }
    realmrun_redraw_arm_timer(s, now_ms + s->cfg.timer_period_ms);
    return 1;
}

int realmrun_redraw_should_present(realmrun_redraw *s)
{
    if (s->presented_gen == s->generation)
        return 0; /* already presented this wake (runaway guard) */
    if (!s->dirty)
        return 0; /* nothing visible changed */
    if (s->hidden) {
        if (s->skipped_gen != s->generation) {
            s->stats.frames_skipped++;
            s->skipped_gen = s->generation;
        }
        return 0; /* keep the change pending until shown again */
    }
    s->presented_gen = s->generation;
    s->dirty = 0;
    s->stats.presents++;
    return 1;
}

void realmrun_redraw_take_region(realmrun_redraw *s, realmrun_redraw_region *out)
{
    out->full = s->full_dirty;
    out->nrects = s->full_dirty ? 0 : s->nrects;
    for (int i = 0; i < out->nrects; i++)
        out->rects[i] = s->rects[i];

    s->full_dirty = 0;
    s->nrects = 0;
}

int32_t realmrun_redraw_wait_timeout_ms(const realmrun_redraw *s, uint32_t now_ms)
{
    if (s->hidden || !s->timer_armed)
        return -1;
    int32_t d = (int32_t)(s->timer_due_ms - now_ms); /* wrap-safe */
    return d > 0 ? d : 0;
}

void realmrun_redraw_get_stats(const realmrun_redraw *s, realmrun_redraw_stats *out)
{
    *out = s->stats;
}
