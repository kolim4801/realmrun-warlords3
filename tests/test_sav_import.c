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

static const realmrun_city *find_city(const realmrun_city_table *cities, int x, int y)
{
    for (int i = 0; i < cities->count; i++)
        if (cities->cities[i].x == x && cities->cities[i].y == y)
            return &cities->cities[i];
    return NULL;
}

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
    CHECK(info.player_slot_count == 7u);
    CHECK(info.neutral_slot == 7u && info.neutral_owner_id == 8u);
    CHECK(info.has_turn == 0u);
    CHECK(info.present_parts == (REALMRUN_SAV_PART_HEADER | REALMRUN_SAV_PART_SIDES |
                                 REALMRUN_SAV_PART_CITIES));
    const uint32_t missing = REALMRUN_SAV_PART_TURN | REALMRUN_SAV_PART_STACKS |
                             REALMRUN_SAV_PART_HEROES | REALMRUN_SAV_PART_INVENTORY |
                             REALMRUN_SAV_PART_ORDERS;
    CHECK((info.missing_parts & missing) == missing);
    CHECK(info.sides[0].treasury == 777u && info.sides[1].treasury == 555u);
    CHECK(info.city_count == 3u && info.cities[2].owner == 2u);

    /* Reject truncated & bad-signature inputs */
    CHECK(realmrun_sav_inspect_buf(buf, 100u, &info) == REALMRUN_E_TRUNCATED);
    buf[sides_off + 7u * 504u + 4u] = 'X';
    CHECK(realmrun_sav_inspect_buf(buf, total, &info) == REALMRUN_E_INVALID);
    buf[sides_off + 7u * 504u + 4u] = 'N';

    /* Eight playable side records followed by the neutral record. */
    {
        const size_t hdr8 = sides_off + 9u * 504u + 0x0142u;
        const size_t total8 = hdr8 + 2u + 6u * 222u + 32u;
        uint8_t *buf8 = calloc(total8, 1);
        CHECK(buf8 != NULL);
        if (buf8) {
            static const struct {
                const char *name;
                uint16_t x, y;
                uint8_t owner, defence, income;
            } cities8[] = {
                {"Cap1", 2u, 2u, 1u, 1u, 20u},
                {"Cap8", 28u, 28u, 8u, 1u, 20u},
                {"CapturedBy8", 14u, 14u, 8u, 1u, 20u},
                {"StillNeutral", 16u, 16u, 9u, 1u, 20u},
                {"ZeroNeutral", 18u, 18u, 0u, 1u, 20u},
                {"RazedKeep", 20u, 20u, 2u, 0u, 0u}
            };
            memcpy(buf8, buf, sides_off);
            memcpy(buf8 + 0x0946u, "Syn8", 5u);
            for (unsigned i = 0; i < 9u; i++) {
                uint8_t *side = buf8 + sides_off + i * 504u;
                side[0] = 1u; side[1] = 1u; side[2] = 1u;
                if (i < 8u)
                    snprintf((char *)side + 4u, 33u, "Empire%u", i + 1u);
                else
                    memcpy(side + 4u, "Neutrals", 9u);
            }
            put_u32(buf8 + sides_off + 7u * 504u + 0xe4u, 8888u);
            put_u16(buf8 + hdr8, 6u);
            for (unsigned i = 0; i < 6u; i++) {
                uint8_t *city = buf8 + hdr8 + 2u + i * 222u;
                put_u16(city, cities8[i].x);
                put_u16(city + 2u, cities8[i].y);
                memcpy(city + 4u, cities8[i].name, strlen(cities8[i].name) + 1u);
                city[0xa4u] = cities8[i].defence;
                city[0xa5u] = cities8[i].owner;
                city[0xa7u] = cities8[i].income;
            }
            realmrun_sav_info info8;
            CHECK(realmrun_sav_inspect_buf(buf8, total8, &info8) == REALMRUN_OK);
            CHECK(info8.player_slot_count == 8u);
            CHECK(info8.neutral_slot == 8u && info8.neutral_owner_id == 9u);
            CHECK(info8.sides[7].treasury == 8888u);
            CHECK(info8.city_count == 6u);

            /* A player named Neutrals can resemble an earlier, larger city table. */
            const size_t shift = 6u * 504u;
            const size_t real_off = cities_hdr + shift;
            const size_t fake_total = real_off + (total8 - sides_off);
            uint8_t *fake = calloc(fake_total, 1);
            CHECK(fake != NULL);
            if (fake) {
                memcpy(fake, buf, cities_hdr);
                put_u16(fake + cities_hdr, 8u);
                for (unsigned i = 0; i < 8u; i++)
                    put_u16(fake + cities_hdr + 2u + i * 222u, (uint16_t)i);
                memcpy(fake + real_off, buf8 + sides_off, total8 - sides_off);
                realmrun_sav_info fake_info;
                CHECK(realmrun_sav_inspect_buf(fake, fake_total, &fake_info) == REALMRUN_OK);
                CHECK(fake_info.city_count == 6u);
                CHECK(fake_info.sides[7].treasury == 8888u);
                free(fake);
            }

            char tmpl8[512];
            const char *tmp8 = getenv("TMPDIR") ? getenv("TMPDIR") : "/srv/storage/tmp";
            snprintf(tmpl8, sizeof(tmpl8), "%s/realmrun-sav8-XXXXXX", tmp8);
            char *dir8 = mkdtemp(tmpl8);
            CHECK(dir8 != NULL);
            if (dir8) {
                realmrun_editor ed8;
                CHECK(realmrun_editor_new(&ed8, 32u, 32u, "Syn8") == REALMRUN_OK);
                ed8.city_count = 0;
                for (unsigned i = 0; i < 6u; i++)
                    CHECK(realmrun_editor_place_city(&ed8, cities8[i].x, cities8[i].y,
                                                     i < 2u ? (uint8_t)(i + 1u) : 0u, 1u, cities8[i].name) == REALMRUN_OK);
                CHECK(realmrun_editor_save(&ed8, dir8) == REALMRUN_OK);
                realmrun_editor_free(&ed8);

                uint8_t sides8[REALMRUN_SIDES_SIZE] = {0};
                for (unsigned i = 0; i < 9u; i++) {
                    uint8_t *side = sides8 + i * REALMRUN_SIDES_RECORD;
                    side[0] = 1u;
                    if (i < 8u) snprintf((char *)side + 1u, 33u, "Empire%u", i + 1u);
                    else memcpy(side + 1u, "Neutrals", 9u);
                }
                char path8[640];
                snprintf(path8, sizeof(path8), "%s/SIDES.DAT", dir8);
                FILE *sides_file = fopen(path8, "wb");
                CHECK(sides_file != NULL);
                if (sides_file) {
                    CHECK(fwrite(sides8, 1u, sizeof(sides8), sides_file) == sizeof(sides8));
                    CHECK(fclose(sides_file) == 0);
                }
                realmrun_scenario *probe = NULL;
                CHECK(realmrun_scenario_open(&probe, dir8) == REALMRUN_OK);
                if (probe) {
                    realmrun_newgame_setup setup8;
                    CHECK(realmrun_newgame_setup_init(&setup8, realmrun_scenario_sides(probe),
                                                      REALMRUN_SETUP_SRC_PROVISIONAL) == REALMRUN_OK);
                    realmrun_scenario_close(probe);
                    realmrun_seats seats8;
                    realmrun_seats_init(&seats8, REALMRUN_SIDES_COUNT);
                    realmrun_frontend_opts opts8 = {0};
                    opts8.scenario_dir = dir8;
                    opts8.seats = &seats8;
                    opts8.setup = &setup8;
                    realmrun_frontend_session fs8;
                    CHECK(realmrun_frontend_session_open(&fs8, &opts8) == REALMRUN_OK);
                    if (fs8.opened) {
                        CHECK(fs8.session.game.side_count == 9);
                        {
                            realmrun_sav_info wrong = info8;
                            realmrun_city_table cities_before = fs8.session.game.cities;
                            int32_t treasury_before[REALMRUN_GAME_MAX_SIDES];
                            for (int i = 0; i < fs8.session.game.side_count; i++)
                                treasury_before[i] = fs8.session.game.sides[i].treasury;
                            strcpy(wrong.scenario_tag, "wrongscn");
                            CHECK(realmrun_sav_import_to_session_ex(&wrong, &fs8, NULL) == REALMRUN_E_INVALID);
                            CHECK(memcmp(&cities_before, &fs8.session.game.cities, sizeof(cities_before)) == 0);
                            for (int i = 0; i < fs8.session.game.side_count; i++)
                                CHECK(treasury_before[i] == fs8.session.game.sides[i].treasury);
                        }
                        realmrun_sav_info swapped = info8;
                        strcpy(swapped.sides[0].name, "Empire8");
                        strcpy(swapped.sides[7].name, "Empire1");
                        swapped.sides[0].treasury = 1111u;
                        swapped.sides[7].treasury = 8888u;
                        realmrun_frontend_opts opts8_ns = opts8;
                        opts8_ns.seats = NULL;
                        realmrun_frontend_session fs8_ns;
                        CHECK(realmrun_frontend_session_open(&fs8_ns, &opts8_ns) == REALMRUN_OK);
                        if (fs8_ns.opened) {
                            CHECK(fs8_ns.session.seats == NULL);
                            CHECK(realmrun_sav_import_to_session_ex(&swapped, &fs8_ns, NULL) == REALMRUN_OK);
                            CHECK(fs8_ns.session.game.sides[1].treasury == 8888);
                            CHECK(fs8_ns.session.game.sides[8].treasury == 1111);
                            realmrun_frontend_session_close(&fs8_ns);
                        }

                        CHECK(realmrun_stack_spawn(&fs8.session.game.stacks, 1, 14, 14, REALMRUN_MOVE_LAND) >= 0);
                        CHECK(realmrun_stack_spawn(&fs8.session.game.stacks, 2, 20, 20, REALMRUN_MOVE_LAND) >= 0);
                        realmrun_sav_import_report rep;
                        CHECK(realmrun_sav_import_to_session_ex(&info8, &fs8, &rep) == REALMRUN_OK);
                        CHECK(fs8.session.game.sides[8].treasury == 8888);
                        const int expected_sides[] = {1, 8, 8, REALMRUN_SIDE_NEUTRAL,
                                                      REALMRUN_SIDE_NEUTRAL, REALMRUN_SIDE_NEUTRAL};
                        for (unsigned i = 0; i < 6u; i++) {
                            const realmrun_city *city = find_city(&fs8.session.game.cities,
                                                                  cities8[i].x, cities8[i].y);
                            CHECK(city != NULL && city->side == expected_sides[i]);
                            if (i == 5u) CHECK(city != NULL && city->razed == 1);
                        }
                        CHECK(rep.stacks_cleared >= 2);
                        for (unsigned i = 0; i < REALMRUN_STACK_POOL; i++) {
                            const realmrun_stack *s = &fs8.session.game.stacks.stacks[i];
                            CHECK(!s->used || !(s->x == 14 && s->y == 14) || s->side == 8);
                            CHECK(!s->used || !(s->x == 20 && s->y == 20));
                        }
                        CHECK(rep.partial == 1 && rep.sides_mapped == 8 && rep.sides_unmapped == 0);
                        CHECK(rep.cities_matched == 6 && rep.cities_unmatched == 0);
                        snprintf(path8, sizeof(path8), "%s/imported.rrsv", dir8);
                        CHECK(realmrun_frontend_session_save_file(&fs8, path8) == REALMRUN_OK);
                        CHECK((rep.missing_parts & missing) == missing);
                        char warn[512];
                        realmrun_sav_format_partial_warning(&rep, warn, sizeof(warn));
                        CHECK(strstr(warn, "turn") && strstr(warn, "army stacks") &&
                              strstr(warn, "hero state") && strstr(warn, "inventory") &&
                              strstr(warn, "active orders"));
                        CHECK(realmrun_sav_import_to_session_ex(&info8, &fs8, &rep) == REALMRUN_E_INVALID);
                        realmrun_frontend_session_close(&fs8);
                        opts8.load_path = NULL;
                        CHECK(realmrun_frontend_session_open(&fs8, &opts8) == REALMRUN_OK);
                        {
                            realmrun_sav_info mapping = info8;
                            memset(mapping.sides, 0, sizeof(mapping.sides));
                            for (unsigned i = 0; i < mapping.city_count; i++)
                                mapping.cities[i].owner = 2;
                            mapping.sides[0].active = 1;
                            strcpy(mapping.sides[0].name, "No matching side");
                            mapping.sides[0].treasury = 111;
                            mapping.sides[1].active = 1;
                            snprintf(mapping.sides[1].name, sizeof(mapping.sides[1].name),
                                     "%s", seats8.sides[1].name);
                            mapping.sides[1].treasury = 222;
                            CHECK(mapping.sides[1].name[0] != '\0');
                            CHECK(realmrun_sav_import_to_session_ex(&mapping, &fs8, &rep) == REALMRUN_OK);
                            CHECK(fs8.session.game.sides[1].treasury == 222);
                            CHECK(rep.sides_mapped == 1 && rep.sides_unmapped == 1);
                        }
                        realmrun_frontend_session_close(&fs8);
                        opts8.load_path = NULL;
                        CHECK(realmrun_frontend_session_open(&fs8, &opts8) == REALMRUN_OK);
                        /* No owner 9: use scenario names to recover active slot 0. */
                        buf8[hdr8 + 2u + 3u * 222u + 0xa5u] = 2u;
                        put_u32(buf8 + sides_off + 0xe4u, 1234u);
                        CHECK(realmrun_sav_inspect_buf(buf8, total8, &info8) == REALMRUN_OK);
                        CHECK(info8.player_slot_count == 8u && info8.layout_ambiguous &&
                              info8.sides[0].active && info8.sides[0].treasury == 1234u);
                        CHECK(realmrun_sav_import_to_session_ex(&info8, &fs8, &rep) == REALMRUN_OK);
                        CHECK(fs8.session.game.sides[1].treasury == 1234);
                        CHECK(find_city(&fs8.session.game.cities, 2, 2)->side == 1);

                        /* Inactive first empire retains its name; no city uses owner 9. */
                        realmrun_frontend_session_close(&fs8);
                        opts8.load_path = NULL;
                        CHECK(realmrun_frontend_session_open(&fs8, &opts8) == REALMRUN_OK);
                        buf8[sides_off] = 0u;
                        buf8[hdr8 + 2u + 3u * 222u + 0xa5u] = 2u;
                        buf8[hdr8 + 2u + 0xa5u] = 2u;
                        CHECK(realmrun_sav_inspect_buf(buf8, total8, &info8) == REALMRUN_OK);
                        CHECK(info8.player_slot_count == 7u && info8.layout_ambiguous == 1u);
                        CHECK(realmrun_sav_import_to_session_ex(&info8, &fs8, &rep) == REALMRUN_OK);
                        CHECK(find_city(&fs8.session.game.cities, 28, 28)->side == 8);
                        CHECK(find_city(&fs8.session.game.cities, 2, 2)->side == 2);
                        CHECK(!fs8.session.game.sides[1].active && fs8.session.game.sides[1].treasury == 0);

                        /* An all-zero first record requires scenario names to disambiguate. */
                        realmrun_frontend_session_close(&fs8);
                        opts8.load_path = NULL;
                        CHECK(realmrun_frontend_session_open(&fs8, &opts8) == REALMRUN_OK);
                        memset(buf8 + sides_off, 0, 504u);
                        CHECK(realmrun_sav_inspect_buf(buf8, total8, &info8) == REALMRUN_OK);
                        CHECK(info8.player_slot_count == 7u && info8.layout_ambiguous);
                        {
                            realmrun_sav_info ambiguous = info8;
                            for (int i = 0; i < ambiguous.player_slot_count; i++)
                                ambiguous.sides[i].name[0] = '\0';
                            CHECK(realmrun_sav_import_to_session_ex(&ambiguous, &fs8, &rep) == REALMRUN_E_INVALID);
                        }
                        CHECK(realmrun_stack_spawn(&fs8.session.game.stacks, 1, 14, 14, REALMRUN_MOVE_LAND) >= 0);
                        CHECK(realmrun_sav_import_to_session_ex(&info8, &fs8, &rep) == REALMRUN_OK);
                        CHECK(!fs8.session.game.sides[1].active && fs8.session.game.sides[1].treasury == 0);
                        for (unsigned i = 0; i < REALMRUN_STACK_POOL; i++)
                            CHECK(!fs8.session.game.stacks.stacks[i].used || fs8.session.game.stacks.stacks[i].side != 1);
                        CHECK(find_city(&fs8.session.game.cities, 28, 28)->side == 8);
                        CHECK(find_city(&fs8.session.game.cities, 2, 2)->side == 2);
                        CHECK(rep.cities_unmatched == 0);
                        realmrun_frontend_session_close(&fs8);
                        opts8.load_path = NULL;
                        CHECK(realmrun_frontend_session_open(&fs8, &opts8) == REALMRUN_OK);
                        for (int i = 0; i < 2; i++) {
                            realmrun_sav_info unmapped = info8;
                            unmapped.cities[i].owner = 10u;
                            if (i == 0) unmapped.cities[i].defence = unmapped.cities[i].income = 0u;
                            const realmrun_city *city = find_city(&fs8.session.game.cities,
                                                                  cities8[i].x, cities8[i].y);
                            CHECK(city != NULL);
                            if (city) {
                                realmrun_city before = *city;
                                int stack_id = realmrun_stack_spawn(&fs8.session.game.stacks, city->side,
                                                                   city->x, city->y, REALMRUN_MOVE_LAND);
                                CHECK(stack_id >= 0);
                                if (stack_id >= 0) {
                                    realmrun_stack stack_before = *realmrun_stack_at_const(&fs8.session.game.stacks, stack_id);
                                    realmrun_err err = realmrun_sav_import_to_session_ex(&unmapped, &fs8, &rep);
                                    if (i == 0) {
                                        CHECK(err == REALMRUN_E_INVALID);
                                        CHECK(fs8.session.game.sides[1].active);
                                    } else {
                                        CHECK(err == REALMRUN_OK && rep.cities_unmatched == 1);
                                    }
                                    CHECK(memcmp(city, &before, sizeof(before)) == 0);
                                    const realmrun_stack *stack = realmrun_stack_at_const(&fs8.session.game.stacks, stack_id);
                                    CHECK(stack && memcmp(stack, &stack_before, sizeof(stack_before)) == 0);
                                }
                            }
                        }
                        realmrun_frontend_session_close(&fs8);
                        opts8.load_path = path8;
                        CHECK(realmrun_frontend_session_open(&fs8, &opts8) == REALMRUN_OK);
                        if (fs8.opened) {
                            CHECK(fs8.session.game.sides[8].treasury == 8888);
                            const realmrun_city *city = find_city(&fs8.session.game.cities, 14, 14);
                            CHECK(city != NULL && city->side == 8);
                            int stack_idx = realmrun_stack_spawn(&fs8.session.game.stacks, 1, 14, 14, REALMRUN_MOVE_LAND);
                            CHECK(stack_idx >= 0);
                            if (city && stack_idx >= 0) {
                                realmrun_city city_before = *city;
                                realmrun_stack stack_before = fs8.session.game.stacks.stacks[stack_idx];
                                CHECK(realmrun_sav_import_to_session_ex(&info8, &fs8, &rep) == REALMRUN_E_INVALID);
                                CHECK(memcmp(city, &city_before, sizeof(city_before)) == 0);
                                CHECK(memcmp(&fs8.session.game.stacks.stacks[stack_idx], &stack_before, sizeof(stack_before)) == 0);
                            }
                            realmrun_frontend_session_close(&fs8);
                        }
                    }
                }
                cleanup_dir(dir8);
            }
            free(buf8);
        }
    }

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
        CHECK(fs.session.game.sides[REALMRUN_SIDE_NEUTRAL].treasury == 100);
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
