/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "diplo_bribe.h"

#include <string.h> /* memcpy (preview copy) */

/* Player bribery action layer (W3CP audit item 5). See diplo_bribe.h: this
 * module owns NO term maths -- it debits the treasury, feeds the public
 * record/update entries the turn path already uses, and stays additive so
 * vanilla / patch-off behaviour is bit-stable. */

const int32_t *realmrun_diplo_bribe_amounts(int *out_count)
{
    /* Engine-own ladder (diplo_bribe.h (?) items): ascending, first entry is
     * also the minimum the HUD needs in the treasury to open the dialog. */
    static const int32_t amounts[] = { 50, 100, 250, 500, 1000, 2000 };
    if (out_count) {
        *out_count = (int)(sizeof(amounts) / sizeof(amounts[0]));
    }
    return amounts;
}

/* Shared validation for _apply / _preview. Returns 1 iff the request names two
 * distinct, in-range, non-neutral sides and an active target when the game
 * is available. */
static int bribe_ids_valid(const realmrun_diplo_state *st, const realmrun_game *g,
                           int briber, int target)
{
    if (!st) {
        return 0;
    }
    if (briber < 1 || target < 1) {
        return 0; /* neutral (0) covered by the < 1 bound */
    }
    if (briber >= st->side_count || target >= st->side_count) {
        return 0;
    }
    if (briber >= REALMRUN_DIPLO_MAX_SIDES || target >= REALMRUN_DIPLO_MAX_SIDES) {
        return 0;
    }
    if (g && (briber >= g->side_count || target >= g->side_count ||
              briber >= REALMRUN_GAME_MAX_SIDES || target >= REALMRUN_GAME_MAX_SIDES)) {
        return 0;
    }
    if (briber == target) {
        return 0;
    }
    if (g && g->sides[target].active == 0) {
        return 0;
    }
    return 1;
}

realmrun_diplo_bribe_result realmrun_diplo_bribe_apply(realmrun_diplo_state *st,
                                                       realmrun_game *g,
                                                       const realmrun_codepatch *cfg,
                                                       int briber, int target,
                                                       int32_t amount)
{
    realmrun_diplo_snapshot snap; /* stack-owned: no heap on the action path */

    if (!g || !bribe_ids_valid(st, g, briber, target)) {
        return REALMRUN_DIPLO_BRIBE_ERR_ARGS;
    }
    if (amount <= 0) {
        return REALMRUN_DIPLO_BRIBE_ERR_AMOUNT;
    }
    /* Keep the debit overflow-free: both operands <= INT32_MAX/2 so the
     * subtraction and any later accumulation stay inside int32/int64 range. */
    if (amount > INT32_MAX / 2) {
        return REALMRUN_DIPLO_BRIBE_ERR_AMOUNT;
    }
    if (g->sides[briber].treasury < amount) {
        return REALMRUN_DIPLO_BRIBE_ERR_GOLD;
    }

    /* 1. pay (only now, after every check passed). */
    g->sides[briber].treasury -= amount;
    if (g->sides[target].treasury > INT32_MAX - amount) {
        g->sides[target].treasury = INT32_MAX;
    } else {
        g->sides[target].treasury += amount;
    }
    /* 2. feed the F-02 core table (diplomacy.bribe[briber][target]). */
    realmrun_diplo_record_bribe(st, briber, target, (long)amount);
    /* 3. full recompute with the caller's W3CP gate, exactly like end-of-turn. */
    realmrun_diplo_game_snapshot(g, &snap);
    realmrun_diplo_update_all(st, &snap, cfg);
    return REALMRUN_DIPLO_BRIBE_OK;
}

void realmrun_diplo_bribe_preview(const realmrun_diplo_state *st,
                                  const realmrun_game *g,
                                  const realmrun_codepatch *cfg,
                                  int briber, int target, int32_t amount,
                                  int *out_ire, int *out_ire_after)
{
    realmrun_diplo_state copy; /* stack-owned full copy: preview never mutates */
    realmrun_diplo_snapshot snap;

    if (out_ire) {
        *out_ire = 0;
    }
    if (out_ire_after) {
        *out_ire_after = 0;
    }
    if (!out_ire && !out_ire_after) {
        return;
    }
    if (!bribe_ids_valid(st, g, briber, target) || amount <= 0 ||
        amount > INT32_MAX / 2) {
        return;
    }

    if (out_ire) *out_ire = realmrun_diplo_disposition(st, target, briber);
    if (!out_ire_after) return;

    /* Copy -> record -> recompute: the exact mutation _apply would make, on a
     * throwaway state, so the preview can never diverge from the real result. */
    copy = *st;
    realmrun_diplo_record_bribe(&copy, briber, target, (long)amount);
    realmrun_diplo_game_snapshot(g, &snap);
    realmrun_diplo_update_all(&copy, &snap, cfg);
    *out_ire_after = realmrun_diplo_disposition(&copy, target, briber);
}
