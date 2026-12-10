/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_SCENARIO_H
#define REALMRUN_SCENARIO_H

#include <stddef.h>
#include <stdint.h>
#include "bmp.h"
#include "error.h"

/* Readers for a Warlords III scenario directory's map/placement data
 * (docs/FORMATS.md §"Scenario map DAT spec (S-M4-01)", T-M4-02).
 *
 * Two layers:
 *  - per-file parse functions (realmrun_map_parse, realmrun_city_table_parse,
 *    realmrun_sides_parse, ...) that BORROW a caller-owned (data,len) buffer and
 *    validate the measured container/placement invariants; they copy nothing and
 *    there is nothing to free;
 *  - realmrun_scenario_open(), which resolves a scenario directory through the
 *    case-insensitive VFS (§"Case-insensitivity"), reads each file into an owned
 *    buffer, and runs the parse functions over them. That owning handle is freed
 *    with realmrun_scenario_close(); every borrowed view below (map cells,
 *    placement records, blobs) points into buffers it owns, so it must outlive
 *    them.
 *
 * Conventions (shared with §"M1 record spec (S-M1-02)"): little-endian; record
 * tables begin with a u16 element count at offset 0 followed by fixed-stride
 * records; name slots are a fixed 16-byte NUL-terminated field at record offset
 * 0 with an uninitialised tail. Multi-byte integers are decoded with explicit
 * byte shifts (ARM64-safe). Only fields the spec PROVES are exposed; every other
 * byte stays raw and is never guessed. */

/* ======================================================================== */
/* MAP.DAT - tile grid                                                      */
/* ======================================================================== */

#define REALMRUN_MAP_HEADER 18 /* nine u16 */
#define REALMRUN_MAP_CELL   10 /* bytes per tile cell */
#define REALMRUN_MAP_MINI_H 250 /* header[5]: STRAT_L height (const) */
#define REALMRUN_MAP_MINI_W 200 /* header[6]: STRAT_L width (const) */

typedef struct {
    uint16_t width;        /* +0  W, map width in tiles */
    uint16_t height;       /* +2  H, map height in tiles */
    uint16_t row_stride;   /* +4  row stride in tiles = nextPow2(W) */
    uint16_t log2_stride;  /* +6  exponent of row_stride */
    uint16_t padded_tiles; /* +8  row_stride * H */
    const uint8_t *cells;  /* borrowed: row_stride*H cells * 10 B, row-major */
    size_t cell_bytes;     /* row_stride * H * 10 */
} realmrun_map;

/* Parses and validates a MAP.DAT buffer (invariant 1): header[5]==250,
 * header[6]==200, header[7]==header[8]==0, row_stride==nextPow2(W) a power of
 * two, log2_stride==log2(row_stride), padded_tiles==row_stride*H, and
 * len==18+row_stride*H*10 exactly. Short -> REALMRUN_E_TRUNCATED; any invariant
 * violation or trailing bytes -> REALMRUN_E_INVALID. `out->cells` borrows
 * `data`. */
realmrun_err realmrun_map_parse(const uint8_t *data, size_t len, realmrun_map *out);

/* Borrowed pointer to the raw 10 bytes of cell (x,y), valid for x<row_stride,
 * y<height (covers both in-map and the zero-filled padding columns). Returns
 * NULL if out of range. The spec proves NO per-cell field meaning, so the ten
 * bytes are returned opaque - a caller must not assume which byte is terrain. */
const uint8_t *realmrun_map_cell(const realmrun_map *m, unsigned x, unsigned y);

/* 1 if (x,y) is an in-map tile (x<W && y<H), 0 otherwise (padding/out of
 * range). The padding columns x in [W,row_stride) are measured zero-filled. */
int realmrun_map_in_map(const realmrun_map *m, unsigned x, unsigned y);

/* ======================================================================== */
/* CITY.DAT / RUIN.DAT / SITE.DAT - placement tables                        */
/* ======================================================================== */

#define REALMRUN_SCN_NAME 16 /* name slot width at record offset 0 */

#define REALMRUN_CITY_STRIDE 208
#define REALMRUN_CITY_X      162
#define REALMRUN_CITY_Y      164
#define REALMRUN_RUIN_STRIDE 192
#define REALMRUN_RUIN_X      148
#define REALMRUN_RUIN_Y      150
#define REALMRUN_SITE_STRIDE 154
#define REALMRUN_SITE_X      148
#define REALMRUN_SITE_Y      150

typedef struct {
    const uint8_t *records; /* borrowed: data+2, count*stride bytes */
    uint16_t count;
    uint16_t stride;        /* 208 / 192 / 154 */
    uint16_t x_off;         /* in-record byte offset of u16 x */
    uint16_t y_off;         /* in-record byte offset of u16 y */
} realmrun_placement_table;

typedef struct {
    char name[REALMRUN_SCN_NAME + 1]; /* @0, NUL-terminated (uninit tail) */
    uint16_t x;                       /* tile coordinate */
    uint16_t y;
    const uint8_t *raw;               /* borrowed: the whole `stride`-byte record */
} realmrun_placement;

/* Parses a count-prefixed placement table: u16 count @0 then count*stride
 * records, with size == 2 + count*stride (invariant 2). If `map` is non-NULL,
 * every record's coordinate is validated in-bounds x<W && y<H (invariant 3);
 * any out-of-bounds coordinate rejects the whole table. Short/overrun ->
 * REALMRUN_E_TRUNCATED; over-long or out-of-bounds -> REALMRUN_E_INVALID. An
 * empty table (count 0, 2-byte file) is valid. */
realmrun_err realmrun_city_table_parse(const uint8_t *data, size_t len,
                                       const realmrun_map *map,
                                       realmrun_placement_table *out);
realmrun_err realmrun_ruin_table_parse(const uint8_t *data, size_t len,
                                       const realmrun_map *map,
                                       realmrun_placement_table *out);
realmrun_err realmrun_site_table_parse(const uint8_t *data, size_t len,
                                       const realmrun_map *map,
                                       realmrun_placement_table *out);

/* Reads placement record `index` into *out (name, x, y, raw). Returns
 * REALMRUN_E_OVERRUN if index >= count, REALMRUN_E_INVALID on bad args. */
realmrun_err realmrun_placement_get(const realmrun_placement_table *t,
                                    size_t index, realmrun_placement *out);

/* ======================================================================== */
/* SIDES.DAT - sides / players + neutrals (S-M4-02, 9 x 452 = 4068 B)       */
/* ======================================================================== */

#define REALMRUN_SIDES_SIZE         4068 /* 9 * 452 (no file header) */
#define REALMRUN_SIDES_RECORD       452  /* bytes per side slot */
#define REALMRUN_SIDES_COUNT        8    /* playable side slots 0..7 */
#define REALMRUN_SIDES_SLOTS        9    /* slots 0..7 players + slot 8 neutrals */
#define REALMRUN_SIDES_NEUTRAL_SLOT 8    /* Neutrals slot index (byte 3616) */
#define REALMRUN_SIDES_NEUTRAL_OFF  3616 /* 8 * 452 */

/* Fixed-offset fields inside each 452-byte side record (S-M4-02): */
#define REALMRUN_SIDE_OFF_ACTIVE     0   /* u8 active flag ({0,1}) */
#define REALMRUN_SIDE_OFF_NAME       1   /* char[32] NUL-terminated side name */
#define REALMRUN_SIDE_NAME           32
#define REALMRUN_SIDE_OFF_DESC       33  /* char[128] NUL-terminated description */
#define REALMRUN_SIDE_DESC           128
#define REALMRUN_SIDE_OFF_COLOUR     161 /* char[9] NUL-terminated shield/banner tag */
#define REALMRUN_SIDE_TAG            9
#define REALMRUN_SIDE_OFF_HEROES     170 /* 4 x char[9] NUL-terminated hero tags */
#define REALMRUN_SIDE_HERO_SLOTS     4
#define REALMRUN_SIDE_OFF_ARMY_COUNT 206 /* u16 LE army count (4..8 or 0) */
#define REALMRUN_SIDE_OFF_U16_210    210 /* u16 LE in {0..3} (?) */
#define REALMRUN_SIDE_OFF_I16_216    216 /* i16 LE in {-1,0,1,2} (?) */
#define REALMRUN_SIDE_OFF_TITLE      228 /* char[32] NUL-terminated leader title */
#define REALMRUN_SIDE_TITLE          32
#define REALMRUN_SIDE_OFF_UNITS      260 /* 20 x char[9] NUL-terminated unit tags */
#define REALMRUN_SIDE_UNIT_SLOTS     20
#define REALMRUN_SIDE_OFF_TRAIL_TAG  440 /* char[9] NUL-terminated trailing tag slot */

typedef struct {
    const uint8_t *records; /* borrowed: data+0, 9*452 bytes */
} realmrun_sides;

typedef struct {
    uint8_t active;                                                  /* +0   u8 ({0,1}) */
    char name[REALMRUN_SIDE_NAME + 1];                               /* +1   char[32] */
    char description[REALMRUN_SIDE_DESC + 1];                        /* +33  char[128] */
    char colour_tag[REALMRUN_SIDE_TAG + 1];                          /* +161 char[9] */
    char hero_tags[REALMRUN_SIDE_HERO_SLOTS][REALMRUN_SIDE_TAG + 1]; /* +170 4xchar[9] */
    uint16_t army_count;                                             /* +206 u16 LE */
    uint16_t u16_210;                                                /* +210 u16 LE (?) */
    int16_t i16_216;                                                 /* +216 i16 LE (?) */
    char leader_title[REALMRUN_SIDE_TITLE + 1];                      /* +228 char[32] */
    char unit_tags[REALMRUN_SIDE_UNIT_SLOTS][REALMRUN_SIDE_TAG + 1]; /* +260 20xchar[9] */
    const uint8_t *raw;                                              /* borrowed 452-byte record */
} realmrun_side_record;

/* Validates the fixed 4068-byte size (9 * 452, no file header). Short ->
 * TRUNCATED, otherwise mismatch -> INVALID. */
realmrun_err realmrun_sides_parse(const uint8_t *data, size_t len, realmrun_sides *out);

/* Borrowed pointer to side record `i` (0..8, 452 bytes; slots 0..7 are playable
 * sides at i*452, slot 8 is Neutrals at offset 3616); NULL if out of range. */
const uint8_t *realmrun_sides_record(const realmrun_sides *s, int i);

/* Borrowed pointer to the Neutrals record (slot 8 at byte offset 3616), or NULL
 * if `s` is invalid. */
const uint8_t *realmrun_sides_neutral_record(const realmrun_sides *s);

/* 1 if side slot `i` (0..8, including slot 8 Neutrals) is active (u8@0 != 0),
 * 0 otherwise / out of range. */
int realmrun_sides_active(const realmrun_sides *s, int i);

/* Number of active playable sides in slots 0..7 (0..8). Slot 8 (Neutrals) is
 * not counted as a playable side. */
int realmrun_sides_active_count(const realmrun_sides *s);

/* Parses a single 452-byte side record buffer into *out. Short -> TRUNCATED,
 * over-long or NULL -> INVALID. Each fixed-width string slot is stopped at the
 * first 0x00 inside the slot (or at the slot boundary if unterminated). */
realmrun_err realmrun_side_record_parse(const uint8_t *raw, size_t len,
                                        realmrun_side_record *out);

/* Decodes side slot `i` (0..8; 0..7 playable sides, 8 Neutrals) into *out.
 * Returns REALMRUN_E_OVERRUN if `i` is out of range, REALMRUN_E_INVALID on bad
 * args. */
realmrun_err realmrun_sides_get(const realmrun_sides *s, int i,
                                realmrun_side_record *out);

/* Decodes the Neutrals slot (slot 8 at byte offset 3616) into *out. */
realmrun_err realmrun_sides_neutral(const realmrun_sides *s,
                                    realmrun_side_record *out);

/* ======================================================================== */
/* AREA.DAT - named regions (optional)                                      */
/* ======================================================================== */

#define REALMRUN_AREA_RECORD 34 /* no leading count field */

typedef struct {
    const uint8_t *records; /* borrowed: whole file */
    size_t count;           /* len / 34 */
} realmrun_area_table;

/* Parses an AREA.DAT buffer: no count header, len must be a nonzero multiple of
 * 34, count = len/34. Empty (0 bytes) -> REALMRUN_E_INVALID (a present AREA.DAT
 * holds at least one record; absence is handled by the directory layer, not
 * here). len not divisible by 34 -> REALMRUN_E_INVALID. */
realmrun_err realmrun_area_parse(const uint8_t *data, size_t len, realmrun_area_table *out);

/* Reads the name slot (name[<=34]@0, NUL-terminated) of area record `index`.
 * out is always NUL-terminated. REALMRUN_E_OVERRUN if index >= count. */
realmrun_err realmrun_area_name(const realmrun_area_table *t, size_t index,
                                char *out, size_t out_size);

/* ======================================================================== */
/* Fixed-size opaque blobs                                                  */
/* ======================================================================== */

#define REALMRUN_TERRAIN_SIZE  508
#define REALMRUN_TERRCOL_SIZE  1942
#define REALMRUN_ITEM_SIZE     362  /* scenario item block (not the S-M1-02 ITM) */
#define REALMRUN_MISC_SIZE     348
#define REALMRUN_SCENARIO_MIN  375  /* SCENARIO.DAT is 375 or 376 B */
#define REALMRUN_SCENARIO_MAX  376
#define REALMRUN_WORLD_SIZE_A  9     /* WORLD.DAT (optional): 9 or 44 B */
#define REALMRUN_WORLD_SIZE_B  44

typedef struct {
    const uint8_t *data; /* borrowed */
    size_t len;
} realmrun_blob;

/* Validates that `len` equals `expected`, then borrows the buffer. Used for the
 * fixed-dimension per-scenario tables whose internal layout is unproven (?):
 * TERRAIN/TERRCOL/ITEM/MISC. Short -> TRUNCATED, mismatch -> INVALID. */
realmrun_err realmrun_scn_blob_parse(const uint8_t *data, size_t len,
                                     size_t expected, realmrun_blob *out);

/* SCENARIO.DAT: 375 or 376 bytes. Short -> TRUNCATED, otherwise -> INVALID. */
realmrun_err realmrun_scenario_meta_parse(const uint8_t *data, size_t len,
                                          realmrun_blob *out);

/* WORLD.DAT (optional): 9 or 44 bytes. Short -> TRUNCATED, otherwise ->
 * INVALID. */
realmrun_err realmrun_world_parse(const uint8_t *data, size_t len, realmrun_blob *out);

/* ======================================================================== */
/* Scenario directory handle                                               */
/* ======================================================================== */

/* STRAT_L/STRAT_S minimap sizes (8bpp BI_RGB BMP, S-M1-02 / S-M4-01). */
#define REALMRUN_STRAT_L_W 200
#define REALMRUN_STRAT_L_H 250
#define REALMRUN_STRAT_S_W 100
#define REALMRUN_STRAT_S_H 125

/* The files the reader knows about; index into the per-file presence/status
 * arrays below. Keep in sync with g_scn_files[] in scenario.c. */
typedef enum {
    REALMRUN_SCN_MAP = 0,
    REALMRUN_SCN_CITY,
    REALMRUN_SCN_RUIN,
    REALMRUN_SCN_SITE,
    REALMRUN_SCN_TERRAIN,
    REALMRUN_SCN_TERRCOL,
    REALMRUN_SCN_ITEM,
    REALMRUN_SCN_MISC,
    REALMRUN_SCN_SIDES,
    REALMRUN_SCN_SCENARIO,
    REALMRUN_SCN_AREA,    /* optional */
    REALMRUN_SCN_WORLD,   /* optional */
    REALMRUN_SCN_STRAT_L,
    REALMRUN_SCN_STRAT_S,
    REALMRUN_SCN_CITY_INI,   /* optional */
    REALMRUN_SCN_ARMY_INI,   /* optional */
    REALMRUN_SCN_HERO_INI,   /* optional */
    REALMRUN_SCN_ITEM_INI,   /* optional */
    REALMRUN_SCN_DIPLOM_INI, /* optional */
    REALMRUN_SCN_FILE_COUNT
} realmrun_scn_file;

typedef struct realmrun_scenario realmrun_scenario;

/* Opens the scenario directory `dir` through a case-insensitive VFS rooted at
 * `dir`, reads every known file into an owned buffer, and parses the ones with
 * a measured layout. MAP.DAT is required and must parse; if it fails,
 * realmrun_scenario_open returns that error and allocates nothing. The required
 * placement/table/side files are parsed and their per-file status recorded
 * (query with realmrun_scenario_status); a parse failure in one of those does
 * NOT fail the open - the handle still reports W/H and the files that did parse,
 * which is what the diagnostic CLI needs. Optional files (AREA, WORLD) absent
 * are recorded as not-present, not errors.
 *
 * Returns REALMRUN_E_INVALID on bad args, REALMRUN_E_NOT_FOUND if the directory
 * or MAP.DAT does not resolve, REALMRUN_E_NOMEM on allocation failure, or the
 * MAP parse error; REALMRUN_OK otherwise. Free with realmrun_scenario_close. */
realmrun_err realmrun_scenario_open(realmrun_scenario **out, const char *dir);

void realmrun_scenario_close(realmrun_scenario *scn);

/* Accessors (valid after a successful open). */
const realmrun_map *realmrun_scenario_map(const realmrun_scenario *scn);

/* Parsed placement tables; NULL if the corresponding file failed to parse. */
const realmrun_placement_table *realmrun_scenario_cities(const realmrun_scenario *scn);
const realmrun_placement_table *realmrun_scenario_ruins(const realmrun_scenario *scn);
const realmrun_placement_table *realmrun_scenario_sites(const realmrun_scenario *scn);
const realmrun_sides *realmrun_scenario_sides(const realmrun_scenario *scn);

/* Parsed AREA.DAT table; NULL if absent or it failed to parse. The 256-record
 * form is the tile-indexed one (MAP cell +2); callers still bound +2 against
 * `count` before use (S-M4-01c). */
const realmrun_area_table *realmrun_scenario_areas(const realmrun_scenario *scn);

/* Borrowed raw bytes of file `f` (whatever was read, regardless of parse
 * status), with *out_len set. NULL (and *out_len 0) if the file is absent or
 * `f` is out of range. Lets a renderer parse a table the handle keeps only as a
 * size-validated blob (e.g. TERRCOL.DAT) without re-reading the directory. The
 * pointer is owned by `scn` and valid until realmrun_scenario_close. */
const uint8_t *realmrun_scenario_blob(const realmrun_scenario *scn, realmrun_scn_file f,
                                      size_t *out_len);

/* 1 if file `f` resolved in the directory, 0 otherwise. */
int realmrun_scenario_present(const realmrun_scenario *scn, realmrun_scn_file f);

/* Parse/validation status of file `f`: REALMRUN_OK if it parsed/size-validated,
 * REALMRUN_E_NOT_FOUND if absent, otherwise the parse error. Fixed-size blobs
 * (TERRAIN/TERRCOL/ITEM/MISC/SCENARIO) and the two BMPs are size-validated. */
realmrun_err realmrun_scenario_status(const realmrun_scenario *scn, realmrun_scn_file f);

/* Human-readable file name for `f` (e.g. "MAP.DAT"); "" if out of range. */
const char *realmrun_scenario_file_name(realmrun_scn_file f);

/* Decodes a strategic minimap via the BMP reader (S-M1-02), validating the
 * expected dimensions (large: 200x250, small: 100x125). The decoded image owns
 * its pixels; free with realmrun_bmp_free. REALMRUN_E_NOT_FOUND if the file is
 * absent, REALMRUN_E_INVALID on wrong dimensions, or the BMP decoder's error. */
realmrun_err realmrun_scenario_minimap(const realmrun_scenario *scn, int large,
                                       realmrun_bmp *out);

#endif
