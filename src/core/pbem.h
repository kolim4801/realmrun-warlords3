/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_PBEM_H
#define REALMRUN_PBEM_H

#include <stddef.h>
#include <stdint.h>

#include "error.h"
#include "savegame.h"

/* Clean-room Play-By-Email (PBEM) turn package container ".rrpbem" (Phase 4).
 *
 * Fixed 192-byte header (little-endian) + payload:
 *   +0    char[4]   magic "RRPB"
 *   +4    u16 LE    version (= 1)
 *   +6    u16 LE    turn number
 *   +8    u8        next_side (1..8)
 *   +9    u8        side_count (2..8)
 *   +10   u8        flags (bit 0: has_password)
 *   +11   u8        reserved (0)
 *   +12   char[64]  scenario tag / basename (NUL-terminated)
 *   +76   char[32]  next player display name (NUL-terminated)
 *   +108  u8[16]    random password salt
 *   +124  u8[32]    SHA-256(salt || password) when flags&1 else zero
 *   +156  u32 LE    payload length (RRSV blob, <= REALMRUN_SAVEGAME_MAX_BYTES)
 *   +160  u8[32]    SHA-256(payload[0..payload_len))
 *   +192  u8[...]   RRSV savegame payload */

#define REALMRUN_PBEM_VERSION      1u
#define REALMRUN_PBEM_HEADER_BYTES 192u
#define REALMRUN_PBEM_FLAG_PASS    0x01u

typedef struct {
    uint16_t turn;
    uint8_t  next_side;
    uint8_t  side_count;
    int      has_password;
    char     scenario[64];
    char     player_name[32];
    uint32_t payload_len;
} realmrun_pbem_meta;

/* Write a .rrpbem file to `path` wrapping `rrsv[0..len)`. If `password` is
 * non-NULL and non-empty, sets HAS_PASSWORD with a salted SHA-256 verifier. */
realmrun_err realmrun_pbem_write_file(const char *path,
                                      const realmrun_pbem_meta *meta,
                                      const char *password,
                                      const uint8_t *rrsv, size_t len);

/* Read and validate the 192-byte header only (for Load Game UI listing). */
realmrun_err realmrun_pbem_peek_file(const char *path, realmrun_pbem_meta *out_meta);

/* Read, verify optional password + payload SHA-256 digest, and return an
 * owned RRSV buffer (*out_rrsv; caller frees with free()). If wrong password,
 * sets *out_auth_failed = 1 (if non-NULL) and returns REALMRUN_E_INVALID. */
realmrun_err realmrun_pbem_read_file(const char *path, const char *password,
                                     realmrun_pbem_meta *out_meta,
                                     uint8_t **out_rrsv, size_t *out_len,
                                     int *out_auth_failed);

#endif
