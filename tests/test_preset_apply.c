/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "test_util.h"

#include <string.h>

#include "../src/core/preset.h"
#include "../src/core/preset_apply.h"
#include "../src/platform/sdl_preset.h"

/* REALMRUN_PRESET_FILE is the absolute path to the shipped
 * presets/frontier-claw.toml, injected by CMake (see tests/CMakeLists.txt). */
#ifndef REALMRUN_PRESET_FILE
#error "REALMRUN_PRESET_FILE must be defined by the build"
#endif

/* Parse a NUL-terminated preset string, then map it onto the front-end config.
 * Asserts the parse succeeded so the mapping is always exercised on valid input;
 * headless, no SDL window. */
static void parse_apply(const char *text, realmrun_frontend_config *fe)
{
    realmrun_preset p;
    realmrun_preset_error err;
    realmrun_err e = realmrun_preset_parse(text, strlen(text), &p, &err);
    CHECK(e == REALMRUN_OK);
    realmrun_preset_apply(&p, fe);
}

/* --- the shipped preset: expected effective front-end config --------------- */

static void test_shipped_preset(void)
{
    FILE *f = fopen(REALMRUN_PRESET_FILE, "rb");
    CHECK(f != NULL);
    if (!f) return;
    static char buf[8192];
    size_t n = fread(buf, 1, sizeof buf, f);
    CHECK(n > 0 && n < sizeof buf);
    fclose(f);

    realmrun_preset p;
    realmrun_preset_error err;
    CHECK(realmrun_preset_parse(buf, n, &p, &err) == REALMRUN_OK);

    realmrun_frontend_config fe;
    realmrun_preset_apply(&p, &fe);

    /* Applied group (D-008 resolution, D-010 nearest fit, D-016 pause, 12-wire3a codepatch). */
    CHECK(fe.logical_w == 640);
    CHECK(fe.logical_h == 480);
    CHECK(fe.fit == REALMRUN_FIT_NEAREST);
    CHECK(fe.pause_when_hidden == 1);
    CHECK(fe.codepatch.master == 1);
    CHECK(realmrun_codepatch_enabled(&fe.codepatch, REALMRUN_CODEPATCH_F01) == 1);
    CHECK(realmrun_codepatch_enabled(&fe.codepatch, REALMRUN_CODEPATCH_F20) == 0);
    CHECK(fe.music == 1);

    /* Input selection carried verbatim (D-015). */
    CHECK(realmrun_input_is_selected(&fe.input, REALMRUN_INPUT_CONTROLLER));
    CHECK(realmrun_input_is_selected(&fe.input, REALMRUN_INPUT_TOUCH));
    CHECK(realmrun_input_is_selected(&fe.input, REALMRUN_INPUT_MOUSE));
    CHECK(realmrun_input_is_selected(&fe.input, REALMRUN_INPUT_KEYBOARD));
    CHECK(!realmrun_input_is_selected(&fe.input, REALMRUN_INPUT_PEN));
    CHECK(!realmrun_input_is_selected(&fe.input, REALMRUN_INPUT_JOYSTICK));

    /* Carried, not-yet-acted-on keys. */
    CHECK(strcmp(fe.data, "base") == 0);
    CHECK(strcmp(fe.overlay, "frontier") == 0);
    CHECK(strcmp(fe.rules, "Frontier.rul") == 0);
    CHECK(strcmp(fe.campaigns, "all") == 0);
    CHECK(strcmp(fe.controller, "claw-default") == 0);
}

/* --- defaults + scaling->fit --------------------------------------------- */

static void test_defaults(void)
{
    realmrun_frontend_config fe;
    realmrun_frontend_config_init(&fe);
    CHECK(fe.logical_w == 640 && fe.logical_h == 480);
    CHECK(fe.fit == REALMRUN_FIT_NEAREST);
    CHECK(fe.pause_when_hidden == 1);
    CHECK(fe.music == 1);
    CHECK(strcmp(fe.controller, "claw-default") == 0);
    CHECK(strcmp(fe.data, "") == 0);
    CHECK(strcmp(fe.overlay, "") == 0);
    CHECK(strcmp(fe.rules, "") == 0);
    CHECK(strcmp(fe.campaigns, "") == 0);
    for (int c = 0; c < REALMRUN_INPUT_CLASS_COUNT; c++)
        CHECK(!realmrun_input_is_selected(&fe.input, (realmrun_input_class)c));

    /* scaling enum -> viewport fit mode, incl. out-of-range fallback. */
    CHECK(realmrun_preset_scaling_fit(REALMRUN_PRESET_SCALE_NEAREST) == REALMRUN_FIT_NEAREST);
    CHECK(realmrun_preset_scaling_fit(REALMRUN_PRESET_SCALE_INTEGER) == REALMRUN_FIT_INTEGER);
    CHECK(realmrun_preset_scaling_fit((realmrun_preset_scaling)99) == REALMRUN_FIT_NEAREST);
}

/* Missing optional keys fall back to the launch defaults: only `rules` here. */
static void test_missing_optional_keys(void)
{
    realmrun_frontend_config fe;
    parse_apply("rules = \"Only.rul\"\n", &fe);
    CHECK(strcmp(fe.rules, "Only.rul") == 0);
    /* everything else = defaults */
    CHECK(fe.logical_w == 640 && fe.logical_h == 480);
    CHECK(fe.fit == REALMRUN_FIT_NEAREST);
    CHECK(fe.pause_when_hidden == 1);
    CHECK(fe.music == 1);
    CHECK(strcmp(fe.controller, "claw-default") == 0);
    CHECK(strcmp(fe.data, "") == 0);
    for (int c = 0; c < REALMRUN_INPUT_CLASS_COUNT; c++)
        CHECK(!realmrun_input_is_selected(&fe.input, (realmrun_input_class)c));
}

/* --- scaling variant ------------------------------------------------------ */

static void test_scaling_variant(void)
{
    realmrun_frontend_config fe;
    parse_apply("scaling = \"integer\"\nresolution = [1280, 720]\n", &fe);
    CHECK(fe.fit == REALMRUN_FIT_INTEGER);
    CHECK(fe.logical_w == 1280 && fe.logical_h == 720);

    parse_apply("scaling = \"nearest\"\n", &fe);
    CHECK(fe.fit == REALMRUN_FIT_NEAREST);

    /* review fix: oversized resolution falls back to the 640x480 default */
    parse_apply("resolution = [1500000000, 1]\n", &fe);
    CHECK(fe.logical_w == 640 && fe.logical_h == 480);
    parse_apply("resolution = [4096, 4096]\n", &fe);
    CHECK(fe.logical_w == 4096 && fe.logical_h == 4096);
    parse_apply("resolution = [4097, 480]\n", &fe);
    CHECK(fe.logical_w == 640 && fe.logical_h == 480);
}

/* --- pause variant -------------------------------------------------------- */

static void test_pause_variant(void)
{
    realmrun_frontend_config fe;
    parse_apply("pause_when_hidden = false\n", &fe);
    CHECK(fe.pause_when_hidden == 0);

    parse_apply("pause_when_hidden = on\n", &fe);
    CHECK(fe.pause_when_hidden == 1);
}

/* --- music variant -------------------------------------------------------- */

static void test_music_variant(void)
{
    realmrun_frontend_config fe;
    parse_apply("music = off\n", &fe);
    CHECK(fe.music == 0);

    parse_apply("music = true\n", &fe);
    CHECK(fe.music == 1);
}

/* --- input variants ------------------------------------------------------- */

static void test_input_variant(void)
{
    realmrun_frontend_config fe;
    parse_apply("input = [\"touch\"]\n", &fe);
    CHECK(realmrun_input_is_selected(&fe.input, REALMRUN_INPUT_TOUCH));
    CHECK(!realmrun_input_is_selected(&fe.input, REALMRUN_INPUT_CONTROLLER));
    CHECK(!realmrun_input_is_selected(&fe.input, REALMRUN_INPUT_MOUSE));

    parse_apply("input = [\"controller\", \"keyboard\"]\n", &fe);
    CHECK(realmrun_input_is_selected(&fe.input, REALMRUN_INPUT_CONTROLLER));
    CHECK(realmrun_input_is_selected(&fe.input, REALMRUN_INPUT_KEYBOARD));
    CHECK(!realmrun_input_is_selected(&fe.input, REALMRUN_INPUT_TOUCH));
}

/* --- NULL-safety ---------------------------------------------------------- */

static void test_null_safety(void)
{
    realmrun_frontend_config fe;

    /* NULL preset -> out reset to the launch defaults. */
    realmrun_preset_apply(NULL, &fe);
    CHECK(fe.logical_w == 640 && fe.logical_h == 480);
    CHECK(fe.fit == REALMRUN_FIT_NEAREST);
    CHECK(fe.pause_when_hidden == 1);
    CHECK(fe.music == 1);
    CHECK(strcmp(fe.controller, "claw-default") == 0);

    /* NULL out -> must not crash. */
    realmrun_preset p;
    realmrun_preset_init(&p);
    realmrun_preset_apply(&p, NULL);
    realmrun_frontend_config_init(NULL);
}

static void test_codepatch_and_sdl_opts(void)
{
    realmrun_frontend_config fe;
    parse_apply("codepatch_fixes = on\n"
                "codepatch.production-time = on\n"
                "codepatch.city = off\n", &fe);
    CHECK(fe.codepatch.master == 1);
    CHECK(realmrun_codepatch_enabled(&fe.codepatch, REALMRUN_CODEPATCH_F20) == 1);
    CHECK(realmrun_codepatch_enabled(&fe.codepatch, REALMRUN_CODEPATCH_F13) == 0);
    CHECK(realmrun_codepatch_enabled(&fe.codepatch, REALMRUN_CODEPATCH_F01) == 1);

    parse_apply("codepatch_fixes = off\n"
                "codepatch.production-time = on\n", &fe);
    CHECK(fe.codepatch.master == 0);
    CHECK(fe.codepatch.group[REALMRUN_CODEPATCH_G_PRODUCTION_TIME] == 1);
    CHECK(realmrun_codepatch_enabled(&fe.codepatch, REALMRUN_CODEPATCH_F20) == 0);

    /* Pure sdl_opts forwarding from the shipped preset. */
    realmrun_sdl_loop_opts opts;
    memset(&opts, 0, sizeof opts);
    CHECK(realmrun_sdl_opts_from_preset(REALMRUN_PRESET_FILE, &opts) == 0);
    CHECK(opts.have_codepatch == 1);
    CHECK(opts.codepatch.master == 1);
    CHECK(realmrun_codepatch_enabled(&opts.codepatch, REALMRUN_CODEPATCH_F01) == 1);
    CHECK(realmrun_codepatch_enabled(&opts.codepatch, REALMRUN_CODEPATCH_F20) == 0);
    CHECK(opts.logical_w == 640 && opts.logical_h == 480);
    CHECK(opts.fit == REALMRUN_FIT_NEAREST);
    CHECK(opts.pause_when_hidden == 1);
    CHECK(opts.have_preset == 1);
    CHECK(opts.preset_music == 1);
    CHECK(opts.preset_input_mask == (REALMRUN_SDL_INPUT_CONTROLLER |
          REALMRUN_SDL_INPUT_TOUCH | REALMRUN_SDL_INPUT_MOUSE |
          REALMRUN_SDL_INPUT_KEYBOARD));
    CHECK(strcmp(opts.preset_data, "base") == 0);
    CHECK(strcmp(opts.preset_overlay, "frontier") == 0);
    CHECK(strcmp(opts.preset_rules, "Frontier.rul") == 0);
    CHECK(strcmp(opts.preset_campaigns, "all") == 0);
    CHECK(strcmp(opts.preset_controller, "claw-default") == 0);

    /* Custom preset file with per-group overrides forwarded into opts.codepatch. */
    const char *tmp_path = "test_preset_apply_tmp.toml";
    FILE *f = fopen(tmp_path, "wb");
    CHECK(f != NULL);
    if (f) {
        const char *content =
            "codepatch_fixes = on\n"
            "codepatch.production-time = on\n"
            "codepatch.diplomacy-mod = off\n"
            "music = off\n"
            "input = [\"touch\", \"keyboard\"]\n"
            "data = \"/tmp/d\"\n"
            "overlay = \"/tmp/o\"\n"
            "rules = \"Custom.rul\"\n"
            "campaigns = \"drakdum\"\n"
            "controller = \"custom-pad\"\n";
        fwrite(content, 1, strlen(content), f);
        fclose(f);

        memset(&opts, 0, sizeof opts);
        CHECK(realmrun_sdl_opts_from_preset(tmp_path, &opts) == 0);
        CHECK(opts.have_codepatch == 1);
        CHECK(opts.codepatch.master == 1);
        CHECK(realmrun_codepatch_enabled(&opts.codepatch, REALMRUN_CODEPATCH_F20) == 1);
        CHECK(realmrun_codepatch_enabled(&opts.codepatch, REALMRUN_CODEPATCH_F03) == 0);
        CHECK(opts.have_preset == 1);
        CHECK(opts.preset_music == 0);
        CHECK(opts.preset_input_mask == (REALMRUN_SDL_INPUT_TOUCH |
              REALMRUN_SDL_INPUT_KEYBOARD));
        CHECK(strcmp(opts.preset_data, "/tmp/d") == 0);
        CHECK(strcmp(opts.preset_overlay, "/tmp/o") == 0);
        CHECK(strcmp(opts.preset_rules, "Custom.rul") == 0);
        CHECK(strcmp(opts.preset_campaigns, "drakdum") == 0);
        CHECK(strcmp(opts.preset_controller, "custom-pad") == 0);
        remove(tmp_path);
    }

    /* Unknown codepatch.<group> in preset file causes realmrun_sdl_opts_from_preset to fail. */
    f = fopen(tmp_path, "wb");
    CHECK(f != NULL);
    if (f) {
        const char *bad = "codepatch.not-a-group = on\n";
        fwrite(bad, 1, strlen(bad), f);
        fclose(f);

        memset(&opts, 0, sizeof opts);
        CHECK(realmrun_sdl_opts_from_preset(tmp_path, &opts) != 0);
        CHECK(opts.have_codepatch == 0);
        remove(tmp_path);
    }
}

int main(void)
{
    test_shipped_preset();
    test_defaults();
    test_missing_optional_keys();
    test_scaling_variant();
    test_pause_variant();
    test_music_variant();
    test_input_variant();
    test_null_safety();
    test_codepatch_and_sdl_opts();
    TEST_EXIT();
}
