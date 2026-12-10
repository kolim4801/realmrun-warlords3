/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "quest.h"

/* ===========================================================================
 * W3CP F-15 (quest-penalty) / F-16 (quest-communism) / F-17 (quests).
 * Reimplemented from FORMATS.md §"Warlords III Code Patch fix spec (S-M5-W3CP)"
 * rows F-15/F-16/F-17 only (clean-room, LEGAL.md §3/§4; W3CP permission
 * docs/legal/trixy-W3CP-permission-2026-10-30.md). Each fix is gated by its own
 * codepatch group under the master switch; off/NULL => vanilla EXACTLY.
 * ======================================================================== */

/* Per-fix gates, each exactly one group (F-15 quest-penalty, F-16
 * quest-communism, F-17 quests). A NULL cfg or either switch off => vanilla. */
static int f15_on(const realmrun_codepatch *cfg)
{
    return cfg && realmrun_codepatch_enabled(cfg, REALMRUN_CODEPATCH_F15);
}
static int f16_on(const realmrun_codepatch *cfg)
{
    return cfg && realmrun_codepatch_enabled(cfg, REALMRUN_CODEPATCH_F16);
}
static int f17_on(const realmrun_codepatch *cfg)
{
    return cfg && realmrun_codepatch_enabled(cfg, REALMRUN_CODEPATCH_F17);
}

static int valid_type(realmrun_quest_type t)
{
    return t == REALMRUN_QUEST_TYPE_GOLD || t == REALMRUN_QUEST_TYPE_HUNT ||
           t == REALMRUN_QUEST_TYPE_OTHER;
}
static int valid_difficulty(realmrun_quest_difficulty d)
{
    return d == REALMRUN_QUEST_EASY || d == REALMRUN_QUEST_AVERAGE ||
           d == REALMRUN_QUEST_HARD;
}

/* F-15 one-quest-per-turn SCOPE. The spec leaves "per side OR per hero" open
 * `(?)` (FORMATS §S-M5-W3CP F-15, question 6). realmrun scopes the limit PER
 * SIDE — the whole side may take one quest per turn, matching the side-wide
 * refusal message (FORMATS F-15 row). Isolated here so revising the scope at L3
 * parity is a single edit (logged in HANDOFF-LOG). */
static int quest_take_limited_this_turn(const realmrun_quest_side *s, int turn)
{
    return s->last_take_turn == turn;
}

/* F-16 acting-hero rule. Vanilla: only the bound owner hero may advance/complete.
 * F-16 (quest-communism): any hero of the side may, and the quest rebinds to
 * whichever hero is currently active. Returns 1 if `hero` may act (and rebinds
 * under F-16). */
static int quest_hero_may_act(realmrun_quest *q, int hero, const realmrun_codepatch *cfg)
{
    if (f16_on(cfg)) {
        q->hero = hero; /* bind to the currently active hero */
        return 1;
    }
    return hero == q->hero;
}

static void quest_clear(realmrun_quest *q)
{
    q->active     = 0;
    q->type       = REALMRUN_QUEST_TYPE_GOLD;
    q->difficulty = REALMRUN_QUEST_EASY;
    q->hero       = 0;
    q->taken_turn = 0;
    q->progress   = 0;
}

/* ------------------------------- lifecycle ------------------------------- */

void realmrun_quest_side_init(realmrun_quest_side *s)
{
    if (!s) return;
    for (int i = 0; i < REALMRUN_QUEST_SLOTS; i++) quest_clear(&s->quests[i]);
    s->block_until    = 0;
    s->last_take_turn = -1; /* no quest taken yet */
}

realmrun_quest *realmrun_quest_at(realmrun_quest_side *s, int slot)
{
    if (!s || slot < 0 || slot >= REALMRUN_QUEST_SLOTS) return NULL;
    return &s->quests[slot];
}

const realmrun_quest *realmrun_quest_at_const(const realmrun_quest_side *s, int slot)
{
    if (!s || slot < 0 || slot >= REALMRUN_QUEST_SLOTS) return NULL;
    return &s->quests[slot];
}

/* ------------------------------ take / cancel ---------------------------- */

realmrun_quest_take_result realmrun_quest_take(realmrun_quest_side *s,
                                               realmrun_quest_type type,
                                               realmrun_quest_difficulty difficulty,
                                               int hero, int turn,
                                               const realmrun_codepatch *cfg,
                                               int *out_slot)
{
    if (out_slot) *out_slot = -1;
    if (!s || hero < 0 || !valid_type(type) || !valid_difficulty(difficulty))
        return REALMRUN_QUEST_TAKE_INVALID;

    /* Cancel penalty: refuse while turn is still inside the blocked window. Both
     * vanilla and F-15 use this gate; they differ only in the duration cancel()
     * stored in block_until. */
    if (turn < s->block_until) return REALMRUN_QUEST_TAKE_BLOCKED;

    /* F-15: at most one quest TAKEN per turn (per side — see helper). */
    if (f15_on(cfg) && quest_take_limited_this_turn(s, turn))
        return REALMRUN_QUEST_TAKE_LIMIT;

    int slot = -1;
    for (int i = 0; i < REALMRUN_QUEST_SLOTS; i++) {
        if (!s->quests[i].active) { slot = i; break; }
    }
    if (slot < 0) return REALMRUN_QUEST_TAKE_FULL;

    realmrun_quest *q = &s->quests[slot];
    q->active     = 1;
    q->type       = type;
    q->difficulty = difficulty;
    q->hero       = hero;
    q->taken_turn = turn;
    q->progress   = 0;
    s->last_take_turn = turn;

    if (out_slot) *out_slot = slot;
    return REALMRUN_QUEST_TAKE_OK;
}

int realmrun_quest_cancel_penalty_turns(realmrun_quest_difficulty difficulty)
{
    switch (difficulty) {
    case REALMRUN_QUEST_EASY:    return REALMRUN_QUEST_PENALTY_EASY;
    case REALMRUN_QUEST_AVERAGE: return REALMRUN_QUEST_PENALTY_AVERAGE;
    case REALMRUN_QUEST_HARD:    return REALMRUN_QUEST_PENALTY_HARD;
    }
    return REALMRUN_QUEST_PENALTY_AVERAGE; /* out-of-range: documented default */
}

realmrun_err realmrun_quest_cancel(realmrun_quest_side *s, int slot, int turn,
                                   const realmrun_codepatch *cfg)
{
    realmrun_quest *q = realmrun_quest_at(s, slot);
    if (!q || !q->active) return REALMRUN_E_INVALID;

    /* F-15: blocked only for the cancel turn; vanilla: 2/3/4 turns by difficulty. */
    int penalty = f15_on(cfg) ? REALMRUN_QUEST_PENALTY_W3CP
                              : realmrun_quest_cancel_penalty_turns(q->difficulty);
    int until = turn + penalty;
    if (until > s->block_until) s->block_until = until; /* never shorten a block */

    quest_clear(q);
    return REALMRUN_OK;
}

/* ---------------------------- advance / finish --------------------------- */

realmrun_err realmrun_quest_advance(realmrun_quest_side *s, int slot, int hero,
                                    const realmrun_codepatch *cfg)
{
    realmrun_quest *q = realmrun_quest_at(s, slot);
    if (!q || !q->active || hero < 0) return REALMRUN_E_INVALID;
    if (!quest_hero_may_act(q, hero, cfg)) return REALMRUN_E_INVALID;
    q->progress++;
    return REALMRUN_OK;
}

realmrun_err realmrun_quest_complete(realmrun_quest_side *s, int slot, int hero,
                                     const realmrun_codepatch *cfg, realmrun_rng *rng,
                                     realmrun_quest_reward *out)
{
    if (out) { out->type = REALMRUN_QUEST_TYPE_GOLD; out->amount = 0; }

    realmrun_quest *q = realmrun_quest_at(s, slot);
    if (!q || !q->active || hero < 0 || !rng) return REALMRUN_E_INVALID;
    if (!quest_hero_may_act(q, hero, cfg)) return REALMRUN_E_INVALID;

    realmrun_quest_type type = q->type;
    long n, m, k, amount = 0;
    if (realmrun_quest_reward_dice(type, q->difficulty, cfg, &n, &m, &k))
        amount = realmrun_rng_dice(rng, n, m, k);
    if (out) { out->type = type; out->amount = amount; }

    quest_clear(q); /* completing is not limited by the one-per-turn rule */
    return REALMRUN_OK;
}

realmrun_err realmrun_quest_fail(realmrun_quest_side *s, int slot)
{
    realmrun_quest *q = realmrun_quest_at(s, slot);
    if (!q || !q->active) return REALMRUN_E_INVALID;
    quest_clear(q);
    return REALMRUN_OK;
}

int realmrun_quest_hero_died(realmrun_quest_side *s, int hero, const realmrun_codepatch *cfg)
{
    if (!s) return 0;
    if (f16_on(cfg)) return 0; /* quest-communism: death does not fail the quest */

    int failed = 0;
    for (int i = 0; i < REALMRUN_QUEST_SLOTS; i++) {
        realmrun_quest *q = &s->quests[i];
        if (q->active && q->hero == hero) {
            quest_clear(q);
            failed++;
        }
    }
    return failed;
}

/* ------------------------------- rewards --------------------------------- */

/* F-17 reward dice, straight from the spec row (both vanilla and W3CP values —
 * stated, not invented). Gold quests come easy/average; hunt quests average/hard.
 * Any other (type,difficulty) — a hard gold quest, an easy hunt, or OTHER — is
 * unpriced by the spec `(?)` and yields no reward. */
int realmrun_quest_reward_dice(realmrun_quest_type type, realmrun_quest_difficulty difficulty,
                               const realmrun_codepatch *cfg, long *n, long *m, long *k)
{
    int w3cp = f17_on(cfg);
    long nn = 1, mm = 0, kk = 0;
    int have = 0;

    if (type == REALMRUN_QUEST_TYPE_GOLD) {
        if (difficulty == REALMRUN_QUEST_EASY) {
            have = 1;
            if (w3cp) { mm = 100; kk = 100; } else { mm = 400; kk = 200; }
        } else if (difficulty == REALMRUN_QUEST_AVERAGE) {
            have = 1;
            if (w3cp) { mm = 200; kk = 300; } else { mm = 600; kk = 600; }
        }
    } else if (type == REALMRUN_QUEST_TYPE_HUNT) {
        if (difficulty == REALMRUN_QUEST_AVERAGE) {
            have = 1;
            if (w3cp) { mm = 5; kk = 5; } else { mm = 10; kk = 10; }
        } else if (difficulty == REALMRUN_QUEST_HARD) {
            have = 1;
            if (w3cp) { mm = 6; kk = 11; } else { mm = 20; kk = 20; }
        }
    }

    if (!have) return 0;
    if (n) *n = nn;
    if (m) *m = mm;
    if (k) *k = kk;
    return 1;
}

/* --------------------- data-driven objectives (P1-QUEST-DATA) ------------ */

/* Base map-objective recipe per difficulty band — the frontend's former fixed
 * recipes, promoted to the documented default of the data-driven read: EASY
 * visits a ruin, AVERAGE captures a foreign city, HARD wins 3 battles. The
 * battle_goal / fallback_goal split keeps the vanilla consolation objective
 * (e.g. no unsearched ruin on the map -> win 1/2/3 battles by band) intact. */
static const realmrun_quest_recipe quest_base_recipe[3] = {
    /* EASY    */ { REALMRUN_QUEST_KIND_RUIN,    1, 1 },
    /* AVERAGE */ { REALMRUN_QUEST_KIND_CITY,    1, 2 },
    /* HARD    */ { REALMRUN_QUEST_KIND_BATTLES, 3, 3 },
};

int realmrun_quest_recipe_for(realmrun_quest_difficulty difficulty,
                          const realmrun_rules *rules,
                          realmrun_quest_recipe *out)
{
    if (!out) return 0;
    if ((int)difficulty < (int)REALMRUN_QUEST_EASY ||
        (int)difficulty > (int)REALMRUN_QUEST_HARD)
        return 0;

    int band = (int)difficulty;
    const realmrun_rule *qd = rules ? &rules->quests.questdifficulty : NULL;
    if (qd && qd->status == REALMRUN_RULE_OK) {
        /* QuestDifficulty: "overall difficulty bias of generated quests"
         * (S-M5-01). Read as a one-band shift of the assigned objective —
         * the `(?)` arithmetic isolated here (see quest.h). */
        switch (qd->v.tier) {
        case REALMRUN_TIER_VERYLOW:
        case REALMRUN_TIER_LOW:
            band -= 1;
            break;
        case REALMRUN_TIER_HIGH:
        case REALMRUN_TIER_VERYHIGH:
            band += 1;
            break;
        default: /* UNSET / AVERAGE: no bias */
            break;
        }
    }
    if (band < (int)REALMRUN_QUEST_EASY) band = (int)REALMRUN_QUEST_EASY;
    if (band > (int)REALMRUN_QUEST_HARD) band = (int)REALMRUN_QUEST_HARD;

    *out = quest_base_recipe[band];
    return 1;
}
