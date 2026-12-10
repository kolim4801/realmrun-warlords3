/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "session.h"
#include "diplo_game.h"
#include "savegame.h"
#include "scn_ini.h"
#include <stdlib.h>
#include <string.h>

static int valid(const realmrun_session *s)
{
    return s && s->game.map && s->game.side_count > 0 &&
        s->game.side_count <= REALMRUN_DIPLO_MAX_SIDES &&
        s->diplomacy.side_count == s->game.side_count;
}

void realmrun_session_sync_allied_fog(realmrun_session *s)
{
    if (!valid(s)) return;
    int sc = s->game.side_count;
    uint8_t allied[REALMRUN_GAME_MAX_SIDES * REALMRUN_GAME_MAX_SIDES] = {0};
    for (int a = 1; a < sc; a++) {
        if (!s->game.sides[a].active) continue;
        for (int b = a + 1; b < sc; b++) {
            if (!s->game.sides[b].active ||
                realmrun_diplo_relation_of(&s->diplomacy, a, b) !=
                    REALMRUN_DIPLO_ALLIED)
                continue;
            allied[a * sc + b] = allied[b * sc + a] = 1;
        }
    }
    uint8_t has_vis[REALMRUN_GAME_MAX_SIDES] = {0};
    for (int side = 1; side < sc; side++) {
        if (s->game.sides[side].active)
            has_vis[side] = realmrun_fog_has_visible(&s->game.fog, side) ? 1u : 0u;
    }
    for (int side = 1; side < sc; side++) {
        if (!s->game.sides[side].active || has_vis[side]) continue;
        int refresh = 0;
        for (int other = 1; other < sc && !refresh; other++)
            refresh = allied[side * sc + other] && has_vis[other];
        if (refresh)
            realmrun_game_refresh_side_fog(&s->game, side);
    }
    realmrun_fog_sync_allies(&s->game.fog, allied, sc);
}

realmrun_err realmrun_session_init(realmrun_session *s,
    const realmrun_scenario *scenario, const realmrun_game_config *cfg)
{
    if (!s || !cfg) return REALMRUN_E_INVALID;
    realmrun_session tmp = {0};
    realmrun_err e = realmrun_game_init(&tmp.game, scenario, cfg);
    if (e != REALMRUN_OK) return e;
    realmrun_diplo_init(&tmp.diplomacy, tmp.game.side_count);
    (void)realmrun_scn_ini_apply_diplomacy(&tmp.diplomacy, &tmp.game,
                                           scenario, &tmp.game.rng);
    realmrun_history_init(&tmp.history, tmp.game.side_count);
    realmrun_history_record(&tmp.history, &tmp.game);
    tmp.codepatch = cfg->codepatch;
    realmrun_session_sync_allied_fog(&tmp);
    *s = tmp;
    return REALMRUN_OK;
}

static realmrun_err session_validate_attack(const realmrun_session *s,
                                            int attacker,
                                            unsigned x, unsigned y,
                                            int *out_defender)
{
    if (!valid(s) || s->game.current < 1 || s->game.current >= s->game.side_count)
        return REALMRUN_E_INVALID;
    int side = s->game.current;
    const realmrun_stack *a = realmrun_stack_at_const(&s->game.stacks, attacker);
    if (!a || !a->used || a->side != side || a->count <= 0 ||
        realmrun_stack_move_points(a) == 0u)
        return REALMRUN_E_INVALID;
    if (x >= s->game.map->width || y >= s->game.map->height)
        return REALMRUN_E_INVALID;
    int dx = (int)x - (int)a->x;
    int dy = (int)y - (int)a->y;
    if (dx < -1 || dx > 1 || dy < -1 || dy > 1 || (dx == 0 && dy == 0))
        return REALMRUN_E_INVALID;
    /* Matches visible_foreign_stack_at() in realmrun_game_attack() (src/core/game.c),
     * so combat and diplomacy/fog updates always target the same first visible stack. */
    int defender = -1;
    for (int i = 0; i < REALMRUN_STACK_POOL; ++i) {
        const realmrun_stack *d = realmrun_stack_at_const(&s->game.stacks, i);
        if (d && d->count > 0 && d->side != side && d->x == x && d->y == y &&
            realmrun_game_stack_visible_to(&s->game, d, side, 0)) {
            defender = d->side;
            break;
        }
    }
    if (defender < 0 || defender >= s->game.side_count)
        return REALMRUN_E_INVALID;
    if (out_defender) *out_defender = defender;
    return REALMRUN_OK;
}

realmrun_err realmrun_session_can_attack(const realmrun_session *s, int attacker,
    unsigned x, unsigned y)
{
    return session_validate_attack(s, attacker, x, y, NULL);
}

realmrun_err realmrun_session_attack(realmrun_session *s, int attacker,
    unsigned x, unsigned y, realmrun_game_attack_result *result)
{
    if (result) memset(result, 0, sizeof(*result));
    int defender;
    realmrun_err validation = session_validate_attack(s, attacker, x, y, &defender);
    if (validation != REALMRUN_OK) return validation;
    int side = s->game.current;
    int pre_city_owner = -1;
    for (int i = 0; i < s->game.cities.count; ++i) {
        const realmrun_city *c = &s->game.cities.cities[i];
        if (!c->razed && x >= c->x && x <= c->x + 1u &&
            y >= c->y && y <= c->y + 1u) {
            pre_city_owner = c->side;
            break;
        }
    }
    s->game.codepatch = s->codepatch;
    realmrun_game_attack_result local_res;
    memset(&local_res, 0, sizeof(local_res));
    realmrun_game_attack_result *res = result ? result : &local_res;
    realmrun_err e = realmrun_game_attack(&s->game, attacker, x, y,
                                         &s->game.rng, res);
    if (e == REALMRUN_OK) {
        if (defender != 0)
            realmrun_diplo_game_on_attack(&s->diplomacy, side, defender);
        int captured_foreign_city = res->city_captured &&
            pre_city_owner > 0 && pre_city_owner != side && pre_city_owner != defender;
        if (captured_foreign_city)
            realmrun_diplo_game_on_attack(&s->diplomacy, side, pre_city_owner);
        if (defender > 0 && defender < s->game.side_count)
            realmrun_game_refresh_side_fog(&s->game, defender);
        if (captured_foreign_city && pre_city_owner < s->game.side_count)
            realmrun_game_refresh_side_fog(&s->game, pre_city_owner);
        if (res->attacker_survivors == 0)
            realmrun_game_refresh_side_fog(&s->game, side);
        realmrun_session_sync_allied_fog(s);
    }
    return e;
}

static void ai_on_attack(void *ctx, int attacker, int defender,
                         const realmrun_game_attack_result *result)
{
    realmrun_session *s = ctx;
    if (defender > 0 && defender < s->game.side_count) {
        realmrun_diplo_game_on_attack(&s->diplomacy, attacker, defender);
        realmrun_game_refresh_side_fog(&s->game, defender);
    }
    if (result && result->attacker_survivors == 0 &&
        attacker > 0 && attacker < s->game.side_count)
        realmrun_game_refresh_side_fog(&s->game, attacker);
    if (result && result->city_captured) {
        realmrun_conquest conq;
        if (realmrun_game_last_conquest(&s->game, &conq) &&
            conq.new_owner == attacker &&
            conq.prev_owner > 0 && conq.prev_owner < s->game.side_count &&
            conq.prev_owner != attacker && conq.prev_owner != defender) {
            realmrun_diplo_game_on_attack(&s->diplomacy, attacker, conq.prev_owner);
        }
        for (int i = 1; i < s->game.side_count; i++)
            if (s->game.sides[i].active)
                realmrun_game_refresh_side_fog(&s->game, i);
    }
    realmrun_session_sync_allied_fog(s);
}

realmrun_err realmrun_session_ai_turn(realmrun_session *s, int difficulty,
    const realmrun_move_cost_table *costs, realmrun_path_scratch *scratch,
    realmrun_ai_report *out)
{
    if (out) memset(out, 0, sizeof(*out));
    if (!valid(s)) return REALMRUN_E_INVALID;
    s->game.codepatch = s->codepatch;
    realmrun_ai_config cfg = {0};
    cfg.difficulty = difficulty;
    cfg.costs = costs;
    cfg.use_slot0 = (costs && costs->from_terrain) ? 1 : 0;
    cfg.path_scratch = scratch;
    cfg.diplo = &s->diplomacy;
    cfg.on_attack = ai_on_attack;
    cfg.on_attack_ctx = s;
    cfg.diplo_mut = &s->diplomacy;
    realmrun_err e = realmrun_ai_take_turn(&s->game, s->game.current, &cfg,
                                           &s->game.rng, out);
    /* T-M6-03e / T-M6-03f: only after a successful turn, so a rejected call
     * (E_INVALID / E_NOMEM) leaves diplomacy untouched, matching the existing
     * "state unchanged on rejection" contract. */
    if (e == REALMRUN_OK)
        realmrun_ai_diplo_policy(&s->game, s->game.current, difficulty,
                                 &s->diplomacy);
    return e;
}

static void session_populate_side_capital(realmrun_seats *m,
                                          const realmrun_game *g, int gs)
{
    if (!m || !g || gs < 1 || gs >= m->side_count || gs >= g->side_count)
        return;
    realmrun_side *sd = &m->sides[gs];
    if (sd->has_capital)
        return;
    for (int ci = 0; ci < g->cities.count; ci++) {
        const realmrun_city *c = &g->cities.cities[ci];
        if (c->side == gs) {
            (void)realmrun_seats_set_capital(m, gs, c->x, c->y);
            return;
        }
    }
    for (int si = 0; si < REALMRUN_STACK_POOL; si++) {
        const realmrun_stack *st = &g->stacks.stacks[si];
        if (st->used && st->count > 0 && st->side == gs) {
            (void)realmrun_seats_set_capital(m, gs, st->x, st->y);
            return;
        }
    }
}

static void session_normalize_human_device(realmrun_side *sd)
{
    if (sd->dev_kind == REALMRUN_DEV_CONTROLLER) {
        if (sd->instance < 0) {
            sd->instance = REALMRUN_INSTANCE_NONE;
            sd->state = REALMRUN_SEAT_FLAGGED;
        } else {
            sd->state = REALMRUN_SEAT_READY;
        }
    } else {
        sd->dev_kind = REALMRUN_DEV_KMT;
        sd->instance = REALMRUN_INSTANCE_KMT;
        sd->guid[0] = '\0';
        sd->serial[0] = '\0';
        sd->state = REALMRUN_SEAT_READY;
    }
}

static void session_copy_human_to_side(realmrun_side *dst,
                                       const realmrun_side *src)
{
    int allow_unused = dst->allow_unused;
    int has_cap = dst->has_capital;
    uint16_t cap_x = dst->capital_x;
    uint16_t cap_y = dst->capital_y;
    char old_name[REALMRUN_NAME_MAX];
    memcpy(old_name, dst->name, sizeof(old_name));

    *dst = *src;
    dst->type = REALMRUN_SIDE_HUMAN;
    dst->allow_unused = allow_unused;
    dst->eliminated = 0;
    if (src->has_capital) {
        dst->has_capital = 1;
        dst->capital_x = src->capital_x;
        dst->capital_y = src->capital_y;
    } else {
        dst->has_capital = has_cap;
        dst->capital_x = cap_x;
        dst->capital_y = cap_y;
    }
    if (dst->name[0] == '\0' && old_name[0] != '\0')
        memcpy(dst->name, old_name, sizeof(dst->name));
    session_normalize_human_device(dst);
}

static void session_map_zero_based_slots(realmrun_seats *m,
                                         const realmrun_side *old_sides,
                                         int old_side_count,
                                         const int *target_gs,
                                         int n_targets)
{
    int total_humans = 0;
    for (int k = 0; k < old_side_count; k++) {
        if (old_sides[k].type == REALMRUN_SIDE_HUMAN)
            total_humans++;
    }
    int ai_budget = (n_targets > total_humans) ? (n_targets - total_humans) : 0;
    int t_idx = 0;
    for (int k = 0; k < old_side_count && t_idx < n_targets; k++) {
        const realmrun_side *src = &old_sides[k];
        if (src->type == REALMRUN_SIDE_HUMAN) {
            int gs = target_gs[t_idx++];
            session_copy_human_to_side(&m->sides[gs], src);
        } else if (src->type == REALMRUN_SIDE_AI) {
            if (ai_budget <= 0)
                continue;
            ai_budget--;
            int gs = target_gs[t_idx++];
            m->sides[gs].eliminated = 0;
            (void)realmrun_seats_set_ai(m, gs, src->ai_level);
            if (src->name[0] != '\0')
                memcpy(m->sides[gs].name, src->name,
                       sizeof(m->sides[gs].name));
            m->sides[gs].colour = src->colour;
            if (src->has_capital) {
                m->sides[gs].has_capital = 1;
                m->sides[gs].capital_x = src->capital_x;
                m->sides[gs].capital_y = src->capital_y;
            }
        }
    }
}

static void session_attach_seats_ex(realmrun_session *s,
                                    int promote_if_no_human,
                                    int reset_capitals)
{
    if (!s || !s->seats) return;
    realmrun_seats *m = s->seats;
    const realmrun_game *g = &s->game;
    m->session_attached = 0;
    int was_slot_indexed = (m->slot_indexed != 0);
    int had_setup_ai_levels = (m->setup_ai_levels != 0);
    m->slot_indexed = 0;

    int old_side_count = m->side_count;
    if (old_side_count < 0) old_side_count = 0;
    if (old_side_count > REALMRUN_SIDES_MAX) old_side_count = REALMRUN_SIDES_MAX;
    realmrun_side old_sides[REALMRUN_SIDES_MAX];
    memset(old_sides, 0, sizeof(old_sides));
    for (int i = 0; i < old_side_count; i++) {
        old_sides[i] = m->sides[i];
        if (reset_capitals) {
            old_sides[i].has_capital = 0;
            old_sides[i].capital_x = 0;
            old_sides[i].capital_y = 0;
        }
    }

    int target_sides = g->side_count;
    if (target_sides > REALMRUN_SIDES_MAX)
        target_sides = REALMRUN_SIDES_MAX;
    if (m->side_count < target_sides) {
        for (int i = m->side_count; i < target_sides; i++) {
            realmrun_side *sd = &m->sides[i];
            memset(sd, 0, sizeof(*sd));
            sd->type = REALMRUN_SIDE_AI;
            sd->ai_level = REALMRUN_AI_KNIGHT;
            sd->colour = i;
            sd->dev_kind = REALMRUN_DEV_NONE;
            sd->instance = REALMRUN_INSTANCE_NONE;
            sd->state = REALMRUN_SEAT_READY;
        }
        m->side_count = target_sides;
    }

    int active_gs[REALMRUN_SIDES_MAX];
    int n_active = 0;
    for (int gs = 1; gs < m->side_count && gs < g->side_count; gs++) {
        if (g->sides[gs].active != 0)
            active_gs[n_active++] = gs;
    }

    m->defeat = 0;
    (void)realmrun_seats_activate(m, -1);
    m->phase = REALMRUN_HOTSEAT_PHASE_NONE;
    m->ai_side = -1;
    if (reset_capitals) {
        for (int i = 0; i < m->side_count; i++) {
            m->sides[i].has_capital = 0;
            m->sides[i].capital_x = 0;
            m->sides[i].capital_y = 0;
        }
    }

    int is_zero_based = (was_slot_indexed ||
                         (old_side_count >= 1 &&
                          old_sides[0].type == REALMRUN_SIDE_HUMAN));

    if (n_active == 0) {
        if (m->side_count >= 1) {
            m->sides[0].allow_unused = 1;
            (void)realmrun_seats_set_unused(m, 0);
            m->sides[0].has_capital = 0;
            m->sides[0].capital_x = 0;
            m->sides[0].capital_y = 0;
        }
        if (is_zero_based) {
            int free_gs[REALMRUN_SIDES_MAX];
            int n_free = 0;
            for (int gs = 1; gs < m->side_count; gs++) {
                m->sides[gs].allow_unused = 1;
                (void)realmrun_seats_set_unused(m, gs);
                m->sides[gs].has_capital = 0;
                m->sides[gs].capital_x = 0;
                m->sides[gs].capital_y = 0;
                free_gs[n_free++] = gs;
            }
            session_map_zero_based_slots(m, old_sides, old_side_count,
                                         free_gs, n_free);
        }
        if (promote_if_no_human && realmrun_seats_human_count(m) < 1 &&
            m->side_count >= 2) {
            realmrun_side *sd = &m->sides[1];
            sd->type = REALMRUN_SIDE_HUMAN;
            sd->eliminated = 0;
            sd->player = 1;
            sd->player_name[0] = '\0';
            sd->dev_kind = REALMRUN_DEV_KMT;
            sd->instance = REALMRUN_INSTANCE_KMT;
            sd->guid[0] = '\0';
            sd->serial[0] = '\0';
            sd->layout[0] = '\0';
            sd->state = REALMRUN_SEAT_READY;
        }
        for (int gs = 1; gs < m->side_count; gs++) {
            realmrun_side *sd = &m->sides[gs];
            if (sd->type == REALMRUN_SIDE_UNUSED) {
                sd->eliminated = 0;
            } else {
                if (sd->type == REALMRUN_SIDE_HUMAN &&
                    sd->dev_kind != REALMRUN_DEV_CONTROLLER)
                    sd->dev_kind = REALMRUN_DEV_KMT;
                sd->eliminated = 1;
                sd->instance = REALMRUN_INSTANCE_NONE;
                sd->state = REALMRUN_SEAT_READY;
            }
        }
    } else if (is_zero_based) {
        /* 0-based setup (e.g. realmrun_seats_prefill, assign_human(0, ...), or
         * realmrun_newgame_setup_apply_seats): map non-UNUSED 0-based slots
         * onto active empire sides 1..side_count-1 in order. */
        m->sides[0].allow_unused = 1;
        (void)realmrun_seats_set_unused(m, 0);
        m->sides[0].has_capital = 0;
        m->sides[0].capital_x = 0;
        m->sides[0].capital_y = 0;

        for (int gs = 1; gs < m->side_count; gs++) {
            int game_active = (gs < g->side_count && g->sides[gs].active != 0);
            m->sides[gs].has_capital = 0;
            m->sides[gs].capital_x = 0;
            m->sides[gs].capital_y = 0;
            if (!game_active) {
                m->sides[gs].allow_unused = 1;
                (void)realmrun_seats_set_unused(m, gs);
            } else {
                m->sides[gs].eliminated = 0;
                (void)realmrun_seats_set_ai(m, gs, REALMRUN_AI_KNIGHT);
            }
        }
        session_map_zero_based_slots(m, old_sides, old_side_count,
                                     active_gs, n_active);
    } else {
        /* 1-based setup: slot 0 is neutral (UNUSED); active empire sides clear
         * stale eliminated flags; any human configured on an inactive scenario
         * side is moved to the next free active empire side. */
        if (m->side_count >= 1) {
            m->sides[0].allow_unused = 1;
            (void)realmrun_seats_set_unused(m, 0);
            m->sides[0].has_capital = 0;
            m->sides[0].capital_x = 0;
            m->sides[0].capital_y = 0;
        }
        for (int gs = 1; gs < m->side_count; gs++) {
            realmrun_side *sd = &m->sides[gs];
            int game_active = (gs < g->side_count && g->sides[gs].active != 0);
            if (!game_active) continue;
            sd->eliminated = 0;
            if (sd->type == REALMRUN_SIDE_UNUSED) {
                sd->type = REALMRUN_SIDE_AI;
                sd->ai_level = REALMRUN_AI_KNIGHT;
            } else if (sd->type == REALMRUN_SIDE_HUMAN) {
                session_normalize_human_device(sd);
            }
        }
        for (int gs = 1; gs < m->side_count; gs++) {
            int game_active = (gs < g->side_count && g->sides[gs].active != 0);
            if (game_active) continue;
            if (m->sides[gs].type == REALMRUN_SIDE_HUMAN) {
                int cand = -1;
                for (int step = 1; step < m->side_count; step++) {
                    int idx = (gs + step) % m->side_count;
                    if (idx >= 1 && idx < g->side_count &&
                        g->sides[idx].active != 0 &&
                        m->sides[idx].type != REALMRUN_SIDE_HUMAN) {
                        cand = idx;
                        break;
                    }
                }
                if (cand >= 1)
                    session_copy_human_to_side(&m->sides[cand], &m->sides[gs]);
            }
            m->sides[gs].allow_unused = 1;
            (void)realmrun_seats_set_unused(m, gs);
            m->sides[gs].has_capital = 0;
            m->sides[gs].capital_x = 0;
            m->sides[gs].capital_y = 0;
        }
    }

    if (promote_if_no_human && realmrun_seats_human_count(m) < 1 &&
        n_active > 0) {
        int target = (g->current >= 1 && g->current < g->side_count &&
                      g->sides[g->current].active != 0)
                         ? g->current
                         : active_gs[0];
        if (target >= 1 && target < m->side_count) {
            realmrun_side *sd = &m->sides[target];
            sd->type = REALMRUN_SIDE_HUMAN;
            sd->eliminated = 0;
            sd->player = 1;
            sd->player_name[0] = '\0';
            sd->dev_kind = REALMRUN_DEV_KMT;
            sd->instance = REALMRUN_INSTANCE_KMT;
            sd->guid[0] = '\0';
            sd->serial[0] = '\0';
            sd->layout[0] = '\0';
            sd->state = REALMRUN_SEAT_READY;
        }
    }

    int seen_player[REALMRUN_SIDES_MAX + 1] = {0};
    int human_count = 0;
    for (int gs = 1; gs < m->side_count; gs++) {
        realmrun_side *sd = &m->sides[gs];
        if (sd->type == REALMRUN_SIDE_HUMAN) {
            human_count++;
            if (sd->player >= 1 && sd->player <= REALMRUN_SIDES_MAX &&
                !seen_player[sd->player]) {
                seen_player[sd->player] = 1;
            } else {
                sd->player = 0;
            }
        }
    }
    for (int gs = 1; gs < m->side_count; gs++) {
        realmrun_side *sd = &m->sides[gs];
        if (sd->type == REALMRUN_SIDE_HUMAN) {
            if (sd->player == 0) {
                for (int p = 1; p <= REALMRUN_SIDES_MAX; p++) {
                    if (!seen_player[p]) {
                        sd->player = p;
                        seen_player[p] = 1;
                        break;
                    }
                }
            }
            if (sd->player > REALMRUN_SEATS_MAX ||
                human_count > REALMRUN_SEATS_MAX) {
                m->hotseat_mode = 1;
            }
        }
        if (gs < g->side_count && g->sides[gs].active != 0)
            session_populate_side_capital(m, g, gs);
    }

    if (g->current >= 1 && g->current < m->side_count &&
        g->current < g->side_count && g->sides[g->current].active != 0) {
        (void)realmrun_seats_begin_turn(m, g->current);
        m->turn = (int)g->turn;
    } else if (realmrun_seats_human_count(m) >= 1 &&
               realmrun_seats_alive_human_count(m) < 1) {
        (void)realmrun_seats_activate(m, -1);
        m->ai_side = -1;
        m->phase = REALMRUN_HOTSEAT_PHASE_DEFEAT;
        m->defeat = 1;
        m->banner_up = 0;
        m->modals_up = 0;
        m->sprites_hidden = 0;
        m->stack_palette_hidden = 0;
        m->turn = (int)g->turn;
    } else {
        m->turn = (int)g->turn;
    }
    m->setup_ai_levels = had_setup_ai_levels ? 1 : 0;
    m->session_attached = 1;
}

static void session_sync_seats_from_game_ex(realmrun_session *s,
                                            int force_turn_start)
{
    if (!s || !s->seats) return;
    realmrun_seats *m = s->seats;
    const realmrun_game *g = &s->game;
    m->session_attached = 0;

    int need_sides = m->side_count;
    if (g->current >= need_sides && g->current < REALMRUN_SIDES_MAX)
        need_sides = g->current + 1;
    for (int gs = 1; gs < g->side_count && gs < REALMRUN_SIDES_MAX; gs++) {
        if (g->sides[gs].active != 0 && gs >= need_sides)
            need_sides = gs + 1;
    }
    if (need_sides > m->side_count)
        m->side_count = need_sides;

    if (m->side_count >= 1 &&
        (m->sides[0].type != REALMRUN_SIDE_UNUSED || m->sides[0].eliminated)) {
        m->sides[0].allow_unused = 1;
        (void)realmrun_seats_set_unused(m, 0);
        m->sides[0].eliminated = 0;
    }

    for (int gs = 1; gs < m->side_count; gs++) {
        realmrun_side *sd = &m->sides[gs];
        int game_active = (gs < g->side_count && g->sides[gs].active != 0);
        if (game_active) {
            if (sd->eliminated) {
                sd->eliminated = 0;
                if (sd->type == REALMRUN_SIDE_HUMAN)
                    session_normalize_human_device(sd);
            }
            if (sd->type == REALMRUN_SIDE_UNUSED) {
                sd->type = REALMRUN_SIDE_AI;
                sd->ai_level = REALMRUN_AI_KNIGHT;
            }
            session_populate_side_capital(m, g, gs);
        } else if (!sd->eliminated && sd->type != REALMRUN_SIDE_UNUSED) {
            sd->eliminated = 1;
            sd->instance = REALMRUN_INSTANCE_NONE;
            sd->state = REALMRUN_SEAT_READY;
            if (m->active == gs)
                (void)realmrun_seats_activate(m, -1);
            if (m->ai_side == gs)
                m->ai_side = -1;
        }
    }

    int total_humans = realmrun_seats_human_count(m);
    int alive_humans = realmrun_seats_alive_human_count(m);
    int cur_valid = (g->current >= 1 && g->current < g->side_count &&
                     g->sides[g->current].active != 0);

    if (total_humans >= 1 && (alive_humans < 1 || !cur_valid)) {
        (void)realmrun_seats_activate(m, -1);
        m->ai_side = -1;
        m->phase = REALMRUN_HOTSEAT_PHASE_DEFEAT;
        m->defeat = 1;
        m->banner_up = 0;
        m->modals_up = 0;
        m->sprites_hidden = 0;
        m->stack_palette_hidden = 0;
        m->turn = (int)g->turn;
    } else {
        if (m->defeat) {
            m->defeat = 0;
            if (m->phase == REALMRUN_HOTSEAT_PHASE_DEFEAT)
                m->phase = REALMRUN_HOTSEAT_PHASE_NONE;
        }
        if (cur_valid && g->current < m->side_count) {
            const realmrun_side *csd = &m->sides[g->current];
            int in_sync = 0;
            if (!force_turn_start && m->turn == (int)g->turn) {
                if (csd->type == REALMRUN_SIDE_HUMAN && !csd->eliminated &&
                    m->active == g->current &&
                    (m->phase == REALMRUN_HOTSEAT_PHASE_BANNER ||
                     m->phase == REALMRUN_HOTSEAT_PHASE_MODALS ||
                     m->phase == REALMRUN_HOTSEAT_PHASE_PLAYING)) {
                    in_sync = 1;
                } else if (csd->type == REALMRUN_SIDE_AI && !csd->eliminated &&
                           m->active == -1 &&
                           m->phase == REALMRUN_HOTSEAT_PHASE_AI) {
                    in_sync = 1;
                    m->ai_side = g->current;
                }
            }
            if (!in_sync)
                (void)realmrun_seats_begin_turn(m, g->current);
            m->turn = (int)g->turn;
        } else {
            (void)realmrun_seats_activate(m, -1);
            m->ai_side = -1;
            m->phase = REALMRUN_HOTSEAT_PHASE_NONE;
            m->turn = (int)g->turn;
        }
    }
    m->session_attached = 1;
}

static void session_resync_seats_without_section(realmrun_session *s)
{
    session_attach_seats_ex(s, 1, 1);
}

int realmrun_seats_with_game_invariants_ok(const realmrun_seats *m,
                                           const realmrun_game *g)
{
    if (!realmrun_seats_invariants_ok(m))
        return 0;
    if (!g)
        return 1;
    if (m->sides[0].type != REALMRUN_SIDE_UNUSED || m->sides[0].eliminated)
        return 0;
    if (m->turn != (int)g->turn)
        return 0;
    for (int i = 1; i < m->side_count; i++) {
        const realmrun_side *sd = &m->sides[i];
        int game_active = (i < g->side_count && g->sides[i].active != 0);
        if (!game_active) {
            if (sd->type != REALMRUN_SIDE_UNUSED && !sd->eliminated)
                return 0;
        } else {
            if (sd->eliminated || sd->type == REALMRUN_SIDE_UNUSED)
                return 0;
        }
    }
    for (int i = m->side_count; i < g->side_count; i++) {
        if (g->sides[i].active != 0)
            return 0;
    }
    int has_active_game_side = 0;
    for (int i = 1; i < g->side_count; i++) {
        if (g->sides[i].active != 0) {
            has_active_game_side = 1;
            break;
        }
    }
    if (has_active_game_side) {
        if (g->current < 1 || g->current >= g->side_count ||
            g->current >= m->side_count ||
            g->sides[g->current].active == 0)
            return 0;
    } else {
        if (g->current != -1)
            return 0;
    }
    if (m->active >= 0 && m->active != g->current)
        return 0;
    if (m->phase == REALMRUN_HOTSEAT_PHASE_NONE) {
        if (has_active_game_side || realmrun_seats_human_count(m) > 0)
            return 0;
    } else if (m->phase == REALMRUN_HOTSEAT_PHASE_DEFEAT) {
        if (has_active_game_side &&
            m->sides[g->current].type != REALMRUN_SIDE_AI)
            return 0;
    } else if (m->phase == REALMRUN_HOTSEAT_PHASE_AI) {
        if (!has_active_game_side ||
            m->sides[g->current].type != REALMRUN_SIDE_AI ||
            m->ai_side != g->current)
            return 0;
    } else {
        if (!has_active_game_side ||
            m->sides[g->current].type != REALMRUN_SIDE_HUMAN ||
            m->active != g->current)
            return 0;
    }
    return 1;
}

static realmrun_err session_validate_seats_with_game(const realmrun_seats *m,
                                                     const realmrun_game *g)
{
    if (!m || !g) return REALMRUN_E_INVALID;
    return realmrun_seats_with_game_invariants_ok(m, g)
               ? REALMRUN_OK
               : REALMRUN_E_INVALID;
}

int realmrun_session_allied_winner(const realmrun_session *s)
{
    if (!s) return -1;

    int first = -1;
    int active_count = 0;
    for (int a = 1; a < s->game.side_count; a++) {
        if (!s->game.sides[a].active) continue;
        active_count++;
        if (first < 0) first = a;
        for (int b = a + 1; b < s->game.side_count; b++) {
            if (s->game.sides[b].active &&
                realmrun_diplo_relation_of(&s->diplomacy, a, b) !=
                    REALMRUN_DIPLO_ALLIED)
                return -1;
        }
    }
    return active_count >= 2 ? first : -1;
}

int realmrun_session_end_turn(realmrun_session *s)
{
    if (!valid(s) || s->game.current < 1 ||
        s->game.current >= s->game.side_count) return -1;
    int prev_side = s->game.current;
    uint16_t prev_turn = s->game.turn;
    int was_ai = (s->seats && prev_side >= 1 &&
                  prev_side < s->seats->side_count &&
                  s->seats->sides[prev_side].type == REALMRUN_SIDE_AI);
    int prev_allied = realmrun_session_allied_winner(s);
    int winner = realmrun_game_end_turn(&s->game);
    if (prev_allied < 0 || winner >= 0)
        realmrun_diplo_game_end_turn(&s->diplomacy, &s->game, s->codepatch);
    realmrun_session_sync_allied_fog(s);
    int allied_now = (winner < 0) ? realmrun_session_allied_winner(s) : -1;
    if (allied_now >= 0) {
        winner = allied_now;
        s->game.turn = prev_turn;
        s->game.current = (prev_side >= 1 && prev_side < s->game.side_count &&
                           s->game.sides[prev_side].active)
                              ? prev_side : winner;
    }
    int repeat_allied = (prev_allied >= 0 && allied_now >= 0);
    if (!repeat_allied)
        realmrun_history_record(&s->history, &s->game);
    if (s->seats) {
        if (was_ai && !repeat_allied)
            s->seats->ai_turns_advanced++;
        int force_turn_start = (winner < 0 ||
                                s->game.current != prev_side ||
                                s->game.turn != prev_turn);
        session_sync_seats_from_game_ex(s, force_turn_start);
    }
    return winner;
}

void realmrun_session_attach_campaign(realmrun_session *s,
    realmrun_campaign_game *cg)
{
    if (!s) return;
    s->campaign = cg;
}

void realmrun_session_attach_seats(realmrun_session *s,
    realmrun_seats *seats)
{
    if (!s) return;
    if (s->seats && s->seats != seats)
        s->seats->session_attached = 0;
    s->seats = seats;
    if (seats) {
        if (valid(s))
            session_attach_seats_ex(s, 0, 0);
        else
            seats->session_attached = 0;
    }
}

realmrun_err realmrun_session_begin_turn(realmrun_session *s)
{
    if (!valid(s) || s->game.current < 1 ||
        s->game.current >= s->game.side_count)
        return REALMRUN_E_INVALID;
    realmrun_game_begin_turn(&s->game);
    realmrun_session_sync_allied_fog(s);
    if (s->seats)
        session_sync_seats_from_game_ex(s, 1);
    return REALMRUN_OK;
}

realmrun_err realmrun_session_resign(realmrun_session *s)
{
    if (!valid(s)) return REALMRUN_E_INVALID;
    int cur = s->game.current;
    if (cur < 1 || cur >= s->game.side_count || s->game.sides[cur].active == 0)
        return REALMRUN_E_INVALID;
    if (s->seats) {
        if (cur >= s->seats->side_count)
            return REALMRUN_E_INVALID;
        if (s->seats->sides[cur].type != REALMRUN_SIDE_HUMAN ||
            s->seats->sides[cur].eliminated)
            return REALMRUN_E_INVALID;
    }

    for (int ci = 0; ci < s->game.cities.count; ci++) {
        realmrun_city *c = &s->game.cities.cities[ci];
        if (c->side == cur) {
            realmrun_city_raze(c);
            for (int i = 0; i < s->game.cities.count; i++) {
                if (s->game.cities.cities[i].vector_to == ci)
                    s->game.cities.cities[i].vector_to = -1;
            }
        }
    }
    for (int si = 0; si < REALMRUN_STACK_POOL; si++) {
        const realmrun_stack *st = &s->game.stacks.stacks[si];
        if (st->used && st->side == cur)
            realmrun_stack_free(&s->game.stacks, si);
    }
    /* update_elimination marks cur inactive and clears its fog, spell_vis, move_bonus_dropped, and vector_queue. */
    (void)realmrun_session_end_turn(s);
    return REALMRUN_OK;
}

realmrun_savegame realmrun_session_save_view(const realmrun_session *s,
                                 const uint8_t *frontend, size_t frontend_len)
{
    realmrun_savegame sv = {0};
    if (!valid(s)) return sv;
    sv.game = &s->game;
    sv.codepatch = s->codepatch;
    sv.diplomacy = &s->diplomacy;
    sv.campaign = s->campaign;
    sv.seats = s->seats;
    if (s->game.heroes && s->game.hero_count > 0) {
        sv.hero_state = s->game.heroes;
        sv.hero_state_count = (int)s->game.hero_count;
    }
    /* The game embeds its per-side quest slots (game.h), so every session save
     * round-trips quest state — a missing section here is what lost active
     * quests through the frontend glue (2026-11-15 completeness audit). */
    if (s->game.side_count > 0 &&
        s->game.side_count <= REALMRUN_SAVEGAME_MAX_QUESTS) {
        sv.quests = s->game.quests;
        sv.quest_count = s->game.side_count;
    }
    sv.frontend = frontend;
    sv.frontend_len = frontend ? frontend_len : 0;
    if (s->history.side_count >= 1 &&
        s->history.side_count <= REALMRUN_GAME_MAX_SIDES &&
        s->history.count <= REALMRUN_HISTORY_MAX_TURNS)
        sv.history = &s->history;
    return sv;
}
static realmrun_savegame view(const realmrun_session *s)
{
    return realmrun_session_save_view(s, NULL, 0);
}
size_t realmrun_session_save_size(const realmrun_session *s)
{
    if (!valid(s)) return 0;
    realmrun_savegame sv = view(s);
    return realmrun_savegame_size(&sv);
}
realmrun_err realmrun_session_save(const realmrun_session *s, uint8_t *buf,
    size_t cap, size_t *out_len)
{
    if (out_len) *out_len = 0;
    if (!valid(s)) return REALMRUN_E_INVALID;
    realmrun_savegame sv = view(s);
    return realmrun_savegame_save(&sv, buf, cap, out_len);
}
size_t realmrun_session_save_with_frontend_size(const realmrun_session *s,
    const uint8_t *frontend, size_t frontend_len)
{
    if (!valid(s)) return 0;
    realmrun_savegame sv = realmrun_session_save_view(s, frontend, frontend_len);
    return realmrun_savegame_size(&sv);
}
realmrun_err realmrun_session_save_with_frontend(const realmrun_session *s,
    const uint8_t *frontend, size_t frontend_len,
    uint8_t *buf, size_t cap, size_t *out_len)
{
    if (out_len) *out_len = 0;
    if (!valid(s)) return REALMRUN_E_INVALID;
    realmrun_savegame sv = realmrun_session_save_view(s, frontend, frontend_len);
    return realmrun_savegame_save(&sv, buf, cap, out_len);
}

/* Shared load body: `frontend_out` NULL opts out of RRSV section 9. */
static realmrun_err session_load_ex(realmrun_session *s, const uint8_t *buf,
    size_t len, const realmrun_map *map, const realmrun_game_config *cfg,
    realmrun_codepatch *patch,
    uint8_t *frontend_out, size_t frontend_cap,
    size_t *frontend_len_out, int *has_frontend_out)
{
    if (!s || !cfg) return REALMRUN_E_INVALID;
    realmrun_session tmp = {0};
    tmp.campaign = s->campaign; /* attachment carries over across the load */
    tmp.seats = s->seats;       /* seats attachment carries over across the load */
    realmrun_codepatch saved_patch;
    realmrun_seats seats_tmp = {0};
    int has_patch = 0, has_diplo = 0, has_camp = 0, has_seats = 0;
    int has_hero_state = 0, hs_cnt = 0, q_cnt = 0, has_history = 0;
    int hs_cap = (cfg->heroes && cfg->hero_count > 0)
                     ? (cfg->hero_count > REALMRUN_SAVEGAME_MAX_HEROES
                            ? REALMRUN_SAVEGAME_MAX_HEROES
                            : (int)cfg->hero_count)
                     : 0;
    realmrun_hero hs_stack[16];
    realmrun_hero *hs_tmp = NULL;
    if (hs_cap > 0) {
        if (hs_cap <= 16) {
            hs_tmp = hs_stack;
        } else {
            hs_tmp = calloc((size_t)hs_cap, sizeof(*hs_tmp));
            if (!hs_tmp) return REALMRUN_E_NOMEM;
        }
    }
    /* Quests decode into a scratch array first (the game's embedded slots are
     * only overwritten once the whole load has succeeded). The frontend blob
     * likewise stages in a heap buffer and is only published to the caller's
     * outputs after EVERY session-level check has passed (a failure below
     * must not leave a half-published frontend section behind). */
    realmrun_quest_side q_tmp[REALMRUN_GAME_MAX_SIDES];
    uint8_t *fe_stage = NULL;
    size_t fe_len = 0;
    int has_fe = 0;
    if (frontend_out) {
        fe_stage = malloc(REALMRUN_SAVEGAME_MAX_FRONTEND);
        if (!fe_stage) {
            if (hs_tmp && hs_tmp != hs_stack) free(hs_tmp);
            return REALMRUN_E_NOMEM;
        }
    }
    /* Restore into a SCRATCH copy of the attached campaign (same identity,
     * since its `campaign` field aliases the real one) so a later failure in
     * this function can never leave the real attachment's progress touched;
     * only the final commit below copies progress into the real object. */
    realmrun_campaign_game camp_tmp =
        tmp.campaign ? *tmp.campaign : (realmrun_campaign_game){0};
    realmrun_savegame_dst dst = {0};
    dst.game = &tmp.game; dst.map = map; dst.cfg = cfg;
    dst.codepatch = &saved_patch; dst.has_codepatch = &has_patch;
    dst.diplomacy = &tmp.diplomacy; dst.has_diplomacy = &has_diplo;
    dst.campaign = &camp_tmp; dst.has_campaign = &has_camp;
    dst.seats = &seats_tmp; dst.has_seats = &has_seats;
    dst.hero_state = hs_tmp;
    dst.hero_state_cap = hs_cap;
    dst.hero_state_count = &hs_cnt;
    dst.has_hero_state = &has_hero_state;
    dst.quests = q_tmp;
    dst.quest_cap = REALMRUN_GAME_MAX_SIDES;
    dst.quest_count = &q_cnt;
    dst.frontend = fe_stage;
    dst.frontend_cap = REALMRUN_SAVEGAME_MAX_FRONTEND;
    dst.frontend_len = &fe_len;
    dst.has_frontend = &has_fe;
    dst.history = &tmp.history;
    dst.has_history = &has_history;
    dst.her_records = cfg->her_records;
    dst.her_count = cfg->her_count;
    dst.itm_records = cfg->itm_records;
    dst.itm_count = cfg->itm_count;
    realmrun_err e = realmrun_savegame_load(&dst, buf, len);
    if (e != REALMRUN_OK) {
        if (hs_tmp && hs_tmp != hs_stack) free(hs_tmp);
        free(fe_stage);
        return e;
    }
    if (has_camp && !tmp.campaign) {
        /* (?) own choice: a campaign-progress section with nothing attached
         * is rejected rather than silently dropped. */
        if (hs_tmp && hs_tmp != hs_stack) free(hs_tmp);
        free(fe_stage);
        realmrun_game_free(&tmp.game);
        return REALMRUN_E_INVALID;
    }
    if (has_seats &&
        session_validate_seats_with_game(&seats_tmp, &tmp.game) != REALMRUN_OK) {
        if (hs_tmp && hs_tmp != hs_stack) free(hs_tmp);
        free(fe_stage);
        realmrun_game_free(&tmp.game);
        return REALMRUN_E_INVALID;
    }
    if (!has_diplo) realmrun_diplo_init(&tmp.diplomacy, tmp.game.side_count);
    if (!has_history) {
        realmrun_history_init(&tmp.history, tmp.game.side_count);
        realmrun_history_record(&tmp.history, &tmp.game);
    }
    /* Preserve RRGS-restored fog and ally_matrix verbatim for byte-identical round-trips. */
    if (!valid(&tmp) || (has_patch && !patch)) {
        if (hs_tmp && hs_tmp != hs_stack) free(hs_tmp);
        free(fe_stage);
        realmrun_game_free(&tmp.game);
        return REALMRUN_E_INVALID;
    }
    if (has_fe && frontend_out && fe_len > frontend_cap) {
        /* The staged copy allowed the container max; the caller's buffer is
         * smaller, so publishing would overflow — reject before any commit. */
        if (hs_tmp && hs_tmp != hs_stack) free(hs_tmp);
        free(fe_stage);
        realmrun_game_free(&tmp.game);
        return REALMRUN_E_OVERRUN;
    }
    if (has_hero_state && cfg->heroes && hs_tmp) {
        if (hs_cnt > 0) {
            memcpy(cfg->heroes, hs_tmp, (size_t)hs_cnt * sizeof(*hs_tmp));
        }
        tmp.game.hero_count = (size_t)hs_cnt;
    }
    if (q_cnt > 0)
        memcpy(tmp.game.quests, q_tmp, (size_t)q_cnt * sizeof(*q_tmp));
    if (hs_tmp && hs_tmp != hs_stack) free(hs_tmp);
    tmp.codepatch = has_patch ? patch : cfg->codepatch;
    tmp.game.codepatch = tmp.codepatch;
    realmrun_session_free(s);
    if (has_patch) *patch = saved_patch;
    if (has_camp) {
        tmp.campaign->progress = camp_tmp.progress;
        tmp.campaign->carry = camp_tmp.carry;
    }
    if (has_seats && tmp.seats) {
        seats_tmp.session_attached = 1;
        *tmp.seats = seats_tmp;
    }
    *s = tmp;
    if (s->seats && !has_seats)
        session_resync_seats_without_section(s);
    /* Publish the staged frontend outputs only now that the load has fully
     * succeeded (atomicity: a failure above leaves them untouched). */
    if (frontend_out && has_fe)
        memcpy(frontend_out, fe_stage, fe_len);
    if (frontend_len_out) *frontend_len_out = has_fe ? fe_len : 0;
    if (has_frontend_out) *has_frontend_out = has_fe;
    free(fe_stage);
    return REALMRUN_OK;
}
realmrun_err realmrun_session_load(realmrun_session *s, const uint8_t *buf,
    size_t len, const realmrun_map *map, const realmrun_game_config *cfg,
    realmrun_codepatch *patch)
{
    return session_load_ex(s, buf, len, map, cfg, patch, NULL, 0, NULL, NULL);
}
realmrun_err realmrun_session_load_with_frontend(realmrun_session *s,
    const uint8_t *buf, size_t len, const realmrun_map *map,
    const realmrun_game_config *cfg, realmrun_codepatch *patch,
    uint8_t *frontend_out, size_t frontend_cap,
    size_t *frontend_len_out, int *has_frontend)
{
    return session_load_ex(s, buf, len, map, cfg, patch,
                           frontend_out, frontend_cap,
                           frontend_len_out, has_frontend);
}
void realmrun_session_free(realmrun_session *s)
{
    if (!s) return;
    if (s->seats)
        s->seats->session_attached = 0;
    realmrun_game_free(&s->game);
    memset(s, 0, sizeof(*s));
}

/* --- new-game setup application (T-M4-06 slice 2) --------------------- */

static realmrun_ai_level session_slot_control_to_ai(realmrun_slot_control c)
{
    switch (c) {
        case REALMRUN_SLOT_AI_KNIGHT:  return REALMRUN_AI_KNIGHT;
        case REALMRUN_SLOT_AI_LORD:    return REALMRUN_AI_LORD;
        case REALMRUN_SLOT_AI_WARLORD: return REALMRUN_AI_WARLORD;
        default:                       return REALMRUN_AI_KNIGHT;
    }
}

static void session_copy_str(char *dst, size_t cap, const char *src)
{
    if (!src) { dst[0] = '\0'; return; }
    size_t i = 0;
    for (; i + 1 < cap && src[i]; i++)
        dst[i] = ((unsigned char)src[i] < 0x20 || src[i] == 0x7f) ? '_' : src[i];
    dst[i] = '\0';
}

static void session_build_slot_mapping(const realmrun_newgame_setup *setup,
                                       int slot_for_gs[REALMRUN_GAME_MAX_SIDES])
{
    for (int gs = 0; gs < REALMRUN_GAME_MAX_SIDES; gs++)
        slot_for_gs[gs] = -1;

    if (setup->control[0] == REALMRUN_SLOT_OFF) {
        for (int s = 1; s < REALMRUN_SIDES_COUNT && s < REALMRUN_GAME_MAX_SIDES; s++) {
            if (setup->control[s] != REALMRUN_SLOT_OFF)
                slot_for_gs[s] = s;
        }
        return;
    }

    int non_off[REALMRUN_SIDES_COUNT];
    int non_off_count = 0;
    int last_ai_idx = -1;
    for (int s = 0; s < REALMRUN_SIDES_COUNT; s++) {
        if (setup->control[s] != REALMRUN_SLOT_OFF) {
            if (setup->control[s] != REALMRUN_SLOT_HUMAN)
                last_ai_idx = non_off_count;
            non_off[non_off_count++] = s;
        }
    }

    int max_empires = REALMRUN_GAME_MAX_SIDES - 1;
    int gs = 1;
    for (int i = 0; i < non_off_count && gs <= max_empires; i++) {
        if (non_off_count > max_empires && i == last_ai_idx)
            continue;
        slot_for_gs[gs++] = non_off[i];
    }
}

realmrun_err realmrun_newgame_setup_apply_game(
    const realmrun_newgame_setup *setup, const realmrun_sides *sides,
    realmrun_game *g, realmrun_seats *seats, unsigned *out_ai_mask)
{
    if (!setup || !g || !g->map || g->side_count != REALMRUN_GAME_MAX_SIDES ||
        g->setup_applied || g->turn != 1)
        return REALMRUN_E_INVALID;
    int any_game_active = 0;
    for (int gs = 1; gs < g->side_count; gs++) {
        if (g->sides[gs].active) {
            any_game_active = 1;
            break;
        }
    }
    if (!any_game_active)
        return REALMRUN_E_INVALID;
    realmrun_err e = realmrun_newgame_setup_validate(setup, sides);
    if (e != REALMRUN_OK)
        return e;

    int slot_for_gs[REALMRUN_GAME_MAX_SIDES];
    session_build_slot_mapping(setup, slot_for_gs);

    int first_gs = -1;
    for (int gs = 1; gs < REALMRUN_GAME_MAX_SIDES; gs++) {
        if (slot_for_gs[gs] >= 0) {
            first_gs = gs;
            break;
        }
    }
    if (first_gs < 1)
        return REALMRUN_E_INVALID;

    realmrun_seats seats_tmp;
    realmrun_seats_init(&seats_tmp, g->side_count);
    if (seats) {
        for (int p = 0; p < REALMRUN_PADS_MAX; p++) {
            if (seats->pads[p].connected && seats->pads[p].instance >= 0) {
                (void)realmrun_seats_pad_added(&seats_tmp,
                                               seats->pads[p].instance,
                                               seats->pads[p].guid,
                                               seats->pads[p].serial,
                                               NULL);
            }
        }
    }

    seats_tmp.sides[0].allow_unused = 1;
    (void)realmrun_seats_set_unused(&seats_tmp, 0);
    seats_tmp.sides[0].colour = 0;
    seats_tmp.sides[0].eliminated = 0;

    unsigned ai_mask = 0;
    int next_player = 0;
    for (int gs = 1; gs < REALMRUN_GAME_MAX_SIDES; gs++) {
        int slot = slot_for_gs[gs];
        realmrun_side *sd = &seats_tmp.sides[gs];
        sd->allow_unused = 1;
        sd->eliminated = 0;
        sd->has_capital = 0;
        sd->capital_x = 0;
        sd->capital_y = 0;

        if (slot < 0) {
            (void)realmrun_seats_set_unused(&seats_tmp, gs);
            sd->colour = gs;
            if (setup->control[0] == REALMRUN_SLOT_OFF &&
                gs < REALMRUN_SIDES_COUNT) {
                char inactive_name[REALMRUN_NAME_MAX];
                inactive_name[0] = '\0';
                if (sides && sides->records) {
                    realmrun_side_record rec;
                    if (realmrun_sides_get(sides, gs, &rec) == REALMRUN_OK)
                        session_copy_str(inactive_name, sizeof(inactive_name),
                                         rec.name);
                }
                if (inactive_name[0] == '\0')
                    session_copy_str(inactive_name, sizeof(inactive_name),
                                     setup->name[gs]);
                session_copy_str(sd->name, sizeof(sd->name), inactive_name);
            }
            continue;
        }

        char slot_name[REALMRUN_NAME_MAX];
        slot_name[0] = '\0';
        if (sides && sides->records) {
            realmrun_side_record rec;
            if (realmrun_sides_get(sides, slot, &rec) == REALMRUN_OK)
                session_copy_str(slot_name, sizeof(slot_name), rec.name);
        }
        if (slot_name[0] == '\0')
            session_copy_str(slot_name, sizeof(slot_name), setup->name[slot]);

        sd->colour = slot;
        session_copy_str(sd->name, sizeof(sd->name), slot_name);

        realmrun_slot_control c = setup->control[slot];
        if (c == REALMRUN_SLOT_HUMAN) {
            seats_tmp.hotseat_mode = 1;
            realmrun_err he = realmrun_seats_assign_human(
                &seats_tmp, gs, NULL, slot, setup->controller[slot]);
            if (he != REALMRUN_OK)
                return he;
            sd->player = ++next_player;
            const char *pname = setup->player_name[slot][0]
                                    ? setup->player_name[slot]
                                    : sd->name;
            session_copy_str(sd->player_name, sizeof(sd->player_name), pname);
        } else {
            (void)realmrun_seats_set_ai(&seats_tmp, gs,
                                        session_slot_control_to_ai(c));
            sd->colour = slot;
            session_copy_str(sd->name, sizeof(sd->name), slot_name);
            ai_mask |= (1u << (unsigned)gs);
        }
    }

    if (next_player < 2)
        seats_tmp.hotseat_mode = 0;

    int32_t start_treasury = 0;
    int32_t start_mana = 0;
    for (int gs = 1; gs < g->side_count; gs++) {
        if (g->sides[gs].active) {
            start_treasury = g->sides[gs].treasury;
            start_mana = g->sides[gs].mana;
            break;
        }
    }

    g->sides[0].active = 0;
    g->sides[0].treasury = 0;
    g->sides[0].mana = 0;
    for (int gs = 1; gs < g->side_count; gs++) {
        int active = (slot_for_gs[gs] >= 0) ? 1 : 0;
        g->sides[gs].active = active;
        g->sides[gs].treasury = active ? start_treasury : 0;
        g->sides[gs].mana = active ? start_mana : 0;
    }

    for (int ci = 0; ci < g->cities.count; ci++) {
        realmrun_city *c = &g->cities.cities[ci];
        if (c->side < 0 || c->side >= g->side_count ||
            (c->side >= 1 && !g->sides[c->side].active)) {
            c->side = REALMRUN_SIDE_NEUTRAL;
        }
    }
    for (int si = 0; si < REALMRUN_STACK_POOL; si++) {
        const realmrun_stack *st = &g->stacks.stacks[si];
        if (st->used && st->side >= 1 &&
            (st->side >= g->side_count || !g->sides[st->side].active)) {
            realmrun_stack_free(&g->stacks, si);
        }
    }

    g->turn = 1;
    g->current = first_gs;
    g->setup_applied = 1;

    if (seats) {
        for (int gs = 1; gs < g->side_count; gs++) {
            if (g->sides[gs].active)
                session_populate_side_capital(&seats_tmp, g, gs);
        }
        seats_tmp.turn = (int)g->turn;
        (void)realmrun_seats_begin_turn(&seats_tmp, g->current);
        seats_tmp.setup_ai_levels = 1;
        seats_tmp.session_attached = seats->session_attached;
        *seats = seats_tmp;
    }

    if (out_ai_mask)
        *out_ai_mask = ai_mask;
    return REALMRUN_OK;
}

realmrun_err realmrun_newgame_setup_apply_session(
    const realmrun_newgame_setup *setup, const realmrun_sides *sides,
    realmrun_session *s, realmrun_seats *seats, unsigned *out_ai_mask)
{
    if (!valid(s) || !setup)
        return REALMRUN_E_INVALID;
    realmrun_seats *target_seats = seats ? seats : s->seats;
    realmrun_err e = realmrun_newgame_setup_apply_game(
        setup, sides, &s->game, target_seats, out_ai_mask);
    if (e != REALMRUN_OK)
        return e;
    realmrun_diplo_init(&s->diplomacy, s->game.side_count);
    if (s->seats && s->seats != target_seats)
        s->seats->session_attached = 0;
    s->seats = target_seats;
    if (target_seats)
        target_seats->session_attached = 1;
    return REALMRUN_OK;
}

realmrun_err realmrun_session_init_newgame(
    realmrun_session *s, const realmrun_scenario *scenario,
    const realmrun_game_config *cfg, const realmrun_newgame_setup *setup,
    realmrun_seats *seats, unsigned *out_ai_mask)
{
    if (!s || !scenario || !cfg || !setup)
        return REALMRUN_E_INVALID;
    const realmrun_sides *sides = realmrun_scenario_sides(scenario);
    if (!sides)
        return REALMRUN_E_INVALID;
    realmrun_err e = realmrun_newgame_setup_validate(setup, sides);
    if (e != REALMRUN_OK)
        return e;

    realmrun_session tmp = {0};
    e = realmrun_session_init(&tmp, scenario, cfg);
    if (e != REALMRUN_OK)
        return e;

    /* Ensure start_treasury and start_mana from cfg are preserved even if
     * none of slots 1..7 had treasury before apply_game. */
    for (int gs = 1; gs < tmp.game.side_count; gs++) {
        if (tmp.game.sides[gs].active) {
            tmp.game.sides[gs].treasury = cfg->start_treasury;
            tmp.game.sides[gs].mana = cfg->start_mana;
            break;
        }
    }

    realmrun_seats *target_seats = seats ? seats : s->seats;
    e = realmrun_newgame_setup_apply_session(
        setup, sides, &tmp, target_seats, out_ai_mask);
    if (e != REALMRUN_OK) {
        realmrun_session_free(&tmp);
        return e;
    }
    if (setup->control[0] == REALMRUN_SLOT_OFF) {
        /* Preserve CITY.INI c1 preferred capitals (no RNG) and DIPLOM.INI
         * initial pacts across apply_session's diplomacy reset. */
        uint16_t cx[REALMRUN_GAME_MAX_SIDES] = {0};
        uint16_t cy[REALMRUN_GAME_MAX_SIDES] = {0};
        uint8_t ch[REALMRUN_GAME_MAX_SIDES] = {0};
        realmrun_scn_ini_preferred_capitals(&tmp.game, scenario, cx, cy, ch);
        if (target_seats) {
            for (int gs = 1; gs < tmp.game.side_count && gs < target_seats->side_count; gs++) {
                if (ch[gs]) {
                    target_seats->sides[gs].has_capital = 1;
                    target_seats->sides[gs].capital_x = (int)cx[gs];
                    target_seats->sides[gs].capital_y = (int)cy[gs];
                }
            }
        }
        (void)realmrun_scn_ini_apply_diplomacy(&tmp.diplomacy, &tmp.game,
                                               scenario, &tmp.game.rng);
    } else {
        int slot_for_gs[REALMRUN_GAME_MAX_SIDES];
        int slot_to_gs[REALMRUN_SIDES_COUNT];
        session_build_slot_mapping(setup, slot_for_gs);
        for (int s_idx = 0; s_idx < REALMRUN_SIDES_COUNT; s_idx++)
            slot_to_gs[s_idx] = -1;
        for (int gs = 1; gs < REALMRUN_GAME_MAX_SIDES; gs++) {
            int slot = slot_for_gs[gs];
            if (slot >= 0 && slot < REALMRUN_SIDES_COUNT)
                slot_to_gs[slot] = gs;
        }

        size_t clen = 0;
        const uint8_t *cblob = realmrun_scenario_blob(scenario, REALMRUN_SCN_CITY_INI, &clen);
        if (cblob && clen > 0) {
            uint16_t cx[REALMRUN_GAME_MAX_SIDES] = {0};
            uint16_t cy[REALMRUN_GAME_MAX_SIDES] = {0};
            uint8_t ch[REALMRUN_GAME_MAX_SIDES] = {0};
            (void)realmrun_scn_ini_apply_cities_mapped(
                &tmp.game, scenario, &tmp.game.rng, slot_to_gs, cx, cy, ch);
            if (target_seats) {
                for (int gs = 1; gs < tmp.game.side_count && gs < target_seats->side_count; gs++) {
                    if (!tmp.game.sides[gs].active) continue;
                    target_seats->sides[gs].has_capital = 0;
                    target_seats->sides[gs].capital_x = 0;
                    target_seats->sides[gs].capital_y = 0;
                    if (ch[gs]) {
                        target_seats->sides[gs].has_capital = 1;
                        target_seats->sides[gs].capital_x = (int)cx[gs];
                        target_seats->sides[gs].capital_y = (int)cy[gs];
                    } else {
                        session_populate_side_capital(target_seats, &tmp.game, gs);
                    }
                }
                if (tmp.game.current >= 1 &&
                    tmp.game.current < target_seats->side_count &&
                    target_seats->sides[tmp.game.current].has_capital) {
                    target_seats->camera_x = target_seats->sides[tmp.game.current].capital_x;
                    target_seats->camera_y = target_seats->sides[tmp.game.current].capital_y;
                }
            }
        }
        (void)realmrun_scn_ini_apply_diplomacy_mapped(
            &tmp.diplomacy, &tmp.game, scenario, &tmp.game.rng, slot_to_gs);
    }

    realmrun_history_init(&tmp.history, tmp.game.side_count);
    realmrun_history_record(&tmp.history, &tmp.game);
    tmp.campaign = s->campaign;
    realmrun_session_free(s);
    *s = tmp;
    if (s->seats)
        s->seats->session_attached = 1;
    return REALMRUN_OK;
}
