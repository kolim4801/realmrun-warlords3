#include "platform/xbr_cpu.h"
#include <assert.h>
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

int main(void)
{
    for (int factor = 2; factor <= 3; ++factor) {
        check(1, 1, factor);
        check(1, 7, factor);
        check(9, 1, factor);
        check(11, 9, factor);
    }
    puts("xbr_cpu: OK");
}
