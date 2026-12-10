/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "test_util.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "../src/core/bmp.h"

typedef struct {
    uint8_t *data;
    size_t len;
    size_t cap;
} bytebuf;

static void buf_push(bytebuf *b, uint8_t byte)
{
    if (b->len == b->cap) {
        b->cap = b->cap ? b->cap * 2 : 2048;
        b->data = realloc(b->data, b->cap);
    }
    b->data[b->len++] = byte;
}

static void buf_push_u16le(bytebuf *b, uint16_t v)
{
    buf_push(b, (uint8_t)(v & 0xFF));
    buf_push(b, (uint8_t)(v >> 8));
}

static void buf_push_u32le(bytebuf *b, uint32_t v)
{
    buf_push(b, (uint8_t)(v & 0xFF));
    buf_push(b, (uint8_t)((v >> 8) & 0xFF));
    buf_push(b, (uint8_t)((v >> 16) & 0xFF));
    buf_push(b, (uint8_t)((v >> 24) & 0xFF));
}

/* Deterministic pixel value for file row `fr`, column `x`. */
static uint8_t pix_val(uint32_t fr, uint32_t x)
{
    return (uint8_t)(fr * 17u + x);
}

/* Builds a classic 40-byte-header BMP. `height` negative => top-down.
 * Palette RGBQUAD i = (B=i, G=i^0x20, R=255-i, 0); always 256 entries. */
static void build_bmp(bytebuf *b, int32_t width, int32_t height, uint16_t bpp,
                      uint32_t compression)
{
    uint32_t aw = width < 0 ? (uint32_t)(-width) : (uint32_t)width;
    uint32_t ah = height < 0 ? (uint32_t)(-height) : (uint32_t)height;
    size_t stride = ((size_t)aw + 3u) & ~(size_t)3u;
    uint32_t pix_offset = 14 + 40 + 256 * 4; /* 1078 */
    uint32_t file_size = pix_offset + (uint32_t)(stride * ah);

    /* BITMAPFILEHEADER */
    buf_push(b, 'B');
    buf_push(b, 'M');
    buf_push_u32le(b, file_size);
    buf_push_u32le(b, 0);          /* reserved */
    buf_push_u32le(b, pix_offset); /* bfOffBits */

    /* BITMAPINFOHEADER */
    buf_push_u32le(b, 40);
    buf_push_u32le(b, (uint32_t)width);
    buf_push_u32le(b, (uint32_t)height);
    buf_push_u16le(b, 1);   /* planes */
    buf_push_u16le(b, bpp);
    buf_push_u32le(b, compression);
    buf_push_u32le(b, 0);   /* biSizeImage */
    buf_push_u32le(b, 0);   /* xppm */
    buf_push_u32le(b, 0);   /* yppm */
    buf_push_u32le(b, 0);   /* biClrUsed = 0 => 256 */
    buf_push_u32le(b, 0);   /* biClrImportant */

    for (int i = 0; i < 256; i++) {
        buf_push(b, (uint8_t)i);          /* B */
        buf_push(b, (uint8_t)(i ^ 0x20)); /* G */
        buf_push(b, (uint8_t)(255 - i));  /* R */
        buf_push(b, 0);                   /* reserved */
    }

    for (uint32_t fr = 0; fr < ah; fr++) {
        for (uint32_t x = 0; x < aw; x++) buf_push(b, pix_val(fr, x));
        for (size_t p = aw; p < stride; p++) buf_push(b, 0); /* row padding */
    }
}

/* Expected output pixel at top-down coords (x, y). */
static uint8_t expect_pix(uint32_t ah, int top_down, uint32_t x, uint32_t y)
{
    uint32_t fr = top_down ? y : (ah - 1 - y);
    return pix_val(fr, x);
}

static void check_image(const char *tag, int32_t width, int32_t height)
{
    uint32_t aw = width < 0 ? (uint32_t)(-width) : (uint32_t)width;
    uint32_t ah = height < 0 ? (uint32_t)(-height) : (uint32_t)height;
    int top_down = height < 0;

    bytebuf b = {0};
    build_bmp(&b, width, height, 8, 0);

    realmrun_bmp img;
    realmrun_err e = realmrun_bmp_decode(b.data, b.len, &img);
    CHECK(e == REALMRUN_OK);
    if (e == REALMRUN_OK) {
        CHECK(img.width == aw);
        CHECK(img.height == ah);
        int ok = 1;
        for (uint32_t y = 0; y < ah && ok; y++)
            for (uint32_t x = 0; x < aw; x++)
                if (img.pixels[(size_t)y * aw + x] != expect_pix(ah, top_down, x, y)) {
                    ok = 0;
                    break;
                }
        CHECK(ok); /* every pixel at the right place after row flip + stride skip */
        /* palette reordered RGBQUAD(B,G,R) -> (R,G,B) */
        CHECK(img.palette[3 * 1 + 0] == (uint8_t)(255 - 1));
        CHECK(img.palette[3 * 1 + 1] == (uint8_t)(1 ^ 0x20));
        CHECK(img.palette[3 * 1 + 2] == 1);
        realmrun_bmp_free(&img);
    }
    (void)tag;
    free(b.data);
}

int main(void)
{
    /* bottom-up, odd-ish width needing 2 bytes of row padding (6 -> stride 8) */
    check_image("bottom-up 6x4", 6, 4);
    /* top-down (negative height), width 5 -> stride 8 (3 padding bytes) */
    check_image("top-down 5x3", 5, -3);
    /* width already a multiple of 4: no padding */
    check_image("bottom-up 4x2", 4, 2);
    /* STRAT_S-shaped dims (half of STRAT_L); width multiple of 4, bottom-up */
    check_image("bottom-up 100x125", 100, 125);

    /* ---- error: truncated pixel data ---- */
    {
        bytebuf b = {0};
        build_bmp(&b, 6, 4, 8, 0);
        realmrun_bmp img;
        /* keep header + palette intact, cut a few pixel bytes */
        realmrun_err e = realmrun_bmp_decode(b.data, b.len - 5, &img);
        CHECK(e == REALMRUN_E_TRUNCATED);
        free(b.data);
    }

    /* ---- error: too short for even the headers ---- */
    {
        uint8_t tiny[20] = {'B', 'M'};
        realmrun_bmp img;
        CHECK(realmrun_bmp_decode(tiny, sizeof(tiny), &img) == REALMRUN_E_TRUNCATED);
    }

    /* ---- error: bad magic ---- */
    {
        bytebuf b = {0};
        build_bmp(&b, 4, 2, 8, 0);
        b.data[0] = 'X';
        realmrun_bmp img;
        CHECK(realmrun_bmp_decode(b.data, b.len, &img) == REALMRUN_E_INVALID);
        free(b.data);
    }

    /* ---- error: unsupported bit depth (24bpp) ---- */
    {
        bytebuf b = {0};
        build_bmp(&b, 4, 2, 24, 0);
        realmrun_bmp img;
        CHECK(realmrun_bmp_decode(b.data, b.len, &img) == REALMRUN_E_UNSUPPORTED);
        free(b.data);
    }

    /* ---- error: unsupported compression (BI_RLE8 = 1) ---- */
    {
        bytebuf b = {0};
        build_bmp(&b, 4, 2, 8, 1);
        realmrun_bmp img;
        CHECK(realmrun_bmp_decode(b.data, b.len, &img) == REALMRUN_E_UNSUPPORTED);
        free(b.data);
    }

    /* ---- error: unsupported DIB header too small (BITMAPCOREHEADER = 12) ---- */
    {
        bytebuf b = {0};
        build_bmp(&b, 4, 2, 8, 0);
        b.data[14] = 12; /* biSize -> 12 */
        realmrun_bmp img;
        CHECK(realmrun_bmp_decode(b.data, b.len, &img) == REALMRUN_E_UNSUPPORTED);
        free(b.data);
    }

    /* ---- biClrUsed < 256: only that many palette entries read, rest zeroed ---- */
    {
        bytebuf b = {0};
        build_bmp(&b, 4, 2, 8, 0);
        b.data[46] = 4; /* biClrUsed = 4 */
        realmrun_bmp img;
        realmrun_err e = realmrun_bmp_decode(b.data, b.len, &img);
        CHECK(e == REALMRUN_OK);
        if (e == REALMRUN_OK) {
            CHECK(img.palette[3 * 0 + 2] == 0);   /* entry 0 B channel present */
            CHECK(img.palette[3 * 3 + 2] == 3);   /* entry 3 still read */
            CHECK(img.palette[3 * 4 + 0] == 0);   /* entry 4 and beyond zeroed */
            CHECK(img.palette[3 * 255 + 0] == 0);
            realmrun_bmp_free(&img);
        }
        free(b.data);
    }

    TEST_EXIT();
}
