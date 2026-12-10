/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "pcx.h"

#include <stdlib.h>
#include <string.h>

#define PCX_HEADER_SIZE 128
#define PCX_PALETTE_MARKER 0x0C
#define PCX_PALETTE_BLOCK_SIZE 769 /* 1 marker byte + 768 RGB bytes */

static uint16_t read_u16le(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

realmrun_err realmrun_pcx_decode(const uint8_t *data, size_t len, realmrun_pcx *out)
{
    if (!data || !out) return REALMRUN_E_INVALID;
    memset(out, 0, sizeof(*out));

    if (len < PCX_HEADER_SIZE) return REALMRUN_E_TRUNCATED;

    uint8_t manufacturer = data[0];
    uint8_t version = data[1];
    uint8_t encoding = data[2];
    uint8_t bpp = data[3];
    uint16_t xmin = read_u16le(data + 4);
    uint16_t ymin = read_u16le(data + 6);
    uint16_t xmax = read_u16le(data + 8);
    uint16_t ymax = read_u16le(data + 10);
    uint8_t nplanes = data[65];
    uint16_t bytes_per_line = read_u16le(data + 66);

    if (manufacturer != 0x0A || version != 5 || encoding != 1 || bpp != 8 || nplanes != 1)
        return REALMRUN_E_UNSUPPORTED;

    if (xmax < xmin || ymax < ymin) return REALMRUN_E_INVALID;

    uint32_t width = (uint32_t)(xmax - xmin) + 1u;
    uint32_t height = (uint32_t)(ymax - ymin) + 1u;
    if (width == 0 || height == 0 || width > 0xFFFF || height > 0xFFFF) return REALMRUN_E_INVALID;
    if (bytes_per_line < width) return REALMRUN_E_INVALID;

    if (len < PCX_HEADER_SIZE + PCX_PALETTE_BLOCK_SIZE) return REALMRUN_E_TRUNCATED;

    size_t palette_offset = len - PCX_PALETTE_BLOCK_SIZE;
    if (palette_offset < PCX_HEADER_SIZE) return REALMRUN_E_TRUNCATED;
    if (data[palette_offset] != PCX_PALETTE_MARKER) return REALMRUN_E_INVALID;

    size_t total = (size_t)bytes_per_line * (size_t)height;
    uint8_t *decoded = malloc(total > 0 ? total : 1);
    if (!decoded) return REALMRUN_E_NOMEM;

    size_t in_pos = PCX_HEADER_SIZE;
    size_t in_end = palette_offset;
    size_t out_pos = 0;
    realmrun_err err = REALMRUN_OK;

    while (out_pos < total) {
        if (in_pos >= in_end) {
            err = REALMRUN_E_TRUNCATED;
            break;
        }
        uint8_t b = data[in_pos++];
        size_t count;
        uint8_t value;
        if ((b & 0xC0) == 0xC0) {
            count = b & 0x3F;
            if (in_pos >= in_end) {
                err = REALMRUN_E_TRUNCATED;
                break;
            }
            value = data[in_pos++];
        } else {
            count = 1;
            value = b;
        }
        if (out_pos + count > total) {
            err = REALMRUN_E_OVERRUN;
            break;
        }
        memset(decoded + out_pos, value, count);
        out_pos += count;
    }

    if (err != REALMRUN_OK) {
        free(decoded);
        return err;
    }

    uint8_t *pixels = malloc((size_t)width * (size_t)height);
    if (!pixels) {
        free(decoded);
        return REALMRUN_E_NOMEM;
    }
    for (uint32_t row = 0; row < height; row++) {
        memcpy(pixels + (size_t)row * width, decoded + (size_t)row * bytes_per_line, width);
    }
    free(decoded);

    out->width = (uint16_t)width;
    out->height = (uint16_t)height;
    out->pixels = pixels;
    memcpy(out->palette, data + palette_offset + 1, 768);
    return REALMRUN_OK;
}

void realmrun_pcx_free(realmrun_pcx *img)
{
    if (!img) return;
    free(img->pixels);
    img->pixels = NULL;
    img->width = img->height = 0;
}
