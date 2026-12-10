/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_WAV_H
#define REALMRUN_WAV_H

#include <stddef.h>
#include <stdint.h>
#include "error.h"

/* Canonical RIFF/WAVE, PCM fmt (tag 1) only; tolerant of unknown chunks
 * (e.g. `fact`) and RIFF odd-chunk padding (docs/FORMATS.md S-M1-01). */
typedef struct {
    uint16_t format_tag;
    uint16_t channels;
    uint32_t sample_rate;
    uint32_t byte_rate;
    uint16_t block_align;
    uint16_t bits_per_sample;
    const uint8_t *data;  /* points into the caller's buffer; not owned */
    size_t data_len;
} realmrun_wav;

/* Parses a whole WAV file already read into memory. `data` must outlive
 * `out` (out->data aliases it). Never reads past data[len]. */
realmrun_err realmrun_wav_parse(const uint8_t *data, size_t len, realmrun_wav *out);

#endif
