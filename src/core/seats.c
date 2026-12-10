/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "seats.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* --- small helpers ---------------------------------------------------- */

static void copy_str(char *dst, size_t cap, const char *src)
{
    if (!src) { dst[0] = '\0'; return; }
    size_t i = 0;
    /* control bytes (e.g. '\n') would break the key=value last-setup file */
    for (; i + 1 < cap && src[i]; i++)
        dst[i] = ((unsigned char)src[i] < 0x20 || src[i] == 0x7f) ? '_' : src[i];
    dst[i] = '\0';
}

static int is_human(const realmrun_side *s) { return s->type == REALMRUN_SIDE_HUMAN; }

static int ai_level_valid(realmrun_ai_level l)
{
    return l == REALMRUN_AI_KNIGHT || l == REALMRUN_AI_LORD || l == REALMRUN_AI_WARLORD;
}

static int side_in_range(const realmrun_seats *m, int side)
{
    return side >= 0 && side < m->side_count;
}

/* Clears the seat (human) fields of a side back to defaults. */
static void clear_seat_fields(realmrun_side *s)
{
    s->player = 0;
    s->player_name[0] = '\0';
    s->dev_kind = REALMRUN_DEV_NONE;
    s->instance = REALMRUN_INSTANCE_NONE;
    s->guid[0] = '\0';
    s->serial[0] = '\0';
    s->layout[0] = '\0';
    s->state = REALMRUN_SEAT_READY;
    s->eliminated = 0;
}

static int next_free_player(const realmrun_seats *m)
{
    int max_p = m->hotseat_mode ? REALMRUN_SIDES_MAX : REALMRUN_SEATS_MAX;
    int used[REALMRUN_SIDES_MAX + 1] = {0};
    for (int i = 0; i < m->side_count; i++) {
        if (is_human(&m->sides[i]) &&
            m->sides[i].player >= 1 && m->sides[i].player <= REALMRUN_SIDES_MAX) {
            used[m->sides[i].player] = 1;
        }
    }
    for (int p = 1; p <= max_p; p++) {
        if (!used[p]) return p;
    }
    return 0;
}

/* --- lifecycle / scenario --------------------------------------------- */

void realmrun_seats_init(realmrun_seats *m, int side_count)
{
    memset(m, 0, sizeof(*m));
    if (side_count < 1) side_count = 1;
    if (side_count > REALMRUN_SIDES_MAX) side_count = REALMRUN_SIDES_MAX;
    m->side_count = side_count;
    m->active = -1;
    m->ai_side = -1;
    m->inactive_mode = REALMRUN_INACTIVE_IGNORE;
    m->next_connect_order = 0;
    for (int i = 0; i < REALMRUN_SIDES_MAX; i++) {
        realmrun_side *s = &m->sides[i];
        s->type = REALMRUN_SIDE_AI;
        s->ai_level = REALMRUN_AI_KNIGHT;
        s->colour = i;
        clear_seat_fields(s);
    }
    for (int i = 0; i < REALMRUN_PADS_MAX; i++)
        m->pads[i].instance = REALMRUN_INSTANCE_NONE;
}

realmrun_err realmrun_seats_set_side_meta(realmrun_seats *m, int side,
                                          const char *name, int colour, int allow_unused)
{
    if (!side_in_range(m, side)) return REALMRUN_E_INVALID;
    realmrun_side *s = &m->sides[side];
    copy_str(s->name, sizeof(s->name), name);
    s->colour = colour;
    s->allow_unused = allow_unused ? 1 : 0;
    return REALMRUN_OK;
}

/* --- controllers / hotplug -------------------------------------------- */

static realmrun_pad *find_pad(realmrun_seats *m, realmrun_instance_id instance)
{
    if (instance < 0) return NULL;
    for (int i = 0; i < REALMRUN_PADS_MAX; i++)
        if (m->pads[i].connected && m->pads[i].instance == instance) return &m->pads[i];
    return NULL;
}

static int side_by_instance(const realmrun_seats *m, realmrun_instance_id instance)
{
    if (instance < 0) return -1;
    for (int i = 0; i < m->side_count; i++) {
        const realmrun_side *s = &m->sides[i];
        if (is_human(s) && !s->eliminated &&
            s->dev_kind == REALMRUN_DEV_CONTROLLER && s->instance == instance)
            return i;
    }
    return -1;
}

/* A connected controller not bound to any seat. */
static int pad_is_unclaimed(const realmrun_seats *m, realmrun_instance_id instance)
{
    return side_by_instance(m, instance) < 0;
}

/* Find a disconnected human controller seat whose GUID (+serial) matches, for
 * reconnect. A known serial must match when the incoming device reports one.
 * With a missing serial the GUID must be unambiguous among the
 * disconnected seats (two identical pads fall back to press-to-claim, C2),
 * except when rebinding the paused active seat or a shared hotseat pad. */
static int side_to_rebind(const realmrun_seats *m, const char *guid, const char *serial)
{
    int serial_match = -1;
    int active_match = -1;
    int match = -1, guid_hits = 0;
    for (int i = 0; i < m->side_count; i++) {
        const realmrun_side *s = &m->sides[i];
        if (!is_human(s) || s->eliminated || s->dev_kind != REALMRUN_DEV_CONTROLLER)
            continue;
        if (s->instance != REALMRUN_INSTANCE_NONE) continue;      /* still connected */
        if (strcmp(s->guid, guid) != 0) continue;
        if (s->serial[0] && serial && serial[0]) {
            if (strcmp(s->serial, serial) == 0) {
                if (i == m->active) return i;   /* paused active seat wins outright */
                if (serial_match < 0) serial_match = i;
            }
            continue; /* serial mismatch cannot rebind via GUID fallback */
        }
        guid_hits++;
        if (i == m->active) active_match = i;
        if (match < 0) match = i;
    }
    if (serial_match >= 0) return serial_match;
    if (active_match >= 0) return active_match;
    if (guid_hits == 1 || (guid_hits > 1 && m->hotseat_mode))
        return match;
    return -1;                          /* ambiguous -> press-to-claim */
}

realmrun_err realmrun_seats_pad_added(realmrun_seats *m, realmrun_instance_id instance,
                                      const char *guid, const char *serial,
                                      int *out_rebound_side)
{
    if (out_rebound_side) *out_rebound_side = -1;
    if (instance < 0) return REALMRUN_E_INVALID;
    if (!guid) guid = "";
    if (!serial) serial = "";

    realmrun_pad *p = find_pad(m, instance);
    if (!p) {
        for (int i = 0; i < REALMRUN_PADS_MAX; i++) {
            if (!m->pads[i].connected) { p = &m->pads[i]; break; }
        }
        if (!p) return REALMRUN_E_OVERRUN;
        p->instance = instance;
        p->connected = 1;
        p->connect_order = m->next_connect_order++;
        copy_str(p->guid, sizeof(p->guid), guid);
        copy_str(p->serial, sizeof(p->serial), serial);
    }

    int side = side_to_rebind(m, guid, serial);
    if (side >= 0) {
        realmrun_side *s = &m->sides[side];
        s->instance = instance;
        s->state = REALMRUN_SEAT_READY;
        if (out_rebound_side) *out_rebound_side = side;
        if (m->hotseat_mode) {
            for (int i = 0; i < m->side_count; i++) {
                realmrun_side *other = &m->sides[i];
                if (i == side || !is_human(other) || other->eliminated ||
                    other->dev_kind != REALMRUN_DEV_CONTROLLER ||
                    other->instance != REALMRUN_INSTANCE_NONE)
                    continue;
                if (strcmp(other->guid, s->guid) == 0 &&
                    strcmp(other->serial, s->serial) == 0) {
                    other->instance = instance;
                    other->state = REALMRUN_SEAT_READY;
                }
            }
        }
    }
    return REALMRUN_OK;
}

void realmrun_seats_pad_removed(realmrun_seats *m, realmrun_instance_id instance)
{
    if (!m || instance < 0) return;
    for (int i = 0; i < m->side_count; i++) {
        realmrun_side *s = &m->sides[i];
        if (is_human(s) && s->dev_kind == REALMRUN_DEV_CONTROLLER &&
            s->instance == instance) {
            s->instance = REALMRUN_INSTANCE_NONE;
            s->state = (i == m->active) ? REALMRUN_SEAT_PAUSED : REALMRUN_SEAT_FLAGGED;
        }
    }
    for (int i = 0; i < REALMRUN_PADS_MAX; i++)
        if (m->pads[i].connected && m->pads[i].instance == instance) {
            m->pads[i].connected = 0;
            m->pads[i].instance = REALMRUN_INSTANCE_NONE;
        }
}

int realmrun_seats_pad_count(const realmrun_seats *m)
{
    int n = 0;
    for (int i = 0; i < REALMRUN_PADS_MAX; i++)
        if (m->pads[i].connected) n++;
    return n;
}

/* --- D-018 setup ------------------------------------------------------ */

int realmrun_seats_human_count(const realmrun_seats *m)
{
    int n = 0;
    for (int i = 0; i < m->side_count; i++)
        if (is_human(&m->sides[i])) n++;
    return n;
}

int realmrun_seats_human_limit(const realmrun_seats *m)
{
    if (!m) return 0;
    if (m->hotseat_mode) return m->side_count;
    int pads = realmrun_seats_pad_count(m);
    if (pads <= 0) return 1;                        /* the shared-KMT fallback seat */
    return pads > REALMRUN_SEATS_MAX ? REALMRUN_SEATS_MAX : pads;
}

/* Collect connected pad slot indices sorted by connection order. */
static int collect_pads_by_order(const realmrun_seats *m, int *idx)
{
    int n = 0;
    for (int i = 0; i < REALMRUN_PADS_MAX; i++)
        if (m->pads[i].connected) idx[n++] = i;
    for (int i = 1; i < n; i++) {         /* insertion sort, stable, tiny n */
        int key = idx[i], j = i - 1;
        while (j >= 0 && m->pads[idx[j]].connect_order > m->pads[key].connect_order) {
            idx[j + 1] = idx[j];
            j--;
        }
        idx[j + 1] = key;
    }
    return n;
}

static void bind_controller(realmrun_side *s, const realmrun_pad *p)
{
    s->dev_kind = REALMRUN_DEV_CONTROLLER;
    s->instance = p->instance;
    copy_str(s->guid, sizeof(s->guid), p->guid);
    copy_str(s->serial, sizeof(s->serial), p->serial);
    s->state = REALMRUN_SEAT_READY;
}

void realmrun_seats_prefill(realmrun_seats *m, realmrun_ai_level default_ai)
{
    if (!m || m->session_attached || m->defeat ||
        m->phase == REALMRUN_HOTSEAT_PHASE_DEFEAT)
        return;
    if (!ai_level_valid(default_ai)) default_ai = REALMRUN_AI_KNIGHT;

    for (int i = 0; i < m->side_count; i++) {
        realmrun_side *s = &m->sides[i];
        s->type = REALMRUN_SIDE_AI;
        s->ai_level = default_ai;
        clear_seat_fields(s);
    }
    m->active = -1;
    m->ai_side = -1;
    m->phase = REALMRUN_HOTSEAT_PHASE_NONE;
    m->defeat = 0;
    m->turn = 0;
    m->banner_up = 0;
    m->modals_up = 0;
    m->sprites_hidden = 0;
    m->stack_palette_hidden = 0;

    int order[REALMRUN_PADS_MAX];
    int pads = collect_pads_by_order(m, order);

    int humans = pads;
    if (humans > m->side_count) humans = m->side_count;
    if (humans > REALMRUN_SEATS_MAX) humans = REALMRUN_SEATS_MAX;

    if (pads == 0) {
        /* Only fallback: one human seat on the shared keyboard/mouse/touch. */
        realmrun_side *s = &m->sides[0];
        s->type = REALMRUN_SIDE_HUMAN;
        s->player = 1;
        s->dev_kind = REALMRUN_DEV_KMT;
        s->instance = REALMRUN_INSTANCE_KMT;
        s->guid[0] = '\0';
        s->serial[0] = '\0';
        s->state = REALMRUN_SEAT_READY;
        return;
    }

    for (int i = 0; i < humans; i++) {
        realmrun_side *s = &m->sides[i];
        s->type = REALMRUN_SIDE_HUMAN;
        s->player = i + 1;                 /* player 1 = first connected */
        bind_controller(s, &m->pads[order[i]]);
    }
}

int realmrun_seats_can_start(const realmrun_seats *m)
{
    int humans = realmrun_seats_human_count(m);
    if (humans < 1) return 0;
    if (humans > realmrun_seats_human_limit(m)) return 0;
    for (int i = 0; i < m->side_count; i++) {
        const realmrun_side *s = &m->sides[i];
        if (is_human(s) && s->state != REALMRUN_SEAT_READY) return 0;  /* flagged/paused */
    }
    return 1;
}

static realmrun_err seats_activate_internal(realmrun_seats *m, int side);
static void enter_defeat(realmrun_seats *m);

realmrun_err realmrun_seats_set_human(realmrun_seats *m, int side)
{
    if (!m || !side_in_range(m, side)) return REALMRUN_E_INVALID;
    if (m->defeat || m->phase == REALMRUN_HOTSEAT_PHASE_DEFEAT)
        return REALMRUN_E_INVALID;
    if (m->phase == REALMRUN_HOTSEAT_PHASE_AI && side == m->ai_side)
        return REALMRUN_E_INVALID;
    realmrun_side *s = &m->sides[side];
    if (m->session_attached &&
        (side == 0 || s->type == REALMRUN_SIDE_UNUSED || s->eliminated))
        return REALMRUN_E_INVALID;
    if (is_human(s) && !s->eliminated) return REALMRUN_OK;
    if (!is_human(s) &&
        realmrun_seats_human_count(m) >= realmrun_seats_human_limit(m))
        return REALMRUN_E_INVALID;                 /* over the connected-controller limit */
    int player = is_human(s) ? s->player : next_free_player(m);
    if (player < 1) return REALMRUN_E_INVALID;
    clear_seat_fields(s);
    s->type = REALMRUN_SIDE_HUMAN;
    s->player = player;
    s->dev_kind = REALMRUN_DEV_KMT;                /* until a controller is bound */
    s->instance = REALMRUN_INSTANCE_KMT;
    s->state = REALMRUN_SEAT_READY;
    return REALMRUN_OK;
}

realmrun_err realmrun_seats_set_ai(realmrun_seats *m, int side, realmrun_ai_level level)
{
    if (!m || !side_in_range(m, side)) return REALMRUN_E_INVALID;
    if (!ai_level_valid(level)) return REALMRUN_E_INVALID;
    if (m->defeat || m->phase == REALMRUN_HOTSEAT_PHASE_DEFEAT)
        return REALMRUN_E_INVALID;
    realmrun_side *s = &m->sides[side];
    if (m->session_attached &&
        (side == 0 || s->type == REALMRUN_SIDE_UNUSED || s->eliminated))
        return REALMRUN_E_INVALID;
    realmrun_hotseat_phase prev_phase = m->phase;
    clear_seat_fields(s);
    s->type = REALMRUN_SIDE_AI;
    s->ai_level = level;
    if (m->active == side) {
        (void)seats_activate_internal(m, -1);
        if (m->session_attached) {
            m->ai_side = side;
            m->phase = REALMRUN_HOTSEAT_PHASE_AI;
        }
    }
    if ((m->session_attached || prev_phase != REALMRUN_HOTSEAT_PHASE_NONE) &&
        realmrun_seats_human_count(m) >= 1 &&
        realmrun_seats_alive_human_count(m) < 1) {
        enter_defeat(m);
    }
    return REALMRUN_OK;
}

realmrun_err realmrun_seats_set_unused(realmrun_seats *m, int side)
{
    if (!m || !side_in_range(m, side)) return REALMRUN_E_INVALID;
    if (m->defeat || m->phase == REALMRUN_HOTSEAT_PHASE_DEFEAT)
        return REALMRUN_E_INVALID;
    if (m->phase == REALMRUN_HOTSEAT_PHASE_AI && side == m->ai_side)
        return REALMRUN_E_INVALID;
    realmrun_side *s = &m->sides[side];
    if (!s->allow_unused) return REALMRUN_E_INVALID;
    if (m->session_attached && s->type != REALMRUN_SIDE_UNUSED)
        return REALMRUN_E_INVALID;
    realmrun_hotseat_phase prev_phase = m->phase;
    clear_seat_fields(s);
    s->type = REALMRUN_SIDE_UNUSED;
    if (m->active == side) (void)seats_activate_internal(m, -1);
    if (m->ai_side == side) m->ai_side = -1;
    if ((m->session_attached || prev_phase != REALMRUN_HOTSEAT_PHASE_NONE) &&
        realmrun_seats_human_count(m) >= 1 &&
        realmrun_seats_alive_human_count(m) < 1) {
        enter_defeat(m);
    }
    return REALMRUN_OK;
}

realmrun_err realmrun_seats_bind(realmrun_seats *m, int side, realmrun_device_kind kind,
                                 realmrun_instance_id instance,
                                 const char *guid, const char *serial)
{
    if (!side_in_range(m, side)) return REALMRUN_E_INVALID;
    realmrun_side *s = &m->sides[side];
    if (!is_human(s) || s->eliminated) return REALMRUN_E_INVALID;
    if (kind == REALMRUN_DEV_KMT) {
        s->dev_kind = REALMRUN_DEV_KMT;
        s->instance = REALMRUN_INSTANCE_KMT;
        s->guid[0] = '\0';
        s->serial[0] = '\0';
        s->state = REALMRUN_SEAT_READY;
        return REALMRUN_OK;
    }
    if (kind == REALMRUN_DEV_CONTROLLER) {
        if (instance < 0) return REALMRUN_E_INVALID;
        if (!m->hotseat_mode) {
            /* one device per seat: steal it from any other seat that holds it */
            int other = side_by_instance(m, instance);
            if (other >= 0 && other != side) {
                m->sides[other].instance = REALMRUN_INSTANCE_NONE;
                m->sides[other].state = (other == m->active)
                                            ? REALMRUN_SEAT_PAUSED
                                            : REALMRUN_SEAT_FLAGGED;
            }
        }
        s->dev_kind = REALMRUN_DEV_CONTROLLER;
        s->instance = instance;
        copy_str(s->guid, sizeof(s->guid), guid);
        copy_str(s->serial, sizeof(s->serial), serial);
        s->state = REALMRUN_SEAT_READY;
        return REALMRUN_OK;
    }
    return REALMRUN_E_INVALID;
}

realmrun_err realmrun_seats_claim(realmrun_seats *m, realmrun_instance_id instance,
                                  int *out_side)
{
    if (out_side) *out_side = -1;
    if (!m) return REALMRUN_E_INVALID;
    if (m->defeat || m->phase == REALMRUN_HOTSEAT_PHASE_DEFEAT)
        return REALMRUN_E_INVALID;
    realmrun_pad *p = find_pad(m, instance);
    if (!p) return REALMRUN_E_NOT_FOUND;              /* no such connected pad */
    if (!pad_is_unclaimed(m, instance)) return REALMRUN_E_INVALID;  /* already bound */
    if (realmrun_seats_human_count(m) >= realmrun_seats_human_limit(m))
        return REALMRUN_E_INVALID;
    for (int i = 0; i < m->side_count; i++) {         /* lowest free AI/playable side */
        if (m->session_attached && i == 0) continue;
        if (m->phase == REALMRUN_HOTSEAT_PHASE_AI && i == m->ai_side) continue;
        realmrun_side *s = &m->sides[i];
        if (s->type != REALMRUN_SIDE_AI || s->eliminated) continue;
        int player = next_free_player(m);
        if (player < 1) return REALMRUN_E_INVALID;
        clear_seat_fields(s);
        s->type = REALMRUN_SIDE_HUMAN;
        s->player = player;
        bind_controller(s, p);
        if (m->ai_side == i) m->ai_side = -1;
        if (out_side) *out_side = i;
        return REALMRUN_OK;
    }
    return REALMRUN_E_INVALID;                         /* no free side */
}

realmrun_err realmrun_seats_claim_side(realmrun_seats *m, realmrun_instance_id instance,
                                       int side)
{
    if (!side_in_range(m, side)) return REALMRUN_E_INVALID;
    realmrun_pad *p = find_pad(m, instance);
    if (!p) return REALMRUN_E_NOT_FOUND;
    if (!pad_is_unclaimed(m, instance)) return REALMRUN_E_INVALID;
    realmrun_side *s = &m->sides[side];
    if (!is_human(s) || s->eliminated) return REALMRUN_E_INVALID;
    bind_controller(s, p);
    return REALMRUN_OK;
}

realmrun_err realmrun_seats_rename(realmrun_seats *m, int side, const char *player_name)
{
    if (!side_in_range(m, side)) return REALMRUN_E_INVALID;
    realmrun_side *s = &m->sides[side];
    if (!is_human(s)) return REALMRUN_E_INVALID;
    copy_str(s->player_name, sizeof(s->player_name), player_name);
    return REALMRUN_OK;
}

realmrun_err realmrun_seats_reorder(realmrun_seats *m, int side_a, int side_b)
{
    if (!side_in_range(m, side_a) || !side_in_range(m, side_b)) return REALMRUN_E_INVALID;
    realmrun_side *a = &m->sides[side_a], *b = &m->sides[side_b];
    if (!is_human(a) || !is_human(b)) return REALMRUN_E_INVALID;
    int t = a->player;
    a->player = b->player;
    b->player = t;
    return REALMRUN_OK;
}

/* --- turn-bound routing ----------------------------------------------- */

void realmrun_seats_set_inactive_mode(realmrun_seats *m, realmrun_inactive_mode mode)
{
    m->inactive_mode = mode;
}

static realmrun_err seats_activate_internal(realmrun_seats *m, int side)
{
    if (!m) return REALMRUN_E_INVALID;
    if (side == -1) {
        if (m->active >= 0 && m->sides[m->active].state == REALMRUN_SEAT_PAUSED)
            m->sides[m->active].state = REALMRUN_SEAT_FLAGGED;
        m->active = -1;
        m->banner_up = 0;
        m->modals_up = 0;
        m->sprites_hidden = 0;
        m->stack_palette_hidden = 0;
        if (m->phase == REALMRUN_HOTSEAT_PHASE_BANNER ||
            m->phase == REALMRUN_HOTSEAT_PHASE_MODALS ||
            m->phase == REALMRUN_HOTSEAT_PHASE_PLAYING) {
            m->phase = REALMRUN_HOTSEAT_PHASE_NONE;
        }
        return REALMRUN_OK;
    }
    if (!side_in_range(m, side)) return REALMRUN_E_INVALID;
    if (!is_human(&m->sides[side]) || m->sides[side].eliminated)
        return REALMRUN_E_INVALID;
    if (m->active >= 0 && m->active != side &&
        m->sides[m->active].state == REALMRUN_SEAT_PAUSED) {
        m->sides[m->active].state = REALMRUN_SEAT_FLAGGED;
    }
    m->active = side;
    m->ai_side = -1;
    if (m->sides[side].state == REALMRUN_SEAT_FLAGGED)
        m->sides[side].state = REALMRUN_SEAT_PAUSED;
    if (m->phase == REALMRUN_HOTSEAT_PHASE_NONE ||
        m->phase == REALMRUN_HOTSEAT_PHASE_AI ||
        m->phase == REALMRUN_HOTSEAT_PHASE_DEFEAT) {
        m->defeat = 0;
        m->phase = REALMRUN_HOTSEAT_PHASE_PLAYING;
        m->banner_up = 0;
        m->modals_up = 0;
        m->sprites_hidden = 0;
        m->stack_palette_hidden = 0;
    }
    return REALMRUN_OK;
}

realmrun_err realmrun_seats_activate(realmrun_seats *m, int side)
{
    if (!m) return REALMRUN_E_INVALID;
    if ((m->defeat || m->phase == REALMRUN_HOTSEAT_PHASE_DEFEAT) && side != -1)
        return REALMRUN_E_INVALID;
    if (m->session_attached && side != m->active)
        return REALMRUN_E_INVALID;
    return seats_activate_internal(m, side);
}

int realmrun_seats_active(const realmrun_seats *m) { return m->active; }

int realmrun_seats_is_paused(const realmrun_seats *m)
{
    return m->active >= 0 && m->sides[m->active].state == REALMRUN_SEAT_PAUSED;
}

realmrun_route realmrun_seats_route(const realmrun_seats *m, const realmrun_input_event *ev,
                                    int *out_side)
{
    if (out_side) *out_side = -1;

    if (ev->kind == REALMRUN_DEV_KMT) {
        /* Shared class always acts for the active seat; this is also the
         * lock-out guard path that reaches the pause prompt / setup UI. */
        if (out_side) *out_side = m->active;
        return REALMRUN_ROUTE_ACTIVE;
    }

    if (ev->kind == REALMRUN_DEV_CONTROLLER) {
        if (realmrun_seats_is_paused(m))
            return ev->is_button_press ? REALMRUN_ROUTE_CLAIM : REALMRUN_ROUTE_IGNORE;
        if (m->active >= 0 && is_human(&m->sides[m->active]) &&
            m->sides[m->active].dev_kind == REALMRUN_DEV_CONTROLLER &&
            m->sides[m->active].instance == ev->instance) {
            if (out_side) *out_side = m->active;
            return REALMRUN_ROUTE_ACTIVE;
        }
        int side = side_by_instance(m, ev->instance);
        if (side < 0)                                /* unclaimed / unknown pad */
            return ev->is_button_press ? REALMRUN_ROUTE_CLAIM : REALMRUN_ROUTE_IGNORE;
        if (side == m->active) {
            if (out_side) *out_side = side;
            return REALMRUN_ROUTE_ACTIVE;
        }
        if (m->inactive_mode == REALMRUN_INACTIVE_READONLY) {
            if (out_side) *out_side = side;
            return REALMRUN_ROUTE_READONLY;
        }
        return REALMRUN_ROUTE_IGNORE;                /* foreign-seat input dropped */
    }

    return REALMRUN_ROUTE_IGNORE;
}

/* --- "same as last game" serialiser (own key=value, no TOML lib) ------- */

static const char *side_type_word(realmrun_side_type t)
{
    switch (t) {
        case REALMRUN_SIDE_HUMAN:  return "human";
        case REALMRUN_SIDE_AI:     return "ai";
        default:                   return "unused";
    }
}

static const char *dev_word(realmrun_device_kind k)
{
    return k == REALMRUN_DEV_CONTROLLER ? "controller" : "kmt";
}

realmrun_err realmrun_seats_serialize(const realmrun_seats *m, char *buf, size_t cap,
                                      size_t *out_len)
{
    if (out_len) *out_len = 0;
    if (!buf || cap == 0) return REALMRUN_E_OVERRUN;

    size_t n = 0;
    int w;
    /* macro-free bounded append via snprintf into the remaining tail */
#define APPEND(...)                                                       \
    do {                                                                  \
        w = snprintf(buf + n, cap - n, __VA_ARGS__);                      \
        if (w < 0 || (size_t)w >= cap - n) return REALMRUN_E_OVERRUN;     \
        n += (size_t)w;                                                   \
    } while (0)

    APPEND("# realmrun last-setup\n");
    APPEND("version=1\n");
    APPEND("sides=%d\n", m->side_count);
    APPEND("inactive_mode=%s\n", m->inactive_mode == REALMRUN_INACTIVE_READONLY
                                     ? "readonly" : "ignore");

    for (int i = 0; i < m->side_count; i++) {
        const realmrun_side *s = &m->sides[i];
        APPEND("s%d.type=%s\n", i, side_type_word(s->type));
        APPEND("s%d.name=%s\n", i, s->name);
        APPEND("s%d.colour=%d\n", i, s->colour);
        APPEND("s%d.unused=%d\n", i, s->allow_unused);
        if (s->type == REALMRUN_SIDE_AI)
            APPEND("s%d.ai=%d\n", i, (int)s->ai_level);
        if (s->type == REALMRUN_SIDE_HUMAN) {
            APPEND("s%d.player=%d\n", i, s->player);
            APPEND("s%d.pname=%s\n", i, s->player_name);
            APPEND("s%d.dev=%s\n", i, dev_word(s->dev_kind));
            APPEND("s%d.guid=%s\n", i, s->guid);
            APPEND("s%d.serial=%s\n", i, s->serial);
            APPEND("s%d.layout=%s\n", i, s->layout);
        }
    }
#undef APPEND
    if (out_len) *out_len = n;
    return REALMRUN_OK;
}

/* Split "key=value"; returns value start (after '='), or NULL. Trims trailing
 * CR so CRLF files parse. Mutates `line`. */
static char *split_kv(char *line, char **out_key)
{
    char *eq = strchr(line, '=');
    if (!eq) return NULL;
    *eq = '\0';
    *out_key = line;
    char *val = eq + 1;
    size_t len = strlen(val);
    while (len && (val[len - 1] == '\r' || val[len - 1] == '\n')) val[--len] = '\0';
    return val;
}

/* Parse "sN.field"; returns field pointer and sets *out_idx, or NULL. */
static const char *side_field(const char *key, int *out_idx)
{
    if (key[0] != 's') return NULL;
    const char *p = key + 1;
    if (!isdigit((unsigned char)*p)) return NULL;
    int idx = 0;
    while (isdigit((unsigned char)*p)) {
        if (idx > 1000) return NULL;          /* far beyond SIDES_MAX; avoid overflow */
        idx = idx * 10 + (*p - '0');
        p++;
    }
    if (*p != '.') return NULL;
    *out_idx = idx;
    return p + 1;
}

realmrun_err realmrun_seats_deserialize(const char *text, size_t len, realmrun_seats *out)
{
    if (!text) return REALMRUN_E_INVALID;

    /* Work on a NUL-terminated mutable copy so we can tokenise in place. */
    char *copy = malloc(len + 1);
    if (!copy) return REALMRUN_E_NOMEM;
    memcpy(copy, text, len);
    copy[len] = '\0';

    realmrun_err rc = REALMRUN_E_INVALID;
    int have_sides = 0;
    int version = 0;
    realmrun_seats m;
    realmrun_seats_init(&m, 1);   /* placeholder until "sides=" is seen */

    char *save = NULL;
    for (char *line = strtok_r(copy, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        while (*line == ' ' || *line == '\t') line++;
        if (*line == '\0' || *line == '#' || *line == '\r') continue;
        char *key;
        char *val = split_kv(line, &key);
        if (!val) goto done;

        if (strcmp(key, "version") == 0) { version = atoi(val); continue; }
        if (strcmp(key, "sides") == 0) {
            int sc = atoi(val);
            if (sc < 1 || sc > REALMRUN_SIDES_MAX) goto done;
            realmrun_seats_init(&m, sc);
            have_sides = 1;
            continue;
        }
        if (strcmp(key, "inactive_mode") == 0) {
            m.inactive_mode = (strcmp(val, "readonly") == 0)
                                  ? REALMRUN_INACTIVE_READONLY : REALMRUN_INACTIVE_IGNORE;
            continue;
        }

        int idx;
        const char *field = side_field(key, &idx);
        if (!field) continue;                 /* unknown top-level key: ignore */
        if (!have_sides || idx < 0 || idx >= m.side_count) goto done;
        realmrun_side *s = &m.sides[idx];

        if (strcmp(field, "type") == 0) {
            if (strcmp(val, "human") == 0) {
                s->type = REALMRUN_SIDE_HUMAN;
                /* default device; overridden by dev/guid/serial below */
                s->dev_kind = REALMRUN_DEV_KMT;
                s->instance = REALMRUN_INSTANCE_KMT;
                s->state = REALMRUN_SEAT_READY;
            } else if (strcmp(val, "ai") == 0) {
                s->type = REALMRUN_SIDE_AI;
            } else if (strcmp(val, "unused") == 0) {
                s->type = REALMRUN_SIDE_UNUSED;
            } else goto done;
        } else if (strcmp(field, "name") == 0) {
            copy_str(s->name, sizeof(s->name), val);
        } else if (strcmp(field, "colour") == 0) {
            s->colour = atoi(val);
        } else if (strcmp(field, "unused") == 0) {
            s->allow_unused = atoi(val) ? 1 : 0;
        } else if (strcmp(field, "ai") == 0) {
            realmrun_ai_level l = (realmrun_ai_level)atoi(val);
            s->ai_level = ai_level_valid(l) ? l : REALMRUN_AI_KNIGHT;
        } else if (strcmp(field, "player") == 0) {
            s->player = atoi(val);
        } else if (strcmp(field, "pname") == 0) {
            copy_str(s->player_name, sizeof(s->player_name), val);
        } else if (strcmp(field, "dev") == 0) {
            if (strcmp(val, "controller") == 0) {
                s->dev_kind = REALMRUN_DEV_CONTROLLER;
                /* disconnected until the matching pad is re-added */
                s->instance = REALMRUN_INSTANCE_NONE;
                s->state = REALMRUN_SEAT_FLAGGED;
            } else {
                s->dev_kind = REALMRUN_DEV_KMT;
                s->instance = REALMRUN_INSTANCE_KMT;
                s->state = REALMRUN_SEAT_READY;
            }
        } else if (strcmp(field, "guid") == 0) {
            copy_str(s->guid, sizeof(s->guid), val);
        } else if (strcmp(field, "serial") == 0) {
            copy_str(s->serial, sizeof(s->serial), val);
        } else if (strcmp(field, "layout") == 0) {
            copy_str(s->layout, sizeof(s->layout), val);
        }
        /* unknown side field: ignore for forward compatibility */
    }

    if (!have_sides || version != 1) goto done;

    {
        int seen_player[REALMRUN_SIDES_MAX + 1] = {0};
        int human_count = 0;
        for (int i = 0; i < m.side_count; i++) {
            realmrun_side *s = &m.sides[i];
            if (is_human(s)) {
                if (s->player < 1 || s->player > REALMRUN_SIDES_MAX ||
                    seen_player[s->player])
                    goto done;
                seen_player[s->player] = 1;
                human_count++;
                if (s->player > REALMRUN_SEATS_MAX ||
                    human_count > REALMRUN_SEATS_MAX)
                    m.hotseat_mode = 1;
            } else {
                clear_seat_fields(s);
            }
        }
    }

    *out = m;
    rc = REALMRUN_OK;

done:
    free(copy);
    return rc;
}

realmrun_err realmrun_seats_save_file(const realmrun_seats *m, const char *path)
{
    char buf[REALMRUN_SEATS_SERIAL_CAP];
    size_t n = 0;
    realmrun_err e = realmrun_seats_serialize(m, buf, sizeof(buf), &n);
    if (e != REALMRUN_OK) return e;
    FILE *f = fopen(path, "wb");
    if (!f) return REALMRUN_E_IO;
    size_t wrote = fwrite(buf, 1, n, f);
    int cerr = fclose(f);
    if (wrote != n || cerr != 0) return REALMRUN_E_IO;
    return REALMRUN_OK;
}

realmrun_err realmrun_seats_load_file(const char *path, realmrun_seats *out)
{
    FILE *f = fopen(path, "rb");
    if (!f) return REALMRUN_E_NOT_FOUND;
    char buf[REALMRUN_SEATS_SERIAL_CAP];
    size_t n = fread(buf, 1, sizeof(buf), f);
    int eof = feof(f);
    fclose(f);
    if (!eof) return REALMRUN_E_OVERRUN;       /* larger than any valid last-setup */
    return realmrun_seats_deserialize(buf, n, out);
}

/* --- hotseat setup (2..8 human sides), turn-loop & save (T-M4-06) ----- */

void realmrun_seats_set_hotseat(realmrun_seats *m, int enabled)
{
    if (!m) return;
    if (!enabled) {
        int humans = 0;
        for (int i = 0; i < m->side_count; i++) {
            if (is_human(&m->sides[i])) {
                humans++;
                if (m->sides[i].player > REALMRUN_SEATS_MAX ||
                    humans > REALMRUN_SEATS_MAX)
                    return;
            }
        }
    }
    m->hotseat_mode = enabled ? 1 : 0;
}

realmrun_err realmrun_seats_assign_human(realmrun_seats *m, int side,
                                         const char *name, int colour,
                                         realmrun_instance_id controller_instance)
{
    if (!m || !side_in_range(m, side)) return REALMRUN_E_INVALID;
    if (m->defeat || m->phase == REALMRUN_HOTSEAT_PHASE_DEFEAT)
        return REALMRUN_E_INVALID;
    if (m->phase == REALMRUN_HOTSEAT_PHASE_AI && side == m->ai_side)
        return REALMRUN_E_INVALID;
    realmrun_side *s = &m->sides[side];
    if (m->session_attached &&
        (side == 0 || s->type == REALMRUN_SIDE_UNUSED || s->eliminated))
        return REALMRUN_E_INVALID;
    int saved_hotseat = m->hotseat_mode;
    m->hotseat_mode = 1;
    int new_player = is_human(s) ? s->player : next_free_player(m);
    if (new_player < 1 || new_player > REALMRUN_SIDES_MAX) {
        m->hotseat_mode = saved_hotseat;
        return REALMRUN_E_INVALID;
    }

    realmrun_pad *p = NULL;
    if (controller_instance >= 0) {
        p = find_pad(m, controller_instance);
        if (!p) {
            realmrun_err e = realmrun_seats_pad_added(m, controller_instance, "", "", NULL);
            if (e != REALMRUN_OK) {
                m->hotseat_mode = saved_hotseat;
                return e;
            }
            p = find_pad(m, controller_instance);
        }
    }

    if (!is_human(s)) {
        clear_seat_fields(s);
        s->type = REALMRUN_SIDE_HUMAN;
        s->player = new_player;
    }
    s->eliminated = 0;
    if (colour >= 0)
        s->colour = colour;
    if (name && name[0]) {
        copy_str(s->name, sizeof(s->name), name);
        copy_str(s->player_name, sizeof(s->player_name), name);
    } else if (s->player_name[0] == '\0' && s->name[0] != '\0') {
        copy_str(s->player_name, sizeof(s->player_name), s->name);
    }

    if (controller_instance >= 0) {
        return realmrun_seats_bind(m, side, REALMRUN_DEV_CONTROLLER,
                                   controller_instance,
                                   p ? p->guid : "", p ? p->serial : "");
    }
    return realmrun_seats_bind(m, side, REALMRUN_DEV_KMT,
                               REALMRUN_INSTANCE_KMT, "", "");
}

static void fill_seat_entry(const realmrun_side *s, int side, realmrun_seat_entry *out)
{
    memset(out, 0, sizeof(*out));
    out->seat = s->player;
    out->side = side;
    out->colour = s->colour;
    out->instance = s->instance;
    out->dev_kind = s->dev_kind;
    out->state = s->state;
    out->eliminated = s->eliminated;
    out->capital_x = s->capital_x;
    out->capital_y = s->capital_y;
    const char *nm = s->player_name[0] ? s->player_name : s->name;
    copy_str(out->name, sizeof(out->name), nm);
}

int realmrun_seats_table(const realmrun_seats *m, realmrun_seat_entry *out,
                         int max_entries)
{
    if (!m) return 0;
    int total = 0;
    for (int i = 0; i < m->side_count; i++) {
        const realmrun_side *s = &m->sides[i];
        if (!is_human(s)) continue;
        if (out && total < max_entries)
            fill_seat_entry(s, i, &out[total]);
        total++;
    }
    return total;
}

realmrun_err realmrun_seats_get_seat(const realmrun_seats *m, int side,
                                     realmrun_seat_entry *out)
{
    if (!m || !out || !side_in_range(m, side)) return REALMRUN_E_INVALID;
    const realmrun_side *s = &m->sides[side];
    if (!is_human(s)) return REALMRUN_E_INVALID;
    fill_seat_entry(s, side, out);
    return REALMRUN_OK;
}

int realmrun_seats_alive_human_count(const realmrun_seats *m)
{
    if (!m) return 0;
    int n = 0;
    for (int i = 0; i < m->side_count; i++) {
        const realmrun_side *s = &m->sides[i];
        if (is_human(s) && !s->eliminated)
            n++;
    }
    return n;
}

realmrun_err realmrun_seats_set_capital(realmrun_seats *m, int side,
                                        uint16_t x, uint16_t y)
{
    if (!m || !side_in_range(m, side)) return REALMRUN_E_INVALID;
    m->sides[side].capital_x = x;
    m->sides[side].capital_y = y;
    m->sides[side].has_capital = 1;
    return REALMRUN_OK;
}

realmrun_err realmrun_seats_get_capital(const realmrun_seats *m, int side,
                                        uint16_t *out_x, uint16_t *out_y)
{
    if (!m || !side_in_range(m, side)) return REALMRUN_E_INVALID;
    if (out_x) *out_x = m->sides[side].capital_x;
    if (out_y) *out_y = m->sides[side].capital_y;
    return REALMRUN_OK;
}

static void enter_defeat(realmrun_seats *m)
{
    (void)seats_activate_internal(m, -1);
    m->ai_side = -1;
    if (m->turn < 1)
        m->turn = 1;
    m->phase = REALMRUN_HOTSEAT_PHASE_DEFEAT;
    m->defeat = 1;
    m->banner_up = 0;
    m->modals_up = 0;
    m->sprites_hidden = 0;
    m->stack_palette_hidden = 0;
}

realmrun_err realmrun_seats_begin_turn(realmrun_seats *m, int side)
{
    if (!m || !side_in_range(m, side) || m->defeat ||
        m->phase == REALMRUN_HOTSEAT_PHASE_DEFEAT)
        return REALMRUN_E_INVALID;
    if (m->session_attached && side != m->active && side != m->ai_side)
        return REALMRUN_E_INVALID;
    if (realmrun_seats_human_count(m) >= 1 &&
        realmrun_seats_alive_human_count(m) < 1)
        return REALMRUN_E_INVALID;
    const realmrun_side *s = &m->sides[side];
    if (s->type == REALMRUN_SIDE_UNUSED || s->eliminated)
        return REALMRUN_E_INVALID;
    if (m->turn < 1)
        m->turn = 1;

    if (s->type == REALMRUN_SIDE_HUMAN) {
        realmrun_err e = seats_activate_internal(m, side);
        if (e != REALMRUN_OK) return e;
        m->camera_x = s->capital_x;
        m->camera_y = s->capital_y;
        m->phase = REALMRUN_HOTSEAT_PHASE_BANNER;
        m->banner_up = 1;
        m->modals_up = 0;
        m->sprites_hidden = 1;
        m->stack_palette_hidden = 1;
        return REALMRUN_OK;
    }

    (void)seats_activate_internal(m, -1);
    m->ai_side = side;
    m->phase = REALMRUN_HOTSEAT_PHASE_AI;
    m->banner_up = 0;
    m->modals_up = 0;
    m->sprites_hidden = 0;
    m->stack_palette_hidden = 0;
    return REALMRUN_OK;
}

realmrun_err realmrun_seats_start_game(realmrun_seats *m)
{
    if (!m || m->defeat || m->phase == REALMRUN_HOTSEAT_PHASE_DEFEAT ||
        m->session_attached || realmrun_seats_alive_human_count(m) < 1)
        return REALMRUN_E_INVALID;
    m->turn = 1;
    m->defeat = 0;
    m->ai_turns_advanced = 0;
    m->ai_side = -1;
    for (int i = 0; i < m->side_count; i++) {
        const realmrun_side *s = &m->sides[i];
        if (s->type == REALMRUN_SIDE_UNUSED || s->eliminated)
            continue;
        if (s->type == REALMRUN_SIDE_AI) {
            m->ai_turns_advanced++;
            continue;
        }
        return realmrun_seats_begin_turn(m, i);
    }
    return REALMRUN_E_INVALID;
}

realmrun_err realmrun_seats_advance_turn(realmrun_seats *m)
{
    if (!m || m->defeat || m->phase == REALMRUN_HOTSEAT_PHASE_DEFEAT ||
        m->session_attached || realmrun_seats_is_paused(m))
        return REALMRUN_E_INVALID;
    if (realmrun_seats_alive_human_count(m) < 1) {
        if (realmrun_seats_human_count(m) < 1)
            return REALMRUN_E_INVALID;
        enter_defeat(m);
        return REALMRUN_OK;
    }

    int cur = m->active;
    if (m->phase == REALMRUN_HOTSEAT_PHASE_AI) {
        cur = m->ai_side;
        if (!side_in_range(m, cur) ||
            m->sides[cur].type != REALMRUN_SIDE_AI) {
            cur = -1;
            for (int i = 0; i < m->side_count; i++) {
                if (m->sides[i].type == REALMRUN_SIDE_AI &&
                    !m->sides[i].eliminated) {
                    cur = i;
                    break;
                }
            }
        }
        if (cur < 0)
            return realmrun_seats_start_game(m);
        if (m->turn < 1)
            m->turn = 1;
        if (!m->sides[cur].eliminated)
            m->ai_turns_advanced++;
    } else if (m->phase == REALMRUN_HOTSEAT_PHASE_NONE || cur < 0) {
        return realmrun_seats_start_game(m);
    }

    for (int step = 1; step <= m->side_count; step++) {
        int next = (cur + step) % m->side_count;
        if (next == 0)
            m->turn++;
        const realmrun_side *s = &m->sides[next];
        if (s->type == REALMRUN_SIDE_UNUSED || s->eliminated)
            continue;
        if (s->type == REALMRUN_SIDE_AI) {
            m->ai_turns_advanced++;
            continue;
        }
        return realmrun_seats_begin_turn(m, next);
    }
    return REALMRUN_E_INVALID;
}

int realmrun_seats_confirm_banner(realmrun_seats *m)
{
    if (!m || !m->banner_up || m->phase != REALMRUN_HOTSEAT_PHASE_BANNER)
        return 0;
    if (realmrun_seats_is_paused(m))
        return 0;
    m->banner_up = 0;
    m->sprites_hidden = 0;
    m->stack_palette_hidden = 0;
    m->phase = REALMRUN_HOTSEAT_PHASE_MODALS;
    m->modals_up = 1;
    return 1;
}

int realmrun_seats_confirm_banner_event(realmrun_seats *m,
                                        const realmrun_input_event *ev)
{
    if (!m || !ev || !ev->is_button_press)
        return 0;
    if (realmrun_seats_is_paused(m))
        return 0;
    int side = -1;
    realmrun_route r = realmrun_seats_route(m, ev, &side);
    if (r != REALMRUN_ROUTE_ACTIVE || side != m->active)
        return 0;
    return realmrun_seats_confirm_banner(m);
}

int realmrun_seats_dismiss_modals(realmrun_seats *m)
{
    if (!m || !m->modals_up || m->phase != REALMRUN_HOTSEAT_PHASE_MODALS)
        return 0;
    if (realmrun_seats_is_paused(m))
        return 0;
    m->modals_up = 0;
    m->phase = REALMRUN_HOTSEAT_PHASE_PLAYING;
    return 1;
}

int realmrun_seats_confirm(realmrun_seats *m)
{
    if (!m) return 0;
    if (m->banner_up)
        return realmrun_seats_confirm_banner(m);
    if (m->modals_up)
        return realmrun_seats_dismiss_modals(m);
    return 0;
}

int realmrun_seats_banner_up(const realmrun_seats *m)
{
    return m ? m->banner_up : 0;
}

int realmrun_seats_modals_up(const realmrun_seats *m)
{
    return m ? m->modals_up : 0;
}

int realmrun_seats_sprites_hidden(const realmrun_seats *m)
{
    return m ? m->sprites_hidden : 0;
}

int realmrun_seats_stack_palette_hidden(const realmrun_seats *m)
{
    return m ? m->stack_palette_hidden : 0;
}

void realmrun_seats_camera_target(const realmrun_seats *m,
                                  uint16_t *out_x, uint16_t *out_y)
{
    if (out_x) *out_x = m ? m->camera_x : 0;
    if (out_y) *out_y = m ? m->camera_y : 0;
}

realmrun_err realmrun_seats_eliminate(realmrun_seats *m, int side)
{
    if (!m || !side_in_range(m, side)) return REALMRUN_E_INVALID;
    if (m->defeat || m->phase == REALMRUN_HOTSEAT_PHASE_DEFEAT ||
        m->session_attached)
        return REALMRUN_E_INVALID;
    realmrun_side *s = &m->sides[side];
    if (s->type == REALMRUN_SIDE_UNUSED || s->eliminated)
        return REALMRUN_E_INVALID;
    s->eliminated = 1;
    s->instance = REALMRUN_INSTANCE_NONE;
    s->state = REALMRUN_SEAT_READY;

    if (realmrun_seats_alive_human_count(m) < 1) {
        if (realmrun_seats_human_count(m) >= 1) {
            enter_defeat(m);
        } else if (m->phase == REALMRUN_HOTSEAT_PHASE_AI &&
                   m->ai_side == side) {
            int next_ai = -1;
            int wraps = 0;
            for (int step = 1; step <= m->side_count; step++) {
                int cand = (side + step) % m->side_count;
                if (cand == 0)
                    wraps++;
                if (m->sides[cand].type == REALMRUN_SIDE_AI &&
                    !m->sides[cand].eliminated) {
                    next_ai = cand;
                    break;
                }
            }
            if (next_ai >= 0) {
                if (m->turn < 1)
                    m->turn = 1;
                m->turn += wraps;
                m->ai_side = next_ai;
            } else {
                m->ai_side = -1;
                m->phase = REALMRUN_HOTSEAT_PHASE_NONE;
            }
        }
        return REALMRUN_OK;
    }
    if (m->active == side ||
        (m->phase == REALMRUN_HOTSEAT_PHASE_AI && m->ai_side == side))
        return realmrun_seats_advance_turn(m);
    return REALMRUN_OK;
}

realmrun_err realmrun_seats_resign(realmrun_seats *m, int side)
{
    if (!m || !side_in_range(m, side)) return REALMRUN_E_INVALID;
    if (!is_human(&m->sides[side]) || m->sides[side].eliminated)
        return REALMRUN_E_INVALID;
    return realmrun_seats_eliminate(m, side);
}

int realmrun_seats_is_defeated(const realmrun_seats *m)
{
    return m ? m->defeat : 0;
}

int realmrun_seats_pause_prompt_up(const realmrun_seats *m)
{
    return m ? realmrun_seats_is_paused(m) : 0;
}

realmrun_err realmrun_seats_claim_active(realmrun_seats *m,
                                         realmrun_instance_id instance)
{
    if (!m || instance < 0 || !realmrun_seats_is_paused(m))
        return REALMRUN_E_INVALID;
    realmrun_pad *p = find_pad(m, instance);
    if (!p) {
        realmrun_err e = realmrun_seats_pad_added(m, instance, "", "", NULL);
        if (e != REALMRUN_OK) return e;
        p = find_pad(m, instance);
        if (!p) return REALMRUN_E_OVERRUN;
    }
    return realmrun_seats_bind(m, m->active, REALMRUN_DEV_CONTROLLER,
                               instance, p->guid, p->serial);
}

/* --- binary save/load codec (RRST v1, no device ids) ------------------ */

#define SEATS_BIN_HDR_SIZE 20u
#define SEATS_BIN_SIDE_SIZE 112u

static const uint8_t SEATS_BIN_MAGIC[4] = { 'R', 'R', 'S', 'T' };

static void seats_put_u16le(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
}

static void seats_put_u32le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static uint16_t seats_get_u16le(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t seats_get_u32le(const uint8_t *p)
{
    return (uint32_t)p[0]
         | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16)
         | ((uint32_t)p[3] << 24);
}

static int seats_str_canonical(const uint8_t *p, size_t n)
{
    size_t i = 0;
    for (; i < n; i++) {
        if (p[i] == '\0')
            break;
        if (p[i] < 0x20u || p[i] == 0x7fu)
            return 0;
    }
    if (i == n)
        return 0;
    for (i++; i < n; i++) {
        if (p[i] != '\0')
            return 0;
    }
    return 1;
}

static int resolve_ai_side(const realmrun_seats *m)
{
    if (!m || m->phase != REALMRUN_HOTSEAT_PHASE_AI)
        return -1;
    if (side_in_range(m, m->ai_side) &&
        m->sides[m->ai_side].type == REALMRUN_SIDE_AI &&
        !m->sides[m->ai_side].eliminated) {
        return m->ai_side;
    }
    for (int i = 0; i < m->side_count; i++) {
        if (m->sides[i].type == REALMRUN_SIDE_AI && !m->sides[i].eliminated)
            return i;
    }
    return -1;
}

size_t realmrun_seats_save_size(const realmrun_seats *m)
{
    if (!m || m->side_count < 1 || m->side_count > REALMRUN_SIDES_MAX)
        return 0;
    if (m->turn < 0 || m->turn > 0xFFFF)
        return 0;
    return SEATS_BIN_HDR_SIZE + (size_t)m->side_count * SEATS_BIN_SIDE_SIZE;
}

size_t realmrun_seats_save(const realmrun_seats *m, uint8_t *buf, size_t cap)
{
    size_t need = realmrun_seats_save_size(m);
    if (need == 0 || !buf || cap < need)
        return 0;

    memset(buf, 0, need);
    memcpy(buf + 0, SEATS_BIN_MAGIC, 4);
    buf[4] = (uint8_t)REALMRUN_SEATS_SAVE_VERSION;
    buf[5] = (uint8_t)m->side_count;
    buf[6] = (uint8_t)(m->inactive_mode == REALMRUN_INACTIVE_READONLY ? 1 : 0);
    buf[7] = (uint8_t)(m->hotseat_mode ? 1 : 0);
    buf[8] = (uint8_t)(int8_t)m->active;
    buf[9] = (uint8_t)m->phase;
    seats_put_u16le(buf + 10, (uint16_t)m->turn);
    seats_put_u16le(buf + 12, m->camera_x);
    seats_put_u16le(buf + 14, m->camera_y);
    buf[16] = (uint8_t)(int8_t)resolve_ai_side(m);
    /* buf[17..19] = 0 (reserved) */

    for (int i = 0; i < m->side_count; i++) {
        const realmrun_side *s = &m->sides[i];
        uint8_t *rec = buf + SEATS_BIN_HDR_SIZE + (size_t)i * SEATS_BIN_SIDE_SIZE;
        rec[0] = (uint8_t)s->type;
        rec[1] = (uint8_t)s->ai_level;
        rec[2] = (uint8_t)(s->allow_unused ? 1 : 0);
        rec[3] = (uint8_t)(s->eliminated ? 1 : 0);
        rec[4] = 0; /* reserved; device kind/ids are never stored in saves */
        rec[5] = (uint8_t)(s->has_capital ? 1 : 0);
        seats_put_u16le(rec + 6, (uint16_t)(s->player > 0 ? s->player : 0));
        seats_put_u32le(rec + 8, (uint32_t)s->colour);
        seats_put_u16le(rec + 12, s->capital_x);
        seats_put_u16le(rec + 14, s->capital_y);
        /* Device instance ids, GUIDs, and serials are intentionally NOT saved. */
        copy_str((char *)(rec + 16), REALMRUN_NAME_MAX, s->name);
        copy_str((char *)(rec + 48), REALMRUN_NAME_MAX, s->player_name);
        copy_str((char *)(rec + 80), REALMRUN_LAYOUT_MAX, s->layout);
    }
    return need;
}

realmrun_err realmrun_seats_load(const uint8_t *buf, size_t len, realmrun_seats *out)
{
    if (!buf || !out)
        return REALMRUN_E_INVALID;
    if (len < 4)
        return REALMRUN_E_TRUNCATED;
    if (memcmp(buf, SEATS_BIN_MAGIC, 4) != 0)
        return REALMRUN_E_INVALID;
    if (len < 5)
        return REALMRUN_E_TRUNCATED;
    if (buf[4] == 0)
        return REALMRUN_E_INVALID;
    if (buf[4] > REALMRUN_SEATS_SAVE_VERSION)
        return REALMRUN_E_UNSUPPORTED;
    if (len < SEATS_BIN_HDR_SIZE)
        return REALMRUN_E_TRUNCATED;

    int side_count = (int)buf[5];
    if (side_count < 1 || side_count > REALMRUN_SIDES_MAX)
        return REALMRUN_E_INVALID;
    size_t need = SEATS_BIN_HDR_SIZE + (size_t)side_count * SEATS_BIN_SIDE_SIZE;
    if (len < need)
        return REALMRUN_E_TRUNCATED;
    if (len > need)
        return REALMRUN_E_INVALID;

    uint8_t inactive_mode = buf[6];
    uint8_t hotseat_mode = buf[7];
    int active = (int)(int8_t)buf[8];
    uint8_t phase = buf[9];
    int ai_side = (int)(int8_t)buf[16];
    if (buf[17] != 0 || buf[18] != 0 || buf[19] != 0)
        return REALMRUN_E_INVALID;
    if (inactive_mode > 1 || hotseat_mode > 1)
        return REALMRUN_E_INVALID;
    if (active < -1 || active >= side_count)
        return REALMRUN_E_INVALID;
    if (ai_side < -1 || ai_side >= side_count)
        return REALMRUN_E_INVALID;
    if (phase > REALMRUN_HOTSEAT_PHASE_DEFEAT)
        return REALMRUN_E_INVALID;

    realmrun_seats m;
    realmrun_seats_init(&m, side_count);
    m.inactive_mode = inactive_mode ? REALMRUN_INACTIVE_READONLY : REALMRUN_INACTIVE_IGNORE;
    m.hotseat_mode = hotseat_mode ? 1 : 0;
    m.active = active;
    m.phase = (realmrun_hotseat_phase)phase;
    m.turn = (int)seats_get_u16le(buf + 10);
    m.camera_x = seats_get_u16le(buf + 12);
    m.camera_y = seats_get_u16le(buf + 14);
    m.banner_up = (m.phase == REALMRUN_HOTSEAT_PHASE_BANNER) ? 1 : 0;
    m.modals_up = (m.phase == REALMRUN_HOTSEAT_PHASE_MODALS) ? 1 : 0;
    m.defeat = (m.phase == REALMRUN_HOTSEAT_PHASE_DEFEAT) ? 1 : 0;
    m.sprites_hidden = m.banner_up;
    m.stack_palette_hidden = m.banner_up;

    int seen_player[REALMRUN_SIDES_MAX + 1] = {0};
    int human_count = 0;
    for (int i = 0; i < side_count; i++) {
        const uint8_t *rec = buf + SEATS_BIN_HDR_SIZE + (size_t)i * SEATS_BIN_SIDE_SIZE;
        uint8_t type = rec[0];
        uint8_t ai_level = rec[1];
        uint8_t allow_unused = rec[2];
        uint8_t eliminated = rec[3];
        uint8_t dev_kind = rec[4];
        uint8_t has_capital = rec[5];
        int player = (int)seats_get_u16le(rec + 6);
        int colour = (int)(int32_t)seats_get_u32le(rec + 8);
        uint16_t cap_x = seats_get_u16le(rec + 12);
        uint16_t cap_y = seats_get_u16le(rec + 14);

        if (type > REALMRUN_SIDE_AI)
            return REALMRUN_E_INVALID;
        if (!ai_level_valid((realmrun_ai_level)ai_level))
            return REALMRUN_E_INVALID;
        if (allow_unused > 1 || eliminated > 1 || has_capital > 1)
            return REALMRUN_E_INVALID;
        if (dev_kind != 0)
            return REALMRUN_E_INVALID;
        if (!seats_str_canonical(rec + 16, REALMRUN_NAME_MAX) ||
            !seats_str_canonical(rec + 48, REALMRUN_NAME_MAX) ||
            !seats_str_canonical(rec + 80, REALMRUN_LAYOUT_MAX))
            return REALMRUN_E_INVALID;

        realmrun_side *s = &m.sides[i];
        s->type = (realmrun_side_type)type;
        s->ai_level = (realmrun_ai_level)ai_level;
        s->allow_unused = allow_unused;
        s->eliminated = eliminated;
        s->has_capital = has_capital;
        s->colour = colour;
        s->capital_x = cap_x;
        s->capital_y = cap_y;
        copy_str(s->name, sizeof(s->name), (const char *)(rec + 16));
        copy_str(s->player_name, sizeof(s->player_name), (const char *)(rec + 48));
        copy_str(s->layout, sizeof(s->layout), (const char *)(rec + 80));
        s->guid[0] = '\0';
        s->serial[0] = '\0';

        if (s->type == REALMRUN_SIDE_HUMAN) {
            int max_p = m.hotseat_mode ? REALMRUN_SIDES_MAX : REALMRUN_SEATS_MAX;
            if (player < 1 || player > max_p || seen_player[player])
                return REALMRUN_E_INVALID;
            seen_player[player] = 1;
            human_count++;
            if (!m.hotseat_mode && human_count > REALMRUN_SEATS_MAX)
                return REALMRUN_E_INVALID;
            s->player = player;
            s->dev_kind = REALMRUN_DEV_KMT;
            s->instance = s->eliminated ? REALMRUN_INSTANCE_NONE
                                        : REALMRUN_INSTANCE_KMT;
            s->state = REALMRUN_SEAT_READY;
        } else {
            if (player != 0 || rec[48] != '\0' || rec[80] != '\0')
                return REALMRUN_E_INVALID;
            if (s->type == REALMRUN_SIDE_UNUSED && eliminated != 0)
                return REALMRUN_E_INVALID;
            clear_seat_fields(s);
            s->eliminated = eliminated;
        }
    }

    m.ai_side = ai_side;
    if (!realmrun_seats_invariants_ok(&m))
        return REALMRUN_E_INVALID;

    *out = m;
    return REALMRUN_OK;
}

int realmrun_seats_invariants_ok(const realmrun_seats *m)
{
    if (!m) return 0;
    if (m->side_count < 1 || m->side_count > REALMRUN_SIDES_MAX) return 0;
    if (m->inactive_mode != REALMRUN_INACTIVE_IGNORE &&
        m->inactive_mode != REALMRUN_INACTIVE_READONLY)
        return 0;
    if (m->hotseat_mode != 0 && m->hotseat_mode != 1) return 0;
    if (m->slot_indexed != 0 && m->slot_indexed != 1) return 0;
    if (m->setup_ai_levels != 0 && m->setup_ai_levels != 1) return 0;
    if (m->turn < 0 || m->turn > 0xFFFF) return 0;
    if (m->active < -1 || m->active >= m->side_count) return 0;
    if (m->ai_side < -1 || m->ai_side >= m->side_count) return 0;

    int seen_player[REALMRUN_SIDES_MAX + 1] = {0};
    int human_count = 0;
    int alive_human_count = 0;
    int max_p = m->hotseat_mode ? REALMRUN_SIDES_MAX : REALMRUN_SEATS_MAX;

    for (int i = 0; i < m->side_count; i++) {
        const realmrun_side *s = &m->sides[i];
        if (s->type != REALMRUN_SIDE_UNUSED &&
            s->type != REALMRUN_SIDE_HUMAN &&
            s->type != REALMRUN_SIDE_AI)
            return 0;
        if (!ai_level_valid(s->ai_level)) return 0;
        if ((s->allow_unused & ~1) != 0 ||
            (s->eliminated & ~1) != 0 ||
            (s->has_capital & ~1) != 0)
            return 0;

        if (s->type == REALMRUN_SIDE_UNUSED) {
            if (s->eliminated != 0 || s->player != 0 ||
                s->dev_kind != REALMRUN_DEV_NONE ||
                s->instance != REALMRUN_INSTANCE_NONE ||
                s->state != REALMRUN_SEAT_READY ||
                s->player_name[0] != '\0' || s->layout[0] != '\0')
                return 0;
        } else if (s->type == REALMRUN_SIDE_AI) {
            if (s->player != 0 ||
                s->dev_kind != REALMRUN_DEV_NONE ||
                s->instance != REALMRUN_INSTANCE_NONE ||
                s->state != REALMRUN_SEAT_READY ||
                s->player_name[0] != '\0' || s->layout[0] != '\0')
                return 0;
        } else {
            if (s->player < 1 || s->player > max_p || seen_player[s->player])
                return 0;
            seen_player[s->player] = 1;
            human_count++;
            if (human_count > max_p) return 0;
            if (s->dev_kind != REALMRUN_DEV_KMT &&
                s->dev_kind != REALMRUN_DEV_CONTROLLER)
                return 0;
            if (s->eliminated) {
                if (s->instance != REALMRUN_INSTANCE_NONE ||
                    s->state != REALMRUN_SEAT_READY)
                    return 0;
            } else {
                alive_human_count++;
                if (s->dev_kind == REALMRUN_DEV_KMT) {
                    if (s->instance != REALMRUN_INSTANCE_KMT ||
                        s->state != REALMRUN_SEAT_READY)
                        return 0;
                } else {
                    if (s->instance >= 0) {
                        if (s->state != REALMRUN_SEAT_READY) return 0;
                    } else if (s->instance == REALMRUN_INSTANCE_NONE) {
                        realmrun_seat_state want =
                            (i == m->active) ? REALMRUN_SEAT_PAUSED
                                             : REALMRUN_SEAT_FLAGGED;
                        if (s->state != want) return 0;
                    } else {
                        return 0;
                    }
                }
            }
        }
    }

    if (m->session_attached) {
        if (m->sides[0].type != REALMRUN_SIDE_UNUSED || m->sides[0].eliminated)
            return 0;
        if (m->phase == REALMRUN_HOTSEAT_PHASE_NONE && human_count > 0)
            return 0;
    }

    int want_defeat = (m->phase == REALMRUN_HOTSEAT_PHASE_DEFEAT) ? 1 : 0;
    int want_banner = (m->phase == REALMRUN_HOTSEAT_PHASE_BANNER) ? 1 : 0;
    int want_modals = (m->phase == REALMRUN_HOTSEAT_PHASE_MODALS) ? 1 : 0;
    if (m->defeat != want_defeat ||
        m->banner_up != want_banner ||
        m->modals_up != want_modals ||
        m->sprites_hidden != want_banner ||
        m->stack_palette_hidden != want_banner)
        return 0;

    switch (m->phase) {
        case REALMRUN_HOTSEAT_PHASE_BANNER:
        case REALMRUN_HOTSEAT_PHASE_MODALS:
        case REALMRUN_HOTSEAT_PHASE_PLAYING:
            if (m->active < 0 || m->ai_side != -1) return 0;
            if (m->sides[m->active].type != REALMRUN_SIDE_HUMAN ||
                m->sides[m->active].eliminated)
                return 0;
            break;
        case REALMRUN_HOTSEAT_PHASE_AI:
            if (m->active != -1 || m->ai_side < 0) return 0;
            if (m->sides[m->ai_side].type != REALMRUN_SIDE_AI ||
                m->sides[m->ai_side].eliminated)
                return 0;
            if (human_count >= 1 && alive_human_count < 1)
                return 0;
            break;
        case REALMRUN_HOTSEAT_PHASE_DEFEAT:
            if (m->active != -1 || m->ai_side != -1 || m->defeat != 1)
                return 0;
            if (human_count < 1 || alive_human_count != 0)
                return 0;
            break;
        case REALMRUN_HOTSEAT_PHASE_NONE:
            if (m->active != -1 || m->ai_side != -1 || m->defeat != 0)
                return 0;
            break;
        default:
            return 0;
    }

    return 1;
}

/* --- new-game seats from SIDES.DAT (T-M4-06 slice 2) ------------------ */

static int slot_control_valid(realmrun_slot_control c)
{
    return c >= REALMRUN_SLOT_OFF && c <= REALMRUN_SLOT_AI_WARLORD;
}

static int setup_level_source_valid(realmrun_setup_level_source src)
{
    return src == REALMRUN_SETUP_SRC_PROVISIONAL ||
           src == REALMRUN_SETUP_SRC_I16_216 ||
           src == REALMRUN_SETUP_SRC_U16_210;
}

static realmrun_ai_level slot_control_to_ai(realmrun_slot_control c)
{
    switch (c) {
        case REALMRUN_SLOT_AI_KNIGHT:  return REALMRUN_AI_KNIGHT;
        case REALMRUN_SLOT_AI_LORD:    return REALMRUN_AI_LORD;
        case REALMRUN_SLOT_AI_WARLORD: return REALMRUN_AI_WARLORD;
        default:                       return REALMRUN_AI_KNIGHT;
    }
}

int realmrun_slot_fixed_colour(int slot)
{
    if (slot < 0 || slot >= REALMRUN_SIDES_COUNT)
        return -1;
    return slot;
}

static realmrun_slot_control decode_initial_slot_control(
    const realmrun_side_record *rec,
    realmrun_setup_level_source source,
    int is_first_active)
{
    switch (source) {
        case REALMRUN_SETUP_SRC_I16_216:
            switch (rec->i16_216) {
                case -1: return REALMRUN_SLOT_HUMAN;
                case  0: return REALMRUN_SLOT_AI_KNIGHT;
                case  1: return REALMRUN_SLOT_AI_LORD;
                case  2: return REALMRUN_SLOT_AI_WARLORD;
                default: return REALMRUN_SETUP_PROVISIONAL_AI;
            }
        case REALMRUN_SETUP_SRC_U16_210:
            switch (rec->u16_210) {
                case 0u: return REALMRUN_SLOT_HUMAN;
                case 1u: return REALMRUN_SLOT_AI_KNIGHT;
                case 2u: return REALMRUN_SLOT_AI_LORD;
                case 3u: return REALMRUN_SLOT_AI_WARLORD;
                default: return REALMRUN_SETUP_PROVISIONAL_AI;
            }
        case REALMRUN_SETUP_SRC_PROVISIONAL:
        default:
            return is_first_active ? REALMRUN_SLOT_HUMAN
                                   : REALMRUN_SETUP_PROVISIONAL_AI;
    }
}

realmrun_err realmrun_newgame_setup_init(realmrun_newgame_setup *setup,
                                         const realmrun_sides *sides,
                                         realmrun_setup_level_source source)
{
    if (!setup || !sides || !sides->records || !setup_level_source_valid(source))
        return REALMRUN_E_INVALID;

    int active_count = realmrun_sides_active_count(sides);
    if (active_count < 2 || active_count > REALMRUN_SIDES_COUNT)
        return REALMRUN_E_INVALID;

    realmrun_newgame_setup tmp;
    memset(&tmp, 0, sizeof(tmp));
    tmp.level_source = source;

    int seen_active = 0;
    int humans = 0;
    for (int slot = 0; slot < REALMRUN_SIDES_COUNT; slot++) {
        realmrun_side_record rec;
        if (realmrun_sides_get(sides, slot, &rec) != REALMRUN_OK)
            return REALMRUN_E_INVALID;

        tmp.colour[slot] = slot;
        tmp.controller[slot] = REALMRUN_INSTANCE_KMT;
        copy_str(tmp.name[slot], sizeof(tmp.name[slot]), rec.name);
        tmp.player_name[slot][0] = '\0';

        if (!rec.active) {
            tmp.active[slot] = 0;
            tmp.control[slot] = REALMRUN_SLOT_OFF;
            continue;
        }

        tmp.active[slot] = 1;
        realmrun_slot_control ctrl =
            decode_initial_slot_control(&rec, source, seen_active == 0);
        seen_active++;
        if (ctrl == REALMRUN_SLOT_HUMAN) {
            if (humans >= REALMRUN_SEATS_MAX)
                ctrl = REALMRUN_SETUP_PROVISIONAL_AI;
            else
                humans++;
        }
        tmp.control[slot] = ctrl;
    }

    *setup = tmp;
    return REALMRUN_OK;
}

realmrun_err realmrun_newgame_setup_set_slot(realmrun_newgame_setup *setup,
                                             int slot,
                                             realmrun_slot_control control)
{
    if (!setup || slot < 0 || slot >= REALMRUN_SIDES_COUNT ||
        !slot_control_valid(control))
        return REALMRUN_E_INVALID;
    if (!setup->active[slot] && control != REALMRUN_SLOT_OFF)
        return REALMRUN_E_INVALID;
    setup->control[slot] = control;
    setup->colour[slot] = slot;
    return REALMRUN_OK;
}

realmrun_err realmrun_newgame_setup_cycle_slot(realmrun_newgame_setup *setup,
                                               int slot, int dir)
{
    if (!setup || slot < 0 || slot >= REALMRUN_SIDES_COUNT)
        return REALMRUN_E_INVALID;
    if (!setup->active[slot])
        return REALMRUN_E_INVALID;

    static const realmrun_slot_control cycle_order[5] = {
        REALMRUN_SLOT_HUMAN,
        REALMRUN_SLOT_AI_KNIGHT,
        REALMRUN_SLOT_AI_LORD,
        REALMRUN_SLOT_AI_WARLORD,
        REALMRUN_SLOT_OFF,
    };

    int idx = 0;
    for (int i = 0; i < 5; i++) {
        if (setup->control[slot] == cycle_order[i]) {
            idx = i;
            break;
        }
    }
    int next = (dir >= 0) ? ((idx + 1) % 5) : ((idx + 4) % 5);
    setup->control[slot] = cycle_order[next];
    setup->colour[slot] = slot;
    return REALMRUN_OK;
}

realmrun_err realmrun_newgame_setup_validate(const realmrun_newgame_setup *setup,
                                             const realmrun_sides *sides)
{
    if (!setup)
        return REALMRUN_E_INVALID;
    if (!setup_level_source_valid(setup->level_source))
        return REALMRUN_E_INVALID;

    if (sides) {
        if (!sides->records)
            return REALMRUN_E_INVALID;
        int scn_active = realmrun_sides_active_count(sides);
        if (scn_active < 2 || scn_active > REALMRUN_SIDES_COUNT)
            return REALMRUN_E_INVALID;
    } else {
        int active_slots = 0;
        for (int slot = 0; slot < REALMRUN_SIDES_COUNT; slot++) {
            if (setup->active[slot])
                active_slots++;
        }
        if (active_slots < 2)
            return REALMRUN_E_INVALID;
    }

    int humans = 0;
    int ai = 0;
    for (int slot = 0; slot < REALMRUN_SIDES_COUNT; slot++) {
        realmrun_slot_control c = setup->control[slot];
        if (!slot_control_valid(c))
            return REALMRUN_E_INVALID;
        if (setup->colour[slot] != slot)
            return REALMRUN_E_INVALID;
        if ((setup->active[slot] & ~1u) != 0)
            return REALMRUN_E_INVALID;
        if (setup->controller[slot] < REALMRUN_INSTANCE_KMT)
            return REALMRUN_E_INVALID;

        int slot_active = sides ? realmrun_sides_active(sides, slot)
                                : (int)setup->active[slot];
        if (sides && (int)setup->active[slot] != slot_active)
            return REALMRUN_E_INVALID;
        if ((!slot_active || !setup->active[slot]) && c != REALMRUN_SLOT_OFF)
            return REALMRUN_E_INVALID;

        if (c == REALMRUN_SLOT_HUMAN)
            humans++;
        else if (c != REALMRUN_SLOT_OFF)
            ai++;
    }

    if (humans + ai < 1)
        return REALMRUN_E_INVALID;
    if (humans > REALMRUN_SEATS_MAX)
        return REALMRUN_E_INVALID;

    return REALMRUN_OK;
}

realmrun_err realmrun_newgame_setup_apply_seats(const realmrun_newgame_setup *setup,
                                                const realmrun_sides *sides,
                                                realmrun_seats *out_seats,
                                                unsigned *out_ai_mask)
{
    if (!out_seats || out_seats->session_attached)
        return REALMRUN_E_INVALID;
    realmrun_err e = realmrun_newgame_setup_validate(setup, sides);
    if (e != REALMRUN_OK)
        return e;

    realmrun_seats m;
    realmrun_seats_init(&m, REALMRUN_SIDES_COUNT);
    for (int p = 0; p < REALMRUN_PADS_MAX; p++) {
        if (out_seats->pads[p].connected && out_seats->pads[p].instance >= 0) {
            (void)realmrun_seats_pad_added(&m,
                                           out_seats->pads[p].instance,
                                           out_seats->pads[p].guid,
                                           out_seats->pads[p].serial,
                                           NULL);
        }
    }

    unsigned ai_mask = 0;
    int next_player = 0;
    for (int slot = 0; slot < REALMRUN_SIDES_COUNT; slot++) {
        realmrun_side *sd = &m.sides[slot];
        char slot_name[REALMRUN_NAME_MAX];
        slot_name[0] = '\0';
        if (sides && sides->records) {
            realmrun_side_record rec;
            if (realmrun_sides_get(sides, slot, &rec) == REALMRUN_OK)
                copy_str(slot_name, sizeof(slot_name), rec.name);
        }
        if (slot_name[0] == '\0')
            copy_str(slot_name, sizeof(slot_name), setup->name[slot]);

        sd->colour = slot;
        sd->allow_unused = 1;
        sd->eliminated = 0;
        copy_str(sd->name, sizeof(sd->name), slot_name);

        realmrun_slot_control c = setup->control[slot];
        if (c == REALMRUN_SLOT_OFF) {
            clear_seat_fields(sd);
            sd->type = REALMRUN_SIDE_UNUSED;
        } else if (c == REALMRUN_SLOT_HUMAN) {
            clear_seat_fields(sd);
            sd->type = REALMRUN_SIDE_HUMAN;
            sd->player = ++next_player;
            const char *pname = setup->player_name[slot][0]
                                    ? setup->player_name[slot]
                                    : sd->name;
            copy_str(sd->player_name, sizeof(sd->player_name), pname);
            if (setup->controller[slot] >= 0) {
                m.hotseat_mode = 1;
                realmrun_pad *p = find_pad(&m, setup->controller[slot]);
                if (!p) {
                    if (realmrun_seats_pad_added(&m, setup->controller[slot],
                                                 "", "", NULL) != REALMRUN_OK)
                        return REALMRUN_E_OVERRUN;
                    p = find_pad(&m, setup->controller[slot]);
                }
                sd->dev_kind = REALMRUN_DEV_CONTROLLER;
                sd->instance = setup->controller[slot];
                copy_str(sd->guid, sizeof(sd->guid), p ? p->guid : "");
                copy_str(sd->serial, sizeof(sd->serial), p ? p->serial : "");
                sd->state = REALMRUN_SEAT_READY;
            } else {
                sd->dev_kind = REALMRUN_DEV_KMT;
                sd->instance = REALMRUN_INSTANCE_KMT;
                sd->guid[0] = '\0';
                sd->serial[0] = '\0';
                sd->state = REALMRUN_SEAT_READY;
            }
        } else {
            clear_seat_fields(sd);
            sd->type = REALMRUN_SIDE_AI;
            sd->ai_level = slot_control_to_ai(c);
            ai_mask |= (1u << (unsigned)slot);
        }
    }

    m.hotseat_mode = (next_player >= 2) ? 1 : 0;
    m.slot_indexed = 1;
    m.setup_ai_levels = 1;

    if (!realmrun_seats_invariants_ok(&m))
        return REALMRUN_E_INVALID;

    *out_seats = m;
    if (out_ai_mask)
        *out_ai_mask = ai_mask;
    return REALMRUN_OK;
}

static realmrun_slot_control ai_level_to_slot_control(realmrun_ai_level lvl)
{
    switch (lvl) {
        case REALMRUN_AI_LORD:    return REALMRUN_SLOT_AI_LORD;
        case REALMRUN_AI_WARLORD: return REALMRUN_SLOT_AI_WARLORD;
        case REALMRUN_AI_KNIGHT:
        default:                  return REALMRUN_SLOT_AI_KNIGHT;
    }
}

realmrun_err realmrun_newgame_setup_from_seats(const realmrun_seats *seats,
                                               const realmrun_sides *sides,
                                               realmrun_newgame_setup *out_setup)
{
    if (!seats || !out_setup)
        return REALMRUN_E_INVALID;

    realmrun_newgame_setup s;
    memset(&s, 0, sizeof(s));
    s.level_source = REALMRUN_SETUP_SRC_PROVISIONAL; /* interactive, not from disk */

    int side_count = seats->side_count;
    if (side_count <= 0 || side_count > REALMRUN_SIDES_COUNT)
        side_count = REALMRUN_SIDES_COUNT;

    for (int slot = 0; slot < REALMRUN_SIDES_COUNT; slot++) {
        s.colour[slot] = slot;
        int active = sides ? realmrun_sides_active(sides, slot) : 0;
        s.active[slot] = (uint8_t)(active ? 1 : 0);
        if (!active || slot >= side_count) {
            s.control[slot] = REALMRUN_SLOT_OFF;
            continue;
        }
        const realmrun_side *sd = &seats->sides[slot];
        copy_str(s.name[slot], sizeof(s.name[slot]), sd->name);
        switch (sd->type) {
        case REALMRUN_SIDE_HUMAN:
            s.control[slot] = REALMRUN_SLOT_HUMAN;
            copy_str(s.player_name[slot], sizeof(s.player_name[slot]),
                     sd->player_name);
            /* A disconnected pad (INSTANCE_NONE) degrades to the shared KMT
             * device; apply_seats re-binds the pad by GUID when present. */
            s.controller[slot] = (sd->instance == REALMRUN_INSTANCE_NONE)
                                     ? REALMRUN_INSTANCE_KMT
                                     : sd->instance;
            break;
        case REALMRUN_SIDE_AI:
            s.control[slot] = ai_level_to_slot_control(sd->ai_level);
            break;
        default:
            s.control[slot] = REALMRUN_SLOT_OFF;
            break;
        }
    }

    realmrun_err e = realmrun_newgame_setup_validate(&s, sides);
    if (e != REALMRUN_OK)
        return e;
    *out_setup = s;
    return REALMRUN_OK;
}
