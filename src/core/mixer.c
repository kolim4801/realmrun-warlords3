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

int realmrun_mixer_play(realmrun_mixer *m, const realmrun_sound *snd, int vol, int loop)
{
    if (m->voice_count <= 0 || !snd || !snd->pcm || snd->frames == 0) return -1;
    if (snd->sample_rate == 0) return -1;

    int idx = pick_voice(m);
    if (idx < 0) return -1;

    realmrun_mixer_voice *v = &m->voices[idx];
    v->snd = *snd;
    v->phase = 0;
    v->step = ((uint64_t)snd->sample_rate << PHASE_FRAC_BITS) / m->device_rate;
    if (v->step == 0) v->step = 1; /* never stall on an absurd rate ratio */
    v->vol = clamp_vol(vol);
    v->seq = m->seq++;
    v->active = 1;
    v->loop = loop ? 1 : 0;
    return idx;
}

void realmrun_mixer_stop(realmrun_mixer *m, int voice)
{
    if (voice >= 0 && voice < m->voice_count) m->voices[voice].active = 0;
}

void realmrun_mixer_stop_all(realmrun_mixer *m)
{
    for (int i = 0; i < m->voice_count; i++) m->voices[i].active = 0;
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

            int g = (v->vol * sfx_master) >> 8; /* 0..UNITY */
            int32_t l = interp(&v->snd, phase, 0);
            int32_t r = (v->snd.channels == 2) ? interp(&v->snd, phase, 1) : l;
            acc_l += (l * g) >> 8;
            acc_r += (r * g) >> 8;
        }

        if (music && f < music_frames) {
            acc_l += ((int32_t)music[f * 2 + 0] * music_master) >> 8;
            acc_r += ((int32_t)music[f * 2 + 1] * music_master) >> 8;
        }

        out[f * 2 + 0] = sat16(acc_l);
        out[f * 2 + 1] = sat16(acc_r);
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
