/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "map_render.h"

#include <string.h>

#include "city.h"
#include "ruin_search.h"

/* ---------------------------------------------------------------- */
/* Little-endian u16 decode (ARM64-safe explicit shifts).            */
/* ---------------------------------------------------------------- */
static uint16_t rd_u16le(const uint8_t *p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

/* ---------------------------------------------------------------- */
/* TERRCOL.DAT                                                       */
/* ---------------------------------------------------------------- */
static int terrcol_record_populated(const uint8_t *rec)
{
    for (unsigned s = 0; s < REALMRUN_TERRCOL_RAMP; s++)
        if (rd_u16le(rec + s * 2u) != 0)
            return 1;
    return 0;
}

realmrun_err realmrun_terrcol_parse(const uint8_t *data, size_t len, realmrun_terrcol *out)
{
    if (!data || !out) return REALMRUN_E_INVALID;
    if (len < REALMRUN_TERRCOL_SIZE) return REALMRUN_E_TRUNCATED;
    if (len != REALMRUN_TERRCOL_SIZE) return REALMRUN_E_INVALID;

    out->data = data;
    out->populated = 0;
    for (unsigned r = 0; r < REALMRUN_TERRCOL_RECORDS; r++) {
        const uint8_t *rec = data + REALMRUN_TERRCOL_HEADER + (size_t)r * REALMRUN_TERRCOL_STRIDE;
        if (terrcol_record_populated(rec)) out->populated++;
    }
    return REALMRUN_OK;
}

int realmrun_terrcol_ramp(const realmrun_terrcol *t, unsigned slot, unsigned shade)
{
    if (!t || !t->data) return -1;
    if (slot >= REALMRUN_TERRCOL_RECORDS || shade >= REALMRUN_TERRCOL_RAMP) return -1;
    const uint8_t *rec = t->data + REALMRUN_TERRCOL_HEADER + (size_t)slot * REALMRUN_TERRCOL_STRIDE;
    if (!terrcol_record_populated(rec)) return -1;
    uint16_t v = rd_u16le(rec + (size_t)shade * 2u);
    if (v > 255) return -1; /* a palette index, not an RGB triple (S-M4-01c) */
    return (int)v;
}

/* ---------------------------------------------------------------- */
/* Viewport state                                                    */
/* ---------------------------------------------------------------- */
void realmrun_map_view_init(realmrun_map_view *v, int view_w, int view_h, unsigned tile_px)
{
    if (!v) return;
    memset(v, 0, sizeof(*v));
    v->view_w = view_w > 0 ? view_w : 1;
    v->view_h = view_h > 0 ? view_h : 1;
    v->tile_px = tile_px >= 1u ? tile_px : 1u;
    v->scroll_x = 0;
    v->scroll_y = 0;
    /* Default overlay colours: distinct low palette indices so the render is
     * legible even against a synthetic identity palette in tests. */
    v->bg_color = 0;
    v->fallback_color = 1;
    v->road_color = 2;
    v->ruin_color = 3;
    v->city_color = 4;
    v->site_color = 5;
    v->shade_areas = 0;
    v->dirty = 1;
}

/* In-map pixel extent (ignores padding columns [W,row_stride)). */
static long map_px_w(const realmrun_map *map, unsigned tile_px)
{
    return map ? (long)map->width * (long)tile_px : 0;
}
static long map_px_h(const realmrun_map *map, unsigned tile_px)
{
    return map ? (long)map->height * (long)tile_px : 0;
}

static long clamp_long(long v, long lo, long hi)
{
    if (hi < lo) hi = lo;
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

void realmrun_map_view_clamp(realmrun_map_view *v, const realmrun_map *map)
{
    if (!v) return;
    long maxx = map_px_w(map, v->tile_px) - v->view_w;
    long maxy = map_px_h(map, v->tile_px) - v->view_h;
    if (maxx < 0) maxx = 0;
    if (maxy < 0) maxy = 0;
    v->scroll_x = clamp_long(v->scroll_x, 0, maxx);
    v->scroll_y = clamp_long(v->scroll_y, 0, maxy);
}

int realmrun_map_view_scroll_by(realmrun_map_view *v, const realmrun_map *map, int dx, int dy)
{
    if (!v) return 0;
    long ox = v->scroll_x, oy = v->scroll_y;
    v->scroll_x += dx;
    v->scroll_y += dy;
    realmrun_map_view_clamp(v, map);
    if (v->scroll_x != ox || v->scroll_y != oy) {
        v->dirty = 1;
        return 1;
    }
    return 0;
}

int realmrun_map_view_center_on_tile(realmrun_map_view *v, const realmrun_map *map,
                                     unsigned tx, unsigned ty)
{
    if (!v) return 0;
    long ox = v->scroll_x, oy = v->scroll_y;
    long cx = (long)tx * v->tile_px + (long)v->tile_px / 2 - (long)v->view_w / 2;
    long cy = (long)ty * v->tile_px + (long)v->tile_px / 2 - (long)v->view_h / 2;
    v->scroll_x = cx;
    v->scroll_y = cy;
    realmrun_map_view_clamp(v, map);
    if (v->scroll_x != ox || v->scroll_y != oy) {
        v->dirty = 1;
        return 1;
    }
    return 0;
}

int realmrun_map_view_set_zoom(realmrun_map_view *v, const realmrun_map *map, unsigned tile_px)
{
    if (!v) return 0;
    if (tile_px < 1u) tile_px = 1u;
    if (tile_px == v->tile_px) return 0;
    /* Keep the viewport centred over the same tile across the zoom change. */
    unsigned cx = (unsigned)((v->scroll_x + (long)v->view_w / 2) / (long)v->tile_px);
    unsigned cy = (unsigned)((v->scroll_y + (long)v->view_h / 2) / (long)v->tile_px);
    v->tile_px = tile_px;
    v->scroll_x = (long)cx * v->tile_px + (long)v->tile_px / 2 - (long)v->view_w / 2;
    v->scroll_y = (long)cy * v->tile_px + (long)v->tile_px / 2 - (long)v->view_h / 2;
    realmrun_map_view_clamp(v, map);
    v->dirty = 1;
    return 1;
}

int realmrun_map_view_dirty(const realmrun_map_view *v, int dst_x, int dst_y, realmrun_rect *out)
{
    if (!v) return 0;
    if (out) {
        out->x = dst_x;
        out->y = dst_y;
        out->w = v->view_w;
        out->h = v->view_h;
    }
    return v->dirty;
}

/* ---------------------------------------------------------------- */
/* Tile colour                                                       */
/* ---------------------------------------------------------------- */
uint8_t realmrun_map_tile_color(const realmrun_map_scene *scene, const realmrun_map_view *v,
                                unsigned x, unsigned y)
{
    if (!scene || !v || !scene->map) return v ? v->bg_color : 0;
    if (!realmrun_map_in_map(scene->map, x, y)) return v->bg_color;
    const uint8_t *cell = realmrun_map_cell(scene->map, x, y);
    if (!cell) return v->bg_color;

    if (scene->terrcol) {
        unsigned slot = (scene->use_slot0 || (scene->sprites && scene->sprites->any_loaded))
                            ? (unsigned)(cell[REALMRUN_CELL_GRAPHIC] & 0x1Fu)
                            : (unsigned)cell[REALMRUN_CELL_CLASS];
        unsigned shade_src = v->shade_areas ? cell[REALMRUN_CELL_AREA]
                                            : cell[REALMRUN_CELL_GRAPHIC];
        int idx = realmrun_terrcol_ramp(scene->terrcol, slot, shade_src % REALMRUN_TERRCOL_RAMP);
        if (idx >= 0) return (uint8_t)idx;
    }
    return v->fallback_color;
}

/* ---------------------------------------------------------------- */
/* Clipped framebuffer fill                                          */
/* ---------------------------------------------------------------- */
typedef struct {
    uint8_t *fb;
    int fb_w, fb_h;
    int x0, y0, x1, y1;     /* clip box [x0,x1) x [y0,y1) already ∩ framebuffer */
    int x0_view, y0_view;   /* viewport origin in framebuffer coords (dst_x/dst_y) */
} fb_target;

static void fb_fill(const fb_target *t, long x, long y, long w, long h, uint8_t color)
{
    long xa = x, ya = y, xb = x + w, yb = y + h;
    if (xa < t->x0) xa = t->x0;
    if (ya < t->y0) ya = t->y0;
    if (xb > t->x1) xb = t->x1;
    if (yb > t->y1) yb = t->y1;
    for (long yy = ya; yy < yb; yy++) {
        uint8_t *row = t->fb + (size_t)yy * t->fb_w;
        if (xa < xb) memset(row + xa, color, (size_t)(xb - xa));
    }
}

/* Centred structure marker for a tile of edge `tpx` at viewport pixel (sx,sy). */
static void draw_structure_marker(const fb_target *t, long sx, long sy, long tpx, uint8_t color)
{
    long m = tpx / 2;
    if (m < 1) m = 1;
    long mx = sx + (tpx - m) / 2;
    long my = sy + (tpx - m) / 2;
    fb_fill(t, mx, my, m, m, color);
}

/* Road cross through the tile centre. */
static void draw_road(const fb_target *t, long sx, long sy, long tpx, uint8_t color)
{
    long thick = tpx / 4;
    if (thick < 1) thick = 1;
    long off = (tpx - thick) / 2;
    fb_fill(t, sx, sy + off, tpx, thick, color);  /* horizontal */
    fb_fill(t, sx + off, sy, thick, tpx, color);  /* vertical */
}

static uint8_t structure_color(const realmrun_map_view *v, unsigned code)
{
    switch (code & 0x3Fu) { /* mask the +64 rare-variant high bit */
    case REALMRUN_STRUCT_RUIN: return v->ruin_color;
    case REALMRUN_STRUCT_CITY: return v->city_color;
    case REALMRUN_STRUCT_SITE: return v->site_color;
    default: return 0; /* no marker */
    }
}

static int structure_has_marker(unsigned code)
{
    unsigned c = code & 0x3Fu;
    return c == REALMRUN_STRUCT_RUIN || c == REALMRUN_STRUCT_CITY || c == REALMRUN_STRUCT_SITE;
}

static void draw_placement_markers(const fb_target *t, const realmrun_map_view *v,
                                   const realmrun_placement_table *tbl, uint8_t color)
{
    if (!tbl || !tbl->records) return;
    long tpx = v->tile_px;
    for (unsigned i = 0; i < tbl->count; i++) {
        const uint8_t *rec = tbl->records + (size_t)i * tbl->stride;
        unsigned tx = rd_u16le(rec + tbl->x_off);
        unsigned ty = rd_u16le(rec + tbl->y_off);
        long sx = (long)tx * tpx - v->scroll_x;
        long sy = (long)ty * tpx - v->scroll_y;
        /* dst offset is folded into the clip box; sx/sy are viewport-local, so
         * shift by the clip origin. */
        draw_structure_marker(t, sx + t->x0_view, sy + t->y0_view, tpx, color);
    }
}

/* draw_placement_markers needs the viewport origin in framebuffer coords; extend
 * the target with it rather than threading more params. */

static void fb_blit_sprite(const fb_target *t, long dst_x, long dst_y,
                           long dst_w, long dst_h,
                           const realmrun_pcx *pcx,
                           int src_x, int src_y, int src_w, int src_h,
                           const uint8_t lut[256], const uint8_t key[256])
{
    if (!pcx || !pcx->pixels || src_w <= 0 || src_h <= 0 || dst_w <= 0 || dst_h <= 0)
        return;
    if (src_x < 0 || src_y < 0 ||
        src_x + src_w > (int)pcx->width || src_y + src_h > (int)pcx->height)
        return;

    long xa = dst_x < t->x0 ? t->x0 : dst_x;
    long ya = dst_y < t->y0 ? t->y0 : dst_y;
    long xb = (dst_x + dst_w) > t->x1 ? t->x1 : (dst_x + dst_w);
    long yb = (dst_y + dst_h) > t->y1 ? t->y1 : (dst_y + dst_h);
    if (xa >= xb || ya >= yb)
        return;

    int w = (int)pcx->width;
    if (dst_w == src_w && dst_h == src_h) {
        for (long yy = ya; yy < yb; yy++) {
            int sy = src_y + (int)(yy - dst_y);
            const uint8_t *srow = pcx->pixels + (size_t)sy * (size_t)w + src_x;
            uint8_t *drow = t->fb + (size_t)yy * (size_t)t->fb_w;
            if (!key && !lut) {
                memcpy(drow + xa, srow + (xa - dst_x), (size_t)(xb - xa));
            } else if (!key) {
                for (long xx = xa; xx < xb; xx++)
                    drow[xx] = lut[srow[xx - dst_x]];
            } else if (lut) {
                for (long xx = xa; xx < xb; xx++) {
                    uint8_t p = srow[xx - dst_x];
                    if (!key[p]) drow[xx] = lut[p];
                }
            } else {
                for (long xx = xa; xx < xb; xx++) {
                    uint8_t p = srow[xx - dst_x];
                    if (!key[p]) drow[xx] = p;
                }
            }
        }
    } else {
        int sx_stack[1024];
        int use_tab = xb - xa <= 1024;
        if (use_tab) {
            for (long xx = xa; xx < xb; xx++)
                sx_stack[xx - xa] = (int)((xx - dst_x) * src_w / dst_w);
        }
        for (long yy = ya; yy < yb; yy++) {
            int sy = src_y + (int)((yy - dst_y) * src_h / dst_h);
            const uint8_t *srow = pcx->pixels + (size_t)sy * (size_t)w + src_x;
            uint8_t *drow = t->fb + (size_t)yy * (size_t)t->fb_w;
            if (!key) {
                for (long xx = xa; xx < xb; xx++) {
                    int sx = use_tab ? sx_stack[xx - xa] : (int)((xx - dst_x) * src_w / dst_w);
                    uint8_t p = srow[sx];
                    drow[xx] = lut ? lut[p] : p;
                }
            } else {
                for (long xx = xa; xx < xb; xx++) {
                    int sx = use_tab ? sx_stack[xx - xa] : (int)((xx - dst_x) * src_w / dst_w);
                    uint8_t p = srow[sx];
                    if (!key[p]) drow[xx] = lut ? lut[p] : p;
                }
            }
        }
    }
}

static void render_city_sprite(const fb_target *t, const realmrun_map_sprites *sp,
                               long cx_px, long cy_px, long tpx,
                               unsigned style, unsigned level, int owner_side,
                               uint8_t anim_tick)
{
    if (style >= 4u) style = 0u;
    if (!sp->have_city[style]) {
        for (unsigned s = 0; s < 4u; s++) {
            if (sp->have_city[s]) { style = s; break; }
        }
    }
    if (!sp->have_city[style]) return;

    const realmrun_pcx *pcx = &sp->city_styles[style];
    const uint8_t *lut = sp->city_lut[style];
    const uint8_t *key = sp->city_key[style];
    if (pcx->width < 630 || pcx->height < 450) return;

    if (level > 3u) level = 3u;
    /* Scale factor relative to 48px native tile size */
    #define S_PX(v) (((long)(v) * tpx) / 48)

    if (cx_px + S_PX(126) + 2 <= t->x0 || cx_px - S_PX(30) - 2 >= t->x1 ||
        cy_px + S_PX(120) + 2 <= t->y0 || cy_px - S_PX(28) - 2 >= t->y1)
        return;

    /* 1. Courtyard floor (96x96 = 2x2 tiles) at (cx_px, cy_px) */
    {
        int floor_src_x = (level == 0u) ? 1 : ((level >= 3u) ? 467 : 370);
        int floor_src_y = (level == 0u) ? 1 : 326;
        fb_blit_sprite(t, cx_px, cy_px, S_PX(96), S_PX(96),
                       pcx, floor_src_x, floor_src_y, 96, 96, lut, key);
    }

    /* 2. Left & right vertical walls from top row (y=1..96), framing the 96x96
     * courtyard: outer width = 156px (-30..+126 relative to cx_px). */
    static const int left_wall_x[4]  = {  98, 135, 172, 209 };
    static const int left_wall_w[4]  = {  36,  36,  36,  36 };
    static const int right_wall_x[4] = { 246, 289, 332, 375 };
    static const int right_wall_w[4] = {  42,  42,  42,  42 };
    fb_blit_sprite(t, cx_px - S_PX(30), cy_px,
                   S_PX(left_wall_w[level]), S_PX(95),
                   pcx, left_wall_x[level], 1, left_wall_w[level], 95, lut, key);
    fb_blit_sprite(t, cx_px + S_PX(84), cy_px,
                   S_PX(right_wall_w[level]), S_PX(95),
                   pcx, right_wall_x[level], 1, right_wall_w[level], 95, lut, key);

    /* 3. Top wall + corner towers (156x56 at y=98..153) */
    int wall_col_x = 1 + (int)level * 157;
    fb_blit_sprite(t, cx_px - S_PX(30), cy_px - S_PX(28),
                   S_PX(156), S_PX(56),
                   pcx, wall_col_x, 98, 156, 56, lut, key);

    /* 4. Colored gatehouse roof for owned intact cities (owner_side 1..8 -> c 0..7) */
    if (level >= 1u && owner_side >= 1 && owner_side <= 8) {
        int c = owner_side - 1;
        int roof_y = (c < 4) ? 212 : 269;
        int grp_x  = (c % 4) * 157;
        static const int roof_off_x[4] = { 0,  1, 42, 97 };
        static const int roof_w[4]     = { 0, 40, 54, 60 };
        static const int roof_dst_dx[4]= { 0, 25, 18, 15 };
        fb_blit_sprite(t, cx_px + S_PX(roof_dst_dx[level]), cy_px - S_PX(28),
                       S_PX(roof_w[level]), S_PX(56),
                       pcx, grp_x + roof_off_x[level], roof_y, roof_w[level], 56,
                       lut, key);
    }

    /* 5. Bottom wall + corner towers (156x56 at y=155..210) */
    fb_blit_sprite(t, cx_px - S_PX(30), cy_px + S_PX(64),
                   S_PX(156), S_PX(56),
                   pcx, wall_col_x, 155, 156, 56, lut, key);

    /* 6. Waving side banner flag (40x30 at y=326+frame*31) & top-left tower guard (20x20) */
    if (level >= 1u && owner_side >= 1 && owner_side <= 8) {
        int c = owner_side - 1;
        int flag_y = (pcx->height >= 450)
                         ? (326 + (int)((anim_tick & 3u) * 31u))
                         : 326;
        fb_blit_sprite(t, cx_px - S_PX(18), cy_px + S_PX(52),
                       S_PX(40), S_PX(30),
                       pcx, 1 + c * 41, flag_y, 40, 30, lut, key);
        fb_blit_sprite(t, cx_px - S_PX(16), cy_px - S_PX(18),
                       S_PX(20), S_PX(20),
                       pcx, 418 + (c % 9) * 21, 1, 20, 20, lut, key);
    }
    #undef S_PX
}

static int64_t tile_floor(int64_t px, long tile_px)
{
    return px / tile_px - (px % tile_px < 0);
}

void realmrun_map_render(realmrun_map_view *v, const realmrun_map_scene *scene,
                         uint8_t *fb, int fb_w, int fb_h, int dst_x, int dst_y)
{
    if (!v) return;
    realmrun_map_render_clipped(v, scene, fb, fb_w, fb_h, dst_x, dst_y,
                                dst_x, dst_y, v->view_w, v->view_h);
}

void realmrun_map_render_clipped(realmrun_map_view *v, const realmrun_map_scene *scene,
                                 uint8_t *fb, int fb_w, int fb_h, int dst_x, int dst_y,
                                 int clip_x, int clip_y, int clip_w, int clip_h)
{
    if (!v || !scene || !scene->map || !fb || fb_w <= 0 || fb_h <= 0) return;
    const realmrun_map *map = scene->map;
    long tpx = v->tile_px;
    const realmrun_map_sprites *sp =
        (scene->sprites && scene->sprites->any_loaded && tpx >= 16)
            ? scene->sprites
            : NULL;

    /* Keep right and bottom edges wide until the intersection is known to fit. */
    fb_target t;
    t.fb = fb;
    t.fb_w = fb_w;
    t.fb_h = fb_h;
    t.x0 = dst_x > 0 ? dst_x : 0;
    t.y0 = dst_y > 0 ? dst_y : 0;
    if (clip_x > t.x0) t.x0 = clip_x;
    if (clip_y > t.y0) t.y0 = clip_y;
    int64_t x1 = (int64_t)dst_x + v->view_w;
    int64_t y1 = (int64_t)dst_y + v->view_h;
    int64_t clip_x1 = (int64_t)clip_x + clip_w;
    int64_t clip_y1 = (int64_t)clip_y + clip_h;
    if (clip_x1 < x1) x1 = clip_x1;
    if (clip_y1 < y1) y1 = clip_y1;
    if (x1 > fb_w) x1 = fb_w;
    if (y1 > fb_h) y1 = fb_h;
    if (x1 <= t.x0 || y1 <= t.y0) {
        v->dirty = 0;
        return;
    }
    t.x1 = (int)x1;
    t.y1 = (int)y1;
    t.x0_view = dst_x;
    t.y0_view = dst_y;

    fb_fill(&t, t.x0, t.y0, t.x1 - t.x0, t.y1 - t.y0, v->bg_color);

    /* Visible tile range. */
    int64_t tx0 = tile_floor((int64_t)t.x0 - dst_x + v->scroll_x, tpx);
    int64_t ty0 = tile_floor((int64_t)t.y0 - dst_y + v->scroll_y, tpx);
    int64_t tx1 = tile_floor((int64_t)t.x1 - 1 - dst_x + v->scroll_x, tpx);
    int64_t ty1 = tile_floor((int64_t)t.y1 - 1 - dst_y + v->scroll_y, tpx);
    if (tx0 < 0) tx0 = 0;
    if (ty0 < 0) ty0 = 0;
    if (tx1 >= map->width) tx1 = (long)map->width - 1;
    if (ty1 >= map->height) ty1 = (long)map->height - 1;
    if (tx0 > tx1 || ty0 > ty1) goto draw_overlays;

    for (long strip_tx0 = tx0; strip_tx0 <= tx1; strip_tx0 += 256) {
        long strip_tx1 = strip_tx0 + 255;
        if (strip_tx1 > tx1) strip_tx1 = tx1;
        uint8_t prev_col_valid[256] = {0};
        unsigned prev_col_key[256], prev_col_run[256];
        for (long ty = ty0; ty <= ty1; ty++) {
            int prev_row_valid = 0;
            unsigned prev_key10 = 0, prev_run_x = 0;
            for (long tx = strip_tx0; tx <= strip_tx1; tx++) {
                size_t col = (size_t)(tx - strip_tx0);
                const uint8_t *cell = realmrun_map_cell(map, (unsigned)tx, (unsigned)ty);
                if (!cell) {
                    prev_row_valid = 0;
                    prev_col_valid[col] = 0;
                    continue;
                }
                long sx = dst_x + (tx * tpx - v->scroll_x);
                long sy = dst_y + (ty * tpx - v->scroll_y);

                int drew_sprite = 0;
                int cached_terrain = 0;
                if (sp) {
                    uint16_t w0 = rd_u16le(cell);
                    unsigned slot = w0 & 0x1Fu;
                    unsigned sub  = (w0 >> 5) & 0x1Fu;
                    if (slot < REALMRUN_TERRCOL_RECORDS && sp->have_terrain[slot]) {
                        const realmrun_pcx *sheet = &sp->terrain[slot];
                        if (sheet->width >= 864 && sheet->height >= 432) {
                            unsigned key10 = w0 & 0x03FFu;
                            unsigned run_x = 0, run_y = 0;
                            if (prev_row_valid) {
                                if (key10 == prev_key10) run_x = prev_run_x + 1;
                            } else {
                                for (unsigned k = 1; k <= (unsigned)tx; k++) {
                                    const uint8_t *lc = realmrun_map_cell(map, (unsigned)tx - k, (unsigned)ty);
                                    if (!lc || (rd_u16le(lc) & 0x03FFu) != key10) break;
                                    run_x++;
                                }
                            }
                            if (prev_col_valid[col]) {
                                if (key10 == prev_col_key[col]) run_y = prev_col_run[col] + 1;
                            } else {
                                for (unsigned k = 1; k <= (unsigned)ty; k++) {
                                    const uint8_t *uc = realmrun_map_cell(map, (unsigned)tx, (unsigned)ty - k);
                                    if (!uc || (rd_u16le(uc) & 0x03FFu) != key10) break;
                                    run_y++;
                                }
                            }
                            prev_row_valid = 1;
                            prev_key10 = key10;
                            prev_run_x = run_x;
                            prev_col_valid[col] = 1;
                            prev_col_key[col] = key10;
                            prev_col_run[col] = run_y;
                            cached_terrain = 1;
                            unsigned blk = sub % 18u;
                            int src_x = (int)(((blk % 6u) * 3u + (run_x % 3u)) * 48u);
                            int src_y = (int)(((blk / 6u) * 3u + (run_y % 3u)) * 48u);
                            fb_blit_sprite(&t, sx, sy, tpx, tpx, sheet,
                                           src_x, src_y, 48, 48,
                                           sp->terrain_lut[slot], NULL);
                            drew_sprite = 1;
                        } else if (sheet->width >= 384 && sheet->height >= 192) {
                            int src_x = (int)((sub % 8u) * 48u);
                            int src_y = (int)((sub / 8u) * 48u);
                            if (sheet->height >= 768)
                                src_y += (int)((v->anim_tick & 3u) * 192u);
                            fb_blit_sprite(&t, sx, sy, tpx, tpx, sheet,
                                           src_x, src_y, 48, 48,
                                           sp->terrain_lut[slot], NULL);
                            drew_sprite = 1;
                        }
                    }
                }
                if (!cached_terrain) {
                    prev_row_valid = 0;
                    prev_col_valid[col] = 0;
                }
                if (!drew_sprite) {
                    uint8_t color = realmrun_map_tile_color(scene, v, (unsigned)tx, (unsigned)ty);
                    fb_fill(&t, sx, sy, tpx, tpx, color);
                }

                /* Woods overlay (bit 6 of cell +3, sub-tile in bits 3..7 of cell +6) */
                unsigned sc_raw  = cell[REALMRUN_CELL_STRUCTURE];
                unsigned sc_code = sc_raw & 0x3Fu;
                if (sp && sp->have_woods && (sc_raw & 0x40u) != 0) {
                    unsigned wsub = (cell[6] >> 3) & 0x1Fu;
                    int wx = (int)((wsub % 8u) * 48u);
                    int wy = (int)((wsub / 8u) * 48u);
                    fb_blit_sprite(&t, sx, sy, tpx, tpx, &sp->woods,
                                   wx, wy, 48, 48, sp->woods_lut, sp->woods_key);
                }

                /* Road / pathway overlay: in sprite mode ONLY cells with sc_code == 1u
                 * are roads (cell[8..9] holds structure indices for cities/ruins/sites).
                 * Bit 0 of w8 selects road_p (curved/diagonal pathways) vs road (orthogonal/bridges). */
                if (sp && sc_code == 1u && (sp->have_road || sp->have_road_p)) {
                    uint16_t w8 = rd_u16le(cell + 8);
                    unsigned rsub = (w8 >> 5) & 0x1Fu;
                    int use_p = ((w8 & 1u) != 0 && sp->have_road_p) || !sp->have_road;
                    const realmrun_pcx *rsheet = use_p ? &sp->road_p : &sp->road;
                    const uint8_t *rlut = use_p ? sp->road_p_lut : sp->road_lut;
                    const uint8_t *rkey = use_p ? sp->road_p_key : sp->road_key;
                    int rx = (int)((rsub % 8u) * 48u);
                    int ry = (int)((rsub / 8u) * 48u);
                    fb_blit_sprite(&t, sx, sy, tpx, tpx, rsheet,
                                   rx, ry, 48, 48, rlut, rkey);
                } else if (!sp && (sc_code == 1u || cell[REALMRUN_CELL_ROAD] != 0)) {
                    draw_road(&t, sx, sy, tpx, v->road_color);
                }

                if (!sp) {
                    unsigned sc = cell[REALMRUN_CELL_STRUCTURE];
                    if (structure_has_marker(sc))
                        draw_structure_marker(&t, sx, sy, tpx, structure_color(v, sc));
                }
            }
        }
    }

draw_overlays:
    if (sp) {
        /* Sites (SITES/<tag>.PCX: 96x192 sheet; intact 48x48 is at (0,0,48,48),
         * razed/pillaged 48x48 is at (48,0,48,48); rec[144] is authoritative slot 0..7) */
        if (scene->sites && scene->sites->records) {
            for (unsigned i = 0; i < scene->sites->count; i++) {
                const uint8_t *rec = scene->sites->records + (size_t)i * scene->sites->stride;
                unsigned tx = rd_u16le(rec + scene->sites->x_off);
                unsigned ty = rd_u16le(rec + scene->sites->y_off);
                const uint8_t *cell = realmrun_map_cell(map, tx, ty);
                unsigned slot = (scene->sites->stride >= 145u && rec[144] < 8u)
                                    ? (unsigned)rec[144]
                                    : (cell ? (cell[8] & 0x07u) : (i & 0x07u));
                if (!sp->have_site[slot]) {
                    for (unsigned s = 0; s < 8u; s++)
                        if (sp->have_site[s]) { slot = s; break; }
                }
                if (sp->have_site[slot]) {
                    long sx = dst_x + ((long)tx * tpx - v->scroll_x);
                    long sy = dst_y + ((long)ty * tpx - v->scroll_y);
                    const realmrun_pcx *spcx = &sp->site_types[slot];
                    int s_razed = (scene->site_razed && (size_t)i < scene->site_razed_count &&
                                   scene->site_razed[i] != 0) ? 1 : 0;
                    int rx = (s_razed && (int)spcx->width >= 96) ? 48 : 0;
                    int sw = (int)spcx->width >= 48 ? 48 : (int)spcx->width;
                    int sh = (int)spcx->height >= 48 ? 48 : (int)spcx->height;
                    fb_blit_sprite(&t, sx, sy, (sw * tpx) / 48, (sh * tpx) / 48,
                                   spcx, rx, 0, sw, sh,
                                   sp->site_lut[slot], sp->site_key[slot]);
                }
            }
        }

        /* Ruins (RUINS/<tag>.PCX: (1,1,86,88) unexplored, (88,1,86,88) explored,
         * plus (175,1,86,88) top roof/lintel overlay; 48x48 tile center is at +13,+19) */
        if (scene->ruins && scene->ruins->records) {
            for (unsigned i = 0; i < scene->ruins->count; i++) {
                const uint8_t *rec = scene->ruins->records + (size_t)i * scene->ruins->stride;
                unsigned tx = rd_u16le(rec + scene->ruins->x_off);
                unsigned ty = rd_u16le(rec + scene->ruins->y_off);
                const uint8_t *cell = realmrun_map_cell(map, tx, ty);
                unsigned slot = (scene->ruins->stride >= 145u && rec[144] < 8u)
                                    ? (unsigned)rec[144]
                                    : (cell ? ((cell[9] >> 1) & 0x07u) : (i & 0x07u));
                if (!sp->have_ruin[slot]) {
                    for (unsigned s = 0; s < 8u; s++)
                        if (sp->have_ruin[s]) { slot = s; break; }
                }
                if (sp->have_ruin[slot]) {
                    int searched = 0;
                    if (scene->ruin_search)
                        searched = realmrun_ruin_search_done(scene->ruin_search, (int)i);
                    long sx = dst_x + ((long)tx * tpx - v->scroll_x) - (13L * tpx) / 48;
                    long sy = dst_y + ((long)ty * tpx - v->scroll_y) - (19L * tpx) / 48;
                    const realmrun_pcx *rpcx = &sp->ruin_types[slot];
                    int rx = (searched && rpcx->width >= 174) ? 88 : 1;
                    int rw = (int)rpcx->width >= rx + 86 ? 86 : (int)rpcx->width - rx;
                    int rh = (int)rpcx->height >= 89 ? 88 : (int)rpcx->height - 1;
                    fb_blit_sprite(&t, sx, sy, (rw * tpx) / 48, (rh * tpx) / 48,
                                   rpcx, rx, 1, rw, rh,
                                   sp->ruin_lut[slot], sp->ruin_key[slot]);
                    if ((int)rpcx->width >= 261) {
                        fb_blit_sprite(&t, sx, sy, (86 * tpx) / 48, (rh * tpx) / 48,
                                       rpcx, 175, 1, 86, rh,
                                       sp->ruin_lut[slot], sp->ruin_key[slot]);
                    }
                }
            }
        }

        /* Cities (7-part castle composite from CITY/<style>.PCX) */
        if (scene->live_cities && scene->cities) {
            for (int i = 0; i < scene->live_cities->count; i++) {
                const realmrun_city *c = &scene->live_cities->cities[i];
                long sx = dst_x + ((long)c->x * tpx - v->scroll_x);
                long sy = dst_y + ((long)c->y * tpx - v->scroll_y);
                if (c->razed) {
                    if (sp->have_ruin[4]) {
                        const realmrun_pcx *rpcx = &sp->ruin_types[4];
                        int rx = (rpcx->width >= 174) ? 88 : 1;
                        int rw = (int)rpcx->width >= rx + 86 ? 86 : (int)rpcx->width - rx;
                        int rh = (int)rpcx->height >= 89 ? 88 : (int)rpcx->height - 1;
                        fb_blit_sprite(&t, sx, sy, (tpx * 2L * 86L) / 96L,
                                       (tpx * 2L * rh) / 96L, rpcx, rx, 1, rw, rh,
                                       sp->ruin_lut[4], sp->ruin_key[4]);
                    } else {
                        long m = (tpx * 3L) / 2L;
                        fb_fill(&t, sx + tpx / 4, sy + tpx / 4, m, m, 0u);
                        fb_fill(&t, sx + tpx / 3, sy + tpx / 3, m / 2, m / 2, v->bg_color);
                    }
                    continue;
                }
                render_city_sprite(&t, sp, sx, sy, tpx, c->style, c->level, c->side, v->anim_tick);
            }
        } else if (scene->cities && scene->cities->records) {
            for (unsigned i = 0; i < scene->cities->count; i++) {
                const uint8_t *rec = scene->cities->records + (size_t)i * scene->cities->stride;
                unsigned tx = rd_u16le(rec + scene->cities->x_off);
                unsigned ty = rd_u16le(rec + scene->cities->y_off);
                unsigned lvl = rec[REALMRUN_CITY_OFF_LEVEL];
                unsigned sty = rec[REALMRUN_CITY_OFF_STYLE];
                int own      = rec[REALMRUN_CITY_OFF_OWNER];
                long sx = dst_x + ((long)tx * tpx - v->scroll_x);
                long sy = dst_y + ((long)ty * tpx - v->scroll_y);
                render_city_sprite(&t, sp, sx, sy, tpx, sty, lvl, own, v->anim_tick);
            }
        }
    } else {
        /* Placement-table markers (authoritative coords), drawn on top. These use
         * the same colour scheme as the +3 markers and simply reinforce them; a map
         * with placement tables but blank +3 bytes still gets markers. */
        draw_placement_markers(&t, v, scene->ruins, v->ruin_color);
        draw_placement_markers(&t, v, scene->cities, v->city_color);
        draw_placement_markers(&t, v, scene->sites, v->site_color);
    }

    v->dirty = 0;
}

/* ---------------------------------------------------------------- */
/* Minimap                                                           */
/* ---------------------------------------------------------------- */
void realmrun_map_render_minimap(const realmrun_map_view *v, const realmrun_map_scene *scene,
                                 const realmrun_bmp *strat, const realmrun_minimap_cfg *cfg,
                                 uint8_t *fb, int fb_w, int fb_h)
{
    if (!v || !scene || !scene->map || !cfg || !fb || fb_w <= 0 || fb_h <= 0) return;
    if (cfg->dst_w <= 0 || cfg->dst_h <= 0) return;
    const realmrun_map *map = scene->map;

    int have_strat = strat && strat->pixels && strat->width > 0 && strat->height > 0;

    for (int py = 0; py < cfg->dst_h; py++) {
        int fy = cfg->dst_y + py;
        if (fy < 0 || fy >= fb_h) continue;
        for (int px = 0; px < cfg->dst_w; px++) {
            int fx = cfg->dst_x + px;
            if (fx < 0 || fx >= fb_w) continue;
            uint8_t color;
            if (have_strat) {
                int sx = (int)((long)px * strat->width / cfg->dst_w);
                int sy = (int)((long)py * strat->height / cfg->dst_h);
                if (sx >= strat->width) sx = strat->width - 1;
                if (sy >= strat->height) sy = strat->height - 1;
                color = strat->pixels[(size_t)sy * strat->width + sx];
            } else {
                unsigned tx = (unsigned)((long)px * map->width / cfg->dst_w);
                unsigned ty = (unsigned)((long)py * map->height / cfg->dst_h);
                if (tx >= map->width) tx = map->width - 1;
                if (ty >= map->height) ty = map->height - 1;
                color = realmrun_map_tile_color(scene, v, tx, ty);
            }
            fb[(size_t)fy * fb_w + fx] = color;
        }
    }

    if (cfg->draw_viewport_rect) {
        long mpw = map_px_w(map, v->tile_px);
        long mph = map_px_h(map, v->tile_px);
        if (mpw <= 0 || mph <= 0) return;
        long rx0 = v->scroll_x * cfg->dst_w / mpw;
        long rx1 = (v->scroll_x + v->view_w) * cfg->dst_w / mpw;
        long ry0 = v->scroll_y * cfg->dst_h / mph;
        long ry1 = (v->scroll_y + v->view_h) * cfg->dst_h / mph;
        rx0 = clamp_long(rx0, 0, cfg->dst_w - 1);
        ry0 = clamp_long(ry0, 0, cfg->dst_h - 1);
        rx1 = clamp_long(rx1, rx0, cfg->dst_w - 1);
        ry1 = clamp_long(ry1, ry0, cfg->dst_h - 1);

        fb_target t;
        t.fb = fb;
        t.fb_w = fb_w;
        t.fb_h = fb_h;
        t.x0 = cfg->dst_x > 0 ? cfg->dst_x : 0;
        t.y0 = cfg->dst_y > 0 ? cfg->dst_y : 0;
        t.x1 = cfg->dst_x + cfg->dst_w < fb_w ? cfg->dst_x + cfg->dst_w : fb_w;
        t.y1 = cfg->dst_y + cfg->dst_h < fb_h ? cfg->dst_y + cfg->dst_h : fb_h;
        t.x0_view = cfg->dst_x;
        t.y0_view = cfg->dst_y;
        long bx = cfg->dst_x;
        long by = cfg->dst_y;
        long w = rx1 - rx0 + 1;
        long h = ry1 - ry0 + 1;
        fb_fill(&t, bx + rx0, by + ry0, w, 1, cfg->border_color);          /* top */
        fb_fill(&t, bx + rx0, by + ry1, w, 1, cfg->border_color);          /* bottom */
        fb_fill(&t, bx + rx0, by + ry0, 1, h, cfg->border_color);          /* left */
        fb_fill(&t, bx + rx1, by + ry0, 1, h, cfg->border_color);          /* right */
    }
}

int realmrun_map_minimap_pick(const realmrun_minimap_cfg *cfg, const realmrun_map *map,
                              int px, int py, unsigned *tx, unsigned *ty)
{
    if (!cfg || !map || cfg->dst_w <= 0 || cfg->dst_h <= 0) return 0;
    if (px < cfg->dst_x || px >= cfg->dst_x + cfg->dst_w) return 0;
    if (py < cfg->dst_y || py >= cfg->dst_y + cfg->dst_h) return 0;
    long lx = px - cfg->dst_x;
    long ly = py - cfg->dst_y;
    unsigned ttx = (unsigned)(lx * map->width / cfg->dst_w);
    unsigned tty = (unsigned)(ly * map->height / cfg->dst_h);
    if (ttx >= map->width) ttx = map->width - 1;
    if (tty >= map->height) tty = map->height - 1;
    if (tx) *tx = ttx;
    if (ty) *ty = tty;
    return 1;
}

/* Insert a clipped rectangle, combining touching regions and bounding overflow. */
static void anim_add_rect(realmrun_rect *r, int *n, int cap, int vw, int vh,
                          int64_t x, int64_t y, int64_t w, int64_t h)
{
    int64_t x1 = x + w, y1 = y + h;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x1 > vw) x1 = vw;
    if (y1 > vh) y1 = vh;
    if (x1 <= x || y1 <= y) return;
    for (int i = 0; i < *n;) {
        if (x <= (int64_t)r[i].x + r[i].w && x1 >= r[i].x &&
            y <= (int64_t)r[i].y + r[i].h && y1 >= r[i].y) {
            if (r[i].x < x) x = r[i].x;
            if (r[i].y < y) y = r[i].y;
            if ((int64_t)r[i].x + r[i].w > x1) x1 = (int64_t)r[i].x + r[i].w;
            if ((int64_t)r[i].y + r[i].h > y1) y1 = (int64_t)r[i].y + r[i].h;
            r[i] = r[--*n];
            i = 0;
        } else i++;
    }
    if (*n == cap) {
        /* Union all regions on overflow; subsequent insertions still coalesce. */
        for (int i = 0; i < *n; i++) {
            if (r[i].x < x) x = r[i].x;
            if (r[i].y < y) y = r[i].y;
            if ((int64_t)r[i].x + r[i].w > x1) x1 = (int64_t)r[i].x + r[i].w;
            if ((int64_t)r[i].y + r[i].h > y1) y1 = (int64_t)r[i].y + r[i].h;
        }
        *n = 0;
    }
    r[(*n)++] = (realmrun_rect){(int)x, (int)y, (int)(x1 - x), (int)(y1 - y)};
}

int realmrun_map_render_anim_bounds(const realmrun_map_view *v, const realmrun_map_scene *scene,
                                    realmrun_rect *out_rects, int max_rects)
{
    if (!v || !scene || !scene->map || !out_rects || max_rects <= 0 ||
        v->view_w <= 0 || v->view_h <= 0 || v->tile_px < 16 ||
        !scene->sprites || !scene->sprites->any_loaded) return 0;
    const realmrun_map *map = scene->map;
    const realmrun_map_sprites *sp = scene->sprites;
    long t = v->tile_px;
    int n = 0;
    int64_t x0 = tile_floor(v->scroll_x, t), y0 = tile_floor(v->scroll_y, t);
    int64_t x1 = tile_floor((int64_t)v->scroll_x + v->view_w - 1, t);
    int64_t y1 = tile_floor((int64_t)v->scroll_y + v->view_h - 1, t);
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 >= map->width) x1 = (int64_t)map->width - 1;
    if (y1 >= map->height) y1 = (int64_t)map->height - 1;
    for (int64_t y = y0; y <= y1; y++) for (int64_t x = x0; x <= x1; x++) {
        const uint8_t *cell = realmrun_map_cell(map, (unsigned)x, (unsigned)y);
        if (!cell) continue;
        unsigned slot = rd_u16le(cell) & 31u;
        if (slot < REALMRUN_TERRCOL_RECORDS && sp->have_terrain[slot]) {
            const realmrun_pcx *p = &sp->terrain[slot];
            if (p->width >= 384 && p->width < 864 && p->height >= 768)
                anim_add_rect(out_rects, &n, max_rects, v->view_w, v->view_h,
                              x * t - v->scroll_x, y * t - v->scroll_y, t, t);
        }
    }
    if (scene->cities) {
        unsigned count = scene->live_cities ? (unsigned)scene->live_cities->count :
                         (scene->cities->records ? scene->cities->count : 0);
        for (unsigned i = 0; i < count; i++) {
            unsigned x, y, style, level; int owner, razed = 0;
            if (scene->live_cities) {
                const realmrun_city *c = &scene->live_cities->cities[i];
                x = c->x; y = c->y; style = c->style; level = c->level;
                owner = c->side; razed = c->razed;
            } else {
                const uint8_t *rec = scene->cities->records + (size_t)i * scene->cities->stride;
                x = rd_u16le(rec + scene->cities->x_off);
                y = rd_u16le(rec + scene->cities->y_off);
                style = rec[REALMRUN_CITY_OFF_STYLE]; level = rec[REALMRUN_CITY_OFF_LEVEL];
                owner = rec[REALMRUN_CITY_OFF_OWNER];
            }
            if (razed || level < 1 || owner < 1 || owner > 8) continue;
            if (style >= 4) style = 0;
            if (!sp->have_city[style]) {
                for (unsigned j = 0; j < 4; j++) if (sp->have_city[j]) { style = j; break; }
            }
            if (!sp->have_city[style] || sp->city_styles[style].width < 630 ||
                sp->city_styles[style].height < 450) continue;
            anim_add_rect(out_rects, &n, max_rects, v->view_w, v->view_h,
                          (int64_t)x * t - v->scroll_x - 18 * t / 48,
                          (int64_t)y * t - v->scroll_y + 52 * t / 48,
                          40 * t / 48, 30 * t / 48);
        }
    }
    return n;
}
