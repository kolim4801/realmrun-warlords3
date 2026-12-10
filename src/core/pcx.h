/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_PCX_H
#define REALMRUN_PCX_H

#include <stddef.h>
#include <stdint.h>
#include "error.h"

/* ZSoft PCX v5, 8bpp/1-plane RLE, 256-colour palette appended at EOF
 * (docs/FORMATS.md S-M1-01). */
typedef struct {
    uint16_t width;
    uint16_t height;
    uint8_t *pixels;        /* width*height bytes, row-major palette indices; owned, free with realmrun_pcx_free */
    uint8_t palette[768];   /* 256 * (R,G,B), 8-bit already (no scaling needed, unlike .PAL) */
} realmrun_pcx;

/* Decodes a whole PCX file already read into memory. Never reads past data[len]. */
realmrun_err realmrun_pcx_decode(const uint8_t *data, size_t len, realmrun_pcx *out);

void realmrun_pcx_free(realmrun_pcx *img);

#endif
