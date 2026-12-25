/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * vim1s_sw_probe.c — L5b wayland software-path Mesa attribution probe.
 *
 * Answers the open CHECKLIST question (2026-11-09 attribution follow-up): who
 * loads libEGL/libgallium/libLLVM when the engine runs as an SDL `wayland`
 * client with the `software` render driver — the SDL wayland *video* init /
 * plain-window creation, or the GLES2 renderer attempt (engine's
 * create_renderer forces the "opengles2" render driver first)?
 *
 * Modes (argv[1]):
 *   sw      — SDL_Init -> window (no SDL_WINDOW_OPENGL) -> software renderer
 *             (hint+flag), then a GLES2 attempt on a second window LAST as the
 *             counterprobe. Phases print which Mesa libs are mapped in
 *             /proc/self/maps, so the loading step is unambiguous.
 *   envhint — mimics the pre-fix engine verbatim: SDL_SetHint(RENDER_DRIVER,
 *             "opengles2") + SDL_CreateRenderer(ACCELERATED) while the
 *             environment carries SDL_RENDER_DRIVER=software (what
 *             /root/run_wl.sh REN=software did). Prints the renderer that
 *             actually got selected — settles whether the earlier
 *             "software-wayland" row was really the software renderer.
 *   surface — no SDL_CreateRenderer at all: tests the raw window-surface path
 *             (SDL_GetWindowSurface + SDL_UpdateWindowSurface) that SDL2's
 *             software render driver presents through.
 *
 * Build (cross, against the board Debian SDL2 2.30.0 sysroot):
 *   aarch64-linux-gnu-gcc -O2 -Wall -Wextra -o sw_probe tools/vim1s_sw_probe.c \
 *     -I/srv/storage/tmp/vim1s-sdlroot/include/SDL2 \
 *     -L/srv/storage/tmp/vim1s-sdlroot/lib -lSDL2 -Wl,--allow-shlib-undefined
 * Run inside the matched-image chroot with the wayland-0 socket bind
 * (see docs/VIM1S.md wayland-client session log): SDL_VIDEODRIVER=wayland
 * XDG_RUNTIME_DIR=/tmp/wl WAYLAND_DISPLAY=wayland-0 ./sw_probe <mode>
 */
#include <SDL.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int maps_have(const char *needle)
{
    FILE *f = fopen("/proc/self/maps", "r");
    char line[512];
    if (!f)
        return -1;
    while (fgets(line, sizeof line, f)) {
        if (strstr(line, needle)) {
            fclose(f);
            return 1;
        }
    }
    fclose(f);
    return 0;
}

/* Lib basenames as installed in the board Debian tree (partial match keeps it
 * version-agnostic: libEGL.so.1, libgallium-24.x.so, libLLVM-20.so.1 ...). */
static void phase(const char *tag)
{
    printf("%-26s EGL=%d gallium=%d LLVM=%d SDL2=%d\n", tag,
           maps_have("libEGL"), maps_have("libgallium"), maps_have("libLLVM"),
           maps_have("libSDL2"));
    fflush(stdout);
}

static void vm(const char *tag)
{
    FILE *f = fopen("/proc/self/status", "r");
    char line[128];
    printf("%-26s", tag);
    if (f) {
        while (fgets(line, sizeof line, f))
            if (!strncmp(line, "VmHWM", 5) || !strncmp(line, "VmRSS", 5))
                printf(" %s", line + strcspn(line, "0123456789"));
        fclose(f);
    }
    printf("\n");
    fflush(stdout);
}

static void renderer_name(SDL_Renderer *r, const char *tag)
{
    SDL_RendererInfo ri;
    if (r && SDL_GetRendererInfo(r, &ri) == 0)
        printf("%-26s renderer=%s\n", tag, ri.name ? ri.name : "?");
    else
        printf("%-26s renderer=NONE (%s)\n", tag, SDL_GetError());
    fflush(stdout);
}

int main(int argc, char **argv)
{
    const char *mode = argc > 1 ? argv[1] : "sw";

    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        fprintf(stderr, "sw_probe: SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }
    phase("after_SDL_Init_VIDEO");

    SDL_Window *win = SDL_CreateWindow("sw_probe", SDL_WINDOWPOS_UNDEFINED,
                                       SDL_WINDOWPOS_UNDEFINED, 640, 480, 0u);
    if (!win) {
        fprintf(stderr, "sw_probe: SDL_CreateWindow failed: %s\n", SDL_GetError());
        return 1;
    }
    phase("after_CreateWindow"); /* plain window, no SDL_WINDOW_OPENGL */

    SDL_Renderer *r = NULL;
    if (!strcmp(mode, "surface")) {
        /* No SDL_CreateRenderer at all: the raw window-surface path
         * (SDL_GetWindowSurface + fill + SDL_UpdateWindowSurface) the
         * SDL software render driver presents through. If this stays
         * Mesa-free, an engine surface-present mode can dodge the stack. */
        SDL_Surface *s = SDL_GetWindowSurface(win);
        if (!s) {
            fprintf(stderr, "sw_probe: SDL_GetWindowSurface failed: %s\n", SDL_GetError());
            SDL_DestroyWindow(win);
            SDL_Quit();
            return 1;
        }
        SDL_FillRect(s, NULL, SDL_MapRGB(s->format, 32, 64, 128));
        SDL_UpdateWindowSurface(win);
        phase("after_UpdateWindowSurface");
        vm("vm_surface_path");
        sleep(8);
        SDL_DestroyWindow(win);
        SDL_Quit();
        return 0;
    }
    if (!strcmp(mode, "envhint")) {
        /* Exact pre-fix engine code path (src/platform/sdl_loop.c create_renderer)
         * with SDL_RENDER_DRIVER=software in the environment. */
        SDL_SetHint(SDL_HINT_RENDER_DRIVER, "opengles2");
        r = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED);
        renderer_name(r, "envhint_create");
        phase("after_envhint_renderer");
    } else {
        /* Software forced first — no GLES2 attempt before it. */
        SDL_SetHint(SDL_HINT_RENDER_DRIVER, "software");
        r = SDL_CreateRenderer(win, -1, SDL_RENDERER_SOFTWARE);
        renderer_name(r, "software_create");
        phase("after_software_renderer");
    }
    if (!r) {
        SDL_DestroyWindow(win);
        SDL_Quit();
        return 1;
    }

    SDL_RenderClear(r);
    SDL_RenderPresent(r);
    phase("after_first_present");

    vm("vm_software_path");
    sleep(8); /* window for a manual smaps grab, if wanted */

    if (!strcmp(mode, "sw")) {
        /* Counterprobe LAST: does a GLES2 renderer attempt load the stack? */
        SDL_Window *w2 = SDL_CreateWindow("sw_probe2", SDL_WINDOWPOS_UNDEFINED,
                                          SDL_WINDOWPOS_UNDEFINED, 640, 480, 0u);
        SDL_SetHint(SDL_HINT_RENDER_DRIVER, "opengles2");
        SDL_Renderer *r2 = w2 ? SDL_CreateRenderer(w2, -1, SDL_RENDERER_ACCELERATED) : NULL;
        renderer_name(r2, "gles2_attempt");
        phase("after_gles2_attempt");
        if (r2)
            SDL_DestroyRenderer(r2);
        if (w2)
            SDL_DestroyWindow(w2);
        vm("vm_after_gles2");
    }

    SDL_DestroyRenderer(r);
    SDL_DestroyWindow(win);
    SDL_Quit();
    return 0;
}
