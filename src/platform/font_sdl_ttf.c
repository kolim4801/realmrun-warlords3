/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "font_sdl_ttf.h"

#include <string.h>

/* SDL_ttf backend (T-M3-04a). Compiled only with SDL2_ttf (see CMake). Not built
 * on the CI box, so it is exercised on the owner's Mac / L2 runs rather than by
 * ctest; the pure-C fallback carries every automated test.
 *
 * Glyph advances are cached at wrap time via TTF_GlyphMetrics (no surface, no
 * heap) so realmrun_font_measure/layout stay allocation-free. Drawing renders
 * one glyph at a time with TTF_RenderGlyph_Solid (an 8-bit coverage surface) and
 * copies the covered pixels as the caller's palette index; glyph-atlas caching
 * to avoid that per-glyph surface is a follow-up (noted in the HANDOFF-LOG). */

static int ttf_advance(const realmrun_font *f, unsigned char ch)
{
    const realmrun_font_ttf *c = (const realmrun_font_ttf *)f->backend;
    return c ? c->advance[ch] : 0;
}

static int ttf_draw(const realmrun_font *f, uint8_t *fb, int fb_w, int fb_h,
                    int x, int y_top, unsigned char ch, uint8_t color,
                    realmrun_ui_rect clip)
{
    const realmrun_font_ttf *c = (const realmrun_font_ttf *)f->backend;
    if (!c || !c->ttf) return 0;
    int adv = c->advance[ch];
    if (ch == ' ') return adv;

    SDL_Color white = { 255, 255, 255, 255 };
    SDL_Surface *s = TTF_RenderGlyph_Solid(c->ttf, ch, white);
    if (!s) return adv;

    int cx0 = clip.x, cy0 = clip.y;
    int cx1 = clip.x + clip.w, cy1 = clip.y + clip.h;
    if (cx0 < 0) cx0 = 0;
    if (cy0 < 0) cy0 = 0;
    if (cx1 > fb_w) cx1 = fb_w;
    if (cy1 > fb_h) cy1 = fb_h;

    const uint8_t *px = (const uint8_t *)s->pixels;
    for (int gy = 0; gy < s->h; gy++) {
        int dy = y_top + gy;
        if (dy < cy0 || dy >= cy1) continue;
        const uint8_t *row = px + (size_t)gy * s->pitch;
        for (int gx = 0; gx < s->w; gx++) {
            int dx = x + gx;
            if (dx < cx0 || dx >= cx1) continue;
            if (row[gx]) /* non-zero coverage index -> foreground */
                fb[(size_t)dy * fb_w + dx] = color;
        }
    }
    SDL_FreeSurface(s);
    return adv;
}

static const realmrun_font_ops g_ttf_ops = { ttf_advance, ttf_draw };

realmrun_err realmrun_font_ttf_wrap(realmrun_font *out, realmrun_font_ttf *cache,
                                    uint32_t id, TTF_Font *ttf)
{
    if (!out || !cache || !ttf) return REALMRUN_E_INVALID;

    memset(cache, 0, sizeof(*cache));
    cache->ttf = ttf;
    cache->owned = 0;

    int max_adv = 0;
    for (int ch = 0; ch < 256; ch++) {
        int adv = 0;
        /* Printable ASCII only; other bytes advance by the space width so the
         * grid stays deterministic even for control/high bytes. */
        if (ch >= 32 && ch < 127 && TTF_GlyphIsProvided(ttf, (Uint16)ch)) {
            int minx, maxx, miny, maxy;
            if (TTF_GlyphMetrics(ttf, (Uint16)ch, &minx, &maxx, &miny, &maxy, &adv) != 0)
                adv = 0;
        }
        cache->advance[ch] = adv;
        if (adv > max_adv) max_adv = adv;
    }
    /* Fill unprovided/control bytes with the space advance (or max as a floor). */
    int space = cache->advance[' '];
    if (space <= 0) space = max_adv > 0 ? max_adv : 1;
    for (int ch = 0; ch < 256; ch++)
        if (cache->advance[ch] <= 0) cache->advance[ch] = space;

    memset(out, 0, sizeof(*out));
    out->id = id;
    out->metrics.ascent = TTF_FontAscent(ttf);
    out->metrics.descent = -TTF_FontDescent(ttf); /* SDL descent is negative */
    out->metrics.line_height = TTF_FontLineSkip(ttf);
    out->metrics.max_advance = max_adv > 0 ? max_adv : space;
    out->ops = &g_ttf_ops;
    out->backend = cache;
    return REALMRUN_OK;
}

realmrun_err realmrun_font_ttf_open(realmrun_font *out, realmrun_font_ttf *cache,
                                    uint32_t id, const char *path, int pt)
{
    if (!out || !cache || !path) return REALMRUN_E_INVALID;
    TTF_Font *ttf = TTF_OpenFont(path, pt);
    if (!ttf) return REALMRUN_E_NOT_FOUND;
    realmrun_err e = realmrun_font_ttf_wrap(out, cache, id, ttf);
    if (e != REALMRUN_OK) { TTF_CloseFont(ttf); return e; }
    cache->owned = 1;
    return REALMRUN_OK;
}

void realmrun_font_ttf_close(realmrun_font_ttf *cache)
{
    if (!cache) return;
    if (cache->owned && cache->ttf) TTF_CloseFont(cache->ttf);
    memset(cache, 0, sizeof(*cache));
}
