/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "sha256.h"

#include <ctype.h>
#include <string.h>

static const uint32_t K[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

static uint32_t rotr(uint32_t x, int n)
{
    return (x >> n) | (x << (32 - n));
}

static uint32_t read_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void process_block(uint32_t h[8], const uint8_t *block)
{
    uint32_t w[64];
    for (int t = 0; t < 16; t++) w[t] = read_be32(block + 4 * t);
    for (int t = 16; t < 64; t++) {
        uint32_t s0 = rotr(w[t - 15], 7) ^ rotr(w[t - 15], 18) ^ (w[t - 15] >> 3);
        uint32_t s1 = rotr(w[t - 2], 17) ^ rotr(w[t - 2], 19) ^ (w[t - 2] >> 10);
        w[t] = w[t - 16] + s0 + w[t - 7] + s1;
    }

    uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
    uint32_t e = h[4], f = h[5], g = h[6], hh = h[7];

    for (int t = 0; t < 64; t++) {
        uint32_t s1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
        uint32_t ch = (e & f) ^ (~e & g);
        uint32_t temp1 = hh + s1 + ch + K[t] + w[t];
        uint32_t s0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t temp2 = s0 + maj;

        hh = g;
        g = f;
        f = e;
        e = d + temp1;
        d = c;
        c = b;
        b = a;
        a = temp1 + temp2;
    }

    h[0] += a;
    h[1] += b;
    h[2] += c;
    h[3] += d;
    h[4] += e;
    h[5] += f;
    h[6] += g;
    h[7] += hh;
}

void realmrun_sha256_init(realmrun_sha256_ctx *ctx)
{
    static const uint32_t h0[8] = {
        0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
        0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19,
    };
    memcpy(ctx->h, h0, sizeof(h0));
    ctx->buf_len = 0;
    ctx->total_len = 0;
}

void realmrun_sha256_update(realmrun_sha256_ctx *ctx, const void *data, size_t len)
{
    const uint8_t *p = data;
    ctx->total_len += len;

    if (ctx->buf_len > 0) {
        size_t need = 64 - ctx->buf_len;
        size_t take = len < need ? len : need;
        memcpy(ctx->buf + ctx->buf_len, p, take);
        ctx->buf_len += take;
        p += take;
        len -= take;
        if (ctx->buf_len == 64) {
            process_block(ctx->h, ctx->buf);
            ctx->buf_len = 0;
        }
    }

    while (len >= 64) {
        process_block(ctx->h, p);
        p += 64;
        len -= 64;
    }

    if (len > 0) {
        memcpy(ctx->buf, p, len);
        ctx->buf_len = len;
    }
}

void realmrun_sha256_final(realmrun_sha256_ctx *ctx, realmrun_sha256 *out)
{
    /* Worst case is a full 63-byte tail: 63 + 1 (0x80) pads up to the next
     * 64-byte boundary (120), plus the 8-byte length footer, for 128. */
    uint8_t pad[128];
    size_t pad_len = ctx->buf_len;
    memcpy(pad, ctx->buf, pad_len);
    pad[pad_len++] = 0x80;

    size_t rem = (pad_len + 8) % 64;
    size_t zeros = rem ? 64 - rem : 0;
    memset(pad + pad_len, 0, zeros);
    pad_len += zeros;

    uint64_t bitlen = ctx->total_len * 8;
    for (int i = 0; i < 8; i++) pad[pad_len + i] = (uint8_t)(bitlen >> (8 * (7 - i)));
    pad_len += 8;

    for (size_t off = 0; off < pad_len; off += 64) process_block(ctx->h, pad + off);

    for (int i = 0; i < 8; i++) {
        out->bytes[4 * i + 0] = (uint8_t)(ctx->h[i] >> 24);
        out->bytes[4 * i + 1] = (uint8_t)(ctx->h[i] >> 16);
        out->bytes[4 * i + 2] = (uint8_t)(ctx->h[i] >> 8);
        out->bytes[4 * i + 3] = (uint8_t)(ctx->h[i]);
    }
}

void realmrun_sha256_compute(const void *data, size_t len, realmrun_sha256 *out)
{
    realmrun_sha256_ctx ctx;
    realmrun_sha256_init(&ctx);
    realmrun_sha256_update(&ctx, data, len);
    realmrun_sha256_final(&ctx, out);
}

void realmrun_sha256_to_hex(const realmrun_sha256 *digest, char *out)
{
    static const char hexdigits[] = "0123456789abcdef";
    for (int i = 0; i < 32; i++) {
        out[2 * i] = hexdigits[digest->bytes[i] >> 4];
        out[2 * i + 1] = hexdigits[digest->bytes[i] & 0x0F];
    }
    out[64] = '\0';
}

int realmrun_sha256_equal_hex(const realmrun_sha256 *digest, const char *hex64)
{
    char computed[65];
    realmrun_sha256_to_hex(digest, computed);
    if (strlen(hex64) != 64) return 0;
    for (int i = 0; i < 64; i++) {
        if (tolower((unsigned char)hex64[i]) != computed[i]) return 0;
    }
    return 1;
}
