/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_SDL_MAPPER_H
#define REALMRUN_SDL_MAPPER_H

/* SDL2 driver for the controller-mapping wizard (T-M2-07, D-014): the only
 * mapper code that touches SDL. The pure state machine + profile store live in
 * src/core/mapper.h; this reads the first physical pad, feeds raw joystick
 * events into the wizard, applies the result with SDL_GameControllerAddMapping
 * and saves the per-GUID profile.
 *
 * D-014/D-015 lock-out guard: touch, mouse and keyboard stay active throughout,
 * so the wizard can always be advanced (skip) or left (Esc / window close)
 * without the controller — a half-mapped pad can never trap the user. */

/* Run the guided device-mapping wizard on the first connected joystick and, on
 * completion, apply + save its SDL mapping to the per-GUID profile. Assumes SDL
 * has been initialised by the caller (it inits the subsystems it needs itself if
 * not). Returns 0 on success (mapping saved), 1 on cancel / no pad / error. */
int realmrun_sdl_map_controller(void);

#endif
