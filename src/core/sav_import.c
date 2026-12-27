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
#define SAV_CITY_OWNER_OFF 0xa5u

#define SAV_DECODED_PARTS (REALMRUN_SAV_PART_HEADER | REALMRUN_SAV_PART_SIDES | \
                           REALMRUN_SAV_PART_CITIES)
#define SAV_UNDECODED_PARTS (REALMRUN_SAV_PART_TURN | REALMRUN_SAV_PART_STACKS | \
                             REALMRUN_SAV_PART_HEROES | REALMRUN_SAV_PART_INVENTORY | \
                             REALMRUN_SAV_PART_ORDERS)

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

static void sav_read_side(realmrun_sav_side *dst, const uint8_t *sr)
{
    dst->active = sr[0];
    sav_copy_str(dst->name, sizeof(dst->name), sr + 4u, 32u);
    sav_copy_str(dst->shield, sizeof(dst->shield), sr + 0xa4u, 16u);
    dst->treasury = sav_u32(sr + 0xe4u);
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

static int sav_side_hdr_ok(const uint8_t *sr)
{
    return sr[0] <= 1u && sr[1] <= 1u && sr[2] <= 1u && sr[3] == 0u &&
           (sr[0] == 0u || sr[4] == 0u || (sr[4] >= 32u && sr[4] != 127u));
}

static int sav_active_players(const uint8_t *sr, unsigned slots)
{
    int active = 0;
    for (unsigned s = 0; s < slots; s++, sr += SAV_SIDE_STRIDE) {
        if (!sav_side_hdr_ok(sr)) return -1;
        active += sr[0];
    }
    return active;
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

    /* Neutral is the last side record in either layout. */
    static const uint8_t k_neut_sig[13] = {
        1u, 1u, 1u, 0u, 'N', 'e', 'u', 't', 'r', 'a', 'l', 's', '\0'
    };
    size_t min_marker = cells_end + 7u * SAV_SIDE_STRIDE;
    size_t min_tail = SAV_SIDE_STRIDE + SAV_CITY_TBL_DELTA + 2u;
    size_t sides_off = 0;
    const uint8_t *city_records = NULL;
    uint16_t ccount = 0;
    const uint8_t *best_records = NULL;
    uint16_t best_ccount = 0;
    uint16_t best_valid_cities = 0;
    int best_all_cities_valid = 0;
    size_t best_sides_off = 0, best_neut_pos = 0;
    uint8_t best_slots = 0, best_ambig = 0, best_has_ambig0 = 0;
    realmrun_sav_side best_ambig0 = {0};
    realmrun_err scan_error = REALMRUN_E_INVALID;
    if (min_marker + min_tail > len) return scan_error;
    for (size_t neut_pos = min_marker; neut_pos <= len - min_tail; neut_pos++) {
        if (memcmp(buf + neut_pos, k_neut_sig, sizeof(k_neut_sig)) != 0)
            continue;
        size_t cand8 = neut_pos - 7u * SAV_SIDE_STRIDE;
        int active8 = sav_active_players(buf + cand8, 7u);
        size_t cand9 = 0;
        int active9 = -1;
        if (neut_pos >= cells_end + 8u * SAV_SIDE_STRIDE) {
            cand9 = neut_pos - 8u * SAV_SIDE_STRIDE;
            active9 = sav_active_players(buf + cand9, 8u);
        }
        if (active8 <= 0 && active9 <= 0) continue;

        size_t cities_hdr = neut_pos + SAV_SIDE_STRIDE + SAV_CITY_TBL_DELTA;
        uint16_t candidate_ccount = sav_u16(buf + cities_hdr);
        if (candidate_ccount > REALMRUN_SAV_MAX_CITIES) {
            scan_error = REALMRUN_E_OVERRUN;
            continue;
        }
        if ((size_t)candidate_ccount * SAV_CITY_STRIDE > len - cities_hdr - 2u) {
            scan_error = REALMRUN_E_TRUNCATED;
            continue;
        }
        const uint8_t *records = buf + cities_hdr + 2u;
        int any_city_owner_9 = 0;
        int invalid_city = 0;
        for (uint16_t i = 0; i < candidate_ccount; i++) {
            const uint8_t *cr = records + (size_t)i * SAV_CITY_STRIDE;
            if (sav_u16(cr) >= map_w || sav_u16(cr + 2u) >= map_h) {
                invalid_city = 1;
                break;
            }
            for (uint16_t j = 0; j < i; j++) {
                const uint8_t *prev = records + (size_t)j * SAV_CITY_STRIDE;
                if (sav_u16(cr) == sav_u16(prev) && sav_u16(cr + 2u) == sav_u16(prev + 2u)) {
                    invalid_city = 1;
                    break;
                }
            }
            if (invalid_city) break;
            if (cr[SAV_CITY_OWNER_OFF] == 9u)
                any_city_owner_9 = 1;
        }
        if (invalid_city) {
            scan_error = REALMRUN_E_INVALID;
            continue;
        }
        int slot0_sig = (cand9 + SAV_SIDE_STRIDE <= len && buf[cand9] == 1u &&
                         buf[cand9 + 1u] == 1u && buf[cand9 + 2u] == 1u &&
                         buf[cand9 + 3u] == 0u);
        out->has_ambiguous_slot0 = 0u;
        memset(&out->ambiguous_slot0, 0, sizeof(out->ambiguous_slot0));
        if (active9 > 0 && slot0_sig) {
            out->player_slot_count = 8;
            out->layout_ambiguous = (active8 > 0 && !any_city_owner_9) ? 1u : 0u;
            sides_off = cand9;
        } else if (active9 > 0 && any_city_owner_9) {
            out->player_slot_count = 8;
            out->layout_ambiguous = (active8 > 0 && !slot0_sig) ? 1u : 0u;
            sides_off = cand9;
        } else if (active8 > 0) {
            out->player_slot_count = 7;
            out->layout_ambiguous = (active9 > 0) ? 1u : 0u;
            if (active9 > 0) {
                sav_read_side(&out->ambiguous_slot0, buf + cand9);
                out->has_ambiguous_slot0 = 1u;
            }
            sides_off = cand8;
        } else if (active9 > 0) {
            out->player_slot_count = 8;
            out->layout_ambiguous = 0u;
            sides_off = cand9;
        } else {
            continue;
        }
        uint16_t valid_cities = 0;
        for (uint16_t i = 0; i < candidate_ccount; i++) {
            const uint8_t *cr = records + (size_t)i * SAV_CITY_STRIDE;
            size_t n = 0;
            while (n < 32u && cr[4u + n] >= 32u && cr[4u + n] != 127u) n++;
            if (n > 0 && (n == 32u || cr[4u + n] == 0) &&
                cr[SAV_CITY_OWNER_OFF] <= out->player_slot_count + 1u)
                valid_cities++;
        }
        int all_cities_valid = candidate_ccount > 0 && valid_cities == candidate_ccount;
        int later_in_table = neut_pos > best_neut_pos && best_neut_pos >= sides_off &&
                             (neut_pos - best_neut_pos) % SAV_SIDE_STRIDE == 0;
        if (!best_records ||
            (all_cities_valid != best_all_cities_valid && all_cities_valid > best_all_cities_valid) ||
            (all_cities_valid && best_all_cities_valid &&
             (later_in_table || valid_cities > best_valid_cities)) ||
            (!all_cities_valid && !best_all_cities_valid &&
             (valid_cities > best_valid_cities ||
              (valid_cities == best_valid_cities && later_in_table &&
               (candidate_ccount > 0 || best_ccount == 0))))) {
            best_records = records;
            best_ccount = candidate_ccount;
            best_valid_cities = valid_cities;
            best_all_cities_valid = all_cities_valid;
            best_neut_pos = neut_pos;
            best_sides_off = sides_off;
            best_slots = out->player_slot_count;
            best_ambig = out->layout_ambiguous;
            best_has_ambig0 = out->has_ambiguous_slot0;
            best_ambig0 = out->ambiguous_slot0;
        }
    }
    if (!best_records) return scan_error;
    city_records = best_records;
    ccount = best_ccount;
    sides_off = best_sides_off;
    out->player_slot_count = best_slots;
    out->layout_ambiguous = best_ambig;
    out->has_ambiguous_slot0 = best_has_ambig0;
    out->ambiguous_slot0 = best_ambig0;
    out->neutral_slot = out->player_slot_count;
    out->neutral_owner_id = out->neutral_slot + 1u;

    for (int s = 0; s <= out->neutral_slot; s++) {
        const uint8_t *sr = buf + sides_off + (size_t)s * SAV_SIDE_STRIDE;
        sav_read_side(&out->sides[s], sr);
    }

    out->city_count = ccount;
    for (uint16_t i = 0; i < ccount; i++) {
        const uint8_t *cr = city_records + (size_t)i * SAV_CITY_STRIDE;
        realmrun_sav_city *dst = &out->cities[i];
        dst->x = sav_u16(cr + 0x00u);
        dst->y = sav_u16(cr + 0x02u);
        if (dst->x >= map_w || dst->y >= map_h)
            return REALMRUN_E_INVALID;
        sav_copy_str(dst->name, sizeof(dst->name), cr + 0x04u, 32u);
        dst->defence = cr[0xa4u];
        dst->owner   = cr[SAV_CITY_OWNER_OFF];
        dst->income  = cr[0xa7u];
        for (int p = 0; p < 4; p++)
            sav_copy_str(dst->prod[p], sizeof(dst->prod[p]), cr + 0xaau + (size_t)p * 9u, 9u);
    }
    /* The variable tail has no verified turn offset. */
    out->present_parts = SAV_DECODED_PARTS;
    out->missing_parts = SAV_UNDECODED_PARTS;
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
    return realmrun_sav_import_to_session_ex(info, fs, NULL);
}

realmrun_err realmrun_sav_import_to_session_ex(const realmrun_sav_info *info,
                                               struct realmrun_frontend_session *fs,
                                               realmrun_sav_import_report *report)
{
    realmrun_sav_import_report rep = {0};
    if (report) *report = rep;
    if (!info || !fs || !fs->opened) return REALMRUN_E_INVALID;
    if (fs->loaded_from_save || fs->sav_imported || fs->session.game.turn > 1 ||
        fs->session.game.conquest_seq > 0)
        return REALMRUN_E_INVALID;
    realmrun_game *g = &fs->session.game;
    if (!g->map || g->map->width != info->map_w || g->map->height != info->map_h ||
        (info->player_slot_count != 7u && info->player_slot_count != 8u) ||
        info->neutral_slot != info->player_slot_count ||
        info->neutral_owner_id != info->player_slot_count + 1u ||
        info->city_count > REALMRUN_SAV_MAX_CITIES ||
        g->side_count > REALMRUN_GAME_MAX_SIDES)
        return REALMRUN_E_INVALID;

    int first_active = 0;
    for (int s = 1; s < g->side_count; s++) {
        if (g->sides[s].active) { first_active = s; break; }
    }
    if (first_active > 0 && g->current > first_active) return REALMRUN_E_INVALID;
    for (int si = 0; si < REALMRUN_STACK_POOL; si++) {
        const realmrun_stack *st = realmrun_stack_at_const(&g->stacks, si);
        if (!st) continue;
        for (int u = 0; u < st->count; u++) {
            if (st->units[u].move_points < st->units[u].move_max)
                return REALMRUN_E_INVALID;
        }
    }

    if (info->scenario_tag[0]) {
        size_t slen = 0;
        const uint8_t *sblob = realmrun_scenario_blob(fs->scn, REALMRUN_SCN_SCENARIO, &slen);
        char scn_title[33] = {0};
        if (sblob && slen >= 0x58u) sav_copy_str(scn_title, sizeof(scn_title), sblob + 0x38u, 32u);
        if (!sav_ieq(info->scenario_tag, fs->scenario_name) && !sav_ieq(info->scenario_tag, scn_title))
            return REALMRUN_E_INVALID;
    }

    {
        if (g->cities.count != (int)info->city_count) return REALMRUN_E_INVALID;
        uint8_t city_seen[REALMRUN_SAV_MAX_CITIES] = {0};
        unsigned coord_matches = 0, both_named = 0, named_exact = 0;
        for (uint16_t i = 0; i < info->city_count; i++) {
            const realmrun_sav_city *sc = &info->cities[i];
            for (int ci = 0; ci < g->cities.count; ci++) {
                const realmrun_city *gc = &g->cities.cities[ci];
                if (sc->x != gc->x || sc->y != gc->y) continue;
                if (city_seen[ci]) return REALMRUN_E_INVALID; else city_seen[ci] = 1;
                coord_matches++;
                if (sc->name[0] && gc->name[0]) {
                    both_named++;
                    if (sav_ieq(sc->name, gc->name)) named_exact++;
                }
                break;
            }
        }
        if (coord_matches != info->city_count || (both_named > 0 && named_exact * 2u < both_named))
            return REALMRUN_E_INVALID;
    }

    rep.imported_parts = SAV_DECODED_PARTS;
    rep.missing_parts = info->missing_parts | SAV_UNDECODED_PARTS;
    uint8_t used_dst[REALMRUN_GAME_MAX_SIDES] = {0};
    int mapped_dst[REALMRUN_SAV_MAX_SIDES] = {0};

    const realmrun_sides *scn_sides = fs->scn ? realmrun_scenario_sides(fs->scn) : NULL;
    const realmrun_seats *seats = fs->session.seats;
    int shift_owner = 0;
    if (info->player_slot_count == 8u) {
        realmrun_side_record rec;
        int last_inactive = scn_sides && realmrun_sides_get(scn_sides, 7, &rec) == REALMRUN_OK &&
                            !rec.active;
        int score8 = 0, score7 = 0, has_owner_9 = 0;
        for (uint16_t i = 0; i < info->city_count; i++)
            if (info->cities[i].owner == 9u) has_owner_9 = 1;
        if (info->layout_ambiguous) {
            for (int s = 0; s < 8; s++) {
                if (!scn_sides || realmrun_sides_get(scn_sides, s, &rec) != REALMRUN_OK ||
                    !rec.active || !rec.name[0]) continue;
                if (info->sides[s].active && info->sides[s].name[0] &&
                    sav_ieq(rec.name, info->sides[s].name)) score8++;
                if (s < 7 && info->sides[s + 1].active && info->sides[s + 1].name[0] &&
                    sav_ieq(rec.name, info->sides[s + 1].name)) score7++;
            }
            if (has_owner_9 && last_inactive && (info->sides[7].active || score7 > score8))
                return REALMRUN_E_INVALID;
            if (!has_owner_9 && last_inactive && score7 > score8)
                shift_owner = -1;
            else if (!has_owner_9 && score7 >= score8 && !last_inactive)
                return REALMRUN_E_INVALID;
            else if (score7 == score8 && !has_owner_9)
                return REALMRUN_E_INVALID;
        }
        if (last_inactive && info->sides[7].active && shift_owner != -1)
            return REALMRUN_E_INVALID;
    }
    if (info->layout_ambiguous && info->player_slot_count == 7u &&
        info->has_ambiguous_slot0) {
        int score[2] = {0, 0};
        if (scn_sides) {
            realmrun_side_record rec;
            if (info->ambiguous_slot0.active && info->ambiguous_slot0.name[0] &&
                realmrun_sides_get(scn_sides, 0, &rec) == REALMRUN_OK &&
                rec.active && rec.name[0] && sav_ieq(rec.name, info->ambiguous_slot0.name))
                score[1]++;
            for (int s = 0; s < 7; s++) {
                if (!info->sides[s].active || !info->sides[s].name[0]) continue;
                for (int shift = 0; shift <= 1; shift++) {
                    if (realmrun_sides_get(scn_sides, s + shift, &rec) == REALMRUN_OK &&
                        rec.active && rec.name[0] && sav_ieq(rec.name, info->sides[s].name))
                        score[shift]++;
                }
            }
        }
        realmrun_side_record rec;
        int scn_slot7_active = scn_sides &&
            realmrun_sides_get(scn_sides, 7, &rec) == REALMRUN_OK && rec.active;
        int has_owner_9 = 0;
        for (uint16_t i = 0; i < info->city_count; i++)
            if (info->cities[i].owner == 9u) has_owner_9 = 1;
        if (scn_slot7_active && has_owner_9) shift_owner = 1;
        else if (score[0] == score[1]) {
            if (scn_slot7_active || info->ambiguous_slot0.active ||
                info->ambiguous_slot0.name[0] != '\0')
                return REALMRUN_E_INVALID;
            shift_owner = 0;
        } else shift_owner = score[1] > score[0];
    }
    int import_count = info->player_slot_count + shift_owner;
    unsigned eff_neutral_owner_id = (unsigned)((int)info->neutral_owner_id + shift_owner);
    int planned_active_mapped = 0;
    for (int pass = 0; pass < 6; pass++) {
        int want_active = pass < 3;
        int kind = pass % 3;
        for (int s = 0; s < import_count; s++) {
            const realmrun_sav_side *ss = shift_owner == 1 && s == 0 ?
                                          &info->ambiguous_slot0 : &info->sides[s - shift_owner];
            if (!!ss->active != want_active || mapped_dst[s]) continue;
            int dst = 0;

            if (kind == 2) {
                int owner = s + 1;
                if (seats) {
                    for (int gs = 1; gs < g->side_count && gs < seats->side_count; gs++)
                        if (!used_dst[gs] && seats->sides[gs].colour == s && g->sides[gs].active) { dst = gs; break; }
                }
                /* Positional fallback only when side `owner` lacks seat metadata;
                 * sides covered by `seats` are matched by colour above to protect reordered seats. */
                if (dst == 0 && (!seats || owner >= seats->side_count) && owner < g->side_count &&
                    !used_dst[owner] && g->sides[owner].active)
                    dst = owner;
            } else {
                /* 1. Exact seat name match */
                if (seats && ss->name[0]) {
                    for (int gs = 1; gs < g->side_count && gs < seats->side_count; gs++) {
                        if (!used_dst[gs] && seats->sides[gs].name[0] &&
                            (kind == 1 || seats->sides[gs].colour == s) &&
                            sav_ieq(seats->sides[gs].name, ss->name)) {
                            dst = gs;
                            break;
                        }
                    }
                }
                /* 2. Match scenario SIDES.DAT slot -> seat colour or runtime side */
                if (dst == 0 && scn_sides && ss->name[0]) {
                    for (int k = kind == 0 ? s : 0; k < REALMRUN_SIDES_COUNT; k++) {
                        if (kind == 0 && k != s) break;
                        realmrun_side_record rec;
                        if (realmrun_sides_get(scn_sides, k, &rec) == REALMRUN_OK &&
                            rec.active && rec.name[0] && sav_ieq(rec.name, ss->name)) {
                            if (seats) {
                                for (int gs = 1; gs < g->side_count && gs < seats->side_count; gs++) {
                                    if (!used_dst[gs] && seats->sides[gs].colour == k &&
                                        g->sides[gs].active) {
                                        dst = gs;
                                        break;
                                    }
                                }
                            }
                            if (dst == 0 && !seats && k + 1 < g->side_count && !used_dst[k + 1] &&
                                g->sides[k + 1].active)
                                dst = k + 1;
                            if (dst) break;
                        }
                    }
                }
            }
            if (dst) {
                mapped_dst[s] = dst;
                used_dst[dst] = 1;
            }
        }
    }
    for (int s = 0; s < import_count; s++) {
        const realmrun_sav_side *ss = shift_owner == 1 && s == 0 ?
                                      &info->ambiguous_slot0 : &info->sides[s - shift_owner];
        if (ss->active && mapped_dst[s]) planned_active_mapped++;
    }
    if (planned_active_mapped == 0) return REALMRUN_E_INVALID;

    uint8_t will_deactivate[REALMRUN_GAME_MAX_SIDES] = {0};
    int planned_owner_map[REALMRUN_SAV_MAX_SIDES + 1] = {0};
    for (int s = 0; s < import_count; s++) {
        int dst = mapped_dst[s];
        if (!dst) continue;
        const realmrun_sav_side *ss = shift_owner == 1 && s == 0 ?
                                      &info->ambiguous_slot0 : &info->sides[s - shift_owner];
        if (ss->active) planned_owner_map[s + 1] = dst;
        else if (ss->name[0] != '\0' || info->city_count > 0) will_deactivate[dst] = 1;
    }
    uint8_t city_updated[REALMRUN_SAV_MAX_CITIES] = {0};
    for (uint16_t i = 0; i < info->city_count; i++) {
        const realmrun_sav_city *sc = &info->cities[i];
        int razed = sc->defence == 0u && sc->income == 0u;
        int skipped = sc->owner > eff_neutral_owner_id ||
                      (!razed && sc->owner >= 1u && sc->owner != eff_neutral_owner_id &&
                       planned_owner_map[sc->owner] == 0);
        if (skipped) continue;
        for (int ci = 0; ci < g->cities.count && ci < REALMRUN_SAV_MAX_CITIES; ci++) {
            const realmrun_city *c = &g->cities.cities[ci];
            if (c->x != sc->x || c->y != sc->y) continue;
            city_updated[ci] = 1;
            break;
        }
    }
    for (int ci = 0; ci < g->cities.count; ci++) {
        const realmrun_city *c = &g->cities.cities[ci];
        if (ci < REALMRUN_SAV_MAX_CITIES && city_updated[ci]) continue;
        if (!c->razed && c->side >= 1 && c->side < g->side_count && will_deactivate[c->side])
            /* Fail closed before mutation: never revive an empire marked inactive in the
             * save and never leave a live city owned by a deactivated side. */
            return REALMRUN_E_INVALID;
    }

    for (int s = 0; s < import_count; s++) {
        const realmrun_sav_side *ss = shift_owner == 1 && s == 0 ?
                                      &info->ambiguous_slot0 : &info->sides[s - shift_owner];
        int dst = mapped_dst[s];
        if (dst == 0) {
            if (ss->active) rep.sides_unmapped++;
            continue;
        }
        if (!ss->active) {
            if (will_deactivate[dst]) {
                used_dst[dst] = 1;
                g->sides[dst].active = 0;
                g->sides[dst].treasury = 0;
            }
            continue;
        }
        used_dst[dst] = 1;
        g->sides[dst].active = 1;
        g->sides[dst].treasury = ss->treasury > (uint32_t)INT32_MAX ?
                                 INT32_MAX : (int32_t)ss->treasury;
        rep.sides_mapped++;
    }

    if (info->sides[info->neutral_slot].active) {
        uint32_t treasury = info->sides[info->neutral_slot].treasury;
        g->sides[REALMRUN_SIDE_NEUTRAL].treasury = treasury > (uint32_t)INT32_MAX ?
                                                   INT32_MAX : (int32_t)treasury;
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
        if (!c) {
            rep.cities_unmatched++;
            continue;
        }

        if (sc->owner > eff_neutral_owner_id) {
            rep.cities_unmatched++;
            continue;
        }
        int razed = sc->defence == 0u && sc->income == 0u;
        int new_owner = REALMRUN_SIDE_NEUTRAL;
        if (sc->owner >= 1u && sc->owner <= info->player_slot_count + shift_owner)
            new_owner = planned_owner_map[sc->owner];
        if (!razed && sc->owner >= 1u && sc->owner != eff_neutral_owner_id &&
            new_owner == REALMRUN_SIDE_NEUTRAL) {
            rep.cities_unmatched++;
            continue;
        }
        rep.cities_matched++;
        if (razed) new_owner = REALMRUN_SIDE_NEUTRAL;
        if (razed || new_owner != c->side) {
            for (int si = 0; si < REALMRUN_STACK_POOL; si++) {
                const realmrun_stack *st = realmrun_stack_at_const(&g->stacks, si);
                if (st && st->x == c->x && st->y == c->y &&
                    (razed || st->side != new_owner)) {
                    realmrun_stack_free(&g->stacks, si);
                    rep.stacks_cleared++;
                }
            }
        }
        c->side = new_owner;
        if (razed) {
            c->razed = 1;
            c->defence = 0u;
            c->income = 0u;
            c->selected = -1;
            c->turns_left = 0;
            c->vector_to = -1;
            continue;
        }

        c->razed = 0;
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

    if (info->has_turn && info->turn >= 1u) {
        g->turn = info->turn;
        rep.imported_parts |= REALMRUN_SAV_PART_TURN;
        rep.missing_parts &= ~(uint32_t)REALMRUN_SAV_PART_TURN;
    }
    rep.partial = rep.missing_parts != 0 || rep.cities_unmatched || rep.sides_unmapped;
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
    for (int si = 0; si < REALMRUN_STACK_POOL; si++) {
        const realmrun_stack *st = realmrun_stack_at_const(&g->stacks, si);
        if (st && st->side >= 1 && st->side < g->side_count && !g->sides[st->side].active) {
            realmrun_stack_free(&g->stacks, si); rep.stacks_cleared++;
        }
    }
    if (g->current >= 1 && g->current < g->side_count && !g->sides[g->current].active) {
        g->current = -1;
        for (int s = 1; s < g->side_count; s++) if (g->sides[s].active) { g->current = s; break; }
    }
    fs->sav_imported = 1;
    if (report) *report = rep;
    return REALMRUN_OK;
}

static void sav_format_parts(uint32_t parts, char *buf, size_t cap)
{
    static const char *const names[] = {
        "header", "sides/treasuries", "cities", "turn",
        "army stacks", "hero state", "inventory", "active orders"
    };
    size_t used = 0;
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (!(parts & (1u << i))) continue;
        int wrote = snprintf(buf + used, cap - used, "%s%s", used ? ", " : "", names[i]);
        if (wrote < 0 || (size_t)wrote >= cap - used) return;
        used += (size_t)wrote;
    }
    if (used == 0) snprintf(buf, cap, "none");
}

void realmrun_sav_format_partial_warning(const realmrun_sav_import_report *rep,
                                        char *buf, size_t cap)
{
    if (!buf || cap == 0) return;
    buf[0] = '\0';
    if (!rep || !rep->partial) return;
    char imported[96], missing[96];
    sav_format_parts(rep->imported_parts, imported, sizeof(imported));
    sav_format_parts(rep->missing_parts, missing, sizeof(missing));
    snprintf(buf, cap,
             "Partial .SAV import: imported %s. Missing from .SAV import: %s. "
             "%u unmapped active sides, %u unmatched cities, %u scenario stacks cleared.",
             imported, missing, (unsigned)rep->sides_unmapped,
             (unsigned)rep->cities_unmatched, (unsigned)rep->stacks_cleared);
}
