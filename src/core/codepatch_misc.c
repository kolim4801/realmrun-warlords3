/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "codepatch_misc.h"

/* A fix is active iff master on AND group on. codepatch.c's enabled() does not
 * NULL-check cfg (it dereferences cfg->master), so guard NULL here first -- the
 * same convention city.c / codepatch_units.c use. */
static int fix_on(const realmrun_codepatch *cfg, realmrun_codepatch_fix fix)
{
    return cfg && realmrun_codepatch_enabled(cfg, fix);
}

/* ---------------------------- F-19: map-view ---------------------------- */

realmrun_tier realmrun_codepatch_sage_map_size(const realmrun_codepatch *cfg,
                                               realmrun_tier rules_tier)
{
    /* F-19 forces the top tier; off keeps the rules tier (so VeryHigh in ->
     * VeryHigh out is a no-op, matching the Frontier preset). */
    return fix_on(cfg, REALMRUN_CODEPATCH_F19) ? REALMRUN_TIER_VERYHIGH : rules_tier;
}

/* ------------------------- F-20: production-time ------------------------ */

int realmrun_codepatch_min_production_time(const realmrun_codepatch *cfg)
{
    return fix_on(cfg, REALMRUN_CODEPATCH_F20) ? REALMRUN_CODEPATCH_MIN_PROD_TIME_W3CP
                                               : REALMRUN_CODEPATCH_MIN_PROD_TIME_VANILLA;
}

int realmrun_codepatch_clamp_production_time(const realmrun_codepatch *cfg, int turns)
{
    int min = realmrun_codepatch_min_production_time(cfg);
    return turns < min ? min : turns;
}

int realmrun_codepatch_arm_build_turns(const realmrun_codepatch *cfg,
                                       int raw_build_turns)
{
    return fix_on(cfg, REALMRUN_CODEPATCH_F20) ? raw_build_turns + 1
                                               : raw_build_turns;
}

/* The merc/ally quest-reward production-point table, [difficulty][col]. The two
 * rows that differ are reimplemented from the spec row (vanilla vs W3CP); the
 * hard row is identical in both. Column semantics are `(?)` -- stored verbatim. */
static const int REWARD_VANILLA[REALMRUN_CODEPATCH_REWARD_DIFFICULTY_COUNT]
                               [REALMRUN_CODEPATCH_REWARD_COLS] = {
    [REALMRUN_CODEPATCH_REWARD_EASY]   = { 3,  4,  5,  6,  7  },
    [REALMRUN_CODEPATCH_REWARD_MEDIUM] = { 8,  10, 12, 14, 16 },
    [REALMRUN_CODEPATCH_REWARD_HARD]   = { 12, 14, 16, 20, 24 },
};

static const int REWARD_W3CP[REALMRUN_CODEPATCH_REWARD_DIFFICULTY_COUNT]
                            [REALMRUN_CODEPATCH_REWARD_COLS] = {
    [REALMRUN_CODEPATCH_REWARD_EASY]   = { 2,  3,  4,  5,  6  },
    [REALMRUN_CODEPATCH_REWARD_MEDIUM] = { 6,  7,  8,  10, 12 },
    [REALMRUN_CODEPATCH_REWARD_HARD]   = { 12, 14, 16, 20, 24 }, /* unchanged by W3CP */
};

int realmrun_codepatch_reward_points(const realmrun_codepatch *cfg,
                                     int difficulty, int col)
{
    if (difficulty < 0 || difficulty >= REALMRUN_CODEPATCH_REWARD_DIFFICULTY_COUNT ||
        col < 0 || col >= REALMRUN_CODEPATCH_REWARD_COLS)
        return -1;
    return fix_on(cfg, REALMRUN_CODEPATCH_F20) ? REWARD_W3CP[difficulty][col]
                                               : REWARD_VANILLA[difficulty][col];
}

/* ---------------------------- F-07: ai-skills --------------------------- */

int realmrun_move_upgrade_weight(const realmrun_codepatch *cfg,
                                 int base_weight, int hero_move)
{
    int mult;
    if (fix_on(cfg, REALMRUN_CODEPATCH_F07)) {
        if (hero_move < REALMRUN_MOVE_THRESH_W3CP_MID)
            mult = REALMRUN_MOVE_WEIGHT_W3CP_LOW;
        else if (hero_move < REALMRUN_MOVE_THRESH_W3CP_HIGH)
            mult = REALMRUN_MOVE_WEIGHT_W3CP_MID;
        else
            mult = REALMRUN_MOVE_WEIGHT_W3CP_HIGH;
    } else {
        if (hero_move < REALMRUN_MOVE_THRESH_VANILLA_MID)
            mult = REALMRUN_MOVE_WEIGHT_VANILLA_LOW;
        else if (hero_move < REALMRUN_MOVE_THRESH_VANILLA_HIGH)
            mult = REALMRUN_MOVE_WEIGHT_VANILLA_MID;
        else
            mult = REALMRUN_MOVE_WEIGHT_VANILLA_HIGH;
    }
    return base_weight * mult;
}

realmrun_warding_tier realmrun_warding_tier_from_bits(int upgrade_bits)
{
    int masked = upgrade_bits & REALMRUN_WARDING_BITS_MASK;
    if (masked < REALMRUN_WARDING_BITS_MID_MIN)
        return REALMRUN_WARDING_TIER_LOW;
    if (masked < REALMRUN_WARDING_BITS_HIGH_MIN)
        return REALMRUN_WARDING_TIER_MID;
    return REALMRUN_WARDING_TIER_HIGH;
}

int realmrun_warding_upgrade_weight(const realmrun_codepatch *cfg,
                                    int base_weight, realmrun_warding_tier tier)
{
    int mult;
    if (fix_on(cfg, REALMRUN_CODEPATCH_F07))
        mult = REALMRUN_WARDING_WEIGHT_W3CP;
    else if (tier <= REALMRUN_WARDING_TIER_LOW)
        mult = REALMRUN_WARDING_WEIGHT_VANILLA_LOW;
    else if (tier == REALMRUN_WARDING_TIER_MID)
        mult = REALMRUN_WARDING_WEIGHT_VANILLA_MID;
    else
        mult = REALMRUN_WARDING_WEIGHT_VANILLA_HIGH;
    return base_weight * mult;
}

int realmrun_warding_upgrade_weight_from_bits(const realmrun_codepatch *cfg,
                                              int base_weight, int upgrade_bits)
{
    return realmrun_warding_upgrade_weight(
        cfg, base_weight, realmrun_warding_tier_from_bits(upgrade_bits));
}

int realmrun_caster_spell_upgrade_weight(const realmrun_codepatch *cfg,
                                         int base_weight)
{
    int mult = fix_on(cfg, REALMRUN_CODEPATCH_F07)
                   ? REALMRUN_CASTER_SPELL_WEIGHT_W3CP
                   : REALMRUN_CASTER_SPELL_WEIGHT_VANILLA;
    return base_weight * mult;
}

int realmrun_randomize_upgrade_weight_roll(const realmrun_codepatch *cfg,
                                           int weight, int roll_1_based)
{
    if (fix_on(cfg, REALMRUN_CODEPATCH_F07)) {
        long w = (long)weight + (long)roll_1_based + REALMRUN_UPGRADE_RAND_W3CP_K;
        return w < REALMRUN_UPGRADE_RAND_W3CP_MIN
                   ? REALMRUN_UPGRADE_RAND_W3CP_MIN
                   : (int)w;
    } else {
        long pct = (long)roll_1_based + REALMRUN_UPGRADE_RAND_VANILLA_K;
        long w = ((long)weight * pct) / 100L;
        return w < REALMRUN_UPGRADE_RAND_VANILLA_MIN
                   ? REALMRUN_UPGRADE_RAND_VANILLA_MIN
                   : (int)w;
    }
}

int realmrun_randomize_upgrade_weight(const realmrun_codepatch *cfg,
                                      int weight, realmrun_rng *rng)
{
    if (fix_on(cfg, REALMRUN_CODEPATCH_F07)) {
        if (!rng) {
            return weight < REALMRUN_UPGRADE_RAND_W3CP_MIN
                       ? REALMRUN_UPGRADE_RAND_W3CP_MIN
                       : weight;
        }
        long offset = realmrun_rng_dice(rng, 1,
                                        REALMRUN_UPGRADE_RAND_W3CP_M,
                                        REALMRUN_UPGRADE_RAND_W3CP_K);
        long w = (long)weight + offset;
        return w < REALMRUN_UPGRADE_RAND_W3CP_MIN
                   ? REALMRUN_UPGRADE_RAND_W3CP_MIN
                   : (int)w;
    } else {
        if (!rng) {
            return weight < REALMRUN_UPGRADE_RAND_VANILLA_MIN
                       ? REALMRUN_UPGRADE_RAND_VANILLA_MIN
                       : weight;
        }
        long pct = realmrun_rng_dice(rng, 1,
                                     REALMRUN_UPGRADE_RAND_VANILLA_M,
                                     REALMRUN_UPGRADE_RAND_VANILLA_K);
        long w = ((long)weight * pct) / 100L;
        return w < REALMRUN_UPGRADE_RAND_VANILLA_MIN
                   ? REALMRUN_UPGRADE_RAND_VANILLA_MIN
                   : (int)w;
    }
}
