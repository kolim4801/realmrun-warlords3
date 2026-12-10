/* SPDX-License-Identifier: GPL-3.0-or-later */
/* L1 tests for W3CP F-11 (`hp`: max-hits cap 4->7, hero base hits 1/2/3->3/5/7)
 * and F-12 (`neutrals`: strong-neutral garrison targets 2/4/6 -> 3/6/10),
 * reimplemented from FORMATS §S-M5-W3CP rows F-11/F-12 on top of codepatch.{c,h}
 * (BACKLOG 12h). Each fix tested on vs off; codepatch_fixes=off (master) and a
 * NULL cfg must give vanilla. All fixtures synthetic -- no gamedata, no W3CP
 * files, no original numbers (the W3CP behaviour values are reimplemented from
 * the spec prose; the vanilla constants are the spec's documented vanilla cap /
 * targets). */
#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE
#include "test_util.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../src/core/codepatch.h"
#include "../src/core/codepatch_units.h"
#include "../src/core/combat.h"
#include "../src/core/game.h"
#include "../src/core/movement.h"
#include "../src/core/records.h"
#include "../src/core/rng.h"
#include "../src/core/scenario.h"
#include "../src/core/session.h"

/* ------------------------------------------------------------------ */
/* cfg builders                                                        */
/* ------------------------------------------------------------------ */

/* W3CP shipped defaults: master on, every group on (F-11/F-12 included). */
static realmrun_codepatch cfg_on(void)
{
    realmrun_codepatch c;
    realmrun_codepatch_defaults(&c);
    return c;
}

/* Master off: every fix vanilla regardless of group bits. */
static realmrun_codepatch cfg_master_off(void)
{
    realmrun_codepatch c = cfg_on();
    c.master = 0;
    return c;
}

/* Master on but one group forced off. */
static realmrun_codepatch cfg_group_off(realmrun_codepatch_group g)
{
    realmrun_codepatch c = cfg_on();
    c.group[g] = 0;
    return c;
}

/* ------------------------------------------------------------------ */
/* F-12 strength callback: strength == creature id (simple + injectable) */
/* ------------------------------------------------------------------ */

static int strength_is_id(int creature_id, void *user)
{
    (void)user;
    return creature_id;
}

/* A pool where every creature has base strength 0 -- exercises the buffer-full
 * termination guard (sum never reaches a positive target). */
static int strength_zero(int creature_id, void *user)
{
    (void)creature_id;
    (void)user;
    return 0;
}

/* ------------------------------------------------------------------ */
/* Synthetic scenario fixture helper for L3 game/session tests        */
/* ------------------------------------------------------------------ */

typedef struct {
    const char *name;
    uint16_t    x, y;
    uint8_t     defence;
    uint8_t     level;
    int         side;
    const char *prod_tag;
} unit_test_city_spec;

static void put_u16le(uint8_t *buf, size_t off, uint16_t v)
{
    buf[off + 0] = (uint8_t)(v & 0xFF);
    buf[off + 1] = (uint8_t)(v >> 8);
}

static void write_file(const char *dir, const char *name, const uint8_t *data, size_t len)
{
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    FILE *f = fopen(path, "wb");
    if (!f) { fprintf(stderr, "fixture setup failed: %s\n", path); exit(2); }
    if (len) fwrite(data, 1, len, f);
    fclose(f);
}

static realmrun_scenario *open_scn_fixture(char *dir_out, unsigned W, unsigned H,
                                           const unit_test_city_spec *cities, int ncities)
{
    char tmpl[] = "/tmp/realmrun-cpunits-XXXXXX";
    char *dir = mkdtemp(tmpl);
    CHECK(dir != NULL);
    if (!dir) return NULL;
    strcpy(dir_out, dir);

    unsigned stride = 1;
    while (stride < W) stride <<= 1;
    uint16_t log2s = 0;
    while ((1u << log2s) < stride) log2s++;

    size_t mapfile = REALMRUN_MAP_HEADER + (size_t)stride * H * REALMRUN_MAP_CELL;
    uint8_t *mapbuf = calloc(1, mapfile);
    put_u16le(mapbuf, 0, (uint16_t)W);
    put_u16le(mapbuf, 2, (uint16_t)H);
    put_u16le(mapbuf, 4, (uint16_t)stride);
    put_u16le(mapbuf, 6, log2s);
    put_u16le(mapbuf, 8, (uint16_t)(stride * H));
    put_u16le(mapbuf, 10, REALMRUN_MAP_MINI_H);
    put_u16le(mapbuf, 12, REALMRUN_MAP_MINI_W);
    write_file(dir, "MAP.DAT", mapbuf, mapfile);
    free(mapbuf);

    size_t clen = 2 + (size_t)ncities * REALMRUN_CITY_STRIDE;
    uint8_t *city = calloc(1, clen);
    put_u16le(city, 0, (uint16_t)ncities);
    for (int i = 0; i < ncities; i++) {
        uint8_t *r = city + 2 + (size_t)i * REALMRUN_CITY_STRIDE;
        if (cities[i].name) memcpy(r, cities[i].name, strlen(cities[i].name));
        put_u16le(r, REALMRUN_CITY_X, cities[i].x);
        put_u16le(r, REALMRUN_CITY_Y, cities[i].y);
        r[REALMRUN_CITY_OFF_DEFENCE] = cities[i].defence;
        r[REALMRUN_CITY_OFF_LEVEL]   = cities[i].level;
        r[REALMRUN_CITY_OFF_INCOME]  = 5;
        r[REALMRUN_CITY_OFF_OWNER]   = (uint8_t)cities[i].side;
        const char *tag = cities[i].prod_tag ? cities[i].prod_tag : "mili";
        memcpy(r + REALMRUN_CITY_OFF_PROD, tag, strlen(tag));
    }
    write_file(dir, "CITY.DAT", city, clen);
    free(city);

    uint8_t sides[REALMRUN_SIDES_SIZE];
    memset(sides, 0, sizeof(sides));
    sides[1 * REALMRUN_SIDES_RECORD] = 1;
    sides[2 * REALMRUN_SIDES_RECORD] = 1;
    write_file(dir, "SIDES.DAT", sides, sizeof(sides));

    realmrun_scenario *scn = NULL;
    CHECK(realmrun_scenario_open(&scn, dir) == REALMRUN_OK);
    return scn;
}

static void cleanup_scn_fixture(realmrun_scenario *scn, const char *dir)
{
    realmrun_scenario_close(scn);
    const char *names[] = {"MAP.DAT", "CITY.DAT", "SIDES.DAT"};
    char path[1024];
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        snprintf(path, sizeof(path), "%s/%s", dir, names[i]);
        unlink(path);
    }
    rmdir(dir);
}

static int count_live_stacks(const realmrun_stack_pool *p)
{
    int n = 0;
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        if (p->stacks[i].used) n++;
    }
    return n;
}

static const realmrun_stack *find_stack_at(const realmrun_stack_pool *p, unsigned x, unsigned y)
{
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        if (p->stacks[i].used && p->stacks[i].x == x && p->stacks[i].y == y)
            return &p->stacks[i];
    }
    return NULL;
}

static void test_combat_lookup_cb(uint8_t kind, const realmrun_codepatch *cfg,
                                  realmrun_combat_unit *out, void *user)
{
    (void)user;
    if (kind == 0) {
        *out = realmrun_combat_unit_make_cfg("CbHero", 10, 1, 1, cfg);
    } else {
        *out = realmrun_combat_unit_make("CbUncapped", 10, 9, 0);
    }
}

int main(void)
{
    const realmrun_codepatch on = cfg_on();
    const realmrun_codepatch moff = cfg_master_off();
    const realmrun_codepatch hp_off = cfg_group_off(REALMRUN_CODEPATCH_G_HP);
    const realmrun_codepatch neu_off = cfg_group_off(REALMRUN_CODEPATCH_G_NEUTRALS);

    /* ---------------- F-11 max-hits cap: on/off/master-off/NULL ----------- */
    {
        CHECK(realmrun_codepatch_max_hits(&on) == REALMRUN_CODEPATCH_HITS_CAP_W3CP);  /* 7 */
        CHECK(realmrun_codepatch_max_hits(&on) == 7);
        CHECK(realmrun_codepatch_max_hits(&moff) == REALMRUN_CODEPATCH_HITS_CAP_VANILLA); /* 4 */
        CHECK(realmrun_codepatch_max_hits(&hp_off) == 4);
        CHECK(realmrun_codepatch_max_hits(NULL) == 4);

        /* clamp is a ceiling: above-cap clamped, at/below unchanged. */
        CHECK(realmrun_codepatch_clamp_hits(&on, 9) == 7);
        CHECK(realmrun_codepatch_clamp_hits(&on, 7) == 7);
        CHECK(realmrun_codepatch_clamp_hits(&on, 3) == 3);
        CHECK(realmrun_codepatch_clamp_hits(&moff, 9) == 4);
        CHECK(realmrun_codepatch_clamp_hits(&hp_off, 9) == 4);
        CHECK(realmrun_codepatch_clamp_hits(NULL, 9) == 4);
        CHECK(realmrun_codepatch_clamp_hits(NULL, 2) == 2);
        /* negative never raised (ceiling, not floor). */
        CHECK(realmrun_codepatch_clamp_hits(&on, -1) == -1);
        CHECK(realmrun_codepatch_clamp_hits(NULL, 0) == 0);

        /* 12h-fix: realmrun_combat_unit_from_arm reads strength from @0x9a
         * (stats[1]) and hits from @0x9c (stats[3], NOT @0x9b move), clamping
         * hits to 7 when REALMRUN_CODEPATCH_F11 (`hp`) is active and leaving it
         * unclamped when F-11 is off / NULL. */
        CHECK(REALMRUN_COMBAT_ARM_STRENGTH_IDX == 1);
        CHECK(REALMRUN_COMBAT_ARM_HITS_IDX == 3);
        uint8_t arm_buf[REALMRUN_ARM_SIZE];
        memset(arm_buf, 0, sizeof(arm_buf));
        memcpy(arm_buf + 0x00, "TestUnit", 8);
        memcpy(arm_buf + 0x90, "tuni", 4);
        arm_buf[0x99] = 10; /* stats[0] */
        arm_buf[0x9a] = 6;  /* stats[1]: strength */
        arm_buf[0x9b] = 18; /* stats[2]: move */
        arm_buf[0x9c] = 9;  /* stats[3]: hits (> 7 -> clamped to 7 when F-11 on) */
        arm_buf[0x9d] = 3;  /* stats[4]: build_turns */
        realmrun_arm arm;
        CHECK(realmrun_arm_read(arm_buf, sizeof(arm_buf), &arm) == REALMRUN_OK);
        realmrun_combat_unit cu;
        CHECK(realmrun_combat_unit_from_arm(&arm, 0, &on, &cu) == REALMRUN_OK);
        CHECK(cu.strength == 6);
        CHECK(cu.hits == 7);
        CHECK(cu.hits_left == 7);
        CHECK(realmrun_combat_unit_from_arm(&arm, 0, &moff, &cu) == REALMRUN_OK);
        CHECK(cu.strength == 6);
        CHECK(cu.hits == 9);
        CHECK(realmrun_combat_unit_from_arm(&arm, 0, &hp_off, &cu) == REALMRUN_OK);
        CHECK(cu.hits == 9);
        CHECK(realmrun_combat_unit_from_arm(&arm, 0, NULL, &cu) == REALMRUN_OK);
        CHECK(cu.hits == 9);

        /* Below-cap @0x9c hits (e.g. 5) stays 5 when F-11 is active. */
        arm_buf[0x9c] = 5;
        CHECK(realmrun_arm_read(arm_buf, sizeof(arm_buf), &arm) == REALMRUN_OK);
        CHECK(realmrun_combat_unit_from_arm(&arm, 0, &on, &cu) == REALMRUN_OK);
        CHECK(cu.strength == 6);
        CHECK(cu.hits == 5);
    }

    /* ---------------- F-11 hero base hits: new-vs-existing mapping --------- */
    {
        /* F-11 on: class base 1/2/3 -> 3/5/7 (new heroes). */
        CHECK(realmrun_codepatch_hero_base_hits(&on, 1) == 3);
        CHECK(realmrun_codepatch_hero_base_hits(&on, 2) == 5);
        CHECK(realmrun_codepatch_hero_base_hits(&on, 3) == 7);
        /* bases outside 1..3 are untouched even when F-11 is on. */
        CHECK(realmrun_codepatch_hero_base_hits(&on, 4) == 4);
        CHECK(realmrun_codepatch_hero_base_hits(&on, 0) == 0);

        /* Off / master-off / group-off / NULL: identity (vanilla base kept).
         * "new heroes only" is the caller's gate -- an existing hero is simply
         * never passed through this helper; the helper itself is stateless, so
         * off==identity models both "existing hero" and "fix disabled". */
        CHECK(realmrun_codepatch_hero_base_hits(&moff, 1) == 1);
        CHECK(realmrun_codepatch_hero_base_hits(&moff, 2) == 2);
        CHECK(realmrun_codepatch_hero_base_hits(&moff, 3) == 3);
        CHECK(realmrun_codepatch_hero_base_hits(&hp_off, 2) == 2);
        CHECK(realmrun_codepatch_hero_base_hits(NULL, 1) == 1);
        CHECK(realmrun_codepatch_hero_base_hits(NULL, 3) == 3);
    }

    /* ---------------- F-12 garrison targets per level, on/off ------------- */
    {
        /* Strong Neutrals on. Vanilla targets 2/4/6; W3CP 3/6/10. */
        CHECK(realmrun_codepatch_strong_neutral_target(&moff, 1, 1) == 2);
        CHECK(realmrun_codepatch_strong_neutral_target(&moff, 2, 1) == 4);
        CHECK(realmrun_codepatch_strong_neutral_target(&moff, 3, 1) == 6);
        CHECK(realmrun_codepatch_strong_neutral_target(&neu_off, 1, 1) == 2);
        CHECK(realmrun_codepatch_strong_neutral_target(&neu_off, 3, 1) == 6);
        CHECK(realmrun_codepatch_strong_neutral_target(NULL, 2, 1) == 4);

        CHECK(realmrun_codepatch_strong_neutral_target(&on, 1, 1) == 3);
        CHECK(realmrun_codepatch_strong_neutral_target(&on, 2, 1) == 6);
        CHECK(realmrun_codepatch_strong_neutral_target(&on, 3, 1) == 10);

        /* "0 for none": level outside 1..3 -> 0 regardless of the fix. */
        CHECK(realmrun_codepatch_strong_neutral_target(&on, 0, 1) == 0);
        CHECK(realmrun_codepatch_strong_neutral_target(&on, 4, 1) == 0);

        /* Option off -> target 0 (garrison unchanged), fix on or off. */
        CHECK(realmrun_codepatch_strong_neutral_target(&on, 2, 0) == 0);
        CHECK(realmrun_codepatch_strong_neutral_target(&moff, 2, 0) == 0);
        CHECK(realmrun_codepatch_strong_neutral_target(NULL, 2, 0) == 0);
    }

    /* ---------------- F-12 fill: reaches target, option off, determinism --- */
    {
        /* Pool of ids 1..5; strength == id, so a couple of draws clear any target. */
        const int pool[] = {1, 2, 3, 4, 5};
        const size_t pool_n = sizeof(pool) / sizeof(pool[0]);
        int buf[64];

        /* Option off -> no fill. */
        realmrun_rng rng;
        realmrun_rng_seed(&rng, 123);
        CHECK(realmrun_codepatch_strong_neutral_fill(&on, 2, 0, pool, pool_n,
                                                     strength_is_id, NULL, &rng, buf, 64) == 0);

        /* W3CP level-3 target 10: fill until summed base strength >= 10. */
        realmrun_rng_seed(&rng, 777);
        size_t n = realmrun_codepatch_strong_neutral_fill(&on, 3, 1, pool, pool_n,
                                                          strength_is_id, NULL, &rng, buf, 64);
        CHECK(n > 0);
        long sum = 0;
        for (size_t i = 0; i < n; i++) {
            CHECK(buf[i] >= 1 && buf[i] <= 5);
            sum += buf[i];
        }
        CHECK(sum >= 10);
        /* It stopped as soon as it crossed the target: dropping the last unit
         * must leave the sum below 10 (minimal fill, no overshoot slack). */
        CHECK(sum - buf[n - 1] < 10);

        /* Vanilla (master off) level-3 target 6 fills with fewer-or-equal units. */
        realmrun_rng_seed(&rng, 777);
        int vbuf[64];
        size_t vn = realmrun_codepatch_strong_neutral_fill(&moff, 3, 1, pool, pool_n,
                                                           strength_is_id, NULL, &rng, vbuf, 64);
        long vsum = 0;
        for (size_t i = 0; i < vn; i++) vsum += vbuf[i];
        CHECK(vsum >= 6);
        CHECK(vn <= n); /* lower target reached no later */

        /* Determinism: same seed + same inputs -> identical id sequence. */
        realmrun_rng a, b;
        realmrun_rng_seed(&a, 2024);
        realmrun_rng_seed(&b, 2024);
        int ba[64], bb[64];
        size_t na = realmrun_codepatch_strong_neutral_fill(&on, 2, 1, pool, pool_n,
                                                           strength_is_id, NULL, &a, ba, 64);
        size_t nb = realmrun_codepatch_strong_neutral_fill(&on, 2, 1, pool, pool_n,
                                                           strength_is_id, NULL, &b, bb, 64);
        CHECK(na == nb);
        for (size_t i = 0; i < na; i++) CHECK(ba[i] == bb[i]);
    }

    /* ---------------- F-12 fill: buffer-full edge + NULL-arg guards -------- */
    {
        const int pool[] = {1, 2, 3};
        const size_t pool_n = 3;

        /* All-zero-strength pool: sum never reaches a positive target, so the
         * fill must stop at the buffer cap rather than spin forever. */
        realmrun_rng rng;
        realmrun_rng_seed(&rng, 5);
        int small[3];
        size_t n = realmrun_codepatch_strong_neutral_fill(&on, 3, 1, pool, pool_n,
                                                          strength_zero, NULL, &rng, small, 3);
        CHECK(n == 3); /* filled exactly to cap, terminated */

        /* Tiny buffer still terminates (cap 1) with a reachable target. */
        realmrun_rng_seed(&rng, 5);
        int one[1];
        size_t n1 = realmrun_codepatch_strong_neutral_fill(&on, 1, 1, pool, pool_n,
                                                           strength_zero, NULL, &rng, one, 1);
        CHECK(n1 == 1);

        /* NULL / zero-arg guards all return 0. */
        realmrun_rng_seed(&rng, 5);
        int buf[8];
        CHECK(realmrun_codepatch_strong_neutral_fill(&on, 2, 1, NULL, pool_n, strength_is_id,
                                                     NULL, &rng, buf, 8) == 0);
        CHECK(realmrun_codepatch_strong_neutral_fill(&on, 2, 1, pool, 0, strength_is_id, NULL,
                                                     &rng, buf, 8) == 0);
        CHECK(realmrun_codepatch_strong_neutral_fill(&on, 2, 1, pool, pool_n, NULL, NULL, &rng,
                                                     buf, 8) == 0);
        CHECK(realmrun_codepatch_strong_neutral_fill(&on, 2, 1, pool, pool_n, strength_is_id,
                                                     NULL, NULL, buf, 8) == 0);
        CHECK(realmrun_codepatch_strong_neutral_fill(&on, 2, 1, pool, pool_n, strength_is_id,
                                                     NULL, &rng, NULL, 8) == 0);
        CHECK(realmrun_codepatch_strong_neutral_fill(&on, 2, 1, pool, pool_n, strength_is_id,
                                                     NULL, &rng, buf, 0) == 0);
    }

    /* ---------------- T-M5-05 L1/L3 game-loop wiring: F-11 (`hp`) ---------- */
    {
        /* 1. records.c + combat.c helpers: realmrun_arm_read_cfg,
         *    realmrun_her_read_cfg, realmrun_her_base_hits,
         *    realmrun_combat_unit_make_cfg, realmrun_combat_unit_from_her. */
        uint8_t her_buf[REALMRUN_HER_SIZE];
        memset(her_buf, 0, sizeof(her_buf));
        memcpy(her_buf + 0x00, "HeroOne", 7);
        memcpy(her_buf + 0x90, "hero", 4);
        her_buf[REALMRUN_HER_OFF_BASE_HITS] = 1; /* class base hits = 1 -> 3 under F-11 */

        const realmrun_codepatch *van_cfgs[3] = { NULL, &moff, &hp_off };
        for (int ci = 0; ci < 3; ci++) {
            realmrun_her hr_v;
            CHECK(realmrun_her_read_cfg(her_buf, sizeof(her_buf), van_cfgs[ci], &hr_v) == REALMRUN_OK);
            CHECK(hr_v.raw[REALMRUN_HER_OFF_BASE_HITS] == 1);

            realmrun_her hr_raw;
            CHECK(realmrun_her_read(her_buf, sizeof(her_buf), &hr_raw) == REALMRUN_OK);
            CHECK(realmrun_her_base_hits(&hr_raw, van_cfgs[ci]) == 1);

            realmrun_combat_unit hu_v;
            CHECK(realmrun_combat_unit_from_her(&hr_raw, 10, van_cfgs[ci], &hu_v) == REALMRUN_OK);
            CHECK(hu_v.hits == 1 && hu_v.hits_left == 1 && hu_v.is_hero == 1);

            realmrun_combat_unit mu_v = realmrun_combat_unit_make_cfg("HeroMake", 10, 2, 1, van_cfgs[ci]);
            CHECK(mu_v.hits == 2 && mu_v.hits_left == 2);
            realmrun_combat_unit cu_v = realmrun_combat_unit_make_cfg("BigUnit", 10, 6, 0, van_cfgs[ci]);
            CHECK(cu_v.hits == 4 && cu_v.hits_left == 4); /* vanilla max_hits cap = 4 */
        }

        realmrun_her hr_on, hr_raw;
        CHECK(realmrun_her_read(her_buf, sizeof(her_buf), &hr_raw) == REALMRUN_OK);
        CHECK(hr_raw.f11_applied == 0);
        CHECK(realmrun_her_read_cfg(her_buf, sizeof(her_buf), &on, &hr_on) == REALMRUN_OK);
        CHECK(hr_on.raw[REALMRUN_HER_OFF_BASE_HITS] == 3);
        CHECK(hr_on.f11_applied == 1);
        CHECK(realmrun_her_base_hits(&hr_raw, &on) == 3);
        /* fix1: passing an already-transformed realmrun_her_read_cfg record to
         * realmrun_her_base_hits or realmrun_combat_unit_from_her must NOT
         * double-apply hero_base_hits (3 stays 3, not 7); cfg NULL is vanilla 1. */
        CHECK(realmrun_her_base_hits(&hr_on, &on) == 3);
        realmrun_combat_unit hu_on, hu_on_from_cfg_rec;
        CHECK(realmrun_combat_unit_from_her(&hr_raw, 10, &on, &hu_on) == REALMRUN_OK);
        CHECK(hu_on.hits == 3 && hu_on.hits_left == 3 && hu_on.is_hero == 1);
        CHECK(realmrun_combat_unit_from_her(&hr_on, 10, &on, &hu_on_from_cfg_rec) == REALMRUN_OK);
        CHECK(hu_on_from_cfg_rec.hits == 3 && hu_on_from_cfg_rec.hits_left == 3);
        realmrun_combat_unit mu_on = realmrun_combat_unit_make_cfg("HeroMake", 10, 2, 1, &on);
        CHECK(mu_on.hits == 5 && mu_on.hits_left == 5);
        realmrun_combat_unit cu_on = realmrun_combat_unit_make_cfg("BigUnit", 10, 6, 0, &on);
        CHECK(cu_on.hits == 6 && cu_on.hits_left == 6); /* <= 7 cap */
        realmrun_combat_unit cu_cap = realmrun_combat_unit_make_cfg("HugeUnit", 10, 9, 0, &on);
        CHECK(cu_cap.hits == 7 && cu_cap.hits_left == 7); /* clamped to 7 */

        /* 2. L3 session/game combat outcome flip via F-11 hero base hits (1 -> 3):
         *    Hero kind REALMRUN_GAME_HERO_KIND_BASE (.HER base_hits = 1, strength = 10)
         *    vs defender kind 0 (.ARM strength = 10, hits = 2).
         *    With vanilla (NULL, master off, hp off): hero has 1 HP vs 2 HP -> loses.
         *    With F-11 on (&on): hero has 3 HP vs 2 HP -> wins! */
        uint8_t def_buf[REALMRUN_ARM_SIZE];
        memset(def_buf, 0, sizeof(def_buf));
        memcpy(def_buf + 0x00, "Guard", 5);
        memcpy(def_buf + 0x90, "gurd", 4);
        def_buf[REALMRUN_ARM_OFF_STATS + REALMRUN_ARM_STAT_STRENGTH] = 10;
        def_buf[REALMRUN_ARM_OFF_STATS + REALMRUN_ARM_STAT_MOVE]     = 12;
        def_buf[REALMRUN_ARM_OFF_STATS + REALMRUN_ARM_STAT_HITS]     = 2;
        def_buf[REALMRUN_ARM_OFF_STATS + REALMRUN_ARM_STAT_BUILD]    = 2;
        realmrun_arm def_arm;
        CHECK(realmrun_arm_read(def_buf, sizeof(def_buf), &def_arm) == REALMRUN_OK);

        unit_test_city_spec cspecs[2] = {
            { "One", 1, 1, 100, 2, 1, "gurd" },
            { "Two", 6, 6, 100, 2, 2, "gurd" },
        };
        char dir[1024];
        realmrun_scenario *scn = open_scn_fixture(dir, 8, 8, cspecs, 2);

        const realmrun_codepatch *all_cfgs[4] = { NULL, &moff, &hp_off, &on };
        uint64_t hero_flip_seed = 0;
        for (uint64_t s = 1; s < 200; s++) {
            realmrun_game_config c_van, c_on;
            memset(&c_van, 0, sizeof(c_van));
            c_van.seed           = s;
            c_van.start_treasury = 100;
            c_van.arms           = &def_arm;
            c_van.arm_count      = 1;
            c_van.her_records    = &hr_raw;
            c_van.her_count      = 1;
            c_on = c_van;
            c_on.codepatch = &on;

            realmrun_session s_van, s_on;
            memset(&s_van, 0, sizeof(s_van));
            memset(&s_on, 0, sizeof(s_on));
            CHECK(realmrun_session_init(&s_van, scn, &c_van) == REALMRUN_OK);
            CHECK(realmrun_session_init(&s_on, scn, &c_on) == REALMRUN_OK);

            realmrun_unit u_hero  = { 10, 10, REALMRUN_GAME_HERO_KIND_BASE, 0 };
            realmrun_unit u_guard = { 10, 10, 0, 0, 0, 0, 0, 0 };
            int ia1 = realmrun_stack_spawn(&s_van.game.stacks, 1, 2, 2, REALMRUN_MOVE_LAND);
            int id1 = realmrun_stack_spawn(&s_van.game.stacks, 2, 3, 2, REALMRUN_MOVE_LAND);
            CHECK(realmrun_stack_add_unit(realmrun_stack_at(&s_van.game.stacks, ia1), u_hero) == REALMRUN_OK);
            CHECK(realmrun_stack_add_unit(realmrun_stack_at(&s_van.game.stacks, id1), u_guard) == REALMRUN_OK);

            int ia2 = realmrun_stack_spawn(&s_on.game.stacks, 1, 2, 2, REALMRUN_MOVE_LAND);
            int id2 = realmrun_stack_spawn(&s_on.game.stacks, 2, 3, 2, REALMRUN_MOVE_LAND);
            CHECK(realmrun_stack_add_unit(realmrun_stack_at(&s_on.game.stacks, ia2), u_hero) == REALMRUN_OK);
            CHECK(realmrun_stack_add_unit(realmrun_stack_at(&s_on.game.stacks, id2), u_guard) == REALMRUN_OK);

            realmrun_game_attack_result r_van, r_on;
            realmrun_game_refresh_side_fog(&s_van.game, 1);
            realmrun_game_refresh_side_fog(&s_on.game, 1);
            CHECK(realmrun_session_attack(&s_van, ia1, 3, 2, &r_van) == REALMRUN_OK);
            CHECK(realmrun_session_attack(&s_on, ia2, 3, 2, &r_on) == REALMRUN_OK);
            realmrun_session_free(&s_van);
            realmrun_session_free(&s_on);
            if (r_van.outcome == REALMRUN_COMBAT_DEFENDER_WINS &&
                r_on.outcome == REALMRUN_COMBAT_ATTACKER_WINS) {
                hero_flip_seed = s;
                break;
            }
        }
        CHECK(hero_flip_seed != 0);

        for (int ci = 0; ci < 4; ci++) {
            realmrun_game_config gcfg;
            memset(&gcfg, 0, sizeof(gcfg));
            gcfg.seed           = hero_flip_seed;
            gcfg.start_treasury = 100;
            gcfg.codepatch      = all_cfgs[ci];
            gcfg.arms           = &def_arm;
            gcfg.arm_count      = 1;
            gcfg.her_records    = &hr_raw;
            gcfg.her_count      = 1;

            realmrun_session sess;
            memset(&sess, 0, sizeof(sess));
            CHECK(realmrun_session_init(&sess, scn, &gcfg) == REALMRUN_OK);
            realmrun_unit u_hero  = { 10, 10, REALMRUN_GAME_HERO_KIND_BASE, 0 };
            realmrun_unit u_guard = { 10, 10, 0, 0, 0, 0, 0, 0 };

            int idx_a = realmrun_stack_spawn(&sess.game.stacks, 1, 2, 2, REALMRUN_MOVE_LAND);
            int idx_d = realmrun_stack_spawn(&sess.game.stacks, 2, 3, 2, REALMRUN_MOVE_LAND);
            CHECK(realmrun_stack_add_unit(realmrun_stack_at(&sess.game.stacks, idx_a), u_hero) == REALMRUN_OK);
            CHECK(realmrun_stack_add_unit(realmrun_stack_at(&sess.game.stacks, idx_d), u_guard) == REALMRUN_OK);

            realmrun_combat_unit resolved_hero;
            realmrun_game_combat_unit_for_kind(&sess.game, REALMRUN_GAME_HERO_KIND_BASE, &resolved_hero);
            if (ci < 3) {
                CHECK(resolved_hero.hits == 1);
            } else {
                CHECK(resolved_hero.hits == 3);
                /* fix1: attaching hr_on (already transformed by realmrun_her_read_cfg)
                 * to g.her_records must also resolve to 3 hits, not 7. */
                sess.game.her_records = &hr_on;
                realmrun_game_combat_unit_for_kind(&sess.game, REALMRUN_GAME_HERO_KIND_BASE, &resolved_hero);
                CHECK(resolved_hero.hits == 3);
                sess.game.her_records = &hr_raw;
            }

            /* fix1: realmrun_game_combat_unit_for_kind must not re-apply
             * hero_base_hits or clamp_hits after g->combat_lookup already
             * received cp (including vanilla cfg == NULL). */
            sess.game.combat_lookup = test_combat_lookup_cb;
            realmrun_combat_unit cb_hero, cb_unit;
            realmrun_game_combat_unit_for_kind(&sess.game, 0, &cb_hero);
            realmrun_game_combat_unit_for_kind(&sess.game, 1, &cb_unit);
            if (ci < 3) {
                CHECK(cb_hero.hits == 1); /* vanilla base 1 */
                CHECK(cb_unit.hits == 9); /* not clamped to 4 in vanilla */
            } else {
                CHECK(cb_hero.hits == 3); /* transformed once (1 -> 3), NOT twice (3 -> 7) */
                CHECK(cb_unit.hits == 9); /* callback output respected verbatim */
            }
            sess.game.combat_lookup = NULL;

            realmrun_game_attack_result res;
            realmrun_game_refresh_side_fog(&sess.game, 1);
            CHECK(realmrun_session_attack(&sess, idx_a, 3, 2, &res) == REALMRUN_OK);
            if (ci < 3) {
                CHECK(res.outcome == REALMRUN_COMBAT_DEFENDER_WINS);
            } else {
                CHECK(res.outcome == REALMRUN_COMBAT_ATTACKER_WINS);
            }
            realmrun_session_free(&sess);
        }

        /* 3. L3 session/game combat outcome flip via F-11 unit max-hits cap (7):
         *    Defender .ARM has raw hits = 9 (strength = 10) vs attacker .ARM with
         *    hits = 7 (strength = 10). Under vanilla, defender has 9 HP; under
         *    F-11 (&on), defender is clamped to 7 HP. */
        uint8_t atk_buf[REALMRUN_ARM_SIZE], big_buf[REALMRUN_ARM_SIZE];
        memset(atk_buf, 0, sizeof(atk_buf));
        memset(big_buf, 0, sizeof(big_buf));
        memcpy(atk_buf + 0x00, "Slayer", 6);
        memcpy(atk_buf + 0x90, "slay", 4);
        atk_buf[REALMRUN_ARM_OFF_STATS + REALMRUN_ARM_STAT_STRENGTH] = 10;
        atk_buf[REALMRUN_ARM_OFF_STATS + REALMRUN_ARM_STAT_MOVE]     = 12;
        atk_buf[REALMRUN_ARM_OFF_STATS + REALMRUN_ARM_STAT_HITS]     = 7;
        atk_buf[REALMRUN_ARM_OFF_STATS + REALMRUN_ARM_STAT_BUILD]    = 2;

        memcpy(big_buf + 0x00, "Behemoth", 8);
        memcpy(big_buf + 0x90, "behe", 4);
        big_buf[REALMRUN_ARM_OFF_STATS + REALMRUN_ARM_STAT_STRENGTH] = 10;
        big_buf[REALMRUN_ARM_OFF_STATS + REALMRUN_ARM_STAT_MOVE]     = 12;
        big_buf[REALMRUN_ARM_OFF_STATS + REALMRUN_ARM_STAT_HITS]     = 9; /* >7 -> clamped to 7 when F-11 on */
        big_buf[REALMRUN_ARM_OFF_STATS + REALMRUN_ARM_STAT_BUILD]    = 4;

        realmrun_arm cap_arms[2];
        CHECK(realmrun_arm_read(atk_buf, sizeof(atk_buf), &cap_arms[0]) == REALMRUN_OK);
        CHECK(realmrun_arm_read(big_buf, sizeof(big_buf), &cap_arms[1]) == REALMRUN_OK);

        uint64_t flip_seed = 0;
        for (uint64_t s = 1; s < 200; s++) {
            realmrun_game_config c_van, c_on;
            memset(&c_van, 0, sizeof(c_van));
            c_van.seed           = s;
            c_van.start_treasury = 100;
            c_van.arms           = cap_arms;
            c_van.arm_count      = 2;
            c_on = c_van;
            c_on.codepatch = &on;

            realmrun_session s_van, s_on;
            memset(&s_van, 0, sizeof(s_van));
            memset(&s_on, 0, sizeof(s_on));
            CHECK(realmrun_session_init(&s_van, scn, &c_van) == REALMRUN_OK);
            CHECK(realmrun_session_init(&s_on, scn, &c_on) == REALMRUN_OK);
            realmrun_unit ua = { 10, 10, 0, 0, 0, 0, 0, 0 };
            realmrun_unit ud = { 10, 10, 1, 0, 0, 0, 0, 0 };
            int ia1 = realmrun_stack_spawn(&s_van.game.stacks, 1, 2, 2, REALMRUN_MOVE_LAND);
            int id1 = realmrun_stack_spawn(&s_van.game.stacks, 2, 3, 2, REALMRUN_MOVE_LAND);
            CHECK(realmrun_stack_add_unit(realmrun_stack_at(&s_van.game.stacks, ia1), ua) == REALMRUN_OK);
            CHECK(realmrun_stack_add_unit(realmrun_stack_at(&s_van.game.stacks, id1), ud) == REALMRUN_OK);
            int ia2 = realmrun_stack_spawn(&s_on.game.stacks, 1, 2, 2, REALMRUN_MOVE_LAND);
            int id2 = realmrun_stack_spawn(&s_on.game.stacks, 2, 3, 2, REALMRUN_MOVE_LAND);
            CHECK(realmrun_stack_add_unit(realmrun_stack_at(&s_on.game.stacks, ia2), ua) == REALMRUN_OK);
            CHECK(realmrun_stack_add_unit(realmrun_stack_at(&s_on.game.stacks, id2), ud) == REALMRUN_OK);

            realmrun_game_attack_result r_van, r_on;
            realmrun_game_refresh_side_fog(&s_van.game, 1);
            realmrun_game_refresh_side_fog(&s_on.game, 1);
            CHECK(realmrun_session_attack(&s_van, ia1, 3, 2, &r_van) == REALMRUN_OK);
            CHECK(realmrun_session_attack(&s_on, ia2, 3, 2, &r_on) == REALMRUN_OK);
            realmrun_session_free(&s_van);
            realmrun_session_free(&s_on);
            if (r_van.outcome == REALMRUN_COMBAT_DEFENDER_WINS &&
                r_on.outcome == REALMRUN_COMBAT_ATTACKER_WINS) {
                flip_seed = s;
                break;
            }
        }
        CHECK(flip_seed != 0);

        for (int ci = 0; ci < 4; ci++) {
            realmrun_game_config gcfg;
            memset(&gcfg, 0, sizeof(gcfg));
            gcfg.seed           = flip_seed;
            gcfg.start_treasury = 100;
            gcfg.codepatch      = all_cfgs[ci];
            gcfg.arms           = cap_arms;
            gcfg.arm_count      = 2;

            realmrun_session sess;
            memset(&sess, 0, sizeof(sess));
            CHECK(realmrun_session_init(&sess, scn, &gcfg) == REALMRUN_OK);

            /* fix2: realmrun_game_combat_unit_for_kind must NOT clamp .ARM hits
             * to the vanilla cap (4) when cfg is NULL or F-11 is off; vanilla
             * must stay identical to main's realmrun_combat_unit_from_arm. */
            realmrun_combat_unit cu_atk, cu_big;
            realmrun_game_combat_unit_for_kind(&sess.game, 0, &cu_atk);
            realmrun_game_combat_unit_for_kind(&sess.game, 1, &cu_big);
            CHECK(cu_atk.hits == 7);
            if (ci < 3) {
                CHECK(cu_big.hits == 9); /* unclamped 9 in vanilla (NULL / moff / hp_off) */
            } else {
                CHECK(cu_big.hits == 7); /* clamped to 7 when F-11 is active */
            }

            realmrun_unit ua = { 10, 10, 0, 0, 0, 0, 0, 0 };
            realmrun_unit ud = { 10, 10, 1, 0, 0, 0, 0, 0 };
            int ia = realmrun_stack_spawn(&sess.game.stacks, 1, 2, 2, REALMRUN_MOVE_LAND);
            int id = realmrun_stack_spawn(&sess.game.stacks, 2, 3, 2, REALMRUN_MOVE_LAND);
            CHECK(realmrun_stack_add_unit(realmrun_stack_at(&sess.game.stacks, ia), ua) == REALMRUN_OK);
            CHECK(realmrun_stack_add_unit(realmrun_stack_at(&sess.game.stacks, id), ud) == REALMRUN_OK);
            realmrun_game_attack_result res;
            realmrun_game_refresh_side_fog(&sess.game, 1);
            CHECK(realmrun_session_attack(&sess, ia, 3, 2, &res) == REALMRUN_OK);
            if (ci < 3) {
                CHECK(res.outcome == REALMRUN_COMBAT_DEFENDER_WINS);
            } else {
                CHECK(res.outcome == REALMRUN_COMBAT_ATTACKER_WINS);
            }
            realmrun_session_free(&sess);
        }

        cleanup_scn_fixture(scn, dir);
    }

    /* ---------------- T-M5-05 L1/L3 game-loop wiring: F-12 (`neutrals`) ---- */
    {
        /* Build 3 neutral cities at levels 1, 2, 3 (plus 2 player cities) on a
         * synthetic map. Each neutral city has 1 producible slot whose unit has
         * base strength 2 (via .ARM).
         * - Vanilla targets (2, 4, 6) -> 1, 2, 3 garrison units (strength sum 2, 4, 6).
         * - W3CP F-12 targets (3, 6, 10) -> 2, 3, 5 garrison units (strength sum 4, 6, 10). */
        uint8_t garrison_buf[REALMRUN_ARM_SIZE];
        memset(garrison_buf, 0, sizeof(garrison_buf));
        memcpy(garrison_buf + 0x00, "Militia", 7);
        memcpy(garrison_buf + 0x90, "mili", 4);
        garrison_buf[REALMRUN_ARM_OFF_STATS + REALMRUN_ARM_STAT_STRENGTH] = 2;
        garrison_buf[REALMRUN_ARM_OFF_STATS + REALMRUN_ARM_STAT_MOVE]     = 10;
        garrison_buf[REALMRUN_ARM_OFF_STATS + REALMRUN_ARM_STAT_HITS]     = 2;
        garrison_buf[REALMRUN_ARM_OFF_STATS + REALMRUN_ARM_STAT_BUILD]    = 2;
        realmrun_arm g_arm;
        CHECK(realmrun_arm_read(garrison_buf, sizeof(garrison_buf), &g_arm) == REALMRUN_OK);

        unit_test_city_spec cities[5] = {
            { "Neu1", 1, 1, 100, 1, REALMRUN_SIDE_NEUTRAL, "mili" },
            { "Neu2", 2, 1, 100, 2, REALMRUN_SIDE_NEUTRAL, "mili" },
            { "Neu3", 3, 1, 100, 3, REALMRUN_SIDE_NEUTRAL, "mili" },
            { "P1",   5, 5, 100, 2, 1,                     "mili" },
            { "P2",   6, 6, 100, 2, 2,                     "mili" },
        };
        char dir[1024];
        realmrun_scenario *scn = open_scn_fixture(dir, 8, 8, cities, 5);

        /* When strong_neutrals == 0 (default), no neutral stacks are spawned even with &on. */
        {
            realmrun_game_config gcfg;
            memset(&gcfg, 0, sizeof(gcfg));
            gcfg.seed           = 99;
            gcfg.start_treasury = 100;
            gcfg.codepatch      = &on;
            gcfg.arms           = &g_arm;
            gcfg.arm_count      = 1;

            realmrun_session sess;
            memset(&sess, 0, sizeof(sess));
            CHECK(realmrun_session_init(&sess, scn, &gcfg) == REALMRUN_OK);
            CHECK(count_live_stacks(&sess.game.stacks) == 0);
            realmrun_session_free(&sess);
        }

        /* When strong_neutrals == 1:
         * - NULL, master off, neutrals off -> vanilla counts 1, 2, 3 (sums 2, 4, 6).
         * - &on (master on + neutrals on) -> W3CP counts 2, 3, 5 (sums 4, 6, 10). */
        const realmrun_codepatch *neu_cfgs[4] = { NULL, &moff, &neu_off, &on };
        for (int ci = 0; ci < 4; ci++) {
            realmrun_game_config gcfg;
            memset(&gcfg, 0, sizeof(gcfg));
            gcfg.seed            = 99;
            gcfg.start_treasury  = 100;
            gcfg.codepatch       = neu_cfgs[ci];
            gcfg.arms            = &g_arm;
            gcfg.arm_count       = 1;
            gcfg.strong_neutrals = 1;

            realmrun_session sess;
            memset(&sess, 0, sizeof(sess));
            CHECK(realmrun_session_init(&sess, scn, &gcfg) == REALMRUN_OK);
            CHECK(count_live_stacks(&sess.game.stacks) == 3);

            const realmrun_stack *s1 = find_stack_at(&sess.game.stacks, 1, 1);
            const realmrun_stack *s2 = find_stack_at(&sess.game.stacks, 2, 1);
            const realmrun_stack *s3 = find_stack_at(&sess.game.stacks, 3, 1);
            CHECK(s1 != NULL && s2 != NULL && s3 != NULL);

            if (ci < 3) {
                CHECK(s1->count == 1); /* sum = 2 >= 2 */
                CHECK(s2->count == 2); /* sum = 4 >= 4 */
                CHECK(s3->count == 3); /* sum = 6 >= 6 */
            } else {
                CHECK(s1->count == 2); /* sum = 4 >= 3 */
                CHECK(s2->count == 3); /* sum = 6 >= 6 */
                CHECK(s3->count == 5); /* sum = 10 >= 10 */
            }
            realmrun_session_free(&sess);
        }

        cleanup_scn_fixture(scn, dir);
    }

    /* ---------------- fix4: city prod tag -> g->arms index resolution ------ */
    {
        /* Two .ARM records where arms[0] is weak ("weak", str 1, hits 1) and
         * arms[1] is strong ("elvn", str 9, hits 6). City 0 (owned by side 1)
         * and neutral City 2 have only 1 production slot: prod[0] = "elvn"
         * (city slot 0, which resolves to arms[1], NOT arms[0]). */
        uint8_t weak_buf[REALMRUN_ARM_SIZE], elvn_buf[REALMRUN_ARM_SIZE];
        memset(weak_buf, 0, sizeof(weak_buf));
        memset(elvn_buf, 0, sizeof(elvn_buf));
        memcpy(weak_buf + 0x00, "Peasant", 7);
        memcpy(weak_buf + 0x90, "weak", 4);
        weak_buf[REALMRUN_ARM_OFF_STATS + REALMRUN_ARM_STAT_STRENGTH] = 1;
        weak_buf[REALMRUN_ARM_OFF_STATS + REALMRUN_ARM_STAT_MOVE]     = 10;
        weak_buf[REALMRUN_ARM_OFF_STATS + REALMRUN_ARM_STAT_HITS]     = 1;
        weak_buf[REALMRUN_ARM_OFF_STATS + REALMRUN_ARM_STAT_BUILD]    = 1;

        memcpy(elvn_buf + 0x00, "ElvenLord", 9);
        memcpy(elvn_buf + 0x90, "elvn", 4);
        elvn_buf[REALMRUN_ARM_OFF_STATS + REALMRUN_ARM_STAT_STRENGTH] = 9;
        elvn_buf[REALMRUN_ARM_OFF_STATS + REALMRUN_ARM_STAT_MOVE]     = 16;
        elvn_buf[REALMRUN_ARM_OFF_STATS + REALMRUN_ARM_STAT_HITS]     = 6;
        elvn_buf[REALMRUN_ARM_OFF_STATS + REALMRUN_ARM_STAT_BUILD]    = 1;

        realmrun_arm arms_pair[2];
        CHECK(realmrun_arm_read(weak_buf, sizeof(weak_buf), &arms_pair[0]) == REALMRUN_OK);
        CHECK(realmrun_arm_read(elvn_buf, sizeof(elvn_buf), &arms_pair[1]) == REALMRUN_OK);

        unit_test_city_spec tag_cities[3] = {
            { "ElvCity", 1, 1, 100, 1, 1,                     "elvn" },
            { "FoeCity", 6, 6, 100, 1, 2,                     "weak" },
            { "NeuElv",  3, 3, 100, 1, REALMRUN_SIDE_NEUTRAL, "elvn" },
        };
        char dir[1024];
        realmrun_scenario *scn = open_scn_fixture(dir, 8, 8, tag_cities, 3);

        /* Vanilla with arms == NULL and cfg == NULL: u.kind is the city slot 0. */
        {
            realmrun_game_config vcfg;
            memset(&vcfg, 0, sizeof(vcfg));
            vcfg.seed           = 42;
            vcfg.start_treasury = 200;
            vcfg.codepatch      = NULL;
            vcfg.arms           = NULL;
            vcfg.arm_count      = 0;

            realmrun_game vg;
            CHECK(realmrun_game_init(&vg, scn, &vcfg) == REALMRUN_OK);
            CHECK(realmrun_game_select_production(&vg, 0, 0) == REALMRUN_OK);
            vg.cities.cities[0].turns_left = 1;
            realmrun_game_begin_turn(&vg);
            const realmrun_stack *vs = find_stack_at(&vg.stacks, 1, 1);
            CHECK(vs != NULL && vs->count == 1);
            CHECK(vs->units[0].kind == 0); /* city slot 0 in vanilla */
            realmrun_combat_unit vcu;
            realmrun_game_combat_unit_for_kind(&vg, vs->units[0].kind, &vcu);
            CHECK(vcu.strength == REALMRUN_GAME_UNIT_STRENGTH);
            CHECK(vcu.hits == REALMRUN_GAME_UNIT_HITS);
            realmrun_game_free(&vg);
        }

        /* With arms attached (tested under both cfg == NULL and cfg == &on):
         * City 0 slot 0 ("elvn") and neutral City 2 slot 0 ("elvn") spawn units
         * with u.kind == 1 (arms_pair[1]), resolving to strength 9 / hits 6 in
         * combat, and preserving u.kind across save/load without format change. */
        const realmrun_codepatch *tag_cfgs[2] = { NULL, &on };
        for (int ci = 0; ci < 2; ci++) {
            realmrun_game_config gcfg;
            memset(&gcfg, 0, sizeof(gcfg));
            gcfg.seed            = 42;
            gcfg.start_treasury  = 200;
            gcfg.codepatch       = tag_cfgs[ci];
            gcfg.arms            = arms_pair;
            gcfg.arm_count       = 2;
            gcfg.strong_neutrals = 1;

            realmrun_game g;
            CHECK(realmrun_game_init(&g, scn, &gcfg) == REALMRUN_OK);

            /* Neutral City 2 ("elvn", str 9 >= target 2 or 3) spawned 1 unit with kind == 1. */
            const realmrun_stack *ns = find_stack_at(&g.stacks, 3, 3);
            CHECK(ns != NULL && ns->count == 1);
            CHECK(ns->units[0].kind == 1);

            /* Side 1 City 0 produces slot 0 ("elvn") -> spawned unit has kind == 1. */
            CHECK(realmrun_game_select_production(&g, 0, 0) == REALMRUN_OK);
            realmrun_game_begin_turn(&g);
            const realmrun_stack *ps = find_stack_at(&g.stacks, 1, 1);
            CHECK(ps != NULL && ps->count == 1);
            CHECK(ps->units[0].kind == 1);

            realmrun_combat_unit cu;
            realmrun_game_combat_unit_for_kind(&g, ps->units[0].kind, &cu);
            CHECK(cu.strength == 9 && cu.hits == 6);

            /* Save + load round-trip preserves u.kind == 1 and combat stats. */
            size_t need = realmrun_game_save_size(&g);
            uint8_t *sbuf = malloc(need);
            CHECK(sbuf != NULL);
            size_t written = 0;
            CHECK(realmrun_game_save(&g, sbuf, need, &written) == REALMRUN_OK);
            CHECK(written == need);

            realmrun_game loaded;
            memset(&loaded, 0, sizeof(loaded));
            CHECK(realmrun_game_load(&loaded, sbuf, written, g.map, &gcfg) == REALMRUN_OK);
            const realmrun_stack *lps = find_stack_at(&loaded.stacks, 1, 1);
            CHECK(lps != NULL && lps->count == 1 && lps->units[0].kind == 1);
            realmrun_combat_unit lcu;
            realmrun_game_combat_unit_for_kind(&loaded, lps->units[0].kind, &lcu);
            CHECK(lcu.strength == 9 && lcu.hits == 6);

            free(sbuf);
            realmrun_game_free(&loaded);
            realmrun_game_free(&g);
        }

        cleanup_scn_fixture(scn, dir);
    }

    TEST_EXIT();
}
