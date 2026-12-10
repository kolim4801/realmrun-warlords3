/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_BMP_H
#define REALMRUN_BMP_H

#include <stddef.h>
#include <stdint.h>
#include "error.h"

/* Windows BMP, 8 bpp, BI_RGB (uncompressed), 256-entry RGBQUAD palette
 * (docs/FORMATS.md §"M1 record spec (S-M1-02)", STRAT_L/STRAT_S minimaps).
 *
 * Decoded into the same shape as the PCX decoder: 8-bit palette indices plus a
 * 256 * (R,G,B) 8-bit palette, so a caller can render either source the same
 * way. Rows are returned top-to-bottom (row 0 = top), regardless of whether the
 * file stored them bottom-up (positive height) or top-down (negative height).
 * The palette is the BMP's own embedded one (full 0-255 range), independent of
 * WAR3.PAL. Non-8bpp or compressed BMPs are rejected with
 * REALMRUN_E_UNSUPPORTED. */
typedef struct {
    uint16_t width;
    uint16_t height;
    uint8_t *pixels;      /* width*height bytes, row-major; owned, free with realmrun_bmp_free */
    uint8_t palette[768]; /* 256 * (R,G,B), 8-bit (RGBQUAD B,G,R,0 reordered to R,G,B) */
} realmrun_bmp;

/* Decodes a whole BMP file already read into memory. Never reads past data[len]. */
realmrun_err realmrun_bmp_decode(const uint8_t *data, size_t len, realmrun_bmp *out);

void realmrun_bmp_free(realmrun_bmp *img);

#endif
