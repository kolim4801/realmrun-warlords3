/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_SAV_IMPORT_H
#define REALMRUN_SAV_IMPORT_H

#include <stddef.h>
#include <stdint.h>

#include "error.h"

struct realmrun_frontend_session;

/* Clean-room original Warlords III: Darklords Rising .SAV inspector &
 * importer (Phase 6, docs/FORMATS.md §"Original .SAV savegame container").
 *
 * Reads the header, map geometry, live side treasuries, and fixed-stride
 * 222-byte city records from uncompressed .SAV files and maps them onto an
 * opened realmrun_frontend_session. */

#define REALMRUN_SAV_MAX_SIDES   9
#define REALMRUN_SAV_MAX_CITIES  128
#define REALMRUN_SAV_MAX_BYTES   (16u * 1024u * 1024u)

typedef struct {
    uint8_t  active;
    char     name[33];
    char     shield[17];
    uint32_t treasury;
} realmrun_sav_side;

typedef struct {
    uint16_t x;
    uint16_t y;
    char     name[33];
    uint8_t  defence;
    uint8_t  owner;  /* 1..player_slot_count = empires, 0 or neutral_owner_id = Neutral */
    uint8_t  income;
    char     prod[4][10];
} realmrun_sav_city;

typedef enum realmrun_sav_parts {
    REALMRUN_SAV_PART_HEADER    = 1u << 0,
    REALMRUN_SAV_PART_SIDES     = 1u << 1,
    REALMRUN_SAV_PART_CITIES    = 1u << 2,
    REALMRUN_SAV_PART_TURN      = 1u << 3,
    REALMRUN_SAV_PART_STACKS    = 1u << 4,
    REALMRUN_SAV_PART_HEROES    = 1u << 5,
    REALMRUN_SAV_PART_INVENTORY = 1u << 6,
    REALMRUN_SAV_PART_ORDERS    = 1u << 7
} realmrun_sav_parts;

typedef struct {
    char     title[33];
    char     filename[33];
    uint32_t format_tag;
    char     campaign_tag[33];
    char     theme[16];
    char     scenario_tag[16];
    uint16_t map_w;
    uint16_t map_h;
    uint16_t map_stride;
    uint16_t cell_count;
    uint8_t  player_slot_count;
    uint8_t  layout_ambiguous;
    uint8_t  neutral_slot;
    uint8_t  neutral_owner_id;
    uint16_t turn;
    uint8_t  has_turn;
    uint32_t present_parts;
    uint32_t missing_parts;

    realmrun_sav_side ambiguous_slot0;
    uint8_t has_ambiguous_slot0;
    realmrun_sav_side sides[REALMRUN_SAV_MAX_SIDES];
    realmrun_sav_city cities[REALMRUN_SAV_MAX_CITIES];
    uint16_t          city_count;
} realmrun_sav_info;

typedef struct {
    uint32_t imported_parts;
    uint32_t missing_parts;
    int      partial;
    uint8_t  sides_mapped;
    uint8_t  sides_unmapped;
    uint16_t cities_matched;
    uint16_t cities_unmatched;
    uint16_t stacks_cleared;
} realmrun_sav_import_report;

realmrun_err realmrun_sav_inspect_buf(const uint8_t *buf, size_t len,
                                      realmrun_sav_info *out);

realmrun_err realmrun_sav_inspect_file(const char *path,
                                       realmrun_sav_info *out);

realmrun_err realmrun_sav_import_to_session(const realmrun_sav_info *info,
                                            struct realmrun_frontend_session *fs);

realmrun_err realmrun_sav_import_to_session_ex(const realmrun_sav_info *info,
                                               struct realmrun_frontend_session *fs,
                                               realmrun_sav_import_report *report);

void realmrun_sav_format_partial_warning(const realmrun_sav_import_report *rep,
                                        char *buf, size_t cap);

#endif
