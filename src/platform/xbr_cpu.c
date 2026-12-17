#include "xbr_cpu.h"
#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

static int clamp(int64_t x, int limit)
{
    return x < 0 ? 0 : x >= limit ? limit - 1 : (int)x;
}

enum { DIAG = 1, LEFT = 2, UP = 4 };

static unsigned edge(const float *p, ptrdiff_t r, ptrdiff_t s)
{
    float e = *p, f = p[r], h = p[s];
    if (e == f || e == h) return 0; /* CORNER_A */
    float b = p[-s], d = p[-r], i = p[r+s], c = p[r-s], g = p[s-r];
    float wd1 = fabsf(e-c) + fabsf(e-g) + fabsf(i-p[2*s])
              + fabsf(i-p[2*r]) + 4*fabsf(h-f);
    float wd2 = fabsf(h-d) + fabsf(h-p[r+2*s]) + fabsf(f-p[2*r+s])
              + fabsf(f-b) + 4*fabsf(e-i);
    if (wd1 + .1f > wd2) return 0;
    unsigned rule = DIAG;
    float fg = fabsf(f-g), hc = fabsf(h-c);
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
                                    const float delta[5], const uint32_t color[5])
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

int realmrun_xbr_scale_rect(const uint8_t *src, int w, int h, uint8_t *dst,
                             int factor, int rx, int ry, int rw, int rh)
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
    float luma_stack[4096];
    if ((size_t)pitch > SIZE_MAX / sizeof(float) / (size_t)rows) return 0;
    size_t count = (size_t)pitch * (size_t)rows;
    float *luma = count <= 4096 ? luma_stack : malloc(count * sizeof *luma);
    if (!luma) return 0;
    for (ptrdiff_t j = 0; j < rows; ++j) {
        size_t row = (size_t)clamp(y0+j-2, h)*w;
        for (ptrdiff_t i = 0; i < pitch; ++i) {
            const uint8_t *rgb = src + 4*(row + clamp(x0+i-2, w));
            luma[j*pitch+i] = (.2126f*rgb[0] + .7152f*rgb[1] + .0722f*rgb[2])/255;
        }
    }

    unsigned masks[9][4];
    line_masks(masks, factor);
    const ptrdiff_t offsets[] = {1, -pitch, -1, pitch};
    const ptrdiff_t pixels[] = {1, -w, -1, w};
    size_t stride = 4*(size_t)w*factor;
    for (int y = y0; y < y1; ++y) {
        for (int x = x0; x < x1; ++x) {
            const float *p = luma + (y-y0+2L)*pitch + (x-x0+2L);
            float e = *p;
            const uint8_t *rgb = src + 4*((size_t)y*w+x);
            uint8_t *out = dst + (size_t)y*factor*stride + 4*(size_t)x*factor;
            if (e == p[1] && e == p[-1] && e == p[pitch] && e == p[-pitch]) {
                uint32_t px = xbr_pack_opaque(rgb);
                for (int row = 0; row < factor; ++row) {
                    uint8_t *out_row = out + (size_t)row*stride;
                    xbr_store_rgba(out_row, px);
                    xbr_store_rgba(out_row + 4, px);
                    if (factor == 3) xbr_store_rgba(out_row + 8, px);
                }
                continue;
            }

            uint32_t color[5] = {xbr_pack_opaque(rgb)};
            float delta[5] = {0};
            unsigned rule[4];
            for (int k = 0; k < 4; ++k) {
                int next = (k+3)&3;
                ptrdiff_t r = offsets[k], s = offsets[next];
                rule[k] = edge(p, r, s);
                if (!rule[k]) continue;
                float dr = fabsf(e - p[r]), ds = fabsf(e - p[s]);
                int pick = dr <= ds ? k : next;
                delta[k+1] = dr <= ds ? dr : ds;
                /* CORNER_A rejects outward samples at clamped edges. */
                color[k+1] = xbr_pack_opaque(rgb + 4*pixels[pick]);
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
    if (luma != luma_stack) free(luma);
    return 1;
}

int realmrun_xbr_scale(const uint8_t *src, int w, int h, uint8_t *dst, int factor)
{
    return realmrun_xbr_scale_rect(src, w, h, dst, factor, 0, 0, w, h);
}
