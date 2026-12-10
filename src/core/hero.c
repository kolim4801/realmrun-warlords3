/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "hero.h"

#include <stdio.h>
#include <string.h>

/* ===========================================================================
 * NEUTRAL FALLBACK LEVEL THRESHOLDS (used when `has_class == 0`).
 * ===========================================================================
 * When a hero is bound to a .HER record (`realmrun_hero_bind_her` /
 * `realmrun_hero_from_her`), `xp_thresholds[10]` at @0x3d4..0x3e7 (S-M5-04 §4.1)
 * provides the class XP thresholds. For a classless hero initialised via
 * `realmrun_hero_init`, this synthetic 10-level cumulative-XP ladder (NOT a
 * guessed original curve, clean-room, LEGAL.md §3) is used as the fallback.
 * Index i is the XP needed to REACH level i+1; entry 0 is 0 (level 1). */
static const long k_level_threshold[REALMRUN_HERO_MAX_LEVEL] = {
    0, 10, 25, 45, 70, 100, 140, 190, 250, 320,
};

/* Copy up to `slot_len` bytes from `src`, stopping at the first NUL byte so any
 * post-NUL writer-memory garbage is ignored (FORMATS S-M1-02 / S-M5-04 §4.1). */
static void copy_nul_stopped(char *dst, size_t dst_cap, const uint8_t *src, size_t slot_len)
{
    size_t n = 0;
    while (n < slot_len && src[n] != 0) n++;
    if (n > dst_cap - 1) n = dst_cap - 1;
    if (n > 0) memcpy(dst, src, n);
    dst[n] = '\0';
}

void realmrun_hero_init(realmrun_hero *h, const char *name)
{
    if (!h) return;
    memset(h, 0, sizeof(*h));
    if (name) {
        size_t n = strlen(name);
        if (n > sizeof(h->name) - 1) n = sizeof(h->name) - 1;
        memcpy(h->name, name, n);
        h->name[n] = '\0';
    }
    h->xp = 0;
    h->level = 1;
    h->ap_granted_level = 1;
    h->has_class = 0;
    h->her_id[0] = '\0';
    h->her_index = -1;
    realmrun_inventory_init(&h->items);
}

void realmrun_hero_set_synthetic_class(realmrun_hero *h)
{
    static const uint16_t k_syn_xp[REALMRUN_HERO_LEVELS] = {
        10, 25, 50, 85, 130, 185, 250, 325, 0, 0
    };
    static const uint16_t k_syn_ap[REALMRUN_HERO_LEVELS] = {
        2, 2, 2, 2, 2, 2, 2, 2, 2, 0
    };
    static const uint16_t k_syn_codes[REALMRUN_HERO_LEVELS] = {
        REALMRUN_EFFECT_LEADERSHIP,
        REALMRUN_EFFECT_PERSONAL_MOVE,
        REALMRUN_EFFECT_LEARN_SPELL,
        REALMRUN_EFFECT_PERSONAL_STR,
        REALMRUN_EFFECT_SIEGE,
        REALMRUN_EFFECT_MORALE,
        REALMRUN_EFFECT_INCOME,
        REALMRUN_EFFECT_FORTIFY,
        REALMRUN_EFFECT_GROUP_MOVE,
        REALMRUN_EFFECT_PERSONAL_COMBAT
    };
    static const uint16_t k_syn_p1[REALMRUN_HERO_LEVELS] = {
        1, 4, 0, 1, 1, 1, 15, 1, 2, 2
    };
    static const uint16_t k_syn_cost[REALMRUN_HERO_LEVELS] = {
        1, 1, 2, 1, 2, 1, 2, 1, 3, 3
    };
    h->has_class = 1;
    h->her_index = 0;
    snprintf(h->her_id, sizeof(h->her_id), "knight");
    h->starting_ap = 3;
    for (int t = 0; t < REALMRUN_HERO_LEVELS; t++) {
        snprintf(h->male_titles[t], sizeof(h->male_titles[t]), "Lord");
        snprintf(h->female_titles[t], sizeof(h->female_titles[t]), "Lady");
        h->xp_thresholds[t] = k_syn_xp[t];
        h->ap_grants[t] = k_syn_ap[t];
        h->class_skills[t].effect_code = k_syn_codes[t];
        h->class_skills[t].param1 = k_syn_p1[t];
        if (k_syn_codes[t] == REALMRUN_EFFECT_LEARN_SPELL)
            snprintf(h->class_skills[t].ref_code,
                     sizeof(h->class_skills[t].ref_code), "haste");
        h->skill_ap_costs[t] = k_syn_cost[t];
    }
}

/* Shared helper to decode and copy the 10-level .HER progression tables
 * into `h`, without modifying `h->name`, `h->her_id`, AP, or learned
 * skills/spells. Bounds-checks every offset against `her->raw_len` first. */
static realmrun_err copy_her_tables(realmrun_hero *h, const realmrun_her *her)
{
    if (!h || !her) return REALMRUN_E_INVALID;
    size_t raw_len = 0;
    const uint8_t *raw = realmrun_her_raw(her, &raw_len);
    if (!raw) return REALMRUN_E_TRUNCATED;

    /* Bounds-check every .HER table offset before touching `h`:
     *  - male_titles[10][32]   @ 0x10f..0x24e (end 0x24f)
     *  - female_titles[10][32] @ 0x26f..0x3ae (end 0x3af)
     *  - starting_ap u16       @ 0x3d2..0x3d3 (end 0x3d4, (?))
     *  - xp_thresholds u16[10] @ 0x3d4..0x3e7 (end 0x3e8)
     *  - ap_grants u16[10]     @ 0x3e8..0x3fb (end 0x3fc)
     *  - class_skills[10]      @ 0x3fc..0x49b (end 0x49c)
     *  - skill_ap_costs u16[10]@ 0x49c..0x4af (end 0x4b0) */
    if (raw_len < REALMRUN_HER_MALE_TITLES_OFF +
                  (size_t)REALMRUN_HERO_LEVELS * REALMRUN_HER_TITLE_LEN ||
        raw_len < REALMRUN_HER_FEMALE_TITLES_OFF +
                  (size_t)REALMRUN_HERO_LEVELS * REALMRUN_HER_TITLE_LEN ||
        raw_len < REALMRUN_HER_STARTING_AP_OFF + 2u ||
        raw_len < REALMRUN_HER_XP_THRESH_OFF + (size_t)REALMRUN_HERO_LEVELS * 2u ||
        raw_len < REALMRUN_HER_AP_GRANTS_OFF + (size_t)REALMRUN_HERO_LEVELS * 2u ||
        raw_len < REALMRUN_HER_SKILLS_OFF +
                  (size_t)REALMRUN_HERO_LEVELS * REALMRUN_EFFECT_SLOT_SIZE ||
        raw_len < REALMRUN_HER_PROGRESSION_END) {
        return REALMRUN_E_TRUNCATED;
    }
    if (raw_len > REALMRUN_HER_SIZE) {
        return REALMRUN_E_INVALID;
    }

    realmrun_her_progression prog;
    realmrun_err err = realmrun_her_decode_progression(her, &prog);
    if (err != REALMRUN_OK) return err;

    for (int i = 0; i < REALMRUN_HERO_LEVELS; i++) {
        size_t m_off = REALMRUN_HER_MALE_TITLES_OFF +
                       (size_t)i * REALMRUN_HER_TITLE_LEN;
        size_t f_off = REALMRUN_HER_FEMALE_TITLES_OFF +
                       (size_t)i * REALMRUN_HER_TITLE_LEN;
        copy_nul_stopped(h->male_titles[i], sizeof(h->male_titles[i]),
                         raw + m_off, REALMRUN_HER_TITLE_LEN);
        copy_nul_stopped(h->female_titles[i], sizeof(h->female_titles[i]),
                         raw + f_off, REALMRUN_HER_TITLE_LEN);
        h->xp_thresholds[i]  = prog.xp_thresholds[i];
        h->ap_grants[i]      = prog.ap_grants[i];
        h->class_skills[i]   = prog.skills[i];
        h->skill_ap_costs[i] = prog.skill_ap_costs[i];
    }
    h->starting_ap = prog.starting_ap; /* @0x3d2 initial AP / caster-tier (?) */
    h->has_class = 1;
    return REALMRUN_OK;
}

realmrun_err realmrun_hero_bind_her(realmrun_hero *h, const realmrun_her *her)
{
    if (!h || !her) return REALMRUN_E_INVALID;
    realmrun_err err = copy_her_tables(h, her);
    if (err != REALMRUN_OK) return err;

    const char *src_id = her->id[0] != '\0' ? her->id : her->class_name;
    memset(h->her_id, 0, sizeof(h->her_id));
    if (src_id && src_id[0] != '\0') {
        size_t id_len = strlen(src_id);
        if (id_len > REALMRUN_HER_ID) id_len = REALMRUN_HER_ID;
        memcpy(h->her_id, src_id, id_len);
        h->her_id[id_len] = '\0';
    }
    if (h->name[0] == '\0' && her->class_name[0] != '\0') {
        size_t n = strlen(her->class_name);
        if (n > sizeof(h->name) - 1) n = sizeof(h->name) - 1;
        memcpy(h->name, her->class_name, n);
        h->name[n] = '\0';
    }

    h->her_index = -1;
    h->level = realmrun_hero_level_for_her_xp(h->xp_thresholds, h->xp);
    /* (?) Seed AP pool with starting_ap plus grants for any levels 2..h->level
     * already reached, and reset ap_granted_level / learned skills / spell book
     * for the bound class. */
    h->ap = (int)h->starting_ap;
    for (int lvl = 2; lvl <= h->level; lvl++) {
        h->ap += (int)realmrun_hero_ap_grant_for_level(h, lvl);
    }
    h->ap_granted_level = h->level;
    memset(h->skill_learned, 0, sizeof(h->skill_learned));
    h->learned_skill_count = 0;
    memset(h->spellbook, 0, sizeof(h->spellbook));
    h->spell_count = 0;
    return REALMRUN_OK;
}

realmrun_err realmrun_hero_bind_her_index(realmrun_hero *h,
                                          const realmrun_her *her_records,
                                          size_t her_count, int her_index)
{
    if (!h || !her_records || her_index < 0 || (size_t)her_index >= her_count) {
        return REALMRUN_E_INVALID;
    }
    realmrun_err err = realmrun_hero_bind_her(h, &her_records[her_index]);
    if (err != REALMRUN_OK) return err;
    h->her_index = her_index;
    return REALMRUN_OK;
}

realmrun_err realmrun_hero_from_her(const realmrun_her *her, realmrun_hero *out)
{
    if (!her || !out) return REALMRUN_E_INVALID;
    realmrun_hero tmp;
    realmrun_hero_init(&tmp, her->class_name);
    realmrun_err err = realmrun_hero_bind_her(&tmp, her);
    if (err != REALMRUN_OK) {
        memset(out, 0, sizeof(*out));
        return err;
    }
    *out = tmp;
    return REALMRUN_OK;
}

realmrun_err realmrun_hero_read_her(const uint8_t *data, size_t len, realmrun_hero *out)
{
    if (!data || !out) return REALMRUN_E_INVALID;
    realmrun_her her;
    realmrun_err err = realmrun_her_read(data, len, &her);
    if (err != REALMRUN_OK) {
        memset(out, 0, sizeof(*out));
        return err;
    }
    return realmrun_hero_from_her(&her, out);
}

const realmrun_effect_slot *realmrun_hero_skill_for_level(const realmrun_hero *h,
                                                          int level,
                                                          uint16_t *out_ap_cost)
{
    if (!h || level < 1 || level > REALMRUN_HERO_LEVELS) {
        if (out_ap_cost) *out_ap_cost = 0;
        return NULL;
    }
    if (out_ap_cost) *out_ap_cost = h->skill_ap_costs[level - 1];
    return &h->class_skills[level - 1];
}

uint16_t realmrun_hero_ap_grant_for_level(const realmrun_hero *h, int level)
{
    if (!h || level < 2 || level > REALMRUN_HERO_LEVELS) return 0;
    return h->ap_grants[level - 2];
}

const char *realmrun_hero_title_for_level(const realmrun_hero *h, int level, int female)
{
    if (!h || level < 1 || level > REALMRUN_HERO_LEVELS) return NULL;
    return female ? h->female_titles[level - 1] : h->male_titles[level - 1];
}

/* Map an XP event to the typed [HEROES] rule slot it reads. */
static const realmrun_rule *xp_rule(const realmrun_rules *rules, realmrun_hero_xp_event event)
{
    const realmrun_heroes_rules *hr = &rules->heroes;
    switch (event) {
    case REALMRUN_HERO_XP_BLESSING:      return &hr->xpforblessing;
    case REALMRUN_HERO_XP_EASY_QUEST:    return &hr->xpforeasyquest;
    case REALMRUN_HERO_XP_AVERAGE_QUEST: return &hr->xpforaveragequest;
    case REALMRUN_HERO_XP_HARD_QUEST:    return &hr->xpforhardquest;
    case REALMRUN_HERO_XP_VICTORY_CITY:  return &hr->xpforvictoryincity;
    case REALMRUN_HERO_XP_VICTORY_OPEN:  return &hr->xpforvictoryinopen;
    case REALMRUN_HERO_XP_DEFENCE:       return &hr->xpfordefence;
    case REALMRUN_HERO_XP_SEARCHING:     return &hr->xpforsearching;
    }
    return NULL;
}

long realmrun_hero_xp_for_event(const realmrun_rules *rules, realmrun_hero_xp_event event)
{
    if (!rules) return 0;
    const realmrun_rule *r = xp_rule(rules, event);
    /* A MISSING key keeps the neutral integer-0 placeholder; only an OK key
     * yields a meaningful award. Either way the value is read, never guessed. */
    if (!r || r->status != REALMRUN_RULE_OK) return 0;
    return r->v.integer;
}

int realmrun_hero_level_for_xp(long xp)
{
    int level = 1;
    for (int i = 1; i < REALMRUN_HERO_MAX_LEVEL; i++) {
        if (xp >= k_level_threshold[i]) level = i + 1;
        else break;
    }
    return level;
}

int realmrun_hero_level_for_her_xp(const uint16_t xp_thresholds[REALMRUN_HERO_LEVELS],
                                   long xp)
{
    if (!xp_thresholds || xp <= 0) return 1;
    int level = 1;
    if (xp_thresholds[0] > 0) {
        for (int i = 0; i < REALMRUN_HERO_LEVELS - 1; i++) {
            if (xp_thresholds[i] == 0) break;
            if (xp >= (long)xp_thresholds[i]) level = i + 2;
            else break;
        }
    } else {
        for (int i = 1; i < REALMRUN_HERO_LEVELS; i++) {
            if (xp_thresholds[i] == 0) break;
            if (xp >= (long)xp_thresholds[i]) level = i + 1;
            else break;
        }
    }
    return level;
}

int realmrun_hero_gain_xp(realmrun_hero *h, long amount)
{
    if (!h) return 0;
    h->xp += amount;
    if (h->xp < 0) h->xp = 0;
    int old_level = h->level;
    int new_level = h->has_class
                        ? realmrun_hero_level_for_her_xp(h->xp_thresholds, h->xp)
                        : realmrun_hero_level_for_xp(h->xp);
    h->level = new_level;
    if (h->has_class) {
        int grant_from = h->ap_granted_level < 1 ? 1 : h->ap_granted_level;
        if (old_level > grant_from) {
            grant_from = old_level;
        }
        if (new_level > grant_from) {
            for (int lvl = grant_from + 1; lvl <= new_level; lvl++) {
                h->ap += (int)realmrun_hero_ap_grant_for_level(h, lvl);
            }
            h->ap_granted_level = new_level;
        } else if (old_level > h->ap_granted_level) {
            h->ap_granted_level = old_level;
        }
    } else if (new_level > h->ap_granted_level) {
        h->ap_granted_level = new_level;
    }
    return new_level > old_level ? new_level - old_level : 0;
}

int realmrun_hero_award(realmrun_hero *h, const realmrun_rules *rules,
                        realmrun_hero_xp_event event)
{
    return realmrun_hero_gain_xp(h, realmrun_hero_xp_for_event(rules, event));
}

int realmrun_hero_ap(const realmrun_hero *h)
{
    if (!h || !h->has_class) return 0;
    return h->ap;
}

/* Validate an active .HER class skill slot (FORMATS S-M5-04 §4.1, §6):
 * - effect_code != 0 (empty slots cannot be purchased);
 * - cost in 1..4;
 * - effect_code == 20 (LEARN_SPELL): param1 == 0, param2 == 0, and ref_code is
 *   a valid non-empty 8.3 stem (same validation as her_slot_invariant_ok via
 *   realmrun_spell_stem_equals);
 * - effect_code != 20: empty ref_code. */
static int valid_learnable_skill_slot(const realmrun_effect_slot *s, uint16_t cost)
{
    if (!s || s->effect_code == REALMRUN_EFFECT_NONE) return 0;
    if (cost < 1 || cost > 4) return 0;
    if (s->effect_code == REALMRUN_EFFECT_LEARN_SPELL) {
        return s->param1 == 0 && s->param2 == 0 &&
               s->ref_code[0] != '\0' &&
               s->ref_code[0] != ' ' && s->ref_code[0] != '\t' &&
               realmrun_spell_stem_equals(s->ref_code, s->ref_code);
    }
    return s->ref_code[0] == '\0';
}

static realmrun_err learn_skill_impl(realmrun_hero *h, int tier, int require_order)
{
    if (!h || !h->has_class) return REALMRUN_E_INVALID;
    if (tier < 1 || tier > REALMRUN_HERO_LEVELS) return REALMRUN_E_INVALID;

    int idx = tier - 1;
    const realmrun_effect_slot *s = &h->class_skills[idx];
    uint16_t cost = h->skill_ap_costs[idx];

    if (!valid_learnable_skill_slot(s, cost)) return REALMRUN_E_INVALID;
    if (h->skill_learned[idx]) return REALMRUN_E_INVALID;

    if (require_order) {
        /* (?) Legacy sequential helper: every lower non-empty tier (0 .. idx - 1
         * with effect_code != 0) must already be learned before `tier`. */
        for (int k = 0; k < idx; k++) {
            if (h->class_skills[k].effect_code != REALMRUN_EFFECT_NONE &&
                !h->skill_learned[k]) {
                return REALMRUN_E_INVALID;
            }
        }
    }

    if (h->ap < (int)cost) return REALMRUN_E_INVALID;

    if (s->effect_code == REALMRUN_EFFECT_LEARN_SPELL) {
        if (!realmrun_hero_knows_spell(h, s->ref_code)) {
            if (h->spell_count >= REALMRUN_HERO_MAX_SPELLS) {
                return REALMRUN_E_OVERRUN;
            }
            memcpy(h->spellbook[h->spell_count], s->ref_code,
                   sizeof(h->spellbook[h->spell_count]));
            h->spellbook[h->spell_count][REALMRUN_EFFECT_REF_LEN] = '\0';
            h->spell_count++;
        }
    }

    h->ap -= (int)cost;
    h->skill_learned[idx] = 1;
    h->learned_skill_count++;
    return REALMRUN_OK;
}

realmrun_err realmrun_hero_learn_skill(realmrun_hero *h, int tier)
{
    return learn_skill_impl(h, tier, 1);
}

realmrun_err realmrun_hero_learn_skill_free(realmrun_hero *h, int tier)
{
    return learn_skill_impl(h, tier, 0);
}

int realmrun_hero_skill_learned(const realmrun_hero *h, int tier)
{
    if (!h || !h->has_class || tier < 1 || tier > REALMRUN_HERO_LEVELS) return 0;
    return h->skill_learned[tier - 1] ? 1 : 0;
}

size_t realmrun_hero_learned_skills(const realmrun_hero *h,
                                    realmrun_effect_slot *out_slots, size_t cap)
{
    if (!h || !h->has_class) return 0;
    size_t n = 0;
    for (int i = 0; i < REALMRUN_HERO_LEVELS; i++) {
        if (!h->skill_learned[i]) continue;
        if (out_slots && n < cap) {
            out_slots[n] = h->class_skills[i];
        }
        n++;
    }
    return n;
}

static size_t clamped_spell_count(const realmrun_hero *h)
{
    if (!h || !h->has_class) return 0;
    return h->spell_count > REALMRUN_HERO_MAX_SPELLS
               ? (size_t)REALMRUN_HERO_MAX_SPELLS
               : h->spell_count;
}

size_t realmrun_hero_spell_count(const realmrun_hero *h)
{
    return clamped_spell_count(h);
}

const char *realmrun_hero_spell_at(const realmrun_hero *h, size_t index)
{
    size_t n = clamped_spell_count(h);
    if (index >= n) return NULL;
    return h->spellbook[index];
}

int realmrun_hero_knows_spell(const realmrun_hero *h, const char *stem)
{
    if (!stem || stem[0] == '\0') return 0;
    size_t n = clamped_spell_count(h);
    for (size_t i = 0; i < n; i++) {
        if (realmrun_spell_stem_equals(h->spellbook[i], stem)) {
            return 1;
        }
    }
    return 0;
}

size_t realmrun_hero_learned_spells(const realmrun_hero *h,
                                    const char **out_stems, size_t cap)
{
    size_t n = clamped_spell_count(h);
    if (out_stems) {
        size_t limit = n < cap ? n : cap;
        for (size_t i = 0; i < limit; i++) {
            out_stems[i] = h->spellbook[i];
        }
    }
    return n;
}

size_t realmrun_hero_active_effects(const realmrun_hero *h,
                                    const realmrun_codepatch *cfg,
                                    realmrun_effect_slot *out_slots, size_t cap)
{
    if (!h || !h->has_class) return 0;
    size_t n = 0;
    for (int i = 0; i < REALMRUN_HERO_LEVELS; i++) {
        if (!h->skill_learned[i]) continue;
        const realmrun_effect_slot *s = &h->class_skills[i];
        if (s->effect_code == REALMRUN_EFFECT_NONE ||
            s->effect_code == REALMRUN_EFFECT_LEARN_SPELL) {
            continue;
        }
        if (out_slots && n < cap) {
            realmrun_effect_slot amp = *s;
            /* Apply W3CP F-06 ("Warlords III Code Patch by trixy") or vanilla
             * level amplification via the shared spell.h rescaling helpers.
             * Per FORMATS S-M5-04 §3 row 14 / §5.2 table, .HER personal hits
             * (effect_code == 14) restricts W3CP F-06 amplification to once at
             * caster level 8 alongside 18 and 54 ((?) vs S-M5-W3CP-b Q3's
             * {18, 54} .SPL helper, which stays unchanged). */
            if (amp.effect_code == REALMRUN_EFFECT_PERSONAL_HITS) {
                amp.param1 = realmrun_spell_rescale_active_value(
                    cfg, amp.param1, 1, h->level, REALMRUN_EFFECT_GROUP_HITS);
                amp.param2 = realmrun_spell_rescale_active_value(
                    cfg, amp.param2, 1, h->level, REALMRUN_EFFECT_GROUP_HITS);
            } else {
                (void)realmrun_spell_rescale_active_slot(cfg, &amp, 1, h->level);
            }
            out_slots[n] = amp;
        }
        n++;
    }
    return n;
}

long realmrun_hero_combat_bonus(const realmrun_hero *h)
{
    if (!h) return 0;
    /* (?) per-level flat bonus for levels above 1, plus the equipped items. */
    long level_bonus = (long)(h->level - 1) * REALMRUN_HERO_PH_LEVEL_BONUS;
    return level_bonus + realmrun_inventory_combat_bonus(&h->items);
}

int realmrun_hero_invariants_ok(const realmrun_hero *h)
{
    if (!h) return 0;
    if (!memchr(h->name, '\0', sizeof(h->name))) return 0;
    if (!memchr(h->her_id, '\0', sizeof(h->her_id))) return 0;
    if (h->xp < 0) return 0;
    if (h->level < 1 || h->level > REALMRUN_HERO_MAX_LEVEL) return 0;
    if (h->has_class != 0 && h->has_class != 1) return 0;
    if (!realmrun_inventory_invariants_ok(&h->items)) return 0;

    if (!h->has_class) {
        if (h->her_index != -1 && h->her_index != 0) return 0;
        if (h->her_id[0] != '\0') return 0;
        if (h->level != realmrun_hero_level_for_xp(h->xp)) return 0;
        if (h->ap_granted_level < h->level ||
            h->ap_granted_level > REALMRUN_HERO_MAX_LEVEL) {
            return 0;
        }
        if (h->ap != 0) return 0;
        if (h->learned_skill_count != 0) return 0;
        for (int i = 0; i < REALMRUN_HERO_LEVELS; i++) {
            if (h->skill_learned[i] != 0) return 0;
        }
        if (h->spell_count != 0) return 0;
        for (int s = 0; s < REALMRUN_HERO_MAX_SPELLS; s++) {
            if (h->spellbook[s][0] != '\0') return 0;
        }
        return 1;
    }

    if (h->her_index < -1) return 0;
    if (h->her_id[0] == '\0' && h->her_index < 0) return 0;
    if (h->level != realmrun_hero_level_for_her_xp(h->xp_thresholds, h->xp)) {
        return 0;
    }
    if (h->ap_granted_level < h->level ||
        h->ap_granted_level > REALMRUN_HERO_MAX_LEVEL) {
        return 0;
    }
    if (h->learned_skill_count > REALMRUN_HERO_LEVELS) return 0;
    if (h->spell_count > REALMRUN_HERO_MAX_SPELLS) return 0;

    size_t learned_cnt = 0;
    int ap_spent = 0;
    for (int i = 0; i < REALMRUN_HERO_LEVELS; i++) {
        if (h->skill_learned[i] > 1) return 0;
        if (!h->skill_learned[i]) continue;
        learned_cnt++;
        if (!valid_learnable_skill_slot(&h->class_skills[i], h->skill_ap_costs[i])) {
            return 0;
        }
        ap_spent += (int)h->skill_ap_costs[i];
    }
    if (learned_cnt != h->learned_skill_count) return 0;

    int ap_granted = (int)h->starting_ap;
    for (int lvl = 2; lvl <= h->ap_granted_level; lvl++) {
        ap_granted += (int)realmrun_hero_ap_grant_for_level(h, lvl);
    }
    if (h->ap < 0 || h->ap != ap_granted - ap_spent) return 0;

    for (size_t s = 0; s < h->spell_count; s++) {
        if (!memchr(h->spellbook[s], '\0', sizeof(h->spellbook[s]))) return 0;
        if (h->spellbook[s][0] == '\0' ||
            h->spellbook[s][0] == ' ' ||
            h->spellbook[s][0] == '\t' ||
            !realmrun_spell_stem_equals(h->spellbook[s], h->spellbook[s])) {
            return 0;
        }
        for (size_t prev = 0; prev < s; prev++) {
            if (realmrun_spell_stem_equals(h->spellbook[prev], h->spellbook[s])) {
                return 0;
            }
        }
    }
    for (size_t s = h->spell_count; s < REALMRUN_HERO_MAX_SPELLS; s++) {
        if (h->spellbook[s][0] != '\0') return 0;
    }
    for (int i = 0; i < REALMRUN_HERO_LEVELS; i++) {
        if (h->skill_learned[i] &&
            h->class_skills[i].effect_code == REALMRUN_EFFECT_LEARN_SPELL) {
            if (!realmrun_hero_knows_spell(h, h->class_skills[i].ref_code)) {
                return 0;
            }
        }
    }
    return 1;
}

static char ascii_lower_ch(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

static int ascii_nieq(const char *a, const char *b, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (ascii_lower_ch(a[i]) != ascii_lower_ch(b[i])) return 0;
    }
    return 1;
}

static int her_stem_matches(const realmrun_her *her, const char *stem)
{
    if (!her || !stem || stem[0] == '\0') return 0;
    size_t len = strlen(stem);
    if (len > 4 && ascii_nieq(stem + len - 4, ".her", 4)) {
        len -= 4;
    }
    if (len == 0 || len > REALMRUN_HER_ID) return 0;
    if (her->id[0] != '\0') {
        if (strlen(her->id) == len && ascii_nieq(her->id, stem, len)) {
            return 1;
        }
    }
    if (her->class_name[0] != '\0') {
        size_t cname_len = strlen(her->class_name);
        if (cname_len == len && ascii_nieq(her->class_name, stem, len)) {
            return 1;
        }
        size_t trunc_len = cname_len > REALMRUN_HER_ID ? REALMRUN_HER_ID : cname_len;
        if (her->id[0] == '\0' && trunc_len == len &&
            ascii_nieq(her->class_name, stem, len)) {
            return 1;
        }
    }
    return 0;
}

realmrun_err realmrun_hero_rebind_her(realmrun_hero *h, const realmrun_her *her)
{
    if (!h || !her) return REALMRUN_E_INVALID;
    realmrun_hero tmp = *h;
    int saved_her_index = tmp.her_index;
    realmrun_err err = copy_her_tables(&tmp, her);
    if (err != REALMRUN_OK) return err;
    if ((her->id[0] != '\0' || her->class_name[0] != '\0' || tmp.her_id[0] != '\0') &&
        !her_stem_matches(her, tmp.her_id)) {
        return REALMRUN_E_INVALID;
    }
    tmp.her_index = saved_her_index < -1 ? -1 : saved_her_index;
    if (!realmrun_hero_invariants_ok(&tmp)) {
        return REALMRUN_E_INVALID;
    }
    *h = tmp;
    return REALMRUN_OK;
}

/* ===========================================================================
 * RRHR v1 binary save/load codec (REALMRUN_SAVEGAME_SEC_HERO_STATE)
 * =========================================================================== */

static const uint8_t HERO_BIN_MAGIC[4] = { 'R', 'R', 'H', 'R' };
#define HERO_BIN_HDR_SIZE  REALMRUN_HERO_SAVE_HDR_SIZE
#define HERO_BIN_ITEM_SIZE REALMRUN_HERO_SAVE_ITEM_SIZE
#define HERO_BIN_REC_SIZE  REALMRUN_HERO_SAVE_REC_SIZE

static void hero_put_u16le(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void hero_put_u32le(uint8_t *p, uint32_t v)
{
    hero_put_u16le(p, (uint16_t)(v & 0xFFFFu));
    hero_put_u16le(p + 2, (uint16_t)((v >> 16) & 0xFFFFu));
}

static void hero_put_u64le(uint8_t *p, uint64_t v)
{
    hero_put_u32le(p, (uint32_t)(v & 0xFFFFFFFFu));
    hero_put_u32le(p + 4, (uint32_t)((v >> 32) & 0xFFFFFFFFu));
}

static uint16_t hero_get_u16le(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t hero_get_u32le(const uint8_t *p)
{
    return (uint32_t)hero_get_u16le(p) | ((uint32_t)hero_get_u16le(p + 2) << 16);
}

static uint64_t hero_get_u64le(const uint8_t *p)
{
    return (uint64_t)hero_get_u32le(p) | ((uint64_t)hero_get_u32le(p + 4) << 32);
}

static void hero_write_str(uint8_t *dst, size_t slot_bytes, const char *src)
{
    memset(dst, 0, slot_bytes);
    if (!src || slot_bytes == 0) return;
    size_t max_chars = slot_bytes - 1;
    size_t n = 0;
    while (n < max_chars && src[n] != '\0') n++;
    if (n > 0) memcpy(dst, src, n);
}

static void hero_write_nul_stopped(uint8_t *dst, size_t slot_bytes, const char *src)
{
    memset(dst, 0, slot_bytes);
    if (!src || slot_bytes == 0) return;
    size_t n = 0;
    while (n < slot_bytes && src[n] != '\0') n++;
    if (n > 0) memcpy(dst, src, n);
}

/* Canonical string slot check: must contain a NUL before `slot_bytes`, and all
 * bytes after the first NUL must be 0. */
static int hero_str_canonical(const uint8_t *src, size_t slot_bytes,
                              char *out, size_t out_cap)
{
    if (!src || slot_bytes == 0 || !out || out_cap < slot_bytes) return 0;
    size_t nul_pos = 0;
    while (nul_pos < slot_bytes && src[nul_pos] != 0) nul_pos++;
    if (nul_pos == slot_bytes) return 0;
    for (size_t k = nul_pos + 1; k < slot_bytes; k++) {
        if (src[k] != 0) return 0;
    }
    memset(out, 0, out_cap);
    if (nul_pos > 0) memcpy(out, src, nul_pos);
    return 1;
}

static int item_effects_match(const realmrun_item *a, const realmrun_item *b)
{
    if (a->effect_count != b->effect_count) return 0;
    for (int e = 0; e < REALMRUN_ITM_EFFECT_SLOTS; e++) {
        if (a->effects[e].effect_code != b->effects[e].effect_code ||
            a->effects[e].param1 != b->effects[e].param1 ||
            a->effects[e].param2 != b->effects[e].param2 ||
            strcmp(a->effects[e].ref_code, b->effects[e].ref_code) != 0) {
            return 0;
        }
    }
    return 1;
}

static int itm_stem_matches(const realmrun_itm *itm, const char *stem)
{
    if (!itm || !stem || stem[0] == '\0') return 0;
    size_t len = strlen(stem);
    if (len > 4 && ascii_nieq(stem + len - 4, ".itm", 4)) {
        len -= 4;
    }
    if (len == 0 || len > REALMRUN_ITEM_NAME) return 0;
    if (itm->id[0] != '\0' && len <= REALMRUN_ITEM_ID) {
        if (strlen(itm->id) == len && ascii_nieq(itm->id, stem, len)) {
            return 1;
        }
    }
    if (itm->name[0] != '\0') {
        if (strlen(itm->name) == len && ascii_nieq(itm->name, stem, len)) {
            return 1;
        }
    }
    return 0;
}

size_t realmrun_heroes_save_size(const realmrun_hero *heroes, int count)
{
    if (count < 0 || count > REALMRUN_HERO_SAVE_MAX_HEROES) return 0;
    if (count > 0 && !heroes) return 0;
    return HERO_BIN_HDR_SIZE + (size_t)count * HERO_BIN_REC_SIZE;
}

size_t realmrun_heroes_save(const realmrun_hero *heroes, int count,
                            uint8_t *buf, size_t cap)
{
    size_t need = realmrun_heroes_save_size(heroes, count);
    if (need == 0 || !buf || cap < need) return 0;

    memset(buf, 0, need);
    memcpy(buf + 0, HERO_BIN_MAGIC, 4);
    hero_put_u16le(buf + 4, (uint16_t)REALMRUN_HERO_SAVE_VERSION);
    hero_put_u16le(buf + 6, (uint16_t)count);

    for (int i = 0; i < count; i++) {
        const realmrun_hero *h = &heroes[i];
        uint8_t *rec = buf + HERO_BIN_HDR_SIZE + (size_t)i * HERO_BIN_REC_SIZE;

        hero_write_str(rec + 0, REALMRUN_HERO_NAME + 1, h->name);
        hero_write_str(rec + 33, REALMRUN_HER_ID + 1, h->her_id);
        rec[43] = (uint8_t)h->has_class;
        int32_t her_idx = h->has_class
                              ? (int32_t)h->her_index
                              : (h->her_index != 0 ? (int32_t)h->her_index : -1);
        hero_put_u32le(rec + 44, (uint32_t)her_idx);
        hero_put_u64le(rec + 48, (uint64_t)(int64_t)h->xp);
        hero_put_u32le(rec + 56, (uint32_t)(int32_t)h->level);
        hero_put_u32le(rec + 60, (uint32_t)(int32_t)h->ap);
        int32_t ap_gl = h->ap_granted_level == 0 && !h->has_class && h->level >= 1
                            ? (int32_t)h->level
                            : (int32_t)h->ap_granted_level;
        hero_put_u32le(rec + 64, (uint32_t)ap_gl);
        rec[68] = (uint8_t)(h->learned_skill_count > 255u
                                ? 255u
                                : h->learned_skill_count);
        for (int k = 0; k < REALMRUN_HERO_LEVELS; k++) {
            rec[69 + k] = h->skill_learned[k];
        }
        rec[79] = (uint8_t)(h->spell_count > 255u ? 255u : h->spell_count);
        for (int s = 0; s < REALMRUN_HERO_MAX_SPELLS; s++) {
            hero_write_str(rec + 80 + (size_t)s * (REALMRUN_EFFECT_REF_LEN + 1),
                           REALMRUN_EFFECT_REF_LEN + 1, h->spellbook[s]);
        }
        hero_put_u32le(rec + 190, (uint32_t)(int32_t)h->items.count);

        for (int s = 0; s < REALMRUN_ITEM_SLOTS; s++) {
            const realmrun_item *it = &h->items.slots[s];
            uint8_t *irec = rec + REALMRUN_HERO_SAVE_ITEMS_OFF +
                            (size_t)s * HERO_BIN_ITEM_SIZE;
            irec[REALMRUN_HERO_SAVE_ITEM_OCCUPIED_OFF] = (uint8_t)it->occupied;
            irec[REALMRUN_HERO_SAVE_ITEM_HAS_ITM_OFF] = (uint8_t)it->has_itm;
            irec[REALMRUN_HERO_SAVE_ITEM_EFFECT_COUNT_OFF] =
                (uint8_t)(it->effect_count > 255u ? 255u : it->effect_count);
            irec[REALMRUN_HERO_SAVE_ITEM_RESERVED_OFF] = 0;
            int32_t itm_idx = it->has_itm
                                  ? (int32_t)it->itm_index
                                  : (it->itm_index != 0 ? (int32_t)it->itm_index : -1);
            hero_put_u32le(irec + REALMRUN_HERO_SAVE_ITEM_ITM_INDEX_OFF,
                           (uint32_t)itm_idx);
            hero_write_str(irec + REALMRUN_HERO_SAVE_ITEM_NAME_OFF,
                           REALMRUN_ITEM_NAME + 1, it->name);
            hero_write_str(irec + REALMRUN_HERO_SAVE_ITEM_ID_OFF,
                           REALMRUN_ITEM_ID + 1, it->id);
            hero_put_u16le(irec + REALMRUN_HERO_SAVE_ITEM_VALUE_OFF, it->value);
            hero_put_u64le(irec + REALMRUN_HERO_SAVE_ITEM_COMBAT_BONUS_OFF,
                           (uint64_t)(int64_t)it->combat_bonus);
            for (int e = 0; e < REALMRUN_ITM_EFFECT_SLOTS; e++) {
                uint8_t *es = irec + REALMRUN_HERO_SAVE_ITEM_EFFECTS_OFF +
                              (size_t)e * REALMRUN_EFFECT_SLOT_SIZE;
                hero_put_u16le(es + 0, it->effects[e].effect_code);
                hero_put_u16le(es + 2, it->effects[e].param1);
                hero_put_u16le(es + 4, it->effects[e].param2);
                hero_write_nul_stopped(es + 6, REALMRUN_EFFECT_REF_LEN,
                                       it->effects[e].ref_code);
            }
        }
    }
    return need;
}

static realmrun_err decode_one_hero(const uint8_t *rec,
                                    const realmrun_her *her_records,
                                    size_t her_count,
                                    const realmrun_itm *itm_records,
                                    size_t itm_count,
                                    realmrun_hero *out)
{
    realmrun_hero h;
    realmrun_hero_init(&h, NULL);

    if (!hero_str_canonical(rec + 0, REALMRUN_HERO_NAME + 1,
                            h.name, sizeof(h.name))) {
        return REALMRUN_E_INVALID;
    }
    if (!hero_str_canonical(rec + 33, REALMRUN_HER_ID + 1,
                            h.her_id, sizeof(h.her_id))) {
        return REALMRUN_E_INVALID;
    }

    uint8_t has_class = rec[43];
    if (has_class > 1) return REALMRUN_E_INVALID;
    h.has_class = (int)has_class;
    h.her_index = (int)(int32_t)hero_get_u32le(rec + 44);
    int64_t xp = (int64_t)hero_get_u64le(rec + 48);
    int32_t level = (int32_t)hero_get_u32le(rec + 56);
    int32_t ap = (int32_t)hero_get_u32le(rec + 60);
    int32_t ap_granted_level = (int32_t)hero_get_u32le(rec + 64);
    uint8_t learned_skill_count = rec[68];
    uint8_t spell_count = rec[79];
    int32_t items_count = (int32_t)hero_get_u32le(rec + 190);

    if (xp < 0) return REALMRUN_E_INVALID;
    if (level < 1 || level > REALMRUN_HERO_MAX_LEVEL) return REALMRUN_E_INVALID;
    if (ap < 0) return REALMRUN_E_INVALID;
    if (ap_granted_level < 1 || ap_granted_level > REALMRUN_HERO_MAX_LEVEL) {
        return REALMRUN_E_INVALID;
    }
    if (learned_skill_count > REALMRUN_HERO_LEVELS) return REALMRUN_E_INVALID;
    if (spell_count > REALMRUN_HERO_MAX_SPELLS) return REALMRUN_E_INVALID;
    if (items_count < 0 || items_count > REALMRUN_ITEM_SLOTS) {
        return REALMRUN_E_INVALID;
    }

    h.xp = (long)xp;
    h.level = (int)level;
    h.ap = (int)ap;
    h.ap_granted_level = (int)ap_granted_level;
    h.learned_skill_count = (size_t)learned_skill_count;
    for (int k = 0; k < REALMRUN_HERO_LEVELS; k++) {
        if (rec[69 + k] > 1) return REALMRUN_E_INVALID;
        h.skill_learned[k] = rec[69 + k];
    }
    h.spell_count = (size_t)spell_count;
    for (int s = 0; s < REALMRUN_HERO_MAX_SPELLS; s++) {
        if (!hero_str_canonical(rec + 80 + (size_t)s * (REALMRUN_EFFECT_REF_LEN + 1),
                                REALMRUN_EFFECT_REF_LEN + 1,
                                h.spellbook[s], sizeof(h.spellbook[s]))) {
            return REALMRUN_E_INVALID;
        }
    }

    h.items.count = (int)items_count;
    for (int s = 0; s < REALMRUN_ITEM_SLOTS; s++) {
        const uint8_t *irec = rec + REALMRUN_HERO_SAVE_ITEMS_OFF +
                              (size_t)s * HERO_BIN_ITEM_SIZE;
        realmrun_item *it = &h.items.slots[s];
        uint8_t occ = irec[REALMRUN_HERO_SAVE_ITEM_OCCUPIED_OFF];
        uint8_t has_itm = irec[REALMRUN_HERO_SAVE_ITEM_HAS_ITM_OFF];
        uint8_t eff_cnt = irec[REALMRUN_HERO_SAVE_ITEM_EFFECT_COUNT_OFF];
        uint8_t rsv = irec[REALMRUN_HERO_SAVE_ITEM_RESERVED_OFF];
        int32_t itm_idx =
            (int32_t)hero_get_u32le(irec + REALMRUN_HERO_SAVE_ITEM_ITM_INDEX_OFF);

        if (occ > 1 || has_itm > 1 || eff_cnt > REALMRUN_ITM_EFFECT_SLOTS || rsv != 0) {
            return REALMRUN_E_INVALID;
        }
        if (!hero_str_canonical(irec + REALMRUN_HERO_SAVE_ITEM_NAME_OFF,
                                REALMRUN_ITEM_NAME + 1,
                                it->name, sizeof(it->name)) ||
            !hero_str_canonical(irec + REALMRUN_HERO_SAVE_ITEM_ID_OFF,
                                REALMRUN_ITEM_ID + 1,
                                it->id, sizeof(it->id))) {
            return REALMRUN_E_INVALID;
        }
        it->occupied = (int)occ;
        it->has_itm = (int)has_itm;
        it->effect_count = (size_t)eff_cnt;
        it->itm_index = (int)itm_idx;
        it->value = hero_get_u16le(irec + REALMRUN_HERO_SAVE_ITEM_VALUE_OFF);
        it->combat_bonus =
            (long)(int64_t)hero_get_u64le(irec + REALMRUN_HERO_SAVE_ITEM_COMBAT_BONUS_OFF);

        for (int e = 0; e < REALMRUN_ITM_EFFECT_SLOTS; e++) {
            const uint8_t *es = irec + REALMRUN_HERO_SAVE_ITEM_EFFECTS_OFF +
                                (size_t)e * REALMRUN_EFFECT_SLOT_SIZE;
            it->effects[e].effect_code = hero_get_u16le(es + 0);
            it->effects[e].param1 = hero_get_u16le(es + 2);
            it->effects[e].param2 = hero_get_u16le(es + 4);
            /* The 10-byte ref_code in EffectSlot is NUL-stopped up to 10 chars;
             * ensure canonical zero-padding after the first NUL within 10 bytes. */
            size_t nlen = 0;
            while (nlen < REALMRUN_EFFECT_REF_LEN && es[6 + nlen] != 0) nlen++;
            for (size_t p = nlen + 1; p < REALMRUN_EFFECT_REF_LEN; p++) {
                if (es[6 + p] != 0) return REALMRUN_E_INVALID;
            }
            memset(it->effects[e].ref_code, 0, sizeof(it->effects[e].ref_code));
            if (nlen > 0) memcpy(it->effects[e].ref_code, es + 6, nlen);
        }

        if (!it->occupied) {
            if (it->has_itm != 0 || it->itm_index != -1 || it->effect_count != 0 ||
                it->name[0] != '\0' || it->id[0] != '\0' ||
                it->value != 0 || it->combat_bonus != 0) {
                return REALMRUN_E_INVALID;
            }
            if (!realmrun_item_invariants_ok(it)) return REALMRUN_E_INVALID;
            continue;
        }

        if (it->itm_index < -1) return REALMRUN_E_INVALID;
        if (!it->has_itm) {
            if (it->itm_index != -1) return REALMRUN_E_INVALID;
        } else if (it->itm_index >= 0) {
            if (!itm_records || (size_t)it->itm_index >= itm_count) {
                return REALMRUN_E_INVALID;
            }
            const realmrun_itm *cat_itm = &itm_records[it->itm_index];
            if ((cat_itm->id[0] != '\0' || it->id[0] != '\0') &&
                !itm_stem_matches(cat_itm, it->id)) {
                return REALMRUN_E_INVALID;
            }
            realmrun_item rebound = *it;
            if (realmrun_item_bind_itm(&rebound, cat_itm, it->itm_index) != REALMRUN_OK) {
                return REALMRUN_E_INVALID;
            }
            if (!item_effects_match(&rebound, it)) {
                return REALMRUN_E_INVALID;
            }
        } else {
            if (it->id[0] == '\0' && it->name[0] == '\0') {
                return REALMRUN_E_INVALID;
            }
            if (itm_records && itm_count > 0) {
                const char *lookup_stem = it->id[0] != '\0' ? it->id : it->name;
                const realmrun_itm *found_itm = NULL;
                for (size_t k = 0; k < itm_count; k++) {
                    if (itm_stem_matches(&itm_records[k], lookup_stem)) {
                        found_itm = &itm_records[k];
                        break;
                    }
                }
                if (!found_itm) return REALMRUN_E_INVALID;
                if ((found_itm->id[0] != '\0' || it->id[0] != '\0') &&
                    !itm_stem_matches(found_itm, it->id)) {
                    return REALMRUN_E_INVALID;
                }
                realmrun_item rebound = *it;
                if (realmrun_item_bind_itm(&rebound, found_itm, -1) != REALMRUN_OK) {
                    return REALMRUN_E_INVALID;
                }
                if (!item_effects_match(&rebound, it)) {
                    return REALMRUN_E_INVALID;
                }
            }
        }

        if (!realmrun_item_invariants_ok(it)) return REALMRUN_E_INVALID;
    }

    /* Catalog-free saves use the built-in class at index 0. */
    if (h.has_class && her_count == 0 && h.her_index == 0 &&
        strcmp(h.her_id, "knight") == 0) {
        realmrun_hero_set_synthetic_class(&h);
    } else if (h.has_class) {
        if (h.her_index < -1) return REALMRUN_E_INVALID;
        const realmrun_her *bound_her = NULL;
        if (h.her_index >= 0) {
            if (!her_records || (size_t)h.her_index >= her_count) {
                return REALMRUN_E_INVALID;
            }
            bound_her = &her_records[h.her_index];
            if ((bound_her->id[0] != '\0' || bound_her->class_name[0] != '\0' ||
                 h.her_id[0] != '\0') &&
                !her_stem_matches(bound_her, h.her_id)) {
                return REALMRUN_E_INVALID;
            }
        } else {
            if (h.her_id[0] == '\0' || !her_records || her_count == 0) {
                return REALMRUN_E_INVALID;
            }
            for (size_t k = 0; k < her_count; k++) {
                if (her_stem_matches(&her_records[k], h.her_id)) {
                    bound_her = &her_records[k];
                    break;
                }
            }
            if (!bound_her) return REALMRUN_E_INVALID;
        }
        realmrun_err err = realmrun_hero_rebind_her(&h, bound_her);
        if (err != REALMRUN_OK) return err;
    } else {
        if (h.her_index != -1 || h.her_id[0] != '\0') {
            return REALMRUN_E_INVALID;
        }
    }

    if (!realmrun_hero_invariants_ok(&h)) return REALMRUN_E_INVALID;
    *out = h;
    return REALMRUN_OK;
}

realmrun_err realmrun_heroes_validate(const uint8_t *buf, size_t len,
                                      const realmrun_her *her_records, size_t her_count,
                                      const realmrun_itm *itm_records, size_t itm_count,
                                      int has_dst_buf, int hero_cap)
{
    if (!buf || hero_cap < 0) return REALMRUN_E_INVALID;
    if (len < 4) return REALMRUN_E_TRUNCATED;
    if (memcmp(buf, HERO_BIN_MAGIC, 4) != 0) return REALMRUN_E_INVALID;
    if (len < 6) return REALMRUN_E_TRUNCATED;
    uint16_t version = hero_get_u16le(buf + 4);
    if (version == 0) return REALMRUN_E_INVALID;
    if (version > REALMRUN_HERO_SAVE_VERSION) return REALMRUN_E_UNSUPPORTED;
    if (len < HERO_BIN_HDR_SIZE) return REALMRUN_E_TRUNCATED;

    uint16_t count = hero_get_u16le(buf + 6);
    if (count > REALMRUN_HERO_SAVE_MAX_HEROES) return REALMRUN_E_INVALID;
    size_t need = HERO_BIN_HDR_SIZE + (size_t)count * HERO_BIN_REC_SIZE;
    if (len < need) return REALMRUN_E_TRUNCATED;
    if (len > need) return REALMRUN_E_INVALID;

    for (uint16_t i = 0; i < count; i++) {
        realmrun_hero tmp;
        const uint8_t *rec = buf + HERO_BIN_HDR_SIZE + (size_t)i * HERO_BIN_REC_SIZE;
        realmrun_err err = decode_one_hero(rec, her_records, her_count,
                                           itm_records, itm_count, &tmp);
        if (err != REALMRUN_OK) return err;
    }

    if ((count > 0 && !has_dst_buf) || (int)count > hero_cap) {
        return REALMRUN_E_OVERRUN;
    }
    return REALMRUN_OK;
}

realmrun_err realmrun_heroes_load(const uint8_t *buf, size_t len,
                                  const realmrun_her *her_records, size_t her_count,
                                  const realmrun_itm *itm_records, size_t itm_count,
                                  realmrun_hero *out_heroes, int hero_cap,
                                  int *out_count)
{
    realmrun_err err = realmrun_heroes_validate(
        buf, len, her_records, her_count, itm_records, itm_count,
        out_heroes != NULL, hero_cap);
    if (err != REALMRUN_OK) return err;

    uint16_t count = hero_get_u16le(buf + 6);
    for (uint16_t i = 0; i < count; i++) {
        const uint8_t *rec = buf + HERO_BIN_HDR_SIZE + (size_t)i * HERO_BIN_REC_SIZE;
        (void)decode_one_hero(rec, her_records, her_count,
                              itm_records, itm_count, &out_heroes[i]);
    }
    if (out_count) *out_count = (int)count;
    return REALMRUN_OK;
}
