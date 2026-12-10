/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "ogg.h"

#include <string.h>

#define OGG_PAGE_HEADER_SIZE 27
#define VORBIS_IDENT_PACKET_SIZE 30

static uint32_t read_u32le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

realmrun_err realmrun_ogg_probe(const uint8_t *data, size_t len, realmrun_ogg_info *out)
{
    if (!data || !out) return REALMRUN_E_INVALID;
    memset(out, 0, sizeof(*out));

    if (len < OGG_PAGE_HEADER_SIZE) return REALMRUN_E_TRUNCATED;
    if (memcmp(data, "OggS", 4) != 0) return REALMRUN_E_INVALID;
    if (data[4] != 0) return REALMRUN_E_UNSUPPORTED; /* stream structure version */

    uint8_t page_segments = data[26];
    size_t seg_table_off = OGG_PAGE_HEADER_SIZE;
    if (len < seg_table_off + page_segments) return REALMRUN_E_TRUNCATED;

    size_t payload_off = seg_table_off + page_segments;
    size_t first_packet_len = 0;
    for (uint8_t i = 0; i < page_segments; i++) {
        uint8_t v = data[seg_table_off + i];
        first_packet_len += v;
        if (v < 255) break;
    }

    if (payload_off + first_packet_len > len) return REALMRUN_E_TRUNCATED;
    if (first_packet_len < VORBIS_IDENT_PACKET_SIZE) return REALMRUN_E_INVALID;

    const uint8_t *packet = data + payload_off;
    if (packet[0] != 1) return REALMRUN_E_UNSUPPORTED; /* not an identification header */
    if (memcmp(packet + 1, "vorbis", 6) != 0) return REALMRUN_E_UNSUPPORTED; /* not Vorbis */
    if ((packet[29] & 1) == 0) return REALMRUN_E_INVALID; /* framing bit must be set */

    out->vorbis_version = read_u32le(packet + 7);
    out->channels = packet[11];
    out->sample_rate = read_u32le(packet + 12);
    out->bitrate_maximum = read_u32le(packet + 16);
    out->bitrate_nominal = read_u32le(packet + 20);
    out->bitrate_minimum = read_u32le(packet + 24);
    out->blocksize_0 = (uint8_t)(packet[28] & 0x0F);
    out->blocksize_1 = (uint8_t)((packet[28] >> 4) & 0x0F);

    if (out->vorbis_version != 0) return REALMRUN_E_UNSUPPORTED;
    return REALMRUN_OK;
}

static realmrun_err stub_open(const uint8_t *data, size_t len, realmrun_ogg_stream **out_stream)
{
    (void)data;
    (void)len;
    if (out_stream) *out_stream = NULL;
    return REALMRUN_E_UNSUPPORTED;
}

static realmrun_err stub_read(realmrun_ogg_stream *stream, int16_t *pcm_out, size_t max_samples,
                               size_t *out_samples)
{
    (void)stream;
    (void)pcm_out;
    (void)max_samples;
    if (out_samples) *out_samples = 0;
    return REALMRUN_E_UNSUPPORTED;
}

static void stub_close(realmrun_ogg_stream *stream)
{
    (void)stream;
}

static const realmrun_ogg_decoder g_stub_decoder = {
    .open = stub_open,
    .read = stub_read,
    .close = stub_close,
};

const realmrun_ogg_decoder *realmrun_ogg_get_decoder(void)
{
    return &g_stub_decoder;
}
