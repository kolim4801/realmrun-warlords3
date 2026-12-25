/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_CODEPATCH_H
#define REALMRUN_CODEPATCH_H

#include <stddef.h>
#include "error.h"

/* Warlords III Code Patch (W3CP) fix switches (BACKLOG 12a, D-011).
 *
 * The Code Patch by trixy is an in-memory exe patch and cannot run in realmrun;
 * its documented fixes are reimplemented natively (FORMATS §"Warlords III Code
 * Patch fix spec (S-M5-W3CP)"), credited "Warlords III Code Patch by trixy".
 * This module is only the *switch plumbing* that the individual fixes (BACKLOG
 * 12b..12k, each needing its own rules code) query before changing behaviour --
 * it holds no game logic itself.
 *
 * Two layers of switch:
 *   - the master `codepatch_fixes` (advanced off-switch, on by default). Off
 *     must give vanilla behaviour exactly (L3 parity runs against the Proton
 *     handheld, which has no W3CP -> always off).
 *   - one advanced key `codepatch.<group>` per W3CP cfg group (group = the W3CP
 *     name without the `wl3-` prefix). Defaults = W3CP's shipped cfg: every
 *     group on except `production-time`.
 *
 * A fix F-xx is active iff the master is on AND its group is on. Each fix maps
 * to exactly one group; F-01 and F-02 share `diplomacy-bugs`. F-09 (low-space)
 * and F-10 (version) are n/a in realmrun (documented, no code) but keep their
 * groups here so the full W3CP cfg round-trips.
 *
 * Pure C11, no SDL, no heap in the lookups (defaults/enabled/mapping/name are
 * all O(1) over static tables). Open for Ziji (?): shipped cfg vs the "min"
 * preset as our default -- see FORMATS; this module ships the cfg default. */

/* The 20 reimplemented fixes, named F-01..F-20 exactly as in the spec table. */
typedef enum {
    REALMRUN_CODEPATCH_F01 = 0, /* diplomacy-bugs: disposition direction + full-table update */
    REALMRUN_CODEPATCH_F02,     /* diplomacy-bugs: bribery raises permanent bias */
    REALMRUN_CODEPATCH_F03,     /* diplomacy-mod: coloured report, Trust at ire 0 */
    REALMRUN_CODEPATCH_F04,     /* acid-lightning-bugs: acid retaliation + lightning warding */
    REALMRUN_CODEPATCH_F05,     /* spell-weighing-bug: empty effect slots weigh 0 */
    REALMRUN_CODEPATCH_F06,     /* spells: amplify at 3/8, summon/hits once, consistent */
    REALMRUN_CODEPATCH_F07,     /* ai-skills: nerfed Move/Group-Warding weights + randomness */
    REALMRUN_CODEPATCH_F08,     /* print-conquered-city: show city level on Victory view */
    REALMRUN_CODEPATCH_F09,     /* low-space-bug: n/a in realmrun (no such check) */
    REALMRUN_CODEPATCH_F10,     /* version: n/a in realmrun (own version + credit) */
    REALMRUN_CODEPATCH_F11,     /* hp: max hits 7, hero base 1/2/3 -> 3/5/7 */
    REALMRUN_CODEPATCH_F12,     /* neutrals: strong-neutral garrison targets 3/6/10 */
    REALMRUN_CODEPATCH_F13,     /* city: level income x0.5/1/1.5 + L2/L3 production bonuses */
    REALMRUN_CODEPATCH_F14,     /* upkeep: +1/16 of base per city owned */
    REALMRUN_CODEPATCH_F15,     /* quest-penalty: cancel-turn only + one quest taken per turn */
    REALMRUN_CODEPATCH_F16,     /* quest-communism: quest bound to the active hero */
    REALMRUN_CODEPATCH_F17,     /* quests: gold/hunt quest reward dice changed */
    REALMRUN_CODEPATCH_F18,     /* sites-income: larger gold-site income + stables +4 */
    REALMRUN_CODEPATCH_F19,     /* map-view: sage reveals a large area (VeryHigh) */
    REALMRUN_CODEPATCH_F20,     /* production-time: default OFF; 2-turn min + reward table */
    REALMRUN_CODEPATCH_FIX_COUNT,
} realmrun_codepatch_fix;

/* The W3CP cfg groups, named without the `wl3-` prefix (FORMATS table). */
typedef enum {
    REALMRUN_CODEPATCH_G_DIPLOMACY_BUGS = 0,
    REALMRUN_CODEPATCH_G_DIPLOMACY_MOD,
    REALMRUN_CODEPATCH_G_ACID_LIGHTNING_BUGS,
    REALMRUN_CODEPATCH_G_SPELL_WEIGHING_BUG,
    REALMRUN_CODEPATCH_G_SPELLS,
    REALMRUN_CODEPATCH_G_AI_SKILLS,
    REALMRUN_CODEPATCH_G_PRINT_CONQUERED_CITY,
    REALMRUN_CODEPATCH_G_LOW_SPACE_BUG,
    REALMRUN_CODEPATCH_G_VERSION,
    REALMRUN_CODEPATCH_G_HP,
    REALMRUN_CODEPATCH_G_NEUTRALS,
    REALMRUN_CODEPATCH_G_CITY,
    REALMRUN_CODEPATCH_G_UPKEEP,
    REALMRUN_CODEPATCH_G_QUEST_PENALTY,
    REALMRUN_CODEPATCH_G_QUEST_COMMUNISM,
    REALMRUN_CODEPATCH_G_QUESTS,
    REALMRUN_CODEPATCH_G_SITES_INCOME,
    REALMRUN_CODEPATCH_G_MAP_VIEW,
    REALMRUN_CODEPATCH_G_PRODUCTION_TIME,
    REALMRUN_CODEPATCH_GROUP_COUNT,
} realmrun_codepatch_group;

/* Longest key is "codepatch.print-conquered-city" (30) + NUL; round up. */
#define REALMRUN_CODEPATCH_KEY_MAX   48

/* Fits "# ..." + master + one line per group; see realmrun_codepatch_serialize. */
#define REALMRUN_CODEPATCH_SERIAL_CAP 1024

/* Names captured per category in a parse report (counts may exceed this). */
#define REALMRUN_CODEPATCH_REPORT_MAX 16

typedef struct {
    int master;                                   /* codepatch_fixes on/off */
    int group[REALMRUN_CODEPATCH_GROUP_COUNT];    /* per-group on/off */
} realmrun_codepatch;

/* What realmrun_codepatch_parse saw, for caller/UI reporting. Non-codepatch
 * keys are counted as unknown (they belong to other settings subsystems and are
 * left untouched -- this parser is read-only over the text, so they are
 * preserved by never being rewritten). A codepatch key with a value that is not
 * on/off keeps its default and is counted as bad. Names are captured up to
 * REALMRUN_CODEPATCH_REPORT_MAX each; the counts are the true totals. */
typedef struct {
    int applied;        /* codepatch keys applied */
    int unknown;        /* keys not recognised as codepatch keys */
    int bad;            /* codepatch keys with a non-on/off value (default kept) */
    int unknown_names;  /* entries filled in unknown_name[] (<= REPORT_MAX) */
    int bad_names;      /* entries filled in bad_name[] (<= REPORT_MAX) */
    char unknown_name[REALMRUN_CODEPATCH_REPORT_MAX][REALMRUN_CODEPATCH_KEY_MAX];
    char bad_name[REALMRUN_CODEPATCH_REPORT_MAX][REALMRUN_CODEPATCH_KEY_MAX];
} realmrun_codepatch_parse_report;

/* Set `cfg` to the W3CP shipped-cfg defaults: master on, every group on except
 * `production-time`. */
void realmrun_codepatch_defaults(realmrun_codepatch *cfg);

/* The group a fix belongs to. Returns REALMRUN_CODEPATCH_GROUP_COUNT for an
 * out-of-range fix. */
realmrun_codepatch_group realmrun_codepatch_fix_group(realmrun_codepatch_fix fix);

/* The cfg name of a group (without `wl3-`), or "" for an out-of-range group. */
const char *realmrun_codepatch_group_name(realmrun_codepatch_group g);

/* Resolve a group cfg name to its enum. Returns 1 and sets *out on a match, 0
 * otherwise (*out untouched). `out` may be NULL to probe existence only. */
int realmrun_codepatch_group_by_name(const char *name, realmrun_codepatch_group *out);

/* 1 iff the master is on AND the group is on. */
int realmrun_codepatch_group_enabled(const realmrun_codepatch *cfg,
                                     realmrun_codepatch_group g);

/* 1 iff fix F-xx is active = master on AND its group on. The query used by every
 * reimplemented fix before it diverges from vanilla. Out-of-range fix -> 0. */
int realmrun_codepatch_enabled(const realmrun_codepatch *cfg, realmrun_codepatch_fix fix);

/* Apply the codepatch keys found in `text` (`len` bytes) on top of `cfg`, which
 * must already hold the defaults (so a bad value keeps the default). Recognised
 * keys: `codepatch_fixes=on|off` and `codepatch.<group>=on|off` (on/off
 * case-insensitive). Every other key is ignored and counted unknown. `report`
 * may be NULL. Always returns REALMRUN_OK (tolerant settings read); anomalies
 * are surfaced through `report`. */
realmrun_err realmrun_codepatch_parse(realmrun_codepatch *cfg, const char *text, size_t len,
                                      realmrun_codepatch_parse_report *report);

/* Serialise `cfg` as `codepatch_fixes=` + one `codepatch.<group>=` line per
 * group, NUL-terminated. *out_len (may be NULL) gets the length without the NUL.
 * REALMRUN_E_OVERRUN if `cap` is too small (REALMRUN_CODEPATCH_SERIAL_CAP fits).
 * Round-trips: defaults() then parse() of this text restores `cfg`. */
realmrun_err realmrun_codepatch_serialize(const realmrun_codepatch *cfg, char *buf, size_t cap,
                                          size_t *out_len);

#endif
