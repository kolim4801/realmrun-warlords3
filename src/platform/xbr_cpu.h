#pragma once
#include <stddef.h>
#include <stdint.h>

/* Packed RGBA8 full frames, factor 2 or 3. Rect is in source coordinates.
 * Returns 1 on success, including an empty clipped rect, or 0 on error. */
int realmrun_xbr_scale(const uint8_t *src, int w, int h, uint8_t *dst, int factor);
int realmrun_xbr_scale_rect(const uint8_t *src, int w, int h, uint8_t *dst,
                             int factor, int rx, int ry, int rw, int rh);
int realmrun_xbr_scale_indexed_rect(const uint8_t *idx_src, const uint8_t pal[768],
                                    int w, int h, uint8_t *dst, int factor,
                                    int rx, int ry, int rw, int rh);
/* Scratch capacity is in int32_t elements; NULL requests temporary storage. */
int realmrun_xbr_scale_indexed_rect_scratch(const uint8_t *idx_src, const uint8_t pal[768],
                                            int w, int h, uint8_t *dst, int factor,
                                            int rx, int ry, int rw, int rh,
                                            int32_t *luma_buf, size_t luma_cap);
void realmrun_xbr_free_scratch(void);
