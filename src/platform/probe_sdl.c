/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "probe_sdl.h"

#include "sdl_controller.h"

#include <SDL.h>
#include <stdio.h>
#include <string.h>

void realmrun_probe_fill_sdl(realmrun_probe *p)
{
    if (!p) return;
    p->sdl_present = 1;

    /* Bring up only the subsystems we need that are not already running, and
     * remember which ones we started so SDL is left exactly as we found it
     * (this may run before or after the engine's own SDL_Init). */
    const Uint32 want_video = SDL_INIT_VIDEO;
    const Uint32 want_gc = SDL_INIT_GAMECONTROLLER;
    Uint32 started = 0;

    if (!(SDL_WasInit(want_video) & want_video)) {
        if (SDL_InitSubSystem(want_video) == 0) started |= want_video;
    }

    /* --- 2D render drivers (D-019 wants an "opengles2" one on ARM) --- */
    int nrd = SDL_GetNumRenderDrivers();
    for (int i = 0; i < nrd && p->renderer_count < REALMRUN_PROBE_RENDERERS_MAX; i++) {
        SDL_RendererInfo info;
        if (SDL_GetRenderDriverInfo(i, &info) != 0 || !info.name) continue;
        snprintf(p->renderers[p->renderer_count], REALMRUN_PROBE_NAME_MAX, "%s", info.name);
        if (strcmp(info.name, "opengles2") == 0) p->opengles2_available = 1;
        p->renderer_count++;
    }

    /* --- displays: size + rotation --- */
    int nd = SDL_GetNumVideoDisplays();
    for (int i = 0; i < nd && p->display_count < REALMRUN_PROBE_DISPLAYS_MAX; i++) {
        realmrun_probe_display *d = &p->displays[p->display_count];
        d->index = i;
        d->w = 0;
        d->h = 0;
        d->rotation = -1;
        SDL_DisplayMode mode;
        if (SDL_GetDesktopDisplayMode(i, &mode) == 0) {
            d->w = mode.w;
            d->h = mode.h;
        }
#if SDL_VERSION_ATLEAST(2, 0, 9)
        /* SDL exposes an orientation, not an absolute angle; map the four known
         * orientations to the nearest degree value the installer expects, and
         * leave rotation at -1 ("unknown") when SDL cannot tell. */
        switch (SDL_GetDisplayOrientation(i)) {
        case SDL_ORIENTATION_LANDSCAPE:         d->rotation = 0;   break;
        case SDL_ORIENTATION_PORTRAIT:          d->rotation = 90;  break;
        case SDL_ORIENTATION_LANDSCAPE_FLIPPED: d->rotation = 180; break;
        case SDL_ORIENTATION_PORTRAIT_FLIPPED:  d->rotation = 270; break;
        case SDL_ORIENTATION_UNKNOWN:
        default:                                d->rotation = -1;  break;
        }
#endif
        p->display_count++;
    }

    /* --- touch devices (authoritative count, via SDL) --- */
    int nt = SDL_GetNumTouchDevices();
    if (nt > 0) p->touch_devices = nt;

    /* --- game controllers (mapped joysticks only) --- */
    if (!(SDL_WasInit(want_gc) & want_gc)) {
        if (SDL_InitSubSystem(want_gc) == 0) started |= want_gc;
    }
    if (SDL_WasInit(want_gc) & want_gc) {
        /* Load the user/system mapping db (never bundled, LEGAL §6) so pads only
         * supported via a mapping are recognised by SDL_IsGameController() below.
         * A missing db is fine; load failures are not an error for a probe. */
        char db[1024];
        if (realmrun_sdl_controller_locate_db(db, sizeof db))
            realmrun_sdl_controller_load_db(db);

        int njoy = SDL_NumJoysticks();
        int ctrls = 0;
        for (int i = 0; i < njoy; i++)
            if (SDL_IsGameController(i)) ctrls++;
        p->controllers = ctrls;
    }

    if (started) SDL_QuitSubSystem(started);
}
