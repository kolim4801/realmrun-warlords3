/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_QUEST_H
#define REALMRUN_QUEST_H

#include "error.h"
#include "codepatch.h" /* W3CP F-15/F-16/F-17 switches */
#include "rng.h"       /* reward rolls flow through the deterministic RNG */
#include "ruin.h"      /* realmrun_quest_difficulty (shared EASY/AVERAGE/HARD) */

/* Quest cadence / ownership / reward state (T-M5-03, W3CP F-15/F-16/F-17,
 * BACKLOG 12j). Pure C11, no SDL, NO heap: a side's quests live in one fixed
 * caller-owned struct, so there is nothing to allocate or free. Reward
 * magnitudes are rolled through rng.h, so a given seed reproduces the exact
 * same reward on x86_64 and arm64.
 *
 * This module layers on ruin.h's [QUESTS] switch / quest-XP readers (which stay
 * the source for whether a difficulty band is enabled and its hero XP award) and
 * the codepatch.{c,h} switch plumbing. It owns the *cadence* (one-per-turn,
 * cancel penalty), *ownership* (hero binding, death) and *reward magnitude*
 * rules that the .rul does not carry.
 *
 * ========================= WHAT THE SPEC PROVES ==========================
 * FORMATS.md §"Warlords III Code Patch fix spec (S-M5-W3CP)" rows F-15/F-16/F-17
 * (and §"Rules semantics (S-M5-01)" [QUESTS] notes) prove, in prose:
 *   F-15 (`quest-penalty`): vanilla = cancelling a quest blocks new quests for
 *     2/3/4 turns by quest difficulty (the 2/3/4 ↔ easy/avg/hard mapping is
 *     marked `(?)`); W3CP = blocked only for the cancel turn, AND only one quest
 *     *taken* per turn (per side OR per hero is `(?)`); completing is not limited.
 *   F-16 (`quest-communism`): vanilla = a quest belongs to one hero, whose death
 *     fails it; W3CP = the quest is bound to whichever hero is currently active,
 *     any hero of the side advances/completes it, and the bound hero's death does
 *     NOT fail it.
 *   F-17 (`quests`): vanilla reward dice gold easy 1d400+200 / medium 1d600+600,
 *     hunt medium 1d10+10 / hard 1d20+20; W3CP gold 1d100+100 / 1d300+200, hunt
 *     1d5+5 / 1d6+11. These dice ARE given by the spec row (both vanilla and
 *     W3CP) — they are the stated values to reimplement, not invented placeholders.
 *
 * Each fix is gated by its own codepatch group under the master switch; with the
 * group off (or the master off, or a NULL `cfg`) the behaviour is vanilla EXACTLY.
 *
 * Deliberately-chosen, spec-open `(?)` points, each isolated so swapping it at L3
 * parity is a single edit and each logged as a question in HANDOFF-LOG:
 *   - the vanilla cancel-penalty mapping 2/3/4 ↔ easy/avg/hard (FORMATS question 6);
 *   - the F-15 one-quest-per-turn SCOPE: realmrun scopes it PER SIDE (question 6),
 *     isolated in the single helper quest_take_limited_this_turn in quest.c;
 *   - REALMRUN_QUEST_TYPE_OTHER and any (type,difficulty) pair the spec does not
 *     price (e.g. a hard gold quest): no reward dice → amount 0, never a guess;
 *   - REALMRUN_QUEST_SLOTS, a placeholder per-side quest cap (no measured number).
 */

/* (?) Placeholder cap on simultaneous quests per side. No measured value: a side
 * can hold at most MaxHeroesPerSide quests (one per hero, vanilla), but that is a
 * runtime rule, not a compile-time number. 8 is chosen headroom, reconciled at L3. */
#define REALMRUN_QUEST_SLOTS 8

/* Vanilla cancel penalty: turns new quests stay blocked after a cancel, by the
 * cancelled quest's difficulty. The 2/3/4 ↔ easy/avg/hard mapping is the spec's
 * `(?)` (FORMATS S-M5-W3CP F-15, question 6) — one documented choice. */
#define REALMRUN_QUEST_PENALTY_EASY    2 /* (?) */
#define REALMRUN_QUEST_PENALTY_AVERAGE 3 /* (?) */
#define REALMRUN_QUEST_PENALTY_HARD    4 /* (?) */
/* F-15: cancelling blocks new quests only for the cancel turn itself. */
#define REALMRUN_QUEST_PENALTY_W3CP    1

/* The kind of objective a quest carries. GOLD and HUNT are the two the F-17 spec
 * row prices; OTHER is a `(?)` catch-all (the spec names no third reward) that
 * carries no reward dice. */
typedef enum {
    REALMRUN_QUEST_TYPE_GOLD = 0,
    REALMRUN_QUEST_TYPE_HUNT,
    REALMRUN_QUEST_TYPE_OTHER, /* (?) no reward dice in the spec */
} realmrun_quest_type;

/* One quest slot. `active` 0 marks an empty slot. `hero` is the bound hero id
 * (caller-assigned, >= 0): the fixed owner in vanilla, or — under F-16 — rebound
 * to whichever hero last advanced/completed it (the currently active hero).
 * `progress` is advance() bookkeeping only; no completion target is proven `(?)`. */
typedef struct {
    int                       active;
    realmrun_quest_type       type;
    realmrun_quest_difficulty difficulty;
    int                       hero;
    int                       taken_turn;
    int                       progress;
} realmrun_quest;

/* A side's fixed quest state. `block_until` is the turn before which new quests
 * are refused (the cancel penalty, both vanilla and W3CP — they differ only in
 * the duration cancel() bakes in). `last_take_turn` is the last turn a quest was
 * TAKEN (-1 = none), consulted only by the F-15 one-per-turn limit. */
typedef struct {
    realmrun_quest quests[REALMRUN_QUEST_SLOTS];
    int            block_until;
    int            last_take_turn;
} realmrun_quest_side;

/* The outcome of realmrun_quest_take. */
typedef enum {
    REALMRUN_QUEST_TAKE_OK = 0,
    REALMRUN_QUEST_TAKE_BLOCKED, /* cancel penalty still in effect */
    REALMRUN_QUEST_TAKE_LIMIT,   /* F-15 one-per-turn: refusal message per FORMATS F-15 */
    REALMRUN_QUEST_TAKE_FULL,    /* no free slot */
    REALMRUN_QUEST_TAKE_INVALID, /* NULL side / bad hero / bad type / bad difficulty */
} realmrun_quest_take_result;

/* A completed quest's reward: the quest `type` and the rolled `amount` (0 for a
 * type/difficulty the spec does not price, or OTHER). */
typedef struct {
    realmrun_quest_type type;
    long                amount;
} realmrun_quest_reward;

/* ------------------------------- lifecycle ------------------------------- */

/* Zero a side's quest state: all slots empty, no block, last_take_turn = -1.
 * No-op on NULL. */
void realmrun_quest_side_init(realmrun_quest_side *s);

/* Borrowed pointer to slot `slot` (0..REALMRUN_QUEST_SLOTS-1), or NULL if out of
 * range. The slot may be inactive — check `->active`. */
realmrun_quest       *realmrun_quest_at(realmrun_quest_side *s, int slot);
const realmrun_quest *realmrun_quest_at_const(const realmrun_quest_side *s, int slot);

/* ------------------------------ take / cancel ---------------------------- */

/* Take a new `type`/`difficulty` quest for hero `hero` on turn `turn`, gated by
 * `cfg` (F-15). On success binds the quest to `hero`, records the turn, and (if
 * `out_slot` non-NULL) writes the slot index; returns REALMRUN_QUEST_TAKE_OK.
 * Refuses with:
 *   BLOCKED  — a prior cancel's penalty still covers this turn (both vanilla and
 *              F-15, differing only in the duration);
 *   LIMIT    — F-15 only: a quest was already taken this turn ("no more quests
 *              today"); completing earlier the same turn does NOT clear this;
 *   FULL     — every slot is occupied;
 *   INVALID  — NULL side, hero < 0, or an out-of-range type/difficulty.
 * `out_slot` is set to -1 on any refusal. With F-15 off (group off, master off,
 * or NULL `cfg`) there is no one-per-turn limit — vanilla exactly. */
realmrun_quest_take_result realmrun_quest_take(realmrun_quest_side *s,
                                               realmrun_quest_type type,
                                               realmrun_quest_difficulty difficulty,
                                               int hero, int turn,
                                               const realmrun_codepatch *cfg,
                                               int *out_slot);

/* The vanilla cancel-penalty length for `difficulty` (the 2/3/4 `(?)` mapping).
 * An out-of-range difficulty returns the AVERAGE penalty (documented default). */
int realmrun_quest_cancel_penalty_turns(realmrun_quest_difficulty difficulty);

/* Cancel (abandon) the active quest in `slot` on turn `turn`, clearing the slot
 * and arming the cancel penalty: new quests stay blocked until turn
 *   turn + (F-15 ? 1 : cancel_penalty_turns(difficulty)).
 * The block never shortens an already-longer one. REALMRUN_E_INVALID on a NULL
 * side, an out-of-range slot, or an already-empty slot. */
realmrun_err realmrun_quest_cancel(realmrun_quest_side *s, int slot, int turn,
                                   const realmrun_codepatch *cfg);

/* ---------------------------- advance / finish --------------------------- */

/* Advance the quest in `slot` by one progress step, acting as hero `hero`.
 * Vanilla: only the bound owner hero may act (else REALMRUN_E_INVALID). F-16: any
 * hero may, and the quest rebinds to `hero` (the currently active hero).
 * REALMRUN_E_INVALID on a NULL side, out-of-range slot, empty slot, hero < 0, or
 * a non-owner acting under vanilla. */
realmrun_err realmrun_quest_advance(realmrun_quest_side *s, int slot, int hero,
                                    const realmrun_codepatch *cfg);

/* Complete the quest in `slot`, acting as hero `hero`: applies the same acting-
 * hero rule as advance(), rolls the F-17 reward for its (type,difficulty) through
 * `rng`, writes it to `*out` (when non-NULL), and clears the slot. Completing is
 * NOT subject to the F-15 one-per-turn limit. `*out` is zeroed first, so an
 * unpriced combo/OTHER yields amount 0. REALMRUN_E_INVALID on a NULL side/rng,
 * out-of-range/empty slot, hero < 0, or a non-owner acting under vanilla. */
realmrun_err realmrun_quest_complete(realmrun_quest_side *s, int slot, int hero,
                                     const realmrun_codepatch *cfg, realmrun_rng *rng,
                                     realmrun_quest_reward *out);

/* Fail (drop) the active quest in `slot` for an external reason (e.g. its target
 * was lost) — clears the slot, no penalty, no hero rule. REALMRUN_E_INVALID on a
 * NULL side, out-of-range slot, or an already-empty slot. */
realmrun_err realmrun_quest_fail(realmrun_quest_side *s, int slot);

/* Report that hero `hero` died. Vanilla (F-16 off): fails every quest bound to
 * `hero`, returning the count failed. F-16 (quest-communism): a hero's death does
 * NOT fail a quest — a no-op returning 0. 0 on a NULL side. */
int realmrun_quest_hero_died(realmrun_quest_side *s, int hero, const realmrun_codepatch *cfg);

/* ------------------------------- rewards --------------------------------- */

/* The reward dice `NdM+K` for a (type,difficulty) under `cfg` (F-17 chooses the
 * W3CP vs vanilla values). Returns 1 and fills the n, m, k outputs (any may be
 * NULL) when the
 * spec prices this pair (gold easy/average, hunt average/hard); returns 0 and
 * leaves the outputs untouched for any other pair or OTHER — no guessed reward. */
int realmrun_quest_reward_dice(realmrun_quest_type type, realmrun_quest_difficulty difficulty,
                               const realmrun_codepatch *cfg, long *n, long *m, long *k);

/* ------------------------- data-driven objectives ------------------------- */

/* Map-objective kinds for a quest recipe. The values are the frontend's
 * serialized quest_target_kind byte (RRGS save section 9), kept numeric so the
 * recipe layer stays free of frontend types. */
#define REALMRUN_QUEST_KIND_BATTLES 0 /* win N battles (no map tile) */
#define REALMRUN_QUEST_KIND_CITY    1 /* capture a specific foreign city */
#define REALMRUN_QUEST_KIND_RUIN    2 /* visit/search a specific ruin */

/* One data-driven quest objective: the primary map target `kind`, how many
 * battles to win when the objective IS battles (`battle_goal`), and how many
 * to win when the primary target pool turns out empty at take time
 * (`fallback_goal`, the vanilla "win N battles" consolation objective). */
typedef struct {
    uint8_t kind;
    uint8_t battle_goal;
    uint8_t fallback_goal;
} realmrun_quest_recipe;

/* Derive the map objective for a quest `difficulty` from the loaded [QUESTS]
 * rules (P1-QUEST-DATA: replaces the frontend's former fixed per-difficulty
 * recipes). Base recipes (no / unloaded rules): EASY -> visit a ruin,
 * AVERAGE -> capture a foreign city, HARD -> win 3 battles.
 *
 * [QUESTS] QuestDifficulty — "overall difficulty bias of generated quests"
 * (FORMATS S-M5-01) — is read as a one-band shift of the objective: Low /
 * VeryLow bias towards the next-easier recipe, High / VeryHigh towards the
 * next-harder, Average / UNSET leave the band alone; the shift saturates at
 * EASY/HARD. The exact tier arithmetic is not in the spec: this is the single
 * documented `(?)` choice, isolated in this one function (HANDOFF-LOG).
 *
 * [QUESTS] QuestGenerosity — "overall reward GENEROSITY of quests" — biases
 * rewards, not objectives, and the reward dice are fixed by the F-17 spec row;
 * it therefore deliberately does not alter the recipe (documented no-op).
 *
 * Returns 1 and fills `*out` on a valid difficulty; 0 (and leaves `*out`
 * untouched) on a NULL out or an out-of-range difficulty. */
int realmrun_quest_recipe_for(realmrun_quest_difficulty difficulty,
                              const realmrun_rules *rules,
                              realmrun_quest_recipe *out);

#endif
