/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_AUDIO_DSP_H
#define REALMRUN_AUDIO_DSP_H

#include <stdint.h>
#include "options.h"

typedef struct {
    uint32_t pos, len;
    int32_t filter_store;
} realmrun_audio_comb;

typedef struct {
    uint32_t pos, len;
} realmrun_audio_allpass;

typedef struct {
    uint32_t device_rate;
    int mode;
    uint32_t tail_frames;
    int32_t duck_q8;
    int32_t duck_q16;
    realmrun_audio_comb comb[2][4];
    realmrun_audio_allpass allpass[2][2];
    int16_t comb_buf[9966];
    int16_t allpass_buf[2040];
} realmrun_audio_dsp;

void realmrun_audio_dsp_init(realmrun_audio_dsp *dsp, uint32_t device_rate);
void realmrun_audio_dsp_reset(realmrun_audio_dsp *dsp);
void realmrun_audio_dsp_set_mode(realmrun_audio_dsp *dsp, int mode);
void realmrun_audio_dsp_process_reverb(realmrun_audio_dsp *dsp, int32_t in_l,
                                      int32_t in_r, int32_t *out_l, int32_t *out_r);
int32_t realmrun_audio_dsp_duck_step(realmrun_audio_dsp *dsp, int duck_active);
int16_t realmrun_audio_dsp_limit16(int32_t v);

#endif
