/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_VPAD_HARNESS_H
#define REALMRUN_VPAD_HARNESS_H

#include <SDL.h>
#include <stdint.h>

#include "../src/core/seats.h"
#include "../src/platform/sdl_controller.h"

/* Virtual game-controller test harness (T-M2-10, COUCH-COOP-PLAN §8).
 *
 * Thin helpers around SDL_JoystickAttachVirtualEx (SDL >= 2.24): attach N
 * virtual pads with a chosen GUID, press/release buttons, move axes, detach,
 * and pump the resulting SDL events through the REAL SDL controller glue
 * (src/platform/sdl_controller.c) into the core seat manager (src/core/seats.c).
 * No hardware, fully headless (dummy video driver, no window, no audio).
 *
 * A virtual pad is created with type SDL_JOYSTICK_TYPE_GAMECONTROLLER plus a
 * full button/axis mask so SDL synthesises a standard game-controller mapping;
 * the glue then sees it exactly like a real SDL_GameController. The GUID is
 * derived by SDL from (vendor, product, name): two pads sharing all three get
 * the same GUID, which is how the "two pads, same GUID" case is exercised.
 * SDL's virtual-joystick desc (v1) carries no serial, so reconnect through the
 * harness re-binds by GUID; the +serial path is covered by a pure-seats case. */

/* ctest SKIP_RETURN_CODE: SDL built < 2.24, or the virtual subsystem is
 * unavailable at runtime. Kept in sync with CMake set_tests_properties(). */
#define VPAD_SKIP 77

/* Most controller events a single vpad_pump() can surface and route. */
#define VPAD_PUMP_MAX 64

typedef struct {
    int            device_index;   /* live SDL device index, -1 when detached */
    SDL_JoystickID instance;       /* SDL instance id == realmrun_instance_id */
    SDL_Joystick  *js;             /* opened to drive SDL_JoystickSetVirtual*; owned */
    char           guid[REALMRUN_GUID_MAX];
} vpad;

typedef struct {
    realmrun_sdl_controller glue;   /* the real SDL<->core controller glue */
    realmrun_seats         *seats;  /* seat manager fed by the glue (may be NULL) */

    /* Seat route decided for each controller button/axis event seen in the last
     * pump, in event order -- this is what the game loop would do with the raw
     * SDL event. KMT routing is tested directly via vpad_route_kmt(). */
    realmrun_route route[VPAD_PUMP_MAX];
    int            route_side[VPAD_PUMP_MAX];
    int            route_count;

    int            action_count;    /* controller actions emitted by the glue */
    int            added, removed;  /* hotplug events seen in the last pump */
} vpad_bus;

/* 1 if this build (SDL >= 2.24 at compile time) and runtime can attach virtual
 * game controllers; 0 -> the suite returns VPAD_SKIP. On success SDL is left
 * initialised (SDL_INIT_GAMECONTROLLER); call vpad_quit() at the very end. */
int  vpad_available(void);
void vpad_quit(void);

void vpad_bus_init(vpad_bus *b, realmrun_seats *seats);
void vpad_bus_shutdown(vpad_bus *b);

/* Attach a virtual game controller; the GUID is derived from (vendor, product,
 * name). Returns 0 on success, -1 on failure. Does NOT pump: call vpad_pump()
 * so the glue sees the SDL_CONTROLLERDEVICEADDED. */
int  vpad_attach(vpad *p, uint16_t vendor, uint16_t product, const char *name);

/* Detach a previously attached pad (by instance, robust to index shifts).
 * Does NOT pump: call vpad_pump() so the glue sees the REMOVED. */
void vpad_detach(vpad *p);

void vpad_button(vpad *p, SDL_GameControllerButton btn, int pressed); /* no pump */
void vpad_axis(vpad *p, SDL_GameControllerAxis axis, int16_t value);  /* no pump */

/* Drain the SDL event queue, feeding every event to the controller glue (which
 * updates the seat manager on hotplug) and recording the seat route for each
 * controller button/axis event. Resets the per-pump counters first. */
void vpad_pump(vpad_bus *b);

/* Route a shared keyboard/mouse/touch event (the lock-out-guard path): build a
 * KMT realmrun_input_event and route it. *out_side (may be NULL) gets the seat. */
realmrun_route vpad_route_kmt(const realmrun_seats *m, int is_button_press, int *out_side);

#endif
