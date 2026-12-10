/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "bmp.h"

#include <stdlib.h>
#include <string.h>

#define BMP_FILE_HEADER_SIZE 14
#define BMP_INFO_HEADER_MIN 40 /* BITMAPINFOHEADER */
#define BMP_PALETTE_ENTRIES 256
#define BMP_RGBQUAD_SIZE 4

static uint16_t read_u16le(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

static uint32_t read_u32le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int32_t read_i32le(const uint8_t *p)
{
    return (int32_t)read_u32le(p);
}

realmrun_err realmrun_bmp_decode(const uint8_t *data, size_t len, realmrun_bmp *out)
{
    if (!data || !out) return REALMRUN_E_INVALID;
    memset(out, 0, sizeof(*out));

    if (len < BMP_FILE_HEADER_SIZE + BMP_INFO_HEADER_MIN) return REALMRUN_E_TRUNCATED;

    /* BITMAPFILEHEADER */
    if (data[0] != 'B' || data[1] != 'M') return REALMRUN_E_INVALID;
    uint32_t pix_offset = read_u32le(data + 10);

    /* BITMAPINFOHEADER (DIB header). Only the 40-byte (or larger) variant with
     * an explicit bit depth is in scope; the 12-byte BITMAPCOREHEADER and other
     * older/odd headers are rejected as unsupported. */
    uint32_t info_size = read_u32le(data + 14);
    if (info_size < BMP_INFO_HEADER_MIN) return REALMRUN_E_UNSUPPORTED;
    if (info_size > len - BMP_FILE_HEADER_SIZE) return REALMRUN_E_TRUNCATED;

    int32_t biWidth = read_i32le(data + 18);
    int32_t biHeight = read_i32le(data + 22);
    uint16_t biPlanes = read_u16le(data + 26);
    uint16_t biBitCount = read_u16le(data + 28);
    uint32_t biCompression = read_u32le(data + 30);
    uint32_t biClrUsed = read_u32le(data + 46);

    if (biBitCount != 8) return REALMRUN_E_UNSUPPORTED;
    if (biCompression != 0) return REALMRUN_E_UNSUPPORTED; /* BI_RGB only */
    if (biPlanes != 1) return REALMRUN_E_INVALID;

    if (biWidth <= 0) return REALMRUN_E_INVALID;
    int top_down = biHeight < 0;
    /* abs(biHeight) without tripping on INT32_MIN */
    uint32_t height = top_down ? (uint32_t)(-(int64_t)biHeight) : (uint32_t)biHeight;
    uint32_t width = (uint32_t)biWidth;
    if (height == 0) return REALMRUN_E_INVALID;
    if (width > 0xFFFF || height > 0xFFFF) return REALMRUN_E_INVALID;

    /* Palette: RGBQUAD table immediately after the DIB header. biClrUsed == 0
     * means the full 2^bpp (256) entries; otherwise it is the count present. */
    uint32_t pal_entries = biClrUsed == 0 ? BMP_PALETTE_ENTRIES : biClrUsed;
    if (pal_entries > BMP_PALETTE_ENTRIES) return REALMRUN_E_INVALID;
    size_t pal_offset = BMP_FILE_HEADER_SIZE + info_size;
    if ((size_t)pal_entries * BMP_RGBQUAD_SIZE > len - pal_offset) return REALMRUN_E_TRUNCATED;

    /* Row stride padded up to a 4-byte boundary (8 bpp => 1 byte/pixel). */
    size_t stride = ((size_t)width + 3u) & ~(size_t)3u;

    /* Pixel array starts at bfOffBits; validate it holds stride*height bytes. */
    if (pix_offset > len) return REALMRUN_E_TRUNCATED;
    if (stride > (len - pix_offset) / height) return REALMRUN_E_TRUNCATED;

    uint8_t *pixels = malloc((size_t)width * height);
    if (!pixels) return REALMRUN_E_NOMEM;

    for (uint32_t y = 0; y < height; y++) {
        /* file row 0 is the bottom row when bottom-up; flip to top-down output */
        uint32_t src_row = top_down ? y : (height - 1 - y);
        const uint8_t *src = data + pix_offset + (size_t)src_row * stride;
        memcpy(pixels + (size_t)y * width, src, width);
    }

    out->width = (uint16_t)width;
    out->height = (uint16_t)height;
    out->pixels = pixels;
    /* RGBQUAD is stored B,G,R,0; emit R,G,B to match the PCX palette layout.
     * Entries beyond pal_entries stay zero (memset above). */
    for (uint32_t i = 0; i < pal_entries; i++) {
        const uint8_t *q = data + pal_offset + (size_t)i * BMP_RGBQUAD_SIZE;
        out->palette[3 * i + 0] = q[2]; /* R */
        out->palette[3 * i + 1] = q[1]; /* G */
        out->palette[3 * i + 2] = q[0]; /* B */
    }
    return REALMRUN_OK;
}

void realmrun_bmp_free(realmrun_bmp *img)
{
    if (!img) return;
    free(img->pixels);
    img->pixels = NULL;
    img->width = img->height = 0;
}
