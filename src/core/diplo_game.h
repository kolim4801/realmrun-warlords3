/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_DIPLO_GAME_H
#define REALMRUN_DIPLO_GAME_H

#include "codepatch.h"  /* W3CP gate passed through to the disposition update (12b) */
#include "diplomacy.h"  /* the diplomacy model this bridge drives */
#include "game.h"       /* the live hotseat game this bridge READS (read-only) */

/* Bridge the leaf diplomacy model (diplomacy.h) to the live hotseat game
 * (game.h) -- the game half of MASTER-PLAN T-M5-04 (T-M5-04e). Pure C11, no SDL,
 * and NO heap on the turn path (the snapshot is a caller-/stack-owned struct).
 *
 * diplomacy.{c,h} is deliberately a leaf that does NOT include game.{c,h}: every
 * map-derived input reaches it through a caller-filled realmrun_diplo_snapshot.
 * This module is the ONE place that reads a realmrun_game and fills that snapshot,
 * plus the thin event/turn glue the game loop needs. It consumes game.h / stack.h
 * / city.h / hero.h strictly READ-ONLY and never mutates the game.
 *
 * ============================ (?) ITEMS ==================================
 * The live game model (game.h) holds FAR less than the FORMATS disposition update
 * wants, so most snapshot inputs stay 0 -- each a documented engine gap, never a
 * guessed original value (clean-room, LEGAL.md §3/§4):
 *   - hero diff: filled from the game's borrowed hero pool (g->heroes /
 *     g->hero_sides / g->hero_count, game.h — wired by the frontend hero layer);
 *     a game without a pool (NULL heroes) still reports 0 for every side.
 *   - army_count[side]: filled as the total live UNITS the side holds (sum over
 *     its stacks' unit counts). "Armies" here means individual units (the vanilla
 *     "+5 per 5 armies more" counts units, not stacks) -- a documented realmrun
 *     reading, matched to the diplomacy term, not an original parity claim.
 *   - ALL per-pair city matrices (linked_cities, cities_pref_dead,
 *     cities_prefer_other, cities_prefer_target_other_owner,
 *     cities_pref_owner_is_target_ally) stay 0: realmrun_city (city.h) carries
 *     only name/x/y/owner/level/defence/income/style/production -- it has NO
 *     "preferred side" field and NO inter-city "linked" relation that those
 *     FORMATS city-relation (?) terms need. (?) -- these land when the city model
 *     grows the measured preference/link fields (S-M4-01d).
 * What IS real and supplied: side_count, the per-side army (unit) totals and
 * the per-side hero counts (from the borrowed hero pool). */

/* Fill `out` from the live game `g` (read-only). `out` is fully zeroed first, so
 * every field the game cannot supply (all city matrices -- see the (?) items
 * above) is a clean 0. out->side_count is g->side_count clamped into
 * [1, REALMRUN_DIPLO_MAX_SIDES]; out->army_count[side] is the side's total live
 * units; out->hero_count[side] counts the side's heroes in the borrowed pool.
 * NULL `out` is a no-op; NULL `g` leaves `out` an all-zero (side_count 0)
 * snapshot, which drives the update with relation/state terms only. */
void realmrun_diplo_game_snapshot(const realmrun_game *g, realmrun_diplo_snapshot *out);

/* Record that `attacker_side` attacked `defender_side` in the live game.
 *
 * If the pair is at PEACE or ALLIED, this records a treachery by the attacker
 * against the defender and flips the pair to WAR (realmrun_diplo_declare_war,
 * which also clears any pending alliance offer both ways). An attack between
 * sides ALREADY at war changes nothing. This "an attack while at peace/allied is
 * treachery that starts a war" rule is a documented realmrun-own choice (?) -- no
 * original-parity claim is made for it.
 *
 * NULL `st`, a NEUTRAL side (id 0), an out-of-range id (< 1 or >= side_count /
 * >= REALMRUN_DIPLO_MAX_SIDES), or attacker == defender is ignored (no-op). */
void realmrun_diplo_game_on_attack(realmrun_diplo_state *st, int attacker_side, int defender_side);

/* End-of-turn step: snapshot the live game (realmrun_diplo_game_snapshot) and
 * recompute every disposition pair (realmrun_diplo_update_all), passing `cfg`
 * through UNCHANGED. `cfg` is the W3CP gate and stays IGNORED by the update (12b,
 * blocked on trixy Q1) -- it is threaded here only so the single wiring point is
 * ready. Deterministic: identical game + state give an identical disp table, and
 * the result equals a manual snapshot + realmrun_diplo_update_all. NULL `st` is a
 * no-op; NULL `g` updates with relation/state terms only. */
void realmrun_diplo_game_end_turn(realmrun_diplo_state *st, const realmrun_game *g,
                                  const realmrun_codepatch *cfg);

#endif
