/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_RUIN_SEARCH_H
#define REALMRUN_RUIN_SEARCH_H

#include <stdint.h>

#include "game.h"      /* the live game whose treasury/mana/stacks/fog mutate */
#include "ruin.h"      /* resolver + sage radius (F-19/F-20 W3CP gates) */
#include "scenario.h"  /* RUIN.DAT placement table (which tile is a ruin) */

/* Player ruin-SEARCH action layer (W3CP audit item 12 remainder, BACKLOG
 * 12-wire3a): the one place that turns "side S searches the ruin under its
 * stack" into model mutations -- a deterministic outcome roll
 * (realmrun_ruin_resolve_cfg, F-20-aware ally budget), the reward application
 * (gold/mana/ally joins), the guardian death (stack loss) and the F-19 sage
 * map reveal (realmrun_game_sage_reveal). Pure C11, no SDL, no heap.
 *
 * Vanilla / patch-off byte-identity: this module owns NO term maths and is
 * player-triggered only -- nothing in the existing turn/AI flow calls it, so
 * patch-off behaviour stays bit-stable and existing golden saves keep loading
 * unchanged. With `g->codepatch` NULL or the F-19/F-20 groups off,
 * realmrun_ruin_resolve_cfg behaves exactly like realmrun_ruin_resolve and the
 * sage radius falls back to the rules tier, so a NULL and an all-off cfg
 * produce byte-identical mutations (proven in tests/test_ruin_search.c).
 *
 * (?) ENGINE-OWN choices (no original-parity claim, LEGAL.md §3/§4): the
 * original's per-ruin search flow is partially unmeasured -- which side may
 * search (here: the human side owning a LIVE stack on the ruin tile), whether
 * a ruin can be re-searched (here: once per session, runtime-only bitmask --
 * the original's re-search rule stays (?)), the ruin GRADE (here: always
 * NORMAL -- the selection rule is (?), so the grade stays a policy constant
 * until L3 parity measures it), the F-20 ally-budget row and unit cost (here:
 * row 0 + one point per ally; which of the 3 rows is the allies row and the
 * consumer formula are (?), FORMATS.md Q7), where allies that do not fit the
 * searching stack go (here: a fresh stack on the same tile), what DEATH kills
 * (here: the whole searching stack) and whether a search always reveals the
 * ruin surroundings (here: yes, radius via realmrun_game_sage_reveal).
 *
 * MEASURED inputs (FORMATS.md [SEARCHING]/[ALLIES] + W3CP F-20 Q7): the
 * search-success gate (Early/BaseSuccessChance by g->turn, so a failed search
 * is the guardian DEATH), the reward dice per grade, and the F-20 ally-budget
 * COLUMN via [ALLIES] HeroAllyNumbers -- all inside
 * realmrun_ruin_resolve_search (ruin.h). ITEM outcomes surface in the result
 * but grant nothing -- the item grant waits on the item-inventory model. */

/* Tracked-ruin bound for the searched bitmask. Scenarios may hold more ruins;
 * indices >= this bound are always searchable and never marked (?). */
#define REALMRUN_RUIN_SEARCH_TRACKED 256

/* Searched-once state: one bit per RUIN.DAT placement index. Zero-init == all
 * unsearched (realmrun_ruin_search_init matches a zeroed struct). Runtime-only
 * in the frontend session: NOT serialised into any save section. */
typedef struct realmrun_ruin_search_state {
    uint32_t searched[(REALMRUN_RUIN_SEARCH_TRACKED + 31) / 32];
} realmrun_ruin_search_state;

/* Outcome of realmrun_ruin_search_apply. */
typedef enum {
    REALMRUN_RUIN_SEARCH_OK = 0,
    REALMRUN_RUIN_SEARCH_ERR_ARGS,    /* NULL args; bad/inactive/unowned side;
                                       * dead/empty/foreign stack; no ruin under
                                       * the stack */
    REALMRUN_RUIN_SEARCH_ERR_SEARCHED, /* that ruin was already searched */
    REALMRUN_RUIN_SEARCH_ERR_NO_HERO   /* the stack lacks a required hero */
} realmrun_ruin_search_result;

/* What realmrun_ruin_search_apply did. `roll` is the raw resolver outcome
 * (kind + magnitude); `sage_radius` the applied F-19 fog radius (0 = none);
 * `ruin_index` the RUIN.DAT placement index searched. */
typedef struct {
    realmrun_ruin_result roll;
    unsigned             sage_radius;
    int                  ruin_index;
} realmrun_ruin_search_outcome;

/* Reset `st` to all-unsearched (NULL-safe). */
void realmrun_ruin_search_init(realmrun_ruin_search_state *st);

/* RUIN.DAT placement index of the ruin at tile (x, y), or -1 when `scn` is
 * NULL / the scenario ships no valid RUIN.DAT / no ruin sits there. */
int realmrun_ruin_search_index_at(const realmrun_scenario *scn,
                                  unsigned x, unsigned y);

/* 1 iff ruin `ruin_index` was already searched (out-of-range -> 0). */
int realmrun_ruin_search_done(const realmrun_ruin_search_state *st,
                              int ruin_index);

void realmrun_ruin_search_mark(realmrun_ruin_search_state *st, int ruin_index);

/* Pure eligibility check for the HUD: OK iff realmrun_ruin_search_apply would
 * accept the same arguments now (valid active `side` owning live stack
 * `stack_index` of `g`, a hero when hero data is loaded, and an unsearched
 * scenario ruin under the stack). Never
 * mutates anything and never draws from `g->rng`. */
realmrun_ruin_search_result realmrun_ruin_search_preview(
    const realmrun_ruin_search_state *st, const realmrun_scenario *scn,
    const realmrun_game *g, int side, int stack_index);

/* Side `side` searches the ruin under its stack `stack_index`:
 *   1. validates exactly like _preview (plus `table`: NULL = neutral weights;
 *      a caller-supplied table is pluggable like the combat modifiers),
 *   2. rolls one outcome via realmrun_ruin_resolve_search with `g->rules`,
 *      `g->codepatch`, `g->turn` (measured success gate), grade NORMAL (?)
 *      and the (?) F-20 remainder (row 0, one point per ally; the column is
 *      measured from [ALLIES] HeroAllyNumbers inside the resolver),
 *   3. applies it: GOLD -> treasury, MANA -> side mana, ALLY -> `roll.amount`
 *      units join the searching stack (overflow founds a new stack on the
 *      tile), DEATH -> the searching stack is freed, ITEM/NOTHING -> surface
 *      only,
 *   4. reveals fog around the ruin (realmrun_game_sage_reveal, F-19),
 *   5. marks the ruin searched.
 * Every error leaves `st` and `g` (including the RNG) untouched. Overflow-safe:
 * gold/mana credit clamps at INT32_MAX. */
realmrun_ruin_search_result realmrun_ruin_search_apply(
    realmrun_ruin_search_state *st, const realmrun_scenario *scn,
    realmrun_game *g, int side, int stack_index,
    const realmrun_ruin_table *table, realmrun_ruin_search_outcome *out);

#endif
