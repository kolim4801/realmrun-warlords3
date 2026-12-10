/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "wav.h"

#include <string.h>

static uint32_t read_u32le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint16_t read_u16le(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

static int id_is(const uint8_t *p, const char *tag)
{
    return memcmp(p, tag, 4) == 0;
}

realmrun_err realmrun_wav_parse(const uint8_t *data, size_t len, realmrun_wav *out)
{
    if (!data || !out) return REALMRUN_E_INVALID;
    memset(out, 0, sizeof(*out));

    if (len < 12) return REALMRUN_E_TRUNCATED;
    if (!id_is(data, "RIFF")) return REALMRUN_E_INVALID;
    if (!id_is(data + 8, "WAVE")) return REALMRUN_E_INVALID;

    int have_fmt = 0;
    int have_data = 0;
    size_t pos = 12;

    while (pos + 8 <= len) {
        const uint8_t *chunk_id = data + pos;
        uint32_t chunk_size = read_u32le(data + pos + 4);
        size_t chunk_data_start = pos + 8;

        if (chunk_data_start + chunk_size > len) return REALMRUN_E_TRUNCATED;

        if (id_is(chunk_id, "fmt ")) {
            if (chunk_size < 16) return REALMRUN_E_INVALID;
            const uint8_t *f = data + chunk_data_start;
            out->format_tag = read_u16le(f + 0);
            out->channels = read_u16le(f + 2);
            out->sample_rate = read_u32le(f + 4);
            out->byte_rate = read_u32le(f + 8);
            out->block_align = read_u16le(f + 12);
            out->bits_per_sample = read_u16le(f + 14);
            have_fmt = 1;
            if (out->format_tag != 1) return REALMRUN_E_UNSUPPORTED;
        } else if (id_is(chunk_id, "data")) {
            out->data = data + chunk_data_start;
            out->data_len = chunk_size;
            have_data = 1;
        }
        /* unknown chunks (e.g. "fact") are skipped by size, not interpreted */

        pos = chunk_data_start + chunk_size;
        if ((chunk_size & 1) != 0) pos += 1; /* RIFF word-alignment padding */
    }

    if (!have_fmt || !have_data) return REALMRUN_E_INVALID;
    return REALMRUN_OK;
}
