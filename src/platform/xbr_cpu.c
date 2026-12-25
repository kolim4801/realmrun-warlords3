#include "xbr_cpu.h"
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

static int32_t *g_xbr_luma;
static size_t g_xbr_luma_cap;
static uint32_t g_xbr_pal_rgba[256];
static int32_t g_xbr_pal_luma[256];
static uint8_t g_xbr_pal_src[768];
static int g_xbr_pal_valid;

void realmrun_xbr_free_scratch(void)
{
    free(g_xbr_luma);
    g_xbr_luma = NULL;
    g_xbr_luma_cap = 0;
    g_xbr_pal_valid = 0;
}

static inline int32_t iabs32(int32_t v) { return v < 0 ? -v : v; }

static inline int32_t xbr_luma(const uint8_t *rgb)
{
    return 54 * (int32_t)rgb[0] + 183 * (int32_t)rgb[1]
         + 19 * (int32_t)rgb[2];
}

static int clamp(int64_t x, int limit)
{
    return x < 0 ? 0 : x >= limit ? limit - 1 : (int)x;
}

enum { DIAG = 1, LEFT = 2, UP = 4 };

static unsigned edge(const int32_t *p, ptrdiff_t r, ptrdiff_t s)
{
    int32_t e = *p, f = p[r], h = p[s];
    if (e == f || e == h) return 0; /* CORNER_A */
    int32_t b = p[-s], d = p[-r], i = p[r+s], c = p[r-s], g = p[s-r];
    int32_t wd1 = iabs32(e-c) + iabs32(e-g) + iabs32(i-p[2*s])
              + iabs32(i-p[2*r]) + 4*iabs32(h-f);
    int32_t wd2 = iabs32(h-d) + iabs32(h-p[r+2*s]) + iabs32(f-p[2*r+s])
              + iabs32(f-b) + 4*iabs32(e-i);
    if (wd1 + 6528 > wd2) return 0;
    unsigned rule = DIAG;
    int32_t fg = iabs32(f-g), hc = iabs32(h-c);
    if (2*fg <= hc && e != g && d != g) rule |= LEFT;
    if (2*hc <= fg && e != c && b != c) rule |= UP;
    return rule;
}

static inline uint32_t xbr_pack_opaque(const uint8_t *rgb)
{
    const uint8_t rgba[4] = {rgb[0], rgb[1], rgb[2], 255u};
    uint32_t px;
    memcpy(&px, rgba, sizeof px);
    return px;
}

static inline void xbr_store_rgba(uint8_t *dst, uint32_t px)
{
    memcpy(dst, &px, sizeof px);
}

static inline uint32_t xbr_subpixel(const unsigned mask[4], const unsigned rule[4],
                                    const int32_t delta[5], const uint32_t color[5])
{
    unsigned active = 0;
    for (int k = 0; k < 4; ++k)
        if (rule[k] & mask[k]) active |= 1u << k;
    if (!active) return color[0];

    /* Compare the first and last active corners in shader order. */
    int first = active & 1 ? 1 : active & 2 ? 2 : active & 4 ? 3 : 4;
    int last = active & 8 ? 4 : active & 4 ? 3 : active & 2 ? 2 : 1;
    return color[delta[first] <= delta[last] ? last : first];
}

static void line_masks(unsigned masks[9][4], int factor)
{
    /* Shader lanes SE, NE, NW, SW. Include the corner centre on the
     * diagonal at 2x so a 45-degree staircase still gets smoothed. */
    const float lower[] = {.5f, 2, -.5f, -2}, upper[] = {2, .5f, -2, -.5f};
    const float co[] = {1.5f, .5f, -.5f, .5f};
    const float cx[] = {1, 1, -.5f, 0}, cy[] = {2, 0, -1, .5f};
    for (int n = 0; n < factor*factor; ++n) {
        float x = (n%factor + .5f)/factor, y = (n/factor + .5f)/factor;
        for (int k = 0; k < 4; ++k) {
            float a = k == 0 || k == 3 ? y : -y;
            masks[n][k] = (a + (k < 2 ? x : -x) >= co[k] ? DIAG : 0)
                        | (a + lower[k]*x > cx[k] ? LEFT : 0)
                        | (a + upper[k]*x > cy[k] ? UP : 0);
        }
    }
}

static int xbr_scale_rect(const uint8_t *src, const uint8_t *pal,
                          int w, int h, uint8_t *dst, int factor,
                          int rx, int ry, int rw, int rh,
                          int local, int32_t *scratch, size_t scratch_cap)
{
    if (!src || !dst || w <= 0 || h <= 0 || (factor != 2 && factor != 3)
        || (size_t)w > SIZE_MAX/4/factor/factor/h)
        return 0;
    if (rw <= 0 || rh <= 0) return 1;
    int64_t end_x = (int64_t)rx + rw, end_y = (int64_t)ry + rh;
    int x0 = rx < 0 ? 0 : rx, y0 = ry < 0 ? 0 : ry;
    int x1 = end_x > w ? w : (int)end_x, y1 = end_y > h ? h : (int)end_y;
    if (x0 >= x1 || y0 >= y1) return 1;

    ptrdiff_t pitch = (ptrdiff_t)(x1-x0) + 4, rows = (ptrdiff_t)(y1-y0) + 4;
    int32_t luma_stack[4096];
    if ((size_t)pitch > SIZE_MAX / sizeof(int32_t) / (size_t)rows
        || (size_t)pitch > (size_t)PTRDIFF_MAX / (size_t)rows) return 0;
    size_t count = (size_t)pitch * (size_t)rows;
    int32_t *luma = luma_stack;
    int32_t *allocated = NULL;
    uint32_t pal_rgba_local[256];
    int32_t pal_luma_local[256];
    uint32_t *pal_rgba = local ? pal_rgba_local : g_xbr_pal_rgba;
    int32_t *pal_luma = local ? pal_luma_local : g_xbr_pal_luma;
    if (local && scratch) {
        if (scratch_cap < count) return 0;
        luma = scratch;
    } else if (local && count > 4096) {
        allocated = malloc(count * sizeof *allocated);
        if (!allocated) return 0;
        luma = allocated;
    } else if (!local && count > 4096) {
        if (count > g_xbr_luma_cap) {
            int32_t *new_luma = realloc(g_xbr_luma, count * sizeof *new_luma);
            if (!new_luma) return 0;
            g_xbr_luma = new_luma;
            g_xbr_luma_cap = count;
        }
        luma = g_xbr_luma;
    }
    if (pal && (local || !g_xbr_pal_valid || memcmp(pal, g_xbr_pal_src, 768) != 0)) {
        for (int i = 0; i < 256; ++i) {
            pal_rgba[i] = xbr_pack_opaque(pal + 3*i);
            pal_luma[i] = xbr_luma(pal + 3*i);
        }
        if (!local) {
            memcpy(g_xbr_pal_src, pal, 768);
            g_xbr_pal_valid = 1;
        }
    }
    for (ptrdiff_t j = 0; j < rows; ++j) {
        size_t row = (size_t)clamp(y0+j-2, h)*w;
        for (ptrdiff_t i = 0; i < pitch; ++i) {
            size_t pos = row + clamp(x0+i-2, w);
            luma[j*pitch+i] = pal ? pal_luma[src[pos]]
                                    : xbr_luma(src + 4*pos);
        }
    }

    unsigned masks[9][4];
    line_masks(masks, factor);
    const ptrdiff_t offsets[] = {1, -pitch, -1, pitch};
    const ptrdiff_t pixels[] = {1, -w, -1, w};
    size_t stride = 4*(size_t)w*factor;
    for (int y = y0; y < y1; ++y) {
        for (int x = x0; x < x1; ++x) {
            const int32_t *p = luma + (y-y0+2L)*pitch + (x-x0+2L);
            int32_t e = *p;
            size_t pos = (size_t)y*w+x;
            const uint8_t *pixel = src + (pal ? pos : 4*pos);
            uint32_t center = pal ? pal_rgba[*pixel] : xbr_pack_opaque(pixel);
            uint8_t *out = dst + (size_t)y*factor*stride + 4*(size_t)x*factor;
            if (e == p[1] && e == p[-1] && e == p[pitch] && e == p[-pitch]) {
                uint32_t px = center;
                for (int row = 0; row < factor; ++row) {
                    uint8_t *out_row = out + (size_t)row*stride;
                    xbr_store_rgba(out_row, px);
                    xbr_store_rgba(out_row + 4, px);
                    if (factor == 3) xbr_store_rgba(out_row + 8, px);
                }
                continue;
            }

            uint32_t color[5] = {center};
            int32_t delta[5] = {0};
            unsigned rule[4];
            for (int k = 0; k < 4; ++k) {
                int next = (k+3)&3;
                ptrdiff_t r = offsets[k], s = offsets[next];
                rule[k] = edge(p, r, s);
                if (!rule[k]) continue;
                int32_t dr = iabs32(e - p[r]), ds = iabs32(e - p[s]);
                int pick = dr <= ds ? k : next;
                delta[k+1] = dr <= ds ? dr : ds;
                /* CORNER_A rejects outward samples at clamped edges. */
                color[k+1] = pal ? pal_rgba[pixel[pixels[pick]]]
                                 : xbr_pack_opaque(pixel + 4*pixels[pick]);
            }
            xbr_store_rgba(out,     xbr_subpixel(masks[0], rule, delta, color));
            xbr_store_rgba(out + 4, xbr_subpixel(masks[1], rule, delta, color));
            uint8_t *row1 = out + stride;
            if (factor == 2) {
                xbr_store_rgba(row1,     xbr_subpixel(masks[2], rule, delta, color));
                xbr_store_rgba(row1 + 4, xbr_subpixel(masks[3], rule, delta, color));
            } else {
                uint8_t *row2 = row1 + stride;
                xbr_store_rgba(out + 8,  xbr_subpixel(masks[2], rule, delta, color));
                xbr_store_rgba(row1,     xbr_subpixel(masks[3], rule, delta, color));
                xbr_store_rgba(row1 + 4, xbr_subpixel(masks[4], rule, delta, color));
                xbr_store_rgba(row1 + 8, xbr_subpixel(masks[5], rule, delta, color));
                xbr_store_rgba(row2,     xbr_subpixel(masks[6], rule, delta, color));
                xbr_store_rgba(row2 + 4, xbr_subpixel(masks[7], rule, delta, color));
                xbr_store_rgba(row2 + 8, xbr_subpixel(masks[8], rule, delta, color));
            }
        }
    }
    free(allocated);
    return 1;
}

int realmrun_xbr_scale_rect(const uint8_t *src, int w, int h, uint8_t *dst,
                            int factor, int rx, int ry, int rw, int rh)
{
    return xbr_scale_rect(src, NULL, w, h, dst, factor, rx, ry, rw, rh, 0, NULL, 0);
}

int realmrun_xbr_scale_indexed_rect(const uint8_t *idx_src, const uint8_t pal[768],
                                    int w, int h, uint8_t *dst, int factor,
                                    int rx, int ry, int rw, int rh)
{
    if (!pal) return 0;
    return xbr_scale_rect(idx_src, pal, w, h, dst, factor, rx, ry, rw, rh, 0, NULL, 0);
}

int realmrun_xbr_scale_indexed_rect_scratch(const uint8_t *idx_src, const uint8_t pal[768],
                                            int w, int h, uint8_t *dst, int factor,
                                            int rx, int ry, int rw, int rh,
                                            int32_t *luma_buf, size_t luma_cap)
{
    if (!pal) return 0;
    return xbr_scale_rect(idx_src, pal, w, h, dst, factor, rx, ry, rw, rh,
                          1, luma_buf, luma_cap);
}

int realmrun_xbr_scale(const uint8_t *src, int w, int h, uint8_t *dst, int factor)
{
    return realmrun_xbr_scale_rect(src, w, h, dst, factor, 0, 0, w, h);
}
