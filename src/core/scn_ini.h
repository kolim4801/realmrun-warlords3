/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_SCN_INI_H
#define REALMRUN_SCN_INI_H

#include <stddef.h>
#include <stdint.h>

#include "diplomacy.h"
#include "error.h"
#include "game.h"
#include "rng.h"
#include "scenario.h"

/* Clean-room parsers and initializers for scenario companion *.INI binary
 * placement files (CITY.INI, ARMY.INI, HERO.INI, ITEM.INI, DIPLOM.INI).
 *
 * Pure C11, zero heap allocation: parsers borrow the caller/scenario buffer
 * and strictly bounds-check exact sizes and record counts.
 *
 * When CITY.INI is absent (e.g. synthetic unit-test scenarios),
 * realmrun_scn_ini_apply_cities() leaves CITY.DAT@169 ownership intact.
 * When CITY.INI is present, it is authoritative for initial ownership,
 * capitals, and production rosters (overriding junk bytes in CITY.DAT@169). */

#define REALMRUN_INI_CITY_REC   72u
#define REALMRUN_INI_ARMY_REC   20u
#define REALMRUN_INI_HERO_REC   202u
#define REALMRUN_INI_ITEM_REC   34u
#define REALMRUN_INI_DIPLOM_REC 10u

#define REALMRUN_INI_HERO_NAME   20
#define REALMRUN_INI_HERO_SPELLS 10
#define REALMRUN_INI_HERO_SPELL_STRIDE 16
#define REALMRUN_INI_ARMY_TAG    10
#define REALMRUN_INI_ITEM_TAG    10
#define REALMRUN_INI_ITEM_HOLDER 16

typedef struct {
    uint16_t chance;
    uint16_t owner; /* raw side slot (0 or 8 -> neutral 0) */
    char     name[REALMRUN_SCN_NAME + 1];
    char     prod[REALMRUN_CITY_PROD_SLOTS][REALMRUN_CITY_TAG_MAX];
} realmrun_ini_city;

typedef struct {
    const uint8_t *raw;
    uint16_t       cap_count;
    const uint8_t *cap_recs;
    uint16_t       city_count;
    const uint8_t *city_recs;
} realmrun_ini_city_table;

typedef struct {
    uint16_t chance;
    uint16_t x, y;
    uint16_t count;
    uint16_t side; /* raw side slot (0 or 8 -> neutral 0) */
    char     tag[REALMRUN_INI_ARMY_TAG + 1];
} realmrun_ini_army;

typedef struct {
    const uint8_t *recs;
    uint16_t       count;
} realmrun_ini_army_table;

typedef struct {
    uint16_t chance;
    uint16_t x, y;
    uint16_t side; /* raw side slot (0 or 8 -> neutral 0) */
    char     name[REALMRUN_INI_HERO_NAME + 1];
    uint16_t level;
    uint16_t xp;
    uint16_t class_hint;
    char     spells[REALMRUN_INI_HERO_SPELLS][REALMRUN_INI_HERO_SPELL_STRIDE + 1];
} realmrun_ini_hero;

typedef struct {
    const uint8_t *recs;
    uint16_t       count;
} realmrun_ini_hero_table;

typedef struct {
    char     tag[REALMRUN_INI_ITEM_TAG + 1];
    uint16_t flag;   /* 0 = ground (x,y), 1 = hero holder, 256 = ruin/site holder */
    uint16_t chance;
    uint16_t x, y;
    char     holder[REALMRUN_INI_ITEM_HOLDER + 1];
} realmrun_ini_item;

typedef struct {
    const uint8_t *recs;
    uint16_t       count;
} realmrun_ini_item_table;

typedef struct {
    uint16_t chance;
    uint16_t side_a;
    uint16_t side_b;
    uint16_t kind; /* 0 = initial diplomatic relation */
    uint16_t val;  /* kind==0: 3=WAR, 0=ALLIED, 1|2=PEACE */
} realmrun_ini_diplom;

typedef struct {
    const uint8_t *recs;
    uint16_t       count;
} realmrun_ini_diplom_table;

realmrun_err realmrun_ini_cities_parse(const uint8_t *data, size_t len,
                                       realmrun_ini_city_table *out);
realmrun_err realmrun_ini_cities_get_capital(const realmrun_ini_city_table *t,
                                             uint16_t index,
                                             realmrun_ini_city *out);
realmrun_err realmrun_ini_cities_get_city(const realmrun_ini_city_table *t,
                                          uint16_t index,
                                          realmrun_ini_city *out);

realmrun_err realmrun_ini_armies_parse(const uint8_t *data, size_t len,
                                       realmrun_ini_army_table *out);
realmrun_err realmrun_ini_armies_get(const realmrun_ini_army_table *t,
                                     uint16_t index,
                                     realmrun_ini_army *out);

realmrun_err realmrun_ini_heroes_parse(const uint8_t *data, size_t len,
                                       realmrun_ini_hero_table *out);
realmrun_err realmrun_ini_heroes_get(const realmrun_ini_hero_table *t,
                                     uint16_t index,
                                     realmrun_ini_hero *out);

realmrun_err realmrun_ini_items_parse(const uint8_t *data, size_t len,
                                      realmrun_ini_item_table *out);
realmrun_err realmrun_ini_items_get(const realmrun_ini_item_table *t,
                                    uint16_t index,
                                    realmrun_ini_item *out);

realmrun_err realmrun_ini_diplom_parse(const uint8_t *data, size_t len,
                                       realmrun_ini_diplom_table *out);
realmrun_err realmrun_ini_diplom_get(const realmrun_ini_diplom_table *t,
                                     uint16_t index,
                                     realmrun_ini_diplom *out);

/* Maps raw INI owner/side (0 or 8 -> NEUTRAL 0, else passed through). */
int realmrun_ini_normalize_side(uint16_t raw_side);

/* Case-insensitive helper comparing scenario entity names cleanly. */
int realmrun_ini_str_ieq(const char *a, const char *b);

/* Applies CITY.INI (if present in `scn`) to `g` using a raw-slot -> game-side
 * mapping (`slot_to_gs[0..7]`, or identity 1..7 with 0->neutral if NULL).
 * Absent CITY.INI -> no-op returning REALMRUN_OK. */
realmrun_err realmrun_scn_ini_apply_cities_mapped(
    realmrun_game *g, const realmrun_scenario *scn, realmrun_rng *rng,
    const int slot_to_gs[REALMRUN_SIDES_COUNT],
    uint16_t out_cap_x[REALMRUN_GAME_MAX_SIDES],
    uint16_t out_cap_y[REALMRUN_GAME_MAX_SIDES],
    uint8_t out_has_cap[REALMRUN_GAME_MAX_SIDES]);

realmrun_err realmrun_scn_ini_apply_cities(
    realmrun_game *g, const realmrun_scenario *scn, realmrun_rng *rng,
    uint16_t out_cap_x[REALMRUN_GAME_MAX_SIDES],
    uint16_t out_cap_y[REALMRUN_GAME_MAX_SIDES],
    uint8_t out_has_cap[REALMRUN_GAME_MAX_SIDES]);

/* Finds each side's preferred c1 capital tile from CITY.INI without rolling
 * RNG or mutating city ownership. */
void realmrun_scn_ini_preferred_capitals(
    const realmrun_game *g, const realmrun_scenario *scn,
    uint16_t out_cap_x[REALMRUN_GAME_MAX_SIDES],
    uint16_t out_cap_y[REALMRUN_GAME_MAX_SIDES],
    uint8_t out_has_cap[REALMRUN_GAME_MAX_SIDES]);

/* Applies DIPLOM.INI (if present in `scn`) onto an already-initialized
 * diplomacy matrix `d`, mapping raw sides via `slot_to_gs` when non-NULL.
 * Absent DIPLOM.INI -> no-op returning REALMRUN_OK. */
realmrun_err realmrun_scn_ini_apply_diplomacy_mapped(
    realmrun_diplo_state *d, const realmrun_game *g,
    const realmrun_scenario *scn, realmrun_rng *rng,
    const int slot_to_gs[REALMRUN_SIDES_COUNT]);

realmrun_err realmrun_scn_ini_apply_diplomacy(realmrun_diplo_state *d,
                                              const realmrun_game *g,
                                              const realmrun_scenario *scn,
                                              realmrun_rng *rng);

#endif
