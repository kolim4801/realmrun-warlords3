/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "gamedata.h"

#include <stdlib.h>
#include <string.h>

#include "rul.h"

/* Copy the basename-without-extension of a lowercase '/'-separated request
 * path ("army/fr_orc.arm" -> "fr_orc"). Truncates to the stem buffer. */
static void stem_of(const char *path, char *out, size_t cap)
{
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    const char *dot = strrchr(base, '.');
    size_t n = (dot && dot != base) ? (size_t)(dot - base) : strlen(base);
    if (n >= cap) n = cap - 1;
    memcpy(out, base, n);
    out[n] = '\0';
}

static int has_ext(const char *path, const char *ext)
{
    size_t pl = strlen(path), el = strlen(ext);
    return pl > el + 1 && path[pl - el - 1] == '.' &&
           strcmp(path + pl - el, ext) == 0;
}

static int under_dir(const char *path, const char *dir)
{
    size_t dl = strlen(dir);
    return strncmp(path, dir, dl) == 0 && path[dl] == '/';
}

/* One table pass: for every indexed entry under <dir>/ with the extension,
 * read + parse it into the pool; count skips (read/parse failure, full pool).
 * `pre` names the gd fields (pre##_count/ _skipped/ s[]/ _stems[]), `maxs`
 * the pool-bound constant (REALMRUN_GAMEDATA_<maxs>_MAX). The readers differ
 * only in record type, so the loop is macro'd to stay flat and alloc-free
 * apart from the one per-file read buffer. */
#define LOAD_TABLE(pre, maxs, DIR, EXT, READ)                                  \
    do {                                                                       \
        for (size_t i_ = 0; i_ < realmrun_vfs_entry_count(vfs); i_++) {        \
            char req[256];                                                     \
            if (realmrun_vfs_entry(vfs, i_, req, sizeof(req)) != REALMRUN_OK)  \
                continue;                                                      \
            if (!under_dir(req, DIR) || !has_ext(req, EXT))                    \
                continue;                                                      \
            if (gd->pre##_count >= (size_t)REALMRUN_GAMEDATA_##maxs##_MAX) {   \
                gd->pre##_skipped++;                                           \
                continue;                                                      \
            }                                                                  \
            unsigned char *data = NULL;                                        \
            size_t len = 0;                                                    \
            if (realmrun_vfs_read_file(vfs, req, &data, &len) != REALMRUN_OK) {\
                gd->pre##_skipped++;                                           \
                continue;                                                      \
            }                                                                  \
            size_t idx = gd->pre##_count;                                      \
            if (READ(data, len, &gd->pre##s[idx]) == REALMRUN_OK) {            \
                stem_of(req, gd->pre##_stems[idx], REALMRUN_GAMEDATA_STEM_MAX);\
                gd->pre##_count = idx + 1;                                     \
            } else {                                                           \
                gd->pre##_skipped++;                                           \
            }                                                                  \
            free(data);                                                        \
        }                                                                      \
    } while (0)

static void load_rules(realmrun_gamedata *gd, const realmrun_vfs *vfs,
                       const char *rules_name)
{
    gd->has_rules = 0;
    memset(&gd->rules, 0, sizeof(gd->rules));
    if (!rules_name || !rules_name[0])
        return;
    unsigned char *text = NULL;
    size_t len = 0;
    if (realmrun_vfs_read_file(vfs, rules_name, &text, &len) != REALMRUN_OK)
        return; /* missing rules file: neutral placeholders stay (documented) */

    realmrun_rul_doc doc;
    int err_line = 0;
    if (realmrun_rul_parse((const char *)text, len, &doc, &err_line) ==
        REALMRUN_OK) {
        if (realmrun_rules_load(&doc, &gd->rules) == REALMRUN_OK)
            gd->has_rules = 1;
        realmrun_rul_free(&doc);
    }
    free(text);
}

realmrun_err realmrun_gamedata_load(realmrun_gamedata *gd, const realmrun_vfs *vfs,
                                    const char *rules_name)
{
    if (!gd || !vfs)
        return REALMRUN_E_INVALID;
    memset(gd, 0, sizeof(*gd));

    LOAD_TABLE(arm, ARMS, "army", "arm", realmrun_arm_read);
    LOAD_TABLE(her, HERS, "hero", "her", realmrun_her_read);
    LOAD_TABLE(spl, SPLS, "spell", "spl", realmrun_spl_read_lenient);
    LOAD_TABLE(itm, ITMS, "items", "itm", realmrun_itm_read);
    load_rules(gd, vfs, rules_name);

    /* Build the pointer view AFTER the table pass (see gamedata.h): the game
     * config consumes spell_stems as const char*[i], never char[][N]. */
    for (size_t i = 0; i < REALMRUN_GAMEDATA_SPLS_MAX; i++)
        gd->spl_stem_ptrs[i] = i < gd->spl_count ? gd->spl_stems[i] : NULL;

    gd->loaded = 1;
    return REALMRUN_OK;
}

void realmrun_gamedata_cfg(const realmrun_gamedata *gd, realmrun_game_config *cfg,
                           const realmrun_codepatch *cp)
{
    if (!cfg)
        return;
    /* F-12 gate is refreshed even for an unloaded gd (a NULL cp or disabled
     * fix must turn strong neutrals OFF, never leave a stale 1). A NULL cp is
     * vanilla by the repo convention (realmrun_codepatch_enabled does not
     * guard it, victory_view does the same wrap). */
    cfg->strong_neutrals =
        (gd && gd->loaded && cp &&
         realmrun_codepatch_enabled(cp, REALMRUN_CODEPATCH_F12))
            ? 1
            : 0;
    if (!gd || !gd->loaded)
        return;
    cfg->arms        = gd->arms;
    cfg->arm_count   = gd->arm_count;
    cfg->her_records = gd->hers;
    cfg->her_count   = gd->her_count;
    cfg->itm_records = gd->itms;
    cfg->itm_count   = gd->itm_count;
    cfg->spells      = gd->spls;
    cfg->spell_stems = gd->spl_stem_ptrs;
    cfg->spell_count = gd->spl_count;
    cfg->rules       = gd->has_rules ? &gd->rules : NULL;
}

const char *realmrun_gamedata_spl_stem(const realmrun_gamedata *gd, size_t i)
{
    if (!gd || i >= gd->spl_count)
        return "";
    return gd->spl_stems[i];
}
