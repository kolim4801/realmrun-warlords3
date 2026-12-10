/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "rng.h"

#include <string.h>

/* xoshiro256** / SplitMix64 - see rng.h for the determinism rationale. All
 * arithmetic below is on uint64_t (wrapping, well-defined) so the output is
 * identical on every C11 target. */

static uint64_t rotl(uint64_t x, int k)
{
    return (x << k) | (x >> (64 - k));
}

/* SplitMix64 (Steele, Lea & Flood 2014): a fast mixing generator used only to
 * expand the 64-bit seed into the 256-bit xoshiro state. */
static uint64_t splitmix64(uint64_t *state)
{
    uint64_t z = (*state += 0x9E3779B97F4A7C15ULL);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

void realmrun_rng_seed(realmrun_rng *rng, uint64_t seed)
{
    uint64_t sm = seed;
    for (int i = 0; i < REALMRUN_RNG_STATE_WORDS; i++)
        rng->s[i] = splitmix64(&sm);
}

uint64_t realmrun_rng_next_u64(realmrun_rng *rng)
{
    uint64_t *s = rng->s;
    const uint64_t result = rotl(s[1] * 5, 7) * 9;
    const uint64_t t = s[1] << 17;

    s[2] ^= s[0];
    s[3] ^= s[1];
    s[1] ^= s[2];
    s[0] ^= s[3];
    s[2] ^= t;
    s[3] = rotl(s[3], 45);

    return result;
}

void realmrun_rng_save(const realmrun_rng *rng, uint64_t out_state[REALMRUN_RNG_STATE_WORDS])
{
    memcpy(out_state, rng->s, sizeof(rng->s));
}

void realmrun_rng_restore(realmrun_rng *rng, const uint64_t state[REALMRUN_RNG_STATE_WORDS])
{
    memcpy(rng->s, state, sizeof(rng->s));
}

long realmrun_rng_uniform(realmrun_rng *rng, long a, long b)
{
    if (a > b) {
        long t = a;
        a = b;
        b = t;
    }
    if (a == b) return a;

    /* Count of outcomes as unsigned: subtracting via uint64_t is well-defined
     * even for negative bounds (two's-complement wrap), and b > a here so the
     * result is the true span. range == 0 means the full 2^64 span. */
    uint64_t range = (uint64_t)b - (uint64_t)a + 1ULL;
    if (range == 0) return (long)((uint64_t)a + realmrun_rng_next_u64(rng));

    /* Reject the low `2^64 mod range` outputs so the remaining outputs are an
     * exact multiple of `range`, making `r % range` perfectly uniform
     * (OpenBSD arc4random_uniform method). */
    uint64_t reject = (0ULL - range) % range;
    uint64_t r;
    do {
        r = realmrun_rng_next_u64(rng);
    } while (r < reject);

    return (long)((uint64_t)a + (r % range));
}

int realmrun_rng_percent(realmrun_rng *rng, int percent)
{
    if (percent <= 0) return 0;
    if (percent >= 100) return 1;
    return realmrun_rng_uniform(rng, 1, 100) <= (long)percent ? 1 : 0;
}

long realmrun_rng_dice(realmrun_rng *rng, long n, long m, long k)
{
    long sum = k;
    if (n > 0 && m > 0) {
        for (long i = 0; i < n; i++)
            sum += realmrun_rng_uniform(rng, 1, m);
    }
    return sum;
}
