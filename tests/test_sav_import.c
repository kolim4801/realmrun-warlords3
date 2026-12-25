/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Synthetic-only tests for clean-room .SAV inspector & importer (Phase 6). */
#define _POSIX_C_SOURCE 200809L
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE 1
#endif

#include <dirent.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../src/core/editor.h"
#include "../src/core/frontend_session.h"
#include "../src/core/sav_import.h"
#include "../src/core/seats.h"
#include "test_util.h"

static void put_u16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
}

static void put_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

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
    /* 1. Build a completely synthetic .SAV container matching the 32x32 map */
    const uint16_t w = 32u, h = 32u, stride = 32u;
    const uint16_t cells = (uint16_t)(stride * h);
    const size_t cells_end = 0x0964u + (size_t)cells * 10u;
    const size_t sides_off = cells_end + 128u;
    const size_t cities_hdr = sides_off + 8u * 504u + 0x0142u;
    const uint16_t city_n = 3u;
    const size_t total = cities_hdr + 2u + (size_t)city_n * 222u + 32u;

    uint8_t *buf = calloc(total, 1);
    CHECK(buf != NULL);
    if (!buf) TEST_EXIT();

    memcpy(buf + 0x0000u, "SynSave", 8);
    memcpy(buf + 0x0020u, "SYNTH.SAV", 10);
    put_u32(buf + 0x0048u, 3u);
    memcpy(buf + 0x093du, "Fantasy", 8);
    memcpy(buf + 0x0946u, "synscn", 7);
    put_u16(buf + 0x0952u, w);
    put_u16(buf + 0x0954u, h);
    put_u16(buf + 0x0956u, stride);
    put_u16(buf + 0x0958u, 5u);
    put_u16(buf + 0x095au, cells);
    put_u16(buf + 0x095cu, 250u);
    put_u16(buf + 0x095eu, 200u);

    /* Side 1 (slot 0) = Alpha, Side 2 (slot 1) = Beta, Side 8 (slot 7) = Neutrals */
    uint8_t *s0 = buf + sides_off + 0u * 504u;
    s0[0] = 1u; s0[1] = 1u; s0[2] = 1u;
    memcpy(s0 + 4u, "Alpha", 6);
    put_u32(s0 + 0xe4u, 777u);

    uint8_t *s1 = buf + sides_off + 1u * 504u;
    s1[0] = 1u; s1[1] = 1u; s1[2] = 1u;
    memcpy(s1 + 4u, "Beta", 5);
    put_u32(s1 + 0xe4u, 555u);

    uint8_t *sn = buf + sides_off + 7u * 504u;
    sn[0] = 1u; sn[1] = 1u; sn[2] = 1u;
    memcpy(sn + 4u, "Neutrals", 9);
    put_u32(sn + 0xe4u, 100u);

    put_u16(buf + cities_hdr, city_n);
    uint8_t *c0 = buf + cities_hdr + 2u;
    put_u16(c0 + 0u, 4u); put_u16(c0 + 2u, 4u);
    memcpy(c0 + 4u, "AlphaCap", 9);
    c0[0xa4u] = 4u; c0[0xa5u] = 1u; c0[0xa7u] = 35u;
    memcpy(c0 + 0xaau, "Infantry", 9);

    uint8_t *c1 = c0 + 222u;
    put_u16(c1 + 0u, 24u); put_u16(c1 + 2u, 24u);
    memcpy(c1 + 4u, "BetaCap", 8);
    c1[0xa4u] = 3u; c1[0xa5u] = 2u; c1[0xa7u] = 22u;
    memcpy(c1 + 0xaau, "Infantry", 9);

    uint8_t *c2 = c1 + 222u;
    put_u16(c2 + 0u, 14u); put_u16(c2 + 2u, 14u);
    memcpy(c2 + 4u, "FreedKeep", 10);
    c2[0xa4u] = 2u; c2[0xa5u] = 2u; c2[0xa7u] = 20u; /* captured from Neutral by Beta */
    memcpy(c2 + 0xaau, "Infantry", 9);

    realmrun_sav_info info;
    CHECK(realmrun_sav_inspect_buf(buf, total, &info) == REALMRUN_OK);
    CHECK(strcmp(info.title, "SynSave") == 0);
    CHECK(strcmp(info.scenario_tag, "synscn") == 0);
    CHECK(info.map_w == 32u && info.map_h == 32u);
    CHECK(info.sides[0].treasury == 777u && info.sides[1].treasury == 555u);
    CHECK(info.city_count == 3u && info.cities[2].owner == 2u);

    /* Reject truncated & bad-signature inputs */
    CHECK(realmrun_sav_inspect_buf(buf, 100u, &info) == REALMRUN_E_TRUNCATED);
    buf[sides_off + 7u * 504u + 4u] = 'X';
    CHECK(realmrun_sav_inspect_buf(buf, total, &info) == REALMRUN_E_INVALID);
    buf[sides_off + 7u * 504u + 4u] = 'N';

    /* 2. Build a matching 32x32 scenario via clean-room editor & import SAV */
    const char *base_dir = getenv("TMPDIR") ? getenv("TMPDIR") : "/srv/storage/tmp";
    char tmpl[512];
    snprintf(tmpl, sizeof(tmpl), "%s/realmrun-sav-XXXXXX", base_dir);
    char *dir = mkdtemp(tmpl);
    CHECK(dir != NULL);
    if (!dir) { free(buf); TEST_EXIT(); }

    realmrun_editor ed;
    CHECK(realmrun_editor_new(&ed, 32u, 32u, "SynScn") == REALMRUN_OK);
    ed.side_count = 2;
    snprintf(ed.side_names[1], sizeof(ed.side_names[1]), "Alpha");
    snprintf(ed.side_names[2], sizeof(ed.side_names[2]), "Beta");
    ed.cities[0].x = 4u;  ed.cities[0].y = 4u;  snprintf(ed.cities[0].name, sizeof(ed.cities[0].name), "AlphaCap");
    ed.cities[1].x = 24u; ed.cities[1].y = 24u; snprintf(ed.cities[1].name, sizeof(ed.cities[1].name), "BetaCap");
    CHECK(realmrun_editor_place_city(&ed, 14u, 14u, 0u, 1u, "FreedKeep") == REALMRUN_OK);
    CHECK(realmrun_editor_save(&ed, dir) == REALMRUN_OK);

    realmrun_sav_info info2;
    CHECK(realmrun_sav_inspect_buf(buf, total, &info2) == REALMRUN_OK);

    realmrun_frontend_session fs;
    realmrun_seats seats;
    realmrun_seats_init(&seats, REALMRUN_SIDES_COUNT);
    realmrun_frontend_opts fopts;
    memset(&fopts, 0, sizeof(fopts));
    fopts.scenario_dir = dir;
    fopts.seats = &seats;
    fopts.seed = 9u;
    fopts.start_treasury = 50;
    CHECK(realmrun_frontend_session_open(&fs, &fopts) == REALMRUN_OK);
    if (fs.opened) {
        CHECK(realmrun_sav_import_to_session(&info2, &fs) == REALMRUN_OK);
        CHECK(fs.session.game.sides[1].treasury == 777);
        CHECK(fs.session.game.sides[2].treasury == 555);
        CHECK(fs.session.game.cities.cities[2].side == 2);
        CHECK(fs.session.game.cities.cities[2].income == 20);

        char sav_path[640];
        snprintf(sav_path, sizeof(sav_path), "%s/imported.sav", dir);
        CHECK(realmrun_frontend_session_save_file(&fs, sav_path) == REALMRUN_OK);
        realmrun_frontend_session_close(&fs);

        /* Verify RRSV reload preserves imported gold & city owner */
        fopts.load_path = sav_path;
        CHECK(realmrun_frontend_session_open(&fs, &fopts) == REALMRUN_OK);
        if (fs.opened) {
            CHECK(fs.session.game.sides[1].treasury == 777);
            CHECK(fs.session.game.cities.cities[2].side == 2);
            realmrun_frontend_session_close(&fs);
        }

        /* Treasury clamp (> INT32_MAX) and razed city (defence=0, income=0) handling */
        put_u32(s0 + 0xe4u, 3000000000u);
        c2[0xa4u] = 0u; /* defence */
        c2[0xa7u] = 0u; /* income */
        CHECK(realmrun_sav_inspect_buf(buf, total, &info2) == REALMRUN_OK);
        fopts.load_path = NULL;
        CHECK(realmrun_frontend_session_open(&fs, &fopts) == REALMRUN_OK);
        if (fs.opened) {
            CHECK(realmrun_sav_import_to_session(&info2, &fs) == REALMRUN_OK);
            CHECK(fs.session.game.sides[1].treasury == INT32_MAX);
            CHECK(fs.session.game.cities.cities[2].razed == 1);
            CHECK(fs.session.game.cities.cities[2].side == REALMRUN_SIDE_NEUTRAL);
            realmrun_frontend_session_close(&fs);
        }
    }

    realmrun_editor_free(&ed);
    cleanup_dir(dir);
    free(buf);
    TEST_EXIT();
}
