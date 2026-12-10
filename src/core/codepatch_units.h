/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_CODEPATCH_UNITS_H
#define REALMRUN_CODEPATCH_UNITS_H

#include <stddef.h>

#include "codepatch.h"
#include "rng.h"

/* W3CP unit-balance fixes F-11 (`hp`) and F-12 (`neutrals`), reimplemented from
 * FORMATS.md §"Warlords III Code Patch fix spec (S-M5-W3CP)" rows F-11/F-12 and
 * the §"Rules semantics (S-M5-01)" notes (BACKLOG 12h). Pure C11, no SDL, NO
 * heap: every helper is O(1) or writes into a caller-owned buffer.
 *
 * Every helper is gated through codepatch.{c,h}: a fix is active iff the master
 * `codepatch_fixes` is on AND its group is on. A NULL `cfg` (or master/group
 * off) is VANILLA EXACTLY -- these helpers then report the vanilla constant and
 * change nothing, matching `codepatch_fixes=off` (the L3 Proton parity preset).
 *
 * ========================= WHAT THE SPEC PROVES ==========================
 * F-11 (`hp`, [B] 7 sites): the maximum-hits cap is **4** vanilla, **7** under
 * W3CP "everywhere the cap applies (combat, items, level-ups, display)"; and a
 * hero whose class base hits are 1/2/3 gets **3/5/7** -- NEW heroes only (W3CP,
 * like realmrun, rewrites creation values only, never save files). S-M5-01 marks
 * the cap a code/display constant, not a `.rul` key `(?)`; realmrun's own base
 * combat model does not itself impose the vanilla 4-cap (unit `hits` are the
 * synthetic `(?)` ARM @0x9b value), so `realmrun_codepatch_clamp_hits` is applied
 * by callers only when F-11 is on -- see the combat ARM adapter -- keeping the
 * off path byte-for-byte vanilla. The vanilla constant is still reported by
 * `realmrun_codepatch_max_hits` for display and L3 parity.
 *
 * F-12 (`neutrals`, [B] 1 site): with the *Strong Neutrals* game option a neutral
 * city's garrison is filled with random producible creatures until the summed
 * base strength reaches **2/4/6** for city level 1/2/3 (0 otherwise); W3CP raises
 * those targets to **3/6/10**. Without the option the garrison is unchanged.
 * The producible pool and per-creature base strength are injected by the caller
 * (realmrun has no fixed creature table in the core), so the fill is a pure
 * function over (level, option, pool, strength callback, rng) and is NOT wired
 * into game.c / campaign (a parallel engine owns object creation there). */

/* F-11 maximum-hits cap values (FORMATS §S-M5-W3CP F-11). */
#define REALMRUN_CODEPATCH_HITS_CAP_VANILLA 4
#define REALMRUN_CODEPATCH_HITS_CAP_W3CP    7

/* The maximum-hits cap: REALMRUN_CODEPATCH_HITS_CAP_W3CP (7) when F-11 is active,
 * else REALMRUN_CODEPATCH_HITS_CAP_VANILLA (4). NULL / master-off / group-off all
 * report the vanilla cap. */
int realmrun_codepatch_max_hits(const realmrun_codepatch *cfg);

/* Clamp `hits` down to the active cap (realmrun_codepatch_max_hits). A value at
 * or below the cap -- including a negative one -- is returned unchanged; this is
 * a ceiling, never a floor. */
int realmrun_codepatch_clamp_hits(const realmrun_codepatch *cfg, int hits);

/* Map a hero class's base hits per F-11: when F-11 is active, a base of 1/2/3
 * becomes 3/5/7; any other base, or F-11 inactive, is returned unchanged. Apply
 * only to NEW heroes at creation (W3CP never rewrites existing/saved heroes); the
 * helper itself holds no "new vs existing" state -- that is the caller's gate. */
int realmrun_codepatch_hero_base_hits(const realmrun_codepatch *cfg, int base);

/* Base strength of a producible creature id, injected by the caller. `user` is
 * passed through untouched. */
typedef int (*realmrun_codepatch_strength_fn)(int creature_id, void *user);

/* The summed-base-strength target for a neutral city's Strong-Neutrals garrison:
 * city level 1/2/3 -> 2/4/6 vanilla, 3/6/10 when F-12 is active; any other level
 * -> 0. With `strong_neutrals_on` == 0 (the option off) the target is always 0
 * (garrison unchanged). */
int realmrun_codepatch_strong_neutral_target(const realmrun_codepatch *cfg,
                                             int city_level, int strong_neutrals_on);

/* Fill a neutral city's garrison with random producible creatures until the
 * summed base strength reaches realmrun_codepatch_strong_neutral_target. Chosen
 * creature ids are written to `out` (capacity `cap`); the fill stops as soon as
 * the summed base strength reaches the target OR the buffer is full (so it always
 * terminates in at most `cap` draws, even if the pool's strengths are 0). Draws
 * are uniform over `producible`[0..producible_count) through `rng`, so the result
 * is deterministic per seed. Returns the number of ids written, or 0 when the
 * option is off / target is 0 / the pool is empty / any of `producible`,
 * `strength`, `rng`, `out` is NULL / `cap` is 0. No heap, no global state. */
size_t realmrun_codepatch_strong_neutral_fill(const realmrun_codepatch *cfg,
                                              int city_level, int strong_neutrals_on,
                                              const int *producible, size_t producible_count,
                                              realmrun_codepatch_strength_fn strength, void *user,
                                              realmrun_rng *rng,
                                              int *out, size_t cap);

#endif
