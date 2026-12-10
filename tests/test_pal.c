/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "test_util.h"

#include <stdint.h>

#include "../src/core/pal.h"

int main(void)
{
    /* 768-byte block, 6-bit VGA values; verify the (v<<2)|(v>>4) expansion
     * at a few points, no trailing block. */
    {
        uint8_t data[768] = {0};
        data[0] = 0;  /* -> 0x00 */
        data[1] = 63; /* max 6-bit value -> 0xFF */
        data[2] = 32; /* 0x20 -> (0x20<<2)|(0x20>>4) = 0x80|0x02 = 0x82 */

        realmrun_pal pal;
        realmrun_err err = realmrun_pal_decode(data, sizeof(data), &pal);
        CHECK(err == REALMRUN_OK);
        if (err == REALMRUN_OK) {
            CHECK(pal.rgb[0] == 0x00);
            CHECK(pal.rgb[1] == 0xFF);
            CHECK(pal.rgb[2] == 0x82);
            CHECK(pal.trailing == NULL);
            CHECK(pal.trailing_len == 0);
            realmrun_pal_free(&pal);
        }
    }

    /* WIN.PAL-shaped: 768 RGB + 256 trailing bytes, opaque. */
    {
        uint8_t data[1024];
        for (int i = 0; i < 768; i++) data[i] = (uint8_t)(i % 64);
        for (int i = 0; i < 256; i++) data[768 + i] = (uint8_t)(i * 3);

        realmrun_pal pal;
        realmrun_err err = realmrun_pal_decode(data, sizeof(data), &pal);
        CHECK(err == REALMRUN_OK);
        if (err == REALMRUN_OK) {
            CHECK(pal.trailing_len == 256);
            CHECK(pal.trailing != NULL);
            CHECK(pal.trailing[0] == 0);
            CHECK(pal.trailing[255] == (uint8_t)(255 * 3));
            realmrun_pal_free(&pal);
        }
    }

    /* WAR3.PAL-shaped: 768 RGB + two 256-byte trailing blocks (512 total). */
    {
        uint8_t data[1280] = {0};
        realmrun_pal pal;
        realmrun_err err = realmrun_pal_decode(data, sizeof(data), &pal);
        CHECK(err == REALMRUN_OK);
        if (err == REALMRUN_OK) {
            CHECK(pal.trailing_len == 512);
            realmrun_pal_free(&pal);
        }
    }

    /* error: truncated (< 768 bytes) */
    {
        uint8_t data[100] = {0};
        realmrun_pal pal;
        realmrun_err err = realmrun_pal_decode(data, sizeof(data), &pal);
        CHECK(err == REALMRUN_E_TRUNCATED);
    }

    TEST_EXIT();
}
