/* SPDX-License-Identifier: GPL-3.0-or-later */
/* P2-RANDOMMAP-PLAY: headless PLAY MAP gate — generate a scenario from the
 * random-map screen selections, open it, "start the game" (game_init with a
 * gamedata pool attached) and run side-turns. The generic city production
 * tags the generator emits ("Infantry", "Knights", ...) must resolve against
 * the gamedata ARM stems/names (substring + singular variants) instead of
 * falling through to the neutral placeholder. */

#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE 1
#endif

#include "test_util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "city.h"
#include "codepatch.h"
#include "game.h"
#include "gamedata.h"
#include "map_render.h"
#include "randmap.h"
#include "records.h"
#include "scenario.h"
#include "vfs.h"

/* Every file the generator writes (kept in sync with test_randmap.c). */
static const char *const k_scn_files[13] = {
    "MAP.DAT", "CITY.DAT", "RUIN.DAT", "SITE.DAT", "TERRAIN.DAT",
    "TERRCOL.DAT", "ITEM.DAT", "MISC.DAT", "SIDES.DAT", "SCENARIO.DAT",
    "STRAT_L.BMP", "STRAT_S.BMP", "RANDMAP.TXT"
};

static void rm_tree(const char *dir)
{
    char path[1024];
    for (size_t i = 0; i < sizeof(k_scn_files) / sizeof(k_scn_files[0]); i++) {
        snprintf(path, sizeof(path), "%s/%s", dir, k_scn_files[i]);
        unlink(path);
    }
    snprintf(path, sizeof(path), "%s/ARMY/LTINF.ARM", dir);
    unlink(path);
    snprintf(path, sizeof(path), "%s/ARMY/KNIGHT.ARM", dir);
    unlink(path);
    snprintf(path, sizeof(path), "%s/ARMY", dir);
    rmdir(path);
    rmdir(dir);
}

static void write_file_path(const char *path, const uint8_t *buf, size_t len)
{
    FILE *fp = fopen(path, "wb");
    CHECK(fp != NULL);
    if (!fp) exit(2);
    CHECK(fwrite(buf, 1, len, fp) == len);
    fclose(fp);
}

/* Synthetic .ARM fixture: 252 B record with display name @0x00, stem id
 * @0x90, stats @0x99 (strength/move/hits/build) and gold cost u16 @0xe2. */
static void write_arm(const char *data_dir, const char *fname,
                      const char *name, const char *id,
                      uint8_t strength, uint8_t move, uint8_t hits,
                      uint8_t build, uint16_t cost)
{
    uint8_t buf[REALMRUN_ARM_SIZE];
    memset(buf, 0, sizeof(buf));
    memcpy(buf, name, strlen(name));                 /* @0x00 display name */
    memcpy(buf + 0x90, id, strlen(id));              /* @0x90 stem id      */
    buf[0x99 + 1] = strength;
    buf[0x99 + 2] = move;
    buf[0x99 + 3] = hits;
    buf[0x99 + 4] = build;
    buf[0xe2] = (uint8_t)(cost & 0xffu);             /* @0xe2 gold, LE     */
    buf[0xe3] = (uint8_t)(cost >> 8);
    char path[1024];
    snprintf(path, sizeof(path), "%s/ARMY/%s", data_dir, fname);
    write_file_path(path, buf, sizeof(buf));
}

int main(void)
{
    char scn_dir[300], data_dir[300];
    {
        const char *tmp = getenv("TMPDIR");
        if (!tmp || !*tmp) tmp = "/tmp"; /* fixtures only, never builds (§6) */
        char t1[300], t2[300];
        snprintf(t1, sizeof(t1), "%s/realmrun-rmp-scn-XXXXXX", tmp);
        snprintf(t2, sizeof(t2), "%s/realmrun-rmp-data-XXXXXX", tmp);
        char *d1 = mkdtemp(t1), *d2 = mkdtemp(t2);
        CHECK(d1 != NULL && d2 != NULL);
        if (!d1 || !d2) exit(2);
        strcpy(scn_dir, d1);
        strcpy(data_dir, d2);
    }
    {
        char path[1024];
        snprintf(path, sizeof(path), "%s/ARMY", data_dir);
        CHECK(mkdir(path, 0755) == 0);
    }

    /* Two fixtures: "Light Infantry" (stem ltinf, 120g) and "Knight" (stem
     * knight, 240g). No generator tag matches either verbatim — "Infantry"
     * needs the substring pass, "Knights" the singular ('s'-drop) variant. */
    write_arm(data_dir, "LTINF.ARM", "Light Infantry", "ltinf", 3, 12, 2, 2, 120);
    write_arm(data_dir, "KNIGHT.ARM", "Knight", "knight", 5, 14, 3, 4, 240);

    /* --- PLAY MAP: screen selections -> generated scenario ------------- */
    realmrun_randmap_opts opts;
    memset(&opts, 0, sizeof(opts));
    opts.width = 50;
    opts.height = 50;
    opts.landform = REALMRUN_RANDMAP_CONTINENTS;
    opts.water_pct = 30;
    opts.cities = 12;
    opts.sides = 6; /* cities 0..5 start owned -> all six prod tags in play */
    opts.seed = 20261116u;
    CHECK(realmrun_randmap_generate(&opts, scn_dir) == REALMRUN_OK);

    /* --- Setup/Spielstart: open scenario + attach gamedata + init game -- */
    realmrun_scenario *scn = NULL;
    CHECK(realmrun_scenario_open(&scn, scn_dir) == REALMRUN_OK);

    /* Slot0 semantics regression: the engine's measured-data path derives
     * movement/water/sprite decisions from the packed terrain slot. Both
     * deep and shore water stems must occur in the loaded TERRAIN.DAT. */
    {
        const realmrun_map *m = realmrun_scenario_map(scn);
        CHECK(m != NULL);
        if (m) {
            static const char k_dwater[9] = "dwater0";
            static const char k_water[9] = "water0";
            size_t trn_len = 0;
            const uint8_t *trn =
                realmrun_scenario_blob(scn, REALMRUN_SCN_TERRAIN, &trn_len);
            int deep_water_tiles = 0, shore_water_tiles = 0;
            for (unsigned y = 0; y < m->height; y++) {
                for (unsigned x = 0; x < m->width; x++) {
                    if (!realmrun_map_in_map(m, x, y)) continue;
                    const uint8_t *cell = realmrun_map_cell(m, x, y);
                    CHECK(cell != NULL);
                    if (!cell) continue;
                    uint16_t raw = (uint16_t)(cell[0] | ((uint16_t)cell[1] << 8));
                    unsigned slot = (unsigned)(raw & 0x1Fu);
                    unsigned sub = (unsigned)(raw >> 5);
                    CHECK(slot <= 7u && sub < 32u &&
                          (slot != 0u || sub < 9u) &&
                          (slot != 6u || sub == 9u || sub == 12u));
                    size_t soff = 6u + (size_t)slot * 9u;
                    if (trn && soff + 9u <= trn_len) {
                        if (memcmp(trn + soff, k_dwater, 9) == 0)
                            deep_water_tiles++;
                        else if (memcmp(trn + soff, k_water, 9) == 0)
                            shore_water_tiles++;
                    }
                }
            }
            CHECK(deep_water_tiles > 0 && shore_water_tiles > 0);
        }
    }

    realmrun_vfs *vfs = NULL;
    CHECK(realmrun_vfs_open(&vfs, data_dir, NULL, NULL) == REALMRUN_OK);
    realmrun_gamedata gd;
    memset(&gd, 0, sizeof(gd));
    CHECK(realmrun_gamedata_load(&gd, vfs, NULL) == REALMRUN_OK);
    CHECK(gd.arm_count == 2);

    realmrun_codepatch patch;
    realmrun_codepatch_defaults(&patch);
    realmrun_game_config cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.seed = 1;
    cfg.start_treasury = 100;
    cfg.codepatch = &patch;
    realmrun_gamedata_cfg(&gd, &cfg, &patch);

    realmrun_game *g = calloc(1, sizeof(*g));
    CHECK(g != NULL);
    if (!g) exit(2);
    CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);

    /* --- generic prod tags resolve against the ARM stems/names ---------- */
    int seen_infantry = 0, seen_knights = 0, owned = 0;
    for (int i = 0; i < g->cities.count; i++) {
        const realmrun_city *c = &g->cities.cities[i];
        if (c->side < 1) continue;
        CHECK(c->prod_count >= 1);
        realmrun_unit_spec sp;
        realmrun_game_unit_spec(g, c->prod[0], 0, &sp);
        /* real-ARM resolution: a fixture cost, never the neutral 10g */
        CHECK(sp.gold_cost == 120u || sp.gold_cost == 240u);
        if (strcmp(c->prod[0], "Infantry") == 0) {
            CHECK(sp.gold_cost == 120u); /* substring: "Light Infantry" */
            CHECK(sp.build_turns >= 2u);
            seen_infantry = 1;
        } else if (strcmp(c->prod[0], "Knights") == 0) {
            CHECK(sp.gold_cost == 240u); /* singular: "Knights" -> "Knight" */
            CHECK(sp.build_turns >= 4u);
            seen_knights = 1;
        }
        owned++;
    }
    CHECK(seen_infantry && seen_knights);
    CHECK(owned == opts.sides);

    /* --- the game actually runs on the generated map -------------------- */
    for (int step = 0; step < 12 && g->current >= 0; step++) {
        realmrun_game_begin_turn(g);
        realmrun_game_end_turn(g);
    }
    CHECK(g->turn >= 1);

    realmrun_game_free(g);
    free(g);
    realmrun_scenario_close(scn);
    realmrun_vfs_close(vfs);
    rm_tree(scn_dir);
    rm_tree(data_dir);
    if (g_test_failures == 0) printf("randmap play: OK\n");
    TEST_EXIT();
}
