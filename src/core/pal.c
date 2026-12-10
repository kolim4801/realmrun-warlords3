/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "pal.h"

#include <stdlib.h>
#include <string.h>

#define PAL_RGB_BLOCK_SIZE 768

realmrun_err realmrun_pal_decode(const uint8_t *data, size_t len, realmrun_pal *out)
{
    if (!data || !out) return REALMRUN_E_INVALID;
    memset(out, 0, sizeof(*out));

    if (len < PAL_RGB_BLOCK_SIZE) return REALMRUN_E_TRUNCATED;

    for (size_t i = 0; i < PAL_RGB_BLOCK_SIZE; i++) {
        uint8_t v = data[i] & 0x3F; /* 6-bit VGA DAC value */
        out->rgb[i] = (uint8_t)((v << 2) | (v >> 4));
    }

    size_t trailing_len = len - PAL_RGB_BLOCK_SIZE;
    if (trailing_len > 0) {
        uint8_t *trailing = malloc(trailing_len);
        if (!trailing) return REALMRUN_E_NOMEM;
        memcpy(trailing, data + PAL_RGB_BLOCK_SIZE, trailing_len);
        out->trailing = trailing;
        out->trailing_len = trailing_len;
    }

    return REALMRUN_OK;
}

void realmrun_pal_free(realmrun_pal *pal)
{
    if (!pal) return;
    free(pal->trailing);
    pal->trailing = NULL;
    pal->trailing_len = 0;
}
