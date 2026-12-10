/* SPDX-License: GPL-3.0-or-later
 *
 * vim1s_idlequit - LD_PRELOAD measurement helper for headless board runs
 * (docs/VIM1S.md L5b rows 1/5/8/17): pushes SDL_QUIT after a delay so the
 * engine exits through its normal cleanup path and prints its --stats
 * summary. Without it a dummy-driver run has no input source to quit with
 * and would have to be killed, losing the counters.
 *
 * Build (aarch64 cross; SDL2 .so pulled from the board, see docs/VIM1S.md
 * "L5b SDL2 layer"):
 *   aarch64-linux-gnu-gcc -Os -shared -fPIC -Wall -Wextra \
 *       -I/usr/include/SDL2 -o vim1s_idlequit.so tools/vim1s_idlequit.c \
 *       -L<vim1s-sdlroot>/lib -lSDL2 -lpthread
 *
 * Run on the board:
 *   LD_PRELOAD=./vim1s_idlequit.so SDL_IDLEQUIT_SECS=15 \
 *       ./realmrun --no-audio --stats
 */
#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <SDL.h>

static void *idlequit_thread(void *unused)
{
    (void)unused;
    int secs = 15;
    const char *env = getenv("SDL_IDLEQUIT_SECS");
    if (env && *env) {
        int v = atoi(env);
        if (v > 0)
            secs = v;
    }
    for (int i = 0; i < secs; i++)
        sleep(1);

    /* Resolve SDL_PushEvent at runtime instead of linking -lSDL2: a
     * libSDL2-linked preload drags libSDL2 into the early loader scope,
     * where GLIBC_2.38-tagged symbols fail to relocate on the musl-host
     * Buildroot image even though the shipped glibc 2.41 runtime exports
     * them (engine-side dependency loading relocates the same library
     * fine). dlopen(RTLD_NOLOAD) returns the already-relocated library. */
    void *sdl = dlopen("libSDL2-2.0.so.0", RTLD_LAZY | RTLD_NOLOAD);
    if (!sdl)
        sdl = dlopen("libSDL2-2.0.so.0", RTLD_LAZY);
    if (!sdl) {
        fprintf(stderr, "vim1s_idlequit: cannot load libSDL2: %s\n",
                dlerror());
        return NULL;
    }
    int (*push)(SDL_Event *) =
        (int (*)(SDL_Event *))dlsym(sdl, "SDL_PushEvent");
    if (!push)
        return NULL;
    SDL_Event ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = SDL_QUIT;
    push(&ev);
    return NULL;
}

__attribute__((constructor)) static void idlequit_init(void)
{
    pthread_t t;
    if (pthread_create(&t, NULL, idlequit_thread, NULL) == 0)
        pthread_detach(t);
}
