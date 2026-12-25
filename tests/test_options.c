/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE
#include "test_util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../src/core/options.h"

static void check_new_defaults(const realmrun_options *opt)
{
    CHECK(opt->audio_mode == REALMRUN_AUDIO_SUBTLE_HALL);
    CHECK(opt->scale_mode == REALMRUN_SCALE_FIT);
    CHECK(opt->crt_scanlines == 1); /* default display filter is CRT */
    CHECK(opt->edge_scroll == 1);
    CHECK(opt->mute_unfocused == 1);
    CHECK(opt->ai_speed == REALMRUN_AI_SPEED_1X);
    CHECK(opt->end_turn_confirm == 1);
    CHECK(opt->hover_tooltips == 1);
    CHECK(opt->ruleset_profile == REALMRUN_RULESET_CLASSIC);
    CHECK(opt->win_w == 0);
    CHECK(opt->win_h == 0);
    CHECK(opt->win_maximized == 0);
    CHECK(opt->side_panels == 1);
    CHECK(opt->vsync == 1);
    CHECK(opt->smooth_motion == 1);
}

static void test_display_mode(void)
{
    realmrun_options opt;
    realmrun_options_default(&opt);
    CHECK(opt.display_mode == REALMRUN_DISPLAY_CRT);

    /* Clamp */
    opt.display_mode = 99;
    realmrun_options_clamp(&opt);
    CHECK(opt.display_mode == REALMRUN_DISPLAY_CRT);
    opt.crt_scanlines = 0;
    opt.display_mode = 99;
    realmrun_options_clamp(&opt);
    CHECK(opt.display_mode == REALMRUN_DISPLAY_XBR);
    opt.display_mode = -5;
    opt.scale_mode = REALMRUN_SCALE_FIT;
    opt.crt_scanlines = 0;
    realmrun_options_clamp(&opt);
    CHECK(opt.display_mode == REALMRUN_DISPLAY_LINEAR);

    /* Apply display mode */
    opt.display_mode = REALMRUN_DISPLAY_LINEAR;
    realmrun_options_apply_display_mode(&opt);
    CHECK(opt.scale_mode == REALMRUN_SCALE_FIT);
    CHECK(opt.crt_scanlines == 0);

    opt.display_mode = REALMRUN_DISPLAY_SHARP;
    realmrun_options_apply_display_mode(&opt);
    CHECK(opt.scale_mode == REALMRUN_SCALE_FIT);
    CHECK(opt.crt_scanlines == 0);

    opt.display_mode = REALMRUN_DISPLAY_INTEGER2X;
    realmrun_options_apply_display_mode(&opt);
    CHECK(opt.scale_mode == REALMRUN_SCALE_INTEGER);
    CHECK(opt.crt_scanlines == 0);

    opt.display_mode = REALMRUN_DISPLAY_CRT;
    realmrun_options_apply_display_mode(&opt);
    CHECK(opt.scale_mode == REALMRUN_SCALE_FIT);
    CHECK(opt.crt_scanlines == 1);

    opt.display_mode = REALMRUN_DISPLAY_CURVED;
    opt.scale_mode = REALMRUN_SCALE_INTEGER;
    opt.crt_scanlines = 0;
    realmrun_options_apply_display_mode(&opt);
    CHECK(opt.scale_mode == REALMRUN_SCALE_FIT);
    CHECK(opt.crt_scanlines == 1);
    realmrun_options_clamp(&opt);
    CHECK(opt.display_mode == REALMRUN_DISPLAY_CURVED);
    opt.crt_scanlines = 0;
    realmrun_options_clamp(&opt);
    CHECK(opt.display_mode == REALMRUN_DISPLAY_SHARP);
    opt.display_mode = REALMRUN_DISPLAY_CURVED;
    opt.scale_mode = REALMRUN_SCALE_INTEGER;
    realmrun_options_clamp(&opt);
    CHECK(opt.display_mode == REALMRUN_DISPLAY_INTEGER2X);

    opt.display_mode = REALMRUN_DISPLAY_XBR;
    opt.crt_scanlines = 1;
    realmrun_options_apply_display_mode(&opt);
    CHECK(opt.scale_mode == REALMRUN_SCALE_FIT);
    CHECK(opt.crt_scanlines == 0);
    opt.scale_mode = REALMRUN_SCALE_BORDERLESS;
    realmrun_options_clamp(&opt);
    CHECK(opt.display_mode == REALMRUN_DISPLAY_XBR);
    opt.scale_mode = REALMRUN_SCALE_INTEGER;
    realmrun_options_clamp(&opt);
    CHECK(opt.display_mode == REALMRUN_DISPLAY_INTEGER2X);

    /* display_nearest */
    opt.display_mode = REALMRUN_DISPLAY_LINEAR;
    CHECK(realmrun_options_display_nearest(&opt) == 0);
    opt.display_mode = REALMRUN_DISPLAY_SHARP;
    CHECK(realmrun_options_display_nearest(&opt) == 1);
    opt.display_mode = REALMRUN_DISPLAY_INTEGER2X;
    CHECK(realmrun_options_display_nearest(&opt) == 1);
    opt.display_mode = REALMRUN_DISPLAY_CRT;
    CHECK(realmrun_options_display_nearest(&opt) == 0);
    CHECK(realmrun_options_display_xbr(&opt) == 0);
    CHECK(realmrun_options_display_curved(&opt) == 0);
    opt.display_mode = REALMRUN_DISPLAY_CURVED;
    CHECK(realmrun_options_display_nearest(&opt) == 0);
    CHECK(realmrun_options_display_xbr(&opt) == 0);
    CHECK(realmrun_options_display_curved(&opt) == 1);
    opt.display_mode = REALMRUN_DISPLAY_XBR;
    CHECK(realmrun_options_display_nearest(&opt) == 1);
    CHECK(realmrun_options_display_xbr(&opt) == 1);
    CHECK(realmrun_options_display_curved(&opt) == 0);

    /* Names */
    CHECK(strcmp(realmrun_display_mode_name(REALMRUN_DISPLAY_LINEAR), "Linear Smooth") == 0);
    CHECK(strcmp(realmrun_display_mode_name(REALMRUN_DISPLAY_SHARP), "Sharp Pixel") == 0);
    CHECK(strcmp(realmrun_display_mode_name(REALMRUN_DISPLAY_INTEGER2X), "Integer 2x") == 0);
    CHECK(strcmp(realmrun_display_mode_name(REALMRUN_DISPLAY_CRT), "CRT Scanlines") == 0);
    CHECK(strcmp(realmrun_display_mode_name(REALMRUN_DISPLAY_CURVED), "Curved CRT") == 0);
    CHECK(strcmp(realmrun_display_mode_name(REALMRUN_DISPLAY_XBR), "xBR Smooth") == 0);

    /* Round trip */
    const char *tmp_path = "test_display_mode.toml";
    opt.display_mode = REALMRUN_DISPLAY_INTEGER2X;
    realmrun_options_apply_display_mode(&opt);
    CHECK(realmrun_options_save(&opt, tmp_path) == REALMRUN_OK);

    realmrun_options loaded;
    CHECK(realmrun_options_load(&loaded, tmp_path) == REALMRUN_OK);
    CHECK(loaded.display_mode == REALMRUN_DISPLAY_INTEGER2X);
    opt.side_panels = 0;
    for (int mode = REALMRUN_DISPLAY_CURVED; mode <= REALMRUN_DISPLAY_XBR; ++mode) {
        opt.display_mode = mode;
        realmrun_options_apply_display_mode(&opt);
        CHECK(realmrun_options_save(&opt, tmp_path) == REALMRUN_OK);
        CHECK(realmrun_options_load(&loaded, tmp_path) == REALMRUN_OK);
        CHECK(loaded.display_mode == mode);
        CHECK(loaded.scale_mode == REALMRUN_SCALE_FIT);
        CHECK(loaded.crt_scanlines == (mode == REALMRUN_DISPLAY_CURVED));
        CHECK(loaded.side_panels == 0);
    }
    unlink(tmp_path);

    /* Legacy loading */
    FILE *f = fopen(tmp_path, "w");
    fprintf(f, "master_vol = 100\n");
    fclose(f);
    CHECK(realmrun_options_load(&loaded, tmp_path) == REALMRUN_OK);
    CHECK(loaded.display_mode == REALMRUN_DISPLAY_CRT);
    unlink(tmp_path);

    /* Pre-1.6.0 files (explicit scale/CRT keys, no display_mode) keep their look. */
    f = fopen(tmp_path, "w");
    fprintf(f, "scale_mode = 0\ncrt_scanlines = 0\n");
    fclose(f);
    CHECK(realmrun_options_load(&loaded, tmp_path) == REALMRUN_OK);
    CHECK(loaded.display_mode == REALMRUN_DISPLAY_SHARP && loaded.crt_scanlines == 0);
    f = fopen(tmp_path, "w");
    fprintf(f, "scale_mode = 1\ncrt_scanlines = 0\n");
    fclose(f);
    CHECK(realmrun_options_load(&loaded, tmp_path) == REALMRUN_OK);
    CHECK(loaded.display_mode == REALMRUN_DISPLAY_INTEGER2X);
    f = fopen(tmp_path, "w");
    fprintf(f, "scale_mode = 0\ncrt_scanlines = 1\n");
    fclose(f);
    CHECK(realmrun_options_load(&loaded, tmp_path) == REALMRUN_OK);
    CHECK(loaded.display_mode == REALMRUN_DISPLAY_CRT);
    unlink(tmp_path);
}

int main(void)
{
    realmrun_options opt;
    realmrun_options_default(&opt);
    CHECK(opt.audio_mode == REALMRUN_AUDIO_SUBTLE_HALL);
    opt.audio_mode = -5;
    realmrun_options_clamp(&opt);
    CHECK(opt.audio_mode == REALMRUN_AUDIO_CLASSIC);
    opt.audio_mode = 99;
    realmrun_options_clamp(&opt);
    CHECK(opt.audio_mode == REALMRUN_AUDIO_EAX_HALL);
    CHECK(strcmp(realmrun_audio_mode_name(REALMRUN_AUDIO_CLASSIC), "Classic") == 0);
    CHECK(strcmp(realmrun_audio_mode_name(REALMRUN_AUDIO_SUBTLE_HALL), "Subtle Hall") == 0);
    CHECK(strcmp(realmrun_audio_mode_name(REALMRUN_AUDIO_EAX_HALL), "EAX Stone Hall") == 0);
    CHECK(strcmp(realmrun_audio_mode_name(-1), "Subtle Hall") == 0);
    CHECK(strcmp(realmrun_audio_mode_name(99), "Subtle Hall") == 0);
    realmrun_options_default(&opt);
    CHECK(opt.master_vol == 100);
    CHECK(opt.sfx_vol == 100);
    CHECK(opt.music_vol == 80);
    CHECK(opt.game_speed == REALMRUN_SPEED_NORMAL);
    CHECK(opt.combat_mode == REALMRUN_COMBAT_FULL);
    CHECK(opt.autosave == REALMRUN_AUTOSAVE_EVERY_TURN);
    CHECK(opt.show_grid == 0);
    CHECK(opt.show_arrows == 1);
    CHECK(opt.w3cp_core == 1);
    CHECK(opt.w3cp_tweaks == 0);
    check_new_defaults(&opt);
    test_display_mode();

    /* Clamping checks */
    opt.master_vol = 250;
    opt.sfx_vol = -50;
    opt.music_vol = 42;
    opt.game_speed = 99;
    opt.combat_mode = -1;
    opt.autosave = 5;
    opt.show_grid = 7;
    opt.show_arrows = 0;
    opt.w3cp_core = 0;
    opt.w3cp_tweaks = 1;
    realmrun_options_clamp(&opt);
    CHECK(opt.master_vol == 100);
    CHECK(opt.sfx_vol == 0);
    CHECK(opt.music_vol == 42);
    CHECK(opt.game_speed == REALMRUN_SPEED_COUNT - 1);
    CHECK(opt.combat_mode == 0);
    CHECK(opt.autosave == REALMRUN_AUTOSAVE_COUNT - 1);
    CHECK(opt.show_grid == 1);
    CHECK(opt.show_arrows == 0);
    CHECK(opt.w3cp_core == 0);
    CHECK(opt.w3cp_tweaks == 1);

    opt.scale_mode = 99999;
    opt.crt_scanlines = -9;
    opt.edge_scroll = 99999;
    opt.mute_unfocused = -9;
    opt.ai_speed = 99999;
    opt.end_turn_confirm = -9;
    opt.hover_tooltips = 99999;
    opt.ruleset_profile = -9;
    opt.win_w = 99999;
    opt.win_h = -9;
    opt.win_maximized = 99999;
    opt.side_panels = 9;
    opt.vsync = 9;
    opt.smooth_motion = 9;
    realmrun_options_clamp(&opt);
    CHECK(opt.scale_mode == REALMRUN_SCALE_COUNT - 1);
    CHECK(opt.crt_scanlines == 0);
    CHECK(opt.edge_scroll == 1);
    CHECK(opt.mute_unfocused == 0);
    CHECK(opt.ai_speed == REALMRUN_AI_SPEED_COUNT - 1);
    CHECK(opt.end_turn_confirm == 0);
    CHECK(opt.hover_tooltips == 1);
    CHECK(opt.ruleset_profile == 0);
    CHECK(opt.win_w == 7680);
    CHECK(opt.win_h == 0);
    CHECK(opt.win_maximized == 1);
    CHECK(opt.side_panels == 1);
    CHECK(opt.vsync == 1);
    CHECK(opt.smooth_motion == 1);
    opt.win_w = 1;
    opt.win_h = 1;
    opt.side_panels = -9;
    opt.vsync = -1;
    opt.smooth_motion = -1;
    realmrun_options_clamp(&opt);
    CHECK(opt.win_w == 640);
    CHECK(opt.win_h == 480);
    CHECK(opt.side_panels == 0);
    CHECK(opt.vsync == 0);
    CHECK(opt.smooth_motion == 0);
    opt.win_w = -1;
    opt.win_h = 99999;
    realmrun_options_clamp(&opt);
    CHECK(opt.win_w == 0);
    CHECK(opt.win_h == 4320);

    /* Codepatch mapping across all 4 (w3cp_core, w3cp_tweaks) combinations */
    realmrun_codepatch cp;
    opt.w3cp_core = 0; opt.w3cp_tweaks = 0;
    realmrun_options_apply_codepatch(&opt, &cp);
    CHECK(cp.master == 0);
    CHECK(realmrun_codepatch_enabled(&cp, REALMRUN_CODEPATCH_F01) == 0);
    CHECK(realmrun_codepatch_enabled(&cp, REALMRUN_CODEPATCH_F11) == 0);
    CHECK(realmrun_codepatch_enabled(&cp, REALMRUN_CODEPATCH_F20) == 0);

    opt.w3cp_core = 0; opt.w3cp_tweaks = 1;
    realmrun_options_apply_codepatch(&opt, &cp);
    CHECK(cp.master == 1);
    CHECK(realmrun_codepatch_enabled(&cp, REALMRUN_CODEPATCH_F01) == 0);
    CHECK(realmrun_codepatch_enabled(&cp, REALMRUN_CODEPATCH_F07) == 0);
    CHECK(realmrun_codepatch_enabled(&cp, REALMRUN_CODEPATCH_F06) == 1);
    CHECK(realmrun_codepatch_enabled(&cp, REALMRUN_CODEPATCH_F11) == 1);
    CHECK(realmrun_codepatch_enabled(&cp, REALMRUN_CODEPATCH_F13) == 1);
    CHECK(realmrun_codepatch_enabled(&cp, REALMRUN_CODEPATCH_F20) == 0);

    opt.w3cp_core = 1; opt.w3cp_tweaks = 0;
    realmrun_options_apply_codepatch(&opt, &cp);
    CHECK(cp.master == 1);
    CHECK(realmrun_codepatch_enabled(&cp, REALMRUN_CODEPATCH_F01) == 1);
    CHECK(realmrun_codepatch_enabled(&cp, REALMRUN_CODEPATCH_F07) == 1);
    CHECK(realmrun_codepatch_enabled(&cp, REALMRUN_CODEPATCH_F06) == 0);
    CHECK(realmrun_codepatch_enabled(&cp, REALMRUN_CODEPATCH_F11) == 0);
    CHECK(realmrun_codepatch_enabled(&cp, REALMRUN_CODEPATCH_F20) == 0);

    opt.w3cp_core = 1; opt.w3cp_tweaks = 1;
    realmrun_options_apply_codepatch(&opt, &cp);
    CHECK(cp.master == 1);
    CHECK(realmrun_codepatch_enabled(&cp, REALMRUN_CODEPATCH_F01) == 1);
    CHECK(realmrun_codepatch_enabled(&cp, REALMRUN_CODEPATCH_F11) == 1);
    CHECK(realmrun_codepatch_enabled(&cp, REALMRUN_CODEPATCH_F20) == 0);

    /* Save / Load round-trip + unknown keys & missing file resilience */
    const char *temp_root = getenv("TMPDIR");
    if (!temp_root || !*temp_root) temp_root = ".";
    char tmpl[1024];
    int n = snprintf(tmpl, sizeof(tmpl), "%s/realmrun-opts-XXXXXX", temp_root);
    CHECK(n > 0 && (size_t)n < sizeof(tmpl));
    if (n <= 0 || (size_t)n >= sizeof(tmpl)) TEST_EXIT();
    char *dir = mkdtemp(tmpl);
    CHECK(dir != NULL);
    if (!dir) TEST_EXIT();
    char path[1088];
    snprintf(path, sizeof(path), "%s/nested/options.toml", dir);

    realmrun_options missing;
    CHECK(realmrun_options_load(&missing, path) == REALMRUN_OK);
    CHECK(missing.music_vol == 80);
    check_new_defaults(&missing);

    opt.master_vol = 70;
    opt.sfx_vol = 60;
    opt.music_vol = 50;
    opt.game_speed = REALMRUN_SPEED_FAST;
    opt.combat_mode = REALMRUN_COMBAT_SUMMARY;
    opt.autosave = REALMRUN_AUTOSAVE_EVERY_5_TURNS;
    opt.show_grid = 1;
    opt.show_arrows = 0;
    opt.w3cp_core = 1;
    opt.w3cp_tweaks = 1;
    char legacy_path[1088];
    snprintf(legacy_path, sizeof(legacy_path), "%s/legacy.toml", dir);
    FILE *legacy = fopen(legacy_path, "w");
    CHECK(legacy != NULL);
    if (legacy) {
        CHECK(fputs(
            "master_vol = 70\n"
            "sfx_vol = 60\n"
            "music_vol = 50\n"
            "game_speed = 2\n"
            "combat_mode = 2\n"
            "autosave = 2\n"
            "show_grid = 1\n"
            "show_arrows = 0\n"
            "w3cp_core = 1\n"
            "w3cp_tweaks = 1\n"
            "unknown_key = 123\n", legacy) >= 0);
        CHECK(fclose(legacy) == 0);
        realmrun_options legacy_opt;
        CHECK(realmrun_options_load(&legacy_opt, legacy_path) == REALMRUN_OK);
        CHECK(legacy_opt.master_vol == opt.master_vol);
        CHECK(legacy_opt.sfx_vol == opt.sfx_vol);
        CHECK(legacy_opt.music_vol == opt.music_vol);
        CHECK(legacy_opt.game_speed == opt.game_speed);
        CHECK(legacy_opt.combat_mode == opt.combat_mode);
        CHECK(legacy_opt.autosave == opt.autosave);
        CHECK(legacy_opt.show_grid == opt.show_grid);
        CHECK(legacy_opt.show_arrows == opt.show_arrows);
        CHECK(legacy_opt.w3cp_core == opt.w3cp_core);
        CHECK(legacy_opt.w3cp_tweaks == opt.w3cp_tweaks);
        check_new_defaults(&legacy_opt);
        unlink(legacy_path);
    }

    opt.scale_mode = REALMRUN_SCALE_BORDERLESS;
    opt.crt_scanlines = 1;
    opt.edge_scroll = 0;
    opt.mute_unfocused = 0;
    opt.ai_speed = REALMRUN_AI_SPEED_INSTANT;
    opt.end_turn_confirm = 0;
    opt.hover_tooltips = 0;
    opt.ruleset_profile = REALMRUN_RULESET_FRONTIER;
    opt.win_w = 1920;
    opt.win_h = 1080;
    opt.win_maximized = 1;
    realmrun_options_clamp(&opt); /* save() writes the clamped / reconciled copy */

    realmrun_options loaded;
    for (int mode = 0; mode < REALMRUN_AUDIO_MODE_COUNT; ++mode) {
        opt.audio_mode = mode;
        CHECK(realmrun_options_save(&opt, path) == REALMRUN_OK);
        CHECK(realmrun_options_load(&loaded, path) == REALMRUN_OK);
        CHECK(loaded.audio_mode == mode);
    }
    for (int enabled = 0; enabled <= 1; ++enabled) {
        opt.vsync = enabled;
        opt.smooth_motion = 1 - enabled;
        CHECK(realmrun_options_save(&opt, path) == REALMRUN_OK);
        CHECK(realmrun_options_load(&loaded, path) == REALMRUN_OK);
        CHECK(loaded.vsync == opt.vsync);
        CHECK(loaded.smooth_motion == opt.smooth_motion);
        CHECK(memcmp(&loaded, &opt, sizeof(opt)) == 0);
    }

    unlink(path);
    snprintf(path, sizeof(path), "%s/nested", dir);
    rmdir(path);
    rmdir(dir);
    TEST_EXIT();
}
