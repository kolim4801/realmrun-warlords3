/* SPDX-License-Identifier: GPL-3.0-or-later */
/* L1 tests for W3CP F-19 (`map-view`: sage map-reveal forced to the top tier
 * VeryHigh) and F-20 (`production-time`, default OFF: min production time 1->2
 * turns + the merc/ally reward production-point table), reimplemented from
 * FORMATS §S-M5-W3CP rows F-19/F-20 + §S-M5-01 RuinSageMapSize on top of
 * codepatch.{c,h} (BACKLOG 12k). Each helper tested on / group-off / master-off
 * / NULL; F-20 OFF by default (even with the master on); F-19 a no-op when the
 * rules tier is already VeryHigh (the Frontier case). The F-20 min production
 * time is also checked through its city wiring (realmrun_city_restart_timed).
 * All fixtures synthetic -- no gamedata, no W3CP files, no original numbers (the
 * W3CP behaviour values are reimplemented from the spec prose; the vanilla values
 * are the spec's documented vanilla tier / minimum / table rows). */
#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE
#include "test_util.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../src/core/ai.h"
#include "../src/core/city.h"
#include "../src/core/codepatch.h"
#include "../src/core/codepatch_misc.h"
#include "../src/core/fog.h"
#include "../src/core/game.h"
#include "../src/core/hero.h"
#include "../src/core/records.h"
#include "../src/core/rng.h"
#include "../src/core/ruin.h"
#include "../src/core/rules.h"
#include "../src/core/scenario.h"
#include "../src/core/session.h"
#include "../src/core/spell.h"

/* ------------------------------------------------------------------ */
/* cfg builders                                                        */
/* ------------------------------------------------------------------ */

/* W3CP shipped defaults: master on, every group on EXCEPT production-time
 * (so F-19 is active by default, F-20 is NOT). */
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

/* Master on and production-time forced ON -- F-20 is default off, so this is the
 * only way to make F-20 active. */
static realmrun_codepatch cfg_f20_on(void)
{
    realmrun_codepatch c = cfg_on();
    c.group[REALMRUN_CODEPATCH_G_PRODUCTION_TIME] = 1;
    return c;
}

/* A unit-lookup fixing build_turns to the user-provided value (via *user). */
static void lookup_turns(const char *tag, realmrun_unit_spec *out, void *user)
{
    (void)tag;
    out->gold_cost   = 1;
    out->build_turns = (uint16_t)(*(const int *)user);
    out->move_max    = 1;
    out->move_type   = 0;
}

/* A one-slot producing city with its production selected (turns_left loaded). */
static realmrun_city producing_city(int build_turns)
{
    realmrun_city c;
    memset(&c, 0, sizeof(c));
    c.prod_count = 1;
    strcpy(c.prod[0], "x");
    c.selected = -1;
    realmrun_city_select(&c, 0, lookup_turns, &build_turns);
    return c;
}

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

static realmrun_scenario *open_misc_scn(char *dir_out, unsigned W, unsigned H,
                                        const char *prod_tag)
{
    char tmpl[1024];
    const char *tmpdir = getenv("TMPDIR");
    int len = snprintf(tmpl, sizeof(tmpl), "%s/realmrun-cpmisc-XXXXXX",
                       tmpdir && *tmpdir ? tmpdir : ".");
    CHECK(len >= 0 && (size_t)len < sizeof(tmpl));
    if (len < 0 || (size_t)len >= sizeof(tmpl)) return NULL;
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

    size_t clen = 2 + 2 * REALMRUN_CITY_STRIDE;
    uint8_t *city = calloc(1, clen);
    put_u16le(city, 0, 2);
    for (int i = 0; i < 2; i++) {
        uint8_t *r = city + 2 + (size_t)i * REALMRUN_CITY_STRIDE;
        memcpy(r, i == 0 ? "One" : "Two", 3);
        put_u16le(r, REALMRUN_CITY_X, (uint16_t)(i == 0 ? 1 : (W - 2)));
        put_u16le(r, REALMRUN_CITY_Y, (uint16_t)(i == 0 ? 1 : (H - 2)));
        r[REALMRUN_CITY_OFF_DEFENCE] = 100;
        r[REALMRUN_CITY_OFF_LEVEL]   = 2;
        r[REALMRUN_CITY_OFF_INCOME]  = 100;
        r[REALMRUN_CITY_OFF_OWNER]   = (uint8_t)(i + 1);
        const char *tag = prod_tag ? prod_tag : "sct1";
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

static void cleanup_misc_scn(realmrun_scenario *scn, const char *dir)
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

static int count_side_stacks(const realmrun_stack_pool *p, int side)
{
    int n = 0;
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        if (p->stacks[i].used && p->stacks[i].side == side) n++;
    }
    return n;
}

int main(void)
{
    const realmrun_codepatch on = cfg_on();            /* F-07 on, F-19 on, F-20 off */
    const realmrun_codepatch moff = cfg_master_off();
    const realmrun_codepatch mv_off = cfg_group_off(REALMRUN_CODEPATCH_G_MAP_VIEW);
    const realmrun_codepatch pt_off = cfg_group_off(REALMRUN_CODEPATCH_G_PRODUCTION_TIME);
    const realmrun_codepatch ai_off = cfg_group_off(REALMRUN_CODEPATCH_G_AI_SKILLS);
    const realmrun_codepatch f20 = cfg_f20_on();       /* F-20 active */

    /* ---------------- F-19 sage map size: tier resolver ------------------- */
    {
        /* F-19 active (default): any rules tier is forced to the top VeryHigh. */
        CHECK(realmrun_codepatch_sage_map_size(&on, REALMRUN_TIER_UNSET) == REALMRUN_TIER_VERYHIGH);
        CHECK(realmrun_codepatch_sage_map_size(&on, REALMRUN_TIER_LOW) == REALMRUN_TIER_VERYHIGH);
        CHECK(realmrun_codepatch_sage_map_size(&on, REALMRUN_TIER_AVERAGE) == REALMRUN_TIER_VERYHIGH);
        /* No-op when the rules already set the top tier (the Frontier preset):
         * VeryHigh in -> VeryHigh out, fix on. */
        CHECK(realmrun_codepatch_sage_map_size(&on, REALMRUN_TIER_VERYHIGH) == REALMRUN_TIER_VERYHIGH);

        /* Off / master-off / group-off / NULL: the rules tier is returned
         * unchanged (vanilla). */
        CHECK(realmrun_codepatch_sage_map_size(&moff, REALMRUN_TIER_AVERAGE) == REALMRUN_TIER_AVERAGE);
        CHECK(realmrun_codepatch_sage_map_size(&moff, REALMRUN_TIER_VERYHIGH) == REALMRUN_TIER_VERYHIGH);
        CHECK(realmrun_codepatch_sage_map_size(&mv_off, REALMRUN_TIER_AVERAGE) == REALMRUN_TIER_AVERAGE);
        CHECK(realmrun_codepatch_sage_map_size(&mv_off, REALMRUN_TIER_LOW) == REALMRUN_TIER_LOW);
        CHECK(realmrun_codepatch_sage_map_size(NULL, REALMRUN_TIER_AVERAGE) == REALMRUN_TIER_AVERAGE);
        CHECK(realmrun_codepatch_sage_map_size(NULL, REALMRUN_TIER_VERYLOW) == REALMRUN_TIER_VERYLOW);
        /* Off + already-top is also unchanged (both no-op directions). */
        CHECK(realmrun_codepatch_sage_map_size(&mv_off, REALMRUN_TIER_VERYHIGH) == REALMRUN_TIER_VERYHIGH);
    }

    /* ---------------- F-20 min production time: OFF BY DEFAULT ------------- */
    {
        /* F-20 is default off even with the master on -> vanilla minimum 1. */
        CHECK(realmrun_codepatch_min_production_time(&on) == REALMRUN_CODEPATCH_MIN_PROD_TIME_VANILLA);
        CHECK(realmrun_codepatch_min_production_time(&on) == 1);
        CHECK(realmrun_codepatch_min_production_time(&pt_off) == 1);
        CHECK(realmrun_codepatch_min_production_time(&moff) == 1);
        CHECK(realmrun_codepatch_min_production_time(NULL) == 1);
        /* Only an explicitly-on production-time group makes it the W3CP 2. */
        CHECK(realmrun_codepatch_min_production_time(&f20) == REALMRUN_CODEPATCH_MIN_PROD_TIME_W3CP);
        CHECK(realmrun_codepatch_min_production_time(&f20) == 2);

        /* clamp is a FLOOR: below-min raised, at/above unchanged. */
        CHECK(realmrun_codepatch_clamp_production_time(&f20, 0) == 2);
        CHECK(realmrun_codepatch_clamp_production_time(&f20, 1) == 2);
        CHECK(realmrun_codepatch_clamp_production_time(&f20, 2) == 2);
        CHECK(realmrun_codepatch_clamp_production_time(&f20, 5) == 5);
        CHECK(realmrun_codepatch_clamp_production_time(&f20, -3) == 2); /* floor, never below */
        /* Vanilla floor is 1 (F-20 off / NULL / master-off). */
        CHECK(realmrun_codepatch_clamp_production_time(&on, 0) == 1);
        CHECK(realmrun_codepatch_clamp_production_time(&on, 1) == 1);
        CHECK(realmrun_codepatch_clamp_production_time(&on, 3) == 3);
        CHECK(realmrun_codepatch_clamp_production_time(&moff, 1) == 1);
        CHECK(realmrun_codepatch_clamp_production_time(NULL, 0) == 1);
        CHECK(realmrun_codepatch_clamp_production_time(NULL, 4) == 4);

        /* 12k-fix: F-20 .ARM @0x9d load-time unconditional +1 build_turns hook
         * (realmrun_codepatch_arm_build_turns), separate from the 1 -> 2
         * minimum floor above:
         * (1) with F-20 disabled (including default realmrun_codepatch_defaults(),
         *     pt_off, moff, and NULL), raw_build_turns 1..5 is returned unchanged;
         * (2) with F-20 enabled (&f20), raw_build_turns 1, 2, 3, 4, 5 becomes
         *     2, 3, 4, 5, 6 (unconditional +1, no upper clamp). */
        for (int raw = 1; raw <= 5; raw++) {
            CHECK(realmrun_codepatch_arm_build_turns(&on, raw) == raw);
            CHECK(realmrun_codepatch_arm_build_turns(&pt_off, raw) == raw);
            CHECK(realmrun_codepatch_arm_build_turns(&moff, raw) == raw);
            CHECK(realmrun_codepatch_arm_build_turns(NULL, raw) == raw);
            CHECK(realmrun_codepatch_arm_build_turns(&f20, raw) == raw + 1);
        }
    }

    /* ---------------- F-20 reward production-point table ------------------ */
    {
        /* Vanilla rows (F-20 off / NULL / master-off): the spec's stated values. */
        static const int VAN[REALMRUN_CODEPATCH_REWARD_DIFFICULTY_COUNT]
                            [REALMRUN_CODEPATCH_REWARD_COLS] = {
            { 3,  4,  5,  6,  7  },
            { 8,  10, 12, 14, 16 },
            { 12, 14, 16, 20, 24 },
        };
        /* W3CP rows (F-20 active): easy/medium changed, hard unchanged. */
        static const int W3[REALMRUN_CODEPATCH_REWARD_DIFFICULTY_COUNT]
                           [REALMRUN_CODEPATCH_REWARD_COLS] = {
            { 2,  3,  4,  5,  6  },
            { 6,  7,  8,  10, 12 },
            { 12, 14, 16, 20, 24 },
        };
        for (int d = 0; d < REALMRUN_CODEPATCH_REWARD_DIFFICULTY_COUNT; d++) {
            for (int col = 0; col < REALMRUN_CODEPATCH_REWARD_COLS; col++) {
                CHECK(realmrun_codepatch_reward_points(&on, d, col) == VAN[d][col]);
                CHECK(realmrun_codepatch_reward_points(&pt_off, d, col) == VAN[d][col]);
                CHECK(realmrun_codepatch_reward_points(&moff, d, col) == VAN[d][col]);
                CHECK(realmrun_codepatch_reward_points(NULL, d, col) == VAN[d][col]);
                CHECK(realmrun_codepatch_reward_points(&f20, d, col) == W3[d][col]);
            }
        }
        /* The hard row is identical in both tables. */
        for (int col = 0; col < REALMRUN_CODEPATCH_REWARD_COLS; col++)
            CHECK(realmrun_codepatch_reward_points(&on, REALMRUN_CODEPATCH_REWARD_HARD, col) ==
                  realmrun_codepatch_reward_points(&f20, REALMRUN_CODEPATCH_REWARD_HARD, col));

        /* Out-of-range difficulty / col -> -1 sentinel. */
        CHECK(realmrun_codepatch_reward_points(&f20, -1, 0) == -1);
        CHECK(realmrun_codepatch_reward_points(&f20, REALMRUN_CODEPATCH_REWARD_DIFFICULTY_COUNT, 0) == -1);
        CHECK(realmrun_codepatch_reward_points(&f20, 0, -1) == -1);
        CHECK(realmrun_codepatch_reward_points(&f20, 0, REALMRUN_CODEPATCH_REWARD_COLS) == -1);
        CHECK(realmrun_codepatch_reward_points(NULL, 0, REALMRUN_CODEPATCH_REWARD_COLS) == -1);
    }

    /* ---------------- F-20 wiring: realmrun_city_restart_timed ------------- */
    {
        int bt1 = 1, bt3 = 3;

        /* A 1-turn build: vanilla keeps 1, F-20 floors to 2. */
        realmrun_city c = producing_city(bt1);
        CHECK(c.turns_left == 1); /* select loaded the raw build timer */
        realmrun_city_restart_timed(&c, lookup_turns, &bt1, &on);   /* F-20 off */
        CHECK(c.turns_left == 1);
        realmrun_city_restart_timed(&c, lookup_turns, &bt1, NULL);  /* vanilla */
        CHECK(c.turns_left == 1);
        realmrun_city_restart_timed(&c, lookup_turns, &bt1, &moff); /* master off */
        CHECK(c.turns_left == 1);
        realmrun_city_restart_timed(&c, lookup_turns, &bt1, &f20);  /* F-20 on -> 2 */
        CHECK(c.turns_left == 2);

        /* A 3-turn build is above the F-20 minimum -> floor leaves it at 3. */
        realmrun_city c3 = producing_city(bt3);
        realmrun_city_restart_timed(&c3, lookup_turns, &bt3, &f20);
        CHECK(c3.turns_left == 3);

        /* No selection: restart is a no-op and the F-20 floor must NOT raise a
         * non-producing city's timer above 0. */
        realmrun_city idle;
        memset(&idle, 0, sizeof(idle));
        idle.selected = -1;
        idle.turns_left = 0;
        realmrun_city_restart_timed(&idle, lookup_turns, &bt1, &f20);
        CHECK(idle.turns_left == 0);

        /* NULL city is a safe no-op (no crash). */
        realmrun_city_restart_timed(NULL, lookup_turns, &bt1, &f20);
    }

    /* ---------------- F-07 (`ai-skills`) slice 12f ------------------------ */
    {
        /* (1) Movement upgrade weight (`realmrun_move_upgrade_weight`):
         *   - Vanilla (NULL, master off, ai-skills group off):
         *     `15 * move_pts` (`move < 15`), `10 * move_pts` (`15..18`),
         *     `5 * move_pts` (`>= 19`).
         *   - F-07 (`&on`):
         *     `7 * move_pts` (`move < 20`), `4 * move_pts` (`20..29`),
         *     `2 * move_pts` (`>= 30`). */
        const realmrun_codepatch *van_cfgs[3] = { NULL, &moff, &ai_off };
        for (int ci = 0; ci < 3; ci++) {
            const realmrun_codepatch *vc = van_cfgs[ci];
            /* Vanilla threshold edges: <15 (0, 14), 15..18 (15, 18), >=19 (19, 20, 29, 30) */
            CHECK(realmrun_move_upgrade_weight(vc, 10, 0)  == 150);
            CHECK(realmrun_move_upgrade_weight(vc, 10, 14) == 150);
            CHECK(realmrun_move_upgrade_weight(vc, 10, 15) == 100);
            CHECK(realmrun_move_upgrade_weight(vc, 10, 18) == 100);
            CHECK(realmrun_move_upgrade_weight(vc, 10, 19) == 50);
            CHECK(realmrun_move_upgrade_weight(vc, 10, 20) == 50);
            CHECK(realmrun_move_upgrade_weight(vc, 10, 29) == 50);
            CHECK(realmrun_move_upgrade_weight(vc, 10, 30) == 50);
            /* Non-10 base_weight scaling */
            CHECK(realmrun_move_upgrade_weight(vc, 4, 14) == 60);
            CHECK(realmrun_move_upgrade_weight(vc, 4, 15) == 40);
            CHECK(realmrun_move_upgrade_weight(vc, 4, 19) == 20);
        }

        /* F-07 active (`&on`) threshold edges: <20 (0, 14, 15, 18, 19), 20..29 (20, 29), >=30 (30, 31) */
        CHECK(realmrun_move_upgrade_weight(&on, 10, 0)  == 70);
        CHECK(realmrun_move_upgrade_weight(&on, 10, 14) == 70);
        CHECK(realmrun_move_upgrade_weight(&on, 10, 15) == 70);
        CHECK(realmrun_move_upgrade_weight(&on, 10, 18) == 70);
        CHECK(realmrun_move_upgrade_weight(&on, 10, 19) == 70);
        CHECK(realmrun_move_upgrade_weight(&on, 10, 20) == 40);
        CHECK(realmrun_move_upgrade_weight(&on, 10, 29) == 40);
        CHECK(realmrun_move_upgrade_weight(&on, 10, 30) == 20);
        CHECK(realmrun_move_upgrade_weight(&on, 10, 31) == 20);
        CHECK(realmrun_move_upgrade_weight(&on, 4, 19)  == 28);
        CHECK(realmrun_move_upgrade_weight(&on, 4, 20)  == 16);
        CHECK(realmrun_move_upgrade_weight(&on, 4, 30)  == 8);

        /* (2) Warding upgrade weight (`realmrun_warding_upgrade_weight`):
         *   - Vanilla: `6 / 5 / 3` per tier (`< 0x0a00` / `0x0a00..0x0dff` / `>= 0x0e00`).
         *   - F-07: flat `5 * warding_pts` across all tiers and bit patterns. */
        CHECK(realmrun_warding_tier_from_bits(0x0000) == REALMRUN_WARDING_TIER_LOW);
        CHECK(realmrun_warding_tier_from_bits(0x0800) == REALMRUN_WARDING_TIER_LOW);
        CHECK(realmrun_warding_tier_from_bits(0x09ff) == REALMRUN_WARDING_TIER_LOW);
        CHECK(realmrun_warding_tier_from_bits(0x0a00) == REALMRUN_WARDING_TIER_MID);
        CHECK(realmrun_warding_tier_from_bits(0x0c00) == REALMRUN_WARDING_TIER_MID);
        CHECK(realmrun_warding_tier_from_bits(0x0dff) == REALMRUN_WARDING_TIER_MID);
        CHECK(realmrun_warding_tier_from_bits(0x0e00) == REALMRUN_WARDING_TIER_HIGH);
        CHECK(realmrun_warding_tier_from_bits(0x1e00) == REALMRUN_WARDING_TIER_HIGH);
        CHECK(realmrun_warding_tier_from_bits(0xffff) == REALMRUN_WARDING_TIER_HIGH);

        for (int ci = 0; ci < 3; ci++) {
            const realmrun_codepatch *vc = van_cfgs[ci];
            /* By tier enum (0, 1, 2) */
            CHECK(realmrun_warding_upgrade_weight(vc, 10, REALMRUN_WARDING_TIER_LOW)  == 60);
            CHECK(realmrun_warding_upgrade_weight(vc, 10, REALMRUN_WARDING_TIER_MID)  == 50);
            CHECK(realmrun_warding_upgrade_weight(vc, 10, REALMRUN_WARDING_TIER_HIGH) == 30);
            /* By packed hero upgrade bits (`bits & 0x1e00` threshold edges) */
            CHECK(realmrun_warding_upgrade_weight_from_bits(vc, 10, 0x0000) == 60);
            CHECK(realmrun_warding_upgrade_weight_from_bits(vc, 10, 0x0800) == 60);
            CHECK(realmrun_warding_upgrade_weight_from_bits(vc, 10, 0x0a00) == 50);
            CHECK(realmrun_warding_upgrade_weight_from_bits(vc, 10, 0x0c00) == 50);
            CHECK(realmrun_warding_upgrade_weight_from_bits(vc, 10, 0x0e00) == 30);
            CHECK(realmrun_warding_upgrade_weight_from_bits(vc, 10, 0x1e00) == 30);
            /* non-warding upgrade bits are ignored (review PR100) */
            CHECK(realmrun_warding_upgrade_weight_from_bits(vc, 10, 0x0001) == 60);
            CHECK(realmrun_warding_upgrade_weight_from_bits(vc, 10, 0x0020) == 60);
            CHECK(realmrun_warding_upgrade_weight_from_bits(vc, 10, 0xe1ff) == 60);
            CHECK(realmrun_warding_upgrade_weight_from_bits(vc, 10, 0x0a01) == 50);
            /* Non-10 base_weight */
            CHECK(realmrun_warding_upgrade_weight(vc, 3, REALMRUN_WARDING_TIER_LOW)  == 18);
            CHECK(realmrun_warding_upgrade_weight(vc, 3, REALMRUN_WARDING_TIER_MID)  == 15);
            CHECK(realmrun_warding_upgrade_weight(vc, 3, REALMRUN_WARDING_TIER_HIGH) == 9);
        }

        /* F-07 active (`&on`): flat 5 * warding_pts across all tiers & bit patterns */
        CHECK(realmrun_warding_upgrade_weight(&on, 10, REALMRUN_WARDING_TIER_LOW)  == 50);
        CHECK(realmrun_warding_upgrade_weight(&on, 10, REALMRUN_WARDING_TIER_MID)  == 50);
        CHECK(realmrun_warding_upgrade_weight(&on, 10, REALMRUN_WARDING_TIER_HIGH) == 50);
        CHECK(realmrun_warding_upgrade_weight_from_bits(&on, 10, 0x0000) == 50);
        CHECK(realmrun_warding_upgrade_weight_from_bits(&on, 10, 0x0800) == 50);
        CHECK(realmrun_warding_upgrade_weight_from_bits(&on, 10, 0x0a00) == 50);
        CHECK(realmrun_warding_upgrade_weight_from_bits(&on, 10, 0x0c00) == 50);
        CHECK(realmrun_warding_upgrade_weight_from_bits(&on, 10, 0x0e00) == 50);
        CHECK(realmrun_warding_upgrade_weight_from_bits(&on, 10, 0x1e00) == 50);
        CHECK(realmrun_warding_upgrade_weight(&on, 3, REALMRUN_WARDING_TIER_LOW)   == 15);
        CHECK(realmrun_warding_upgrade_weight(&on, 3, REALMRUN_WARDING_TIER_HIGH)  == 15);

        /* (3) Caster spell upgrade weight (`realmrun_caster_spell_upgrade_weight`):
         *   - Vanilla multiplies by 20; F-07 multiplies by 10. */
        for (int ci = 0; ci < 3; ci++) {
            const realmrun_codepatch *vc = van_cfgs[ci];
            CHECK(realmrun_caster_spell_upgrade_weight(vc, 1)  == 20);
            CHECK(realmrun_caster_spell_upgrade_weight(vc, 7)  == 140);
            CHECK(realmrun_caster_spell_upgrade_weight(vc, 10) == 200);
        }
        CHECK(realmrun_caster_spell_upgrade_weight(&on, 1)  == 10);
        CHECK(realmrun_caster_spell_upgrade_weight(&on, 7)  == 70);
        CHECK(realmrun_caster_spell_upgrade_weight(&on, 10) == 100);

        /* (4) Randomness (`realmrun_randomize_upgrade_weight_roll` &
         *     `realmrun_randomize_upgrade_weight` with a fixed seed):
         *   - Vanilla: `max(1, trunc(w * (roll_1_to_40 + 80) / 100))` (`81%..120%`, min `1`).
         *   - F-07:    `max(0, w + (roll_1_to_21 - 11))` (`w - 10 .. w + 10`, clamped `>= 0`). */
        /* Deterministic roll-by-roll checks: F-07 spec examples + full 1..21 sweep */
        CHECK(realmrun_randomize_upgrade_weight_roll(&on, 5, 1)   == 0);  /* 5 - 10 = -5 -> clamped to 0 */
        CHECK(realmrun_randomize_upgrade_weight_roll(&on, 10, 1)  == 0);  /* 10 - 10 = 0 */
        CHECK(realmrun_randomize_upgrade_weight_roll(&on, 11, 1)  == 1);  /* 11 - 10 = 1 */
        CHECK(realmrun_randomize_upgrade_weight_roll(&on, 25, 11) == 25); /* offset = 0 */
        CHECK(realmrun_randomize_upgrade_weight_roll(&on, 25, 21) == 35); /* 25 + 10 = 35 */
        for (int r = 1; r <= 21; r++) {
            int expected = 25 + (r - 11);
            CHECK(realmrun_randomize_upgrade_weight_roll(&on, 25, r) == expected);
            int clamped = 5 + (r - 11);
            if (clamped < 0) clamped = 0;
            CHECK(realmrun_randomize_upgrade_weight_roll(&on, 5, r) == clamped);
        }

        /* Deterministic roll-by-roll checks: Vanilla 1..40 sweep + min-1 clamp */
        for (int ci = 0; ci < 3; ci++) {
            const realmrun_codepatch *vc = van_cfgs[ci];
            CHECK(realmrun_randomize_upgrade_weight_roll(vc, 100, 1)  == 81);
            CHECK(realmrun_randomize_upgrade_weight_roll(vc, 100, 20) == 100);
            CHECK(realmrun_randomize_upgrade_weight_roll(vc, 100, 40) == 120);
            CHECK(realmrun_randomize_upgrade_weight_roll(vc, 10, 1)   == 8);  /* trunc(810/100) */
            CHECK(realmrun_randomize_upgrade_weight_roll(vc, 10, 19)  == 9);  /* trunc(990/100) */
            CHECK(realmrun_randomize_upgrade_weight_roll(vc, 10, 20)  == 10); /* trunc(1000/100) */
            CHECK(realmrun_randomize_upgrade_weight_roll(vc, 10, 40)  == 12); /* trunc(1200/100) */
            /* Min clamp at 1 when trunc(w * pct / 100) <= 0 */
            CHECK(realmrun_randomize_upgrade_weight_roll(vc, 1, 1)    == 1);  /* trunc(81/100)=0 -> 1 */
            CHECK(realmrun_randomize_upgrade_weight_roll(vc, 1, 19)   == 1);  /* trunc(99/100)=0 -> 1 */
            CHECK(realmrun_randomize_upgrade_weight_roll(vc, 0, 40)   == 1);
            CHECK(realmrun_randomize_upgrade_weight_roll(vc, -10, 40) == 1);
            for (int r = 1; r <= 40; r++) {
                int expected = (37 * (r + 80)) / 100;
                if (expected < 1) expected = 1;
                CHECK(realmrun_randomize_upgrade_weight_roll(vc, 37, r) == expected);
            }
        }

        /* Fixed-seed RNG bounds, min-clamp, and step-by-step determinism */
        {
            const uint64_t SEED = 0x12F07A15ULL;

            /* Vanilla RNG: 81..120% interval on weight=100, exact match to 1d40+80 */
            for (int ci = 0; ci < 3; ci++) {
                const realmrun_codepatch *vc = van_cfgs[ci];
                realmrun_rng rng_a, rng_b;
                realmrun_rng_seed(&rng_a, SEED);
                realmrun_rng_seed(&rng_b, SEED);
                int min_seen = 1000, max_seen = -1000;
                for (int i = 0; i < 1000; i++) {
                    int got = realmrun_randomize_upgrade_weight(vc, 100, &rng_a);
                    long pct = realmrun_rng_dice(&rng_b, 1, 40, 80);
                    CHECK(got == (int)pct);
                    CHECK(got >= 81 && got <= 120);
                    if (got < min_seen) min_seen = got;
                    if (got > max_seen) max_seen = got;

                    /* Also verify min-1 clamp on small/zero/negative weights */
                    CHECK(realmrun_randomize_upgrade_weight(vc, 0, &rng_a) == 1);
                    (void)realmrun_rng_dice(&rng_b, 1, 40, 80);
                    CHECK(realmrun_randomize_upgrade_weight(vc, -5, &rng_a) == 1);
                    (void)realmrun_rng_dice(&rng_b, 1, 40, 80);
                }
                CHECK(min_seen == 81);
                CHECK(max_seen == 120);
            }

            /* F-07 RNG: [w - 10, w + 10] interval and >= 0 floor clamp, exact match to 1d21-11 */
            {
                realmrun_rng rng_a, rng_b;
                realmrun_rng_seed(&rng_a, SEED);
                realmrun_rng_seed(&rng_b, SEED);
                int min_w25 = 1000, max_w25 = -1000;
                int min_w5 = 1000, max_w5 = -1000;
                for (int i = 0; i < 1000; i++) {
                    int got25 = realmrun_randomize_upgrade_weight(&on, 25, &rng_a);
                    long off25 = realmrun_rng_dice(&rng_b, 1, 21, -11);
                    CHECK(got25 == 25 + (int)off25);
                    CHECK(got25 >= 15 && got25 <= 35);
                    if (got25 < min_w25) min_w25 = got25;
                    if (got25 > max_w25) max_w25 = got25;

                    int got5 = realmrun_randomize_upgrade_weight(&on, 5, &rng_a);
                    long off5 = realmrun_rng_dice(&rng_b, 1, 21, -11);
                    int exp5 = 5 + (int)off5;
                    if (exp5 < 0) exp5 = 0;
                    CHECK(got5 == exp5);
                    CHECK(got5 >= 0 && got5 <= 15);
                    if (got5 < min_w5) min_w5 = got5;
                    if (got5 > max_w5) max_w5 = got5;

                    CHECK(realmrun_randomize_upgrade_weight(&on, -20, &rng_a) == 0);
                    (void)realmrun_rng_dice(&rng_b, 1, 21, -11);
                }
                CHECK(min_w25 == 15);
                CHECK(max_w25 == 35);
                CHECK(min_w5 == 0);
                CHECK(max_w5 == 15);
            }

            /* NULL rng safety */
            CHECK(realmrun_randomize_upgrade_weight(NULL, 10, NULL) == 10);
            CHECK(realmrun_randomize_upgrade_weight(NULL, 0, NULL)  == 1);
            CHECK(realmrun_randomize_upgrade_weight(&on, 10, NULL)  == 10);
            CHECK(realmrun_randomize_upgrade_weight(&on, -5, NULL)  == 0);
        }
    }

    /* ---------------- T-M5-05 L1/L3 game-loop wiring: F-19 (`map-view`) ---- */
    {
        /* A synthetic .rul model with RuinSageMapSize = Low (vanilla radius 2 vs
         * F-19 VeryHigh radius 6). */
        realmrun_rules rules;
        memset(&rules, 0, sizeof(rules));
        rules.searching.ruinsagemapsize.shape  = REALMRUN_RULE_SHAPE_TIER;
        rules.searching.ruinsagemapsize.status = REALMRUN_RULE_OK;
        rules.searching.ruinsagemapsize.v.tier = REALMRUN_TIER_LOW;

        const realmrun_codepatch *mv_van[3] = { NULL, &moff, &mv_off };
        for (int ci = 0; ci < 3; ci++) {
            CHECK(realmrun_ruin_sage_tier(&rules, mv_van[ci]) == REALMRUN_TIER_LOW);
            CHECK(realmrun_ruin_sage_radius(&rules, mv_van[ci]) == 2);
        }
        CHECK(realmrun_ruin_sage_tier(&rules, &on) == REALMRUN_TIER_VERYHIGH);
        CHECK(realmrun_ruin_sage_radius(&rules, &on) == 6);

        /* L3 game fog reveal: tile (14, 8) is 6 tiles east of (8, 8).
         * With vanilla (NULL / master off / map-view off), radius is 2 -> (14, 8) stays UNSEEN.
         * With F-19 on (&on), radius is 6 -> (14, 8) is revealed (VISIBLE)! */
        char dir[1024];
        realmrun_scenario *scn = open_misc_scn(dir, 16, 16, "sct1");
        const realmrun_codepatch *mv_all[4] = { NULL, &moff, &mv_off, &on };
        for (int ci = 0; ci < 4; ci++) {
            realmrun_game_config gcfg;
            memset(&gcfg, 0, sizeof(gcfg));
            gcfg.seed           = 1;
            gcfg.start_treasury = 100;
            gcfg.codepatch      = mv_all[ci];
            gcfg.rules          = &rules;

            realmrun_session sess;
            memset(&sess, 0, sizeof(sess));
            CHECK(realmrun_session_init(&sess, scn, &gcfg) == REALMRUN_OK);
            unsigned radius = 0;
            CHECK(realmrun_game_sage_reveal(&sess.game, 1, 8, 8, &radius) == REALMRUN_OK);
            if (ci < 3) {
                CHECK(radius == 2);
                CHECK(realmrun_fog_visible(&sess.game.fog, 1, 10, 8) == 1);
                CHECK(realmrun_fog_visible(&sess.game.fog, 1, 14, 8) == 0);
            } else {
                CHECK(radius == 6);
                CHECK(realmrun_fog_visible(&sess.game.fog, 1, 10, 8) == 1);
                CHECK(realmrun_fog_visible(&sess.game.fog, 1, 14, 8) == 1);
            }
            realmrun_session_free(&sess);
        }
        cleanup_misc_scn(scn, dir);
    }

    /* ---------------- T-M5-05 L1/L3 game-loop wiring: F-20 (`production-time`) */
    {
        /* 1. records.c + city.c: realmrun_arm_read_cfg, realmrun_unit_spec_from_arm,
         *    realmrun_city_select_cfg. */
        uint8_t arm_buf[REALMRUN_ARM_SIZE];
        memset(arm_buf, 0, sizeof(arm_buf));
        memcpy(arm_buf + 0x00, "Scout", 5);
        memcpy(arm_buf + 0x90, "sct1", 4);
        arm_buf[REALMRUN_ARM_OFF_STATS + REALMRUN_ARM_STAT_STRENGTH] = 3;
        arm_buf[REALMRUN_ARM_OFF_STATS + REALMRUN_ARM_STAT_MOVE]     = 14;
        arm_buf[REALMRUN_ARM_OFF_STATS + REALMRUN_ARM_STAT_HITS]     = 2;
        arm_buf[REALMRUN_ARM_OFF_STATS + REALMRUN_ARM_STAT_BUILD]    = 1; /* raw 1 turn */
        arm_buf[REALMRUN_ARM_OFF_COST]     = 50;
        arm_buf[REALMRUN_ARM_OFF_COST + 1] = 0;

        realmrun_arm raw_arm;
        CHECK(realmrun_arm_read(arm_buf, sizeof(arm_buf), &raw_arm) == REALMRUN_OK);
        CHECK(raw_arm.stats[REALMRUN_ARM_STAT_BUILD] == 1);

        const realmrun_codepatch *pt_van[4] = { NULL, &moff, &pt_off, &on };
        for (int ci = 0; ci < 4; ci++) {
            realmrun_arm a_v;
            CHECK(realmrun_arm_read_cfg(arm_buf, sizeof(arm_buf), pt_van[ci], &a_v) == REALMRUN_OK);
            CHECK(a_v.stats[REALMRUN_ARM_STAT_BUILD] == 1);
            realmrun_unit_spec sp_v;
            realmrun_unit_spec_from_arm(&raw_arm, pt_van[ci], &sp_v);
            CHECK(sp_v.build_turns == 1 && sp_v.gold_cost == 50 && sp_v.move_max == 14);
        }
        realmrun_arm a_f20;
        CHECK(realmrun_arm_read_cfg(arm_buf, sizeof(arm_buf), &f20, &a_f20) == REALMRUN_OK);
        CHECK(a_f20.stats[REALMRUN_ARM_STAT_BUILD] == 2); /* +1 under F-20 */
        CHECK(a_f20.f20_applied == 1);
        realmrun_unit_spec sp_f20, sp_f20_from_cfg_rec;
        realmrun_unit_spec_from_arm(&raw_arm, &f20, &sp_f20);
        CHECK(sp_f20.build_turns == 2);
        /* fix1: passing an already-transformed realmrun_arm_read_cfg record to
         * realmrun_unit_spec_from_arm must NOT apply F-20 +1 a second time (2 stays 2, not 3). */
        realmrun_unit_spec_from_arm(&a_f20, &f20, &sp_f20_from_cfg_rec);
        CHECK(sp_f20_from_cfg_rec.build_turns == 2);

        /* Also check a 2-turn .ARM: vanilla build_turns = 2, F-20 build_turns = 3 (+1),
         * and no double +1 when read via realmrun_arm_read_cfg. */
        arm_buf[REALMRUN_ARM_OFF_STATS + REALMRUN_ARM_STAT_BUILD] = 2;
        realmrun_arm arm2, arm2_f20;
        CHECK(realmrun_arm_read(arm_buf, sizeof(arm_buf), &arm2) == REALMRUN_OK);
        CHECK(realmrun_arm_read_cfg(arm_buf, sizeof(arm_buf), &f20, &arm2_f20) == REALMRUN_OK);
        CHECK(arm2_f20.stats[REALMRUN_ARM_STAT_BUILD] == 3);
        CHECK(arm2_f20.f20_applied == 1);
        realmrun_unit_spec_from_arm(&arm2, &on, &sp_f20);
        CHECK(sp_f20.build_turns == 2);
        realmrun_unit_spec_from_arm(&arm2, &f20, &sp_f20);
        CHECK(sp_f20.build_turns == 3);
        realmrun_unit_spec_from_arm(&arm2_f20, &f20, &sp_f20_from_cfg_rec);
        CHECK(sp_f20_from_cfg_rec.build_turns == 3);

        /* 2. L3 game/session city turn processing (`realmrun_game_select_production`,
         *    `realmrun_game_begin_turn`, `realmrun_ai_take_turn`):
         *    A city producing `raw_arm` (raw 1 turn):
         *    - Under vanilla (`NULL`, `&moff`, `&pt_off`, `&on` where F-20 is default off):
         *      Selecting slot 0 sets `turns_left = 1`; one `realmrun_game_begin_turn`
         *      delivers the unit (`count_side_stacks == 1`) and restarts `turns_left = 1`.
         *    - Under F-20 active (`&f20`):
         *      Selecting slot 0 sets `turns_left = 2`; the first `realmrun_game_begin_turn`
         *      ticks `turns_left` from 2 -> 1 without spawning (`count_side_stacks == 0`),
         *      and the second `realmrun_game_begin_turn` delivers the unit
         *      (`count_side_stacks == 1`) and restarts `turns_left = 2`. */
        char dir[1024];
        realmrun_scenario *scn = open_misc_scn(dir, 8, 8, "sct1");
        const realmrun_codepatch *pt_all[5] = { NULL, &moff, &pt_off, &on, &f20 };
        for (int ci = 0; ci < 5; ci++) {
            realmrun_game_config gcfg;
            memset(&gcfg, 0, sizeof(gcfg));
            gcfg.seed           = 1;
            gcfg.start_treasury = 500;
            gcfg.codepatch      = pt_all[ci];
            gcfg.arms           = &raw_arm;
            gcfg.arm_count      = 1;

            realmrun_session sess;
            memset(&sess, 0, sizeof(sess));
            CHECK(realmrun_session_init(&sess, scn, &gcfg) == REALMRUN_OK);
            CHECK(realmrun_game_select_production(&sess.game, 0, 0) == REALMRUN_OK);

            if (ci < 4) {
                CHECK(sess.game.cities.cities[0].turns_left == 1);
                realmrun_game_begin_turn(&sess.game);
                CHECK(count_side_stacks(&sess.game.stacks, 1) == 1);
                CHECK(sess.game.cities.cities[0].turns_left == 1);
            } else {
                CHECK(sess.game.cities.cities[0].turns_left == 2);
                realmrun_game_begin_turn(&sess.game);
                CHECK(count_side_stacks(&sess.game.stacks, 1) == 0); /* still building! */
                CHECK(sess.game.cities.cities[0].turns_left == 1);
                realmrun_game_begin_turn(&sess.game);
                CHECK(count_side_stacks(&sess.game.stacks, 1) == 1); /* delivered on turn 2 */
                CHECK(sess.game.cities.cities[0].turns_left == 2);

                /* fix1: attaching arm2_f20 (already transformed by realmrun_arm_read_cfg
                 * from raw 2 -> 3) to g.arms under &f20 must select turns_left == 3, NOT 4. */
                sess.game.arms = &arm2_f20;
                CHECK(realmrun_game_select_production(&sess.game, 0, 0) == REALMRUN_OK);
                CHECK(sess.game.cities.cities[0].turns_left == 3);
                sess.game.arms = &raw_arm;
            }
            realmrun_session_free(&sess);
        }

        /* Also verify AI city selection in `realmrun_ai_take_turn` honours F-20
         * when selecting production on an idle AI city. */
        for (int ci = 0; ci < 5; ci++) {
            realmrun_game_config gcfg;
            memset(&gcfg, 0, sizeof(gcfg));
            gcfg.seed           = 1;
            gcfg.start_treasury = 500;
            gcfg.codepatch      = pt_all[ci];
            gcfg.arms           = &raw_arm;
            gcfg.arm_count      = 1;

            realmrun_session sess;
            memset(&sess, 0, sizeof(sess));
            CHECK(realmrun_session_init(&sess, scn, &gcfg) == REALMRUN_OK);
            realmrun_ai_report rep;
            CHECK(realmrun_session_ai_turn(&sess, 1, NULL, NULL, &rep) == REALMRUN_OK);
            CHECK(rep.production_selected == 1);
            if (ci < 4) {
                CHECK(sess.game.cities.cities[0].turns_left == 1);
            } else {
                CHECK(sess.game.cities.cities[0].turns_left == 2);
            }
            realmrun_session_free(&sess);
        }

        /* 3. ruin.c + game.c: F-20 merc/ally reward production-point table wiring
         *    (`realmrun_ruin_reward_points`, `realmrun_ruin_allies_for_budget`,
         *     `realmrun_ruin_resolve_cfg`, `realmrun_game_spawn_reward_allies`).
         *    Medium difficulty (row 1), col 1:
         *    - Vanilla: 10 points, unit_point_cost = 2 -> 5 allies.
         *    - F-20 on: 7 points,  unit_point_cost = 2 -> 3 allies. */
        for (int ci = 0; ci < 5; ci++) {
            int pts = realmrun_ruin_reward_points(pt_all[ci],
                                                  REALMRUN_CODEPATCH_REWARD_MEDIUM, 1);
            int allies = realmrun_ruin_allies_for_budget(pt_all[ci],
                                                         REALMRUN_CODEPATCH_REWARD_MEDIUM, 1, 2);
            if (ci < 4) {
                CHECK(pts == 10);
                CHECK(allies == 5);
            } else {
                CHECK(pts == 7);
                CHECK(allies == 3);
            }

            realmrun_game_config gcfg;
            memset(&gcfg, 0, sizeof(gcfg));
            gcfg.seed           = 1;
            gcfg.start_treasury = 100;
            gcfg.codepatch      = pt_all[ci];
            gcfg.arms           = &raw_arm;
            gcfg.arm_count      = 1;

            realmrun_session sess;
            memset(&sess, 0, sizeof(sess));
            CHECK(realmrun_session_init(&sess, scn, &gcfg) == REALMRUN_OK);
            int spawned = realmrun_game_spawn_reward_allies(
                &sess.game, 1, 2, 2, REALMRUN_CODEPATCH_REWARD_MEDIUM, 1, 2);
            if (ci < 4) {
                CHECK(spawned == 5);
                CHECK(sess.game.stacks.stacks[0].count == 5);
            } else {
                CHECK(spawned == 3);
                CHECK(sess.game.stacks.stacks[0].count == 3);
            }
            realmrun_session_free(&sess);
        }

        /* fix3: realmrun_ruin_resolve_cfg:
         * - When cfg is NULL or F-20 is off (&moff, &pt_off, &on), behaves
         *   identically to realmrun_ruin_resolve on main (does NOT replace 0
         *   from missing rules or clamp rolled allies).
         * - When F-20 is active (&f20), clamps rolled allies to cap = pts / cost,
         *   including when cap == 0 (e.g. pts = 2, unit_point_cost = 5 -> cap = 0). */
        {
            realmrun_ruin_table ally_only = {{0}};
            ally_only.weight[REALMRUN_RUIN_ALLY] = 100;

            realmrun_rules r_allies;
            memset(&r_allies, 0, sizeof(r_allies));
            r_allies.searching.ruinalliesnormal.shape  = REALMRUN_RULE_SHAPE_DICE;
            r_allies.searching.ruinalliesnormal.status = REALMRUN_RULE_OK;
            r_allies.searching.ruinalliesnormal.v.dice.n = 1;
            r_allies.searching.ruinalliesnormal.v.dice.m = 1;
            r_allies.searching.ruinalliesnormal.v.dice.k = 4; /* always rolls 5 */

            for (int ci = 0; ci < 4; ci++) {
                const realmrun_codepatch *vc = pt_van[ci];
                /* NULL rules: main's realmrun_ruin_resolve gives amount == 0. */
                realmrun_rng rng_main, rng_cfg;
                realmrun_rng_seed(&rng_main, 123);
                realmrun_rng_seed(&rng_cfg, 123);
                realmrun_ruin_result out_main, out_cfg;
                CHECK(realmrun_ruin_resolve(&ally_only, REALMRUN_RUIN_NORMAL,
                                            NULL, &rng_main, &out_main) == REALMRUN_OK);
                CHECK(realmrun_ruin_resolve_cfg(&ally_only, REALMRUN_RUIN_NORMAL,
                                                NULL, vc,
                                                REALMRUN_CODEPATCH_REWARD_MEDIUM, 1, 2,
                                                &rng_cfg, &out_cfg) == REALMRUN_OK);
                CHECK(out_main.kind == REALMRUN_RUIN_ALLY && out_main.amount == 0);
                CHECK(out_cfg.kind == out_main.kind && out_cfg.amount == out_main.amount);

                /* With rules rolling 5 and a tight budget (EASY col 0, cost 5):
                 * vanilla (NULL / F-20 off) keeps the rolled 5 untouched, matching main. */
                realmrun_rng_seed(&rng_main, 456);
                realmrun_rng_seed(&rng_cfg, 456);
                CHECK(realmrun_ruin_resolve(&ally_only, REALMRUN_RUIN_NORMAL,
                                            &r_allies, &rng_main, &out_main) == REALMRUN_OK);
                CHECK(realmrun_ruin_resolve_cfg(&ally_only, REALMRUN_RUIN_NORMAL,
                                                &r_allies, vc,
                                                REALMRUN_CODEPATCH_REWARD_EASY, 0, 5,
                                                &rng_cfg, &out_cfg) == REALMRUN_OK);
                CHECK(out_main.amount == 5);
                CHECK(out_cfg.amount == out_main.amount);
            }

            /* Under F-20 (&f20):
             * (a) MEDIUM col 1 -> pts = 7, cost = 2 -> cap = 3: rolled 5 clamped to 3;
             *     NULL rules (0) filled to 3.
             * (b) EASY col 0 -> pts = 2, cost = 5 -> cap = 0: rolled 5 clamped to 0! */
            realmrun_rng rng_f20;
            realmrun_ruin_result out_f20;
            realmrun_rng_seed(&rng_f20, 456);
            CHECK(realmrun_ruin_resolve_cfg(&ally_only, REALMRUN_RUIN_NORMAL,
                                            &r_allies, &f20,
                                            REALMRUN_CODEPATCH_REWARD_MEDIUM, 1, 2,
                                            &rng_f20, &out_f20) == REALMRUN_OK);
            CHECK(out_f20.kind == REALMRUN_RUIN_ALLY && out_f20.amount == 3);

            realmrun_rng_seed(&rng_f20, 456);
            CHECK(realmrun_ruin_resolve_cfg(&ally_only, REALMRUN_RUIN_NORMAL,
                                            NULL, &f20,
                                            REALMRUN_CODEPATCH_REWARD_MEDIUM, 1, 2,
                                            &rng_f20, &out_f20) == REALMRUN_OK);
            CHECK(out_f20.kind == REALMRUN_RUIN_ALLY && out_f20.amount == 3);

            realmrun_rng_seed(&rng_f20, 456);
            CHECK(realmrun_ruin_resolve_cfg(&ally_only, REALMRUN_RUIN_NORMAL,
                                            &r_allies, &f20,
                                            REALMRUN_CODEPATCH_REWARD_EASY, 0, 5,
                                            &rng_f20, &out_f20) == REALMRUN_OK);
            CHECK(out_f20.kind == REALMRUN_RUIN_ALLY && out_f20.amount == 0);
        }

        /* fix5: ai.c slot_gold_cost uses g->arms when g->lookup is NULL
         * (same resolution as realmrun_game_select_production):
         * City 0 has 2 production slots: slot 0 = "chp1" (cost 30, build 1),
         * slot 1 = "exp1" (cost 150, build 2).
         * - With g->arms == NULL and cfg == NULL (vanilla): both slots resolve
         *   to neutral REALMRUN_PROD_GOLD, so difficulty 3 picks slot 0 (tie).
         * - With g->arms attached (and g->lookup == NULL): difficulty 1 (Knight,
         *   cheapest) picks slot 0 ("chp1"), while difficulty 3 (Warlord, most
         *   expensive) picks slot 1 ("exp1") with turns_left == 2 (vanilla NULL)
         *   or turns_left == 3 (&f20). */
        {
            uint8_t chp_buf[REALMRUN_ARM_SIZE], exp_buf[REALMRUN_ARM_SIZE];
            memset(chp_buf, 0, sizeof(chp_buf));
            memset(exp_buf, 0, sizeof(exp_buf));
            memcpy(chp_buf + 0x00, "Cheap", 5);
            memcpy(chp_buf + 0x90, "chp1", 4);
            chp_buf[REALMRUN_ARM_OFF_STATS + REALMRUN_ARM_STAT_STRENGTH] = 2;
            chp_buf[REALMRUN_ARM_OFF_STATS + REALMRUN_ARM_STAT_MOVE]     = 12;
            chp_buf[REALMRUN_ARM_OFF_STATS + REALMRUN_ARM_STAT_HITS]     = 2;
            chp_buf[REALMRUN_ARM_OFF_STATS + REALMRUN_ARM_STAT_BUILD]    = 1;
            put_u16le(chp_buf, REALMRUN_ARM_OFF_COST, 30);

            memcpy(exp_buf + 0x00, "Expensive", 9);
            memcpy(exp_buf + 0x90, "exp1", 4);
            exp_buf[REALMRUN_ARM_OFF_STATS + REALMRUN_ARM_STAT_STRENGTH] = 7;
            exp_buf[REALMRUN_ARM_OFF_STATS + REALMRUN_ARM_STAT_MOVE]     = 16;
            exp_buf[REALMRUN_ARM_OFF_STATS + REALMRUN_ARM_STAT_HITS]     = 5;
            exp_buf[REALMRUN_ARM_OFF_STATS + REALMRUN_ARM_STAT_BUILD]    = 2;
            put_u16le(exp_buf, REALMRUN_ARM_OFF_COST, 150);

            realmrun_arm ai_arms[2];
            CHECK(realmrun_arm_read(chp_buf, sizeof(chp_buf), &ai_arms[0]) == REALMRUN_OK);
            CHECK(realmrun_arm_read(exp_buf, sizeof(exp_buf), &ai_arms[1]) == REALMRUN_OK);

            /* Vanilla with arms == NULL and cfg == NULL: d3 picks slot 0 (tie). */
            {
                realmrun_game_config vcfg;
                memset(&vcfg, 0, sizeof(vcfg));
                vcfg.seed           = 1;
                vcfg.start_treasury = 500;
                vcfg.codepatch      = NULL;
                vcfg.arms           = NULL;
                vcfg.arm_count      = 0;

                realmrun_session vsess;
                memset(&vsess, 0, sizeof(vsess));
                CHECK(realmrun_session_init(&vsess, scn, &vcfg) == REALMRUN_OK);
                realmrun_city *vc0 = &vsess.game.cities.cities[0];
                vc0->prod_count = 2;
                strcpy(vc0->prod[0], "chp1");
                strcpy(vc0->prod[1], "exp1");

                realmrun_ai_report vrep;
                CHECK(realmrun_session_ai_turn(&vsess, 3, NULL, NULL, &vrep) == REALMRUN_OK);
                CHECK(vrep.production_selected == 1);
                CHECK(vc0->selected == 0);
                CHECK(vc0->turns_left == (int)REALMRUN_PROD_TURNS);
                realmrun_session_free(&vsess);
            }

            /* With g->arms set and g->lookup == NULL: d1 picks slot 0 ("chp1"),
             * d3 picks slot 1 ("exp1"). Tested with cfg == NULL (vanilla) and &f20. */
            const realmrun_codepatch *ai_cfgs[2] = { NULL, &f20 };
            for (int ci = 0; ci < 2; ci++) {
                for (int diff = 1; diff <= 3; diff += 2) {
                    realmrun_game_config gcfg;
                    memset(&gcfg, 0, sizeof(gcfg));
                    gcfg.seed           = 1;
                    gcfg.start_treasury = 500;
                    gcfg.codepatch      = ai_cfgs[ci];
                    gcfg.arms           = ai_arms;
                    gcfg.arm_count      = 2;

                    realmrun_session sess;
                    memset(&sess, 0, sizeof(sess));
                    CHECK(realmrun_session_init(&sess, scn, &gcfg) == REALMRUN_OK);
                    realmrun_city *c0 = &sess.game.cities.cities[0];
                    c0->prod_count = 2;
                    strcpy(c0->prod[0], "chp1");
                    strcpy(c0->prod[1], "exp1");

                    realmrun_ai_report rep;
                    CHECK(realmrun_session_ai_turn(&sess, diff, NULL, NULL, &rep) == REALMRUN_OK);
                    CHECK(rep.production_selected == 1);
                    if (diff == 1) {
                        CHECK(c0->selected == 0);
                        CHECK(c0->turns_left == (ci == 0 ? 1 : 2));
                    } else {
                        CHECK(c0->selected == 1);
                        CHECK(c0->turns_left == (ci == 0 ? 2 : 3));
                    }
                    realmrun_session_free(&sess);
                }
            }
        }
        cleanup_misc_scn(scn, dir);
    }

    /* ---------------- T-M5-05 12-wire2: F-07 (`ai-skills`) AI hero learning
     *                  via `realmrun_hero_learn_skill` in `ai.c` / `game.c` */
    {
        /* Build 3 synthetic .HER class records:
         *   0: "Mover"  -- slot 0 = PERSONAL_MOVE (7), param1 = 4, cost 1 AP
         *   1: "Warder" -- slot 0 = PERSONAL_RESIST (23), param1 = 15, cost 1 AP
         *   2: "Caster" -- slot 0 = LEARN_SPELL (20), ref = "FIR_BLT", cost 1 AP
         */
        uint8_t her_move_buf[REALMRUN_HER_SIZE];
        uint8_t her_ward_buf[REALMRUN_HER_SIZE];
        uint8_t her_cast_buf[REALMRUN_HER_SIZE];
        memset(her_move_buf, 0, sizeof(her_move_buf));
        memset(her_ward_buf, 0, sizeof(her_ward_buf));
        memset(her_cast_buf, 0, sizeof(her_cast_buf));

        memcpy(her_move_buf + 0x00, "Mover", 5);
        her_move_buf[REALMRUN_HER_OFF_BASE_HITS] = 2;
        put_u16le(her_move_buf, REALMRUN_HER_STARTING_AP_OFF, 1);
        put_u16le(her_move_buf, REALMRUN_HER_SKILLS_OFF + 0,
                  REALMRUN_EFFECT_PERSONAL_MOVE);
        put_u16le(her_move_buf, REALMRUN_HER_SKILLS_OFF + 2, 4);
        put_u16le(her_move_buf, REALMRUN_HER_AP_COSTS_OFF + 0, 1);

        memcpy(her_ward_buf + 0x00, "Warder", 6);
        her_ward_buf[REALMRUN_HER_OFF_BASE_HITS] = 2;
        put_u16le(her_ward_buf, REALMRUN_HER_STARTING_AP_OFF, 1);
        put_u16le(her_ward_buf, REALMRUN_HER_SKILLS_OFF + 0,
                  REALMRUN_EFFECT_PERSONAL_RESIST);
        put_u16le(her_ward_buf, REALMRUN_HER_SKILLS_OFF + 2, 15);
        put_u16le(her_ward_buf, REALMRUN_HER_AP_COSTS_OFF + 0, 1);

        memcpy(her_cast_buf + 0x00, "Caster", 6);
        her_cast_buf[REALMRUN_HER_OFF_BASE_HITS] = 2;
        put_u16le(her_cast_buf, REALMRUN_HER_STARTING_AP_OFF, 1);
        put_u16le(her_cast_buf, REALMRUN_HER_SKILLS_OFF + 0,
                  REALMRUN_EFFECT_LEARN_SPELL);
        memcpy(her_cast_buf + REALMRUN_HER_SKILLS_OFF + 6, "FIR_BLT", 8);
        put_u16le(her_cast_buf, REALMRUN_HER_AP_COSTS_OFF + 0, 1);

        realmrun_her her_move, her_ward, her_cast;
        CHECK(realmrun_her_read(her_move_buf, sizeof(her_move_buf), &her_move) == REALMRUN_OK);
        CHECK(realmrun_her_read(her_ward_buf, sizeof(her_ward_buf), &her_ward) == REALMRUN_OK);
        CHECK(realmrun_her_read(her_cast_buf, sizeof(her_cast_buf), &her_cast) == REALMRUN_OK);

        /* Synthetic .SPL "FIR_BLT": 1 active slot (LEADERSHIP +1 -> weight 30)
         * + 3 empty slots (vanilla empty weight 30 -> total 60; F-05 0 -> total 30). */
        uint8_t spl_buf[REALMRUN_SPL_SIZE];
        memset(spl_buf, 0, sizeof(spl_buf));
        memcpy(spl_buf + 0x00, "FireBolt", 8);
        memcpy(spl_buf + 0x10, "Bolt.", 5);
        put_u16le(spl_buf, REALMRUN_SPL_MANA_OFF, 5);
        put_u16le(spl_buf, REALMRUN_SPL_EFFECTS_OFF + 0, REALMRUN_EFFECT_LEADERSHIP);
        put_u16le(spl_buf, REALMRUN_SPL_EFFECTS_OFF + 2, 1);
        realmrun_spl spl_fb;
        CHECK(realmrun_spl_read(spl_buf, sizeof(spl_buf), &spl_fb) == REALMRUN_OK);
        const char *spl_stems[1] = { "FIR_BLT" };

        realmrun_hero h_move, h_ward, h_cast;
        CHECK(realmrun_hero_from_her(&her_move, &h_move) == REALMRUN_OK);
        CHECK(realmrun_hero_from_her(&her_ward, &h_ward) == REALMRUN_OK);
        CHECK(realmrun_hero_from_her(&her_cast, &h_cast) == REALMRUN_OK);
        CHECK(realmrun_ai_hero_next_tier(&h_move) == 1);
        CHECK(realmrun_ai_hero_next_tier(&h_ward) == 1);
        CHECK(realmrun_ai_hero_next_tier(&h_cast) == 1);

        /* 1. Base & randomized AI upgrade weights (F-07 ON vs NULL / master-off / group-off):
         *    - Move (base 4) at current_move=14: vanilla 4*15 = 60, F-07 4*7 = 28.
         *    - Move (base 4) at current_move=20: vanilla 4*5  = 20, F-07 4*4 = 16.
         *    - Move (base 4) at current_move=30: vanilla 4*5  = 20, F-07 4*2 =  8.
         *    - Ward (base 15) at bits=0x0e00 (tier 2): vanilla 15*3 = 45, F-07 15*5 = 75.
         *    - Caster spell ("FIR_BLT"):
         *      * NULL / &moff (F-05 off, F-07 off): spell_base=60 * 20 = 1200;
         *      * &ai_off      (F-05 on,  F-07 off): spell_base=30 * 20 = 600;
         *      * &on          (F-05 on,  F-07 on):  spell_base=30 * 10 = 300. */
        const realmrun_codepatch *f07_van[3] = { NULL, &moff, &ai_off };
        realmrun_effect_slot gw = { .effect_code = REALMRUN_EFFECT_GROUP_WALLS, .param1 = 15 };
        for (int ci = 0; ci < 3; ci++) {
            const realmrun_codepatch *vc = f07_van[ci];
            CHECK(realmrun_ai_hero_skill_base_weight(
                      &h_move.class_skills[0], 14, 0u, &spl_fb, spl_stems, 1, vc) == 60);
            CHECK(realmrun_ai_hero_skill_base_weight(
                      &h_move.class_skills[0], 20, 0u, &spl_fb, spl_stems, 1, vc) == 20);
            CHECK(realmrun_ai_hero_skill_base_weight(
                      &h_move.class_skills[0], 30, 0u, &spl_fb, spl_stems, 1, vc) == 20);
            CHECK(realmrun_ai_hero_skill_base_weight(
                      &h_ward.class_skills[0], 12, 0x0e00u, &spl_fb, spl_stems, 1, vc) == 45);
            CHECK(realmrun_ai_hero_skill_base_weight(
                      &gw, 12, 0x0e00u, &spl_fb, spl_stems, 1, vc) == 45);
            int expected_cast = (ci < 2) ? 1200 : 600;
            CHECK(realmrun_ai_hero_skill_base_weight(
                      &h_cast.class_skills[0], 12, 0u, &spl_fb, spl_stems, 1, vc) == expected_cast);
        }
        CHECK(realmrun_ai_hero_skill_base_weight(
                  &h_move.class_skills[0], 14, 0u, &spl_fb, spl_stems, 1, &on) == 28);
        CHECK(realmrun_ai_hero_skill_base_weight(
                  &h_move.class_skills[0], 20, 0u, &spl_fb, spl_stems, 1, &on) == 16);
        CHECK(realmrun_ai_hero_skill_base_weight(
                  &h_move.class_skills[0], 30, 0u, &spl_fb, spl_stems, 1, &on) == 8);
        CHECK(realmrun_ai_hero_skill_base_weight(
                  &h_ward.class_skills[0], 12, 0x0e00u, &spl_fb, spl_stems, 1, &on) == 75);
        CHECK(realmrun_ai_hero_skill_base_weight(
                  &gw, 12, 0x0e00u, &spl_fb, spl_stems, 1, &on) == 75);
        CHECK(realmrun_ai_hero_skill_base_weight(
                  &h_cast.class_skills[0], 12, 0u, &spl_fb, spl_stems, 1, &on) == 300);

        /* 2. Side-wide best skill selection (`realmrun_ai_side_learn_best_skill`)
         *    using `realmrun_hero_learn_skill`:
         *    Give Mover base=10 at move=14:
         *      - Vanilla base = 10*15 = 150 -> randomized [121..180]
         *      - F-07 ON base = 10*7  =  70 -> randomized [60..80]
         *    Give Warder base=20 at bits=0x0e00 (tier 2):
         *      - Vanilla base = 20*3  =  60 -> randomized [48..72]
         *      - F-07 ON base = 20*5  = 100 -> randomized [90..110]
         *    Disjoint intervals in both modes! Across all seeds:
         *      - Vanilla (NULL, &moff, &ai_off) ALWAYS chooses Hero 0 (Mover).
         *      - F-07 ON (&on) ALWAYS chooses Hero 1 (Warder)! */
        put_u16le(her_move_buf, REALMRUN_HER_SKILLS_OFF + 2, 10);
        put_u16le(her_ward_buf, REALMRUN_HER_SKILLS_OFF + 2, 20);
        CHECK(realmrun_her_read(her_move_buf, sizeof(her_move_buf), &her_move) == REALMRUN_OK);
        CHECK(realmrun_her_read(her_ward_buf, sizeof(her_ward_buf), &her_ward) == REALMRUN_OK);

        char dir[1024];
        realmrun_scenario *scn = open_misc_scn(dir, 8, 8, "sct1");
        const realmrun_codepatch *f07_all[4] = { NULL, &moff, &ai_off, &on };
        for (int ci = 0; ci < 4; ci++) {
            for (uint64_t seed = 1; seed <= 10; seed++) {
                realmrun_hero pair[2];
                CHECK(realmrun_hero_from_her(&her_move, &pair[0]) == REALMRUN_OK);
                CHECK(realmrun_hero_from_her(&her_ward, &pair[1]) == REALMRUN_OK);
                int hsides[2] = { 1, 1 };
                int hmoves[2] = { 14, 12 };
                uint16_t hwards[2] = { 0u, 0x0e00u };

                realmrun_game_config gcfg;
                memset(&gcfg, 0, sizeof(gcfg));
                gcfg.seed              = seed;
                gcfg.start_treasury    = 100;
                gcfg.codepatch         = f07_all[ci];
                gcfg.heroes            = pair;
                gcfg.hero_count        = 2;
                gcfg.hero_sides        = hsides;
                gcfg.hero_moves        = hmoves;
                gcfg.hero_warding_bits = hwards;

                realmrun_session sess;
                memset(&sess, 0, sizeof(sess));
                CHECK(realmrun_session_init(&sess, scn, &gcfg) == REALMRUN_OK);

                int chosen_hero = -1, chosen_tier = -1, chosen_w = 0;
                CHECK(realmrun_ai_side_learn_best_skill(
                          &sess.game, 1, &sess.game.rng,
                          &chosen_hero, &chosen_tier, &chosen_w) == REALMRUN_OK);
                CHECK(chosen_tier == 1);
                if (ci < 3) {
                    /* Vanilla: Mover (121..180) beats Warder (48..72) */
                    CHECK(chosen_hero == 0);
                    CHECK(chosen_w >= 121 && chosen_w <= 180);
                    CHECK(pair[0].skill_learned[0] == 1u);
                    CHECK(pair[0].learned_skill_count == 1u);
                    CHECK(pair[0].ap == 0);
                    CHECK(hmoves[0] == 24);
                    CHECK(pair[1].skill_learned[0] == 0u);
                    CHECK(pair[1].ap == 1);
                } else {
                    /* F-07 ON: Warder (90..110) beats Mover (60..80) */
                    CHECK(chosen_hero == 1);
                    CHECK(chosen_w >= 90 && chosen_w <= 110);
                    CHECK(pair[1].skill_learned[0] == 1u);
                    CHECK(pair[1].learned_skill_count == 1u);
                    CHECK(pair[1].ap == 0);
                    CHECK(pair[0].skill_learned[0] == 0u);
                    CHECK(pair[0].ap == 1);
                    CHECK(hmoves[0] == 14);
                }
                realmrun_session_free(&sess);
            }
        }

        /* 3. Full AI turn loop (`realmrun_session_ai_turn` / `realmrun_ai_take_turn`)
         *    with `ai_skill_min_weight = 35`:
         *    - Mover (base=4, move=30):
         *      * Vanilla base = 4*5 = 20 -> [16..24] < 35; Wait: let's use base=10 at move=30:
         *        Vanilla base = 10*5 = 50 -> [40..60] >= 35 (learned in vanilla!).
         *        F-07 ON base = 10*2 = 20 -> [10..30] < 35  (skipped under F-07!).
         *    - Caster ("FIR_BLT"):
         *      * Vanilla weight >= 486, F-07 weight >= 290 >= 35 (learned in both!). */
        for (int ci = 0; ci < 4; ci++) {
            realmrun_hero pair[2];
            CHECK(realmrun_hero_from_her(&her_move, &pair[0]) == REALMRUN_OK);
            CHECK(realmrun_hero_from_her(&her_cast, &pair[1]) == REALMRUN_OK);
            int hsides[2] = { 1, 1 };
            int hmoves[2] = { 30, 12 };

            realmrun_game_config gcfg;
            memset(&gcfg, 0, sizeof(gcfg));
            gcfg.seed                = 99;
            gcfg.start_treasury      = 500;
            gcfg.codepatch           = f07_all[ci];
            gcfg.heroes              = pair;
            gcfg.hero_count          = 2;
            gcfg.hero_sides          = hsides;
            gcfg.hero_moves          = hmoves;
            gcfg.ai_skill_min_weight = 35;
            gcfg.spells              = &spl_fb;
            gcfg.spell_stems         = spl_stems;
            gcfg.spell_count         = 1;

            realmrun_session sess;
            memset(&sess, 0, sizeof(sess));
            CHECK(realmrun_session_init(&sess, scn, &gcfg) == REALMRUN_OK);
            CHECK(realmrun_session_ai_turn(&sess, 2, NULL, NULL, NULL) == REALMRUN_OK);

            /* Caster learned "FIR_BLT" via `realmrun_hero_learn_skill` in both modes. */
            CHECK(pair[1].skill_learned[0] == 1u);
            CHECK(pair[1].learned_skill_count == 1u);
            CHECK(pair[1].ap == 0);
            CHECK(realmrun_hero_knows_spell(&pair[1], "FIR_BLT") == 1);

            if (ci < 3) {
                /* Vanilla: Mover at move=30 scores [40..60] >= 35 -> buys move upgrade! */
                CHECK(pair[0].skill_learned[0] == 1u);
                CHECK(pair[0].ap == 0);
                CHECK(hmoves[0] == 40);
            } else {
                /* F-07 ON: Mover at move=30 scores [10..30] < 35 -> skipped! */
                CHECK(pair[0].skill_learned[0] == 0u);
                CHECK(pair[0].ap == 1);
                CHECK(hmoves[0] == 30);
            }

            realmrun_session_free(&sess);
        }

        /* 4. Multi-turn `realmrun_ai_take_turn` step 1b move-bonus accounting:
         *    A hero with tier 1 = PERSONAL_MOVE (+4, cost 1 AP) and tier 2 =
         *    LEARN_SPELL ("FIR_BLT", non-move, cost 1 AP) starts with 1 AP and
         *    hero_moves[0] = 12. The free-order AI learns one slot per turn
         *    (whichever weighs more), and across both turns the move bonus is
         *    added exactly once -> hero_moves[0] ends at 16, under both
         *    vanilla (NULL) and F-07 ON. */
        uint8_t her_two_buf[REALMRUN_HER_SIZE];
        memset(her_two_buf, 0, sizeof(her_two_buf));
        memcpy(her_two_buf + 0x00, "TwoTier", 7);
        put_u16le(her_two_buf, REALMRUN_HER_STARTING_AP_OFF, 1);
        put_u16le(her_two_buf, REALMRUN_HER_AP_COSTS_OFF + 0, 1);
        put_u16le(her_two_buf, REALMRUN_HER_AP_COSTS_OFF + 2, 1);
        /* Tier 1: PERSONAL_MOVE (7), param1 = 4 */
        put_u16le(her_two_buf, REALMRUN_HER_SKILLS_OFF + 0,
                  REALMRUN_EFFECT_PERSONAL_MOVE);
        put_u16le(her_two_buf, REALMRUN_HER_SKILLS_OFF + 2, 4);
        /* Tier 2: LEARN_SPELL (20), ref = "FIR_BLT" */
        put_u16le(her_two_buf, REALMRUN_HER_SKILLS_OFF + 16 + 0,
                  REALMRUN_EFFECT_LEARN_SPELL);
        memcpy(her_two_buf + REALMRUN_HER_SKILLS_OFF + 16 + 6, "FIR_BLT", 7);
        realmrun_her her_two;
        CHECK(realmrun_her_read(her_two_buf, sizeof(her_two_buf), &her_two) ==
              REALMRUN_OK);

        for (int ci = 0; ci < 4; ci++) {
            realmrun_hero h1;
            CHECK(realmrun_hero_from_her(&her_two, &h1) == REALMRUN_OK);
            int hsides1[1] = { 1 };
            int hmoves1[1] = { 12 };

            realmrun_game_config gcfg;
            memset(&gcfg, 0, sizeof(gcfg));
            gcfg.seed           = 55;
            gcfg.start_treasury = 500;
            gcfg.codepatch      = f07_all[ci];
            gcfg.heroes         = &h1;
            gcfg.hero_count     = 1;
            gcfg.hero_sides     = hsides1;
            gcfg.hero_moves     = hmoves1;
            gcfg.spells         = &spl_fb;
            gcfg.spell_stems    = spl_stems;
            gcfg.spell_count    = 1;

            realmrun_session sess;
            memset(&sess, 0, sizeof(sess));
            CHECK(realmrun_session_init(&sess, scn, &gcfg) == REALMRUN_OK);

            /* Turn 1: the free-order AI learns exactly ONE affordable slot
             * (the higher-weighted one, not necessarily tier 1);
             * hero_moves[0] gains +4 only if that slot was the move skill. */
            CHECK(realmrun_ai_take_turn(&sess.game, 1, NULL, &sess.game.rng,
                                        NULL) == REALMRUN_OK);
            CHECK(h1.learned_skill_count == 1u && h1.ap == 0);
            CHECK((h1.skill_learned[0] ^ h1.skill_learned[1]) == 1u);
            CHECK(hmoves1[0] == (h1.skill_learned[0] ? 16 : 12));

            /* Turn 2: grant 1 AP; learns the other slot. The move bonus is
             * applied exactly once overall -> hero_moves[0] ends at 16. */
            h1.ap = 1;
            CHECK(realmrun_ai_take_turn(&sess.game, 1, NULL, &sess.game.rng,
                                        NULL) == REALMRUN_OK);
            CHECK(h1.skill_learned[0] == 1u && h1.skill_learned[1] == 1u);
            CHECK(h1.learned_skill_count == 2u && h1.ap == 0);
            CHECK(realmrun_hero_knows_spell(&h1, "FIR_BLT") == 1);
            CHECK(hmoves1[0] == 16);

            realmrun_session_free(&sess);
        }

        cleanup_misc_scn(scn, dir);
    }

    TEST_EXIT();
}
