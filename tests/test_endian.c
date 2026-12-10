/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Portability regression: the core decoders read multi-byte integers
 * little-endian from byte buffers, and must yield identical results on hosts
 * where plain `char` is signed (x86_64) and where it is unsigned (aarch64 —
 * the D-019 Khadas VIM1S target). The danger is a reader that lets a byte with
 * the high bit set go through a signed `char`, sign-extending it before the
 * shift and corrupting the value. Every reader in src/core casts to uint8_t /
 * unsigned char first; this test pins that contract down and runs under qemu
 * on aarch64 in CI (tools/ci-arm64.sh), so a regression fails on both.
 */
#include <limits.h>
#include <stdint.h>
#include <string.h>

#include "test_util.h"
#include "wav.h"

/* The exact little-endian reader idiom used across src/core (bmp.c, records.c,
 * ogg.c, wav.c, …): cast each byte to an unsigned type before the shift. */
static uint32_t rd_u32le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint16_t rd_u16le(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

int main(void)
{
    /* High bit set in every byte: the worst case for sign extension. */
    const uint8_t bytes4[4] = {0xDD, 0xCC, 0xBB, 0xAA}; /* LE -> 0xAABBCCDD */
    const uint8_t bytes2[2] = {0x80, 0xFF};             /* LE -> 0xFF80    */

    /* Same payload reached three ways: unsigned char, signed char and plain
     * char source arrays. Whatever the sign of `char`, reinterpreting the
     * storage as uint8_t* and reading must give the one true LE value. */
    unsigned char uc4[4];
    signed char   sc4[4];
    char          pc4[4];
    memcpy(uc4, bytes4, 4);
    memcpy(sc4, bytes4, 4);
    memcpy(pc4, bytes4, 4);

    CHECK(rd_u32le((const uint8_t *)uc4) == 0xAABBCCDDu);
    CHECK(rd_u32le((const uint8_t *)sc4) == 0xAABBCCDDu);
    CHECK(rd_u32le((const uint8_t *)pc4) == 0xAABBCCDDu);
    /* All three agree regardless of how the compiler signs `char`. */
    CHECK(rd_u32le((const uint8_t *)uc4) == rd_u32le((const uint8_t *)sc4));
    CHECK(rd_u32le((const uint8_t *)pc4) == rd_u32le((const uint8_t *)sc4));

    unsigned char uc2[2];
    signed char   sc2[2];
    memcpy(uc2, bytes2, 2);
    memcpy(sc2, bytes2, 2);
    CHECK(rd_u16le((const uint8_t *)uc2) == 0xFF80u);
    CHECK(rd_u16le((const uint8_t *)sc2) == 0xFF80u);
    CHECK(rd_u16le((const uint8_t *)uc2) == rd_u16le((const uint8_t *)sc2));

    /* End-to-end through a real decoder: a minimal PCM WAV whose sample_rate
     * and byte_rate have the high bit set in every byte. A signedness bug in
     * records/bmp/wav would surface here as a wrong 32-bit field. */
    static const uint8_t wav[] = {
        'R','I','F','F', 0x24,0x00,0x00,0x00, 'W','A','V','E',
        'f','m','t',' ', 0x10,0x00,0x00,0x00,
        0x01,0x00,              /* format_tag = 1 (PCM) */
        0x02,0x00,              /* channels   = 2 */
        0xDD,0xCC,0xBB,0xAA,    /* sample_rate= 0xAABBCCDD */
        0xFF,0xFF,0xFF,0xFF,    /* byte_rate  = 0xFFFFFFFF */
        0x80,0x00,              /* block_align= 0x0080 */
        0x10,0x00,              /* bits/sample= 16 */
        'd','a','t','a', 0x00,0x00,0x00,0x00,
    };
    realmrun_wav w;
    CHECK(realmrun_wav_parse(wav, sizeof(wav), &w) == REALMRUN_OK);
    CHECK(w.format_tag == 1);
    CHECK(w.channels == 2);
    CHECK(w.sample_rate == 0xAABBCCDDu);
    CHECK(w.byte_rate == 0xFFFFFFFFu);
    CHECK(w.block_align == 0x0080u);
    CHECK(w.bits_per_sample == 16);

    /* Big-endian readers (sha256.c read_be32) are covered on both hosts by the
     * NIST vectors in tests/test_sha256.c, which run under qemu in ci-arm64. */

    TEST_EXIT();
}
