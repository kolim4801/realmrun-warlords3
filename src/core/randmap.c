/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Synthetic random-map generator (P1-RANDOM-MAP).
 *
 * Clean-room: every container constant below is a measured S-M4-01/S-M4-02
 * invariant (see scenario.h / movement.c / frontend_session.c); every creative
 * choice — landform shapes, terrain mix, name syllables, minimap palette — is
 * this port's own design. Nothing here reads or mimics original scenario
 * data. Same options + seed => byte-identical output (regression-tested). */

#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif
#if defined(_WIN32) && !defined(_WIN32_WINNT)
#define _WIN32_WINNT 0x0600
#endif

#include "randmap.h"

#ifdef _WIN32
#include "platform_mkdir.h"
#include "win_scn_io.h"
#else
#include <dirent.h>
#include <sys/file.h>
#include <errno.h>
#include <fcntl.h>
#endif
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#endif

#include "map_render.h"
#include "rng.h"
#include "scenario.h"

/* ------------------------------------------------------------------ */
/* Generator-owned design constants                                    */
/* ------------------------------------------------------------------ */

/* Terrain type slots written to TERRAIN.DAT. The stems double as tile-art
 * stems (frontend_session.c k_def_terr defaults) and are matched by the
 * movement layer's own tag rules: mount enters at its measured cost cell,
 * water/shore are the naval layer, the rest walk. */
enum {
    T_PLAINS = 0, T_FOREST, T_HILLS, T_MOUNT, T_SWAMP, T_DESERT,
    T_WATER, T_SHORE, T_SLOT_COUNT
};

static const char k_terr_stems[T_SLOT_COUNT][9] = {
    "plains0", "forest0", "hills0", "mntn0",
    "marsh0", "dsrtpln0", "dwater0", "water0"
};
/* u16 cost cells (the 1..9 scale the movement reader accepts). */
static const uint16_t k_terr_costs[T_SLOT_COUNT] = { 1, 4, 2, 4, 6, 6, 1, 1 };

/* Land-tile class mix per landform (cumulative %% thresholds, own design):
 * plains / forest / hills / mount / swamp / desert. */
static const int k_mix[4][6] = {
    /* CONTINENTS  */ { 58, 76, 88, 92, 97, 100 },
    /* ARCHIPELAGO */ { 66, 82, 93, 96, 100, 100 },
    /* PANGAEA     */ { 55, 72, 84, 89, 94, 100 },
    /* HIGHLANDS   */ { 34, 50, 80, 94, 100, 100 }
};

static const char *const k_landform_names[4] = {
    "Random Continents", "Random Archipelago",
    "Random Pangaea", "Random Highlands"
};
static const char *const k_side_names[7] = {
    "Crimson Pact", "Iron League", "Amber Host", "Verdant Ring",
    "Azure Order", "Umbral Court", "Golden Flame"
};
static const char *const k_prod_tags[6] = {
    "Militia", "Infantry", "Pikemen", "Cavalry", "Archers", "Knights"
};
static const char *const k_name_pre[16] = {
    "Nor", "Kar", "Vel", "Dun", "Ash", "Bran", "Gil", "Mor", "Tor", "El",
    "Fal", "Grim", "Hal", "Ost", "Sel", "Thal"
};
static const char *const k_name_suf[12] = {
    "holm", "gard", "ford", "dale", "burg", "haven",
    "stead", "march", "wick", "fell", "moor", "rock"
};

/* Minimap palette: TERRCOL ramps index 16 + slot*7 + shade; structure markers
 * sit at fixed high indices. All colours are the generator's own. */
#define PAL_TERRCOL_BASE 16
#define PAL_CITY         200
#define PAL_RUIN         201
#define PAL_SITE         202

static const uint8_t k_terr_rgb[T_SLOT_COUNT][3] = {
    { 90, 150, 70 }, { 40, 95, 50 }, { 125, 110, 75 }, { 140, 140, 145 },
    { 95, 125, 95 }, { 205, 185, 120 }, { 30, 65, 125 }, { 70, 130, 170 }
};
static const uint8_t k_city_rgb[3] = { 240, 240, 240 };
static const uint8_t k_ruin_rgb[3] = { 160, 70, 50 };
static const uint8_t k_site_rgb[3] = { 225, 185, 85 };

/* ------------------------------------------------------------------ */
/* Deterministic PRNG facade                                           */
/* ------------------------------------------------------------------ */

typedef struct {
    realmrun_rng r;
} rmap_rng;

static void rmap_seed(rmap_rng *g, uint32_t seed)
{
    /* Avalanche so nearby seeds diverge immediately; the exact constant is
     * this generator's own choice (Knuth MMH). */
    realmrun_rng_seed(&g->r,
                      (uint64_t)seed * 6364136223846793005ULL + 1442695040888963407ULL);
}

static uint32_t rmap_u32(rmap_rng *g)
{
    return (uint32_t)(realmrun_rng_next_u64(&g->r) >> 11);
}

static unsigned rmap_range(rmap_rng *g, unsigned n) /* uniform-ish 0..n-1 */
{
    return n ? (unsigned)(rmap_u32(g) % n) : 0;
}

/* ------------------------------------------------------------------ */
/* Scenario layout constants (measured, S-M4-01/02)                    */
/* ------------------------------------------------------------------ */

#define CELL_AREA     REALMRUN_CELL_AREA
#define CELL_STRUCT   REALMRUN_CELL_STRUCTURE
#define RUIN_STRUCT   2 /* map_render.h structure codes: 2 = ruin */

#define CITY_STRIDE   208
#define CITY_DEFENCE  160
#define CITY_LEVEL    166
#define CITY_INCOME   167
#define CITY_STYLE    168
#define CITY_OWNER    169
#define CITY_PROD     170
#define RUIN_STRIDE   192
#define RANDMAP_HEADER "realmrun random map\n"

/* TERRAIN.DAT offsets (movement.c P2-TERRAIN-MASKS measurements). */
#define TRN_COUNT_OFF    0
#define TRN_TAGS_OFF     6    /* 22 x char[9] */
#define TRN_COSTS_OFF    204  /* 22 x u16 */
#define TRN_ROAD_OFF     248  /* char[9] "road0"   */
#define TRN_ROADP_OFF    257  /* char[9] "road0_p" */
#define TRN_WOODS_OFF    266  /* char[9] "woods0"  */
#define TRN_NAVAL_OFF    434  /* char[9] naval token  */
#define TRN_FLY_OFF      443  /* char[9] flying token */

static void put_u16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)(v >> 8);
}

static void put_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void put_str(uint8_t *rec, size_t off, size_t slot, const char *s)
{
    memset(rec + off, 0, slot);
    size_t n = strlen(s);
    if (n >= slot) n = slot - 1;
    memcpy(rec + off, s, n);
}

#ifdef _WIN32
typedef struct {
    HANDLE dir_h;
    wchar_t dir_w[RR_WIN_PATH_CAP];
    struct {
        HANDLE file;
        const char *name;
    } staged[13];
    size_t n_staged;
} rmap_win_dir;

static realmrun_err validate_output_dir(rmap_win_dir *dfd)
{
    static const wchar_t *const k_out_files[] = {
        L"MAP.DAT", L"CITY.DAT", L"RUIN.DAT", L"SITE.DAT", L"TERRAIN.DAT",
        L"TERRCOL.DAT", L"ITEM.DAT", L"MISC.DAT", L"SIDES.DAT",
        L"SCENARIO.DAT", L"STRAT_L.BMP", L"STRAT_S.BMP"
    };
    wchar_t pattern[RR_WIN_PATH_CAP];
    if (!rr_win_child_path(pattern, dfd->dir_w, L"*")) return REALMRUN_E_IO;
    WIN32_FIND_DATAW entry;
    HANDLE search = FindFirstFileW(pattern, &entry);
    if (search == INVALID_HANDLE_VALUE)
        return GetLastError() == ERROR_FILE_NOT_FOUND ? REALMRUN_OK : REALMRUN_E_IO;

    int entries = 0, marker = 0;
    realmrun_err e = REALMRUN_OK;
    do {
        const wchar_t *name = entry.cFileName;
        if (wcscmp(name, L".") == 0 || wcscmp(name, L"..") == 0) continue;
        entries = 1;
        if (entry.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT |
                                      FILE_ATTRIBUTE_READONLY)) {
            e = REALMRUN_E_INVALID;
            break;
        }
        if (wcscmp(name, L"RANDMAP.TXT") == 0) { marker = 1; continue; }
        int known = 0;
        for (size_t i = 0; i < sizeof(k_out_files) / sizeof(k_out_files[0]); i++)
            if (wcscmp(name, k_out_files[i]) == 0) { known = 1; break; }
        if (!known) { e = REALMRUN_E_INVALID; break; }
    } while (FindNextFileW(search, &entry));
    if (e == REALMRUN_OK && (GetLastError() != ERROR_NO_MORE_FILES || (entries && !marker)))
        e = REALMRUN_E_INVALID;
    if (!FindClose(search) && e == REALMRUN_OK) e = REALMRUN_E_IO;
    if (e == REALMRUN_OK && marker) {
        if (!rr_win_child_path(pattern, dfd->dir_w, L"RANDMAP.TXT"))
            return REALMRUN_E_IO;
        HANDLE file = CreateFileW(pattern, GENERIC_READ, FILE_SHARE_READ, NULL,
                                  OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, NULL);
        if (file == INVALID_HANDLE_VALUE) return REALMRUN_E_IO;
        BY_HANDLE_FILE_INFORMATION info;
        char header[32];
        DWORD bytes;
        if (!GetFileInformationByHandle(file, &info) ||
            (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) ||
            !ReadFile(file, header, sizeof(header), &bytes, NULL) ||
            bytes < sizeof(RANDMAP_HEADER) - 1 ||
            memcmp(header, RANDMAP_HEADER, sizeof(RANDMAP_HEADER) - 1) != 0)
            e = REALMRUN_E_INVALID;
        if (!CloseHandle(file) && e == REALMRUN_OK) e = REALMRUN_E_IO;
    }
    return e;
}

static realmrun_err write_file(rmap_win_dir *dfd, const char *name,
                               const uint8_t *buf, size_t len)
{
    size_t i = dfd->n_staged;
    if (i == sizeof(dfd->staged) / sizeof(dfd->staged[0])) return REALMRUN_E_IO;
    HANDLE file = rr_win_stage_file(dfd->dir_w, buf, len);
    if (file == INVALID_HANDLE_VALUE) return REALMRUN_E_IO;
    dfd->staged[i].file = file;
    dfd->staged[i].name = name;
    dfd->n_staged++;
    return FlushFileBuffers(file) ? REALMRUN_OK : REALMRUN_E_IO;
}
#else
/* Atomic file publish relative to the pinned generation dirfd: write a
 * fresh O_EXCL temp inode, then renameat() it over the destination.
 * renameat() replaces the directory ENTRY — it never truncates an existing
 * inode (a post-validation hard link keeps its data) and never follows a
 * destination symlink, which closes the check/write truncation races
 * outright. The pid-tagged temp name keeps concurrent generators in the
 * same directory from colliding. */
static realmrun_err write_file(int dfd, const char *name,
                               const uint8_t *buf, size_t len)
{
    char tmp[64];
    if (snprintf(tmp, sizeof(tmp), ".%s.tmp-%ld", name, (long)getpid()) >=
        (int)sizeof(tmp))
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

/* ------------------------------------------------------------------ */
/* Land mask generation                                                */
/* ------------------------------------------------------------------ */

static unsigned stamp_blob(rmap_rng *g, uint8_t *set, unsigned w, unsigned h,
                           double cx, double cy, double r0, double wobble,
                           uint8_t value)
{
    /* 16 direction radii, linearly interpolated over the angle: an organic
     * closed contour without any per-tile noise state. */
    double rad[16];
    for (int i = 0; i < 16; i++)
        rad[i] = r0 * (1.0 - wobble +
                       2.0 * wobble * ((double)rmap_range(g, 1000) / 999.0));
    int x0 = (int)(cx - r0 * 1.4) - 1, x1 = (int)(cx + r0 * 1.4) + 1;
    int y0 = (int)(cy - r0 * 1.4) - 1, y1 = (int)(cy + r0 * 1.4) + 1;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 >= (int)w) x1 = (int)w - 1;
    if (y1 >= (int)h) y1 = (int)h - 1;
    unsigned stamped = 0;
    for (int y = y0; y <= y1; y++) {
        for (int x = x0; x <= x1; x++) {
            size_t i = (size_t)y * w + x;
            if (set[i] != 0u) continue;
            double dx = (double)x - cx, dy = (double)y - cy;
            double d = sqrt(dx * dx + dy * dy);
            double ang = atan2(dy, dx) * 8.0 / 3.14159265358979323846;
            if (ang < 0) ang += 16.0;
            int i0 = (int)ang & 15;
            int i1 = (i0 + 1) & 15;
            double f = ang - (double)(int)ang;
            double r = rad[i0] + (rad[i1] - rad[i0]) * f;
            if (d <= r) {
                set[i] = value;
                stamped++;
            }
        }
    }
    return stamped;
}

static int tile_same(const uint8_t *cls, unsigned w, unsigned h,
                     unsigned nx, unsigned ny, unsigned c)
{
    if (nx >= w || ny >= h) return 1;
    unsigned nc = cls[(size_t)ny * w + nx];
    return nc == c || (c == T_SHORE && nc == T_WATER);
}

static unsigned randmap_subtile(const uint8_t *cls, unsigned w, unsigned h,
                                unsigned x, unsigned y)
{
    size_t i = (size_t)y * w + x;
    unsigned c = cls[i];
    if (c == T_PLAINS) return (x * 7u + y * 13u) % 9u;
    if (c == T_WATER) return 9u + (((x + y) & 1u) * 3u);

    unsigned mask = 0;
    if (tile_same(cls, w, h, x, y - 1, c)) mask |= 1u;
    if (tile_same(cls, w, h, x + 1, y, c)) mask |= 2u;
    if (tile_same(cls, w, h, x, y + 1, c)) mask |= 4u;
    if (tile_same(cls, w, h, x - 1, y, c)) mask |= 8u;

    unsigned parity = (x + y) & 1u;
    if (mask == 15u) {
        unsigned dm = 0;
        if (!tile_same(cls, w, h, x + 1, y - 1, c)) dm |= 1u;
        if (!tile_same(cls, w, h, x + 1, y + 1, c)) dm |= 2u;
        if (!tile_same(cls, w, h, x - 1, y + 1, c)) dm |= 4u;
        if (!tile_same(cls, w, h, x - 1, y - 1, c)) dm |= 8u;
        static const uint8_t diag_sub[16] = {
            9, 14, 6, 10, 7, 28, 17, 18,
            15, 1, 29, 2, 8, 0, 16, 24
        };
        static const uint8_t diag_step[16] = {
            3, 16, 16, 3, 16, 0, 3, 3,
            16, 3, 0, 3, 3, 3, 3, 1
        };
        return (unsigned)diag_sub[dm] + parity * (unsigned)diag_step[dm];
    }
    static const uint8_t base[16] = {
        24, 24, 24, 16, 24, 24, 0, 8, 24, 18, 24, 17, 2, 10, 1, 9
    };
    return base[mask] + (base[mask] == 24u ? parity : parity * 3u);
}

static int land_adj(const uint8_t *land, unsigned w, unsigned h, unsigned x, unsigned y)
{
    static const int dx[4] = { 1, -1, 0, 0 };
    static const int dy[4] = { 0, 0, 1, -1 };
    for (int i = 0; i < 4; i++) {
        unsigned nx = (unsigned)((int)x + dx[i]);
        unsigned ny = (unsigned)((int)y + dy[i]);
        if (nx >= w || ny >= h) continue;
        if (land[(size_t)ny * w + nx]) return 1;
    }
    return 0;
}

static int land_adj8(const uint8_t *land, unsigned w, unsigned h, unsigned x, unsigned y)
{
    for (int dy = -1; dy <= 1; dy++) {
        for (int dx = -1; dx <= 1; dx++) {
            if (dx == 0 && dy == 0) continue;
            unsigned nx = (unsigned)((int)x + dx);
            unsigned ny = (unsigned)((int)y + dy);
            if (nx >= w || ny >= h) continue;
            if (land[(size_t)ny * w + nx]) return 1;
        }
    }
    return 0;
}

static int water_adj(const uint8_t *land, unsigned w, unsigned h, unsigned x, unsigned y)
{
    static const int dx[4] = { 1, -1, 0, 0 };
    static const int dy[4] = { 0, 0, 1, -1 };
    for (int i = 0; i < 4; i++) {
        unsigned nx = (unsigned)((int)x + dx[i]);
        unsigned ny = (unsigned)((int)y + dy[i]);
        if (nx >= w || ny >= h) return 1; /* map edge counts as water */
        if (!land[(size_t)ny * w + nx]) return 1;
    }
    return 0;
}

/* Deterministic raster sweep that grows or erodes the coast until the land
 * count hits `target` EXACTLY (the count is re-checked before every flip, so
 * it can never overshoot; raster order => no rng). Returns when the target is
 * reached or no eligible border tile remains (interior land the sweep cannot
 * reach keeps the count — the callers' tolerance covers that). */
static void adjust_land(uint8_t *land, unsigned w, unsigned h, size_t target)
{
    size_t have = 0;
    for (size_t i = 0; i < (size_t)w * h; i++) have += land[i];
    int erode = have > target;
    for (;;) {
        if (have == target) return;
        unsigned done = 0;
        for (unsigned y = 0; y < h && have != target; y++) {
            for (unsigned x = 0; x < w && have != target; x++) {
                size_t i = (size_t)y * w + x;
                if (erode) {
                    if (land[i] && water_adj(land, w, h, x, y)) {
                        land[i] = 0;
                        have--;
                        done++;
                    }
                } else if (!land[i] && land_adj(land, w, h, x, y)) {
                    land[i] = 1;
                    have++;
                    done++;
                }
            }
        }
        if (!done) return; /* stuck (target unreachable) — keep the count */
    }
}

/* ------------------------------------------------------------------ */
/* Placement helpers                                                   */
/* ------------------------------------------------------------------ */

typedef struct {
    uint16_t x, y;
} rmap_pt;

static void lay_road_lpath(const uint8_t *land, const uint8_t *struc,
                          const uint8_t *city_fp, uint8_t *road,
                          unsigned w, rmap_pt a, rmap_pt b)
{
    int x = a.x, y = a.y;
    size_t start = (size_t)y * w + x;
    int have_bank = land[start] && (!struc[start] || city_fp[start]);
    unsigned water_run = 0;
    size_t wbuf[2];

    while (x != b.x || y != b.y) {
        if (x != b.x)
            x += x < b.x ? 1 : -1;
        else
            y += y < b.y ? 1 : -1;
        size_t i = (size_t)y * w + x;
        if (struc[i] && !city_fp[i]) {
            have_bank = 0;
            water_run = 0;
        } else if (land[i]) {
            for (unsigned j = 0; j < water_run; j++)
                if (!city_fp[wbuf[j]]) road[wbuf[j]] = 1;
            if (!city_fp[i]) road[i] = 1;
            have_bank = 1;
            water_run = 0;
        } else if (have_bank) {
            if (water_run == 2u) {
                have_bank = 0;
                water_run = 0;
            } else {
                wbuf[water_run++] = i;
            }
        }
    }
}

static unsigned pt_dist2(rmap_pt a, rmap_pt b)
{
    int dx = (int)a.x - (int)b.x, dy = (int)a.y - (int)b.y;
    return (unsigned)(dx * dx + dy * dy);
}

/* Anchor tile validity. Cities reserve a full 2x2 land footprint (all four
 * tiles in-bounds, land and free) so no city can straddle water, the map edge
 * or another city's footprint; ruins are single-tile. */
static int tile_usable(const uint8_t *ok, unsigned w, unsigned h,
                       unsigned x, unsigned y, int fp2x2)
{
    if (!fp2x2) return x < w && y < h && ok[(size_t)y * w + x];
    if (x + 1 >= w || y + 1 >= h) return 0;
    for (unsigned dy = 0; dy < 2; dy++)
        for (unsigned dx = 0; dx < 2; dx++)
            if (!ok[(size_t)(y + dy) * w + (x + dx)]) return 0;
    return 1;
}

/* Best-candidate sampling over free tiles: each pick takes the rng-sampled
 * candidate farthest from everything already placed (min-distance score),
 * with deterministic raster fallbacks as the map fills up. */
static int place_spread(rmap_rng *g, const uint8_t *ok, unsigned w, unsigned h,
                        const rmap_pt *placed, unsigned nplaced,
                        unsigned min_dist2, int fp2x2, rmap_pt *out)
{
    long best = -1;
    unsigned best_d = 0;
    for (int t = 0; t < 64; t++) {
        int idx = (int)rmap_range(g, w * h);
        unsigned bx = (unsigned)idx % w, by = (unsigned)idx / w;
        if (!tile_usable(ok, w, h, bx, by, fp2x2)) continue;
        rmap_pt p = { (uint16_t)bx, (uint16_t)by };
        unsigned d = 0xFFFFFFFFu;
        for (unsigned i = 0; i < nplaced; i++) {
            unsigned pd = pt_dist2(p, placed[i]);
            if (pd < d) d = pd;
        }
        if (d < min_dist2) continue;
        if (best < 0 || d > best_d) { best = idx; best_d = d; }
    }
    if (best >= 0) {
        out->x = (uint16_t)((unsigned)best % w);
        out->y = (uint16_t)((unsigned)best / w);
        return 1;
    }
    /* Deterministic fallback: first raster tile honouring min_dist2, then any. */
    for (int pass = 0; pass < 2; pass++) {
        unsigned md = pass == 0 ? min_dist2 : 1;
        for (unsigned y = 0; y < h; y++) {
            for (unsigned x = 0; x < w; x++) {
                if (!tile_usable(ok, w, h, x, y, fp2x2)) continue;
                rmap_pt p = { (uint16_t)x, (uint16_t)y };
                unsigned d = 0xFFFFFFFFu;
                for (unsigned k = 0; k < nplaced; k++) {
                    unsigned pd = pt_dist2(p, placed[k]);
                    if (pd < d) d = pd;
                }
                if (d >= md) { *out = p; return 1; }
            }
        }
    }
    return 0;
}

static void roll_name(rmap_rng *g, char *out, size_t cap)
{
    /* Two draws, two statements: the evaluation order of function-call
     * arguments is unspecified (gcc and clang differ), which would make the
     * same seed produce different names — and bytes — per compiler. */
    int pre = rmap_range(g, 16);
    int suf = rmap_range(g, 12);
    snprintf(out, cap, "%s%s", k_name_pre[pre], k_name_suf[suf]);
}

/* ------------------------------------------------------------------ */
/* BMP minimap writer (8bpp BI_RGB, bottom-up, 256-entry palette)      */
/* ------------------------------------------------------------------ */

static void fill_palette_rgb(uint8_t *pal /* 256*4 B,G,R,reserved */)
{
    memset(pal, 0, 256 * 4);
    for (int s = 0; s < T_SLOT_COUNT; s++) {
        for (int k = 0; k < 7; k++) {
            int idx = PAL_TERRCOL_BASE + s * 7 + k;
            double f = 1.0 - 0.06 * (double)k;
            pal[idx * 4 + 0] = (uint8_t)(k_terr_rgb[s][2] * f);
            pal[idx * 4 + 1] = (uint8_t)(k_terr_rgb[s][1] * f);
            pal[idx * 4 + 2] = (uint8_t)(k_terr_rgb[s][0] * f);
        }
    }
    pal[PAL_CITY * 4 + 0] = k_city_rgb[2];
    pal[PAL_CITY * 4 + 1] = k_city_rgb[1];
    pal[PAL_CITY * 4 + 2] = k_city_rgb[0];
    pal[PAL_RUIN * 4 + 0] = k_ruin_rgb[2];
    pal[PAL_RUIN * 4 + 1] = k_ruin_rgb[1];
    pal[PAL_RUIN * 4 + 2] = k_ruin_rgb[0];
    pal[PAL_SITE * 4 + 0] = k_site_rgb[2];
    pal[PAL_SITE * 4 + 1] = k_site_rgb[1];
    pal[PAL_SITE * 4 + 2] = k_site_rgb[0];
}

/* ================================================================== */
/* Public entry                                                        */
/* ================================================================== */

void realmrun_randmap_title(int landform, uint32_t seed, char *out, size_t cap)
{
    if (!out || cap == 0) return;
    snprintf(out, cap, "%s #%u", k_landform_names[landform & 3],
             (unsigned)(seed % 1000u));
}

realmrun_err realmrun_randmap_generate(const realmrun_randmap_opts *opts,
                                       const char *out_dir)
{
    if (!opts || !out_dir || !*out_dir) return REALMRUN_E_INVALID;
    unsigned w = opts->width, h = opts->height;
    if (w < 16 || h < 16 || w > 512 || h > 512) return REALMRUN_E_INVALID;
    unsigned stride = 1;
    while (stride < w) stride <<= 1;
    if ((size_t)stride * h > 0xFFFFu) return REALMRUN_E_INVALID;
    if (opts->water_pct > 90u) return REALMRUN_E_INVALID;
    if (opts->sides < 2 || opts->sides > 7) return REALMRUN_E_INVALID;
    if (opts->cities < (unsigned)opts->sides || opts->cities > 200)
        return REALMRUN_E_INVALID;
    unsigned nruins = opts->ruins ? opts->ruins : (opts->cities + 1) / 2;
    if (nruins > 200) return REALMRUN_E_INVALID;

    rmap_rng g;
    rmap_seed(&g, opts->seed);
#ifdef _WIN32
    if (rr_mkdir_p(out_dir, 0755) != 0) return REALMRUN_E_IO;
    rmap_win_dir dir = {0};
    dir.dir_h = rr_win_open_directory(out_dir, 0, dir.dir_w);
    if (dir.dir_h == INVALID_HANDLE_VALUE) return REALMRUN_E_IO;
    rmap_win_dir *dfd = &dir;
    realmrun_err validation = validate_output_dir(dfd);
    if (validation != REALMRUN_OK) {
        CloseHandle(dir.dir_h);
        return validation;
    }
#else
    /* Pin the destination once with a dirfd held across the whole
     * generation: every write resolves relative to this exact directory
     * (openat/renameat, O_NOFOLLOW rejects a symlinked out_dir), so nothing
     * can redirect or swap the destination between writes. */
    /* Normalize terminal separators and "/." components first: O_NOFOLLOW
     * does not reject "link/" or "link/.", which would resolve the symlink
     * and redirect the whole generation into its target. */
    char dn[1024];
    size_t dnl = strlen(out_dir);
    if (dnl == 0 || dnl >= sizeof(dn)) return REALMRUN_E_INVALID;
    memcpy(dn, out_dir, dnl + 1);
    for (;;) {
        while (dnl > 1 && dn[dnl - 1] == '/') dn[--dnl] = '\0';
        if (dnl >= 2 && dn[dnl - 1] == '.' && dn[dnl - 2] == '/') {
            dnl -= 2;
            dn[dnl] = '\0';
            continue;
        }
        break;
    }
    if (dnl == 0) return REALMRUN_E_INVALID;
    if (mkdir(dn, 0755) != 0 && errno != EEXIST) return REALMRUN_E_IO;
    int dfd = open(dn, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
    if (dfd < 0) return REALMRUN_E_IO;
    /* Serialize concurrent generations into the same directory: without the
     * lock two runs could interleave their per-file renames and publish a
     * mix of two scenarios (e.g. CITY.DAT coordinates for another MAP.DAT).
     * The exclusive flock is held until the descriptor closes at return. */
    if (flock(dfd, LOCK_EX) != 0) {
        close(dfd);
        return REALMRUN_E_IO;
    }

    /* Authoritative destination check ON the pinned descriptor (callers'
     * path-based pre-checks are UX only): an empty directory or a previous
     * generation (RANDMAP.TXT provenance marker plus only known regular
     * files) may be (re)written; anything else — a real scenario, symlinks,
     * foreign names — is rejected. fstatat(AT_SYMLINK_NOFOLLOW) keeps every
     * decision relative to this exact directory. */
    {
        static const char *const k_out_files[12] = {
            "MAP.DAT", "CITY.DAT", "RUIN.DAT", "SITE.DAT", "TERRAIN.DAT",
            "TERRCOL.DAT", "ITEM.DAT", "MISC.DAT", "SIDES.DAT",
            "SCENARIO.DAT", "STRAT_L.BMP", "STRAT_S.BMP"
        };
        int probe = dup(dfd);
        DIR *vd = probe >= 0 ? fdopendir(probe) : NULL;
        if (!vd) {
            if (probe >= 0) close(probe);
            close(dfd);
            return REALMRUN_E_IO;
        }
        struct dirent *de;
        int ok = 1, marker = 0, entries = 0;
        for (;;) {
            errno = 0;
            de = readdir(vd);
            if (!de) {
                if (errno != 0) ok = 0; /* I/O error: contents unverified */
                break;
            }
            if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0)
                continue;
            entries++;
            struct stat st;
            if (fstatat(dfd, de->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0 ||
                !S_ISREG(st.st_mode)) {
                ok = 0; /* vanishing or non-regular (symlink/subdir) */
                break;
            }
            if (strcmp(de->d_name, "RANDMAP.TXT") == 0) { marker = 1; continue; }
            int known = 0;
            for (size_t i = 0; i < sizeof(k_out_files) / sizeof(k_out_files[0]); i++)
                if (strcmp(de->d_name, k_out_files[i]) == 0) { known = 1; break; }
            if (!known) { ok = 0; break; } /* foreign: not ours to write */
        }
        closedir(vd); /* closes the dup'd probe; dfd stays held */
        if (!ok || (entries && !marker)) {
            close(dfd);
            return REALMRUN_E_INVALID;
        }
    }

#endif

    const unsigned landform = (unsigned)opts->landform & 3u;
    size_t tiles = (size_t)w * h;
    size_t target_land = tiles * (100u - opts->water_pct) / 100u;

    /* All allocations up front, NULL-initialised for the single cleanup path. */
    uint8_t *land = calloc(tiles, 1), *cls = calloc(tiles, 1);
    uint8_t *road = calloc(tiles, 1), *struc = calloc(tiles, 1);
    uint8_t *city_fp = calloc(tiles, 1);
    uint8_t *ok = calloc(tiles, 1);
    rmap_pt *cities = calloc(opts->cities, sizeof(rmap_pt));
    rmap_pt *ruins = calloc(nruins, sizeof(rmap_pt));
    unsigned ncities = opts->cities;
    unsigned nsites = (ncities + 2u) / 3u;
    rmap_pt sites[(200u + 2u) / 3u]; /* Maximum validated city count. */
    realmrun_err e = REALMRUN_E_NOMEM;
    if (!land || !cls || !road || !struc || !city_fp || !ok || !cities || !ruins)
        goto out;

    /* --- land mask ------------------------------------------------- */
    if (landform == REALMRUN_RANDMAP_HIGHLANDS) {
        /* Land everywhere, then carve lakes (stamped into an inverse mask). */
        uint8_t *lake = calloc(tiles, 1);
        if (!lake) { e = REALMRUN_E_NOMEM; goto out; }
        unsigned lakes = 3 + rmap_range(&g, 3);
        double r0 = sqrt((double)target_land / (double)(lakes * 6)) * 1.4 + 2.0;
        for (unsigned i = 0; i < lakes; i++) {
            /* x/y draws sequenced explicitly: argument evaluation order is
             * unspecified and must not decide the map (see roll_name). */
            int lx = rmap_range(&g, w / 2);
            int ly = rmap_range(&g, h / 2);
            stamp_blob(&g, lake, w, h,
                       (double)(w / 4 + lx), (double)(h / 4 + ly),
                       r0, 0.30, 1);
        }
        for (size_t i = 0; i < tiles; i++) land[i] = (uint8_t)!lake[i];
        free(lake);
    } else {
        unsigned blobs;
        double spread, wobble;
        switch (landform) {
        case REALMRUN_RANDMAP_ARCHIPELAGO:
            blobs = 14 + rmap_range(&g, 6); spread = 1.05; wobble = 0.22; break;
        case REALMRUN_RANDMAP_PANGAEA:
            blobs = 1; spread = 1.12; wobble = 0.30; break;
        default: /* CONTINENTS */
            blobs = 3 + rmap_range(&g, 2); spread = 1.15; wobble = 0.30; break;
        }
        double r0 = sqrt((double)target_land / 3.14159265358979323846 / blobs) * spread;
        for (unsigned i = 0; i < blobs; i++) {
            double cx, cy;
            if (landform == REALMRUN_RANDMAP_PANGAEA) {
                cx = w / 2.0 + (double)rmap_range(&g, w / 8) - w / 16.0;
                cy = h / 2.0 + (double)rmap_range(&g, h / 8) - h / 16.0;
            } else {
                cx = (double)(w / 6 + rmap_range(&g, w - w / 3));
                cy = (double)(h / 6 + rmap_range(&g, h - h / 3));
            }
            stamp_blob(&g, land, w, h, cx, cy, r0, wobble, 1);
        }
    }
    adjust_land(land, w, h, target_land);

    /* --- terrain classes ------------------------------------------- */
    unsigned land_count = 0;
    for (size_t i = 0; i < tiles; i++) {
        cls[i] = land[i] ? T_PLAINS : T_WATER;
        land_count += land[i];
    }
    /* Grow rarer biomes first. Blobs replace plains and stop at coastlines
     * and other biomes. Keep placement independent of the patch draws. */
    rmap_rng biomes = g;
    const int *mix = k_mix[landform];
    for (int c = T_DESERT; c >= T_FOREST; c--) {
        unsigned goal = land_count * (unsigned)(mix[c] - mix[c - 1]) / 100u;
        unsigned stamped = 0;
        for (unsigned attempt = 0; stamped < goal && attempt < goal * 4u + 64u;
             attempt++) {
            unsigned i = rmap_range(&biomes, (unsigned)tiles);
            if (cls[i] != T_PLAINS) continue;
            double radius = 1.8 + rmap_range(&biomes, 31) / 10.0;
            double remaining_radius = sqrt((goal - stamped) / 3.14159265358979323846);
            if (radius > remaining_radius) radius = remaining_radius;
            if (radius < 1.4) radius = 1.4;
            stamped += stamp_blob(&biomes, cls, w, h, i % w, i / w,
                                  radius, 0.30, (uint8_t)c);
        }
    }
    for (unsigned y = 0; y < h; y++) {
        for (unsigned x = 0; x < w; x++) {
            size_t i = (size_t)y * w + x;
            if (cls[i] == T_WATER && land_adj8(land, w, h, x, y))
                cls[i] = T_SHORE;
        }
    }

    /* --- city + ruin placement ------------------------------------- */
    memcpy(ok, land, tiles);
    for (unsigned i = 0; i < ncities; i++) {
        if (!place_spread(&g, ok, w, h, cities, i, 9, 1, &cities[i])) {
            /* The explicitly requested city count is part of the options
             * contract: fail loudly instead of silently shipping a map with
             * fewer cities (a 16x16 map cannot hold 200 of them). */
            e = REALMRUN_E_OVERRUN;
            goto out;
        }
        /* Reserve the full 2x2 footprint; the structure byte marks the
         * anchor tile (single-tile structure semantics, map_render.h). */
        for (unsigned dy = 0; dy < 2; dy++)
            for (unsigned dx = 0; dx < 2; dx++) {
                size_t tile = (size_t)(cities[i].y + dy) * w + (cities[i].x + dx);
                ok[tile] = 0;
                city_fp[tile] = 1;
            }
        struc[(size_t)cities[i].y * w + cities[i].x] = REALMRUN_STRUCT_CITY;
    }
    for (unsigned i = 0; i < nruins; i++) {
        if (!place_spread(&g, ok, w, h, cities, ncities, 4, 0, &ruins[i])) {
            if (opts->ruins) {
                /* Explicitly requested counts must be honoured exactly,
                 * derived ones ((cities+1)/2) degrade best-effort — still
                 * deterministic per options either way. */
                e = REALMRUN_E_OVERRUN;
                goto out;
            }
            nruins = i;
            break;
        }
        ok[(size_t)ruins[i].y * w + ruins[i].x] = 0;
        struc[(size_t)ruins[i].y * w + ruins[i].x] = RUIN_STRUCT;
    }

    /* Raster-sorted cities: round-robin ownership spreads capitals. */
    for (unsigned i = 0; i + 1 < ncities; i++) {
        for (unsigned j = i + 1; j < ncities; j++) {
            if (cities[j].y < cities[i].y ||
                (cities[j].y == cities[i].y && cities[j].x < cities[i].x)) {
                rmap_pt t = cities[i];
                cities[i] = cities[j];
                cities[j] = t;
            }
        }
    }

    /* --- roads along the city minimum spanning tree ---------------- */
    if (ncities > 1u) {
        uint8_t in_tree[200] = {0};
        in_tree[0] = 1u;
        for (unsigned edge = 1; edge < ncities; edge++) {
            unsigned best_u = 0, best_v = 0;
            unsigned best_d2 = 0xFFFFFFFFu;
            for (unsigned u = 0; u < ncities; u++) {
                if (!in_tree[u]) continue;
                for (unsigned v = 0; v < ncities; v++) {
                    if (in_tree[v]) continue;
                    unsigned d2 = pt_dist2(cities[u], cities[v]);
                    if (d2 < best_d2) {
                        best_d2 = d2;
                        best_u = u;
                        best_v = v;
                    }
                }
            }
            in_tree[best_v] = 1u;
            lay_road_lpath(land, struc, city_fp, road, w,
                           cities[best_u], cities[best_v]);
        }
    }

    for (size_t i = 0; i < tiles; i++)
        if (road[i]) ok[i] = 0;
    for (unsigned i = 0; i < nsites; i++) {
        if (!place_spread(&g, ok, w, h, sites, i, 4, 0, &sites[i])) {
            nsites = i;
            break;
        }
        size_t tile = (size_t)sites[i].y * w + sites[i].x;
        ok[tile] = 0;
        struc[tile] = REALMRUN_STRUCT_SITE;
    }

    /* --- MAP.DAT ---------------------------------------------------- */
    {
        size_t cell_bytes = (size_t)stride * h * REALMRUN_MAP_CELL;
        uint8_t *mapdat = calloc(REALMRUN_MAP_HEADER + cell_bytes, 1);
        if (!mapdat) { e = REALMRUN_E_NOMEM; goto out; }
        put_u16(mapdat + 0, (uint16_t)w);
        put_u16(mapdat + 2, (uint16_t)h);
        put_u16(mapdat + 4, (uint16_t)stride);
        {
            unsigned lg = 0, s = stride;
            while (s > 1) { s >>= 1; lg++; }
            put_u16(mapdat + 6, (uint16_t)lg);
        }
        put_u16(mapdat + 8, (uint16_t)(stride * h));
        put_u16(mapdat + 10, REALMRUN_MAP_MINI_H);
        put_u16(mapdat + 12, REALMRUN_MAP_MINI_W);
        uint8_t *cells = mapdat + REALMRUN_MAP_HEADER;
        for (unsigned y = 0; y < h; y++) {
            for (unsigned x = 0; x < w; x++) {
                size_t src = (size_t)y * w + x;
                size_t dst = ((size_t)y * stride + x) * REALMRUN_MAP_CELL;
                unsigned sub = randmap_subtile(cls, w, h, x, y);
                /* TERRAIN.DAT (from_terrain = 1) is always written alongside
                 * MAP.DAT so slot0 readers get the slot from cell[0] & 0x1Fu. */
                put_u16(cells + dst,
                        (uint16_t)((cls[src] & 0x1Fu) | ((sub & 0x1Fu) << 5)));
                cells[dst + CELL_AREA] = 0;
                cells[dst + CELL_STRUCT] = struc[src];
                if (struc[src] != 0u) continue;
                if (cls[src] == T_FOREST && !city_fp[src]) {
                    cells[dst + CELL_STRUCT] = 0x40u;
                    cells[dst + 6u] = (uint8_t)((sub & 0x1Fu) << 3);
                }
                if (road[src] && !city_fp[src]) {
                    unsigned mask = 0;
                    if (y > 0 && (road[src - w] || city_fp[src - w]))
                        mask |= 1u;
                    if (x + 1 < w && (road[src + 1] || city_fp[src + 1]))
                        mask |= 2u;
                    if (y + 1 < h && (road[src + w] || city_fp[src + w]))
                        mask |= 4u;
                    if (x > 0 && (road[src - 1] || city_fp[src - 1]))
                        mask |= 8u;
                    unsigned rsub;
                    if (!land[src]) {
                        if ((mask & 10u) != 0u &&
                            ((mask & 5u) == 0u || (mask & 10u) == 10u)) {
                            int lw = x > 0 && land[src - 1];
                            int le = x + 1 < w && land[src + 1];
                            rsub = (lw && le) ? 28u : (lw ? 14u : (le ? 15u : 28u));
                        } else {
                            int ln = y > 0 && land[src - w];
                            int ls = y + 1 < h && land[src + w];
                            rsub = (ln && ls) ? 29u : (ln ? 23u : (ls ? 22u : 29u));
                        }
                    } else {
                        static const uint8_t road_subtile[16] = {
                            0, 26, 25, 16, 27, 2, 8, 6,
                            24, 17, 1, 3, 9, 5, 4, 0
                        };
                        rsub = road_subtile[mask];
                        if (mask == 5u && ((x + y) & 1u)) rsub = 31u;
                        if (mask == 10u && ((x + y) & 1u)) rsub = 30u;
                    }
                    cells[dst + CELL_STRUCT] |= 1u;
                    put_u16(cells + dst + 8u, (uint16_t)(0x0010u | (rsub << 5)));
                }
            }
        }
        e = write_file(dfd, "MAP.DAT", mapdat,
                       REALMRUN_MAP_HEADER + cell_bytes);
        free(mapdat);
        if (e != REALMRUN_OK) goto out;
    }

    /* --- CITY.DAT --------------------------------------------------- */
    {
        size_t len = 2 + (size_t)ncities * CITY_STRIDE;
        uint8_t *buf = calloc(len, 1);
        if (!buf) { e = REALMRUN_E_NOMEM; goto out; }
        put_u16(buf, (uint16_t)ncities);
        for (unsigned i = 0; i < ncities; i++) {
            uint8_t *rec = buf + 2 + (size_t)i * CITY_STRIDE;
            char name[12]; /* pre+suf syllables: max 9 chars */
            roll_name(&g, name, sizeof(name));
            put_str(rec, 0, REALMRUN_SCN_NAME, name);
            put_u16(rec + REALMRUN_CITY_X, cities[i].x);
            put_u16(rec + REALMRUN_CITY_Y, cities[i].y);
            rec[CITY_DEFENCE] = (uint8_t)(100u * (1u + rmap_range(&g, 2)));
            rec[CITY_LEVEL] = (uint8_t)(1 + rmap_range(&g, 2));
            rec[CITY_INCOME] = (uint8_t)(10 + rmap_range(&g, 7));
            rec[CITY_STYLE] = (uint8_t)rmap_range(&g, 4);
            rec[CITY_OWNER] = (i < (unsigned)opts->sides)
                                  ? (uint8_t)((i % (unsigned)opts->sides) + 1)
                                  : 0;
            put_str(rec + CITY_PROD, 0, 9, k_prod_tags[i % 6]);
        }
        e = write_file(dfd, "CITY.DAT", buf, len);
        free(buf);
        if (e != REALMRUN_OK) goto out;
    }

    /* --- RUIN.DAT / SITE.DAT ---------------------------------------- */
    {
        size_t len = 2 + (size_t)nruins * RUIN_STRIDE;
        uint8_t *buf = calloc(len, 1);
        if (!buf) { e = REALMRUN_E_NOMEM; goto out; }
        put_u16(buf, (uint16_t)nruins);
        for (unsigned i = 0; i < nruins; i++) {
            uint8_t *rec = buf + 2 + (size_t)i * RUIN_STRIDE;
            char name[12]; /* pre+suf syllables: max 9 chars */
            roll_name(&g, name, sizeof(name));
            char label[REALMRUN_SCN_NAME + 1];
            snprintf(label, sizeof(label), "R-%s", name);
            put_str(rec, 0, REALMRUN_SCN_NAME, label);
            put_u16(rec + REALMRUN_RUIN_X, ruins[i].x);
            put_u16(rec + REALMRUN_RUIN_Y, ruins[i].y);
        }
        e = write_file(dfd, "RUIN.DAT", buf, len);
        free(buf);
        if (e != REALMRUN_OK) goto out;
    }
    {
        static const uint8_t site_types[] = { 1, 3, 4, 5, 6, 7 };
        size_t len = 2u + (size_t)nsites * REALMRUN_SITE_STRIDE;
        uint8_t *buf = calloc(len, 1);
        if (!buf) { e = REALMRUN_E_NOMEM; goto out; }
        put_u16(buf, (uint16_t)nsites);
        for (unsigned i = 0; i < nsites; i++) {
            uint8_t *rec = buf + 2u + (size_t)i * REALMRUN_SITE_STRIDE;
            char name[12], label[REALMRUN_SCN_NAME + 1];
            roll_name(&g, name, sizeof(name));
            snprintf(label, sizeof(label), "S-%s", name);
            put_str(rec, 0, REALMRUN_SCN_NAME, label);
            put_u16(rec + REALMRUN_SITE_X, sites[i].x);
            put_u16(rec + REALMRUN_SITE_Y, sites[i].y);
            rec[144] = site_types[rmap_range(&g, sizeof(site_types))];
        }
        e = write_file(dfd, "SITE.DAT", buf, len);
        free(buf);
        if (e != REALMRUN_OK) goto out;
    }

    /* --- SIDES.DAT --------------------------------------------------- */
    {
        uint8_t *buf = calloc(REALMRUN_SIDES_SIZE, 1);
        if (!buf) { e = REALMRUN_E_NOMEM; goto out; }
        for (int s = 0; s < REALMRUN_SIDES_SLOTS; s++) {
            uint8_t *rec = buf + (size_t)s * REALMRUN_SIDES_RECORD;
            if (s >= 1 && s <= opts->sides) {
                rec[REALMRUN_SIDE_OFF_ACTIVE] = 1;
                put_str(rec, REALMRUN_SIDE_OFF_NAME, REALMRUN_SIDE_NAME,
                        k_side_names[(s - 1) % 7]);
                put_str(rec, REALMRUN_SIDE_OFF_DESC, REALMRUN_SIDE_DESC,
                        "Generated random-map side.");
                put_str(rec, REALMRUN_SIDE_OFF_TITLE, REALMRUN_SIDE_TITLE,
                        "Warlord");
                put_u16(rec + REALMRUN_SIDE_OFF_ARMY_COUNT, 4);
            } else if (s == REALMRUN_SIDES_NEUTRAL_SLOT) {
                rec[REALMRUN_SIDE_OFF_ACTIVE] = 1;
                put_str(rec, REALMRUN_SIDE_OFF_NAME, REALMRUN_SIDE_NAME,
                        "Neutrals");
                put_str(rec, REALMRUN_SIDE_OFF_TITLE, REALMRUN_SIDE_TITLE,
                        "Neutrals");
            }
        }
        e = write_file(dfd, "SIDES.DAT", buf, REALMRUN_SIDES_SIZE);
        free(buf);
        if (e != REALMRUN_OK) goto out;
    }

    /* --- TERRAIN.DAT -------------------------------------------------- */
    {
        uint8_t *buf = calloc(REALMRUN_TERRAIN_SIZE, 1);
        if (!buf) { e = REALMRUN_E_NOMEM; goto out; }
        put_u16(buf + TRN_COUNT_OFF, T_SLOT_COUNT);
        for (int s = 0; s < T_SLOT_COUNT; s++) {
            put_str(buf, TRN_TAGS_OFF + (size_t)s * 9, 9, k_terr_stems[s]);
            put_u16(buf + TRN_COSTS_OFF + (size_t)s * 2, k_terr_costs[s]);
        }
        put_str(buf, TRN_ROAD_OFF, 9, "road0");
        put_str(buf, TRN_ROADP_OFF, 9, "road0_p");
        put_str(buf, TRN_WOODS_OFF, 9, "woods0");
        put_str(buf, TRN_NAVAL_OFF, 9, "ship");
        put_str(buf, TRN_FLY_OFF, 9, "wings");
        e = write_file(dfd, "TERRAIN.DAT", buf, REALMRUN_TERRAIN_SIZE);
        free(buf);
        if (e != REALMRUN_OK) goto out;
    }

    /* --- TERRCOL.DAT -------------------------------------------------- */
    {
        uint8_t *buf = calloc(REALMRUN_TERRCOL_SIZE, 1);
        if (!buf) { e = REALMRUN_E_NOMEM; goto out; }
        for (int s = 0; s < T_SLOT_COUNT; s++) {
            uint8_t *rec = buf + REALMRUN_TERRCOL_HEADER +
                           (size_t)s * REALMRUN_TERRCOL_STRIDE;
            for (int k = 0; k < REALMRUN_TERRCOL_RAMP; k++)
                put_u16(rec + (size_t)k * 2u, (uint16_t)(PAL_TERRCOL_BASE + s * 7 + k));
        }
        e = write_file(dfd, "TERRCOL.DAT", buf, REALMRUN_TERRCOL_SIZE);
        free(buf);
        if (e != REALMRUN_OK) goto out;
    }

    /* --- SCENARIO.DAT / ITEM.DAT / MISC.DAT ---------------------------- */
    {
        uint8_t *scn = calloc(REALMRUN_SCENARIO_MIN, 1);
        uint8_t *item = calloc(REALMRUN_ITEM_SIZE, 1);
        uint8_t *misc = calloc(REALMRUN_MISC_SIZE, 1);
        if (!scn || !item || !misc) { free(scn); free(item); free(misc); e = REALMRUN_E_NOMEM; goto out; }
        char title[40];
        realmrun_randmap_title((int)landform, opts->seed, title, sizeof(title));
        put_str(scn, 0x38, 32, title);
        /* ITEM/MISC stay zero: the sprite loader falls back to its own
         * default city/ruin/site art stems for empty slots. */
        e = write_file(dfd, "SCENARIO.DAT", scn, REALMRUN_SCENARIO_MIN);
        if (e == REALMRUN_OK)
            e = write_file(dfd, "ITEM.DAT", item, REALMRUN_ITEM_SIZE);
        if (e == REALMRUN_OK)
            e = write_file(dfd, "MISC.DAT", misc, REALMRUN_MISC_SIZE);
        free(scn);
        free(item);
        free(misc);
        if (e != REALMRUN_OK) goto out;
    }

    /* --- STRAT_L/STRAT_S minimaps -------------------------------------- */
    {
        static const struct { unsigned mw, mh; const char *name; } k_mm[2] = {
            { REALMRUN_STRAT_L_W, REALMRUN_STRAT_L_H, "STRAT_L.BMP" },
            { REALMRUN_STRAT_S_W, REALMRUN_STRAT_S_H, "STRAT_S.BMP" }
        };
        for (int m = 0; m < 2; m++) {
            unsigned mw = k_mm[m].mw, mh = k_mm[m].mh;
            size_t row = ((size_t)mw + 3) & ~(size_t)3;
            size_t len = 54 + 256 * 4 + row * mh;
            uint8_t *b = calloc(len, 1);
            if (!b) { e = REALMRUN_E_NOMEM; goto out; }
            memcpy(b, "BM", 2);
            put_u32(b + 2, (uint32_t)len);
            put_u32(b + 6, 0);
            put_u32(b + 10, 54 + 256 * 4); /* bfOffBits */
            put_u32(b + 14, 40);           /* BITMAPINFOHEADER */
            put_u32(b + 18, mw);
            put_u32(b + 22, mh);           /* positive: bottom-up */
            put_u16(b + 26, 1);            /* planes */
            put_u16(b + 28, 8);            /* 8 bpp */
            put_u32(b + 30, 0);            /* BI_RGB */
            fill_palette_rgb(b + 54);
            uint8_t *px = b + 54 + 256 * 4;
            for (unsigned my = 0; my < mh; my++) {
                for (unsigned mx = 0; mx < mw; mx++) {
                    unsigned tx = mx * w / mw, ty = my * h / mh;
                    if (tx >= w) tx = w - 1;
                    if (ty >= h) ty = h - 1;
                    size_t cell = (size_t)ty * w + tx;
                    uint8_t idx;
                    if (struc[cell] == REALMRUN_STRUCT_CITY)
                        idx = PAL_CITY;
                    else if (struc[cell] == RUIN_STRUCT)
                        idx = PAL_RUIN;
                    else if (struc[cell] == REALMRUN_STRUCT_SITE)
                        idx = PAL_SITE;
                    else
                        idx = (uint8_t)(PAL_TERRCOL_BASE + cls[cell] * 7 + 2);
                    px[(size_t)(mh - 1 - my) * row + mx] = idx;
                }
            }
            e = write_file(dfd, k_mm[m].name, b, len);
            free(b);
            if (e != REALMRUN_OK) goto out;
        }
    }

    /* Provenance marker (deterministic, generator-authored text): lets
     * tooling tell a generator output from a real scenario directory that
     * just happens to use the same twelve file names. */
    {
        char txt[160];
        int nw = snprintf(txt, sizeof(txt),
                         RANDMAP_HEADER "landform %d\nwater %u\n"
                         "cities %u\nsides %d\nseed %u\n",
                         opts->landform, opts->water_pct, opts->cities,
                         opts->sides, (unsigned)opts->seed);
        if (nw <= 0 || (size_t)nw >= sizeof(txt)) { e = REALMRUN_E_IO; goto out; }
        e = write_file(dfd, "RANDMAP.TXT", (const uint8_t *)txt,
                       (size_t)nw);
        if (e != REALMRUN_OK) goto out;
    }

    e = REALMRUN_OK;
#ifdef _WIN32
    /* Every output is flushed. Publish in staging order, with RANDMAP.TXT last. */
    for (size_t i = 0; i < dir.n_staged; i++) {
        HANDLE file = dir.staged[i].file;
        if (!rr_win_publish_file(file, dir.dir_h, dir.dir_w, dir.staged[i].name)) {
            e = REALMRUN_E_IO;
            break;
        }
        CloseHandle(file);
        dir.staged[i].file = INVALID_HANDLE_VALUE;
    }
#endif
out:
    free(land);
    free(cls);
    free(road);
    free(struc);
    free(city_fp);
    free(ok);
    free(cities);
    free(ruins);
#ifdef _WIN32
    for (size_t i = 0; i < dir.n_staged; i++) {
        HANDLE file = dir.staged[i].file;
        if (file == INVALID_HANDLE_VALUE) continue;
        rr_win_delete_handle(file);
        CloseHandle(file);
    }
    CloseHandle(dir.dir_h);
#else
    close(dfd);
#endif
    return e;
}
