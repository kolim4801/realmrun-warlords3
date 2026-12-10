/* SPDX-License-Identifier: GPL-3.0-or-later */
/* perf-mkscn DIR [W H] [--sides N] [--cities M] - write a SYNTHETIC Warlords III
 * scenario directory for the resource-budget harness (tools/perf-budget.sh,
 * T-E-05a / T-E-05b).
 *
 * Every byte is built from the reimplemented S-M4-01 / S-M4-01d format
 * constants in src/core/scenario.h + src/core/city.h; NO game data, names,
 * colours or original bytes are ever read or copied. It mirrors how
 * tests/test_scenario.c builds its synthetic fixtures, but as a standalone
 * generator the harness can point `realmrun-scn` at for a headless peak-RSS run.
 * The heap use here is fine - this is a tools/ helper, not an engine path.
 *
 * The scenario is valid enough for realmrun_scenario_open() AND for the hotseat
 * turn loop (realmrun-scn --turns): `--sides N` active player sides (SIDES slots
 * 1..N, default 2) own `--cities M` cities (default 6) cycled over the players
 * plus a neutral slot, each with valid level/style/owner/income fields, so the
 * loop runs its full N side-turns (nobody is eliminated) without ever touching an
 * original rule or value.
 *
 * For the AI turn-time workload (T-E-05b: a larger map, several sides/cities and
 * live stacks) the player-owned cities also carry two produced-army tags, so when
 * the AI plays them (realmrun-scn --ai-sides) it builds stacks and routes them at
 * the neutral/enemy cities - a representative AI path-finding load. The tags are
 * inert without an AI (the plain turn loop selects no production), so the same
 * generator serves both the T-E-05a peak-RSS runs and the T-E-05b AI runs. */
#define _POSIX_C_SOURCE 200809L
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "src/core/city.h"      /* REALMRUN_CITY_OFF_*  */
#include "src/core/scenario.h"  /* every container/placement constant */

static void put_u16le(uint8_t *buf, size_t off, uint16_t v)
{
    buf[off + 0] = (uint8_t)(v & 0xFF);
    buf[off + 1] = (uint8_t)(v >> 8);
}

static void put_str(uint8_t *buf, size_t off, size_t cap, const char *s)
{
    size_t n = strlen(s);
    if (n > cap - 1) n = cap - 1;
    memcpy(buf + off, s, n);
    buf[off + n] = 0x00;
}

static void write_file(const char *dir, const char *name,
                       const uint8_t *data, size_t len)
{
    char path[2048];
    int n = snprintf(path, sizeof(path), "%s/%s", dir, name);
    if (n < 0 || (size_t)n >= sizeof(path)) {
        fprintf(stderr, "perf-mkscn: path too long: %s/%s\n", dir, name);
        exit(2);
    }
    FILE *f = fopen(path, "wb");
    if (!f) { fprintf(stderr, "perf-mkscn: cannot write %s\n", path); exit(2); }
    if (len) {
        if (fwrite(data, 1, len, f) != len) {
            fprintf(stderr, "perf-mkscn: short write %s\n", path);
            fclose(f);
            exit(2);
        }
    }
    /* fclose can surface buffered-write errors that fwrite() did not: a small
     * file may pass fwrite() and only fail to flush on close. */
    if (fclose(f) != 0) {
        fprintf(stderr, "perf-mkscn: write error closing %s\n", path);
        exit(2);
    }
}

/* nextPow2(w) + its log2, matching the MAP.DAT rowStride invariant. */
static void stride_of(unsigned w, uint16_t *stride, uint16_t *log2)
{
    uint16_t s = 1, l = 0;
    while (s < w) { s = (uint16_t)(s << 1); l++; }
    *stride = s;
    *log2 = l;
}

/* MAP.DAT: 18-byte header + rowStride*H row-major 10-byte cells (all cells
 * zero-filled - passable neutral terrain; the turn loop never reads cell bytes
 * and no cell field meaning is assumed). */
static void write_map(const char *dir, unsigned w, unsigned h)
{
    uint16_t stride, log2;
    stride_of(w, &stride, &log2);
    /* The padded tile count (stride*h) is stored in a u16 header field and
     * realmrun_map_parse() rejects any product above 65535 (e.g. 256x256
     * overflows to 0). Reject it here rather than write a wrong file. */
    size_t tiles = (size_t)stride * h;
    if (tiles > 0xFFFFu) {
        fprintf(stderr, "perf-mkscn: map %ux%u padded tile count %zu exceeds 65535\n",
                w, h, tiles);
        exit(2);
    }
    size_t payload = tiles * REALMRUN_MAP_CELL;
    size_t len = REALMRUN_MAP_HEADER + payload;
    uint8_t *buf = calloc(1, len);
    if (!buf) { fprintf(stderr, "perf-mkscn: OOM map\n"); exit(2); }
    put_u16le(buf, 0, (uint16_t)w);
    put_u16le(buf, 2, (uint16_t)h);
    put_u16le(buf, 4, stride);
    put_u16le(buf, 6, log2);
    put_u16le(buf, 8, (uint16_t)tiles);
    put_u16le(buf, 10, REALMRUN_MAP_MINI_H);
    put_u16le(buf, 12, REALMRUN_MAP_MINI_W);
    /* +14, +16 reserved: already zero */
    write_file(dir, "MAP.DAT", buf, len);
    free(buf);
}

/* CITY.DAT: `count` records; owners cycle over the `sides` player slots 1..sides
 * then one neutral, so every player keeps cities for the whole run AND there are
 * neutral capture targets for the baseline AI. Valid level(1)/style(0)/income
 * fields throughout. Player-owned cities carry two NUL-terminated produced-army
 * tags in [170, 206) so the AI (--ai-sides) can build and move stacks; neutral
 * cities are production-free (neutral never takes a turn) and serve as targets. */
static void write_cities(const char *dir, unsigned w, unsigned h,
                         unsigned count, unsigned sides)
{
    size_t len = 2 + (size_t)count * REALMRUN_CITY_STRIDE;
    uint8_t *buf = calloc(1, len);
    if (!buf) { fprintf(stderr, "perf-mkscn: OOM city\n"); exit(2); }
    put_u16le(buf, 0, (uint16_t)count);
    unsigned cycle = sides + 1; /* sides players + one neutral slot */
    for (unsigned i = 0; i < count; i++) {
        uint8_t *r = buf + 2 + (size_t)i * REALMRUN_CITY_STRIDE;
        char name[REALMRUN_SCN_NAME + 1];
        snprintf(name, sizeof(name), "city%u", i);
        put_str(r, 0, REALMRUN_SCN_NAME + 1, name);
        /* distinct in-bounds tiles */
        put_u16le(r, REALMRUN_CITY_X, (uint16_t)(i % w));
        put_u16le(r, REALMRUN_CITY_Y, (uint16_t)((i * 3 + 1) % h));
        unsigned slot = i % cycle;  /* 0..sides-1 => a player; == sides => neutral */
        uint8_t owner = (slot < sides) ? (uint8_t)(slot + 1) : 0;
        r[REALMRUN_CITY_OFF_DEFENCE] = 100;
        r[REALMRUN_CITY_OFF_LEVEL]   = 1;
        r[REALMRUN_CITY_OFF_INCOME]  = 20;
        r[REALMRUN_CITY_OFF_STYLE]   = 0; /* < REALMRUN_CITY_STYLE_MAX */
        r[REALMRUN_CITY_OFF_OWNER]   = owner;
        /* Player cities produce; neutral cities stay empty. The literal packs two
         * NUL-terminated tags ("u0","u1") with a trailing NUL that, against the
         * calloc-zeroed tail, is the empty slot ending the list (city.c). */
        if (owner != 0) {
            static const char tags[] = "u0\0u1"; /* 6 bytes incl. trailing NUL */
            memcpy(r + REALMRUN_CITY_OFF_PROD, tags, sizeof(tags));
        }
    }
    write_file(dir, "CITY.DAT", buf, len);
    free(buf);
}

/* RUIN.DAT: `count` records, name + in-bounds coords, everything else zero. */
static void write_ruins(const char *dir, unsigned w, unsigned h, unsigned count)
{
    size_t len = 2 + (size_t)count * REALMRUN_RUIN_STRIDE;
    uint8_t *buf = calloc(1, len);
    if (!buf) { fprintf(stderr, "perf-mkscn: OOM ruin\n"); exit(2); }
    put_u16le(buf, 0, (uint16_t)count);
    for (unsigned i = 0; i < count; i++) {
        uint8_t *r = buf + 2 + (size_t)i * REALMRUN_RUIN_STRIDE;
        char name[REALMRUN_SCN_NAME + 1];
        snprintf(name, sizeof(name), "ruin%u", i);
        put_str(r, 0, REALMRUN_SCN_NAME + 1, name);
        put_u16le(r, REALMRUN_RUIN_X, (uint16_t)((i * 2 + 2) % w));
        put_u16le(r, REALMRUN_RUIN_Y, (uint16_t)((i * 5 + 3) % h));
    }
    write_file(dir, "RUIN.DAT", buf, len);
    free(buf);
}

/* SIDES.DAT: fixed 4068 bytes; mark player slots 1..sides active (slot 0 is the
 * neutral side and is never activated). */
static void write_sides(const char *dir, unsigned sides)
{
    uint8_t *buf = calloc(1, REALMRUN_SIDES_SIZE);
    if (!buf) { fprintf(stderr, "perf-mkscn: OOM sides\n"); exit(2); }
    for (unsigned s = 1; s <= sides; s++)
        buf[s * REALMRUN_SIDES_RECORD] = 1;
    write_file(dir, "SIDES.DAT", buf, REALMRUN_SIDES_SIZE);
    free(buf);
}

/* 8bpp BI_RGB BMP with a 256-entry palette; pixels zero. */
static void write_bmp(const char *dir, const char *name, uint16_t w, uint16_t h)
{
    uint32_t row = ((uint32_t)w + 3u) & ~3u; /* 4-byte aligned rows */
    uint32_t pixels = row * h;
    uint32_t pix_off = 54 + 1024;
    size_t len = (size_t)pix_off + pixels;
    uint8_t *b = calloc(1, len);
    if (!b) { fprintf(stderr, "perf-mkscn: OOM bmp\n"); exit(2); }
    b[0] = 'B'; b[1] = 'M';
    b[2] = (uint8_t)len; b[3] = (uint8_t)(len >> 8);
    b[4] = (uint8_t)(len >> 16); b[5] = (uint8_t)(len >> 24);
    b[10] = (uint8_t)pix_off; b[11] = (uint8_t)(pix_off >> 8);
    b[12] = (uint8_t)(pix_off >> 16); b[13] = (uint8_t)(pix_off >> 24);
    b[14] = 40;                 /* info header size */
    b[18] = (uint8_t)w; b[19] = (uint8_t)(w >> 8);
    b[22] = (uint8_t)h; b[23] = (uint8_t)(h >> 8);
    b[26] = 1;                  /* planes */
    b[28] = 8;                  /* bpp */
    write_file(dir, name, b, len);
    free(b);
}

/* Parse one --flag's integer value (argv[*pi+1]) in [lo, hi]; advances *pi past
 * the value on success. Exits 2 with a usage note on a missing/garbage/out-of-
 * range value. */
static unsigned flag_value(int argc, char **argv, int *pi,
                           const char *flag, long lo, long hi)
{
    if (*pi + 1 >= argc) {
        fprintf(stderr, "perf-mkscn: %s needs a value %ld..%ld\n", flag, lo, hi);
        exit(2);
    }
    const char *s = argv[++(*pi)];
    char *end = NULL;
    long v = strtol(s, &end, 10);
    if (end == s || *end != '\0' || v < lo || v > hi) {
        fprintf(stderr, "perf-mkscn: %s: expected integer %ld..%ld, got '%s'\n",
                flag, lo, hi, s);
        exit(2);
    }
    return (unsigned)v;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: perf-mkscn DIR [W H] [--sides N] [--cities M]\n");
        fprintf(stderr, "  write a synthetic scenario directory (no game data)\n");
        fprintf(stderr, "  W H:      map size (default 128 128; padded W*H must be <= 65535)\n");
        fprintf(stderr, "  --sides:  active player sides 1..7 (default 2)\n");
        fprintf(stderr, "  --cities: total cities 1..%d (default 6)\n", REALMRUN_CITY_POOL);
        return 2;
    }
    const char *dir = argv[1];
    unsigned w = 128, h = 128, sides = 2, cities = 6;

    int i = 2;
    /* optional positional W H (both must be present and numeric; a leading '-'
     * marks a flag, so W/H are only consumed when neither looks like one). */
    if (i + 1 < argc && argv[i][0] != '-' && argv[i + 1][0] != '-') {
        long lw = strtol(argv[i], NULL, 10);
        long lh = strtol(argv[i + 1], NULL, 10);
        if (lw >= 1 && lw <= 4096 && lh >= 1 && lh <= 4096) {
            w = (unsigned)lw;
            h = (unsigned)lh;
        }
        i += 2;
    }
    for (; i < argc; i++) {
        if (!strcmp(argv[i], "--sides"))
            sides = flag_value(argc, argv, &i, "--sides", 1, REALMRUN_SIDES_COUNT - 1);
        else if (!strcmp(argv[i], "--cities"))
            cities = flag_value(argc, argv, &i, "--cities", 1, REALMRUN_CITY_POOL);
        else {
            fprintf(stderr, "perf-mkscn: unknown argument '%s'\n", argv[i]);
            return 2;
        }
    }

    write_map(dir, w, h);
    write_cities(dir, w, h, cities, sides);
    write_ruins(dir, w, h, 3);

    uint8_t empty_site[2] = { 0, 0 }; /* SITE.DAT: count 0 */
    write_file(dir, "SITE.DAT", empty_site, sizeof(empty_site));

    uint8_t *zeros = calloc(1, REALMRUN_TERRCOL_SIZE);
    if (!zeros) { fprintf(stderr, "perf-mkscn: OOM blob\n"); return 2; }
    write_file(dir, "TERRAIN.DAT", zeros, REALMRUN_TERRAIN_SIZE);
    write_file(dir, "TERRCOL.DAT", zeros, REALMRUN_TERRCOL_SIZE);
    write_file(dir, "ITEM.DAT", zeros, REALMRUN_ITEM_SIZE);
    write_file(dir, "MISC.DAT", zeros, REALMRUN_MISC_SIZE);
    write_file(dir, "SCENARIO.DAT", zeros, REALMRUN_SCENARIO_MIN);
    free(zeros);

    write_sides(dir, sides);
    write_bmp(dir, "STRAT_L.BMP", REALMRUN_STRAT_L_W, REALMRUN_STRAT_L_H);
    write_bmp(dir, "STRAT_S.BMP", REALMRUN_STRAT_S_W, REALMRUN_STRAT_S_H);

    fprintf(stderr, "perf-mkscn: wrote synthetic %ux%u scenario (%u sides, %u cities) to %s\n",
            w, h, sides, cities, dir);
    return 0;
}
