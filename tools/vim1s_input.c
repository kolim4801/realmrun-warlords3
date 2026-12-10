/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * vim1s_input - LD_PRELOAD input injector for headless board sessions
 * (docs/VIM1S.md L5b rows 2/6/18): pushes synthetic SDL keyboard events
 * (arrow-key holds for map scroll, repeated ENTER taps to end turns and
 * confirm the hand-over banner) plus SDL_QUIT after a delay, so a kmsdrm
 * run without a physical keyboard still exercises the engine's real SDL
 * event path and exits cleanly through --stats.
 *
 * The board's Buildroot kernel has no uinput (no /dev/uinput, no modules
 * tree), so kernel-level injection is not an option on this image; events
 * are injected at the SDL API boundary instead - same code path in the
 * engine, minus the evdev layer.
 *
 * Build (aarch64 cross; SDL2 .so pulled from the board, see docs/VIM1S.md
 * "L5b SDL2 layer", same recipe as tools/vim1s_idlequit.c):
 *   aarch64-linux-gnu-gcc -Os -shared -fPIC -Wall -Wextra \
 *       -I/usr/include/SDL2 -o vim1s_input.so tools/vim1s_input.c \
 *       -L<vim1s-sdlroot>/lib -lSDL2 -lpthread
 *
 * Run on the board (env-driven, inert when none of the vars is set):
 *   SDL_INPUT_HOLD=right:2500:17500        hold RIGHT from 2.5 s to 17.5 s
 *   SDL_INPUT_HOLD=right:2500:17500:100    ...as OS-style repeats (100 ms):
 *                                           without repeats a press steps the
 *                                           map scroll exactly one tile (the
 *                                           engine's key scroll is
 *                                           repeat-driven), so per-tick scroll
 *                                           presents need the repeat chain
 *   SDL_INPUT_TAPS=return:1500:20:1000     20 ENTER taps from 1.5 s, 1 / s
 *   SDL_INPUT_TAPS=a:1500:2:700,b:3600:32:100  comma list: multiple tap chains
 *                                               in one run (e.g. 2x ENTER to
 *                                               clear banner+modals, then 32x
 *                                               EQUALS to zoom in so the map
 *                                               outlives the 640px view)
 *   SDL_INPUT_QUIT_MS=20000                push SDL_QUIT at 20 s
 *   LD_PRELOAD=./vim1s_input.so ./realmrun --scenario <dir> --stats
 */
#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <SDL.h>

/* SDL2 is resolved at runtime via dlopen(RTLD_NOLOAD) + dlsym instead of a
 * -lSDL2 DT_NEEDED: on the fresh musl Buildroot image a preload library that
 * links libSDL2 hits the early preload-phase relocation trap (GLIBC_2.38-
 * tagged imports report "symbol not found" even though the shipped glibc
 * 2.41 exports them - same fix as tools/vim1s_idlequit.c). */

#define INPUT_MAX_EVENTS 512

typedef struct {
    long at_ms;       /* when to push it, relative to .so load */
    Uint32 type;      /* SDL_KEYDOWN or SDL_KEYUP */
    SDL_Keycode key;  /* keysym.sym (what the engine's loop switches on) */
    Uint8 repeat;     /* 0 for the initial press, 1 for OS-style repeats */
} input_event;

static long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

static void sleep_until(long deadline_ms)
{
    struct timespec ts = { deadline_ms / 1000L,
                           (deadline_ms % 1000L) * 1000000L };
    clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL);
}

/* Named keys the session loop reacts to (src/platform/sdl_loop.c). */
static int parse_key(const char *name, SDL_Keycode *out)
{
    static const struct { const char *name; SDL_Keycode key; } keys[] = {
        { "left",   SDLK_LEFT },   { "right",  SDLK_RIGHT },
        { "up",     SDLK_UP },     { "down",   SDLK_DOWN },
        { "return", SDLK_RETURN }, { "space",  SDLK_SPACE },
        { "escape", SDLK_ESCAPE }, { "tab",    SDLK_TAB },
        { "p",      SDLK_p },      { "minus",  SDLK_MINUS },
        { "equals", SDLK_EQUALS },
    };
    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
        if (strcmp(name, keys[i].name) == 0) {
            *out = keys[i].key;
            return 0;
        }
    }
    return -1;
}

/* Parse "key:start_ms:count:interval_ms" and append 2*count events.
 * The env var may hold a comma-separated list of such specs (worked in
 * order): SDL_INPUT_TAPS="return:1500:2:700,equals:3500:32:100". */
static int add_taps(const char *spec, input_event *ev, int *n)
{
    char buf[512];
    snprintf(buf, sizeof(buf), "%s", spec);
    char *save = NULL;
    for (char *one = strtok_r(buf, ",", &save); one;
         one = strtok_r(NULL, ",", &save)) {
        char spec_buf[128];
        char *ssave = NULL;
        snprintf(spec_buf, sizeof(spec_buf), "%s", one);
        char *key = strtok_r(spec_buf, ":", &ssave);
        char *start_s = strtok_r(NULL, ":", &ssave);
        char *count_s = strtok_r(NULL, ":", &ssave);
        char *every_s = strtok_r(NULL, ":", &ssave);
        if (!key || !start_s || !count_s || !every_s)
            return -1;
        SDL_Keycode code;
        if (parse_key(key, &code) != 0)
            return -1;
        long start = strtol(start_s, NULL, 10);
        int count = atoi(count_s);
        long every = strtol(every_s, NULL, 10);
        if (start < 0 || count < 1 || every < 100)
            return -1;
        for (int i = 0; i < count; i++) {
            long t = start + i * every;
            if (*n + 2 > INPUT_MAX_EVENTS)
                return -1;
            ev[(*n)++] = (input_event){ t, SDL_KEYDOWN, code, 0 };
            ev[(*n)++] = (input_event){ t + 80, SDL_KEYUP, code, 0 };
        }
    }
    return 0;
}

/* Parse "key:down_ms:up_ms[:repeat_ms]" and append press+release. With
 * repeat_ms > 0 the press is followed by synthetic OS-style key repeats
 * (KEYDOWN with repeat=1, exactly what SDL synthesises from evdev repeats)
 * every repeat_ms until up_ms — the engine's key scroll is repeat-driven
 * (map_scroll key_repeat_event_driven), so a repeatless press steps a
 * single tile and stops. repeat_ms = 100 matches the 100 ms scroll tick. */
static int add_hold(const char *spec, input_event *ev, int *n)
{
    char buf[128];
    char *save = NULL;
    snprintf(buf, sizeof(buf), "%s", spec);
    char *key = strtok_r(buf, ":", &save);
    char *down_s = strtok_r(NULL, ":", &save);
    char *up_s = strtok_r(NULL, ":", &save);
    char *rep_s = strtok_r(NULL, ":", &save);
    if (!key || !down_s || !up_s)
        return -1;
    SDL_Keycode code;
    if (parse_key(key, &code) != 0)
        return -1;
    long down = strtol(down_s, NULL, 10);
    long up = strtol(up_s, NULL, 10);
    long rep = rep_s ? strtol(rep_s, NULL, 10) : 0;
    if (down < 0 || up <= down || rep < 0)
        return -1;
    if (rep == 0) {
        if (*n + 2 > INPUT_MAX_EVENTS)
            return -1;
        ev[(*n)++] = (input_event){ down, SDL_KEYDOWN, code, 0 };
        ev[(*n)++] = (input_event){ up, SDL_KEYUP, code, 0 };
        return 0;
    }
    for (long t = down; t < up; t += rep) {
        /* keep one slot for the trailing KEYUP below */
        if (*n + 2 > INPUT_MAX_EVENTS)
            return -1;
        ev[(*n)++] = (input_event){ t, SDL_KEYDOWN, code,
                                    t > down ? 1u : 0u };
    }
    ev[(*n)++] = (input_event){ up, SDL_KEYUP, code, 0 };
    return 0;
}

static int cmp_events(const void *a, const void *b)
{
    const input_event *ea = a, *eb = b;
    return (ea->at_ms > eb->at_ms) - (ea->at_ms < eb->at_ms);
}

static void *input_thread(void *unused)
{
    (void)unused;
    /* Wait for libSDL2 (an engine DT_NEEDED, so it is already loaded once
     * the main binary starts) and resolve the two entry points lazily. */
    int (*push_event)(SDL_Event *) = NULL;

    for (int i = 0; i < 100; i++) {
        void *sdl = dlopen("libSDL2-2.0.so.0", RTLD_LAZY | RTLD_NOLOAD);
        if (sdl) {
            push_event = (int (*)(SDL_Event *))dlsym(sdl, "SDL_PushEvent");

            break;
        }
        usleep(20000); /* 100 x 20 ms = 2 s cap */
    }
    if (!push_event)
        return NULL; /* engine never loaded SDL2; stay inert */

    input_event ev[INPUT_MAX_EVENTS];
    int n = 0;
    const char *hold = getenv("SDL_INPUT_HOLD");
    const char *taps = getenv("SDL_INPUT_TAPS");
    const char *quit = getenv("SDL_INPUT_QUIT_MS");
    /* the runner exports all three vars (empty when unused) - treat empty
     * strings as unset so the QUIT timer still arms. */
    if (hold && !*hold) hold = NULL;
    if (taps && !*taps) taps = NULL;
    if (quit && !*quit) quit = NULL;
    if (!hold && !taps && !quit)
        return NULL; /* nothing asked for; stay inert */
    if (hold && add_hold(hold, ev, &n) != 0) {
        fprintf(stderr, "vim1s_input: bad SDL_INPUT_HOLD\n");
        return NULL;
    }
    if (taps && add_taps(taps, ev, &n) != 0) {
        fprintf(stderr, "vim1s_input: bad SDL_INPUT_TAPS\n");
        return NULL;
    }
    qsort(ev, (size_t)n, sizeof(ev[0]), cmp_events);

    const long t0 = now_ms();
    for (int i = 0; i < n; i++) {
        sleep_until(t0 + ev[i].at_ms);
        SDL_Event e;
        SDL_zero(e);
        e.type = ev[i].type;
        e.key.state = ev[i].type == SDL_KEYDOWN ? SDL_PRESSED : SDL_RELEASED;
        e.key.repeat = ev[i].repeat;
        e.key.keysym.sym = ev[i].key;
        push_event(&e);
    }
    if (quit && *quit) {
        long at = strtol(quit, NULL, 10);
        if (at > 0) {
            sleep_until(t0 + at);
            SDL_Event e;
            SDL_zero(e);
            e.type = SDL_QUIT;
            push_event(&e);
        }
    }
    return NULL;
}

__attribute__((constructor)) static void input_init(void)
{
    pthread_t t;
    if (pthread_create(&t, NULL, input_thread, NULL) == 0)
        pthread_detach(t);
}
