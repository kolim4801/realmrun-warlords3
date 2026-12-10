/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "spell.h"

#include <string.h>

static uint16_t read_u16_le(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

/* Copy up to `field_len` bytes from `src`, stopping at the first NUL byte so
 * any post-NUL writer-memory garbage is ignored (FORMATS S-M5-04 §2, §6).
 * `dst` must have capacity >= `field_len + 1`. */
static void read_nul_str(char *dst, const uint8_t *src, size_t field_len)
{
    size_t n = 0;
    while (n < field_len && src[n] != 0) {
        n++;
    }
    if (n > 0) {
        memcpy(dst, src, n);
    }
    memset(dst + n, 0, (field_len + 1) - n);
}

static char ascii_upper(char c)
{
    if (c >= 'a' && c <= 'z') {
        return (char)(c - ('a' - 'A'));
    }
    return c;
}

static int is_space_or_eol(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

/* Strip optional trailing ".SPL" or ".ARM" (case-insensitive) and return the
 * stem length (1..REALMRUN_SPELL_STEM_MAX), or 0 if invalid or followed by
 * trailing non-whitespace garbage. */
static size_t stem_core_len(const char *s)
{
    size_t len = 0;
    size_t tail;
    size_t i;
    if (!s) {
        return 0;
    }
    while (s[len] != '\0' && !is_space_or_eol(s[len])) {
        len++;
    }
    tail = len;
    while (s[tail] != '\0' && is_space_or_eol(s[tail])) {
        tail++;
    }
    if (s[tail] != '\0') {
        return 0;
    }
    if (len > 4 && s[len - 4] == '.') {
        char c1 = ascii_upper(s[len - 3]);
        char c2 = ascii_upper(s[len - 2]);
        char c3 = ascii_upper(s[len - 1]);
        if ((c1 == 'S' && c2 == 'P' && c3 == 'L') ||
            (c1 == 'A' && c2 == 'R' && c3 == 'M')) {
            len -= 4;
        }
    }
    for (i = 0; i < len; i++) {
        if (s[i] == '.') {
            return 0;
        }
    }
    if (len == 0 || len > REALMRUN_SPELL_STEM_MAX) {
        return 0;
    }
    return len;
}

realmrun_err realmrun_effect_slot_decode(const uint8_t *data, size_t len,
                                         realmrun_effect_slot *out)
{
    if (!data || !out) {
        return REALMRUN_E_INVALID;
    }
    if (len < REALMRUN_EFFECT_SLOT_SIZE) {
        return REALMRUN_E_TRUNCATED;
    }

    memset(out, 0, sizeof(*out));
    memcpy(out->raw, data, REALMRUN_EFFECT_SLOT_SIZE);
    out->effect_code = read_u16_le(data + 0x00);
    out->param1      = read_u16_le(data + 0x02);
    out->param2      = read_u16_le(data + 0x04);
    read_nul_str(out->ref_code, data + 0x06, REALMRUN_EFFECT_REF_LEN);
    return REALMRUN_OK;
}

uint32_t realmrun_spl_validate_invariants(const realmrun_spl *spl)
{
    uint32_t flags = REALMRUN_SPL_INV_OK;
    int seen_empty = 0;
    int i;

    if (!spl) {
        return REALMRUN_SPL_INV_SLOT0_EMPTY;
    }
    if (spl->mana_cost == 0) {
        flags |= REALMRUN_SPL_INV_ZERO_MANA;
    }
    if (spl->effects[0].effect_code == 0) {
        flags |= REALMRUN_SPL_INV_SLOT0_EMPTY;
    }

    for (i = 0; i < REALMRUN_SPL_EFFECT_SLOTS; i++) {
        const realmrun_effect_slot *s = &spl->effects[i];
        if (s->effect_code == 0) {
            seen_empty = 1;
            if (s->param1 != 0 || s->param2 != 0 || s->ref_code[0] != '\0') {
                flags |= REALMRUN_SPL_INV_DIRTY_EMPTY_SLOT;
            }
        } else {
            if (seen_empty) {
                flags |= REALMRUN_SPL_INV_NON_CONTIGUOUS;
            }
            if (s->param2 != 0 &&
                s->effect_code != REALMRUN_EFFECT_SUMMON_ARMY &&
                s->effect_code != REALMRUN_EFFECT_REVEAL_MAP) {
                flags |= REALMRUN_SPL_INV_UNEXPECTED_PARAM2;
            }
            if (s->effect_code == REALMRUN_EFFECT_SUMMON_ARMY) {
                if (s->ref_code[0] == '\0') {
                    flags |= REALMRUN_SPL_INV_UNEXPECTED_REF;
                }
            } else {
                if (s->ref_code[0] != '\0') {
                    flags |= REALMRUN_SPL_INV_UNEXPECTED_REF;
                }
            }
        }
    }

    return flags;
}

realmrun_err realmrun_spl_read_lenient(const uint8_t *data, size_t len,
                                       realmrun_spl *out)
{
    int i;
    size_t active = 0;
    int seen_empty = 0;

    if (!data || !out) {
        return REALMRUN_E_INVALID;
    }
    if (len < REALMRUN_SPL_SIZE) {
        return REALMRUN_E_TRUNCATED;
    }
    if (len > REALMRUN_SPL_SIZE) {
        return REALMRUN_E_INVALID;
    }

    memset(out, 0, sizeof(*out));
    memcpy(out->raw, data, REALMRUN_SPL_SIZE);

    read_nul_str(out->name, data + 0x00, REALMRUN_SPL_NAME);
    read_nul_str(out->description, data + 0x10, REALMRUN_SPL_DESC);
    out->mana_cost = read_u16_le(data + REALMRUN_SPL_MANA_OFF);

    for (i = 0; i < REALMRUN_SPL_EFFECT_SLOTS; i++) {
        const uint8_t *slot_ptr =
            data + REALMRUN_SPL_EFFECTS_OFF +
            (size_t)i * REALMRUN_EFFECT_SLOT_SIZE;
        realmrun_err err = realmrun_effect_slot_decode(
            slot_ptr, REALMRUN_EFFECT_SLOT_SIZE, &out->effects[i]);
        if (err != REALMRUN_OK) {
            return err;
        }
        if (out->effects[i].effect_code == 0) {
            seen_empty = 1;
        } else if (!seen_empty) {
            active++;
        }
    }

    out->effect_count    = active;
    out->invariant_flags = realmrun_spl_validate_invariants(out);
    return REALMRUN_OK;
}

realmrun_err realmrun_spl_read(const uint8_t *data, size_t len,
                               realmrun_spl *out)
{
    realmrun_err err = realmrun_spl_read_lenient(data, len, out);
    if (err != REALMRUN_OK) {
        return err;
    }
    if (out->invariant_flags != REALMRUN_SPL_INV_OK) {
        return REALMRUN_E_INVALID;
    }
    return REALMRUN_OK;
}

const uint8_t *realmrun_spl_raw(const realmrun_spl *spl, size_t *len)
{
    if (!spl) {
        if (len) {
            *len = 0;
        }
        return NULL;
    }
    if (len) {
        *len = REALMRUN_SPL_SIZE;
    }
    return spl->raw;
}

int realmrun_spell_stem_equals(const char *a, const char *b)
{
    size_t la, lb, i;
    if (!a || !b) {
        return 0;
    }
    while (*a == ' ' || *a == '\t') {
        a++;
    }
    while (*b == ' ' || *b == '\t') {
        b++;
    }
    la = stem_core_len(a);
    lb = stem_core_len(b);
    if (la == 0 || la != lb) {
        return 0;
    }
    for (i = 0; i < la; i++) {
        if (ascii_upper(a[i]) != ascii_upper(b[i])) {
            return 0;
        }
    }
    return 1;
}

realmrun_err realmrun_spell_lst_parse(const char *text, size_t len,
                                      realmrun_spell_lst *out)
{
    size_t pos = 0;
    if (!out) {
        return REALMRUN_E_INVALID;
    }
    memset(out, 0, sizeof(*out));
    if (!text || len == 0) {
        return REALMRUN_OK;
    }

    while (pos < len) {
        size_t start, tok_len, k;
        while (pos < len && is_space_or_eol(text[pos])) {
            pos++;
        }
        if (pos >= len || text[pos] == '\0') {
            break;
        }
        start = pos;
        while (pos < len && text[pos] != '\0' && !is_space_or_eol(text[pos])) {
            pos++;
        }
        tok_len = pos - start;
        if (tok_len > 0) {
            char tmp[REALMRUN_SPELL_STEM_MAX + 4 + 1];
            size_t core_n;
            if (out->count >= REALMRUN_SPELL_LST_MAX) {
                return REALMRUN_E_OVERRUN;
            }
            if (tok_len >= sizeof(tmp)) {
                return REALMRUN_E_INVALID;
            }
            memcpy(tmp, text + start, tok_len);
            tmp[tok_len] = '\0';
            core_n = stem_core_len(tmp);
            if (core_n == 0 || core_n > REALMRUN_SPELL_STEM_MAX) {
                return REALMRUN_E_INVALID;
            }
            for (k = 0; k < core_n; k++) {
                out->stems[out->count][k] = ascii_upper(tmp[k]);
            }
            out->stems[out->count][core_n] = '\0';
            out->count++;
        }
    }
    return REALMRUN_OK;
}

int realmrun_spell_lst_find(const realmrun_spell_lst *lst, const char *stem)
{
    size_t i;
    if (!lst || !stem) {
        return -1;
    }
    for (i = 0; i < lst->count; i++) {
        if (realmrun_spell_stem_equals(lst->stems[i], stem)) {
            return (int)i;
        }
    }
    return -1;
}

static realmrun_err build_vfs_rel_path(const char *dir, const char *ext,
                                       const char *stem, char *out_path,
                                       size_t cap)
{
    size_t dlen, elen, slen, total, i;
    if (!stem || !out_path || cap == 0) {
        return REALMRUN_E_INVALID;
    }
    while (*stem == ' ' || *stem == '\t') {
        stem++;
    }
    slen = stem_core_len(stem);
    if (slen == 0 || slen > REALMRUN_SPELL_STEM_MAX) {
        return REALMRUN_E_INVALID;
    }
    dlen  = strlen(dir);
    elen  = strlen(ext);
    total = dlen + 1 + slen + elen;
    if (total + 1 > cap) {
        return REALMRUN_E_OVERRUN;
    }
    memcpy(out_path, dir, dlen);
    out_path[dlen] = '/';
    for (i = 0; i < slen; i++) {
        out_path[dlen + 1 + i] = ascii_upper(stem[i]);
    }
    memcpy(out_path + dlen + 1 + slen, ext, elen);
    out_path[total] = '\0';
    return REALMRUN_OK;
}

realmrun_err realmrun_spell_build_spl_path(const char *stem,
                                           char *out_path, size_t cap)
{
    return build_vfs_rel_path("SPELL", ".SPL", stem, out_path, cap);
}

realmrun_err realmrun_spell_build_arm_path(const char *stem,
                                           char *out_path, size_t cap)
{
    return build_vfs_rel_path("ARMY", ".ARM", stem, out_path, cap);
}

realmrun_err realmrun_itm_decode_effects(
    const realmrun_itm *itm,
    realmrun_effect_slot out_slots[REALMRUN_ITM_EFFECT_SLOTS])
{
    size_t raw_len = 0;
    const uint8_t *raw;
    int i;

    if (!itm || !out_slots) {
        return REALMRUN_E_INVALID;
    }
    raw = realmrun_itm_raw(itm, &raw_len);
    if (!raw || raw_len < REALMRUN_ITM_EFFECTS_OFF +
                          REALMRUN_ITM_EFFECT_SLOTS * REALMRUN_EFFECT_SLOT_SIZE) {
        return REALMRUN_E_TRUNCATED;
    }
    for (i = 0; i < REALMRUN_ITM_EFFECT_SLOTS; i++) {
        const uint8_t *p = raw + REALMRUN_ITM_EFFECTS_OFF +
                           (size_t)i * REALMRUN_EFFECT_SLOT_SIZE;
        realmrun_err err = realmrun_effect_slot_decode(
            p, REALMRUN_EFFECT_SLOT_SIZE, &out_slots[i]);
        if (err != REALMRUN_OK) {
            return err;
        }
    }
    return REALMRUN_OK;
}

realmrun_err realmrun_her_decode_progression(const realmrun_her *her,
                                             realmrun_her_progression *out)
{
    size_t raw_len = 0;
    const uint8_t *raw;
    int i;

    if (!her || !out) {
        return REALMRUN_E_INVALID;
    }
    raw = realmrun_her_raw(her, &raw_len);
    if (!raw || raw_len < REALMRUN_HER_AP_COSTS_OFF +
                          REALMRUN_HER_SKILL_SLOTS * 2u) {
        return REALMRUN_E_TRUNCATED;
    }

    memset(out, 0, sizeof(*out));
    out->starting_ap = read_u16_le(raw + REALMRUN_HER_STARTING_AP_OFF);
    for (i = 0; i < REALMRUN_HER_SKILL_SLOTS; i++) {
        out->xp_thresholds[i] =
            read_u16_le(raw + REALMRUN_HER_XP_THRESH_OFF + (size_t)i * 2u);
        out->ap_grants[i] =
            read_u16_le(raw + REALMRUN_HER_AP_GRANTS_OFF + (size_t)i * 2u);
        out->skill_ap_costs[i] =
            read_u16_le(raw + REALMRUN_HER_AP_COSTS_OFF + (size_t)i * 2u);
        {
            const uint8_t *sp = raw + REALMRUN_HER_SKILLS_OFF +
                                (size_t)i * REALMRUN_EFFECT_SLOT_SIZE;
            realmrun_err err = realmrun_effect_slot_decode(
                sp, REALMRUN_EFFECT_SLOT_SIZE, &out->skills[i]);
            if (err != REALMRUN_OK) {
                return err;
            }
        }
    }
    return REALMRUN_OK;
}

/* Shared .HER class-skill slot invariant (FORMATS S-M5-04 §4.1, §6):
 * - effect_code == 20 (LEARN_SPELL): requires ap_cost in 1..4, param1 == 0,
 *   param2 == 0, and non-empty valid ref_code.
 * - effect_code != 20: requires empty ref_code (ref_code non-empty iff 20),
 *   and if active (effect_code != 0) requires ap_cost in 1..4. */
static int her_slot_invariant_ok(const realmrun_effect_slot *s, uint16_t cost)
{
    if (!s) {
        return 0;
    }
    if (s->effect_code == REALMRUN_EFFECT_LEARN_SPELL) {
        if (cost < 1 || cost > 4) {
            return 0;
        }
        if (s->param1 != 0 || s->param2 != 0 || s->ref_code[0] == '\0') {
            return 0;
        }
        if (stem_core_len(s->ref_code) == 0) {
            return 0;
        }
        return 1;
    }
    if (s->ref_code[0] != '\0') {
        return 0;
    }
    if (s->effect_code != REALMRUN_EFFECT_NONE && (cost < 1 || cost > 4)) {
        return 0;
    }
    return 1;
}

realmrun_err realmrun_her_list_spells(const realmrun_her *her,
                                      realmrun_her_spell_offer *out_offers,
                                      size_t cap, size_t *out_count)
{
    realmrun_her_progression prog;
    realmrun_err err;
    size_t found = 0;
    int i;

    if (!her || !out_count) {
        return REALMRUN_E_INVALID;
    }
    if (cap > 0 && !out_offers) {
        return REALMRUN_E_INVALID;
    }
    *out_count = 0;

    err = realmrun_her_decode_progression(her, &prog);
    if (err != REALMRUN_OK) {
        return err;
    }

    for (i = 0; i < REALMRUN_HER_SKILL_SLOTS; i++) {
        const realmrun_effect_slot *s = &prog.skills[i];
        uint16_t cost = prog.skill_ap_costs[i];
        if (!her_slot_invariant_ok(s, cost)) {
            return REALMRUN_E_INVALID;
        }
        if (s->effect_code != REALMRUN_EFFECT_LEARN_SPELL) {
            continue;
        }
        if (out_offers && found < cap) {
            realmrun_her_spell_offer *dst = &out_offers[found];
            memset(dst, 0, sizeof(*dst));
            dst->slot_index = i;
            dst->tier_level = i + 1;
            dst->ap_cost    = cost;
            memcpy(dst->spl_stem, s->ref_code, sizeof(dst->spl_stem));
        }
        found++;
    }

    *out_count = found;
    if (out_offers && found > cap) {
        return REALMRUN_E_OVERRUN;
    }
    return REALMRUN_OK;
}

realmrun_err realmrun_her_learn_slot(const realmrun_her *her, int slot_index,
                                     int *io_ap_pool,
                                     realmrun_her_learn_result *out)
{
    realmrun_her_progression prog;
    const realmrun_effect_slot *s;
    uint16_t cost;
    realmrun_err err;

    if (!her || !io_ap_pool || !out) {
        return REALMRUN_E_INVALID;
    }
    if (slot_index < 0 || slot_index >= REALMRUN_HER_SKILL_SLOTS) {
        return REALMRUN_E_INVALID;
    }

    err = realmrun_her_decode_progression(her, &prog);
    if (err != REALMRUN_OK) {
        return err;
    }

    s    = &prog.skills[slot_index];
    cost = prog.skill_ap_costs[slot_index];
    if (s->effect_code == REALMRUN_EFFECT_NONE ||
        !her_slot_invariant_ok(s, cost)) {
        return REALMRUN_E_INVALID;
    }
    if (*io_ap_pool < (int)cost) {
        return REALMRUN_E_INVALID;
    }

    *io_ap_pool -= (int)cost;
    memset(out, 0, sizeof(*out));
    out->slot_index  = slot_index;
    out->is_spell    = (s->effect_code == REALMRUN_EFFECT_LEARN_SPELL) ? 1 : 0;
    out->effect_code = s->effect_code;
    out->param1      = s->param1;
    out->param2      = s->param2;
    out->ap_spent    = cost;
    memcpy(out->spl_stem, s->ref_code, sizeof(out->spl_stem));
    return REALMRUN_OK;
}

realmrun_spell_scope realmrun_spell_classify_effect(uint16_t effect_code)
{
    switch (effect_code) {
    case REALMRUN_EFFECT_NONE:
        return REALMRUN_SPELL_SCOPE_NONE;

    /* Personal / single-unit buffs (FORMATS S-M5-04 §3, §7.2) */
    case REALMRUN_EFFECT_PERSONAL_MOVE:   /* 7 */
    case REALMRUN_EFFECT_PERSONAL_STR:    /* 8 */
    case REALMRUN_EFFECT_PATHFINDER:      /* 9 */
    case REALMRUN_EFFECT_INCOME:          /* 11 */
    case REALMRUN_EFFECT_ENGINEERING:     /* 12 */
    case REALMRUN_EFFECT_PERSONAL_FLIGHT: /* 13 */
    case REALMRUN_EFFECT_PERSONAL_HITS:   /* 14 */
    case REALMRUN_EFFECT_INVISIBILITY:    /* 16 */
    case REALMRUN_EFFECT_PERSONAL_RESIST: /* 23 */
    case REALMRUN_EFFECT_PERSONAL_COMBAT: /* 30 */
    case REALMRUN_EFFECT_PERSONAL_STRIKE: /* 32 */
    case REALMRUN_EFFECT_PERSONAL_CRIT:   /* 47 */
        return REALMRUN_SPELL_SCOPE_PERSONAL;

    /* Friendly group / stack buffs (FORMATS S-M5-04 §3, §7.2) */
    case REALMRUN_EFFECT_LEADERSHIP:             /* 1 */
    case REALMRUN_EFFECT_FORTIFY:                /* 3 */
    case REALMRUN_EFFECT_MORALE:                 /* 5 */
    case REALMRUN_EFFECT_SIEGE:                  /* 6 */
    case REALMRUN_EFFECT_GROUP_MOVE:             /* 17 */
    case REALMRUN_EFFECT_GROUP_HITS:             /* 18 */
    case REALMRUN_EFFECT_ITEM_GROUP_BONUS:       /* 24 */
    case REALMRUN_EFFECT_BLESS:                  /* 25 */
    case REALMRUN_EFFECT_GROUP_DICE:             /* 28 */
    case REALMRUN_EFFECT_GROUP_FLIGHT:           /* 31 */
    case REALMRUN_EFFECT_COMBAT_MOD_38:          /* 38 */
    case REALMRUN_EFFECT_COMBAT_MOD_39:          /* 39 */
    case REALMRUN_EFFECT_GROUP_DISEASE_ATTACK:   /* 42 */
    case REALMRUN_EFFECT_GROUP_LIGHTNING_ATTACK: /* 43 */
    case REALMRUN_EFFECT_GROUP_SHIELD:           /* 48 */
    case REALMRUN_EFFECT_GROUP_REGEN:            /* 49 */
    case REALMRUN_EFFECT_GROUP_IMMUNE:           /* 50 */
    case REALMRUN_EFFECT_GROUP_PROT:             /* 51 */
    case REALMRUN_EFFECT_GROUP_WALLS:            /* 52 */
    case REALMRUN_EFFECT_GROUP_UNDEAD:           /* 53 */
        return REALMRUN_SPELL_SCOPE_GROUP;

    /* Enemy stack / unit debuffs (FORMATS S-M5-04 §3, §7.2) */
    case REALMRUN_EFFECT_CHAOS:              /* 2 */
    case REALMRUN_EFFECT_FEAR:               /* 4 */
    case REALMRUN_EFFECT_ENEMY_CURSE:        /* 26 */
    case REALMRUN_EFFECT_ENEMY_MOVE_PENALTY: /* 27 */
    case REALMRUN_EFFECT_ENEMY_DISEASE:      /* 33 */
    case REALMRUN_EFFECT_ENEMY_SLOW:         /* 40 */
        return REALMRUN_SPELL_SCOPE_ENEMY;

    /* Instant overland / summon / dispel spells (FORMATS S-M5-04 §3, §7.2) */
    case REALMRUN_EFFECT_SUMMON_ARMY:    /* 22 */
    case REALMRUN_EFFECT_REVEAL_MAP:     /* 29 */
    case REALMRUN_EFFECT_TELEPORT:       /* 35 */
    case REALMRUN_EFFECT_CREATE_ITEM:    /* 36 */
    case REALMRUN_EFFECT_LIFE_DRAIN:     /* 54 */
    case REALMRUN_EFFECT_MANA_DRAIN:     /* 56 */
    case REALMRUN_EFFECT_BANISH_SUMMONS: /* 58 */
    case REALMRUN_EFFECT_SHATTER_ITEM:   /* 59 */
    case REALMRUN_EFFECT_DISPEL:         /* 60 */
        return REALMRUN_SPELL_SCOPE_INSTANT;

    default:
        return REALMRUN_SPELL_SCOPE_PASSIVE;
    }
}

/* Hits-increase / crusade effect codes that skip the lower W3CP threshold (3)
 * and amplify only once at displayed level 8 (0-based 7):
 * effect types 18 (group hits) and 54 (crusade / life drain) only, per
 * FORMATS S-M5-W3CP-b Q3 helper M. */
static int is_hits_increase_effect(uint16_t effect_code)
{
    return effect_code == REALMRUN_EFFECT_GROUP_HITS ||
           effect_code == REALMRUN_EFFECT_LIFE_DRAIN;
}

static int codepatch_fix_on(const realmrun_codepatch *cfg,
                            realmrun_codepatch_fix fix)
{
    return cfg != NULL && realmrun_codepatch_enabled(cfg, fix);
}

static uint16_t clamp_u16_u32(uint32_t v)
{
    if (v > (uint32_t)UINT16_MAX) {
        return UINT16_MAX;
    }
    return (uint16_t)v;
}

int realmrun_spell_amp_higher_threshold_only(const realmrun_codepatch *cfg,
                                             int caster_level)
{
    if (caster_level < 1) {
        caster_level = 1;
    }
    if (!codepatch_fix_on(cfg, REALMRUN_CODEPATCH_F06)) {
        if (caster_level >= 9) {
            return 3;
        }
        if (caster_level >= 6) {
            return 2;
        }
        return 1;
    }
    return (caster_level >= 8) ? 2 : 1;
}

int realmrun_spell_amp_multiplier(const realmrun_codepatch *cfg,
                                  int caster_level, uint16_t effect_code)
{
    if (effect_code == REALMRUN_EFFECT_NONE) {
        return 1;
    }
    if (caster_level < 1) {
        caster_level = 1;
    }

    /* Vanilla (F-06 disabled or NULL cfg): thresholds at displayed levels
     * 6 (0-based 5 -> x2) and 9 (0-based 8 -> x3) for all effects. */
    if (!codepatch_fix_on(cfg, REALMRUN_CODEPATCH_F06)) {
        if (caster_level >= 9) {
            return 3;
        }
        if (caster_level >= 6) {
            return 2;
        }
        return 1;
    }

    /* W3CP F-06 enabled (FORMATS S-M5-W3CP-b Q3 [P] & F-06 summary table):
     * - Summoning (effect_code == 22): multiplier is 1 at all hero levels [P]
     *   (resolving the S-M5-04 §5.2 [R]/[B] vs [C] conflict per W3CP-b Q3).
     * - Hits-increase (18, 54 only): amplifies only at the higher threshold,
     *   displayed level 8 (0-based 7): M = 1 for 1..7, M = 2 for 8..10.
     * - General effects: thresholds at displayed levels 3 (0-based 2 -> x2)
     *   and 8 (0-based 7 -> x3). */
    if (effect_code == REALMRUN_EFFECT_SUMMON_ARMY) {
        return 1;
    }
    if (is_hits_increase_effect(effect_code)) {
        return (caster_level >= 8) ? 2 : 1;
    }
    if (caster_level >= 8) {
        return 3;
    }
    if (caster_level >= 3) {
        return 2;
    }
    return 1;
}

int realmrun_spell_amp_multiplier_0based(const realmrun_codepatch *cfg,
                                         int lvl_0based, uint16_t effect_code)
{
    if (lvl_0based < 0) {
        lvl_0based = 0;
    }
    return realmrun_spell_amp_multiplier(cfg, lvl_0based + 1, effect_code);
}

uint16_t realmrun_spell_rescale_active_value(const realmrun_codepatch *cfg,
                                             uint16_t old_val,
                                             int old_caster_level,
                                             int new_caster_level,
                                             uint16_t effect_code)
{
    uint32_t m_old = (uint32_t)realmrun_spell_amp_multiplier(
        cfg, old_caster_level, effect_code);
    uint32_t m_new = (uint32_t)realmrun_spell_amp_multiplier(
        cfg, new_caster_level, effect_code);
    if (m_old == 0) {
        m_old = 1;
    }
    return clamp_u16_u32(((uint32_t)old_val * m_new) / m_old);
}

realmrun_err realmrun_spell_rescale_active_slot(const realmrun_codepatch *cfg,
                                                realmrun_effect_slot *slot,
                                                int old_caster_level,
                                                int new_caster_level)
{
    if (!slot) {
        return REALMRUN_E_INVALID;
    }
    if (slot->effect_code == REALMRUN_EFFECT_NONE) {
        return REALMRUN_OK;
    }
    slot->param1 = realmrun_spell_rescale_active_value(
        cfg, slot->param1, old_caster_level, new_caster_level,
        slot->effect_code);
    slot->param2 = realmrun_spell_rescale_active_value(
        cfg, slot->param2, old_caster_level, new_caster_level,
        slot->effect_code);
    return REALMRUN_OK;
}

int realmrun_spell_clamp_unit_hits(const realmrun_codepatch *cfg, int hits)
{
    return realmrun_codepatch_clamp_hits(cfg, hits);
}

int realmrun_spell_clamp_unit_strength(const realmrun_rules *rules,
                                       int strength)
{
    int max_str = REALMRUN_SPELL_MAX_UNIT_STRENGTH;
    (void)rules;
    if (strength < 1) {
        return 1;
    }
    if (strength > max_str) {
        return max_str;
    }
    return strength;
}

static int clamp_rule_if_ok(const realmrun_rule *r, int val)
{
    if (!r || r->status != REALMRUN_RULE_OK) {
        return val;
    }
    return (int)realmrun_rules_clamp(r, (long)val);
}

static int clamp_strength_delta(const realmrun_rules *rules, int signed_delta)
{
    if (rules && rules->combat.finalbonuslimit.status == REALMRUN_RULE_OK) {
        return (int)realmrun_rules_clamp(&rules->combat.finalbonuslimit,
                                         (long)signed_delta);
    }
    if (signed_delta > REALMRUN_SPELL_MAX_UNIT_STRENGTH) {
        return REALMRUN_SPELL_MAX_UNIT_STRENGTH;
    }
    return signed_delta;
}

int realmrun_spell_clamp_combat_delta(const realmrun_rules *rules,
                                      uint16_t effect_code, int signed_delta)
{
    switch (effect_code) {
    case REALMRUN_EFFECT_PERSONAL_STR:     /* 8 */
    case REALMRUN_EFFECT_ITEM_GROUP_BONUS: /* 24 */
        return clamp_strength_delta(rules, signed_delta);
    default:
        break;
    }
    if (!rules) {
        return signed_delta;
    }
    switch (effect_code) {
    case REALMRUN_EFFECT_LEADERSHIP:
    case REALMRUN_EFFECT_CHAOS:
        return clamp_rule_if_ok(&rules->combat.leadershipchaoslimit,
                                signed_delta);
    case REALMRUN_EFFECT_MORALE:
    case REALMRUN_EFFECT_FEAR:
        return clamp_rule_if_ok(&rules->combat.moralefearlimit,
                                signed_delta);
    case REALMRUN_EFFECT_FORTIFY:
    case REALMRUN_EFFECT_SIEGE:
        return clamp_rule_if_ok(&rules->combat.fortifysiegelimit,
                                signed_delta);
    case REALMRUN_EFFECT_BLESS:
    case REALMRUN_EFFECT_ENEMY_CURSE:
    case REALMRUN_EFFECT_ENEMY_DISEASE:
    case REALMRUN_EFFECT_GROUP_PROT:
        return clamp_rule_if_ok(&rules->combat.finalbonuslimit,
                                signed_delta);
    default:
        return signed_delta;
    }
}

realmrun_err realmrun_spell_cast(const realmrun_spl *spl, int *io_mana_pool,
                                 int caster_level, const realmrun_rules *rules,
                                 const realmrun_codepatch *cfg,
                                 realmrun_rng *rng,
                                 realmrun_spell_cast_result *out)
{
    size_t i;

    if (!spl || !io_mana_pool || !out) {
        return REALMRUN_E_INVALID;
    }
    memset(out, 0, sizeof(*out));
    if (caster_level < 1) {
        caster_level = 1;
    }
    out->caster_level = caster_level;

    if (spl->mana_cost == 0 || spl->effect_count == 0) {
        return REALMRUN_E_INVALID;
    }
    if (*io_mana_pool < (int)spl->mana_cost) {
        out->mana_insufficient = 1;
        out->mana_remaining    = *io_mana_pool;
        return REALMRUN_E_INVALID;
    }

    *io_mana_pool      -= (int)spl->mana_cost;
    out->mana_spent     = spl->mana_cost;
    out->mana_remaining = *io_mana_pool;

    for (i = 0; i < REALMRUN_SPL_EFFECT_SLOTS; i++) {
        const realmrun_effect_slot *src = &spl->effects[i];
        realmrun_spell_cast_slot *dst;
        int mult;

        if (src->effect_code == REALMRUN_EFFECT_NONE) {
            break;
        }
        dst = &out->slots[out->slot_count++];
        dst->effect_code = src->effect_code;
        dst->scope       = realmrun_spell_classify_effect(src->effect_code);
        mult = realmrun_spell_amp_multiplier(cfg, caster_level,
                                             src->effect_code);
        dst->multiplier  = mult;
        dst->raw_param1  = src->param1;
        dst->raw_param2  = src->param2;
        dst->amp_param1  = clamp_u16_u32((uint32_t)src->param1 *
                                         (uint32_t)mult);
        dst->amp_param2  = clamp_u16_u32((uint32_t)src->param2 *
                                         (uint32_t)mult);
        memcpy(dst->ref_code, src->ref_code, sizeof(dst->ref_code));

        switch (dst->scope) {
        case REALMRUN_SPELL_SCOPE_PERSONAL:
            out->personal_count++;
            dst->signed_delta = (int)dst->amp_param1;
            break;
        case REALMRUN_SPELL_SCOPE_GROUP:
            out->group_count++;
            dst->signed_delta = (int)dst->amp_param1;
            break;
        case REALMRUN_SPELL_SCOPE_ENEMY:
            out->enemy_count++;
            dst->signed_delta = -(int)dst->amp_param1;
            break;
        case REALMRUN_SPELL_SCOPE_INSTANT:
            out->instant_count++;
            dst->signed_delta = (int)dst->amp_param1;
            break;
        default:
            dst->signed_delta = (int)dst->amp_param1;
            break;
        }

        if (src->effect_code == REALMRUN_EFFECT_PERSONAL_HITS ||
            src->effect_code == REALMRUN_EFFECT_GROUP_HITS) {
            int cap = realmrun_codepatch_max_hits(cfg);
            dst->clamped_delta = dst->signed_delta > cap
                                     ? cap
                                     : dst->signed_delta;
        } else {
            dst->clamped_delta = realmrun_spell_clamp_combat_delta(
                rules, src->effect_code, dst->signed_delta);
        }

        if (src->effect_code == REALMRUN_EFFECT_SUMMON_ARMY) {
            int base_min = (int)src->param1;
            int base_max = (src->param2 == 0 || src->param1 == src->param2)
                               ? (int)src->param1
                               : (int)src->param2;
            if (base_max < base_min) {
                base_max = base_min;
            }
            dst->summon_min = base_min * mult;
            dst->summon_max = base_max * mult;
            if (rng) {
                dst->summon_rolled = (int)realmrun_rng_uniform(
                    rng, (long)dst->summon_min, (long)dst->summon_max);
            } else {
                dst->summon_rolled = dst->summon_min;
            }
            if (out->summon_count < REALMRUN_SPL_EFFECT_SLOTS) {
                realmrun_spell_summon_entry *se =
                    &out->summons[out->summon_count++];
                se->slot_index = out->slot_count - 1;
                se->min        = dst->summon_min;
                se->max        = dst->summon_max;
                se->rolled     = dst->summon_rolled;
                memcpy(se->arm_stem, src->ref_code, sizeof(se->arm_stem));
            }
            if (!out->has_summon) {
                out->has_summon    = 1;
                out->summon_min    = dst->summon_min;
                out->summon_max    = dst->summon_max;
                out->summon_rolled = dst->summon_rolled;
                memcpy(out->summon_arm_stem, src->ref_code,
                       sizeof(out->summon_arm_stem));
            } else {
                out->summon_min    += dst->summon_min;
                out->summon_max    += dst->summon_max;
                out->summon_rolled += dst->summon_rolled;
            }
        } else if (src->effect_code == REALMRUN_EFFECT_REVEAL_MAP) {
            out->has_reveal    = 1;
            out->reveal_radius = dst->amp_param1;
            out->reveal_ruins  = dst->amp_param2;
        } else if (src->effect_code == REALMRUN_EFFECT_TELEPORT) {
            out->has_teleport = 1;
        } else if (src->effect_code == REALMRUN_EFFECT_CREATE_ITEM) {
            out->has_create_item = 1;
        } else if (src->effect_code == REALMRUN_EFFECT_BANISH_SUMMONS) {
            out->has_banish   = 1;
            out->banish_range = dst->amp_param1;
        } else if (src->effect_code == REALMRUN_EFFECT_SHATTER_ITEM) {
            out->has_shatter   = 1;
            out->shatter_range = dst->amp_param1;
        } else if (src->effect_code == REALMRUN_EFFECT_DISPEL) {
            out->has_dispel   = 1;
            out->dispel_range = dst->amp_param1;
        }
    }

    return REALMRUN_OK;
}

int realmrun_spell_ai_slot_weight(const realmrun_effect_slot *slot,
                                  const realmrun_codepatch *cfg)
{
    if (!slot) {
        return 0;
    }
    if (slot->effect_code == REALMRUN_EFFECT_NONE) {
        /* W3CP F-05 (`spell-weighing-bug`, FORMATS S-M5-W3CP-b Q4):
         * empty slots short-circuit with weight 0 when F-05 is enabled;
         * in vanilla (or NULL cfg), empty slots fall through to a non-zero
         * default weight. */
        if (codepatch_fix_on(cfg, REALMRUN_CODEPATCH_F05)) {
            return 0;
        }
        return REALMRUN_SPELL_AI_EMPTY_VANILLA_WEIGHT;
    }

    /* Own choice (FORMATS S-M5-W3CP-b Q4): deterministic positive valuation
     * for non-empty effect slots based on parameters. */
    return REALMRUN_SPELL_AI_ACTIVE_BASE_WEIGHT +
           (int)slot->param1 * 10 +
           (int)slot->param2 * 5;
}

int realmrun_spell_ai_weight(const realmrun_spl *spl,
                             const realmrun_codepatch *cfg)
{
    int total = 0;
    int i;
    if (!spl) {
        return 0;
    }
    for (i = 0; i < REALMRUN_SPL_EFFECT_SLOTS; i++) {
        total += realmrun_spell_ai_slot_weight(&spl->effects[i], cfg);
    }
    return total;
}
