/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_RNG_H
#define REALMRUN_RNG_H

#include <stddef.h>
#include <stdint.h>

/* Deterministic, portable PRNG for the rules / combat engine (T-M5-02a).
 *
 * Algorithm: xoshiro256** (Blackman & Vigna, 2018; public domain reference at
 * https://prng.di.unimi.it/), seeded by SplitMix64. The choice is deliberate:
 * both steps are defined purely over uint64_t with wrapping unsigned arithmetic
 * and bit rotations - no floating point, no `long`-width or endianness
 * dependence in the core transition - so a given seed produces the *identical*
 * 64-bit sequence on x86_64 and arm64 (verified by the golden-vector test and
 * the aarch64 cross build). State is 256 bits held in the caller's struct; there
 * is no hidden global state, so independent streams never interfere.
 *
 * The derived helpers (uniform / percent / dice) add only integer operations on
 * top of next_u64, so they inherit the same cross-platform determinism. */

#define REALMRUN_RNG_STATE_WORDS 4

typedef struct {
    uint64_t s[REALMRUN_RNG_STATE_WORDS];
} realmrun_rng;

/* Seed the generator from a 64-bit seed. Every seed (including 0) yields a
 * well-distributed full-period stream; SplitMix64 guarantees the xoshiro state
 * is never all-zero. */
void realmrun_rng_seed(realmrun_rng *rng, uint64_t seed);

/* Raw 64-bit output; advances the state by one step. */
uint64_t realmrun_rng_next_u64(realmrun_rng *rng);

/* Save / restore the full internal state - e.g. to checkpoint a replay and
 * resume the exact same sequence later. `out_state` is the portable wire form:
 * feed the same four words back to restore() verbatim. */
void realmrun_rng_save(const realmrun_rng *rng, uint64_t out_state[REALMRUN_RNG_STATE_WORDS]);
void realmrun_rng_restore(realmrun_rng *rng, const uint64_t state[REALMRUN_RNG_STATE_WORDS]);

/* Uniform integer in the inclusive range [a, b], free of modulo bias via
 * rejection sampling. If a > b the bounds are swapped; if a == b returns a
 * without drawing. The full [LONG_MIN, LONG_MAX] span is supported. */
long realmrun_rng_uniform(realmrun_rng *rng, long a, long b);

/* Percent roll: returns 1 with probability `percent`/100, else 0. `percent` is
 * clamped to [0, 100]. The degenerate 0 (never) and 100 (always) cases short-
 * circuit and do NOT draw from the stream; any other value draws a single
 * uniform d100 in [1, 100] and succeeds when that roll is <= percent. */
int realmrun_rng_percent(realmrun_rng *rng, int percent);

/* Dice roll `NdM+K` per the .rul dice grammar (FORMATS S-M1-01): the sum of N
 * independent uniform rolls in [1, M] plus the signed modifier K. N <= 0 or
 * M <= 0 contributes no dice (result == K). Expected value is K + N*(M+1)/2. */
long realmrun_rng_dice(realmrun_rng *rng, long n, long m, long k);

#endif
