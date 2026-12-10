/* SPDX-License-Identifier: GPL-3.0-or-later */
/* realmrun-mapview DIR - render a Warlords III scenario map (T-M4-03).
 *
 * Two modes:
 *   --dump-ppm OUT   headless: render one frame into an 8-bit indexed 640x480
 *                    framebuffer and write it as a PPM (no SDL needed; for CI /
 *                    owner L2 runs).
 *   (default)        interactive SDL viewer: arrow/pad scroll, +/- zoom, minimap
 *                    click-to-jump, redraw only on change (D-016/D-019). Built
 *                    only when SDL2 is present; otherwise this mode reports that
 *                    it is unavailable and --dump-ppm still works.
 *
 * The core renderer (src/core/map_render.*) draws into the indexed framebuffer;
 * this tool only loads the scenario, picks a display palette, composites the
 * minimap, and (for the SDL mode) pushes the buffer to a texture. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/core/bmp.h"
#include "../src/core/error.h"
#include "../src/core/map_render.h"
#include "../src/core/map_scroll.h"
#include "../src/core/redraw.h"
#include "../src/core/scenario.h"

#ifdef REALMRUN_HAVE_SDL2
#include <SDL.h>
#endif

#define FB_W 640
#define FB_H 480

/* Minimap panel in the top-right corner (keeps the 200:250 STRAT aspect). */
#define MINI_W 160
#define MINI_H 200
#define MINI_MARGIN 8

/* Everything the viewer needs for a scenario, with owned resources. */
typedef struct {
    realmrun_scenario *scn;
    const realmrun_map *map;
    realmrun_terrcol terrcol;
    int have_terrcol;
    realmrun_bmp strat; /* decoded minimap; .pixels NULL if absent */
    int have_strat;
    realmrun_map_scene scene;
    uint8_t palette[768]; /* display palette (STRAT embedded, or synthetic) */
} mapview;

/* A deterministic, colourful fallback palette so a map still reads without the
 * game palette: a spread over the index space. Visualization aid only - the
 * real colours come from the STRAT_L embedded palette when present. */
static void synth_palette(uint8_t pal[768])
{
    for (int i = 0; i < 256; i++) {
        pal[3 * i + 0] = (uint8_t)((i * 7) & 0xFF);
        pal[3 * i + 1] = (uint8_t)((i * 13) & 0xFF);
        pal[3 * i + 2] = (uint8_t)((i * 23) & 0xFF);
    }
    /* Make the default overlay indices (0..5) visually distinct and bright. */
    static const uint8_t ov[6][3] = {
        {0, 0, 0},       /* 0 bg */
        {80, 80, 80},    /* 1 fallback */
        {200, 160, 40},  /* 2 road */
        {120, 120, 255}, /* 3 ruin */
        {255, 80, 80},   /* 4 city */
        {80, 255, 120},  /* 5 site */
    };
    for (int i = 0; i < 6; i++) {
        pal[3 * i + 0] = ov[i][0];
        pal[3 * i + 1] = ov[i][1];
        pal[3 * i + 2] = ov[i][2];
    }
}

static int load_scene(mapview *mv, const char *dir)
{
    memset(mv, 0, sizeof(*mv));
    realmrun_err e = realmrun_scenario_open(&mv->scn, dir);
    if (e != REALMRUN_OK) {
        fprintf(stderr, "realmrun-mapview: cannot open '%s': %s\n", dir, realmrun_strerror(e));
        return -1;
    }
    mv->map = realmrun_scenario_map(mv->scn);

    /* TERRCOL ramps from the size-validated blob the handle keeps. */
    size_t tlen = 0;
    const uint8_t *tbytes = realmrun_scenario_blob(mv->scn, REALMRUN_SCN_TERRCOL, &tlen);
    if (tbytes && realmrun_terrcol_parse(tbytes, tlen, &mv->terrcol) == REALMRUN_OK)
        mv->have_terrcol = 1;

    /* Prefer the large minimap; fall back to the small one. */
    if (realmrun_scenario_minimap(mv->scn, 1, &mv->strat) == REALMRUN_OK)
        mv->have_strat = 1;
    else if (realmrun_scenario_minimap(mv->scn, 0, &mv->strat) == REALMRUN_OK)
        mv->have_strat = 1;

    mv->scene.map = mv->map;
    mv->scene.terrcol = mv->have_terrcol ? &mv->terrcol : NULL;
    mv->scene.cities = realmrun_scenario_cities(mv->scn);
    mv->scene.ruins = realmrun_scenario_ruins(mv->scn);
    mv->scene.sites = realmrun_scenario_sites(mv->scn);
    mv->scene.areas = realmrun_scenario_areas(mv->scn);
    mv->scene.use_slot0 = realmrun_scenario_present(mv->scn, REALMRUN_SCN_TERRAIN) ? 1 : 0;

    /* Display palette: the STRAT embedded palette (shared with TERRCOL indices)
     * if we have it, otherwise the synthetic spread. */
    if (mv->have_strat)
        memcpy(mv->palette, mv->strat.palette, sizeof(mv->palette));
    else
        synth_palette(mv->palette);

    return 0;
}

static void free_scene(mapview *mv)
{
    if (mv->have_strat) realmrun_bmp_free(&mv->strat);
    if (mv->scn) realmrun_scenario_close(mv->scn);
}

static void minimap_cfg(realmrun_minimap_cfg *cfg)
{
    memset(cfg, 0, sizeof(*cfg));
    cfg->dst_x = FB_W - MINI_W - MINI_MARGIN;
    cfg->dst_y = MINI_MARGIN;
    cfg->dst_w = MINI_W;
    cfg->dst_h = MINI_H;
    cfg->border_color = 4; /* city colour reads as a bright viewport box */
    cfg->draw_viewport_rect = 1;
}

/* Render the whole composite (map viewport + minimap panel) into fb. */
static void render_frame(mapview *mv, realmrun_map_view *v, uint8_t *fb)
{
    realmrun_map_render(v, &mv->scene, fb, FB_W, FB_H, 0, 0);
    realmrun_minimap_cfg cfg;
    minimap_cfg(&cfg);
    realmrun_map_render_minimap(v, &mv->scene, mv->have_strat ? &mv->strat : NULL, &cfg,
                                fb, FB_W, FB_H);
}

static int write_ppm(const char *path, const uint8_t *fb, const uint8_t pal[768])
{
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    fprintf(f, "P6\n%d %d\n255\n", FB_W, FB_H);
    for (int i = 0; i < FB_W * FB_H; i++) {
        if (fwrite(pal + 3u * fb[i], 1, 3, f) != 3) {
            fclose(f);
            return -1;
        }
    }
    fclose(f);
    return 0;
}

static int dump_ppm(mapview *mv, const char *out, unsigned tile_px, long sx, long sy)
{
    realmrun_map_view v;
    realmrun_map_view_init(&v, FB_W, FB_H, tile_px);
    v.scroll_x = sx;
    v.scroll_y = sy;
    realmrun_map_view_clamp(&v, mv->map);

    uint8_t *fb = calloc((size_t)FB_W * FB_H, 1);
    if (!fb) {
        fprintf(stderr, "realmrun-mapview: out of memory\n");
        return 1;
    }
    render_frame(mv, &v, fb);
    int rc = write_ppm(out, fb, mv->palette);
    free(fb);
    if (rc != 0) {
        fprintf(stderr, "realmrun-mapview: cannot write '%s'\n", out);
        return 1;
    }
    printf("map %ux%u tiles, tile=%u -> %s (%dx%d)\n",
           mv->map->width, mv->map->height, tile_px, out, FB_W, FB_H);
    return 0;
}

#ifdef REALMRUN_HAVE_SDL2
static int run_sdl(mapview *mv, unsigned tile_px, int fullscreen)
{
    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        fprintf(stderr, "realmrun-mapview: SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }
    SDL_Window *win = SDL_CreateWindow("realmrun-mapview", SDL_WINDOWPOS_UNDEFINED,
                                       SDL_WINDOWPOS_UNDEFINED, FB_W, FB_H,
                                       SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI |
                                           (fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0));
    SDL_Renderer *ren = win ? SDL_CreateRenderer(win, -1, 0) : NULL;
    SDL_Texture *tex = ren ? SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGBA32,
                                               SDL_TEXTUREACCESS_STREAMING, FB_W, FB_H)
                           : NULL;
    uint8_t *fb = calloc((size_t)FB_W * FB_H, 1);
    uint32_t *rgba = malloc((size_t)FB_W * FB_H * 4);
    if (!win || !ren || !tex || !fb || !rgba) {
        fprintf(stderr, "realmrun-mapview: SDL setup failed: %s\n", SDL_GetError());
        free(fb);
        free(rgba);
        if (tex) SDL_DestroyTexture(tex);
        if (ren) SDL_DestroyRenderer(ren);
        if (win) SDL_DestroyWindow(win);
        SDL_Quit();
        return 1;
    }
    SDL_SetTextureScaleMode(tex, SDL_ScaleModeNearest);

    SDL_GameController *pad = NULL;
    if (SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER) == 0) {
        for (int i = 0; i < SDL_NumJoysticks(); i++)
            if (SDL_IsGameController(i)) { pad = SDL_GameControllerOpen(i); break; }
    }

    realmrun_map_view v;
    realmrun_map_view_init(&v, FB_W, FB_H, tile_px);

    realmrun_redraw rd;
    realmrun_redraw_config rcfg = {FB_W, FB_H, REALMRUN_REDRAW_TIMER_UNSET};
    realmrun_redraw_init(&rd, &rcfg);

    realmrun_map_scroll ms;
    realmrun_map_scroll_config mscfg;
    realmrun_map_scroll_config_defaults(&mscfg);
    mscfg.redraw = &rd;
    mscfg.view   = &v;
    mscfg.map    = mv->map;
    mscfg.screen_w = FB_W;
    mscfg.screen_h = FB_H;
    mscfg.view_w_px = FB_W;
    mscfg.view_h_px = FB_H;
    realmrun_map_scroll_init(&ms, &mscfg, SDL_GetTicks());

    realmrun_redraw_wake(&rd);
    realmrun_redraw_mark_all(&rd); /* first frame */

    int running = 1;
    while (running) {
        if (!realmrun_redraw_should_present(&rd)) {
            uint32_t now = SDL_GetTicks();
            int32_t timeout = realmrun_redraw_wait_timeout_ms(&rd, now);
            SDL_Event ev;
            int got;
            if (timeout < 0) {
                got = SDL_WaitEvent(&ev);
                if (!got) break;
            } else {
                got = SDL_WaitEventTimeout(&ev, timeout);
            }
            realmrun_redraw_wake(&rd);

            if (got) {
                do {
                    int dz = 0;
                    uint32_t ev_now = SDL_GetTicks();
                    if (realmrun_map_scroll_wait_timeout_ms(&ms, ev_now) == 0)
                        realmrun_map_scroll_tick(&ms, ev_now, NULL);
                    switch (ev.type) {
                    case SDL_QUIT:
                        running = 0;
                        break;
                    case SDL_WINDOWEVENT:
                        if (ev.window.event == SDL_WINDOWEVENT_EXPOSED ||
                            ev.window.event == SDL_WINDOWEVENT_RESIZED)
                            realmrun_redraw_mark_all(&rd);
                        else if (ev.window.event == SDL_WINDOWEVENT_HIDDEN ||
                                 ev.window.event == SDL_WINDOWEVENT_MINIMIZED)
                            realmrun_map_scroll_set_hidden(&ms, 1, ev_now);
                        else if (ev.window.event == SDL_WINDOWEVENT_SHOWN ||
                                 ev.window.event == SDL_WINDOWEVENT_RESTORED)
                            realmrun_map_scroll_set_hidden(&ms, 0, ev_now);
                        else if (ev.window.event == SDL_WINDOWEVENT_FOCUS_LOST)
                            realmrun_map_scroll_set_focused(&ms, 0, ev_now);
                        else if (ev.window.event == SDL_WINDOWEVENT_FOCUS_GAINED)
                            realmrun_map_scroll_set_focused(&ms, 1, ev_now);
                        else if (ev.window.event == SDL_WINDOWEVENT_LEAVE)
                            realmrun_map_scroll_pointer_leave(&ms, ev_now);
                        break;
                    case SDL_MOUSEMOTION: {
                        int ww = 0, wh = 0;
                        if (SDL_GetRendererOutputSize(ren, &ww, &wh) != 0 || ww <= 0 || wh <= 0)
                            SDL_GetWindowSize(win, &ww, &wh);
                        int fx = (int)((long)ev.motion.x * FB_W / (ww > 0 ? ww : 1));
                        int fy = (int)((long)ev.motion.y * FB_H / (wh > 0 ? wh : 1));
                        realmrun_map_scroll_pointer_move(&ms, fx, fy, ev_now);
                        break;
                    }
                    case SDL_KEYDOWN:
                        switch (ev.key.keysym.sym) {
                        case SDLK_ESCAPE: running = 0; break;
                        case SDLK_LEFT:   realmrun_map_scroll_key_event(&ms, REALMRUN_SCROLL_DIR_LEFT, ev.key.repeat, ev_now); break;
                        case SDLK_RIGHT:  realmrun_map_scroll_key_event(&ms, REALMRUN_SCROLL_DIR_RIGHT, ev.key.repeat, ev_now); break;
                        case SDLK_UP:     realmrun_map_scroll_key_event(&ms, REALMRUN_SCROLL_DIR_UP, ev.key.repeat, ev_now); break;
                        case SDLK_DOWN:   realmrun_map_scroll_key_event(&ms, REALMRUN_SCROLL_DIR_DOWN, ev.key.repeat, ev_now); break;
                        case SDLK_EQUALS:
                        case SDLK_PLUS:   dz = 1; break;
                        case SDLK_MINUS:  dz = -1; break;
                        default: break;
                        }
                        break;
                    case SDL_CONTROLLERBUTTONDOWN:
                        switch (ev.cbutton.button) {
                        case SDL_CONTROLLER_BUTTON_DPAD_LEFT:  realmrun_map_scroll_key_tap(&ms, REALMRUN_SCROLL_DIR_LEFT, ev_now); break;
                        case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: realmrun_map_scroll_key_tap(&ms, REALMRUN_SCROLL_DIR_RIGHT, ev_now); break;
                        case SDL_CONTROLLER_BUTTON_DPAD_UP:    realmrun_map_scroll_key_tap(&ms, REALMRUN_SCROLL_DIR_UP, ev_now); break;
                        case SDL_CONTROLLER_BUTTON_DPAD_DOWN:  realmrun_map_scroll_key_tap(&ms, REALMRUN_SCROLL_DIR_DOWN, ev_now); break;
                        case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: dz = 1; break;
                        case SDL_CONTROLLER_BUTTON_LEFTSHOULDER:  dz = -1; break;
                        default: break;
                        }
                        break;
                    case SDL_MOUSEBUTTONDOWN: {
                        /* minimap click-to-jump: window -> framebuffer, then pick. */
                        int ww = 0, wh = 0;
                        if (SDL_GetRendererOutputSize(ren, &ww, &wh) != 0 || ww <= 0 || wh <= 0)
                            SDL_GetWindowSize(win, &ww, &wh);
                        int fx = (int)((long)ev.button.x * FB_W / (ww > 0 ? ww : 1));
                        int fy = (int)((long)ev.button.y * FB_H / (wh > 0 ? wh : 1));
                        realmrun_minimap_cfg cfg;
                        minimap_cfg(&cfg);
                        unsigned tx, ty;
                        if (realmrun_map_minimap_pick(&cfg, mv->map, fx, fy, &tx, &ty))
                            if (realmrun_map_view_center_on_tile(&v, mv->map, tx, ty))
                                realmrun_redraw_mark_all(&rd);
                        break;
                    }
                    default:
                        break;
                    }
                    if (dz)
                        if (realmrun_map_view_set_zoom(&v, mv->map,
                                                       dz > 0 ? v.tile_px + 1 : v.tile_px - 1))
                            realmrun_redraw_mark_all(&rd);
                } while (running && SDL_PollEvent(&ev));
            }

            realmrun_map_scroll_tick(&ms, SDL_GetTicks(), NULL);
            continue;
        }

        if (running) {
            realmrun_redraw_region region;
            realmrun_redraw_take_region(&rd, &region);
            render_frame(mv, &v, fb);
            for (int i = 0; i < FB_W * FB_H; i++) {
                const uint8_t *c = mv->palette + 3u * fb[i];
                rgba[i] = ((uint32_t)0xFF << 24) | ((uint32_t)c[2] << 16) |
                          ((uint32_t)c[1] << 8) | c[0];
            }
            SDL_UpdateTexture(tex, NULL, rgba, FB_W * 4);
            int ww, wh;
            if (SDL_GetRendererOutputSize(ren, &ww, &wh) != 0) SDL_GetWindowSize(win, &ww, &wh);
            double sc = (double)ww / FB_W < (double)wh / FB_H ? (double)ww / FB_W
                                                              : (double)wh / FB_H;
            if (sc <= 0.0) sc = 1.0;
            SDL_Rect dst = {(int)((ww - FB_W * sc) / 2), (int)((wh - FB_H * sc) / 2),
                            (int)(FB_W * sc), (int)(FB_H * sc)};
            SDL_SetRenderDrawColor(ren, 0, 0, 0, 255);
            SDL_RenderClear(ren);
            SDL_RenderCopy(ren, tex, NULL, &dst);
            SDL_RenderPresent(ren);
        }
    }

    if (pad) SDL_GameControllerClose(pad);
    free(fb);
    free(rgba);
    SDL_DestroyTexture(tex);
    SDL_DestroyRenderer(ren);
    SDL_DestroyWindow(win);
    SDL_Quit();
    return 0;
}
#endif /* REALMRUN_HAVE_SDL2 */

static void usage(void)
{
    fprintf(stderr,
            "usage: realmrun-mapview DIR [--tile N] [--dump-ppm OUT [--scroll X Y]]\n"
            "                            [--fullscreen]\n"
            "  DIR          a Warlords III scenario directory (MAP.DAT ...)\n"
            "  --tile N     tile pixel size / zoom (default 8)\n"
            "  --dump-ppm   headless: render one frame to a PPM (no SDL)\n"
            "  --scroll X Y top-left scroll in framebuffer pixels (dump mode)\n");
}

int main(int argc, char **argv)
{
    const char *dir = NULL;
    const char *dump = NULL;
    unsigned tile_px = 8;
    long sx = 0, sy = 0;
    int fullscreen = 0;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--tile") == 0 && i + 1 < argc) {
            tile_px = (unsigned)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--dump-ppm") == 0 && i + 1 < argc) {
            dump = argv[++i];
        } else if (strcmp(argv[i], "--scroll") == 0 && i + 2 < argc) {
            sx = strtol(argv[++i], NULL, 10);
            sy = strtol(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--fullscreen") == 0) {
            fullscreen = 1;
        } else if (argv[i][0] == '-') {
            fprintf(stderr, "realmrun-mapview: unknown option '%s'\n", argv[i]);
            usage();
            return 2;
        } else if (!dir) {
            dir = argv[i];
        } else {
            fprintf(stderr, "realmrun-mapview: unexpected argument '%s'\n", argv[i]);
            return 2;
        }
    }
    if (!dir) {
        usage();
        return 2;
    }
    if (tile_px < 1) tile_px = 1;

    mapview mv;
    if (load_scene(&mv, dir) != 0) return 1;

    int rc;
    if (dump) {
        rc = dump_ppm(&mv, dump, tile_px, sx, sy);
    } else {
#ifdef REALMRUN_HAVE_SDL2
        rc = run_sdl(&mv, tile_px, fullscreen);
#else
        (void)fullscreen;
        fprintf(stderr, "realmrun-mapview: built without SDL2; use --dump-ppm OUT\n");
        rc = 2;
#endif
    }

    free_scene(&mv);
    return rc;
}
