/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_OGG_H
#define REALMRUN_OGG_H

#include <stddef.h>
#include <stdint.h>
#include "error.h"

/* Hook only (docs/FORMATS.md S-M1-01): detects an Ogg page + Vorbis
 * identification header and reports its parameters. No audio is decoded -
 * see realmrun_ogg_decoder below. */
typedef struct {
    uint32_t vorbis_version;
    uint8_t channels;
    uint32_t sample_rate;
    uint32_t bitrate_maximum;
    uint32_t bitrate_nominal;
    uint32_t bitrate_minimum;
    uint8_t blocksize_0; /* log2 of the short block size */
    uint8_t blocksize_1; /* log2 of the long block size */
} realmrun_ogg_info;

/* Parses just the first Ogg page's Vorbis identification packet. Returns
 * REALMRUN_E_UNSUPPORTED if the stream isn't Ogg/Vorbis (e.g. a chained or
 * multiplexed stream, or a non-Vorbis codec) - detection only, never a decode
 * failure. */
realmrun_err realmrun_ogg_probe(const uint8_t *data, size_t len, realmrun_ogg_info *out);

/* Function-pointer decoder interface. No implementation ships (D-012: no
 * third-party code vendored); every entry point returns
 * REALMRUN_E_UNSUPPORTED. A future decoder (e.g. a dynamically linked
 * libvorbis) can be plugged in here without changing callers. */
typedef struct realmrun_ogg_stream realmrun_ogg_stream;

typedef struct {
    realmrun_err (*open)(const uint8_t *data, size_t len, realmrun_ogg_stream **out_stream);
    realmrun_err (*read)(realmrun_ogg_stream *stream, int16_t *pcm_out, size_t max_samples,
                          size_t *out_samples);
    void (*close)(realmrun_ogg_stream *stream);
} realmrun_ogg_decoder;

const realmrun_ogg_decoder *realmrun_ogg_get_decoder(void);

#endif
