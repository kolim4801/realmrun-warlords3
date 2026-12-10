/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "stack.h"
#include "movement.h"

#include <stdatomic.h>
#include <string.h>

static _Atomic uint64_t g_stack_gen_seq = 0u;

void realmrun_stack_pool_init(realmrun_stack_pool *p)
{
    if (!p) return;
    for (int i = 0; i < REALMRUN_STACK_POOL; i++)
        realmrun_stack_free(p, i);
}

int realmrun_stack_spawn(realmrun_stack_pool *p, int side,
                         unsigned x, unsigned y, int move_type)
{
    if (!p) return -1;
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        realmrun_stack *s = &p->stacks[i];
        if (s->used) continue;
        uint64_t gen = atomic_fetch_add_explicit(&g_stack_gen_seq, 1u, memory_order_relaxed) + 1u;
        if (gen == 0u)
            gen = atomic_fetch_add_explicit(&g_stack_gen_seq, 1u, memory_order_relaxed) + 1u;
        p->slot_gen[i] = gen;
        s->used = 1;
        s->side = side;
        s->x = (uint16_t)x;
        s->y = (uint16_t)y;
        s->move_type = move_type;
        s->count = 0;
        s->summoned = 0;
        s->ench_mask = 0u;
        memset(s->unit_move_types, 0, sizeof(s->unit_move_types));
        s->unit_move_types_valid = 0u;
        s->spent_zero_cap = 0u;
        s->defending = 0u;
        s->done_turn = 0u;
        return i;
    }
    return -1;
}

void realmrun_stack_free(realmrun_stack_pool *p, int idx)
{
    if (!p || idx < 0 || idx >= REALMRUN_STACK_POOL) return;
    p->slot_gen[idx] = 0u;
    p->stacks[idx].used = 0;
    p->stacks[idx].ench_mask = 0u;
    p->stacks[idx].unit_move_types_valid = 0u;
    p->stacks[idx].spent_zero_cap = 0u;
    p->stacks[idx].defending = 0u;
    p->stacks[idx].done_turn = 0u;
    memset(p->stacks[idx].unit_move_types, 0, sizeof(p->stacks[idx].unit_move_types));
}

realmrun_stack *realmrun_stack_at(realmrun_stack_pool *p, int idx)
{
    if (!p || idx < 0 || idx >= REALMRUN_STACK_POOL) return NULL;
    realmrun_stack *s = &p->stacks[idx];
    return s->used ? s : NULL;
}

const realmrun_stack *realmrun_stack_at_const(const realmrun_stack_pool *p, int idx)
{
    if (!p || idx < 0 || idx >= REALMRUN_STACK_POOL) return NULL;
    const realmrun_stack *s = &p->stacks[idx];
    return s->used ? s : NULL;
}

static void stack_recompute_move_type(realmrun_stack *s);

static uint8_t stack_valid_mask(int count)
{
    if (count <= 0) return 0u;
    if (count >= REALMRUN_STACK_MAX_UNITS) return 0xFFu;
    return (uint8_t)((1u << count) - 1u);
}

static int stack_slot_is_known(const realmrun_stack *s, int i)
{
    return (s->unit_move_types_valid & (uint8_t)(1u << i)) != 0u;
}

static uint8_t stack_unit_move_type(const realmrun_stack *s, int i)
{
    if (!s || i < 0 || i >= REALMRUN_STACK_MAX_UNITS) return REALMRUN_MOVE_LAND;
    if (stack_slot_is_known(s, i)) {
        return s->unit_move_types[i] < REALMRUN_MOVE_TYPE_COUNT
            ? s->unit_move_types[i] : (uint8_t)REALMRUN_MOVE_LAND;
    }
    if (s->move_type == REALMRUN_MOVE_NAVAL) return REALMRUN_MOVE_LAND;
    if (s->move_type == REALMRUN_MOVE_FLYING && (s->ench_mask & REALMRUN_ENCH_FLY) != 0u)
        return REALMRUN_MOVE_LAND;
    return (s->move_type >= REALMRUN_MOVE_LAND && s->move_type < REALMRUN_MOVE_TYPE_COUNT)
        ? (uint8_t)s->move_type : (uint8_t)REALMRUN_MOVE_LAND;
}

static void stack_materialize_move_types(realmrun_stack *s)
{
    if (!s || s->count <= 0) return;
    int n = s->count < REALMRUN_STACK_MAX_UNITS ? s->count : REALMRUN_STACK_MAX_UNITS;
    for (int i = 0; i < n; i++) {
        if (s->move_type == REALMRUN_MOVE_NAVAL && !stack_slot_is_known(s, i) &&
            s->units[i].kind < REALMRUN_STACK_HERO_KIND_BASE) continue;
        s->unit_move_types[i] = stack_unit_move_type(s, i);
        s->unit_move_types_valid |= (uint8_t)(1u << i);
    }
}

realmrun_err realmrun_stack_add_unit_typed(realmrun_stack *s,
                                          realmrun_unit unit, int move_type,
                                          int summoned)
{
    return realmrun_stack_add_unit_with_allowance(s, unit, move_type, summoned,
        unit.move_points > unit.move_max ? unit.move_points : unit.move_max);
}

realmrun_err realmrun_stack_add_unit_with_allowance(realmrun_stack *s,
                                                   realmrun_unit unit,
                                                   int move_type,
                                                   int summoned,
                                                   uint16_t turn_allowance)
{
    if (!s || s->count < 0 ||
        s->move_type < REALMRUN_MOVE_LAND || s->move_type >= REALMRUN_MOVE_TYPE_COUNT ||
        move_type < REALMRUN_MOVE_LAND || move_type >= REALMRUN_MOVE_TYPE_COUNT)
        return REALMRUN_E_INVALID;
    if (unit.kind >= REALMRUN_STACK_HERO_KIND_BASE && move_type == REALMRUN_MOVE_NAVAL)
        return REALMRUN_E_INVALID;
    if (s->count >= REALMRUN_STACK_MAX_UNITS) return REALMRUN_E_OVERRUN;
    if (s->move_type == REALMRUN_MOVE_NAVAL) {
        int sk = s->count ? realmrun_stack_naval_kind(s) : 1;
        if (sk != (move_type == REALMRUN_MOVE_NAVAL)) return REALMRUN_E_INVALID;
    } else if (move_type == REALMRUN_MOVE_NAVAL ||
               (s->count > 0 && realmrun_stack_naval_kind(s) != 0)) {
        return REALMRUN_E_INVALID;
    }
    stack_materialize_move_types(s);
    s->unit_move_types[s->count] = (uint8_t)move_type;
    s->unit_move_types_valid |= (uint8_t)(1u << s->count);
    uint16_t eff_max = turn_allowance;
    uint16_t eff_cap = realmrun_ench_apply_move(eff_max, s->ench_mask);
    int spent_to_zero = (eff_cap == 0u && eff_max > 0u && unit.move_points < eff_max);
    if (unit.move_points > 0u) {
        if (eff_cap > eff_max) {
            uint32_t boosted = (uint32_t)unit.move_points + (uint32_t)(eff_cap - eff_max);
            unit.move_points = boosted > eff_cap ? eff_cap : (uint16_t)boosted;
        } else if (eff_max > eff_cap) {
            unsigned drop = (unsigned)(eff_max - eff_cap);
            unit.move_points = unit.move_points > drop
                ? (uint16_t)(unit.move_points - drop) : 0u;
        }
        if (unit.move_points > eff_cap) unit.move_points = eff_cap;
    }
    uint8_t bit = (uint8_t)(1u << s->count);
    if (spent_to_zero) s->spent_zero_cap |= bit;
    else s->spent_zero_cap &= (uint8_t)~bit;
    s->units[s->count++] = unit;
    /* Central provenance enforcement (stack.h invariant): a regular unit
     * joining clears the mark, so Banish can never delete ordinary units
     * or heroes regardless of the insertion path. */
    if (unit.kind >= REALMRUN_STACK_HERO_KIND_BASE) summoned = 0;
    s->summoned = s->summoned && summoned;
    stack_recompute_move_type(s);
    return REALMRUN_OK;
}

realmrun_err realmrun_stack_add_unit_marked(realmrun_stack *s,
                                            realmrun_unit unit, int summoned)
{
    if (!s || s->count < 0) return REALMRUN_E_INVALID;
    if (s->count >= REALMRUN_STACK_MAX_UNITS) return REALMRUN_E_OVERRUN;
    int innate_mt = s->move_type;
    if (innate_mt == REALMRUN_MOVE_NAVAL && s->count > 0) {
        int sk = realmrun_stack_naval_kind(s);
        if (sk < 0) return REALMRUN_E_INVALID;
        /* A transport's effective move type hides its passengers' innate movement. */
        if (sk == 0) innate_mt = REALMRUN_MOVE_FLYING;
    }
    if (innate_mt == REALMRUN_MOVE_FLYING &&
        (s->move_type == REALMRUN_MOVE_NAVAL || (s->ench_mask & REALMRUN_ENCH_FLY) != 0u)) {
        for (int i = 0; i < s->count; i++) {
            if (stack_unit_move_type(s, i) != REALMRUN_MOVE_FLYING) {
                innate_mt = REALMRUN_MOVE_LAND;
                break;
            }
        }
    }
    return realmrun_stack_add_unit_typed(s, unit, innate_mt, summoned);
}

realmrun_err realmrun_stack_add_unit(realmrun_stack *s, realmrun_unit unit)
{
    return realmrun_stack_add_unit_marked(s, unit, 0);
}

uint16_t realmrun_stack_move_points(const realmrun_stack *s)
{
    if (!s || s->count <= 0) return 0;
    uint16_t m = s->units[0].move_points;
    for (int i = 1; i < s->count; i++)
        if (s->units[i].move_points < m) m = s->units[i].move_points;
    return m;
}

int realmrun_stack_naval_kind(const realmrun_stack *s)
{
    if (!s || s->count <= 0 || s->count > REALMRUN_STACK_MAX_UNITS) return -1;
    int has_naval = 0, has_other = 0;
    for (int i = 0; i < s->count; i++) {
        int known = stack_slot_is_known(s, i);
        if (known && s->unit_move_types[i] >= REALMRUN_MOVE_TYPE_COUNT) return -1;
        if (s->move_type == REALMRUN_MOVE_NAVAL && !known &&
            s->units[i].kind < REALMRUN_STACK_HERO_KIND_BASE) return -1;
        uint8_t mt = stack_unit_move_type(s, i);
        if (mt == REALMRUN_MOVE_NAVAL && s->units[i].kind >= REALMRUN_STACK_HERO_KIND_BASE)
            return -1;
        if (mt == REALMRUN_MOVE_NAVAL) has_naval = 1;
        else has_other = 1;
    }
    return (has_naval && has_other) ? -1 : (has_naval ? 1 : 0);
}

static uint32_t ench_or_debuffs(uint32_t base, uint32_t extra)
{
    unsigned pb = realmrun_ench_move_penalty(base);
    unsigned pe = realmrun_ench_move_penalty(extra);
    base |= (extra & REALMRUN_ENCH_DEBUFF_MASK) & ~REALMRUN_ENCH_MOVE_PEN_MASK;
    return pe > pb ? realmrun_ench_set_move_penalty(base, pe) : base;
}

/* When remaining move_points exceeds old_cap, this sideless helper infers the minimum
 * pre-enchantment allowance consistent with move_points and caps MP after the merge.
 * Callers with side bonuses must use realmrun_game_merge_stacks for exact odd/even bonus parity. */
static void stack_adjust_unit_mp(realmrun_stack *st, int idx, uint32_t old_mask, uint32_t new_mask)
{
    realmrun_unit *u = &st->units[idx];
    uint32_t move_bits = REALMRUN_ENCH_HASTE | REALMRUN_ENCH_HASTE_BONUS_MASK |
                         REALMRUN_ENCH_SLOW | REALMRUN_ENCH_MOVE_PEN_MASK;
    if ((old_mask & move_bits) == (new_mask & move_bits)) return;
    uint16_t eff_max = u->move_max;
    uint16_t old_cap = realmrun_ench_apply_move(eff_max, old_mask);
    if (u->move_points > old_cap) {
        uint32_t x = u->move_points;
        if ((old_mask & REALMRUN_ENCH_SLOW) != 0u && x > 1u) x *= 2u;
        if (x > 1u) x += realmrun_ench_move_penalty(old_mask);
        unsigned h = realmrun_ench_haste_bonus(old_mask);
        x = x > h ? (x - h) : 0u;
        if (x > UINT16_MAX) x = UINT16_MAX;
        if (x > eff_max) {
            eff_max = (uint16_t)x;
            old_cap = realmrun_ench_apply_move(eff_max, old_mask);
        }
    }
    uint16_t new_cap = realmrun_ench_apply_move(eff_max, new_mask);
    /* Merge only drops or keeps enchanted caps (intersects Haste, unions debuffs). */
    if (new_cap >= old_cap) return;
    uint8_t bit = (uint8_t)(1u << idx);
    int was_unspent = (u->move_points >= old_cap);
    unsigned drop = (unsigned)(old_cap - new_cap);
    u->move_points = u->move_points > drop
        ? (uint16_t)(u->move_points - drop) : 0u;
    if (u->move_points > new_cap) u->move_points = new_cap;
    if (new_cap == 0u && !was_unspent) st->spent_zero_cap |= bit;
    else st->spent_zero_cap &= (uint8_t)~bit;
}

realmrun_err realmrun_stack_merge(realmrun_stack_pool *p, int dst, int src)
{
    if (!p || dst == src) return REALMRUN_E_INVALID;
    realmrun_stack *d = realmrun_stack_at(p, dst);
    realmrun_stack *s = realmrun_stack_at(p, src);
    if (!d || !s) return REALMRUN_E_INVALID;
    if (d == s || d->count < 0 || s->count < 0 ||
        d->count > REALMRUN_STACK_MAX_UNITS || s->count > REALMRUN_STACK_MAX_UNITS)
        return REALMRUN_E_INVALID;
    if (d->move_type < REALMRUN_MOVE_LAND || d->move_type >= REALMRUN_MOVE_TYPE_COUNT)
        return REALMRUN_E_INVALID;
    if (d->side != s->side || d->x != s->x || d->y != s->y ||
        d->move_type != s->move_type) return REALMRUN_E_INVALID;
    if (d->move_type == REALMRUN_MOVE_NAVAL || s->move_type == REALMRUN_MOVE_NAVAL) {
        int dn = d->count > 0 ? realmrun_stack_naval_kind(d) : 0;
        int sn = s->count > 0 ? realmrun_stack_naval_kind(s) : 0;
        if (dn < 0 || sn < 0 || (d->count > 0 && s->count > 0 && dn != sn))
            return REALMRUN_E_INVALID;
    } else if ((d->count > 0 && realmrun_stack_naval_kind(d) != 0) ||
               (s->count > 0 && realmrun_stack_naval_kind(s) != 0)) {
        return REALMRUN_E_INVALID;
    }
    if (s->count == 0) {
        uint32_t d_old = d->ench_mask;
        uint32_t merged = ench_or_debuffs(d_old, s->ench_mask);
        d->ench_mask = merged;
        if (d->ench_mask != d_old) {
            for (int i = 0; i < d->count; i++)
                stack_adjust_unit_mp(d, i, d_old, d->ench_mask);
        }
        realmrun_stack_free(p, src);
        return REALMRUN_OK;
    }
    if (d->count == 0) {
        uint32_t s_old = s->ench_mask;
        uint32_t merged = ench_or_debuffs(s_old, d->ench_mask);
        for (int i = 0; i < s->count; i++) {
            d->unit_move_types[i] = stack_unit_move_type(s, i);
            d->units[i] = s->units[i];
        }
        d->count = s->count;
        d->unit_move_types_valid = stack_valid_mask(d->count);
        d->spent_zero_cap = s->spent_zero_cap & stack_valid_mask(s->count);
        d->move_type = s->move_type;
        d->summoned = s->summoned;
        d->ench_mask = merged;
        if (merged != s_old) {
            for (int i = 0; i < d->count; i++)
                stack_adjust_unit_mp(d, i, s_old, merged);
        }
        stack_recompute_move_type(d);
        realmrun_stack_free(p, src);
        return REALMRUN_OK;
    }
    int n = s->count;
    if (d->count > REALMRUN_STACK_MAX_UNITS - n) return REALMRUN_E_OVERRUN;
    if (d->move_type == REALMRUN_MOVE_FLYING &&
        ((d->ench_mask ^ s->ench_mask) & REALMRUN_ENCH_FLY) != 0u) {
        for (int i = 0; i < d->count; i++) {
            if (stack_unit_move_type(d, i) != REALMRUN_MOVE_FLYING) return REALMRUN_E_INVALID;
        }
        for (int i = 0; i < n; i++) {
            if (stack_unit_move_type(s, i) != REALMRUN_MOVE_FLYING) return REALMRUN_E_INVALID;
        }
    }
    uint32_t d_old_mask = d->ench_mask;
    uint32_t s_old_mask = s->ench_mask;
    uint32_t merged = realmrun_ench_merge(d_old_mask, s_old_mask);
    int d_orig_count = d->count;
    d->spent_zero_cap = (uint8_t)((d->spent_zero_cap & stack_valid_mask(d_orig_count)) |
        ((s->spent_zero_cap & stack_valid_mask(n)) << d_orig_count));
    stack_materialize_move_types(d);
    for (int i = 0; i < n; i++) {
        d->unit_move_types[d->count] = stack_unit_move_type(s, i);
        d->unit_move_types_valid |= (uint8_t)(1u << d->count);
        d->units[d->count++] = s->units[i];
    }
    /* Mixed provenance: only a merge of two summoned stacks stays summoned
     * (stack.h invariant - Banish must never delete ordinary units). */
    d->summoned = d->summoned && s->summoned;
    d->ench_mask = merged;
    for (int i = 0; i < d->count; i++) {
        uint32_t old_mask = (i < d_orig_count) ? d_old_mask : s_old_mask;
        stack_adjust_unit_mp(d, i, old_mask, d->ench_mask);
    }
    stack_recompute_move_type(d);
    realmrun_stack_free(p, src);
    return REALMRUN_OK;
}

static void stack_recompute_move_type(realmrun_stack *s)
{
    if (!s || s->count <= 0) return;
    /* Embarked transports stay naval until debarkation. */
    if (s->move_type == REALMRUN_MOVE_NAVAL) return;
    if ((s->ench_mask & REALMRUN_ENCH_FLY) != 0u) {
        s->move_type = REALMRUN_MOVE_FLYING;
        return;
    }
    uint8_t first_mt = stack_unit_move_type(s, 0);
    int all_same = 1;
    for (int i = 1; i < s->count; i++) {
        if (stack_unit_move_type(s, i) != first_mt) {
            all_same = 0;
            break;
        }
    }
    s->move_type = all_same ? (int)first_mt : REALMRUN_MOVE_LAND;
}

int realmrun_stack_split(realmrun_stack_pool *p, int idx, int n)
{
    realmrun_stack *s = realmrun_stack_at(p, idx);
    if (!s || s->count > REALMRUN_STACK_MAX_UNITS || n <= 0 || n >= s->count ||
        s->move_type < REALMRUN_MOVE_LAND || s->move_type >= REALMRUN_MOVE_TYPE_COUNT)
        return -1;
    int has_naval = 0, has_other = 0, has_unknown = 0;
    for (int i = 0; i < s->count; i++) {
        if (!stack_slot_is_known(s, i)) {
            if (s->units[i].kind >= REALMRUN_STACK_HERO_KIND_BASE) has_other = 1;
            else has_unknown = 1;
            continue;
        }
        uint8_t mt = s->unit_move_types[i];
        if (mt >= REALMRUN_MOVE_TYPE_COUNT ||
            (s->units[i].kind >= REALMRUN_STACK_HERO_KIND_BASE && mt == REALMRUN_MOVE_NAVAL) ||
            (s->move_type != REALMRUN_MOVE_NAVAL && mt == REALMRUN_MOVE_NAVAL))
            return -1;
        if (mt == REALMRUN_MOVE_NAVAL) has_naval = 1;
        else has_other = 1;
    }
    if (has_naval && has_other) return -1;
    if (s->move_type == REALMRUN_MOVE_NAVAL && has_unknown && (has_naval || has_other)) return -1;
    int ni = realmrun_stack_spawn(p, s->side, s->x, s->y, s->move_type);
    if (ni < 0) return -1;
    /* spawn may not invalidate `s` (fixed pool, no realloc), but re-fetch for
     * clarity since the new slot could precede or follow `idx`. */
    s = realmrun_stack_at(p, idx);
    stack_materialize_move_types(s);
    realmrun_stack *ns = realmrun_stack_at(p, ni);
    ns->summoned = s->summoned; /* provenance survives the split */
    ns->ench_mask = s->ench_mask;
    int keep = s->count - n;
    ns->spent_zero_cap = (uint8_t)((s->spent_zero_cap >> keep) & stack_valid_mask(n));
    s->spent_zero_cap &= stack_valid_mask(keep);
    if (s->move_type != REALMRUN_MOVE_NAVAL) {
        for (int i = 0; i < n; i++) {
            ns->unit_move_types[ns->count] = stack_unit_move_type(s, keep + i);
            ns->units[ns->count++] = s->units[keep + i];
        }
        ns->unit_move_types_valid = stack_valid_mask(n);
        s->count = keep;
        s->unit_move_types_valid = stack_valid_mask(keep);
    } else {
        for (int i = 0; i < n; i++) {
            int src = keep + i;
            if (stack_slot_is_known(s, src) ||
                s->units[src].kind >= REALMRUN_STACK_HERO_KIND_BASE) {
                ns->unit_move_types[ns->count] = stack_unit_move_type(s, src);
                ns->unit_move_types_valid |= (uint8_t)(1u << i);
            } else {
                ns->unit_move_types[ns->count] = 0u;
            }
            ns->units[ns->count++] = s->units[src];
        }
        s->count = keep;
        s->unit_move_types_valid &= stack_valid_mask(keep);
    }
    memset(s->unit_move_types + keep, 0, (size_t)n);
    stack_recompute_move_type(s);
    stack_recompute_move_type(ns);
    return ni;
}

void realmrun_stack_set_pos(realmrun_stack *s, unsigned x, unsigned y)
{
    if (!s) return;
    if (s->x != (uint16_t)x || s->y != (uint16_t)y) s->defending = 0u;
    s->x = (uint16_t)x;
    s->y = (uint16_t)y;
}

void realmrun_stack_refresh(realmrun_stack *s)
{
    if (!s) return;
    s->spent_zero_cap = 0u;
    s->done_turn = 0u;
    for (int i = 0; i < s->count; i++)
        s->units[i].move_points = s->units[i].move_max;
}

void realmrun_stack_spend_with_bonus(realmrun_stack *s, uint16_t cost, int8_t move_bonus)
{
    if (!s || cost == 0u) return;
    for (int i = 0; i < s->count; i++) {
        if (s->units[i].move_points > 0u) {
            s->units[i].move_points =
                (s->units[i].move_points > cost) ? (uint16_t)(s->units[i].move_points - cost) : 0u;
            int m = (int)s->units[i].move_max + (int)move_bonus;
            uint16_t allow = m < 0 ? 0u : (m > 0xFFFF ? 0xFFFFu : (uint16_t)m);
            if (i < REALMRUN_STACK_MAX_UNITS &&
                realmrun_ench_apply_move(allow, s->ench_mask) == 0u)
                s->spent_zero_cap |= (uint8_t)(1u << i);
        }
    }
}

void realmrun_stack_spend(realmrun_stack *s, uint16_t cost)
{
    realmrun_stack_spend_with_bonus(s, cost, 0);
}
