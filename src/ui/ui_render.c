/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "ui.h"

/* Minimal renderer (T-M3-03 f) into an 8-bit indexed 640x480 framebuffer. No
 * SDL, no real fonts/bitmaps (those arrive in T-M3-04): this draws each node's
 * clamped rect as a filled box with a 1px border and hands bitmap/text drawing
 * out to caller callbacks. The framebuffer is never written outside the canvas,
 * because every rect is the node's already-clamped on-canvas rect. */

#define FB_W REALMRUN_UI_CANVAS_W
#define FB_H REALMRUN_UI_CANVAS_H

static void hline(uint8_t *fb, int x0, int x1, int y, uint8_t c)
{
    if (y < 0 || y >= FB_H) return;
    if (x0 < 0) x0 = 0;
    if (x1 > FB_W) x1 = FB_W;
    for (int x = x0; x < x1; x++)
        fb[(size_t)y * FB_W + x] = c;
}

static void vline(uint8_t *fb, int x, int y0, int y1, uint8_t c)
{
    if (x < 0 || x >= FB_W) return;
    if (y0 < 0) y0 = 0;
    if (y1 > FB_H) y1 = FB_H;
    for (int y = y0; y < y1; y++)
        fb[(size_t)y * FB_W + x] = c;
}

static void fill_rect(uint8_t *fb, realmrun_ui_rect r, uint8_t c)
{
    for (int y = r.y; y < r.y + r.h; y++)
        hline(fb, r.x, r.x + r.w, y, c);
}

static void border_rect(uint8_t *fb, realmrun_ui_rect r, uint8_t c)
{
    hline(fb, r.x, r.x + r.w, r.y, c);
    hline(fb, r.x, r.x + r.w, r.y + r.h - 1, c);
    vline(fb, r.x, r.y, r.y + r.h, c);
    vline(fb, r.x + r.w - 1, r.y, r.y + r.h, c);
}

void realmrun_ui_render(const realmrun_ui *ui, const realmrun_ui_screen *scr,
                        uint8_t *fb, const realmrun_ui_render_opts *opts)
{
    if (!ui || !scr || !fb) return;

    uint8_t fill = opts ? opts->fill : 1;
    uint8_t border = opts ? opts->border : 15;

    /* Pre-order (node order) => parents paint first, children on top. */
    for (int jj = 0; jj < scr->node_count; jj++) {
        int i = scr->node_begin + jj;
        const realmrun_ui_node *n = &ui->nodes[i];
        realmrun_ui_rect r = n->clamped;
        if (r.w <= 0 || r.h <= 0) continue;

        fill_rect(fb, r, fill);
        border_rect(fb, r, border);

        if (opts && opts->bitmap)
            opts->bitmap(fb, ui, scr, n, r, opts->user);

        if (opts && opts->text && n->payload_len > 0) {
            char label[256];
            if (realmrun_ui_node_label(ui, n, label, sizeof(label)) == REALMRUN_OK)
                opts->text(fb, ui, scr, n, r, opts->user);
        }
    }
}
