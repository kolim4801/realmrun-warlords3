/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "sdl_controller.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../core/mapper.h"

/* SDL_CONTROLLER_BUTTON_* -> our abstract button, or -1 if we don't bind it. */
static realmrun_ctrl_button map_button(SDL_GameControllerButton b)
{
    switch (b) {
    case SDL_CONTROLLER_BUTTON_A:             return REALMRUN_CBTN_A;
    case SDL_CONTROLLER_BUTTON_B:             return REALMRUN_CBTN_B;
    case SDL_CONTROLLER_BUTTON_X:             return REALMRUN_CBTN_X;
    case SDL_CONTROLLER_BUTTON_Y:             return REALMRUN_CBTN_Y;
    case SDL_CONTROLLER_BUTTON_BACK:          return REALMRUN_CBTN_BACK;
    case SDL_CONTROLLER_BUTTON_GUIDE:         return REALMRUN_CBTN_GUIDE;
    case SDL_CONTROLLER_BUTTON_START:         return REALMRUN_CBTN_START;
    case SDL_CONTROLLER_BUTTON_LEFTSTICK:     return REALMRUN_CBTN_L3;
    case SDL_CONTROLLER_BUTTON_RIGHTSTICK:    return REALMRUN_CBTN_R3;
    case SDL_CONTROLLER_BUTTON_LEFTSHOULDER:  return REALMRUN_CBTN_LB;
    case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: return REALMRUN_CBTN_RB;
    case SDL_CONTROLLER_BUTTON_DPAD_UP:       return REALMRUN_CBTN_DPAD_UP;
    case SDL_CONTROLLER_BUTTON_DPAD_DOWN:     return REALMRUN_CBTN_DPAD_DOWN;
    case SDL_CONTROLLER_BUTTON_DPAD_LEFT:     return REALMRUN_CBTN_DPAD_LEFT;
    case SDL_CONTROLLER_BUTTON_DPAD_RIGHT:    return REALMRUN_CBTN_DPAD_RIGHT;
    default:                                  return (realmrun_ctrl_button)-1;
    }
}

/* A stick axis -> our axis, or -1 (triggers are handled separately as buttons). */
static int map_stick_axis(SDL_GameControllerAxis a)
{
    switch (a) {
    case SDL_CONTROLLER_AXIS_LEFTX:  return REALMRUN_CAXIS_LEFTX;
    case SDL_CONTROLLER_AXIS_LEFTY:  return REALMRUN_CAXIS_LEFTY;
    case SDL_CONTROLLER_AXIS_RIGHTX: return REALMRUN_CAXIS_RIGHTX;
    case SDL_CONTROLLER_AXIS_RIGHTY: return REALMRUN_CAXIS_RIGHTY;
    default:                         return -1;
    }
}

void realmrun_sdl_controller_init(realmrun_sdl_controller *c)
{
    memset(c, 0, sizeof(*c));
    realmrun_ctrl_manager_init(&c->mgr);
}

static realmrun_sdl_pad *find_pad(realmrun_sdl_controller *c, realmrun_instance_id inst)
{
    for (int i = 0; i < REALMRUN_CTRL_PADS_MAX; i++)
        if (c->pads[i].in_use && c->pads[i].instance == inst)
            return &c->pads[i];
    return NULL;
}

void realmrun_sdl_controller_shutdown(realmrun_sdl_controller *c)
{
    for (int i = 0; i < REALMRUN_CTRL_PADS_MAX; i++) {
        if (c->pads[i].in_use && c->pads[i].gc)
            SDL_GameControllerClose(c->pads[i].gc);
        c->pads[i].in_use = 0;
        c->pads[i].gc = NULL;
    }
}

static void on_added(realmrun_sdl_controller *c, realmrun_seats *seats, int device_index,
                     const realmrun_ctrl_layout *layout)
{
    /* Both SDL_JOYDEVICEADDED and SDL_CONTROLLERDEVICEADDED route here for the
     * same pad; register it only once (the instance id is stable per device). */
    realmrun_instance_id inst =
        (realmrun_instance_id)SDL_JoystickGetDeviceInstanceID(device_index);
    if (find_pad(c, inst))
        return;

    /* The device GUID is available from the device index before the controller
     * is opened, so a per-GUID SDL mapping (from the wizard, T-M2-07) can be
     * applied *before* SDL interprets the pad. */
    char guid[REALMRUN_GUID_MAX] = { 0 };
    SDL_JoystickGetGUIDString(SDL_JoystickGetDeviceGUID(device_index), guid, sizeof guid);

    realmrun_map_profile prof;
    int have_profile = (realmrun_map_profile_load(guid, &prof) == REALMRUN_OK);
    if (have_profile && prof.sdl_mapping[0])
        SDL_GameControllerAddMapping(prof.sdl_mapping);

    SDL_GameController *gc = SDL_GameControllerOpen(device_index);
    if (!gc)
        return;
    const char *serial = SDL_GameControllerGetSerial(gc);   /* NULL if unavailable */

    realmrun_sdl_pad *slot = NULL;
    for (int i = 0; i < REALMRUN_CTRL_PADS_MAX; i++) {
        if (!c->pads[i].in_use) { slot = &c->pads[i]; break; }
    }
    if (!slot) {                 /* core manager would also refuse a 9th pad */
        SDL_GameControllerClose(gc);
        return;
    }
    slot->in_use = 1;
    slot->instance = inst;
    slot->gc = gc;
    slot->trig_down = 0;

    /* The seat manager uses the per-GUID layout (D-014/D-017): a saved profile's
     * layout wins; otherwise fall back to the caller default (NULL = claw-default).
     * slot->layout backs the core mapper state and outlives the pad. */
    const realmrun_ctrl_layout *lay = layout;
    if (have_profile) {
        slot->layout = prof.layout;
        lay = &slot->layout;
    }

    realmrun_ctrl_added(&c->mgr, seats, inst, guid, serial ? serial : "", lay, NULL);
}

static void on_removed(realmrun_sdl_controller *c, realmrun_seats *seats,
                       realmrun_instance_id inst)
{
    realmrun_sdl_pad *p = find_pad(c, inst);
    if (p) {
        if (p->gc)
            SDL_GameControllerClose(p->gc);
        memset(p, 0, sizeof(*p));
    }
    realmrun_ctrl_removed(&c->mgr, seats, inst);
}

/* A trigger axis crossing the threshold becomes an LT/RT button edge. */
static int handle_trigger(realmrun_sdl_controller *c, realmrun_instance_id inst,
                          realmrun_ctrl_button btn, unsigned bit, int16_t value,
                          uint32_t ts, realmrun_ctrl_action *out, int max)
{
    realmrun_sdl_pad *p = find_pad(c, inst);
    realmrun_ctrl_state *st = realmrun_ctrl_pad_state(&c->mgr, inst);
    if (!p || !st)
        return 0;
    float frac = (float)value / 32767.0f;
    int now_down = frac >= st->cfg.trigger_threshold;
    int was_down = (p->trig_down & bit) != 0;
    if (now_down == was_down)
        return 0;                       /* no edge */
    if (now_down) p->trig_down |= bit;
    else          p->trig_down &= ~bit;
    return realmrun_ctrl_button_event(st, btn, now_down, ts, out, max);
}

int realmrun_sdl_controller_handle_event(realmrun_sdl_controller *c, realmrun_seats *seats,
                                         const SDL_Event *ev, const realmrun_ctrl_layout *layout,
                                         realmrun_ctrl_action *out, int max)
{
    switch (ev->type) {
    case SDL_JOYDEVICEADDED: {
        /* SDL emits no CONTROLLERDEVICEADDED for a joystick it does not already
         * recognise, so a pad the wizard configured (its mapping saved to the
         * per-GUID profile, but absent from gamecontrollerdb) would never load.
         * Apply the saved mapping here, then register it if SDL now sees a
         * controller. on_added() dedups against a later CONTROLLERDEVICEADDED. */
        int di = ev->jdevice.which;   /* .which = device index for ADDED */
        char guid[REALMRUN_GUID_MAX] = { 0 };
        SDL_JoystickGetGUIDString(SDL_JoystickGetDeviceGUID(di), guid, sizeof guid);
        realmrun_map_profile prof;
        if (realmrun_map_profile_load(guid, &prof) == REALMRUN_OK && prof.sdl_mapping[0])
            SDL_GameControllerAddMapping(prof.sdl_mapping);
        if (SDL_IsGameController(di))
            on_added(c, seats, di, layout);
        return 0;
    }

    case SDL_CONTROLLERDEVICEADDED:
        on_added(c, seats, ev->cdevice.which, layout);   /* .which = device index */
        return 0;

    case SDL_CONTROLLERDEVICEREMOVED:
        on_removed(c, seats, (realmrun_instance_id)ev->cdevice.which);  /* .which = instance id */
        return 0;

    case SDL_CONTROLLERBUTTONDOWN:
    case SDL_CONTROLLERBUTTONUP: {
        realmrun_ctrl_button btn = map_button((SDL_GameControllerButton)ev->cbutton.button);
        if ((int)btn < 0)
            return 0;
        realmrun_ctrl_state *st = realmrun_ctrl_pad_state(&c->mgr,
                                                          (realmrun_instance_id)ev->cbutton.which);
        if (!st)
            return 0;
        return realmrun_ctrl_button_event(st, btn, ev->type == SDL_CONTROLLERBUTTONDOWN,
                                          ev->cbutton.timestamp, out, max);
    }

    case SDL_CONTROLLERAXISMOTION: {
        realmrun_instance_id inst = (realmrun_instance_id)ev->caxis.which;
        SDL_GameControllerAxis a = (SDL_GameControllerAxis)ev->caxis.axis;
        if (a == SDL_CONTROLLER_AXIS_TRIGGERLEFT)
            return handle_trigger(c, inst, REALMRUN_CBTN_LTRIGGER, 1u, ev->caxis.value,
                                  ev->caxis.timestamp, out, max);
        if (a == SDL_CONTROLLER_AXIS_TRIGGERRIGHT)
            return handle_trigger(c, inst, REALMRUN_CBTN_RTRIGGER, 2u, ev->caxis.value,
                                  ev->caxis.timestamp, out, max);
        int axis = map_stick_axis(a);
        if (axis < 0)
            return 0;
        realmrun_ctrl_state *st = realmrun_ctrl_pad_state(&c->mgr, inst);
        if (!st)
            return 0;
        return realmrun_ctrl_axis_event(st, (realmrun_ctrl_axis)axis, ev->caxis.value,
                                        ev->caxis.timestamp, out, max);
    }

    default:
        return 0;
    }
}

int realmrun_sdl_controller_load_db(const char *path)
{
    if (!path || !*path)
        return -1;
    return SDL_GameControllerAddMappingsFromFile(path);
}

int realmrun_sdl_controller_apply_mapping(const char *mapping)
{
    if (!mapping || !*mapping)
        return -1;
    return SDL_GameControllerAddMapping(mapping);
}

static int readable(const char *path)
{
    if (!path || !*path)
        return 0;
    FILE *f = fopen(path, "rb");
    if (!f)
        return 0;
    fclose(f);
    return 1;
}

int realmrun_sdl_controller_locate_db(char *buf, size_t cap)
{
    /* NB: we locate, never bundle (LEGAL §5 / open licensing question). */
    const char *env = SDL_getenv("REALMRUN_GAMECONTROLLERDB");
    if (readable(env)) {
        snprintf(buf, cap, "%s", env);
        return 1;
    }

    const char *xdg = SDL_getenv("XDG_CONFIG_HOME");
    const char *home = SDL_getenv("HOME");
    char cand[1024];
    if (xdg && *xdg) {
        snprintf(cand, sizeof cand, "%s/realmrun/gamecontrollerdb.txt", xdg);
        if (readable(cand)) { snprintf(buf, cap, "%s", cand); return 1; }
    }
    if (home && *home) {
        snprintf(cand, sizeof cand, "%s/.config/realmrun/gamecontrollerdb.txt", home);
        if (readable(cand)) { snprintf(buf, cap, "%s", cand); return 1; }
    }
    static const char *sys[] = {
        "/usr/share/SDL2/gamecontrollerdb.txt",
        "/usr/local/share/SDL2/gamecontrollerdb.txt",
    };
    for (size_t i = 0; i < sizeof sys / sizeof sys[0]; i++)
        if (readable(sys[i])) { snprintf(buf, cap, "%s", sys[i]); return 1; }

    return 0;
}
