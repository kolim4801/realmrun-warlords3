/* SPDX-License-Identifier: GPL-3.0-or-later */
/* TURN.PCX banner-art slice (recon 2026-11-08): vertical integration from an
 * in-memory PCX (same recipe as tests/test_pcx.c — RLE runs spanning row
 * boundaries, a literal >= 0xC0 as a 1-count run, EOF palette) through
 * realmrun_pcx_decode into the HUD turn banner: placement at the measured
 * fixed (20,53), deterministic nearest-index palette LUT (ties -> lowest
 * session index), the raw-index blit when no session palette is given,
 * fb-edge clipping, the D-017 procedural fallback on missing art, and
 * dirty-rect marking across hub/dismiss. Fully synthetic fixture; no original
 * asset ships (LEGAL §3/§4). */
#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE
#include "test_util.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../src/ui/hud.h"

/* --- in-memory PCX encoder (recipe shared with tests/test_pcx.c) --------- */

typedef struct {
    uint8_t *data;
    size_t len;
    size_t cap;
} bytebuf;

static void buf_push(bytebuf *b, uint8_t byte)
{
    if (b->len == b->cap) {
        b->cap = b->cap ? b->cap * 2 : 256;
        b->data = realloc(b->data, b->cap);
    }
    b->data[b->len++] = byte;
}

static void buf_push_u16le(bytebuf *b, uint16_t v)
{
    buf_push(b, (uint8_t)(v & 0xFF));
    buf_push(b, (uint8_t)(v >> 8));
}

/* Encodes `count` copies of `value` using the fewest RLE tokens (runs capped
 * at 63, literals only for a single copy of a value < 0xC0). */
static void encode_run(bytebuf *b, uint8_t value, size_t count)
{
    if (count == 1 && value < 0xC0) {
        buf_push(b, value);
        return;
    }
    while (count > 0) {
        size_t chunk = count > 63 ? 63 : count;
        buf_push(b, (uint8_t)(0xC0 | chunk));
        buf_push(b, value);
        count -= chunk;
    }
}

static void push_pcx_header(bytebuf *b, uint16_t width, uint16_t height,
                            uint16_t bytes_per_line, uint8_t palette_info)
{
    buf_push(b, 0x0A);                 /* manufacturer */
    buf_push(b, 5);                    /* version */
    buf_push(b, 1);                    /* encoding = RLE */
    buf_push(b, 8);                    /* bpp */
    buf_push_u16le(b, 0);              /* xmin */
    buf_push_u16le(b, 0);              /* ymin */
    buf_push_u16le(b, (uint16_t)(width - 1));  /* xmax */
    buf_push_u16le(b, (uint16_t)(height - 1)); /* ymax */
    buf_push_u16le(b, 300);            /* hdpi (noise) */
    buf_push_u16le(b, 300);            /* vdpi (noise) */
    for (int i = 0; i < 48; i++) buf_push(b, 0); /* 16-colour colormap */
    buf_push(b, 0);                    /* reserved */
    buf_push(b, 1);                    /* nplanes */
    buf_push_u16le(b, bytes_per_line);
    buf_push_u16le(b, palette_info);
    buf_push_u16le(b, 0);              /* hscreen size */
    buf_push_u16le(b, 0);              /* vscreen size */
    for (int i = 0; i < 54; i++) buf_push(b, 0); /* filler */
}

/* --- synthetic scenario fixture (helpers shared with tests/test_hud.c) --- */

typedef struct {
    const char *name;
    uint16_t    x, y;
    int         side;
} city_spec;

static void put_u16le(uint8_t *buf, size_t off, uint16_t v)
{
    buf[off + 0] = (uint8_t)(v & 0xFF);
    buf[off + 1] = (uint8_t)(v >> 8);
}

static void build_city_record(uint8_t *r, const city_spec *c)
{
    memset(r, 0, REALMRUN_CITY_STRIDE);
    if (c->name) { size_t n = strlen(c->name); memcpy(r, c->name, n); }
    put_u16le(r, REALMRUN_CITY_X, c->x);
    put_u16le(r, REALMRUN_CITY_Y, c->y);
    r[REALMRUN_CITY_OFF_LEVEL]  = 2;
    r[REALMRUN_CITY_OFF_INCOME] = 5;
    r[REALMRUN_CITY_OFF_OWNER]  = (uint8_t)c->side;
    memcpy(r + REALMRUN_CITY_OFF_PROD, "foot", 4);
}

static void write_file(const char *dir, const char *name, const uint8_t *data, size_t len)
{
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    FILE *f = fopen(path, "wb");
    if (!f) { fprintf(stderr, "fixture setup failed: %s\n", path); exit(2); }
    if (len) fwrite(data, 1, len, f);
    fclose(f);
}

static void make_fixture(char *dir_out, unsigned W, unsigned H, unsigned stride,
                         const city_spec *cities, int ncities,
                         const int *active, int nactive)
{
    char tmpl[] = "/tmp/realmrun-banner-art-XXXXXX";
    char *dir = mkdtemp(tmpl);
    CHECK(dir != NULL);
    if (!dir) exit(2);
    strcpy(dir_out, dir);

    size_t mapfile = REALMRUN_MAP_HEADER + (size_t)stride * H * REALMRUN_MAP_CELL;
    uint8_t *mapbuf = calloc(1, mapfile);
    put_u16le(mapbuf, 0, (uint16_t)W);
    put_u16le(mapbuf, 2, (uint16_t)H);
    put_u16le(mapbuf, 4, (uint16_t)stride);
    uint16_t log2s = 0;
    while ((1u << log2s) < stride) log2s++;
    put_u16le(mapbuf, 6, log2s);
    put_u16le(mapbuf, 8, (uint16_t)(stride * H));
    put_u16le(mapbuf, 10, REALMRUN_MAP_MINI_H);
    put_u16le(mapbuf, 12, REALMRUN_MAP_MINI_W);
    write_file(dir, "MAP.DAT", mapbuf, mapfile);
    free(mapbuf);

    size_t clen = 2 + (size_t)ncities * REALMRUN_CITY_STRIDE;
    uint8_t *city = calloc(1, clen);
    put_u16le(city, 0, (uint16_t)ncities);
    for (int i = 0; i < ncities; i++)
        build_city_record(city + 2 + (size_t)i * REALMRUN_CITY_STRIDE, &cities[i]);
    write_file(dir, "CITY.DAT", city, clen);
    free(city);

    uint8_t sides[REALMRUN_SIDES_SIZE];
    memset(sides, 0, sizeof(sides));
    for (int i = 0; i < nactive; i++)
        sides[active[i] * REALMRUN_SIDES_RECORD] = 1;
    write_file(dir, "SIDES.DAT", sides, sizeof(sides));
}

static void cleanup_fixture(const char *dir)
{
    const char *names[] = {"MAP.DAT", "CITY.DAT", "SIDES.DAT"};
    char path[1024];
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        snprintf(path, sizeof(path), "%s/%s", dir, names[i]);
        unlink(path);
    }
    rmdir(dir);
}

/* --- TURN-shaped mini PCX: 8x6, run spanning a row boundary, literal
 * >= 0xC0, EOF palette with crafted RGB entries. Pixel layout:
 * offsets 0..9 -> index 1, 10 -> 0xC5 (197), 11 -> index 2, 12..47 -> 3. --- */

static void build_turn_fixture(bytebuf *b)
{
    push_pcx_header(b, 8, 6, 8, 1);
    encode_run(b, 0x01, 10); /* spans the row boundary at offset 8 */
    encode_run(b, 0xC5, 1);  /* literal value >= 0xC0: 1-count run token */
    encode_run(b, 0x02, 1);  /* plain literal */
    encode_run(b, 0x03, 36); /* fills to bpl * height = 48 */
    buf_push(b, 0x0C);       /* EOF palette marker */
    b->cap = b->len + 768;
    b->data = realloc(b->data, b->cap);
    b->len += 768;
    uint8_t *pal = b->data + (b->len - 768);
    memset(pal, 0, 768);
    pal[3 * 1 + 0] = 250; pal[3 * 1 + 1] = 10; pal[3 * 1 + 2] = 20; /* near red  */
    pal[3 * 2 + 0] = 5;   pal[3 * 2 + 1] = 5;   pal[3 * 2 + 2] = 5;  /* near black */
    pal[3 * 3 + 0] = 128; pal[3 * 3 + 1] = 128; pal[3 * 3 + 2] = 128;/* tie pivot */
    pal[3 * 197 + 0] = 197; pal[3 * 197 + 1] = 197; pal[3 * 197 + 2] = 197;
}

int main(void)
{
    bytebuf b = {0};
    build_turn_fixture(&b);

    realmrun_pcx art;
    realmrun_err err = realmrun_pcx_decode(b.data, b.len, &art);
    CHECK(err == REALMRUN_OK);
    free(b.data);
    if (err != REALMRUN_OK)
        TEST_EXIT();

    /* Decode fidelity for the TURN-shaped recipe. */
    CHECK(art.width == 8 && art.height == 6);
    CHECK(art.pixels[0] == 1 && art.pixels[9] == 1);   /* run spans row boundary */
    CHECK(art.pixels[10] == 197);                      /* literal >= 0xC0 */
    CHECK(art.pixels[11] == 2);
    CHECK(art.pixels[12] == 3 && art.pixels[47] == 3);
    CHECK(art.palette[3 * 1 + 0] == 250);
    CHECK(art.palette[3 * 197 + 2] == 197);

    /* Session palette: 4 = black, 9 = red, 17/18 equidistant around entry 3;
     * everything else 200-gray (index 0 is the first such entry). */
    uint8_t spal[768];
    for (int i = 0; i < 256; i++) {
        spal[3 * i + 0] = 200; spal[3 * i + 1] = 200; spal[3 * i + 2] = 200;
    }
    spal[3 * 4 + 0] = 0;   spal[3 * 4 + 1] = 0;   spal[3 * 4 + 2] = 0;
    spal[3 * 9 + 0] = 255; spal[3 * 9 + 1] = 0;   spal[3 * 9 + 2] = 0;
    spal[3 * 17 + 0] = 100; spal[3 * 17 + 1] = 100; spal[3 * 17 + 2] = 100;
    spal[3 * 18 + 0] = 156; spal[3 * 18 + 1] = 156; spal[3 * 18 + 2] = 156;

    char dir[1024];
    const city_spec cs[] = {
        { "Alpha", 0, 0, 1 },
        { "Bravo", 6, 6, 2 }
    };
    const int active[] = { 1, 2 };
    make_fixture(dir, 8, 8, 8, cs, 2, active, 2);

    realmrun_frontend_opts fopts = {0};
    fopts.scenario_dir = dir;
    fopts.seed = 42;
    fopts.start_treasury = 100;
    fopts.have_ai_mask = 1;
    fopts.ai_mask = 0;
    realmrun_frontend_session fs;
    CHECK(realmrun_frontend_session_open(&fs, &fopts) == REALMRUN_OK);

    realmrun_seats seats;
    realmrun_seats_init(&seats, 8);
    realmrun_seats_set_hotseat(&seats, 1);
    CHECK(realmrun_seats_assign_human(&seats, 1, "Alice", 1, REALMRUN_INSTANCE_KMT) == REALMRUN_OK);
    realmrun_frontend_session_attach_seats(&fs, &seats);
    CHECK(realmrun_frontend_session_banner_up(&fs) == 1);

    realmrun_redraw_config rcfg = { .fb_w = REALMRUN_HUD_FB_W,
                                    .fb_h = REALMRUN_HUD_FB_H,
                                    .timer_period_ms = REALMRUN_REDRAW_TIMER_UNSET };
    realmrun_redraw rd;
    realmrun_redraw_init(&rd, &rcfg);

    /* Mapped blit: deterministic LUT (ties -> lowest session index). */
    realmrun_hud_config hcfg = { .ink = 2, .bg = 1, .turn_art = &art,
                                 .session_palette = spal, .redraw = &rd };
    realmrun_hud_view_model hud;
    realmrun_hud_init(&hud, &hcfg);
    CHECK(hud.turn_art == &art && hud.turn_art_mapped == 1);
    CHECK(hud.turn_art_lut[1] == 9);   /* near-red -> session red */
    CHECK(hud.turn_art_lut[2] == 4);   /* near-black -> session black */
    CHECK(hud.turn_art_lut[3] == 17);  /* tie 17/18 -> lowest index */
    CHECK(hud.turn_art_lut[197] == 0); /* 197-gray -> first 200-gray entry */

    /* hub: the transition dirties the band union the art bounds. */
    CHECK(realmrun_hud_sync(&hud, &fs) == 1);
    CHECK(hud.banner_up == 1);
    CHECK(hud.marks >= 1);
    {
        int found = 0;
        for (int i = 0; i < rd.nrects; i++)
            if (rd.rects[i].x == 20 && rd.rects[i].y == 53 &&
                rd.rects[i].w == 500 && rd.rects[i].h == 247)
                found = 1;
        CHECK(found);
    }

    uint8_t fb[REALMRUN_HUD_FB_W * REALMRUN_HUD_FB_H];
    memset(fb, 0xAA, sizeof(fb));
    realmrun_hud_render(&hud, &fs, fb, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H,
                        REALMRUN_HUD_FB_W);
    /* Placement at the measured fixed (20,53), through the LUT. */
    CHECK(fb[53 * REALMRUN_HUD_FB_W + 20] == 9); /* art idx 1 */
    CHECK(fb[54 * REALMRUN_HUD_FB_W + 22] == 0); /* art idx 197 (offset 10) */
    CHECK(fb[54 * REALMRUN_HUD_FB_W + 23] == 4); /* art idx 2 (offset 11) */
    CHECK(fb[54 * REALMRUN_HUD_FB_W + 24] == 17);/* art idx 3 (offset 12) */
    CHECK(fb[58 * REALMRUN_HUD_FB_W + 27] == 17);/* last art pixel */

    /* Raw-index blit: no session palette -> the art's own indexes land. */
    realmrun_hud_config rawcfg = { .ink = 2, .bg = 1, .turn_art = &art };
    realmrun_hud_view_model rawhud;
    realmrun_hud_init(&rawhud, &rawcfg);
    CHECK(rawhud.turn_art == &art && rawhud.turn_art_mapped == 0);
    memset(fb, 0xAA, sizeof(fb));
    realmrun_hud_render(&rawhud, &fs, fb, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H,
                        REALMRUN_HUD_FB_W);
    CHECK(fb[53 * REALMRUN_HUD_FB_W + 20] == 1);
    CHECK(fb[54 * REALMRUN_HUD_FB_W + 22] == 197);
    CHECK(fb[58 * REALMRUN_HUD_FB_W + 27] == 3);

    /* Clipping at fb edges: 24x56 target keeps x 20..23 / y 53..55 only. */
    uint8_t small[24 * 56];
    memset(small, 0xAA, sizeof(small));
    realmrun_hud_render(&hud, &fs, small, 24, 56, 24);
    CHECK(small[53 * 24 + 23] == 9);   /* art idx 1 at (23,53) (offset 3) */
    CHECK(small[53 * 24 + 19] == 0xAA);
    CHECK(small[40 * 24 + 5] == 0xAA);

    /* Fallback: no art -> nothing painted at the art origin, band intact. */
    realmrun_hud_config nocfg = { .ink = 2, .bg = 1 };
    realmrun_hud_view_model nohud;
    realmrun_hud_init(&nohud, &nocfg);
    CHECK(nohud.turn_art == NULL && nohud.turn_art_mapped == 0);
    memset(fb, 0, sizeof(fb));
    realmrun_hud_render(&nohud, &fs, fb, REALMRUN_HUD_FB_W, REALMRUN_HUD_FB_H,
                        REALMRUN_HUD_FB_W);
    CHECK(fb[53 * REALMRUN_HUD_FB_W + 20] == 0);
    CHECK(fb[(REALMRUN_HUD_TURN_BANNER_Y + 4) * REALMRUN_HUD_FB_W +
             REALMRUN_HUD_TURN_BANNER_X + 4] == 1);

    /* dismiss: the banner_up -> 0 transition marks the union again. */
    CHECK(realmrun_frontend_session_confirm(&fs) == 1);
    {
        uint64_t marks_before = hud.marks;
        CHECK(realmrun_hud_sync(&hud, &fs) == 1);
        CHECK(hud.banner_up == 0);
        CHECK(hud.marks > marks_before);
    }

    realmrun_frontend_session_close(&fs);
    realmrun_pcx_free(&art);
    cleanup_fixture(dir);
    TEST_EXIT();
}
