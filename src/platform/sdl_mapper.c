/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "sdl_mapper.h"

#include <SDL.h>
#include <stdio.h>
#include <string.h>

#include "../core/mapper.h"
#include "sdl_controller.h"

/* Axis deflection (of SDL's int16 range) that counts as "the user moved it". */
#define MAP_AXIS_THRESHOLD 20000

/* Print the current prompt + the always-available fallbacks (lock-out guard). */
static void show_prompt(const realmrun_map_wizard *w)
{
    const realmrun_map_element *e = realmrun_map_wizard_current(w);
    if (!e)
        return;
    printf("\n[%d/%d] %s  (%s)\n", w->cur + 1, w->count, e->prompt, e->sdl_name);
    printf("      keys: [s]kip  [b]ack  [Esc] cancel   (mouse/touch tap also skips)\n");
    fflush(stdout);
}

/* Max joystick axes we track resting/release state for (SDL caps well under this). */
#define MAP_AXES_MAX 32

/* Translate a raw SDL joystick button/hat event into a physical input. Returns
 * 1 if `out` was filled, 0 to ignore the event. Axis motion is handled in the
 * event loop, which owns the per-axis resting baseline + release state. */
static int translate(const SDL_Event *ev, realmrun_map_input *out)
{
    memset(out, 0, sizeof(*out));
    switch (ev->type) {
    case SDL_JOYBUTTONDOWN:
        out->kind = REALMRUN_MAP_IN_BUTTON;
        out->index = ev->jbutton.button;
        return 1;
    case SDL_JOYHATMOTION:
        if (ev->jhat.value == 0)
            return 0;   /* hat recentred */
        out->kind = REALMRUN_MAP_IN_HAT;
        out->index = ev->jhat.hat;
        out->hat_mask = ev->jhat.value;   /* SDL_HAT_* bitmask == our mask */
        return 1;
    default:
        return 0;
    }
}

int realmrun_sdl_map_controller(void)
{
    if (SDL_InitSubSystem(SDL_INIT_JOYSTICK | SDL_INIT_GAMECONTROLLER) != 0) {
        fprintf(stderr, "map-controller: SDL joystick init failed: %s\n", SDL_GetError());
        return 1;
    }
    /* A video window lets keyboard/mouse/touch reach the mapper (lock-out guard,
     * D-015); on a headless host it may fail — then the pad alone drives it. */
    int have_video = (SDL_InitSubSystem(SDL_INIT_VIDEO) == 0);
    SDL_Window *win = NULL;
    if (have_video) {
        win = SDL_CreateWindow("realmrun – map controller",
                               SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                               480, 160, SDL_WINDOW_SHOWN);
        if (!win)
            have_video = 0;
    }

    if (SDL_NumJoysticks() < 1) {
        fprintf(stderr, "map-controller: no controller connected — plug one in and retry\n");
        if (win) SDL_DestroyWindow(win);
        return 1;
    }

    SDL_Joystick *js = SDL_JoystickOpen(0);
    if (!js) {
        fprintf(stderr, "map-controller: cannot open joystick 0: %s\n", SDL_GetError());
        if (win) SDL_DestroyWindow(win);
        return 1;
    }

    char guid[REALMRUN_GUID_MAX] = { 0 };
    SDL_JoystickGetGUIDString(SDL_JoystickGetGUID(js), guid, sizeof guid);
    const char *name = SDL_JoystickName(js);
    SDL_JoystickID self = SDL_JoystickInstanceID(js);   /* only capture from this pad */

    realmrun_map_wizard w;
    realmrun_map_wizard_begin(&w, guid, name ? name : "Controller");

    printf("Mapping controller: %s\n(GUID %s)\n", name ? name : "Controller", guid);
    show_prompt(&w);

    /* Per-axis state: `rest` is the resting value (learned from the first report
     * for each axis, so a trigger resting at the extreme is handled correctly);
     * `armed` requires the axis to return near rest before it can capture again,
     * so one sustained press cannot bleed into the next wizard element. */
    int16_t axis_rest[MAP_AXES_MAX];
    unsigned char axis_known[MAP_AXES_MAX];
    unsigned char axis_armed[MAP_AXES_MAX];
    memset(axis_rest, 0, sizeof axis_rest);
    memset(axis_known, 0, sizeof axis_known);
    memset(axis_armed, 1, sizeof axis_armed);

    int rc = 1;
    SDL_Event ev;
    while (!realmrun_map_wizard_done(&w) && SDL_WaitEvent(&ev)) {
        const realmrun_map_element *elem = realmrun_map_wizard_current(&w);
        if (!elem)
            break;

        if (ev.type == SDL_QUIT) {
            realmrun_map_wizard_cancel(&w);
            break;
        }
        if (ev.type == SDL_KEYDOWN) {
            SDL_Keycode k = ev.key.keysym.sym;
            if (k == SDLK_ESCAPE) { realmrun_map_wizard_cancel(&w); break; }
            if (k == SDLK_s) { realmrun_map_wizard_skip(&w); show_prompt(&w); continue; }
            if (k == SDLK_b) { realmrun_map_wizard_back(&w); show_prompt(&w); continue; }
            continue;
        }
        /* SDL synthesises a mouse-button event from a touch by default; ignore
         * it so a single tap does not skip twice (once here, once on FINGERDOWN). */
        if (ev.type == SDL_MOUSEBUTTONDOWN && ev.button.which == SDL_TOUCH_MOUSEID)
            continue;
        if (ev.type == SDL_MOUSEBUTTONDOWN || ev.type == SDL_FINGERDOWN) {
            realmrun_map_wizard_skip(&w);   /* touch/mouse always moves on */
            show_prompt(&w);
            continue;
        }

        realmrun_map_input in;
        int have = 0;
        switch (ev.type) {
        case SDL_JOYBUTTONDOWN:
            if (ev.jbutton.which != self)   /* ignore other connected pads */
                continue;
            have = translate(&ev, &in);
            break;
        case SDL_JOYHATMOTION:
            if (ev.jhat.which != self)
                continue;
            have = translate(&ev, &in);
            break;
        case SDL_JOYAXISMOTION: {
            if (ev.jaxis.which != self)
                continue;
            int a = ev.jaxis.axis;
            if (a < 0 || a >= MAP_AXES_MAX)
                continue;
            if (!axis_known[a]) {           /* first report is the resting baseline */
                axis_rest[a] = ev.jaxis.value;
                axis_known[a] = 1;
                axis_armed[a] = 1;
                continue;
            }
            if (!realmrun_map_axis_classify(elem->kind, a, ev.jaxis.value,
                                            axis_rest[a], MAP_AXIS_THRESHOLD, &in)) {
                axis_armed[a] = 1;          /* back near rest: released, re-arm */
                continue;
            }
            if (!axis_armed[a])             /* still held from a prior capture */
                continue;                   /* require release before capturing again */
            axis_armed[a] = 0;
            have = 1;
            break;
        }
        default:
            continue;
        }
        if (!have)
            continue;

        realmrun_map_capture_result r = realmrun_map_wizard_capture(&w, &in);
        if (r == REALMRUN_MAP_CAP_DUPLICATE) {
            printf("      (already bound to another control — try a different input)\n");
            fflush(stdout);
            continue;
        }
        if (r != REALMRUN_MAP_CAP_OK)
            continue;

        show_prompt(&w);
    }

    if (w.cancelled || !realmrun_map_wizard_done(&w)) {
        printf("\nmap-controller: cancelled — no changes saved.\n");
        goto cleanup;
    }

    char mapping[REALMRUN_MAP_STRING_CAP];
    if (realmrun_map_wizard_build(&w, mapping, sizeof mapping, NULL) != REALMRUN_OK) {
        fprintf(stderr, "map-controller: could not build the mapping string\n");
        goto cleanup;
    }

    if (realmrun_sdl_controller_apply_mapping(mapping) < 0) {
        fprintf(stderr, "map-controller: SDL rejected the mapping: %s\n", SDL_GetError());
        goto cleanup;
    }

    /* Merge into the per-GUID profile (keeping any existing action layout) and
     * save it atomically. A missing profile starts from claw-default. */
    realmrun_map_profile prof;
    realmrun_map_profile_load(guid, &prof);          /* default when none exists */
    snprintf(prof.guid, sizeof prof.guid, "%s", guid);
    snprintf(prof.sdl_mapping, sizeof prof.sdl_mapping, "%s", mapping);
    if (realmrun_map_profile_save(&prof) != REALMRUN_OK) {
        fprintf(stderr, "map-controller: could not save the profile "
                        "(is $XDG_CONFIG_HOME or $HOME set?)\n");
        goto cleanup;
    }

    char path[REALMRUN_MAP_PATH_MAX];
    if (realmrun_map_profile_path(guid, path, sizeof path))
        printf("\nmap-controller: saved %s\n", path);
    else
        printf("\nmap-controller: mapping applied and saved.\n");
    rc = 0;

cleanup:
    SDL_JoystickClose(js);
    if (win)
        SDL_DestroyWindow(win);
    return rc;
}
