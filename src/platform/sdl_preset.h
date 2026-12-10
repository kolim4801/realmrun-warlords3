/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_SDL_PRESET_H
#define REALMRUN_SDL_PRESET_H

#include "sdl_loop.h"

/* Launch-preset front-end glue (T-M7-02b). Loads + validates a realmrun launch
 * preset file, maps it onto the SDL loop options (logical resolution, scaling
 * fit, pause-when-hidden) via src/core/preset_apply.h, logs any unknown-key
 * warnings plus the keys the front-end cannot act on yet (music/input/data/
 * overlay/rules/campaigns/controller) once -- never as errors. SDL-free itself;
 * it lives apart from src/main.c because the preset path pulls in
 * input_backends.h, whose realmrun_input_class enum collides with the different
 * one in probe.h that main.c's --probe needs.
 *
 * Returns 0 on success; nonzero (with a line-numbered message on stderr) if the
 * file cannot be read, parsed or validated. Only the preset-driven fields of
 * `opts` are written (logical_w/h, fit, pause_when_hidden, codepatch,
 * have_codepatch); the caller sets stats/fullscreen/window and the pre-preset
 * defaults first. No-op returning 1 if either argument is NULL. */
int realmrun_sdl_opts_from_preset(const char *path, realmrun_sdl_loop_opts *opts);

#endif
