/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_COMBAT_EFFECTS_H
#define REALMRUN_COMBAT_EFFECTS_H

#include <stddef.h>

#include "codepatch.h" /* the F-04 `acid-lightning-bugs` switch */
#include "combat.h"    /* realmrun_combat_unit + the case-insensitive token test */
#include "error.h"
#include "rng.h"   /* every effect roll flows through the deterministic RNG */
#include "rules.h" /* BaseLightningChance / BaseAcidChance (S-M5-01 [COMBAT]) */

/* W3CP F-04 (`acid-lightning-bugs`) combat special effects — Lightning, Acid
 * Rain and Lightning Warding — as callbacks over the combat-modifier pipeline
 * pattern established by combat.{c,h} (BACKLOG 12d, T-M5-05 slice; permission
 * docs/legal/trixy-W3CP-permission-2026-10-30.md). Pure C11, no SDL, no heap;
 * every roll flows through rng.h so a seed + inputs reproduce the exchange on
 * x86_64 and arm64.
 *
 * ========================= THE F-04 RULE IS (?) ===========================
 * FORMATS §"Rules semantics (S-M5-01)" states what F-04 changes but NOT the
 * exact arithmetic. Vanilla has two bugs: (1) an army hit by Acid Rain does not
 * strike back with its own Lightning, and (2) an attacker's Lightning ignores
 * the defender's Lightning Warding. F-04 makes both behave "as the manual
 * describes" — acid-hit army still retaliates; Warding blocks the attacker's
 * Lightning — but the spec marks the precise retaliation/Warding interaction
 * "manual wording → S-M5-01 (?)" and leaves it open (manual / trixy /
 * observation). This module therefore implements ONE documented choice,
 * isolated in the single callback `eff_acid_lightning` in combat_effects.c, and
 * logs the open question in docs/research/HANDOFF-LOG.md. The chances are the
 * real S-M5-01 keys; the hit magnitudes (one hit per landed effect) are neutral
 * placeholders (?) in the spirit of combat.{c,h}, never a guessed original. */

/* Representative ability tokens (?). FORMATS S-M1-02b proves ability/terrain
 * tokens are 9-B sub-slots (≤8 chars + NUL), case-folded, "key-like", but does
 * NOT pin the exact stored strings for these effects — so, like combat.c's
 * `"fly"` placeholder, these are the spec's effect NAMES used as representative
 * keys, slot-fitted to ≤8 chars.
 *
 * P3-COMBAT-MEASURE (2026-11-17): the 206 shipped .ARM sub-slots carry NO
 * effect token at all (terrain + `Fly` + `None` only — see combat.c), so these
 * constants are INTERNAL identifiers for the effect-code wiring (game.c
 * attaches spell 31 as "fly"; hero/item effect-code attachment runs in
 * game.c:apply_combat_effect_slot),
 * never strings read from shipped data. Keep them stable as API keys; the L3
 * GUI slice must measure the original's magnitudes, not these names. */
#define REALMRUN_COMBAT_EFFECT_LIGHTNING "lightnin" /* "Lightning" (slot-truncated) */
#define REALMRUN_COMBAT_EFFECT_ACID      "acidrain" /* "Acid Rain" */
#define REALMRUN_COMBAT_EFFECT_WARDING   "warding"  /* "Lightning Warding" */
#define REALMRUN_COMBAT_EFFECT_POISON    "poison"   /* "Poison" */
#define REALMRUN_COMBAT_EFFECT_DISEASE   "disease"  /* "Disease" */
#define REALMRUN_COMBAT_EFFECT_PARALYZE  "paralyza" /* "Paralyzation" (8-char slot truncation) */
#define REALMRUN_COMBAT_EFFECT_CURSE     "curse"    /* "Curse" */
#define REALMRUN_COMBAT_EFFECT_ASSASSIN  "assassin" /* "Assassination" (slot-truncated) */
#define REALMRUN_COMBAT_EFFECT_AMBUSH    "ambush"
#define REALMRUN_COMBAT_EFFECT_FIRSTSTR  "firststr"
#define REALMRUN_COMBAT_EFFECT_SLAYER    "slayer"
#define REALMRUN_COMBAT_EFFECT_SLAY_DRAGON  "slay_drg"
#define REALMRUN_COMBAT_EFFECT_SLAY_MONSTER "slay_mon"
#define REALMRUN_COMBAT_EFFECT_SLAY_EVIL    "slay_evl"
#define REALMRUN_COMBAT_EFFECT_SLAY_HUMAN   "slay_hum"
#define REALMRUN_COMBAT_EFFECT_SLAY_ELF     "slay_elf"
#define REALMRUN_COMBAT_EFFECT_IMMUNE    "immune"
#define REALMRUN_COMBAT_EFFECT_RESIST    "resist"
#define REALMRUN_COMBAT_EFFECT_SHIELD    "shield"
#define REALMRUN_COMBAT_EFFECT_REGEN     "regen"
#define REALMRUN_COMBAT_EFFECT_DRAIN     "drain"

/* The outcome of one strike's special-effect exchange. `*_rolled` records that
 * an ability was present and its Base*Chance roll succeeded; `*_landed` that the
 * effect actually dealt a hit (a landed effect may still be warded away);
 * `*_warded` that Lightning Warding blocked it (F-04 only). `target_hits` /
 * `striker_hits` are the hits dealt to each side (one per landed effect, the
 * neutral (?) magnitude), ready for the caller to subtract from hits_left.
 *
 * P2-COMBAT-ABILITIES status effects: `poison_landed` / `paralysis_landed` /
 * `curse_landed` set the corresponding battle flag on the target, and
 * `disease_landed` / `disease_hits` carry the one-off hit loss (measured:
 * "dropping their Hits by 1", S-P3-COMBAT-MEASURE-GUI) — the resolver
 * (combat.c) owns the mutable units and applies these; this module stays pure
 * per strike. `assassinated` marks a successful Assassination roll against
 * ANY target (measured: "killing an army outright"; its `target_hits` is
 * the target's remaining hits, i.e. an instant kill) — the roll chance is
 * max(0, striker Assassination points - target Warding points) x
 * BaseAssassinationChance: the measured 1:1 Warding-vs-Assassination pairing
 * (each matching ability sub-slot is one point,
 * realmrun_combat_unit_token_points; original vanilla behaviour, NOT gated on
 * the F-04 switch). */
typedef struct {
    int lightning_rolled;  /* striker Lightning present and rolled true */
    int lightning_landed;  /* ... and reached the target (not warded) */
    int lightning_warded;  /* ... blocked by the target's Warding (F-04) */
    int acid_landed;       /* striker Acid Rain present and rolled true */
    int retaliation_rolled;/* acid-hit target's strike-back Lightning rolled true */
    int retaliation_landed;/* ... and reached the striker (not warded) */
    int retaliation_warded;/* ... blocked by the striker's Warding (F-04) */
    int poison_landed;     /* striker Poison rolled true -> target poisoned */
    int disease_landed;    /* striker Disease rolled true -> target weakened */
    int disease_hits;      /* measured: HITS the target loses ("dropping
                              their Hits by 1", S-P3-COMBAT-MEASURE-GUI) */
    int paralysis_landed;  /* striker Paralyzation rolled true -> target frozen */
    int curse_landed;      /* striker Curse rolled true -> target loses a medal
                              rank (measured: "removing a medal & blessing") */
    int assassinated;      /* striker Assassination killed the target outright
                              (measured: ANY army, not heroes only) */
    int target_hits;       /* hits dealt to the target (Lightning + Acid + kill) */
    int striker_hits;      /* hits dealt back to the striker (retaliation) */
} realmrun_combat_effect_result;

/* Per-strike context: `striker` is the unit landing the blow, `target` the unit
 * struck. `rules` supplies BaseLightningChance / BaseAcidChance (NULL => every
 * chance is 0). `fix_on` is the resolved F-04 gate (set by the resolver before
 * the callbacks run); a callback reads it rather than the raw cfg. */
typedef struct {
    const realmrun_combat_unit *striker;
    const realmrun_combat_unit *target;
    const realmrun_rules       *rules;
    int                         fix_on;
    realmrun_rng               *rng;
} realmrun_combat_effect_ctx;

struct realmrun_combat_effect_mod;

/* An effect callback folds its contribution into the shared result accumulator
 * `acc` (effects are ordered and data-dependent — retaliation needs the acid
 * result — so they share one accumulator rather than each returning a delta). */
typedef void (*realmrun_combat_effect_fn)(const struct realmrun_combat_effect_mod *self,
                                          const realmrun_combat_effect_ctx *ctx,
                                          realmrun_combat_effect_result *acc);

typedef struct realmrun_combat_effect_mod {
    const char               *name;
    realmrun_combat_effect_fn fn;
    void                     *user;
} realmrun_combat_effect_mod;

/* Resolve the F-04 gate: 1 iff `cp` is non-NULL AND fix F-04 is active (master
 * `codepatch_fixes` on AND its `acid-lightning-bugs` group on). A NULL cfg is
 * vanilla exactly, matching `codepatch_fixes=off`. */
int realmrun_combat_effects_fix_on(const realmrun_codepatch *cp);

/* P3-EFFECT-TOKEN-ATTACH: map a shared EffectSlot effect_code (spell.h's
 * realmrun_spell_effect_code, the unified .SPL/.HER/.ITM vocabulary) onto the
 * internal combat-effect ability token above whose special effect the code
 * carries, or return NULL when the code is not mapped via this lookup table
 * (stat bonuses, movement, summons, as well as codes 15/23/32/44..51/54
 * dispatched directly by game.c:apply_combat_effect_slot).
 * When a
 * token is returned, `*group` (NULL allowed) is set to 1 for stack-wide codes
 * (attach to every unit of the bearer's combat stack) and 0 for bearer-only
 * codes (attach to the carrying unit alone); one matching EffectSlot attaches
 * the token once, i.e. exactly ONE ability point
 * (realmrun_combat_unit_token_points).
 *
 * Mapping basis (P3-EFFECT-CODE-CENSUS, 2026-11-17: name<->code census over
 * the owner Frontier install copy's ITEMS .ITM, SPELL .SPL and HERO .HER
 * corpora
 * and the edtext.tex ability strings; see combat_effects.c table comment for
 * the per-row evidence — every row below is census-measured, superseding the
 * earlier documented-choice readings of the FORMATS table):
 *   26 -> "poison"   (bearer) — Evil Eye slot order + Gauntlet of Death.
 *   27 -> "disease"  (bearer) — Evil Eye slot order.
 *   28 -> "assassin" (bearer) — Wrath of Kali set + Thief .HER [28/7].
 *   33 -> "curse"    (bearer) — Evil Eye slot order.
 *   40 -> "paralyza" (bearer) — Evil Eye slot order.
 *   42 -> "acidrain" (group)  — Chaos Seed "+1 Acid (group)" (the old
 *       disease reading of this row is corrected by the census).
 *   43 -> "lightnin" (group)  — Chain Lightning / Storm Song "(group)".
 *   52 -> "warding"  (group)  — Song of Life / Fortifying Ward "+1 Warding",
 *       Warding Helm .ITM (the old "+param1 ward stat" reading corrected).
 *   Group flags follow the edtext.tex display variants: group entries ship
 *   for exactly View/Move/Hits/Warding/Lightning/Acid, never for the five
 *   personal status abilities.
 *   This function maps only codes 26/27/28/33/40/42/43/52. It intentionally
 *   returns NULL for 15 ("ambush"), 23 ("resist"), 32 ("firststr"),
 *   race slayer codes 44..51, and 54 ("drain"). These are dispatched
 *   separately by game.c:apply_combat_effect_slot.
 *   Codes 38/39 stay unmapped (?) single-source (Darksword "venom",
 *   vanilla Storm Song's pre-Frontier lightning carrier). The spell.h enum
 *   constant names (ENEMY_CURSE etc.) are legacy pre-census labels. */
const char *realmrun_combat_effect_token_for_code(uint16_t effect_code, int *group);

/* Fill `out` with the default effect pipeline and return the count written
 * (<= cap). Three callbacks: `acid-lightning` (W3CP F-04: Lightning, Acid Rain,
 * Warding, retaliation), `status-effects` (P2-COMBAT-ABILITIES: Poison,
 * Disease, Paralyzation, Curse) and `assassination` (instant kill of ANY
 * army, Warding 1:1). Rolls
 * draw in a fixed order (poison, disease, paralysis, curse after the F-04
 * exchange; assassination last), each only when its ability is present. */
size_t realmrun_combat_effects_default_mods(realmrun_combat_effect_mod *out, size_t cap);

/* Resolve the special-effect exchange for a single strike of `striker` against
 * `target`, running the ordered `mods`/`n_mods` pipeline (pass NULL/0 for the
 * default pipeline). `cp` NULL or F-04 off => vanilla behaviour exactly; `rules`
 * NULL => every Base*Chance is 0. `*out` is zeroed on entry. All randomness is
 * drawn from `rng` in a fixed order, so a seed + inputs reproduce the exchange.
 * E_INVALID on NULL striker/target/rng/out. */
realmrun_err realmrun_combat_effects_resolve(const realmrun_combat_unit *striker,
                                             const realmrun_combat_unit *target,
                                             const realmrun_rules *rules,
                                             const realmrun_codepatch *cp, realmrun_rng *rng,
                                             const realmrun_combat_effect_mod *mods, size_t n_mods,
                                             realmrun_combat_effect_result *out);

#endif
