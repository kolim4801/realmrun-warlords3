/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include "options.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#else
#include "platform_mkdir.h"
#endif

void realmrun_options_default(realmrun_options *o)
{
    if (!o) return;
    o->master_vol  = 100;
    o->sfx_vol     = 100;
    o->music_vol   = 80;
    o->audio_mode  = REALMRUN_AUDIO_SUBTLE_HALL;
    o->game_speed  = REALMRUN_SPEED_NORMAL;
    o->combat_mode = REALMRUN_COMBAT_FULL;
    o->autosave    = REALMRUN_AUTOSAVE_EVERY_TURN;
    o->show_grid   = 0;
    o->show_arrows = 1;
    o->w3cp_core   = 1;
    o->w3cp_tweaks = 0; /* matches wl3-code-patch-no-tweaks.cfg default */
    o->scale_mode = REALMRUN_SCALE_FIT;
    o->crt_scanlines = 1; /* default display_mode is CRT scanlines (like the JA2 port) */
    o->edge_scroll = 1;
    o->mute_unfocused = 1;
    o->ai_speed = REALMRUN_AI_SPEED_1X;
    o->end_turn_confirm = 1;
    o->hover_tooltips = 1;
    o->ruleset_profile = REALMRUN_RULESET_CLASSIC;
    o->win_w = 0;
    o->win_h = 0;
    o->win_maximized = 0;
    o->display_mode = REALMRUN_DISPLAY_CRT;
    o->side_panels = 1;
    o->vsync = 1;
    o->smooth_motion = 1;
}

static int clamp_i(int v, int lo, int hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

void realmrun_options_clamp(realmrun_options *o)
{
    if (!o) return;
    o->master_vol  = clamp_i(o->master_vol, 0, 100);
    o->sfx_vol     = clamp_i(o->sfx_vol, 0, 100);
    o->music_vol   = clamp_i(o->music_vol, 0, 100);
    o->audio_mode  = clamp_i(o->audio_mode, 0, REALMRUN_AUDIO_MODE_COUNT - 1);
    o->game_speed  = clamp_i(o->game_speed, 0, REALMRUN_SPEED_COUNT - 1);
    o->combat_mode = clamp_i(o->combat_mode, 0, REALMRUN_COMBAT_MODE_COUNT - 1);
    o->autosave    = clamp_i(o->autosave, 0, REALMRUN_AUTOSAVE_COUNT - 1);
    o->show_grid   = o->show_grid ? 1 : 0;
    o->show_arrows = o->show_arrows ? 1 : 0;
    o->w3cp_core   = o->w3cp_core ? 1 : 0;
    o->w3cp_tweaks = o->w3cp_tweaks ? 1 : 0;
    o->scale_mode = clamp_i(o->scale_mode, 0, REALMRUN_SCALE_COUNT - 1);
    o->crt_scanlines = clamp_i(o->crt_scanlines, 0, 1);
    o->edge_scroll = clamp_i(o->edge_scroll, 0, 1);
    o->mute_unfocused = clamp_i(o->mute_unfocused, 0, 1);
    o->ai_speed = clamp_i(o->ai_speed, 0, REALMRUN_AI_SPEED_COUNT - 1);
    o->end_turn_confirm = clamp_i(o->end_turn_confirm, 0, 1);
    o->hover_tooltips = clamp_i(o->hover_tooltips, 0, 1);
    o->ruleset_profile = clamp_i(o->ruleset_profile, 0, REALMRUN_RULESET_COUNT - 1);
    o->win_w = o->win_w > 0 ? clamp_i(o->win_w, 640, 7680) : 0;
    o->win_h = o->win_h > 0 ? clamp_i(o->win_h, 480, 4320) : 0;
    o->win_maximized = clamp_i(o->win_maximized, 0, 1);
    o->display_mode = clamp_i(o->display_mode, 0, REALMRUN_DISPLAY_COUNT - 1);
    o->side_panels = clamp_i(o->side_panels, 0, 1);
    o->vsync = clamp_i(o->vsync, 0, 1);
    o->smooth_motion = clamp_i(o->smooth_motion, 0, 1);
    /* Keep the preset consistent with the explicit scale / CRT switches (the F10 rows
     * and old config files change those directly). */
    if (o->crt_scanlines) {
        if (o->display_mode != REALMRUN_DISPLAY_CURVED) o->display_mode = REALMRUN_DISPLAY_CRT;
    } else if (o->display_mode == REALMRUN_DISPLAY_CRT || o->display_mode == REALMRUN_DISPLAY_CURVED) {
        o->display_mode = (o->scale_mode == REALMRUN_SCALE_INTEGER) ? REALMRUN_DISPLAY_INTEGER2X
                                                                    : REALMRUN_DISPLAY_SHARP;
    } else if (o->scale_mode == REALMRUN_SCALE_INTEGER && o->display_mode != REALMRUN_DISPLAY_INTEGER2X) {
        o->display_mode = REALMRUN_DISPLAY_INTEGER2X;
    } else if (o->scale_mode != REALMRUN_SCALE_INTEGER && o->display_mode == REALMRUN_DISPLAY_INTEGER2X) {
        o->display_mode = REALMRUN_DISPLAY_SHARP;
    }
}

int realmrun_options_default_path(char *out, size_t cap)
{
    if (!out || cap < 32) return 0;
#ifndef _WIN32
    const char *xdg = getenv("XDG_CONFIG_HOME");
    if (xdg && *xdg) {
        int n = snprintf(out, cap, "%s/realmrun/options.toml", xdg);
        return (n > 0 && (size_t)n < cap) ? 1 : 0;
    }
    const char *home = getenv("HOME");
    if (home && *home) {
        int n = snprintf(out, cap, "%s/.config/realmrun/options.toml", home);
        return (n > 0 && (size_t)n < cap) ? 1 : 0;
    }
    return 0;
#else
    const char *suffix = "/realmrun/options.toml";
    int found = realmrun_getenv_utf8("XDG_CONFIG_HOME", out, cap);
    if (found < 0) return 0;
    if (!found) {
        found = realmrun_getenv_utf8("HOME", out, cap);
        if (found < 0) return 0;
        if (found) {
            suffix = "/.config/realmrun/options.toml";
        } else {
            found = realmrun_getenv_utf8("APPDATA", out, cap);
            if (!found) found = realmrun_getenv_utf8("LOCALAPPDATA", out, cap);
            if (found <= 0) return 0;
        }
    }
    size_t len = strlen(out);
    int n = snprintf(out + len, cap - len, "%s", suffix);
    return n > 0 && (size_t)n < cap - len;
#endif
}

static char *trim_ws(char *s)
{
    while (*s && isspace((unsigned char)*s)) s++;
    size_t n = strlen(s);
    while (n > 0 && isspace((unsigned char)s[n - 1])) s[--n] = '\0';
    return s;
}

static int parse_int_val(const char *val, int *out)
{
    if (!val || !*val) return 0;
    if (strcmp(val, "true") == 0 || strcmp(val, "on") == 0) { *out = 1; return 1; }
    if (strcmp(val, "false") == 0 || strcmp(val, "off") == 0) { *out = 0; return 1; }
    char *end = NULL;
    errno = 0;
    long v = strtol(val, &end, 10);
    if (end == val || *end != '\0' || errno != 0) return 0;
    if (v < -1000000L) v = -1000000L;
    if (v > 1000000L) v = 1000000L;
    *out = (int)v;
    return 1;
}

realmrun_err realmrun_options_load(realmrun_options *o, const char *path)
{
    if (!o || !path || !*path) return REALMRUN_E_INVALID;
    realmrun_options_default(o);

#ifndef _WIN32
    FILE *f = fopen(path, "r");
#else
    FILE *f = realmrun_fopen(path, "r");
#endif
    if (!f)
        return (errno == ENOENT) ? REALMRUN_OK : REALMRUN_E_IO;

    char line[256];
    int saw_display_mode = 0;
    while (fgets(line, sizeof(line), f)) {
        char *hash = strchr(line, '#');
        if (hash) *hash = '\0';
        char *p = trim_ws(line);
        if (!*p || *p == '[') continue;
        char *eq = strchr(p, '=');
        if (!eq) continue;
        *eq = '\0';
        char *key = trim_ws(p);
        char *val = trim_ws(eq + 1);
        int iv = 0;
        if (!parse_int_val(val, &iv)) continue;

        if (strcmp(key, "master_vol") == 0) o->master_vol = iv;
        else if (strcmp(key, "sfx_vol") == 0) o->sfx_vol = iv;
        else if (strcmp(key, "music_vol") == 0) o->music_vol = iv;
        else if (strcmp(key, "audio_mode") == 0) o->audio_mode = iv;
        else if (strcmp(key, "game_speed") == 0) o->game_speed = iv;
        else if (strcmp(key, "combat_mode") == 0) o->combat_mode = iv;
        else if (strcmp(key, "autosave") == 0) o->autosave = iv;
        else if (strcmp(key, "show_grid") == 0) o->show_grid = iv;
        else if (strcmp(key, "show_arrows") == 0) o->show_arrows = iv;
        else if (strcmp(key, "w3cp_core") == 0) o->w3cp_core = iv;
        else if (strcmp(key, "w3cp_tweaks") == 0) o->w3cp_tweaks = iv;
        else if (strcmp(key, "scale_mode") == 0) o->scale_mode = iv;
        else if (strcmp(key, "crt_scanlines") == 0) o->crt_scanlines = iv;
        else if (strcmp(key, "edge_scroll") == 0) o->edge_scroll = iv;
        else if (strcmp(key, "mute_unfocused") == 0) o->mute_unfocused = iv;
        else if (strcmp(key, "ai_speed") == 0) o->ai_speed = iv;
        else if (strcmp(key, "end_turn_confirm") == 0) o->end_turn_confirm = iv;
        else if (strcmp(key, "hover_tooltips") == 0) o->hover_tooltips = iv;
        else if (strcmp(key, "ruleset_profile") == 0) o->ruleset_profile = iv;
        else if (strcmp(key, "win_w") == 0) o->win_w = iv;
        else if (strcmp(key, "win_h") == 0) o->win_h = iv;
        else if (strcmp(key, "win_maximized") == 0) o->win_maximized = iv;
        else if (strcmp(key, "display_mode") == 0) { o->display_mode = iv; saw_display_mode = 1; }
        else if (strcmp(key, "side_panels") == 0) o->side_panels = iv;
        else if (strcmp(key, "vsync") == 0) o->vsync = iv;
        else if (strcmp(key, "smooth_motion") == 0) o->smooth_motion = iv;
    }
    fclose(f);
    if (!saw_display_mode) {
        /* Pre-1.6.0 file: derive the preset from the explicit scale/CRT keys. */
        if (o->crt_scanlines) o->display_mode = REALMRUN_DISPLAY_CRT;
        else if (o->scale_mode == REALMRUN_SCALE_INTEGER) o->display_mode = REALMRUN_DISPLAY_INTEGER2X;
        else o->display_mode = REALMRUN_DISPLAY_SHARP;
    }
    realmrun_options_clamp(o);
    return REALMRUN_OK;
}

#ifndef _WIN32
static void mkdir_parents(const char *file_path)
{
    char tmp[1024];
    size_t n = strlen(file_path);
    if (n == 0 || n >= sizeof(tmp)) return;
    memcpy(tmp, file_path, n + 1);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            (void)mkdir(tmp, 0755);
            *p = '/';
        }
    }
}

#endif
realmrun_err realmrun_options_save(const realmrun_options *o, const char *path)
{
    if (!o || !path || !*path) return REALMRUN_E_INVALID;
    realmrun_options c = *o;
    realmrun_options_clamp(&c);
#ifndef _WIN32
    mkdir_parents(path);

    char tmp[1088];
    if (snprintf(tmp, sizeof(tmp), "%s.tmp-%ld", path, (long)getpid()) >= (int)sizeof(tmp))
        return REALMRUN_E_INVALID;
    FILE *f = fopen(tmp, "w");
    if (!f) return REALMRUN_E_IO;

    int bad = fprintf(
        f,
        "# realmrun preferences\n"
        "master_vol = %d\n"
        "sfx_vol = %d\n"
        "music_vol = %d\n"
        "audio_mode = %d\n"
        "game_speed = %d\n"
        "combat_mode = %d\n"
        "autosave = %d\n"
        "show_grid = %d\n"
        "show_arrows = %d\n"
        "w3cp_core = %d\n"
        "w3cp_tweaks = %d\n"
        "scale_mode = %d\n"
        "crt_scanlines = %d\n"
        "edge_scroll = %d\n"
        "mute_unfocused = %d\n"
        "ai_speed = %d\n"
        "end_turn_confirm = %d\n"
        "hover_tooltips = %d\n"
        "ruleset_profile = %d\n"
        "win_w = %d\n"
        "win_h = %d\n"
        "win_maximized = %d\n"
        "display_mode = %d\n"
        "side_panels = %d\n"
        "vsync = %d\n"
        "smooth_motion = %d\n",
        c.master_vol, c.sfx_vol, c.music_vol, c.audio_mode, c.game_speed, c.combat_mode,
        c.autosave, c.show_grid, c.show_arrows, c.w3cp_core, c.w3cp_tweaks,
        c.scale_mode, c.crt_scanlines, c.edge_scroll, c.mute_unfocused, c.ai_speed,
        c.end_turn_confirm, c.hover_tooltips, c.ruleset_profile,
        c.win_w, c.win_h, c.win_maximized, c.display_mode, c.side_panels,
        c.vsync, c.smooth_motion) < 0;
    if (fclose(f) != 0) bad = 1;
    if (bad || rename(tmp, path) != 0) {
        (void)unlink(tmp);
        return REALMRUN_E_IO;
    }
#else
    (void)rr_mkdir_tree(path, 0755, 0);

#define RR_OPTIONS_EOL "\r\n"
    char buf[1536];
    int len = snprintf(
        buf, sizeof buf,
        "# realmrun preferences" RR_OPTIONS_EOL
        "master_vol = %d" RR_OPTIONS_EOL
        "sfx_vol = %d" RR_OPTIONS_EOL
        "music_vol = %d" RR_OPTIONS_EOL
        "audio_mode = %d" RR_OPTIONS_EOL
        "game_speed = %d" RR_OPTIONS_EOL
        "combat_mode = %d" RR_OPTIONS_EOL
        "autosave = %d" RR_OPTIONS_EOL
        "show_grid = %d" RR_OPTIONS_EOL
        "show_arrows = %d" RR_OPTIONS_EOL
        "w3cp_core = %d" RR_OPTIONS_EOL
        "w3cp_tweaks = %d" RR_OPTIONS_EOL
        "scale_mode = %d" RR_OPTIONS_EOL
        "crt_scanlines = %d" RR_OPTIONS_EOL
        "edge_scroll = %d" RR_OPTIONS_EOL
        "mute_unfocused = %d" RR_OPTIONS_EOL
        "ai_speed = %d" RR_OPTIONS_EOL
        "end_turn_confirm = %d" RR_OPTIONS_EOL
        "hover_tooltips = %d" RR_OPTIONS_EOL
        "ruleset_profile = %d" RR_OPTIONS_EOL
        "win_w = %d" RR_OPTIONS_EOL
        "win_h = %d" RR_OPTIONS_EOL
        "win_maximized = %d" RR_OPTIONS_EOL
        "display_mode = %d" RR_OPTIONS_EOL
        "side_panels = %d" RR_OPTIONS_EOL
        "vsync = %d" RR_OPTIONS_EOL
        "smooth_motion = %d" RR_OPTIONS_EOL,
        c.master_vol, c.sfx_vol, c.music_vol, c.audio_mode, c.game_speed, c.combat_mode,
        c.autosave, c.show_grid, c.show_arrows, c.w3cp_core, c.w3cp_tweaks,
        c.scale_mode, c.crt_scanlines, c.edge_scroll, c.mute_unfocused, c.ai_speed,
        c.end_turn_confirm, c.hover_tooltips, c.ruleset_profile,
        c.win_w, c.win_h, c.win_maximized, c.display_mode, c.side_panels,
        c.vsync, c.smooth_motion);
#undef RR_OPTIONS_EOL
    if (len < 0 || (size_t)len >= sizeof buf) return REALMRUN_E_IO;
    if (realmrun_write_file_atomic(path, buf, (size_t)len) != 0)
        return errno == ENAMETOOLONG ? REALMRUN_E_INVALID : REALMRUN_E_IO;
#endif
    return REALMRUN_OK;
}

void realmrun_options_apply_codepatch(const realmrun_options *o,
                                      realmrun_codepatch *cp)
{
    if (!o || !cp) return;
    realmrun_codepatch_defaults(cp);
    int core = o->w3cp_core ? 1 : 0;
    int tw   = o->w3cp_tweaks ? 1 : 0;
    cp->master = (core || tw) ? 1 : 0;
    cp->group[REALMRUN_CODEPATCH_G_DIPLOMACY_BUGS]       = core;
    cp->group[REALMRUN_CODEPATCH_G_DIPLOMACY_MOD]        = core;
    cp->group[REALMRUN_CODEPATCH_G_ACID_LIGHTNING_BUGS]  = core;
    cp->group[REALMRUN_CODEPATCH_G_SPELL_WEIGHING_BUG]   = core;
    cp->group[REALMRUN_CODEPATCH_G_AI_SKILLS]            = core;
    cp->group[REALMRUN_CODEPATCH_G_PRINT_CONQUERED_CITY] = core;
    cp->group[REALMRUN_CODEPATCH_G_LOW_SPACE_BUG]        = core;
    cp->group[REALMRUN_CODEPATCH_G_VERSION]              = core;
    cp->group[REALMRUN_CODEPATCH_G_SPELLS]               = tw;
    cp->group[REALMRUN_CODEPATCH_G_HP]                   = tw;
    cp->group[REALMRUN_CODEPATCH_G_NEUTRALS]             = tw;
    cp->group[REALMRUN_CODEPATCH_G_CITY]                 = tw;
    cp->group[REALMRUN_CODEPATCH_G_UPKEEP]               = tw;
    cp->group[REALMRUN_CODEPATCH_G_QUEST_PENALTY]        = tw;
    cp->group[REALMRUN_CODEPATCH_G_QUEST_COMMUNISM]      = tw;
    cp->group[REALMRUN_CODEPATCH_G_QUESTS]               = tw;
    cp->group[REALMRUN_CODEPATCH_G_SITES_INCOME]         = tw;
    cp->group[REALMRUN_CODEPATCH_G_MAP_VIEW]             = tw;
    cp->group[REALMRUN_CODEPATCH_G_PRODUCTION_TIME]      = 0;
}

void realmrun_options_apply_display_mode(realmrun_options *o)
{
    if (!o) return;
    switch (o->display_mode) {
    case REALMRUN_DISPLAY_LINEAR:
        o->scale_mode = REALMRUN_SCALE_FIT;
        o->crt_scanlines = 0;
        break;
    case REALMRUN_DISPLAY_SHARP:
    case REALMRUN_DISPLAY_XBR:
        o->scale_mode = REALMRUN_SCALE_FIT;
        o->crt_scanlines = 0;
        break;
    case REALMRUN_DISPLAY_INTEGER2X:
        o->scale_mode = REALMRUN_SCALE_INTEGER;
        o->crt_scanlines = 0;
        break;
    case REALMRUN_DISPLAY_CRT:
    case REALMRUN_DISPLAY_CURVED:
    default:
        o->scale_mode = REALMRUN_SCALE_FIT;
        o->crt_scanlines = 1;
        break;
    }
}

int realmrun_options_display_nearest(const realmrun_options *o)
{
    if (!o) return 0;
    return (o->display_mode == REALMRUN_DISPLAY_SHARP ||
            o->display_mode == REALMRUN_DISPLAY_INTEGER2X ||
            realmrun_options_display_xbr(o));
}

int realmrun_options_display_xbr(const realmrun_options *o)
{
    return o && o->display_mode == REALMRUN_DISPLAY_XBR;
}

int realmrun_options_display_curved(const realmrun_options *o)
{
    return o && o->display_mode == REALMRUN_DISPLAY_CURVED;
}

const char *realmrun_display_mode_name(int mode)
{
    switch (mode) {
    case REALMRUN_DISPLAY_LINEAR: return "Linear Smooth";
    case REALMRUN_DISPLAY_SHARP: return "Sharp Pixel";
    case REALMRUN_DISPLAY_INTEGER2X: return "Integer 2x";
    case REALMRUN_DISPLAY_CRT: return "CRT Scanlines";
    case REALMRUN_DISPLAY_CURVED: return "Curved CRT";
    case REALMRUN_DISPLAY_XBR: return "xBR Smooth";
    default: return "Linear Smooth";
    }
}

const char *realmrun_audio_mode_name(int mode)
{
    switch (mode) {
    case REALMRUN_AUDIO_CLASSIC: return "Classic";
    case REALMRUN_AUDIO_EAX_HALL: return "EAX Stone Hall";
    case REALMRUN_AUDIO_SUBTLE_HALL:
    default: return "Subtle Hall";
    }
}
