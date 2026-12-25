/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Clean-room Scenario / Map Editor unit & integration tests (Phase 5). */
#define _POSIX_C_SOURCE 200809L
#if defined(__APPLE__) && defined(_POSIX_C_SOURCE) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE 1
#endif

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../src/core/editor.h"
#include "../src/core/frontend_session.h"
#include "../src/core/map_render.h"
#include "../src/core/movement.h"
#include "../src/core/scenario.h"
#include "../src/core/scn_ini.h"
#include "../src/core/seats.h"
#include "test_util.h"

static void cleanup_dir(const char *dir)
{
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *de;
    char p[1024];
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.' && (de->d_name[1] == '\0' || (de->d_name[1] == '.' && de->d_name[2] == '\0')))
            continue;
        snprintf(p, sizeof(p), "%s/%s", dir, de->d_name);
        unlink(p);
    }
    closedir(d);
    rmdir(dir);
}

int main(void)
{
    const char *base_dir = getenv("TMPDIR") ? getenv("TMPDIR") : "/srv/storage/tmp";
    char tmpl[512];
    snprintf(tmpl, sizeof(tmpl), "%s/realmrun-ed-XXXXXX", base_dir);
    char *dir = mkdtemp(tmpl);
    CHECK(dir != NULL);
    if (!dir) TEST_EXIT();

    realmrun_editor ed;
    CHECK(realmrun_editor_new(&ed, 32, 32, "Editor Valley") == REALMRUN_OK);
    ed.side_count = 3;

    /* Missing side 3 city must fail validation before side 3 gets a capital */
    char vmsg[128];
    CHECK(realmrun_editor_validate(&ed, vmsg, sizeof(vmsg)) == REALMRUN_E_INVALID);
    CHECK(vmsg[0] != '\0');

    /* Paint lake + forest + road, place side 3 capital, ruin, and site */
    CHECK(realmrun_editor_paint_terrain(&ed, 16, 16, 1, REALMRUN_ED_WATER) == REALMRUN_OK);
    /* Leave land only at the northwest diagonal of this lake's center. */
    CHECK(realmrun_editor_paint_terrain(&ed, 16, 11, 1, REALMRUN_ED_WATER) == REALMRUN_OK);
    CHECK(realmrun_editor_paint_terrain(&ed, 15, 10, 0, REALMRUN_ED_PLAINS) == REALMRUN_OK);
    CHECK(realmrun_editor_paint_terrain(&ed, 10, 10, 1, REALMRUN_ED_FOREST) == REALMRUN_OK);
    CHECK(realmrun_editor_toggle_road(&ed, 6, 4, 1) == REALMRUN_OK);
    CHECK(realmrun_editor_toggle_road(&ed, 7, 4, 1) == REALMRUN_OK);
    CHECK(realmrun_editor_toggle_road(&ed, 10, 10, 1) == REALMRUN_OK);
    CHECK(realmrun_editor_paint_terrain(&ed, 24, 14, 0, REALMRUN_ED_WATER) == REALMRUN_OK);
    CHECK(ed.terrain[14 * ed.width + 24] == REALMRUN_ED_SHORE);
    CHECK(realmrun_editor_toggle_road(&ed, 23, 14, 1) == REALMRUN_OK);
    CHECK(realmrun_editor_toggle_road(&ed, 25, 14, 1) == REALMRUN_OK);
    /* Seed a bridge as it would appear in a loaded editor scenario. */
    ed.roads[14 * ed.width + 24] = 1u;
    CHECK(realmrun_editor_place_city(&ed, 20, 8, 3, 2, "Eastwatch") == REALMRUN_OK);
    CHECK(realmrun_editor_place_city(&ed, 12, 22, 0, 1, "Crossroads") == REALMRUN_OK);
    CHECK(realmrun_editor_place_ruin(&ed, 8, 20, 3, "Crypt of Ash") == REALMRUN_OK);
    CHECK(realmrun_editor_place_site(&ed, 22, 22, 7, "Moon Shrine") == REALMRUN_OK);

    CHECK(realmrun_editor_validate(&ed, vmsg, sizeof(vmsg)) == REALMRUN_OK);
    CHECK(realmrun_editor_save(&ed, dir) == REALMRUN_OK);
    CHECK(ed.terrain[11 * ed.width + 16] == REALMRUN_ED_SHORE);

    const char tags[REALMRUN_CITY_PROD_SLOTS][9] = {
        "Spearmen", "Archers", "Cavalry", "Warships"
    };
    /* Capital count, three capital records, then a zero city count. */
    uint8_t city_ini[4u + 3u * REALMRUN_INI_CITY_REC] = {3u};
    for (size_t i = 0; i < 3u; i++) {
        uint8_t *rec = city_ini + 2u + i * REALMRUN_INI_CITY_REC;
        rec[0] = 100u;
        rec[2] = ed.cities[i].owner;
        memcpy(rec + 4u, ed.cities[i].name, strlen(ed.cities[i].name));
    }
    memcpy(city_ini + 2u + 36u, tags, sizeof(tags));
    char ini_path[640];
    snprintf(ini_path, sizeof(ini_path), "%s/cItY.InI", dir);
    FILE *ini = fopen(ini_path, "w");
    CHECK(ini != NULL);
    if (ini) {
        CHECK(fwrite(city_ini, 1, sizeof(city_ini), ini) == sizeof(city_ini));
        CHECK(fclose(ini) == 0);
    }
    realmrun_editor ed2;
    CHECK(realmrun_editor_load(&ed2, dir) == REALMRUN_OK);
    CHECK(realmrun_editor_save(&ed2, dir) == REALMRUN_OK);
    CHECK(access(ini_path, F_OK) != 0);
    realmrun_editor_free(&ed2);

    CHECK(realmrun_editor_load(&ed2, dir) == REALMRUN_OK);
    CHECK(realmrun_editor_save(&ed2, dir) == REALMRUN_OK);
    realmrun_editor_free(&ed2);

    /* Open via scenario parser + assert all 12 files and both minimaps */
    realmrun_scenario *scn = NULL;
    CHECK(realmrun_scenario_open(&scn, dir) == REALMRUN_OK);
    if (scn) {
        const realmrun_map *m = realmrun_scenario_map(scn);
        CHECK(m && m->width == 32 && m->height == 32);
        const realmrun_placement_table *ct = realmrun_scenario_cities(scn);
        const realmrun_placement_table *rt = realmrun_scenario_ruins(scn);
        const realmrun_placement_table *st = realmrun_scenario_sites(scn);
        CHECK(ct && ct->count == 4);
        realmrun_placement rp;
        realmrun_err city_err = realmrun_placement_get(ct, 0, &rp);
        CHECK(city_err == REALMRUN_OK);
        if (city_err == REALMRUN_OK) {
            realmrun_city city = {0};
            CHECK(realmrun_city_from_record(rp.raw, rp.name, rp.x, rp.y, &city) == REALMRUN_OK);
            CHECK(city.prod_count == REALMRUN_CITY_PROD_SLOTS);
            for (int k = 0; k < REALMRUN_CITY_PROD_SLOTS; k++)
                CHECK(strcmp(city.prod[k], tags[k]) == 0);
        }
        CHECK(rt && rt->count == 1);
        CHECK(st && st->count == 1);
        if (rt && rt->count == 1) CHECK(rt->records[144] == 3u);
        if (st && st->count == 1) CHECK(st->records[144] == 7u);
        size_t tlen = 0;
        const char terrain_stems[5][9] = {
            "mntn0", "marsh0", "dsrtpln0", "dwater0", "water0"
        };
        const size_t stem_off = 6u + REALMRUN_ED_MOUNT * 9u;
        const uint8_t *terrain = realmrun_scenario_blob(scn, REALMRUN_SCN_TERRAIN, &tlen);
        CHECK(terrain && tlen >= stem_off + sizeof(terrain_stems) &&
              memcmp(terrain + stem_off, terrain_stems, sizeof(terrain_stems)) == 0);
        realmrun_move_cost_table mt;
        CHECK(realmrun_move_cost_table_from_terrain(&mt, terrain, tlen));
        const uint8_t *blob = realmrun_scenario_blob(scn, REALMRUN_SCN_TERRCOL, &tlen);
        realmrun_terrcol tc;
        CHECK(realmrun_terrcol_parse(blob, tlen, &tc) == REALMRUN_OK);
        CHECK(realmrun_terrcol_ramp(&tc, 0, 6) == 22);
        const uint8_t *road = realmrun_map_cell(m, 6, 4);
        const uint8_t *bridge = realmrun_map_cell(m, 24, 14);
        const uint8_t *wood = realmrun_map_cell(m, 10, 9);
        const uint8_t *wood_road = realmrun_map_cell(m, 10, 10);
        const uint8_t *water = realmrun_map_cell(m, 16, 16);
        const uint8_t *shore = realmrun_map_cell(m, 15, 15);
        const uint8_t *inner_shore = realmrun_map_cell(m, 16, 11);
        const uint8_t *plains = realmrun_map_cell(m, 1, 0);
        const uint8_t *packed_land = realmrun_map_cell(m, 5, 0);
        CHECK(water && (water[0] | (water[1] << 8)) == (REALMRUN_ED_WATER | (9u << 5)));
        CHECK(shore && (shore[0] | (shore[1] << 8)) == REALMRUN_ED_SHORE);
        CHECK(inner_shore && (inner_shore[0] | (inner_shore[1] << 8)) ==
              (REALMRUN_ED_SHORE | (31u << 5)));
        CHECK(plains && (plains[0] | (plains[1] << 8)) == (REALMRUN_ED_PLAINS | (7 << 5)));
        CHECK(wood_road && (wood_road[0] | (wood_road[1] << 8)) == (REALMRUN_ED_FOREST | (9 << 5)));
        CHECK(packed_land && packed_land[0] == REALMRUN_ED_PLAINS && packed_land[1] == 1u);
        CHECK(water && (water[0] & 0x1Fu) == 6u && water[1] == 1u);
        CHECK(realmrun_move_tile_cost_slot0(&mt, REALMRUN_MOVE_LAND, m, 5, 0)
              != REALMRUN_COST_IMPASSABLE);
        CHECK(realmrun_move_tile_cost_slot0(&mt, REALMRUN_MOVE_NAVAL, m, 5, 0)
              == REALMRUN_COST_IMPASSABLE);
        CHECK(realmrun_move_tile_cost_slot0(&mt, REALMRUN_MOVE_LAND, m, 16, 16)
              == REALMRUN_COST_IMPASSABLE);
        CHECK(realmrun_move_tile_cost_slot0(&mt, REALMRUN_MOVE_NAVAL, m, 16, 16)
              != REALMRUN_COST_IMPASSABLE);
        CHECK(wood && (wood[0] | (wood[1] << 8)) == (REALMRUN_ED_FOREST | (4 << 5)));
        CHECK(road && road[REALMRUN_CELL_STRUCTURE] == 1u);
        CHECK(bridge && bridge[REALMRUN_CELL_STRUCTURE] == 1u &&
              (bridge[8] | (bridge[9] << 8)) == (0x0010u | (28u << 5)));
        CHECK(realmrun_move_tile_cost_slot0(&mt, REALMRUN_MOVE_LAND, m, 24, 14) ==
              mt.road_cost[REALMRUN_MOVE_LAND]);
        if (road) {
            unsigned rw8 = (unsigned)(road[8] | (road[9] << 8));
            CHECK((rw8 & 0x10u) != 0u);
            unsigned rsub = (rw8 >> 5) & 0x1Fu;
            CHECK(rsub != 14u && rsub != 15u && rsub != 22u &&
                  rsub != 23u && rsub != 28u && rsub != 29u);
        }
        CHECK(wood && wood[REALMRUN_CELL_STRUCTURE] == 0x40u && wood[6] == (4u << 3));
        CHECK(wood_road && wood_road[REALMRUN_CELL_STRUCTURE] == 0x41u &&
              ((wood_road[8] | (wood_road[9] << 8)) & 0x10u) != 0u);
        realmrun_bmp b_l, b_s;
        CHECK(realmrun_scenario_minimap(scn, 1, &b_l) == REALMRUN_OK);
        CHECK(realmrun_scenario_minimap(scn, 0, &b_s) == REALMRUN_OK);
        realmrun_bmp_free(&b_l);
        realmrun_bmp_free(&b_s);
        realmrun_scenario_close(scn);
    }

    /* Open playable session & step 2 turns */
    realmrun_frontend_session fs;
    realmrun_seats seats;
    realmrun_seats_init(&seats, REALMRUN_SIDES_COUNT);
    realmrun_frontend_opts fopts;
    memset(&fopts, 0, sizeof(fopts));
    fopts.scenario_dir = dir;
    fopts.seats = &seats;
    fopts.seed = 42;
    fopts.start_treasury = 120;
    CHECK(realmrun_frontend_session_open(&fs, &fopts) == REALMRUN_OK);
    if (fs.opened) {
        CHECK(fs.session.game.sides[1].active &&
              fs.session.game.sides[2].active &&
              fs.session.game.sides[3].active &&
              !fs.session.game.sides[4].active);
        CHECK(fs.session.game.cities.count == 4);
        CHECK(realmrun_frontend_session_end_turn(&fs) >= -1);
        CHECK(realmrun_frontend_session_end_turn(&fs) >= -1);
        realmrun_frontend_session_close(&fs);
    }

    /* Reload back into editor & check round-trip */
    CHECK(realmrun_editor_load(&ed2, dir) == REALMRUN_OK);
    CHECK(ed2.width == 32 && ed2.height == 32);
    CHECK(strcmp(ed2.title, "Editor Valley") == 0);
    CHECK(ed2.side_count == 3);
    CHECK(ed2.city_count == 4 && ed2.ruin_count == 1 && ed2.site_count == 1);
    CHECK(ed2.ruin_count == 1 && ed2.ruins[0].type == 3u);
    CHECK(ed2.site_count == 1 && ed2.sites[0].type == 7u);
    for (int i = 0; i < ed2.city_count; i++) CHECK(ed2.cities[i].defence >= 100u);
    CHECK(ed2.roads[4 * 32 + 6] == 1 && ed2.roads[4 * 32 + 7] == 1);
    /* (16,16) has no land among its eight neighbors. */
    CHECK(ed2.terrain[16 * 32 + 16] == REALMRUN_ED_WATER);
    /* (15,15) painted water adjacent to land was auto-polished to SHORE */
    CHECK(ed2.terrain[15 * 32 + 15] == REALMRUN_ED_SHORE);

    realmrun_editor_free(&ed2);

    /* Turn the fixture's slot 6 into legacy water0 with no deep-water stem. */
    char terrain_path[640];
    snprintf(terrain_path, sizeof(terrain_path), "%s/TERRAIN.DAT", dir);
    FILE *terrain_file = fopen(terrain_path, "r+b");
    CHECK(terrain_file != NULL);
    if (terrain_file) {
        const char legacy_water[9] = "water0";
        int seek_ok = fseek(terrain_file, 6L + 6L * 9L, SEEK_SET) == 0;
        CHECK(seek_ok);
        int wrote_ok = seek_ok &&
            fwrite(legacy_water, 1, sizeof(legacy_water), terrain_file) == sizeof(legacy_water);
        CHECK(wrote_ok);
        CHECK(fclose(terrain_file) == 0);
        if (wrote_ok) {
            realmrun_err load_err = realmrun_editor_load(&ed2, dir);
            CHECK(load_err == REALMRUN_OK);
            if (load_err == REALMRUN_OK) {
                CHECK(ed2.terrain[16 * ed2.width + 16] == REALMRUN_ED_WATER);
                realmrun_editor_free(&ed2);
            }
        }
    }

    /* 128x160 official large map cap + slot-0 White Empire + orphan city owner check */
    {
        char big_tmpl[512];
        snprintf(big_tmpl, sizeof(big_tmpl), "%s/realmrun-edbig-XXXXXX", base_dir);
        char *bdir = mkdtemp(big_tmpl);
        CHECK(bdir != NULL);
        if (bdir) {
            realmrun_editor ed_big;
            CHECK(realmrun_editor_new(&ed_big, 128, 160, "Grand Map") == REALMRUN_OK);
            for (unsigned i = 0; i < 78; i++)
                CHECK(realmrun_editor_place_city(&ed_big, 2 + (i % 26) * 3, 20 + (i / 26) * 3,
                                                0, 3, NULL) == REALMRUN_OK);
            for (unsigned i = 0; i < 50; i++) {
                CHECK(realmrun_editor_place_ruin(&ed_big, 2 + i, 35, 0, NULL) == REALMRUN_OK);
                CHECK(realmrun_editor_place_site(&ed_big, 2 + i, 40, 0, NULL) == REALMRUN_OK);
            }
            CHECK(realmrun_editor_save(&ed_big, bdir) == REALMRUN_OK);
            realmrun_editor_free(&ed_big);

            realmrun_editor ed_big2;
            CHECK(realmrun_editor_load(&ed_big2, bdir) == REALMRUN_OK);
            CHECK(ed_big2.width == 128 && ed_big2.height == 160);
            CHECK(ed_big2.city_count == 80 && ed_big2.ruin_count == 50 && ed_big2.site_count == 50);
            CHECK(ed_big2.cities[79].defence == 200u);
            realmrun_editor_free(&ed_big2);
            cleanup_dir(bdir);
        }

        /* Orphaned city owner (> side_count) must fail validation */
        ed.side_count = 2;
        ed.cities[0].owner = 5;
        CHECK(realmrun_editor_validate(&ed, vmsg, sizeof(vmsg)) == REALMRUN_E_INVALID);
        CHECK(vmsg[0] != '\0');
        ed.cities[0].owner = 1;
        ed.side_count = 3;

        /* Slot-0 White Empire fixture round-trip */
        char s0_tmpl[512];
        snprintf(s0_tmpl, sizeof(s0_tmpl), "%s/realmrun-eds0-XXXXXX", base_dir);
        char *s0dir = mkdtemp(s0_tmpl);
        CHECK(s0dir != NULL);
        if (s0dir) {
            realmrun_editor ed_fix;
            CHECK(realmrun_editor_new(&ed_fix, 32, 32, "Slot0 Map") == REALMRUN_OK);
            CHECK(realmrun_editor_save(&ed_fix, s0dir) == REALMRUN_OK);
            realmrun_editor_free(&ed_fix);
            /* Rewrite SIDES.DAT with slot 0 active ("WhiteEmp") + slot 1 active ("YellowEmp"),
             * and CITY.DAT city 0 owner = 0 (slot 0), city 1 owner = 8 (Neutral). */
            uint8_t sdat[REALMRUN_SIDES_SIZE];
            memset(sdat, 0, sizeof(sdat));
            sdat[0] = 1u;
            snprintf((char *)(sdat + 1), 32, "WhiteEmp");
            sdat[REALMRUN_SIDES_RECORD] = 1u;
            snprintf((char *)(sdat + REALMRUN_SIDES_RECORD + 1), 32, "YellowEmp");
            sdat[REALMRUN_SIDES_NEUTRAL_OFF] = 1u;
            snprintf((char *)(sdat + REALMRUN_SIDES_NEUTRAL_OFF + 1), 32, "Neutrals");
            char pbuf[640];
            snprintf(pbuf, sizeof(pbuf), "%s/SIDES.DAT", s0dir);
            FILE *sf = fopen(pbuf, "wb");
            CHECK(sf && fwrite(sdat, 1, sizeof(sdat), sf) == sizeof(sdat));
            if (sf) fclose(sf);

            snprintf(pbuf, sizeof(pbuf), "%s/CITY.DAT", s0dir);
            FILE *cf = fopen(pbuf, "r+b");
            CHECK(cf != NULL);
            if (cf) {
                uint8_t z = 0u, n = 8u;
                fseek(cf, 2 + 169, SEEK_SET); fwrite(&z, 1, 1, cf);
                fseek(cf, 2 + 208 + 169, SEEK_SET); fwrite(&n, 1, 1, cf);
                fclose(cf);
            }
            realmrun_editor ed_s0;
            CHECK(realmrun_editor_load(&ed_s0, s0dir) == REALMRUN_OK);
            CHECK(ed_s0.side_count == 2);
            CHECK(strcmp(ed_s0.side_names[1], "WhiteEmp") == 0);
            CHECK(strcmp(ed_s0.side_names[2], "YellowEmp") == 0);
            CHECK(ed_s0.cities[0].owner == 1);
            CHECK(ed_s0.cities[1].owner == 0);
            realmrun_editor_free(&ed_s0);
            cleanup_dir(s0dir);
        }
    }

    realmrun_editor_free(&ed);
    cleanup_dir(dir);
    TEST_EXIT();
}
