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
 * Reads ONLY measured header, map geometry, 8-slot live side treasuries, and
 * fixed-stride 222-byte city records from uncompressed .SAV files and maps
 * them onto an opened realmrun_frontend_session (including slot-0 White
 * Empire scenarios and Neutral side 8). */

#define REALMRUN_SAV_MAX_SIDES   8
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
    uint8_t  owner;  /* 1..7 = scenario slots 0..6, 8 (or 0) = Neutrals */
    uint8_t  income;
    char     prod[4][10];
} realmrun_sav_city;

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

    realmrun_sav_side sides[REALMRUN_SAV_MAX_SIDES];
    realmrun_sav_city cities[REALMRUN_SAV_MAX_CITIES];
    uint16_t          city_count;
} realmrun_sav_info;

realmrun_err realmrun_sav_inspect_buf(const uint8_t *buf, size_t len,
                                      realmrun_sav_info *out);

realmrun_err realmrun_sav_inspect_file(const char *path,
                                       realmrun_sav_info *out);

realmrun_err realmrun_sav_import_to_session(const realmrun_sav_info *info,
                                            struct realmrun_frontend_session *fs);

#endif
