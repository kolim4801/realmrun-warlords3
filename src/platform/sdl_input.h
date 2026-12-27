/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_SDL_INPUT_H
#define REALMRUN_SDL_INPUT_H

#include <SDL.h>
#include <stdint.h>
#include "../core/controller.h"

#define SDL_MAX_OPEN_PADS 8
enum { PAD_BACK_UP, PAD_BACK_PENDING, PAD_BACK_USED };

void realmrun_sdl_input_set_mask(uint32_t mask);
int realmrun_sdl_input_selected(uint32_t classes);
int realmrun_sdl_input_event_allowed(const SDL_Event *ev);
void realmrun_sdl_input_init_ctrl_layout(const char *id);
void realmrun_sdl_input_reset(void);
void realmrun_sdl_input_sync_controllers(void);
int realmrun_sdl_input_has_controller(void);
int realmrun_sdl_input_handle_hotplug(const SDL_Event *ev);
int realmrun_sdl_input_extract_pad_nav(const SDL_Event *ev, int *dx, int *dy,
    int *btn_a, int *btn_b, int *btn_x, int *btn_y, int *btn_start,
    int *btn_back, int *btn_lb, int *btn_rb);
int realmrun_sdl_input_stick_for_role(int slot, realmrun_ctrl_stick_role role, int *out_x, int *out_y);
int realmrun_sdl_input_left_stick_deflected(int *out_ax, int *out_ay);
int realmrun_sdl_input_right_stick_deflected(int *out_ax, int *out_ay);
SDL_GameController *realmrun_sdl_input_pad_at(int slot);
SDL_Joystick *realmrun_sdl_input_joy_at(int slot);
int realmrun_sdl_input_pad_slot(SDL_JoystickID which);
uint8_t *realmrun_sdl_input_pad_back_state(int slot);

#endif
