/* SPDX-License-Identifier: GPL-3.0-or-later */
/* L1 tests for diplomacy state persistence (T-M5-04c): realmrun's OWN versioned
 * save/load blob for realmrun_diplo_state. Covers the save->load->save
 * byte-identical round trip, disposition preservation for every pair, every
 * truncation length, corrupted magic/version/enum/side_count/counter fields
 * (each with the destination left unchanged), cap-too-small -> E_OVERRUN and
 * NULL-safety. All fixtures synthetic -- no gamedata, no original format. */
#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE
#include "test_util.h"

#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "../src/core/codepatch.h"
#include "../src/core/diplomacy.h"

/* Big enough for the largest blob: 7 + 8*8*27 = 1735 bytes (v2, T-M6-03e adds
 * the 1-byte-per-pair peace_offer plane). */
#define BUF 4096

/* Build a representative populated state in `st`: several relations, an offer,
 * event counters, a negative bias and a full disposition recompute. */
static void build_state(realmrun_diplo_state *st)
{
    realmrun_diplo_snapshot snap;

    realmrun_diplo_init(st, 5);
    realmrun_diplo_set_direction(st, REALMRUN_DIPLO_DIR_CORRECTED);

    realmrun_diplo_declare_war(st, 0, 1);
    realmrun_diplo_ally(st, 2, 3);
    realmrun_diplo_offer_alliance(st, 1, 4);
    realmrun_diplo_offer_peace(st, 0, 1); /* T-M6-03e: new v2 peace-offer plane */

    realmrun_diplo_record_treachery(st, 0, 1);
    realmrun_diplo_record_treachery(st, 0, 1);
    realmrun_diplo_record_treachery(st, 3, 2);
    realmrun_diplo_record_bribe(st, 3, 4, 650);
    realmrun_diplo_record_bribe(st, 1, 0, 100);
    realmrun_diplo_record_razing(st, 1, 2, 3);
    realmrun_diplo_set_bias(st, 2, 0, -7);
    realmrun_diplo_set_bias(st, 4, 1, 12);

    memset(&snap, 0, sizeof snap);
    snap.side_count = 5;
    snap.hero_count[0] = 4;
    snap.army_count[1] = 11;
    snap.linked_cities[0][1] = 2;
    snap.cities_prefer_other[3][2] = 1;
    realmrun_diplo_update_all(st, &snap, NULL);
}

/* Save `st` into `buf`; return the length. Asserts success. */
static size_t save_ok(const realmrun_diplo_state *st, uint8_t *buf)
{
    size_t len = 0;
    CHECK(realmrun_diplo_save(st, buf, BUF, &len) == REALMRUN_OK);
    return len;
}

/* Attempt a load of `blob` that MUST be rejected with `want`, into a sentinel
 * destination; verify the destination is left byte-for-byte unchanged. */
static void check_rejected(const uint8_t *blob, size_t len, realmrun_err want)
{
    realmrun_diplo_state dst;
    uint8_t before[BUF], after[BUF];
    size_t bl, al;

    /* a distinct sentinel state */
    realmrun_diplo_init(&dst, 3);
    realmrun_diplo_declare_war(&dst, 0, 2);
    realmrun_diplo_record_bribe(&dst, 1, 2, 999);
    bl = save_ok(&dst, before);

    CHECK(realmrun_diplo_load(&dst, blob, len) == want);

    al = save_ok(&dst, after);
    CHECK(al == bl && memcmp(before, after, bl) == 0);
}

static void test_round_trip(void)
{
    realmrun_diplo_state a, b;
    uint8_t blob[BUF], blob2[BUF];
    size_t len, len2;

    build_state(&a);
    len = save_ok(&a, blob);
    CHECK(len == realmrun_diplo_save_size(&a));

    /* load into a freshly-different state, then dispositions must match. */
    realmrun_diplo_init(&b, 1);
    CHECK(realmrun_diplo_load(&b, blob, len) == REALMRUN_OK);
    CHECK(b.side_count == a.side_count);
    CHECK(b.direction == a.direction);
    for (int s = 0; s < a.side_count; s++) {
        for (int m = 0; m < a.side_count; m++) {
            CHECK(realmrun_diplo_disposition(&b, s, m) ==
                  realmrun_diplo_disposition(&a, s, m));
            CHECK(realmrun_diplo_relation_of(&b, s, m) ==
                  realmrun_diplo_relation_of(&a, s, m));
            CHECK(realmrun_diplo_offer_pending(&b, s, m) ==
                  realmrun_diplo_offer_pending(&a, s, m));
            CHECK(realmrun_diplo_peace_offer_pending(&b, s, m) ==
                  realmrun_diplo_peace_offer_pending(&a, s, m));
        }
    }
    CHECK(realmrun_diplo_peace_offer_pending(&b, 0, 1) == 1); /* survived the round trip */

    /* save->load->save is byte-identical. */
    len2 = save_ok(&b, blob2);
    CHECK(len2 == len && memcmp(blob, blob2, len) == 0);
}

static void test_truncation(void)
{
    realmrun_diplo_state a;
    uint8_t blob[BUF];
    size_t len = (build_state(&a), save_ok(&a, blob));

    /* Every strictly-short length is rejected as TRUNCATED, dst untouched. */
    for (size_t L = 0; L < len; L++) {
        check_rejected(blob, L, REALMRUN_E_TRUNCATED);
    }

    /* Trailing byte past the declared blob -> INVALID. */
    uint8_t big[BUF];
    memcpy(big, blob, len);
    big[len] = 0;
    check_rejected(big, len + 1, REALMRUN_E_INVALID);
}

static void test_corruption(void)
{
    realmrun_diplo_state a;
    uint8_t good[BUF], bad[BUF];
    size_t len = (build_state(&a), save_ok(&a, good));

    const int n = 5, n2 = n * n;
    const size_t off_rel = 7;
    const size_t off_off = off_rel + (size_t)n2;
    const size_t off_tre = off_off + (size_t)n2;
    const size_t off_bri = off_tre + (size_t)n2 * 4;
    const size_t off_raz = off_bri + (size_t)n2 * 8;
    const size_t off_bia = off_raz + (size_t)n2 * 4;
    const size_t off_dis = off_bia + (size_t)n2 * 4;
    const size_t off_pce = off_dis + (size_t)n2 * 4; /* v2 trailing plane, T-M6-03e */
    (void)off_raz;
    (void)off_bia;

#define CORRUPT(edit, want)                      \
    do {                                         \
        memcpy(bad, good, len);                  \
        edit;                                    \
        check_rejected(bad, len, (want));        \
    } while (0)

    /* magic */
    CORRUPT(bad[0] ^= 0xFF, REALMRUN_E_INVALID);
    CORRUPT(bad[3] = 'Q', REALMRUN_E_INVALID);

    /* version: 0 -> INVALID, newer -> UNSUPPORTED */
    CORRUPT(bad[4] = 0, REALMRUN_E_INVALID);
    CORRUPT(bad[4] = REALMRUN_DIPLO_SAVE_VERSION + 1, REALMRUN_E_UNSUPPORTED);

    /* side_count out of [1, MAX] */
    CORRUPT(bad[5] = 0, REALMRUN_E_INVALID);
    CORRUPT(bad[5] = REALMRUN_DIPLO_MAX_SIDES + 1, REALMRUN_E_INVALID);

    /* direction enum out of {0,1} */
    CORRUPT(bad[6] = 2, REALMRUN_E_INVALID);

    /* relation enum > ALLIED(2) */
    CORRUPT(bad[off_rel] = 3, REALMRUN_E_INVALID);

    /* asymmetric relation pair: only relation[0][1] changed */
    CORRUPT(bad[off_rel + 1] = (uint8_t)((bad[off_rel + 1] + 1) % 3), REALMRUN_E_INVALID);

    /* offer byte not 0/1 */
    CORRUPT(bad[off_off] = 2, REALMRUN_E_INVALID);

    /* treachery counter < 0 (i32 == -1) */
    CORRUPT((bad[off_tre] = bad[off_tre + 1] = bad[off_tre + 2] = bad[off_tre + 3] = 0xFF),
            REALMRUN_E_INVALID);

    /* bribe counter < 0 (i64 == -1) */
    CORRUPT(memset(bad + off_bri, 0xFF, 8), REALMRUN_E_INVALID);

    /* disposition outside [MIN, MAX]: 200 (i32 LE) */
    CORRUPT((bad[off_dis] = 200, bad[off_dis + 1] = bad[off_dis + 2] = bad[off_dis + 3] = 0),
            REALMRUN_E_INVALID);

    /* peace-offer byte not 0/1 (v2 trailing plane, T-M6-03e) */
    CORRUPT(bad[off_pce] = 2, REALMRUN_E_INVALID);

#undef CORRUPT
}

/* T-M6-03e: a version-1 blob (no peace_offer plane) still loads -- with every
 * peace_offered slot 0 ("no offers") -- and every other field preserved. */
static void test_old_version_load(void)
{
    realmrun_diplo_state a, b;
    uint8_t v2[BUF], v1[BUF];
    size_t len2, n2, len1;

    build_state(&a);
    CHECK(realmrun_diplo_peace_offer_pending(&a, 0, 1) == 1); /* build_state sets it */
    len2 = save_ok(&a, v2);

    /* Strip the trailing peace_offer plane (side_count*side_count bytes) and
     * set version back to 1 -- exactly what a pre-T-M6-03e save looked like. */
    n2 = (size_t)a.side_count * (size_t)a.side_count;
    CHECK(len2 > n2);
    len1 = len2 - n2;
    memcpy(v1, v2, len1);
    v1[4] = 1; /* version */

    realmrun_diplo_init(&b, 1);
    CHECK(realmrun_diplo_load(&b, v1, len1) == REALMRUN_OK);
    CHECK(b.side_count == a.side_count);
    CHECK(b.direction == a.direction);
    for (int s = 0; s < a.side_count; s++) {
        for (int m = 0; m < a.side_count; m++) {
            /* v1 carried no peace offers -- old saves mean "no offers". */
            CHECK(realmrun_diplo_peace_offer_pending(&b, s, m) == 0);
            CHECK(realmrun_diplo_relation_of(&b, s, m) == realmrun_diplo_relation_of(&a, s, m));
            CHECK(realmrun_diplo_offer_pending(&b, s, m) == realmrun_diplo_offer_pending(&a, s, m));
            CHECK(realmrun_diplo_disposition(&b, s, m) == realmrun_diplo_disposition(&a, s, m));
        }
    }

    /* A re-save of the loaded (now-v2) state carries the current version and
     * an all-zero peace-offer plane, and round-trips byte-identically. */
    uint8_t v2_again[BUF];
    size_t len2_again = save_ok(&b, v2_again);
    CHECK(v2_again[4] == REALMRUN_DIPLO_SAVE_VERSION);
    CHECK(len2_again == len1 + n2);

    /* A truncated v1 blob (one byte short) is still TRUNCATED, not mistaken
     * for a short v2 peace plane. */
    realmrun_diplo_state dst;
    realmrun_diplo_init(&dst, 1);
    CHECK(realmrun_diplo_load(&dst, v1, len1 - 1) == REALMRUN_E_TRUNCATED);
}

static void test_cap_too_small(void)
{
    realmrun_diplo_state a;
    uint8_t buf[BUF];
    size_t need, got = 123;

    build_state(&a);
    need = realmrun_diplo_save_size(&a);
    CHECK(realmrun_diplo_save(&a, buf, need - 1, &got) == REALMRUN_E_OVERRUN);
    CHECK(got == 123); /* out_len untouched on failure */
    CHECK(realmrun_diplo_save(&a, buf, need, &got) == REALMRUN_OK);
    CHECK(got == need);
}

static void test_null_and_range(void)
{
    realmrun_diplo_state a;
    uint8_t buf[BUF];
    size_t len;

    build_state(&a);
    len = save_ok(&a, buf);

    /* save_size / save NULL-safety */
    CHECK(realmrun_diplo_save_size(NULL) == 0);
    CHECK(realmrun_diplo_save(NULL, buf, BUF, NULL) == REALMRUN_E_INVALID);
    CHECK(realmrun_diplo_save(&a, NULL, BUF, NULL) == REALMRUN_E_INVALID);

    /* load NULL-safety */
    CHECK(realmrun_diplo_load(NULL, buf, len) == REALMRUN_E_INVALID);
    CHECK(realmrun_diplo_load(&a, NULL, len) == REALMRUN_E_INVALID);

    /* a state with an out-of-range side_count cannot be saved. */
    realmrun_diplo_state bogus;
    memset(&bogus, 0, sizeof bogus);
    bogus.side_count = 0;
    CHECK(realmrun_diplo_save_size(&bogus) == 0);
    CHECK(realmrun_diplo_save(&bogus, buf, BUF, NULL) == REALMRUN_E_INVALID);
    bogus.side_count = REALMRUN_DIPLO_MAX_SIDES + 1;
    CHECK(realmrun_diplo_save(&bogus, buf, BUF, NULL) == REALMRUN_E_INVALID);

    /* save with out_len NULL still works. */
    CHECK(realmrun_diplo_save(&a, buf, BUF, NULL) == REALMRUN_OK);

    /* a minimal single-side state round-trips. */
    realmrun_diplo_state one, two;
    realmrun_diplo_init(&one, 1);
    len = save_ok(&one, buf);
    realmrun_diplo_init(&two, 4);
    CHECK(realmrun_diplo_load(&two, buf, len) == REALMRUN_OK);
    CHECK(two.side_count == 1);
}

int main(void)
{
    test_round_trip();
    test_truncation();
    test_corruption();
    test_old_version_load();
    test_cap_too_small();
    test_null_and_range();
    TEST_EXIT();
}
