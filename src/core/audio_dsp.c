/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "audio_dsp.h"

#include <limits.h>
#include <stddef.h>
#include <string.h>

static const uint32_t comb_caps[2][4] = {
    {1116, 1188, 1277, 1356}, {1139, 1211, 1300, 1379}
};
static const uint32_t allpass_caps[2][2] = {
    {556, 441}, {579, 464}
};

static int16_t sat16(int32_t v)
{
    if (v > INT16_MAX) return INT16_MAX;
    if (v < INT16_MIN) return INT16_MIN;
    return (int16_t)v;
}

static uint32_t scaled_len(uint32_t cap, uint32_t rate)
{
    uint64_t len = (uint64_t)cap * rate / 44100u;
    if (len < 16) return 16;
    if (len > cap) return cap;
    return (uint32_t)len;
}

void realmrun_audio_dsp_init(realmrun_audio_dsp *dsp, uint32_t device_rate)
{
    unsigned int ch, i;
    if (!dsp) return;
    memset(dsp, 0, sizeof(*dsp));
    dsp->device_rate = device_rate;
    for (ch = 0; ch < 2; ++ch) {
        for (i = 0; i < 4; ++i)
            dsp->comb[ch][i].len = scaled_len(comb_caps[ch][i], device_rate);
        for (i = 0; i < 2; ++i)
            dsp->allpass[ch][i].len = scaled_len(allpass_caps[ch][i], device_rate);
    }
    dsp->duck_q8 = 256;
    dsp->duck_q16 = 256 * 256;
}

void realmrun_audio_dsp_reset(realmrun_audio_dsp *dsp)
{
    unsigned int ch, i;
    if (!dsp) return;
    memset(dsp->comb_buf, 0, sizeof(dsp->comb_buf));
    memset(dsp->allpass_buf, 0, sizeof(dsp->allpass_buf));
    for (ch = 0; ch < 2; ++ch) {
        for (i = 0; i < 4; ++i) {
            dsp->comb[ch][i].pos = 0;
            dsp->comb[ch][i].filter_store = 0;
        }
        for (i = 0; i < 2; ++i) dsp->allpass[ch][i].pos = 0;
    }
    dsp->tail_frames = 0;
    dsp->duck_q8 = 256;
    dsp->duck_q16 = 256 * 256;
}

void realmrun_audio_dsp_set_mode(realmrun_audio_dsp *dsp, int mode)
{
    if (!dsp) return;
    if (mode < 0) mode = 0;
    if (mode >= REALMRUN_AUDIO_MODE_COUNT) mode = REALMRUN_AUDIO_MODE_COUNT - 1;
    if (mode == 0 && dsp->mode != 0) realmrun_audio_dsp_reset(dsp);
    dsp->mode = mode;
}

void realmrun_audio_dsp_process_reverb(realmrun_audio_dsp *dsp, int32_t in_l,
                                      int32_t in_r, int32_t *out_l, int32_t *out_r)
{
    int32_t inputs[2] = {sat16(in_l), sat16(in_r)};
    int32_t outputs[2] = {0, 0};
    uint32_t comb_offset = 0, ap_offset = 0;
    unsigned int ch, i;
    int feedback, damp, wet;
    if (!dsp || dsp->mode <= 0) goto done;
    if (in_l != 0 || in_r != 0)
        dsp->tail_frames = dsp->device_rate > UINT32_MAX / 2u ? UINT32_MAX : dsp->device_rate * 2u;
    if (!dsp->tail_frames) goto done;
    --dsp->tail_frames;
    feedback = dsp->mode == REALMRUN_AUDIO_SUBTLE_HALL ? 184 : 214;
    damp = dsp->mode == REALMRUN_AUDIO_SUBTLE_HALL ? 96 : 64;
    wet = dsp->mode == REALMRUN_AUDIO_SUBTLE_HALL ? 64 : 104;
    for (ch = 0; ch < 2; ++ch) {
        int32_t sum = 0;
        for (i = 0; i < 4; ++i) {
            realmrun_audio_comb *c = &dsp->comb[ch][i];
            int16_t *buf = dsp->comb_buf + comb_offset;
            int32_t sample = buf[c->pos];
            c->filter_store = (sample * (256 - damp) + c->filter_store * damp) / 256;
            buf[c->pos] = sat16(inputs[ch] + c->filter_store * feedback / 256);
            if (++c->pos == c->len) c->pos = 0;
            sum += sample;
            comb_offset += comb_caps[ch][i];
        }
        sum /= 4;
        for (i = 0; i < 2; ++i) {
            realmrun_audio_allpass *a = &dsp->allpass[ch][i];
            int16_t *buf = dsp->allpass_buf + ap_offset;
            int32_t sample = buf[a->pos];
            int32_t input = sat16(sum);
            sum = sample - input;
            buf[a->pos] = sat16(input + sample * 128 / 256);
            if (++a->pos == a->len) a->pos = 0;
            ap_offset += allpass_caps[ch][i];
        }
        outputs[ch] = sum * wet / 256;
    }
done:
    if (out_l) *out_l = outputs[0];
    if (out_r) *out_r = outputs[1];
}

int32_t realmrun_audio_dsp_duck_step(realmrun_audio_dsp *dsp, int duck_active)
{
    uint64_t frames;
    int32_t step, target;
    if (!dsp || dsp->mode <= 0) return 256;
    frames = (uint64_t)dsp->device_rate * (duck_active ? 40u : 350u) / 1000u;
    step = frames ? (int32_t)(15360u / frames) : 15360;
    if (step < 1) step = 1;
    target = (duck_active ? 196 : 256) * 256;
    if (dsp->duck_q16 < target) {
        dsp->duck_q16 += step;
        if (dsp->duck_q16 > target) dsp->duck_q16 = target;
    } else if (dsp->duck_q16 > target) {
        dsp->duck_q16 -= step;
        if (dsp->duck_q16 < target) dsp->duck_q16 = target;
    }
    dsp->duck_q8 = dsp->duck_q16 / 256;
    return dsp->duck_q8;
}

int16_t realmrun_audio_dsp_limit16(int32_t v)
{
    int64_t magnitude = v < 0 ? -(int64_t)v : (int64_t)v;
    int32_t comp;
    int64_t over;
    if (magnitude <= 26000) return (int16_t)v;
    over = magnitude - 26000;
    comp = 26000 + (int32_t)(over * 6767 / (over + 6767));
    if (comp > 32767) comp = 32767;
    return (int16_t)(v < 0 ? -comp : comp);
}
