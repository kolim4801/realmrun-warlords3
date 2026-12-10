/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "scn_ini.h"

#include <stdio.h>
#include <string.h>

static uint16_t ini_u16le(const uint8_t *p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static void ini_copy_str(char *dst, size_t dst_cap, const uint8_t *src, size_t slot)
{
    if (!dst || dst_cap == 0) return;
    size_t n = 0;
    while (n < slot && src[n] != 0) n++;
    size_t copy = (n < dst_cap - 1) ? n : (dst_cap - 1);
    memcpy(dst, src, copy);
    dst[copy] = '\0';
}

int realmrun_ini_str_ieq(const char *a, const char *b)
{
    if (!a || !b) return 0;
    for (;; a++, b++) {
        unsigned char ca = (unsigned char)*a;
        unsigned char cb = (unsigned char)*b;
        if (ca >= 'A' && ca <= 'Z') ca = (unsigned char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (unsigned char)(cb - 'A' + 'a');
        if (ca != cb) return 0;
        if (ca == 0) return 1;
    }
}

int realmrun_ini_normalize_side(uint16_t raw_side)
{
    if (raw_side == 0u || raw_side == 8u)
        return REALMRUN_SIDE_NEUTRAL;
    return (int)raw_side;
}

static int ini_roll_chance(realmrun_rng *rng, uint16_t chance)
{
    if (chance == 0u) return 0;
    if (chance >= 100u) return 1;
    if (!rng) return 1;
    return realmrun_rng_uniform(rng, 1, 100) <= (long)chance;
}

realmrun_err realmrun_ini_cities_parse(const uint8_t *data, size_t len,
                                       realmrun_ini_city_table *out)
{
    if (!data || !out) return REALMRUN_E_INVALID;
    memset(out, 0, sizeof(*out));
    if (len < 2u) return REALMRUN_E_TRUNCATED;

    uint16_t c1 = ini_u16le(data);
    size_t off1 = 2u;
    size_t sz1 = (size_t)c1 * REALMRUN_INI_CITY_REC;
    if (len < off1 + sz1 + 2u) return REALMRUN_E_TRUNCATED;

    size_t off2 = off1 + sz1;
    uint16_t c2 = ini_u16le(data + off2);
    size_t expect = off2 + 2u + (size_t)c2 * REALMRUN_INI_CITY_REC;
    if (len < expect) return REALMRUN_E_TRUNCATED;
    if (len > expect) return REALMRUN_E_INVALID;

    out->raw = data;
    out->cap_count = c1;
    out->cap_recs = data + off1;
    out->city_count = c2;
    out->city_recs = data + off2 + 2u;
    return REALMRUN_OK;
}

static void decode_ini_city(const uint8_t *r, realmrun_ini_city *out)
{
    memset(out, 0, sizeof(*out));
    out->chance = ini_u16le(r + 0);
    out->owner = ini_u16le(r + 2);
    ini_copy_str(out->name, sizeof(out->name), r + 4, REALMRUN_SCN_NAME);
    for (int k = 0; k < REALMRUN_CITY_PROD_SLOTS; k++)
        ini_copy_str(out->prod[k], sizeof(out->prod[k]),
                     r + 36u + (size_t)k * 9u, 9u);
}

realmrun_err realmrun_ini_cities_get_capital(const realmrun_ini_city_table *t,
                                             uint16_t index,
                                             realmrun_ini_city *out)
{
    if (!t || !t->raw || !out) return REALMRUN_E_INVALID;
    if (index >= t->cap_count) return REALMRUN_E_OVERRUN;
    decode_ini_city(t->cap_recs + (size_t)index * REALMRUN_INI_CITY_REC, out);
    return REALMRUN_OK;
}

realmrun_err realmrun_ini_cities_get_city(const realmrun_ini_city_table *t,
                                          uint16_t index,
                                          realmrun_ini_city *out)
{
    if (!t || !t->raw || !out) return REALMRUN_E_INVALID;
    if (index >= t->city_count) return REALMRUN_E_OVERRUN;
    decode_ini_city(t->city_recs + (size_t)index * REALMRUN_INI_CITY_REC, out);
    return REALMRUN_OK;
}

static realmrun_err parse_flat_table(const uint8_t *data, size_t len,
                                     size_t rec_size, const uint8_t **out_recs,
                                     uint16_t *out_count)
{
    if (!data || !out_recs || !out_count) return REALMRUN_E_INVALID;
    *out_recs = NULL;
    *out_count = 0;
    if (len < 2u) return REALMRUN_E_TRUNCATED;
    uint16_t n = ini_u16le(data);
    size_t expect = 2u + (size_t)n * rec_size;
    if (len < expect) return REALMRUN_E_TRUNCATED;
    if (len > expect) return REALMRUN_E_INVALID;
    *out_recs = data + 2u;
    *out_count = n;
    return REALMRUN_OK;
}

realmrun_err realmrun_ini_armies_parse(const uint8_t *data, size_t len,
                                       realmrun_ini_army_table *out)
{
    if (!out) return REALMRUN_E_INVALID;
    memset(out, 0, sizeof(*out));
    return parse_flat_table(data, len, REALMRUN_INI_ARMY_REC,
                            &out->recs, &out->count);
}

realmrun_err realmrun_ini_armies_get(const realmrun_ini_army_table *t,
                                     uint16_t index,
                                     realmrun_ini_army *out)
{
    if (!t || !t->recs || !out) return REALMRUN_E_INVALID;
    if (index >= t->count) return REALMRUN_E_OVERRUN;
    const uint8_t *r = t->recs + (size_t)index * REALMRUN_INI_ARMY_REC;
    memset(out, 0, sizeof(*out));
    out->chance = ini_u16le(r + 0);
    out->x = ini_u16le(r + 2);
    out->y = ini_u16le(r + 4);
    out->count = ini_u16le(r + 6);
    out->side = ini_u16le(r + 8);
    ini_copy_str(out->tag, sizeof(out->tag), r + 10, REALMRUN_INI_ARMY_TAG);
    return REALMRUN_OK;
}

realmrun_err realmrun_ini_heroes_parse(const uint8_t *data, size_t len,
                                       realmrun_ini_hero_table *out)
{
    if (!out) return REALMRUN_E_INVALID;
    memset(out, 0, sizeof(*out));
    return parse_flat_table(data, len, REALMRUN_INI_HERO_REC,
                            &out->recs, &out->count);
}

realmrun_err realmrun_ini_heroes_get(const realmrun_ini_hero_table *t,
                                     uint16_t index,
                                     realmrun_ini_hero *out)
{
    if (!t || !t->recs || !out) return REALMRUN_E_INVALID;
    if (index >= t->count) return REALMRUN_E_OVERRUN;
    const uint8_t *r = t->recs + (size_t)index * REALMRUN_INI_HERO_REC;
    memset(out, 0, sizeof(*out));
    out->chance = ini_u16le(r + 0);
    out->x = ini_u16le(r + 2);
    out->y = ini_u16le(r + 4);
    out->side = ini_u16le(r + 6);
    ini_copy_str(out->name, sizeof(out->name), r + 8, REALMRUN_INI_HERO_NAME);
    out->level = ini_u16le(r + 28);
    out->xp = ini_u16le(r + 30);
    out->class_hint = ini_u16le(r + 34);
    for (int s = 0; s < REALMRUN_INI_HERO_SPELLS; s++) {
        const uint8_t *sp = r + 40u + (size_t)s * REALMRUN_INI_HERO_SPELL_STRIDE;
        if (sp[0] >= 33 && sp[0] <= 126) {
            ini_copy_str(out->spells[s], sizeof(out->spells[s]),
                         sp, REALMRUN_INI_HERO_SPELL_STRIDE);
            /* Reject non-printable junk trailing strings if writer omitted NUL */
            for (size_t k = 0; out->spells[s][k]; k++) {
                unsigned char ch = (unsigned char)out->spells[s][k];
                if (ch < 33 || ch > 126) {
                    out->spells[s][0] = '\0';
                    break;
                }
            }
        }
    }
    return REALMRUN_OK;
}

realmrun_err realmrun_ini_items_parse(const uint8_t *data, size_t len,
                                      realmrun_ini_item_table *out)
{
    if (!out) return REALMRUN_E_INVALID;
    memset(out, 0, sizeof(*out));
    return parse_flat_table(data, len, REALMRUN_INI_ITEM_REC,
                            &out->recs, &out->count);
}

realmrun_err realmrun_ini_items_get(const realmrun_ini_item_table *t,
                                    uint16_t index,
                                    realmrun_ini_item *out)
{
    if (!t || !t->recs || !out) return REALMRUN_E_INVALID;
    if (index >= t->count) return REALMRUN_E_OVERRUN;
    const uint8_t *r = t->recs + (size_t)index * REALMRUN_INI_ITEM_REC;
    memset(out, 0, sizeof(*out));
    ini_copy_str(out->tag, sizeof(out->tag), r + 0, REALMRUN_INI_ITEM_TAG);
    out->flag = ini_u16le(r + 10);
    out->chance = ini_u16le(r + 12);
    out->x = ini_u16le(r + 14);
    out->y = ini_u16le(r + 16);
    ini_copy_str(out->holder, sizeof(out->holder), r + 18, REALMRUN_INI_ITEM_HOLDER);
    return REALMRUN_OK;
}

realmrun_err realmrun_ini_diplom_parse(const uint8_t *data, size_t len,
                                       realmrun_ini_diplom_table *out)
{
    if (!out) return REALMRUN_E_INVALID;
    memset(out, 0, sizeof(*out));
    return parse_flat_table(data, len, REALMRUN_INI_DIPLOM_REC,
                            &out->recs, &out->count);
}

realmrun_err realmrun_ini_diplom_get(const realmrun_ini_diplom_table *t,
                                     uint16_t index,
                                     realmrun_ini_diplom *out)
{
    if (!t || !t->recs || !out) return REALMRUN_E_INVALID;
    if (index >= t->count) return REALMRUN_E_OVERRUN;
    const uint8_t *r = t->recs + (size_t)index * REALMRUN_INI_DIPLOM_REC;
    memset(out, 0, sizeof(*out));
    out->chance = ini_u16le(r + 0);
    out->side_a = ini_u16le(r + 2);
    out->side_b = ini_u16le(r + 4);
    out->kind = ini_u16le(r + 6);
    out->val = ini_u16le(r + 8);
    return REALMRUN_OK;
}

static int find_city_by_name(realmrun_game *g, const char *name)
{
    if (!g || !name || !name[0]) return -1;
    for (int i = 0; i < g->cities.count; i++) {
        if (realmrun_ini_str_ieq(g->cities.cities[i].name, name))
            return i;
    }
    return -1;
}

static void apply_ini_city_prod(realmrun_city *c, const realmrun_ini_city *e)
{
    int count = 0;
    for (int k = 0; k < REALMRUN_CITY_PROD_SLOTS; k++) {
        if (e->prod[k][0] != '\0') {
            memcpy(c->prod[count], e->prod[k], REALMRUN_CITY_TAG_MAX);
            c->prod[count][REALMRUN_CITY_TAG_MAX - 1] = '\0';
            count++;
        }
    }
    if (count > 0) {
        c->prod_count = count;
        for (int k = count; k < REALMRUN_CITY_PROD_SLOTS; k++)
            c->prod[k][0] = '\0';
        c->selected = -1;
        c->turns_left = 0;
    }
}

static int ini_map_side(uint16_t raw_side,
                        const int slot_to_gs[REALMRUN_SIDES_COUNT])
{
    if (raw_side == 8u)
        return REALMRUN_SIDE_NEUTRAL;
    if (slot_to_gs)
        return (raw_side < REALMRUN_SIDES_COUNT) ? slot_to_gs[raw_side] : -1;
    return realmrun_ini_normalize_side(raw_side);
}

static void strip_neutral_garrison_at(realmrun_game *g, uint16_t x, uint16_t y)
{
    for (int si = 0; si < REALMRUN_STACK_POOL; si++) {
        const realmrun_stack *st = realmrun_stack_at_const(&g->stacks, si);
        if (st && st->side == REALMRUN_SIDE_NEUTRAL && st->x == x && st->y == y)
            realmrun_stack_free(&g->stacks, si);
    }
}

realmrun_err realmrun_scn_ini_apply_cities_mapped(
    realmrun_game *g, const realmrun_scenario *scn, realmrun_rng *rng,
    const int slot_to_gs[REALMRUN_SIDES_COUNT],
    uint16_t out_cap_x[REALMRUN_GAME_MAX_SIDES],
    uint16_t out_cap_y[REALMRUN_GAME_MAX_SIDES],
    uint8_t out_has_cap[REALMRUN_GAME_MAX_SIDES])
{
    if (!g || !scn) return REALMRUN_E_INVALID;
    if (out_has_cap)
        memset(out_has_cap, 0, REALMRUN_GAME_MAX_SIDES * sizeof(out_has_cap[0]));

    size_t len = 0;
    const uint8_t *blob = realmrun_scenario_blob(scn, REALMRUN_SCN_CITY_INI, &len);
    if (!blob || len == 0)
        return REALMRUN_OK; /* absent CITY.INI keeps CITY.DAT@169 */

    realmrun_ini_city_table tbl;
    realmrun_err e = realmrun_ini_cities_parse(blob, len, &tbl);
    if (e != REALMRUN_OK) return e;

    uint8_t claimed[REALMRUN_CITY_POOL];
    memset(claimed, 0, sizeof(claimed));
    for (int ci = 0; ci < g->cities.count; ci++)
        g->cities.cities[ci].side = REALMRUN_SIDE_NEUTRAL;

    /* Pass 1: c1 capitals. */
    for (uint16_t i = 0; i < tbl.cap_count; i++) {
        realmrun_ini_city entry;
        if (realmrun_ini_cities_get_capital(&tbl, i, &entry) != REALMRUN_OK)
            continue;
        if (!ini_roll_chance(rng, entry.chance))
            continue;
        int ci = find_city_by_name(g, entry.name);
        if (ci < 0 || ci >= REALMRUN_CITY_POOL)
            continue;
        int ow = ini_map_side(entry.owner, slot_to_gs);
        if (ow >= 1 && ow < g->side_count && g->sides[ow].active) {
            g->cities.cities[ci].side = ow;
            claimed[ci] = 1;
            if (slot_to_gs)
                strip_neutral_garrison_at(g, g->cities.cities[ci].x,
                                          g->cities.cities[ci].y);
            if (out_has_cap && !out_has_cap[ow]) {
                out_cap_x[ow] = g->cities.cities[ci].x;
                out_cap_y[ow] = g->cities.cities[ci].y;
                out_has_cap[ow] = 1;
            }
        }
        apply_ini_city_prod(&g->cities.cities[ci], &entry);
    }

    /* Pass 2: c2 initial cities (some carry <100 chance). */
    for (uint16_t i = 0; i < tbl.city_count; i++) {
        realmrun_ini_city entry;
        if (realmrun_ini_cities_get_city(&tbl, i, &entry) != REALMRUN_OK)
            continue;
        int ci = find_city_by_name(g, entry.name);
        if (ci < 0 || ci >= REALMRUN_CITY_POOL)
            continue;
        if (claimed[ci]) {
            apply_ini_city_prod(&g->cities.cities[ci], &entry);
            continue;
        }
        if (!ini_roll_chance(rng, entry.chance))
            continue;
        int ow = ini_map_side(entry.owner, slot_to_gs);
        if (ow >= 1 && ow < g->side_count && g->sides[ow].active) {
            g->cities.cities[ci].side = ow;
            claimed[ci] = 1;
            if (slot_to_gs)
                strip_neutral_garrison_at(g, g->cities.cities[ci].x,
                                          g->cities.cities[ci].y);
            if (out_has_cap && !out_has_cap[ow]) {
                out_cap_x[ow] = g->cities.cities[ci].x;
                out_cap_y[ow] = g->cities.cities[ci].y;
                out_has_cap[ow] = 1;
            }
        }
        apply_ini_city_prod(&g->cities.cities[ci], &entry);
    }

    return REALMRUN_OK;
}

realmrun_err realmrun_scn_ini_apply_cities(
    realmrun_game *g, const realmrun_scenario *scn, realmrun_rng *rng,
    uint16_t out_cap_x[REALMRUN_GAME_MAX_SIDES],
    uint16_t out_cap_y[REALMRUN_GAME_MAX_SIDES],
    uint8_t out_has_cap[REALMRUN_GAME_MAX_SIDES])
{
    return realmrun_scn_ini_apply_cities_mapped(
        g, scn, rng, NULL, out_cap_x, out_cap_y, out_has_cap);
}

void realmrun_scn_ini_preferred_capitals(
    const realmrun_game *g, const realmrun_scenario *scn,
    uint16_t out_cap_x[REALMRUN_GAME_MAX_SIDES],
    uint16_t out_cap_y[REALMRUN_GAME_MAX_SIDES],
    uint8_t out_has_cap[REALMRUN_GAME_MAX_SIDES])
{
    if (!g || !scn || !out_cap_x || !out_cap_y || !out_has_cap) return;
    memset(out_has_cap, 0, REALMRUN_GAME_MAX_SIDES * sizeof(out_has_cap[0]));
    size_t len = 0;
    const uint8_t *blob = realmrun_scenario_blob(scn, REALMRUN_SCN_CITY_INI, &len);
    if (!blob || len == 0) return;
    realmrun_ini_city_table tbl;
    if (realmrun_ini_cities_parse(blob, len, &tbl) != REALMRUN_OK) return;
    for (uint16_t i = 0; i < tbl.cap_count; i++) {
        realmrun_ini_city entry;
        if (realmrun_ini_cities_get_capital(&tbl, i, &entry) != REALMRUN_OK)
            continue;
        int ow = realmrun_ini_normalize_side(entry.owner);
        if (ow < 1 || ow >= g->side_count || !g->sides[ow].active || out_has_cap[ow])
            continue;
        for (int ci = 0; ci < g->cities.count; ci++) {
            const realmrun_city *c = &g->cities.cities[ci];
            if (c->side == ow && realmrun_ini_str_ieq(c->name, entry.name)) {
                out_cap_x[ow] = c->x;
                out_cap_y[ow] = c->y;
                out_has_cap[ow] = 1;
                break;
            }
        }
    }
}

realmrun_err realmrun_scn_ini_apply_diplomacy_mapped(
    realmrun_diplo_state *d, const realmrun_game *g,
    const realmrun_scenario *scn, realmrun_rng *rng,
    const int slot_to_gs[REALMRUN_SIDES_COUNT])
{
    if (!d || !g || !scn) return REALMRUN_E_INVALID;
    size_t len = 0;
    const uint8_t *blob = realmrun_scenario_blob(scn, REALMRUN_SCN_DIPLOM_INI, &len);
    if (!blob || len == 0)
        return REALMRUN_OK;

    realmrun_ini_diplom_table tbl;
    realmrun_err e = realmrun_ini_diplom_parse(blob, len, &tbl);
    if (e != REALMRUN_OK) return e;

    for (uint16_t i = 0; i < tbl.count; i++) {
        realmrun_ini_diplom entry;
        if (realmrun_ini_diplom_get(&tbl, i, &entry) != REALMRUN_OK)
            continue;
        if (!ini_roll_chance(rng, entry.chance))
            continue;
        int a = ini_map_side(entry.side_a, slot_to_gs);
        int b = ini_map_side(entry.side_b, slot_to_gs);
        if (a < 1 || a >= g->side_count || b < 1 || b >= g->side_count || a == b)
            continue;
        if (!g->sides[a].active || !g->sides[b].active)
            continue;
        if (entry.kind == 0u) {
            if (entry.val == 3u) {
                realmrun_diplo_declare_war(d, a, b);
                realmrun_diplo_set_bias(d, a, b, 65);
                realmrun_diplo_set_bias(d, b, a, 65);
                d->disp[a][b] = 75;
                d->disp[b][a] = 75;
            } else if (entry.val == 0u)
                realmrun_diplo_ally(d, a, b);
            else
                realmrun_diplo_make_peace(d, a, b);
        }
    }
    return REALMRUN_OK;
}

realmrun_err realmrun_scn_ini_apply_diplomacy(realmrun_diplo_state *d,
                                              const realmrun_game *g,
                                              const realmrun_scenario *scn,
                                              realmrun_rng *rng)
{
    return realmrun_scn_ini_apply_diplomacy_mapped(d, g, scn, rng, NULL);
}
