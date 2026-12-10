/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_TTF_ATLAS_H
#define REALMRUN_TTF_ATLAS_H

#include "../ui/hud.h"

/* Optional runtime TrueType glyph-atlas renderer backed by dlopen() of
 * libSDL2_ttf-2.0.so.0 (NO hard -lSDL2_ttf link dependency, ZERO per-frame heap
 * allocation, D-019 compliant).
 *
 * Pre-renders printable ASCII 32..126 across 5 typography tiers at startup:
 *   - Display fonts (LG/MD/SM): <data_dir>/FONTS/UNCIAL.TTF (case-insensitive)
 *     with system serif fallback if UNCIAL.TTF is absent.
 *   - UI body fonts (UI_MD/UI_SM): Liberation Sans / DejaVu Sans from system
 *     TrueType directories.
 *
 * If libSDL2_ttf cannot be dlopen'd or no font files resolve,
 * realmrun_ttf_atlas_init() returns 0 cleanly and callers fall back to the
 * pure-C HUD bitmap font. */

#define REALMRUN_TTF_STYLE_COUNT 5
#define REALMRUN_TTF_FIRST_CHAR  32
#define REALMRUN_TTF_LAST_CHAR   126
#define REALMRUN_TTF_CHAR_COUNT  (REALMRUN_TTF_LAST_CHAR - REALMRUN_TTF_FIRST_CHAR + 1)

typedef struct {
    uint32_t off;     /* offset inside style bitmap pool (in bytes) */
    uint8_t  w;
    uint8_t  h;
    int8_t   xoff;
    int8_t   yoff;
    uint8_t  advance;
} realmrun_ttf_glyph;

typedef struct {
    int                loaded;
    int                line_height;
    int                ascent;
    realmrun_ttf_glyph glyphs[REALMRUN_TTF_CHAR_COUNT];
    uint8_t           *bits; /* 1 byte per pixel coverage (>0 = inked) */
    size_t             bits_len;
} realmrun_ttf_face;

typedef struct {
    int                   available;
    realmrun_ttf_face     faces[REALMRUN_TTF_STYLE_COUNT];
    realmrun_text_renderer renderer;
} realmrun_ttf_atlas;

/* Initializes `atlas` using `data_dir` (may be NULL) to locate UNCIAL.TTF.
 * Returns 1 if at least one UI/display face baked successfully, 0 otherwise. */
int realmrun_ttf_atlas_init(realmrun_ttf_atlas *atlas, const char *data_dir);

/* Frees all pre-baked glyph bitmaps and zeroes `atlas`. Safe on zeroed atlas. */
void realmrun_ttf_atlas_free(realmrun_ttf_atlas *atlas);

#endif
