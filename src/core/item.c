/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "item.h"

#include <string.h>

void realmrun_inventory_init(realmrun_inventory *inv)
{
    if (!inv) return;
    memset(inv, 0, sizeof(*inv));
}

/* P0-WIRE-ITEMS: the GROUP strength effect codes whose param1 is a signed
 * combat strength delta for the whole stack - the group half of the strength
 * branch of realmrun_spell_clamp_combat_delta (spell.c): ITEM_GROUP_BONUS
 * (24). PERSONAL_STR (8) is bearer-only per FORMATS S-M5-04
 * and is deliberately NOT folded into this scalar: combat resolution applies
 * it to the hero's own combat unit strength instead (game.c
 * build_combat_stack). Bonus-type codes (leadership family, group hits,
 * flight, ...) are likewise not folded in - combat resolution applies those
 * from the decoded slots - so scalar and slot application never double
 * count. */
static int effect_slot_is_group_strength(uint16_t code)
{
    return code == REALMRUN_EFFECT_ITEM_GROUP_BONUS;
}

/* Sum of the signed param1 group-strength deltas over the item's slots, each
 * passed through realmrun_spell_clamp_combat_delta (no rules here at decode
 * time -> the classic per-slot strength cap; any RUL range clamps apply
 * downstream when the scalar rides the stack's leadership bucket through the
 * combat pipeline). */
static long derived_combat_bonus(const realmrun_effect_slot *effects)
{
    long total = 0;
    for (int i = 0; i < REALMRUN_ITM_EFFECT_SLOTS; i++) {
        uint16_t code = effects[i].effect_code;
        if (effect_slot_is_group_strength(code)) {
            total += realmrun_spell_clamp_combat_delta(
                NULL, code, (int)(int16_t)effects[i].param1);
        }
    }
    return total;
}

realmrun_err realmrun_item_from_itm(const realmrun_itm *itm, realmrun_item *out)
{
    if (!itm || !out) return REALMRUN_E_INVALID;
    memset(out, 0, sizeof(*out));
    if (itm->raw_len < REALMRUN_ITM_SIZE_MIN) return REALMRUN_E_TRUNCATED;
    if (itm->raw_len > REALMRUN_ITM_SIZE_MAX) return REALMRUN_E_INVALID;
    /* Decode the 2 x 16-B EffectSlots at 0xb8 and 0xc8 via the shared
     * EffectSlot decoder in spell.c (bounds-checks itm->raw_len >= 0xd8). */
    realmrun_err err = realmrun_itm_decode_effects(itm, out->effects);
    if (err != REALMRUN_OK) {
        memset(out, 0, sizeof(*out));
        return err;
    }
    /* name/id are already NUL-terminated C strings in the decoded ITM (the
     * reader truncates at the first NUL within each slot, S-M1-02); copy
     * defensively bounded by our own slot widths. */
    size_t nlen = strlen(itm->name);
    if (nlen > sizeof(out->name) - 1) nlen = sizeof(out->name) - 1;
    memcpy(out->name, itm->name, nlen);
    out->name[nlen] = '\0';
    size_t idlen = strlen(itm->id);
    if (idlen > sizeof(out->id) - 1) idlen = sizeof(out->id) - 1;
    memcpy(out->id, itm->id, idlen);
    out->id[idlen] = '\0';
    out->value = itm->value; /* ITM @0xb4 price/value (?) */
    /* P0-WIRE-ITEMS: derive the additive stack strength delta from the
     * decoded group-strength EffectSlots (24/28) instead of defaulting to 0,
     * so equipped .ITM gear contributes to realmrun_inventory_combat_bonus.
     * PERSONAL_STR (8) is bearer-scoped and applied per-unit by combat
     * resolution, not here. */
    out->combat_bonus = derived_combat_bonus(out->effects);
    size_t active = 0;
    for (int i = 0; i < REALMRUN_ITM_EFFECT_SLOTS; i++) {
        if (out->effects[i].effect_code != REALMRUN_EFFECT_NONE) active++;
    }
    out->effect_count = active;
    out->occupied = 1;
    out->has_itm = 1;
    out->itm_index = -1;
    return REALMRUN_OK;
}

realmrun_err realmrun_item_read(const uint8_t *data, size_t len, realmrun_item *out)
{
    if (!data || !out) return REALMRUN_E_INVALID;
    realmrun_itm itm;
    realmrun_err err = realmrun_itm_read(data, len, &itm);
    if (err != REALMRUN_OK) {
        memset(out, 0, sizeof(*out));
        return err;
    }
    return realmrun_item_from_itm(&itm, out);
}

realmrun_err realmrun_item_bind_itm(realmrun_item *it, const realmrun_itm *itm,
                                    int itm_index)
{
    if (!it || !itm || itm_index < -1) return REALMRUN_E_INVALID;
    realmrun_item decoded;
    realmrun_err err = realmrun_item_from_itm(itm, &decoded);
    if (err != REALMRUN_OK) return err;

    realmrun_item tmp = *it;
    if (tmp.name[0] == '\0' && decoded.name[0] != '\0') {
        memcpy(tmp.name, decoded.name, sizeof(tmp.name));
    }
    memcpy(tmp.id, decoded.id, sizeof(tmp.id));
    tmp.value = decoded.value;
    /* P0-WIRE-ITEMS: re-derive from the freshly decoded slots whenever the
     * current scalar is unset or still equals the value derived from the
     * outgoing slots (a re-bind of changed .ITM data never serves a stale
     * derived bonus). An explicit caller scalar that differs from the
     * outgoing derived value (savegame round-trips, quest-reward fallbacks in
     * frontend_session) always wins. */
    long prev_derived = derived_combat_bonus(tmp.effects);
    if (tmp.combat_bonus == 0 || tmp.combat_bonus == prev_derived) {
        tmp.combat_bonus = decoded.combat_bonus;
    }
    memcpy(tmp.effects, decoded.effects, sizeof(tmp.effects));
    tmp.effect_count = decoded.effect_count;
    tmp.occupied = 1;
    tmp.has_itm = 1;
    tmp.itm_index = itm_index;
    if (!realmrun_item_invariants_ok(&tmp)) return REALMRUN_E_INVALID;
    *it = tmp;
    return REALMRUN_OK;
}

realmrun_err realmrun_item_rebind_itm(realmrun_item *it, const realmrun_itm *itm)
{
    if (!it || !itm) return REALMRUN_E_INVALID;
    int was_bound = it->has_itm;
    char saved_name[REALMRUN_ITEM_NAME + 1];
    memcpy(saved_name, it->name, sizeof(saved_name));
    int idx = it->has_itm ? it->itm_index : -1;
    if (idx < -1) return REALMRUN_E_INVALID;
    realmrun_item tmp = *it;
    realmrun_err err = realmrun_item_bind_itm(&tmp, itm, idx);
    if (err != REALMRUN_OK) return err;
    if (was_bound) {
        memcpy(tmp.name, saved_name, sizeof(tmp.name));
    }
    if (!realmrun_item_invariants_ok(&tmp)) return REALMRUN_E_INVALID;
    *it = tmp;
    return REALMRUN_OK;
}

int realmrun_item_invariants_ok(const realmrun_item *it)
{
    if (!it) return 0;
    if (it->occupied != 0 && it->occupied != 1) return 0;
    if (it->has_itm != 0 && it->has_itm != 1) return 0;
    if (!memchr(it->name, '\0', sizeof(it->name))) return 0;
    if (!memchr(it->id, '\0', sizeof(it->id))) return 0;

    if (!it->occupied) {
        if (it->has_itm != 0) return 0;
        if (it->itm_index != 0 && it->itm_index != -1) return 0;
        if (it->effect_count != 0) return 0;
        for (int k = 0; k < REALMRUN_ITM_EFFECT_SLOTS; k++) {
            if (it->effects[k].effect_code != REALMRUN_EFFECT_NONE ||
                it->effects[k].param1 != 0 ||
                it->effects[k].param2 != 0 ||
                it->effects[k].ref_code[0] != '\0') {
                return 0;
            }
        }
        return 1;
    }

    if (it->has_itm) {
        if (it->itm_index < -1) return 0;
        if (it->itm_index < 0 && it->id[0] == '\0' && it->name[0] == '\0') return 0;
    } else {
        if (it->itm_index != 0 && it->itm_index != -1) return 0;
    }
    if (it->effect_count > REALMRUN_ITM_EFFECT_SLOTS) return 0;

    size_t active = 0;
    for (int k = 0; k < REALMRUN_ITM_EFFECT_SLOTS; k++) {
        const realmrun_effect_slot *s = &it->effects[k];
        if (!memchr(s->ref_code, '\0', sizeof(s->ref_code))) return 0;
        if (s->effect_code > REALMRUN_EFFECT_DISPEL) return 0;
        /* S-M5-04 §4.2 / §6: LEARN_SPELL (20) is .HER-only, never valid on .ITM */
        if (s->effect_code == REALMRUN_EFFECT_LEARN_SPELL) return 0;
        if (s->effect_code == REALMRUN_EFFECT_NONE) {
            if (s->param1 != 0 || s->param2 != 0 || s->ref_code[0] != '\0') {
                return 0;
            }
        } else {
            active++;
            if (s->ref_code[0] != '\0') {
                if (s->ref_code[0] == ' ' || s->ref_code[0] == '\t' ||
                    !realmrun_spell_stem_equals(s->ref_code, s->ref_code)) {
                    return 0;
                }
            }
        }
    }
    return active == it->effect_count ? 1 : 0;
}

int realmrun_inventory_invariants_ok(const realmrun_inventory *inv)
{
    if (!inv) return 0;
    if (inv->count < 0 || inv->count > REALMRUN_ITEM_SLOTS) return 0;
    int occ = 0;
    for (int i = 0; i < REALMRUN_ITEM_SLOTS; i++) {
        if (!realmrun_item_invariants_ok(&inv->slots[i])) return 0;
        if (inv->slots[i].occupied) occ++;
    }
    return occ == inv->count ? 1 : 0;
}

size_t realmrun_item_active_effects(const realmrun_item *item,
                                    realmrun_effect_slot *out_slots, size_t cap)
{
    if (!item) return 0;
    size_t count = 0;
    for (int i = 0; i < REALMRUN_ITM_EFFECT_SLOTS; i++) {
        if (item->effects[i].effect_code == REALMRUN_EFFECT_NONE) continue;
        if (out_slots && count < cap) {
            out_slots[count] = item->effects[i];
        }
        count++;
    }
    return count;
}

const realmrun_effect_slot *realmrun_item_effect_at(const realmrun_item *item, int slot)
{
    if (!item || slot < 0 || slot >= REALMRUN_ITM_EFFECT_SLOTS) return NULL;
    if (item->effects[slot].effect_code == REALMRUN_EFFECT_NONE) return NULL;
    return &item->effects[slot];
}

realmrun_err realmrun_item_equip(realmrun_inventory *inv, const realmrun_item *item,
                                 int *out_slot)
{
    if (!inv || !item) return REALMRUN_E_INVALID;
    for (int i = 0; i < REALMRUN_ITEM_SLOTS; i++) {
        if (inv->slots[i].occupied) continue;
        inv->slots[i] = *item;
        inv->slots[i].occupied = 1;
        inv->count++;
        if (out_slot) *out_slot = i;
        return REALMRUN_OK;
    }
    return REALMRUN_E_OVERRUN; /* satchel full; nothing changed */
}

realmrun_err realmrun_item_drop(realmrun_inventory *inv, int slot, realmrun_item *out_item)
{
    if (!inv || slot < 0 || slot >= REALMRUN_ITEM_SLOTS) return REALMRUN_E_INVALID;
    if (!inv->slots[slot].occupied) return REALMRUN_E_NOT_FOUND;
    if (out_item) *out_item = inv->slots[slot];
    memset(&inv->slots[slot], 0, sizeof(inv->slots[slot]));
    inv->count--;
    return REALMRUN_OK;
}

realmrun_err realmrun_item_transfer(realmrun_inventory *from, int from_slot,
                                    realmrun_inventory *to, int *out_slot)
{
    if (!from || !to) return REALMRUN_E_INVALID;
    if (from_slot < 0 || from_slot >= REALMRUN_ITEM_SLOTS) return REALMRUN_E_INVALID;
    if (from == to) return REALMRUN_E_INVALID; /* a same-satchel move is a no-op */
    if (!from->slots[from_slot].occupied) return REALMRUN_E_NOT_FOUND;

    /* Reserve a destination slot BEFORE touching the source, so a full `to`
     * leaves both inventories unchanged. */
    realmrun_item moved = from->slots[from_slot];
    int dst = -1;
    realmrun_err err = realmrun_item_equip(to, &moved, &dst);
    if (err != REALMRUN_OK) return err; /* E_OVERRUN: nothing moved */

    /* Destination committed; now clear the source. */
    memset(&from->slots[from_slot], 0, sizeof(from->slots[from_slot]));
    from->count--;
    if (out_slot) *out_slot = dst;
    return REALMRUN_OK;
}

const realmrun_item *realmrun_inventory_at(const realmrun_inventory *inv, int slot)
{
    if (!inv || slot < 0 || slot >= REALMRUN_ITEM_SLOTS) return NULL;
    return inv->slots[slot].occupied ? &inv->slots[slot] : NULL;
}

long realmrun_inventory_combat_bonus(const realmrun_inventory *inv)
{
    if (!inv) return 0;
    long total = 0;
    for (int i = 0; i < REALMRUN_ITEM_SLOTS; i++)
        if (inv->slots[i].occupied) total += inv->slots[i].combat_bonus;
    return total;
}
