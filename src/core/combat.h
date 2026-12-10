/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_COMBAT_H
#define REALMRUN_COMBAT_H

#include <stddef.h>
#include <stdint.h>

#include "codepatch.h" /* W3CP F-11 max-hits cap gate on the ARM adapter */
#include "error.h"
#include "records.h" /* realmrun_arm + ARM offset constants (ARM adapter) */
#include "rng.h"     /* all randomness flows through the deterministic RNG */
#include "rules.h"   /* the four [COMBAT] *Limit clamp ranges (S-M5-01) */

/* Deterministic battle resolver between an attacking and a defending stack
 * (T-M5-02b, MASTER-PLAN T-M5-02). Pure C11, no SDL, NO heap: every buffer is
 * caller-owned and fixed-size. All randomness flows through rng.h, so a given
 * seed + inputs reproduce the exact same battle on x86_64 and arm64.
 *
 * ============================= FORMULAS ARE (?) =============================
 * FORMATS.md §"Rules semantics (S-M5-01)" proves the SHAPE of combat but NOT
 * its arithmetic: it states that a battle sums additive modifiers (morale/fear,
 * leadership/chaos, fortify/siege, terrain, hero, ability) each clamped by its
 * [COMBAT] *Limit range and then by FinalBonusLimit, and that each special
 * effect rolls its own Base*Chance percent - but "how the modifiers sum, how a
 * hero's strength and the final bonus map to a hit/kill ... is not provable
 * from the .rul and is left (?) for the L3 Proton+Frontier parity runs".
 *
 * Therefore every numeric magnitude and the hit/kill rule in THIS file is a
 * NEUTRAL PLACEHOLDER, marked (?), deliberately small and obviously synthetic -
 * NOT a guessed original value (clean-room, LEGAL.md §3/§4). What is real here
 * is the ARCHITECTURE: a seedable round loop plus an ordered, pluggable
 * modifier pipeline whose per-modifier and final clamps come from the loaded
 * rules. Swap the placeholder bodies for the measured formulas at L3 parity;
 * the pipeline and the clamp wiring stay. Unit stat inputs (strength @0x9a,
 * hits @0x9c, ability/terrain tokens) are per FORMATS §"Unit stat semantics
 * (S-M1-02b)" and §"W3CP details resolved from the patch (S-M5-W3CP-b)". */

/* A 9-B sub-slot token (8 chars + NUL), the S-M1-02b string-slot convention. */
#define REALMRUN_COMBAT_TOKEN_LEN 9

/* The four ability/terrain-bonus sub-slots @0xb2 pooled per S-M1-02b. */
#define REALMRUN_COMBAT_MAX_TOKENS 4

/* (?) Max units per battling stack. Mirrors REALMRUN_STACK_MAX_UNITS (stack.h),
 * itself a placeholder convention, not a measured cap - reconcile at L3. */
#define REALMRUN_COMBAT_MAX_UNITS 8

/* CITY defence percentage per point of defender strength. */
#define REALMRUN_COMBAT_PH_CITY_DIVISOR 100

/* ARM stat-byte indices into realmrun_arm.stats[] (@0x99 base, S-M1-02b +
 * S-M5-W3CP-b): idx1 = strength @0x9a (1..9), idx2 = move @0x9b,
 * idx3 = hits @0x9c. */
#define REALMRUN_COMBAT_ARM_STRENGTH_IDX 1
#define REALMRUN_COMBAT_ARM_HITS_IDX 3

/* The ability/terrain block: 4 × 9-B sub-slots starting @0xb2 (S-M1-02b). */
#define REALMRUN_COMBAT_ARM_ABILITY_OFF 0xb2

/* One unit in a battle. strength/hits come from ARM; hits_left/alive and the
 * effect flags (poisoned/paralyzed/cursed) are the mutable battle state (reset
 * by realmrun_combat_resolve on entry). medal_rank/medal_eligible are CALLER
 * INPUTS and are never reset by the resolver (the resolver only raises
 * medal_rank when it awards a medal). Tokens are the ability/terrain sub-slots,
 * stored verbatim and matched case-insensitively (casing varies by army-set
 * author per S-M1-02b). */
typedef struct {
    char name[REALMRUN_ARM_NAME + 1]; /* display name (log/CLI); may be empty */
    int  strength;                    /* ARM @0x9a; negatives clamped to 0 */
    int  hits;                        /* ARM @0x9c max hits */
    int  hits_left;                   /* current hits in-battle (set on resolve) */
    int  is_hero;                     /* hero flag -> leadership/hero pipeline */
    int  alive;                       /* 1 while hits_left > 0 (set on resolve) */
    int  poisoned;                    /* battle state: poison landed >= once this
                                         battle (measured: permanent Str-1 per
                                         landing, applied where it lands) */
    int  paralyzed;                   /* battle state: cannot strike next round
                                         (documented local model; the ORIGINAL is
                                         the strategic Movement -3 below) */
    int  paralyzed_ever;              /* battle state: paralysis landed >= once
                                         this battle — the strategic marker the
                                         game layer folds onto the live unit as
                                         a permanent move_max -3 (measured,
                                         S-P3-COMBAT-MEASURE-GUI, edtext.tex) */
    int  cursed;                      /* battle state: curse landed >= once this
                                         battle (medal rank stripped where it
                                         lands; the blessing half is stripped on
                                         the live unit by the game layer) */
    int  poison_str_lost;             /* battle state: PERMANENT Strength this
                                         unit lost to landed Poison this battle
                                         (1 per landing, measured) — the
                                         strategic marker the game layer folds
                                         onto the live unit's strength_delta */
    int  disease_hits_lost;           /* battle state: PERMANENT Hits this unit
                                         lost to landed Disease this battle
                                         (1 per landing, measured) — the same
                                         strategic fold onto hits_delta */
    int  medal_rank;                  /* 0..4 battlefield medal rank; +1 str each (?) */
    int  medal_eligible;              /* caller gate (MedalsFor* live above core) */
    int  token_count;
    char tokens[REALMRUN_COMBAT_MAX_TOKENS][REALMRUN_COMBAT_TOKEN_LEN];
    char race[18];
    uint8_t granted_fly;
    uint8_t granted_shield;
} realmrun_combat_unit;

/* A battling stack = one side's units plus per-family stack-wide additive
 * strength deltas the caller computes (P0-WIRE-ITEMS review 2026-11-16: the
 * families must NOT pool under one scalar, or LeadershipChaosLimit would eat
 * the morale and fortify contributions; each bucket is clamped by ITS OWN
 * [COMBAT] *Limit range in the default pipeline). */
typedef struct {
    realmrun_combat_unit units[REALMRUN_COMBAT_MAX_UNITS];
    int count;
    int bonus_morale_fear;      /* morale/fear family -> MoraleFearLimit (?) */
    int bonus_leadership_chaos; /* leadership/chaos + hero family -> LeadershipChaosLimit (?) */
    int bonus_fortify_siege;    /* fortify/siege family -> FortifySiegeLimit (?) */
    int penalty_chaos;
    int penalty_fear;
    int bonus_fortify;
    int bonus_siege;
} realmrun_combat_stack;

/* The battlefield context. terrain is a terrain-bonus token (e.g. "forest");
 * an empty string means open ground with no terrain match. in_city/city_defence
 * drive the fortify-vs-siege (defender) modifier (CITY defence @160, S-M4-01d). */
typedef struct {
    char terrain[REALMRUN_COMBAT_TOKEN_LEN];
    int  in_city;
    int  city_defence;
} realmrun_combat_env;

/* Per-duel context handed to a modifier callback: the "self" unit whose bonus
 * is being computed, its foe, both stacks, which side self is on, and the
 * battlefield + loaded rules. */
typedef struct {
    const realmrun_combat_unit  *self_unit;
    const realmrun_combat_stack *self_stack;
    const realmrun_combat_unit  *foe_unit;
    const realmrun_combat_stack *foe_stack;
    int                          is_attacker; /* 1 = self is the attacker */
    const realmrun_combat_env   *env;         /* may be NULL (open field) */
    const realmrun_rules        *rules;       /* may be NULL (no clamps) */
} realmrun_combat_ctx;

struct realmrun_combat_modifier;

/* A modifier returns the signed strength delta it contributes to self_unit for
 * this duel. Return 0 when it does not apply. */
typedef long (*realmrun_combat_mod_fn)(const struct realmrun_combat_modifier *self,
                                       const realmrun_combat_ctx *ctx);

/* One entry in the ordered modifier pipeline. `clamp`, when non-NULL, is a
 * RANGE rule (a [COMBAT] *Limit) applied to THIS modifier's delta before it is
 * summed; `realmrun_rules_clamp` passes a NULL/non-range through unchanged. */
typedef struct realmrun_combat_modifier {
    const char           *name;
    realmrun_combat_mod_fn fn;
    const realmrun_rule   *clamp;
    void                  *user;
} realmrun_combat_modifier;

/* One recorded strike (FORMATS: round, attacker unit, defender unit, hit/miss,
 * hits left). `attacker_hit` = 1 means the attacker's strike landed and the
 * DEFENDER lost a hit; 0 means the attacker lost a hit instead. `loser_side` is
 * 0 for the attacking stack, 1 for the defending stack; `hits_left` is the
 * damaged unit's remaining hits after the strike. */
typedef struct {
    uint16_t round;        /* 1-based strike number */
    uint8_t  attacker_unit;/* front-unit index in the attacking stack */
    uint8_t  defender_unit;/* front-unit index in the defending stack */
    uint8_t  attacker_hit; /* 1 = defender took the hit, 0 = attacker did */
    uint8_t  loser_side;   /* 0 = attacker stack, 1 = defender stack */
    uint8_t  loser_unit;   /* index of the unit that lost a hit */
    uint8_t  hits_left;    /* loser's hits remaining after the strike */
} realmrun_combat_event;

/* Caller-provided fixed event buffer for UI replay. On overflow the resolver
 * keeps resolving but stops recording and sets `overflowed`; `count` never
 * exceeds `cap`. */
typedef struct {
    realmrun_combat_event *events;
    size_t                 cap;
    size_t                 count;
    int                    overflowed;
} realmrun_combat_log;

typedef enum {
    REALMRUN_COMBAT_ATTACKER_WINS,
    REALMRUN_COMBAT_DEFENDER_WINS,
} realmrun_combat_outcome;

typedef struct {
    realmrun_combat_outcome outcome;
    int                     attacker_survivors;
    int                     defender_survivors;
    unsigned                rounds;         /* total strikes resolved */
    int                     medals_awarded; /* medal promotions rolled post-battle (?) */
} realmrun_combat_result;

/* ----------------------------- construction ------------------------------ */

/* Zero a stack (count = 0, all family bonus buckets = 0). */
void realmrun_combat_stack_init(realmrun_combat_stack *s);

/* Build a unit from scalar fields (synthetic/test construction). hits_left is
 * set to hits and alive to (hits > 0); token_count starts at 0. */
realmrun_combat_unit realmrun_combat_unit_make(const char *name, int strength,
                                               int hits, int is_hero);

/* W3CP-aware scalar combat unit builder ("Warlords III Code Patch by trixy",
 * F-11 `hp`): when `is_hero` is non-zero, transforms `hits` via
 * `realmrun_codepatch_hero_base_hits(cfg, hits)` (`1..3 -> 3/5/7` when F-11 is
 * on; unchanged when off/NULL); then clamps `hits` into `[1, max_hits]` where
 * `max_hits = realmrun_codepatch_max_hits(cfg)` (`4` in vanilla, `7` when F-11
 * is on) if `hits > 0`. */
realmrun_combat_unit realmrun_combat_unit_make_cfg(const char *name, int strength,
                                                   int hits, int is_hero,
                                                   const realmrun_codepatch *cfg);

/* Append an ability/terrain token (truncated into the 9-B slot). No-op if the
 * unit already holds REALMRUN_COMBAT_MAX_TOKENS tokens or `tok` is NULL/empty. */
void realmrun_combat_unit_add_token(realmrun_combat_unit *u, const char *tok);

/* Case-insensitive membership test for innate tokens and granted effects. */
int realmrun_combat_unit_has_token(const realmrun_combat_unit *u, const char *tok);

/* Count the unit's ability/terrain sub-slots equal to `tok` (case-insensitive):
 * each matching slot is one ability POINT — the measured ability bodies are
 * per-point (edtext.tex ba53bfe8: Assassination "each point ... 10% chance",
 * Warding "protects against one point of Assassination"), so a unit grants a
 * stronger effect by carrying the token in more of its <=4 sub-slots. */
int realmrun_combat_unit_token_points(const realmrun_combat_unit *u, const char *tok);

/* Append `u` to stack `s`. REALMRUN_E_OVERRUN at the cap, E_INVALID on NULL. */
realmrun_err realmrun_combat_stack_add(realmrun_combat_stack *s, realmrun_combat_unit u);

/* Stable order by hero status (heroes last), base strength, then max hits.
 * Optional out_perm has room for count entries and maps new to old indices. */
void realmrun_combat_sort_w3dlr(realmrun_combat_stack *s, uint8_t *out_perm);

/* ARM adapter: read strength (@0x9a) and hits (@0x9c) plus the ≤4 ability/
 * terrain tokens (9-B sub-slots @0xb2, stopping at NUL within EACH slot and
 * never scanning across a boundary, per S-M1-02b) from a decoded ARM record.
 * `is_hero` is supplied by the caller (not an ARM field). E_INVALID on NULL or
 * a record whose raw_len is too short to hold the ability block.
 *
 * `cfg` gates W3CP F-11 (`hp`): when F-11 is active the unit's hits are clamped
 * to the raised 7-cap at this creation site (like W3CP, which rewrites creation
 * values only). A NULL cfg (or F-11 off) leaves the ARM's hits value untouched
 * -- vanilla exactly -- since realmrun's base model imposes no max-hits cap. */
realmrun_err realmrun_combat_unit_from_arm(const realmrun_arm *arm, int is_hero,
                                           const realmrun_codepatch *cfg,
                                           realmrun_combat_unit *out);

/* HER adapter ("Warlords III Code Patch by trixy", F-11 `hp`, S-M5-W3CP-b):
 * build a hero combat unit (`is_hero = 1`) from a decoded `.HER` record using
 * `raw[0xde]` (`u8 base_hits`, defaulted to 1 if 0), transformed via
 * `realmrun_codepatch_hero_base_hits(cfg, base)` (skipped when
 * `her->f11_applied` is set by `realmrun_her_read_cfg`, preventing a double
 * transform) and clamped to `realmrun_codepatch_max_hits(cfg)`. E_INVALID on
 * NULL or short `her`. */
realmrun_err realmrun_combat_unit_from_her(const realmrun_her *her, int strength,
                                           const realmrun_codepatch *cfg,
                                           realmrun_combat_unit *out);

/* --------------------------- modifier pipeline --------------------------- */

/* Fill `out` with the default ordered pipeline (terrain; fortify/siege —
 * city defence plus the stack bucket clamped ONCE by their shared family
 * band; morale/fear — the stack bucket plus the ability-vs-ability matrix
 * clamped once by their shared band; leadership/hero; medal rank) and return
 * the number written (<= cap). Each modifier's `clamp` points into
 * rules->combat (fortifysiege / leadershipchaos / morale-fear) when `rules`
 * is non-NULL, so the loaded *Limit bands apply once per family; NULL rules
 * leaves the clamps unset. The bodies are neutral placeholders (?). */
size_t realmrun_combat_default_modifiers(const realmrun_rules *rules,
                                         realmrun_combat_modifier *out, size_t cap);

/* --------------------------------- resolve ------------------------------- */

/* Resolve a battle to the destruction of one stack. Each strike the front
 * (first-alive) unit of each side duels: effective strength = base strength +
 * clamped-and-summed modifier bonus (then clamped by FinalBonusLimit when rules
 * is non-NULL). Each normal strike deals a hit. A unilateral First Strike or
 * Ambush gives its bearer one opening roll per matchup and logs a landed hit.
 *
 * `mods`/`n_mods` is the ordered pipeline; pass NULL/0 to use the built-in
 * default pipeline bound to `rules`. `env` NULL = open field; `rules` NULL =
 * no clamps (placeholder bonuses pass through). `log` may be NULL to skip
 * recording. Both stacks' hits_left/alive are RESET from hits on entry, so a
 * given seed + inputs reproduce the exact same battle.
 *
 * E_INVALID on NULL attacker/defender/rng/out_result or an empty stack. */
realmrun_err realmrun_combat_resolve(realmrun_combat_stack *attacker,
                                     realmrun_combat_stack *defender,
                                     const realmrun_combat_env *env,
                                     const realmrun_rules *rules, realmrun_rng *rng,
                                     const realmrun_combat_modifier *mods, size_t n_mods,
                                     realmrun_combat_log *log,
                                     realmrun_combat_result *out_result);

/* W3CP-aware battle resolver ("Warlords III Code Patch by trixy", F-04
 * `acid-lightning-bugs`): as realmrun_combat_resolve, and on each strike runs
 * the special-effects pipeline (`realmrun_combat_effects_default_mods` +
 * `realmrun_combat_effects_resolve`) for the striking unit against the hit
 * unit under `rules` and `cfg`. When no unit carries `"lightnin"`/`"acidrain"`
 * or `rules` is NULL / Base*Chance is 0, zero extra RNG draws occur and the
 * battle is byte-identical to `realmrun_combat_resolve`. */
realmrun_err realmrun_combat_resolve_cfg(realmrun_combat_stack *attacker,
                                         realmrun_combat_stack *defender,
                                         const realmrun_combat_env *env,
                                         const realmrun_rules *rules,
                                         const realmrun_codepatch *cfg,
                                         realmrun_rng *rng,
                                         const realmrun_combat_modifier *mods,
                                         size_t n_mods,
                                         realmrun_combat_log *log,
                                         realmrun_combat_result *out_result);

#endif
