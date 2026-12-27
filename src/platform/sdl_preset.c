/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include "sdl_preset.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef _WIN32
#ifndef O_NONBLOCK
#define O_NONBLOCK 0
#endif
#endif

#include "../core/error.h"
#include "../core/preset.h"
#include "../core/preset_apply.h"

#define SDL_PRESET_MAX_BYTES (4u * 1024u * 1024u)

/* Read a whole file into a malloc'd buffer (the front end may use the heap; the
 * preset reader itself does not). Returns 0 on success. */
static int read_whole_file(const char *path, char **out_data, size_t *out_len)
{
    int flags = O_RDONLY | O_NONBLOCK;
#ifdef _WIN32
    flags |= O_BINARY;
#endif
    int fd = open(path, flags);
    if (fd < 0) return -1;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        close(fd);
        return -1;
    }
    FILE *f = fdopen(fd, "rb");
    if (!f) {
        close(fd);
        return -1;
    }
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return -1; }
    long size = ftell(f);
    if (size < 0 || (uint64_t)size > SDL_PRESET_MAX_BYTES || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return -1;
    }
    char *buf = malloc((size_t)size > 0 ? (size_t)size : 1);
    if (!buf) { fclose(f); return -1; }
    size_t got = size > 0 ? fread(buf, 1, (size_t)size, f) : 0;
    fclose(f);
    if (got != (size_t)size) { free(buf); return -1; }
    *out_data = buf;
    *out_len = (size_t)size;
    return 0;
}

/* Log the effective preset once at startup. */
static void log_preset(const char *path, const realmrun_frontend_config *fe)
{
    fprintf(stderr, "realmrun: preset '%s': %dx%d %s scaling, pause_when_hidden=%s, codepatch_fixes=%s\n",
            path, fe->logical_w, fe->logical_h,
            fe->fit == REALMRUN_FIT_INTEGER ? "integer" : "nearest",
            fe->pause_when_hidden ? "on" : "off",
            fe->codepatch.master ? "on" : "off");

    fprintf(stderr, "realmrun: preset config: music=%s input=",
            fe->music ? "on" : "off");
    int first = 1;
    for (int c = 0; c < REALMRUN_INPUT_CLASS_COUNT; c++) {
        if (!realmrun_input_is_selected(&fe->input, (realmrun_input_class)c)) continue;
        fprintf(stderr, "%s%s", first ? "" : ",",
                realmrun_input_class_name((realmrun_input_class)c));
        first = 0;
    }
    if (first) fprintf(stderr, "(all)");
    fprintf(stderr, " data='%s' overlay='%s' rules='%s' campaigns='%s' controller='%s'\n",
            fe->data, fe->overlay, fe->rules, fe->campaigns, fe->controller);
}

int realmrun_sdl_opts_from_preset(const char *path, realmrun_sdl_loop_opts *opts)
{
    static const uint32_t input_bits[REALMRUN_INPUT_CLASS_COUNT] = {
        [REALMRUN_INPUT_CONTROLLER] = REALMRUN_SDL_INPUT_CONTROLLER,
        [REALMRUN_INPUT_TOUCH]      = REALMRUN_SDL_INPUT_TOUCH,
        [REALMRUN_INPUT_MOUSE]      = REALMRUN_SDL_INPUT_MOUSE,
        [REALMRUN_INPUT_KEYBOARD]   = REALMRUN_SDL_INPUT_KEYBOARD,
        [REALMRUN_INPUT_PEN]        = REALMRUN_SDL_INPUT_PEN,
        [REALMRUN_INPUT_JOYSTICK]   = REALMRUN_SDL_INPUT_JOYSTICK,
    };
    if (!path || !opts) return 1;

    char *data = NULL;
    size_t len = 0;
    if (read_whole_file(path, &data, &len) != 0) {
        fprintf(stderr, "realmrun: cannot read preset '%s'\n", path);
        return 1;
    }

    realmrun_preset p;
    realmrun_preset_error err;
    realmrun_err e = realmrun_preset_parse(data, len, &p, &err);
    free(data);
    if (e != REALMRUN_OK) {
        fprintf(stderr, "realmrun: preset error");
        if (err.line > 0) fprintf(stderr, " at line %d", err.line);
        fprintf(stderr, ": %s\n", err.message[0] ? err.message : realmrun_strerror(e));
        return 1;
    }

    /* Unknown keys: warn but continue (forward compatible, T-M7-02). */
    for (int i = 0; i < p.warn_stored; i++)
        fprintf(stderr, "realmrun: warning: unknown preset key '%s'\n", p.warn[i]);
    if (p.warn_count > p.warn_stored)
        fprintf(stderr, "realmrun: warning: %d more unknown key(s)\n",
                p.warn_count - p.warn_stored);

    realmrun_frontend_config fe;
    realmrun_preset_apply(&p, &fe);
    log_preset(path, &fe);

    /* Only the preset-driven loop fields; the caller owns the rest. */
    opts->logical_w = fe.logical_w;
    opts->logical_h = fe.logical_h;
    opts->fit = fe.fit;
    opts->pause_when_hidden = fe.pause_when_hidden;
    opts->codepatch = fe.codepatch;
    opts->have_codepatch = 1;
    opts->have_preset = 1;
    opts->preset_music = fe.music ? 1 : 0;
    opts->preset_input_mask = 0;
    for (int c = 0; c < REALMRUN_INPUT_CLASS_COUNT; c++) {
        if (realmrun_input_is_selected(&fe.input, (realmrun_input_class)c))
            opts->preset_input_mask |= input_bits[c];
    }
    snprintf(opts->preset_data, sizeof(opts->preset_data), "%s", fe.data);
    snprintf(opts->preset_overlay, sizeof(opts->preset_overlay), "%s", fe.overlay);
    snprintf(opts->preset_rules, sizeof(opts->preset_rules), "%s", fe.rules);
    snprintf(opts->preset_campaigns, sizeof(opts->preset_campaigns), "%s", fe.campaigns);
    snprintf(opts->preset_controller, sizeof(opts->preset_controller), "%s", fe.controller);
    return 0;
}
