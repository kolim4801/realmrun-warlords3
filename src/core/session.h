/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_SESSION_H
#define REALMRUN_SESSION_H
#include "game.h"
#include "history.h"
#include "ai.h"
#include "diplomacy.h"
#include "campaign_game.h"
#include "seats.h"
#include "savegame.h"

/* Caller-owned aggregate. Zero-initialize before init/load; free before re-init.
 * Map, callbacks and codepatch are borrowed and must outlive the session.
 * `campaign` is an optional borrowed campaign-progress owner (NULL default,
 * set via realmrun_session_attach_campaign): when attached, save/load carry
 * its progress alongside the session; the in-flight episode game inside
 * `campaign` stays a separate game from `game` (T-M6-04d; no merge in this
 * slice). `seats` is an optional borrowed seat manager (NULL default, set via
 * realmrun_session_attach_seats, T-M4-06): when attached, save/load carry the
 * optional RRSV_SEC_SEATS section and turn-start/end/resign hooks update it.
 * Pure C11; no heap on attack/end-turn. AI uses caller scratch or the
 * allocating fallback. */
typedef struct {
    realmrun_game game;
    realmrun_diplo_state diplomacy;
    realmrun_history history;
    const realmrun_codepatch *codepatch;
    realmrun_campaign_game *campaign;
    realmrun_seats *seats;
} realmrun_session;
realmrun_err realmrun_session_init(realmrun_session *s,
    const realmrun_scenario *scenario, const realmrun_game_config *cfg);
/* Read-only pre-check for realmrun_session_attack(): returns REALMRUN_OK if
 * all session, attacker, adjacency, and visible-defender preconditions hold,
 * or REALMRUN_E_INVALID otherwise (no state mutation). */
realmrun_err realmrun_session_can_attack(const realmrun_session *s,
                                         int attacker,
                                         unsigned x, unsigned y);
/* Uses the game's RNG. On error both states and RNG remain unchanged;
 * result is zeroed, as with game_attack. */
realmrun_err realmrun_session_attack(realmrun_session *s, int attacker,
    unsigned x, unsigned y, realmrun_game_attack_result *result);
/* AI turn policy (T-M6-03d..03f + S-M6-02 §9 Targets 1–5): act for the current
 * side with live diplomacy and game RNG; feed successful non-neutral attacks
 * to diplomacy. Does not begin/end a turn. costs/scratch/out may be NULL, as in
 * ai_take_turn. Invalid session/current returns E_INVALID with a zeroed report.
 * AI difficulty/scratch rules apply. On success only, also runs
 * realmrun_ai_diplo_policy for the current side (pre- vs post-move ordering
 * (?)): peace accept/offer on WAR pairs, alliance accept/offer on PEACE pairs
 * at ire == 0, and across all AI levels 1..3 at most one war declaration when
 * not already at WAR with any active side and meeting the top-ire and
 * strength-ratio thresholds. A rejected call (E_INVALID/E_NOMEM) never touches
 * diplomacy. */
realmrun_err realmrun_session_ai_turn(realmrun_session *s, int difficulty,
    const realmrun_move_cost_table *costs, realmrun_path_scratch *scratch,
    realmrun_ai_report *out);
/* Realmrun-own cadence (?): recompute diplomacy once after EACH side turn,
 * including a winning turn, using the post-elimination game snapshot.
 * Returns the winner's side index, or -1 if play continues or the session is
 * invalid. Does not begin the next turn. */
int realmrun_session_end_turn(realmrun_session *s);
/* Return the lowest active player side if all active player sides are
 * mutually allied. Return -1 if there are no active player sides or any
 * active pair is not allied. */
int realmrun_session_allied_winner(const realmrun_session *s);
/* Attach (or, with NULL, detach) a borrowed campaign-progress owner. Safe on
 * a NULL session (no-op). The pointer is borrowed: `cg` must outlive the
 * attachment, and detaching does not free or alter `cg`. */
void realmrun_session_attach_campaign(realmrun_session *s,
    realmrun_campaign_game *cg);
/* Attach (or, with NULL, detach) a borrowed seat manager (T-M4-06). Safe on a
 * NULL session (no-op). Convention: `seats->sides[s]` maps 1:1 to
 * `s->game.sides[s]` (`0..side_count-1`), with slot 0 (`REALMRUN_SIDE_NEUTRAL`)
 * unused (`REALMRUN_SIDE_UNUSED`) and player sides at `1..side_count-1`. When
 * attached, session save/load include the optional RRSV_SEC_SEATS section
 * (storing seat->side mapping, never device ids; cross-validated against
 * RRSV_SEC_GAME on load and resynced from `game` when absent) and
 * turn-start/end/resign hooks keep the seat model in sync; when NULL (default),
 * saves remain byte-identical to saves without seats. */
void realmrun_session_attach_seats(realmrun_session *s,
    realmrun_seats *seats);
/* Begin the current side's turn (`realmrun_game_begin_turn`) and, if `seats`
 * is attached, activate the current human side's seat, target camera at its
 * capital, and raise the hand-over banner (T-M4-06). */
realmrun_err realmrun_session_begin_turn(realmrun_session *s);
void realmrun_session_sync_allied_fog(realmrun_session *s);
/* Resign the current side (`s->game.current`, T-M4-06 / S-M4-02 §7): razes all
 * cities owned by the side to neutral level-0 ruins, removes all its stacks,
 * marks the side inactive (and its seat eliminated if `seats` is attached,
 * transitioning to defeat state when the last human side is eliminated), and
 * advances the turn via `realmrun_session_end_turn`. */
realmrun_err realmrun_session_resign(realmrun_session *s);
size_t realmrun_session_save_size(const realmrun_session *s);
/* When a campaign is attached, the save also carries its progress
 * (RRSV_SEC_CAMPAIGN); detached (the default), a save is byte-identical to
 * one without this field at all. */
realmrun_err realmrun_session_save(const realmrun_session *s, uint8_t *buf,
    size_t cap, size_t *out_len);
/* Atomic replacement, including an already initialized session. Saved config
 * is restored into caller-owned `patch` (required if its section is present),
 * then borrowed by the session. Without that section cfg->codepatch is used.
 * Without diplomacy, initialize fresh state using the loaded game's side count.
 * patch must not alias s or cfg; other load inputs must outlive the session.
 *
 * The campaign attachment (if any) carries over unchanged on success. A
 * present campaign-progress section is restored into the attached campaign,
 * identity-checked exactly as realmrun_campaign_game_progress_load (code +
 * episode count must match); a save with no such section leaves the attached
 * campaign's progress untouched. A present section with NO campaign attached
 * is REJECTED with REALMRUN_E_INVALID rather than silently dropping progress.
 * On any error the session, its diplomacy and the attached campaign's
 * progress are all unchanged. */
realmrun_err realmrun_session_load(realmrun_session *s, const uint8_t *buf,
    size_t len, const realmrun_map *map, const realmrun_game_config *cfg,
    realmrun_codepatch *patch);

/* Frontend-aware save/load: like the plain pair above (both carry the per-side
 * QUESTS section from s->game.quests), but the save ALSO carries the caller's
 * opaque `frontend` payload as RRSV section 9 — the front-end layer's own
 * runtime state (searched-ruin bitmap, quest map targets, ground items, scenario
 * options); NULL/0 omits it. On load, a present frontend section is copied into
 * `frontend_out` (capacity `frontend_cap`; a bigger section yields
 * REALMRUN_E_OVERRUN, NULL opts out) and `*has_frontend` / `*frontend_len_out`
 * report it. */
/* Borrow the session state for a container save with optional extra sections.
 * An invalid session returns a view with no game. */
realmrun_savegame realmrun_session_save_view(const realmrun_session *s,
    const uint8_t *frontend, size_t frontend_len);
size_t realmrun_session_save_with_frontend_size(const realmrun_session *s,
    const uint8_t *frontend, size_t frontend_len);
realmrun_err realmrun_session_save_with_frontend(const realmrun_session *s,
    const uint8_t *frontend, size_t frontend_len,
    uint8_t *buf, size_t cap, size_t *out_len);
realmrun_err realmrun_session_load_with_frontend(realmrun_session *s,
    const uint8_t *buf, size_t len, const realmrun_map *map,
    const realmrun_game_config *cfg, realmrun_codepatch *patch,
    uint8_t *frontend_out, size_t frontend_cap,
    size_t *frontend_len_out, int *has_frontend);
void realmrun_session_free(realmrun_session *s);
int realmrun_seats_with_game_invariants_ok(const realmrun_seats *m,
    const realmrun_game *g);

/* --- new-game setup application (T-M4-06 slice 2) --------------------- */

/* Validate `setup` against `sides` and atomically apply it once to a freshly
 * initialized `g` (`g->turn == 1`, before any prior `apply_game` or `load`),
 * optional `seats`, and optional `*out_ai_mask` (bit `gs` set for each AI
 * empire side `gs` in `1..side_count-1`). Active non-`OFF` slots from `setup`
 * become the active empire sides in `g->sides[1..side_count-1]` in ascending
 * slot order (`g->sides[0]` is neutral), preserving each slot's fixed colour
 * (`0..7`), name, and control (`HUMAN` seat numbers `1..N` in slot order or
 * `AI` level). Sets `g->turn = 1` and `g->current` to the first active side
 * and syncs `seats` when non-NULL (preserving `seats->session_attached` so
 * standalone `realmrun_game` + `realmrun_seats` callers can continue calling
 * standalone `realmrun_seats_*` mutators). Rejects re-application on an
 * already-applied or loaded `g` with `REALMRUN_E_INVALID` so starting cities
 * and stacks are never stripped across re-applications (use `realmrun_game_init`
 * or `realmrun_session_init_newgame` to re-seed from scenario data). On any
 * error, `g`, `seats`, and `*out_ai_mask` are unchanged. */
realmrun_err realmrun_newgame_setup_apply_game(
    const realmrun_newgame_setup *setup, const realmrun_sides *sides,
    realmrun_game *g, realmrun_seats *seats, unsigned *out_ai_mask);

/* Validate `setup` against `sides` and atomically apply it once to a freshly
 * initialized `s`, attaching `seats` when non-NULL (`s->seats` is used if
 * `seats == NULL` and `s->seats != NULL`, setting `session_attached = 1`) and
 * writing `*out_ai_mask` when non-NULL. Rejects re-application on an
 * already-applied or loaded `s` with `REALMRUN_E_INVALID` (use
 * `realmrun_session_init_newgame` to re-seed from scenario + cfg). On any
 * error, `s`, `seats`, and `*out_ai_mask` are unchanged. */
realmrun_err realmrun_newgame_setup_apply_session(
    const realmrun_newgame_setup *setup, const realmrun_sides *sides,
    realmrun_session *s, realmrun_seats *seats, unsigned *out_ai_mask);

/* Initialize a fresh `realmrun_session` from `scenario` + `cfg` and atomically
 * apply `setup` against `realmrun_scenario_sides(scenario)`, attaching `seats`
 * when non-NULL and writing `*out_ai_mask` when non-NULL. On any error, `s`,
 * `seats`, and `*out_ai_mask` are unchanged. */
realmrun_err realmrun_session_init_newgame(
    realmrun_session *s, const realmrun_scenario *scenario,
    const realmrun_game_config *cfg, const realmrun_newgame_setup *setup,
    realmrun_seats *seats, unsigned *out_ai_mask);
#endif
