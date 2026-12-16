/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "sdl_loop.h"

#include <SDL.h>
#include <dirent.h>
#include <limits.h>
#include <math.h>
#include <unistd.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>

#include "../core/combat.h"
#include "../core/diplo_game.h" /* diplo attack bookkeeping (AI battle observer) */
#include "../core/editor.h"     /* clean-room built-in scenario/map editor (Phase 5) */
#include "../core/fog.h"
#include "../core/movement.h"
#include "../core/net_mp.h"
#include "../core/options.h"
#include "../core/pbem.h"
#include "../core/platform_mkdir.h"
#include "../core/redraw.h"
#include "../core/map_scroll.h"
#include "../core/viewport.h"
#include "../core/preset_apply.h" /* REALMRUN_FRONTEND_MAX_DIM */
#include "../core/frontend_session.h" /* optional playable session hook (T-M6-05a) */
#include "../core/scenario.h"         /* SIDES.DAT slots for the setup phase */
#include "../core/randmap.h"          /* synthetic random-map generator (P1-RANDOM-MAP) */
#include "../core/seats.h"            /* D-018 seat manager (setup phase) */
#include "ttf_atlas.h"                /* optional dlopen TTF glyph atlas */
#include <fcntl.h>                    /* O_NOFOLLOW: symlink-safe progress writes */
#include "../core/campaign.h"         /* CAMPAIGN.DAT parse (P2-CAMPAIGN-FLOW) */
#include "../core/campaign_game.h"    /* campaign progress + carry-over (P2-CAMPAIGN-FLOW) */
#include "../core/movie.h"            /* Smacker playback phase (T-M2-05) */
#include "../core/vfs.h"              /* movie file lookup (T-M2-05) */
#include "../core/pcx.h"              /* TURN.PCX banner art decode (recon 2026-11-08) */
#include "sdl_audio.h"                /* optional audio device, hidden-pause (T-M2-04) */
#include "sidepanel.h"
#include "xbr_cpu.h"
#include "../ui/hud.h"                /* in-game HUD strip, stack markers, peace modals (T-M6-05c) */
#include "../ui/setup_screen.h"       /* new-game setup screen (T-M4-06 slice 2) */

#include <errno.h>
#ifdef _WIN32
#include <process.h>
#include <wchar.h>
#include <windows.h>
#ifndef O_NOFOLLOW
#define O_NOFOLLOW 0
#endif
#endif

/* The game renders at a fixed 640x480 indexed framebuffer by default
 * (docs/DECISIONS.md D-008); a launch preset may request another logical
 * resolution (T-M7-02b, realmrun_sdl_loop_opts.logical_w/h). No game content
 * exists yet; this scaffold exercises the real redraw/viewport/dirty-rect-upload
 * path with a placeholder frame at whatever logical size is in effect. */
#define GAME_W 640
#define GAME_H 480

/* Dynamically-sized indexed framebuffer (the logical resolution is only known at
 * run time once the preset is applied). */
typedef struct {
    int w, h;
    uint8_t *pixels;      /* w*h 8bpp indices */
    uint8_t palette[768]; /* 256 * (R,G,B) */
} game_fb;

/* A visible placeholder so the window is not blank (checkerboard over a ramp
 * palette). Replaced by real rendering once the game/UI layers land. */
static void fb_placeholder(game_fb *fb)
{
    for (int i = 0; i < 256; i++) {
        fb->palette[3 * i + 0] = (uint8_t)i;
        fb->palette[3 * i + 1] = (uint8_t)(255 - i);
        fb->palette[3 * i + 2] = (uint8_t)((i * 2) & 0xFF);
    }
    for (int y = 0; y < fb->h; y++)
        for (int x = 0; x < fb->w; x++)
            fb->pixels[(size_t)y * (size_t)fb->w + (size_t)x] = (uint8_t)(((x / 16) ^ (y / 16)) & 0xFF);
}

static void sdl_expand_rgba(const game_fb *fb, realmrun_rect r, uint8_t *rgba)
{
    for (int y = 0; y < r.h; y++) {
        const uint8_t *src = fb->pixels + (size_t)(r.y + y) * fb->w + r.x;
        uint8_t *dst = rgba + (size_t)y * r.w * 4;
        for (int x = 0; x < r.w; x++, dst += 4) {
            const uint8_t *rgb = fb->palette + 3u * src[x];
            memcpy(dst, rgb, 3);
            dst[3] = 255;
        }
    }
}

/* `scratch` must hold at least r.w * r.h RGBA pixels. */
static int upload_rect(SDL_Texture *tex, const game_fb *fb, realmrun_rect r, uint32_t *scratch)
{
    sdl_expand_rgba(fb, r, (uint8_t *)scratch);
    SDL_Rect sr = { r.x, r.y, r.w, r.h };
    return SDL_UpdateTexture(tex, &sr, scratch, r.w * 4);
}

static SDL_Renderer *create_renderer(SDL_Window *win)
{
    /* D-019: force GLES2 first (Mali-G31 is GLES 2/3 only), software fallback.
     * An operator-set SDL_RENDER_DRIVER env wins over the built-in preference
     * (L5b: the VIM1S runners select the renderer with it; the plain SetHint
     * below would silently override it — the 2026-11-09 "software-wayland"
     * row was in fact measured on opengles2 because of this). */
    const char *forced = SDL_getenv("SDL_RENDER_DRIVER");
    if (forced && *forced) {
        SDL_SetHint(SDL_HINT_RENDER_DRIVER, forced);
        return SDL_CreateRenderer(win, -1, 0);
    }
    SDL_SetHint(SDL_HINT_RENDER_DRIVER, "opengles2");
    SDL_Renderer *r = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED);
    if (!r) {
        SDL_SetHint(SDL_HINT_RENDER_DRIVER, "software");
        r = SDL_CreateRenderer(win, -1, SDL_RENDERER_SOFTWARE);
    }
    return r;
}

static int is_session_map_blocked(const realmrun_frontend_session *session,
                                  const realmrun_hud_view_model *hud)
{
    if (!session)
        return 0;
    return realmrun_hud_blocks_map_input(hud) ||
           realmrun_frontend_session_banner_up(session) ||
           realmrun_frontend_session_modals_up(session) ||
           realmrun_frontend_session_is_paused(session) ||
           realmrun_frontend_session_is_defeated(session);
}

/* Clear the empty MODALS phase whenever no HUD modal is actually open so
 * controller/keyboard/mouse/touch map input is never silently blocked after
 * dismissing TURN.PCX. */
static int sdl_clear_turn_gate(realmrun_frontend_session *fs,
                               realmrun_hud_view_model *hud)
{
    if (!fs || !fs->opened)
        return 0;
    int changed = 0;
    if (realmrun_frontend_session_modals_up(fs) &&
        (!hud || !realmrun_hud_blocks_map_input(hud))) {
        if (realmrun_frontend_session_confirm(fs))
            changed = 1;
    }
    if (changed && hud)
        realmrun_hud_sync(hud, fs);
    return changed;
}

static int sdl_dismiss_turn_banner(realmrun_frontend_session *fs,
                                   realmrun_hud_view_model *hud)
{
    if (!fs || !fs->opened)
        return 0;
    int changed = 0;
    if (realmrun_frontend_session_banner_up(fs)) {
        if (realmrun_frontend_session_confirm(fs))
            changed = 1;
    }
    if (realmrun_frontend_session_modals_up(fs) &&
        (!hud || !realmrun_hud_blocks_map_input(hud))) {
        if (realmrun_frontend_session_confirm(fs))
            changed = 1;
    }
    if (changed && hud)
        realmrun_hud_sync(hud, fs);
    return changed;
}

/* --- interactive new-game setup phase (T-M4-06 slice 2 + S-M3-02b chrome) -
 *
 * Runs the D-018 setup screen (src/ui/setup_screen.c) over SIDES.DAT-prefilled
 * seats with live controller hotplug BEFORE a session exists. On Start it
 * converts the completed seats via realmrun_newgame_setup_from_seats (the pure
 * bridge) and opens the frontend session; Back quits the run cleanly.
 *
 * S-M3-02-Setup-Chrome: renders the 640x480 SetupScr.pcx layout (S-M3-02b §4:
 * top scenario ribbon, 2x4 side panels for Slots 0..7 with S-M3-02c §3 fixed
 * slot colours, cycler hotspots, orbs, shields, and right-hand options/command
 * panel). When a --data VFS root is supplied, optional PICTS/SETUPSCR.PCX
 * background art and War3.RES Sec 11 / Blob 6 widget coordinates are loaded
 * case-insensitively at run time; otherwise the procedural 2x4 grid and
 * measured S-M3-02b defaults render with zero shipped assets (LEGAL §3/§4).
 * D-016: blocks in SDL_WaitEvent between interactions, presents only on change.
 */

typedef struct {
    SDL_Window   *win;
    SDL_Renderer *ren;
    SDL_Texture  *tex;
    game_fb      *fb;
    uint32_t     *scratch;
    uint32_t      allied_notice_until;
    uint32_t      allied_notice_seq;
    int           allied_notice_timed;
    uint32_t      movement_seq;
} sdl_surface;

static realmrun_options g_active_options;
static realmrun_rotation g_rotation;
static const float k_curvature = 0.06f;
static int g_curved_presented;

typedef struct {
    SDL_Renderer *renderer;
    SDL_Texture *texture;
    uint32_t *pixels;
    int w, h;
} sdl_pixel_texture;

static sdl_pixel_texture g_xbr_output, g_panel_left, g_panel_right;
static int g_setup_panel_ready[2];
static int g_setup_panel_mode[2] = {-1, -1};
static int g_game_panel_ready[2];
static SDL_Renderer *g_game_panel_ren[2];
static int g_game_panel_w[2], g_game_panel_h[2];
static uint64_t g_game_panel_hash[2];
static uint64_t g_game_panel_ep[2];
static uint64_t g_panel_episode_gen;
static uint8_t *g_xbr_source;
static size_t g_xbr_source_capacity;
static int g_xbr_valid;
static rr_protocol g_panel_protocol;
static const realmrun_frontend_session *g_panel_proto_fs;
static int last_human_side = -1;

static void sdl_reset_game_panel_cache(void);
static void sdl_side_display_name(const realmrun_frontend_session *fs,
                                  int side, char *out, size_t cap);
static int sdl_is_side_ai(const realmrun_frontend_session *fs, int side);

static void sdl_reset_side_panels(void)
{
    rr_protocol_reset(&g_panel_protocol);
    sdl_reset_game_panel_cache();
}

static void sdl_reset_game_panel_cache(void)
{
    g_game_panel_ready[0] = g_game_panel_ready[1] = 0;
    if (++g_panel_episode_gen == 0)
        ++g_panel_episode_gen;
}

static void sdl_pixel_texture_free(sdl_pixel_texture *surface)
{
    if (surface == &g_panel_left)
        g_setup_panel_ready[0] = g_game_panel_ready[0] = 0;
    else if (surface == &g_panel_right)
        g_setup_panel_ready[1] = g_game_panel_ready[1] = 0;
    if (surface->texture) SDL_DestroyTexture(surface->texture);
    free(surface->pixels);
    *surface = (sdl_pixel_texture){0};
}

static void sdl_drop_cached_textures(void)
{
    sdl_pixel_texture_free(&g_xbr_output);
    sdl_pixel_texture_free(&g_panel_left);
    sdl_pixel_texture_free(&g_panel_right);
    g_xbr_valid = 0;
}

static int sdl_pixel_texture_prepare(sdl_pixel_texture *surface, SDL_Renderer *ren,
                                      int w, int h, Uint32 format, SDL_ScaleMode filter)
{
    if (surface->renderer == ren && surface->w == w && surface->h == h)
        return 1;
    sdl_pixel_texture_free(surface);
    if (w <= 0 || h <= 0 || w > INT_MAX / 4 || (size_t)w > SIZE_MAX / 4 / h)
        return 0;
    surface->texture = SDL_CreateTexture(ren, format, SDL_TEXTUREACCESS_STREAMING, w, h);
    if (!surface->texture)
        return 0;
    surface->pixels = malloc((size_t)w * h * 4);
    if (!surface->pixels || SDL_SetTextureScaleMode(surface->texture, filter) != 0) {
        sdl_pixel_texture_free(surface);
        return 0;
    }
    surface->renderer = ren;
    surface->w = w;
    surface->h = h;
    return 1;
}

static SDL_Texture *sdl_frame_texture(SDL_Renderer *ren, SDL_Texture *tex,
                                       const game_fb *fb, int uploaded)
{
    if (!realmrun_options_display_xbr(&g_active_options)) {
        g_xbr_valid = 0;
        return tex;
    }
    sdl_pixel_texture *scaled = &g_xbr_output;
    int w = 2 * fb->w, h = 2 * fb->h;
    if (uploaded || scaled->renderer != ren || scaled->w != w || scaled->h != h)
        g_xbr_valid = 0;
    if (!g_xbr_valid) {
        if (!sdl_pixel_texture_prepare(scaled, ren, w, h, SDL_PIXELFORMAT_RGBA32,
                                       SDL_ScaleModeLinear))
            return tex;
        size_t bytes = (size_t)fb->w * fb->h * 4;
        if (bytes > g_xbr_source_capacity) {
            uint8_t *rgba = realloc(g_xbr_source, bytes);
            if (!rgba) return tex;
            g_xbr_source = rgba;
            g_xbr_source_capacity = bytes;
        }
        sdl_expand_rgba(fb, (realmrun_rect){0, 0, fb->w, fb->h}, g_xbr_source);
        if (!realmrun_xbr_scale(g_xbr_source, fb->w, fb->h, (uint8_t *)scaled->pixels, 2) ||
            SDL_UpdateTexture(scaled->texture, NULL, scaled->pixels, w * 4) != 0)
            return tex;
        g_xbr_valid = 1;
    }
    return scaled->texture;
}

static int sdl_rotation_swaps_axes(void)
{
    return g_rotation == REALMRUN_ROT_90 || g_rotation == REALMRUN_ROT_270;
}

static void sdl_compute_present_dst(int fb_w, int fb_h, int out_w, int out_h,
                                    int scale_mode, SDL_Rect *out_dst)
{
    if (sdl_rotation_swaps_axes()) {
        int width = fb_w;
        fb_w = fb_h;
        fb_h = width;
    }
    SDL_Rect dst = { 0, 0, 0, 0 };
    if (fb_w > 0 && fb_h > 0 && out_w > 0 && out_h > 0) {
        int kx = out_w / fb_w;
        int ky = out_h / fb_h;
        int k = kx < ky ? kx : ky;
        if (scale_mode == REALMRUN_SCALE_BORDERLESS) {
            dst.w = out_w;
            dst.h = out_h;
        } else if (scale_mode == REALMRUN_SCALE_INTEGER && k >= 1) {
            dst.w = fb_w * k;
            dst.h = fb_h * k;
        } else if ((int64_t)out_w * fb_h < (int64_t)out_h * fb_w) {
            dst.w = out_w;
            dst.h = (int)((int64_t)out_w * fb_h / fb_w);
        } else {
            dst.w = (int)((int64_t)out_h * fb_w / fb_h);
            dst.h = out_h;
        }
        if (dst.w == 0) dst.w = 1;
        if (dst.h == 0) dst.h = 1;
        dst.x = (out_w - dst.w) / 2;
        dst.y = (out_h - dst.h) / 2;
    }
    *out_dst = dst;
}

#if SDL_VERSION_ATLEAST(2, 0, 18)
static int sdl_copy_curved(SDL_Renderer *ren, SDL_Texture *tex, const SDL_Rect *dst)
{
    enum { COLS = 32, ROWS = 24, STRIDE = COLS + 1 };
    SDL_Vertex vertices[STRIDE * (ROWS + 1)];
    int indices[6 * COLS * ROWS];
    int n = 0;
    for (int row = 0; row <= ROWS; row++) {
        float ty = (float)row / ROWS;
        float v = 2.0f * ty - 1.0f;
        for (int col = 0; col <= COLS; col++) {
            float tx = (float)col / COLS;
            float u = 2.0f * tx - 1.0f;
            float x = dst->x + 0.5f * dst->w * (1.0f + u * (1.0f - k_curvature * v * v));
            float y = dst->y + 0.5f * dst->h * (1.0f + v * (1.0f - k_curvature * u * u));
            Uint8 shade = (Uint8)(255.0f * (1.0f - 0.28f * (u * u + v * v) / 2.0f));
            int i = row * STRIDE + col;
            vertices[i] = (SDL_Vertex){{x, y}, {shade, shade, shade, 255}, {tx, ty}};
            if (row < ROWS && col < COLS) {
                indices[n++] = i;
                indices[n++] = i + 1;
                indices[n++] = i + STRIDE;
                indices[n++] = i + 1;
                indices[n++] = i + STRIDE + 1;
                indices[n++] = i + STRIDE;
            }
        }
    }
    return SDL_RenderGeometry(ren, tex, vertices, STRIDE * (ROWS + 1), indices, n);
}
#endif

static int sdl_copy_frame(SDL_Renderer *ren, SDL_Texture *tex, const SDL_Rect *dst)
{
    static int curved_fallback_noted;
    g_curved_presented = 0;
    if (realmrun_options_display_curved(&g_active_options)) {
#if SDL_VERSION_ATLEAST(2, 0, 18)
        if (g_rotation == REALMRUN_ROT_0 && sdl_copy_curved(ren, tex, dst) == 0) {
            g_curved_presented = 1;
            return 0;
        }
#endif
        if (!curved_fallback_noted) {
            fputs("realmrun: curved CRT unavailable (rotation/renderer), using flat CRT\n", stderr);
            curved_fallback_noted = 1;
        }
    }
    if (g_rotation == REALMRUN_ROT_0)
        return SDL_RenderCopy(ren, tex, NULL, dst);

    SDL_FRect rect = { dst->x, dst->y, dst->w, dst->h };
    if (sdl_rotation_swaps_axes()) {
        rect.x += (dst->w - dst->h) * 0.5f;
        rect.y += (dst->h - dst->w) * 0.5f;
        rect.w = dst->h;
        rect.h = dst->w;
    }
    return SDL_RenderCopyExF(ren, tex, NULL, &rect, g_rotation * 90.0, NULL, SDL_FLIP_NONE);
}

static int sdl_output_to_game(int fb_w, int fb_h, int out_w, int out_h,
                              int x, int y, int *gx, int *gy)
{
    SDL_Rect dst;
    sdl_compute_present_dst(fb_w, fb_h, out_w, out_h, g_active_options.scale_mode, &dst);
    if (dst.w <= 0 || dst.h <= 0) {
        *gx = *gy = 0;
        return 0;
    }
    if (g_rotation != REALMRUN_ROT_0) {
        int swaps_axes = sdl_rotation_swaps_axes();
        int fits_at_1x = out_w >= (swaps_axes ? fb_h : fb_w) &&
                         out_h >= (swaps_axes ? fb_w : fb_h);
        const realmrun_viewport_config vcfg = {
            .game_w = fb_w, .game_h = fb_h,
            .win_w = out_w, .win_h = out_h,
            .fit = g_active_options.scale_mode == REALMRUN_SCALE_INTEGER && fits_at_1x
                ? REALMRUN_FIT_INTEGER : REALMRUN_FIT_NEAREST,
            .rotation = g_rotation
        };
        realmrun_viewport vp;
        realmrun_viewport_compute(&vcfg, &vp);
        /* Use the exact rendered bounds, including borderless stretch. */
        vp.dst_x = dst.x;
        vp.dst_y = dst.y;
        vp.dst_w = dst.w;
        vp.dst_h = dst.h;
        return realmrun_viewport_window_to_game(&vp, x, y, gx, gy);
    }
    x -= dst.x;
    y -= dst.y;
    int inside = x >= 0 && x < dst.w && y >= 0 && y < dst.h;
    if (g_curved_presented) {
        float px = x < 0 ? -1.0f : x >= dst.w ? 1.0f : 2.0f * (x + 0.5f) / dst.w - 1.0f;
        float py = y < 0 ? -1.0f : y >= dst.h ? 1.0f : 2.0f * (y + 0.5f) / dst.h - 1.0f;
        float u = px, v = py;
        for (int i = 0; i < 8; i++) {
            u = px / (1.0f - k_curvature * v * v);
            v = py / (1.0f - k_curvature * u * u);
        }
        *gx = u < -1.0f ? 0 : u >= 1.0f ? fb_w - 1 : (int)((u + 1.0f) * 0.5f * fb_w);
        *gy = v < -1.0f ? 0 : v >= 1.0f ? fb_h - 1 : (int)((v + 1.0f) * 0.5f * fb_h);
        return inside && u >= -1.0f && u < 1.0f && v >= -1.0f && v < 1.0f;
    }
    *gx = x < 0 ? 0 : x >= dst.w ? fb_w - 1 : (int)((int64_t)x * fb_w / dst.w);
    *gy = y < 0 ? 0 : y >= dst.h ? fb_h - 1 : (int)((int64_t)y * fb_h / dst.h);
    return inside;
}

static void sdl_draw_crt_scanlines(SDL_Renderer *ren, const SDL_Rect *dst, int enabled)
{
    SDL_BlendMode blend;
    if (!enabled || dst->w <= 0 || dst->h <= 0 ||
        SDL_GetRenderDrawBlendMode(ren, &blend) != 0 ||
        SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND) != 0)
        return;
    int step = dst->h / 240;
    if (step < 2) step = 2;
    SDL_SetRenderDrawColor(ren, 0, 0, 0, 44);
    for (int y = dst->y + 1; y < dst->y + dst->h; y += step) {
        int inset = 0;
        if (g_curved_presented) {
            float v = 2.0f * (y - dst->y) / dst->h - 1.0f;
            inset = (int)ceilf(0.5f * dst->w * k_curvature * v * v);
            float edge = 1.0f - fabsf(v);
            if (edge < k_curvature) {
                /* On the top and bottom edges, the mesh also scales u by 1 - k. */
                float half_width = (1.0f - k_curvature) * sqrtf(edge / k_curvature);
                int edge_inset = (int)ceilf(0.5f * dst->w * (1.0f - half_width));
                if (edge_inset > inset) inset = edge_inset;
            }
        }
        int left = dst->x + inset;
        int right = dst->x + dst->w - 1 - inset;
        if (left <= right)
            SDL_RenderDrawLine(ren, left, y, right, y);
    }
    SDL_SetRenderDrawBlendMode(ren, blend);
}

static SDL_Texture *g_present_tex;
static int g_applied_display_mode;
static char g_ui_banner[128];
static Uint32 g_ui_banner_until = 0;

static void sdl_save_options_if_changed(void);

static void sdl_reset_framebuffer_texture(sdl_surface *s)
{
    sdl_drop_cached_textures();

    Uint32 format;
    int access, w, h;
    SDL_ScaleMode scale;
    if (SDL_QueryTexture(s->tex, &format, &access, &w, &h) == 0 &&
        SDL_GetTextureScaleMode(s->tex, &scale) == 0) {
        SDL_Texture *tex = SDL_CreateTexture(s->ren, format, access, w, h);
        if (tex) {
            if (SDL_SetTextureScaleMode(tex, scale) == 0) {
                SDL_DestroyTexture(s->tex);
                s->tex = tex;
                g_present_tex = tex;
                return;
            }
            SDL_DestroyTexture(tex);
        }
    }
    fprintf(stderr, "realmrun: could not recreate framebuffer texture: %s\n", SDL_GetError());
}

static void sdl_apply_display_filter(void)
{
    g_applied_display_mode = g_active_options.display_mode;
    if (!realmrun_options_display_xbr(&g_active_options)) {
        sdl_pixel_texture_free(&g_xbr_output);
        free(g_xbr_source);
        g_xbr_source = NULL;
        g_xbr_source_capacity = 0;
        g_xbr_valid = 0;
    }
    if (g_present_tex) {
        SDL_SetTextureScaleMode(g_present_tex,
            realmrun_options_display_nearest(&g_active_options) ? SDL_ScaleModeNearest : SDL_ScaleModeLinear);
    }
}

static void sdl_cycle_display_mode(int dir)
{
    g_active_options.display_mode = (g_active_options.display_mode + dir + REALMRUN_DISPLAY_COUNT) % REALMRUN_DISPLAY_COUNT;
    realmrun_options_apply_display_mode(&g_active_options);
    sdl_apply_display_filter();
    snprintf(g_ui_banner, sizeof g_ui_banner, "Display: %s", realmrun_display_mode_name(g_active_options.display_mode));
    g_ui_banner_until = SDL_GetTicks() + 1800u;
    sdl_save_options_if_changed();
}

static void sdl_toggle_side_panels(void)
{
    g_active_options.side_panels ^= 1;
    g_game_panel_ready[0] = g_game_panel_ready[1] = 0;
    snprintf(g_ui_banner, sizeof g_ui_banner, "Side panels: %s",
             g_active_options.side_panels ? "on" : "off");
    g_ui_banner_until = SDL_GetTicks() + 1800u;
    sdl_save_options_if_changed();
}

static void sdl_toggle_fullscreen(SDL_Window *win)
{
    Uint32 mode = SDL_GetWindowFlags(win) & SDL_WINDOW_FULLSCREEN ? 0 : SDL_WINDOW_FULLSCREEN_DESKTOP;
    (void)SDL_SetWindowFullscreen(win, mode);
}

static int sdl_is_fullscreen_key(SDL_Keycode k, Uint16 mod)
{
    if (mod & KMOD_SHIFT) return 0;
    return k == SDLK_F11 || ((k == SDLK_RETURN || k == SDLK_KP_ENTER) && (mod & KMOD_ALT));
}

static void sdl_draw_setup_panels(SDL_Renderer *ren, int out_w, int out_h, const SDL_Rect *dst)
{
    rr_rect left, right;
    int scale;
    if (g_rotation != REALMRUN_ROT_0 || !g_active_options.side_panels ||
        (int64_t)out_w * 3 <= (int64_t)out_h * 4 ||
        !rr_sidepanel_layout(out_w, out_h, dst->x, dst->y, dst->w, dst->h,
                             &left, &right, &scale))
        return;

    const char *display_name = realmrun_display_mode_name(g_active_options.display_mode);
    sdl_pixel_texture *panels[] = {&g_panel_left, &g_panel_right};
    const rr_rect rects[] = {left, right};
    for (int i = 0; i < 2; ++i) {
        sdl_pixel_texture *panel = panels[i];
        rr_rect r = rects[i];
        int pw = r.w / scale, ph = r.h / scale;
        int need_regen = !g_setup_panel_ready[i] || panel->renderer != ren ||
                         panel->w != pw || panel->h != ph ||
                         g_setup_panel_mode[i] != (int)g_active_options.display_mode;
        if (need_regen) {
            g_setup_panel_ready[i] = g_game_panel_ready[i] = 0;
            if (!sdl_pixel_texture_prepare(panel, ren, pw, ph,
                                           SDL_PIXELFORMAT_ABGR8888, SDL_ScaleModeNearest))
                continue;
            rr_sidepanel_draw_setup(panel->pixels, pw, ph, i, display_name, "v1.7.1");
            if (SDL_UpdateTexture(panel->texture, NULL, panel->pixels, pw * 4) != 0)
                continue;
            g_setup_panel_ready[i] = 1;
            g_setup_panel_mode[i] = (int)g_active_options.display_mode;
        }
        SDL_Rect dest = {r.x, r.y, r.w, r.h};
        SDL_RenderCopy(ren, panel->texture, NULL, &dest);
    }
}

static void setup_present_ex(sdl_surface *s, int show_panels)
{
    realmrun_rect whole = { 0, 0, s->fb->w, s->fb->h };
    if (upload_rect(s->tex, s->fb, whole, s->scratch) == 0) {
        int out_w = 0, out_h = 0;
        if (SDL_GetRendererOutputSize(s->ren, &out_w, &out_h) != 0)
            SDL_GetWindowSize(s->win, &out_w, &out_h);
        if (out_w <= 0) out_w = s->fb->w;
        if (out_h <= 0) out_h = s->fb->h;
        SDL_Rect dst;
        sdl_compute_present_dst(s->fb->w, s->fb->h, out_w, out_h,
                                g_active_options.scale_mode, &dst);
        SDL_SetRenderDrawColor(s->ren, 0, 0, 0, 255);
        SDL_RenderClear(s->ren);
        sdl_copy_frame(s->ren, sdl_frame_texture(s->ren, s->tex, s->fb, 1), &dst);
        sdl_draw_crt_scanlines(s->ren, &dst, g_active_options.crt_scanlines);
        if (show_panels)
            sdl_draw_setup_panels(s->ren, out_w, out_h, &dst);
        SDL_RenderPresent(s->ren);
    }
}

static void setup_present(sdl_surface *s) { setup_present_ex(s, 0); }

static void menu_screen_present(sdl_surface *s)
{ setup_present_ex(s, 1); }

static void setup_screen_present(sdl_surface *s)
{ setup_present_ex(s, 1); }

static const char *scenario_title_from_path(const char *dir, char *buf, size_t cap)
{
    if (!dir || !*dir || !buf || cap == 0)
        return NULL;
    size_t len = strlen(dir);
    while (len > 0 && (dir[len - 1] == '/' || dir[len - 1] == '\\'))
        len--;
    if (len == 0)
        return NULL;
    size_t start = len;
    while (start > 0 && dir[start - 1] != '/' && dir[start - 1] != '\\')
        start--;
    size_t n = len - start;
    if (n == 0 || (n == 1 && dir[start] == '.') ||
        (n == 2 && dir[start] == '.' && dir[start + 1] == '.'))
        return NULL;
    if (n >= cap)
        n = cap - 1;
    memcpy(buf, dir + start, n);
    buf[n] = '\0';
    return buf;
}

static int      g_cursor_visible = 0;

/* Optional phase observer (P2-CAMPAIGN-GUI-LOOP-TEST): the headless harness
 * keys its scripted SDL event stream on these transitions. NULL (default) is
 * a pure no-op; see realmrun_sdl_loop.h for the phase tags. */
static realmrun_sdl_phase_observer g_phase_observer = NULL;
static void *g_phase_observer_user = NULL;

void realmrun_sdl_loop_set_phase_observer(realmrun_sdl_phase_observer fn,
                                          void *user)
{
    g_phase_observer = fn;
    g_phase_observer_user = user;
}

static void sdl_phase(const char *phase, const char *detail)
{
    if (g_phase_observer)
        g_phase_observer(g_phase_observer_user, phase, detail);
}

/* P2-CUTSCENE-QUIT-SEAM: injectable movie backend for the headless GUI-loop
 * harness (tests/test_campaign_gui_loop.c). NULL (the default, and what every
 * production binary leaves in place) keeps the system libav backend that
 * realmrun_movie_init selects for a NULL backend argument; the tests install a
 * synthetic frame source so the campaign cutscene chain in
 * sdl_campaign_advance_win plays deterministically without decodable game
 * data. Set BEFORE realmrun_sdl_loop_run; not thread-safe against it. */
static const realmrun_movie_backend *g_movie_backend_override;
static void *g_movie_backend_user;

void realmrun_sdl_loop_set_movie_backend(const realmrun_movie_backend *backend,
                                         void *user)
{
    g_movie_backend_override = backend;
    g_movie_backend_user = user;
}

static float    g_cursor_fx = 320.0f;
static float    g_cursor_fy = 240.0f;
static int      g_cursor_x = 320;
static int      g_cursor_y = 240;
static uint32_t g_last_stick_ms = 0;
static uint32_t g_last_rstick_ms = 0;
static uint32_t g_last_menu_stick_ms = 0;
static float    g_cam_accum_x = 0.0f;
static float    g_cam_accum_y = 0.0f;
static uint32_t g_last_touch_ms = 0;
static uint32_t g_window_open_ms = 0;
static int      g_mouse_seen_first = 0;
static realmrun_pcx g_menu_cursors_art;
static realmrun_pcx g_dlg_cmbt_art;
static realmrun_pcx g_cmbtpics_art;
static realmrun_pcx g_killpics_art;
static realmrun_pcx g_dlg_deth_art;
static realmrun_pcx g_pvictory_art;
static realmrun_pcx g_pdefeat_art;
static realmrun_pcx g_dlg_smal_art;
static realmrun_pcx g_but_med_art;
static realmrun_pcx g_but_smal_art;
static realmrun_pcx g_victory_art;
static realmrun_pcx g_bribe_art;
static realmrun_pcx g_sage_art;
static realmrun_pcx g_items_art;
static realmrun_pcx g_dlg_hinf_art;
static realmrun_pcx g_dlg_ipop_art;
static realmrun_pcx g_dlg_abil_art;
static realmrun_pcx g_dlg_big_art;
static realmrun_pcx g_dlg_med_art;
static realmrun_pcx g_butt_std_art;
static realmrun_pcx g_dlg_msg_art;
static realmrun_pcx g_frame200_art;
static realmrun_pcx g_quest_art;
static realmrun_pcx g_advisor_art[4];
static realmrun_pcx g_raze_art;
static realmrun_pcx g_hidden_art;
static realmrun_pcx g_hero_male_art[REALMRUN_HUD_MAX_HER_ART];
static realmrun_pcx g_hero_female_art[REALMRUN_HUD_MAX_HER_ART];
static realmrun_pcx g_unit_kind_art[REALMRUN_HUD_MAX_UNIT_KINDS];
static char         g_unit_kind_name[REALMRUN_HUD_MAX_UNIT_KINDS][32];
static int          g_unit_kind_count = 0;
static int g_active_options_init = 0;
static int g_synced_w3cp_core = -1;
static int g_synced_w3cp_tweaks = -1;
static realmrun_options g_last_saved_options;
static int g_have_last_saved_options = 0;

static void sdl_ensure_active_options(const realmrun_sdl_loop_opts *opts)
{
    if (opts && opts->have_game_options) {
        g_active_options = opts->game_options;
        realmrun_options_clamp(&g_active_options);
        g_active_options_init = 1;
    } else if (!g_active_options_init) {
        realmrun_options_default(&g_active_options);
        char opt_path[1024];
        if (realmrun_options_default_path(opt_path, sizeof(opt_path)))
            (void)realmrun_options_load(&g_active_options, opt_path);
        g_active_options_init = 1;
    }
    if (opts) {
        switch (opts->fit) {
        case REALMRUN_FIT_INTEGER: g_active_options.scale_mode = REALMRUN_SCALE_INTEGER; break;
        case REALMRUN_FIT_FILL: g_active_options.scale_mode = REALMRUN_SCALE_BORDERLESS; break;
        case REALMRUN_FIT_LINEAR: g_active_options.scale_mode = REALMRUN_SCALE_FIT; break;
        default: break;
        }
    }
    if (g_synced_w3cp_core < 0) {
        g_synced_w3cp_core = g_active_options.w3cp_core ? 1 : 0;
        g_synced_w3cp_tweaks = g_active_options.w3cp_tweaks ? 1 : 0;
    }
    if (!g_have_last_saved_options) {
        g_last_saved_options = g_active_options;
        g_have_last_saved_options = 1;
    }
}

static void sdl_save_options_if_changed(void)
{
    if (g_have_last_saved_options &&
        memcmp(&g_active_options, &g_last_saved_options, sizeof(g_active_options)) == 0)
        return;
    char path[1024];
    if (realmrun_options_default_path(path, sizeof(path)) &&
        realmrun_options_save(&g_active_options, path) == REALMRUN_OK) {
        g_last_saved_options = g_active_options;
        g_have_last_saved_options = 1;
    }
}

static void sdl_handle_window_options(SDL_Window *win, realmrun_sdl_audio *audio,
                                      const SDL_WindowEvent *event)
{
    if (event->windowID != SDL_GetWindowID(win))
        return;
    if (event->event == SDL_WINDOWEVENT_FOCUS_LOST && audio && g_active_options.mute_unfocused)
        realmrun_sdl_audio_set_unfocused(audio, 1);
    if (event->event == SDL_WINDOWEVENT_FOCUS_GAINED && audio)
        realmrun_sdl_audio_set_unfocused(audio, 0);
    if (event->event != SDL_WINDOWEVENT_SIZE_CHANGED &&
        event->event != SDL_WINDOWEVENT_MAXIMIZED && event->event != SDL_WINDOWEVENT_RESTORED)
        return;
    Uint32 flags = SDL_GetWindowFlags(win);
    if (flags & (SDL_WINDOW_FULLSCREEN | SDL_WINDOW_MINIMIZED))
        return;
    g_active_options.win_maximized = (flags & SDL_WINDOW_MAXIMIZED) != 0;
    /* Preserve the normal rectangle that SDL will restore after maximizing. */
    if (!g_active_options.win_maximized) {
        int w, h;
        SDL_GetWindowSize(win, &w, &h);
        g_active_options.win_w = w;
        g_active_options.win_h = h;
        realmrun_options_clamp(&g_active_options);
    }
}

static void sdl_sync_live_options(realmrun_sdl_loop_opts *opts,
                                  realmrun_frontend_session *fs,
                                  int save_disk)
{
    realmrun_options_clamp(&g_active_options);
    if (g_active_options.display_mode != g_applied_display_mode)
        sdl_apply_display_filter();
    int w3cp_changed = (g_active_options.w3cp_core ? 1 : 0) != g_synced_w3cp_core ||
                       (g_active_options.w3cp_tweaks ? 1 : 0) != g_synced_w3cp_tweaks;
    int apply_cp = save_disk && (!opts || !opts->codepatch_cli_override || w3cp_changed);
    if (opts) {
        opts->game_options = g_active_options;
        opts->have_game_options = 1;
        if (opts->audio) {
            realmrun_sdl_audio_set_volumes(
                opts->audio,
                (g_active_options.master_vol * 256 + 50) / 100,
                (g_active_options.sfx_vol    * 256 + 50) / 100,
                (g_active_options.music_vol  * 256 + 50) / 100);
            if (!g_active_options.mute_unfocused)
                realmrun_sdl_audio_set_unfocused(opts->audio, 0);
        }
        if (apply_cp) {
            realmrun_options_apply_codepatch(&g_active_options, &opts->codepatch);
            opts->have_codepatch = 1;
            opts->codepatch_cli_override = 0;
        }
    }
    if (fs && fs->opened && apply_cp) {
        realmrun_options_apply_codepatch(&g_active_options, &fs->codepatch);
        fs->session.codepatch = &fs->codepatch;
        fs->session.game.codepatch = &fs->codepatch;
    }
    if (apply_cp) {
        g_synced_w3cp_core = g_active_options.w3cp_core ? 1 : 0;
        g_synced_w3cp_tweaks = g_active_options.w3cp_tweaks ? 1 : 0;
    }
    if (save_disk)
        sdl_save_options_if_changed();
}

static const char *sdl_setup_rules_name(const realmrun_sdl_loop_opts *opts,
                                        const realmrun_vfs *vfs)
{
    if (opts->setup_rules_name && *opts->setup_rules_name)
        return opts->setup_rules_name;
    if (!opts->setup_data_dir || !*opts->setup_data_dir)
        return NULL;
    if (g_active_options.ruleset_profile == REALMRUN_RULESET_FRONTIER) {
        realmrun_vfs *owned = NULL;
        if (!vfs &&
            realmrun_vfs_open(&owned, opts->setup_data_dir, NULL, NULL) == REALMRUN_OK)
            vfs = owned;
        char path[4096];
        int found = vfs &&
            realmrun_vfs_resolve(vfs, "Frontier.rul", path, sizeof(path)) == REALMRUN_OK;
        realmrun_vfs_close(owned);
        if (found)
            return "Frontier.rul";
    }
    return "Default.rul";
}

static int sdl_step_delay_ms(void)
{
    switch (g_active_options.game_speed) {
    case REALMRUN_SPEED_SLOW:    return 120;
    case REALMRUN_SPEED_FAST:    return 25;
    case REALMRUN_SPEED_INSTANT: return 0;
    default:                     return 80;
    }
}

static int sdl_default_saves_dir(char *dir, size_t cap)
{
    char base[1024];
    if (realmrun_vfs_save_dir(base, sizeof(base)) != REALMRUN_OK)
        return 0;
    int n = snprintf(dir, cap, "%s/saves", base);
    return n > 0 && (size_t)n < cap;
}

static int sdl_replace_file(const char *src, const char *dst)
{
#ifdef _WIN32
    return MoveFileExA(src, dst, MOVEFILE_REPLACE_EXISTING) ? 0 : -1;
#else
    return rename(src, dst);
#endif
}

static void sdl_maybe_autosave(realmrun_frontend_session *fs)
{
    if (!fs || !fs->opened || g_active_options.autosave == REALMRUN_AUTOSAVE_OFF)
        return;
    const realmrun_game *g = &fs->session.game;
    if (g_active_options.autosave == REALMRUN_AUTOSAVE_EVERY_5_TURNS &&
        g->turn > 1 && (g->turn % 5) != 0)
        return;
    const char *vd = getenv("SDL_VIDEODRIVER");
    if (vd && strcmp(vd, "dummy") == 0 && !getenv("REALMRUN_AUTOSAVE_TEST"))
        return;
    char dir[1030], src[1050], dst[1050], tmp[1050];
    if (!sdl_default_saves_dir(dir, sizeof(dir)) || rr_mkdir_p(dir, 0755) != 0)
        return;

    snprintf(tmp, sizeof(tmp), "%s/autosave_tmp.rrsv", dir);
    if (realmrun_frontend_session_save_file(fs, tmp) != REALMRUN_OK) {
        remove(tmp);
        return;
    }

    for (int i = 4; i >= 1; i--) {
        snprintf(src, sizeof(src), "%s/autosave_%d.rrsv", dir, i);
        snprintf(dst, sizeof(dst), "%s/autosave_%d.rrsv", dir, i + 1);
        struct stat st;
        if (stat(src, &st) == 0 && S_ISREG(st.st_mode))
            (void)sdl_replace_file(src, dst);
    }
    snprintf(dst, sizeof(dst), "%s/autosave_1.rrsv", dir);
    /* Keep the completed temporary save if the final replacement fails. */
    (void)sdl_replace_file(tmp, dst);
}

static int sdl_is_real_mouse_motion(const SDL_Event *ev)
{
    if (!ev || ev->type != SDL_MOUSEMOTION)
        return 0;
    if (ev->motion.which == SDL_TOUCH_MOUSEID)
        return 0;
    if (g_last_touch_ms != 0 && SDL_GetTicks() - g_last_touch_ms < 250u)
        return 0;
    if (ev->motion.xrel == 0 && ev->motion.yrel == 0)
        return 0;
    /* Ignore the initial synthetic window-enter motion event emitted by
     * Wayland/X11/Cocoa right after SDL_CreateWindow when no mouse moved. */
    if (!g_mouse_seen_first) {
        g_mouse_seen_first = 1;
        if (SDL_GetTicks() - g_window_open_ms < 400u &&
            ev->motion.state == 0u &&
            ev->motion.xrel == ev->motion.x &&
            ev->motion.yrel == ev->motion.y) {
            return 0;
        }
    }
    return 1;
}

static void sdl_blit_cursor_pcx(game_fb *fb, const realmrun_pcx *pcx,
                                int cx, int cy, int col, int row, int hx, int hy);

static void setup_render(sdl_surface *s, const realmrun_setup_screen *scr,
                         const realmrun_setup_chrome_config *chrome_cfg)
{
    realmrun_setup_render_chrome(scr, chrome_cfg,
                                 s->fb->pixels, s->fb->w, s->fb->h, s->fb->w,
                                 s->fb->palette);
    if (g_cursor_visible && g_menu_cursors_art.pixels)
        sdl_blit_cursor_pcx(s->fb, &g_menu_cursors_art, g_cursor_x, g_cursor_y, 0, 0, 0, 0);
    setup_screen_present(s);
}

static int sdl_load_pcx(realmrun_vfs *vfs, const char *rel1, const char *rel2,
                        realmrun_pcx *out)
{
    memset(out, 0, sizeof(*out));
    if (!vfs) return 0;
    unsigned char *raw = NULL;
    size_t len = 0;
    if ((rel1 && realmrun_vfs_read_file(vfs, rel1, &raw, &len) == REALMRUN_OK) ||
        (rel2 && realmrun_vfs_read_file(vfs, rel2, &raw, &len) == REALMRUN_OK)) {
        realmrun_err e = realmrun_pcx_decode(raw, len, out);
        free(raw);
        return e == REALMRUN_OK;
    }
    return 0;
}

static uint8_t sdl_nearest_rgb(const uint8_t pal[768], uint8_t r, uint8_t g, uint8_t b)
{
    int best = 0;
    int best_d = 0x7fffffff;
    for (int i = 0; i < 256; i++) {
        int pr = (int)pal[3 * i + 0];
        int pg = (int)pal[3 * i + 1];
        int pb = (int)pal[3 * i + 2];
        if (i > 0 && ((pr >= 248 && pg <= 8 && pb >= 248) ||
                      (pr <= 20 && pg >= 248 && pb <= 20)))
            continue;
        int dr = (int)r - pr;
        int dg = (int)g - pg;
        int db = (int)b - pb;
        int d = dr * dr + dg * dg + db * db;
        if (d < best_d) {
            best_d = d;
            best = i;
        }
    }
    return (uint8_t)best;
}

static void sdl_fb_fill(game_fb *fb, int x, int y, int w, int h, uint8_t idx)
{
    for (int ry = 0; ry < h; ry++) {
        int dy = y + ry;
        if (dy < 0 || dy >= fb->h) continue;
        uint8_t *row = fb->pixels + (size_t)dy * (size_t)fb->w;
        for (int rx = 0; rx < w; rx++) {
            int dx = x + rx;
            if (dx >= 0 && dx < fb->w) row[dx] = idx;
        }
    }
}

static void sdl_fb_frame(game_fb *fb, int x, int y, int w, int h, uint8_t idx)
{
    if (w <= 0 || h <= 0) return;
    sdl_fb_fill(fb, x, y, w, 1, idx);
    sdl_fb_fill(fb, x, y + h - 1, w, 1, idx);
    sdl_fb_fill(fb, x, y, 1, h, idx);
    sdl_fb_fill(fb, x + w - 1, y, 1, h, idx);
}

static void sdl_blit_pcx_sub(game_fb *fb, int dst_x, int dst_y,
                             const realmrun_pcx *pcx,
                             int src_x, int src_y, int src_w, int src_h,
                             int transparent)
{
    if (!fb || !pcx || !pcx->pixels || src_w <= 0 || src_h <= 0) return;
    if (src_x < 0 || src_y < 0 ||
        src_x + src_w > (int)pcx->width ||
        src_y + src_h > (int)pcx->height)
        return;

    uint8_t lut[256];
    uint8_t key[256];
    memset(key, 0, sizeof(key));
    if (transparent) {
        key[0] = 1;
        key[pcx->pixels[0]] = 1;
    }
    for (int i = 0; i < 256; i++) {
        uint8_t r = pcx->palette[3 * i + 0];
        uint8_t g = pcx->palette[3 * i + 1];
        uint8_t b = pcx->palette[3 * i + 2];
        if (transparent && ((r >= 248 && g <= 8 && b >= 248) ||
                            (r <= 20 && g >= 248 && b <= 20)))
            key[i] = 1;
        lut[i] = sdl_nearest_rgb(fb->palette, r, g, b);
    }

    for (int ry = 0; ry < src_h; ry++) {
        int dy = dst_y + ry;
        if (dy < 0 || dy >= fb->h) continue;
        const uint8_t *srow = pcx->pixels + (size_t)(src_y + ry) * pcx->width + (size_t)src_x;
        uint8_t *drow = fb->pixels + (size_t)dy * (size_t)fb->w;
        for (int rx = 0; rx < src_w; rx++) {
            int dx = dst_x + rx;
            if (dx < 0 || dx >= fb->w) continue;
            uint8_t idx = srow[rx];
            if (key[idx]) continue;
            drow[dx] = lut[idx];
        }
    }
}

static void sdl_text_centered(game_fb *fb, int cx, int y, const char *str, uint8_t idx)
{
    if (!str) return;
    int len = (int)strlen(str);
    int tw = len > 0 ? (len * 6 - 1) : 0;
    realmrun_hud_font_text(fb->pixels, fb->w, fb->h, fb->w, cx - tw / 2, y, str, idx);
}

static void sdl_text_centered_shadow(game_fb *fb, int cx, int y, const char *str,
                                     uint8_t fg, uint8_t sh)
{
    if (!str) return;
    sdl_text_centered(fb, cx + 1, y + 1, str, sh);
    sdl_text_centered(fb, cx, y, str, fg);
}

static void sdl_text_shadow(game_fb *fb, int x, int y, const char *str,
                            uint8_t fg, uint8_t sh)
{
    if (!fb || !str) return;
    realmrun_hud_font_text(fb->pixels, fb->w, fb->h, fb->w, x + 1, y + 1, str, sh);
    realmrun_hud_font_text(fb->pixels, fb->w, fb->h, fb->w, x, y, str, fg);
}

static void sdl_populate_shield_sheet(realmrun_vfs *vfs, realmrun_pcx *shield_art)
{
    if (!vfs || !shield_art || !shield_art->pixels ||
        shield_art->width < 159 || shield_art->height < 111)
        return;

    static const char *const bg_files[8] = {
        "shield/bwhite.pcx",  "shield/byellow.pcx",
        "shield/borange.pcx", "shield/bred.pcx",
        "shield/bgreen.pcx",  "shield/bblue.pcx",
        "shield/bcyan.pcx",   "shield/bblack.pcx"
    };
    static const char *const crest_files[8] = {
        "shield/credlion.pcx", "shield/cblaksun.pcx",
        "shield/cblkeagl.pcx", "shield/cyellion.pcx",
        "shield/cwhibow.pcx",  "shield/cwhilion.pcx",
        "shield/cship.pcx",    "shield/cwhiskul.pcx"
    };

    for (int slot = 0; slot < 8; slot++) {
        int dst_x = (slot % 3) * 53;
        int dst_y = (slot / 3) * 37;
        realmrun_pcx bg, cr;
        if (sdl_load_pcx(vfs, bg_files[slot], NULL, &bg)) {
            int cw = (int)bg.width < 53 ? (int)bg.width : 53;
            int ch = (int)bg.height < 37 ? (int)bg.height : 37;
            for (int ry = 0; ry < ch; ry++) {
                const uint8_t *srow = bg.pixels + (size_t)ry * bg.width;
                uint8_t *drow = shield_art->pixels +
                                (size_t)(dst_y + ry) * shield_art->width +
                                (size_t)dst_x;
                for (int rx = 0; rx < cw; rx++) {
                    uint8_t idx = srow[rx];
                    uint8_t r = bg.palette[3 * idx + 0];
                    uint8_t g = bg.palette[3 * idx + 1];
                    uint8_t b = bg.palette[3 * idx + 2];
                    if (idx == 0 || idx == 12 || idx == 101 ||
                        (r >= 248 && g <= 8 && b >= 248))
                        continue;
                    drow[rx] = idx;
                }
            }
            realmrun_pcx_free(&bg);
        }
        if (sdl_load_pcx(vfs, crest_files[slot], NULL, &cr)) {
            int cw = (int)cr.width < 53 ? (int)cr.width : 53;
            int ch = (int)cr.height < 37 ? (int)cr.height : 37;
            for (int ry = 0; ry < ch; ry++) {
                const uint8_t *srow = cr.pixels + (size_t)ry * cr.width;
                uint8_t *drow = shield_art->pixels +
                                (size_t)(dst_y + ry) * shield_art->width +
                                (size_t)dst_x;
                for (int rx = 0; rx < cw; rx++) {
                    uint8_t idx = srow[rx];
                    uint8_t r = cr.palette[3 * idx + 0];
                    uint8_t g = cr.palette[3 * idx + 1];
                    uint8_t b = cr.palette[3 * idx + 2];
                    if (idx == 0 || idx == 12 || idx == 101 ||
                        (r >= 248 && g <= 8 && b >= 248))
                        continue;
                    drow[rx] = idx;
                }
            }
            realmrun_pcx_free(&cr);
        }
    }
}

static void sdl_scale_win_xy_to_out(SDL_Window *win, int out_w, int out_h,
                                    int *wx, int *wy)
{
    int win_w = 0, win_h = 0;
    if (!win || !wx || !wy)
        return;
    SDL_GetWindowSize(win, &win_w, &win_h);
    if (win_w > 0 && win_h > 0 && out_w > 0 && out_h > 0 &&
        (out_w != win_w || out_h != win_h)) {
        *wx = (int)(((int64_t)(*wx) * out_w) / win_w);
        *wy = (int)(((int64_t)(*wy) * out_h) / win_h);
    }
}

static void sdl_win_to_game(SDL_Window *win, SDL_Renderer *ren,
                            int game_w, int game_h, int wx, int wy,
                            int *gx, int *gy)
{
    int out_w = 0, out_h = 0;
    if (SDL_GetRendererOutputSize(ren, &out_w, &out_h) != 0)
        SDL_GetWindowSize(win, &out_w, &out_h);
    if (out_w <= 0) out_w = game_w;
    if (out_h <= 0) out_h = game_h;
    sdl_scale_win_xy_to_out(win, out_w, out_h, &wx, &wy);
    if (!sdl_output_to_game(game_w, game_h, out_w, out_h, wx, wy, gx, gy)) {
        *gx = -1;
        *gy = -1;
    }
}

static void sdl_touch_to_game(SDL_Window *win, SDL_Renderer *ren,
                              int game_w, int game_h, float tfx, float tfy,
                              int *gx, int *gy)
{
    int out_w = 0, out_h = 0;
    if (SDL_GetRendererOutputSize(ren, &out_w, &out_h) != 0)
        SDL_GetWindowSize(win, &out_w, &out_h);
    if (out_w <= 0) out_w = game_w;
    if (out_h <= 0) out_h = game_h;
    int wx = (int)(tfx * (float)out_w);
    int wy = (int)(tfy * (float)out_h);
    if (!sdl_output_to_game(game_w, game_h, out_w, out_h, wx, wy, gx, gy)) {
        *gx = -1;
        *gy = -1;
    }
}

#define SDL_MAX_OPEN_PADS 8
static SDL_GameController *g_open_pads[SDL_MAX_OPEN_PADS];
static SDL_Joystick       *g_open_joys[SDL_MAX_OPEN_PADS];
static SDL_JoystickID      g_open_pad_ids[SDL_MAX_OPEN_PADS];
enum { PAD_BACK_UP, PAD_BACK_PENDING, PAD_BACK_USED };
static uint8_t g_pad_back_state[SDL_MAX_OPEN_PADS];

static int sdl_display_shortcut(SDL_Event *ev)
{
    if (ev->type == SDL_KEYDOWN && (ev->key.keysym.mod & KMOD_SHIFT)) {
        if (ev->key.keysym.sym == SDLK_F11) {
            if (!ev->key.repeat)
                sdl_cycle_display_mode((ev->key.keysym.mod & KMOD_CTRL) ? -1 : 1);
            return 1;
        }
        if (ev->key.keysym.sym == SDLK_F12) {
            if (!ev->key.repeat) sdl_toggle_side_panels();
            return 1;
        }
    }
    if (ev->type != SDL_CONTROLLERBUTTONDOWN && ev->type != SDL_CONTROLLERBUTTONUP)
        return 0;

    int slot = 0;
    while (slot < SDL_MAX_OPEN_PADS &&
           (!g_open_pads[slot] || g_open_pad_ids[slot] != ev->cbutton.which))
        slot++;
    if (slot == SDL_MAX_OPEN_PADS)
        return 0;
    uint8_t *back = &g_pad_back_state[slot];
    Uint8 button = ev->cbutton.button;
    if (button == SDL_CONTROLLER_BUTTON_BACK) {
        if (ev->type == SDL_CONTROLLERBUTTONDOWN) {
            *back = PAD_BACK_PENDING;
            return 1;
        }
        int pending = *back == PAD_BACK_PENDING;
        *back = PAD_BACK_UP;
        if (!pending) return 1;
        /* Dispatch a plain Back tap only after it can no longer form a chord. */
        ev->type = SDL_CONTROLLERBUTTONDOWN;
        ev->cbutton.state = SDL_PRESSED;
        return 0;
    }
    if (ev->type != SDL_CONTROLLERBUTTONDOWN || *back == PAD_BACK_UP)
        return 0;
    if (button == SDL_CONTROLLER_BUTTON_X)
        sdl_toggle_side_panels();
    else if (button == SDL_CONTROLLER_BUTTON_RIGHTSHOULDER || button == SDL_CONTROLLER_BUTTON_LEFTSHOULDER)
        sdl_cycle_display_mode(button == SDL_CONTROLLER_BUTTON_RIGHTSHOULDER ? 1 : -1);
    else
        return 0;
    *back = PAD_BACK_USED;
    return 1;
}

static void sdl_blit_cursor_pcx(game_fb *fb, const realmrun_pcx *pcx,
                                int cx, int cy, int col, int row, int hx, int hy)
{
    if (!fb || !fb->pixels || !pcx || !pcx->pixels ||
        pcx->width < 288 || pcx->height < 200)
        return;
    int src_x = col * 32;
    int src_y = row * 25;
    if (src_x < 0 || src_y < 0 ||
        src_x + 32 > (int)pcx->width || src_y + 25 > (int)pcx->height)
        return;

    uint8_t lut[256];
    uint8_t key[256];
    memset(key, 0, sizeof(key));
    key[11] = 1; /* Cursors.pcx uses index 11 (255,0,255) for background; index 10 (pixels[0]) is black outline */
    for (int i = 0; i < 256; i++) {
        uint8_t r = pcx->palette[3 * i + 0];
        uint8_t g = pcx->palette[3 * i + 1];
        uint8_t b = pcx->palette[3 * i + 2];
        if ((r >= 248 && g <= 8 && b >= 248) ||
            (r <= 20 && g >= 248 && b <= 20))
            key[i] = 1;
        lut[i] = sdl_nearest_rgb(fb->palette, r, g, b);
    }

    int dst_x = cx - hx;
    int dst_y = cy - hy;
    for (int ry = 0; ry < 25; ry++) {
        int dy = dst_y + ry;
        if (dy < 0 || dy >= fb->h) continue;
        const uint8_t *srow = pcx->pixels + (size_t)(src_y + ry) * pcx->width + (size_t)src_x;
        uint8_t *drow = fb->pixels + (size_t)dy * (size_t)fb->w;
        for (int rx = 0; rx < 32; rx++) {
            int dx = dst_x + rx;
            if (dx < 0 || dx >= fb->w) continue;
            uint8_t idx = srow[rx];
            if (key[idx]) continue;
            drow[dx] = lut[idx];
        }
    }
}

static int sdl_left_stick_deflected(int *out_ax, int *out_ay)
{
    const int deadzone = 8500;
    int best_ax = 0, best_ay = 0, best_mag = 0;
    if (g_last_touch_ms != 0 && SDL_GetTicks() - g_last_touch_ms < 250u)
        return 0;
    for (int i = 0; i < SDL_MAX_OPEN_PADS; i++) {
        if (g_open_pads[i]) {
            int lx = SDL_GameControllerGetAxis(g_open_pads[i], SDL_CONTROLLER_AXIS_LEFTX);
            int ly = SDL_GameControllerGetAxis(g_open_pads[i], SDL_CONTROLLER_AXIS_LEFTY);
            int lmag = (lx < 0 ? -lx : lx) + (ly < 0 ? -ly : ly);
            if (((lx < -deadzone || lx > deadzone) ||
                 (ly < -deadzone || ly > deadzone)) && lmag > best_mag) {
                best_ax = lx;
                best_ay = ly;
                best_mag = lmag;
            }
        } else if (g_open_joys[i]) {
            int ax = SDL_JoystickGetAxis(g_open_joys[i], 0);
            int ay = SDL_JoystickGetAxis(g_open_joys[i], 1);
            int mag = (ax < 0 ? -ax : ax) + (ay < 0 ? -ay : ay);
            if (((ax < -deadzone || ax > deadzone) ||
                 (ay < -deadzone || ay > deadzone)) && mag > best_mag) {
                best_ax = ax;
                best_ay = ay;
                best_mag = mag;
            }
        }
    }
    if (out_ax) *out_ax = best_ax;
    if (out_ay) *out_ay = best_ay;
    return best_mag > 0 ? 1 : 0;
}

static int sdl_right_stick_deflected(int *out_ax, int *out_ay)
{
    const int deadzone = 8500;
    int best_ax = 0, best_ay = 0, best_mag = 0;
    if (g_last_touch_ms != 0 && SDL_GetTicks() - g_last_touch_ms < 250u)
        return 0;
    for (int i = 0; i < SDL_MAX_OPEN_PADS; i++) {
        if (g_open_pads[i]) {
            int rx = SDL_GameControllerGetAxis(g_open_pads[i], SDL_CONTROLLER_AXIS_RIGHTX);
            int ry = SDL_GameControllerGetAxis(g_open_pads[i], SDL_CONTROLLER_AXIS_RIGHTY);
            int rmag = (rx < 0 ? -rx : rx) + (ry < 0 ? -ry : ry);
            if (((rx < -deadzone || rx > deadzone) ||
                 (ry < -deadzone || ry > deadzone)) && rmag > best_mag) {
                best_ax = rx;
                best_ay = ry;
                best_mag = rmag;
            }
        } else if (g_open_joys[i] && SDL_JoystickNumAxes(g_open_joys[i]) >= 4) {
            int rx = SDL_JoystickGetAxis(g_open_joys[i], 2);
            int ry = SDL_JoystickGetAxis(g_open_joys[i], 3);
            int rmag = (rx < 0 ? -rx : rx) + (ry < 0 ? -ry : ry);
            if (((rx < -deadzone || rx > deadzone) ||
                 (ry < -deadzone || ry > deadzone)) && rmag > best_mag) {
                best_ax = rx;
                best_ay = ry;
                best_mag = rmag;
            }
        }
    }
    if (out_ax) *out_ax = best_ax;
    if (out_ay) *out_ay = best_ay;
    return best_mag > 0 ? 1 : 0;
}

static int sdl_any_stick_deflected(int *out_ax, int *out_ay)
{
    int lx = 0, ly = 0, rx = 0, ry = 0;
    int has_l = sdl_left_stick_deflected(&lx, &ly);
    int has_r = sdl_right_stick_deflected(&rx, &ry);
    int lmag = (lx < 0 ? -lx : lx) + (ly < 0 ? -ly : ly);
    int rmag = (rx < 0 ? -rx : rx) + (ry < 0 ? -ry : ry);
    if (has_r && rmag > lmag) {
        if (out_ax) *out_ax = rx;
        if (out_ay) *out_ay = ry;
        return 1;
    }
    if (has_l) {
        if (out_ax) *out_ax = lx;
        if (out_ay) *out_ay = ly;
        return 1;
    }
    if (out_ax) *out_ax = 0;
    if (out_ay) *out_ay = 0;
    return 0;
}

/* Discrete stick-to-D-pad navigation for menus & modals (no software cursor). */
static int sdl_poll_menu_stick_nav(int *out_dx, int *out_dy)
{
    int ax = 0, ay = 0;
    if (out_dx) *out_dx = 0;
    if (out_dy) *out_dy = 0;
    if (!sdl_any_stick_deflected(&ax, &ay)) {
        g_last_menu_stick_ms = 0;
        return 0;
    }
    uint32_t now = SDL_GetTicks();
    if (g_last_menu_stick_ms != 0 && now - g_last_menu_stick_ms < 200u)
        return 0;
    g_last_menu_stick_ms = now;

    int abs_x = ax < 0 ? -ax : ax;
    int abs_y = ay < 0 ? -ay : ay;
    if (abs_y >= abs_x) {
        if (out_dy) *out_dy = (ay < 0) ? -1 : 1;
    } else {
        if (out_dx) *out_dx = (ax < 0) ? -1 : 1;
    }
    return 1;
}

/* Left Stick moves the tactical map software pointer. */
static int sdl_poll_left_stick_cursor(int max_w, int max_h)
{
    const int deadzone = 8500;
    int ax = 0, ay = 0;
    if (!sdl_left_stick_deflected(&ax, &ay)) {
        g_last_stick_ms = 0;
        return 0;
    }

    uint32_t now = SDL_GetTicks();
    uint32_t dt_ms = 16u;
    if (g_last_stick_ms != 0) {
        dt_ms = now - g_last_stick_ms;
        if (dt_ms < 8u)
            return 0;
        if (dt_ms > 50u)
            dt_ms = 50u;
    }
    g_last_stick_ms = now;

    float nx = 0.0f, ny = 0.0f;
    if (ax > deadzone)
        nx = (float)(ax - deadzone) / (float)(32767 - deadzone);
    else if (ax < -deadzone)
        nx = (float)(ax + deadzone) / (float)(32767 - deadzone);
    if (ay > deadzone)
        ny = (float)(ay - deadzone) / (float)(32767 - deadzone);
    else if (ay < -deadzone)
        ny = (float)(ay + deadzone) / (float)(32767 - deadzone);

    float ax_abs = nx < 0.0f ? -nx : nx;
    float ay_abs = ny < 0.0f ? -ny : ny;
    float dt_s = (float)dt_ms * 0.001f;
    float vx = nx * (110.0f + 350.0f * ax_abs) * dt_s;
    float vy = ny * (110.0f + 350.0f * ay_abs) * dt_s;

    if (!g_cursor_visible) {
        g_cursor_fx = (float)g_cursor_x;
        g_cursor_fy = (float)g_cursor_y;
    }
    g_cursor_fx += vx;
    g_cursor_fy += vy;
    if (g_cursor_fx < 0.0f) g_cursor_fx = 0.0f;
    if (g_cursor_fy < 0.0f) g_cursor_fy = 0.0f;
    if (max_w > 0 && g_cursor_fx >= (float)max_w) g_cursor_fx = (float)(max_w - 1);
    if (max_h > 0 && g_cursor_fy >= (float)max_h) g_cursor_fy = (float)(max_h - 1);

    g_cursor_x = (int)g_cursor_fx;
    g_cursor_y = (int)g_cursor_fy;
    g_cursor_visible = 1;
    return 1;
}

/* Right Stick smoothly pans the tactical map camera without showing a cursor. */
static int sdl_poll_right_stick_camera(realmrun_frontend_session *fs,
                                       realmrun_redraw *rd,
                                       int map_blocked)
{
    const int deadzone = 8500;
    int rx = 0, ry = 0;
    if (!fs || !fs->opened || map_blocked || !sdl_right_stick_deflected(&rx, &ry)) {
        g_last_rstick_ms = 0;
        g_cam_accum_x = 0.0f;
        g_cam_accum_y = 0.0f;
        return 0;
    }

    uint32_t now = SDL_GetTicks();
    uint32_t dt_ms = 16u;
    if (g_last_rstick_ms != 0) {
        dt_ms = now - g_last_rstick_ms;
        if (dt_ms < 8u)
            return 0;
        if (dt_ms > 50u)
            dt_ms = 50u;
    }
    g_last_rstick_ms = now;

    float nx = 0.0f, ny = 0.0f;
    if (rx > deadzone)
        nx = (float)(rx - deadzone) / (float)(32767 - deadzone);
    else if (rx < -deadzone)
        nx = (float)(rx + deadzone) / (float)(32767 - deadzone);
    if (ry > deadzone)
        ny = (float)(ry - deadzone) / (float)(32767 - deadzone);
    else if (ry < -deadzone)
        ny = (float)(ry + deadzone) / (float)(32767 - deadzone);

    float ax_abs = nx < 0.0f ? -nx : nx;
    float ay_abs = ny < 0.0f ? -ny : ny;
    float dt_s = (float)dt_ms * 0.001f;
    g_cam_accum_x += nx * (180.0f + 420.0f * ax_abs) * dt_s;
    g_cam_accum_y += ny * (180.0f + 420.0f * ay_abs) * dt_s;

    int dx = (int)g_cam_accum_x;
    int dy = (int)g_cam_accum_y;
    if (dx == 0 && dy == 0)
        return 0;
    g_cam_accum_x -= (float)dx;
    g_cam_accum_y -= (float)dy;

    realmrun_frontend_session_scroll(fs, dx, dy);
    if (rd)
        realmrun_redraw_mark_all(rd);
    return 1;
}

static void sdl_close_controller_slot(int i)
{
    if (g_open_pads[i]) {
        SDL_GameControllerClose(g_open_pads[i]);
        g_open_pads[i] = NULL;
    }
    if (g_open_joys[i]) {
        SDL_JoystickClose(g_open_joys[i]);
        g_open_joys[i] = NULL;
    }
    g_open_pad_ids[i] = -1;
    g_pad_back_state[i] = PAD_BACK_UP;
}

static void sdl_sync_open_controllers(void)
{
    if (!SDL_WasInit(SDL_INIT_GAMECONTROLLER) &&
        SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER) != 0)
        return;
    SDL_GameControllerEventState(SDL_ENABLE);
    SDL_JoystickEventState(SDL_ENABLE);
    for (int i = 0; i < SDL_MAX_OPEN_PADS; i++) {
        if ((g_open_pads[i] && !SDL_GameControllerGetAttached(g_open_pads[i])) ||
            (g_open_joys[i] && !SDL_JoystickGetAttached(g_open_joys[i])))
            sdl_close_controller_slot(i);
    }
    int n = SDL_NumJoysticks();
    for (int i = 0; i < n; i++) {
        SDL_JoystickID id = SDL_JoystickGetDeviceInstanceID(i);
        if (id < 0)
            continue;
        int slot = -1;
        int j;
        for (j = 0; j < SDL_MAX_OPEN_PADS; j++) {
            if (g_open_pads[j] || g_open_joys[j]) {
                if (g_open_pad_ids[j] == id)
                    break;
            } else if (slot < 0) {
                slot = j;
            }
        }
        if (j < SDL_MAX_OPEN_PADS || slot < 0)
            continue;
        if (SDL_IsGameController(i))
            g_open_pads[slot] = SDL_GameControllerOpen(i);
        else
            g_open_joys[slot] = SDL_JoystickOpen(i);
        if (g_open_pads[slot] || g_open_joys[slot])
            g_open_pad_ids[slot] = id;
    }
}

static void sdl_close_all_controllers(void)
{
    for (int i = 0; i < SDL_MAX_OPEN_PADS; i++)
        sdl_close_controller_slot(i);
}

static int sdl_handle_controller_hotplug(const SDL_Event *ev)
{
    if (ev->type == SDL_CONTROLLERDEVICEADDED || ev->type == SDL_JOYDEVICEADDED) {
        sdl_sync_open_controllers();
        return 1;
    }
    if (ev->type == SDL_CONTROLLERDEVICEREMOVED || ev->type == SDL_JOYDEVICEREMOVED) {
        SDL_JoystickID id = ev->type == SDL_CONTROLLERDEVICEREMOVED
            ? ev->cdevice.which : ev->jdevice.which;
        for (int i = 0; i < SDL_MAX_OPEN_PADS; i++) {
            if ((g_open_pads[i] || g_open_joys[i]) && g_open_pad_ids[i] == id) {
                sdl_close_controller_slot(i);
                break;
            }
        }
        return 1;
    }
    return 0;
}

static int sdl_extract_pad_nav(const SDL_Event *ev,
                               int *dx, int *dy,
                               int *btn_a, int *btn_b,
                               int *btn_x, int *btn_y,
                               int *btn_start, int *btn_back,
                               int *btn_lb, int *btn_rb)
{
    *dx = 0; *dy = 0;
    *btn_a = 0; *btn_b = 0; *btn_x = 0; *btn_y = 0;
    *btn_start = 0; *btn_back = 0; *btn_lb = 0; *btn_rb = 0;
    if (!ev) return 0;

    if (sdl_handle_controller_hotplug(ev))
        return 0;
    if (ev->type == SDL_CONTROLLERBUTTONDOWN) {
        switch (ev->cbutton.button) {
        case SDL_CONTROLLER_BUTTON_DPAD_UP:       *dy = -1; return 1;
        case SDL_CONTROLLER_BUTTON_DPAD_DOWN:     *dy =  1; return 1;
        case SDL_CONTROLLER_BUTTON_DPAD_LEFT:     *dx = -1; return 1;
        case SDL_CONTROLLER_BUTTON_DPAD_RIGHT:    *dx =  1; return 1;
        case SDL_CONTROLLER_BUTTON_A:             *btn_a = 1; return 1;
        case SDL_CONTROLLER_BUTTON_B:             *btn_b = 1; return 1;
        case SDL_CONTROLLER_BUTTON_X:             *btn_x = 1; return 1;
        case SDL_CONTROLLER_BUTTON_Y:             *btn_y = 1; return 1;
        case SDL_CONTROLLER_BUTTON_START:         *btn_start = 1; return 1;
        case SDL_CONTROLLER_BUTTON_BACK:
        case SDL_CONTROLLER_BUTTON_GUIDE:         *btn_back = 1; return 1;
        case SDL_CONTROLLER_BUTTON_LEFTSHOULDER:  *btn_lb = 1; return 1;
        case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: *btn_rb = 1; return 1;
        default: return 0;
        }
    }
    /* Note: SDL_CONTROLLERAXISMOTION is intentionally NOT converted to D-pad
     * steps here; the analog stick smoothly moves the software mouse cursor
     * via sdl_poll_stick_cursor() while D-pad/buttons keep cursor_visible=0. */
    /* Raw SDL_Joystick fallback for controllers not in SDL_GameController DB */
    if (ev->type == SDL_JOYHATMOTION &&
        SDL_GameControllerFromInstanceID(ev->jhat.which) == NULL) {
        if (ev->jhat.value & SDL_HAT_UP)    { *dy = -1; return 1; }
        if (ev->jhat.value & SDL_HAT_DOWN)  { *dy =  1; return 1; }
        if (ev->jhat.value & SDL_HAT_LEFT)  { *dx = -1; return 1; }
        if (ev->jhat.value & SDL_HAT_RIGHT) { *dx =  1; return 1; }
    }
    if (ev->type == SDL_JOYBUTTONDOWN &&
        SDL_GameControllerFromInstanceID(ev->jbutton.which) == NULL) {
        switch (ev->jbutton.button) {
        case 0: *btn_a = 1; return 1;
        case 1: *btn_b = 1; return 1;
        case 2: *btn_x = 1; return 1;
        case 3: *btn_y = 1; return 1;
        case 4: *btn_lb = 1; return 1;
        case 5: *btn_rb = 1; return 1;
        case 6: *btn_back = 1; return 1;
        case 7: *btn_start = 1; return 1;
        default: return 0;
        }
    }
    return 0;
}

/* Campaign GUI state (definitions at the campaign-flow section below):
 * borrowed here so the persisted carry-over can ride the session-open seam
 * instead of a post-phase apply that ran AFTER the opening AI turns
 * (P2-CAMPAIGN-REWARD-AI-OPEN). Tentative re-declarations of the statics. */
static char g_campaign_dir[512];
static realmrun_campaign_carry g_campaign_carry;
static int g_campaign_reopen;
static int g_campaign_difficulty = 1; /* 0=Easy, 1=Normal, 2=Expert */
static char g_campaign_title[64];
static realmrun_campaign_resign g_campaign_resign;
static int g_campaign_resign_loaded;
static int g_campaign_resign_refused;
static int g_endgame_shown = 0;
static int g_quit_requested = 0;
static realmrun_ttf_atlas g_ttf_atlas;
static const realmrun_text_renderer *sdl_active_text_ren(void)
{
    return g_ttf_atlas.available ? &g_ttf_atlas.renderer : NULL;
}
static int sdl_campaign_is_final_episode(void);
static void sdl_show_campaign_story_screen(sdl_surface *s,
                                           const char *data_dir,
                                           const char *camp_dir,
                                           const char *title,
                                           const char *portrait_name,
                                           const realmrun_campaign_text *ct,
                                           int show_diff_radios,
                                           int *out_quit);
static int sdl_campaign_try_rules_open(sdl_surface *s,
                                       const realmrun_sdl_loop_opts *opts,
                                       realmrun_frontend_session *fs,
                                       realmrun_seats *seats,
                                       int is_reopen,
                                       int *out_started, int *out_quit);
static int sdl_campaign_resign_check(sdl_surface *surf,
                                     realmrun_frontend_session *fs,
                                     realmrun_hud_view_model *hud);
static void sdl_side_display_name(const realmrun_frontend_session *fs,
                                  int side, char *out, size_t cap);
static int sdl_is_side_ai(const realmrun_frontend_session *fs, int side);

/* Returns 0 on success (*out_started: 1 game started, 0 user backed out,
 * *out_quit: 1 window closed), non-zero on a fatal error (message printed). */
static int sdl_setup_phase(sdl_surface *s, const realmrun_sdl_loop_opts *opts,
                           realmrun_frontend_session *fs, realmrun_seats *seats,
                           int *out_started, int *out_quit)
{
    *out_started = 0;
    if (out_quit) *out_quit = 0;
    sdl_phase("setup", opts->setup_scenario_dir);
    realmrun_scenario *scn = NULL;
    realmrun_err so = realmrun_scenario_open(&scn, opts->setup_scenario_dir);
    if (so != REALMRUN_OK || !scn) {
        fprintf(stderr, "realmrun: --setup: cannot open scenario '%s': %s\n",
                opts->setup_scenario_dir, realmrun_strerror(so));
        return 1;
    }
    const realmrun_sides *sides = realmrun_scenario_sides(scn);

    memset(seats, 0, sizeof(*seats));
    realmrun_seats_init(seats, REALMRUN_SIDES_COUNT);

    /* Register live controllers before apply_seats so pads are known, while
     * keeping KMT-ready defaults on the first active scenario faction. */
    sdl_sync_open_controllers();
    for (int i = 0; i < SDL_NumJoysticks(); i++) {
        if (!SDL_IsGameController(i))
            continue;
        char guid[64];
        SDL_JoystickGetGUIDString(SDL_JoystickGetDeviceGUID(i),
                                  guid, sizeof(guid));
        realmrun_instance_id inst =
            (realmrun_instance_id)SDL_JoystickGetDeviceInstanceID(i);
        realmrun_seats_pad_added(seats, inst, guid, "", NULL);
    }

    realmrun_newgame_setup prefill;
    realmrun_err e = realmrun_newgame_setup_init(&prefill, sides,
                                                 REALMRUN_SETUP_SRC_PROVISIONAL);
    if (e == REALMRUN_OK)
        e = realmrun_newgame_setup_apply_seats(&prefill, sides, seats, NULL);
    if (e != REALMRUN_OK) {
        fprintf(stderr, "realmrun: --setup: SIDES.DAT prefill failed: %s\n",
                realmrun_strerror(e));
        realmrun_scenario_close(scn);
        return 1;
    }
    realmrun_seats_set_hotseat(seats, 1);
    for (int k = 0; k < seats->side_count; k++) {
        int slot_act = sides ? realmrun_sides_active(sides, k) : 1;
        if (slot_act) {
            seats->sides[k].allow_unused = 0;
        } else {
            seats->sides[k].allow_unused = 1;
            (void)realmrun_seats_set_unused(seats, k);
        }
    }

    /* Optional SetupScr.pcx background art + widget sprites + War3.RES Sec 11 */
    realmrun_pcx setup_art, but_setu, lvl_art, shield_art, but_med, butt_std;
    memset(&setup_art, 0, sizeof(setup_art));
    memset(&but_setu, 0, sizeof(but_setu));
    memset(&lvl_art, 0, sizeof(lvl_art));
    memset(&shield_art, 0, sizeof(shield_art));
    memset(&but_med, 0, sizeof(but_med));
    memset(&butt_std, 0, sizeof(butt_std));
    realmrun_setup_chrome_layout chrome_layout;
    realmrun_setup_chrome_default_layout(&chrome_layout);

    const char *vfs_root = opts->setup_data_dir ? opts->setup_data_dir
                                                : opts->setup_scenario_dir;
    if (vfs_root) {
        realmrun_vfs *svfs = NULL;
        if (realmrun_vfs_open(&svfs, vfs_root, NULL, NULL) == REALMRUN_OK && svfs) {
            (void)sdl_load_pcx(svfs, "picts/setupscr.pcx", "setupscr.pcx", &setup_art);
            (void)sdl_load_pcx(svfs, "picts/but_setu.pcx", "sets/fantasy/but_setu.pcx", &but_setu);
            (void)sdl_load_pcx(svfs, "sets/fantasy/lvl.pcx", "lvl.pcx", &lvl_art);
            (void)sdl_load_pcx(svfs, "shield/shield.pcx", "shield.pcx", &shield_art);
            sdl_populate_shield_sheet(svfs, &shield_art);
            (void)sdl_load_pcx(svfs, "sets/fantasy/but_med.pcx", "but_med.pcx", &but_med);
            (void)sdl_load_pcx(svfs, "sets/fantasy/butt_std.pcx", "butt_std.pcx", &butt_std);
            if (!g_menu_cursors_art.pixels)
                (void)sdl_load_pcx(svfs, "picts/cursors.pcx", "sets/fantasy/cursors.pcx", &g_menu_cursors_art);

            unsigned char *raw = NULL;
            size_t raw_len = 0;
            if (realmrun_vfs_read_file(svfs, "data/war3.res", &raw, &raw_len) == REALMRUN_OK ||
                realmrun_vfs_read_file(svfs, "war3.res", &raw, &raw_len) == REALMRUN_OK) {
                realmrun_sage_res sres;
                if (realmrun_sage_res_parse(raw, raw_len, &sres) == REALMRUN_OK) {
                    realmrun_ui *ui = calloc(1, sizeof(*ui));
                    if (ui) {
                        realmrun_ui_opts uopts;
                        memset(&uopts, 0, sizeof(uopts));
                        uopts.payload_fn = realmrun_ui_s_m3_02b_payload;
                        if (realmrun_ui_build(ui, &sres, &uopts) == REALMRUN_OK) {
                            const realmrun_ui_screen *sec11 =
                                realmrun_ui_find_section(ui, REALMRUN_SETUP_SEC11_INDEX);
                            if (sec11)
                                realmrun_setup_chrome_from_res(&chrome_layout, ui, sec11);
                        }
                        free(ui);
                    }
                }
                free(raw);
            }
            realmrun_vfs_close(svfs);
        }
    }

    char title_buf[64];
    const char *scn_title = scenario_title_from_path(opts->setup_scenario_dir,
                                                     title_buf, sizeof(title_buf));
    {
        size_t smeta_len = 0;
        const uint8_t *smeta = realmrun_scenario_blob(scn, REALMRUN_SCN_SCENARIO, &smeta_len);
        if (smeta && smeta_len >= 0x58 && smeta[0x38] >= 32 && smeta[0x38] <= 126) {
            snprintf(title_buf, sizeof(title_buf), "%.31s", (const char *)(smeta + 0x38));
            scn_title = title_buf;
        } else if (smeta && smeta_len >= 0x38 && smeta[0x2c] >= 32 && smeta[0x2c] <= 126) {
            snprintf(title_buf, sizeof(title_buf), "%.31s", (const char *)(smeta + 0x2c));
            scn_title = title_buf;
        }
    }
    realmrun_setup_chrome_config chrome_cfg = {
        .bg_art = setup_art.pixels ? &setup_art : NULL,
        .layout = &chrome_layout,
        .scenario_title = scn_title,
        .but_setu   = but_setu.pixels   ? &but_setu   : NULL,
        .lvl_art    = lvl_art.pixels    ? &lvl_art    : NULL,
        .shield_art = shield_art.pixels ? &shield_art : NULL,
        .but_med    = but_med.pixels    ? &but_med    : NULL,
        .butt_std   = butt_std.pixels   ? &butt_std   : NULL,
        .text_ren   = sdl_active_text_ren(),
    };

    /* Live pads join before the first draw (connection-order pre-fill). */
    sdl_sync_open_controllers();
    for (int i = 0; i < SDL_NumJoysticks(); i++) {
        if (!SDL_IsGameController(i))
            continue;
        char guid[64];
        SDL_JoystickGetGUIDString(SDL_JoystickGetDeviceGUID(i),
                                  guid, sizeof(guid));
        realmrun_instance_id inst =
            (realmrun_instance_id)SDL_JoystickGetDeviceInstanceID(i);
        realmrun_seats_pad_added(seats, inst, guid, "", NULL);
    }

    realmrun_setup_screen scr;
    realmrun_setup_init(&scr, seats, REALMRUN_AI_LORD);
    realmrun_setup_refresh(&scr);
    scr.focus = seats->side_count + 1; /* Default focus on START GAME */
    setup_render(s, &scr, &chrome_cfg);

    int rc = 0;
    int quit_after = 0;
    for (;;) {
        SDL_Event ev;
        int got_ev = SDL_WaitEventTimeout(&ev, 16);
        int sdx = 0, sdy = 0;
        if (sdl_poll_menu_stick_nav(&sdx, &sdy)) {
            g_cursor_visible = 0;
            realmrun_setup_action sact = (realmrun_setup_action)0;
            int have_sact = 1;
            if (sdy < 0)      sact = REALMRUN_SETUP_ACT_UP;
            else if (sdy > 0) sact = REALMRUN_SETUP_ACT_DOWN;
            else if (sdx < 0) sact = REALMRUN_SETUP_ACT_LEFT;
            else if (sdx > 0) sact = REALMRUN_SETUP_ACT_RIGHT;
            else              have_sact = 0;
            if (have_sact) {
                if (!((sact == REALMRUN_SETUP_ACT_LEFT || sact == REALMRUN_SETUP_ACT_RIGHT) &&
                      scr.focus >= 0 && scr.focus < seats->side_count &&
                      sides && !realmrun_sides_active(sides, scr.focus))) {
                    (void)realmrun_setup_apply(&scr, sact);
                }
                setup_render(s, &scr, &chrome_cfg);
            }
        }
        if (!got_ev)
            continue;
        do {
            if (ev.type == SDL_WINDOWEVENT) {
                sdl_handle_window_options(s->win, opts->audio, &ev.window);
                if (ev.window.event == SDL_WINDOWEVENT_EXPOSED ||
                    ev.window.event == SDL_WINDOWEVENT_SIZE_CHANGED)
                    setup_render(s, &scr, &chrome_cfg);
            }
            realmrun_setup_action act = (realmrun_setup_action)0;
            int have_act = 1;
            int pdx = 0, pdy = 0, pa = 0, pb = 0, px = 0, py = 0, pst = 0, pbk = 0, plb = 0, prb = 0;
            if (sdl_extract_pad_nav(&ev, &pdx, &pdy, &pa, &pb, &px, &py, &pst, &pbk, &plb, &prb)) {
                if (g_cursor_visible) {
                    g_cursor_visible = 0;
                    setup_render(s, &scr, &chrome_cfg);
                }
                if (pdy < 0)      act = REALMRUN_SETUP_ACT_UP;
                else if (pdy > 0) act = REALMRUN_SETUP_ACT_DOWN;
                else if (pdx < 0) act = REALMRUN_SETUP_ACT_LEFT;
                else if (pdx > 0) act = REALMRUN_SETUP_ACT_RIGHT;
                else if (pst || px) {
                    scr.focus = seats->side_count + 1;
                    act = REALMRUN_SETUP_ACT_CONFIRM;
                } else if (pa) {
                    if (scr.focus < seats->side_count)
                        act = REALMRUN_SETUP_ACT_RIGHT;
                    else
                        act = REALMRUN_SETUP_ACT_CONFIRM;
                } else if (pb || pbk) {
                    act = REALMRUN_SETUP_ACT_BACK;
                } else {
                    have_act = 0;
                }
            } else switch (ev.type) {
            case SDL_QUIT:
                quit_after = 1;
                if (out_quit) *out_quit = 1;
                have_act = 0;
                break;
            case SDL_MOUSEMOTION:
                have_act = 0;
                if (sdl_is_real_mouse_motion(&ev)) {
                    int gx = -1, gy = -1;
                    sdl_win_to_game(s->win, s->ren, s->fb->w, s->fb->h,
                                    ev.motion.x, ev.motion.y, &gx, &gy);
                    if (gx >= 0 && gy >= 0) {
                        g_cursor_x = gx;
                        g_cursor_y = gy;
                        g_cursor_fx = (float)gx;
                        g_cursor_fy = (float)gy;
                        g_cursor_visible = 1;
                        int hit = realmrun_setup_chrome_hit(&scr, &chrome_layout,
                                                            gx, gy, NULL);
                        if (hit >= 0)
                            scr.focus = hit;
                        setup_render(s, &scr, &chrome_cfg);
                    }
                }
                break;
            case SDL_KEYDOWN:
                g_cursor_visible = 0;
                switch (ev.key.keysym.sym) {
                case SDLK_UP:    case SDLK_w: act = REALMRUN_SETUP_ACT_UP; break;
                case SDLK_DOWN:  case SDLK_s: act = REALMRUN_SETUP_ACT_DOWN; break;
                case SDLK_LEFT:  case SDLK_a: act = REALMRUN_SETUP_ACT_LEFT; break;
                case SDLK_RIGHT: case SDLK_d: act = REALMRUN_SETUP_ACT_RIGHT; break;
                case SDLK_SPACE:
                    act = (scr.focus < seats->side_count)
                              ? REALMRUN_SETUP_ACT_RIGHT
                              : REALMRUN_SETUP_ACT_CONFIRM;
                    break;
                case SDLK_RETURN: case SDLK_KP_ENTER:
                    if (scr.focus < seats->side_count)
                        scr.focus = seats->side_count + 1;
                    act = REALMRUN_SETUP_ACT_CONFIRM;
                    break;
                case SDLK_ESCAPE:act = REALMRUN_SETUP_ACT_BACK; break;
                default:         have_act = 0; break;
                }
                break;
            case SDL_MOUSEBUTTONDOWN:
            case SDL_FINGERDOWN: {
                have_act = 0;
                int gx = -1, gy = -1;
                uint32_t now_ms = SDL_GetTicks();
                if (ev.type == SDL_FINGERDOWN) {
                    g_cursor_visible = 0;
                    if (now_ms - g_last_touch_ms < 60u) break;
                    g_last_touch_ms = now_ms;
                    sdl_touch_to_game(s->win, s->ren, s->fb->w, s->fb->h,
                                      ev.tfinger.x, ev.tfinger.y, &gx, &gy);
                } else if (ev.button.button == SDL_BUTTON_LEFT) {
                    if (ev.button.which == SDL_TOUCH_MOUSEID) {
                        g_cursor_visible = 0;
                        if (now_ms - g_last_touch_ms < 60u) break;
                        g_last_touch_ms = now_ms;
                    } else {
                        g_cursor_visible = 1;
                    }
                    sdl_win_to_game(s->win, s->ren, s->fb->w, s->fb->h,
                                    ev.button.x, ev.button.y, &gx, &gy);
                    if (g_cursor_visible && gx >= 0 && gy >= 0) {
                        g_cursor_x = gx;
                        g_cursor_y = gy;
                        g_cursor_fx = (float)gx;
                        g_cursor_fy = (float)gy;
                    }
                }
                if (gx >= 0 && gy >= 0) {
                    int is_cycler = 0;
                    int hit = realmrun_setup_chrome_hit(&scr, &chrome_layout,
                                                        gx, gy, &is_cycler);
                    if (hit == REALMRUN_SETUP_HIT_BACK) {
                        act = REALMRUN_SETUP_ACT_BACK;
                        have_act = 1;
                    } else if (hit <= REALMRUN_SETUP_HIT_DIFF_BASE &&
                               hit > REALMRUN_SETUP_HIT_DIFF_BASE - REALMRUN_SETUP_DIFF_COUNT) {
                        realmrun_setup_set_difficulty(&scr,
                                                      REALMRUN_SETUP_HIT_DIFF_BASE - hit);
                        setup_render(s, &scr, &chrome_cfg);
                    } else if (hit == REALMRUN_SETUP_HIT_VICTORY) {
                        realmrun_setup_cycle_victory(&scr, 1);
                        setup_render(s, &scr, &chrome_cfg);
                    } else if (hit == REALMRUN_SETUP_HIT_DIPLOMACY) {
                        scr.opt_diplomacy ^= 1;
                        setup_render(s, &scr, &chrome_cfg);
                    } else if (hit == REALMRUN_SETUP_HIT_QUESTS) {
                        scr.opt_quests ^= 1;
                        setup_render(s, &scr, &chrome_cfg);
                    } else if (hit >= 0) {
                        int prev_focus = scr.focus;
                        scr.focus = hit;
                        if (scr.focus != prev_focus)
                            setup_render(s, &scr, &chrome_cfg);
                        if (is_cycler || hit < seats->side_count) {
                            act = REALMRUN_SETUP_ACT_RIGHT;
                            have_act = 1;
                        } else if (hit >= seats->side_count) {
                            act = REALMRUN_SETUP_ACT_CONFIRM;
                            have_act = 1;
                        }
                    }
                }
                break;
            }
            case SDL_CONTROLLERDEVICEADDED: {
                sdl_handle_controller_hotplug(&ev);
                char guid[64];
                int di = ev.cdevice.which;
                SDL_JoystickGetGUIDString(SDL_JoystickGetDeviceGUID(di),
                                          guid, sizeof(guid));
                realmrun_instance_id inst =
                    (realmrun_instance_id)SDL_JoystickGetDeviceInstanceID(di);
                realmrun_seats_pad_added(seats, inst, guid, "", NULL);
                realmrun_setup_refresh(&scr);
                setup_render(s, &scr, &chrome_cfg);
                have_act = 0;
                break;
            }
            case SDL_CONTROLLERDEVICEREMOVED:
                sdl_handle_controller_hotplug(&ev);
                realmrun_seats_pad_removed(
                    seats, (realmrun_instance_id)ev.cdevice.which);
                realmrun_setup_refresh(&scr);
                setup_render(s, &scr, &chrome_cfg);
                have_act = 0;
                break;
            case SDL_JOYDEVICEADDED:
            case SDL_JOYDEVICEREMOVED:
                sdl_handle_controller_hotplug(&ev);
                have_act = 0;
                break;
            default:
                have_act = 0;
                break;
            }
            if (quit_after || !have_act)
                continue;

            /* Prevent cycling scenario-inactive slots so they stay UNUSED. */
            if ((act == REALMRUN_SETUP_ACT_LEFT || act == REALMRUN_SETUP_ACT_RIGHT) &&
                scr.focus >= 0 && scr.focus < seats->side_count &&
                sides && !realmrun_sides_active(sides, scr.focus)) {
                setup_render(s, &scr, &chrome_cfg);
                continue;
            }

            /* Before START GAME is evaluated, ensure all inactive scenario slots
             * are UNUSED, all active scenario slots are Human or AI, and at least
             * one active scenario faction is assigned to Human & READY. */
            if (act == REALMRUN_SETUP_ACT_CONFIRM &&
                scr.focus == seats->side_count + 1) {
                int active_humans = 0;
                int first_active = -1;
                for (int k = 0; k < seats->side_count; k++) {
                    int slot_act = sides ? realmrun_sides_active(sides, k) : 1;
                    if (!slot_act) {
                        seats->sides[k].allow_unused = 1;
                        (void)realmrun_seats_set_unused(seats, k);
                    } else {
                        seats->sides[k].allow_unused = 0;
                        if (first_active < 0)
                            first_active = k;
                        if (seats->sides[k].type == REALMRUN_SIDE_UNUSED)
                            (void)realmrun_seats_set_ai(seats, k, scr.default_ai);
                        if (seats->sides[k].type == REALMRUN_SIDE_HUMAN) {
                            seats->sides[k].state = REALMRUN_SEAT_READY;
                            active_humans++;
                        }
                    }
                }
                if (active_humans == 0 && first_active >= 0) {
                    (void)realmrun_seats_set_human(seats, first_active);
                    seats->sides[first_active].state = REALMRUN_SEAT_READY;
                }
            }

            realmrun_setup_result res = realmrun_setup_apply(&scr, act);
            if (res == REALMRUN_SETUP_RESULT_FOCUS ||
                res == REALMRUN_SETUP_RESULT_CYCLE ||
                res == REALMRUN_SETUP_RESULT_START_BLOCKED) {
                setup_render(s, &scr, &chrome_cfg);
            } else if (res == REALMRUN_SETUP_RESULT_SAME_AS_LAST) {
                if (realmrun_setup_load_last(&scr, "/tmp/realmrun_last_setup.seats") == REALMRUN_OK) {
                    realmrun_seats_set_hotseat(seats, 1);
                    for (int i = 0; i < SDL_NumJoysticks(); i++) {
                        if (!SDL_IsGameController(i))
                            continue;
                        char guid[64];
                        SDL_JoystickGetGUIDString(SDL_JoystickGetDeviceGUID(i),
                                                  guid, sizeof(guid));
                        realmrun_instance_id inst =
                            (realmrun_instance_id)SDL_JoystickGetDeviceInstanceID(i);
                        realmrun_seats_pad_added(seats, inst, guid, "", NULL);
                    }
                    realmrun_setup_refresh(&scr);
                    scr.focus = seats->side_count + 1;
                }
                setup_render(s, &scr, &chrome_cfg);
            } else if (res == REALMRUN_SETUP_RESULT_START) {
                (void)realmrun_setup_save_last(&scr, "/tmp/realmrun_last_setup.seats");
                realmrun_newgame_setup started;
                e = realmrun_newgame_setup_from_seats(seats, sides, &started);
                if (e != REALMRUN_OK) {
                    fprintf(stderr,
                            "realmrun: --setup: cannot build setup from seats: %s\n",
                            realmrun_strerror(e));
                    rc = 1;
                    goto cleanup;
                }
                realmrun_frontend_opts fopts;
                memset(&fopts, 0, sizeof(fopts));
                fopts.scenario_dir   = opts->setup_scenario_dir;
                fopts.seed           = opts->setup_seed ? opts->setup_seed : 1;
                fopts.start_treasury = opts->setup_start_treasury
                                           ? opts->setup_start_treasury : 100;
                fopts.ai_difficulty     = opts->setup_ai_difficulty
                                              ? opts->setup_ai_difficulty
                                              : (int)scr.default_ai;
                fopts.hidden_map        = (scr.difficulty_preset == REALMRUN_SETUP_DIFF_HIDDEN_MAP ||
                                           scr.difficulty_preset == REALMRUN_SETUP_DIFF_PSYCHO) ? 1 : 0;
                fopts.opt_diplomacy_off = scr.opt_diplomacy ? 0 : 1;
                fopts.opt_quests_off    = scr.opt_quests ? 0 : 1;
                int vp = scr.victory_preset;
                if (vp < 0 || vp > 4) vp = 0;
                fopts.victory_cond.type = (realmrun_victory_type)vp;
                fopts.victory_cond.turn_limit    = vp == 1 ? scr.victory_param : 0;
                fopts.victory_cond.gold_amount   = vp == 2 ? scr.victory_param : 0;
                fopts.victory_cond.cities_pct    = vp == 3 ? scr.victory_param : 0;
                fopts.victory_cond.points_amount = vp == 4 ? scr.victory_param : 0;
                fopts.seats             = seats;
                fopts.setup             = &started;
                fopts.data_dir          = opts->setup_data_dir;
                fopts.rules_name        = sdl_setup_rules_name(opts, NULL);
                if (opts->have_codepatch)
                    fopts.codepatch = &opts->codepatch;
                /* P2-CAMPAIGN-REWARD-AI-OPEN: ride the session-open seam —
                 * hand the persisted carry-over to _open so it applies BEFORE
                 * the automatic opening AI turns inside _open (the old apply
                 * in sdl_run ran after those moves). Same fresh-episode guard
                 * as that old apply: campaign active, and either a reopen
                 * pass (always a fresh episode, no save loaded) or no save
                 * load in flight (a loaded save already carries its applied
                 * layer, RRGS v8 — a second apply would double-grant). */
                if (g_campaign_dir[0] &&
                    (g_campaign_reopen ||
                     (!opts->save_path && !opts->setup_save_path)))
                    fopts.campaign_carry = &g_campaign_carry;
                e = realmrun_frontend_session_open(fs, &fopts);
                if (e == REALMRUN_OK)
                    sdl_reset_side_panels();
                realmrun_scenario_close(scn); /* fs owns its own handle */
                scn = NULL;
                if (e != REALMRUN_OK) {
                    fprintf(stderr, "realmrun: --setup: cannot start game: %s\n",
                            realmrun_strerror(e));
                    rc = 1;
                    goto cleanup;
                }
                *out_started = 1;
                goto cleanup;
            } else if (res == REALMRUN_SETUP_RESULT_BACK) {
                goto cleanup;
            }
        } while (SDL_PollEvent(&ev));
        if (quit_after)
            goto cleanup;
    }

cleanup:
    realmrun_pcx_free(&setup_art);
    realmrun_pcx_free(&but_setu);
    realmrun_pcx_free(&lvl_art);
    realmrun_pcx_free(&shield_art);
    realmrun_pcx_free(&but_med);
    realmrun_pcx_free(&butt_std);
    if (scn)
        realmrun_scenario_close(scn);
    return rc;
}

/* --- Smacker movie playback phase (T-M2-05 screen integration) -----------
 *
 * Plays one user-supplied movie through the SDL-free core player (movie.h)
 * into the shared indexed framebuffer before anything else runs: present a
 * frame, then block in SDL_WaitEventTimeout until its duration_ms deadline
 * (D-016: no fps cap, no CPU between frames), any key/click/pad button skips
 * (realmrun_movie_input), EOF/error ends the phase. Missing file or absent
 * libav decode only warns (graceful degrade, R9); the movie is hidden-paused
 * like the game. Movie AUDIO is bridged into the mixer's music slot
 * (T-M2-04/T-M2-05 follow-up): with a live audio device the core sink feeds
 * the bounded device-rate ring in sdl_audio (player thread -> device lock ->
 * audio callback); without one (--no-audio, failed open) the sink stays NULL
 * and audio is discarded — byte-identical to the pre-audio behaviour.
 * EOF/skip flushes the ring so no stale clip audio bleeds onward.
 */
static void sdl_movie_phase(sdl_surface *s, const char *path,
                            realmrun_sdl_audio *audio, int *out_quit)
{
    *out_quit = 0;
    if (s->fb->w != REALMRUN_MOVIE_W || s->fb->h != REALMRUN_MOVIE_H) {
        fprintf(stderr,
                "realmrun: --movie: needs the 640x480 logical size, skipping\n");
        return;
    }

    /* VFS over the file's directory keeps --movie self-contained (a --data
     * root would also resolve it; the movie API is VFS-based). */
    char dirbuf[1024];
    const char *slash = strrchr(path, '/');
    const char *name = path;
    const char *dir = ".";
    if (slash) {
        size_t n = (size_t)(slash - path);
        if (n >= sizeof(dirbuf)) {
            fprintf(stderr, "realmrun: --movie: path too long\n");
            return;
        }
        if (n) { memcpy(dirbuf, path, n); dirbuf[n] = '\0'; dir = dirbuf; }
        name = slash + 1;
    }

    realmrun_vfs *vfs = NULL;
    if (realmrun_vfs_open(&vfs, dir, NULL, NULL) != REALMRUN_OK) {
        fprintf(stderr, "realmrun: --movie: cannot index '%s'\n", dir);
        return;
    }

    realmrun_movie mv;
    realmrun_movie_config mc;
    memset(&mc, 0, sizeof(mc));
    mc.enabled = -1; /* auto gating (-1 = auto, 0 = disabled) */
    if (audio) {
        /* Bridge the clip's audio into the mixer's music slot: the sink runs
         * on THIS (player) thread under the device lock; the callback reads
         * the ring on the audio thread. No device => NULL sink => video only,
         * exactly the pre-audio behaviour. */
        mc.audio_sink = realmrun_sdl_audio_movie_sink;
        mc.audio_user = audio;
        realmrun_sdl_audio_movie_flush(audio); /* no leftovers, fresh anchor */
    }
    realmrun_movie_init(&mv, &mc, g_movie_backend_override,
                        g_movie_backend_user); /* NULL => system libav */
    realmrun_err e = realmrun_movie_open(&mv, vfs, name);
    if (e != REALMRUN_OK) {
        fprintf(stderr, "realmrun: --movie '%s': %s (skipping)\n",
                path, realmrun_strerror(e));
        realmrun_vfs_close(vfs);
        return;
    }

    int hidden = 0;
    uint32_t frame_due = SDL_GetTicks();
    for (;;) {
        int has_frame = 0;
        e = realmrun_movie_next(&mv, s->fb->pixels,
                                (size_t)s->fb->w * (size_t)s->fb->h,
                                s->fb->palette, &has_frame);
        if (e != REALMRUN_OK || !has_frame)
            break; /* EOF, error, or paused-hidden at drain */
        setup_present(s);

        uint32_t dur = mv.duration_ms ? mv.duration_ms : 1u;
        frame_due += dur;

        for (;;) {
            if (hidden) {
                /* Block until shown: no decode, no present while hidden. */
                SDL_Event hev;
                if (!SDL_WaitEvent(&hev))
                    goto done;
                if (hev.type == SDL_QUIT) {
                    *out_quit = 1;
                    goto done;
                }
                if (hev.type == SDL_WINDOWEVENT &&
                    (hev.window.event == SDL_WINDOWEVENT_SHOWN ||
                     hev.window.event == SDL_WINDOWEVENT_RESTORED)) {
                    hidden = 0;
                    realmrun_movie_set_paused(&mv, 0);
                    frame_due = SDL_GetTicks(); /* resume fresh */
                }
                continue;
            }
            uint32_t now = SDL_GetTicks();
            int32_t wait = (int32_t)(frame_due - now);
            if (wait < 0) wait = 0;
            SDL_Event ev;
            int got = SDL_WaitEventTimeout(&ev, (Uint32)wait);
            if (got) {
                if (ev.type == SDL_QUIT) {
                    *out_quit = 1;
                    goto done;
                }
                if (ev.type == SDL_WINDOWEVENT &&
                    ev.window.event == SDL_WINDOWEVENT_HIDDEN) {
                    hidden = 1;
                    realmrun_movie_set_paused(&mv, 1);
                    continue;
                }
                if (sdl_handle_controller_hotplug(&ev))
                    continue;
                if (ev.type == SDL_KEYDOWN || ev.type == SDL_MOUSEBUTTONDOWN ||
                    ev.type == SDL_FINGERDOWN || ev.type == SDL_CONTROLLERBUTTONDOWN ||
                    ev.type == SDL_JOYBUTTONDOWN) {
                    realmrun_movie_input(&mv);
                    goto done;
                }
                continue;
            }
            break; /* deadline reached: decode the next frame */
        }
    }
done:
    realmrun_movie_close(&mv);
    if (audio) realmrun_sdl_audio_movie_flush(audio); /* EOF/skip: cut stale */
    realmrun_vfs_close(vfs);
}

/* --- Original Warlords III Main Menu Phase (PICTS/Startup.pcx) -----------
 *
 * Implements the full pre-game menu flow matching Darklord.exe + DATA/War3.RES:
 *   - MM_HOME:     PICTS/Startup.pcx with the 7 DATA/War3.RES buttons inside
 *                  the central Celtic frame (New Campaign, New Scenario,
 *                  Random Map, Load Game, Play Tutorial, View Credits,
 *                  Quit Game) separated by 6 bevelled gold/silver dividers.
 *   - MM_SCENARIO: SETS/Fantasy/DLG_MED.PCX Scenario Chooser scanning
 *                  <data_dir>/SCENARIO with live STRAT_S.BMP minimap preview.
 *   - MM_CAMPAIGN: SETS/Fantasy/DLG_MED.PCX Campaign Chooser scanning
 *                  <data_dir>/CAMPAIGN with CAMPAIGN.PCX artwork preview.
 *   - MM_RANDOM:   SETS/Fantasy/Scr_Pln.pcx Random Map generator screen with
 *                  scroll preview and configurable map/terrain/side options,
 *                  materializing a playable scenario in /tmp/realmrun_random_scn.
 *   - MM_LOAD:     SETS/Fantasy/DLG_MED.PCX Save Game loader.
 *   - MM_CREDITS:  SETS/Fantasy/DLG_MED.PCX Credits viewer.
 * Selecting a scenario, campaign chapter, tutorial, or generated random map
 * transitions into sdl_setup_phase (SetupScr.pcx); clicking CANCEL on
 * SetupScr.pcx returns cleanly to MM_HOME.
 */

static void sdl_text_scaled(game_fb *fb, int cx, int y, const char *str,
                            int scale, uint8_t fg, uint8_t hi, uint8_t sh)
{
    if (!fb || !str || !*str || scale < 1) return;
    uint8_t tmp[256 * 8];
    memset(tmp, 0, sizeof(tmp));
    int len = (int)strlen(str);
    if (len > 40) len = 40;
    int tw = len * 6 - 1;
    realmrun_hud_font_text(tmp, 256, 8, 256, 0, 0, str, 1);
    int start_x = cx - (tw * scale) / 2;
    for (int gy = 0; gy < 7; gy++) {
        for (int gx = 0; gx < tw; gx++) {
            if (!tmp[gy * 256 + gx]) continue;
            int px = start_x + gx * scale;
            int py = y + gy * scale;
            sdl_fb_fill(fb, px + scale, py + scale, scale, scale, sh);
        }
    }
    for (int gy = 0; gy < 7; gy++) {
        for (int gx = 0; gx < tw; gx++) {
            if (!tmp[gy * 256 + gx]) continue;
            uint8_t col = (gy <= 2) ? hi : fg;
            int px = start_x + gx * scale;
            int py = y + gy * scale;
            sdl_fb_fill(fb, px, py, scale, scale, col);
        }
    }
}

static void sdl_draw_ttf_or_scaled(game_fb *fb, int cx, int y, const char *str,
                                   int scale, uint8_t fg, uint8_t hi,
                                   uint8_t sh, realmrun_text_style style)
{
    if (!fb || !str || !*str) return;
    if (g_ttf_atlas.available && g_ttf_atlas.renderer.draw_text) {
        /* Omit offset shadow when it equals highlight on dark-on-light ribbons
         * so thin Uncial strokes remain razor sharp without pale smudge. */
        int ttf_sh = (fg == hi && sh != fg) ? -1 : (int)sh;
        g_ttf_atlas.renderer.draw_text(g_ttf_atlas.renderer.ctx, fb->pixels,
                                       fb->w, fb->h, fb->w, cx, y, str, fg,
                                       ttf_sh, style,
                                       REALMRUN_TEXT_ALIGN_CENTER);
        return;
    }
    sdl_text_scaled(fb, cx, y, str, scale, fg, hi, sh);
}

static void sdl_draw_scroll_btn(game_fb *fb, const realmrun_pcx *but_med,
                                int x, int y, const char *label, int focused,
                                uint8_t ink_dark, uint8_t ink_gold, uint8_t shadow)
{
    if (but_med && but_med->pixels && but_med->width >= 138 && but_med->height >= 66) {
        int sy = focused ? 33 : 0;
        sdl_blit_pcx_sub(fb, x, y, but_med, 0, sy, 138, 33, 1);
        if (g_ttf_atlas.available && g_ttf_atlas.renderer.draw_text) {
            g_ttf_atlas.renderer.draw_text(g_ttf_atlas.renderer.ctx, fb->pixels,
                                           fb->w, fb->h, fb->w, x + 69, y + 10,
                                           label, ink_dark,
                                           focused ? (int)ink_gold : -1,
                                           REALMRUN_TEXT_UI_MD,
                                           REALMRUN_TEXT_ALIGN_CENTER);
        } else {
            sdl_text_centered(fb, x + 70, y + 14, label, ink_gold);
            sdl_text_centered(fb, x + 69, y + 13, label, ink_dark);
        }
    } else {
        sdl_fb_fill(fb, x, y, 138, 33, shadow);
        sdl_fb_frame(fb, x, y, 138, 33, ink_gold);
        sdl_text_centered(fb, x + 69, y + 13, label, ink_gold);
    }
}

static void sdl_inject_preview_palette(game_fb *fb, const uint8_t *src_pal,
                                       int bgr_quad)
{
    if (!fb || !fb->pixels || !src_pal) return;
    uint8_t used[256];
    memset(used, 0, sizeof(used));
    used[0] = 1;
    size_t npix = (size_t)fb->w * (size_t)fb->h;
    for (size_t i = 0; i < npix; i++)
        used[fb->pixels[i]] = 1;

    int free_idx = 1;
    for (int i = 0; i < 256; i++) {
        uint8_t r = bgr_quad ? src_pal[4 * i + 2] : src_pal[3 * i + 0];
        uint8_t g = bgr_quad ? src_pal[4 * i + 1] : src_pal[3 * i + 1];
        uint8_t b = bgr_quad ? src_pal[4 * i + 0] : src_pal[3 * i + 2];
        if ((r >= 248 && g <= 8 && b >= 248) || (r <= 20 && g >= 248 && b <= 20))
            continue;
        uint8_t nearest = sdl_nearest_rgb(fb->palette, r, g, b);
        int dr = (int)r - (int)fb->palette[3 * nearest + 0];
        int dg = (int)g - (int)fb->palette[3 * nearest + 1];
        int db = (int)b - (int)fb->palette[3 * nearest + 2];
        if (dr * dr + dg * dg + db * db <= 144)
            continue;
        while (free_idx < 255 && used[free_idx])
            free_idx++;
        if (free_idx >= 255)
            break;
        fb->palette[3 * free_idx + 0] = r;
        fb->palette[3 * free_idx + 1] = g;
        fb->palette[3 * free_idx + 2] = b;
        used[free_idx] = 1;
    }
}

static void sdl_merge_ui_marble_palette(uint8_t dst_pal[768],
                                        const uint8_t src_pal[768])
{
    if (!dst_pal || !src_pal) return;
    for (int i = 1; i < 255; i++) {
        if (i == 11) continue;
        uint8_t dr = dst_pal[3 * i + 0];
        uint8_t dg = dst_pal[3 * i + 1];
        uint8_t db = dst_pal[3 * i + 2];
        int dst_is_placeholder =
            (dr <= 20 && dg >= 248 && db <= 20) ||
            (dr >= 248 && dg <= 8 && db >= 248);
        if (!dst_is_placeholder) continue;
        uint8_t sr = src_pal[3 * i + 0];
        uint8_t sg = src_pal[3 * i + 1];
        uint8_t sb = src_pal[3 * i + 2];
        if ((sr <= 20 && sg >= 248 && sb <= 20) ||
            (sr >= 248 && sg <= 8 && sb >= 248))
            continue;
        dst_pal[3 * i + 0] = sr;
        dst_pal[3 * i + 1] = sg;
        dst_pal[3 * i + 2] = sb;
    }
}

static void sdl_blit_bmp_preview(game_fb *fb, int dst_x, int dst_y,
                                 const char *bmp_path)
{
    if (!fb || !bmp_path || !*bmp_path) return;
    FILE *fp = fopen(bmp_path, "rb");
    if (!fp) return;
    unsigned char hdr[54];
    if (fread(hdr, 1, 54, fp) != 54 || hdr[0] != 'B' || hdr[1] != 'M') {
        fclose(fp);
        return;
    }
    uint32_t off = (uint32_t)hdr[10] | ((uint32_t)hdr[11] << 8) |
                   ((uint32_t)hdr[12] << 16) | ((uint32_t)hdr[13] << 24);
    int32_t bw = (int32_t)((uint32_t)hdr[18] | ((uint32_t)hdr[19] << 8) |
                           ((uint32_t)hdr[20] << 16) | ((uint32_t)hdr[21] << 24));
    int32_t bh = (int32_t)((uint32_t)hdr[22] | ((uint32_t)hdr[23] << 8) |
                           ((uint32_t)hdr[24] << 16) | ((uint32_t)hdr[25] << 24));
    uint16_t bpp = (uint16_t)hdr[28] | ((uint16_t)hdr[29] << 8);
    if (bw <= 0 || bw > 256 || bh == 0 || bh > 256 || bh < -256 || bpp != 8) {
        fclose(fp);
        return;
    }
    int top_down = 0;
    if (bh < 0) { bh = -bh; top_down = 1; }
    unsigned char bpal[1024];
    if (fread(bpal, 1, 1024, fp) != 1024) {
        fclose(fp);
        return;
    }
    sdl_inject_preview_palette(fb, bpal, 1);
    uint8_t lut[256];
    for (int i = 0; i < 256; i++) {
        lut[i] = sdl_nearest_rgb(fb->palette, bpal[4 * i + 2],
                                 bpal[4 * i + 1], bpal[4 * i + 0]);
    }
    if (fseek(fp, (long)off, SEEK_SET) != 0) {
        fclose(fp);
        return;
    }
    int stride = (bw + 3) & ~3;
    unsigned char row[256];
    for (int r = 0; r < bh; r++) {
        if (fread(row, 1, (size_t)stride, fp) != (size_t)stride) break;
        int ry = top_down ? r : (bh - 1 - r);
        int dy = dst_y + ry;
        if (dy < 0 || dy >= fb->h) continue;
        for (int rx = 0; rx < bw; rx++) {
            int dx = dst_x + rx;
            if (dx >= 0 && dx < fb->w)
                fb->pixels[(size_t)dy * (size_t)fb->w + (size_t)dx] = lut[row[rx]];
        }
    }
    fclose(fp);
}

typedef struct {
    char dir_path[512];
    char bmp_path[512];
    char folder[32];
    char title[36];
    int  map_w;
    int  map_h;
    int  active_sides;
} sdl_scn_entry;

typedef struct {
    char dir_path[512];
    char pcx_path[512];
    char first_scn_tag[16];
    char title[36];
    int  chapters;
} sdl_camp_entry;

static int sdl_find_subdir_ci(const char *parent, const char *name,
                              char *out, size_t cap)
{
    if (!parent || !name || !out || cap == 0) return 0;
    DIR *d = opendir(parent);
    if (!d) return 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (strcasecmp(de->d_name, name) == 0) {
            int rc = snprintf(out, cap, "%s/%s", parent, de->d_name);
            closedir(d);
            return (rc > 0 && (size_t)rc < cap) ? 1 : 0;
        }
    }
    closedir(d);
    return 0;
}

static void sdl_scan_scn_folder(const char *scn_root, sdl_scn_entry *list,
                                int *io_n, int max_n)
{
    if (!scn_root || !*scn_root || !list || !io_n)
        return;
    DIR *d = opendir(scn_root);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL && *io_n < max_n) {
        if (de->d_name[0] == '.') continue;
        char sub[1024];
        snprintf(sub, sizeof(sub), "%s/%s", scn_root, de->d_name);
        int dup = 0;
        for (int k = 0; k < *io_n; k++) {
            if (strcmp(list[k].dir_path, sub) == 0 ||
                strcasecmp(list[k].folder, de->d_name) == 0) {
                dup = 1;
                break;
            }
        }
        if (dup) continue;
        char sdat[1024];
        if (!sdl_find_subdir_ci(sub, "SCENARIO.DAT", sdat, sizeof(sdat)))
            continue;
        FILE *fp = fopen(sdat, "rb");
        if (!fp) continue;
        unsigned char hdr[128];
        size_t got = fread(hdr, 1, sizeof(hdr), fp);
        fclose(fp);
        if (got < 0x50) continue;

        sdl_scn_entry *e = &list[*io_n];
        memset(e, 0, sizeof(*e));
        snprintf(e->dir_path, sizeof(e->dir_path), "%.511s", sub);
        snprintf(e->folder, sizeof(e->folder), "%.31s", de->d_name);
        e->map_w = (int)((uint16_t)hdr[0x19] | ((uint16_t)hdr[0x1a] << 8));
        e->map_h = (int)((uint16_t)hdr[0x1b] | ((uint16_t)hdr[0x1c] << 8));
        if (e->map_w <= 0 || e->map_w > 300) e->map_w = 85;
        if (e->map_h <= 0 || e->map_h > 300) e->map_h = 80;
        size_t tlen = 0;
        while (tlen < 31 && hdr[0x38 + tlen] >= 32 && hdr[0x38 + tlen] < 127) {
            e->title[tlen] = (char)hdr[0x38 + tlen];
            tlen++;
        }
        e->title[tlen] = '\0';
        if (tlen == 0)
            snprintf(e->title, sizeof(e->title), "%.31s", de->d_name);

        e->active_sides = 8;
        {
            char sdat_sides[1024];
            if (sdl_find_subdir_ci(sub, "SIDES.DAT", sdat_sides, sizeof(sdat_sides))) {
                FILE *sfp = fopen(sdat_sides, "rb");
                if (sfp) {
                    unsigned char sbuf[8 * 452];
                    if (fread(sbuf, 1, sizeof(sbuf), sfp) == sizeof(sbuf)) {
                        int act = 0;
                        for (int si = 0; si < 8; si++) {
                            if (sbuf[si * 452] != 0)
                                act++;
                        }
                        if (act >= 1)
                            e->active_sides = act;
                    }
                    fclose(sfp);
                }
            }
        }
        sdl_find_subdir_ci(sub, "STRAT_S.BMP", e->bmp_path, sizeof(e->bmp_path));
        (*io_n)++;
    }
    closedir(d);
}

static int sdl_scan_scenarios(const char *data_dir, sdl_scn_entry *list, int max_n)
{
    int n = 0;
    char scn_root[512];
    if (data_dir && *data_dir &&
        sdl_find_subdir_ci(data_dir, "SCENARIO", scn_root, sizeof(scn_root)))
        sdl_scan_scn_folder(scn_root, list, &n, max_n);
    char user_root[512];
    if (realmrun_editor_user_scenarios_dir(user_root, sizeof(user_root)))
        sdl_scan_scn_folder(user_root, list, &n, max_n);
    /* Sort alphabetically by title for clean browsing. */
    for (int i = 0; i < n - 1; i++) {
        for (int j = i + 1; j < n; j++) {
            if (strcasecmp(list[i].title, list[j].title) > 0) {
                sdl_scn_entry tmp = list[i];
                list[i] = list[j];
                list[j] = tmp;
            }
        }
    }
    return n;
}

static int sdl_scan_campaigns(const char *data_dir, sdl_camp_entry *list, int max_n)
{
    char camp_root[512];
    if (!sdl_find_subdir_ci(data_dir, "CAMPAIGN", camp_root, sizeof(camp_root)))
        return 0;
    DIR *d = opendir(camp_root);
    if (!d) return 0;
    int n = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL && n < max_n) {
        if (de->d_name[0] == '.') continue;
        char sub[1024];
        snprintf(sub, sizeof(sub), "%s/%s", camp_root, de->d_name);
        char cdat[1024];
        if (!sdl_find_subdir_ci(sub, "CAMPAIGN.DAT", cdat, sizeof(cdat)))
            continue;
        FILE *fp = fopen(cdat, "rb");
        if (!fp) continue;
        unsigned char buf[512];
        size_t got = fread(buf, 1, sizeof(buf), fp);
        fclose(fp);
        if (got < 60) continue;

        sdl_camp_entry *e = &list[n];
        memset(e, 0, sizeof(*e));
        snprintf(e->dir_path, sizeof(e->dir_path), "%.511s", sub);
        size_t tlen = 0;
        while (tlen < 31 && buf[0x09 + tlen] >= 32 && buf[0x09 + tlen] < 127) {
            e->title[tlen] = (char)buf[0x09 + tlen];
            tlen++;
        }
        e->title[tlen] = '\0';
        if (tlen == 0)
            snprintf(e->title, sizeof(e->title), "%.31s", de->d_name);
        /* S-M6-02 / campaign.h: chapter count at 0x2c, first scenario code at 0x2e */
        e->chapters = (int)((uint16_t)buf[0x2c] | ((uint16_t)buf[0x2d] << 8));
        if (e->chapters <= 0 || e->chapters > 32) e->chapters = 8;
        size_t slen = 0;
        while (slen < 8 && buf[0x2e + slen] >= 32 && buf[0x2e + slen] < 127) {
            e->first_scn_tag[slen] = (char)buf[0x2e + slen];
            slen++;
        }
        e->first_scn_tag[slen] = '\0';
        if (!sdl_find_subdir_ci(sub, "CAMPAIGN.PCX", e->pcx_path, sizeof(e->pcx_path)))
            sdl_find_subdir_ci(sub, "CAMPN0.PCX", e->pcx_path, sizeof(e->pcx_path));
        n++;
    }
    closedir(d);
    for (int i = 0; i < n - 1; i++) {
        for (int j = i + 1; j < n; j++) {
            if (strcasecmp(list[i].title, list[j].title) > 0) {
                sdl_camp_entry tmp = list[i];
                list[i] = list[j];
                list[j] = tmp;
            }
        }
    }
    return n;
}

static int sdl_find_scn_by_tag(const char *data_dir, const char *tag,
                               const sdl_scn_entry *scns, int nscns,
                               char *out_dir, size_t out_cap)
{
    if (!tag || !*tag || !out_dir || out_cap == 0)
        return 0;
    for (int i = 0; i < nscns && scns; i++) {
        const char *base = strrchr(scns[i].dir_path, '/');
        const char *bname = base ? base + 1 : scns[i].dir_path;
        if (strcasecmp(bname, tag) == 0 ||
            (scns[i].folder[0] && strcasecmp(scns[i].folder, tag) == 0)) {
            snprintf(out_dir, out_cap, "%s", scns[i].dir_path);
            return 1;
        }
    }
    char scn_root[512];
    if (data_dir && *data_dir &&
        sdl_find_subdir_ci(data_dir, "SCENARIO", scn_root, sizeof(scn_root)) &&
        sdl_find_subdir_ci(scn_root, tag, out_dir, out_cap)) {
        return 1;
    }
    char camp_root[512];
    if (data_dir && *data_dir &&
        sdl_find_subdir_ci(data_dir, "CAMPAIGN", camp_root, sizeof(camp_root))) {
        DIR *d = opendir(camp_root);
        if (d) {
            struct dirent *de;
            while ((de = readdir(d)) != NULL) {
                if (de->d_name[0] == '.') continue;
                char sub[768];
                if (snprintf(sub, sizeof(sub), "%s/%s", camp_root, de->d_name) < (int)sizeof(sub) &&
                    sdl_find_subdir_ci(sub, tag, out_dir, out_cap)) {
                    closedir(d);
                    return 1;
                }
            }
            closedir(d);
        }
    }
    return 0;
}

#include "save_slots.h"

/* --- P2-CAMPAIGN-FLOW: persistent campaign progress + episode resume ------ */

/* Campaign dir (+ data dir) of the run launched from the campaign chooser;
 * empty for non-campaign launches (cleared per menu iteration), read by the
 * endgame win hook. */
static char g_campaign_dir[512];
static char g_campaign_data_dir[512];
static struct realmrun_sdl_audio *g_loop_audio; /* borrowed opts->audio for cutscenes */
static realmrun_campaign_carry g_campaign_carry; /* persisted roster for the GUI session */
static int g_campaign_episode = -1; /* episode the launched run started (-1: unknown/fallback) */
/* P2-CAMPAIGN-GUI-LOOP: scenario dir of the episode FOLLOWING a just-won one.
 * sdl_campaign_advance_win fills it when the win advanced the persisted
 * progress to a non-final episode; empty (or a quit during the between-
 * episodes cutscene) keeps the old exit / menu re-entry flow. */
static char g_campaign_next_dir[512];
static int g_campaign_movie_quit; /* cutscene aborted: no in-process reopen */
static int g_campaign_reopen;     /* one-shot: next setup pass skips the main menu */
static char g_campaign_reopen_dir[512]; /* consumed copy of g_campaign_next_dir */
static int g_endgame_quit = 0; /* window close/quit during the endgame screen */
void realmrun_campaign_carry_apply(realmrun_game *g, const realmrun_campaign_carry *carry);

/* Our own persistent progress marker next to CAMPAIGN.DAT (the RRCP v2 blob
 * written by campaign_game.h; NOT the original SAV, which stays (?) open). */
#define SDL_CAMPAIGN_PROGRESS_FILE "PROGRESS.RRCP"

/* Resolves the campaign's CURRENT episode scenario dir through the persisted
 * progress file (missing/corrupt progress falls back to episode 0; a finished
 * run restarts at episode 0), so the GUI no longer always starts episode 1.
 * Returns 1 and fills out_dir on success (legacy first-tag fallback last). */
static int sdl_campaign_launch_episode(const char *data_dir,
                                       const sdl_camp_entry *camp,
                                       const sdl_scn_entry *scns, int nscns,
                                       char *out_dir, size_t out_cap)
{
    g_campaign_dir[0] = '\0';
    g_campaign_data_dir[0] = '\0';
    g_campaign_title[0] = '\0';
    g_campaign_resign_loaded = 0;
    g_campaign_resign_refused = 0;
    g_campaign_episode = -1;
    memset(&g_campaign_carry, 0, sizeof(g_campaign_carry)); /* no stale carry on any path */
    g_campaign_next_dir[0] = '\0'; /* no stale reopen target on any path */
    g_campaign_movie_quit = 0;
    if (!camp || !camp->dir_path[0]) return 0;

    int ok = 0;
    int had_progress = 0; /* a persisted run must never degrade to episode 1 */
    realmrun_vfs *vfs = NULL;
    if (realmrun_vfs_open(&vfs, camp->dir_path, NULL, NULL) == REALMRUN_OK) {
        unsigned char *buf = NULL;
        size_t blen = 0;
        if (realmrun_vfs_read_file(vfs, "CAMPAIGN.DAT", &buf, &blen) == REALMRUN_OK) {
            realmrun_campaign cam;
            if (realmrun_campaign_parse(buf, blen, &cam) == REALMRUN_OK) {
                realmrun_campaign_game *cg = calloc(1, sizeof(*cg));
                if (cg && realmrun_campaign_game_init(cg, &cam, vfs, "SCENARIO") == REALMRUN_OK) {
                    unsigned char *pbuf = NULL;
                    size_t plen = 0;
                    if (realmrun_vfs_read_file(vfs, SDL_CAMPAIGN_PROGRESS_FILE,
                                               &pbuf, &plen) == REALMRUN_OK) {
                        (void)realmrun_campaign_game_progress_load(cg, pbuf, plen);
                        free(pbuf);
                        had_progress = 1;
                    }
                    if (realmrun_campaign_game_finished(cg)) {
                        realmrun_campaign_progress_init(&cg->progress, &cam);
                        memset(&cg->carry, 0, sizeof(cg->carry)); /* fresh run: no stale reward bank */
                    }
                    g_campaign_carry = cg->carry; /* AFTER any restart reset */
                    int ep = realmrun_campaign_current(&cg->progress);
                    if (ep < 0) ep = 0;
                    g_campaign_episode = ep;
                    const char *code = realmrun_campaign_scenario_code(&cam, ep);
                    /* Direct dir resolution only: sdl_resolve_scn_tag's
                     * scns[0] fallback would silently launch the WRONG
                     * episode while g_campaign_episode says ep. */
                    char scn_root[512];
                    if (code && sdl_find_subdir_ci(data_dir, "SCENARIO",
                                                   scn_root, sizeof(scn_root)) &&
                        sdl_find_subdir_ci(scn_root, code, out_dir, out_cap))
                        ok = 1;
                }
                free(cg);
            }
            free(buf);
        }
        realmrun_vfs_close(vfs);
    }
    (void)scns; (void)nscns; /* campaign episodes always resolve their own dir */

    /* Unparseable CAMPAIGN.DAT: legacy episode-1 scenario launch with NO
     * campaign flow (no progress file, no win advance, no cutscene) - a
     * scns[0] fallback must never masquerade as a campaign episode. */
    if (!ok && !had_progress && camp->first_scn_tag[0] && data_dir) {
        char scn_root[512];
        if (sdl_find_subdir_ci(data_dir, "SCENARIO", scn_root, sizeof(scn_root)) &&
            sdl_find_subdir_ci(scn_root, camp->first_scn_tag, out_dir, out_cap))
            return 1;
    }
    if (ok) {
        snprintf(g_campaign_dir, sizeof(g_campaign_dir), "%s", camp->dir_path);
        if (data_dir)
            snprintf(g_campaign_data_dir, sizeof(g_campaign_data_dir), "%s", data_dir);
        snprintf(g_campaign_title, sizeof(g_campaign_title), "%.63s",
                 camp->title[0] ? camp->title : "Campaign");
    }
    return ok;
}

/* On a WON campaign episode: capture the roster carry-over from the finished
 * frontend-session game, advance the persisted RRCP progress next to
 * CAMPAIGN.DAT, and play the between-episodes cutscene (INTRO.SMK, (?) naming,
 * in the NEXT episode's scenario dir or the campaign dir; graceful no-op when
 * absent, like --movie). The next campaign pick resumes at the advanced
 * episode with the carried roster applied. P2-CAMPAIGN-GUI-LOOP: when the
 * advanced progress is non-final, the next episode's scenario dir is also
 * resolved into g_campaign_next_dir so the sdl loop reopens that episode's
 * setup screen in the same process. */
static void sdl_campaign_advance_win(sdl_surface *surf, realmrun_frontend_session *fs,
                                     int winner)
{
    if (!g_campaign_dir[0] || !fs || !fs->opened || winner < 1) return;
    g_campaign_next_dir[0] = '\0'; /* set below only on a real episode advance */
    g_campaign_movie_quit = 0;
    realmrun_game *g = &fs->session.game;

    realmrun_vfs *vfs = NULL;
    if (realmrun_vfs_open(&vfs, g_campaign_dir, NULL, NULL) != REALMRUN_OK) return;
    unsigned char *buf = NULL;
    size_t blen = 0;
    if (realmrun_vfs_read_file(vfs, "CAMPAIGN.DAT", &buf, &blen) == REALMRUN_OK) {
        realmrun_campaign cam;
        if (realmrun_campaign_parse(buf, blen, &cam) == REALMRUN_OK) {
            realmrun_campaign_game *cg = calloc(1, sizeof(*cg));
            if (cg && realmrun_campaign_game_init(cg, &cam, vfs, "SCENARIO") == REALMRUN_OK) {
                unsigned char *pbuf = NULL;
                size_t plen = 0;
                if (realmrun_vfs_read_file(vfs, SDL_CAMPAIGN_PROGRESS_FILE,
                                           &pbuf, &plen) == REALMRUN_OK) {
                    (void)realmrun_campaign_game_progress_load(cg, pbuf, plen);
                    free(pbuf);
                }
                if (realmrun_campaign_game_finished(cg)) {
                    realmrun_campaign_progress_init(&cg->progress, &cam); /* replayed a finished run: restart */
                    memset(&cg->carry, 0, sizeof(cg->carry)); /* fresh run: no stale reward bank */
                }

                /* Episode guard: only advance when the persisted progress
                 * still points AT the episode this run launched (a stale or
                 * foreign file must never let one win skip episodes). */
                int file_ep = realmrun_campaign_current(&cg->progress);

                if (!realmrun_campaign_game_finished(cg) &&
                    file_ep >= 0 && file_ep == g_campaign_episode &&
                    realmrun_campaign_game_win_advance(cg, g) == REALMRUN_OK) {
                    int persisted = 0; /* progress file replaced on disk? */
                    size_t psz = realmrun_campaign_game_progress_size();
                    uint8_t *pb = malloc(psz);
                    if (pb) {
                        size_t wrote = 0;
                        if (realmrun_campaign_game_progress_save(cg, pb, psz, &wrote) == REALMRUN_OK) {
                            char ppath[1200], tpath[1216];
                            snprintf(ppath, sizeof(ppath), "%s/%s",
                                     g_campaign_dir, SDL_CAMPAIGN_PROGRESS_FILE);
                            snprintf(tpath, sizeof(tpath), "%s.tmp%ld", ppath, (long)getpid());
                            /* Atomic replace: write the temp file fully, then
                             * rename over the progress - a failed write never
                             * truncates the saved progress. O_EXCL requires
                             * fresh creation, and POSIX also rejects symlinks
                             * with O_NOFOLLOW. */
                            int flags = O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW;
#ifdef _WIN32
                            flags |= O_BINARY;
#endif
                            int pfd = open(tpath, flags, 0600);
                            FILE *pf = (pfd >= 0) ? fdopen(pfd, "wb") : NULL;
                            if (pf) {
                                int wok = (fwrite(pb, 1, wrote, pf) == wrote);
                                int cok = (fclose(pf) == 0); /* always close: no fd leak on short write */
                                if (!wok || !cok) {
                                    fprintf(stderr, "realmrun: campaign progress write failed: %s\n", tpath);
                                    remove(tpath);
#ifdef _WIN32
                                } else if (!MoveFileExA(tpath, ppath, MOVEFILE_REPLACE_EXISTING)) {
#else
                                } else if (rename(tpath, ppath) != 0) {
#endif
                                    fprintf(stderr, "realmrun: campaign progress rename failed: %s\n", ppath);
                                    remove(tpath);
                                } else {
                                    persisted = 1;
                                }
                            } else {
                                if (pfd >= 0) close(pfd);
                                fprintf(stderr, "realmrun: cannot open campaign progress %s\n", tpath);
                            }
                        }
                        free(pb);
                    }
                    /* Publish the transition (cutscene + reopen dir) ONLY
                     * when the progress file was actually replaced on disk:
                     * an unpersisted advance must never strand gameplay at
                     * episode N+1 while the file still says N (review 2026-
                     * 11-16, finding 4). */
                    if (persisted) {
                        /* cutscene trigger between episodes: check <camp_dir>/<camp><ep>.smk,
                         * <data_dir>/<camp>/<camp><ep>.smk, then next episode/camp INTRO.SMK */
                        char intro[1024];
                        intro[0] = '\0';
                        int next_ep = realmrun_campaign_current(&cg->progress);
                        if (next_ep >= 0 && g_campaign_data_dir[0]) {
                            const char *cbase = strrchr(g_campaign_dir, '/');
                            cbase = cbase ? (cbase + 1) : g_campaign_dir;
                            char mdir[512], mname[560];
                            if (cbase[0] &&
                                sdl_find_subdir_ci(g_campaign_data_dir, cbase, mdir, sizeof(mdir))) {
                                snprintf(mname, sizeof(mname), "%s%d.SMK", cbase, next_ep);
                                sdl_find_subdir_ci(mdir, mname, intro, sizeof(intro));
                            }
                            if (!intro[0] && cam.code[0] &&
                                sdl_find_subdir_ci(g_campaign_data_dir, cam.code, mdir, sizeof(mdir))) {
                                snprintf(mname, sizeof(mname), "%s%d.SMK", cam.code, next_ep);
                                sdl_find_subdir_ci(mdir, mname, intro, sizeof(intro));
                            }
                        }
                        const char *code = realmrun_campaign_scenario_code(&cam, next_ep);
                        if (!intro[0] && code && code[0] && g_campaign_data_dir[0]) {
                            char scn_root[512], scn_dir[1024];
                            if (sdl_find_subdir_ci(g_campaign_data_dir, "SCENARIO",
                                                   scn_root, sizeof(scn_root)) &&
                                sdl_find_subdir_ci(scn_root, code, scn_dir, sizeof(scn_dir)))
                                sdl_find_subdir_ci(scn_dir, "INTRO.SMK", intro, sizeof(intro));
                        }
                        if (!intro[0])
                            sdl_find_subdir_ci(g_campaign_dir, "INTRO.SMK", intro, sizeof(intro));
                        /* A quit during the endgame screen saved the progress
                         * above but must not chain into cutscene playback
                         * (review 2026-11-16 round 2, finding 2). */
                        if (intro[0] && surf && !g_endgame_quit) {
                            int movie_quit = 0;
                            sdl_phase("cutscene", intro);
                            sdl_movie_phase(surf, intro, g_loop_audio, &movie_quit);
                            if (movie_quit) {
                                g_campaign_movie_quit = 1; /* aborts the in-process reopen */
                                SDL_Event qe; qe.type = SDL_QUIT; SDL_PushEvent(&qe);
                            }
                        }
                        /* P2-CAMPAIGN-GUI-LOOP: the win advanced the campaign
                         * to a non-final episode: resolve that episode's
                         * scenario dir plus its carried roster so
                         * realmrun_sdl_loop_run can reopen the setup screen
                         * for it in the same process. */
                        if (!g_campaign_movie_quit &&
                            !realmrun_campaign_game_finished(cg)) {
                            int nep = realmrun_campaign_current(&cg->progress);
                            const char *ncode = realmrun_campaign_scenario_code(&cam, nep);
                            char scn_root[512];
                            /* Resolve through a scratch buffer: on overflow
                             * sdl_find_subdir_ci leaves a truncated non-empty
                             * path, which must never reach the reopen tail. */
                            char nxt[512];
                            if (ncode && g_campaign_data_dir[0] &&
                                sdl_find_subdir_ci(g_campaign_data_dir, "SCENARIO",
                                                   scn_root, sizeof(scn_root)) &&
                                sdl_find_subdir_ci(scn_root, ncode, nxt, sizeof(nxt))) {
                                snprintf(g_campaign_next_dir,
                                         sizeof(g_campaign_next_dir), "%s", nxt);
                                g_campaign_episode = nep;
                                g_campaign_carry = cg->carry; /* next episode's roster */
                            }
                        }
                    }
                }
            }
            free(cg);
        }
        free(buf);
    }
    realmrun_vfs_close(vfs);
}

static int sdl_campaign_is_final_episode(void)
{
    if (!g_campaign_dir[0] || g_campaign_episode < 0)
        return 0;
    int is_final = 0;
    realmrun_vfs *vfs = NULL;
    if (realmrun_vfs_open(&vfs, g_campaign_dir, NULL, NULL) == REALMRUN_OK) {
        unsigned char *buf = NULL;
        size_t blen = 0;
        if (realmrun_vfs_read_file(vfs, "CAMPAIGN.DAT", &buf, &blen) == REALMRUN_OK) {
            realmrun_campaign cam;
            if (realmrun_campaign_parse(buf, blen, &cam) == REALMRUN_OK &&
                cam.episode_count > 0 &&
                g_campaign_episode + 1 >= (int)cam.episode_count) {
                is_final = 1;
            }
            free(buf);
        }
        realmrun_vfs_close(vfs);
    }
    return is_final;
}

static int sdl_measure_text_px(const char *s, realmrun_text_style style)
{
    if (!s || !*s) return 0;
    if (g_ttf_atlas.available && g_ttf_atlas.renderer.measure_text)
        return g_ttf_atlas.renderer.measure_text(g_ttf_atlas.renderer.ctx, s, style);
    return (int)strlen(s) * 6;
}

static void sdl_draw_wrapped_text(game_fb *fb, int x, int y, int w, int h,
                                  const char *text, uint8_t fg, uint8_t sh,
                                  realmrun_text_style style)
{
    if (!fb || !text || !*text || w <= 24 || h <= 12)
        return;
    const int line_h = (style == REALMRUN_TEXT_UI_MD) ? 16 : 14;
    int cy = y;
    const char *p = text;

    while (*p && cy + line_h <= y + h) {
        if (*p == '\n') {
            cy += (*p == '\n' && p[1] == '\n') ? 10 : line_h;
            while (*p == '\n') p++;
            continue;
        }
        while (*p == ' ') p++;
        if (!*p) break;

        char line[256];
        size_t llen = 0;
        size_t last_fit = 0;
        const char *q = p;
        while (*q && *q != '\n' && llen + 1 < sizeof(line)) {
            line[llen++] = *q++;
            line[llen] = '\0';
            if (sdl_measure_text_px(line, style) > w) {
                llen--;
                break;
            }
            if (*q == '\0' || *q == '\n' || *q == ' ')
                last_fit = llen;
        }
        size_t emit = last_fit > 0 ? last_fit : llen;
        if (emit == 0 && *p) emit = 1;
        char out[256];
        if (emit >= sizeof(out)) emit = sizeof(out) - 1;
        memcpy(out, p, emit);
        out[emit] = '\0';
        while (emit > 0 && out[emit - 1] == ' ')
            out[--emit] = '\0';
        if (out[0]) {
            if (g_ttf_atlas.available && g_ttf_atlas.renderer.draw_text) {
                g_ttf_atlas.renderer.draw_text(
                    g_ttf_atlas.renderer.ctx, fb->pixels,
                    fb->w, fb->h, fb->w, x, cy, out,
                    fg, (int)sh, style, REALMRUN_TEXT_ALIGN_LEFT);
            } else {
                realmrun_hud_font_text(fb->pixels, fb->w, fb->h, fb->w,
                                       x, cy + 2, out, fg);
            }
        }
        cy += line_h;
        p += emit;
        while (*p == ' ') p++;
        if (*p == '\n') {
            p++;
            if (*p == '\n') {
                p++;
                cy += 6;
            }
        }
    }
}

static void sdl_show_campaign_story_screen(sdl_surface *s,
                                           const char *data_dir,
                                           const char *camp_dir,
                                           const char *title,
                                           const char *portrait_name,
                                           const realmrun_campaign_text *ct,
                                           int show_diff_radios,
                                           int *out_quit)
{
    if (out_quit) *out_quit = 0;
    if (!s || !s->fb || !ct || ct->page_count <= 0)
        return;

    realmrun_pcx bg_art, port_art, but_med, dlg_med, butt_std;
    memset(&bg_art, 0, sizeof(bg_art));
    memset(&port_art, 0, sizeof(port_art));
    memset(&but_med, 0, sizeof(but_med));
    memset(&dlg_med, 0, sizeof(dlg_med));
    memset(&butt_std, 0, sizeof(butt_std));

    realmrun_vfs *cvfs = NULL;
    if (camp_dir && camp_dir[0] &&
        realmrun_vfs_open(&cvfs, camp_dir, NULL, NULL) == REALMRUN_OK && cvfs) {
        if (!sdl_load_pcx(cvfs, "bg.pcx", "bg1.pcx", &bg_art))
            (void)sdl_load_pcx(cvfs, "bg2.pcx", NULL, &bg_art);
        if (portrait_name && portrait_name[0])
            (void)sdl_load_pcx(cvfs, portrait_name, "campaign.pcx", &port_art);
        else
            (void)sdl_load_pcx(cvfs, "campaign.pcx", "campn0.pcx", &port_art);
        realmrun_vfs_close(cvfs);
    }
    if (data_dir && data_dir[0]) {
        realmrun_vfs *dvfs = NULL;
        if (realmrun_vfs_open(&dvfs, data_dir, NULL, NULL) == REALMRUN_OK && dvfs) {
            if (!bg_art.pixels)
                (void)sdl_load_pcx(dvfs, "picts/setupscr.pcx", "sets/fantasy/startup.pcx", &bg_art);
            (void)sdl_load_pcx(dvfs, "sets/fantasy/dlg_med.pcx", "picts/dlg_med.pcx", &dlg_med);
            (void)sdl_load_pcx(dvfs, "sets/fantasy/but_med.pcx", "but_med.pcx", &but_med);
            (void)sdl_load_pcx(dvfs, "sets/fantasy/butt_std.pcx", "butt_std.pcx", &butt_std);
            if (!g_menu_cursors_art.pixels)
                (void)sdl_load_pcx(dvfs, "picts/cursors.pcx", "sets/fantasy/cursors.pcx", &g_menu_cursors_art);
            realmrun_vfs_close(dvfs);
        }
    }

    int page = 0;
    int running = 1;
    int dirty = 1;

    while (running) {
        if (dirty) {
            dirty = 0;
            if (bg_art.pixels) {
                memcpy(s->fb->palette, bg_art.palette, 768);
                int cw = (int)bg_art.width < s->fb->w ? (int)bg_art.width : s->fb->w;
                int ch = (int)bg_art.height < s->fb->h ? (int)bg_art.height : s->fb->h;
                for (int y = 0; y < s->fb->h; y++) {
                    const uint8_t *srow = bg_art.pixels + (size_t)(y % ch) * bg_art.width;
                    uint8_t *drow = s->fb->pixels + (size_t)y * (size_t)s->fb->w;
                    for (int x = 0; x < s->fb->w; x++)
                        drow[x] = srow[x % cw];
                }
            } else {
                memset(s->fb->pixels, 0, (size_t)s->fb->w * (size_t)s->fb->h);
            }
            if (dlg_med.pixels)
                sdl_inject_preview_palette(s->fb, dlg_med.palette, 0);
            if (port_art.pixels)
                sdl_inject_preview_palette(s->fb, port_art.palette, 0);

            uint8_t c_navy   = sdl_nearest_rgb(s->fb->palette, 12,  22,  52);
            uint8_t c_panel  = sdl_nearest_rgb(s->fb->palette, 8,   14,  34);
            uint8_t c_gold   = sdl_nearest_rgb(s->fb->palette, 235, 195, 72);
            uint8_t c_silver = sdl_nearest_rgb(s->fb->palette, 175, 184, 212);
            uint8_t c_sil_hi = sdl_nearest_rgb(s->fb->palette, 235, 240, 255);
            uint8_t c_hi     = sdl_nearest_rgb(s->fb->palette, 248, 244, 224);
            uint8_t c_dark   = sdl_nearest_rgb(s->fb->palette, 18,  16,  14);
            uint8_t c_shadow = sdl_nearest_rgb(s->fb->palette, 4,   6,   14);

            int use_med = (dlg_med.pixels && dlg_med.width >= 518 && dlg_med.height >= 374);
            if (use_med) {
                sdl_blit_pcx_sub(s->fb, 61, 53, &dlg_med, 0, 0, 518, 374, 1);
                sdl_draw_ttf_or_scaled(s->fb, 320, 72, title ? title : "Campaign",
                                       2, c_dark, c_dark, c_sil_hi, REALMRUN_TEXT_DISPLAY_MD);

                /* Left text box: thin border directly over DLG_MED marbled blue */
                sdl_fb_frame(s->fb, 94, 112, 276, 216, c_silver);
                sdl_draw_wrapped_text(s->fb, 104, 120, 256, 200,
                                      ct->pages[page], c_hi, c_shadow,
                                      REALMRUN_TEXT_UI_SM);

                /* Right portrait directly over DLG_MED marbled blue */
                if (port_art.pixels) {
                    int pw = (int)port_art.width;
                    int ph = (int)port_art.height;
                    int dx0 = 396, dy0 = 114, dw = 136, dh = 164;
                    if (pw == 128 && ph == 160) {
                        dx0 = 400; dy0 = 116; dw = 128; dh = 160;
                        sdl_blit_pcx_sub(s->fb, dx0, dy0, &port_art, 0, 0, pw, ph, 0);
                    } else {
                        uint8_t plut[256];
                        for (int pi = 0; pi < 256; pi++) {
                            plut[pi] = sdl_nearest_rgb(s->fb->palette,
                                                       port_art.palette[3 * pi + 0],
                                                       port_art.palette[3 * pi + 1],
                                                       port_art.palette[3 * pi + 2]);
                        }
                        for (int py = 0; py < dh && dy0 + py < s->fb->h; py++) {
                            if (dy0 + py < 0) continue;
                            int sy = (py * ph) / dh;
                            const uint8_t *srow = port_art.pixels + (size_t)sy * pw;
                            uint8_t *drow = s->fb->pixels + (size_t)(dy0 + py) * (size_t)s->fb->w + (size_t)dx0;
                            for (int px = 0; px < dw && dx0 + px < s->fb->w; px++) {
                                if (dx0 + px >= 0)
                                    drow[px] = plut[srow[(px * pw) / dw]];
                            }
                        }
                    }
                    sdl_fb_frame(s->fb, dx0 - 2, dy0 - 2, dw + 4, dh + 4, c_gold);
                    sdl_fb_frame(s->fb, dx0 - 1, dy0 - 1, dw + 2, dh + 2, c_silver);
                } else {
                    sdl_fb_frame(s->fb, 398, 114, 132, 164, c_gold);
                }
            } else {
                /* Fallback procedural frame */
                sdl_fb_fill(s->fb, 60, 56, 520, 368, c_navy);
                sdl_fb_frame(s->fb, 60, 56, 520, 368, c_gold);
                sdl_fb_frame(s->fb, 62, 58, 516, 364, c_silver);
                sdl_fb_frame(s->fb, 64, 60, 512, 360, c_gold);

                sdl_fb_fill(s->fb, 146, 46, 348, 30, c_silver);
                sdl_fb_frame(s->fb, 146, 46, 348, 30, c_gold);
                sdl_fb_frame(s->fb, 147, 47, 346, 28, c_hi);
                sdl_draw_ttf_or_scaled(s->fb, 320, 52, title ? title : "Campaign",
                                       2, c_dark, c_dark, c_hi, REALMRUN_TEXT_DISPLAY_MD);

                sdl_fb_fill(s->fb, 100, 112, 272, 218, c_panel);
                sdl_fb_frame(s->fb, 100, 112, 272, 218, c_silver);
                sdl_draw_wrapped_text(s->fb, 110, 122, 252, 200,
                                      ct->pages[page], c_hi, c_shadow,
                                      REALMRUN_TEXT_UI_SM);

                sdl_fb_fill(s->fb, 388, 112, 148, 168, c_panel);
                sdl_fb_frame(s->fb, 388, 112, 148, 168, c_gold);
                if (port_art.pixels) {
                    int pw = (int)port_art.width;
                    int ph = (int)port_art.height;
                    int dx0 = 390, dy0 = 114, dw = 144, dh = 164;
                    if (pw == dw && ph == dh) {
                        sdl_blit_pcx_sub(s->fb, dx0, dy0, &port_art, 0, 0, pw, ph, 0);
                    } else {
                        uint8_t plut[256];
                        for (int pi = 0; pi < 256; pi++) {
                            plut[pi] = sdl_nearest_rgb(s->fb->palette,
                                                       port_art.palette[3 * pi + 0],
                                                       port_art.palette[3 * pi + 1],
                                                       port_art.palette[3 * pi + 2]);
                        }
                        for (int py = 0; py < dh && dy0 + py < s->fb->h; py++) {
                            if (dy0 + py < 0) continue;
                            int sy = (py * ph) / dh;
                            const uint8_t *srow = port_art.pixels + (size_t)sy * pw;
                            uint8_t *drow = s->fb->pixels + (size_t)(dy0 + py) * (size_t)s->fb->w + (size_t)dx0;
                            for (int px = 0; px < dw && dx0 + px < s->fb->w; px++) {
                                if (dx0 + px >= 0)
                                    drow[px] = plut[srow[(px * pw) / dw]];
                            }
                        }
                    }
                }
            }

            if (show_diff_radios) {
                static const char *const k_cdiff[3] = { "Easy", "Normal", "Expert" };
                static const int rx[3] = { 392, 466, 392 };
                static const int ry[3] = { 290, 290, 310 };
                int have_orbs = (butt_std.pixels && butt_std.width >= 245 && butt_std.height >= 100);
                for (int d = 0; d < 3; d++) {
                    if (have_orbs) {
                        sdl_blit_pcx_sub(s->fb, rx[d] - 2, ry[d] - 4, &butt_std,
                                         209, g_campaign_difficulty == d ? 19 : 0, 15, 18, 1);
                    } else {
                        sdl_fb_frame(s->fb, rx[d], ry[d], 11, 11, c_gold);
                        if (g_campaign_difficulty == d)
                            sdl_fb_fill(s->fb, rx[d] + 3, ry[d] + 3, 5, 5, c_hi);
                    }
                    if (g_ttf_atlas.available && g_ttf_atlas.renderer.draw_text) {
                        g_ttf_atlas.renderer.draw_text(
                            g_ttf_atlas.renderer.ctx, s->fb->pixels,
                            s->fb->w, s->fb->h, s->fb->w,
                            rx[d] + 15, ry[d] - 1, k_cdiff[d],
                            g_campaign_difficulty == d ? c_hi : c_silver,
                            (int)c_shadow, REALMRUN_TEXT_UI_SM, REALMRUN_TEXT_ALIGN_LEFT);
                    } else {
                        realmrun_hud_font_text(s->fb->pixels, s->fb->w, s->fb->h, s->fb->w,
                                               rx[d] + 15, ry[d] + 2, k_cdiff[d],
                                               g_campaign_difficulty == d ? c_hi : c_silver);
                    }
                }
            }

            /* Page arrows + "Page X of Y" */
            if (ct->page_count > 1) {
                sdl_fb_frame(s->fb, 142, 354, 28, 22, page > 0 ? c_gold : c_silver);
                sdl_text_centered_shadow(s->fb, 156, 362, "<",
                                         page > 0 ? c_hi : c_silver, c_shadow);

                sdl_fb_frame(s->fb, 174, 354, 28, 22,
                             page + 1 < ct->page_count ? c_gold : c_silver);
                sdl_text_centered_shadow(s->fb, 188, 362, ">",
                                         page + 1 < ct->page_count ? c_hi : c_silver, c_shadow);

                char pg[40];
                snprintf(pg, sizeof(pg), "Page %d of %d", page + 1, ct->page_count);
                if (g_ttf_atlas.available && g_ttf_atlas.renderer.draw_text) {
                    g_ttf_atlas.renderer.draw_text(
                        g_ttf_atlas.renderer.ctx, s->fb->pixels,
                        s->fb->w, s->fb->h, s->fb->w, 214, 358, pg,
                        c_hi, (int)c_shadow, REALMRUN_TEXT_UI_SM, REALMRUN_TEXT_ALIGN_LEFT);
                } else {
                    realmrun_hud_font_text(s->fb->pixels, s->fb->w, s->fb->h, s->fb->w,
                                           214, 361, pg, c_hi);
                }
            }

            sdl_draw_scroll_btn(s->fb, &but_med, 404, 350, "Done", 1,
                                c_dark, c_gold, c_shadow);
            if (g_cursor_visible && g_menu_cursors_art.pixels)
                sdl_blit_cursor_pcx(s->fb, &g_menu_cursors_art, g_cursor_x, g_cursor_y, 0, 0, 0, 0);
            setup_present(s);
        }

        SDL_Event ev;
        if (!SDL_WaitEventTimeout(&ev, 50))
            continue;
        do {
            int pdx = 0, pdy = 0, pa = 0, pb = 0, px = 0, py = 0, pst = 0, pbk = 0, plb = 0, prb = 0;
            int has_pad = sdl_extract_pad_nav(&ev, &pdx, &pdy, &pa, &pb, &px, &py, &pst, &pbk, &plb, &prb);
            if (ev.type == SDL_QUIT) {
                if (out_quit) *out_quit = 1;
                running = 0;
                break;
            }
            if (ev.type == SDL_MOUSEMOTION && sdl_is_real_mouse_motion(&ev)) {
                int gx = -1, gy = -1;
                sdl_win_to_game(s->win, s->ren, s->fb->w, s->fb->h,
                                ev.motion.x, ev.motion.y, &gx, &gy);
                if (gx >= 0 && gy >= 0) {
                    g_cursor_x = gx;
                    g_cursor_y = gy;
                    g_cursor_visible = 1;
                    dirty = 1;
                }
            } else if (ev.type == SDL_MOUSEBUTTONDOWN && ev.button.button == SDL_BUTTON_LEFT) {
                int gx = -1, gy = -1;
                sdl_win_to_game(s->win, s->ren, s->fb->w, s->fb->h,
                                ev.button.x, ev.button.y, &gx, &gy);
                g_cursor_x = gx; g_cursor_y = gy; g_cursor_visible = 1;
                if (ct->page_count > 1 && gx >= 140 && gx < 172 && gy >= 352 && gy < 378 && page > 0) {
                    page--;
                    dirty = 1;
                } else if (ct->page_count > 1 && gx >= 172 && gx < 204 && gy >= 352 && gy < 378 && page + 1 < ct->page_count) {
                    page++;
                    dirty = 1;
                } else if (show_diff_radios && gx >= 388 && gx < 540 && gy >= 286 && gy < 326) {
                    static const int rx[3] = { 392, 466, 392 };
                    static const int ry[3] = { 290, 290, 310 };
                    for (int d = 0; d < 3; d++) {
                        if (gx >= rx[d] - 4 && gx < rx[d] + 70 && gy >= ry[d] - 4 && gy < ry[d] + 18) {
                            g_campaign_difficulty = d;
                            dirty = 1;
                            break;
                        }
                    }
                } else if (gx >= 400 && gx < 546 && gy >= 346 && gy < 388) {
                    running = 0;
                    break;
                }
            } else if (ev.type == SDL_KEYDOWN) {
                SDL_Keycode k = ev.key.keysym.sym;
                if ((k == SDLK_LEFT || k == SDLK_PAGEUP) && page > 0) {
                    page--;
                    dirty = 1;
                } else if ((k == SDLK_RIGHT || k == SDLK_PAGEDOWN) && page + 1 < ct->page_count) {
                    page++;
                    dirty = 1;
                } else if (k == SDLK_RETURN || k == SDLK_KP_ENTER ||
                           k == SDLK_SPACE || k == SDLK_ESCAPE) {
                    if (k == SDLK_SPACE && page + 1 < ct->page_count) {
                        page++;
                        dirty = 1;
                    } else {
                        running = 0;
                        break;
                    }
                }
            } else if (has_pad) {
                if (pdx < 0 && page > 0) { page--; dirty = 1; }
                else if (pdx > 0 && page + 1 < ct->page_count) { page++; dirty = 1; }
                else if (pa || pb || pst) { running = 0; break; }
            }
        } while (running && SDL_PollEvent(&ev));
    }

    realmrun_pcx_free(&bg_art);
    realmrun_pcx_free(&port_art);
    realmrun_pcx_free(&but_med);
    realmrun_pcx_free(&dlg_med);
    realmrun_pcx_free(&butt_std);
}

static int sdl_campaign_try_rules_open(sdl_surface *s,
                                       const realmrun_sdl_loop_opts *opts,
                                       realmrun_frontend_session *fs,
                                       realmrun_seats *seats,
                                       int is_reopen,
                                       int *out_started, int *out_quit)
{
    if (out_started) *out_started = 0;
    if (out_quit) *out_quit = 0;
    if (!g_campaign_dir[0] || g_campaign_episode < 0 ||
        !opts || !opts->setup_scenario_dir || !*opts->setup_scenario_dir)
        return -1;

    realmrun_vfs *cvfs = NULL;
    if (realmrun_vfs_open(&cvfs, g_campaign_dir, NULL, NULL) != REALMRUN_OK || !cvfs)
        return -1;

    char rname[64];
    snprintf(rname, sizeof(rname), "Rules%d.ini", g_campaign_episode);
    unsigned char *rbuf = NULL;
    size_t rlen = 0;
    if (realmrun_vfs_read_file(cvfs, rname, &rbuf, &rlen) != REALMRUN_OK) {
        realmrun_vfs_close(cvfs);
        return -1; /* Preserve Rules*.ini-less GLGUI / setup fallback */
    }

    realmrun_campaign_rules cr;
    realmrun_err rerr = realmrun_campaign_rules_parse(rbuf, rlen, &cr);
    free(rbuf);
    if (rerr != REALMRUN_OK || !cr.loaded) {
        realmrun_vfs_close(cvfs);
        return -1;
    }

    g_campaign_resign_loaded = 0;
    g_campaign_resign_refused = 0;
    {
        char rsname[64];
        unsigned char *rsbuf = NULL;
        size_t rslen = 0;
        snprintf(rsname, sizeof(rsname), "Resign%d.txt", g_campaign_episode);
        if (realmrun_vfs_read_file(cvfs, rsname, &rsbuf, &rslen) == REALMRUN_OK) {
            if (realmrun_campaign_resign_parse(rsbuf, rslen, &g_campaign_resign) == REALMRUN_OK)
                g_campaign_resign_loaded = 1;
            free(rsbuf);
        }
    }

    /* Show Campn.txt Story Intro on episode 0 launch + Stext<ep>.TXT chapter briefing */
    if (!is_reopen && g_campaign_episode == 0) {
        unsigned char *tbuf = NULL;
        size_t tlen = 0;
        if (realmrun_vfs_read_file(cvfs, "Campn.txt", &tbuf, &tlen) == REALMRUN_OK) {
            realmrun_campaign_text ct;
            if (realmrun_campaign_text_parse(tbuf, tlen, &ct) == REALMRUN_OK && ct.page_count > 0) {
                int q = 0;
                sdl_show_campaign_story_screen(s, opts->setup_data_dir, g_campaign_dir,
                                               g_campaign_title[0] ? g_campaign_title : "Campaign",
                                               "Campn0.pcx", &ct, 1, &q);
                if (q) {
                    free(tbuf);
                    realmrun_vfs_close(cvfs);
                    if (out_quit) *out_quit = 1;
                    return 0;
                }
            }
            free(tbuf);
        }
    }
    {
        char stname[64], stport[64], sthdr[64];
        unsigned char *tbuf = NULL;
        size_t tlen = 0;
        snprintf(stname, sizeof(stname), "stext%d.TXT", g_campaign_episode);
        snprintf(stport, sizeof(stport), "Stext%d0.pcx", g_campaign_episode);
        snprintf(sthdr, sizeof(sthdr), "Chapter %d", g_campaign_episode + 1);
        if (realmrun_vfs_read_file(cvfs, stname, &tbuf, &tlen) == REALMRUN_OK) {
            realmrun_campaign_text ct;
            if (realmrun_campaign_text_parse(tbuf, tlen, &ct) == REALMRUN_OK && ct.page_count > 0) {
                int q = 0;
                sdl_show_campaign_story_screen(s, opts->setup_data_dir, g_campaign_dir,
                                               sthdr, stport, &ct, 1, &q);
                if (q) {
                    free(tbuf);
                    realmrun_vfs_close(cvfs);
                    if (out_quit) *out_quit = 1;
                    return 0;
                }
            }
            free(tbuf);
        }
    }
    realmrun_vfs_close(cvfs);

    realmrun_scenario *scn = NULL;
    if (realmrun_scenario_open(&scn, opts->setup_scenario_dir) != REALMRUN_OK || !scn)
        return 1;
    const realmrun_sides *sides = realmrun_scenario_sides(scn);

    memset(seats, 0, sizeof(*seats));
    realmrun_seats_init(seats, REALMRUN_SIDES_COUNT);
    sdl_sync_open_controllers();
    for (int i = 0; i < SDL_NumJoysticks(); i++) {
        if (!SDL_IsGameController(i)) continue;
        char guid[64];
        SDL_JoystickGetGUIDString(SDL_JoystickGetDeviceGUID(i), guid, sizeof(guid));
        realmrun_seats_pad_added(seats, (realmrun_instance_id)SDL_JoystickGetDeviceInstanceID(i),
                                 guid, "", NULL);
    }

    realmrun_newgame_setup prefill;
    if (realmrun_newgame_setup_init(&prefill, sides, REALMRUN_SETUP_SRC_PROVISIONAL) != REALMRUN_OK ||
        realmrun_newgame_setup_apply_seats(&prefill, sides, seats, NULL) != REALMRUN_OK) {
        realmrun_scenario_close(scn);
        return 1;
    }
    realmrun_seats_set_hotseat(seats, 1);

    int campaign_ai_lvl = (g_campaign_difficulty == 0) ? 1
                        : (g_campaign_difficulty == 2) ? 3 : 2;
    int human_assigned = 0;

    for (int k = 0; k < seats->side_count && k < REALMRUN_CAMPAIGN_RULE_SLOTS; k++) {
        int slot_act = sides ? realmrun_sides_active(sides, k) : 1;
        char role = cr.slots[k].role;
        char sname_buf[REALMRUN_NAME_MAX];
        if (cr.slots[k].has_name) {
            snprintf(sname_buf, sizeof(sname_buf), "%.31s", cr.slots[k].name);
        } else {
            realmrun_side_record srec;
            if (sides && realmrun_sides_get(sides, k, &srec) == REALMRUN_OK &&
                srec.name[0])
                snprintf(sname_buf, sizeof(sname_buf), "%.31s", srec.name);
            else
                snprintf(sname_buf, sizeof(sname_buf), "%.31s", seats->sides[k].name);
        }
        if (role == 'H' && slot_act) {
            seats->sides[k].allow_unused = 0;
            (void)realmrun_seats_assign_human(seats, k, sname_buf, -1, REALMRUN_INSTANCE_KMT);
            human_assigned = 1;
        } else if (slot_act && (role == 'W' || role == 'L' || role == 'K' || role == '*')) {
            seats->sides[k].allow_unused = 0;
            realmrun_ai_level alvl = (realmrun_ai_level)campaign_ai_lvl;
            if (g_campaign_difficulty == 1 && role == 'K')
                alvl = REALMRUN_AI_KNIGHT;
            (void)realmrun_seats_set_ai(seats, k, alvl);
            if (sname_buf[0])
                snprintf(seats->sides[k].name, REALMRUN_NAME_MAX, "%.31s", sname_buf);
        } else {
            seats->sides[k].allow_unused = 1;
            (void)realmrun_seats_set_unused(seats, k);
        }
    }
    if (!human_assigned) {
        for (int k = 0; k < seats->side_count; k++) {
            if (seats->sides[k].type == REALMRUN_SIDE_AI) {
                (void)realmrun_seats_assign_human(seats, k, seats->sides[k].name, -1,
                                                  REALMRUN_INSTANCE_KMT);
                break;
            }
        }
    }

    realmrun_newgame_setup ng_setup;
    if (realmrun_newgame_setup_from_seats(seats, sides, &ng_setup) != REALMRUN_OK) {
        realmrun_scenario_close(scn);
        return 1;
    }

    realmrun_frontend_opts fopts;
    memset(&fopts, 0, sizeof(fopts));
    fopts.scenario_dir = opts->setup_scenario_dir;
    fopts.seed = opts->setup_seed ? opts->setup_seed : 1;
    fopts.start_treasury = opts->setup_start_treasury ? opts->setup_start_treasury : 100;
    fopts.ai_difficulty = opts->setup_ai_difficulty ? opts->setup_ai_difficulty : campaign_ai_lvl;
    fopts.hidden_map = 0;
    fopts.opt_diplomacy_off = 0;
    fopts.opt_quests_off = 0;
    fopts.victory_cond.type = (realmrun_victory_type)0;
    fopts.seats = seats;
    fopts.setup = &ng_setup;
    fopts.data_dir = opts->setup_data_dir;
    fopts.rules_name = sdl_setup_rules_name(opts, NULL);
    if (opts->have_codepatch)
        fopts.codepatch = &opts->codepatch;
    if (is_reopen || (!opts->save_path && !opts->setup_save_path))
        fopts.campaign_carry = &g_campaign_carry;

    realmrun_err oe = realmrun_frontend_session_open(fs, &fopts);
    if (oe == REALMRUN_OK)
        sdl_reset_side_panels();
    realmrun_scenario_close(scn);
    if (oe != REALMRUN_OK) {
        fprintf(stderr, "realmrun: campaign rules open failed: %s\n", realmrun_strerror(oe));
        return 1;
    }
    if (out_started) *out_started = 1;
    return 0;
}

static int sdl_campaign_resign_check(sdl_surface *surf,
                                     realmrun_frontend_session *fs,
                                     realmrun_hud_view_model *hud)
{
    if (!g_campaign_resign_loaded || g_campaign_resign_refused ||
        !surf || !surf->fb || !fs || !fs->opened || !hud || g_endgame_shown)
        return 0;
    if (hud->dialog.kind != REALMRUN_HUD_MODAL_NONE ||
        realmrun_frontend_session_banner_up(fs))
        return 0;

    const realmrun_game *g = &fs->session.game;
    int human_side = -1;
    int enemy_alive = 0;
    int human_cities = 0;
    int total_cities = (int)g->cities.count;
    int side_cities[REALMRUN_GAME_MAX_SIDES] = {0};
    int side_units[REALMRUN_GAME_MAX_SIDES] = {0};

    for (int s = 1; s < g->side_count && s < REALMRUN_GAME_MAX_SIDES; s++) {
        if (!g->sides[s].active) continue;
        if (!sdl_is_side_ai(fs, s)) {
            if (human_side < 0) human_side = s;
        } else {
            enemy_alive++;
        }
    }
    if (human_side < 1 || enemy_alive < 1)
        return 0;

    for (int ci = 0; ci < total_cities; ci++) {
        int ow = g->cities.cities[ci].side;
        if (ow >= 1 && ow < REALMRUN_GAME_MAX_SIDES)
            side_cities[ow]++;
        if (ow == human_side)
            human_cities++;
    }
    for (int si = 0; si < REALMRUN_STACK_POOL; si++) {
        const realmrun_stack *st = &g->stacks.stacks[si];
        if (st->used && st->count > 0 && st->side >= 1 && st->side < REALMRUN_GAME_MAX_SIDES)
            side_units[st->side] += st->count;
    }

    /* Check all required cities from Resign*.txt [CITIES] */
    for (int i = 0; i < g_campaign_resign.req_city_count; i++) {
        int found = 0;
        for (int ci = 0; ci < total_cities; ci++) {
            const realmrun_city *c = &g->cities.cities[ci];
            if (c->side == human_side && strcasecmp(c->name, g_campaign_resign.req_cities[i]) == 0) {
                found = 1;
                break;
            }
        }
        if (!found) return 0;
    }

    /* Check all required eliminated sides from Resign*.txt [SIDES] */
    for (int i = 0; i < g_campaign_resign.req_side_count; i++) {
        for (int s = 1; s < g->side_count && s < REALMRUN_GAME_MAX_SIDES; s++) {
            char sn[32];
            sdl_side_display_name(fs, s, sn, sizeof(sn));
            if (strcasecmp(sn, g_campaign_resign.req_sides[i]) == 0) {
                if (g->sides[s].active && (side_cities[s] > 0 || side_units[s] > 0))
                    return 0;
            }
        }
    }

    int max_enemy_cities = 0, max_enemy_units = 0;
    for (int s = 1; s < g->side_count && s < REALMRUN_GAME_MAX_SIDES; s++) {
        if (s == human_side || !g->sides[s].active) continue;
        if (side_cities[s] > max_enemy_cities) max_enemy_cities = side_cities[s];
        if (side_units[s] > max_enemy_units) max_enemy_units = side_units[s];
    }

    int threshold_met = 0;
    if (g_campaign_resign.option_powerful) {
        if ((total_cities > 0 && human_cities * 100 >= total_cities * 50) ||
            (human_cities >= max_enemy_cities * 2 && side_units[human_side] >= max_enemy_units * 2))
            threshold_met = 1;
    } else {
        if ((total_cities > 0 && human_cities * 2 >= total_cities) ||
            (human_cities >= max_enemy_cities * 2 && human_cities >= 6))
            threshold_met = 1;
    }
    if (!threshold_met)
        return 0;

    int sel = 0; /* 0 = Accept, 1 = Refuse */
    int showing_refuse = 0;
    uint32_t open_ms = SDL_GetTicks();
    uint8_t c_gold   = sdl_nearest_rgb(surf->fb->palette, 240, 200, 72);
    uint8_t c_hi     = sdl_nearest_rgb(surf->fb->palette, 250, 244, 210);
    uint8_t c_sil_hi = sdl_nearest_rgb(surf->fb->palette, 235, 240, 255);
    uint8_t c_dark   = sdl_nearest_rgb(surf->fb->palette, 16, 18, 28);
    uint8_t c_ink    = sdl_nearest_rgb(surf->fb->palette, 22, 18, 14);
    int use_med = (g_dlg_med_art.pixels && g_dlg_med_art.width >= 518 &&
                   g_dlg_med_art.height >= 374);
    int btn_y = use_med ? 344 : 298;

    for (;;) {
        realmrun_frontend_session_render_at(fs, surf->fb->pixels,
                                            surf->fb->w, surf->fb->h,
                                            hud->map_dst_x, hud->map_dst_y);
        realmrun_hud_render(hud, fs, surf->fb->pixels,
                            surf->fb->w, surf->fb->h, surf->fb->w);

        if (use_med) {
            sdl_blit_pcx_sub(surf->fb, 61, 53, &g_dlg_med_art, 0, 0, 518, 374, 1);
            sdl_draw_ttf_or_scaled(surf->fb, 320, 72,
                                   showing_refuse ? "Surrender Refused" : "Enemy Surrender",
                                   2, c_ink, c_ink, c_sil_hi, REALMRUN_TEXT_DISPLAY_MD);
        } else {
            sdl_fb_fill(surf->fb, 96, 118, 448, 232, c_dark);
            sdl_fb_frame(surf->fb, 96, 118, 448, 232, c_gold);
            sdl_fb_frame(surf->fb, 98, 120, 444, 228, c_hi);

            sdl_draw_ttf_or_scaled(surf->fb, 320, 134,
                                   showing_refuse ? "Surrender Refused" : "Enemy Surrender",
                                   2, c_gold, c_hi, c_dark, REALMRUN_TEXT_DISPLAY_MD);
        }
        const char *msg = showing_refuse
                              ? (g_campaign_resign.refuse_text[0] ? g_campaign_resign.refuse_text : "To battle!")
                              : (g_campaign_resign.offer_text[0] ? g_campaign_resign.offer_text : "The remaining enemies offer to surrender. Accept?");
        sdl_draw_wrapped_text(surf->fb, use_med ? 116 : 120, use_med ? 136 : 174,
                              use_med ? 408 : 400, use_med ? 176 : 110,
                              msg, c_hi, c_dark, REALMRUN_TEXT_UI_MD);

        if (showing_refuse) {
            sdl_draw_scroll_btn(surf->fb, &g_but_med_art, 251, btn_y, "OK", 1,
                                c_ink, c_gold, c_dark);
        } else {
            sdl_draw_scroll_btn(surf->fb, &g_but_med_art, 140, btn_y, "Accept", sel == 0,
                                c_ink, c_gold, c_dark);
            sdl_draw_scroll_btn(surf->fb, &g_but_med_art, 362, btn_y, "Refuse", sel == 1,
                                c_ink, c_gold, c_dark);
        }
        setup_present(surf);

        SDL_Event rev;
        while (SDL_PollEvent(&rev)) {
            if (rev.type == SDL_QUIT) {
                g_endgame_quit = 1;
                return 0;
            }
            if (SDL_GetTicks() - open_ms < 250u)
                continue;
            if (rev.type == SDL_MOUSEBUTTONDOWN && rev.button.button == SDL_BUTTON_LEFT) {
                int gx = -1, gy = -1;
                sdl_win_to_game(surf->win, surf->ren, surf->fb->w, surf->fb->h,
                                rev.button.x, rev.button.y, &gx, &gy);
                if (showing_refuse) {
                    if (gx >= 240 && gx < 400 && gy >= btn_y - 4 && gy < btn_y + 38)
                        return 0;
                } else if (gy >= btn_y - 4 && gy < btn_y + 38) {
                    if (gx >= 136 && gx < 282) {
                        return 1;
                    } else if (gx >= 358 && gx < 504) {
                        g_campaign_resign_refused = 1;
                        showing_refuse = 1;
                        open_ms = SDL_GetTicks();
                    }
                }
            } else if (rev.type == SDL_KEYDOWN) {
                SDL_Keycode k = rev.key.keysym.sym;
                if (showing_refuse) {
                    if (k == SDLK_RETURN || k == SDLK_KP_ENTER || k == SDLK_SPACE || k == SDLK_ESCAPE)
                        return 0;
                } else if (k == SDLK_LEFT || k == SDLK_RIGHT || k == SDLK_TAB) {
                    sel ^= 1;
                } else if (k == SDLK_ESCAPE) {
                    g_campaign_resign_refused = 1;
                    showing_refuse = 1;
                    open_ms = SDL_GetTicks();
                } else if (k == SDLK_RETURN || k == SDLK_KP_ENTER || k == SDLK_SPACE) {
                    if (sel == 0)
                        return 1;
                    g_campaign_resign_refused = 1;
                    showing_refuse = 1;
                    open_ms = SDL_GetTicks();
                }
            }
        }
        SDL_Delay(35);
    }
}

/* P1-UI-WIRING: Load-screen save-slot state. The scan is time-gated (2 s)
 * because the menu renders only on input (D-016 event-driven). */
static realmrun_save_slot g_menu_saves[REALMRUN_SAVE_SLOTS_MAX];
static int g_menu_nsaves = 0;
static int g_menu_sel_save = 0;
static int g_menu_save_top = 0;   /* first visible row of the 7-row window */

static int sdl_save_file_exists(const char *path); /* defined below */
static int sdl_has_suffix_ci(const char *s, const char *suf);
static Uint32 g_menu_saves_scan_ms = 0;
static int g_menu_saves_scanned = 0;   /* first Load-screen render scans at once */

static int sdl_menu_saves_dir(const char *save_path, char *dir, size_t cap)
{
    const char *slash;
    size_t n;
    if (!dir || cap == 0) return 0;
    if (!save_path || !save_path[0])
        return sdl_default_saves_dir(dir, cap);
    slash = strrchr(save_path, '/');
    if (!slash) {
        snprintf(dir, cap, ".");
        return 1;
    }
    n = (size_t)(slash - save_path);
    if (n == 0) n = 1; /* "/file.sav" -> "/" */
    if (n >= cap) return 0;
    memcpy(dir, save_path, n);
    dir[n] = 0;
    return 1;
}

static void sdl_menu_scan_saves(const char *save_path)
{
    char dir[512];
    /* Keep the highlighted file selected across rescans: the index may
     * shift when mtimes reorder the list, so re-select by name. */
    char keep[REALMRUN_SAVE_NAME_MAX];
    int had_sel = (g_menu_nsaves > 0 && g_menu_sel_save >= 0 &&
                   g_menu_sel_save < g_menu_nsaves);
    if (had_sel)
        snprintf(keep, sizeof(keep), "%s", g_menu_saves[g_menu_sel_save].name);
    if (sdl_menu_saves_dir(save_path, dir, sizeof(dir))) {
        int r = realmrun_save_slots_scan(dir, g_menu_saves,
                                         REALMRUN_SAVE_SLOTS_MAX - 1);
        g_menu_nsaves = (r > 0) ? r : 0;
        if (r < 0)
            return; /* unreadable dir: retry on the next input render */
    } else
        g_menu_nsaves = 0;
    /* Legacy --save target (any extension, or older than the .sav list):
     * keep it reachable as the last row instead of losing it. */
    if (save_path && g_menu_nsaves < REALMRUN_SAVE_SLOTS_MAX) {
        const char *base = strrchr(save_path, '/');
        base = base ? base + 1 : save_path;
        int listed = 0;
        for (int i = 0; i < g_menu_nsaves; i++)
            if (strcmp(g_menu_saves[i].name, base) == 0) { listed = 1; break; }
        if (!listed && strlen(base) < REALMRUN_SAVE_NAME_MAX &&
            sdl_save_file_exists(save_path)) {
            realmrun_save_slot *slot = &g_menu_saves[g_menu_nsaves++];
            memset(slot, 0, sizeof(*slot));
            snprintf(slot->name, sizeof(slot->name), "%s", base);
            slot->mtime = -1;
            if (sdl_has_suffix_ci(base, ".rrsv"))
                slot->has_meta = realmrun_savegame_peek_meta(save_path, &slot->meta) == REALMRUN_OK;
        }
    }
    if (had_sel) {
        for (int i = 0; i < g_menu_nsaves; i++) {
            if (strcmp(g_menu_saves[i].name, keep) == 0) {
                g_menu_sel_save = i;
                break;
            }
        }
    }
    if (g_menu_sel_save >= g_menu_nsaves) {
        g_menu_sel_save = 0;
        g_menu_save_top = 0; /* keep selection inside the visible window */
    }
    if (g_menu_nsaves <= 7) {
        g_menu_save_top = 0;
    } else {
        if (g_menu_sel_save < g_menu_save_top)
            g_menu_save_top = g_menu_sel_save;
        if (g_menu_sel_save >= g_menu_save_top + 7)
            g_menu_save_top = g_menu_sel_save - 6;
        if (g_menu_save_top + 7 > g_menu_nsaves)
            g_menu_save_top = g_menu_nsaves - 7;
    }
    g_menu_saves_scanned = 1;
    g_menu_saves_scan_ms = SDL_GetTicks();
}

static int sdl_save_file_exists(const char *path)
{
    if (!path || !*path) return 0;
    FILE *fp = fopen(path, "rb");
    if (!fp) return 0;
    fclose(fp);
    return 1;
}

/* P1-RANDOM-MAP: fully synthetic scenario generation (src/core/randmap.c).
 * Every file the S-M4-01/02 reader requires is written from scratch — the
 * terrain distribution follows the LANDFORM/WATER selections, cities/ruins
 * are placed per the CITY selection, and SIDES.DAT activates the chosen
 * faction count. Same seed => identical map. No original data is read. */

/* The engine's private random-map directory and the generator's own file
 * names (incl. the RANDMAP.TXT completion marker):
 * cleanup only ever removes exactly these — a directory rejected by the
 * generator's validation keeps foreign entries untouched. */
static char s_random_dir[512];

#ifdef _WIN32
static BY_HANDLE_FILE_INFORMATION s_random_dir_identity;

static int sdl_random_dir_matches(HANDLE dir, const BY_HANDLE_FILE_INFORMATION *identity)
{
    BY_HANDLE_FILE_INFORMATION info;
    return GetFileInformationByHandle(dir, &info) &&
           (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
           !(info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
           info.dwVolumeSerialNumber == identity->dwVolumeSerialNumber &&
           info.nFileIndexHigh == identity->nFileIndexHigh &&
           info.nFileIndexLow == identity->nFileIndexLow;
}

static int sdl_random_dir_empty(HANDLE dir)
{
    union {
        FILE_ID_BOTH_DIR_INFO alignment;
        unsigned char bytes[4096];
    } listing;
    while (GetFileInformationByHandleEx(dir, FileIdBothDirectoryInfo,
                                        listing.bytes, sizeof(listing.bytes))) {
        const unsigned char *cursor = listing.bytes;
        for (;;) {
            const FILE_ID_BOTH_DIR_INFO *entry = (const void *)cursor;
            DWORD len = entry->FileNameLength;
            if (!((len == sizeof(wchar_t) && entry->FileName[0] == L'.') ||
                  (len == 2 * sizeof(wchar_t) &&
                   wmemcmp(entry->FileName, L"..", 2) == 0)))
                return 0;
            if (!entry->NextEntryOffset) break;
            cursor += entry->NextEntryOffset;
        }
    }
    return GetLastError() == ERROR_NO_MORE_FILES;
}

static HANDLE sdl_random_dir_create(char *path, size_t cap,
                                    BY_HANDLE_FILE_INFORMATION *identity)
{
    static unsigned long long counter;
    char base[512];
    const char *parent = getenv("LOCALAPPDATA");
    if (!parent || !*parent) return INVALID_HANDLE_VALUE;

    int n = snprintf(base, sizeof(base), "%s/realmrun", parent);
    if (n < 0 || (size_t)n >= sizeof(base)) return INVALID_HANDLE_VALUE;
    if (!CreateDirectoryA(base, NULL) && GetLastError() != ERROR_ALREADY_EXISTS)
        return INVALID_HANDLE_VALUE;
    DWORD attrs = GetFileAttributesA(base);
    if (attrs == INVALID_FILE_ATTRIBUTES || !(attrs & FILE_ATTRIBUTE_DIRECTORY) ||
        (attrs & FILE_ATTRIBUTE_REPARSE_POINT))
        return INVALID_HANDLE_VALUE;

    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    unsigned long pid = (unsigned long)GetCurrentProcessId();
    for (unsigned attempt = 0; attempt < 256; attempt++) {
        n = snprintf(path, cap, "%s/realmrun_random_%lu_%08lx%08lx_%llu",
                     base, pid, (unsigned long)now.dwHighDateTime,
                     (unsigned long)now.dwLowDateTime, ++counter);
        if (n < 0 || (size_t)n >= cap) return INVALID_HANDLE_VALUE;
        if (CreateDirectoryA(path, NULL)) {
            /* FILE_SHARE_READ | FILE_SHARE_WRITE permits rr_win_open_directory's FILE_ADD_FILE access, and omitting FILE_SHARE_DELETE pins the directory against rename or replacement. */
            HANDLE dir = CreateFileA(path, FILE_READ_ATTRIBUTES | FILE_LIST_DIRECTORY,
                                     FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                                     FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT,
                                     NULL);
            if (dir == INVALID_HANDLE_VALUE) return INVALID_HANDLE_VALUE;
            BY_HANDLE_FILE_INFORMATION info;
            BOOL have_info = GetFileInformationByHandle(dir, &info);
            int empty = have_info && (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
                        !(info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
                        sdl_random_dir_empty(dir);
            if (empty) {
                *identity = info;
                return dir;
            }
            CloseHandle(dir);
            return INVALID_HANDLE_VALUE;
        }
        if (GetLastError() != ERROR_ALREADY_EXISTS) return INVALID_HANDLE_VALUE;
    }
    return INVALID_HANDLE_VALUE;
}
#endif

#ifdef _WIN32
static void sdl_random_dir_cleanup_win(const char *path,
                                       const BY_HANDLE_FILE_INFORMATION *identity,
                                       int delete_files)
#else
static void sdl_random_dir_cleanup(void)
#endif
{
    static const char *const k_owned[] = {
        "MAP.DAT", "CITY.DAT", "RUIN.DAT", "SITE.DAT", "TERRAIN.DAT",
        "TERRCOL.DAT", "ITEM.DAT", "MISC.DAT", "SIDES.DAT", "SCENARIO.DAT",
        "STRAT_L.BMP", "STRAT_S.BMP", "RANDMAP.TXT",
    };
#ifdef _WIN32
    if (!path[0]) return;
    HANDLE dir = CreateFileA(path, DELETE | FILE_LIST_DIRECTORY | SYNCHRONIZE,
                             FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                             FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (dir == INVALID_HANDLE_VALUE) return;
    if (!sdl_random_dir_matches(dir, identity)) {
        CloseHandle(dir);
        return;
    }
    FILE_DISPOSITION_INFO disposition = { TRUE };
    if (!delete_files) {
        /* Windows only removes an empty directory through this handle. */
        SetFileInformationByHandle(dir, FileDispositionInfo, &disposition, sizeof(disposition));
        CloseHandle(dir);
        return;
    }
    enum { PATH_CAP = 1200 };
    const DWORD path_flags = FILE_NAME_NORMALIZED | VOLUME_NAME_DOS;
    wchar_t dir_w[PATH_CAP], entry_path[PATH_CAP], final_path[PATH_CAP];
    DWORD len = GetFinalPathNameByHandleW(dir, dir_w, PATH_CAP, path_flags);
    if (!len || len >= PATH_CAP) {
        CloseHandle(dir);
        return;
    }
    const DWORD skip = FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT;
    /* The matched identity was recorded when the scratch directory was empty. */
    WIN32_FIND_DATAW entry;
    HANDLE listing = INVALID_HANDLE_VALUE;
    if (swprintf(entry_path, PATH_CAP, L"%ls\\*", dir_w) >= 0)
        listing = FindFirstFileW(entry_path, &entry);
    if (listing != INVALID_HANDLE_VALUE) {
        do {
            if (entry.dwFileAttributes & skip) continue;

            char name[MAX_PATH];
            if (!WideCharToMultiByte(CP_UTF8, 0, entry.cFileName, -1,
                                     name, sizeof(name), NULL, NULL))
                continue;
            size_t i = 0;
            while (i < sizeof(k_owned) / sizeof(k_owned[0]) &&
                   strcmp(name, k_owned[i]) != 0)
                i++;
            if (i == sizeof(k_owned) / sizeof(k_owned[0]) ||
                swprintf(entry_path, PATH_CAP, L"%ls\\%ls", dir_w, entry.cFileName) < 0)
                continue;

            HANDLE file = CreateFileW(entry_path, DELETE | FILE_READ_ATTRIBUTES,
                                      FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                                      FILE_FLAG_OPEN_REPARSE_POINT, NULL);
            if (file == INVALID_HANDLE_VALUE) continue;
            BY_HANDLE_FILE_INFORMATION info;
            DWORD final_len = GetFinalPathNameByHandleW(file, final_path, PATH_CAP, path_flags);
            if (GetFileInformationByHandle(file, &info) && !(info.dwFileAttributes & skip) &&
                final_len && final_len < PATH_CAP && wcscmp(final_path, entry_path) == 0) {
                final_len = GetFinalPathNameByHandleW(dir, final_path, PATH_CAP, path_flags);
                if (final_len == len && wcscmp(final_path, dir_w) == 0)
                    SetFileInformationByHandle(file, FileDispositionInfo,
                                               &disposition, sizeof(disposition));
            }
            CloseHandle(file);
        } while (FindNextFileW(listing, &entry));
        FindClose(listing);
    }
    SetFileInformationByHandle(dir, FileDispositionInfo, &disposition, sizeof(disposition));
    CloseHandle(dir);
#else
    if (!s_random_dir[0]) return;
    DIR *d = opendir(s_random_dir);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        const char *name = de->d_name;
        char p[1024];
        if (snprintf(p, sizeof(p), "%s/%s", s_random_dir, name) >=
            (int)sizeof(p))
            continue;
        struct stat st;
        if (lstat(p, &st) != 0 || !S_ISREG(st.st_mode))
            continue; /* only our own regular files are ever removed */
        int owned = 0;
        for (size_t i = 0; i < sizeof(k_owned) / sizeof(k_owned[0]); i++)
            if (strcmp(name, k_owned[i]) == 0) { owned = 1; break; }
        if (!owned && name[0] == '.') {
            /* Legacy atomic-write temps look exactly like ".<known>.tmp-<pid>"
             * with a nonempty all-digit pid — nothing else is touched */
            for (size_t i = 0;
                 !owned && i < sizeof(k_owned) / sizeof(k_owned[0]); i++) {
                size_t kl = strlen(k_owned[i]);
                const char *nm = name + 1;
                if (strncmp(nm, k_owned[i], kl) != 0) continue;
                if (strncmp(nm + kl, ".tmp-", 5) != 0) continue;
                const char *pid = nm + kl + 5;
                if (!*pid) break;
                for (; *pid; pid++)
                    if (*pid < '0' || *pid > '9') break;
                if (!*pid) owned = 1;
            }
        }
        if (owned) {
            remove(p);
        }
    }
    closedir(d);
    rmdir(s_random_dir); /* fails harmlessly while foreign entries remain */
    s_random_dir[0] = '\0';
#endif
}

static int sdl_generate_random_scenario(int map_size, int terrain_mode,
                                        int water_lvl, int city_amt,
                                        int num_sides, uint32_t seed,
                                        char *out_dir, size_t out_cap)
{
    static const struct { unsigned w, h; } k_sizes[3] = {
        { 50, 50 }, { 85, 80 }, { 112, 100 }
    };
    static const unsigned k_water[3] = { 15, 30, 50 };
    static const unsigned k_cities[3] = { 15, 25, 35 };

#ifdef _WIN32
    char fresh[sizeof(s_random_dir)];
    BY_HANDLE_FILE_INFORMATION identity;
    HANDLE pin = sdl_random_dir_create(fresh, sizeof(fresh), &identity);
    if (pin == INVALID_HANDLE_VALUE) return 0;
    const char *destination = fresh;
#else
    /* A newly created directory is reused across generations. The generator
     * itself validates the pinned directory (empty or a proven previous
     * generation via the RANDMAP.TXT marker) and atomically replaces its own
     * files, so foreign entries fail the generation instead of being
     * deleted, and regeneration never truncates anything. */
    if (!s_random_dir[0]) {
        /* Stage the path locally and cache it only once creation succeeds:
         * a failed creation (disk full) must not leave a dead path cached. */
        char fresh[512];
        const char *tmp = getenv("TMPDIR");
        if (!tmp || !*tmp) tmp = "/tmp";
        if (snprintf(fresh, sizeof(fresh), "%s/realmrun_random_XXXXXX", tmp) >=
            (int)sizeof(fresh))
            return 0;
        if (!mkdtemp(fresh)) return 0;
        strcpy(s_random_dir, fresh);
    } else {
        struct stat st;
        if (lstat(s_random_dir, &st) != 0 || !S_ISDIR(st.st_mode)) return 0;
    }
    const char *destination = s_random_dir;
#endif

    realmrun_randmap_opts opts;
    memset(&opts, 0, sizeof(opts));
    unsigned sz = (unsigned)map_size % 3u;
    opts.width = k_sizes[sz].w;
    opts.height = k_sizes[sz].h;
    opts.landform = terrain_mode & 3;
    opts.water_pct = k_water[(unsigned)water_lvl % 3u];
    opts.cities = k_cities[(unsigned)city_amt % 3u];
    opts.sides = (num_sides < 2) ? 2 : ((num_sides > 7) ? 7 : num_sides);
    opts.seed = seed;
    realmrun_err result = realmrun_randmap_generate(&opts, destination);
#ifdef _WIN32
    CloseHandle(pin);
#endif
    if (result != REALMRUN_OK) {
#ifdef _WIN32
        sdl_random_dir_cleanup_win(fresh, &identity, 0);
#else
        /* Remove only our own files (a validation-rejected directory keeps
         * foreign entries untouched) and drop the cached destination: a
         * partial generation is un-retryable (no RANDMAP.TXT completion
         * marker) and must not leak one directory per failed attempt. */
        sdl_random_dir_cleanup();
#endif
        return 0;
    }
#ifdef _WIN32
    sdl_random_dir_cleanup_win(s_random_dir, &s_random_dir_identity, 1);
    strcpy(s_random_dir, fresh);
    s_random_dir_identity = identity;
#endif
    snprintf(out_dir, out_cap, "%s", s_random_dir);
    return 1;
}

enum {
    MM_SCREEN_HOME     = 0,
    MM_SCREEN_SCENARIO = 1,
    MM_SCREEN_CAMPAIGN = 2,
    MM_SCREEN_RANDOM   = 3,
    MM_SCREEN_LOAD     = 4,
    MM_SCREEN_CREDITS  = 5,
    MM_SCREEN_OPTIONS  = 6,
    MM_SCREEN_NET      = 7
};

static char g_sdl_net_host_buf[128] = "127.0.0.1";

static int sdl_has_suffix_ci(const char *s, const char *suf)
{
    if (!s || !suf) return 0;
    size_t ls = strlen(s), lf = strlen(suf);
    return ls >= lf && strcasecmp(s + ls - lf, suf) == 0;
}

static int sdl_export_pbem_session(const char *path, const char *pass,
                                   const realmrun_frontend_session *fs,
                                   const char *scn_dir)
{
    if (!path || !*path || !fs || !fs->opened) return 0;
    uint8_t *blob = NULL;
    size_t blen = 0;
    if (realmrun_frontend_session_save_blob(fs, &blob, &blen) != REALMRUN_OK)
        return 0;
    realmrun_pbem_meta pm;
    memset(&pm, 0, sizeof(pm));
    pm.turn = (uint16_t)fs->session.game.turn;
    pm.next_side = (uint8_t)fs->session.game.current;
    pm.side_count = (uint8_t)fs->session.game.side_count;
    if (scn_dir && *scn_dir) {
        const char *base = strrchr(scn_dir, '/');
        snprintf(pm.scenario, sizeof(pm.scenario), "%.63s", base ? base + 1 : scn_dir);
    }
    snprintf(pm.player_name, sizeof(pm.player_name), "Side %d", (int)pm.next_side);
    realmrun_err e = realmrun_pbem_write_file(path, &pm, pass, blob, blen);
    free(blob);
    return e == REALMRUN_OK;
}

/* ---------- Clean-room Scenario / Map Editor GUI (Phase 5) ---------- */
enum {
    ED_TOOL_ROAD  = 8,
    ED_TOOL_CITY  = 9,
    ED_TOOL_RUIN  = 10,
    ED_TOOL_SITE  = 11,
    ED_TOOL_ERASE = 12,
    ED_TOOL_GRID  = 13
};

#define ED_MAP_X   8
#define ED_MAP_Y   26
#define ED_TILE    16
#define ED_VIEW_W  26
#define ED_VIEW_H  25

static void sdl_ed_init_palette(uint8_t pal[768])
{
    static const uint8_t k_base[24][3] = {
        { 10, 14, 28 },   /* 0: deep bg navy */
        { 20, 28, 52 },   /* 1: panel dark navy */
        { 36, 48, 82 },   /* 2: rail highlight */
        { 16, 14, 12 },   /* 3: dark shadow */
        { 240, 200, 72 }, /* 4: gold */
        { 255, 245, 180 },/* 5: hi cream */
        { 195, 205, 225 },/* 6: silver */
        { 28, 22, 16 },   /* 7: ink dark */
        /* Terrains 8..15 */
        { 78, 136, 52 },  /* 8: plains */
        { 32, 86, 36 },   /* 9: forest */
        { 148, 122, 68 }, /* 10: hills */
        { 118, 114, 120 },/* 11: mountain */
        { 58, 92, 70 },   /* 12: swamp */
        { 206, 174, 108 },/* 13: desert */
        { 34, 82, 162 },  /* 14: water */
        { 102, 158, 204 },/* 15: shore */
        /* Road + darker accents 16..23 */
        { 164, 134, 92 }, /* 16: road */
        { 58, 108, 38 },  /* 17: plains shade */
        { 20, 62, 24 },   /* 18: forest shade */
        { 90, 86, 94 },   /* 19: mount ridge */
        { 22, 56, 126 },  /* 20: water deep */
        { 190, 56, 56 },  /* 21: error / ruin red */
        { 90, 200, 115 }, /* 22: ok green */
        { 246, 220, 88 }  /* 23: site gold */
    };
    static const uint8_t k_sides[8][3] = {
        { 165, 170, 180 }, /* 0 neutral grey */
        { 248, 248, 248 }, /* 1 white */
        { 246, 212, 56 },  /* 2 yellow */
        { 238, 132, 40 },  /* 3 orange */
        { 220, 52, 48 },   /* 4 red */
        { 176, 86, 214 },  /* 5 purple */
        { 64, 132, 232 },  /* 6 blue */
        { 68, 192, 86 }    /* 7 green */
    };
    for (int i = 0; i < 256; i++) {
        pal[i * 3 + 0] = (uint8_t)((i * 37) & 0xFF);
        pal[i * 3 + 1] = (uint8_t)((i * 19) & 0xFF);
        pal[i * 3 + 2] = (uint8_t)((i * 53) & 0xFF);
    }
    for (int i = 0; i < 24; i++) {
        pal[i * 3 + 0] = k_base[i][0];
        pal[i * 3 + 1] = k_base[i][1];
        pal[i * 3 + 2] = k_base[i][2];
    }
    for (int i = 0; i < 8; i++) {
        pal[(24 + i) * 3 + 0] = k_sides[i][0];
        pal[(24 + i) * 3 + 1] = k_sides[i][1];
        pal[(24 + i) * 3 + 2] = k_sides[i][2];
    }
    /* Rich warm parchment/greystone ramp 32..63 so dlg_med / but_med blend cleanly */
    for (int i = 0; i < 32; i++) {
        int v = 40 + i * 6;
        pal[(32 + i) * 3 + 0] = (uint8_t)(v + 12 < 255 ? v + 12 : 255);
        pal[(32 + i) * 3 + 1] = (uint8_t)(v < 255 ? v : 255);
        pal[(32 + i) * 3 + 2] = (uint8_t)(v > 18 ? v - 14 : 4);
    }
}

static void sdl_ed_build_save_dir(const realmrun_editor *ed, const char *initial_dir,
                                  char *out, size_t cap)
{
    if (cap == 0) return;
    char udir[512];
    if (realmrun_editor_user_scenarios_dir(udir, sizeof(udir))) {
        size_t ulen = strlen(udir);
        if (initial_dir && strncmp(initial_dir, udir, ulen) == 0 &&
            initial_dir[ulen] == '/') {
            snprintf(out, cap, "%s", initial_dir);
            return;
        }
        char slug[48];
        size_t sp = 0;
        for (size_t i = 0; ed->title[i] && sp + 1 < sizeof(slug); i++) {
            char c = ed->title[i];
            if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) slug[sp++] = c;
            else if (c >= 'A' && c <= 'Z') slug[sp++] = (char)(c + 32);
            else if (sp > 0 && slug[sp - 1] != '_') slug[sp++] = '_';
        }
        while (sp > 0 && slug[sp - 1] == '_') sp--;
        slug[sp] = '\0';
        size_t used = ulen < cap ? ulen : cap - 1;
        memcpy(out, udir, used);
        out[used] = '\0';
        if (used < cap - 1)
            snprintf(out + used, cap - used, "/%s", slug[0] ? slug : "custom_map");
        return;
    }
    const char *tmpd = getenv("TMPDIR");
    if (!tmpd || !*tmpd) tmpd = "/tmp";
    snprintf(out, cap, "%s/realmrun-editor-map", tmpd);
}

static void sdl_ed_draw_canvas(game_fb *fb, const realmrun_editor *ed,
                               int cam_x, int cam_y, int show_grid,
                               int hover_tx, int hover_ty, int tool, int brush_rad)
{
    sdl_fb_fill(fb, ED_MAP_X, ED_MAP_Y, ED_VIEW_W * ED_TILE, ED_VIEW_H * ED_TILE, 0);
    for (int vy = 0; vy < ED_VIEW_H; vy++) {
        int ty = cam_y + vy;
        if (ty < 0 || (unsigned)ty >= ed->height) continue;
        for (int vx = 0; vx < ED_VIEW_W; vx++) {
            int tx = cam_x + vx;
            if (tx < 0 || (unsigned)tx >= ed->width) continue;
            uint8_t t = ed->terrain[(size_t)ty * ed->width + (size_t)tx] & 7u;
            int px = ED_MAP_X + vx * ED_TILE;
            int py = ED_MAP_Y + vy * ED_TILE;
            sdl_fb_fill(fb, px, py, ED_TILE, ED_TILE, (uint8_t)(8u + t));

            /* Subtle procedural texture detail per terrain class */
            if (t == REALMRUN_ED_FOREST) {
                sdl_fb_fill(fb, px + 3, py + 3, 4, 5, 18);
                sdl_fb_fill(fb, px + 9, py + 7, 5, 6, 18);
            } else if (t == REALMRUN_ED_MOUNT) {
                sdl_fb_fill(fb, px + 4, py + 3, 7, 9, 19);
                sdl_fb_fill(fb, px + 6, py + 2, 3, 3, 6);
            } else if (t == REALMRUN_ED_HILLS) {
                sdl_fb_fill(fb, px + 2, py + 9, 10, 4, 17);
            } else if (t == REALMRUN_ED_WATER) {
                if (((tx + ty) & 1) == 0)
                    sdl_fb_fill(fb, px + 3, py + 6, 8, 2, 20);
            } else if (t == REALMRUN_ED_PLAINS && ((tx * 7 + ty * 13) & 3) == 0) {
                sdl_fb_fill(fb, px + 6, py + 6, 2, 2, 17);
            }

            if (ed->roads[(size_t)ty * ed->width + (size_t)tx]) {
                sdl_fb_fill(fb, px + 5, py + 5, 6, 6, 16);
                if (tx > 0 && ed->roads[(size_t)ty * ed->width + (size_t)(tx - 1)])
                    sdl_fb_fill(fb, px, py + 6, 6, 4, 16);
                if ((unsigned)(tx + 1) < ed->width && ed->roads[(size_t)ty * ed->width + (size_t)(tx + 1)])
                    sdl_fb_fill(fb, px + 10, py + 6, 6, 4, 16);
                if (ty > 0 && ed->roads[(size_t)(ty - 1) * ed->width + (size_t)tx])
                    sdl_fb_fill(fb, px + 6, py, 4, 6, 16);
                if ((unsigned)(ty + 1) < ed->height && ed->roads[(size_t)(ty + 1) * ed->width + (size_t)tx])
                    sdl_fb_fill(fb, px + 6, py + 10, 4, 6, 16);
            }
            if (show_grid) {
                sdl_fb_fill(fb, px, py, ED_TILE, 1, 1);
                sdl_fb_fill(fb, px, py, 1, ED_TILE, 1);
            }
        }
    }

    /* Overlay 2x2 cities, 1x1 ruins & sites inside visible viewport */
    for (int i = 0; i < ed->city_count; i++) {
        const realmrun_editor_city *c = &ed->cities[i];
        int vx = (int)c->x - cam_x, vy = (int)c->y - cam_y;
        if (vx < -1 || vy < -1 || vx >= ED_VIEW_W || vy >= ED_VIEW_H) continue;
        int px = ED_MAP_X + vx * ED_TILE;
        int py = ED_MAP_Y + vy * ED_TILE;
        uint8_t sc = (uint8_t)(24 + (c->owner & 7u));
        sdl_fb_fill(fb, px + 2, py + 2, ED_TILE * 2 - 4, ED_TILE * 2 - 4, 3);
        sdl_fb_fill(fb, px + 4, py + 4, ED_TILE * 2 - 8, ED_TILE * 2 - 8, 6);
        sdl_fb_fill(fb, px + 7, py + 7, ED_TILE * 2 - 14, ED_TILE * 2 - 14, sc);
        sdl_fb_frame(fb, px + 2, py + 2, ED_TILE * 2 - 4, ED_TILE * 2 - 4, 4);
    }
    for (int i = 0; i < ed->ruin_count; i++) {
        int vx = (int)ed->ruins[i].x - cam_x, vy = (int)ed->ruins[i].y - cam_y;
        if (vx < 0 || vy < 0 || vx >= ED_VIEW_W || vy >= ED_VIEW_H) continue;
        int px = ED_MAP_X + vx * ED_TILE, py = ED_MAP_Y + vy * ED_TILE;
        sdl_fb_fill(fb, px + 3, py + 3, 10, 10, 21);
        sdl_fb_frame(fb, px + 3, py + 3, 10, 10, 5);
    }
    for (int i = 0; i < ed->site_count; i++) {
        int vx = (int)ed->sites[i].x - cam_x, vy = (int)ed->sites[i].y - cam_y;
        if (vx < 0 || vy < 0 || vx >= ED_VIEW_W || vy >= ED_VIEW_H) continue;
        int px = ED_MAP_X + vx * ED_TILE, py = ED_MAP_Y + vy * ED_TILE;
        sdl_fb_fill(fb, px + 3, py + 3, 10, 10, 23);
        sdl_fb_frame(fb, px + 3, py + 3, 10, 10, 3);
    }

    /* Brush / footprint hover highlight */
    if (hover_tx >= cam_x && hover_ty >= cam_y &&
        hover_tx < cam_x + ED_VIEW_W && hover_ty < cam_y + ED_VIEW_H) {
        int r0 = (tool <= 7 && brush_rad > 0) ? -1 : 0;
        int r1 = (tool <= 7 && brush_rad > 0) ? 1 : (tool == ED_TOOL_CITY ? 1 : 0);
        int x0 = hover_tx + r0 - cam_x, y0 = hover_ty + r0 - cam_y;
        int w_tiles = r1 - r0 + 1;
        sdl_fb_frame(fb, ED_MAP_X + x0 * ED_TILE, ED_MAP_Y + y0 * ED_TILE,
                     w_tiles * ED_TILE, w_tiles * ED_TILE, 5);
    }
    sdl_fb_frame(fb, ED_MAP_X - 1, ED_MAP_Y - 1,
                 ED_VIEW_W * ED_TILE + 2, ED_VIEW_H * ED_TILE + 2, 4);
}

static void sdl_ed_apply_tool(realmrun_editor *ed, int tool, int brush_rad,
                              int owner_sel, int tx, int ty, int erase_btn,
                              char *status, size_t status_cap,
                              int *status_err, int *dirty_map)
{
    if (tx < 0 || ty < 0 || (unsigned)tx >= ed->width || (unsigned)ty >= ed->height)
        return;
    *status_err = 0;
    if (erase_btn || tool == ED_TOOL_ERASE) {
        if (realmrun_editor_remove_city_at(ed, (unsigned)tx, (unsigned)ty)) {
            snprintf(status, status_cap, "Removed city at (%d,%d)", tx, ty);
        } else if (realmrun_editor_remove_ruin_at(ed, (unsigned)tx, (unsigned)ty)) {
            snprintf(status, status_cap, "Removed ruin at (%d,%d)", tx, ty);
        } else if (realmrun_editor_remove_site_at(ed, (unsigned)tx, (unsigned)ty)) {
            snprintf(status, status_cap, "Removed site at (%d,%d)", tx, ty);
        } else {
            (void)realmrun_editor_toggle_road(ed, (unsigned)tx, (unsigned)ty, 0);
            snprintf(status, status_cap, "Cleared road/feature at (%d,%d)", tx, ty);
        }
        *dirty_map = 1;
        return;
    }
    if (tool >= 0 && tool <= 7) {
        if (realmrun_editor_paint_terrain(ed, (unsigned)tx, (unsigned)ty, brush_rad, (uint8_t)tool) == REALMRUN_OK) {
            snprintf(status, status_cap, "Painted terrain at (%d,%d)", tx, ty);
            *dirty_map = 1;
        }
    } else if (tool == ED_TOOL_ROAD) {
        (void)realmrun_editor_toggle_road(ed, (unsigned)tx, (unsigned)ty, 1);
        snprintf(status, status_cap, "Road placed at (%d,%d)", tx, ty);
        *dirty_map = 1;
    } else if (tool == ED_TOOL_CITY) {
        char cname[17];
        snprintf(cname, sizeof(cname), "City_%u", (unsigned)(ed->city_count + 1) & 0xFFu);
        realmrun_err e = realmrun_editor_place_city(ed, (unsigned)tx, (unsigned)ty,
                                                  (uint8_t)owner_sel, 2, cname);
        if (e == REALMRUN_OK) {
            snprintf(status, status_cap, "Placed city %s (Owner %d)", cname, owner_sel);
            *dirty_map = 1;
        } else {
            snprintf(status, status_cap, "Cannot place 2x2 city at (%d,%d)", tx, ty);
            *status_err = 1;
        }
    } else if (tool == ED_TOOL_RUIN) {
        char rname[17];
        snprintf(rname, sizeof(rname), "Ruin_%u", (unsigned)(ed->ruin_count + 1) & 0xFFu);
        if (realmrun_editor_place_ruin(ed, (unsigned)tx, (unsigned)ty, 0, rname) == REALMRUN_OK) {
            snprintf(status, status_cap, "Placed ruin %s", rname);
            *dirty_map = 1;
        } else {
            snprintf(status, status_cap, "Cannot place ruin at (%d,%d)", tx, ty);
            *status_err = 1;
        }
    } else if (tool == ED_TOOL_SITE) {
        char sname[17];
        snprintf(sname, sizeof(sname), "Shrine_%u", (unsigned)(ed->site_count + 1) & 0xFFu);
        if (realmrun_editor_place_site(ed, (unsigned)tx, (unsigned)ty, 0, sname) == REALMRUN_OK) {
            snprintf(status, status_cap, "Placed site %s", sname);
            *dirty_map = 1;
        } else {
            snprintf(status, status_cap, "Cannot place site at (%d,%d)", tx, ty);
            *status_err = 1;
        }
    }
}

static int sdl_ed_try_save(const realmrun_editor *ed, const char *initial_dir,
                           const char *blocked_prefix, char *out_dir,
                           size_t out_cap, char *status, size_t status_cap,
                           int *status_err, int *dirty_map)
{
    char sdir[512], vmsg[96];
    sdl_ed_build_save_dir(ed, initial_dir, sdir, sizeof(sdir));
    if (realmrun_editor_validate(ed, vmsg, sizeof(vmsg)) != REALMRUN_OK) {
        *status_err = 1;
        snprintf(status, status_cap, "%s: %.90s", blocked_prefix, vmsg);
        return 0;
    }
    if (realmrun_editor_save(ed, sdir) == REALMRUN_OK) {
        *status_err = 0;
        if (dirty_map) *dirty_map = 0;
        snprintf(status, status_cap, "Saved -> %.90s", sdir);
        if (out_dir && out_cap)
            snprintf(out_dir, out_cap, "%s", sdir);
        return 1;
    }
    *status_err = 1;
    snprintf(status, status_cap, "Save failed -> %.90s", sdir);
    return 0;
}

static int sdl_editor_phase(sdl_surface *s, const realmrun_sdl_loop_opts *opts,
                            const char *initial_dir,
                            char *out_play_dir, size_t out_play_cap,
                            int *out_quit)
{
    if (out_quit) *out_quit = 0;
    if (out_play_dir && out_play_cap) out_play_dir[0] = '\0';

    realmrun_vfs *dvfs = NULL;
    realmrun_pcx but_med;
    memset(&but_med, 0, sizeof(but_med));
    if (opts->setup_data_dir && *opts->setup_data_dir &&
        realmrun_vfs_open(&dvfs, opts->setup_data_dir, NULL, NULL) == REALMRUN_OK) {
        sdl_load_pcx(dvfs, "sets/fantasy/but_med.pcx", "picts/but_med.pcx", &but_med);
        if (!g_menu_cursors_art.pixels)
            sdl_load_pcx(dvfs, "picts/cursors.pcx", "sets/fantasy/cursors.pcx", &g_menu_cursors_art);
    }

    realmrun_editor ed;
    memset(&ed, 0, sizeof(ed));
    char status_msg[128];
    int status_err = 0;
    if (initial_dir && *initial_dir && realmrun_editor_load(&ed, initial_dir) == REALMRUN_OK) {
        snprintf(status_msg, sizeof(status_msg), "Loaded: %.60s (%ux%u)", ed.title, ed.width, ed.height);
    } else {
        (void)realmrun_editor_new(&ed, 48, 48, "Custom Scenario");
        snprintf(status_msg, sizeof(status_msg), "New 48x48 map (arrows/WASD scroll, click paint)");
    }

    sdl_ed_init_palette(s->fb->palette);

    int tool = REALMRUN_ED_PLAINS;
    int brush_rad = 0;
    int owner_sel = 1;
    int show_grid = 1;
    int dirty_map = 0;
    int cam_x = 0, cam_y = 0;
    int hover_tx = -1, hover_ty = -1;
    int painting = 0;
    int dirty = 1;
    int running = 1;
    int test_play = 0;

    static const char *const k_tool_names[14] = {
        "Plains", "Forest", "Hills", "Mount", "Swamp", "Desert", "Water", "Shore",
        "Road", "City 2x2", "Ruin", "Site", "Erase", "Grid"
    };

    while (running) {
        int max_cx = (int)ed.width - ED_VIEW_W;
        int max_cy = (int)ed.height - ED_VIEW_H;
        if (max_cx < 0) max_cx = 0;
        if (max_cy < 0) max_cy = 0;
        if (cam_x < 0) cam_x = 0;
        if (cam_y < 0) cam_y = 0;
        if (cam_x > max_cx) cam_x = max_cx;
        if (cam_y > max_cy) cam_y = max_cy;
        if (owner_sel > ed.side_count) owner_sel = 0;

        if (dirty) {
            dirty = 0;
            sdl_fb_fill(s->fb, 0, 0, s->fb->w, s->fb->h, 0);

            char hdr[96];
            snprintf(hdr, sizeof(hdr), "MAP EDITOR: %.26s%s  (%ux%u)  POS:%d,%d",
                     ed.title, dirty_map ? "*" : "", ed.width, ed.height,
                     hover_tx >= 0 ? hover_tx : cam_x, hover_ty >= 0 ? hover_ty : cam_y);
            sdl_text_shadow(s->fb, 10, 8, hdr, 5, 3);

            sdl_ed_draw_canvas(s->fb, &ed, cam_x, cam_y, show_grid,
                               hover_tx, hover_ty, tool, brush_rad);

            /* Right tool rail */
            sdl_fb_fill(s->fb, 432, 26, 200, 400, 1);
            sdl_fb_frame(s->fb, 432, 26, 200, 400, 4);

            /* Live proportional minimap (438, 32, max 188x88) */
            int mm_w = 188, mm_h = 88;
            sdl_fb_frame(s->fb, 437, 31, mm_w + 2, mm_h + 2, 6);
            for (int my = 0; my < mm_h && (32 + my) < s->fb->h; my++) {
                unsigned ty = (unsigned)my * ed.height / (unsigned)mm_h;
                if (ty >= ed.height) ty = ed.height - 1;
                for (int mx = 0; mx < mm_w && (438 + mx) < s->fb->w; mx++) {
                    unsigned tx = (unsigned)mx * ed.width / (unsigned)mm_w;
                    if (tx >= ed.width) tx = ed.width - 1;
                    uint8_t tc = (uint8_t)(8u + (ed.terrain[(size_t)ty * ed.width + tx] & 7u));
                    s->fb->pixels[(size_t)(32 + my) * s->fb->w + (size_t)(438 + mx)] = tc;
                }
            }
            for (int i = 0; i < ed.city_count; i++) {
                int cxp = 438 + (int)((unsigned)ed.cities[i].x * (unsigned)mm_w / ed.width);
                int cyp = 32 + (int)((unsigned)ed.cities[i].y * (unsigned)mm_h / ed.height);
                sdl_fb_fill(s->fb, cxp, cyp, 3, 3, (uint8_t)(24 + (ed.cities[i].owner & 7u)));
            }
            int vx0 = 438 + (int)((unsigned)cam_x * (unsigned)mm_w / ed.width);
            int vy0 = 32 + (int)((unsigned)cam_y * (unsigned)mm_h / ed.height);
            int vbw = (int)((unsigned)ED_VIEW_W * (unsigned)mm_w / ed.width);
            int vbh = (int)((unsigned)ED_VIEW_H * (unsigned)mm_h / ed.height);
            if (vbw > mm_w) vbw = mm_w;
            if (vbh > mm_h) vbh = mm_h;
            sdl_fb_frame(s->fb, vx0, vy0, vbw, vbh, 5);

            /* 14 tool buttons (2 cols x 7 rows) */
            for (int t = 0; t < 14; t++) {
                int col = t & 1, row = t >> 1;
                int bx = 438 + col * 96, by = 128 + row * 24;
                int sel = (t == tool) || (t == ED_TOOL_GRID && show_grid);
                sdl_fb_fill(s->fb, bx, by, 92, 20, sel ? 2 : 0);
                sdl_fb_frame(s->fb, bx, by, 92, 20, sel ? 4 : 6);
                if (t < 8)
                    sdl_fb_fill(s->fb, bx + 4, by + 5, 10, 10, (uint8_t)(8 + t));
                sdl_text_shadow(s->fb, bx + (t < 8 ? 18 : 8), by + 6,
                                k_tool_names[t], sel ? 5 : 6, 3);
            }

            /* Modifiers & map size */
            char mline[48];
            sdl_fb_fill(s->fb, 438, 300, 188, 20, 0); sdl_fb_frame(s->fb, 438, 300, 188, 20, 6);
            snprintf(mline, sizeof(mline), "Brush: %s", brush_rad ? "3x3 Stamp" : "1x1 Tile");
            sdl_text_shadow(s->fb, 446, 306, mline, 5, 3);

            sdl_fb_fill(s->fb, 438, 323, 188, 20, 0); sdl_fb_frame(s->fb, 438, 323, 188, 20, 6);
            sdl_fb_fill(s->fb, 444, 328, 10, 10, (uint8_t)(24 + (owner_sel & 7)));
            snprintf(mline, sizeof(mline), "Owner: %s",
                     owner_sel == 0 ? "Neutral" : ed.side_names[owner_sel]);
            sdl_text_shadow(s->fb, 458, 329, mline, 5, 3);

            sdl_fb_fill(s->fb, 438, 346, 188, 20, 0); sdl_fb_frame(s->fb, 438, 346, 188, 20, 6);
            snprintf(mline, sizeof(mline), "Active Sides: %d  (2..7)", ed.side_count);
            sdl_text_shadow(s->fb, 446, 352, mline, 4, 3);

            sdl_fb_fill(s->fb, 438, 369, 188, 20, 0); sdl_fb_frame(s->fb, 438, 369, 188, 20, 6);
            sdl_text_shadow(s->fb, 446, 375, "New:  32   |   48   |   64", 6, 3);

            snprintf(mline, sizeof(mline), "Cities:%d Ruins:%d Sites:%d",
                     ed.city_count, ed.ruin_count, ed.site_count);
            sdl_text_shadow(s->fb, 438, 398, mline, 6, 3);

            /* Status bar */
            sdl_fb_fill(s->fb, 8, 428, 624, 12, 1);
            sdl_text_shadow(s->fb, 12, 430, status_msg, status_err ? 21 : 22, 3);

            /* Bottom buttons */
            sdl_draw_scroll_btn(s->fb, &but_med, 10,  443, "Validate",  0, 7, 5, 3);
            sdl_draw_scroll_btn(s->fb, &but_med, 162, 443, "Save (F5)", 0, 7, 5, 3);
            sdl_draw_scroll_btn(s->fb, &but_med, 314, 443, "Test Play", 1, 7, 5, 3);
            sdl_draw_scroll_btn(s->fb, &but_med, 492, 443, "Back",      0, 7, 5, 3);

            if (g_cursor_visible && g_menu_cursors_art.pixels)
                sdl_blit_cursor_pcx(s->fb, &g_menu_cursors_art, g_cursor_x, g_cursor_y, 0, 0, 0, 0);
            setup_present(s);
        }

        SDL_Event ev;
        if (!SDL_WaitEventTimeout(&ev, 16))
            continue;
        do {
            if (ev.type == SDL_QUIT) {
                if (out_quit) *out_quit = 1;
                running = 0;
                break;
            }
            if (ev.type == SDL_WINDOWEVENT &&
                (ev.window.event == SDL_WINDOWEVENT_EXPOSED ||
                 ev.window.event == SDL_WINDOWEVENT_SIZE_CHANGED)) {
                dirty = 1;
            } else if (ev.type == SDL_MOUSEBUTTONUP) {
                painting = 0;
            } else if (ev.type == SDL_MOUSEMOTION) {
                int gx = -1, gy = -1;
                sdl_win_to_game(s->win, s->ren, s->fb->w, s->fb->h,
                                ev.motion.x, ev.motion.y, &gx, &gy);
                if (gx >= 0 && gy >= 0) {
                    g_cursor_x = gx; g_cursor_y = gy;
                    g_cursor_visible = 1;
                    if (gx >= ED_MAP_X && gx < ED_MAP_X + ED_VIEW_W * ED_TILE &&
                        gy >= ED_MAP_Y && gy < ED_MAP_Y + ED_VIEW_H * ED_TILE) {
                        hover_tx = cam_x + (gx - ED_MAP_X) / ED_TILE;
                        hover_ty = cam_y + (gy - ED_MAP_Y) / ED_TILE;
                        if (painting && (tool <= 8 || tool == ED_TOOL_ERASE))
                            sdl_ed_apply_tool(&ed, tool, brush_rad, owner_sel, hover_tx, hover_ty,
                                              painting == 2, status_msg, sizeof(status_msg),
                                              &status_err, &dirty_map);
                    } else {
                        hover_tx = -1; hover_ty = -1;
                    }
                    dirty = 1;
                }
            } else if (ev.type == SDL_MOUSEBUTTONDOWN) {
                int gx = -1, gy = -1;
                sdl_win_to_game(s->win, s->ren, s->fb->w, s->fb->h,
                                ev.button.x, ev.button.y, &gx, &gy);
                g_cursor_x = gx; g_cursor_y = gy; g_cursor_visible = 1;
                dirty = 1;
                if (gx >= ED_MAP_X && gx < ED_MAP_X + ED_VIEW_W * ED_TILE &&
                    gy >= ED_MAP_Y && gy < ED_MAP_Y + ED_VIEW_H * ED_TILE) {
                    int tx = cam_x + (gx - ED_MAP_X) / ED_TILE;
                    int ty = cam_y + (gy - ED_MAP_Y) / ED_TILE;
                    painting = (ev.button.button == SDL_BUTTON_RIGHT) ? 2 : 1;
                    sdl_ed_apply_tool(&ed, tool, brush_rad, owner_sel, tx, ty,
                                      ev.button.button == SDL_BUTTON_RIGHT,
                                      status_msg, sizeof(status_msg), &status_err, &dirty_map);
                } else if (gx >= 438 && gx < 626 && gy >= 32 && gy < 120) {
                    int mtx = (int)((unsigned)(gx - 438) * ed.width / 188u);
                    int mty = (int)((unsigned)(gy - 32) * ed.height / 88u);
                    cam_x = mtx - ED_VIEW_W / 2;
                    cam_y = mty - ED_VIEW_H / 2;
                } else if (gx >= 438 && gx < 626 && gy >= 128 && gy < 296) {
                    int col = (gx - 438) / 96;
                    int row = (gy - 128) / 24;
                    int idx = row * 2 + col;
                    if (col >= 0 && col < 2 && row >= 0 && row < 7) {
                        if (idx == ED_TOOL_GRID) show_grid ^= 1;
                        else tool = idx;
                    }
                } else if (gx >= 438 && gx < 626 && gy >= 300 && gy < 320) {
                    brush_rad = brush_rad ? 0 : 1;
                } else if (gx >= 438 && gx < 626 && gy >= 323 && gy < 343) {
                    owner_sel = (owner_sel + 1) % (ed.side_count + 1);
                } else if (gx >= 438 && gx < 626 && gy >= 346 && gy < 366) {
                    ed.side_count = (ed.side_count >= 7) ? 2 : (ed.side_count + 1);
                    if (owner_sel > ed.side_count) owner_sel = ed.side_count;
                    for (int ci = 0; ci < ed.city_count; ci++) {
                        if (ed.cities[ci].owner > (uint8_t)ed.side_count)
                            ed.cities[ci].owner = 0u;
                    }
                    dirty_map = 1;
                } else if (gx >= 438 && gx < 626 && gy >= 369 && gy < 389) {
                    unsigned nw = (gx < 500) ? 32u : ((gx < 562) ? 48u : 64u);
                    realmrun_editor_free(&ed);
                    (void)realmrun_editor_new(&ed, nw, nw, "Custom Scenario");
                    cam_x = 0; cam_y = 0; dirty_map = 0; status_err = 0;
                    snprintf(status_msg, sizeof(status_msg), "Reset to %ux%u template", nw, nw);
                } else if (gy >= 443 && gy < 476) {
                    if (gx >= 10 && gx < 148) {
                        char vmsg[96];
                        if (realmrun_editor_validate(&ed, vmsg, sizeof(vmsg)) == REALMRUN_OK) {
                            status_err = 0;
                            snprintf(status_msg, sizeof(status_msg), "Validation OK (%d cities, %d sides)",
                                     ed.city_count, ed.side_count);
                        } else {
                            status_err = 1;
                            snprintf(status_msg, sizeof(status_msg), "Invalid: %.90s", vmsg);
                        }
                    } else if (gx >= 162 && gx < 300) {
                        (void)sdl_ed_try_save(&ed, initial_dir, "Save blocked", NULL, 0,
                                              status_msg, sizeof(status_msg), &status_err, &dirty_map);
                    } else if (gx >= 314 && gx < 452) {
                        if (sdl_ed_try_save(&ed, initial_dir, "Cannot play",
                                            out_play_dir, out_play_cap,
                                            status_msg, sizeof(status_msg), &status_err, &dirty_map)) {
                            test_play = 1; running = 0;
                        }
                    } else if (gx >= 492 && gx < 630) {
                        running = 0;
                    }
                }
            } else if (ev.type == SDL_KEYDOWN) {
                SDL_Keycode k = ev.key.keysym.sym;
                dirty = 1;
                if (k == SDLK_ESCAPE) running = 0;
                else if (k == SDLK_UP || k == SDLK_w) cam_y -= 2;
                else if (k == SDLK_DOWN || k == SDLK_s) cam_y += 2;
                else if (k == SDLK_LEFT || k == SDLK_a) cam_x -= 2;
                else if (k == SDLK_RIGHT || k == SDLK_d) cam_x += 2;
                else if (k == SDLK_g) show_grid ^= 1;
                else if (k == SDLK_b) brush_rad ^= 1;
                else if (k == SDLK_F5) {
                    (void)sdl_ed_try_save(&ed, initial_dir, "Save blocked", NULL, 0,
                                          status_msg, sizeof(status_msg), &status_err, &dirty_map);
                }
            }
        } while (running && SDL_PollEvent(&ev));
    }

    realmrun_editor_free(&ed);
    realmrun_pcx_free(&but_med);
    if (dvfs) realmrun_vfs_close(dvfs);
    return test_play;
}

/* Exact DATA/War3.RES coordinates for the 7 Startup.pcx Main Menu buttons: */
static const struct {
    int x, y, w, h;
    const char *label;
} k_mm_home_btns[7] = {
    { 214, 123, 230, 46, "NEW CAMPAIGN"  },
    { 221, 168, 221, 34, "NEW SCENARIO"  },
    { 230, 203, 202, 36, "RANDOM MAP"    },
    { 249, 241, 165, 37, "LOAD GAME"     },
    { 259, 279, 133, 40, "PLAY TUTORIAL" },
    { 266, 319, 116, 44, "VIEW CREDITS"  },
    { 255, 362, 149, 61, "QUIT GAME"     }
};

typedef struct {
    const char *label;
    int *value;
    int choice_count;
    const char *const *choices;
} sdl_mm_option;

static const char *const k_mm_opt_tabs[] = {
    "1. Audio & Gameplay", "2. Display & Controls"
};
static const int k_mm_opt_rows[] = {9, 12};
static const char *const k_mm_opt_speed[] = {"Slow", "Normal", "Fast", "Instant"};
static const char *const k_mm_opt_ai[] = {"1x", "2x", "4x", "Instant"};
static const char *const k_mm_opt_combat[] = {"Full Arena", "Fast", "Summary"};
static const char *const k_mm_opt_autosave[] = {"Off", "Every Turn", "Every 5 Turns"};
static const char *const k_mm_opt_scale[] = {"Fit 4:3", "Integer", "Borderless"};
static const char *const k_mm_opt_rules[] = {"Default.rul", "Frontier.rul"};

static const sdl_mm_option k_mm_options[2][12] = {
    {
        {"Master Volume", &g_active_options.master_vol, 0, NULL},
        {"SFX Volume", &g_active_options.sfx_vol, 0, NULL},
        {"Music Volume", &g_active_options.music_vol, 0, NULL},
        {"Game Speed", &g_active_options.game_speed, REALMRUN_SPEED_COUNT, k_mm_opt_speed},
        {"AI Turn Speed", &g_active_options.ai_speed, REALMRUN_AI_SPEED_COUNT, k_mm_opt_ai},
        {"Combat Display", &g_active_options.combat_mode, REALMRUN_COMBAT_MODE_COUNT, k_mm_opt_combat},
        {"Auto-Save", &g_active_options.autosave, REALMRUN_AUTOSAVE_COUNT, k_mm_opt_autosave},
        {"W3CP Core Fixes", &g_active_options.w3cp_core, 2, NULL},
        {"W3CP Balance Tweaks", &g_active_options.w3cp_tweaks, 2, NULL}
    }, {
        {"Display Scaling", &g_active_options.scale_mode, REALMRUN_SCALE_COUNT, k_mm_opt_scale},
        {"Display Filter", &g_active_options.display_mode, REALMRUN_DISPLAY_COUNT, NULL},
        {"CRT Scanlines", &g_active_options.crt_scanlines, 2, NULL},
        {"Side Panels", &g_active_options.side_panels, 2, NULL},
        {"Tactical Tile Grid", &g_active_options.show_grid, 2, NULL},
        {"Move Path Arrows", &g_active_options.show_arrows, 2, NULL},
        {"Edge Map Scroll", &g_active_options.edge_scroll, 2, NULL},
        {"Mute Unfocused", &g_active_options.mute_unfocused, 2, NULL},
        {"End-Turn Confirm", &g_active_options.end_turn_confirm, 2, NULL},
        {"Hover Tooltips", &g_active_options.hover_tooltips, 2, NULL},
        {"Ruleset Profile", &g_active_options.ruleset_profile, REALMRUN_RULESET_COUNT, k_mm_opt_rules},
        {"Change Data Folder on Restart", NULL, 0, NULL}
    }
};

enum {
    MM_OPT_TAB_Y = 94,
    MM_OPT_ROW_Y = 117,
    MM_OPT_ROW_H = 18,
    MM_OPT_VALUE_X = 305,
    MM_OPT_SLIDER_W = 150
};

static int sdl_mm_request_data_folder(void)
{
    char path[1024];
    if (!realmrun_options_default_path(path, sizeof(path)))
        return 0;
    char *filename = strrchr(path, '/');
    if (!filename)
        return 0;
    filename++;
    const char marker[] = "choose_data_next";
    if ((size_t)(filename - path) + sizeof(marker) > sizeof(path))
        return 0;
    memcpy(filename, marker, sizeof(marker));
    FILE *f = fopen(path, "wb");
    if (!f)
        return 0;
    int written = fputs("1\n", f) >= 0;
    return fclose(f) == 0 && written;
}

static void sdl_mm_change_option(realmrun_sdl_loop_opts *opts,
                                 const sdl_mm_option *row, int direction,
                                 int click_x, char *notice, size_t notice_size)
{
    if (!row->value) {
        /* Saving creates the config directory on a fresh install. */
        sdl_save_options_if_changed();
        snprintf(notice, notice_size, "%s", sdl_mm_request_data_folder()
                 ? "Data folder prompt scheduled for next launch"
                 : "Could not schedule data folder prompt");
        return;
    }
    if (row->choice_count) {
        *row->value = (*row->value + direction + row->choice_count) % row->choice_count;
        if (row->value == &g_active_options.display_mode)
            realmrun_options_apply_display_mode(&g_active_options);
    } else if (click_x >= MM_OPT_VALUE_X - 5 &&
               click_x <= MM_OPT_VALUE_X + MM_OPT_SLIDER_W + 5) {
        int pct = ((click_x - MM_OPT_VALUE_X) * 100 + MM_OPT_SLIDER_W / 2) / MM_OPT_SLIDER_W;
        *row->value = ((pct + 5) / 10) * 10;
    } else if (click_x >= 0) {
        *row->value = (*row->value + 10) % 110;
    } else {
        *row->value += direction * 10;
    }
    sdl_sync_live_options(opts, NULL, 1);
}

static int sdl_main_menu_phase(sdl_surface *s, realmrun_sdl_loop_opts *opts,
                               realmrun_frontend_session *fs,
                               realmrun_seats *seats, int *out_started,
                               char *out_scn_dir, size_t out_scn_cap)
{
    *out_started = 0;
    sdl_phase("menu", NULL);
    if (!opts->setup_data_dir || !*opts->setup_data_dir)
        return 0;

    realmrun_vfs *dvfs = NULL;
    if (realmrun_vfs_open(&dvfs, opts->setup_data_dir, NULL, NULL) != REALMRUN_OK)
        return 0;

    realmrun_pcx startup_art, dlg_med, scr_pln, but_med, butt_std, camp_preview;
    memset(&camp_preview, 0, sizeof(camp_preview));
    sdl_load_pcx(dvfs, "picts/startup.pcx", "sets/fantasy/startup.pcx", &startup_art);
    sdl_load_pcx(dvfs, "sets/fantasy/dlg_med.pcx", "picts/dlg_med.pcx", &dlg_med);
    sdl_load_pcx(dvfs, "sets/fantasy/scr_pln.pcx", "picts/scr_pln.pcx", &scr_pln);
    sdl_load_pcx(dvfs, "sets/fantasy/but_med.pcx", "picts/but_med.pcx", &but_med);
    sdl_load_pcx(dvfs, "sets/fantasy/butt_std.pcx", "picts/butt_std.pcx", &butt_std);
    if (!g_menu_cursors_art.pixels)
        sdl_load_pcx(dvfs, "picts/cursors.pcx", "sets/fantasy/cursors.pcx", &g_menu_cursors_art);

    sdl_scn_entry *scns = calloc(128, sizeof(*scns));
    sdl_camp_entry *camps = calloc(32, sizeof(*camps));
    int nscns = scns ? sdl_scan_scenarios(opts->setup_data_dir, scns, 128) : 0;
    int ncamps = camps ? sdl_scan_campaigns(opts->setup_data_dir, camps, 32) : 0;

    int screen = MM_SCREEN_HOME;
    int hover_btn = 1; /* Default highlight on NEW SCENARIO */
    int sel_scn = 0;
    int scroll_scn = 0;
    int sel_camp = 0;
    int loaded_camp_pcx = -1;
    int opt_row = 0;
    int mm_opt_page = 0;
    char mm_opt_notice[80] = {0};
    int rnd_row = 0;
    int rnd_size = 1;    /* 0=Small, 1=Medium, 2=Large */
    int rnd_terrain = 0; /* 0=Continents, 1=Archipelago, 2=Pangaea, 3=Highlands */
    int rnd_water = 1;   /* 0=Low, 1=Normal, 2=High */
    int rnd_cities = 1;  /* 0=Few, 1=Normal, 2=Many */
    int rnd_sides = 4; /* 2..7 cycler; 8 was silently clamped to 7 at generate time */
    uint32_t rnd_seed = (opts->setup_seed ? opts->setup_seed : 4271u);
    char chosen_scn_dir[512];
    chosen_scn_dir[0] = '\0';
    int net_sel_mode = (opts->net_mode == REALMRUN_NET_CLIENT) ? 1 : 0; /* 0=Host, 1=Join, 2=PBEM */
    int net_row = 0;
    uint16_t net_port = opts->net_port ? opts->net_port : REALMRUN_NET_DEFAULT_PORT;
    if (opts->net_host && opts->net_host != g_sdl_net_host_buf && opts->net_host[0])
        snprintf(g_sdl_net_host_buf, sizeof(g_sdl_net_host_buf), "%s", opts->net_host);
    int net_scn_idx = 0;
    char net_err[96];
    net_err[0] = '\0';
    char load_err[96];
    load_err[0] = '\0';

    sdl_sync_open_controllers();

    /* Direct CLI --pbem-load resolution when --data DIR was supplied without --scenario: */
    if (opts->pbem_load_path && *opts->pbem_load_path && nscns > 0) {
        realmrun_pbem_meta pm;
        uint8_t *pb_buf = NULL;
        size_t pb_len = 0;
        int auth_fail = 0;
        int sc_missing = 0;
        if (realmrun_pbem_read_file(opts->pbem_load_path, opts->pbem_pass,
                                    &pm, &pb_buf, &pb_len, &auth_fail) == REALMRUN_OK) {
            int started = 0;
            char matched_scn[512];
            if (pm.scenario[0]) {
                if (sdl_find_scn_by_tag(opts->setup_data_dir, pm.scenario,
                                        scns, nscns, matched_scn, sizeof(matched_scn))) {
                    realmrun_frontend_opts fopts;
                    memset(seats, 0, sizeof(*seats));
                    realmrun_seats_init(seats, REALMRUN_SIDES_COUNT);
                    memset(&fopts, 0, sizeof(fopts));
                    fopts.scenario_dir = matched_scn;
                    fopts.seats        = seats;
                    fopts.data_dir     = opts->setup_data_dir;
                    fopts.rules_name   = sdl_setup_rules_name(opts, dvfs);
                    if (opts->have_codepatch) fopts.codepatch = &opts->codepatch;
                    if (realmrun_frontend_session_open(fs, &fopts) == REALMRUN_OK) {
                        sdl_reset_side_panels();
                        if (realmrun_frontend_session_load_blob(fs, pb_buf, pb_len) == REALMRUN_OK) {
                            sdl_reset_side_panels();
                            *out_started = 1;
                            started = 1;
                            if (out_scn_dir)
                                snprintf(out_scn_dir, out_scn_cap, "%s", matched_scn);
                        } else {
                            realmrun_frontend_session_close(fs);
                        }
                    }
                } else {
                    sc_missing = 1;
                }
            } else {
                for (int i = 0; i < nscns && !started; i++) {
                    realmrun_frontend_opts fopts;
                    memset(seats, 0, sizeof(*seats));
                    realmrun_seats_init(seats, REALMRUN_SIDES_COUNT);
                    memset(&fopts, 0, sizeof(fopts));
                    fopts.scenario_dir = scns[i].dir_path;
                    fopts.seats        = seats;
                    fopts.data_dir     = opts->setup_data_dir;
                    fopts.rules_name   = sdl_setup_rules_name(opts, dvfs);
                    if (opts->have_codepatch) fopts.codepatch = &opts->codepatch;
                    if (realmrun_frontend_session_open(fs, &fopts) == REALMRUN_OK) {
                        sdl_reset_side_panels();
                        if (realmrun_frontend_session_load_blob(fs, pb_buf, pb_len) == REALMRUN_OK) {
                            sdl_reset_side_panels();
                            *out_started = 1;
                            started = 1;
                            if (out_scn_dir)
                                snprintf(out_scn_dir, out_scn_cap, "%s", scns[i].dir_path);
                        } else {
                            realmrun_frontend_session_close(fs);
                        }
                    }
                }
            }
            free(pb_buf);
            if (started) {
                free(scns);
                free(camps);
                realmrun_pcx_free(&startup_art);
                realmrun_pcx_free(&dlg_med);
                realmrun_pcx_free(&scr_pln);
                realmrun_pcx_free(&but_med);
                realmrun_pcx_free(&butt_std);
                realmrun_pcx_free(&camp_preview);
                realmrun_vfs_close(dvfs);
                return 0;
            }
        }
        snprintf(net_err, sizeof(net_err), "%s",
                 auth_fail ? "Wrong PBEM password"
                           : (sc_missing ? "PBEM scenario not found"
                                         : "Cannot load PBEM turn"));
    }

    /* If --scenario was passed on the CLI, run SetupScr.pcx first; if the user
     * clicks CANCEL there, fall back to the Startup.pcx Main Menu! */
    if (opts->setup_scenario_dir && *opts->setup_scenario_dir) {
        int quit = 0;
        int rc = sdl_setup_phase(s, opts, fs, seats, out_started, &quit);
        if (rc != 0 || *out_started || quit) {
            free(scns);
            free(camps);
            realmrun_pcx_free(&startup_art);
            realmrun_pcx_free(&dlg_med);
            realmrun_pcx_free(&scr_pln);
            realmrun_pcx_free(&but_med);
            realmrun_pcx_free(&butt_std);
            realmrun_pcx_free(&camp_preview);
            realmrun_vfs_close(dvfs);
            return rc;
        }
    }

    int running = 1;
    int dirty = 1;
    int rc = 0;

    realmrun_net_lan_discovery lan_browser;
    realmrun_net_lan_discovery_init(&lan_browser);
    int lan_browser_started = 0;
    enum { LAN_ROWS = 4, LAN_ROW_Y = 249, LAN_ROW_H = 17 };

    while (running) {
        if (screen == MM_SCREEN_NET) {
            if (!lan_browser_started) {
                (void)realmrun_net_lan_discovery_start_browser(&lan_browser, 0);
                lan_browser_started = 1;
            }
            realmrun_net_lan_host previous[LAN_ROWS];
            memcpy(previous, lan_browser.hosts, sizeof(previous));
            int previous_count = lan_browser.host_count;
            realmrun_net_lan_discovery_tick(&lan_browser, SDL_GetTicks());
            if (previous_count != lan_browser.host_count)
                dirty = 1;
            for (int i = 0; !dirty && i < lan_browser.host_count && i < LAN_ROWS; i++) {
                const realmrun_net_lan_host *host = &lan_browser.hosts[i];
                if (host->port != previous[i].port ||
                    host->player_count != previous[i].player_count ||
                    host->max_players != previous[i].max_players ||
                    strcmp(host->host, previous[i].host) != 0 ||
                    strcmp(host->host_name, previous[i].host_name) != 0)
                    dirty = 1;
            }
        }
        if (dirty) {
            dirty = 0;
            const realmrun_pcx *bg = (screen == MM_SCREEN_RANDOM && scr_pln.pixels)
                                         ? &scr_pln : &startup_art;
            if (bg->pixels) {
                memcpy(s->fb->palette, bg->palette, 768);
                size_t copy_w = (size_t)(bg->width < (uint16_t)s->fb->w ? bg->width : s->fb->w);
                size_t copy_h = (size_t)(bg->height < (uint16_t)s->fb->h ? bg->height : s->fb->h);
                for (size_t y = 0; y < copy_h; y++) {
                    memcpy(s->fb->pixels + y * (size_t)s->fb->w,
                           bg->pixels + y * bg->width, copy_w);
                }
                if (screen != MM_SCREEN_HOME && screen != MM_SCREEN_RANDOM &&
                    bg->width >= 640 && bg->height >= 480 &&
                    s->fb->w >= 640 && s->fb->h >= 480) {
                    /* Replace Startup.pcx's narrow central Celtic frame (170..472) with
                     * Scr_Pln.pcx's original unframed castle/sky painting above and below
                     * DLG_MED.PCX so no background frame bleeds around the modal. */
                    if (scr_pln.pixels && scr_pln.width >= 640 && scr_pln.height >= 480) {
                        uint8_t sp_lut[256];
                        for (int ci = 0; ci < 256; ci++) {
                            sp_lut[ci] = sdl_nearest_rgb(s->fb->palette,
                                                         scr_pln.palette[ci * 3 + 0],
                                                         scr_pln.palette[ci * 3 + 1],
                                                         scr_pln.palette[ci * 3 + 2]);
                        }
                        for (int dy = 64; dy < 478; dy++) {
                            if (dy >= 104 && dy < 396)
                                continue;
                            for (int dx = 168; dx < 474; dx++) {
                                uint8_t si = scr_pln.pixels[dy * scr_pln.width + dx];
                                s->fb->pixels[dy * s->fb->w + dx] = sp_lut[si];
                            }
                        }
                    }
                }
            } else {
                fb_placeholder(s->fb);
            }

            uint8_t c_gold   = sdl_nearest_rgb(s->fb->palette, 240, 200, 70);
            uint8_t c_hi     = sdl_nearest_rgb(s->fb->palette, 255, 245, 175);
            uint8_t c_silver = sdl_nearest_rgb(s->fb->palette, 195, 205, 225);
            uint8_t c_sil_hi = sdl_nearest_rgb(s->fb->palette, 240, 245, 255);
            uint8_t c_dark   = sdl_nearest_rgb(s->fb->palette, 25, 20, 15);
            uint8_t c_shadow = sdl_nearest_rgb(s->fb->palette, 8, 10, 18);
            uint8_t c_panel  = sdl_nearest_rgb(s->fb->palette, 14, 24, 44);
            uint8_t c_sel    = sdl_nearest_rgb(s->fb->palette, 45, 75, 125);

            if (screen == MM_SCREEN_HOME) {
                /* Title & 7 clean title-case Uncial menu items matching orig_menu.png */
                sdl_draw_ttf_or_scaled(s->fb, 320, 14, "Darklords Rising", 3,
                                       c_silver, c_sil_hi, c_shadow,
                                       REALMRUN_TEXT_DISPLAY_LG);
                static const char *const k_mm_labels[7] = {
                    "New Campaign", "New Scenario", "Random Map",
                    "Load Game", "Tutorial", "Credits", "Quit"
                };
                for (int i = 0; i < 7; i++) {
                    int focused = (hover_btn == i);
                    int cy = k_mm_home_btns[i].y + (k_mm_home_btns[i].h - 18) / 2;
                    sdl_draw_ttf_or_scaled(s->fb, 320, cy, k_mm_labels[i], 2,
                                           focused ? c_hi : c_gold,
                                           c_hi, c_shadow,
                                           REALMRUN_TEXT_DISPLAY_MD);
                }
                sdl_draw_scroll_btn(s->fb, &but_med, 24, 434, "Options", 0, c_dark, c_hi, c_shadow);
                sdl_draw_scroll_btn(s->fb, &but_med, 247, 434, "Map Editor", 0, c_dark, c_hi, c_shadow);
                sdl_draw_scroll_btn(s->fb, &but_med, 470, 434, "Multiplayer", 0, c_dark, c_hi, c_shadow);
            } else if (screen == MM_SCREEN_SCENARIO) {
                /* Overlay SETS/Fantasy/DLG_MED.PCX (518x374 frame) centered at (61, 53) */
                if (dlg_med.pixels)
                    sdl_blit_pcx_sub(s->fb, 61, 53, &dlg_med, 0, 0, 518, 374, 1);
                sdl_text_scaled(s->fb, 320, 74, "SELECT A SCENARIO", 2, c_dark, c_dark, c_sil_hi);

                /* Left scenario list box (86..336, 122..340) */
                sdl_fb_fill(s->fb, 86, 122, 250, 218, c_panel);
                sdl_fb_frame(s->fb, 86, 122, 250, 218, c_gold);
                int vis_rows = 13;
                if (sel_scn < scroll_scn) scroll_scn = sel_scn;
                if (sel_scn >= scroll_scn + vis_rows) scroll_scn = sel_scn - vis_rows + 1;
                for (int r = 0; r < vis_rows; r++) {
                    int idx = scroll_scn + r;
                    if (idx >= nscns) break;
                    int ry = 126 + r * 16;
                    if (idx == sel_scn)
                        sdl_fb_fill(s->fb, 88, ry - 2, 246, 14, c_sel);
                    char line[38];
                    snprintf(line, sizeof(line), "%.36s", scns[idx].title);
                    for (char *p = line; *p; p++)
                        if (*p >= 'a' && *p <= 'z') *p = (char)(*p - 32);
                    realmrun_hud_font_text(s->fb->pixels, s->fb->w, s->fb->h, s->fb->w,
                                           94, ry + 1, line,
                                           idx == sel_scn ? c_hi : c_silver);
                }

                /* Right preview area: STRAT_S.BMP (100x125) + Scenario Details over DLG_MED marble */
                if (sel_scn >= 0 && sel_scn < nscns) {
                    const sdl_scn_entry *se = &scns[sel_scn];
                    sdl_fb_frame(s->fb, 399, 129, 102, 127, c_gold);
                    sdl_blit_bmp_preview(s->fb, 400, 130, se->bmp_path);
                    char ubuf[40];
                    snprintf(ubuf, sizeof(ubuf), "%.28s", se->title);
                    for (char *p = ubuf; *p; p++)
                        if (*p >= 'a' && *p <= 'z') *p = (char)(*p - 32);
                    sdl_text_centered_shadow(s->fb, 450, 266, ubuf, c_hi, c_shadow);
                    snprintf(ubuf, sizeof(ubuf), "MAP SIZE: %d X %d", se->map_w, se->map_h);
                    sdl_text_centered_shadow(s->fb, 450, 284, ubuf, c_gold, c_shadow);
                    snprintf(ubuf, sizeof(ubuf), "FACTIONS: %d SIDES", se->active_sides);
                    sdl_text_centered_shadow(s->fb, 450, 300, ubuf, c_silver, c_shadow);
                    snprintf(ubuf, sizeof(ubuf), "FOLDER: %s", se->folder);
                    for (char *p = ubuf; *p; p++)
                        if (*p >= 'a' && *p <= 'z') *p = (char)(*p - 32);
                    sdl_text_centered_shadow(s->fb, 450, 316, ubuf, c_silver, c_shadow);
                }
                sdl_draw_scroll_btn(s->fb, &but_med, 156, 352, "SELECT", 1, c_dark, c_hi, c_shadow);
                sdl_draw_scroll_btn(s->fb, &but_med, 346, 352, "CANCEL", 0, c_dark, c_hi, c_shadow);
            } else if (screen == MM_SCREEN_CAMPAIGN) {
                if (dlg_med.pixels)
                    sdl_blit_pcx_sub(s->fb, 61, 53, &dlg_med, 0, 0, 518, 374, 1);
                sdl_draw_ttf_or_scaled(s->fb, 320, 71, "New Campaign", 2,
                                       c_dark, c_dark, c_sil_hi,
                                       REALMRUN_TEXT_DISPLAY_MD);

                sdl_fb_fill(s->fb, 86, 122, 240, 194, c_panel);
                sdl_fb_frame(s->fb, 86, 122, 240, 194, c_gold);
                for (int i = 0; i < ncamps && i < 11; i++) {
                    int ry = 128 + i * 16;
                    if (i == sel_camp)
                        sdl_fb_fill(s->fb, 88, ry - 2, 236, 14, c_sel);
                    char line[36];
                    snprintf(line, sizeof(line), "%.34s", camps[i].title);
                    if (g_ttf_atlas.available && g_ttf_atlas.renderer.draw_text) {
                        g_ttf_atlas.renderer.draw_text(
                            g_ttf_atlas.renderer.ctx, s->fb->pixels,
                            s->fb->w, s->fb->h, s->fb->w, 94, ry, line,
                            i == sel_camp ? c_hi : c_silver, (int)c_shadow,
                            REALMRUN_TEXT_UI_SM, REALMRUN_TEXT_ALIGN_LEFT);
                    } else {
                        realmrun_hud_font_text(s->fb->pixels, s->fb->w, s->fb->h, s->fb->w,
                                               94, ry + 1, line,
                                               i == sel_camp ? c_hi : c_silver);
                    }
                }

                /* Right campaign preview directly over DLG_MED marble (matching orig_02.png) */
                if (sel_camp >= 0 && sel_camp < ncamps) {
                    if (loaded_camp_pcx != sel_camp) {
                        realmrun_pcx_free(&camp_preview);
                        memset(&camp_preview, 0, sizeof(camp_preview));
                        FILE *fp = fopen(camps[sel_camp].pcx_path, "rb");
                        if (fp) {
                            fseek(fp, 0, SEEK_END);
                            long sz = ftell(fp);
                            fseek(fp, 0, SEEK_SET);
                            if (sz > 0 && sz < 200000) {
                                unsigned char *raw = malloc((size_t)sz);
                                if (raw && fread(raw, 1, (size_t)sz, fp) == (size_t)sz)
                                    realmrun_pcx_decode(raw, (size_t)sz, &camp_preview);
                                free(raw);
                            }
                            fclose(fp);
                        }
                        loaded_camp_pcx = sel_camp;
                    }
                    if (camp_preview.pixels) {
                        sdl_inject_preview_palette(s->fb, camp_preview.palette, 0);
                        sdl_fb_frame(s->fb, 376, 127, (int)camp_preview.width + 2,
                                     (int)camp_preview.height + 2, c_gold);
                        sdl_blit_pcx_sub(s->fb, 377, 128, &camp_preview, 0, 0,
                                         (int)camp_preview.width, (int)camp_preview.height, 0);
                    }
                    char ubuf[40];
                    snprintf(ubuf, sizeof(ubuf), "%.28s", camps[sel_camp].title);
                    if (g_ttf_atlas.available && g_ttf_atlas.renderer.draw_text) {
                        g_ttf_atlas.renderer.draw_text(
                            g_ttf_atlas.renderer.ctx, s->fb->pixels,
                            s->fb->w, s->fb->h, s->fb->w, 444, 290, ubuf, c_hi,
                            (int)c_shadow, REALMRUN_TEXT_UI_SM, REALMRUN_TEXT_ALIGN_CENTER);
                        snprintf(ubuf, sizeof(ubuf), "Chapters: %d", camps[sel_camp].chapters);
                        g_ttf_atlas.renderer.draw_text(
                            g_ttf_atlas.renderer.ctx, s->fb->pixels,
                            s->fb->w, s->fb->h, s->fb->w, 444, 304, ubuf, c_gold,
                            (int)c_shadow, REALMRUN_TEXT_UI_SM, REALMRUN_TEXT_ALIGN_CENTER);
                    } else {
                        sdl_text_centered_shadow(s->fb, 444, 292, ubuf, c_hi, c_shadow);
                        snprintf(ubuf, sizeof(ubuf), "CHAPTERS: %d SCENARIOS", camps[sel_camp].chapters);
                        sdl_text_centered_shadow(s->fb, 444, 306, ubuf, c_gold, c_shadow);
                    }
                }
                /* Difficulty radio row (Easy / Normal / Expert) matching orig_camp_drak.png */
                static const char *const k_cdiff[3] = { "Easy", "Normal", "Expert" };
                if (g_ttf_atlas.available && g_ttf_atlas.renderer.draw_text) {
                    g_ttf_atlas.renderer.draw_text(
                        g_ttf_atlas.renderer.ctx, s->fb->pixels,
                        s->fb->w, s->fb->h, s->fb->w, 178, 326, "Difficulty:",
                        c_silver, (int)c_shadow, REALMRUN_TEXT_UI_SM, REALMRUN_TEXT_ALIGN_LEFT);
                } else {
                    realmrun_hud_font_text(s->fb->pixels, s->fb->w, s->fb->h, s->fb->w,
                                           168, 328, "DIFFICULTY:", c_silver);
                }
                int have_camp_orbs = (butt_std.pixels && butt_std.width >= 245 && butt_std.height >= 100);
                for (int d = 0; d < 3; d++) {
                    int rx = 258 + d * 78;
                    int ry = 330;
                    if (have_camp_orbs) {
                        sdl_blit_pcx_sub(s->fb, rx - 2, ry - 5, &butt_std,
                                         209, g_campaign_difficulty == d ? 19 : 0, 15, 18, 1);
                    } else {
                        sdl_fb_frame(s->fb, rx, ry - 2, 11, 11, c_gold);
                        if (g_campaign_difficulty == d)
                            sdl_fb_fill(s->fb, rx + 3, ry + 1, 5, 5, c_hi);
                    }
                    if (g_ttf_atlas.available && g_ttf_atlas.renderer.draw_text) {
                        g_ttf_atlas.renderer.draw_text(
                            g_ttf_atlas.renderer.ctx, s->fb->pixels,
                            s->fb->w, s->fb->h, s->fb->w, rx + 16, ry - 2, k_cdiff[d],
                            g_campaign_difficulty == d ? c_hi : c_silver,
                            (int)c_shadow, REALMRUN_TEXT_UI_SM, REALMRUN_TEXT_ALIGN_LEFT);
                    } else {
                        realmrun_hud_font_text(s->fb->pixels, s->fb->w, s->fb->h, s->fb->w,
                                               rx + 16, ry, k_cdiff[d],
                                               g_campaign_difficulty == d ? c_hi : c_silver);
                    }
                }
                sdl_draw_scroll_btn(s->fb, &but_med, 156, 352, "SELECT", 1, c_dark, c_hi, c_shadow);
                sdl_draw_scroll_btn(s->fb, &but_med, 346, 352, "CANCEL", 0, c_dark, c_hi, c_shadow);
            } else if (screen == MM_SCREEN_RANDOM) {
                /* SETS/Fantasy/Scr_Pln.pcx: Left parchment scroll (6..226, 156..386) +
                 * Right Celtic frame (254..610, 104..386) */
                sdl_text_scaled(s->fb, 432, 122, "RANDOM MAPS", 2, c_dark, c_dark, c_sil_hi);

                /* Left scroll summary */
                static const char *const sz_names[3] = { "SMALL (50X50)", "MEDIUM (85X80)", "LARGE (112X100)" };
                static const char *const tr_names[4] = { "CONTINENTS", "ARCHIPELAGO", "PANGAEA", "HIGHLANDS" };
                static const char *const wt_names[3] = { "LOW (15%)", "NORMAL (30%)", "HIGH (50%)" };
                static const char *const ct_names[3] = { "FEW (15)", "NORMAL (25)", "MANY (35)" };
                sdl_text_centered(s->fb, 116, 186, "WORLD SUMMARY", c_dark);
                sdl_text_centered(s->fb, 116, 212, sz_names[rnd_size % 3], c_dark);
                sdl_text_centered(s->fb, 116, 232, tr_names[rnd_terrain & 3], c_dark);
                char sbuf[40];
                snprintf(sbuf, sizeof(sbuf), "WATER: %s", wt_names[rnd_water % 3]);
                sdl_text_centered(s->fb, 116, 252, sbuf, c_dark);
                snprintf(sbuf, sizeof(sbuf), "CITIES: %s", ct_names[rnd_cities % 3]);
                sdl_text_centered(s->fb, 116, 272, sbuf, c_dark);
                snprintf(sbuf, sizeof(sbuf), "FACTIONS: %d SIDES", rnd_sides);
                sdl_text_centered(s->fb, 116, 292, sbuf, c_dark);
                snprintf(sbuf, sizeof(sbuf), "SEED: %u", (unsigned)rnd_seed);
                sdl_text_centered(s->fb, 116, 312, sbuf, c_dark);

                /* Right Celtic frame interactive rows (click to cycle) */
                const char *labels[6] = {
                    "MAP SIZE:", "LANDFORM:", "WATER COVERAGE:",
                    "NEUTRAL CITIES:", "ACTIVE SIDES:", "RANDOM SEED:"
                };
                char vals[6][32];
                snprintf(vals[0], 32, "< %s >", sz_names[rnd_size % 3]);
                snprintf(vals[1], 32, "< %s >", tr_names[rnd_terrain & 3]);
                snprintf(vals[2], 32, "< %s >", wt_names[rnd_water % 3]);
                snprintf(vals[3], 32, "< %s >", ct_names[rnd_cities % 3]);
                snprintf(vals[4], 32, "< %d SIDES >", rnd_sides);
                snprintf(vals[5], 32, "< %u >", (unsigned)rnd_seed);
                for (int r = 0; r < 6; r++) {
                    int ry = 172 + r * 30;
                    if (r == rnd_row)
                        sdl_fb_fill(s->fb, 280, ry, 304, 24, c_sel);
                    sdl_fb_frame(s->fb, 280, ry, 304, 24, r == rnd_row ? c_gold : c_silver);
                    realmrun_hud_font_text(s->fb->pixels, s->fb->w, s->fb->h, s->fb->w,
                                           291, ry + 9, labels[r], c_shadow);
                    realmrun_hud_font_text(s->fb->pixels, s->fb->w, s->fb->h, s->fb->w,
                                           290, ry + 8, labels[r], c_silver);
                    realmrun_hud_font_text(s->fb->pixels, s->fb->w, s->fb->h, s->fb->w,
                                           421, ry + 9, vals[r], c_shadow);
                    realmrun_hud_font_text(s->fb->pixels, s->fb->w, s->fb->h, s->fb->w,
                                           420, ry + 8, vals[r], c_hi);
                }
                sdl_draw_scroll_btn(s->fb, &but_med, 39,  429, "CANCEL", 0, c_dark, c_hi, c_shadow);
                sdl_draw_scroll_btn(s->fb, &but_med, 469, 429, "PLAY MAP", 1, c_dark, c_hi, c_shadow);
            } else if (screen == MM_SCREEN_LOAD) {
                if (!g_menu_saves_scanned || SDL_GetTicks() - g_menu_saves_scan_ms > 2000u)
                    sdl_menu_scan_saves(opts->setup_save_path);
                if (dlg_med.pixels)
                    sdl_blit_pcx_sub(s->fb, 61, 53, &dlg_med, 0, 0, 518, 374, 1);
                sdl_text_scaled(s->fb, 320, 74, "LOAD SAVED GAME", 2, c_dark, c_dark, c_sil_hi);
                if (g_menu_nsaves > 0) {
                    int vis = g_menu_nsaves > 7 ? 7 : g_menu_nsaves;
                    sdl_text_centered_shadow(s->fb, 320, 134, "SELECT A SAVED GAME:", c_hi, c_shadow);
                    if (g_menu_save_top > 0)
                        sdl_text_centered_shadow(s->fb, 320, 148, "^ MORE ^", c_silver, c_shadow);
                    sdl_fb_frame(s->fb, 106, 158, 428, 158, c_silver);
                    for (int i = 0; i < vis; i++) {
                        int row = g_menu_save_top + i;
                        int ry = 162 + i * 22;
                        int hot = (row == g_menu_sel_save);
                        if (hot) {
                            sdl_fb_fill(s->fb, 110, ry, 420, 20, c_sel);
                            sdl_fb_frame(s->fb, 110, ry, 420, 20, c_gold);
                        }
                        const realmrun_save_slot *slot = &g_menu_saves[row];
                        /* 68 six-pixel cells fit within the 420px row, including its shadow. */
                        char row_lbl[69];
                        snprintf(row_lbl, sizeof(row_lbl), "%.68s", slot->name);
                        if (slot->has_meta) {
                            int name_len = (int)strlen(slot->name);
                            if (sdl_has_suffix_ci(slot->name, ".rrsv"))
                                name_len -= 5;
                            int label_max = 55;
                            if (slot->meta.empire[0]) label_max -= 17;
                            if (slot->meta.scenario[0]) label_max -= 19;
                            if (name_len > label_max) name_len = label_max;
                            snprintf(row_lbl, sizeof(row_lbl), "%.*s T%d%s%.14s%s%.16s",
                                     name_len, slot->name, slot->meta.turn,
                                     slot->meta.empire[0] ? " - " : "", slot->meta.empire,
                                     slot->meta.scenario[0] ? " - " : "", slot->meta.scenario);
                        } else if (sdl_has_suffix_ci(slot->name, ".rrpbem")) {
                            char sdir[512], ppath[768];
                            if (sdl_menu_saves_dir(opts->setup_save_path, sdir, sizeof(sdir))) {
                                snprintf(ppath, sizeof(ppath), "%s/%s", sdir, slot->name);
                                realmrun_pbem_meta pm;
                                if (realmrun_pbem_peek_file(ppath, &pm) == REALMRUN_OK) {
                                    snprintf(row_lbl, sizeof(row_lbl), "%.36s [T%u S%u%s]",
                                             slot->name, (unsigned)pm.turn,
                                             (unsigned)pm.next_side,
                                             pm.has_password ? " *PASS" : "");
                                }
                            }
                        }
                        sdl_text_centered_shadow(s->fb, 320, ry + 6, row_lbl,
                                                 hot ? c_gold : c_hi, c_shadow);
                    }
                    if (g_menu_save_top + vis < g_menu_nsaves)
                        sdl_text_centered_shadow(s->fb, 320, 318, "v MORE v", c_silver, c_shadow);
                    if (load_err[0])
                        sdl_text_centered_shadow(s->fb, 320, 333, load_err, c_hi, c_shadow);
                    sdl_draw_scroll_btn(s->fb, &but_med, 156, 352, "LOAD", 1, c_dark, c_hi, c_shadow);
                    sdl_draw_scroll_btn(s->fb, &but_med, 346, 352, "BACK", 0, c_dark, c_hi, c_shadow);
                } else if (sdl_save_file_exists(opts->setup_save_path)) {
                    sdl_text_centered_shadow(s->fb, 320, 190, "SAVED SESSION READY TO RESUME:", c_hi, c_shadow);
                    sdl_text_centered_shadow(s->fb, 320, 218, opts->setup_save_path, c_gold, c_shadow);
                    if (load_err[0])
                        sdl_text_centered_shadow(s->fb, 320, 333, load_err, c_hi, c_shadow);
                    sdl_draw_scroll_btn(s->fb, &but_med, 156, 352, "LOAD", 1, c_dark, c_hi, c_shadow);
                    sdl_draw_scroll_btn(s->fb, &but_med, 346, 352, "BACK", 0, c_dark, c_hi, c_shadow);
                } else {
                    sdl_text_centered_shadow(s->fb, 320, 206, "NO SAVED GAMES FOUND IN SAVES DIRECTORY", c_hi, c_shadow);
                    sdl_text_centered_shadow(s->fb, 320, 230, "(USE F5 OR MENU IN-GAME TO SAVE)", c_gold, c_shadow);
                    sdl_draw_scroll_btn(s->fb, &but_med, 251, 352, "BACK", 1, c_dark, c_hi, c_shadow);
                }
            } else if (screen == MM_SCREEN_CREDITS) {
                if (dlg_med.pixels)
                    sdl_blit_pcx_sub(s->fb, 61, 53, &dlg_med, 0, 0, 518, 374, 1);
                sdl_text_scaled(s->fb, 320, 74, "WARLORDS III CREDITS", 2, c_dark, c_dark, c_sil_hi);
                sdl_text_centered_shadow(s->fb, 320, 148, "ORIGINAL DESIGN: STEVE FAWKNER", c_hi, c_shadow);
                sdl_text_centered_shadow(s->fb, 320, 170, "STRATEGIC STUDIES GROUP (SSG)", c_gold, c_shadow);
                sdl_text_centered_shadow(s->fb, 320, 192, "ROGER KEATING, IAN TROUT, GREGOR WHILEY", c_silver, c_shadow);
                sdl_text_centered_shadow(s->fb, 320, 224, "REALMRUN NATIVE C11 PORT", c_hi, c_shadow);
                sdl_text_centered_shadow(s->fb, 320, 246, "CLEAN-ROOM ENGINE FOR LINUX / HANDHELD / ARM64", c_gold, c_shadow);
                sdl_draw_scroll_btn(s->fb, &but_med, 251, 352, "BACK", 1, c_dark, c_hi, c_shadow);
            } else if (screen == MM_SCREEN_OPTIONS) {
                if (dlg_med.pixels)
                    sdl_blit_pcx_sub(s->fb, 61, 53, &dlg_med, 0, 0, 518, 374, 1);
                sdl_draw_ttf_or_scaled(s->fb, 320, 71, "Options & Preferences", 2,
                                       c_dark, c_dark, c_sil_hi, REALMRUN_TEXT_DISPLAY_MD);
                for (int p = 0; p < 2; p++) {
                    int x = 91 + p * 230;
                    uint8_t ink = p == mm_opt_page ? c_gold : c_silver;
                    sdl_fb_fill(s->fb, x, MM_OPT_TAB_Y, 228, 22, c_panel);
                    sdl_fb_frame(s->fb, x, MM_OPT_TAB_Y, 228, 22, ink);
                    sdl_text_centered_shadow(s->fb, x + 114, MM_OPT_TAB_Y + 7,
                                             k_mm_opt_tabs[p], ink, c_shadow);
                }
                int have_orbs = (butt_std.pixels && butt_std.width >= 245 && butt_std.height >= 100);
                for (int r = 0; r < k_mm_opt_rows[mm_opt_page]; r++) {
                    const sdl_mm_option *row = &k_mm_options[mm_opt_page][r];
                    int ry = MM_OPT_ROW_Y + r * MM_OPT_ROW_H;
                    int is_s = (r == opt_row);
                    if (is_s) sdl_fb_frame(s->fb, 85, ry, 470, 18, c_gold);
                    sdl_text_shadow(s->fb, 95, ry + 3, row->label,
                                    is_s ? c_hi : c_silver, c_shadow);
                    if (!row->value) {
                        sdl_fb_fill(s->fb, MM_OPT_VALUE_X, ry, 78, 18, c_panel);
                        sdl_fb_frame(s->fb, MM_OPT_VALUE_X, ry, 78, 18, c_gold);
                        sdl_text_centered_shadow(s->fb, MM_OPT_VALUE_X + 39, ry + 4,
                                                 "[Request]", c_gold, c_shadow);
                    } else if (!row->choice_count) {
                        int v = *row->value;
                        sdl_fb_fill(s->fb, MM_OPT_VALUE_X, ry + 4, MM_OPT_SLIDER_W, 10, c_panel);
                        sdl_fb_frame(s->fb, MM_OPT_VALUE_X, ry + 4, MM_OPT_SLIDER_W, 10, c_gold);
                        int fw = (v * (MM_OPT_SLIDER_W - 2)) / 100;
                        if (fw > 0) sdl_fb_fill(s->fb, MM_OPT_VALUE_X + 1, ry + 5, fw, 8, c_gold);
                        char vb[16];
                        snprintf(vb, sizeof(vb), "%d%%", v);
                        sdl_text_shadow(s->fb, 464, ry + 3, vb, is_s ? c_hi : c_silver, c_shadow);
                    } else if (row->choices || row->value == &g_active_options.display_mode) {
                        char cb[36];
                        const char *name = row->choices ? row->choices[*row->value]
                                                        : realmrun_display_mode_name(*row->value);
                        snprintf(cb, sizeof(cb), "< %s >", name);
                        sdl_text_shadow(s->fb, MM_OPT_VALUE_X, ry + 3, cb,
                                        is_s ? c_hi : c_gold, c_shadow);
                    } else {
                        int on = *row->value;
                        if (have_orbs)
                            sdl_blit_pcx_sub(s->fb, MM_OPT_VALUE_X, ry, &butt_std, 209, on ? 19 : 0, 15, 18, 1);
                        else if (on)
                            sdl_fb_fill(s->fb, MM_OPT_VALUE_X + 2, ry + 5, 9, 9, c_gold);
                        sdl_text_shadow(s->fb, MM_OPT_VALUE_X + 20, ry + 3, on ? "Enabled" : "Off",
                                        on ? c_hi : c_silver, c_shadow);
                    }
                }
                if (mm_opt_notice[0])
                    sdl_text_centered_shadow(s->fb, 320, 343, mm_opt_notice, c_gold, c_shadow);
                else if (mm_opt_page == 0)
                    sdl_text_centered_shadow(s->fb, 320, 343, "Warlords III Code Patch by trixy", c_gold, c_shadow);
                sdl_draw_scroll_btn(s->fb, &but_med, 129, 362, "DEFAULTS", 0, c_dark, c_hi, c_shadow);
                sdl_draw_scroll_btn(s->fb, &but_med, 373, 362, "SAVE & DONE", 1, c_dark, c_hi, c_shadow);
            } else if (screen == MM_SCREEN_NET) {
                if (dlg_med.pixels)
                    sdl_blit_pcx_sub(s->fb, 61, 53, &dlg_med, 0, 0, 518, 374, 1);
                sdl_draw_ttf_or_scaled(s->fb, 320, 71, "LAN TCP-IP & PBEM", 2,
                                       c_dark, c_dark, c_sil_hi, REALMRUN_TEXT_DISPLAY_MD);
                static const char *const k_net_modes[3] = {
                    "Host LAN Game (TCP-IP)", "Join LAN Game (TCP-IP)", "PBEM Turn Exchange (.rrpbem)"
                };
                if (net_scn_idx < 0 || net_scn_idx >= nscns) net_scn_idx = 0;
                for (int r = 0; r < 3; r++) {
                    int ry = 122 + r * 36;
                    if (net_row == r)
                        sdl_fb_frame(s->fb, 86, ry - 4, 468, 28, c_gold);
                    else
                        sdl_fb_frame(s->fb, 86, ry - 4, 468, 28, c_silver);
                    sdl_fb_fill(s->fb, 87, ry - 3, 466, 26, c_panel);
                    char line[200];
                    if (r == 0) {
                        snprintf(line, sizeof(line), "Mode: < %s >", k_net_modes[net_sel_mode]);
                    } else if (r == 1) {
                        if (net_sel_mode == 0)
                            snprintf(line, sizeof(line), "Listen Port: %u", (unsigned)net_port);
                        else if (net_sel_mode == 1)
                            snprintf(line, sizeof(line), "Host: %s:%u (Shift+Arrow port)",
                                     g_sdl_net_host_buf, (unsigned)net_port);
                        else
                            snprintf(line, sizeof(line), "PBEM Format: RRPB + Salted SHA-256");
                    } else {
                        snprintf(line, sizeof(line), "Scenario: < %s >",
                                 nscns > 0 ? scns[net_scn_idx].title : "None");
                    }
                    sdl_text_shadow(s->fb, 98, ry + 4, line,
                                    net_row == r ? c_hi : c_gold, c_shadow);
                }
                sdl_text_shadow(s->fb, 98, 231, "LAN Games Found:", c_gold, c_shadow);
                if (!lan_browser.host_count)
                    sdl_text_shadow(s->fb, 98, LAN_ROW_Y, "Scanning LAN (UDP 7734)...",
                                    c_silver, c_shadow);
                for (int i = 0; i < lan_browser.host_count && i < LAN_ROWS; i++) {
                    const realmrun_net_lan_host *host = &lan_browser.hosts[i];
                    char line[128];
                    snprintf(line, sizeof(line), "%s  %s:%u  (%u/%u)",
                             host->host_name, host->host, (unsigned)host->port,
                             (unsigned)host->player_count, (unsigned)host->max_players);
                    sdl_text_shadow(s->fb, 98, LAN_ROW_Y + i * LAN_ROW_H, line,
                                    c_silver, c_shadow);
                }
                if (net_err[0])
                    sdl_text_centered_shadow(s->fb, 320, 327, net_err, c_hi, c_shadow);
                sdl_draw_scroll_btn(s->fb, &but_med, 156, 352,
                                    net_sel_mode == 2 ? "OPEN PBEM" : "START", 1, c_dark, c_hi, c_shadow);
                sdl_draw_scroll_btn(s->fb, &but_med, 346, 352, "BACK", 0, c_dark, c_hi, c_shadow);
            }

            if (g_cursor_visible && g_menu_cursors_art.pixels)
                sdl_blit_cursor_pcx(s->fb, &g_menu_cursors_art, g_cursor_x, g_cursor_y, 0, 0, 0, 0);
            menu_screen_present(s);
        }

        SDL_Event ev;
        int got_ev = SDL_WaitEventTimeout(&ev, 16);
        int sdx = 0, sdy = 0;
        if (sdl_poll_menu_stick_nav(&sdx, &sdy)) {
            g_cursor_visible = 0;
            dirty = 1;
            if (screen == MM_SCREEN_HOME) {
                if (sdy < 0) hover_btn = (hover_btn + 6) % 7;
                else if (sdy > 0) hover_btn = (hover_btn + 1) % 7;
            } else if (screen == MM_SCREEN_SCENARIO) {
                if (sdy < 0 && sel_scn > 0) sel_scn--;
                else if (sdy > 0 && sel_scn + 1 < nscns) sel_scn++;
                else if (sdx < 0 && sel_scn > 0) sel_scn = (sel_scn > 5) ? (sel_scn - 5) : 0;
                else if (sdx > 0 && sel_scn + 1 < nscns) sel_scn = (sel_scn + 5 < nscns) ? (sel_scn + 5) : (nscns - 1);
            } else if (screen == MM_SCREEN_CAMPAIGN) {
                if (sdy < 0 && sel_camp > 0) sel_camp--;
                else if (sdy > 0 && sel_camp + 1 < ncamps) sel_camp++;
                else if (sdx < 0 && g_campaign_difficulty > 0) g_campaign_difficulty--;
                else if (sdx > 0 && g_campaign_difficulty < 2) g_campaign_difficulty++;
            } else if (screen == MM_SCREEN_RANDOM) {
                if (sdy < 0) rnd_row = (rnd_row + 5) % 6;
                else if (sdy > 0) rnd_row = (rnd_row + 1) % 6;
                else if (sdx != 0) {
                    int step = (sdx < 0) ? -1 : 1;
                    if (rnd_row == 0) rnd_size = (rnd_size + 3 + step) % 3;
                    else if (rnd_row == 1) rnd_terrain = (rnd_terrain + 4 + step) % 4;
                    else if (rnd_row == 2) rnd_water = (rnd_water + 3 + step) % 3;
                    else if (rnd_row == 3) rnd_cities = (rnd_cities + 3 + step) % 3;
                    else if (rnd_row == 4) {
                        rnd_sides += step;
                        if (rnd_sides > 7) rnd_sides = 2;
                        if (rnd_sides < 2) rnd_sides = 7;
                    } else if (rnd_row == 5) {
                        rnd_seed = (rnd_seed * 1103515245u + 12345u) % 9999u + 1u;
                    }
                }
            }
        }
        if (!got_ev)
            continue;

        int launch_setup = 0;
        int open_editor = 0;
        /* P2-CAMPAIGN-FLOW: only the launch path that actually picks a
         * campaign episode leaves the campaign context set for this run. */
        g_campaign_dir[0] = '\0';
        g_campaign_data_dir[0] = '\0';
        do {
            if (ev.type == SDL_QUIT) {
                running = 0;
                break;
            }
            if (ev.type == SDL_WINDOWEVENT)
                sdl_handle_window_options(s->win, opts->audio, &ev.window);
            if (sdl_handle_controller_hotplug(&ev))
                continue;
            if (ev.type == SDL_RENDER_DEVICE_RESET || ev.type == SDL_RENDER_TARGETS_RESET) {
                sdl_reset_framebuffer_texture(s);
                dirty = 1;
                continue;
            }
            if (sdl_display_shortcut(&ev)) {
                dirty = 1;
                continue;
            }
            int pdx = 0, pdy = 0, pa = 0, pb = 0, px = 0, py = 0, pst = 0, pbk = 0, plb = 0, prb = 0;
            int has_pad = sdl_extract_pad_nav(&ev, &pdx, &pdy, &pa, &pb, &px, &py, &pst, &pbk, &plb, &prb);
            if (ev.type == SDL_WINDOWEVENT &&
                (ev.window.event == SDL_WINDOWEVENT_EXPOSED ||
                 ev.window.event == SDL_WINDOWEVENT_SIZE_CHANGED)) {
                dirty = 1;
            } else if (ev.type == SDL_MOUSEWHEEL) {
                int wy = ev.wheel.y;
                if (screen == MM_SCREEN_SCENARIO && nscns > 0) {
                    sel_scn -= wy;
                    if (sel_scn < 0) sel_scn = 0;
                    if (sel_scn >= nscns) sel_scn = nscns - 1;
                    dirty = 1;
                } else if (screen == MM_SCREEN_CAMPAIGN && ncamps > 0) {
                    sel_camp -= wy;
                    if (sel_camp < 0) sel_camp = 0;
                    if (sel_camp >= ncamps) sel_camp = ncamps - 1;
                    dirty = 1;
                }
            } else if (ev.type == SDL_MOUSEMOTION) {
                if (sdl_is_real_mouse_motion(&ev)) {
                    int gx = -1, gy = -1;
                    sdl_win_to_game(s->win, s->ren, s->fb->w, s->fb->h,
                                    ev.motion.x, ev.motion.y, &gx, &gy);
                    if (gx >= 0 && gy >= 0) {
                        g_cursor_x = gx;
                        g_cursor_y = gy;
                        g_cursor_fx = (float)gx;
                        g_cursor_fy = (float)gy;
                        g_cursor_visible = 1;
                        dirty = 1;
                        if (screen == MM_SCREEN_HOME) {
                            for (int i = 0; i < 7; i++) {
                                if (gx >= 200 && gx <= 440 &&
                                    gy >= k_mm_home_btns[i].y &&
                                    gy <  k_mm_home_btns[i].y + k_mm_home_btns[i].h) {
                                    hover_btn = i;
                                    break;
                                }
                            }
                        }
                    }
                }
            } else if ((ev.type == SDL_KEYDOWN) || has_pad) {
                if (g_cursor_visible) {
                    g_cursor_visible = 0;
                    dirty = 1;
                }
                SDL_Keycode k = (ev.type == SDL_KEYDOWN) ? ev.key.keysym.sym : SDLK_UNKNOWN;
                if (ev.type == SDL_KEYDOWN && sdl_is_fullscreen_key(k, ev.key.keysym.mod)) {
                    if (!ev.key.repeat) sdl_toggle_fullscreen(s->win);
                    dirty = 1;
                    continue;
                }
                int nav_up    = (k == SDLK_UP    || k == SDLK_w || pdy < 0);
                int nav_down  = (k == SDLK_DOWN  || k == SDLK_s || pdy > 0);
                int nav_left  = (k == SDLK_LEFT  || k == SDLK_a || pdx < 0 || plb);
                int nav_right = (k == SDLK_RIGHT || k == SDLK_d || pdx > 0 || prb);
                int nav_ok    = (k == SDLK_RETURN || k == SDLK_KP_ENTER || k == SDLK_SPACE || pa || pst || px);
                int nav_back  = (k == SDLK_ESCAPE || pb || pbk);

                if (screen == MM_SCREEN_HOME) {
                    if (nav_up)   { hover_btn = (hover_btn + 6) % 7; dirty = 1; }
                    if (nav_down) { hover_btn = (hover_btn + 1) % 7; dirty = 1; }
                    if (k == SDLK_F10 || k == SDLK_o) { screen = MM_SCREEN_OPTIONS; dirty = 1; }
                    if (k == SDLK_e) { open_editor = 1; }
                    if (k == SDLK_m) { screen = MM_SCREEN_NET; dirty = 1; }
                    if (k == SDLK_ESCAPE || pbk) { running = 0; break; }
                    if (nav_ok) {
                        if (hover_btn == 0) { screen = MM_SCREEN_CAMPAIGN; dirty = 1; }
                        else if (hover_btn == 1) { screen = MM_SCREEN_SCENARIO; dirty = 1; }
                        else if (hover_btn == 2) { screen = MM_SCREEN_RANDOM; dirty = 1; }
                        else if (hover_btn == 3) { screen = MM_SCREEN_LOAD; dirty = 1; }
                        else if (hover_btn == 4) {
                            char scn_root[512];
                            if (sdl_find_subdir_ci(opts->setup_data_dir, "SCENARIO", scn_root, sizeof(scn_root)) &&
                                sdl_find_subdir_ci(scn_root, "TUTORIAL", chosen_scn_dir, sizeof(chosen_scn_dir))) {
                                launch_setup = 1;
                            }
                        }
                        else if (hover_btn == 5) { screen = MM_SCREEN_CREDITS; dirty = 1; }
                        else if (hover_btn == 6) { running = 0; break; }
                    }
                } else if (screen == MM_SCREEN_SCENARIO) {
                    if (nav_back) { screen = MM_SCREEN_HOME; dirty = 1; }
                    else if (nav_up && sel_scn > 0) { sel_scn--; dirty = 1; }
                    else if (nav_down && sel_scn + 1 < nscns) { sel_scn++; dirty = 1; }
                    else if (nav_left && sel_scn > 0) {
                        sel_scn = (sel_scn > 5) ? (sel_scn - 5) : 0;
                        dirty = 1;
                    } else if (nav_right && sel_scn + 1 < nscns) {
                        sel_scn = (sel_scn + 5 < nscns) ? (sel_scn + 5) : (nscns - 1);
                        dirty = 1;
                    } else if (nav_ok && sel_scn >= 0 && sel_scn < nscns) {
                        snprintf(chosen_scn_dir, sizeof(chosen_scn_dir), "%s", scns[sel_scn].dir_path);
                        launch_setup = 1;
                    }
                } else if (screen == MM_SCREEN_CAMPAIGN) {
                    if (nav_back) { screen = MM_SCREEN_HOME; dirty = 1; }
                    else if (nav_up && sel_camp > 0) { sel_camp--; dirty = 1; }
                    else if (nav_down && sel_camp + 1 < ncamps) { sel_camp++; dirty = 1; }
                    else if (nav_left && g_campaign_difficulty > 0) { g_campaign_difficulty--; dirty = 1; }
                    else if (nav_right && g_campaign_difficulty < 2) { g_campaign_difficulty++; dirty = 1; }
                    else if (nav_ok && sel_camp >= 0 && sel_camp < ncamps) {
                        if (sdl_campaign_launch_episode(opts->setup_data_dir,
                                                        &camps[sel_camp],
                                                        scns, nscns,
                                                        chosen_scn_dir, sizeof(chosen_scn_dir))) {
                            launch_setup = 1;
                        }
                    }
                } else if (screen == MM_SCREEN_RANDOM) {
                    if (nav_back) { screen = MM_SCREEN_HOME; dirty = 1; }
                    else if (nav_up)   { rnd_row = (rnd_row + 5) % 6; dirty = 1; }
                    else if (nav_down) { rnd_row = (rnd_row + 1) % 6; dirty = 1; }
                    else if (nav_left || nav_right || (pa && !pst && !px)) {
                        int step = nav_left ? -1 : 1;
                        if (rnd_row == 0) rnd_size = (rnd_size + 3 + step) % 3;
                        else if (rnd_row == 1) rnd_terrain = (rnd_terrain + 4 + step) % 4;
                        else if (rnd_row == 2) rnd_water = (rnd_water + 3 + step) % 3;
                        else if (rnd_row == 3) rnd_cities = (rnd_cities + 3 + step) % 3;
                        else if (rnd_row == 4) {
                            rnd_sides += step;
                            if (rnd_sides > 7) rnd_sides = 2;
                            if (rnd_sides < 2) rnd_sides = 7;
                        } else if (rnd_row == 5) {
                            rnd_seed = (rnd_seed * 1103515245u + 12345u) % 9999u + 1u;
                        }
                        dirty = 1;
                    } else if (k == SDLK_RETURN || k == SDLK_KP_ENTER || k == SDLK_SPACE || pst || px) {
                        if (sdl_generate_random_scenario(rnd_size, rnd_terrain, rnd_water,
                                                         rnd_cities, rnd_sides, rnd_seed,
                                                         chosen_scn_dir, sizeof(chosen_scn_dir))) {
                            launch_setup = 1;
                        }
                    }
                } else if (screen == MM_SCREEN_LOAD) {
                    if (nav_back) { load_err[0] = '\0'; screen = MM_SCREEN_HOME; dirty = 1; }
                    else if (nav_up && g_menu_nsaves > 0) {
                        load_err[0] = '\0';
                        if (g_menu_sel_save > 0) g_menu_sel_save--;
                        if (g_menu_sel_save < g_menu_save_top)
                            g_menu_save_top = g_menu_sel_save;
                        dirty = 1;
                    } else if (nav_down && g_menu_nsaves > 0) {
                        load_err[0] = '\0';
                        if (g_menu_sel_save + 1 < g_menu_nsaves) g_menu_sel_save++;
                        if (g_menu_sel_save >= g_menu_save_top + 7)
                            g_menu_save_top = g_menu_sel_save - 6;
                        dirty = 1;
                    } else if (nav_ok) {
                        load_err[0] = '\0';
                        if (g_menu_nsaves > 0 || sdl_save_file_exists(opts->setup_save_path)) {
                            launch_setup = 2;
                        } else {
                            screen = MM_SCREEN_HOME;
                            dirty = 1;
                        }
                    }
                } else if (screen == MM_SCREEN_OPTIONS) {
                    int row_count = k_mm_opt_rows[mm_opt_page];
                    const sdl_mm_option *row = &k_mm_options[mm_opt_page][opt_row];
                    if (nav_back) {
                        screen = MM_SCREEN_HOME;
                        dirty = 1;
                    } else if (k == SDLK_TAB) {
                        mm_opt_page ^= 1;
                        opt_row = 0;
                        dirty = 1;
                    } else if (nav_up || nav_down) {
                        opt_row = (opt_row + (nav_up ? -1 : 1) + row_count) % row_count;
                        dirty = 1;
                    } else if (nav_left || nav_right || (nav_ok && !row->value)) {
                        sdl_mm_change_option(opts, row, nav_left ? -1 : 1, -1,
                                             mm_opt_notice, sizeof(mm_opt_notice));
                        dirty = 1;
                    } else if (nav_ok) {
                        sdl_sync_live_options(opts, NULL, 1);
                        screen = MM_SCREEN_HOME;
                        dirty = 1;
                    }
                } else if (screen == MM_SCREEN_NET) {
                    if (nav_back) {
                        screen = MM_SCREEN_HOME;
                        dirty = 1;
                    } else if (net_row == 1 && net_sel_mode == 1 &&
                               (((k >= SDLK_a && k <= SDLK_z) ||
                                 (k >= SDLK_0 && k <= SDLK_9) ||
                                 k == SDLK_PERIOD || k == SDLK_MINUS ||
                                 k == SDLK_UNDERSCORE) || k == SDLK_BACKSPACE)) {
                        size_t hl = strlen(g_sdl_net_host_buf);
                        if (k == SDLK_BACKSPACE) {
                            if (hl > 0) g_sdl_net_host_buf[hl - 1] = '\0';
                        } else if (hl + 1 < sizeof(g_sdl_net_host_buf)) {
                            char ch = '\0';
                            if (k >= SDLK_a && k <= SDLK_z) ch = (char)('a' + (k - SDLK_a));
                            else if (k >= SDLK_0 && k <= SDLK_9) ch = (char)('0' + (k - SDLK_0));
                            else if (k == SDLK_PERIOD) ch = '.';
                            else if (k == SDLK_MINUS) ch = (SDL_GetModState() & KMOD_SHIFT) ? '_' : '-';
                            else if (k == SDLK_UNDERSCORE) ch = '_';
                            if (ch) {
                                g_sdl_net_host_buf[hl] = ch;
                                g_sdl_net_host_buf[hl + 1] = '\0';
                            }
                        }
                        dirty = 1;
                    } else if (nav_up) {
                        net_row = (net_row + 2) % 3;
                        dirty = 1;
                    } else if (nav_down) {
                        net_row = (net_row + 1) % 3;
                        dirty = 1;
                    } else if (nav_left || nav_right) {
                        int d = nav_right ? 1 : -1;
                        if (net_row == 0) {
                            net_sel_mode = (net_sel_mode + 3 + d) % 3;
                        } else if (net_row == 1) {
                            int step = (SDL_GetModState() & KMOD_SHIFT) ? (d * 100) : d;
                            int np = (int)net_port + step;
                            if (np < 1024) np = 1024;
                            if (np > 65535) np = 65535;
                            net_port = (uint16_t)np;
                        } else if (nscns > 0) {
                            net_scn_idx = (net_scn_idx + nscns + d) % nscns;
                        }
                        dirty = 1;
                    } else if (nav_ok) {
                        if (net_sel_mode == 2) {
                            screen = MM_SCREEN_LOAD;
                            dirty = 1;
                        } else if (nscns > 0) {
                            opts->net_mode = (net_sel_mode == 0) ? REALMRUN_NET_HOST
                                                                 : REALMRUN_NET_CLIENT;
                            opts->net_host = g_sdl_net_host_buf;
                            opts->net_port = net_port;
                            snprintf(chosen_scn_dir, sizeof(chosen_scn_dir), "%s",
                                     scns[net_scn_idx].dir_path);
                            launch_setup = 1;
                        }
                    }
                } else {
                    if (nav_back || nav_ok) {
                        screen = MM_SCREEN_HOME;
                        dirty = 1;
                    }
                }
            } else if ((ev.type == SDL_MOUSEBUTTONDOWN && ev.button.button == SDL_BUTTON_LEFT) ||
                       ev.type == SDL_FINGERDOWN ||
                       (has_pad && pa && g_cursor_visible)) {
                int gx = -1, gy = -1;
                int from_pad_cursor = (has_pad && pa && g_cursor_visible);
                uint32_t now_ms = SDL_GetTicks();
                if (from_pad_cursor) {
                    gx = g_cursor_x;
                    gy = g_cursor_y;
                } else if (ev.type == SDL_FINGERDOWN) {
                    if (g_cursor_visible) { g_cursor_visible = 0; dirty = 1; }
                    if (now_ms - g_last_touch_ms < 60u) continue;
                    g_last_touch_ms = now_ms;
                    sdl_touch_to_game(s->win, s->ren, s->fb->w, s->fb->h,
                                      ev.tfinger.x, ev.tfinger.y, &gx, &gy);
                } else {
                    if (ev.button.which == SDL_TOUCH_MOUSEID) {
                        if (g_cursor_visible) { g_cursor_visible = 0; dirty = 1; }
                        if (now_ms - g_last_touch_ms < 60u) continue;
                        g_last_touch_ms = now_ms;
                    } else {
                        g_cursor_visible = 1;
                        dirty = 1;
                    }
                    sdl_win_to_game(s->win, s->ren, s->fb->w, s->fb->h,
                                    ev.button.x, ev.button.y, &gx, &gy);
                    if (g_cursor_visible && gx >= 0 && gy >= 0) {
                        g_cursor_x = gx;
                        g_cursor_y = gy;
                        g_cursor_fx = (float)gx;
                        g_cursor_fy = (float)gy;
                    }
                }
                int handled_click = 0;
                if (screen == MM_SCREEN_HOME) {
                    if (gx >= 20 && gx <= 166 && gy >= 430 && gy < 470) {
                        handled_click = 1;
                        screen = MM_SCREEN_OPTIONS;
                        dirty = 1;
                    } else if (gx >= 243 && gx <= 393 && gy >= 430 && gy < 470) {
                        handled_click = 1;
                        open_editor = 1;
                    } else if (gx >= 466 && gx <= 616 && gy >= 430 && gy < 470) {
                        handled_click = 1;
                        screen = MM_SCREEN_NET;
                        dirty = 1;
                    }
                    for (int i = 0; !handled_click && i < 7; i++) {
                        if (gx >= 200 && gx <= 440 &&
                            gy >= k_mm_home_btns[i].y &&
                            gy <  k_mm_home_btns[i].y + k_mm_home_btns[i].h) {
                            hover_btn = i;
                            handled_click = 1;
                            if (i == 0) { screen = MM_SCREEN_CAMPAIGN; dirty = 1; }
                            else if (i == 1) { screen = MM_SCREEN_SCENARIO; dirty = 1; }
                            else if (i == 2) { screen = MM_SCREEN_RANDOM; dirty = 1; }
                            else if (i == 3) { screen = MM_SCREEN_LOAD; dirty = 1; }
                            else if (i == 4) {
                                char scn_root[512];
                                if (sdl_find_subdir_ci(opts->setup_data_dir, "SCENARIO", scn_root, sizeof(scn_root)) &&
                                    sdl_find_subdir_ci(scn_root, "TUTORIAL", chosen_scn_dir, sizeof(chosen_scn_dir))) {
                                    launch_setup = 1;
                                }
                            }
                            else if (i == 5) { screen = MM_SCREEN_CREDITS; dirty = 1; }
                            else if (i == 6) { running = 0; }
                            break;
                        }
                    }
                    if (!handled_click && from_pad_cursor) {
                        g_cursor_visible = 0;
                        dirty = 1;
                        if (hover_btn == 0) { screen = MM_SCREEN_CAMPAIGN; }
                        else if (hover_btn == 1) { screen = MM_SCREEN_SCENARIO; }
                        else if (hover_btn == 2) { screen = MM_SCREEN_RANDOM; }
                        else if (hover_btn == 3) { screen = MM_SCREEN_LOAD; }
                        else if (hover_btn == 4) {
                            char scn_root[512];
                            if (sdl_find_subdir_ci(opts->setup_data_dir, "SCENARIO", scn_root, sizeof(scn_root)) &&
                                sdl_find_subdir_ci(scn_root, "TUTORIAL", chosen_scn_dir, sizeof(chosen_scn_dir))) {
                                launch_setup = 1;
                            }
                        }
                        else if (hover_btn == 5) { screen = MM_SCREEN_CREDITS; }
                        else if (hover_btn == 6) { running = 0; }
                    }
                } else if (screen == MM_SCREEN_SCENARIO) {
                    if (gx >= 86 && gx < 336 && gy >= 124 && gy < 124 + 13 * 16) {
                        int row = (gy - 124) / 16;
                        if (scroll_scn + row < nscns) {
                            int target = scroll_scn + row;
                            if (sel_scn == target) {
                                snprintf(chosen_scn_dir, sizeof(chosen_scn_dir), "%s", scns[sel_scn].dir_path);
                                launch_setup = 1;
                            } else {
                                sel_scn = target;
                                dirty = 1;
                            }
                        }
                    } else if ((gx >= 146 && gx < 304 && gy >= 344 && gy < 392) || from_pad_cursor) {
                        if (from_pad_cursor) g_cursor_visible = 0;
                        if (sel_scn >= 0 && sel_scn < nscns) {
                            snprintf(chosen_scn_dir, sizeof(chosen_scn_dir), "%s", scns[sel_scn].dir_path);
                            launch_setup = 1;
                        }
                    } else if (gx >= 340 && gx < 492 && gy >= 344 && gy < 392) {
                        screen = MM_SCREEN_HOME;
                        dirty = 1;
                    }
                } else if (screen == MM_SCREEN_CAMPAIGN) {
                    if (gx >= 86 && gx < 326 && gy >= 126 && gy < 126 + 12 * 17) {
                        int row = (gy - 126) / 17;
                        if (row < ncamps) {
                            if (sel_camp == row) {
                                if (sdl_campaign_launch_episode(opts->setup_data_dir,
                                                                &camps[sel_camp],
                                                                scns, nscns,
                                                                chosen_scn_dir, sizeof(chosen_scn_dir))) {
                                    launch_setup = 1;
                                }
                            } else {
                                sel_camp = row;
                                dirty = 1;
                            }
                        }
                    } else if (gx >= 254 && gx < 490 && gy >= 322 && gy <= 346) {
                        for (int d = 0; d < 3; d++) {
                            int rx = 258 + d * 78;
                            if (gx >= rx - 4 && gx < rx + 70) {
                                g_campaign_difficulty = d;
                                dirty = 1;
                                break;
                            }
                        }
                    } else if ((gx >= 146 && gx < 304 && gy >= 344 && gy < 392) || from_pad_cursor) {
                        if (from_pad_cursor) g_cursor_visible = 0;
                        if (sel_camp >= 0 && sel_camp < ncamps &&
                            sdl_campaign_launch_episode(opts->setup_data_dir,
                                                        &camps[sel_camp],
                                                        scns, nscns,
                                                        chosen_scn_dir, sizeof(chosen_scn_dir))) {
                            launch_setup = 1;
                        }
                    } else if (gx >= 340 && gx < 492 && gy >= 344 && gy < 392) {
                        screen = MM_SCREEN_HOME;
                        dirty = 1;
                    }
                } else if (screen == MM_SCREEN_RANDOM) {
                    if (gx >= 280 && gx < 584 && gy >= 172 && gy < 352) {
                        int r = (gy - 172) / 30;
                        rnd_row = r;
                        if (r == 0) rnd_size = (rnd_size + 1) % 3;
                        else if (r == 1) rnd_terrain = (rnd_terrain + 1) % 4;
                        else if (r == 2) rnd_water = (rnd_water + 1) % 3;
                        else if (r == 3) rnd_cities = (rnd_cities + 1) % 3;
                        else if (r == 4) rnd_sides = (rnd_sides >= 7) ? 2 : (rnd_sides + 1);
                        else if (r == 5) rnd_seed = (rnd_seed * 1103515245u + 12345u) % 9999u + 1u;
                        dirty = 1;
                    } else if (gx >= 30 && gx < 185 && gy >= 420 && gy < 468) {
                        screen = MM_SCREEN_HOME;
                        dirty = 1;
                    } else if ((gx >= 460 && gx < 615 && gy >= 420 && gy < 468) || from_pad_cursor) {
                        if (from_pad_cursor) g_cursor_visible = 0;
                        if (sdl_generate_random_scenario(rnd_size, rnd_terrain, rnd_water,
                                                         rnd_cities, rnd_sides, rnd_seed,
                                                         chosen_scn_dir, sizeof(chosen_scn_dir))) {
                            launch_setup = 1;
                        }
                    }
                } else if (screen == MM_SCREEN_LOAD) {
                    if (g_menu_nsaves > 0) {
                        int vis = g_menu_nsaves > 7 ? 7 : g_menu_nsaves;
                        int picked = -1;
                        for (int i = 0; i < vis; i++) {
                            int row = g_menu_save_top + i;
                            int ry = 162 + i * 22;
                            if (gx >= 110 && gx < 530 && gy >= ry && gy < ry + 20) {
                                picked = row;
                                break;
                            }
                        }
                        if (picked >= 0) {
                            load_err[0] = '\0';
                            g_menu_sel_save = picked;
                            handled_click = 1;
                            launch_setup = 2;
                        } else if (gx >= 146 && gx < 304 && gy >= 344 && gy < 392) {
                            load_err[0] = '\0';
                            handled_click = 1;
                            launch_setup = 2;
                        } else if (gx >= 340 && gx < 492 && gy >= 344 && gy < 392) {
                            load_err[0] = '\0';
                            handled_click = 1;
                            screen = MM_SCREEN_HOME;
                            dirty = 1;
                        } else if (from_pad_cursor) {
                            load_err[0] = '\0';
                            g_cursor_visible = 0;
                            handled_click = 1;
                            launch_setup = 2;
                        }
                    } else if (sdl_save_file_exists(opts->setup_save_path)) {
                        if (((gx >= 146 && gx < 304 && gy >= 344 && gy < 392) || from_pad_cursor) && nscns > 0) {
                            if (from_pad_cursor) g_cursor_visible = 0;
                            launch_setup = 2;
                        } else if (gx >= 340 && gx < 492 && gy >= 344 && gy < 392) {
                            screen = MM_SCREEN_HOME;
                            dirty = 1;
                        }
                    } else if ((gx >= 240 && gx < 400 && gy >= 344 && gy < 392) || from_pad_cursor) {
                        if (from_pad_cursor) g_cursor_visible = 0;
                        screen = MM_SCREEN_HOME;
                        dirty = 1;
                    }
                } else if (screen == MM_SCREEN_OPTIONS) {
                    if (gy >= MM_OPT_TAB_Y && gy < MM_OPT_TAB_Y + 22 &&
                        gx >= 91 && gx < 549 && (gx < 319 || gx >= 321)) {
                        mm_opt_page = gx >= 321;
                        opt_row = 0;
                        dirty = 1;
                    } else if (gx >= 85 && gx < 555 && gy >= MM_OPT_ROW_Y &&
                               gy < MM_OPT_ROW_Y + k_mm_opt_rows[mm_opt_page] * MM_OPT_ROW_H) {
                        opt_row = (gy - MM_OPT_ROW_Y) / MM_OPT_ROW_H;
                        sdl_mm_change_option(opts, &k_mm_options[mm_opt_page][opt_row], 1, gx,
                                             mm_opt_notice, sizeof(mm_opt_notice));
                        dirty = 1;
                    } else if (gx >= 125 && gx < 272 && gy >= 358 && gy < 400) {
                        realmrun_options_default(&g_active_options);
                        sdl_sync_live_options(opts, NULL, 1);
                        dirty = 1;
                    } else if ((gx >= 369 && gx < 516 && gy >= 358 && gy < 400) || from_pad_cursor) {
                        if (from_pad_cursor) g_cursor_visible = 0;
                        sdl_sync_live_options(opts, NULL, 1);
                        screen = MM_SCREEN_HOME;
                        dirty = 1;
                    }
                } else if (screen == MM_SCREEN_NET) {
                    if (gx >= 86 && gx < 554 && gy >= 118 && gy < 226) {
                        int r = (gy - 118) / 36;
                        if (r >= 0 && r < 3) {
                            net_row = r;
                            if (r == 0) net_sel_mode = (net_sel_mode + 1) % 3;
                            else if (r == 2 && nscns > 0) net_scn_idx = (net_scn_idx + 1) % nscns;
                            dirty = 1;
                        }
                    } else if (gx >= 86 && gx < 554 && gy >= LAN_ROW_Y &&
                               gy < LAN_ROW_Y + LAN_ROWS * LAN_ROW_H) {
                        int row = (gy - LAN_ROW_Y) / LAN_ROW_H;
                        if (row < lan_browser.host_count) {
                            const realmrun_net_lan_host *host = &lan_browser.hosts[row];
                            snprintf(g_sdl_net_host_buf, sizeof(g_sdl_net_host_buf), "%s", host->host);
                            net_port = host->port;
                            net_sel_mode = 1;
                            net_row = 1;
                            net_err[0] = '\0';
                            dirty = 1;
                        }
                    } else if (gx >= 146 && gx < 304 && gy >= 344 && gy < 392) {
                        if (net_sel_mode == 2) {
                            screen = MM_SCREEN_LOAD;
                            dirty = 1;
                        } else if (nscns > 0) {
                            opts->net_mode = (net_sel_mode == 0) ? REALMRUN_NET_HOST
                                                                 : REALMRUN_NET_CLIENT;
                            opts->net_host = g_sdl_net_host_buf;
                            opts->net_port = net_port;
                            snprintf(chosen_scn_dir, sizeof(chosen_scn_dir), "%s",
                                     scns[net_scn_idx].dir_path);
                            launch_setup = 1;
                        }
                    } else if ((gx >= 340 && gx < 492 && gy >= 344 && gy < 392) || from_pad_cursor) {
                        if (from_pad_cursor) g_cursor_visible = 0;
                        screen = MM_SCREEN_HOME;
                        dirty = 1;
                    }
                } else {
                    if ((gx >= 240 && gx < 400 && gy >= 344 && gy < 392) || from_pad_cursor) {
                        if (from_pad_cursor) g_cursor_visible = 0;
                        screen = MM_SCREEN_HOME;
                        dirty = 1;
                    }
                }
            }
        } while (running && !launch_setup && !open_editor && SDL_PollEvent(&ev));

        if (open_editor) {
            char ed_play_dir[512];
            int ed_quit = 0;
            int ed_play = sdl_editor_phase(s, opts, NULL, ed_play_dir,
                                           sizeof(ed_play_dir), &ed_quit);
            if (scns)
                nscns = sdl_scan_scenarios(opts->setup_data_dir, scns, 128);
            if (ed_quit) {
                running = 0;
                break;
            }
            if (ed_play && ed_play_dir[0]) {
                snprintf(chosen_scn_dir, sizeof(chosen_scn_dir), "%s", ed_play_dir);
                launch_setup = 1;
            } else {
                dirty = 1;
                continue;
            }
        }

        if (launch_setup == 2 && nscns > 0) {
            /* P1-UI-WIRING: use the save picked on the Load screen (or the
             * legacy single save path) and resolve its scenario by trying
             * the scenario list — scns[0] first — instead of always
             * committing to scns[0]; a mismatched map fails _open before
             * any caller state commits. */
            char sel_path[768];
            const char *save_path = opts->setup_save_path;
            if (g_menu_nsaves > 0) {
                /* Prefer the pristine --save target when its basename is
                 * the selected row (no reconstruction drift for long or
                 * relative paths); scanned rows join scan-dir + name. */
                const char *want = g_menu_saves[g_menu_sel_save].name;
                const char *sp = opts->setup_save_path;
                const char *base = (sp && strrchr(sp, '/')) ? strrchr(sp, '/') + 1 : sp;
                char sdir[512];
                if (sp && base && strcmp(base, want) == 0) {
                    save_path = sp;
                } else if (sdl_menu_saves_dir(sp, sdir, sizeof(sdir))) {
                    snprintf(sel_path, sizeof(sel_path), "%s/%s", sdir, want);
                    save_path = sel_path;
                } else {
                    snprintf(sel_path, sizeof(sel_path), "%s", want);
                    save_path = sel_path;
                }
            }
            if (save_path && sdl_save_file_exists(save_path)) {
                int started = 0;
                if (sdl_has_suffix_ci(save_path, ".rrpbem")) {
                    realmrun_pbem_meta pm;
                    uint8_t *pb_buf = NULL;
                    size_t pb_len = 0;
                    int auth_fail = 0;
                    int sc_missing = 0;
                    if (realmrun_pbem_read_file(save_path, opts->pbem_pass,
                                                &pm, &pb_buf, &pb_len,
                                                &auth_fail) == REALMRUN_OK) {
                        if (pm.scenario[0]) {
                            char matched_scn[512];
                            if (sdl_find_scn_by_tag(opts->setup_data_dir, pm.scenario,
                                                    scns, nscns, matched_scn, sizeof(matched_scn))) {
                                realmrun_frontend_opts fopts;
                                memset(seats, 0, sizeof(*seats));
                                realmrun_seats_init(seats, REALMRUN_SIDES_COUNT);
                                memset(&fopts, 0, sizeof(fopts));
                                fopts.scenario_dir = matched_scn;
                                fopts.seats        = seats;
                                fopts.data_dir     = opts->setup_data_dir;
                                fopts.rules_name   = sdl_setup_rules_name(opts, dvfs);
                                if (opts->have_codepatch)
                                    fopts.codepatch = &opts->codepatch;
                                snprintf(chosen_scn_dir, sizeof(chosen_scn_dir), "%s", matched_scn);
                                opts->setup_scenario_dir = chosen_scn_dir;
                                if (realmrun_frontend_session_open(fs, &fopts) == REALMRUN_OK) {
                                    sdl_reset_side_panels();
                                    if (realmrun_frontend_session_load_blob(fs, pb_buf, pb_len) == REALMRUN_OK) {
                                        sdl_reset_side_panels();
                                        *out_started = 1;
                                        started = 1;
                                        if (out_scn_dir)
                                            snprintf(out_scn_dir, out_scn_cap, "%s", matched_scn);
                                    } else {
                                        realmrun_frontend_session_close(fs);
                                    }
                                }
                            } else {
                                sc_missing = 1;
                            }
                        } else {
                            for (int i = 0; i < nscns && !started; i++) {
                                realmrun_frontend_opts fopts;
                                memset(seats, 0, sizeof(*seats));
                                realmrun_seats_init(seats, REALMRUN_SIDES_COUNT);
                                memset(&fopts, 0, sizeof(fopts));
                                fopts.scenario_dir = scns[i].dir_path;
                                fopts.seats        = seats;
                                fopts.data_dir     = opts->setup_data_dir;
                                fopts.rules_name   = sdl_setup_rules_name(opts, dvfs);
                                if (opts->have_codepatch)
                                    fopts.codepatch = &opts->codepatch;
                                opts->setup_scenario_dir = scns[i].dir_path;
                                if (realmrun_frontend_session_open(fs, &fopts) == REALMRUN_OK) {
                                    sdl_reset_side_panels();
                                    if (realmrun_frontend_session_load_blob(fs, pb_buf, pb_len) == REALMRUN_OK) {
                                        sdl_reset_side_panels();
                                        *out_started = 1;
                                        started = 1;
                                        if (out_scn_dir)
                                            snprintf(out_scn_dir, out_scn_cap, "%s",
                                                     scns[i].dir_path);
                                    } else {
                                        realmrun_frontend_session_close(fs);
                                    }
                                }
                            }
                        }
                        free(pb_buf);
                    }
                    if (!started) {
                        snprintf(load_err, sizeof(load_err), "%s",
                                 auth_fail ? "Wrong PBEM password"
                                           : (sc_missing ? "PBEM scenario not found"
                                                         : "Cannot load PBEM turn"));
                        screen = MM_SCREEN_LOAD;
                        dirty = 1;
                        continue;
                    }
                } else {
                    for (int i = 0; i < nscns && !started; i++) {
                        realmrun_frontend_opts fopts;
                        memset(seats, 0, sizeof(*seats));
                        realmrun_seats_init(seats, REALMRUN_SIDES_COUNT);
                        memset(&fopts, 0, sizeof(fopts));
                        fopts.scenario_dir = scns[i].dir_path;
                        fopts.load_path    = save_path;
                        fopts.seats        = seats;
                        fopts.data_dir     = opts->setup_data_dir;
                        fopts.rules_name   = sdl_setup_rules_name(opts, dvfs);
                        if (opts->have_codepatch)
                            fopts.codepatch = &opts->codepatch;
                        opts->setup_scenario_dir = scns[i].dir_path;
                        if (realmrun_frontend_session_open(fs, &fopts) == REALMRUN_OK) {
                            sdl_reset_side_panels();
                            *out_started = 1;
                            started = 1;
                            /* caller-owned copy: scns[] is freed below, so
                             * opts->setup_scenario_dir dangles after return */
                            if (out_scn_dir)
                                snprintf(out_scn_dir, out_scn_cap, "%s",
                                         scns[i].dir_path);
                        }
                    }
                    if (!started) {
                        snprintf(load_err, sizeof(load_err),
                                 "Save does not match any scenario");
                        screen = MM_SCREEN_LOAD;
                        dirty = 1;
                        continue;
                    }
                }
                if (started) {
                    running = 0;
                    break;
                }
            }
            /* No save file found: show Load screen notice rather than launching a wrong map. */
            snprintf(load_err, sizeof(load_err), "Selected save file missing");
            screen = MM_SCREEN_LOAD;
            dirty = 1;
            continue;
        }
        if (launch_setup == 1 && chosen_scn_dir[0]) {
            opts->setup_scenario_dir = chosen_scn_dir; /* embedded handoff only:
                                                        * stack local, dead at
                                                        * return — the caller
                                                        * uses out_scn_dir */
            if (out_scn_dir)
                snprintf(out_scn_dir, out_scn_cap, "%s", chosen_scn_dir);
            int quit = 0;
            int rrc = sdl_campaign_try_rules_open(s, opts, fs, seats, 0, out_started, &quit);
            rc = (rrc >= 0) ? rrc : sdl_setup_phase(s, opts, fs, seats, out_started, &quit);
            if (rc != 0 || *out_started || quit) {
                running = 0;
                break;
            }
            /* User clicked CANCEL on SetupScr.pcx -> return to Startup.pcx! */
            screen = MM_SCREEN_HOME;
            dirty = 1;
        }
    }

    realmrun_net_lan_discovery_close(&lan_browser);
    free(scns);
    free(camps);
    realmrun_pcx_free(&startup_art);
    realmrun_pcx_free(&dlg_med);
    realmrun_pcx_free(&scr_pln);
    realmrun_pcx_free(&but_med);
    realmrun_pcx_free(&butt_std);
    realmrun_pcx_free(&camp_preview);
    realmrun_vfs_close(dvfs);
    return rc;
}

static int sdl_is_siege_or_naval_tag(const char *tag)
{
    if (!tag || !*tag)
        return 1;
    if (strncasecmp(tag, "CATAP", 5) == 0 ||
        strncasecmp(tag, "SIEGE", 5) == 0 ||
        strncasecmp(tag, "BATRAM", 6) == 0 ||
        strncasecmp(tag, "BALLIS", 6) == 0 ||
        strncasecmp(tag, "WARSH", 5) == 0 ||
        strncasecmp(tag, "BONESH", 6) == 0 ||
        strncasecmp(tag, "ELVSH", 5) == 0 ||
        strncasecmp(tag, "GALLEY", 6) == 0 ||
        strncasecmp(tag, "SHIP", 4) == 0 ||
        strncasecmp(tag, "BOAT", 4) == 0) {
        return 1;
    }
    return 0;
}

static int sdl_preferred_city_prod_slot(const realmrun_city *c)
{
    if (!c || c->prod_count <= 0)
        return 0;
    for (int p = 0; p < c->prod_count && p < REALMRUN_CITY_PROD_SLOTS; p++) {
        if (c->prod[p][0] && !sdl_is_siege_or_naval_tag(c->prod[p]))
            return p;
    }
    return 0;
}

static void sdl_load_session_hud_art(realmrun_frontend_session *fs,
                                     const char *scenario_dir,
                                     realmrun_pcx *mainscr_art,
                                     realmrun_pcx *bord_t_art,
                                     realmrun_pcx *bord_b_art,
                                     realmrun_pcx *bord_l_art,
                                     realmrun_pcx *bord_r_art,
                                     realmrun_pcx *progress_art,
                                     realmrun_pcx *shield_art,
                                     realmrun_pcx *but_main_art,
                                     realmrun_pcx *mvarrow_art,
                                     realmrun_pcx *cursors_art,
                                     realmrun_pcx *ship_art,
                                     realmrun_pcx unit_art[REALMRUN_GAME_MAX_SIDES],
                                     realmrun_pcx flag_art[REALMRUN_GAME_MAX_SIDES],
                                     uint8_t side_shield_slot[REALMRUN_GAME_MAX_SIDES])
{
    for (int i = 0; i < REALMRUN_GAME_MAX_SIDES; i++) {
        memset(&unit_art[i], 0, sizeof(unit_art[i]));
        memset(&flag_art[i], 0, sizeof(flag_art[i]));
        side_shield_slot[i] = (uint8_t)i;
    }
    for (int i = 0; i < REALMRUN_HUD_MAX_HER_ART; i++) {
        realmrun_pcx_free(&g_hero_male_art[i]);
        realmrun_pcx_free(&g_hero_female_art[i]);
    }
    for (int k = 0; k < REALMRUN_HUD_MAX_UNIT_KINDS; k++)
        realmrun_pcx_free(&g_unit_kind_art[k]);
    g_unit_kind_count = 0;
    realmrun_pcx_free(&g_hidden_art);
    realmrun_pcx_free(&g_raze_art);
    for (int i = 0; i < 4; i++)
        realmrun_pcx_free(&g_advisor_art[i]);
    if (!fs || !fs->data_vfs) return;

    sdl_load_pcx(fs->data_vfs, "picts/hidden.pcx", NULL, &g_hidden_art);
    sdl_load_pcx(fs->data_vfs, "sets/fantasy/mainscr.pcx", "picts/mainscr.pcx", mainscr_art);
    sdl_load_pcx(fs->data_vfs, "sets/fantasy/bord_t.pcx",  "picts/bord_t.pcx",  bord_t_art);
    sdl_load_pcx(fs->data_vfs, "sets/fantasy/bord_b.pcx",  "picts/bord_b.pcx",  bord_b_art);
    sdl_load_pcx(fs->data_vfs, "sets/fantasy/bord_l.pcx",  "picts/bord_l.pcx",  bord_l_art);
    sdl_load_pcx(fs->data_vfs, "sets/fantasy/bord_r.pcx",  "picts/bord_r.pcx",  bord_r_art);
    sdl_load_pcx(fs->data_vfs, "sets/fantasy/progress.pcx","picts/progress.pcx",progress_art);
    sdl_load_pcx(fs->data_vfs, "shield/shield.pcx",        "picts/shield.pcx",  shield_art);
    sdl_populate_shield_sheet(fs->data_vfs, shield_art);
    sdl_load_pcx(fs->data_vfs, "sets/fantasy/but_main.pcx","picts/but_main.pcx",but_main_art);
    sdl_load_pcx(fs->data_vfs, "picts/mvarrow.pcx",        "sets/fantasy/mvarrow.pcx", mvarrow_art);
    sdl_load_pcx(fs->data_vfs, "picts/cursors.pcx",        "sets/fantasy/cursors.pcx", cursors_art);
    sdl_load_pcx(fs->data_vfs, "army/warship.pcx",         "army/boneship.pcx", ship_art);
    sdl_load_pcx(fs->data_vfs, "sets/fantasy/dlg_cmbt.pcx","picts/dlg_cmbt.pcx", &g_dlg_cmbt_art);
    sdl_load_pcx(fs->data_vfs, "sets/fantasy/cmbtpics.pcx","picts/cmbtpics.pcx", &g_cmbtpics_art);
    sdl_load_pcx(fs->data_vfs, "sets/fantasy/killpics.pcx","picts/killpics.pcx", &g_killpics_art);
    sdl_load_pcx(fs->data_vfs, "sets/fantasy/dlg_deth.pcx","picts/dlg_deth.pcx", &g_dlg_deth_art);
    sdl_load_pcx(fs->data_vfs, "picts/pvictory.pcx",       "sets/fantasy/pvictory.pcx", &g_pvictory_art);
    sdl_load_pcx(fs->data_vfs, "picts/pdefeat.pcx",        "sets/fantasy/pdefeat.pcx",  &g_pdefeat_art);
    sdl_load_pcx(fs->data_vfs, "sets/fantasy/dlg_smal.pcx","picts/dlg_smal.pcx", &g_dlg_smal_art);
    sdl_load_pcx(fs->data_vfs, "sets/fantasy/but_med.pcx", "picts/but_med.pcx",  &g_but_med_art);
    sdl_load_pcx(fs->data_vfs, "sets/fantasy/but_smal.pcx","picts/but_smal.pcx", &g_but_smal_art);
    sdl_load_pcx(fs->data_vfs, "sets/fantasy/victory.pcx", "picts/victory.pcx",  &g_victory_art);
    sdl_load_pcx(fs->data_vfs, "sets/fantasy/bribe.pcx",   "picts/bribe.pcx",    &g_bribe_art);
    sdl_load_pcx(fs->data_vfs, "sets/fantasy/sage.pcx",    "picts/sage.pcx",     &g_sage_art);
    sdl_load_pcx(fs->data_vfs, "sets/fantasy/items.pcx",   "picts/items.pcx",    &g_items_art);
    sdl_load_pcx(fs->data_vfs, "sets/fantasy/dlg_hinf.pcx","picts/dlg_hinf.pcx", &g_dlg_hinf_art);
    sdl_load_pcx(fs->data_vfs, "sets/fantasy/dlg_ipop.pcx","picts/dlg_ipop.pcx", &g_dlg_ipop_art);
    sdl_load_pcx(fs->data_vfs, "sets/fantasy/dlg_abil.pcx","picts/dlg_abil.pcx", &g_dlg_abil_art);
    sdl_load_pcx(fs->data_vfs, "sets/fantasy/dlg_big.pcx", "picts/dlg_big.pcx",  &g_dlg_big_art);
    sdl_load_pcx(fs->data_vfs, "sets/fantasy/dlg_med.pcx", "picts/dlg_med.pcx",  &g_dlg_med_art);
    sdl_load_pcx(fs->data_vfs, "sets/fantasy/butt_std.pcx","picts/butt_std.pcx", &g_butt_std_art);
    sdl_load_pcx(fs->data_vfs, "sets/fantasy/dlg_msg.pcx", "picts/dlg_msg.pcx",  &g_dlg_msg_art);
    sdl_load_pcx(fs->data_vfs, "sets/fantasy/frame200.pcx","picts/frame200.pcx", &g_frame200_art);
    sdl_load_pcx(fs->data_vfs, "sets/fantasy/quest.pcx",   "picts/quest.pcx",    &g_quest_art);
    sdl_load_pcx(fs->data_vfs, "advisor/barbaria.pcx", NULL, &g_advisor_art[0]);
    sdl_load_pcx(fs->data_vfs, "advisor/evil.pcx",     NULL, &g_advisor_art[1]);
    sdl_load_pcx(fs->data_vfs, "advisor/general.pcx",  NULL, &g_advisor_art[2]);
    sdl_load_pcx(fs->data_vfs, "advisor/orc.pcx",      NULL, &g_advisor_art[3]);
    sdl_load_pcx(fs->data_vfs, "sets/fantasy/raze.pcx", "picts/raze.pcx", &g_raze_art);

    if (fs->gamedata && fs->gamedata->her_count > 0) {
        size_t nher = fs->gamedata->her_count;
        if (nher > REALMRUN_HUD_MAX_HER_ART)
            nher = REALMRUN_HUD_MAX_HER_ART;
        for (size_t hi = 0; hi < nher; hi++) {
            const realmrun_her *her = &fs->gamedata->hers[hi];
            char mrel[64], frel[64], idrel[64];
            mrel[0] = '\0';
            frel[0] = '\0';
            idrel[0] = '\0';
            if (her->id[0])
                snprintf(idrel, sizeof(idrel), "hero/%.24s.pcx", her->id);
            if (her->id_male[0])
                snprintf(mrel, sizeof(mrel), "hero/%.24s.pcx", her->id_male);
            else if (idrel[0])
                snprintf(mrel, sizeof(mrel), "%s", idrel);
            if (her->id_female[0])
                snprintf(frel, sizeof(frel), "hero/%.24s.pcx", her->id_female);
            else if (mrel[0])
                snprintf(frel, sizeof(frel), "%s", mrel);
            if (!sdl_load_pcx(fs->data_vfs, mrel[0] ? mrel : NULL,
                              idrel[0] ? idrel : "hero/warriorm.pcx",
                              &g_hero_male_art[hi])) {
                sdl_load_pcx(fs->data_vfs, "hero/warriorm.pcx",
                             "hero/warrior.pcx", &g_hero_male_art[hi]);
            }
            if (!sdl_load_pcx(fs->data_vfs, frel[0] ? frel : NULL,
                              mrel[0] ? mrel : "hero/warriorf.pcx",
                              &g_hero_female_art[hi])) {
                sdl_load_pcx(fs->data_vfs, "hero/warriorf.pcx",
                             "hero/warriorm.pcx", &g_hero_female_art[hi]);
            }
        }
    }

    if (fs->gamedata && fs->gamedata->arm_count > 0) {
        size_t arm_count = fs->gamedata->arm_count;
        g_unit_kind_count = (int)(arm_count < REALMRUN_HUD_MAX_UNIT_KINDS
                                      ? arm_count : REALMRUN_HUD_MAX_UNIT_KINDS);
        for (int k = 0; k < g_unit_kind_count; k++) {
            const char *stem = fs->gamedata->arm_stems[k];
            const char *name = fs->gamedata->arms[k].name;
            char p1[32], p2[32];
            snprintf(g_unit_kind_name[k], sizeof(g_unit_kind_name[k]),
                     "%.31s", name[0] ? name : stem);
            snprintf(p1, sizeof(p1), "army/%.16s.pcx", fs->gamedata->arms[k].id);
            snprintf(p2, sizeof(p2), "army/%.16s.pcx", stem);
            sdl_load_pcx(fs->data_vfs, p1, p2, &g_unit_kind_art[k]);
        }
    }

    static const char *const default_flags[8] = {
        "flags/whibdisc.pcx", "flags/yelldisc.pcx",
        "flags/orngdisc.pcx", "flags/reddisc.pcx",
        "flags/grndisc.pcx",  "flags/bluedisc.pcx",
        "flags/cyandisc.pcx", "flags/blckdisc.pcx"
    };
    static const char *const default_units[8] = {
        "army/lightinf.pcx", "army/elfarch.pcx", "army/heavyinf.pcx", "army/giants.pcx",
        "army/wolfrdr.pcx",  "army/heavycav.pcx", "army/griffons.pcx", "army/skeleton.pcx"
    };

    realmrun_scenario *scn = NULL;
    const realmrun_sides *sides = NULL;
    if (scenario_dir && *scenario_dir &&
        realmrun_scenario_open(&scn, scenario_dir) == REALMRUN_OK) {
        sides = realmrun_scenario_sides(scn);
    }

    for (int i = 0; i < REALMRUN_GAME_MAX_SIDES; i++) {
        int scn_slot = (i == 0) ? 8 : i - 1;
        if (i > 0 && fs->session.seats &&
                   i < fs->session.seats->side_count &&
                   fs->session.seats->sides[i].colour >= 0 &&
                   fs->session.seats->sides[i].colour < 8) {
            scn_slot = fs->session.seats->sides[i].colour;
        }
        unsigned resolved_slot = (scn_slot >= 0 && scn_slot < 8) ? (unsigned)scn_slot : 8u;
        const char *flag_rel = (resolved_slot < 8u) ? default_flags[resolved_slot] : default_flags[0];
        char unit_rel[64];
        snprintf(unit_rel, sizeof(unit_rel), "%s",
                 default_units[resolved_slot < 8u ? resolved_slot : 0u]);
        realmrun_side_record rec;
        if (sides && scn_slot >= 0 && scn_slot < 9 &&
            realmrun_sides_get(sides, (size_t)scn_slot, &rec) == REALMRUN_OK) {
            const char *ct = rec.colour_tag;
            if (ct && *ct) {
                const char *cname = ((ct[0] == 'B' || ct[0] == 'b') && ct[1] != '\0') ? (ct + 1) : ct;
                if (strcasecmp(cname, "WHITE") == 0)       resolved_slot = 0u;
                else if (strcasecmp(cname, "YELLOW") == 0) resolved_slot = 1u;
                else if (strcasecmp(cname, "ORANGE") == 0) resolved_slot = 2u;
                else if (strcasecmp(cname, "RED") == 0)    resolved_slot = 3u;
                else if (strcasecmp(cname, "GREEN") == 0)  resolved_slot = 4u;
                else if (strcasecmp(cname, "BLUE") == 0)   resolved_slot = 5u;
                else if (strcasecmp(cname, "CYAN") == 0)   resolved_slot = 6u;
                else if (strcasecmp(cname, "BLACK") == 0)  resolved_slot = 7u;
                if (resolved_slot < 8u)
                    flag_rel = default_flags[resolved_slot];
            }
            const char *chosen_tag = NULL;
            for (int ut = 0; ut < 4; ut++) {
                if (rec.unit_tags[ut][0] && !sdl_is_siege_or_naval_tag(rec.unit_tags[ut])) {
                    chosen_tag = rec.unit_tags[ut];
                    break;
                }
            }
            if (!chosen_tag && rec.unit_tags[0][0])
                chosen_tag = rec.unit_tags[0];
            if (chosen_tag) {
                snprintf(unit_rel, sizeof(unit_rel), "army/%.32s.pcx", chosen_tag);
            }
        }
        side_shield_slot[i] = (uint8_t)resolved_slot;
        sdl_load_pcx(fs->data_vfs, flag_rel, default_flags[resolved_slot < 8u ? resolved_slot : 0u], &flag_art[i]);
        if (!sdl_load_pcx(fs->data_vfs, unit_rel, default_units[resolved_slot < 8u ? resolved_slot : 0u], &unit_art[i]))
            sdl_load_pcx(fs->data_vfs, "army/lightinf.pcx", NULL, &unit_art[i]);
    }

    if (scn)
        realmrun_scenario_close(scn);
}

static int sdl_build_session_move_costs(const realmrun_frontend_session *fs,
                                        realmrun_move_cost_table *t);

static void sdl_seed_initial_stacks(realmrun_frontend_session *fs)
{
    if (!fs || !fs->opened) return;
    if (fs->session.game.turn > 1) return;
    realmrun_stack_pool *st = &fs->session.game.stacks;
    realmrun_city_table *cp = &fs->session.game.cities;
    int cur_side = fs->session.game.current;

    for (int side = 1; side < REALMRUN_GAME_MAX_SIDES; side++) {
        if (!fs->session.game.sides[side].active) continue;
        int has_stack = 0;
        for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
            if (st->stacks[i].used && st->stacks[i].side == side && st->stacks[i].count > 0) {
                has_stack = 1;
                break;
            }
        }
        if (has_stack) continue;

        int city_idx = -1;
        for (int c = 0; c < cp->count; c++) {
            if (cp->cities[c].side == side) {
                city_idx = c;
                break;
            }
        }
        if (city_idx < 0 && cp->count > 0) {
            for (int c = 0; c < cp->count; c++) {
                if (cp->cities[c].side == REALMRUN_SIDE_NEUTRAL) {
                    cp->cities[c].side = side;
                    city_idx = c;
                    break;
                }
            }
        }
        unsigned sx = 10u + (unsigned)side * 4u;
        unsigned sy = 10u + (unsigned)side * 4u;
        if (city_idx >= 0) {
            sx = cp->cities[city_idx].x;
            sy = cp->cities[city_idx].y;
            /* Remove any leftover neutral/foreign garrison on this owned city */
            for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
                if (st->stacks[i].used && st->stacks[i].side != side &&
                    (int)st->stacks[i].x >= (int)sx && (int)st->stacks[i].x <= (int)sx + 1 &&
                    (int)st->stacks[i].y >= (int)sy && (int)st->stacks[i].y <= (int)sy + 1) {
                    realmrun_stack_free(st, i);
                }
            }
        }
        int sidx = realmrun_stack_spawn(st, side, sx, sy, 0);
        if (sidx >= 0) {
            realmrun_unit u0 = { 12u, 12u, (uint8_t)(side - 1), 0u, 0u, 0u, 0, 0 };
            realmrun_unit u1 = { 12u, 12u, (uint8_t)(side % 8), 0u, 0u, 0u, 0, 0 };
            (void)realmrun_stack_add_unit(&st->stacks[sidx], u0);
            (void)realmrun_stack_add_unit(&st->stacks[sidx], u1);
            if (side == cur_side) {
                realmrun_unit u2 = { 12u, 12u, (uint8_t)((side + 1) % 8), 0u, 0u, 0u, 0, 0 };
                (void)realmrun_stack_add_unit(&st->stacks[sidx], u2);
            }
            if (fs->session.game.fog.cells)
                (void)realmrun_fog_reveal(&fs->session.game.fog, side, (int)sx, (int)sy,
                                    realmrun_game_stack_sight(&fs->session.game, &st->stacks[sidx]));
        }
    }

    /* Ensure owned cities have no foreign/neutral stack inside their footprint,
     * and neutral cities have a 1-unit defending garrison. */
    for (int c = 0; c < cp->count; c++) {
        if (cp->cities[c].razed) continue;
        if (cp->cities[c].side != 0) {
            for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
                if (st->stacks[i].used && st->stacks[i].side != cp->cities[c].side &&
                    (int)st->stacks[i].x >= (int)cp->cities[c].x &&
                    (int)st->stacks[i].x <= (int)cp->cities[c].x + 1 &&
                    (int)st->stacks[i].y >= (int)cp->cities[c].y &&
                    (int)st->stacks[i].y <= (int)cp->cities[c].y + 1) {
                    realmrun_stack_free(st, i);
                }
            }
            continue;
        }
        int has_gar = 0;
        for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
            if (st->stacks[i].used && st->stacks[i].count > 0 &&
                (int)st->stacks[i].x >= (int)cp->cities[c].x &&
                (int)st->stacks[i].x <= (int)cp->cities[c].x + 1 &&
                (int)st->stacks[i].y >= (int)cp->cities[c].y &&
                (int)st->stacks[i].y <= (int)cp->cities[c].y + 1) {
                if (st->stacks[i].side == 0 && st->stacks[i].count > 1)
                    st->stacks[i].count = 1;
                has_gar = 1;
                break;
            }
        }
        if (has_gar)
            continue;
        int used_cnt = 0;
        for (int i = 0; i < REALMRUN_STACK_POOL; i++)
            if (st->stacks[i].used) used_cnt++;
        if (used_cnt >= REALMRUN_STACK_POOL - 16)
            break;
        int gidx = realmrun_stack_spawn(st, 0, cp->cities[c].x, cp->cities[c].y, 0);
        if (gidx >= 0) {
            realmrun_unit gu = { 8u, 8u, 0u, 0u, 0u, 0u, 0, 0 };
            (void)realmrun_stack_add_unit(&st->stacks[gidx], gu);
        }
    }
}

static int g_path_is_hover = 0;
typedef struct {
    uint64_t gen;
    uint8_t mask;
    uint8_t hostile;
    uint8_t touch_armed;
    uint16_t tx;
    uint16_t ty;
} sdl_subset_plot;
static sdl_subset_plot g_subset_plot[REALMRUN_STACK_POOL];
static uint64_t g_full_touch_gen = 0u;

typedef struct {
    int active;
    int preview_pending;
    int stack_idx;
    uint64_t stack_gen;
    int side;
    int turn;
    int dest_x;
    int dest_y;
    int map_dst_x;
    int map_dst_y;
    uint8_t subset_mask;
    uint8_t ordered_hostile;
    uint8_t dest_was_visible;
    int steps_remaining;
    uint32_t next_tick;
    int needs_present;
    int present_retry_armed;
    int present_retries;
    realmrun_point path[REALMRUN_HUD_PATH_CAP];
    size_t path_len;
    size_t path_pos;
    int replans;
    uint64_t world_epoch;
    uint64_t defer_hash;
} sdl_march_state;
static sdl_march_state g_march = {.stack_idx = -1, .subset_mask = 0u,
                                 .preview_pending = 0, .needs_present = 0,
                                 .present_retry_armed = 0, .present_retries = 0,
                                 .ordered_hostile = 0, .dest_was_visible = 0u,
                                 .path_pos = 0u,
                                 .world_epoch = 0u, .defer_hash = 0u};

static void sdl_reset_march(void)
{
    g_march.active = 0;
    g_march.preview_pending = 0;
    g_march.stack_idx = -1;
    g_march.stack_gen = 0u;
    g_march.subset_mask = 0u;
    g_march.steps_remaining = 0;
    g_march.needs_present = 0;
    g_march.present_retry_armed = 0;
    g_march.present_retries = 0;
    g_march.ordered_hostile = 0;
    g_march.dest_was_visible = 0u;
    g_march.path_len = 0;
    /* A tick can still be reading the cached route after this reset. */
    g_march.path_pos = 0;
    g_march.replans = 0;
    g_march.world_epoch = 0u;
    g_march.defer_hash = 0u;
}

static int sdl_restore_saved_goal_path(const realmrun_frontend_session *fs,
                                        realmrun_hud_view_model *hud);

static void sdl_cancel_march(const realmrun_frontend_session *fs,
                             realmrun_hud_view_model *hud, realmrun_redraw *rd);

static uint64_t g_path_gen = 0u;
static uint64_t g_path_built_defer_hash = 0u;
static int g_path_built_turn = -1;
static uint64_t g_goal_gen[REALMRUN_STACK_POOL];
typedef struct {
    int turn;
    int side;
    int stack_idx;
    uint64_t stack_gen;
    uint8_t unit_idx;
    uint8_t move_type;
    uint16_t tx;
    uint16_t ty;
    uint16_t mp_at_defer;
} sdl_defer_entry;
static sdl_defer_entry *g_defer_list = NULL;
static size_t g_defer_count = 0u;
static size_t g_defer_cap = 0u;
static uint16_t g_defer_stack_count[REALMRUN_STACK_POOL];

static void sdl_rebuild_defer_counts(void)
{
    memset(g_defer_stack_count, 0, sizeof(g_defer_stack_count));
    for (size_t i = 0u; i < g_defer_count; i++) {
        uint16_t *count = &g_defer_stack_count[g_defer_list[i].stack_idx];
        if (*count < UINT16_MAX)
            (*count)++;
    }
}

static void sdl_clear_stack_defer(int idx)
{
    size_t kept = 0u;
    for (size_t i = 0u; i < g_defer_count; i++) {
        if (g_defer_list[i].stack_idx != idx)
            g_defer_list[kept++] = g_defer_list[i];
    }
    g_defer_count = kept;
    sdl_rebuild_defer_counts();
}

static void sdl_clear_subset_plot(int idx)
{
    if (idx < 0 || idx >= REALMRUN_STACK_POOL) return;
    g_subset_plot[idx].gen = 0u;
    g_subset_plot[idx].mask = 0u;
    g_subset_plot[idx].hostile = 0u;
    g_subset_plot[idx].touch_armed = 0u;
    g_subset_plot[idx].tx = UINT16_MAX;
    g_subset_plot[idx].ty = UINT16_MAX;
}

static void sdl_remap_stack_defer(int idx, uint64_t gen, const int new_u[REALMRUN_STACK_MAX_UNITS])
{
    size_t kept = 0u;
    for (size_t i = 0u; i < g_defer_count; i++) {
        sdl_defer_entry e = g_defer_list[i];
        if (e.stack_idx == idx && e.stack_gen == gen) {
            if (new_u[e.unit_idx] < 0)
                continue;
            e.unit_idx = (uint8_t)new_u[e.unit_idx];
        }
        g_defer_list[kept++] = e;
    }
    g_defer_count = kept;
    sdl_rebuild_defer_counts();
}

static int sdl_stack_has_defer_entries(int idx, uint64_t gen)
{
    for (size_t i = 0u; i < g_defer_count; i++) {
        if (g_defer_list[i].stack_idx == idx && g_defer_list[i].stack_gen == gen)
            return 1;
    }
    return 0;
}

static void sdl_purge_inactive_defers(const realmrun_game *g)
{
    size_t kept = 0u;
    for (size_t i = 0u; i < g_defer_count; i++) {
        sdl_defer_entry e = g_defer_list[i];
        if (e.turn != g->turn || e.side != g->current ||
            !g->stacks.stacks[e.stack_idx].used || g->stacks.stacks[e.stack_idx].count <= 0 ||
            g->stacks.slot_gen[e.stack_idx] != e.stack_gen)
            continue;
        g_defer_list[kept++] = e;
    }
    g_defer_count = kept;
    sdl_rebuild_defer_counts();
}

static void sdl_merge_stack_defer(const realmrun_frontend_session *fs,
                                  int dst_idx, int dst_base, int src_idx,
                                  uint64_t src_gen, int src_count);

/* Intentional 1998 tile-based assault order: targets whatever visible hostile
 * defends the destination tile on arrival, cancelling only when the visible tile is empty. */
static uint8_t g_goal_was_hostile[REALMRUN_STACK_POOL];
static int g_hover_tx = -1, g_hover_ty, g_hover_turn, g_hover_side;
static uint64_t g_hover_world_epoch = 1u;
static void *g_path_scratch_buf = NULL;
static size_t g_path_scratch_cap = 0u;
static uint8_t *g_ally_bits_buf = NULL;
static size_t g_ally_bits_cap = 0u;
static uint8_t *g_fog_snap_bits = NULL;
static uint8_t *g_fog_snap_own = NULL;
static size_t g_fog_snap_cap = 0u;
static uint64_t g_hover_epoch;
static uintptr_t g_hover_fs, g_hover_map;
static int g_hover_flags = -1;
static int g_hover_scroll_x = 0, g_hover_scroll_y = 0, g_hover_tile_px = 0;
static uint8_t g_hover_mask = 0u;
static uint64_t g_hover_defer_hash = 0u;
static uint64_t g_hover_gen;
static uint16_t g_hover_sx, g_hover_sy, g_hover_mp;
static uint16_t g_hover_max_mp = 0u;
static int g_hover_mt, g_hover_keep;
static uint8_t g_hover_cursor;
static uint64_t g_keep_val_epoch, g_keep_val_gen;
static uint8_t g_keep_val_mask = 0u;
static uint64_t g_keep_val_defer_hash = 0u;
static uintptr_t g_keep_val_fs, g_keep_val_map;
static int g_keep_val_turn, g_keep_val_side;
static uint16_t g_keep_val_sx, g_keep_val_sy;
static int g_path_next_turn, g_path_next_turn_side;
static uint64_t g_keep_val_path_hash = 0u;
static uint16_t g_keep_val_mp, g_keep_val_max_mp;
static int g_keep_val_len, g_keep_val_start;
static int g_keep_val_mt = -1;
static int g_keep_val_goal_state = -1;
static uint16_t g_keep_val_gx = UINT16_MAX, g_keep_val_gy = UINT16_MAX;

static void sdl_focus_active_side_stack(realmrun_frontend_session *fs,
                                        realmrun_hud_view_model *hud)
{
    if (!fs || !fs->opened || !hud) return;
    realmrun_stack_pool *st = &fs->session.game.stacks;
    realmrun_city_table *cp = &fs->session.game.cities;
    int cur_side = fs->session.game.current;

    /* Ensure every AI side's owned city has default unit production selected
     * so AI cities keep producing armies across turns (P1-CITY-OPS: HUMAN
     * sides -- hotseat included -- pick production themselves on the CITY_OPS
     * screen, 'C'), and re-reveal per-unit sight radii. */
    for (int c = 0; c < cp->count; c++) {
        realmrun_city *city = &cp->cities[c];
        if (city->side > 0 && city->side != cur_side &&
            ((fs->ai_mask >> (unsigned)city->side) & 1u) != 0) {
            if (city->selected < 0 && city->prod_count > 0)
                (void)realmrun_game_select_production(&fs->session.game, c,
                                                      sdl_preferred_city_prod_slot(city));
            if (fs->session.game.fog.cells)
                (void)realmrun_fog_reveal(&fs->session.game.fog, city->side,
                                          city->x + 1u, city->y + 1u,
                                          realmrun_game_city_sight(&fs->session.game));
        } else if (city->side > 0 && fs->session.game.fog.cells) {
            (void)realmrun_fog_reveal(&fs->session.game.fog, city->side,
                                      city->x + 1u, city->y + 1u,
                                          realmrun_game_city_sight(&fs->session.game));
        }
    }

    /* Re-reveal per-move-type sight around every side stack. (The former 12/16-MP
     * minimum raise is gone — audit P1-MOVE-DATA: ARM records deliver the
     * real per-unit move allowance via realmrun_unit_spec_from_arm
     * (u8@0x9b, measured 10..20), and the no-gamedata fallback is the
     * documented neutral placeholder, never a forced floor.) */
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        const realmrun_stack *s = &st->stacks[i];
        if (!s->used || s->count <= 0 || s->side <= 0)
            continue;
        if (fs->session.game.fog.cells)
            (void)realmrun_fog_reveal(&fs->session.game.fog, s->side, s->x, s->y,
                                    realmrun_game_stack_sight(&fs->session.game, s));
    }

    /* Merge same-side stacks standing on the same tile or inside the same owned
     * 2x2 castle footprint so newly produced units join the castle garrison. */
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        realmrun_stack *si = &st->stacks[i];
        if (!si->used || si->count <= 0 || si->side != cur_side)
            continue;
        if (hud->stack_has_goal[i] && g_goal_gen[i] == st->slot_gen[i])
            continue;
        int ci_home = -1;
        for (int c = 0; c < cp->count; c++) {
            if (!cp->cities[c].razed && cp->cities[c].side == si->side &&
                (int)si->x >= (int)cp->cities[c].x &&
                (int)si->x <= (int)cp->cities[c].x + 1 &&
                (int)si->y >= (int)cp->cities[c].y &&
                (int)si->y <= (int)cp->cities[c].y + 1) {
                ci_home = c;
                break;
            }
        }
        for (int j = i + 1; j < REALMRUN_STACK_POOL; j++) {
            realmrun_stack *sj = &st->stacks[j];
            if (!sj->used || sj->count <= 0 || sj->side != si->side)
                continue;
            if (hud->stack_has_goal[j] && g_goal_gen[j] == st->slot_gen[j])
                continue;
            int same_spot = (si->x == sj->x && si->y == sj->y);
            if (!same_spot && ci_home >= 0) {
                const realmrun_city *hc = &cp->cities[ci_home];
                if ((int)sj->x >= (int)hc->x && (int)sj->x <= (int)hc->x + 1 &&
                    (int)sj->y >= (int)hc->y && (int)sj->y <= (int)hc->y + 1) {
                    same_spot = 1;
                }
            }
            if (same_spot && si->count + sj->count <= REALMRUN_STACK_MAX_UNITS) {
                realmrun_move_cost_table mct;
                int slot0 = sdl_build_session_move_costs(fs, &mct);
                int dst_base = si->count;
                uint64_t src_gen = fs->session.game.stacks.slot_gen[j];
                int src_count = sj->count;
                if (realmrun_game_merge_stacks(&fs->session.game, &mct, slot0, i, j) == REALMRUN_OK) {
                    hud->stack_has_goal[j] = 0u;
                    g_goal_gen[j] = 0u;
                    sdl_merge_stack_defer(fs, i, dst_base, j, src_gen, src_count);
                    g_goal_was_hostile[j] = 0u;
                    continue;
                }
            }
        }
    }

    /* Sanitize stack positions so no city-spawned or AI-moved stack is ever
     * stranded on an impassable wall, mountain, or void tile. */
    if (fs->scene.map) {
        realmrun_move_cost_table mct;
        if (sdl_build_session_move_costs(fs, &mct)) {
            int mw = (int)fs->scene.map->width;
            int mh = (int)fs->scene.map->height;
            for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
                realmrun_stack *s = &st->stacks[i];
                if (!s->used || s->count <= 0)
                    continue;
                int on_city = 0;
                for (int c = 0; c < cp->count; c++) {
                    if (!cp->cities[c].razed &&
                        (int)s->x >= (int)cp->cities[c].x &&
                        (int)s->x <= (int)cp->cities[c].x + 1 &&
                        (int)s->y >= (int)cp->cities[c].y &&
                        (int)s->y <= (int)cp->cities[c].y + 1) {
                        on_city = 1;
                        break;
                    }
                }
                if (on_city)
                    continue;
                uint16_t cur_c = realmrun_move_tile_cost_slot0(
                    &mct, (realmrun_move_type)s->move_type, fs->scene.map, s->x, s->y);
                if (cur_c != REALMRUN_COST_IMPASSABLE)
                    continue;
                int found = 0;
                for (int r = 1; r <= 4 && !found; r++) {
                    for (int dy = -r; dy <= r && !found; dy++) {
                        for (int dx = -r; dx <= r && !found; dx++) {
                            int rx = (int)s->x + dx;
                            int ry = (int)s->y + dy;
                            if (rx < 0 || ry < 0 || rx >= mw || ry >= mh)
                                continue;
                            if (realmrun_move_tile_cost_slot0(
                                    &mct, (realmrun_move_type)s->move_type,
                                    fs->scene.map, (unsigned)rx, (unsigned)ry) ==
                                REALMRUN_COST_IMPASSABLE)
                                continue;
                            int occ = 0;
                            for (int j = 0; j < REALMRUN_STACK_POOL; j++) {
                                if (j != i && st->stacks[j].used && st->stacks[j].count > 0 &&
                                    st->stacks[j].side != s->side &&
                                    (int)st->stacks[j].x == rx && (int)st->stacks[j].y == ry) {
                                    occ = 1;
                                    break;
                                }
                            }
                            if (!occ) {
                                realmrun_stack_set_pos(s, (unsigned)rx, (unsigned)ry);
                                found = 1;
                            }
                        }
                    }
                }
            }
        }
    }

    int focus_stack = -1;
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        const realmrun_stack *s = &st->stacks[i];
        if (s->used && s->side == cur_side && s->count > 0) {
            if (focus_stack < 0)
                focus_stack = i;
            if (realmrun_stack_move_points(s) > 0) {
                focus_stack = i;
                break;
            }
        }
    }
    int tp = (int)(fs->view.tile_px ? fs->view.tile_px : 48u);
    int center_x = -1, center_y = -1;
    if (focus_stack >= 0) {
        const realmrun_stack *s = &st->stacks[focus_stack];
        realmrun_frontend_focus_stack_hero(fs, focus_stack);
        realmrun_hud_select_stack(hud, fs, focus_stack);
        center_x = (int)s->x * tp + tp / 2;
        center_y = (int)s->y * tp + tp / 2;
    } else {
        hud->selected_stack_index = -1;
        for (int c = 0; c < cp->count; c++) {
            const realmrun_city *city = &cp->cities[c];
            if (city->side == cur_side && !city->razed) {
                center_x = ((int)city->x + 1) * tp;
                center_y = ((int)city->y + 1) * tp;
                break;
            }
        }
    }
    if (center_x >= 0) {
        realmrun_frontend_session_scroll(fs,
            center_x - fs->view.view_w / 2 - (int)fs->view.scroll_x,
            center_y - fs->view.view_h / 2 - (int)fs->view.scroll_y);
        realmrun_hud_sync(hud, fs);
    }
    sdl_restore_saved_goal_path(fs, hud);
}

/* P2-NAVAL-EMBARK-UI: explicit board/disembark ('O') for the selected stack.
 * A land stack inside a port city boards onto the adjacent water tile
 * (move_type -> NAVAL: it sails at the naval costs, renders as the warship
 * and shows as WARSHIP in the status line); a naval stack at a friendly or
 * neutral port's pier lands back onto the city tile (move_type -> LAND).
 * The legacy naval fallback applies only to stacks already on water. */

static realmrun_move_type sdl_effective_move_type(
    const realmrun_frontend_session *fs, const realmrun_move_cost_table *mct,
    int slot0, const realmrun_stack *sel);

static void sdl_embark_debark_selected(realmrun_frontend_session *fs,
                                       realmrun_hud_view_model *hud,
                                       realmrun_redraw *rd)
{
    if (!fs || !fs->opened || !hud || !rd || !fs->scene.map) return;
    int idx = hud->selected_stack_index;
    if (idx < 0 || idx >= REALMRUN_STACK_POOL) return;
    realmrun_stack *sel = realmrun_stack_at(&fs->session.game.stacks, idx);
    if (!sel || !sel->used || sel->count <= 0 ||
        sel->side != fs->session.game.current)
        return;
    realmrun_move_cost_table mct;
    int slot0 = sdl_build_session_move_costs(fs, &mct);
    realmrun_err e = REALMRUN_E_INVALID;
    if (sel->move_type == REALMRUN_MOVE_LAND &&
        sdl_effective_move_type(fs, &mct, slot0, sel) == REALMRUN_MOVE_NAVAL) {
        sel->move_type = REALMRUN_MOVE_NAVAL;
        e = realmrun_game_stack_debark(&fs->session.game, &mct, slot0, idx);
        if (e != REALMRUN_OK)
            sel->move_type = REALMRUN_MOVE_LAND;
    } else if (sel->move_type == REALMRUN_MOVE_LAND)
        e = realmrun_game_stack_embark(&fs->session.game, &mct, slot0, idx);
    else if (sel->move_type == REALMRUN_MOVE_NAVAL)
        e = realmrun_game_stack_debark(&fs->session.game, &mct, slot0, idx);
    if (e != REALMRUN_OK) {
        /* Refused (no port / no pier / out of MP): shake the stack marker. */
        hud->stack_anim[idx] = 3u;
        return;
    }
    sdl_cancel_march(fs, hud, rd);
    hud->stack_has_goal[idx] = 0u;
    g_goal_gen[idx] = 0u;
    hud->path_len = 0;
    sdl_clear_subset_plot(idx);
    g_path_is_hover = 0;
    g_path_gen = 0u;
    hud->path_start = 0;
    hud->path_tiers_explicit = 0u;
    realmrun_frontend_focus_stack_hero(fs, idx);
    realmrun_hud_sync(hud, fs);
    hud->stack_anim[idx] = 3u;
    realmrun_redraw_mark_all(rd);
}

static void sdl_cycle_selected_stack(realmrun_frontend_session *fs,
                                     realmrun_hud_view_model *hud)
{
    if (!fs || !fs->opened || !hud) return;
    const realmrun_stack_pool *st = &fs->session.game.stacks;
    int cur_side = fs->session.game.current;
    int start = (hud->selected_stack_index >= 0) ? (hud->selected_stack_index + 1) : 0;
    for (int step = 0; step < REALMRUN_STACK_POOL; step++) {
        int i = (start + step) % REALMRUN_STACK_POOL;
        const realmrun_stack *s = &st->stacks[i];
        if (s->used && s->side == cur_side && s->count > 0) {
            realmrun_frontend_focus_stack_hero(fs, i);
            realmrun_hud_select_stack(hud, fs, i);
            int tp = (int)(fs->view.tile_px ? fs->view.tile_px : 48u);
            int cx = (int)s->x * tp - fs->view.view_w / 2 + tp / 2;
            int cy = (int)s->y * tp - fs->view.view_h / 2 + tp / 2;
            realmrun_frontend_session_scroll(fs,
                                             cx - (int)fs->view.scroll_x,
                                             cy - (int)fs->view.scroll_y);
            sdl_restore_saved_goal_path(fs, hud);
            return;
        }
    }
}

static int sdl_stack_can_still_move(const realmrun_stack *st, int side)
{
    return st->used && st->side == side && st->count > 0 &&
        !st->defending && !st->done_turn && realmrun_stack_move_points(st) > 0;
}

static void sdl_count_unmoved_and_hero_alerts(const realmrun_frontend_session *fs,
                                              int *out_unmoved, int *out_hero_alerts)
{
    const realmrun_game *g = &fs->session.game;
    *out_unmoved = 0;
    *out_hero_alerts = 0;
    for (int i = 0; i < REALMRUN_STACK_POOL; i++)
        *out_unmoved += sdl_stack_can_still_move(&g->stacks.stacks[i], g->current);
    for (int i = 0; i < REALMRUN_FRONTEND_HERO_POOL; i++) {
        const realmrun_hero *hero = &fs->hero_pool[i];
        if (fs->hero_sides[i] == g->current && hero->level > 0 &&
            (hero->ap > 0 || fs->levelup_pending[i]))
            (*out_hero_alerts)++;
    }
}

static void sdl_select_next_unmoved_stack(realmrun_frontend_session *fs,
                                          realmrun_hud_view_model *hud)
{
    if (!fs || !fs->opened || !hud) return;
    const realmrun_game *g = &fs->session.game;
    int cur_idx = hud->selected_stack_index;
    const realmrun_stack *cur = cur_idx >= 0 && cur_idx < REALMRUN_STACK_POOL
        ? &g->stacks.stacks[cur_idx] : NULL;
    int next_idx = -1;
    int start = cur_idx >= 0 && cur_idx < REALMRUN_STACK_POOL ? cur_idx + 1 : 0;
    for (int step = 0; step < REALMRUN_STACK_POOL; step++) {
        int i = (start + step) % REALMRUN_STACK_POOL;
        if (i == cur_idx) continue;
        const realmrun_stack *s = &g->stacks.stacks[i];
        if (!sdl_stack_can_still_move(s, g->current)) continue;
        next_idx = i;
        break;
    }
    if (next_idx < 0 && cur && sdl_stack_can_still_move(cur, g->current))
        next_idx = cur_idx;

    if (next_idx < 0) return;
    if (next_idx != cur_idx) {
        realmrun_frontend_focus_stack_hero(fs, next_idx);
        realmrun_hud_select_stack(hud, fs, next_idx);
    }
    const realmrun_stack *s = &g->stacks.stacks[next_idx];
    int tp = (int)(fs->view.tile_px ? fs->view.tile_px : 48u);
    int cx = (int)s->x * tp - fs->view.view_w / 2 + tp / 2;
    int cy = (int)s->y * tp - fs->view.view_h / 2 + tp / 2;
    realmrun_frontend_session_scroll(fs,
                                     cx - (int)fs->view.scroll_x,
                                     cy - (int)fs->view.scroll_y);
    sdl_restore_saved_goal_path(fs, hud);
}

static void sdl_group_or_cycle_tile_stacks(realmrun_frontend_session *fs,
                                           realmrun_hud_view_model *hud)
{
    if (!fs || !fs->opened || !hud) return;
    realmrun_game *g = &fs->session.game;
    int idx = hud->selected_stack_index;
    if (idx < 0 || idx >= REALMRUN_STACK_POOL) return;
    realmrun_stack *sel = &g->stacks.stacks[idx];
    if (!sel->used || sel->side != g->current || sel->count <= 0) return;

    int next = -1;
    int merged = 0;
    realmrun_move_cost_table mct;
    int slot0 = sdl_build_session_move_costs(fs, &mct);
    for (int step = 1; step < REALMRUN_STACK_POOL; step++) {
        int i = (idx + step) % REALMRUN_STACK_POOL;
        const realmrun_stack *other = &g->stacks.stacks[i];
        if (!other->used || other->side != g->current || other->count <= 0 ||
            other->x != sel->x || other->y != sel->y) continue;
        if (next < 0) next = i;
        int dst_base = sel->count;
        uint64_t src_gen = g->stacks.slot_gen[i];
        int src_count = other->count;
        if (sel->count + other->count <= REALMRUN_STACK_MAX_UNITS &&
            realmrun_game_merge_stacks(g, &mct, slot0, idx, i) == REALMRUN_OK) {
            hud->stack_has_goal[i] = 0u;
            g_goal_gen[i] = 0u;
            sdl_merge_stack_defer(fs, idx, dst_base, i, src_gen, src_count);
            merged = 1;
        }
    }
    if (merged) {
        hud->stack_has_goal[idx] = 0u;
        g_goal_gen[idx] = 0u;
        hud->path_len = 0;
        sdl_clear_subset_plot(idx);
        g_path_is_hover = 0;
        g_path_gen = 0u;
        hud->path_start = 0;
        hud->path_tiers_explicit = 0u;
        hud->sidebar_unit_sel_mask = 0xFFu;
        realmrun_frontend_focus_stack_hero(fs, idx);
    } else if (next >= 0) {
        realmrun_frontend_focus_stack_hero(fs, next);
        realmrun_hud_select_stack(hud, fs, next);
        sdl_restore_saved_goal_path(fs, hud);
    }
}

static void
sdl_center_capital_or_hero(realmrun_frontend_session *fs,
                            realmrun_hud_view_model *hud, realmrun_redraw *rd)
{
    if (!fs || !fs->opened || !hud) return;
    const realmrun_game *g = &fs->session.game;
    int first = -1;
    int hero = -1;
    for (int i = 0; i < REALMRUN_STACK_POOL && hero < 0; i++) {
        const realmrun_stack *s = &g->stacks.stacks[i];
        if (!s->used || s->side != g->current || s->count <= 0) continue;
        if (first < 0) first = i;
        for (int u = 0; u < s->count; u++) {
            if (realmrun_game_unit_hero_id(g, s->units[u].kind) >= 0) {
                hero = i;
                break;
            }
        }
    }

    const realmrun_city *city = NULL;
    if (hero < 0) {
        int cap_x = -1, cap_y = -1;
        if (fs->session.seats && g->current >= 0 &&
            g->current < fs->session.seats->side_count &&
            fs->session.seats->sides[g->current].has_capital) {
            cap_x = fs->session.seats->sides[g->current].capital_x;
            cap_y = fs->session.seats->sides[g->current].capital_y;
        }
        for (int i = 0; i < (int)g->cities.count; i++) {
            const realmrun_city *c = &g->cities.cities[i];
            if (!c->razed && c->side == g->current) {
                if (!city) city = c;
                if (cap_x >= (int)c->x && cap_x <= (int)c->x + 1 &&
                    cap_y >= (int)c->y && cap_y <= (int)c->y + 1) {
                    city = c;
                    break;
                }
            }
        }
    }

    int x, y;
    if (city) {
        x = city->x;
        y = city->y;
    } else {
        int idx = hero >= 0 ? hero : first;
        if (idx < 0) return;
        x = g->stacks.stacks[idx].x;
        y = g->stacks.stacks[idx].y;
        realmrun_frontend_focus_stack_hero(fs, idx);
        if (hud->selected_stack_index != idx) {
            sdl_cancel_march(fs, hud, rd);
            realmrun_hud_select_stack(hud, fs, idx);
            sdl_restore_saved_goal_path(fs, hud);
        } else if (!g_march.active) {
            realmrun_hud_select_stack(hud, fs, idx);
            sdl_restore_saved_goal_path(fs, hud);
        }
    }
    int tp = (int)(fs->view.tile_px ? fs->view.tile_px : 48u);
    int center_offset = city ? tp : tp / 2;
    int cx = x * tp - fs->view.view_w / 2 + center_offset;
    int cy = y * tp - fs->view.view_h / 2 + center_offset;
    realmrun_frontend_session_scroll(fs,
                                     cx - (int)fs->view.scroll_x,
                                     cy - (int)fs->view.scroll_y);
}

static int sdl_dir_from_delta(int dx, int dy)
{
    if (dx == 0  && dy < 0)  return 0; /* N */
    if (dx > 0   && dy < 0)  return 1; /* NE */
    if (dx > 0   && dy == 0) return 2; /* E */
    if (dx > 0   && dy > 0)  return 3; /* SE */
    if (dx == 0  && dy > 0)  return 4; /* S */
    if (dx < 0   && dy > 0)  return 5; /* SW */
    if (dx < 0   && dy == 0) return 6; /* W */
    if (dx < 0   && dy < 0)  return 7; /* NW */
    return 4;
}

/* --- Gameplay SFX bank (audit item P0-WIRE-SFX) --------------------------
 * One slot per realmrun_sfx_event, lazily loaded from the audio VFS as
 * `sounds/<name>.wav` (?) - native placeholder names; the original sound-set
 * mapping is unmeasured (LEGAL.md clean-room), so a missing or unparsable
 * file only marks the slot missing and the event stays silent. The bank owns
 * the PCM buffer (realmrun_sound does not), lives for the whole run and is
 * freed with the other globals at loop exit. */
static const char *const g_sfx_paths[REALMRUN_SFX_COUNT][6] = {
    [REALMRUN_SFX_COMBAT] = {
        "sounds/combat.wav", "sets/fantasy/warsnd0.wav", "sets/fantasy/arrows.wav"
    },
    [REALMRUN_SFX_RUIN_SEARCH] = {"sounds/ruin.wav", "fx/ruin.wav"},
    [REALMRUN_SFX_CITY_CAPTURE] = {"sounds/capture.wav"},
    [REALMRUN_SFX_QUEST_DONE] = {"sounds/quest.wav"},
    [REALMRUN_SFX_LEVELUP] = {"sounds/levelup.wav"},
    [REALMRUN_SFX_COMBAT_ATT_HIT] = {"fx/atthit.wav", "fx/atthit2.wav", "sounds/combat.wav"},
    [REALMRUN_SFX_COMBAT_DEF_HIT] = {"fx/defhit.wav", "fx/defhit2.wav", "sounds/combat.wav"},
    [REALMRUN_SFX_COMBAT_ATT_DEAD] = {
        "fx/attdead.wav", "sets/fantasy/aagh.wav", "sounds/combat.wav"
    },
    [REALMRUN_SFX_COMBAT_DEF_DEAD] = {
        "fx/defdead.wav", "sets/fantasy/aagh.wav", "sounds/combat.wav"
    },
    [REALMRUN_SFX_MOVE_LAND] = {
        "sets/fantasy/mvsnd0.wav", "sets/fantasy/mvsnd1.wav", "sets/fantasy/mvsnd2.wav"
    },
    [REALMRUN_SFX_MOVE_WATER] = {"fx/splash.wav"},
    [REALMRUN_SFX_RUIN_OK] = {"fx/ruinok.wav", "fx/ruin.wav", "sounds/ruin.wav"},
    [REALMRUN_SFX_RUIN_DIE] = {"fx/ruindie.wav", "fx/ruin.wav", "sounds/ruin.wav"},
    [REALMRUN_SFX_SPELL_CAST] = {"fx/spell.wav"},
    [REALMRUN_SFX_SPELL_DISPEL] = {"fx/dispel.wav", "fx/spell.wav"},
    [REALMRUN_SFX_SPELL_BANISH] = {"fx/banish.wav", "fx/spell.wav"},
    [REALMRUN_SFX_SPELL_SHATTER] = {"fx/shatter.wav", "fx/spell.wav"},
    [REALMRUN_SFX_CITY_RAZE] = {"sets/fantasy/aagh.wav", "sounds/capture.wav"},
    [REALMRUN_SFX_TURN_START] = {"fx/turn.wav", "fx/timebeep.wav"},
    [REALMRUN_SFX_TURN_END] = {"fx/endturn.wav", "fx/timebeep.wav"},
    [REALMRUN_SFX_UI_CLICK] = {"fx/timebeep.wav"},
    [REALMRUN_SFX_VICTORY] = {"sets/fantasy/warsnd0.wav", "sounds/capture.wav"},
    [REALMRUN_SFX_DEFEAT] = {"sets/fantasy/aagh.wav", "sounds/combat.wav"},
};

typedef struct {
    uint8_t      *pcm;   /* VFS-read WAV file backing snd.pcm; NULL until loaded */
    realmrun_sound snd;
    uint8_t       state; /* 0 = untried, 1 = loaded, 2 = missing/unplayable */
} sdl_sfx_slot;

static sdl_sfx_slot g_sfx_bank[REALMRUN_SFX_COUNT];

/* Frees the bank's PCM buffers. Any live voices still reference them, and
 * the audio callback may be mixing on another thread: lock the device so the
 * callback cannot run, stop every voice (drops the references), then free
 * under the same lock - no use-after-free window. */
static void sdl_sfx_bank_free(realmrun_sdl_audio *a)
{
    if (a && a->dev)
        SDL_LockAudioDevice(a->dev);
    if (a)
        realmrun_mixer_stop_all(&a->mixer);
    for (int ev = 0; ev < REALMRUN_SFX_COUNT; ev++) {
        free(g_sfx_bank[ev].pcm);
        memset(&g_sfx_bank[ev], 0, sizeof(g_sfx_bank[ev]));
    }
    if (a && a->dev)
        SDL_UnlockAudioDevice(a->dev);
}

/* First trigger loads (or permanently gives up on) the event's sound; every
 * trigger plays at most one voice, so an AI storm queuing many combats in one
 * frame still costs a single voice. */
static void sdl_sfx_trigger(realmrun_sdl_audio *a, realmrun_sfx_event ev)
{
    if (!a || !a->vfs || (int)ev < 0 || ev >= REALMRUN_SFX_COUNT) return;
    sdl_sfx_slot *s = &g_sfx_bank[ev];
    if (s->state == 0u) {
        s->state = 2u; /* pessimistic: only a full load flips it to 1 */
        for (const char *const *path = g_sfx_paths[ev]; *path; path++) {
            uint8_t *buf = NULL;
            size_t len = 0;
            if (realmrun_vfs_read_file(a->vfs, *path, &buf, &len) != REALMRUN_OK || !buf)
                continue;
            realmrun_wav wav;
            if (realmrun_wav_parse(buf, len, &wav) == REALMRUN_OK &&
                realmrun_sound_from_wav(&wav, &s->snd) == REALMRUN_OK) {
                s->pcm = buf;
                s->state = 1u;
                break;
            }
            free(buf);
        }
    }
    if (s->state == 1u)
        (void)realmrun_sdl_audio_play_sfx(a, &s->snd, REALMRUN_VOL_UNITY, 0);
}

/* Drains the session's pending SFX events once per frame (P0-WIRE-SFX). */
static void sdl_sfx_pump(realmrun_sdl_loop_opts *opts)
{
    if (!opts || !opts->audio || !opts->session || !opts->session->opened) return;
    for (int ev = 0; ev < REALMRUN_SFX_COUNT; ev++) {
        if (realmrun_frontend_poll_sfx(opts->session, (realmrun_sfx_event)ev) > 0)
            sdl_sfx_trigger(opts->audio, (realmrun_sfx_event)ev);
    }
}

static void sdl_check_city_capture_at(realmrun_frontend_session *fs,
                                      realmrun_hud_view_model *hud,
                                      int cur_side, int nx, int ny)
{
    if (!fs || !fs->opened) return;
    realmrun_game *g = &fs->session.game;
    for (int ci = 0; ci < (int)g->cities.count; ci++) {
        const realmrun_city *c = &g->cities.cities[ci];
        if (c->razed || c->side == cur_side) continue;
        if (nx >= (int)c->x && nx <= (int)c->x + 1 &&
            ny >= (int)c->y && ny <= (int)c->y + 1) {
            int defended = 0;
            for (int si = 0; si < REALMRUN_STACK_POOL; si++) {
                const realmrun_stack *st = &g->stacks.stacks[si];
                if (!st->used || st->count <= 0 || st->side == cur_side) continue;
                if ((int)st->x >= (int)c->x && (int)st->x <= (int)c->x + 1 &&
                    (int)st->y >= (int)c->y && (int)st->y <= (int)c->y + 1) {
                    defended = 1;
                    break;
                }
            }
            if (!defended && !g->cities.cities[ci].razed) {
                /* The capture decision is turn-blocking: it yields only to an
                 * already-pending capture. Any other open modal (e.g. the
                 * collected-item popup -- the item itself is already picked
                 * up) is replaced by it; a full modal queue is a documented
                 * follow-up (P2-CITYOPS-UI-GATE). */
                int human = hud &&
                    hud->dialog.kind != REALMRUN_HUD_MODAL_CITY_CAPTURE &&
                    ((fs->ai_mask >> (unsigned)cur_side) & 1u) == 0;
                if (human) {
                    /* P1-CITY-OPS: the human player picks the capture
                     * disposition (occupy / pillage / sack, FORMATS S-M4-02)
                     * in a modal; BACK there defaults to occupy. */
                    memset(&hud->dialog, 0, sizeof(hud->dialog));
                    hud->dialog.kind = REALMRUN_HUD_MODAL_CITY_CAPTURE;
                    hud->dialog.city_index = ci;
                    hud->dialog.target_side = cur_side;
                    hud->dialog.selected_button = 0; /* OCCUPY */
                } else {
                    /* AI (or a second capture while a modal is up): occupy
                     * directly -- the measured Wine Run 1 AI occupied 11 of 12
                     * captures; the raze/pillage/sack threshold is (?). */
                    if (realmrun_game_capture_city_disposition(
                            g, ci, cur_side, REALMRUN_CAPTURE_OCCUPY,
                            NULL) == REALMRUN_OK)
                        realmrun_frontend_notify_sfx(fs,
                                                      REALMRUN_SFX_CITY_CAPTURE);
                    if (((fs->ai_mask >> (unsigned)cur_side) & 1u) != 0 &&
                        g->cities.cities[ci].selected < 0 &&
                        g->cities.cities[ci].prod_count > 0) {
                        (void)realmrun_game_select_production(g, ci, 0);
                    }
                }
            }
        }
    }
}

static int sdl_build_session_move_costs(const realmrun_frontend_session *fs,
                                        realmrun_move_cost_table *t)
{
    realmrun_move_cost_table_neutral(t);
    if (!fs || !fs->opened || !fs->scn)
        return 0;
    size_t tlen = 0;
    const uint8_t *trn = realmrun_scenario_blob(fs->scn, REALMRUN_SCN_TERRAIN, &tlen);
    /* Real TERRAIN.DAT movement layer (audit P1-MOVE-DATA): the type-tag
     * table (count@0, tags 9-byte-spaced from offset 6) bounds which slots
     * are enterable and the flying capability token @443 gates flyers —
     * all read from the file's own tables in the core builder. The
     * per-type x per-move-type cost matrix stays (?) (S-M4-01e), so
     * enterable terrain carries the documented placeholder cost; the
     * former hard-coded 2/3/4 cost cells are gone (per-type blocking
     * semantics are interpreted in the core builder until the real 0xFF
     * tail masks are measured (?)). */
    return realmrun_move_cost_table_from_terrain(t, trn, tlen);
}

static void sdl_blit_pcx_magenta_key(game_fb *fb, int dst_x, int dst_y,
                                     const realmrun_pcx *pcx,
                                     int src_x, int src_y, int src_w, int src_h,
                                     int scale)
{
    if (!fb || !pcx || !pcx->pixels || src_w <= 0 || src_h <= 0 || scale <= 0)
        return;
    if (src_x < 0 || src_y < 0 ||
        src_x + src_w > (int)pcx->width ||
        src_y + src_h > (int)pcx->height)
        return;

    uint8_t lut[256];
    uint8_t key[256];
    memset(key, 0, sizeof(key));
    key[11] = 1;
    if (src_w < (int)pcx->width || src_h < (int)pcx->height) {
        key[pcx->pixels[0]] = 1;
        /* In sprite-grid sheets (CMBTPICS.PCX, KILLPICS.PCX), index 14 (191,0,0)
         * is the cell-border grid marker and must be keyed out. */
        if (pcx->palette[3 * 14 + 0] == 191 &&
            pcx->palette[3 * 14 + 1] == 0 &&
            pcx->palette[3 * 14 + 2] == 0) {
            key[14] = 1;
        }
    }
    for (int i = 0; i < 256; i++) {
        uint8_t r = pcx->palette[3 * i + 0];
        uint8_t g = pcx->palette[3 * i + 1];
        uint8_t b = pcx->palette[3 * i + 2];
        if ((r >= 248 && g <= 8 && b >= 248) ||
            (r <= 20 && g >= 248 && b <= 20))
            key[i] = 1;
        lut[i] = sdl_nearest_rgb(fb->palette, r, g, b);
    }

    for (int ry = 0; ry < src_h; ry++) {
        const uint8_t *srow = pcx->pixels + (size_t)(src_y + ry) * pcx->width + (size_t)src_x;
        for (int sy = 0; sy < scale; sy++) {
            int dy = dst_y + ry * scale + sy;
            if (dy < 0 || dy >= fb->h) continue;
            uint8_t *drow = fb->pixels + (size_t)dy * (size_t)fb->w;
            for (int rx = 0; rx < src_w; rx++) {
                uint8_t idx = srow[rx];
                if (key[idx]) continue;
                uint8_t out_c = lut[idx];
                for (int sx = 0; sx < scale; sx++) {
                    int dx = dst_x + rx * scale + sx;
                    if (dx >= 0 && dx < fb->w)
                        drow[dx] = out_c;
                }
            }
        }
    }
}

/* Blit the 47x47 unit slot icon from ARMY/<stem>.PCX (1, 161, 47, 47) or the
 * green-outlined active icon (49, 161, 47, 47) using the side's team-colour LUT. */
static void sdl_blit_combat_slot_icon(game_fb *fb, int dst_x, int dst_y,
                                      const realmrun_pcx *u_art,
                                      const uint8_t lut[256],
                                      const uint8_t key[256],
                                      int highlighted,
                                      uint8_t highlight_c)
{
    if (!fb || !u_art || !u_art->pixels || !lut || !key)
        return;
    int src_x = (highlighted && (int)u_art->width >= 96) ? 49 : 1;
    int src_y = 161;
    int src_w = 47, src_h = 47;
    if (src_x + src_w > (int)u_art->width || src_y + src_h > (int)u_art->height)
        return;

    for (int ry = 0; ry < src_h; ry++) {
        const uint8_t *srow = u_art->pixels + (size_t)(src_y + ry) * u_art->width + (size_t)src_x;
        int dy = dst_y + ry;
        if (dy < 0 || dy >= fb->h) continue;
        uint8_t *drow = fb->pixels + (size_t)dy * (size_t)fb->w;
        for (int rx = 0; rx < src_w; rx++) {
            uint8_t idx = srow[rx];
            if (highlighted && idx == 12) {
                int dx = dst_x + rx;
                if (dx >= 0 && dx < fb->w)
                    drow[dx] = highlight_c;
                continue;
            }
            if (key[idx] || idx == 11 || idx == 12 || idx == 13 || idx == 14)
                continue;
            int dx = dst_x + rx;
            if (dx >= 0 && dx < fb->w)
                drow[dx] = lut[idx];
        }
    }
}

/* Blit the 48x48 directional animated unit sprite from ARMY/<stem>.PCX:
 * 8 direction columns starting at x = 129 + dir * 49,
 * 4 animation rows starting at y = 1 + anim * 49, using the side's team-colour LUT. */
static void sdl_blit_combat_duel_figure(game_fb *fb, int dst_x, int dst_y,
                                        const realmrun_pcx *u_art,
                                        const uint8_t lut[256],
                                        const uint8_t key[256],
                                        int dir_col, int anim_row_idx, int scale)
{
    if (!fb || !u_art || !u_art->pixels || !lut || !key || scale <= 0)
        return;
    int dir = dir_col & 7;
    int anim = anim_row_idx & 3;
    int src_x = ((int)u_art->width >= 520)
                    ? (129 + dir * 49)
                    : (((int)u_art->width >= 177) ? 129 : 1);
    int src_y = ((int)u_art->width >= 177 && (int)u_art->height >= 196)
                    ? (1 + anim * 49)
                    : 161;
    int src_w = (src_x >= 129) ? 48 : 47;
    int src_h = (src_x >= 129) ? 48 : 47;
    if (src_x + src_w > (int)u_art->width || src_y + src_h > (int)u_art->height)
        return;

    for (int ry = 0; ry < src_h; ry++) {
        const uint8_t *srow = u_art->pixels + (size_t)(src_y + ry) * u_art->width + (size_t)src_x;
        for (int sy = 0; sy < scale; sy++) {
            int dy = dst_y + ry * scale + sy;
            if (dy < 0 || dy >= fb->h) continue;
            uint8_t *drow = fb->pixels + (size_t)dy * (size_t)fb->w;
            for (int rx = 0; rx < src_w; rx++) {
                uint8_t idx = srow[rx];
                if (key[idx] || idx == 11 || idx == 12 || idx == 13 || idx == 14)
                    continue;
                uint8_t out_c = lut[idx];
                for (int sx = 0; sx < scale; sx++) {
                    int dx = dst_x + rx * scale + sx;
                    if (dx >= 0 && dx < fb->w)
                        drow[dx] = out_c;
                }
            }
        }
    }
}

static void sdl_side_display_name(const realmrun_frontend_session *fs,
                                  int side, char *out, size_t cap)
{
    if (!out || cap == 0) return;
    if (side <= 0) {
        snprintf(out, cap, "NEUTRAL GARRISON");
        return;
    }
    if (fs && fs->session.seats && side < fs->session.seats->side_count &&
        fs->session.seats->sides[side].name[0]) {
        snprintf(out, cap, "%.20s", fs->session.seats->sides[side].name);
    } else if (fs && fs->scn) {
        const realmrun_sides *sides = realmrun_scenario_sides(fs->scn);
        realmrun_side_record srec;
        if (sides && realmrun_sides_get(sides, (size_t)side, &srec) == REALMRUN_OK &&
            srec.name[0]) {
            snprintf(out, cap, "%.20s", srec.name);
        } else {
            snprintf(out, cap, "SIDE %d", side);
        }
    } else {
        snprintf(out, cap, "SIDE %d", side);
    }
    for (char *p = out; *p; p++)
        if (*p >= 'a' && *p <= 'z') *p = (char)(*p - 32);
}

typedef struct {
    const realmrun_game *game;
    const realmrun_hud_view_model *hud;
} sdl_panel_names;

static const char *sdl_panel_unit_name(uint8_t kind, void *user)
{
    const sdl_panel_names *names = user;
    int hero = realmrun_game_unit_hero_id(names->game, kind);
    if (hero >= 0)
        return names->game->heroes[hero].name;
    return kind < REALMRUN_HUD_MAX_UNIT_KINDS ? names->hud->unit_kind_name[kind] : NULL;
}

static uint64_t sdl_panel_hash_bytes(uint64_t hash, const void *data, size_t size)
{
    const unsigned char *bytes = data;
    for (size_t i = 0; i < size; ++i)
        hash = (hash ^ bytes[i]) * UINT64_C(1099511628211);
    return hash;
}

static uint64_t sdl_panel_hash_name(uint64_t hash, const char *name)
{
    if (!name) name = "";
    return sdl_panel_hash_bytes(hash, name, strlen(name) + 1);
}

static uint64_t sdl_units_panel_hash(uint64_t hash, const realmrun_stack *s, int viewer_side,
                                     const char *side_name, sdl_panel_names *names, rr_units_stats *stats)
{
    const realmrun_game *game = names->game;
    if (!s) {
        const uint32_t marker = 0;
        hash = sdl_panel_hash_bytes(hash, &marker, sizeof marker);
        hash = sdl_panel_hash_name(hash, side_name);
        int current = game->current;
        const uint32_t turn[] = {game->turn, current};
        hash = sdl_panel_hash_bytes(hash, turn, sizeof turn);
        if (current >= 0 && current < REALMRUN_GAME_MAX_SIDES && current < game->side_count &&
            (viewer_side == current || viewer_side == -1)) {
            int side_cities = realmrun_game_side_city_count(game, current);
            int side_stacks = g_panel_protocol.primed ? g_panel_protocol.side_stacks[current] :
                              realmrun_game_side_stack_count(game, current);
            stats->has_side_counts = 1;
            stats->side_cities = side_cities;
            stats->side_stacks = side_stacks;
            const uint32_t counts[] = {(uint32_t)game->sides[current].treasury,
                                       (uint32_t)side_cities,
                                       (uint32_t)side_stacks};
            hash = sdl_panel_hash_bytes(hash, counts, sizeof counts);
        }
        return hash;
    }

    /* Match the disclosure rules in rr_sidepanel_draw_units. */
    int valid_viewer = viewer_side >= 0 && viewer_side < REALMRUN_GAME_MAX_SIDES &&
                       viewer_side < game->side_count;
    int full = viewer_side == -1 || (valid_viewer &&
               (viewer_side == s->side || realmrun_game_sides_allied(game, viewer_side, s->side)));
    int visible = full || (valid_viewer &&
                  realmrun_fog_visible(&game->fog, viewer_side, s->x, s->y) &&
                  realmrun_game_stack_visible_to(game, s, viewer_side, 0));
    if (!visible) {
        const uint32_t unknown = 1;
        return sdl_panel_hash_bytes(hash, &unknown, sizeof unknown);
    }
    const uint32_t marker = 2;
    hash = sdl_panel_hash_bytes(hash, &marker, sizeof marker);
    hash = sdl_panel_hash_bytes(hash, &full, sizeof full);
    hash = sdl_panel_hash_name(hash, side_name);
    const uint32_t stack[] = {s->side, s->x, s->y, s->count};
    hash = sdl_panel_hash_bytes(hash, stack, sizeof stack);
    if (full) {
        hash = sdl_panel_hash_bytes(hash, &s->move_type, sizeof s->move_type);
        for (int i = 0; i < s->count && i < REALMRUN_STACK_MAX_UNITS; ++i) {
            const realmrun_unit *u = &s->units[i];
            realmrun_combat_unit cu;
            realmrun_game_combat_unit_for_unit(game, u, &cu);
            stats->strength[i] = cu.strength;
            stats->hits[i] = cu.hits;
            ++stats->unit_count;
            const uint32_t unit[] = {u->kind, u->move_points, u->move_max, u->blessed,
                                     u->medal_rank, cu.strength, cu.hits};
            hash = sdl_panel_hash_bytes(hash, unit, sizeof unit);
            hash = sdl_panel_hash_name(hash, sdl_panel_unit_name(u->kind, names));
        }
    }
    return hash;
}

static void sdl_remember_current_human(const realmrun_frontend_session *fs)
{
    const realmrun_game *game = &fs->session.game;
    int current = game->current;
    if (current > 0 && current < game->side_count && game->sides[current].active &&
        !sdl_is_side_ai(fs, current))
        last_human_side = current;
}

static void sdl_draw_side_panels(SDL_Renderer *ren, const game_fb *fb,
                                  const realmrun_frontend_session *fs,
                                  const realmrun_hud_view_model *hud,
                                  int out_w, int out_h, const SDL_Rect *dst,
                                  const realmrun_net_mp *net)
{
    if (!fs || !fs->opened)
        return;
    const realmrun_game *game = &fs->session.game;
    if (fs != g_panel_proto_fs) {
        sdl_reset_side_panels();
        g_panel_proto_fs = fs;
    }
    if (game->turn < g_panel_protocol.last_turn ||
        game->conquest_seq < g_panel_protocol.last_conquest_seq) {
        rr_protocol_reset(&g_panel_protocol);
        /* Observation can immediately reuse the old log's generation. */
        g_game_panel_ready[1] = 0;
    }
    int viewer_side = net->local_side;
    if (net->mode == REALMRUN_NET_NONE) {
        sdl_remember_current_human(fs);
        viewer_side = last_human_side;
        if (viewer_side < 1 || viewer_side >= game->side_count ||
            !game->sides[viewer_side].active || sdl_is_side_ai(fs, viewer_side)) {
            viewer_side = REALMRUN_GAME_MAX_SIDES;
            for (int i = 1; i < game->side_count; ++i) {
                if (game->sides[i].active && !sdl_is_side_ai(fs, i)) {
                    viewer_side = i;
                    break;
                }
            }
        }
    }
    if (viewer_side < 1 || viewer_side >= game->side_count ||
        !game->sides[viewer_side].active || sdl_is_side_ai(fs, viewer_side))
        viewer_side = REALMRUN_GAME_MAX_SIDES;
    if (viewer_side < REALMRUN_GAME_MAX_SIDES) {
        char side_labels[REALMRUN_GAME_MAX_SIDES][32];
        const char *side_names[REALMRUN_GAME_MAX_SIDES];
        for (int i = 0; i < REALMRUN_GAME_MAX_SIDES; ++i) {
            sdl_side_display_name(fs, i, side_labels[i], sizeof side_labels[i]);
            side_names[i] = side_labels[i];
        }
        rr_protocol_observe(&g_panel_protocol, game, side_names, viewer_side);
    } else if (g_panel_protocol.primed || g_panel_protocol.count) {
        rr_protocol_reset(&g_panel_protocol);
        g_game_panel_ready[1] = 0;
    }

    rr_rect left, right;
    int scale;
    if (g_rotation != REALMRUN_ROT_0 || !g_active_options.side_panels ||
        (int64_t)out_w * 3 <= (int64_t)out_h * 4 ||
        !rr_sidepanel_layout(out_w, out_h, dst->x, dst->y, dst->w, dst->h,
                             &left, &right, &scale))
        return;

    int selected = hud->selected_stack_index;
    if (selected < 0 || selected >= REALMRUN_STACK_POOL || !game->stacks.stacks[selected].used)
        selected = -1;
    const realmrun_stack *s = selected >= 0 ? &game->stacks.stacks[selected] : NULL;
    int current = game->current;
    uint8_t side_rgb[REALMRUN_GAME_MAX_SIDES][3];
    for (int i = 0; i < REALMRUN_GAME_MAX_SIDES; ++i) {
        if (i < game->side_count)
            memcpy(side_rgb[i], fb->palette + 3u * hud->side_colour[i], sizeof side_rgb[i]);
        else
            memset(side_rgb[i], 144, sizeof side_rgb[i]);
    }
    sdl_panel_names unit_names = {game, hud};
    sdl_pixel_texture *panels[] = {&g_panel_left, &g_panel_right};
    const rr_rect rects[] = {left, right};
    for (int i = 0; i < 2; i++) {
        sdl_pixel_texture *panel = panels[i];
        rr_rect r = rects[i];
        int pw = r.w / scale, ph = r.h / scale;
        SDL_Rect dest = {r.x, r.y, r.w, r.h};
        int texture_ready = g_game_panel_ready[i] && g_game_panel_ren[i] == ren &&
                            g_game_panel_w[i] == pw && g_game_panel_h[i] == ph &&
                            g_game_panel_ep[i] == g_panel_episode_gen;
        const uint32_t size[] = {pw, ph};
        uint64_t key = sdl_panel_hash_bytes(UINT64_C(14695981039346656037), size, sizeof size);
        key = sdl_panel_hash_bytes(key, &g_panel_episode_gen, sizeof g_panel_episode_gen);
        key = sdl_panel_hash_bytes(key, side_rgb, sizeof side_rgb);
        char side_label[32];
        const char *side_name = NULL;
        rr_units_stats stats = {0};
        if (i == 0) {
            int side = s ? s->side : current;
            if (side >= 0 && side < REALMRUN_GAME_MAX_SIDES) {
                sdl_side_display_name(fs, side, side_label, sizeof side_label);
                side_name = side_label;
            }
            key = sdl_units_panel_hash(key, s, viewer_side, side_name, &unit_names, &stats);
        } else {
            const uint32_t log[] = {g_panel_protocol.generation, g_panel_protocol.count,
                                    g_panel_protocol.head, viewer_side,
                                    g_panel_protocol.last_viewer, g_panel_protocol.last_turn,
                                    g_panel_protocol.last_current};
            key = sdl_panel_hash_bytes(key, log, sizeof log);
            for (int j = 0; j < g_panel_protocol.count && j < RR_PROTO_LINES; ++j) {
                int ring_idx = (g_panel_protocol.head + RR_PROTO_LINES - 1 - j) % RR_PROTO_LINES;
                key = sdl_panel_hash_bytes(key, &g_panel_protocol.side[ring_idx],
                                           sizeof g_panel_protocol.side[ring_idx]);
                key = sdl_panel_hash_bytes(key, &g_panel_protocol.round[ring_idx],
                                           sizeof g_panel_protocol.round[ring_idx]);
                key = sdl_panel_hash_name(key, g_panel_protocol.text[ring_idx]);
            }
        }
        if (!texture_ready || g_game_panel_hash[i] != key) {
            g_setup_panel_ready[i] = g_game_panel_ready[i] = 0;
            if (!sdl_pixel_texture_prepare(panel, ren, pw, ph,
                                           SDL_PIXELFORMAT_ABGR8888, SDL_ScaleModeNearest))
                continue;
            if (i == 0) {
                rr_sidepanel_draw_units_ex(panel->pixels, pw, ph, game, selected, viewer_side,
                                           side_name, sdl_panel_unit_name, &unit_names, side_rgb, &stats);
            } else {
                rr_sidepanel_draw_protocol(panel->pixels, pw, ph, &g_panel_protocol, side_rgb);
            }
            if (SDL_UpdateTexture(panel->texture, NULL, panel->pixels, pw * 4) != 0)
                continue;
            g_game_panel_ren[i] = ren;
            g_game_panel_w[i] = pw;
            g_game_panel_h[i] = ph;
            g_game_panel_hash[i] = key;
            g_game_panel_ep[i] = g_panel_episode_gen;
            g_game_panel_ready[i] = 1;
        }
        SDL_RenderCopy(ren, panel->texture, NULL, &dest);
    }
}

static void sdl_fb_text_outlined(game_fb *fb, int x, int y,
                                 const char *s, uint8_t fg, uint8_t out_col)
{
    if (!fb || !fb->pixels || !s) return;
    realmrun_hud_font_text(fb->pixels, fb->w, fb->h, fb->w, x - 1, y,     s, out_col);
    realmrun_hud_font_text(fb->pixels, fb->w, fb->h, fb->w, x + 1, y,     s, out_col);
    realmrun_hud_font_text(fb->pixels, fb->w, fb->h, fb->w, x,     y - 1, s, out_col);
    realmrun_hud_font_text(fb->pixels, fb->w, fb->h, fb->w, x,     y + 1, s, out_col);
    realmrun_hud_font_text(fb->pixels, fb->w, fb->h, fb->w, x + 1, y + 1, s, out_col);
    realmrun_hud_font_text(fb->pixels, fb->w, fb->h, fb->w, x,     y,     s, fg);
}

static void sdl_resolve_combat_unit_art(const game_fb *fb,
                                        const realmrun_frontend_session *fs,
                                        const realmrun_hud_view_model *hud,
                                        const realmrun_stack *st_pre,
                                        int u_idx, int side,
                                        const realmrun_pcx *def_art,
                                        const uint8_t *def_lut,
                                        const uint8_t *def_key,
                                        uint8_t out_hero_lut[256],
                                        const realmrun_pcx **out_art,
                                        const uint8_t **out_lut,
                                        const uint8_t **out_key,
                                        const char **out_hero_name)
{
    *out_art = def_art;
    *out_lut = def_lut;
    *out_key = def_key;
    if (out_hero_name)
        *out_hero_name = NULL;
    if (!fb || !fs || !hud || !st_pre || u_idx < 0 || u_idx >= st_pre->count)
        return;
    uint16_t k = st_pre->units[u_idx].kind;
    const realmrun_pcx *hart = NULL;
    const uint8_t *hlut = def_lut;
    const uint8_t *hkey = def_key;
    if (k < REALMRUN_GAME_HERO_KIND_BASE) {
        if (out_hero_name) {
            if (k < REALMRUN_HUD_MAX_UNIT_KINDS &&
                hud->unit_kind_name[k] && hud->unit_kind_name[k][0])
                *out_hero_name = hud->unit_kind_name[k];
            else if (fs->session.game.arms &&
                     (size_t)k < fs->session.game.arm_count &&
                     fs->session.game.arms[k].name[0])
                *out_hero_name = fs->session.game.arms[k].name;
        }
        if (k < REALMRUN_HUD_MAX_UNIT_KINDS) {
            hart = hud->unit_kind_art[k];
            if (hud->unit_kind_lut)
                hlut = hud->unit_kind_lut[k];
            else if (hud->unit_kind_has_fallback_lut[k])
                hlut = hud->unit_kind_fallback_lut[k];
            hkey = hud->unit_kind_key ? hud->unit_kind_key[k]
                                      : hud->unit_kind_fallback_key[k];
        }
    } else {
        int hid = (int)(k - REALMRUN_GAME_HERO_KIND_BASE);
        if (hid < 0 || hid >= REALMRUN_FRONTEND_HERO_POOL)
            return;
        const realmrun_hero *h = &fs->hero_pool[hid];
        if (out_hero_name && h->name[0])
            *out_hero_name = h->name;
        int hidx = h->her_index;
        if (hidx < 0 || hidx >= REALMRUN_HUD_MAX_HER_ART)
            hidx = 0;
        int fem = fs->hero_female[hid] ? 1 : 0;
        hart = fem ? hud->hero_female_art[hidx] : hud->hero_male_art[hidx];
        hlut = fem ? hud->hero_female_lut[hidx] : hud->hero_male_lut[hidx];
        hkey = fem ? hud->hero_female_key[hidx] : hud->hero_male_key[hidx];
        if (!hart || !hart->pixels) {
            hart = hud->hero_male_art[hidx];
            hlut = hud->hero_male_lut[hidx];
            hkey = hud->hero_male_key[hidx];
        }
    }
    if (!hart || !hart->pixels)
        return;

    if (hlut)
        memcpy(out_hero_lut, hlut, 256);
    else
        for (int i = 0; i < 256; i++)
            out_hero_lut[i] = (uint8_t)i;
    static const uint8_t k_team_rgb[9][3] = {
        { 235, 235, 235 }, { 245, 210,  40 }, { 235, 130,  25 },
        { 215,  40,  40 }, {  45, 185,  60 }, {  50, 115, 235 },
        {  65, 205, 225 }, {  80,  80,  95 }, { 165, 160, 150 }
    };
    unsigned slot = (side >= 1 && side < REALMRUN_GAME_MAX_SIDES) ? hud->side_shield_slot[side] : 8u;
    if (slot > 8u) slot = 8u;
    for (int i = 32; i < 48; i++) {
        int lum = (int)hart->palette[3 * i + 2];
        if (hart->palette[3 * i + 0] > lum) lum = hart->palette[3 * i + 0];
        if (hart->palette[3 * i + 1] > lum) lum = hart->palette[3 * i + 1];
        if (lum < 48) lum = 48;
        int rr = ((int)k_team_rgb[slot][0] * lum) / 220;
        int gg = ((int)k_team_rgb[slot][1] * lum) / 220;
        int bb = ((int)k_team_rgb[slot][2] * lum) / 220;
        if (rr > 255) rr = 255;
        if (gg > 255) gg = 255;
        if (bb > 255) bb = 255;
        out_hero_lut[i] = sdl_nearest_rgb(fb->palette,
                                          (uint8_t)rr, (uint8_t)gg, (uint8_t)bb);
    }
    *out_art = hart;
    *out_lut = out_hero_lut;
    *out_key = hkey;
}

static int sdl_is_side_ai(const realmrun_frontend_session *fs, int side);

static void sdl_music_rotate_if_eof(realmrun_sdl_audio *audio)
{
    if (audio && audio->dev && audio->vfs) {
        SDL_LockAudioDevice(audio->dev);
        int need_rotate = (!audio->music.loop && !audio->music.playing &&
                           audio->music.eof && audio->music.track >= 1);
        int cur_track = audio->music.track;
        int dev_rate = audio->music.device_rate;
        int paused = audio->music.paused;
        SDL_UnlockAudioDevice(audio->dev);
        if (need_rotate) {
            realmrun_music next_m;
            realmrun_music old_m;
            int swapped = 0;
            realmrun_music_init(&next_m, dev_rate);
            realmrun_music_set_paused(&next_m, paused);
            int next_t = cur_track;
            for (int attempts = 0; attempts < 20; attempts++) {
                next_t = (next_t >= 20 || next_t < 1) ? 1 : next_t + 1;
                if (realmrun_music_play(&next_m, audio->vfs, next_t, 0) == REALMRUN_OK)
                    break;
            }
            SDL_LockAudioDevice(audio->dev);
            if (!audio->music.loop && !audio->music.playing &&
                audio->music.eof && audio->music.track == cur_track) {
                if (next_m.playing) {
                    old_m = audio->music;
                    audio->music = next_m;
                    swapped = 1;
                } else {
                    audio->music.eof = 0;
                }
            }
            SDL_UnlockAudioDevice(audio->dev);
            realmrun_music_stop(swapped ? &old_m : &next_m);
        }
    }
}

static int sdl_ai_speed_effective(void)
{
    SDL_PumpEvents();
    return SDL_GetKeyboardState(NULL)[SDL_SCANCODE_SPACE] ?
        REALMRUN_AI_SPEED_INSTANT : g_active_options.ai_speed;
}

static int sdl_ai_delay_ms(int delay_ms, int speed)
{
    if (delay_ms <= 0 || speed == REALMRUN_AI_SPEED_INSTANT)
        return 0;
    if (speed == REALMRUN_AI_SPEED_2X)
        delay_ms /= 2;
    else if (speed == REALMRUN_AI_SPEED_4X)
        delay_ms /= 4;
    return delay_ms > 0 ? delay_ms : 1;
}

static int sdl_show_combat_screen_ex(sdl_surface *surf,
                                      realmrun_frontend_session *fs,
                                      const realmrun_hud_view_model *hud,
                                      const realmrun_stack *atk_pre,
                                      const realmrun_stack *def_pre,
                                      const realmrun_combat_stack *cat_init,
                                      const realmrun_combat_stack *cdef_init,
                                      const realmrun_combat_stack *cat_final,
                                      const realmrun_combat_stack *cdef_final,
                                      const realmrun_combat_env *cenv,
                                      const realmrun_combat_event *events,
                                      size_t event_count,
                                      int attacker_won,
                                      int auto_close)
{
    if (!surf || !surf->fb || !fs || !hud || !atk_pre || !def_pre ||
        !cat_init || !cdef_init)
        return 0;

    int atk_side = atk_pre->side;
    int def_side = def_pre->side;
    int atk_human = (atk_side >= 1 && atk_side < REALMRUN_GAME_MAX_SIDES &&
                     !sdl_is_side_ai(fs, atk_side));
    int def_human = (def_side >= 1 && def_side < REALMRUN_GAME_MAX_SIDES &&
                     !sdl_is_side_ai(fs, def_side));
    int instant_ai = auto_close && sdl_ai_speed_effective() == REALMRUN_AI_SPEED_INSTANT;
    int effective_auto_close = auto_close && (instant_ai || (!atk_human && !def_human));
    unsigned atk_art_slot = (atk_side >= 1 && atk_side < REALMRUN_GAME_MAX_SIDES) ? (unsigned)atk_side : 0u;
    unsigned def_art_slot = (def_side >= 1 && def_side < REALMRUN_GAME_MAX_SIDES) ? (unsigned)def_side : 0u;
    if (!hud->unit_art[atk_art_slot] || !hud->unit_art[atk_art_slot]->pixels)
        atk_art_slot = 0u;
    if (!hud->unit_art[def_art_slot] || !hud->unit_art[def_art_slot]->pixels)
        def_art_slot = 0u;
    const realmrun_pcx *atk_u_art = hud->unit_art[atk_art_slot];
    const realmrun_pcx *def_u_art = hud->unit_art[def_art_slot];
    const uint8_t *atk_u_lut = hud->unit_lut[atk_art_slot];
    const uint8_t *def_u_lut = hud->unit_lut[def_art_slot];
    const uint8_t *atk_u_key = hud->unit_key[atk_art_slot];
    const uint8_t *def_u_key = hud->unit_key[def_art_slot];

    int atk_count = cat_init->count;
    int def_count = cdef_init->count;
    if (atk_count > 8) atk_count = 8;
    if (def_count > 8) def_count = 8;

    int atk_hp[8], atk_max_hp[8], atk_str[8];
    int def_hp[8], def_max_hp[8], def_str[8];
    for (int i = 0; i < 8; i++) {
        atk_hp[i] = (i < atk_count) ? (cat_init->units[i].hits > 0 ? cat_init->units[i].hits : 2) : 0;
        atk_max_hp[i] = atk_hp[i] > 0 ? atk_hp[i] : 2;
        atk_str[i] = (i < atk_count && cat_init->units[i].strength > 0) ? cat_init->units[i].strength : 4;
        def_hp[i] = (i < def_count) ? (cdef_init->units[i].hits > 0 ? cdef_init->units[i].hits : 2) : 0;
        def_max_hp[i] = def_hp[i] > 0 ? def_hp[i] : 2;
        def_str[i] = (i < def_count && cdef_init->units[i].strength > 0) ? cdef_init->units[i].strength : 4;
    }

    char atk_name[32], def_name[32];
    sdl_side_display_name(fs, atk_side, atk_name, sizeof(atk_name));
    sdl_side_display_name(fs, def_side, def_name, sizeof(def_name));

    uint8_t c_gold   = sdl_nearest_rgb(surf->fb->palette, 245, 205, 70);
    uint8_t c_hi     = sdl_nearest_rgb(surf->fb->palette, 255, 245, 185);
    uint8_t c_silver = sdl_nearest_rgb(surf->fb->palette, 195, 205, 225);
    uint8_t c_dark   = sdl_nearest_rgb(surf->fb->palette, 22, 18, 14);
    uint8_t c_slot   = sdl_nearest_rgb(surf->fb->palette, 34, 30, 26);
    uint8_t c_green  = sdl_nearest_rgb(surf->fb->palette, 50, 205, 65);
    uint8_t c_red    = sdl_nearest_rgb(surf->fb->palette, 220, 45, 40);

    size_t max_play = event_count;
    if (effective_auto_close && max_play > 16u)
        max_play = 16u;
    int skip_anim = instant_ai;
    if (g_active_options.combat_mode == REALMRUN_COMBAT_SUMMARY) {
        if (effective_auto_close && !instant_ai)
            return 0;
        skip_anim = 1;
    }

    for (size_t ev_i = (skip_anim ? max_play : 0); ev_i <= max_play; ev_i++) {
        int is_final = (ev_i == max_play);
        const realmrun_combat_event *ce = (!is_final && events) ? &events[ev_i] : NULL;
        int cur_atk = ce ? (int)ce->attacker_unit : 0;
        int cur_def = ce ? (int)ce->defender_unit : 0;
        if (is_final) {
            if (cat_final) {
                for (int u = 0; u < atk_count; u++)
                    atk_hp[u] = (cat_final->units[u].hits > 0) ? cat_final->units[u].hits : 0;
            }
            if (cdef_final) {
                for (int u = 0; u < def_count; u++)
                    def_hp[u] = (cdef_final->units[u].hits > 0) ? cdef_final->units[u].hits : 0;
            }
            if (events && (!cat_final || !cdef_final)) {
                for (size_t rem = 0; rem < event_count; rem++) {
                    const realmrun_combat_event *re = &events[rem];
                    if (!cat_final && re->loser_side == 0 && re->loser_unit < 8)
                        atk_hp[re->loser_unit] = (int)re->hits_left;
                    else if (!cdef_final && re->loser_side == 1 && re->loser_unit < 8)
                        def_hp[re->loser_unit] = (int)re->hits_left;
                }
            }
            if (attacker_won && !cdef_final) {
                for (int u = 0; u < def_count; u++) def_hp[u] = 0;
            } else if (!attacker_won && !cat_final) {
                for (int u = 0; u < atk_count; u++) atk_hp[u] = 0;
            }
            cur_atk = 0;
            for (int u = 0; u < atk_count; u++) {
                if (atk_hp[u] > 0) { cur_atk = u; break; }
            }
            cur_def = 0;
            for (int u = 0; u < def_count; u++) {
                if (def_hp[u] > 0) { cur_def = u; break; }
            }
        }
        if (cur_atk >= atk_count) cur_atk = atk_count - 1;
        if (cur_def >= def_count) cur_def = def_count - 1;
        if (cur_atk < 0) cur_atk = 0;
        if (cur_def < 0) cur_def = 0;

        int wait_for_confirmation = is_final && !effective_auto_close;
        int sub_frames = is_final ? 22 : 8;
        if (g_active_options.combat_mode == REALMRUN_COMBAT_FAST)
            sub_frames = is_final ? 12 : 4;
        else if (g_active_options.combat_mode == REALMRUN_COMBAT_SUMMARY)
            sub_frames = 12;
        if (instant_ai)
            sub_frames = 1;
        for (int sf = 0; sf < sub_frames; sf += !wait_for_confirmation) {
            if (!is_final && sf == 1 && ce) {
                if (ce->loser_side == 0 && ce->loser_unit < 8)
                    atk_hp[ce->loser_unit] = (int)ce->hits_left;
                else if (ce->loser_side == 1 && ce->loser_unit < 8)
                    def_hp[ce->loser_unit] = (int)ce->hits_left;
                if (g_loop_audio && ce->loser_side == 1)
                    sdl_sfx_trigger(g_loop_audio, ce->hits_left == 0
                                    ? REALMRUN_SFX_COMBAT_DEF_DEAD : REALMRUN_SFX_COMBAT_DEF_HIT);
                else if (g_loop_audio && ce->loser_side == 0)
                    sdl_sfx_trigger(g_loop_audio, ce->hits_left == 0
                                    ? REALMRUN_SFX_COMBAT_ATT_DEAD : REALMRUN_SFX_COMBAT_ATT_HIT);
            }

            /* 1. Render tactical map + HUD backdrop */
            realmrun_frontend_session_render_at(fs, surf->fb->pixels,
                                                surf->fb->w, surf->fb->h,
                                                hud->map_dst_x, hud->map_dst_y);
            realmrun_hud_render(hud, fs, surf->fb->pixels,
                                surf->fb->w, surf->fb->h, surf->fb->w);

            /* 2. Blit original SETS/Fantasy/DLG_CMBT.PCX (624x464) at (8, 8) */
            if (g_dlg_cmbt_art.pixels) {
                sdl_blit_pcx_magenta_key(surf->fb, 8, 8, &g_dlg_cmbt_art,
                                         0, 0, (int)g_dlg_cmbt_art.width,
                                         (int)g_dlg_cmbt_art.height, 1);
            } else {
                sdl_fb_fill(surf->fb, 8, 8, 624, 464, c_dark);
                sdl_fb_frame(surf->fb, 8, 8, 624, 464, c_gold);
            }

            /* 3. Top Header & Faction Banners */
            sdl_text_scaled(surf->fb, 320, 40, "COMBAT", 2, c_gold, c_hi, c_dark);

            int atk_alive_cnt = 0, def_alive_cnt = 0;
            for (int u = 0; u < atk_count; u++) if (atk_hp[u] > 0) atk_alive_cnt++;
            for (int u = 0; u < def_count; u++) if (def_hp[u] > 0) def_alive_cnt++;

            if (hud->shield_art && hud->shield_art->pixels) {
                unsigned aslot = (atk_side >= 1 && atk_side < REALMRUN_GAME_MAX_SIDES) ? hud->side_shield_slot[atk_side] : 0u;
                unsigned dslot = (def_side >= 1 && def_side < REALMRUN_GAME_MAX_SIDES) ? hud->side_shield_slot[def_side] : 8u;
                if (aslot <= 8u) {
                    sdl_blit_pcx_magenta_key(surf->fb, 32, 114, hud->shield_art,
                                             (int)(aslot % 3u) * 53, (int)(aslot / 3u) * 37,
                                             53, 37, 1);
                }
                if (dslot <= 8u) {
                    sdl_blit_pcx_magenta_key(surf->fb, 550, 114, hud->shield_art,
                                             (int)(dslot % 3u) * 53, (int)(dslot / 3u) * 37,
                                             53, 37, 1);
                }
            }
            char bbuf[128];
            long atk_hbon = 0L, def_hbon = 0L;
            for (int u = 0; u < atk_pre->count; u++) {
                if (atk_pre->units[u].kind >= REALMRUN_GAME_HERO_KIND_BASE) {
                    int hid = (int)(atk_pre->units[u].kind - REALMRUN_GAME_HERO_KIND_BASE);
                    if (hid >= 0 && hid < REALMRUN_FRONTEND_HERO_POOL)
                        atk_hbon += realmrun_hero_combat_bonus(&fs->hero_pool[hid]);
                }
            }
            if (atk_hbon == 0L && !fs->session.game.heroes &&
                atk_side >= 1 && atk_side < REALMRUN_GAME_MAX_SIDES)
                atk_hbon = realmrun_hero_combat_bonus(&fs->side_heroes[atk_side]);
            for (int u = 0; u < def_pre->count; u++) {
                if (def_pre->units[u].kind >= REALMRUN_GAME_HERO_KIND_BASE) {
                    int hid = (int)(def_pre->units[u].kind - REALMRUN_GAME_HERO_KIND_BASE);
                    if (hid >= 0 && hid < REALMRUN_FRONTEND_HERO_POOL)
                        def_hbon += realmrun_hero_combat_bonus(&fs->hero_pool[hid]);
                }
            }
            if (def_hbon == 0L && !fs->session.game.heroes &&
                def_side >= 1 && def_side < REALMRUN_GAME_MAX_SIDES)
                def_hbon = realmrun_hero_combat_bonus(&fs->side_heroes[def_side]);
            sdl_fb_text_outlined(surf->fb, 94, 118, atk_name, c_hi, c_dark);
            if (atk_hbon > 0)
                snprintf(bbuf, sizeof(bbuf), "ATTACKER  ARMIES: %d/%d (+%ld)",
                         atk_alive_cnt, atk_count, atk_hbon);
            else
                snprintf(bbuf, sizeof(bbuf), "ATTACKER  ARMIES: %d/%d",
                         atk_alive_cnt, atk_count);
            sdl_fb_text_outlined(surf->fb, 94, 136, bbuf, c_gold, c_dark);

            sdl_fb_text_outlined(surf->fb, 392, 118, def_name, c_hi, c_dark);
            if (def_hbon > 0)
                snprintf(bbuf, sizeof(bbuf), "DEFENDER  ARMIES: %d/%d (+%ld)",
                         def_alive_cnt, def_count, def_hbon);
            else
                snprintf(bbuf, sizeof(bbuf), "DEFENDER  ARMIES: %d/%d",
                         def_alive_cnt, def_count);
            sdl_fb_text_outlined(surf->fb, 392, 136, bbuf, c_gold, c_dark);

            /* 4. Left Column: Attacker Units (2x4 grid at x=28, 82, y=195 + row*58) */
            for (int u = 0; u < atk_count; u++) {
                int col = u & 1;
                int row = u >> 1;
                int ux = 28 + col * 54;
                int uy = 195 + row * 58;
                int is_cur = (u == cur_atk && atk_hp[u] > 0);
                uint8_t slot_hlut[256];
                const realmrun_pcx *slot_art = atk_u_art;
                const uint8_t *slot_lut = atk_u_lut;
                const uint8_t *slot_key = atk_u_key;
                sdl_resolve_combat_unit_art(surf->fb, fs, hud, atk_pre, u, atk_side,
                                            atk_u_art, atk_u_lut, atk_u_key,
                                            slot_hlut, &slot_art, &slot_lut, &slot_key,
                                            NULL);
                if (g_cmbtpics_art.pixels) {
                    sdl_blit_pcx_magenta_key(surf->fb, ux, uy, &g_cmbtpics_art,
                                             0, 0, 48, 48, 1);
                } else {
                    sdl_fb_fill(surf->fb, ux, uy, 48, 48, c_slot);
                    sdl_fb_frame(surf->fb, ux, uy, 48, 48, is_cur ? c_gold : c_dark);
                }
                sdl_blit_combat_slot_icon(surf->fb, ux + 1, uy + 1,
                                          slot_art, slot_lut, slot_key,
                                          is_cur, c_green);
                if (atk_hp[u] <= 0) {
                    if (g_killpics_art.pixels) {
                        sdl_blit_pcx_magenta_key(surf->fb, ux, uy, &g_killpics_art,
                                                 0, 0, 48, 48, 1);
                    } else {
                        sdl_fb_fill(surf->fb, ux + 8, uy + 20, 32, 6, c_red);
                    }
                } else {
                    int bw = (atk_hp[u] * 40) / (atk_max_hp[u] > 0 ? atk_max_hp[u] : 1);
                    if (bw < 4) bw = 4;
                    if (bw > 40) bw = 40;
                    sdl_fb_fill(surf->fb, ux + 3, uy + 41, 42, 5, c_dark);
                    sdl_fb_fill(surf->fb, ux + 4, uy + 42, bw, 3, c_green);
                }
            }

            /* 5. Right Column: Defender Units (2x4 grid at x=508, 562, y=195 + row*58) */
            for (int u = 0; u < def_count; u++) {
                int col = u & 1;
                int row = u >> 1;
                int ux = 508 + col * 54;
                int uy = 195 + row * 58;
                int is_cur = (u == cur_def && def_hp[u] > 0);
                uint8_t slot_hlut[256];
                const realmrun_pcx *slot_art = def_u_art;
                const uint8_t *slot_lut = def_u_lut;
                const uint8_t *slot_key = def_u_key;
                sdl_resolve_combat_unit_art(surf->fb, fs, hud, def_pre, u, def_side,
                                            def_u_art, def_u_lut, def_u_key,
                                            slot_hlut, &slot_art, &slot_lut, &slot_key,
                                            NULL);
                if (g_cmbtpics_art.pixels) {
                    sdl_blit_pcx_magenta_key(surf->fb, ux, uy, &g_cmbtpics_art,
                                             0, 0, 48, 48, 1);
                } else {
                    sdl_fb_fill(surf->fb, ux, uy, 48, 48, c_slot);
                    sdl_fb_frame(surf->fb, ux, uy, 48, 48, is_cur ? c_gold : c_dark);
                }
                sdl_blit_combat_slot_icon(surf->fb, ux + 1, uy + 1,
                                          slot_art, slot_lut, slot_key,
                                          is_cur, c_green);
                if (def_hp[u] <= 0) {
                    if (g_killpics_art.pixels) {
                        sdl_blit_pcx_magenta_key(surf->fb, ux, uy, &g_killpics_art,
                                                 0, 0, 48, 48, 1);
                    } else {
                        sdl_fb_fill(surf->fb, ux + 8, uy + 20, 32, 6, c_red);
                    }
                } else {
                    int bw = (def_hp[u] * 40) / (def_max_hp[u] > 0 ? def_max_hp[u] : 1);
                    if (bw < 4) bw = 4;
                    if (bw > 40) bw = 40;
                    sdl_fb_fill(surf->fb, ux + 3, uy + 41, 42, 5, c_dark);
                    sdl_fb_fill(surf->fb, ux + 4, uy + 42, bw, 3, c_green);
                }
            }

            /* 6. Center Duel Arena: preserve DLG_CMBT.PCX dark-blue marble & Black Dragon head */
            if (g_killpics_art.pixels && (int)g_killpics_art.width >= 240) {
                sdl_blit_pcx_magenta_key(surf->fb, 296, 204, &g_killpics_art,
                                         192, 0, 48, 48, 1);
            } else {
                sdl_text_centered(surf->fb, 320, 222, "VS", c_gold);
            }

            uint8_t duel_atk_hlut[256], duel_def_hlut[256];
            const realmrun_pcx *duel_atk_art = atk_u_art;
            const uint8_t *duel_atk_lut = atk_u_lut;
            const uint8_t *duel_atk_key = atk_u_key;
            const char *duel_atk_hname = NULL;
            sdl_resolve_combat_unit_art(surf->fb, fs, hud, atk_pre, cur_atk, atk_side,
                                        atk_u_art, atk_u_lut, atk_u_key,
                                        duel_atk_hlut, &duel_atk_art, &duel_atk_lut,
                                        &duel_atk_key, &duel_atk_hname);

            const realmrun_pcx *duel_def_art = def_u_art;
            const uint8_t *duel_def_lut = def_u_lut;
            const uint8_t *duel_def_key = def_u_key;
            const char *duel_def_hname = NULL;
            sdl_resolve_combat_unit_art(surf->fb, fs, hud, def_pre, cur_def, def_side,
                                        def_u_art, def_u_lut, def_u_key,
                                        duel_def_hlut, &duel_def_art, &duel_def_lut,
                                        &duel_def_key, &duel_def_hname);

            if (duel_atk_hname && duel_atk_hname[0]) {
                snprintf(bbuf, sizeof(bbuf), "%.9s S:%d HP:%d/%d",
                         duel_atk_hname, atk_str[cur_atk],
                         atk_hp[cur_atk] > 0 ? atk_hp[cur_atk] : 0, atk_max_hp[cur_atk]);
                for (char *p = bbuf; *p; p++)
                    if (*p >= 'a' && *p <= 'z') *p = (char)(*p - 32);
            } else {
                snprintf(bbuf, sizeof(bbuf), "UNIT #%d  STR:%d  HP:%d/%d",
                         cur_atk + 1, atk_str[cur_atk],
                         atk_hp[cur_atk] > 0 ? atk_hp[cur_atk] : 0, atk_max_hp[cur_atk]);
            }
            realmrun_hud_font_text(surf->fb->pixels, surf->fb->w, surf->fb->h, surf->fb->w,
                                   156, 212, bbuf, duel_atk_hname ? c_gold : c_hi);
            sdl_fb_fill(surf->fb, 156, 226, 124, 8, c_dark);
            sdl_fb_frame(surf->fb, 156, 226, 124, 8, c_gold);
            if (atk_hp[cur_atk] > 0) {
                int abw = (atk_hp[cur_atk] * 120) / (atk_max_hp[cur_atk] > 0 ? atk_max_hp[cur_atk] : 1);
                if (abw > 120) abw = 120;
                sdl_fb_fill(surf->fb, 158, 228, abw, 4, c_green);
            }

            if (duel_def_hname && duel_def_hname[0]) {
                snprintf(bbuf, sizeof(bbuf), "%.9s S:%d HP:%d/%d",
                         duel_def_hname, def_str[cur_def],
                         def_hp[cur_def] > 0 ? def_hp[cur_def] : 0, def_max_hp[cur_def]);
                for (char *p = bbuf; *p; p++)
                    if (*p >= 'a' && *p <= 'z') *p = (char)(*p - 32);
            } else {
                snprintf(bbuf, sizeof(bbuf), "UNIT #%d  STR:%d  HP:%d/%d",
                         cur_def + 1, def_str[cur_def],
                         def_hp[cur_def] > 0 ? def_hp[cur_def] : 0, def_max_hp[cur_def]);
            }
            realmrun_hud_font_text(surf->fb->pixels, surf->fb->w, surf->fb->h, surf->fb->w,
                                   360, 212, bbuf, duel_def_hname ? c_gold : c_hi);
            sdl_fb_fill(surf->fb, 360, 226, 124, 8, c_dark);
            sdl_fb_frame(surf->fb, 360, 226, 124, 8, c_gold);
            if (def_hp[cur_def] > 0) {
                int dbw = (def_hp[cur_def] * 120) / (def_max_hp[cur_def] > 0 ? def_max_hp[cur_def] : 1);
                if (dbw > 120) dbw = 120;
                sdl_fb_fill(surf->fb, 362, 228, dbw, 4, c_green);
            }

            int atk_lunge = (!is_final && ce && ce->attacker_hit && (sf >= 2 && sf <= 5)) ? 18 : 0;
            int def_lunge = (!is_final && ce && !ce->attacker_hit && (sf >= 2 && sf <= 5)) ? 18 : 0;
            int atk_anim_r = (!is_final && ce && ce->attacker_hit) ? (sf & 3) : 3;
            int def_anim_r = (!is_final && ce && !ce->attacker_hit) ? (sf & 3) : 3;

            int ax_pos = 180 + atk_lunge;
            int ay_pos = 250;
            int dx_pos = 364 - def_lunge;
            int dy_pos = 250;

            if (atk_hp[cur_atk] > 0 || !is_final) {
                sdl_blit_combat_duel_figure(surf->fb, ax_pos, ay_pos,
                                            duel_atk_art, duel_atk_lut, duel_atk_key,
                                            2, atk_anim_r, 2);
            } else if (g_killpics_art.pixels) {
                sdl_blit_pcx_magenta_key(surf->fb, ax_pos, ay_pos, &g_killpics_art,
                                         0, 0, 48, 48, 2);
            }

            if (def_hp[cur_def] > 0 || !is_final) {
                sdl_blit_combat_duel_figure(surf->fb, dx_pos, dy_pos,
                                            duel_def_art, duel_def_lut, duel_def_key,
                                            6, def_anim_r, 2);
            } else if (g_killpics_art.pixels) {
                sdl_blit_pcx_magenta_key(surf->fb, dx_pos, dy_pos, &g_killpics_art,
                                         0, 0, 48, 48, 2);
            }

            /* 7. Blit animated SETS/Fantasy/CMBTPICS.PCX strike burst (row stride = 54px) */
            if (!is_final && ce && sf >= 1 && sf <= 6 && g_cmbtpics_art.pixels) {
                int hit_x = ce->attacker_hit ? dx_pos : ax_pos;
                int hit_y = ce->attacker_hit ? dy_pos : ay_pos;
                int fx_row = (ce->hits_left == 0) ? 1 : ((ce->round & 1) ? 3 : 2);
                int fx_col = (sf - 1) * 2;
                if (fx_col > 11) fx_col = 11;
                sdl_blit_pcx_magenta_key(surf->fb, hit_x, hit_y, &g_cmbtpics_art,
                                         fx_col * 49, fx_row * 54, 48, 48, 2);
            }

            /* 8. Bottom status / Victory banner over DLG_CMBT.PCX marble */
            if (!is_final && ce) {
                snprintf(bbuf, sizeof(bbuf), "ROUND %u: %s STRIKES!",
                         (unsigned)ce->round,
                         ce->attacker_hit ? atk_name : def_name);
                sdl_text_centered(surf->fb, 321, 375, bbuf, c_dark);
                sdl_text_centered(surf->fb, 320, 374, bbuf, c_gold);
                if (ce->hits_left == 0) {
                    snprintf(bbuf, sizeof(bbuf), "%s UNIT #%u SLAIN!",
                             ce->loser_side == 0 ? atk_name : def_name,
                             (unsigned)ce->loser_unit + 1u);
                    sdl_text_centered(surf->fb, 321, 395, bbuf, c_dark);
                    sdl_text_centered(surf->fb, 320, 394, bbuf, c_red);
                } else {
                    snprintf(bbuf, sizeof(bbuf), "%s UNIT #%u TAKES 1 HIT (%u HP LEFT)",
                             ce->loser_side == 0 ? atk_name : def_name,
                             (unsigned)ce->loser_unit + 1u,
                             (unsigned)ce->hits_left);
                    sdl_text_centered(surf->fb, 321, 395, bbuf, c_dark);
                    sdl_text_centered(surf->fb, 320, 394, bbuf, c_silver);
                }
            } else if (is_final) {
                int show_victory = attacker_won;
                const char *res_str = attacker_won ? "VICTORY!" : "DEFEAT!";
                if (!atk_human && def_human) {
                    show_victory = !attacker_won;
                    res_str = show_victory ? "VICTORY!" : "DEFEAT!";
                } else if (!atk_human && !def_human) {
                    snprintf(bbuf, sizeof(bbuf), "%s VICTORIOUS!",
                             attacker_won ? atk_name : def_name);
                    res_str = bbuf;
                    show_victory = 1;
                }
                sdl_text_scaled(surf->fb, 320, 356,
                                res_str,
                                2,
                                show_victory ? c_gold : c_red,
                                show_victory ? c_hi   : c_red,
                                c_dark);
                char wall[24] = "";
                if (cenv->in_city)
                    snprintf(wall, sizeof(wall), " / WALL %+d", cenv->city_defence);
                snprintf(bbuf, sizeof(bbuf), "TERRAIN: %s%s / SURVIVORS: %d ATK VS %d DEF",
                         cenv->terrain[0] ? cenv->terrain : "OPEN", wall,
                         atk_alive_cnt, def_alive_cnt);
                sdl_text_centered_shadow(surf->fb, 320, 374, bbuf, c_hi, c_dark);
                if (!instant_ai) {
                    if (g_but_med_art.pixels && (int)g_but_med_art.width >= 138 &&
                        (int)g_but_med_art.height >= 66) {
                        sdl_blit_pcx_magenta_key(surf->fb, 251, 384, &g_but_med_art,
                                                 0, 33, 138, 33, 1);
                        sdl_text_centered(surf->fb, 320, 397, "CONTINUE", c_dark);
                    } else {
                        sdl_text_centered(surf->fb, 320, 398, "[ENTER / A / TAP] CONTINUE", c_silver);
                    }
                }
            }
            if (!is_final)
                sdl_text_centered_shadow(surf->fb, 320, 418,
                                         "[SPACE / CLICK: SKIP TO RESULT]", c_hi, c_dark);

            setup_present(surf);

            SDL_Event cev;
            int dismissed = 0;
            while (SDL_PollEvent(&cev)) {
                if (cev.type == SDL_QUIT) {
                    g_quit_requested = 1;
                    return 1;
                }
                if (cev.type == SDL_KEYDOWN && !cev.key.repeat &&
                    (cev.key.keysym.mod & KMOD_CTRL) &&
                    !(cev.key.keysym.mod & (KMOD_ALT | KMOD_SHIFT)) &&
                    cev.key.keysym.sym == SDLK_q) {
                    g_quit_requested = 1;
                    return 1;
                }
                int pdx = 0, pdy = 0, pa = 0, pb = 0, px = 0, py = 0, pst = 0, pbk = 0, plb = 0, prb = 0;
                int has_pad = sdl_extract_pad_nav(&cev, &pdx, &pdy, &pa, &pb, &px, &py, &pst, &pbk, &plb, &prb);
                if ((cev.type == SDL_KEYDOWN && !cev.key.repeat &&
                     cev.key.keysym.sym != SDLK_LCTRL && cev.key.keysym.sym != SDLK_RCTRL &&
                     cev.key.keysym.sym != SDLK_LSHIFT && cev.key.keysym.sym != SDLK_RSHIFT &&
                     cev.key.keysym.sym != SDLK_LALT && cev.key.keysym.sym != SDLK_RALT &&
                     cev.key.keysym.sym != SDLK_LGUI && cev.key.keysym.sym != SDLK_RGUI) ||
                    cev.type == SDL_MOUSEBUTTONDOWN ||
                    cev.type == SDL_FINGERDOWN ||
                    (has_pad && (pa || pb || px || py || pst || pbk))) {
                    if (is_final) {
                        dismissed = 1;
                        continue;
                    }
                    /* Intentional: drain remaining queued presses in this batch
                     * so rapid keystrokes while skipping animation cannot
                     * immediately dismiss the unread final result screen. */
                    skip_anim = 1;
                    continue;
                }
            }
            int ai_speed = auto_close ? sdl_ai_speed_effective() : REALMRUN_AI_SPEED_1X;
            if (auto_close && ai_speed == REALMRUN_AI_SPEED_INSTANT) {
                if (is_final) return 0;
                instant_ai = effective_auto_close = skip_anim = 1;
            }
            if (dismissed || (instant_ai && is_final)) return 0;
            if (skip_anim && !is_final)
                break;
            sdl_music_rotate_if_eof(g_loop_audio);
            int delay = g_active_options.combat_mode == REALMRUN_COMBAT_FAST ? 14 : 38;
            SDL_Delay((Uint32)(wait_for_confirmation ? 20 : sdl_ai_delay_ms(delay, ai_speed)));
        }
        if (skip_anim && !is_final) {
            /* Next iteration is is_final (ev_i == max_play), which applies all
             * events[0..event_count-1] and zeroes defeated-side HP. */
            ev_i = max_play - 1;
        }
    }
    return 0;
}

static int sdl_show_combat_screen(sdl_surface *surf,
                                   realmrun_frontend_session *fs,
                                   const realmrun_hud_view_model *hud,
                                   const realmrun_stack *atk_pre,
                                   const realmrun_stack *def_pre,
                                   const realmrun_combat_stack *cat_init,
                                   const realmrun_combat_stack *cdef_init,
                                   const realmrun_combat_stack *cat_final,
                                   const realmrun_combat_stack *cdef_final,
                                   const realmrun_combat_env *cenv,
                                   const realmrun_combat_event *events,
                                   size_t event_count,
                                   int attacker_won)
{
    return sdl_show_combat_screen_ex(surf, fs, hud, atk_pre, def_pre,
                              cat_init, cdef_init, cat_final, cdef_final, cenv,
                              events, event_count,
                              attacker_won, 0);
}

static int sdl_is_side_ai(const realmrun_frontend_session *fs, int side)
{
    if (!fs || side < 1 || side >= REALMRUN_GAME_MAX_SIDES)
        return 0;
    if (fs->session.seats && side < fs->session.seats->side_count)
        return fs->session.seats->sides[side].type == REALMRUN_SIDE_AI;
    return (int)((fs->ai_mask >> (unsigned)side) & 1u);
}

static void sdl_show_endgame_screen(sdl_surface *surf,
                                    realmrun_frontend_session *fs,
                                    const realmrun_hud_view_model *hud,
                                    int human_won,
                                    int winner_side,
                                    int *out_quit)
{
    if (out_quit)
        *out_quit = 0;
    sdl_phase("endgame", NULL);
    if (!surf || !surf->fb || !fs || !hud)
        return;
    sdl_sfx_trigger(g_loop_audio, human_won ? REALMRUN_SFX_VICTORY : REALMRUN_SFX_DEFEAT);

    if (!human_won && g_campaign_dir[0] && g_campaign_episode >= 0) {
        realmrun_vfs *lvfs = NULL;
        if (realmrun_vfs_open(&lvfs, g_campaign_dir, NULL, NULL) == REALMRUN_OK && lvfs) {
            char lname[64];
            unsigned char *lbuf = NULL;
            size_t llen = 0;
            snprintf(lname, sizeof(lname), "LOSS%d.TXT", g_campaign_episode);
            if (realmrun_vfs_read_file(lvfs, lname, &lbuf, &llen) == REALMRUN_OK) {
                realmrun_campaign_text lct;
                if (realmrun_campaign_text_parse(lbuf, llen, &lct) == REALMRUN_OK && lct.page_count > 0) {
                    int lq = 0;
                    sdl_show_campaign_story_screen(surf, g_campaign_data_dir, g_campaign_dir,
                                                   "Defeat", "Campaign.pcx", &lct, 0, &lq);
                    if (lq && out_quit)
                        *out_quit = 1;
                }
                free(lbuf);
            }
            realmrun_vfs_close(lvfs);
        }
        if (out_quit && *out_quit)
            return;
    }

    const int is_camp_final = (human_won && sdl_campaign_is_final_episode());
    const realmrun_game *g = &fs->session.game;
    char win_name[32];
    sdl_side_display_name(fs, winner_side > 0 ? winner_side : g->current,
                          win_name, sizeof(win_name));

    int cities_held = 0;
    int total_cities = (int)g->cities.count;
    for (int ci = 0; ci < total_cities; ci++) {
        if (g->cities.cities[ci].side == winner_side)
            cities_held++;
    }
    int units_held = 0;
    for (int si = 0; si < REALMRUN_STACK_POOL; si++) {
        const realmrun_stack *s = &g->stacks.stacks[si];
        if (s->used && s->count > 0 && s->side == winner_side)
            units_held += s->count;
    }

    uint8_t c_gold   = sdl_nearest_rgb(surf->fb->palette, 245, 205, 70);
    uint8_t c_hi     = sdl_nearest_rgb(surf->fb->palette, 255, 245, 185);
    uint8_t c_silver = sdl_nearest_rgb(surf->fb->palette, 195, 205, 225);
    uint8_t c_sil_hi = sdl_nearest_rgb(surf->fb->palette, 235, 240, 255);
    uint8_t c_dark   = sdl_nearest_rgb(surf->fb->palette, 18,  15,  12);
    uint8_t c_panel  = sdl_nearest_rgb(surf->fb->palette, 28,  24,  20);
    uint8_t c_green  = sdl_nearest_rgb(surf->fb->palette, 50, 205,  65);
    uint8_t c_red    = sdl_nearest_rgb(surf->fb->palette, 220, 45,  40);

    const realmrun_pcx *paint_art = human_won ? &g_pvictory_art : &g_pdefeat_art;
    int use_big = (g_dlg_big_art.pixels && g_dlg_big_art.width >= 620 &&
                   g_dlg_big_art.height >= 460);
    uint32_t open_ms = SDL_GetTicks();

    for (;;) {
        realmrun_frontend_session_render_at(fs, surf->fb->pixels,
                                            surf->fb->w, surf->fb->h,
                                            hud->map_dst_x, hud->map_dst_y);
        realmrun_hud_render(hud, fs, surf->fb->pixels,
                            surf->fb->w, surf->fb->h, surf->fb->w);

        const char *hdr_title = is_camp_final
            ? "CAMPAIGN VICTORY!"
            : (human_won ? "SCENARIO VICTORY!" : "ULTIMATE DEFEAT!");
        char lbuf[96];

        if (use_big) {
            sdl_blit_pcx_magenta_key(surf->fb, 10, 10, &g_dlg_big_art,
                                     0, 0, 620, 460, 1);
            sdl_draw_ttf_or_scaled(surf->fb, 322, 30, hdr_title, 2,
                                   human_won ? c_dark : c_red,
                                   human_won ? c_dark : c_red,
                                   c_sil_hi, REALMRUN_TEXT_DISPLAY_MD);

            const int fx = 50, fy = 94;
            if (paint_art && paint_art->pixels) {
                int pw = (int)paint_art->width;
                int ph = (int)paint_art->height;
                int px = fx + 10 + (188 - pw) / 2;
                int py = fy + 10 + (254 - ph) / 2;
                sdl_blit_pcx_sub(surf->fb, px, py, paint_art,
                                 0, 0, pw, ph, 0);
            }
            if (g_frame200_art.pixels && g_frame200_art.width >= 208 &&
                g_frame200_art.height >= 274) {
                sdl_blit_pcx_magenta_key(surf->fb, fx, fy, &g_frame200_art,
                                         0, 0, 208, 274, 1);
            } else {
                sdl_fb_frame(surf->fb, fx + 8, fy + 8, 192, 258, c_gold);
            }

            if (hud->shield_art && hud->shield_art->pixels && winner_side >= 1 && winner_side < REALMRUN_GAME_MAX_SIDES) {
                unsigned wslot = hud->side_shield_slot[winner_side];
                if (wslot <= 8u) {
                    sdl_blit_pcx_magenta_key(surf->fb, 412, 108, hud->shield_art,
                                             (int)(wslot % 3u) * 53, (int)(wslot / 3u) * 37,
                                             53, 37, 1);
                }
            }

            snprintf(lbuf, sizeof(lbuf), "%s TRIUMPHS!", win_name);
            sdl_text_centered_shadow(surf->fb, 438, 156, lbuf,
                                     human_won ? c_hi : c_red, c_dark);

            sdl_text_centered_shadow(surf->fb, 438, 178,
                                     human_won ? "ALL RIVAL WARLORDS VANQUISHED"
                                               : "YOUR REALM HAS FALLEN IN BATTLE",
                                     human_won ? c_green : c_silver, c_dark);

            snprintf(lbuf, sizeof(lbuf), "TURNS FOUGHT:     %d", (int)g->turn);
            sdl_fb_text_outlined(surf->fb, 304, 212, lbuf, c_gold, c_dark);
            snprintf(lbuf, sizeof(lbuf), "CASTLES HELD:     %d / %d", cities_held, total_cities);
            sdl_fb_text_outlined(surf->fb, 304, 234, lbuf, c_hi, c_dark);
            snprintf(lbuf, sizeof(lbuf), "ROYAL ARMIES:     %d UNITS", units_held);
            sdl_fb_text_outlined(surf->fb, 304, 256, lbuf, c_silver, c_dark);
            snprintf(lbuf, sizeof(lbuf), "RANK ACHIEVED:    %s",
                     human_won ? "SUPREME WARLORD" : "FALLEN LORD");
            sdl_fb_text_outlined(surf->fb, 304, 278, lbuf,
                                 human_won ? c_green : c_red, c_dark);

            if (g_but_med_art.pixels && (int)g_but_med_art.width >= 138 &&
                (int)g_but_med_art.height >= 66) {
                sdl_blit_pcx_magenta_key(surf->fb, 369, 320, &g_but_med_art,
                                         0, 33, 138, 33, 1);
                sdl_text_centered(surf->fb, 438, 333, "CONTINUE", c_dark);
            } else {
                sdl_fb_fill(surf->fb, 318, 320, 240, 30, c_dark);
                sdl_fb_frame(surf->fb, 318, 320, 240, 30, c_gold);
                sdl_text_centered(surf->fb, 438, 331, "[ENTER / SPACE / A] CONTINUE", c_hi);
            }

            sdl_text_centered_shadow(surf->fb, 320, 396,
                                     human_won ? "GLORY TO THE VICTORIOUS EMPIRE OF ETHERIA!"
                                               : "DARKNESS DESCENDS UPON THE SHATTERED REALM.",
                                     c_gold, c_dark);
        } else {
            /* Outer royal Victory/Defeat dialog frame (56, 62, 528, 356) */
            sdl_fb_fill(surf->fb, 56, 62, 528, 356, c_dark);
            sdl_fb_frame(surf->fb, 56, 62, 528, 356, c_gold);
            sdl_fb_frame(surf->fb, 58, 64, 524, 352, human_won ? c_hi : c_red);
            sdl_fb_frame(surf->fb, 60, 66, 520, 348, c_gold);

            sdl_draw_ttf_or_scaled(surf->fb, 320, 74, hdr_title, 2,
                                   human_won ? c_gold : c_red,
                                   human_won ? c_hi   : c_red,
                                   c_dark, REALMRUN_TEXT_DISPLAY_MD);

            /* Left portrait: PVICTORY.PCX or PDEFEAT.PCX (189x240) at (76, 114) */
            sdl_fb_fill(surf->fb, 74, 112, 193, 244, c_panel);
            sdl_fb_frame(surf->fb, 74, 112, 193, 244, c_gold);
            if (paint_art && paint_art->pixels) {
                sdl_blit_pcx_sub(surf->fb, 76, 114, paint_art,
                                 0, 0, (int)paint_art->width, (int)paint_art->height, 0);
            }

            /* Right summary panel (282, 112, 284, 244) */
            sdl_fb_fill(surf->fb, 282, 112, 284, 244, c_panel);
            sdl_fb_frame(surf->fb, 282, 112, 284, 244, c_gold);

            if (hud->shield_art && hud->shield_art->pixels && winner_side >= 1 && winner_side < REALMRUN_GAME_MAX_SIDES) {
                unsigned wslot = hud->side_shield_slot[winner_side];
                if (wslot <= 8u) {
                    sdl_blit_pcx_magenta_key(surf->fb, 398, 122, hud->shield_art,
                                             (int)(wslot % 3u) * 53, (int)(wslot / 3u) * 37,
                                             53, 37, 1);
                }
            }

            snprintf(lbuf, sizeof(lbuf), "%s TRIUMPHS!", win_name);
            sdl_text_centered(surf->fb, 424, 168, lbuf, human_won ? c_hi : c_red);

            sdl_text_centered(surf->fb, 424, 188,
                              human_won ? "ALL RIVAL WARLORDS VANQUISHED"
                                        : "YOUR REALM HAS FALLEN IN BATTLE",
                              human_won ? c_green : c_silver);

            snprintf(lbuf, sizeof(lbuf), "TURNS FOUGHT:     %d", (int)g->turn);
            realmrun_hud_font_text(surf->fb->pixels, surf->fb->w, surf->fb->h, surf->fb->w,
                                   304, 218, lbuf, c_gold);
            snprintf(lbuf, sizeof(lbuf), "CASTLES HELD:     %d / %d", cities_held, total_cities);
            realmrun_hud_font_text(surf->fb->pixels, surf->fb->w, surf->fb->h, surf->fb->w,
                                   304, 238, lbuf, c_hi);
            snprintf(lbuf, sizeof(lbuf), "ROYAL ARMIES:     %d UNITS", units_held);
            realmrun_hud_font_text(surf->fb->pixels, surf->fb->w, surf->fb->h, surf->fb->w,
                                   304, 258, lbuf, c_silver);
            snprintf(lbuf, sizeof(lbuf), "RANK ACHIEVED:    %s",
                     human_won ? "SUPREME WARLORD" : "FALLEN LORD");
            realmrun_hud_font_text(surf->fb->pixels, surf->fb->w, surf->fb->h, surf->fb->w,
                                   304, 278, lbuf, human_won ? c_green : c_red);

            if (g_but_med_art.pixels && (int)g_but_med_art.width >= 138 &&
                (int)g_but_med_art.height >= 66) {
                sdl_blit_pcx_magenta_key(surf->fb, 355, 308, &g_but_med_art,
                                         0, 33, 138, 33, 1);
                sdl_text_centered(surf->fb, 424, 321, "CONTINUE", c_dark);
            } else {
                sdl_fb_fill(surf->fb, 304, 310, 240, 30, c_dark);
                sdl_fb_frame(surf->fb, 304, 310, 240, 30, c_gold);
                sdl_text_centered(surf->fb, 424, 321, "[ENTER / SPACE / A] CONTINUE", c_hi);
            }

            sdl_text_centered(surf->fb, 320, 382,
                              human_won ? "GLORY TO THE VICTORIOUS EMPIRE OF ETHERIA!"
                                        : "DARKNESS DESCENDS UPON THE SHATTERED REALM.",
                              c_gold);
        }

        setup_present(surf);

        SDL_Event eev;
        while (SDL_PollEvent(&eev)) {
            if (eev.type == SDL_QUIT) {
                /* P2-CAMPAIGN-GUI-LOOP: a quit here must reach the episode
                 * reopen decision, not get swallowed by this screen. */
                if (out_quit)
                    *out_quit = 1;
                return;
            }
            /* Ignore accidental buffered keypresses during the first 800 ms */
            if (SDL_GetTicks() - open_ms < 800u)
                continue;
            int pdx = 0, pdy = 0, pa = 0, pb = 0, px = 0, py = 0, pst = 0, pbk = 0, plb = 0, prb = 0;
            int has_pad = sdl_extract_pad_nav(&eev, &pdx, &pdy, &pa, &pb, &px, &py, &pst, &pbk, &plb, &prb);
            if (eev.type == SDL_MOUSEBUTTONDOWN || eev.type == SDL_FINGERDOWN ||
                (has_pad && (pa || pb || pst || pbk))) {
                return;
            }
            if (eev.type == SDL_KEYDOWN) {
                SDL_Keycode k = eev.key.keysym.sym;
                if (k == SDLK_RETURN || k == SDLK_KP_ENTER ||
                    k == SDLK_SPACE  || k == SDLK_ESCAPE) {
                    return;
                }
            }
        }
        SDL_Delay(40);
    }
}

static int sdl_update_eliminations_and_check_endgame(sdl_surface *surf,
                                                     realmrun_frontend_session *fs,
                                                     const realmrun_hud_view_model *hud)
{
    if (!fs || !fs->opened || g_endgame_shown)
        return g_endgame_shown;
    realmrun_game *g = &fs->session.game;

    /* Clean up any 0-count stacks and immediately eliminate sides with 0 cities & 0 stacks */
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        if (g->stacks.stacks[i].used && g->stacks.stacks[i].count <= 0)
            realmrun_stack_free(&g->stacks, i);
    }
    int alive_count = 0;
    int last_alive = -1;
    int had_human = 0;
    int human_alive = 0;
    for (int s = 1; s < g->side_count; s++) {
        int is_ai = sdl_is_side_ai(fs, s);
        if (!is_ai &&
            ((fs->session.seats && s < fs->session.seats->side_count &&
              fs->session.seats->sides[s].type == REALMRUN_SIDE_HUMAN) ||
             g->sides[s].active)) {
            had_human = 1;
        }
        if (!g->sides[s].active)
            continue;
        if (realmrun_game_side_city_count(g, s) == 0 &&
            realmrun_game_side_stack_count(g, s) == 0) {
            g->sides[s].active = 0;
            if (fs->session.seats && s < fs->session.seats->side_count)
                fs->session.seats->sides[s].eliminated = 1;
            continue;
        }
        alive_count++;
        last_alive = s;
        if (!is_ai)
            human_alive++;
    }

    int w = realmrun_game_winner(g);
    int allied_winner = -1;
    if (w <= 0) {
        allied_winner = realmrun_session_allied_winner(&fs->session);
        if (allied_winner > 0)
            w = allied_winner;
    }
    if (w >= 1) {
        last_alive = w;
        alive_count = 1;
    }

    if (had_human && human_alive == 0) {
        fs->defeated = 1;
        g_endgame_shown = 1;
        if (g_quit_requested)
            g_endgame_quit = 1;
        else
            sdl_show_endgame_screen(surf, fs, hud, 0, last_alive > 0 ? last_alive : 1,
                                    &g_endgame_quit);
        return 1;
    }
    if (alive_count == 1 && last_alive >= 1) {
        int human_won = !sdl_is_side_ai(fs, last_alive) || !had_human;
        int campaign_winner = last_alive;
        if (!human_won && allied_winner > 0) {
            for (int side = 1; side < g->side_count; side++) {
                if (g->sides[side].active && !sdl_is_side_ai(fs, side) &&
                    realmrun_diplo_relation_of(&fs->session.diplomacy, side,
                                               allied_winner) == REALMRUN_DIPLO_ALLIED) {
                    human_won = 1;
                    campaign_winner = side;
                    break;
                }
            }
        }
        if (!human_won)
            fs->defeated = 1;
        g_endgame_shown = 1;
        if (g_quit_requested)
            g_endgame_quit = 1;
        else
            sdl_show_endgame_screen(surf, fs, hud, human_won, campaign_winner, &g_endgame_quit);
        /* P2-CAMPAIGN-FLOW: a won campaign episode advances the persisted
         * progress (+ carry-over capture, cutscene between episodes). */
        if (human_won)
            sdl_campaign_advance_win(g_quit_requested ? NULL : surf, fs, campaign_winner);
        return 1;
    }
    return 0;
}

static void sdl_post_combat_hero_rewards(realmrun_frontend_session *fs,
                                         const realmrun_stack *atk_pre,
                                         const realmrun_stack *def_pre,
                                         int atk_stack_idx,
                                         int atk_side, int def_side,
                                         int attacker_won, int in_city,
                                         unsigned drop_x, unsigned drop_y)
{
    (void)in_city;
    if (!fs || !fs->opened)
        return;
    realmrun_game *g = &fs->session.game;
    int win_side  = attacker_won ? atk_side : def_side;
    int lose_side = attacker_won ? def_side : atk_side;
    unsigned battle_x = def_pre ? def_pre->x : drop_x;
    unsigned battle_y = def_pre ? def_pre->y : drop_y;

    /* Stamp battlefield coordinates onto participating heroes so any slain hero
     * drops their satchel artifacts directly onto (drop_x, drop_y). */
    if (atk_pre) {
        for (int u = 0; u < atk_pre->count; u++) {
            if (atk_pre->units[u].kind >= REALMRUN_GAME_HERO_KIND_BASE) {
                int hid = (int)(atk_pre->units[u].kind - REALMRUN_GAME_HERO_KIND_BASE);
                if (hid >= 0 && hid < REALMRUN_FRONTEND_HERO_POOL) {
                    fs->hero_last_x[hid] = (uint16_t)drop_x;
                    fs->hero_last_y[hid] = (uint16_t)drop_y;
                }
            }
        }
    }
    if (def_pre) {
        for (int u = 0; u < def_pre->count; u++) {
            if (def_pre->units[u].kind >= REALMRUN_GAME_HERO_KIND_BASE) {
                int hid = (int)(def_pre->units[u].kind - REALMRUN_GAME_HERO_KIND_BASE);
                if (hid >= 0 && hid < REALMRUN_FRONTEND_HERO_POOL) {
                    fs->hero_last_x[hid] = (uint16_t)drop_x;
                    fs->hero_last_y[hid] = (uint16_t)drop_y;
                }
            }
        }
    }
    realmrun_frontend_sync_heroes(fs);

    if (win_side >= 1 && win_side < REALMRUN_GAME_MAX_SIDES) {
        int win_stack = attacker_won ? atk_stack_idx : -1;
        if (win_stack < 0) {
            for (int si = 0; si < REALMRUN_STACK_POOL; si++) {
                const realmrun_stack *st = &g->stacks.stacks[si];
                if (st->used && st->count > 0 && st->side == win_side &&
                    st->x == battle_x && st->y == battle_y) {
                    win_stack = si;
                    break;
                }
            }
        }
        /* on_battle_won_ex derives in_city from (battle_x, battle_y) and awards
         * CITY/OPEN/DEFENCE hero XP once (avoiding double-XP). */
        (void)realmrun_frontend_on_battle_won_ex(fs, win_side, win_stack, battle_x, battle_y, !attacker_won);
    }
    if (!g->heroes && lose_side >= 1 && lose_side < REALMRUN_GAME_MAX_SIDES &&
        realmrun_game_side_stack_count(g, lose_side) == 0) {
        (void)realmrun_frontend_drop_all_hero_items(fs, lose_side, drop_x, drop_y);
    }
}

static void sdl_check_ground_item_pickup(realmrun_frontend_session *fs,
                                         realmrun_hud_view_model *hud,
                                         int side, unsigned x, unsigned y)
{
    if (!fs || !fs->opened || side < 1 || side >= REALMRUN_GAME_MAX_SIDES)
        return;
    realmrun_item picked;
    uint8_t picked_icon = 0u;
    if (realmrun_frontend_pickup_ground_item(fs, side, x, y,
                                             &picked, &picked_icon)) {
        if (hud && !sdl_is_side_ai(fs, side))
            realmrun_hud_open_item_pickup(hud, &picked, picked_icon);
    }
}

/* P1-AI-WIRE: battle observers for the core AI turn. The core announces every
 * live attack via on_battle right BEFORE it resolves (exact combatant stack
 * indices), so the SDL loop snapshots the two stacks and the rng state and —
 * once on_attack delivers the outcome — shows the same DLG_CMBT screen, combat
 * SFX and hero rewards the hand-rolled SDL AI produced. The pre-battle rng
 * snapshot lets the screen's battle log replay the exact resolved rounds. */
typedef struct {
    sdl_surface *surf;
    realmrun_frontend_session *fs;
    realmrun_hud_view_model *hud;
    int map_dst_x, map_dst_y;
    int human_side;
    int pending;
    int quit_requested;
    int atk_idx, def_idx;
    realmrun_rng rng_pre;
    realmrun_stack atk_pre, def_pre;
} sdl_ai_battle_ctx;

static sdl_ai_battle_ctx g_ai_battle_ctx;

static int sdl_ai_stack_visible(const sdl_ai_battle_ctx *c, const realmrun_stack *stack)
{
    int human = c->human_side;
    const realmrun_session *sess = &c->fs->session;
    int allied = human > 0 && stack->side != human &&
        realmrun_diplo_relation_of(&sess->diplomacy, human, stack->side) == REALMRUN_DIPLO_ALLIED;
    return human <= 0 || realmrun_game_stack_visible_to(&sess->game, stack, human, allied);
}

static void sdl_ai_present(const sdl_ai_battle_ctx *c)
{
    game_fb *fb = c->surf->fb;
    realmrun_hud_sync(c->hud, c->fs);
    realmrun_frontend_session_render_at(c->fs, fb->pixels, fb->w, fb->h,
                                        c->map_dst_x, c->map_dst_y);
    realmrun_hud_render(c->hud, c->fs, fb->pixels, fb->w, fb->h, fb->w);
    setup_present(c->surf);
}

static void sdl_ai_wait(sdl_ai_battle_ctx *c, int delay_ms)
{
    Uint32 start = SDL_GetTicks();
    do {
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_QUIT) {
                c->quit_requested = 1;
                return;
            }
            if (ev.type == SDL_WINDOWEVENT && c->surf && c->surf->win)
                sdl_handle_window_options(c->surf->win, g_loop_audio, &ev.window);
        }
        int delay = sdl_ai_delay_ms(delay_ms, sdl_ai_speed_effective());
        Uint32 elapsed = SDL_GetTicks() - start;
        if (elapsed >= (Uint32)delay)
            return;
        Uint32 remaining = (Uint32)delay - elapsed;
        SDL_Delay(remaining < 10u ? remaining : 10u);
    } while (!c->quit_requested);
}

static void sdl_ai_on_battle(void *ctx, int attacker_stack, int defender_stack)
{
    sdl_ai_battle_ctx *c = ctx ? (sdl_ai_battle_ctx *)ctx : &g_ai_battle_ctx;
    c->pending = 0;
    if (!c->fs)
        return;
    realmrun_game *g = &c->fs->session.game;
    const realmrun_stack *a = realmrun_stack_at_const(&g->stacks, attacker_stack);
    const realmrun_stack *d = realmrun_stack_at_const(&g->stacks, defender_stack);
    if (!a || !d)
        return;
    c->atk_idx = attacker_stack;
    c->def_idx = defender_stack;
    c->atk_pre = *a;
    c->def_pre = *d;
    c->rng_pre = g->rng;
    c->pending = 1;
}

/* Frontend-layer per-tile effects for AI landings (ground items, ruin/step
 * events) — the same checks the hand-rolled SDL AI ran per move step, now
 * hooked into the core turn's landing point. */
static void sdl_ai_on_move(void *ctx, int side, int stack_idx,
                           unsigned x, unsigned y)
{
    sdl_ai_battle_ctx *c = ctx ? (sdl_ai_battle_ctx *)ctx : &g_ai_battle_ctx;
    realmrun_frontend_session *fs = c->fs;
    if (!fs)
        return;
    sdl_check_ground_item_pickup(fs, NULL, side, x, y);
    (void)realmrun_frontend_check_step_events(fs, side, stack_idx, x, y, NULL);

    /* AI hero automatic ruin searching */
    realmrun_game *g = &fs->session.game;
    realmrun_stack *st = (stack_idx >= 0 && stack_idx < REALMRUN_STACK_POOL)
                             ? realmrun_stack_at(&g->stacks, stack_idx)
                             : NULL;
    if (!st || st->side != side || st->count <= 0)
        return;
    int step_delay = sdl_step_delay_ms();
    if (fs->scene.map && sdl_ai_stack_visible(c, st) &&
        sdl_ai_delay_ms(step_delay, sdl_ai_speed_effective()) > 0) {
        realmrun_map_view_center_on_tile(&fs->view, fs->scene.map, st->x, st->y);
        sdl_ai_present(c);
        sdl_ai_wait(c, step_delay);
    }
    if (c->quit_requested || !fs->scn)
        return;
    int has_hero = 0;
    for (int u = 0; u < st->count; u++) {
        if (st->units[u].kind >= REALMRUN_GAME_HERO_KIND_BASE) {
            has_hero = 1;
            break;
        }
    }
    if (!has_hero) return;

    const realmrun_placement_table *ruins = realmrun_scenario_ruins(fs->scn);
    if (!ruins || ruins->count == 0) return;
    unsigned prev_x = st->x, prev_y = st->y;
    for (unsigned ri = 0; ri < ruins->count; ri++) {
        if (realmrun_ruin_search_done(&fs->ruin_search, (int)ri))
            continue;
        realmrun_placement pl;
        if (realmrun_placement_get(ruins, ri, &pl) != REALMRUN_OK)
            continue;
        int dx = (int)pl.x - (int)x;
        int dy = (int)pl.y - (int)y;
        if (dx < -1 || dx > 1 || dy < -1 || dy > 1)
            continue;
        if (pl.x != st->x || pl.y != st->y)
            realmrun_stack_set_pos(st, pl.x, pl.y);
        realmrun_ruin_search_outcome outcome;
        if (realmrun_ruin_search_apply(&fs->ruin_search, fs->scn, g, side,
                                       stack_idx, NULL, &outcome) == REALMRUN_RUIN_SEARCH_OK) {
            if (outcome.roll.kind == REALMRUN_RUIN_DEATH) {
                /* sync_heroes already drops the slain hero's items cleanly. */
                realmrun_frontend_sync_heroes(fs);
            } else {
                long sxp = realmrun_hero_xp_for_event(g->rules, REALMRUN_HERO_XP_SEARCHING);
                if (sxp <= 0) sxp = 2;
                (void)realmrun_frontend_award_side_hero_xp(fs, side, stack_idx, sxp);
                realmrun_item it;
                uint8_t icon = 0;
                int drop = 0;
                int got_preset = realmrun_frontend_claim_ruin_items(
                    fs, outcome.ruin_index, side, pl.x, pl.y, &it, &icon, &drop);
                if (got_preset <= 0 && outcome.roll.kind == REALMRUN_RUIN_ITEM)
                    realmrun_frontend_grant_random_item(fs, side, pl.x, pl.y, &it, &icon, &drop);
            }
            if (g->fog.cells && realmrun_stack_at_const(&g->stacks, stack_idx))
                realmrun_fog_reveal(&g->fog, side, pl.x, pl.y,
                                    realmrun_game_stack_sight(g, realmrun_stack_at_const(&g->stacks, stack_idx)));
        } else if (st->x != prev_x || st->y != prev_y) {
            realmrun_stack_set_pos(st, prev_x, prev_y);
        }
        break;
    }
}

static void sdl_ai_on_attack(void *ctx, int attacker, int defender,
                             const realmrun_game_attack_result *result)
{
    sdl_ai_battle_ctx *c = ctx ? (sdl_ai_battle_ctx *)ctx : &g_ai_battle_ctx;
    if (!c->fs || !result)
        return;
    realmrun_session *sess = &c->fs->session;

    /* Same diplo bookkeeping the session wrapper's observer does. */
    if (defender != REALMRUN_SIDE_NEUTRAL)
        realmrun_diplo_game_on_attack(&sess->diplomacy, attacker, defender);

    if (!c->pending)
        return;
    c->pending = 0;

    realmrun_game *g = &sess->game;
    realmrun_stack atk_pre = c->atk_pre;
    realmrun_stack def_pre = c->def_pre;
    unsigned bx = def_pre.x, by = def_pre.y;
    int attacker_won = result->outcome == REALMRUN_COMBAT_ATTACKER_WINS;
    int battle_vis = c->human_side > 0 &&
                     (!g->fog.cells ||
                      realmrun_fog_visible(&g->fog, c->human_side, bx, by));

    int step_city = -1;
    realmrun_combat_env cenv;
    memset(&cenv, 0, sizeof(cenv));
    realmrun_game_terrain_token_at(g, bx, by, cenv.terrain, sizeof(cenv.terrain));
    for (int ci = 0; ci < (int)g->cities.count; ci++) {
        const realmrun_city *city = &g->cities.cities[ci];
        if (city->razed) continue;
        if ((int)bx >= (int)city->x && (int)bx <= (int)city->x + 1 &&
            (int)by >= (int)city->y && (int)by <= (int)city->y + 1) {
            step_city = ci;
            cenv.in_city = 1;
            cenv.city_defence = city->defence;
            break;
        }
    }

    realmrun_combat_stack cat_pre, cdef_pre;
    realmrun_game_build_combat_stack(g, &atk_pre, &cat_pre);
    realmrun_game_build_combat_stack(g, &def_pre, &cdef_pre);
    uint8_t atk_perm[REALMRUN_COMBAT_MAX_UNITS], def_perm[REALMRUN_COMBAT_MAX_UNITS];
    realmrun_combat_sort_w3dlr(&cat_pre, atk_perm);
    realmrun_combat_sort_w3dlr(&cdef_pre, def_perm);
    realmrun_stack a_tmp = atk_pre;
    realmrun_stack d_tmp = def_pre;
    for (int i = 0; i < atk_pre.count; i++)
        atk_pre.units[i] = a_tmp.units[atk_perm[i]];
    for (int i = 0; i < def_pre.count; i++)
        def_pre.units[i] = d_tmp.units[def_perm[i]];

    realmrun_combat_event ev_buf[256];
    int ev_count = 0;
    realmrun_combat_stack cat_sim = cat_pre, cdef_sim = cdef_pre;
    if (battle_vis) {
        /* Battle log replay for the screen: simulated from the exact
         * pre-battle rng snapshot, so the shown rounds match the resolved
         * outcome — the discipline the hand-rolled AI display used. */
        realmrun_rng rng_copy = c->rng_pre;
        realmrun_combat_log clog = { ev_buf, 256, 0, 0 };
        realmrun_combat_result cres;
        memset(&cres, 0, sizeof(cres));
        (void)realmrun_combat_resolve_cfg(&cat_sim, &cdef_sim, &cenv,
                                          g->rules, g->codepatch,
                                          &rng_copy, NULL, 0, &clog, &cres);
        ev_count = (int)clog.count;
        realmrun_frontend_notify_sfx(c->fs, REALMRUN_SFX_COMBAT);
    }

    sdl_post_combat_hero_rewards(c->fs, &atk_pre, &def_pre, c->atk_idx,
                                 attacker, (int)def_pre.side, attacker_won,
                                 step_city >= 0,
                                 attacker_won ? bx : atk_pre.x,
                                 attacker_won ? by : atk_pre.y);
    if (c->hud) {
        for (int si = 0; si < REALMRUN_STACK_POOL; si++) {
            if (!g->stacks.stacks[si].used || g->stacks.stacks[si].count <= 0) {
                c->hud->stack_has_goal[si] = 0u;
                g_goal_gen[si] = 0u;
            }
        }
    }

    sdl_purge_inactive_defers(g);

    /* A won attack moves the winner onto the captured tile: run the same
     * frontend-layer pickup / step-event checks there (the attack bridge
     * is not a path walk, so on_move does not fire for it). */
    if (attacker_won) {
        sdl_check_ground_item_pickup(c->fs, NULL, attacker, bx, by);
        (void)realmrun_frontend_check_step_events(c->fs, attacker,
                                                  c->atk_idx, bx, by, NULL);
    }
    if (battle_vis && !c->quit_requested) {
        if (sdl_show_combat_screen_ex(c->surf, c->fs, c->hud, &atk_pre, &def_pre,
                                      &cat_pre, &cdef_pre, &cat_sim, &cdef_sim, &cenv,
                                      ev_buf, ev_count,
                                      attacker_won, 1)) {
            c->quit_requested = 1;
            return;
        }
    }
}


static void sdl_run_end_turn_with_ai_camera(sdl_surface *surf,
                                            realmrun_frontend_session *fs,
                                            realmrun_hud_view_model *hud,
                                            realmrun_redraw *rd,
                                            int map_dst_x, int map_dst_y)
{
    g_ai_battle_ctx.quit_requested = 0;
    if (!fs || !fs->opened)
        return;
    sdl_remember_current_human(fs);
    if (!surf || !surf->fb || !hud) {
        realmrun_frontend_session_end_turn(fs);
        return;
    }

    if (!hud->mainscr_art) {
        /* P2-ENDGAME-FALLBACK: art-less chrome (no MAINSCR.PCX) still runs
         * the full turn cycle — and must still check eliminations + endgame
         * afterwards. The endgame screen renders procedurally, so without
         * this check a GUI session without MAINSCR.PCX never ends (no
         * endgame screen, no campaign advance). */
        hud->path_len = 0;
        g_path_is_hover = 0;
        g_path_gen = 0u;
        hud->path_start = 0;
        (void)sdl_dismiss_turn_banner(fs, hud);
        realmrun_frontend_session_end_turn(fs);
        if (sdl_update_eliminations_and_check_endgame(surf, fs, hud))
            return;
        sdl_clear_turn_gate(fs, hud);
        realmrun_hud_sync(hud, fs);
        sdl_focus_active_side_stack(fs, hud);
        realmrun_redraw_mark_all(rd);
        return;
    }

    hud->path_len = 0;
    g_path_is_hover = 0;
    g_path_gen = 0u;
    hud->path_start = 0;
    (void)sdl_dismiss_turn_banner(fs, hud);

    realmrun_game *g = &fs->session.game;
    int human_side = -1;
    int human_count = 0;
    for (int s = 1; s < g->side_count; s++) {
        if (g->sides[s].active && !sdl_is_side_ai(fs, s)) {
            if (human_side < 0)
                human_side = s;
            human_count++;
        }
    }

    if (sdl_update_eliminations_and_check_endgame(surf, fs, hud))
        return;

    /* Finish the current (human) side's turn if it is not already an AI side */
    if (!sdl_is_side_ai(fs, g->current)) {
        int w = realmrun_session_end_turn(&fs->session);
        if (w < 0 && g->current >= 1 && g->current < g->side_count) {
            realmrun_game_begin_turn(g);
            realmrun_frontend_sync_heroes(fs);
            if (fs->gamedata && fs->gamedata->her_count > 0)
                (void)realmrun_frontend_roll_hero_offer(fs, g->current, 0);
        }
        if (sdl_update_eliminations_and_check_endgame(surf, fs, hud))
            return;
    }

    realmrun_move_cost_table mct;
    int ai_slot0 = sdl_build_session_move_costs(fs, &mct);

    unsigned stepped_mask = 0u;
    while (g->current >= 1 && g->current < g->side_count &&
           sdl_is_side_ai(fs, g->current) &&
           !(stepped_mask & (1u << (unsigned)g->current))) {
        int ai_side = g->current;
        stepped_mask |= (1u << (unsigned)ai_side);

        /* P1-AI-WIRE: the graphical loop runs the exact core turn path —
         * realmrun_session_ai_turn wraps realmrun_ai_take_turn (production
         * selection, hero skill learning, overland spellcasting, movement,
         * attacks) plus realmrun_ai_diplo_policy, at the difficulty resolved
         * from setup (per-side seat levels, else the setup wizard value).
         * This replaces the former hand-rolled SDL AI, which bypassed core
         * spellcasting and always ran diplomacy at hardcoded difficulty 2. */
        int ai_diff = realmrun_frontend_session_ai_difficulty(fs, ai_side);
        g_ai_battle_ctx.surf = surf;
        g_ai_battle_ctx.fs = fs;
        g_ai_battle_ctx.hud = hud;
        g_ai_battle_ctx.map_dst_x = map_dst_x;
        g_ai_battle_ctx.map_dst_y = map_dst_y;
        g_ai_battle_ctx.human_side = human_side;
        g_ai_battle_ctx.pending = 0;

        /* Core turn path with the SDL battle observer: identical wiring to
         * realmrun_session_ai_turn (codepatch sync, difficulty, costs,
         * scratch, diplo, on_attack diplo bookkeeping, diplomacy policy
         * after a successful turn) — plus the graphical DLG_CMBT combat
         * screen, SFX and hero rewards for human-visible AI battles. */
        g->codepatch = fs->session.codepatch;
        realmrun_ai_config acfg = {0};
        acfg.difficulty = ai_diff;
        acfg.costs = &mct;
        acfg.path_scratch = fs->scratch.buf ? &fs->scratch : NULL;
        acfg.diplo = &fs->session.diplomacy;
        acfg.on_attack = sdl_ai_on_attack;
        acfg.on_attack_ctx = &g_ai_battle_ctx;
        acfg.on_battle = sdl_ai_on_battle;
        acfg.on_battle_ctx = &g_ai_battle_ctx;
        acfg.on_move = sdl_ai_on_move;
        acfg.on_move_ctx = &g_ai_battle_ctx;
        acfg.use_slot0 = ai_slot0;
        acfg.scn = fs->scn;
        acfg.ruin_search = &fs->ruin_search;
        acfg.diplo_mut = &fs->session.diplomacy;
        acfg.abort_flag = &g_ai_battle_ctx.quit_requested;
        realmrun_ai_report arep = {0};
        realmrun_err ai_err = realmrun_ai_take_turn(g, ai_side, &acfg, &g->rng, &arep);
        if (hud) {
            for (int si = 0; si < REALMRUN_STACK_POOL; si++) {
                if (!g->stacks.stacks[si].used || g->stacks.stacks[si].count <= 0) {
                    hud->stack_has_goal[si] = 0u;
                    g_goal_gen[si] = 0u;
                }
            }
        }
        sdl_purge_inactive_defers(g);
        if (g_ai_battle_ctx.quit_requested || (ai_err == REALMRUN_OK && arep.aborted)) {
            g_quit_requested = 1;
            (void)sdl_update_eliminations_and_check_endgame(surf, fs, hud);
            return;
        }
        if (ai_err == REALMRUN_OK)
            realmrun_ai_diplo_policy(g, ai_side, ai_diff,
                                     &fs->session.diplomacy);

        /* Hold the camera briefly on a visible stack at the end of the AI side. */
        int camera_delay = 0;
        if (fs->scene.map && sdl_ai_speed_effective() != REALMRUN_AI_SPEED_INSTANT) {
            for (int si = 0; si < REALMRUN_STACK_POOL; si++) {
                const realmrun_stack *s = &g->stacks.stacks[si];
                if (!s->used || s->count <= 0 || s->side != ai_side)
                    continue;
                if (!sdl_ai_stack_visible(&g_ai_battle_ctx, s))
                    continue;
                realmrun_map_view_center_on_tile(&fs->view, fs->scene.map,
                                                 s->x, s->y);
                sdl_ai_present(&g_ai_battle_ctx);
                camera_delay = sdl_step_delay_ms();
                break;
            }
        }
        sdl_ai_wait(&g_ai_battle_ctx, camera_delay);
        if (g_ai_battle_ctx.quit_requested) {
            g_quit_requested = 1;
            return;
        }

        if (sdl_update_eliminations_and_check_endgame(surf, fs, hud))
            return;

        /* Advance to the next active side */
        int w = realmrun_session_end_turn(&fs->session);
        if (w < 0 && g->current >= 1 && g->current < g->side_count) {
            realmrun_game_begin_turn(g);
            realmrun_frontend_sync_heroes(fs);
            if (fs->gamedata && fs->gamedata->her_count > 0)
                (void)realmrun_frontend_roll_hero_offer(fs, g->current, 0);
        }
        if (sdl_update_eliminations_and_check_endgame(surf, fs, hud))
            return;
    }

    if (fs->session.seats && g->current >= 1 && g->current < fs->session.seats->side_count) {
        (void)realmrun_seats_begin_turn(fs->session.seats, g->current);
        fs->session.seats->turn = (int)g->turn;
    }
    if (human_count <= 1) {
        (void)sdl_dismiss_turn_banner(fs, hud);
    }
    sdl_clear_turn_gate(fs, hud);
    realmrun_hud_sync(hud, fs);
    sdl_focus_active_side_stack(fs, hud);
    if (human_count >= 1 && !g_endgame_shown && g->current >= 1 &&
        g->current < g->side_count && !sdl_is_side_ai(fs, g->current)) {
        sdl_maybe_autosave(fs);
    }
    realmrun_redraw_mark_all(rd);
}

static int sdl_is_allied_target(const realmrun_frontend_session *fs,
                               int side, int target_side)
{
    return target_side > 0 && target_side != side &&
           realmrun_diplo_relation_of(&fs->session.diplomacy, side,
                                      target_side) == REALMRUN_DIPLO_ALLIED;
}

static int sdl_tile_has_visible_hostile_stack(const realmrun_frontend_session *fs,
                                              int side, unsigned x, unsigned y)
{
    const realmrun_game *g = &fs->session.game;
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        const realmrun_stack *other = &g->stacks.stacks[i];
        if (!other->used || other->count <= 0 || other->side == side ||
            other->x != x || other->y != y ||
            sdl_is_allied_target(fs, side, other->side))
            continue;
        if (realmrun_game_stack_visible_to(g, other, side, 0))
            return 1;
    }
    return 0;
}

static int sdl_tile_has_visible_ally(const realmrun_frontend_session *fs,
                                     int side, unsigned x, unsigned y);

static int sdl_city_has_visible_hostile_stack(const realmrun_frontend_session *fs,
                                              int side, const realmrun_city *ct)
{
    for (unsigned dy = 0; dy < 2u; dy++)
        for (unsigned dx = 0; dx < 2u; dx++)
            if (!sdl_tile_has_visible_ally(fs, side, ct->x + dx, ct->y + dy) &&
                sdl_tile_has_visible_hostile_stack(fs, side, ct->x + dx, ct->y + dy))
                return 1;
    return 0;
}

static int sdl_tile_in_visible_guarded_city(const realmrun_frontend_session *fs,
                                            int side, unsigned x, unsigned y)
{
    const realmrun_game *g = &fs->session.game;
    for (int ci = 0; ci < (int)g->cities.count; ci++) {
        const realmrun_city *ct = &g->cities.cities[ci];
        if (!ct->razed && ct->side != side &&
            x >= ct->x && x <= (unsigned)ct->x + 1u &&
            y >= ct->y && y <= (unsigned)ct->y + 1u &&
            !sdl_is_allied_target(fs, side, ct->side) &&
            sdl_city_has_visible_hostile_stack(fs, side, ct))
            return 1;
    }
    return 0;
}

static int sdl_city_has_adj_visible_hostile_stack(const realmrun_frontend_session *fs,
                                                  int side, unsigned sx, unsigned sy,
                                                  unsigned dx, unsigned dy,
                                                  int pref_x, int pref_y)
{
    const realmrun_game *g = &fs->session.game;
    if (g->fog.bits && !realmrun_fog_explored(&g->fog, side, dx, dy))
        return 0;
    for (int ci = 0; ci < (int)g->cities.count; ci++) {
        const realmrun_city *ct = &g->cities.cities[ci];
        if (ct->razed || ct->side == side || sdl_is_allied_target(fs, side, ct->side))
            continue;
        if (dx < (unsigned)ct->x || dx > (unsigned)ct->x + 1u ||
            dy < (unsigned)ct->y || dy > (unsigned)ct->y + 1u)
            continue;
        for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
            const realmrun_stack *s = &g->stacks.stacks[i];
            if (!s->used || s->count <= 0 || s->side == side ||
                sdl_is_allied_target(fs, side, s->side))
                continue;
            if (pref_x >= 0 && pref_y >= 0 &&
                ((int)s->x != pref_x || (int)s->y != pref_y))
                continue;
            if (s->x >= (unsigned)ct->x && s->x <= (unsigned)ct->x + 1u &&
                s->y >= (unsigned)ct->y && s->y <= (unsigned)ct->y + 1u &&
                realmrun_game_stack_visible_to(g, s, side, 0) &&
                !sdl_tile_has_visible_ally(fs, side, s->x, s->y)) {
                int64_t ox = (int64_t)s->x - (int64_t)sx;
                int64_t oy = (int64_t)s->y - (int64_t)sy;
                if (ox >= -1 && ox <= 1 && oy >= -1 && oy <= 1 && (ox || oy))
                    return 1;
            }
        }
    }
    return 0;
}

static int sdl_block_allied_step(sdl_surface *surf, realmrun_redraw *rd)
{
    if (surf) {
        surf->allied_notice_timed = 1;
        surf->allied_notice_until = SDL_GetTicks() + 2500u;
        surf->allied_notice_seq++;
    }
    realmrun_redraw_mark_all(rd);
    return 0;
}

static uint16_t sdl_stack_max_mp(const realmrun_frontend_session *fs,
                                 const realmrun_stack *sel)
{
    if (!fs || !sel || !sel->used || sel->count <= 0 ||
        sel->count > REALMRUN_STACK_MAX_UNITS)
        return 0u;
    uint16_t max_mp = UINT16_MAX;
    for (int u = 0; u < sel->count; u++) {
        if (sel->units[u].move_max < max_mp)
            max_mp = sel->units[u].move_max;
    }
    int8_t move_bonus = realmrun_game_side_bonus(&fs->session.game, sel->side)->move;
    int m = (int)max_mp + (int)move_bonus;
    uint16_t allow = m < 0 ? 0u : (m > UINT16_MAX ? UINT16_MAX : (uint16_t)m);
    return realmrun_ench_apply_move(allow, sel->ench_mask);
}

/* Legacy scenario/save compatibility (matches HEAD sdl_populate_hud_path):
 * stacks on land still require explicit 'O' embarkation at a port city;
 * a land stack already on water that only naval units can enter under
 * TERRAIN.DAT uses the naval table until explicitly debarked. */
static realmrun_move_type sdl_effective_move_type(
    const realmrun_frontend_session *fs,
    const realmrun_move_cost_table *mct, int slot0,
    const realmrun_stack *sel)
{
    if (!sel || sel->move_type < 0 || sel->move_type >= REALMRUN_MOVE_TYPE_COUNT)
        return REALMRUN_MOVE_LAND;
    realmrun_move_type mt = (realmrun_move_type)sel->move_type;
    if (fs && fs->scene.map && mct && mct->from_terrain && slot0 &&
        mt == REALMRUN_MOVE_LAND) {
        uint16_t land_here = realmrun_move_tile_cost_slot0(
            mct, REALMRUN_MOVE_LAND, fs->scene.map, sel->x, sel->y);
        uint16_t naval_here = realmrun_move_tile_cost_slot0(
            mct, REALMRUN_MOVE_NAVAL, fs->scene.map, sel->x, sel->y);
        if (land_here == REALMRUN_COST_IMPASSABLE &&
            naval_here != REALMRUN_COST_IMPASSABLE)
            mt = REALMRUN_MOVE_NAVAL;
    }
    return mt;
}

static uint16_t sdl_stack_tile_cost(const realmrun_frontend_session *fs,
                                    const realmrun_move_cost_table *mct,
                                    int slot0, realmrun_move_type eff_mtype,
                                    unsigned x, unsigned y)
{
    if (!fs || !fs->scene.map)
        return REALMRUN_COST_IMPASSABLE;
    return slot0 ? realmrun_move_tile_cost_slot0(mct, eff_mtype, fs->scene.map, x, y)
                 : realmrun_move_tile_cost(mct, eff_mtype, fs->scene.map, x, y);
}

static int sdl_fog_sight_overlaps(unsigned c, unsigned r, unsigned lo, unsigned hi)
{
    return (c >= lo || lo - c <= r) && (c <= hi || c - hi <= r);
}

static void sdl_refresh_fog_square(realmrun_game *g, int side, unsigned cx, unsigned cy, unsigned r)
{
    realmrun_fog *f = &g->fog;
    if (!f->bits || side < 1 || side >= g->side_count || side >= f->side_count ||
        !g->sides[side].active)
        return;

    unsigned x0 = cx > r ? cx - r : 0u;
    unsigned y0 = cy > r ? cy - r : 0u;
    if (x0 >= f->width || y0 >= f->height)
        return;
    unsigned max_x = f->width - 1u, max_y = f->height - 1u;
    unsigned x1 = r >= max_x || cx >= max_x - r ? max_x : cx + r;
    unsigned y1 = r >= max_y || cy >= max_y - r ? max_y : cy + r;

    size_t sides = (size_t)f->side_count, stride = f->stride;
    uint8_t *vis = f->bits + sides * stride;
    uint8_t *own = f->own_bits ? f->own_bits + sides * stride : NULL;
    for (unsigned y = y0; y <= y1; y++) {
        for (unsigned x = x0; x <= x1; x++) {
            size_t tile = (size_t)y * f->width + x;
            size_t byte = tile >> 3;
            uint8_t mask = (uint8_t)(1u << (tile & 7u));
            size_t src = (size_t)side * stride + byte;
            int spell_visible = g->spell_vis && (g->spell_vis[src] & vis[src] & mask);
            if (own) {
                if (spell_visible)
                    own[src] |= mask;
                else
                    own[src] &= (uint8_t)~mask;
            }

            for (int dst = 0; dst < f->side_count; dst++) {
                const uint8_t *allies = f->ally_matrix
                    ? f->ally_matrix + (size_t)dst * sides : NULL;
                if (dst != side && (!own || !allies || !allies[side]))
                    continue;
                size_t off = (size_t)dst * stride + byte;
                int keep = (own && (own[off] & mask)) ||
                           (g->spell_vis && (g->spell_vis[off] & vis[off] & mask)) ||
                           (g->legacy_vis && (g->legacy_vis[off] & vis[off] & mask)) ||
                           (allies && allies[side] && spell_visible);
                if (allies && own) {
                    for (int src_side = 0; src_side < f->side_count && !keep; src_side++) {
                        if (allies[src_side] && (own[(size_t)src_side * stride + byte] & mask))
                            keep = 1;
                    }
                }
                if (keep)
                    vis[off] |= mask;
                else
                    vis[off] &= (uint8_t)~mask;
            }
        }
    }

    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        const realmrun_stack *s = &g->stacks.stacks[i];
        if (!s->used || s->count <= 0 || s->side != side)
            continue;
        unsigned sight = realmrun_game_stack_sight(g, s);
        if (sdl_fog_sight_overlaps(s->x, sight, x0, x1) &&
            sdl_fog_sight_overlaps(s->y, sight, y0, y1))
            realmrun_fog_reveal(f, side, s->x, s->y, sight);
    }
    unsigned city_sight = realmrun_game_city_sight(g);
    for (int i = 0; i < (int)g->cities.count; i++) {
        const realmrun_city *ct = &g->cities.cities[i];
        if (!ct->razed && ct->side == side &&
            sdl_fog_sight_overlaps(ct->x, city_sight, x0, x1) &&
            sdl_fog_sight_overlaps(ct->y, city_sight, y0, y1))
            realmrun_fog_reveal(f, side, ct->x, ct->y, city_sight);
    }
}

static int sdl_has_selected_subset(const realmrun_stack *sel,
                                   const realmrun_hud_view_model *hud)
{
    if (!hud || !sel || !sel->used || sel->count <= 1 ||
        sel->count > REALMRUN_STACK_MAX_UNITS)
        return 0;
    unsigned full = (1u << (unsigned)sel->count) - 1u;
    unsigned mask = hud->sidebar_unit_sel_mask & full;
    return mask != 0u && mask != full;
}

static void sdl_selected_subset_caps(const realmrun_frontend_session *fs,
                                     const realmrun_move_cost_table *mct, int slot0,
                                     const realmrun_stack *sel,
                                     const realmrun_hud_view_model *hud,
                                     uint16_t *out_mp, realmrun_move_type *out_mtype)
{
    if (!sdl_has_selected_subset(sel, hud)) {
        *out_mp = sel ? realmrun_stack_move_points(sel) : 0u;
        *out_mtype = sdl_effective_move_type(fs, mct, slot0, sel);
        return;
    }

    uint16_t min_mp = UINT16_MAX;
    int have_first = 0, all_same = 1;
    realmrun_move_type first_mt = REALMRUN_MOVE_LAND;
    for (int u = 0; u < sel->count; u++) {
        if ((hud->sidebar_unit_sel_mask & (1u << (unsigned)u)) == 0u)
            continue;
        if (sel->units[u].move_points < min_mp)
            min_mp = sel->units[u].move_points;
        realmrun_move_type innate = ((sel->unit_move_types_valid >> u) & 1u)
            ? (realmrun_move_type)sel->unit_move_types[u]
            : (sel->move_type == REALMRUN_MOVE_NAVAL ||
               (sel->move_type == REALMRUN_MOVE_FLYING &&
                (sel->ench_mask & REALMRUN_ENCH_FLY)))
                ? REALMRUN_MOVE_LAND : (realmrun_move_type)sel->move_type;
        if (!have_first) {
            first_mt = innate;
            have_first = 1;
        } else if (innate != first_mt) {
            all_same = 0;
        }
    }
    realmrun_move_type subset_mtype;
    /* Match realmrun_stack_split/stack_recompute_move_type (stack.c:365): embarked units in a naval stack stay REALMRUN_MOVE_NAVAL after splitting until explicit debarkation ('O'). */
    if (sel->move_type == REALMRUN_MOVE_NAVAL)
        subset_mtype = REALMRUN_MOVE_NAVAL;
    else if ((sel->ench_mask & REALMRUN_ENCH_FLY) != 0u)
        subset_mtype = REALMRUN_MOVE_FLYING;
    else
        subset_mtype = (have_first && all_same) ? first_mt : REALMRUN_MOVE_LAND;
    /* Match sdl_effective_move_type() on the post-split stack: any resulting REALMRUN_MOVE_LAND stack standing on water uses REALMRUN_MOVE_NAVAL. */
    if (subset_mtype == REALMRUN_MOVE_LAND &&
        fs && fs->scene.map &&
        sdl_stack_tile_cost(fs, mct, slot0, REALMRUN_MOVE_LAND, sel->x, sel->y) ==
            REALMRUN_COST_IMPASSABLE &&
        sdl_stack_tile_cost(fs, mct, slot0, REALMRUN_MOVE_NAVAL, sel->x, sel->y) !=
            REALMRUN_COST_IMPASSABLE)
        subset_mtype = REALMRUN_MOVE_NAVAL;

    *out_mp = min_mp;
    *out_mtype = subset_mtype;
}

static uint16_t sdl_selected_subset_max_mp(const realmrun_frontend_session *fs,
                                           const realmrun_stack *sel,
                                           const realmrun_hud_view_model *hud)
{
    if (!sdl_has_selected_subset(sel, hud))
        return sdl_stack_max_mp(fs, sel);

    uint16_t max_mp = UINT16_MAX;
    for (int u = 0; u < sel->count; u++) {
        if ((hud->sidebar_unit_sel_mask & (1u << (unsigned)u)) != 0u &&
            sel->units[u].move_max < max_mp)
            max_mp = sel->units[u].move_max;
    }
    int m = (int)max_mp + realmrun_game_side_bonus(&fs->session.game, sel->side)->move;
    uint16_t allow = m < 0 ? 0u : (m > UINT16_MAX ? UINT16_MAX : (uint16_t)m);
    return realmrun_ench_apply_move(allow, sel->ench_mask);
}

static int sdl_selected_subset_naval_kind(const realmrun_stack *sel,
                                          const realmrun_hud_view_model *hud)
{
    if (!sdl_has_selected_subset(sel, hud))
        return realmrun_stack_naval_kind(sel);
    realmrun_stack sub = *sel;
    sub.count = 0;
    sub.unit_move_types_valid = 0u;
    for (int u = 0; u < sel->count; u++) {
        unsigned bit = 1u << (unsigned)u;
        if ((hud->sidebar_unit_sel_mask & bit) == 0u)
            continue;
        sub.units[sub.count] = sel->units[u];
        sub.unit_move_types[sub.count] = sel->unit_move_types[u];
        if ((sel->unit_move_types_valid & bit) != 0u)
            sub.unit_move_types_valid |= 1u << (unsigned)sub.count;
        sub.count++;
    }
    return realmrun_stack_naval_kind(&sub);
}

static void sdl_compact_defers(const realmrun_frontend_session *fs)
{
    if (!fs || !fs->scene.map)
        return;
    const realmrun_game *g = &fs->session.game;
    const realmrun_stack_pool *st = &g->stacks;
    size_t kept = 0u;
    for (size_t i = 0u; i < g_defer_count; i++) {
        const sdl_defer_entry *e = &g_defer_list[i];
        int slot = e->stack_idx;
        if (e->turn != g->turn || e->side != g->current ||
            slot < 0 || slot >= REALMRUN_STACK_POOL ||
            !st->stacks[slot].used || st->slot_gen[slot] != e->stack_gen ||
            e->unit_idx >= (uint8_t)st->stacks[slot].count ||
            st->stacks[slot].units[e->unit_idx].move_points > e->mp_at_defer ||
            e->tx >= fs->scene.map->width || e->ty >= fs->scene.map->height ||
            (g->fog.bits && realmrun_fog_explored(&g->fog, st->stacks[slot].side, e->tx, e->ty)))
            continue;
        g_defer_list[kept++] = *e;
    }
    g_defer_count = kept;
    sdl_rebuild_defer_counts();
}

static int sdl_reserve_stack_defer(const realmrun_frontend_session *fs, int count)
{
    sdl_compact_defers(fs);
    if (count <= 0)
        return 1;
    size_t need = (size_t)count;
    if (need > g_defer_cap - g_defer_count) {
        size_t cap = g_defer_cap ? g_defer_cap : 32u;
        while (cap < g_defer_count + need) {
            if (cap > SIZE_MAX / sizeof(*g_defer_list) / 2u)
                return 0;
            cap *= 2u;
        }
        sdl_defer_entry *list = realloc(g_defer_list, cap * sizeof(*list));
        if (!list)
            return 0;
        g_defer_list = list;
        g_defer_cap = cap;
    }
    return 1;
}

static int sdl_mark_stack_tile_deferred(const realmrun_frontend_session *fs,
                                         int idx, const realmrun_stack *sel,
                                         uint16_t tx, uint16_t ty)
{
    sdl_compact_defers(fs);
    const realmrun_game *g = &fs->session.game;
    const realmrun_stack_pool *st = &g->stacks;
    uint64_t gen = st->slot_gen[idx];
    realmrun_move_cost_table mct;
    int slot0 = sdl_build_session_move_costs(fs, &mct);
    uint8_t cur_mt = (uint8_t)sdl_effective_move_type(fs, &mct, slot0, sel);
    uint8_t recorded[REALMRUN_STACK_MAX_UNITS] = {0};
    uint16_t min_mp = realmrun_stack_move_points(sel);
    size_t need = 0u;
    for (int u = 0; u < sel->count; u++)
        need += sel->units[u].move_points <= min_mp;
    for (size_t i = 0u; i < g_defer_count; i++) {
        sdl_defer_entry *entry = &g_defer_list[i];
        if (entry->turn == g->turn && entry->side == sel->side &&
            entry->stack_idx == idx && entry->stack_gen == gen && entry->move_type == cur_mt &&
            entry->tx == tx && entry->ty == ty && entry->unit_idx < sel->count) {
            unsigned u = entry->unit_idx;
            if (sel->units[u].move_points > min_mp)
                continue;
            if (sel->units[u].move_points > entry->mp_at_defer)
                entry->mp_at_defer = sel->units[u].move_points;
            if (!recorded[u]) {
                recorded[u] = 1u;
                need--;
            }
        }
    }

    if (need > g_defer_cap - g_defer_count) {
        size_t cap = g_defer_cap ? g_defer_cap : 32u;
        while (cap < g_defer_count + need) {
            if (cap > SIZE_MAX / sizeof(*g_defer_list) / 2u)
                return 0;
            cap *= 2u;
        }
        sdl_defer_entry *list = realloc(g_defer_list, cap * sizeof(*list));
        if (!list)
            return 0;
        g_defer_list = list;
        g_defer_cap = cap;
    }
    for (int u = 0; u < sel->count; u++) {
        if (recorded[u] || sel->units[u].move_points > min_mp)
            continue;
        g_defer_list[g_defer_count++] = (sdl_defer_entry){
            g->turn, sel->side, idx, gen, (uint8_t)u, cur_mt, tx, ty, sel->units[u].move_points
        };
    }
    sdl_rebuild_defer_counts();
    g_hover_world_epoch++;
    return 1;
}

static void sdl_merge_stack_defer(const realmrun_frontend_session *fs,
                                  int dst_idx, int dst_base, int src_idx,
                                  uint64_t src_gen, int src_count)
{
    sdl_clear_subset_plot(dst_idx);
    sdl_clear_subset_plot(src_idx);
    const realmrun_stack_pool *st = &fs->session.game.stacks;
    size_t kept = 0u;
    for (size_t i = 0u; i < g_defer_count; i++) {
        sdl_defer_entry entry = g_defer_list[i];
        if (entry.stack_idx == src_idx) {
            if (entry.stack_gen != src_gen || entry.unit_idx >= src_count)
                continue;
            entry.stack_idx = dst_idx;
            entry.stack_gen = st->slot_gen[dst_idx];
            entry.unit_idx = (uint8_t)(dst_base + entry.unit_idx);
        }
        g_defer_list[kept++] = entry;
    }
    g_defer_count = kept;
    sdl_rebuild_defer_counts();
}

static int sdl_defer_lookup_ready(const realmrun_frontend_session *fs,
                                  int idx, const realmrun_stack *sel)
{
    return idx >= 0 && idx < REALMRUN_STACK_POOL && g_defer_stack_count[idx] != 0u &&
           fs && fs->opened && fs->hidden_map && fs->session.game.fog.bits &&
           fs->scene.map && sel && sel->used && sel->count > 0;
}

static int sdl_defer_entry_matches(const realmrun_frontend_session *fs,
                                  const sdl_defer_entry *e, int idx,
                                  const realmrun_stack *sel, unsigned sel_mask,
                                  realmrun_move_type cur_mtype)
{
    const realmrun_game *g = &fs->session.game;
    unsigned u = e->unit_idx;
    return e->stack_idx == idx && e->stack_gen == g->stacks.slot_gen[idx] &&
           e->turn == g->turn && e->side == g->current &&
           e->move_type == (uint8_t)cur_mtype && u < (unsigned)sel->count &&
           ((sel_mask >> u) & 1u) != 0u &&
           e->tx < fs->scene.map->width && e->ty < fs->scene.map->height &&
           sel->units[u].move_points <= e->mp_at_defer &&
           !realmrun_fog_explored(&g->fog, sel->side, e->tx, e->ty);
}

static int sdl_stack_mask_find_defer(const realmrun_frontend_session *fs,
                                     int idx, const realmrun_stack *sel,
                                     realmrun_move_type cur_mtype, unsigned sel_mask,
                                     int match_tile, unsigned tx, unsigned ty)
{
    if (!sdl_defer_lookup_ready(fs, idx, sel))
        return 0;

    for (size_t i = 0u; i < g_defer_count; i++) {
        const sdl_defer_entry *entry = &g_defer_list[i];
        if ((!match_tile || (entry->tx == tx && entry->ty == ty)) &&
            sdl_defer_entry_matches(fs, entry, idx, sel, sel_mask, cur_mtype))
            return 1;
    }
    return 0;
}

static int sdl_stack_mask_tile_deferred(const realmrun_frontend_session *fs,
                                        int idx, const realmrun_stack *sel,
                                        realmrun_move_type cur_mtype, unsigned sel_mask,
                                        unsigned tx, unsigned ty)
{
    return sdl_stack_mask_find_defer(fs, idx, sel, cur_mtype, sel_mask, 1, tx, ty);
}

static int sdl_stack_mask_has_any_defer(const realmrun_frontend_session *fs,
                                        int idx, const realmrun_stack *sel,
                                        realmrun_move_type cur_mtype, unsigned sel_mask)
{
    return sdl_stack_mask_find_defer(fs, idx, sel, cur_mtype, sel_mask, 0, 0u, 0u);
}

static uint64_t sdl_stack_mask_defer_hash(const realmrun_frontend_session *fs,
                                         int idx, const realmrun_stack *sel,
                                         realmrun_move_type cur_mtype, unsigned sel_mask)
{
    uint64_t h = 14695981039346656037ull;
    if (!sdl_defer_lookup_ready(fs, idx, sel))
        return h;
    for (size_t i = 0u; i < g_defer_count; i++) {
        const sdl_defer_entry *e = &g_defer_list[i];
        if (!sdl_defer_entry_matches(fs, e, idx, sel, sel_mask, cur_mtype))
            continue;
        uint64_t v = ((uint64_t)e->unit_idx << 32) | ((uint64_t)e->tx << 16) | (uint64_t)e->ty;
        h ^= v;
        h *= 1099511628211ull;
    }
    return h;
}

static int sdl_stack_pool_has_free_slot(const realmrun_stack_pool *st)
{
    if (!st) return 0;
    for (int i = 0; i < REALMRUN_STACK_POOL; i++)
        if (!st->stacks[i].used) return 1;
    return 0;
}

static int sdl_maybe_split_selected_subset(realmrun_frontend_session *fs,
                                           realmrun_hud_view_model *hud)
{
    if (!fs || !fs->opened || !hud) return -1;
    int idx = hud->selected_stack_index;
    if (idx < 0 || idx >= REALMRUN_STACK_POOL) return idx;
    realmrun_stack_pool *st = &fs->session.game.stacks;
    realmrun_stack *sel = realmrun_stack_at(st, idx);
    if (!sdl_has_selected_subset(sel, hud) || sel->side != fs->session.game.current)
        return idx;
    unsigned mask = hud->sidebar_unit_sel_mask;
    realmrun_unit tmp[REALMRUN_STACK_MAX_UNITS];
    uint8_t tmp_mt[REALMRUN_STACK_MAX_UNITS];
    uint8_t new_valid = 0u, new_spent = 0u;
    uint64_t orig_gen = st->slot_gen[idx];
    uint8_t new_unit_idx[REALMRUN_STACK_MAX_UNITS];
    int keep = 0, take = 0;
    for (int u = 0; u < sel->count; u++) {
        if (((mask >> (unsigned)u) & 1u) != 0u) continue;
        tmp[keep] = sel->units[u];
        tmp_mt[keep] = sel->unit_move_types[u];
        new_valid |= (uint8_t)(((sel->unit_move_types_valid >> u) & 1u) << keep);
        new_spent |= (uint8_t)(((sel->spent_zero_cap >> u) & 1u) << keep);
        new_unit_idx[u] = (uint8_t)keep;
        keep++;
    }
    for (int u = 0; u < sel->count; u++) {
        if (((mask >> (unsigned)u) & 1u) == 0u) continue;
        tmp[keep + take] = sel->units[u];
        tmp_mt[keep + take] = sel->unit_move_types[u];
        new_valid |= (uint8_t)(((sel->unit_move_types_valid >> u) & 1u) << (keep + take));
        new_spent |= (uint8_t)(((sel->spent_zero_cap >> u) & 1u) << (keep + take));
        new_unit_idx[u] = (uint8_t)take;
        take++;
    }
    realmrun_stack orig = *sel;
    for (int u = 0; u < sel->count; u++) {
        sel->units[u] = tmp[u];
        sel->unit_move_types[u] = tmp_mt[u];
    }
    sel->unit_move_types_valid = new_valid;
    sel->spent_zero_cap = new_spent;
    int ni = realmrun_game_split_stack(&fs->session.game, idx, take);
    if (ni < 0 || ni >= REALMRUN_STACK_POOL) {
        *sel = orig;
        return -1;
    }
    sdl_clear_subset_plot(idx);
    sdl_clear_subset_plot(ni);
    g_full_touch_gen = 0u;
    fs->session.game.stacks.stacks[ni].defending = orig.defending;
    fs->session.game.stacks.stacks[ni].done_turn = orig.done_turn;
    hud->stack_has_goal[ni] = 0u;
    g_goal_gen[ni] = 0u;
    g_goal_was_hostile[ni] = 0u;
    sdl_clear_stack_defer(ni);
    for (size_t i = 0u; i < g_defer_count; i++) {
        sdl_defer_entry *entry = &g_defer_list[i];
        if (entry->stack_idx != idx || entry->stack_gen != orig_gen ||
            entry->unit_idx >= orig.count)
            continue;
        if (((mask >> entry->unit_idx) & 1u) != 0u)
            entry->stack_idx = ni;
        entry->stack_gen = st->slot_gen[entry->stack_idx];
        entry->unit_idx = new_unit_idx[entry->unit_idx];
    }
    sdl_rebuild_defer_counts();
    g_hover_world_epoch++;
    realmrun_frontend_focus_stack_hero(fs, ni);
    realmrun_hud_select_stack(hud, fs, ni);
    return ni;
}

/* Losslessly rejoins an unmoved split stack (preserving all live unit structs, MP, unit_move_types, and spent_zero_cap from both halves, including after a paid fog probe, so units are not left detached on the starting tile). */
static int sdl_rollback_subset_split(realmrun_frontend_session *fs,
                                     realmrun_hud_view_model *hud,
                                     realmrun_redraw *rd,
                                     int orig_sel, uint64_t orig_gen,
                                     const realmrun_stack *orig_stack,
                                     uint8_t orig_mask,
                                     int split_idx, uint64_t split_gen,
                                     int split_count)
{
    if (orig_sel < 0 || orig_sel >= REALMRUN_STACK_POOL ||
        split_idx < 0 || split_idx >= REALMRUN_STACK_POOL)
        return 0;
    realmrun_stack_pool *st = &fs->session.game.stacks;
    realmrun_stack *sp = realmrun_stack_at(st, split_idx);
    realmrun_stack *op = realmrun_stack_at(st, orig_sel);
    if (!sp || !op || !sp->used || !op->used ||
        st->slot_gen[orig_sel] != orig_gen || st->slot_gen[split_idx] != split_gen ||
        split_count <= 0 || sp->count != split_count ||
        op->count != orig_stack->count - split_count ||
        sp->x != orig_stack->x || sp->y != orig_stack->y ||
        op->x != orig_stack->x || op->y != orig_stack->y ||
        op->ench_mask != sp->ench_mask || op->done_turn != sp->done_turn ||
        op->side != orig_stack->side || sp->side != orig_stack->side)
        return 0;

    realmrun_stack restored = *op;
    restored.count = orig_stack->count;
    restored.unit_move_types_valid = 0u;
    restored.spent_zero_cap = 0u;
    restored.ench_mask = op->ench_mask;
    restored.move_type = orig_stack->move_type;
    restored.summoned = orig_stack->summoned;
    uint8_t split_to_orig[REALMRUN_STACK_MAX_UNITS];
    uint8_t kept_to_orig[REALMRUN_STACK_MAX_UNITS];
    int ti = 0, ki = 0;
    for (int u = 0; u < orig_stack->count; u++) {
        const unsigned dst_bit = 1u << (unsigned)u;
        const realmrun_stack *source;
        int source_index;
        if ((orig_mask & dst_bit) != 0u) {
            if (ti >= split_count || sp->units[ti].kind != orig_stack->units[u].kind)
                return 0;
            source = sp;
            split_to_orig[ti] = (uint8_t)u;
            source_index = ti++;
        } else {
            if (ki >= op->count || op->units[ki].kind != orig_stack->units[u].kind)
                return 0;
            source = op;
            kept_to_orig[ki] = (uint8_t)u;
            source_index = ki++;
        }
        const unsigned src_bit = 1u << (unsigned)source_index;
        restored.units[u] = source->units[source_index];
        restored.unit_move_types[u] = source->unit_move_types[source_index];
        if ((source->unit_move_types_valid & src_bit) != 0u)
            restored.unit_move_types_valid |= (uint8_t)dst_bit;
        if ((source->spent_zero_cap & src_bit) != 0u)
            restored.spent_zero_cap |= (uint8_t)dst_bit;
    }
    if (ti != split_count || ki != op->count)
        return 0;

    hud->stack_has_goal[split_idx] = 0u;
    g_goal_gen[split_idx] = 0u;
    g_goal_was_hostile[split_idx] = 0u;
    for (size_t i = 0u; i < g_defer_count; i++) {
        sdl_defer_entry *entry = &g_defer_list[i];
        if (entry->stack_idx == split_idx && entry->stack_gen == split_gen &&
            entry->unit_idx < ti) {
            entry->stack_idx = orig_sel;
            entry->stack_gen = orig_gen;
            entry->unit_idx = split_to_orig[entry->unit_idx];
        } else if (entry->stack_idx == orig_sel && entry->stack_gen == orig_gen &&
                   entry->unit_idx < ki) {
            entry->unit_idx = kept_to_orig[entry->unit_idx];
        }
    }
    sdl_clear_stack_defer(split_idx);
    realmrun_stack_free(st, split_idx);
    *op = restored;
    realmrun_frontend_focus_stack_hero(fs, orig_sel);
    realmrun_hud_select_stack(hud, fs, orig_sel);
    hud->sidebar_unit_sel_mask = orig_mask;
    g_hover_world_epoch++;
    realmrun_hud_sync(hud, fs);
    realmrun_redraw_mark_all(rd);
    return 1;
}

static int sdl_step_selected_stack_ex(sdl_surface *surf,
                                      realmrun_frontend_session *fs,
                                      realmrun_hud_view_model *hud,
                                      realmrun_redraw *rd,
                                      int dx, int dy, int pref_def_x, int pref_def_y, int allow_merge)
{
    if (!fs || !fs->opened || !hud || !rd || (dx == 0 && dy == 0))
        return 0;
    int idx = hud->selected_stack_index;
    if (idx < 0 || idx >= REALMRUN_STACK_POOL)
        return 0;
    realmrun_stack_pool *st = &fs->session.game.stacks;
    int cur_side = fs->session.game.current;
    realmrun_stack *sel = realmrun_stack_at(st, idx);
    if (!sel || !sel->used || sel->side != cur_side || sel->count <= 0)
        return 0;

    int dir = sdl_dir_from_delta(dx, dy);
    hud->stack_dir[idx] = (uint8_t)dir;

    int nx = (int)sel->x + dx;
    int ny = (int)sel->y + dy;
    if (!fs->scene.map || nx < 0 || ny < 0 ||
        nx >= (int)fs->scene.map->width || ny >= (int)fs->scene.map->height) {
        realmrun_redraw_mark_all(rd);
        return 0;
    }

    if (realmrun_stack_move_points(sel) == 0) {
        realmrun_redraw_mark_all(rd);
        return 0;
    }
    sdl_surface *allied_notice_surf = sdl_is_side_ai(fs, cur_side) ? NULL : surf;
    if (sdl_tile_has_visible_ally(fs, cur_side, (unsigned)nx, (unsigned)ny))
        return sdl_block_allied_step(allied_notice_surf, rd);

    int hidden_ally = 0;
    int hidden_hostile_idx = -1;
    /* 2x2 city footprint matching city_index_at_tile, pathfinding, and hover */
    int target_city = -1;
    for (int ci = 0; ci < (int)fs->session.game.cities.count; ci++) {
        const realmrun_city *c = &fs->session.game.cities.cities[ci];
        if (!c->razed && c->side != cur_side &&
            nx >= (int)c->x && nx <= (int)c->x + 1 &&
            ny >= (int)c->y && ny <= (int)c->y + 1) {
            if (sdl_is_allied_target(fs, cur_side, c->side)) {
                if (fs->session.game.fog.bits &&
                    !realmrun_fog_visible(&fs->session.game.fog, cur_side, (unsigned)nx, (unsigned)ny)) {
                    hidden_ally = 1;
                    goto check_step_cost;
                }
                return sdl_block_allied_step(allied_notice_surf, rd);
            }
            target_city = ci;
            break;
        }
    }

    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        const realmrun_stack *other = &st->stacks[i];
        if (!other->used || other->count <= 0 || other->side == cur_side ||
            (int)other->x != nx || (int)other->y != ny ||
            !sdl_is_allied_target(fs, cur_side, other->side))
            continue;
        /* realmrun_game_stack_visible_to(..., allied=1) ignores REALMRUN_ENCH_INVISIBLE, so allies always see stacks on fog-visible tiles. */
        if (fs->session.game.fog.bits &&
            !realmrun_fog_visible(&fs->session.game.fog, cur_side, (unsigned)nx, (unsigned)ny)) {
            hidden_ally = 1;
            goto check_step_cost;
        }
        return sdl_block_allied_step(allied_notice_surf, rd);
    }

    int exact_vis_idx = -1, adj_vis_idx = -1, far_vis_idx = -1;
    int pref_vis_idx = -1;
    int hid_match_idx = -1;
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        const realmrun_stack *other = &st->stacks[i];
        if (!other->used || other->count <= 0 || other->side == cur_side ||
            sdl_is_allied_target(fs, cur_side, other->side))
            continue;
        int exact_match = ((int)other->x == nx && (int)other->y == ny);
        int match = exact_match;
        if (!match && target_city >= 0) {
            const realmrun_city *tc = &fs->session.game.cities.cities[target_city];
            if ((int)other->x >= (int)tc->x && (int)other->x <= (int)tc->x + 1 &&
                (int)other->y >= (int)tc->y && (int)other->y <= (int)tc->y + 1) {
                match = 1;
            }
        }
        if (!match)
            continue;
        int dest_explored = !fs->session.game.fog.bits ||
            realmrun_fog_explored(&fs->session.game.fog, cur_side, (unsigned)nx, (unsigned)ny);
        /* Adjacent stacks of cur_side detect REALMRUN_ENCH_INVISIBLE in
         * realmrun_game_stack_visible_to(), so any exact-tile enemy on a
         * fog-visible tile is already visible and matches exact_vis_idx;
         * hid_match_idx only handles fog-dark tiles where revealing (nx, ny)
         * immediately exposes the defender. */
        if (exact_match && realmrun_game_stack_visible_to(&fs->session.game, other, cur_side, 0)) {
            if (exact_vis_idx < 0)
                exact_vis_idx = i;
        } else if (!exact_match && dest_explored &&
                   realmrun_game_stack_visible_to(&fs->session.game, other, cur_side, 0) &&
                   !sdl_tile_has_visible_ally(fs, cur_side, other->x, other->y)) {
            /* The first visible non-allied stack in slot order on (def_x, def_y) matches visible_foreign_stack_at() in realmrun_game_attack(). */
            if (pref_def_x >= 0 && pref_def_y >= 0 &&
                (int)other->x == pref_def_x && (int)other->y == pref_def_y) {
                if (pref_vis_idx < 0)
                    pref_vis_idx = i;
            }
            int dx = (int)other->x - (int)sel->x;
            int dy = (int)other->y - (int)sel->y;
            if (dx >= -1 && dx <= 1 && dy >= -1 && dy <= 1) {
                if (adj_vis_idx < 0)
                    adj_vis_idx = i;
            } else if (far_vis_idx < 0) {
                far_vis_idx = i;
            }
        /* An invisible off-tile garrison on an already fog-visible tile is intentionally
         * not exposed from distance 2; stepping onto empty (nx, ny) leaves the city
         * uncaptured (sdl_check_city_capture_at checks all 4 tiles) and detects it. */
        } else if (exact_match && hid_match_idx < 0 &&
                   fs->session.game.fog.bits &&
                   !realmrun_fog_visible(&fs->session.game.fog, cur_side, (unsigned)nx, (unsigned)ny)) {
            hid_match_idx = i;
        }
    }

    if (pref_def_x >= 0 && pref_def_y >= 0) {
        if (pref_def_x == nx && pref_def_y == ny) {
            if (exact_vis_idx < 0 && hid_match_idx < 0) {
                if (fs->session.game.fog.bits &&
                    !realmrun_fog_visible(&fs->session.game.fog, cur_side, (unsigned)nx, (unsigned)ny)) {
                    /* Intentional fog-of-war contract: retrying a targeted attack on a fog-dark tile performs the same paid radius-0 reveal
                     * without entering whether the defender stayed or left, preventing 0-MP occupancy probing. */
                    hidden_hostile_idx = 0;
                    goto check_step_cost;
                }
                /* Player explicitly targeted a defender on (nx, ny); if it left
                 * before the final step, do not silently attack a different garrison. */
                realmrun_redraw_mark_all(rd);
                return 0;
            }
        } else {
            if (pref_vis_idx < 0) {
                realmrun_redraw_mark_all(rd);
                return 0;
            }
            if (exact_vis_idx >= 0) {
                const realmrun_stack *ps = &st->stacks[pref_vis_idx];
                int pdx = (int)ps->x - (int)sel->x;
                int pdy = (int)ps->y - (int)sel->y;
                if (pdx >= -1 && pdx <= 1 && pdy >= -1 && pdy <= 1 && (pdx || pdy))
                    exact_vis_idx = -1;
                else {
                    realmrun_redraw_mark_all(rd);
                    return 0;
                }
            }
        }
    }

    int pref_is_adj = 0;
    if (pref_vis_idx >= 0) {
        const realmrun_stack *ps = &st->stacks[pref_vis_idx];
        int pdx = (int)ps->x - (int)sel->x;
        int pdy = (int)ps->y - (int)sel->y;
        pref_is_adj = pdx >= -1 && pdx <= 1 && pdy >= -1 && pdy <= 1 && (pdx || pdy);
    }

    int vis_match_idx = (exact_vis_idx >= 0) ? exact_vis_idx
                      : (pref_is_adj ? pref_vis_idx
                      : ((pref_def_x < 0 && adj_vis_idx >= 0) ? adj_vis_idx
                      : (hid_match_idx >= 0 ? -1
                      : (pref_vis_idx >= 0 ? pref_vis_idx : (pref_def_x < 0 ? far_vis_idx : -1)))));
    if (vis_match_idx >= 0) {
        const realmrun_stack *other = &st->stacks[vis_match_idx];
        unsigned orig_ax = sel->x;
        unsigned orig_ay = sel->y;
        unsigned def_x = other->x;
        unsigned def_y = other->y;
        /* Ensure attacker is on an 8-neighbour of (def_x, def_y) so
         * realmrun_game_attack always resolves multi-tile castle garrisons. */
        int adx = (int)def_x - (int)sel->x;
        int ady = (int)def_y - (int)sel->y;
        int needs_staging = (adx < -1 || adx > 1 || ady < -1 || ady > 1 || (adx == 0 && ady == 0));
        uint16_t off_tile_entry_cost = 0u;
        if (needs_staging && ((int)def_x != nx || (int)def_y != ny)) {
            realmrun_move_cost_table mct;
            int slot0 = sdl_build_session_move_costs(fs, &mct);
            realmrun_move_type mt = sdl_effective_move_type(fs, &mct, slot0, sel);
            uint16_t sc = sdl_stack_tile_cost(fs, &mct, slot0, mt,
                                              (unsigned)nx, (unsigned)ny);
            uint16_t eff_sc = (sc == 0u) ? 1u : sc;
            if (sc == REALMRUN_COST_IMPASSABLE || eff_sc > sdl_stack_max_mp(fs, sel) ||
                realmrun_stack_move_points(sel) < eff_sc) {
                realmrun_redraw_mark_all(rd);
                return 0;
            }
            off_tile_entry_cost = eff_sc;
        }
        if (needs_staging) {
            for (int k = 0; k < REALMRUN_STACK_POOL; k++) {
                const realmrun_stack *occupant = &st->stacks[k];
                if (k != idx && occupant->used && occupant->count > 0 && occupant->side != cur_side &&
                    (int)occupant->x == nx && (int)occupant->y == ny) {
                    if (off_tile_entry_cost > 0u)
                        realmrun_stack_spend(sel, off_tile_entry_cost);
                    if (fs->session.game.fog.bits)
                        (void)realmrun_fog_reveal(&fs->session.game.fog, cur_side,
                                                 (unsigned)nx, (unsigned)ny, 0u);
                    g_hover_world_epoch++;
                    realmrun_hud_sync(hud, fs);
                    sdl_clear_turn_gate(fs, hud);
                    if (sdl_is_allied_target(fs, cur_side, occupant->side))
                        return sdl_block_allied_step(allied_notice_surf, rd);
                    realmrun_redraw_mark_all(rd);
                    return 0;
                }
            }
            sel->x = (uint16_t)nx;
            sel->y = (uint16_t)ny;

            /* Staging can reveal an earlier defender slot. Match visible_foreign_stack_at(). */
            for (int first_idx = 0; first_idx < REALMRUN_STACK_POOL; first_idx++) {
                const realmrun_stack *s = realmrun_stack_at_const(st, first_idx);
                if (!s || s->count <= 0 || s->side == cur_side || s->x != def_x || s->y != def_y)
                    continue;
                int allied = sdl_is_allied_target(fs, cur_side, s->side);
                if (!realmrun_game_stack_visible_to(&fs->session.game, s, cur_side, allied))
                    continue;
                if (allied) {
                    sel->x = orig_ax;
                    sel->y = orig_ay;
                    return sdl_block_allied_step(allied_notice_surf, rd);
                }
                vis_match_idx = first_idx;
                other = &st->stacks[vis_match_idx];
                break;
            }
        }

        realmrun_stack atk_pre = *sel;
        atk_pre.x = (uint16_t)orig_ax;
        atk_pre.y = (uint16_t)orig_ay;
        realmrun_stack def_pre = *other;
        realmrun_combat_stack cat_pre, cdef_pre;
        realmrun_game_build_combat_stack(&fs->session.game, &atk_pre, &cat_pre);
        realmrun_game_build_combat_stack(&fs->session.game, &def_pre, &cdef_pre);
        int def_city = target_city;
        if (def_city < 0) {
            for (int ci = 0; ci < (int)fs->session.game.cities.count; ci++) {
                const realmrun_city *c = &fs->session.game.cities.cities[ci];
                if (!c->razed &&
                    (int)def_x >= (int)c->x && (int)def_x <= (int)c->x + 1 &&
                    (int)def_y >= (int)c->y && (int)def_y <= (int)c->y + 1) {
                    def_city = ci;
                    break;
                }
            }
        }
        realmrun_combat_env cenv = {0};
        realmrun_game_terrain_token_at(&fs->session.game, def_x, def_y,
                                       cenv.terrain, sizeof(cenv.terrain));
        if (def_city >= 0) {
            cenv.in_city = 1;
            cenv.city_defence = fs->session.game.cities.cities[def_city].defence;
        }
        realmrun_combat_stack cat_sim = cat_pre;
        realmrun_combat_stack cdef_sim = cdef_pre;
        realmrun_rng rng_copy = fs->session.game.rng;
        realmrun_combat_event ev_buf[64];
        realmrun_combat_log clog = { ev_buf, 64, 0, 0 };
        realmrun_combat_result cres;
        memset(&cres, 0, sizeof(cres));
        (void)realmrun_combat_resolve_cfg(&cat_sim, &cdef_sim, &cenv,
                                          fs->session.game.rules,
                                          fs->session.game.codepatch,
                                          &rng_copy, NULL, 0, &clog, &cres);

        realmrun_city def_city_pre;
        int have_def_city_pre = 0;
        int deferred_capture_fog = 0;
        int core_debarked_embarked = 0;
        int pre_conquest_seq = fs->session.game.conquest_seq;
        int pre_conquest_head = fs->session.game.conquest_head;
        realmrun_conquest pre_conquest_slot;
        memset(&pre_conquest_slot, 0, sizeof(pre_conquest_slot));
        int have_pre_conquest_slot =
            (pre_conquest_head >= 0 && pre_conquest_head < REALMRUN_GAME_CONQUESTS_MAX);
        if (have_pre_conquest_slot)
            pre_conquest_slot = fs->session.game.conquests[pre_conquest_head];
        if (def_city >= 0 && def_city < (int)fs->session.game.cities.count &&
            fs->session.game.cities.cities[def_city].side != cur_side &&
            !fs->session.game.cities.cities[def_city].razed) {
            def_city_pre = fs->session.game.cities.cities[def_city];
            have_def_city_pre = 1;
        }

        realmrun_fog *fog = &fs->session.game.fog;
        size_t fog_bytes = 0;
        uint8_t *fog_bits_pre = NULL;
        uint8_t *fog_own_bits_pre = NULL;
        if ((have_def_city_pre || needs_staging) && fog->bits && fog->stride > 0 && fog->side_count > 0) {
            fog_bytes = (size_t)fog->side_count * 2u * fog->stride;
            if (fog_bytes > g_fog_snap_cap) {
                uint8_t *grown = realloc(g_fog_snap_bits, fog_bytes);
                if (grown) {
                    g_fog_snap_bits = grown;
                    grown = realloc(g_fog_snap_own, fog_bytes);
                }
                if (!grown) {
                    sel->x = orig_ax;
                    sel->y = orig_ay;
                    snprintf(g_ui_banner, sizeof(g_ui_banner), "OUT OF MEMORY - ATTACK CANCELLED");
                    g_ui_banner_until = SDL_GetTicks() + 2500u;
                    realmrun_redraw_mark_all(rd);
                    return -1;
                }
                g_fog_snap_own = grown;
                g_fog_snap_cap = fog_bytes;
            }
            fog_bits_pre = g_fog_snap_bits;
            if (fog->own_bits)
                fog_own_bits_pre = g_fog_snap_own;
            memcpy(fog_bits_pre, fog->bits, fog_bytes);
            if (fog_own_bits_pre)
                memcpy(fog_own_bits_pre, fog->own_bits, fog_bytes);
        }

        realmrun_game_attack_result atk_res;
        memset(&atk_res, 0, sizeof(atk_res));
        unsigned atk_pre_sight = realmrun_game_stack_sight(&fs->session.game, &atk_pre);
        unsigned def_pre_sight = realmrun_game_stack_sight(&fs->session.game, &def_pre);
        uint64_t atk_pre_gen = st->slot_gen[idx];
        int atk_has_defer = sdl_stack_has_defer_entries(idx, atk_pre_gen);
        realmrun_err atk_err = realmrun_session_attack(&fs->session, idx, def_x, def_y, &atk_res);
        if (atk_err != REALMRUN_OK) {
            sel->x = orig_ax;
            sel->y = orig_ay;
            if (have_def_city_pre) {
                fs->session.game.cities.cities[def_city] = def_city_pre;
                fs->session.game.conquest_seq = pre_conquest_seq;
                fs->session.game.conquest_head = pre_conquest_head;
                if (have_pre_conquest_slot)
                    fs->session.game.conquests[pre_conquest_head] = pre_conquest_slot;
            }
            if (fog_bits_pre)
                memcpy(fog->bits, fog_bits_pre, fog_bytes);
            if (fog_own_bits_pre)
                memcpy(fog->own_bits, fog_own_bits_pre, fog_bytes);
            if (atk_err == REALMRUN_E_NOMEM) {
                snprintf(g_ui_banner, sizeof(g_ui_banner), "OUT OF MEMORY - ATTACK CANCELLED");
                g_ui_banner_until = SDL_GetTicks() + 2500u;
                realmrun_redraw_mark_all(rd);
                return -1;
            }
            if (realmrun_stack_move_points(sel) > 0u) {
                snprintf(g_ui_banner, sizeof(g_ui_banner), "CANNOT ATTACK TARGET");
                g_ui_banner_until = SDL_GetTicks() + 2500u;
            }
            realmrun_redraw_mark_all(rd);
            return 0;
        }
        const realmrun_stack *atk_post = realmrun_stack_at_const(st, idx);
        if (!atk_post || !atk_post->used || atk_post->count != atk_pre.count)
            sdl_clear_subset_plot(idx);
        const realmrun_stack *def_post = realmrun_stack_at_const(st, vis_match_idx);
        if (!def_post || !def_post->used || def_post->count != def_pre.count)
            sdl_clear_subset_plot(vis_match_idx);
        if (!atk_post || !atk_post->used || atk_post->count <= 0) {
            sdl_clear_stack_defer(idx);
        } else if (atk_has_defer) {
            int atk_new_u[REALMRUN_STACK_MAX_UNITS];
            int next = 0;
            for (int u = 0; u < REALMRUN_STACK_MAX_UNITS; u++)
                atk_new_u[u] = (u < atk_pre.count && ((atk_res.attacker_alive_mask >> (unsigned)u) & 1u) != 0u)
                                   ? next++ : -1;
            sdl_remap_stack_defer(idx, atk_pre_gen, atk_new_u);
        }

        /* Intentionally defer city capture for both human and AI until post-combat
         * tile entry is validated below; sdl_check_city_capture_at() opens the
         * disposition modal for human sides and auto-occupies for AI sides. */
        if (have_def_city_pre && atk_res.city_captured) {
            if (atk_pre.move_type == REALMRUN_MOVE_NAVAL && realmrun_stack_naval_kind(&atk_pre) == 0) {
                realmrun_stack *s_now = realmrun_stack_at(st, idx);
                if (s_now && s_now->used && s_now->count > 0 && s_now->move_type != REALMRUN_MOVE_NAVAL) {
                    core_debarked_embarked = 1;
                    s_now->move_type = REALMRUN_MOVE_NAVAL;
                }
            }
            fs->session.game.cities.cities[def_city] = def_city_pre;
            fs->session.game.conquest_seq = pre_conquest_seq;
            fs->session.game.conquest_head = pre_conquest_head;
            if (have_pre_conquest_slot)
                fs->session.game.conquests[pre_conquest_head] = pre_conquest_slot;
            deferred_capture_fog = 1;
        }
        if ((deferred_capture_fog || needs_staging) && (fog_bits_pre || fog_own_bits_pre)) {
            if (fog_bits_pre)
                memcpy(fog->bits, fog_bits_pre, fog_bytes);
            if (fog_own_bits_pre)
                memcpy(fog->own_bits, fog_own_bits_pre, fog_bytes);
            sdl_refresh_fog_square(&fs->session.game, def_pre.side, def_x, def_y, def_pre_sight);
            const realmrun_stack *def_now = realmrun_stack_at_const(st, vis_match_idx);
            if (def_now && def_now->used && def_now->count > 0 &&
                def_now->side == def_pre.side &&
                (def_now->x != def_x || def_now->y != def_y))
                (void)realmrun_fog_reveal(&fs->session.game.fog, def_now->side,
                                         def_now->x, def_now->y,
                                         realmrun_game_stack_sight(&fs->session.game, def_now));
        }
        realmrun_frontend_notify_sfx(fs, REALMRUN_SFX_COMBAT);
        int attacker_won = (atk_res.outcome == REALMRUN_COMBAT_ATTACKER_WINS);
        sdl_post_combat_hero_rewards(fs, &atk_pre, &def_pre, idx,
                                     cur_side, def_pre.side,
                                     attacker_won, def_city >= 0,
                                     attacker_won ? def_x : orig_ax,
                                     attacker_won ? def_y : orig_ay);
        if (surf && surf->fb) {
            if (sdl_show_combat_screen(surf, fs, hud, &atk_pre, &def_pre,
                                       &cat_pre, &cdef_pre, &cat_sim, &cdef_sim, &cenv,
                                       ev_buf, clog.count,
                                       attacker_won))
                g_quit_requested = 1;
        }

        sel = realmrun_stack_at(st, idx);
        if (sel && sel->used && sel->count > 0) {
            int advanced = 0;
            int was_relocated = !(sel->x == orig_ax && sel->y == orig_ay) &&
                                !(sel->x == (unsigned)nx && sel->y == (unsigned)ny) &&
                                !(sel->x == def_x && sel->y == def_y);
            if (!was_relocated) {
                sel->x = orig_ax;
                sel->y = orig_ay;
            }
            if (needs_staging && fs->session.game.fog.bits)
                sdl_refresh_fog_square(&fs->session.game, cur_side, (unsigned)nx, (unsigned)ny, atk_pre_sight);
            uint16_t mp_left = realmrun_stack_move_points(sel);
            /* Intentional entry-cost floor: off-tile city assaults stage across (nx, ny)
             * and always pay at least off_tile_entry_cost even if another defender blocks
             * advancement, preventing repeated fights across expensive terrain for 2 MP. */
            uint16_t base_cost = (off_tile_entry_cost > 2u) ? off_tile_entry_cost : 2u;
            uint16_t base_rem = (base_cost > 1u) ? (uint16_t)(base_cost - 1u) : 0u;
            uint16_t combat_spent = (mp_left >= base_rem) ? base_rem : mp_left;
            if (combat_spent > 0u) realmrun_stack_spend(sel, combat_spent);
            uint16_t total_spent = (uint16_t)(1u + combat_spent);
            if ((deferred_capture_fog || needs_staging) && fs->session.game.fog.bits) {
                unsigned sight = realmrun_game_stack_sight(&fs->session.game, sel);
                if (was_relocated || sight != atk_pre_sight)
                    sdl_refresh_fog_square(&fs->session.game, cur_side, orig_ax, orig_ay, atk_pre_sight);
                if (was_relocated)
                    realmrun_fog_reveal(&fs->session.game.fog, cur_side, sel->x, sel->y, sight);
            }
            if (attacker_won && !was_relocated) {
                int vis_blocker = 0;
                int exact_hid_blocker = 0;
                for (int k = 0; k < REALMRUN_STACK_POOL; k++) {
                    const realmrun_stack *rem = &st->stacks[k];
                    if (!rem->used || rem->count <= 0 || rem->side == cur_side)
                        continue;
                    if ((int)rem->x == nx && (int)rem->y == ny) {
                        if (!fs->session.game.fog.bits ||
                            realmrun_game_stack_visible_to(&fs->session.game, rem, cur_side, 0)) {
                            vis_blocker = 1;
                            break;
                        }
                        exact_hid_blocker = 1;
                    } else if (target_city >= 0 && !fs->session.game.cities.cities[target_city].razed &&
                         !sdl_is_allied_target(fs, cur_side, rem->side) &&
                         realmrun_game_stack_visible_to(&fs->session.game, rem, cur_side, 0) &&
                         !sdl_tile_has_visible_ally(fs, cur_side, rem->x, rem->y) &&
                         (int)rem->x >= (int)fs->session.game.cities.cities[target_city].x &&
                         (int)rem->x <= (int)fs->session.game.cities.cities[target_city].x + 1 &&
                         (int)rem->y >= (int)fs->session.game.cities.cities[target_city].y &&
                         (int)rem->y <= (int)fs->session.game.cities.cities[target_city].y + 1) {
                        vis_blocker = 1;
                        break;
                    }
                }
                realmrun_move_cost_table amct;
                int aslot0 = sdl_build_session_move_costs(fs, &amct);
                realmrun_move_type amt = core_debarked_embarked ? REALMRUN_MOVE_LAND :
                    sdl_effective_move_type(fs, &amct, aslot0, sel);
                uint16_t acost = sdl_stack_tile_cost(fs, &amct, aslot0, amt,
                                                     (unsigned)nx, (unsigned)ny);
                uint16_t aeff = (acost == 0u) ? 1u : acost;
                uint16_t extra = (aeff > total_spent) ? (uint16_t)(aeff - total_spent) : 0u;
                if (!vis_blocker && !exact_hid_blocker && acost != REALMRUN_COST_IMPASSABLE &&
                    aeff <= sdl_stack_max_mp(fs, sel) &&
                    realmrun_stack_move_points(sel) >= extra) {
                    if (extra > 0u) realmrun_stack_spend(sel, extra);
                    realmrun_stack_set_pos(sel, (unsigned)nx, (unsigned)ny);
                    if (core_debarked_embarked) {
                        sel->move_type = REALMRUN_MOVE_LAND;
                        realmrun_game_recompute_stack_move_type(&fs->session.game, sel);
                    } else if (sel->move_type == REALMRUN_MOVE_LAND && amt == REALMRUN_MOVE_NAVAL)
                        sel->move_type = REALMRUN_MOVE_NAVAL;
                    /* Warlords III (1998) skips auto-merging at intermediate waypoints, even at 0 MP.
                     * The mover keeps its saved destination and the parked stack its order. 'G' groups them. */
                    if (allow_merge) {
                        for (int mi = 0; mi < REALMRUN_STACK_POOL; mi++) {
                            if (mi == idx) continue;
                            const realmrun_stack *other = &st->stacks[mi];
                            if (!other->used || other->count <= 0 || other->side != cur_side) continue;
                            if ((int)other->x != nx || (int)other->y != ny) continue;
                            int dst_base = other->count;
                            uint64_t src_gen = st->slot_gen[idx];
                            int src_count = sel->count;
                            if (realmrun_stack_merge(st, mi, idx) == REALMRUN_OK) {
                                hud->stack_has_goal[idx] = 0u;
                                g_goal_gen[idx] = 0u;
                                sdl_merge_stack_defer(fs, mi, dst_base, idx, src_gen, src_count);
                                idx = mi;
                                sel = realmrun_stack_at(st, idx);
                                hud->stack_dir[idx] = (uint8_t)dir;
                                if (hud->selected_stack_index != idx)
                                    realmrun_hud_select_stack(hud, fs, idx);
                                break;
                            }
                        }
                    }
                    if (fs->session.game.fog.bits)
                        sdl_refresh_fog_square(&fs->session.game, cur_side, orig_ax, orig_ay, atk_pre_sight);
                    if (fs->session.game.fog.cells)
                        (void)realmrun_fog_reveal(&fs->session.game.fog, cur_side, nx, ny,
                                realmrun_game_stack_sight(&fs->session.game, sel));
                    advanced = 1;
                } else if (!vis_blocker && exact_hid_blocker && fs->session.game.fog.bits &&
                           acost != REALMRUN_COST_IMPASSABLE &&
                           aeff <= sdl_stack_max_mp(fs, sel) &&
                           realmrun_stack_move_points(sel) >= extra) {
                    if (extra > 0u) realmrun_stack_spend(sel, extra);
                    (void)realmrun_fog_reveal(&fs->session.game.fog, cur_side,
                                             (unsigned)nx, (unsigned)ny, 0u);
                }
            }
            if (attacker_won && advanced) {
                sdl_check_ground_item_pickup(fs, hud, cur_side, (unsigned)nx, (unsigned)ny);
                sdl_check_city_capture_at(fs, hud, cur_side, nx, ny);
                (void)realmrun_frontend_check_step_events(
                    fs, cur_side, idx, (unsigned)nx, (unsigned)ny, NULL);
            }
        } else {
            if (needs_staging && fs->session.game.fog.bits)
                sdl_refresh_fog_square(&fs->session.game, cur_side, (unsigned)nx, (unsigned)ny, atk_pre_sight);
            if ((deferred_capture_fog || needs_staging) && fs->session.game.fog.bits)
                sdl_refresh_fog_square(&fs->session.game, cur_side, orig_ax, orig_ay, atk_pre_sight);
            sdl_focus_active_side_stack(fs, hud);
        }
        g_hover_world_epoch++;
        realmrun_hud_sync(hud, fs);
        sdl_clear_turn_gate(fs, hud);
        realmrun_redraw_mark_all(rd);
        (void)sdl_update_eliminations_and_check_endgame(surf, fs, hud);
        if (surf) surf->movement_seq++;
        return 2; /* combat resolved: stop multi-step march */
    }
    if (hid_match_idx >= 0) {
        hidden_hostile_idx = hid_match_idx;
        goto check_step_cost;
    }

check_step_cost:;
    realmrun_move_cost_table mct;
    int slot0 = sdl_build_session_move_costs(fs, &mct);
    realmrun_move_type eff_mtype = sdl_effective_move_type(fs, &mct, slot0, sel);
    uint16_t step_cost = sdl_stack_tile_cost(fs, &mct, slot0, eff_mtype,
                                             (unsigned)nx, (unsigned)ny);
    uint16_t max_mp = sdl_stack_max_mp(fs, sel);
    uint16_t eff_cost = (step_cost == 0u) ? 1u : step_cost;
    int step_unexplored = (fs->hidden_map && fs->session.game.fog.bits &&
        !realmrun_fog_explored(&fs->session.game.fog, cur_side, (unsigned)nx, (unsigned)ny));
    uint16_t cur_mp = realmrun_stack_move_points(sel);
    if (step_cost == REALMRUN_COST_IMPASSABLE || cur_mp < eff_cost) {
        if (step_unexplored && cur_mp > 0u) {
            if ((step_cost == REALMRUN_COST_IMPASSABLE || eff_cost > max_mp) &&
                cur_mp >= max_mp && max_mp > 0u) {
                realmrun_stack_spend(sel, max_mp);
                (void)realmrun_fog_reveal(&fs->session.game.fog, cur_side,
                                         (unsigned)nx, (unsigned)ny, 0u);
            } else {
                realmrun_stack_spend(sel, cur_mp);
            }
            g_hover_world_epoch++;
            realmrun_hud_sync(hud, fs);
            sdl_clear_turn_gate(fs, hud);
        }
        realmrun_redraw_mark_all(rd);
        return 0;
    }
    if (hidden_ally) {
        realmrun_stack_spend(sel, eff_cost);
        (void)realmrun_fog_reveal(&fs->session.game.fog, cur_side, (unsigned)nx, (unsigned)ny, 0u);
        realmrun_hud_sync(hud, fs);
        sdl_clear_turn_gate(fs, hud);
        g_hover_world_epoch++;
        return sdl_block_allied_step(allied_notice_surf, rd);
    }
    /* Fog discovery costs the tile's entry cost when affordable, or the full
     * movement budget (max_mp) for impassable or over-budget tiles, regardless of occupancy. */
    if (hidden_hostile_idx >= 0) {
        realmrun_stack_spend(sel, eff_cost);
        if (fs->session.game.fog.bits)
            (void)realmrun_fog_reveal(&fs->session.game.fog, cur_side,
                                     (unsigned)nx, (unsigned)ny, 0u);
        g_hover_world_epoch++;
        realmrun_hud_sync(hud, fs);
        sdl_clear_turn_gate(fs, hud);
        realmrun_redraw_mark_all(rd);
        return 0;
    }
    realmrun_stack_spend(sel, eff_cost);
    if (surf) surf->movement_seq++;
    realmrun_stack_set_pos(sel, (unsigned)nx, (unsigned)ny);
    if (sel->move_type == REALMRUN_MOVE_LAND && eff_mtype == REALMRUN_MOVE_NAVAL)
        sel->move_type = REALMRUN_MOVE_NAVAL;

    /* Merge onto another friendly stack at (nx, ny) if room allows */
    if (allow_merge) {
        for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
            if (i == idx) continue;
            const realmrun_stack *other = &st->stacks[i];
            if (!other->used || other->count <= 0 || other->side != cur_side) continue;
            if ((int)other->x == nx && (int)other->y == ny) {
                int dst_base = st->stacks[i].count;
                uint64_t src_gen = st->slot_gen[idx];
                int src_count = sel->count;
                if (realmrun_stack_merge(st, i, idx) == REALMRUN_OK) {
                    hud->stack_has_goal[idx] = 0u;
                    g_goal_gen[idx] = 0u;
                    sdl_merge_stack_defer(fs, i, dst_base, idx, src_gen, src_count);
                    idx = i;
                    hud->stack_dir[idx] = (uint8_t)dir;
                    break;
                }
            }
        }
    }

    hud->stack_anim[idx] = (uint8_t)((hud->stack_anim[idx] + 1u) & 3u);

    if (fs->session.game.fog.cells)
        (void)realmrun_fog_reveal(&fs->session.game.fog, cur_side, nx, ny,
                                    realmrun_game_stack_sight(&fs->session.game, &st->stacks[idx]));

    /* Ground-item pickup runs FIRST so a capture modal opened next cannot
     * skip the pickup (both write hud->dialog; the capture disposition is
     * the modal that must survive, the item is already collected). */
    sdl_check_ground_item_pickup(fs, hud, cur_side, (unsigned)nx, (unsigned)ny);
    sdl_check_city_capture_at(fs, hud, cur_side, nx, ny);
    (void)realmrun_frontend_check_step_events(fs, cur_side, idx,
                                              (unsigned)nx, (unsigned)ny, NULL);
    (void)sdl_update_eliminations_and_check_endgame(surf, fs, hud);

    /* Keep the map stationary while figures walk across the viewport; only
     * scroll when the stack steps within 1 tile of the viewport border. */
    int tp = (int)(fs->view.tile_px ? fs->view.tile_px : 48u);
    int px = nx * tp;
    int py = ny * tp;
    int sx = (int)fs->view.scroll_x;
    int sy = (int)fs->view.scroll_y;
    int vw = (int)fs->view.view_w;
    int vh = (int)fs->view.view_h;
    int scroll_dx = 0, scroll_dy = 0;
    int margin_x = (vw > tp * 4) ? tp : 0;
    int margin_y = (vh > tp * 4) ? tp : 0;
    if (px < sx + margin_x)
        scroll_dx = px - (sx + margin_x);
    else if (px + tp > sx + vw - margin_x)
        scroll_dx = (px + tp) - (sx + vw - margin_x);
    if (py < sy + margin_y)
        scroll_dy = py - (sy + margin_y);
    else if (py + tp > sy + vh - margin_y)
        scroll_dy = (py + tp) - (sy + vh - margin_y);
    if (scroll_dx != 0 || scroll_dy != 0)
        realmrun_frontend_session_scroll(fs, scroll_dx, scroll_dy);

    if (hud->selected_stack_index != idx)
        realmrun_hud_select_stack(hud, fs, idx);
    g_hover_world_epoch++;
    realmrun_hud_sync(hud, fs);
    sdl_clear_turn_gate(fs, hud);
    realmrun_redraw_mark_all(rd);
    return 1;
}

static int sdl_step_selected_stack(sdl_surface *surf, realmrun_frontend_session *fs, realmrun_hud_view_model *hud, realmrun_redraw *rd, int dx, int dy) { return sdl_step_selected_stack_ex(surf, fs, hud, rd, dx, dy, -1, -1, 1); }

static uint16_t sdl_fog_safe_unk_cost(const realmrun_map *map,
                                     const realmrun_move_cost_table *mct,
                                     int slot0, realmrun_move_type mtype)
{
    if ((int)mtype < 0 || (int)mtype >= REALMRUN_MOVE_TYPE_COUNT)
        mtype = REALMRUN_MOVE_LAND;
    uint16_t best = 0u;
    size_t classes = slot0 ? 32u : sizeof(mct->enter[mtype]) / sizeof(mct->enter[mtype][0]);
    for (size_t s = 0; s < classes; s++) {
        uint8_t probe[REALMRUN_MAP_CELL] = {0};
        probe[slot0 ? 0 : REALMRUN_CELL_CLASS] = (uint8_t)s;
        realmrun_map pm = *map;
        pm.width = 1;
        pm.height = 1;
        pm.row_stride = 1;
        pm.log2_stride = 0;
        pm.padded_tiles = 1;
        pm.cells = probe;
        pm.cell_bytes = sizeof(probe);
        uint16_t c = slot0 ? realmrun_move_tile_cost_slot0(mct, mtype, &pm, 0, 0)
                           : realmrun_move_tile_cost(mct, mtype, &pm, 0, 0);
        if (c != REALMRUN_COST_IMPASSABLE) {
            if (c == 0u) c = 1u;
            if (best == 0u || c < best)
                best = c;
            if (best == 1u) break;
        }
    }
    return best ? best : REALMRUN_COST_IMPASSABLE;
}

static void sdl_populate_hud_path_ex(const realmrun_frontend_session *fs,
                                     realmrun_hud_view_model *hud,
                                     const realmrun_point *path,
                                     size_t path_len,
                                     int first_step_idx, int force_next_turn,
                                     int pref_x, int pref_y)
{
    g_path_next_turn_side = -1;
    if (!fs || !fs->opened || !hud || !path || path_len < 2 ||
        first_step_idx < 1 || (size_t)first_step_idx >= path_len) {
        if (hud) {
            hud->path_len = 0;
            g_path_gen = 0u;
            g_path_is_hover = 0;
            hud->path_tiers_explicit = 0u;
            hud->path_start = 0;
        }
        return;
    }
    int n = (int)(path_len <= REALMRUN_HUD_PATH_CAP ? path_len : REALMRUN_HUD_PATH_CAP);
    if (first_step_idx >= n) {
        hud->path_len = 0;
        g_path_gen = 0u;
        g_path_is_hover = 0;
        hud->path_tiers_explicit = 0u;
        hud->path_start = 0;
        return;
    }
    int sel_idx = hud->selected_stack_index;
    const realmrun_stack *sel =
        (sel_idx >= 0 && sel_idx < REALMRUN_STACK_POOL)
            ? realmrun_stack_at_const(&fs->session.game.stacks, sel_idx)
            : NULL;
    realmrun_move_cost_table mct;
    int slot0 = sdl_build_session_move_costs(fs, &mct);
    uint16_t sub_mp = 0u;
    realmrun_move_type mtype = REALMRUN_MOVE_LAND;
    sdl_selected_subset_caps(fs, &mct, slot0, sel, hud, &sub_mp, &mtype);
    uint32_t avail_mp = sub_mp;
    uint16_t full_mp = sel ? sdl_selected_subset_max_mp(fs, sel, hud) : 12u;
    uint16_t unk_cost = 2u;
    int use_fog = fs->hidden_map && sel && fs->scene.map && fs->session.game.fog.bits &&
                  sel->side >= 1 && sel->side < fs->session.game.side_count;
    if (use_fog)
        unk_cost = sdl_fog_safe_unk_cost(fs->scene.map, &mct, slot0, mtype);
    for (int k = 0; k < n; k++) {
        hud->path_x[k] = path[k].x;
        hud->path_y[k] = path[k].y;
        hud->path_grey[k] = 0u;
    }
    uint32_t rem = force_next_turn ? full_mp : avail_mp;
    uint8_t cur_tier = force_next_turn ? 2u : 0u;
    unsigned defer_mask = (sel && sdl_has_selected_subset(sel, hud)) ? hud->sidebar_unit_sel_mask : 0xFFu;
    for (int k = first_step_idx; k < n; k++) {
        int unexplored_k = use_fog && !realmrun_fog_explored(&fs->session.game.fog, sel->side, path[k].x, path[k].y);
        uint16_t sc;
        if (unexplored_k)
            sc = unk_cost;
        else
            sc = fs->scene.map
                          ? sdl_stack_tile_cost(fs, &mct, slot0, mtype, path[k].x, path[k].y)
                          : 2u;
        if (k == n - 1 && sel && (sc == REALMRUN_COST_IMPASSABLE || sc > 1u) &&
            (pref_x < 0 || (pref_x == (int)path[k].x && pref_y == (int)path[k].y)) &&
            sdl_tile_has_visible_hostile_stack(fs, sel->side, path[k].x, path[k].y))
            /* Terminal step (k == n - 1; no steps follow so rem is unused afterward): initiating combat requires >= 1 MP (combat then spends up to 2 MP clamped to remaining MP). */
            sc = 1u;
        else if (k == n - 1 && k >= 1 && sel &&
                 sdl_city_has_adj_visible_hostile_stack(fs, sel->side, path[k - 1].x,
                                                        path[k - 1].y, path[k].x, path[k].y,
                                                        pref_x, pref_y))
            sc = 1u;
        else if (k == n - 1 && sel && unexplored_k && full_mp > 0u &&
                 (sc == REALMRUN_COST_IMPASSABLE || (sc == 0u ? 1u : sc) > full_mp)) {
            /* Fog discovery spends the full movement budget (full_mp), matching
             * sdl_step_selected_stack_ex. With less MP remaining, defer to next turn. */
            sc = full_mp;
        }
        if (cur_tier == 0u && sel && unexplored_k &&
            sdl_stack_mask_tile_deferred(fs, sel_idx, sel, mtype, defer_mask, path[k].x, path[k].y)) {
            cur_tier = 2u;
            rem = full_mp;
        }
        if (sc == REALMRUN_COST_IMPASSABLE)
            cur_tier = 1u;
        else if (cur_tier != 1u) {
            if (sc == 0u) sc = 1u;
            if (sc > rem) {
                if (cur_tier == 0u && sc <= full_mp) {
                    cur_tier = 2u;
                    rem = full_mp - sc;
                } else {
                    cur_tier = 1u;
                }
            } else {
                rem -= sc;
            }
        }
        hud->path_grey[k] = cur_tier;
    }
    hud->path_start = first_step_idx;
    hud->path_len = n;
    hud->path_tiers_explicit = 1u;
    g_path_gen = sel ? fs->session.game.stacks.slot_gen[sel_idx] : 0u;
    g_path_built_turn = fs->session.game.turn;
    g_path_built_defer_hash = sel ? sdl_stack_mask_defer_hash(fs, sel_idx, sel, mtype, defer_mask) : 0u;
    if (force_next_turn) {
        g_path_next_turn = fs->session.game.turn;
        g_path_next_turn_side = fs->session.game.current;
    }
}

static void sdl_populate_hud_path(const realmrun_frontend_session *fs,
                                  realmrun_hud_view_model *hud,
                                  const realmrun_point *path,
                                  size_t path_len,
                                  int first_step_idx)
{
    sdl_populate_hud_path_ex(fs, hud, path, path_len, first_step_idx, 0, -1, -1);
}

static int sdl_can_march_hud_path(const realmrun_frontend_session *fs,
                                  realmrun_hud_view_model *hud,
                                  int sel, realmrun_redraw *rd)
{
    if (sel < 0 || sel >= REALMRUN_STACK_POOL)
        return 0;

    uint64_t gen = fs->session.game.stacks.slot_gen[sel];
    if (hud->path_len > 0 && g_path_gen != gen) {
        hud->path_len = 0;
        hud->path_start = 0;
        hud->path_tiers_explicit = 0u;
        g_path_is_hover = 0;
        g_path_gen = 0u;
        realmrun_redraw_mark_all(rd);
    }
    return hud->path_len >= 2 && !g_path_is_hover &&
           g_path_gen != 0u && g_path_gen == gen;
}

typedef struct {
    const uint8_t *bits;
    unsigned w;
    const realmrun_map *map;
    const realmrun_move_cost_table *mct;
    int slot0;
    realmrun_move_type mtype;
    uint16_t max_mp;
    int use_fog;
    const realmrun_fog *fog;
    int side;
    uint16_t unk_cost;
} sdl_ally_cb_ctx;

static int g_path_forbid_x = -1, g_path_forbid_y = -1;
static realmrun_point *g_path_defer_tiles = NULL;
static size_t g_path_defer_cap = 0u;
static size_t g_path_defer_bn = 0u;
static uint32_t g_path_turn_budget = 0u;

static int sdl_turn_defer_blocked_cb(const void *ctx, unsigned x, unsigned y)
{
    (void)ctx;
    for (size_t i = 0u; i < g_path_defer_bn; i++) {
        if (x == g_path_defer_tiles[i].x && y == g_path_defer_tiles[i].y)
            return 1;
    }
    return 0;
}

static int sdl_allied_tile_blocked_cb(const void *ctx, unsigned x, unsigned y)
{
    if ((int)x == g_path_forbid_x && (int)y == g_path_forbid_y)
        return 1;
    const sdl_ally_cb_ctx *c = (const sdl_ally_cb_ctx *)ctx;
    size_t idx = (size_t)y * (size_t)c->w + (size_t)x;
    if (c->bits && ((c->bits[idx >> 3] >> (idx & 7u)) & 1u) != 0u)
        return 1;
    uint32_t step_cap = (g_path_turn_budget > c->max_mp) ? g_path_turn_budget : (uint32_t)c->max_mp;
    if (c->use_fog && !realmrun_fog_explored(c->fog, c->side, x, y))
        return (c->unk_cost == REALMRUN_COST_IMPASSABLE ||
                (c->unk_cost == 0u ? 1u : c->unk_cost) > step_cap) ? 1 : 0;
    uint16_t tc = c->slot0 ? realmrun_move_tile_cost_slot0(c->mct, c->mtype, c->map, x, y)
                           : realmrun_move_tile_cost(c->mct, c->mtype, c->map, x, y);
    return (tc == REALMRUN_COST_IMPASSABLE || (tc == 0u ? 1u : tc) > step_cap) ? 1 : 0;
}

static inline int sdl_mark_allied_tile(uint8_t *bits, const realmrun_map *map,
                                      unsigned x, unsigned y)
{
    if (x >= map->width || y >= map->height)
        return 0;
    size_t idx = (size_t)y * (size_t)map->width + (size_t)x;
    bits[idx >> 3] |= (uint8_t)(1u << (idx & 7u));
    return 1;
}

static int sdl_mark_visible_city_tiles(uint8_t *bits, const realmrun_map *map,
                                      const realmrun_game *g, int side,
                                      const realmrun_city *ct, int include_explored)
{
    int marked = 0;
    for (unsigned dy = 0; dy < 2u; dy++) {
        unsigned y = (unsigned)ct->y + dy;
        for (unsigned dx = 0; dx < 2u; dx++) {
            unsigned x = (unsigned)ct->x + dx;
            if (x < map->width && y < map->height &&
                (include_explored
                    ? (!g->fog.bits || realmrun_fog_explored(&g->fog, side, x, y))
                    : (!g->fog.cells || realmrun_fog_visible(&g->fog, side, x, y)))) {
                marked |= sdl_mark_allied_tile(bits, map, x, y);
            }
        }
    }
    return marked;
}

typedef struct {
    const realmrun_fog *fog;
    int side;
} sdl_fog_cb_ctx;

static int sdl_fog_tile_explored_cb(const void *ctx, unsigned x, unsigned y)
{
    const sdl_fog_cb_ctx *c = ctx;
    return realmrun_fog_explored(c->fog, c->side, x, y);
}

static int sdl_build_ally_bitset(const realmrun_frontend_session *fs, int side,
                                unsigned dst_x, unsigned dst_y,
                                uint8_t *bits, size_t nbytes)
{
    const realmrun_map *map = fs->scene.map;
    int has_blocked = 0;
    memset(bits, 0, nbytes);
    const realmrun_game *g = &fs->session.game;
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        const realmrun_stack *s = &g->stacks.stacks[i];
        if (!s->used || s->count <= 0 || s->side == side ||
            sdl_is_allied_target(fs, side, s->side) ||
            !realmrun_game_stack_visible_to(g, s, side, 0))
            continue;
        has_blocked |= sdl_mark_allied_tile(bits, map, s->x, s->y);
    }
    size_t ncities = g->cities.count > 0 ? (size_t)g->cities.count : 0u;
    /* Pass 1b: A visible ally on a tile hides its hostile defender bit. */
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        const realmrun_stack *s = &g->stacks.stacks[i];
        if (!s->used || s->count <= 0 ||
            !sdl_is_allied_target(fs, side, s->side) ||
            !realmrun_game_stack_visible_to(g, s, side, 1))
            continue;
        unsigned x = (unsigned)s->x;
        unsigned y = (unsigned)s->y;
        if (x >= map->width || y >= map->height)
            continue;
        size_t ti = (size_t)y * map->width + x;
        bits[ti >> 3] &= (uint8_t)~(1u << (ti & 7u));
    }
    for (size_t ci = 0; ci < ncities; ci++) {
        const realmrun_city *ct = &g->cities.cities[ci];
        if (ct->razed || ct->side == side ||
            !sdl_is_allied_target(fs, side, ct->side))
            continue;
        for (unsigned dy = 0; dy < 2u; dy++) {
            unsigned y = (unsigned)ct->y + dy;
            for (unsigned dx = 0; dx < 2u; dx++) {
                unsigned x = (unsigned)ct->x + dx;
                if (x >= map->width || y >= map->height ||
                    (g->fog.cells && !realmrun_fog_visible(&g->fog, side, x, y)))
                    continue;
                size_t ti = (size_t)y * map->width + x;
                bits[ti >> 3] &= (uint8_t)~(1u << (ti & 7u));
            }
        }
    }
    uint8_t guarded_buf[256] = {0};
    uint8_t *guarded = ncities <= sizeof(guarded_buf)
        ? guarded_buf : calloc(ncities, sizeof(*guarded));
    if (guarded == NULL)
        return -1;
    for (size_t ci = 0; ci < ncities; ci++) {
        const realmrun_city *ct = &g->cities.cities[ci];
        if (ct->razed || ct->side == side ||
            sdl_is_allied_target(fs, side, ct->side))
            continue;
        int has_defender = 0;
        for (unsigned dy = 0; dy < 2u; dy++) {
            unsigned y = (unsigned)ct->y + dy;
            for (unsigned dx = 0; dx < 2u; dx++) {
                unsigned x = (unsigned)ct->x + dx;
                if (x >= map->width || y >= map->height)
                    continue;
                size_t ti = (size_t)y * map->width + x;
                has_defender |= (bits[ti >> 3] >> (ti & 7u)) & 1u;
            }
        }
        /* A visible hostile stack inside this 2x2 city implies at least one tile of the city is inside current sight, so its live owner/razed state is already visible on screen. */
        if (has_defender)
            guarded[ci] = 1;
    }
    for (size_t ci = 0; ci < ncities; ci++) {
        if (guarded[ci])
            has_blocked |= sdl_mark_visible_city_tiles(bits, map, g, side, &g->cities.cities[ci], 1);
    }
    if (guarded != guarded_buf)
        free(guarded);
    if (dst_x < map->width && dst_y < map->height) {
        size_t di = (size_t)dst_y * map->width + dst_x;
        bits[di >> 3] &= (uint8_t)~(1u << (di & 7u));
    }
    for (size_t ci = 0; ci < ncities; ci++) {
        const realmrun_city *ct = &g->cities.cities[ci];
        if (!ct->razed && ct->side != side && sdl_is_allied_target(fs, side, ct->side))
            has_blocked |= sdl_mark_visible_city_tiles(bits, map, g, side, ct, 0);
    }
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        const realmrun_stack *s = &g->stacks.stacks[i];
        if (!s->used || s->count <= 0 ||
            !sdl_is_allied_target(fs, side, s->side) ||
            !realmrun_game_stack_visible_to(g, s, side, 1))
            continue;
        has_blocked |= sdl_mark_allied_tile(bits, map, s->x, s->y);
    }
    return has_blocked;
}

/* Single-table pathfinding matches core realmrun_path_find_fog_blocked_scratch() and 1998 Warlords III:
 * embarked/naval stacks route to coastal landfall first and switch to REALMRUN_MOVE_LAND on debark before inland routing. */
static realmrun_err sdl_path_find_fog_safe(const realmrun_frontend_session *fs,
                                           const realmrun_move_cost_table *mct,
                                           int slot0, int side,
                                           realmrun_move_type mtype,
                                           uint16_t max_mp,
                                           unsigned sx, unsigned sy,
                                           unsigned dx, unsigned dy,
                                           int pref_x, int pref_y,
                                           realmrun_point *path, size_t cap,
                                           size_t *out_len, uint32_t *out_cost)
{
    if ((int)mtype < 0 || (int)mtype >= REALMRUN_MOVE_TYPE_COUNT)
        mtype = REALMRUN_MOVE_LAND;
    const realmrun_map *map = fs->scene.map;
    int64_t adx = (int64_t)dx - sx, ady = (int64_t)dy - sy;
    int use_fog = fs->hidden_map && fs->session.game.fog.bits &&
                  side >= 1 && side < fs->session.game.side_count;
    int dst_unexplored_probe = use_fog && map && dx < map->width && dy < map->height &&
                               !realmrun_fog_explored(&fs->session.game.fog, side, dx, dy);
    uint16_t unk_cost = use_fog ? sdl_fog_safe_unk_cost(map, mct, slot0, mtype) : 1u;
    if ((max_mp >= 1u || g_path_turn_budget >= 1u) && cap >= 2 &&
        map && sx < map->width && sy < map->height &&
        dx < map->width && dy < map->height &&
        adx >= -1 && adx <= 1 && ady >= -1 && ady <= 1 && (adx || ady) &&
        !sdl_tile_has_visible_ally(fs, side, dx, dy)) {
        int dst_hostile = sdl_tile_has_visible_hostile_stack(fs, side, dx, dy);
        int adj_hostile = dst_hostile ||
            sdl_city_has_adj_visible_hostile_stack(fs, side, sx, sy, dx, dy, pref_x, pref_y);
        if (adj_hostile ||
            (max_mp >= 1u && dst_unexplored_probe &&
             (unk_cost == REALMRUN_COST_IMPASSABLE ||
              (unk_cost == 0u ? 1u : unk_cost) > max_mp))) {
            path[0] = (realmrun_point){(uint16_t)sx, (uint16_t)sy};
            path[1] = (realmrun_point){(uint16_t)dx, (uint16_t)dy};
            *out_len = 2;
            if (out_cost) *out_cost = adj_hostile ? 1u : (uint32_t)max_mp;
            return REALMRUN_OK;
        }
    }
    sdl_fog_cb_ctx fctx = { &fs->session.game.fog, side };
    uint8_t stack_bits[4096];
    uint8_t *bits = stack_bits;
    int has_blocked = 0;
    if (map && map->width > 0 && map->height > 0) {
        size_t cells = (size_t)map->width * (size_t)map->height;
        size_t nbytes = (cells + 7u) >> 3;
        if (nbytes > sizeof(stack_bits)) {
            if (nbytes > g_ally_bits_cap) {
                uint8_t *grown = realloc(g_ally_bits_buf, nbytes);
                if (!grown)
                    return REALMRUN_E_NOMEM;
                g_ally_bits_buf = grown;
                g_ally_bits_cap = nbytes;
            }
            bits = g_ally_bits_buf;
        }
        has_blocked = sdl_build_ally_bitset(fs, side, dx, dy, bits, nbytes);
        if (has_blocked < 0)
            return REALMRUN_E_NOMEM;
    }
    sdl_ally_cb_ctx actx = {
        .bits = has_blocked ? bits : NULL,
        .w = map ? map->width : 0u,
        .map = map,
        .mct = mct,
        .slot0 = slot0,
        .mtype = mtype,
        .max_mp = max_mp,
        .use_fog = use_fog,
        .fog = fctx.fog,
        .side = side,
        .unk_cost = unk_cost,
    };
    realmrun_path_scratch scratch = {0};
    if (map && (unsigned)mtype < (unsigned)REALMRUN_MOVE_TYPE_COUNT) {
        uint32_t max_step = realmrun_move_cost_table_max_step(mct, mtype);
        if (use_fog && unk_cost != REALMRUN_COST_IMPASSABLE && unk_cost > max_step)
            max_step = unk_cost;
        if (g_path_turn_budget > 0u) {
            if (max_step < 1u) max_step = 1u;
            uint32_t max_wait = ((uint32_t)max_mp > g_path_turn_budget) ? (uint32_t)max_mp : g_path_turn_budget;
            if (max_wait >= UINT32_MAX - max_step)
                return REALMRUN_E_INVALID;
            max_step += max_wait;
        }
        scratch.size = realmrun_path_scratch_bytes((size_t)map->width * map->height, max_step);
        if (scratch.size > g_path_scratch_cap) {
            void *grown = realloc(g_path_scratch_buf, scratch.size);
            if (!grown)
                return REALMRUN_E_NOMEM;
            g_path_scratch_buf = grown;
            g_path_scratch_cap = scratch.size;
        }
        if (scratch.size > 0)
            scratch.buf = g_path_scratch_buf;
    }
    int dst_blocked = (map && dx < map->width && dy < map->height)
        ? sdl_allied_tile_blocked_cb(&actx, dx, dy) : 1;
    realmrun_err err = REALMRUN_E_NOT_FOUND;
    uint32_t found_cost = 0u;
    if (!dst_blocked)
        err = realmrun_path_find_fog_blocked_turn_scratch(map, mct, mtype, slot0,
            use_fog ? sdl_fog_tile_explored_cb : NULL, &fctx, unk_cost,
            sdl_allied_tile_blocked_cb, &actx,
            g_path_turn_budget > 0u && g_path_defer_bn > 0u ? sdl_turn_defer_blocked_cb : NULL,
            NULL, g_path_turn_budget, (g_path_turn_budget > 0u) ? (uint32_t)max_mp : 0u,
            sx, sy, dx, dy, 0u, path, cap, out_len, &found_cost, &scratch);
    int dst_hostile = map && dx < map->width && dy < map->height &&
        sdl_tile_has_visible_hostile_stack(fs, side, dx, dy);
    int dst_guarded_city = 0;
    if (!dst_hostile && map && dx < map->width && dy < map->height &&
        (!fs->session.game.fog.bits ||
         realmrun_fog_explored(&fs->session.game.fog, side, dx, dy)))
        dst_guarded_city = sdl_tile_in_visible_guarded_city(fs, side, dx, dy);
    uint32_t main_cost = found_cost;
    int try_cheaper_garrison = 0;
    if (err == REALMRUN_OK && *out_len >= 2 &&
        !sdl_tile_has_visible_ally(fs, side, dx, dy) &&
        (dst_hostile || dst_guarded_city)) {
        int adj_garrison = dst_guarded_city &&
            sdl_city_has_adj_visible_hostile_stack(fs, side, path[*out_len - 2].x,
                                                  path[*out_len - 2].y, dx, dy, pref_x, pref_y);
        uint16_t dst_eff = use_fog && !sdl_fog_tile_explored_cb(&fctx, dx, dy)
            ? unk_cost
            : (slot0 ? realmrun_move_tile_cost_slot0(mct, mtype, map, dx, dy)
                     : realmrun_move_tile_cost(mct, mtype, map, dx, dy));
        if (dst_eff == 0u) dst_eff = 1u;
        if (dst_hostile || adj_garrison)
            main_cost = (*out_len == 2) ? 1u
                : ((found_cost >= dst_eff) ? (found_cost - dst_eff + 1u) : 1u);
        try_cheaper_garrison = dst_eff > 1u &&
            ((dst_guarded_city && !adj_garrison) ||
             (g_path_turn_budget > 0u && *out_len > 2 && (dst_hostile || adj_garrison)));
    }
    if (err == REALMRUN_OK && out_cost)
        *out_cost = main_cost;
    if ((dst_blocked || try_cheaper_garrison ||
         (err == REALMRUN_E_OVERRUN && (dst_hostile || dst_guarded_city)) ||
         (g_path_turn_budget > 0u && err == REALMRUN_E_NOT_FOUND && (dst_hostile || dst_guarded_city))) &&
        cap >= 3 &&
        scratch.buf && map && dx < map->width && dy < map->height &&
        !sdl_tile_has_visible_ally(fs, side, dx, dy) &&
        (((dst_hostile || dst_guarded_city) && (max_mp >= 1u || g_path_turn_budget >= 1u)) ||
         (dst_unexplored_probe && max_mp >= 1u))) {
        static const int k_ox[8] = {-1, 0, 1, -1, 1, -1, 0, 1};
        static const int k_oy[8] = {-1, -1, -1, 0, 0, 1, 1, 1};
        uint8_t valid_mask = 0u;
        uint8_t unreach_mask = 0u;
        for (int ni = 0; ni < 8; ni++) {
            unsigned ax = dx + k_ox[ni], ay = dy + k_oy[ni];
            if (ax < map->width && ay < map->height &&
                !sdl_allied_tile_blocked_cb(&actx, ax, ay) &&
                (dst_hostile || !dst_guarded_city ||
                 sdl_city_has_adj_visible_hostile_stack(fs, side, ax, ay, dx, dy, pref_x, pref_y)))
                valid_mask |= 1u << ni;
        }
        realmrun_point candidate[REALMRUN_HUD_PATH_CAP];
        size_t best_len = 0;
        uint32_t best_cost = try_cheaper_garrison ? main_cost : 0u;
        size_t candidate_cap = cap <= REALMRUN_HUD_PATH_CAP ? cap - 1 : REALMRUN_HUD_PATH_CAP;
        for (int ni = 0; ni < 8; ni++) {
            unsigned bit = 1u << ni;
            if (!(valid_mask & bit) || (unreach_mask & bit))
                continue;
            unsigned ax = dx + k_ox[ni], ay = dy + k_oy[ni];
            size_t clen;
            uint32_t ccost;
            realmrun_err candidate_err = realmrun_path_find_fog_blocked_turn_scratch(
                map, mct, mtype, slot0,
                use_fog ? sdl_fog_tile_explored_cb : NULL, &fctx, unk_cost,
                sdl_allied_tile_blocked_cb, &actx,
                g_path_turn_budget > 0u && g_path_defer_bn > 0u ? sdl_turn_defer_blocked_cb : NULL,
                NULL, g_path_turn_budget, (g_path_turn_budget > 0u) ? (uint32_t)max_mp : 0u,
                sx, sy, ax, ay, best_cost,
                candidate, candidate_cap, &clen, &ccost, &scratch);
            if (candidate_err == REALMRUN_E_NOMEM) {
                if (err == REALMRUN_OK || best_len > 0)
                    break;
                return REALMRUN_E_NOMEM;
            }
            if (candidate_err == REALMRUN_E_NOT_FOUND && best_len == 0 && !try_cheaper_garrison) {
                unreach_mask |= bit;
                uint8_t previous_mask;
                do {
                    previous_mask = unreach_mask;
                    for (int a = 0; a < 8; a++) {
                        if (!(previous_mask & (1u << a)))
                            continue;
                        for (int b = 0; b < 8; b++) {
                            if ((valid_mask & (1u << b)) &&
                                abs(k_ox[a] - k_ox[b]) <= 1 &&
                                abs(k_oy[a] - k_oy[b]) <= 1)
                                unreach_mask |= 1u << b;
                        }
                    }
                } while (unreach_mask != previous_mask);
            } else if (candidate_err == REALMRUN_OK &&
                       clen >= 2 && clen + 1 <= cap &&
                       (max_mp >= 1u || ccost < g_path_turn_budget) &&
                       (try_cheaper_garrison ? ccost < best_cost - 1u
                        : (best_len == 0 || ccost < best_cost ||
                           (ccost == best_cost && clen < best_len)))) {
                memcpy(path, candidate, clen * sizeof(path[0]));
                best_len = clen;
                best_cost = ccost + (try_cheaper_garrison ? 1u : 0u);
            }
        }
        if (best_len > 0) {
            path[best_len] = (realmrun_point){(uint16_t)dx, (uint16_t)dy};
            *out_len = best_len + 1;
            if (out_cost)
                *out_cost = try_cheaper_garrison ? best_cost
                    : best_cost + ((dst_hostile || dst_guarded_city) ? 1u : (uint32_t)max_mp);
            err = REALMRUN_OK;
        }
    }
    return err;
}

static realmrun_err sdl_path_find_for_order(const realmrun_frontend_session *fs,
                                           const realmrun_move_cost_table *mct,
                                           int slot0, int side,
                                           realmrun_move_type mtype,
                                           uint16_t max_mp,
                                           unsigned sx, unsigned sy,
                                           unsigned tx, unsigned ty,
                                           unsigned *out_tx, unsigned *out_ty,
                                           realmrun_point *path, size_t cap,
                                           size_t *out_len, uint32_t *out_cost)
{
    if (out_tx) *out_tx = tx;
    if (out_ty) *out_ty = ty;
    realmrun_err err = sdl_path_find_fog_safe(fs, mct, slot0, side, mtype, max_mp,
                                            sx, sy, tx, ty, -1, -1, path, cap, out_len, out_cost);
    if (err == REALMRUN_OK || err == REALMRUN_E_NOMEM)
        return err;

    const realmrun_map *map = fs ? fs->scene.map : NULL;
    if (max_mp < 1u || !map || tx >= map->width || ty >= map->height ||
        sdl_tile_has_visible_ally(fs, side, tx, ty))
        return err;

    const realmrun_game *g = &fs->session.game;
    int clicked_hostile = sdl_tile_has_visible_hostile_stack(fs, side, tx, ty);
    if (!clicked_hostile &&
        !((!g->fog.bits || realmrun_fog_explored(&g->fog, side, tx, ty)) &&
          sdl_tile_in_visible_guarded_city(fs, side, tx, ty)))
        return err;

    const realmrun_city *target_ct = NULL;
    for (int ci = 0; ci < g->cities.count; ci++) {
        const realmrun_city *ct = &g->cities.cities[ci];
        if (!ct->razed && ct->side != side && !sdl_is_allied_target(fs, side, ct->side) &&
            tx >= ct->x && tx <= ct->x + 1u && ty >= ct->y && ty <= ct->y + 1u) {
            target_ct = ct;
            break;
        }
    }
    if (!target_ct)
        return err;

    realmrun_point cand[REALMRUN_HUD_PATH_CAP];
    realmrun_point best_path[REALMRUN_HUD_PATH_CAP];
    size_t cand_cap = cap < REALMRUN_HUD_PATH_CAP ? cap : REALMRUN_HUD_PATH_CAP;
    size_t best_len = 0;
    uint32_t best_cost = 0;
    unsigned best_x = tx, best_y = ty;
    int best_occupied = 1;
    int nomem_stop = 0;
    for (unsigned qy = target_ct->y; !nomem_stop && qy <= target_ct->y + 1u && qy < map->height; qy++) {
        for (unsigned qx = target_ct->x; qx <= target_ct->x + 1u && qx < map->width; qx++) {
            if ((qx == tx && qy == ty) || (qx == sx && qy == sy) ||
                sdl_tile_has_visible_ally(fs, side, qx, qy) ||
                sdl_tile_has_visible_hostile_stack(fs, side, qx, qy) ||
                (g->fog.bits && !realmrun_fog_explored(&g->fog, side, qx, qy)))
                continue;
            int occupied = 0;
            for (int si = 0; si < REALMRUN_STACK_POOL; si++) {
                const realmrun_stack *s = &g->stacks.stacks[si];
                if (s->used && s->count > 0 && s->side == side && s->x == qx && s->y == qy) {
                    occupied = 1;
                    break;
                }
            }
            size_t clen;
            uint32_t ccost;
            realmrun_err qerr = sdl_path_find_fog_safe(fs, mct, slot0, side, mtype, max_mp,
                sx, sy, qx, qy, clicked_hostile ? (int)tx : -1,
                clicked_hostile ? (int)ty : -1, cand, cand_cap, &clen, &ccost);
            if (qerr == REALMRUN_E_NOMEM) {
                if (best_len > 0) {
                    nomem_stop = 1;
                    break;
                }
                return qerr;
            }
            if (qerr == REALMRUN_OK && clen >= 2 && clen <= cap &&
                (best_len == 0 || occupied < best_occupied ||
                 (occupied == best_occupied &&
                  (ccost < best_cost || (ccost == best_cost && clen < best_len))))) {
                memcpy(best_path, cand, clen * sizeof(cand[0]));
                best_len = clen;
                best_cost = ccost;
                best_occupied = occupied;
                best_x = qx;
                best_y = qy;
            }
        }
    }
    if (best_len > 0) {
        memcpy(path, best_path, best_len * sizeof(path[0]));
        *out_len = best_len;
        if (out_cost) *out_cost = best_cost;
        if (out_tx) *out_tx = best_x;
        if (out_ty) *out_ty = best_y;
        return REALMRUN_OK;
    }
    return err;
}

static int sdl_path_first_turn1_deferred_step(
    const realmrun_frontend_session *fs, const realmrun_move_cost_table *mct,
    int slot0, realmrun_move_type mtype, uint16_t cur_mp, uint16_t max_mp,
    int idx, const realmrun_stack *sel, unsigned mask,
    const realmrun_point *path, size_t path_len, uint16_t *out_hx, uint16_t *out_hy)
{
    (void)max_mp;
    if (!sdl_defer_lookup_ready(fs, idx, sel)) return 0;
    const realmrun_fog *fog = &fs->session.game.fog;
    uint32_t rem = cur_mp;
    for (size_t k = 1; k < path_len; k++) {
        uint16_t x = path[k].x, y = path[k].y;
        uint16_t sc = fs->hidden_map && fog->bits &&
            !realmrun_fog_explored(fog, sel->side, x, y)
            ? sdl_fog_safe_unk_cost(fs->scene.map, mct, slot0, mtype)
            : sdl_stack_tile_cost(fs, mct, slot0, mtype, x, y);
        if (sc == 0u)
            sc = 1u;
        if (k == path_len - 1 &&
            (sdl_tile_has_visible_hostile_stack(fs, sel->side, x, y) ||
             sdl_city_has_adj_visible_hostile_stack(fs, sel->side,
                 path[k - 1].x, path[k - 1].y, x, y, -1, -1)))
            sc = 1u;
        if (k >= 2 && (sc == REALMRUN_COST_IMPASSABLE || sc > rem))
            break;
        if (sdl_stack_mask_tile_deferred(fs, idx, sel, mtype, mask, x, y)) {
            if (out_hx) *out_hx = x;
            if (out_hy) *out_hy = y;
            return (int)k;
        }
        if (sc == REALMRUN_COST_IMPASSABLE || sc > rem)
            break;
        rem -= sc;
        if (rem == 0u)
            break;
    }
    return 0;
}

static uint32_t sdl_path_turn_clock_cost(
    const realmrun_frontend_session *fs, const realmrun_move_cost_table *mct,
    int slot0, realmrun_move_type mtype, uint16_t cur_mp, uint16_t max_mp,
    int idx, const realmrun_stack *sel, unsigned mask,
    const realmrun_point *path, size_t path_len, int pref_x, int pref_y)
{
    const realmrun_fog *fog = &fs->session.game.fog;
    uint32_t clock = 0u;
    uint32_t rem = cur_mp;
    int on_turn1 = 1;
    for (size_t k = 1; k < path_len; k++) {
        uint16_t x = path[k].x, y = path[k].y;
        uint16_t sc = fs->hidden_map && fog->bits &&
            !realmrun_fog_explored(fog, sel->side, x, y)
            ? sdl_fog_safe_unk_cost(fs->scene.map, mct, slot0, mtype)
            : sdl_stack_tile_cost(fs, mct, slot0, mtype, x, y);
        if (sc == 0u) sc = 1u;
        if (k == path_len - 1 &&
            (((pref_x < 0 || (pref_x == (int)x && pref_y == (int)y)) &&
              sdl_tile_has_visible_hostile_stack(fs, sel->side, x, y)) ||
             sdl_city_has_adj_visible_hostile_stack(fs, sel->side,
                 path[k - 1].x, path[k - 1].y, x, y, pref_x, pref_y)))
            sc = 1u;
        else if (k == path_len - 1 && fs->hidden_map && fog->bits && !realmrun_fog_explored(fog, sel->side, x, y) &&
                 max_mp > 0u && (sc == REALMRUN_COST_IMPASSABLE || sc > max_mp)) sc = max_mp;
        int step_def = on_turn1 &&
            sdl_stack_mask_tile_deferred(fs, idx, sel, mtype, mask, x, y);
        if ((on_turn1 && (step_def || sc > rem)) ||
            (!on_turn1 && max_mp > 0u && sc > rem)) {
            clock += rem;
            rem = max_mp;
            on_turn1 = 0;
        }
        clock += sc;
        rem = (sc <= rem) ? (rem - sc) : 0u;
    }
    return clock;
}

static realmrun_err sdl_path_find_subset_affordable_start(
    const realmrun_frontend_session *fs, const realmrun_move_cost_table *mct,
    int slot0, int side, realmrun_move_type mtype, uint16_t sub_mp, uint16_t max_mp,
    int defer_idx, const realmrun_stack *defer_sel, unsigned defer_mask,
    int skip_deferred_starts,
    unsigned sx, unsigned sy, unsigned tx, unsigned ty, int ordered_hostile,
    realmrun_point *out_path, size_t cap, size_t *out_len, uint32_t *out_cost)
{
    g_path_forbid_x = -1; g_path_forbid_y = -1;
    g_path_turn_budget = 0u;
    g_path_defer_bn = 0u;
    if (!fs || !fs->scene.map || !out_path || !out_len) return REALMRUN_E_NOT_FOUND;
    const realmrun_map *map = fs->scene.map;
    const realmrun_game *g = &fs->session.game;
    static const int k_ox[8] = {-1, 0, 1, -1, 1, -1, 0, 1};
    static const int k_oy[8] = {-1, -1, -1, 0, 0, 1, 1, 1};
    realmrun_point candidate[REALMRUN_HUD_PATH_CAP + 1];
    realmrun_point *tail = candidate + 1;
    candidate[0] = (realmrun_point){(uint16_t)sx, (uint16_t)sy};
    realmrun_point best_tail[REALMRUN_HUD_PATH_CAP];
    size_t tail_cap = cap > 1 ? cap - 1 : 0;
    if (tail_cap > REALMRUN_HUD_PATH_CAP)
        tail_cap = REALMRUN_HUD_PATH_CAP;
    if (tail_cap < 1)
        return REALMRUN_E_NOT_FOUND;

    size_t best_len = 0;
    uint32_t best_real_cost = 0;
    uint32_t best_clock = 0;
    int best_start_tier = 2;
    if (map && cap >= 2 && sub_mp >= 1u &&
        tx < map->width && ty < map->height &&
        abs((int)tx - (int)sx) <= 1 && abs((int)ty - (int)sy) <= 1 &&
        (tx != sx || ty != sy) &&
        !sdl_tile_has_visible_ally(fs, side, tx, ty) &&
        (sdl_tile_has_visible_hostile_stack(fs, side, tx, ty) ||
         (!ordered_hostile &&
          (!g->fog.bits || realmrun_fog_explored(&g->fog, side, tx, ty)) &&
          sdl_city_has_adj_visible_hostile_stack(fs, side, sx, sy, tx, ty, -1, -1)))) {
        int deferred = defer_idx >= 0 && defer_sel &&
            sdl_stack_mask_tile_deferred(fs, defer_idx, defer_sel, mtype, defer_mask, tx, ty);
        if (!deferred) {
            out_path[0] = (realmrun_point){(uint16_t)sx, (uint16_t)sy};
            out_path[1] = (realmrun_point){(uint16_t)tx, (uint16_t)ty};
            *out_len = 2;
            if (out_cost) *out_cost = 1u;
            return REALMRUN_OK;
        }
        if (!skip_deferred_starts) {
            best_tail[0] = (realmrun_point){(uint16_t)tx, (uint16_t)ty};
            best_len = 1;
            best_real_cost = 1u;
            best_clock = (uint32_t)sub_mp + 1u;
            best_start_tier = 1;
        }
    }

    const realmrun_city *target_city = NULL;
    if ((!g->fog.bits || realmrun_fog_explored(&g->fog, side, tx, ty)) &&
        !sdl_tile_has_visible_ally(fs, side, tx, ty)) {
        for (int ci = 0; ci < (int)g->cities.count; ci++) {
            const realmrun_city *ct = &g->cities.cities[ci];
            if (!ct->razed && ct->side != side &&
                tx >= ct->x && tx <= (unsigned)ct->x + 1u &&
                ty >= ct->y && ty <= (unsigned)ct->y + 1u &&
                !sdl_is_allied_target(fs, side, ct->side)) {
                target_city = ct;
                break;
            }
        }
    }

    if (sdl_defer_lookup_ready(fs, defer_idx, defer_sel)) {
        size_t need = g_defer_stack_count[defer_idx];
        if (need == UINT16_MAX)
            need = g_defer_count;
        if (need > g_path_defer_cap) {
            realmrun_point *tiles = realloc(g_path_defer_tiles, need * sizeof(*tiles));
            if (!tiles)
                return REALMRUN_E_NOMEM;
            g_path_defer_tiles = tiles;
            g_path_defer_cap = need;
        }
        for (size_t i = 0u; i < g_defer_count; i++) {
            const sdl_defer_entry *e = &g_defer_list[i];
            if (sdl_defer_entry_matches(fs, e, defer_idx, defer_sel, defer_mask, mtype) &&
                !sdl_turn_defer_blocked_cb(NULL, e->tx, e->ty))
                g_path_defer_tiles[g_path_defer_bn++] = (realmrun_point){e->tx, e->ty};
        }
    }

    g_path_forbid_x = (int)sx; g_path_forbid_y = (int)sy;
    for (int ni = 0; ni < 8; ni++) {
        unsigned nx = sx + k_ox[ni], ny = sy + k_oy[ni];
        if (nx >= map->width || ny >= map->height ||
            (ordered_hostile && nx == tx && ny == ty) ||
            sdl_tile_has_visible_ally(fs, side, nx, ny) ||
            sdl_tile_has_visible_hostile_stack(fs, side, nx, ny))
            continue;
        int explored = !g->fog.bits || realmrun_fog_explored(&g->fog, side, nx, ny);
        int cand_deferred = sdl_turn_defer_blocked_cb(NULL, nx, ny);
        int cand_start_tier = cand_deferred ? 1 : 0;
        if (skip_deferred_starts && cand_deferred)
            continue;
        if (sub_mp == 0u && !cand_deferred)
            continue;
        int assault_endpoint = explored && target_city && !ordered_hostile &&
            !sdl_tile_has_visible_hostile_stack(fs, side, tx, ty) &&
            nx >= target_city->x && nx <= (unsigned)target_city->x + 1u &&
            ny >= target_city->y && ny <= (unsigned)target_city->y + 1u &&
            sdl_city_has_adj_visible_hostile_stack(fs, side, sx, sy, nx, ny, -1, -1);
        if (explored && !assault_endpoint && sdl_tile_in_visible_guarded_city(fs, side, nx, ny))
            continue;

        uint16_t s1_eff;
        size_t tlen;
        uint32_t tcost;
        int substituted_hostile = 0;
        if (assault_endpoint) {
            if (sub_mp < 1u)
                continue;
            s1_eff = 1u;
            tail[0] = (realmrun_point){(uint16_t)nx, (uint16_t)ny};
            tlen = 1;
            tcost = 0u;
        } else {
            uint16_t s1_cost = fs->hidden_map && !explored
                ? sdl_fog_safe_unk_cost(map, mct, slot0, mtype)
                : sdl_stack_tile_cost(fs, mct, slot0, mtype, nx, ny);
            s1_eff = s1_cost == 0u ? 1u : s1_cost;
            if (nx == tx && ny == ty && fs->hidden_map && !explored && max_mp > 0u &&
                (s1_cost == REALMRUN_COST_IMPASSABLE || s1_eff > max_mp)) {
                s1_cost = max_mp;
                s1_eff = max_mp;
            }
            if (s1_cost == REALMRUN_COST_IMPASSABLE ||
                s1_eff > (cand_deferred ? max_mp : sub_mp))
                continue;

            if (nx == tx && ny == ty) {
                tail[0] = (realmrun_point){(uint16_t)nx, (uint16_t)ny};
                tlen = 1;
                tcost = 0u;
            } else {
                uint32_t tail_budget = (!cand_deferred && sub_mp > s1_eff)
                    ? (uint32_t)(sub_mp - s1_eff)
                    : (uint32_t)(cand_deferred && max_mp > s1_eff ? max_mp - s1_eff : max_mp);
                size_t saved_defer_bn = g_path_defer_bn;
                if (cand_deferred || sub_mp <= s1_eff)
                    g_path_defer_bn = 0u;
                unsigned eff_tx, eff_ty;
                g_path_turn_budget = tail_budget;
                realmrun_err err = sdl_path_find_for_order(
                    fs, mct, slot0, side, mtype, max_mp, nx, ny, tx, ty, &eff_tx, &eff_ty,
                    tail, tail_cap, &tlen, &tcost);
                g_path_turn_budget = 0u;
                g_path_defer_bn = saved_defer_bn;
                if (err == REALMRUN_OK) {
                    substituted_hostile = tlen > 0 &&
                        (tail[tlen - 1].x != (uint16_t)tx ||
                         tail[tlen - 1].y != (uint16_t)ty) &&
                        sdl_tile_has_visible_hostile_stack(fs, side, tx, ty);
                    if (tail_budget > 0u) {
                        tcost = 0u;
                        for (size_t k = 1; k < tlen; k++) {
                            unsigned x = tail[k].x, y = tail[k].y;
                            if (k == tlen - 1 &&
                                ((!substituted_hostile &&
                                  sdl_tile_has_visible_hostile_stack(fs, side, x, y)) ||
                                 sdl_city_has_adj_visible_hostile_stack(fs, side,
                                     tail[k - 1].x, tail[k - 1].y, x, y,
                                     substituted_hostile ? (int)tx : -1,
                                     substituted_hostile ? (int)ty : -1))) {
                                tcost += 1u;
                                continue;
                            }
                            uint16_t cost = fs->hidden_map && g->fog.bits &&
                                !realmrun_fog_explored(&g->fog, side, x, y)
                                ? sdl_fog_safe_unk_cost(map, mct, slot0, mtype)
                                : sdl_stack_tile_cost(fs, mct, slot0, mtype, x, y);
                            if (k == tlen - 1 && fs->hidden_map && g->fog.bits &&
                                !realmrun_fog_explored(&g->fog, side, x, y) &&
                                max_mp > 0u &&
                                (cost == REALMRUN_COST_IMPASSABLE || (cost == 0u ? 1u : cost) > max_mp))
                                cost = max_mp;
                            tcost += cost == 0u ? 1u : cost;
                        }
                    }
                }
                if (err == REALMRUN_E_NOMEM) {
                    g_path_forbid_x = -1; g_path_forbid_y = -1;
                    g_path_defer_bn = 0u;
                    return REALMRUN_E_NOMEM;
                }
                if (err != REALMRUN_OK)
                    continue;
            }
        }
        if (tlen < 1 || tlen + 1 > cap ||
            (ordered_hostile && (tail[tlen - 1].x != tx || tail[tlen - 1].y != ty) &&
             !sdl_tile_has_visible_hostile_stack(fs, side, tx, ty)))
            continue;

        size_t k;
        for (k = 0; k < tlen; k++) {
            if (tail[k].x == (uint16_t)sx && tail[k].y == (uint16_t)sy)
                break;
        }
        if (k < tlen)
            continue;

        uint32_t total = s1_eff + tcost;
        uint32_t cand_clock = sdl_path_turn_clock_cost(fs, mct, slot0, mtype,
            sub_mp, max_mp, defer_idx, defer_sel, defer_mask, candidate, tlen + 1,
            substituted_hostile ? (int)tx : -1, substituted_hostile ? (int)ty : -1);
        if (cand_start_tier < best_start_tier ||
            (cand_start_tier == best_start_tier &&
             (cand_clock < best_clock ||
              (cand_clock == best_clock &&
               (total < best_real_cost || (total == best_real_cost && tlen < best_len)))))) {
            memcpy(best_tail, tail, tlen * sizeof(tail[0]));
            best_len = tlen;
            best_real_cost = total;
            best_clock = cand_clock;
            best_start_tier = cand_start_tier;
        }
    }
    g_path_forbid_x = -1; g_path_forbid_y = -1;
    g_path_turn_budget = 0u;
    g_path_defer_bn = 0u;
    if (best_len == 0)
        return REALMRUN_E_NOT_FOUND;
    out_path[0] = (realmrun_point){(uint16_t)sx, (uint16_t)sy};
    memcpy(out_path + 1, best_tail, best_len * sizeof(out_path[0]));
    *out_len = best_len + 1;
    if (out_cost) *out_cost = best_real_cost;
    return REALMRUN_OK;
}

static int sdl_restore_saved_goal_path(const realmrun_frontend_session *fs,
                                        realmrun_hud_view_model *hud)
{
    g_full_touch_gen = 0u;
    sdl_compact_defers(fs);
    if (!hud) return 0;
    int path_nomem = 0;
    int sel_idx = hud->selected_stack_index;
    if (sel_idx >= 0 && sel_idx < REALMRUN_STACK_POOL)
        g_subset_plot[sel_idx].touch_armed = 0u;
    const realmrun_stack *sel =
        (fs && fs->opened && fs->scene.map && sel_idx >= 0 && sel_idx < REALMRUN_STACK_POOL)
            ? realmrun_stack_at_const(&fs->session.game.stacks, sel_idx) : NULL;
    int has_subset = sdl_has_selected_subset(sel, hud);
    if (has_subset && sel->side == fs->session.game.current) {
        unsigned mask = hud->sidebar_unit_sel_mask;
        if (g_subset_plot[sel_idx].gen != 0u &&
            g_subset_plot[sel_idx].gen == fs->session.game.stacks.slot_gen[sel_idx] &&
            g_subset_plot[sel_idx].mask == mask &&
            g_subset_plot[sel_idx].tx != UINT16_MAX && g_subset_plot[sel_idx].ty != UINT16_MAX) {
            unsigned tx = g_subset_plot[sel_idx].tx, ty = g_subset_plot[sel_idx].ty;
            if (g_subset_plot[sel_idx].hostile &&
                (!fs->session.game.fog.cells ||
                 realmrun_fog_visible(&fs->session.game.fog, sel->side, tx, ty)) &&
                !sdl_tile_has_visible_hostile_stack(fs, sel->side, tx, ty)) {
                sdl_clear_subset_plot(sel_idx);
                goto clear_path;
            }
            if (!sdl_stack_pool_has_free_slot(&fs->session.game.stacks)) {
                goto clear_path;
            }
            int ordered_hostile = g_subset_plot[sel_idx].hostile != 0u;
            realmrun_move_cost_table mct;
            int slot0 = sdl_build_session_move_costs(fs, &mct);
            realmrun_move_type mtype;
            uint16_t sub_mp;
            sdl_selected_subset_caps(fs, &mct, slot0, sel, hud, &sub_mp, &mtype);
            uint16_t max_mp = sdl_selected_subset_max_mp(fs, sel, hud);
            int defer_active = sdl_stack_mask_has_any_defer(fs, sel_idx, sel, mtype, mask);
            realmrun_point path[REALMRUN_HUD_PATH_CAP];
            size_t plen = 0;
            if (sub_mp > max_mp)
                g_path_turn_budget = sub_mp;
            realmrun_err pe = sdl_path_find_for_order(
                fs, &mct, slot0, sel->side, mtype, max_mp, sel->x, sel->y, tx, ty,
                NULL, NULL, path, REALMRUN_HUD_PATH_CAP, &plen, NULL);
            g_path_turn_budget = 0u;
            int need_start = pe != REALMRUN_OK || plen < 2;
            int s1_deferred = !need_start && sdl_stack_mask_tile_deferred(
                fs, sel_idx, sel, mtype, mask, path[1].x, path[1].y);
            if (sub_mp == 0u && !(defer_active && max_mp > 0u)) {
                path_nomem = pe == REALMRUN_E_NOMEM;
                goto clear_path;
            }
            if (!need_start) {
                int unexplored = fs->hidden_map && fs->session.game.fog.bits &&
                    !realmrun_fog_explored(&fs->session.game.fog, sel->side, path[1].x, path[1].y);
                uint16_t cost = unexplored
                    ? sdl_fog_safe_unk_cost(fs->scene.map, &mct, slot0, mtype)
                    : sdl_stack_tile_cost(fs, &mct, slot0, mtype, path[1].x, path[1].y);
                uint16_t eff = cost == 0u ? 1u : cost;
                int substituted = path[1].x != tx || path[1].y != ty;
                int assault = plen == 2 &&
                    (sdl_tile_has_visible_hostile_stack(fs, sel->side, path[1].x, path[1].y) ||
                     sdl_city_has_adj_visible_hostile_stack(fs, sel->side, sel->x, sel->y,
                         path[1].x, path[1].y,
                         substituted ? (int)tx : -1, substituted ? (int)ty : -1));
                need_start = s1_deferred ? (cost == REALMRUN_COST_IMPASSABLE || eff > max_mp)
                    : (sub_mp == 0u || (!assault &&
                       (cost == REALMRUN_COST_IMPASSABLE || eff > sub_mp)));
            }
            if (pe != REALMRUN_E_NOMEM &&
                ((need_start && (sub_mp > 0u || (defer_active && max_mp > 0u))) ||
                 (sub_mp > 0u &&
                  sdl_path_first_turn1_deferred_step(fs, &mct, slot0, mtype, sub_mp, max_mp,
                      sel_idx, sel, mask, path, plen, NULL, NULL) > 0))) {
                realmrun_point detour[REALMRUN_HUD_PATH_CAP];
                size_t retry_len = 0;
                realmrun_err retry_err = sdl_path_find_subset_affordable_start(
                    fs, &mct, slot0, sel->side, mtype, sub_mp, max_mp, sel_idx, sel, mask,
                    !need_start, sel->x, sel->y, tx, ty, ordered_hostile,
                    detour, REALMRUN_HUD_PATH_CAP, &retry_len, NULL);
                int target_hostile = sdl_tile_has_visible_hostile_stack(
                    fs, sel->side, (unsigned)tx, (unsigned)ty);
                int detour_pref = target_hostile && retry_err == REALMRUN_OK && retry_len >= 2 &&
                    (detour[retry_len - 1].x != (uint16_t)tx ||
                     detour[retry_len - 1].y != (uint16_t)ty);
                int path_pref = target_hostile && plen >= 2 &&
                    (path[plen - 1].x != (uint16_t)tx ||
                     path[plen - 1].y != (uint16_t)ty);
                if (need_start) {
                    pe = retry_err;
                    plen = 0;
                } else if (retry_err == REALMRUN_E_NOMEM) {
                    path_nomem = 1;
                }
                if (retry_err == REALMRUN_OK && retry_len >= 2 &&
                    (need_start ||
                     sdl_path_turn_clock_cost(fs, &mct, slot0, mtype,
                         sub_mp, max_mp, sel_idx, sel, mask,
                         detour, retry_len,
                         detour_pref ? (int)tx : -1, detour_pref ? (int)ty : -1) <
                     sdl_path_turn_clock_cost(fs, &mct, slot0, mtype,
                         sub_mp, max_mp, sel_idx, sel, mask,
                         path, plen,
                         path_pref ? (int)tx : -1, path_pref ? (int)ty : -1))) {
                    memcpy(path, detour, retry_len * sizeof(path[0]));
                    plen = retry_len;
                }
            }
            if (pe == REALMRUN_OK && plen >= 2) {
                int substituted = ordered_hostile &&
                    (path[plen - 1].x != tx || path[plen - 1].y != ty);
                if (!substituted || sdl_tile_has_visible_hostile_stack(fs, sel->side, tx, ty)) {
                    int defer = sdl_stack_mask_tile_deferred(fs, sel_idx, sel, mtype, mask,
                        path[1].x, path[1].y);
                    if (sub_mp == 0u && !defer)
                        goto clear_path;
                    sdl_populate_hud_path_ex(fs, hud, path, plen, 1, sub_mp == 0u || defer,
                        substituted ? (int)tx : -1, substituted ? (int)ty : -1);
                    g_path_is_hover = 0;
                    return path_nomem;
                }
            }
            path_nomem |= pe == REALMRUN_E_NOMEM;
            if (sub_mp == 0u)
                goto clear_path;
            if (pe != REALMRUN_E_NOMEM) {
                if (tx >= fs->scene.map->width || ty >= fs->scene.map->height) {
                    sdl_clear_subset_plot(sel_idx);
                } else if ((!fs->hidden_map || !fs->session.game.fog.bits ||
                            realmrun_fog_explored(&fs->session.game.fog, sel->side, tx, ty)) &&
                           (!fs->session.game.fog.cells ||
                            realmrun_fog_visible(&fs->session.game.fog, sel->side, tx, ty)) &&
                           !sdl_tile_has_visible_hostile_stack(fs, sel->side, tx, ty)) {
                    uint16_t tc = sdl_stack_tile_cost(fs, &mct, slot0, mtype, tx, ty);
                    if ((tc == REALMRUN_COST_IMPASSABLE || (tc == 0u ? 1u : tc) > max_mp) &&
                        !sdl_tile_in_visible_guarded_city(fs, sel->side, tx, ty))
                        sdl_clear_subset_plot(sel_idx);
                }
            }
            goto clear_path;
        }
        goto clear_path;
    }
    if (sel && sel->used && sel->side == fs->session.game.current && sel->count > 0 &&
        !sdl_has_selected_subset(sel, hud) && hud->stack_has_goal[sel_idx]) {
        int valid_goal = g_goal_gen[sel_idx] != 0u &&
                         g_goal_gen[sel_idx] == fs->session.game.stacks.slot_gen[sel_idx];
        if (!valid_goal ||
            hud->stack_goal_x[sel_idx] >= fs->scene.map->width ||
            hud->stack_goal_y[sel_idx] >= fs->scene.map->height ||
            (sel->x == hud->stack_goal_x[sel_idx] && sel->y == hud->stack_goal_y[sel_idx]) ||
            /* Intentional invisibility-safe contract: on a visible tile with no visible enemy, a departed defender and an undetected invisible defender are indistinguishable to the player;
               breaking target lock avoids both leaking invisibility and wasting MP marching toward an empty tile. */
            (g_goal_was_hostile[sel_idx] &&
             (!fs->session.game.fog.cells ||
              realmrun_fog_visible(&fs->session.game.fog, sel->side,
                                   hud->stack_goal_x[sel_idx], hud->stack_goal_y[sel_idx])) &&
             !sdl_tile_has_visible_hostile_stack(fs, sel->side,
                                                 hud->stack_goal_x[sel_idx], hud->stack_goal_y[sel_idx]))) {
            hud->stack_has_goal[sel_idx] = 0u;
            g_goal_gen[sel_idx] = 0u;
            g_goal_was_hostile[sel_idx] = 0u;
        }
    }
    if (sel && sel->used && sel->side == fs->session.game.current && sel->count > 0 &&
        !sdl_has_selected_subset(sel, hud) && hud->stack_has_goal[sel_idx]) {
        realmrun_move_cost_table mct;
        int slot0 = sdl_build_session_move_costs(fs, &mct);
        realmrun_point path[REALMRUN_HUD_PATH_CAP];
        size_t plen = 0;
        uint32_t tcost = 0;
        realmrun_move_type mtype = sdl_effective_move_type(fs, &mct, slot0, sel);
        uint16_t max_mp = sdl_stack_max_mp(fs, sel);
        uint16_t cur_mp = realmrun_stack_move_points(sel);
        if (cur_mp > max_mp)
            g_path_turn_budget = cur_mp;
        realmrun_err pe = sdl_path_find_for_order(
                fs, &mct, slot0, sel->side, mtype, max_mp,
                (unsigned)sel->x, (unsigned)sel->y, hud->stack_goal_x[sel_idx], hud->stack_goal_y[sel_idx],
                NULL, NULL, path, REALMRUN_HUD_PATH_CAP, &plen, &tcost);
        g_path_turn_budget = 0u;
        if (pe == REALMRUN_OK && plen >= 2 && g_goal_was_hostile[sel_idx] &&
            (path[plen - 1].x != hud->stack_goal_x[sel_idx] ||
             path[plen - 1].y != hud->stack_goal_y[sel_idx]) &&
            !sdl_tile_has_visible_hostile_stack(fs, sel->side,
                                                hud->stack_goal_x[sel_idx], hud->stack_goal_y[sel_idx])) {
            pe = REALMRUN_E_NOT_FOUND;
            plen = 0;
        }
        path_nomem = (pe == REALMRUN_E_NOMEM);
        if (pe != REALMRUN_OK || plen < 2) {
            int gx = hud->stack_goal_x[sel_idx];
            int gy = hud->stack_goal_y[sel_idx];
            int adx = gx - sel->x;
            int ady = gy - sel->y;
            if (max_mp >= 1u && adx >= -1 && adx <= 1 && ady >= -1 && ady <= 1 &&
                (adx != 0 || ady != 0) &&
                !sdl_tile_has_visible_ally(fs, sel->side, gx, gy) &&
                sdl_tile_has_visible_hostile_stack(fs, sel->side, gx, gy)) {
                path[0] = (realmrun_point){sel->x, sel->y};
                path[1] = (realmrun_point){gx, gy};
                plen = 2;
                pe = REALMRUN_OK;
            } else if (pe != REALMRUN_E_NOMEM &&
                       ((unsigned)gx >= fs->scene.map->width ||
                        (unsigned)gy >= fs->scene.map->height ||
                        ((!fs->hidden_map || !fs->session.game.fog.bits ||
                          realmrun_fog_explored(&fs->session.game.fog, sel->side, gx, gy)) &&
                         (!fs->session.game.fog.cells ||
                          realmrun_fog_visible(&fs->session.game.fog, sel->side, gx, gy)))) &&
                       !sdl_tile_has_visible_hostile_stack(fs, sel->side, gx, gy)) {
                uint16_t tc = sdl_stack_tile_cost(fs, &mct, slot0, mtype,
                                                  gx, gy);
                if ((tc == REALMRUN_COST_IMPASSABLE || (tc == 0u ? 1u : tc) > max_mp) &&
                    !sdl_tile_in_visible_guarded_city(fs, sel->side, gx, gy)) {
                    hud->stack_has_goal[sel_idx] = 0u;
                    g_goal_gen[sel_idx] = 0u;
                    g_goal_was_hostile[sel_idx] = 0u;
                }
            }
        }
        if (pe == REALMRUN_OK && plen >= 2) {
            int defer = sdl_stack_mask_tile_deferred(fs, sel_idx, sel, mtype, 0xFFu,
                path[1].x, path[1].y);
            if (realmrun_stack_move_points(sel) > 0u &&
                sdl_path_first_turn1_deferred_step(fs, &mct, slot0, mtype,
                    realmrun_stack_move_points(sel), max_mp, sel_idx, sel, 0xFFu,
                    path, plen, NULL, NULL) > 0) {
                realmrun_point detour[REALMRUN_HUD_PATH_CAP];
                size_t retry_len = 0;
                realmrun_err retry_err = sdl_path_find_subset_affordable_start(
                    fs, &mct, slot0, sel->side, mtype, realmrun_stack_move_points(sel),
                    max_mp, sel_idx, sel, 0xFFu, 1, (unsigned)sel->x, (unsigned)sel->y,
                    hud->stack_goal_x[sel_idx], hud->stack_goal_y[sel_idx],
                    g_goal_was_hostile[sel_idx] != 0u, detour, REALMRUN_HUD_PATH_CAP,
                    &retry_len, NULL);
                int target_hostile = sdl_tile_has_visible_hostile_stack(
                    fs, sel->side, (unsigned)hud->stack_goal_x[sel_idx], (unsigned)hud->stack_goal_y[sel_idx]);
                int detour_pref = target_hostile && retry_err == REALMRUN_OK && retry_len >= 2 &&
                    (detour[retry_len - 1].x != (uint16_t)hud->stack_goal_x[sel_idx] ||
                     detour[retry_len - 1].y != (uint16_t)hud->stack_goal_y[sel_idx]);
                int path_pref = target_hostile && plen >= 2 &&
                    (path[plen - 1].x != (uint16_t)hud->stack_goal_x[sel_idx] ||
                     path[plen - 1].y != (uint16_t)hud->stack_goal_y[sel_idx]);
                if (retry_err == REALMRUN_E_NOMEM) {
                    path_nomem = 1;
                } else if (retry_err == REALMRUN_OK && retry_len >= 2 &&
                    sdl_path_turn_clock_cost(fs, &mct, slot0, mtype,
                        realmrun_stack_move_points(sel), max_mp, sel_idx, sel, 0xFFu,
                        detour, retry_len,
                        detour_pref ? (int)hud->stack_goal_x[sel_idx] : -1,
                        detour_pref ? (int)hud->stack_goal_y[sel_idx] : -1) <
                    sdl_path_turn_clock_cost(fs, &mct, slot0, mtype,
                        realmrun_stack_move_points(sel), max_mp, sel_idx, sel, 0xFFu,
                        path, plen,
                        path_pref ? (int)hud->stack_goal_x[sel_idx] : -1,
                        path_pref ? (int)hud->stack_goal_y[sel_idx] : -1)) {
                    memcpy(path, detour, retry_len * sizeof(path[0]));
                    plen = retry_len;
                    defer = sdl_stack_mask_tile_deferred(fs, sel_idx, sel, mtype, 0xFFu,
                        path[1].x, path[1].y);
                }
            }
            if (pe == REALMRUN_OK && plen >= 2) {
                int substituted = (hud->stack_goal_x[sel_idx] != path[plen - 1].x ||
                                   hud->stack_goal_y[sel_idx] != path[plen - 1].y) &&
                    sdl_tile_has_visible_hostile_stack(fs, sel->side,
                        hud->stack_goal_x[sel_idx], hud->stack_goal_y[sel_idx]);
                sdl_populate_hud_path_ex(fs, hud, path, plen, 1, defer,
                                         substituted ? (int)hud->stack_goal_x[sel_idx] : -1,
                                         substituted ? (int)hud->stack_goal_y[sel_idx] : -1);
                g_path_is_hover = 0;
                g_full_touch_gen = 0u;
                return path_nomem;
            }
        }
    }
clear_path:
    hud->path_len = 0;
    g_path_gen = 0u;
    g_path_is_hover = 0;
    hud->path_tiers_explicit = 0u;
    hud->path_start = 0;
    return path_nomem;
}

static int sdl_tile_has_visible_ally(const realmrun_frontend_session *fs,
                                     int side, unsigned x, unsigned y)
{
    const realmrun_game *g = &fs->session.game;
    if (!g->fog.bits || realmrun_fog_explored(&g->fog, side, x, y)) {
        for (int ci = 0; ci < (int)g->cities.count; ci++) {
            const realmrun_city *ct = &g->cities.cities[ci];
            if (ct->razed || ct->side == side ||
                x < ct->x || x > (unsigned)ct->x + 1u ||
                y < ct->y || y > (unsigned)ct->y + 1u)
                continue;
            if (sdl_is_allied_target(fs, side, ct->side) &&
                (!g->fog.cells || realmrun_fog_visible(&g->fog, side, x, y)))
                return 1;
        }
    }
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        const realmrun_stack *s = &g->stacks.stacks[i];
        if (!s->used || s->count <= 0 || !sdl_is_allied_target(fs, side, s->side))
            continue;
        if (s->x == x && s->y == y &&
            realmrun_game_stack_visible_to(g, s, side, 1))
            return 1;
    }
    return 0;
}

static uint64_t g_goal_retry_epoch = 0u;
static int g_goal_retry_mt = -1;
static uint16_t g_goal_retry_mp = 0u;
static uint16_t g_goal_retry_max_mp = 0u;
static uint64_t g_goal_retry_gen = 0u;
static int g_goal_retry_turn = -1;
static int g_goal_retry_side = -1;
static uint16_t g_goal_retry_sx = UINT16_MAX;
static uint16_t g_goal_retry_sy = UINT16_MAX;
static uint16_t g_goal_retry_x = UINT16_MAX;
static uint16_t g_goal_retry_y = UINT16_MAX;
static uint8_t g_goal_retry_mask = 0u;
static uint64_t g_goal_retry_defer_hash = 0u;
static uintptr_t g_goal_retry_fs, g_goal_retry_map;

static uint64_t sdl_hud_path_hash(const realmrun_hud_view_model *hud)
{
    uint64_t path_hash = UINT64_C(14695981039346656037);
    for (int k = hud->path_start; k < hud->path_len; k++) {
        const uint16_t point[] = {hud->path_x[k], hud->path_y[k]};
        const unsigned char *bytes = (const unsigned char *)point;
        for (size_t j = 0; j < sizeof(point); j++)
            path_hash = (path_hash ^ bytes[j]) * UINT64_C(1099511628211);
    }
    return path_hash;
}

/* Keep hover labels aligned with the tactical HUD click regions. */
enum {
    SDL_TIP_HERO = 1u << 0,
    SDL_TIP_FLY = 1u << 1,
    SDL_TIP_SIEGE = 1u << 2,
    SDL_TIP_ANTI_AIR = 1u << 3
};

static unsigned sdl_hover_unit_traits(const realmrun_game *g,
                                      const realmrun_stack *st, int i,
                                      const realmrun_combat_unit *combat)
{
    unsigned traits = combat->is_hero ? SDL_TIP_HERO : 0u;
    int move_type = (st->unit_move_types_valid & (1u << i))
        ? st->unit_move_types[i] : st->move_type;
    if (move_type == REALMRUN_MOVE_FLYING || (st->ench_mask & REALMRUN_ENCH_FLY) ||
        realmrun_combat_unit_has_token(combat, "fly"))
        traits |= SDL_TIP_FLY;
    unsigned kind = st->units[i].kind;
    const char *tag = g->arms && kind < g->arm_count ? g->arms[kind].id : "";
    if (realmrun_combat_unit_has_token(combat, "siege") ||
        strncasecmp(tag, "CATAP", 5) == 0 || strncasecmp(tag, "SIEGE", 5) == 0 ||
        strncasecmp(tag, "BATRAM", 6) == 0 || strncasecmp(tag, "BALLIS", 6) == 0)
        traits |= SDL_TIP_SIEGE;
    if (realmrun_combat_unit_has_token(combat, "antiair") ||
        realmrun_combat_unit_has_token(combat, "anti-air"))
        traits |= SDL_TIP_ANTI_AIR;
    return traits;
}

static void sdl_hover_format_traits(char *out, size_t cap, unsigned traits,
                                    const char *prefix)
{
    snprintf(out, cap, "%s%s%s%s%s", traits ? prefix : "",
             traits & SDL_TIP_HERO ? " [Hero]" : "",
             traits & SDL_TIP_FLY ? " [Fly]" : "",
             traits & SDL_TIP_SIEGE ? " [Siege]" : "",
             traits & SDL_TIP_ANTI_AIR ? " [Anti-Air]" : "");
}

static void sdl_hover_map_tip(const realmrun_frontend_session *fs,
                              unsigned tx, unsigned ty, char *tip, size_t cap)
{
    const realmrun_game *g = &fs->session.game;
    const realmrun_map *map = fs->scene.map;
    if (!realmrun_map_in_map(map, tx, ty))
        return;
    if (fs->hidden_map && !realmrun_fog_explored(&g->fog, g->current, tx, ty)) {
        snprintf(tip, cap, "Unexplored Territory");
        return;
    }
    int tile_visible = !fs->hidden_map ||
        realmrun_fog_visible(&g->fog, g->current, tx, ty);

    char terrain[24];
    realmrun_game_terrain_token_at(g, tx, ty, terrain, sizeof(terrain));
    realmrun_move_cost_table mct;
    int slot0 = sdl_build_session_move_costs(fs, &mct);
    uint16_t cost = sdl_stack_tile_cost(fs, &mct, slot0, REALMRUN_MOVE_LAND, tx, ty);
    if (!terrain[0]) {
        int water = sdl_stack_tile_cost(fs, &mct, slot0, REALMRUN_MOVE_NAVAL, tx, ty)
                    != REALMRUN_COST_IMPASSABLE;
        snprintf(terrain, sizeof(terrain), "%s", water ? "Water" :
                 cost == REALMRUN_COST_IMPASSABLE ? "Impassable terrain" : "Plain");
    }

    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        const realmrun_stack *st = &g->stacks.stacks[i];
        if (!st->used || st->count <= 0 || st->x != tx || st->y != ty ||
            (!tile_visible && st->side != g->current) ||
            !realmrun_game_stack_visible_to(g, st, g->current,
                                            sdl_is_allied_target(fs, g->current, st->side)))
            continue;
        int max_str = 0;
        unsigned traits = 0;
        for (int u = 0; u < st->count; u++) {
            realmrun_combat_unit combat;
            realmrun_game_combat_unit_for_unit(g, &st->units[u], &combat);
            if (combat.strength > max_str) max_str = combat.strength;
            traits |= sdl_hover_unit_traits(g, st, u, &combat);
        }
        char side[32], tags[40];
        sdl_side_display_name(fs, st->side, side, sizeof(side));
        sdl_hover_format_traits(tags, sizeof(tags), traits, "");
        snprintf(tip, cap, "%s Army (%d units, STR %d)|%s%s",
                 side, st->count, max_str, terrain, tags);
        return;
    }

    for (int i = 0; i < g->cities.count; i++) {
        const realmrun_city *city = &g->cities.cities[i];
        if (city->razed || tx < city->x || tx - city->x > 1u ||
            ty < city->y || ty - city->y > 1u)
            continue;
        if (!tile_visible && city->side != g->current) {
            snprintf(tip, cap, "%s|Fog of War (Not Visible)", city->name);
            return;
        }
        int garrison = 0;
        for (int j = 0; j < REALMRUN_STACK_POOL; j++) {
            const realmrun_stack *st = &g->stacks.stacks[j];
            if (st->used && st->side == city->side &&
                st->x >= city->x && st->x - city->x <= 1 &&
                st->y >= city->y && st->y - city->y <= 1 &&
                (!fs->hidden_map || st->side == g->current ||
                 realmrun_fog_visible(&g->fog, g->current, st->x, st->y)) &&
                realmrun_game_stack_visible_to(g, st, g->current,
                                                sdl_is_allied_target(fs, g->current, st->side)))
                garrison += st->count;
        }
        char side[32];
        sdl_side_display_name(fs, city->side, side, sizeof(side));
        snprintf(tip, cap, "%s (Def %u)|%s Garrison:%d",
                 city->name, (unsigned)city->defence, side, garrison);
        return;
    }

    int ruin = realmrun_ruin_search_index_at(fs->scn, tx, ty);
    realmrun_placement place;
    if (ruin >= 0 && realmrun_placement_get(realmrun_scenario_ruins(fs->scn),
                                          (unsigned)ruin, &place) == REALMRUN_OK) {
        if (!tile_visible)
            snprintf(tip, cap, "%s|Fog of War (Not Visible)", place.name);
        else
            snprintf(tip, cap, "%s|%s", place.name,
                     realmrun_ruin_search_done(&fs->ruin_search, ruin) ? "Searched" : "Unsearched");
        return;
    }
    const realmrun_placement_table *sites = fs->scn ? realmrun_scenario_sites(fs->scn) : NULL;
    for (unsigned i = 0; sites && i < sites->count; i++) {
        if (realmrun_placement_get(sites, i, &place) == REALMRUN_OK &&
            place.x == tx && place.y == ty) {
            snprintf(tip, cap, "%s|%s", place.name,
                     tile_visible ? "Unsearched" : "Fog of War (Not Visible)");
            return;
        }
    }

    if (cost == REALMRUN_COST_IMPASSABLE)
        snprintf(tip, cap, "%s|Move cost: impassable", terrain);
    else
        snprintf(tip, cap, "%s|Move cost: %u", terrain, (unsigned)cost);
}

static void sdl_update_hover_tooltip(const realmrun_frontend_session *fs,
                                     realmrun_hud_view_model *hud, realmrun_redraw *rd,
                                     int gx, int gy, int map_dst_x, int map_dst_y,
                                     int map_view_w, int map_view_h, int map_blocked)
{
    int prev_vis = hud->hover_visible;
    int moved = gx != hud->hover_x || gy != hud->hover_y;
    char prev_tip[160], next_tip[160] = "";
    memcpy(prev_tip, hud->hover_tooltip, sizeof(prev_tip));

    if (g_active_options.hover_tooltips && !map_blocked && fs && fs->opened) {
        const realmrun_game *g = &fs->session.game;
        if (gx >= 530 && gx < 638) {
            const char *label = NULL;
            if (gy >= 133 && gy < 173) {
                static const char *const commands[2][3] = {
                    {"Next Army (Tab)", "Group/Select", "March / Cycle Army"},
                    {"Search Ruin (S)", "Deselect Army", "City Ops (C)"}
                };
                label = gx >= 611 ? "End Turn (Space / Enter)" :
                    commands[gy >= 153][(gx - 530) / 27];
            } else if (gy >= 174 && gy < 240) {
                static const char *const shields[2][3] = {
                    {"Diplomacy (Shift+D)", "Ruins Report", "Reports (R)"},
                    {"Hero Info (H)", "Spellbook (M)", "Options (F10)"}
                };
                label = shields[gy >= 207][gx < 566 ? 0 : gx < 600 ? 1 : 2];
            } else if (gy >= 252 && gy < 464) {
                const realmrun_stack *sel = realmrun_stack_at_const(&g->stacks,
                                                                    hud->selected_stack_index);
                int uidx = ((gy - 252) / 53) * 2 + (gx >= 584 ? 1 : 0);
                if (sel && uidx < sel->count) {
                    const realmrun_unit *unit = &sel->units[uidx];
                    realmrun_combat_unit combat;
                    realmrun_game_combat_unit_for_unit(g, unit, &combat);
                    int hid = realmrun_game_unit_hero_id(g, unit->kind);
                    const char *name = hid >= 0 && hid < REALMRUN_FRONTEND_HERO_POOL
                        ? fs->hero_pool[hid].name : combat.name;
                    char tags[40];
                    sdl_hover_format_traits(tags, sizeof(tags),
                                            sdl_hover_unit_traits(g, sel, uidx, &combat), "|");
                    snprintf(next_tip, sizeof(next_tip), "%s STR:%d MV:%u HP:%d%s",
                             name[0] ? name : "Unit", combat.strength,
                             (unsigned)unit->move_points, combat.hits, tags);
                }
            }
            if (label)
                snprintf(next_tip, sizeof(next_tip), "%s", label);
        } else if (gx < 528 && fs->scene.map &&
                   gx >= map_dst_x && gx < map_dst_x + map_view_w &&
                   gy >= map_dst_y && gy < map_dst_y + map_view_h) {
            int tp = (int)(fs->view.tile_px ? fs->view.tile_px : 48u);
            unsigned tx = (unsigned)(((int)fs->view.scroll_x + gx - map_dst_x) / tp);
            unsigned ty = (unsigned)(((int)fs->view.scroll_y + gy - map_dst_y) / tp);
            sdl_hover_map_tip(fs, tx, ty, next_tip, sizeof(next_tip));
        }
    }

    hud->hover_x = gx;
    hud->hover_y = gy;
    hud->hover_visible = next_tip[0] != '\0';
    memcpy(hud->hover_tooltip, next_tip, sizeof(next_tip));
    if (prev_vis != hud->hover_visible || strcmp(prev_tip, next_tip) != 0 ||
        (hud->hover_visible && moved))
        realmrun_redraw_mark_all(rd);
}

static void sdl_update_hover_path_and_cursor(const realmrun_frontend_session *fs,
                                             realmrun_hud_view_model *hud,
                                             int gx, int gy,
                                             int map_dst_x, int map_dst_y,
                                             int map_view_w, int map_view_h,
                                             int map_blocked)
{
    if (!hud) return;
    hud->cursor_x = gx;
    hud->cursor_y = gy;
    hud->cursor_anim = (uint8_t)((SDL_GetTicks() / 150u) & 3u);
    if (g_march.active) {
        hud->cursor_kind = REALMRUN_HUD_CURSOR_ARROW;
        return;
    }

    const realmrun_game *g = fs && fs->opened ? &fs->session.game : NULL;
    int sel_idx = hud->selected_stack_index;
    const realmrun_stack *sel =
        (g && sel_idx >= 0 && sel_idx < REALMRUN_STACK_POOL)
            ? realmrun_stack_at_const(&g->stacks, sel_idx)
            : NULL;
    if (!sel || !sel->used || sel->side != g->current || sel->count <= 0) {
        sel = NULL;
        hud->path_len = 0;
        hud->path_start = 0;
        hud->path_tiers_explicit = 0u;
        g_path_is_hover = 0;
        g_path_gen = 0u;
    }
    int cur_side = g ? g->current : -1;
    uint64_t sel_gen = sel ? g->stacks.slot_gen[sel_idx] : 0u;
    int keep_path = sel && hud->path_len >= 2 && !g_path_is_hover && g_path_gen != 0u &&
                    g_path_gen == fs->session.game.stacks.slot_gen[sel_idx];
    int has_subset = sdl_has_selected_subset(sel, hud);
    if (has_subset &&
        !(g_subset_plot[sel_idx].gen != 0u && g_subset_plot[sel_idx].gen == sel_gen &&
          g_subset_plot[sel_idx].mask == hud->sidebar_unit_sel_mask))
        keep_path = 0;
    if (keep_path && fs && fs->opened && fs->scene.map) {
        int goal_state = (hud->stack_has_goal[sel_idx] && g_goal_gen[sel_idx] == sel_gen)
            ? (g_goal_was_hostile[sel_idx] ? 2 : 1) : 0;
        uint16_t goal_x = goal_state ? hud->stack_goal_x[sel_idx] : UINT16_MAX;
        uint16_t goal_y = goal_state ? hud->stack_goal_y[sel_idx] : UINT16_MAX;
        if (has_subset) {
            goal_x = g_subset_plot[sel_idx].tx;
            goal_y = g_subset_plot[sel_idx].ty;
            goal_state = g_subset_plot[sel_idx].hostile ? 2 : 1;
        }
        uint16_t sel_mp = 0u;
        uint16_t sel_max_mp = sdl_selected_subset_max_mp(fs, sel, hud);
        realmrun_move_cost_table mct;
        int slot0 = sdl_build_session_move_costs(fs, &mct);
        realmrun_move_type mtype;
        sdl_selected_subset_caps(fs, &mct, slot0, sel, hud, &sel_mp, &mtype);
        uint64_t path_hash = sdl_hud_path_hash(hud);
        int subset_pool_full = has_subset && !sdl_stack_pool_has_free_slot(&g->stacks);
        uint64_t keep_defer_hash = sdl_stack_mask_defer_hash(fs, sel_idx, sel, mtype,
            has_subset ? hud->sidebar_unit_sel_mask : 0xFFu);
        if (subset_pool_full || !(g_keep_val_gen == g_path_gen && g_keep_val_epoch == g_hover_world_epoch &&
              g_keep_val_fs == (uintptr_t)fs && g_keep_val_map == (uintptr_t)fs->scene.map &&
              g_keep_val_turn == g->turn && g_keep_val_side == cur_side &&
              g_keep_val_sx == sel->x && g_keep_val_sy == sel->y &&
              g_keep_val_path_hash == path_hash &&
              g_keep_val_defer_hash == keep_defer_hash &&
              g_keep_val_mask == (uint8_t)(has_subset ? hud->sidebar_unit_sel_mask : 0xFFu) &&
              g_keep_val_mp == sel_mp && g_keep_val_max_mp == sel_max_mp &&
              g_keep_val_mt == (int)mtype &&
              g_keep_val_goal_state == goal_state && g_keep_val_gx == goal_x && g_keep_val_gy == goal_y &&
              g_keep_val_len == hud->path_len && g_keep_val_start == hud->path_start)) {
            const realmrun_map *map = fs->scene.map;
            unsigned min_x = UINT_MAX, min_y = UINT_MAX;
            unsigned max_x = 0, max_y = 0;
            int blocked = 0;
            if (subset_pool_full ||
                (g_path_built_defer_hash != keep_defer_hash || g_path_built_turn != g->turn)) {
                blocked = 1;
            } else if (hud->path_start < 1 || hud->path_start >= hud->path_len ||
                hud->path_x[hud->path_start - 1] != sel->x ||
                hud->path_y[hud->path_start - 1] != sel->y) {
                blocked = 1;
            } else if (goal_state == 2 &&
                       (goal_x >= map->width || goal_y >= map->height ||
                        ((!g->fog.cells || realmrun_fog_visible(&g->fog, cur_side, goal_x, goal_y)) &&
                         !sdl_tile_has_visible_hostile_stack(fs, cur_side, goal_x, goal_y)))) {
                blocked = 1;
            } else {
                int sdx = (int)hud->path_x[hud->path_start] - (int)sel->x;
                int sdy = (int)hud->path_y[hud->path_start] - (int)sel->y;
                if (sdx < -1 || sdx > 1 || sdy < -1 || sdy > 1 || (sdx == 0 && sdy == 0))
                    blocked = 1;
            }
            uint32_t rem_mp = sel_mp;
            int use_fog = fs->hidden_map && g->fog.bits;
            uint16_t unk_cost = !blocked && map && use_fog
                ? sdl_fog_safe_unk_cost(map, &mct, slot0, mtype) : 0u;
            for (int k = hud->path_start; !blocked && k < hud->path_len; k++) {
                unsigned px = hud->path_x[k], py = hud->path_y[k];
                if (px < min_x) min_x = px;
                if (px > max_x) max_x = px;
                if (py < min_y) min_y = py;
                if (py > max_y) max_y = py;
                if (map) {
                    if (rem_mp > 0u && sdl_stack_mask_tile_deferred(fs, sel_idx, sel, mtype,
                            has_subset ? hud->sidebar_unit_sel_mask : 0xFFu, px, py))
                        rem_mp = 0u;
                    int unexplored = use_fog &&
                        !realmrun_fog_explored(&g->fog, cur_side, px, py);
                    uint16_t tc = unexplored ? unk_cost
                        : sdl_stack_tile_cost(fs, &mct, slot0, mtype, px, py);
                    uint32_t eff_tc = tc == 0u ? 1u : tc;
                    if (tc != REALMRUN_COST_IMPASSABLE && rem_mp >= eff_tc) {
                        rem_mp -= eff_tc;
                        continue;
                    }
                    rem_mp = 0u;
                    if (!unexplored && (tc == REALMRUN_COST_IMPASSABLE || eff_tc > sel_max_mp)) {
                        if (k == hud->path_len - 1 &&
                            (sdl_tile_has_visible_hostile_stack(fs, cur_side, px, py) ||
                             (k >= 1 && sdl_city_has_adj_visible_hostile_stack(fs, cur_side,
                                 hud->path_x[k - 1], hud->path_y[k - 1], px, py,
                                 (goal_state == 2 && (goal_x != px || goal_y != py)) ? (int)goal_x : -1,
                                 (goal_state == 2 && (goal_x != px || goal_y != py)) ? (int)goal_y : -1))))
                            continue;
                        blocked = 1;
                        break;
                    }
                }
            }
            if (!blocked && map &&
                hud->path_start < hud->path_len) {
                for (int ci = 0; !blocked && ci < (int)g->cities.count; ci++) {
                    const realmrun_city *ct = &g->cities.cities[ci];
                    unsigned x = ct->x, y = ct->y;
                    if (ct->razed || x > max_x || x + 1u < min_x ||
                        y > max_y || y + 1u < min_y || ct->side == cur_side)
                        continue;
                    int allied_city = sdl_is_allied_target(fs, cur_side, ct->side);
                    if (!allied_city && !sdl_city_has_visible_hostile_stack(fs, cur_side, ct))
                        continue;
                    int path_end = allied_city ? hud->path_len : hud->path_len - 1;
                    for (int k = hud->path_start; k < path_end; k++) {
                        unsigned px = hud->path_x[k], py = hud->path_y[k];
                        if (px >= x && px <= x + 1u && py >= y && py <= y + 1u &&
                            px < map->width && py < map->height &&
                            (!g->fog.bits || (allied_city ? realmrun_fog_visible(&g->fog, cur_side, px, py)
                                                         : realmrun_fog_explored(&g->fog, cur_side, px, py)))) {
                            blocked = 1;
                            break;
                        }
                    }
                }
                for (int i = 0; !blocked && i < REALMRUN_STACK_POOL; i++) {
                    const realmrun_stack *s = &g->stacks.stacks[i];
                    if (!s->used || s->count <= 0 ||
                        s->x < min_x || s->x > max_x || s->y < min_y || s->y > max_y ||
                        s->x >= map->width || s->y >= map->height)
                        continue;
                    int allied = sdl_is_allied_target(fs, cur_side, s->side);
                    if ((!allied && s->side == cur_side) ||
                        !realmrun_game_stack_visible_to(g, s, cur_side, allied ? 1 : 0))
                        continue;
                    int path_end = allied ? hud->path_len : hud->path_len - 1;
                    for (int k = hud->path_start; k < path_end; k++) {
                        if (hud->path_x[k] == s->x && hud->path_y[k] == s->y) {
                            blocked = 1;
                            break;
                        }
                    }
                }
            }
            if (blocked) {
                g_hover_tx = -1;
                hud->path_len = 0;
                sdl_restore_saved_goal_path(fs, hud);
                path_hash = sdl_hud_path_hash(hud);
                keep_path = (hud->path_len >= 2);
            } else {
                realmrun_point path[REALMRUN_HUD_PATH_CAP];
                for (int k = 0; k < hud->path_len; k++)
                    path[k] = (realmrun_point){.x = hud->path_x[k], .y = hud->path_y[k]};
                int start = hud->path_start;
                int force_next_turn = start >= 1 && start < hud->path_len &&
                    sdl_stack_mask_tile_deferred(fs, sel_idx, sel, mtype,
                                                 has_subset ? hud->sidebar_unit_sel_mask : 0xFFu,
                                                 path[start].x, path[start].y);
                int substituted = goal_state &&
                    (goal_x != path[hud->path_len - 1].x ||
                     goal_y != path[hud->path_len - 1].y) &&
                    sdl_tile_has_visible_hostile_stack(fs, cur_side, goal_x, goal_y);
                sdl_populate_hud_path_ex(fs, hud, path, hud->path_len, start, force_next_turn,
                                         substituted ? (int)goal_x : -1,
                                         substituted ? (int)goal_y : -1);
                g_path_is_hover = 0;
            }
            g_keep_val_epoch = g_hover_world_epoch;
            g_keep_val_fs = (uintptr_t)fs;
            g_keep_val_map = (uintptr_t)fs->scene.map;
            g_keep_val_turn = g->turn;
            g_keep_val_side = cur_side;
            g_keep_val_sx = sel->x;
            g_keep_val_sy = sel->y;
            g_keep_val_path_hash = path_hash;
            g_keep_val_gen = keep_path ? g_path_gen : 0u;
            g_keep_val_mask = (uint8_t)(has_subset ? hud->sidebar_unit_sel_mask : 0xFFu);
            g_keep_val_defer_hash = keep_defer_hash;
            g_keep_val_mp = sel_mp;
            g_keep_val_max_mp = sel_max_mp;
            g_keep_val_mt = (int)mtype;
            g_keep_val_len = hud->path_len;
            g_keep_val_start = hud->path_start;
            g_keep_val_goal_state = goal_state;
            g_keep_val_gx = goal_x;
            g_keep_val_gy = goal_y;
        }
    } else {
        g_keep_val_gen = 0u;
    }

    if (!keep_path && fs && fs->opened && fs->scene.map &&
        sel && sel_idx >= 0 && sel_idx < REALMRUN_STACK_POOL &&
        ((!has_subset && hud->stack_has_goal[sel_idx] && g_goal_gen[sel_idx] == sel_gen) ||
         (has_subset && g_subset_plot[sel_idx].gen != 0u && g_subset_plot[sel_idx].gen == sel_gen &&
          g_subset_plot[sel_idx].mask == hud->sidebar_unit_sel_mask &&
          g_subset_plot[sel_idx].tx != UINT16_MAX && g_subset_plot[sel_idx].ty != UINT16_MAX &&
          sdl_stack_pool_has_free_slot(&g->stacks)))) {
        uint16_t goal_x = has_subset ? g_subset_plot[sel_idx].tx : hud->stack_goal_x[sel_idx];
        uint16_t goal_y = has_subset ? g_subset_plot[sel_idx].ty : hud->stack_goal_y[sel_idx];
        uint8_t mask = has_subset ? hud->sidebar_unit_sel_mask : 0u;
        realmrun_move_type mtype = sel->move_type;
        uint16_t step_mp = realmrun_stack_move_points(sel);
        uint16_t max_mp = has_subset ? sdl_selected_subset_max_mp(fs, sel, hud)
                                     : sdl_stack_max_mp(fs, sel);
        if (has_subset) {
            realmrun_move_cost_table mct;
            int slot0 = sdl_build_session_move_costs(fs, &mct);
            sdl_selected_subset_caps(fs, &mct, slot0, sel, hud, &step_mp, &mtype);
        }
        uint64_t defer_hash = sdl_stack_mask_defer_hash(fs, sel_idx, sel, mtype,
                                                       has_subset ? mask : 0xFFu);
        if (g_hover_world_epoch != g_goal_retry_epoch || sel_gen != g_goal_retry_gen ||
            defer_hash != g_goal_retry_defer_hash ||
            g->turn != g_goal_retry_turn || g->current != g_goal_retry_side ||
            (int)mtype != g_goal_retry_mt || step_mp != g_goal_retry_mp ||
            max_mp != g_goal_retry_max_mp ||
            sel->x != g_goal_retry_sx || sel->y != g_goal_retry_sy ||
            goal_x != g_goal_retry_x || goal_y != g_goal_retry_y || mask != g_goal_retry_mask ||
            (uintptr_t)fs != g_goal_retry_fs || (uintptr_t)fs->scene.map != g_goal_retry_map) {
            if (sdl_restore_saved_goal_path(fs, hud) != 1) {
                g_goal_retry_epoch = g_hover_world_epoch;
                g_goal_retry_gen = sel_gen;
                g_goal_retry_turn = g->turn;
                g_goal_retry_side = g->current;
                g_goal_retry_mt = (int)mtype;
                g_goal_retry_mp = step_mp;
                g_goal_retry_max_mp = max_mp;
                g_goal_retry_sx = sel->x;
                g_goal_retry_sy = sel->y;
                g_goal_retry_x = goal_x;
                g_goal_retry_y = goal_y;
                g_goal_retry_mask = mask;
                g_goal_retry_defer_hash = defer_hash;
                g_goal_retry_fs = (uintptr_t)fs;
                g_goal_retry_map = (uintptr_t)fs->scene.map;
            }
            keep_path = (hud->path_len >= 2);
        }
    }

    if (!fs || !fs->opened || !fs->scene.map || map_blocked ||
        gx < map_dst_x || gx >= map_dst_x + map_view_w ||
        gy < map_dst_y || gy >= map_dst_y + map_view_h) {
        if ((gx >= 530 && gx < 638 && gy >= 4 && gy < 464) ||
            (gx >= 296 && gx < 490 && gy >= 450 && gy < 480))
            hud->cursor_kind = REALMRUN_HUD_CURSOR_HAND;
        else
            hud->cursor_kind = REALMRUN_HUD_CURSOR_ARROW;
        if (!keep_path) {
            hud->path_len = 0;
            hud->path_start = 0;
            hud->path_tiers_explicit = 0u;
            g_path_is_hover = 0;
            g_path_gen = 0u;
        }
        return;
    }

    int tp = (int)(fs->view.tile_px ? fs->view.tile_px : 48u);
    int tx = ((int)fs->view.scroll_x + (gx - map_dst_x)) / tp;
    int ty = ((int)fs->view.scroll_y + (gy - map_dst_y)) / tp;
    if (tx < 0 || ty < 0 ||
        tx >= (int)fs->scene.map->width || ty >= (int)fs->scene.map->height) {
        hud->cursor_kind = REALMRUN_HUD_CURSOR_ARROW;
        if (!keep_path) {
            hud->path_len = 0;
            hud->path_start = 0;
            hud->path_tiers_explicit = 0u;
            g_path_is_hover = 0;
            g_path_gen = 0u;
        }
        return;
    }

    int has_friendly_stack = 0;
    int has_enemy_stack = 0;
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        const realmrun_stack *s = &g->stacks.stacks[i];
        if (!s->used || s->count <= 0) continue;
        if ((int)s->x == tx && (int)s->y == ty) {
            int allied = sdl_is_allied_target(fs, cur_side, s->side);
            if (s->side == cur_side) {
                has_friendly_stack = 1;
            } else if (!allied && realmrun_game_stack_visible_to(g, s, cur_side, 0)) {
                has_enemy_stack = 1;
            }
        }
    }

    int has_friendly_city = 0;
    int has_enemy_city = 0;
    int hostile_city_has_vis_garrison = 0;
    int tile_vis = (!g->fog.cells || realmrun_fog_visible(&g->fog, cur_side,
                                                        (unsigned)tx, (unsigned)ty));
    int tile_explored = !g || !g->fog.bits || realmrun_fog_explored(&g->fog, cur_side, (unsigned)tx, (unsigned)ty);
    if (tile_vis || tile_explored) {
        for (int ci = 0; ci < (int)g->cities.count; ci++) {
            const realmrun_city *c = &g->cities.cities[ci];
            if (tx >= (int)c->x && tx <= (int)c->x + 1 &&
                ty >= (int)c->y && ty <= (int)c->y + 1) {
                if (tile_vis) {
                    if (c->razed) continue;
                    if (c->side == cur_side) has_friendly_city = 1;
                    else if (!sdl_is_allied_target(fs, cur_side, c->side)) {
                        has_enemy_city = 1;
                        hostile_city_has_vis_garrison =
                            sdl_city_has_visible_hostile_stack(fs, cur_side, c);
                    }
                } else if (sdl_city_has_visible_hostile_stack(fs, cur_side, c) &&
                           !c->razed && c->side != cur_side &&
                           !sdl_is_allied_target(fs, cur_side, c->side)) {
                    /* Only fires when a hostile stack in this 2x2 city is currently visible, which implies part of the city is already in live sight (never leaking unseen city changes). */
                    has_enemy_city = 1;
                    hostile_city_has_vis_garrison = 1;
                }
                break;
            }
        }
    }

    if (!has_friendly_stack && sdl_tile_has_visible_ally(fs, cur_side, (unsigned)tx, (unsigned)ty)) {
        if (!keep_path) {
            hud->path_len = 0;
            hud->path_start = 0;
            hud->path_tiers_explicit = 0u;
            g_path_is_hover = 0;
            g_path_gen = 0u;
        }
        hud->cursor_kind = REALMRUN_HUD_CURSOR_STOP;
        return;
    }

    if (!sel) {
        if (!keep_path) {
            hud->path_len = 0;
            hud->path_start = 0;
            hud->path_tiers_explicit = 0u;
            g_path_is_hover = 0;
            g_path_gen = 0u;
        }
        if (has_friendly_stack ||
            (tile_vis && realmrun_frontend_has_ground_item_at(fs, (unsigned)tx, (unsigned)ty)))
            hud->cursor_kind = REALMRUN_HUD_CURSOR_HAND;
        else if (has_friendly_city)
            hud->cursor_kind = REALMRUN_HUD_CURSOR_ANVIL;
        else if (has_enemy_stack || has_enemy_city)
            hud->cursor_kind = REALMRUN_HUD_CURSOR_SWORD;
        else
            hud->cursor_kind = REALMRUN_HUD_CURSOR_ARROW;
        return;
    }

    if ((int)sel->x == tx && (int)sel->y == ty) {
        if (!keep_path) {
            hud->path_len = 0;
            hud->path_start = 0;
            hud->path_tiers_explicit = 0u;
            g_path_is_hover = 0;
            g_path_gen = 0u;
        }
        if (realmrun_ruin_search_preview(&fs->ruin_search, fs->scn, g,
                                         cur_side, sel_idx) == REALMRUN_RUIN_SEARCH_OK)
            hud->cursor_kind = REALMRUN_HUD_CURSOR_MAGNIFY;
        else if (has_friendly_city)
            hud->cursor_kind = REALMRUN_HUD_CURSOR_ANVIL;
        else
            hud->cursor_kind = REALMRUN_HUD_CURSOR_HAND;
        return;
    }

    if (has_friendly_stack && !has_enemy_stack) {
        if (!keep_path) {
            hud->path_len = 0;
            hud->path_start = 0;
            hud->path_tiers_explicit = 0u;
            g_path_is_hover = 0;
            g_path_gen = 0u;
        }
        hud->cursor_kind = REALMRUN_HUD_CURSOR_HAND;
        return;
    }

    realmrun_move_cost_table mct;
    int slot0 = sdl_build_session_move_costs(fs, &mct);
    realmrun_point path[REALMRUN_HUD_PATH_CAP];
    size_t path_len = 0;
    uint32_t total_cost = 0;
    uint16_t step_mp;
    realmrun_move_type mtype;
    sdl_selected_subset_caps(fs, &mct, slot0, sel, hud, &step_mp, &mtype);
    uint16_t max_mp = sdl_selected_subset_max_mp(fs, sel, hud);
    unsigned defer_mask = has_subset ? hud->sidebar_unit_sel_mask : 0xFFu;
    int defer_active = sdl_stack_mask_has_any_defer(fs, sel_idx, sel, mtype, defer_mask);
    uint64_t hover_defer_hash = sdl_stack_mask_defer_hash(fs, sel_idx, sel, mtype, defer_mask);
    int subset_pool_full = has_subset && !sdl_stack_pool_has_free_slot(&g->stacks);
    int hover_flags = (tile_vis ? 1 : 0) | (has_enemy_stack ? 2 : 0) |
                      (has_enemy_city ? 4 : 0) | (hostile_city_has_vis_garrison ? 8 : 0) |
                      (defer_active ? 16 : 0) | (subset_pool_full ? 32 : 0) |
                      ((sdl_selected_subset_naval_kind(sel, hud) == 0) ? 64 : 0);
    if (g_hover_tx == tx && g_hover_ty == ty && g_hover_turn == g->turn &&
        g_hover_side == cur_side && g_hover_gen == sel_gen &&
        g_hover_sx == sel->x && g_hover_sy == sel->y && g_hover_mp == step_mp &&
        g_hover_max_mp == max_mp &&
        g_hover_mt == (int)mtype && g_hover_keep == keep_path &&
        g_hover_flags == hover_flags && g_hover_epoch == g_hover_world_epoch &&
        g_hover_mask == (uint8_t)defer_mask &&
        g_hover_defer_hash == hover_defer_hash &&
        g_hover_fs == (uintptr_t)fs && g_hover_map == (uintptr_t)fs->scene.map &&
        (keep_path || (g_path_is_hover && hud->path_len >= 2) ||
         (g_hover_cursor == REALMRUN_HUD_CURSOR_STOP && hud->path_len == 0))) {
        hud->cursor_kind = g_hover_cursor;
        g_hover_scroll_x = (int)fs->view.scroll_x;
        g_hover_scroll_y = (int)fs->view.scroll_y;
        g_hover_tile_px = (int)(fs->view.tile_px ? fs->view.tile_px : 48u);
        return;
    }
    if (!keep_path) {
        hud->path_len = 0;
        hud->path_start = 0;
        hud->path_tiers_explicit = 0u;
        g_path_is_hover = 0;
        g_path_gen = 0u;
    }
    unsigned eff_tx = (unsigned)tx, eff_ty = (unsigned)ty;
    realmrun_err pe;
    int subset_retry_failed = 0;
    if (subset_pool_full || (has_subset && step_mp == 0u && !(defer_active && max_mp > 0u))) {
        pe = REALMRUN_E_NOT_FOUND;
        path_len = 0;
    } else {
        if (step_mp > max_mp)
            g_path_turn_budget = step_mp;
        pe = sdl_path_find_for_order(
              fs, &mct, slot0, sel->side, mtype, max_mp,
              (unsigned)sel->x, (unsigned)sel->y,
              (unsigned)tx, (unsigned)ty, &eff_tx, &eff_ty,
              path, REALMRUN_HUD_PATH_CAP, &path_len, &total_cost);
        g_path_turn_budget = 0u;
    }

    if (has_subset && pe == REALMRUN_OK && path_len >= 2) {
        int s1_unexp = fs->hidden_map && g->fog.bits &&
            !realmrun_fog_explored(&g->fog, cur_side, path[1].x, path[1].y);
        int s1_deferred = sdl_stack_mask_tile_deferred(fs, sel_idx, sel, mtype,
            defer_mask, path[1].x, path[1].y);
        int s1_substituted = path[1].x != (uint16_t)tx || path[1].y != (uint16_t)ty;
        int s1_hostile = path_len == 2 &&
            (sdl_tile_has_visible_hostile_stack(fs, cur_side, path[1].x, path[1].y) ||
             sdl_city_has_adj_visible_hostile_stack(fs, cur_side, sel->x, sel->y,
                                                    path[1].x, path[1].y,
                                                    s1_substituted ? tx : -1,
                                                    s1_substituted ? ty : -1));
        uint16_t s1_cost = s1_unexp ? sdl_fog_safe_unk_cost(fs->scene.map, &mct, slot0, mtype)
                                   : sdl_stack_tile_cost(fs, &mct, slot0, mtype, path[1].x, path[1].y);
        uint16_t s1_eff = s1_cost == 0u ? 1u : s1_cost;
        if (s1_deferred ? (s1_cost == REALMRUN_COST_IMPASSABLE || s1_eff > max_mp)
                        : (step_mp == 0u ||
                           (!s1_hostile && (s1_cost == REALMRUN_COST_IMPASSABLE ||
                                            s1_eff > step_mp)))) {
            realmrun_err retry_err = REALMRUN_E_NOT_FOUND;
            if ((!s1_deferred && step_mp > 0u) || (defer_active && max_mp > 0u)) {
                retry_err = sdl_path_find_subset_affordable_start(
                    fs, &mct, slot0, sel->side, mtype, step_mp, max_mp, sel_idx, sel, defer_mask, 0,
                    (unsigned)sel->x, (unsigned)sel->y,
                    (unsigned)tx, (unsigned)ty, has_enemy_stack,
                    path, REALMRUN_HUD_PATH_CAP, &path_len, &total_cost);
            }
            if (retry_err == REALMRUN_OK) {
                eff_tx = path[path_len - 1].x;
                eff_ty = path[path_len - 1].y;
            } else {
                pe = retry_err;
                path_len = 0;
                subset_retry_failed = 1;
            }
        } else if (step_mp > 0u &&
                   sdl_path_first_turn1_deferred_step(fs, &mct, slot0, mtype, step_mp, max_mp,
                       sel_idx, sel, defer_mask, path, path_len, NULL, NULL) > 0) {
            realmrun_point detour[REALMRUN_HUD_PATH_CAP];
            uint32_t retry_cost = 0;
            size_t retry_len = 0;
            realmrun_err retry_err = sdl_path_find_subset_affordable_start(
                fs, &mct, slot0, sel->side, mtype, step_mp, max_mp, sel_idx, sel, defer_mask, 1,
                (unsigned)sel->x, (unsigned)sel->y,
                (unsigned)tx, (unsigned)ty, has_enemy_stack,
                detour, REALMRUN_HUD_PATH_CAP, &retry_len, &retry_cost);
            int target_hostile = sdl_tile_has_visible_hostile_stack(
                fs, sel->side, (unsigned)tx, (unsigned)ty);
            int detour_pref = target_hostile && retry_err == REALMRUN_OK && retry_len >= 2 &&
                (detour[retry_len - 1].x != (uint16_t)tx ||
                 detour[retry_len - 1].y != (uint16_t)ty);
            int path_pref = target_hostile && path_len >= 2 &&
                (path[path_len - 1].x != (uint16_t)tx ||
                 path[path_len - 1].y != (uint16_t)ty);
            if (retry_err == REALMRUN_E_NOMEM) {
                pe = REALMRUN_E_NOMEM;
                path_len = 0;
            } else if (retry_err == REALMRUN_OK && retry_len >= 2 &&
                sdl_path_turn_clock_cost(fs, &mct, slot0, mtype,
                    step_mp, max_mp, sel_idx, sel, defer_mask,
                    detour, retry_len,
                    detour_pref ? (int)tx : -1, detour_pref ? (int)ty : -1) <
                sdl_path_turn_clock_cost(fs, &mct, slot0, mtype,
                    step_mp, max_mp, sel_idx, sel, defer_mask,
                    path, path_len,
                    path_pref ? (int)tx : -1, path_pref ? (int)ty : -1)) {
                memcpy(path, detour, retry_len * sizeof(path[0]));
                total_cost = retry_cost;
                path_len = retry_len;
                eff_tx = path[path_len - 1].x;
                eff_ty = path[path_len - 1].y;
            }
        }
    } else if (!has_subset && pe == REALMRUN_OK && path_len >= 2 && step_mp > 0u &&
               sdl_path_first_turn1_deferred_step(fs, &mct, slot0, mtype, step_mp, max_mp,
                   sel_idx, sel, 0xFFu, path, path_len, NULL, NULL) > 0) {
        realmrun_point detour[REALMRUN_HUD_PATH_CAP];
        uint32_t retry_cost = 0;
        size_t retry_len = 0;
        realmrun_err retry_err = sdl_path_find_subset_affordable_start(
            fs, &mct, slot0, sel->side, mtype, step_mp, max_mp, sel_idx, sel, 0xFFu, 1,
            (unsigned)sel->x, (unsigned)sel->y,
            (unsigned)tx, (unsigned)ty, has_enemy_stack,
            detour, REALMRUN_HUD_PATH_CAP, &retry_len, &retry_cost);
        int target_hostile = sdl_tile_has_visible_hostile_stack(
            fs, sel->side, (unsigned)tx, (unsigned)ty);
        int detour_pref = target_hostile && retry_err == REALMRUN_OK && retry_len >= 2 &&
            (detour[retry_len - 1].x != (uint16_t)tx ||
             detour[retry_len - 1].y != (uint16_t)ty);
        int path_pref = target_hostile && path_len >= 2 &&
            (path[path_len - 1].x != (uint16_t)tx ||
             path[path_len - 1].y != (uint16_t)ty);
        if (retry_err == REALMRUN_E_NOMEM) {
            pe = REALMRUN_E_NOMEM;
            path_len = 0;
        } else if (retry_err == REALMRUN_OK && retry_len >= 2 &&
            sdl_path_turn_clock_cost(fs, &mct, slot0, mtype,
                step_mp, max_mp, sel_idx, sel, 0xFFu,
                detour, retry_len,
                detour_pref ? (int)tx : -1, detour_pref ? (int)ty : -1) <
            sdl_path_turn_clock_cost(fs, &mct, slot0, mtype,
                step_mp, max_mp, sel_idx, sel, 0xFFu,
                path, path_len,
                path_pref ? (int)tx : -1, path_pref ? (int)ty : -1)) {
            memcpy(path, detour, retry_len * sizeof(path[0]));
            total_cost = retry_cost;
            path_len = retry_len;
            eff_tx = path[path_len - 1].x;
            eff_ty = path[path_len - 1].y;
        }
    }

    if (pe == REALMRUN_OK && path_len >= 2) {
        int substituted = (eff_tx != (unsigned)tx || eff_ty != (unsigned)ty) &&
            sdl_tile_has_visible_hostile_stack(fs, cur_side, (unsigned)tx, (unsigned)ty);
        int hover_defer = sdl_stack_mask_tile_deferred(fs, sel_idx, sel, mtype,
            defer_mask, path[1].x, path[1].y);
        if (!keep_path) {
            g_hover_tx = tx;
            g_hover_ty = ty;
            g_path_is_hover = 1;
            sdl_populate_hud_path_ex(fs, hud, path, path_len, 1, hover_defer,
                                     substituted ? tx : -1, substituted ? ty : -1);
            g_path_is_hover = (hud->path_len > 0);
        }
        int can_capture_city = (mtype != REALMRUN_MOVE_NAVAL ||
                                sdl_selected_subset_naval_kind(sel, hud) == 0);
        if (has_enemy_stack || (has_enemy_city && (hostile_city_has_vis_garrison || can_capture_city))) {
            int can_start = 0;
            if (!hover_defer && path_len > 2) {
                uint16_t s1;
                if (fs->hidden_map && g->fog.bits &&
                    !realmrun_fog_explored(&g->fog, cur_side, path[1].x, path[1].y)) {
                    s1 = sdl_fog_safe_unk_cost(fs->scene.map, &mct, slot0, mtype);
                } else {
                    s1 = sdl_stack_tile_cost(fs, &mct, slot0, mtype,
                                             path[1].x, path[1].y);
                    if (s1 == 0u) s1 = 1u;
                }
                can_start = (s1 != REALMRUN_COST_IMPASSABLE && step_mp >= s1);
            }
            int direct_stack_target = (has_enemy_stack && !substituted) ||
                sdl_city_has_adj_visible_hostile_stack(fs, cur_side, sel->x, sel->y, eff_tx, eff_ty,
                                                       substituted ? tx : -1, substituted ? ty : -1);
            hud->cursor_kind = (!hover_defer && step_mp > 0u &&
                ((path_len > 2 && can_start) ||
                 (path_len == 2 && (direct_stack_target || total_cost <= step_mp))))
                ? REALMRUN_HUD_CURSOR_SWORD : REALMRUN_HUD_CURSOR_STOP;
        } else if (mtype == REALMRUN_MOVE_FLYING)
            hud->cursor_kind = REALMRUN_HUD_CURSOR_WINGS;
        else
            hud->cursor_kind = REALMRUN_HUD_CURSOR_BOOTS;
    } else {
        int dx = tx - (int)sel->x, dy = ty - (int)sel->y;
        if (!subset_pool_full && !subset_retry_failed && pe != REALMRUN_E_NOMEM && step_mp > 0u &&
            dx >= -1 && dx <= 1 && dy >= -1 && dy <= 1 && (dx || dy) &&
            sdl_tile_has_visible_hostile_stack(fs, cur_side, (unsigned)tx, (unsigned)ty) &&
            !sdl_tile_has_visible_ally(fs, cur_side, (unsigned)tx, (unsigned)ty)) {
            hud->cursor_kind = REALMRUN_HUD_CURSOR_SWORD;
            if (!keep_path) {
                path[0] = (realmrun_point){sel->x, sel->y};
                path[1] = (realmrun_point){(uint16_t)tx, (uint16_t)ty};
                sdl_populate_hud_path(fs, hud, path, 2, 1);
                g_path_is_hover = (hud->path_len > 0);
            }
        } else {
            hud->cursor_kind = REALMRUN_HUD_CURSOR_STOP;
        }
    }
    if (pe != REALMRUN_E_NOMEM) {
        g_hover_tx = tx;
        g_hover_ty = ty;
        g_hover_turn = g->turn;
        g_hover_side = cur_side;
        g_hover_gen = sel_gen;
        g_hover_sx = sel->x;
        g_hover_sy = sel->y;
        g_hover_mp = step_mp;
        g_hover_max_mp = max_mp;
        g_hover_mt = (int)mtype;
        g_hover_keep = keep_path;
        g_hover_epoch = g_hover_world_epoch;
        g_hover_fs = (uintptr_t)fs;
        g_hover_map = (uintptr_t)fs->scene.map;
        g_hover_flags = hover_flags;
        g_hover_scroll_x = (int)fs->view.scroll_x;
        g_hover_scroll_y = (int)fs->view.scroll_y;
        g_hover_tile_px = (int)(fs->view.tile_px ? fs->view.tile_px : 48u);
        g_hover_mask = (uint8_t)defer_mask;
        g_hover_defer_hash = hover_defer_hash;
        g_hover_cursor = hud->cursor_kind;
    } else {
        g_hover_tx = -1;
    }
}

static void sdl_cancel_march(const realmrun_frontend_session *fs,
                             realmrun_hud_view_model *hud, realmrun_redraw *rd)
{
    if (!g_march.active) return;
    int midx = g_march.stack_idx;
    uint64_t mgen = g_march.stack_gen;
    int was_preview = g_march.preview_pending;
    sdl_reset_march();
    if (was_preview && hud) {
        if (fs) {
            sdl_restore_saved_goal_path(fs, hud);
        } else {
            hud->path_len = 0;
            hud->path_start = 0;
            hud->path_tiers_explicit = 0u;
            g_path_is_hover = 0;
            g_path_gen = 0u;
        }
    }
    if (hud && fs && fs->opened && midx >= 0 && midx < REALMRUN_STACK_POOL &&
        fs->session.game.stacks.slot_gen[midx] == mgen)
        hud->stack_anim[midx] = 3u;
    if (rd)
        realmrun_redraw_mark_all(rd);
}

static void sdl_move_selected_stack_to_ex(sdl_surface *surf,
                                         realmrun_frontend_session *fs,
                                         realmrun_hud_view_model *hud,
                                         realmrun_redraw *rd,
                                         int map_dst_x, int map_dst_y,
                                         int tx, int ty, int max_steps, int preview_first,
                                         int forced_hostile, int forced_dest_visible,
                                         int steps_budget, const realmrun_point *cached_path,
                                         size_t cached_pos, size_t cached_len, int initial_replans,
                                         uint64_t cached_world_epoch, uint64_t cached_defer_hash)
{
    sdl_compact_defers(fs);
    if (!fs || !fs->opened || !hud || !rd || !fs->scene.map)
        return;
    int prev_path_len = hud->path_len;
    int prev_path_start = hud->path_start;
    uint8_t prev_path_tiers = hud->path_tiers_explicit;
    int prev_path_is_hover = g_path_is_hover;
    uint64_t prev_path_gen = g_path_gen;
    int prev_path_next_turn = g_path_next_turn;
    int prev_path_next_turn_side = g_path_next_turn_side;
    int prev_path_built_turn = g_path_built_turn;
    uint64_t prev_path_built_defer_hash = g_path_built_defer_hash;
    uint16_t prev_path_x[REALMRUN_HUD_PATH_CAP], prev_path_y[REALMRUN_HUD_PATH_CAP];
    uint8_t prev_path_grey[REALMRUN_HUD_PATH_CAP];
    if (prev_path_len > 0) {
        memcpy(prev_path_x, hud->path_x, (size_t)prev_path_len * sizeof(prev_path_x[0]));
        memcpy(prev_path_y, hud->path_y, (size_t)prev_path_len * sizeof(prev_path_y[0]));
        memcpy(prev_path_grey, hud->path_grey, (size_t)prev_path_len * sizeof(prev_path_grey[0]));
    }

    int idx = hud->selected_stack_index;
    if (idx < 0 || idx >= REALMRUN_STACK_POOL)
        return;
    sdl_subset_plot prev_subset_plot = g_subset_plot[idx];
    uint64_t prev_full_touch_gen = g_full_touch_gen;
    realmrun_stack_pool *st = &fs->session.game.stacks;
    int cur_side = fs->session.game.current;
    const realmrun_stack *sel = realmrun_stack_at_const(st, idx);
    if (!sel || !sel->used || sel->side != cur_side || sel->count <= 0)
        return;
    if (tx < 0 || ty < 0 ||
        tx >= (int)fs->scene.map->width || ty >= (int)fs->scene.map->height)
        return;
    if (sdl_tile_has_visible_ally(fs, cur_side, (unsigned)tx, (unsigned)ty)) {
        sdl_block_allied_step(surf, rd);
        return;
    }
    if ((int)sel->x == tx && (int)sel->y == ty)
        return;

    realmrun_move_cost_table mct;
    int slot0 = sdl_build_session_move_costs(fs, &mct);
    realmrun_point planned_path[REALMRUN_HUD_PATH_CAP];
    const realmrun_point *path = planned_path;
    size_t path_len = 0;
    int used_cached_path = 0;
    uint32_t total_cost = 0;
    int has_subset = sdl_has_selected_subset(sel, hud);
    uint16_t sub_mp = 0u;
    realmrun_move_type mtype;
    sdl_selected_subset_caps(fs, &mct, slot0, sel, hud, &sub_mp, &mtype);
    uint16_t max_mp = sdl_selected_subset_max_mp(fs, sel, hud);
    int retrying_same_goal = !has_subset && hud->stack_has_goal[idx] &&
                             g_goal_gen[idx] == st->slot_gen[idx] &&
                             (int)hud->stack_goal_x[idx] == tx && (int)hud->stack_goal_y[idx] == ty;
    int cur_dest_visible = (!fs->session.game.fog.cells ||
        realmrun_fog_visible(&fs->session.game.fog, cur_side, (unsigned)tx, (unsigned)ty));
    int initial_dest_visible = (forced_dest_visible >= 0) ? forced_dest_visible : cur_dest_visible;
    int visible_hostile = sdl_tile_has_visible_hostile_stack(fs, cur_side, (unsigned)tx, (unsigned)ty);
    int confirming_subset_hostile = has_subset && g_subset_plot[idx].gen != 0u &&
        g_subset_plot[idx].gen == st->slot_gen[idx] &&
        g_subset_plot[idx].mask == hud->sidebar_unit_sel_mask &&
        g_subset_plot[idx].hostile != 0u &&
        (int)g_subset_plot[idx].tx == tx && (int)g_subset_plot[idx].ty == ty;
    /* Intentional 1998 tile-based assault order: targets whatever visible hostile
     * defends the destination tile on arrival, cancelling only when the visible tile is empty. */
    int ordered_hostile = (forced_hostile >= 0) ? forced_hostile :
        ((retrying_same_goal && g_goal_was_hostile[idx] != 0u) ||
         confirming_subset_hostile || visible_hostile);
    /* Intentional parity with synchronous (max_steps == 0) marches and 1998 Warlords III:
     * revealing a defender at a previously fogged destination continues into the tile, whereas
     * a destination that was already visible and empty when ordered stops if a hostile appears. */
    if (forced_hostile == 0 && initial_dest_visible && visible_hostile) {
        if (g_march.active)
            return;
        int matching_subset_plot = has_subset && g_subset_plot[idx].gen != 0u &&
            g_subset_plot[idx].gen == st->slot_gen[idx] &&
            g_subset_plot[idx].mask == hud->sidebar_unit_sel_mask &&
            (int)g_subset_plot[idx].tx == tx && (int)g_subset_plot[idx].ty == ty;
        if (matching_subset_plot)
            sdl_clear_subset_plot(idx);
        if (retrying_same_goal) {
            g_full_touch_gen = 0u;
            hud->stack_has_goal[idx] = 0u;
            g_goal_gen[idx] = 0u;
            g_goal_was_hostile[idx] = 0u;
        }
        if (retrying_same_goal || matching_subset_plot) {
            hud->path_len = 0;
            hud->path_start = 0;
            hud->path_tiers_explicit = 0u;
            g_path_is_hover = 0;
            g_path_gen = 0u;
        } else {
            sdl_restore_saved_goal_path(fs, hud);
        }
        g_hover_world_epoch++;
        realmrun_redraw_mark_all(rd);
        return;
    }
    /* Intentional invisibility-safe contract: on a visible tile with no visible enemy, a departed defender and an undetected invisible defender are indistinguishable to the player;
       breaking target lock avoids both leaking invisibility and wasting MP marching toward an empty tile. */
    if ((forced_hostile == 1 ||
         (forced_hostile < 0 && ((retrying_same_goal && g_goal_was_hostile[idx]) ||
                                 confirming_subset_hostile))) &&
        !visible_hostile &&
        (!fs->session.game.fog.cells ||
         realmrun_fog_visible(&fs->session.game.fog, cur_side, (unsigned)tx, (unsigned)ty))) {
        if (g_march.active)
            return;
        if (confirming_subset_hostile)
            sdl_clear_subset_plot(idx);
        if (retrying_same_goal) {
            g_full_touch_gen = 0u;
            hud->stack_has_goal[idx] = 0u;
            g_goal_gen[idx] = 0u;
            g_goal_was_hostile[idx] = 0u;
            hud->path_len = 0;
            hud->path_start = 0;
            hud->path_tiers_explicit = 0u;
            g_path_is_hover = 0;
            g_path_gen = 0u;
        } else {
            sdl_restore_saved_goal_path(fs, hud);
        }
        g_hover_world_epoch++;
        realmrun_redraw_mark_all(rd);
        return;
    }

    unsigned defer_mask = has_subset ? hud->sidebar_unit_sel_mask : 0xFFu;
    int defer_active = sdl_stack_mask_has_any_defer(fs, idx, sel, mtype, defer_mask);
    if ((g_march.active || forced_hostile >= 0) && has_subset && !sdl_stack_pool_has_free_slot(st)) {
        snprintf(g_ui_banner, sizeof(g_ui_banner), "STACK POOL FULL - CANNOT SPLIT");
        g_ui_banner_until = SDL_GetTicks() + 2500u;
        realmrun_redraw_mark_all(rd);
        return;
    }
    if (has_subset && sub_mp == 0u && !(defer_active && max_mp > 0u)) {
        snprintf(g_ui_banner, sizeof(g_ui_banner), "SELECTED UNITS HAVE NO MP");
        g_ui_banner_until = SDL_GetTicks() + 2500u;
        realmrun_redraw_mark_all(rd);
        if (g_march.active || forced_hostile >= 0)
            return;
        sdl_clear_subset_plot(idx);
        hud->path_len = 0;
        hud->path_start = 0;
        hud->path_tiers_explicit = 0u;
        g_path_is_hover = 0;
        g_path_gen = 0u;
        return;
    }

    if (cached_path && cached_len >= 2 && cached_len <= REALMRUN_HUD_PATH_CAP &&
        cached_world_epoch != 0u && cached_world_epoch == g_hover_world_epoch &&
        cached_defer_hash == sdl_stack_mask_defer_hash(fs, idx, sel, mtype, defer_mask) &&
        cached_path[0].x == sel->x && cached_path[0].y == sel->y) {
        int cache_ok = 1;
        unsigned sight = realmrun_game_stack_sight(&fs->session.game, sel);
        size_t check_end = 1u + (size_t)(sight > 0u ? sight : 2u);
        if (check_end > cached_len) check_end = cached_len;
        for (size_t k = 1; k < check_end; k++) {
            unsigned px = cached_path[k - 1].x, py = cached_path[k - 1].y;
            unsigned x = cached_path[k].x, y = cached_path[k].y;
            if (x >= fs->scene.map->width || y >= fs->scene.map->height ||
                abs((int)x - (int)px) > 1 || abs((int)y - (int)py) > 1 ||
                (x == px && y == py) ||
                sdl_tile_has_visible_ally(fs, cur_side, x, y)) {
                cache_ok = 0;
                break;
            }
            if (sdl_stack_mask_tile_deferred(fs, idx, sel, mtype, defer_mask, x, y)) { cache_ok = 0; break; }

            int explored = !fs->hidden_map || !fs->session.game.fog.bits ||
                realmrun_fog_explored(&fs->session.game.fog, cur_side, x, y);
            if (k + 1 < cached_len &&
                (sdl_tile_has_visible_hostile_stack(fs, cur_side, x, y) ||
                 (explored && sdl_tile_in_visible_guarded_city(fs, cur_side, x, y)))) {
                cache_ok = 0;
                break;
            }

            if (explored) {
                uint16_t tc = sdl_stack_tile_cost(fs, &mct, slot0, mtype, x, y);
                uint16_t eff_tc = tc == 0u ? 1u : tc;
                uint16_t cap_mp = (k == 1) ? sub_mp : max_mp;
                if ((tc == REALMRUN_COST_IMPASSABLE || eff_tc > cap_mp) &&
                    !(k + 1 == cached_len &&
                      (k > 1 || sub_mp >= 1u) &&
                      (sdl_tile_has_visible_hostile_stack(fs, cur_side, x, y) ||
                       sdl_city_has_adj_visible_hostile_stack(
                           fs, cur_side, px, py, x, y,
                           (x != (unsigned)tx || y != (unsigned)ty) ? tx : -1,
                           (x != (unsigned)tx || y != (unsigned)ty) ? ty : -1)))) {
                    cache_ok = 0;
                    break;
                }
            } else if (k == 1) {
                uint16_t ucost = sdl_fog_safe_unk_cost(fs->scene.map, &mct, slot0, mtype);
                uint16_t ueff = ucost == 0u ? 1u : ucost;
                if (ucost == REALMRUN_COST_IMPASSABLE || ueff > sub_mp) {
                    cache_ok = 0;
                    break;
                }
            }
        }
        if (cache_ok) {
            path = cached_path;
            path_len = cached_len;
            used_cached_path = 1;
            goto have_march_path;
        }
    }

    if (sub_mp > max_mp)
        g_path_turn_budget = sub_mp;
    realmrun_err pe = sdl_path_find_for_order(
              fs, &mct, slot0, sel->side, mtype, max_mp,
              (unsigned)sel->x, (unsigned)sel->y,
              (unsigned)tx, (unsigned)ty, NULL, NULL,
              planned_path, REALMRUN_HUD_PATH_CAP, &path_len, &total_cost);
    g_path_turn_budget = 0u;
    if (pe == REALMRUN_E_NOMEM) {
        /* Intentional atomic OOM contract: leave any existing valid order intact and notify the user. */
        snprintf(g_ui_banner, sizeof(g_ui_banner), "OUT OF MEMORY - ORDER UNCHANGED");
        g_ui_banner_until = SDL_GetTicks() + 2500u;
        realmrun_redraw_mark_all(rd);
        return;
    }

    if (pe == REALMRUN_OK && path_len >= 2 && ordered_hostile &&
        (path[path_len - 1].x != (uint16_t)tx || path[path_len - 1].y != (uint16_t)ty) &&
        !sdl_tile_has_visible_hostile_stack(fs, cur_side, (unsigned)tx, (unsigned)ty)) {
        pe = REALMRUN_E_NOT_FOUND;
        path_len = 0;
    }

    if (pe != REALMRUN_OK || path_len < 2) {
        int dx = tx - (int)sel->x, dy = ty - (int)sel->y;
        if (pe != REALMRUN_E_NOMEM &&
            dx >= -1 && dx <= 1 && dy >= -1 && dy <= 1 && (dx || dy) &&
            sub_mp > 0u &&
            !sdl_tile_has_visible_ally(fs, cur_side, (unsigned)tx, (unsigned)ty) &&
            sdl_tile_has_visible_hostile_stack(fs, cur_side, (unsigned)tx, (unsigned)ty)) {
            if (preview_first && surf && surf->fb) {
                planned_path[0] = (realmrun_point){sel->x, sel->y};
                planned_path[1] = (realmrun_point){(uint16_t)tx, (uint16_t)ty};
                path = planned_path; path_len = 2;
                goto have_march_path;
            }
            int split_orig_sel = idx;
            uint64_t split_orig_gen = st->slot_gen[split_orig_sel];
            realmrun_stack split_orig_stack = *sel;
            uint8_t split_orig_mask = hud->sidebar_unit_sel_mask;
            int did_split = 0;
            int split_idx = -1;
            int split_count = 0;
            uint16_t split_mp = 0u;
            uint64_t split_new_gen = 0u;
            uint64_t split_epoch = 0u;
            if (has_subset) {
                int ni = sdl_maybe_split_selected_subset(fs, hud);
                if (ni < 0) {
                    sdl_clear_subset_plot(idx);
                    hud->path_len = 0;
                    hud->path_start = 0;
                    hud->path_tiers_explicit = 0u;
                    g_path_is_hover = 0;
                    g_path_gen = 0u;
                    snprintf(g_ui_banner, sizeof(g_ui_banner), "STACK POOL FULL - CANNOT SPLIT");
                    g_ui_banner_until = SDL_GetTicks() + 2500u;
                    realmrun_redraw_mark_all(rd);
                    return;
                }
                split_idx = ni;
                split_new_gen = st->slot_gen[split_idx];
                did_split = 1;
                split_epoch = g_hover_world_epoch;
                idx = ni;
                sel = realmrun_stack_at_const(st, idx);
                split_count = sel->count;
                split_mp = realmrun_stack_move_points(sel);
                has_subset = 0;
            }
            /* Unreachable when preview_first != 0 (handled via have_march_path above); executes only for zero-delay/headless orders or after preview presentation. */
            int adj_res = sdl_step_selected_stack(surf, fs, hud, rd, dx, dy);
            if (did_split && adj_res <= 0) {
                int restore_path = adj_res < 0 ||
                    (g_hover_world_epoch == split_epoch &&
                     realmrun_stack_move_points(&st->stacks[split_idx]) == split_mp);
                if (sdl_rollback_subset_split(fs, hud, rd, split_orig_sel, split_orig_gen,
                                              &split_orig_stack, split_orig_mask,
                                              split_idx, split_new_gen, split_count)) {
                    if (restore_path) {
                        g_subset_plot[split_orig_sel] = prev_subset_plot;
                        hud->path_len = prev_path_len;
                        hud->path_start = prev_path_start;
                        hud->path_tiers_explicit = prev_path_tiers;
                        if (prev_path_len > 0) {
                            memcpy(hud->path_x, prev_path_x, (size_t)prev_path_len * sizeof(prev_path_x[0]));
                            memcpy(hud->path_y, prev_path_y, (size_t)prev_path_len * sizeof(prev_path_y[0]));
                            memcpy(hud->path_grey, prev_path_grey, (size_t)prev_path_len * sizeof(prev_path_grey[0]));
                        }
                        g_path_is_hover = prev_path_is_hover;
                        g_path_gen = prev_path_gen;
                        g_path_next_turn = prev_path_next_turn;
                        g_path_next_turn_side = prev_path_next_turn_side;
                        g_path_built_turn = prev_path_built_turn;
                        g_path_built_defer_hash = prev_path_built_defer_hash;
                    } else {
                        hud->path_len = 0;
                        hud->path_start = 0;
                        hud->path_tiers_explicit = 0u;
                        g_path_is_hover = 0;
                        g_path_gen = 0u;
                        sdl_clear_subset_plot(split_orig_sel);
                    }
                    return;
                }
            }
            if (adj_res < 0)
                return;
            if (adj_res > 0)
                sdl_reset_march();
            else if (g_march.active)
                return;
            g_full_touch_gen = 0u;
            if (hud->selected_stack_index != idx) {
                sdl_restore_saved_goal_path(fs, hud);
            } else {
                hud->stack_has_goal[idx] = 0u;
                g_goal_gen[idx] = 0u;
                g_goal_was_hostile[idx] = 0u;
                hud->path_len = 0;
                hud->path_start = 0;
                hud->path_tiers_explicit = 0u;
                g_path_is_hover = 0;
                g_path_gen = 0u;
                g_hover_world_epoch++;
            }
            return;
        }
        if (g_march.active)
            sdl_reset_march();
        if (has_subset && (forced_hostile < 0 || confirming_subset_hostile))
            sdl_clear_subset_plot(idx);
        /* Match retrying_same_goal: sdl_restore_saved_goal_path preserves temporarily blocked
         * goals so they can resume once obstacles clear, and cancels goals whose destination
         * tile itself is confirmed impassable (matching synchronous lookahead behavior). */
        if (retrying_same_goal || forced_hostile >= 0) {
            (void)sdl_restore_saved_goal_path(fs, hud);
        } else {
            if (!has_subset) {
                g_full_touch_gen = 0u;
                hud->stack_has_goal[idx] = 0u;
                g_goal_gen[idx] = 0u;
                g_goal_was_hostile[idx] = 0u;
            }
            hud->path_len = 0;
            hud->path_start = 0;
            hud->path_tiers_explicit = 0u;
            g_path_is_hover = 0;
            g_path_gen = 0u;
        }
        if (hud->selected_stack_index >= 0 && hud->selected_stack_index < REALMRUN_STACK_POOL)
            hud->stack_anim[hud->selected_stack_index] = 3u;
        realmrun_redraw_mark_all(rd);
        return;
    }

    if (has_subset) {
        int s1_unexp = fs->hidden_map && fs->session.game.fog.bits &&
            !realmrun_fog_explored(&fs->session.game.fog, cur_side, path[1].x, path[1].y);
        int s1_deferred = sdl_stack_mask_tile_deferred(fs, idx, sel, mtype,
            defer_mask, path[1].x, path[1].y);
        int s1_substituted = path[1].x != (uint16_t)tx || path[1].y != (uint16_t)ty;
        int s1_hostile = path_len == 2 &&
            (sdl_tile_has_visible_hostile_stack(fs, cur_side, path[1].x, path[1].y) ||
             sdl_city_has_adj_visible_hostile_stack(fs, cur_side, sel->x, sel->y,
                                                    path[1].x, path[1].y,
                                                    s1_substituted ? tx : -1,
                                                    s1_substituted ? ty : -1));
        uint16_t s1_cost = s1_unexp ? sdl_fog_safe_unk_cost(fs->scene.map, &mct, slot0, mtype)
                                   : sdl_stack_tile_cost(fs, &mct, slot0, mtype, path[1].x, path[1].y);
        uint16_t s1_eff = s1_cost == 0u ? 1u : s1_cost;
        if (s1_deferred ? (s1_cost == REALMRUN_COST_IMPASSABLE || s1_eff > max_mp)
                        : (sub_mp == 0u ||
                           (!s1_hostile && (s1_cost == REALMRUN_COST_IMPASSABLE ||
                                            s1_eff > sub_mp)))) {
            pe = REALMRUN_E_NOT_FOUND;
            if ((!s1_deferred && sub_mp > 0u) || (defer_active && max_mp > 0u)) {
                pe = sdl_path_find_subset_affordable_start(
                    fs, &mct, slot0, sel->side, mtype, sub_mp, max_mp, idx, sel, defer_mask, 0,
                    (unsigned)sel->x, (unsigned)sel->y,
                    (unsigned)tx, (unsigned)ty, ordered_hostile,
                    planned_path, REALMRUN_HUD_PATH_CAP, &path_len, &total_cost);
            }
            if (pe == REALMRUN_E_NOMEM) {
                snprintf(g_ui_banner, sizeof(g_ui_banner), "OUT OF MEMORY - ORDER UNCHANGED");
                g_ui_banner_until = SDL_GetTicks() + 2500u;
                realmrun_redraw_mark_all(rd);
                return;
            }
            if (pe != REALMRUN_OK || path_len < 2 ||
                (ordered_hostile &&
                 (path[path_len - 1].x != (uint16_t)tx || path[path_len - 1].y != (uint16_t)ty) &&
                 !sdl_tile_has_visible_hostile_stack(fs, cur_side, (unsigned)tx, (unsigned)ty))) {
                if (g_march.active)
                    return;
                if (forced_hostile >= 0)
                    return;
                sdl_clear_subset_plot(idx);
                hud->path_len = 0;
                hud->path_start = 0;
                hud->path_tiers_explicit = 0u;
                g_path_is_hover = 0;
                g_path_gen = 0u;
                snprintf(g_ui_banner, sizeof(g_ui_banner), "%s",
                         !s1_deferred && sub_mp == 0u ? "SELECTED UNITS HAVE NO MP"
                                                        : "NOT ENOUGH MP TO SPLIT AND MOVE");
                g_ui_banner_until = SDL_GetTicks() + 2500u;
                realmrun_redraw_mark_all(rd);
                return;
            }
        } else if (sub_mp > 0u &&
                   sdl_path_first_turn1_deferred_step(fs, &mct, slot0, mtype, sub_mp, max_mp,
                       idx, sel, defer_mask, path, path_len, NULL, NULL) > 0) {
            realmrun_point detour[REALMRUN_HUD_PATH_CAP];
            size_t retry_len = 0;
            realmrun_err retry_err = sdl_path_find_subset_affordable_start(
                fs, &mct, slot0, sel->side, mtype, sub_mp, max_mp, idx, sel, defer_mask, 1,
                (unsigned)sel->x, (unsigned)sel->y,
                (unsigned)tx, (unsigned)ty, ordered_hostile,
                detour, REALMRUN_HUD_PATH_CAP, &retry_len, NULL);
            int target_hostile = sdl_tile_has_visible_hostile_stack(
                fs, sel->side, (unsigned)tx, (unsigned)ty);
            int detour_pref = target_hostile && retry_err == REALMRUN_OK && retry_len >= 2 &&
                (detour[retry_len - 1].x != (uint16_t)tx ||
                 detour[retry_len - 1].y != (uint16_t)ty);
            int path_pref = target_hostile && path_len >= 2 &&
                (path[path_len - 1].x != (uint16_t)tx ||
                 path[path_len - 1].y != (uint16_t)ty);
            if (retry_err == REALMRUN_E_NOMEM) {
                snprintf(g_ui_banner, sizeof(g_ui_banner), "OUT OF MEMORY - ORDER UNCHANGED");
                g_ui_banner_until = SDL_GetTicks() + 2500u;
                realmrun_redraw_mark_all(rd);
                return;
            }
            if (retry_err == REALMRUN_OK && retry_len >= 2 &&
                sdl_path_turn_clock_cost(fs, &mct, slot0, mtype,
                    sub_mp, max_mp, idx, sel, defer_mask,
                    detour, retry_len,
                    detour_pref ? (int)tx : -1, detour_pref ? (int)ty : -1) <
                sdl_path_turn_clock_cost(fs, &mct, slot0, mtype,
                    sub_mp, max_mp, idx, sel, defer_mask,
                    path, path_len,
                    path_pref ? (int)tx : -1, path_pref ? (int)ty : -1)) {
                memcpy(planned_path, detour, retry_len * sizeof(planned_path[0]));
                path = planned_path;
                path_len = retry_len;
            }
        }
    } else if (!has_subset && sub_mp > 0u &&
               sdl_path_first_turn1_deferred_step(fs, &mct, slot0, mtype, sub_mp, max_mp,
                   idx, sel, 0xFFu, path, path_len, NULL, NULL) > 0) {
        realmrun_point detour[REALMRUN_HUD_PATH_CAP];
        size_t retry_len = 0;
        realmrun_err retry_err = sdl_path_find_subset_affordable_start(
            fs, &mct, slot0, sel->side, mtype, sub_mp, max_mp, idx, sel, 0xFFu, 1,
            (unsigned)sel->x, (unsigned)sel->y,
            (unsigned)tx, (unsigned)ty, ordered_hostile,
            detour, REALMRUN_HUD_PATH_CAP, &retry_len, NULL);
        int target_hostile = sdl_tile_has_visible_hostile_stack(
            fs, sel->side, (unsigned)tx, (unsigned)ty);
        int detour_pref = target_hostile && retry_err == REALMRUN_OK && retry_len >= 2 &&
            (detour[retry_len - 1].x != (uint16_t)tx ||
             detour[retry_len - 1].y != (uint16_t)ty);
        int path_pref = target_hostile && path_len >= 2 &&
            (path[path_len - 1].x != (uint16_t)tx ||
             path[path_len - 1].y != (uint16_t)ty);
        if (retry_err == REALMRUN_E_NOMEM) {
            snprintf(g_ui_banner, sizeof(g_ui_banner), "OUT OF MEMORY - ORDER UNCHANGED");
            g_ui_banner_until = SDL_GetTicks() + 2500u;
            realmrun_redraw_mark_all(rd);
            return;
        }
        if (retry_err == REALMRUN_OK && retry_len >= 2 &&
            sdl_path_turn_clock_cost(fs, &mct, slot0, mtype,
                sub_mp, max_mp, idx, sel, 0xFFu,
                detour, retry_len,
                detour_pref ? (int)tx : -1, detour_pref ? (int)ty : -1) <
            sdl_path_turn_clock_cost(fs, &mct, slot0, mtype,
                sub_mp, max_mp, idx, sel, 0xFFu,
                path, path_len,
                path_pref ? (int)tx : -1, path_pref ? (int)ty : -1)) {
            memcpy(planned_path, detour, retry_len * sizeof(planned_path[0]));
            path = planned_path;
            path_len = retry_len;
        }
    }

have_march_path:
    if (sdl_stack_mask_tile_deferred(fs, idx, sel, mtype,
        defer_mask, path[1].x, path[1].y)) {
        if (has_subset && !sdl_stack_pool_has_free_slot(st)) {
            if (!g_march.active) {
                sdl_clear_subset_plot(idx); hud->path_len = 0; hud->path_start = 0;
                hud->path_tiers_explicit = 0u; g_path_is_hover = 0; g_path_gen = 0u;
            }
            snprintf(g_ui_banner, sizeof(g_ui_banner), "STACK POOL FULL - CANNOT SPLIT");
            g_ui_banner_until = SDL_GetTicks() + 2500u;
            realmrun_redraw_mark_all(rd);
            return;
        }
        sdl_reset_march();
        if (has_subset) {
            snprintf(g_ui_banner, sizeof(g_ui_banner), "EXPLORATION DEFERRED UNTIL NEXT TURN");
            g_ui_banner_until = SDL_GetTicks() + 2500u;
            g_subset_plot[idx].gen = st->slot_gen[idx];
            g_subset_plot[idx].mask = hud->sidebar_unit_sel_mask;
            g_subset_plot[idx].hostile = (uint8_t)(ordered_hostile ? 1u : 0u);
            g_subset_plot[idx].tx = (uint16_t)tx;
            g_subset_plot[idx].ty = (uint16_t)ty;
        } else {
            hud->stack_goal_x[idx] = (uint16_t)tx;
            hud->stack_goal_y[idx] = (uint16_t)ty;
            hud->stack_has_goal[idx] = 1u;
            g_goal_was_hostile[idx] = (uint8_t)(ordered_hostile ? 1u : 0u);
            g_goal_gen[idx] = st->slot_gen[idx];
        }
        int pfx = ((path[path_len - 1].x != (uint16_t)tx || path[path_len - 1].y != (uint16_t)ty) &&
                   sdl_tile_has_visible_hostile_stack(fs, cur_side, (unsigned)tx, (unsigned)ty)) ? tx : -1;
        int pfy = (pfx >= 0) ? ty : -1;
        sdl_populate_hud_path_ex(fs, hud, path, path_len, 1, 1, pfx, pfy);
        g_path_is_hover = 0;
        realmrun_redraw_mark_all(rd);
        return;
    }

    int split_orig_sel = idx;
    uint64_t split_orig_gen = st->slot_gen[split_orig_sel];
    realmrun_stack split_orig_stack = *sel;
    uint8_t split_orig_mask = hud->sidebar_unit_sel_mask;
    int did_split = 0;
    int split_idx = -1;
    uint64_t split_new_gen = 0u;
    int split_count = 0;
    if (has_subset && ordered_hostile &&
        !sdl_tile_has_visible_hostile_stack(fs, cur_side, (unsigned)tx, (unsigned)ty) &&
        ((!fs->session.game.fog.cells ||
          realmrun_fog_visible(&fs->session.game.fog, cur_side, (unsigned)tx, (unsigned)ty)) ||
         (path[path_len - 1].x != (uint16_t)tx || path[path_len - 1].y != (uint16_t)ty))) {
        if (g_march.active && !confirming_subset_hostile) return;
        sdl_reset_march();
        hud->path_len = 0;
        hud->path_start = 0;
        hud->path_tiers_explicit = 0u;
        g_path_is_hover = 0;
        g_path_gen = 0u;
        sdl_clear_subset_plot(idx);
        g_hover_world_epoch++;
        realmrun_redraw_mark_all(rd);
        return;
    }
    if (g_march.active && has_subset && !sdl_stack_pool_has_free_slot(st)) {
        snprintf(g_ui_banner, sizeof(g_ui_banner), "STACK POOL FULL - CANNOT SPLIT");
        g_ui_banner_until = SDL_GetTicks() + 2500u;
        realmrun_redraw_mark_all(rd);
        return;
    }
    if (preview_first && sub_mp > 0u && surf && surf->fb && path_len >= 2) {
        int dms = sdl_step_delay_ms();
        if (dms > 0 && (!has_subset || sdl_stack_pool_has_free_slot(st))) {
            sdl_reset_march();
            g_path_is_hover = 0;
            int target_substituted = (path[path_len - 1].x != (uint16_t)tx ||
                                      path[path_len - 1].y != (uint16_t)ty) &&
                sdl_tile_has_visible_hostile_stack(fs, cur_side, (unsigned)tx, (unsigned)ty);
            sdl_populate_hud_path_ex(fs, hud, path, path_len, 1, 0,
                                     target_substituted ? tx : -1,
                                     target_substituted ? ty : -1);
            g_hover_world_epoch++;
            g_march.world_epoch = g_hover_world_epoch;
            g_march.defer_hash = sdl_stack_mask_defer_hash(fs, idx, sel, mtype, defer_mask);
            g_march.active = 1;
            g_march.ordered_hostile = (uint8_t)(ordered_hostile ? 1u : 0u);
            g_march.dest_was_visible = (uint8_t)(initial_dest_visible ? 1u : 0u);
            g_march.preview_pending = 1;
            g_march.stack_idx = idx;
            g_march.stack_gen = st->slot_gen[idx];
            g_march.side = cur_side;
            g_march.turn = fs->session.game.turn;
            g_march.dest_x = tx;
            g_march.dest_y = ty;
            g_march.map_dst_x = map_dst_x;
            g_march.map_dst_y = map_dst_y;
            g_march.subset_mask = has_subset ? hud->sidebar_unit_sel_mask : 0u;
            g_march.steps_remaining = steps_budget;
            g_march.needs_present = 1;
            g_march.present_retries = 0;
            g_march.present_retry_armed = 0;
            memcpy(g_march.path, path, path_len * sizeof(path[0]));
            g_march.path_len = path_len;
            g_march.path_pos = 0;
            g_march.replans = 0;
            realmrun_redraw_mark_all(rd);
            return;
        }
    }
    sdl_reset_march();
    if (has_subset) {
        int ni = sdl_maybe_split_selected_subset(fs, hud);
        if (ni < 0) {
            sdl_clear_subset_plot(idx);
            hud->path_len = 0;
            hud->path_start = 0;
            hud->path_tiers_explicit = 0u;
            g_path_is_hover = 0;
            g_path_gen = 0u;
            snprintf(g_ui_banner, sizeof(g_ui_banner), "STACK POOL FULL - CANNOT SPLIT");
            g_ui_banner_until = SDL_GetTicks() + 2500u;
            realmrun_redraw_mark_all(rd);
            return;
        }
        split_idx = ni;
        split_new_gen = st->slot_gen[split_idx];
        did_split = 1;
        idx = ni;
        sel = realmrun_stack_at_const(st, idx);
        split_count = sel->count;
        has_subset = 0;
    }

    uint8_t prev_has_goal = hud->stack_has_goal[idx];
    uint16_t prev_goal_x = hud->stack_goal_x[idx];
    uint16_t prev_goal_y = hud->stack_goal_y[idx];
    uint64_t prev_goal_gen = g_goal_gen[idx];
    uint8_t prev_goal_hostile = g_goal_was_hostile[idx];
    g_full_touch_gen = 0u;
    hud->stack_has_goal[idx] = 0u;
    g_goal_gen[idx] = 0u;
    g_goal_was_hostile[idx] = 0u;
    g_hover_world_epoch++;
    uint64_t split_epoch = g_hover_world_epoch;
    g_path_is_hover = 0;
    int target_substituted = (path[path_len - 1].x != (uint16_t)tx ||
                              path[path_len - 1].y != (uint16_t)ty) &&
        sdl_tile_has_visible_hostile_stack(fs, cur_side, (unsigned)tx, (unsigned)ty);
    sdl_populate_hud_path_ex(fs, hud, path, path_len, 1, 0,
                             target_substituted ? tx : -1,
                             target_substituted ? ty : -1);
    if (max_steps == 0 && surf && surf->fb) {
        realmrun_frontend_session_render_at(fs, surf->fb->pixels,
                                            surf->fb->w, surf->fb->h,
                                            map_dst_x, map_dst_y);
        realmrun_hud_render(hud, fs, surf->fb->pixels,
                            surf->fb->w, surf->fb->h, surf->fb->w);
        setup_present(surf);
    }
    int replans = initial_replans;
    int took_step = 0;
    int march_deferred = 0;
    int moved_or_fought = 0;
    int hostile_cancelled = 0;
    int preserved_split_goal = 0;
    for (size_t step = 1; step < path_len; step++) {
        idx = hud->selected_stack_index;
        if (idx < 0 || idx >= REALMRUN_STACK_POOL)
            break;
        sel = realmrun_stack_at_const(st, idx);
        if (!sel || !sel->used || sel->side != cur_side || sel->count <= 0)
            break;
        if (ordered_hostile &&
            (!fs->session.game.fog.cells ||
             realmrun_fog_visible(&fs->session.game.fog, cur_side, (unsigned)tx, (unsigned)ty)) &&
            !sdl_tile_has_visible_hostile_stack(fs, cur_side, (unsigned)tx, (unsigned)ty)) {
            hostile_cancelled = 1;
            hud->stack_has_goal[idx] = 0u;
            g_goal_gen[idx] = 0u;
            g_goal_was_hostile[idx] = 0u;
            hud->path_len = 0;
            hud->path_start = 0;
            hud->path_tiers_explicit = 0u;
            g_path_is_hover = 0;
            g_path_gen = 0u;
            if (!did_split || took_step)
                g_hover_world_epoch++;
            break;
        } else if (ordered_hostile &&
                   (path[path_len - 1].x != (uint16_t)tx || path[path_len - 1].y != (uint16_t)ty) &&
                   !sdl_tile_has_visible_hostile_stack(fs, cur_side, (unsigned)tx, (unsigned)ty)) {
            hud->path_len = 0;
            hud->path_start = 0;
            hud->path_tiers_explicit = 0u;
            g_path_is_hover = 0;
            g_path_gen = 0u;
            hud->stack_has_goal[idx] = 1u;
            hud->stack_goal_x[idx] = (uint16_t)tx;
            hud->stack_goal_y[idx] = (uint16_t)ty;
            g_goal_was_hostile[idx] = 1u;
            g_goal_gen[idx] = st->slot_gen[idx];
            g_hover_world_epoch++;
            preserved_split_goal = 1;
            break;
        }
        int sdx = (int)path[step].x - (int)sel->x;
        int sdy = (int)path[step].y - (int)sel->y;
        if (sdx < -1 || sdx > 1 || sdy < -1 || sdy > 1 || (sdx == 0 && sdy == 0))
            break;
        if (step + 1 < path_len) {
            unsigned px = path[step].x, py = path[step].y;
            int mid_hostile = sdl_tile_has_visible_hostile_stack(fs, cur_side, px, py);
            if (!mid_hostile && (!fs->session.game.fog.bits ||
                realmrun_fog_explored(&fs->session.game.fog, cur_side, px, py))) {
                const realmrun_game *g = &fs->session.game;
                for (int ci = 0; ci < (int)g->cities.count; ci++) {
                    const realmrun_city *ct = &g->cities.cities[ci];
                    if (ct->razed || ct->side == cur_side ||
                        px < ct->x || px > ct->x + 1u || py < ct->y || py > ct->y + 1u ||
                        sdl_is_allied_target(fs, cur_side, ct->side) ||
                        !sdl_city_has_visible_hostile_stack(fs, cur_side, ct))
                        continue;
                    mid_hostile = 1;
                    break;
                }
            }
            if (mid_hostile) {
                if (replans < 8) {
                    realmrun_move_type cur_mtype = sdl_effective_move_type(fs, &mct, slot0, sel);
                    uint16_t cur_max_mp = sdl_stack_max_mp(fs, sel);
                    realmrun_point detour[REALMRUN_HUD_PATH_CAP];
                    size_t dlen = 0;
                    uint32_t dcost = 0;
                    realmrun_err derr = sdl_path_find_for_order(
                        fs, &mct, slot0, cur_side, cur_mtype, cur_max_mp, (unsigned)sel->x, (unsigned)sel->y,
                        (unsigned)tx, (unsigned)ty, NULL, NULL,
                        detour, REALMRUN_HUD_PATH_CAP, &dlen, &dcost);
                    if (derr == REALMRUN_OK && dlen >= 2 &&
                        !(detour[1].x == path[step].x && detour[1].y == path[step].y)) {
                        replans++;
                        memcpy(planned_path, detour, dlen * sizeof(planned_path[0]));
                        path = planned_path;
                        path_len = dlen;
                        int pass_pref = (path[path_len - 1].x != (uint16_t)tx ||
                                         path[path_len - 1].y != (uint16_t)ty) &&
                            sdl_tile_has_visible_hostile_stack(fs, cur_side, (unsigned)tx, (unsigned)ty);
                        sdl_populate_hud_path_ex(fs, hud, path, path_len, 1, 0,
                                                 pass_pref ? tx : -1, pass_pref ? ty : -1);
                        g_path_is_hover = 0;
                        step = 0;
                        continue;
                    }
                }
                hud->stack_goal_x[idx] = (uint16_t)tx;
                hud->stack_goal_y[idx] = (uint16_t)ty;
                hud->stack_has_goal[idx] = 1u;
                g_goal_was_hostile[idx] = (uint8_t)(ordered_hostile ? 1u : 0u);
                g_goal_gen[idx] = st->slot_gen[idx];
                hud->path_len = 0;
                hud->path_start = 0;
                hud->path_tiers_explicit = 0u;
                g_path_is_hover = 0;
                g_path_gen = 0u;
                break;
            }
        }
        int deferred_detour_nomem = 0;
        uint16_t cur_mp = realmrun_stack_move_points(sel);
        realmrun_move_type cur_mtype = sdl_effective_move_type(fs, &mct, slot0, sel);
        uint16_t cur_max_mp = sdl_stack_max_mp(fs, sel);
        if (g_defer_stack_count[idx] != 0u &&
            sdl_path_first_turn1_deferred_step(fs, &mct, slot0, cur_mtype, cur_mp,
                cur_max_mp, idx, sel, 0xFFu, path + step - 1, path_len - step + 1,
                NULL, NULL) > 0) {
            if (replans < 8) {
                realmrun_point detour[REALMRUN_HUD_PATH_CAP];
                size_t dlen = 0;
                uint32_t dcost = 0;
                realmrun_err derr = sdl_path_find_subset_affordable_start(
                    fs, &mct, slot0, cur_side, cur_mtype, cur_mp, cur_max_mp,
                    idx, sel, 0xFFu, 1, (unsigned)sel->x, (unsigned)sel->y,
                    (unsigned)tx, (unsigned)ty, ordered_hostile,
                    detour, REALMRUN_HUD_PATH_CAP, &dlen, &dcost);
                int target_hostile = sdl_tile_has_visible_hostile_stack(
                    fs, sel->side, (unsigned)tx, (unsigned)ty);
                int detour_pref = target_hostile && derr == REALMRUN_OK && dlen >= 2 &&
                    (detour[dlen - 1].x != (uint16_t)tx ||
                     detour[dlen - 1].y != (uint16_t)ty);
                int path_pref = target_hostile && path_len >= 2 &&
                    (path[path_len - 1].x != (uint16_t)tx ||
                     path[path_len - 1].y != (uint16_t)ty);
                if (derr == REALMRUN_OK && dlen >= 2 &&
                    !sdl_stack_mask_tile_deferred(fs, idx, sel, cur_mtype, 0xFFu,
                        detour[1].x, detour[1].y) &&
                    sdl_path_turn_clock_cost(fs, &mct, slot0, cur_mtype, cur_mp,
                        cur_max_mp, idx, sel, 0xFFu, detour, dlen,
                        detour_pref ? (int)tx : -1, detour_pref ? (int)ty : -1) <
                    sdl_path_turn_clock_cost(fs, &mct, slot0, cur_mtype, cur_mp,
                        cur_max_mp, idx, sel, 0xFFu, path + step - 1, path_len - step + 1,
                        path_pref ? (int)tx : -1, path_pref ? (int)ty : -1)) {
                    replans++;
                    memcpy(planned_path, detour, dlen * sizeof(planned_path[0]));
                    path = planned_path;
                    path_len = dlen;
                    int pass_pref = (path[path_len - 1].x != (uint16_t)tx ||
                                     path[path_len - 1].y != (uint16_t)ty) &&
                        sdl_tile_has_visible_hostile_stack(fs, cur_side, (unsigned)tx, (unsigned)ty);
                    sdl_populate_hud_path_ex(fs, hud, path, path_len, 1, 0,
                                             pass_pref ? tx : -1, pass_pref ? ty : -1);
                    g_path_is_hover = 0;
                    step = 0;
                    continue;
                }
                deferred_detour_nomem = derr == REALMRUN_E_NOMEM;
            }
        }
        if (sdl_stack_mask_tile_deferred(fs, idx, sel, cur_mtype, 0xFFu, path[step].x, path[step].y) &&
            !deferred_detour_nomem) {
            march_deferred = 1;
            hud->stack_goal_x[idx] = (uint16_t)tx;
            hud->stack_goal_y[idx] = (uint16_t)ty;
            hud->stack_has_goal[idx] = 1u;
            g_goal_was_hostile[idx] = (uint8_t)(ordered_hostile ? 1u : 0u);
            g_goal_gen[idx] = st->slot_gen[idx];
            int pfx = ((path[path_len - 1].x != (uint16_t)tx || path[path_len - 1].y != (uint16_t)ty) &&
                       sdl_tile_has_visible_hostile_stack(fs, cur_side, (unsigned)tx, (unsigned)ty)) ? tx : -1;
            int pfy = (pfx >= 0) ? ty : -1;
            sdl_populate_hud_path_ex(fs, hud, path, path_len, (int)step, 1, pfx, pfy);
            g_path_is_hover = 0;
            break;
        }
        uint32_t pre_ally_seq = surf ? surf->allied_notice_seq : 0u;
        uint16_t pre_step_mp = realmrun_stack_move_points(sel);
        /* Warlords III (1998) leaves intermediate stacks co-located even at 0 MP, preserving
         * the mover's saved destination for next turn and the parked stack's order. 'G' groups them. */
        int pass_pref = (step + 1 == path_len) && ordered_hostile;
        if (deferred_detour_nomem ||
            (fs->hidden_map && fs->session.game.fog.bits &&
             !realmrun_fog_explored(&fs->session.game.fog, cur_side, path[step].x, path[step].y) &&
             !sdl_reserve_stack_defer(fs, sel->count))) {
            if (!took_step) {
                hud->stack_has_goal[idx] = prev_has_goal;
                hud->stack_goal_x[idx] = prev_goal_x;
                hud->stack_goal_y[idx] = prev_goal_y;
                g_goal_gen[idx] = prev_goal_gen;
                g_goal_was_hostile[idx] = prev_goal_hostile;
                hud->path_len = prev_path_len;
                hud->path_start = prev_path_start;
                hud->path_tiers_explicit = prev_path_tiers;
                if (prev_path_len > 0) {
                    memcpy(hud->path_x, prev_path_x, (size_t)prev_path_len * sizeof(prev_path_x[0]));
                    memcpy(hud->path_y, prev_path_y, (size_t)prev_path_len * sizeof(prev_path_y[0]));
                    memcpy(hud->path_grey, prev_path_grey, (size_t)prev_path_len * sizeof(prev_path_grey[0]));
                }
                g_path_is_hover = prev_path_is_hover;
                g_path_gen = prev_path_gen;
                g_path_next_turn = prev_path_next_turn;
                g_path_next_turn_side = prev_path_next_turn_side;
                g_path_built_turn = prev_path_built_turn;
                g_path_built_defer_hash = prev_path_built_defer_hash;
                g_full_touch_gen = prev_full_touch_gen;
                if (!did_split)
                    g_hover_world_epoch++;
                snprintf(g_ui_banner, sizeof(g_ui_banner), "OUT OF MEMORY - ORDER UNCHANGED");
            } else {
                hud->stack_goal_x[idx] = (uint16_t)tx;
                hud->stack_goal_y[idx] = (uint16_t)ty;
                hud->stack_has_goal[idx] = 1u;
                g_goal_was_hostile[idx] = (uint8_t)(ordered_hostile ? 1u : 0u);
                g_goal_gen[idx] = st->slot_gen[idx];
                int pfx = ((path[path_len - 1].x != (uint16_t)tx || path[path_len - 1].y != (uint16_t)ty) &&
                           sdl_tile_has_visible_hostile_stack(fs, cur_side, (unsigned)tx, (unsigned)ty)) ? tx : -1;
                int pfy = (pfx >= 0) ? ty : -1;
                sdl_populate_hud_path_ex(fs, hud, path, path_len, (int)step, 0, pfx, pfy);
                g_path_is_hover = 0;
                snprintf(g_ui_banner, sizeof(g_ui_banner), "OUT OF MEMORY - MARCH STOPPED");
            }
            g_ui_banner_until = SDL_GetTicks() + 2500u;
            realmrun_redraw_mark_all(rd);
            break;
        }
        int step_res = sdl_step_selected_stack_ex(surf, fs, hud, rd, sdx, sdy,
            pass_pref ? tx : -1, pass_pref ? ty : -1,
            (step + 1 == path_len));
        if (step_res < 0) {
            if (!took_step) {
                hud->stack_has_goal[idx] = prev_has_goal;
                hud->stack_goal_x[idx] = prev_goal_x;
                hud->stack_goal_y[idx] = prev_goal_y;
                g_goal_gen[idx] = prev_goal_gen;
                g_goal_was_hostile[idx] = prev_goal_hostile;
                hud->path_len = prev_path_len;
                hud->path_start = prev_path_start;
                hud->path_tiers_explicit = prev_path_tiers;
                if (prev_path_len > 0) {
                    memcpy(hud->path_x, prev_path_x, (size_t)prev_path_len * sizeof(prev_path_x[0]));
                    memcpy(hud->path_y, prev_path_y, (size_t)prev_path_len * sizeof(prev_path_y[0]));
                    memcpy(hud->path_grey, prev_path_grey, (size_t)prev_path_len * sizeof(prev_path_grey[0]));
                }
                g_path_is_hover = prev_path_is_hover;
                g_path_gen = prev_path_gen;
                g_path_next_turn = prev_path_next_turn;
                g_path_next_turn_side = prev_path_next_turn_side;
                g_path_built_turn = prev_path_built_turn;
                g_path_built_defer_hash = prev_path_built_defer_hash;
                g_full_touch_gen = prev_full_touch_gen;
                if (!did_split)
                    g_hover_world_epoch++;
                realmrun_redraw_mark_all(rd);
                break;
            }
            hud->stack_goal_x[idx] = (uint16_t)tx;
            hud->stack_goal_y[idx] = (uint16_t)ty;
            hud->stack_has_goal[idx] = 1u;
            g_goal_was_hostile[idx] = (uint8_t)(ordered_hostile ? 1u : 0u);
            g_goal_gen[idx] = st->slot_gen[idx];
            int target_substituted = (path[path_len - 1].x != (uint16_t)tx ||
                                      path[path_len - 1].y != (uint16_t)ty) &&
                sdl_tile_has_visible_hostile_stack(fs, cur_side, (unsigned)tx, (unsigned)ty);
            sdl_populate_hud_path_ex(fs, hud, path, path_len, (int)step, 0,
                                     target_substituted ? tx : -1,
                                     target_substituted ? ty : -1);
            g_path_is_hover = 0;
            break;
        }
        if (step_res == 0) {
            realmrun_move_type cur_mtype = sdl_effective_move_type(fs, &mct, slot0, sel);
            uint16_t cur_max_mp = sdl_stack_max_mp(fs, sel);
            int ally_blocked = (surf && surf->allied_notice_seq != pre_ally_seq) ||
                sdl_tile_has_visible_ally(fs, cur_side, path[step].x, path[step].y);
            int unexplored = fs->hidden_map && fs->session.game.fog.bits &&
                !realmrun_fog_explored(&fs->session.game.fog, cur_side,
                                      path[step].x, path[step].y);
            uint16_t next_cost = sdl_stack_tile_cost(fs, &mct, slot0, cur_mtype,
                                                     path[step].x, path[step].y);
            uint16_t eff_next = next_cost == 0u ? 1u : next_cost;
            uint16_t post_mp = realmrun_stack_move_points(sel);
            if (post_mp < pre_step_mp)
                took_step = 1;
            int retain_goal = 0;
            int step_hostile_mid = (step + 1 < path_len) &&
                sdl_tile_has_visible_hostile_stack(fs, cur_side, path[step].x, path[step].y);
            int substituted = (path[step].x != (uint16_t)tx || path[step].y != (uint16_t)ty) &&
                sdl_tile_has_visible_hostile_stack(fs, cur_side, (unsigned)tx, (unsigned)ty);
            int pref_x = substituted ? tx : -1, pref_y = substituted ? ty : -1;
            /* If a step fails at partial MP and leaves the tile unexplored, defer the
             * existing route to next turn. Replanning would leak the hidden terrain cost. */
            if (!ally_blocked && !step_hostile_mid &&
                ((unexplored && post_mp < cur_max_mp) ||
                 (next_cost != REALMRUN_COST_IMPASSABLE &&
                  eff_next <= cur_max_mp &&
                  (eff_next > post_mp || post_mp < pre_step_mp)))) {
                retain_goal = 1;
            } else if (!ally_blocked && step + 1 == path_len &&
                       ((post_mp < pre_step_mp &&
                         ((next_cost != REALMRUN_COST_IMPASSABLE && eff_next <= cur_max_mp) ||
                          (sdl_tile_has_visible_hostile_stack(fs, cur_side, path[step].x, path[step].y) ||
                           sdl_city_has_adj_visible_hostile_stack(fs, cur_side,
                               (unsigned)sel->x, (unsigned)sel->y, path[step].x, path[step].y,
                               pref_x, pref_y)))) ||
                        (post_mp == 0u &&
                         (sdl_tile_has_visible_hostile_stack(fs, cur_side, path[step].x, path[step].y) ||
                          sdl_city_has_adj_visible_hostile_stack(fs, cur_side,
                              (unsigned)sel->x, (unsigned)sel->y, path[step].x, path[step].y,
                              pref_x, pref_y))))) {
                retain_goal = 1;
            }
            if (retain_goal) {
                hud->stack_goal_x[idx] = (uint16_t)tx;
                hud->stack_goal_y[idx] = (uint16_t)ty;
                hud->stack_has_goal[idx] = 1u;
                g_goal_was_hostile[idx] = (uint8_t)(ordered_hostile ? 1u : 0u);
                g_goal_gen[idx] = st->slot_gen[idx];
                if (unexplored) {
                    if (!sdl_mark_stack_tile_deferred(fs, idx, sel, path[step].x, path[step].y)) {
                        hud->stack_has_goal[idx] = 0u;
                        g_goal_gen[idx] = 0u;
                        g_goal_was_hostile[idx] = 0u;
                        hud->path_len = 0;
                        hud->path_start = 0;
                        hud->path_tiers_explicit = 0u;
                        g_path_is_hover = 0;
                        g_path_gen = 0u;
                        snprintf(g_ui_banner, sizeof(g_ui_banner), "OUT OF MEMORY - ORDER UNCHANGED");
                        g_ui_banner_until = SDL_GetTicks() + 2500u;
                        break;
                    }
                    march_deferred = 1;
                }
                int target_substituted = (path[path_len - 1].x != (uint16_t)tx ||
                                          path[path_len - 1].y != (uint16_t)ty) &&
                    sdl_tile_has_visible_hostile_stack(fs, cur_side, (unsigned)tx, (unsigned)ty);
                sdl_populate_hud_path_ex(fs, hud, path, path_len, (int)step, unexplored,
                                         target_substituted ? tx : -1,
                                         target_substituted ? ty : -1);
                g_path_is_hover = 0;
            } else {
                int detour_nomem = 0;
                realmrun_point detour[REALMRUN_HUD_PATH_CAP];
                size_t dlen = 0;
                uint32_t dcost = 0;
                realmrun_err derr = sdl_path_find_for_order(
                    fs, &mct, slot0, cur_side, cur_mtype, cur_max_mp,
                    (unsigned)sel->x, (unsigned)sel->y,
                    (unsigned)tx, (unsigned)ty, NULL, NULL,
                    detour, REALMRUN_HUD_PATH_CAP, &dlen, &dcost);
                detour_nomem = derr == REALMRUN_E_NOMEM;
                if (derr == REALMRUN_OK && dlen >= 2 &&
                    !(detour[1].x == path[step].x && detour[1].y == path[step].y)) {
                    int target_substituted = (detour[dlen - 1].x != (uint16_t)tx ||
                                              detour[dlen - 1].y != (uint16_t)ty) &&
                        sdl_tile_has_visible_hostile_stack(fs, cur_side, (unsigned)tx, (unsigned)ty);
                    sdl_populate_hud_path_ex(fs, hud, detour, dlen, 1, 0,
                                             target_substituted ? tx : -1,
                                             target_substituted ? ty : -1);
                    g_path_is_hover = 0;
                    if (replans < 8 && realmrun_stack_move_points(sel) > 0u) {
                        replans++;
                        memcpy(planned_path, detour, dlen * sizeof(planned_path[0]));
                        path = planned_path;
                        path_len = dlen;
                        step = 0;
                        continue;
                    } else {
                        hud->stack_goal_x[idx] = (uint16_t)tx;
                        hud->stack_goal_y[idx] = (uint16_t)ty;
                        hud->stack_has_goal[idx] = 1u;
                        g_goal_was_hostile[idx] = (uint8_t)(ordered_hostile ? 1u : 0u);
                        g_goal_gen[idx] = st->slot_gen[idx];
                        break;
                    }
                }
                /* Match lookahead: retain the saved goal for any intermediate obstruction
                 * (ally, hostile, or impassable tile) since the destination itself may
                 * still become reachable; only clear when the final destination fails. */
                if (ally_blocked || detour_nomem || step + 1 < path_len ||
                    path[step].x != (uint16_t)tx || path[step].y != (uint16_t)ty) {
                    hud->stack_goal_x[idx] = (uint16_t)tx;
                    hud->stack_goal_y[idx] = (uint16_t)ty;
                    hud->stack_has_goal[idx] = 1u;
                    g_goal_was_hostile[idx] = (uint8_t)(ordered_hostile ? 1u : 0u);
                    g_goal_gen[idx] = st->slot_gen[idx];
                } else {
                    hud->stack_has_goal[idx] = 0u;
                    g_goal_gen[idx] = 0u;
                    g_goal_was_hostile[idx] = 0u;
                }
                hud->path_len = 0;
                hud->path_start = 0;
                hud->path_tiers_explicit = 0u;
                g_path_is_hover = 0;
                g_path_gen = 0u;
            }
            break;
        }
        took_step = 1;
        moved_or_fought = 1;
        if (step_res == 2) {
            if (hud->selected_stack_index != idx) {
                sdl_restore_saved_goal_path(fs, hud);
            } else {
                sel = realmrun_stack_at_const(st, idx);
                int step_passable = 0;
                if (sel && sel->used && sel->side == cur_side && sel->count > 0) {
                    realmrun_move_type cur_mtype = sdl_effective_move_type(fs, &mct, slot0, sel);
                    uint16_t cur_max_mp = sdl_stack_max_mp(fs, sel);
                    uint16_t tc = sdl_stack_tile_cost(fs, &mct, slot0, cur_mtype,
                                                      path[step].x, path[step].y);
                    step_passable = (tc != REALMRUN_COST_IMPASSABLE &&
                                     (tc == 0u ? 1u : tc) <= cur_max_mp);
                }
                int target_cleared_in_guarded_city = ordered_hostile && step + 1 == path_len &&
                    !sdl_tile_has_visible_hostile_stack(fs, cur_side, (unsigned)tx, (unsigned)ty) &&
                    (!fs->session.game.fog.bits ||
                     realmrun_fog_explored(&fs->session.game.fog, cur_side, (unsigned)tx, (unsigned)ty)) &&
                    sdl_tile_in_visible_guarded_city(fs, cur_side, (unsigned)tx, (unsigned)ty);
                if (sel && sel->used && sel->side == cur_side && sel->count > 0 &&
                    !target_cleared_in_guarded_city &&
                    ((step + 1 < path_len) ||
                     sdl_tile_has_visible_hostile_stack(fs, cur_side, (unsigned)tx, (unsigned)ty) ||
                     ((!fs->session.game.fog.bits ||
                       realmrun_fog_explored(&fs->session.game.fog, cur_side, (unsigned)tx, (unsigned)ty)) &&
                      sdl_tile_in_visible_guarded_city(fs, cur_side, (unsigned)tx, (unsigned)ty)) ||
                     (step_passable &&
                      ((int)sel->x != (int)path[step].x || (int)sel->y != (int)path[step].y)))) {
                    uint16_t save_x = (uint16_t)tx;
                    uint16_t save_y = (uint16_t)ty;
                    if (step + 1 == path_len &&
                        (!fs->session.game.fog.cells ||
                         realmrun_fog_visible(&fs->session.game.fog, cur_side, (unsigned)tx, (unsigned)ty)) &&
                        !sdl_tile_has_visible_hostile_stack(fs, cur_side, (unsigned)tx, (unsigned)ty) &&
                        (path[step].x != (uint16_t)tx || path[step].y != (uint16_t)ty)) {
                        save_x = path[step].x;
                        save_y = path[step].y;
                    }
                    hud->stack_goal_x[idx] = save_x;
                    hud->stack_goal_y[idx] = save_y;
                    hud->stack_has_goal[idx] = 1u;
                    int save_vis = !fs->session.game.fog.cells ||
                                   realmrun_fog_visible(&fs->session.game.fog, cur_side, save_x, save_y);
                    g_goal_was_hostile[idx] = (uint8_t)((sdl_tile_has_visible_hostile_stack(fs, cur_side, save_x, save_y) ||
                        (ordered_hostile && save_x == (uint16_t)tx && save_y == (uint16_t)ty && !save_vis)) ? 1u : 0u);
                    g_goal_gen[idx] = st->slot_gen[idx];
                    sdl_restore_saved_goal_path(fs, hud);
                } else {
                    hud->stack_has_goal[idx] = 0u;
                    g_goal_gen[idx] = 0u;
                    g_goal_was_hostile[idx] = 0u;
                    hud->path_len = 0;
                    g_path_is_hover = 0;
                    g_path_gen = 0u;
                    hud->path_start = 0;
                }
            }
            break;
        }
        if (hud->selected_stack_index != idx) {
            /* Merged into an existing friendly stack: stop marching so the
             * receiving stack is not dragged along or its saved order overwritten. */
            sdl_restore_saved_goal_path(fs, hud);
            break;
        }
        sel = realmrun_stack_at_const(st, idx);
        if (!sel || !sel->used || sel->side != cur_side || sel->count <= 0 ||
            (int)sel->x != (int)path[step].x || (int)sel->y != (int)path[step].y) {
            if (sel && sel->used && sel->side == cur_side && sel->count > 0) {
                if ((int)sel->x == tx && (int)sel->y == ty) {
                    hud->stack_has_goal[idx] = 0u;
                    g_goal_gen[idx] = 0u;
                    g_goal_was_hostile[idx] = 0u;
                    hud->path_len = 0;
                    g_path_is_hover = 0;
                    g_path_gen = 0u;
                    hud->path_start = 0;
                } else {
                    hud->stack_goal_x[idx] = (uint16_t)tx;
                    hud->stack_goal_y[idx] = (uint16_t)ty;
                    hud->stack_has_goal[idx] = 1u;
                    g_goal_was_hostile[idx] = (uint8_t)(ordered_hostile ? 1u : 0u);
                    g_goal_gen[idx] = st->slot_gen[idx];
                    sdl_restore_saved_goal_path(fs, hud);
                }
            } else {
                hud->path_len = 0;
                g_path_is_hover = 0;
                g_path_gen = 0u;
                hud->path_start = 0;
            }
            break;
        }
        if (realmrun_hud_blocks_map_input(hud)) {
            if (step + 1 < path_len) {
                hud->stack_goal_x[idx] = (uint16_t)tx;
                hud->stack_goal_y[idx] = (uint16_t)ty;
                hud->stack_has_goal[idx] = 1u;
                g_goal_was_hostile[idx] = (uint8_t)(ordered_hostile ? 1u : 0u);
                g_goal_gen[idx] = st->slot_gen[idx];
                int target_substituted = (path[path_len - 1].x != (uint16_t)tx ||
                                          path[path_len - 1].y != (uint16_t)ty) &&
                    sdl_tile_has_visible_hostile_stack(fs, cur_side, (unsigned)tx, (unsigned)ty);
                sdl_populate_hud_path_ex(fs, hud, path, path_len, (int)(step + 1), 0,
                                         target_substituted ? tx : -1,
                                         target_substituted ? ty : -1);
            } else {
                sel = realmrun_stack_at_const(st, idx);
                if (sel && sel->used && (int)sel->x == tx && (int)sel->y == ty) {
                    hud->stack_has_goal[idx] = 0u;
                    g_goal_gen[idx] = 0u;
                    g_goal_was_hostile[idx] = 0u;
                    hud->path_len = 0;
                    g_path_is_hover = 0;
                    g_path_gen = 0u;
                    hud->path_start = 0;
                } else if (sel && sel->used && sel->side == cur_side && sel->count > 0) {
                    hud->stack_goal_x[idx] = (uint16_t)tx;
                    hud->stack_goal_y[idx] = (uint16_t)ty;
                    hud->stack_has_goal[idx] = 1u;
                    g_goal_was_hostile[idx] = (uint8_t)(ordered_hostile ? 1u : 0u);
                    g_goal_gen[idx] = st->slot_gen[idx];
                    sdl_restore_saved_goal_path(fs, hud);
                } else {
                    hud->path_len = 0;
                    g_path_is_hover = 0;
                    g_path_gen = 0u;
                    hud->path_start = 0;
                }
            }
            break;
        }
        if (step + 1 < path_len) {
            idx = hud->selected_stack_index;
            sel = (idx >= 0 && idx < REALMRUN_STACK_POOL) ? realmrun_stack_at_const(st, idx) : NULL;
            if (sel && sel->used && sel->side == cur_side && sel->count > 0) {
                realmrun_move_type cur_mtype = sdl_effective_move_type(fs, &mct, slot0, sel);
                uint16_t cur_max_mp = sdl_stack_max_mp(fs, sel);
                unsigned sight = realmrun_game_stack_sight(&fs->session.game, sel);
                size_t lookahead = step + 1 + (size_t)(sight > 0u ? sight : 2u);
                if (lookahead > path_len) lookahead = path_len;
                size_t blocked_k = 0;
                int blocked_by_hostile = 0;
                int blocked_by_terrain = 0;
                for (size_t k = step + 1; k < lookahead; k++) {
                    if (sdl_tile_has_visible_ally(fs, cur_side, path[k].x, path[k].y)) {
                        blocked_k = k;
                        break;
                    }
                    if (k + 1 < path_len) {
                        unsigned px = path[k].x, py = path[k].y;
                        if (sdl_tile_has_visible_hostile_stack(fs, cur_side, px, py)) {
                            blocked_k = k;
                            blocked_by_hostile = 1;
                            break;
                        }
                        const realmrun_game *g = &fs->session.game;
                        if (!g->fog.bits || realmrun_fog_explored(&g->fog, cur_side, px, py)) {
                            for (int ci = 0; ci < (int)g->cities.count; ci++) {
                                const realmrun_city *ct = &g->cities.cities[ci];
                                unsigned x = ct->x, y = ct->y;
                                if (ct->razed || ct->side == cur_side ||
                                    px < x || px > x + 1u || py < y || py > y + 1u ||
                                    sdl_is_allied_target(fs, cur_side, ct->side) ||
                                    !sdl_city_has_visible_hostile_stack(fs, cur_side, ct))
                                    continue;
                                blocked_k = k;
                                blocked_by_hostile = 1;
                                break;
                            }
                            if (blocked_k)
                                break;
                        }
                    }
                    /* Only inspect tiles already explored by normal stack sight.
                     * For unexplored impassable or over-budget tiles, the step
                     * function handles discovery at the full movement budget (max_mp). */
                    if (!fs->hidden_map || !fs->session.game.fog.bits ||
                        realmrun_fog_explored(&fs->session.game.fog, cur_side,
                                              path[k].x, path[k].y)) {
                        uint16_t tc = sdl_stack_tile_cost(fs, &mct, slot0, cur_mtype,
                                                          path[k].x, path[k].y);
                        uint16_t eff_tc = tc == 0u ? 1u : tc;
                        if (tc == REALMRUN_COST_IMPASSABLE || eff_tc > cur_max_mp) {
                            if (k == path_len - 1 &&
                                (sdl_tile_has_visible_hostile_stack(fs, cur_side, path[k].x, path[k].y) ||
                                 (k >= 1 && sdl_city_has_adj_visible_hostile_stack(fs, cur_side,
                                     path[k - 1].x, path[k - 1].y, path[k].x, path[k].y, -1, -1))))
                                continue;
                            blocked_k = k;
                            blocked_by_terrain = 1;
                            break;
                        }
                    }
                }
                if (blocked_k > 0) {
                    int look_nomem = 0;
                    if (replans < 8) {
                        realmrun_point detour[REALMRUN_HUD_PATH_CAP];
                        size_t dlen = 0;
                        uint32_t dcost = 0;
                        realmrun_err derr = sdl_path_find_for_order(
                            fs, &mct, slot0, cur_side, cur_mtype, cur_max_mp,
                            (unsigned)sel->x, (unsigned)sel->y,
                            (unsigned)tx, (unsigned)ty, NULL, NULL,
                            detour, REALMRUN_HUD_PATH_CAP, &dlen, &dcost);
                        look_nomem = derr == REALMRUN_E_NOMEM;
                        if (derr == REALMRUN_OK && dlen >= 2) {
                            int hits_blocked = 0;
                            size_t check_end = blocked_by_hostile ? (dlen - 1) : dlen;
                            if (blocked_by_terrain && blocked_k == path_len - 1 && dlen >= 2 &&
                                (sdl_tile_has_visible_hostile_stack(fs, cur_side,
                                     detour[dlen - 1].x, detour[dlen - 1].y) ||
                                 sdl_city_has_adj_visible_hostile_stack(fs, cur_side,
                                     detour[dlen - 2].x, detour[dlen - 2].y,
                                     detour[dlen - 1].x, detour[dlen - 1].y, -1, -1)))
                                check_end = dlen - 1;
                            for (size_t di = 1; di < check_end; di++) {
                                if (detour[di].x == path[blocked_k].x &&
                                    detour[di].y == path[blocked_k].y) {
                                    hits_blocked = 1;
                                    break;
                                }
                            }
                            if (!hits_blocked) {
                                replans++;
                                memcpy(planned_path, detour, dlen * sizeof(planned_path[0]));
                                path = planned_path;
                                path_len = dlen;
                                step = 0;
                                blocked_k = 0;
                            }
                        }
                    }
                    /* Take a detour immediately if available. Otherwise, walk reachable steps until blocked_k == step + 1 and stop before the obstacle. */
                    if (blocked_k > 0 && blocked_k == step + 1) {
                        /* Only cancel the goal when the destination tile itself is impassable; an
                         * intermediate terrain block retains the goal (epoch-gated hover retry has
                         * zero polling cost) so the order can resume once a temporary blocker clears. */
                        if (blocked_by_terrain && blocked_k == path_len - 1 && path[blocked_k].x == (uint16_t)tx && path[blocked_k].y == (uint16_t)ty && !look_nomem && replans < 8) {
                            hud->stack_has_goal[idx] = 0u;
                            g_goal_gen[idx] = 0u;
                            g_goal_was_hostile[idx] = 0u;
                        } else {
                            hud->stack_goal_x[idx] = (uint16_t)tx;
                            hud->stack_goal_y[idx] = (uint16_t)ty;
                            hud->stack_has_goal[idx] = 1u;
                            g_goal_was_hostile[idx] = (uint8_t)(ordered_hostile ? 1u : 0u);
                            g_goal_gen[idx] = st->slot_gen[idx];
                        }
                        hud->path_len = 0;
                        hud->path_start = 0;
                        hud->path_tiers_explicit = 0u;
                        g_path_is_hover = 0;
                        g_path_gen = 0u;
                        break;
                    }
                }
            }
            int target_substituted = (path[path_len - 1].x != (uint16_t)tx ||
                                      path[path_len - 1].y != (uint16_t)ty) &&
                sdl_tile_has_visible_hostile_stack(fs, cur_side, (unsigned)tx, (unsigned)ty);
            sdl_populate_hud_path_ex(fs, hud, path, path_len, (int)(step + 1), 0,
                                     target_substituted ? tx : -1,
                                     target_substituted ? ty : -1);
        } else {
            sel = realmrun_stack_at_const(st, idx);
            if (sel && sel->used && (int)sel->x == tx && (int)sel->y == ty) {
                hud->stack_has_goal[idx] = 0u;
                g_goal_gen[idx] = 0u;
                g_goal_was_hostile[idx] = 0u;
                hud->path_len = 0;
                g_path_is_hover = 0;
                g_path_gen = 0u;
                hud->path_start = 0;
            } else if (sel && sel->used && sel->side == cur_side && sel->count > 0) {
                hud->stack_goal_x[idx] = (uint16_t)tx;
                hud->stack_goal_y[idx] = (uint16_t)ty;
                hud->stack_has_goal[idx] = 1u;
                g_goal_was_hostile[idx] = (uint8_t)(ordered_hostile ? 1u : 0u);
                g_goal_gen[idx] = st->slot_gen[idx];
                sdl_restore_saved_goal_path(fs, hud);
            } else {
                hud->path_len = 0;
                g_path_is_hover = 0;
                g_path_gen = 0u;
                hud->path_start = 0;
            }
        }
        if (max_steps > 0 && step + 1 < path_len) {
            sel = (idx >= 0 && idx < REALMRUN_STACK_POOL)
                ? realmrun_stack_at_const(st, idx) : NULL;
            if (sel && sel->used && sel->side == cur_side && sel->count > 0 &&
                !((int)sel->x == tx && (int)sel->y == ty)) {
                hud->stack_goal_x[idx] = (uint16_t)tx;
                hud->stack_goal_y[idx] = (uint16_t)ty;
                hud->stack_has_goal[idx] = 1u;
                g_goal_was_hostile[idx] = (uint8_t)(ordered_hostile ? 1u : 0u);
                g_goal_gen[idx] = st->slot_gen[idx];
                int dms = sdl_step_delay_ms();
                if (dms > 0 && steps_budget > 1 &&
                    realmrun_stack_move_points(sel) > 0u &&
                    !is_session_map_blocked(fs, hud)) {
                    g_march.active = 1;
                    g_march.ordered_hostile = (uint8_t)(ordered_hostile ? 1u : 0u);
                    g_march.dest_was_visible = (uint8_t)(initial_dest_visible ? 1u : 0u);
                    g_march.preview_pending = 0;
                    g_march.stack_idx = idx;
                    g_march.stack_gen = st->slot_gen[idx];
                    g_march.side = cur_side;
                    g_march.turn = fs->session.game.turn;
                    g_march.dest_x = tx;
                    g_march.dest_y = ty;
                    g_march.map_dst_x = map_dst_x;
                    g_march.map_dst_y = map_dst_y;
                    g_march.subset_mask = 0u;
                    g_march.steps_remaining = steps_budget - 1;
                    g_march.needs_present = 1;
                    g_march.present_retries = 0;
                    g_march.present_retry_armed = 0;
                    if (used_cached_path && replans == initial_replans &&
                        cached_pos + step < cached_pos + cached_len) {
                        g_march.path_pos = cached_pos + step;
                        g_march.path_len = cached_pos + cached_len;
                    } else {
                        size_t rem_len = path_len - step;
                        memcpy(g_march.path, path + step, rem_len * sizeof(path[0]));
                        g_march.path_pos = 0;
                        g_march.path_len = rem_len;
                    }
                    g_march.replans = replans;
                    /* Intentional parity with synchronous (max_steps == 0) marches: follow the committed
                     * arrow route unless lookahead or sight-window validation detects a blocker or unaffordable step. */
                    g_march.world_epoch = g_hover_world_epoch;
                    g_march.defer_hash = sdl_stack_mask_defer_hash(
                        fs, idx, sel, sdl_effective_move_type(fs, &mct, slot0, sel), 0xFFu);
                    realmrun_redraw_mark_all(rd);
                }
            }
            break;
        }
        if (max_steps == 0 && surf && surf->fb && step + 1 < path_len) {
            realmrun_frontend_session_render_at(fs, surf->fb->pixels,
                                                surf->fb->w, surf->fb->h,
                                                map_dst_x, map_dst_y);
            realmrun_hud_render(hud, fs, surf->fb->pixels,
                                surf->fb->w, surf->fb->h, surf->fb->w);
            setup_present(surf);
        }
    }
    /* Keep the detached stack if it moved, fought, or retained its hostile goal. */
    if (did_split && !moved_or_fought && !preserved_split_goal) {
        const realmrun_stack *sp_chk = realmrun_stack_at_const(st, split_idx);
        int unchanged_world = (g_hover_world_epoch == split_epoch && sp_chk &&
                               realmrun_stack_move_points(sp_chk) == sub_mp);
        /* sdl_rollback_subset_split preserves all live unit MP and flags even after a paid fog probe. unchanged_world only gates HUD preview restoration. */
        if (sdl_rollback_subset_split(fs, hud, rd, split_orig_sel, split_orig_gen,
                                      &split_orig_stack, split_orig_mask,
                                      split_idx, split_new_gen, split_count)) {
            if (!hostile_cancelled && !took_step && unchanged_world) {
                g_subset_plot[split_orig_sel] = prev_subset_plot;
                hud->path_len = prev_path_len;
                hud->path_start = prev_path_start;
                hud->path_tiers_explicit = prev_path_tiers;
                if (prev_path_len > 0) {
                    memcpy(hud->path_x, prev_path_x, (size_t)prev_path_len * sizeof(prev_path_x[0]));
                    memcpy(hud->path_y, prev_path_y, (size_t)prev_path_len * sizeof(prev_path_y[0]));
                    memcpy(hud->path_grey, prev_path_grey, (size_t)prev_path_len * sizeof(prev_path_grey[0]));
                }
                g_path_is_hover = prev_path_is_hover;
                g_path_gen = prev_path_gen;
                g_path_next_turn = prev_path_next_turn;
                g_path_next_turn_side = prev_path_next_turn_side;
                g_path_built_turn = prev_path_built_turn;
                g_path_built_defer_hash = prev_path_built_defer_hash;
            } else {
                if (march_deferred) {
                    int pfx = ((path[path_len - 1].x != (uint16_t)tx ||
                                path[path_len - 1].y != (uint16_t)ty) &&
                               sdl_tile_has_visible_hostile_stack(fs, cur_side, (unsigned)tx, (unsigned)ty)) ? tx : -1;
                    int pfy = (pfx >= 0) ? ty : -1;
                    sdl_populate_hud_path_ex(fs, hud, path, path_len, 1, 1, pfx, pfy);
                    g_path_is_hover = 0;
                    g_subset_plot[split_orig_sel].gen = split_orig_gen;
                    g_subset_plot[split_orig_sel].mask = split_orig_mask;
                    g_subset_plot[split_orig_sel].hostile = (uint8_t)(ordered_hostile ? 1u : 0u);
                    g_subset_plot[split_orig_sel].tx = (uint16_t)tx;
                    g_subset_plot[split_orig_sel].ty = (uint16_t)ty;
                    snprintf(g_ui_banner, sizeof(g_ui_banner), "EXPLORATION DEFERRED UNTIL NEXT TURN");
                    g_ui_banner_until = SDL_GetTicks() + 2500u;
                    realmrun_redraw_mark_all(rd);
                } else {
                    hud->path_len = 0;
                    hud->path_start = 0;
                    hud->path_tiers_explicit = 0u;
                    g_path_is_hover = 0;
                    g_path_gen = 0u;
                    sdl_clear_subset_plot(split_orig_sel);
                }
            }
            return;
        }
    }
    if (!g_march.active && hud->selected_stack_index >= 0 &&
        hud->selected_stack_index < REALMRUN_STACK_POOL)
        hud->stack_anim[hud->selected_stack_index] = 3u;
    realmrun_redraw_mark_all(rd);
}

static void sdl_move_selected_stack_to(sdl_surface *surf,
                                       realmrun_frontend_session *fs,
                                       realmrun_hud_view_model *hud,
                                       realmrun_redraw *rd,
                                       int map_dst_x, int map_dst_y,
                                       int tx, int ty)
{
    int dms = sdl_step_delay_ms();
    int preview_first = (surf && surf->fb && dms > 0) ? 1 : 0;
    sdl_move_selected_stack_to_ex(surf, fs, hud, rd, map_dst_x, map_dst_y, tx, ty,
                                  preview_first, preview_first, -1, -1, (int)REALMRUN_HUD_PATH_CAP * 9,
                                  NULL, 0, 0, 0, 0u, 0u);
}

static void sdl_tick_active_march(sdl_surface *surf,
                                  realmrun_frontend_session *fs,
                                  realmrun_hud_view_model *hud,
                                  realmrun_redraw *rd)
{
    if (!g_march.active) return;
    if (!fs || !fs->opened || !fs->scene.map || !hud || !rd ||
        is_session_map_blocked(fs, hud) ||
        hud->selected_stack_index != g_march.stack_idx ||
        g_march.stack_idx < 0 || g_march.stack_idx >= REALMRUN_STACK_POOL ||
        fs->session.game.turn != g_march.turn ||
        fs->session.game.current != g_march.side ||
        g_march.steps_remaining <= 0) {
        sdl_cancel_march(fs, hud, rd);
        return;
    }
    const realmrun_stack_pool *st = &fs->session.game.stacks;
    const realmrun_stack *sel = realmrun_stack_at_const(st, g_march.stack_idx);
    if (!sel || !sel->used || sel->side != g_march.side || sel->count <= 0 ||
        st->slot_gen[g_march.stack_idx] != g_march.stack_gen ||
        !(g_march.subset_mask
            ? (sdl_has_selected_subset(sel, hud) &&
               hud->sidebar_unit_sel_mask == g_march.subset_mask)
            : !sdl_has_selected_subset(sel, hud))) {
        sdl_cancel_march(fs, hud, rd);
        return;
    }
    if (!SDL_TICKS_PASSED(SDL_GetTicks(), g_march.next_tick))
        return;
    int dest_x = g_march.dest_x;
    int dest_y = g_march.dest_y;
    int mdx = g_march.map_dst_x;
    int mdy = g_march.map_dst_y;
    int rem = g_march.steps_remaining;
    size_t cpos = g_march.path_pos;
    size_t clen = (g_march.path_len > cpos) ? (g_march.path_len - cpos) : 0u;
    int creplans = g_march.replans;
    int chostile = g_march.ordered_hostile != 0u;
    int cdestvis = g_march.dest_was_visible != 0u;
    uint64_t cepoch = g_march.world_epoch;
    uint64_t cdhash = g_march.defer_hash;
    int midx = g_march.stack_idx;
    uint64_t mgen = g_march.stack_gen;
    int was_preview = g_march.preview_pending;
    int prev_x = (int)sel->x, prev_y = (int)sel->y;
    sdl_reset_march();
    sdl_move_selected_stack_to_ex(surf, fs, hud, rd, mdx, mdy, dest_x, dest_y,
                                  1, 0, chostile, cdestvis, rem,
                                  (clen >= 2 ? (g_march.path + cpos) : NULL),
                                  cpos, clen, creplans, cepoch, cdhash);
    if (!g_march.active) {
        if (was_preview && midx >= 0 && midx < REALMRUN_STACK_POOL &&
            hud->selected_stack_index == midx && st->slot_gen[midx] == mgen) {
            const realmrun_stack *after = realmrun_stack_at_const(st, midx);
            if (after && after->used && (int)after->x == prev_x && (int)after->y == prev_y) {
                (void)sdl_restore_saved_goal_path(fs, hud);
            }
        }
        if (midx >= 0 && midx < REALMRUN_STACK_POOL && st->slot_gen[midx] == mgen)
            hud->stack_anim[midx] = 3u;
        if (hud->selected_stack_index >= 0 && hud->selected_stack_index < REALMRUN_STACK_POOL)
            hud->stack_anim[hud->selected_stack_index] = 3u;
        realmrun_redraw_mark_all(rd);
    }
}

static void sdl_handle_session_click(sdl_surface *surf,
                                     realmrun_sdl_loop_opts *opts,
                                     realmrun_hud_view_model *hud,
                                     realmrun_redraw *rd,
                                     int framed_hud,
                                     int map_dst_x, int map_dst_y,
                                     int map_view_w, int map_view_h,
                                     int map_blocked, int modal_open,
                                     int banner_or_modals, int net_wait_remote,
                                     int is_touch, /* 0 = mouse, 1 = touch, 2 = gamepad */
                                     int gx, int gy,
                                     realmrun_hud_action *out_hud_act)
{
    sdl_compact_defers(opts ? opts->session : NULL);
    if (!opts || !opts->session || !hud || !rd || !out_hud_act)
        return;
    if (is_touch && framed_hud && !map_blocked &&
        gx >= 526 && gx < 640 && gy >= 129 && gy < 177) {
        if (gx < 530) gx = 530;
        if (gx > 637) gx = 637;
        if (gy < 133) gy = 133;
        if (gy > 172) gy = 172;
    }
    if (modal_open) {
        int dx = REALMRUN_HUD_DLG_SMAL_X;
        int dy = REALMRUN_HUD_DLG_SMAL_Y;
        const SDL_Point click = {gx, gy};
        const int button_h = hud->but_med_art && hud->but_med_art->pixels &&
            hud->but_med_art->width >= 138 && hud->but_med_art->height >= 66 ? 33 : 26;
        if (hud->dialog.kind == REALMRUN_HUD_MODAL_VICTORY ||
            hud->dialog.kind == REALMRUN_HUD_MODAL_RUIN_RESULT ||
            hud->dialog.kind == REALMRUN_HUD_MODAL_QUEST_DONE) {
            if (gx >= dx && gx < dx + REALMRUN_HUD_DLG_SMAL_W &&
                gy >= dy && gy < dy + REALMRUN_HUD_DLG_SMAL_H) {
                *out_hud_act = REALMRUN_HUD_ACT_CONFIRM;
            }
        } else if (hud->dialog.kind == REALMRUN_HUD_MODAL_HERO_DEATH) {
            int kx = REALMRUN_HUD_DLG_DETH_X;
            int ky = REALMRUN_HUD_DLG_DETH_Y;
            if (gx >= kx && gx < kx + REALMRUN_HUD_DLG_DETH_W &&
                gy >= ky && gy < ky + REALMRUN_HUD_DLG_DETH_H) {
                *out_hud_act = REALMRUN_HUD_ACT_CONFIRM;
            }
        } else if (hud->dialog.kind == REALMRUN_HUD_MODAL_ITEM_PICKUP) {
            int ix = REALMRUN_HUD_DLG_IPOP_X;
            int iy = REALMRUN_HUD_DLG_IPOP_Y;
            if (gx >= ix && gx < ix + REALMRUN_HUD_DLG_IPOP_W &&
                gy >= iy && gy < iy + REALMRUN_HUD_DLG_IPOP_H) {
                *out_hud_act = REALMRUN_HUD_ACT_CONFIRM;
            }
        } else if (hud->dialog.kind == REALMRUN_HUD_MODAL_HERO_OFFER) {
            int hx = REALMRUN_HUD_DLG_HINF_X;
            int hy = REALMRUN_HUD_DLG_HINF_Y;
            if (gy >= hy + 216 && gy <= hy + 266) {
                if (gx >= hx + 48 && gx <= hx + 174) {
                    hud->dialog.selected_button = 0;
                    *out_hud_act = REALMRUN_HUD_ACT_CONFIRM;
                } else if (gx >= hx + 206 && gx <= hx + 336) {
                    hud->dialog.selected_button = 1;
                    *out_hud_act = REALMRUN_HUD_ACT_CONFIRM;
                }
            }
        } else if (hud->dialog.kind == REALMRUN_HUD_MODAL_HERO_LEVELUP) {
            int ax = REALMRUN_HUD_DLG_ABIL_X;
            int ay = REALMRUN_HUD_DLG_ABIL_Y;
            for (int sl = 0; sl < REALMRUN_HERO_LEVELS; sl++) {
                int col = sl / 5;
                int row = sl % 5;
                int nx = ax + (col == 0 ? 41 : 274);
                int ry = ay + 234 + row * 22;
                if (gx >= nx && gx < nx + 196 && gy >= ry && gy < ry + 22) {
                    if (hud->dialog.selected_slot == sl) {
                        hud->dialog.selected_button = 0;
                        *out_hud_act = REALMRUN_HUD_ACT_CONFIRM;
                    } else {
                        hud->dialog.selected_slot = sl;
                        hud->dialog.selected_button = 0;
                        realmrun_redraw_mark_all(rd);
                    }
                    return;
                }
            }
            if (gy >= ay + 174 && gy <= ay + 218) {
                if (gx >= ax + 190 && gx <= ax + 306) {
                    hud->dialog.selected_button = 0;
                    *out_hud_act = REALMRUN_HUD_ACT_CONFIRM;
                } else if (gx >= ax + 330 && gx <= ax + 446) {
                    hud->dialog.selected_button = 1;
                    *out_hud_act = REALMRUN_HUD_ACT_CONFIRM;
                }
            }
        } else if (hud->dialog.kind == REALMRUN_HUD_MODAL_HERO_INFO) {
            int hx = REALMRUN_HUD_DLG_HINF_X;
            int hy = REALMRUN_HUD_DLG_HINF_Y;
            if (gx >= hx + 68 && gx <= hx + 122 && gy >= hy + 48 && gy <= hy + 102) {
                *out_hud_act = REALMRUN_HUD_ACT_CYCLE_HERO;
                return;
            }
            int cur_s = opts->session->session.game.current;
            int act_hid = -1;
            (void)realmrun_frontend_active_hero_const(opts->session, cur_s, &act_hid, NULL);
            if (act_hid >= 0 &&
                realmrun_frontend_companion_hero_on_tile(opts->session, cur_s, act_hid) >= 0) {
                const SDL_Rect tr = {hx + 145, hy + 184, 96, 22};
                if (SDL_PointInRect(&click, &tr)) {
                    hud->dialog.selected_button = 4;
                    *out_hud_act = REALMRUN_HUD_ACT_CONFIRM;
                    return;
                }
            }
            for (int sl = 0; sl < REALMRUN_ITEM_SLOTS; sl++) {
                int sx = hx + 76 + sl * 60;
                int sy = hy + 114;
                if (gx >= sx && gx < sx + 44 && gy >= sy && gy < sy + 44) {
                    hud->dialog.selected_slot = sl;
                    realmrun_redraw_mark_all(rd);
                    return;
                }
            }
            if (gy >= hy + 206 && gy <= hy + 252) {
                if (opts->session->opt_quests_off) {
                    if (gx >= hx + 20 && gx <= hx + 130) {
                        hud->dialog.selected_button = 0;
                        *out_hud_act = REALMRUN_HUD_ACT_CONFIRM;
                    } else if (gx >= hx + 135 && gx <= hx + 245) {
                        hud->dialog.selected_button = 2;
                        *out_hud_act = REALMRUN_HUD_ACT_CONFIRM;
                    } else if (gx >= hx + 250 && gx <= hx + 360) {
                        hud->dialog.selected_button = 1;
                        *out_hud_act = REALMRUN_HUD_ACT_CONFIRM;
                    }
                } else {
                    if (gx >= hx + 22 && gx <= hx + 106) {
                        hud->dialog.selected_button = 0;
                        *out_hud_act = REALMRUN_HUD_ACT_CONFIRM;
                    } else if (gx >= hx + 108 && gx <= hx + 190) {
                        hud->dialog.selected_button = 2;
                        *out_hud_act = REALMRUN_HUD_ACT_CONFIRM;
                    } else if (gx >= hx + 192 && gx <= hx + 274) {
                        hud->dialog.selected_button = 3;
                        *out_hud_act = REALMRUN_HUD_ACT_CONFIRM;
                    } else if (gx >= hx + 276 && gx <= hx + 360) {
                        hud->dialog.selected_button = 1;
                        *out_hud_act = REALMRUN_HUD_ACT_CONFIRM;
                    }
                }
            }
        } else if (hud->dialog.kind == REALMRUN_HUD_MODAL_QUEST) {
            int cur_s = opts->session->session.game.current;
            int qslot = realmrun_frontend_active_quest_slot(opts->session, cur_s);
            if (qslot < 0) {
                if (gx >= dx + 128 && gx <= dx + 332 && gy >= dy + 96 && gy <= dy + 138) {
                    *out_hud_act = REALMRUN_HUD_ACT_RIGHT;
                    return;
                }
                if (gy >= dy + 195 && gy <= dy + 250) {
                    if (gx >= dx + 24 && gx <= dx + 176) {
                        hud->dialog.selected_button = 0;
                        *out_hud_act = REALMRUN_HUD_ACT_CONFIRM;
                    } else if (gx >= dx + 180 && gx <= dx + 333) {
                        hud->dialog.selected_button = 1;
                        *out_hud_act = REALMRUN_HUD_ACT_CONFIRM;
                    }
                }
            } else if (gy >= dy + 202 && gy <= dy + 248) {
                if (gx >= dx + 14 && gx <= dx + 120) {
                    hud->dialog.selected_button = 0;
                    *out_hud_act = REALMRUN_HUD_ACT_CONFIRM;
                } else if (gx >= dx + 125 && gx <= dx + 231) {
                    hud->dialog.selected_button = 1;
                    *out_hud_act = REALMRUN_HUD_ACT_CONFIRM;
                } else if (gx >= dx + 236 && gx <= dx + 342) {
                    hud->dialog.selected_button = 2;
                    *out_hud_act = REALMRUN_HUD_ACT_CONFIRM;
                }
            }
        } else if (hud->dialog.kind == REALMRUN_HUD_MODAL_OPTIONS) {
            int ox = REALMRUN_HUD_DLG_MED_X;
            int oy = REALMRUN_HUD_DLG_MED_Y;
            int rows = hud->dialog.options_page ? REALMRUN_HUD_OPT_ROW_COUNT : REALMRUN_HUD_OPT_AUDIO_ROWS;
            int row_y = oy + REALMRUN_HUD_OPT_ROW_Y;
            if (gy >= oy + 40 && gy < oy + 62) {
                if ((gx >= ox + 30 && gx < ox + 258) ||
                    (gx >= ox + 260 && gx < ox + 488)) {
                    hud->dialog.options_page = gx >= ox + 260;
                    hud->dialog.selected_slot = 0;
                    realmrun_redraw_mark_all(rd);
                    return;
                }
            } else if (gx >= ox + 24 && gx < ox + REALMRUN_HUD_DLG_MED_W - 24 &&
                       gy >= row_y && gy < row_y + rows * REALMRUN_HUD_OPT_ROW_H) {
                int r = (gy - row_y) / REALMRUN_HUD_OPT_ROW_H;
                if (r >= 0 && r < REALMRUN_HUD_OPT_ROW_COUNT) {
                    hud->dialog.selected_slot = r;
                    if (hud->dialog.options_page == 0 && r < 3 && gx >= ox + 240 && gx <= ox + 400) {
                        realmrun_options *opt = &g_active_options;
                        int pct = ((gx - (ox + 244)) * 100 + 75) / 150;
                        pct = ((pct + 5) / 10) * 10;
                        if (pct < 0) pct = 0;
                        if (pct > 100) pct = 100;
                        if (r == 0) opt->master_vol = pct;
                        else if (r == 1) opt->sfx_vol = pct;
                        else opt->music_vol = pct;
                        realmrun_options_clamp(opt);
                        sdl_sync_live_options(opts, opts->session, 1);
                        realmrun_redraw_mark_all(rd);
                    } else {
                        *out_hud_act = REALMRUN_HUD_ACT_RIGHT;
                    }
                    return;
                }
            } else if (gy >= oy + 306 && gy < oy + 350) {
                if (gx >= ox + 64 && gx < ox + 210) {
                    hud->dialog.selected_button = 1;
                    *out_hud_act = REALMRUN_HUD_ACT_CONFIRM;
                } else if (gx >= ox + 308 && gx < ox + 454) {
                    hud->dialog.selected_button = 0;
                    *out_hud_act = REALMRUN_HUD_ACT_CONFIRM;
                }
            }
        } else if (hud->dialog.kind == REALMRUN_HUD_MODAL_DIPLO) {
            for (int i = 0; i < hud->dialog.eligible_count; i++) {
                const SDL_Rect row = {28, 84 + i * 38, 328, 34};
                if (SDL_PointInRect(&click, &row)) {
                    hud->dialog.eligible_index = i;
                    hud->dialog.diplo_sel_side = hud->dialog.eligible_targets[i];
                    hud->dialog.target_side = hud->dialog.diplo_sel_side;
                    sdl_sfx_trigger(g_loop_audio, REALMRUN_SFX_UI_CLICK);
                    realmrun_redraw_mark_all(rd);
                    return;
                }
            }
            static const SDL_Rect btn_rects[5] = {
                {378, 292, 112, 28}, {496, 292, 112, 28},
                {378, 328, 112, 28}, {496, 328, 112, 28},
                {437, 396, 112, 28}
            };
            for (int b = 0; b < 5; b++) {
                if (SDL_PointInRect(&click, &btn_rects[b])) {
                    hud->dialog.selected_button = b;
                    *out_hud_act = REALMRUN_HUD_ACT_CONFIRM;
                    return;
                }
            }
            return;
        } else if (hud->dialog.kind == REALMRUN_HUD_MODAL_CITY_REPORT) {
            int rx0 = REALMRUN_HUD_REPORT_MODAL_X;
            int ry0 = REALMRUN_HUD_REPORT_MODAL_Y;
            if (gy >= ry0 + 378 && gy < ry0 + 420) {
                if (gx >= rx0 + 60 && gx < rx0 + 206) {
                    hud->dialog.selected_button = 1;
                    *out_hud_act = REALMRUN_HUD_ACT_CONFIRM;
                } else if (gx >= rx0 + 426 && gx < rx0 + 572) {
                    hud->dialog.selected_button = 0;
                    *out_hud_act = REALMRUN_HUD_ACT_CONFIRM;
                }
            }
            if (gx >= rx0 + 268 && gx < rx0 + 410 && gy >= ry0 + 356 && gy < ry0 + 408) {
                if (hud->dialog.report_kind == REALMRUN_REPORT_CITY ||
                    hud->dialog.report_kind == REALMRUN_REPORT_ARMY ||
                    hud->dialog.report_kind == REALMRUN_REPORT_GOLD ||
                    hud->dialog.report_kind == REALMRUN_REPORT_WINNING) {
                    hud->dialog.report_history_mode = (gy < ry0 + 382) ? 1 : 0;
                    realmrun_redraw_mark_all(rd);
                }
                return;
            }
            /* Click minimap inside FRAME200.PCX to pan tactical camera */
            if (opts->session->scene.map &&
                gx >= rx0 + 38 && gx < rx0 + 226 &&
                gy >= ry0 + 104 && gy < ry0 + 358) {
                const realmrun_map *rm = opts->session->scene.map;
                int tx = ((gx - (rx0 + 38)) * (int)rm->width) / 188;
                int ty = ((gy - (ry0 + 104)) * (int)rm->height) / 254;
                int tpx = (int)(opts->session->view.tile_px > 0 ? opts->session->view.tile_px : 48u);
                int cx = tx * tpx - map_view_w / 2 + tpx / 2;
                int cy = ty * tpx - map_view_h / 2 + tpx / 2;
                (void)realmrun_frontend_session_scroll(
                    opts->session, cx - (int)opts->session->view.scroll_x,
                    cy - (int)opts->session->view.scroll_y);
                realmrun_redraw_mark_all(rd);
                return;
            }
            /* Click production row to jump camera to that owned city */
            if (hud->dialog.report_history_mode == 0 &&
                hud->dialog.report_kind == REALMRUN_REPORT_PROD &&
                gx >= rx0 + 252 && gx < rx0 + 590 &&
                gy >= ry0 + 116 && gy < ry0 + 332) {
                int rclick = (gy - (ry0 + 116)) / 19;
                const realmrun_game *gg = &opts->session->session.game;
                int cur_s = gg->current;
                int seen = 0, target_row = hud->dialog.report_scroll + rclick;
                for (int ci = 0; ci < gg->cities.count; ci++) {
                    const realmrun_city *cc = &gg->cities.cities[ci];
                    if (cc->razed || cc->side != cur_s) continue;
                    if (seen++ == target_row) {
                        int tpx = (int)(opts->session->view.tile_px > 0 ? opts->session->view.tile_px : 48u);
                        int cx = (int)cc->x * tpx - map_view_w / 2 + tpx / 2;
                        int cy = (int)cc->y * tpx - map_view_h / 2 + tpx / 2;
                        (void)realmrun_frontend_session_scroll(
                            opts->session, cx - (int)opts->session->view.scroll_x,
                            cy - (int)opts->session->view.scroll_y);
                        realmrun_redraw_mark_all(rd);
                        return;
                    }
                }
            }
        } else if (hud->dialog.kind == REALMRUN_HUD_MODAL_CITY_OPS) {
            const realmrun_city *city = realmrun_city_at_const(
                &opts->session->session.game.cities, hud->dialog.city_index);
            const int big_mode = (hud->dlg_big_art && hud->dlg_big_art->pixels) ||
                                 hud->dialog.city_ops_mode != 0 || (city && city->razed);
            if (big_mode) {
                if (hud->dialog.city_ops_mode == 1 || hud->dialog.city_ops_mode == 2) {
                    const SDL_Rect prev = {36, 404, 90, 28}, next = {136, 404, 90, 28},
                                   back = {494, 404, 110, 28};
                    if (SDL_PointInRect(&click, &back)) {
                        *out_hud_act = REALMRUN_HUD_ACT_BACK;
                        return;
                    }
                    const int hit_prev = SDL_PointInRect(&click, &prev);
                    const int hit_next = SDL_PointInRect(&click, &next);
                    int row = -1;
                    if (!hit_prev && !hit_next) {
                        for (int r = 0; r < 8; ++r) {
                            const SDL_Rect rr = {36, 88 + r * 36, 568, 32};
                            if (SDL_PointInRect(&click, &rr)) {
                                row = r;
                                break;
                            }
                        }
                        if (row < 0) return;
                    }

                    const realmrun_game *g = &opts->session->session.game;
                    const int is_vector = hud->dialog.city_ops_mode == 2;
                    const char *tags[128];
                    int arm_indices[128];
                    int total = is_vector ? 1 : 0;
                    for (int i = 0; city && i < g->cities.count && (is_vector || total < 128); ++i) {
                        const realmrun_city *other = &g->cities.cities[i];
                        if (other == city || other->razed || other->side != city->side) continue;
                        if (is_vector) {
                            ++total;
                            continue;
                        }
                        for (int s = 0; s < other->prod_count && s < REALMRUN_CITY_PROD_SLOTS &&
                             total < 128; ++s) {
                            const char *tag = other->prod[s];
                            if (!tag[0] || memchr(tag, '\0', sizeof(other->prod[s])) == NULL) continue;
                            int ai = -1;
                            for (size_t k = 0; g->arms && k < g->arm_count; ++k) {
                                if ((g->arms[k].id[0] && !strcasecmp(g->arms[k].id, tag)) ||
                                    (g->arms[k].name[0] && !strcasecmp(g->arms[k].name, tag))) {
                                    ai = (int)k;
                                    break;
                                }
                            }
                            realmrun_unit_spec spec;
                            realmrun_game_unit_spec(g, tag, 0, &spec);
                            if (spec.move_type == REALMRUN_MOVE_NAVAL) continue;
                            unsigned cost = spec.gold_cost, turns = spec.build_turns;
                            if (ai >= 0) {
                                const realmrun_arm *arm = &g->arms[ai];
                                cost = (unsigned)arm->raw[REALMRUN_ARM_OFF_COST] |
                                       ((unsigned)arm->raw[REALMRUN_ARM_OFF_COST + 1] << 8);
                                turns = arm->stats[REALMRUN_ARM_STAT_BUILD];
                            }
                            if (cost < 1 || cost > 500 || turns < 1 || turns > 3) continue;
                            int duplicate = 0;
                            for (int p = 0; p < city->prod_count && p < REALMRUN_CITY_PROD_SLOTS && !duplicate; ++p) {
                                if (!city->prod[p][0] ||
                                    memchr(city->prod[p], '\0', sizeof(city->prod[p])) == NULL) continue;
                                duplicate = !strcasecmp(tag, city->prod[p]);
                                if (!duplicate && ai >= 0) {
                                    const realmrun_arm *arm = &g->arms[ai];
                                    duplicate = (arm->id[0] && !strcasecmp(arm->id, city->prod[p])) ||
                                                (arm->name[0] && !strcasecmp(arm->name, city->prod[p]));
                                }
                            }
                            for (int p = 0; p < total && !duplicate; ++p) {
                                duplicate = (ai >= 0 && arm_indices[p] == ai) ||
                                            !strcasecmp(tag, tags[p]);
                            }
                            if (!duplicate) {
                                tags[total] = tag;
                                arm_indices[total] = ai;
                                ++total;
                            }
                        }
                    }
                    if (hit_prev) {
                        if (total > 8) *out_hud_act = REALMRUN_HUD_ACT_LEFT;
                    } else if (hit_next) {
                        if (total > 8) *out_hud_act = REALMRUN_HUD_ACT_RIGHT;
                    } else {
                        const int idx = (hud->dialog.city_ops_scroll / 8) * 8 + row;
                        if (idx < 0 || idx >= total) return;
                        if (hud->dialog.selected_slot == idx) {
                            *out_hud_act = REALMRUN_HUD_ACT_CONFIRM;
                        } else {
                            hud->dialog.selected_slot = idx;
                            realmrun_redraw_mark_all(rd);
                        }
                    }
                } else if (hud->dialog.city_ops_mode == 3) {
                    const SDL_Rect b0 = {180, 340, 130, 32}, b1 = {330, 340, 130, 32};
                    if (SDL_PointInRect(&click, &b0)) {
                        hud->dialog.selected_button = 0;
                        *out_hud_act = REALMRUN_HUD_ACT_CONFIRM;
                    } else if (SDL_PointInRect(&click, &b1)) {
                        hud->dialog.selected_button = 1;
                        *out_hud_act = REALMRUN_HUD_ACT_CONFIRM;
                    }
                } else if (city && city->razed) {
                    const SDL_Rect b0 = {170, 320, 140, 32}, b1 = {330, 320, 140, 32};
                    if (SDL_PointInRect(&click, &b0)) {
                        hud->dialog.selected_button = 0;
                        *out_hud_act = REALMRUN_HUD_ACT_CONFIRM;
                    } else if (SDL_PointInRect(&click, &b1)) {
                        hud->dialog.selected_button = 1;
                        *out_hud_act = REALMRUN_HUD_ACT_CONFIRM;
                    }
                } else {
                    for (int i = 0; i < REALMRUN_CITY_PROD_SLOTS; ++i) {
                        const SDL_Rect sr = {28, 88 + i * 72, 340, 64};
                        if (city && i < city->prod_count && SDL_PointInRect(&click, &sr)) {
                            if (hud->dialog.selected_slot == i) {
                                *out_hud_act = REALMRUN_HUD_ACT_CONFIRM;
                            } else {
                                hud->dialog.selected_slot = i;
                                realmrun_redraw_mark_all(rd);
                            }
                            break;
                        }
                    }
                    static const int by[6] = {96, 138, 180, 222, 264, 396};
                    for (int b = 0; b < 6; ++b) {
                        const SDL_Rect br = {388, by[b], 210, 34};
                        if (SDL_PointInRect(&click, &br)) {
                            hud->dialog.selected_slot = -1;
                            hud->dialog.selected_button = b;
                            *out_hud_act = REALMRUN_HUD_ACT_CONFIRM;
                            break;
                        }
                    }
                }
            } else {
                const SDL_Rect close = {dx + 185, dy + 216, 138, button_h};
                if (SDL_PointInRect(&click, &close)) {
                    *out_hud_act = REALMRUN_HUD_ACT_BACK;
                } else if (city) {
                    int row_step = city->prod_count >= 4 ? 12 : 13;
                    int row_count = city->prod_count + 5;
                    const SDL_Rect rows = {dx + 48, dy + 74, REALMRUN_HUD_DLG_SMAL_W - 80,
                                           row_count * row_step};
                    if (SDL_PointInRect(&click, &rows)) {
                        int row = (gy - rows.y) / row_step;
                        if (row >= 0 && row < row_count) {
                        if (hud->dialog.selected_slot == row) {
                            *out_hud_act = REALMRUN_HUD_ACT_CONFIRM;
                        } else {
                            hud->dialog.selected_slot = row;
                            realmrun_redraw_mark_all(rd);
                        }
                        }
                    }
                }
            }
            return;
        } else if (hud->dialog.kind == REALMRUN_HUD_MODAL_SAGE) {
            for (int b = 0; b < 5; b++) {
                const SDL_Rect br = {252, 136 + b * 30, 232, 26};
                if (SDL_PointInRect(&click, &br)) {
                    hud->dialog.selected_button = b;
                    *out_hud_act = REALMRUN_HUD_ACT_CONFIRM;
                    return;
                }
            }
            return;
        } else if (hud->dialog.kind == REALMRUN_HUD_MODAL_INSPECT ||
                   hud->dialog.kind == REALMRUN_HUD_MODAL_HELP) {
            *out_hud_act = REALMRUN_HUD_ACT_BACK;
            return;
        } else if (hud->dialog.kind == REALMRUN_HUD_MODAL_CITY_CAPTURE ||
                   hud->dialog.kind == REALMRUN_HUD_MODAL_SPLIT ||
                   hud->dialog.kind == REALMRUN_HUD_MODAL_SPELLBOOK) {
            int first_button = 0;
            int button_count = 2;
            int button_y = dy + 206;
            if (hud->dialog.kind == REALMRUN_HUD_MODAL_CITY_CAPTURE) {
                button_count = 4;
                button_y = dy + 170;
            } else if (hud->dialog.kind == REALMRUN_HUD_MODAL_SPLIT) {
                const SDL_Rect less = {dx + 194, dy + 98, 24, 20};
                const SDL_Rect more = {dx + 258, dy + 98, 24, 20};
                if (SDL_PointInRect(&click, &less) || SDL_PointInRect(&click, &more)) {
                    hud->dialog.selected_button = 0;
                    *out_hud_act = gx < more.x ? REALMRUN_HUD_ACT_LEFT : REALMRUN_HUD_ACT_RIGHT;
                    return;
                }
            } else {
                const realmrun_hero *hero = realmrun_frontend_active_hero_const(
                    opts->session, opts->session->session.game.current, NULL, NULL);
                int spell_count = (int)realmrun_hero_spell_count(hero);
                const SDL_Rect rows = {dx + 32, dy + 76, REALMRUN_HUD_DLG_SMAL_W - 64,
                                       spell_count * 11};
                if (SDL_PointInRect(&click, &rows)) {
                    int slot = (gy - rows.y) / 11;
                    hud->dialog.selected_button = 0;
                    if (hud->dialog.selected_slot == slot) {
                        *out_hud_act = REALMRUN_HUD_ACT_CONFIRM;
                    } else {
                        hud->dialog.selected_slot = slot;
                        realmrun_redraw_mark_all(rd);
                    }
                    return;
                }
                if (spell_count == 0)
                    first_button = 1;
            }
            for (int i = first_button; i < button_count; i++) {
                const SDL_Rect button = {dx + 34 + (i % 2) * 151,
                                         button_y + (i / 2) * 40, 138, button_h};
                if (SDL_PointInRect(&click, &button)) {
                    hud->dialog.selected_button = i;
                    *out_hud_act = REALMRUN_HUD_ACT_CONFIRM;
                    return;
                }
            }
        } else if ((!hud->dlg_smal_art || !hud->dlg_smal_art->pixels ||
                    hud->dlg_smal_art->width < REALMRUN_HUD_DLG_SMAL_W ||
                    hud->dlg_smal_art->height < REALMRUN_HUD_DLG_SMAL_H) &&
                   (hud->dialog.kind == REALMRUN_HUD_MODAL_INCOMING_PEACE ||
                    hud->dialog.kind == REALMRUN_HUD_MODAL_OFFER_PEACE ||
                    hud->dialog.kind == REALMRUN_HUD_MODAL_OFFER_BRIBE ||
                    hud->dialog.kind == REALMRUN_HUD_MODAL_SEARCH_RUIN)) {
            SDL_Rect buttons[2] = {0};
            if (hud->dialog.kind == REALMRUN_HUD_MODAL_INCOMING_PEACE) {
                dx = REALMRUN_HUD_INCOMING_MODAL_X;
                dy = REALMRUN_HUD_INCOMING_MODAL_Y + 106;
                buttons[0] = (SDL_Rect){dx + 30, dy, 110, 24};
                buttons[1] = (SDL_Rect){dx + 180, dy, 110, 24};
            } else if (hud->dialog.kind == REALMRUN_HUD_MODAL_OFFER_PEACE) {
                dx = REALMRUN_HUD_OFFER_MODAL_X;
                dy = REALMRUN_HUD_OFFER_MODAL_Y + 92;
                buttons[0] = (SDL_Rect){dx + 20, dy, 100, 24};
                buttons[1] = (SDL_Rect){dx + 160, dy, 100, 24};
            } else if (hud->dialog.kind == REALMRUN_HUD_MODAL_OFFER_BRIBE) {
                dx = REALMRUN_HUD_BRIBE_MODAL_X + (REALMRUN_HUD_BRIBE_MODAL_W - 110) / 2;
                dy = REALMRUN_HUD_BRIBE_MODAL_Y + REALMRUN_HUD_BRIBE_MODAL_H - 36;
                buttons[0] = (SDL_Rect){dx, dy, 110, 24};
            } else {
                dx = REALMRUN_HUD_RUIN_MODAL_X;
                dy = REALMRUN_HUD_RUIN_MODAL_Y + REALMRUN_HUD_RUIN_MODAL_H - 36;
                buttons[0] = (SDL_Rect){dx + 16, dy, 110, 24};
                buttons[1] = (SDL_Rect){dx + REALMRUN_HUD_RUIN_MODAL_W - 126, dy, 110, 24};
            }
            for (int i = 0; i < 2; i++) {
                if (SDL_PointInRect(&click, &buttons[i])) {
                    hud->dialog.selected_button = i;
                    *out_hud_act = REALMRUN_HUD_ACT_CONFIRM;
                    return;
                }
            }
        } else if (gy >= dy + 195 && gy <= dy + 250) {
            if (gx >= dx + 24 && gx <= dx + 176) {
                hud->dialog.selected_button = 0;
                *out_hud_act = REALMRUN_HUD_ACT_CONFIRM;
            } else if (gx >= dx + 180 && gx <= dx + 333) {
                hud->dialog.selected_button = 1;
                *out_hud_act = (hud->dialog.kind == REALMRUN_HUD_MODAL_OFFER_BRIBE)
                                   ? REALMRUN_HUD_ACT_BACK
                                   : REALMRUN_HUD_ACT_CONFIRM;
            }
        }
    } else if (banner_or_modals && !modal_open) {
        *out_hud_act = REALMRUN_HUD_ACT_CONFIRM;
    } else if (framed_hud && gx >= 56 && gx < 190 && gy >= 14 && gy <= 36) {
        *out_hud_act = REALMRUN_HUD_ACT_OPEN_REPORT;
    } else if (framed_hud && gx >= 350 && gx < 500 && gy >= 12 && gy <= 38) {
        *out_hud_act = REALMRUN_HUD_ACT_OPEN_OPTIONS;
    } else if (framed_hud && gy >= 445 && gy < 480 && gx >= 296 && gx < 490) {
        /* Bottom status bar action buttons: [S]RUIN  [P]PEACE  [SPC]TURN */
        if (gx < 348) {
            *out_hud_act = REALMRUN_HUD_ACT_SEARCH_RUIN;
        } else if (gx < 402) {
            *out_hud_act = REALMRUN_HUD_ACT_OPEN_PEACE;
        } else {
            *out_hud_act = REALMRUN_HUD_ACT_END_TURN;
        }
    } else if (framed_hud &&
               gx >= REALMRUN_HUD_MINIMAP_X &&
               gx <  REALMRUN_HUD_MINIMAP_X + REALMRUN_HUD_MINIMAP_W &&
               gy >= REALMRUN_HUD_MINIMAP_Y &&
               gy <  REALMRUN_HUD_MINIMAP_Y + REALMRUN_HUD_MINIMAP_H &&
               opts->session->scene.map) {
        int mw = (int)opts->session->scene.map->width;
        int mh = (int)opts->session->scene.map->height;
        int tp = (int)(opts->session->view.tile_px ? opts->session->view.tile_px : 48u);
        int cx = (REALMRUN_HUD_MINIMAP_W > 1
                      ? ((gx - REALMRUN_HUD_MINIMAP_X) * (mw * tp)) / (REALMRUN_HUD_MINIMAP_W - 1)
                      : 0) - map_view_w / 2;
        int cy = (REALMRUN_HUD_MINIMAP_H > 1
                      ? ((gy - REALMRUN_HUD_MINIMAP_Y) * (mh * tp)) / (REALMRUN_HUD_MINIMAP_H - 1)
                      : 0) - map_view_h / 2;
        realmrun_frontend_session_scroll(opts->session,
                                         cx - (int)opts->session->view.scroll_x,
                                         cy - (int)opts->session->view.scroll_y);
        realmrun_redraw_mark_all(rd);
    } else if (framed_hud && gx >= 600 && gx < 638 && gy >= 207 && gy < 240 && !is_session_map_blocked(opts->session, hud)) {
        if (opts->save_path) {
            realmrun_err se = realmrun_frontend_session_save_file(opts->session, opts->save_path);
            snprintf(g_ui_banner, sizeof(g_ui_banner), "%s", se == REALMRUN_OK ? "GAME SAVED" : "SAVE FAILED");
            g_ui_banner_until = SDL_GetTicks() + 2500u;
            realmrun_redraw_mark_all(rd);
        } else {
            *out_hud_act = REALMRUN_HUD_ACT_OPEN_OPTIONS;
        }
    } else if (framed_hud && gx >= 530 && gx < 638 && gy >= 133 && gy < 464 && !map_blocked) {
        int sel = hud->selected_stack_index;
        if (gx >= 611 && gy < 173) {
            *out_hud_act = REALMRUN_HUD_ACT_END_TURN;
        } else if (gy < 153) {
            int had_path = hud->path_len > 0;
            const realmrun_stack_pool *st = &opts->session->session.game.stacks;
            const realmrun_stack *sel_s = realmrun_stack_at_const(st, sel);
            int has_subset = sdl_has_selected_subset(sel_s, hud);
            int subset_plotted = has_subset && !g_path_is_hover &&
                                 sel >= 0 && sel < REALMRUN_STACK_POOL &&
                                 g_subset_plot[sel].gen == st->slot_gen[sel] &&
                                 g_subset_plot[sel].mask == hud->sidebar_unit_sel_mask &&
                                 g_subset_plot[sel].tx != UINT16_MAX;
            if (gx < 557) {
                sdl_cancel_march(opts->session, hud, rd);
                sdl_select_next_unmoved_stack(opts->session, hud);
                realmrun_redraw_mark_all(rd);
            } else if (gx < 584) {
                sdl_cancel_march(opts->session, hud, rd);
                sdl_group_or_cycle_tile_stacks(opts->session, hud);
                realmrun_redraw_mark_all(rd);
            } else if (g_march.active) {
                /* Already marching. */
            } else if (!g_path_is_hover && (!has_subset || subset_plotted) &&
                       sdl_can_march_hud_path(opts->session, hud, sel, rd)) {
                /* Hover previews are transient. March uses committed routes or saved goals. */
                int tx = (int)hud->path_x[hud->path_len - 1];
                int ty = (int)hud->path_y[hud->path_len - 1];
                if (subset_plotted) {
                    tx = g_subset_plot[sel].tx;
                    ty = g_subset_plot[sel].ty;
                } else if (!has_subset && sel >= 0 && sel < REALMRUN_STACK_POOL &&
                    hud->stack_has_goal[sel] && g_goal_gen[sel] != 0u &&
                    g_goal_gen[sel] == opts->session->session.game.stacks.slot_gen[sel]) {
                    tx = hud->stack_goal_x[sel];
                    ty = hud->stack_goal_y[sel];
                }
                sdl_move_selected_stack_to(surf, opts->session, hud, rd,
                                           map_dst_x, map_dst_y, tx, ty);
            } else {
                if (has_subset && sel >= 0 && sel < REALMRUN_STACK_POOL &&
                    g_subset_plot[sel].gen != 0u && g_subset_plot[sel].gen == st->slot_gen[sel] &&
                    g_subset_plot[sel].mask == hud->sidebar_unit_sel_mask &&
                    g_subset_plot[sel].tx != UINT16_MAX && g_subset_plot[sel].ty != UINT16_MAX) {
                    sdl_move_selected_stack_to(surf, opts->session, hud, rd,
                                               map_dst_x, map_dst_y,
                                               g_subset_plot[sel].tx, g_subset_plot[sel].ty);
                    return;
                }
                if (!has_subset && sel >= 0 && sel < REALMRUN_STACK_POOL && hud->stack_has_goal[sel]) {
                    if (g_goal_gen[sel] != 0u &&
                        g_goal_gen[sel] == opts->session->session.game.stacks.slot_gen[sel]) {
                        sdl_move_selected_stack_to(surf, opts->session, hud, rd,
                                                   map_dst_x, map_dst_y,
                                                   hud->stack_goal_x[sel], hud->stack_goal_y[sel]);
                        return;
                    }
                    g_full_touch_gen = 0u;
                    hud->stack_has_goal[sel] = 0u;
                    g_goal_gen[sel] = 0u;
                    realmrun_redraw_mark_all(rd);
                    return;
                }
                if (had_path && hud->path_len == 0) return;
                sdl_cancel_march(opts->session, hud, rd);
                sdl_cycle_selected_stack(opts->session, hud);
                realmrun_redraw_mark_all(rd);
            }
        } else if (gy < 173) {
            if (gx < 557) {
                *out_hud_act = REALMRUN_HUD_ACT_SEARCH_RUIN;
            } else if (gx < 584) {
                sdl_cancel_march(opts->session, hud, rd);
                g_full_touch_gen = 0u;
                realmrun_hud_select_stack(hud, opts->session, -1);
                realmrun_redraw_mark_all(rd);
            } else {
                *out_hud_act = REALMRUN_HUD_ACT_CITY_OPS;
            }
        } else if (gy >= 174 && gy < 207) {
            if (gx < 566) {
                *out_hud_act = REALMRUN_HUD_ACT_OPEN_DIPLO;
            } else if (gx < 600) {
                sdl_cancel_march(opts->session, hud, rd);
                memset(&hud->dialog, 0, sizeof(hud->dialog));
                hud->dialog.kind = REALMRUN_HUD_MODAL_CITY_REPORT;
                hud->dialog.report_kind = REALMRUN_REPORT_RUINS;
                hud->dialog.target_side = opts->session->session.game.current;
                realmrun_redraw_mark_all(rd);
            } else {
                *out_hud_act = REALMRUN_HUD_ACT_OPEN_REPORT;
            }
        } else if (gy >= 207 && gy < 240) {
            if (gx < 566) {
                *out_hud_act = REALMRUN_HUD_ACT_OPEN_HERO;
            } else if (gx < 600) {
                *out_hud_act = REALMRUN_HUD_ACT_OPEN_SPELLBOOK;
            } else {
                *out_hud_act = REALMRUN_HUD_ACT_OPEN_OPTIONS;
            }
        } else if (gy >= 252) {
            int uidx = ((gy - 252) / 53) * 2 + (gx >= 584 ? 1 : 0);
            const realmrun_stack *ssel =
                (sel >= 0 && sel < REALMRUN_STACK_POOL)
                    ? realmrun_stack_at_const(&opts->session->session.game.stacks, sel)
                    : NULL;
            if (ssel && ssel->used && uidx >= 0 && uidx < ssel->count &&
                ssel->count <= REALMRUN_STACK_MAX_UNITS) {
                if (is_touch != 0 && ssel->side >= 0 &&
                    ssel->side < REALMRUN_GAME_MAX_SIDES &&
                    ssel->side == opts->session->session.game.current &&
                    ssel->units[uidx].kind >= REALMRUN_GAME_HERO_KIND_BASE) {
                    int hid = (int)(ssel->units[uidx].kind - REALMRUN_GAME_HERO_KIND_BASE);
                    if (hid >= 0 && hid < REALMRUN_FRONTEND_HERO_POOL &&
                        opts->session->hero_sides[hid] == ssel->side) {
                        opts->session->side_active_hero[ssel->side] = hid;
                        *out_hud_act = REALMRUN_HUD_ACT_OPEN_HERO;
                        return;
                    }
                }
                uint8_t full = (uint8_t)((1u << (unsigned)ssel->count) - 1u);
                uint8_t nxt = (hud->sidebar_unit_sel_mask & full) ^
                              (uint8_t)(1u << (unsigned)uidx);
                if (nxt != 0u) {
                    sdl_cancel_march(opts->session, hud, rd);
                    g_full_touch_gen = 0u;
                    hud->sidebar_unit_sel_mask = nxt;
                    hud->path_len = 0;
                    hud->path_start = 0;
                    hud->path_tiers_explicit = 0u;
                    g_path_is_hover = 0;
                    g_path_gen = 0u;
                    g_hover_world_epoch++;
                    const realmrun_stack_pool *st = &opts->session->session.game.stacks;
                    if (nxt == full ||
                        (g_subset_plot[sel].gen == st->slot_gen[sel] &&
                         g_subset_plot[sel].mask == nxt &&
                         g_subset_plot[sel].tx != UINT16_MAX))
                        (void)sdl_restore_saved_goal_path(opts->session, hud);
                    realmrun_frontend_notify_sfx(opts->session, REALMRUN_SFX_UI_CLICK);
                    realmrun_redraw_mark_all(rd);
                }
            }
        }
    /* realmrun_hud_blocks_map_input includes spell_target_active, so map_blocked
       is true here and the other is_session_map_blocked checks are explicit. */
    } else if (hud->spell_target_active && !net_wait_remote &&
               hud->dialog.kind == REALMRUN_HUD_MODAL_NONE &&
               !banner_or_modals &&
               !realmrun_frontend_session_is_paused(opts->session) &&
               !realmrun_frontend_session_is_defeated(opts->session) &&
               gx >= map_dst_x && gx < map_dst_x + map_view_w &&
               gy >= map_dst_y && gy < map_dst_y + map_view_h &&
               opts->session->opened) {
        int tp = (int)(opts->session->view.tile_px ? opts->session->view.tile_px : 48u);
        int tx = ((int)opts->session->view.scroll_x + (gx - map_dst_x)) / tp;
        int ty = ((int)opts->session->view.scroll_y + (gy - map_dst_y)) / tp;
        if (tx >= 0 && ty >= 0 && opts->session->scene.map &&
            tx < (int)opts->session->scene.map->width &&
            ty < (int)opts->session->scene.map->height) {
            hud->spell_target_tx = (uint16_t)tx;
            hud->spell_target_ty = (uint16_t)ty;
            *out_hud_act = REALMRUN_HUD_ACT_CONFIRM;
            return;
        }
    } else if (!map_blocked &&
               gx >= map_dst_x && gx < map_dst_x + map_view_w &&
               gy >= map_dst_y && gy < map_dst_y + map_view_h &&
               opts->session->opened) {
        int tp = (int)(opts->session->view.tile_px ? opts->session->view.tile_px : 48u);
        int tx = ((int)opts->session->view.scroll_x + (gx - map_dst_x)) / tp;
        int ty = ((int)opts->session->view.scroll_y + (gy - map_dst_y)) / tp;
        realmrun_stack_pool *st = &opts->session->session.game.stacks;
        int cur_side = opts->session->session.game.current;
        int sel_idx = hud->selected_stack_index;
        const realmrun_stack *sel_cur =
            (sel_idx >= 0 && sel_idx < REALMRUN_STACK_POOL)
                ? realmrun_stack_at_const(st, sel_idx)
                : NULL;
        int clicked_own = -1;
        int start_search = (sel_idx >= 0) ? (sel_idx + 1) : 0;
        for (int step = 0; step < REALMRUN_STACK_POOL; step++) {
            int i = (start_search + step) % REALMRUN_STACK_POOL;
            const realmrun_stack *s = &st->stacks[i];
            if (!s->used || s->count <= 0) continue;
            if ((int)s->x == tx && (int)s->y == ty && s->side == cur_side) {
                clicked_own = i;
                break;
            }
        }
        int clicked_city = -1;
        int click_vis = (!opts->session->session.game.fog.cells ||
            realmrun_fog_visible(&opts->session->session.game.fog, cur_side,
                                 (unsigned)tx, (unsigned)ty));
        for (int i = 0; i < (int)opts->session->session.game.cities.count; i++) {
            const realmrun_city *c = &opts->session->session.game.cities.cities[i];
            if (click_vis && tx >= c->x && tx <= c->x + 1 &&
                ty >= c->y && ty <= c->y + 1 &&
                ((!c->razed && c->side == cur_side) || c->razed)) {
                if (clicked_city < 0 || !c->razed) clicked_city = i;
                if (!c->razed) break;
            }
        }
        int clicked_other = 0;
        if (click_vis) {
            for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
                const realmrun_stack *s = &st->stacks[i];
                if (s->used && s->count > 0 && s->side != cur_side &&
                    (int)s->x == tx && (int)s->y == ty) {
                    clicked_other = 1;
                    break;
                }
            }
        }
        int sel_in_clicked_city = 0;
        if (clicked_city >= 0 && sel_cur && sel_cur->used && sel_cur->side == cur_side) {
            const realmrun_city *cc = &opts->session->session.game.cities.cities[clicked_city];
            if ((int)sel_cur->x >= cc->x && (int)sel_cur->x <= cc->x + 1 &&
                (int)sel_cur->y >= cc->y && (int)sel_cur->y <= cc->y + 1)
                sel_in_clicked_city = 1;
        }
        int has_subset = sdl_has_selected_subset(sel_cur, hud);
        if (is_touch == 1 && !g_path_is_hover &&
            sel_cur && sel_cur->used && sel_cur->side == cur_side &&
            clicked_own >= 0 && clicked_own != sel_idx &&
            sdl_can_march_hud_path(opts->session, hud, sel_idx, rd) &&
            hud->path_start >= 1 && hud->path_start < hud->path_len &&
            (int)hud->path_x[hud->path_len - 1] == tx &&
            (int)hud->path_y[hud->path_len - 1] == ty) {
            int match_full = !has_subset && hud->stack_has_goal[sel_idx] &&
                g_goal_gen[sel_idx] == st->slot_gen[sel_idx] &&
                (hud->stack_goal_x[sel_idx] != hud->path_x[hud->path_len - 1] ||
                 hud->stack_goal_y[sel_idx] != hud->path_y[hud->path_len - 1]);
            int match_sub = has_subset && g_subset_plot[sel_idx].gen != 0u &&
                g_subset_plot[sel_idx].gen == st->slot_gen[sel_idx] &&
                g_subset_plot[sel_idx].mask == hud->sidebar_unit_sel_mask &&
                g_subset_plot[sel_idx].tx != UINT16_MAX && g_subset_plot[sel_idx].ty != UINT16_MAX &&
                (g_subset_plot[sel_idx].tx != hud->path_x[hud->path_len - 1] ||
                 g_subset_plot[sel_idx].ty != hud->path_y[hud->path_len - 1]);
            const realmrun_game *game = &opts->session->session.game;
            if (match_sub && g_subset_plot[sel_idx].hostile &&
                (!game->fog.cells ||
                 realmrun_fog_visible(&game->fog, cur_side, g_subset_plot[sel_idx].tx, g_subset_plot[sel_idx].ty)) &&
                !sdl_tile_has_visible_hostile_stack(opts->session, cur_side,
                                                    g_subset_plot[sel_idx].tx, g_subset_plot[sel_idx].ty))
                match_sub = 0;
            if (match_full || match_sub) {
                unsigned gx_t = match_sub ? g_subset_plot[sel_idx].tx : hud->stack_goal_x[sel_idx];
                unsigned gy_t = match_sub ? g_subset_plot[sel_idx].ty : hud->stack_goal_y[sel_idx];
                if (!sdl_tile_has_visible_ally(opts->session, cur_side, (unsigned)tx, (unsigned)ty) &&
                    !sdl_tile_has_visible_ally(opts->session, cur_side, gx_t, gy_t)) {
                    sdl_move_selected_stack_to(surf, opts->session, hud, rd, map_dst_x, map_dst_y,
                                               (int)gx_t, (int)gy_t);
                    return;
                }
            }
        }
        /* Clicking an unoccupied tile of a distant owned city marches the selected
         * stack into it (clicking an occupied friendly garrison selects that garrison,
         * matching Warlords III); clicking an owned city when no stack is selected
         * or the selected stack is already inside it opens City Ops. */
        if (clicked_own >= 0) {
            if (clicked_own == sel_idx &&
                realmrun_ruin_search_preview(&opts->session->ruin_search,
                                             opts->session->scn,
                                             &opts->session->session.game,
                                             cur_side, sel_idx) == REALMRUN_RUIN_SEARCH_OK) {
                *out_hud_act = REALMRUN_HUD_ACT_SEARCH_RUIN;
            /* Note: clicked_own searches starting at (sel_idx + 1), so clicked_own == sel_idx only when no other friendly stack shares (tx, ty); co-located stacks hit the else branch below to cycle cleanly. */
            } else if (clicked_own == sel_idx && clicked_city >= 0) {
                sdl_cancel_march(opts->session, hud, rd);
                memset(&hud->dialog, 0, sizeof(hud->dialog));
                hud->dialog.kind = REALMRUN_HUD_MODAL_CITY_OPS;
                hud->dialog.city_index = clicked_city;
                hud->dialog.selected_slot = opts->session->session.game.cities.cities[clicked_city].razed ? -1 : 0;
                hud->dialog.selected_button = opts->session->session.game.cities.cities[clicked_city].razed ? 1 : 0;
                realmrun_hud_sync(hud, opts->session);
            } else if (clicked_own == sel_idx) {
                sdl_cycle_selected_stack(opts->session, hud);
                if (hud->selected_stack_index == sel_idx) {
                    hud->path_len = 0;
                    if (!has_subset) {
                        g_full_touch_gen = 0u;
                        hud->stack_has_goal[sel_idx] = 0u;
                        g_goal_gen[sel_idx] = 0u;
                        g_goal_was_hostile[sel_idx] = 0u;
                    }
                    g_path_is_hover = 0;
                    g_path_gen = 0u;
                    hud->path_start = 0;
                    hud->path_tiers_explicit = 0u;
                    if (has_subset)
                        sdl_clear_subset_plot(sel_idx);
                }
            } else {
                realmrun_frontend_focus_stack_hero(opts->session, clicked_own);
                sdl_cancel_march(opts->session, hud, rd);
                realmrun_hud_select_stack(hud, opts->session, clicked_own);
                sdl_restore_saved_goal_path(opts->session, hud);
            }
            realmrun_redraw_mark_all(rd);
        } else if (clicked_city >= 0 && !clicked_other &&
                   (!sel_cur || !sel_cur->used || sel_cur->side != cur_side ||
                    sel_in_clicked_city)) {
            sdl_cancel_march(opts->session, hud, rd);
            memset(&hud->dialog, 0, sizeof(hud->dialog));
            hud->dialog.kind = REALMRUN_HUD_MODAL_CITY_OPS;
            hud->dialog.city_index = clicked_city;
            hud->dialog.selected_slot = opts->session->session.game.cities.cities[clicked_city].razed ? -1 : 0;
            hud->dialog.selected_button = opts->session->session.game.cities.cities[clicked_city].razed ? 1 : 0;
            realmrun_hud_sync(hud, opts->session);
            realmrun_redraw_mark_all(rd);
        } else if (sel_cur && sel_cur->used && sel_cur->side == cur_side) {
            /* Smart Touchscreen Two-Tap Path:
             * 1st tap plots & keeps MVARROW.PCX walk path + X visible (no mouse cursor);
             * 2nd tap on the X destination walks the figures step-by-step along it. */
            int has_plotted = (!has_subset && is_touch == 1 && !g_path_is_hover &&
                               sdl_can_march_hud_path(opts->session, hud, sel_idx, rd) &&
                               hud->path_start >= 1 &&
                               hud->path_start < hud->path_len);
            int subset_plotted = has_subset && is_touch == 1 && !g_path_is_hover &&
                g_subset_plot[sel_idx].gen != 0u && g_subset_plot[sel_idx].gen == st->slot_gen[sel_idx] &&
                g_subset_plot[sel_idx].mask == hud->sidebar_unit_sel_mask &&
                sdl_can_march_hud_path(opts->session, hud, sel_idx, rd) &&
                hud->path_start >= 1 && hud->path_start < hud->path_len;
            const realmrun_game *game = &opts->session->session.game;
            if (subset_plotted && g_subset_plot[sel_idx].hostile &&
                (!game->fog.cells ||
                 realmrun_fog_visible(&game->fog, cur_side, g_subset_plot[sel_idx].tx, g_subset_plot[sel_idx].ty)) &&
                !sdl_tile_has_visible_hostile_stack(opts->session, cur_side,
                                                    g_subset_plot[sel_idx].tx, g_subset_plot[sel_idx].ty)) {
                int cancelled_confirm_tap =
                    (tx == (int)g_subset_plot[sel_idx].tx && ty == (int)g_subset_plot[sel_idx].ty) ||
                    (tx == (int)hud->path_x[hud->path_len - 1] &&
                     ty == (int)hud->path_y[hud->path_len - 1]);
                subset_plotted = 0;
                uint16_t plot_tx = g_subset_plot[sel_idx].tx, plot_ty = g_subset_plot[sel_idx].ty;
                sdl_clear_subset_plot(sel_idx);
                if (!g_march.active || (g_march.stack_idx == sel_idx &&
                                        g_march.subset_mask == hud->sidebar_unit_sel_mask &&
                                        g_march.ordered_hostile &&
                                        g_march.dest_x == (int)plot_tx &&
                                        g_march.dest_y == (int)plot_ty)) {
                    if (g_march.active)
                        sdl_cancel_march(opts->session, hud, rd);
                    hud->path_len = 0;
                    hud->path_start = 0;
                    hud->path_tiers_explicit = 0u;
                    g_path_is_hover = 0;
                    g_path_gen = 0u;
                }
                if (cancelled_confirm_tap) {
                    realmrun_redraw_mark_all(rd);
                    return;
                }
            }
            int has_subset_goal = subset_plotted &&
                g_subset_plot[sel_idx].tx != UINT16_MAX && g_subset_plot[sel_idx].ty != UINT16_MAX;
            int dest_x = (has_plotted || subset_plotted) ? (int)hud->path_x[hud->path_len - 1] : -999;
            int dest_y = (has_plotted || subset_plotted) ? (int)hud->path_y[hud->path_len - 1] : -999;
            int has_valid_goal = has_plotted && hud->stack_has_goal[sel_idx] &&
                g_goal_gen[sel_idx] == st->slot_gen[sel_idx];
            int dx_dest = tx - dest_x;
            int dy_dest = ty - dest_y;
            if (dx_dest < 0) dx_dest = -dx_dest;
            if (dy_dest < 0) dy_dest = -dy_dest;
            int tapped_hostile_city = 0;
            for (int ci = 0; ci < (int)game->cities.count; ci++) {
                const realmrun_city *ct = &game->cities.cities[ci];
                if (!ct->razed && ct->side != cur_side &&
                    tx >= ct->x && tx <= (int)ct->x + 1 &&
                    ty >= ct->y && ty <= (int)ct->y + 1 &&
                    !sdl_is_allied_target(opts->session, cur_side, ct->side) &&
                    (!game->fog.cells ||
                     realmrun_fog_visible(&game->fog, cur_side, (unsigned)tx, (unsigned)ty) ||
                     ((!game->fog.bits ||
                       realmrun_fog_explored(&game->fog, cur_side, (unsigned)tx, (unsigned)ty)) &&
                      sdl_city_has_visible_hostile_stack(opts->session, cur_side, ct)))) {
                    tapped_hostile_city = 1;
                    break;
                }
            }
            int confirm_tap = (has_plotted || subset_plotted) &&
                ((tx == dest_x && ty == dest_y) ||
                 (has_subset_goal && tx == (int)g_subset_plot[sel_idx].tx && ty == (int)g_subset_plot[sel_idx].ty) ||
                 (has_valid_goal && tx == (int)hud->stack_goal_x[sel_idx] &&
                  ty == (int)hud->stack_goal_y[sel_idx]) ||
                 ((has_subset ?
                   (g_subset_plot[sel_idx].touch_armed &&
                    g_subset_plot[sel_idx].gen != 0u &&
                    g_subset_plot[sel_idx].gen == st->slot_gen[sel_idx] &&
                    g_subset_plot[sel_idx].mask == hud->sidebar_unit_sel_mask) :
                   (g_full_touch_gen != 0u && g_full_touch_gen == st->slot_gen[sel_idx])) &&
                  dx_dest <= 1 && dy_dest <= 1 &&
                  !sdl_tile_has_visible_hostile_stack(opts->session, cur_side,
                                                      (unsigned)tx, (unsigned)ty) &&
                  !tapped_hostile_city));
            /* Visible allied tiles take priority over touch route confirmation. */
            if (sdl_tile_has_visible_ally(opts->session, cur_side,
                                         (unsigned)tx, (unsigned)ty)) {
                sdl_block_allied_step(surf, rd);
            } else if (confirm_tap) {
                int goal_x = has_subset_goal ? (int)g_subset_plot[sel_idx].tx :
                    (has_valid_goal ? (int)hud->stack_goal_x[sel_idx] : dest_x);
                int goal_y = has_subset_goal ? (int)g_subset_plot[sel_idx].ty :
                    (has_valid_goal ? (int)hud->stack_goal_y[sel_idx] : dest_y);
                sdl_move_selected_stack_to(surf, opts->session, hud, rd,
                                           map_dst_x, map_dst_y, goal_x, goal_y);
            } else if (is_touch == 1) {
                realmrun_move_cost_table mct;
                int slot0 = sdl_build_session_move_costs(opts->session, &mct);
                realmrun_point path[REALMRUN_HUD_PATH_CAP];
                size_t plen = 0;
                uint32_t tcost = 0;
                uint16_t sub_mp = 0u;
                realmrun_move_type mtype;
                sdl_selected_subset_caps(opts->session, &mct, slot0, sel_cur, hud,
                                         &sub_mp, &mtype);
                uint16_t max_mp = sdl_selected_subset_max_mp(opts->session, sel_cur, hud);
                unsigned defer_mask = has_subset ? hud->sidebar_unit_sel_mask : 0xFFu;
                int defer_active = sdl_stack_mask_has_any_defer(opts->session, sel_idx, sel_cur, mtype, defer_mask);
                int subset_pool_full = has_subset && !sdl_stack_pool_has_free_slot(st);
                if (subset_pool_full ||
                    (has_subset && sub_mp == 0u && !(defer_active && max_mp > 0u))) {
                    if (g_march.active)
                        return;
                    sdl_clear_subset_plot(sel_idx);
                    hud->path_len = 0;
                    hud->path_start = 0;
                    hud->path_tiers_explicit = 0u;
                    g_path_is_hover = 0;
                    g_path_gen = 0u;
                    snprintf(g_ui_banner, sizeof(g_ui_banner), "%s",
                             subset_pool_full ? "STACK POOL FULL - CANNOT SPLIT"
                                              : "SELECTED UNITS HAVE NO MP");
                    g_ui_banner_until = SDL_GetTicks() + 2500u;
                    realmrun_redraw_mark_all(rd);
                    return;
                }
                if (sub_mp > max_mp)
                    g_path_turn_budget = sub_mp;
                realmrun_err pe = sdl_path_find_for_order(
                          opts->session, &mct, slot0, sel_cur->side, mtype, max_mp,
                          (unsigned)sel_cur->x, (unsigned)sel_cur->y,
                          (unsigned)tx, (unsigned)ty, NULL, NULL,
                          path, REALMRUN_HUD_PATH_CAP, &plen, &tcost);
                g_path_turn_budget = 0u;
                if (pe != REALMRUN_E_NOMEM && (pe != REALMRUN_OK || plen < 2) &&
                    sub_mp > 0u) {
                    int adx = tx - sel_cur->x;
                    int ady = ty - sel_cur->y;
                    if (adx >= -1 && adx <= 1 && ady >= -1 && ady <= 1 &&
                        (adx != 0 || ady != 0) &&
                        !sdl_tile_has_visible_ally(opts->session, cur_side,
                                                  (unsigned)tx, (unsigned)ty) &&
                        sdl_tile_has_visible_hostile_stack(opts->session, cur_side,
                                                           (unsigned)tx, (unsigned)ty)) {
                        path[0] = (realmrun_point){sel_cur->x, sel_cur->y};
                        path[1] = (realmrun_point){(uint16_t)tx, (uint16_t)ty};
                        plen = 2;
                        pe = REALMRUN_OK;
                    }
                }
                if (pe == REALMRUN_OK && plen >= 2 && has_subset) {
                    int s1_unexp = opts->session->hidden_map && game->fog.bits &&
                        !realmrun_fog_explored(&game->fog, cur_side, path[1].x, path[1].y);
                    int s1_deferred = sdl_stack_mask_tile_deferred(opts->session, sel_idx, sel_cur, mtype,
                        defer_mask, path[1].x, path[1].y);
                    int s1_substituted = path[1].x != (uint16_t)tx || path[1].y != (uint16_t)ty;
                    int s1_hostile = plen == 2 &&
                        (sdl_tile_has_visible_hostile_stack(opts->session, cur_side,
                                                            path[1].x, path[1].y) ||
                         sdl_city_has_adj_visible_hostile_stack(opts->session, cur_side,
                                                                sel_cur->x, sel_cur->y,
                                                                path[1].x, path[1].y,
                                                                s1_substituted ? tx : -1,
                                                                s1_substituted ? ty : -1));
                    uint16_t s1_cost = s1_unexp
                        ? sdl_fog_safe_unk_cost(opts->session->scene.map, &mct, slot0, mtype)
                        : sdl_stack_tile_cost(opts->session, &mct, slot0, mtype,
                                              path[1].x, path[1].y);
                    uint16_t s1_eff = s1_cost == 0u ? 1u : s1_cost;
                    if (s1_deferred ? (s1_cost == REALMRUN_COST_IMPASSABLE || s1_eff > max_mp)
                                    : (sub_mp == 0u ||
                                       (!s1_hostile && (s1_cost == REALMRUN_COST_IMPASSABLE ||
                                                        s1_eff > sub_mp)))) {
                        pe = REALMRUN_E_NOT_FOUND;
                        if ((!s1_deferred && sub_mp > 0u) || (defer_active && max_mp > 0u)) {
                            int ordered_hostile = sdl_tile_has_visible_hostile_stack(
                                opts->session, cur_side, (unsigned)tx, (unsigned)ty);
                            pe = sdl_path_find_subset_affordable_start(
                                opts->session, &mct, slot0, sel_cur->side, mtype, sub_mp,
                                max_mp, sel_idx, sel_cur, defer_mask, 0,
                                (unsigned)sel_cur->x, (unsigned)sel_cur->y,
                                (unsigned)tx, (unsigned)ty, ordered_hostile,
                                path, REALMRUN_HUD_PATH_CAP, &plen, &tcost);
                        }
                        if (pe == REALMRUN_E_NOMEM) {
                            snprintf(g_ui_banner, sizeof(g_ui_banner), "OUT OF MEMORY - ORDER UNCHANGED");
                            g_ui_banner_until = SDL_GetTicks() + 2500u;
                            realmrun_redraw_mark_all(rd);
                            return;
                        }
                        if (pe != REALMRUN_OK || plen < 2) {
                            if (g_march.active)
                                return;
                            sdl_clear_subset_plot(sel_idx);
                            hud->path_len = 0;
                            hud->path_start = 0;
                            hud->path_tiers_explicit = 0u;
                            g_path_is_hover = 0;
                            g_path_gen = 0u;
                            snprintf(g_ui_banner, sizeof(g_ui_banner), "%s",
                                     !s1_deferred && sub_mp == 0u ? "SELECTED UNITS HAVE NO MP"
                                                                    : "NOT ENOUGH MP TO SPLIT AND MOVE");
                            g_ui_banner_until = SDL_GetTicks() + 2500u;
                            realmrun_redraw_mark_all(rd);
                            return;
                        }
                    } else if (sub_mp > 0u &&
                               sdl_path_first_turn1_deferred_step(opts->session, &mct, slot0,
                                   mtype, sub_mp, max_mp, sel_idx, sel_cur, defer_mask,
                                   path, plen, NULL, NULL) > 0) {
                        int ordered_hostile = sdl_tile_has_visible_hostile_stack(
                            opts->session, cur_side, (unsigned)tx, (unsigned)ty);
                        realmrun_point detour[REALMRUN_HUD_PATH_CAP];
                        size_t retry_len = 0;
                        realmrun_err retry_err = sdl_path_find_subset_affordable_start(
                            opts->session, &mct, slot0, sel_cur->side, mtype, sub_mp,
                            max_mp, sel_idx, sel_cur, defer_mask, 1,
                            (unsigned)sel_cur->x, (unsigned)sel_cur->y,
                            (unsigned)tx, (unsigned)ty, ordered_hostile,
                            detour, REALMRUN_HUD_PATH_CAP, &retry_len, NULL);
                        int detour_pref = ordered_hostile && retry_err == REALMRUN_OK && retry_len >= 2 &&
                            (detour[retry_len - 1].x != (uint16_t)tx ||
                             detour[retry_len - 1].y != (uint16_t)ty);
                        int path_pref = ordered_hostile && plen >= 2 &&
                            (path[plen - 1].x != (uint16_t)tx ||
                             path[plen - 1].y != (uint16_t)ty);
                        if (retry_err == REALMRUN_E_NOMEM) {
                            pe = REALMRUN_E_NOMEM;
                            plen = 0;
                        } else if (retry_err == REALMRUN_OK && retry_len >= 2 &&
                            sdl_path_turn_clock_cost(opts->session, &mct, slot0, mtype,
                                sub_mp, max_mp, sel_idx, sel_cur, defer_mask,
                                detour, retry_len,
                                detour_pref ? (int)tx : -1, detour_pref ? (int)ty : -1) <
                            sdl_path_turn_clock_cost(opts->session, &mct, slot0, mtype,
                                sub_mp, max_mp, sel_idx, sel_cur, defer_mask,
                                path, plen,
                                path_pref ? (int)tx : -1, path_pref ? (int)ty : -1)) {
                            memcpy(path, detour, retry_len * sizeof(path[0]));
                            plen = retry_len;
                        }
                    }
                } else if (!has_subset && pe == REALMRUN_OK && plen >= 2 && sub_mp > 0u &&
                           sdl_path_first_turn1_deferred_step(opts->session, &mct, slot0,
                               mtype, sub_mp, max_mp, sel_idx, sel_cur, 0xFFu,
                               path, plen, NULL, NULL) > 0) {
                    int touch_hostile = sdl_tile_has_visible_hostile_stack(
                        opts->session, cur_side, (unsigned)tx, (unsigned)ty);
                    realmrun_point detour[REALMRUN_HUD_PATH_CAP];
                    size_t retry_len = 0;
                    realmrun_err retry_err = sdl_path_find_subset_affordable_start(
                        opts->session, &mct, slot0, sel_cur->side, mtype, sub_mp,
                        max_mp, sel_idx, sel_cur, 0xFFu, 1,
                        (unsigned)sel_cur->x, (unsigned)sel_cur->y,
                        (unsigned)tx, (unsigned)ty, touch_hostile,
                        detour, REALMRUN_HUD_PATH_CAP, &retry_len, NULL);
                    int detour_pref = touch_hostile && retry_err == REALMRUN_OK && retry_len >= 2 &&
                        (detour[retry_len - 1].x != (uint16_t)tx ||
                         detour[retry_len - 1].y != (uint16_t)ty);
                    int path_pref = touch_hostile && plen >= 2 &&
                        (path[plen - 1].x != (uint16_t)tx ||
                         path[plen - 1].y != (uint16_t)ty);
                    if (retry_err == REALMRUN_E_NOMEM) {
                        pe = REALMRUN_E_NOMEM;
                        plen = 0;
                    } else if (retry_err == REALMRUN_OK && retry_len >= 2 &&
                        sdl_path_turn_clock_cost(opts->session, &mct, slot0, mtype,
                            sub_mp, max_mp, sel_idx, sel_cur, 0xFFu,
                            detour, retry_len,
                            detour_pref ? (int)tx : -1, detour_pref ? (int)ty : -1) <
                        sdl_path_turn_clock_cost(opts->session, &mct, slot0, mtype,
                            sub_mp, max_mp, sel_idx, sel_cur, 0xFFu,
                            path, plen,
                            path_pref ? (int)tx : -1, path_pref ? (int)ty : -1)) {
                        memcpy(path, detour, retry_len * sizeof(path[0]));
                        plen = retry_len;
                    }
                }
                if (pe == REALMRUN_OK && plen >= 2) {
                    sdl_cancel_march(opts->session, hud, rd);
                    /* Intentional parity with full-stack g_goal_was_hostile: only direct hostile-stack taps lock onto a defender; tapping an empty enemy city square is a city-capture order that should still enter and capture if the garrison vacates. */
                    uint8_t hostile = (uint8_t)(
                        sdl_tile_has_visible_hostile_stack(opts->session, cur_side,
                                                           (unsigned)tx, (unsigned)ty) ? 1u : 0u);
                    if (has_subset) {
                        g_subset_plot[sel_idx].gen = st->slot_gen[sel_idx];
                        g_subset_plot[sel_idx].mask = hud->sidebar_unit_sel_mask;
                        g_subset_plot[sel_idx].hostile = hostile;
                        g_subset_plot[sel_idx].touch_armed = 1u;
                        g_subset_plot[sel_idx].tx = (uint16_t)tx;
                        g_subset_plot[sel_idx].ty = (uint16_t)ty;
                        g_full_touch_gen = 0u;
                    } else {
                        g_full_touch_gen = st->slot_gen[sel_idx];
                    }
                    g_path_is_hover = 0;
                    int target_substituted = (path[plen - 1].x != (uint16_t)tx ||
                                              path[plen - 1].y != (uint16_t)ty) &&
                        hostile;
                    int defer = sdl_stack_mask_tile_deferred(opts->session, sel_idx, sel_cur, mtype,
                        defer_mask, path[1].x, path[1].y);
                    sdl_populate_hud_path_ex(opts->session, hud, path, plen, 1, defer,
                                             target_substituted ? tx : -1,
                                             target_substituted ? ty : -1);
                    if (!has_subset) {
                        hud->stack_goal_x[sel_idx] = (uint16_t)tx;
                        hud->stack_goal_y[sel_idx] = (uint16_t)ty;
                        hud->stack_has_goal[sel_idx] = 1u;
                        g_goal_gen[sel_idx] = st->slot_gen[sel_idx];
                        g_goal_was_hostile[sel_idx] = hostile;
                    }
                } else if (pe != REALMRUN_E_NOMEM) {
                    sdl_cancel_march(opts->session, hud, rd);
                    if (has_subset)
                        sdl_clear_subset_plot(sel_idx);
                    if (!has_subset) {
                        g_full_touch_gen = 0u;
                        hud->stack_has_goal[sel_idx] = 0u;
                        g_goal_gen[sel_idx] = 0u;
                        g_goal_was_hostile[sel_idx] = 0u;
                    }
                    hud->path_len = 0;
                    hud->path_start = 0;
                    hud->path_tiers_explicit = 0u;
                    g_path_is_hover = 0;
                    g_path_gen = 0u;
                } else {
                    /* Intentional atomic OOM contract: leave any existing valid order intact and notify the user. */
                    snprintf(g_ui_banner, sizeof(g_ui_banner), "OUT OF MEMORY - ORDER UNCHANGED");
                    g_ui_banner_until = SDL_GetTicks() + 2500u;
                }
                realmrun_redraw_mark_all(rd);
            } else {
                sdl_move_selected_stack_to(surf, opts->session, hud, rd,
                                           map_dst_x, map_dst_y, tx, ty);
            }
        }
    }
}

static void sdl_loop_cleanup(const sdl_surface *surf, uint8_t *pixels)
{
    sdl_reset_game_panel_cache();
    sdl_save_options_if_changed();
    free(g_defer_list);
    g_defer_list = NULL;
    g_defer_count = 0u;
    memset(g_defer_stack_count, 0, sizeof(g_defer_stack_count));
    g_defer_cap = 0u;
    free(g_path_defer_tiles);
    g_path_defer_tiles = NULL;
    g_path_defer_cap = 0u;
    g_path_defer_bn = 0u;
    g_path_turn_budget = 0u;
    free(g_path_scratch_buf);
    g_path_scratch_buf = NULL;
    g_path_scratch_cap = 0u;
    free(g_ally_bits_buf);
    g_ally_bits_buf = NULL;
    g_ally_bits_cap = 0u;
    free(g_fog_snap_bits);
    g_fog_snap_bits = NULL;
    free(g_fog_snap_own);
    g_fog_snap_own = NULL;
    g_fog_snap_cap = 0u;
    realmrun_pcx_free(&g_menu_cursors_art);
#ifdef _WIN32
    sdl_random_dir_cleanup_win(s_random_dir, &s_random_dir_identity, 1);
#else
    sdl_random_dir_cleanup();
#endif
    realmrun_ttf_atlas_free(&g_ttf_atlas);
    sdl_close_all_controllers();
    free(pixels);
    free(surf->fb);
    free(surf->scratch);
    sdl_drop_cached_textures();
    free(g_xbr_source);
    g_xbr_source = NULL;
    g_xbr_source_capacity = 0;
    g_curved_presented = 0;
    g_present_tex = NULL;
    SDL_DestroyTexture(surf->tex);
    SDL_DestroyRenderer(surf->ren);
    SDL_DestroyWindow(surf->win);
    SDL_Quit();
}

static int sdl_lan_validate_peer_turn(const realmrun_frontend_session *fs,
    uint8_t peer_side, uint8_t msg_flags, const uint8_t *payload, size_t len)
{
    realmrun_session *probe = calloc(1, sizeof(*probe));
    if (!probe)
        return 0;
    realmrun_codepatch probe_cp = fs->codepatch;
    realmrun_game_config probe_cfg = fs->cfg;
    probe_cfg.codepatch = &probe_cp;
    /* The loader supports skipping hero state; never borrow the live pool. */
    probe_cfg.heroes = NULL;
    probe_cfg.hero_count = 0;
    if (realmrun_session_load_with_frontend(probe, payload, len, fs->scene.map,
            &probe_cfg, &probe_cp, NULL, 0, NULL, NULL) != REALMRUN_OK) {
        free(probe);
        return 0;
    }

    const realmrun_game *pg = &probe->game;
    const realmrun_game *g = &fs->session.game;
    int valid = pg->side_count == g->side_count &&
        pg->cities.count == g->cities.count &&
        pg->turn >= g->turn && pg->turn <= (int64_t)g->turn + 1 &&
        pg->current >= -1 && pg->current < pg->side_count &&
        msg_flags == (uint8_t)(pg->current >= 0 ? pg->current : 0) &&
        pg->victory_cond.type == g->victory_cond.type &&
        pg->victory_cond.turn_limit == g->victory_cond.turn_limit &&
        pg->victory_cond.gold_amount == g->victory_cond.gold_amount &&
        pg->victory_cond.cities_pct == g->victory_cond.cities_pct &&
        pg->victory_cond.points_amount == g->victory_cond.points_amount &&
        (pg->turn > g->turn || pg->current != g->current ||
         realmrun_game_winner(pg) >= 0);
    for (int s = 1; valid && s < g->side_count; s++) {
        if ((!g->sides[s].active && pg->sides[s].active) ||
            (s != (int)peer_side && !((fs->ai_mask >> (unsigned)s) & 1u) &&
             pg->turn == g->turn &&
             pg->sides[s].treasury < g->sides[s].treasury))
            valid = 0;
    }
    for (int i = 0; valid && i < g->cities.count; i++) {
        if ((g->cities.cities[i].razed && !pg->cities.cities[i].razed) ||
            pg->cities.cities[i].x != g->cities.cities[i].x ||
            pg->cities.cities[i].y != g->cities.cities[i].y)
            valid = 0;
    }
    realmrun_session_free(probe);
    free(probe);
    return valid;
}

static int sdl_step_selected_stack_manual(sdl_surface *surf,
                                          realmrun_frontend_session *fs,
                                          realmrun_hud_view_model *hud,
                                          realmrun_redraw *rd,
                                          int dx, int dy)
{
    sdl_compact_defers(fs);
    int prev_sel = hud ? hud->selected_stack_index : -1;
    uint64_t prev_epoch = g_hover_world_epoch;
    realmrun_stack_pool *st = fs ? &fs->session.game.stacks : NULL;
    int split_orig_sel = prev_sel;
    int split_idx = -1;
    realmrun_stack split_orig_stack;
    uint8_t orig_mask = 0u;
    int did_split = 0;
    int split_count = 0;
    uint64_t split_orig_gen = 0u;
    uint64_t split_new_gen = 0u;
    uint64_t split_epoch = 0u;
    uint16_t sub_mp = 0u;
    int prev_path_len = 0;
    int prev_path_start = 0;
    uint8_t prev_path_tiers = 0;
    int prev_path_is_hover = 0;
    uint64_t prev_path_gen = 0;
    int prev_path_next_turn = 0;
    int prev_path_next_turn_side = 0;
    int prev_path_built_turn = 0;
    uint64_t prev_path_built_defer_hash = 0;
    uint16_t prev_path_x[REALMRUN_HUD_PATH_CAP], prev_path_y[REALMRUN_HUD_PATH_CAP];
    uint8_t prev_path_grey[REALMRUN_HUD_PATH_CAP];
    sdl_subset_plot prev_subset_plot;
    const realmrun_stack *sel = (fs && fs->opened && prev_sel >= 0 &&
                                prev_sel < REALMRUN_STACK_POOL)
        ? realmrun_stack_at_const(&fs->session.game.stacks, prev_sel)
        : NULL;
    if (sel && sel->side == fs->session.game.current &&
        sdl_has_selected_subset(sel, hud) && rd && (dx || dy)) {
        int nx = (int)sel->x + dx;
        int ny = (int)sel->y + dy;
        if (!fs->scene.map || nx < 0 || ny < 0 ||
            nx >= (int)fs->scene.map->width || ny >= (int)fs->scene.map->height) {
            realmrun_redraw_mark_all(rd);
            return 0;
        }
        if (sdl_tile_has_visible_ally(fs, sel->side, (unsigned)nx, (unsigned)ny)) {
            sdl_block_allied_step(surf, rd);
            return 0;
        }
        realmrun_move_cost_table mct;
        int slot0 = sdl_build_session_move_costs(fs, &mct);
        realmrun_move_type sub_mt = REALMRUN_MOVE_LAND;
        sdl_selected_subset_caps(fs, &mct, slot0, sel, hud, &sub_mp, &sub_mt);
        uint16_t sub_max_mp = sdl_selected_subset_max_mp(fs, sel, hud);
        if (sub_mp == 0u) {
            snprintf(g_ui_banner, sizeof(g_ui_banner), "SELECTED UNITS HAVE NO MP");
            g_ui_banner_until = SDL_GetTicks() + 2500u;
            realmrun_redraw_mark_all(rd);
            return 0;
        }
        int unexplored = fs->hidden_map && fs->session.game.fog.bits &&
            !realmrun_fog_explored(&fs->session.game.fog, sel->side,
                                  (unsigned)nx, (unsigned)ny);
        if (sdl_stack_mask_tile_deferred(fs, prev_sel, sel, sub_mt, hud->sidebar_unit_sel_mask,
                                         (unsigned)nx, (unsigned)ny)) {
            snprintf(g_ui_banner, sizeof(g_ui_banner), "EXPLORATION DEFERRED UNTIL NEXT TURN");
            g_ui_banner_until = SDL_GetTicks() + 2500u;
            realmrun_redraw_mark_all(rd);
            return 0;
        }
        int hostile = sdl_tile_has_visible_hostile_stack(fs, sel->side,
                                                         (unsigned)nx, (unsigned)ny) ||
            sdl_city_has_adj_visible_hostile_stack(fs, sel->side, sel->x, sel->y,
                                                   (unsigned)nx, (unsigned)ny, -1, -1);
        if (!hostile) {
            /* Match hover/click/touch: sdl_fog_safe_unk_cost() is the minimum passable terrain cost for fog-unexplored tiles. */
            uint16_t tc = unexplored
                ? sdl_fog_safe_unk_cost(fs->scene.map, &mct, slot0, sub_mt)
                : sdl_stack_tile_cost(fs, &mct, slot0, sub_mt, (unsigned)nx, (unsigned)ny);
            uint16_t eff_tc = tc == 0u ? 1u : tc;
            if (unexplored && sub_max_mp > 0u && sub_mp >= sub_max_mp &&
                (tc == REALMRUN_COST_IMPASSABLE || eff_tc > sub_max_mp))
                tc = eff_tc = sub_max_mp;
            if (tc == REALMRUN_COST_IMPASSABLE || eff_tc > sub_mp) {
                snprintf(g_ui_banner, sizeof(g_ui_banner), "%s",
                         (tc == REALMRUN_COST_IMPASSABLE || eff_tc > sub_max_mp)
                             ? "IMPASSABLE TERRAIN"
                             : "NOT ENOUGH MP TO SPLIT AND MOVE");
                g_ui_banner_until = SDL_GetTicks() + 2500u;
                realmrun_redraw_mark_all(rd);
                return 0;
            }
        }
        if (unexplored && !sdl_reserve_stack_defer(fs, sel->count)) {
            snprintf(g_ui_banner, sizeof(g_ui_banner), "OUT OF MEMORY - ORDER UNCHANGED");
            g_ui_banner_until = SDL_GetTicks() + 2500u;
            if (rd)
                realmrun_redraw_mark_all(rd);
            return 0;
        }
        split_orig_stack = *sel;
        orig_mask = hud->sidebar_unit_sel_mask;
        split_orig_gen = st->slot_gen[split_orig_sel];
        prev_path_len = hud->path_len;
        prev_path_start = hud->path_start;
        prev_path_tiers = hud->path_tiers_explicit;
        prev_path_is_hover = g_path_is_hover;
        prev_path_gen = g_path_gen;
        prev_path_next_turn = g_path_next_turn;
        prev_path_next_turn_side = g_path_next_turn_side;
        prev_path_built_turn = g_path_built_turn;
        prev_path_built_defer_hash = g_path_built_defer_hash;
        if (prev_path_len > 0) {
            memcpy(prev_path_x, hud->path_x, (size_t)prev_path_len * sizeof(prev_path_x[0]));
            memcpy(prev_path_y, hud->path_y, (size_t)prev_path_len * sizeof(prev_path_y[0]));
            memcpy(prev_path_grey, hud->path_grey, (size_t)prev_path_len * sizeof(prev_path_grey[0]));
        }
        prev_subset_plot = g_subset_plot[split_orig_sel];
        split_idx = sdl_maybe_split_selected_subset(fs, hud);
        if (split_idx < 0) {
            snprintf(g_ui_banner, sizeof(g_ui_banner), "STACK POOL FULL - CANNOT SPLIT");
            g_ui_banner_until = SDL_GetTicks() + 2500u;
            realmrun_redraw_mark_all(rd);
            return 0;
        }
        split_new_gen = st->slot_gen[split_idx];
        prev_sel = split_idx;
        const realmrun_stack *sp_init = realmrun_stack_at_const(st, prev_sel);
        split_count = sp_init ? sp_init->count : 0;
        did_split = 1;
        split_epoch = g_hover_world_epoch;
    } else if (sel && sel->side == fs->session.game.current && fs->scene.map && (dx || dy)) {
        int nx = (int)sel->x + dx;
        int ny = (int)sel->y + dy;
        realmrun_move_cost_table mct;
        int slot0 = sdl_build_session_move_costs(fs, &mct);
        realmrun_move_type mtype = sdl_effective_move_type(fs, &mct, slot0, sel);
        if (sdl_stack_mask_tile_deferred(fs, prev_sel, sel, mtype, 0xFFu,
                                         (unsigned)nx, (unsigned)ny)) {
            snprintf(g_ui_banner, sizeof(g_ui_banner), "EXPLORATION DEFERRED UNTIL NEXT TURN");
            g_ui_banner_until = SDL_GetTicks() + 2500u;
            if (rd)
                realmrun_redraw_mark_all(rd);
            return 0;
        }
    }
    int target_x = sel ? (int)sel->x + dx : -1;
    int target_y = sel ? (int)sel->y + dy : -1;
    int step_unexp = sel && fs->hidden_map && fs->session.game.fog.bits &&
        fs->scene.map && target_x >= 0 && target_y >= 0 &&
        target_x < (int)fs->scene.map->width && target_y < (int)fs->scene.map->height &&
        !realmrun_fog_explored(&fs->session.game.fog, sel->side,
                               (unsigned)target_x, (unsigned)target_y);
    uint16_t orig_x = sel ? sel->x : 0u;
    uint16_t orig_y = sel ? sel->y : 0u;
    const realmrun_stack *sp_pre = (prev_sel >= 0 && prev_sel < REALMRUN_STACK_POOL)
        ? realmrun_stack_at_const(st, prev_sel) : NULL;
    uint16_t pre_step_mp = sp_pre ? realmrun_stack_move_points(sp_pre) : 0u;
    if (!did_split && step_unexp && !sdl_reserve_stack_defer(fs, sel->count)) {
        snprintf(g_ui_banner, sizeof(g_ui_banner), "OUT OF MEMORY - ORDER UNCHANGED");
        g_ui_banner_until = SDL_GetTicks() + 2500u;
        if (rd)
            realmrun_redraw_mark_all(rd);
        return 0;
    }
    int res = sdl_step_selected_stack(surf, fs, hud, rd, dx, dy);
    if (res > 0)
        sdl_reset_march();
    if (res == 0 && step_unexp) {
        const realmrun_stack *sp_post = realmrun_stack_at_const(st, prev_sel);
        if (sp_post && sp_post->used && sp_post->x == orig_x && sp_post->y == orig_y &&
            !realmrun_fog_explored(&fs->session.game.fog, sp_post->side,
                                   (unsigned)target_x, (unsigned)target_y) &&
            realmrun_stack_move_points(sp_post) < sdl_stack_max_mp(fs, sp_post) &&
            realmrun_stack_move_points(sp_post) < pre_step_mp) {
            sdl_cancel_march(fs, hud, rd);
            if (!sdl_mark_stack_tile_deferred(fs, prev_sel, sp_post,
                                              (uint16_t)target_x, (uint16_t)target_y)) {
                snprintf(g_ui_banner, sizeof(g_ui_banner), "OUT OF MEMORY - DEFERRAL NOT SAVED");
                g_ui_banner_until = SDL_GetTicks() + 2500u;
            }
        }
    }
    if (did_split && res <= 0) {
        const realmrun_stack *sp_chk = realmrun_stack_at_const(&fs->session.game.stacks, prev_sel);
        int unchanged_world = (g_hover_world_epoch == split_epoch && sp_chk &&
                               realmrun_stack_move_points(sp_chk) == sub_mp);
        /* sdl_rollback_subset_split preserves all live unit MP and flags even after a paid fog probe. unchanged_world only gates HUD preview restoration. */
        if (sdl_rollback_subset_split(fs, hud, rd, split_orig_sel, split_orig_gen,
                                      &split_orig_stack, orig_mask,
                                      split_idx, split_new_gen, split_count)) {
            if (unchanged_world) {
                g_subset_plot[split_orig_sel] = prev_subset_plot;
                hud->path_len = prev_path_len;
                hud->path_start = prev_path_start;
                hud->path_tiers_explicit = prev_path_tiers;
                if (prev_path_len > 0) {
                    memcpy(hud->path_x, prev_path_x, (size_t)prev_path_len * sizeof(prev_path_x[0]));
                    memcpy(hud->path_y, prev_path_y, (size_t)prev_path_len * sizeof(prev_path_y[0]));
                    memcpy(hud->path_grey, prev_path_grey, (size_t)prev_path_len * sizeof(prev_path_grey[0]));
                }
                g_path_is_hover = prev_path_is_hover;
                g_path_gen = prev_path_gen;
                g_path_next_turn = prev_path_next_turn;
                g_path_next_turn_side = prev_path_next_turn_side;
                g_path_built_turn = prev_path_built_turn;
                g_path_built_defer_hash = prev_path_built_defer_hash;
            } else {
                hud->path_len = 0;
                hud->path_start = 0;
                hud->path_tiers_explicit = 0u;
                g_path_is_hover = 0;
                g_path_gen = 0u;
                sdl_clear_subset_plot(split_orig_sel);
            }
            return 0;
        }
    }
    if (res > 0 && hud) {
        g_full_touch_gen = 0u;
        if (prev_sel >= 0 && prev_sel < REALMRUN_STACK_POOL) {
            hud->stack_has_goal[prev_sel] = 0u;
            g_goal_gen[prev_sel] = 0u;
        }
        if (hud->selected_stack_index == prev_sel) {
            hud->path_len = 0;
            hud->path_start = 0;
            hud->path_tiers_explicit = 0u;
            g_path_is_hover = 0;
            g_path_gen = 0u;
        } else {
            sdl_restore_saved_goal_path(fs, hud);
        }
    } else if (hud && g_hover_world_epoch != prev_epoch) {
        (void)sdl_restore_saved_goal_path(fs, hud);
    }
    /* Contract: truthy return iff the step succeeded; negative OOM is clamped to 0 so !sdl_step_selected_stack_manual() callers never treat failure as success. */
    return res > 0 ? res : 0;
}

static int sdl_stacks_equal_for_disband(const realmrun_stack *a, const realmrun_stack *b)
{
    if (a->used != b->used || a->side != b->side || a->x != b->x || a->y != b->y ||
        a->move_type != b->move_type || a->count != b->count ||
        a->summoned != b->summoned || a->ench_mask != b->ench_mask ||
        a->unit_move_types_valid != b->unit_move_types_valid ||
        a->spent_zero_cap != b->spent_zero_cap || a->defending != b->defending ||
        a->done_turn != b->done_turn)
        return 0;

    for (int u = 0; u < a->count; u++) {
        if (a->unit_move_types[u] != b->unit_move_types[u] ||
            a->units[u].move_points != b->units[u].move_points ||
            a->units[u].move_max != b->units[u].move_max ||
            a->units[u].kind != b->units[u].kind ||
            a->units[u].hits_bonus != b->units[u].hits_bonus ||
            a->units[u].blessed != b->units[u].blessed ||
            a->units[u].medal_rank != b->units[u].medal_rank ||
            a->units[u].strength_delta != b->units[u].strength_delta ||
            a->units[u].hits_delta != b->units[u].hits_delta)
            return 0;
    }
    return 1;
}

static uint32_t sdl_random_session_token(void)
{
    uint32_t tok = 0;
#ifndef _WIN32
    FILE *rng = fopen("/dev/urandom", "rb");
    if (rng) {
        size_t bytes = fread(&tok, 1, sizeof(tok), rng);
        fclose(rng);
        if (bytes == sizeof(tok) && tok)
            return tok;
    }
#else
    typedef BOOLEAN (WINAPI *rtl_gen_random_fn)(PVOID, ULONG);
    HMODULE module = GetModuleHandleA("advapi32.dll");
    HMODULE loaded = NULL;
    if (!module)
        module = loaded = LoadLibraryA("advapi32.dll");
    if (module) {
        rtl_gen_random_fn random_bytes = (rtl_gen_random_fn)(void (*)(void))
            GetProcAddress(module, "SystemFunction036");
        int ok = random_bytes && random_bytes(&tok, sizeof(tok));
        if (loaded)
            FreeLibrary(loaded);
        if (ok && tok)
            return tok;
    }
#endif

    uint64_t mix = SDL_GetPerformanceCounter() ^ (uint64_t)(uintptr_t)&tok ^
        ((uint64_t)SDL_GetTicks() << 32) ^ (uint64_t)time(NULL);
    mix += UINT64_C(0x9e3779b97f4a7c15);
    mix = (mix ^ (mix >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    mix = (mix ^ (mix >> 27)) * UINT64_C(0x94d049bb133111eb);
    tok = (uint32_t)(mix ^ (mix >> 31));
    return tok ? tok : 1u;
}

int realmrun_sdl_loop_run(const realmrun_sdl_loop_opts *user_opts)
{
    g_quit_requested = 0;
    if (!user_opts)
        return 1;
    /* Mutable copy: the optional setup phase (T-M4-06 slice 2) opens the
     * session itself, so the rest of the loop reads the effective opts. */
    realmrun_sdl_loop_opts eff = *user_opts;
    realmrun_sdl_loop_opts *opts = &eff;
    g_active_options_init = 0;
    g_have_last_saved_options = 0;
    g_synced_w3cp_core = -1;
    g_rotation = opts->rotation;
    sdl_ensure_active_options(opts);
    fprintf(stderr, "realmrun: display=%s side_panels=%d\n",
            realmrun_display_mode_name(g_active_options.display_mode), g_active_options.side_panels);
    realmrun_frontend_session setup_fs;
    realmrun_seats setup_seats;
    memset(&setup_fs, 0, sizeof(setup_fs));
    memset(&setup_seats, 0, sizeof(setup_seats));
    char active_scn_dir[512];
    /* Caller-owned copy of the menu phase's chosen scenario dir: the phase
     * points opts->setup_scenario_dir at its OWN dying storage (freed scns[]
     * entries / its stack chosen_scn_dir) purely for the embedded setup
     * handoff, so after return the caller re-points opts here — reading the
     * stale pointer was a stack-use-after-return under ASan fake stacks. */
    char menu_scn_dir[512];
    active_scn_dir[0] = '\0';

    /* Logical resolution + scaling come from the preset (T-M7-02b); fall back to
     * the D-008/D-010 defaults when unset so a bare `--loop` is unchanged. */
    const int dims_ok = opts->logical_w > 0 && opts->logical_w <= REALMRUN_FRONTEND_MAX_DIM &&
                        opts->logical_h > 0 && opts->logical_h <= REALMRUN_FRONTEND_MAX_DIM;
    const int raw_w = dims_ok ? opts->logical_w : GAME_W;
    const int raw_h = dims_ok ? opts->logical_h : GAME_H;
    const int game_w = raw_w < GAME_W ? GAME_W : raw_w;
    const int game_h = raw_h < GAME_H ? GAME_H : raw_h;
    const int pause_when_hidden = opts->pause_when_hidden;

    SDL_SetHint(SDL_HINT_IME_SHOW_UI, "0");
    SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "1");
    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        fprintf(stderr, "realmrun: SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }
    sdl_sync_open_controllers();

    int win_w = opts->window_w;
    int win_h = opts->window_h;
    if (!opts->fullscreen && opts->window_w <= 0 && opts->window_h <= 0 &&
        g_active_options.win_w >= 640 && g_active_options.win_h >= 480) {
        win_w = g_active_options.win_w;
        win_h = g_active_options.win_h;
    }
    if (win_w <= 0 || win_h <= 0) {
        const char *vdrv = SDL_GetCurrentVideoDriver();
        int auto_detect = opts->fullscreen ||
                          (vdrv && (strcmp(vdrv, "wayland") == 0 ||
                                    strcmp(vdrv, "kmsdrm") == 0));
        SDL_DisplayMode dm;
        if (auto_detect &&
            (SDL_GetDesktopDisplayMode(0, &dm) == 0 ||
             SDL_GetCurrentDisplayMode(0, &dm) == 0) &&
            dm.w > 0 && dm.h > 0) {
            if (win_w <= 0) win_w = dm.w;
            if (win_h <= 0) win_h = dm.h;
        } else {
            if (win_w <= 0) win_w = game_w * 2;
            if (win_h <= 0) win_h = game_h * 2;
        }
    }
    Uint32 flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI |
                   (opts->fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0u);
    if (!opts->fullscreen && opts->window_w <= 0 && opts->window_h <= 0 &&
        g_active_options.win_maximized)
        flags |= SDL_WINDOW_MAXIMIZED;
    SDL_Window *win = SDL_CreateWindow("realmrun", SDL_WINDOWPOS_UNDEFINED,
                                       SDL_WINDOWPOS_UNDEFINED, win_w, win_h, flags);
    if (!win) {
        fprintf(stderr, "realmrun: SDL_CreateWindow failed: %s\n", SDL_GetError());
        SDL_Quit();
        return 1;
    }
    SDL_StopTextInput(); /* Prevent Wayland OSK (wvkbd-claw --auto) from popping up */
    SDL_ShowCursor(SDL_DISABLE); /* Hide system cursor; software cursor only when mouse/stick used */
    g_cursor_visible = 0;
    g_last_stick_ms = 0;
    g_mouse_seen_first = 0;
    g_window_open_ms = SDL_GetTicks();

    SDL_Renderer *ren = create_renderer(win);
    if (!ren) {
        fprintf(stderr, "realmrun: SDL_CreateRenderer failed: %s\n", SDL_GetError());
        SDL_DestroyWindow(win);
        SDL_Quit();
        return 1;
    }
    SDL_RendererInfo ren_info; /* log what actually got selected (L5b: the
                                * 2026-11-09 "software-wayland" row was really
                                * opengles2 — env override silently ignored) */
    if (SDL_GetRendererInfo(ren, &ren_info) == 0 && ren_info.name)
        fprintf(stderr, "realmrun: renderer=%s\n", ren_info.name);

    SDL_Texture *tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGBA32,
                                         SDL_TEXTUREACCESS_STREAMING, game_w, game_h);
    if (!tex) {
        fprintf(stderr, "realmrun: SDL_CreateTexture failed: %s\n", SDL_GetError());
        SDL_DestroyRenderer(ren);
        SDL_DestroyWindow(win);
        SDL_Quit();
        return 1;
    }
    SDL_SetTextureScaleMode(tex, opts->fit == REALMRUN_FIT_LINEAR
                               ? SDL_ScaleModeLinear : SDL_ScaleModeNearest);
    g_present_tex = tex;
    g_applied_display_mode = g_active_options.display_mode;
    if (opts->fit != REALMRUN_FIT_LINEAR ||
        realmrun_options_display_curved(&g_active_options) ||
        realmrun_options_display_xbr(&g_active_options))
        sdl_apply_display_filter();

    uint32_t *scratch = malloc((size_t)game_w * game_h * 4);
    game_fb *fb = malloc(sizeof(*fb));
    uint8_t *pixels = malloc((size_t)game_w * game_h);
    if (!scratch || !fb || !pixels) {
        free(pixels);
        free(fb);
        free(scratch);
        g_present_tex = NULL;
        SDL_DestroyTexture(tex);
        SDL_DestroyRenderer(ren);
        SDL_DestroyWindow(win);
        SDL_Quit();
        return 1;
    }
    fb->w = game_w;
    fb->h = game_h;
    fb->pixels = pixels;

    /* Shared surface handle for the pre-session phases (movie / setup). */
    sdl_surface surf = { win, ren, tex, fb, scratch, 0u, 0u, 0, 0u };
    g_loop_audio = opts->audio; /* borrowed: between-episode cutscene audio */
    (void)realmrun_ttf_atlas_init(&g_ttf_atlas, opts->setup_data_dir);

    /* Smacker movie phase (T-M2-05): plays before everything else; a quit
     * during the movie ends the run immediately. */
    if (opts->movie_path) {
        int movie_quit = 0;
        sdl_movie_phase(&surf, opts->movie_path, opts->audio, &movie_quit);
        if (movie_quit) {
            sdl_loop_cleanup(&surf, pixels);
            return 0;
        }
    }

    /* Standalone --editor [dir] launch (Phase 5): runs Map Editor before main
     * menu/setup; clicking Test Play falls straight into SetupScr / Game! */
    if (opts->editor_mode && !opts->session) {
        menu_scn_dir[0] = '\0';
        int ed_quit = 0;
        int ed_play = sdl_editor_phase(&surf, opts, opts->editor_dir,
                                       menu_scn_dir, sizeof(menu_scn_dir), &ed_quit);
        opts->editor_mode = 0;
        if (ed_play && !ed_quit && menu_scn_dir[0]) {
            snprintf(active_scn_dir, sizeof(active_scn_dir), "%s", menu_scn_dir);
            opts->setup_scenario_dir = menu_scn_dir;
        } else {
            sdl_loop_cleanup(&surf, pixels);
            return 0;
        }
    }

    /* P2-CAMPAIGN-GUI-LOOP: episode (re)open point. The tail of the session
     * loop jumps back here after a WON campaign endgame when the advanced
     * progress has a following episode: setup phase -> session open -> play
     * all restart in this process (menu re-entry via the persisted progress
     * stays the flow for finished campaigns, defeats, cutscene aborts, and
     * non-campaign runs). Everything declared below is per-episode state
     * re-initialised on every pass, so the backward jump is a fresh open. */
reopen_episode:
    sdl_reset_march();
    rr_protocol_reset(&g_panel_protocol);
    last_human_side = -1;
    surf.allied_notice_until = 0u;
    surf.allied_notice_seq = 0u;
    surf.allied_notice_timed = 0;
    g_ui_banner[0] = 0;
    g_ui_banner_until = 0;
    g_path_is_hover = 0;
    for (int i = 0; i < REALMRUN_STACK_POOL; i++)
        sdl_clear_subset_plot(i);
    g_full_touch_gen = 0u;
    g_path_gen = 0u;
    g_hover_tx = -1;
    g_hover_scroll_x = g_hover_scroll_y = g_hover_tile_px = 0;
    g_goal_retry_epoch = 0u;
    g_path_built_defer_hash = 0u;
    g_path_built_turn = -1;
    g_goal_retry_mt = -1;
    g_goal_retry_mp = 0u;
    g_goal_retry_max_mp = 0u;
    g_goal_retry_gen = 0u;
    g_goal_retry_x = UINT16_MAX;
    g_goal_retry_y = UINT16_MAX;
    g_goal_retry_mask = 0u;
    g_goal_retry_defer_hash = 0u;
    g_goal_retry_fs = 0u;
    g_goal_retry_map = 0u;
    g_keep_val_gen = 0u;
    g_hover_mask = 0u;
    g_keep_val_mask = 0u;
    g_hover_defer_hash = 0u;
    g_keep_val_defer_hash = 0u;
    g_hover_world_epoch++;
    g_keep_val_path_hash = 0u;
    g_keep_val_mt = -1;
    g_keep_val_goal_state = -1;
    g_keep_val_gx = UINT16_MAX;
    g_keep_val_gy = UINT16_MAX;
    g_path_next_turn_side = -1;
    memset(g_goal_gen, 0, sizeof(g_goal_gen));
    memset(g_goal_was_hostile, 0, sizeof(g_goal_was_hostile));
    g_defer_count = 0u;
    memset(g_defer_stack_count, 0, sizeof(g_defer_stack_count));
    g_quit_requested = 0;
    active_scn_dir[0] = '\0';
    if (opts->setup_scenario_dir)
        snprintf(active_scn_dir, sizeof(active_scn_dir), "%s", opts->setup_scenario_dir);

    /* Interactive Main Menu (Startup.pcx) + Side Setup (SetupScr.pcx) phase: */
    if (!opts->session && (opts->setup_scenario_dir || opts->setup_data_dir)) {
        int started = 0;
        int sp = 0;
        if (!g_campaign_reopen && opts->setup_data_dir && *opts->setup_data_dir) {
            menu_scn_dir[0] = '\0';
            sp = sdl_main_menu_phase(&surf, opts, &setup_fs, &setup_seats,
                                     &started, menu_scn_dir, sizeof(menu_scn_dir));
            if (menu_scn_dir[0]) {
                snprintf(active_scn_dir, sizeof(active_scn_dir), "%s", menu_scn_dir);
                /* the menu's choice wins over any CLI --scenario; re-point
                 * opts at storage that outlives the phase (7407 does the
                 * same for the reopen dir) */
                opts->setup_scenario_dir = menu_scn_dir;
            }
        } else {
            int quit = 0;
            int rrc = sdl_campaign_try_rules_open(&surf, opts, &setup_fs, &setup_seats, 1, &started, &quit);
            sp = (rrc >= 0) ? rrc : sdl_setup_phase(&surf, opts, &setup_fs, &setup_seats, &started, &quit);
        }
        g_campaign_reopen = 0; /* one-shot consumed: later phases see the menu path */
        if (sp != 0 || !started) {
            sdl_loop_cleanup(&surf, pixels);
            return sp == 0 ? 0 : 1;
        }
        opts->session = &setup_fs;
        /* P2-CAMPAIGN-REWARD-AI-OPEN: the persisted campaign carry-over now
         * rides the session-open seam — sdl_setup_phase passes it via
         * fopts.campaign_carry, so _open applies it BEFORE the automatic
         * opening AI turns (the apply that used to sit here ran after those
         * moves). Fresh-episode-only guard (campaign active + no save load, a
         * reopen pass always fresh) lives with the seam; a loaded save
         * already carries its applied layer (RRGS v8). */
        if (!opts->save_path && opts->setup_save_path)
            opts->save_path = opts->setup_save_path;
    }

    /* Load original Warlords III tactical HUD chrome (MAINSCR.PCX, BORD_*.PCX,
     * PROGRESS.PCX, SHIELD.PCX, BUT_MAIN.PCX, MVARROW.PCX, Cursors.pcx, ARMY PCX, FLAGS DISC.PCX). */
    realmrun_pcx turn_art, mainscr_art, bord_t_art, bord_b_art, bord_l_art, bord_r_art;
    realmrun_pcx progress_art, shield_art, but_main_art, mvarrow_art, cursors_art, ship_art;
    realmrun_pcx unit_art[REALMRUN_GAME_MAX_SIDES], flag_art[REALMRUN_GAME_MAX_SIDES];
    uint8_t side_shield_slot[REALMRUN_GAME_MAX_SIDES];
    memset(&turn_art, 0, sizeof(turn_art));
    memset(&mainscr_art, 0, sizeof(mainscr_art));
    memset(&bord_t_art, 0, sizeof(bord_t_art));
    memset(&bord_b_art, 0, sizeof(bord_b_art));
    memset(&bord_l_art, 0, sizeof(bord_l_art));
    memset(&bord_r_art, 0, sizeof(bord_r_art));
    memset(&progress_art, 0, sizeof(progress_art));
    memset(&shield_art, 0, sizeof(shield_art));
    memset(&but_main_art, 0, sizeof(but_main_art));
    memset(&mvarrow_art, 0, sizeof(mvarrow_art));
    memset(&cursors_art, 0, sizeof(cursors_art));
    memset(&ship_art, 0, sizeof(ship_art));
    sdl_load_session_hud_art(opts->session, active_scn_dir,
                             &mainscr_art, &bord_t_art, &bord_b_art,
                             &bord_l_art, &bord_r_art, &progress_art,
                             &shield_art, &but_main_art,
                             &mvarrow_art, &cursors_art, &ship_art,
                             unit_art, flag_art, side_shield_slot);

    const int framed_hud = (opts->session && mainscr_art.pixels &&
                            game_w >= 640 && game_h >= 480);
    const int map_dst_x = framed_hud ? REALMRUN_HUD_FRAMED_MAP_X : 0;
    const int map_dst_y = framed_hud ? REALMRUN_HUD_FRAMED_MAP_Y : 0;
    const int map_view_w = framed_hud ? REALMRUN_HUD_FRAMED_MAP_W : game_w;
    const int map_view_h = framed_hud ? REALMRUN_HUD_FRAMED_MAP_H : game_h;

    if (opts->session) {
        if (mainscr_art.pixels)
            sdl_merge_ui_marble_palette(opts->session->palette, mainscr_art.palette);
        else if (g_dlg_big_art.pixels)
            sdl_merge_ui_marble_palette(opts->session->palette, g_dlg_big_art.palette);
        const uint8_t *pal = realmrun_frontend_session_palette(opts->session);
        if (pal) {
            memcpy(fb->palette, pal, sizeof(fb->palette));
            uint8_t bg0 = sdl_nearest_rgb(pal, 0, 16, 41);
            memset(fb->pixels, bg0, (size_t)fb->w * (size_t)fb->h);
        } else {
            memset(fb->pixels, 0, (size_t)fb->w * (size_t)fb->h);
        }
        realmrun_frontend_session_set_viewport(opts->session, map_view_w, map_view_h);
        sdl_sync_open_controllers();
    } else {
        fb_placeholder(fb);
    }

    SDL_ShowCursor(SDL_DISABLE); /* software cursor from Cursors.pcx only when mouse/stick used */

    realmrun_redraw_config cfg = { .fb_w = game_w, .fb_h = game_h,
                                   .timer_period_ms = REALMRUN_REDRAW_TIMER_UNSET };
    realmrun_redraw rd;
    realmrun_redraw_init(&rd, &cfg);

    realmrun_map_scroll ms;
    realmrun_map_scroll_config mscfg;
    realmrun_map_scroll_config_defaults(&mscfg);
    mscfg.redraw = &rd;
    mscfg.screen_w = map_view_w;
    mscfg.screen_h = map_view_h;
    mscfg.view_w_px = map_view_w;
    mscfg.view_h_px = map_view_h;
    if (opts->session) {
        mscfg.view = &opts->session->view;
        mscfg.map  = opts->session->scene.map;
    }
    realmrun_map_scroll_init(&ms, &mscfg, SDL_GetTicks());

    /* TURN.PCX banner art (recon 2026-11-08 GO slice): decode PICTS/TURN.PCX
     * once at session open through the session's data VFS. */
    if (opts->session && opts->session->data_vfs) {
        unsigned char *raw = NULL;
        size_t raw_len = 0;
        if (realmrun_vfs_read_file(opts->session->data_vfs, "picts/turn.pcx",
                                   &raw, &raw_len) == REALMRUN_OK) {
            if (realmrun_pcx_decode(raw, raw_len, &turn_art) != REALMRUN_OK)
                fprintf(stderr,
                        "realmrun: picts/turn.pcx undecodable, procedural banner\n");
            free(raw);
        }
    }

    realmrun_hud_view_model hud;
    realmrun_hud_config hcfg;
    memset(&hcfg, 0, sizeof(hcfg));
    hcfg.redraw        = &rd;
    hcfg.turn_art      = turn_art.pixels ? &turn_art : NULL;
    hcfg.mainscr_art   = mainscr_art.pixels ? &mainscr_art : NULL;
    hcfg.bord_t_art    = bord_t_art.pixels ? &bord_t_art : NULL;
    hcfg.bord_b_art    = bord_b_art.pixels ? &bord_b_art : NULL;
    hcfg.bord_l_art    = bord_l_art.pixels ? &bord_l_art : NULL;
    hcfg.bord_r_art    = bord_r_art.pixels ? &bord_r_art : NULL;
    hcfg.progress_art  = progress_art.pixels ? &progress_art : NULL;
    hcfg.shield_art    = shield_art.pixels ? &shield_art : NULL;
    hcfg.but_main_art  = but_main_art.pixels ? &but_main_art : NULL;
    hcfg.mvarrow_art   = mvarrow_art.pixels ? &mvarrow_art : NULL;
    hcfg.cursors_art   = cursors_art.pixels ? &cursors_art : NULL;
    hcfg.ship_art      = ship_art.pixels ? &ship_art : NULL;
    hcfg.dlg_smal_art  = g_dlg_smal_art.pixels ? &g_dlg_smal_art : NULL;
    hcfg.but_med_art   = g_but_med_art.pixels  ? &g_but_med_art  : NULL;
    hcfg.but_smal_art  = g_but_smal_art.pixels ? &g_but_smal_art : NULL;
    hcfg.victory_art   = g_victory_art.pixels  ? &g_victory_art  : NULL;
    hcfg.bribe_art     = g_bribe_art.pixels    ? &g_bribe_art    : NULL;
    hcfg.sage_art      = g_sage_art.pixels     ? &g_sage_art     : NULL;
    hcfg.items_art     = g_items_art.pixels    ? &g_items_art    : NULL;
    hcfg.dlg_hinf_art  = g_dlg_hinf_art.pixels ? &g_dlg_hinf_art : NULL;
    hcfg.dlg_ipop_art  = g_dlg_ipop_art.pixels ? &g_dlg_ipop_art : NULL;
    hcfg.dlg_abil_art  = g_dlg_abil_art.pixels ? &g_dlg_abil_art : NULL;
    hcfg.dlg_deth_art  = g_dlg_deth_art.pixels ? &g_dlg_deth_art : NULL;
    hcfg.dlg_big_art   = g_dlg_big_art.pixels  ? &g_dlg_big_art  : NULL;
    hcfg.dlg_med_art   = g_dlg_med_art.pixels  ? &g_dlg_med_art  : NULL;
    hcfg.butt_std_art  = g_butt_std_art.pixels ? &g_butt_std_art : NULL;
    hcfg.frame200_art  = g_frame200_art.pixels ? &g_frame200_art : NULL;
    hcfg.quest_art     = g_quest_art.pixels    ? &g_quest_art    : NULL;
    for (int i = 0; i < 4; i++)
        hcfg.advisor_art[i] = g_advisor_art[i].pixels ? &g_advisor_art[i] : NULL;
    hcfg.raze_art = g_raze_art.pixels ? &g_raze_art : NULL;
    hcfg.hidden_art = g_hidden_art.pixels ? &g_hidden_art : NULL;
    for (int i = 0; i < REALMRUN_HUD_MAX_HER_ART; i++) {
        hcfg.hero_male_art[i]   = g_hero_male_art[i].pixels   ? &g_hero_male_art[i]   : NULL;
        hcfg.hero_female_art[i] = g_hero_female_art[i].pixels ? &g_hero_female_art[i] : NULL;
    }
    hcfg.map_dst_x     = map_dst_x;
    hcfg.map_dst_y     = map_dst_y;
    for (int i = 0; i < REALMRUN_GAME_MAX_SIDES; i++) {
        hcfg.unit_art[i] = unit_art[i].pixels ? &unit_art[i] : NULL;
        hcfg.flag_art[i] = flag_art[i].pixels ? &flag_art[i] : NULL;
        hcfg.side_shield_slot[i] = side_shield_slot[i];
    }
    hcfg.session_palette = opts->session
                               ? realmrun_frontend_session_palette(opts->session)
                               : NULL;
    const uint8_t *spal = hcfg.session_palette;
    for (int k = 0; k < g_unit_kind_count; k++) {
        hcfg.unit_kind_name[k] = g_unit_kind_name[k][0] ? g_unit_kind_name[k] : NULL;
        if (g_unit_kind_art[k].pixels)
            hcfg.unit_kind_art[k] = &g_unit_kind_art[k];
    }
    hcfg.unit_kind_count = g_unit_kind_count;
    hcfg.unit_kind_lut = NULL;
    if (spal) {
        hcfg.ink   = sdl_nearest_rgb(spal, 250, 230, 140);
        hcfg.bg    = sdl_nearest_rgb(spal, 24,  20,  16);
        hcfg.frame = sdl_nearest_rgb(spal, 180, 145, 70);
        static const uint8_t k_slot_rgb[9][3] = {
            { 235, 235, 235 }, /* 0: White */
            { 245, 215,  45 }, /* 1: Yellow */
            { 235, 135,  30 }, /* 2: Orange */
            { 215,  45,  45 }, /* 3: Red */
            {  50, 185,  65 }, /* 4: Green */
            {  55, 115, 230 }, /* 5: Blue */
            {  70, 205, 225 }, /* 6: Light Blue */
            {  75,  75,  85 }, /* 7: Obsidian */
            { 165, 160, 150 }  /* 8: Neutral */
        };
        for (int i = 0; i < REALMRUN_GAME_MAX_SIDES; i++) {
            unsigned slot = side_shield_slot[i] <= 8 ? side_shield_slot[i] : 8;
            hcfg.side_colour[i] = sdl_nearest_rgb(spal,
                                                  k_slot_rgb[slot][0],
                                                  k_slot_rgb[slot][1],
                                                  k_slot_rgb[slot][2]);
        }
    }
    hcfg.text_ren = sdl_active_text_ren();
    hcfg.campaign_chapter = (g_campaign_episode >= 0) ? (g_campaign_episode + 1) : 0;
    hcfg.options = &g_active_options;
    realmrun_hud_init(&hud, &hcfg);
    hud.cursor_visible = g_cursor_visible;
    hud.cursor_x = g_cursor_x;
    hud.cursor_y = g_cursor_y;
    g_endgame_shown = 0;
    g_endgame_quit = 0;
    if (opts->session) {
        sdl_seed_initial_stacks(opts->session);
        /* P2-CAMPAIGN-REWARD-APPLY: re-derive move points + fog AFTER the
         * initial stack seeding, so seeded + carried stacks both start with
         * the bonus-inclusive allowance and revealed sight. */
        realmrun_game_refresh_side_derived(&opts->session->session.game);
        sdl_clear_turn_gate(opts->session, &hud);
        realmrun_hud_sync(&hud, opts->session);
        sdl_focus_active_side_stack(opts->session, &hud);
        if (hud.cursor_visible) {
            g_hover_world_epoch++;
            sdl_update_hover_path_and_cursor(opts->session, &hud,
                                             hud.cursor_x, hud.cursor_y,
                                             map_dst_x, map_dst_y,
                                             map_view_w, map_view_h,
                                             is_session_map_blocked(opts->session, &hud));
        }
    }

    uint64_t uploads = 0;
    int running = 1;
    realmrun_net_mp net;
    realmrun_net_mp_init(&net);
    realmrun_net_lan_discovery lan_beacon;
    realmrun_net_lan_discovery_init(&lan_beacon);
    const int net_client = opts->session && opts->net_mode == REALMRUN_NET_CLIENT;
    const char *hn = (opts->net_host && opts->net_host[0]) ? opts->net_host : "127.0.0.1";
    uint16_t pt = opts->net_port ? opts->net_port : REALMRUN_NET_DEFAULT_PORT;
    uint32_t net_client_token = 0;
    int net_reconn_attempts = 0;
    uint32_t net_reconn_next_ms = 0;
    int net_sync_pending = net_client;
    char net_banner[128];
    net_banner[0] = '\0';
    Uint32 net_banner_until = 0;
    int disband_idx = -1, disband_side = -1;
    int disband_prompt_shown = 0;
    Uint32 disband_shown_at = 0u;
    uint8_t disband_mask = 0u;
    uint64_t disband_gen = 0u;
    uint32_t disband_until = 0u;
    realmrun_stack disband_snap;
    char disband_banner[128] = "";
    Uint32 disband_banner_until = 0;
    int disband_banner_timed = 0;
    if (opts->session && opts->net_mode == REALMRUN_NET_HOST) {
        if (realmrun_net_mp_host_start(&net, pt, "Host") == REALMRUN_OK) {
            char scn_title[64];
            const char *scn_name = scenario_title_from_path(active_scn_dir, scn_title,
                                                            sizeof(scn_title));
            (void)realmrun_net_lan_discovery_start_host(
                &lan_beacon, net.bound_port, net.local_name, scn_name,
                (uint8_t)(1 + realmrun_net_mp_peer_count(&net)),
                (uint8_t)(opts->session->session.game.side_count - 1), 0);
            snprintf(net_banner, sizeof(net_banner), "LAN HOSTING ON TCP :%u",
                     (unsigned)net.bound_port);
            net_banner_until = SDL_GetTicks() + 6000u;
        } else {
            snprintf(net_banner, sizeof(net_banner), "LAN HOST BIND FAILED :%u",
                     (unsigned)pt);
            net_banner_until = SDL_GetTicks() + 6000u;
        }
    } else if (net_client) {
        net_client_token = sdl_random_session_token();
        if (realmrun_net_mp_join_start_with_token(&net, hn, pt, "Client",
                                                 net_client_token) == REALMRUN_OK) {
            snprintf(net_banner, sizeof(net_banner), "CONNECTED %s:%u (SYNCING...)",
                     hn, (unsigned)pt);
            net_banner_until = SDL_GetTicks() + 5000u;
        } else {
            snprintf(net_banner, sizeof(net_banner), "LAN disconnected — reconnecting (%d/5)...", 1);
            net_reconn_next_ms = SDL_GetTicks() + 2000u;
            net_banner_until = net_reconn_next_ms;
        }
    }

    /* Draw the first frame. */
    realmrun_redraw_wake(&rd);
    realmrun_redraw_mark_all(&rd);

    int touch_active = 0;
    int touch_dragged = 0;
    uint32_t touch_down_ms = 0;
    int touch_long_fired = 0;
    int touch_down_gx = 0, touch_down_gy = 0;
    int touch_last_gx = 0, touch_last_gy = 0;
    int minimap_dragging = 0;
    int rmb_drag_down = 0, rmb_drag_moved = 0;
    Uint8 rmb_drag_btn = 0;
    int rmb_drag_start_x = 0, rmb_drag_start_y = 0;
    int rmb_drag_last_x = 0, rmb_drag_last_y = 0;
    int tip_pointer_outside = 0;
    int last_tip_sx = 0, last_tip_sy = 0, last_tip_tpx = 0;
    uint64_t last_tip_epoch = 0;
    int last_tip_blocked = -1;
    uint32_t end_turn_warn_ms = 0;
    int end_turn_warn_turn = -1;
    int end_turn_warn_side = -1;
    uint32_t end_turn_movement_seq = surf.movement_seq;

    sdl_phase("session", active_scn_dir);

    while (running && !g_quit_requested) {
        if (g_endgame_shown) {
            running = 0;
            break;
        }
        const int session_map_blocked = is_session_map_blocked(opts->session, &hud);
        if (session_map_blocked)
            realmrun_map_scroll_cancel(&ms, SDL_GetTicks());

        Uint32 now = SDL_GetTicks();
        int32_t touch_timeout = -1;
        if (opts->session && opts->session->opened && touch_active &&
            !touch_dragged && !touch_long_fired && !session_map_blocked &&
            !net_sync_pending &&
            (net.mode == REALMRUN_NET_NONE ||
             opts->session->session.game.current == (int)net.local_side) &&
            touch_down_gx >= map_dst_x && touch_down_gx < map_dst_x + map_view_w &&
            touch_down_gy >= map_dst_y && touch_down_gy < map_dst_y + map_view_h) {
            uint32_t held_ms = (uint32_t)(now - touch_down_ms);
            if (held_ms >= 450u) {
                const realmrun_frontend_session *fs = opts->session;
                int tp = (int)(fs->view.tile_px ? fs->view.tile_px : 48u);
                int tx = ((int)fs->view.scroll_x + (touch_down_gx - map_dst_x)) / tp;
                int ty = ((int)fs->view.scroll_y + (touch_down_gy - map_dst_y)) / tp;
                int max_tx = (int)fs->scene.map->width - 1;
                int max_ty = (int)fs->scene.map->height - 1;
                if (tx < 0) tx = 0;
                if (ty < 0) ty = 0;
                if (tx > max_tx) tx = max_tx;
                if (ty > max_ty) ty = max_ty;
                touch_long_fired = 1;
                realmrun_hud_open_inspect(&hud, (unsigned)tx, (unsigned)ty);
                sdl_sfx_trigger(g_loop_audio, REALMRUN_SFX_UI_CLICK);
                realmrun_redraw_mark_all(&rd);
            } else {
                touch_timeout = (int32_t)(450u - held_ms);
            }
        }
        if (lan_beacon.is_host) {
            uint8_t players = (uint8_t)(1 + realmrun_net_mp_peer_count(&net));
            if (players != lan_beacon.player_count)
                realmrun_net_lan_discovery_update_host(&lan_beacon, lan_beacon.scenario,
                                                        players, lan_beacon.max_players);
            realmrun_net_lan_discovery_tick(&lan_beacon, now);
        }
        if (net_client && !net.connected && net_reconn_attempts < 5 &&
            SDL_TICKS_PASSED(now, net_reconn_next_ms)) {
            net_reconn_attempts++;
            if (realmrun_net_mp_join_start_with_token(&net, hn, pt, "Client",
                                                     net_client_token) == REALMRUN_OK) {
                snprintf(net_banner, sizeof(net_banner), "LAN reconnected — syncing state");
                net_banner_until = SDL_GetTicks() + 5000u;
            } else if (net_reconn_attempts < 5) {
                snprintf(net_banner, sizeof(net_banner), "LAN disconnected — reconnecting (%d/5)...",
                         net_reconn_attempts + 1);
                net_reconn_next_ms = SDL_GetTicks() + 2000u;
                net_banner_until = net_reconn_next_ms;
            } else {
                snprintf(net_banner, sizeof(net_banner), "LAN disconnected — reconnect failed");
                net_banner_until = SDL_GetTicks() + 5000u;
            }
            realmrun_redraw_mark_all(&rd);
        }
        if (net_banner[0] && SDL_TICKS_PASSED(now, net_banner_until)) {
            net_banner[0] = '\0';
            realmrun_redraw_mark_all(&rd);
        }
        if (surf.allied_notice_timed && SDL_TICKS_PASSED(now, surf.allied_notice_until)) {
            surf.allied_notice_timed = 0;
            realmrun_redraw_mark_all(&rd);
        }
        if (disband_idx >= 0 && disband_prompt_shown &&
            SDL_TICKS_PASSED(now, disband_until)) {
            disband_idx = -1;
            disband_prompt_shown = 0;
            disband_gen = 0u;
            disband_until = 0u;
            realmrun_redraw_mark_all(&rd);
        }
        if (disband_banner[0] && !(disband_idx >= 0 && !disband_prompt_shown) &&
            disband_banner_timed && SDL_TICKS_PASSED(now, disband_banner_until)) {
            disband_banner[0] = '\0';
            disband_banner_timed = 0;
            realmrun_redraw_mark_all(&rd);
        }
        if (g_ui_banner[0] && SDL_TICKS_PASSED(now, g_ui_banner_until)) {
            g_ui_banner[0] = '\0';
            g_ui_banner_until = 0;
            realmrun_redraw_mark_all(&rd);
        }

        if (!realmrun_redraw_should_present(&rd)) {
            /* Nothing to draw: block until an event or the timer deadline. */
            int32_t timeout = realmrun_redraw_wait_timeout_ms(&rd, now);
            if (touch_timeout >= 0 && (timeout < 0 || timeout > touch_timeout))
                timeout = touch_timeout;
            if (surf.allied_notice_timed) {
                int32_t notice_timeout = SDL_TICKS_PASSED(now, surf.allied_notice_until)
                    ? 0 : (int32_t)(surf.allied_notice_until - now);
                if (timeout < 0 || timeout > notice_timeout)
                    timeout = notice_timeout;
            }
            if (disband_banner[0] && disband_banner_timed) {
                int32_t banner_timeout = SDL_TICKS_PASSED(now, disband_banner_until)
                    ? 0 : (int32_t)(disband_banner_until - now);
                if (timeout < 0 || timeout > banner_timeout)
                    timeout = banner_timeout;
            }
            if (g_ui_banner[0]) {
                int32_t banner_timeout = SDL_TICKS_PASSED(now, g_ui_banner_until)
                    ? 0 : (int32_t)(g_ui_banner_until - now);
                if (timeout < 0 || timeout > banner_timeout)
                    timeout = banner_timeout;
            }
            if (sdl_any_stick_deflected(NULL, NULL)) {
                if (timeout < 0 || timeout > 16)
                    timeout = 16;
            } else if (hud.cursor_visible) {
                if (timeout < 0 || timeout > 150)
                    timeout = 150;
            } else if (opts->session && opts->session->opened &&
                       !(SDL_GetWindowFlags(win) & (SDL_WINDOW_HIDDEN | SDL_WINDOW_MINIMIZED)) &&
                       !is_session_map_blocked(opts->session, &hud)) {
                if (timeout < 0 || timeout > 300)
                    timeout = 300;
            }
            if ((net.mode == REALMRUN_NET_HOST || (net_client && net.connected)) &&
                (timeout < 0 || timeout > 80))
                timeout = 80;
            if (net_client && !net.connected && net_reconn_attempts < 5) {
                int32_t reconnect_timeout = SDL_TICKS_PASSED(now, net_reconn_next_ms)
                    ? 0 : (int32_t)(net_reconn_next_ms - now);
                if (timeout < 0 || timeout > reconnect_timeout)
                    timeout = reconnect_timeout;
            }
            if (net_banner[0]) {
                int32_t banner_timeout = SDL_TICKS_PASSED(now, net_banner_until)
                    ? 0 : (int32_t)(net_banner_until - now);
                if (timeout < 0 || timeout > banner_timeout)
                    timeout = banner_timeout;
            }
            if (g_march.active && (!g_march.needs_present || g_march.present_retry_armed) &&
                !(SDL_GetWindowFlags(win) & (SDL_WINDOW_HIDDEN | SDL_WINDOW_MINIMIZED))) {
                Uint32 now_m = SDL_GetTicks();
                Uint32 march_rem = SDL_TICKS_PASSED(now_m, g_march.next_tick)
                    ? 0u : (g_march.next_tick - now_m);
                int march_timeout = (march_rem > (Uint32)INT_MAX) ? INT_MAX : (int)march_rem;
                if (timeout < 0 || timeout > march_timeout)
                    timeout = march_timeout;
            }
            SDL_Event ev;
            int got;
            if (timeout < 0)
                got = SDL_WaitEvent(&ev);
            else
                got = SDL_WaitEventTimeout(&ev, timeout);

            realmrun_redraw_wake(&rd); /* one wake per WaitEvent(Timeout) return */

            if (net.mode != REALMRUN_NET_NONE && opts->session && opts->session->opened) {
                int was_connected = net.connected;
                realmrun_net_event nev;
                while (realmrun_net_mp_poll(&net, 0, &nev) > 0) {
                    if (nev.type == REALMRUN_NET_MSG_HELLO &&
                        net.mode == REALMRUN_NET_HOST) {
                        uint8_t *sbuf = NULL;
                        size_t slen = 0;
                        if (realmrun_frontend_session_save_blob(opts->session, &sbuf, &slen) == REALMRUN_OK) {
                            (void)realmrun_net_mp_send_state(&net, nev.peer_index,
                                                             (uint8_t)opts->session->session.game.current,
                                                             sbuf, slen);
                            free(sbuf);
                        }
                        snprintf(net_banner, sizeof(net_banner), "PEER %.*s JOINED (SIDE %u)",
                                 REALMRUN_NET_NAME_MAX - 1, net.peers[nev.peer_index].name,
                                 (unsigned)nev.flags);
                        net_banner_until = SDL_GetTicks() + 4500u;
                        realmrun_redraw_mark_all(&rd);
                    } else if ((nev.type == REALMRUN_NET_MSG_SYNC_STATE ||
                                nev.type == REALMRUN_NET_MSG_TURN_DONE) &&
                               nev.payload && nev.len > 0 &&
                               ((net.mode == REALMRUN_NET_CLIENT && nev.peer_index == 0) ||
                                (net.mode == REALMRUN_NET_HOST &&
                                 nev.type == REALMRUN_NET_MSG_TURN_DONE &&
                                 nev.peer_index >= 0 && nev.peer_index < REALMRUN_NET_MAX_PEERS &&
                                 opts->session->session.game.current >= 1 &&
                                 net.peers[nev.peer_index].side ==
                                     (uint8_t)opts->session->session.game.current))) {
                        /* RRM1 is cooperative trusted-LAN hotseat-over-TCP:
                         * validate turn snapshots structurally on the host
                         * before committing or broadcasting them. */
                        if (net.mode == REALMRUN_NET_HOST &&
                            !sdl_lan_validate_peer_turn(opts->session,
                                net.peers[nev.peer_index].side, nev.flags,
                                nev.payload, nev.len)) {
                            realmrun_net_mp_event_free(&nev);
                            continue;
                        }
                        realmrun_err loaded = realmrun_frontend_session_load_blob(
                            opts->session, nev.payload, nev.len);
                        if (loaded == REALMRUN_OK) {
                            if (net.mode == REALMRUN_NET_CLIENT &&
                                nev.type == REALMRUN_NET_MSG_SYNC_STATE)
                                net_reconn_attempts = 0;
                            if (net_client)
                                net_sync_pending = 0;
                            sdl_reset_march();
                            disband_idx = -1;
                            disband_prompt_shown = 0;
                            disband_gen = 0u;
                            disband_until = 0u;
                            disband_banner[0] = '\0';
                            disband_banner_timed = 0;
                            if (net.mode == REALMRUN_NET_HOST) {
                                uint8_t cur_s = nev.flags;
                                for (int pi = 0; pi < REALMRUN_NET_MAX_PEERS; pi++) {
                                    if (pi != nev.peer_index && net.peers[pi].active) {
                                        (void)realmrun_net_mp_send_state(&net, pi, cur_s,
                                                                         nev.payload, nev.len);
                                    }
                                }
                            }
                            sdl_clear_turn_gate(opts->session, &hud);
                            realmrun_hud_sync(&hud, opts->session);
                            sdl_focus_active_side_stack(opts->session, &hud);
                            (void)sdl_update_eliminations_and_check_endgame(
                                &surf, opts->session, &hud);
                            g_hover_world_epoch++;
                            if (hud.cursor_visible)
                                sdl_update_hover_path_and_cursor(
                                    opts->session, &hud, hud.cursor_x, hud.cursor_y,
                                    map_dst_x, map_dst_y, map_view_w, map_view_h,
                                    is_session_map_blocked(opts->session, &hud) ||
                                    opts->session->session.game.current != (int)net.local_side);
                            snprintf(net_banner, sizeof(net_banner),
                                     "NETWORK SYNC: TURN %u SIDE %d",
                                     (unsigned)opts->session->session.game.turn,
                                     opts->session->session.game.current);
                            net_banner_until = SDL_GetTicks() + 3500u;
                            realmrun_redraw_mark_all(&rd);
                        }
                    } else if (nev.type == REALMRUN_NET_MSG_CHAT && nev.payload) {
                        snprintf(net_banner, sizeof(net_banner), "CHAT: %.*s",
                                 (int)(nev.len > 96 ? 96 : nev.len),
                                 (const char *)nev.payload);
                        net_banner_until = SDL_GetTicks() + 5000u;
                        realmrun_redraw_mark_all(&rd);
                    } else if (nev.type == REALMRUN_NET_MSG_BYE && !net_client) {
                        snprintf(net_banner, sizeof(net_banner), "NETWORK PEER DISCONNECTED");
                        net_banner_until = SDL_GetTicks() + 5000u;
                        realmrun_redraw_mark_all(&rd);
                    }
                    realmrun_net_mp_event_free(&nev);
                    if (g_endgame_shown)
                        break;
                }
                if (net_client && was_connected && !net.connected) {
                    net_sync_pending = 1;
                    net_reconn_next_ms = SDL_GetTicks() + 2000u;
                    snprintf(net_banner, sizeof(net_banner),
                             "LAN disconnected — reconnecting (%d/5)...", 1);
                    net_banner_until = net_reconn_next_ms;
                    realmrun_redraw_mark_all(&rd);
                }
                if (g_endgame_shown)
                    break;
            }

            {
                int s_blocked = is_session_map_blocked(opts->session, &hud);
                uint32_t s_now = SDL_GetTicks();

                /* Right Stick: smoothly pans tactical map camera (never shows cursor). */
                (void)sdl_poll_right_stick_camera(opts->session, &rd, s_blocked);

                /* Left Stick: moves pointer on tactical map; in modals/banners acts as D-pad with no cursor. */
                if (s_blocked) {
                    int ms_dx = 0, ms_dy = 0;
                    if (sdl_poll_menu_stick_nav(&ms_dx, &ms_dy)) {
                        g_cursor_visible = 0;
                        hud.cursor_visible = 0;
                        if (opts->session && realmrun_hud_blocks_map_input(&hud)) {
                            realmrun_hud_action mact = REALMRUN_HUD_ACT_NONE;
                            if (ms_dx < 0)      mact = realmrun_hud_button_action(&hud, REALMRUN_CBTN_DPAD_LEFT);
                            else if (ms_dx > 0) mact = realmrun_hud_button_action(&hud, REALMRUN_CBTN_DPAD_RIGHT);
                            else if (ms_dy < 0) mact = realmrun_hud_button_action(&hud, REALMRUN_CBTN_DPAD_UP);
                            else if (ms_dy > 0) mact = realmrun_hud_button_action(&hud, REALMRUN_CBTN_DPAD_DOWN);
                            if (mact != REALMRUN_HUD_ACT_NONE) {
                                realmrun_hud_result mres = REALMRUN_HUD_RES_NONE;
                                realmrun_hud_apply_action(&hud, opts->session, mact, &mres);
                                sdl_compact_defers(opts->session);
                            }
                        }
                        realmrun_redraw_mark_all(&rd);
                    }
                } else if (sdl_poll_left_stick_cursor(game_w, game_h)) {
                    tip_pointer_outside = 0;
                    hud.cursor_visible = 1;
                    sdl_update_hover_path_and_cursor(
                        opts->session, &hud, g_cursor_x, g_cursor_y,
                        map_dst_x, map_dst_y, map_view_w, map_view_h,
                        s_blocked);
                    if (opts->session) {
                        /* Camera panning is on the Right Stick; do not edge-scroll with Left Stick pointer. */
                        realmrun_map_scroll_pointer_leave(&ms, s_now);
                    }
                    realmrun_redraw_mark_all(&rd);
                } else if (hud.cursor_visible) {
                    uint8_t anim = (uint8_t)((SDL_GetTicks() / 150u) & 3u);
                    if (anim != hud.cursor_anim) {
                        hud.cursor_anim = anim;
                        realmrun_redraw_mark_all(&rd);
                    }
                }
            }

            if (got) {
                do {
                    if (ev.type != SDL_MOUSEMOTION && ev.type != SDL_CONTROLLERAXISMOTION)
                        g_hover_world_epoch++;
                    if (g_quit_requested) { running = 0; break; }
                    if (sdl_display_shortcut(&ev)) {
                        realmrun_redraw_mark_all(&rd);
                        continue;
                    }
                    uint8_t input_mode = hud.input_mode;
                    const int deadzone = 8500;
                    if (ev.type == SDL_CONTROLLERBUTTONDOWN ||
                        ev.type == SDL_JOYBUTTONDOWN || ev.type == SDL_JOYHATMOTION ||
                        (ev.type == SDL_CONTROLLERAXISMOTION &&
                         (ev.caxis.value < -deadzone || ev.caxis.value > deadzone))) {
                        input_mode = 1;
                    } else if (ev.type == SDL_FINGERDOWN) {
                        input_mode = 2;
                    } else if (ev.type == SDL_KEYDOWN ||
                               (ev.type == SDL_MOUSEMOTION && ev.motion.which != SDL_TOUCH_MOUSEID) ||
                               (ev.type == SDL_MOUSEBUTTONDOWN && ev.button.which != SDL_TOUCH_MOUSEID)) {
                        input_mode = 0;
                    }
                    if (hud.input_mode != input_mode) {
                        hud.input_mode = input_mode;
                        realmrun_redraw_mark_all(&rd);
                    }
                    /* Session gameplay input (session mode only): scroll/zoom
                     * deltas and HUD actions, applied after the switch. */
                    int dz = 0;
                    uint32_t ev_now = SDL_GetTicks();
                    realmrun_hud_action hud_act = REALMRUN_HUD_ACT_NONE;
                    const int modal_open = opts->session ? realmrun_hud_blocks_map_input(&hud) : 0;
                    const int banner_or_modals = opts->session
                        ? (realmrun_frontend_session_banner_up(opts->session) ||
                           realmrun_frontend_session_modals_up(opts->session))
                        : 0;
                    const int net_wait_remote =
                        net_sync_pending ||
                        (net.mode != REALMRUN_NET_NONE && opts->session && opts->session->opened &&
                         opts->session->session.game.current != (int)net.local_side);
                    const int map_blocked = is_session_map_blocked(opts->session, &hud) ||
                                            net_wait_remote;
                    if (map_blocked) {
                        minimap_dragging = 0;
                        rmb_drag_down = 0;
                        realmrun_map_scroll_cancel(&ms, ev_now);
                    }
                    if (opts->session &&
                        realmrun_map_scroll_wait_timeout_ms(&ms, ev_now) == 0) {
                        realmrun_map_scroll_tick(&ms, ev_now, NULL);
                    }
                    int pdx = 0, pdy = 0, pa = 0, pb = 0, px = 0, py = 0, pst = 0, pbk = 0, plb = 0, prb = 0;
                    int has_pad = sdl_extract_pad_nav(&ev, &pdx, &pdy, &pa, &pb, &px, &py, &pst, &pbk, &plb, &prb);

                    if (disband_idx >= 0) {
                        int is_plain_del = ev.type == SDL_KEYDOWN &&
                            ev.key.keysym.sym == SDLK_DELETE &&
                            (ev.key.keysym.mod & (KMOD_CTRL | KMOD_ALT | KMOD_SHIFT | KMOD_GUI)) == 0;
                        int user_input = has_pad || ev.type == SDL_KEYDOWN ||
                            ev.type == SDL_MOUSEBUTTONDOWN || ev.type == SDL_MOUSEWHEEL ||
                            ev.type == SDL_FINGERDOWN || ev.type == SDL_FINGERUP ||
                            ev.type == SDL_CONTROLLERBUTTONDOWN || ev.type == SDL_JOYBUTTONDOWN ||
                            ev.type == SDL_JOYHATMOTION;
                        if ((user_input && !is_plain_del) ||
                            (is_plain_del && (SDL_GetWindowFlags(win) & (SDL_WINDOW_HIDDEN | SDL_WINDOW_MINIMIZED)) != 0) || (ev.type == SDL_WINDOWEVENT && (ev.window.event == SDL_WINDOWEVENT_FOCUS_LOST || ev.window.event == SDL_WINDOWEVENT_HIDDEN || ev.window.event == SDL_WINDOWEVENT_MINIMIZED))) {
                            disband_idx = -1;
                            disband_prompt_shown = 0;
                            disband_gen = 0u;
                            disband_until = 0u;
                            disband_banner[0] = '\0';
                            disband_banner_timed = 0;
                            realmrun_redraw_mark_all(&rd);
                        }
                    }

                    if (has_pad) {
                        if (pbk) {
                            if (opts->session && modal_open)
                                hud_act = realmrun_hud_key_action(&hud, REALMRUN_KEY_ESC);
                            else {
                                sdl_reset_march();
                                running = 0;
                            }
                        } else if (opts->session) {
                            if (!modal_open && banner_or_modals && (pa || pb || px || py || pst)) {
                                g_cursor_visible = 0;
                                hud.cursor_visible = 0;
                                hud_act = REALMRUN_HUD_ACT_CONFIRM;
                            } else if (pst) {
                                g_cursor_visible = 0;
                                hud.cursor_visible = 0;
                                hud_act = realmrun_hud_button_action(&hud, REALMRUN_CBTN_START);
                            } else if (pa) {
                                if (modal_open) {
                                    g_cursor_visible = 0;
                                    hud.cursor_visible = 0;
                                    hud_act = realmrun_hud_button_action(&hud, REALMRUN_CBTN_A);
                                } else if (hud.cursor_visible) {
                                    /* Left-Stick pointer is active -> A clicks under pointer! */
                                    sdl_handle_session_click(&surf, opts, &hud, &rd,
                                                             framed_hud, map_dst_x, map_dst_y,
                                                             map_view_w, map_view_h,
                                                             map_blocked, modal_open,
                                                             banner_or_modals, net_wait_remote, 2,
                                                             hud.cursor_x, hud.cursor_y,
                                                             &hud_act);
                                    g_hover_world_epoch++;
                                    sdl_update_hover_path_and_cursor(
                                        opts->session, &hud, hud.cursor_x, hud.cursor_y,
                                        map_dst_x, map_dst_y, map_view_w, map_view_h,
                                        is_session_map_blocked(opts->session, &hud));
                                } else if (!map_blocked) {
                                    sdl_cancel_march(opts->session, &hud, &rd);
                                    sdl_cycle_selected_stack(opts->session, &hud);
                                    realmrun_redraw_mark_all(&rd);
                                }
                            } else if (pb) {
                                g_cursor_visible = 0;
                                hud.cursor_visible = 0;
                                const int sel = hud.selected_stack_index;
                                const int valid_sel = sel >= 0 && sel < REALMRUN_STACK_POOL;
                                const realmrun_stack *sel_s = (opts->session && valid_sel)
                                    ? realmrun_stack_at_const(&opts->session->session.game.stacks, sel)
                                    : NULL;
                                int has_sub = sdl_has_selected_subset(sel_s, &hud);
                                if (!modal_open &&
                                    (g_march.active || (hud.path_len > 0 && g_path_is_hover) ||
                                     (!map_blocked && (hud.path_len > 0 ||
                                                       (has_sub && g_subset_plot[sel].gen != 0u &&
                                                        g_subset_plot[sel].gen == opts->session->session.game.stacks.slot_gen[sel] &&
                                                        g_subset_plot[sel].mask == hud.sidebar_unit_sel_mask &&
                                                        g_subset_plot[sel].tx != UINT16_MAX) ||
                                                       (valid_sel && !has_sub && hud.stack_has_goal[sel]))))) {
                                    sdl_cancel_march(opts->session, &hud, &rd);
                                    if (!map_blocked && valid_sel && !has_sub) {
                                        g_full_touch_gen = 0u;
                                        hud.stack_has_goal[sel] = 0u;
                                        g_goal_gen[sel] = 0u;
                                    }
                                    hud.path_len = 0;
                                    if (!map_blocked && has_sub)
                                        sdl_clear_subset_plot(sel);
                                    g_path_is_hover = 0;
                                    g_path_gen = 0u;
                                    hud.path_start = 0;
                                    hud.path_tiers_explicit = 0u;
                                    realmrun_redraw_mark_all(&rd);
                                } else {
                                    hud_act = realmrun_hud_button_action(&hud, REALMRUN_CBTN_B);
                                }
                            } else if (px && !map_blocked) {
                                g_cursor_visible = 0;
                                hud.cursor_visible = 0;
                                sdl_cancel_march(opts->session, &hud, &rd);
                                sdl_cycle_selected_stack(opts->session, &hud);
                                realmrun_redraw_mark_all(&rd);
                            } else if (py && !map_blocked) {
                                g_cursor_visible = 0;
                                hud.cursor_visible = 0;
                                hud_act = realmrun_hud_button_action(&hud, REALMRUN_CBTN_Y);
                            } else if (prb && !map_blocked) {
                                g_cursor_visible = 0;
                                hud.cursor_visible = 0;
                                dz = 1;
                            } else if (plb && !map_blocked) {
                                g_cursor_visible = 0;
                                hud.cursor_visible = 0;
                                dz = -1;
                            } else if (pdx != 0 || pdy != 0) {
                                g_cursor_visible = 0;
                                hud.cursor_visible = 0;
                                if (g_path_is_hover) {
                                    hud.path_len = 0;
                                    g_path_is_hover = 0;
                                    g_path_gen = 0u;
                                    hud.path_start = 0;
                                }
                                if (modal_open) {
                                    if (pdx < 0)      hud_act = realmrun_hud_button_action(&hud, REALMRUN_CBTN_DPAD_LEFT);
                                    else if (pdx > 0) hud_act = realmrun_hud_button_action(&hud, REALMRUN_CBTN_DPAD_RIGHT);
                                    else if (pdy < 0) hud_act = realmrun_hud_button_action(&hud, REALMRUN_CBTN_DPAD_UP);
                                    else if (pdy > 0) hud_act = realmrun_hud_button_action(&hud, REALMRUN_CBTN_DPAD_DOWN);
                                } else if (!map_blocked) {
                                    if (!sdl_step_selected_stack_manual(&surf, opts->session, &hud, &rd, pdx, pdy)) {
                                        if (pdx < 0)      realmrun_map_scroll_key_tap(&ms, REALMRUN_SCROLL_DIR_LEFT, ev_now);
                                        else if (pdx > 0) realmrun_map_scroll_key_tap(&ms, REALMRUN_SCROLL_DIR_RIGHT, ev_now);
                                        if (pdy < 0)      realmrun_map_scroll_key_tap(&ms, REALMRUN_SCROLL_DIR_UP, ev_now);
                                        else if (pdy > 0) realmrun_map_scroll_key_tap(&ms, REALMRUN_SCROLL_DIR_DOWN, ev_now);
                                    }
                                }
                            }
                        }
                    } else switch (ev.type) {
                    case SDL_QUIT:
                        sdl_reset_march();
                        g_quit_requested = 1;
                        running = 0;
                        break;
                    case SDL_MOUSEWHEEL:
                        if (opts->session && !map_blocked && ev.wheel.y != 0)
                            dz = (ev.wheel.y > 0) ? 1 : -1;
                        break;
                    case SDL_KEYDOWN: {
                        const int mod = (int)ev.key.keysym.mod;
                        const int ctrl = (mod & KMOD_CTRL) != 0;
                        const int shift = (mod & KMOD_SHIFT) != 0;
                        const int alt = (mod & KMOD_ALT) != 0;
                        const int repeat = ev.key.repeat != 0;
                        const SDL_Keycode sym = ev.key.keysym.sym;
                        if (sdl_is_fullscreen_key(sym, ev.key.keysym.mod)) {
                            if (!repeat) sdl_toggle_fullscreen(win);
                            realmrun_redraw_mark_all(&rd);
                            break;
                        }
                        g_cursor_visible = 0;
                        hud.cursor_visible = 0;
                        /* Clear transient mouse-hover preview whenever keyboard input hides the mouse cursor, so Escape acts directly on committed routes or stack selection instead of consuming a press on a hidden hover preview. */
                        if (g_path_is_hover && (sym != SDLK_ESCAPE || !net_wait_remote)) {
                            hud.path_len = 0;
                            hud.path_start = 0;
                            hud.path_tiers_explicit = 0u;
                            g_path_is_hover = 0;
                            g_path_gen = 0u;
                            realmrun_redraw_mark_all(&rd);
                        }
                        if (alt) break;
                        if (!repeat && ctrl && !shift && sym == SDLK_q) {
                            sdl_reset_march();
                            g_quit_requested = 1;
                            running = 0;
                            break;
                        }
                        if (!repeat && ctrl && !shift && sym == SDLK_e) {
                            if (opts->session && !modal_open && !hud.spell_target_active && !net_wait_remote &&
                                !realmrun_frontend_session_is_paused(opts->session) &&
                                !realmrun_frontend_session_is_defeated(opts->session)) {
                                if (banner_or_modals)
                                    hud_act = REALMRUN_HUD_ACT_CONFIRM;
                                else if (!map_blocked)
                                    hud_act = REALMRUN_HUD_ACT_END_TURN;
                            }
                            break;
                        }
                        /* Preserve legacy F5 quick-save when save_path is set;
                         * Shift+F5 (or F5 without save_path) opens Gold Report tab 2. */
                        if (!repeat && !shift &&
                            ((ctrl && sym == SDLK_s) || (!ctrl && sym == SDLK_F5 && opts->save_path))) {
                            if (opts->session && opts->save_path) {
                                realmrun_err se = realmrun_frontend_session_save_file(opts->session, opts->save_path);
                                snprintf(g_ui_banner, sizeof(g_ui_banner), "%s",
                                         se == REALMRUN_OK ? "GAME SAVED" : "SAVE FAILED");
                                g_ui_banner_until = ev_now + 2500u;
                                realmrun_redraw_mark_all(&rd);
                            }
                            break;
                        }
                        if (repeat && ((ctrl && (sym == SDLK_q || sym == SDLK_e || sym == SDLK_s)) || (!ctrl && !shift && sym == SDLK_F5 && opts->save_path)))
                            break;
                        if (ctrl) break;
                        if (!opts->session) { if (!repeat && sym == SDLK_ESCAPE) running = 0; break; }
                        switch (sym) {
                        case SDLK_ESCAPE: {
                            if (repeat) break;
                            int sel = hud.selected_stack_index;
                            int valid_sel = sel >= 0 && sel < REALMRUN_STACK_POOL;
                            const realmrun_stack *sel_s = (opts->session && valid_sel)
                                ? realmrun_stack_at_const(&opts->session->session.game.stacks, sel)
                                : NULL;
                            int has_sub = sdl_has_selected_subset(sel_s, &hud);
                            if (modal_open) {
                                hud_act = realmrun_hud_key_action(&hud, REALMRUN_KEY_ESC);
                            } else if (hud.spell_target_active) {
                                hud_act = REALMRUN_HUD_ACT_BACK;
                            } else if (net_wait_remote) {
                                running = 0;
                            } else if ((!map_blocked && g_march.active) ||
                                       (hud.path_len > 0 && !g_path_is_hover) ||
                                       (has_sub && g_subset_plot[sel].gen != 0u &&
                                        g_subset_plot[sel].gen == opts->session->session.game.stacks.slot_gen[sel] &&
                                        g_subset_plot[sel].mask == hud.sidebar_unit_sel_mask &&
                                        g_subset_plot[sel].tx != UINT16_MAX) ||
                                       (valid_sel && !has_sub && hud.stack_has_goal[sel])) {
                                sdl_cancel_march(opts->session, &hud, &rd);
                                hud.path_len = 0; hud.path_start = 0; hud.path_tiers_explicit = 0u;
                                g_path_is_hover = 0;
                                g_path_gen = 0u;
                                if (valid_sel && !has_sub) {
                                    g_full_touch_gen = 0u;
                                    hud.stack_has_goal[sel] = 0u;
                                    g_goal_gen[sel] = 0u;
                                }
                                if (has_sub)
                                    sdl_clear_subset_plot(sel);
                                realmrun_redraw_mark_all(&rd);
                            } else if (hud.selected_stack_index >= 0) {
                                g_full_touch_gen = 0u;
                                realmrun_hud_select_stack(&hud, opts->session, -1);
                                realmrun_redraw_mark_all(&rd);
                            } else {
                                running = 0;
                            }
                            break;
                        }
                        case SDLK_DELETE: {
                            if (repeat || (mod & (KMOD_CTRL | KMOD_ALT | KMOD_SHIFT | KMOD_GUI)) != 0 || map_blocked || net_wait_remote || !opts->session || !opts->session->opened || (SDL_GetWindowFlags(win) & (SDL_WINDOW_HIDDEN | SDL_WINDOW_MINIMIZED)) != 0) break;
                            realmrun_game *g = &opts->session->session.game;
                            if (net_sync_pending ||
                                (net.mode != REALMRUN_NET_NONE && g->current != (int)net.local_side))
                                break;
                            int idx = hud.selected_stack_index;
                            realmrun_stack *s = realmrun_stack_at(&g->stacks, idx);
                            if (!s || !s->used || s->count <= 0 || s->side != g->current ||
                                s->count > REALMRUN_STACK_MAX_UNITS)
                                break;
                            unsigned full = (1u << s->count) - 1u;
                            uint8_t mask = (uint8_t)(hud.sidebar_unit_sel_mask & full);
                            if (mask == 0u) break;

                            sdl_cancel_march(opts->session, &hud, &rd);
                            if (!disband_prompt_shown ||
                                SDL_TICKS_PASSED(disband_shown_at, ev.key.timestamp) ||
                                disband_idx != idx || disband_side != g->current ||
                                disband_mask != mask || disband_gen != g->stacks.slot_gen[idx] ||
                                SDL_TICKS_PASSED(ev_now, disband_until) ||
                                !sdl_stacks_equal_for_disband(s, &disband_snap)) {
                                int count = 0;
                                for (int u = 0; u < s->count; u++)
                                    count += (mask >> u) & 1u;
                                if (mask == full) {
                                    snprintf(disband_banner, sizeof(disband_banner),
                                             "PRESS DEL AGAIN TO DISBAND ALL %d UNIT%s",
                                             count, count == 1 ? "" : "S");
                                } else {
                                    snprintf(disband_banner, sizeof(disband_banner),
                                             "PRESS DEL AGAIN TO DISBAND %d OF %d UNITS",
                                             count, s->count);
                                }
                                disband_idx = idx;
                                disband_prompt_shown = 0;
                                disband_side = g->current;
                                disband_mask = mask;
                                disband_snap = *s;
                                disband_gen = g->stacks.slot_gen[idx];
                                disband_until = 0u;
                                disband_banner_timed = 0;
                                realmrun_redraw_mark_all(&rd);
                                break;
                            }

                            disband_idx = -1;
                            disband_prompt_shown = 0;
                            disband_gen = 0u;
                            disband_until = 0u;
                            disband_banner[0] = '\0';
                            disband_banner_timed = 0;

                            realmrun_stack kept_s = *s;
                            kept_s.unit_move_types_valid = 0u;
                            kept_s.spent_zero_cap = 0u;
                            int kept = 0;
                            int disband_new_u[REALMRUN_STACK_MAX_UNITS];
                            for (int u = 0; u < REALMRUN_STACK_MAX_UNITS; u++)
                                disband_new_u[u] = -1;
                            for (int u = 0; u < s->count; u++) {
                                unsigned bit = 1u << u;
                                if (mask & bit)
                                    continue;
                                disband_new_u[u] = kept;
                                kept_s.units[kept] = s->units[u];
                                kept_s.unit_move_types[kept] = s->unit_move_types[u];
                                if (s->unit_move_types_valid & bit)
                                    kept_s.unit_move_types_valid |= (uint8_t)(1u << kept);
                                if (s->spent_zero_cap & bit)
                                    kept_s.spent_zero_cap |= (uint8_t)(1u << kept);
                                kept++;
                            }
                            kept_s.count = kept;
                            if (kept > 0) {
                                realmrun_game_recompute_stack_move_type(g, &kept_s);
                                int stranded = kept_s.move_type == REALMRUN_MOVE_NAVAL &&
                                    realmrun_stack_naval_kind(&kept_s) < 0;
                                if (g->map && kept_s.move_type != s->move_type) {
                                    realmrun_move_cost_table mct;
                                    int slot0 = sdl_build_session_move_costs(opts->session, &mct);
                                    realmrun_move_type mt = (realmrun_move_type)kept_s.move_type;
                                    uint16_t cost = slot0
                                        ? realmrun_move_tile_cost_slot0(&mct, mt, g->map, s->x, s->y)
                                        : realmrun_move_tile_cost(&mct, mt, g->map, s->x, s->y);
                                    stranded |= cost == REALMRUN_COST_IMPASSABLE ||
                                        (mt == REALMRUN_MOVE_NAVAL && cost == 0u);
                                }
                                if (stranded) {
                                    snprintf(disband_banner, sizeof(disband_banner),
                                             "CANNOT STRAND UNITS ON IMPASSABLE TERRAIN");
                                    disband_banner_until = ev_now + 2500u;
                                    disband_banner_timed = 1;
                                    realmrun_redraw_mark_all(&rd);
                                    break;
                                }
                            }

                            for (int u = 0; u < s->count; u++) {
                                if (mask & (1u << u)) {
                                    int hid = realmrun_game_unit_hero_id(g, s->units[u].kind);
                                    if (hid >= 0)
                                        (void)realmrun_game_quest_hero_died(g, s->side, hid);
                                }
                            }
                            if (kept == 0) {
                                sdl_clear_stack_defer(idx);
                                realmrun_stack_free(&g->stacks, idx);
                            } else {
                                *s = kept_s;
                                sdl_remap_stack_defer(idx, g->stacks.slot_gen[idx], disband_new_u);
                                hud.sidebar_unit_sel_mask = 0xFFu;
                            }
                            g_full_touch_gen = 0u;
                            hud.stack_has_goal[idx] = 0u;
                            sdl_clear_subset_plot(idx);
                            g_goal_gen[idx] = 0u;
                            hud.path_len = 0;
                            hud.path_start = 0;
                            hud.path_tiers_explicit = 0u;
                            g_path_is_hover = 0;
                            g_path_gen = 0u;
                            realmrun_frontend_sync_heroes(opts->session);
                            realmrun_game_refresh_side_fog(g, g->current);
                            realmrun_session_sync_allied_fog(&opts->session->session);
                            if (kept == 0) {
                                int next = -1;
                                for (int step = 1; step < REALMRUN_STACK_POOL; step++) {
                                    int i = (idx + step) % REALMRUN_STACK_POOL;
                                    const realmrun_stack *candidate = realmrun_stack_at_const(&g->stacks, i);
                                    if (!candidate || !candidate->used || candidate->count <= 0 ||
                                        candidate->side != g->current)
                                        continue;
                                    if (candidate->x == disband_snap.x && candidate->y == disband_snap.y) {
                                        next = i;
                                        break;
                                    }
                                    if (next < 0)
                                        next = i;
                                }
                                realmrun_hud_select_stack(&hud, opts->session, next);
                                if (next >= 0)
                                    realmrun_frontend_focus_stack_hero(opts->session, next);
                            } else {
                                realmrun_frontend_focus_stack_hero(opts->session, idx);
                            }
                            realmrun_hud_sync(&hud, opts->session);
                            (void)sdl_update_eliminations_and_check_endgame(&surf, opts->session, &hud);
                            realmrun_redraw_mark_all(&rd);
                            break;
                        }
                        case SDLK_F10:
                            if (repeat) break;
                            if (!is_session_map_blocked(opts->session, &hud))
                                hud_act = REALMRUN_HUD_ACT_OPEN_OPTIONS;
                            else if (hud.dialog.kind == REALMRUN_HUD_MODAL_OPTIONS)
                                hud_act = REALMRUN_HUD_ACT_BACK;
                            break;
                        case SDLK_F1:
                        case SDLK_QUESTION:
                        case SDLK_SLASH:
                            if (repeat || (sym == SDLK_SLASH && !shift)) break;
                            if (!map_blocked)
                                hud_act = realmrun_hud_key_action(&hud, '?');
                            else if (hud.dialog.kind == REALMRUN_HUD_MODAL_HELP)
                                hud_act = REALMRUN_HUD_ACT_BACK;
                            break;
                        case SDLK_SPACE:
                            if (repeat) break;
                            if (shift) {
                                if (!modal_open && !banner_or_modals && !map_blocked) {
                                    sdl_cancel_march(opts->session, &hud, &rd);
                                    sdl_group_or_cycle_tile_stacks(opts->session, &hud);
                                    realmrun_redraw_mark_all(&rd);
                                }
                            } else if (hud.spell_target_active && !net_wait_remote &&
                                       hud.dialog.kind == REALMRUN_HUD_MODAL_NONE &&
                                       !banner_or_modals &&
                                       !realmrun_frontend_session_is_paused(opts->session) &&
                                       !realmrun_frontend_session_is_defeated(opts->session)) {
                                hud_act = realmrun_hud_key_action(&hud, ' ');
                            } else if (modal_open) {
                                if (!net_wait_remote || hud.dialog.kind == REALMRUN_HUD_MODAL_OPTIONS)
                                    hud_act = realmrun_hud_key_action(&hud, ' ');
                            } else if (banner_or_modals) {
                                if (!net_wait_remote)
                                    hud_act = REALMRUN_HUD_ACT_CONFIRM;
                            } else if (!map_blocked) {
                                hud_act = REALMRUN_HUD_ACT_END_TURN;
                            }
                            break;
                        case SDLK_TAB:
                        case SDLK_n:
                            if (repeat) break;
                            if (modal_open) {
                                if (sym == SDLK_TAB)
                                    hud_act = realmrun_hud_key_action(&hud, REALMRUN_KEY_TAB);
                            } else if (!map_blocked) {
                                sdl_cancel_march(opts->session, &hud, &rd);
                                sdl_select_next_unmoved_stack(opts->session, &hud);
                                realmrun_redraw_mark_all(&rd);
                            }
                            break;
                        case SDLK_F3: case SDLK_F4: case SDLK_F5: case SDLK_F6:
                        case SDLK_F7: case SDLK_F8: case SDLK_F9: {
                            if (repeat) break;
                            int rtab = (sym == SDLK_F9 && shift) ? REALMRUN_REPORT_SITES
                                                                : (int)(sym - SDLK_F3);
                            if (!map_blocked) {
                                sdl_cancel_march(opts->session, &hud, &rd);
                                hud.spell_target_active = 0;
                                hud.spell_target_idx = -1;
                                hud.spell_target_hero_id = -1;
                                hud.spell_target_name[0] = '\0';
                                hud.spell_target_error[0] = '\0';
                                memset(&hud.dialog, 0, sizeof(hud.dialog));
                                hud.dialog.kind = REALMRUN_HUD_MODAL_CITY_REPORT;
                                hud.dialog.report_kind = (uint8_t)rtab;
                                hud.dialog.target_side = opts->session->session.game.current;
                                realmrun_redraw_mark_all(&rd);
                            } else if (hud.dialog.kind == REALMRUN_HUD_MODAL_CITY_REPORT) {
                                if (hud.dialog.report_kind == (uint8_t)rtab) {
                                    hud_act = REALMRUN_HUD_ACT_BACK;
                                } else {
                                    hud.dialog.report_kind = (uint8_t)rtab;
                                    hud.dialog.report_scroll = 0;
                                    realmrun_redraw_mark_all(&rd);
                                }
                            }
                            break;
                        }
                        case SDLK_a: {
                            if (repeat || map_blocked || !opts->session || g_march.active) break;
                            int sel = hud.selected_stack_index;
                            const realmrun_stack_pool *st = &opts->session->session.game.stacks;
                            const realmrun_stack *sel_s = realmrun_stack_at_const(st, sel);
                            int has_subset = sdl_has_selected_subset(sel_s, &hud);
                            int subset_plotted = has_subset && !g_path_is_hover &&
                                                 sel >= 0 && sel < REALMRUN_STACK_POOL &&
                                                 g_subset_plot[sel].gen == st->slot_gen[sel] &&
                                                 g_subset_plot[sel].mask == hud.sidebar_unit_sel_mask &&
                                                 g_subset_plot[sel].tx != UINT16_MAX;
                            /* Hover previews are transient. March uses committed routes or saved goals. */
                            if (!g_path_is_hover && (!has_subset || subset_plotted) &&
                                sdl_can_march_hud_path(opts->session, &hud, sel, &rd)) {
                                int tx = (int)hud.path_x[hud.path_len - 1];
                                int ty = (int)hud.path_y[hud.path_len - 1];
                                if (subset_plotted) {
                                    tx = g_subset_plot[sel].tx;
                                    ty = g_subset_plot[sel].ty;
                                } else if (!has_subset && sel >= 0 && sel < REALMRUN_STACK_POOL &&
                                    hud.stack_has_goal[sel] && g_goal_gen[sel] != 0u &&
                                    g_goal_gen[sel] == opts->session->session.game.stacks.slot_gen[sel]) {
                                    tx = hud.stack_goal_x[sel];
                                    ty = hud.stack_goal_y[sel];
                                }
                                sdl_move_selected_stack_to(&surf, opts->session, &hud, &rd,
                                                           map_dst_x, map_dst_y, tx, ty);
                            } else if (has_subset && sel >= 0 && sel < REALMRUN_STACK_POOL &&
                                       g_subset_plot[sel].gen != 0u && g_subset_plot[sel].gen == st->slot_gen[sel] &&
                                       g_subset_plot[sel].mask == hud.sidebar_unit_sel_mask &&
                                       g_subset_plot[sel].tx != UINT16_MAX && g_subset_plot[sel].ty != UINT16_MAX) {
                                sdl_move_selected_stack_to(&surf, opts->session, &hud, &rd,
                                                           map_dst_x, map_dst_y,
                                                           g_subset_plot[sel].tx, g_subset_plot[sel].ty);
                            } else if (!has_subset && sel >= 0 && sel < REALMRUN_STACK_POOL && hud.stack_has_goal[sel]) {
                                if (g_goal_gen[sel] != 0u &&
                                    g_goal_gen[sel] == opts->session->session.game.stacks.slot_gen[sel]) {
                                    sdl_move_selected_stack_to(&surf, opts->session, &hud, &rd,
                                                               map_dst_x, map_dst_y,
                                                               hud.stack_goal_x[sel], hud.stack_goal_y[sel]);
                                } else {
                                    g_full_touch_gen = 0u;
                                    hud.stack_has_goal[sel] = 0u;
                                    g_goal_gen[sel] = 0u;
                                }
                            }
                            break;
                        }
                        case SDLK_BACKSPACE:
                            if (repeat) break;
                            if (!map_blocked && hud.selected_stack_index >= 0 &&
                                hud.selected_stack_index < REALMRUN_STACK_POOL) {
                                int sel = hud.selected_stack_index;
                                const realmrun_stack *sel_s = opts->session
                                    ? realmrun_stack_at_const(&opts->session->session.game.stacks, sel)
                                    : NULL;
                                int has_sub = sdl_has_selected_subset(sel_s, &hud);
                                sdl_cancel_march(opts->session, &hud, &rd);
                                hud.path_len = 0;
                                g_path_is_hover = 0;
                                g_path_gen = 0u;
                                hud.path_start = 0;
                                hud.path_tiers_explicit = 0u;
                                if (!has_sub) {
                                    g_full_touch_gen = 0u;
                                    hud.stack_has_goal[sel] = 0u;
                                    g_goal_gen[sel] = 0u;
                                }
                                if (has_sub)
                                    sdl_clear_subset_plot(sel);
                                realmrun_redraw_mark_all(&rd);
                            }
                            break;
                        case SDLK_HOME:
                        case SDLK_0:
                            if (repeat) break;
                            if (!map_blocked) {
                                sdl_center_capital_or_hero(opts->session, &hud, &rd);
                                realmrun_redraw_mark_all(&rd);
                            }
                            break;
                        case SDLK_d:
                            if (repeat) break;
                            if (shift && !map_blocked)
                                hud_act = REALMRUN_HUD_ACT_OPEN_DIPLO;
                            else if (!map_blocked && hud.selected_stack_index >= 0 &&
                                     hud.selected_stack_index < REALMRUN_STACK_POOL) {
                                hud_act = REALMRUN_HUD_ACT_DEFEND;
                            }
                            break;
                        case SDLK_p: if (repeat) break; if (!map_blocked) hud_act = realmrun_hud_key_action(&hud, 'p'); break;
                        case SDLK_t: if (!repeat && !map_blocked) hud_act = realmrun_hud_key_action(&hud, 't'); break;
                        case SDLK_c: if (repeat) break; if (!map_blocked) hud_act = realmrun_hud_key_action(&hud, 'c'); break;
                        case SDLK_z: if (repeat) break; if (!map_blocked) dz = ((int)(opts->session->view.tile_px ? opts->session->view.tile_px : 48u) >= 40) ? -1 : 1; break;
                        case SDLK_v:
                        case SDLK_r: {
                            if (repeat) break;
                            if (sym == SDLK_r && !shift) {
                                if (!map_blocked)
                                    hud_act = realmrun_hud_key_action(&hud, 'r');
                                else if (hud.dialog.kind == REALMRUN_HUD_MODAL_CITY_REPORT)
                                    hud_act = REALMRUN_HUD_ACT_BACK;
                                break;
                            }
                            if (map_blocked) break;

                            const realmrun_game *g = &opts->session->session.game;
                            int idx = hud.selected_stack_index;
                            const realmrun_stack *s = idx >= 0 && idx < REALMRUN_STACK_POOL
                                ? &g->stacks.stacks[idx] : NULL;
                            if (s && (!s->used || s->side != g->current)) s = NULL;

                            int ci = -1;
                            for (int i = 0; i < (int)g->cities.count; i++) {
                                const realmrun_city *city = &g->cities.cities[i];
                                if (city->razed || city->side != g->current)
                                    continue;
                                if (s && (int)s->x >= city->x && (int)s->x <= city->x + 1 &&
                                         (int)s->y >= city->y && (int)s->y <= city->y + 1) {
                                    ci = i;
                                    break;
                                }
                                if (sym == SDLK_v && ci < 0 && city->side == g->current)
                                    ci = i;
                            }
                            if (ci >= 0) {
                                sdl_cancel_march(opts->session, &hud, &rd);
                                hud.spell_target_active = 0;
                                hud.spell_target_idx = -1;
                                hud.spell_target_hero_id = -1;
                                hud.spell_target_name[0] = '\0';
                                hud.spell_target_error[0] = '\0';
                                memset(&hud.dialog, 0, sizeof(hud.dialog));
                                hud.dialog.kind = REALMRUN_HUD_MODAL_CITY_OPS;
                                hud.dialog.city_index = ci;
                                hud.dialog.city_ops_mode = sym == SDLK_v ? 2 : 3;
                                hud.dialog.selected_button = sym == SDLK_r ? 1 : 0;
                                hud.dialog.selected_slot = 0;
                                hud.dialog.city_ops_scroll = 0;
                                realmrun_redraw_mark_all(&rd);
                            } else if (sym == SDLK_r) {
                                hud_act = realmrun_hud_key_action(&hud, 'r');
                            }
                            break;
                        }
                            case SDLK_RETURN:
                            case SDLK_KP_ENTER:
                                if (repeat) break;
                                if (!net_wait_remote || hud.dialog.kind == REALMRUN_HUD_MODAL_OPTIONS)
                                    hud_act = realmrun_hud_key_action(&hud, REALMRUN_KEY_ENTER);
                                break;
                            case SDLK_s:
                                if (!map_blocked)
                                    hud_act = realmrun_hud_key_action(&hud, 's');
                                break;
                            case SDLK_b:
                                if (!map_blocked)
                                    hud_act = realmrun_hud_key_action(&hud, 'b');
                                break;
                            case SDLK_i:
                                if (!map_blocked)
                                    hud_act = realmrun_hud_key_action(&hud, 'i');
                                else if (hud.dialog.kind == REALMRUN_HUD_MODAL_HERO_INFO)
                                    hud_act = REALMRUN_HUD_ACT_BACK;
                                break;
                            case SDLK_h:
                                if (!map_blocked)
                                    hud_act = realmrun_hud_key_action(&hud, 'h');
                                else if (hud.dialog.kind == REALMRUN_HUD_MODAL_CITY_REPORT)
                                    hud_act = realmrun_hud_key_action(&hud, 'h');
                                else if (hud.dialog.kind == REALMRUN_HUD_MODAL_HERO_INFO)
                                    hud_act = REALMRUN_HUD_ACT_BACK;
                                break;
                            case SDLK_l:
                                if (!map_blocked)
                                    hud_act = realmrun_hud_key_action(&hud, 'l');
                                else if (hud.dialog.kind == REALMRUN_HUD_MODAL_HERO_LEVELUP)
                                    hud_act = REALMRUN_HUD_ACT_BACK;
                                break;
                            case SDLK_m:
                                if (!map_blocked)
                                    hud_act = realmrun_hud_key_action(&hud, 'm');
                                else if (hud.dialog.kind == REALMRUN_HUD_MODAL_SPELLBOOK)
                                    hud_act = REALMRUN_HUD_ACT_BACK;
                                break;
                            case SDLK_j:
                                if (!map_blocked)
                                    hud_act = realmrun_hud_key_action(&hud, 'j');
                                else if (hud.dialog.kind == REALMRUN_HUD_MODAL_QUEST)
                                    hud_act = REALMRUN_HUD_ACT_BACK;
                                break;
                            case SDLK_LEFTBRACKET:
                            case SDLK_RIGHTBRACKET:
                                hud_act = realmrun_hud_key_action(&hud, ']');
                                break;
                            /* Warlords III (1998) keys.w3 (see Help in hud.c):
                             * D Defend, Shift+D Diplomacy, Z Zoom, C City Ops, A March.
                             * Directional movement uses the numpad, arrows, mouse,
                             * and top-row 1-4, 6-9 for tenkeyless keyboards. */
                            case SDLK_8:
                            case SDLK_KP_8:
                                if (!shift && !map_blocked)
                                    (void)sdl_step_selected_stack_manual(&surf, opts->session, &hud, &rd, 0, -1);
                                break;
                            case SDLK_2:
                            case SDLK_KP_2:
                                if (!shift && !map_blocked)
                                    (void)sdl_step_selected_stack_manual(&surf, opts->session, &hud, &rd, 0, 1);
                                break;
                            case SDLK_4:
                            case SDLK_KP_4:
                                if (!shift && !map_blocked)
                                    (void)sdl_step_selected_stack_manual(&surf, opts->session, &hud, &rd, -1, 0);
                                break;
                            case SDLK_6:
                            case SDLK_KP_6:
                                if (!shift && !map_blocked)
                                    (void)sdl_step_selected_stack_manual(&surf, opts->session, &hud, &rd, 1, 0);
                                break;
                            case SDLK_7:
                            case SDLK_KP_7:
                                if (!shift && !map_blocked)
                                    (void)sdl_step_selected_stack_manual(&surf, opts->session, &hud, &rd, -1, -1);
                                break;
                            case SDLK_9:
                            case SDLK_KP_9:
                                if (!shift && !map_blocked)
                                    (void)sdl_step_selected_stack_manual(&surf, opts->session, &hud, &rd, 1, -1);
                                break;
                            case SDLK_1:
                            case SDLK_KP_1:
                                if (!shift && !map_blocked)
                                    (void)sdl_step_selected_stack_manual(&surf, opts->session, &hud, &rd, -1, 1);
                                break;
                            case SDLK_o:
                                /* P2-NAVAL-EMBARK-UI: 'O' boards the selected
                                 * land stack in a port city onto the naval
                                 * layer / lands a naval stack back at a port. */
                                if (!map_blocked)
                                    sdl_embark_debark_selected(opts->session,
                                                               &hud, &rd);
                                break;
                        /* 1998 Warlords III keys.w3 and the hud.c Help screen:
                         * G (also D/INS) defends; Shift+G splits the stack. */
                        case SDLK_INSERT:
                            if (repeat || shift) break;
                            if (!map_blocked && hud.selected_stack_index >= 0 &&
                                hud.selected_stack_index < REALMRUN_STACK_POOL) {
                                hud_act = REALMRUN_HUD_ACT_DEFEND;
                            }
                            break;
                        case SDLK_g:
                            if (repeat) break;
                            if (shift) {
                                if (!map_blocked)
                                    hud_act = realmrun_hud_key_action(&hud, 'g');
                            } else if (!map_blocked && hud.selected_stack_index >= 0 &&
                                       hud.selected_stack_index < REALMRUN_STACK_POOL) {
                                hud_act = REALMRUN_HUD_ACT_DEFEND;
                            }
                            break;
                            case SDLK_k:
                                if (!is_session_map_blocked(opts->session, &hud))
                                    hud_act = realmrun_hud_key_action(&hud, 'k');
                                else if (hud.dialog.kind == REALMRUN_HUD_MODAL_OPTIONS)
                                    hud_act = REALMRUN_HUD_ACT_BACK;
                                break;

                            case SDLK_3:
                            case SDLK_KP_3:
                                if (!shift && !map_blocked)
                                    (void)sdl_step_selected_stack_manual(&surf, opts->session, &hud, &rd, 1, 1);
                                break;
                            case SDLK_LEFT:
                                if (modal_open) hud_act = realmrun_hud_key_action(&hud, REALMRUN_KEY_LEFT);
                                else if (!map_blocked && !sdl_step_selected_stack_manual(&surf, opts->session, &hud, &rd, -1, 0))
                                    realmrun_map_scroll_key_event(&ms, REALMRUN_SCROLL_DIR_LEFT, ev.key.repeat, ev_now);
                                break;
                            case SDLK_RIGHT:
                                if (modal_open) hud_act = realmrun_hud_key_action(&hud, REALMRUN_KEY_RIGHT);
                                else if (!map_blocked && !sdl_step_selected_stack_manual(&surf, opts->session, &hud, &rd, 1, 0))
                                    realmrun_map_scroll_key_event(&ms, REALMRUN_SCROLL_DIR_RIGHT, ev.key.repeat, ev_now);
                                break;
                            case SDLK_UP:
                                if (modal_open) hud_act = realmrun_hud_key_action(&hud, REALMRUN_KEY_UP);
                                else if (!map_blocked && !sdl_step_selected_stack_manual(&surf, opts->session, &hud, &rd, 0, -1))
                                    realmrun_map_scroll_key_event(&ms, REALMRUN_SCROLL_DIR_UP, ev.key.repeat, ev_now);
                                break;
                            case SDLK_DOWN:
                                if (modal_open) hud_act = realmrun_hud_key_action(&hud, REALMRUN_KEY_DOWN);
                                else if (!map_blocked && !sdl_step_selected_stack_manual(&surf, opts->session, &hud, &rd, 0, 1))
                                    realmrun_map_scroll_key_event(&ms, REALMRUN_SCROLL_DIR_DOWN, ev.key.repeat, ev_now);
                                break;
                            case SDLK_EQUALS:
                            case SDLK_PLUS:
                                if (!map_blocked) dz = 1;
                                break;
                            case SDLK_MINUS:
                                if (!map_blocked) dz = -1;
                                break;
                            default: break;
                        }
                        break;
                    }
                    case SDL_FINGERDOWN: {
                        if (!opts->session) break;
                        g_last_touch_ms = SDL_GetTicks();
                        if (hud.cursor_visible || g_cursor_visible) {
                            g_cursor_visible = 0;
                            hud.cursor_visible = 0;
                            realmrun_redraw_mark_all(&rd);
                        }
                        int out_w = 0, out_h = 0;
                        if (SDL_GetRendererOutputSize(ren, &out_w, &out_h) != 0)
                            SDL_GetWindowSize(win, &out_w, &out_h);
                        if (out_w <= 0) out_w = game_w;
                        if (out_h <= 0) out_h = game_h;
                        int wx = (int)(ev.tfinger.x * (float)out_w);
                        int wy = (int)(ev.tfinger.y * (float)out_h);
                        int gx = 0, gy = 0;
                        if (sdl_output_to_game(game_w, game_h, out_w, out_h, wx, wy, &gx, &gy)) {
                            touch_active = 1;
                            touch_dragged = 0;
                            touch_down_ms = SDL_GetTicks();
                            touch_long_fired = 0;
                            touch_down_gx = gx;
                            touch_down_gy = gy;
                            touch_last_gx = gx;
                            touch_last_gy = gy;
                        }
                        break;
                    }
                    case SDL_FINGERMOTION: {
                        g_last_touch_ms = SDL_GetTicks();
                        if (hud.cursor_visible || g_cursor_visible) {
                            g_cursor_visible = 0;
                            hud.cursor_visible = 0;
                            realmrun_redraw_mark_all(&rd);
                        }
                        if (opts->session && touch_active && !map_blocked) {
                            int out_w = 0, out_h = 0;
                            if (SDL_GetRendererOutputSize(ren, &out_w, &out_h) != 0)
                                SDL_GetWindowSize(win, &out_w, &out_h);
                            if (out_w <= 0) out_w = game_w;
                            if (out_h <= 0) out_h = game_h;
                            int wx = (int)(ev.tfinger.x * (float)out_w);
                            int wy = (int)(ev.tfinger.y * (float)out_h);
                            int gx = 0, gy = 0;
                            if (sdl_output_to_game(game_w, game_h, out_w, out_h, wx, wy, &gx, &gy)) {
                                int adx = gx - touch_down_gx;
                                int ady = gy - touch_down_gy;
                                if (adx < 0) adx = -adx;
                                if (ady < 0) ady = -ady;
                                if (!touch_dragged &&
                                    touch_down_gx >= map_dst_x && touch_down_gx < map_dst_x + map_view_w &&
                                    touch_down_gy >= map_dst_y && touch_down_gy < map_dst_y + map_view_h &&
                                    adx + ady > 12) {
                                    touch_dragged = 1;
                                }
                                if (touch_dragged) {
                                    int sdx = gx - touch_last_gx;
                                    int sdy = gy - touch_last_gy;
                                    if (sdx != 0 || sdy != 0) {
                                        realmrun_frontend_session_scroll(opts->session, -sdx, -sdy);
                                        touch_last_gx = gx;
                                        touch_last_gy = gy;
                                        realmrun_redraw_mark_all(&rd);
                                    }
                                }
                            }
                        }
                        break;
                    }
                    case SDL_FINGERUP: {
                        g_last_touch_ms = SDL_GetTicks();
                        if (opts->session && touch_active && !touch_dragged && !touch_long_fired) {
                            g_cursor_visible = 0;
                            hud.cursor_visible = 0;
                            sdl_handle_session_click(&surf, opts, &hud, &rd,
                                                     framed_hud, map_dst_x, map_dst_y,
                                                     map_view_w, map_view_h,
                                                     map_blocked, modal_open,
                                                     banner_or_modals, net_wait_remote, 1,
                                                     touch_down_gx, touch_down_gy, &hud_act);
                        }
                        touch_active = 0;
                        touch_dragged = 0;
                        touch_long_fired = 0;
                        break;
                    }
                    case SDL_MOUSEBUTTONUP:
                    case SDL_MOUSEBUTTONDOWN: {
                        const int released = ev.type == SDL_MOUSEBUTTONUP;
                        if (ev.button.button == SDL_BUTTON_LEFT &&
                            ev.button.which != SDL_TOUCH_MOUSEID)
                            minimap_dragging = 0;
                        if (released) {
                            if (!rmb_drag_down || ev.button.button != rmb_drag_btn ||
                                ev.button.which == SDL_TOUCH_MOUSEID)
                                break;
                            rmb_drag_down = 0;
                            if (rmb_drag_btn != SDL_BUTTON_RIGHT || rmb_drag_moved || map_blocked)
                                break;
                        }
                        if (opts->session && ev.button.which != SDL_TOUCH_MOUSEID &&
                            (ev.button.button == SDL_BUTTON_RIGHT ||
                             ev.button.button == SDL_BUTTON_MIDDLE)) {
                            if (!released && ev.button.button == SDL_BUTTON_RIGHT &&
                                hud.dialog.kind == REALMRUN_HUD_MODAL_INSPECT) {
                                hud_act = REALMRUN_HUD_ACT_BACK;
                                break;
                            }
                            if (!released && ev.button.button == SDL_BUTTON_RIGHT &&
                                hud.spell_target_active) {
                                hud_act = REALMRUN_HUD_ACT_BACK;
                                break;
                            }
                            int out_w = 0, out_h = 0;
                            if (SDL_GetRendererOutputSize(ren, &out_w, &out_h) != 0)
                                SDL_GetWindowSize(win, &out_w, &out_h);
                            if (out_w <= 0) out_w = game_w;
                            if (out_h <= 0) out_h = game_h;
                            int mwx = ev.button.x, mwy = ev.button.y;
                            sdl_scale_win_xy_to_out(win, out_w, out_h, &mwx, &mwy);
                            int gx = 0, gy = 0;
                            int sel = hud.selected_stack_index;
                            int valid_sel = sel >= 0 && sel < REALMRUN_STACK_POOL;
                            const realmrun_stack *sel_s = (opts->session && valid_sel)
                                ? realmrun_stack_at_const(&opts->session->session.game.stacks, sel)
                                : NULL;
                            int has_sub = sdl_has_selected_subset(sel_s, &hud);
                            int subset_plotted = has_sub && g_subset_plot[sel].gen != 0u &&
                                g_subset_plot[sel].gen == opts->session->session.game.stacks.slot_gen[sel] &&
                                g_subset_plot[sel].mask == hud.sidebar_unit_sel_mask &&
                                g_subset_plot[sel].tx != UINT16_MAX;
                            if (sdl_output_to_game(game_w, game_h, out_w, out_h, mwx, mwy, &gx, &gy)) {
                                int on_map = gx >= map_dst_x && gx < map_dst_x + map_view_w &&
                                             gy >= map_dst_y && gy < map_dst_y + map_view_h;
                                if (!released && on_map && !map_blocked && opts->session->opened) {
                                    if (!rmb_drag_down) {
                                        rmb_drag_down = 1;
                                        rmb_drag_btn = ev.button.button;
                                        rmb_drag_moved = 0;
                                        rmb_drag_start_x = rmb_drag_last_x = gx;
                                        rmb_drag_start_y = rmb_drag_last_y = gy;
                                        realmrun_map_scroll_pointer_leave(&ms, ev_now);
                                    }
                                    break;
                                }
                                if (ev.button.button == SDL_BUTTON_MIDDLE || (released && !on_map))
                                    break;
                                if (!released && !map_blocked && framed_hud &&
                                    gx >= 530 && gx < 638 && gy >= 252 && gy < 464) {
                                    int uidx = ((gy - 252) / 53) * 2 + (gx >= 584 ? 1 : 0);
                                    const realmrun_stack *ssel =
                                        valid_sel
                                            ? realmrun_stack_at_const(&opts->session->session.game.stacks, sel)
                                            : NULL;
                                    if (ssel && ssel->used && uidx >= 0 && uidx < ssel->count &&
                                        ssel->side >= 0 && ssel->side < REALMRUN_GAME_MAX_SIDES &&
                                        ssel->side == opts->session->session.game.current &&
                                        ssel->units[uidx].kind >= REALMRUN_GAME_HERO_KIND_BASE) {
                                        int hid = (int)(ssel->units[uidx].kind - REALMRUN_GAME_HERO_KIND_BASE);
                                        if (hid >= 0 && hid < REALMRUN_FRONTEND_HERO_POOL &&
                                            opts->session->hero_sides[hid] == ssel->side) {
                                            opts->session->side_active_hero[ssel->side] = hid;
                                            hud_act = REALMRUN_HUD_ACT_OPEN_HERO;
                                            break;
                                        }
                                    }
                                }
                                if ((hud.path_len > 0 && (map_blocked ? g_path_is_hover : !g_path_is_hover)) ||
                                    (!map_blocked && (subset_plotted ||
                                                     (valid_sel && !has_sub && hud.stack_has_goal[sel])))) {
                                    sdl_cancel_march(opts->session, &hud, &rd);
                                    hud.path_len = 0;
                                    hud.path_start = 0;
                                    hud.path_tiers_explicit = 0u;
                                    g_path_is_hover = 0;
                                    g_path_gen = 0u;
                                    if (!map_blocked && valid_sel && !has_sub) {
                                        g_full_touch_gen = 0u;
                                        hud.stack_has_goal[sel] = 0u;
                                        g_goal_gen[sel] = 0u;
                                    }
                                    if (!map_blocked && has_sub)
                                        sdl_clear_subset_plot(sel);
                                    realmrun_redraw_mark_all(&rd);
                                    break;
                                }
                                if (released && !map_blocked && on_map &&
                                    opts->session->opened && opts->session->scene.map) {
                                    int tp = (int)(opts->session->view.tile_px ? opts->session->view.tile_px : 48u);
                                    int mw = (int)opts->session->scene.map->width;
                                    int mh = (int)opts->session->scene.map->height;
                                    int wx = (int)opts->session->view.scroll_x + (gx - map_dst_x);
                                    int wy = (int)opts->session->view.scroll_y + (gy - map_dst_y);
                                    int tx = wx / tp;
                                    int ty = wy / tp;
                                    if (wx >= 0 && wy >= 0 &&
                                        tx >= 0 && tx < mw && ty >= 0 && ty < mh) {
                                        const realmrun_fog *fog = &opts->session->session.game.fog;
                                        int cur_s = opts->session->session.game.current;
                                        if (fog->cells &&
                                            !realmrun_fog_explored(fog, cur_s, (unsigned)tx, (unsigned)ty)) {
                                            if (hud.path_len > 0) {
                                                hud.path_len = 0;
                                                g_path_is_hover = 0;
                                                g_path_gen = 0u;
                                                hud.path_start = 0;
                                                hud.path_tiers_explicit = 0u;
                                                realmrun_redraw_mark_all(&rd);
                                            }
                                            break;
                                        }
                                        sdl_cancel_march(opts->session, &hud, &rd);
                                        memset(&hud.dialog, 0, sizeof(hud.dialog));
                                        hud.dialog.kind = REALMRUN_HUD_MODAL_INSPECT;
                                        hud.path_len = 0;
                                        g_path_is_hover = 0;
                                        g_path_gen = 0u;
                                        hud.path_start = 0;
                                        hud.path_tiers_explicit = 0u;
                                        hud.dialog.inspect_x = (uint16_t)tx;
                                        hud.dialog.inspect_y = (uint16_t)ty;
                                        realmrun_redraw_mark_all(&rd);
                                        break;
                                    }
                                }
                            }
                            if (ev.button.button == SDL_BUTTON_MIDDLE || released)
                                break;
                            if ((hud.path_len > 0 && (!map_blocked || g_path_is_hover)) ||
                                (!map_blocked && (subset_plotted ||
                                                 (valid_sel && !has_sub && hud.stack_has_goal[sel])))) {
                                sdl_cancel_march(opts->session, &hud, &rd);
                                hud.path_len = 0;
                                g_path_is_hover = 0;
                                g_path_gen = 0u;
                                hud.path_start = 0;
                                hud.path_tiers_explicit = 0u;
                                if (!map_blocked && valid_sel && !has_sub) {
                                    g_full_touch_gen = 0u;
                                    hud.stack_has_goal[sel] = 0u;
                                    g_goal_gen[sel] = 0u;
                                }
                                if (!map_blocked && has_sub)
                                    sdl_clear_subset_plot(sel);
                                realmrun_redraw_mark_all(&rd);
                            }
                            break;
                        }
                        if (opts->session && ev.button.button == SDL_BUTTON_LEFT) {
                            uint32_t now_ms = SDL_GetTicks();
                            int is_touch = 0;
                            if (ev.button.which == SDL_TOUCH_MOUSEID) {
                                is_touch = 1;
                                if (touch_active || now_ms - g_last_touch_ms < 120u)
                                    break;
                                g_last_touch_ms = now_ms;
                            }
                            int out_w = 0, out_h = 0;
                            if (SDL_GetRendererOutputSize(ren, &out_w, &out_h) != 0)
                                SDL_GetWindowSize(win, &out_w, &out_h);
                            if (out_w <= 0) out_w = game_w;
                            if (out_h <= 0) out_h = game_h;
                            if (is_touch) {
                                g_cursor_visible = 0;
                                hud.cursor_visible = 0;
                            } else {
                                g_cursor_visible = 1;
                                hud.cursor_visible = 1;
                            }
                            int mwx = ev.button.x, mwy = ev.button.y;
                            sdl_scale_win_xy_to_out(win, out_w, out_h, &mwx, &mwy);
                            int gx = 0, gy = 0;
                            int inside_vp = sdl_output_to_game(game_w, game_h, out_w, out_h, mwx, mwy, &gx, &gy);
                            if (!is_touch)
                                tip_pointer_outside = !inside_vp;
                            if (inside_vp) {
                                if (!is_touch) {
                                    g_cursor_x = gx;
                                    g_cursor_y = gy;
                                    g_cursor_fx = (float)gx;
                                    g_cursor_fy = (float)gy;
                                    hud.cursor_x = gx;
                                    hud.cursor_y = gy;
                                }
                                if (!is_touch && !map_blocked && framed_hud &&
                                    gx >= REALMRUN_HUD_MINIMAP_X &&
                                    gx < REALMRUN_HUD_MINIMAP_X + REALMRUN_HUD_MINIMAP_W &&
                                    gy >= REALMRUN_HUD_MINIMAP_Y &&
                                    gy < REALMRUN_HUD_MINIMAP_Y + REALMRUN_HUD_MINIMAP_H)
                                    minimap_dragging = 1;
                                sdl_handle_session_click(&surf, opts, &hud, &rd,
                                                         framed_hud, map_dst_x, map_dst_y,
                                                         map_view_w, map_view_h,
                                                         map_blocked, modal_open,
                                                         banner_or_modals, net_wait_remote, is_touch,
                                                         gx, gy, &hud_act);
                                if (!is_touch && hud.cursor_visible) {
                                    g_hover_world_epoch++;
                                    sdl_update_hover_path_and_cursor(
                                        opts->session, &hud, gx, gy,
                                        map_dst_x, map_dst_y, map_view_w, map_view_h,
                                        is_session_map_blocked(opts->session, &hud));
                                }
                            }
                        }
                        break;
                    }
                    case SDL_MOUSEMOTION:
                        if (opts->session && sdl_is_real_mouse_motion(&ev)) {
                            int out_w = 0, out_h = 0;
                            if (SDL_GetRendererOutputSize(ren, &out_w, &out_h) != 0)
                                SDL_GetWindowSize(win, &out_w, &out_h);
                            if (out_w <= 0) out_w = game_w;
                            if (out_h <= 0) out_h = game_h;
                            int mwx = ev.motion.x, mwy = ev.motion.y;
                            sdl_scale_win_xy_to_out(win, out_w, out_h, &mwx, &mwy);
                            int gx = 0, gy = 0;
                            int inside_vp = sdl_output_to_game(game_w, game_h, out_w, out_h, mwx, mwy, &gx, &gy);
                            tip_pointer_outside = !inside_vp;
                            if (!inside_vp && hud.hover_visible)
                                realmrun_redraw_mark_all(&rd);
                            if (rmb_drag_down && !map_blocked && opts->session->opened) {
                                if (abs(gx - rmb_drag_start_x) > 6 ||
                                    abs(gy - rmb_drag_start_y) > 6)
                                    rmb_drag_moved = 1;
                                if (rmb_drag_moved) {
                                    hud.hover_visible = 0;
                                    realmrun_frontend_session_scroll(opts->session,
                                        rmb_drag_last_x - gx, rmb_drag_last_y - gy);
                                    rmb_drag_last_x = gx;
                                    rmb_drag_last_y = gy;
                                    g_cursor_x = hud.cursor_x = gx;
                                    g_cursor_y = hud.cursor_y = gy;
                                    g_cursor_fx = (float)gx;
                                    g_cursor_fy = (float)gy;
                                    g_cursor_visible = hud.cursor_visible = 1;
                                    if (g_path_is_hover) {
                                        hud.path_len = 0;
                                        hud.path_start = 0;
                                        hud.path_tiers_explicit = 0u;
                                        g_path_is_hover = 0;
                                        g_path_gen = 0u;
                                    }
                                    hud.cursor_kind = REALMRUN_HUD_CURSOR_HAND;
                                    realmrun_redraw_mark_all(&rd);
                                    break;
                                }
                            }
                            if (minimap_dragging && (ev.motion.state & SDL_BUTTON_LMASK) &&
                                !map_blocked && opts->session->scene.map) {
                                int mx = gx - REALMRUN_HUD_MINIMAP_X;
                                int my = gy - REALMRUN_HUD_MINIMAP_Y;
                                if (mx < 0) mx = 0;
                                if (mx >= REALMRUN_HUD_MINIMAP_W) mx = REALMRUN_HUD_MINIMAP_W - 1;
                                if (my < 0) my = 0;
                                if (my >= REALMRUN_HUD_MINIMAP_H) my = REALMRUN_HUD_MINIMAP_H - 1;
                                int mw = (int)opts->session->scene.map->width;
                                int mh = (int)opts->session->scene.map->height;
                                int tp = (int)(opts->session->view.tile_px ? opts->session->view.tile_px : 48u);
                                int cx = (REALMRUN_HUD_MINIMAP_W > 1
                                              ? (mx * (mw * tp)) / (REALMRUN_HUD_MINIMAP_W - 1)
                                              : 0) - map_view_w / 2;
                                int cy = (REALMRUN_HUD_MINIMAP_H > 1
                                              ? (my * (mh * tp)) / (REALMRUN_HUD_MINIMAP_H - 1)
                                              : 0) - map_view_h / 2;
                                realmrun_frontend_session_scroll(opts->session,
                                                                 cx - (int)opts->session->view.scroll_x,
                                                                 cy - (int)opts->session->view.scroll_y);
                                realmrun_redraw_mark_all(&rd);
                            } else if (!(ev.motion.state & SDL_BUTTON_LMASK)) {
                                minimap_dragging = 0;
                            }
                            if (inside_vp) {
                                g_cursor_x = gx;
                                g_cursor_y = gy;
                                g_cursor_fx = (float)gx;
                                g_cursor_fy = (float)gy;
                                g_cursor_visible = 1;
                                hud.cursor_visible = 1;
                                sdl_update_hover_path_and_cursor(
                                    opts->session, &hud, gx, gy,
                                    map_dst_x, map_dst_y, map_view_w, map_view_h,
                                    map_blocked);
                                realmrun_redraw_mark_all(&rd);
                                if (map_blocked) {
                                    realmrun_map_scroll_cancel(&ms, ev_now);
                                    realmrun_map_scroll_pointer_leave(&ms, ev_now);
                                } else if (g_active_options.edge_scroll != 0 && !rmb_drag_down &&
                                           gx >= map_dst_x && gx < map_dst_x + map_view_w &&
                                           gy >= map_dst_y && gy < map_dst_y + map_view_h) {
                                    realmrun_map_scroll_pointer_move(&ms, gx - map_dst_x, gy - map_dst_y, ev_now);
                                } else {
                                    realmrun_map_scroll_pointer_leave(&ms, ev_now);
                                }
                            } else {
                                if (g_path_is_hover) {
                                    hud.path_len = 0;
                                    hud.path_start = 0;
                                    hud.path_tiers_explicit = 0u;
                                    g_path_is_hover = 0;
                                    g_path_gen = 0u;
                                    hud.cursor_kind = REALMRUN_HUD_CURSOR_HAND;
                                    realmrun_redraw_mark_all(&rd);
                                }
                                realmrun_map_scroll_pointer_leave(&ms, ev_now);
                            }
                        }
                        break;
                    case SDL_RENDER_DEVICE_RESET:
                    case SDL_RENDER_TARGETS_RESET:
                        sdl_reset_framebuffer_texture(&surf);
                        realmrun_redraw_mark_all(&rd);
                        break;
                    case SDL_WINDOWEVENT:
                        sdl_handle_window_options(win, opts->audio, &ev.window);
                        switch (ev.window.event) {
                        case SDL_WINDOWEVENT_HIDDEN:
                        case SDL_WINDOWEVENT_MINIMIZED:
                            if (pause_when_hidden) {
                                realmrun_redraw_set_hidden(&rd, 1);
                                if (opts->session)
                                    realmrun_map_scroll_set_hidden(&ms, 1, ev_now);
                                if (opts->audio)
                                    realmrun_sdl_audio_set_hidden(opts->audio, 1);
                            } else if (opts->session) {
                                realmrun_map_scroll_pointer_leave(&ms, ev_now);
                            }
                            break;
                        case SDL_WINDOWEVENT_SHOWN:
                        case SDL_WINDOWEVENT_RESTORED:
                            if (pause_when_hidden) {
                                realmrun_redraw_set_hidden(&rd, 0);
                                if (opts->session)
                                    realmrun_map_scroll_set_hidden(&ms, 0, ev_now);
                                if (opts->audio)
                                    realmrun_sdl_audio_set_hidden(opts->audio, 0);
                            }
                            realmrun_redraw_mark_all(&rd);
                            break;
                        case SDL_WINDOWEVENT_FOCUS_LOST:
                            minimap_dragging = 0;
                            rmb_drag_down = 0;
                            if (opts->session)
                                realmrun_map_scroll_set_focused(&ms, 0, ev_now);
                            break;
                        case SDL_WINDOWEVENT_FOCUS_GAINED:
                            if (opts->session)
                                realmrun_map_scroll_set_focused(&ms, 1, ev_now);
                            break;
                        case SDL_WINDOWEVENT_LEAVE:
                            tip_pointer_outside = 1;
                            if (hud.hover_visible) {
                                hud.hover_visible = 0;
                                realmrun_redraw_mark_all(&rd);
                            }
                            if (opts->session)
                                realmrun_map_scroll_pointer_leave(&ms, ev_now);
                            break;
                        case SDL_WINDOWEVENT_EXPOSED:
                        case SDL_WINDOWEVENT_MAXIMIZED:
                        case SDL_WINDOWEVENT_SIZE_CHANGED:
                            realmrun_redraw_mark_all(&rd); /* window geometry changed */
                            break;
                        default:
                            break;
                        }
                        break;
                    default:
                        break;
                    }

                    /* Apply the session deltas: a changed scroll/zoom repaints
                     * the whole viewport; a HUD action either mutates modal/peace
                     * state (dirty rects emitted via hud.redraw) or triggers an
                     * end-turn advance + HUD resync + full repaint (D-016). */
                    if (opts->session) {
                        int ended_turn = 0;
                        if (surf.movement_seq != end_turn_movement_seq) {
                            end_turn_movement_seq = surf.movement_seq;
                            end_turn_warn_ms = 0;
                        }
                        if (net_wait_remote &&
                            hud.dialog.kind != REALMRUN_HUD_MODAL_OPTIONS &&
                            hud_act != REALMRUN_HUD_ACT_OPEN_OPTIONS &&
                            hud_act != REALMRUN_HUD_ACT_BACK) {
                            hud_act = REALMRUN_HUD_ACT_NONE;
                        }
                        if (banner_or_modals && !modal_open &&
                            (hud_act == REALMRUN_HUD_ACT_END_TURN ||
                             hud_act == REALMRUN_HUD_ACT_CONFIRM)) {
                            if (sdl_dismiss_turn_banner(opts->session, &hud)) {
                                sdl_focus_active_side_stack(opts->session, &hud);
                                realmrun_redraw_mark_all(&rd);
                            }
                            hud_act = REALMRUN_HUD_ACT_NONE;
                        }
                        if (hud_act != REALMRUN_HUD_ACT_NONE) {
                            realmrun_hud_modal_kind prev_modal = hud.dialog.kind;
                            int prev_sel = hud.selected_stack_index;
                            int defend_subset = hud_act == REALMRUN_HUD_ACT_DEFEND &&
                                sdl_has_selected_subset(realmrun_stack_at_const(
                                    &opts->session->session.game.stacks, prev_sel), &hud);
                            realmrun_hud_result hres = REALMRUN_HUD_RES_NONE;
                            realmrun_hud_apply_action(&hud, opts->session, hud_act, &hres);
                            if (hres != REALMRUN_HUD_RES_NONE &&
                                hud_act != REALMRUN_HUD_ACT_TOGGLE_HISTORY &&
                                (hud.dialog.kind != prev_modal ||
                                 hud.selected_stack_index != prev_sel ||
                                 hres == REALMRUN_HUD_RES_END_TURN ||
                                 hres == REALMRUN_HUD_RES_STACK_SPLIT ||
                                 hud_act == REALMRUN_HUD_ACT_DEFEND))
                                sdl_cancel_march(opts->session, &hud, &rd);
                            sdl_compact_defers(opts->session);
                            if (hud.selected_stack_index != prev_sel)
                                g_full_touch_gen = 0u;
                            if (hud_act == REALMRUN_HUD_ACT_DEFEND &&
                                hres == REALMRUN_HUD_RES_REDRAW && hud.path_len == 0) {
                                if (defend_subset)
                                    sdl_clear_subset_plot(prev_sel);
                                else
                                    g_full_touch_gen = 0u;
                            }
                            if (hres == REALMRUN_HUD_RES_END_TURN &&
                                g_active_options.end_turn_confirm && !net_wait_remote &&
                                opts->session->opened) {
                                int unmoved, hero_alerts;
                                sdl_count_unmoved_and_hero_alerts(opts->session, &unmoved, &hero_alerts);
                                if (unmoved > 0 || hero_alerts > 0) {
                                    uint32_t now_ms = SDL_GetTicks();
                                    int gturn = opts->session->session.game.turn;
                                    int gside = opts->session->session.game.current;
                                    if (end_turn_warn_ms == 0 ||
                                        (uint32_t)(now_ms - end_turn_warn_ms) > 5000u ||
                                        end_turn_warn_turn != gturn || end_turn_warn_side != gside) {
                                        end_turn_warn_ms = now_ms ? now_ms : 1u;
                                        end_turn_warn_turn = gturn;
                                        end_turn_warn_side = gside;
                                        sdl_select_next_unmoved_stack(opts->session, &hud);
                                        if (unmoved > 0 && hero_alerts > 0)
                                            snprintf(g_ui_banner, sizeof(g_ui_banner),
                                                     "%d army(s) & %d hero ready - press End Turn again (Tab: next)",
                                                     unmoved, hero_alerts);
                                        else if (unmoved > 0)
                                            snprintf(g_ui_banner, sizeof(g_ui_banner),
                                                     "%d army(s) still have moves - press End Turn again (Tab: next)",
                                                     unmoved);
                                        else
                                            snprintf(g_ui_banner, sizeof(g_ui_banner),
                                                     "%d hero level-up pending - press End Turn again", hero_alerts);
                                        g_ui_banner_until = end_turn_warn_ms + 5000u;
                                        realmrun_redraw_mark_all(&rd);
                                        hres = REALMRUN_HUD_RES_REDRAW;
                                    }
                                }
                            }
                            if (hres == REALMRUN_HUD_RES_END_TURN) {
                                if (end_turn_warn_ms &&
                                    g_ui_banner_until == end_turn_warn_ms + 5000u)
                                    g_ui_banner[0] = '\0';
                                end_turn_warn_ms = 0;
                                sdl_run_end_turn_with_ai_camera(&surf, opts->session, &hud, &rd,
                                                                map_dst_x, map_dst_y);
                                sdl_clear_turn_gate(opts->session, &hud);
                                realmrun_hud_sync(&hud, opts->session);
                                sdl_focus_active_side_stack(opts->session, &hud);
                                g_hover_world_epoch++;
                                if (hud.cursor_visible)
                                    sdl_update_hover_path_and_cursor(
                                        opts->session, &hud, hud.cursor_x, hud.cursor_y,
                                        map_dst_x, map_dst_y, map_view_w, map_view_h,
                                        is_session_map_blocked(opts->session, &hud) ||
                                        (net.mode != REALMRUN_NET_NONE &&
                                         opts->session->session.game.current != (int)net.local_side));
                                realmrun_redraw_mark_all(&rd);
                                ended_turn = 1;
                                if (net.mode != REALMRUN_NET_NONE) {
                                    uint8_t *sbuf = NULL;
                                    size_t slen = 0;
                                    if (realmrun_frontend_session_save_blob(opts->session, &sbuf, &slen) == REALMRUN_OK) {
                                        const int current = opts->session->session.game.current;
                                        (void)realmrun_net_mp_send_turn_done(&net, -1,
                                                                             (uint8_t)(current >= 0 ? current : 0),
                                                                             sbuf, slen);
                                        free(sbuf);
                                    }
                                }
                                if (opts->pbem_out_path && *opts->pbem_out_path) {
                                    if (sdl_export_pbem_session(opts->pbem_out_path, opts->pbem_pass,
                                                                opts->session, active_scn_dir)) {
                                        snprintf(net_banner, sizeof(net_banner), "PBEM SAVED: %s",
                                                 opts->pbem_out_path);
                                        net_banner_until = SDL_GetTicks() + 4500u;
                                    }
                                }
                            } else {
                                if (hres == REALMRUN_HUD_RES_HERO_HIRED &&
                                    hud.selected_stack_index >= 0 &&
                                    hud.selected_stack_index < REALMRUN_STACK_POOL) {
                                    const realmrun_stack *hs =
                                        realmrun_stack_at_const(&opts->session->session.game.stacks,
                                                                hud.selected_stack_index);
                                    if (hs && hs->used && opts->session->scene.map) {
                                        realmrun_map_view_center_on_tile(
                                            &opts->session->view, opts->session->scene.map,
                                            hs->x, hs->y);
                                    }
                                    realmrun_redraw_mark_all(&rd);
                                }
                                if (hres == REALMRUN_HUD_RES_STACK_SPLIT &&
                                    hud.selected_stack_index >= 0 &&
                                    hud.dialog.split_take > 0) {
                                    int orig_idx = hud.selected_stack_index;
                                    realmrun_stack_pool *st = &opts->session->session.game.stacks;
                                    uint64_t orig_gen = (orig_idx >= 0 && orig_idx < REALMRUN_STACK_POOL) ? st->slot_gen[orig_idx] : 0u;
                                    int ni = realmrun_stack_split(st, orig_idx, hud.dialog.split_take);
                                    if (ni >= 0) {
                                        int kept = st->stacks[orig_idx].count;
                                        sdl_clear_stack_defer(ni);
                                        for (size_t i = 0u; i < g_defer_count; i++) {
                                            sdl_defer_entry *e = &g_defer_list[i];
                                            if (e->stack_idx == orig_idx && e->stack_gen == orig_gen && e->unit_idx >= (uint8_t)kept) {
                                                e->stack_idx = ni;
                                                e->stack_gen = st->slot_gen[ni];
                                                e->unit_idx = (uint8_t)(e->unit_idx - kept);
                                            }
                                        }
                                        sdl_rebuild_defer_counts();
                                        sdl_clear_subset_plot(orig_idx);
                                        sdl_clear_subset_plot(ni);
                                        g_hover_world_epoch++;
                                        g_full_touch_gen = 0u;
                                        hud.selected_stack_index = ni;
                                    }
                                    realmrun_redraw_mark_all(&rd);
                                }
                                if (hres == REALMRUN_HUD_RES_OPTIONS_CHANGED) {
                                    sdl_sync_live_options(opts, opts->session, 1);
                                    realmrun_redraw_mark_all(&rd);
                                }
                                realmrun_hud_sync(&hud, opts->session);
                                sdl_clear_turn_gate(opts->session, &hud);
                                if (prev_modal == REALMRUN_HUD_MODAL_CITY_CAPTURE)
                                    (void)sdl_update_eliminations_and_check_endgame(
                                        &surf, opts->session, &hud);
                            }
                            if (!g_endgame_shown &&
                                hud.dialog.kind == REALMRUN_HUD_MODAL_NONE &&
                                !realmrun_frontend_session_banner_up(opts->session) &&
                                sdl_campaign_resign_check(&surf, opts->session, &hud)) {
                                int wside = opts->session->session.game.current;
                                g_endgame_shown = 1;
                                sdl_show_endgame_screen(&surf, opts->session, &hud, 1,
                                                        wside, &g_endgame_quit);
                                sdl_campaign_advance_win(&surf, opts->session, wside);
                            }
                        }
                        if (is_session_map_blocked(opts->session, &hud) || ended_turn) {
                            realmrun_map_scroll_cancel(&ms, ev_now);
                            if (hud.hover_visible) {
                                hud.hover_visible = 0;
                                realmrun_redraw_mark_all(&rd);
                            }
                        }
                        if (dz && realmrun_frontend_session_zoom(opts->session, dz))
                            realmrun_redraw_mark_all(&rd);
                    }
                    if (disband_idx >= 0) {
                        realmrun_game *g = opts->session && opts->session->opened
                            ? &opts->session->session.game : NULL;
                        realmrun_stack *ds = g ? realmrun_stack_at(&g->stacks, disband_idx) : NULL;
                        if (!ds || is_session_map_blocked(opts->session, &hud) || net_wait_remote ||
                            hud.selected_stack_index != disband_idx || g->current != disband_side ||
                            !ds->used || ds->count <= 0 || ds->count > REALMRUN_STACK_MAX_UNITS ||
                            disband_gen != g->stacks.slot_gen[disband_idx] ||
                            !sdl_stacks_equal_for_disband(&disband_snap, ds) ||
                            (hud.sidebar_unit_sel_mask & (uint8_t)((1u << (unsigned)ds->count) - 1u)) != disband_mask) {
                            disband_idx = -1;
                            disband_prompt_shown = 0;
                            disband_gen = 0u;
                            disband_until = 0u;
                            disband_banner[0] = '\0';
                            disband_banner_timed = 0;
                            realmrun_redraw_mark_all(&rd);
                        }
                    }
                } while (running && !g_quit_requested && SDL_PollEvent(&ev));
            }
            if (g_quit_requested) running = 0;

            if (!running) break;

            /* Advance the S-M2-01 100 ms base map timer (coalesced arrow-key
             * steps, edge-scroll ramp, and any visible map animations). */
            if (opts->session)
                realmrun_map_scroll_tick(&ms, SDL_GetTicks(), NULL);
            int march_net_wait = net_sync_pending ||
                (net.mode != REALMRUN_NET_NONE && opts->session && opts->session->opened &&
                 opts->session->session.game.current != (int)net.local_side);
            if (march_net_wait && g_march.active)
                sdl_cancel_march(opts->session, &hud, &rd);
            int march_win_vis = !(SDL_GetWindowFlags(win) & (SDL_WINDOW_HIDDEN | SDL_WINDOW_MINIMIZED));
            if (march_win_vis && g_march.active && g_march.needs_present && g_march.present_retry_armed &&
                !march_net_wait && SDL_TICKS_PASSED(SDL_GetTicks(), g_march.next_tick)) {
                g_march.present_retry_armed = 0;
                realmrun_redraw_mark_all(&rd);
            }
            if (march_win_vis && g_march.active && !g_march.needs_present && !march_net_wait && opts->session &&
                SDL_TICKS_PASSED(SDL_GetTicks(), g_march.next_tick)) {
                sdl_tick_active_march(&surf, opts->session, &hud, &rd);
                if (g_quit_requested) {
                    running = 0;
                    break;
                }
                if (!g_march.active && hud.cursor_visible) {
                    g_hover_world_epoch++;
                    sdl_update_hover_path_and_cursor(
                        opts->session, &hud, hud.cursor_x, hud.cursor_y,
                        map_dst_x, map_dst_y, map_view_w, map_view_h,
                        is_session_map_blocked(opts->session, &hud));
                    realmrun_redraw_mark_all(&rd);
                }
            }
            /* Drain pending gameplay SFX events (P0-WIRE-SFX) once per frame:
             * combat / ruin search / city capture / quest / level-up sounds
             * queued by the core this frame play at most once each. */
            sdl_sfx_pump(opts);
            sdl_music_rotate_if_eof(opts->audio);
            if (hud.cursor_visible &&
                (hud.cursor_kind == REALMRUN_HUD_CURSOR_BOOTS ||
                 hud.cursor_kind == REALMRUN_HUD_CURSOR_WINGS ||
                 hud.cursor_kind == REALMRUN_HUD_CURSOR_ANVIL)) {
                uint8_t next_anim = (uint8_t)((SDL_GetTicks() / 150u) & 3u);
                if (next_anim != hud.cursor_anim) {
                    hud.cursor_anim = next_anim;
                    realmrun_redraw_mark_all(&rd);
                }
            }
            if (opts->session && opts->session->opened &&
                !(SDL_GetWindowFlags(win) & (SDL_WINDOW_HIDDEN | SDL_WINDOW_MINIMIZED)) &&
                !is_session_map_blocked(opts->session, &hud)) {
                uint8_t next_tick = (uint8_t)((SDL_GetTicks() / 300u) & 3u);
                if (next_tick != opts->session->view.anim_tick) {
                    opts->session->view.anim_tick = next_tick;
                    int sel_si = hud.selected_stack_index;
                    if (sel_si >= 0 && sel_si < REALMRUN_STACK_POOL &&
                        !(g_march.active && sel_si == g_march.stack_idx)) {
                        static const uint8_t k_idle[4] = { 0, 3, 2, 3 };
                        hud.stack_anim[sel_si] = k_idle[next_tick & 3u];
                    }
                    realmrun_redraw_mark_all(&rd);
                }
            }
            continue;
        }

        /* A present is due: upload the dirty region and show it. */
        if (opts->session) {
            const int sx = (int)opts->session->view.scroll_x;
            const int sy = (int)opts->session->view.scroll_y;
            const int tpx = (int)opts->session->view.tile_px;
            const int map_blocked = is_session_map_blocked(opts->session, &hud) ||
                net_sync_pending ||
                (net.mode != REALMRUN_NET_NONE && opts->session->opened &&
                 opts->session->session.game.current != (int)net.local_side);
            const int tip_blocked = map_blocked || !hud.cursor_visible ||
                tip_pointer_outside || minimap_dragging ||
                (rmb_drag_down && rmb_drag_moved) || (!framed_hud && g_cursor_x >= 528);
            if (sx != last_tip_sx || sy != last_tip_sy || tpx != last_tip_tpx ||
                g_hover_world_epoch != last_tip_epoch || tip_blocked != last_tip_blocked ||
                (tip_blocked && hud.hover_visible) ||
                (!tip_blocked && (g_cursor_x != hud.hover_x || g_cursor_y != hud.hover_y))) {
                sdl_update_hover_tooltip(opts->session, &hud, &rd, g_cursor_x, g_cursor_y,
                                         map_dst_x, map_dst_y, map_view_w, map_view_h,
                                         tip_blocked);
                last_tip_sx = sx;
                last_tip_sy = sy;
                last_tip_tpx = tpx;
                last_tip_epoch = g_hover_world_epoch;
                last_tip_blocked = tip_blocked;
            }
        }
        realmrun_redraw_region region;
        realmrun_redraw_take_region(&rd, &region);

        /* Session mode: render the current map viewport and the HUD overlay into
         * the indexed framebuffer first (both allocate nothing — D-019), then the
         * existing dirty-rect upload path streams it to the texture. */
        int disband_active = 0;
        int disband_banner_drawn = 0;
        int disband_bx = 0, disband_by = 0, disband_bw = 0, disband_bh = 0;
        if (opts->session) {
            realmrun_frontend_session_render_at(opts->session, fb->pixels,
                                                game_w, game_h, map_dst_x, map_dst_y);
            realmrun_hud_render(&hud, opts->session, fb->pixels, game_w, game_h, game_w);
            int net_wait = (net.mode != REALMRUN_NET_NONE && opts->session->opened &&
                            opts->session->session.game.current != (int)net.local_side);
            Uint32 banner_now = SDL_GetTicks();
            disband_active = (disband_idx >= 0 && !disband_prompt_shown) ||
                (disband_banner_timed && !SDL_TICKS_PASSED(banner_now, disband_banner_until));
            int ui_active = g_ui_banner[0] && !SDL_TICKS_PASSED(banner_now, g_ui_banner_until);
            int net_active = net_banner[0] && !SDL_TICKS_PASSED(banner_now, net_banner_until);
            int allied_active = surf.allied_notice_timed &&
                !SDL_TICKS_PASSED(banner_now, surf.allied_notice_until);
            if (disband_active || ui_active || allied_active || net_wait || net_active) {
                const char *rows[5];
                int row_cnt = 0;
                int disband_row = -1;
                char net_wait_msg[96];
                if (disband_active && row_cnt < (int)(sizeof(rows) / sizeof(rows[0]))) {
                    rows[row_cnt++] = disband_banner;
                    disband_row = row_cnt - 1;
                    disband_banner_drawn = 1;
                }
                if (ui_active && row_cnt < (int)(sizeof(rows) / sizeof(rows[0])))
                    rows[row_cnt++] = g_ui_banner;
                if (allied_active && row_cnt < (int)(sizeof(rows) / sizeof(rows[0])))
                    rows[row_cnt++] = "CANNOT ATTACK ALLY (BREAK ALLIANCE IN DIPLOMACY FIRST)";
                if (net_active && row_cnt < (int)(sizeof(rows) / sizeof(rows[0])))
                    rows[row_cnt++] = net_banner;
                if (net_wait && row_cnt < (int)(sizeof(rows) / sizeof(rows[0]))) {
                    snprintf(net_wait_msg, sizeof(net_wait_msg), "NETWORK: WAITING FOR SIDE %d TURN",
                             opts->session->session.game.current);
                    rows[row_cnt++] = net_wait_msg;
                }
                uint8_t c_bg = sdl_nearest_rgb(fb->palette, 12, 24, 46);
                uint8_t c_gd = sdl_nearest_rgb(fb->palette, 235, 195, 70);
                uint8_t c_tx = sdl_nearest_rgb(fb->palette, 255, 245, 180);
                uint8_t c_sh = sdl_nearest_rgb(fb->palette, 8, 10, 18);
                int area_w = game_w < 520 ? game_w : 520;
                int max_bw = area_w < 490 ? area_w : 490;
                int min_bw = max_bw < 140 ? max_bw : 140;
                int max_chars = (max_bw - 16) / 6;
                if (max_chars < 1) max_chars = 1;
                if (max_chars > 79) max_chars = 79;
                int by = 42;
                for (int r = 0; r < row_cnt; r++) {
                    size_t len = strlen(rows[r]);
                    size_t line_cap = (size_t)max_chars;
                    int lines = len > line_cap ? 2 : 1;
                    size_t max_line_len = len > line_cap ? line_cap : len;
                    int bh = 6 + lines * 12;
                    int bw = (int)max_line_len * 6 + 16;
                    if (bw < min_bw) bw = min_bw;
                    if (bw > max_bw) bw = max_bw;
                    int bx = (area_w - bw) / 2;
                    if (bx < 0) bx = 0;
                    sdl_fb_fill(fb, bx, by, bw, bh, c_bg);
                    sdl_fb_frame(fb, bx, by, bw, bh, c_gd);
                    char line[80];
                    memcpy(line, rows[r], max_line_len);
                    line[max_line_len] = '\0';
                    sdl_text_shadow(fb, bx + 8, by + 5, line, c_tx, c_sh);
                    if (lines == 2) {
                        size_t rest = len - line_cap;
                        if (rest > line_cap) rest = line_cap;
                        memcpy(line, rows[r] + line_cap, rest);
                        line[rest] = '\0';
                        sdl_text_shadow(fb, bx + 8, by + 17, line, c_tx, c_sh);
                    }
                    if (r == disband_row) {
                        disband_bx = bx;
                        disband_by = by;
                        disband_bw = bw;
                        disband_bh = bh;
                    }
                    by += bh + 2;
                }
            }
        }

        int out_w, out_h;
        if (SDL_GetRendererOutputSize(ren, &out_w, &out_h) != 0)
            SDL_GetWindowSize(win, &out_w, &out_h);

        SDL_Rect dst;
        sdl_compute_present_dst(game_w, game_h, out_w, out_h,
                                g_active_options.scale_mode, &dst);

        int banner_visible = disband_banner_drawn &&
            disband_bx >= 0 && disband_by >= 0 &&
            disband_bx + disband_bw <= game_w && disband_by + disband_bh <= game_h &&
            dst.w > 0 && dst.h > 0 &&
            !(SDL_GetWindowFlags(win) & (SDL_WINDOW_HIDDEN | SDL_WINDOW_MINIMIZED));

        int upload_ok = 1;
        int banner_uploaded = 0;
        uint64_t uploads_before = uploads;
        if (region.full) {
            realmrun_rect whole = { 0, 0, game_w, game_h };
            if (upload_rect(surf.tex, fb, whole, scratch) != 0)
                upload_ok = 0;
            else if (disband_banner_drawn &&
                     whole.x <= disband_bx && whole.y <= disband_by &&
                     whole.x + whole.w >= disband_bx + disband_bw &&
                     whole.y + whole.h >= disband_by + disband_bh)
                banner_uploaded = 1;
            uploads++;
        } else {
            for (int i = 0; i < region.nrects; i++) {
                realmrun_rect rect = region.rects[i];
                if (upload_rect(surf.tex, fb, rect, scratch) != 0)
                    upload_ok = 0;
                else if (disband_banner_drawn &&
                         rect.x <= disband_bx && rect.y <= disband_by &&
                         rect.x + rect.w >= disband_bx + disband_bw &&
                         rect.y + rect.h >= disband_by + disband_bh)
                    banner_uploaded = 1;
                uploads++;
            }
        }
        if (disband_idx >= 0 && disband_active && banner_visible && !banner_uploaded) {
            realmrun_rect banner = { disband_bx, disband_by, disband_bw, disband_bh };
            if (upload_rect(surf.tex, fb, banner, scratch) != 0)
                upload_ok = 0;
            else
                banner_uploaded = 1;
            uploads++;
        }

        SDL_SetRenderDrawColor(ren, 0, 0, 0, 255);
        int clear_rc = SDL_RenderClear(ren);
        SDL_Texture *frame_tex = sdl_frame_texture(ren, surf.tex, fb, uploads != uploads_before);
        int copy_rc = sdl_copy_frame(ren, frame_tex, &dst);
        sdl_draw_crt_scanlines(ren, &dst, g_active_options.crt_scanlines);
        sdl_draw_side_panels(ren, fb, opts->session, &hud, out_w, out_h, &dst, &net);
        int flush_rc = 0;
#if SDL_VERSION_ATLEAST(2, 0, 10)
        flush_rc = SDL_RenderFlush(ren);
#endif
        SDL_RenderPresent(ren);
        /* Intentional SDL2 API boundary (matching disband_idx below): SDL_RenderPresent()
         * returns void with no swap-status contract; window visibility plus upload/clear/copy/flush
         * status is the complete observable presentation check available in SDL2. */
        if (g_march.active && g_march.needs_present) {
            int window_visible = !(SDL_GetWindowFlags(win) & (SDL_WINDOW_HIDDEN | SDL_WINDOW_MINIMIZED));
            if (!window_visible) {
                g_march.present_retry_armed = 0;
            } else if (upload_ok && clear_rc == 0 && copy_rc == 0 && flush_rc == 0) {
                g_march.needs_present = 0;
                g_march.present_retry_armed = 0;
                g_march.present_retries = 0;
                int dms = sdl_step_delay_ms();
                g_march.next_tick = SDL_GetTicks() + (uint32_t)(dms > 0 ? dms : 0);
            } else if (!g_march.present_retry_armed) {
                if (++g_march.present_retries < 4) {
                    g_march.present_retry_armed = 1;
                    g_march.next_tick = SDL_GetTicks() + 100u;
                } else {
                    /* Atomic display-error contract: if the preview never presented, leave any
                     * prior saved goal/subset plot untouched; if already marching, pause cleanly
                     * with the in-progress goal already saved by the previous step. */
                    int was_preview = g_march.preview_pending;
                    sdl_cancel_march(opts->session, &hud, &rd);
                    if (hud.cursor_visible && opts->session) {
                        g_hover_world_epoch++;
                        sdl_update_hover_path_and_cursor(
                            opts->session, &hud, hud.cursor_x, hud.cursor_y,
                            map_dst_x, map_dst_y, map_view_w, map_view_h,
                            is_session_map_blocked(opts->session, &hud));
                    }
                    snprintf(g_ui_banner, sizeof(g_ui_banner), "%s",
                             was_preview ? "DISPLAY ERROR - ORDER UNCHANGED"
                                         : "DISPLAY ERROR - MARCH PAUSED");
                    g_ui_banner_until = SDL_GetTicks() + 2500u;
                }
            }
        }
        if (disband_idx >= 0) {
            if (!upload_ok || copy_rc != 0 ||
                (!disband_prompt_shown && (!banner_uploaded || !banner_visible))) {
                disband_idx = -1;
                disband_gen = 0u;
                disband_prompt_shown = 0;
                disband_banner[0] = '\0';
                disband_banner_timed = 0;
                realmrun_redraw_mark_all(&rd);
            } else if (!disband_prompt_shown) {
                Uint32 shown_at = SDL_GetTicks();
                disband_shown_at = shown_at;
                disband_until = shown_at + 3000u;
                disband_banner_until = disband_until;
                disband_banner_timed = 1;
                disband_prompt_shown = 1;
            } else if (!banner_visible && disband_active) {
                /* Prompt was active on this redraw but clipped/hidden. */
                disband_idx = -1;
                disband_gen = 0u;
                disband_prompt_shown = 0;
                disband_banner[0] = '\0';
                disband_banner_timed = 0;
                realmrun_redraw_mark_all(&rd);
            }
        }
    }

    realmrun_redraw_stats st;
    realmrun_redraw_get_stats(&rd, &st);
    if (opts->stats) {
        printf("realmrun --stats:\n");
        printf("  wakes          %llu\n", (unsigned long long)st.wakes);
        printf("  presents       %llu\n", (unsigned long long)st.presents);
        printf("  frames skipped %llu\n", (unsigned long long)st.frames_skipped);
        printf("  texture uploads %llu\n", (unsigned long long)uploads);
    }

    /* Episode-scoped HUD art: freed at EVERY pass end (a P2-CAMPAIGN-GUI-LOOP
     * reopen pass reloads it for the next episode in the same process). */
    realmrun_pcx_free(&turn_art);
    realmrun_pcx_free(&mainscr_art);
    realmrun_pcx_free(&bord_t_art);
    realmrun_pcx_free(&bord_b_art);
    realmrun_pcx_free(&bord_l_art);
    realmrun_pcx_free(&bord_r_art);
    realmrun_pcx_free(&progress_art);
    realmrun_pcx_free(&shield_art);
    realmrun_pcx_free(&but_main_art);
    realmrun_pcx_free(&mvarrow_art);
    realmrun_pcx_free(&cursors_art);
    realmrun_pcx_free(&ship_art);
    realmrun_pcx_free(&g_dlg_cmbt_art);
    realmrun_pcx_free(&g_cmbtpics_art);
    realmrun_pcx_free(&g_killpics_art);
    realmrun_pcx_free(&g_dlg_deth_art);
    realmrun_pcx_free(&g_pvictory_art);
    realmrun_pcx_free(&g_pdefeat_art);
    realmrun_pcx_free(&g_dlg_smal_art);
    realmrun_pcx_free(&g_but_med_art);
    realmrun_pcx_free(&g_but_smal_art);
    realmrun_pcx_free(&g_victory_art);
    realmrun_pcx_free(&g_bribe_art);
    realmrun_pcx_free(&g_sage_art);
    realmrun_pcx_free(&g_items_art);
    realmrun_pcx_free(&g_dlg_hinf_art);
    realmrun_pcx_free(&g_dlg_ipop_art);
    realmrun_pcx_free(&g_dlg_abil_art);
    realmrun_pcx_free(&g_dlg_big_art);
    realmrun_pcx_free(&g_dlg_med_art);
    realmrun_pcx_free(&g_butt_std_art);
    realmrun_pcx_free(&g_dlg_msg_art);
    realmrun_pcx_free(&g_frame200_art);
    realmrun_pcx_free(&g_quest_art);
    sdl_sfx_bank_free(opts->audio);
    for (int i = 0; i < REALMRUN_HUD_MAX_HER_ART; i++) {
        realmrun_pcx_free(&g_hero_male_art[i]);
        realmrun_pcx_free(&g_hero_female_art[i]);
    }
    for (int i = 0; i < 4; i++)
        realmrun_pcx_free(&g_advisor_art[i]);
    realmrun_pcx_free(&g_raze_art);
    realmrun_pcx_free(&g_hidden_art);
    for (int i = 0; i < REALMRUN_HUD_MAX_UNIT_KINDS; i++)
        realmrun_pcx_free(&g_unit_kind_art[i]);
    g_unit_kind_count = 0;
    for (int i = 0; i < REALMRUN_GAME_MAX_SIDES; i++) {
        realmrun_pcx_free(&unit_art[i]);
        realmrun_pcx_free(&flag_art[i]);
    }

    /* P2-CAMPAIGN-GUI-LOOP: won campaign endgame whose win advanced the
     * persisted progress to a following episode: release the finished
     * session (same save-on-close semantics as quitting) and reopen the
     * NEXT episode's setup screen in this process instead of exiting.
     * Defeats, finished campaigns, cutscene aborts, and caller-owned
     * sessions keep the previous exit / menu re-entry flow. */
    /* A window close that arrived AFTER the endgame ack (e.g. while the
     * progress file was being written) sits unpollwed in the event queue —
     * the main loop breaks on g_endgame_shown before its own SDL_QUIT
     * handler runs. Peek for it here so the reopen never overrides it
     * (review 2026-11-16 round 3). */
    realmrun_net_lan_discovery_close(&lan_beacon);
    realmrun_net_mp_close(&net);
    SDL_Event pend;
    const int quit_pending = g_quit_requested ||
        (SDL_PeepEvents(&pend, 1, SDL_PEEKEVENT, SDL_QUIT, SDL_QUIT) > 0);

    if (g_endgame_shown && !g_endgame_quit && !quit_pending &&
        g_campaign_next_dir[0] && !g_campaign_movie_quit &&
        opts->session == &setup_fs) {
        realmrun_pcx_free(&g_menu_cursors_art);
        if (opts->save_path) {
            realmrun_err se = realmrun_frontend_session_save_file(&setup_fs,
                                                                  opts->save_path);
            if (se != REALMRUN_OK)
                fprintf(stderr, "realmrun: cannot write save '%s': %s\n",
                        opts->save_path, realmrun_strerror(se));
        }
        realmrun_frontend_session_close(&setup_fs);
        opts->session = NULL;
        /* Consume the transition into its own buffer NOW: a defeat in the
         * NEXT episode must never re-trigger this reopen (next_dir is only
         * re-set by another WON + advanced + persisted episode). */
        snprintf(g_campaign_reopen_dir, sizeof(g_campaign_reopen_dir), "%s",
                 g_campaign_next_dir);
        g_campaign_next_dir[0] = '\0';
        opts->setup_scenario_dir = g_campaign_reopen_dir; /* static: outlives the goto */
        /* Keep opts->setup_data_dir: the reopened session needs the shared
         * data root (rules/art VFS) exactly like menu-launched episodes;
         * g_campaign_reopen just skips the main menu for this one pass. */
        g_campaign_reopen = 1;
        g_cursor_visible = 0; /* fresh episode: cursor-hidden start, as at window open */
        g_last_stick_ms = 0;
        g_mouse_seen_first = 0;
        /* Drain the endgame ack + stale input but PRESERVE pending quit
         * requests: a window close arriving right now must survive into the
         * fresh episode's setup screen instead of being flushed away. */
        while (SDL_PeepEvents(&pend, 1, SDL_GETEVENT,
                              SDL_FIRSTEVENT, SDL_QUIT - 1) > 0) {
        }
        while (SDL_PeepEvents(&pend, 1, SDL_GETEVENT,
                              SDL_QUIT + 1, SDL_LASTEVENT) > 0) {
        }
        sdl_phase("reopen", g_campaign_reopen_dir);
        goto reopen_episode;
    }

    /* The setup phase opened its own session (T-M4-06 slice 2): save-on-quit
     * (mirroring src/main.c's --save contract) then release it. */
    if (opts->session == &setup_fs) {
        if (opts->save_path) {
            realmrun_err se = realmrun_frontend_session_save_file(&setup_fs,
                                                                  opts->save_path);
            if (se != REALMRUN_OK)
                fprintf(stderr, "realmrun: cannot write save '%s': %s\n",
                        opts->save_path, realmrun_strerror(se));
        }
        realmrun_frontend_session_close(&setup_fs);
    }
    sdl_loop_cleanup(&surf, pixels);
    return 0;
}
