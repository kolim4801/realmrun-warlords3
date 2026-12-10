/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Clean-room Play-By-Email (PBEM) turn package container (see pbem.h). */
#define _POSIX_C_SOURCE 200809L

#include "pbem.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "rng.h"
#include "sha256.h"

static const uint8_t k_rrpb_magic[4] = { 'R', 'R', 'P', 'B' };

static void pbem_w16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static uint16_t pbem_r16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static void pbem_w32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static uint32_t pbem_r32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void pbem_put_cstr(uint8_t *dst, size_t cap, const char *src)
{
    memset(dst, 0, cap);
    if (!src) return;
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1;
    memcpy(dst, src, n);
}

static void pbem_get_cstr(char *dst, size_t cap, const uint8_t *src, size_t src_cap)
{
    size_t n = 0;
    while (n + 1 < cap && n < src_cap && src[n] != '\0') {
        dst[n] = (char)src[n];
        n++;
    }
    dst[n] = '\0';
}

static void pbem_gen_salt(uint8_t salt[16], const uint8_t *rrsv, size_t len)
{
    realmrun_rng rng;
    uint64_t seed = (uint64_t)time(NULL) ^ ((uint64_t)getpid() << 32) ^
                    (uint64_t)(uintptr_t)salt ^ (uint64_t)len;
    if (rrsv && len >= 4)
        seed ^= pbem_r32(rrsv);
    realmrun_rng_seed(&rng, seed);
    for (int i = 0; i < 2; i++) {
        uint64_t w = realmrun_rng_next_u64(&rng);
        for (int b = 0; b < 8; b++)
            salt[i * 8 + b] = (uint8_t)((w >> (b * 8)) & 0xFFu);
    }
}

static void pbem_hash_password(const uint8_t salt[16], const char *password,
                               uint8_t out[32])
{
    realmrun_sha256_ctx ctx;
    realmrun_sha256 digest;
    realmrun_sha256_init(&ctx);
    realmrun_sha256_update(&ctx, salt, 16);
    if (password)
        realmrun_sha256_update(&ctx, (const uint8_t *)password, strlen(password));
    realmrun_sha256_final(&ctx, &digest);
    memcpy(out, digest.bytes, 32);
}

static int pbem_ct_equal32(const uint8_t a[32], const uint8_t b[32])
{
    uint8_t diff = 0;
    for (int i = 0; i < 32; i++)
        diff |= (uint8_t)(a[i] ^ b[i]);
    return diff == 0;
}

static realmrun_err pbem_parse_hdr(const uint8_t hdr[REALMRUN_PBEM_HEADER_BYTES],
                                   realmrun_pbem_meta *out_meta,
                                   uint8_t *out_flags)
{
    if (memcmp(hdr, k_rrpb_magic, 4) != 0)
        return REALMRUN_E_INVALID;
    uint16_t ver = pbem_r16(hdr + 4);
    if (ver != REALMRUN_PBEM_VERSION)
        return REALMRUN_E_UNSUPPORTED;
    uint8_t flags = hdr[10];
    if ((flags & ~REALMRUN_PBEM_FLAG_PASS) != 0 || hdr[11] != 0)
        return REALMRUN_E_INVALID;
    uint32_t plen = pbem_r32(hdr + 156);
    if (plen == 0 || plen > REALMRUN_SAVEGAME_MAX_BYTES)
        return REALMRUN_E_OVERRUN;

    if (out_meta) {
        memset(out_meta, 0, sizeof(*out_meta));
        out_meta->turn = pbem_r16(hdr + 6);
        out_meta->next_side = hdr[8];
        out_meta->side_count = hdr[9];
        out_meta->has_password = (flags & REALMRUN_PBEM_FLAG_PASS) ? 1 : 0;
        pbem_get_cstr(out_meta->scenario, sizeof(out_meta->scenario), hdr + 12, 64);
        pbem_get_cstr(out_meta->player_name, sizeof(out_meta->player_name), hdr + 76, 32);
        out_meta->payload_len = plen;
    }
    if (out_flags) *out_flags = flags;
    return REALMRUN_OK;
}

realmrun_err realmrun_pbem_write_file(const char *path,
                                      const realmrun_pbem_meta *meta,
                                      const char *password,
                                      const uint8_t *rrsv, size_t len)
{
    if (!path || !meta || !rrsv || len == 0)
        return REALMRUN_E_INVALID;
    if (len > REALMRUN_SAVEGAME_MAX_BYTES)
        return REALMRUN_E_OVERRUN;

    uint8_t hdr[REALMRUN_PBEM_HEADER_BYTES];
    memset(hdr, 0, sizeof(hdr));
    memcpy(hdr, k_rrpb_magic, 4);
    pbem_w16(hdr + 4, (uint16_t)REALMRUN_PBEM_VERSION);
    pbem_w16(hdr + 6, meta->turn);
    hdr[8] = meta->next_side;
    hdr[9] = meta->side_count;
    int use_pass = (password && password[0] != '\0');
    hdr[10] = use_pass ? (uint8_t)REALMRUN_PBEM_FLAG_PASS : 0u;
    hdr[11] = 0u;
    pbem_put_cstr(hdr + 12, 64, meta->scenario);
    pbem_put_cstr(hdr + 76, 32, meta->player_name);
    if (use_pass) {
        pbem_gen_salt(hdr + 108, rrsv, len);
        pbem_hash_password(hdr + 108, password, hdr + 124);
    }
    pbem_w32(hdr + 156, (uint32_t)len);
    realmrun_sha256 digest;
    realmrun_sha256_compute(rrsv, len, &digest);
    memcpy(hdr + 160, digest.bytes, 32);

    FILE *f = fopen(path, "wb");
    if (!f) return REALMRUN_E_IO;
    int failed = (fwrite(hdr, 1, sizeof(hdr), f) != sizeof(hdr) ||
                  fwrite(rrsv, 1, len, f) != len);
    if (fclose(f) != 0) failed = 1;
    return failed ? REALMRUN_E_IO : REALMRUN_OK;
}

realmrun_err realmrun_pbem_peek_file(const char *path, realmrun_pbem_meta *out_meta)
{
    if (!path || !out_meta) return REALMRUN_E_INVALID;
    FILE *f = fopen(path, "rb");
    if (!f) return REALMRUN_E_NOT_FOUND;

    uint8_t hdr[REALMRUN_PBEM_HEADER_BYTES];
    size_t got = fread(hdr, 1, sizeof(hdr), f);
    fclose(f);
    if (got < sizeof(hdr)) return REALMRUN_E_TRUNCATED;
    return pbem_parse_hdr(hdr, out_meta, NULL);
}

realmrun_err realmrun_pbem_read_file(const char *path, const char *password,
                                     realmrun_pbem_meta *out_meta,
                                     uint8_t **out_rrsv, size_t *out_len,
                                     int *out_auth_failed)
{
    if (out_auth_failed) *out_auth_failed = 0;
    if (out_rrsv) *out_rrsv = NULL;
    if (out_len) *out_len = 0;
    if (!path || !out_rrsv || !out_len)
        return REALMRUN_E_INVALID;

    FILE *f = fopen(path, "rb");
    if (!f) return REALMRUN_E_NOT_FOUND;

    uint8_t hdr[REALMRUN_PBEM_HEADER_BYTES];
    if (fread(hdr, 1, sizeof(hdr), f) != sizeof(hdr)) {
        fclose(f);
        return REALMRUN_E_TRUNCATED;
    }

    realmrun_pbem_meta meta;
    uint8_t flags = 0;
    realmrun_err pe = pbem_parse_hdr(hdr, &meta, &flags);
    if (pe != REALMRUN_OK) {
        fclose(f);
        return pe;
    }

    if (flags & REALMRUN_PBEM_FLAG_PASS) {
        uint8_t cand[32];
        pbem_hash_password(hdr + 108, password ? password : "", cand);
        if (!pbem_ct_equal32(cand, hdr + 124)) {
            fclose(f);
            if (out_auth_failed) *out_auth_failed = 1;
            return REALMRUN_E_INVALID;
        }
    }

    uint8_t *buf = malloc((size_t)meta.payload_len);
    if (!buf) {
        fclose(f);
        return REALMRUN_E_NOMEM;
    }
    size_t got = fread(buf, 1, (size_t)meta.payload_len, f);
    int extra = fgetc(f);
    fclose(f);
    if (got != (size_t)meta.payload_len) {
        free(buf);
        return REALMRUN_E_TRUNCATED;
    }
    if (extra != EOF) {
        free(buf);
        return REALMRUN_E_INVALID;
    }

    realmrun_sha256 digest;
    realmrun_sha256_compute(buf, (size_t)meta.payload_len, &digest);
    if (!pbem_ct_equal32(digest.bytes, hdr + 160)) {
        free(buf);
        return REALMRUN_E_INVALID;
    }

    if (out_meta) *out_meta = meta;
    *out_rrsv = buf;
    *out_len = (size_t)meta.payload_len;
    return REALMRUN_OK;
}
