/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "frontend_session.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "ai.h"         /* realmrun_ai_report */
#include "campaign_game.h" /* realmrun_campaign_carry_apply (carry seam) */
#include "diplo_game.h" /* realmrun_diplo_game_on_attack */
#include "game.h"       /* realmrun_game_begin_turn */
#include "movement.h"   /* realmrun_move_tile_cost */
#include "quest.h"    /* realmrun_quest_recipe_for (P1-QUEST-DATA) */
#include "pcx.h"      /* realmrun_pcx_decode */
#include "savegame.h" /* REALMRUN_SAVEGAME_SEC_SEATS */
#include "scn_ini.h"  /* CITY/ARMY/HERO/ITEM/DIPLOM.INI initializers */
#include "vfs.h"      /* realmrun_vfs_read_all */

#define FRONTEND_DEFAULT_TILE 8u
#define FRONTEND_SPRITE_TILE  48u
#define REALMRUN_TERRAIN_CACHE_MAX (4u * 1024u * 1024u)

/* RRSV section 9 codec (defined near realmrun_frontend_session_save_file,
 * below): pure validation of the frontend layer's persisted runtime state,
 * then the (infallible) apply of a pre-validated blob. */
static realmrun_err frontend_blob_validate(const uint8_t *p, size_t len);
static void frontend_blob_apply(realmrun_frontend_session *fs, const uint8_t *p, size_t len);

int realmrun_frontend_name_has_sage(const char *name)
{
    if (!name) return 0;
    for (const char *p = name; *p; p++) {
        int prev_alnum = (p > name) && ((p[-1] >= 'a' && p[-1] <= 'z') || (p[-1] >= 'A' && p[-1] <= 'Z') || (p[-1] >= '0' && p[-1] <= '9'));
        if (!prev_alnum && (p[0]=='s'||p[0]=='S') && (p[1]=='a'||p[1]=='A') && (p[2]=='g'||p[2]=='G') && (p[3]=='e'||p[3]=='E')) {
            int next_alnum = (p[4] >= 'a' && p[4] <= 'z') || (p[4] >= 'A' && p[4] <= 'Z') || (p[4] >= '0' && p[4] <= '9');
            if (!next_alnum) return 1;
        }
    }
    return 0;
}

void realmrun_frontend_mark_ruin_seen_searched(realmrun_frontend_session *fs,
                                              int side, int ruin_index)
{
    if (!fs || side < 1 || side >= REALMRUN_GAME_MAX_SIDES ||
        ruin_index < 0 || ruin_index >= REALMRUN_RUIN_SEARCH_TRACKED ||
        !realmrun_ruin_search_done(&fs->ruin_search, ruin_index))
        return;
    fs->ruin_seen_searched[side][(unsigned)ruin_index >> 5] |= 1u << (unsigned)(ruin_index & 31);
    realmrun_placement rp;
    if (fs->opened && fs->scene.ruins &&
        (unsigned)ruin_index < fs->scene.ruins->count &&
        realmrun_placement_get(fs->scene.ruins, (uint16_t)ruin_index, &rp) == REALMRUN_OK) {
        for (int s = 1; s < fs->session.game.side_count &&
                        s < REALMRUN_GAME_MAX_SIDES; ++s) {
            if (s != side && fs->session.game.sides[s].active &&
                (!fs->hidden_map ||
                 (fs->session.game.fog.bits != NULL &&
                  realmrun_fog_visible(&fs->session.game.fog, s, rp.x, rp.y))))
                fs->ruin_seen_searched[s][(unsigned)ruin_index >> 5] |= 1u << (unsigned)(ruin_index & 31);
        }
    }
}

int realmrun_frontend_ruin_seen_searched(const realmrun_frontend_session *fs,
                                         int side, int ruin_index)
{
    if (!fs || side < 1 || side >= REALMRUN_GAME_MAX_SIDES ||
        ruin_index < 0 || ruin_index >= REALMRUN_RUIN_SEARCH_TRACKED ||
        !realmrun_ruin_search_done(&fs->ruin_search, ruin_index))
        return 0;
    return (int)((fs->ruin_seen_searched[side][(unsigned)ruin_index >> 5] >> (unsigned)(ruin_index & 31)) & 1u);
}

void realmrun_frontend_sync_visible_ruins(realmrun_frontend_session *fs, int side)
{
    if (!fs || !fs->opened || !fs->scene.ruins || side < 1 ||
        side >= fs->session.game.side_count || side >= REALMRUN_GAME_MAX_SIDES)
        return;
    int limit = (int)fs->scene.ruins->count;
    if (limit > REALMRUN_RUIN_SEARCH_TRACKED)
        limit = REALMRUN_RUIN_SEARCH_TRACKED;
    for (int w = 0; w < 8; ++w) {
        uint32_t pending = fs->ruin_search.searched[w] & ~fs->ruin_seen_searched[side][w];
        if (!pending) continue;
        int base = w * 32;
        if (base >= limit) break;
        if (limit - base < 32)
            pending &= (1u << (unsigned)(limit - base)) - 1u;
        if (!pending) continue;
        if (!fs->hidden_map) {
            fs->ruin_seen_searched[side][w] |= pending;
            continue;
        }
        if (!fs->session.game.fog.bits) continue;
        while (pending) {
            uint32_t lsb = pending & (0u - pending);
            unsigned bit = 0u;
            while (((lsb >> bit) & 1u) == 0u) ++bit;
            int ri = base + (int)bit;
            realmrun_placement rp;
            if (realmrun_placement_get(fs->scene.ruins, (uint16_t)ri, &rp) == REALMRUN_OK &&
                realmrun_fog_visible(&fs->session.game.fog, side, rp.x, rp.y))
                fs->ruin_seen_searched[side][w] |= lsb;
            pending &= ~lsb;
        }
    }
}

static void frontend_sync_visible_ruins_all_sides(realmrun_frontend_session *fs)
{
    for (int s = 1; s < fs->session.game.side_count && s < REALMRUN_GAME_MAX_SIDES; s++) {
        if (fs->session.game.sides[s].active)
            realmrun_frontend_sync_visible_ruins(fs, s);
    }
}

/* A deterministic, colourful fallback palette (identical in spirit to the
 * map-viewer's) so a map still reads without the game palette, with the default
 * overlay indices (0..5) forced bright/distinct. Visualisation aid only; the
 * real colours come from the STRAT embedded palette when the scenario ships
 * one. */
static void synth_palette(uint8_t pal[768])
{
    for (int i = 0; i < 256; i++) {
        pal[3 * i + 0] = (uint8_t)((i * 7) & 0xFF);
        pal[3 * i + 1] = (uint8_t)((i * 13) & 0xFF);
        pal[3 * i + 2] = (uint8_t)((i * 23) & 0xFF);
    }
    static const uint8_t ov[6][3] = {
        {0, 0, 0}, {80, 80, 80}, {200, 160, 40},
        {120, 120, 255}, {255, 80, 80}, {80, 255, 120},
    };
    for (int i = 0; i < 6; i++) {
        pal[3 * i + 0] = ov[i][0];
        pal[3 * i + 1] = ov[i][1];
        pal[3 * i + 2] = ov[i][2];
    }
}

/* Read a whole file into a malloc'd buffer, rejecting one larger than `cap`.
 * Returns REALMRUN_OK (and sets out/out_len), REALMRUN_E_NOT_FOUND if it does
 * not open, REALMRUN_E_INVALID if it exceeds `cap`, REALMRUN_E_IO on a read
 * error, REALMRUN_E_NOMEM on allocation failure. */
static realmrun_err read_capped_file(const char *path, size_t cap,
                                     uint8_t **out, size_t *out_len)
{
    *out = NULL;
    *out_len = 0;
    FILE *f = fopen(path, "rb");
    if (!f) return REALMRUN_E_NOT_FOUND;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return REALMRUN_E_IO; }
    long size = ftell(f);
    if (size < 0 || fseek(f, 0, SEEK_SET) != 0) { fclose(f); return REALMRUN_E_IO; }
    if ((size_t)size > cap) { fclose(f); return REALMRUN_E_INVALID; }
    uint8_t *buf = malloc((size_t)size > 0 ? (size_t)size : 1);
    if (!buf) { fclose(f); return REALMRUN_E_NOMEM; }
    size_t got = size > 0 ? fread(buf, 1, (size_t)size, f) : 0;
    fclose(f);
    if (got != (size_t)size) { free(buf); return REALMRUN_E_IO; }
    *out = buf;
    *out_len = (size_t)size;
    return REALMRUN_OK;
}

static int load_pcx_vfs(realmrun_vfs *vfs, const char *rel, realmrun_pcx *out)
{
    memset(out, 0, sizeof(*out));
    if (!vfs || !rel || !*rel) return 0;
    uint8_t *buf = NULL;
    size_t len = 0;
    if (realmrun_vfs_read_file(vfs, rel, &buf, &len) != REALMRUN_OK) return 0;
    realmrun_err e = realmrun_pcx_decode(buf, len, out);
    free(buf);
    return e == REALMRUN_OK;
}

static int is_chroma_rgb(int r, int g, int b)
{
    if (r >= 248 && g <= 8 && b >= 248)
        return 1; /* magenta transparency */
    if (r <= 20 && g >= 248 && b <= 20)
        return 1; /* neon-green sprite mask */
    return 0;
}

static void build_pal_lut(const uint8_t src_pal[768],
                          const uint8_t dst_pal[768],
                          uint8_t lut[256])
{
    for (int i = 0; i < 256; i++) {
        int sr = src_pal[3 * i + 0];
        int sg = src_pal[3 * i + 1];
        int sb = src_pal[3 * i + 2];
        int src_chroma = is_chroma_rgb(sr, sg, sb);
        int best = 0;
        int best_d = 0x7fffffff;
        for (int j = 0; j < 256; j++) {
            int dr_c = (int)dst_pal[3 * j + 0];
            int dg_c = (int)dst_pal[3 * j + 1];
            int db_c = (int)dst_pal[3 * j + 2];
            if (!src_chroma && j > 0 && is_chroma_rgb(dr_c, dg_c, db_c))
                continue;
            int dr = sr - dr_c;
            int dg = sg - dg_c;
            int db = sb - db_c;
            int d = dr * dr + dg * dg + db * db;
            if (d < best_d) {
                best_d = d;
                best = j;
                if (d == 0) break;
            }
        }
        lut[i] = (uint8_t)best;
    }
}

static void build_chroma_key(const uint8_t src_pal[768],
                             int extra_idx,
                             uint8_t key[256])
{
    memset(key, 0, 256);
    key[0] = 1;
    if (extra_idx >= 0 && extra_idx < 256)
        key[extra_idx] = 1;
    for (int i = 0; i < 256; i++) {
        int r = src_pal[3 * i + 0];
        int g = src_pal[3 * i + 1];
        int b = src_pal[3 * i + 2];
        if (is_chroma_rgb(r, g, b))
            key[i] = 1;
    }
}

static void extract_stem9(const uint8_t *blob, size_t len, size_t off,
                          const char *fallback, char out[10])
{
    memset(out, 0, 10);
    if (blob && off + 9 <= len && blob[off] >= 33 && blob[off] <= 126) {
        for (int i = 0; i < 9 && blob[off + (size_t)i]; i++)
            out[i] = (char)blob[off + (size_t)i];
    } else if (fallback) {
        snprintf(out, 10, "%s", fallback);
    }
}

static void free_map_sprites(realmrun_map_sprites *sp)
{
    if (!sp) return;
    for (int i = 0; i < REALMRUN_TERRCOL_RECORDS; i++)
        if (sp->have_terrain[i]) realmrun_pcx_free(&sp->terrain[i]);
    if (sp->have_road) realmrun_pcx_free(&sp->road);
    if (sp->have_road_p) realmrun_pcx_free(&sp->road_p);
    if (sp->have_woods) realmrun_pcx_free(&sp->woods);
    for (int i = 0; i < 4; i++)
        if (sp->have_city[i]) realmrun_pcx_free(&sp->city_styles[i]);
    for (int i = 0; i < 8; i++) {
        if (sp->have_ruin[i]) realmrun_pcx_free(&sp->ruin_types[i]);
        if (sp->have_site[i]) realmrun_pcx_free(&sp->site_types[i]);
    }
    free(sp);
}

/* Load a terrain PCX by stem ("terrain/data/<stem>.pcx"), or if <stem> is an
 * alias .TER descriptor ("terrain/data/<stem>.ter", e.g. x_plains.ter ->
 * plains0.pcx at byte offset 16), resolve the underlying PCX stem from .TER. */
static int load_terr_pcx_vfs(realmrun_vfs *vfs, const char *stem, realmrun_pcx *out)
{
    if (!vfs || !stem || !*stem) return 0;
    char rel[64];
    snprintf(rel, sizeof(rel), "terrain/data/%s.pcx", stem);
    if (load_pcx_vfs(vfs, rel, out))
        return 1;
    snprintf(rel, sizeof(rel), "terrain/data/%s.ter", stem);
    uint8_t *tbuf = NULL;
    size_t tlen = 0;
    if (realmrun_vfs_read_file(vfs, rel, &tbuf, &tlen) != REALMRUN_OK)
        return 0;
    char pstem[10];
    extract_stem9(tbuf, tlen, 16u, NULL, pstem);
    free(tbuf);
    if (!pstem[0]) return 0;
    snprintf(rel, sizeof(rel), "terrain/data/%s.pcx", pstem);
    return load_pcx_vfs(vfs, rel, out);
}

static void load_map_sprites(realmrun_frontend_session *fs)
{
    if (!fs || !fs->data_vfs) return;
    realmrun_map_sprites *sp = calloc(1, sizeof(*sp));
    if (!sp) return;

    size_t trn_len = 0, msc_len = 0;
    const uint8_t *trn = realmrun_scenario_blob(fs->scn, REALMRUN_SCN_TERRAIN, &trn_len);
    const uint8_t *msc = realmrun_scenario_blob(fs->scn, REALMRUN_SCN_MISC, &msc_len);

    static const char *const k_def_terr[11] = {
        "plains0", "forest0", "hills0", "mntn0", "marsh0",
        "dsrtpln0", "ice", "o_magma", "water0", "dwater0", "road0"
    };
    static const char *const k_def_city[4] = {
        "stdcast0", "oldfort", "elfcastl", "orchuts"
    };
    static const char *const k_def_ruin[8] = {
        "henge", "tower", "cave", "monolith",
        "ruin_lrg", "ruin_sml", "tomb", "trapdoor"
    };
    static const char *const k_def_site[8] = {
        "port", "goldmine", "field", "shrine",
        "smith", "stable", "weaponsm", "e_shrine"
    };

    int trn_has_stems = (trn && trn_len >= 204u && trn[6] >= 33 && trn[6] <= 126);
    int max_terr_slots = trn_has_stems ? 22 : REALMRUN_TERRCOL_RECORDS;
    int any_terrain = 0;
    int master_slot = -1;
    for (int s = 0; s < max_terr_slots; s++) {
        char stem[10];
        extract_stem9(trn, trn_len, 6u + (size_t)s * 9u,
                      (!trn_has_stems && s < 11) ? k_def_terr[s] : NULL, stem);
        if (!stem[0]) continue;
        if (load_terr_pcx_vfs(fs->data_vfs, stem, &sp->terrain[s])) {
            sp->have_terrain[s] = 1;
            any_terrain = 1;
            if (master_slot < 0) master_slot = s;
        }
    }

    if (!any_terrain) {
        free_map_sprites(sp);
        return;
    }

    sp->any_loaded = 1;

    /* Adopt the first loaded terrain sheet's 256-colour palette (plains0.pcx)
     * as the session display palette — all Warlords III in-game sprites share
     * this master palette. */
    memcpy(fs->palette, sp->terrain[master_slot].palette, sizeof(fs->palette));

    for (int s = 0; s < REALMRUN_TERRCOL_RECORDS; s++) {
        if (sp->have_terrain[s])
            build_pal_lut(sp->terrain[s].palette, fs->palette, sp->terrain_lut[s]);
    }

    {
        char stem[10];
        extract_stem9(trn, trn_len, 248u, "road0", stem);
        if (stem[0] && load_terr_pcx_vfs(fs->data_vfs, stem, &sp->road)) {
            sp->have_road = 1;
            build_pal_lut(sp->road.palette, fs->palette, sp->road_lut);
            build_chroma_key(sp->road.palette, -1, sp->road_key);
        }
    }

    {
        char stem[10];
        extract_stem9(trn, trn_len, 257u, "road0_p", stem);
        if (stem[0] && load_terr_pcx_vfs(fs->data_vfs, stem, &sp->road_p)) {
            sp->have_road_p = 1;
            build_pal_lut(sp->road_p.palette, fs->palette, sp->road_p_lut);
            build_chroma_key(sp->road_p.palette, -1, sp->road_p_key);
        }
    }

    {
        char stem[10];
        extract_stem9(trn, trn_len, 266u, "woods0", stem);
        if (stem[0] && load_terr_pcx_vfs(fs->data_vfs, stem, &sp->woods)) {
            sp->have_woods = 1;
            build_pal_lut(sp->woods.palette, fs->palette, sp->woods_lut);
            build_chroma_key(sp->woods.palette, -1, sp->woods_key);
        }
    }

    for (int i = 0; i < 4; i++) {
        char stem[10];
        extract_stem9(msc, msc_len, 0x137u + (size_t)i * 9u, k_def_city[i], stem);
        if (!stem[0]) continue;
        char rel[64];
        snprintf(rel, sizeof(rel), "city/%s.pcx", stem);
        if (load_pcx_vfs(fs->data_vfs, rel, &sp->city_styles[i])) {
            sp->have_city[i] = 1;
            build_pal_lut(sp->city_styles[i].palette, fs->palette, sp->city_lut[i]);
            int grid_idx = 97;
            if (sp->city_styles[i].pixels &&
                sp->city_styles[i].width > 134 &&
                sp->city_styles[i].height > 10) {
                grid_idx = sp->city_styles[i].pixels[10 * sp->city_styles[i].width + 134];
            }
            build_chroma_key(sp->city_styles[i].palette, grid_idx, sp->city_key[i]);
            sp->city_key[i][97] = 1;
        }
    }

    for (int i = 0; i < 8; i++) {
        char stem[10];
        extract_stem9(msc, msc_len, 0x0eu + (size_t)i * 9u, k_def_ruin[i], stem);
        if (!stem[0]) continue;
        char rel[64];
        snprintf(rel, sizeof(rel), "ruins/%s.pcx", stem);
        if (load_pcx_vfs(fs->data_vfs, rel, &sp->ruin_types[i])) {
            sp->have_ruin[i] = 1;
            build_pal_lut(sp->ruin_types[i].palette, fs->palette, sp->ruin_lut[i]);
            int grid_idx = sp->ruin_types[i].pixels ? sp->ruin_types[i].pixels[0] : 101;
            build_chroma_key(sp->ruin_types[i].palette, grid_idx, sp->ruin_key[i]);
        }
    }

    for (int i = 0; i < 8; i++) {
        char stem[10];
        extract_stem9(msc, msc_len, 0x56u + (size_t)i * 9u, k_def_site[i], stem);
        if (!stem[0]) continue;
        char rel[64];
        snprintf(rel, sizeof(rel), "sites/%s.pcx", stem);
        if (load_pcx_vfs(fs->data_vfs, rel, &sp->site_types[i])) {
            sp->have_site[i] = 1;
            build_pal_lut(sp->site_types[i].palette, fs->palette, sp->site_lut[i]);
            build_chroma_key(sp->site_types[i].palette, -1, sp->site_key[i]);
        }
    }

    fs->sprites = sp;
    fs->scene.sprites = sp;
    fs->scene.live_cities = &fs->session.game.cities;
    fs->scene.ruin_search = &fs->ruin_search;
    fs->scene.site_razed = fs->site_razed;
    fs->scene.site_razed_count = REALMRUN_FRONTEND_MAX_SITES;
}

/* Build the borrowed render scene + display palette from the opened scenario.
 * Mirrors tools/mapview_main.c's load_scene; every pointer borrows `fs->scn`. */
static void build_scene(realmrun_frontend_session *fs)
{
    realmrun_frontend_session_invalidate_terrain(fs);
    const realmrun_map *map = realmrun_scenario_map(fs->scn);

    size_t tlen = 0;
    const uint8_t *tbytes = realmrun_scenario_blob(fs->scn, REALMRUN_SCN_TERRCOL, &tlen);
    if (tbytes && realmrun_terrcol_parse(tbytes, tlen, &fs->terrcol) == REALMRUN_OK)
        fs->have_terrcol = 1;

    if (realmrun_scenario_minimap(fs->scn, 1, &fs->strat) == REALMRUN_OK ||
        realmrun_scenario_minimap(fs->scn, 0, &fs->strat) == REALMRUN_OK)
        fs->have_strat = 1;

    fs->scene.map     = map;
    fs->scene.terrcol = fs->have_terrcol ? &fs->terrcol : NULL;
    fs->scene.cities  = realmrun_scenario_cities(fs->scn);
    fs->scene.ruins   = realmrun_scenario_ruins(fs->scn);
    fs->scene.sites   = realmrun_scenario_sites(fs->scn);
    fs->scene.areas   = realmrun_scenario_areas(fs->scn);
    {
        realmrun_move_cost_table mct_probe;
        size_t trn_len = 0;
        const uint8_t *trn_blob = realmrun_scenario_blob(fs->scn, REALMRUN_SCN_TERRAIN, &trn_len);
        size_t clamped = trn_len <= REALMRUN_TERRAIN_SIZE ? trn_len : REALMRUN_TERRAIN_SIZE;
        fs->scene.use_slot0 = (trn_blob && trn_len > 0 &&
            realmrun_move_cost_table_from_terrain(&mct_probe, trn_blob, clamped)) ? 1 : 0;
    }

    if (fs->have_strat)
        memcpy(fs->palette, fs->strat.palette, sizeof(fs->palette));
    else
        synth_palette(fs->palette);

    load_map_sprites(fs);
}

/* Size + allocate one AI path scratch for the map over all move types (the
 * neutral placeholder cost table the AI uses), so each AI turn is heap-free. A
 * sizing/allocation failure leaves fs->scratch.buf NULL: the AI then falls back
 * to its own allocating finder, which is correct, just not heap-free. */
static void alloc_ai_scratch(realmrun_frontend_session *fs)
{
    const realmrun_map *map = fs->scene.map;
    if (!map) return;
    realmrun_move_cost_table neutral, trn_tbl;
    realmrun_move_cost_table_neutral(&neutral);
    int have_trn = 0;
    if (fs->scn) {
        size_t tlen = 0;
        const uint8_t *trn = realmrun_scenario_blob(fs->scn, REALMRUN_SCN_TERRAIN, &tlen);
        if (trn && tlen > 0)
            have_trn = realmrun_move_cost_table_from_terrain(&trn_tbl, trn, tlen);
    }
    uint32_t ms = 16u; /* floor covers max TERRAIN.DAT step cost */
    for (int mt = 0; mt < REALMRUN_MOVE_TYPE_COUNT; mt++) {
        uint32_t v = realmrun_move_cost_table_max_step(&neutral, (realmrun_move_type)mt);
        if (v > ms) ms = v;
        if (have_trn) {
            uint32_t tv = realmrun_move_cost_table_max_step(&trn_tbl, (realmrun_move_type)mt);
            if (tv > ms) ms = tv;
        }
    }
    size_t cells = (size_t)map->width * map->height;
    size_t need = realmrun_path_scratch_bytes(cells, ms);
    void *buf = need ? malloc(need) : NULL;
    if (buf) { fs->scratch.buf = buf; fs->scratch.size = need; }
}

realmrun_err realmrun_frontend_session_validate_ai_difficulty(int difficulty)
{
    if (difficulty < REALMRUN_AI_DIFFICULTY_MIN ||
        difficulty > REALMRUN_AI_DIFFICULTY_MAX)
        return REALMRUN_E_INVALID;
    return REALMRUN_OK;
}

realmrun_err realmrun_frontend_session_parse_ai_sides(const char *list,
                                                      int side_count,
                                                      unsigned *out_mask)
{
    if (out_mask) *out_mask = 0;
    if (!list || !*list || !out_mask || side_count <= 1 ||
        side_count > REALMRUN_GAME_MAX_SIDES)
        return REALMRUN_E_INVALID;

    if (strcmp(list, "none") == 0) {
        *out_mask = 0;
        return REALMRUN_OK;
    }

    unsigned mask = 0;
    const char *p = list;
    while (*p) {
        if (*p < '0' || *p > '9')
            return REALMRUN_E_INVALID;
        errno = 0;
        char *end = NULL;
        long v = strtol(p, &end, 10);
        if (end == p || errno != 0)
            return REALMRUN_E_INVALID;
        if (v < 1 || v >= side_count)
            return REALMRUN_E_INVALID;
        mask |= (1u << (unsigned)v);
        p = end;
        if (*p == ',') {
            p++;
            if (!*p) return REALMRUN_E_INVALID;
        } else if (*p != '\0') {
            return REALMRUN_E_INVALID;
        }
    }
    *out_mask = mask;
    return REALMRUN_OK;
}

static void frontend_sync_ai_mask_from_seats(realmrun_frontend_session *fs,
                                             const realmrun_seats *seats)
{
    if (!fs || !seats) return;
    const realmrun_game *g = &fs->session.game;
    unsigned mask = 0;
    for (int gs = 1; gs < g->side_count; gs++) {
        if (gs < seats->side_count &&
            seats->sides[gs].type == REALMRUN_SIDE_AI) {
            mask |= (1u << (unsigned)gs);
        }
    }
    fs->ai_mask = mask;
    fs->have_ai_mask = 1;
}

static int save_blob_has_seats_section(const uint8_t *blob, size_t len)
{
    if (!blob || len < 8) return 0;
    uint16_t count = (uint16_t)((uint16_t)blob[6] | ((uint16_t)blob[7] << 8));
    if (len < 8u + (size_t)count * 42u) return 0;
    for (uint16_t i = 0; i < count; i++) {
        size_t off = 8u + (size_t)i * 42u;
        uint16_t type = (uint16_t)((uint16_t)blob[off] |
                                   ((uint16_t)blob[off + 1] << 8));
        if (type == REALMRUN_SAVEGAME_SEC_SEATS)
            return 1;
    }
    return 0;
}

/* Locate a section inside a container blob (table parse only).
 * Digest verification stays with the container loader.
 * 0 = no section (or a malformed table; the load itself will then report the
 * real error), 1 = the span pointers are set. */
static int save_blob_section_span(const uint8_t *blob, size_t len,
                                  uint16_t section_type,
                                  const uint8_t **span, size_t *span_len)
{
    if (!blob || len < 8) return 0;
    uint16_t count = (uint16_t)((uint16_t)blob[6] | ((uint16_t)blob[7] << 8));
    if (count > REALMRUN_SAVEGAME_MAX_SECTIONS) return 0;
    if (len < 8u + (size_t)count * 42u) return 0;
    for (uint16_t i = 0; i < count; i++) {
        size_t ent = 8u + (size_t)i * 42u;
        uint16_t type = (uint16_t)((uint16_t)blob[ent] |
                                   ((uint16_t)blob[ent + 1] << 8));
        if (type != section_type)
            continue;
        uint32_t off = (uint32_t)((uint32_t)blob[ent + 2] |
                                  ((uint32_t)blob[ent + 3] << 8) |
                                  ((uint32_t)blob[ent + 4] << 16) |
                                  ((uint32_t)blob[ent + 5] << 24));
        uint32_t slen = (uint32_t)((uint32_t)blob[ent + 6] |
                                   ((uint32_t)blob[ent + 7] << 8) |
                                   ((uint32_t)blob[ent + 8] << 16) |
                                   ((uint32_t)blob[ent + 9] << 24));
        if (off > len || slen > len - off) return 0;
        if (span) *span = blob + off;
        if (span_len) *span_len = slen;
        return 1;
    }
    return 0;
}

static void frontend_apply_ai_mask_to_seats(realmrun_frontend_session *fs,
                                            realmrun_seats *seats)
{
    if (!fs || !seats) return;
    realmrun_session_attach_seats(&fs->session, seats);
    seats->session_attached = 0;
    seats->defeat = 0;
    (void)realmrun_seats_activate(seats, -1);
    seats->phase = REALMRUN_HOTSEAT_PHASE_NONE;
    seats->ai_side = -1;

    const realmrun_game *g = &fs->session.game;
    int any_game_active = 0;
    for (int gs = 1; gs < g->side_count && gs < seats->side_count; gs++) {
        if (g->sides[gs].active) {
            any_game_active = 1;
            break;
        }
    }

    realmrun_side displaced[REALMRUN_SIDES_MAX];
    int n_displaced = 0;

    for (int gs = 1; gs < g->side_count && gs < seats->side_count; gs++) {
        if (any_game_active && !g->sides[gs].active) {
            seats->sides[gs].allow_unused = 1;
            if (realmrun_seats_set_unused(seats, gs) != REALMRUN_OK)
                seats->sides[gs].type = REALMRUN_SIDE_UNUSED;
            continue;
        }
        if ((fs->ai_mask >> (unsigned)gs) & 1u) {
            if (seats->sides[gs].type == REALMRUN_SIDE_HUMAN)
                displaced[n_displaced++] = seats->sides[gs];
            seats->sides[gs].eliminated = 0;
            if (seats->sides[gs].type != REALMRUN_SIDE_AI) {
                if (realmrun_seats_set_ai(seats, gs, REALMRUN_AI_KNIGHT) !=
                    REALMRUN_OK) {
                    seats->sides[gs].type = REALMRUN_SIDE_AI;
                    seats->sides[gs].ai_level = REALMRUN_AI_KNIGHT;
                }
            }
        }
    }

    int disp_idx = 0;
    for (int gs = 1; gs < g->side_count && gs < seats->side_count; gs++) {
        if (any_game_active && !g->sides[gs].active) continue;
        if ((fs->ai_mask >> (unsigned)gs) & 1u) continue;
        if (seats->sides[gs].type != REALMRUN_SIDE_HUMAN) {
            if (disp_idx < n_displaced) {
                const realmrun_side *src = &displaced[disp_idx++];
                int allow_unused = seats->sides[gs].allow_unused;
                int has_cap = seats->sides[gs].has_capital;
                uint16_t cap_x = seats->sides[gs].capital_x;
                uint16_t cap_y = seats->sides[gs].capital_y;
                seats->sides[gs] = *src;
                seats->sides[gs].type = REALMRUN_SIDE_HUMAN;
                seats->sides[gs].allow_unused = allow_unused;
                seats->sides[gs].eliminated = 0;
                seats->sides[gs].has_capital = has_cap;
                seats->sides[gs].capital_x = cap_x;
                seats->sides[gs].capital_y = cap_y;
            } else {
                seats->sides[gs].eliminated = 0;
                if (realmrun_seats_assign_human(seats, gs, NULL, -1,
                                                REALMRUN_INSTANCE_KMT) !=
                    REALMRUN_OK) {
                    (void)realmrun_seats_set_human(seats, gs);
                }
            }
        }
    }

    realmrun_session_attach_seats(&fs->session, seats);
    frontend_sync_ai_mask_from_seats(fs, seats);
}

static int frontend_has_active_human(const realmrun_frontend_session *fs);
static void frontend_check_defeat_ex(realmrun_frontend_session *fs, int had_human);
static void frontend_check_defeat(realmrun_frontend_session *fs);
static void frontend_activate_current_side(realmrun_frontend_session *fs);
static int step_ai_side(realmrun_frontend_session *fs);
static int is_side_ai(const realmrun_frontend_session *fs, int side);

static int ascii_ieq(const char *a, const char *b)
{
    if (!a || !b) return 0;
    while (*a && *b) {
        unsigned char ca = (unsigned char)*a++;
        unsigned char cb = (unsigned char)*b++;
        if (ca >= 'A' && ca <= 'Z') ca = (unsigned char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (unsigned char)(cb - 'A' + 'a');
        if (ca != cb) return 0;
    }
    return *a == '\0' && *b == '\0';
}

static int is_side_ai(const realmrun_frontend_session *fs, int side);

static int ascii_icontains(const char *hay, const char *needle)
{
    if (!hay || !needle || !needle[0]) return 0;
    size_t nlen = strlen(needle);
    for (const char *p = hay; *p; p++) {
        size_t i = 0;
        while (i < nlen && p[i]) {
            unsigned char ca = (unsigned char)p[i];
            unsigned char cb = (unsigned char)needle[i];
            if (ca >= 'A' && ca <= 'Z') ca = (unsigned char)(ca - 'A' + 'a');
            if (cb >= 'A' && cb <= 'Z') cb = (unsigned char)(cb - 'A' + 'a');
            if (ca != cb) break;
            i++;
        }
        if (i == nlen) return 1;
    }
    return 0;
}

typedef struct realmrun_hero_names {
    int  m_title_cnt, m_name_cnt, m_syl1_cnt, m_syl2_cnt;
    char m_titles[16][16];
    char m_names[48][24];
    char m_syl1[48][12];
    char m_syl2[48][12];
    int  f_title_cnt, f_name_cnt, f_syl1_cnt, f_syl2_cnt;
    char f_titles[16][16];
    char f_names[48][24];
    char f_syl1[48][12];
    char f_syl2[48][12];
} realmrun_hero_names;

static void parse_heronm_blob(const uint8_t *buf, size_t len,
                              char titles[16][16], int *title_cnt,
                              char names[48][24], int *name_cnt,
                              char syl1[48][12], int *syl1_cnt,
                              char syl2[48][12], int *syl2_cnt)
{
    int sec = 0; /* 1=TITLE, 2=NAME, 3=SYL1, 4=SYL2 */
    size_t pos = 0;
    while (pos < len) {
        size_t ls = pos;
        while (pos < len && buf[pos] != '\n' && buf[pos] != '\r')
            pos++;
        size_t le = pos;
        while (pos < len && (buf[pos] == '\n' || buf[pos] == '\r'))
            pos++;
        while (ls < le && (buf[ls] == ' ' || buf[ls] == '\t'))
            ls++;
        size_t raw_len = le - ls;
        if (raw_len == 0) continue;
        char line[64];
        if (raw_len >= sizeof(line)) raw_len = sizeof(line) - 1;
        memcpy(line, buf + ls, raw_len);
        line[raw_len] = '\0';

        /* Trim trailing spaces EXCEPT for [TITLE], which uses trailing space */
        char trimmed[64];
        memcpy(trimmed, line, raw_len + 1);
        size_t tlen = raw_len;
        while (tlen > 0 && (trimmed[tlen - 1] == ' ' || trimmed[tlen - 1] == '\t'))
            trimmed[--tlen] = '\0';
        if (tlen == 0 || trimmed[0] == ';') continue;

        if (trimmed[0] == '[') {
            if (ascii_ieq(trimmed, "[TITLE]"))      sec = 1;
            else if (ascii_ieq(trimmed, "[NAME]"))  sec = 2;
            else if (ascii_ieq(trimmed, "[SYL1]"))  sec = 3;
            else if (ascii_ieq(trimmed, "[SYL2]"))  sec = 4;
            else                                    sec = 0;
            continue;
        }
        if (sec == 1 && *title_cnt < 16) {
            snprintf(titles[*title_cnt], 16, "%.15s", line);
            (*title_cnt)++;
        } else if (sec == 2 && *name_cnt < 48) {
            snprintf(names[*name_cnt], 24, "%.23s", trimmed);
            (*name_cnt)++;
        } else if (sec == 3 && *syl1_cnt < 48) {
            snprintf(syl1[*syl1_cnt], 12, "%.11s", trimmed);
            (*syl1_cnt)++;
        } else if (sec == 4 && *syl2_cnt < 48) {
            snprintf(syl2[*syl2_cnt], 12, "%.11s", trimmed);
            (*syl2_cnt)++;
        }
    }
}

static void load_hero_names(realmrun_frontend_session *fs)
{
    if (!fs || !fs->data_vfs) return;
    uint8_t *mbuf = NULL, *fbuf = NULL;
    size_t mlen = 0, flen = 0;
    if (realmrun_vfs_read_file(fs->data_vfs, "eddata/grass/heronmm.dat",
                               &mbuf, &mlen) != REALMRUN_OK) {
        (void)realmrun_vfs_read_file(fs->data_vfs, "random/grass/heronmm.dat",
                                     &mbuf, &mlen);
    }
    if (realmrun_vfs_read_file(fs->data_vfs, "eddata/grass/heronmf.dat",
                               &fbuf, &flen) != REALMRUN_OK) {
        (void)realmrun_vfs_read_file(fs->data_vfs, "random/grass/heronmf.dat",
                                     &fbuf, &flen);
    }
    if (!mbuf && !fbuf) return;
    realmrun_hero_names *hn = calloc(1, sizeof(*hn));
    if (hn) {
        if (mbuf) {
            parse_heronm_blob(mbuf, mlen,
                              hn->m_titles, &hn->m_title_cnt,
                              hn->m_names, &hn->m_name_cnt,
                              hn->m_syl1, &hn->m_syl1_cnt,
                              hn->m_syl2, &hn->m_syl2_cnt);
        }
        if (fbuf) {
            parse_heronm_blob(fbuf, flen,
                              hn->f_titles, &hn->f_title_cnt,
                              hn->f_names, &hn->f_name_cnt,
                              hn->f_syl1, &hn->f_syl1_cnt,
                              hn->f_syl2, &hn->f_syl2_cnt);
        }
        fs->hero_names = hn;
    }
    free(mbuf);
    free(fbuf);
}

static void roll_hero_name(const realmrun_hero_names *hn, realmrun_rng *rng,
                           int female, int salt, char *out, size_t cap)
{
    static const char *const k_male_titles[] = {
        "Lord ", "Count ", "Duke ", "Sir ", "Great "
    };
    static const char *const k_female_titles[] = {
        "Lady ", "Countess ", "Dame ", "High ", "Great "
    };
    static const char *const k_male_names[] = {
        "Aldric", "Rowan", "Theron", "Gareth", "Varian", "Cassian",
        "Corvus", "Dorian", "Lucian", "Magnus", "Sabin", "Torin"
    };
    static const char *const k_female_names[] = {
        "Lyra", "Rowena", "Vespera", "Aurelia", "Sabina", "Valeria",
        "Celeste", "Helena", "Mirabel", "Octavia", "Seraph", "Thalia"
    };
    static const char *const k_syl1[] = {
        "Val", "Kor", "Mor", "Thal", "Dra", "Zel", "Tor", "Bel", "Gar", "Sol"
    };
    static const char *const k_syl2[] = {
        "ric", "gon", "wyn", "dor", "ius", "ana", "eth", "mar", "rin", "vus"
    };
    if (!out || cap == 0) return;

    if (hn) {
        int tc = female ? hn->f_title_cnt : hn->m_title_cnt;
        int nc = female ? hn->f_name_cnt  : hn->m_name_cnt;
        int s1c = female ? hn->f_syl1_cnt : hn->m_syl1_cnt;
        int s2c = female ? hn->f_syl2_cnt : hn->m_syl2_cnt;
        if (nc > 0) {
            long mode = rng ? realmrun_rng_uniform(rng, 1, 100)
                            : ((salt * 17) % 100 + 1);
            if (mode <= 15 && tc > 0) {
                long ti = rng ? realmrun_rng_uniform(rng, 0, tc - 1)
                              : (salt % tc);
                long ni = rng ? realmrun_rng_uniform(rng, 0, nc - 1)
                              : ((salt * 3) % nc);
                const char *tstr = female ? hn->f_titles[ti] : hn->m_titles[ti];
                const char *nstr = female ? hn->f_names[ni]  : hn->m_names[ni];
                size_t tl = strlen(tstr);
                int has_sp = (tl > 0 && tstr[tl - 1] == ' ');
                snprintf(out, cap, "%s%s%s", tstr, has_sp ? "" : " ", nstr);
                return;
            }
            if (mode <= 45 || s1c <= 0 || s2c <= 0) {
                long ni = rng ? realmrun_rng_uniform(rng, 0, nc - 1)
                              : ((salt * 5) % nc);
                snprintf(out, cap, "%s",
                         female ? hn->f_names[ni] : hn->m_names[ni]);
                return;
            }
            long i1 = rng ? realmrun_rng_uniform(rng, 0, s1c - 1) : (salt % s1c);
            long i2 = rng ? realmrun_rng_uniform(rng, 0, s2c - 1) : ((salt * 7) % s2c);
            snprintf(out, cap, "%s%s",
                     female ? hn->f_syl1[i1] : hn->m_syl1[i1],
                     female ? hn->f_syl2[i2] : hn->m_syl2[i2]);
            return;
        }
    }

    long mode = rng ? realmrun_rng_uniform(rng, 1, 100) : ((salt * 17) % 100 + 1);
    if (mode <= 22) {
        long ti = rng ? realmrun_rng_uniform(rng, 0, 4) : (salt % 5);
        long ni = rng ? realmrun_rng_uniform(rng, 0, 11) : ((salt * 3) % 12);
        snprintf(out, cap, "%s%s",
                 female ? k_female_titles[ti] : k_male_titles[ti],
                 female ? k_female_names[ni] : k_male_names[ni]);
    } else if (mode <= 62) {
        long ni = rng ? realmrun_rng_uniform(rng, 0, 11) : ((salt * 5) % 12);
        snprintf(out, cap, "%s",
                 female ? k_female_names[ni] : k_male_names[ni]);
    } else {
        long s1 = rng ? realmrun_rng_uniform(rng, 0, 9) : (salt % 10);
        long s2 = rng ? realmrun_rng_uniform(rng, 0, 9) : ((salt * 7) % 10);
        snprintf(out, cap, "%s%s", k_syl1[s1], k_syl2[s2]);
    }
}

static long roll_rule_dice_or_default(realmrun_rng *rng,
                                      const realmrun_rule *r,
                                      long def_n, long def_m, long def_k)
{
    long n = def_n, m = def_m, k = def_k;
    if (r && r->status == REALMRUN_RULE_OK) {
        n = r->v.dice.n;
        m = r->v.dice.m;
        k = r->v.dice.k;
    }
    long sum = k;
    for (long d = 0; d < n && m > 0; d++) {
        sum += rng ? realmrun_rng_uniform(rng, 1, m) : ((m + 1) / 2);
    }
    return sum < 0 ? 0 : sum;
}

static int find_side_spawn_tile(const realmrun_game *g, int side,
                                unsigned *out_x, unsigned *out_y)
{
    if (!g || side < 1 || side >= g->side_count) return 0;
    for (int ci = 0; ci < g->cities.count; ci++) {
        if (!g->cities.cities[ci].razed && g->cities.cities[ci].side == side) {
            if (out_x) *out_x = g->cities.cities[ci].x;
            if (out_y) *out_y = g->cities.cities[ci].y;
            return 1;
        }
    }
    for (int si = 0; si < REALMRUN_STACK_POOL; si++) {
        const realmrun_stack *st = realmrun_stack_at_const(&g->stacks, si);
        if (st && st->side == side && st->count > 0) {
            if (out_x) *out_x = st->x;
            if (out_y) *out_y = st->y;
            return 1;
        }
    }
    return 0;
}

static int place_unit_for_side(realmrun_game *g, int side,
                               unsigned x, unsigned y,
                               realmrun_move_type mt, realmrun_unit u)
{
    if (!g) return -1;
    for (int si = 0; si < REALMRUN_STACK_POOL; si++) {
        realmrun_stack *st = realmrun_stack_at(&g->stacks, si);
        if (st && st->side == side && st->x == x && st->y == y &&
            st->move_type == (int)mt &&
            st->count < REALMRUN_STACK_MAX_UNITS) {
            if (realmrun_stack_add_unit(st, u) == REALMRUN_OK)
                return si;
        }
    }
    int nsi = realmrun_stack_spawn(&g->stacks, side, x, y, (int)mt);
    if (nsi < 0) return -1;
    realmrun_stack *nst = realmrun_stack_at(&g->stacks, nsi);
    if (!nst) return -1;
    if (realmrun_stack_add_unit(nst, u) != REALMRUN_OK) {
        realmrun_stack_free(&g->stacks, nsi);
        return -1;
    }
    return nsi;
}

static uint8_t pick_ally_arm_kind(const realmrun_frontend_session *fs, int side,
                                  uint16_t *out_move)
{
    if (out_move) *out_move = 12u;
    if (!fs || !fs->gamedata || fs->gamedata->arm_count == 0)
        return 0u;
    /* Prefer a non-siege, non-naval ground unit from the side's cities or pool */
    const realmrun_game *g = &fs->session.game;
    for (int ci = 0; ci < g->cities.count; ci++) {
        const realmrun_city *c = &g->cities.cities[ci];
        if (c->side != side) continue;
        for (int sl = 0; sl < c->prod_count; sl++) {
            const char *tag = c->prod[sl];
            if (!tag[0] || ascii_icontains(tag, "catap") ||
                ascii_icontains(tag, "siege") || ascii_icontains(tag, "ship") ||
                ascii_icontains(tag, "boat") || ascii_icontains(tag, "galley"))
                continue;
            for (size_t k = 0; k < fs->gamedata->arm_count &&
                               k < REALMRUN_GAME_HERO_KIND_BASE; k++) {
                if (ascii_ieq(fs->gamedata->arm_stems[k], tag) ||
                    ascii_ieq(fs->gamedata->arms[k].id, tag)) {
                    realmrun_unit_spec sp;
                    realmrun_game_unit_spec(g, tag, sl, &sp);
                    if (out_move && sp.move_max > 0) *out_move = sp.move_max;
                    return (uint8_t)k;
                }
            }
        }
    }
    for (size_t k = 0; k < fs->gamedata->arm_count &&
                       k < REALMRUN_GAME_HERO_KIND_BASE; k++) {
        const char *st = fs->gamedata->arm_stems[k];
        if (ascii_ieq(st, "hvyinf") || ascii_ieq(st, "cavalry") ||
            ascii_ieq(st, "lightinf")) {
            return (uint8_t)k;
        }
    }
    return 0u;
}

static int next_any_pending_levelup(const realmrun_frontend_session *fs);

static void sync_side_mirror_from_active(realmrun_frontend_session *fs, int side)
{
    if (!fs || side < 1 || side >= REALMRUN_GAME_MAX_SIDES) return;
    int hid = fs->side_active_hero[side];
    if (hid >= 0 && hid < REALMRUN_FRONTEND_HERO_POOL &&
        fs->hero_sides[hid] == side) {
        fs->side_heroes[side] = fs->hero_pool[hid];
        memcpy(fs->side_hero_item_icons[side], fs->hero_item_icons[hid],
               sizeof(fs->side_hero_item_icons[side]));
    }
}

static void sync_pool_from_side_mirror(realmrun_frontend_session *fs, int side)
{
    if (!fs || side < 1 || side >= REALMRUN_GAME_MAX_SIDES) return;
    int hid = fs->side_active_hero[side];
    if (hid >= 0 && hid < REALMRUN_FRONTEND_HERO_POOL &&
        fs->hero_sides[hid] == side) {
        fs->hero_pool[hid] = fs->side_heroes[side];
        memcpy(fs->hero_item_icons[hid], fs->side_hero_item_icons[side],
               sizeof(fs->hero_item_icons[hid]));
    }
}

static void init_synthetic_hero_class(realmrun_hero *h)
{
    realmrun_hero_set_synthetic_class(h);
    h->ap = h->starting_ap;
    h->ap_granted_level = 1;
}

static int free_hire_slot(const realmrun_frontend_session *fs, int side)
{
    int base = (side - 1) * REALMRUN_FRONTEND_HEROES_PER_SIDE;
    for (int k = 0; k < REALMRUN_FRONTEND_HEROES_PER_SIDE; k++) {
        int hid = base + k;
        if (hid < REALMRUN_FRONTEND_HERO_POOL && fs->hero_sides[hid] == 0)
            return hid;
    }
    return -1;
}

static void reveal_hero_spawn(realmrun_game *g, int side, unsigned x, unsigned y,
                              int stack_index, const realmrun_her *rec)
{
    const realmrun_stack *placed_stack = realmrun_stack_at_const(&g->stacks, stack_index);
    unsigned land_sight = realmrun_game_sight_for(g, REALMRUN_MOVE_LAND);
    int bs = realmrun_her_base_sight(rec);
    unsigned sight = placed_stack ? realmrun_game_stack_sight(g, placed_stack)
                                  : (bs >= 2 && bs <= 8 ? (unsigned)bs : land_sight);
    realmrun_fog_reveal(&g->fog, side, x, y, sight > 0 ? sight : land_sight);
}

static int spawn_hired_hero_for_side(realmrun_frontend_session *fs, int side,
                                     int her_index, int female,
                                     const char *hero_name, int ally_count)
{
    if (!fs || side < 1 || side >= REALMRUN_GAME_MAX_SIDES)
        return -1;
    realmrun_game *g = &fs->session.game;
    unsigned sx = 0, sy = 0;
    if (!find_side_spawn_tile(g, side, &sx, &sy))
        return -1;

    int hid = free_hire_slot(fs, side);
    if (hid < 0)
        return -1;

    realmrun_hero *h = &fs->hero_pool[hid];
    realmrun_hero_init(h, hero_name && hero_name[0] ? hero_name : "Hero");
    const realmrun_her *rec = NULL;
    if (fs->gamedata && her_index >= 0 &&
        (size_t)her_index < fs->gamedata->her_count) {
        rec = &fs->gamedata->hers[her_index];
        if (realmrun_hero_bind_her_index(h, fs->gamedata->hers,
                                         fs->gamedata->her_count,
                                         her_index) == REALMRUN_OK &&
            hero_name && hero_name[0]) {
            snprintf(h->name, sizeof(h->name), "%s", hero_name);
        }
    } else {
        /* Clean-room synthetic fallback class table when no .HER gamedata is loaded */
        init_synthetic_hero_class(h);
    }
    memset(fs->hero_item_icons[hid], 0, sizeof(fs->hero_item_icons[hid]));
    fs->hero_sides[hid] = side;
    fs->hero_female[hid] = (uint8_t)(female ? 1u : 0u);
    int bmove = realmrun_her_base_move(rec);
    uint16_t hmove = (bmove > 0 && bmove <= 255) ? (uint16_t)bmove : 16u;
    fs->hero_moves[hid] = (int)hmove;
    fs->hero_last_x[hid] = (uint16_t)sx;
    fs->hero_last_y[hid] = (uint16_t)sy;
    fs->hero_blessed_mask[hid] = 0u;

    realmrun_unit hu = { hmove, hmove,
                         (uint8_t)(REALMRUN_GAME_HERO_KIND_BASE + (unsigned)hid),
                         0u, 0u, 0u, 0u, 0u };
    int stack_index = place_unit_for_side(g, side, sx, sy, REALMRUN_MOVE_LAND, hu);
    if (stack_index < 0) {
        fs->hero_sides[hid] = 0;
        realmrun_hero_init(h, "");
        return -1;
    }

    for (int a = 0; a < ally_count; a++) {
        uint16_t amove = 12u;
        uint8_t akind = pick_ally_arm_kind(fs, side, &amove);
        realmrun_unit au = { amove, amove, akind, 0u, 0u, 0u, 0, 0 };
        (void)place_unit_for_side(g, side, sx, sy, REALMRUN_MOVE_LAND, au);
    }

    reveal_hero_spawn(g, side, sx, sy, stack_index, rec);
    realmrun_session_sync_allied_fog(&fs->session);
    if (fs->side_active_hero[side] < 0 ||
        fs->hero_sides[fs->side_active_hero[side]] != side) {
        fs->side_active_hero[side] = hid;
    }
    sync_side_mirror_from_active(fs, side);
    return hid;
}

static int ini_side_to_game_side(const realmrun_game *g,
                                 const realmrun_seats *seats,
                                 uint16_t raw_side)
{
    if (raw_side == 8u)
        return REALMRUN_SIDE_NEUTRAL;
    if (seats) {
        for (int gs = 1; gs < g->side_count && gs < seats->side_count; gs++) {
            if (g->sides[gs].active && seats->sides[gs].colour == (int)raw_side)
                return gs;
        }
        if (seats->setup_ai_levels && raw_side < REALMRUN_SIDES_COUNT)
            return -1;
    }
    int norm = realmrun_ini_normalize_side(raw_side);
    if (norm == REALMRUN_SIDE_NEUTRAL)
        return REALMRUN_SIDE_NEUTRAL;
    if (norm >= 1 && norm < g->side_count && g->sides[norm].active)
        return norm;
    return -1;
}

static int find_arm_index_by_ini_tag(const realmrun_frontend_session *fs,
                                     const char *tag)
{
    if (!fs || !fs->gamedata || !tag || !tag[0])
        return -1;
    for (size_t k = 0; k < fs->gamedata->arm_count &&
                       k < REALMRUN_GAME_HERO_KIND_BASE; k++) {
        if (ascii_ieq(fs->gamedata->arm_stems[k], tag) ||
            ascii_ieq(fs->gamedata->arms[k].id, tag) ||
            ascii_ieq(fs->gamedata->arms[k].name, tag)) {
            return (int)k;
        }
    }
    return -1;
}

static int resolve_item_by_ini_tag(const realmrun_frontend_session *fs,
                                   const char *tag, realmrun_item *out,
                                   uint8_t *out_icon)
{
    memset(out, 0, sizeof(*out));
    *out_icon = 10u;
    if (fs->gamedata && fs->gamedata->itm_count > 0 && tag && tag[0]) {
        for (size_t k = 0; k < fs->gamedata->itm_count; k++) {
            if (ascii_ieq(fs->gamedata->itm_stems[k], tag) ||
                ascii_ieq(fs->gamedata->itms[k].id, tag) ||
                ascii_ieq(fs->gamedata->itms[k].name, tag)) {
                const realmrun_itm *rec = &fs->gamedata->itms[k];
                if (realmrun_item_from_itm(rec, out) == REALMRUN_OK) {
                    (void)realmrun_item_bind_itm(out, rec, (int)k);
                    *out_icon = realmrun_itm_icon_index(rec);
                    return 1;
                }
            }
        }
    }
    if (tag && tag[0]) {
        snprintf(out->name, sizeof(out->name), "%s", tag);
        snprintf(out->id, sizeof(out->id), "%s", tag);
        out->occupied = 1;
        out->itm_index = -1;
        out->value = 300;
        out->combat_bonus = 1;
        return 1;
    }
    return 0;
}

static int hero_name_taken(const realmrun_frontend_session *fs, const char *name)
{
    if (!fs || !name || !name[0]) return 0;
    for (int hid = 0; hid < REALMRUN_FRONTEND_HERO_POOL; hid++) {
        if (fs->hero_sides[hid] > 0 &&
            realmrun_ini_str_ieq(fs->hero_pool[hid].name, name))
            return 1;
    }
    return 0;
}

static void init_scn_ini_armies_and_heroes(realmrun_frontend_session *fs,
                                           const realmrun_seats *seats)
{
    if (!fs || !fs->scn) return;
    realmrun_game *g = &fs->session.game;

    /* 1. ARMY.INI starting stacks */
    size_t alen = 0;
    const uint8_t *abuf = realmrun_scenario_blob(fs->scn, REALMRUN_SCN_ARMY_INI, &alen);
    realmrun_ini_army_table atbl;
    if (abuf && realmrun_ini_armies_parse(abuf, alen, &atbl) == REALMRUN_OK) {
        for (uint16_t i = 0; i < atbl.count; i++) {
            realmrun_ini_army a;
            if (realmrun_ini_armies_get(&atbl, i, &a) != REALMRUN_OK)
                continue;
            if (a.chance == 0u ||
                (a.chance < 100u &&
                 realmrun_rng_uniform(&g->rng, 1, 100) > (long)a.chance))
                continue;
            if (!realmrun_map_in_map(g->map, a.x, a.y))
                continue;
            int gside = ini_side_to_game_side(g, seats, a.side);
            if (gside < 0) continue;

            int aidx = find_arm_index_by_ini_tag(fs, a.tag);
            realmrun_unit_spec sp;
            realmrun_game_unit_spec(g, a.tag, aidx >= 0 ? aidx : 0, &sp);
            uint16_t mv = sp.move_max > 0 ? sp.move_max : 12u;
            uint8_t kind = (aidx >= 0 && (unsigned)aidx < REALMRUN_GAME_HERO_KIND_BASE)
                               ? (uint8_t)aidx
                               : 0u;
            unsigned cnt = a.count > 0 ? a.count : 1u;
            for (unsigned c = 0; c < cnt; c++) {
                realmrun_unit u = { mv, mv, kind, 0u, 0u, 0u, 0, 0 };
                (void)place_unit_for_side(g, gside, a.x, a.y,
                                          (realmrun_move_type)sp.move_type, u);
            }
            if (gside >= 1) {
                realmrun_fog_reveal(&g->fog, gside, a.x, a.y,
                                    realmrun_game_sight_for(g, sp.move_type));
            }
        }
    }

    /* 2. HERO.INI starting heroes */
    size_t hlen = 0;
    const uint8_t *hbuf = realmrun_scenario_blob(fs->scn, REALMRUN_SCN_HERO_INI, &hlen);
    realmrun_ini_hero_table htbl;
    if (hbuf && realmrun_ini_heroes_parse(hbuf, hlen, &htbl) == REALMRUN_OK) {
        for (uint16_t i = 0; i < htbl.count; i++) {
            realmrun_ini_hero eh;
            if (realmrun_ini_heroes_get(&htbl, i, &eh) != REALMRUN_OK)
                continue;
            if (eh.chance == 0u ||
                (eh.chance < 100u &&
                 realmrun_rng_uniform(&g->rng, 1, 100) > (long)eh.chance))
                continue;
            int gside = ini_side_to_game_side(g, seats, eh.side);
            if (gside < 1 || gside >= REALMRUN_GAME_MAX_SIDES)
                continue;

            int base_slot = (gside - 1) * REALMRUN_FRONTEND_HEROES_PER_SIDE;
            int hid = -1;
            for (int k = 0; k < REALMRUN_FRONTEND_HEROES_PER_SIDE; k++) {
                int cand = base_slot + k;
                if (cand >= 0 && cand < REALMRUN_FRONTEND_HERO_POOL &&
                    fs->hero_sides[cand] == 0) {
                    hid = cand;
                    break;
                }
            }
            if (hid < 0) continue;

            unsigned hx = eh.x, hy = eh.y;
            if (!realmrun_map_in_map(g->map, hx, hy) ||
                (!find_side_spawn_tile(g, gside, NULL, NULL) && hx == 0 && hy == 0)) {
                if (!find_side_spawn_tile(g, gside, &hx, &hy))
                    continue;
            }
            if (hx == 0 && hy == 0 && !find_side_spawn_tile(g, gside, &hx, &hy))
                continue;

            realmrun_hero *h = &fs->hero_pool[hid];
            realmrun_hero_init(h, eh.name[0] ? eh.name : "Hero");
            const realmrun_her *rec = NULL;
            if (fs->gamedata && fs->gamedata->her_count > 0) {
                int her_idx = (int)(eh.class_hint % fs->gamedata->her_count);
                rec = &fs->gamedata->hers[her_idx];
                if (realmrun_hero_bind_her_index(h, fs->gamedata->hers,
                                                 fs->gamedata->her_count,
                                                 her_idx) == REALMRUN_OK &&
                    eh.name[0]) {
                    snprintf(h->name, sizeof(h->name), "%s", eh.name);
                }
            } else {
                init_synthetic_hero_class(h);
            }
            int lvl = (int)(eh.level > 0 ? eh.level : 1);
            if (lvl > REALMRUN_HERO_MAX_LEVEL) lvl = REALMRUN_HERO_MAX_LEVEL;
            h->xp = (long)eh.xp;
            if (h->has_class) {
                int ap = (int)h->starting_ap;
                for (int l = 2; l <= lvl; l++)
                    ap += (int)realmrun_hero_ap_grant_for_level(h, l);
                h->level = lvl;
                h->ap = ap;
                h->ap_granted_level = lvl;
            } else {
                h->level = lvl;
            }
            for (int sp = 0; sp < REALMRUN_INI_HERO_SPELLS; sp++) {
                if (!eh.spells[sp][0]) continue;
                if (h->spell_count >= REALMRUN_HERO_MAX_SPELLS) break;
                if (!realmrun_hero_knows_spell(h, eh.spells[sp])) {
                    snprintf(h->spellbook[h->spell_count],
                             sizeof(h->spellbook[h->spell_count]),
                             "%.*s", REALMRUN_EFFECT_REF_LEN, eh.spells[sp]);
                    h->spell_count++;
                }
            }

            memset(fs->hero_item_icons[hid], 0, sizeof(fs->hero_item_icons[hid]));
            fs->hero_sides[hid] = gside;
            fs->hero_female[hid] = 0u;
            int bmove = realmrun_her_base_move(rec);
            uint16_t hmove = (bmove > 0 && bmove <= 255) ? (uint16_t)bmove : 16u;
            fs->hero_moves[hid] = (int)hmove;
            fs->hero_last_x[hid] = (uint16_t)hx;
            fs->hero_last_y[hid] = (uint16_t)hy;
            fs->hero_blessed_mask[hid] = 0u;

            realmrun_unit hu = { hmove, hmove,
                                 (uint8_t)(REALMRUN_GAME_HERO_KIND_BASE + (unsigned)hid),
                                 0u, 0u, 0u, 0, 0 };
            int stack_index = place_unit_for_side(g, gside, hx, hy, REALMRUN_MOVE_LAND, hu);
            if (stack_index < 0) {
                fs->hero_sides[hid] = 0;
                realmrun_hero_init(h, "");
                continue;
            }
            reveal_hero_spawn(g, gside, hx, hy, stack_index, rec);
            if (fs->side_active_hero[gside] < 0 ||
                fs->hero_sides[fs->side_active_hero[gside]] != gside) {
                fs->side_active_hero[gside] = hid;
            }
            sync_side_mirror_from_active(fs, gside);
        }
    }
}

static void init_scn_ini_items(realmrun_frontend_session *fs)
{
    if (!fs || !fs->scn) return;
    realmrun_game *g = &fs->session.game;
    size_t ilen = 0;
    const uint8_t *ibuf = realmrun_scenario_blob(fs->scn, REALMRUN_SCN_ITEM_INI, &ilen);
    realmrun_ini_item_table itbl;
    if (!ibuf || realmrun_ini_items_parse(ibuf, ilen, &itbl) != REALMRUN_OK)
        return;

    const realmrun_placement_table *ruins = realmrun_scenario_ruins(fs->scn);

    for (uint16_t i = 0; i < itbl.count; i++) {
        realmrun_ini_item ei;
        if (realmrun_ini_items_get(&itbl, i, &ei) != REALMRUN_OK)
            continue;
        if (ei.chance == 0u ||
            (ei.chance < 100u &&
             realmrun_rng_uniform(&g->rng, 1, 100) > (long)ei.chance))
            continue;
        realmrun_item it;
        uint8_t icon = 10u;
        if (!resolve_item_by_ini_tag(fs, ei.tag, &it, &icon))
            continue;

        if (ei.flag == 0u) {
            if (realmrun_map_in_map(g->map, ei.x, ei.y)) {
                for (int k = 0; k < REALMRUN_FRONTEND_MAX_GROUND_ITEMS; k++) {
                    if (!fs->ground_items[k].used) {
                        fs->ground_items[k].used = 1;
                        fs->ground_items[k].x = ei.x;
                        fs->ground_items[k].y = ei.y;
                        fs->ground_items[k].icon_idx = (uint8_t)(icon % 32u);
                        fs->ground_items[k].item = it;
                        fs->ground_items[k].item.occupied = 1;
                        break;
                    }
                }
            }
        } else if (ei.flag == 1u) {
            for (int hid = 0; hid < REALMRUN_FRONTEND_HERO_POOL; hid++) {
                if (fs->hero_sides[hid] <= 0) continue;
                if (realmrun_ini_str_ieq(fs->hero_pool[hid].name, ei.holder)) {
                    int slot = -1;
                    if (realmrun_item_equip(&fs->hero_pool[hid].items, &it, &slot) == REALMRUN_OK &&
                        slot >= 0 && slot < REALMRUN_ITEM_SLOTS) {
                        fs->hero_item_icons[hid][slot] = icon;
                        sync_side_mirror_from_active(fs, fs->hero_sides[hid]);
                    }
                    break;
                }
            }
        } else if ((ei.flag & 0x0100u) != 0u && ruins) {
            int match_ruin = -1;
            for (size_t ri = 0; ri < ruins->count; ri++) {
                realmrun_placement rp;
                if (realmrun_placement_get(ruins, ri, &rp) == REALMRUN_OK &&
                    realmrun_ini_str_ieq(rp.name, ei.holder)) {
                    match_ruin = (int)ri;
                    break;
                }
            }
            if (match_ruin >= 0) {
                for (int k = 0; k < REALMRUN_FRONTEND_MAX_RUIN_ITEMS; k++) {
                    if (!fs->ruin_items[k].used) {
                        fs->ruin_items[k].used = 1;
                        fs->ruin_items[k].ruin_index = match_ruin;
                        fs->ruin_items[k].icon_idx = icon;
                        fs->ruin_items[k].item = it;
                        break;
                    }
                }
            }
        }
    }
}

static void init_side_heroes(realmrun_frontend_session *fs,
                             const realmrun_seats *seats,
                             int is_loaded_save)
{
    if (!fs) return;
    const realmrun_sides *sides = fs->scn ? realmrun_scenario_sides(fs->scn) : NULL;
    for (int s = 0; s < REALMRUN_GAME_MAX_SIDES; s++) {
        fs->side_active_hero[s] = -1;
        fs->side_paid_hires[s] = 0;
        realmrun_hero_init(&fs->side_heroes[s], s == 0 ? "Guardian" : "Commander");
        if (s == 0) continue;
        int scn_slot = s - 1;
        if (seats && s < seats->side_count &&
            seats->sides[s].colour >= 0 && seats->sides[s].colour < 8) {
            scn_slot = seats->sides[s].colour;
        }
        realmrun_side_record rec;
        int have_rec = (sides && scn_slot >= 0 && scn_slot < 8 &&
                        realmrun_sides_get(sides, scn_slot, &rec) == REALMRUN_OK);
        if (fs->gamedata && fs->gamedata->her_count > 0) {
            size_t hidx = (size_t)(s - 1) % fs->gamedata->her_count;
            if (have_rec && rec.hero_tags[0][0]) {
                for (size_t k = 0; k < fs->gamedata->her_count; k++) {
                    if (ascii_ieq(fs->gamedata->her_stems[k], rec.hero_tags[0])) {
                        hidx = k;
                        break;
                    }
                }
            }
            if (realmrun_hero_from_her(&fs->gamedata->hers[hidx],
                                       &fs->side_heroes[s]) == REALMRUN_OK) {
                fs->side_heroes[s].her_index = (int)hidx;
            }
        }
        if (have_rec && rec.leader_title[0]) {
            snprintf(fs->side_heroes[s].name, sizeof(fs->side_heroes[s].name),
                     "%.32s", rec.leader_title);
        }
    }

    if (is_loaded_save) {
        const realmrun_game *g = &fs->session.game;
        uint8_t alive[REALMRUN_FRONTEND_HERO_POOL] = {0};
        for (int si = 0; g->heroes && si < REALMRUN_STACK_POOL; si++) {
            const realmrun_stack *st = realmrun_stack_at_const(&g->stacks, si);
            if (!st || st->side < 1 || st->side >= REALMRUN_GAME_MAX_SIDES)
                continue;
            for (int u = 0; u < st->count; u++) {
                uint8_t k = st->units[u].kind;
                if (k < REALMRUN_GAME_HERO_KIND_BASE) continue;
                int hid = (int)(k - REALMRUN_GAME_HERO_KIND_BASE);
                if (hid >= 0 && hid < REALMRUN_FRONTEND_HERO_POOL) {
                    alive[hid] = 1;
                    fs->hero_sides[hid] = st->side;
                    fs->hero_moves[hid] = st->units[u].move_max ? (int)st->units[u].move_max : 16;
                    fs->hero_last_x[hid] = st->x;
                    fs->hero_last_y[hid] = st->y;
                    if (fs->side_active_hero[st->side] < 0)
                        fs->side_active_hero[st->side] = hid;
                }
            }
        }
        for (int hid = 0; hid < REALMRUN_FRONTEND_HERO_POOL; hid++) {
            if (alive[hid]) continue;
            fs->hero_sides[hid] = 0;
            fs->hero_moves[hid] = 16;
            realmrun_hero_init(&fs->hero_pool[hid], "");
            fs->hero_last_x[hid] = 0;
            fs->hero_last_y[hid] = 0;
        }
        for (int s = 1; s < REALMRUN_GAME_MAX_SIDES; s++)
            sync_side_mirror_from_active(fs, s);
        return;
    }

    /* Fresh game with loaded .HER records: spawn Turn-1 InitialHeroes at each
     * active side's capital when InitialHeroes=On (default On). */
    if (fs->gamedata && fs->gamedata->her_count > 0) {
        const realmrun_rules *rules = fs->session.game.rules;
        int init_on = 1;
        if (rules && rules->heroes.initialheroes.status == REALMRUN_RULE_OK)
            init_on = rules->heroes.initialheroes.v.onoff;
        int first_allies = 0;
        if (rules && rules->allies.firstheroallies.status == REALMRUN_RULE_OK &&
            rules->allies.firstheroallies.v.onoff) {
            first_allies = 1;
        }
        if (init_on) {
            for (int s = 1; s < fs->session.game.side_count &&
                            s < REALMRUN_GAME_MAX_SIDES; s++) {
                if (!fs->session.game.sides[s].active) continue;
                if (realmrun_frontend_side_hero_count(fs, s) > 0) continue;
                int hidx = fs->side_heroes[s].her_index;
                if (hidx < 0 || (size_t)hidx >= fs->gamedata->her_count)
                    hidx = (int)((size_t)(s - 1) % fs->gamedata->her_count);
                int fem = ((s & 1) == 0) ? 1 : 0;
                char hname[REALMRUN_HERO_NAME + 1];
                for (int attempt = 0; attempt < 16; attempt++) {
                    roll_hero_name(fs->hero_names, &fs->hero_rng, fem,
                                   s + attempt * 7, hname, sizeof(hname));
                    if (!hero_name_taken(fs, hname)) break;
                }
                (void)spawn_hired_hero_for_side(fs, s, hidx, fem, hname,
                                                first_allies);
            }
        }
    }
}

realmrun_err realmrun_frontend_session_open(realmrun_frontend_session *fs,
                                            const realmrun_frontend_opts *opts)
{
    if (!fs || !opts || !opts->scenario_dir) return REALMRUN_E_INVALID;
    memset(fs, 0, sizeof(*fs));
    fs->loaded_from_save = (opts->load_path != NULL && opts->load_path[0] != '\0');
    fs->pending_levelup_hero = -1;
    realmrun_rng_seed(&fs->hero_rng,
                      (opts->seed ? opts->seed : 1ULL) ^ 0x4845524F5733ULL);
    for (int i = 0; i < REALMRUN_FRONTEND_HERO_POOL; i++) {
        realmrun_hero_init(&fs->hero_pool[i], "");
        fs->hero_moves[i] = 16;
    }
    for (int s = 0; s < REALMRUN_GAME_MAX_SIDES; s++)
        fs->side_active_hero[s] = -1;

    if (opts->ai_difficulty != 0 &&
        realmrun_frontend_session_validate_ai_difficulty(opts->ai_difficulty) != REALMRUN_OK) {
        return REALMRUN_E_INVALID;
    }

    int explicit_ai_mask = (opts->have_ai_mask || opts->ai_mask != 0);
    if (explicit_ai_mask) {
        if (opts->ai_mask & 1u)
            return REALMRUN_E_INVALID;
        unsigned max_mask = (1u << (unsigned)REALMRUN_GAME_MAX_SIDES) - 1u;
        if (opts->ai_mask & ~max_mask)
            return REALMRUN_E_INVALID;
    }

    realmrun_err e = realmrun_scenario_open(&fs->scn, opts->scenario_dir);
    if (e != REALMRUN_OK) { fs->scn = NULL; return e; }

    const char *name = opts->scenario_dir;
    const char *end = name + strlen(name);
    while (end > name && (end[-1] == '/' || end[-1] == '\\')) end--;
    const char *base = end;
    while (base > name && base[-1] != '/' && base[-1] != '\\') base--;
    size_t name_len = (size_t)(end - base);
    if (name_len >= sizeof fs->scenario_name)
        name_len = sizeof fs->scenario_name - 1;
    memcpy(fs->scenario_name, base, name_len);
    fs->scenario_name[name_len] = '\0';

    /* cfg.codepatch borrows fs->codepatch (FORMATS defaults unless overridden
     * by opts->codepatch or restored from a save) so the same storage backs
     * both the init and the load-restore paths and outlives the borrowing
     * session. cfg.lookup NULL => neutral placeholder production. */
    memset(&fs->cfg, 0, sizeof(fs->cfg));
    if (opts->codepatch && !opts->load_path)
        fs->codepatch = *opts->codepatch;
    else
        realmrun_codepatch_defaults(&fs->codepatch);
    fs->cfg.seed           = opts->seed;
    fs->cfg.start_treasury = opts->start_treasury;
    fs->cfg.victory_cond   = opts->victory_cond; /* P1-VICTORY: cfg->victory stays NULL */
    fs->cfg.codepatch      = &fs->codepatch;

    /* Game-data attach (T-M5-05 audit item 2): load the user's own record
     * tables + rules over a VFS on data_dir and attach them to the game
     * config (F-11/F-12/F-05/F-06/F-07/F-20 become live), including on
     * load_path so RRHR hero/item records re-bind cleanly. */
    if (opts->data_dir || opts->overlay_dir) {
        const char *vfs_base = (opts->data_dir && *opts->data_dir) ? opts->data_dir : opts->overlay_dir;
        const char *vfs_ovl = (opts->data_dir && *opts->data_dir && opts->overlay_dir && *opts->overlay_dir) ? opts->overlay_dir : NULL;
        if (realmrun_vfs_open(&fs->data_vfs, vfs_base, vfs_ovl, NULL) ==
            REALMRUN_OK) {
            fs->gamedata = malloc(sizeof(*fs->gamedata));
            if (fs->gamedata) {
                (void)realmrun_gamedata_load(fs->gamedata, fs->data_vfs,
                                             opts->rules_name);
            }
            load_hero_names(fs);
        }
    }
    realmrun_gamedata_cfg(fs->gamedata, &fs->cfg, &fs->codepatch);
    size_t tlen = 0;
    const uint8_t *tbytes = realmrun_scenario_blob(fs->scn, REALMRUN_SCN_TERRAIN, &tlen);
    size_t clamped_len = tlen <= REALMRUN_TERRAIN_SIZE ? tlen : REALMRUN_TERRAIN_SIZE;
    realmrun_move_cost_table tmct;
    if (tbytes && tlen > 0 && realmrun_move_cost_table_from_terrain(&tmct, tbytes, clamped_len)) {
        fs->cfg.terrain_blob = tbytes;
        fs->cfg.terrain_len = clamped_len;
    }
    if (fs->gamedata && fs->gamedata->her_count > 0) {
        fs->cfg.heroes     = fs->hero_pool;
        fs->cfg.hero_count = REALMRUN_FRONTEND_HERO_POOL;
        fs->cfg.hero_sides = fs->hero_sides;
        fs->cfg.hero_moves = fs->hero_moves;
    }

    int loaded_has_seats = 0;
    int fe_restored = 0; /* section 9 applied: saved options win over opts */
    unsigned setup_ai_mask = 0;
    int used_newgame_setup = 0;
    realmrun_seats temp_seats = {0};
    const realmrun_map *map = realmrun_scenario_map(fs->scn);
    if (opts->load_path) {
        if (opts->seats)
            realmrun_session_attach_seats(&fs->session, opts->seats);
        uint8_t *blob = NULL;
        size_t len = 0;
        e = read_capped_file(opts->load_path, REALMRUN_FRONTEND_LOAD_MAX, &blob, &len);
        if (e == REALMRUN_OK) {
            /* Validate section 9 (frontend runtime state) BEFORE the load:
             * the session load commits caller-owned state (attached seats,
             * campaign progress), so a malformed blob must be rejected while
             * every destination is still untouched. */
            const uint8_t *fe_span = NULL;
            size_t fe_span_len = 0;
            if (save_blob_section_span(blob, len, REALMRUN_SAVEGAME_SEC_FRONTEND,
                                       &fe_span, &fe_span_len)) {
                e = frontend_blob_validate(fe_span, fe_span_len);
            } else {
                fe_span_len = 0; /* absent (or the load reports the real error) */
            }
            if (e == REALMRUN_OK) {
                uint8_t *fe = malloc(fe_span_len ? REALMRUN_SAVEGAME_MAX_FRONTEND
                                                 : 1);
                if (!fe) {
                    free(blob);
                    realmrun_scenario_close(fs->scn);
                    free(fs->hero_names);
                    free(fs->gamedata);
                    if (fs->data_vfs) realmrun_vfs_close(fs->data_vfs);
                    memset(fs, 0, sizeof(*fs));
                    return REALMRUN_E_NOMEM;
                }
                size_t fe_len = 0;
                int has_fe = 0;
                e = realmrun_session_load_with_frontend(&fs->session, blob, len,
                                                        map, &fs->cfg,
                                                        &fs->codepatch, fe,
                                                        REALMRUN_SAVEGAME_MAX_FRONTEND,
                                                        &fe_len, &has_fe);
                realmrun_frontend_session_invalidate_terrain(fs);
                if (e == REALMRUN_OK && has_fe) {
                    frontend_blob_apply(fs, fe, fe_len); /* pre-validated */
                    fe_restored = 1;
                }
                free(fe);
            }
            if (e == REALMRUN_OK)
                loaded_has_seats = save_blob_has_seats_section(blob, len);
        }
        free(blob);
    } else if (opts->setup) {
        realmrun_seats_init(&temp_seats, REALMRUN_SIDES_COUNT);
        realmrun_seats *init_seats = opts->seats ? opts->seats : &temp_seats;
        e = realmrun_session_init_newgame(&fs->session, fs->scn, &fs->cfg,
                                          opts->setup, init_seats,
                                          &setup_ai_mask);
        if (e == REALMRUN_OK) {
            used_newgame_setup = 1;
            fs->has_setup_ai_levels = 1;
            for (int gs = 1; gs < REALMRUN_GAME_MAX_SIDES &&
                             gs < init_seats->side_count; gs++) {
                if (init_seats->sides[gs].type == REALMRUN_SIDE_AI)
                    fs->ai_levels[gs] = (uint8_t)init_seats->sides[gs].ai_level;
            }
            if (!opts->seats)
                realmrun_session_attach_seats(&fs->session, NULL);
            if (fs->session.game.current >= 1 &&
                fs->session.game.current < fs->session.game.side_count) {
                realmrun_game_begin_turn(&fs->session.game);
            }
        }
    } else {
        e = realmrun_session_init(&fs->session, fs->scn, &fs->cfg);
        if (e == REALMRUN_OK &&
            fs->session.game.current >= 1 &&
            fs->session.game.current < fs->session.game.side_count) {
            realmrun_game_begin_turn(&fs->session.game);
        }
    }
    if (e != REALMRUN_OK) {
        /* A failed frontend-blob decode can arrive here with the session
         * already committed (the container load itself succeeded), so free it
         * explicitly; on the earlier failure paths the session is still the
         * zeroed pre-load state and the free is a safe no-op. */
        realmrun_session_free(&fs->session);
        realmrun_scenario_close(fs->scn);
        free(fs->hero_names);
        free(fs->gamedata);
        if (fs->data_vfs) realmrun_vfs_close(fs->data_vfs);
        memset(fs, 0, sizeof(*fs));
        return e;
    }

    if (used_newgame_setup) {
        fs->ai_mask = setup_ai_mask;
        fs->have_ai_mask = 1;
    } else if (explicit_ai_mask) {
        unsigned max_mask = (1u << (unsigned)fs->session.game.side_count) - 1u;
        if (opts->ai_mask & ~max_mask) {
            realmrun_session_free(&fs->session);
            realmrun_scenario_close(fs->scn);
            free(fs->hero_names);
            free(fs->gamedata);
            if (fs->data_vfs) realmrun_vfs_close(fs->data_vfs);
            memset(fs, 0, sizeof(*fs));
            return REALMRUN_E_INVALID;
        }
        fs->ai_mask = opts->ai_mask;
        fs->have_ai_mask = opts->seats ? 1 : opts->have_ai_mask;
    } else {
        fs->ai_mask = 0xFEu; /* 0 => all players */
        fs->have_ai_mask = 0;
    }
    fs->ai_difficulty = opts->ai_difficulty;
    if (!fe_restored) {
        /* No section 9 in the save (or a fresh game): the caller's scenario
         * options apply. With a restored blob the decoded values win. */
        fs->hidden_map = opts->hidden_map ? 1 : 0;
        fs->opt_diplomacy_off = opts->opt_diplomacy_off ? 1 : 0;
        fs->opt_quests_off = opts->opt_quests_off ? 1 : 0;
    }
    const realmrun_seats *ini_seats =
        opts->seats ? opts->seats : (used_newgame_setup ? &temp_seats : NULL);
    if (!opts->load_path)
        init_scn_ini_armies_and_heroes(fs, ini_seats);
    init_side_heroes(fs, ini_seats, opts->load_path != NULL);
    if (!opts->load_path) {
        init_scn_ini_items(fs);
        realmrun_game_refresh_side_derived(&fs->session.game);
        realmrun_history_record(&fs->session.history, &fs->session.game);
        realmrun_game *g = &fs->session.game;
        int cur = g->current;
        if (cur >= 1 && cur < g->side_count && g->sides[cur].active) {
            for (int ci = 0; ci < g->cities.count; ci++) {
                if (g->cities.cities[ci].side == cur) {
                    realmrun_fog_reveal(&g->fog, cur, g->cities.cities[ci].x,
                                        g->cities.cities[ci].y,
                                        realmrun_game_city_sight(g));
                }
            }
            for (int si = 0; si < REALMRUN_STACK_POOL; si++) {
                const realmrun_stack *st = realmrun_stack_at_const(&g->stacks, si);
                if (st && st->side == cur) {
                    realmrun_fog_reveal(&g->fog, cur, st->x, st->y,
                                        realmrun_game_stack_sight(g, st));
                }
            }
        }
    }

    /* P2-CAMPAIGN-REWARD-AI-OPEN: land the caller's campaign carry-over onto
     * the fresh game AFTER init_side_heroes (which spawns the named Turn-1
     * InitialHeroes into the game's hero pool — carry_apply matches heroes
     * by name and would find only nameless pool slots before it) and BEFORE
     * build_scene and the automatic opening AI turns in the used_newgame_setup
     * branch below (bonus layer, treasury and heroes must already be in place
     * when the AI moves). Skipped on load_path: a loaded save already carries
     * its applied layer (RRGS v8), a second apply would double-grant rewards
     * + movement. */
    if (opts->campaign_carry && !opts->load_path)
        realmrun_campaign_carry_apply(&fs->session.game, opts->campaign_carry);

    build_scene(fs);
    alloc_ai_scratch(fs);
    unsigned def_tile = fs->sprites ? FRONTEND_SPRITE_TILE : FRONTEND_DEFAULT_TILE;
    realmrun_map_view_init(&fs->view, 1, 1,
                           opts->tile_px ? opts->tile_px : def_tile);
    fs->victory_shown_seq = fs->session.game.conquest_seq; /* nothing pending (F-08) */
    fs->opened = 1;
    if (used_newgame_setup) {
        if (opts->seats)
            frontend_sync_ai_mask_from_seats(fs, opts->seats);
        if (!opts->skip_opening_ai && frontend_has_active_human(fs) &&
            realmrun_game_winner(&fs->session.game) < 0) {
            unsigned stepped_mask = 0;
            while (fs->session.game.current >= 1 &&
                   fs->session.game.current < fs->session.game.side_count &&
                   is_side_ai(fs, fs->session.game.current) &&
                   !(stepped_mask &
                     (1u << (unsigned)fs->session.game.current))) {
                stepped_mask |= (1u << (unsigned)fs->session.game.current);
                int winner = step_ai_side(fs);
                frontend_check_defeat_ex(fs, 1);
                if (fs->defeated || winner >= 0 ||
                    fs->session.game.current < 0) {
                    if (!opts->load_path)
                        frontend_sync_visible_ruins_all_sides(fs);
                    return REALMRUN_OK;
                }
            }
        }
        if (opts->seats)
            frontend_activate_current_side(fs);
    } else if (opts->seats) {
        if (opts->load_path) {
            if (explicit_ai_mask && !loaded_has_seats)
                frontend_apply_ai_mask_to_seats(fs, opts->seats);
            else
                frontend_sync_ai_mask_from_seats(fs, opts->seats);
            if (opts->seats->defeat) {
                fs->defeated = 1;
            } else if (fs->scene.map && opts->seats->active >= 0) {
                realmrun_map_view_center_on_tile(&fs->view, fs->scene.map,
                                                 opts->seats->camera_x,
                                                 opts->seats->camera_y);
            }
        } else {
            if (explicit_ai_mask)
                frontend_apply_ai_mask_to_seats(fs, opts->seats);
            realmrun_frontend_session_attach_seats(fs, opts->seats);
        }
    }
    if (!opts->load_path)
        frontend_sync_visible_ruins_all_sides(fs);
    return REALMRUN_OK;
}

void realmrun_frontend_session_close(realmrun_frontend_session *fs)
{
    if (!fs) return;
    if (fs->opened) realmrun_session_free(&fs->session);
    if (fs->have_strat) realmrun_bmp_free(&fs->strat);
    if (fs->scn) realmrun_scenario_close(fs->scn);
    free_map_sprites(fs->sprites);
    free(fs->hero_names);
    free(fs->gamedata);
    if (fs->data_vfs) realmrun_vfs_close(fs->data_vfs);
    free(fs->scratch.buf);
    free(fs->terrain_cache);
    memset(fs, 0, sizeof(*fs));
}

static void tc_ensure_buffer(realmrun_frontend_session *fs, int view_w, int view_h)
{
    if (view_w != fs->tc_w || view_h != fs->tc_h)
        realmrun_frontend_session_invalidate_terrain(fs);
    if (view_w <= 0 || view_h <= 0 ||
        (size_t)view_w > REALMRUN_TERRAIN_CACHE_MAX / (size_t)view_h)
        return;

    size_t need = (size_t)view_w * (size_t)view_h;
    if (need > fs->terrain_cache_cap) {
        uint8_t *buf = realloc(fs->terrain_cache, need);
        if (!buf) {
            realmrun_frontend_session_invalidate_terrain(fs);
            return;
        }
        fs->terrain_cache = buf;
        fs->terrain_cache_cap = need;
    }
}

void realmrun_frontend_session_invalidate_terrain(realmrun_frontend_session *fs)
{
    if (fs) fs->tc_valid = 0;
}

void realmrun_frontend_session_set_viewport(realmrun_frontend_session *fs,
                                            int view_w, int view_h)
{
    if (!fs || !fs->opened || view_w <= 0 || view_h <= 0) return;
    int was_placeholder = (fs->view.view_w == 1 && fs->view.view_h == 1);
    fs->view.view_w = view_w;
    fs->view.view_h = view_h;
    if (fs->session.seats && !fs->defeated &&
        fs->session.seats->active >= 0 && fs->scene.map &&
        (was_placeholder || realmrun_frontend_session_banner_up(fs))) {
        realmrun_map_view_center_on_tile(&fs->view, fs->scene.map,
                                         fs->session.seats->camera_x,
                                         fs->session.seats->camera_y);
    } else {
        realmrun_map_view_clamp(&fs->view, fs->scene.map);
    }
    fs->view.dirty = 1;
    realmrun_frontend_session_invalidate_terrain(fs);
    tc_ensure_buffer(fs, view_w, view_h);
}

static uint64_t tc_fnv_update(uint64_t h, const void *data, size_t n)
{
    const uint8_t *p = data;
    while (n >= 8) {
        uint64_t w;
        memcpy(&w, p, 8);
        h ^= w;
        h *= UINT64_C(1099511628211);
        p += 8;
        n -= 8;
    }
    while (n--) {
        h ^= *p++;
        h *= UINT64_C(1099511628211);
    }
    return h;
}

static uint64_t tc_scene_signature(const realmrun_map_view *v, const realmrun_map_scene *sc)
{
    const uint8_t colors[] = {
        v->bg_color, v->fallback_color, v->road_color,
        v->ruin_color, v->city_color, v->site_color
    };
    const uint8_t present[] = {
        sc->terrcol != NULL, sc->cities != NULL, sc->ruins != NULL, sc->sites != NULL,
        sc->live_cities != NULL, sc->ruin_search != NULL, sc->site_razed != NULL
    };
    const uintptr_t tables[] = {
        (uintptr_t)sc->terrcol, (uintptr_t)sc->cities,
        (uintptr_t)sc->ruins, (uintptr_t)sc->sites,
        sc->cities ? (uintptr_t)sc->cities->records : 0,
        sc->ruins ? (uintptr_t)sc->ruins->records : 0,
        sc->sites ? (uintptr_t)sc->sites->records : 0
    };
    uint64_t h = tc_fnv_update(UINT64_C(14695981039346656037), colors, sizeof(colors));
    h = tc_fnv_update(h, present, sizeof(present));
    h = tc_fnv_update(h, tables, sizeof(tables));
    h = tc_fnv_update(h, &sc->map->width, sizeof(sc->map->width));
    h = tc_fnv_update(h, &sc->map->height, sizeof(sc->map->height));
    h = tc_fnv_update(h, &sc->map->row_stride, sizeof(sc->map->row_stride));
    uintptr_t cells = (uintptr_t)sc->map->cells;
    uintptr_t terrcol_data = sc->terrcol ? (uintptr_t)sc->terrcol->data : 0;
    h = tc_fnv_update(h, &cells, sizeof(cells));
    h = tc_fnv_update(h, &terrcol_data, sizeof(terrcol_data));
    h = tc_fnv_update(h, &sc->site_razed_count, sizeof(sc->site_razed_count));
    const realmrun_placement_table *placements[] = {sc->cities, sc->ruins, sc->sites};
    for (size_t i = 0; i < sizeof(placements) / sizeof(placements[0]); ++i) {
        const realmrun_placement_table *p = placements[i];
        if (!p) continue;
        h = tc_fnv_update(h, &p->count, sizeof(p->count));
        h = tc_fnv_update(h, &p->stride, sizeof(p->stride));
        h = tc_fnv_update(h, &p->x_off, sizeof(p->x_off));
        h = tc_fnv_update(h, &p->y_off, sizeof(p->y_off));
    }
    h = tc_fnv_update(h, &sc->use_slot0, sizeof(sc->use_slot0));
    if (sc->live_cities) {
        h = tc_fnv_update(h, &sc->live_cities->count, sizeof(sc->live_cities->count));
        for (int i = 0; i < sc->live_cities->count && i < REALMRUN_CITY_POOL; i++) {
            const realmrun_city *c = &sc->live_cities->cities[i];
            h = tc_fnv_update(h, &c->x, sizeof(c->x));
            h = tc_fnv_update(h, &c->y, sizeof(c->y));
            h = tc_fnv_update(h, &c->side, sizeof(c->side));
            h = tc_fnv_update(h, &c->style, sizeof(c->style));
            h = tc_fnv_update(h, &c->level, sizeof(c->level));
            h = tc_fnv_update(h, &c->razed, sizeof(c->razed));
        }
    }
    if (sc->ruin_search)
        h = tc_fnv_update(h, sc->ruin_search->searched, sizeof(sc->ruin_search->searched));
    if (sc->site_razed && sc->site_razed_count > 0)
        h = tc_fnv_update(h, sc->site_razed, sc->site_razed_count);
    return h;
}

static void tc_blit_to_fb(const uint8_t *cache, int cw, int ch,
                          uint8_t *fb, int fb_w, int fb_h, int dst_x, int dst_y)
{
    int x0 = dst_x > 0 ? dst_x : 0;
    int y0 = dst_y > 0 ? dst_y : 0;
    int64_t x1 = (int64_t)dst_x + cw;
    int64_t y1 = (int64_t)dst_y + ch;
    if (x1 > fb_w) x1 = fb_w;
    if (y1 > fb_h) y1 = fb_h;
    if (x1 <= x0 || y1 <= y0) return;

    for (int y = y0; y < y1; y++) {
        const uint8_t *src = cache + (size_t)((int64_t)y - dst_y) * cw +
                             (size_t)((int64_t)x0 - dst_x);
        uint8_t *dst = fb + (size_t)y * fb_w + x0;
        memcpy(dst, src, (size_t)(x1 - x0));
    }
}

static void tc_scroll(realmrun_frontend_session *fs, const realmrun_map_scene *sc,
                      int vw, int vh, int dx, int dy)
{
    uint8_t *cache = fs->terrain_cache;
    int rx = dx < 0 ? -dx : 0;
    int sx = dx > 0 ? dx : 0;
    int rw = vw - rx - sx;
    int y0 = dy < 0 ? -dy : 0;
    int y1 = dy > 0 ? vh - dy : vh;

    /* Copy bottom-up when moving pixels down to preserve unread source rows. */
    int y = dy < 0 ? y1 - 1 : y0;
    int end = dy < 0 ? y0 - 1 : y1;
    int step = dy < 0 ? -1 : 1;
    for (; y != end; y += step)
        memmove(cache + (size_t)y * vw + rx,
                cache + (size_t)(y + dy) * vw + sx, (size_t)rw);

    if (dx != 0)
        realmrun_map_render_clipped(&fs->view, sc, cache, vw, vh, 0, 0,
                                    dx > 0 ? rw : 0, 0, dx > 0 ? dx : -dx, vh);
    if (dy != 0)
        realmrun_map_render_clipped(&fs->view, sc, cache, vw, vh, 0, 0,
                                    rx, dy > 0 ? y1 : 0, rw, dy > 0 ? dy : -dy);
}

void realmrun_frontend_session_render_at(realmrun_frontend_session *fs,
                                         uint8_t *fb, int fb_w, int fb_h,
                                         int dst_x, int dst_y)
{
    if (!fs || !fs->opened || !fb || fb_w <= 0 || fb_h <= 0) return;
    realmrun_map_scene sc = fs->scene;
    int hidden = realmrun_frontend_session_sprites_hidden(fs);
    if (hidden) sc.cities = NULL; /* hide tactical city sprites during hand-over */

    int vw = fs->view.view_w, vh = fs->view.view_h;
    if (!sc.map || !fs->terrain_cache || vw <= 0 || vh <= 0 ||
        (size_t)vw > fs->terrain_cache_cap / (size_t)vh) {
        realmrun_map_render(&fs->view, &sc, fb, fb_w, fb_h, dst_x, dst_y);
        return;
    }

    uint64_t sig = tc_scene_signature(&fs->view, &sc);
    if (fs->tc_valid && fs->tc_w == vw && fs->tc_h == vh &&
        fs->tc_tile_px == fs->view.tile_px &&
        fs->tc_shade_areas == fs->view.shade_areas && fs->tc_sprites_hidden == hidden &&
        fs->tc_map == sc.map && fs->tc_sprites == sc.sprites && fs->tc_scene_sig == sig) {
        long dx = fs->view.scroll_x - fs->tc_scroll_x;
        long dy = fs->view.scroll_y - fs->tc_scroll_y;
        if (fs->tc_anim_tick != fs->view.anim_tick) {
            if (dx == 0 && dy == 0 && !fs->view.dirty) {
                realmrun_rect rects[16];
                int n = realmrun_map_render_anim_bounds(&fs->view, &sc, rects, 16);
                for (int i = 0; i < n; i++)
                    realmrun_map_render_clipped(&fs->view, &sc, fs->terrain_cache,
                        vw, vh, 0, 0, rects[i].x, rects[i].y, rects[i].w, rects[i].h);
                fs->tc_anim_tick = fs->view.anim_tick;
                tc_blit_to_fb(fs->terrain_cache, vw, vh, fb, fb_w, fb_h, dst_x, dst_y);
                fs->view.dirty = 0;
                return;
            }
        } else if (dx > -vw && dx < vw && dy > -vh && dy < vh &&
            !(fs->view.dirty && dx == 0 && dy == 0)) {
            if (dx != 0 || dy != 0)
                tc_scroll(fs, &sc, vw, vh, (int)dx, (int)dy);
            fs->tc_scroll_x = fs->view.scroll_x;
            fs->tc_scroll_y = fs->view.scroll_y;
            tc_blit_to_fb(fs->terrain_cache, vw, vh, fb, fb_w, fb_h, dst_x, dst_y);
            fs->view.dirty = 0;
            return;
        }
    }

    realmrun_map_render(&fs->view, &sc, fs->terrain_cache, vw, vh, 0, 0);
    fs->tc_w = vw;
    fs->tc_h = vh;
    fs->tc_sprites_hidden = hidden;
    fs->tc_scroll_x = fs->view.scroll_x;
    fs->tc_scroll_y = fs->view.scroll_y;
    fs->tc_tile_px = fs->view.tile_px;
    fs->tc_anim_tick = fs->view.anim_tick;
    fs->tc_shade_areas = fs->view.shade_areas;
    fs->tc_scene_sig = sig;
    fs->tc_map = sc.map;
    fs->tc_sprites = sc.sprites;
    fs->tc_valid = 1;
    tc_blit_to_fb(fs->terrain_cache, vw, vh, fb, fb_w, fb_h, dst_x, dst_y);
    fs->view.dirty = 0;
}

void realmrun_frontend_session_render(realmrun_frontend_session *fs,
                                      uint8_t *fb, int fb_w, int fb_h)
{
    realmrun_frontend_session_render_at(fs, fb, fb_w, fb_h, 0, 0);
}

const uint8_t *realmrun_frontend_session_palette(const realmrun_frontend_session *fs)
{
    return fs ? fs->palette : NULL;
}

int realmrun_frontend_session_current_side(const realmrun_frontend_session *fs)
{
    if (!fs || !fs->opened) return -1;
    return fs->session.game.current;
}

int realmrun_frontend_session_side_count(const realmrun_frontend_session *fs)
{
    if (!fs || !fs->opened) return 0;
    return fs->session.game.side_count;
}

static int is_side_ai(const realmrun_frontend_session *fs, int side)
{
    if (!fs || side < 1 || side >= fs->session.game.side_count) return 0;
    if (fs->session.seats && side < fs->session.seats->side_count)
        return fs->session.seats->sides[side].type == REALMRUN_SIDE_AI;
    return (int)((fs->ai_mask >> (unsigned)side) & 1u);
}

static int frontend_turn_input_blocked(const realmrun_frontend_session *fs)
{
    return realmrun_frontend_session_is_defeated(fs) ||
           realmrun_frontend_session_is_paused(fs) ||
           realmrun_frontend_session_banner_up(fs) ||
           realmrun_frontend_session_modals_up(fs);
}

static int frontend_has_active_human(const realmrun_frontend_session *fs)
{
    const realmrun_game *g = &fs->session.game;
    for (int s = 1; s < g->side_count; s++) {
        if (g->sides[s].active && !is_side_ai(fs, s))
            return 1;
    }
    return 0;
}

static void frontend_check_defeat_ex(realmrun_frontend_session *fs, int had_human)
{
    if (!fs || !fs->opened) return;
    if (fs->session.seats) {
        if (fs->session.seats->defeat)
            fs->defeated = 1;
    } else if (had_human && !frontend_has_active_human(fs)) {
        fs->defeated = 1;
    }
}

static void frontend_check_defeat(realmrun_frontend_session *fs)
{
    frontend_check_defeat_ex(fs, 0);
}

static void frontend_activate_current_side(realmrun_frontend_session *fs)
{
    if (!fs || !fs->opened || fs->defeated || !fs->session.seats)
        return;
    realmrun_seats *m = fs->session.seats;
    const realmrun_game *g = &fs->session.game;
    if (m->defeat) {
        fs->defeated = 1;
        return;
    }
    int cur = g->current;
    if (cur < 1 || cur >= g->side_count)
        return;
    if (cur < m->side_count) {
        (void)realmrun_seats_begin_turn(m, cur);
        m->turn = (int)g->turn;
        if (m->sides[cur].type == REALMRUN_SIDE_HUMAN && fs->scene.map)
            realmrun_map_view_center_on_tile(&fs->view, fs->scene.map,
                                             m->camera_x, m->camera_y);
    }
}

typedef enum {
    FE_SITE_GOLD = 0, FE_SITE_SHRINE, FE_SITE_MANA, FE_SITE_WATCH,
    FE_SITE_STABLES, FE_SITE_LIBRARY, FE_SITE_PORTAL
} fe_site_kind;

static int fe_ci_sub(const char *hay, const char *ndl)
{
    if (!hay)
        return 0;
    for (; *hay; ++hay) {
        const char *h = hay, *n = ndl;
        while (*h && *n) {
            int a = *h, b = *n;
            if (a >= 'A' && a <= 'Z')
                a += 'a' - 'A';
            if (b >= 'A' && b <= 'Z')
                b += 'a' - 'A';
            if (a != b)
                break;
            h++;
            n++;
        }
        if (!*n)
            return 1;
    }
    return !*ndl;
}

static fe_site_kind frontend_site_kind(const realmrun_frontend_session *fs,
                                       unsigned slot, const char *rec_name,
                                       realmrun_site_type *out_gold_type)
{
    size_t mlen = 0;
    const uint8_t *misc = realmrun_scenario_blob(fs->scn, REALMRUN_SCN_MISC, &mlen);
    char stem[10] = {0};
    const size_t off = 0x56u + (size_t)slot * 9u;
    static const char *const k_def_sites[8] = {
        "port", "goldmine", "field", "shrine", "smith", "stable", "weaponsm", "e_shrine"
    };
    const char *name = (slot < 8u) ? k_def_sites[slot] : "";
    if (misc && off <= mlen && mlen - off >= 9u) {
        extract_stem9(misc, mlen, off, name, stem);
        if (*stem)
            name = stem;
    }

    if (slot == 3u || slot == 7u)
        return FE_SITE_SHRINE;
#define FE_SITE_MATCH(word) (fe_ci_sub(name, word) || fe_ci_sub(rec_name, word))
    if (FE_SITE_MATCH("portal") || FE_SITE_MATCH("gate") || FE_SITE_MATCH("tele"))
        return FE_SITE_PORTAL;
    if (FE_SITE_MATCH("mana") || FE_SITE_MATCH("crystal") || FE_SITE_MATCH("obelisk"))
        return FE_SITE_MANA;
    if (FE_SITE_MATCH("tower") || FE_SITE_MATCH("watch") || FE_SITE_MATCH("beacon"))
        return FE_SITE_WATCH;
    if (FE_SITE_MATCH("stabl") || FE_SITE_MATCH("horse") || FE_SITE_MATCH("corral"))
        return FE_SITE_STABLES;
    if (FE_SITE_MATCH("libr") || FE_SITE_MATCH("lore") || FE_SITE_MATCH("acad"))
        return FE_SITE_LIBRARY;
    if (FE_SITE_MATCH("shrine") || FE_SITE_MATCH("temple"))
        return FE_SITE_SHRINE;
    if (out_gold_type)
        *out_gold_type = FE_SITE_MATCH("mine") ? REALMRUN_SITE_MINE :
                         FE_SITE_MATCH("field") ? REALMRUN_SITE_FIELD :
                         FE_SITE_MATCH("trove") ? REALMRUN_SITE_TROVE : REALMRUN_SITE_PORT;
#undef FE_SITE_MATCH
    return FE_SITE_GOLD;
}

static void fe_add_i32_sat(int32_t *val, int64_t delta)
{
    if (delta < -(int64_t)*val)
        *val = 0;
    else if (delta > (int64_t)INT32_MAX - *val)
        *val = INT32_MAX;
    else
        *val = (int32_t)((int64_t)*val + delta);
}

static void frontend_reveal_owned_watchtowers(realmrun_frontend_session *fs, int side)
{
    const realmrun_placement_table *sites =
        fs->scn ? realmrun_scenario_sites(fs->scn) : NULL;
    for (size_t i = 0; sites && i < sites->count && i < REALMRUN_FRONTEND_MAX_SITES; ++i) {
        realmrun_placement site;
        if (fs->site_razed[i] || fs->site_owner[i] != (uint8_t)side ||
            realmrun_placement_get(sites, i, &site) != REALMRUN_OK)
            continue;
        unsigned slot = (sites->stride >= 145u && site.raw && site.raw[144] < 8u)
                            ? (unsigned)site.raw[144] : 0u;
        if (frontend_site_kind(fs, slot, site.name, NULL) == FE_SITE_WATCH)
            realmrun_fog_reveal(&fs->session.game.fog, side, site.x, site.y, 5u);
    }
}

static void frontend_sites_credit_income(realmrun_frontend_session *fs, int side)
{
    realmrun_game *g = &fs->session.game;
    const realmrun_placement_table *sites =
        fs->scn ? realmrun_scenario_sites(fs->scn) : NULL;
    for (size_t i = 0; sites && i < sites->count && i < REALMRUN_FRONTEND_MAX_SITES; ++i) {
        realmrun_placement site;
        if (fs->site_razed[i] || fs->site_owner[i] != (uint8_t)side ||
            realmrun_placement_get(sites, i, &site) != REALMRUN_OK)
            continue;
        realmrun_site_type gold_type = REALMRUN_SITE_PORT;
        unsigned slot = (sites->stride >= 145u && site.raw && site.raw[144] < 8u)
                            ? (unsigned)site.raw[144] : 0u;
        fe_site_kind kind = frontend_site_kind(fs, slot, site.name, &gold_type);
        if (kind == FE_SITE_GOLD)
            fe_add_i32_sat(&g->sides[side].treasury,
                           realmrun_site_income(gold_type, g->codepatch));
        else if (kind == FE_SITE_MANA)
            fe_add_i32_sat(&g->sides[side].mana, 2);
    }
}

static void frontend_sites_begin_turn_fog(realmrun_frontend_session *fs, int side)
{
    memset(fs->site_used_turn, 0, sizeof(fs->site_used_turn));
    frontend_reveal_owned_watchtowers(fs, side);
}

int realmrun_frontend_raze_site(realmrun_frontend_session *fs, int site_index, int side)
{
    const realmrun_placement_table *sites =
        fs && fs->scn ? realmrun_scenario_sites(fs->scn) : NULL;
    if (!sites || site_index < 0 || site_index >= REALMRUN_FRONTEND_MAX_SITES ||
        site_index >= sites->count || fs->site_razed[site_index])
        return 0;

    realmrun_game *g = &fs->session.game;
    if (!(side > 0 && side < g->side_count && g->sides[side].active &&
          g->current == side))
        return 0;
    realmrun_placement sp;
    if (realmrun_placement_get(sites, (size_t)site_index, &sp) != REALMRUN_OK)
        return 0;
    int present = 0;
    for (int i = 0; i < REALMRUN_STACK_POOL; ++i) {
        const realmrun_stack *st = realmrun_stack_at_const(&g->stacks, i);
        if (st && st->count > 0 && st->side == side &&
            st->x == sp.x && st->y == sp.y) {
            present = 1;
            break;
        }
    }
    if (!present) return 0;
    int prev_owner = fs->site_owner[site_index];
    realmrun_frontend_session_invalidate_terrain(fs);
    fs->site_razed[site_index] = 1;
    fs->site_owner[site_index] = 0;
    fe_add_i32_sat(&g->sides[side].treasury, 50);
    if (prev_owner > 0 && prev_owner < g->side_count && g->sides[prev_owner].active) {
        realmrun_game_refresh_side_fog(g, prev_owner);
        frontend_reveal_owned_watchtowers(fs, prev_owner);
        realmrun_session_sync_allied_fog(&fs->session);
    }
    return 1;
}

static int finish_turn_step(realmrun_frontend_session *fs)
{
    realmrun_game *g = &fs->session.game;
    realmrun_frontend_sync_heroes(fs);
    /* Fog visibility is monotonic within a turn until realmrun_game_begin_turn clears it below. */
    frontend_sync_visible_ruins_all_sides(fs);
    int winner = realmrun_session_end_turn(&fs->session);
    realmrun_frontend_sync_heroes(fs);
    if (winner < 0 && g->current >= 1 && g->current < g->side_count) {
        frontend_sites_credit_income(fs, g->current);
        realmrun_game_begin_turn(g);
        frontend_sites_begin_turn_fog(fs, g->current);
        realmrun_session_sync_allied_fog(&fs->session);
        realmrun_history_record(&fs->session.history, g);
        if (fs->gamedata && fs->gamedata->her_count > 0)
            (void)realmrun_frontend_roll_hero_offer(fs, g->current, 0);
    }
    frontend_sync_visible_ruins_all_sides(fs);
    return winner;
}

int realmrun_frontend_session_ai_difficulty(const realmrun_frontend_session *fs,
                                            int side)
{
    int diff = fs ? fs->ai_difficulty : 0;
    if (!fs)
        return diff;
    int use_setup_levels =
        fs->has_setup_ai_levels ||
        (fs->session.seats && fs->session.seats->setup_ai_levels &&
         fs->ai_difficulty == 0);
    if (use_setup_levels) {
        if (fs->session.seats && side >= 1 &&
            side < fs->session.seats->side_count &&
            fs->session.seats->sides[side].type == REALMRUN_SIDE_AI &&
            fs->session.seats->sides[side].ai_level >= REALMRUN_AI_KNIGHT) {
            diff = (int)fs->session.seats->sides[side].ai_level;
        } else if (side >= 1 && side < REALMRUN_GAME_MAX_SIDES &&
                   fs->ai_levels[side] >= REALMRUN_AI_KNIGHT) {
            diff = (int)fs->ai_levels[side];
        }
    }
    return diff;
}

static void frontend_ai_on_attack(void *ctx, int attacker, int defender,
                                  const realmrun_game_attack_result *result)
{
    realmrun_frontend_session *fs = ctx;
    (void)result;
    if (defender != REALMRUN_SIDE_NEUTRAL)
        realmrun_diplo_game_on_attack(&fs->session.diplomacy, attacker, defender);
}

static void frontend_ai_on_ruin_search(void *ctx, int side, int stack_idx,
                                       unsigned x, unsigned y)
{
    realmrun_frontend_session *fs = (realmrun_frontend_session *)ctx;
    (void)stack_idx;
    if (!fs) return;
    /* ai.c already applied the ruin reward via realmrun_ruin_search_apply; record fog visibility here. */
    if (fs->scn) {
        int ri = realmrun_ruin_search_index_at(fs->scn, x, y);
        if (ri >= 0)
            realmrun_frontend_mark_ruin_seen_searched(fs, side, ri);
    }
}

static int frontend_ai_on_sage_ruin(void *ctx, int side, int stack_idx, int ridx)
{
    realmrun_frontend_session *fs = (realmrun_frontend_session *)ctx;
    if (!fs || !fs->opened || !fs->scene.ruins || ridx < 0 || (unsigned)ridx >= fs->scene.ruins->count) return 0;
    realmrun_placement rp;
    if (realmrun_placement_get(fs->scene.ruins, (uint16_t)ridx, &rp) != REALMRUN_OK || !realmrun_frontend_name_has_sage(rp.name))
        return 0;
    realmrun_game *g = &fs->session.game;
    if (side < 1 || side >= g->side_count || side >= REALMRUN_GAME_MAX_SIDES)
        return 0;
    int start = (int)(realmrun_rng_next_u64(&g->rng) % 5u);
    int applied = 0;
    for (int off = 0; off < 5 && !applied; off++) {
        int ch = (start + off) % 5;
        if (ch == 0 && g->sides[side].treasury < INT32_MAX) {
            int64_t amt = 500 + (int64_t)(realmrun_rng_next_u64(&g->rng) % 600u);
            int64_t tot = (int64_t)g->sides[side].treasury + amt;
            g->sides[side].treasury = tot > INT32_MAX ? INT32_MAX : (int32_t)tot;
            applied = 1;
        } else if (ch == 1) {
            realmrun_item it; uint8_t ic = 10u; int dr = 0;
            memset(&it, 0, sizeof(it));
            if (realmrun_frontend_grant_random_item(fs, side, rp.x, rp.y, &it, &ic, &dr) > 0) applied = 1;
        } else if (ch == 2) {
            if (realmrun_game_spawn_reward_allies(g, side, rp.x, rp.y, 1, 0, 1) > 0) applied = 1;
        } else if (ch == 3) {
            (void)realmrun_game_sage_reveal(g, side, rp.x, rp.y, NULL);
            applied = 1;
        } else if (ch == 4) {
            int hid = realmrun_frontend_hero_for_stack(fs, stack_idx);
            if (hid >= 0 && hid < REALMRUN_FRONTEND_HERO_POOL && fs->hero_sides[hid] == side) {
                realmrun_hero *ah = &fs->hero_pool[hid];
                long xp_before = ah->xp;
                int lvl_before = ah->level;
                int gained = realmrun_frontend_award_side_hero_xp(fs, side, stack_idx, 40L);
                if (ah->xp > xp_before || ah->level > lvl_before || gained > 0) applied = 1;
            }
        }
    }
    realmrun_frontend_session_invalidate_terrain(fs);
    realmrun_ruin_search_mark(&fs->ruin_search, ridx);
    realmrun_frontend_mark_ruin_seen_searched(fs, side, ridx);
    return 1;
}

static int step_ai_side(realmrun_frontend_session *fs)
{
    int diff = realmrun_frontend_session_ai_difficulty(fs,
                                                       fs->session.game.current);
    realmrun_ai_report rep;
    realmrun_move_cost_table mct;
    int use_slot0 = 0;
    if (fs->scn) {
        size_t tlen = 0;
        const uint8_t *trn = realmrun_scenario_blob(fs->scn, REALMRUN_SCN_TERRAIN, &tlen);
        if (trn && tlen > 0 && realmrun_move_cost_table_from_terrain(&mct, trn, tlen))
            use_slot0 = 1;
    }
    fs->session.game.codepatch = fs->session.codepatch;
    realmrun_ai_config acfg = {0};
    acfg.difficulty = diff;
    acfg.costs = use_slot0 ? &mct : NULL;
    acfg.path_scratch = fs->scratch.buf ? &fs->scratch : NULL;
    acfg.diplo = &fs->session.diplomacy;
    acfg.on_attack = frontend_ai_on_attack;
    acfg.on_attack_ctx = fs;
    acfg.on_ruin_search = frontend_ai_on_ruin_search;
    acfg.on_ruin_search_ctx = fs;
    acfg.on_sage_ruin = frontend_ai_on_sage_ruin;
    acfg.on_sage_ruin_ctx = fs;
    acfg.use_slot0 = use_slot0;
    acfg.scn = use_slot0 ? fs->scn : NULL;
    acfg.ruin_search = use_slot0 ? &fs->ruin_search : NULL;
    acfg.diplo_mut = &fs->session.diplomacy;
    if (realmrun_ai_take_turn(&fs->session.game, fs->session.game.current,
                              &acfg, &fs->session.game.rng, &rep) == REALMRUN_OK) {
        realmrun_ai_diplo_policy(&fs->session.game, fs->session.game.current,
                                 diff, &fs->session.diplomacy);
    }
    return finish_turn_step(fs);
}

int realmrun_frontend_session_end_turn(realmrun_frontend_session *fs)
{
    if (!fs || !fs->opened || frontend_turn_input_blocked(fs))
        return -1;
    if (fs->session.seats)
        frontend_sync_ai_mask_from_seats(fs, fs->session.seats);
    realmrun_game *g = &fs->session.game;
    int side = g->current;
    if (side < 1 || side >= g->side_count) return -1;
    int had_human = !is_side_ai(fs, side) || frontend_has_active_human(fs);

    unsigned stepped_mask = (1u << (unsigned)side);
    int winner = -1;
    if (is_side_ai(fs, side)) {
        winner = step_ai_side(fs);
    } else {
        winner = finish_turn_step(fs);
    }
    frontend_check_defeat_ex(fs, had_human);
    if (fs->defeated) return -1;
    if (!fs->have_ai_mask || winner >= 0 || g->current < 0) {
        if (winner < 0 && g->current >= 1)
            frontend_activate_current_side(fs);
        else if (winner >= 0 && fs->session.seats &&
                 fs->session.seats->active >= 0 && fs->scene.map)
            realmrun_map_view_center_on_tile(&fs->view, fs->scene.map,
                                             fs->session.seats->camera_x,
                                             fs->session.seats->camera_y);
        return winner;
    }

    /* Step consecutive AI sides until the current side is human, with a hard bound
     * of at most one step per side per call (tracked via stepped_mask, stopping
     * before stepping any side a second time, even if a side was eliminated
     * mid-round). */
    while (g->current >= 1 && g->current < g->side_count &&
           is_side_ai(fs, g->current) &&
           !(stepped_mask & (1u << (unsigned)g->current))) {
        stepped_mask |= (1u << (unsigned)g->current);
        winner = step_ai_side(fs);
        frontend_check_defeat_ex(fs, had_human);
        if (fs->defeated) return -1;
        if (winner >= 0 || g->current < 0) {
            if (winner >= 0 && fs->session.seats &&
                fs->session.seats->active >= 0 && fs->scene.map)
                realmrun_map_view_center_on_tile(&fs->view, fs->scene.map,
                                                 fs->session.seats->camera_x,
                                                 fs->session.seats->camera_y);
            return winner;
        }
    }
    frontend_activate_current_side(fs);
    return -1;
}

int realmrun_frontend_session_scroll(realmrun_frontend_session *fs, int dx, int dy)
{
    if (!fs || !fs->opened) return 0;
    return realmrun_map_view_scroll_by(&fs->view, fs->scene.map, dx, dy);
}

int realmrun_frontend_session_zoom(realmrun_frontend_session *fs, int delta)
{
    if (!fs || !fs->opened) return 0;
    unsigned cur = fs->view.tile_px;
    unsigned next = delta >= 0 ? cur + (unsigned)delta
                               : (cur > (0u - (unsigned)delta) ? cur - (0u - (unsigned)delta) : 1u);
    return realmrun_map_view_set_zoom(&fs->view, fs->scene.map, next);
}

/* --- RRSV section 9: the frontend layer's own runtime state (RRFS) ---
 *
 * A fixed-size, little-endian, versioned blob carried OPAQUELY by the save
 * container (same delegation as CAMPAIGN/DIPLOMACY/SEATS; docs/SAVEGAME.md). It
 * closes the 2026-11-15 completeness-audit round-trip losses that live outside
 * the core session: the searched-ruin bitmap, the per-side quest map targets,
 * the ground-item layer, and the scenario options that shaped the running game
 * (hidden map / diplomacy off / quests off). Fixed-size on purpose: no counts
 * to validate, and saves of the same version round-trip byte-identically.
 *
 * Layout (offsets in bytes, all integers little-endian):
 *   0     u16  version (1, 2, or 3)
 *   2     u8   hidden_map
 *   3     u8   opt_diplomacy_off
 *   4     u8   opt_quests_off
 *   5     u8   reserved (= 0)
 *   6     u32  searched[8]                    ruin bitmap (ruin_search.h, 256)
 *   38    SIDES x SLOTS interleaved 30-byte quest-target records (8 sides in
 *         v1, 9 in v2/v3), each
 *           +0 u8 kind (0..2), +1 u16 x, +3 u16 y, +5 u8 goal (0..2),
 *           +6 char name[24]
 *   1958 (v1) / 2198 (v2/v3): ground-item records, 106 bytes each:
 *           +0 u16 x, +2 u16 y, +4 u8 used, +5 u8 icon_idx,
 *           +6 100-byte item record (same shape as the RRHR item record,
 *              docs/SAVEGAME.md: occupied / has_itm / effect_count / reserved /
 *              itm_index / name[33] / id[17] / value / combat_bonus /
 *              2 x 16-byte EffectSlots {u16 code, u16 p1, u16 p2, ref[10]})
 *   v2 appends four u8[MAX_SITES] arrays in order: razed, owner, used this
 *   turn, and visited-side mask. These arrays default to zero for v1.
 *   v3 appends SIDES x RUIN_SEEN_WORDS little-endian u32 words for the
 *   per-side seen-searched ruin bitmaps, side first, then word. Side 0 is
 *   canonically all zero; the bitmaps default to zero for v1/v2.
 *
 * Every string field (item name/id, quest-target names) is CANONICAL on the
 * wire: a NUL terminator inside the field and only zero bytes after it; the
 * 10-byte effect ref stems follow the RRHR NUL-stopped convention instead
 * (zeros after an existing NUL, but a full-width stem without any NUL — e.g.
 * "DRAGON.ARM" — is legal). The encoder canonicalises whatever the in-memory
 * arrays hold; the decoder rejects noncanonical bytes, which is what makes
 * save -> load -> save byte-identical. Unused ground-item records carry the
 * canonical all-zero encoding. Ground items are runtime instances: unlike
 * RRHR hero items they do NOT re-bind against the .ITM catalog on load
 * (their effects are carried explicitly); `itm_index` is still round-tripped
 * for provenance and validated to be -1 or a nonnegative int. */
#define REALMRUN_FRONTEND_BLOB_VERSION_V1 1
#define REALMRUN_FRONTEND_BLOB_VERSION_V2 2
#define REALMRUN_FRONTEND_BLOB_VERSION 3
#define REALMRUN_FRONTEND_RUIN_SEEN_WORDS ((REALMRUN_RUIN_SEARCH_TRACKED + 31) / 32)
#define REALMRUN_FRONTEND_RUIN_SEEN_BYTES (REALMRUN_GAME_MAX_SIDES * REALMRUN_FRONTEND_RUIN_SEEN_WORDS * 4u)
#define REALMRUN_FRONTEND_BLOB_V1_SIDES 8
#define REALMRUN_FRONTEND_ITEM_REC     100
#define REALMRUN_FRONTEND_GROUND_REC   (2 + 2 + 1 + 1 + REALMRUN_FRONTEND_ITEM_REC)
#define REALMRUN_FRONTEND_QREC         (1 + 2 + 2 + 1 + 24) /* kind+x+y+goal+name */
#define REALMRUN_FRONTEND_QUEST_OFF \
    (6u + sizeof(((realmrun_ruin_search_state *)0)->searched))
#define REALMRUN_FRONTEND_GROUND_BYTES \
    (REALMRUN_FRONTEND_MAX_GROUND_ITEMS * REALMRUN_FRONTEND_GROUND_REC)
#define REALMRUN_FRONTEND_BLOB_V1_SIZE \
    (REALMRUN_FRONTEND_QUEST_OFF + REALMRUN_FRONTEND_BLOB_V1_SIDES * \
     REALMRUN_QUEST_SLOTS * REALMRUN_FRONTEND_QREC + REALMRUN_FRONTEND_GROUND_BYTES)
#define REALMRUN_FRONTEND_BLOB_V1_9_SIZE \
    (REALMRUN_FRONTEND_QUEST_OFF + REALMRUN_GAME_MAX_SIDES * \
     REALMRUN_QUEST_SLOTS * REALMRUN_FRONTEND_QREC + REALMRUN_FRONTEND_GROUND_BYTES)
#define REALMRUN_FRONTEND_BLOB_V2_SIZE \
    (REALMRUN_FRONTEND_QUEST_OFF + REALMRUN_GAME_MAX_SIDES * \
     REALMRUN_QUEST_SLOTS * REALMRUN_FRONTEND_QREC + REALMRUN_FRONTEND_GROUND_BYTES \
     + 4u * REALMRUN_FRONTEND_MAX_SITES)
#define REALMRUN_FRONTEND_BLOB_SIZE \
    (REALMRUN_FRONTEND_BLOB_V2_SIZE + REALMRUN_FRONTEND_RUIN_SEEN_BYTES)

static inline int fe_quest_sides(uint16_t ver, size_t len)
{
    if (ver == REALMRUN_FRONTEND_BLOB_VERSION_V1 && len == REALMRUN_FRONTEND_BLOB_V1_SIZE)
        return REALMRUN_FRONTEND_BLOB_V1_SIDES;
    return REALMRUN_GAME_MAX_SIDES;
}

static inline size_t fe_quest_off(void)
{
    return REALMRUN_FRONTEND_QUEST_OFF;
}

static inline size_t fe_ground_off(uint16_t ver, size_t len)
{
    return fe_quest_off() + (size_t)fe_quest_sides(ver, len) *
           REALMRUN_QUEST_SLOTS * REALMRUN_FRONTEND_QREC;
}

static inline size_t fe_site_off(void)
{
    return fe_ground_off(REALMRUN_FRONTEND_BLOB_VERSION, REALMRUN_FRONTEND_BLOB_SIZE) + REALMRUN_FRONTEND_GROUND_BYTES;
}

static inline size_t fe_ruin_seen_off(void)
{
    return fe_site_off() + 4u * REALMRUN_FRONTEND_MAX_SITES;
}

static void fe_w16(uint8_t *p, size_t off, uint16_t v)
{
    p[off]     = (uint8_t)(v & 0xFFu);
    p[off + 1] = (uint8_t)(v >> 8);
}
static uint16_t fe_r16(const uint8_t *p, size_t off)
{
    return (uint16_t)((uint16_t)p[off] | ((uint16_t)p[off + 1] << 8));
}
static void fe_w32(uint8_t *p, size_t off, uint32_t v)
{
    fe_w16(p, off, (uint16_t)(v & 0xFFFFu));
    fe_w16(p, off + 2, (uint16_t)(v >> 16));
}
static uint32_t fe_r32(const uint8_t *p, size_t off)
{
    return (uint32_t)fe_r16(p, off) | ((uint32_t)fe_r16(p, off + 2) << 16);
}

/* Canonical wire string: bounded copy of `src` into `cap` zeroed bytes (at
 * most cap-1 payload chars; the NUL always lands inside the field). */
static void fe_put_str(uint8_t *dst, const char *src, size_t cap)
{
    size_t i = 0;
    memset(dst, 0, cap);
    if (!src) return;
    while (i + 1 < cap && src[i]) {
        dst[i] = (uint8_t)src[i];
        i++;
    }
}

/* A canonical wire string: a NUL inside the field and only zeros after it. */
static int fe_str_canonical(const uint8_t *src, size_t cap)
{
    size_t i = 0;
    while (i < cap && src[i] != 0) i++;
    if (i == cap) return 0; /* no terminator: noncanonical */
    for (size_t k = i + 1; k < cap; k++) {
        if (src[k] != 0) return 0;
    }
    return 1;
}

/* The RRHR NUL-stopped convention for the 10-byte effect ref stems: zeros
 * after an existing NUL, but a FULL-WIDTH field without any NUL is legal
 * ("DRAGON.ARM" uses all ten payload bytes). */
static int fe_str_ref_canonical(const uint8_t *src)
{
    size_t i = 0;
    while (i < 10 && src[i] != 0) i++;
    for (size_t k = i + 1; k < 10; k++) {
        if (src[k] != 0) return 0;
    }
    return 1;
}

/* Ref-stem encoder matching fe_str_ref_canonical: copies the payload length
 * (<= 10) verbatim into pre-zeroed bytes, so a full-width stem keeps all ten
 * characters and a shorter one gets its NUL + zero tail. `dst` MUST already
 * be zeroed. */
static void fe_put_ref10(uint8_t *dst, const char *src)
{
    size_t n = 0;
    if (!src) return;
    while (n < 10 && src[n]) {
        dst[n] = (uint8_t)src[n];
        n++;
    }
}

/* Encode one item slot into the 100-byte RRHR-shaped record at `p`. */
static void fe_encode_item(uint8_t *p, const realmrun_item *it)
{
    memset(p, 0, REALMRUN_FRONTEND_ITEM_REC);
    p[0] = (uint8_t)(it->occupied ? 1 : 0);
    p[1] = (uint8_t)(it->has_itm ? 1 : 0);
    p[2] = (uint8_t)(it->effect_count <= REALMRUN_ITM_EFFECT_SLOTS
                         ? (unsigned)it->effect_count
                         : REALMRUN_ITM_EFFECT_SLOTS);
    /* p[3] reserved 0 */
    {
        uint32_t idx = (uint32_t)(it->itm_index < 0 ? -1 : it->itm_index);
        p[4] = (uint8_t)(idx & 0xFFu);         p[5] = (uint8_t)((idx >> 8) & 0xFFu);
        p[6] = (uint8_t)((idx >> 16) & 0xFFu); p[7] = (uint8_t)((idx >> 24) & 0xFFu);
    }
    fe_put_str(p + 8, it->name, REALMRUN_ITEM_NAME + 1);
    fe_put_str(p + 8 + REALMRUN_ITEM_NAME + 1, it->id, REALMRUN_ITEM_ID + 1);
    fe_w16(p, 58, it->value);
    {
        uint64_t cb = (uint64_t)(int64_t)it->combat_bonus;
        for (int b = 0; b < 8; b++)
            p[60 + b] = (uint8_t)((cb >> (8 * b)) & 0xFFu);
    }
    for (int s = 0; s < REALMRUN_ITM_EFFECT_SLOTS; s++) {
        const realmrun_effect_slot *es = &it->effects[s];
        uint8_t *e = p + 68 + (size_t)s * 16;
        fe_w16(e, 0, es->effect_code);
        fe_w16(e, 2, es->param1);
        fe_w16(e, 4, es->param2);
        fe_put_ref10(e + 6, es->ref_code); /* full-width stems survive intact */
    }
}

/* Decode + fully range-check one 100-byte item record into `it`; 0 on a bad
 * record. Strictness mirrors RRHR: flags 0/1, reserved 0, canonical strings,
 * itm_index -1 or a nonnegative int, and the decoded item must satisfy
 * realmrun_item_invariants_ok (so ground items can never smuggle a state into
 * an inventory that a later RRHR save/load rejects). */
static int fe_decode_item(const uint8_t *p, realmrun_item *it)
{
    if (p[0] > 1 || p[1] > 1 || p[3] != 0) return 0;
    if (p[2] > REALMRUN_ITM_EFFECT_SLOTS) return 0;
    if (!fe_str_canonical(p + 8, REALMRUN_ITEM_NAME + 1)) return 0;
    if (!fe_str_canonical(p + 8 + REALMRUN_ITEM_NAME + 1,
                          REALMRUN_ITEM_ID + 1)) return 0;
    memset(it, 0, sizeof(*it));
    it->occupied      = p[0] ? 1 : 0;
    it->has_itm       = p[1] ? 1 : 0;
    it->effect_count  = p[2];
    {
        uint32_t idx = (uint32_t)fe_r16(p, 4) | ((uint32_t)fe_r16(p, 6) << 16);
        if (idx == 0xFFFFFFFFu) {
            it->itm_index = -1;
        } else if (idx <= 0x7FFFFFFFu) {
            it->itm_index = (int)idx;
        } else {
            return 0; /* negative-but-not--1: not a representable index */
        }
    }
    memcpy(it->name, p + 8, REALMRUN_ITEM_NAME + 1);
    memcpy(it->id, p + 8 + REALMRUN_ITEM_NAME + 1, REALMRUN_ITEM_ID + 1);
    it->value = fe_r16(p, 58);
    {
        uint64_t cb = 0;
        for (int b = 0; b < 8; b++)
            cb |= (uint64_t)p[60 + b] << (8 * b);
        it->combat_bonus = (long)(int64_t)cb;
    }
    for (int s = 0; s < REALMRUN_ITM_EFFECT_SLOTS; s++) {
        const uint8_t *e = p + 68 + (size_t)s * 16;
        realmrun_effect_slot *es = &it->effects[s];
        if (!fe_str_ref_canonical(e + 6)) return 0;
        memset(es, 0, sizeof(*es));
        es->effect_code = fe_r16(e, 0);
        es->param1      = fe_r16(e, 2);
        es->param2      = fe_r16(e, 4);
        memcpy(es->ref_code, e + 6, 10);
        es->ref_code[10] = '\0';
    }
    if (!realmrun_item_invariants_ok(it)) return 0;
    return 1;
}

static void frontend_blob_encode(const realmrun_frontend_session *fs, uint8_t *p)
{
    size_t qoff = fe_quest_off();
    size_t goff = fe_ground_off(REALMRUN_FRONTEND_BLOB_VERSION, REALMRUN_FRONTEND_BLOB_SIZE);
    memset(p, 0, REALMRUN_FRONTEND_BLOB_SIZE);
    fe_w16(p, 0, REALMRUN_FRONTEND_BLOB_VERSION);
    p[2] = (uint8_t)(fs->hidden_map ? 1 : 0);
    p[3] = (uint8_t)(fs->opt_diplomacy_off ? 1 : 0);
    p[4] = (uint8_t)(fs->opt_quests_off ? 1 : 0);
    for (size_t w = 0; w < sizeof(fs->ruin_search.searched) / 4; w++)
        fe_w32(p, 6 + w * 4, fs->ruin_search.searched[w]);
    for (int s = 0; s < REALMRUN_GAME_MAX_SIDES; s++) {
        for (int k = 0; k < REALMRUN_QUEST_SLOTS; k++) {
            size_t o = qoff + (size_t)(s * REALMRUN_QUEST_SLOTS + k) *
                                   REALMRUN_FRONTEND_QREC;
            p[o]      = fs->quest_target_kind[s][k];
            fe_w16(p, o + 1, fs->quest_target_x[s][k]);
            fe_w16(p, o + 3, fs->quest_target_y[s][k]);
            p[o + 5]  = fs->quest_target_goal[s][k];
            fe_put_str(p + o + 6, fs->quest_target_name[s][k], 24);
        }
    }
    for (int g = 0; g < REALMRUN_FRONTEND_MAX_GROUND_ITEMS; g++) {
        const realmrun_ground_item *gi = &fs->ground_items[g];
        size_t o = goff + (size_t)g * REALMRUN_FRONTEND_GROUND_REC;
        if (!gi->used)
            continue; /* unused records stay the canonical all-zero encoding */
        fe_w16(p, o, gi->x);
        fe_w16(p, o + 2, gi->y);
        p[o + 4] = 1;
        p[o + 5] = gi->icon_idx;
        fe_encode_item(p + o + 6, &gi->item);
    }
    size_t soff = fe_site_off();
    for (size_t i = 0; i < REALMRUN_FRONTEND_MAX_SITES; i++) {
        p[soff + i] = (uint8_t)(fs->site_razed[i] ? 1u : 0u);
        p[soff + REALMRUN_FRONTEND_MAX_SITES + i] =
            (uint8_t)(fs->site_owner[i] < REALMRUN_GAME_MAX_SIDES ? fs->site_owner[i] : 0u);
        p[soff + 2u * REALMRUN_FRONTEND_MAX_SITES + i] =
            (uint8_t)(fs->site_used_turn[i] ? 1u : 0u);
        p[soff + 3u * REALMRUN_FRONTEND_MAX_SITES + i] = fs->site_visited_mask[i];
    }
    size_t roff = fe_ruin_seen_off();
    for (int s = 0; s < REALMRUN_GAME_MAX_SIDES; s++) {
        for (int w = 0; w < REALMRUN_FRONTEND_RUIN_SEEN_WORDS; w++) {
            size_t o = roff + ((size_t)s * REALMRUN_FRONTEND_RUIN_SEEN_WORDS + w) * 4u;
            fe_w32(p, o, s == 0 ? 0u :
                   (fs->ruin_seen_searched[s][w] & fs->ruin_search.searched[w]));
        }
    }
}

/* Pure validation of a section 9 blob: every blob-owned field is range-checked
 * (map/tile bounds stay with the accessors that consume them). No session or
 * frontend state is touched, so _open can reject a malformed blob BEFORE the
 * container load commits caller-owned state (seats, campaign progress). */
static realmrun_err frontend_blob_validate(const uint8_t *p, size_t len)
{
    if (!p || len < 6) return REALMRUN_E_INVALID;
    uint16_t ver = fe_r16(p, 0);
    if (ver != REALMRUN_FRONTEND_BLOB_VERSION_V1 &&
        ver != REALMRUN_FRONTEND_BLOB_VERSION_V2 &&
        ver != REALMRUN_FRONTEND_BLOB_VERSION) return REALMRUN_E_UNSUPPORTED;
    if (ver == REALMRUN_FRONTEND_BLOB_VERSION_V1) {
        if (len != REALMRUN_FRONTEND_BLOB_V1_SIZE &&
            len != REALMRUN_FRONTEND_BLOB_V1_9_SIZE) return REALMRUN_E_INVALID;
    } else if (ver == REALMRUN_FRONTEND_BLOB_VERSION_V2) {
        if (len != REALMRUN_FRONTEND_BLOB_V2_SIZE) return REALMRUN_E_INVALID;
    } else if (len != REALMRUN_FRONTEND_BLOB_SIZE) return REALMRUN_E_INVALID;
    if (p[2] > 1 || p[3] > 1 || p[4] > 1 || p[5] != 0) return REALMRUN_E_INVALID;

    size_t qoff = fe_quest_off();
    size_t goff = fe_ground_off(ver, len);
    int q_sides = fe_quest_sides(ver, len);

    for (int s = 0; s < q_sides; s++) {
        for (int k = 0; k < REALMRUN_QUEST_SLOTS; k++) {
            size_t o = qoff + (size_t)(s * REALMRUN_QUEST_SLOTS + k) *
                                   REALMRUN_FRONTEND_QREC;
            if (p[o] > 2 || p[o + 5] > 2) return REALMRUN_E_INVALID;
            if (!fe_str_canonical(p + o + 6, 24)) return REALMRUN_E_INVALID;
        }
    }
    for (int g = 0; g < REALMRUN_FRONTEND_MAX_GROUND_ITEMS; g++) {
        size_t o = goff + (size_t)g * REALMRUN_FRONTEND_GROUND_REC;
        if (p[o + 4] > 1) return REALMRUN_E_INVALID;
        if (p[o + 4]) {
            realmrun_item probe;
            if (!fe_decode_item(p + o + 6, &probe)) return REALMRUN_E_INVALID;
        } else {
            /* Unused records carry the canonical empty encoding (all zero;
             * the encoder skips them), so re-saving cannot change bytes. */
            for (size_t k = 0; k < REALMRUN_FRONTEND_GROUND_REC; k++) {
                if (p[o + k] != 0) return REALMRUN_E_INVALID;
            }
        }
    }
    if (ver >= 2) {
        size_t soff = fe_site_off();
        for (size_t i = 0; i < REALMRUN_FRONTEND_MAX_SITES; i++) {
            if (p[soff + i] > 1 ||
                p[soff + REALMRUN_FRONTEND_MAX_SITES + i] >= REALMRUN_GAME_MAX_SIDES ||
                (p[soff + i] && p[soff + REALMRUN_FRONTEND_MAX_SITES + i] != 0) ||
                p[soff + 2u * REALMRUN_FRONTEND_MAX_SITES + i] > 1)
                return REALMRUN_E_INVALID;
        }
    }
    if (ver >= 3) {
        size_t roff = fe_ruin_seen_off();
        for (int w = 0; w < REALMRUN_FRONTEND_RUIN_SEEN_WORDS; w++) {
            if (fe_r32(p, roff + (size_t)w * 4u) != 0u)
                return REALMRUN_E_INVALID;
        }
        for (int s = 1; s < REALMRUN_GAME_MAX_SIDES; s++) {
            for (int w = 0; w < REALMRUN_FRONTEND_RUIN_SEEN_WORDS; w++) {
                if ((fe_r32(p, roff + ((size_t)s * REALMRUN_FRONTEND_RUIN_SEEN_WORDS + (size_t)w) * 4u) &
                     ~fe_r32(p, 6u + (size_t)w * 4u)) != 0u)
                    return REALMRUN_E_INVALID;
            }
        }
    }
    return REALMRUN_OK;
}

static void frontend_clear_site_state(realmrun_frontend_session *fs)
{
    memset(fs->site_razed, 0, sizeof(fs->site_razed));
    memset(fs->site_owner, 0, sizeof(fs->site_owner));
    memset(fs->site_used_turn, 0, sizeof(fs->site_used_turn));
    memset(fs->site_visited_mask, 0, sizeof(fs->site_visited_mask));
}

/* Apply a PRE-VALIDATED blob (frontend_blob_validate passed) into `fs`. */
static void frontend_blob_apply(realmrun_frontend_session *fs, const uint8_t *p, size_t len)
{
    uint16_t ver = fe_r16(p, 0);
    size_t qoff = fe_quest_off();
    size_t goff = fe_ground_off(ver, len);
    int q_sides = fe_quest_sides(ver, len);

    fs->hidden_map         = p[2];
    fs->opt_diplomacy_off  = p[3];
    fs->opt_quests_off     = p[4];
    for (size_t w = 0; w < sizeof(fs->ruin_search.searched) / 4; w++)
        fs->ruin_search.searched[w] = fe_r32(p, 6 + w * 4);
    memset(fs->quest_target_kind, 0, sizeof(fs->quest_target_kind));
    memset(fs->quest_target_x, 0, sizeof(fs->quest_target_x));
    memset(fs->quest_target_y, 0, sizeof(fs->quest_target_y));
    memset(fs->quest_target_goal, 0, sizeof(fs->quest_target_goal));
    memset(fs->quest_target_name, 0, sizeof(fs->quest_target_name));
    for (int s = 0; s < q_sides; s++) {
        for (int k = 0; k < REALMRUN_QUEST_SLOTS; k++) {
            size_t o = qoff + (size_t)(s * REALMRUN_QUEST_SLOTS + k) *
                                   REALMRUN_FRONTEND_QREC;
            fs->quest_target_kind[s][k] = p[o];
            fs->quest_target_x[s][k]    = fe_r16(p, o + 1);
            fs->quest_target_y[s][k]    = fe_r16(p, o + 3);
            fs->quest_target_goal[s][k] = p[o + 5];
            memcpy(fs->quest_target_name[s][k], p + o + 6, 24);
        }
    }
    for (int g = 0; g < REALMRUN_FRONTEND_MAX_GROUND_ITEMS; g++) {
        realmrun_ground_item *gi = &fs->ground_items[g];
        size_t o = goff + (size_t)g * REALMRUN_FRONTEND_GROUND_REC;
        gi->used = p[o + 4] ? 1 : 0;
        if (gi->used) {
            gi->x        = fe_r16(p, o);
            gi->y        = fe_r16(p, o + 2);
            gi->icon_idx = p[o + 5];
            (void)fe_decode_item(p + o + 6, &gi->item); /* pre-validated */
        } else {
            gi->x = 0;
            gi->y = 0;
            gi->icon_idx = 0;
            memset(&gi->item, 0, sizeof(gi->item));
        }
    }
    if (ver >= 2) {
        size_t soff = fe_site_off();
        memcpy(fs->site_razed, p + soff, sizeof(fs->site_razed));
        memcpy(fs->site_owner, p + soff + REALMRUN_FRONTEND_MAX_SITES,
               sizeof(fs->site_owner));
        memcpy(fs->site_used_turn, p + soff + 2u * REALMRUN_FRONTEND_MAX_SITES,
               sizeof(fs->site_used_turn));
        memcpy(fs->site_visited_mask, p + soff + 3u * REALMRUN_FRONTEND_MAX_SITES,
               sizeof(fs->site_visited_mask));
    } else {
        frontend_clear_site_state(fs);
    }
    if (ver >= 3) {
        size_t roff = fe_ruin_seen_off();
        for (int s = 0; s < REALMRUN_GAME_MAX_SIDES; s++) {
            for (int w = 0; w < REALMRUN_FRONTEND_RUIN_SEEN_WORDS; w++) {
                size_t o = roff + ((size_t)s * REALMRUN_FRONTEND_RUIN_SEEN_WORDS + w) * 4u;
                fs->ruin_seen_searched[s][w] = fe_r32(p, o);
            }
        }
    } else {
        memset(fs->ruin_seen_searched, 0, sizeof(fs->ruin_seen_searched));
        frontend_sync_visible_ruins_all_sides(fs);
    }
}

static realmrun_err frontend_save_blob(const realmrun_frontend_session *fs,
                                       const realmrun_save_meta *meta,
                                       uint8_t **out_buf, size_t *out_len)
{
    if (!fs || !fs->opened || !out_buf || !out_len)
        return REALMRUN_E_INVALID;
    *out_buf = NULL;
    *out_len = 0;

    uint8_t fe[REALMRUN_FRONTEND_BLOB_SIZE];
    frontend_blob_encode(fs, fe);
    realmrun_savegame sv = realmrun_session_save_view(&fs->session, fe, sizeof fe);
    sv.meta = meta;
    size_t cap = realmrun_savegame_size(&sv), len = 0;
    if (cap == 0) return REALMRUN_E_INVALID;
    uint8_t *blob = malloc(cap);
    if (!blob) return REALMRUN_E_NOMEM;
    realmrun_err e = realmrun_savegame_save(&sv, blob, cap, &len);
    if (e != REALMRUN_OK) {
        free(blob);
        return e;
    }
    *out_buf = blob;
    *out_len = len;
    return REALMRUN_OK;
}

realmrun_err realmrun_frontend_session_save_blob(const realmrun_frontend_session *fs,
                                                 uint8_t **out_buf,
                                                 size_t *out_len)
{
    return frontend_save_blob(fs, NULL, out_buf, out_len);
}

realmrun_err realmrun_frontend_session_load_blob(realmrun_frontend_session *fs,
                                                 const uint8_t *blob,
                                                 size_t len)
{
    if (!fs || !fs->opened || !fs->scn || !blob || len == 0)
        return REALMRUN_E_INVALID;
    if (len > REALMRUN_FRONTEND_LOAD_MAX)
        return REALMRUN_E_OVERRUN;

    const realmrun_map *map = realmrun_scenario_map(fs->scn);
    if (!map) return REALMRUN_E_INVALID;

    const uint8_t *fe_span = NULL;
    size_t fe_span_len = 0;
    if (save_blob_section_span(blob, len, REALMRUN_SAVEGAME_SEC_FRONTEND,
                               &fe_span, &fe_span_len)) {
        realmrun_err ve = frontend_blob_validate(fe_span, fe_span_len);
        if (ve != REALMRUN_OK) return ve;
    } else {
        fe_span_len = 0;
    }

    uint8_t *fe = malloc(fe_span_len ? REALMRUN_SAVEGAME_MAX_FRONTEND : 1);
    if (!fe) return REALMRUN_E_NOMEM;

    size_t fe_len = 0;
    int has_fe = 0;
    realmrun_game_config cfg = fs->cfg;
    if (!cfg.heroes &&
        (fs->session.game.heroes == fs->hero_pool ||
         save_blob_section_span(blob, len, REALMRUN_SAVEGAME_SEC_HERO_STATE,
                                NULL, NULL))) {
        cfg.heroes = fs->hero_pool;
        cfg.hero_count = REALMRUN_FRONTEND_HERO_POOL;
        cfg.hero_sides = fs->hero_sides;
        cfg.hero_moves = fs->hero_moves;
    }
    realmrun_err e = realmrun_session_load_with_frontend(
        &fs->session, blob, len, map, &cfg, &fs->codepatch, fe,
        REALMRUN_SAVEGAME_MAX_FRONTEND, &fe_len, &has_fe);
    realmrun_frontend_session_invalidate_terrain(fs);
    if (e == REALMRUN_OK && has_fe)
        frontend_blob_apply(fs, fe, fe_len);
    free(fe);
    if (e != REALMRUN_OK)
        return e;
    fs->cfg = cfg;

    if (!has_fe) {
        memset(&fs->ruin_search, 0, sizeof(fs->ruin_search));
        memset(fs->ruin_seen_searched, 0, sizeof(fs->ruin_seen_searched));
        memset(fs->quest_target_kind, 0, sizeof(fs->quest_target_kind));
        memset(fs->quest_target_x, 0, sizeof(fs->quest_target_x));
        memset(fs->quest_target_y, 0, sizeof(fs->quest_target_y));
        memset(fs->quest_target_goal, 0, sizeof(fs->quest_target_goal));
        memset(fs->quest_target_name, 0, sizeof(fs->quest_target_name));
        memset(fs->ground_items, 0, sizeof(fs->ground_items));
        frontend_clear_site_state(fs);
    }
    memset(&fs->hero_offer, 0, sizeof(fs->hero_offer));
    fs->pending_levelup_hero = -1;
    memset(fs->levelup_pending, 0, sizeof(fs->levelup_pending));
    memset(fs->side_levelup_pending, 0, sizeof(fs->side_levelup_pending));
    fs->pending_death_side = 0;
    fs->pending_death_her_index = 0;
    fs->pending_death_female = 0;
    fs->pending_death_dropped = 0;
    memset(fs->pending_death_name, 0, sizeof(fs->pending_death_name));
    fs->pending_quest_done_side = 0;
    fs->pending_quest_reward_type = 0;
    fs->pending_quest_reward_amt = 0;
    fs->pending_quest_xp = 0;
    memset(fs->pending_quest_title, 0, sizeof(fs->pending_quest_title));
    memset(fs->sfx_pending, 0, sizeof(fs->sfx_pending));
    memset(fs->sfx_has_pos, 0, sizeof(fs->sfx_has_pos));
    memset(fs->sfx_x, 0, sizeof(fs->sfx_x));
    memset(fs->sfx_y, 0, sizeof(fs->sfx_y));
    memset(fs->hero_blessed_mask, 0, sizeof(fs->hero_blessed_mask));
    memset(fs->hero_item_icons, 0, sizeof(fs->hero_item_icons));
    memset(fs->side_hero_item_icons, 0, sizeof(fs->side_hero_item_icons));
    memset(fs->hero_female, 0, sizeof(fs->hero_female));
    init_side_heroes(fs, fs->session.seats, 1);
    fs->victory_shown_seq = fs->session.game.conquest_seq;

    fs->defeated = 0;
    if (fs->session.seats)
        frontend_sync_ai_mask_from_seats(fs, fs->session.seats);
    frontend_activate_current_side(fs);
    return REALMRUN_OK;
}

realmrun_err realmrun_frontend_session_save_file(const realmrun_frontend_session *fs,
                                                 const char *path)
{
    if (!fs || !fs->opened || !path) return REALMRUN_E_INVALID;
    const realmrun_game *game = &fs->session.game;
    const realmrun_seats *seats = fs->session.seats;
    int side = game->current;
    realmrun_save_meta meta = {
        .turn = game->turn,
        .active_side = side,
        .saved_unix = (int64_t)time(NULL),
    };
    if (fs->scenario_name[0])
        memcpy(meta.scenario, fs->scenario_name, sizeof meta.scenario);
    else
        strcpy(meta.scenario, "Unknown scenario");
    if (seats && side >= 0 && side < seats->side_count && side < REALMRUN_SIDES_MAX) {
        snprintf(meta.empire, sizeof meta.empire, "%.*s",
                 (int)sizeof meta.empire - 1, seats->sides[side].name);
    }

    uint8_t *blob = NULL;
    size_t len = 0;
    realmrun_err e = frontend_save_blob(fs, &meta, &blob, &len);
    if (e != REALMRUN_OK) return e;

    FILE *f = fopen(path, "wb");
    int failed = !f;
    if (f) {
        if (fwrite(blob, 1, len, f) != len) failed = 1;
        if (fclose(f) != 0) failed = 1;
    }
    free(blob);
    return failed ? REALMRUN_E_IO : REALMRUN_OK;
}

void realmrun_frontend_session_attach_seats(realmrun_frontend_session *fs,
                                            realmrun_seats *seats)
{
    if (!fs) return;
    fs->defeated = 0;
    realmrun_session_attach_seats(&fs->session, seats);
    if (!seats || !fs->opened) return;
    frontend_sync_ai_mask_from_seats(fs, seats);
    if (seats->defeat) {
        fs->defeated = 1;
        return;
    }

    /* If the initial side is AI and at least one active human exists,
     * auto-advance consecutive AI sides to the first human. */
    if (frontend_has_active_human(fs) &&
        realmrun_game_winner(&fs->session.game) < 0) {
        unsigned stepped_mask = 0;
        while (fs->session.game.current >= 1 &&
               fs->session.game.current < fs->session.game.side_count &&
               is_side_ai(fs, fs->session.game.current) &&
               !(stepped_mask & (1u << (unsigned)fs->session.game.current))) {
            stepped_mask |= (1u << (unsigned)fs->session.game.current);
            int winner = step_ai_side(fs);
            frontend_check_defeat(fs);
            if (fs->defeated || winner >= 0 || fs->session.game.current < 0)
                return;
        }
    }
    frontend_activate_current_side(fs);
}

int realmrun_frontend_session_banner_up(const realmrun_frontend_session *fs)
{
    if (!fs || !fs->opened || !fs->session.seats) return 0;
    return realmrun_seats_banner_up(fs->session.seats);
}

int realmrun_frontend_session_modals_up(const realmrun_frontend_session *fs)
{
    if (!fs || !fs->opened || !fs->session.seats) return 0;
    return realmrun_seats_modals_up(fs->session.seats);
}

int realmrun_frontend_session_sprites_hidden(const realmrun_frontend_session *fs)
{
    if (!fs || !fs->opened || !fs->session.seats) return 0;
    return realmrun_seats_sprites_hidden(fs->session.seats);
}

int realmrun_frontend_session_stack_palette_hidden(const realmrun_frontend_session *fs)
{
    if (!fs || !fs->opened || !fs->session.seats) return 0;
    return realmrun_seats_stack_palette_hidden(fs->session.seats);
}

int realmrun_frontend_session_is_paused(const realmrun_frontend_session *fs)
{
    if (!fs || !fs->opened || !fs->session.seats) return 0;
    return realmrun_seats_is_paused(fs->session.seats);
}

int realmrun_frontend_session_is_defeated(const realmrun_frontend_session *fs)
{
    if (!fs || !fs->opened) return 0;
    if (fs->defeated) return 1;
    return fs->session.seats ? realmrun_seats_is_defeated(fs->session.seats) : 0;
}

int realmrun_frontend_session_confirm(realmrun_frontend_session *fs)
{
    if (!fs || !fs->opened || !fs->session.seats) return 0;
    return realmrun_seats_confirm(fs->session.seats);
}

realmrun_err realmrun_frontend_session_resign(realmrun_frontend_session *fs)
{
    if (!fs || !fs->opened || frontend_turn_input_blocked(fs))
        return REALMRUN_E_INVALID;
    if (fs->session.seats)
        frontend_sync_ai_mask_from_seats(fs, fs->session.seats);
    realmrun_game *g = &fs->session.game;
    int cur = g->current;
    if (cur < 1 || cur >= g->side_count || g->sides[cur].active == 0)
        return REALMRUN_E_INVALID;
    if (is_side_ai(fs, cur))
        return REALMRUN_E_INVALID;

    realmrun_err e = realmrun_session_resign(&fs->session);
    if (e != REALMRUN_OK) return e;
    frontend_check_defeat_ex(fs, 1);
    if (fs->defeated) return REALMRUN_OK;

    if (realmrun_game_winner(g) >= 0 || g->current < 1 ||
        g->current >= g->side_count) {
        frontend_activate_current_side(fs);
        return REALMRUN_OK;
    }

    realmrun_game_begin_turn(g);

    if (fs->have_ai_mask) {
        unsigned stepped_mask = (1u << (unsigned)cur);
        while (g->current >= 1 && g->current < g->side_count &&
               is_side_ai(fs, g->current) &&
               !(stepped_mask & (1u << (unsigned)g->current))) {
            stepped_mask |= (1u << (unsigned)g->current);
            int winner = step_ai_side(fs);
            frontend_check_defeat_ex(fs, 1);
            if (fs->defeated || winner >= 0 || g->current < 0)
                return REALMRUN_OK;
        }
    }
    frontend_activate_current_side(fs);
    return REALMRUN_OK;
}

int realmrun_frontend_session_pending_conquest(const realmrun_frontend_session *fs,
                                               realmrun_frontend_conquest *out)
{
    if (!fs || !fs->opened || !out)
        return 0;
    realmrun_conquest last;
    if (!realmrun_game_last_conquest(&fs->session.game, &last))
        return 0;
    if (last.seq <= fs->victory_shown_seq)
        return 0;
    /* Only a HUMAN-controlled side's conquest interrupts play (the Victory view
     * is feedback for the conquering player; AI turns auto-advance). */
    if (last.new_owner < 1 || last.new_owner >= fs->session.game.side_count)
        return 0;
    if ((fs->ai_mask >> (unsigned)last.new_owner) & 1u)
        return 0;
    const realmrun_city *c =
        realmrun_city_at_const(&fs->session.game.cities, last.city_index);
    out->seq        = last.seq;
    out->city_index = last.city_index;
    out->prev_owner = last.prev_owner;
    out->new_owner  = last.new_owner;
    out->level      = last.level;
    out->city_name  = (c && c->name[0]) ? c->name : "";
    return 1;
}

void realmrun_frontend_session_ack_conquest(realmrun_frontend_session *fs)
{
    if (!fs || !fs->opened)
        return;
    fs->victory_shown_seq = fs->session.game.conquest_seq;
}

uint8_t realmrun_itm_icon_index(const realmrun_itm *itm)
{
    if (!itm || itm->raw_len < 0xb2u)
        return 10u; /* sword fallback */
    unsigned raw_u16 = (unsigned)itm->raw[0xb0] | ((unsigned)itm->raw[0xb1] << 8);
    return (uint8_t)((raw_u16 / 4u) % 32u);
}

int realmrun_frontend_drop_ground_item(realmrun_frontend_session *fs,
                                       unsigned x, unsigned y,
                                       const realmrun_item *item,
                                       uint8_t icon_idx)
{
    if (!fs || !fs->opened || !item)
        return 0;
    for (int i = 0; i < REALMRUN_FRONTEND_MAX_GROUND_ITEMS; i++) {
        if (!fs->ground_items[i].used) {
            fs->ground_items[i].used = 1;
            fs->ground_items[i].x = (uint16_t)x;
            fs->ground_items[i].y = (uint16_t)y;
            fs->ground_items[i].icon_idx = (uint8_t)(icon_idx % 32u);
            fs->ground_items[i].item = *item;
            fs->ground_items[i].item.occupied = 1;
            return 1;
        }
    }
    return 0;
}

int realmrun_frontend_grant_random_item(realmrun_frontend_session *fs,
                                        int side, unsigned x, unsigned y,
                                        realmrun_item *out_item,
                                        uint8_t *out_icon,
                                        int *out_dropped)
{
    if (!fs || !fs->opened || side < 1 || side >= REALMRUN_GAME_MAX_SIDES)
        return 0;

    realmrun_item it;
    memset(&it, 0, sizeof(it));
    uint8_t icon = 10u;

    if (fs->gamedata && fs->gamedata->itm_count > 0) {
        long pick = realmrun_rng_uniform(&fs->session.game.rng, 0,
                                         (long)fs->gamedata->itm_count - 1L);
        if (pick < 0) pick = 0;
        size_t idx = (size_t)pick % fs->gamedata->itm_count;
        const realmrun_itm *rec = &fs->gamedata->itms[idx];
        if (realmrun_item_from_itm(rec, &it) == REALMRUN_OK) {
            (void)realmrun_item_bind_itm(&it, rec, (int)idx);
            icon = realmrun_itm_icon_index(rec);
        }
    }

    if (!it.occupied || it.name[0] == '\0') {
        static const struct {
            const char *name;
            const char *id;
            uint16_t value;
            uint8_t icon;
        } k_fallback[8] = {
            { "Sword of Light",   "swdlight",  600, 10 },
            { "Shield of Valor",  "shdvalor",  500,  6 },
            { "Crown of Kings",   "crnkings", 1100, 26 },
            { "Boots of Haste",   "btshaste",  450, 16 },
            { "Ruby Ring",        "rubyring",  550,  2 },
            { "Tome of Lore",     "tomelore",  750, 27 },
            { "Cloak of Shadows", "clkshadw",  650, 28 },
            { "Crystal Orb",      "crystorb",  900, 29 },
        };
        long pick = realmrun_rng_uniform(&fs->session.game.rng, 0, 7);
        if (pick < 0 || pick > 7) pick = 0;
        memset(&it, 0, sizeof(it));
        snprintf(it.name, sizeof(it.name), "%s", k_fallback[pick].name);
        snprintf(it.id, sizeof(it.id), "%s", k_fallback[pick].id);
        it.value = k_fallback[pick].value;
        it.occupied = 1;
        it.itm_index = -1;
        icon = k_fallback[pick].icon;
    }

    /* P0-WIRE-ITEMS: only top up SYNTHETIC fallback items (no bound .ITM
     * record); a decoded .ITM keeps its derived scalar exactly - even 0
     * (PERSONAL_STR-only gear already buffs the bearer unit in combat, and a
     * negative derived delta means cursed gear). */
    if (!it.has_itm && it.combat_bonus == 0)
        it.combat_bonus = 1 + (it.value >= 500 ? 1 : 0) + (it.value >= 1000 ? 1 : 0);

    int slot = -1;
    int dropped = 0;
    sync_side_mirror_from_active(fs, side);
    if (realmrun_item_equip(&fs->side_heroes[side].items, &it, &slot) == REALMRUN_OK &&
        slot >= 0 && slot < REALMRUN_ITEM_SLOTS) {
        fs->side_hero_item_icons[side][slot] = icon;
        sync_pool_from_side_mirror(fs, side);
    } else {
        (void)realmrun_frontend_drop_ground_item(fs, x, y, &it, icon);
        dropped = 1;
    }

    if (out_item) *out_item = it;
    if (out_icon) *out_icon = icon;
    if (out_dropped) *out_dropped = dropped;
    return 1;
}

int realmrun_frontend_drop_hero_item(realmrun_frontend_session *fs,
                                     int side, int slot,
                                     unsigned x, unsigned y)
{
    if (!fs || !fs->opened || side < 1 || side >= REALMRUN_GAME_MAX_SIDES)
        return 0;
    if (slot < 0 || slot >= REALMRUN_ITEM_SLOTS)
        return 0;
    sync_side_mirror_from_active(fs, side);
    const realmrun_item *peek = realmrun_inventory_at(&fs->side_heroes[side].items, slot);
    if (!peek)
        return 0;
    uint8_t icon = fs->side_hero_item_icons[side][slot];
    realmrun_item copy = *peek;
    if (!realmrun_frontend_drop_ground_item(fs, x, y, &copy, icon))
        return 0;
    (void)realmrun_item_drop(&fs->side_heroes[side].items, slot, NULL);
    fs->side_hero_item_icons[side][slot] = 0;
    sync_pool_from_side_mirror(fs, side);
    return 1;
}

static int frontend_hero_coords(const realmrun_frontend_session *fs, int side,
                                int hid, uint16_t *out_x, uint16_t *out_y)
{
    const realmrun_stack_pool *pool = &fs->session.game.stacks;
    uint8_t hero_kind = (uint8_t)(REALMRUN_GAME_HERO_KIND_BASE + hid);
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        const realmrun_stack *st = &pool->stacks[i];
        if (!st->used || st->side != side) continue;
        for (int j = 0; j < st->count; j++) {
            if (st->units[j].kind != hero_kind) continue;
            *out_x = st->x;
            *out_y = st->y;
            return 1;
        }
    }
    return 0;
}

int realmrun_frontend_companion_hero_on_tile(const realmrun_frontend_session *fs,
                                             int side, int hid)
{
    if (!fs || !fs->opened || hid < 0 || hid >= REALMRUN_FRONTEND_HERO_POOL)
        return -1;
    const realmrun_stack_pool *pool = &fs->session.game.stacks;
    uint16_t hx = 0, hy = 0;
    if (!frontend_hero_coords(fs, side, hid, &hx, &hy))
        return -1;
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        const realmrun_stack *st = &pool->stacks[i];
        if (!st->used || st->side != side || st->x != hx || st->y != hy) continue;
        for (int j = 0; j < st->count; j++) {
            uint8_t kind = st->units[j].kind;
            if (kind < REALMRUN_GAME_HERO_KIND_BASE) continue;
            int hid2 = (int)(kind - REALMRUN_GAME_HERO_KIND_BASE);
            if (hid2 != hid && hid2 < REALMRUN_FRONTEND_HERO_POOL &&
                fs->hero_sides[hid2] == side && fs->hero_pool[hid2].level > 0)
                return hid2;
        }
    }
    return -1;
}

int realmrun_frontend_trade_hero_item(realmrun_frontend_session *fs,
                                      int side, int src_hid, int slot, int dst_hid)
{
    if (!fs || !fs->opened || fs->session.game.current != side || src_hid < 0 || src_hid >= REALMRUN_FRONTEND_HERO_POOL ||
        dst_hid < 0 || dst_hid >= REALMRUN_FRONTEND_HERO_POOL || src_hid == dst_hid ||
        fs->hero_sides[src_hid] != side || fs->hero_sides[dst_hid] != side ||
        slot < 0 || slot >= REALMRUN_ITEM_SLOTS)
        return 0;
    uint16_t sx, sy, dx, dy;
    if (!frontend_hero_coords(fs, side, src_hid, &sx, &sy) ||
        !frontend_hero_coords(fs, side, dst_hid, &dx, &dy) ||
        sx != dx || sy != dy)
        return 0;
    realmrun_inventory *src = &fs->hero_pool[src_hid].items;
    realmrun_inventory *dst = &fs->hero_pool[dst_hid].items;
    int dst_sl = -1;
    if (!src->slots[slot].occupied ||
        realmrun_item_equip(dst, &src->slots[slot], &dst_sl) != REALMRUN_OK)
        return 0;
    (void)realmrun_item_drop(src, slot, NULL);
    fs->hero_item_icons[dst_hid][dst_sl] = fs->hero_item_icons[src_hid][slot];
    fs->hero_item_icons[src_hid][slot] = 0;
    realmrun_frontend_sync_heroes(fs);
    return 1;
}

int realmrun_frontend_drop_all_hero_items(realmrun_frontend_session *fs,
                                          int side, unsigned x, unsigned y)
{
    if (!fs || !fs->opened || side < 1 || side >= REALMRUN_GAME_MAX_SIDES)
        return 0;
    int n = 0;
    for (int slot = 0; slot < REALMRUN_ITEM_SLOTS; slot++) {
        if (realmrun_frontend_drop_hero_item(fs, side, slot, x, y))
            n++;
    }
    return n;
}

int realmrun_frontend_has_ground_item_at(const realmrun_frontend_session *fs,
                                         unsigned x, unsigned y)
{
    if (!fs || !fs->opened)
        return 0;
    for (int i = 0; i < REALMRUN_FRONTEND_MAX_GROUND_ITEMS; i++) {
        if (fs->ground_items[i].used &&
            fs->ground_items[i].x == (uint16_t)x &&
            fs->ground_items[i].y == (uint16_t)y)
            return 1;
    }
    return 0;
}

int realmrun_frontend_pickup_ground_item(realmrun_frontend_session *fs,
                                         int side, unsigned x, unsigned y,
                                         realmrun_item *out_item,
                                         uint8_t *out_icon)
{
    if (!fs || !fs->opened || side < 1 || side >= REALMRUN_GAME_MAX_SIDES)
        return 0;
    sync_side_mirror_from_active(fs, side);
    if (fs->side_heroes[side].items.count >= REALMRUN_ITEM_SLOTS)
        return 0;
    for (int i = 0; i < REALMRUN_FRONTEND_MAX_GROUND_ITEMS; i++) {
        if (fs->ground_items[i].used &&
            fs->ground_items[i].x == (uint16_t)x &&
            fs->ground_items[i].y == (uint16_t)y) {
            int slot = -1;
            realmrun_item it = fs->ground_items[i].item;
            uint8_t icon = fs->ground_items[i].icon_idx;
            if (realmrun_item_equip(&fs->side_heroes[side].items, &it, &slot) == REALMRUN_OK &&
                slot >= 0 && slot < REALMRUN_ITEM_SLOTS) {
                fs->side_hero_item_icons[side][slot] = icon;
                sync_pool_from_side_mirror(fs, side);
                memset(&fs->ground_items[i], 0, sizeof(fs->ground_items[i]));
                if (out_item) *out_item = it;
                if (out_icon) *out_icon = icon;
                return 1;
            }
            return 0;
        }
    }
    return 0;
}

int realmrun_frontend_claim_ruin_items(realmrun_frontend_session *fs,
                                       int ruin_index, int side,
                                       unsigned x, unsigned y,
                                       realmrun_item *out_first_item,
                                       uint8_t *out_first_icon,
                                       int *out_first_dropped)
{
    if (!fs || !fs->opened || ruin_index < 0 ||
        side < 1 || side >= REALMRUN_GAME_MAX_SIDES)
        return 0;
    int claimed = 0;
    sync_side_mirror_from_active(fs, side);
    for (int k = 0; k < REALMRUN_FRONTEND_MAX_RUIN_ITEMS; k++) {
        if (!fs->ruin_items[k].used || fs->ruin_items[k].ruin_index != ruin_index)
            continue;
        realmrun_item it = fs->ruin_items[k].item;
        uint8_t icon = fs->ruin_items[k].icon_idx;
        int slot = -1;
        int dropped = 0;
        if (realmrun_item_equip(&fs->side_heroes[side].items, &it, &slot) == REALMRUN_OK &&
            slot >= 0 && slot < REALMRUN_ITEM_SLOTS) {
            fs->side_hero_item_icons[side][slot] = icon;
            sync_pool_from_side_mirror(fs, side);
        } else {
            (void)realmrun_frontend_drop_ground_item(fs, x, y, &it, icon);
            dropped = 1;
        }
        if (claimed == 0) {
            if (out_first_item) *out_first_item = it;
            if (out_first_icon) *out_first_icon = icon;
            if (out_first_dropped) *out_first_dropped = dropped;
        }
        memset(&fs->ruin_items[k], 0, sizeof(fs->ruin_items[k]));
        claimed++;
    }
    return claimed;
}

/* ========================================================================= */
/* Hero Roster, "Hero Offers to Join!", Level-Up, Blessings, Quests & Spells */
/* ========================================================================= */

int realmrun_frontend_side_hero_count(const realmrun_frontend_session *fs,
                                      int side)
{
    if (!fs || !fs->opened || side < 1 || side >= REALMRUN_GAME_MAX_SIDES)
        return 0;
    int n = 0;
    for (int hid = 0; hid < REALMRUN_FRONTEND_HERO_POOL; hid++) {
        if (fs->hero_sides[hid] == side)
            n++;
    }
    return n;
}

int realmrun_frontend_hero_for_stack(const realmrun_frontend_session *fs,
                                     int stack_index)
{
    if (!fs || !fs->opened || stack_index < 0)
        return -1;
    const realmrun_stack *st =
        realmrun_stack_at_const(&fs->session.game.stacks, stack_index);
    if (!st)
        return -1;
    for (int u = 0; u < st->count; u++) {
        uint8_t k = st->units[u].kind;
        if (k >= REALMRUN_GAME_HERO_KIND_BASE) {
            int hid = (int)(k - REALMRUN_GAME_HERO_KIND_BASE);
            if (hid >= 0 && hid < REALMRUN_FRONTEND_HERO_POOL &&
                fs->hero_sides[hid] == st->side)
                return hid;
        }
    }
    return -1;
}

realmrun_hero *realmrun_frontend_active_hero(realmrun_frontend_session *fs,
                                             int side, int *out_hid,
                                             int *out_female)
{
    if (out_hid) *out_hid = -1;
    if (out_female) *out_female = 0;
    if (!fs || !fs->opened || side < 1 || side >= REALMRUN_GAME_MAX_SIDES)
        return NULL;
    int hid = fs->side_active_hero[side];
    if (hid >= 0 && hid < REALMRUN_FRONTEND_HERO_POOL &&
        fs->hero_sides[hid] == side) {
        if (out_hid) *out_hid = hid;
        if (out_female) *out_female = (int)fs->hero_female[hid];
        return &fs->hero_pool[hid];
    }
    for (int i = 0; i < REALMRUN_FRONTEND_HERO_POOL; i++) {
        if (fs->hero_sides[i] == side) {
            fs->side_active_hero[side] = i;
            sync_side_mirror_from_active(fs, side);
            if (out_hid) *out_hid = i;
            if (out_female) *out_female = (int)fs->hero_female[i];
            return &fs->hero_pool[i];
        }
    }
    if (out_female) *out_female = ((side & 1) == 0) ? 1 : 0;
    return &fs->side_heroes[side];
}

const realmrun_hero *realmrun_frontend_active_hero_const(
    const realmrun_frontend_session *fs, int side, int *out_hid,
    int *out_female)
{
    if (out_hid) *out_hid = -1;
    if (out_female) *out_female = 0;
    if (!fs || !fs->opened || side < 1 || side >= REALMRUN_GAME_MAX_SIDES)
        return NULL;
    int hid = fs->side_active_hero[side];
    if (hid >= 0 && hid < REALMRUN_FRONTEND_HERO_POOL &&
        fs->hero_sides[hid] == side) {
        if (out_hid) *out_hid = hid;
        if (out_female) *out_female = (int)fs->hero_female[hid];
        return &fs->hero_pool[hid];
    }
    for (int i = 0; i < REALMRUN_FRONTEND_HERO_POOL; i++) {
        if (fs->hero_sides[i] == side) {
            if (out_hid) *out_hid = i;
            if (out_female) *out_female = (int)fs->hero_female[i];
            return &fs->hero_pool[i];
        }
    }
    if (out_female) *out_female = ((side & 1) == 0) ? 1 : 0;
    return &fs->side_heroes[side];
}

const uint8_t *realmrun_frontend_active_hero_icons_const(
    const realmrun_frontend_session *fs, int side)
{
    if (!fs || !fs->opened || side < 1 || side >= REALMRUN_GAME_MAX_SIDES)
        return NULL;
    int hid = fs->side_active_hero[side];
    if (hid >= 0 && hid < REALMRUN_FRONTEND_HERO_POOL &&
        fs->hero_sides[hid] == side) {
        return fs->hero_item_icons[hid];
    }
    return fs->side_hero_item_icons[side];
}

int realmrun_frontend_cycle_active_hero(realmrun_frontend_session *fs,
                                        int side, int dir)
{
    if (!fs || !fs->opened || side < 1 || side >= REALMRUN_GAME_MAX_SIDES)
        return -1;
    int list[REALMRUN_FRONTEND_HEROES_PER_SIDE];
    int cnt = 0;
    for (int hid = 0; hid < REALMRUN_FRONTEND_HERO_POOL &&
                      cnt < REALMRUN_FRONTEND_HEROES_PER_SIDE; hid++) {
        if (fs->hero_sides[hid] == side)
            list[cnt++] = hid;
    }
    if (cnt <= 0)
        return -1;
    int cur = fs->side_active_hero[side];
    int pos = 0;
    for (int i = 0; i < cnt; i++) {
        if (list[i] == cur) { pos = i; break; }
    }
    pos = (pos + (dir >= 0 ? 1 : cnt - 1)) % cnt;
    fs->side_active_hero[side] = list[pos];
    sync_side_mirror_from_active(fs, side);
    return list[pos];
}

void realmrun_frontend_focus_stack_hero(realmrun_frontend_session *fs,
                                        int stack_index)
{
    if (!fs || !fs->opened) return;
    int hid = realmrun_frontend_hero_for_stack(fs, stack_index);
    if (hid >= 0 && hid < REALMRUN_FRONTEND_HERO_POOL) {
        int side = fs->hero_sides[hid];
        if (side >= 1 && side < REALMRUN_GAME_MAX_SIDES) {
            fs->side_active_hero[side] = hid;
            sync_side_mirror_from_active(fs, side);
        }
    }
}

void realmrun_frontend_sync_heroes(realmrun_frontend_session *fs)
{
    if (!fs || !fs->opened) return;
    realmrun_game *g = &fs->session.game;
    uint8_t alive[REALMRUN_FRONTEND_HERO_POOL];
    memset(alive, 0, sizeof(alive));

    for (int si = 0; si < REALMRUN_STACK_POOL; si++) {
        const realmrun_stack *st = realmrun_stack_at_const(&g->stacks, si);
        if (!st || st->side < 1 || st->side >= REALMRUN_GAME_MAX_SIDES)
            continue;
        for (int u = 0; u < st->count; u++) {
            uint8_t k = st->units[u].kind;
            if (k < REALMRUN_GAME_HERO_KIND_BASE) continue;
            int hid = (int)(k - REALMRUN_GAME_HERO_KIND_BASE);
            if (hid >= 0 && hid < REALMRUN_FRONTEND_HERO_POOL &&
                fs->hero_sides[hid] > 0) {
                alive[hid] = 1;
                fs->hero_sides[hid] = st->side;
                fs->hero_last_x[hid] = st->x;
                fs->hero_last_y[hid] = st->y;
            }
        }
    }

    for (int hid = 0; hid < REALMRUN_FRONTEND_HERO_POOL; hid++) {
        int dead_side = fs->hero_sides[hid];
        if (dead_side <= 0 || alive[hid]) continue;

        /* Hero perished: drop all equipped satchel items onto last tile */
        int dropped = 0;
        for (int sl = 0; sl < REALMRUN_ITEM_SLOTS; sl++) {
            const realmrun_item *it =
                realmrun_inventory_at(&fs->hero_pool[hid].items, sl);
            if (!it) continue;
            if (realmrun_frontend_drop_ground_item(
                    fs, fs->hero_last_x[hid], fs->hero_last_y[hid], it,
                    fs->hero_item_icons[hid][sl])) {
                dropped++;
            }
            (void)realmrun_item_drop(&fs->hero_pool[hid].items, sl, NULL);
        }
        (void)realmrun_game_quest_hero_died(g, dead_side, hid);

        if (!is_side_ai(fs, dead_side)) {
            fs->pending_death_side      = dead_side;
            fs->pending_death_her_index = fs->hero_pool[hid].her_index;
            fs->pending_death_female    = (int)fs->hero_female[hid];
            fs->pending_death_dropped   = dropped;
            snprintf(fs->pending_death_name, sizeof(fs->pending_death_name),
                     "%s", fs->hero_pool[hid].name[0]
                               ? fs->hero_pool[hid].name
                               : "Hero");
        }

        fs->hero_sides[hid] = 0;
        fs->hero_moves[hid] = 16;
        fs->hero_female[hid] = 0;
        fs->hero_blessed_mask[hid] = 0;
        memset(fs->hero_item_icons[hid], 0, sizeof(fs->hero_item_icons[hid]));
        realmrun_hero_init(&fs->hero_pool[hid], "");
        fs->levelup_pending[hid] = 0u;
        if (fs->pending_levelup_hero == hid)
            fs->pending_levelup_hero = next_any_pending_levelup(fs);
    }

    for (int s = 1; s < REALMRUN_GAME_MAX_SIDES; s++) {
        int cur = fs->side_active_hero[s];
        if (cur < 0 || cur >= REALMRUN_FRONTEND_HERO_POOL ||
            fs->hero_sides[cur] != s) {
            fs->side_active_hero[s] = -1;
            for (int hid = 0; hid < REALMRUN_FRONTEND_HERO_POOL; hid++) {
                if (fs->hero_sides[hid] == s) {
                    fs->side_active_hero[s] = hid;
                    break;
                }
            }
        }
        sync_side_mirror_from_active(fs, s);
    }
}

int realmrun_frontend_roll_hero_offer(realmrun_frontend_session *fs,
                                      int side, int force)
{
    if (!fs || !fs->opened) return 0;
    realmrun_game *g = &fs->session.game;
    if (side < 1 || side >= g->side_count || !g->sides[side].active)
        return 0;
    if (!is_side_ai(fs, side) && fs->hero_offer.pending)
        return 0;

    /* Ensure live hero pool is attached on g->heroes even when forced in tests */
    if (!g->heroes) {
        g->heroes     = fs->hero_pool;
        g->hero_count = REALMRUN_FRONTEND_HERO_POOL;
        g->hero_sides = fs->hero_sides;
        g->hero_moves = fs->hero_moves;
    }

    int has_city = 0;
    for (int ci = 0; ci < g->cities.count; ci++) {
        if (!g->cities.cities[ci].razed && g->cities.cities[ci].side == side) {
            has_city = 1;
            break;
        }
    }
    if (!has_city && !(force && find_side_spawn_tile(g, side, NULL, NULL)))
        return 0;

    const realmrun_rules *rules = g->rules;
    long max_heroes = REALMRUN_FRONTEND_HEROES_PER_SIDE;
    if (rules && rules->heroes.maxheroesperside.status == REALMRUN_RULE_OK &&
        rules->heroes.maxheroesperside.v.integer > 0) {
        max_heroes = rules->heroes.maxheroesperside.v.integer;
        if (max_heroes > REALMRUN_FRONTEND_HEROES_PER_SIDE)
            max_heroes = REALMRUN_FRONTEND_HEROES_PER_SIDE;
    }
    int live_cnt = realmrun_frontend_side_hero_count(fs, side);
    if (live_cnt >= (int)max_heroes || free_hire_slot(fs, side) < 0)
        return 0;

    int is_first_paid = (fs->side_paid_hires[side] == 0);
    long cost = is_first_paid
        ? roll_rule_dice_or_default(&fs->hero_rng,
                                    rules ? &rules->heroes.firstherocost : NULL,
                                    1, 200, 300)
        : roll_rule_dice_or_default(&fs->hero_rng,
                                    rules ? &rules->heroes.nextherocost : NULL,
                                    1, 300, 400);

    int bonus_rescue = 0;
    if (!force && live_cnt == 0 && rules &&
        rules->heroes.bonusheroesifnoneturn.status == REALMRUN_RULE_OK &&
        rules->heroes.bonusheroesifnoneturn.v.integer > 0 &&
        (long)g->turn >= rules->heroes.bonusheroesifnoneturn.v.integer &&
        ((long)g->turn % rules->heroes.bonusheroesifnoneturn.v.integer) == 0) {
        bonus_rescue = 1;
        cost = 0;
    }

    if (!force && !bonus_rescue) {
        if (g->turn <= 1 && live_cnt > 0)
            return 0;
        if ((long)g->sides[side].treasury < cost)
            return 0;
        long chance = is_first_paid ? 25 : 14;
        if (rules) {
            const realmrun_rule *cr = is_first_paid
                ? &rules->heroes.firstherochance
                : &rules->heroes.nextherochance;
            if (cr->status == REALMRUN_RULE_OK)
                chance = cr->v.integer;
        }
        long roll = realmrun_rng_uniform(&fs->hero_rng, 1, 100);
        if (roll > chance)
            return 0;
    }

    int her_idx = -1;
    const char *cname = "Knight";
    if (fs->gamedata && fs->gamedata->her_count > 0) {
        long pick = realmrun_rng_uniform(&fs->hero_rng, 0,
                                         (long)fs->gamedata->her_count - 1L);
        if (pick < 0) pick = 0;
        her_idx = (int)((size_t)pick % fs->gamedata->her_count);
        if (fs->gamedata->hers[her_idx].class_name[0])
            cname = fs->gamedata->hers[her_idx].class_name;
    }

    int fem = (int)realmrun_rng_uniform(&fs->hero_rng, 0, 1);
    char hname[REALMRUN_HERO_NAME + 1];
    for (int attempt = 0; attempt < 16; attempt++) {
        roll_hero_name(fs->hero_names, &fs->hero_rng, fem,
                       side * 13 + (int)g->turn + attempt * 7,
                       hname, sizeof(hname));
        if (!hero_name_taken(fs, hname)) break;
    }

    int allies = 0;
    int new_allies_on = 1;
    if (rules && rules->allies.newheroallies.status == REALMRUN_RULE_OK)
        new_allies_on = rules->allies.newheroallies.v.onoff;
    if (new_allies_on && cost >= 400) {
        allies = (int)realmrun_rng_uniform(&fs->hero_rng, 0,
                                           cost >= 650 ? 2 : 1);
    }

    if (is_side_ai(fs, side)) {
        if ((long)g->sides[side].treasury < cost)
            return 0;
        int hid = spawn_hired_hero_for_side(fs, side, her_idx, fem, hname,
                                            allies);
        if (hid < 0)
            return 0;
        g->sides[side].treasury -= (int32_t)cost;
        if (!bonus_rescue)
            fs->side_paid_hires[side]++;
        return 1;
    }

    memset(&fs->hero_offer, 0, sizeof(fs->hero_offer));
    fs->hero_offer.pending    = 1;
    fs->hero_offer.side       = side;
    fs->hero_offer.her_index  = her_idx;
    fs->hero_offer.female     = fem;
    fs->hero_offer.cost       = (int32_t)cost;
    fs->hero_offer.ally_count = allies;
    snprintf(fs->hero_offer.name, sizeof(fs->hero_offer.name), "%.*s",
             (int)(sizeof(fs->hero_offer.name) - 1u), hname);
    snprintf(fs->hero_offer.class_name, sizeof(fs->hero_offer.class_name),
             "%.*s", (int)(sizeof(fs->hero_offer.class_name) - 1u), cname);
    return 1;
}

int realmrun_frontend_accept_hero_offer(realmrun_frontend_session *fs,
                                        int *out_hid)
{
    if (out_hid) *out_hid = -1;
    if (!fs || !fs->opened || !fs->hero_offer.pending)
        return 0;
    realmrun_game *g = &fs->session.game;
    int side = fs->hero_offer.side;
    if (side < 1 || side >= g->side_count || !g->sides[side].active) {
        fs->hero_offer.pending = 0;
        return 0;
    }
    if (g->sides[side].treasury < fs->hero_offer.cost)
        return 0;

    int hid = spawn_hired_hero_for_side(fs, side, fs->hero_offer.her_index,
                                        fs->hero_offer.female,
                                        fs->hero_offer.name,
                                        fs->hero_offer.ally_count);
    if (hid < 0)
        return 0;
    g->sides[side].treasury -= fs->hero_offer.cost;
    if (fs->hero_offer.cost > 0)
        fs->side_paid_hires[side]++;
    fs->side_active_hero[side] = hid;
    sync_side_mirror_from_active(fs, side);
    fs->hero_offer.pending = 0;
    if (out_hid) *out_hid = hid;
    return 1;
}

void realmrun_frontend_decline_hero_offer(realmrun_frontend_session *fs)
{
    if (!fs) return;
    fs->hero_offer.pending = 0;
}

void realmrun_frontend_notify_sfx(realmrun_frontend_session *fs,
                                  realmrun_sfx_event ev)
{
    if (!fs || ev < 0 || ev >= REALMRUN_SFX_COUNT) return;
    if (fs->sfx_pending[ev] == 0u) {
        fs->sfx_has_pos[ev] = 0u;
        fs->sfx_x[ev] = 0;
        fs->sfx_y[ev] = 0;
    }
    if (fs->sfx_pending[ev] < 255u)
        fs->sfx_pending[ev]++;
}

void realmrun_frontend_notify_sfx_at(realmrun_frontend_session *fs,
                                     realmrun_sfx_event ev, unsigned x, unsigned y)
{
    if (!fs || ev < 0 || ev >= REALMRUN_SFX_COUNT) return;
    if (fs->sfx_pending[ev] < 255u)
        fs->sfx_pending[ev]++;
    fs->sfx_has_pos[ev] = 1u;
    fs->sfx_x[ev] = (int16_t)(x > 32767u ? 32767u : x);
    fs->sfx_y[ev] = (int16_t)(y > 32767u ? 32767u : y);
}

unsigned realmrun_frontend_poll_sfx_at(realmrun_frontend_session *fs,
                                       realmrun_sfx_event ev, int *out_has_pos,
                                       int *out_x, int *out_y)
{
    if (out_has_pos) *out_has_pos = 0;
    if (out_x) *out_x = 0;
    if (out_y) *out_y = 0;
    if (!fs || ev < 0 || ev >= REALMRUN_SFX_COUNT) return 0;
    unsigned n = fs->sfx_pending[ev];
    if (n > 0u && fs->sfx_has_pos[ev]) {
        if (out_has_pos) *out_has_pos = 1;
        if (out_x) *out_x = fs->sfx_x[ev];
        if (out_y) *out_y = fs->sfx_y[ev];
    }
    fs->sfx_pending[ev] = 0u;
    fs->sfx_has_pos[ev] = 0u;
    fs->sfx_x[ev] = 0;
    fs->sfx_y[ev] = 0;
    return n;
}

unsigned realmrun_frontend_poll_sfx(realmrun_frontend_session *fs,
                                    realmrun_sfx_event ev)
{
    return realmrun_frontend_poll_sfx_at(fs, ev, NULL, NULL, NULL);
}

static void queue_levelup(realmrun_frontend_session *fs, int hid, int side)
{
    if (!fs || side < 1 || side >= REALMRUN_GAME_MAX_SIDES) return;
    if (hid >= 0 && hid < REALMRUN_FRONTEND_HERO_POOL)
        fs->levelup_pending[hid] = 1u;
    else
        fs->side_levelup_pending[side] = 1u;
    if (fs->pending_levelup_hero < 0)
        fs->pending_levelup_hero = (hid >= 0) ? hid : (100 + side);
    if (hid >= 0 && hid < REALMRUN_FRONTEND_HERO_POOL)
        realmrun_frontend_notify_sfx_at(fs, REALMRUN_SFX_LEVELUP,
                                        fs->hero_last_x[hid], fs->hero_last_y[hid]);
    else
        realmrun_frontend_notify_sfx(fs, REALMRUN_SFX_LEVELUP);
}

int realmrun_frontend_pending_levelup_for_side(const realmrun_frontend_session *fs,
                                               int side)
{
    if (!fs || side < 1 || side >= REALMRUN_GAME_MAX_SIDES) return -1;
    int cur = fs->pending_levelup_hero;
    if (cur >= 0 && cur < REALMRUN_FRONTEND_HERO_POOL &&
        fs->hero_sides[cur] == side)
        return cur;
    if (cur == 100 + side)
        return cur;
    for (int hid = 0; hid < REALMRUN_FRONTEND_HERO_POOL; hid++) {
        if (fs->levelup_pending[hid] && fs->hero_sides[hid] == side)
            return hid;
    }
    if (fs->side_levelup_pending[side])
        return 100 + side;
    return -1;
}

static int next_any_pending_levelup(const realmrun_frontend_session *fs)
{
    for (int hid = 0; hid < REALMRUN_FRONTEND_HERO_POOL; hid++) {
        if (fs->levelup_pending[hid] && fs->hero_sides[hid] > 0)
            return hid;
    }
    for (int s = 1; s < REALMRUN_GAME_MAX_SIDES; s++) {
        if (fs->side_levelup_pending[s])
            return 100 + s;
    }
    return -1;
}

void realmrun_frontend_finish_levelup(realmrun_frontend_session *fs, int side)
{
    if (!fs) return;
    int done = realmrun_frontend_pending_levelup_for_side(fs, side);
    if (done >= 0 && done < REALMRUN_FRONTEND_HERO_POOL)
        fs->levelup_pending[done] = 0u;
    else if (done >= 100 && done - 100 < REALMRUN_GAME_MAX_SIDES)
        fs->side_levelup_pending[done - 100] = 0u;
    if (done < 0 || fs->pending_levelup_hero == done)
        fs->pending_levelup_hero = -1;
    /* Same side first so a player's heroes are handled back to back. */
    int next = realmrun_frontend_pending_levelup_for_side(fs, side);
    if (next < 0)
        next = next_any_pending_levelup(fs);
    if (fs->pending_levelup_hero < 0)
        fs->pending_levelup_hero = next;
}

static void auto_learn_ai_hero_skills(realmrun_frontend_session *fs, int hid)
{
    if (!fs || hid < 0 || hid >= REALMRUN_FRONTEND_HERO_POOL) return;
    realmrun_hero *h = &fs->hero_pool[hid];
    if (!h->has_class) return;
    for (int pass = 0; pass < REALMRUN_HERO_LEVELS && h->ap > 0; pass++) {
        int best_tier = -1;
        int best_cost = 0;
        for (int t = 1; t <= REALMRUN_HERO_LEVELS; t++) {
            if (realmrun_hero_skill_learned(h, t)) continue;
            uint16_t cost = 0;
            const realmrun_effect_slot *sl =
                realmrun_hero_skill_for_level(h, t, &cost);
            if (!sl || sl->effect_code == REALMRUN_EFFECT_NONE) continue;
            if ((int)cost <= h->ap && (int)cost > best_cost) {
                best_cost = (int)cost;
                best_tier = t;
            }
        }
        if (best_tier < 0) break;
        if (realmrun_hero_learn_skill_free(h, best_tier) != REALMRUN_OK)
            break;
    }
}

int realmrun_frontend_award_side_hero_xp(realmrun_frontend_session *fs,
                                         int side, int stack_index, long xp)
{
    if (!fs || !fs->opened || side < 1 || side >= REALMRUN_GAME_MAX_SIDES ||
        xp <= 0)
        return 0;

    int hid = -1;
    if (stack_index >= 0)
        hid = realmrun_frontend_hero_for_stack(fs, stack_index);
    realmrun_hero *h = NULL;
    if (hid >= 0 && hid < REALMRUN_FRONTEND_HERO_POOL &&
        fs->hero_sides[hid] == side) {
        h = &fs->hero_pool[hid];
        fs->side_active_hero[side] = hid;
    } else {
        h = realmrun_frontend_active_hero(fs, side, &hid, NULL);
    }
    if (!h)
        return 0;

    int gained = realmrun_hero_gain_xp(h, xp);
    if (hid >= 0)
        sync_side_mirror_from_active(fs, side);
    else
        sync_pool_from_side_mirror(fs, side);

    if (gained > 0) {
        if (is_side_ai(fs, side)) {
            if (hid >= 0) auto_learn_ai_hero_skills(fs, hid);
        } else {
            queue_levelup(fs, hid, side);
        }
    }
    return gained;
}

realmrun_err realmrun_frontend_learn_hero_skill(realmrun_frontend_session *fs,
                                                int side, int tier)
{
    if (!fs || !fs->opened || side < 1 || side >= fs->session.game.side_count ||
        !fs->session.game.sides[side].active)
        return REALMRUN_E_INVALID;
    int hid = -1;
    realmrun_hero *h = NULL;
    int lq = realmrun_frontend_pending_levelup_for_side(fs, side);
    if (lq >= 0 && lq < REALMRUN_FRONTEND_HERO_POOL) {
        hid = lq;
        h = &fs->hero_pool[hid];
    } else {
        h = realmrun_frontend_active_hero(fs, side, &hid, NULL);
    }
    if (!h)
        return REALMRUN_E_INVALID;

    uint16_t cost = 0;
    const realmrun_effect_slot *sl =
        realmrun_hero_skill_for_level(h, tier, &cost);
    uint16_t ecode = sl ? sl->effect_code : 0;
    uint16_t ep1   = sl ? sl->param1 : 0;

    realmrun_err err = realmrun_hero_learn_skill_free(h, tier);
    if (err != REALMRUN_OK)
        return err;

    /* Apply immediate movement increase to live map unit when Move/GroupMove learned */
    if (hid >= 0 && (ecode == REALMRUN_EFFECT_PERSONAL_MOVE ||
                     ecode == REALMRUN_EFFECT_GROUP_MOVE) && ep1 > 0) {
        fs->hero_moves[hid] += (int)ep1;
        uint8_t want_kind = (uint8_t)(REALMRUN_GAME_HERO_KIND_BASE + (unsigned)hid);
        realmrun_game *g = &fs->session.game;
        for (int si = 0; si < REALMRUN_STACK_POOL; si++) {
            realmrun_stack *st = realmrun_stack_at(&g->stacks, si);
            if (!st || st->side != side) continue;
            int hero_unit = 0;
            while (hero_unit < st->count && st->units[hero_unit].kind != want_kind)
                hero_unit++;
            if (hero_unit == st->count) continue;
            for (int u = 0; u < st->count; u++) {
                if (ecode == REALMRUN_EFFECT_GROUP_MOVE || u == hero_unit) {
                    st->units[u].move_max    = (uint16_t)(st->units[u].move_max + ep1);
                    st->units[u].move_points = (uint16_t)(st->units[u].move_points + ep1);
                }
            }
        }
    }

    if (hid >= 0)
        sync_side_mirror_from_active(fs, side);
    else
        sync_pool_from_side_mirror(fs, side);
    return REALMRUN_OK;
}

const char *realmrun_frontend_format_effect_slot(
    const realmrun_frontend_session *fs, const realmrun_effect_slot *slot,
    int caster_level, char *buf, size_t cap)
{
    if (!buf || cap == 0) return "";
    buf[0] = '\0';
    if (!slot || slot->effect_code == REALMRUN_EFFECT_NONE) {
        snprintf(buf, cap, "-");
        return buf;
    }

    int mult = 1;
    if (caster_level > 1 && slot->effect_code != REALMRUN_EFFECT_LEARN_SPELL) {
        const realmrun_codepatch *cp = fs ? &fs->codepatch : NULL;
        if (slot->effect_code == REALMRUN_EFFECT_PERSONAL_HITS) {
            mult = (int)realmrun_spell_rescale_active_value(
                cp, 1, 1, caster_level, REALMRUN_EFFECT_GROUP_HITS);
        } else {
            mult = realmrun_spell_amp_multiplier(cp, caster_level,
                                                 slot->effect_code);
        }
        if (mult < 1) mult = 1;
    }
    int v = (int)slot->param1 * mult;
    if (v <= 0) v = 1;

    switch (slot->effect_code) {
    case REALMRUN_EFFECT_LEADERSHIP:
        snprintf(buf, cap, "LEADERSHIP +%d", v); break;
    case REALMRUN_EFFECT_CHAOS:
        snprintf(buf, cap, "CHAOS +%d", v); break;
    case REALMRUN_EFFECT_FORTIFY:
        snprintf(buf, cap, "FORTIFY +%d", v); break;
    case REALMRUN_EFFECT_FEAR:
        snprintf(buf, cap, "FEAR +%d", v); break;
    case REALMRUN_EFFECT_MORALE:
        snprintf(buf, cap, "MORALE +%d", v); break;
    case REALMRUN_EFFECT_SIEGE:
        snprintf(buf, cap, "SIEGE +%d", v); break;
    case REALMRUN_EFFECT_PERSONAL_MOVE:
        snprintf(buf, cap, "MOVEMENT +%d", v); break;
    case REALMRUN_EFFECT_PERSONAL_STR:
        snprintf(buf, cap, "STRENGTH +%d", v); break;
    case REALMRUN_EFFECT_PATHFINDER:
        snprintf(buf, cap, "PATHFINDER"); break;
    case REALMRUN_EFFECT_INCOME:
        snprintf(buf, cap, "INCOME +%dG", v); break;
    case REALMRUN_EFFECT_ENGINEERING:
        snprintf(buf, cap, "ENGINEERING +%d", v); break;
    case REALMRUN_EFFECT_PERSONAL_FLIGHT:
        snprintf(buf, cap, "FLIGHT"); break;
    case REALMRUN_EFFECT_PERSONAL_HITS:
        snprintf(buf, cap, "HERO HITS +%d", v); break;
    case REALMRUN_EFFECT_INVISIBILITY:
        snprintf(buf, cap, "CONCEALMENT"); break;
    case REALMRUN_EFFECT_GROUP_MOVE:
        snprintf(buf, cap, "STACK MOVE +%d", v); break;
    case REALMRUN_EFFECT_GROUP_HITS:
        snprintf(buf, cap, "STACK HITS +%d", v); break;
    case REALMRUN_EFFECT_LEARN_SPELL: {
        const char *sname = slot->ref_code;
        if (fs && fs->gamedata) {
            for (size_t k = 0; k < fs->gamedata->spl_count; k++) {
                if (realmrun_spell_stem_equals(fs->gamedata->spl_stems[k],
                                               slot->ref_code) &&
                    fs->gamedata->spls[k].name[0]) {
                    sname = fs->gamedata->spls[k].name;
                    break;
                }
            }
        }
        snprintf(buf, cap, "SPELL: %s", sname[0] ? sname : "ARCANA");
        break;
    }
    case REALMRUN_EFFECT_SUMMON_ARMY:
        snprintf(buf, cap, "SUMMON %.10s",
                 slot->ref_code[0] ? slot->ref_code : "ALLY"); break;
    case REALMRUN_EFFECT_PERSONAL_RESIST:
        snprintf(buf, cap, "RESIST +%d", v); break;
    case REALMRUN_EFFECT_ITEM_GROUP_BONUS:
        snprintf(buf, cap, "COMMAND +%d", v); break;
    case REALMRUN_EFFECT_BLESS:
        snprintf(buf, cap, "BLESS +%d", v); break;
    case REALMRUN_EFFECT_ENEMY_CURSE:
        snprintf(buf, cap, "CURSE -%d", v); break;
    case REALMRUN_EFFECT_GROUP_DICE:
        snprintf(buf, cap, "BATTLE DICE +%d", v); break;
    case REALMRUN_EFFECT_REVEAL_MAP:
        snprintf(buf, cap, "REVEAL MAP"); break;
    case REALMRUN_EFFECT_PERSONAL_COMBAT:
        snprintf(buf, cap, "COMBAT +%d", v); break;
    case REALMRUN_EFFECT_GROUP_FLIGHT:
        snprintf(buf, cap, "GROUP FLIGHT"); break;
    case REALMRUN_EFFECT_PERSONAL_STRIKE:
        snprintf(buf, cap, "FIRST STRIKE +%d", v); break;
    case REALMRUN_EFFECT_TELEPORT:
        snprintf(buf, cap, "TELEPORT"); break;
    case REALMRUN_EFFECT_CREATE_ITEM:
        snprintf(buf, cap, "FORGE ARTIFACT"); break;
    case REALMRUN_EFFECT_PERSONAL_CRIT:
        snprintf(buf, cap, "CRITICAL +%d", v); break;
    case REALMRUN_EFFECT_GROUP_SHIELD:
        snprintf(buf, cap, "WARDING +%d", v); break;
    case REALMRUN_EFFECT_GROUP_REGEN:
        snprintf(buf, cap, "HEALING +%d", v); break;
    case REALMRUN_EFFECT_GROUP_IMMUNE:
        snprintf(buf, cap, "IMMUNITY"); break;
    case REALMRUN_EFFECT_GROUP_PROT:
        snprintf(buf, cap, "PROTECT +%d", v); break;
    case REALMRUN_EFFECT_GROUP_WALLS:
        snprintf(buf, cap, "WALLS +%d", v); break;
    case REALMRUN_EFFECT_GROUP_UNDEAD:
        snprintf(buf, cap, "NECROMANCY +%d", v); break;
    case REALMRUN_EFFECT_LIFE_DRAIN:
        snprintf(buf, cap, "VAMPIRISM +%d", v); break;
    case REALMRUN_EFFECT_DISPEL:
        snprintf(buf, cap, "DISPEL MAGIC"); break;
    default:
        snprintf(buf, cap, "SKILL (%u) +%d",
                 (unsigned)slot->effect_code, v);
        break;
    }
    return buf;
}

int realmrun_frontend_active_quest_slot(const realmrun_frontend_session *fs,
                                        int side)
{
    if (!fs || !fs->opened || side < 1 || side >= fs->session.game.side_count)
        return -1;
    const realmrun_quest_side *qs = &fs->session.game.quests[side];
    for (int i = 0; i < REALMRUN_QUEST_SLOTS; i++) {
        if (qs->quests[i].active)
            return i;
    }
    return -1;
}

static int complete_side_quest_slot(realmrun_frontend_session *fs,
                                    int side, int slot, int stack_index)
{
    if (!fs || side < 1 || side >= fs->session.game.side_count)
        return 0;
    realmrun_game *g = &fs->session.game;
    const realmrun_quest *q = realmrun_quest_at_const(&g->quests[side], slot);
    if (!q || !q->active)
        return 0;

    int hid = -1;
    if (stack_index >= 0)
        hid = realmrun_frontend_hero_for_stack(fs, stack_index);
    realmrun_hero *h = NULL;
    if (hid >= 0 && hid < REALMRUN_FRONTEND_HERO_POOL &&
        fs->hero_sides[hid] == side) {
        h = &fs->hero_pool[hid];
    } else {
        h = realmrun_frontend_active_hero(fs, side, &hid, NULL);
    }

    int hero_arg = (g->heroes && g->hero_count > 0)
                       ? (hid >= 0 ? hid : q->hero)
                       : q->hero;
    int prev_lvl = h ? h->level : 1;
    realmrun_quest_difficulty diff = q->difficulty;
    char saved_name[24];
    snprintf(saved_name, sizeof(saved_name), "%s",
             fs->quest_target_name[side][slot]);

    realmrun_quest_reward rew;
    memset(&rew, 0, sizeof(rew));
    if (realmrun_game_quest_complete(g, side, slot, hero_arg, &rew) !=
        REALMRUN_OK) {
        return 0;
    }

    long qxp = g->rules ? realmrun_quest_xp(g->rules, diff) : 0;
    if ((!g->rules || !g->heroes) && h) {
        qxp = (diff == REALMRUN_QUEST_HARD) ? 35
            : (diff == REALMRUN_QUEST_AVERAGE) ? 20 : 12;
        (void)realmrun_hero_gain_xp(h, qxp);
    }
    if (rew.type == REALMRUN_QUEST_TYPE_HUNT && rew.amount > 0) {
        /* Convert hunt renown points into bonus gold + artifact on Hard */
        int32_t bonus_gold = (int32_t)(rew.amount * 25L);
        g->sides[side].treasury += bonus_gold;
        if (diff == REALMRUN_QUEST_HARD) {
            unsigned ix = hid >= 0 ? fs->hero_last_x[hid] : 0;
            unsigned iy = hid >= 0 ? fs->hero_last_y[hid] : 0;
            (void)realmrun_frontend_grant_random_item(fs, side, ix, iy,
                                                      NULL, NULL, NULL);
        }
    }

    if (hid >= 0)
        sync_side_mirror_from_active(fs, side);
    else
        sync_pool_from_side_mirror(fs, side);

    if (h && h->level > prev_lvl) {
        if (is_side_ai(fs, side)) {
            if (hid >= 0) auto_learn_ai_hero_skills(fs, hid);
        } else {
            queue_levelup(fs, hid, side);
        }
    }

    if (!is_side_ai(fs, side)) {
        fs->pending_quest_done_side   = side;
        fs->pending_quest_reward_type = (int)rew.type;
        fs->pending_quest_reward_amt  = rew.type == REALMRUN_QUEST_TYPE_HUNT
                                            ? rew.amount * 25L
                                            : rew.amount;
        fs->pending_quest_xp          = qxp;
        snprintf(fs->pending_quest_title, sizeof(fs->pending_quest_title),
                 "%s", saved_name[0] ? saved_name : "HEROIC QUEST");
        if (hid >= 0 && hid < REALMRUN_FRONTEND_HERO_POOL)
            realmrun_frontend_notify_sfx_at(fs, REALMRUN_SFX_QUEST_DONE,
                                            fs->hero_last_x[hid], fs->hero_last_y[hid]);
        else
            realmrun_frontend_notify_sfx(fs, REALMRUN_SFX_QUEST_DONE);
    }
    return 1;
}

int realmrun_frontend_check_step_events(realmrun_frontend_session *fs,
                                        int side, int stack_index,
                                        unsigned x, unsigned y,
                                        long *out_blessed_xp)
{
    if (out_blessed_xp) *out_blessed_xp = 0;
    if (!fs || !fs->opened || side < 1 || side >= REALMRUN_GAME_MAX_SIDES)
        return 0;

    int triggered = 0;
    int hid = realmrun_frontend_hero_for_stack(fs, stack_index);
    if (hid >= 0) {
        fs->hero_last_x[hid] = (uint16_t)x;
        fs->hero_last_y[hid] = (uint16_t)y;
    }

    /* 1. Site effects */
    const realmrun_placement_table *sites =
        fs->scn ? realmrun_scenario_sites(fs->scn) : NULL;
    if (sites && sites->records) {
        for (unsigned i = 0; i < sites->count; i++) {
            if (i < REALMRUN_FRONTEND_MAX_SITES && fs->site_razed[i]) continue;
            if (sites->x_off + 1u >= sites->stride ||
                sites->y_off + 1u >= sites->stride) break;
            const uint8_t *rec = sites->records + (size_t)i * sites->stride;
            unsigned sx = (unsigned)rec[sites->x_off] |
                          ((unsigned)rec[sites->x_off + 1] << 8);
            unsigned sy = (unsigned)rec[sites->y_off] |
                          ((unsigned)rec[sites->y_off + 1] << 8);
            if (sx != x || sy != y) continue;
            if (i >= REALMRUN_FRONTEND_MAX_SITES) break;
            unsigned slot = (sites->stride >= 145u && rec[144] < 8u)
                                ? (unsigned)rec[144] : 0u;
            char sname[REALMRUN_SCN_NAME + 1];
            size_t nlen = sites->stride < REALMRUN_SCN_NAME ? sites->stride : REALMRUN_SCN_NAME;
            memcpy(sname, rec, nlen);
            sname[nlen] = '\0';
            realmrun_site_type gtype = REALMRUN_SITE_PORT;
            fe_site_kind skind = frontend_site_kind(fs, slot, sname, &gtype);
            uint8_t side_bit = (side >= 1 && side <= 8) ? (uint8_t)(1u << (unsigned)(side - 1)) : 0u;
            int teleported = 0;
            switch (skind) {
            case FE_SITE_SHRINE: {
                if (!(hid >= 0 || !fs->session.game.heroes)) break;
                /* P1-QUEST-DATA: the blessing is an ARMY blessing, not just
                 * hero XP — every unit of the entering stack is blessed
                 * (FORMATS §3 row 25 "Bless / cure stack status"; army
                 * blessings observed in Wine Run 1) and carries the combat
                 * status into battle (+strength per blessed unit,
                 * realmrun_game_combat_unit_for_unit). Per-unit and
                 * idempotent: a hero revisiting the temple with units that
                 * joined after the first visit still blesses those units,
                 * while the hero XP below stays once-per-temple (the mask
                 * bit). */
                realmrun_stack *bstk =
                    realmrun_stack_at(&fs->session.game.stacks, stack_index);
                int blessed_new = 0;
                if (bstk) {
                    for (int bu = 0; bu < bstk->count; bu++) {
                        if (!bstk->units[bu].blessed) {
                            bstk->units[bu].blessed = 1;
                            blessed_new = 1;
                        }
                    }
                }
                uint32_t bit = 1u << (i % 32u);
                if (!(hid >= 0 && (fs->hero_blessed_mask[hid] & bit))) {
                    if (hid >= 0)
                        fs->hero_blessed_mask[hid] |= bit;
                    long bxp = realmrun_hero_xp_for_event(
                        fs->session.game.rules, REALMRUN_HERO_XP_BLESSING);
                    if (bxp <= 0) bxp = 8;
                    (void)realmrun_frontend_award_side_hero_xp(fs, side,
                                                               stack_index, bxp);
                    if (out_blessed_xp) *out_blessed_xp = bxp;
                    triggered = 1;
                } else if (blessed_new) {
                    triggered = 1; /* revisit that blessed fresh units */
                }
                break;
            }
            case FE_SITE_GOLD:
            case FE_SITE_MANA:
            case FE_SITE_WATCH: {
                int prev_owner = fs->site_owner[i];
                fs->site_owner[i] = (uint8_t)side;
                fs->site_visited_mask[i] |= side_bit;
                if (skind == FE_SITE_WATCH) {
                    if (prev_owner > 0 && prev_owner != side &&
                        prev_owner < fs->session.game.side_count &&
                        fs->session.game.sides[prev_owner].active) {
                        realmrun_game_refresh_side_fog(&fs->session.game, prev_owner);
                        frontend_reveal_owned_watchtowers(fs, prev_owner);
                    }
                    realmrun_fog_reveal(&fs->session.game.fog, side, sx, sy, 5u);
                    realmrun_session_sync_allied_fog(&fs->session);
                }
                triggered = 1;
                break;
            }
            case FE_SITE_STABLES: {
                if (fs->site_used_turn[i]) break;
                realmrun_stack *sstk =
                    realmrun_stack_at(&fs->session.game.stacks, stack_index);
                if (!sstk) break;
                unsigned bonus = realmrun_stables_move_bonus(fs->session.codepatch);
                for (int u = 0; u < sstk->count; u++) {
                    realmrun_unit *unit = &sstk->units[u];
                    unsigned limit = (unsigned)unit->move_max + 8u;
                    if (limit > UINT16_MAX) limit = UINT16_MAX;
                    if (unit->move_points < limit) {
                        unsigned points = (unsigned)unit->move_points + bonus;
                        unit->move_points = (uint16_t)(points < limit ? points : limit);
                    }
                }
                fs->site_used_turn[i] = 1;
                triggered = 1;
                break;
            }
            case FE_SITE_LIBRARY:
                if ((hid >= 0 || !fs->session.game.heroes) &&
                    !(fs->site_visited_mask[i] & side_bit)) {
                    fs->site_visited_mask[i] |= side_bit;
                    (void)realmrun_frontend_award_side_hero_xp(fs, side, stack_index, 10);
                    triggered = 1;
                }
                break;
            case FE_SITE_PORTAL: {
                if (fs->site_used_turn[i] || sites->count <= 1u) break;
                realmrun_stack_pool *pool = &fs->session.game.stacks;
                realmrun_stack *stk = realmrun_stack_at(pool, stack_index);
                if (!stk || stk->x != x || stk->y != y) break;
                const realmrun_map *map = fs->session.game.map;
                if (!map) break;
                realmrun_move_cost_table tbl;
                int use_slot0 = 0;
                if (fs->session.game.terrain_len > 0 &&
                    realmrun_move_cost_table_from_terrain(&tbl,
                        fs->session.game.terrain_blob, fs->session.game.terrain_len))
                    use_slot0 = 1;
                if (!use_slot0 && fs->scn) {
                    size_t tlen = 0;
                    const uint8_t *trn = realmrun_scenario_blob(fs->scn, REALMRUN_SCN_TERRAIN,
                                                               &tlen);
                    if (trn && tlen > 0 && realmrun_move_cost_table_from_terrain(&tbl, trn, tlen))
                        use_slot0 = 1;
                }
                if (!use_slot0)
                    realmrun_move_cost_table_neutral(&tbl);
                unsigned count = sites->count;
                if (count > REALMRUN_FRONTEND_MAX_SITES)
                    count = REALMRUN_FRONTEND_MAX_SITES;
                for (unsigned offset = 1; offset < count; offset++) {
                    if (sites->x_off + 1u >= sites->stride ||
                        sites->y_off + 1u >= sites->stride) break;
                    unsigned j = (i + offset) % count;
                    if (j < REALMRUN_FRONTEND_MAX_SITES && (fs->site_razed[j] || fs->site_used_turn[j])) continue;
                    const uint8_t *dst = sites->records + (size_t)j * sites->stride;
                    unsigned dst_slot = (sites->stride >= 145u && dst[144] < 8u)
                                            ? (unsigned)dst[144] : 0u;
                    char dname[REALMRUN_SCN_NAME + 1];
                    memcpy(dname, dst, nlen);
                    dname[nlen] = '\0';
                    realmrun_site_type dst_type = REALMRUN_SITE_PORT;
                    if (frontend_site_kind(fs, dst_slot, dname,
                                           &dst_type) != FE_SITE_PORTAL)
                        continue;
                    unsigned px = (unsigned)dst[sites->x_off] |
                                  ((unsigned)dst[sites->x_off + 1] << 8);
                    unsigned py = (unsigned)dst[sites->y_off] |
                                  ((unsigned)dst[sites->y_off + 1] << 8);
                    if (px >= map->width || py >= map->height || (px == x && py == y)) continue;
                    realmrun_move_type mt = (realmrun_move_type)stk->move_type;
                    uint16_t cost = use_slot0 ? realmrun_move_tile_cost_slot0(&tbl, mt, map, px, py)
                                              : realmrun_move_tile_cost(&tbl, mt, map, px, py);
                    if (cost == REALMRUN_COST_IMPASSABLE || (mt == REALMRUN_MOVE_NAVAL && cost == 0u)) continue;
                    int occupied = 0;
                    for (int s = 0; s < REALMRUN_STACK_POOL; s++) {
                        const realmrun_stack *other = realmrun_stack_at_const(pool, s);
                        if (other && s != stack_index &&
                            other->x == px && other->y == py) {
                            occupied = 1;
                            break;
                        }
                    }
                    for (int ci = 0; ci < fs->session.game.cities.count && !occupied; ci++) {
                        const realmrun_city *c = &fs->session.game.cities.cities[ci];
                        if (!c->razed && c->side != side &&
                            px >= c->x && px <= c->x + 1u &&
                            py >= c->y && py <= c->y + 1u)
                            occupied = 1;
                    }
                    if (occupied) continue;
                    realmrun_stack_set_pos(stk, px, py);
                    teleported = 1;
                    realmrun_game_refresh_side_fog(&fs->session.game, side);
                    frontend_reveal_owned_watchtowers(fs, side);
                    realmrun_session_sync_allied_fog(&fs->session);
                    fs->site_used_turn[i] = 1;
                    fs->site_used_turn[j] = 1;
                    x = px;
                    y = py;
                    for (int u = 0; u < stk->count; u++) {
                        if (stk->units[u].kind >= REALMRUN_GAME_HERO_KIND_BASE) {
                            unsigned h = stk->units[u].kind - REALMRUN_GAME_HERO_KIND_BASE;
                            if (h < REALMRUN_FRONTEND_HERO_POOL) {
                                fs->hero_last_x[h] = (uint16_t)x;
                                fs->hero_last_y[h] = (uint16_t)y;
                            }
                        }
                    }
                    triggered = 1;
                    break;
                }
                break;
            }
            default:
                break;
            }
            if (teleported) break;
        }
    }

    /* 2. Active Quest Site / City Target Check */
    int qslot = realmrun_frontend_active_quest_slot(fs, side);
    if (qslot >= 0) {
        uint8_t qk = fs->quest_target_kind[side][qslot];
        uint16_t tx = fs->quest_target_x[side][qslot];
        uint16_t ty = fs->quest_target_y[side][qslot];
        int ok = qk == 2 && tx == (uint16_t)x && ty == (uint16_t)y;
        if (qk == 1) {
            const realmrun_city_table *cities = &fs->session.game.cities;
            for (int ci = 0; ci < cities->count; ci++) {
                const realmrun_city *c = &cities->cities[ci];
                if (!c->razed && c->x == tx && c->y == ty && c->side == side &&
                    x >= c->x && x <= c->x + 1u &&
                    y >= c->y && y <= c->y + 1u) {
                    ok = 1;
                    break;
                }
            }
        }
        if (ok && complete_side_quest_slot(fs, side, qslot, stack_index))
            triggered = 1;
    }
    frontend_sync_visible_ruins_all_sides(fs);
    return triggered;
}

int realmrun_frontend_take_quest_for_side(realmrun_frontend_session *fs,
                                          int side,
                                          realmrun_quest_difficulty diff,
                                          int *out_slot)
{
    if (out_slot) *out_slot = -1;
    if (!fs || !fs->opened || fs->opt_quests_off)
        return 0;
    realmrun_game *g = &fs->session.game;
    if (side < 1 || side >= g->side_count || !g->sides[side].active)
        return 0;
    if (realmrun_frontend_active_quest_slot(fs, side) >= 0)
        return 0;

    int hid = -1;
    const realmrun_hero *h =
        realmrun_frontend_active_hero_const(fs, side, &hid, NULL);
    if (!h)
        return 0;
    if (g->heroes && hid < 0)
        return 0;

    int hero_arg = (g->heroes && g->hero_count > 0) ? hid : side;
    realmrun_quest_type qtype = (diff == REALMRUN_QUEST_HARD)
                                    ? REALMRUN_QUEST_TYPE_HUNT
                                    : REALMRUN_QUEST_TYPE_GOLD;

    /* Pick a concrete map objective — DATA-DRIVEN (P1-QUEST-DATA): the
     * recipe comes from the loaded [QUESTS] rules via realmrun_quest_recipe_for
     * (base: EASY -> visit an unsearched Ruin (fallback 1 battle),
     * AVERAGE -> capture a foreign city (fallback 2 battles), HARD -> win
     * 3 battles; QuestDifficulty tier shifts the band), no longer from a
     * fixed per-difficulty recipe here. */
    realmrun_quest_recipe recipe;
    if (!realmrun_quest_recipe_for(diff, g->rules, &recipe))
        return 0;
    uint8_t tkind = (uint8_t)REALMRUN_QUEST_KIND_BATTLES;
    uint16_t tx = 0, ty = 0;
    uint8_t tgoal = recipe.fallback_goal;
    char tname[24];
    snprintf(tname, sizeof(tname), "VANQUISH %u FOES", (unsigned)tgoal);

    if (recipe.kind == REALMRUN_QUEST_KIND_BATTLES) {
        tgoal = recipe.battle_goal;
    } else if (recipe.kind == REALMRUN_QUEST_KIND_RUIN && fs->scn) {
        const realmrun_placement_table *ruins = realmrun_scenario_ruins(fs->scn);
        if (ruins && ruins->count > 0) {
            long start = realmrun_rng_uniform(&fs->hero_rng, 0,
                                              (long)ruins->count - 1L);
            for (unsigned k = 0; k < ruins->count; k++) {
                unsigned ri = (unsigned)(((unsigned)start + k) % ruins->count);
                if (realmrun_ruin_search_done(&fs->ruin_search, (int)ri))
                    continue;
                realmrun_placement pl;
                if (realmrun_placement_get(ruins, ri, &pl) == REALMRUN_OK) {
                    tkind = (uint8_t)REALMRUN_QUEST_KIND_RUIN;
                    tx = pl.x;
                    ty = pl.y;
                    tgoal = 1;
                    snprintf(tname, sizeof(tname), "%.23s",
                             pl.name[0] ? pl.name : "ANCIENT RUIN");
                    break;
                }
            }
        }
    } else if (recipe.kind == REALMRUN_QUEST_KIND_CITY && g->cities.count > 0) {
        long start = realmrun_rng_uniform(&fs->hero_rng, 0,
                                          (long)g->cities.count - 1L);
        for (int k = 0; k < g->cities.count; k++) {
            int ci = (int)(((long)start + k) % g->cities.count);
            const realmrun_city *c = &g->cities.cities[ci];
            if (!c->razed && c->side >= 0 && c->side != side) {
                tkind = (uint8_t)REALMRUN_QUEST_KIND_CITY;
                tx = c->x;
                ty = c->y;
                tgoal = 1;
                snprintf(tname, sizeof(tname), "%.23s",
                         c->name[0] ? c->name : "ENEMY CITADEL");
                break;
            }
        }
    }

    int slot = -1;
    if (realmrun_game_quest_take(g, side, qtype, diff, hero_arg, &slot) !=
        REALMRUN_QUEST_TAKE_OK || slot < 0 || slot >= REALMRUN_QUEST_SLOTS) {
        return 0;
    }

    fs->quest_target_kind[side][slot] = tkind;
    fs->quest_target_x[side][slot]    = tx;
    fs->quest_target_y[side][slot]    = ty;
    fs->quest_target_goal[side][slot] = tgoal;
    snprintf(fs->quest_target_name[side][slot],
             sizeof(fs->quest_target_name[side][slot]), "%s", tname);
    if (out_slot) *out_slot = slot;
    return 1;
}

int realmrun_frontend_cancel_side_quest(realmrun_frontend_session *fs,
                                        int side, int *out_penalty_turns)
{
    if (out_penalty_turns) *out_penalty_turns = 0;
    if (!fs || !fs->opened) return 0;
    int slot = realmrun_frontend_active_quest_slot(fs, side);
    if (slot < 0) return 0;
    return realmrun_game_quest_cancel(&fs->session.game, side, slot,
                                      out_penalty_turns) == REALMRUN_OK ? 1 : 0;
}

/* Offensive victory wrapper; defensive victories call realmrun_frontend_on_battle_won_ex(..., 1) from src/platform/sdl_loop.c. */
int realmrun_frontend_on_battle_won(realmrun_frontend_session *fs,
                                    int side, int stack_index,
                                    unsigned battle_x, unsigned battle_y)
{
    return realmrun_frontend_on_battle_won_ex(fs, side, stack_index, battle_x, battle_y, 0);
}

int realmrun_frontend_on_battle_won_ex(realmrun_frontend_session *fs,
                                       int side, int stack_index,
                                       unsigned battle_x, unsigned battle_y,
                                       int is_defence)
{
    if (!fs || !fs->opened || side < 1 || side >= fs->session.game.side_count)
        return 0;
    realmrun_game *g = &fs->session.game;

    /* 1. Award battle XP to surviving heroes. */
    int in_city = 0;
    for (int ci = 0; ci < g->cities.count; ci++) {
        const realmrun_city *c = &g->cities.cities[ci];
        if (!c->razed && battle_x >= c->x && battle_x <= c->x + 1u &&
            battle_y >= c->y && battle_y <= c->y + 1u) {
            in_city = 1;
            break;
        }
    }
    long vxp = realmrun_hero_xp_for_event(
        g->rules, is_defence ? REALMRUN_HERO_XP_DEFENCE
                             : (in_city ? REALMRUN_HERO_XP_VICTORY_CITY
                                        : REALMRUN_HERO_XP_VICTORY_OPEN));
    if (vxp <= 0) vxp = is_defence ? 4L : (in_city ? 12L : 8L);

    const realmrun_stack *st =
        stack_index >= 0 ? realmrun_stack_at_const(&g->stacks, stack_index)
                         : NULL;
    int awarded_any = 0;
    if (st && st->side == side) {
        for (int u = 0; u < st->count; u++) {
            uint8_t k = st->units[u].kind;
            if (k < REALMRUN_GAME_HERO_KIND_BASE) continue;
            int hid = (int)(k - REALMRUN_GAME_HERO_KIND_BASE);
            if (hid >= 0 && hid < REALMRUN_FRONTEND_HERO_POOL &&
                fs->hero_sides[hid] == side) {
                int gained = realmrun_hero_gain_xp(&fs->hero_pool[hid], vxp);
                fs->side_active_hero[side] = hid;
                sync_side_mirror_from_active(fs, side);
                awarded_any = 1;
                if (gained > 0) {
                    if (is_side_ai(fs, side))
                        auto_learn_ai_hero_skills(fs, hid);
                    else
                        queue_levelup(fs, hid, side);
                }
            }
        }
    }
    if (!awarded_any && !g->heroes) {
        (void)realmrun_frontend_award_side_hero_xp(fs, side, stack_index, vxp);
    }

    /* 2. Advance / Complete active Hunt or City-Capture Quest */
    int slot = realmrun_frontend_active_quest_slot(fs, side);
    if (slot < 0) return 0;
    uint8_t qk = fs->quest_target_kind[side][slot];
    uint16_t tx = fs->quest_target_x[side][slot];
    uint16_t ty = fs->quest_target_y[side][slot];
    if (qk == 1 && battle_x >= tx && battle_x <= tx + 1u &&
        battle_y >= ty && battle_y <= ty + 1u) {
        for (int ci = 0; ci < g->cities.count; ci++) {
            const realmrun_city *c = &g->cities.cities[ci];
            if (!c->razed && c->side == side && c->x == tx && c->y == ty)
                return complete_side_quest_slot(fs, side, slot, stack_index);
        }
    }
    if (qk == 0) {
        int hid = -1;
        (void)realmrun_frontend_active_hero_const(fs, side, &hid, NULL);
        const realmrun_quest *q = realmrun_quest_at_const(&g->quests[side], slot);
        int hero_arg = (g->heroes && g->hero_count > 0)
                           ? (hid >= 0 ? hid : (q ? q->hero : 0))
                           : (q ? q->hero : side);
        if (realmrun_game_quest_advance(g, side, slot, hero_arg) == REALMRUN_OK) {
            q = realmrun_quest_at_const(&g->quests[side], slot);
            uint8_t goal = fs->quest_target_goal[side][slot];
            if (goal == 0) goal = 1;
            if (q && q->progress >= (int)goal)
                return complete_side_quest_slot(fs, side, slot, stack_index);
        }
    }
    return 0;
}

realmrun_err realmrun_frontend_cast_hero_spell(realmrun_frontend_session *fs,
                                               int side, size_t spell_idx,
                                               unsigned target_x,
                                               unsigned target_y,
                                               realmrun_spell_cast_result *out)
{
    if (!fs || !fs->opened || side < 1 || side >= fs->session.game.side_count)
        return REALMRUN_E_INVALID;
    int hid = -1;
    const realmrun_hero *h =
        realmrun_frontend_active_hero_const(fs, side, &hid, NULL);
    if (!h)
        return REALMRUN_E_INVALID;
    const char *stem = realmrun_hero_spell_at(h, spell_idx);
    if (!stem || !stem[0])
        return REALMRUN_E_INVALID;

    const realmrun_spl *spl = NULL;
    realmrun_spl synth_spl;
    if (fs->gamedata && fs->gamedata->spl_count > 0) {
        for (size_t k = 0; k < fs->gamedata->spl_count; k++) {
            if (realmrun_spell_stem_equals(fs->gamedata->spl_stems[k], stem) ||
                realmrun_spell_stem_equals(fs->gamedata->spls[k].name, stem)) {
                spl = &fs->gamedata->spls[k];
                break;
            }
        }
    }
    if (!spl) {
        memset(&synth_spl, 0, sizeof(synth_spl));
        snprintf(synth_spl.name, sizeof(synth_spl.name), "%.16s", stem);
        synth_spl.mana_cost = 4;
        synth_spl.effect_count = 1;
        synth_spl.effects[0].effect_code = REALMRUN_EFFECT_GROUP_MOVE;
        synth_spl.effects[0].param1 = 4;
        spl = &synth_spl;
    }

    realmrun_game *g = &fs->session.game;
    int hero_arg = (g->heroes && g->hero_count > 0)
                       ? (hid >= 0 ? hid : 0)
                       : h->level;
    return realmrun_game_cast_spell(g, side, hero_arg, spl,
                                    target_x, target_y, out);
}

int realmrun_frontend_session_anim_dirty_rects(const realmrun_frontend_session *fs,
    int dst_x, int dst_y, int fb_w, int fb_h, realmrun_rect *out_rects, int max_rects)
{
    if (!fs || !fs->opened || !fs->scene.map || !out_rects || max_rects <= 0 ||
        fb_w <= 0 || fb_h <= 0) return 0;
    realmrun_map_scene sc = fs->scene;
    if (realmrun_frontend_session_sprites_hidden(fs)) sc.cities = NULL;
    int n = realmrun_map_render_anim_bounds(&fs->view, &sc, out_rects, max_rects);
    int kept = 0;
    for (int i = 0; i < n; i++) {
        int64_t x = (int64_t)out_rects[i].x + dst_x;
        int64_t y = (int64_t)out_rects[i].y + dst_y;
        int64_t x1 = x + out_rects[i].w, y1 = y + out_rects[i].h;
        if (x < 0) x = 0;
        if (y < 0) y = 0;
        if (x1 > fb_w) x1 = fb_w;
        if (y1 > fb_h) y1 = fb_h;
        if (x1 > x && y1 > y)
            out_rects[kept++] = (realmrun_rect){(int)x, (int)y, (int)(x1-x), (int)(y1-y)};
    }
    return kept;
}
