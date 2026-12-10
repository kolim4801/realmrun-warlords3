/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "test_util.h"

#include <stdint.h>
#include <string.h>

#include "../src/core/ogg.h"

typedef struct {
    uint8_t data[256];
    size_t len;
} bytebuf;

static void push(bytebuf *b, uint8_t byte)
{
    b->data[b->len++] = byte;
}

static void push_n(bytebuf *b, const void *src, size_t n)
{
    memcpy(b->data + b->len, src, n);
    b->len += n;
}

static void push_u32le(bytebuf *b, uint32_t v)
{
    uint8_t bytes[4] = {(uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24)};
    push_n(b, bytes, 4);
}

/* Builds a one-page Ogg stream carrying a single Vorbis identification
 * packet (30 bytes, one segment). Callers can corrupt fields afterwards. */
static void build_ident_page(bytebuf *b, uint8_t channels, uint32_t rate)
{
    memset(b, 0, sizeof(*b));
    push_n(b, "OggS", 4);
    push(b, 0);    /* stream structure version */
    push(b, 0x02); /* header type: beginning of stream */
    for (int i = 0; i < 8; i++) push(b, 0); /* granule position */
    push_u32le(b, 0x1234);                  /* serial number */
    push_u32le(b, 0);                       /* page sequence */
    push_u32le(b, 0);                       /* checksum (not validated) */
    push(b, 1);                             /* page_segments */
    push(b, 30);                            /* segment_table[0]: 30-byte packet */

    push(b, 1);                     /* packet type: identification header */
    push_n(b, "vorbis", 6);
    push_u32le(b, 0);                /* vorbis_version */
    push(b, channels);
    push_u32le(b, rate);
    push_u32le(b, 0); /* bitrate_maximum */
    push_u32le(b, 500000); /* bitrate_nominal */
    push_u32le(b, 0); /* bitrate_minimum */
    push(b, 0x68);    /* blocksize_0/1 nibbles */
    push(b, 0x01);    /* framing bit set */
}

int main(void)
{
    /* --- valid: matches the sampled MUSIC/TrackNN.ogg parameters --- */
    {
        bytebuf b;
        build_ident_page(&b, 2, 44100);

        realmrun_ogg_info info;
        realmrun_err err = realmrun_ogg_probe(b.data, b.len, &info);
        CHECK(err == REALMRUN_OK);
        if (err == REALMRUN_OK) {
            CHECK(info.vorbis_version == 0);
            CHECK(info.channels == 2);
            CHECK(info.sample_rate == 44100);
            CHECK(info.bitrate_nominal == 500000);
            CHECK(info.blocksize_0 == 8);
            CHECK(info.blocksize_1 == 6);
        }
    }

    /* --- error: missing "OggS" capture pattern --- */
    {
        bytebuf b;
        build_ident_page(&b, 2, 44100);
        b.data[0] = 'X';
        realmrun_ogg_info info;
        CHECK(realmrun_ogg_probe(b.data, b.len, &info) == REALMRUN_E_INVALID);
    }

    /* --- error: unsupported stream structure version --- */
    {
        bytebuf b;
        build_ident_page(&b, 2, 44100);
        b.data[4] = 1;
        realmrun_ogg_info info;
        CHECK(realmrun_ogg_probe(b.data, b.len, &info) == REALMRUN_E_UNSUPPORTED);
    }

    /* --- error: not an identification packet (e.g. a comment header, type 3) --- */
    {
        bytebuf b;
        build_ident_page(&b, 2, 44100);
        b.data[27 + 1] = 3; /* first byte of the packet payload */
        realmrun_ogg_info info;
        CHECK(realmrun_ogg_probe(b.data, b.len, &info) == REALMRUN_E_UNSUPPORTED);
    }

    /* --- error: "vorbis" magic mismatch --- */
    {
        bytebuf b;
        build_ident_page(&b, 2, 44100);
        b.data[27 + 2] = 'X';
        realmrun_ogg_info info;
        CHECK(realmrun_ogg_probe(b.data, b.len, &info) == REALMRUN_E_UNSUPPORTED);
    }

    /* --- error: framing bit clear --- */
    {
        bytebuf b;
        build_ident_page(&b, 2, 44100);
        b.data[b.len - 1] = 0;
        realmrun_ogg_info info;
        CHECK(realmrun_ogg_probe(b.data, b.len, &info) == REALMRUN_E_INVALID);
    }

    /* --- error: truncated --- */
    {
        bytebuf b;
        build_ident_page(&b, 2, 44100);
        realmrun_ogg_info info;
        CHECK(realmrun_ogg_probe(b.data, 10, &info) == REALMRUN_E_TRUNCATED);
    }

    /* --- the decoder interface is a hook only: every entry point reports
     * unsupported, never crashes. --- */
    {
        const realmrun_ogg_decoder *dec = realmrun_ogg_get_decoder();
        CHECK(dec != NULL);
        CHECK(dec->open != NULL && dec->read != NULL && dec->close != NULL);
        realmrun_ogg_stream *stream = NULL;
        CHECK(dec->open(NULL, 0, &stream) == REALMRUN_E_UNSUPPORTED);
        CHECK(stream == NULL);
        size_t got = 123;
        CHECK(dec->read(NULL, NULL, 0, &got) == REALMRUN_E_UNSUPPORTED);
        CHECK(got == 0);
        dec->close(NULL);
    }

    TEST_EXIT();
}
