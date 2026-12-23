#pragma once
#include <stdint.h>

/* Packed RGBA8 full frames, factor 2 or 3. Rect is in source coordinates.
 * Returns 1 on success, including an empty clipped rect, or 0 on error. */
int realmrun_xbr_scale(const uint8_t *src, int w, int h, uint8_t *dst, int factor);
int realmrun_xbr_scale_rect(const uint8_t *src, int w, int h, uint8_t *dst,
                             int factor, int rx, int ry, int rw, int rh);
int realmrun_xbr_scale_indexed_rect(const uint8_t *idx_src, const uint8_t pal[768],
                                    int w, int h, uint8_t *dst, int factor,
                                    int rx, int ry, int rw, int rh);
void realmrun_xbr_free_scratch(void);
