/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Built-in clean-room Scenario / Map Editor (see editor.h). */
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif
#if defined(_WIN32) && !defined(_WIN32_WINNT)
#define _WIN32_WINNT 0x0600
#endif
#define _POSIX_C_SOURCE 200809L

#include "editor.h"

#ifdef _WIN32
#include "platform_mkdir.h"
#include "win_scn_io.h"
#define strncasecmp _strnicmp
#else
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <strings.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "map_render.h"
#include "scenario.h"
#include "scn_ini.h"

#define ED_CITY_STRIDE   208u
#define ED_CITY_DEFENCE  160u
#define ED_CITY_LEVEL    166u
#define ED_CITY_INCOME   167u
#define ED_CITY_STYLE    168u
#define ED_CITY_OWNER    169u
#define ED_CITY_PROD     170u
#define ED_RUIN_STRIDE   192u
#define ED_SITE_STRIDE   154u

#define ED_TRN_COUNT_OFF 0u
#define ED_TRN_TAGS_OFF  6u
#define ED_TRN_COSTS_OFF 204u
#define ED_TRN_ROAD_OFF  248u
#define ED_TRN_ROADP_OFF 257u
#define ED_TRN_WOODS_OFF 266u
#define ED_TRN_NAVAL_OFF 434u
#define ED_TRN_FLY_OFF   443u

#define ED_PAL_TERRCOL_BASE 16u
#define ED_PAL_CITY         200u
#define ED_PAL_RUIN         201u
#define ED_PAL_SITE         202u

static const char k_ed_terr_stems[REALMRUN_ED_TERR_COUNT][9] = {
    "plains0", "forest0", "hills0", "mntn0",
    "marsh0", "dsrtpln0", "dwater0", "water0"
};
static const uint16_t k_ed_terr_costs[REALMRUN_ED_TERR_COUNT] = {
    1, 4, 2, 4, 6, 6, 1, 1
};
static const uint8_t k_ed_terr_rgb[REALMRUN_ED_TERR_COUNT][3] = {
    { 90, 150, 70 }, { 40, 95, 50 }, { 125, 110, 75 }, { 140, 140, 145 },
    { 95, 125, 95 }, { 205, 185, 120 }, { 30, 65, 125 }, { 70, 130, 170 }
};
static const char *const k_ed_side_names[7] = {
    "Crimson Pact", "Iron League", "Amber Host", "Verdant Ring",
    "Azure Order", "Umbral Court", "Golden Flame"
};
static const char *const k_ed_prod_tags[4] = {
    "Infantry", "Cavalry", "Archers", "Knights"
};

static uint8_t ed_terrain_class(const uint8_t *tag, unsigned slot, int has_dwater)
{
    static const char *const stems[REALMRUN_ED_TERR_COUNT][7] = {
        [REALMRUN_ED_PLAINS] = { "plains", "grass", "dngflr" },
        [REALMRUN_ED_FOREST] = { "forest", "woods", "brush", "jungle", "tree" },
        [REALMRUN_ED_HILLS] = { "hill" },
        [REALMRUN_ED_MOUNT] = { "mount", "mntn", "peak", "dngwall", "wall", "rock" },
        [REALMRUN_ED_SWAMP] = { "swamp", "marsh", "bog" },
        [REALMRUN_ED_DESERT] = { "desrt", "dsrt", "desert", "sand" },
        [REALMRUN_ED_WATER] = { "dwater", "dwtr", "sea", "ocean", "river", "wtr" },
        [REALMRUN_ED_SHORE] = { "shore", "coast", "beach" },
    };
    char name[10];
    memcpy(name, tag, 9);
    name[9] = '\0';
    /* Terrain-set prefixes and variant suffixes can surround the stem. */
    for (const char *p = name; *p; p++) {
        for (uint8_t cls = 0; cls < REALMRUN_ED_TERR_COUNT; cls++)
            for (unsigned i = 0; stems[cls][i]; i++)
                if (strncasecmp(p, stems[cls][i], strlen(stems[cls][i])) == 0)
                    return cls;
        if (strncasecmp(p, "water", 5) == 0)
            return has_dwater ? REALMRUN_ED_SHORE : REALMRUN_ED_WATER;
    }
    return (uint8_t)(slot & 7u);
}

/* realmrun_editor_load merges CITY.INI ownership and production tags into
 * ed->cities[]. Remove stale CITY.INI after saving authoritative CITY.DAT
 * because realmrun_scenario_open gives CITY.INI precedence. */
#ifdef _WIN32
typedef struct {
    HANDLE dir_h;
    wchar_t dir_w[RR_WIN_PATH_CAP];
} ed_win_dir;

static realmrun_err ed_scan_targets(const ed_win_dir *dfd, int remove)
{
    static const wchar_t *const outputs[] = {
        L"MAP.DAT", L"CITY.DAT", L"RUIN.DAT", L"SITE.DAT", L"TERRAIN.DAT",
        L"TERRCOL.DAT", L"ITEM.DAT", L"MISC.DAT", L"SIDES.DAT", L"SCENARIO.DAT",
        L"STRAT_L.BMP", L"STRAT_S.BMP", L"EDITOR.TXT"
    };
    wchar_t pattern[RR_WIN_PATH_CAP];
    if (!rr_win_child_path(pattern, dfd->dir_w, L"*")) return REALMRUN_E_IO;
    WIN32_FIND_DATAW entry;
    HANDLE search = FindFirstFileW(pattern, &entry);
    if (search == INVALID_HANDLE_VALUE)
        return GetLastError() == ERROR_FILE_NOT_FOUND ? REALMRUN_OK : REALMRUN_E_IO;

    realmrun_err e = REALMRUN_OK;
    do {
        int target = CompareStringOrdinal(entry.cFileName, -1, L"CITY.INI",
                                          -1, TRUE) == CSTR_EQUAL;
        if (!remove) {
            for (size_t i = 0; !target && i < sizeof(outputs) / sizeof(outputs[0]); i++) {
                target = CompareStringOrdinal(entry.cFileName, -1, outputs[i], -1, TRUE)
                             == CSTR_EQUAL ||
                         CompareStringOrdinal(entry.cAlternateFileName, -1, outputs[i],
                                              -1, TRUE) == CSTR_EQUAL;
            }
        }
        if (!target) continue;
        if (entry.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT |
                                      FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_READONLY)) {
            e = REALMRUN_E_INVALID;
            break;
        }
        if (remove && !rr_win_delete_file(dfd->dir_w, entry.cFileName))
            e = REALMRUN_E_IO;
    } while (FindNextFileW(search, &entry));
    if (e == REALMRUN_OK && GetLastError() != ERROR_NO_MORE_FILES) e = REALMRUN_E_IO;
    if (!FindClose(search)) e = REALMRUN_E_IO;
    return e;
}

static realmrun_err ed_remove_ini_overrides(const ed_win_dir *dfd)
{
    return ed_scan_targets(dfd, 1);
}
#else
static realmrun_err ed_remove_ini_overrides(int dfd)
{
    int fd = dup(dfd);
    if (fd < 0) return REALMRUN_E_IO;
    DIR *dir = fdopendir(fd);
    if (!dir) { close(fd); return REALMRUN_E_IO; }

    realmrun_err e = REALMRUN_OK;
    for (;;) {
        errno = 0;
        const struct dirent *entry = readdir(dir);
        if (!entry) {
            if (errno) e = REALMRUN_E_IO;
            break;
        }
        if (strcasecmp(entry->d_name, "CITY.INI") == 0 &&
            unlinkat(dfd, entry->d_name, 0) != 0 && errno != ENOENT)
            e = REALMRUN_E_IO;
    }
    if (closedir(dir) != 0) e = REALMRUN_E_IO;
    return e;
}
#endif

static void ed_put_u16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)(v >> 8);
}

static void ed_put_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void ed_put_str(uint8_t *rec, size_t off, size_t slot, const char *s)
{
    memset(rec + off, 0, slot);
    if (!s) return;
    size_t n = strlen(s);
    if (n >= slot) n = slot - 1;
    memcpy(rec + off, s, n);
}

static int ed_mkdir_p(const char *path)
{
#ifdef _WIN32
    return rr_mkdir_p(path, 0755);
#else
    char tmp[1024];
    size_t n = strlen(path);
    if (n == 0 || n >= sizeof(tmp)) return -1;
    memcpy(tmp, path, n + 1);
    while (n > 1 && tmp[n - 1] == '/') tmp[--n] = '\0';
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(tmp, 0755) != 0 && errno != EEXIST) return -1;
            *p = '/';
        }
    }
    if (mkdir(tmp, 0755) != 0 && errno != EEXIST) return -1;
    return 0;
#endif
}

#ifdef _WIN32
static realmrun_err ed_write_file(const ed_win_dir *dfd, const char *name,
                                  const uint8_t *buf, size_t len)
{
    return rr_win_write_file(dfd->dir_h, dfd->dir_w, name, buf, len)
        ? REALMRUN_OK : REALMRUN_E_IO;
}
#else
static realmrun_err ed_write_file(int dfd, const char *name,
                                  const uint8_t *buf, size_t len)
{
    char tmp[96];
    if (snprintf(tmp, sizeof(tmp), ".%s.tmp-%ld", name, (long)getpid()) >= (int)sizeof(tmp))
        return REALMRUN_E_INVALID;
    int fd = openat(dfd, tmp, O_WRONLY | O_CREAT | O_EXCL, 0644);
    if (fd < 0) return REALMRUN_E_IO;
    size_t off = 0;
    while (off < len) {
        ssize_t w = write(fd, buf + off, len - off);
        if (w <= 0) { close(fd); unlinkat(dfd, tmp, 0); return REALMRUN_E_IO; }
        off += (size_t)w;
    }
    if (close(fd) != 0) { unlinkat(dfd, tmp, 0); return REALMRUN_E_IO; }
    if (renameat(dfd, tmp, dfd, name) != 0) {
        unlinkat(dfd, tmp, 0);
        return REALMRUN_E_IO;
    }
    return REALMRUN_OK;
}
#endif

static void ed_polish_coast(realmrun_editor *ed)
{
    for (unsigned y = 0; y < ed->height; y++) {
        for (unsigned x = 0; x < ed->width; x++) {
            size_t idx = (size_t)y * ed->width + x;
            uint8_t t = ed->terrain[idx];
            if (t != REALMRUN_ED_WATER && t != REALMRUN_ED_SHORE) continue;
            int adj_land = 0;
            for (int dy = -1; dy <= 1 && !adj_land; dy++) {
                for (int dx = -1; dx <= 1; dx++) {
                    if (dx == 0 && dy == 0) continue;
                    int nx = (int)x + dx, ny = (int)y + dy;
                    if (nx < 0 || ny < 0 || (unsigned)nx >= ed->width || (unsigned)ny >= ed->height)
                        continue;
                    uint8_t nt = ed->terrain[(size_t)ny * ed->width + (unsigned)nx];
                    if (nt != REALMRUN_ED_WATER && nt != REALMRUN_ED_SHORE) {
                        adj_land = 1;
                        break;
                    }
                }
            }
            ed->terrain[idx] = adj_land ? REALMRUN_ED_SHORE : REALMRUN_ED_WATER;
        }
    }
}

static int ed_is_land(const realmrun_editor *ed, unsigned x, unsigned y)
{
    if (x >= ed->width || y >= ed->height) return 0;
    uint8_t t = ed->terrain[(size_t)y * ed->width + x];
    return t != REALMRUN_ED_WATER && t != REALMRUN_ED_SHORE;
}

static unsigned ed_terrain_subtile(const realmrun_editor *ed, unsigned x, unsigned y,
                                   uint8_t t)
{
    if (t == REALMRUN_ED_PLAINS) return (x * 7u + y * 13u) % 9u;
    if (t == REALMRUN_ED_WATER) return 9u + (((x + y) & 1u) * 3u);

    /* Mask bits run clockwise from north. Shore connects to both water slots. */
    static const int dx[4] = { 0, 1, 0, -1 };
    static const int dy[4] = { -1, 0, 1, 0 };
    unsigned mask = 0;
    for (unsigned k = 0; k < 4; k++) {
        unsigned nx = x + dx[k], ny = y + dy[k];
        if (nx >= ed->width || ny >= ed->height) {
            mask |= 1u << k;
            continue;
        }
        uint8_t neighbor = ed->terrain[(size_t)ny * ed->width + nx];
        if (neighbor == t || (t == REALMRUN_ED_SHORE && neighbor == REALMRUN_ED_WATER))
            mask |= 1u << k;
    }
    static const uint8_t land_subtile[16] = {
        24, 24, 24, 16, 24, 24, 0, 8,
        24, 18, 24, 17, 2, 10, 1, 9
    };
    unsigned p = (x + y) & 1u;
    if (mask == 15u) {
        static const int ddx[4] = { 1, 1, -1, -1 };
        static const int ddy[4] = { -1, 1, 1, -1 };
        unsigned dm = 0;
        for (unsigned k = 0; k < 4; k++) {
            int nx = (int)x + ddx[k], ny = (int)y + ddy[k];
            if (nx < 0 || ny < 0 || (unsigned)nx >= ed->width || (unsigned)ny >= ed->height)
                continue;
            uint8_t nb = ed->terrain[(size_t)ny * ed->width + (unsigned)nx];
            if (!(nb == t || (t == REALMRUN_ED_SHORE && nb == REALMRUN_ED_WATER)))
                dm |= 1u << k;
        }
        static const uint8_t diag_sub[16] = {
            9, 14, 6, 10, 7, 28, 17, 18,
            15, 1, 29, 2, 8, 0, 16, 24
        };
        static const uint8_t diag_step[16] = {
            3, 16, 16, 3, 16, 0, 3, 3,
            16, 3, 0, 3, 3, 3, 3, 1
        };
        return (unsigned)diag_sub[dm] + p * (unsigned)diag_step[dm];
    }
    return land_subtile[mask] + (land_subtile[mask] == 24u ? p : p * 3u);
}

static int ed_city_footprint_ok(const realmrun_editor *ed, unsigned x, unsigned y, int skip_idx)
{
    if (x + 1 >= ed->width || y + 1 >= ed->height) return 0;
    for (unsigned dy = 0; dy < 2; dy++) {
        for (unsigned dx = 0; dx < 2; dx++) {
            if (!ed_is_land(ed, x + dx, y + dy)) return 0;
        }
    }
    for (int i = 0; i < ed->city_count; i++) {
        if (i == skip_idx) continue;
        unsigned cx = ed->cities[i].x, cy = ed->cities[i].y;
        if (x + 1 >= cx && x <= cx + 1 && y + 1 >= cy && y <= cy + 1)
            return 0;
    }
    return 1;
}

realmrun_err realmrun_editor_new(realmrun_editor *ed, unsigned width,
                                 unsigned height, const char *title)
{
    if (!ed || width < REALMRUN_EDITOR_MIN_DIM || height < REALMRUN_EDITOR_MIN_DIM ||
        width > REALMRUN_EDITOR_MAX_DIM || height > REALMRUN_EDITOR_MAX_DIM)
        return REALMRUN_E_INVALID;
    memset(ed, 0, sizeof(*ed));
    size_t tiles = (size_t)width * height;
    ed->terrain = calloc(tiles, 1);
    ed->roads   = calloc(tiles, 1);
    if (!ed->terrain || !ed->roads) {
        realmrun_editor_free(ed);
        return REALMRUN_E_NOMEM;
    }
    ed->width = width;
    ed->height = height;
    ed->side_count = 2;
    snprintf(ed->title, sizeof(ed->title), "%s", (title && *title) ? title : "Custom Map");
    for (int s = 1; s < 8; s++)
        snprintf(ed->side_names[s], sizeof(ed->side_names[s]), "%s", k_ed_side_names[(s - 1) % 7]);

    (void)realmrun_editor_place_city(ed, 4, 4, 1, 2, "Highhold");
    (void)realmrun_editor_place_city(ed, width - 6, height - 6, 2, 2, "Ironrock");
    return REALMRUN_OK;
}

realmrun_err realmrun_editor_load(realmrun_editor *ed, const char *dir)
{
    if (!ed || !dir || !*dir) return REALMRUN_E_INVALID;
    realmrun_scenario *scn = NULL;
    realmrun_err e = realmrun_scenario_open(&scn, dir);
    if (e != REALMRUN_OK || !scn) return e ? e : REALMRUN_E_INVALID;

    const realmrun_map *m = realmrun_scenario_map(scn);
    if (!m || m->width < REALMRUN_EDITOR_MIN_DIM || m->height < REALMRUN_EDITOR_MIN_DIM ||
        m->width > REALMRUN_EDITOR_MAX_DIM || m->height > REALMRUN_EDITOR_MAX_DIM) {
        realmrun_scenario_close(scn);
        return REALMRUN_E_UNSUPPORTED;
    }

    memset(ed, 0, sizeof(*ed));
    size_t tiles = (size_t)m->width * m->height;
    ed->terrain = calloc(tiles, 1);
    ed->roads   = calloc(tiles, 1);
    if (!ed->terrain || !ed->roads) {
        realmrun_editor_free(ed);
        realmrun_scenario_close(scn);
        return REALMRUN_E_NOMEM;
    }
    ed->width = m->width;
    ed->height = m->height;

    /* Title from SCENARIO.DAT +0x38 */
    size_t slen = 0;
    const uint8_t *sblob = realmrun_scenario_blob(scn, REALMRUN_SCN_SCENARIO, &slen);
    if (sblob && slen >= 0x58) {
        size_t tlen = 0;
        while (tlen < 31 && sblob[0x38 + tlen] >= 32 && sblob[0x38 + tlen] < 127) {
            ed->title[tlen] = (char)sblob[0x38 + tlen];
            tlen++;
        }
        ed->title[tlen] = '\0';
    }
    if (!ed->title[0]) snprintf(ed->title, sizeof(ed->title), "Loaded Scenario");

    size_t tlen = 0;
    const uint8_t *trn = realmrun_scenario_blob(scn, REALMRUN_SCN_TERRAIN, &tlen);
    uint8_t terrain_slots[32];
    unsigned nslots = 0;
    if (trn && tlen >= ED_TRN_TAGS_OFF) {
        unsigned count = (unsigned)trn[0] | ((unsigned)trn[1] << 8);
        while (nslots < count && nslots < sizeof(terrain_slots) &&
               nslots < (tlen - ED_TRN_TAGS_OFF) / 9u)
            nslots++;

        int has_dwater = 0;
        for (unsigned slot = 0; slot < nslots && !has_dwater; slot++) {
            const char *tag = (const char *)trn + ED_TRN_TAGS_OFF + slot * 9u;
            for (unsigned i = 0; i + 4u <= 9u && tag[i]; i++) {
                if ((i + 6u <= 9u && strncasecmp(tag + i, "dwater", 6) == 0) ||
                    strncasecmp(tag + i, "dwtr", 4) == 0) {
                    has_dwater = 1;
                    break;
                }
            }
        }
        for (unsigned slot = 0; slot < nslots; slot++)
            terrain_slots[slot] = ed_terrain_class(trn + ED_TRN_TAGS_OFF + slot * 9u,
                                                  slot, has_dwater);
    }

    /* Map cells */
    for (unsigned y = 0; y < m->height; y++) {
        for (unsigned x = 0; x < m->width; x++) {
            const uint8_t *cell = realmrun_map_cell(m, x, y);
            size_t idx = (size_t)y * ed->width + x;
            if (!cell) continue;
            uint8_t slot0 = (uint8_t)(cell[REALMRUN_CELL_GRAPHIC] & 0x1Fu);
            uint8_t cls = slot0 < nslots ? terrain_slots[slot0] : cell[REALMRUN_CELL_CLASS] & 7u;
            uint8_t structure = cell[REALMRUN_CELL_STRUCTURE];
            if ((structure & 0x40u) != 0 && cls == REALMRUN_ED_PLAINS)
                cls = REALMRUN_ED_FOREST;
            ed->terrain[idx] = cls;
            ed->roads[idx] = ((structure & 0x3Fu) == 1u || cell[REALMRUN_CELL_ROAD] != 0u) ? 1u : 0u;
        }
    }

    /* Sides: support both slot-0 White Empire scenarios (74/112 official maps)
     * and 1-based scenarios without slot-0 active. */
    const realmrun_sides *sides = realmrun_scenario_sides(scn);
    int has_slot0 = (sides && realmrun_sides_active(sides, 0)) ? 1 : 0;
    int slot_to_ed[8] = {0};
    int ed_cnt = 0;
    if (has_slot0) {
        for (int s = 0; s < 8 && ed_cnt < 7; s++) {
            realmrun_side_record sr;
            if (sides && realmrun_sides_get(sides, s, &sr) == REALMRUN_OK && sr.active) {
                ed_cnt++;
                slot_to_ed[s] = ed_cnt;
                snprintf(ed->side_names[ed_cnt], sizeof(ed->side_names[ed_cnt]), "%.31s",
                         sr.name[0] ? sr.name : k_ed_side_names[(ed_cnt - 1) % 7]);
            }
        }
        for (int ds = ed_cnt + 1; ds < 8; ds++) {
            snprintf(ed->side_names[ds], sizeof(ed->side_names[ds]), "%s",
                     k_ed_side_names[(ds - 1) % 7]);
        }
    } else {
        for (int s = 1; s < 8; s++) {
            slot_to_ed[s] = s;
            snprintf(ed->side_names[s], sizeof(ed->side_names[s]), "%s",
                     k_ed_side_names[(s - 1) % 7]);
            realmrun_side_record sr;
            if (sides && realmrun_sides_get(sides, s, &sr) == REALMRUN_OK && sr.active) {
                ed_cnt = s;
                if (sr.name[0])
                    snprintf(ed->side_names[s], sizeof(ed->side_names[s]), "%.31s", sr.name);
            }
        }
    }
    ed->side_count = (ed_cnt >= 2) ? ed_cnt : 2;

    /* Cities */
    const realmrun_placement_table *ct = realmrun_scenario_cities(scn);
    if (ct) {
        for (size_t i = 0; i < ct->count && ed->city_count < REALMRUN_EDITOR_MAX_CITIES; i++) {
            realmrun_placement rp;
            if (realmrun_placement_get(ct, i, &rp) != REALMRUN_OK || !rp.raw) continue;
            realmrun_editor_city *c = &ed->cities[ed->city_count++];
            memset(c, 0, sizeof(*c));
            snprintf(c->name, sizeof(c->name), "%s", rp.name[0] ? rp.name : "Town");
            c->x = rp.x;
            c->y = rp.y;
            uint8_t def = rp.raw[ED_CITY_DEFENCE];
            c->defence = def == 0u ? 100u : (def >= 10u ? def : (uint8_t)(def <= 2u ? def * 100u : 200u));
            c->level   = (rp.raw[ED_CITY_LEVEL] >= 1 && rp.raw[ED_CITY_LEVEL] <= 4)
                             ? rp.raw[ED_CITY_LEVEL] : 1;
            c->income  = rp.raw[ED_CITY_INCOME] ? rp.raw[ED_CITY_INCOME] : 12;
            uint8_t ow = rp.raw[ED_CITY_OWNER];
            if (has_slot0) {
                if (ow == 8u) c->owner = 0u;
                else if (ow < 8u && slot_to_ed[ow] > 0 && slot_to_ed[ow] <= ed->side_count)
                    c->owner = (uint8_t)slot_to_ed[ow];
                else
                    c->owner = 0u;
            } else {
                c->owner = (ow <= (uint8_t)ed->side_count) ? ow : 0u;
            }
            realmrun_city parsed;
            if (realmrun_city_from_record(rp.raw, rp.name, rp.x, rp.y, &parsed) == REALMRUN_OK) {
                snprintf(c->prod, sizeof(c->prod), "%.8s", parsed.prod[0]);
                for (int k = 1; k < parsed.prod_count; k++)
                    snprintf(c->extra_prod[k - 1], sizeof(c->extra_prod[k - 1]),
                             "%.8s", parsed.prod[k]);
            }
            if (!c->prod[0]) snprintf(c->prod, sizeof(c->prod), "Infantry");
        }
    }

    /* Overlay authoritative CITY.INI ownership and production tags when present. */
    {
        size_t ilen = 0;
        const uint8_t *iblob = realmrun_scenario_blob(scn, REALMRUN_SCN_CITY_INI, &ilen);
        realmrun_ini_city_table itbl;
        if (iblob && ilen > 0 &&
            realmrun_ini_cities_parse(iblob, ilen, &itbl) == REALMRUN_OK &&
            (itbl.cap_count > 0 || itbl.city_count > 0)) {
            uint8_t claimed[REALMRUN_EDITOR_MAX_CITIES];
            memset(claimed, 0, sizeof(claimed));
            for (int ci = 0; ci < ed->city_count; ci++)
                ed->cities[ci].owner = 0u;
            for (int pass = 0; pass < 2; pass++) {
                uint16_t cnt = (pass == 0) ? itbl.cap_count : itbl.city_count;
                for (uint16_t i = 0; i < cnt; i++) {
                    realmrun_ini_city entry;
                    realmrun_err ie = (pass == 0)
                        ? realmrun_ini_cities_get_capital(&itbl, i, &entry)
                        : realmrun_ini_cities_get_city(&itbl, i, &entry);
                    if (ie != REALMRUN_OK || entry.chance < 50u) continue;
                    for (int ci = 0; ci < ed->city_count; ci++) {
                        if (!realmrun_ini_str_ieq(ed->cities[ci].name, entry.name))
                            continue;
                        if (pass == 0 || !claimed[ci]) {
                            uint8_t mapped = 0u;
                            if (entry.owner != 8u) {
                                if (has_slot0) {
                                    if (entry.owner < 8u && slot_to_ed[entry.owner] > 0 &&
                                        slot_to_ed[entry.owner] <= ed->side_count)
                                        mapped = (uint8_t)slot_to_ed[entry.owner];
                                } else if (entry.owner <= (uint8_t)ed->side_count) {
                                    mapped = (uint8_t)entry.owner;
                                }
                            }
                            if (mapped > 0u) {
                                ed->cities[ci].owner = mapped;
                                claimed[ci] = 1u;
                            }
                        }
                        realmrun_editor_city *c = &ed->cities[ci];
                        if (entry.prod[0][0])
                            snprintf(c->prod, sizeof(c->prod), "%.8s", entry.prod[0]);
                        for (int k = 1; k < REALMRUN_CITY_PROD_SLOTS; k++) {
                            if (entry.prod[k][0])
                                snprintf(c->extra_prod[k - 1], sizeof(c->extra_prod[k - 1]),
                                         "%.8s", entry.prod[k]);
                        }
                        break;
                    }
                }
            }
        }
    }

    /* Ruins & Sites */
    const realmrun_placement_table *rt = realmrun_scenario_ruins(scn);
    if (rt) {
        for (size_t i = 0; i < rt->count && ed->ruin_count < REALMRUN_EDITOR_MAX_RUINS; i++) {
            realmrun_placement rp;
            if (realmrun_placement_get(rt, i, &rp) != REALMRUN_OK) continue;
            realmrun_editor_ruin *r = &ed->ruins[ed->ruin_count++];
            snprintf(r->name, sizeof(r->name), "%s", rp.name[0] ? rp.name : "Ruin");
            r->x = rp.x;
            r->y = rp.y;
            r->type = (rp.raw && rp.raw[144] < 8u) ? rp.raw[144] : 0u;
        }
    }
    const realmrun_placement_table *st = realmrun_scenario_sites(scn);
    if (st) {
        for (size_t i = 0; i < st->count && ed->site_count < REALMRUN_EDITOR_MAX_SITES; i++) {
            realmrun_placement rp;
            if (realmrun_placement_get(st, i, &rp) != REALMRUN_OK) continue;
            realmrun_editor_site *si = &ed->sites[ed->site_count++];
            snprintf(si->name, sizeof(si->name), "%s", rp.name[0] ? rp.name : "Shrine");
            si->x = rp.x;
            si->y = rp.y;
            si->type = (rp.raw && rp.raw[144] < 8u) ? rp.raw[144] : 0u;
        }
    }

    realmrun_scenario_close(scn);
    return REALMRUN_OK;
}

void realmrun_editor_free(realmrun_editor *ed)
{
    if (!ed) return;
    free(ed->terrain);
    free(ed->roads);
    memset(ed, 0, sizeof(*ed));
}

realmrun_err realmrun_editor_paint_terrain(realmrun_editor *ed, unsigned cx,
                                           unsigned cy, int radius,
                                           uint8_t terr_slot)
{
    if (!ed || !ed->terrain || terr_slot >= REALMRUN_ED_TERR_COUNT)
        return REALMRUN_E_INVALID;
    if (cx >= ed->width || cy >= ed->height)
        return REALMRUN_E_OVERRUN;
    if (radius < 0) radius = 0;
    if (radius > 2) radius = 2;

    for (int dy = -radius; dy <= radius; dy++) {
        for (int dx = -radius; dx <= radius; dx++) {
            int nx = (int)cx + dx, ny = (int)cy + dy;
            if (nx < 0 || ny < 0 || (unsigned)nx >= ed->width || (unsigned)ny >= ed->height)
                continue;
            ed->terrain[(size_t)ny * ed->width + (unsigned)nx] = terr_slot;
            if (terr_slot == REALMRUN_ED_WATER || terr_slot == REALMRUN_ED_SHORE)
                ed->roads[(size_t)ny * ed->width + (unsigned)nx] = 0u;
        }
    }
    ed_polish_coast(ed);
    return REALMRUN_OK;
}

realmrun_err realmrun_editor_toggle_road(realmrun_editor *ed, unsigned x,
                                         unsigned y, int on)
{
    if (!ed || !ed->roads) return REALMRUN_E_INVALID;
    if (x >= ed->width || y >= ed->height) return REALMRUN_E_OVERRUN;
    if (on && !ed_is_land(ed, x, y)) return REALMRUN_E_INVALID;
    ed->roads[(size_t)y * ed->width + x] = on ? 1u : 0u;
    return REALMRUN_OK;
}

realmrun_err realmrun_editor_place_city(realmrun_editor *ed, unsigned x,
                                        unsigned y, uint8_t owner,
                                        uint8_t level, const char *name)
{
    if (!ed || !ed->terrain) return REALMRUN_E_INVALID;
    if (owner > (uint8_t)ed->side_count) return REALMRUN_E_INVALID;
    if (level < 1 || level > 4) level = 1;

    int existing = -1;
    for (int i = 0; i < ed->city_count; i++) {
        if (ed->cities[i].x == x && ed->cities[i].y == y) {
            existing = i;
            break;
        }
    }
    if (!ed_city_footprint_ok(ed, x, y, existing))
        return REALMRUN_E_INVALID;

    realmrun_editor_city *c = NULL;
    if (existing >= 0) {
        c = &ed->cities[existing];
    } else {
        if (ed->city_count >= REALMRUN_EDITOR_MAX_CITIES)
            return REALMRUN_E_OVERRUN;
        c = &ed->cities[ed->city_count++];
        memset(c, 0, sizeof(*c));
    }

    c->x = (uint16_t)x;
    c->y = (uint16_t)y;
    c->owner = owner;
    c->level = level;
    c->defence = (level >= 3u) ? 200u : 100u;
    c->income = (uint8_t)(10 + level * 3);
    if (name && *name)
        snprintf(c->name, sizeof(c->name), "%s", name);
    else if (!c->name[0]) {
        unsigned cid = (unsigned)ed->city_count % 1000u;
        snprintf(c->name, sizeof(c->name), "Citadel %u", cid);
    }
    if (!c->prod[0])
        snprintf(c->prod, sizeof(c->prod), "%s", k_ed_prod_tags[ed->city_count % 4]);
    return REALMRUN_OK;
}

int realmrun_editor_remove_city_at(realmrun_editor *ed, unsigned x, unsigned y)
{
    if (!ed) return 0;
    for (int i = 0; i < ed->city_count; i++) {
        unsigned cx = ed->cities[i].x, cy = ed->cities[i].y;
        if (x >= cx && x <= cx + 1 && y >= cy && y <= cy + 1) {
            for (int j = i; j + 1 < ed->city_count; j++)
                ed->cities[j] = ed->cities[j + 1];
            ed->city_count--;
            return 1;
        }
    }
    return 0;
}

realmrun_err realmrun_editor_place_ruin(realmrun_editor *ed, unsigned x,
                                        unsigned y, uint8_t type,
                                        const char *name)
{
    if (!ed || !ed->terrain) return REALMRUN_E_INVALID;
    if (!ed_is_land(ed, x, y)) return REALMRUN_E_INVALID;
    for (int i = 0; i < ed->ruin_count; i++) {
        if (ed->ruins[i].x == x && ed->ruins[i].y == y) {
            ed->ruins[i].type = type;
            if (name && *name)
                snprintf(ed->ruins[i].name, sizeof(ed->ruins[i].name), "%s", name);
            return REALMRUN_OK;
        }
    }
    if (ed->ruin_count >= REALMRUN_EDITOR_MAX_RUINS) return REALMRUN_E_OVERRUN;
    realmrun_editor_ruin *r = &ed->ruins[ed->ruin_count++];
    memset(r, 0, sizeof(*r));
    r->x = (uint16_t)x;
    r->y = (uint16_t)y;
    r->type = type;
    snprintf(r->name, sizeof(r->name), "%s",
             (name && *name) ? name : "Ancient Ruin");
    return REALMRUN_OK;
}

int realmrun_editor_remove_ruin_at(realmrun_editor *ed, unsigned x, unsigned y)
{
    if (!ed) return 0;
    for (int i = 0; i < ed->ruin_count; i++) {
        if (ed->ruins[i].x == x && ed->ruins[i].y == y) {
            for (int j = i; j + 1 < ed->ruin_count; j++)
                ed->ruins[j] = ed->ruins[j + 1];
            ed->ruin_count--;
            return 1;
        }
    }
    return 0;
}

realmrun_err realmrun_editor_place_site(realmrun_editor *ed, unsigned x,
                                        unsigned y, uint8_t type,
                                        const char *name)
{
    if (!ed || !ed->terrain) return REALMRUN_E_INVALID;
    if (!ed_is_land(ed, x, y)) return REALMRUN_E_INVALID;
    for (int i = 0; i < ed->site_count; i++) {
        if (ed->sites[i].x == x && ed->sites[i].y == y) {
            ed->sites[i].type = type;
            if (name && *name)
                snprintf(ed->sites[i].name, sizeof(ed->sites[i].name), "%s", name);
            return REALMRUN_OK;
        }
    }
    if (ed->site_count >= REALMRUN_EDITOR_MAX_SITES) return REALMRUN_E_OVERRUN;
    realmrun_editor_site *s = &ed->sites[ed->site_count++];
    memset(s, 0, sizeof(*s));
    s->x = (uint16_t)x;
    s->y = (uint16_t)y;
    s->type = type;
    snprintf(s->name, sizeof(s->name), "%s",
             (name && *name) ? name : "Sacred Temple");
    return REALMRUN_OK;
}

int realmrun_editor_remove_site_at(realmrun_editor *ed, unsigned x, unsigned y)
{
    if (!ed) return 0;
    for (int i = 0; i < ed->site_count; i++) {
        if (ed->sites[i].x == x && ed->sites[i].y == y) {
            for (int j = i; j + 1 < ed->site_count; j++)
                ed->sites[j] = ed->sites[j + 1];
            ed->site_count--;
            return 1;
        }
    }
    return 0;
}

realmrun_err realmrun_editor_validate(const realmrun_editor *ed, char *err_buf,
                                      size_t err_cap)
{
    if (err_buf && err_cap > 0) err_buf[0] = '\0';
    if (!ed || !ed->terrain || !ed->roads ||
        ed->width < REALMRUN_EDITOR_MIN_DIM || ed->height < REALMRUN_EDITOR_MIN_DIM ||
        ed->width > REALMRUN_EDITOR_MAX_DIM || ed->height > REALMRUN_EDITOR_MAX_DIM) {
        if (err_buf && err_cap) snprintf(err_buf, err_cap, "Invalid map dimensions");
        return REALMRUN_E_INVALID;
    }
    if (ed->side_count < 2 || ed->side_count > 7) {
        if (err_buf && err_cap) snprintf(err_buf, err_cap, "Side count must be 2..7");
        return REALMRUN_E_INVALID;
    }
    int owned[8] = {0};
    for (int i = 0; i < ed->city_count; i++) {
        const realmrun_editor_city *c = &ed->cities[i];
        if (!ed_city_footprint_ok(ed, c->x, c->y, i)) {
            if (err_buf && err_cap)
                snprintf(err_buf, err_cap, "City '%s' footprint invalid at (%u,%u)",
                         c->name, c->x, c->y);
            return REALMRUN_E_INVALID;
        }
        if (c->owner > (uint8_t)ed->side_count) {
            if (err_buf && err_cap)
                snprintf(err_buf, err_cap, "City '%s' belongs to inactive side %u",
                         c->name, (unsigned)c->owner);
            return REALMRUN_E_INVALID;
        }
        owned[c->owner]++;
    }
    for (int s = 1; s <= ed->side_count; s++) {
        if (owned[s] < 1) {
            if (err_buf && err_cap)
                snprintf(err_buf, err_cap, "Side %d needs at least 1 starting city", s);
            return REALMRUN_E_INVALID;
        }
    }
    for (int i = 0; i < ed->ruin_count; i++) {
        if (!ed_is_land(ed, ed->ruins[i].x, ed->ruins[i].y)) {
            if (err_buf && err_cap)
                snprintf(err_buf, err_cap, "Ruin '%s' must sit on land", ed->ruins[i].name);
            return REALMRUN_E_INVALID;
        }
    }
    for (int i = 0; i < ed->site_count; i++) {
        if (!ed_is_land(ed, ed->sites[i].x, ed->sites[i].y)) {
            if (err_buf && err_cap)
                snprintf(err_buf, err_cap, "Site '%s' must sit on land", ed->sites[i].name);
            return REALMRUN_E_INVALID;
        }
    }
    return REALMRUN_OK;
}

static void ed_fill_bmp_palette(uint8_t *pal)
{
    memset(pal, 0, 256 * 4);
    for (unsigned s = 0; s < REALMRUN_ED_TERR_COUNT; s++) {
        for (unsigned k = 0; k < 7; k++) {
            unsigned idx = ED_PAL_TERRCOL_BASE + s * 7u + k;
            double f = 1.0 - 0.06 * (double)k;
            pal[idx * 4 + 0] = (uint8_t)(k_ed_terr_rgb[s][2] * f);
            pal[idx * 4 + 1] = (uint8_t)(k_ed_terr_rgb[s][1] * f);
            pal[idx * 4 + 2] = (uint8_t)(k_ed_terr_rgb[s][0] * f);
        }
    }
    pal[ED_PAL_CITY * 4 + 0] = 240; pal[ED_PAL_CITY * 4 + 1] = 240; pal[ED_PAL_CITY * 4 + 2] = 240;
    pal[ED_PAL_RUIN * 4 + 0] = 50;  pal[ED_PAL_RUIN * 4 + 1] = 70;  pal[ED_PAL_RUIN * 4 + 2] = 160;
    pal[ED_PAL_SITE * 4 + 0] = 220; pal[ED_PAL_SITE * 4 + 1] = 210; pal[ED_PAL_SITE * 4 + 2] = 90;
}

realmrun_err realmrun_editor_save(const realmrun_editor *ed, const char *out_dir)
{
    if (!ed || !out_dir || !*out_dir) return REALMRUN_E_INVALID;
    realmrun_err e = realmrun_editor_validate(ed, NULL, 0);
    if (e != REALMRUN_OK) return e;

    unsigned w = ed->width, h = ed->height;
    unsigned stride = 1;
    while (stride < w) stride <<= 1;

    if (ed_mkdir_p(out_dir) != 0) return REALMRUN_E_IO;
#ifdef _WIN32
    ed_win_dir dir;
    dir.dir_h = rr_win_open_directory(out_dir, 0, dir.dir_w);
    if (dir.dir_h == INVALID_HANDLE_VALUE) return REALMRUN_E_IO;
    const ed_win_dir *dfd = &dir;
    e = ed_scan_targets(dfd, 0);
    if (e != REALMRUN_OK) { CloseHandle(dir.dir_h); return e; }
#else
    int dfd = open(out_dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
    if (dfd < 0) return REALMRUN_E_IO;
    if (flock(dfd, LOCK_EX) != 0) { close(dfd); return REALMRUN_E_IO; }
#endif

    /* Structure overlay grid for MAP.DAT and BMPs */
    uint8_t *struc = calloc((size_t)w * h, 1);
#ifdef _WIN32
    if (!struc) { CloseHandle(dir.dir_h); return REALMRUN_E_NOMEM; }
#else
    if (!struc) { close(dfd); return REALMRUN_E_NOMEM; }
#endif
    uint8_t *city_fp = calloc((size_t)w * h, 1);
#ifdef _WIN32
    if (!city_fp) { free(struc); CloseHandle(dir.dir_h); return REALMRUN_E_NOMEM; }
#else
    if (!city_fp) { free(struc); close(dfd); return REALMRUN_E_NOMEM; }
#endif
    for (int i = 0; i < ed->city_count; i++) {
        if (ed->cities[i].x >= w || ed->cities[i].y >= h) continue;
        struc[(size_t)ed->cities[i].y * w + ed->cities[i].x] = REALMRUN_STRUCT_CITY;
        for (unsigned dy = 0; dy < 2; dy++)
            for (unsigned dx = 0; dx < 2; dx++) {
                unsigned cx = ed->cities[i].x + dx;
                unsigned cy = ed->cities[i].y + dy;
                if (cx < w && cy < h) city_fp[(size_t)cy * w + cx] = 1u;
            }
    }
    for (int i = 0; i < ed->ruin_count; i++) {
        if (ed->ruins[i].x < w && ed->ruins[i].y < h)
            struc[(size_t)ed->ruins[i].y * w + ed->ruins[i].x] = REALMRUN_STRUCT_RUIN;
    }
    for (int i = 0; i < ed->site_count; i++) {
        if (ed->sites[i].x < w && ed->sites[i].y < h)
            struc[(size_t)ed->sites[i].y * w + ed->sites[i].x] = REALMRUN_STRUCT_SITE;
    }

    /* 1. MAP.DAT */
    {
        size_t cbytes = (size_t)stride * h * REALMRUN_MAP_CELL;
        uint8_t *buf = calloc(REALMRUN_MAP_HEADER + cbytes, 1);
        if (!buf) { e = REALMRUN_E_NOMEM; goto out; }
        ed_put_u16(buf + 0, (uint16_t)w);
        ed_put_u16(buf + 2, (uint16_t)h);
        ed_put_u16(buf + 4, (uint16_t)stride);
        unsigned lg = 0, s = stride;
        while (s > 1) { s >>= 1; lg++; }
        ed_put_u16(buf + 6, (uint16_t)lg);
        ed_put_u16(buf + 8, (uint16_t)(stride * h));
        ed_put_u16(buf + 10, REALMRUN_MAP_MINI_H);
        ed_put_u16(buf + 12, REALMRUN_MAP_MINI_W);
        uint8_t *cells = buf + REALMRUN_MAP_HEADER;
        for (unsigned y = 0; y < h; y++) {
            for (unsigned x = 0; x < w; x++) {
                size_t src = (size_t)y * w + x;
                size_t dst = ((size_t)y * stride + x) * REALMRUN_MAP_CELL;
                uint8_t t = ed->terrain[src];
                unsigned sub = ed_terrain_subtile(ed, x, y, t);
                /* TERRAIN.DAT is always written alongside MAP.DAT so slot0 and
                 * from_terrain readers get the terrain slot from cell[0] & 0x1Fu.
                 * Bits 5..9 across cell[0..1] carry the subtile index in the
                 * original 1998 W3DLR format. */
                uint16_t w0 = (uint16_t)((t & 0x1Fu) | ((sub & 0x1Fu) << 5));
                ed_put_u16(cells + dst, w0);
                cells[dst + REALMRUN_CELL_AREA]      = 0u;
                cells[dst + REALMRUN_CELL_STRUCTURE] = struc[src];
                if (struc[src] != 0u) continue;
                if (ed->terrain[src] == REALMRUN_ED_FOREST && !city_fp[src]) {
                    cells[dst + REALMRUN_CELL_STRUCTURE] = 0x40u;
                    cells[dst + 6u] = (uint8_t)((sub & 0x1Fu) << 3);
                }
                if (ed->roads[src] && !city_fp[src]) {
                    static const uint8_t road_subtile[16] = {
                        0, 26, 25, 16, 27, 2, 8, 6,
                        24, 17, 1, 3, 9, 5, 4, 0
                    };
                    unsigned mask = 0;
                    if (y > 0 && (ed->roads[src - w] || city_fp[src - w])) mask |= 1u;
                    if (x + 1 < w && (ed->roads[src + 1] || city_fp[src + 1])) mask |= 2u;
                    if (y + 1 < h && (ed->roads[src + w] || city_fp[src + w])) mask |= 4u;
                    if (x > 0 && (ed->roads[src - 1] || city_fp[src - 1])) mask |= 8u;
                    unsigned rsub;
                    if (!ed_is_land(ed, x, y)) {
                        if ((mask & 10u) != 0u &&
                            ((mask & 5u) == 0u || (mask & 10u) == 10u)) {
                            int lw = x > 0 && ed_is_land(ed, x - 1, y);
                            int le = x + 1 < w && ed_is_land(ed, x + 1, y);
                            rsub = (lw && le) ? 28u : (lw ? 14u : (le ? 15u : 28u));
                        } else {
                            int ln = y > 0 && ed_is_land(ed, x, y - 1);
                            int ls = y + 1 < h && ed_is_land(ed, x, y + 1);
                            rsub = (ln && ls) ? 29u : (ln ? 23u : (ls ? 22u : 29u));
                        }
                    } else {
                        rsub = road_subtile[mask];
                        if (mask == 5u && ((x + y) & 1u)) rsub = 31u;
                        if (mask == 10u && ((x + y) & 1u)) rsub = 30u;
                    }
                    cells[dst + REALMRUN_CELL_STRUCTURE] |= 1u;
                    ed_put_u16(cells + dst + 8u, (uint16_t)(0x0010u | (rsub << 5)));
                }
            }
        }
        e = ed_write_file(dfd, "MAP.DAT", buf, REALMRUN_MAP_HEADER + cbytes);
        free(buf);
        if (e != REALMRUN_OK) goto out;
    }

    /* 2. CITY.DAT */
    {
        size_t len = 2u + (size_t)ed->city_count * ED_CITY_STRIDE;
        uint8_t *buf = calloc(len, 1);
        if (!buf) { e = REALMRUN_E_NOMEM; goto out; }
        ed_put_u16(buf, (uint16_t)ed->city_count);
        for (int i = 0; i < ed->city_count; i++) {
            uint8_t *rec = buf + 2u + (size_t)i * ED_CITY_STRIDE;
            const realmrun_editor_city *c = &ed->cities[i];
            ed_put_str(rec, 0, REALMRUN_SCN_NAME, c->name);
            ed_put_u16(rec + REALMRUN_CITY_X, c->x);
            ed_put_u16(rec + REALMRUN_CITY_Y, c->y);
            rec[ED_CITY_DEFENCE] = c->defence ? c->defence : 100u;
            rec[ED_CITY_LEVEL]   = c->level ? c->level : 1u;
            rec[ED_CITY_INCOME]  = c->income ? c->income : 12u;
            rec[ED_CITY_STYLE]   = (uint8_t)(i & 3);
            rec[ED_CITY_OWNER]   = c->owner;
            ed_put_str(rec + ED_CITY_PROD, 0, 9, c->prod[0] ? c->prod : "Infantry");
            for (int k = 0; k < REALMRUN_CITY_PROD_SLOTS - 1; k++) {
                if (c->extra_prod[k][0])
                    ed_put_str(rec + ED_CITY_PROD, (size_t)(k + 1) * 9u, 9u,
                               c->extra_prod[k]);
            }
        }
        e = ed_write_file(dfd, "CITY.DAT", buf, len);
        free(buf);
        if (e != REALMRUN_OK) goto out;
    }

    /* 3. RUIN.DAT */
    {
        size_t len = 2u + (size_t)ed->ruin_count * ED_RUIN_STRIDE;
        uint8_t *buf = calloc(len, 1);
        if (!buf) { e = REALMRUN_E_NOMEM; goto out; }
        ed_put_u16(buf, (uint16_t)ed->ruin_count);
        for (int i = 0; i < ed->ruin_count; i++) {
            uint8_t *rec = buf + 2u + (size_t)i * ED_RUIN_STRIDE;
            ed_put_str(rec, 0, REALMRUN_SCN_NAME, ed->ruins[i].name);
            ed_put_u16(rec + REALMRUN_RUIN_X, ed->ruins[i].x);
            ed_put_u16(rec + REALMRUN_RUIN_Y, ed->ruins[i].y);
            rec[144] = ed->ruins[i].type;
        }
        e = ed_write_file(dfd, "RUIN.DAT", buf, len);
        free(buf);
        if (e != REALMRUN_OK) goto out;
    }

    /* 4. SITE.DAT */
    {
        size_t len = 2u + (size_t)ed->site_count * ED_SITE_STRIDE;
        uint8_t *buf = calloc(len, 1);
        if (!buf) { e = REALMRUN_E_NOMEM; goto out; }
        ed_put_u16(buf, (uint16_t)ed->site_count);
        for (int i = 0; i < ed->site_count; i++) {
            uint8_t *rec = buf + 2u + (size_t)i * ED_SITE_STRIDE;
            ed_put_str(rec, 0, REALMRUN_SCN_NAME, ed->sites[i].name);
            ed_put_u16(rec + REALMRUN_SITE_X, ed->sites[i].x);
            ed_put_u16(rec + REALMRUN_SITE_Y, ed->sites[i].y);
            rec[144] = ed->sites[i].type;
        }
        e = ed_write_file(dfd, "SITE.DAT", buf, len);
        free(buf);
        if (e != REALMRUN_OK) goto out;
    }

    /* 5. SIDES.DAT */
    {
        uint8_t *buf = calloc(REALMRUN_SIDES_SIZE, 1);
        if (!buf) { e = REALMRUN_E_NOMEM; goto out; }
        for (int s = 0; s < REALMRUN_SIDES_SLOTS; s++) {
            uint8_t *rec = buf + (size_t)s * REALMRUN_SIDES_RECORD;
            if (s >= 1 && s <= ed->side_count) {
                rec[REALMRUN_SIDE_OFF_ACTIVE] = 1u;
                ed_put_str(rec, REALMRUN_SIDE_OFF_NAME, REALMRUN_SIDE_NAME, ed->side_names[s]);
                ed_put_str(rec, REALMRUN_SIDE_OFF_DESC, REALMRUN_SIDE_DESC, "Custom scenario side.");
                ed_put_str(rec, REALMRUN_SIDE_OFF_TITLE, REALMRUN_SIDE_TITLE, "Warlord");
                ed_put_u16(rec + REALMRUN_SIDE_OFF_ARMY_COUNT, 4);
            } else if (s == REALMRUN_SIDES_NEUTRAL_SLOT) {
                rec[REALMRUN_SIDE_OFF_ACTIVE] = 1u;
                ed_put_str(rec, REALMRUN_SIDE_OFF_NAME, REALMRUN_SIDE_NAME, "Neutrals");
                ed_put_str(rec, REALMRUN_SIDE_OFF_TITLE, REALMRUN_SIDE_TITLE, "Neutrals");
            }
        }
        e = ed_write_file(dfd, "SIDES.DAT", buf, REALMRUN_SIDES_SIZE);
        free(buf);
        if (e != REALMRUN_OK) goto out;
    }

    /* 6. TERRAIN.DAT */
    {
        uint8_t *buf = calloc(REALMRUN_TERRAIN_SIZE, 1);
        if (!buf) { e = REALMRUN_E_NOMEM; goto out; }
        ed_put_u16(buf + ED_TRN_COUNT_OFF, REALMRUN_ED_TERR_COUNT);
        for (unsigned s = 0; s < REALMRUN_ED_TERR_COUNT; s++) {
            ed_put_str(buf, ED_TRN_TAGS_OFF + (size_t)s * 9u, 9, k_ed_terr_stems[s]);
            ed_put_u16(buf + ED_TRN_COSTS_OFF + (size_t)s * 2u, k_ed_terr_costs[s]);
        }
        ed_put_str(buf, ED_TRN_ROAD_OFF, 9, "road0");
        ed_put_str(buf, ED_TRN_ROADP_OFF, 9, "road0_p");
        ed_put_str(buf, ED_TRN_WOODS_OFF, 9, "woods0");
        ed_put_str(buf, ED_TRN_NAVAL_OFF, 9, "ship");
        ed_put_str(buf, ED_TRN_FLY_OFF, 9, "wings");
        e = ed_write_file(dfd, "TERRAIN.DAT", buf, REALMRUN_TERRAIN_SIZE);
        free(buf);
        if (e != REALMRUN_OK) goto out;
    }

    /* 7. TERRCOL.DAT */
    {
        uint8_t *buf = calloc(REALMRUN_TERRCOL_SIZE, 1);
        if (!buf) { e = REALMRUN_E_NOMEM; goto out; }
        for (unsigned s = 0; s < REALMRUN_ED_TERR_COUNT; s++) {
            uint8_t *rec = buf + REALMRUN_TERRCOL_HEADER + (size_t)s * REALMRUN_TERRCOL_STRIDE;
            for (unsigned k = 0; k < REALMRUN_TERRCOL_RAMP; k++)
                ed_put_u16(rec + (size_t)k * 2u, (uint16_t)(ED_PAL_TERRCOL_BASE + s * 7u + k));
        }
        e = ed_write_file(dfd, "TERRCOL.DAT", buf, REALMRUN_TERRCOL_SIZE);
        free(buf);
        if (e != REALMRUN_OK) goto out;
    }

    /* 8-10. SCENARIO.DAT, ITEM.DAT, MISC.DAT */
    {
        uint8_t *scn  = calloc(REALMRUN_SCENARIO_MIN, 1);
        uint8_t *item = calloc(REALMRUN_ITEM_SIZE, 1);
        uint8_t *misc = calloc(REALMRUN_MISC_SIZE, 1);
        if (!scn || !item || !misc) {
            free(scn); free(item); free(misc);
            e = REALMRUN_E_NOMEM; goto out;
        }
        ed_put_u16(scn + 0x19, (uint16_t)w);
        ed_put_u16(scn + 0x1b, (uint16_t)h);
        ed_put_str(scn, 0x38, 32, ed->title);
        e = ed_write_file(dfd, "SCENARIO.DAT", scn, REALMRUN_SCENARIO_MIN);
        if (e == REALMRUN_OK) e = ed_write_file(dfd, "ITEM.DAT", item, REALMRUN_ITEM_SIZE);
        if (e == REALMRUN_OK) e = ed_write_file(dfd, "MISC.DAT", misc, REALMRUN_MISC_SIZE);
        free(scn); free(item); free(misc);
        if (e != REALMRUN_OK) goto out;
    }

    /* 11-12. STRAT_L.BMP & STRAT_S.BMP */
    {
        static const struct { unsigned mw, mh; const char *name; } k_mm[2] = {
            { REALMRUN_STRAT_L_W, REALMRUN_STRAT_L_H, "STRAT_L.BMP" },
            { REALMRUN_STRAT_S_W, REALMRUN_STRAT_S_H, "STRAT_S.BMP" }
        };
        for (int m = 0; m < 2; m++) {
            unsigned mw = k_mm[m].mw, mh = k_mm[m].mh;
            size_t row = ((size_t)mw + 3u) & ~(size_t)3u;
            size_t len = 54u + 256u * 4u + row * mh;
            uint8_t *b = calloc(len, 1);
            if (!b) { e = REALMRUN_E_NOMEM; goto out; }
            memcpy(b, "BM", 2);
            ed_put_u32(b + 2, (uint32_t)len);
            ed_put_u32(b + 10, 54u + 256u * 4u);
            ed_put_u32(b + 14, 40u);
            ed_put_u32(b + 18, mw);
            ed_put_u32(b + 22, mh);
            ed_put_u16(b + 26, 1u);
            ed_put_u16(b + 28, 8u);
            ed_fill_bmp_palette(b + 54);
            uint8_t *px = b + 54u + 256u * 4u;
            for (unsigned my = 0; my < mh; my++) {
                for (unsigned mx = 0; mx < mw; mx++) {
                    unsigned tx = mx * w / mw, ty = my * h / mh;
                    if (tx >= w) tx = w - 1;
                    if (ty >= h) ty = h - 1;
                    size_t cell = (size_t)ty * w + tx;
                    uint8_t idx;
                    if (struc[cell] == REALMRUN_STRUCT_CITY) idx = ED_PAL_CITY;
                    else if (struc[cell] == REALMRUN_STRUCT_RUIN) idx = ED_PAL_RUIN;
                    else if (struc[cell] == REALMRUN_STRUCT_SITE) idx = ED_PAL_SITE;
                    else idx = (uint8_t)(ED_PAL_TERRCOL_BASE + ed->terrain[cell] * 7u + 2u);
                    px[(size_t)(mh - 1u - my) * row + mx] = idx;
                }
            }
            e = ed_write_file(dfd, k_mm[m].name, b, len);
            free(b);
            if (e != REALMRUN_OK) goto out;
        }
    }

    /* Provenance marker */
    {
        char txt[256];
        int nw = snprintf(txt, sizeof(txt),
                          "realmrun map editor\ntitle %s\nsize %ux%u\nsides %d\ncities %d\nruins %d\nsites %d\n",
                          ed->title, w, h, ed->side_count, ed->city_count, ed->ruin_count, ed->site_count);
        if (nw <= 0 || (size_t)nw >= sizeof(txt)) { e = REALMRUN_E_IO; goto out; }
        e = ed_write_file(dfd, "EDITOR.TXT", (const uint8_t *)txt, (size_t)nw);
    }

out:
    if (e == REALMRUN_OK) e = ed_remove_ini_overrides(dfd);
    free(city_fp);
    free(struc);
#ifdef _WIN32
    CloseHandle(dir.dir_h);
#else
    close(dfd);
#endif
    return e;
}

int realmrun_editor_user_scenarios_dir(char *out_buf, size_t cap)
{
    if (!out_buf || cap == 0) return 0;
    const char *xdg = getenv("XDG_DATA_HOME");
    if (xdg && xdg[0]) {
        int n = snprintf(out_buf, cap, "%s/realmrun/scenarios", xdg);
        return (n > 0 && (size_t)n < cap);
    }
    const char *home = getenv("HOME");
    if (!home || !home[0]) return 0;
    int n = snprintf(out_buf, cap, "%s/.local/share/realmrun/scenarios", home);
    return (n > 0 && (size_t)n < cap);
}
