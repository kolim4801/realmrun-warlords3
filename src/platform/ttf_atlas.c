/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "ttf_atlas.h"

#include <SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !defined(_WIN32)
#include <dirent.h>
#include <dlfcn.h>
#include <strings.h>
#endif

typedef struct TTF_Font TTF_Font;

typedef int (*pfn_ttf_init)(void);
typedef int (*pfn_ttf_was_init)(void);
typedef void (*pfn_ttf_quit)(void);
typedef TTF_Font *(*pfn_ttf_open_font)(const char *file, int ptsize);
typedef void (*pfn_ttf_close_font)(TTF_Font *font);
typedef int (*pfn_ttf_font_ascent)(const TTF_Font *font);
typedef int (*pfn_ttf_font_lineskip)(const TTF_Font *font);
typedef int (*pfn_ttf_glyph_metrics)(TTF_Font *font, Uint16 ch,
                                     int *minx, int *maxx,
                                     int *miny, int *maxy, int *advance);
typedef SDL_Surface *(*pfn_ttf_render_glyph)(TTF_Font *font, Uint16 ch, SDL_Color fg);

typedef struct {
    void                 *dl;
    pfn_ttf_init          init;
    pfn_ttf_was_init      was_init;
    pfn_ttf_quit          quit;
    pfn_ttf_open_font     open_font;
    pfn_ttf_close_font    close_font;
    pfn_ttf_font_ascent   font_ascent;
    pfn_ttf_font_lineskip font_lineskip;
    pfn_ttf_glyph_metrics glyph_metrics;
    pfn_ttf_render_glyph  render_blended;
    pfn_ttf_render_glyph  render_solid;
} ttf_api;

#if !defined(_WIN32)
static int find_entry_ci(const char *dir, const char *target, char *out, size_t cap)
{
    if (!dir || !*dir || !target || !*target) return 0;
    DIR *dp = opendir(dir);
    if (!dp) return 0;
    struct dirent *de;
    while ((de = readdir(dp)) != NULL) {
        if (strcasecmp(de->d_name, target) == 0) {
            int n = snprintf(out, cap, "%s/%s", dir, de->d_name);
            closedir(dp);
            return (n > 0 && (size_t)n < cap);
        }
    }
    closedir(dp);
    return 0;
}

static int file_readable(const char *path)
{
    if (!path || !*path) return 0;
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    fclose(f);
    return 1;
}

static void resolve_uncial_path(const char *data_dir, char *out, size_t cap)
{
    out[0] = '\0';
    if (data_dir && *data_dir) {
        char sub[512];
        if (find_entry_ci(data_dir, "FONTS", sub, sizeof(sub))) {
            if (find_entry_ci(sub, "UNCIAL.TTF", out, cap))
                return;
        }
        if (find_entry_ci(data_dir, "UNCIAL.TTF", out, cap))
            return;
    }
    static const char *const k_serif_fallbacks[] = {
        "/usr/share/fonts/truetype/liberation/LiberationSerif-Bold.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSerif-Bold.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSerif-Regular.ttf",
        NULL
    };
    for (int i = 0; k_serif_fallbacks[i]; i++) {
        if (file_readable(k_serif_fallbacks[i])) {
            snprintf(out, cap, "%s", k_serif_fallbacks[i]);
            return;
        }
    }
}

static void resolve_sans_path(char *out, size_t cap)
{
    out[0] = '\0';
    static const char *const k_sans[] = {
        "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
        NULL
    };
    for (int i = 0; k_sans[i]; i++) {
        if (file_readable(k_sans[i])) {
            snprintf(out, cap, "%s", k_sans[i]);
            return;
        }
    }
}

static int bake_ttf_face(const ttf_api *api, const char *path, int ptsize,
                         realmrun_ttf_face *out)
{
    if (!api || !path || !*path || !out) return 0;
    memset(out, 0, sizeof(*out));
    TTF_Font *font = api->open_font(path, ptsize);
    if (!font) return 0;

    out->ascent = api->font_ascent(font);
    out->line_height = api->font_lineskip(font);
    if (out->line_height <= 0) out->line_height = ptsize + 2;

    SDL_Color white = { 255, 255, 255, 255 };
    size_t cap = 16384u;
    uint8_t *pool = malloc(cap);
    if (!pool) {
        api->close_font(font);
        return 0;
    }
    size_t used = 0;

    for (int ch = REALMRUN_TTF_FIRST_CHAR; ch <= REALMRUN_TTF_LAST_CHAR; ch++) {
        realmrun_ttf_glyph *g = &out->glyphs[ch - REALMRUN_TTF_FIRST_CHAR];
        int minx = 0, maxx = 0, miny = 0, maxy = 0, adv = 0;
        if (api->glyph_metrics(font, (Uint16)ch, &minx, &maxx, &miny, &maxy, &adv) != 0)
            adv = ptsize / 2;
        if (adv < 1) adv = 1;
        if (adv > 64) adv = 64;
        g->advance = (uint8_t)adv;
        g->xoff = 0;
        g->yoff = 0;

        if (ch == ' ') continue;

        SDL_Surface *s = NULL;
        int is_argb = 0;
        if (api->render_blended) {
            s = api->render_blended(font, (Uint16)ch, white);
            if (s && s->format && s->format->BytesPerPixel == 4)
                is_argb = 1;
        }
        if (!s && api->render_solid) {
            s = api->render_solid(font, (Uint16)ch, white);
            is_argb = 0;
        }
        if (!s) continue;

        int gw = s->w > 64 ? 64 : s->w;
        int gh = s->h > 64 ? 64 : s->h;
        if (gw <= 0 || gh <= 0) {
            SDL_FreeSurface(s);
            continue;
        }

        size_t need = (size_t)gw * (size_t)gh;
        if (used + need > cap) {
            size_t ncap = cap * 2u;
            while (ncap < used + need) ncap *= 2u;
            if (ncap > 1048576u) {
                SDL_FreeSurface(s);
                break;
            }
            uint8_t *np = realloc(pool, ncap);
            if (!np) {
                SDL_FreeSurface(s);
                break;
            }
            pool = np;
            cap = ncap;
        }

        int span = maxx - minx;
        if (span > 0 && gw <= span + 1 && minx > 0 && gw + minx <= adv)
            g->xoff = (int8_t)minx;
        g->off = (uint32_t)used;
        g->w = (uint8_t)gw;
        g->h = (uint8_t)gh;

        if (SDL_MUSTLOCK(s)) SDL_LockSurface(s);
        const uint8_t *px = (const uint8_t *)s->pixels;
        for (int gy = 0; gy < gh; gy++) {
            const uint8_t *row = px + (size_t)gy * (size_t)s->pitch;
            for (int gx = 0; gx < gw; gx++) {
                uint8_t cov = 0;
                if (is_argb) {
                    uint32_t v = ((const uint32_t *)row)[gx];
                    uint8_t a = (uint8_t)((v >> s->format->Ashift) & 0xffu);
                    cov = (a >= 72u) ? 1u : 0u;
                } else {
                    cov = row[gx] ? 1u : 0u;
                }
                pool[used + (size_t)gy * (size_t)gw + (size_t)gx] = cov;
            }
        }
        if (SDL_MUSTLOCK(s)) SDL_UnlockSurface(s);
        used += need;
        SDL_FreeSurface(s);
    }

    api->close_font(font);
    out->bits = pool;
    out->bits_len = used;
    out->loaded = 1;
    return 1;
}
#endif

static const realmrun_ttf_face *pick_face(const realmrun_ttf_atlas *a,
                                          realmrun_text_style style)
{
    if (!a || !a->available) return NULL;
    int idx = (int)style;
    if (idx < 0 || idx >= REALMRUN_TTF_STYLE_COUNT) idx = 0;
    if (a->faces[idx].loaded) return &a->faces[idx];
    for (int i = 0; i < REALMRUN_TTF_STYLE_COUNT; i++)
        if (a->faces[i].loaded) return &a->faces[i];
    return NULL;
}

static int ttf_measure_cb(void *ctx, const char *str, realmrun_text_style style)
{
    const realmrun_ttf_atlas *a = (const realmrun_ttf_atlas *)ctx;
    const realmrun_ttf_face *f = pick_face(a, style);
    if (!str || !*str) return 0;
    if (!f) return (int)strlen(str) * 6;
    int w = 0;
    for (const unsigned char *p = (const unsigned char *)str; *p; p++) {
        unsigned c = *p;
        if (c < REALMRUN_TTF_FIRST_CHAR || c > REALMRUN_TTF_LAST_CHAR)
            c = ' ';
        w += f->glyphs[c - REALMRUN_TTF_FIRST_CHAR].advance;
    }
    return w;
}

static void blit_face_str(const realmrun_ttf_face *f, uint8_t *fb,
                          int fb_w, int fb_h, int pitch,
                          int sx, int sy, const char *str, uint8_t color)
{
    int cx = sx;
    for (const unsigned char *p = (const unsigned char *)str; *p; p++) {
        unsigned c = *p;
        if (c < REALMRUN_TTF_FIRST_CHAR || c > REALMRUN_TTF_LAST_CHAR)
            c = ' ';
        const realmrun_ttf_glyph *g = &f->glyphs[c - REALMRUN_TTF_FIRST_CHAR];
        if (g->w > 0 && g->h > 0 && f->bits) {
            const uint8_t *src = f->bits + g->off;
            for (int gy = 0; gy < (int)g->h; gy++) {
                int dy = sy + g->yoff + gy;
                if (dy < 0 || dy >= fb_h) continue;
                uint8_t *dst = fb + (size_t)dy * (size_t)pitch;
                const uint8_t *srow = src + (size_t)gy * g->w;
                for (int gx = 0; gx < (int)g->w; gx++) {
                    int dx = cx + g->xoff + gx;
                    if (dx >= 0 && dx < fb_w && srow[gx])
                        dst[dx] = color;
                }
            }
        }
        cx += g->advance;
    }
}

static void ttf_draw_cb(void *ctx, uint8_t *fb, int fb_w, int fb_h, int pitch,
                        int x, int y, const char *str, uint8_t color,
                        int shadow_color, realmrun_text_style style,
                        realmrun_text_align align)
{
    if (!fb || !str || !*str || fb_w <= 0 || fb_h <= 0) return;
    if (pitch <= 0) pitch = fb_w;
    const realmrun_ttf_atlas *a = (const realmrun_ttf_atlas *)ctx;
    const realmrun_ttf_face *f = pick_face(a, style);
    if (!f) {
        int tw = (int)strlen(str) * 6;
        int sx = (align == REALMRUN_TEXT_ALIGN_CENTER) ? (x - tw / 2)
               : (align == REALMRUN_TEXT_ALIGN_RIGHT)  ? (x - tw)
                                                       : x;
        if (shadow_color >= 0)
            realmrun_hud_font_text(fb, fb_w, fb_h, pitch, sx + 1, y + 1, str,
                                   (uint8_t)shadow_color);
        realmrun_hud_font_text(fb, fb_w, fb_h, pitch, sx, y, str, color);
        return;
    }

    int tw = ttf_measure_cb(ctx, str, style);
    int sx = (align == REALMRUN_TEXT_ALIGN_CENTER) ? (x - tw / 2)
           : (align == REALMRUN_TEXT_ALIGN_RIGHT)  ? (x - tw)
                                                   : x;
    if (shadow_color >= 0)
        blit_face_str(f, fb, fb_w, fb_h, pitch, sx + 1, y + 1, str,
                      (uint8_t)shadow_color);
    blit_face_str(f, fb, fb_w, fb_h, pitch, sx, y, str, color);
}

int realmrun_ttf_atlas_init(realmrun_ttf_atlas *atlas, const char *data_dir)
{
    if (!atlas) return 0;
    memset(atlas, 0, sizeof(*atlas));

#if !defined(_WIN32)
    ttf_api api;
    memset(&api, 0, sizeof(api));
    api.dl = dlopen("libSDL2_ttf-2.0.so.0", RTLD_LAZY);
    if (!api.dl) api.dl = dlopen("libSDL2_ttf-2.0.so", RTLD_LAZY);
    if (!api.dl) api.dl = dlopen("libSDL2_ttf.so", RTLD_LAZY);
    if (!api.dl) return 0;

    api.init           = (pfn_ttf_init)dlsym(api.dl, "TTF_Init");
    api.was_init       = (pfn_ttf_was_init)dlsym(api.dl, "TTF_WasInit");
    api.quit           = (pfn_ttf_quit)dlsym(api.dl, "TTF_Quit");
    api.open_font      = (pfn_ttf_open_font)dlsym(api.dl, "TTF_OpenFont");
    api.close_font     = (pfn_ttf_close_font)dlsym(api.dl, "TTF_CloseFont");
    api.font_ascent    = (pfn_ttf_font_ascent)dlsym(api.dl, "TTF_FontAscent");
    api.font_lineskip  = (pfn_ttf_font_lineskip)dlsym(api.dl, "TTF_FontLineSkip");
    api.glyph_metrics  = (pfn_ttf_glyph_metrics)dlsym(api.dl, "TTF_GlyphMetrics");
    api.render_blended = (pfn_ttf_render_glyph)dlsym(api.dl, "TTF_RenderGlyph_Blended");
    api.render_solid   = (pfn_ttf_render_glyph)dlsym(api.dl, "TTF_RenderGlyph_Solid");

    if (!api.init || !api.open_font || !api.close_font ||
        !api.font_ascent || !api.font_lineskip || !api.glyph_metrics ||
        (!api.render_blended && !api.render_solid)) {
        dlclose(api.dl);
        return 0;
    }

    int already_init = api.was_init ? api.was_init() : 0;
    if (!already_init && api.init() != 0) {
        dlclose(api.dl);
        return 0;
    }

    char uncial[512], sans[512];
    resolve_uncial_path(data_dir, uncial, sizeof(uncial));
    resolve_sans_path(sans, sizeof(sans));
    if (!sans[0] && uncial[0]) snprintf(sans, sizeof(sans), "%s", uncial);
    if (!uncial[0] && sans[0]) snprintf(uncial, sizeof(uncial), "%s", sans);

    static const int k_pts[REALMRUN_TTF_STYLE_COUNT] = {
        10, /* UI_SM */
        12, /* UI_MD */
        12, /* DISPLAY_SM */
        16, /* DISPLAY_MD */
        22  /* DISPLAY_LG */
    };
    const char *paths[REALMRUN_TTF_STYLE_COUNT] = {
        sans, sans, uncial, uncial, uncial
    };

    int any = 0;
    for (int i = 0; i < REALMRUN_TTF_STYLE_COUNT; i++) {
        if (bake_ttf_face(&api, paths[i], k_pts[i], &atlas->faces[i]))
            any = 1;
    }

    if (!already_init && api.quit)
        api.quit();
    dlclose(api.dl);
    if (!any) {
        realmrun_ttf_atlas_free(atlas);
        return 0;
    }

    atlas->available = 1;
    atlas->renderer.ctx = atlas;
    atlas->renderer.measure_text = ttf_measure_cb;
    atlas->renderer.draw_text = ttf_draw_cb;
    return 1;
#else
    (void)data_dir;
    return 0;
#endif
}

void realmrun_ttf_atlas_free(realmrun_ttf_atlas *atlas)
{
    if (!atlas) return;
    for (int i = 0; i < REALMRUN_TTF_STYLE_COUNT; i++)
        free(atlas->faces[i].bits);
    memset(atlas, 0, sizeof(*atlas));
}
