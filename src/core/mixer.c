/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "mixer.h"

#include <string.h>

#define PHASE_FRAC_BITS 16
#define PHASE_ONE       ((uint64_t)1 << PHASE_FRAC_BITS)

static int clamp_vol(int v)
{
    if (v < 0) return 0;
    if (v > REALMRUN_VOL_UNITY) return REALMRUN_VOL_UNITY;
    return v;
}

static int16_t sat16(int32_t v)
{
    if (v > 32767) return 32767;
    if (v < -32768) return -32768;
    return (int16_t)v;
}

realmrun_err realmrun_sound_from_wav(const realmrun_wav *wav, realmrun_sound *out)
{
    if (!wav || !out) return REALMRUN_E_INVALID;
    memset(out, 0, sizeof(*out));

    if (wav->channels != 1 && wav->channels != 2) return REALMRUN_E_UNSUPPORTED;
    if (wav->bits_per_sample != 8 && wav->bits_per_sample != 16) return REALMRUN_E_UNSUPPORTED;
    if (wav->sample_rate == 0) return REALMRUN_E_UNSUPPORTED;

    size_t frame_bytes = (size_t)wav->channels * (wav->bits_per_sample / 8);
    out->pcm = wav->data;
    out->frames = frame_bytes ? wav->data_len / frame_bytes : 0;
    out->sample_rate = wav->sample_rate;
    out->channels = wav->channels;
    out->bits = wav->bits_per_sample;
    return REALMRUN_OK;
}

void realmrun_mixer_init(realmrun_mixer *m, uint32_t device_rate, int voice_count)
{
    memset(m, 0, sizeof(*m));
    if (voice_count <= 0) voice_count = REALMRUN_MIXER_DEF_VOICES;
    if (voice_count > REALMRUN_MIXER_MAX_VOICES) voice_count = REALMRUN_MIXER_MAX_VOICES;
    m->voice_count = voice_count;
    m->device_rate = device_rate ? device_rate : 44100;
    m->master_vol = REALMRUN_VOL_UNITY;
    m->sfx_vol = REALMRUN_VOL_UNITY;
    m->music_vol = REALMRUN_VOL_UNITY;
    m->seq = 1;
    m->paused = 0;
    m->audio_mode = REALMRUN_AUDIO_CLASSIC;
    realmrun_audio_dsp_init(&m->dsp, m->device_rate);
}

void realmrun_mixer_set_audio_mode(realmrun_mixer *m, int mode)
{
    if (!m) return;
    if (mode < 0) mode = 0;
    if (mode >= REALMRUN_AUDIO_MODE_COUNT) mode = REALMRUN_AUDIO_MODE_COUNT - 1;
    m->audio_mode = mode;
    if (mode == REALMRUN_AUDIO_CLASSIC && m->device_rate) {
        for (int i = 0; i < m->voice_count; i++) {
            if (m->voices[i].active && m->voices[i].snd.sample_rate) {
                m->voices[i].step = ((uint64_t)m->voices[i].snd.sample_rate << PHASE_FRAC_BITS) / m->device_rate;
                if (m->voices[i].step == 0) m->voices[i].step = 1;
            }
        }
    }
    realmrun_audio_dsp_set_mode(&m->dsp, mode);
}

void realmrun_mixer_set_master(realmrun_mixer *m, int vol) { m->master_vol = clamp_vol(vol); }
void realmrun_mixer_set_sfx(realmrun_mixer *m, int vol)    { m->sfx_vol = clamp_vol(vol); }
void realmrun_mixer_set_music(realmrun_mixer *m, int vol)  { m->music_vol = clamp_vol(vol); }

void realmrun_mixer_set_paused(realmrun_mixer *m, int paused) { m->paused = paused ? 1 : 0; }

/* Picks a voice to (re)use: first inactive slot, else the oldest active one
 * (lowest play sequence) - simple, predictable voice stealing. */
static int pick_voice(realmrun_mixer *m)
{
    int best = -1;
    uint32_t best_seq = 0;
    for (int i = 0; i < m->voice_count; i++) {
        if (!m->voices[i].active) return i;
        if (best < 0 || m->voices[i].seq < best_seq) {
            best = i;
            best_seq = m->voices[i].seq;
        }
    }
    return best;
}

int realmrun_mixer_play_ex(realmrun_mixer *m, const realmrun_sound *snd,
                           const realmrun_mixer_play_params *params)
{
    const realmrun_mixer_play_params defaults = {REALMRUN_VOL_UNITY, 0, 0, 256, 128, 0};
    if (!params) params = &defaults;
    if (!m || m->voice_count <= 0 || !m->device_rate || !snd || !snd->pcm || snd->frames == 0) return -1;
    if (snd->sample_rate == 0) return -1;

    int pitch = (m->audio_mode == REALMRUN_AUDIO_CLASSIC || !params->pitch_q8) ? 256 : params->pitch_q8;
    if (pitch < 224) pitch = 224;
    if (pitch > 288) pitch = 288;
    int pan = params->pan;
    if (pan < -128) pan = -128;
    if (pan > 127) pan = 127;
    int send = params->reverb_send;
    if (send < 0) send = 0;
    if (send > 255) send = 255;

    int idx = pick_voice(m);
    if (idx < 0) return -1;

    realmrun_mixer_voice *v = &m->voices[idx];
    v->snd = *snd;
    v->phase = 0;
    v->step = (((uint64_t)snd->sample_rate * (uint64_t)pitch) << (PHASE_FRAC_BITS - 8)) / m->device_rate;
    if (v->step == 0) v->step = 1; /* never stall on an absurd rate ratio */
    v->vol = clamp_vol(params->vol);
    v->seq = m->seq++;
    v->active = 1;
    v->loop = params->loop ? 1 : 0;
    v->pan = (int16_t)pan;
    v->reverb_send = (uint8_t)send;
    v->duck_music = params->duck_music ? 1 : 0;
    v->low_rate = (snd->bits == 8 || snd->sample_rate <= 16000) ? 1 : 0;
    v->lpf_l = v->lpf_r = 0;
    return idx;
}

int realmrun_mixer_play(realmrun_mixer *m, const realmrun_sound *snd, int vol, int loop)
{
    const realmrun_mixer_play_params params = {vol, loop, 0, 256, 128, 0};
    return realmrun_mixer_play_ex(m, snd, &params);
}

void realmrun_mixer_stop(realmrun_mixer *m, int voice)
{
    if (voice >= 0 && voice < m->voice_count) m->voices[voice].active = 0;
}

void realmrun_mixer_stop_all(realmrun_mixer *m)
{
    for (int i = 0; i < m->voice_count; i++) m->voices[i].active = 0;
    realmrun_audio_dsp_reset(&m->dsp);
}

int realmrun_mixer_voice_active(const realmrun_mixer *m, int voice)
{
    if (voice < 0 || voice >= m->voice_count) return 0;
    return m->voices[voice].active;
}

int realmrun_mixer_active_count(const realmrun_mixer *m)
{
    int n = 0;
    for (int i = 0; i < m->voice_count; i++) n += m->voices[i].active;
    return n;
}

/* Reads one source channel of frame `index` as a signed 16-bit sample.
 * 8-bit is unsigned (centre 128) -> scaled up to the 16-bit range. */
static int32_t sample_at(const realmrun_sound *s, uint64_t index, int channel)
{
    if (s->channels == 1) channel = 0;
    size_t stride = s->channels;
    if (s->bits == 16) {
        const uint8_t *p = s->pcm + (index * stride + (size_t)channel) * 2;
        return (int16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
    }
    /* 8-bit unsigned PCM */
    const uint8_t *p = s->pcm + index * stride + (size_t)channel;
    return ((int32_t)p[0] - 128) * 256;
}

/* Linearly-interpolated sample for a Q16 phase within the source, clamping
 * the upper neighbour at the last frame so we never read past the buffer. */
static int32_t interp(const realmrun_sound *s, uint64_t phase, int channel)
{
    uint64_t i = phase >> PHASE_FRAC_BITS;
    uint32_t frac = (uint32_t)(phase & (PHASE_ONE - 1));
    uint64_t j = i + 1;
    if (j >= s->frames) j = s->frames - 1;
    int32_t a = sample_at(s, i, channel);
    int32_t b = sample_at(s, j, channel);
    return a + (int32_t)(((int64_t)(b - a) * frac) >> PHASE_FRAC_BITS);
}

void realmrun_mixer_render(realmrun_mixer *m, const int16_t *music, size_t music_frames,
                           int16_t *out, size_t frames)
{
    memset(out, 0, frames * 2 * sizeof(int16_t));
    if (m->paused) return;

    int sfx_master = (m->sfx_vol * m->master_vol) >> 8;      /* 0..UNITY */
    int music_master = (m->music_vol * m->master_vol) >> 8;  /* 0..UNITY */

    for (size_t f = 0; f < frames; f++) {
        int32_t acc_l = 0, acc_r = 0;
        int32_t wet_l = 0, wet_r = 0;
        int any_duck = 0;

        for (int vi = 0; vi < m->voice_count; vi++) {
            realmrun_mixer_voice *v = &m->voices[vi];
            if (!v->active) continue;

            uint64_t span = (uint64_t)v->snd.frames << PHASE_FRAC_BITS;
            uint64_t phase = v->phase + (uint64_t)f * v->step;
            if (v->loop) {
                phase %= span;
            } else if (phase >= span) {
                continue; /* this voice has run out before this frame */
            }

            int32_t l = interp(&v->snd, phase, 0);
            int32_t r = (v->snd.channels == 2) ? interp(&v->snd, phase, 1) : l;
            int g = (v->vol * sfx_master) >> 8; /* 0..UNITY */
            if (m->audio_mode == REALMRUN_AUDIO_CLASSIC) {
                acc_l += (l * g) >> 8;
                acc_r += (r * g) >> 8;
            } else {
                if (v->low_rate) {
                    int alpha = m->device_rate <= 24000 ? 200 : 140;
                    v->lpf_l += ((l - v->lpf_l) * alpha) >> 8;
                    v->lpf_r += ((r - v->lpf_r) * alpha) >> 8;
                    l = v->lpf_l; r = v->lpf_r;
                }
                int pan_l = v->pan <= 0 ? 256 : 256 - v->pan;
                int pan_r = v->pan >= 0 ? 256 : 256 + v->pan;
                int32_t pl = (((l * v->vol) >> 8) * pan_l) >> 8;
                int32_t pr = (((r * v->vol) >> 8) * pan_r) >> 8;
                acc_l += (pl * sfx_master) >> 8;
                acc_r += (pr * sfx_master) >> 8;
                if (g > 0) {
                    wet_l += (pl * v->reverb_send) >> 8;
                    wet_r += (pr * v->reverb_send) >> 8;
                }
                if (g > 0 && v->duck_music) any_duck = 1;
            }
        }

        int duck_q8 = 256;
        if (m->audio_mode != REALMRUN_AUDIO_CLASSIC) {
            int32_t rev_l, rev_r;
            realmrun_audio_dsp_process_reverb(&m->dsp, wet_l, wet_r, &rev_l, &rev_r);
            acc_l += (rev_l * sfx_master) >> 8;
            acc_r += (rev_r * sfx_master) >> 8;
            duck_q8 = realmrun_audio_dsp_duck_step(&m->dsp, any_duck);
        }
        if (music && f < music_frames) {
            int32_t ml = ((int32_t)music[f * 2 + 0] * music_master) >> 8;
            int32_t mr = ((int32_t)music[f * 2 + 1] * music_master) >> 8;
            acc_l += (ml * duck_q8) >> 8;
            acc_r += (mr * duck_q8) >> 8;
        }

        out[f * 2 + 0] = m->audio_mode == REALMRUN_AUDIO_CLASSIC ? sat16(acc_l) : realmrun_audio_dsp_limit16(acc_l);
        out[f * 2 + 1] = m->audio_mode == REALMRUN_AUDIO_CLASSIC ? sat16(acc_r) : realmrun_audio_dsp_limit16(acc_r);
    }

    /* Advance / retire voices once, after the block. */
    for (int vi = 0; vi < m->voice_count; vi++) {
        realmrun_mixer_voice *v = &m->voices[vi];
        if (!v->active) continue;
        uint64_t span = (uint64_t)v->snd.frames << PHASE_FRAC_BITS;
        v->phase += (uint64_t)frames * v->step;
        if (v->loop) {
            if (span) v->phase %= span;
        } else if (v->phase >= span) {
            v->active = 0;
        }
    }
}
