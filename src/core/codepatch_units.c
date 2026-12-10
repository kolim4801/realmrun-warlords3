/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "codepatch_units.h"

/* A fix is active iff master on AND group on. codepatch.c's enabled() does not
 * NULL-check cfg (it dereferences cfg->master), so guard NULL here first -- the
 * same convention city.c / game.c use. */
static int fix_on(const realmrun_codepatch *cfg, realmrun_codepatch_fix fix)
{
    return cfg && realmrun_codepatch_enabled(cfg, fix);
}

int realmrun_codepatch_max_hits(const realmrun_codepatch *cfg)
{
    return fix_on(cfg, REALMRUN_CODEPATCH_F11) ? REALMRUN_CODEPATCH_HITS_CAP_W3CP
                                               : REALMRUN_CODEPATCH_HITS_CAP_VANILLA;
}

int realmrun_codepatch_clamp_hits(const realmrun_codepatch *cfg, int hits)
{
    int cap = realmrun_codepatch_max_hits(cfg);
    return hits > cap ? cap : hits;
}

int realmrun_codepatch_hero_base_hits(const realmrun_codepatch *cfg, int base)
{
    if (fix_on(cfg, REALMRUN_CODEPATCH_F11)) {
        switch (base) {
            case 1: return 3;
            case 2: return 5;
            case 3: return 7;
            default: break;
        }
    }
    return base;
}

int realmrun_codepatch_strong_neutral_target(const realmrun_codepatch *cfg,
                                             int city_level, int strong_neutrals_on)
{
    if (!strong_neutrals_on) return 0; /* option off -> garrison unchanged */
    int w3cp = fix_on(cfg, REALMRUN_CODEPATCH_F12);
    switch (city_level) {
        case 1: return w3cp ? 3 : 2;
        case 2: return w3cp ? 6 : 4;
        case 3: return w3cp ? 10 : 6;
        default: return 0; /* "0 for none": level outside 1..3 -> no fill */
    }
}

size_t realmrun_codepatch_strong_neutral_fill(const realmrun_codepatch *cfg,
                                              int city_level, int strong_neutrals_on,
                                              const int *producible, size_t producible_count,
                                              realmrun_codepatch_strength_fn strength, void *user,
                                              realmrun_rng *rng,
                                              int *out, size_t cap)
{
    int target = realmrun_codepatch_strong_neutral_target(cfg, city_level, strong_neutrals_on);
    if (target <= 0 || !producible || producible_count == 0 || !strength || !rng || !out ||
        cap == 0)
        return 0;

    size_t n = 0;
    long sum = 0;
    /* Each pass appends exactly one unit, so the n < cap guard bounds the loop to
     * `cap` draws regardless of the pool's strengths (a 0-strength pool fills the
     * buffer rather than spinning forever). */
    while (sum < target && n < cap) {
        long idx = realmrun_rng_uniform(rng, 0, (long)producible_count - 1);
        int cid = producible[idx];
        out[n++] = cid;
        sum += strength(cid, user);
    }
    return n;
}
