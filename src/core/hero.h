/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_HERO_H
#define REALMRUN_HERO_H

#include "error.h"
#include "item.h"  /* realmrun_inventory - the hero's fixed item slots */
#include "rules.h" /* [HEROES] XP keys (S-M5-01) */
#include "spell.h" /* realmrun_effect_slot, .HER offsets & decoders (S-M5-04) */

/* Hero state, experience, level-up, and .HER 10-level class tables (T-M5-03 /
 * S-M5-04, MASTER-PLAN T-M5-03 / T-M5-04). Pure C11, no SDL, NO heap: a hero is
 * a fixed struct with an embedded fixed item satchel (item.h) and 10-level
 * .HER tables, so there is nothing to allocate or free.
 *
 * ========================= WHAT THE SPEC PROVES ==========================
 * 1. FORMATS.md §"Rules semantics (S-M5-01)" [HEROES] names the eight XP
 *    *award* keys below (XPForBlessing / XPFor{Easy,Average,Hard}Quest /
 *    XPForVictoryIn{City,Open} / XPForDefence / XPForSearching) - read from the
 *    loaded rules.
 * 2. FORMATS.md §"Spell file spec (S-M5-04)" §2.1 & §4.1 (plus the superseded
 *    .HER rows near lines 618-620) resolves the 1380-B .HER class tables:
 *    - 0x10f..0x24e (320 B): `char male_titles[10][32]` (levels 1..10, NUL-stopped)
 *    - 0x24f..0x26e (32 B):  zero separator
 *    - 0x26f..0x3ae (320 B): `char female_titles[10][32]` (levels 1..10, NUL-stopped)
 *    - 0x3af..0x3d1 (35 B):  zero padding
 *    - 0x3d2..0x3d3 (2 B):   `u16 starting_ap` (`(?)` - initial AP or caster-tier
 *      rating at hero creation, 3..5; exact runtime role `(?)`)
 *    - 0x3d4..0x3e7 (20 B):  `u16 xp_thresholds[10]` (8 ascending non-zero
 *      cumulative XP thresholds in [0..7] + two trailing 0s [8]==0, [9]==0)
 *    - 0x3e8..0x3fb (20 B):  `u16 ap_grants[10]` (AP awarded at each level-up,
 *      [0..8] for levels 2..10, [9]==0)
 *    - 0x3fc..0x49b (160 B): `EffectSlot class_skills[10]` (10 x 16-B EffectSlot
 *      records for levels 1..10, decoded via `realmrun_effect_slot_decode`;
 *      grants a spell iff `effect_code == 20` with `ref_code` naming `<stem>.SPL`,
 *      else a class skill)
 *    - 0x49c..0x4af (20 B):  `u16 skill_ap_costs[10]` (1..4 AP cost to purchase
 *      the corresponding `class_skills[i]` slot)
 *    - 0x4b0..0x563:         tail bytes remain `(?)`.
 *
 *When a hero is created via `realmrun_hero_init` without a bound .HER record
 * (`has_class == 0`), `realmrun_hero_level_for_xp` / `realmrun_hero_gain_xp`
 * use the synthetic fallback ladder `k_level_threshold`. When bound to a .HER
 * record (`has_class == 1`), `realmrun_hero_gain_xp` uses the hero's decoded
 * `xp_thresholds[10]`, accrues `realmrun_hero_ap_grant_for_level(h, lvl)` into
 * `h->ap` for each level gained (`old_level + 1 .. new_level`), and supports
 * purchasing class skills/spells in any order via `realmrun_hero_learn_skill_free`.
 *
 * Unknown / own-choice rules marked `(?)`:
 *  - `starting_ap` (`u16@0x3d2`, 3..5 in `.HER`, S-M5-04 §4.1 / §8.4 `(?)`):
 *    seeds `h->ap` at `.HER` creation/binding (`realmrun_hero_from_her` /
 *    `realmrun_hero_bind_her`), plus `ap_grants` for any levels `2..h->level`
 *    already reached before binding, and sets `h->ap_granted_level = h->level`
 *    so each level's `ap_grant` is awarded at most once (even if a negative XP
 *    delta temporarily lowers `h->level`).
 *  - Purchase order: the original level-up screen lets a hero buy ANY
 *    affordable unlearned slot in any order and bank unspent AP across levels.
 *    `realmrun_hero_learn_skill_free(h, tier)` implements that and is what the
 *    human `DLG_ABIL.PCX` screen and the AI use. The older
 *    `realmrun_hero_learn_skill(h, tier)` remains as a strict sequential
 *    helper (every lower non-empty tier must be learned first).
 *  - Fixed spell book capacity `REALMRUN_HERO_MAX_SPELLS` (`10`, `(?)`): one
 *    entry per `.HER` class tier so every `effect_code == 20` (`Learn Spell`)
 *    slot a class can offer fits without heap allocation.
 *  - Active `EffectSlot` amplification (`realmrun_hero_active_effects`):
 *    applies W3CP F-06 (`REALMRUN_CODEPATCH_F06`, Warlords III Code Patch by
 *    trixy) level amplification via `realmrun_spell_rescale_active_slot` /
 *    `realmrun_spell_rescale_active_value` (spell.h) to learned non-spell class
 *    skill slots (`effect_code != 0 && effect_code != 20`), using vanilla `6/9`
 *    thresholds when `cfg` is NULL or F-06 is off and W3CP `3/8` thresholds
 *    (with hits-increase `14`/`18`/`54` amplified once at level 8 per the
 *    FORMATS S-M5-04 §3 row 14 / §5.2 table — `(?)` vs S-M5-W3CP-b Q3's
 *    `{18, 54}` `.SPL` helper, which stays unchanged — and `22` unamplified)
 *    when F-06 is on.
 *
 * Savegame note (RRSV v1, savegame.h): legacy `RRSV_SEC_HEROES` (type 4)
 * persists only `name`, `xp`, `level`, and basic item fields so older saves
 * without `RRSV_SEC_HERO_STATE` load unchanged. The optional versioned
 * `RRSV_SEC_HERO_STATE` (`RRHR` v1, type 8, `REALMRUN_HERO_SAVE_VERSION = 1`)
 * persists stable `.HER` references (`has_class`, `her_id` stem, `her_index`),
 * `xp`, `level`, `ap`, `ap_granted_level`, `skill_learned[10]`,
 * `learned_skill_count`, `spellbook[10]` / `spell_count`, and full `.ITM`
 * inventory state (`has_itm`, `itm_index`, `id` stem, `effects[0..1]`,
 * `effect_count`) — never pointers. On load, class-bound heroes re-bind via
 * `realmrun_hero_rebind_her` WITHOUT re-granting AP or resetting learned
 * skills/spells, and `realmrun_hero_invariants_ok` validates all bounds,
 * `spell_count <= REALMRUN_HERO_MAX_SPELLS`, learned-slot validity, and AP accounting
 * (`ap == starting_ap + sum(ap_grants[2..ap_granted_level]) - sum(learned costs)`),
 * rejecting atomically on any mismatch or unknown `.HER` stem. */

#define REALMRUN_HERO_NAME 32

/* Number of hero levels / .HER per-level table slots (levels 1..10, S-M5-04 §4.1). */
#define REALMRUN_HERO_LEVELS 10
#define REALMRUN_HERO_MAX_LEVEL REALMRUN_HERO_LEVELS

/* (?) Fixed per-hero spell book capacity (one slot per .HER class skill tier,
 * holding up to 10 NUL-terminated 8.3 `.SPL` stems with no heap allocation). */
#define REALMRUN_HERO_MAX_SPELLS REALMRUN_HERO_LEVELS

/* .HER title-table offsets and slot width (FORMATS S-M5-04 §4.1). */
#define REALMRUN_HER_MALE_TITLES_OFF   0x10Fu
#define REALMRUN_HER_TITLE_PAD0_OFF    0x24Fu
#define REALMRUN_HER_FEMALE_TITLES_OFF 0x26Fu
#define REALMRUN_HER_TITLE_PAD1_OFF    0x3AFu
#define REALMRUN_HER_TITLE_LEN         32
#define REALMRUN_HER_PROGRESSION_END   0x4B0u /* 0x49c + 10 * 2 */

/* (?) Placeholder per-level combat bonus: each level above 1 lends this flat
 * additive strength delta. A deliberately small synthetic number, NOT a game
 * value (`0x4b0..0x563` tail bytes in .HER remain `(?)`). */
#define REALMRUN_HERO_PH_LEVEL_BONUS 1

/* The [HEROES] XP-award events, each mapping to the identically-named S-M5-01
 * key. realmrun_hero_xp_for_event reads the key's integer value from the loaded
 * rules. */
typedef enum {
    REALMRUN_HERO_XP_BLESSING,      /* XPForBlessing */
    REALMRUN_HERO_XP_EASY_QUEST,    /* XPForEasyQuest */
    REALMRUN_HERO_XP_AVERAGE_QUEST, /* XPForAverageQuest */
    REALMRUN_HERO_XP_HARD_QUEST,    /* XPForHardQuest */
    REALMRUN_HERO_XP_VICTORY_CITY,  /* XPForVictoryInCity */
    REALMRUN_HERO_XP_VICTORY_OPEN,  /* XPForVictoryInOpen */
    REALMRUN_HERO_XP_DEFENCE,       /* XPForDefence */
    REALMRUN_HERO_XP_SEARCHING,     /* XPForSearching */
} realmrun_hero_xp_event;

typedef struct {
    char                 name[REALMRUN_HERO_NAME + 1];
    long                 xp;    /* cumulative experience, never negative */
    int                  level; /* 1..REALMRUN_HERO_MAX_LEVEL, 1 at init */
    realmrun_inventory   items; /* the hero's fixed item slots */
    /* .HER 10-level tables (FORMATS S-M5-04 §4.1, 0x10f..0x4af): */
    int                  has_class; /* 1 when populated from a .HER record */
    char                 her_id[REALMRUN_HER_ID + 1]; /* stable .HER stem (@0xc0, or class_name fallback) */
    int                  her_index; /* .HER catalog index (>= 0 when indexed, -1 when stem-only/unbound) */
    char                 male_titles[REALMRUN_HERO_LEVELS][REALMRUN_HER_TITLE_LEN + 1];
    char                 female_titles[REALMRUN_HERO_LEVELS][REALMRUN_HER_TITLE_LEN + 1];
    uint16_t             starting_ap; /* @0x3d2 initial AP / caster-tier rating (?) */
    uint16_t             xp_thresholds[REALMRUN_HERO_LEVELS];  /* @0x3d4 u16[10] */
    uint16_t             ap_grants[REALMRUN_HERO_LEVELS];      /* @0x3e8 u16[10] */
    realmrun_effect_slot class_skills[REALMRUN_HERO_LEVELS];   /* @0x3fc EffectSlot[10] */
    uint16_t             skill_ap_costs[REALMRUN_HERO_LEVELS]; /* @0x49c u16[10] */
    /* Per-hero AP pool, learned skill tiers, and spell book (T-M5-03 / T-M5-04): */
    int                  ap; /* current unspent AP pool (?): starting_ap + level-up grants - spent */
    int                  ap_granted_level; /* high-water level (1..10) whose ap_grant was awarded */
    uint8_t              skill_learned[REALMRUN_HERO_LEVELS]; /* 1 if tier 1..10 (idx 0..9) learned */
    size_t               learned_skill_count; /* count of learned tiers, 0..REALMRUN_HERO_LEVELS */
    char                 spellbook[REALMRUN_HERO_MAX_SPELLS][REALMRUN_EFFECT_REF_LEN + 1];
    size_t               spell_count; /* learned .SPL stems in spellbook, 0..REALMRUN_HERO_MAX_SPELLS */
} realmrun_hero;

/* ------------------------------ construction ----------------------------- */

/* Initialise a hero: name (truncated into the slot; NULL = empty), xp 0, level
 * 1, empty item satchel, zeroed .HER class tables (`has_class == 0`). No-op on
 * NULL. */
void realmrun_hero_init(realmrun_hero *h, const char *name);

/* Set the built-in class tables and identity, preserving runtime progression. */
void realmrun_hero_set_synthetic_class(realmrun_hero *h);

/* Bind the 10-level .HER tables (@0x10f male titles, @0x26f female titles,
 * @0x3d2 starting_ap `(?),` @0x3d4 xp_thresholds[10], @0x3e8 ap_grants[10],
 * @0x3fc class_skills[10] via the shared EffectSlot decoder in spell.h, and
 * @0x49c skill_ap_costs[10]) from a parsed `realmrun_her` into `h`, setting
 * `h->has_class = 1`. Preserves `h->xp`, `h->items`, and any non-empty
 * `h->name` (falling back to `her->class_name` when `h->name[0] == '\0'`), and
 * recomputes `h->level` from the bound `xp_thresholds` and current `h->xp`
 * without reporting a level-up (also used to re-bind .HER class tables after
 * `realmrun_savegame_load`). Bounds-checks every offset against `her->raw_len`
 * (returns REALMRUN_E_TRUNCATED if `< 0x4b0`, REALMRUN_E_INVALID if
 * `> REALMRUN_HER_SIZE` or on NULL, leaving `*h` unchanged on error). */
realmrun_err realmrun_hero_bind_her(realmrun_hero *h, const realmrun_her *her);

/* Initialise `out` from a decoded .HER record (`name` = `her->class_name`,
 * `xp = 0`, `level = 1`, empty satchel) and populate its 10-level .HER tables
 * via `realmrun_hero_bind_her`. */
realmrun_err realmrun_hero_from_her(const realmrun_her *her, realmrun_hero *out);

/* Read a raw 1380-B .HER buffer and decode it directly into `out`.
 * Returns REALMRUN_E_TRUNCATED if `len < 1380`, REALMRUN_E_INVALID if
 * `len > 1380` or on NULL arguments. */
realmrun_err realmrun_hero_read_her(const uint8_t *data, size_t len, realmrun_hero *out);

/* Bind `h` to `her_records[her_index]` (`0 <= her_index < her_count`), setting
 * `h->her_index = her_index` and `h->her_id` via `realmrun_hero_bind_her`.
 * Returns REALMRUN_E_INVALID on NULL or out-of-range `her_index` (leaving `*h`
 * unchanged). */
realmrun_err realmrun_hero_bind_her_index(realmrun_hero *h,
                                          const realmrun_her *her_records,
                                          size_t her_count, int her_index);

/* Savegame-load re-bind path: populate the 10-level .HER class tables (`titles`,
 * `starting_ap`, `xp_thresholds`, `ap_grants`, `class_skills`, `skill_ap_costs`,
 * `has_class = 1`) from `her` into `h` WITHOUT mutating `h->name` or `h->her_id`
 * and WITHOUT re-granting AP or resetting `h->ap`, `h->ap_granted_level`,
 * `h->skill_learned`, `h->learned_skill_count`, `h->spellbook`, or
 * `h->spell_count`, requiring `h->her_id` to match `her` and validating all
 * invariants on the rebound hero (`realmrun_hero_invariants_ok`). Atomic:
 * leaves `*h` unchanged and returns REALMRUN_E_TRUNCATED / REALMRUN_E_INVALID
 * if `her` is truncated/invalid or if any hero invariant fails against `her`. */
realmrun_err realmrun_hero_rebind_her(realmrun_hero *h, const realmrun_her *her);

/* Invariant checker for `h`: returns 1 if all bounds, NUL-terminations,
 * XP-to-level correspondence, `ap_granted_level` range (`level..10`),
 * `learned_skill_count` / tier-order / learnable-slot rules, `spell_count <=
 * REALMRUN_HERO_MAX_SPELLS` / 8.3 spellbook stem rules, AP accounting
 * (`ap == starting_ap + sum(ap_grants[2..ap_granted_level]) - sum(learned costs)`),
 * and `realmrun_inventory_invariants_ok(&h->items)` hold; 0 otherwise. */
int realmrun_hero_invariants_ok(const realmrun_hero *h);

/* ----------------------- per-level class accessors ----------------------- */

/* Borrowed pointer to the hero's class skill/spell EffectSlot for 1-based
 * `level` (1..10, mapping to `class_skills[level - 1]`). When `out_ap_cost` is
 * non-NULL, `*out_ap_cost` receives `skill_ap_costs[level - 1]`. Returns NULL
 * if `h` is NULL or `level` is outside 1..10 (setting `*out_ap_cost = 0` when
 * non-NULL). A slot grants a spell iff `slot->effect_code == 20`
 * (`REALMRUN_EFFECT_LEARN_SPELL`) with `slot->ref_code` naming `<stem>.SPL`;
 * `slot->effect_code == 0` marks an empty slot. */
const realmrun_effect_slot *realmrun_hero_skill_for_level(const realmrun_hero *h,
                                                          int level,
                                                          uint16_t *out_ap_cost);

/* Level-up AP grant for 1-based `level`: returns `ap_grants[level - 2]` for
 * levels 2..10 (S-M5-04 §4.1: `ap_grants[0..8]` are the level-up grants for
 * levels 2..10 and `ap_grants[9] == 0`), and 0 for level 1 (`starting_ap`
 * stays separate on `h->starting_ap`) or if `h` is NULL / `level` is outside
 * 2..10. */
uint16_t realmrun_hero_ap_grant_for_level(const realmrun_hero *h, int level);

/* Rank title for 1-based `level` (1..10): `female != 0` selects
 * `female_titles[level - 1]`, else `male_titles[level - 1]`. Returns NULL if
 * `h` is NULL or `level` is outside 1..10. */
const char *realmrun_hero_title_for_level(const realmrun_hero *h, int level, int female);

/* ------------------------------ experience ------------------------------- */

/* The XP award for `event`, read from the loaded rules' [HEROES] key. Returns 0
 * when `rules` is NULL or the key is MISSING (its neutral placeholder) - never
 * a guessed value. */
long realmrun_hero_xp_for_event(const realmrun_rules *rules, realmrun_hero_xp_event event);

/* The hero level a given cumulative XP maps to, against the synthetic fallback
 * threshold table (used when `has_class == 0`): the highest level whose
 * threshold is <= `xp`, clamped to [1, REALMRUN_HERO_MAX_LEVEL]. */
int realmrun_hero_level_for_xp(long xp);

/* The hero level a given cumulative XP maps to against a .HER `u16[10]`
 * `xp_thresholds` table (S-M5-04 §4.1: `xp_thresholds[i]` is the cumulative XP
 * threshold for level `i + 2`, stopping at the first trailing 0 entry).
 * Clamped to [1, REALMRUN_HERO_MAX_LEVEL]. Returns 1 if `xp_thresholds` is NULL
 * or `xp <= 0`. */
int realmrun_hero_level_for_her_xp(const uint16_t xp_thresholds[REALMRUN_HERO_LEVELS],
                                   long xp);

/* Add `amount` XP (negative amounts clamped so xp never drops below 0) and
 * recompute the level (via `xp_thresholds` when `h->has_class` is set, else
 * `realmrun_hero_level_for_xp`). When `h->has_class` is set and the hero
 * reaches levels above `h->ap_granted_level`, accrues
 * `realmrun_hero_ap_grant_for_level(h, lvl)` into `h->ap` for each newly
 * granted level (`max(old_level, ap_granted_level) + 1 .. new_level`) and
 * advances `h->ap_granted_level` so each level's `ap_grant` is awarded at most
 * once even after negative `amount` calls. Returns the number of levels gained
 * relative to `old_level` (0 if none, never negative). No-op returning 0 on
 * NULL. */
int realmrun_hero_gain_xp(realmrun_hero *h, long amount);

/* Convenience: award the XP for `event` from `rules`, then gain it. Returns the
 * number of levels gained. */
int realmrun_hero_award(realmrun_hero *h, const realmrun_rules *rules,
                        realmrun_hero_xp_event event);

/* -------------- skill purchase, spell book & active effects -------------- */

/* Current unspent AP pool on `h` (0 if `h` is NULL or `has_class == 0`). */
int realmrun_hero_ap(const realmrun_hero *h);

/* Purchase 1-based class skill `tier` (`1..REALMRUN_HERO_LEVELS`, mapping to
 * `class_skills[tier - 1]` and `skill_ap_costs[tier - 1]`).
 *
 * Validation (leaves `*h` unchanged on any error):
 *  - `h != NULL` and `h->has_class != 0` (else REALMRUN_E_INVALID);
 *  - `tier` in `1..REALMRUN_HERO_LEVELS` and `class_skills[tier - 1]` is an
 *    active valid slot (`effect_code != 0`, cost in `1..4`, `param1 == 0 &&
 *    param2 == 0` with a valid 8.3 `.SPL` stem in `ref_code` when
 *    `effect_code == 20`, and empty `ref_code` when `effect_code != 20`; else
 *    REALMRUN_E_INVALID);
 *  - `tier` has not already been learned (else REALMRUN_E_INVALID);
 *  - `(?)` tier order: every lower non-empty tier (`1 .. tier - 1` with
 *    `effect_code != 0`) has already been learned (else REALMRUN_E_INVALID);
 *  - `h->ap >= skill_ap_costs[tier - 1]` (else REALMRUN_E_INVALID);
 *  - for Learn Spell slots (`effect_code == 20` / `REALMRUN_EFFECT_LEARN_SPELL`),
 *    adds `ref_code` to `h->spellbook` if not already known case-insensitively
 *    (returning REALMRUN_E_OVERRUN only if a new slot is needed and the spell
 *    book is already at `REALMRUN_HERO_MAX_SPELLS` capacity).
 *
 * On success, deducts `skill_ap_costs[tier - 1]` from `h->ap`, marks `tier`
 * learned, and returns REALMRUN_OK. */
realmrun_err realmrun_hero_learn_skill(realmrun_hero *h, int tier);

/* Same validation, AP deduction, and spellbook insertion as
 * `realmrun_hero_learn_skill`, EXCEPT without requiring lower tiers
 * (`1 .. tier - 1`) to be learned first — matching original Warlords III
 * `DLG_ABIL.PCX` level-up behaviour where a hero may spend AP on ANY
 * affordable unlearned skill or spell in their 10-slot `.HER` table (or save
 * AP across levels for higher-cost slots). */
realmrun_err realmrun_hero_learn_skill_free(realmrun_hero *h, int tier);

/* 1 if 1-based `tier` (`1..REALMRUN_HERO_LEVELS`) has been learned on `h`,
 * 0 otherwise (including NULL, `has_class == 0`, or out-of-range `tier`). */
int realmrun_hero_skill_learned(const realmrun_hero *h, int tier);

/* Copy the un-amplified `class_skills` EffectSlots for all learned tiers
 * (in ascending tier order 1..10) into `out_slots` (up to `cap` entries when
 * `out_slots` is non-NULL; pass NULL and `cap == 0` to query the count only).
 * Returns the total number of learned tiers (0..REALMRUN_HERO_LEVELS, or 0 if
 * `h` is NULL or `has_class == 0`). */
size_t realmrun_hero_learned_skills(const realmrun_hero *h,
                                    realmrun_effect_slot *out_slots, size_t cap);

/* Number of learned spells in `h->spellbook` (0..REALMRUN_HERO_MAX_SPELLS, or
 * 0 if `h` is NULL or `has_class == 0`). */
size_t realmrun_hero_spell_count(const realmrun_hero *h);

/* Borrowed pointer to the `index`-th learned `.SPL` stem (`0..spell_count - 1`)
 * in `h->spellbook`, or NULL if `h` is NULL, `has_class == 0`, or `index` is
 * out of range. */
const char *realmrun_hero_spell_at(const realmrun_hero *h, size_t index);

/* 1 if `stem` matches any learned spell in `h->spellbook` case-insensitively
 * (via `realmrun_spell_stem_equals`, accepting an optional `.SPL` suffix),
 * 0 otherwise. */
int realmrun_hero_knows_spell(const realmrun_hero *h, const char *stem);

/* Copy borrowed pointers to the learned `.SPL` stems in `h->spellbook` (in
 * learn order) into `out_stems` (up to `cap` entries when `out_stems` is
 * non-NULL; pass NULL and `cap == 0` to query the count only). Returns the
 * total number of learned spells (0..REALMRUN_HERO_MAX_SPELLS, or 0 if `h` is
 * NULL or `has_class == 0`). */
size_t realmrun_hero_learned_spells(const realmrun_hero *h,
                                    const char **out_stems, size_t cap);

/* Copy the hero's active learned non-spell class skill EffectSlots
 * (`effect_code != 0 && effect_code != REALMRUN_EFFECT_LEARN_SPELL`, in
 * ascending tier order 1..10) into `out_slots` (up to `cap` entries when
 * `out_slots` is non-NULL; pass NULL and `cap == 0` to query the count only),
 * with W3CP F-06 (`REALMRUN_CODEPATCH_F06`, Warlords III Code Patch by trixy)
 * level amplification applied for `h->level` via
 * `realmrun_spell_rescale_active_slot` / `realmrun_spell_rescale_active_value`:
 *  - when `cfg` is NULL or F-06 is disabled: vanilla thresholds at levels 6
 *    (`x2`) and 9 (`x3`) for all active effects;
 *  - when F-06 is enabled: W3CP thresholds at levels 3 (`x2`) and 8 (`x3`) for
 *    general effects, single amplification at level 8 (`x2`) for hits-increase
 *    effects (`14` per FORMATS S-M5-04 §3 row 14 / §5.2 table `(?)`, plus `18`
 *    and `54`), and `x1` at all levels for summoning (`22`).
 * Returns the total number of active learned skill EffectSlots
 * (0..REALMRUN_HERO_LEVELS, or 0 if `h` is NULL or `has_class == 0`). */
size_t realmrun_hero_active_effects(const realmrun_hero *h,
                                    const realmrun_codepatch *cfg,
                                    realmrun_effect_slot *out_slots, size_t cap);

/* -------------------------- combat bonus hook ---------------------------- */

/* The hero's additive combat contribution: the `(?)` per-level bonus plus the
 * sum of its equipped items' `combat_bonus`. Designed to be summed into a
 * battling stack's `bonus_leadership_chaos` bucket (combat.h), which the
 * default leadership/hero modifier adds into the duel under its OWN
 * LeadershipChaosLimit band - so the hook plugs into the existing modifier
 * pipeline ADDITIVELY without changing combat.c. 0 for a NULL hero. */
long realmrun_hero_combat_bonus(const realmrun_hero *h);

/* -------------- versioned binary save/load codec (RRHR v1) --------------- */

#define REALMRUN_HERO_SAVE_VERSION    1
#define REALMRUN_HERO_SAVE_MAX_HEROES 256

/* RRHR v1 wire layout constants (docs/SAVEGAME.md §HERO_STATE): */
#define REALMRUN_HERO_SAVE_HDR_SIZE              8u
#define REALMRUN_HERO_SAVE_ITEMS_OFF             194u
#define REALMRUN_HERO_SAVE_ITEM_SIZE             100u
#define REALMRUN_HERO_SAVE_REC_SIZE \
    (REALMRUN_HERO_SAVE_ITEMS_OFF + \
     (size_t)REALMRUN_ITEM_SLOTS * REALMRUN_HERO_SAVE_ITEM_SIZE)
#define REALMRUN_HERO_SAVE_ITEM_OCCUPIED_OFF     0u
#define REALMRUN_HERO_SAVE_ITEM_HAS_ITM_OFF      1u
#define REALMRUN_HERO_SAVE_ITEM_EFFECT_COUNT_OFF 2u
#define REALMRUN_HERO_SAVE_ITEM_RESERVED_OFF     3u
#define REALMRUN_HERO_SAVE_ITEM_ITM_INDEX_OFF    4u
#define REALMRUN_HERO_SAVE_ITEM_NAME_OFF         8u
#define REALMRUN_HERO_SAVE_ITEM_ID_OFF           41u
#define REALMRUN_HERO_SAVE_ITEM_VALUE_OFF        58u
#define REALMRUN_HERO_SAVE_ITEM_COMBAT_BONUS_OFF 60u
#define REALMRUN_HERO_SAVE_ITEM_EFFECTS_OFF      68u

/* Exact byte size of the `RRHR` v1 payload for `count` heroes (`0..256`), or 0
 * if `count` is out of range, `count > 0 && !heroes`, or any hero fails
 * `realmrun_hero_invariants_ok`. */
size_t realmrun_heroes_save_size(const realmrun_hero *heroes, int count);

/* Serialise `heroes[0..count-1]` into `buf[0..cap)` as an `RRHR` v1 section
 * payload (never storing pointers; `.HER` and `.ITM` bindings are stored by
 * stable stem/index). Returns the number of bytes written, or 0 on invalid
 * arguments / invariant failure / `cap < realmrun_heroes_save_size`. */
size_t realmrun_heroes_save(const realmrun_hero *heroes, int count,
                            uint8_t *buf, size_t cap);

/* Deserialise an `RRHR` v1 payload from `buf[0..len)`, re-bind `.HER` class
 * tables from `her_records[0..her_count-1]` via `realmrun_hero_rebind_her`
 * (WITHOUT re-granting AP or resetting learned skills/spells) and `.ITM` slots
 * from `itm_records[0..itm_count-1]` via `realmrun_item_bind_itm` (when
 * supplied), and validate all invariants (`realmrun_hero_invariants_ok`).
 *
 * Unknown `.HER` stem handling: if a saved hero has `has_class == 1` and its
 * `.HER` reference (`her_index` or `her_id` stem) is out of range, mismatches
 * the catalog entry at `her_index`, or names a stem not found in `her_records`
 * (including when `her_records == NULL`), the load is rejected atomically with
 * `REALMRUN_E_INVALID` and no destination (`out_heroes`, `*out_count`) is
 * modified. Returns `REALMRUN_E_OVERRUN` if `count > hero_cap` (or `count > 0`
 * with `out_heroes == NULL`). */
realmrun_err realmrun_heroes_validate(const uint8_t *buf, size_t len,
                                      const realmrun_her *her_records, size_t her_count,
                                      const realmrun_itm *itm_records, size_t itm_count,
                                      int has_dst_buf, int hero_cap);

realmrun_err realmrun_heroes_load(const uint8_t *buf, size_t len,
                                  const realmrun_her *her_records, size_t her_count,
                                  const realmrun_itm *itm_records, size_t itm_count,
                                  realmrun_hero *out_heroes, int hero_cap,
                                  int *out_count);

#endif
