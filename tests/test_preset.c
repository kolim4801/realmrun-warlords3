/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "test_util.h"

#include <string.h>

#include "../src/core/preset.h"

/* REALMRUN_PRESET_FILE is the absolute path to the shipped
 * presets/frontier-claw.toml, injected by CMake (see tests/CMakeLists.txt). */
#ifndef REALMRUN_PRESET_FILE
#error "REALMRUN_PRESET_FILE must be defined by the build"
#endif

/* Parse a NUL-terminated string (len = strlen). */
static realmrun_err parse_str(const char *text, realmrun_preset *out,
                              realmrun_preset_error *err)
{
    return realmrun_preset_parse(text, strlen(text), out, err);
}

/* --- the shipped preset: every key value asserted ------------------------- */

static void test_shipped_preset(void)
{
    FILE *f = fopen(REALMRUN_PRESET_FILE, "rb");
    CHECK(f != NULL);
    if (!f) return;
    static char buf[8192];
    size_t n = fread(buf, 1, sizeof buf, f);
    CHECK(n > 0 && n < sizeof buf); /* fits with room to spare */
    fclose(f);

    realmrun_preset p;
    realmrun_preset_error err;
    realmrun_err e = realmrun_preset_parse(buf, n, &p, &err);
    CHECK(e == REALMRUN_OK);

    /* Every key from the MASTER-PLAN T-M7-02 row. */
    CHECK(strcmp(p.data, "base") == 0);
    CHECK(strcmp(p.overlay, "frontier") == 0);
    CHECK(strcmp(p.rules, "Frontier.rul") == 0);
    CHECK(strcmp(p.campaigns, "all") == 0);
    CHECK(p.codepatch_fixes == 1);
    CHECK(p.res_w == 640);
    CHECK(p.res_h == 480);
    CHECK(p.scaling == REALMRUN_PRESET_SCALE_NEAREST);
    CHECK(p.pause_when_hidden == 1);
    CHECK(p.music == 1);
    CHECK(realmrun_input_is_selected(&p.input, REALMRUN_INPUT_CONTROLLER));
    CHECK(realmrun_input_is_selected(&p.input, REALMRUN_INPUT_TOUCH));
    CHECK(realmrun_input_is_selected(&p.input, REALMRUN_INPUT_MOUSE));
    CHECK(realmrun_input_is_selected(&p.input, REALMRUN_INPUT_KEYBOARD));
    CHECK(!realmrun_input_is_selected(&p.input, REALMRUN_INPUT_PEN));
    CHECK(!realmrun_input_is_selected(&p.input, REALMRUN_INPUT_JOYSTICK));
    CHECK(strcmp(p.controller, "claw-default") == 0);

    /* No fps key (D-016): the shipped preset uses only known keys, so no key is
     * warned as unknown -- in particular there is no fps / fps_cap. */
    CHECK(p.warn_count == 0);
    CHECK(p.warn_stored == 0);
}

/* The codepatch mapping drives only the master switch, with the shipped W3CP
 * group defaults otherwise (production-time off). */
static void test_codepatch_mapping(void)
{
    realmrun_preset p;
    realmrun_preset_init(&p);

    realmrun_codepatch cp;
    p.codepatch_fixes = 1;
    realmrun_preset_codepatch(&p, &cp);
    CHECK(cp.master == 1);
    CHECK(realmrun_codepatch_group_enabled(&cp, REALMRUN_CODEPATCH_G_DIPLOMACY_BUGS));
    CHECK(!realmrun_codepatch_group_enabled(&cp, REALMRUN_CODEPATCH_G_PRODUCTION_TIME));

    p.codepatch_fixes = 0;
    realmrun_preset_codepatch(&p, &cp);
    CHECK(cp.master == 0);
    /* master off => no fix active, vanilla exactly */
    CHECK(!realmrun_codepatch_enabled(&cp, REALMRUN_CODEPATCH_F01));

    /* 12-wire3a: per-group codepatch.<group> keys parsed via the group-name table,
     * with unknown groups rejected as errors (not warnings). */
    realmrun_preset_error err;
    const char *grp_cfg =
        "codepatch_fixes = on\n"
        "codepatch.production-time = on\n"
        "codepatch.city = off\n"
        "codepatch.diplomacy-bugs = false\n"
        "codepatch.acid-lightning-bugs = true\n";
    CHECK(parse_str(grp_cfg, &p, &err) == REALMRUN_OK);
    CHECK(p.warn_count == 0);
    realmrun_preset_codepatch(&p, &cp);
    CHECK(cp.master == 1);
    CHECK(realmrun_codepatch_group_enabled(&cp, REALMRUN_CODEPATCH_G_PRODUCTION_TIME));
    CHECK(realmrun_codepatch_enabled(&cp, REALMRUN_CODEPATCH_F20));
    CHECK(!realmrun_codepatch_group_enabled(&cp, REALMRUN_CODEPATCH_G_CITY));
    CHECK(!realmrun_codepatch_enabled(&cp, REALMRUN_CODEPATCH_F13));
    CHECK(!realmrun_codepatch_group_enabled(&cp, REALMRUN_CODEPATCH_G_DIPLOMACY_BUGS));
    CHECK(!realmrun_codepatch_enabled(&cp, REALMRUN_CODEPATCH_F01));
    CHECK(realmrun_codepatch_group_enabled(&cp, REALMRUN_CODEPATCH_G_ACID_LIGHTNING_BUGS));
    CHECK(realmrun_codepatch_enabled(&cp, REALMRUN_CODEPATCH_F04));
    CHECK(realmrun_codepatch_group_enabled(&cp, REALMRUN_CODEPATCH_G_HP));

    /* Unknown codepatch.<group> is an error, not a warning. */
    CHECK(parse_str("codepatch.no-such-group = on\n", &p, &err) == REALMRUN_E_INVALID);
    CHECK(err.line == 1);
    CHECK(err.message[0] != '\0');
    CHECK(parse_str("codepatch. = on\n", &p, &err) == REALMRUN_E_INVALID);
    CHECK(err.line == 1);

    /* Duplicate codepatch.<group> is an error on the second line. */
    CHECK(parse_str("codepatch.city = on\ncodepatch.city = off\n", &p, &err) == REALMRUN_E_INVALID);
    CHECK(err.line == 2);

    /* Bad boolean value on codepatch.<group> is an error. */
    CHECK(parse_str("codepatch.city = maybe\n", &p, &err) == REALMRUN_E_INVALID);
    CHECK(err.line == 1);
}

/* --- defaults + scaling-name --------------------------------------------- */

static void test_defaults(void)
{
    realmrun_preset p;
    realmrun_preset_init(&p);
    CHECK(p.codepatch_fixes == 1);
    CHECK(p.res_w == 640 && p.res_h == 480);
    CHECK(p.scaling == REALMRUN_PRESET_SCALE_NEAREST);
    CHECK(p.pause_when_hidden == 1);
    CHECK(p.music == 1);
    CHECK(strcmp(p.controller, "claw-default") == 0);

    CHECK(strcmp(realmrun_preset_scaling_name(REALMRUN_PRESET_SCALE_NEAREST), "nearest") == 0);
    CHECK(strcmp(realmrun_preset_scaling_name(REALMRUN_PRESET_SCALE_INTEGER), "integer") == 0);
}

/* --- value-type coverage -------------------------------------------------- */

static void test_value_types(void)
{
    realmrun_preset p;
    realmrun_preset_error err;

    /* integer scaling, bool as true/false, tables tolerated, comments ignored */
    const char *ok =
        "# header\n"
        "[paths]\n"
        "data = \"d\"\n"
        "overlay = \"o\"\n"
        "scaling = \"integer\"\n"
        "codepatch_fixes = off\n"
        "pause_when_hidden = false\n"
        "music = true\n"
        "resolution = [ 1280 , 720 ]\n"   /* whitespace tolerance */
        "input = [\"touch\"]\n";
    CHECK(parse_str(ok, &p, &err) == REALMRUN_OK);
    CHECK(p.scaling == REALMRUN_PRESET_SCALE_INTEGER);
    CHECK(p.codepatch_fixes == 0);
    CHECK(p.pause_when_hidden == 0);
    CHECK(p.music == 1);
    CHECK(p.res_w == 1280 && p.res_h == 720);
    CHECK(realmrun_input_is_selected(&p.input, REALMRUN_INPUT_TOUCH));
    CHECK(!realmrun_input_is_selected(&p.input, REALMRUN_INPUT_MOUSE));
    /* unspecified keys keep defaults */
    CHECK(strcmp(p.rules, "") == 0);
    CHECK(strcmp(p.controller, "claw-default") == 0);
}

/* --- negatives ------------------------------------------------------------ */

static void test_bad_line(void)
{
    realmrun_preset p;
    realmrun_preset_error err;
    /* line 2 has no '=' */
    realmrun_err e = parse_str("rules = \"R\"\njunk-no-equals\n", &p, &err);
    CHECK(e == REALMRUN_E_INVALID);
    CHECK(err.line == 2);
    CHECK(err.message[0] != '\0');
}

static void test_overlong(void)
{
    realmrun_preset p;
    realmrun_preset_error err;
    /* rules bound is REALMRUN_PRESET_NAME_MAX (64); build a value above it */
    char line[256];
    size_t pos = 0;
    pos += (size_t)snprintf(line + pos, sizeof line - pos, "rules = \"");
    for (int i = 0; i < REALMRUN_PRESET_NAME_MAX + 5; i++) line[pos++] = 'x';
    line[pos++] = '"';
    line[pos++] = '\n';
    line[pos] = '\0';
    realmrun_err e = realmrun_preset_parse(line, pos, &p, &err);
    CHECK(e == REALMRUN_E_INVALID);
    CHECK(err.line == 1);
}

static void test_duplicate(void)
{
    realmrun_preset p;
    realmrun_preset_error err;
    realmrun_err e = parse_str("music = on\nmusic = off\n", &p, &err);
    CHECK(e == REALMRUN_E_INVALID);
    CHECK(err.line == 2);
}

static void test_bad_scaling(void)
{
    realmrun_preset p;
    realmrun_preset_error err;
    realmrun_err e = parse_str("scaling = \"linear\"\n", &p, &err);
    CHECK(e == REALMRUN_E_INVALID);
    CHECK(err.line == 1);
}

static void test_bad_input_token(void)
{
    realmrun_preset p;
    realmrun_preset_error err;
    realmrun_err e = parse_str("input = [\"controller\", \"gamepad\"]\n", &p, &err);
    CHECK(e == REALMRUN_E_INVALID);
    CHECK(err.line == 1);

    /* an empty input list is rejected (at least one class) */
    e = parse_str("input = []\n", &p, &err);
    CHECK(e == REALMRUN_E_INVALID);

    /* a bare (unquoted) class token is rejected */
    e = parse_str("input = [touch]\n", &p, &err);
    CHECK(e == REALMRUN_E_INVALID);
}

static void test_bad_resolution(void)
{
    realmrun_preset p;
    realmrun_preset_error err;
    /* wrong arity */
    CHECK(parse_str("resolution = [640]\n", &p, &err) == REALMRUN_E_INVALID);
    /* non-int component */
    CHECK(parse_str("resolution = [640, \"480\"]\n", &p, &err) == REALMRUN_E_INVALID);
    /* non-positive */
    CHECK(parse_str("resolution = [640, 0]\n", &p, &err) == REALMRUN_E_INVALID);
}

static void test_unknown_key_warns(void)
{
    realmrun_preset p;
    realmrun_preset_error err;
    /* fps must NOT be honoured (D-016) -- it is an unknown key: a warning, not
     * fatal, and the rest of the file still parses. */
    realmrun_err e = parse_str("fps = 60\nrules = \"R\"\n", &p, &err);
    CHECK(e == REALMRUN_OK);
    CHECK(p.warn_count == 1);
    CHECK(p.warn_stored == 1);
    CHECK(strcmp(p.warn[0], "fps") == 0);
    CHECK(strcmp(p.rules, "R") == 0);
}

static void test_null_safety(void)
{
    realmrun_preset p;
    realmrun_preset_error err;
    CHECK(realmrun_preset_parse(NULL, 0, &p, &err) == REALMRUN_E_INVALID);
    CHECK(realmrun_preset_parse("x = 1", 5, NULL, &err) == REALMRUN_E_INVALID);
    /* err may be NULL */
    CHECK(realmrun_preset_parse(NULL, 0, &p, NULL) == REALMRUN_E_INVALID);

    /* init / codepatch / scaling-name NULL tolerance */
    realmrun_preset_init(NULL); /* must not crash */
    realmrun_preset_codepatch(NULL, NULL);
    realmrun_codepatch cp;
    realmrun_preset_init(&p);
    realmrun_preset_codepatch(&p, &cp); /* ok */
    CHECK(realmrun_preset_scaling_name((realmrun_preset_scaling)99) == NULL);
}

int main(void)
{
    test_shipped_preset();
    test_codepatch_mapping();
    test_defaults();
    test_value_types();
    test_bad_line();
    test_overlong();
    test_duplicate();
    test_bad_scaling();
    test_bad_input_token();
    test_bad_resolution();
    test_unknown_key_warns();
    test_null_safety();
    TEST_EXIT();
}
