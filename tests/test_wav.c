/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "test_util.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "../src/core/wav.h"

typedef struct {
    uint8_t *data;
    size_t len;
    size_t cap;
} bytebuf;

static void buf_push_bytes(bytebuf *b, const void *src, size_t n)
{
    if (b->len + n > b->cap) {
        size_t new_cap = b->cap ? b->cap * 2 : 256;
        while (new_cap < b->len + n) new_cap *= 2;
        b->data = realloc(b->data, new_cap);
        b->cap = new_cap;
    }
    memcpy(b->data + b->len, src, n);
    b->len += n;
}

static void push_u16le(bytebuf *b, uint16_t v)
{
    uint8_t bytes[2] = {(uint8_t)(v & 0xFF), (uint8_t)(v >> 8)};
    buf_push_bytes(b, bytes, 2);
}

static void push_u32le(bytebuf *b, uint32_t v)
{
    uint8_t bytes[4] = {(uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24)};
    buf_push_bytes(b, bytes, 4);
}

static void push_chunk(bytebuf *b, const char *id, const uint8_t *data, uint32_t len)
{
    buf_push_bytes(b, id, 4);
    push_u32le(b, len);
    buf_push_bytes(b, data, len);
    if (len & 1) {
        uint8_t pad = 0;
        buf_push_bytes(b, &pad, 1);
    }
}

static void push_fmt_chunk(bytebuf *b, uint16_t channels, uint32_t rate, uint16_t bits)
{
    bytebuf fmt = {0};
    push_u16le(&fmt, 1); /* PCM */
    push_u16le(&fmt, channels);
    push_u32le(&fmt, rate);
    uint16_t block_align = (uint16_t)(channels * bits / 8);
    push_u32le(&fmt, rate * block_align);
    push_u16le(&fmt, block_align);
    push_u16le(&fmt, bits);
    push_chunk(b, "fmt ", fmt.data, (uint32_t)fmt.len);
    free(fmt.data);
}

static void begin_riff(bytebuf *b)
{
    buf_push_bytes(b, "RIFF", 4);
    push_u32le(b, 0); /* size placeholder, not validated by the parser */
    buf_push_bytes(b, "WAVE", 4);
}

int main(void)
{
    /* --- canonical: mono 22050 Hz 16-bit, no extra chunks (ARMY sfx shape) --- */
    {
        bytebuf b = {0};
        begin_riff(&b);
        push_fmt_chunk(&b, 1, 22050, 16);
        uint8_t pcm[6] = {1, 2, 3, 4, 5, 6};
        push_chunk(&b, "data", pcm, sizeof(pcm));

        realmrun_wav wav;
        realmrun_err err = realmrun_wav_parse(b.data, b.len, &wav);
        CHECK(err == REALMRUN_OK);
        if (err == REALMRUN_OK) {
            CHECK(wav.format_tag == 1);
            CHECK(wav.channels == 1);
            CHECK(wav.sample_rate == 22050);
            CHECK(wav.bits_per_sample == 16);
            CHECK(wav.data_len == 6);
            CHECK(memcmp(wav.data, pcm, 6) == 0);
        }
        free(b.data);
    }

    /* --- fmt + fact(4) + data, like connect.wav --- */
    {
        bytebuf b = {0};
        begin_riff(&b);
        push_fmt_chunk(&b, 1, 44100, 16);
        uint8_t fact[4] = {0xAA, 0xBB, 0xCC, 0xDD};
        push_chunk(&b, "fact", fact, sizeof(fact));
        uint8_t pcm[4] = {9, 8, 7, 6};
        push_chunk(&b, "data", pcm, sizeof(pcm));

        realmrun_wav wav;
        realmrun_err err = realmrun_wav_parse(b.data, b.len, &wav);
        CHECK(err == REALMRUN_OK);
        if (err == REALMRUN_OK) {
            CHECK(wav.sample_rate == 44100);
            CHECK(wav.data_len == 4);
            CHECK(memcmp(wav.data, pcm, 4) == 0);
        }
        free(b.data);
    }

    /* --- an unknown chunk with an odd size, exercising RIFF pad-byte skip --- */
    {
        bytebuf b = {0};
        begin_riff(&b);
        push_fmt_chunk(&b, 2, 44100, 16);
        uint8_t junk[3] = {1, 2, 3}; /* odd size: a pad byte follows */
        push_chunk(&b, "JUNK", junk, sizeof(junk));
        uint8_t pcm[8] = {1, 2, 3, 4, 5, 6, 7, 8};
        push_chunk(&b, "data", pcm, sizeof(pcm));

        realmrun_wav wav;
        realmrun_err err = realmrun_wav_parse(b.data, b.len, &wav);
        CHECK(err == REALMRUN_OK);
        if (err == REALMRUN_OK) {
            CHECK(wav.channels == 2);
            CHECK(wav.data_len == 8);
            CHECK(memcmp(wav.data, pcm, 8) == 0);
        }
        free(b.data);
    }

    /* --- error: not RIFF --- */
    {
        bytebuf b = {0};
        buf_push_bytes(&b, "JUNK", 4);
        push_u32le(&b, 0);
        buf_push_bytes(&b, "WAVE", 4);
        realmrun_wav wav;
        CHECK(realmrun_wav_parse(b.data, b.len, &wav) == REALMRUN_E_INVALID);
        free(b.data);
    }

    /* --- error: non-PCM format tag --- */
    {
        bytebuf b = {0};
        begin_riff(&b);
        bytebuf fmt = {0};
        push_u16le(&fmt, 3); /* IEEE float, not PCM */
        push_u16le(&fmt, 1);
        push_u32le(&fmt, 44100);
        push_u32le(&fmt, 176400);
        push_u16le(&fmt, 4);
        push_u16le(&fmt, 32);
        push_chunk(&b, "fmt ", fmt.data, (uint32_t)fmt.len);
        free(fmt.data);
        uint8_t pcm[4] = {0};
        push_chunk(&b, "data", pcm, sizeof(pcm));

        realmrun_wav wav;
        CHECK(realmrun_wav_parse(b.data, b.len, &wav) == REALMRUN_E_UNSUPPORTED);
        free(b.data);
    }

    /* --- error: truncated (chunk size claims more than is present) --- */
    {
        bytebuf b = {0};
        begin_riff(&b);
        push_fmt_chunk(&b, 1, 22050, 16);
        buf_push_bytes(&b, "data", 4);
        push_u32le(&b, 100); /* claims 100 bytes of data, none provided */

        realmrun_wav wav;
        CHECK(realmrun_wav_parse(b.data, b.len, &wav) == REALMRUN_E_TRUNCATED);
        free(b.data);
    }

    /* --- error: no fmt chunk at all --- */
    {
        bytebuf b = {0};
        begin_riff(&b);
        uint8_t pcm[4] = {0};
        push_chunk(&b, "data", pcm, sizeof(pcm));
        realmrun_wav wav;
        CHECK(realmrun_wav_parse(b.data, b.len, &wav) == REALMRUN_E_INVALID);
        free(b.data);
    }

    TEST_EXIT();
}
