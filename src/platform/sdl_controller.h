/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_SDL_CONTROLLER_H
#define REALMRUN_SDL_CONTROLLER_H

/* SDL2 <-> core controller glue (T-M2-03), the ONLY controller code that touches
 * SDL. Compiled only when SDL2 is available (see CMakeLists.txt); everything it
 * drives lives in src/core/controller.h, which is pure C11 and testable without
 * SDL. It translates SDL_GameController events into the abstract button/axis
 * model and feeds the per-pad mapper, and routes hotplug into the seat manager.
 *
 * gamecontrollerdb.txt is NOT bundled (open licensing question, see
 * docs/research/HANDOFF-LOG.md): realmrun_sdl_controller_locate_db() only points
 * at a user/system copy, and realmrun_sdl_controller_load_db() loads whatever
 * path it is given via SDL_GameControllerAddMappingsFromFile. */

#include <SDL.h>

#include "../core/controller.h"
#include "../core/seats.h"

typedef struct {
    realmrun_instance_id instance;
    SDL_GameController  *gc;        /* owned: opened on ADDED, closed on REMOVED */
    unsigned             trig_down; /* bit0 = LT held, bit1 = RT held (edge detect) */
    int                  in_use;
    realmrun_ctrl_layout layout;    /* per-GUID layout backing this pad's mapper state */
} realmrun_sdl_pad;

typedef struct {
    realmrun_ctrl_manager mgr;      /* core hotplug bookkeeping (-> seats) */
    realmrun_sdl_pad pads[REALMRUN_CTRL_PADS_MAX];
} realmrun_sdl_controller;

void realmrun_sdl_controller_init(realmrun_sdl_controller *c);

/* Close every open SDL_GameController handle. */
void realmrun_sdl_controller_shutdown(realmrun_sdl_controller *c);

/* Translate one SDL event. Device add/remove update the core manager + `seats`
 * (may be NULL); button/axis/trigger events drive the originating pad's mapper
 * and write resulting actions into out[0..max-1]. `layout` (NULL = claw-default)
 * is applied to pads as they connect. Returns the number of actions written. */
int realmrun_sdl_controller_handle_event(realmrun_sdl_controller *c, realmrun_seats *seats,
                                         const SDL_Event *ev, const realmrun_ctrl_layout *layout,
                                         realmrun_ctrl_action *out, int max);

/* Load SDL controller mappings from `path` (SDL_GameControllerAddMappingsFromFile).
 * Returns the number added, or -1 on error. The file is never bundled. */
int realmrun_sdl_controller_load_db(const char *path);

/* Apply one SDL mapping string (SDL_GameControllerAddMapping) — the controller
 * mapper wizard's result (T-M2-07). Returns 1 (added), 0 (updated existing) or
 * -1 on error, mirroring SDL. */
int realmrun_sdl_controller_apply_mapping(const char *mapping);

/* Locate a gamecontrollerdb.txt WITHOUT bundling one: $REALMRUN_GAMECONTROLLERDB,
 * then $XDG_CONFIG_HOME/realmrun/gamecontrollerdb.txt, then a couple of common
 * system paths. Writes the first readable path into buf and returns 1, else 0. */
int realmrun_sdl_controller_locate_db(char *buf, size_t cap);

#endif
