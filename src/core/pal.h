/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_PAL_H
#define REALMRUN_PAL_H

#include <stddef.h>
#include <stdint.h>
#include "error.h"

/* WAR3.PAL / WIN.PAL layout: a bare 768-byte, 256*3 RGB block (6-bit VGA DAC
 * range) optionally followed by trailing bytes of unconfirmed purpose
 * (docs/FORMATS.md S-M1-01). */
typedef struct {
    uint8_t rgb[768];     /* 256 * (R,G,B), expanded to 8-bit: (v<<2)|(v>>4) */
    uint8_t *trailing;    /* opaque, uninterpreted; owned, may be NULL if trailing_len == 0 */
    size_t trailing_len;
} realmrun_pal;

realmrun_err realmrun_pal_decode(const uint8_t *data, size_t len, realmrun_pal *out);

void realmrun_pal_free(realmrun_pal *pal);

#endif
