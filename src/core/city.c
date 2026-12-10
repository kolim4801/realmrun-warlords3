/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "city.h"

#include <string.h>

#include "codepatch_misc.h" /* F-20 min production time (realmrun_city_restart_timed) */
#include "movement.h"       /* REALMRUN_MOVE_LAND for the neutral spec */

void realmrun_unit_spec_neutral(const char *army_tag,
                                realmrun_unit_spec *out, void *user)
{
    (void)army_tag;
    (void)user;
    if (!out) return;
    out->gold_cost   = REALMRUN_PROD_GOLD;
    out->build_turns = REALMRUN_PROD_TURNS;
    out->move_max    = REALMRUN_PROD_MOVE;
    out->move_type   = REALMRUN_MOVE_LAND;
}

static int city_ci_eq_len(const uint8_t *raw, size_t max_len, const char *lit)
{
    size_t i = 0;
    for (; i < max_len && raw[i] && lit[i]; i++) {
        unsigned a = raw[i];
        unsigned b = (unsigned char)lit[i];
        if (a >= 'A' && a <= 'Z') a += 'a' - 'A';
        if (b >= 'A' && b <= 'Z') b += 'a' - 'A';
        if (a != b) return 0;
    }
    return !lit[i] && (i == max_len || !raw[i]);
}

void realmrun_unit_spec_from_arm(const realmrun_arm *arm,
                                 const realmrun_codepatch *cfg,
                                 realmrun_unit_spec *out)
{
    if (!out) return;
    realmrun_unit_spec_neutral(NULL, out, NULL);
    if (!arm) return;

    int has_raw = arm->raw_len >= REALMRUN_ARM_SIZE;
    if (has_raw) {
        uint16_t cost = (uint16_t)(arm->raw[REALMRUN_ARM_OFF_COST] |
                                   ((uint16_t)arm->raw[REALMRUN_ARM_OFF_COST + 1] << 8));
        if (cost > 0) out->gold_cost = cost;

        uint8_t mv = arm->stats[REALMRUN_ARM_STAT_MOVE];
        if (mv > 0) out->move_max = mv;

        int raw_bt = (int)arm->stats[REALMRUN_ARM_STAT_BUILD];
        if (raw_bt <= 0) raw_bt = (int)REALMRUN_PROD_TURNS;
        int bt = arm->f20_applied ? raw_bt
                                  : realmrun_codepatch_arm_build_turns(cfg, raw_bt);
        int min_bt = realmrun_codepatch_min_production_time(cfg);
        if (bt < min_bt) bt = min_bt;
        bt = realmrun_codepatch_clamp_production_time(cfg, bt);
        out->build_turns = (uint16_t)(bt > 0xffff ? 0xffff : bt);

        for (int k = 0; k < 4; k++) {
            const uint8_t *slot = arm->raw + 0xb2 + (size_t)k * 9u;
            if (city_ci_eq_len(slot, 9u, "fly") || city_ci_eq_len(slot, 9u, "wings") ||
                city_ci_eq_len(slot, 9u, "flying")) {
                out->move_type = REALMRUN_MOVE_FLYING;
                return;
            }
        }
    }

    const uint8_t *type = (const uint8_t *)arm->type_name;
    if ((has_raw && city_ci_eq_len(arm->raw + 0xa9, 9u, "flying")) ||
        city_ci_eq_len(type, sizeof(arm->type_name), "flying")) {
        out->move_type = REALMRUN_MOVE_FLYING;
        return;
    }

    if (has_raw) {
        /* The class sub-slot is followed by the four ability slots. */
        for (int k = 0; k < 5; k++) {
            const uint8_t *slot = arm->raw + 0xa9 + (size_t)k * 9u;
            if (city_ci_eq_len(slot, 9u, "swim") || city_ci_eq_len(slot, 9u, "naval") ||
                city_ci_eq_len(slot, 9u, "ship") || city_ci_eq_len(slot, 9u, "water")) {
                out->move_type = REALMRUN_MOVE_NAVAL;
                return;
            }
        }
    }

    if (city_ci_eq_len(type, sizeof(arm->type_name), "ship") ||
        city_ci_eq_len(type, sizeof(arm->type_name), "naval") ||
        city_ci_eq_len(type, sizeof(arm->type_name), "navy")) {
        out->move_type = REALMRUN_MOVE_NAVAL;
        return;
    }

    static const char *const naval_tags[] = {
        "ship", "barge", "navy", "boat", "galley", "greatshp", "warship",
        "boneship", "longship"
    };
    for (size_t i = 0; i < sizeof(naval_tags) / sizeof(naval_tags[0]); i++) {
        if (city_ci_eq_len((const uint8_t *)arm->id, sizeof(arm->id), naval_tags[i])) {
            out->move_type = REALMRUN_MOVE_NAVAL;
            return;
        }
    }
}

/* Resolve a lookup, defaulting to the neutral placeholder. */
static void resolve_spec(realmrun_unit_lookup lookup, void *user,
                         const char *tag, realmrun_unit_spec *out)
{
    if (lookup) lookup(tag, out, user);
    else        realmrun_unit_spec_neutral(tag, out, user);
    if (out->build_turns < 1) out->build_turns = 1; /* never a zero-turn build */
}

realmrun_err realmrun_city_from_record(const uint8_t *raw, const char *name,
                                       uint16_t x, uint16_t y,
                                       realmrun_city *out)
{
    if (!raw || !out) return REALMRUN_E_INVALID;
    memset(out, 0, sizeof(*out));

    uint8_t style = raw[REALMRUN_CITY_OFF_STYLE];
    if (style >= REALMRUN_CITY_STYLE_MAX) return REALMRUN_E_INVALID;

    /* Produced army-type tags in [170, 206) (36 bytes = 4 x 9-byte slots).
     * Synthetic fixtures pack NUL-terminated tags sequentially from 170 with
     * a zero-filled tail to 206; real CITY.DAT files store 4 fixed 9-byte slots
     * at 170, 179, 188, 197 (with uninitialised bytes after the first NUL in
     * each 9-byte slot, matching S-M1-02). Support both and reject any record
     * with no NUL in [170, 206) or >= 5 packed tags without fixed-slot evidence. */
    int n = 0;
    size_t off = REALMRUN_CITY_OFF_PROD;
    int packed_count = 0;
    int packed_trunc = 0;
    while (off < REALMRUN_CITY_PROD_END) {
        if (raw[off] == 0) break;
        size_t k = off;
        while (k < REALMRUN_CITY_PROD_END && raw[k] != 0) k++;
        if (k >= REALMRUN_CITY_PROD_END) { packed_trunc = 1; break; }
        if (packed_count < REALMRUN_CITY_PROD_SLOTS) {
            size_t len = k - off;
            if (len >= REALMRUN_CITY_TAG_MAX) len = REALMRUN_CITY_TAG_MAX - 1;
            memcpy(out->prod[packed_count], raw + off, len);
            out->prod[packed_count][len] = '\0';
        }
        packed_count++;
        off = k + 1;
    }
    int tail_all_zero = !packed_trunc && (off < REALMRUN_CITY_PROD_END);
    for (size_t z = off; tail_all_zero && z < REALMRUN_CITY_PROD_END; z++) {
        if (raw[z] != 0) { tail_all_zero = 0; break; }
    }
    if (tail_all_zero && packed_count <= REALMRUN_CITY_PROD_SLOTS) {
        n = packed_count;
    } else {
        if (tail_all_zero) {
            int fixed_ok = 1;
            int s_empty = REALMRUN_CITY_PROD_SLOTS;
            for (int s = 0; s < REALMRUN_CITY_PROD_SLOTS; s++) {
                size_t soff = REALMRUN_CITY_OFF_PROD + (size_t)s * 9u;
                if (raw[soff] == 0) { s_empty = s; break; }
                if (memchr(raw + soff, 0, 9u) == NULL) { fixed_ok = 0; break; }
                if (s > 0 && raw[soff - 1u] != 0) { fixed_ok = 0; break; }
            }
            if (fixed_ok && s_empty > 0 && s_empty < REALMRUN_CITY_PROD_SLOTS &&
                raw[REALMRUN_CITY_OFF_PROD + (size_t)s_empty * 9u - 1u] != 0) {
                int tail_stale = 0;
                for (size_t z = REALMRUN_CITY_OFF_PROD + (size_t)s_empty * 9u;
                     z < REALMRUN_CITY_PROD_END; z++) {
                    if (raw[z] != 0) { tail_stale = 1; break; }
                }
                if (!tail_stale) fixed_ok = 0;
            }
            if (!fixed_ok) {
                memset(out, 0, sizeof(*out));
                return REALMRUN_E_INVALID;
            }
        }
        /* 4 fixed 9-byte slots at 170, 179, 188, 197; cut each slot at first NUL. */
        if (memchr(raw + REALMRUN_CITY_OFF_PROD, 0,
                   REALMRUN_CITY_PROD_END - REALMRUN_CITY_OFF_PROD) == NULL) {
            memset(out, 0, sizeof(*out));
            return REALMRUN_E_INVALID;
        }
        memset(out->prod, 0, sizeof(out->prod));
        n = 0;
        for (int s = 0; s < REALMRUN_CITY_PROD_SLOTS; s++) {
            size_t soff = REALMRUN_CITY_OFF_PROD + (size_t)s * 9u;
            if (raw[soff] == 0) break;
            size_t k = soff;
            while (k < soff + 9u && raw[k] != 0) k++;
            if (k >= soff + 9u) break;
            size_t len = k - soff;
            if (len >= REALMRUN_CITY_TAG_MAX) len = REALMRUN_CITY_TAG_MAX - 1;
            memcpy(out->prod[n], raw + soff, len);
            out->prod[n][len] = '\0';
            n++;
        }
    }

    if (name) {
        size_t nlen = strlen(name);
        if (nlen > REALMRUN_SCN_NAME) nlen = REALMRUN_SCN_NAME;
        memcpy(out->name, name, nlen);
        out->name[nlen] = '\0';
    }
    out->x = x;
    out->y = y;
    out->defence = raw[REALMRUN_CITY_OFF_DEFENCE];
    out->level   = raw[REALMRUN_CITY_OFF_LEVEL];
    out->income  = raw[REALMRUN_CITY_OFF_INCOME];
    out->style   = style;
    out->side    = raw[REALMRUN_CITY_OFF_OWNER];
    out->prod_count = n;
    out->selected   = -1;
    out->turns_left = 0;
    out->vector_to  = -1;
    return REALMRUN_OK;
}

realmrun_err realmrun_city_table_build(realmrun_city_table *t,
                                       const realmrun_placement_table *cities)
{
    if (!t) return REALMRUN_E_INVALID;
    memset(t, 0, sizeof(*t));
    if (!cities) return REALMRUN_E_INVALID;
    if (cities->count > REALMRUN_CITY_POOL) return REALMRUN_E_OVERRUN;

    for (uint16_t i = 0; i < cities->count; i++) {
        realmrun_placement p;
        realmrun_err e = realmrun_placement_get(cities, i, &p);
        if (e != REALMRUN_OK) { t->count = 0; return e; }
        e = realmrun_city_from_record(p.raw, p.name, p.x, p.y, &t->cities[i]);
        if (e != REALMRUN_OK) { t->count = 0; return e; }
    }
    t->count = cities->count;
    return REALMRUN_OK;
}

realmrun_city *realmrun_city_at(realmrun_city_table *t, int i)
{
    if (!t || i < 0 || i >= t->count) return NULL;
    return &t->cities[i];
}

const realmrun_city *realmrun_city_at_const(const realmrun_city_table *t, int i)
{
    if (!t || i < 0 || i >= t->count) return NULL;
    return &t->cities[i];
}

void realmrun_city_capture(realmrun_city *c, int new_side)
{
    if (!c || c->razed) return;
    c->side = new_side;
    c->selected = -1;
    c->turns_left = 0;
    c->vector_to = -1; /* the new owner must re-route production (P1-CITY-OPS) */
}

void realmrun_city_raze(realmrun_city *c)
{
    if (!c) return;
    c->razed = 1u;
    c->side = REALMRUN_SIDE_NEUTRAL;
    c->level = 0u;
    c->income = 0u;
    c->defence = 0u;
    c->prod_count = 0;
    c->selected = -1;
    c->turns_left = 0;
    c->vector_to = -1;
}

realmrun_err realmrun_city_select(realmrun_city *c, int slot,
                                  realmrun_unit_lookup lookup, void *user)
{
    if (!c || c->razed) return REALMRUN_E_INVALID;
    if (slot < 0) { c->selected = -1; c->turns_left = 0; return REALMRUN_OK; }
    if (slot >= c->prod_count) return REALMRUN_E_INVALID;
    c->selected = slot;
    realmrun_unit_spec spec;
    resolve_spec(lookup, user, c->prod[slot], &spec);
    c->turns_left = (int)spec.build_turns;
    return REALMRUN_OK;
}

realmrun_err realmrun_city_select_cfg(realmrun_city *c, int slot,
                                      realmrun_unit_lookup lookup, void *user,
                                      const realmrun_codepatch *cfg)
{
    realmrun_err err = realmrun_city_select(c, slot, lookup, user);
    if (err != REALMRUN_OK) return err;
    if (c && c->selected >= 0) {
        int min_bt = realmrun_codepatch_min_production_time(cfg);
        if (c->turns_left < min_bt) c->turns_left = min_bt;
        c->turns_left = realmrun_codepatch_clamp_production_time(cfg, c->turns_left);
    }
    return REALMRUN_OK;
}

int realmrun_city_tick(realmrun_city *c)
{
    if (!c || c->razed || c->selected < 0 || c->selected >= c->prod_count) return 0;
    if (c->turns_left > 0) c->turns_left--;
    return c->turns_left == 0 ? 1 : 0;
}

void realmrun_city_restart(realmrun_city *c, realmrun_unit_lookup lookup, void *user)
{
    if (!c || c->selected < 0 || c->selected >= c->prod_count) return;
    realmrun_unit_spec spec;
    resolve_spec(lookup, user, c->prod[c->selected], &spec);
    c->turns_left = (int)spec.build_turns;
}

void realmrun_city_restart_timed(realmrun_city *c, realmrun_unit_lookup lookup,
                                 void *user, const realmrun_codepatch *cfg)
{
    realmrun_city_restart(c, lookup, user);
    /* Only floor an actual build (restart is a no-op without a selection, leaving
     * turns_left at 0 -- do not raise a non-producing city to the F-20 minimum). */
    if (c && c->selected >= 0) {
        int min_bt = realmrun_codepatch_min_production_time(cfg);
        if (c->turns_left < min_bt) c->turns_left = min_bt;
        c->turns_left = realmrun_codepatch_clamp_production_time(cfg, c->turns_left);
    }
}

/* Deliver the selected unit, adding `move_bonus` to its per-turn move
 * allowance and storing `hits_bonus` on the unit (F-13 produced-army bonuses;
 * 0/0 = the plain delivery), on tile (`dx`, `dy`) -- the producing city's own
 * tile, or the vectoring destination's tile (P1-CITY-OPS). Shared by
 * realmrun_city_spawn (no bonus), realmrun_city_spawn_boosted (F-13 level
 * bonuses) and realmrun_city_spawn_vectored. */
static int spawn_impl(const realmrun_city *c, realmrun_stack_pool *pool,
                      realmrun_unit_lookup lookup, void *user, uint16_t move_bonus,
                      uint8_t hits_bonus, uint16_t dx, uint16_t dy)
{
    if (!c || !pool || c->selected < 0 || c->selected >= c->prod_count) return -1;

    realmrun_unit_spec spec;
    resolve_spec(lookup, user, c->prod[c->selected], &spec);

    uint16_t mv = (uint16_t)(spec.move_max + move_bonus);
    realmrun_unit u;
    u.move_points = mv;
    u.move_max    = mv;
    u.kind        = (uint8_t)c->selected; /* opaque army-type tag */
    u.hits_bonus  = hits_bonus;    /* W3CP F-13: +1 hits from a level-3 city */
    u.blessed     = 0;    /* fresh production: never leaves the city blessed */
    u.medal_rank  = 0;    /* unranked; promotions only via battle */
    u.strength_delta = 0; /* no landed Poison/Disease drops yet (P3) */
    u.hits_delta     = 0;

    /* Merge into a friendly, same-move-type, non-full stack on the target tile. */
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        realmrun_stack *s = realmrun_stack_at(pool, i);
        if (!s) continue;
        if (s->side == c->side && s->x == dx && s->y == dy &&
            s->move_type == spec.move_type && s->count < REALMRUN_STACK_MAX_UNITS) {
            if (realmrun_stack_add_unit(s, u) == REALMRUN_OK) return i;
        }
    }

    /* Otherwise start a new stack on the target tile. */
    int idx = realmrun_stack_spawn(pool, c->side, dx, dy, spec.move_type);
    if (idx < 0) return -1;
    realmrun_stack *s = realmrun_stack_at(pool, idx);
    if (realmrun_stack_add_unit(s, u) != REALMRUN_OK) {
        realmrun_stack_free(pool, idx);
        return -1;
    }
    return idx;
}

int realmrun_city_spawn(const realmrun_city *c, realmrun_stack_pool *pool,
                        realmrun_unit_lookup lookup, void *user)
{
    uint16_t hx = c ? c->x : 0, hy = c ? c->y : 0;
    return spawn_impl(c, pool, lookup, user, 0, 0, hx, hy);
}

int realmrun_city_spawn_boosted(const realmrun_city *c, realmrun_stack_pool *pool,
                                realmrun_unit_lookup lookup, void *user,
                                const realmrun_codepatch *cfg)
{
    uint16_t move_bonus = 0, hits_bonus = 0;
    if (c) realmrun_city_prod_bonus(c->level, cfg, &move_bonus, &hits_bonus);
    uint16_t hx = c ? c->x : 0, hy = c ? c->y : 0;
    return spawn_impl(c, pool, lookup, user, move_bonus, (uint8_t)hits_bonus, hx, hy);
}

/* ------------------------------------------------------------------ */
/* W3CP F-13: level income scale + L2/L3 production bonus               */
/* ------------------------------------------------------------------ */

/* W3CP F-13 ("Warlords III Code Patch by trixy", FORMATS §S-M5-W3CP-b Q5):
 * exact unsigned integer right-shift `(base_income * city_level) >> 1`
 * (`floor((base_income * city_level) / 2)`). Ruins (`level == 0`) yield `0` in
 * turn income collection; levels 1..3 yield `income >> 1`, `income`, and
 * `(income * 3) >> 1`. Out-of-spec levels (> 3) keep raw `income`. */
int32_t realmrun_city_income_scaled(const realmrun_city *c,
                                    const realmrun_codepatch *cfg)
{
    if (!c || c->razed) return 0;
    int32_t income = (int32_t)c->income;
    if (!cfg || !realmrun_codepatch_enabled(cfg, REALMRUN_CODEPATCH_F13))
        return income; /* vanilla: income is level-independent */
    if (c->level <= 3)
        return (int32_t)(((uint32_t)c->income * (uint32_t)c->level) >> 1);
    return income;
}

void realmrun_city_prod_bonus(uint8_t level, const realmrun_codepatch *cfg,
                              uint16_t *move_bonus, uint16_t *hits_bonus)
{
    uint16_t mv = 0, hp = 0;
    if (cfg && realmrun_codepatch_enabled(cfg, REALMRUN_CODEPATCH_F13)) {
        if (level == 2) {
            mv = REALMRUN_CITY_L2_MOVE_BONUS;
        } else if (level == 3) {
            mv = REALMRUN_CITY_L3_MOVE_BONUS;
            hp = REALMRUN_CITY_L3_HITS_BONUS;
        }
    }
    if (move_bonus) *move_bonus = mv;
    if (hits_bonus) *hits_bonus = hp;
}

/* ------------------------------------------------------------------ */
/* City operations (P1-CITY-OPS): sack / pillage / upgrade / slots /     */
/* vectoring (FORMATS.md S-M4-02).                                      */
/* ------------------------------------------------------------------ */

void realmrun_city_pillage(realmrun_city *c)
{
    if (!c) return;
    /* (?) Documented engine choice: income penalty = halve, round down. */
    c->income = (uint8_t)(c->income >> 1);
}

void realmrun_city_sack(realmrun_city *c, int32_t *out_gold)
{
    if (out_gold) *out_gold = 0;
    if (!c) return;
    /* (?) Windfall = SACK_INCOME_MULT x income at capture time (invented
     * multiplier, NOT an original balance number -- the sacked-income penalty
     * itself is a code constant outside .rul per S-M4-02). */
    int32_t gold = (int32_t)c->income * REALMRUN_CITY_SACK_INCOME_MULT;
    realmrun_city_pillage(c);
    if (out_gold) *out_gold = gold;
}

void realmrun_city_upgrade(realmrun_city *c)
{
    if (!c) return;
    /* Tier ladder 1 -> 2 -> 3 only: level 0 ruin sites and the max tier 3
     * stay unchanged (the [BUILDING] BuildLevel2/3 gold cost is charged by
     * realmrun_game_upgrade_city). */
    if (c->level >= 1 && c->level < 3) c->level++;
}

realmrun_err realmrun_city_rebuild(realmrun_city *c, int side, const char *fallback_tag)
{
    if (!c || !c->razed || side < 1) return REALMRUN_E_INVALID;
    size_t len = 0;
    if (c->prod_count <= 0) {
        if (!fallback_tag || !fallback_tag[0]) return REALMRUN_E_INVALID;
        len = strlen(fallback_tag);
        if (len >= REALMRUN_CITY_TAG_MAX) return REALMRUN_E_INVALID;
    }

    c->razed = 0u;
    c->side = side;
    c->level = 1u;
    c->defence = 100u;
    c->income = 15u;
    c->selected = -1;
    c->turns_left = 0;
    c->vector_to = -1;
    if (c->prod_count <= 0) {
        memmove(c->prod[0], fallback_tag, len + 1);
        c->prod_count = 1;
    }
    return REALMRUN_OK;
}

void realmrun_city_upgrade_walls(realmrun_city *c)
{
    if (!c || c->razed) return;
    unsigned d = (unsigned)c->defence + 100u;
    c->defence = (uint8_t)(d > 255u ? 255u : d);
}

realmrun_err realmrun_city_buy_prod_slot(realmrun_city *c, const char *army_tag)
{
    if (!c || c->razed || !army_tag || !army_tag[0]) return REALMRUN_E_INVALID;
    if (c->prod_count >= REALMRUN_CITY_PROD_SLOTS) return REALMRUN_E_INVALID;
    size_t len = strlen(army_tag);
    if (len == 0 || len >= REALMRUN_CITY_TAG_MAX) return REALMRUN_E_INVALID;
    for (int i = 0; i < c->prod_count; i++) {
        if (strcmp(c->prod[i], army_tag) == 0) return REALMRUN_E_INVALID;
    }
    memcpy(c->prod[c->prod_count], army_tag, len + 1);
    c->prod_count++;
    return REALMRUN_OK;
}

realmrun_err realmrun_city_set_vector(realmrun_city_table *t, int from, int to)
{
    if (!t) return REALMRUN_E_INVALID;
    realmrun_city *src = realmrun_city_at(t, from);
    if (!src || src->razed) return REALMRUN_E_INVALID;
    if (to < 0) { src->vector_to = -1; return REALMRUN_OK; }
    if (to == from) return REALMRUN_E_INVALID; /* self-vectoring is a no-route */
    const realmrun_city *dst = realmrun_city_at_const(t, to);
    if (!dst || dst->razed) return REALMRUN_E_INVALID;
    if (dst->side == REALMRUN_SIDE_NEUTRAL || dst->side != src->side)
        return REALMRUN_E_INVALID;
    src->vector_to = to;
    return REALMRUN_OK;
}

int realmrun_city_spawn_vectored(const realmrun_city *c, const realmrun_city *dest,
                                 realmrun_stack_pool *pool,
                                 realmrun_unit_lookup lookup, void *user,
                                 const realmrun_codepatch *cfg)
{
    uint16_t move_bonus = 0, hits_bonus = 0;
    if (c) realmrun_city_prod_bonus(c->level, cfg, &move_bonus, &hits_bonus);
    uint16_t dx = c ? c->x : 0, dy = c ? c->y : 0;
    if (dest) { dx = dest->x; dy = dest->y; }
    return spawn_impl(c, pool, lookup, user, move_bonus, (uint8_t)hits_bonus, dx, dy);
}
