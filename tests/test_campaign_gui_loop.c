/* SPDX-License-Identifier: GPL-3.0-or-later */
/* P2-CAMPAIGN-GUI-LOOP-TEST: headless regression for the episode-reopen loop
 * (commit "sdl: in-process next-episode reopen after campaign endgame win").
 *
 * Drives the REAL SDL front-end loop (realmrun_sdl_loop_run) in-process on the
 * SDL dummy video + software renderer drivers, exactly like a human player:
 *   setup screen -> forced endgame win -> endgame ack -> (no cutscene) ->
 *   in-process reopen of the NEXT episode's setup screen -> episode 2 start.
 *
 * Scriptable events: a helper thread pushes SDL events (SDL_PushEvent wakes
 * every SDL_WaitEventTimeout the loop blocks in) keyed on the loop's phase
 * observer (realmrun_sdl_loop_set_phase_observer), so each scripted input
 * fires at a deterministic phase transition - no timing races.
 *
 * Forced endgame win: the setup screen's victory cycler is clicked twice
 * (STANDARD -> TURN LIMIT -> GOLD AMOUNT, default 10000) and the loop opts
 * start every side with a 10000 treasury, so the built-in GOLD condition is
 * satisfied from turn 1 and the FIRST end-turn Ctrl+E press resolves side 1
 * (the human KMT seat, lowest id) as the winner - no combat scripting.
 *
 * Verifies:
 *   A. reopen walk  - reopen happens in-process (2nd setup phase, next
 *      episode's scenario dir), NO main-menu re-entry, RRCP progress advanced
 *      to episode 1, and the carried treasury APPLIED onto episode 2 (a fresh
 *      episode-2 start would hold exactly start_treasury; the carry adds the
 *      episode-1 winner treasury on top -> >= 2x start_treasury), read back
 *      from the quit save via the real session-load path.
 *   B. quit abort   - SDL_QUIT (window close) during the endgame screen:
 *      progress persists (win is banked) but NO reopen / no 2nd setup; the
 *      run still exits cleanly. (A real SMK cutscene needs decodable game
 *      data + a live audio device; without them the cutscene phase is a
 *      documented graceful no-op, so the reachable abort seam here is the
 *      endgame-quit path guarded by the same g_endgame_quit check that
 *      blocks the cutscene chain in sdl_campaign_advance_win.)
 *   C. cutscene quit abort (P2-CUTSCENE-QUIT-SEAM) - the fixture ships
 *      INTRO.SMK in episode 2's scenario dir, the loop gets a dummy audio
 *      device, and the harness injects a SYNTHETIC movie backend
 *      (realmrun_sdl_loop_set_movie_backend), so the between-episodes
 *      cutscene really PLAYS (one long frame); SDL_QUIT during playback
 *      sets g_campaign_movie_quit: NO reopen / no 2nd setup, win stays
 *      banked, the run still exits cleanly.
 *
 * Synthetic invented fixture bytes only (D-006 / LEGAL 5), per the
 * test_campaign_smoke.c S-M4-01d recipe reshaped into the GUI data layout
 * (CAMPAIGN/<name>/CAMPAIGN.DAT + SCENARIO/<code>/ under one data root). */
#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE
#include "test_util.h"

#include <errno.h>
#include <pthread.h>
#include <SDL.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include "../src/platform/sdl_loop.h"
#include "../src/platform/sdl_audio.h"
#include "../src/core/movie.h"
#include "../src/core/options.h"
#include "../src/core/campaign.h"
#include "../src/core/campaign_game.h"
#include "../src/core/city.h"
#include "../src/core/frontend_session.h"
#include "../src/core/scenario.h"
#include "../src/core/vfs.h"

/* ---- fixture (GUI data layout, invented bytes) --------------------------- */

#define GW 8
#define GH 8
#define GSTRIDE 8
#define GMAP_FILE (REALMRUN_MAP_HEADER + GSTRIDE * GH * REALMRUN_MAP_CELL)

static void put_u16le(uint8_t *buf, size_t off, uint16_t v)
{
    buf[off + 0] = (uint8_t)(v & 0xFF);
    buf[off + 1] = (uint8_t)(v >> 8);
}

static void put_slot(uint8_t *buf, size_t off, const char *s)
{
    size_t n = strlen(s);
    memcpy(buf + off, s, n);
    buf[off + n] = 0x00;
}

static void mkpath(const char *dir, const char *rel)
{
    char path[1400];
    snprintf(path, sizeof(path), "%s/%s", dir, rel);
    /* recursive: create every missing parent (mkdir is not) */
    for (char *p = path + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(path, 0755) != 0 && errno != EEXIST) { /* keep going */ }
            *p = '/';
        }
    }
    if (mkdir(path, 0755) != 0 && errno != EEXIST) { /* ignore EEXIST */ }
}

static void write_file(const char *dir, const char *rel,
                       const uint8_t *data, size_t len)
{
    char path[1200];
    snprintf(path, sizeof(path), "%s/%s", dir, rel);
    FILE *f = fopen(path, "wb");
    if (!f) { fprintf(stderr, "fixture setup failed: %s\n", path); exit(2); }
    if (len) fwrite(data, 1, len, f);
    fclose(f);
}

static void build_map(uint8_t *buf)
{
    memset(buf, 0, GMAP_FILE);
    put_u16le(buf, 0, GW);
    put_u16le(buf, 2, GH);
    put_u16le(buf, 4, GSTRIDE);
    put_u16le(buf, 6, 3);
    put_u16le(buf, 8, GSTRIDE * GH);
    put_u16le(buf, 10, REALMRUN_MAP_MINI_H);
    put_u16le(buf, 12, REALMRUN_MAP_MINI_W);
}

static void build_city_record(uint8_t *r, const char *name, uint16_t x, uint16_t y,
                              int side, uint8_t income, const char *tag)
{
    memset(r, 0, REALMRUN_CITY_STRIDE);
    if (name) { size_t n = strlen(name); memcpy(r, name, n); }
    put_u16le(r, REALMRUN_CITY_X, x);
    put_u16le(r, REALMRUN_CITY_Y, y);
    r[REALMRUN_CITY_OFF_DEFENCE] = 100;
    r[REALMRUN_CITY_OFF_LEVEL]   = 2;
    r[REALMRUN_CITY_OFF_INCOME]  = income;
    r[REALMRUN_CITY_OFF_STYLE]   = 0;
    r[REALMRUN_CITY_OFF_OWNER]   = (uint8_t)side;
    if (tag) {
        size_t n = strlen(tag);
        memcpy(r + REALMRUN_CITY_OFF_PROD, tag, n);
    }
}

/* One episode scenario (2 active sides + 1 neutral city), written into both
 * the data root's SCENARIO/ (GUI episode resolution) and the campaign dir's
 * SCENARIO/ (core campaign_game_init vfs, like the smoke fixture). */
static void build_scenario(const char *root, const char *dirname)
{
    uint8_t mapbuf[GMAP_FILE];
    build_map(mapbuf);

    const int N = 3;
    size_t clen = 2 + (size_t)N * REALMRUN_CITY_STRIDE;
    uint8_t *city = calloc(1, clen);
    put_u16le(city, 0, (uint16_t)N);
    build_city_record(city + 2 + 0 * REALMRUN_CITY_STRIDE, "Alpha", 1, 1, 1, 10, "foot");
    build_city_record(city + 2 + 1 * REALMRUN_CITY_STRIDE, "Bravo", 6, 6, 2, 20, "rider");
    build_city_record(city + 2 + 2 * REALMRUN_CITY_STRIDE, "Nezz",  3, 3, REALMRUN_SIDE_NEUTRAL, 5, "foot");

    uint8_t sides[REALMRUN_SIDES_SIZE];
    memset(sides, 0, sizeof(sides));
    sides[1 * REALMRUN_SIDES_RECORD] = 1; /* slot 1 active (human seat) */
    sides[2 * REALMRUN_SIDES_RECORD] = 1; /* slot 2 active (AI seat) */

    const char *roots[2];
    roots[0] = root;                            /* data root */
    char camp_dir[1200];
    snprintf(camp_dir, sizeof(camp_dir), "%s/CAMPAIGN/GLGUI", root);
    roots[1] = camp_dir;                        /* campaign-local copy */
    for (size_t r = 0; r < 2; r++) {
        char f[256];
        mkpath(roots[r], "SCENARIO");
        snprintf(f, sizeof(f), "SCENARIO/%s", dirname);
        mkpath(roots[r], f);
        snprintf(f, sizeof(f), "SCENARIO/%s/MAP.DAT", dirname);
        write_file(roots[r], f, mapbuf, sizeof(mapbuf));
        snprintf(f, sizeof(f), "SCENARIO/%s/CITY.DAT", dirname);
        write_file(roots[r], f, city, clen);
        snprintf(f, sizeof(f), "SCENARIO/%s/SIDES.DAT", dirname);
        write_file(roots[r], f, sides, sizeof(sides));
    }
    free(city);
}

/* Minimal valid 640x480 8-bit PCX (RLE, runs capped at 63) so the session
 * loads MAINSCR.PCX and runs the FRAMED HUD path. The P2-ENDGAME-FALLBACK
 * walk omits it: the art-less fallback end-turn must run the SAME endgame
 * check (procedural endgame screen + campaign advance). */
static void build_mainscr_pcx(const char *data_dir)
{
    const uint16_t H = 480, BPL = 640;
    size_t cap = 128 + (size_t)H * ((BPL / 63) + 1) * 2 + 769 + 64;
    uint8_t *b = calloc(cap, 1);
    size_t n = 0;
    b[n++] = 0x0A; b[n++] = 5; b[n++] = 1; b[n++] = 8; /* hdr, RLE, 8bpp */
    b[n++] = 0; b[n++] = 0; b[n++] = 0; b[n++] = 0;    /* xmin, ymin */
    b[n++] = 639 & 0xFF; b[n++] = 639 >> 8;            /* xmax */
    b[n++] = 479 & 0xFF; b[n++] = 479 >> 8;            /* ymax */
    b[n++] = 300 & 0xFF; b[n++] = 300 >> 8;            /* hdpi */
    b[n++] = 300 & 0xFF; b[n++] = 300 >> 8;            /* vdpi */
    n += 48;                                           /* colormap */
    b[n++] = 0; b[n++] = 1;                            /* reserved, planes */
    b[n++] = (uint8_t)BPL; b[n++] = (uint8_t)(BPL >> 8);
    b[n++] = 1; b[n++] = 0;                            /* palette info */
    b[n++] = 0; b[n++] = 0;                            /* hscreen size */
    b[n++] = 0; b[n++] = 0;                            /* vscreen size */
    n += 54;                                           /* filler to 128 */
    for (uint16_t y = 0; y < H; y++) {
        size_t left = BPL;
        while (left > 0) {
            size_t chunk = left > 63 ? 63 : left;
            b[n++] = (uint8_t)(0xC0 | chunk);
            b[n++] = (uint8_t)(y & 0x3F); /* safe run value */
            left -= chunk;
        }
    }
    b[n++] = 0x0C;
    for (int i = 0; i < 768; i++) b[n++] = (uint8_t)i;
    mkpath(data_dir, "PICTS");
    write_file(data_dir, "PICTS/MAINSCR.PCX", b, n);
    free(b);
}

/* <tmp>/data with CAMPAIGN/GLGUI/CAMPAIGN.DAT (2 episodes sq0/sq1) and both
 * episode scenarios. out_data_dir/out_scn0/out_scn1/out_save get paths.
 * with_mainscr: also write PICTS/MAINSCR.PCX (FRAMED HUD path); 0 keeps the
 * fixture art-less so the fallback end-turn path is exercised.
 * with_intro: also write SCENARIO/SQ1/INTRO.SMK (content irrelevant — the
 * injected synthetic backend "decodes" it) so the post-win chain resolves
 * and plays the between-episodes cutscene. */
static void build_fixture(char *out_data_dir, size_t cap,
                          char *out_scn0, size_t s0,
                          char *out_scn1, size_t s1,
                          char *out_save, size_t sv,
                          int with_mainscr, int with_intro)
{
    /* honour $TMPDIR (set to the big disk on aio-rs); when unset fall back to the current directory - never /tmp (RAM tmpfs policy) */
    const char *tmp = getenv("TMPDIR");
    char tmpl[1200];
    snprintf(tmpl, sizeof(tmpl), "%s/realmrun-guiloop-XXXXXX",
             (tmp && *tmp) ? tmp : ".");
    char *dir = mkdtemp(tmpl);
    /* Fixture failure is fatal for the walk (same contract as write_file):
     * returning half-initialised paths would feed uninitialised buffers to
     * unlink()/session loads below. */
    if (!dir) { fprintf(stderr, "fixture mkdtemp failed\n"); exit(2); }

    snprintf(out_data_dir, cap, "%s/data", dir);
    mkdir(out_data_dir, 0755);
    mkpath(out_data_dir, "CAMPAIGN/GLGUI");

    build_scenario(out_data_dir, "SQ0");
    build_scenario(out_data_dir, "SQ1");
    if (with_mainscr)
        build_mainscr_pcx(out_data_dir);
    if (with_intro) {
        /* invented bytes only (D-006 / LEGAL 5): the file's PRESENCE in the
         * next episode's dir is what triggers the cutscene; the synthetic
         * backend ignores its content. */
        uint8_t smk[16] = {0};
        write_file(out_data_dir, "SCENARIO/SQ1/INTRO.SMK", smk, sizeof(smk));
    }

    uint8_t cam[REALMRUN_CAMPAIGN_SIZE];
    memset(cam, 0, sizeof(cam));
    put_slot(cam, REALMRUN_CAMPAIGN_OFF_CODE, "GLG1");
    put_slot(cam, REALMRUN_CAMPAIGN_OFF_TITLE, "Gui Loop Campaign");
    put_u16le(cam, REALMRUN_CAMPAIGN_OFF_COUNT, 2);
    put_slot(cam, REALMRUN_CAMPAIGN_OFF_TABLE_A + 0 * REALMRUN_CAMPAIGN_SLOT, "sq0");
    put_slot(cam, REALMRUN_CAMPAIGN_OFF_TABLE_A + 1 * REALMRUN_CAMPAIGN_SLOT, "sq1");
    put_slot(cam, REALMRUN_CAMPAIGN_OFF_REALM, "R1");
    char cdat[1400];
    snprintf(cdat, sizeof(cdat), "%s/CAMPAIGN/GLGUI/CAMPAIGN.DAT", out_data_dir);
    {
        FILE *f = fopen(cdat, "wb");
        if (!f) { fprintf(stderr, "fixture setup failed: %s\n", cdat); exit(2); }
        fwrite(cam, 1, sizeof(cam), f);
        fclose(f);
    }

    snprintf(out_scn0, s0, "%s/SCENARIO/SQ0", out_data_dir);
    snprintf(out_scn1, s1, "%s/SCENARIO/SQ1", out_data_dir);
    snprintf(out_save, sv, "%s/quit.rrgs", dir);
}

/* Recursive best-effort teardown in pure C (opendir/unlink/rmdir): never
 * spawns a shell, so a hostile $TMPDIR path can never inject commands. */
static void rm_rf_dir(const char *dir)
{
    DIR *d = opendir(dir);
    if (!d) {
        rmdir(dir);
        return;
    }
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0)
            continue;
        char sub[2400];
        snprintf(sub, sizeof(sub), "%s/%s", dir, de->d_name);
        struct stat st;
        if (stat(sub, &st) != 0)
            continue;
        if (S_ISDIR(st.st_mode))
            rm_rf_dir(sub);
        else
            unlink(sub);
    }
    closedir(d);
    rmdir(dir);
}

/* ---- phase recorder (loop thread -> script thread) ----------------------- */

typedef struct {
    pthread_mutex_t mu;
    pthread_cond_t  cv;
    char phase[24];
    char detail[512];
    int  count_menu, count_setup, count_session, count_endgame, count_reopen;
    int  count_cutscene;
    char last_setup_detail[512];
    char reopen_detail[512];
    char session_details[4][512];
    int  session_count_capped;
} harness;

static void harness_init(harness *h)
{
    memset(h, 0, sizeof(*h));
    pthread_mutex_init(&h->mu, NULL);
#if !defined(__APPLE__)
    pthread_condattr_t ca;
    pthread_condattr_init(&ca);
    pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);
    pthread_cond_init(&h->cv, &ca);
    pthread_condattr_destroy(&ca);
#else
    pthread_cond_init(&h->cv, NULL);
#endif
}

static void on_phase(void *user, const char *phase, const char *detail)
{
    harness *h = user;
    pthread_mutex_lock(&h->mu);
    snprintf(h->phase, sizeof(h->phase), "%s", phase ? phase : "");
    snprintf(h->detail, sizeof(h->detail), "%s", detail ? detail : "");
    if (strcmp(phase, "menu") == 0) h->count_menu++;
    else if (strcmp(phase, "setup") == 0) {
        h->count_setup++;
        snprintf(h->last_setup_detail, sizeof(h->last_setup_detail), "%s",
                 detail ? detail : "");
    } else if (strcmp(phase, "session") == 0) {
        h->count_session++;
        if (h->count_session <= 4) {
            snprintf(h->session_details[h->count_session - 1],
                     sizeof(h->session_details[0]), "%s", detail ? detail : "");
            h->session_count_capped = h->count_session;
        }
    } else if (strcmp(phase, "endgame") == 0) h->count_endgame++;
    else if (strcmp(phase, "cutscene") == 0) h->count_cutscene++;
    else if (strcmp(phase, "reopen") == 0) {
        h->count_reopen++;
        snprintf(h->reopen_detail, sizeof(h->reopen_detail), "%s",
                 detail ? detail : "");
    }
    pthread_cond_broadcast(&h->cv);
    pthread_mutex_unlock(&h->mu);
}

/* Waits until the phase counter `counter` reaches `want` (happens-after the
 * nth emission of that phase). 0 on success, -1 on timeout. */
static int wait_count(harness *h, int *counter, int want, int timeout_ms)
{
    struct timespec deadline;
    clock_gettime(CLOCK_MONOTONIC, &deadline);
    deadline.tv_sec += timeout_ms / 1000;
    deadline.tv_nsec += (long)(timeout_ms % 1000) * 1000000L;
    if (deadline.tv_nsec >= 1000000000L) {
        deadline.tv_sec += 1;
        deadline.tv_nsec -= 1000000000L;
    }
    pthread_mutex_lock(&h->mu);
    while (*counter < want) {
#ifdef __APPLE__
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        struct timespec rel_ts = {
            .tv_sec = deadline.tv_sec - now.tv_sec,
            .tv_nsec = deadline.tv_nsec - now.tv_nsec,
        };
        if (rel_ts.tv_nsec < 0) {
            rel_ts.tv_sec--;
            rel_ts.tv_nsec += 1000000000L;
        }
        int rc = ETIMEDOUT;
        if (rel_ts.tv_sec >= 0 && (rel_ts.tv_sec > 0 || rel_ts.tv_nsec > 0))
            rc = pthread_cond_timedwait_relative_np(&h->cv, &h->mu, &rel_ts);
#else
        int rc = pthread_cond_timedwait(&h->cv, &h->mu, &deadline);
#endif
        if (rc != 0) {
            pthread_mutex_unlock(&h->mu);
            return -1;
        }
    }
    pthread_mutex_unlock(&h->mu);
    return 0;
}

/* ---- script thread: scripted SDL input keyed on phase transitions -------- */

/* P2-CUTSCENE-QUIT-SEAM: synthetic movie backend injected via
 * realmrun_sdl_loop_set_movie_backend. Emits exactly ONE 640x480 INDEX8 frame
 * with a 60 s duration, then EOF: sdl_movie_phase presents once and blocks in
 * SDL_WaitEventTimeout for the rest of the "clip", so the cutscene stays
 * playing until the script thread pushes SDL_QUIT — exactly the abort walk C
 * verifies. The backend ignores the file content; only its presence matters. */
static uint8_t fake_palette[768];
static uint8_t fake_pixels[REALMRUN_MOVIE_PIXELS];
static int fake_frames; /* frames delivered by the LAST injected playback */

static void fake_backend_reset(void)
{
    fake_frames = 0;
    for (unsigned i = 0; i < 256; i++)
        fake_palette[3 * i] = fake_palette[3 * i + 1] =
            fake_palette[3 * i + 2] = (uint8_t)i; /* deterministic ramp */
}

static int fake_available(void *user) { (void)user; return 1; }

static realmrun_err fake_open(void *user, const char *path, void **decoder)
{
    (void)user; (void)path;
    *decoder = (void *)1; /* non-NULL: realmrun_movie_open requires it */
    return REALMRUN_OK;
}

static realmrun_err fake_next(void *decoder, realmrun_movie_frame *frame,
                              int *has_frame, realmrun_movie_audio_sink sink,
                              void *sink_user)
{
    (void)decoder; (void)sink; (void)sink_user;
    if (fake_frames > 0) { *has_frame = 0; return REALMRUN_OK; } /* EOF */
    fake_frames++;
    frame->data = fake_pixels;
    frame->data_size = sizeof(fake_pixels);
    frame->stride = REALMRUN_MOVIE_W;
    frame->width = REALMRUN_MOVIE_W;
    frame->height = REALMRUN_MOVIE_H;
    frame->format = REALMRUN_MOVIE_INDEX8;
    frame->palette = fake_palette;
    frame->duration_ms = 60000; /* "plays" until SDL_QUIT arrives */
    *has_frame = 1;
    return REALMRUN_OK;
}

static void fake_close(void *decoder) { (void)decoder; }

static const realmrun_movie_backend fake_backend = {
    .available = fake_available,
    .open = fake_open,
    .next = fake_next,
    .close = fake_close,
};

typedef struct {
    harness *h;
    int abort_at_endgame; /* B: SDL_QUIT during the endgame screen instead of ack */
    int quit_at_cutscene; /* C: SDL_QUIT during cutscene playback after the ack */
    int failed;           /* a wait timed out: harness aborts the run */
} script;

static void push_key(SDL_Keycode sym)
{
    SDL_Event ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = SDL_KEYDOWN;
    ev.key.keysym.sym = sym;
    SDL_PushEvent(&ev);
}

static void push_key_mod(SDL_Keycode sym, uint16_t mod)
{
    SDL_Event ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = SDL_KEYDOWN;
    ev.key.keysym.sym = sym;
    ev.key.keysym.mod = mod;
    SDL_PushEvent(&ev);
}

static void push_click(int x, int y)
{
    SDL_Event ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = SDL_MOUSEBUTTONDOWN;
    ev.button.button = SDL_BUTTON_LEFT;
    ev.button.x = x;
    ev.button.y = y;
    SDL_PushEvent(&ev);
}

static void push_quit(void)
{
    SDL_Event ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = SDL_QUIT;
    SDL_PushEvent(&ev);
}

/* Default chrome layout victory cycler (setup_screen.c): x in [456,598),
 * y in [208,232). 640x480 window == 1:1 game coords. */
#define VICTORY_X 500
#define VICTORY_Y 220

static void *script_thread(void *arg)
{
    script *sc = arg;
    harness *h = sc->h;
    const int T = 30000; /* generous phase wait; CI boxes can be slow */

    /* Main menu: NEW CAMPAIGN (k_mm_home_btns[0]) -> campaign list row 0
     * (the only campaign, GLGUI) -> SELECT button. That launch path is what
     * seeds the campaign context (g_campaign_dir) the reopen needs; entering
     * with a bare setup_scenario_dir would skip it (no campaign flow). */
    if (wait_count(h, &h->count_menu, 1, T) != 0) { sc->failed = 1; push_quit(); return NULL; }
    push_click(320, 145);          /* HOME: NEW CAMPAIGN */
    SDL_Delay(150);
    push_click(200, 135);          /* CAMPAIGN: select row 0 */
    SDL_Delay(150);
    push_click(225, 368);          /* SELECT -> episode resolve + setup */

    /* 1st setup screen (episode sq0): cycle victory to GOLD (10000), then
     * START (RETURN; focus defaults to the START GAME row). */
    if (wait_count(h, &h->count_setup, 1, T) != 0) { sc->failed = 1; push_quit(); return NULL; }
    push_click(VICTORY_X, VICTORY_Y);          /* STANDARD -> TURN LIMIT */
    SDL_Delay(150);
    push_click(VICTORY_X, VICTORY_Y);          /* TURN LIMIT -> GOLD 10000 */
    SDL_Delay(150);
    push_key(SDLK_RETURN);

    /* Episode 1 session: Ctrl+E ends the human turn -> the pre-turn endgame
     * check sees treasury 10000 >= GOLD 10000 -> human side 1 WINS. */
    if (wait_count(h, &h->count_session, 1, T) != 0) { sc->failed = 1; push_quit(); return NULL; }
    SDL_Delay(150);
    push_key_mod(SDLK_e, KMOD_LCTRL);
    SDL_Delay(150);
    push_key_mod(SDLK_e, KMOD_LCTRL); /* harmless: a 2nd press only dismisses
                                       * the turn banner, or is swallowed by
                                       * the endgame 800 ms buffered-key guard */

    /* Endgame screen: the ack guard ignores keys during the first 800 ms. */
    if (wait_count(h, &h->count_endgame, 1, T) != 0) { sc->failed = 1; push_quit(); return NULL; }
    SDL_Delay(900);
    if (sc->abort_at_endgame) {
        push_quit(); /* window close during the endgame screen: no reopen */
        return NULL;
    }
    push_key(SDLK_RETURN); /* CONTINUE: ack -> (no cutscene fixture) -> reopen */

    if (sc->quit_at_cutscene) {
        /* C: the ack chains into the between-episodes cutscene (synthetic
         * backend, "cutscene" phase fires just before playback). SDL_QUIT
         * while it plays must abort the in-process reopen and end the run. */
        if (wait_count(h, &h->count_cutscene, 1, T) != 0) { sc->failed = 1; push_quit(); return NULL; }
        push_quit(); /* window close during cutscene playback */
        return NULL;
    }

    /* In-process reopen: next episode setup, NO menu re-entry. */
    if (wait_count(h, &h->count_reopen, 1, T) != 0) { sc->failed = 1; push_quit(); return NULL; }
    if (wait_count(h, &h->count_setup, 2, T) != 0) { sc->failed = 1; push_quit(); return NULL; }
    push_key(SDLK_RETURN); /* start episode 2 with the carried roster */

    /* Episode 2 session: quit immediately; the tail saves + closes. */
    if (wait_count(h, &h->count_session, 2, T) != 0) { sc->failed = 1; push_quit(); return NULL; }
    SDL_Delay(150);
    push_quit();
    return NULL;
}

/* ---- verification helpers ------------------------------------------------ */

static int campaign_progress_episode(const char *data_dir)
{
    char camp_dir[1200], prog[1400];
    snprintf(camp_dir, sizeof(camp_dir), "%s/CAMPAIGN/GLGUI", data_dir);
    snprintf(prog, sizeof(prog), "%s/PROGRESS.RRCP", camp_dir);
    FILE *f = fopen(prog, "rb");
    if (!f) return -1;
    unsigned char buf[4096];
    size_t got = fread(buf, 1, sizeof(buf), f);
    fclose(f);

    realmrun_vfs *vfs = NULL;
    if (realmrun_vfs_open(&vfs, camp_dir, NULL, NULL) != REALMRUN_OK) return -2;
    unsigned char *cb = NULL;
    size_t cl = 0;
    int episode = -3;
    if (realmrun_vfs_read_file(vfs, "CAMPAIGN.DAT", &cb, &cl) == REALMRUN_OK) {
        realmrun_campaign cam;
        if (realmrun_campaign_parse(cb, cl, &cam) == REALMRUN_OK) {
            realmrun_campaign_game *cg = calloc(1, sizeof(*cg));
            if (cg && realmrun_campaign_game_init(cg, &cam, vfs, "SCENARIO") == REALMRUN_OK) {
                (void)realmrun_campaign_game_progress_load(cg, buf, got);
                episode = realmrun_campaign_current(&cg->progress);
            }
            free(cg);
        }
        free(cb);
    }
    realmrun_vfs_close(vfs);
    return episode;
}

/* Loads the quit save through the real session path; -1 when unreadable. */
static int32_t save_side1_treasury(const char *save_path, const char *scn_dir,
                                   const char *data_dir)
{
    realmrun_frontend_session fs;
    memset(&fs, 0, sizeof(fs));
    realmrun_frontend_opts o;
    memset(&o, 0, sizeof(o));
    o.scenario_dir = scn_dir;
    o.load_path = save_path;
    o.data_dir = data_dir;
    if (realmrun_frontend_session_open(&fs, &o) != REALMRUN_OK)
        return -1;
    int32_t t = fs.session.game.sides[1].treasury;
    realmrun_frontend_session_close(&fs);
    return t;
}

/* ---- the regression walks ------------------------------------------------ */

/* Last walk's cutscene counters (read by walk C): count_cutscene of the run,
 * -1 when the walk could not run (no audio device), and the synthetic
 * backend's delivered frame count. */
static int g_walk_cutscene;
static int g_walk_frames;

static void run_walk(int abort_at_endgame, const char *label,
                     int *out_menu, int *out_setup, int *out_session,
                     int *out_endgame, int *out_reopen, int *out_progress_ep,
                     int32_t *out_treasury, char *out_save, size_t save_cap,
                     char *out_reopen_dir, size_t reopen_cap,
                     int with_mainscr, int cutscene_quit)
{
    char data_dir[1200], scn0[1400], scn1[1400], save[1400];
    build_fixture(data_dir, sizeof(data_dir), scn0, sizeof(scn0),
                  scn1, sizeof(scn1), save, sizeof(save),
                  with_mainscr, cutscene_quit);

    harness h;
    harness_init(&h);
    script sc = { &h, abort_at_endgame, cutscene_quit, 0 };

    realmrun_sdl_loop_opts opts;
    memset(&opts, 0, sizeof(opts));
    realmrun_options_default(&opts.game_options);
    opts.game_options.end_turn_confirm = 0;
    opts.have_game_options = 1;
    opts.window_w = 640;           /* 1:1 with the 640x480 game framebuffer */
    opts.window_h = 480;
    opts.setup_data_dir = data_dir; /* menu-first entry: the campaign chooser
                                     * seeds the campaign context before the
                                     * setup screen (setup_scenario_dir NULL) */
    opts.setup_start_treasury = 10000; /* GOLD 10000 satisfied from turn 1 */
    opts.save_path = save;

    /* Walk C needs a live audio device (sdl_campaign_advance_win only plays
     * the cutscene when opts->audio is non-NULL) plus the injected synthetic
     * movie backend; without a device the cutscene chain is a documented
     * graceful no-op, so the walk is skipped instead of false-failing. */
    realmrun_sdl_audio audio;
    memset(&audio, 0, sizeof(audio));
    int have_audio = 0;
    if (cutscene_quit) {
        have_audio = realmrun_sdl_audio_open(&audio, NULL, 44100, 0) == REALMRUN_OK;
        if (have_audio) {
            opts.audio = &audio;
            fake_backend_reset();
            realmrun_sdl_loop_set_movie_backend(&fake_backend, NULL);
        } else {
            fprintf(stderr, "== %s: no audio device, cutscene walk skipped\n",
                    label);
        }
    }

    int rc = 0;
    if (!cutscene_quit || have_audio) {
        realmrun_sdl_loop_set_phase_observer(on_phase, &h);
        pthread_t th;
        pthread_create(&th, NULL, script_thread, &sc);
        rc = realmrun_sdl_loop_run(&opts);
        pthread_join(th, NULL);
        realmrun_sdl_loop_set_phase_observer(NULL, NULL);
        realmrun_sdl_loop_set_movie_backend(NULL, NULL); /* always clear */

        fprintf(stderr, "== %s: rc=%d menu=%d setup=%d session=%d endgame=%d "
                "reopen=%d cutscene=%d frames=%d script_failed=%d\n",
                label, rc, h.count_menu, h.count_setup, h.count_session,
                h.count_endgame, h.count_reopen, h.count_cutscene, fake_frames,
                sc.failed);
        CHECK(rc == 0);
        CHECK(sc.failed == 0);
    }
    if (have_audio)
        realmrun_sdl_audio_close(&audio);
    g_walk_cutscene = (!cutscene_quit || have_audio) ? h.count_cutscene : -1;
    g_walk_frames = fake_frames;

    *out_menu = h.count_menu;
    *out_setup = h.count_setup;
    *out_session = h.count_session;
    *out_endgame = h.count_endgame;
    *out_reopen = h.count_reopen;
    *out_progress_ep = campaign_progress_episode(data_dir);
    *out_treasury = save_side1_treasury(save, scn1, data_dir);
    snprintf(out_save, save_cap, "%s", save);
    snprintf(out_reopen_dir, reopen_cap, "%s", h.reopen_detail);

    rm_rf_dir(data_dir);
    /* also drop the mkdtemp parent (data_dir is <tmp>/data) + the save */
    unlink(save);
    char *slash = strrchr(data_dir, '/');
    if (slash) {
        *slash = '\0';
        rmdir(data_dir);
    }
}

static void test_reopen_walk(void)
{
    int menu, setup, session, endgame, reopen, ep;
    int32_t treasury;
    char save[1400], reopen_dir[1400];
    run_walk(0, "reopen-walk", &menu, &setup, &session, &endgame, &reopen, &ep,
             &treasury, save, sizeof(save), reopen_dir, sizeof(reopen_dir), 1, 0);

    /* Reopen happened in-process: a 2nd setup phase for the NEXT episode. */
    CHECK(reopen == 1);
    CHECK(setup == 2);
    CHECK(session == 2);
    /* No main-menu re-entry: the menu ran exactly once (the entry pass that
     * immediately delegates to the setup screen); the reopen skipped it. */
    CHECK(menu == 1);
    /* The reopen targeted episode 2's scenario dir. */
    CHECK(strstr(reopen_dir, "SCENARIO/SQ1") != NULL);
    /* Progress persisted: the win advanced RRCP to episode index 1. */
    CHECK(ep == 1);
    /* Carry applied onto episode 2: fresh start = 10000; the winner carry
     * adds the banked episode-1 treasury on top (>= 20000). */
    CHECK(treasury >= 20000);
    (void)save;
}

static void test_endgame_quit_aborts_reopen(void)
{
    int menu, setup, session, endgame, reopen, ep;
    int32_t treasury;
    char save[1400], reopen_dir[1400];
    run_walk(1, "endgame-quit-abort", &menu, &setup, &session, &endgame,
             &reopen, &ep, &treasury, save, sizeof(save),
             reopen_dir, sizeof(reopen_dir), 1, 0);

    /* Quit during the endgame screen: NO reopen, no 2nd setup/session. */
    CHECK(reopen == 0);
    CHECK(setup == 1);
    CHECK(session == 1);
    CHECK(menu == 1);
    /* The win itself is banked (progress advanced) even though the chain
     * into the next episode was aborted - documented tail semantics. */
    CHECK(ep == 1);
    (void)treasury;
    (void)save;
    (void)reopen_dir;
}

/* P2-ENDGAME-FALLBACK: same scripted walk, but the fixture ships NO
 * MAINSCR.PCX. The art-less fallback end-turn (no AI camera show, no framed
 * chrome) must still run the endgame check: the procedural endgame screen
 * fires, the win banks RRCP progress, and the in-process episode reopen
 * happens - a GUI session without MAINSCR.PCX must not run forever. */
static void test_artless_endgame_walk(void)
{
    int menu, setup, session, endgame, reopen, ep;
    int32_t treasury;
    char save[1400], reopen_dir[1400];
    run_walk(0, "artless-endgame-walk", &menu, &setup, &session, &endgame,
             &reopen, &ep, &treasury, save, sizeof(save),
             reopen_dir, sizeof(reopen_dir), 0, 0);

    /* Endgame screen shown (procedural render, no MAINSCR.PCX needed). */
    CHECK(endgame == 1);
    /* Campaign advance + in-process reopen: identical chain to the framed
     * path (2nd setup for episode sq1, no menu re-entry). */
    CHECK(reopen == 1);
    CHECK(setup == 2);
    CHECK(session == 2);
    CHECK(menu == 1);
    CHECK(strstr(reopen_dir, "SCENARIO/SQ1") != NULL);
    CHECK(ep == 1);
    (void)treasury;
    (void)save;
}

/* P2-CUTSCENE-QUIT-SEAM (walk C): REAL cutscene-quit regression. INTRO.SMK in
 * the next episode's dir + a dummy audio device + the injected synthetic
 * backend make sdl_campaign_advance_win actually PLAY the between-episodes
 * cutscene after the endgame ack; SDL_QUIT during playback must set
 * g_campaign_movie_quit and abort the in-process reopen while the win itself
 * stays banked in RRCP progress (same tail semantics as walk B). */
static void test_cutscene_quit_aborts_reopen(void)
{
    int menu, setup, session, endgame, reopen, ep;
    int32_t treasury;
    char save[1400], reopen_dir[1400];
    run_walk(0, "cutscene-quit-abort", &menu, &setup, &session, &endgame,
             &reopen, &ep, &treasury, save, sizeof(save),
             reopen_dir, sizeof(reopen_dir), 1, 1);

    if (g_walk_cutscene < 0) {
        fprintf(stderr, "guiloop: no audio device, cutscene-quit walk skipped\n");
        return; /* graceful: unreachable with the dummy audio driver */
    }
    /* The cutscene really played: phase fired AND the backend delivered its
     * frame (not a graceful no-op like walks A/B). */
    CHECK(g_walk_cutscene == 1);
    CHECK(g_walk_frames >= 1);
    /* Quit during playback aborted the reopen: no 2nd setup/session, no menu
     * re-entry, the run still exited cleanly (rc checked in run_walk). */
    CHECK(reopen == 0);
    CHECK(setup == 1);
    CHECK(session == 1);
    CHECK(menu == 1);
    /* The win itself is banked even though the chain was aborted. */
    CHECK(ep == 1);
    (void)endgame;
    (void)treasury;
    (void)save;
    (void)reopen_dir;
}

int main(void)
{
    /* Headless: dummy video + software renderer, decided before any SDL_Init
     * (the loop's SDL_Init(SDL_INIT_VIDEO) then opens the dummy driver).
     * SDL_Init(0) here starts the event queue so the script thread can push. */
    setenv("SDL_VIDEODRIVER", "dummy", 1);
    setenv("SDL_RENDER_DRIVER", "software", 1);
    setenv("SDL_AUDIODRIVER", "dummy", 1);
    if (SDL_Init(0) != 0) {
        fprintf(stderr, "guiloop: SDL events unavailable: %s\n", SDL_GetError());
        return 77; /* ctest SKIP: no SDL event subsystem in this environment */
    }
    atexit(SDL_Quit);

    test_reopen_walk();
    test_endgame_quit_aborts_reopen();
    test_artless_endgame_walk();
    test_cutscene_quit_aborts_reopen();
    TEST_EXIT();
}
