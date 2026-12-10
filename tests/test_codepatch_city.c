/* SPDX-License-Identifier: GPL-3.0-or-later */
/* L1 tests for W3CP F-13 (city-level income scale + L2/L3 production bonus),
 * F-14 (upkeep +1/16 per city owned) and F-18 (gold-site income + stables move),
 * reimplemented from FORMATS §S-M5-W3CP on top of codepatch.{c,h} + city.{c,h} +
 * game.{c,h} (BACKLOG 12i). Each fix tested on vs off; codepatch_fixes=off (the
 * master) must give vanilla. All fixtures synthetic -- no gamedata, no W3CP files,
 * no original numbers (the W3CP behaviour values are reimplemented from the spec
 * prose; the vanilla placeholders are neutral invented values). */
#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE
#include "test_util.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../src/core/city.h"
#include "../src/core/codepatch.h"
#include "../src/core/game.h"
#include "../src/core/movement.h" /* REALMRUN_MOVE_LAND */
#include "../src/core/scenario.h"
#include "../src/core/stack.h"

/* ------------------------------------------------------------------ */
/* helpers                                                             */
/* ------------------------------------------------------------------ */

static void put_u16le(uint8_t *buf, size_t off, uint16_t v)
{
    buf[off + 0] = (uint8_t)(v & 0xFF);
    buf[off + 1] = (uint8_t)(v >> 8);
}

/* A city record with the economy fields we scale: level, income, one army tag. */
static void make_city(realmrun_city *c, uint8_t level, uint8_t income)
{
    uint8_t r[REALMRUN_CITY_STRIDE];
    memset(r, 0, sizeof(r));
    put_u16le(r, REALMRUN_CITY_X, 0);
    put_u16le(r, REALMRUN_CITY_Y, 0);
    r[REALMRUN_CITY_OFF_DEFENCE] = 100;
    r[REALMRUN_CITY_OFF_LEVEL]   = level;
    r[REALMRUN_CITY_OFF_INCOME]  = income;
    r[REALMRUN_CITY_OFF_STYLE]   = 0;
    r[REALMRUN_CITY_OFF_OWNER]   = 1;
    const char *tag = "foot";
    memcpy(r + REALMRUN_CITY_OFF_PROD, tag, strlen(tag));
    CHECK(realmrun_city_from_record(r, "T", 0, 0, c) == REALMRUN_OK);
}

/* Synthetic .ARM record carrying only the measured upkeep-candidate byte
 * stats[5] @0x9e (everything else zero -- synthetic, no gamedata). */
static void make_arm(realmrun_arm *out, uint8_t upkeep_byte)
{
    uint8_t buf[REALMRUN_ARM_SIZE];
    memset(buf, 0, sizeof(buf));
    buf[REALMRUN_ARM_OFF_STATS + REALMRUN_ARM_STAT_UPKEEP] = upkeep_byte;
    CHECK(realmrun_arm_read(buf, sizeof(buf), out) == REALMRUN_OK);
}

/* Flat injected cfg->upkeep hook (5 gp per army, any kind). */
static uint16_t five_gold(uint8_t kind, void *user)
{
    (void)kind;
    (void)user;
    return 5;
}

/* ------------------------------------------------------------------ */
/* F-13 — income scaling x0.5 / 1 / 1.5 by level                        */
/* ------------------------------------------------------------------ */

static void test_f13_income(void)
{
    realmrun_codepatch on, off;
    realmrun_codepatch_defaults(&on);   /* F-13 active (city group on) */
    realmrun_codepatch_defaults(&off);
    off.master = 0;                     /* codepatch_fixes=off -> vanilla */

    realmrun_city l1, l2, l3;
    make_city(&l1, 1, 20);
    make_city(&l2, 2, 20);
    make_city(&l3, 3, 20);

    /* On: level 1 x0.5=10, level 2 x1=20, level 3 x1.5=30 (exact). */
    CHECK(realmrun_city_income_scaled(&l1, &on) == 10);
    CHECK(realmrun_city_income_scaled(&l2, &on) == 20);
    CHECK(realmrun_city_income_scaled(&l3, &on) == 30);

    /* Off (master): every level keeps the raw income -> vanilla. */
    CHECK(realmrun_city_income_scaled(&l1, &off) == 20);
    CHECK(realmrun_city_income_scaled(&l2, &off) == 20);
    CHECK(realmrun_city_income_scaled(&l3, &off) == 20);

    /* NULL cfg is also vanilla (level-independent). */
    CHECK(realmrun_city_income_scaled(&l1, NULL) == 20);
    CHECK(realmrun_city_income_scaled(&l3, NULL) == 20);

    /* city group off alone (master on) disables F-13 but not other fixes. */
    realmrun_codepatch grp = on;
    grp.group[REALMRUN_CODEPATCH_G_CITY] = 0;
    CHECK(realmrun_city_income_scaled(&l1, &grp) == 20);
    CHECK(realmrun_city_income_scaled(&l3, &grp) == 20);

    /* Exact unsigned shift rounding `(base_income * city_level) >> 1`
     * (S-M5-W3CP-b Q5 / 12i-fix):
     * (1) odd base_income = 7 with F-13 enabled yields 3 at L1 (7 >> 1),
     *     7 at L2 (14 >> 1), 10 at L3 (21 >> 1), and 0 at L0 (ruin). */
    realmrun_city c7_0, c7_1, c7_2, c7_3;
    make_city(&c7_0, 0, 7);
    make_city(&c7_1, 1, 7);
    make_city(&c7_2, 2, 7);
    make_city(&c7_3, 3, 7);
    CHECK(realmrun_city_income_scaled(&c7_1, &on) == 3);
    CHECK(realmrun_city_income_scaled(&c7_2, &on) == 7);
    CHECK(realmrun_city_income_scaled(&c7_3, &on) == 10);
    CHECK(realmrun_city_income_scaled(&c7_0, &on) == 0);
    /* Vanilla (off / group-off / NULL) returns unscaled base_income = 7. */
    CHECK(realmrun_city_income_scaled(&c7_0, &off) == 7);
    CHECK(realmrun_city_income_scaled(&c7_1, &off) == 7);
    CHECK(realmrun_city_income_scaled(&c7_3, &grp) == 7);
    CHECK(realmrun_city_income_scaled(&c7_1, NULL) == 7);

    /* Odd base_income = 15: L1 -> 7, L2 -> 15, L3 -> 22, L0 ruin -> 0. */
    realmrun_city c15_0, c15_1, c15_2, c15_3;
    make_city(&c15_0, 0, 15);
    make_city(&c15_1, 1, 15);
    make_city(&c15_2, 2, 15);
    make_city(&c15_3, 3, 15);
    CHECK(realmrun_city_income_scaled(&c15_1, &on) == 7);
    CHECK(realmrun_city_income_scaled(&c15_2, &on) == 15);
    CHECK(realmrun_city_income_scaled(&c15_3, &on) == 22);
    CHECK(realmrun_city_income_scaled(&c15_0, &on) == 0);

    /* Odd base_income = 25: L1 -> 12 (25 >> 1), L3 -> 37 (75 >> 1). */
    realmrun_city o1, o3;
    make_city(&o1, 1, 25);
    make_city(&o3, 3, 25);
    CHECK(realmrun_city_income_scaled(&o1, &on) == 12);
    CHECK(realmrun_city_income_scaled(&o3, &on) == 37);

    /* Level 0 ruin yields 0 when F-13 is on, raw income when F-13 is off;
     * out-of-spec level > 3 keeps raw income. */
    realmrun_city l0, l4;
    make_city(&l0, 0, 20);
    make_city(&l4, 4, 20);
    CHECK(realmrun_city_income_scaled(&l0, &on) == 0);
    CHECK(realmrun_city_income_scaled(&l0, &off) == 20);
    CHECK(realmrun_city_income_scaled(&l4, &on) == 20);
}

/* ------------------------------------------------------------------ */
/* F-13 — produced-army +move / +hits by level                          */
/* ------------------------------------------------------------------ */

static void test_f13_prod_bonus(void)
{
    realmrun_codepatch on, off;
    realmrun_codepatch_defaults(&on);
    realmrun_codepatch_defaults(&off);
    off.master = 0;

    uint16_t mv, hp;

    /* On: level 1 none, level 2 +4 move, level 3 +4 move +1 hits. */
    realmrun_city_prod_bonus(1, &on, &mv, &hp); CHECK(mv == 0 && hp == 0);
    realmrun_city_prod_bonus(2, &on, &mv, &hp);
    CHECK(mv == REALMRUN_CITY_L2_MOVE_BONUS && hp == 0);
    realmrun_city_prod_bonus(3, &on, &mv, &hp);
    CHECK(mv == REALMRUN_CITY_L3_MOVE_BONUS && hp == REALMRUN_CITY_L3_HITS_BONUS);

    /* Off (master) and NULL: no bonus at any level -> vanilla. */
    realmrun_city_prod_bonus(2, &off, &mv, &hp); CHECK(mv == 0 && hp == 0);
    realmrun_city_prod_bonus(3, &off, &mv, &hp); CHECK(mv == 0 && hp == 0);
    realmrun_city_prod_bonus(3, NULL, &mv, &hp); CHECK(mv == 0 && hp == 0);

    /* NULL out pointers tolerated. */
    realmrun_city_prod_bonus(3, &on, NULL, NULL);

    /* Spawn applies the move bonus on the delivered unit. */
    realmrun_city l2, l3;
    make_city(&l2, 2, 20);
    make_city(&l3, 3, 20);
    CHECK(realmrun_city_select(&l2, 0, NULL, NULL) == REALMRUN_OK);
    CHECK(realmrun_city_select(&l3, 0, NULL, NULL) == REALMRUN_OK);

    realmrun_stack_pool pool;
    realmrun_stack_pool_init(&pool);

    int i2 = realmrun_city_spawn_boosted(&l2, &pool, NULL, NULL, &on);
    CHECK(i2 >= 0);
    CHECK(realmrun_stack_at(&pool, i2)->units[0].move_max
          == (uint16_t)(REALMRUN_PROD_MOVE + REALMRUN_CITY_L2_MOVE_BONUS));

    int i3 = realmrun_city_spawn_boosted(&l3, &pool, NULL, NULL, &on);
    CHECK(i3 >= 0);
    CHECK(realmrun_stack_at(&pool, i3)->units[0].move_max
          == (uint16_t)(REALMRUN_PROD_MOVE + REALMRUN_CITY_L3_MOVE_BONUS));
    /* Both fixture cities sit on (0,0): the L3 delivery MERGES into the L2
     * stack, so the delivered unit is the LAST one in the stack. */
    {
        const realmrun_stack *s3 = realmrun_stack_at(&pool, i3);
        CHECK(s3->count >= 2);
        CHECK(s3->units[s3->count - 1].hits_bonus
              == REALMRUN_CITY_L3_HITS_BONUS);
        CHECK(s3->units[0].hits_bonus == 0); /* the L2 unit: no hits bonus */
    }
    CHECK(realmrun_stack_at(&pool, i2)->units[0].hits_bonus == 0);

    /* Off: no bonus -> the plain produced move allowance (vanilla). */
    realmrun_stack_pool pool2;
    realmrun_stack_pool_init(&pool2);
    int io = realmrun_city_spawn_boosted(&l3, &pool2, NULL, NULL, &off);
    CHECK(io >= 0);
    CHECK(realmrun_stack_at(&pool2, io)->units[0].move_max == (uint16_t)REALMRUN_PROD_MOVE);
    CHECK(realmrun_stack_at(&pool2, io)->units[0].hits_bonus == 0);

    /* NULL cfg == plain realmrun_city_spawn (vanilla). */
    realmrun_stack_pool pool3;
    realmrun_stack_pool_init(&pool3);
    int in = realmrun_city_spawn_boosted(&l3, &pool3, NULL, NULL, NULL);
    CHECK(in >= 0);
    CHECK(realmrun_stack_at(&pool3, in)->units[0].move_max == (uint16_t)REALMRUN_PROD_MOVE);
}

static realmrun_scenario *open_fixture(char *dir);
static void cleanup_fixture(const char *dir);

/* F-13: the level-3 produced-army HITS bonus is carried on the unit
 * (realmrun_unit.hits_bonus) and resolved into the combat unit via
 * realmrun_game_combat_unit_for_unit. */
static void test_f13_hits_combat(void)
{
    realmrun_codepatch on, off;
    realmrun_codepatch_defaults(&on);
    realmrun_codepatch_defaults(&off);
    off.master = 0;

    char dir[1024];
    realmrun_scenario *scn = open_fixture(dir);
    CHECK(scn != NULL);
    if (!scn) return;

    realmrun_game *g = calloc(1, sizeof(*g));
    realmrun_game_config cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.seed = 7;
    cfg.start_treasury = 100;
    cfg.codepatch = &on;
    CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);

    realmrun_unit u = {0, 0, 0, REALMRUN_CITY_L3_HITS_BONUS, 0, 0, 0, 0};
    realmrun_combat_unit cu;
    realmrun_game_combat_unit_for_unit(g, &u, &cu);
    CHECK(cu.hits == REALMRUN_GAME_UNIT_HITS + REALMRUN_CITY_L3_HITS_BONUS);
    CHECK(cu.hits_left == cu.hits);

    /* Master off or NULL cfg: the bonus is not applied (vanilla). */
    g->codepatch = &off;
    realmrun_game_combat_unit_for_unit(g, &u, &cu);
    CHECK(cu.hits == REALMRUN_GAME_UNIT_HITS);
    g->codepatch = NULL;
    realmrun_game_combat_unit_for_unit(g, &u, &cu);
    CHECK(cu.hits == REALMRUN_GAME_UNIT_HITS);

    /* Bonus 0 under F-13: identical to realmrun_game_combat_unit_for_kind. */
    u.hits_bonus = 0;
    g->codepatch = &on;
    realmrun_game_combat_unit_for_unit(g, &u, &cu);
    CHECK(cu.hits == REALMRUN_GAME_UNIT_HITS);

    /* NULL unit tolerated (zeroed out). */
    realmrun_game_combat_unit_for_unit(g, NULL, &cu);
    CHECK(cu.hits == 0);

    realmrun_game_free(g);
    free(g);
    realmrun_scenario_close(scn);
    cleanup_fixture(dir);
}

/* ------------------------------------------------------------------ */
/* F-14 - upkeep +1/16 of base per city owned                           */
/* ------------------------------------------------------------------ */

static void test_f14_upkeep(void)
{
    realmrun_codepatch on, off;
    realmrun_codepatch_defaults(&on);
    realmrun_codepatch_defaults(&off);
    off.master = 0;

    /* Off (master) / NULL: base upkeep is unscaled regardless of city count. */
    CHECK(realmrun_game_upkeep_scaled(16, 0, &off) == 16);
    CHECK(realmrun_game_upkeep_scaled(16, 16, &off) == 16);
    CHECK(realmrun_game_upkeep_scaled(16, 8, NULL) == 16);

    /* On: base x (1 + cities/16). */
    CHECK(realmrun_game_upkeep_scaled(16, 0, &on) == 16);  /* no cities: x1 */
    CHECK(realmrun_game_upkeep_scaled(16, 16, &on) == 32); /* 16 cities: x2 */
    CHECK(realmrun_game_upkeep_scaled(16, 8, &on) == 24);  /* 8 cities: x1.5 */
    CHECK(realmrun_game_upkeep_scaled(10, 8, &on) == 15);  /* 80/16=5 -> 15 */

    /* Scaling grows with city count (monotone). */
    CHECK(realmrun_game_upkeep_scaled(32, 1, &on) == 34);  /* +32/16=2 */
    CHECK(realmrun_game_upkeep_scaled(32, 2, &on) == 36);  /* +64/16=4 */

    /* Exact unsigned shift rounding `base_upkeep + ((base_upkeep * cities_owned) >> 4)`
     * (S-M5-W3CP-b Q5 / 12i-fix):
     * base_upkeep = 50, cities_owned = 3 -> 50 + ((50 * 3) >> 4) = 59;
     * cities_owned = 0 -> 50; 10, 5 -> 13; 15, 1 -> 15; 16, 1 -> 17; 5, 2 -> 5. */
    CHECK(realmrun_game_upkeep_scaled(50, 3, &on) == 59);
    CHECK(realmrun_game_upkeep_scaled(50, 0, &on) == 50);
    CHECK(realmrun_game_upkeep_scaled(50, 3, &off) == 50);
    CHECK(realmrun_game_upkeep_scaled(50, 3, NULL) == 50);
    CHECK(realmrun_game_upkeep_scaled(10, 5, &on) == 13);
    CHECK(realmrun_game_upkeep_scaled(15, 1, &on) == 15);
    CHECK(realmrun_game_upkeep_scaled(16, 1, &on) == 17);
    CHECK(realmrun_game_upkeep_scaled(5, 2, &on) == 5);

    /* upkeep group off alone (master on) disables only F-14. */
    realmrun_codepatch grp = on;
    grp.group[REALMRUN_CODEPATCH_G_UPKEEP] = 0;
    CHECK(realmrun_game_upkeep_scaled(16, 16, &grp) == 16);

    /* Neutral placeholder upkeep value is a flat per-army amount (not original). */
    CHECK(realmrun_upkeep_neutral(0, NULL) == REALMRUN_UPKEEP_GOLD);
    CHECK(realmrun_upkeep_neutral(7, NULL) == REALMRUN_UPKEEP_GOLD);

    /* P1-UPKEEP data-driven table: realmrun_upkeep_from_arm returns the
     * measured @0x9e stats[5] byte inside the 1..16 range, neutral outside. */
    realmrun_arm a7, a16, a0, a99;
    make_arm(&a7, 7);
    make_arm(&a16, 16);
    make_arm(&a0, 0);
    make_arm(&a99, 99);
    CHECK(realmrun_upkeep_from_arm(&a7) == 7);
    CHECK(realmrun_upkeep_from_arm(&a16) == 16);
    CHECK(realmrun_upkeep_from_arm(&a0) == REALMRUN_UPKEEP_GOLD);  /* 0: no data */
    CHECK(realmrun_upkeep_from_arm(&a99) == REALMRUN_UPKEEP_GOLD); /* out of 1..16 */
    CHECK(realmrun_upkeep_from_arm(NULL) == REALMRUN_UPKEEP_GOLD);
}

/* A no-op custom lookup: its mere presence re-maps kinds (provenance rule). */
static void probe_lookup(const char *tag, realmrun_unit_spec *out, void *user)
{
    realmrun_unit_spec_neutral(tag, out, user);
}

static void test_f14_upkeep_for_kind(void)
{
    realmrun_arm arms[2];
    make_arm(&arms[0], 12);
    make_arm(&arms[1], 2);

    realmrun_game *probe = calloc(1, sizeof(*probe));
    CHECK(probe != NULL);
    if (!probe) return;
    probe->arms = arms;
    probe->arm_count = 2;

    /* Arms attached (no custom lookup): kind indexes the ARM table. */
    CHECK(realmrun_upkeep_for_kind(probe, 0) == 12);
    CHECK(realmrun_upkeep_for_kind(probe, 1) == 2);
    /* Past arm_count and hero kinds: neutral flat ((?) hero upkeep, no .ARM). */
    CHECK(realmrun_upkeep_for_kind(probe, 2) == REALMRUN_UPKEEP_GOLD);
    CHECK(realmrun_upkeep_for_kind(probe, REALMRUN_GAME_HERO_KIND_BASE) ==
          REALMRUN_UPKEEP_GOLD);

    /* An injected g->upkeep hook overrides the table AND hero kinds. */
    probe->upkeep = five_gold;
    CHECK(realmrun_upkeep_for_kind(probe, 0) == 5);
    CHECK(realmrun_upkeep_for_kind(probe, REALMRUN_GAME_HERO_KIND_BASE) == 5);
    probe->upkeep = NULL;

    /* A custom g->lookup re-maps kinds to opaque slot tags -> neutral flat,
     * mirroring resolve_unit_kind_for_city_slot's provenance rule. */
    probe->lookup = probe_lookup;
    CHECK(realmrun_upkeep_for_kind(probe, 0) == REALMRUN_UPKEEP_GOLD);
    probe->lookup = NULL;
    probe->arms = NULL;
    probe->arm_count = 0;
    CHECK(realmrun_upkeep_for_kind(probe, 0) == REALMRUN_UPKEEP_GOLD);
    free(probe);

    CHECK(realmrun_upkeep_for_kind(NULL, 0) == REALMRUN_UPKEEP_GOLD);
}

/* ------------------------------------------------------------------ */
/* F-18 — gold-site income + stables move bonus                         */
/* ------------------------------------------------------------------ */

static void test_f18_sites(void)
{
    realmrun_codepatch on, off;
    realmrun_codepatch_defaults(&on);
    realmrun_codepatch_defaults(&off);
    off.master = 0;

    /* On: the reimplemented W3CP values ports 10, troves 20, fields 30, mines 50. */
    CHECK(realmrun_site_income(REALMRUN_SITE_PORT,  &on) == 10);
    CHECK(realmrun_site_income(REALMRUN_SITE_TROVE, &on) == 20);
    CHECK(realmrun_site_income(REALMRUN_SITE_FIELD, &on) == 30);
    CHECK(realmrun_site_income(REALMRUN_SITE_MINE,  &on) == 50);

    /* Off (master) / NULL: the neutral vanilla placeholder for every type. */
    CHECK(realmrun_site_income(REALMRUN_SITE_MINE,  &off) == REALMRUN_SITE_VANILLA_GOLD);
    CHECK(realmrun_site_income(REALMRUN_SITE_PORT,  &off) == REALMRUN_SITE_VANILLA_GOLD);
    CHECK(realmrun_site_income(REALMRUN_SITE_FIELD, NULL) == REALMRUN_SITE_VANILLA_GOLD);

    /* sites-income group off alone (master on) disables only F-18. */
    realmrun_codepatch grp = on;
    grp.group[REALMRUN_CODEPATCH_G_SITES_INCOME] = 0;
    CHECK(realmrun_site_income(REALMRUN_SITE_MINE, &grp) == REALMRUN_SITE_VANILLA_GOLD);

    /* Out-of-range type -> 0 on and off. */
    CHECK(realmrun_site_income(REALMRUN_SITE_TYPE_COUNT, &on) == 0);
    CHECK(realmrun_site_income((realmrun_site_type)-1, &on) == 0);

    /* Stables move bonus: +4 W3CP on, +2 vanilla off / NULL. */
    CHECK(realmrun_stables_move_bonus(&on) == REALMRUN_STABLES_MOVE_W3CP);
    CHECK(realmrun_stables_move_bonus(&off) == REALMRUN_STABLES_MOVE_VANILLA);
    CHECK(realmrun_stables_move_bonus(NULL) == REALMRUN_STABLES_MOVE_VANILLA);
    CHECK(realmrun_stables_move_bonus(&grp) == REALMRUN_STABLES_MOVE_VANILLA);
}

/* ------------------------------------------------------------------ */
/* Game-level integration: begin-turn flows income, upkeep and sites    */
/* ------------------------------------------------------------------ */

#define GW 8
#define GH 8
#define GSTRIDE 8
#define GMAP_FILE (REALMRUN_MAP_HEADER + GSTRIDE * GH * REALMRUN_MAP_CELL)

static void build_map(uint8_t *buf)
{
    memset(buf, 0, GMAP_FILE);
    put_u16le(buf, 0, GW);
    put_u16le(buf, 2, GH);
    put_u16le(buf, 4, GSTRIDE);
    put_u16le(buf, 6, 3);
    put_u16le(buf, 8, GSTRIDE * GH);
    put_u16le(buf, 10, REALMRUN_MAP_MINI_H);
    put_u16le(buf, 12, REALMRUN_MAP_MINI_W);
}

static void build_city_record(uint8_t *r, const char *name, uint16_t x, uint16_t y,
                               int side, uint8_t level, uint8_t income)
{
    memset(r, 0, REALMRUN_CITY_STRIDE);
    if (name) { size_t n = strlen(name); memcpy(r, name, n); }
    put_u16le(r, REALMRUN_CITY_X, x);
    put_u16le(r, REALMRUN_CITY_Y, y);
    r[REALMRUN_CITY_OFF_DEFENCE] = 100;
    r[REALMRUN_CITY_OFF_LEVEL]   = level;
    r[REALMRUN_CITY_OFF_INCOME]  = income;
    r[REALMRUN_CITY_OFF_STYLE]   = 0;
    r[REALMRUN_CITY_OFF_OWNER]   = (uint8_t)side;
    const char *tag = "foot";
    memcpy(r + REALMRUN_CITY_OFF_PROD, tag, strlen(tag));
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

/* Side 1 owns two level-3 cities (income 20 each); side 2 one level-2 city.
 * Players = SIDES slots 1 and 2. */
static realmrun_scenario *open_fixture(char *dir_out)
{
    char tmpl[] = "/tmp/realmrun-cpcity-XXXXXX";
    char *dir = mkdtemp(tmpl);
    CHECK(dir != NULL);
    if (!dir) return NULL;
    strcpy(dir_out, dir);

    uint8_t mapbuf[GMAP_FILE];
    build_map(mapbuf);
    write_file(dir, "MAP.DAT", mapbuf, sizeof(mapbuf));

    const int N = 3;
    size_t clen = 2 + (size_t)N * REALMRUN_CITY_STRIDE;
    uint8_t *city = calloc(1, clen);
    put_u16le(city, 0, (uint16_t)N);
    build_city_record(city + 2 + 0 * REALMRUN_CITY_STRIDE, "A", 1, 1, 1, 3, 20);
    build_city_record(city + 2 + 1 * REALMRUN_CITY_STRIDE, "B", 2, 2, 1, 3, 20);
    build_city_record(city + 2 + 2 * REALMRUN_CITY_STRIDE, "C", 6, 6, 2, 2, 20);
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

static void cleanup_fixture(const char *dir)
{
    const char *names[] = {"MAP.DAT", "CITY.DAT", "SIDES.DAT"};
    char path[1024];
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        snprintf(path, sizeof(path), "%s/%s", dir, names[i]);
        unlink(path);
    }
    rmdir(dir);
}

/* Pre-place a side-1 stack of `n` units so upkeep has armies to scale. */
static void place_stack(realmrun_game *g, int n)
{
    int idx = realmrun_stack_spawn(&g->stacks, 1, 0, 0, REALMRUN_MOVE_LAND);
    CHECK(idx >= 0);
    realmrun_stack *s = realmrun_stack_at(&g->stacks, idx);
    for (int i = 0; i < n; i++) {
        realmrun_unit u = {.move_points = 1, .move_max = 1, .kind = 0};
        CHECK(realmrun_stack_add_unit(s, u) == REALMRUN_OK);
    }
}

static int32_t side1_begin(const realmrun_scenario *scn, const realmrun_codepatch *cp)
{
    realmrun_game *g = calloc(1, sizeof(*g));
    realmrun_game_config cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.seed = 7;
    cfg.start_treasury = 100;
    cfg.codepatch = cp;             /* NULL => vanilla */
    static const realmrun_site sites[] = {
        {1, REALMRUN_SITE_MINE},    /* side 1 owns a mine */
        {2, REALMRUN_SITE_PORT},    /* side 2 owns a port (not credited to side 1) */
    };
    cfg.sites = sites;
    cfg.site_count = 2;
    CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);
    CHECK(g->current == 1);
    place_stack(g, 2);              /* two armies, neutral upkeep 1 each */

    realmrun_game_begin_turn(g);
    int32_t t = g->sides[1].treasury;
    realmrun_game_free(g);
    free(g);
    return t;
}

static void test_game_begin_turn(const realmrun_scenario *scn)
{
    realmrun_codepatch on, off;
    realmrun_codepatch_defaults(&on);
    realmrun_codepatch_defaults(&off);
    off.master = 0;

    /* Fixes ON: income 2 x L3(20->30)=60, upkeep base 2 x (1+2/16)=2, mine +50.
     * 100 + 60 - 2 + 50 = 208. */
    CHECK(side1_begin(scn, &on) == 208);

    /* Master OFF = vanilla: income 20+20=40, upkeep base 2 (unscaled),
     * site placeholder 2. 100 + 40 - 2 + 2 = 140. */
    CHECK(side1_begin(scn, &off) == 140);

    /* NULL codepatch behaves like vanilla too. */
    CHECK(side1_begin(scn, NULL) == 140);
}

/* As side1_begin, but with .ARM records attached (the data-driven upkeep
 * table), explicit per-unit kinds, a spawn tile (garrison tests use the
 * fixture's city tiles) and an optional cfg->upkeep hook override. */
static int32_t side1_begin_arms(const realmrun_scenario *scn,
                                const realmrun_codepatch *cp,
                                const realmrun_arm *arms, size_t arm_count,
                                const uint8_t *kinds, int n_units,
                                uint16_t sx, uint16_t sy,
                                realmrun_upkeep_lookup hook)
{
    realmrun_game *g = calloc(1, sizeof(*g));
    realmrun_game_config cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.seed = 7;
    cfg.start_treasury = 100;
    cfg.codepatch = cp;             /* NULL => vanilla */
    cfg.arms = arms;
    cfg.arm_count = arm_count;
    cfg.upkeep = hook;
    CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);
    CHECK(g->current == 1);
    int idx = realmrun_stack_spawn(&g->stacks, 1, sx, sy, REALMRUN_MOVE_LAND);
    CHECK(idx >= 0);
    realmrun_stack *s = realmrun_stack_at(&g->stacks, idx);
    for (int i = 0; i < n_units; i++) {
        realmrun_unit u = {.move_points = 1, .move_max = 1, .kind = kinds[i]};
        CHECK(realmrun_stack_add_unit(s, u) == REALMRUN_OK);
    }

    realmrun_game_begin_turn(g);
    int32_t t = g->sides[1].treasury;
    realmrun_game_free(g);
    free(g);
    return t;
}

/* P1-UPKEEP: the flat per-army placeholder is replaced by the ARM-derived
 * @0x9e table whenever .ARM records are attached; the injected cfg->upkeep
 * hook still overrides it; hero kinds stay on the neutral placeholder. */
static void test_game_begin_turn_upkeep_arms(const realmrun_scenario *scn)
{
    realmrun_codepatch on, off;
    realmrun_codepatch_defaults(&on);
    realmrun_codepatch_defaults(&off);
    off.master = 0;

    realmrun_arm arms[2];
    make_arm(&arms[0], 12); /* kind 0: 12 gp/turn */
    make_arm(&arms[1], 2);  /* kind 1:  2 gp/turn */

    /* 2 x kind0 + 1 x kind1 = base 26. Vanilla: 100 + 40 - 26 = 114.
     * (0,0) is open ground -- not garrisoned. */
    const uint8_t mixed[] = {0, 0, 1};
    CHECK(side1_begin_arms(scn, &off, arms, 2, mixed, 3, 0, 0, NULL) == 114);
    CHECK(side1_begin_arms(scn, NULL, arms, 2, mixed, 3, 0, 0, NULL) == 114);

    /* F-14 on: income 2 x L3(20->30)=60, upkeep 26 + ((26*2)>>4)=29.
     * 100 + 60 - 29 = 131. */
    CHECK(side1_begin_arms(scn, &on, arms, 2, mixed, 3, 0, 0, NULL) == 131);

    /* Injected cfg->upkeep hook overrides the ARM table: 3 x 5 = 15
     * -> vanilla 100 + 40 - 15 = 125 (F-14 off). */
    CHECK(side1_begin_arms(scn, &off, arms, 2, mixed, 3, 0, 0, five_gold) == 125);

    /* Hero kind (>= 0x80) has no .ARM record: neutral 1 per army.
     * 12 + 1 = 13 -> vanilla 100 + 40 - 13 = 127. */
    const uint8_t withhero[] = {0, REALMRUN_GAME_HERO_KIND_BASE};
    CHECK(side1_begin_arms(scn, &off, arms, 2, withhero, 2, 0, 0, NULL) == 127);
}

/* P2-UPKEEP-GARRISON: the manual-stated garrison discount (garrisoned armies
 * cost 1/3) -- stacks on their OWN city tile pay 1/3 of their per-army upkeep
 * sum (rounded to nearest, an engine choice; the original rounding is (?)),
 * composing with the @0x9e table, the hook override and F-14 scaling. */
static void test_game_begin_turn_upkeep_garrison(const realmrun_scenario *scn)
{
    realmrun_codepatch on, off;
    realmrun_codepatch_defaults(&on);
    realmrun_codepatch_defaults(&off);
    off.master = 0;

    /* Pure rounding: (n + 1) / 3 rounds to nearest (1/3 -> 0, 2/3 -> 1;
     * exact thirds stay exact; no data / negative -> 0). */
    CHECK(realmrun_upkeep_garrison_third(0) == 0);
    CHECK(realmrun_upkeep_garrison_third(1) == 0);
    CHECK(realmrun_upkeep_garrison_third(2) == 1);
    CHECK(realmrun_upkeep_garrison_third(3) == 1);
    CHECK(realmrun_upkeep_garrison_third(4) == 1);
    CHECK(realmrun_upkeep_garrison_third(5) == 2);
    CHECK(realmrun_upkeep_garrison_third(6) == 2);
    CHECK(realmrun_upkeep_garrison_third(26) == 9);
    CHECK(realmrun_upkeep_garrison_third(128) == 43);
    CHECK(realmrun_upkeep_garrison_third(-5) == 0);

    realmrun_arm arms[2];
    make_arm(&arms[0], 12); /* kind 0: 12 gp/turn */
    make_arm(&arms[1], 2);  /* kind 1:  2 gp/turn */
    const uint8_t mixed[] = {0, 0, 1};

    /* Own city tile "A" (1,1, side 1): 12+12+2=26 -> third (26+1)/3=9.
     * Vanilla: 100 + 40 - 9 = 131. */
    CHECK(side1_begin_arms(scn, &off, arms, 2, mixed, 3, 1, 1, NULL) == 131);
    CHECK(side1_begin_arms(scn, NULL, arms, 2, mixed, 3, 1, 1, NULL) == 131);

    /* Second own city "B" (2,2) garrisons the same: 131. */
    CHECK(side1_begin_arms(scn, &off, arms, 2, mixed, 3, 2, 2, NULL) == 131);

    /* Enemy city tile "C" (6,6, side 2): NOT garrisoned -> full 26 -> 114. */
    CHECK(side1_begin_arms(scn, &off, arms, 2, mixed, 3, 6, 6, NULL) == 114);

    /* F-14 composes on the discounted base: 9 + ((9*2)>>4) = 10
     * -> 100 + 60 - 10 = 150. */
    CHECK(side1_begin_arms(scn, &on, arms, 2, mixed, 3, 1, 1, NULL) == 150);

    /* Neutral placeholder garrisons too (no .ARM): 2 x 1 = 2 -> (2+1)/3=1
     * -> vanilla 100 + 40 - 1 = 139. */
    CHECK(side1_begin_arms(scn, &off, NULL, 0, mixed, 2, 1, 1, NULL) == 139);

    /* Hook override inside a garrison: 3 x 5 = 15 -> (15+1)/3 = 5
     * -> vanilla 100 + 40 - 5 = 135. */
    CHECK(side1_begin_arms(scn, &off, arms, 2, mixed, 3, 1, 1, five_gold) == 135);
}

int main(void)
{
    test_f13_income();
    test_f13_prod_bonus();
    test_f13_hits_combat();
    test_f14_upkeep();
    test_f14_upkeep_for_kind();
    test_f18_sites();

    char dir[1024];
    realmrun_scenario *scn = open_fixture(dir);
    if (scn) {
        test_game_begin_turn(scn);
        test_game_begin_turn_upkeep_arms(scn);
        test_game_begin_turn_upkeep_garrison(scn);
        realmrun_scenario_close(scn);
    }
    cleanup_fixture(dir);

    TEST_EXIT();
}
