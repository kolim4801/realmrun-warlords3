/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "codepatch.h"

#include <stdio.h>
#include <string.h>

/* --- static tables (no heap anywhere in this module) ------------------- */

/* Fix F-xx -> its W3CP cfg group. F-01/F-02 share diplomacy-bugs. */
static const realmrun_codepatch_group FIX_GROUP[REALMRUN_CODEPATCH_FIX_COUNT] = {
    [REALMRUN_CODEPATCH_F01] = REALMRUN_CODEPATCH_G_DIPLOMACY_BUGS,
    [REALMRUN_CODEPATCH_F02] = REALMRUN_CODEPATCH_G_DIPLOMACY_BUGS,
    [REALMRUN_CODEPATCH_F03] = REALMRUN_CODEPATCH_G_DIPLOMACY_MOD,
    [REALMRUN_CODEPATCH_F04] = REALMRUN_CODEPATCH_G_ACID_LIGHTNING_BUGS,
    [REALMRUN_CODEPATCH_F05] = REALMRUN_CODEPATCH_G_SPELL_WEIGHING_BUG,
    [REALMRUN_CODEPATCH_F06] = REALMRUN_CODEPATCH_G_SPELLS,
    [REALMRUN_CODEPATCH_F07] = REALMRUN_CODEPATCH_G_AI_SKILLS,
    [REALMRUN_CODEPATCH_F08] = REALMRUN_CODEPATCH_G_PRINT_CONQUERED_CITY,
    [REALMRUN_CODEPATCH_F09] = REALMRUN_CODEPATCH_G_LOW_SPACE_BUG,
    [REALMRUN_CODEPATCH_F10] = REALMRUN_CODEPATCH_G_VERSION,
    [REALMRUN_CODEPATCH_F11] = REALMRUN_CODEPATCH_G_HP,
    [REALMRUN_CODEPATCH_F12] = REALMRUN_CODEPATCH_G_NEUTRALS,
    [REALMRUN_CODEPATCH_F13] = REALMRUN_CODEPATCH_G_CITY,
    [REALMRUN_CODEPATCH_F14] = REALMRUN_CODEPATCH_G_UPKEEP,
    [REALMRUN_CODEPATCH_F15] = REALMRUN_CODEPATCH_G_QUEST_PENALTY,
    [REALMRUN_CODEPATCH_F16] = REALMRUN_CODEPATCH_G_QUEST_COMMUNISM,
    [REALMRUN_CODEPATCH_F17] = REALMRUN_CODEPATCH_G_QUESTS,
    [REALMRUN_CODEPATCH_F18] = REALMRUN_CODEPATCH_G_SITES_INCOME,
    [REALMRUN_CODEPATCH_F19] = REALMRUN_CODEPATCH_G_MAP_VIEW,
    [REALMRUN_CODEPATCH_F20] = REALMRUN_CODEPATCH_G_PRODUCTION_TIME,
};

/* Group -> cfg name (the W3CP name without the `wl3-` prefix). */
static const char *const GROUP_NAME[REALMRUN_CODEPATCH_GROUP_COUNT] = {
    [REALMRUN_CODEPATCH_G_DIPLOMACY_BUGS]       = "diplomacy-bugs",
    [REALMRUN_CODEPATCH_G_DIPLOMACY_MOD]        = "diplomacy-mod",
    [REALMRUN_CODEPATCH_G_ACID_LIGHTNING_BUGS]  = "acid-lightning-bugs",
    [REALMRUN_CODEPATCH_G_SPELL_WEIGHING_BUG]   = "spell-weighing-bug",
    [REALMRUN_CODEPATCH_G_SPELLS]               = "spells",
    [REALMRUN_CODEPATCH_G_AI_SKILLS]            = "ai-skills",
    [REALMRUN_CODEPATCH_G_PRINT_CONQUERED_CITY] = "print-conquered-city",
    [REALMRUN_CODEPATCH_G_LOW_SPACE_BUG]        = "low-space-bug",
    [REALMRUN_CODEPATCH_G_VERSION]              = "version",
    [REALMRUN_CODEPATCH_G_HP]                   = "hp",
    [REALMRUN_CODEPATCH_G_NEUTRALS]             = "neutrals",
    [REALMRUN_CODEPATCH_G_CITY]                 = "city",
    [REALMRUN_CODEPATCH_G_UPKEEP]               = "upkeep",
    [REALMRUN_CODEPATCH_G_QUEST_PENALTY]        = "quest-penalty",
    [REALMRUN_CODEPATCH_G_QUEST_COMMUNISM]      = "quest-communism",
    [REALMRUN_CODEPATCH_G_QUESTS]               = "quests",
    [REALMRUN_CODEPATCH_G_SITES_INCOME]         = "sites-income",
    [REALMRUN_CODEPATCH_G_MAP_VIEW]             = "map-view",
    [REALMRUN_CODEPATCH_G_PRODUCTION_TIME]      = "production-time",
};

/* --- defaults / mapping / queries ------------------------------------- */

void realmrun_codepatch_defaults(realmrun_codepatch *cfg)
{
    cfg->master = 1;
    for (int g = 0; g < REALMRUN_CODEPATCH_GROUP_COUNT; g++)
        cfg->group[g] = 1;
    /* W3CP shipped cfg: every group on except production-time. */
    cfg->group[REALMRUN_CODEPATCH_G_PRODUCTION_TIME] = 0;
}

realmrun_codepatch_group realmrun_codepatch_fix_group(realmrun_codepatch_fix fix)
{
    if (fix < 0 || fix >= REALMRUN_CODEPATCH_FIX_COUNT)
        return REALMRUN_CODEPATCH_GROUP_COUNT;
    return FIX_GROUP[fix];
}

const char *realmrun_codepatch_group_name(realmrun_codepatch_group g)
{
    if (g < 0 || g >= REALMRUN_CODEPATCH_GROUP_COUNT) return "";
    return GROUP_NAME[g];
}

int realmrun_codepatch_group_by_name(const char *name, realmrun_codepatch_group *out)
{
    if (!name) return 0;
    for (int g = 0; g < REALMRUN_CODEPATCH_GROUP_COUNT; g++) {
        if (strcmp(name, GROUP_NAME[g]) == 0) {
            if (out) *out = (realmrun_codepatch_group)g;
            return 1;
        }
    }
    return 0;
}

int realmrun_codepatch_group_enabled(const realmrun_codepatch *cfg,
                                     realmrun_codepatch_group g)
{
    if (!cfg->master) return 0;
    if (g < 0 || g >= REALMRUN_CODEPATCH_GROUP_COUNT) return 0;
    return cfg->group[g] ? 1 : 0;
}

int realmrun_codepatch_enabled(const realmrun_codepatch *cfg, realmrun_codepatch_fix fix)
{
    realmrun_codepatch_group g = realmrun_codepatch_fix_group(fix);
    if (g == REALMRUN_CODEPATCH_GROUP_COUNT) return 0;
    return realmrun_codepatch_group_enabled(cfg, g);
}

/* --- key=value parse (no heap: scans the const text in place) ---------- */

static char lc(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}

/* [b,e) equals the on/off word? Sets *out (1=on, 0=off). Case-insensitive. */
static int parse_onoff(const char *b, const char *e, int *out)
{
    size_t n = (size_t)(e - b);
    if (n == 2 && lc(b[0]) == 'o' && lc(b[1]) == 'n') { *out = 1; return 1; }
    if (n == 3 && lc(b[0]) == 'o' && lc(b[1]) == 'f' && lc(b[2]) == 'f') { *out = 0; return 1; }
    return 0;
}

/* Copy [b,e) into a bounded NUL-terminated string (truncated if too long). */
static void bounded_copy(char *dst, size_t cap, const char *b, const char *e)
{
    size_t n = (size_t)(e - b), i = 0;
    for (; i + 1 < cap && i < n; i++) dst[i] = b[i];
    dst[i] = '\0';
}

/* Record a reported key name into the next free slot, if any remain. */
static void report_name(char names[][REALMRUN_CODEPATCH_KEY_MAX], int *count,
                        const char *b, const char *e)
{
    if (*count < REALMRUN_CODEPATCH_REPORT_MAX)
        bounded_copy(names[(*count)++], REALMRUN_CODEPATCH_KEY_MAX, b, e);
}

realmrun_err realmrun_codepatch_parse(realmrun_codepatch *cfg, const char *text, size_t len,
                                      realmrun_codepatch_parse_report *report)
{
    realmrun_codepatch_parse_report rep;
    memset(&rep, 0, sizeof(rep));
    if (!text) { if (report) *report = rep; return REALMRUN_OK; }

    static const char PREFIX[] = "codepatch.";
    const size_t PREFIX_LEN = sizeof(PREFIX) - 1;

    const char *p = text, *end = text + len;
    while (p < end) {
        const char *q = memchr(p, '\n', (size_t)(end - p));
        const char *line_end = q ? q : end;
        const char *next = q ? q + 1 : end;

        /* Trim leading blanks and a trailing CR / blanks. */
        const char *b = p;
        while (b < line_end && (*b == ' ' || *b == '\t')) b++;
        const char *e = line_end;
        while (e > b && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r')) e--;

        p = next;
        if (b == e || *b == '#') continue;          /* blank / comment */

        const char *eq = memchr(b, '=', (size_t)(e - b));
        if (!eq) {                                   /* not key=value: ignore, report */
            rep.unknown++;
            report_name(rep.unknown_name, &rep.unknown_names, b, e);
            continue;
        }

        /* key = [b, keye), value = [valb, e), each inner-trimmed. */
        const char *keye = eq;
        while (keye > b && (keye[-1] == ' ' || keye[-1] == '\t')) keye--;
        const char *valb = eq + 1;
        while (valb < e && (*valb == ' ' || *valb == '\t')) valb++;
        size_t klen = (size_t)(keye - b);

        /* Which codepatch key, if any? */
        int is_master = (klen == 15 && memcmp(b, "codepatch_fixes", 15) == 0);
        realmrun_codepatch_group grp = REALMRUN_CODEPATCH_GROUP_COUNT;
        int is_group = 0;
        if (!is_master && klen > PREFIX_LEN && memcmp(b, PREFIX, PREFIX_LEN) == 0) {
            char gname[REALMRUN_CODEPATCH_KEY_MAX];
            bounded_copy(gname, sizeof(gname), b + PREFIX_LEN, keye);
            is_group = realmrun_codepatch_group_by_name(gname, &grp);
        }

        if (!is_master && !is_group) {               /* some other setting */
            rep.unknown++;
            report_name(rep.unknown_name, &rep.unknown_names, b, keye);
            continue;
        }

        int onoff;
        if (!parse_onoff(valb, e, &onoff)) {         /* bad value: keep default */
            rep.bad++;
            report_name(rep.bad_name, &rep.bad_names, b, keye);
            continue;
        }

        if (is_master) cfg->master = onoff;
        else cfg->group[grp] = onoff;
        rep.applied++;
    }

    if (report) *report = rep;
    return REALMRUN_OK;
}

realmrun_err realmrun_codepatch_serialize(const realmrun_codepatch *cfg, char *buf, size_t cap,
                                          size_t *out_len)
{
    if (out_len) *out_len = 0;
    if (!buf || cap == 0) return REALMRUN_E_OVERRUN;

    size_t n = 0;
    int w;
#define APPEND(...)                                                       \
    do {                                                                  \
        w = snprintf(buf + n, cap - n, __VA_ARGS__);                      \
        if (w < 0 || (size_t)w >= cap - n) return REALMRUN_E_OVERRUN;     \
        n += (size_t)w;                                                   \
    } while (0)

    APPEND("# realmrun Warlords III Code Patch (trixy) fix switches\n");
    APPEND("codepatch_fixes=%s\n", cfg->master ? "on" : "off");
    for (int g = 0; g < REALMRUN_CODEPATCH_GROUP_COUNT; g++)
        APPEND("codepatch.%s=%s\n", GROUP_NAME[g], cfg->group[g] ? "on" : "off");
#undef APPEND

    if (out_len) *out_len = n;
    return REALMRUN_OK;
}
