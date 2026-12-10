/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "sav_import.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "city.h"
#include "fog.h"
#include "frontend_session.h"
#include "game.h"
#include "scenario.h"

#define SAV_MAP_HDR_OFF    0x0952u
#define SAV_MAP_CELLS_OFF  0x0964u
#define SAV_CELL_STRIDE    10u
#define SAV_SIDE_STRIDE    504u
#define SAV_CITY_TBL_DELTA 0x0142u
#define SAV_CITY_STRIDE    222u

static uint16_t sav_u16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t sav_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void sav_copy_str(char *dst, size_t dst_cap, const uint8_t *src, size_t max_src)
{
    if (!dst || dst_cap == 0) return;
    size_t n = 0;
    while (n < max_src && n + 1 < dst_cap && src[n] != '\0') {
        uint8_t c = src[n];
        dst[n] = (c >= 32u && c < 127u) ? (char)c : ' ';
        n++;
    }
    dst[n] = '\0';
}

static int sav_ieq(const char *a, const char *b)
{
    if (!a || !b) return 0;
    while (*a && *b) {
        unsigned char ca = (unsigned char)*a++;
        unsigned char cb = (unsigned char)*b++;
        if (ca >= 'A' && ca <= 'Z') ca = (unsigned char)(ca + 32u);
        if (cb >= 'A' && cb <= 'Z') cb = (unsigned char)(cb + 32u);
        if (ca != cb) return 0;
    }
    return *a == '\0' && *b == '\0';
}

static int sav_is_pow2(uint16_t v)
{
    return v != 0 && (v & (uint16_t)(v - 1u)) == 0;
}

realmrun_err realmrun_sav_inspect_buf(const uint8_t *buf, size_t len,
                                      realmrun_sav_info *out)
{
    if (!buf || !out) return REALMRUN_E_INVALID;
    memset(out, 0, sizeof(*out));
    if (len < SAV_MAP_CELLS_OFF) return REALMRUN_E_TRUNCATED;

    uint16_t map_w = sav_u16(buf + SAV_MAP_HDR_OFF + 0u);
    uint16_t map_h = sav_u16(buf + SAV_MAP_HDR_OFF + 2u);
    uint16_t map_stride = sav_u16(buf + SAV_MAP_HDR_OFF + 4u);
    uint16_t cell_count = sav_u16(buf + SAV_MAP_HDR_OFF + 8u);
    if (map_w == 0 || map_h == 0 || map_w > 300 || map_h > 300)
        return REALMRUN_E_INVALID;
    if (!sav_is_pow2(map_stride) || map_stride < map_w)
        return REALMRUN_E_INVALID;
    if ((uint32_t)map_stride * (uint32_t)map_h != (uint32_t)cell_count)
        return REALMRUN_E_INVALID;

    size_t cells_end = (size_t)SAV_MAP_CELLS_OFF + (size_t)cell_count * SAV_CELL_STRIDE;
    if (cells_end > len) return REALMRUN_E_TRUNCATED;

    sav_copy_str(out->title, sizeof(out->title), buf + 0x0000u, 32u);
    sav_copy_str(out->filename, sizeof(out->filename), buf + 0x0020u, 32u);
    out->format_tag = sav_u32(buf + 0x0048u);
    sav_copy_str(out->campaign_tag, sizeof(out->campaign_tag), buf + 0x0058u, 32u);
    sav_copy_str(out->theme, sizeof(out->theme), buf + 0x093du, 9u);
    sav_copy_str(out->scenario_tag, sizeof(out->scenario_tag), buf + 0x0946u, 12u);
    out->map_w = map_w;
    out->map_h = map_h;
    out->map_stride = map_stride;
    out->cell_count = cell_count;

    /* Scan for slot-7 Neutrals marker: 01 01 01 00 "Neutrals\0" */
    static const uint8_t k_neut_sig[13] = {
        1u, 1u, 1u, 0u, 'N', 'e', 'u', 't', 'r', 'a', 'l', 's', '\0'
    };
    size_t min_marker = cells_end + 7u * SAV_SIDE_STRIDE;
    size_t max_tail = SAV_SIDE_STRIDE + SAV_CITY_TBL_DELTA + 2u;
    size_t sides_off = 0;
    int found_sides = 0;
    if (min_marker + max_tail <= len) {
        size_t scan_end = len - max_tail;
        for (size_t pos = min_marker; pos <= scan_end; pos++) {
            if (memcmp(buf + pos, k_neut_sig, sizeof(k_neut_sig)) != 0)
                continue;
            size_t cand = pos - 7u * SAV_SIDE_STRIDE;
            int any_player = 0;
            for (int s = 0; s < 7; s++) {
                const uint8_t *sr = buf + cand + (size_t)s * SAV_SIDE_STRIDE;
                if (sr[0] == 1u && sr[4] >= 32u && sr[4] < 127u) {
                    any_player = 1;
                    break;
                }
            }
            if (any_player) {
                sides_off = cand;
                found_sides = 1;
                break;
            }
        }
    }
    if (!found_sides) return REALMRUN_E_INVALID;

    for (int s = 0; s < REALMRUN_SAV_MAX_SIDES; s++) {
        const uint8_t *sr = buf + sides_off + (size_t)s * SAV_SIDE_STRIDE;
        out->sides[s].active = sr[0];
        sav_copy_str(out->sides[s].name, sizeof(out->sides[s].name), sr + 4u, 32u);
        sav_copy_str(out->sides[s].shield, sizeof(out->sides[s].shield), sr + 0xa4u, 16u);
        out->sides[s].treasury = sav_u32(sr + 0xe4u);
    }

    size_t cities_hdr = sides_off + (size_t)REALMRUN_SAV_MAX_SIDES * SAV_SIDE_STRIDE +
                        SAV_CITY_TBL_DELTA;
    if (cities_hdr + 2u > len) return REALMRUN_E_TRUNCATED;

    uint16_t ccount = sav_u16(buf + cities_hdr);
    if (ccount > REALMRUN_SAV_MAX_CITIES) return REALMRUN_E_OVERRUN;
    size_t cities_bytes = (size_t)ccount * SAV_CITY_STRIDE;
    if (cities_hdr + 2u + cities_bytes > len) return REALMRUN_E_TRUNCATED;

    out->city_count = ccount;
    for (uint16_t i = 0; i < ccount; i++) {
        const uint8_t *cr = buf + cities_hdr + 2u + (size_t)i * SAV_CITY_STRIDE;
        realmrun_sav_city *dst = &out->cities[i];
        dst->x = sav_u16(cr + 0x00u);
        dst->y = sav_u16(cr + 0x02u);
        if (dst->x >= map_w || dst->y >= map_h)
            return REALMRUN_E_INVALID;
        sav_copy_str(dst->name, sizeof(dst->name), cr + 0x04u, 32u);
        dst->defence = cr[0xa4u];
        dst->owner   = cr[0xa5u];
        dst->income  = cr[0xa7u];
        for (int p = 0; p < 4; p++)
            sav_copy_str(dst->prod[p], sizeof(dst->prod[p]), cr + 0xaau + (size_t)p * 9u, 9u);
    }
    return REALMRUN_OK;
}

realmrun_err realmrun_sav_inspect_file(const char *path,
                                       realmrun_sav_info *out)
{
    if (!path || !*path || !out) return REALMRUN_E_INVALID;
    FILE *fp = fopen(path, "rb");
    if (!fp) return REALMRUN_E_NOT_FOUND;
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return REALMRUN_E_IO; }
    long sz = ftell(fp);
    if (sz < 0 || (size_t)sz > REALMRUN_SAV_MAX_BYTES) {
        fclose(fp);
        return sz < 0 ? REALMRUN_E_IO : REALMRUN_E_OVERRUN;
    }
    if (fseek(fp, 0, SEEK_SET) != 0) { fclose(fp); return REALMRUN_E_IO; }
    uint8_t *buf = malloc((size_t)(sz ? sz : 1));
    if (!buf) { fclose(fp); return REALMRUN_E_NOMEM; }
    size_t got = sz ? fread(buf, 1, (size_t)sz, fp) : 0u;
    fclose(fp);
    if (got != (size_t)sz) { free(buf); return REALMRUN_E_IO; }
    realmrun_err e = realmrun_sav_inspect_buf(buf, got, out);
    free(buf);
    return e;
}

realmrun_err realmrun_sav_import_to_session(const realmrun_sav_info *info,
                                            struct realmrun_frontend_session *fs)
{
    if (!info || !fs || !fs->opened) return REALMRUN_E_INVALID;
    realmrun_game *g = &fs->session.game;
    if (!g->map || g->map->width != info->map_w || g->map->height != info->map_h)
        return REALMRUN_E_INVALID;

    /* Build .SAV owner (1..7 => sides[0..6]) -> runtime game side (1..7). */
    int owner_map[8];
    for (int i = 0; i < 8; i++) owner_map[i] = REALMRUN_SIDE_NEUTRAL;

    const realmrun_sides *scn_sides = fs->scn ? realmrun_scenario_sides(fs->scn) : NULL;
    const realmrun_seats *seats = fs->session.seats;
    for (int s = 0; s < 7; s++) {
        const realmrun_sav_side *ss = &info->sides[s];
        if (!ss->active) continue;
        int dst = 0;

        /* 1. Exact seat name match */
        if (seats && ss->name[0]) {
            for (int gs = 1; gs < REALMRUN_GAME_MAX_SIDES && gs < seats->side_count; gs++) {
                if (seats->sides[gs].name[0] && sav_ieq(seats->sides[gs].name, ss->name)) {
                    dst = gs;
                    break;
                }
            }
        }
        /* 2. Match scenario SIDES.DAT slot -> seat colour or runtime side */
        if (dst == 0 && scn_sides && ss->name[0]) {
            for (int k = 0; k < 8; k++) {
                realmrun_side_record rec;
                if (realmrun_sides_get(scn_sides, k, &rec) == REALMRUN_OK &&
                    rec.active && rec.name[0] && sav_ieq(rec.name, ss->name)) {
                    if (seats) {
                        for (int gs = 1; gs < REALMRUN_GAME_MAX_SIDES && gs < seats->side_count; gs++) {
                            if (seats->sides[gs].colour == k && g->sides[gs].active) {
                                dst = gs;
                                break;
                            }
                        }
                    }
                    if (dst == 0 && k >= 1 && k < g->side_count && g->sides[k].active)
                        dst = k;
                    break;
                }
            }
        }
        /* 3. Positional fallback s+1 */
        if (dst == 0 && s + 1 < g->side_count && g->sides[s + 1].active)
            dst = s + 1;
        if (dst >= 1 && dst < g->side_count)
            owner_map[s + 1] = dst;
    }

    for (int s = 0; s < 7; s++) {
        int dst = owner_map[s + 1];
        if (dst >= 1 && dst < g->side_count && info->sides[s].active) {
            g->sides[dst].active = 1;
            uint32_t tr = info->sides[s].treasury;
            g->sides[dst].treasury = (tr > (uint32_t)INT32_MAX) ? INT32_MAX : (int32_t)tr;
        }
    }

    for (uint16_t i = 0; i < info->city_count; i++) {
        const realmrun_sav_city *sc = &info->cities[i];
        realmrun_city *c = NULL;
        for (int ci = 0; ci < g->cities.count; ci++) {
            if (g->cities.cities[ci].x == sc->x && g->cities.cities[ci].y == sc->y) {
                c = &g->cities.cities[ci];
                break;
            }
        }
        if (!c && sc->name[0]) {
            for (int ci = 0; ci < g->cities.count; ci++) {
                if (sav_ieq(g->cities.cities[ci].name, sc->name)) {
                    c = &g->cities.cities[ci];
                    break;
                }
            }
        }
        if (!c) continue;

        if (sc->defence == 0u && sc->income == 0u) {
            c->razed = 1;
            c->side = REALMRUN_SIDE_NEUTRAL;
            c->defence = 0u;
            c->income = 0u;
            c->selected = -1;
            c->turns_left = 0;
            c->vector_to = -1;
            continue;
        }

        int new_owner = REALMRUN_SIDE_NEUTRAL;
        if (sc->owner >= 1u && sc->owner <= 7u)
            new_owner = owner_map[sc->owner];
        c->razed = 0;
        c->side = new_owner;
        if (sc->defence > 0u)
            c->defence = sc->defence >= 10u ? sc->defence :
                         (uint8_t)(sc->defence <= 2u ? sc->defence * 100u : 200u);
        if (sc->income > 0u)
            c->income = sc->income;
        if (new_owner != REALMRUN_SIDE_NEUTRAL && sc->prod[0][0]) {
            for (int ps = 0; ps < c->prod_count; ps++) {
                if (sav_ieq(c->prod[ps], sc->prod[0])) {
                    (void)realmrun_city_select_cfg(c, ps, g->lookup,
                                                   g->lookup_user, g->codepatch);
                    break;
                }
            }
        }
    }

    realmrun_game_refresh_side_derived(g);
    for (int s = 1; s < g->side_count; s++) {
        if (!g->sides[s].active) continue;
        realmrun_fog_begin_turn(&g->fog, s);
        for (int ci = 0; ci < g->cities.count; ci++) {
            const realmrun_city *c = &g->cities.cities[ci];
            if (c->side == s) {
                realmrun_fog_reveal(&g->fog, s, c->x, c->y,
                                    realmrun_game_city_sight(g));
            }
        }
    }
    return REALMRUN_OK;
}
