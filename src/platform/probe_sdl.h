/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_PROBE_SDL_H
#define REALMRUN_PROBE_SDL_H

/* SDL half of the hardware probe (T-M2-06, INSTALLER.md step 1). Compiled only
 * when SDL2 is available (see the top-level CMakeLists.txt); the pure-C11 core
 * probe in src/core/probe.* builds and is tested without it. This fills the
 * SDL-derived fields of a realmrun_probe that the core cannot know:
 *   - the available 2D render drivers, and whether an "opengles2" driver exists
 *     (D-019 forces it on ARM Linux with a software fallback);
 *   - the connected displays with size + rotation;
 *   - the authoritative SDL game-controller and touch-device counts.
 *
 * It does NOT bundle gamecontrollerdb.txt (open licensing question, LEGAL §6 /
 * HANDOFF-LOG): realmrun_probe_locate_gamecontrollerdb() (core) and the SDL
 * controller layer's own locate hook point at a user/system copy instead. */

#include "../core/probe.h"

/* Fill the SDL-derived fields of `p` (sets p->sdl_present = 1). The caller must
 * have run realmrun_probe_init() first (and usually realmrun_probe_read_linux()
 * for the Linux facts). Any SDL subsystem this needs that is not already
 * initialised is initialised here and quit again before returning, so it is
 * safe to call before or after the engine brings SDL up. Never aborts: a failed
 * query just leaves that field at its init default. */
void realmrun_probe_fill_sdl(realmrun_probe *p);

#endif
