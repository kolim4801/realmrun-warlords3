/* SPDX-License-Identifier: GPL-3.0-or-later */
/* P1-RANDOM-MAP: seed-deterministic synthetic scenario generation tests.
 *
 * The generator writes every S-M4-01/02 file from scratch (no template copy);
 * these tests pin (a) container validity via realmrun_scenario_open, (b)
 * byte-identical determinism per seed, (c) divergence across seeds, (d) that
 * the screen selections actually reach the data: map size, terrain mix via
 * water level, city count, active sides, and a usable movement layer. */

#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE 1
#endif

#include "test_util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "city.h"
#include "map_render.h"
#include "movement.h"
#include "randmap.h"
#include "scenario.h"

static const char *const k_files[13] = {
    "MAP.DAT", "CITY.DAT", "RUIN.DAT", "SITE.DAT", "TERRAIN.DAT",
    "TERRCOL.DAT", "ITEM.DAT", "MISC.DAT", "SIDES.DAT", "SCENARIO.DAT",
    "STRAT_L.BMP", "STRAT_S.BMP", "RANDMAP.TXT"
};

static char g_dir1[320], g_dir2[320], g_dir3[320];

static char *slurp(const char *dir, const char *name, size_t *out_len)
{
    char path[512];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    fseek(fp, 0, SEEK_END);
    long n = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    char *buf = malloc(n > 0 ? (size_t)n : 1);
    if (!buf || (n > 0 && fread(buf, 1, (size_t)n, fp) != (size_t)n)) {
        free(buf);
        fclose(fp);
        return NULL;
    }
    fclose(fp);
    *out_len = (size_t)n;
    return buf;
}

static void default_opts(realmrun_randmap_opts *o)
{
    memset(o, 0, sizeof(*o));
    o->width = 50;
    o->height = 50;
    o->landform = REALMRUN_RANDMAP_CONTINENTS;
    o->water_pct = 30;
    o->cities = 15;
    o->sides = 3;
    o->seed = 4242u;
}

/* 1. Every required file exists, sizes are the measured constants, and the
 *    whole directory parses through the real scenario reader. */
static void test_scenario_opens(void)
{
    realmrun_scenario *scn = NULL;
    CHECK(realmrun_scenario_open(&scn, g_dir1) == REALMRUN_OK);
    if (!scn) { CHECK(!"scenario_open failed"); return; }
    static const realmrun_scn_file required[] = {
        REALMRUN_SCN_MAP, REALMRUN_SCN_CITY, REALMRUN_SCN_RUIN,
        REALMRUN_SCN_SITE, REALMRUN_SCN_TERRAIN, REALMRUN_SCN_TERRCOL,
        REALMRUN_SCN_ITEM, REALMRUN_SCN_MISC, REALMRUN_SCN_SIDES,
        REALMRUN_SCN_SCENARIO, REALMRUN_SCN_STRAT_L, REALMRUN_SCN_STRAT_S
    };
    for (size_t i = 0; i < sizeof(required) / sizeof(required[0]); i++)
        CHECK(realmrun_scenario_status(scn, required[i]) == REALMRUN_OK);

    const realmrun_map *m = realmrun_scenario_map(scn);
    CHECK(m && m->width == 50 && m->height == 50 && m->row_stride == 64);
    size_t tlen = 0;
    const uint8_t *blob = realmrun_scenario_blob(scn, REALMRUN_SCN_TERRCOL, &tlen);
    realmrun_terrcol tc;
    CHECK(realmrun_terrcol_parse(blob, tlen, &tc) == REALMRUN_OK);
    CHECK(realmrun_terrcol_ramp(&tc, 0, 6) == 22);

    realmrun_bmp mm;
    memset(&mm, 0, sizeof(mm));
    if (realmrun_scenario_minimap(scn, 1, &mm) == REALMRUN_OK) {
        CHECK(mm.width == REALMRUN_STRAT_L_W && mm.height == REALMRUN_STRAT_L_H);
        realmrun_bmp_free(&mm);
    } else {
        CHECK(!"STRAT_L.BMP did not decode");
    }
    memset(&mm, 0, sizeof(mm));
    if (realmrun_scenario_minimap(scn, 0, &mm) == REALMRUN_OK) {
        CHECK(mm.width == REALMRUN_STRAT_S_W && mm.height == REALMRUN_STRAT_S_H);
        realmrun_bmp_free(&mm);
    } else {
        CHECK(!"STRAT_S.BMP did not decode");
    }
    realmrun_scenario_close(scn);
}

/* 2. Same options + seed => byte-identical files (the determinism contract). */
static void test_determinism(void)
{
    for (size_t i = 0; i < sizeof(k_files) / sizeof(k_files[0]); i++) {
        size_t n1 = 0, n2 = 0;
        char *a = slurp(g_dir1, k_files[i], &n1);
        char *b = slurp(g_dir2, k_files[i], &n2);
        if (!a || !b) { CHECK(!"slurp failed"); free(a); free(b); return; }
        CHECK(n1 == n2);
        if (n1 == n2) CHECK(memcmp(a, b, n1) == 0); /* same size only: no OOB */
        free(a);
        free(b);
    }
}

/* 3. A different seed must change the map (and only the map-derived files). */
static void test_seed_divergence(void)
{
    size_t n1 = 0, n3 = 0;
    char *a = slurp(g_dir1, "MAP.DAT", &n1);
    char *b = slurp(g_dir3, "MAP.DAT", &n3);
    if (!a || !b) { CHECK(!"slurp failed"); free(a); free(b); return; }
    CHECK(n1 == n3);
    if (n1 == n3) CHECK(memcmp(a, b, n1) != 0); /* same size only: no OOB */
    free(a);
    free(b);
}

/* 4. Selections reach the data: dims, city count, sides, land fraction. */
static void test_selections_honoured(void)
{
    realmrun_scenario *scn = NULL;
    CHECK(realmrun_scenario_open(&scn, g_dir1) == REALMRUN_OK);
    if (!scn) { CHECK(!"scenario_open failed"); return; }

    const realmrun_placement_table *cities = scn ? realmrun_scenario_cities(scn) : NULL;
    const realmrun_placement_table *ruins = scn ? realmrun_scenario_ruins(scn) : NULL;
    const realmrun_placement_table *sites = realmrun_scenario_sites(scn);
    const realmrun_sides *sides = scn ? realmrun_scenario_sides(scn) : NULL;
    const realmrun_map *map = scn ? realmrun_scenario_map(scn) : NULL;
    CHECK(cities && cities->count == 15);
    CHECK(ruins && ruins->count == 8); /* derived (15+1)/2 */
    CHECK(sites && sites->count > 0);
    if (sites && sites->count > 0) CHECK(sites->records[144] > 0u);
    CHECK(sides && realmrun_sides_active_count(sides) == 3);
    CHECK(realmrun_sides_active(sides, 1) && realmrun_sides_active(sides, 3));
    CHECK(!realmrun_sides_active(sides, 4));
    CHECK(realmrun_sides_active(sides, REALMRUN_SIDES_NEUTRAL_SLOT));

    CHECK(map != NULL);
    if (!map) {
        realmrun_scenario_close(scn);
        return;
    }

    /* All cities sit on distinct, in-map, LAND tiles; first `sides` raster
     * cities are the capitals (owner 1..sides), the rest neutral. */
    unsigned land_tiles = 0, road_tiles = 0, woods_tiles = 0;
    int saw_inner = 0;
    for (unsigned y = 0; y < map->height; y++)
        for (unsigned x = 0; x < map->width; x++) {
            const uint8_t *cell = realmrun_map_cell(map, x, y);
            CHECK(cell);
            if (!cell) continue;
            unsigned c = (unsigned)(cell[0] & 0x1Fu);
            unsigned w0 = (unsigned)(cell[0] | (cell[1] << 8));
            unsigned sub = (w0 >> 5) & 0x1Fu;
            CHECK(c <= 7u);
            if (c == 0u) {
                CHECK(sub < 9u);
            } else if (c == 6u) {
                CHECK(sub == 9u + (((x + y) & 1u) * 3u));
            } else {
                static const uint8_t bases[] = { 0, 1, 2, 8, 9, 10, 16, 17, 18 };
                static const uint8_t inner_bases[] = { 6, 7, 14, 15 };
                unsigned p = (x + y) & 1u;
                int inner = sub == 28u || sub == 29u;
                for (size_t i = 0; i < sizeof(inner_bases) / sizeof(inner_bases[0]); i++)
                    inner |= sub == inner_bases[i] + p * 16u;
                if (c == 7u) saw_inner |= inner;
                int valid = inner || sub == 24u + p;
                for (size_t i = 0; i < sizeof(bases) / sizeof(bases[0]); i++)
                    valid |= sub == bases[i] + p * 3u;
                CHECK(valid);
            }
            if (c < 6) land_tiles++;
            unsigned structure = cell[REALMRUN_CELL_STRUCTURE];
            if ((structure & 0x3Fu) == 1u) {
                unsigned w8 = (unsigned)(cell[8] | (cell[9] << 8));
                CHECK((w8 & 0x10u) != 0u);
                unsigned rsub = (w8 >> 5) & 0x1Fu;
                int is_bridge = rsub == 14u || rsub == 15u || rsub == 22u ||
                                rsub == 23u || rsub == 28u || rsub == 29u;
                CHECK((c < 6u) ? !is_bridge : is_bridge);
                road_tiles++;
            } else {
                CHECK(cell[8] == 0u && cell[9] == 0u);
            }
            if (structure & 0x40u) {
                CHECK(cell[6] == (uint8_t)((sub & 0x1Fu) << 3));
                woods_tiles++;
            }
        }
    CHECK(saw_inner);
    CHECK(road_tiles > 0 && woods_tiles > 0);
    /* Water level 30% honoured within a tolerance band (coast smoothing). */
    double land_frac = (double)land_tiles / (double)(map->width * map->height);
    CHECK(land_frac > 0.60 && land_frac < 0.80);

    for (uint16_t i = 0; i < cities->count; i++) {
        realmrun_placement p;
        CHECK(realmrun_placement_get(cities, i, &p) == REALMRUN_OK);
        CHECK(p.raw[REALMRUN_CITY_OFF_DEFENCE] == 100u ||
              p.raw[REALMRUN_CITY_OFF_DEFENCE] == 200u);
        CHECK(p.x < map->width && p.y < map->height);
        if (p.x >= map->width || p.y >= map->height) continue;
        const uint8_t *cell = realmrun_map_cell(map, p.x, p.y);
        CHECK(cell != NULL);
        if (!cell) continue;
        unsigned c = (unsigned)(cell[0] & 0x1Fu);
        CHECK(c < 6); /* on land */
        CHECK(cell[REALMRUN_CELL_STRUCTURE] == REALMRUN_STRUCT_CITY);
        CHECK(p.name[0]);
        for (uint16_t j = (uint16_t)(i + 1); j < cities->count; j++) {
            realmrun_placement q;
            realmrun_placement_get(cities, j, &q);
            CHECK(p.x != q.x || p.y != q.y); /* no stacking */
        }
    }

    /* 5. The synthetic TERRAIN.DAT drives a real movement layer: land walks,
     *    water is naval-only, the flying token opens flying. */
    size_t trn_len = 0;
    const uint8_t *trn = realmrun_scenario_blob(scn, REALMRUN_SCN_TERRAIN, &trn_len);
    CHECK(trn && trn_len == REALMRUN_TERRAIN_SIZE);
    static const char terrain_stems[5][9] = {
        "mntn0", "marsh0", "dsrtpln0", "dwater0", "water0"
    };
    const size_t stem_off = 6u + 3u * 9u;
    CHECK(trn && trn_len >= stem_off + sizeof(terrain_stems) &&
          memcmp(trn + stem_off, terrain_stems, sizeof(terrain_stems)) == 0);
    realmrun_move_cost_table mt;
    CHECK(realmrun_move_cost_table_from_terrain(&mt, trn, trn_len));
    int checked_land = 0, checked_water = 0;
    for (unsigned y = 0; y < map->height; y++)
        for (unsigned x = 0; x < map->width; x++) {
            const uint8_t *cell = realmrun_map_cell(map, x, y);
            CHECK(cell != NULL);
            if (!cell) continue;
            unsigned slot = cell[0] & 0x1Fu;
            unsigned sub = ((cell[0] | (cell[1] << 8)) >> 5) & 0x1Fu;
            if (!checked_land && slot < 6u && sub >= 8u && cell[1] != slot &&
                cell[REALMRUN_CELL_STRUCTURE] != REALMRUN_STRUCT_CITY) {
                CHECK(realmrun_move_tile_cost_slot0(&mt, REALMRUN_MOVE_LAND, map, x, y)
                      != REALMRUN_COST_IMPASSABLE);
                CHECK(realmrun_move_tile_cost_slot0(&mt, REALMRUN_MOVE_NAVAL, map, x, y)
                      == REALMRUN_COST_IMPASSABLE);
                checked_land = 1;
            }
            if (!checked_water && slot == 6u && (sub == 9u || sub == 12u) &&
                cell[1] != 0u &&
                (cell[REALMRUN_CELL_STRUCTURE] & 0x3Fu) == 0u &&
                (cell[REALMRUN_CELL_ROAD] & 0x0Fu) == 0u) {
                CHECK(realmrun_move_tile_cost_slot0(&mt, REALMRUN_MOVE_LAND, map, x, y)
                      == REALMRUN_COST_IMPASSABLE);
                CHECK(realmrun_move_tile_cost_slot0(&mt, REALMRUN_MOVE_NAVAL, map, x, y)
                      != REALMRUN_COST_IMPASSABLE);
                checked_water = 1;
            }
        }
    CHECK(checked_land && checked_water);
    int plains_land = 0, plains_naval = 0, water_land = 0, water_naval = 0;
    int fly = 0;
    for (int s = 0; s < 256; s++) {
        if (s == 0) {
            plains_land = mt.enter[REALMRUN_MOVE_LAND][s] != REALMRUN_COST_IMPASSABLE;
            plains_naval = mt.enter[REALMRUN_MOVE_NAVAL][s] != REALMRUN_COST_IMPASSABLE;
        } else if (s == 6) {
            water_land = mt.enter[REALMRUN_MOVE_LAND][s] != REALMRUN_COST_IMPASSABLE;
            water_naval = mt.enter[REALMRUN_MOVE_NAVAL][s] != REALMRUN_COST_IMPASSABLE;
        }
        if (mt.enter[REALMRUN_MOVE_FLYING][s] != REALMRUN_COST_IMPASSABLE) fly = 1;
    }
    CHECK(plains_land && !plains_naval);
    CHECK(!water_land && water_naval);
    CHECK(fly);

    realmrun_scenario_close(scn);
}

/* 6. Terrain distribution follows the WATER selection: LOW water must leave
 *    strictly more land than HIGH water on the same seed/landform. */
static void test_water_levels(void)
{
    char dlo[340], dhi[340];
    snprintf(dlo, sizeof(dlo), "%s_wlo", g_dir1);
    snprintf(dhi, sizeof(dhi), "%s_whi", g_dir1);
    realmrun_randmap_opts o;
    default_opts(&o);
    o.water_pct = 15;
    CHECK(realmrun_randmap_generate(&o, dlo) == REALMRUN_OK);
    o.water_pct = 50;
    CHECK(realmrun_randmap_generate(&o, dhi) == REALMRUN_OK);
    unsigned land[2] = { 0, 0 };
    const char *dirs[2] = { dlo, dhi };
    for (int k = 0; k < 2; k++) {
        realmrun_scenario *scn = NULL;
        CHECK(realmrun_scenario_open(&scn, dirs[k]) == REALMRUN_OK);
        if (!scn) continue;
        const realmrun_map *m = realmrun_scenario_map(scn);
        for (unsigned y = 0; y < m->height; y++)
            for (unsigned x = 0; x < m->width; x++) {
                unsigned c = (unsigned)(realmrun_map_cell(m, x, y)[0] & 0x1Fu);
                if (c < 6) land[k]++;
            }
        realmrun_scenario_close(scn);
    }
    CHECK(land[0] > land[1] + 100);
}

/* 7. Option validation rejects nonsense. */
static void test_invalid_opts(void)
{
    realmrun_randmap_opts o;
    char d[340];
    snprintf(d, sizeof(d), "%s_bad", g_dir1);
    default_opts(&o);
    o.sides = 1;
    CHECK(realmrun_randmap_generate(&o, d) == REALMRUN_E_INVALID);
    o.sides = 8; /* SIDES.DAT slots 1..7 are the playable range (game.c) */
    CHECK(realmrun_randmap_generate(&o, d) == REALMRUN_E_INVALID);
    default_opts(&o);
    o.width = 0;
    CHECK(realmrun_randmap_generate(&o, d) == REALMRUN_E_INVALID);
    default_opts(&o);
    o.cities = 1; /* below sides */
    CHECK(realmrun_randmap_generate(&o, d) == REALMRUN_E_INVALID);
    /* requesting more cities than the map can hold is an error, never a
     * silently shorter map (16x16 with 2x2 footprints + spread 9 << 200) */
    default_opts(&o);
    o.width = 16;
    o.height = 16;
    o.cities = 200;
    CHECK(realmrun_randmap_generate(&o, d) == REALMRUN_E_OVERRUN);
    /* the same holds for an explicitly requested ruin count */
    default_opts(&o);
    o.width = 16;
    o.height = 16;
    o.ruins = 200;
    CHECK(realmrun_randmap_generate(&o, d) == REALMRUN_E_OVERRUN);
    CHECK(realmrun_randmap_generate(&o, NULL) == REALMRUN_E_INVALID);
}

/* 9. Title helper matches the random-map screen's summary naming. */
static void test_title(void)
{
    char t[40];
    realmrun_randmap_title(REALMRUN_RANDMAP_PANGAEA, 777, t, sizeof(t));
    CHECK(strcmp(t, "Random Pangaea #777") == 0);
}

/* Recursive fixture cleanup: every generated scenario file is removed again
 * so a test run leaves nothing behind in the temp storage. */
static void rm_rf(const char *path)
{
    DIR *d = opendir(path);
    if (d) {
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
            char p[512];
            if (snprintf(p, sizeof(p), "%s/%s", path, de->d_name) <
                (int)sizeof(p))
                rm_rf(p);
        }
        closedir(d);
    }
    remove(path);
}

int main(void)
{
    const char *tmp = getenv("TMPDIR");
    if (!tmp || !*tmp) tmp = "/tmp"; /* fixtures, not builds (policy §6) */
    char base[256];
    snprintf(base, sizeof(base), "%s/realmrun-test-randmap-XXXXXX", tmp);
    CHECK(mkdtemp(base));
    snprintf(g_dir1, sizeof(g_dir1), "%s/a", base);
    snprintf(g_dir2, sizeof(g_dir2), "%s/b", base);
    snprintf(g_dir3, sizeof(g_dir3), "%s/c", base);

    realmrun_randmap_opts o;
    default_opts(&o);
    CHECK(realmrun_randmap_generate(&o, g_dir1) == REALMRUN_OK);
    CHECK(realmrun_randmap_generate(&o, g_dir2) == REALMRUN_OK);
    o.seed = 99991u;
    CHECK(realmrun_randmap_generate(&o, g_dir3) == REALMRUN_OK);
    if (g_test_failures) { rm_rf(base); TEST_EXIT(); }

    test_scenario_opens();
    test_determinism();
    test_seed_divergence();
    test_selections_honoured();
    test_water_levels();
    test_invalid_opts();
    test_title();

    rm_rf(base);
    if (g_test_failures == 0) printf("randmap: all tests passed\n");
    TEST_EXIT();

}
