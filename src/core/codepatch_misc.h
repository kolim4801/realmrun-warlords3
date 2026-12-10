/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_CODEPATCH_MISC_H
#define REALMRUN_CODEPATCH_MISC_H

#include "codepatch.h" /* W3CP fix switches (master + per-group) */
#include "rng.h"       /* deterministic PRNG for F-07 upgrade-weight randomness */
#include "rules.h"     /* realmrun_tier (VeryLow..VeryHigh) for F-19 */

/* W3CP fixes F-07 (`ai-skills`), F-19 (`map-view`), and F-20 (`production-time`)
 * from "Warlords III Code Patch by trixy", reimplemented from FORMATS.md
 * §"Warlords III Code Patch fix spec (S-M5-W3CP)" + §"W3CP details resolved
 * from the patch (S-M5-W3CP-b)" Q4/Q7 (rows F-07/F-19/F-20) and §"[SEARCHING]
 * RuinSageMapSize" of §"Rules semantics (S-M5-01)" (BACKLOG 12f / 12k / 12k-fix).
 * Pure C11, no SDL, NO heap: every helper is O(1) over static tables or
 * reports a caller-passed value, with randomness flowing strictly through rng.h.
 *
 * Every helper is gated through codepatch.{c,h}: a fix is active iff the master
 * `codepatch_fixes` is on AND its group is on. A NULL `cfg` (or master/group
 * off) is VANILLA EXACTLY -- these helpers then report the vanilla value and
 * change nothing, matching `codepatch_fixes=off` (the L3 Proton parity preset).
 *
 * ========================= WHAT THE SPEC PROVES ==========================
 * F-07 (`ai-skills`, [P,R,C], S-M5-W3CP-b Q4, BACKLOG 12f):
 *   1. Movement upgrade weight (`realmrun_move_upgrade_weight`):
 *      - Vanilla: `base_weight * 15` (`hero_move < 15`), `base_weight * 10`
 *        (`15 <= hero_move < 19`), `base_weight * 5` (`hero_move >= 19`).
 *      - W3CP:    `base_weight * 7` (`hero_move < 20`), `base_weight * 4`
 *        (`20 <= hero_move < 30`), `base_weight * 2` (`hero_move >= 30`).
 *   2. Warding / Group Warding upgrade weight (`realmrun_warding_upgrade_weight`):
 *      - Vanilla: keyed by hero's warding tier / packed upgrade bits `& 0x1e00`:
 *        `< 0x0a00` (tier 0) -> `base_weight * 6`,
 *        `0x0a00 <= (bits & 0x1e00) < 0x0e00` (tier 1) -> `base_weight * 5`,
 *        `>= 0x0e00` (tier 2) -> `base_weight * 3`.
 *      - W3CP:    unconditionally `base_weight * 5` at all warding tiers.
 *   3. Caster spell upgrade weight (`realmrun_caster_spell_upgrade_weight`):
 *      - Vanilla: `base_weight * 20`.
 *      - W3CP:    `base_weight * 10`.
 *   4. Upgrade weight randomness (`realmrun_randomize_upgrade_weight`):
 *      - Vanilla: rolls `1d40 + 80` (`81..120`, i.e. `81%..120%`), computes
 *        `trunc((weight * roll) / 100)` via signed integer division, and clamps
 *        results `<= 0` up to `1`.
 *      - W3CP:    rolls `1d21 - 11` (`-10..+10` additive offset), adds it to
 *        `weight`, and clamps negative results up to `0`.
 *   Other unpatched AI hero skill weights remain `(?)` outside patched bytes.
 * F-19 (`map-view`, [R,C]): vanilla a sage "reveal part of the map" reward
 * reveals a SMALL area; W3CP enlarges it to "a large area, same as
 * `RuinSageMapSize VeryHigh`". RuinSageMapSize is a [SEARCHING] tier key on the
 * documented ordinal scale VeryLow < Low < Average < High < VeryHigh (the top
 * tier is VeryHigh = realmrun_tier REALMRUN_TIER_VERYHIGH). So F-19 is a
 * TIER RESOLVER: vanilla reveals at the rules' RuinSageMapSize tier; F-19 on
 * forces the TOP tier. Since Frontier.rul already sets VeryHigh, F-19 is a NO-OP
 * under the Frontier preset (as F-19's own row notes) -- forcing VeryHigh
 * when the rules already set VeryHigh returns VeryHigh unchanged.
 *
 * There is NO existing sage map-reveal reward path to wire this into: ruin.{c,h}
 * resolves GOLD/MANA/ALLY/ITEM/DEATH/NOTHING only (RuinSageMapSize / the sage
 * map-reveal outcome are explicitly "not in this first slice", ruin.h), and the
 * fog/map-render reveal radius is a runtime (?) placeholder, not a tier. So this
 * resolver is EXPOSED ONLY; a future sage-reward path feeds its rules tier in and
 * reveals out to the resolved tier. The tier->reveal-extent numeric mapping is
 * itself `(?)` (FORMATS "Relative-tier -> number mapping", L3 parity).
 *
 * F-20 (`production-time`, [R,C,B,P], default OFF even when the master is on --
 * the shipped-cfg default, codepatch_defaults()):
 *   1. Minimum production time: vanilla minimum is 1 turn; W3CP raises the
 *      post-bonus runtime clamp to 2 turns (`realmrun_codepatch_min_production_time`
 *      and `realmrun_codepatch_clamp_production_time`).
 *   2. `.ARM` load-time build-turns hook (`realmrun_codepatch_arm_build_turns`,
 *      S-M5-W3CP-b Q7): SEPARATE from the 1 -> 2 minimum floor, W3CP's `.ARM`
 *      file-read hook unconditionally adds +1 to `u8 build_turns @ +0x9d` on
 *      load with no upper clamp (`1..5 -> 2..6`).
 *   3. Merc/ally quest-reward production-point table (`realmrun_codepatch_reward_points`,
 *      S-M5-W3CP-b Q7): 3 difficulty rows (easy/medium/hard) x 5 active columns
 *      (`0..4` indexing the 5 `.rul` ally/merc reward tiers `VeryLow..VeryHigh`). */

/* ---------------------------- F-19: map-view ---------------------------- */

/* Resolve the RuinSageMapSize tier for a sage map-reveal reward. When F-19 is
 * active the extent is forced to the TOP tier REALMRUN_TIER_VERYHIGH; otherwise
 * `rules_tier` (the loaded RuinSageMapSize) is returned unchanged -- so a NULL /
 * master-off / group-off `cfg` is vanilla, and F-19 on when `rules_tier` is
 * already VeryHigh is a no-op (VeryHigh in, VeryHigh out; the Frontier case). */
realmrun_tier realmrun_codepatch_sage_map_size(const realmrun_codepatch *cfg,
                                               realmrun_tier rules_tier);

/* ------------------------- F-20: production-time ------------------------ */

/* Minimum production time in turns (FORMATS §S-M5-W3CP F-20). */
#define REALMRUN_CODEPATCH_MIN_PROD_TIME_VANILLA 1
#define REALMRUN_CODEPATCH_MIN_PROD_TIME_W3CP    2

/* The minimum production time (turns): REALMRUN_CODEPATCH_MIN_PROD_TIME_W3CP (2)
 * when F-20 is active, else REALMRUN_CODEPATCH_MIN_PROD_TIME_VANILLA (1). NULL /
 * master-off / group-off all report the vanilla minimum. (F-20 is default OFF
 * even with the master on, so the default report is still the vanilla 1.) */
int realmrun_codepatch_min_production_time(const realmrun_codepatch *cfg);

/* Floor a production time (in turns, after bonuses) up to the active minimum
 * (realmrun_codepatch_min_production_time). A value at or above the minimum --
 * including a large one -- is returned unchanged; this is a FLOOR, never a
 * ceiling. A value below the minimum (including 0 or a negative) is raised to
 * the minimum. NULL / inactive F-20 floors to the vanilla 1. */
int realmrun_codepatch_clamp_production_time(const realmrun_codepatch *cfg, int turns);

/* Apply the W3CP F-20 .ARM @0x9d load-time build-turns hook (FORMATS
 * §S-M5-W3CP-b Q7): when F-20 (`production-time`) is active, unconditionally
 * adds +1 to `raw_build_turns` with no upper clamp, separate from the 1 -> 2
 * turn minimum floor in realmrun_codepatch_clamp_production_time. When F-20 is
 * disabled (including default realmrun_codepatch_defaults(), NULL, master-off,
 * or production-time group off), returns `raw_build_turns` unchanged. */
int realmrun_codepatch_arm_build_turns(const realmrun_codepatch *cfg,
                                       int raw_build_turns);

/* The three quest-difficulty rows of the merc/ally reward production-point table
 * (FORMATS §S-M5-W3CP F-20). "medium" is the spec's middle row. */
typedef enum {
    REALMRUN_CODEPATCH_REWARD_EASY = 0,
    REALMRUN_CODEPATCH_REWARD_MEDIUM,
    REALMRUN_CODEPATCH_REWARD_HARD,
    REALMRUN_CODEPATCH_REWARD_DIFFICULTY_COUNT,
} realmrun_codepatch_reward_difficulty;

/* The 5 columns of each row; their semantics are `(?)` in the spec (the row is
 * indexed by quest difficulty; what the column indexes is open) -- this lookup
 * is deliberately a plain (difficulty,col) read and NEVER interprets the column. */
#define REALMRUN_CODEPATCH_REWARD_COLS 5

/* The production-point value at (difficulty, col) of the merc/ally quest-reward
 * table. When F-20 is active the W3CP row values are returned; otherwise (NULL /
 * master-off / group-off / F-20 off) the vanilla row values are returned. The
 * tables (exactly as the spec row states them):
 *   vanilla:  easy {3,4,5,6,7}   medium {8,10,12,14,16}  hard {12,14,16,20,24}
 *   W3CP:     easy {2,3,4,5,6}   medium {6,7,8,10,12}    hard {12,14,16,20,24}
 * (the hard row is unchanged by W3CP). Returns -1 for an out-of-range difficulty
 * or col (every in-range value is positive, so -1 is an unambiguous sentinel). */
int realmrun_codepatch_reward_points(const realmrun_codepatch *cfg,
                                     int difficulty, int col);

/* ---------------------------- F-07: ai-skills --------------------------- */

/* Movement upgrade weight multipliers & hero-move thresholds (FORMATS
 * §S-M5-W3CP-b Q4 / F-07, BACKLOG 12f). */
#define REALMRUN_MOVE_THRESH_VANILLA_MID  15
#define REALMRUN_MOVE_THRESH_VANILLA_HIGH 19
#define REALMRUN_MOVE_WEIGHT_VANILLA_LOW  15 /* hero_move < 15 */
#define REALMRUN_MOVE_WEIGHT_VANILLA_MID  10 /* 15 <= hero_move < 19 */
#define REALMRUN_MOVE_WEIGHT_VANILLA_HIGH  5 /* hero_move >= 19 */

#define REALMRUN_MOVE_THRESH_W3CP_MID     20
#define REALMRUN_MOVE_THRESH_W3CP_HIGH    30
#define REALMRUN_MOVE_WEIGHT_W3CP_LOW      7 /* hero_move < 20 */
#define REALMRUN_MOVE_WEIGHT_W3CP_MID      4 /* 20 <= hero_move < 30 */
#define REALMRUN_MOVE_WEIGHT_W3CP_HIGH     2 /* hero_move >= 30 */

/* Warding / Group Warding upgrade tiers & packed upgrade-bit masks
 * (FORMATS §S-M5-W3CP-b Q4 / F-07, BACKLOG 12f). */
typedef enum {
    REALMRUN_WARDING_TIER_LOW = 0,  /* (bits & 0x1e00) < 0x0a00  -> vanilla x6 */
    REALMRUN_WARDING_TIER_MID = 1,  /* 0x0a00 <= masked < 0x0e00 -> vanilla x5 */
    REALMRUN_WARDING_TIER_HIGH = 2, /* (bits & 0x1e00) >= 0x0e00 -> vanilla x3 */
} realmrun_warding_tier;

#define REALMRUN_WARDING_BITS_MASK        0x1e00
#define REALMRUN_WARDING_BITS_MID_MIN     0x0a00
#define REALMRUN_WARDING_BITS_HIGH_MIN    0x0e00

#define REALMRUN_WARDING_WEIGHT_VANILLA_LOW  6
#define REALMRUN_WARDING_WEIGHT_VANILLA_MID  5
#define REALMRUN_WARDING_WEIGHT_VANILLA_HIGH 3
#define REALMRUN_WARDING_WEIGHT_W3CP         5

/* Spell / caster upgrade weight multipliers (FORMATS §S-M5-W3CP-b Q4 / F-07). */
#define REALMRUN_CASTER_SPELL_WEIGHT_VANILLA 20
#define REALMRUN_CASTER_SPELL_WEIGHT_W3CP    10

/* Upgrade-weight randomness dice parameters (FORMATS §S-M5-W3CP-b Q4 / F-07):
 *   - Vanilla: 1d40 + 80 (81..120%), signed integer division `/ 100`, min 1.
 *   - W3CP:    1d21 - 11 (-10..+10 additive offset), min 0. */
#define REALMRUN_UPGRADE_RAND_VANILLA_M   40
#define REALMRUN_UPGRADE_RAND_VANILLA_K   80
#define REALMRUN_UPGRADE_RAND_VANILLA_MIN  1

#define REALMRUN_UPGRADE_RAND_W3CP_M      21
#define REALMRUN_UPGRADE_RAND_W3CP_K    (-11)
#define REALMRUN_UPGRADE_RAND_W3CP_MIN     0

/* Compute the AI candidate weight for a Movement upgrade skill of base value
 * `base_weight` (move points granted / descriptor base weight) given the hero's
 * current movement points `hero_move`.
 *   - Vanilla (`cfg` NULL / master off / `ai-skills` off):
 *     `15 * base_weight` (`hero_move < 15`),
 *     `10 * base_weight` (`15 <= hero_move <= 18`),
 *     `5 * base_weight`  (`hero_move >= 19`).
 *   - W3CP F-07 active:
 *     `7 * base_weight`  (`hero_move < 20`),
 *     `4 * base_weight`  (`20 <= hero_move <= 29`),
 *     `2 * base_weight`  (`hero_move >= 30`). */
int realmrun_move_upgrade_weight(const realmrun_codepatch *cfg,
                                 int base_weight, int hero_move);

/* Map a hero's packed upgrade bits (`bits & 0x1e00`) to its 3-step warding tier:
 * `< 0x0a00` -> LOW (0), `0x0a00..0x0dff` -> MID (1), `>= 0x0e00` -> HIGH (2). */
realmrun_warding_tier realmrun_warding_tier_from_bits(int upgrade_bits);

/* Compute the AI candidate weight for a Warding / Group Warding upgrade skill
 * of base value `base_weight` (`warding_pts`) at warding tier `tier`:
 *   - Vanilla (`cfg` NULL / master off / `ai-skills` off):
 *     `6 * base_weight` (LOW), `5 * base_weight` (MID), `3 * base_weight` (HIGH).
 *   - W3CP F-07 active: flat `5 * base_weight` at all warding tiers. */
int realmrun_warding_upgrade_weight(const realmrun_codepatch *cfg,
                                    int base_weight, realmrun_warding_tier tier);

/* Same, taking the hero's raw packed upgrade bits; only `bits & 0x1e00` is
 * read (via `realmrun_warding_tier_from_bits`), other upgrade bits are ignored. */
int realmrun_warding_upgrade_weight_from_bits(const realmrun_codepatch *cfg,
                                              int base_weight, int upgrade_bits);

/* Compute the AI candidate weight for a caster spell upgrade of base value
 * `base_weight`:
 *   - Vanilla (`cfg` NULL / master off / `ai-skills` off): `20 * base_weight`.
 *   - W3CP F-07 active: `10 * base_weight`. */
int realmrun_caster_spell_upgrade_weight(const realmrun_codepatch *cfg,
                                         int base_weight);

/* Apply the deterministic AI upgrade-weight randomness formula for a given
 * 1-based die roll `roll_1_based` (`1..40` in vanilla, `1..21` when F-07 is
 * active):
 *   - Vanilla: `max(1, trunc((weight * (roll_1_based + 80)) / 100))`.
 *   - W3CP F-07: `max(0, weight + (roll_1_based - 11))`. */
int realmrun_randomize_upgrade_weight_roll(const realmrun_codepatch *cfg,
                                           int weight, int roll_1_based);

/* Randomize an AI candidate upgrade weight `weight` using `rng` (`src/core/rng.h`):
 *   - Vanilla (`cfg` NULL / master off / `ai-skills` off): rolls `1d40 + 80`
 *     (`81..120`, i.e. `81%..120%` via `realmrun_rng_dice(rng, 1, 40, 80)`),
 *     computes `trunc((weight * roll) / 100)`, and clamps `<= 0` up to `1`.
 *   - W3CP F-07 active: rolls `1d21 - 11` (`-10..+10` additive offset via
 *     `realmrun_rng_dice(rng, 1, 21, -11)`), adds to `weight`, and clamps
 *     `< 0` up to `0`.
 * If `rng` is NULL, no random draw is made and `weight` is clamped to the
 * active minimum (`1` vanilla, `0` under F-07). */
int realmrun_randomize_upgrade_weight(const realmrun_codepatch *cfg,
                                      int weight, realmrun_rng *rng);

#endif
