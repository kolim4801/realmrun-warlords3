/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_DIPLO_BRIBE_H
#define REALMRUN_DIPLO_BRIBE_H

#include <stdint.h> /* int32_t (treasury amounts) */

#include "codepatch.h"  /* W3CP gate passed through to the disposition update */
#include "diplomacy.h"  /* the diplomacy model whose bribe[][] table this fills */
#include "diplo_game.h" /* snapshot bridge (update uses the live game's armies) */
#include "game.h"       /* the live game whose treasury pays the bribe */

/* Player bribery ACTION layer (W3CP audit item 5, BACKLOG 12-wire3a): the
 * one place that turns "side P pays side M X gold" into the model mutation --
 * treasury debit, diplomacy.bribe[][] accumulation (realmrun_diplo_record_bribe,
 * F-02 core) and a full disposition recompute (realmrun_diplo_update_all via
 * diplo_game's snapshot). Pure C11, no SDL, no heap.
 *
 * Vanilla / patch-off byte-identity: this module NEVER touches the term maths
 * in diplomacy.c. It only calls the SAME public record/update entries the turn
 * path (realmrun_diplo_game_end_turn) already uses, so a NULL / inactive `cfg`
 * reproduces the vanilla (buggy-direction) update exactly and existing golden
 * saves keep loading unchanged. The action is player-triggered only -- nothing
 * in the existing turn/AI flow calls it, so patch-off behaviour (including
 * "never bribed") is bit-stable.
 *
 * (?) ENGINE-OWN choices (no original-parity claim, LEGAL.md §3/§4): the
 * original's bribery offer/acceptance flow is unmeasured -- whether a bribe
 * can be REFUSED, whether it needs a pending state, and what amount steps the
 * original UI offered are all unknown. realmrun models an immediate, always-
 * accepted payment with a fixed amount ladder (realmrun_diplo_bribe_amounts);
 * the (original) acceptance roll stays (?) like the AI peace/alliance rolls. */

/* Outcome of realmrun_diplo_bribe_apply. */
typedef enum {
    REALMRUN_DIPLO_BRIBE_OK = 0,
    REALMRUN_DIPLO_BRIBE_ERR_ARGS,     /* NULL st/game, neutral/out-of-range id,
                                        * briber == target, or target inactive */
    REALMRUN_DIPLO_BRIBE_ERR_AMOUNT,   /* amount <= 0 */
    REALMRUN_DIPLO_BRIBE_ERR_GOLD      /* briber treasury < amount */
} realmrun_diplo_bribe_result;

/* The fixed amount ladder the UI offers, ascending: {50, 100, 250, 500, 1000,
 * 2000} gp (engine-own choice, see (?) above). Writes the entry count into
 * *out_count (if non-NULL); the returned pointer is a static array, never NULL. */
const int32_t *realmrun_diplo_bribe_amounts(int *out_count);

/* Side P (`briber`) pays side M (`target`) `amount` gold:
 *   1. debits g->sides[briber].treasury (only on full success),
 *   2. accumulates st->bribe[briber][target] (realmrun_diplo_record_bribe --
 *      this is what the F-02 cumulative-bribery term reads),
 *   3. recomputes EVERY disposition pair (snapshot the game, then
 *      realmrun_diplo_update_all) with `cfg` passed through unchanged, exactly
 *      like realmrun_diplo_game_end_turn.
 * Validation: neutral (0) or out-of-range ids, briber == target, an inactive
 * target, amount <= 0, or treasury < amount fail with the matching
 * REALMRUN_DIPLO_BRIBE_ERR_* and mutate NOTHING (st and g stay untouched).
 * treasury arithmetic cannot overflow: amount is clamped to <= INT32_MAX/2 and
 * the debit only runs when treasury >= amount. */
realmrun_diplo_bribe_result realmrun_diplo_bribe_apply(realmrun_diplo_state *st,
                                                       realmrun_game *g,
                                                       const realmrun_codepatch *cfg,
                                                       int briber, int target,
                                                       int32_t amount);

/* Pure preview for the bribe modal: *out_ire gets the CURRENT disposition
 * d(target -> briber), *out_ire_after what it would become if `amount` were
 * paid now (record + full recompute on a stack copy of `st`; `st`, `g` and the
 * treasury are NOT modified). Invalid args (as in _apply, plus NULL outs
 * handled individually) leave the affected output 0; a NULL `g` updates with
 * relation/state terms only, like the real path. */
void realmrun_diplo_bribe_preview(const realmrun_diplo_state *st,
                                  const realmrun_game *g,
                                  const realmrun_codepatch *cfg,
                                  int briber, int target, int32_t amount,
                                  int *out_ire, int *out_ire_after);

#endif
