/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_SHA256_H
#define REALMRUN_SHA256_H

#include <stddef.h>
#include <stdint.h>

/* SHA-256 per FIPS 180-4. Our own implementation; no third-party code. */
typedef struct {
    uint8_t bytes[32];
} realmrun_sha256;

/* Incremental state. Opaque to callers: inspect only via
 * realmrun_sha256_final(), never by reading the fields directly. */
typedef struct {
    uint32_t h[8];
    uint8_t buf[64];
    size_t buf_len;
    uint64_t total_len;
} realmrun_sha256_ctx;

void realmrun_sha256_init(realmrun_sha256_ctx *ctx);
void realmrun_sha256_update(realmrun_sha256_ctx *ctx, const void *data, size_t len);
void realmrun_sha256_final(realmrun_sha256_ctx *ctx, realmrun_sha256 *out);

/* One-shot convenience wrapper around init/update/final. */
void realmrun_sha256_compute(const void *data, size_t len, realmrun_sha256 *out);

/* Writes 64 lowercase hex digits + a NUL terminator (out must hold >= 65 bytes). */
void realmrun_sha256_to_hex(const realmrun_sha256 *digest, char *out);

/* Case-insensitive compare against a 64-char hex string. Returns 1 if equal, 0 otherwise
 * (including if hex64 isn't exactly 64 valid hex digits). */
int realmrun_sha256_equal_hex(const realmrun_sha256 *digest, const char *hex64);

#endif
