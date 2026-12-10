/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "records.h"

#include <string.h>

#include "codepatch_misc.h"
#include "codepatch_units.h"

static uint16_t read_u16le(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

/* Copies a fixed-width string slot into a NUL-terminated C string, stopping at
 * the first 0x00 inside the slot. `dst_size` is always slot_width + 1, so the
 * copy never truncates a terminated name; if the slot holds no NUL at all the
 * name is cut at the slot boundary. The bytes after the terminator (possibly
 * uninitialised host memory) are never read into `dst`. */
static void read_str(char *dst, size_t dst_size, const uint8_t *src, size_t slot)
{
    size_t n = 0;
    while (n < slot && src[n] != 0) n++;
    size_t copy = n < dst_size - 1 ? n : dst_size - 1;
    memcpy(dst, src, copy);
    dst[copy] = '\0';
}

/* Exact-size types: short -> TRUNCATED, long -> INVALID (wrong record size). */
static realmrun_err check_exact(size_t len, size_t expected)
{
    if (len < expected) return REALMRUN_E_TRUNCATED;
    if (len > expected) return REALMRUN_E_INVALID;
    return REALMRUN_OK;
}

realmrun_err realmrun_flg_read(const uint8_t *data, size_t len, realmrun_flg *out)
{
    if (!data || !out) return REALMRUN_E_INVALID;
    memset(out, 0, sizeof(*out));
    realmrun_err e = check_exact(len, REALMRUN_FLG_SIZE);
    if (e != REALMRUN_OK) return e;

    memcpy(out->raw, data, REALMRUN_FLG_SIZE);
    out->raw_len = REALMRUN_FLG_SIZE;
    read_str(out->basename, sizeof(out->basename), data, REALMRUN_FLG_SIZE);
    return REALMRUN_OK;
}

realmrun_err realmrun_cit_read(const uint8_t *data, size_t len, realmrun_cit *out)
{
    if (!data || !out) return REALMRUN_E_INVALID;
    memset(out, 0, sizeof(*out));
    realmrun_err e = check_exact(len, REALMRUN_CIT_SIZE);
    if (e != REALMRUN_OK) return e;

    memcpy(out->raw, data, REALMRUN_CIT_SIZE);
    out->raw_len = REALMRUN_CIT_SIZE;
    for (int i = 0; i < REALMRUN_CIT_LEVELS; i++)
        read_str(out->levels[i], sizeof(out->levels[i]),
                 data + (size_t)i * REALMRUN_CIT_SLOT, REALMRUN_CIT_SLOT);
    return REALMRUN_OK;
}

realmrun_err realmrun_arm_read(const uint8_t *data, size_t len, realmrun_arm *out)
{
    if (!data || !out) return REALMRUN_E_INVALID;
    memset(out, 0, sizeof(*out));
    realmrun_err e = check_exact(len, REALMRUN_ARM_SIZE);
    if (e != REALMRUN_OK) return e;

    memcpy(out->raw, data, REALMRUN_ARM_SIZE);
    out->raw_len = REALMRUN_ARM_SIZE;
    read_str(out->name, sizeof(out->name), data + 0x00, REALMRUN_ARM_NAME);
    read_str(out->description, sizeof(out->description), data + 0x10, REALMRUN_ARM_DESC);
    read_str(out->id, sizeof(out->id), data + 0x90, REALMRUN_ARM_ID);
    for (int i = 0; i < REALMRUN_ARM_STATS; i++) out->stats[i] = data[0x99 + i];
    read_str(out->type_name, sizeof(out->type_name), data + 0xa0, REALMRUN_ARM_TYPE_SLOT);
    read_str(out->ability_name, sizeof(out->ability_name), data + 0xb2, REALMRUN_ARM_ABILITY_SLOT);
    read_str(out->placement_name, sizeof(out->placement_name), data + 0xd6, REALMRUN_ARM_PLACE_SLOT);
    return REALMRUN_OK;
}

realmrun_err realmrun_arm_read_cfg(const uint8_t *data, size_t len,
                                   const realmrun_codepatch *cfg,
                                   realmrun_arm *out)
{
    realmrun_err e = realmrun_arm_read(data, len, out);
    if (e != REALMRUN_OK || !cfg) return e;

    if (realmrun_codepatch_enabled(cfg, REALMRUN_CODEPATCH_F20) &&
        out->stats[REALMRUN_ARM_STAT_BUILD] > 0) {
        int bt = realmrun_codepatch_arm_build_turns(
            cfg, (int)out->stats[REALMRUN_ARM_STAT_BUILD]);
        if (bt < 0) bt = 0;
        if (bt > 255) bt = 255;
        out->stats[REALMRUN_ARM_STAT_BUILD] = (uint8_t)bt;
        out->raw[REALMRUN_ARM_OFF_STATS + REALMRUN_ARM_STAT_BUILD] = (uint8_t)bt;
        out->f20_applied = 1;
    }

    if (realmrun_codepatch_enabled(cfg, REALMRUN_CODEPATCH_F11) &&
        out->stats[REALMRUN_ARM_STAT_HITS] > 0) {
        int max_hp = realmrun_codepatch_max_hits(cfg);
        int hp = realmrun_codepatch_clamp_hits(
            cfg, (int)out->stats[REALMRUN_ARM_STAT_HITS]);
        if (hp > max_hp) hp = max_hp;
        out->stats[REALMRUN_ARM_STAT_HITS] = (uint8_t)hp;
        out->raw[REALMRUN_ARM_OFF_STATS + REALMRUN_ARM_STAT_HITS] = (uint8_t)hp;
    }
    return REALMRUN_OK;
}

realmrun_err realmrun_itm_read(const uint8_t *data, size_t len, realmrun_itm *out)
{
    if (!data || !out) return REALMRUN_E_INVALID;
    memset(out, 0, sizeof(*out));
    /* ITM is 216 or 218 B in the sample; tolerate 0-2 unknown trailing bytes,
     * reject anything outside that window. The fixed structure through 0xb5 is
     * identical for every accepted size. */
    if (len < REALMRUN_ITM_SIZE_MIN) return REALMRUN_E_TRUNCATED;
    if (len > REALMRUN_ITM_SIZE_MAX) return REALMRUN_E_INVALID;

    memcpy(out->raw, data, len);
    out->raw_len = len;
    read_str(out->name, sizeof(out->name), data + 0x00, REALMRUN_ITM_NAME);
    read_str(out->description, sizeof(out->description), data + 0x20, REALMRUN_ITM_DESC);
    read_str(out->id, sizeof(out->id), data + 0xa0, REALMRUN_ITM_ID);
    out->value = read_u16le(data + 0xb4);
    return REALMRUN_OK;
}

realmrun_err realmrun_pgs_read(const uint8_t *data, size_t len, realmrun_pgs *out)
{
    if (!data || !out) return REALMRUN_E_INVALID;
    memset(out, 0, sizeof(*out));
    realmrun_err e = check_exact(len, REALMRUN_PGS_SIZE);
    if (e != REALMRUN_OK) return e;

    memcpy(out->raw, data, REALMRUN_PGS_SIZE);
    out->raw_len = REALMRUN_PGS_SIZE;
    for (int i = 0; i < REALMRUN_PGS_HEADER_U16; i++)
        out->header[i] = read_u16le(data + (size_t)i * 2);
    read_str(out->side_name, sizeof(out->side_name), data + 0x0e, REALMRUN_PGS_NAME);
    for (int i = 0; i < REALMRUN_PGS_BASENAMES; i++)
        read_str(out->basenames[i], sizeof(out->basenames[i]),
                 data + 0x2e + (size_t)i * REALMRUN_PGS_BASENAME_SLOT, REALMRUN_PGS_BASENAME_SLOT);
    return REALMRUN_OK;
}

realmrun_err realmrun_her_read(const uint8_t *data, size_t len, realmrun_her *out)
{
    if (!data || !out) return REALMRUN_E_INVALID;
    memset(out, 0, sizeof(*out));
    realmrun_err e = check_exact(len, REALMRUN_HER_SIZE);
    if (e != REALMRUN_OK) return e;

    memcpy(out->raw, data, REALMRUN_HER_SIZE);
    out->raw_len = REALMRUN_HER_SIZE;
    read_str(out->class_name, sizeof(out->class_name), data + 0x00, REALMRUN_HER_NAME);
    read_str(out->class_name2, sizeof(out->class_name2), data + 0x20, REALMRUN_HER_NAME);
    read_str(out->description, sizeof(out->description), data + 0x40, REALMRUN_HER_DESC);
    read_str(out->id, sizeof(out->id), data + 0xc0, REALMRUN_HER_ID);
    read_str(out->id_male, sizeof(out->id_male), data + 0xc9, REALMRUN_HER_ID);
    read_str(out->id_female, sizeof(out->id_female), data + 0xd2, REALMRUN_HER_ID);
    return REALMRUN_OK;
}

int realmrun_her_base_hits(const realmrun_her *rec,
                           const realmrun_codepatch *cfg)
{
    if (!rec || rec->raw_len < REALMRUN_HER_SIZE) return 0;
    int raw_hp = (int)rec->raw[REALMRUN_HER_OFF_BASE_HITS];
    if (raw_hp <= 0) return 0;
    int hp = rec->f11_applied ? raw_hp
                              : realmrun_codepatch_hero_base_hits(cfg, raw_hp);
    int max_hp = realmrun_codepatch_max_hits(cfg);
    if (hp > max_hp) hp = max_hp;
    return hp;
}

int realmrun_her_base_str(const realmrun_her *rec)
{
    return rec ? (int)rec->raw[REALMRUN_HER_OFF_BASE_STR] : 0;
}

int realmrun_her_base_move(const realmrun_her *rec)
{
    return rec ? (int)rec->raw[REALMRUN_HER_OFF_BASE_MOVE] : 0;
}

int realmrun_her_base_sight(const realmrun_her *rec)
{
    return rec ? (int)rec->raw[REALMRUN_HER_OFF_BASE_SIGHT] : 0;
}

const char *realmrun_her_terrain(const realmrun_her *rec, char *out, size_t out_cap)
{
    if (!out || out_cap == 0) return "";
    if (!rec) {
        out[0] = '\0';
        return "";
    }
    read_str(out, out_cap, rec->raw + REALMRUN_HER_OFF_TERRAIN, 16);
    return out;
}

realmrun_err realmrun_her_read_cfg(const uint8_t *data, size_t len,
                                   const realmrun_codepatch *cfg,
                                   realmrun_her *out)
{
    realmrun_err e = realmrun_her_read(data, len, out);
    if (e != REALMRUN_OK || !cfg) return e;

    int hp = realmrun_her_base_hits(out, cfg);
    if (hp > 0) {
        if (hp > 255) hp = 255;
        out->raw[REALMRUN_HER_OFF_BASE_HITS] = (uint8_t)hp;
        if (realmrun_codepatch_enabled(cfg, REALMRUN_CODEPATCH_F11))
            out->f11_applied = 1;
    }
    return REALMRUN_OK;
}

const uint8_t *realmrun_flg_raw(const realmrun_flg *rec, size_t *len)
{
    if (!rec) return NULL;
    if (len) *len = rec->raw_len;
    return rec->raw;
}

const uint8_t *realmrun_cit_raw(const realmrun_cit *rec, size_t *len)
{
    if (!rec) return NULL;
    if (len) *len = rec->raw_len;
    return rec->raw;
}

const uint8_t *realmrun_arm_raw(const realmrun_arm *rec, size_t *len)
{
    if (!rec) return NULL;
    if (len) *len = rec->raw_len;
    return rec->raw;
}

const uint8_t *realmrun_itm_raw(const realmrun_itm *rec, size_t *len)
{
    if (!rec) return NULL;
    if (len) *len = rec->raw_len;
    return rec->raw;
}

const uint8_t *realmrun_pgs_raw(const realmrun_pgs *rec, size_t *len)
{
    if (!rec) return NULL;
    if (len) *len = rec->raw_len;
    return rec->raw;
}

const uint8_t *realmrun_her_raw(const realmrun_her *rec, size_t *len)
{
    if (!rec) return NULL;
    if (len) *len = rec->raw_len;
    return rec->raw;
}
