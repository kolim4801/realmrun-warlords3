/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "test_util.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "../src/core/pcx.h"

typedef struct {
    uint8_t *data;
    size_t len;
    size_t cap;
} bytebuf;

static void buf_push(bytebuf *b, uint8_t byte)
{
    if (b->len == b->cap) {
        b->cap = b->cap ? b->cap * 2 : 256;
        b->data = realloc(b->data, b->cap);
    }
    b->data[b->len++] = byte;
}

static void buf_push_u16le(bytebuf *b, uint16_t v)
{
    buf_push(b, (uint8_t)(v & 0xFF));
    buf_push(b, (uint8_t)(v >> 8));
}

static void buf_push_n(bytebuf *b, uint8_t byte, size_t n)
{
    for (size_t i = 0; i < n; i++) buf_push(b, byte);
}

/* Encodes `count` copies of `value` using the fewest RLE tokens (runs capped
 * at 63, literals only for a single copy of a value < 0xC0). */
static void encode_run(bytebuf *b, uint8_t value, size_t count)
{
    if (count == 1 && value < 0xC0) {
        buf_push(b, value);
        return;
    }
    while (count > 0) {
        size_t chunk = count > 63 ? 63 : count;
        buf_push(b, (uint8_t)(0xC0 | chunk));
        buf_push(b, value);
        count -= chunk;
    }
}

static void push_pcx_header(bytebuf *b, uint16_t width, uint16_t height, uint16_t bytes_per_line,
                             uint8_t palette_info)
{
    buf_push(b, 0x0A);                 /* manufacturer */
    buf_push(b, 5);                    /* version */
    buf_push(b, 1);                    /* encoding = RLE */
    buf_push(b, 8);                    /* bpp */
    buf_push_u16le(b, 0);              /* xmin */
    buf_push_u16le(b, 0);              /* ymin */
    buf_push_u16le(b, (uint16_t)(width - 1));  /* xmax */
    buf_push_u16le(b, (uint16_t)(height - 1)); /* ymax */
    buf_push_u16le(b, 300);            /* hdpi (noise) */
    buf_push_u16le(b, 300);            /* vdpi (noise) */
    buf_push_n(b, 0, 48);              /* 16-colour colormap, unused */
    buf_push(b, 0);                    /* reserved */
    buf_push(b, 1);                    /* nplanes */
    buf_push_u16le(b, bytes_per_line);
    buf_push_u16le(b, palette_info);
    buf_push_u16le(b, 0);               /* hscreen size */
    buf_push_u16le(b, 0);               /* vscreen size */
    buf_push_n(b, 0, 54);               /* filler */
}

static void push_palette_block(bytebuf *b)
{
    buf_push(b, 0x0C);
    for (int i = 0; i < 768; i++) buf_push(b, (uint8_t)i);
}

int main(void)
{
    /* --- valid: odd width (padded bytes_per_line), run > 63, a literal
     * value >= 0xC0 encoded as a 1-count run, palette at EOF. --- */
    {
        const uint16_t width = 5, height = 20, bpl = 6; /* 5 + (5&1) = 6 */
        bytebuf b = {0};
        push_pcx_header(&b, width, height, bpl, 1);
        encode_run(&b, 0x41, 70); /* spans a row boundary, needs 2 run tokens */
        encode_run(&b, 0xC5, 1);  /* literal value >= 0xC0: must use a run token */
        encode_run(&b, 0x05, 1);  /* plain literal */
        encode_run(&b, 0x09, 48); /* fills to bpl*height = 120 */
        push_palette_block(&b);

        realmrun_pcx img;
        realmrun_err err = realmrun_pcx_decode(b.data, b.len, &img);
        CHECK(err == REALMRUN_OK);
        if (err == REALMRUN_OK) {
            CHECK(img.width == width);
            CHECK(img.height == height);
            for (int c = 0; c < 5; c++) CHECK(img.pixels[0 * width + c] == 0x41);
            CHECK(img.pixels[11 * width + 3] == 0x41);
            CHECK(img.pixels[11 * width + 4] == 0xC5); /* decoded offset 70: start of seg2 */
            CHECK(img.pixels[12 * width + 0] == 0x09);
            CHECK(img.pixels[19 * width + 4] == 0x09);
            CHECK(img.palette[0] == 0);
            CHECK(img.palette[767] == 255);
            realmrun_pcx_free(&img);
        }
        free(b.data);
    }

    /* --- valid: even width, no padding, palette_info = 0 --- */
    {
        const uint16_t width = 4, height = 2, bpl = 4;
        bytebuf b = {0};
        push_pcx_header(&b, width, height, bpl, 0);
        encode_run(&b, 1, 4);
        encode_run(&b, 2, 4);
        push_palette_block(&b);

        realmrun_pcx img;
        realmrun_err err = realmrun_pcx_decode(b.data, b.len, &img);
        CHECK(err == REALMRUN_OK);
        if (err == REALMRUN_OK) {
            CHECK(img.pixels[0] == 1 && img.pixels[3] == 1);
            CHECK(img.pixels[4] == 2 && img.pixels[7] == 2);
            realmrun_pcx_free(&img);
        }
        free(b.data);
    }

    /* --- error: bad manufacturer byte --- */
    {
        const uint16_t width = 2, height = 1, bpl = 2;
        bytebuf b = {0};
        push_pcx_header(&b, width, height, bpl, 0);
        b.data[0] = 0x00; /* corrupt manufacturer */
        encode_run(&b, 1, 2);
        push_palette_block(&b);

        realmrun_pcx img;
        realmrun_err err = realmrun_pcx_decode(b.data, b.len, &img);
        CHECK(err == REALMRUN_E_UNSUPPORTED);
        free(b.data);
    }

    /* --- error: bad palette marker byte --- */
    {
        const uint16_t width = 2, height = 1, bpl = 2;
        bytebuf b = {0};
        push_pcx_header(&b, width, height, bpl, 0);
        encode_run(&b, 1, 2);
        push_palette_block(&b);
        b.data[b.len - 769] = 0xFF; /* corrupt the 0x0C marker */

        realmrun_pcx img;
        realmrun_err err = realmrun_pcx_decode(b.data, b.len, &img);
        CHECK(err == REALMRUN_E_INVALID);
        free(b.data);
    }

    /* --- error: truncated pixel data (RLE runs out before bpl*height) --- */
    {
        const uint16_t width = 5, height = 20, bpl = 6;
        bytebuf b = {0};
        push_pcx_header(&b, width, height, bpl, 1);
        encode_run(&b, 0x41, 70);
        encode_run(&b, 0xC5, 1);
        encode_run(&b, 0x05, 1);
        /* deliberately omit the final run (48 bytes): total decodes short */
        push_palette_block(&b);

        realmrun_pcx img;
        realmrun_err err = realmrun_pcx_decode(b.data, b.len, &img);
        CHECK(err == REALMRUN_E_TRUNCATED);
        free(b.data);
    }

    /* --- error: truncated file (shorter than header + palette block) --- */
    {
        bytebuf b = {0};
        push_pcx_header(&b, 2, 1, 2, 0);
        encode_run(&b, 1, 2);
        /* no palette block appended at all */

        realmrun_pcx img;
        realmrun_err err = realmrun_pcx_decode(b.data, b.len, &img);
        CHECK(err == REALMRUN_E_TRUNCATED);
        free(b.data);
    }

    /* --- error: a run would overrun the declared bpl*height bounds --- */
    {
        const uint16_t width = 2, height = 1, bpl = 2; /* total = 2 */
        bytebuf b = {0};
        push_pcx_header(&b, width, height, bpl, 0);
        encode_run(&b, 5, 63); /* far more than the declared total of 2 */
        push_palette_block(&b);

        realmrun_pcx img;
        realmrun_err err = realmrun_pcx_decode(b.data, b.len, &img);
        CHECK(err == REALMRUN_E_OVERRUN);
        free(b.data);
    }

    TEST_EXIT();
}
