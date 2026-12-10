/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "map_scroll.h"

#include <string.h>

void realmrun_map_scroll_config_defaults(realmrun_map_scroll_config *cfg)
{
    if (!cfg)
        return;
    memset(cfg, 0, sizeof(*cfg));

    cfg->base_timer_ms   = REALMRUN_MAP_TIMER_BASE_MS;
    cfg->sprite_mult     = REALMRUN_MAP_SPRITE_MULT_DEFAULT;
    cfg->water_mult      = REALMRUN_MAP_WATER_MULT_DEFAULT;
    cfg->water_phases    = REALMRUN_MAP_WATER_PHASES_DEFAULT;
    cfg->sprite_phases   = REALMRUN_MAP_SPRITE_PHASES_DEFAULT;
    cfg->clock_period_ms = REALMRUN_MAP_CLOCK_PERIOD_MS;

    cfg->tile_px         = REALMRUN_MAP_TILE_PX_DEFAULT;
    cfg->key_step_tiles  = REALMRUN_MAP_KEY_STEP_TILES_DEFAULT;
    cfg->screen_w        = REALMRUN_MAP_SCREEN_W_DEFAULT;
    cfg->screen_h        = REALMRUN_MAP_SCREEN_H_DEFAULT;
    cfg->view_w_px       = REALMRUN_MAP_TACTICAL_W_DEFAULT;
    cfg->view_h_px       = REALMRUN_MAP_TACTICAL_H_DEFAULT;

    cfg->edge_left_px    = REALMRUN_MAP_EDGE_LEFT_PX_DEFAULT;
    cfg->edge_top_px     = REALMRUN_MAP_EDGE_TOP_PX_DEFAULT;
    cfg->edge_right_px   = REALMRUN_MAP_EDGE_RIGHT_PX_DEFAULT;
    cfg->edge_bottom_px  = REALMRUN_MAP_EDGE_BOTTOM_PX_DEFAULT;

    cfg->ramp_init_px    = REALMRUN_MAP_RAMP_INIT_PX_DEFAULT;
    cfg->ramp_step_px    = REALMRUN_MAP_RAMP_STEP_PX_DEFAULT;
    cfg->ramp_max_px     = REALMRUN_MAP_RAMP_MAX_PX_DEFAULT;

    cfg->minimap_scale_num = REALMRUN_MAP_MINIMAP_SCALE_NUM_DEFAULT;
    cfg->minimap_scale_den = REALMRUN_MAP_MINIMAP_SCALE_DEN_DEFAULT;
    cfg->minimap_box_w     = REALMRUN_MAP_MINIMAP_BOX_W_DEFAULT;
    cfg->minimap_box_h     = REALMRUN_MAP_MINIMAP_BOX_H_DEFAULT;

    cfg->have_policy_flags         = 1;
    cfg->shared_base_timer         = 1;
    cfg->sprite_anim_during_scroll = 1;
    cfg->key_repeat_event_driven   = 1;
}

static void normalize_cfg(realmrun_map_scroll_config *c)
{
    if (c->base_timer_ms == 0u)   c->base_timer_ms   = REALMRUN_MAP_TIMER_BASE_MS;
    if (c->sprite_mult == 0u)     c->sprite_mult     = REALMRUN_MAP_SPRITE_MULT_DEFAULT;
    if (c->water_mult == 0u)      c->water_mult      = REALMRUN_MAP_WATER_MULT_DEFAULT;
    if (c->water_phases == 0u)    c->water_phases    = REALMRUN_MAP_WATER_PHASES_DEFAULT;
    if (c->sprite_phases == 0u)   c->sprite_phases   = REALMRUN_MAP_SPRITE_PHASES_DEFAULT;
    if (c->clock_period_ms == 0u) c->clock_period_ms = REALMRUN_MAP_CLOCK_PERIOD_MS;

    if (c->tile_px <= 0)          c->tile_px         = REALMRUN_MAP_TILE_PX_DEFAULT;
    if (c->key_step_tiles <= 0)   c->key_step_tiles  = REALMRUN_MAP_KEY_STEP_TILES_DEFAULT;
    if (c->screen_w <= 0)         c->screen_w        = REALMRUN_MAP_SCREEN_W_DEFAULT;
    if (c->screen_h <= 0)         c->screen_h        = REALMRUN_MAP_SCREEN_H_DEFAULT;
    if (c->view_w_px <= 0) {
        c->view_w_px = (c->view && c->view->view_w > 0)
                           ? c->view->view_w
                           : REALMRUN_MAP_TACTICAL_W_DEFAULT;
    }
    if (c->view_h_px <= 0) {
        c->view_h_px = (c->view && c->view->view_h > 0)
                           ? c->view->view_h
                           : REALMRUN_MAP_TACTICAL_H_DEFAULT;
    }

    if (c->edge_left_px <= 0)     c->edge_left_px    = REALMRUN_MAP_EDGE_LEFT_PX_DEFAULT;
    if (c->edge_top_px <= 0)      c->edge_top_px     = REALMRUN_MAP_EDGE_TOP_PX_DEFAULT;
    if (c->edge_right_px <= 0)    c->edge_right_px   = REALMRUN_MAP_EDGE_RIGHT_PX_DEFAULT;
    if (c->edge_bottom_px <= 0)   c->edge_bottom_px  = REALMRUN_MAP_EDGE_BOTTOM_PX_DEFAULT;

    if (c->ramp_init_px <= 0)     c->ramp_init_px    = REALMRUN_MAP_RAMP_INIT_PX_DEFAULT;
    if (c->ramp_step_px <= 0)     c->ramp_step_px    = REALMRUN_MAP_RAMP_STEP_PX_DEFAULT;
    if (c->ramp_max_px <= 0)      c->ramp_max_px     = REALMRUN_MAP_RAMP_MAX_PX_DEFAULT;

    if (c->minimap_scale_num <= 0) c->minimap_scale_num = REALMRUN_MAP_MINIMAP_SCALE_NUM_DEFAULT;
    if (c->minimap_scale_den <= 0) c->minimap_scale_den = REALMRUN_MAP_MINIMAP_SCALE_DEN_DEFAULT;
    if (c->minimap_box_w <= 0)     c->minimap_box_w     = REALMRUN_MAP_MINIMAP_BOX_W_DEFAULT;
    if (c->minimap_box_h <= 0)     c->minimap_box_h     = REALMRUN_MAP_MINIMAP_BOX_H_DEFAULT;

    if (!c->have_policy_flags) {
        c->shared_base_timer         = 1;
        c->sprite_anim_during_scroll = 1;
        c->key_repeat_event_driven   = 1;
    }
}

static int effective_tile_px(const realmrun_map_scroll *ms)
{
    if (ms->cfg.follow_view_tile_px && ms->cfg.view && ms->cfg.view->tile_px >= 1u)
        return (int)ms->cfg.view->tile_px;
    return ms->cfg.tile_px;
}

static void sync_from_view(realmrun_map_scroll *ms)
{
    if (ms->cfg.view) {
        ms->scroll_x = ms->cfg.view->scroll_x;
        ms->scroll_y = ms->cfg.view->scroll_y;
    }
}

static void clamp_scroll(realmrun_map_scroll *ms)
{
    long tpx = (long)effective_tile_px(ms);
    int vw = (ms->cfg.view && ms->cfg.view->view_w > 0) ? ms->cfg.view->view_w : ms->cfg.view_w_px;
    int vh = (ms->cfg.view && ms->cfg.view->view_h > 0) ? ms->cfg.view->view_h : ms->cfg.view_h_px;

    if (ms->scroll_x < 0)
        ms->scroll_x = 0;
    if (ms->scroll_y < 0)
        ms->scroll_y = 0;

    if (ms->cfg.map) {
        long map_w = (long)ms->cfg.map->width *
                     (long)((ms->cfg.view && ms->cfg.view->tile_px >= 1u)
                                ? (long)ms->cfg.view->tile_px
                                : tpx);
        long map_h = (long)ms->cfg.map->height *
                     (long)((ms->cfg.view && ms->cfg.view->tile_px >= 1u)
                                ? (long)ms->cfg.view->tile_px
                                : tpx);
        long max_x = map_w - vw;
        long max_y = map_h - vh;
        if (max_x < 0) max_x = 0;
        if (max_y < 0) max_y = 0;
        if (ms->scroll_x > max_x) ms->scroll_x = max_x;
        if (ms->scroll_y > max_y) ms->scroll_y = max_y;
    } else if (ms->has_upper_bounds) {
        long map_w = ms->cfg.map_w_px > 0 ? ms->cfg.map_w_px : (long)ms->cfg.map_w_tiles * tpx;
        long map_h = ms->cfg.map_h_px > 0 ? ms->cfg.map_h_px : (long)ms->cfg.map_h_tiles * tpx;
        if (map_w > 0) {
            long max_x = map_w - vw;
            if (max_x < 0) max_x = 0;
            if (ms->scroll_x > max_x) ms->scroll_x = max_x;
        }
        if (map_h > 0) {
            long max_y = map_h - vh;
            if (max_y < 0) max_y = 0;
            if (ms->scroll_y > max_y) ms->scroll_y = max_y;
        }
    }

    if (ms->cfg.view) {
        ms->cfg.view->scroll_x = ms->scroll_x;
        ms->cfg.view->scroll_y = ms->scroll_y;
        if (ms->cfg.map)
            realmrun_map_view_clamp(ms->cfg.view, ms->cfg.map);
        ms->scroll_x = ms->cfg.view->scroll_x;
        ms->scroll_y = ms->cfg.view->scroll_y;
    }
}

static int is_scrolling_active(const realmrun_map_scroll *ms)
{
    int key_pending = (ms->pending_key_tiles_x != 0 || ms->pending_key_tiles_y != 0);
    int edge_active = (ms->focused && !ms->hidden && ms->edge_band != REALMRUN_EDGE_NONE);
    return key_pending || edge_active;
}

/* Advance monotonic 64-bit elapsed time from `now_ms` using signed 32-bit
 * deltas so `uint32_t` wraparound across UINT32_MAX is seamless and any
 * slightly out-of-order `now_ms` cannot underflow slot indices. */
static void advance_time(realmrun_map_scroll *ms, uint32_t now_ms)
{
    int32_t delta = (int32_t)(now_ms - ms->last_now_ms);
    if (delta > 0) {
        ms->elapsed_ms += (uint64_t)(uint32_t)delta;
        ms->last_now_ms = now_ms;
    }
}

static void sync_last_slot(realmrun_map_scroll *ms, uint64_t floor_slot)
{
    if (ms->water_anim_visible && ms->sprite_anim_visible) {
        ms->last_slot = ms->last_water_slot < ms->last_sprite_slot
                            ? ms->last_water_slot
                            : ms->last_sprite_slot;
    } else if (ms->water_anim_visible) {
        ms->last_slot = ms->last_water_slot;
    } else if (ms->sprite_anim_visible) {
        ms->last_slot = ms->last_sprite_slot;
    } else if (floor_slot > ms->last_slot) {
        ms->last_slot = floor_slot;
    }
}

static void catch_up_suppressed_anims(realmrun_map_scroll *ms)
{
    uint64_t floor_slot = ms->elapsed_ms / (uint64_t)ms->cfg.base_timer_ms;
    if (!ms->water_anim_visible) {
        if (floor_slot > ms->last_water_slot)
            ms->last_water_slot = floor_slot;
    }
    if (!ms->sprite_anim_visible ||
        (is_scrolling_active(ms) && !ms->cfg.sprite_anim_during_scroll)) {
        if (floor_slot > ms->last_sprite_slot)
            ms->last_sprite_slot = floor_slot;
    }
    sync_last_slot(ms, floor_slot);
}

static void anchor_key_scroll_slot(realmrun_map_scroll *ms)
{
    uint64_t floor_slot = ms->elapsed_ms / (uint64_t)ms->cfg.base_timer_ms;
    if (ms->cfg.shared_base_timer) {
        if (floor_slot > ms->last_scroll_slot)
            ms->last_scroll_slot = floor_slot;
    } else {
        ms->scroll_origin_ms = ms->last_now_ms;
        ms->scroll_origin_elapsed_ms = ms->elapsed_ms;
        ms->last_scroll_slot = 0;
    }
}

static void anchor_edge_scroll_slot(realmrun_map_scroll *ms)
{
    uint64_t floor_slot = ms->elapsed_ms / (uint64_t)ms->cfg.base_timer_ms;
    if (ms->cfg.shared_base_timer) {
        ms->last_edge_slot = floor_slot;
    } else {
        ms->edge_origin_elapsed_ms = ms->elapsed_ms;
        ms->last_edge_slot = 0;
    }
    if (ms->pending_key_tiles_x == 0 && ms->pending_key_tiles_y == 0)
        anchor_key_scroll_slot(ms);
}

/* Catch up idle 100 ms slots up to `now_ms` when transitioning from idle into
 * an active state (scrolling or newly-visible animation), without shifting the
 * shared base timer phase anchor `origin_ms`. */
static void catch_up_idle_slots(realmrun_map_scroll *ms, uint32_t now_ms)
{
    advance_time(ms, now_ms);
    uint64_t floor_slot = ms->elapsed_ms / (uint64_t)ms->cfg.base_timer_ms;
    int scrolling = is_scrolling_active(ms);

    if (!ms->water_anim_visible) {
        if (floor_slot > ms->last_water_slot)
            ms->last_water_slot = floor_slot;
    } else if (floor_slot > ms->last_water_slot) {
        /* Do not skip past an already-due visible water animation slot. */
        uint64_t next_w = ((ms->last_water_slot / ms->cfg.water_mult) + 1u) * ms->cfg.water_mult;
        uint64_t limit_w = (next_w <= floor_slot) ? (next_w - 1u) : floor_slot;
        if (limit_w > ms->last_water_slot)
            ms->last_water_slot = limit_w;
    }

    if (!ms->sprite_anim_visible ||
        (scrolling && !ms->cfg.sprite_anim_during_scroll)) {
        if (floor_slot > ms->last_sprite_slot)
            ms->last_sprite_slot = floor_slot;
    } else if (floor_slot > ms->last_sprite_slot) {
        /* Do not skip past an already-due visible sprite animation slot. */
        uint64_t next_s = ((ms->last_sprite_slot / ms->cfg.sprite_mult) + 1u) * ms->cfg.sprite_mult;
        uint64_t limit_s = (next_s <= floor_slot) ? (next_s - 1u) : floor_slot;
        if (limit_s > ms->last_sprite_slot)
            ms->last_sprite_slot = limit_s;
    }

    sync_last_slot(ms, floor_slot);

    if (ms->pending_key_tiles_x == 0 && ms->pending_key_tiles_y == 0)
        anchor_key_scroll_slot(ms);

    if (!(ms->focused && !ms->hidden && ms->edge_band != REALMRUN_EDGE_NONE))
        anchor_edge_scroll_slot(ms);

    if (!ms->clock_visible) {
        ms->last_clock_ms = ms->last_now_ms;
        ms->last_clock_elapsed_ms = ms->elapsed_ms;
    }
}

static void update_timer(realmrun_map_scroll *ms)
{
    if (ms->hidden) {
        ms->timer_armed = 0;
        ms->timer_due_ms = 0;
        if (ms->cfg.redraw)
            realmrun_redraw_disarm_timer(ms->cfg.redraw);
        return;
    }

    int key_pending = (ms->pending_key_tiles_x != 0 || ms->pending_key_tiles_y != 0);
    int edge_active = (ms->focused && !ms->hidden && ms->edge_band != REALMRUN_EDGE_NONE);
    int scrolling = key_pending || edge_active;
    int have_candidate = 0;
    uint64_t best_due_elapsed = 0;

    if (key_pending) {
        uint64_t due_elapsed;
        if (ms->cfg.shared_base_timer) {
            due_elapsed = (ms->last_scroll_slot + 1u) * (uint64_t)ms->cfg.base_timer_ms;
        } else {
            due_elapsed = ms->scroll_origin_elapsed_ms +
                          (ms->last_scroll_slot + 1u) * (uint64_t)ms->cfg.base_timer_ms;
        }
        best_due_elapsed = due_elapsed;
        have_candidate = 1;
    }

    if (edge_active) {
        uint64_t due_elapsed;
        if (ms->cfg.shared_base_timer) {
            due_elapsed = (ms->last_edge_slot + 1u) * (uint64_t)ms->cfg.base_timer_ms;
        } else {
            due_elapsed = ms->edge_origin_elapsed_ms +
                          (ms->last_edge_slot + 1u) * (uint64_t)ms->cfg.base_timer_ms;
        }
        if (!have_candidate || due_elapsed < best_due_elapsed) {
            best_due_elapsed = due_elapsed;
            have_candidate = 1;
        }
    }

    if (ms->sprite_anim_visible && (ms->cfg.sprite_anim_during_scroll || !scrolling)) {
        uint64_t next_slot = ((ms->last_sprite_slot / ms->cfg.sprite_mult) + 1u) * ms->cfg.sprite_mult;
        uint64_t due_elapsed = next_slot * (uint64_t)ms->cfg.base_timer_ms;
        if (!have_candidate || due_elapsed < best_due_elapsed) {
            best_due_elapsed = due_elapsed;
            have_candidate = 1;
        }
    }

    if (ms->water_anim_visible) {
        uint64_t next_slot = ((ms->last_water_slot / ms->cfg.water_mult) + 1u) * ms->cfg.water_mult;
        uint64_t due_elapsed = next_slot * (uint64_t)ms->cfg.base_timer_ms;
        if (!have_candidate || due_elapsed < best_due_elapsed) {
            best_due_elapsed = due_elapsed;
            have_candidate = 1;
        }
    }

    if (ms->clock_visible) {
        uint64_t next_idx = (ms->last_clock_elapsed_ms / (uint64_t)ms->cfg.clock_period_ms) + 1u;
        uint64_t due_elapsed = next_idx * (uint64_t)ms->cfg.clock_period_ms;
        if (!have_candidate || due_elapsed < best_due_elapsed) {
            best_due_elapsed = due_elapsed;
            have_candidate = 1;
        }
    }

    if (have_candidate) {
        uint32_t best_due_ms = ms->origin_ms + (uint32_t)best_due_elapsed;
        ms->timer_armed = 1;
        ms->timer_due_ms = best_due_ms;
        if (ms->cfg.redraw)
            realmrun_redraw_arm_timer(ms->cfg.redraw, best_due_ms);
    } else {
        ms->timer_armed = 0;
        ms->timer_due_ms = 0;
        if (ms->cfg.redraw)
            realmrun_redraw_disarm_timer(ms->cfg.redraw);
    }
}

void realmrun_map_scroll_init(realmrun_map_scroll *ms,
                              const realmrun_map_scroll_config *cfg,
                              uint32_t now_ms)
{
    if (!ms)
        return;
    memset(ms, 0, sizeof(*ms));
    if (cfg)
        ms->cfg = *cfg;
    else
        realmrun_map_scroll_config_defaults(&ms->cfg);
    normalize_cfg(&ms->cfg);

    ms->focused = 1;
    ms->hidden = 0;
    ms->origin_ms = now_ms;
    ms->scroll_origin_ms = now_ms;
    ms->last_now_ms = now_ms;
    ms->elapsed_ms = 0;
    ms->scroll_origin_elapsed_ms = 0;
    ms->edge_origin_elapsed_ms = 0;
    ms->last_clock_elapsed_ms = 0;
    ms->last_slot = 0;
    ms->last_water_slot = 0;
    ms->last_sprite_slot = 0;
    ms->last_scroll_slot = 0;
    ms->last_edge_slot = 0;
    ms->last_clock_ms = now_ms;

    ms->has_upper_bounds = (ms->cfg.map != NULL ||
                            ms->cfg.map_w_px > 0 || ms->cfg.map_h_px > 0 ||
                            ms->cfg.map_w_tiles > 0 || ms->cfg.map_h_tiles > 0);

    sync_from_view(ms);
    clamp_scroll(ms);
    update_timer(ms);
}

void realmrun_map_scroll_set_bounds(realmrun_map_scroll *ms,
                                    long map_w_px, long map_h_px,
                                    int view_w_px, int view_h_px)
{
    if (!ms)
        return;
    ms->cfg.map_w_px = map_w_px;
    ms->cfg.map_h_px = map_h_px;
    ms->cfg.map_w_tiles = 0;
    ms->cfg.map_h_tiles = 0;
    if (view_w_px > 0) {
        ms->cfg.view_w_px = view_w_px;
        if (ms->cfg.view)
            ms->cfg.view->view_w = view_w_px;
    }
    if (view_h_px > 0) {
        ms->cfg.view_h_px = view_h_px;
        if (ms->cfg.view)
            ms->cfg.view->view_h = view_h_px;
    }
    ms->has_upper_bounds = (ms->cfg.map != NULL ||
                            map_w_px > 0 || map_h_px > 0);
    sync_from_view(ms);
    clamp_scroll(ms);
}

void realmrun_map_scroll_set_pos(realmrun_map_scroll *ms, long scroll_x, long scroll_y)
{
    if (!ms)
        return;
    ms->scroll_x = scroll_x;
    ms->scroll_y = scroll_y;
    if (ms->cfg.view) {
        ms->cfg.view->scroll_x = scroll_x;
        ms->cfg.view->scroll_y = scroll_y;
    }
    clamp_scroll(ms);
}

int realmrun_map_scroll_ramp_px(const realmrun_map_scroll_config *cfg, unsigned k)
{
    if (k == 0u)
        return 0;
    int init_px = (cfg && cfg->ramp_init_px > 0) ? cfg->ramp_init_px : REALMRUN_MAP_RAMP_INIT_PX_DEFAULT;
    int step_px = (cfg && cfg->ramp_step_px > 0) ? cfg->ramp_step_px : REALMRUN_MAP_RAMP_STEP_PX_DEFAULT;
    int max_px  = (cfg && cfg->ramp_max_px > 0)  ? cfg->ramp_max_px  : REALMRUN_MAP_RAMP_MAX_PX_DEFAULT;

    long d = (long)init_px + (long)step_px * (long)(k - 1u);
    if (d > (long)max_px)
        d = (long)max_px;
    return (int)d;
}

unsigned realmrun_map_scroll_edge_test(const realmrun_map_scroll_config *cfg,
                                       int x, int y,
                                       int *out_dx, int *out_dy)
{
    int sw = (cfg && cfg->screen_w > 0) ? cfg->screen_w : REALMRUN_MAP_SCREEN_W_DEFAULT;
    int sh = (cfg && cfg->screen_h > 0) ? cfg->screen_h : REALMRUN_MAP_SCREEN_H_DEFAULT;
    int left_px   = (cfg && cfg->edge_left_px > 0)   ? cfg->edge_left_px   : REALMRUN_MAP_EDGE_LEFT_PX_DEFAULT;
    int top_px    = (cfg && cfg->edge_top_px > 0)    ? cfg->edge_top_px    : REALMRUN_MAP_EDGE_TOP_PX_DEFAULT;
    int right_px  = (cfg && cfg->edge_right_px > 0)  ? cfg->edge_right_px  : REALMRUN_MAP_EDGE_RIGHT_PX_DEFAULT;
    int bottom_px = (cfg && cfg->edge_bottom_px > 0) ? cfg->edge_bottom_px : REALMRUN_MAP_EDGE_BOTTOM_PX_DEFAULT;

    int dx = 0;
    int dy = 0;
    unsigned band = REALMRUN_EDGE_NONE;

    if (x >= 0 && x < sw && y >= 0 && y < sh) {
        if (x < left_px) {
            band |= REALMRUN_EDGE_LEFT;
            dx = -1;
        } else if (x >= sw - right_px) {
            band |= REALMRUN_EDGE_RIGHT;
            dx = 1;
        }

        if (y < top_px) {
            band |= REALMRUN_EDGE_TOP;
            dy = -1;
        } else if (y >= sh - bottom_px) {
            band |= REALMRUN_EDGE_BOTTOM;
            dy = 1;
        }
    }

    if (out_dx) *out_dx = dx;
    if (out_dy) *out_dy = dy;
    return band;
}

void realmrun_map_scroll_key_event(realmrun_map_scroll *ms,
                                   realmrun_scroll_dir dir,
                                   int is_repeat,
                                   uint32_t now_ms)
{
    if (!ms)
        return;
    advance_time(ms, now_ms);
    if (ms->hidden)
        return;
    if (is_repeat && !ms->cfg.key_repeat_event_driven)
        return;

    catch_up_suppressed_anims(ms);

    int was_scrolling = is_scrolling_active(ms);
    int key_was_pending = (ms->pending_key_tiles_x != 0 || ms->pending_key_tiles_y != 0);
    if (!was_scrolling)
        catch_up_idle_slots(ms, now_ms);
    else if (!key_was_pending)
        anchor_key_scroll_slot(ms);

    int step = ms->cfg.key_step_tiles;
    switch (dir) {
    case REALMRUN_SCROLL_DIR_LEFT:
        ms->pending_key_tiles_x -= step;
        break;
    case REALMRUN_SCROLL_DIR_RIGHT:
        ms->pending_key_tiles_x += step;
        break;
    case REALMRUN_SCROLL_DIR_UP:
        ms->pending_key_tiles_y -= step;
        break;
    case REALMRUN_SCROLL_DIR_DOWN:
        ms->pending_key_tiles_y += step;
        break;
    default:
        break;
    }

    update_timer(ms);
}

void realmrun_map_scroll_key_tap(realmrun_map_scroll *ms,
                                 realmrun_scroll_dir dir,
                                 uint32_t now_ms)
{
    realmrun_map_scroll_key_event(ms, dir, 0, now_ms);
}

void realmrun_map_scroll_key_repeat(realmrun_map_scroll *ms,
                                    realmrun_scroll_dir dir,
                                    uint32_t now_ms)
{
    realmrun_map_scroll_key_event(ms, dir, 1, now_ms);
}

void realmrun_map_scroll_pointer_move(realmrun_map_scroll *ms,
                                      int x, int y,
                                      uint32_t now_ms)
{
    if (!ms)
        return;
    advance_time(ms, now_ms);
    catch_up_suppressed_anims(ms);
    ms->pointer_x = x;
    ms->pointer_y = y;
    ms->pointer_inside = 1;

    if (!ms->focused || ms->hidden) {
        ms->edge_band = REALMRUN_EDGE_NONE;
        ms->edge_dx = 0;
        ms->edge_dy = 0;
        ms->ramp_step = 0;
        update_timer(ms);
        return;
    }

    int dx = 0, dy = 0;
    unsigned band = realmrun_map_scroll_edge_test(&ms->cfg, x, y, &dx, &dy);
    if (band != ms->edge_band) {
        int was_scrolling = is_scrolling_active(ms);
        if (!was_scrolling && band != REALMRUN_EDGE_NONE)
            catch_up_idle_slots(ms, now_ms);
        /* Leaving an edge band or switching bands resets the ramp to k = 0
         * and re-anchors the edge-scroll slot baseline to now_ms. */
        ms->ramp_step = 0;
        ms->edge_band = band;
        ms->edge_dx = dx;
        ms->edge_dy = dy;
        if (band != REALMRUN_EDGE_NONE)
            anchor_edge_scroll_slot(ms);
    }

    update_timer(ms);
}

void realmrun_map_scroll_pointer_leave(realmrun_map_scroll *ms, uint32_t now_ms)
{
    if (!ms)
        return;
    advance_time(ms, now_ms);
    catch_up_suppressed_anims(ms);
    ms->pointer_inside = 0;
    ms->edge_band = REALMRUN_EDGE_NONE;
    ms->edge_dx = 0;
    ms->edge_dy = 0;
    ms->ramp_step = 0;
    update_timer(ms);
}

void realmrun_map_scroll_cancel(realmrun_map_scroll *ms, uint32_t now_ms)
{
    if (!ms)
        return;
    advance_time(ms, now_ms);
    catch_up_suppressed_anims(ms);
    sync_from_view(ms);
    clamp_scroll(ms);
    ms->pending_key_tiles_x = 0;
    ms->pending_key_tiles_y = 0;
    ms->edge_band = REALMRUN_EDGE_NONE;
    ms->edge_dx = 0;
    ms->edge_dy = 0;
    ms->ramp_step = 0;
    anchor_edge_scroll_slot(ms);
    update_timer(ms);
}

void realmrun_map_scroll_set_focused(realmrun_map_scroll *ms,
                                     int focused,
                                     uint32_t now_ms)
{
    if (!ms)
        return;
    advance_time(ms, now_ms);
    catch_up_suppressed_anims(ms);
    ms->focused = focused ? 1 : 0;
    if (!ms->focused) {
        ms->edge_band = REALMRUN_EDGE_NONE;
        ms->edge_dx = 0;
        ms->edge_dy = 0;
        ms->ramp_step = 0;
    }
    update_timer(ms);
}

void realmrun_map_scroll_set_hidden(realmrun_map_scroll *ms,
                                    int hidden,
                                    uint32_t now_ms)
{
    if (!ms)
        return;
    advance_time(ms, now_ms);
    catch_up_suppressed_anims(ms);
    int was_hidden = ms->hidden;
    ms->hidden = hidden ? 1 : 0;
    if (ms->hidden) {
        ms->edge_band = REALMRUN_EDGE_NONE;
        ms->edge_dx = 0;
        ms->edge_dy = 0;
        ms->ramp_step = 0;
        ms->pending_key_tiles_x = 0;
        ms->pending_key_tiles_y = 0;
    } else if (was_hidden) {
        uint64_t floor_slot = ms->elapsed_ms / (uint64_t)ms->cfg.base_timer_ms;
        if (floor_slot > ms->last_water_slot)
            ms->last_water_slot = floor_slot;
        if (floor_slot > ms->last_sprite_slot)
            ms->last_sprite_slot = floor_slot;
        if (floor_slot > ms->last_slot)
            ms->last_slot = floor_slot;
        anchor_edge_scroll_slot(ms);
        ms->last_clock_ms = ms->last_now_ms;
        ms->last_clock_elapsed_ms = ms->elapsed_ms;
    }
    if (ms->cfg.redraw)
        realmrun_redraw_set_hidden(ms->cfg.redraw, ms->hidden);
    update_timer(ms);
}

void realmrun_map_scroll_set_animations_visible(realmrun_map_scroll *ms,
                                                int water_visible,
                                                int sprite_visible,
                                                uint32_t now_ms)
{
    if (!ms)
        return;
    advance_time(ms, now_ms);
    catch_up_suppressed_anims(ms);

    uint64_t floor_slot = ms->elapsed_ms / (uint64_t)ms->cfg.base_timer_ms;
    int w_vis = water_visible ? 1 : 0;
    int s_vis = sprite_visible ? 1 : 0;
    int scrolling = is_scrolling_active(ms);

    if (!ms->water_anim_visible || !w_vis) {
        if (floor_slot > ms->last_water_slot)
            ms->last_water_slot = floor_slot;
    } else if (floor_slot > ms->last_water_slot) {
        uint64_t next_w = ((ms->last_water_slot / ms->cfg.water_mult) + 1u) * ms->cfg.water_mult;
        uint64_t limit_w = (next_w <= floor_slot) ? (next_w - 1u) : floor_slot;
        if (limit_w > ms->last_water_slot)
            ms->last_water_slot = limit_w;
    }

    if (!ms->sprite_anim_visible || !s_vis ||
        (scrolling && !ms->cfg.sprite_anim_during_scroll)) {
        if (floor_slot > ms->last_sprite_slot)
            ms->last_sprite_slot = floor_slot;
    } else if (floor_slot > ms->last_sprite_slot) {
        uint64_t next_s = ((ms->last_sprite_slot / ms->cfg.sprite_mult) + 1u) * ms->cfg.sprite_mult;
        uint64_t limit_s = (next_s <= floor_slot) ? (next_s - 1u) : floor_slot;
        if (limit_s > ms->last_sprite_slot)
            ms->last_sprite_slot = limit_s;
    }

    ms->water_anim_visible = w_vis;
    ms->sprite_anim_visible = s_vis;
    sync_last_slot(ms, floor_slot);
    update_timer(ms);
}

void realmrun_map_scroll_set_clock_visible(realmrun_map_scroll *ms,
                                           int clock_visible,
                                           uint32_t now_ms)
{
    if (!ms)
        return;
    advance_time(ms, now_ms);
    catch_up_suppressed_anims(ms);
    if (!ms->clock_visible && clock_visible) {
        ms->last_clock_ms = ms->last_now_ms;
        ms->last_clock_elapsed_ms = ms->elapsed_ms;
    }
    ms->clock_visible = clock_visible ? 1 : 0;
    update_timer(ms);
}

int realmrun_map_scroll_tick(realmrun_map_scroll *ms,
                             uint32_t now_ms,
                             realmrun_map_scroll_tick_result *out)
{
    realmrun_map_scroll_tick_result res;
    memset(&res, 0, sizeof(res));
    if (!ms) {
        if (out) *out = res;
        return 0;
    }

    advance_time(ms, now_ms);
    sync_from_view(ms);
    clamp_scroll(ms);

    if (ms->hidden) {
        uint64_t floor_slot = ms->elapsed_ms / (uint64_t)ms->cfg.base_timer_ms;
        if (floor_slot > ms->last_water_slot)
            ms->last_water_slot = floor_slot;
        if (floor_slot > ms->last_sprite_slot)
            ms->last_sprite_slot = floor_slot;
        if (floor_slot > ms->last_slot)
            ms->last_slot = floor_slot;
        anchor_edge_scroll_slot(ms);
        ms->last_clock_ms = ms->last_now_ms;
        ms->last_clock_elapsed_ms = ms->elapsed_ms;
        res.water_phase = ms->water_phase;
        res.sprite_phase = ms->sprite_phase;
        update_timer(ms);
        if (out)
            *out = res;
        return 0;
    }

    uint64_t target_slot = ms->elapsed_ms / (uint64_t)ms->cfg.base_timer_ms;

    uint64_t target_key_slot = target_slot;
    uint64_t target_edge_slot = target_slot;
    if (!ms->cfg.shared_base_timer) {
        uint64_t key_elapsed = ms->elapsed_ms - ms->scroll_origin_elapsed_ms;
        target_key_slot = key_elapsed / (uint64_t)ms->cfg.base_timer_ms;
        uint64_t edge_elapsed = ms->elapsed_ms - ms->edge_origin_elapsed_ms;
        target_edge_slot = edge_elapsed / (uint64_t)ms->cfg.base_timer_ms;
    }

    int scroll_was_active = is_scrolling_active(ms);

    /* 1. Coalesced arrow-key scroll + edge-scroll ramp on due 100 ms slot(s). */
    if (target_key_slot > ms->last_scroll_slot) {
        if (ms->pending_key_tiles_x != 0 || ms->pending_key_tiles_y != 0) {
            int tpx = effective_tile_px(ms);
            res.key_dx_px = ms->pending_key_tiles_x * tpx;
            res.key_dy_px = ms->pending_key_tiles_y * tpx;
            ms->pending_key_tiles_x = 0;
            ms->pending_key_tiles_y = 0;
        }
        ms->last_scroll_slot = target_key_slot;
    }

    if (target_edge_slot > ms->last_edge_slot) {
        if (ms->focused && !ms->hidden && ms->edge_band != REALMRUN_EDGE_NONE) {
            uint64_t edge_slots = target_edge_slot - ms->last_edge_slot;
            /* Bound per-call catch-up to at most 64 steps in case of OS stall. */
            uint64_t steps = edge_slots > 64u ? 64u : edge_slots;
            for (uint64_t s = 0; s < steps; s++) {
                ms->ramp_step++;
                int d = realmrun_map_scroll_ramp_px(&ms->cfg, ms->ramp_step);
                res.edge_dx_px += ms->edge_dx * d;
                res.edge_dy_px += ms->edge_dy * d;
                res.ramp_step = ms->ramp_step;
            }
        }
        ms->last_edge_slot = target_edge_slot;
    }

    int req_dx = res.key_dx_px + res.edge_dx_px;
    int req_dy = res.key_dy_px + res.edge_dy_px;
    if (req_dx != 0 || req_dy != 0) {
        long old_x = ms->scroll_x;
        long old_y = ms->scroll_y;
        ms->scroll_x += req_dx;
        ms->scroll_y += req_dy;
        clamp_scroll(ms);
        res.dx_px = (int)(ms->scroll_x - old_x);
        res.dy_px = (int)(ms->scroll_y - old_y);
        if (res.dx_px != 0 || res.dy_px != 0) {
            res.scrolled = 1;
            if (ms->cfg.view)
                ms->cfg.view->dirty = 1;
        }
    }

    /* 2. Animation multiples on the shared 100 ms base grid. */
    if (ms->water_anim_visible) {
        if (target_slot > ms->last_water_slot) {
            uint64_t w_prev = ms->last_water_slot / ms->cfg.water_mult;
            uint64_t w_curr = target_slot / ms->cfg.water_mult;
            if (w_curr > w_prev) {
                res.water_steps = (unsigned)(w_curr - w_prev);
                ms->water_phase = (ms->water_phase + res.water_steps) % ms->cfg.water_phases;
            }
            ms->last_water_slot = target_slot;
        }
    } else if (target_slot > ms->last_water_slot) {
        ms->last_water_slot = target_slot;
    }

    if (ms->sprite_anim_visible &&
        (ms->cfg.sprite_anim_during_scroll || !scroll_was_active)) {
        if (target_slot > ms->last_sprite_slot) {
            uint64_t s_prev = ms->last_sprite_slot / ms->cfg.sprite_mult;
            uint64_t s_curr = target_slot / ms->cfg.sprite_mult;
            if (s_curr > s_prev) {
                res.sprite_steps = (unsigned)(s_curr - s_prev);
                ms->sprite_phase = (ms->sprite_phase + res.sprite_steps) % ms->cfg.sprite_phases;
            }
            ms->last_sprite_slot = target_slot;
        }
    } else if (target_slot > ms->last_sprite_slot) {
        ms->last_sprite_slot = target_slot;
    }

    ms->last_slot = target_slot;

    /* 3. Per-minute top-bar clock (60 000 ms). */
    if (ms->clock_visible) {
        uint64_t prev_c = ms->last_clock_elapsed_ms / (uint64_t)ms->cfg.clock_period_ms;
        uint64_t curr_c = ms->elapsed_ms / (uint64_t)ms->cfg.clock_period_ms;
        if (curr_c > prev_c) {
            res.clock_steps = (unsigned)(curr_c - prev_c);
            ms->clock_minutes += res.clock_steps;
        }
        ms->last_clock_ms = ms->last_now_ms;
        ms->last_clock_elapsed_ms = ms->elapsed_ms;
    }

    res.water_phase = ms->water_phase;
    res.sprite_phase = ms->sprite_phase;
    res.changed = (res.scrolled || res.water_steps > 0u ||
                   res.sprite_steps > 0u || res.clock_steps > 0u) ? 1 : 0;

    if (res.changed && ms->cfg.redraw)
        realmrun_redraw_mark_all(ms->cfg.redraw);

    update_timer(ms);

    if (out)
        *out = res;
    return res.changed;
}

int realmrun_map_scroll_timer_armed(const realmrun_map_scroll *ms,
                                    uint32_t *out_due_ms)
{
    if (!ms || !ms->timer_armed || ms->hidden)
        return 0;
    if (out_due_ms)
        *out_due_ms = ms->timer_due_ms;
    return 1;
}

int32_t realmrun_map_scroll_wait_timeout_ms(const realmrun_map_scroll *ms,
                                            uint32_t now_ms)
{
    if (!ms || !ms->timer_armed || ms->hidden)
        return -1;
    int32_t diff = (int32_t)(ms->timer_due_ms - now_ms);
    return diff > 0 ? diff : 0;
}

void realmrun_map_scroll_minimap_box(const realmrun_map_scroll *ms,
                                     int *out_x, int *out_y,
                                     int *out_w, int *out_h)
{
    if (!ms) {
        if (out_x) *out_x = 0;
        if (out_y) *out_y = 0;
        if (out_w) *out_w = REALMRUN_MAP_MINIMAP_BOX_W_DEFAULT;
        if (out_h) *out_h = REALMRUN_MAP_MINIMAP_BOX_H_DEFAULT;
        return;
    }
    long tpx = (long)effective_tile_px(ms);
    if (tpx < 1)
        tpx = REALMRUN_MAP_TILE_PX_DEFAULT;

    long num = (long)ms->cfg.minimap_scale_num;
    long den = (long)ms->cfg.minimap_scale_den;
    if (den < 1)
        den = REALMRUN_MAP_MINIMAP_SCALE_DEN_DEFAULT;

    /* S-M2-01: moves by round(tiles * 25 / 32) minimap pixels (0.78125 px/tile). */
    long tiles_x = ms->scroll_x / tpx;
    long tiles_y = ms->scroll_y / tpx;
    int mx = (int)((tiles_x * num + den / 2) / den);
    int my = (int)((tiles_y * num + den / 2) / den);

    if (out_x) *out_x = mx;
    if (out_y) *out_y = my;
    if (out_w) *out_w = ms->cfg.minimap_box_w;
    if (out_h) *out_h = ms->cfg.minimap_box_h;
}
