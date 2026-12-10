/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_ITEM_H
#define REALMRUN_ITEM_H

#include <stddef.h>
#include <stdint.h>

#include "error.h"
#include "records.h" /* realmrun_itm (ITM adapter) */
#include "spell.h"   /* realmrun_effect_slot, REALMRUN_ITM_EFFECT_SLOTS */

/* Hero items and a fixed-size hero item satchel (T-M5-03 / S-M5-04,
 * MASTER-PLAN T-M5-03 / T-M5-04). Pure C11, no SDL, NO heap: the inventory is
 * a fixed array of slots held in the caller's struct, so there is nothing to
 * allocate or free.
 *
 * ========================= WHAT THE SPEC PROVES ==========================
 * FORMATS.md §"M1 record spec (S-M1-02)" (ITM) and §"Spell file spec
 * (S-M5-04)" (§2.1, §4.2, plus the superseded .ITM rows) prove:
 *  - display name @0x00 (32 B, NUL-stopped), description @0x20 (128 B),
 *    id/basename @0xa0 (16 B, NUL-stopped), and value/price u16 @0xb4 (`(?)`);
 *  - 2 x 16-byte `EffectSlot` records at 0xb8..0xc7 (`effects[0]`) and
 *    0xc8..0xd7 (`effects[1]`), replacing the old provisional u16@0xb8 field
 *    and superseding the 3-sample note that 0xc8/0xca occurred only in 218-B
 *    files. Each slot carries `{u16 effect_code, u16 param1, u16 param2,
 *    char ref_code[10]}` decoded via `realmrun_effect_slot_decode` (spell.h).
 *  - 0xb0..0xb3 and the 216-vs-218 B trailing 0xd8..0xd9 bytes remain `(?)`.
 *
 * `combat_bonus` is kept on `realmrun_item` (default 0 in
 * `realmrun_item_from_itm`, caller-settable) so existing combat-hook and
 * savegame callers continue working unchanged. The satchel slot count
 * (`REALMRUN_ITEM_SLOTS`) remains a `(?)` convention (S-M5-01 names item slots
 * in prose without pinning a slot count).
 *
 * Savegame note (RRSV v1, savegame.h): legacy `RRSV_SEC_HEROES` (type 4)
 * persists only `name`, `id`, `value`, `combat_bonus`, and `occupied`, while
 * the optional versioned `RRSV_SEC_HERO_STATE` (`RRHR` v1, type 8) persists
 * stable `.ITM` references (`has_itm`, `itm_index`, `id` stem) and `EffectSlot`
 * records (`effects[0..1]`, `effect_count`), rebinding from the `.ITM` catalog
 * on load when supplied and validating all item/inventory invariants. */

#define REALMRUN_ITEM_NAME REALMRUN_ITM_NAME /* 32, matches ITM name slot */
#define REALMRUN_ITEM_ID REALMRUN_ITM_ID     /* 16, matches ITM id slot */

/* One hero item. `value` is the ITM @0xb4 price/value `(?)`; `effects[0..1]`
 * are the 2 x 16-B `EffectSlot` records at @0xb8 and @0xc8 (S-M5-04 §4.2) with
 * `effect_count` tracking how many have `effect_code != 0`; `combat_bonus` is
 * the caller-settable additive strength delta (default 0). `occupied` marks a
 * live slot inside an inventory. `has_itm` is 1 when populated from a `.ITM`
 * record, and `itm_index` is the optional `.ITM` catalog index (`>= 0` when
 * indexed, `-1` when stem-only or unbound). */
typedef struct {
    char                 name[REALMRUN_ITEM_NAME + 1];
    char                 id[REALMRUN_ITEM_ID + 1];
    uint16_t             value;        /* ITM @0xb4 price/value (?) */
    long                 combat_bonus; /* caller-set additive strength delta */
    realmrun_effect_slot effects[REALMRUN_ITM_EFFECT_SLOTS]; /* @0xb8, @0xc8 */
    size_t               effect_count; /* active slots (effect_code != 0), 0..2 */
    int                  occupied;     /* 1 if this slot holds an item */
    int                  has_itm;      /* 1 if bound to a .ITM record */
    int                  itm_index;    /* .ITM catalog index (>= 0, or -1 if none) */
} realmrun_item;

/* (?) Hero item-slot count. S-M5-01 names item slots but pins no number; 4 is a
 * chosen placeholder convention, NOT a measured value. */
#define REALMRUN_ITEM_SLOTS 4

/* A hero's fixed item satchel: a flat array of slots (each occupied or not) and
 * a cached count of occupied slots. Embedded in realmrun_hero (hero.h). */
typedef struct {
    realmrun_item slots[REALMRUN_ITEM_SLOTS];
    int           count; /* number of occupied slots, 0..REALMRUN_ITEM_SLOTS */
} realmrun_inventory;

/* ------------------------------ construction ----------------------------- */

/* Clear an inventory: every slot empty, count 0. No-op on NULL. */
void realmrun_inventory_init(realmrun_inventory *inv);

/* ITM adapter: fill `out` from a decoded ITM record - name (@0x00), id (@0xa0),
 * value (@0xb4 `(?)`), and the 2 x 16-B EffectSlots at @0xb8 and @0xc8
 * (S-M5-04 §4.2, via the shared EffectSlot decoder in spell.h).
 * P0-WIRE-ITEMS: `combat_bonus` is derived as the sum of signed param1 over
 * the GROUP strength EffectSlots (ITEM_GROUP_BONUS 24 / GROUP_DICE 28, the
 * group half of the strength branch of realmrun_spell_clamp_combat_delta);
 * PERSONAL_STR (8) is bearer-only and bonus-type slots are applied by combat
 * resolution instead (game.c build_combat_stack), so nothing double counts.
 * `occupied` is 1. Bounds-checks `itm->raw_len` (returns REALMRUN_E_TRUNCATED
 * if `< 216`, REALMRUN_E_INVALID if `> REALMRUN_ITM_SIZE_MAX` (218) or on
 * NULL). */
realmrun_err realmrun_item_from_itm(const realmrun_itm *itm, realmrun_item *out);

/* Read a raw .ITM buffer (216..218 B) and decode it directly into `out`.
 * Returns REALMRUN_E_TRUNCATED if `len < 216`, REALMRUN_E_INVALID if
 * `len > 218` or on NULL arguments. */
realmrun_err realmrun_item_read(const uint8_t *data, size_t len, realmrun_item *out);

/* Bind or re-bind `it` to a parsed `realmrun_itm` record (`itm_index >= -1` is
 * stored as the stable catalog index, `-1` for stem-only). Populates `id`,
 * `value`, `effects[0..1]`, `effect_count`, `has_itm = 1`, `itm_index`, and
 * `occupied = 1` while preserving any non-empty `it->name` (falling back to
 * `itm->name` when `it->name[0] == '\0'`). The group-strength-derived
 * `combat_bonus` is re-derived from the freshly decoded slots whenever the
 * current scalar is 0 or still equals the outgoing slots' derived value (no
 * stale bonus on re-bind); an explicit caller scalar that differs (savegame
 * round-trips, quest-reward fallbacks) wins. Atomic: leaves `*it` unchanged
 * on error. */
realmrun_err realmrun_item_bind_itm(realmrun_item *it, const realmrun_itm *itm,
                                    int itm_index);
realmrun_err realmrun_item_rebind_itm(realmrun_item *it, const realmrun_itm *itm);

/* Invariant checkers for a single item slot and a full inventory satchel:
 * returns 1 if all bounds, NUL-terminations, `.ITM` EffectSlot rules (no
 * `effect_code > REALMRUN_EFFECT_MAX`, no `LEARN_SPELL` (`20`) on `.ITM`,
 * active count matching `effect_count`), and occupied slot counts hold; 0
 * otherwise. */
int realmrun_item_invariants_ok(const realmrun_item *it);
int realmrun_inventory_invariants_ok(const realmrun_inventory *inv);

/* ---------------------------- effect accessors --------------------------- */

/* Copy active EffectSlots (`effect_code != 0`) from `item->effects[0..1]` into
 * `out_slots` (up to `cap` entries when `out_slots` is non-NULL; pass NULL and
 * `cap == 0` to query the count only). Returns the number of active effects on
 * `item` (0..REALMRUN_ITM_EFFECT_SLOTS, or 0 if `item` is NULL). */
size_t realmrun_item_active_effects(const realmrun_item *item,
                                    realmrun_effect_slot *out_slots, size_t cap);

/* Borrowed pointer to `item->effects[slot]` (`slot` in 0..1) when that slot is
 * active (`effect_code != 0`), or NULL if the slot is empty, out of range, or
 * `item` is NULL. */
const realmrun_effect_slot *realmrun_item_effect_at(const realmrun_item *item, int slot);

/* --------------------------- satchel operations -------------------------- */

/* Equip `item` into the first free slot of `inv`. On success `*out_slot` (when
 * non-NULL) receives the slot index. REALMRUN_E_OVERRUN if the satchel is full
 * (nothing changes), REALMRUN_E_INVALID on a NULL argument. */
realmrun_err realmrun_item_equip(realmrun_inventory *inv, const realmrun_item *item,
                                 int *out_slot);

/* Drop the item in slot `slot` of `inv`; when `out_item` is non-NULL it
 * receives a copy of the removed item first. REALMRUN_E_NOT_FOUND if the slot
 * is empty, REALMRUN_E_INVALID on NULL / an out-of-range slot (nothing
 * changes). */
realmrun_err realmrun_item_drop(realmrun_inventory *inv, int slot, realmrun_item *out_item);

/* Move the item in `from` slot `from_slot` into the first free slot of `to`.
 * The space in `to` is checked BEFORE `from` is touched, so on any error
 * nothing moves: REALMRUN_E_NOT_FOUND if the source slot is empty,
 * REALMRUN_E_OVERRUN if `to` is full, REALMRUN_E_INVALID on NULL / out-of-range
 * / `from == to` with the same slot. `*out_slot` (when non-NULL) receives the
 * destination slot index on success. */
realmrun_err realmrun_item_transfer(realmrun_inventory *from, int from_slot,
                                    realmrun_inventory *to, int *out_slot);

/* Borrowed pointer to the item in slot `slot`, or NULL if empty / out of range
 * / `inv` NULL. */
const realmrun_item *realmrun_inventory_at(const realmrun_inventory *inv, int slot);

/* Sum of the `combat_bonus` of every occupied slot - the item contribution to a
 * hero's combat bonus (hero.h). 0 for an empty / NULL inventory. */
long realmrun_inventory_combat_bonus(const realmrun_inventory *inv);

#endif
