/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_GAMEDATA_H
#define REALMRUN_GAMEDATA_H

/* Game-data records loader (T-M5-05 audit item 2, "Warlords III Code Patch by
 * trixy" wiring): enumerates a VFS over the user's own game data root and
 * reads every per-file record table the live game can borrow —
 *   ARMY/<stem>.ARM  -> realmrun_arm  (records.h)
 *   HERO/<stem>.HER  -> realmrun_her  (records.h)
 *   SPELL/<stem>.SPL -> realmrun_spl  (spell.h, lenient reader)
 *   ITEMS/<stem>.ITM -> realmrun_itm  (records.h)
 * plus one rules file (e.g. "Default.rul" / "Frontier.rul") at the root.
 *
 * Pure C11, no SDL. The pools are fixed-size caller-owned arrays inside one
 * struct (no per-record heap); a full measured install fits (206 .ARM exist —
 * bound 256) and an over-full or corrupt file is SKIPPED and counted, never
 * fatal: the loader degrades like the rest of the engine (a diagnostic count,
 * not a crash). `realmrun_gamedata_cfg` attaches the pools to a
 * realmrun_game_config as the borrowed pointers game.{c,h} already consumes
 * (arms/her/itm/spells + stems + rules) and sets `strong_neutrals` from the
 * W3CP F-12 gate, so the front-end game runs with the audited Code Patch
 * behaviours live. Directory names/extensions follow docs/FORMATS.md (ARMY/,
 * HERO/, SPELL/, ITEMS/, .rul at the root); SSGData/ scenario army-sets are
 * NOT loaded here (scenario-local data stays with the scenario handle). */

#include <stddef.h>

#include "codepatch.h"
#include "game.h"    /* realmrun_game_config (borrowed attach target) */
#include "records.h" /* realmrun_arm/her/itm */
#include "rules.h"   /* realmrun_rules */
#include "spell.h"   /* realmrun_spl */
#include "vfs.h"

/* Pool bounds: >= the full measured install (111 base ARMY/ files; 206 .ARM
 * incl. mods). Over-full directories skip the extra files and count them. */
#define REALMRUN_GAMEDATA_ARMS_MAX 256
#define REALMRUN_GAMEDATA_HERS_MAX 64
#define REALMRUN_GAMEDATA_SPLS_MAX 64
#define REALMRUN_GAMEDATA_ITMS_MAX 128

/* Stem buffer: 8.3-style file stem + NUL, like every stem field elsewhere. */
#define REALMRUN_GAMEDATA_STEM_MAX 16

typedef struct {
    /* Loaded records + parallel file stems (basename without extension,
     * lowercased — the VFS request paths are lowercase anyway). */
    realmrun_arm arms[REALMRUN_GAMEDATA_ARMS_MAX];
    char         arm_stems[REALMRUN_GAMEDATA_ARMS_MAX][REALMRUN_GAMEDATA_STEM_MAX];
    size_t       arm_count, arm_skipped;

    realmrun_her hers[REALMRUN_GAMEDATA_HERS_MAX];
    char         her_stems[REALMRUN_GAMEDATA_HERS_MAX][REALMRUN_GAMEDATA_STEM_MAX];
    size_t       her_count, her_skipped;

    realmrun_spl spls[REALMRUN_GAMEDATA_SPLS_MAX];
    char         spl_stems[REALMRUN_GAMEDATA_SPLS_MAX][REALMRUN_GAMEDATA_STEM_MAX];
    size_t       spl_count, spl_skipped;
    /* Pointer view onto spl_stems for the game config's spell_stems (an array
     * of char*, NOT char[][N]: reinterpreting the 2-D array as const char**
     * would alias wrongly — ai.c reads spell_stems[i] as a pointer). Filled by
     * realmrun_gamedata_load; entries >= spl_count stay NULL. */
    const char  *spl_stem_ptrs[REALMRUN_GAMEDATA_SPLS_MAX];

    realmrun_itm itms[REALMRUN_GAMEDATA_ITMS_MAX];
    char         itm_stems[REALMRUN_GAMEDATA_ITMS_MAX][REALMRUN_GAMEDATA_STEM_MAX];
    size_t       itm_count, itm_skipped;

    /* Rules file at the VFS root (rules_name), when given + parseable. */
    int             has_rules;
    realmrun_rules  rules;

    int loaded; /* 1 once realmrun_gamedata_load returned OK */
} realmrun_gamedata;

/* Load every record table found under `vfs` (built over the user's own data
 * root). `rules_name` (may be NULL) names one .rul file at the VFS root; a
 * missing or malformed rules file leaves has_rules = 0 (never fatal — the
 * game falls back to the neutral rules placeholders). Every pool read is
 * best-effort: corrupt/over-long files and over-full pools are skipped and
 * counted in *_skipped. Returns REALMRUN_E_INVALID on NULL args (gd zeroed
 * first), otherwise REALMRUN_OK with gd->loaded = 1. */
realmrun_err realmrun_gamedata_load(realmrun_gamedata *gd, const realmrun_vfs *vfs,
                                    const char *rules_name);

/* Attach the loaded pools to `cfg` (which must outlive the game it builds):
 * arms/her/itm records + spell table with parallel stems + rules, and
 * strong_neutrals = 1 iff F-12 (`neutrals`) is enabled under `cp` (NULL cp =>
 * off). Pure field copies of pointers/counts; `gd` must outlive `cfg`'s game.
 * A gd that was never loaded attaches nothing (cfg untouched except the
 * strong_neutrals gate, which is always refreshed). */
void realmrun_gamedata_cfg(const realmrun_gamedata *gd, realmrun_game_config *cfg,
                           const realmrun_codepatch *cp);

/* Copy the file stem of loaded spell `i` ("" when out of range). */
const char *realmrun_gamedata_spl_stem(const realmrun_gamedata *gd, size_t i);

#endif
