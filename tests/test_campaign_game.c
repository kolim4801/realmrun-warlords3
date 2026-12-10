/* SPDX-License-Identifier: GPL-3.0-or-later */
/* T-M6-04b campaign game-hook tests. A synthetic two-episode campaign of
 * synthetic scenarios is built at test time per the S-M6-01a + S-M4-01d fixture
 * recipes - invented 8.3 codes, no game bytes/names/numbers. Covers starting an
 * episode as a realmrun_game, per-episode Rules<i>.ini typed-load (present vs
 * absent), win -> advance, finish, and the RRCP v1 progress blob round-trip +
 * corrupt-blob rejection. */
#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE
#include "test_util.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "../src/core/campaign.h"
#include "../src/core/campaign_game.h"
#include "../src/core/game.h"
#include "../src/core/rules.h"
#include "../src/core/scenario.h"
#include "../src/core/scn_ini.h"
#include "../src/core/vfs.h"

/* ---- byte / file helpers ------------------------------------------------- */

static void put_u16le(uint8_t *buf, size_t off, uint16_t v)
{
    buf[off + 0] = (uint8_t)(v & 0xFF);
    buf[off + 1] = (uint8_t)(v >> 8);
}

static void put_slot(uint8_t *buf, size_t off, const char *s)
{
    size_t n = strlen(s);
    memcpy(buf + off, s, n);
    buf[off + n] = 0x00;
}

static void mkpath(const char *dir, const char *rel)
{
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", dir, rel);
    if (mkdir(path, 0755) != 0) { /* ignore EEXIST */ }
}

static char *make_temp_dir(char *path, size_t size)
{
    const char *tmp = getenv("TMPDIR");
    if (!tmp || !*tmp) tmp = ".";
    int len = snprintf(path, size, "%s/realmrun-cg-XXXXXX", tmp);
    char *dir = len >= 0 && (size_t)len < size ? mkdtemp(path) : NULL;
    CHECK(dir != NULL);
    return dir;
}

static void write_file(const char *dir, const char *rel, const uint8_t *data, size_t len)
{
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", dir, rel);
    FILE *f = fopen(path, "wb");
    if (!f) { fprintf(stderr, "fixture setup failed: %s\n", path); exit(2); }
    if (len) fwrite(data, 1, len, f);
    fclose(f);
}

/* ---- synthetic scenario (S-M4-01d recipe: MAP + CITY + SIDES) ------------ */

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
                              int side, uint8_t income, const char *tag)
{
    memset(r, 0, REALMRUN_CITY_STRIDE);
    if (name) { size_t n = strlen(name); memcpy(r, name, n); }
    put_u16le(r, REALMRUN_CITY_X, x);
    put_u16le(r, REALMRUN_CITY_Y, y);
    r[REALMRUN_CITY_OFF_DEFENCE] = 100;
    r[REALMRUN_CITY_OFF_LEVEL]   = 2;
    r[REALMRUN_CITY_OFF_INCOME]  = income;
    r[REALMRUN_CITY_OFF_STYLE]   = 0;
    r[REALMRUN_CITY_OFF_OWNER]   = (uint8_t)side;
    if (tag) {
        size_t n = strlen(tag);
        memcpy(r + REALMRUN_CITY_OFF_PROD, tag, n);
    }
}

/* Writes a self-contained synthetic scenario (two players, one neutral) under
 * <campaign_dir>/SCENARIO/<DIRNAME>/. DIRNAME is upper-case while the Table-A
 * code is lower-case, so start_episode exercises case-insensitive resolution. */
static void build_scenario(const char *campaign_dir, const char *dirname)
{
    char rel[256];
    mkpath(campaign_dir, "SCENARIO"); /* idempotent; parent must exist first */
    snprintf(rel, sizeof(rel), "SCENARIO/%s", dirname);
    mkpath(campaign_dir, rel);

    uint8_t mapbuf[GMAP_FILE];
    build_map(mapbuf);
    char f[512];
    snprintf(f, sizeof(f), "SCENARIO/%s/MAP.DAT", dirname);
    write_file(campaign_dir, f, mapbuf, sizeof(mapbuf));

    const int N = 3;
    size_t clen = 2 + (size_t)N * REALMRUN_CITY_STRIDE;
    uint8_t *city = calloc(1, clen);
    put_u16le(city, 0, (uint16_t)N);
    build_city_record(city + 2 + 0 * REALMRUN_CITY_STRIDE, "Alpha", 1, 1, 1, 10, "foot");
    build_city_record(city + 2 + 1 * REALMRUN_CITY_STRIDE, "Bravo", 6, 6, 2, 20, "rider");
    build_city_record(city + 2 + 2 * REALMRUN_CITY_STRIDE, "Nez",  3, 3, REALMRUN_SIDE_NEUTRAL, 5, "foot");
    snprintf(f, sizeof(f), "SCENARIO/%s/CITY.DAT", dirname);
    write_file(campaign_dir, f, city, clen);
    free(city);

    uint8_t sides[REALMRUN_SIDES_SIZE];
    memset(sides, 0, sizeof(sides));
    sides[1 * REALMRUN_SIDES_RECORD] = 1; /* slot 1 active */
    sides[2 * REALMRUN_SIDES_RECORD] = 1; /* slot 2 active */
    snprintf(f, sizeof(f), "SCENARIO/%s/SIDES.DAT", dirname);
    write_file(campaign_dir, f, sides, sizeof(sides));
}

static void rm_scenario(const char *campaign_dir, const char *dirname)
{
    char p[1024];
    const char *names[] = {"MAP.DAT", "CITY.DAT", "SIDES.DAT", "CITY.INI"};
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        snprintf(p, sizeof(p), "%s/SCENARIO/%s/%s", campaign_dir, dirname, names[i]);
        unlink(p);
    }
    snprintf(p, sizeof(p), "%s/SCENARIO/%s", campaign_dir, dirname);
    rmdir(p);
}

/* ---- synthetic CAMPAIGN.DAT (S-M6-01a recipe) ---------------------------- */

static void build_campaign(uint8_t buf[REALMRUN_CAMPAIGN_SIZE], const char *code, uint16_t n)
{
    memset(buf, 0, REALMRUN_CAMPAIGN_SIZE);
    put_slot(buf, REALMRUN_CAMPAIGN_OFF_CODE, code);
    put_slot(buf, REALMRUN_CAMPAIGN_OFF_TITLE, "Test Campaign");
    put_u16le(buf, REALMRUN_CAMPAIGN_OFF_COUNT, n);
    for (uint16_t i = 0; i < n; i++) {
        char c[16];
        size_t s = (size_t)i * REALMRUN_CAMPAIGN_SLOT;
        snprintf(c, sizeof(c), "scn%u", i);
        put_slot(buf, REALMRUN_CAMPAIGN_OFF_TABLE_A + s, c);
    }
    put_slot(buf, REALMRUN_CAMPAIGN_OFF_REALM, "R1");
}

/* Builds the whole two-episode campaign tree in a fresh temp dir:
 *   CAMPAIGN.DAT (2 episodes -> scn0, scn1)
 *   SCENARIO/SCN0, SCENARIO/SCN1 (upper-case dirs vs lower-case codes)
 *   OPT0/OPT1.DAT, REWARD0.DAT (REWARD1 omitted -> count-1 case)
 *   Rules0.ini present (episode 0), Rules1.ini absent (episode 1)
 * Returns the dir (static buffer owned by caller via dir_out). */
static void build_campaign_tree(char *dir_out)
{
    char tmpl[1024];
    char *dir = make_temp_dir(tmpl, sizeof(tmpl));
    if (!dir) { dir_out[0] = '\0'; return; }
    strcpy(dir_out, dir);

    uint8_t cam[REALMRUN_CAMPAIGN_SIZE];
    build_campaign(cam, "CAMP", 2);
    write_file(dir, "CAMPAIGN.DAT", cam, sizeof(cam));

    build_scenario(dir, "SCN0");
    build_scenario(dir, "SCN1");

    const uint8_t stub[4] = {1, 2, 3, 4};
    write_file(dir, "OPT0.DAT", stub, sizeof(stub));
    write_file(dir, "OPT1.DAT", stub, sizeof(stub));
    write_file(dir, "REWARD0.DAT", stub, sizeof(stub)); /* REWARD1 omitted */

    /* Episode-0 rules: valid .rul with an uppercase section + a couple of keys
     * the typed model knows (HEROES.MaxHeroesPerSide integer, COMBAT switch). */
    const char *rules0 =
        "[HEROES]\r\n"
        "MaxHeroesPerSide = 3\r\n"
        "[COMBAT]\r\n"
        "MedalsForRegulars = On\r\n";
    write_file(dir, "Rules0.ini", (const uint8_t *)rules0, strlen(rules0));
    /* Rules1.ini deliberately absent -> rules_present == 0 on episode 1. */
}

static void teardown_tree(const char *dir)
{
    if (!dir || !dir[0]) return;
    rm_scenario(dir, "SCN0");
    rm_scenario(dir, "SCN1");
    char p[1024];
    snprintf(p, sizeof(p), "%s/SCENARIO", dir); rmdir(p);
    const char *files[] = {"CAMPAIGN.DAT", "OPT0.DAT", "OPT1.DAT", "REWARD0.DAT", "Rules0.ini"};
    for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++) {
        snprintf(p, sizeof(p), "%s/%s", dir, files[i]);
        unlink(p);
    }
    rmdir(dir);
}

static realmrun_game_config base_cfg(void)
{
    realmrun_game_config cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.seed = 7;
    cfg.start_treasury = 100;
    return cfg; /* lookup/victory NULL -> neutral + last-side-standing */
}

/* ---- tests --------------------------------------------------------------- */

static void build_single_episode(const char *dir, const char *rules,
                                 realmrun_campaign *cam)
{
    uint8_t buf[REALMRUN_CAMPAIGN_SIZE];
    build_campaign(buf, "CAMP", 1);
    write_file(dir, "CAMPAIGN.DAT", buf, sizeof(buf));
    CHECK(realmrun_campaign_parse(buf, sizeof(buf), cam) == REALMRUN_OK);
    build_scenario(dir, "SCN0");
    write_file(dir, "Rules0.ini", (const uint8_t *)rules, strlen(rules));
}

static realmrun_campaign_game *start_single_episode(const char *dir,
                                                     const realmrun_campaign *cam,
                                                     realmrun_vfs **vfs)
{
    realmrun_err err = realmrun_vfs_open(vfs, dir, NULL, NULL);
    CHECK(err == REALMRUN_OK);
    if (err != REALMRUN_OK) return NULL;

    realmrun_campaign_game *cg = calloc(1, sizeof(*cg));
    CHECK(cg != NULL);
    if (!cg) return NULL;
    err = realmrun_campaign_game_init(cg, cam, *vfs, "SCENARIO");
    CHECK(err == REALMRUN_OK);
    if (err == REALMRUN_OK) {
        realmrun_game_config cfg = base_cfg();
        err = realmrun_campaign_game_start_episode(cg, &cfg);
        CHECK(err == REALMRUN_OK);
        if (err == REALMRUN_OK) return cg;
        realmrun_campaign_game_free(cg);
    }
    free(cg);
    return NULL;
}

static void test_campaign_rules_slots(void)
{
    char dir[1024];
    if (!make_temp_dir(dir, sizeof(dir))) return;

    realmrun_campaign cam;
    build_single_episode(dir, "One=55055000000H\r\nTwo=55055000000W\r\n", &cam);
    realmrun_vfs *vfs = NULL;
    realmrun_campaign_game *cg = start_single_episode(dir, &cam, &vfs);
    if (cg) {
        CHECK(cg->rules_present == 1);
        CHECK(cg->campaign_rules.loaded == 1);
        CHECK(cg->campaign_rules.slots[0].role == 'H');
        CHECK(cg->campaign_rules.slots[1].role == 'W');
        CHECK(cg->rules.heroes.maxheroesperside.status == REALMRUN_RULE_MISSING);
        realmrun_campaign_game_free(cg);
        free(cg);
    }
    if (vfs) realmrun_vfs_close(vfs);
    teardown_tree(dir);
}

static void test_slot0_compaction(void)
{
    char dir[1024];
    if (!make_temp_dir(dir, sizeof(dir))) return;

    const char *rules =
        "HeroSide=55055000000H\r\n"
        "NULL=00000000000*\r\n"
        "NULL=00000000000*\r\n"
        "NULL=00000000000*\r\n"
        "NULL=00000000000*\r\n"
        "NULL=00000000000*\r\n"
        "NULL=00000000000*\r\n"
        "DarkSide=55055000000W\r\n";
    realmrun_campaign cam;
    build_single_episode(dir, rules, &cam);

    uint8_t sides[REALMRUN_SIDES_SIZE] = {0};
    sides[0] = 1;
    sides[7 * REALMRUN_SIDES_RECORD] = 1;
    write_file(dir, "SCENARIO/SCN0/SIDES.DAT", sides, sizeof(sides));

    uint8_t cities[2 + 2 * REALMRUN_CITY_STRIDE];
    put_u16le(cities, 0, 2);
    build_city_record(cities + 2, "Alpha", 1, 1, 0, 10, "foot");
    build_city_record(cities + 2 + REALMRUN_CITY_STRIDE, "Bravo", 6, 6, 0, 20, "rider");
    write_file(dir, "SCENARIO/SCN0/CITY.DAT", cities, sizeof(cities));

    /* CITY.INI is binary: two guaranteed capital assignments, zero other cities. */
    uint8_t city_ini[2 + 2 * REALMRUN_INI_CITY_REC + 2] = {0};
    put_u16le(city_ini, 0, 2);
    uint8_t *alpha = city_ini + 2;
    uint8_t *bravo = alpha + REALMRUN_INI_CITY_REC;
    put_u16le(alpha, 0, 100);
    put_slot(alpha, 4, "Alpha");
    put_u16le(bravo, 0, 100);
    put_u16le(bravo, 2, 7);
    put_slot(bravo, 4, "Bravo");
    write_file(dir, "SCENARIO/SCN0/CITY.INI", city_ini, sizeof(city_ini));

    realmrun_vfs *vfs = NULL;
    realmrun_campaign_game *cg = start_single_episode(dir, &cam, &vfs);
    if (cg) {
        realmrun_game *g = realmrun_campaign_game_current(cg);
        CHECK(g != NULL);
        if (g) {
            CHECK(g->side_count == 3);
            CHECK(g->sides[1].active && g->sides[2].active);
            CHECK(realmrun_game_side_city_count(g, 1) >= 1);
            CHECK(realmrun_game_side_city_count(g, 2) >= 1);
            CHECK(realmrun_game_advance(g) == -1);
        }
        realmrun_campaign_game_free(cg);
        free(cg);
    }
    if (vfs) realmrun_vfs_close(vfs);
    teardown_tree(dir);
}

static void test_carry_slot_mapping_shift(void)
{
    char dir[1024] = {0};
    build_campaign_tree(dir);
    if (!dir[0]) return;
    const char *rules[] = {
        "One=55055000000H\r\n"
        "NULL=00000000000*\r\nNULL=00000000000*\r\n"
        "NULL=00000000000*\r\nNULL=00000000000*\r\n"
        "NULL=00000000000*\r\nNULL=00000000000*\r\n"
        "Dark=55055000000W\r\n",
        "One=55055000000H\r\nTwo=55055000000W\r\n"
        "NULL=00000000000*\r\nNULL=00000000000*\r\n"
        "NULL=00000000000*\r\nNULL=00000000000*\r\n"
        "NULL=00000000000*\r\nDark=55055000000W\r\n"
    };
    for (int ep = 0; ep < 2; ep++) {
        char rel[64];
        uint8_t sides[REALMRUN_SIDES_SIZE] = {0};
        sides[0] = sides[7 * REALMRUN_SIDES_RECORD] = 1;
        if (ep) sides[REALMRUN_SIDES_RECORD] = 1;
        snprintf(rel, sizeof(rel), "SCENARIO/SCN%d/SIDES.DAT", ep);
        write_file(dir, rel, sides, sizeof(sides));
        snprintf(rel, sizeof(rel), "Rules%d.ini", ep);
        write_file(dir, rel, (const uint8_t *)rules[ep], strlen(rules[ep]));
    }
    const uint8_t reward[2 * REALMRUN_CAMPAIGN_REWARD_BOXES] = {1}; /* +1 strength */
    write_file(dir, "REWARD0.DAT", reward, sizeof(reward));

    realmrun_campaign cam;
    uint8_t campaign[REALMRUN_CAMPAIGN_SIZE];
    build_campaign(campaign, "CAMP", 2);
    CHECK(realmrun_campaign_parse(campaign, sizeof(campaign), &cam) == REALMRUN_OK);
    realmrun_vfs *vfs = NULL;
    realmrun_campaign_game *cg = calloc(1, sizeof(*cg));
    realmrun_campaign_game *loaded = calloc(1, sizeof(*loaded));
    uint8_t *blob = malloc(realmrun_campaign_game_progress_size());
    CHECK(cg && loaded && blob);
    if (!cg || !loaded || !blob) goto cleanup;
    CHECK(realmrun_vfs_open(&vfs, dir, NULL, NULL) == REALMRUN_OK);
    if (!vfs) goto cleanup;
    CHECK(realmrun_campaign_game_init(cg, &cam, vfs, "SCENARIO") == REALMRUN_OK);
    CHECK(realmrun_campaign_game_init(loaded, &cam, vfs, "SCENARIO") == REALMRUN_OK);
    realmrun_hero hero;
    realmrun_hero_init(&hero, "SlotZero");
    CHECK(realmrun_hero_gain_xp(&hero, 123) >= 0);
    const int hero_side = 1;
    realmrun_game_config cfg = base_cfg();
    cfg.heroes = &hero;
    cfg.hero_count = 1;
    cfg.hero_sides = &hero_side;
    CHECK(realmrun_campaign_game_start_episode(cg, &cfg) == REALMRUN_OK);
    realmrun_game *g = realmrun_campaign_game_current(cg);
    CHECK(g != NULL);
    if (!g) goto cleanup;
    CHECK(g->side_count == 3);
    CHECK(cg->gs_to_slot[1] == 0 && cg->gs_to_slot[2] == 7);
    CHECK(realmrun_campaign_game_episode_winner(cg) == -1);
    cg->game.sides[1].treasury = 111;
    cg->game.sides[2].treasury = 4321;
    CHECK(realmrun_campaign_game_advance(cg) == REALMRUN_OK);
    CHECK(cg->carry.hero_count == 1 && cg->carry.heroes[0].side == 8);
    CHECK(cg->carry.treasury[8] == 111 && cg->carry.treasury[7] == 4321);
    CHECK(cg->carry.reward_boxes[0] == 1 && cg->carry.reward_sides == 0xc0);

    size_t wrote = 0;
    CHECK(realmrun_campaign_game_progress_save(cg, blob,
          realmrun_campaign_game_progress_size(), &wrote) == REALMRUN_OK);
    CHECK(realmrun_campaign_game_progress_load(loaded, blob, wrote) == REALMRUN_OK);
    CHECK(realmrun_campaign_current(&loaded->progress) == 1);
    CHECK(loaded->carry.hero_count == 1 && loaded->carry.heroes[0].side == 8);
    CHECK(strcmp(loaded->carry.heroes[0].name, "SlotZero") == 0);
    CHECK(loaded->carry.heroes[0].xp == 123);
    CHECK(loaded->carry.treasury[8] == 111 && loaded->carry.treasury[7] == 4321);
    CHECK(loaded->carry.reward_boxes[0] == 1 && loaded->carry.reward_sides == 0xc0);
    realmrun_hero_init(&hero, "SlotZero");
    CHECK(realmrun_campaign_game_start_episode(loaded, &cfg) == REALMRUN_OK);
    g = realmrun_campaign_game_current(loaded);
    CHECK(g != NULL);
    if (g) {
        CHECK(g->side_count == 4);
        CHECK(loaded->gs_to_slot[1] == 0 && loaded->gs_to_slot[2] == 1 &&
              loaded->gs_to_slot[3] == 7);
        CHECK(g->sides[3].treasury == cfg.start_treasury + 4321);
        CHECK(g->sides[3].unit_bonus.strength == 1);
        CHECK(g->sides[2].treasury == cfg.start_treasury);
        CHECK(g->sides[2].unit_bonus.strength == 0);
        CHECK(g->sides[1].treasury == cfg.start_treasury + 111);
        CHECK(g->sides[1].unit_bonus.strength == 1);
        CHECK(hero.xp == 123);
    }
cleanup:
    if (cg) realmrun_campaign_game_free(cg);
    if (loaded) realmrun_campaign_game_free(loaded);
    free(cg);
    free(loaded);
    free(blob);
    if (vfs) realmrun_vfs_close(vfs);
    char path[1100];
    snprintf(path, sizeof(path), "%s/Rules1.ini", dir);
    unlink(path);
    teardown_tree(dir);
}

/* Start episode 0: scenario loads as a game, Rules0.ini is typed-applied, OPT and
 * REWARD presence is reported. Episode 1 (after advance) has Rules absent and no
 * REWARD (count-1). */
static void test_start_rules_sidecars(const char *dir, realmrun_vfs *vfs,
                                      const realmrun_campaign *cam)
{
    realmrun_campaign_game *cg = calloc(1, sizeof(*cg));
    CHECK(realmrun_campaign_game_init(cg, cam, vfs, "SCENARIO") == REALMRUN_OK);
    CHECK(realmrun_campaign_current(&cg->progress) == 0);
    CHECK(!realmrun_campaign_game_finished(cg));
    CHECK(realmrun_campaign_game_current(cg) == NULL); /* nothing loaded yet */

    realmrun_game_config cfg = base_cfg();
    CHECK(realmrun_campaign_game_start_episode(cg, &cfg) == REALMRUN_OK);

    realmrun_game *g = realmrun_campaign_game_current(cg);
    CHECK(g != NULL);
    if (g) {
        CHECK(g->turn == 1 && g->current == 1);
        CHECK(g->sides[1].active && g->sides[2].active);
        CHECK(g->cities.count == 3);
    }

    /* Rules0.ini present + typed-loaded. */
    CHECK(cg->rules_present == 1);
    CHECK(cg->rules.heroes.maxheroesperside.status == REALMRUN_RULE_OK);
    CHECK(cg->rules.heroes.maxheroesperside.v.integer == 3);
    CHECK(cg->rules.combat.medalsforregulars.status == REALMRUN_RULE_OK);
    CHECK(cg->rules.combat.medalsforregulars.v.onoff == 1);
    /* a key NOT in the file stays at the neutral MISSING placeholder */
    CHECK(cg->rules.quests.easyquests.status == REALMRUN_RULE_MISSING);

    /* sidecars: OPT + Rules + REWARD all present for episode 0. */
    CHECK(cg->sidecars.has_opt == 1);
    CHECK(cg->sidecars.has_rules == 1);
    CHECK(cg->sidecars.has_reward == 1);

    /* starting again while active is rejected */
    CHECK(realmrun_campaign_game_start_episode(cg, &cfg) == REALMRUN_E_INVALID);

    /* Win episode 0 -> advance to episode 1. */
    CHECK(realmrun_campaign_game_advance(cg) == REALMRUN_OK);
    CHECK(realmrun_campaign_game_current(cg) == NULL); /* episode closed */
    CHECK(realmrun_campaign_current(&cg->progress) == 1);

    /* Episode 1: Rules1.ini absent -> rules_present 0, slots MISSING; REWARD absent. */
    CHECK(realmrun_campaign_game_start_episode(cg, &cfg) == REALMRUN_OK);
    CHECK(cg->rules_present == 0);
    CHECK(cg->rules.heroes.maxheroesperside.status == REALMRUN_RULE_MISSING);
    CHECK(cg->sidecars.has_opt == 1);
    CHECK(cg->sidecars.has_rules == 0);
    CHECK(cg->sidecars.has_reward == 0); /* count-1 case */

    /* Win episode 1 -> finished. */
    CHECK(realmrun_campaign_game_advance(cg) == REALMRUN_OK);
    CHECK(realmrun_campaign_game_finished(cg));
    CHECK(realmrun_campaign_current(&cg->progress) == -1);

    /* No episode starts once finished; no advance past the end. */
    CHECK(realmrun_campaign_game_start_episode(cg, &cfg) == REALMRUN_E_OVERRUN);
    CHECK(realmrun_campaign_game_advance(cg) == REALMRUN_E_OVERRUN);

    realmrun_campaign_game_free(cg);
    free(cg);
    (void)dir;
}

/* Drive episode 0 through the real turn loop (as the --play tool does): select
 * production, begin, advance a few turns. No crash; the loss case (no winner)
 * ends the episode without advancing. */
static void test_turn_loop_episode(realmrun_vfs *vfs, const realmrun_campaign *cam)
{
    realmrun_campaign_game *cg = calloc(1, sizeof(*cg));
    CHECK(realmrun_campaign_game_init(cg, cam, vfs, "SCENARIO") == REALMRUN_OK);
    realmrun_game_config cfg = base_cfg();
    CHECK(realmrun_campaign_game_start_episode(cg, &cfg) == REALMRUN_OK);

    realmrun_game *g = realmrun_campaign_game_current(cg);
    CHECK(g != NULL);
    if (g) {
        for (int i = 0; i < g->cities.count; i++) {
            realmrun_city *c = realmrun_city_at(&g->cities, i);
            if (c && c->side != REALMRUN_SIDE_NEUTRAL && c->prod_count > 0)
                realmrun_city_select(c, 0, g->lookup, g->lookup_user);
        }
        realmrun_game_begin_turn(g);
        int winner = -1;
        for (int t = 0; t < 4; t++) {
            winner = realmrun_game_advance(g);
            if (winner >= 0) break;
        }
        /* both players still hold a city -> no winner in this synthetic run */
        CHECK(winner == -1);
        CHECK(realmrun_campaign_game_episode_winner(cg) == -1);
    }

    /* Loss/resign: end the episode without advancing; still on episode 0. */
    realmrun_campaign_game_end_episode(cg);
    CHECK(realmrun_campaign_game_current(cg) == NULL);
    CHECK(realmrun_campaign_current(&cg->progress) == 0);

    realmrun_campaign_game_free(cg);
    free(cg);
}

/* RRCP v1 progress blob: round-trip + every corrupt-blob rejection path. */
static void test_progress_blob(realmrun_vfs *vfs, const realmrun_campaign *cam)
{
    realmrun_campaign_game *cg = calloc(1, sizeof(*cg));
    CHECK(realmrun_campaign_game_init(cg, cam, vfs, "SCENARIO") == REALMRUN_OK);

    /* advance to episode 1 so current != 0 in the blob */
    CHECK(realmrun_campaign_game_advance(cg) == REALMRUN_OK);
    CHECK(realmrun_campaign_current(&cg->progress) == 1);

    size_t sz = realmrun_campaign_game_progress_size();
    CHECK(sz > 0);
    uint8_t *buf = malloc(sz);
    size_t wrote = 0;
    CHECK(realmrun_campaign_game_progress_save(cg, buf, sz, &wrote) == REALMRUN_OK);
    CHECK(wrote <= sz); /* v2 blob is variable-length, capped by progress_size */

    /* too-small capacity rejected */
    CHECK(realmrun_campaign_game_progress_save(cg, buf, 4, NULL) == REALMRUN_E_OVERRUN);

    /* round-trip into a fresh run over the same campaign */
    realmrun_campaign_game *cg2 = calloc(1, sizeof(*cg2));
    CHECK(realmrun_campaign_game_init(cg2, cam, vfs, "SCENARIO") == REALMRUN_OK);
    CHECK(realmrun_campaign_current(&cg2->progress) == 0);
    CHECK(realmrun_campaign_game_progress_load(cg2, buf, sz) == REALMRUN_OK);
    CHECK(cg2->progress.count == cg->progress.count);
    CHECK(cg2->progress.current == cg->progress.current);
    CHECK(realmrun_campaign_current(&cg2->progress) == 1);

    /* ---- corrupt-blob rejection ---- */
    uint8_t *bad = malloc(sz);

    /* short blob -> TRUNCATED (cut inside the v2 carry tail: the writer
     * emitted `wrote` bytes, so wrote-1 clips the final reward boxes) */
    memcpy(bad, buf, sz);
    CHECK(wrote > 19); /* v2 emits at least the 19-B prefix + carry tail */
    CHECK(realmrun_campaign_game_progress_load(cg2, bad, wrote - 1) == REALMRUN_E_TRUNCATED);

    /* bad magic -> INVALID */
    memcpy(bad, buf, sz);
    bad[0] ^= 0xFF;
    CHECK(realmrun_campaign_game_progress_load(cg2, bad, sz) == REALMRUN_E_INVALID);

    /* newer version -> UNSUPPORTED */
    memcpy(bad, buf, sz);
    bad[4] = (uint8_t)(REALMRUN_CAMPAIGN_GAME_SAVE_VERSION + 1);
    CHECK(realmrun_campaign_game_progress_load(cg2, bad, sz) == REALMRUN_E_UNSUPPORTED);

    /* current > count -> INVALID (fixed v2 prefix u16s: count @15, current @17) */
    memcpy(bad, buf, sz);
    bad[17] = 0xFF; bad[18] = 0x00; /* current = 255 >> count */
    CHECK(realmrun_campaign_game_progress_load(cg2, bad, sz) == REALMRUN_E_INVALID);

    /* count out of range (0) -> INVALID */
    memcpy(bad, buf, sz);
    bad[15] = 0x00; bad[16] = 0x00;
    CHECK(realmrun_campaign_game_progress_load(cg2, bad, sz) == REALMRUN_E_INVALID);

    /* identity mismatch: count disagrees with the attached campaign -> INVALID */
    memcpy(bad, buf, sz);
    bad[15] = 0x05; bad[16] = 0x00; /* count = 5 but campaign has 2 */
    bad[17] = 0x00; bad[18] = 0x00; /* keep current <= count */
    CHECK(realmrun_campaign_game_progress_load(cg2, bad, sz) == REALMRUN_E_INVALID);

    /* identity mismatch: wrong campaign code -> INVALID */
    memcpy(bad, buf, sz);
    bad[6] = (bad[6] == 'Z') ? 'Y' : 'Z'; /* first code byte @ offset 4+2 */
    CHECK(realmrun_campaign_game_progress_load(cg2, bad, sz) == REALMRUN_E_INVALID);

    /* null-arg safety */
    CHECK(realmrun_campaign_game_progress_load(NULL, buf, sz) == REALMRUN_E_INVALID);
    CHECK(realmrun_campaign_game_progress_load(cg2, NULL, sz) == REALMRUN_E_INVALID);
    CHECK(realmrun_campaign_game_progress_save(NULL, buf, sz, NULL) == REALMRUN_E_INVALID);

    free(bad);
    free(buf);
    realmrun_campaign_game_free(cg2); free(cg2);
    realmrun_campaign_game_free(cg); free(cg);
}

/* P2-CAMPAIGN-CARRY-EXT: RRCP v3 round-trips the learned skill tiers, the
 * spell book, and the per-item EffectSlots with the carry roster; v2 blobs
 * still load with a skill-less / effect-less carry. */
static void fill_carry_hero(realmrun_campaign_carry_hero *ch)
{
    memset(ch, 0, sizeof(*ch));
    snprintf(ch->name, sizeof(ch->name), "Skx");
    ch->side             = 1;
    ch->xp               = 77;
    ch->level            = 2;
    ch->ap               = 3;
    ch->ap_granted_level = 2;
    ch->skill_learned[0] = 1;
    ch->skill_learned[1] = 1;
    ch->learned_skill_count = 2;
    ch->spell_count = 2;
    snprintf(ch->spellbook[0], sizeof(ch->spellbook[0]), "fire");
    snprintf(ch->spellbook[1], sizeof(ch->spellbook[1]), "ice");
    realmrun_item *it = &ch->items.slots[0];
    snprintf(it->name, sizeof(it->name), "Orb");
    snprintf(it->id, sizeof(it->id), "orb");
    it->value        = 9;
    it->combat_bonus = 4;
    it->occupied     = 1;
    it->has_itm      = 0;
    it->itm_index    = -1;
    it->effects[0].effect_code = REALMRUN_EFFECT_LEADERSHIP;
    it->effects[0].param1      = 5;
    it->effect_count = 1;
    ch->items.count = 1;
}

static void test_progress_blob_v3_carry(realmrun_vfs *vfs, const realmrun_campaign *cam)
{
    realmrun_campaign_game *cg = calloc(1, sizeof(*cg));
    CHECK(realmrun_campaign_game_init(cg, cam, vfs, "SCENARIO") == REALMRUN_OK);
    CHECK(realmrun_campaign_game_advance(cg) == REALMRUN_OK);

    fill_carry_hero(&cg->carry.heroes[0]);
    cg->carry.hero_count = 1;
    cg->carry.treasury[1] = 33;
    cg->carry.reward_boxes[0] = 2;

    /* exact-size contract: progress_len is exactly what the v3 writer emits */
    size_t len = realmrun_campaign_game_progress_len(cg);
    size_t sz = realmrun_campaign_game_progress_size();
    CHECK(sz >= len);
    uint8_t *buf = malloc(sz);
    size_t wrote = 0;
    CHECK(realmrun_campaign_game_progress_save(cg, buf, len, &wrote) == REALMRUN_OK);
    CHECK(wrote == len);

    /* round-trip into a fresh run over the same campaign */
    realmrun_campaign_game *cg2 = calloc(1, sizeof(*cg2));
    CHECK(realmrun_campaign_game_init(cg2, cam, vfs, "SCENARIO") == REALMRUN_OK);
    CHECK(realmrun_campaign_game_progress_load(cg2, buf, len) == REALMRUN_OK);
    CHECK(cg2->carry.hero_count == 1);
    const realmrun_campaign_carry_hero *ch = &cg2->carry.heroes[0];
    CHECK(strcmp(ch->name, "Skx") == 0 && ch->side == 1 && ch->xp == 77);
    CHECK(ch->level == 2 && ch->ap == 3 && ch->ap_granted_level == 2);
    CHECK(ch->skill_learned[0] == 1 && ch->skill_learned[1] == 1);
    CHECK(ch->skill_learned[2] == 0 && ch->learned_skill_count == 2);
    CHECK(ch->spell_count == 2);
    CHECK(strcmp(ch->spellbook[0], "fire") == 0);
    CHECK(strcmp(ch->spellbook[1], "ice") == 0);
    CHECK(ch->spellbook[2][0] == '\0');
    CHECK(ch->items.count == 1 && ch->items.slots[0].occupied == 1);
    const realmrun_item *it = &ch->items.slots[0];
    CHECK(strcmp(it->name, "Orb") == 0 && it->value == 9 && it->combat_bonus == 4);
    CHECK(it->effect_count == 1);
    CHECK(it->effects[0].effect_code == REALMRUN_EFFECT_LEADERSHIP);
    CHECK(it->effects[0].param1 == 5 && it->effects[1].effect_code == 0);
    CHECK(cg2->carry.treasury[1] == 33 && cg2->carry.reward_boxes[0] == 2);

    /* ---- corrupt-v3 rejection (mutate the source, re-save, expect error) ---- */
    cg->carry.heroes[0].skill_learned[2] = 2; /* flag not 0/1 */
    CHECK(realmrun_campaign_game_progress_save(cg, buf, len, &wrote) == REALMRUN_OK);
    CHECK(realmrun_campaign_game_progress_load(cg2, buf, wrote) == REALMRUN_E_INVALID);
    cg->carry.heroes[0].skill_learned[2] = 0;

    cg->carry.heroes[0].learned_skill_count = 3; /* != flag sum */
    CHECK(realmrun_campaign_game_progress_save(cg, buf, sz, &wrote) == REALMRUN_OK);
    CHECK(realmrun_campaign_game_progress_load(cg2, buf, wrote) == REALMRUN_E_INVALID);
    cg->carry.heroes[0].learned_skill_count = 2;

    snprintf(cg->carry.heroes[0].spellbook[1], sizeof(cg->carry.heroes[0].spellbook[1]),
             "FIRE"); /* case-insensitive duplicate of spell 0 */
    CHECK(realmrun_campaign_game_progress_save(cg, buf, sz, &wrote) == REALMRUN_OK);
    CHECK(realmrun_campaign_game_progress_load(cg2, buf, wrote) == REALMRUN_E_INVALID);
    snprintf(cg->carry.heroes[0].spellbook[1], sizeof(cg->carry.heroes[0].spellbook[1]),
             "ice");

    cg->carry.heroes[0].spell_count = REALMRUN_HERO_MAX_SPELLS + 1;
    CHECK(realmrun_campaign_game_progress_save(cg, buf, sz, &wrote) == REALMRUN_OK);
    CHECK(realmrun_campaign_game_progress_load(cg2, buf, wrote) == REALMRUN_E_INVALID);
    cg->carry.heroes[0].spell_count = 2;

    /* leading-whitespace stem rejected (stem_equals alone would skip blanks) */
    snprintf(cg->carry.heroes[0].spellbook[1],
             sizeof(cg->carry.heroes[0].spellbook[1]), " fir");
    CHECK(realmrun_campaign_game_progress_save(cg, buf, sz, &wrote) == REALMRUN_OK);
    CHECK(realmrun_campaign_game_progress_load(cg2, buf, wrote) == REALMRUN_E_INVALID);
    snprintf(cg->carry.heroes[0].spellbook[1],
             sizeof(cg->carry.heroes[0].spellbook[1]), "ice");

    cg->carry.heroes[0].items.slots[0].effects[0].effect_code =
        REALMRUN_EFFECT_LEARN_SPELL; /* LEARN_SPELL never valid on .ITM items */
    CHECK(realmrun_campaign_game_progress_save(cg, buf, sz, &wrote) == REALMRUN_OK);
    CHECK(realmrun_campaign_game_progress_load(cg2, buf, wrote) == REALMRUN_E_INVALID);
    cg->carry.heroes[0].items.slots[0].effects[0].effect_code =
        REALMRUN_EFFECT_LEADERSHIP;

    cg->carry.heroes[0].items.slots[0].effect_count = 2; /* != active slots */
    CHECK(realmrun_campaign_game_progress_save(cg, buf, len, &wrote) == REALMRUN_OK);
    CHECK(realmrun_campaign_game_progress_load(cg2, buf, wrote) == REALMRUN_E_INVALID);
    cg->carry.heroes[0].items.slots[0].effect_count = 1;

    /* clipped tail -> TRUNCATED (the writer emits exactly `wrote` bytes) */
    CHECK(realmrun_campaign_game_progress_save(cg, buf, len, &wrote) == REALMRUN_OK);
    CHECK(realmrun_campaign_game_progress_load(cg2, buf, wrote - 1) ==
          REALMRUN_E_TRUNCATED);

    /* ---- v2 back-compat: a hand-built v2-layout blob still loads, with the
     * pre-v3 semantics (no skill tiers / spell book / item EffectSlots). ---- */
    uint8_t *v2 = malloc(len < 256 ? 256 : len);
    memset(v2, 0, len < 256 ? 256 : len);
    memcpy(v2, "RRCP", 4);
    v2[4] = 2; v2[5] = 0; /* version 2 */
    memset(v2 + 6, 0, REALMRUN_CAMPAIGN_CODE);
    memcpy(v2 + 6, cam->code, strlen(cam->code));
    v2[6 + REALMRUN_CAMPAIGN_CODE]     = (uint8_t)(cam->episode_count & 0xFF);
    v2[7 + REALMRUN_CAMPAIGN_CODE]     = (uint8_t)(cam->episode_count >> 8);
    v2[8 + REALMRUN_CAMPAIGN_CODE]     = 1; /* current = 1 */
    size_t q = 10 + REALMRUN_CAMPAIGN_CODE;
    v2[q++] = 1; v2[q++] = 0;               /* hero_count = 1 */
    v2[q++] = 1;                            /* side */
    v2[q++] = 3; memcpy(v2 + q, "Skx", 3); q += 3;
    for (int b = 0; b < 8; b++) v2[q + b] = (uint8_t)((77LL >> (8 * b)) & 0xFF);
    q += 8;                                 /* xp i64 LE */
    v2[q++] = 2; v2[q++] = 0; v2[q++] = 0; v2[q++] = 0;   /* level */
    v2[q++] = 3; v2[q++] = 0; v2[q++] = 0; v2[q++] = 0;   /* ap */
    v2[q++] = 2; v2[q++] = 0; v2[q++] = 0; v2[q++] = 0;   /* granted */
    v2[q++] = 0;                            /* no items */
    q += (REALMRUN_SIDES_COUNT + 1) * 4 + REALMRUN_CAMPAIGN_REWARD_BOXES * 2;

    CHECK(realmrun_campaign_game_progress_load(cg2, v2, q) == REALMRUN_OK);
    CHECK(cg2->carry.hero_count == 1);
    ch = &cg2->carry.heroes[0];
    CHECK(strcmp(ch->name, "Skx") == 0 && ch->xp == 77 && ch->level == 2);
    CHECK(ch->learned_skill_count == 0 && ch->spell_count == 0);
    CHECK(ch->skill_learned[0] == 0 && ch->spellbook[0][0] == '\0');
    CHECK(ch->items.count == 0);

    free(v2);
    free(buf);
    realmrun_campaign_game_free(cg2); free(cg2);
    realmrun_campaign_game_free(cg); free(cg);
}

/* P2-CAMPAIGN-CARRY-EXT: the carry apply re-binds .ITM-bound satchel items
 * through the destination game's itm_records catalog, so a (possibly stale or
 * effect-less) carried artifact regains the catalog's authoritative
 * EffectSlots; skills/spell book restore onto .HER-bound heroes only. */
static void test_carry_apply_rebind(realmrun_vfs *vfs, const realmrun_campaign *cam)
{
    /* synthetic 216-B .ITM record: name @0, id @0xa0, value @0xb4, one
     * LEADERSHIP(1) param1=7 EffectSlot @0xb8 (spell.h §2.1/§4.2 layout). */
    uint8_t raw[REALMRUN_ITM_SIZE_MIN];
    memset(raw, 0, sizeof(raw));
    memcpy(raw, "Catx", 4);
    memcpy(raw + 0xa0, "catx", 4);
    raw[0xb4] = 11; raw[0xb5] = 0;              /* value u16 LE = 11 */
    raw[0xb8] = REALMRUN_EFFECT_LEADERSHIP;      /* effect_code u16 LE = 1 */
    raw[0xba] = 7;                              /* param1 u16 LE = 7 */
    realmrun_itm itm;
    CHECK(realmrun_itm_read(raw, sizeof(raw), &itm) == REALMRUN_OK);

    realmrun_hero heroes[1];
    realmrun_hero_init(&heroes[0], "Hrx");
    const int hero_sides[1] = {1};
    int hero_moves[1] = {0};

    realmrun_campaign_game *cg = calloc(1, sizeof(*cg));
    CHECK(realmrun_campaign_game_init(cg, cam, vfs, "SCENARIO") == REALMRUN_OK);
    realmrun_game_config cfg = base_cfg();
    cfg.heroes = heroes;
    cfg.hero_count = 1;
    cfg.hero_sides = hero_sides;
    cfg.hero_moves = hero_moves;
    cfg.itm_records = &itm;
    cfg.itm_count = 1;
    CHECK(realmrun_campaign_game_start_episode(cg, &cfg) == REALMRUN_OK);
    realmrun_game *g = realmrun_campaign_game_current(cg);
    CHECK(g != NULL);
    CHECK(g->itm_records == &itm && g->itm_count == 1);

    /* carried hero with a STALE artifact: .ITM-bound at index 0 but carrying a
     * wrong MORALE(5) effect instead of the catalog's LEADERSHIP(1) x7. */
    realmrun_campaign_carry carry;
    memset(&carry, 0, sizeof(carry));
    snprintf(carry.heroes[0].name, sizeof(carry.heroes[0].name), "Hrx");
    carry.heroes[0].side = 1;
    carry.heroes[0].level = 1;
    carry.heroes[0].ap_granted_level = 1;
    realmrun_item *it = &carry.heroes[0].items.slots[0];
    snprintf(it->name, sizeof(it->name), "Stale");
    snprintf(it->id, sizeof(it->id), "catx");
    it->occupied = 1;
    it->has_itm = 1;
    it->itm_index = 0;
    it->effects[0].effect_code = REALMRUN_EFFECT_MORALE; /* stale */
    it->effects[0].param1 = 3;
    it->effect_count = 1;
    carry.heroes[0].items.count = 1;
    carry.hero_count = 1;
    carry.treasury[1] = 5;

    realmrun_campaign_carry_apply(g, &carry);

    CHECK(strcmp(heroes[0].items.slots[0].name, "Stale") == 0); /* name kept */
    CHECK(heroes[0].items.slots[0].has_itm == 1);
    CHECK(heroes[0].items.slots[0].value == 11);               /* from catalog */
    CHECK(heroes[0].items.slots[0].effect_count == 1);
    CHECK(heroes[0].items.slots[0].effects[0].effect_code ==
          REALMRUN_EFFECT_LEADERSHIP);                          /* re-bound */
    CHECK(heroes[0].items.slots[0].effects[0].param1 == 7);
    CHECK(g->sides[1].treasury == 100 + 5);
    /* classless pool hero (has_class == 0) never receives tiers/spells */
    CHECK(heroes[0].learned_skill_count == 0 && heroes[0].spell_count == 0);

    realmrun_campaign_game_free(cg);
    free(cg);
}

/* P2-CAMPAIGN-REWARD-APPLY: banked REWARD boxes apply onto the per-side
 * unit-bonus layer in the documented provisional order (0..4 -> +1 str/hits/
 * view, +2 move, -1 production), reach the engine consumers (combat stack
 * strength/hits, stack sight radius, turn-start move refresh, city build
 * timer), and survive an RRGS round-trip (v8). */
static void test_reward_apply_layer(realmrun_vfs *vfs, const realmrun_campaign *cam)
{
    realmrun_campaign_game *cg = calloc(1, sizeof(*cg));
    CHECK(realmrun_campaign_game_init(cg, cam, vfs, "SCENARIO") == REALMRUN_OK);
    realmrun_game_config cfg = base_cfg();
    CHECK(realmrun_campaign_game_start_episode(cg, &cfg) == REALMRUN_OK);

    realmrun_game *g = realmrun_campaign_game_current(cg);
    CHECK(g != NULL);
    if (g) {
        /* all five boxes banked; the v4 reward_sides bitmask marks side 1 the
         * earner (exact path, no heuristic treasury/hero marker needed) */
        realmrun_campaign_carry carry;
        memset(&carry, 0, sizeof(carry));
        carry.reward_sides = 0x01; /* side 1 */
        for (int k = 0; k < 5; k++) carry.reward_boxes[k] = 1;
        realmrun_campaign_carry_apply(g, &carry);

        const realmrun_side_unit_bonus *b = realmrun_game_side_bonus(g, 1);
        CHECK(b->strength == 1 && b->hits == 1 && b->view == 1);
        CHECK(b->move == 2 && b->production == -1);
        /* side 2 earned nothing: vanilla zero layer */
        const realmrun_side_unit_bonus *b2 = realmrun_game_side_bonus(g, 2);
        CHECK(b2->strength == 0 && b2->hits == 0 && b2->view == 0 &&
              b2->move == 0 && b2->production == 0);
        /* NULL / neutral / out-of-range ids: shared all-zero layer */
        CHECK(realmrun_game_side_bonus(NULL, 1) != NULL);
        CHECK(realmrun_game_side_bonus(g, 0)->move == 0);
        CHECK(realmrun_game_side_bonus(g, 99)->move == 0);

        /* combat stack: the side's +1 str/hits ride on the neutral defaults */
        realmrun_unit u;
        memset(&u, 0, sizeof(u));
        u.kind = 1;
        u.move_max = 10;
        u.move_points = 10;
        int si = realmrun_stack_spawn(&g->stacks, 1, 1, 1, 0);
        realmrun_stack *st = si >= 0 ? realmrun_stack_at(&g->stacks, si) : NULL;
        CHECK(st != NULL);
        if (st) {
            CHECK(realmrun_stack_add_unit(st, u) == REALMRUN_OK);
            realmrun_combat_stack cs;
            realmrun_game_build_combat_stack(g, st, &cs);
            CHECK(cs.count == 1);
            CHECK(cs.units[0].strength == REALMRUN_GAME_UNIT_STRENGTH + 1);
            CHECK(cs.units[0].hits == REALMRUN_GAME_UNIT_HITS + 1);
            CHECK(cs.units[0].hits_left == cs.units[0].hits);
            /* stack sight widens by the +1 view bonus */
            CHECK(realmrun_game_stack_sight(g, st) ==
                  realmrun_game_sight_for(g, st->move_type) + 1u);
            /* turn-start refresh tops the unit's allowance up by +2 */
            realmrun_game_begin_turn(g);
            CHECK(realmrun_stack_move_points(st) == 12);
        }

        /* build timer: same city, zero layer vs -1 production layer */
        int city_i = -1;
        for (int i = 0; i < g->cities.count; i++) {
            realmrun_city *c = realmrun_city_at(&g->cities, i);
            if (c && c->side == 1 && c->prod_count > 0) { city_i = i; break; }
        }
        CHECK(city_i >= 0);
        if (city_i >= 0) {
            realmrun_city *c = realmrun_city_at(&g->cities, city_i);
            g->sides[1].unit_bonus.production = 0;
            CHECK(realmrun_game_select_production(g, city_i, 0) == REALMRUN_OK);
            int base = c->turns_left;
            CHECK(base >= 1);
            g->sides[1].unit_bonus.production = -1;
            CHECK(realmrun_game_select_production(g, city_i, 0) == REALMRUN_OK);
            CHECK(c->turns_left == (base > 1 ? base - 1 : 1));
        }

        /* RRGS round-trip (v8) persists the layer */
        size_t need = realmrun_game_save_size(g);
        uint8_t *blob = malloc(need);
        CHECK(blob != NULL);
        if (blob) {
            CHECK(realmrun_game_save(g, blob, need, NULL) == REALMRUN_OK);
            realmrun_game *g2 = calloc(1, sizeof(*g2));
            CHECK(g2 != NULL);
            if (g2) {
                CHECK(realmrun_game_load(g2, blob, need, g->map, &cfg) ==
                      REALMRUN_OK);
                const realmrun_side_unit_bonus *lb =
                    realmrun_game_side_bonus(g2, 1);
                CHECK(lb->strength == 1 && lb->hits == 1 && lb->view == 1 &&
                      lb->move == 2 && lb->production == -1);
                realmrun_game_free(g2);
                free(g2);
            }
            free(blob);
        }
    }

    realmrun_campaign_game_end_episode(cg);
    realmrun_campaign_game_free(cg);
    free(cg);
}

static void test_init_negatives(realmrun_vfs *vfs, const realmrun_campaign *cam)
{
    realmrun_campaign_game cg;
    CHECK(realmrun_campaign_game_init(NULL, cam, vfs, NULL) == REALMRUN_E_INVALID);
    CHECK(realmrun_campaign_game_init(&cg, NULL, vfs, NULL) == REALMRUN_E_INVALID);
    CHECK(realmrun_campaign_game_init(&cg, cam, NULL, NULL) == REALMRUN_E_INVALID);
    /* default scenario root when NULL/empty */
    CHECK(realmrun_campaign_game_init(&cg, cam, vfs, NULL) == REALMRUN_OK);
    CHECK(strcmp(cg.scenario_root, "SCENARIO") == 0);
    realmrun_campaign_game_free(&cg);
    realmrun_campaign_game_free(NULL); /* safe */
}

int main(void)
{
    test_campaign_rules_slots();
    test_slot0_compaction();
    test_carry_slot_mapping_shift();

    char dir[1024] = {0};
    build_campaign_tree(dir);
    if (!dir[0]) { TEST_EXIT(); }

    /* parse the campaign + open the VFS once; the fixture tree is read-only. */
    unsigned char *cbuf = NULL;
    size_t clen = 0;
    realmrun_vfs *vfs = NULL;
    CHECK(realmrun_vfs_open(&vfs, dir, NULL, NULL) == REALMRUN_OK);
    CHECK(realmrun_vfs_read_file(vfs, "CAMPAIGN.DAT", &cbuf, &clen) == REALMRUN_OK);
    realmrun_campaign cam;
    CHECK(realmrun_campaign_parse(cbuf, clen, &cam) == REALMRUN_OK);
    free(cbuf);

    if (vfs) {
        test_start_rules_sidecars(dir, vfs, &cam);
        test_turn_loop_episode(vfs, &cam);
        test_progress_blob(vfs, &cam);
        test_progress_blob_v3_carry(vfs, &cam);
        test_carry_apply_rebind(vfs, &cam);
        test_reward_apply_layer(vfs, &cam);
        test_init_negatives(vfs, &cam);
        realmrun_vfs_close(vfs);
    }

    teardown_tree(dir);
    TEST_EXIT();
}
