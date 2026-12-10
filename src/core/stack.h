/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_STACK_H
#define REALMRUN_STACK_H

#include <stddef.h>
#include <stdint.h>
#include "error.h"

/* Army stacks on the strategic map (T-M4-04, docs/FORMATS.md §"Movement, city
 * and side fields (S-M4-01d)"). Pure C11, no SDL, no heap: a fixed stack pool
 * and a fixed per-stack unit array, so all live armies of a scenario sit in one
 * caller-owned struct with nothing to allocate or free.
 *
 * A stack is a group of units occupying one tile, owned by a side, travelling as
 * one move type. The units carry per-unit move points; the whole stack moves at
 * the pace of its slowest member, so the stack's move allowance this turn is the
 * MINIMUM of its units' remaining move points (realmrun_stack_move_points).
 *
 * Spec note: S-M4-01d pins NO max-units-per-tile cap and NO move-point encoding
 * (the TERRAIN movement-cost cells stay (?)). The two caps below are therefore
 * named PLACEHOLDER constants marked (?) — chosen conventions, NOT measured game
 * values — to be reconciled against the original at L3 parity. */

/* (?) S-M4-01d pins no per-tile army cap; 8 is a placeholder convention, not a
 * measured value. Reconcile at L3 parity. */
#define REALMRUN_STACK_MAX_UNITS 8

/* (?) Fixed live-stack pool size; a placeholder bound, not a measured value. */
#define REALMRUN_STACK_POOL 1024
#define REALMRUN_STACK_HERO_KIND_BASE 0x80u

#define REALMRUN_ENCH_FLY        (1u << 0)
#define REALMRUN_ENCH_HASTE      (1u << 1)
#define REALMRUN_ENCH_SHIELD     (1u << 2)
#define REALMRUN_ENCH_FEAR       (1u << 3)
#define REALMRUN_ENCH_CHAOS      (1u << 4)
#define REALMRUN_ENCH_MORALE     (1u << 5)
#define REALMRUN_ENCH_INVISIBLE  (1u << 6)
#define REALMRUN_ENCH_CURSE      (1u << 7)
#define REALMRUN_ENCH_SLOW       (1u << 8)
#define REALMRUN_ENCH_MOVE_PEN_SHIFT 16u
#define REALMRUN_ENCH_MOVE_PEN_MASK  (0xFFu << REALMRUN_ENCH_MOVE_PEN_SHIFT)
/* Enemy-cast debuffs only (survive Dispel, persist on merge). FEAR/CHAOS are
 * friendly offensive auras cast on own units and are intentionally dispellable. */
#define REALMRUN_ENCH_DEBUFF_MASK \
    (REALMRUN_ENCH_CURSE | REALMRUN_ENCH_SLOW | REALMRUN_ENCH_MOVE_PEN_MASK)
#define REALMRUN_ENCH_HASTE_BONUS_SHIFT 24u
#define REALMRUN_ENCH_HASTE_BONUS_MASK  (0xFFu << REALMRUN_ENCH_HASTE_BONUS_SHIFT)

static inline unsigned realmrun_ench_move_penalty(uint32_t ench_mask)
{
    return (unsigned)((ench_mask & REALMRUN_ENCH_MOVE_PEN_MASK) >>
                      REALMRUN_ENCH_MOVE_PEN_SHIFT);
}

static inline uint32_t realmrun_ench_set_move_penalty(uint32_t ench_mask,
                                                      unsigned pen)
{
    unsigned cur = realmrun_ench_move_penalty(ench_mask);
    if (pen > 0xFFu) pen = 0xFFu;
    if (pen > cur)
        ench_mask = (ench_mask & ~REALMRUN_ENCH_MOVE_PEN_MASK) |
                    ((uint32_t)pen << REALMRUN_ENCH_MOVE_PEN_SHIFT);
    return ench_mask;
}

static inline unsigned realmrun_ench_haste_bonus(uint32_t ench_mask)
{
    if ((ench_mask & REALMRUN_ENCH_HASTE) == 0u) return 0u;
    unsigned bonus = (unsigned)((ench_mask & REALMRUN_ENCH_HASTE_BONUS_MASK) >>
                                REALMRUN_ENCH_HASTE_BONUS_SHIFT);
    return bonus > 0u ? bonus : 4u;
}

static inline uint32_t realmrun_ench_set_haste(uint32_t ench_mask, unsigned bonus)
{
    if (bonus == 0u) bonus = 4u;
    if (bonus > 0xFFu) bonus = 0xFFu;
    if (bonus > realmrun_ench_haste_bonus(ench_mask)) {
        ench_mask = (ench_mask & ~REALMRUN_ENCH_HASTE_BONUS_MASK) |
                    REALMRUN_ENCH_HASTE |
                    ((uint32_t)(bonus == 4u ? 0u : bonus) << REALMRUN_ENCH_HASTE_BONUS_SHIFT);
    }
    return ench_mask;
}

static inline uint32_t realmrun_ench_merge(uint32_t a, uint32_t b)
{
    unsigned pen_a = realmrun_ench_move_penalty(a);
    unsigned pen_b = realmrun_ench_move_penalty(b);
    unsigned pen = pen_a > pen_b ? pen_a : pen_b;
    unsigned ha = realmrun_ench_haste_bonus(a);
    unsigned hb = realmrun_ench_haste_bonus(b);
    unsigned haste = ha < hb ? ha : hb;
    uint32_t flag_debuffs = ((a | b) & REALMRUN_ENCH_DEBUFF_MASK) &
                            ~REALMRUN_ENCH_MOVE_PEN_MASK;
    uint32_t buffs = (a & b) &
                     ~(REALMRUN_ENCH_DEBUFF_MASK | REALMRUN_ENCH_HASTE |
                       REALMRUN_ENCH_HASTE_BONUS_MASK);
    uint32_t merged = buffs | flag_debuffs |
                      ((uint32_t)pen << REALMRUN_ENCH_MOVE_PEN_SHIFT);
    if (haste > 0u) merged = realmrun_ench_set_haste(merged, haste);
    return merged;
}

static inline uint16_t realmrun_ench_apply_move(uint16_t mp, uint32_t ench_mask)
{
    unsigned haste = realmrun_ench_haste_bonus(ench_mask);
    if (haste > 0u) {
        uint32_t boosted = (uint32_t)mp + haste;
        mp = boosted > UINT16_MAX ? UINT16_MAX : (uint16_t)boosted;
    }
    unsigned move_pen = realmrun_ench_move_penalty(ench_mask);
    if (move_pen > 0u && mp > 0u)
        mp = mp > move_pen ? (uint16_t)(mp - move_pen) : 1u;
    if ((ench_mask & REALMRUN_ENCH_SLOW) != 0u && mp > 0u)
        mp = mp == 1u ? 1u : (uint16_t)(mp / 2u);
    return mp;
}

/* Kind tags below 0x80 are opaque army types. Tags from 0x80 are non-naval heroes. */
typedef struct {
    uint16_t move_points; /* move points REMAINING this turn */
    uint16_t move_max;    /* per-turn move allowance (refilled at turn start) */
    uint8_t  kind;        /* army-type tag or non-naval hero kind */
    /* W3CP F-13 ("Warlords III Code Patch by trixy", group `city`): +hits for
     * armies produced in a level-3 city. Runtime-only: NOT serialised into the
     * RRGS v1 save blob (documented choice, BACKLOG 12-wire3a audit item 10). */
    uint8_t  hits_bonus;
    /* Temple/Shrine army blessing (spell effect 25 family, FORMATS §3 row 25
     * "Bless / cure stack status"; army blessings observed in Wine Run 1):
     * set on EVERY unit of the stack that enters the site and carried into
     * combat as a strength bonus per blessed unit
     * (realmrun_game_combat_unit_for_unit). The unit (not the stack) carries
     * the flag, so it survives merge/split like the F-13 bonus. Serialised
     * into the RRGS blob since v6 (2026-11-16): pre-v6 blobs load unblessed.
     * The "cure" half of row 25 now has one negative status to clear: a landed
     * Curse "permanently removing a medal & blessing" strips this flag on the
     * live unit (realmrun_game_unit_apply_battle), so a re-bless genuinely
     * restores the strength bonus. */
    uint8_t  blessed;
    /* Battlefield medal rank 0..4 (P2-COMBAT-ABILITIES): promoted by the
     * combat resolver's post-battle medal roll and carried into later battles
     * as a strength bonus per rank (combat.c `medal` modifier, (?) +1/rank).
     * apply_survivors copies the battled rank back here, so promotions live
     * on the running game's stacks. Runtime-only: NOT yet serialised into the
     * (2026-11-16): pre-v7 blobs load unranked. P2-MEDAL-PERSIST (CHECKLIST)
     * remains for the MedalsForMercs/Allies gates (unit categories the live
     * model lacks), like the pre-v6 blessing behaviour above. */
    uint8_t  medal_rank;
    /* P3-STRATEGIC-POISON-DISEASE: net PERMANENT combat stat drops carried on
     * the live unit (<= 0), so the measured battle effects survive past the
     * battle copy — live Strength/Hits are re-derived from the kind->ARM
     * lookup every battle, so Poison "dropping their Strength by 1" ->
     * strength_delta and Disease "dropping their Hits by 1" -> hits_delta
     * (S-P3-COMBAT-MEASURE-GUI, edtext.tex) need this carrier a la the F-13
     * hits_bonus. Folded back by realmrun_game_unit_apply_battle (one step
     * per landed effect, clamped at the floor below) and re-applied when the
     * battle copy is derived (floored at 1 there). Serialised into the RRGS
     * blob since v9 (2026-11-17): pre-v9 blobs load undropped. */
    int8_t   strength_delta;
    int8_t   hits_delta;
} realmrun_unit;

/* Accumulation floor for the two deltas above: the battle-side strength/hits
 * floor at 1 makes anything below -100 unreachable in effect, and the bound
 * keeps the int8 carrier safe from underflow across arbitrarily many battles
 * or a hostile save blob. */
#define REALMRUN_GAME_UNIT_DELTA_FLOOR (-100)

typedef struct {
    int      used;      /* 1 if this pool slot holds a live stack */
    int      side;      /* owning side id (0 = neutral, as CITY @169 / S-M4-01d) */
    uint16_t x, y;      /* tile position */
    int      move_type; /* realmrun_move_type (movement.h) the stack travels as */
    int      count;     /* units in use, 0..REALMRUN_STACK_MAX_UNITS */
    /* 1 when this stack was created by a summon spell (SPL effect 22) and is
     * therefore a legal target for Banish Summoned Units (effect 58, FORMATS
     * §3 row 58). Invariant: `summoned` means EVERY unit in the stack is
     * spell-summoned - enforced centrally in stack.c: plain
     * `realmrun_stack_add_unit` and `realmrun_stack_merge` clear the mark on
     * mixed provenance, only the `_marked` add variant (used by the summon
     * paths) and `realmrun_stack_split` (copies the flag) preserve it.
     * Serialised into the RRGS save blob since v3 (2026-11-16), so the mark
     * - and with it Banish's effectiveness - survives a save/load
     * round-trip; pre-v3 blobs migrate with `summoned = 0`. */
    int      summoned;
    uint32_t ench_mask;
    realmrun_unit units[REALMRUN_STACK_MAX_UNITS];
    /* For manual naval stacks, set both fields or use typed insertion.
     * Merge, debark, and typed insertion reject unknown non-hero slots
     * (ship or passenger) without marking them valid. */
    uint8_t unit_move_types[REALMRUN_STACK_MAX_UNITS];
    uint8_t unit_move_types_valid; /* bit (1u << i) set when unit_move_types[i] was populated */
    uint8_t spent_zero_cap; /* bit (1u << i) set when unit i had move_points < old_cap when cap dropped to 0 */
    uint8_t defending; /* 1 when stack is in defend/sentry stance (runtime-only) */
    uint8_t done_turn; /* 1 when skipped/done for current turn (runtime-only) */
} realmrun_stack;

typedef struct {
    realmrun_stack stacks[REALMRUN_STACK_POOL];
    uint64_t       slot_gen[REALMRUN_STACK_POOL]; /* non-zero monotonic spawn ID per live slot */
} realmrun_stack_pool;

/* Resets the pool: every slot unused. */
void realmrun_stack_pool_init(realmrun_stack_pool *p);

/* Allocates an empty stack for `side` at (x,y) travelling as `move_type` (a
 * realmrun_move_type). Returns the stack index (>=0) or -1 if the pool is full
 * or `p` is NULL. */
int realmrun_stack_spawn(realmrun_stack_pool *p, int side,
                         unsigned x, unsigned y, int move_type);

/* Frees stack slot `idx` (no-op if out of range / already unused). */
void realmrun_stack_free(realmrun_stack_pool *p, int idx);

/* Borrowed pointer to live stack `idx`, or NULL if out of range / unused. */
realmrun_stack *realmrun_stack_at(realmrun_stack_pool *p, int idx);
const realmrun_stack *realmrun_stack_at_const(const realmrun_stack_pool *p, int idx);

/* Appends `unit` to stack `s`. REALMRUN_E_OVERRUN if the stack is already at
 * REALMRUN_STACK_MAX_UNITS, REALMRUN_E_INVALID on a NULL stack. A plain
 * (non-summon) insert: clears the stack's `summoned` mark on success
 * (see the invariant on `realmrun_stack.summoned`). */
realmrun_err realmrun_stack_add_unit(realmrun_stack *s, realmrun_unit unit);

/* Append by innate move type, reject incompatible types, and recompute stack
 * movement using max(unit.move_max, unit.move_points) as the turn allowance.
 * With side bonuses and spent MP, use realmrun_stack_add_unit_with_allowance. */
realmrun_err realmrun_stack_add_unit_typed(realmrun_stack *s,
                                          realmrun_unit unit, int move_type,
                                          int summoned);

/* Typed add using unenchanted turn_allowance (possibly side-adjusted) to
 * apply s->ench_mask to unit.move_points. turn_allowance is the unit's
 * starting allowance. Appending preserves spent state by setting spent_zero_cap
 * for the appended slot when turn_allowance > 0, unit.move_points is below
 * turn_allowance, and the effective cap is zero. Otherwise it clears the bit. */
realmrun_err realmrun_stack_add_unit_with_allowance(realmrun_stack *s,
                                                   realmrun_unit unit,
                                                   int move_type,
                                                   int summoned,
                                                   uint16_t turn_allowance);

/* Infer innate movement with land passengers and magical flight. */
/* As `realmrun_stack_add_unit`, but with the unit's summon provenance:
 * `summoned != 0` preserves an existing mark (summon-spawn paths only);
 * `summoned == 0` behaves exactly like the plain variant. */
realmrun_err realmrun_stack_add_unit_marked(realmrun_stack *s,
                                            realmrun_unit unit, int summoned);

/* Stack move points this turn = MIN over its units' remaining move_points; 0 for
 * an empty or NULL stack. */
uint16_t realmrun_stack_move_points(const realmrun_stack *s);

/* 1 for native ships, 0 for embarked passengers, -1 for NULL, empty,
 * out-of-range, mixed, or naval with unknown non-hero slots. */
int realmrun_stack_naval_kind(const realmrun_stack *s);

/* Append src's units to dst in p and free src. Use realmrun_game_merge_stacks
 * for terrain checks or side bonuses. Errors leave the pool unchanged.
 * With an empty stack (count == 0), keep the populated stack's buffs and OR in the empty stack's debuffs (ench_or_debuffs).
 * Two populated stacks intersect buffs and union debuffs (realmrun_ench_merge).
 * REALMRUN_E_OVERRUN: combined unit count exceeds the cap.
 * REALMRUN_E_INVALID: same slot, dead/out-of-range slot, side/tile/move type
 * mismatch, native ships with embarked passengers, or non-flying spell-lifted
 * units paired with a stack lacking REALMRUN_ENCH_FLY. */
realmrun_err realmrun_stack_merge(realmrun_stack_pool *p, int dst, int src);

/* Split the last n units into a same-tile, same-side stack and recompute both
 * move types. Use realmrun_game_split_stack for terrain checks and fog updates.
 * Returns the new index, or -1 for n <= 0, n >= count, a full pool, an invalid
 * slot, or invalid move metadata. */
int realmrun_stack_split(realmrun_stack_pool *p, int idx, int n);

/* Sets a stack's tile position (no cost/reachability check; the mover decides
 * that via movement.h). No-op on a NULL stack. */
void realmrun_stack_set_pos(realmrun_stack *s, unsigned x, unsigned y);

/* Refills every unit's move_points to its move_max (turn start). */
void realmrun_stack_refresh(realmrun_stack *s);

/* Deducts `cost` move points from every unit (clamped at 0) after a committed
 * move, so the slowest unit reaches 0 first and caps further movement.
 * realmrun_stack_spend assumes move_bonus = 0. Callers with a nonzero side
 * movement bonus must use realmrun_stack_spend_with_bonus. */
void realmrun_stack_spend(realmrun_stack *s, uint16_t cost);
void realmrun_stack_spend_with_bonus(realmrun_stack *s, uint16_t cost, int8_t move_bonus);

#endif
