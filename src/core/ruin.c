/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "ruin.h"

#include "codepatch_misc.h"

/* ===========================================================================
 * NEUTRAL PLACEHOLDER OUTCOME WEIGHTS - (?) per FORMATS §"Rules semantics
 * (S-M5-01)" [SEARCHING]. S-M5-01 proves the reward DICE but not the selection
 * odds, the fail/death chance, or the normal-vs-A-grade rule. The weights below
 * are deliberately round and obviously synthetic - NOT measured odds
 * (clean-room, LEGAL.md §3). The reward MAGNITUDES, by contrast, come from the
 * loaded rules' real [SEARCHING] dice keys. */
realmrun_ruin_table realmrun_ruin_table_neutral(void)
{
    realmrun_ruin_table t = {{0}};
    t.weight[REALMRUN_RUIN_NOTHING] = 10; /* (?) */
    t.weight[REALMRUN_RUIN_GOLD]    = 40; /* (?) */
    t.weight[REALMRUN_RUIN_MANA]    = 15; /* (?) */
    t.weight[REALMRUN_RUIN_ALLY]    = 20; /* (?) */
    t.weight[REALMRUN_RUIN_ITEM]    = 10; /* (?) */
    t.weight[REALMRUN_RUIN_DEATH]   = 5;  /* (?) */
    return t;
}

/* Roll a [SEARCHING] dice key (normal vs A-grade), or 0 if rules is NULL or the
 * key is MISSING (its neutral 0d0+0 placeholder). */
static long roll_dice_rule(const realmrun_rule *rule, realmrun_rng *rng)
{
    if (!rule || rule->status != REALMRUN_RULE_OK) return 0;
    return realmrun_rng_dice(rng, rule->v.dice.n, rule->v.dice.m, rule->v.dice.k);
}

/* Reward magnitude for a picked `kind` from the real [SEARCHING] dice key for
 * `grade` (0 when `rules` is NULL / the key is MISSING). Shared by the legacy
 * single-stage and the two-stage search resolver so both roll identically. */
static void roll_magnitude(realmrun_ruin_outcome_kind kind, int agrade,
                           const realmrun_rules *rules, realmrun_rng *rng,
                           realmrun_ruin_result *out)
{
    out->amount = 0;
    const realmrun_searching_rules *sr = rules ? &rules->searching : NULL;
    switch (kind) {
    case REALMRUN_RUIN_GOLD:
        if (sr) out->amount = roll_dice_rule(agrade ? &sr->ruingoldagrade : &sr->ruingoldnormal, rng);
        break;
    case REALMRUN_RUIN_MANA:
        if (sr) out->amount = roll_dice_rule(agrade ? &sr->ruinmanaagrade : &sr->ruinmananormal, rng);
        break;
    case REALMRUN_RUIN_ALLY:
        if (sr) out->amount = roll_dice_rule(agrade ? &sr->ruinalliesagrade : &sr->ruinalliesnormal, rng);
        break;
    case REALMRUN_RUIN_ITEM:
    case REALMRUN_RUIN_DEATH:
    case REALMRUN_RUIN_NOTHING:
    case REALMRUN_RUIN_KIND_COUNT:
        break; /* no magnitude */
    }
}

realmrun_err realmrun_ruin_resolve(const realmrun_ruin_table *table, realmrun_ruin_grade grade,
                                   const realmrun_rules *rules, realmrun_rng *rng,
                                   realmrun_ruin_result *out)
{
    if (!rng || !out) return REALMRUN_E_INVALID;

    realmrun_ruin_table local;
    if (!table) {
        local = realmrun_ruin_table_neutral();
        table = &local;
    }

    long total = 0;
    for (int i = 0; i < REALMRUN_RUIN_KIND_COUNT; i++) {
        if (table->weight[i] < 0) return REALMRUN_E_INVALID;
        total += table->weight[i];
    }
    if (total <= 0) return REALMRUN_E_INVALID;

    /* Weighted pick: one draw in [1,total], walk the cumulative weights. */
    long roll = realmrun_rng_uniform(rng, 1, total);
    realmrun_ruin_outcome_kind kind = REALMRUN_RUIN_NOTHING;
    long cum = 0;
    for (int i = 0; i < REALMRUN_RUIN_KIND_COUNT; i++) {
        cum += table->weight[i];
        if (roll <= cum) {
            kind = (realmrun_ruin_outcome_kind)i;
            break;
        }
    }

    out->kind = kind;

    /* Reward magnitude from the real [SEARCHING] dice key for this grade. */
    roll_magnitude(kind, grade == REALMRUN_RUIN_AGRADE, rules, rng, out);
    return REALMRUN_OK;
}

realmrun_tier realmrun_ruin_sage_tier(const realmrun_rules *rules,
                                      const realmrun_codepatch *cfg)
{
    realmrun_tier raw = REALMRUN_TIER_AVERAGE;
    if (rules &&
        rules->searching.ruinsagemapsize.status == REALMRUN_RULE_OK &&
        rules->searching.ruinsagemapsize.shape == REALMRUN_RULE_SHAPE_TIER) {
        raw = rules->searching.ruinsagemapsize.v.tier;
    }
    return realmrun_codepatch_sage_map_size(cfg, raw);
}

unsigned realmrun_ruin_sage_radius(const realmrun_rules *rules,
                                   const realmrun_codepatch *cfg)
{
    switch (realmrun_ruin_sage_tier(rules, cfg)) {
    case REALMRUN_TIER_UNSET:    return 0u;
    case REALMRUN_TIER_VERYLOW:  return 1u;
    case REALMRUN_TIER_LOW:      return 2u;
    case REALMRUN_TIER_AVERAGE:  return 3u;
    case REALMRUN_TIER_HIGH:     return 4u;
    case REALMRUN_TIER_VERYHIGH: return 6u;
    }
    return 0u;
}

int realmrun_ruin_reward_points(const realmrun_codepatch *cfg,
                                int difficulty, int col)
{
    return realmrun_codepatch_reward_points(cfg, difficulty, col);
}

int realmrun_ruin_allies_for_budget(const realmrun_codepatch *cfg,
                                    int difficulty, int col,
                                    int unit_point_cost)
{
    if (unit_point_cost <= 0) return 0;
    int pts = realmrun_codepatch_reward_points(cfg, difficulty, col);
    if (pts <= 0) return 0;
    return pts / unit_point_cost;
}

realmrun_err realmrun_ruin_resolve_cfg(const realmrun_ruin_table *table,
                                       realmrun_ruin_grade grade,
                                       const realmrun_rules *rules,
                                       const realmrun_codepatch *cfg,
                                       int difficulty, int reward_col,
                                       int unit_point_cost,
                                       realmrun_rng *rng,
                                       realmrun_ruin_result *out)
{
    realmrun_err e = realmrun_ruin_resolve(table, grade, rules, rng, out);
    if (e != REALMRUN_OK) return e;
    if (!cfg || !realmrun_codepatch_enabled(cfg, REALMRUN_CODEPATCH_F20))
        return REALMRUN_OK;
    if (out->kind == REALMRUN_RUIN_ALLY && unit_point_cost > 0) {
        int pts = realmrun_codepatch_reward_points(cfg, difficulty, reward_col);
        if (pts >= 0) {
            int cap = pts / unit_point_cost;
            if (out->amount <= 0 || out->amount > (long)cap)
                out->amount = (long)cap;
        }
    }
    return REALMRUN_OK;
}

/* --------------------- measured search gate (P1) ------------------------- */

int realmrun_ruin_success_chance(const realmrun_rules *rules, int turn)
{
    const realmrun_searching_rules *sr = rules ? &rules->searching : NULL;
    if (!sr || sr->earlybasesuccesschance.status != REALMRUN_RULE_OK ||
        sr->basesuccesschance.status != REALMRUN_RULE_OK)
        return 100; /* neutral: no measured gate -> a search never fails (?) */
    const realmrun_rule *r = &sr->basesuccesschance;
    if (sr->earlybasesuccessturn.status == REALMRUN_RULE_OK &&
        turn <= sr->earlybasesuccessturn.v.integer)
        r = &sr->earlybasesuccesschance;
    long c = (long)r->v.integer;
    if (c < 0) c = 0;
    if (c > 100) c = 100;
    return (int)c;
}

int realmrun_ruin_ally_reward_col(const realmrun_rules *rules)
{
    const realmrun_rule *r = rules ? &rules->allies.heroallynumbers : NULL;
    if (!r || r->status != REALMRUN_RULE_OK ||
        r->shape != REALMRUN_RULE_SHAPE_TIER)
        return 0; /* (?) neutral: VeryLow column */
    int col = (int)r->v.tier - (int)REALMRUN_TIER_VERYLOW;
    if (col < 0) col = 0;
    if (col > 4) col = 4; /* REALMRUN_CODEPATCH_REWARD_COLS */
    return col;
}

/* Weighted pick over the non-DEATH kinds only (the gate already decided the
 * searcher survived); `roll` is in [1, non-DEATH weight total]. */
static realmrun_ruin_outcome_kind pick_survivor_kind(
    const realmrun_ruin_table *table, long roll)
{
    long cum = 0;
    for (int i = 0; i < REALMRUN_RUIN_KIND_COUNT; i++) {
        if (i == REALMRUN_RUIN_DEATH)
            continue;
        cum += table->weight[i];
        if (roll <= cum)
            return (realmrun_ruin_outcome_kind)i;
    }
    return REALMRUN_RUIN_NOTHING; /* unreachable for roll <= total */
}

realmrun_err realmrun_ruin_resolve_search(const realmrun_ruin_table *table,
                                          realmrun_ruin_grade grade,
                                          const realmrun_rules *rules,
                                          const realmrun_codepatch *cfg,
                                          int turn, int unit_point_cost,
                                          realmrun_rng *rng,
                                          realmrun_ruin_result *out)
{
    if (!rng || !out) return REALMRUN_E_INVALID;

    realmrun_ruin_table local;
    if (!table) {
        local = realmrun_ruin_table_neutral();
        table = &local;
    }

    const realmrun_searching_rules *sr = rules ? &rules->searching : NULL;
    int gated = sr && sr->earlybasesuccesschance.status == REALMRUN_RULE_OK &&
                sr->basesuccesschance.status == REALMRUN_RULE_OK;

    /* Check the reward table before consuming randomness. Gated searches
     * exclude the DEATH weight from the reward pick. */
    long total = 0;
    for (int i = 0; i < REALMRUN_RUIN_KIND_COUNT; i++) {
        if (table->weight[i] < 0) return REALMRUN_E_INVALID;
        if (gated && i == REALMRUN_RUIN_DEATH)
            continue;
        total += table->weight[i];
    }
    if (total <= 0) return REALMRUN_E_INVALID;

    /* Stage 1: the measured success gate. 0/100 never draws from the rng. */
    if (gated) {
        int chance = realmrun_ruin_success_chance(rules, turn);
        int failed = chance <= 0;
        if (chance > 0 && chance < 100)
            failed = realmrun_rng_uniform(rng, 1, 100) > chance;
        if (failed) {
            /* (?) Failed search: the guardian - the only proven failure agent
             * - kills the searcher. Whether the original can also fail
             * harmlessly is unmeasured. */
            out->kind = REALMRUN_RUIN_DEATH;
            out->amount = 0;
            return REALMRUN_OK;
        }
    }

    /* Stage 2: reward pick. Gated searches exclude the DEATH weight (a
     * surviving searcher cannot draw the guardian); without measured keys the
     * legacy full-table roll runs, bit-identical to _cfg (?). */
    realmrun_ruin_outcome_kind kind;
    long roll = realmrun_rng_uniform(rng, 1, total);
    if (gated) {
        kind = pick_survivor_kind(table, roll);
    } else {
        long cum = 0;
        kind = REALMRUN_RUIN_NOTHING;
        for (int i = 0; i < REALMRUN_RUIN_KIND_COUNT; i++) {
            cum += table->weight[i];
            if (roll <= cum) {
                kind = (realmrun_ruin_outcome_kind)i;
                break;
            }
        }
    }

    out->kind = kind;
    roll_magnitude(kind, grade == REALMRUN_RUIN_AGRADE, rules, rng, out);

    /* F-20 ally budget: column MEASURED via [ALLIES] HeroAllyNumbers, row 0
     * (?) (Q7 leaves the row-to-category mapping open). Applies on both the
     * gated and the legacy path so a rules-less roll stays bit-identical to
     * _cfg with (0, col, unit_point_cost). */
    if (cfg && realmrun_codepatch_enabled(cfg, REALMRUN_CODEPATCH_F20) &&
        out->kind == REALMRUN_RUIN_ALLY && unit_point_cost > 0) {
        int pts = realmrun_codepatch_reward_points(
            cfg, 0, realmrun_ruin_ally_reward_col(rules));
        if (pts >= 0) {
            int cap = pts / unit_point_cost;
            if (out->amount <= 0 || out->amount > (long)cap)
                out->amount = (long)cap;
        }
    }
    return REALMRUN_OK;
}

int realmrun_quest_enabled(const realmrun_rules *rules, realmrun_quest_difficulty difficulty)
{
    if (!rules) return 0;
    const realmrun_quests_rules *qr = &rules->quests;
    const realmrun_rule *r = NULL;
    switch (difficulty) {
    case REALMRUN_QUEST_EASY:    r = &qr->easyquests; break;
    case REALMRUN_QUEST_AVERAGE: r = &qr->averagequests; break;
    case REALMRUN_QUEST_HARD:    r = &qr->hardquests; break;
    }
    if (!r || r->status != REALMRUN_RULE_OK) return 0;
    return r->v.onoff ? 1 : 0;
}

long realmrun_quest_xp(const realmrun_rules *rules, realmrun_quest_difficulty difficulty)
{
    if (!rules) return 0;
    const realmrun_heroes_rules *hr = &rules->heroes;
    const realmrun_rule *r = NULL;
    switch (difficulty) {
    case REALMRUN_QUEST_EASY:    r = &hr->xpforeasyquest; break;
    case REALMRUN_QUEST_AVERAGE: r = &hr->xpforaveragequest; break;
    case REALMRUN_QUEST_HARD:    r = &hr->xpforhardquest; break;
    }
    if (!r || r->status != REALMRUN_RULE_OK) return 0;
    return r->v.integer;
}
