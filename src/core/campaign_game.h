/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_CAMPAIGN_GAME_H
#define REALMRUN_CAMPAIGN_GAME_H

#include <stddef.h>
#include <stdint.h>

#include "campaign.h"
#include "error.h"
#include "game.h"
#include "hero.h"
#include "item.h"
#include "rules.h"
#include "scenario.h"
#include "vfs.h"

/* Campaign game hook (T-M6-04b, docs/FORMATS.md §"Campaign flow spec
 * (S-M6-01a)"). Ties the campaign-flow reader (campaign.h) to the hotseat game
 * engine (game.h): it starts the campaign's current episode as a realmrun_game,
 * applies the per-episode Rules<i>.ini through the typed rules model (rules.h),
 * detects episode victory via the game's victory hook, and advances the linear
 * campaign (win -> next episode; finished at the end). Pure C11, no SDL; this
 * module adds no heap of its own - the only allocations are the ones the
 * scenario handle (realmrun_scenario_open) and the game (realmrun_game_init fog
 * layer) already own, plus a transient .rul parse that is freed before return.
 *
 * Borrowing: the parsed campaign (realmrun_campaign) and the VFS over the
 * campaign directory are borrowed and must outlive the run. The per-episode
 * realmrun_scenario is OWNED while an episode is active (opened on start, closed
 * on advance/end/free). The realmrun_game is embedded, so the caller supplies
 * the storage (e.g. a calloc'd realmrun_campaign_game, as game.h games are).
 *
 * What "apply the sidecars" means (and what stays (?) in S-M6-01a):
 *  - Rules<i>.ini  -> typed-loaded into `rules` (rules.h). The spec proves the
 *    key/shape grammar (S-M5-01) but the NUMERIC effect of each key on an
 *    episode's game is (?), so this layer loads + exposes the typed model and
 *    does NOT guess game-config numbers from it; a later rules-driven engine
 *    consumes `rules`. `rules_present` records whether a file was found.
 *  - REWARD<i>.DAT -> parsed one step beyond presence: the MEASURED shape
 *    (18 B = 9 x u16 "bonus boxes", S-M6-01a; a non-zero box counts how many
 *    unit types earn that completion bonus) is decoded into `reward` and
 *    banked into the carry-over. WHICH box index maps to which bonus kind
 *    (+1 strength/hits/view, +2 move, -1 production-time) is (?) in S-M6-01a
 *    and is deliberately NOT guessed here (LEGAL: never guess original
 *    values). P2-CAMPAIGN-REWARD-APPLY: realmrun_campaign_carry_apply lands
 *    the banked boxes on the game's per-side unit-bonus layer (game.h
 *    realmrun_side_unit_bonus) - each nonzero box grants its kind's editor
 *    magnitude (+1 strength/hits/view, +2 move, -1 production) once, in our own
 *    documented provisional box order (0..4); the measured index -> kind order
 *    and the per-unit-type selection the box VALUES count stay (?).
 *  - OPT<i>.DAT -> PRESENCE ONLY (`sidecars`); its internal layout is (?) in
 *    S-M6-01a and is not decoded here.
 *
 * Episode victory is "the game's victory hook reports a winner (>=1)" - the
 * caller's realmrun_game_config.victory (default last-side-standing). A win is
 * the only thing that advances the campaign; a loss/resign ends the episode
 * without advancing (the caller shows the loss/resign text, S-M6-01a).
 *
 * Progress save/restore is our OWN small versioned blob ("RRCP", now v3), NOT
 * the original SAV format (which stays (?) in S-M6-01, gated on an owner Proton
 * save). It carries the campaign code + episode count + current episode and,
 * since v2, the carry-over roster (heroes incl. learned skills/spell book and
 * item EffectSlots since v3, treasury, banked REWARD boxes); the in-flight
 * episode game is NOT part of it (serialise that with realmrun_game_save if
 * needed). Load is fully bounds-checked. */

/* ======================================================================== */
/* Campaign carry-over (our own roster model, P2-CAMPAIGN-FLOW)             */
/* ======================================================================== */

/* S-M6-01a proves carry-over is NOT a CAMPAIGN.DAT field: the editor model says
 * the player keeps their most powerful heroes from episode to episode, living
 * in the runtime/save roster. This struct is OUR clean-room roster snapshot:
 * taken from the winning episode's game BEFORE it is freed on advance, and
 * re-applied to the next episode's game after init. Hero identity across
 * episodes is the hero NAME (the caller supplies the hero pool per episode, so
 * a stable pool - as every campaign driver uses - matches by name). Which
 * heroes the ORIGINAL selects ("most powerful") and whether gold carries at
 * all are (?) in S-M6-01a; our documented own semantics: every hero of the
 * winning side (all sides when force-advancing without an in-game winner)
 * carries xp/level/AP/.HER-grant watermark/item satchel, plus that side's
 * treasury as a next-episode bonus on top of cfg->start_treasury. */

#define REALMRUN_CAMPAIGN_CARRY_HEROES  8   /* max carried heroes per advance */
#define REALMRUN_CAMPAIGN_REWARD_BOXES  9   /* measured 18-B REWARD<i>.DAT shape */

typedef struct {
    char                 name[REALMRUN_HERO_NAME + 1];
    int                  side;              /* 1..8 the hero fought on */
    long                 xp;
    int                  level;
    int                  ap;
    int                  ap_granted_level;
    /* P2-CAMPAIGN-CARRY-EXT: without the learned tiers + spell book the carried
     * AP pool would encode spent AP for abilities the hero no longer has after
     * an episode change (RRCP v3). */
    uint8_t              skill_learned[REALMRUN_HERO_LEVELS]; /* tier flags copy */
    uint8_t              learned_skill_count;                 /* 0..10 */
    uint8_t              spell_count;                         /* 0..10 */
    char                 spellbook[REALMRUN_HERO_MAX_SPELLS][REALMRUN_EFFECT_REF_LEN + 1];
    realmrun_inventory   items;              /* item satchel copy (incl. EffectSlots) */
} realmrun_campaign_carry_hero;

/* Tagged so frontend_session.h can forward-declare it for the borrowed
 * realmrun_frontend_opts.campaign_carry pointer (P2-CAMPAIGN-REWARD-AI-OPEN). */
typedef struct realmrun_campaign_carry {
    realmrun_campaign_carry_hero heroes[REALMRUN_CAMPAIGN_CARRY_HEROES];
    int                          hero_count;
    int32_t                      treasury[REALMRUN_SIDES_COUNT + 1]; /* per-side gold */
    uint16_t reward_boxes[REALMRUN_CAMPAIGN_REWARD_BOXES]; /* banked REWARD u16s (?) */
    /* P2-CAMPAIGN-REWARD-APPLY: bit s-1 set = side s (1..7) earned the banked
     * boxes (captured exactly at advance time, RRCP v4). 0 (pre-v4 blob) makes
     * carry_apply fall back to the hero/treasury heuristic. */
    uint8_t  reward_sides;
} realmrun_campaign_carry;

/* The parsed MEASURED shape of REWARD<i>.DAT: 18 B = 9 x little-endian u16
 * bonus boxes (S-M6-01a). Box-index -> bonus-kind mapping is (?) and is not
 * interpreted by this layer. */
typedef struct {
    int      present;                              /* 1 if REWARD<i>.DAT parsed */
    uint16_t box[REALMRUN_CAMPAIGN_REWARD_BOXES];  /* raw u16 values */
} realmrun_campaign_reward;

typedef struct {
    /* borrowed inputs */
    const realmrun_campaign *campaign; /* parsed CAMPAIGN.DAT (borrowed) */
    const realmrun_vfs      *vfs;      /* VFS over the campaign dir (borrowed) */
    char scenario_root[64];            /* Table-A scenario root, default "SCENARIO" */

    /* linear episode-advance state (current episode, count, finished) */
    realmrun_campaign_progress progress;

    /* current-episode loaded state (valid only while episode_active) */
    int                 episode_active;
    realmrun_scenario  *scenario; /* OWNED while active (realmrun_scenario_open) */
    realmrun_game       game;     /* embedded running game for the episode */

    /* per-episode sidecars of the current episode */
    realmrun_campaign_sidecars sidecars; /* OPT/Rules/REWARD presence */
    realmrun_rules             rules;    /* typed Rules<i>.ini model (all-MISSING if absent) */
    int                        rules_present; /* 1 if Rules<i>.ini was found + parsed */
    realmrun_campaign_rules    campaign_rules;
    realmrun_campaign_reward   reward;   /* parsed REWARD<i>.DAT (9 x u16) */

    /* roster carried into the NEXT episode (captured on advance, applied on
     * start_episode; travels through the RRCP v2 progress blob) */
    realmrun_campaign_carry carry;
    /* Runtime-only mapping; not part of the RRCP wire format. */
    int gs_to_slot[REALMRUN_GAME_MAX_SIDES];
    int have_slot_map;
} realmrun_campaign_game;

/* Our own campaign-progress blob format (NOT the Warlords SAV). v2 adds the
 * carry-over roster after the v1 fields; v3 extends the per-hero carry records
 * with the learned skill tiers, the spell book, and the per-item EffectSlots
 * (+ .ITM rebind on apply); v4 appends the carry `reward_sides` bitmask (the
 * exact sides that earned the banked REWARD boxes; pre-v4 blobs load with 0
 * and fall back to the hero/treasury heuristic); v1/v2 blobs still load. */
#define REALMRUN_CAMPAIGN_GAME_SAVE_VERSION 4

/* Initialise a run over `campaign` (borrowed) resolved through `vfs` (borrowed,
 * rooted at the campaign directory). `scenario_root` is the Table-A scenario
 * root ("SCENARIO" when NULL/empty). Progress starts at episode 0; NO episode is
 * loaded yet. REALMRUN_E_INVALID on bad args / a scenario_root that overflows. */
realmrun_err realmrun_campaign_game_init(realmrun_campaign_game *cg,
                                         const realmrun_campaign *campaign,
                                         const realmrun_vfs *vfs,
                                         const char *scenario_root);

/* Start (load) the current episode: resolve its Table-A scenario dir through the
 * VFS, open it (scenario.h), build the embedded game from it with `cfg`
 * (the caller's seed/treasury/lookup/victory/codepatch), then detect the
 * per-episode sidecars, typed-load Rules<i>.ini into `rules`, parse the
 * measured REWARD<i>.DAT shape into `reward`, and APPLY the carry-over roster:
 * heroes in `cfg`'s pool whose name matches a carried hero get their
 * xp/level/AP/grant-watermark/item satchel restored, and each side's carried
 * treasury is added on top of cfg->start_treasury.
 *
 * REALMRUN_E_OVERRUN if the campaign is already finished; REALMRUN_E_INVALID if
 * an episode is already active (end/advance it first) or on bad args; otherwise
 * the scenario-open / game-init error. On failure nothing is left loaded. */
realmrun_err realmrun_campaign_game_start_episode(realmrun_campaign_game *cg,
                                                  const realmrun_game_config *cfg);

/* The running game for the current episode, or NULL if none is active. */
realmrun_game *realmrun_campaign_game_current(realmrun_campaign_game *cg);

/* Episode victory check: the winning side id (>=1) from the game's victory hook,
 * or -1 if the episode continues / no episode is active. */
int realmrun_campaign_game_episode_winner(const realmrun_campaign_game *cg);

/* Advance the campaign on an episode WIN: FIRST capture the carry-over roster
 * from the still-live episode game (winning side's heroes + treasury when the
 * victory hook reports a winner >= 1, otherwise every active side - the
 * force-win smoke path), plus the episode's banked REWARD boxes, THEN close the
 * game + scenario and step progress to the next episode (finished once past
 * the last). Does NOT auto-start the next episode (call start_episode again).
 * REALMRUN_E_OVERRUN if already finished, REALMRUN_E_INVALID on a NULL arg. */
realmrun_err realmrun_campaign_game_advance(realmrun_campaign_game *cg);

/* GUI-flow variant of the win advance for a game NOT owned by this handle
 * (e.g. a frontend-session game): captures the carry-over roster from `won`
 * (winning side when its victory hook reports a winner, else all active
 * sides), banks the current episode's REWARD boxes, and steps progress. No
 * internal episode may be active (use advance() then). Same error codes. */
realmrun_err realmrun_campaign_game_win_advance(realmrun_campaign_game *cg,
                                                const realmrun_game *won);

/* Applies a carry-over roster onto ANY game (the GUI applies the persisted
 * carry to its frontend-session game; the core flow applies it inside
 * start_episode). Heroes match by name; treasury adds are clamped. Restores
 * xp/level/AP/grant-watermark, the learned skill tiers + spell book (only onto
 * .HER-bound heroes, so a classless pool hero never ends up with tiers it
 * cannot have), and the item satchel; carried .ITM-bound items are re-bound
 * through the destination game's itm_records catalog when the stored index is
 * in range (authoritative EffectSlots after a campaign change), otherwise the
 * carried slots travel as-is. */
void realmrun_campaign_carry_apply(realmrun_game *g, const realmrun_campaign_carry *carry);

/* End the current episode WITHOUT advancing (a loss/resign, or giving up a
 * smoke run): close the game + scenario, leaving progress on the same episode.
 * Safe when no episode is active. */
void realmrun_campaign_game_end_episode(realmrun_campaign_game *cg);

/* 1 once every episode has been advanced past (campaign complete), else 0. */
int realmrun_campaign_game_finished(const realmrun_campaign_game *cg);

/* Release any owned episode resources (scenario handle + game fog) and drop the
 * borrowed references. Safe on a zeroed handle. */
void realmrun_campaign_game_free(realmrun_campaign_game *cg);

/* --- progress blob (RRCP v1) - our own format, bounds-checked ------------- */

/* Fixed byte size of an RRCP v1 progress blob. */
size_t realmrun_campaign_game_progress_size(void);

/* EXACT byte size the v2 progress_save would write for `cg`'s current
 * carry-over (<= progress_size(); deterministic, no writing). Savegame
 * section planners use this so strict wl == len writers stay exact. */
size_t realmrun_campaign_game_progress_len(const realmrun_campaign_game *cg);

/* Serialise `cg`'s progress (campaign code + count + current) into `buf`
 * (capacity `cap`); *out_len (if non-NULL) gets the bytes written.
 * REALMRUN_E_OVERRUN if cap is too small, REALMRUN_E_INVALID on bad args. */
realmrun_err realmrun_campaign_game_progress_save(const realmrun_campaign_game *cg,
                                                  uint8_t *buf, size_t cap,
                                                  size_t *out_len);

/* Restore progress saved by realmrun_campaign_game_progress_save into `cg`.
 * Validates magic, version, and that count (1..10) and current (<=count) are in
 * range; when `cg` already has a campaign attached, the stored code + count must
 * also match it (else REALMRUN_E_INVALID). Bad magic/range/identity ->
 * REALMRUN_E_INVALID, short blob -> REALMRUN_E_TRUNCATED, newer version ->
 * REALMRUN_E_UNSUPPORTED. The in-flight episode game is not touched. */
realmrun_err realmrun_campaign_game_progress_load(realmrun_campaign_game *cg,
                                                  const uint8_t *buf, size_t len);

#endif
