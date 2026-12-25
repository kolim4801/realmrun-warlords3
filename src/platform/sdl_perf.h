/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_SDL_PERF_H
#define REALMRUN_SDL_PERF_H
#include "../core/movement.h"
#include "../core/mixer.h"
#include "../core/frontend_session.h"

typedef struct {
    realmrun_path_scratch scratch;
    realmrun_path_flood flood;
    int valid, stack_idx, turn, side, move_type, slot0_mode, hidden_map;
    unsigned sx, sy, map_w, map_h;
    uint64_t fog_gen, occ_hash;
    uint32_t turn_budget, turn_max_mp, max_cost;
    uint16_t unk_cost;
    const realmrun_map *map_ptr;
    const realmrun_move_cost_table *table;
    realmrun_tile_explored_fn is_explored, is_blocked;
    realmrun_tile_blocked_fn is_turn_blocked;
    const void *explored_ctx, *blocked_ctx, *turn_blocked_ctx;
} sdl_hover_flood_cache;
void sdl_hover_flood_init(sdl_hover_flood_cache *c);
void sdl_hover_flood_free(sdl_hover_flood_cache *c);
void sdl_hover_flood_invalidate(sdl_hover_flood_cache *c);
realmrun_err sdl_hover_flood_ensure(sdl_hover_flood_cache *c, int stack_idx, uint64_t occ_hash, const realmrun_map *m, const realmrun_move_cost_table *t, realmrun_move_type mt, int slot0_mode, int hidden_map, uint64_t fog_gen, realmrun_tile_explored_fn is_explored, const void *explored_ctx, uint16_t unk_cost, realmrun_tile_explored_fn is_blocked, const void *blocked_ctx, realmrun_tile_blocked_fn is_turn_blocked, const void *turn_blocked_ctx, uint32_t turn_budget, uint32_t turn_max_mp, unsigned sx, unsigned sy, uint32_t max_cost);
realmrun_err sdl_hover_flood_query(const sdl_hover_flood_cache *c, unsigned dx, unsigned dy, realmrun_point *out, size_t out_cap, size_t *out_len, uint32_t *out_cost);
int sdl_hover_flood_query_best_neighbor(const sdl_hover_flood_cache *c, unsigned tx, unsigned ty, realmrun_point *out, size_t out_cap, size_t *out_len, uint32_t *out_cost);
int sdl_xbr_mt_scale_indexed_rect(const uint8_t *idx_src, const uint8_t pal[768], int w, int h, uint8_t *dst, int factor, int rx, int ry, int rw, int rh);
void sdl_xbr_mt_shutdown(void);
typedef struct { char path[1024]; realmrun_sound snd; int err; } sdl_sfx_preload_entry;
/* A successful take transfers ownership of snd.pcm; free it after all voices stop.
 * start returns 0 if another preload is still running. All APIs are main-thread only. */
int sdl_sfx_preload_start(const char *const *paths, int count);
int sdl_sfx_preload_poll_ready(void);
int sdl_sfx_preload_take(int index, realmrun_sound *out_snd);
void sdl_sfx_preload_shutdown(void);
void sdl_sfx_event_params(realmrun_sfx_event ev,
                          const realmrun_frontend_session *fs,
                          int has_pos, int tile_x, int tile_y, uint32_t *rng_state,
                          realmrun_mixer_play_params *out);
#endif
