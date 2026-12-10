/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_SPELL_H
#define REALMRUN_SPELL_H

#include <stddef.h>
#include <stdint.h>

#include "codepatch.h"
#include "codepatch_units.h"
#include "error.h"
#include "records.h"
#include "rng.h"
#include "rules.h"

/*
 * Spell binary reader (.SPL), shared 16-byte EffectSlot decoder (.SPL / .HER /
 * .ITM), hero spell binding & learning helpers, spell cast & dispatch model,
 * and Warlords III Code Patch by trixy F-05 / F-06 helpers (T-M5-04s,
 * BACKLOG 12e; docs/FORMATS.md S-M5-04, S-M5-W3CP, S-M5-W3CP-b Q3/Q4).
 *
 * Pure C11, no SDL, no heap allocation.
 */

/* --- Binary layout constants (FORMATS S-M5-04 §2, §4) ------------------ */

#define REALMRUN_SPL_SIZE            210u /* 0xD2: exact .SPL file size */
#define REALMRUN_SPL_NAME            16   /* 0x00..0x0F: NUL-stopped name */
#define REALMRUN_SPL_DESC            128  /* 0x10..0x8F: NUL-stopped desc */
#define REALMRUN_SPL_MANA_OFF        0x90u
#define REALMRUN_SPL_EFFECTS_OFF     0x92u
#define REALMRUN_SPL_EFFECT_SLOTS    4

#define REALMRUN_EFFECT_SLOT_SIZE    16u  /* 0x10: shared EffectSlot width */
#define REALMRUN_EFFECT_REF_LEN      10   /* +0x06..+0x0F: 8.3 stem + NUL */
#define REALMRUN_SPELL_STEM_MAX      8    /* 8.3 stem max chars before NUL */
#define REALMRUN_SPELL_PATH_MAX      32   /* "SPELL/<STEM>.SPL" + NUL */

/* .HER progression & class-skill offsets (FORMATS S-M5-04 §4.1) */
#define REALMRUN_HER_STARTING_AP_OFF 0x3D2u
#define REALMRUN_HER_XP_THRESH_OFF   0x3D4u
#define REALMRUN_HER_AP_GRANTS_OFF   0x3E8u
#define REALMRUN_HER_SKILLS_OFF      0x3FCu
#define REALMRUN_HER_AP_COSTS_OFF    0x49Cu
#define REALMRUN_HER_SKILL_SLOTS     10

/* .ITM EffectSlot offset (FORMATS S-M5-04 §4.2) */
#define REALMRUN_ITM_EFFECTS_OFF     0xB8u
#define REALMRUN_ITM_EFFECT_SLOTS    2

/* Maximum entries parsed from eddata/Spell.lst (68 in retail corpus) */
#define REALMRUN_SPELL_LST_MAX       128

/* Classic Warlords base unit strength cap (1..9) before combat bonus clamp */
#define REALMRUN_SPELL_MAX_UNIT_STRENGTH 9

/* Own choice (FORMATS S-M5-W3CP-b Q4): deterministic vanilla fallback weight
 * contributed by each empty EffectSlot (effect_code == 0) when F-05 is off,
 * and baseline weight for active slots (effect_code != 0). */
#define REALMRUN_SPELL_AI_EMPTY_VANILLA_WEIGHT 10
#define REALMRUN_SPELL_AI_ACTIVE_BASE_WEIGHT   20

/* --- Documented EffectSlot effect_code values (FORMATS S-M5-04 §3) ----- */

typedef enum {
    REALMRUN_EFFECT_NONE                   = 0,
    REALMRUN_EFFECT_LEADERSHIP             = 1,
    REALMRUN_EFFECT_CHAOS                  = 2,
    REALMRUN_EFFECT_FORTIFY                = 3,
    REALMRUN_EFFECT_FEAR                   = 4,
    REALMRUN_EFFECT_MORALE                 = 5,
    REALMRUN_EFFECT_SIEGE                  = 6,
    REALMRUN_EFFECT_PERSONAL_MOVE          = 7,
    REALMRUN_EFFECT_PERSONAL_STR           = 8,
    REALMRUN_EFFECT_PATHFINDER             = 9,
    REALMRUN_EFFECT_INCOME                 = 11,
    REALMRUN_EFFECT_ENGINEERING            = 12,
    REALMRUN_EFFECT_PERSONAL_FLIGHT        = 13,
    REALMRUN_EFFECT_PERSONAL_HITS          = 14,
    REALMRUN_EFFECT_INVISIBILITY           = 16,
    REALMRUN_EFFECT_GROUP_MOVE             = 17,
    REALMRUN_EFFECT_GROUP_HITS             = 18,
    REALMRUN_EFFECT_LEARN_SPELL            = 20,
    REALMRUN_EFFECT_SUMMON_ARMY            = 22,
    REALMRUN_EFFECT_PERSONAL_RESIST        = 23,
    REALMRUN_EFFECT_ITEM_GROUP_BONUS       = 24,
    REALMRUN_EFFECT_BLESS                  = 25,
    REALMRUN_EFFECT_ENEMY_CURSE            = 26,
    REALMRUN_EFFECT_ENEMY_MOVE_PENALTY     = 27,
    REALMRUN_EFFECT_GROUP_DICE             = 28,
    REALMRUN_EFFECT_REVEAL_MAP             = 29,
    REALMRUN_EFFECT_PERSONAL_COMBAT        = 30,
    REALMRUN_EFFECT_GROUP_FLIGHT           = 31,
    REALMRUN_EFFECT_PERSONAL_STRIKE        = 32,
    REALMRUN_EFFECT_ENEMY_DISEASE          = 33,
    REALMRUN_EFFECT_TELEPORT               = 35,
    REALMRUN_EFFECT_CREATE_ITEM            = 36,
    REALMRUN_EFFECT_COMBAT_MOD_38          = 38,
    REALMRUN_EFFECT_COMBAT_MOD_39          = 39,
    REALMRUN_EFFECT_ENEMY_SLOW             = 40,
    REALMRUN_EFFECT_GROUP_DISEASE_ATTACK   = 42,
    REALMRUN_EFFECT_GROUP_LIGHTNING_ATTACK = 43,
    REALMRUN_EFFECT_PERSONAL_CRIT          = 47,
    REALMRUN_EFFECT_GROUP_SHIELD           = 48,
    REALMRUN_EFFECT_GROUP_REGEN            = 49,
    REALMRUN_EFFECT_GROUP_IMMUNE           = 50,
    REALMRUN_EFFECT_GROUP_PROT             = 51,
    REALMRUN_EFFECT_GROUP_WALLS            = 52,
    REALMRUN_EFFECT_GROUP_UNDEAD           = 53,
    REALMRUN_EFFECT_LIFE_DRAIN             = 54,
    REALMRUN_EFFECT_MANA_DRAIN             = 56,
    REALMRUN_EFFECT_BANISH_SUMMONS         = 58,
    REALMRUN_EFFECT_SHATTER_ITEM           = 59,
    REALMRUN_EFFECT_DISPEL                 = 60
} realmrun_spell_effect_code;

/* --- Effect dispatch target/scope classification (FORMATS S-M5-04 §3) -- */

typedef enum {
    REALMRUN_SPELL_SCOPE_NONE     = 0, /* Empty slot (effect_code == 0) */
    REALMRUN_SPELL_SCOPE_PERSONAL = 1, /* Caster / single unit buff */
    REALMRUN_SPELL_SCOPE_GROUP    = 2, /* Friendly stack / army group buff */
    REALMRUN_SPELL_SCOPE_ENEMY    = 3, /* Enemy stack / unit debuff */
    REALMRUN_SPELL_SCOPE_INSTANT  = 4, /* Overland instant / summon / dispel */
    REALMRUN_SPELL_SCOPE_PASSIVE  = 5  /* Non-spell hero/item passive skill */
} realmrun_spell_scope;

/* --- Corpus invariant violation bitmask (FORMATS S-M5-04 §6) ----------- */

typedef enum {
    REALMRUN_SPL_INV_OK               = 0u,
    REALMRUN_SPL_INV_ZERO_MANA        = (1u << 0), /* mana_cost == 0 */
    REALMRUN_SPL_INV_SLOT0_EMPTY      = (1u << 1), /* effects[0] empty */
    REALMRUN_SPL_INV_NON_CONTIGUOUS   = (1u << 2), /* active after empty */
    REALMRUN_SPL_INV_DIRTY_EMPTY_SLOT = (1u << 3), /* non-zero in empty slot */
    REALMRUN_SPL_INV_UNEXPECTED_PARAM2 = (1u << 4), /* param2 on non-22/29 */
    REALMRUN_SPL_INV_UNEXPECTED_REF   = (1u << 5)  /* ref_code iff code==22 */
} realmrun_spl_inv_flag;

/* --- Shared 16-byte EffectSlot and .SPL record ------------------------- */

typedef struct {
    uint16_t effect_code;
    uint16_t param1;
    uint16_t param2;
    char     ref_code[REALMRUN_EFFECT_REF_LEN + 1];
    uint8_t  raw[REALMRUN_EFFECT_SLOT_SIZE];
} realmrun_effect_slot;

typedef struct {
    char                 name[REALMRUN_SPL_NAME + 1];
    char                 description[REALMRUN_SPL_DESC + 1];
    uint16_t             mana_cost;
    realmrun_effect_slot effects[REALMRUN_SPL_EFFECT_SLOTS];
    size_t               effect_count;
    uint32_t             invariant_flags;
    uint8_t              raw[REALMRUN_SPL_SIZE];
} realmrun_spl;

/* --- Shared EffectSlot & .SPL reader API ------------------------------- */

/* Decode a single 16-byte EffectSlot (shared by .SPL, .HER, .ITM).
 * Truncates ref_code at the first NUL byte, ignoring trailing garbage. */
realmrun_err realmrun_effect_slot_decode(const uint8_t *data, size_t len,
                                         realmrun_effect_slot *out);

/* Evaluate .SPL corpus invariants (FORMATS S-M5-04 §6), returning a bitmask
 * of `realmrun_spl_inv_flag` (0 == REALMRUN_SPL_INV_OK). */
uint32_t realmrun_spl_validate_invariants(const realmrun_spl *spl);

/* Strict .SPL reader: requires len == 210 (< 210 -> REALMRUN_E_TRUNCATED,
 * > 210 -> REALMRUN_E_INVALID) and all §6 corpus invariants to hold
 * (violating records populate `out` and `out->invariant_flags` and return
 * REALMRUN_E_INVALID). */
realmrun_err realmrun_spl_read(const uint8_t *data, size_t len,
                               realmrun_spl *out);

/* Lenient .SPL reader: requires len == 210, populates `out` and records any
 * §6 anomaly bits in `out->invariant_flags` while returning REALMRUN_OK. */
realmrun_err realmrun_spl_read_lenient(const uint8_t *data, size_t len,
                                       realmrun_spl *out);

/* Raw 210-byte buffer accessor for round-trip inspection. */
const uint8_t *realmrun_spl_raw(const realmrun_spl *spl, size_t *len);

/* --- Case-insensitive stem & eddata/Spell.lst helpers ------------------ */

typedef struct {
    char   stems[REALMRUN_SPELL_LST_MAX][REALMRUN_EFFECT_REF_LEN + 1];
    size_t count;
} realmrun_spell_lst;

/* Parse CRLF/LF-delimited `eddata/Spell.lst` text into 8.3 stems. */
realmrun_err realmrun_spell_lst_parse(const char *text, size_t len,
                                      realmrun_spell_lst *out);

/* Case-insensitive 8.3 stem comparison (ignores optional .SPL/.ARM suffix). */
int realmrun_spell_stem_equals(const char *a, const char *b);

/* Case-insensitive lookup of `stem` in `lst`; returns 0-based index or -1. */
int realmrun_spell_lst_find(const realmrun_spell_lst *lst, const char *stem);

/* Build normalized relative VFS paths "SPELL/<STEM>.SPL" / "ARMY/<STEM>.ARM". */
realmrun_err realmrun_spell_build_spl_path(const char *stem,
                                           char *out_path, size_t cap);
realmrun_err realmrun_spell_build_arm_path(const char *stem,
                                           char *out_path, size_t cap);

/* --- Shared EffectSlot decoders for .ITM and .HER ---------------------- */

/* Decode the 2 EffectSlots at 0xB8..0xD7 of a parsed .ITM record. */
realmrun_err realmrun_itm_decode_effects(
    const realmrun_itm *itm,
    realmrun_effect_slot out_slots[REALMRUN_ITM_EFFECT_SLOTS]);

/* Full .HER progression & class-skill block at 0x3D2..0x4AF (§4.1). */
typedef struct {
    uint16_t             starting_ap;
    uint16_t             xp_thresholds[REALMRUN_HER_SKILL_SLOTS];
    uint16_t             ap_grants[REALMRUN_HER_SKILL_SLOTS];
    realmrun_effect_slot skills[REALMRUN_HER_SKILL_SLOTS];
    uint16_t             skill_ap_costs[REALMRUN_HER_SKILL_SLOTS];
} realmrun_her_progression;

realmrun_err realmrun_her_decode_progression(const realmrun_her *her,
                                             realmrun_her_progression *out);

/* Hero spell offer extracted from a .HER class-skill slot with
 * effect_code == 20 (FORMATS S-M5-04 §4.1). */
typedef struct {
    int      slot_index; /* 0..9 in class_skills */
    int      tier_level; /* 1..10 (slot_index + 1) */
    uint16_t ap_cost;    /* skill_ap_costs[slot_index] at 0x49C + i*2 */
    char     spl_stem[REALMRUN_EFFECT_REF_LEN + 1];
} realmrun_her_spell_offer;

/* List all learnable spells (effect_code == 20 slots) offered by `her`.
 * Validates §4.1 / §6 invariants on class-skill slots (effect_code == 20
 * requires ap_cost in 1..4, param1 == 0, param2 == 0, and non-empty ref_code;
 * ref_code is non-empty iff effect_code == 20). `out_offers` may be NULL if
 * `cap == 0` to query `out_count`. */
realmrun_err realmrun_her_list_spells(const realmrun_her *her,
                                      realmrun_her_spell_offer *out_offers,
                                      size_t cap, size_t *out_count);

/* Result of spending AP to learn a .HER class-skill slot (0..9). */
typedef struct {
    int      slot_index;
    int      is_spell;   /* 1 if effect_code == 20 (learns spl_stem), else 0 */
    uint16_t effect_code;
    uint16_t param1;
    uint16_t param2;
    uint16_t ap_spent;
    char     spl_stem[REALMRUN_EFFECT_REF_LEN + 1];
} realmrun_her_learn_result;

/* Spend `skill_ap_costs[slot_index]` from `*io_ap_pool` to learn slot
 * `slot_index` (0..9). Validates the same §4.1 / §6 slot invariants as
 * `realmrun_her_list_spells`; rejects empty/invalid slots or insufficient AP
 * with REALMRUN_E_INVALID without modifying `*io_ap_pool`. */
realmrun_err realmrun_her_learn_slot(const realmrun_her *her, int slot_index,
                                     int *io_ap_pool,
                                     realmrun_her_learn_result *out);

/* --- Effect classification, W3CP F-06 amplification & clamps ----------- */

/* Classify an EffectSlot effect_code into Personal / Group / Enemy / Instant /
 * Passive scope per FORMATS S-M5-04 §3. */
realmrun_spell_scope realmrun_spell_classify_effect(uint16_t effect_code);

/* W3CP F-06 (`codepatch.spells` / REALMRUN_CODEPATCH_F06) amplification
 * multiplier M(caster_level, effect_code) for 1-based hero level (1..10):
 *
 * - Vanilla (`cfg == NULL` or F-06 disabled):
 *   Thresholds at displayed levels 6 (x2) and 9 (x3) for all non-zero effect
 *   codes (levels 1..5 -> 1, 6..8 -> 2, 9..10 -> 3).
 * - W3CP F-06 enabled (per FORMATS S-M5-W3CP-b Q3 [P] & F-06 summary row):
 *   * General amplifiable effects: thresholds at displayed levels 3 (x2) and
 *     8 (x3) (levels 1..2 -> 1, 3..7 -> 2, 8..10 -> 3).
 *   * Hits-increase effects (effect_code 18 and 54 only, per W3CP-b Q3
 *     helper M): skip the lower threshold and amplify only at the higher
 *     threshold, displayed level 8 (levels 1..7 -> 1, 8..10 -> 2).
 *   * Summoning (effect_code 22): returns 1 at all levels per W3CP-b Q3 [P]
 *     (resolving the S-M5-04 §5.2 [R]/[B] vs [C] conflict in favour of [P]).
 *     See `realmrun_spell_amp_higher_threshold_only` for the [R]/[B] curve. */
int realmrun_spell_amp_multiplier(const realmrun_codepatch *cfg,
                                  int caster_level, uint16_t effect_code);

/* Same as `realmrun_spell_amp_multiplier`, taking 0-based hero level (0..9)
 * as written in FORMATS S-M5-W3CP-b Q3 (`caster_level = lvl_0based + 1`). */
int realmrun_spell_amp_multiplier_0based(const realmrun_codepatch *cfg,
                                         int lvl_0based, uint16_t effect_code);

/* Higher-threshold-only amplification curve (FORMATS S-M5-04 §5.2 [R]/[B]):
 * returns vanilla 1/2/3 at levels 6/9 when F-06 is off, and 1 (levels 1..7) /
 * 2 (levels 8..10) when F-06 is on. */
int realmrun_spell_amp_higher_threshold_only(const realmrun_codepatch *cfg,
                                             int caster_level);

/* Level-up active-effect rescaling helper (FORMATS S-M5-W3CP-b Q3):
 * computes `floor((old_val * M(new_caster_level)) / M(old_caster_level))`
 * using 1-based caster levels (1..10), clamped to UINT16_MAX. */
uint16_t realmrun_spell_rescale_active_value(const realmrun_codepatch *cfg,
                                             uint16_t old_val,
                                             int old_caster_level,
                                             int new_caster_level,
                                             uint16_t effect_code);

/* Rescale both scalar fields (`param1` and `param2`) of an active-effect slot
 * across a hero level transition `old_caster_level -> new_caster_level`. */
realmrun_err realmrun_spell_rescale_active_slot(const realmrun_codepatch *cfg,
                                                realmrun_effect_slot *slot,
                                                int old_caster_level,
                                                int new_caster_level);

/* Clamp helpers via rules.h and codepatch_units.h (FORMATS S-M5-04 §5.1): */
int realmrun_spell_clamp_unit_hits(const realmrun_codepatch *cfg, int hits);
int realmrun_spell_clamp_unit_strength(const realmrun_rules *rules,
                                       int strength);
int realmrun_spell_clamp_combat_delta(const realmrun_rules *rules,
                                      uint16_t effect_code, int signed_delta);

/* --- Spell cast & dispatch model --------------------------------------- */

typedef struct {
    uint16_t             effect_code;
    realmrun_spell_scope scope;
    int                  multiplier;
    uint16_t             raw_param1;
    uint16_t             raw_param2;
    uint16_t             amp_param1;
    uint16_t             amp_param2;
    int                  signed_delta;  /* Negative for enemy debuff scope */
    int                  clamped_delta; /* Clamped via rules/cfg limits */
    int                  summon_min;    /* For effect_code == 22 */
    int                  summon_max;    /* For effect_code == 22 */
    int                  summon_rolled; /* Rolled in [min, max] when rng!=NULL */
    char                 ref_code[REALMRUN_EFFECT_REF_LEN + 1];
} realmrun_spell_cast_slot;

typedef struct {
    size_t slot_index;
    int    min;
    int    max;
    int    rolled;
    char   arm_stem[REALMRUN_EFFECT_REF_LEN + 1];
} realmrun_spell_summon_entry;

typedef struct {
    uint16_t                    mana_spent;
    int                         mana_remaining;
    int                         mana_insufficient;
    int                         caster_level;
    size_t                      slot_count;
    realmrun_spell_cast_slot    slots[REALMRUN_SPL_EFFECT_SLOTS];
    size_t                      personal_count;
    size_t                      group_count;
    size_t                      enemy_count;
    size_t                      instant_count;
    /* Aggregated instant-effect outputs for caller application */
    int                         has_summon;
    size_t                      summon_count;
    realmrun_spell_summon_entry summons[REALMRUN_SPL_EFFECT_SLOTS];
    int                         summon_min;
    int                         summon_max;
    int                         summon_rolled;
    char                        summon_arm_stem[REALMRUN_EFFECT_REF_LEN + 1];
    int                         has_reveal;
    uint16_t                    reveal_radius;
    uint16_t                    reveal_ruins;
    int                         has_teleport;
    int                         has_create_item;
    int                         has_banish;
    uint16_t                    banish_range;
    int                         has_shatter;
    uint16_t                    shatter_range;
    int                         has_dispel;
    uint16_t                    dispel_range;
} realmrun_spell_cast_result;

/* Cast a parsed .SPL record:
 * 1. Verifies `*io_mana_pool >= spl->mana_cost`; if insufficient, leaves
 *    `*io_mana_pool` unchanged, sets `out->mana_insufficient = 1`, and returns
 *    REALMRUN_E_INVALID.
 * 2. Deducts `spl->mana_cost` from `*io_mana_pool`.
 * 3. Amplifies each active slot per `caster_level` and `cfg` (F-06), classifies
 *    scope (personal/group/enemy/instant), applies `rules`/`cfg` clamps, and
 *    evaluates summon count range (`param1..param2`, or fixed `param1` when
 *    `param2 == 0 || param1 == param2`, rolling via `rng` if non-NULL). */
realmrun_err realmrun_spell_cast(const realmrun_spl *spl, int *io_mana_pool,
                                 int caster_level, const realmrun_rules *rules,
                                 const realmrun_codepatch *cfg,
                                 realmrun_rng *rng,
                                 realmrun_spell_cast_result *out);

/* --- W3CP F-05 (`codepatch.spell-weighing-bug`) AI valuation ----------- */

/* Per-slot AI valuation helper (FORMATS S-M5-04 §5.2, S-M5-W3CP-b Q4):
 * When `slot->effect_code == 0`:
 * - Returns 0 when `REALMRUN_CODEPATCH_F05` is enabled in `cfg`.
 * - Returns `REALMRUN_SPELL_AI_EMPTY_VANILLA_WEIGHT` (> 0) when F-05 is off
 *   or `cfg == NULL` (reproducing the vanilla switch fallthrough bug). */
int realmrun_spell_ai_slot_weight(const realmrun_effect_slot *slot,
                                  const realmrun_codepatch *cfg);

/* Sum AI valuation across all 4 EffectSlots of `spl`. */
int realmrun_spell_ai_weight(const realmrun_spl *spl,
                             const realmrun_codepatch *cfg);

#endif /* REALMRUN_SPELL_H */
