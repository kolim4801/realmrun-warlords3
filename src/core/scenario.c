/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "scenario.h"

#include <stdlib.h>
#include <string.h>

#include "vfs.h"

static uint16_t read_u16le(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

/* Copies a fixed-width NUL-terminated slot into `dst`, stopping at the first
 * 0x00 inside the slot and never reading the (possibly uninitialised) tail.
 * Same contract as the S-M1-02 record readers. dst is always NUL-terminated. */
static void read_str(char *dst, size_t dst_size, const uint8_t *src, size_t slot)
{
    size_t n = 0;
    while (n < slot && src[n] != 0) n++;
    size_t copy = n < dst_size - 1 ? n : dst_size - 1;
    memcpy(dst, src, copy);
    dst[copy] = '\0';
}

/* ======================================================================== */
/* MAP.DAT                                                                  */
/* ======================================================================== */

/* Smallest power of two >= w (nextPow2; nextPow2(0)==1, nextPow2 of an exact
 * power of two is itself). Returned as u32 so a 65535-wide map (-> 65536) does
 * not overflow a u16 mid-computation. */
static uint32_t next_pow2(uint32_t w)
{
    uint32_t p = 1;
    while (p < w) p <<= 1;
    return p;
}

static uint32_t ilog2_pow2(uint32_t p)
{
    uint32_t n = 0;
    while (p > 1) { p >>= 1; n++; }
    return n;
}

realmrun_err realmrun_map_parse(const uint8_t *data, size_t len, realmrun_map *out)
{
    if (!data || !out) return REALMRUN_E_INVALID;
    memset(out, 0, sizeof(*out));
    if (len < REALMRUN_MAP_HEADER) return REALMRUN_E_TRUNCATED;

    uint16_t w       = read_u16le(data + 0);
    uint16_t h       = read_u16le(data + 2);
    uint16_t stride  = read_u16le(data + 4);
    uint16_t lg      = read_u16le(data + 6);
    uint16_t padded  = read_u16le(data + 8);
    uint16_t mini_h  = read_u16le(data + 10);
    uint16_t mini_w  = read_u16le(data + 12);
    uint16_t rsvd0   = read_u16le(data + 14);
    uint16_t rsvd1   = read_u16le(data + 16);

    /* Header invariants (S-M4-01 invariant 1). A degenerate map (W or H == 0)
     * is rejected: there are no in-map tiles to read. */
    if (w == 0 || h == 0) return REALMRUN_E_INVALID;
    uint32_t want_stride = next_pow2(w);
    if (stride != want_stride) return REALMRUN_E_INVALID;
    if (lg != ilog2_pow2(stride)) return REALMRUN_E_INVALID;
    uint32_t want_padded = (uint32_t)stride * h;
    if (want_padded > 0xFFFFu || padded != want_padded) return REALMRUN_E_INVALID;
    if (mini_h != REALMRUN_MAP_MINI_H || mini_w != REALMRUN_MAP_MINI_W) return REALMRUN_E_INVALID;
    if (rsvd0 != 0 || rsvd1 != 0) return REALMRUN_E_INVALID;

    size_t cell_bytes = (size_t)stride * h * REALMRUN_MAP_CELL;
    size_t expect = REALMRUN_MAP_HEADER + cell_bytes;
    if (len < expect) return REALMRUN_E_TRUNCATED;
    if (len > expect) return REALMRUN_E_INVALID;

    out->width = w;
    out->height = h;
    out->row_stride = stride;
    out->log2_stride = lg;
    out->padded_tiles = padded;
    out->cells = data + REALMRUN_MAP_HEADER;
    out->cell_bytes = cell_bytes;
    return REALMRUN_OK;
}

const uint8_t *realmrun_map_cell(const realmrun_map *m, unsigned x, unsigned y)
{
    if (!m || !m->cells) return NULL;
    if (x >= m->row_stride || y >= m->height) return NULL;
    size_t idx = ((size_t)y * m->row_stride + x) * REALMRUN_MAP_CELL;
    return m->cells + idx;
}

int realmrun_map_in_map(const realmrun_map *m, unsigned x, unsigned y)
{
    if (!m) return 0;
    return x < m->width && y < m->height;
}

/* ======================================================================== */
/* Placement tables (CITY / RUIN / SITE)                                    */
/* ======================================================================== */

static realmrun_err placement_parse(const uint8_t *data, size_t len,
                                     uint16_t stride, uint16_t x_off, uint16_t y_off,
                                     const realmrun_map *map,
                                     realmrun_placement_table *out)
{
    if (!data || !out) return REALMRUN_E_INVALID;
    memset(out, 0, sizeof(*out));
    if (len < 2) return REALMRUN_E_TRUNCATED;

    uint16_t count = read_u16le(data);
    size_t expect = (size_t)2 + (size_t)count * stride;
    if (len < expect) return REALMRUN_E_TRUNCATED;
    if (len > expect) return REALMRUN_E_INVALID;

    const uint8_t *recs = data + 2;
    if (map) {
        for (size_t i = 0; i < count; i++) {
            const uint8_t *r = recs + i * stride;
            uint16_t x = read_u16le(r + x_off);
            uint16_t y = read_u16le(r + y_off);
            if (x >= map->width || y >= map->height) return REALMRUN_E_INVALID;
        }
    }

    out->records = recs;
    out->count = count;
    out->stride = stride;
    out->x_off = x_off;
    out->y_off = y_off;
    return REALMRUN_OK;
}

realmrun_err realmrun_city_table_parse(const uint8_t *data, size_t len,
                                       const realmrun_map *map,
                                       realmrun_placement_table *out)
{
    return placement_parse(data, len, REALMRUN_CITY_STRIDE, REALMRUN_CITY_X,
                           REALMRUN_CITY_Y, map, out);
}

realmrun_err realmrun_ruin_table_parse(const uint8_t *data, size_t len,
                                       const realmrun_map *map,
                                       realmrun_placement_table *out)
{
    return placement_parse(data, len, REALMRUN_RUIN_STRIDE, REALMRUN_RUIN_X,
                           REALMRUN_RUIN_Y, map, out);
}

realmrun_err realmrun_site_table_parse(const uint8_t *data, size_t len,
                                       const realmrun_map *map,
                                       realmrun_placement_table *out)
{
    return placement_parse(data, len, REALMRUN_SITE_STRIDE, REALMRUN_SITE_X,
                           REALMRUN_SITE_Y, map, out);
}

realmrun_err realmrun_placement_get(const realmrun_placement_table *t,
                                    size_t index, realmrun_placement *out)
{
    if (!t || !out) return REALMRUN_E_INVALID;
    if (index >= t->count) return REALMRUN_E_OVERRUN;
    const uint8_t *r = t->records + index * t->stride;
    read_str(out->name, sizeof(out->name), r, REALMRUN_SCN_NAME);
    out->x = read_u16le(r + t->x_off);
    out->y = read_u16le(r + t->y_off);
    out->raw = r;
    return REALMRUN_OK;
}

/* ======================================================================== */
/* SIDES.DAT                                                                */
/* ======================================================================== */

realmrun_err realmrun_sides_parse(const uint8_t *data, size_t len, realmrun_sides *out)
{
    if (!data || !out) return REALMRUN_E_INVALID;
    memset(out, 0, sizeof(*out));
    if (len < REALMRUN_SIDES_SIZE) return REALMRUN_E_TRUNCATED;
    if (len > REALMRUN_SIDES_SIZE) return REALMRUN_E_INVALID;
    out->records = data;
    return REALMRUN_OK;
}

const uint8_t *realmrun_sides_record(const realmrun_sides *s, int i)
{
    if (!s || !s->records || i < 0 || i >= REALMRUN_SIDES_SLOTS) return NULL;
    return s->records + (size_t)i * REALMRUN_SIDES_RECORD;
}

const uint8_t *realmrun_sides_neutral_record(const realmrun_sides *s)
{
    return realmrun_sides_record(s, REALMRUN_SIDES_NEUTRAL_SLOT);
}

int realmrun_sides_active(const realmrun_sides *s, int i)
{
    const uint8_t *r = realmrun_sides_record(s, i);
    return r && r[REALMRUN_SIDE_OFF_ACTIVE] != 0;
}

int realmrun_sides_active_count(const realmrun_sides *s)
{
    int n = 0;
    for (int i = 0; i < REALMRUN_SIDES_COUNT; i++)
        if (realmrun_sides_active(s, i)) n++;
    return n;
}

realmrun_err realmrun_side_record_parse(const uint8_t *raw, size_t len,
                                        realmrun_side_record *out)
{
    if (!raw || !out) return REALMRUN_E_INVALID;
    memset(out, 0, sizeof(*out));
    if (len < REALMRUN_SIDES_RECORD) return REALMRUN_E_TRUNCATED;
    if (len > REALMRUN_SIDES_RECORD) return REALMRUN_E_INVALID;

    out->active = raw[REALMRUN_SIDE_OFF_ACTIVE];
    read_str(out->name, sizeof(out->name),
             raw + REALMRUN_SIDE_OFF_NAME, REALMRUN_SIDE_NAME);
    read_str(out->description, sizeof(out->description),
             raw + REALMRUN_SIDE_OFF_DESC, REALMRUN_SIDE_DESC);
    read_str(out->colour_tag, sizeof(out->colour_tag),
             raw + REALMRUN_SIDE_OFF_COLOUR, REALMRUN_SIDE_TAG);
    for (int h = 0; h < REALMRUN_SIDE_HERO_SLOTS; h++) {
        read_str(out->hero_tags[h], sizeof(out->hero_tags[h]),
                 raw + REALMRUN_SIDE_OFF_HEROES + (size_t)h * REALMRUN_SIDE_TAG,
                 REALMRUN_SIDE_TAG);
    }
    out->army_count = read_u16le(raw + REALMRUN_SIDE_OFF_ARMY_COUNT);
    out->u16_210 = read_u16le(raw + REALMRUN_SIDE_OFF_U16_210);
    out->i16_216 = (int16_t)read_u16le(raw + REALMRUN_SIDE_OFF_I16_216);
    read_str(out->leader_title, sizeof(out->leader_title),
             raw + REALMRUN_SIDE_OFF_TITLE, REALMRUN_SIDE_TITLE);
    for (int u = 0; u < REALMRUN_SIDE_UNIT_SLOTS; u++) {
        read_str(out->unit_tags[u], sizeof(out->unit_tags[u]),
                 raw + REALMRUN_SIDE_OFF_UNITS + (size_t)u * REALMRUN_SIDE_TAG,
                 REALMRUN_SIDE_TAG);
    }
    out->raw = raw;
    return REALMRUN_OK;
}

realmrun_err realmrun_sides_get(const realmrun_sides *s, int i,
                                realmrun_side_record *out)
{
    if (!s || !s->records || !out) return REALMRUN_E_INVALID;
    if (i < 0 || i >= REALMRUN_SIDES_SLOTS) return REALMRUN_E_OVERRUN;
    const uint8_t *r = s->records + (size_t)i * REALMRUN_SIDES_RECORD;
    return realmrun_side_record_parse(r, REALMRUN_SIDES_RECORD, out);
}

realmrun_err realmrun_sides_neutral(const realmrun_sides *s,
                                    realmrun_side_record *out)
{
    return realmrun_sides_get(s, REALMRUN_SIDES_NEUTRAL_SLOT, out);
}

/* ======================================================================== */
/* AREA.DAT                                                                 */
/* ======================================================================== */

realmrun_err realmrun_area_parse(const uint8_t *data, size_t len, realmrun_area_table *out)
{
    if (!data || !out) return REALMRUN_E_INVALID;
    memset(out, 0, sizeof(*out));
    if (len == 0 || len % REALMRUN_AREA_RECORD != 0) return REALMRUN_E_INVALID;
    out->records = data;
    out->count = len / REALMRUN_AREA_RECORD;
    return REALMRUN_OK;
}

realmrun_err realmrun_area_name(const realmrun_area_table *t, size_t index,
                                char *out, size_t out_size)
{
    if (!t || !out || out_size == 0) return REALMRUN_E_INVALID;
    if (index >= t->count) return REALMRUN_E_OVERRUN;
    read_str(out, out_size, t->records + index * REALMRUN_AREA_RECORD, REALMRUN_AREA_RECORD);
    return REALMRUN_OK;
}

/* ======================================================================== */
/* Fixed-size opaque blobs                                                  */
/* ======================================================================== */

realmrun_err realmrun_scn_blob_parse(const uint8_t *data, size_t len,
                                     size_t expected, realmrun_blob *out)
{
    if (!data || !out) return REALMRUN_E_INVALID;
    memset(out, 0, sizeof(*out));
    if (len < expected) return REALMRUN_E_TRUNCATED;
    if (len > expected) return REALMRUN_E_INVALID;
    out->data = data;
    out->len = len;
    return REALMRUN_OK;
}

realmrun_err realmrun_scenario_meta_parse(const uint8_t *data, size_t len,
                                          realmrun_blob *out)
{
    if (!data || !out) return REALMRUN_E_INVALID;
    memset(out, 0, sizeof(*out));
    if (len < REALMRUN_SCENARIO_MIN) return REALMRUN_E_TRUNCATED;
    if (len > REALMRUN_SCENARIO_MAX) return REALMRUN_E_INVALID;
    out->data = data;
    out->len = len;
    return REALMRUN_OK;
}

realmrun_err realmrun_world_parse(const uint8_t *data, size_t len, realmrun_blob *out)
{
    if (!data || !out) return REALMRUN_E_INVALID;
    memset(out, 0, sizeof(*out));
    if (len != REALMRUN_WORLD_SIZE_A && len != REALMRUN_WORLD_SIZE_B)
        return len < REALMRUN_WORLD_SIZE_A ? REALMRUN_E_TRUNCATED : REALMRUN_E_INVALID;
    out->data = data;
    out->len = len;
    return REALMRUN_OK;
}

/* ======================================================================== */
/* Scenario directory handle                                                */
/* ======================================================================== */

/* File table, indexed by realmrun_scn_file. `optional` files may be absent
 * without that being an error. */
static const struct {
    const char *name;
    int optional;
} g_scn_files[REALMRUN_SCN_FILE_COUNT] = {
    [REALMRUN_SCN_MAP]      = { "MAP.DAT", 0 },
    [REALMRUN_SCN_CITY]     = { "CITY.DAT", 0 },
    [REALMRUN_SCN_RUIN]     = { "RUIN.DAT", 0 },
    [REALMRUN_SCN_SITE]     = { "SITE.DAT", 0 },
    [REALMRUN_SCN_TERRAIN]  = { "TERRAIN.DAT", 0 },
    [REALMRUN_SCN_TERRCOL]  = { "TERRCOL.DAT", 0 },
    [REALMRUN_SCN_ITEM]     = { "ITEM.DAT", 0 },
    [REALMRUN_SCN_MISC]     = { "MISC.DAT", 0 },
    [REALMRUN_SCN_SIDES]    = { "SIDES.DAT", 0 },
    [REALMRUN_SCN_SCENARIO] = { "SCENARIO.DAT", 0 },
    [REALMRUN_SCN_AREA]     = { "AREA.DAT", 1 },
    [REALMRUN_SCN_WORLD]    = { "WORLD.DAT", 1 },
    [REALMRUN_SCN_STRAT_L]    = { "STRAT_L.BMP", 0 },
    [REALMRUN_SCN_STRAT_S]    = { "STRAT_S.BMP", 0 },
    [REALMRUN_SCN_CITY_INI]   = { "CITY.INI",    0 },
    [REALMRUN_SCN_ARMY_INI]   = { "ARMY.INI",    0 },
    [REALMRUN_SCN_HERO_INI]   = { "HERO.INI",    0 },
    [REALMRUN_SCN_ITEM_INI]   = { "ITEM.INI",    0 },
    [REALMRUN_SCN_DIPLOM_INI] = { "DIPLOM.INI",  0 },
};

struct realmrun_scenario {
    uint8_t *buf[REALMRUN_SCN_FILE_COUNT];
    size_t len[REALMRUN_SCN_FILE_COUNT];
    int present[REALMRUN_SCN_FILE_COUNT];
    realmrun_err status[REALMRUN_SCN_FILE_COUNT];

    realmrun_map map;
    realmrun_placement_table city, ruin, site;
    realmrun_sides sides;
    realmrun_area_table area;
    realmrun_blob terrain, terrcol, item, misc, scenario_meta, world;
};

realmrun_err realmrun_scenario_open(realmrun_scenario **out, const char *dir)
{
    if (!out || !dir) return REALMRUN_E_INVALID;
    *out = NULL;

    realmrun_vfs *vfs = NULL;
    realmrun_err e = realmrun_vfs_open(&vfs, dir, NULL, NULL);
    if (e != REALMRUN_OK) return e;

    realmrun_scenario *scn = calloc(1, sizeof(*scn));
    if (!scn) {
        realmrun_vfs_close(vfs);
        return REALMRUN_E_NOMEM;
    }

    /* Read every known file into an owned buffer. Absence of an optional file
     * is recorded, not fatal; absence of a required file leaves status
     * E_NOT_FOUND for the CLI to report. */
    for (int i = 0; i < REALMRUN_SCN_FILE_COUNT; i++) {
        unsigned char *data = NULL;
        size_t n = 0;
        realmrun_err re = realmrun_vfs_read_file(vfs, g_scn_files[i].name, &data, &n);
        if (re == REALMRUN_OK) {
            scn->buf[i] = data;
            scn->len[i] = n;
            scn->present[i] = 1;
            scn->status[i] = REALMRUN_E_INVALID; /* until parsed/validated below */
        } else {
            scn->status[i] = REALMRUN_E_NOT_FOUND;
        }
    }
    realmrun_vfs_close(vfs);

    /* MAP.DAT is required: without it there is no map to read. */
    if (!scn->present[REALMRUN_SCN_MAP]) {
        realmrun_scenario_close(scn);
        return REALMRUN_E_NOT_FOUND;
    }
    e = realmrun_map_parse(scn->buf[REALMRUN_SCN_MAP], scn->len[REALMRUN_SCN_MAP], &scn->map);
    scn->status[REALMRUN_SCN_MAP] = e;
    if (e != REALMRUN_OK) {
        realmrun_err me = e;
        realmrun_scenario_close(scn);
        return me;
    }

    /* Placement tables (coordinate-validated against the map). A failure here
     * is recorded per-file but does not fail the open. */
    if (scn->present[REALMRUN_SCN_CITY])
        scn->status[REALMRUN_SCN_CITY] = realmrun_city_table_parse(
            scn->buf[REALMRUN_SCN_CITY], scn->len[REALMRUN_SCN_CITY], &scn->map, &scn->city);
    if (scn->present[REALMRUN_SCN_RUIN])
        scn->status[REALMRUN_SCN_RUIN] = realmrun_ruin_table_parse(
            scn->buf[REALMRUN_SCN_RUIN], scn->len[REALMRUN_SCN_RUIN], &scn->map, &scn->ruin);
    if (scn->present[REALMRUN_SCN_SITE])
        scn->status[REALMRUN_SCN_SITE] = realmrun_site_table_parse(
            scn->buf[REALMRUN_SCN_SITE], scn->len[REALMRUN_SCN_SITE], &scn->map, &scn->site);

    /* Fixed-size tables / sides. */
    if (scn->present[REALMRUN_SCN_TERRAIN])
        scn->status[REALMRUN_SCN_TERRAIN] = realmrun_scn_blob_parse(
            scn->buf[REALMRUN_SCN_TERRAIN], scn->len[REALMRUN_SCN_TERRAIN],
            REALMRUN_TERRAIN_SIZE, &scn->terrain);
    if (scn->present[REALMRUN_SCN_TERRCOL])
        scn->status[REALMRUN_SCN_TERRCOL] = realmrun_scn_blob_parse(
            scn->buf[REALMRUN_SCN_TERRCOL], scn->len[REALMRUN_SCN_TERRCOL],
            REALMRUN_TERRCOL_SIZE, &scn->terrcol);
    if (scn->present[REALMRUN_SCN_ITEM])
        scn->status[REALMRUN_SCN_ITEM] = realmrun_scn_blob_parse(
            scn->buf[REALMRUN_SCN_ITEM], scn->len[REALMRUN_SCN_ITEM],
            REALMRUN_ITEM_SIZE, &scn->item);
    if (scn->present[REALMRUN_SCN_MISC])
        scn->status[REALMRUN_SCN_MISC] = realmrun_scn_blob_parse(
            scn->buf[REALMRUN_SCN_MISC], scn->len[REALMRUN_SCN_MISC],
            REALMRUN_MISC_SIZE, &scn->misc);
    if (scn->present[REALMRUN_SCN_SIDES])
        scn->status[REALMRUN_SCN_SIDES] = realmrun_sides_parse(
            scn->buf[REALMRUN_SCN_SIDES], scn->len[REALMRUN_SCN_SIDES], &scn->sides);
    if (scn->present[REALMRUN_SCN_SCENARIO])
        scn->status[REALMRUN_SCN_SCENARIO] = realmrun_scenario_meta_parse(
            scn->buf[REALMRUN_SCN_SCENARIO], scn->len[REALMRUN_SCN_SCENARIO], &scn->scenario_meta);

    /* Optional files. */
    if (scn->present[REALMRUN_SCN_AREA])
        scn->status[REALMRUN_SCN_AREA] = realmrun_area_parse(
            scn->buf[REALMRUN_SCN_AREA], scn->len[REALMRUN_SCN_AREA], &scn->area);
    if (scn->present[REALMRUN_SCN_WORLD])
        scn->status[REALMRUN_SCN_WORLD] = realmrun_world_parse(
            scn->buf[REALMRUN_SCN_WORLD], scn->len[REALMRUN_SCN_WORLD], &scn->world);

    /* Minimaps: size-validate only (decode is on demand via
     * realmrun_scenario_minimap). */
    if (scn->present[REALMRUN_SCN_STRAT_L])
        scn->status[REALMRUN_SCN_STRAT_L] =
            scn->len[REALMRUN_SCN_STRAT_L] >= 54 ? REALMRUN_OK : REALMRUN_E_TRUNCATED;
    if (scn->present[REALMRUN_SCN_STRAT_S])
        scn->status[REALMRUN_SCN_STRAT_S] =
            scn->len[REALMRUN_SCN_STRAT_S] >= 54 ? REALMRUN_OK : REALMRUN_E_TRUNCATED;
    for (int f = REALMRUN_SCN_CITY_INI; f <= REALMRUN_SCN_DIPLOM_INI; f++) {
        if (scn->present[f])
            scn->status[f] = scn->len[f] >= 2 ? REALMRUN_OK : REALMRUN_E_TRUNCATED;
    }

    *out = scn;
    return REALMRUN_OK;
}

void realmrun_scenario_close(realmrun_scenario *scn)
{
    if (!scn) return;
    for (int i = 0; i < REALMRUN_SCN_FILE_COUNT; i++)
        free(scn->buf[i]);
    free(scn);
}

const realmrun_map *realmrun_scenario_map(const realmrun_scenario *scn)
{
    return scn ? &scn->map : NULL;
}

static const realmrun_placement_table *table_if_ok(const realmrun_scenario *scn,
                                                   realmrun_scn_file f,
                                                   const realmrun_placement_table *t)
{
    if (!scn || scn->status[f] != REALMRUN_OK) return NULL;
    return t;
}

const realmrun_placement_table *realmrun_scenario_cities(const realmrun_scenario *scn)
{
    return scn ? table_if_ok(scn, REALMRUN_SCN_CITY, &scn->city) : NULL;
}

const realmrun_placement_table *realmrun_scenario_ruins(const realmrun_scenario *scn)
{
    return scn ? table_if_ok(scn, REALMRUN_SCN_RUIN, &scn->ruin) : NULL;
}

const realmrun_placement_table *realmrun_scenario_sites(const realmrun_scenario *scn)
{
    return scn ? table_if_ok(scn, REALMRUN_SCN_SITE, &scn->site) : NULL;
}

const realmrun_sides *realmrun_scenario_sides(const realmrun_scenario *scn)
{
    if (!scn || scn->status[REALMRUN_SCN_SIDES] != REALMRUN_OK) return NULL;
    return &scn->sides;
}

const realmrun_area_table *realmrun_scenario_areas(const realmrun_scenario *scn)
{
    if (!scn || scn->status[REALMRUN_SCN_AREA] != REALMRUN_OK) return NULL;
    return &scn->area;
}

const uint8_t *realmrun_scenario_blob(const realmrun_scenario *scn, realmrun_scn_file f,
                                      size_t *out_len)
{
    if (out_len) *out_len = 0;
    if (!scn || f < 0 || f >= REALMRUN_SCN_FILE_COUNT) return NULL;
    if (!scn->present[f]) return NULL;
    if (out_len) *out_len = scn->len[f];
    return scn->buf[f];
}

int realmrun_scenario_present(const realmrun_scenario *scn, realmrun_scn_file f)
{
    if (!scn || f < 0 || f >= REALMRUN_SCN_FILE_COUNT) return 0;
    return scn->present[f];
}

realmrun_err realmrun_scenario_status(const realmrun_scenario *scn, realmrun_scn_file f)
{
    if (!scn || f < 0 || f >= REALMRUN_SCN_FILE_COUNT) return REALMRUN_E_INVALID;
    return scn->status[f];
}

const char *realmrun_scenario_file_name(realmrun_scn_file f)
{
    if (f < 0 || f >= REALMRUN_SCN_FILE_COUNT) return "";
    return g_scn_files[f].name;
}

realmrun_err realmrun_scenario_minimap(const realmrun_scenario *scn, int large,
                                       realmrun_bmp *out)
{
    if (!scn || !out) return REALMRUN_E_INVALID;
    realmrun_scn_file f = large ? REALMRUN_SCN_STRAT_L : REALMRUN_SCN_STRAT_S;
    if (!scn->present[f]) return REALMRUN_E_NOT_FOUND;

    realmrun_err e = realmrun_bmp_decode(scn->buf[f], scn->len[f], out);
    if (e != REALMRUN_OK) return e;

    uint16_t ew = large ? REALMRUN_STRAT_L_W : REALMRUN_STRAT_S_W;
    uint16_t eh = large ? REALMRUN_STRAT_L_H : REALMRUN_STRAT_S_H;
    if (out->width != ew || out->height != eh) {
        realmrun_bmp_free(out);
        return REALMRUN_E_INVALID;
    }
    return REALMRUN_OK;
}
