/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "font.h"

#include <string.h>

/* Font layer (T-M3-04a). Pure C11, no SDL, no heap: measuring/layout/drawing are
 * O(len) over caller storage. ASCII, one byte == one glyph (see font.h). */

/* ---- fixed-cell fallback font -------------------------------------------- */

static int fb_advance(const realmrun_font *f, unsigned char ch)
{
    (void)ch;
    return f->metrics.max_advance;
}

/* Draws the glyph cell as an inset filled box for every byte except a space.
 * Deterministic and shape-free: it reproduces no real glyph, only marks where a
 * glyph would be, which is all the fallback owes tests/CI. */
static int fb_draw(const realmrun_font *f, uint8_t *fb, int fb_w, int fb_h,
                   int x, int y_top, unsigned char ch, uint8_t color,
                   realmrun_ui_rect clip)
{
    int adv = f->metrics.max_advance;
    if (ch == ' ') return adv;

    /* 1px inset so adjacent cells stay visually separate. */
    int gx0 = x + 1;
    int gy0 = y_top + 1;
    int gx1 = x + adv - 1;
    int gy1 = y_top + f->metrics.line_height - 1;

    int cx0 = clip.x, cy0 = clip.y;
    int cx1 = clip.x + clip.w, cy1 = clip.y + clip.h;
    if (cx0 < 0) cx0 = 0;
    if (cy0 < 0) cy0 = 0;
    if (cx1 > fb_w) cx1 = fb_w;
    if (cy1 > fb_h) cy1 = fb_h;
    if (gx0 < cx0) gx0 = cx0;
    if (gy0 < cy0) gy0 = cy0;
    if (gx1 > cx1) gx1 = cx1;
    if (gy1 > cy1) gy1 = cy1;

    for (int y = gy0; y < gy1; y++)
        for (int xx = gx0; xx < gx1; xx++)
            fb[(size_t)y * fb_w + xx] = color;
    return adv;
}

static const realmrun_font_ops g_fallback_ops = { fb_advance, fb_draw };

void realmrun_font_fallback(realmrun_font *out, uint32_t id, int cell_w, int cell_h)
{
    if (!out) return;
    if (cell_w < 1) cell_w = 1;
    if (cell_h < 1) cell_h = 1;
    memset(out, 0, sizeof(*out));
    out->id = id;
    out->metrics.max_advance = cell_w;
    out->metrics.line_height = cell_h;
    out->metrics.descent = cell_h / 5;
    out->metrics.ascent = cell_h - out->metrics.descent;
    out->ops = &g_fallback_ops;
    out->backend = NULL;
}

/* ---- registry ------------------------------------------------------------ */

void realmrun_font_registry_init(realmrun_font_registry *r)
{
    if (!r) return;
    r->count = 0;
    memset(r->fonts, 0, sizeof(r->fonts));
}

realmrun_err realmrun_font_register(realmrun_font_registry *r, const realmrun_font *f)
{
    if (!r || !f || !f->ops) return REALMRUN_E_INVALID;
    for (int i = 0; i < r->count; i++) {
        if (r->fonts[i].id == f->id) { r->fonts[i] = *f; return REALMRUN_OK; }
    }
    if (r->count >= REALMRUN_FONT_MAX) return REALMRUN_E_OVERRUN;
    r->fonts[r->count++] = *f;
    return REALMRUN_OK;
}

const realmrun_font *realmrun_font_get(const realmrun_font_registry *r, uint32_t id)
{
    if (!r || r->count <= 0) return NULL;
    for (int i = 0; i < r->count; i++)
        if (r->fonts[i].id == id) return &r->fonts[i];
    return &r->fonts[0]; /* fallback: first registered font */
}

/* ---- measure ------------------------------------------------------------- */

int realmrun_font_measure(const realmrun_font *f, const char *s, size_t len)
{
    if (!f || !s || !f->ops || !f->ops->glyph_advance) return 0;
    int w = 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char ch = (unsigned char)s[i];
        if (ch == '\0') break;
        w += f->ops->glyph_advance(f, ch);
    }
    return w;
}

int realmrun_font_text_width(const realmrun_font *f, const char *s)
{
    if (!s) return 0;
    return realmrun_font_measure(f, s, strlen(s));
}

/* ---- layout -------------------------------------------------------------- */

/* Byte count of the longest prefix of `s` whose width fits in `avail` pixels. */
static size_t fit_prefix(const realmrun_font *f, const char *s, size_t len,
                         int avail, int *out_w)
{
    int w = 0;
    size_t i = 0;
    for (; i < len; i++) {
        unsigned char ch = (unsigned char)s[i];
        if (ch == '\0') break;
        int a = f->ops->glyph_advance(f, ch);
        if (w + a > avail) break;
        w += a;
    }
    if (out_w) *out_w = w;
    return i;
}

realmrun_font_line realmrun_font_layout(const realmrun_font *f, const char *s,
                                        realmrun_ui_rect rect,
                                        realmrun_font_align align,
                                        char *out, size_t out_size)
{
    realmrun_font_line line;
    memset(&line, 0, sizeof(line));

    char buf[REALMRUN_FONT_LINE_MAX];
    buf[0] = '\0';
    if (!f || !f->ops || !f->ops->glyph_advance || !s) {
        if (out && out_size) out[0] = '\0';
        line.x = rect.x;
        line.y_top = rect.y;
        return line;
    }

    size_t slen = strlen(s);
    int avail = rect.w > 0 ? rect.w : 0;
    int full_w = realmrun_font_measure(f, s, slen);

    size_t keep;   /* bytes of `s` to copy */
    int ell = 0;
    if (full_w <= avail) {
        keep = slen;
    } else {
        /* Overflow: reserve room for "..." then keep the fitting prefix. */
        int ell_w = realmrun_font_measure(f, "...", 3);
        if (ell_w > avail) {
            keep = 0; /* not even the ellipsis fits */
        } else {
            int pw = 0;
            keep = fit_prefix(f, s, slen, avail - ell_w, &pw);
            ell = 1;
        }
    }

    /* Assemble the (possibly ellipsised) line into buf, bounded. */
    size_t n = 0;
    size_t cap = sizeof(buf) - 1;
    for (size_t i = 0; i < keep && n < cap; i++) buf[n++] = s[i];
    if (ell) {
        for (int k = 0; k < 3 && n < cap; k++) buf[n++] = '.';
    }
    buf[n] = '\0';

    int w = realmrun_font_measure(f, buf, n);

    int x = rect.x;
    if (align == REALMRUN_FONT_ALIGN_CENTER)
        x = rect.x + (avail - w) / 2;
    else if (align == REALMRUN_FONT_ALIGN_RIGHT)
        x = rect.x + (avail - w);
    if (x < rect.x) x = rect.x;

    int y_top = rect.y + (rect.h - f->metrics.line_height) / 2;
    if (y_top < rect.y) y_top = rect.y;

    line.x = x;
    line.y_top = y_top;
    line.baseline = y_top + f->metrics.ascent;
    line.width = w;
    line.length = n;
    line.ellipsized = ell;

    if (out && out_size) {
        size_t m = n < out_size - 1 ? n : out_size - 1;
        memcpy(out, buf, m);
        out[m] = '\0';
        line.length = m;
    }
    return line;
}

/* ---- draw ---------------------------------------------------------------- */

realmrun_font_line realmrun_font_draw(const realmrun_font *f, uint8_t *fb,
                                      int fb_w, int fb_h, const char *s,
                                      realmrun_ui_rect rect,
                                      realmrun_font_align align, uint8_t color)
{
    char buf[REALMRUN_FONT_LINE_MAX];
    realmrun_font_line line = realmrun_font_layout(f, s, rect, align, buf, sizeof(buf));
    if (!fb || fb_w <= 0 || fb_h <= 0 || !f || !f->ops || !f->ops->draw_glyph)
        return line;

    /* Clip region = the layout rect intersected with the framebuffer. */
    realmrun_ui_rect clip = rect;
    if (clip.x < 0) { clip.w += clip.x; clip.x = 0; }
    if (clip.y < 0) { clip.h += clip.y; clip.y = 0; }
    if (clip.x + clip.w > fb_w) clip.w = fb_w - clip.x;
    if (clip.y + clip.h > fb_h) clip.h = fb_h - clip.y;
    if (clip.w <= 0 || clip.h <= 0) return line;

    int x = line.x;
    for (size_t i = 0; i < line.length; i++) {
        unsigned char ch = (unsigned char)buf[i];
        x += f->ops->draw_glyph(f, fb, fb_w, fb_h, x, line.y_top, ch, color, clip);
    }
    return line;
}

/* ---- UI render text callback --------------------------------------------- */

void realmrun_font_text_node(uint8_t *fb, const realmrun_ui *ui,
                             const realmrun_ui_screen *scr,
                             const realmrun_ui_node *node,
                             realmrun_ui_rect dst, void *user)
{
    (void)scr;
    const realmrun_font_text_ctx *ctx = (const realmrun_font_text_ctx *)user;
    if (!fb || !ui || !node || !ctx || !ctx->fonts) return;

    char label[REALMRUN_FONT_LINE_MAX];
    if (realmrun_ui_node_label(ui, node, label, sizeof(label)) != REALMRUN_OK)
        return;

    const realmrun_font *f = realmrun_font_get(ctx->fonts, node->fontid);
    if (!f) return;
    realmrun_font_draw(f, fb, REALMRUN_UI_CANVAS_W, REALMRUN_UI_CANVAS_H,
                       label, dst, ctx->align, ctx->color);
}
