/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_AI_H
#define REALMRUN_AI_H

#include <stddef.h>
#include <stdint.h>
#include "error.h"
#include "diplomacy.h"
#include "game.h"
#include "movement.h"
#include "rng.h"
#include "ruin_search.h"

/* Headless, deterministic AI player (T-M6-03a..03f + T-M6-03 parity update
 * consuming FORMATS.md §"Original AI behaviour spec (S-M6-02)", MASTER-PLAN
 * T-M6-03).
 * Pure C11, no SDL, no heap in the turn path: this module's own scratch is a
 * fixed automatic path buffer and an optional automatic cost table, both on the
 * stack. The path finder's working block is the one allocation left; pass
 * cfg.path_scratch (a caller-owned realmrun_path_scratch, movement.h) to route
 * every query through realmrun_path_find_scratch and make the turn fully
 * heap-free. With cfg.path_scratch NULL the finder falls back to the allocating
 * realmrun_path_find per query (same results, not heap-free).
 *
 * =================== S-M6-02 PARITY vs (?) OWN CHOICES ====================
 * Clean-room implementation from FORMATS.md §"Original AI behaviour spec
 * (S-M6-02)" (LEGAL.md §3/§4, D-012; no decompilation of Darklord.exe).
 * High/Medium-confidence observable targets implemented per AI level 1..3
 * (`Knight` = 1, `Lord` = 2, `Warlord` = 3):
 *   - Target 1 (S-M6-02 §3 / §9, High; supersedes provisional T-M6-03a/03b/03f
 *     d1 rules): All three levels (`Knight` d1, `Lord` d2, `Warlord` d3) can
 *     declare war, target hostile (`WAR` / enemy and neutral) cities, and
 *     attack foreign-defended targets. Neutral-city expansion pace and combat
 *     conservatism are differentiated across levels 1..3 (`Warlord` d3 expands
 *     across neutral cities with all stacks in parallel; `Lord` d2 caps per-turn
 *     neutral-expansion tasks to primary/secondary fronts; `Knight` d1 caps
 *     per-turn neutral-expansion tasks to 1 stack so extra adjacent neutrals are
 *     left uncaptured longer, and requires a 2:1 combat-strength advantage to
 *     attack a defended city). A neutral task is counted only when a stack
 *     actually advances toward or attacks/captures that neutral city this turn,
 *     and at most one stack may claim a given neutral city per turn. The exact
 *     internal branch formula in Darklord.exe (task-cap vs activation
 *     probability vs combat-odds threshold) is `(?)` and documented below as an
 *     own choice.
 *   - Target 2 (S-M6-02 §6 / §9, High): Single-enemy war preference & 1-on-1 war
 *     partitioning. Computer sides declare at most one war per turn and skip
 *     unprovoked war declarations when `side` is already at `WAR` with any
 *     active/populated side or when the candidate rival `m` is already at `WAR`
 *     with any active/populated side.
 *   - Target 3 (S-M6-02 §6 / §9, High; supersedes provisional T-M6-03f `ire < 5`
 *     band check): Computer sides offer or accept alliances ONLY when
 *     disposition `ire == 0` (`REALMRUN_AI_ALLY_IRE_MAX = 0`) in both vanilla
 *     and W3CP (`ire` 1..4 in vanilla UI band 0 is rejected).
 *   - Target 4 (S-M6-02 §6 / §9, High): Computer sides at war accept/offer peace
 *     when ire is in a low band (`<= REALMRUN_AI_PEACE_IRE_BAND_MAX`, `(?)`) or
 *     offer peace when losing (`REALMRUN_AI_LOSING_RATIO`, `(?)`).
 *   - Target 5 (S-M6-02 §6 / §9, High; ordering `(?))`: AI stacks never target
 *     or attack `PEACE` or `ALLIED` cities/defenders during `realmrun_ai_take_turn`;
 *     `realmrun_diplo_game_on_attack` transitions to `WAR` + treachery on direct
 *     attacks; `realmrun_ai_diplo_policy` runs after `realmrun_ai_take_turn` in
 *     `realmrun_session_ai_turn` (whether original AI evaluates war declarations
 *     before stack movement on the same turn is `(?)`).
 *   - Target 6 (S-M6-02 §2 / §9, High): Immediate Turn-1 and continuous army
 *     production in all idle owned cities (`T-M6-03a`).
 *   - Target 7 (S-M6-02 §8 / §9, High): Headless AI turn budget <= 2 s/turn via
 *     single-flood pathfinding (`T-M6-03c`).
 *   - Note on W3CP `F-07` (`ai-skills`, S-M6-02 §4 & S-M5-W3CP-b Q4, High;
 *     BACKLOG 12f): hero skill/spell upgrade weight and randomness helpers live
 *     in `src/core/codepatch_misc.h` (`realmrun_move_upgrade_weight`,
 *     `realmrun_warding_upgrade_weight`, `realmrun_caster_spell_upgrade_weight`,
 *     `realmrun_randomize_upgrade_weight`); `ai.{c,h}` keeps no duplicates.
 *
 * Unproven internal formulas left as documented `(?)` own choices (never claimed
 * as original parity):
 *   - Exact internal per-level formula (task-cap vs stack-activation probability
 *     vs combat-odds threshold), SIDES.DAT default control-level field encoding,
 *     and automatic personality trait preference table (`S-M6-02` §1, §3 `(?)`).
 *   - Exact production slot scoring formula, city-upgrade / slot-unlock /
 *     vectoring front-selection heuristics and code constants, and capture
 *     disposition (occupy vs pillage/sack/raze) & rebuild thresholds (`S-M6-02`
 *     §2 `(?)`).
 *   - Exact 14 stack-task and 14 stack-role scoring weights, A-grade non-hero
 *     stack promotion and slow-unit stripping thresholds, hidden-map scouting
 *     search weights, and victory-objective targeting weights (`S-M6-02` §3 `(?)`).
 *   - Unpatched hero skill base weights, sustained overland spellcasting gate at
 *     Knight (level 1), vanilla peace-eligibility ire threshold vs military
 *     ratio, unprovoked war-declaration strength/ire formula & pre- vs post-move
 *     ordering, surrender/resignation ratios, and idle-unit disband reserve-gold
 *     floor / turn count (`S-M6-02` §4–§7, §9 `(?)`).
 *
 * Determinism. The AI iterates in fixed index order (cities ascending, then the
 * stack pool ascending) and breaks every tie by the lowest index. Production and
 * movement draw NOTHING from the rng; only a stack-vs-stack attack (resolved
 * through the game's rng, game.h) consumes it. The whole run is a pure function of the game state + the rng
 * stream, so two same-seed games driven by this AI save byte-identical blobs
 * (game.h). When no attack is launched (e.g. a NULL rng), the turn result is
 * additionally seed-independent.
 *
 * Turn bracketing. realmrun_ai_take_turn only ACTS for a side; it does not begin
 * or end the turn. The caller brackets it with the existing turn loop:
 *     realmrun_game_begin_turn(g);      // income, production delivery, move refresh, fog
 *     realmrun_ai_take_turn(g, g->current, &cfg, &g->rng, &report);
 *     realmrun_game_end_turn(g);        // elimination + victory + advance
 * Production selected this turn is ticked by the NEXT begin_turn, as in hotseat.
 *
 * ------------------------------- heuristics -------------------------------
 * Production (S-M6-02 §2 / §9 Target 6; slot scoring (?)). For each owned city
 * with no production selected and at least one produced-army tag, select a slot
 * (idle-city production, requirement T-M6-03a):
 *   - difficulty 1 (`Knight`) and 2 (`Lord`): the CHEAPEST tag by the game's
 *     injected unit cost (realmrun_unit_lookup; NULL => neutral placeholder, all
 *     equal => slot 0);
 *   - difficulty 3 (`Warlord`): the MOST EXPENSIVE tag (favours stronger armies).
 * Ties break to the lowest slot index. Cities already producing are left alone.
 *
 * Targeting + movement (S-M6-02 §3 / §9 Targets 1 & 5). Each owned stack heads
 * for the nearest reachable hostile NON-OWNED city (neutral or enemy-owned when
 * `cfg.diplo` is NULL; neutral or `WAR`-owned when `cfg.diplo` is non-NULL,
 * never `PEACE` or `ALLIED`), travelling as its own move type, subject to the
 * per-turn neutral-city expansion task cap `realmrun_ai_neutral_task_cap` (?):
 *   - difficulty 1 (`Knight`): at most `REALMRUN_AI_D1_NEUTRAL_TASK_CAP` (1)
 *     stack per turn is assigned to advance on a neutral city (extra stacks
 *     leave adjacent neutrals uncaptured longer, pursuing only `WAR` enemy
 *     cities if any);
 *   - difficulty 2 (`Lord`): at most `REALMRUN_AI_D2_NEUTRAL_TASK_CAP` (2)
 *     stacks per turn advance on neutral cities;
 *   - difficulty 3 (`Warlord`): `REALMRUN_AI_D3_NEUTRAL_TASK_CAP` (0 = unlimited)
 *     — all stacks advance on neutral or `WAR` cities in parallel.
 * A neutral expansion task is counted only when the stack actually advances
 * toward or attacks/captures that neutral city this turn (a stack with 0 move
 * points, blocked before moving, or holding back due to combat odds does not
 * consume a task), and at most one stack may claim a given neutral city per
 * turn (subsequent stacks skip neutral cities already acted on this turn).
 * "Nearest" = least total path cost (realmrun_path_find over the AI cost table);
 * ties break to the lowest city index; a target with no path (or a path longer
 * than REALMRUN_AI_MAX_PATH) is skipped. The stack then advances along that path
 * as far as this turn's move points allow (realmrun_path_turn_reach), spending
 * exactly the enter cost of the steps taken — one advance per stack per turn. It
 * NEVER steps onto an impassable tile: the path finder excludes impassable tiles
 * and a step is taken only when its full enter cost fits the remaining budget.
 *
 * Capture. If a stack ends its move standing on a non-owned target city tile and
 * NO foreign (non-`side`) stack occupies that tile, it captures the city
 * (realmrun_game_capture_city; occupy disposition, raze/pillage/sack thresholds
 * stay (?)).
 *
 * Peace, alliance, and war policy (T-M6-03e / T-M6-03f + S-M6-02 §6 / §9
 * Targets 1–5, realmrun_ai_peace_policy and realmrun_ai_diplo_policy). Driven
 * entirely by `diplomacy.h` state + the public game city/stack counters -- no
 * RNG, no heap, independent of fog, evaluated in three sequential passes over
 * sides `1 .. diplo->side_count - 1` so peace resolution, shared-war checks,
 * and war declarations do not depend on rival side-index ordering:
 *   - Pass 1, WAR pairs (03e peace logic, Target 4, any difficulty): `side`
 *     ACCEPTS a pending peace offer from `m`
 *     (realmrun_diplo_peace_offer_pending(diplo, m, side)) when `side`'s own
 *     ire toward `m` is low (REALMRUN_AI_PEACE_IRE_BAND_MAX, (?)); otherwise it
 *     leaves the offer pending. If still at war, `side` OFFERS `m` peace
 *     (realmrun_diplo_offer_peace) when its ire toward `m` is low OR `side` is
 *     clearly losing to `m` (REALMRUN_AI_LOSING_RATIO, (?)). Any `m` that began
 *     the policy call at `WAR` is recorded as `was_war[m]` and skipped in
 *     Passes 2–3 on the same turn.
 *   - Pass 2, PEACE pairs, (a) alliance (Target 3, High, any difficulty;
 *     supersedes T-M6-03f `ire < 5`): for each `m` that began the policy call
 *     at `PEACE`, `side` ACCEPTS a pending alliance offer from `m`
 *     (realmrun_diplo_offer_pending(diplo, m, side)) ONLY when `side`'s own ire
 *     toward `m` is `0` (`realmrun_diplo_disposition(diplo, side, m) <=
 *     REALMRUN_AI_ALLY_IRE_MAX`, where `REALMRUN_AI_ALLY_IRE_MAX == 0`), forming
 *     an alliance via realmrun_diplo_ally. Otherwise, if still at PEACE, `side`
 *     OFFERS alliance to `m` (realmrun_diplo_offer_alliance) when `side`'s own
 *     ire toward `m` is `0` AND both `side` and `m` share at least one common
 *     WAR enemy `e` (after Pass 1 peace resolutions).
 *   - Pass 3, PEACE pairs, (b) war declaration (Targets 1 & 2, High, all AI
 *     levels 1..3 in `realmrun_ai_diplo_policy`; `realmrun_ai_peace_policy`
 *     remains the no-war peace/alliance subset): when `side` is NOT already at
 *     `WAR` with any active/populated side after Pass 1, `side` DECLARES WAR
 *     (realmrun_diplo_declare_war) on the first `m` (in ascending side order)
 *     that began the call at `PEACE` (never `ALLIED` or `was_war[m]`), is
 *     active/populated, is NOT itself already at `WAR` with any active/populated
 *     side (Target 2 single-enemy war preference & 1-on-1 war partitioning), has
 *     no peace offer pending in either direction, has `side`'s own ire toward
 *     `m` in the top band (REALMRUN_AI_WAR_IRE_BAND_MIN, (?), band 8), AND has
 *     `side`'s own strength (cities + live army units) at least
 *     REALMRUN_AI_WAR_RATIO ((?), 2) times `m`'s, at most ONE war declaration
 *     per AI turn.
 *   - Post-peace no-new-saved-state rule (03f, (?)): `realmrun_diplo_state`
 *     carries no round timestamp (diplomacy.h and savegame layout are frozen).
 *     Same-turn peace->war is prevented structurally because any `m` at `WAR`
 *     in Pass 1 is marked `was_war[m]` and skipped in Passes 2–3, and war is
 *     never declared while a peace offer is pending; previous-round peace->war
 *     is prevented without extra saved state by the hysteresis between peace
 *     (band <= 1 or losing 1:2, plus end-turn disposition recompute dropping
 *     the +10 war term) and war (band 8 AND winning 2:1).
 * realmrun_session_ai_turn is the only session wiring point: it calls
 * realmrun_ai_diplo_policy only after realmrun_ai_take_turn succeeds, and only
 * ever for the side it is driving as AI (Target 5, pre- vs post-move ordering
 * stays (?)).
 *
 * Attack (T-M6-03b + S-M6-02 §3 / §9 Target 1). When a stack halts 8-neighbour
 * adjacent to a foreign-DEFENDED target city (a foreign hostile stack on the
 * city tile) and `rng` is non-NULL, it ATTACKS when the stack's own combat
 * strength sum is >= the defender's multiplied by `realmrun_ai_attack_strength_ratio`
 * (`REALMRUN_AI_D1_ATTACK_RATIO` = 2 at `Knight` d1; `REALMRUN_AI_D2_ATTACK_RATIO`
 * = `REALMRUN_AI_D3_ATTACK_RATIO` = 1 at `Lord` d2 and `Warlord` d3, (?) own
 * per-level threshold; unit strength is unit count x REALMRUN_GAME_UNIT_STRENGTH).
 * The attack goes through the additive realmrun_game_attack bridge (game.h):
 * combat is resolved from the live stacks with the game rng, the losing stack is
 * destroyed, and a win over the last defender rolls into a city capture. An
 * attack (win or loss) counts as `attacks`, not `blocked`; a win that captures
 * also bumps `cities_captured`. A stack too weak to meet its level's ratio (or
 * with a NULL rng, or blocked by a PEACE/ALLIED defender) reports `blocked`. */

/* Difficulty levels 1..3 (S-M6-02 §1: Knight, Lord, Warlord); clamped into range. */
#define REALMRUN_AI_DIFFICULTY_MIN 1
#define REALMRUN_AI_DIFFICULTY_MAX 3
#define REALMRUN_AI_LEVEL_KNIGHT   1
#define REALMRUN_AI_LEVEL_LORD     2
#define REALMRUN_AI_LEVEL_WARLORD  3

/* (?) S-M6-02 §3 / §9 Target 1 own choice: per-turn neutral-city expansion task
 * cap by AI level (0 = unlimited). Differentiates multi-stack neutral clearing
 * across Knight (1), Lord (2), and Warlord (0 = unlimited). */
#define REALMRUN_AI_D1_NEUTRAL_TASK_CAP 1
#define REALMRUN_AI_D2_NEUTRAL_TASK_CAP 2
#define REALMRUN_AI_D3_NEUTRAL_TASK_CAP 0

/* (?) S-M6-02 §3 / §9 Target 1 own choice: minimum attacker-to-defender combat
 * strength multiple required to attack a defended target city by AI level. */
#define REALMRUN_AI_D1_ATTACK_RATIO 2
#define REALMRUN_AI_D2_ATTACK_RATIO 1
#define REALMRUN_AI_D3_ATTACK_RATIO 1

/* (?) Fixed path scratch bound. A per-turn automatic buffer, not a measured
 * value: a target whose least-cost path needs more than this many tiles is
 * treated as unreachable for AI purposes this turn. Generous for the measured
 * map sizes; raise it if a scenario ever needs a longer single route. */
#define REALMRUN_AI_MAX_PATH 4096

/* (?) T-M6-03e / S-M6-02 §9 Target 4 peace-policy thresholds -- see
 * realmrun_ai_peace_policy below. */
/* (?) "Low ire" = realmrun_diplo_band(ire) <= this (band 1, ire < 10). */
#define REALMRUN_AI_PEACE_IRE_BAND_MAX 1
/* (?) "Clearly losing to `other`" = other's (cities + live army units) total is
 * at least this many times `side`'s own total, and `other`'s total is > 0 (so a
 * 0-vs-0 standoff never counts as losing). */
#define REALMRUN_AI_LOSING_RATIO 2

/* S-M6-02 §6 / §9 Target 3 (High; supersedes T-M6-03f ire < 5 band gate) &
 * (?) war-declaration thresholds -- see realmrun_ai_diplo_policy below. */
/* Exact disposition ire ceiling for alliance accept/offer in both vanilla and
 * W3CP (`ire == 0`, FORMATS §S-M5-W3CP F-03 & §S-M6-02 §6 / §9 Target 3). */
#define REALMRUN_AI_ALLY_IRE_MAX 0
/* Legacy alias retained for source compatibility. */
#define REALMRUN_AI_ALLY_IRE_BAND_MAX 0
/* (?) "Top ire band" required to declare war = realmrun_diplo_band(ire) >=
 * this (band 8, ire >= 90, "Extreme Distrust" in FORMATS F-03). */
#define REALMRUN_AI_WAR_IRE_BAND_MIN (REALMRUN_DIPLO_BAND_COUNT - 1)
/* (?) War-declaration strength multiple: `side`'s own (cities + live army
 * units) total must be positive and at least this many times the PEACE
 * neighbour's total. */
#define REALMRUN_AI_WAR_RATIO 2

typedef struct {
    int difficulty; /* 1..3 (clamped: Knight=1, Lord=2, Warlord=3) */
    const realmrun_move_cost_table *costs; /* movement costs; NULL => neutral placeholder */
    /* Optional caller-owned path-finder scratch (movement.h). When non-NULL and
     * sized for the map/cost table (realmrun_path_scratch_bytes over the stacks'
     * move types), the whole turn performs ZERO heap allocation — every path query
     * runs through realmrun_path_find_scratch. When NULL, each query falls back to
     * realmrun_path_find, which allocates and frees its own block internally; the
     * turn still behaves identically, it just is not heap-free. A NULL or too-small
     * scratch is rejected UP FRONT: take_turn returns REALMRUN_E_NOMEM with the
     * game state untouched, report zeroed (never silently misread as "every target
     * unreachable"), so size it for the map and cost table over every move type
     * (realmrun_path_scratch_bytes). */
    realmrun_path_scratch *path_scratch;
    /* T-M6-03d + S-M6-02 §9 Targets 1 & 5:
     * NULL preserves the baseline exactly. When non-NULL, all AI levels 1..3
     * target only WAR sides and neutral, and never attack PEACE/ALLIED stacks,
     * including defenders of neutral/war cities.
     * Borrowed read-only state; no allocation or diplomatic mutation. */
    const realmrun_diplo_state *diplo;
    /* (?) Own event seam: once after each successful attack (including losses),
     * with the first foreign defender's side captured BEFORE combat. NULL keeps
     * baseline behavior and RNG/save bytes unchanged. Result is borrowed only
     * during the call; callbacks must not mutate the game or reenter the AI. */
    void (*on_attack)(void *ctx, int attacker_side, int defender_side,
                      const realmrun_game_attack_result *r);
    void *on_attack_ctx;
    /* P1-AI-WIRE UI seam: fired right BEFORE the live attack resolves, with
     * the exact combatant stack indices, so a frontend can snapshot the two
     * stacks plus the rng state and replay a faithful battle screen once
     * on_attack delivers the outcome. NULL keeps baseline behavior and
     * RNG/save bytes unchanged. Callbacks must not mutate the game or
     * reenter the AI. */
    void (*on_battle)(void *ctx, int attacker_stack, int defender_stack);
    void *on_battle_ctx;
    /* P1-AI-WIRE UI seam: fired for each tile a stack traverses this turn
     * (including its landing tile), with the stack positioned on that tile,
     * so frontend-layer per-tile effects the core cannot see (ground items,
     * ruin/step events) run exactly like a stepwise walk. NULL keeps the
     * baseline single-hop move and RNG/save bytes unchanged; callbacks must
     * not reenter the AI. */
    void (*on_move)(void *ctx, int side, int stack_idx, unsigned x, unsigned y);
    void *on_move_ctx;
    /* Optional UI seam: fired right after an AI stack searches a ruin at (x, y)
     * so frontends can record search-time fog visibility before later actions
     * in the same AI turn change sight. NULL preserves baseline behavior. */
    void (*on_ruin_search)(void *ctx, int side, int stack_idx, unsigned x, unsigned y);
    void *on_ruin_search_ctx;
    /* Optional hook for named Sage ruins: if non-NULL and returns non-zero,
     * the hook resolved and marked the Sage ruin itself (skipping generic
     * realmrun_ruin_search_apply). NULL preserves baseline behavior. */
    int (*on_sage_ruin)(void *ctx, int side, int stack_idx, int ruin_idx);
    void *on_sage_ruin_ctx;
    int use_slot0; /* 1 on live TERRAIN.DAT scenarios using slot0 cost lookup */
    const realmrun_scenario *scn;
    realmrun_ruin_search_state *ruin_search;
    realmrun_diplo_state *diplo_mut;
    /* Optional same-thread cooperative cancellation flag checked between AI
     * stack/attack steps. Must only be written synchronously on the same
     * thread running realmrun_ai_take_turn (e.g. from an on_attack callback
     * when the GUI receives SDL_QUIT). When non-zero, the turn stops early
     * and sets out_report->aborted = 1. NULL preserves baseline behavior. */
    const int *abort_flag;
    /* Optional same-thread, non-blocking event pump called periodically during
     * per-stack/target planning. It may set *abort_flag to 1 to stop the turn;
     * it must not reenter the AI. NULL leaves behavior and RNG/save bytes
     * unchanged. */
    void (*on_think)(void *ctx);
    void *on_think_ctx;
} realmrun_ai_config;

/* What the AI did this turn (per-side action tally for the headless sim / tests). */
typedef struct {
    int production_selected; /* idle owned cities given a production order */
    int stacks_moved;        /* stacks that advanced at least one tile */
    int cities_captured;     /* non-owned cities captured */
    int blocked;             /* stacks that reached a defended target but did not fight */
    int attacks;             /* stack-vs-stack attacks launched (T-M6-03b, S-M6-02) */
    int aborted; /* 1 if abort_flag stopped the turn early; 0 on completion */
} realmrun_ai_report;

/* Total discrete actions in `r` (production + moves + captures + blocked
 * attempts + attacks); 0 for a NULL report. The headless sim prints this as the
 * per-turn AI action count. */
int realmrun_ai_report_actions(const realmrun_ai_report *r);

/* Per-level neutral-city expansion task cap (0 = unlimited) and minimum
 * attacker-to-defender combat strength multiple for `difficulty` (clamped 1..3;
 * (?) own heuristics implementing S-M6-02 §3 / §9 Target 1). */
int realmrun_ai_neutral_task_cap(int difficulty);
int realmrun_ai_attack_strength_ratio(int difficulty);

/* Play `side`'s already-begun turn with the AI (see the heuristics above).
 * `cfg` may be NULL (difficulty 1, neutral cost table); `rng` may be NULL
 * (production/movement draw nothing from it; a NULL rng also disables attacks,
 * which fall back to `blocked`); `out_report`, when non-NULL, is filled with
 * the action tally (zeroed first, so it is valid even on an early return).
 *
 * REALMRUN_E_INVALID on a NULL game or a `side` outside the player range
 * (1 .. side_count-1; neutral 0 is rejected). REALMRUN_E_NOMEM if cfg supplies a
 * path_scratch that is NULL-backed or too small for the map/cost table (checked
 * before any mutation, so the game state is untouched and the report stays
 * zeroed). An
 * inactive or empty side is a valid no-op (ends with every counter 0).
 * REALMRUN_OK otherwise. */
realmrun_err realmrun_ai_take_turn(realmrun_game *g, int side,
                                   const realmrun_ai_config *cfg,
                                   realmrun_rng *rng,
                                   realmrun_ai_report *out_report);

/* T-M6-03e / T-M6-03f + S-M6-02 §6 / §9 Targets 1–5 AI diplomacy policy for
 * `side` (see the design note above) -- mutates `diplo` (peace accept/offer,
 * alliance accept/offer at `ire == 0`, and in `realmrun_ai_diplo_policy` across
 * all AI levels 1..3 at most one war declaration when not already at `WAR` with
 * any active side), never `g` (`g` is read-only, used only for the
 * city/army-count strength and active-side metrics). Deterministic: fixed
 * ascending side order, no rng, no heap, independent of fog. NULL `diplo`, or
 * `side` NEUTRAL/out of [1, diplo->side_count), is a no-op. `g` may be NULL:
 * the strength-ratio triggers (losing peace offer and war declaration) are then
 * never true while ire-based peace/alliance logic still runs.
 *
 * realmrun_ai_peace_policy is preserved with its 3-argument signature and runs
 * the peace/alliance-only (no war declaration) subset of realmrun_ai_diplo_policy. */
void realmrun_ai_peace_policy(const realmrun_game *g, int side,
                              realmrun_diplo_state *diplo);
void realmrun_ai_diplo_policy(const realmrun_game *g, int side, int difficulty,
                              realmrun_diplo_state *diplo);

/* ------------------------------------------------------------------ */
/* AI hero skill/spell learning & spell casting (12-wire2: W3CP        */
/* "Warlords III Code Patch by trixy" F-05, F-06, F-07)                */
/* ------------------------------------------------------------------ */

/* (?) Neutral default upgrade weight multiplier for `.HER` skill effect codes
 * outside Move (7/17), Warding (23/50/51), and Learn Spell (20) (FORMATS
 * §S-M5-W3CP-b Q4 notes unpatched skill multipliers are Darklord.exe-only). */
#define REALMRUN_AI_SKILL_DEFAULT_MULT 10

/* Return the 1-based tier (1..REALMRUN_HERO_LEVELS) of the next unlearned
 * non-empty `.HER` skill slot on `h`, or 0 if `h` is NULL, has no class, or
 * all active tiers are already learned. */
int realmrun_ai_hero_next_tier(const realmrun_hero *h);

/* Free-order AI pick matching the original level-up screen: among ALL
 * unlearned non-empty `.HER` slots whose AP cost (1..4) fits `h->ap`, return
 * the 1-based tier with the highest `realmrun_ai_hero_skill_weight` (ties keep
 * the lower tier), writing that weight to `out_weight` when non-NULL. Returns
 * 0 when nothing is affordable (the AP stays banked for later levels). */
int realmrun_ai_hero_best_affordable_tier(const realmrun_hero *h, int hero_move,
                                          uint16_t warding_bits,
                                          const realmrun_spl *spells,
                                          const char *const *spell_stems,
                                          size_t spell_count,
                                          const realmrun_codepatch *cfg,
                                          realmrun_rng *rng, int *out_weight);

/* Pre-randomization AI upgrade weight for a `.HER` skill `slot` under `cfg`
 * ("Warlords III Code Patch by trixy", F-07 `ai-skills` + F-05
 * `spell-weighing-bug`, FORMATS §S-M5-W3CP-b Q4):
 *   - Empty slot (`effect_code == 0`): 0;
 *   - Movement (`REALMRUN_EFFECT_PERSONAL_MOVE` 7 / `GROUP_MOVE` 17):
 *     `realmrun_move_upgrade_weight(cfg, base, hero_move)` (`15/10/5` vanilla
 *     at `<15 / 15..18 / >=19` vs `7/4/2` F-07 at `<20 / 20..29 / >=30`);
 *   - Warding (`REALMRUN_EFFECT_PERSONAL_RESIST` 23 / `GROUP_WALLS` 52):
 *     `realmrun_warding_upgrade_weight_from_bits(cfg, base,
 *     warding_bits)` (`6/5/3` vanilla across tiers `0..2` vs flat `5` F-07);
 *   - Learn Spell (`REALMRUN_EFFECT_LEARN_SPELL` 20): looks up `slot->ref_code`
 *     in `spells[0..spell_count-1]` (matching `spell_stems[i]` when non-NULL,
 *     else `spells[i].name`) to get `spell_base = realmrun_spell_ai_weight`
 *     (which itself honours F-05 empty-slot weight 0; fallback `1` when not
 *     found) and scales by `realmrun_caster_spell_upgrade_weight(cfg,
 *     spell_base)` (`20x` vanilla vs `10x` F-07);
 *   - Other active skills: `base * REALMRUN_AI_SKILL_DEFAULT_MULT` (`(?)`). */
int realmrun_ai_hero_skill_base_weight(const realmrun_effect_slot *slot,
                                       int hero_move, uint16_t warding_bits,
                                       const realmrun_spl *spells,
                                       const char *const *spell_stems,
                                       size_t spell_count,
                                       const realmrun_codepatch *cfg);

/* Randomized AI upgrade weight for `slot` under `cfg` and `rng` (F-07
 * `ai-skills`): computes `realmrun_ai_hero_skill_base_weight` and applies
 * `realmrun_randomize_upgrade_weight(cfg, w, rng)` (vanilla `81..120%` clamped
 * `>= 1`; F-07 `w + (1d21 - 11)` clamped `>= 0`; neutral roll when `rng` is
 * NULL). */
int realmrun_ai_hero_skill_weight(const realmrun_effect_slot *slot,
                                  int hero_move, uint16_t warding_bits,
                                  const realmrun_spl *spells,
                                  const char *const *spell_stems,
                                  size_t spell_count,
                                  const realmrun_codepatch *cfg,
                                  realmrun_rng *rng);

/* Spend `h->ap` on the highest-weighted affordable unlearned `.HER` skill or
 * spell slot (ANY tier, free order, via `realmrun_ai_hero_best_affordable_tier`
 * and `realmrun_hero_learn_skill_free`) while the randomized upgrade weight is
 * `> 0` and `>= min_weight`; otherwise the remaining AP is banked for later
 * levels, as in the original. Updates `hero_move` as movement skills are
 * learned. Returns the number of skills learned. */
int realmrun_ai_hero_learn_skills(realmrun_hero *h, int hero_move,
                                  uint16_t warding_bits, int min_weight,
                                  const realmrun_spl *spells,
                                  const char *const *spell_stems,
                                  size_t spell_count,
                                  const realmrun_codepatch *cfg,
                                  realmrun_rng *rng);

/* Evaluate every affordable unlearned `.HER` skill/spell slot (free order)
 * across all heroes of `side`
 * in `g->heroes[0..g->hero_count-1]` using `realmrun_ai_hero_skill_weight`
 * (F-07 `ai-skills` + F-05 `spell-weighing-bug`), pick the highest-scoring
 * hero (`weight > 0 && weight >= g->ai_skill_min_weight`), and purchase that
 * slot via `realmrun_hero_learn_skill_free`. Writes the winning hero index, 1-based
 * tier, and randomized weight to `out_hero_id`/`out_tier`/`out_weight` when
 * non-NULL. Returns REALMRUN_OK if a skill was learned, REALMRUN_E_NOT_FOUND
 * if no hero had an eligible/affordable tier, or REALMRUN_E_INVALID on bad args. */
realmrun_err realmrun_ai_side_learn_best_skill(realmrun_game *g, int side,
                                               realmrun_rng *rng,
                                               int *out_hero_id, int *out_tier,
                                               int *out_weight);

/* Pick the highest-weighted affordable spell from `spells[0..spell_count-1]`
 * for `hero` (when `hero != NULL && hero->has_class`, restricted to spells in
 * `hero`'s spellbook via `realmrun_hero_knows_spell` against `spell_stems[i]`
 * or `spells[i].name`) with `mana_cost <= available_mana`, scored via
 * `realmrun_spell_ai_weight` / `realmrun_spell_ai_slot_weight` (W3CP F-05
 * `spell-weighing-bug`: empty slots weigh 0 under F-05 vs
 * `REALMRUN_SPELL_AI_EMPTY_VANILLA_WEIGHT` in vanilla). Returns the best spell
 * index (`0 .. spell_count - 1`) or `-1` if none is eligible. */
int realmrun_ai_pick_spell(const realmrun_hero *hero,
                           const realmrun_spl *spells,
                           const char *const *spell_stems,
                           size_t spell_count, int available_mana,
                           const realmrun_codepatch *cfg, int *out_weight);

/* Select the highest-weighted affordable spell for `side` (and `hero_id` when
 * `g->heroes` is attached) via `realmrun_ai_pick_spell` (F-05) and cast it at
 * `(target_x, target_y)` via `realmrun_game_cast_spell` (F-06 amplification).
 * Returns REALMRUN_OK on a successful cast, REALMRUN_E_NOT_FOUND when no spell
 * can be cast, or an error code from `realmrun_game_cast_spell`. */
realmrun_err realmrun_ai_cast_best_spell(realmrun_game *g, int side,
                                         int hero_id,
                                         unsigned target_x, unsigned target_y,
                                         int *out_spell_idx,
                                         realmrun_spell_cast_result *out_result);

#endif
