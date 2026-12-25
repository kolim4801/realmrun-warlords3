/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "combat_effects.h"

#include <string.h>

#include "spell.h" /* realmrun_spell_effect_code: the unified code vocabulary */

/* (?) Neutral placeholder magnitude: one landed special effect removes one hit.
 * The real damage of Lightning / Acid Rain is not provable from the .rul and is
 * left (?) for L3 parity (see combat.{c,h} for the same convention). */
#define REALMRUN_COMBAT_EFFECT_PH_HIT 1

/* --- Base*Chance read-back (NULL rules => 0; placeholder MISSING keys => 0) --- */

static int lightning_chance(const realmrun_rules *r)
{
    return r ? (int)r->combat.baselightningchance.v.integer : 0;
}

static int acid_chance(const realmrun_rules *r)
{
    return r ? (int)r->combat.baseacidchance.v.integer : 0;
}

static int effect_resisted(const realmrun_combat_effect_ctx *ctx)
{
    return realmrun_combat_unit_has_token(ctx->target, REALMRUN_COMBAT_EFFECT_RESIST)
        && realmrun_rng_percent(ctx->rng, 50);
}

/* ===========================================================================
 * THE (?) F-04 RULE — one documented choice, isolated in this one callback.
 * ===========================================================================
 * Resolves Lightning / Acid Rain / Lightning Warding for a single strike of
 * `striker` against `target`. The exact retaliation/Warding interaction is
 * spec-open ("manual wording → S-M5-01 (?)", FORMATS); this is the ONLY place
 * the choice is made, and the open question is logged in HANDOFF-LOG. The rule:
 *
 *   1. Attacker Lightning — if `striker` carries the Lightning ability, roll
 *      BaseLightningChance. On success it would strike the target:
 *        - vanilla (fix off): it ALWAYS lands — the target's Warding is ignored
 *          (bug 2);
 *        - F-04 (fix on): if the target carries Lightning Warding the strike is
 *          BLOCKED (warded, no hit).
 *   2. Acid Rain — if `striker` carries the Acid Rain ability, roll
 *      BaseAcidChance. On success the target takes an acid hit (both modes).
 *   3. Strike-back — when the target was acid-hit it may retaliate with its own
 *      Lightning:
 *        - vanilla (fix off): NO strike-back — an acid-hit army never retaliates
 *          (bug 1);
 *        - F-04 (fix on): if the target carries Lightning, roll
 *          BaseLightningChance; on success it hits the striker back, and — by
 *          symmetry with rule 1 — the striker's own Warding BLOCKS that
 *          retaliatory Lightning.
 *
 * Rolls are drawn in this fixed order (attacker Lightning, Acid, retaliation)
 * so a given seed reproduces the exchange; a roll is only taken when its ability
 * is present, and rng_percent short-circuits the 0/100 edges without drawing. */
static void eff_acid_lightning(const realmrun_combat_effect_mod *self,
                               const realmrun_combat_effect_ctx *ctx,
                               realmrun_combat_effect_result *acc)
{
    (void)self;
    const realmrun_combat_unit *striker = ctx->striker;
    const realmrun_combat_unit *target = ctx->target;
    if (realmrun_combat_unit_has_token(target, REALMRUN_COMBAT_EFFECT_IMMUNE))
        return;

    int lightning = lightning_chance(ctx->rules) > 0
        && realmrun_combat_unit_has_token(striker, REALMRUN_COMBAT_EFFECT_LIGHTNING);
    int acid = acid_chance(ctx->rules) > 0
        && realmrun_combat_unit_has_token(striker, REALMRUN_COMBAT_EFFECT_ACID);
    if ((lightning || acid) && effect_resisted(ctx)) return;

    /* 1. Attacker Lightning (Warding honoured only under F-04). */
    if (lightning && realmrun_rng_percent(ctx->rng, lightning_chance(ctx->rules))) {
        acc->lightning_rolled = 1;
        if (ctx->fix_on
            && realmrun_combat_unit_has_token(target, REALMRUN_COMBAT_EFFECT_WARDING)) {
            acc->lightning_warded = 1; /* blocked — the F-04 Warding fix */
        } else {
            acc->lightning_landed = 1;
            acc->target_hits += REALMRUN_COMBAT_EFFECT_PH_HIT;
        }
    }

    /* 2. Acid Rain. */
    if (acid && realmrun_rng_percent(ctx->rng, acid_chance(ctx->rules))) {
        acc->acid_landed = 1;
        acc->target_hits += REALMRUN_COMBAT_EFFECT_PH_HIT;
    }

    /* 3. Strike-back with Lightning (acid-hit target; F-04 only). */
    if (acc->acid_landed && ctx->fix_on
        && realmrun_combat_unit_has_token(target, REALMRUN_COMBAT_EFFECT_LIGHTNING)
        && realmrun_rng_percent(ctx->rng, lightning_chance(ctx->rules))) {
        acc->retaliation_rolled = 1;
        if (realmrun_combat_unit_has_token(striker, REALMRUN_COMBAT_EFFECT_WARDING)) {
            acc->retaliation_warded = 1; /* striker's Warding blocks the strike-back */
        } else {
            acc->retaliation_landed = 1;
            acc->striker_hits += REALMRUN_COMBAT_EFFECT_PH_HIT;
        }
    }
}

/* --- the P2-COMBAT-ABILITIES status effects (Poison/Disease/Paralysis/Curse) */
/* Measured magnitudes (S-P3-COMBAT-MEASURE-GUI, 2026-11-17, owner-install
 * edtext.tex ability bodies + Default.rul == Frontier.rul [COMBAT]):
 *   Poison    BasePoisonChance=4 (%/point), "dropping their Strength by 1"
 *   Disease   BaseDiseaseChance=4, "dropping their Hits by 1"
 *   Paralysis BaseParalyzationChance=4, "dropping their Movement by 3"
 *             (strategic-layer effect; the combat stun stays a local model)
 *   Curse     BaseCurseChance=4 (the edtext help body says 10% — a shipped
 *             help-text contradiction kept verbatim), "permanently removing
 *             a medal & blessing"
 *   Assassination BaseAssassinationChance=10, "killing an army outright"
 * BaseLightningChance=10 / BaseAcidChance=10 ride the W3CP F-04 pair. */
#define REALMRUN_COMBAT_EFFECT_PH_DISEASE_HIT 1

static int percent_of(const realmrun_rule *r)
{
    return r ? (int)r->v.integer : 0;
}

/* The four status effects, each gated on the striker carrying its token and its
 * own Base*Chance percent roll (S-M5-01 proves the keys, not the magnitudes —
 * the flags/magnitudes are neutral (?) placeholders, HANDOFF-LOG). Rolls draw in
 * the fixed order poison -> disease -> paralysis -> curse, each only when its
 * ability is present, so a seed reproduces the exchange. */
static void eff_status(const realmrun_combat_effect_mod *self,
                       const realmrun_combat_effect_ctx *ctx,
                       realmrun_combat_effect_result *acc)
{
    (void)self;
    if (realmrun_combat_unit_has_token(ctx->target, REALMRUN_COMBAT_EFFECT_IMMUNE))
        return;
    const realmrun_rules *r = ctx->rules;
    if (r == NULL) return; /* no rules -> every chance is 0 */

    int poison = percent_of(&r->combat.basepoisonchance) > 0
        && realmrun_combat_unit_has_token(ctx->striker, REALMRUN_COMBAT_EFFECT_POISON);
    int disease = percent_of(&r->combat.basediseasechance) > 0
        && realmrun_combat_unit_has_token(ctx->striker, REALMRUN_COMBAT_EFFECT_DISEASE);
    int paralysis = percent_of(&r->combat.baseparalyzationchance) > 0
        && realmrun_combat_unit_has_token(ctx->striker, REALMRUN_COMBAT_EFFECT_PARALYZE);
    int curse = percent_of(&r->combat.basecursechance) > 0
        && realmrun_combat_unit_has_token(ctx->striker, REALMRUN_COMBAT_EFFECT_CURSE);
    if ((poison || disease || paralysis || curse) && effect_resisted(ctx)) return;

    if (poison && realmrun_rng_percent(ctx->rng, percent_of(&r->combat.basepoisonchance)))
        acc->poison_landed = 1;

    if (disease && realmrun_rng_percent(ctx->rng, percent_of(&r->combat.basediseasechance))) {
        acc->disease_landed = 1;
        acc->disease_hits = REALMRUN_COMBAT_EFFECT_PH_DISEASE_HIT;
    }

    if (paralysis
        && realmrun_rng_percent(ctx->rng,
                                percent_of(&r->combat.baseparalyzationchance)))
        acc->paralysis_landed = 1;

    if (curse && realmrun_rng_percent(ctx->rng, percent_of(&r->combat.basecursechance)))
        acc->curse_landed = 1;
}

/* Assassination vs Warding, points 1:1. MEASURED (S-P3-COMBAT-MEASURE-GUI,
 * edtext.tex ba53bfe8): "Each point of assassination gives you a 10% chance of
 * killing an army outright in combat. This is a good way for weak units to
 * kill Dragons." — ANY army, not heroes only — and Warding "protects against
 * one point of Assassination possessed by" the foe. Each matching ability
 * sub-slot is one point (realmrun_combat_unit_token_points), so the roll
 * chance is max(0, striker Assassination points - target Warding points) x
 * BaseAssassinationChance; a fully warded striker rolls nothing at all. This
 * pairing is ORIGINAL vanilla behaviour (both ability bodies ship in the
 * owner-install help text), so unlike the F-04 Lightning/Warding fix above it
 * is NOT gated on the codepatch switch. */
static void eff_assassination(const realmrun_combat_effect_mod *self,
                              const realmrun_combat_effect_ctx *ctx,
                              realmrun_combat_effect_result *acc)
{
    (void)self;
    if (realmrun_combat_unit_has_token(ctx->target, REALMRUN_COMBAT_EFFECT_IMMUNE))
        return;
    if (ctx->rules == NULL) return;
    int pts = realmrun_combat_unit_token_points(
                  ctx->striker, REALMRUN_COMBAT_EFFECT_ASSASSIN)
            - realmrun_combat_unit_token_points(
                  ctx->target, REALMRUN_COMBAT_EFFECT_WARDING);
    if (pts <= 0) return; /* no ability, or fully warded 1:1 */
    int chance = pts * percent_of(&ctx->rules->combat.baseassassinationchance);
    if (chance <= 0 || effect_resisted(ctx) || !realmrun_rng_percent(ctx->rng, chance))
        return;
    acc->assassinated = 1;
    acc->target_hits += ctx->target->hits_left; /* instant kill */
}

/* --- gate / default pipeline / resolve ----------------------------------- */

int realmrun_combat_effects_fix_on(const realmrun_codepatch *cp)
{
    if (!cp) return 0; /* NULL cfg == codepatch_fixes=off == vanilla exactly */
    return realmrun_codepatch_enabled(cp, REALMRUN_CODEPATCH_F04);
}

size_t realmrun_combat_effects_default_mods(realmrun_combat_effect_mod *out, size_t cap)
{
    if (!out || cap == 0) return 0;
    out[0] = (realmrun_combat_effect_mod){"acid-lightning", eff_acid_lightning, NULL};
    if (cap < 2) return 1;
    out[1] = (realmrun_combat_effect_mod){"status-effects", eff_status, NULL};
    if (cap < 3) return 2;
    out[2] = (realmrun_combat_effect_mod){"assassination", eff_assassination, NULL};
    return 3;
}

realmrun_err realmrun_combat_effects_resolve(const realmrun_combat_unit *striker,
                                             const realmrun_combat_unit *target,
                                             const realmrun_rules *rules,
                                             const realmrun_codepatch *cp, realmrun_rng *rng,
                                             const realmrun_combat_effect_mod *mods, size_t n_mods,
                                             realmrun_combat_effect_result *out)
{
    if (!striker || !target || !rng || !out) return REALMRUN_E_INVALID;
    memset(out, 0, sizeof(*out));

    /* Sized for the full default pipeline (acid-lightning + status-effects +
     * assassination; partial caps return fewer mods, never overflow). */
    realmrun_combat_effect_mod def_mods[3];
    if (!mods || n_mods == 0) {
        n_mods = realmrun_combat_effects_default_mods(def_mods,
                                                      sizeof(def_mods) / sizeof(def_mods[0]));
        mods = def_mods;
    }

    realmrun_combat_effect_ctx ctx;
    ctx.striker = striker;
    ctx.target = target;
    ctx.rules = rules;
    ctx.fix_on = realmrun_combat_effects_fix_on(cp);
    ctx.rng = rng;

    for (size_t i = 0; i < n_mods; i++)
        if (mods[i].fn) mods[i].fn(&mods[i], &ctx, out);

    return REALMRUN_OK;
}

/* --- P3-EFFECT-TOKEN-ATTACH / P3-EFFECT-CODE-CENSUS: code -> token ------- */

/* CENSUS-MEASURED rows (2026-11-17, owner Frontier install copy
 * /srv/storage/tmp/w3-reward-meas, DATA observation per LEGAL §4): the
 * shipped .SPL descriptions name their EffectSlots in file order (order
 * alignment proven by Chain Lightning/Song of Life/Fortifying Ward/Storm
 * Song/Chaos Seed), the .ITM artefacts corroborate by name+prose, and the
 * .HER class skill tables pin the personal carriers:
 *   Evil Eye     [26][27][40][33] "The enemy are poisoned, diseased,
 *                paralyzed and cursed!"  -> 26/27/40/33 in slot order
 *   Chaos Seed   [2][42] "+1 Chaos and +1 Acid (group)"  -> 42 = Acid
 *   Wrath of Kali [42][2][28][26] "gaining Poison, Chaos, and Assassin,
 *                plus adding Acid" (set-equal)          -> 28 = Assassin
 *   Thief .HER   [28/7] seven assassination skill points; Spider Ring [28]
 *   Song of Life [18][52] / Fortifying Ward [6][52] "+1 Warding" -> 52
 *   Warding Helm .ITM [52/5] "protects its wearer from all harm"
 *   edtext.tex ships group display variants for exactly
 *   View/Move/Hits/Warding/Lightning/Acid — never for the five personal
 *   status abilities, which fixes the group flags below.
 * Each row: the code carries the named special combat ability, group rows
 * stack-wide, personal rows on the bearer; one EffectSlot = one point.
 *
 * Codes 38/39 stay unmapped (?) single-source
 * (Darksword "dripping with venom" [38]; vanilla Storm Song's lightning
 * rode [39] before Frontier moved it to 43). The enum constant names in
 * spell.h (ENEMY_CURSE etc.) predate the census and are legacy labels
 * only; the identities live here. */
static const struct {
    uint16_t   code;
    const char *tok;
    int        group;
} effect_token_table[] = {
    { REALMRUN_EFFECT_ENEMY_CURSE,            REALMRUN_COMBAT_EFFECT_POISON,    0 }, /* 26 poison */
    { REALMRUN_EFFECT_ENEMY_MOVE_PENALTY,     REALMRUN_COMBAT_EFFECT_DISEASE,   0 }, /* 27 disease */
    { REALMRUN_EFFECT_GROUP_DICE,             REALMRUN_COMBAT_EFFECT_ASSASSIN,  0 }, /* 28 assassin */
    { REALMRUN_EFFECT_ENEMY_DISEASE,          REALMRUN_COMBAT_EFFECT_CURSE,     0 }, /* 33 curse */
    { REALMRUN_EFFECT_ENEMY_SLOW,             REALMRUN_COMBAT_EFFECT_PARALYZE,  0 }, /* 40 paralysis */
    { REALMRUN_EFFECT_GROUP_DISEASE_ATTACK,   REALMRUN_COMBAT_EFFECT_ACID,      1 }, /* 42 acid (grp) */
    { REALMRUN_EFFECT_GROUP_LIGHTNING_ATTACK, REALMRUN_COMBAT_EFFECT_LIGHTNING, 1 }, /* 43 lightnin (grp) */
    { REALMRUN_EFFECT_GROUP_WALLS,            REALMRUN_COMBAT_EFFECT_WARDING,   1 }, /* 52 warding (grp) */
};

const char *realmrun_combat_effect_token_for_code(uint16_t effect_code, int *group)
{
    for (size_t i = 0; i < sizeof(effect_token_table) / sizeof(effect_token_table[0]); i++) {
        if (effect_token_table[i].code == effect_code) {
            if (group) *group = effect_token_table[i].group;
            return effect_token_table[i].tok;
        }
    }
    if (group) *group = 0;
    return NULL;
}
