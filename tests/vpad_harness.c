/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "vpad_harness.h"

#include <string.h>

/* ------------------------------------------------------------------ attach */

#if SDL_VERSION_ATLEAST(2, 24, 0)
static void fill_desc(SDL_VirtualJoystickDesc *d, uint16_t vendor, uint16_t product,
                      const char *name)
{
    SDL_zerop(d);
    d->version    = SDL_VIRTUAL_JOYSTICK_DESC_VERSION;
    d->type       = SDL_JOYSTICK_TYPE_GAMECONTROLLER;
    d->naxes      = SDL_CONTROLLER_AXIS_MAX;      /* two sticks + two triggers */
    d->nbuttons   = SDL_CONTROLLER_BUTTON_MAX;    /* A..dpad, standard order */
    d->nhats      = 0;
    d->vendor_id  = vendor;
    d->product_id = product;
    /* Full masks so SDL builds a standard game-controller mapping; the virtual
     * button/axis index then equals the SDL_CONTROLLER_BUTTON / _AXIS value. */
    d->button_mask = (Uint32)((1u << SDL_CONTROLLER_BUTTON_MAX) - 1u);
    d->axis_mask   = (Uint32)((1u << SDL_CONTROLLER_AXIS_MAX) - 1u);
    d->name = name;
}
#endif

int vpad_available(void)
{
#if !SDL_VERSION_ATLEAST(2, 24, 0)
    return 0;   /* SDL_JoystickAttachVirtualEx needs SDL >= 2.24 */
#else
    /* Headless: only the game-controller subsystem, no video/audio window. */
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    if (!SDL_WasInit(SDL_INIT_GAMECONTROLLER) &&
        SDL_Init(SDL_INIT_GAMECONTROLLER) != 0)
        return 0;

    /* Probe: a one-off attach proves the virtual driver actually works here. */
    SDL_VirtualJoystickDesc d;
    fill_desc(&d, 0x1209, 0x0001, "realmrun-vpad-probe");
    int idx = SDL_JoystickAttachVirtualEx(&d);
    if (idx < 0) {
        SDL_Quit();
        return 0;
    }
    SDL_JoystickDetachVirtual(idx);
    SDL_PumpEvents();
    SDL_FlushEvents(SDL_FIRSTEVENT, SDL_LASTEVENT);   /* drop probe add/remove */
    return 1;
#endif
}

void vpad_quit(void)
{
    SDL_Quit();
}

int vpad_attach(vpad *p, uint16_t vendor, uint16_t product, const char *name)
{
    memset(p, 0, sizeof(*p));
    p->device_index = -1;
#if !SDL_VERSION_ATLEAST(2, 24, 0)
    (void)vendor; (void)product; (void)name;
    return -1;
#else
    SDL_VirtualJoystickDesc d;
    fill_desc(&d, vendor, product, name);
    int idx = SDL_JoystickAttachVirtualEx(&d);
    if (idx < 0)
        return -1;
    SDL_Joystick *js = SDL_JoystickOpen(idx);   /* our handle, for SetVirtual* */
    if (!js) {
        SDL_JoystickDetachVirtual(idx);
        return -1;
    }
    p->device_index = idx;
    p->js = js;
    p->instance = SDL_JoystickInstanceID(js);
    SDL_JoystickGetGUIDString(SDL_JoystickGetGUID(js), p->guid, sizeof p->guid);
    return 0;
#endif
}

void vpad_detach(vpad *p)
{
    if (!p->js)
        return;
    SDL_JoystickClose(p->js);
    p->js = NULL;
    /* The device index may have shifted after earlier detaches; resolve the
     * current index from the (stable) instance id before detaching. */
    int n = SDL_NumJoysticks();
    for (int i = 0; i < n; i++) {
        if (SDL_JoystickGetDeviceInstanceID(i) == p->instance) {
            SDL_JoystickDetachVirtual(i);
            break;
        }
    }
    p->device_index = -1;
}

/* ----------------------------------------------------------------- drive */

void vpad_button(vpad *p, SDL_GameControllerButton btn, int pressed)
{
    if (p->js)
        SDL_JoystickSetVirtualButton(p->js, (int)btn, pressed ? 1 : 0);
}

void vpad_axis(vpad *p, SDL_GameControllerAxis axis, int16_t value)
{
    if (p->js)
        SDL_JoystickSetVirtualAxis(p->js, (int)axis, value);
}

/* ------------------------------------------------------------------- bus */

void vpad_bus_init(vpad_bus *b, realmrun_seats *seats)
{
    memset(b, 0, sizeof(*b));
    b->seats = seats;
    realmrun_sdl_controller_init(&b->glue);
}

void vpad_bus_shutdown(vpad_bus *b)
{
    realmrun_sdl_controller_shutdown(&b->glue);
}

static void record_route(vpad_bus *b, realmrun_device_kind kind,
                         realmrun_instance_id inst, int is_press)
{
    if (!b->seats || b->route_count >= VPAD_PUMP_MAX)
        return;
    realmrun_input_event ev = { kind, inst, is_press };
    int side = -1;
    realmrun_route r = realmrun_seats_route(b->seats, &ev, &side);
    b->route[b->route_count] = r;
    b->route_side[b->route_count] = side;
    b->route_count++;
}

void vpad_pump(vpad_bus *b)
{
    b->route_count = 0;
    b->action_count = 0;
    b->added = 0;
    b->removed = 0;

    SDL_Event ev;
    while (SDL_PollEvent(&ev)) {
        realmrun_ctrl_action out[REALMRUN_CBTN_COUNT];
        int n = realmrun_sdl_controller_handle_event(&b->glue, b->seats, &ev,
                                                     NULL /* claw-default */,
                                                     out, (int)(sizeof out / sizeof out[0]));
        b->action_count += n;

        switch (ev.type) {
        case SDL_CONTROLLERDEVICEADDED:
            b->added++;
            break;
        case SDL_CONTROLLERDEVICEREMOVED:
            b->removed++;
            break;
        case SDL_CONTROLLERBUTTONDOWN:
            record_route(b, REALMRUN_DEV_CONTROLLER,
                         (realmrun_instance_id)ev.cbutton.which, 1);
            break;
        case SDL_CONTROLLERBUTTONUP:
            record_route(b, REALMRUN_DEV_CONTROLLER,
                         (realmrun_instance_id)ev.cbutton.which, 0);
            break;
        case SDL_CONTROLLERAXISMOTION:
            record_route(b, REALMRUN_DEV_CONTROLLER,
                         (realmrun_instance_id)ev.caxis.which, 0);
            break;
        default:
            break;
        }
    }
}

realmrun_route vpad_route_kmt(const realmrun_seats *m, int is_button_press, int *out_side)
{
    realmrun_input_event ev = { REALMRUN_DEV_KMT, REALMRUN_INSTANCE_KMT, is_button_press };
    return realmrun_seats_route(m, &ev, out_side);
}
