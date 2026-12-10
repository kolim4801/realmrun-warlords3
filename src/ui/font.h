/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_FONT_H
#define REALMRUN_FONT_H

#include <stddef.h>
#include <stdint.h>
#include "../core/error.h"
#include "ui.h"

/* Font layer (T-M3-04a) on top of the SAGE UI engine (T-M3-03).
 *
 * A font is an abstraction with (a) metrics (ascent/descent/line-height/advance)
 * keyed by the SAGE font-id (the UI node's col 8 — see ui.h `fontid`), (b) a
 * per-glyph advance so text can be measured, and (c) an optional glyph draw op
 * into the engine's 8-bit indexed 640x480 framebuffer. On top of those the layer
 * provides text measuring and single-line layout (left/centre/right alignment,
 * clip to a rect, ellipsis on overflow).
 *
 * Two backends plug the same vtable:
 *   - the pure-C fixed-cell "box" font (realmrun_font_fallback): deterministic
 *     metrics and drawing, no external dependency — the CI / test / headless
 *     backend, and the last-resort fallback when no real font is available;
 *   - an SDL_ttf backend in src/platform (src/platform/font_sdl_ttf.*), compiled
 *     only when CMake finds SDL2_ttf (optional — the box has none, the Mac does),
 *     loading the user-supplied display font (UNCIAL.TTF) from the user's install
 *     and a metric-compatible Liberation Sans as the Arial substitute. Font files
 *     are NEVER bundled in this repo; the backend locates them at runtime.
 *
 * Pure C11, no SDL in this header or font.c: the font struct only holds a vtable
 * of function pointers, so the SDL_ttf backend lives entirely in src/platform.
 * No heap: fonts live in caller storage / a fixed registry; measuring, layout
 * and drawing allocate nothing. ASCII bytes only — each byte is one glyph; a
 * non-printable byte renders as the font's "missing glyph" box but still advances
 * so metrics stay deterministic. */

/* Fixed registry capacity: a real .RES file carries <=7 fonts (S-M3-01b). */
#define REALMRUN_FONT_MAX 16

/* Longest laid-out line the layout/draw helpers will emit (chars + NUL). */
#define REALMRUN_FONT_LINE_MAX 256

typedef enum {
    REALMRUN_FONT_ALIGN_LEFT = 0,
    REALMRUN_FONT_ALIGN_CENTER,
    REALMRUN_FONT_ALIGN_RIGHT
} realmrun_font_align;

/* Vertical metrics, in pixels. For the fixed-cell font advance == cell width and
 * every glyph shares it; a proportional (TTF) backend reports its widest advance
 * in `max_advance` and varies the real advance per glyph via ops.glyph_advance. */
typedef struct {
    int ascent;       /* top of the cell down to the baseline */
    int descent;      /* baseline down to the bottom of the cell (>= 0) */
    int line_height;  /* baseline-to-baseline advance (>= ascent + descent) */
    int max_advance;  /* widest glyph advance (fixed-cell: the cell width) */
} realmrun_font_metrics;

typedef struct realmrun_font realmrun_font;

/* Backend vtable. Both pointers are pure over the font; neither allocates. */
typedef struct {
    /* Horizontal advance, in pixels, of the glyph for byte `ch`. */
    int (*glyph_advance)(const realmrun_font *f, unsigned char ch);

    /* Draw the glyph for `ch` with the top-left of its cell at (x, y_top) into
     * the 8-bit indexed framebuffer (`fb_w` x `fb_h`), colour index `color`,
     * clipped to `clip` (already intersected with the framebuffer by the layer).
     * Returns the glyph advance. May be NULL for a measure-only font. */
    int (*draw_glyph)(const realmrun_font *f, uint8_t *fb, int fb_w, int fb_h,
                      int x, int y_top, unsigned char ch, uint8_t color,
                      realmrun_ui_rect clip);
} realmrun_font_ops;

struct realmrun_font {
    uint32_t id;                    /* SAGE font-id (UI node col 8) */
    realmrun_font_metrics metrics;
    const realmrun_font_ops *ops;   /* vtable; must outlive the font */
    void *backend;                  /* backend data (e.g. TTF_Font*); may be NULL */
};

/* ---- fixed-cell fallback font -------------------------------------------- */

/* Initialise `out` as a deterministic fixed-cell box font: id `id`, cell
 * `cell_w` x `cell_h`. Metrics: max_advance = cell_w, line_height = cell_h,
 * descent = cell_h / 5 (so ascent = cell_h - descent). A space advances but
 * draws nothing; every other byte draws an inset box (printable or not), which
 * gives tests a deterministic "text was drawn here" signal without reproducing
 * any real glyph shapes. cell_w/cell_h are clamped to >= 1. */
void realmrun_font_fallback(realmrun_font *out, uint32_t id, int cell_w, int cell_h);

/* ---- registry ------------------------------------------------------------ */

typedef struct {
    realmrun_font fonts[REALMRUN_FONT_MAX];
    int count;
} realmrun_font_registry;

void realmrun_font_registry_init(realmrun_font_registry *r);

/* Copy `f` into the registry keyed by f->id (replacing an existing same-id
 * entry). Returns REALMRUN_E_INVALID on bad args, REALMRUN_E_OVERRUN if full. */
realmrun_err realmrun_font_register(realmrun_font_registry *r, const realmrun_font *f);

/* The font registered for `id`; if none, the first registered font (so a node
 * with an unmapped font-id still renders); NULL only if the registry is empty. */
const realmrun_font *realmrun_font_get(const realmrun_font_registry *r, uint32_t id);

/* ---- measure + layout ---------------------------------------------------- */

/* Pixel width of the first `len` bytes of `s` (stops early at a NUL). */
int realmrun_font_measure(const realmrun_font *f, const char *s, size_t len);

/* Pixel width of NUL-terminated `s`. */
int realmrun_font_text_width(const realmrun_font *f, const char *s);

typedef struct {
    int x;          /* aligned left pixel where the (clipped) text starts */
    int y_top;      /* top pixel of the text cell (vertically centred in rect) */
    int baseline;   /* y of the baseline (y_top + ascent) */
    int width;      /* pixel width of the laid-out text */
    size_t length;  /* bytes written to `out` (excluding the NUL) */
    int ellipsized; /* 1 if the text overflowed and was cut with "..." */
} realmrun_font_line;

/* Lay out a single line of `s` within `rect` with `align`, clipping to rect.w.
 * On overflow, keep as many leading bytes as fit and append "..." (dropping more
 * leading bytes until the ellipsis also fits; if even "..." does not fit the
 * output is empty). The result string is written to `out` (always NUL-terminated
 * when out_size > 0, truncated to out_size and REALMRUN_FONT_LINE_MAX). `out` may
 * be NULL to measure/plan without copying. Vertically centres the line in rect. */
realmrun_font_line realmrun_font_layout(const realmrun_font *f, const char *s,
                                        realmrun_ui_rect rect,
                                        realmrun_font_align align,
                                        char *out, size_t out_size);

/* ---- draw ---------------------------------------------------------------- */

/* Lay out `s` in `rect` with `align` and draw it into the 8-bit indexed
 * framebuffer (`fb_w` x `fb_h`) in colour index `color`, clipping every glyph to
 * rect intersected with the framebuffer. No-op drawing (but still returns the
 * geometry) if the font has no draw_glyph op. Returns the laid-out line. */
realmrun_font_line realmrun_font_draw(const realmrun_font *f, uint8_t *fb,
                                      int fb_w, int fb_h, const char *s,
                                      realmrun_ui_rect rect,
                                      realmrun_font_align align, uint8_t color);

/* ---- UI render text callback --------------------------------------------- */

/* Context pointed at by `user` when realmrun_font_text_node is used as the
 * realmrun_ui_render text callback (ui.h). */
typedef struct {
    const realmrun_font_registry *fonts; /* font set to resolve node->fontid in */
    realmrun_font_align align;           /* alignment within the node rect */
    uint8_t color;                       /* palette index to draw text in */
} realmrun_font_text_ctx;

/* A realmrun_ui_draw_cb: draws the node's inline label (realmrun_ui_node_label)
 * with the font whose id == node->fontid (or the registry fallback), aligned and
 * clipped to the node's `dst` rect. `user` is a realmrun_font_text_ctx*. No-op if
 * the node has no label or `user`/its registry is NULL. */
void realmrun_font_text_node(uint8_t *fb, const realmrun_ui *ui,
                             const realmrun_ui_screen *scr,
                             const realmrun_ui_node *node,
                             realmrun_ui_rect dst, void *user);

#endif
