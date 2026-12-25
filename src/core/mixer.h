/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_MIXER_H
#define REALMRUN_MIXER_H

#include <stddef.h>
#include <stdint.h>
#include "audio_dsp.h"
#include "error.h"
#include "wav.h"

/* Pure fixed-point software mixer for sound effects (T-M2-04). No SDL, no
 * floating point, and no heap allocation in the render path - everything is
 * int math over caller-owned PCM buffers so it is deterministic and unit
 * testable (tests/test_mixer.c) and cheap enough for the D-019 reference SBC.
 *
 * The render output is always interleaved stereo signed 16-bit at the device
 * sample rate. Each voice plays an 8- or 16-bit, mono or stereo PCM sound
 * (from the WAV reader), resampled to the device rate with integer linear
 * interpolation, scaled by its own volume and the sfx + master volumes, then
 * summed with saturating (clamping) addition. An optional pre-rendered music
 * buffer (also device-rate interleaved stereo s16) is mixed in with the music
 * + master volumes - the music streaming/decoding itself lives in music.h. */

/* All volumes are fixed-point in [0, REALMRUN_VOL_UNITY]; UNITY == 1.0. */
#define REALMRUN_VOL_UNITY 256

#define REALMRUN_MIXER_MAX_VOICES   32
#define REALMRUN_MIXER_DEF_VOICES   16

/* A decoded-in-place PCM sound a voice plays. `pcm` is the raw little-endian
 * sample data (as it sits in the WAV `data` chunk) and is NOT owned - it must
 * outlive every voice playing it. 8-bit is unsigned (centre 128), 16-bit is
 * signed; channels is 1 or 2, bits is 8 or 16. */
typedef struct {
    const uint8_t *pcm;
    size_t         frames;       /* sample frames (not bytes, not samples) */
    uint32_t       sample_rate;
    uint16_t       channels;     /* 1 or 2 */
    uint16_t       bits;         /* 8 or 16 */
} realmrun_sound;

/* Fills `out` from a parsed WAV. Rejects anything the mixer can't play
 * (channels not 1/2, bits not 8/16, zero rate) with REALMRUN_E_UNSUPPORTED. */
realmrun_err realmrun_sound_from_wav(const realmrun_wav *wav, realmrun_sound *out);

typedef struct {
    realmrun_sound snd;
    uint64_t       phase;    /* Q16 position within the source, in frames */
    uint64_t       step;     /* Q16 source frames advanced per output frame */
    int            vol;      /* 0..REALMRUN_VOL_UNITY */
    uint32_t       seq;      /* play order, for oldest-first voice stealing */
    uint8_t        active;
    uint8_t        loop;
    int16_t        pan;
    uint8_t        reverb_send, duck_music, low_rate;
    int32_t        lpf_l, lpf_r;
} realmrun_mixer_voice;

typedef struct {
    realmrun_mixer_voice voices[REALMRUN_MIXER_MAX_VOICES];
    int      voice_count;    /* <= REALMRUN_MIXER_MAX_VOICES */
    uint32_t device_rate;
    int      master_vol;
    int      sfx_vol;
    int      music_vol;
    uint32_t seq;            /* monotonic play counter */
    int      paused;
    realmrun_audio_dsp dsp;
    int audio_mode;
} realmrun_mixer;

typedef struct {
    int vol, loop, pan, pitch_q8, reverb_send, duck_music;
} realmrun_mixer_play_params;

/* Initialises the mixer for `device_rate` Hz output. `voice_count` <= 0 uses
 * the default; it is clamped to REALMRUN_MIXER_MAX_VOICES. All volumes start
 * at unity and the mixer starts unpaused. No allocation. */
void realmrun_mixer_init(realmrun_mixer *m, uint32_t device_rate, int voice_count);

/* Volume setters; values are clamped to [0, UNITY]. */
void realmrun_mixer_set_master(realmrun_mixer *m, int vol);
void realmrun_mixer_set_sfx(realmrun_mixer *m, int vol);
void realmrun_mixer_set_music(realmrun_mixer *m, int vol);

/* Starts `snd` on a free voice (or steals the oldest one if all are busy) at
 * `vol`. Returns a voice handle in [0, voice_count), or -1 if the sound is
 * empty / the mixer has no voices. The handle is valid until the voice ends
 * or is reused by a later play. */
int  realmrun_mixer_play(realmrun_mixer *m, const realmrun_sound *snd, int vol, int loop);
int  realmrun_mixer_play_ex(realmrun_mixer *m, const realmrun_sound *snd,
                            const realmrun_mixer_play_params *params);
void realmrun_mixer_set_audio_mode(realmrun_mixer *m, int mode);

void realmrun_mixer_stop(realmrun_mixer *m, int voice);
void realmrun_mixer_stop_all(realmrun_mixer *m);

int  realmrun_mixer_voice_active(const realmrun_mixer *m, int voice);
int  realmrun_mixer_active_count(const realmrun_mixer *m);

void realmrun_mixer_set_paused(realmrun_mixer *m, int paused);

/* Renders `frames` interleaved-stereo s16 output frames into `out` (which
 * must hold frames*2 samples). `music` (may be NULL) is `music_frames` of
 * device-rate interleaved-stereo s16 to mix under the music volume; any
 * output frames beyond music_frames get no music. While paused this writes
 * silence and does NO work (voices do not advance, music is ignored). No
 * allocation. */
void realmrun_mixer_render(realmrun_mixer *m, const int16_t *music, size_t music_frames,
                           int16_t *out, size_t frames);

#endif
