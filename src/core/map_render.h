/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_MAP_RENDER_H
#define REALMRUN_MAP_RENDER_H

#include <stddef.h>
#include <stdint.h>

#include "bmp.h"
#include "pcx.h"      /* realmrun_pcx sprite sheets */
#include "redraw.h"   /* realmrun_rect */
#include "scenario.h" /* realmrun_map, realmrun_placement_table, realmrun_area_table */

struct realmrun_city_table;
struct realmrun_ruin_search_state;

/* Scenario map viewport renderer (docs/FORMATS.md §"Scenario map DAT spec
 * (S-M4-01)" incl. §"Cell and table semantics (S-M4-01c)", T-M4-03).
 *
 * Pure C11, no SDL: it renders a scrollable/zoomable viewport of the tile grid
 * into a caller-owned **8-bit indexed** framebuffer (the game's native 640x480x8
 * surface, D-008/D-019). The SDL glue that converts the indexed buffer to a
 * texture lives in the platform/tools layer; this module never touches a
 * display and allocates nothing per frame.
 *
 * Only the cell bytes the spec PROVES are interpreted: +1 terrain class (tint
 * via TERRCOL ramps), +0 graphic (fine shade variation), +2 area index
 * (optional shading), +3 structure type (city/ruin/site markers), +9 road
 * nibble (overlay). Every table index is bounded before dereference; the
 * remaining cell bytes stay untouched. The class->TERRCOL-slot mapping itself is
 * still (?) in the spec, so the tint is a best-effort heuristic (class used
 * directly as a bounded slot index), documented as such, never asserted.
 *
 * Palette model: the framebuffer is index-only. TERRCOL entries and STRAT_L/S
 * minimap pixels are both indices into the game's single 256-colour palette, so
 * they compose in one indexed buffer with no remap. Choosing the RGB palette for
 * display/PPM output is the caller's job (e.g. the STRAT_L embedded palette). */

/* ------------------------------------------------------------------ */
/* MAP.DAT cell byte offsets (S-M4-01 / S-M4-01c). The other bytes      */
/* (+4..+8) stay opaque (?) and are never read here.                    */
/* ------------------------------------------------------------------ */
#define REALMRUN_CELL_GRAPHIC   0 /* Tile graphic. In 1998 MAP.DAT with TERRAIN.DAT (from_terrain = 1),
                                     +0..+1 pack a little-endian u16: (slot & 0x1Fu) | ((subtile & 0x1Fu) << 5).
                                     Read slot via cell[0] & 0x1Fu. */
#define REALMRUN_CELL_CLASS     1 /* Terrain class at +1 in synthetic fixtures without TERRAIN.DAT. */
#define REALMRUN_CELL_AREA      2 /* area index into AREA.DAT (256-record form) */
#define REALMRUN_CELL_STRUCTURE 3 /* 2=ruin 3=city 4=site (+64 = rare variant) */
#define REALMRUN_CELL_ROAD      9 /* road / path nibble (0..15) */

/* Structure codes carried in cell +3 (low 6 bits; the +64 high bit marks a rare
 * variant, masked off before comparison). */
#define REALMRUN_STRUCT_RUIN 2
#define REALMRUN_STRUCT_CITY 3
#define REALMRUN_STRUCT_SITE 4

/* ------------------------------------------------------------------ */
/* TERRCOL.DAT - terrain colour ramps (S-M4-01c)                        */
/* u16 LE: 8-byte header + 23 x 84-byte records + 2-byte trailer.       */
/* The leading 7 u16 of a populated record are palette indices (<=255). */
/* ------------------------------------------------------------------ */
#define REALMRUN_TERRCOL_HEADER  8
#define REALMRUN_TERRCOL_RECORDS 23
#define REALMRUN_TERRCOL_STRIDE  84 /* 42 u16 */
#define REALMRUN_TERRCOL_RAMP    7  /* leading palette indices per record */

typedef struct {
    const uint8_t *data; /* borrowed, REALMRUN_TERRCOL_SIZE bytes */
    int populated;       /* records (0..23) whose 7-entry ramp is not all zero */
} realmrun_terrcol;

/* Validates the fixed 1942-byte size and borrows the buffer, counting populated
 * records. Short -> REALMRUN_E_TRUNCATED, any other size -> REALMRUN_E_INVALID. */
realmrun_err realmrun_terrcol_parse(const uint8_t *data, size_t len, realmrun_terrcol *out);

/* Palette index at ramp position `shade` (0..6) of record `slot` (0..22), or -1
 * if slot/shade out of range, the record is unpopulated, or the stored u16
 * exceeds 255 (not a valid palette index). Decoded with explicit LE shifts. */
int realmrun_terrcol_ramp(const realmrun_terrcol *t, unsigned slot, unsigned shade);

/* ------------------------------------------------------------------ */
/* Optional VFS-loaded PCX sprite sheets for 48x48 tile rendering.      */
/* ------------------------------------------------------------------ */
typedef struct {
    realmrun_pcx terrain[REALMRUN_TERRCOL_RECORDS];
    uint8_t      terrain_lut[REALMRUN_TERRCOL_RECORDS][256];
    int          have_terrain[REALMRUN_TERRCOL_RECORDS];

    realmrun_pcx road;
    uint8_t      road_lut[256];
    uint8_t      road_key[256]; /* 1 = transparent */
    int          have_road;

    realmrun_pcx road_p;
    uint8_t      road_p_lut[256];
    uint8_t      road_p_key[256]; /* 1 = transparent */
    int          have_road_p;

    realmrun_pcx woods;
    uint8_t      woods_lut[256];
    uint8_t      woods_key[256]; /* 1 = transparent */
    int          have_woods;

    realmrun_pcx city_styles[4];
    uint8_t      city_lut[4][256];
    uint8_t      city_key[4][256];
    int          have_city[4];

    realmrun_pcx ruin_types[8];
    uint8_t      ruin_lut[8][256];
    uint8_t      ruin_key[8][256];
    int          have_ruin[8];

    realmrun_pcx site_types[8];
    uint8_t      site_lut[8][256];
    uint8_t      site_key[8][256];
    int          have_site[8];

    int          any_loaded;
} realmrun_map_sprites;

/* ------------------------------------------------------------------ */
/* Scene: borrowed, already-parsed inputs the renderer draws from.      */
/* Only `map` is required; every other pointer may be NULL.             */
/* ------------------------------------------------------------------ */
typedef struct {
    const realmrun_map *map;                /* required: the tile grid */
    const realmrun_terrcol *terrcol;        /* NULL -> fallback fill colour */
    const realmrun_placement_table *cities; /* NULL -> no city markers */
    const realmrun_placement_table *ruins;
    const realmrun_placement_table *sites;
    const realmrun_area_table *areas;       /* NULL -> no area shading */
    const realmrun_map_sprites *sprites;    /* NULL -> TERRCOL square fallback */
    const struct realmrun_city_table *live_cities; /* NULL -> use CITY.DAT raw */
    const struct realmrun_ruin_search_state *ruin_search; /* NULL -> all unexplored */
    const uint8_t *site_razed; /* In-range nonzero flags draw razed (48,0). */
    size_t site_razed_count;
    int use_slot0; /* Nonzero: MAP.DAT packs terrain slot in cell[0] & 0x1F (TERRAIN.DAT present). */
} realmrun_map_scene;

/* ------------------------------------------------------------------ */
/* Viewport state (scroll + zoom + dirty tracking).                     */
/* ------------------------------------------------------------------ */
typedef struct {
    int view_w, view_h;      /* viewport size in framebuffer pixels (>0) */
    unsigned tile_px;        /* zoom: pixels per tile edge (>=1) */
    long scroll_x, scroll_y; /* top-left in map-pixel space, clamped */

    /* Palette indices for the overlays; all caller-configurable. */
    uint8_t bg_color;       /* viewport area outside the map */
    uint8_t fallback_color; /* tile whose class has no TERRCOL ramp */
    uint8_t road_color;     /* +9 road overlay */
    uint8_t ruin_color;     /* +3 == 2 / RUIN.DAT markers */
    uint8_t city_color;     /* +3 == 3 / CITY.DAT markers */
    uint8_t site_color;     /* +3 == 4 / SITE.DAT markers */

    int shade_areas; /* 1 = pick the ramp shade by +2 area instead of +0 graphic */

    uint8_t anim_tick; /* 0..3 frame counter for water/magic/city banner animation */

    int dirty; /* a scroll/zoom change is pending a redraw */
} realmrun_map_view;

/* Initialises a viewport of `view_w` x `view_h` framebuffer pixels at zoom
 * `tile_px` (clamped to >=1), scroll (0,0), sensible default overlay colours and
 * dirty = 1 (the first frame always needs drawing). */
void realmrun_map_view_init(realmrun_map_view *v, int view_w, int view_h, unsigned tile_px);

/* Terrain-class fill colour for in-map tile (x,y): the TERRCOL ramp entry for
 * the tile's class (+1), shade chosen by +2 when `shade_areas` else +0, bounded
 * to a populated slot < 23 and a palette index <= 255; otherwise
 * `fallback_color`. Padding / out-of-range tiles return `bg_color`. Pure, used
 * by both the tile render and the minimap synthesis. */
uint8_t realmrun_map_tile_color(const realmrun_map_scene *scene, const realmrun_map_view *v,
                                unsigned x, unsigned y);

/* Clamp the scroll so the viewport stays within the in-map pixel extent
 * (W*tile_px x H*tile_px); the padding columns [W,row_stride) are never shown.
 * A map smaller than the viewport pins scroll to 0. Called by the mutators;
 * exposed for callers that set scroll fields directly. */
void realmrun_map_view_clamp(realmrun_map_view *v, const realmrun_map *map);

/* Scroll by (dx,dy) framebuffer pixels (clamped). Returns 1 if the scroll
 * actually changed (and marks the view dirty), 0 if it was already at that edge
 * (no redraw needed). */
int realmrun_map_view_scroll_by(realmrun_map_view *v, const realmrun_map *map, int dx, int dy);

/* Set the zoom to `tile_px` (clamped to >=1), keeping the viewport centre over
 * the same tile. Returns 1 if the zoom changed (marks dirty), else 0. */
int realmrun_map_view_set_zoom(realmrun_map_view *v, const realmrun_map *map, unsigned tile_px);

/* Centre the viewport on tile (tx,ty) (clamped). Returns 1 if scroll changed
 * (marks dirty), else 0. Used by minimap click-to-jump. */
int realmrun_map_view_center_on_tile(realmrun_map_view *v, const realmrun_map *map,
                                     unsigned tx, unsigned ty);

/* 1 if a redraw is pending; fills `out` (if non-NULL) with the viewport rect in
 * framebuffer coords (dst_x,dst_y,view_w,view_h). The region is the whole
 * viewport: a scroll/zoom repaints all of it (one present per input, D-016/
 * D-019 budget) rather than blitting a scrolled band. */
int realmrun_map_view_dirty(const realmrun_map_view *v, int dst_x, int dst_y, realmrun_rect *out);

/* Renders the map viewport into `fb` (fb_w x fb_h, 8-bit indexed, row pitch
 * fb_w) at framebuffer offset (dst_x,dst_y), clipped to the framebuffer. Clears
 * the view's dirty flag. No allocation. */
void realmrun_map_render(realmrun_map_view *v, const realmrun_map_scene *scene,
                         uint8_t *fb, int fb_w, int fb_h, int dst_x, int dst_y);

/* Further restricts drawing to the supplied rectangle in framebuffer coordinates. */
int realmrun_map_render_anim_bounds(const realmrun_map_view *v, const realmrun_map_scene *scene,
                                    realmrun_rect *out_rects, int max_rects);

void realmrun_map_render_clipped(realmrun_map_view *v, const realmrun_map_scene *scene,
                                 uint8_t *fb, int fb_w, int fb_h, int dst_x, int dst_y,
                                 int clip_x, int clip_y, int clip_w, int clip_h);

/* ------------------------------------------------------------------ */
/* Minimap: STRAT_L/S blit or terrain-class synthesis + viewport rect.  */
/* ------------------------------------------------------------------ */
typedef struct {
    int dst_x, dst_y;      /* top-left of the minimap in the framebuffer */
    int dst_w, dst_h;      /* minimap size in framebuffer pixels (>0) */
    uint8_t border_color;  /* the current-viewport rectangle outline */
    int draw_viewport_rect; /* 1 = outline the visible map region */
} realmrun_minimap_cfg;

/* Draws the minimap into `fb`. When `strat` is non-NULL its indices are nearest-
 * scaled into the dst rect (they share the framebuffer palette); when NULL the
 * minimap is synthesised from terrain class via realmrun_map_tile_color. If
 * cfg->draw_viewport_rect, the currently visible map region is outlined in
 * border_color. Clipped to the framebuffer; no allocation. */
void realmrun_map_render_minimap(const realmrun_map_view *v, const realmrun_map_scene *scene,
                                 const realmrun_bmp *strat, const realmrun_minimap_cfg *cfg,
                                 uint8_t *fb, int fb_w, int fb_h);

/* Maps a framebuffer point (px,py) inside the minimap dst rect to a tile coord.
 * Returns 1 and fills *tx,*ty on a hit, 0 if the point is outside the rect. */
int realmrun_map_minimap_pick(const realmrun_minimap_cfg *cfg, const realmrun_map *map,
                              int px, int py, unsigned *tx, unsigned *ty);

#endif
