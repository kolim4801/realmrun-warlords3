/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE /* macOS hides mkdtemp under strict POSIX */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "city.h"
#include "diplomacy.h"
#include "frontend_session.h"
#include "game.h"
#include "hero.h"
#include "records.h"
#include "rng.h"
#include "scenario.h"
#include "scn_ini.h"

#define CHECK(cond)                                                        \
    do {                                                                   \
        if (!(cond)) {                                                     \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            exit(1);                                                       \
        }                                                                  \
    } while (0)

static void put_u16le(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
}

static void write_file_bytes(const char *path, const uint8_t *buf, size_t n)
{
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    CHECK(fwrite(buf, 1, n, f) == n);
    fclose(f);
}

static void make_fixture_dir(char *path, size_t size)
{
    const char *tmpdir = getenv("TMPDIR");
    if (!tmpdir || !*tmpdir)
        tmpdir = "/tmp";
    int len = snprintf(path, size, "%s/test_scn_ini.XXXXXX", tmpdir);
    CHECK(len >= 0 && (size_t)len < size);
    CHECK(mkdtemp(path) != NULL);
}

static void remove_fixture_dir(const char *dir)
{
    const char *files[] = {
        "MAP.DAT", "CITY.DAT", "RUIN.DAT", "SITE.DAT", "SIDES.DAT",
        "TERRAIN.DAT", "TERRCOL.DAT", "ITEM.DAT", "MISC.DAT", "SCENARIO.DAT",
        "CITY.INI", "ARMY.INI", "HERO.INI", "ITEM.INI", "DIPLOM.INI",
    };
    char path[600];
    for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++) {
        int len = snprintf(path, sizeof(path), "%s/%s", dir, files[i]);
        CHECK(len >= 0 && (size_t)len < sizeof(path));
        CHECK(unlink(path) == 0);
    }
    CHECK(rmdir(dir) == 0);
}

static void build_synthetic_scenario_with_ini(const char *dir)
{
    char p[600];

    /* Minimal valid 32x32 MAP.DAT */
    {
        uint16_t w = 32, h = 32, stride = 32, lg = 5, padded = 1024;
        size_t len = REALMRUN_MAP_HEADER + (size_t)padded * REALMRUN_MAP_CELL;
        uint8_t *m = calloc(1, len);
        CHECK(m != NULL);
        put_u16le(m + 0, w);
        put_u16le(m + 2, h);
        put_u16le(m + 4, stride);
        put_u16le(m + 6, lg);
        put_u16le(m + 8, padded);
        put_u16le(m + 10, REALMRUN_MAP_MINI_H);
        put_u16le(m + 12, REALMRUN_MAP_MINI_W);
        snprintf(p, sizeof(p), "%s/MAP.DAT", dir);
        write_file_bytes(p, m, len);
        free(m);
    }

    /* CITY.DAT with intentionally wrong @169 byte (gives Outpost=0, DrakGate=1,
     * Gnollway=1) so CITY.INI override is unambiguously tested. */
    {
        uint8_t b[2 + 3 * REALMRUN_CITY_STRIDE];
        memset(b, 0, sizeof(b));
        put_u16le(b, 3);
        const char *names[3] = { "DrakGate", "Outpost", "Gnollway" };
        const uint16_t xs[3] = { 5, 20, 12 };
        const uint16_t ys[3] = { 5, 20, 12 };
        for (int i = 0; i < 3; i++) {
            uint8_t *r = b + 2 + i * REALMRUN_CITY_STRIDE;
            snprintf((char *)r, REALMRUN_SCN_NAME, "%s", names[i]);
            put_u16le(r + 160, 100);
            put_u16le(r + 162, xs[i]);
            put_u16le(r + 164, ys[i]);
            r[166] = 1;
            r[167] = 20;
            r[168] = 0;
            r[169] = (i == 1) ? 0 : 1; /* stale junk */
            snprintf((char *)(r + 170), 9, "ltinf");
        }
        snprintf(p, sizeof(p), "%s/CITY.DAT", dir);
        write_file_bytes(p, b, sizeof(b));
    }

    /* RUIN.DAT: 1 ruin named "Storage Well" at (8,8) */
    {
        uint8_t b[2 + REALMRUN_RUIN_STRIDE];
        memset(b, 0, sizeof(b));
        put_u16le(b, 1);
        snprintf((char *)(b + 2), REALMRUN_SCN_NAME, "Storage Well");
        put_u16le(b + 2 + REALMRUN_RUIN_X, 8);
        put_u16le(b + 2 + REALMRUN_RUIN_Y, 8);
        snprintf(p, sizeof(p), "%s/RUIN.DAT", dir);
        write_file_bytes(p, b, sizeof(b));
    }

    /* SITE.DAT: 0 sites */
    {
        uint8_t b[2] = { 0, 0 };
        snprintf(p, sizeof(p), "%s/SITE.DAT", dir);
        write_file_bytes(p, b, sizeof(b));
    }

    /* SIDES.DAT: slots 1 (Gnolls) & 2 (Dwarfs) active */
    {
        uint8_t b[REALMRUN_SIDES_SLOTS * REALMRUN_SIDES_RECORD];
        memset(b, 0, sizeof(b));
        for (int s = 1; s <= 2; s++) {
            uint8_t *r = b + s * REALMRUN_SIDES_RECORD;
            r[0] = 1;
            snprintf((char *)(r + 1), 16, "%s", s == 1 ? "Gnolls" : "Dwarfs");
        }
        snprintf(p, sizeof(p), "%s/SIDES.DAT", dir);
        write_file_bytes(p, b, sizeof(b));
    }

    /* Fixed blobs */
    {
        uint8_t z[2000];
        memset(z, 0, sizeof(z));
        snprintf(p, sizeof(p), "%s/TERRAIN.DAT", dir);
        write_file_bytes(p, z, REALMRUN_TERRAIN_SIZE);
        snprintf(p, sizeof(p), "%s/TERRCOL.DAT", dir);
        write_file_bytes(p, z, REALMRUN_TERRCOL_SIZE);
        snprintf(p, sizeof(p), "%s/ITEM.DAT", dir);
        write_file_bytes(p, z, REALMRUN_ITEM_SIZE);
        snprintf(p, sizeof(p), "%s/MISC.DAT", dir);
        write_file_bytes(p, z, REALMRUN_MISC_SIZE);
        snprintf(p, sizeof(p), "%s/SCENARIO.DAT", dir);
        write_file_bytes(p, z, REALMRUN_SCENARIO_MIN);
    }

    /* CITY.INI: c1=2 (DrakGate->1, Outpost->2), c2=3 (Gnollway->1 @ chance 100%) */
    {
        uint8_t b[2 + 2 * 72 + 2 + 3 * 72];
        memset(b, 0, sizeof(b));
        put_u16le(b, 2);
        uint8_t *c1 = b + 2;
        put_u16le(c1 + 0, 100); put_u16le(c1 + 2, 1);
        snprintf((char *)(c1 + 4), 16, "DrakGate");
        snprintf((char *)(c1 + 36), 9, "gnolls");
        put_u16le(c1 + 72 + 0, 100); put_u16le(c1 + 72 + 2, 2);
        snprintf((char *)(c1 + 72 + 4), 16, "Outpost");
        snprintf((char *)(c1 + 72 + 36), 9, "dwarfinf");
        snprintf((char *)(c1 + 72 + 45), 9, "griffons");

        uint8_t *p2 = c1 + 2 * 72;
        put_u16le(p2, 3);
        uint8_t *c2 = p2 + 2;
        memcpy(c2, c1, 2 * 72);
        put_u16le(c2 + 2 * 72 + 0, 100); put_u16le(c2 + 2 * 72 + 2, 1);
        snprintf((char *)(c2 + 2 * 72 + 4), 16, "Gnollway");
        snprintf((char *)(c2 + 2 * 72 + 36), 9, "gnollbow");

        snprintf(p, sizeof(p), "%s/CITY.INI", dir);
        write_file_bytes(p, b, sizeof(b));
    }

    /* ARMY.INI: side 8 neutral @ (10,10) + 5 dwarfinf for side 2 @ (20,20) */
    {
        uint8_t b[2 + 2 * 20];
        memset(b, 0, sizeof(b));
        put_u16le(b, 2);
        uint8_t *a0 = b + 2;
        put_u16le(a0 + 0, 100); put_u16le(a0 + 2, 10); put_u16le(a0 + 4, 10);
        put_u16le(a0 + 6, 3); put_u16le(a0 + 8, 8);
        snprintf((char *)(a0 + 10), 10, "goblins");
        uint8_t *a1 = a0 + 20;
        put_u16le(a1 + 0, 100); put_u16le(a1 + 2, 20); put_u16le(a1 + 4, 20);
        put_u16le(a1 + 6, 5); put_u16le(a1 + 8, 2);
        snprintf((char *)(a1 + 10), 10, "dwarfinf");
        snprintf(p, sizeof(p), "%s/ARMY.INI", dir);
        write_file_bytes(p, b, sizeof(b));
    }

    /* HERO.INI: Gaard Lvl 3 xp=15 @ (5,5) side 1 with spell "haste" */
    {
        uint8_t b[2 + 202];
        memset(b, 0, sizeof(b));
        put_u16le(b, 1);
        uint8_t *h = b + 2;
        put_u16le(h + 0, 100); put_u16le(h + 2, 5); put_u16le(h + 4, 5);
        put_u16le(h + 6, 1);
        snprintf((char *)(h + 8), 20, "Gaard");
        put_u16le(h + 28, 3); put_u16le(h + 30, 15);
        put_u16le(h + 34, 1);
        snprintf((char *)(h + 40), 16, "haste");
        snprintf(p, sizeof(p), "%s/HERO.INI", dir);
        write_file_bytes(p, b, sizeof(b));
    }

    /* ITEM.INI: ground item @ (7,7), hero item on Gaard, ruin item on Storage Well */
    {
        uint8_t b[2 + 3 * 34];
        memset(b, 0, sizeof(b));
        put_u16le(b, 3);
        uint8_t *i0 = b + 2;
        snprintf((char *)i0, 10, "boots");
        put_u16le(i0 + 10, 0); put_u16le(i0 + 12, 100);
        put_u16le(i0 + 14, 7); put_u16le(i0 + 16, 7);

        uint8_t *i1 = i0 + 34;
        snprintf((char *)i1, 10, "keygnoll");
        put_u16le(i1 + 10, 1); put_u16le(i1 + 12, 100);
        snprintf((char *)(i1 + 18), 16, "Gaard");

        uint8_t *i2 = i1 + 34;
        snprintf((char *)i2, 10, "HORNSUMM");
        put_u16le(i2 + 10, 256); put_u16le(i2 + 12, 100);
        snprintf((char *)(i2 + 18), 16, "Storage Well");

        snprintf(p, sizeof(p), "%s/ITEM.INI", dir);
        write_file_bytes(p, b, sizeof(b));
    }

    /* DIPLOM.INI: side 1 & side 2 at WAR (kind=0, val=3) */
    {
        uint8_t b[2 + 10];
        memset(b, 0, sizeof(b));
        put_u16le(b, 1);
        put_u16le(b + 2 + 0, 100);
        put_u16le(b + 2 + 2, 1);
        put_u16le(b + 2 + 4, 2);
        put_u16le(b + 2 + 6, 0);
        put_u16le(b + 2 + 8, 3);
        snprintf(p, sizeof(p), "%s/DIPLOM.INI", dir);
        write_file_bytes(p, b, sizeof(b));
    }
}

static void test_parsers_validation(void)
{
    realmrun_ini_city_table ct;
    realmrun_ini_army_table at;
    realmrun_ini_hero_table ht;
    realmrun_ini_item_table it;
    realmrun_ini_diplom_table dt;

    uint8_t tiny[1] = { 0 };
    CHECK(realmrun_ini_cities_parse(tiny, 1, &ct) == REALMRUN_E_TRUNCATED);
    CHECK(realmrun_ini_armies_parse(tiny, 1, &at) == REALMRUN_E_TRUNCATED);
    CHECK(realmrun_ini_heroes_parse(tiny, 1, &ht) == REALMRUN_E_TRUNCATED);
    CHECK(realmrun_ini_items_parse(tiny, 1, &it) == REALMRUN_E_TRUNCATED);
    CHECK(realmrun_ini_diplom_parse(tiny, 1, &dt) == REALMRUN_E_TRUNCATED);

    uint8_t bad_army[4] = { 1, 0, 0, 0 };
    CHECK(realmrun_ini_armies_parse(bad_army, 4, &at) == REALMRUN_E_TRUNCATED);
    uint8_t extra[3] = { 0, 0, 99 };
    CHECK(realmrun_ini_armies_parse(extra, 3, &at) == REALMRUN_E_INVALID);
    CHECK(realmrun_ini_normalize_side(8) == REALMRUN_SIDE_NEUTRAL);
    CHECK(realmrun_ini_normalize_side(2) == 2);
}

static void test_scenario_ini_open_and_apply(void)
{
    char dir[580];
    make_fixture_dir(dir, sizeof(dir));
    build_synthetic_scenario_with_ini(dir);

    realmrun_frontend_session fs;
    memset(&fs, 0, sizeof(fs));
    realmrun_frontend_opts opts;
    memset(&opts, 0, sizeof(opts));
    opts.scenario_dir = dir;
    opts.seed = 42;
    opts.ai_mask = (1u << 1); /* side 1 AI, side 2 Human */
    opts.have_ai_mask = 1;

    realmrun_err e = realmrun_frontend_session_open(&fs, &opts);
    CHECK(e == REALMRUN_OK);

    const realmrun_game *g = &fs.session.game;
    CHECK(g->cities.count == 3);
    CHECK(g->cities.cities[0].side == 1); /* DrakGate */
    CHECK(g->cities.cities[1].side == 2); /* Outpost was @169=0, overridden by CITY.INI! */
    CHECK(g->cities.cities[2].side == 1); /* Gnollway */
    CHECK(strcmp(g->cities.cities[1].prod[0], "dwarfinf") == 0);
    CHECK(strcmp(g->cities.cities[1].prod[1], "griffons") == 0);

    /* Diplomacy WAR between side 1 & 2 */
    CHECK(realmrun_diplo_relation_of(&fs.session.diplomacy, 1, 2) == REALMRUN_DIPLO_WAR);

    /* Neutral army side 8 -> neutral stack at (10,10), Dwarf 5 units at (20,20) */
    int found_neut = 0, dwarf_units = 0;
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        const realmrun_stack *st = realmrun_stack_at_const(&g->stacks, i);
        if (!st || !st->used) continue;
        if (st->side == REALMRUN_SIDE_NEUTRAL && st->x == 10 && st->y == 10 && st->count == 3)
            found_neut = 1;
        if (st->side == 2 && st->x == 20 && st->y == 20)
            dwarf_units += st->count;
    }
    CHECK(found_neut == 1);
    CHECK(dwarf_units >= 5);

    /* Gaard spawned for side 1 at lvl 3 with haste + item keygnoll */
    int found_gaard = 0;
    for (int hid = 0; hid < REALMRUN_FRONTEND_HERO_POOL; hid++) {
        if (fs.hero_sides[hid] == 1 && strcmp(fs.hero_pool[hid].name, "Gaard") == 0) {
            found_gaard = 1;
            CHECK(fs.hero_pool[hid].level == 3);
            CHECK(fs.hero_pool[hid].xp == 15);
            CHECK(realmrun_hero_knows_spell(&fs.hero_pool[hid], "haste"));
            CHECK(fs.hero_pool[hid].items.count == 1);
            CHECK(strcmp(fs.hero_pool[hid].items.slots[0].id, "keygnoll") == 0);
        }
    }
    CHECK(found_gaard == 1);

    /* Ground item at (7,7) and ruin item mapped to Storage Well (ruin 0) */
    CHECK(realmrun_frontend_has_ground_item_at(&fs, 7, 7) == 1);
    realmrun_item ri;
    uint8_t ricon = 0;
    int rdrop = 0;
    CHECK(realmrun_frontend_claim_ruin_items(&fs, 0, 2, 8, 8, &ri, &ricon, &rdrop) == 1);
    CHECK(strcmp(ri.id, "HORNSUMM") == 0);

    realmrun_frontend_session_close(&fs);
    remove_fixture_dir(dir);
}

static void test_slot0_newgame_setup(void)
{
    char dir[580];
    make_fixture_dir(dir, sizeof(dir));
    build_synthetic_scenario_with_ini(dir);

    char p[600];
    /* Override SIDES.DAT with sparse active slots {0 ("Explorers"), 7 ("Mordaine")}. */
    {
        uint8_t b[REALMRUN_SIDES_SLOTS * REALMRUN_SIDES_RECORD];
        memset(b, 0, sizeof(b));
        b[0 * REALMRUN_SIDES_RECORD] = 1;
        snprintf((char *)(b + 0 * REALMRUN_SIDES_RECORD + 1), 16, "Explorers");
        b[7 * REALMRUN_SIDES_RECORD] = 1;
        snprintf((char *)(b + 7 * REALMRUN_SIDES_RECORD + 1), 16, "Mordaine");
        snprintf(p, sizeof(p), "%s/SIDES.DAT", dir);
        write_file_bytes(p, b, sizeof(b));
    }
    /* Override CITY.INI: DrakGate -> slot 0, Outpost -> slot 7. */
    {
        uint8_t b[2 + 2 * 72 + 2 + 2 * 72];
        memset(b, 0, sizeof(b));
        put_u16le(b, 2);
        uint8_t *c1 = b + 2;
        put_u16le(c1 + 0, 100); put_u16le(c1 + 2, 0);
        snprintf((char *)(c1 + 4), 16, "DrakGate");
        snprintf((char *)(c1 + 36), 9, "gnolls");
        put_u16le(c1 + 72 + 0, 100); put_u16le(c1 + 72 + 2, 7);
        snprintf((char *)(c1 + 72 + 4), 16, "Outpost");
        snprintf((char *)(c1 + 72 + 36), 9, "dwarfinf");
        uint8_t *p2 = c1 + 2 * 72;
        put_u16le(p2, 2);
        memcpy(p2 + 2, c1, 2 * 72);
        snprintf(p, sizeof(p), "%s/CITY.INI", dir);
        write_file_bytes(p, b, sizeof(b));
    }
    /* Override HERO.INI: Draxus -> slot 0, Mordaine -> slot 7. */
    {
        uint8_t b[2 + 2 * 202];
        memset(b, 0, sizeof(b));
        put_u16le(b, 2);
        uint8_t *h0 = b + 2;
        put_u16le(h0 + 0, 100); put_u16le(h0 + 2, 5); put_u16le(h0 + 4, 5);
        put_u16le(h0 + 6, 0);
        snprintf((char *)(h0 + 8), 20, "Draxus");
        put_u16le(h0 + 28, 1);
        uint8_t *h1 = h0 + 202;
        put_u16le(h1 + 0, 100); put_u16le(h1 + 2, 20); put_u16le(h1 + 4, 20);
        put_u16le(h1 + 6, 7);
        snprintf((char *)(h1 + 8), 20, "Mordaine");
        put_u16le(h1 + 28, 1);
        snprintf(p, sizeof(p), "%s/HERO.INI", dir);
        write_file_bytes(p, b, sizeof(b));
    }
    /* Override ARMY.INI: slot 0 stack @ (6,6) + neutral side 8 @ (10,10). */
    {
        uint8_t b[2 + 2 * 20];
        memset(b, 0, sizeof(b));
        put_u16le(b, 2);
        uint8_t *a0 = b + 2;
        put_u16le(a0 + 0, 100); put_u16le(a0 + 2, 6); put_u16le(a0 + 4, 6);
        put_u16le(a0 + 6, 4); put_u16le(a0 + 8, 0);
        snprintf((char *)(a0 + 10), 10, "gnolls");
        uint8_t *a1 = a0 + 20;
        put_u16le(a1 + 0, 100); put_u16le(a1 + 2, 10); put_u16le(a1 + 4, 10);
        put_u16le(a1 + 6, 3); put_u16le(a1 + 8, 8);
        snprintf((char *)(a1 + 10), 10, "goblins");
        snprintf(p, sizeof(p), "%s/ARMY.INI", dir);
        write_file_bytes(p, b, sizeof(b));
    }
    /* Override DIPLOM.INI: raw slot 0 & slot 7 at WAR. */
    {
        uint8_t b[2 + 10];
        memset(b, 0, sizeof(b));
        put_u16le(b, 1);
        put_u16le(b + 2 + 0, 100);
        put_u16le(b + 2 + 2, 0);
        put_u16le(b + 2 + 4, 7);
        put_u16le(b + 2 + 6, 0);
        put_u16le(b + 2 + 8, 3);
        snprintf(p, sizeof(p), "%s/DIPLOM.INI", dir);
        write_file_bytes(p, b, sizeof(b));
    }

    realmrun_scenario *scn = NULL;
    CHECK(realmrun_scenario_open(&scn, dir) == REALMRUN_OK);
    const realmrun_sides *sides = realmrun_scenario_sides(scn);
    realmrun_newgame_setup setup;
    CHECK(realmrun_newgame_setup_init(&setup, sides,
                                      REALMRUN_SETUP_SRC_PROVISIONAL) == REALMRUN_OK);
    CHECK(realmrun_newgame_setup_set_slot(&setup, 0, REALMRUN_SLOT_AI_WARLORD) == REALMRUN_OK);
    CHECK(realmrun_newgame_setup_set_slot(&setup, 7, REALMRUN_SLOT_HUMAN) == REALMRUN_OK);
    realmrun_scenario_close(scn);

    realmrun_seats seats;
    realmrun_seats_init(&seats, REALMRUN_SIDES_COUNT);
    realmrun_frontend_session fs;
    memset(&fs, 0, sizeof(fs));
    realmrun_frontend_opts opts;
    memset(&opts, 0, sizeof(opts));
    opts.scenario_dir = dir;
    opts.seed = 42;
    opts.setup = &setup;
    opts.seats = &seats;

    CHECK(realmrun_frontend_session_open(&fs, &opts) == REALMRUN_OK);
    const realmrun_game *g = &fs.session.game;
    CHECK(g->cities.cities[0].side == 1); /* DrakGate -> gs 1 (slot 0) */
    CHECK(g->cities.cities[1].side == 2); /* Outpost  -> gs 2 (slot 7) */
    CHECK(g->cities.cities[2].side == REALMRUN_SIDE_NEUTRAL);
    CHECK(seats.sides[1].colour == 0 && strcmp(seats.sides[1].name, "Explorers") == 0);
    CHECK(seats.sides[2].colour == 7 && strcmp(seats.sides[2].name, "Mordaine") == 0);

    int found_draxus = 0, found_mordaine = 0;
    for (int hid = 0; hid < REALMRUN_FRONTEND_HERO_POOL; hid++) {
        if (fs.hero_sides[hid] == 1 && strcmp(fs.hero_pool[hid].name, "Draxus") == 0)
            found_draxus = 1;
        if (fs.hero_sides[hid] == 2 && strcmp(fs.hero_pool[hid].name, "Mordaine") == 0)
            found_mordaine = 1;
    }
    CHECK(found_draxus == 1);
    CHECK(found_mordaine == 1);

    int found_neut = 0, slot0_armies = 0;
    for (int si = 0; si < REALMRUN_STACK_POOL; si++) {
        const realmrun_stack *st = realmrun_stack_at_const(&g->stacks, si);
        if (!st || !st->used) continue;
        if (st->side == REALMRUN_SIDE_NEUTRAL && st->x == 10 && st->y == 10 && st->count == 3)
            found_neut = 1;
        if (st->side == 1 && st->count > 0)
            slot0_armies += st->count;
    }
    CHECK(found_neut == 1);
    CHECK(slot0_armies >= 4);
    CHECK(realmrun_diplo_relation_of(&fs.session.diplomacy, 1, 2) == REALMRUN_DIPLO_WAR);

    realmrun_frontend_session_close(&fs);
    remove_fixture_dir(dir);
}

int main(void)
{
    test_parsers_validation();
    test_scenario_ini_open_and_apply();
    test_slot0_newgame_setup();
    printf("test_scn_ini: PASS\n");
    return 0;
}
