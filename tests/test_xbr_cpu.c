#include "platform/xbr_cpu.h"
#include <assert.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>

static void check(int w, int h, int factor)
{
    int width = w*factor, height = h*factor;
    size_t bytes = 4*width*height;
    uint8_t src[4*w*h], guarded[bytes+2], rect[bytes];
    uint8_t *full = guarded+1;
    const uint8_t dark[] = {7, 23, 41, 255}, light[] = {241, 238, 210, 255};
    memset(guarded, 0xab, sizeof guarded);
    for (int i = 0; i < w*h; ++i) {
        memcpy(src+4*i, dark, 3);
        src[4*i+3] = 0;
    }
    int ok = realmrun_xbr_scale(src, w, h, full, factor);
    assert(ok);
    for (size_t i = 0; i < bytes; i += 4) assert(!memcmp(full+i, dark, 4));
    assert(guarded[0] == 0xab && full[bytes] == 0xab);
    if (w == 1 || h == 1) return;

    int cx = w/2, cy = h/2;
    const int corners[][2] = {{1, -1}, {-1, -1}, {1, 1}, {-1, 1}};
    for (int k = 0; k < 4; ++k) {
        int dx = corners[k][0], dy = corners[k][1];
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                const uint8_t *color = dx*(x-cx) + dy*(y-cy) > 0 ? light : dark;
                memcpy(src+4*(y*w+x), color, 4);
            }
        }
        ok = realmrun_xbr_scale(src, w, h, full, factor);
        assert(ok);
        memset(rect, 0xab, bytes);
        ok = realmrun_xbr_scale_rect(src, w, h, rect, factor, 1, 1, w-2, h-2);
        assert(ok);
        /* The centre's two light neighbours bound only this corner. */
        int tx = cx*factor + (dx > 0 ? factor-1 : 0);
        int ty = cy*factor + (dy > 0 ? factor-1 : 0);
        assert(!memcmp(full+4*(ty*width+tx), light, 4));
        assert(memcmp(full+4*(ty*width+tx), src+4*(cy*w+cx), 4));
        for (int y = 0; y < height; ++y) {
            for (int x = 0; x < width; ++x) {
                int i = 4*(y*width+x), sx = x/factor, sy = y/factor;
                assert(!memcmp(full+i, dark, 4) || !memcmp(full+i, light, 4));
                if (sx && sy && sx < w-1 && sy < h-1)
                    assert(!memcmp(rect+i, full+i, 4));
                else
                    for (int c = 0; c < 4; ++c) assert(rect[i+c] == 0xab);
            }
        }
        assert(guarded[0] == 0xab && full[bytes] == 0xab);
    }
}

static void check_strips(int w, int h, int factor)
{
    size_t bytes = 4u*(size_t)w*h*factor*factor;
    int half = h/2;
    size_t top_cap = (size_t)(w+4)*(half+4);
    size_t bottom_cap = (size_t)(w+4)*(h-half+4);
    uint8_t pal[768], idx[w*h], expected[bytes], actual[bytes];
    int32_t top[top_cap], bottom[bottom_cap];
    for (int i = 0; i < 768; ++i) pal[i] = (uint8_t)(i*73 + i/7);
    for (int i = 0; i < w*h; ++i) idx[i] = (uint8_t)(i*31 + i/w*17 + (i%w)/3);
    assert(realmrun_xbr_scale_indexed_rect(idx, pal, w, h, expected, factor, 0, 0, w, h));
    memset(actual, 0xab, bytes);
    assert(!realmrun_xbr_scale_indexed_rect_scratch(idx, pal, w, h, actual, factor,
                                                    0, 0, w, half, top, top_cap-1));
    assert(realmrun_xbr_scale_indexed_rect_scratch(idx, pal, w, h, actual, factor,
                                                   0, 0, w, half, top, top_cap));
    assert(realmrun_xbr_scale_indexed_rect_scratch(idx, pal, w, h, actual, factor,
                                                   0, half, w, h-half, bottom, bottom_cap));
    assert(!memcmp(expected, actual, bytes));
    memset(actual, 0xab, bytes);
    assert(realmrun_xbr_scale_indexed_rect_scratch(idx, pal, w, h, actual, factor,
                                                   0, 0, w, h, NULL, 0));
    assert(!memcmp(expected, actual, bytes));
}

static void check_indexed(int factor)
{
    enum { W = 79, H = 71, GUARD = 16 };
    uint8_t pal[768], idx[W*H], src[4*W*H];
    size_t bytes = 4u*W*H*factor*factor;
    uint8_t rgba_out[bytes + 2*GUARD], indexed_out[bytes + 2*GUARD];
    const int rects[][4] = {
        {0, 0, W, H}, {-7, -5, 47, 39},
        {W-23, H-19, 50, 40}, {-20, 10, 5, 7},
        {INT_MAX, INT_MAX, INT_MAX, INT_MAX}
    };
    for (int i = 0; i < 768; ++i) pal[i] = (uint8_t)(i*73 + i/7);
    for (int i = 0; i < W*H; ++i) idx[i] = (uint8_t)(i*31 + i/W*17 + (i%W)/3);
    for (int pass = 0; pass < 2; ++pass) {
        if (pass) pal[3*idx[0]] ^= 0xff;
        for (int i = 0; i < W*H; ++i) {
            memcpy(src + 4*i, pal + 3*idx[i], 3);
            src[4*i+3] = (uint8_t)i;
        }
        for (size_t r = 0; r < sizeof rects / sizeof rects[0]; ++r) {
            memset(rgba_out, 0xab, sizeof rgba_out);
            memset(indexed_out, 0xab, sizeof indexed_out);
            assert(realmrun_xbr_scale_rect(src, W, H, rgba_out + GUARD, factor,
                   rects[r][0], rects[r][1], rects[r][2], rects[r][3]));
            assert(realmrun_xbr_scale_indexed_rect(idx, pal, W, H, indexed_out + GUARD,
                   factor, rects[r][0], rects[r][1], rects[r][2], rects[r][3]));
            assert(!memcmp(rgba_out, indexed_out, sizeof rgba_out));
            for (int i = 0; i < GUARD; ++i) {
                assert(indexed_out[i] == 0xab);
                assert(indexed_out[GUARD + bytes + i] == 0xab);
            }
        }
    }
    assert(!realmrun_xbr_scale_indexed_rect(NULL, pal, W, H, indexed_out, factor, 0, 0, W, H));
    assert(!realmrun_xbr_scale_indexed_rect(idx, NULL, W, H, indexed_out, factor, 0, 0, W, H));
    assert(!realmrun_xbr_scale_indexed_rect(idx, pal, 0, H, indexed_out, factor, 0, 0, W, H));
    assert(!realmrun_xbr_scale_indexed_rect(idx, pal, W, H, NULL, factor, 0, 0, W, H));
    assert(!realmrun_xbr_scale_indexed_rect(idx, pal, W, H, indexed_out, 4, 0, 0, W, H));
    assert(!realmrun_xbr_scale_indexed_rect(idx, pal, INT_MAX, INT_MAX, indexed_out, 3, 0, 0, 1, 1));
}

int main(void)
{
    for (int factor = 2; factor <= 3; ++factor) {
        check(1, 1, factor);
        check(1, 7, factor);
        check(9, 1, factor);
        check(11, 9, factor);
        check_indexed(factor);
        check_strips(37, 29, factor);
        check_strips(64, 45, factor);
        check_strips(79, 71, factor);
    }
    realmrun_xbr_free_scratch();
    puts("xbr_cpu: OK");
}
