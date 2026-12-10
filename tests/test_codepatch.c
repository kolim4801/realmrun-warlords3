/* SPDX-License-Identifier: GPL-3.0-or-later */
/* L1 tests for the W3CP fix switch plumbing (BACKLOG 12a, FORMATS §S-M5-W3CP).
 * Synthetic settings text only; no gamedata, no W3CP files. */
#include "codepatch.h"
#include "test_util.h"

#include <string.h>

/* Expected shipped-cfg default for each group: on, except production-time. */
static int expect_default_on(realmrun_codepatch_group g)
{
    return g != REALMRUN_CODEPATCH_G_PRODUCTION_TIME;
}

static void test_defaults(void)
{
    realmrun_codepatch cfg;
    realmrun_codepatch_defaults(&cfg);

    CHECK(cfg.master == 1);                       /* codepatch_fixes on by default */
    for (int g = 0; g < REALMRUN_CODEPATCH_GROUP_COUNT; g++)
        CHECK(cfg.group[g] == expect_default_on((realmrun_codepatch_group)g));

    /* production-time is the one group off in the shipped cfg. */
    CHECK(cfg.group[REALMRUN_CODEPATCH_G_PRODUCTION_TIME] == 0);

    /* Every fix except the production-time one is active with defaults. */
    for (int f = 0; f < REALMRUN_CODEPATCH_FIX_COUNT; f++) {
        int want = (f != REALMRUN_CODEPATCH_F20);
        CHECK(realmrun_codepatch_enabled(&cfg, (realmrun_codepatch_fix)f) == want);
    }
}

static void test_fix_group_mapping(void)
{
    /* All 20 fixes map to a real group. */
    for (int f = 0; f < REALMRUN_CODEPATCH_FIX_COUNT; f++) {
        realmrun_codepatch_group g = realmrun_codepatch_fix_group((realmrun_codepatch_fix)f);
        CHECK(g >= 0 && g < REALMRUN_CODEPATCH_GROUP_COUNT);
    }
    /* F-01 and F-02 share diplomacy-bugs. */
    CHECK(realmrun_codepatch_fix_group(REALMRUN_CODEPATCH_F01)
          == REALMRUN_CODEPATCH_G_DIPLOMACY_BUGS);
    CHECK(realmrun_codepatch_fix_group(REALMRUN_CODEPATCH_F02)
          == REALMRUN_CODEPATCH_G_DIPLOMACY_BUGS);
    CHECK(realmrun_codepatch_fix_group(REALMRUN_CODEPATCH_F20)
          == REALMRUN_CODEPATCH_G_PRODUCTION_TIME);

    /* Names match the spec cfg names. */
    CHECK(strcmp(realmrun_codepatch_group_name(REALMRUN_CODEPATCH_G_DIPLOMACY_BUGS),
                 "diplomacy-bugs") == 0);
    CHECK(strcmp(realmrun_codepatch_group_name(REALMRUN_CODEPATCH_G_PRINT_CONQUERED_CITY),
                 "print-conquered-city") == 0);
    CHECK(strcmp(realmrun_codepatch_group_name(REALMRUN_CODEPATCH_G_PRODUCTION_TIME),
                 "production-time") == 0);

    /* Out-of-range guards. */
    CHECK(realmrun_codepatch_fix_group(REALMRUN_CODEPATCH_FIX_COUNT)
          == REALMRUN_CODEPATCH_GROUP_COUNT);
    CHECK(realmrun_codepatch_group_name(REALMRUN_CODEPATCH_GROUP_COUNT)[0] == '\0');

    /* group_by_name round-trips every name; unknown name fails. */
    for (int g = 0; g < REALMRUN_CODEPATCH_GROUP_COUNT; g++) {
        realmrun_codepatch_group got;
        CHECK(realmrun_codepatch_group_by_name(
                  realmrun_codepatch_group_name((realmrun_codepatch_group)g), &got));
        CHECK(got == (realmrun_codepatch_group)g);
    }
    CHECK(realmrun_codepatch_group_by_name("no-such-group", NULL) == 0);
    CHECK(realmrun_codepatch_group_by_name("wl3-hp", NULL) == 0); /* prefix must be gone */
}

static void test_master_off_is_vanilla(void)
{
    realmrun_codepatch cfg;
    realmrun_codepatch_defaults(&cfg);
    cfg.master = 0;

    /* Master off => every fix disabled, regardless of group flags. */
    for (int f = 0; f < REALMRUN_CODEPATCH_FIX_COUNT; f++)
        CHECK(realmrun_codepatch_enabled(&cfg, (realmrun_codepatch_fix)f) == 0);
    for (int g = 0; g < REALMRUN_CODEPATCH_GROUP_COUNT; g++)
        CHECK(realmrun_codepatch_group_enabled(&cfg, (realmrun_codepatch_group)g) == 0);

    /* Even with every group forced on, master off wins (vanilla). */
    for (int g = 0; g < REALMRUN_CODEPATCH_GROUP_COUNT; g++) cfg.group[g] = 1;
    for (int f = 0; f < REALMRUN_CODEPATCH_FIX_COUNT; f++)
        CHECK(realmrun_codepatch_enabled(&cfg, (realmrun_codepatch_fix)f) == 0);
}

static void test_per_group_override(void)
{
    realmrun_codepatch cfg;
    realmrun_codepatch_defaults(&cfg);

    /* Turn one on-by-default group off: only its fix(es) go vanilla. */
    cfg.group[REALMRUN_CODEPATCH_G_HP] = 0;
    CHECK(realmrun_codepatch_enabled(&cfg, REALMRUN_CODEPATCH_F11) == 0);
    CHECK(realmrun_codepatch_enabled(&cfg, REALMRUN_CODEPATCH_F12) == 1); /* neutrals still on */

    /* Turn production-time on: its fix becomes active. */
    cfg.group[REALMRUN_CODEPATCH_G_PRODUCTION_TIME] = 1;
    CHECK(realmrun_codepatch_enabled(&cfg, REALMRUN_CODEPATCH_F20) == 1);

    /* Shared group affects both its fixes together. */
    cfg.group[REALMRUN_CODEPATCH_G_DIPLOMACY_BUGS] = 0;
    CHECK(realmrun_codepatch_enabled(&cfg, REALMRUN_CODEPATCH_F01) == 0);
    CHECK(realmrun_codepatch_enabled(&cfg, REALMRUN_CODEPATCH_F02) == 0);
}

static void test_roundtrip(void)
{
    realmrun_codepatch a;
    realmrun_codepatch_defaults(&a);
    /* Perturb a spread of fields so the round-trip is meaningful. */
    a.master = 0;
    a.group[REALMRUN_CODEPATCH_G_SPELLS] = 0;
    a.group[REALMRUN_CODEPATCH_G_PRODUCTION_TIME] = 1;
    a.group[REALMRUN_CODEPATCH_G_MAP_VIEW] = 0;

    char buf[REALMRUN_CODEPATCH_SERIAL_CAP];
    size_t len = 0;
    CHECK(realmrun_codepatch_serialize(&a, buf, sizeof(buf), &len) == REALMRUN_OK);
    CHECK(len > 0 && buf[len] == '\0' && strlen(buf) == len);

    realmrun_codepatch b;
    realmrun_codepatch_defaults(&b);              /* parse applies on top of defaults */
    realmrun_codepatch_parse_report rep;
    CHECK(realmrun_codepatch_parse(&b, buf, len, &rep) == REALMRUN_OK);

    CHECK(b.master == a.master);
    for (int g = 0; g < REALMRUN_CODEPATCH_GROUP_COUNT; g++)
        CHECK(b.group[g] == a.group[g]);
    CHECK(rep.applied == 1 + REALMRUN_CODEPATCH_GROUP_COUNT); /* master + every group */
    CHECK(rep.unknown == 0);
    CHECK(rep.bad == 0);

    /* A tiny serialise buffer is reported, not overrun. */
    char tiny[8];
    CHECK(realmrun_codepatch_serialize(&a, tiny, sizeof(tiny), &len) == REALMRUN_E_OVERRUN);
}

static void test_partial_and_unknown(void)
{
    realmrun_codepatch cfg;
    realmrun_codepatch_defaults(&cfg);

    /* Other subsystems' keys are ignored (preserved: parse never rewrites them)
     * and reported as unknown; comments/blanks skipped; a couple of codepatch
     * overrides applied. */
    const char *text =
        "# a shared settings file\n"
        "\n"
        "render=640x480x8\n"            /* unknown */
        "scale=nearest\n"              /* unknown */
        "codepatch_fixes=off\n"        /* applied */
        "  codepatch.hp = on \n"       /* applied, whitespace tolerated */
        "codepatch.city=OFF\n"         /* applied, case-insensitive value */
        "music=on\n";                  /* unknown */

    realmrun_codepatch_parse_report rep;
    CHECK(realmrun_codepatch_parse(&cfg, text, strlen(text), &rep) == REALMRUN_OK);

    CHECK(cfg.master == 0);
    CHECK(cfg.group[REALMRUN_CODEPATCH_G_HP] == 1);
    CHECK(cfg.group[REALMRUN_CODEPATCH_G_CITY] == 0);
    /* Untouched group keeps its default. */
    CHECK(cfg.group[REALMRUN_CODEPATCH_G_SPELLS] == 1);

    CHECK(rep.applied == 3);
    CHECK(rep.unknown == 3);           /* render, scale, music */
    CHECK(rep.bad == 0);
    CHECK(rep.unknown_names == 3);
    /* First captured unknown key name is "render". */
    CHECK(strcmp(rep.unknown_name[0], "render") == 0);
}

static void test_malformed(void)
{
    realmrun_codepatch cfg;
    realmrun_codepatch_defaults(&cfg);

    /* Bad values keep the default and are reported; unknown group under the
     * codepatch. prefix is an unknown key; a line with no '=' is unknown. */
    const char *text =
        "codepatch_fixes=maybe\n"      /* bad value -> master stays default on */
        "codepatch.hp=yes\n"           /* bad value -> hp stays default on */
        "codepatch.not-a-group=on\n"   /* unknown group */
        "garbage line without eq\n"    /* unknown (no '=') */
        "codepatch.=on\n";             /* empty group name -> unknown */

    realmrun_codepatch_parse_report rep;
    CHECK(realmrun_codepatch_parse(&cfg, text, strlen(text), &rep) == REALMRUN_OK);

    CHECK(cfg.master == 1);                        /* default kept */
    CHECK(cfg.group[REALMRUN_CODEPATCH_G_HP] == 1); /* default kept */
    CHECK(rep.applied == 0);
    CHECK(rep.bad == 2);                            /* codepatch_fixes, codepatch.hp */
    CHECK(rep.unknown == 3);                        /* not-a-group, no-eq, empty group */
    CHECK(rep.bad_names == 2);
    CHECK(strcmp(rep.bad_name[0], "codepatch_fixes") == 0);

    /* NULL text and empty text are tolerated. */
    realmrun_codepatch_parse_report rep2;
    CHECK(realmrun_codepatch_parse(&cfg, NULL, 0, &rep2) == REALMRUN_OK);
    CHECK(rep2.applied == 0 && rep2.unknown == 0 && rep2.bad == 0);
    CHECK(realmrun_codepatch_parse(&cfg, "", 0, &rep2) == REALMRUN_OK);
    CHECK(rep2.applied == 0 && rep2.unknown == 0 && rep2.bad == 0);
}

static void test_report_overflow(void)
{
    realmrun_codepatch cfg;
    realmrun_codepatch_defaults(&cfg);

    /* More unknown keys than the capture cap: counts stay exact, names cap. */
    char text[2048];
    size_t n = 0;
    for (int i = 0; i < REALMRUN_CODEPATCH_REPORT_MAX + 5; i++)
        n += (size_t)snprintf(text + n, sizeof(text) - n, "unknown_key_%d=1\n", i);

    realmrun_codepatch_parse_report rep;
    CHECK(realmrun_codepatch_parse(&cfg, text, n, &rep) == REALMRUN_OK);
    CHECK(rep.unknown == REALMRUN_CODEPATCH_REPORT_MAX + 5);
    CHECK(rep.unknown_names == REALMRUN_CODEPATCH_REPORT_MAX); /* capped */
}

int main(void)
{
    test_defaults();
    test_fix_group_mapping();
    test_master_off_is_vanilla();
    test_per_group_override();
    test_roundtrip();
    test_partial_and_unknown();
    test_malformed();
    test_report_overflow();
    TEST_EXIT();
}
