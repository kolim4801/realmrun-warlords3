/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "test_util.h"

#include <limits.h>
#include <stdint.h>

#include "../src/core/rng.h"

/* Golden vectors: captured once from this implementation and frozen here so any
 * accidental change to the algorithm is caught, and - together with the aarch64
 * cross build (tools/ci-arm64.sh) - so the x86_64 and arm64 sequences are proven
 * bit-identical. If these ever need regenerating, the stream has changed and
 * every downstream replay/seed is invalidated: treat that as a deliberate bump. */

static const uint64_t GOLDEN_SEED1[8] = {
    0xa2c2a42038d4ec3dULL,
    0x05fc25d0738e7b0fULL,
    0x625e7bff938e701eULL,
    0x1ba4ddc6fe2b5726ULL,
    0xdf0a2482ac9254cfULL,
    0x3939eda866ababe8ULL,
    0xb59d922db3f2da81ULL,
    0x80472ee13a970c2aULL,
};

static const uint64_t GOLDEN_SEED0[4] = {
    0x99ec5f36cb75f2b4ULL,
    0xbf6e1f784956452aULL,
    0x1a5f849d4933e6e0ULL,
    0x6aa594f1262d2d2cULL,
};

/* 12 consecutive uniform[1,6] draws from seed 42. */
static const long GOLDEN_UNIFORM42[12] = {1, 1, 6, 6, 5, 1, 5, 4, 5, 6, 2, 2};

int main(void)
{
    /* --- golden raw sequences (regression + cross-arch determinism) --- */
    {
        realmrun_rng r;
        realmrun_rng_seed(&r, 0x0123456789ABCDEFULL);
        for (int i = 0; i < 8; i++)
            CHECK(realmrun_rng_next_u64(&r) == GOLDEN_SEED1[i]);

        realmrun_rng_seed(&r, 0);
        for (int i = 0; i < 4; i++)
            CHECK(realmrun_rng_next_u64(&r) == GOLDEN_SEED0[i]);
    }

    /* --- same seed => same sequence (seedability / reproducibility) --- */
    {
        realmrun_rng a, b;
        realmrun_rng_seed(&a, 12345);
        realmrun_rng_seed(&b, 12345);
        for (int i = 0; i < 64; i++)
            CHECK(realmrun_rng_next_u64(&a) == realmrun_rng_next_u64(&b));
    }

    /* --- save / restore reproduces the exact continuation --- */
    {
        realmrun_rng r;
        realmrun_rng_seed(&r, 999);
        for (int i = 0; i < 10; i++) realmrun_rng_next_u64(&r); /* advance */

        uint64_t state[REALMRUN_RNG_STATE_WORDS];
        realmrun_rng_save(&r, state);

        uint64_t after_save[16];
        for (int i = 0; i < 16; i++) after_save[i] = realmrun_rng_next_u64(&r);

        realmrun_rng r2;
        realmrun_rng_restore(&r2, state);
        for (int i = 0; i < 16; i++)
            CHECK(realmrun_rng_next_u64(&r2) == after_save[i]);
    }

    /* --- uniform bounds: every draw inside [a,b]; degenerate a==b; swapped --- */
    {
        realmrun_rng r;
        realmrun_rng_seed(&r, 7);
        for (int i = 0; i < 100000; i++) {
            long v = realmrun_rng_uniform(&r, -3, 9);
            CHECK(v >= -3 && v <= 9);
        }
        CHECK(realmrun_rng_uniform(&r, 5, 5) == 5);     /* a == b, no range */
        for (int i = 0; i < 1000; i++) {
            long v = realmrun_rng_uniform(&r, 9, -3);   /* swapped bounds */
            CHECK(v >= -3 && v <= 9);
        }
        /* full span must terminate (exercises the range==0 path) */
        long full = realmrun_rng_uniform(&r, LONG_MIN, LONG_MAX);
        (void)full;
    }

    /* --- golden uniform sequence --- */
    {
        realmrun_rng r;
        realmrun_rng_seed(&r, 42);
        for (int i = 0; i < 12; i++)
            CHECK(realmrun_rng_uniform(&r, 1, 6) == GOLDEN_UNIFORM42[i]);
    }

    /* --- modulo-bias check: a range (3) that does NOT divide 2^64 evenly must
     * still produce near-uniform buckets thanks to rejection sampling --- */
    {
        realmrun_rng r;
        realmrun_rng_seed(&r, 0xBEEF);
        const int N = 300000;
        long counts[3] = {0, 0, 0};
        for (int i = 0; i < N; i++) {
            long v = realmrun_rng_uniform(&r, 0, 2);
            CHECK(v >= 0 && v <= 2);
            counts[v]++;
        }
        long expected = N / 3;
        for (int b = 0; b < 3; b++) {
            long diff = counts[b] - expected;
            if (diff < 0) diff = -diff;
            CHECK(diff < expected / 20); /* within 5% of even */
        }
    }

    /* --- percent: degenerate cases short-circuit; mid value ~ its rate --- */
    {
        realmrun_rng r;
        realmrun_rng_seed(&r, 3);

        /* 0 never, 100 always, and neither draws from the stream: a saved
         * state is unchanged across many such calls. */
        uint64_t before[REALMRUN_RNG_STATE_WORDS], after[REALMRUN_RNG_STATE_WORDS];
        realmrun_rng_save(&r, before);
        for (int i = 0; i < 1000; i++) {
            CHECK(realmrun_rng_percent(&r, 0) == 0);
            CHECK(realmrun_rng_percent(&r, 100) == 1);
            CHECK(realmrun_rng_percent(&r, -50) == 0);
            CHECK(realmrun_rng_percent(&r, 250) == 1);
        }
        realmrun_rng_save(&r, after);
        for (int i = 0; i < REALMRUN_RNG_STATE_WORDS; i++)
            CHECK(before[i] == after[i]);

        int hits = 0;
        const int N = 200000;
        for (int i = 0; i < N; i++)
            hits += realmrun_rng_percent(&r, 30);
        double rate = (double)hits / N;
        CHECK(rate > 0.28 && rate < 0.32); /* ~30% */
    }

    /* --- dice: single-die bounds, EV sanity for NdM+K --- */
    {
        realmrun_rng r;
        realmrun_rng_seed(&r, 2024);

        /* 1d6: every result in [1,6] */
        for (int i = 0; i < 10000; i++) {
            long v = realmrun_rng_dice(&r, 1, 6, 0);
            CHECK(v >= 1 && v <= 6);
        }

        /* 3d6+2: bounds [5,20], mean ~ 12.5 */
        const int N = 200000;
        long sum = 0;
        for (int i = 0; i < N; i++) {
            long v = realmrun_rng_dice(&r, 3, 6, 2);
            CHECK(v >= 5 && v <= 20);
            sum += v;
        }
        double mean = (double)sum / N;
        CHECK(mean > 12.3 && mean < 12.7); /* EV = 2 + 3*3.5 = 12.5 */

        /* degenerate dice contribute only the modifier K */
        CHECK(realmrun_rng_dice(&r, 0, 6, 7) == 7);
        CHECK(realmrun_rng_dice(&r, 3, 0, -1) == -1);

        /* negative modifier: 2d4-1 in [1,7] */
        for (int i = 0; i < 10000; i++) {
            long v = realmrun_rng_dice(&r, 2, 4, -1);
            CHECK(v >= 1 && v <= 7);
        }
    }

    TEST_EXIT();
}
