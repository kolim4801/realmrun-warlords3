/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_FONT_SDL_TTF_H
#define REALMRUN_FONT_SDL_TTF_H

/* SDL_ttf backend for the T-M3-04a font layer. Lives in src/platform (the only
 * place SDL may appear) and is compiled ONLY when CMake finds SDL2_ttf — the
 * Linux build box has none, the owner's Mac does. The pure-C fixed-cell fallback
 * (src/ui/font.c) covers CI / headless; this wraps a real TrueType face for the
 * actual on-device render.
 *
 * Font files are NEVER bundled in the repo. The display font (UNCIAL.TTF) comes
 * from the user's own install at runtime; "Arial" (which the game references but
 * does not ship, S-M3-01) is substituted by a metric-compatible Liberation Sans
 * located on the system at runtime (SIL OFL 1.1, docs/CREDITS.md). This header
 * only wraps an already-opened TTF_Font into the engine's realmrun_font vtable;
 * locating/opening the files is the caller's job (or the open helper below). */

#include <SDL_ttf.h>
#include "../ui/font.h"

/* Backend data for one wrapped face. Must outlive the realmrun_font that points
 * at it. advance[] caches the ASCII glyph advances so measuring never touches
 * SDL. `owned` records whether realmrun_font_ttf_close should close `ttf`. */
typedef struct {
    TTF_Font *ttf;
    int advance[256];
    int owned;
} realmrun_font_ttf;

/* Wrap an already-opened `ttf` as the font `out` keyed by `id` (SAGE font-id).
 * Fills `cache` (which `out->backend` points at — it must outlive `out`) with
 * the metric caches. Does NOT take ownership of `ttf`. REALMRUN_E_INVALID on bad
 * args. */
realmrun_err realmrun_font_ttf_wrap(realmrun_font *out, realmrun_font_ttf *cache,
                                    uint32_t id, TTF_Font *ttf);

/* Open the TrueType face at `path` at `pt` points (TTF_OpenFont) and wrap it;
 * the opened face is owned by `cache` (close with realmrun_font_ttf_close).
 * REALMRUN_E_NOT_FOUND if the file cannot be opened. TTF_Init() must have been
 * called by the caller beforehand. */
realmrun_err realmrun_font_ttf_open(realmrun_font *out, realmrun_font_ttf *cache,
                                    uint32_t id, const char *path, int pt);

/* Close the owned face (if any) and clear `cache`. Safe on a zeroed cache. */
void realmrun_font_ttf_close(realmrun_font_ttf *cache);

#endif
