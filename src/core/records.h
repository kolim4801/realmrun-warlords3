/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_RECORDS_H
#define REALMRUN_RECORDS_H

#include <stddef.h>
#include <stdint.h>
#include "codepatch.h"
#include "error.h"

/* Fixed-size "one record per file" templates (docs/FORMATS.md §"M1 record spec
 * (S-M1-02)"). Each file holds exactly one C-struct dump, little-endian, with
 * fixed-offset / fixed-width NUL-terminated ASCII string slots.
 *
 * Reader contract, uniform across all six types:
 *  - the whole file is validated to the expected size first (ITM accepts a
 *    216..218 B range, see below); wrong-but-short -> REALMRUN_E_TRUNCATED,
 *    too-long -> REALMRUN_E_INVALID; fixed offsets are only read after that, so
 *    no field read can ever go out of bounds;
 *  - a string slot is truncated at the first 0x00 inside the slot and the
 *    reader never trusts the rest of the slot (several types carry
 *    uninitialised host memory after the terminator) - the exposed C string is
 *    always NUL-terminated regardless of slot content;
 *  - the raw record bytes are retained verbatim (`raw` / `raw_len`), so
 *    unknown, reserved and post-NUL bytes survive for any future re-serialise;
 *    for the read-only M1 viewer they are simply ignored.
 *
 * basename fields reference other files by DOS 8.3 stem and must be resolved
 * case-insensitively through the VFS (the stored stem is often lower-case while
 * the file on disk is upper/mixed case). These structs embed no heap pointers,
 * so there is nothing to free. */

/* --- FLG (flag) - 9 B ------------------------------------------------------ */
#define REALMRUN_FLG_SIZE 9
typedef struct {
    char basename[REALMRUN_FLG_SIZE + 1]; /* PCX stem, FLAGS/<name>.PCX */
    uint8_t raw[REALMRUN_FLG_SIZE];
    size_t raw_len;
} realmrun_flg;

realmrun_err realmrun_flg_read(const uint8_t *data, size_t len, realmrun_flg *out);
const uint8_t *realmrun_flg_raw(const realmrun_flg *rec, size_t *len);

/* --- CIT (city graphic set) - 80 B ----------------------------------------- */
#define REALMRUN_CIT_SIZE 80
#define REALMRUN_CIT_LEVELS 4
#define REALMRUN_CIT_SLOT 20
typedef struct {
    char levels[REALMRUN_CIT_LEVELS][REALMRUN_CIT_SLOT + 1]; /* 4 tier labels */
    uint8_t raw[REALMRUN_CIT_SIZE];
    size_t raw_len;
} realmrun_cit;

realmrun_err realmrun_cit_read(const uint8_t *data, size_t len, realmrun_cit *out);
const uint8_t *realmrun_cit_raw(const realmrun_cit *rec, size_t *len);

/* --- ARM (unit type) - 252 B ----------------------------------------------- */
#define REALMRUN_ARM_SIZE 252
#define REALMRUN_ARM_NAME 16
#define REALMRUN_ARM_DESC 128
#define REALMRUN_ARM_ID 9
#define REALMRUN_ARM_STATS 7
#define REALMRUN_ARM_TYPE_SLOT 18     /* @0xa0, gap to 0xb2 */
#define REALMRUN_ARM_ABILITY_SLOT 36  /* @0xb2, gap to 0xd6 */
#define REALMRUN_ARM_PLACE_SLOT 9     /* @0xd6, gap to 0xdf */
#define REALMRUN_ARM_OFF_STATS 0x99   /* 7 per-unit stat bytes (@0x99..0x9f) */
#define REALMRUN_ARM_STAT_STRENGTH 1  /* @0x9a: u8 strength (1..9, S-M5-W3CP-b) */
#define REALMRUN_ARM_STAT_MOVE     2  /* @0x9b: u8 move_points (10..20) */
#define REALMRUN_ARM_STAT_HITS     3  /* @0x9c: u8 hits (1..4 vanilla, 1..7 under F-11) */
#define REALMRUN_ARM_STAT_BUILD    4  /* @0x9d: u8 build_turns (+1 on load under F-20) */
#define REALMRUN_ARM_STAT_UPKEEP   5  /* @0x9e: u8 upkeep candidate (1..16, S-M1-02b; label (?)) */
#define REALMRUN_ARM_OFF_COST  0xe2   /* @0xe2: u16 gold cost */
typedef struct {
    char name[REALMRUN_ARM_NAME + 1];                 /* @0x00 display name */
    char description[REALMRUN_ARM_DESC + 1];          /* @0x10 */
    char id[REALMRUN_ARM_ID + 1];                     /* @0x90 stem, ARMY/<id>* */
    uint8_t stats[REALMRUN_ARM_STATS];                /* @0x99 per-unit stat bytes */
    char type_name[REALMRUN_ARM_TYPE_SLOT + 1];       /* @0xa0 type/race enum word */
    char ability_name[REALMRUN_ARM_ABILITY_SLOT + 1]; /* @0xb2 ability/special block */
    char placement_name[REALMRUN_ARM_PLACE_SLOT + 1]; /* @0xd6 placement/terrain */
    uint8_t raw[REALMRUN_ARM_SIZE];
    size_t raw_len;
    uint8_t f20_applied; /* 1 if realmrun_arm_read_cfg already applied F-20 +1 to stats[4] */
} realmrun_arm;

realmrun_err realmrun_arm_read(const uint8_t *data, size_t len, realmrun_arm *out);
/* W3CP-aware ARM reader ("Warlords III Code Patch by trixy", S-M5-W3CP-b Q7):
 * as realmrun_arm_read, then applies `realmrun_codepatch_arm_build_turns` to
 * `stats[4]` (`@0x9d` `u8 build_turns`, `+1` when F-20 `production-time` is on,
 * setting `out->f20_applied = 1` so downstream adapters such as
 * `realmrun_unit_spec_from_arm` do not apply the `+1` a second time) and, when
 * F-11 (`hp`) is active, clamps `stats[3]` (`@0x9c` `u8 hits`) via
 * `realmrun_codepatch_clamp_hits` / `realmrun_codepatch_max_hits`. NULL `cfg`
 * or disabled fixes are byte-identical to `realmrun_arm_read`. */
realmrun_err realmrun_arm_read_cfg(const uint8_t *data, size_t len,
                                   const realmrun_codepatch *cfg,
                                   realmrun_arm *out);
const uint8_t *realmrun_arm_raw(const realmrun_arm *rec, size_t *len);

/* --- ITM (item) - 216 B (218 B variant) ------------------------------------ */
#define REALMRUN_ITM_SIZE_MIN 216
#define REALMRUN_ITM_SIZE_MAX 218 /* 0-2 unknown trailing bytes tolerated */
#define REALMRUN_ITM_NAME 32
#define REALMRUN_ITM_DESC 128
#define REALMRUN_ITM_ID 16
typedef struct {
    char name[REALMRUN_ITM_NAME + 1];        /* @0x00 display name */
    char description[REALMRUN_ITM_DESC + 1]; /* @0x20 */
    char id[REALMRUN_ITM_ID + 1];            /* @0xa0 stem, ITEMS/<id>* */
    uint16_t value;                          /* @0xb4 value/price (?) */
    uint8_t raw[REALMRUN_ITM_SIZE_MAX];
    size_t raw_len;                          /* 216, 217 or 218 */
} realmrun_itm;

realmrun_err realmrun_itm_read(const uint8_t *data, size_t len, realmrun_itm *out);
const uint8_t *realmrun_itm_raw(const realmrun_itm *rec, size_t *len);

/* --- PGS (side / player graphic set) - 228 B ------------------------------- */
#define REALMRUN_PGS_SIZE 228
#define REALMRUN_PGS_HEADER_U16 7
#define REALMRUN_PGS_NAME 32
#define REALMRUN_PGS_BASENAMES 20
#define REALMRUN_PGS_BASENAME_SLOT 9
typedef struct {
    uint16_t header[REALMRUN_PGS_HEADER_U16];  /* @0x00..0x0d, meanings (?) */
    char side_name[REALMRUN_PGS_NAME + 1];     /* @0x0e */
    char basenames[REALMRUN_PGS_BASENAMES][REALMRUN_PGS_BASENAME_SLOT + 1]; /* @0x2e */
    uint8_t raw[REALMRUN_PGS_SIZE];
    size_t raw_len;
} realmrun_pgs;

realmrun_err realmrun_pgs_read(const uint8_t *data, size_t len, realmrun_pgs *out);
const uint8_t *realmrun_pgs_raw(const realmrun_pgs *rec, size_t *len);

/* --- HER (hero class) - 1380 B --------------------------------------------- */
#define REALMRUN_HER_SIZE 1380
#define REALMRUN_HER_NAME 32
#define REALMRUN_HER_DESC 128
#define REALMRUN_HER_ID 9
#define REALMRUN_HER_OFF_BASE_STR   0xdc /* 220: u8 base_str */
#define REALMRUN_HER_OFF_BASE_MOVE  0xdd /* 221: u8 base_move */
#define REALMRUN_HER_OFF_BASE_HITS 0xde /* 222: u8 base_hits (1..3 vanilla; 3/5/7 under F-11) */
#define REALMRUN_HER_OFF_BASE_SIGHT 0xdf /* 223: u8 base_sight */
#define REALMRUN_HER_OFF_TERRAIN    0xe0 /* 224: NUL-terminated ASCII, up to 16 bytes */
typedef struct {
    char class_name[REALMRUN_HER_NAME + 1];  /* @0x00 */
    char class_name2[REALMRUN_HER_NAME + 1]; /* @0x20 second copy (?) */
    char description[REALMRUN_HER_DESC + 1]; /* @0x40 */
    char id[REALMRUN_HER_ID + 1];            /* @0xc0 portrait/sound stem */
    char id_male[REALMRUN_HER_ID + 1];       /* @0xc9 male variant key */
    char id_female[REALMRUN_HER_ID + 1];     /* @0xd2 female variant key */
    /* name table @0x10f and per-level numeric tables @0x3af are gameplay data
     * of largely-unknown layout; retained only via `raw`. */
    uint8_t raw[REALMRUN_HER_SIZE];
    size_t raw_len;
    uint8_t f11_applied; /* 1 if realmrun_her_read_cfg already applied F-11 hero_base_hits */
} realmrun_her;

realmrun_err realmrun_her_read(const uint8_t *data, size_t len, realmrun_her *out);
/* W3CP-aware HER reader ("Warlords III Code Patch by trixy", S-M5-W3CP-b):
 * as realmrun_her_read, then transforms `raw[0xde]` (`u8 base_hits`) via
 * `realmrun_codepatch_hero_base_hits` (`min(2 * base + 1, 7)` when F-11 `hp` is
 * active) and clamps to `realmrun_codepatch_max_hits`, setting
 * `out->f11_applied = 1` when F-11 was applied so downstream consumers
 * (`realmrun_her_base_hits`, `realmrun_combat_unit_from_her`) do not transform
 * `raw[0xde]` a second time. NULL `cfg` or F-11 off is byte-identical to
 * `realmrun_her_read`. */
realmrun_err realmrun_her_read_cfg(const uint8_t *data, size_t len,
                                   const realmrun_codepatch *cfg,
                                   realmrun_her *out);
/* Effective starting hits for a decoded `.HER` record under `cfg` (reads
 * `raw[0xde]`, applies `realmrun_codepatch_hero_base_hits(cfg, base)` unless
 * `rec->f11_applied` is already set, and clamps to
 * `realmrun_codepatch_max_hits(cfg)` when `base > 0`; returns 0 on NULL or
 * truncated `rec`). */
int realmrun_her_base_hits(const realmrun_her *rec,
                           const realmrun_codepatch *cfg);
int realmrun_her_base_str(const realmrun_her *rec);
int realmrun_her_base_move(const realmrun_her *rec);
int realmrun_her_base_sight(const realmrun_her *rec);
const char *realmrun_her_terrain(const realmrun_her *rec, char *out, size_t out_cap);
const uint8_t *realmrun_her_raw(const realmrun_her *rec, size_t *len);

#endif
