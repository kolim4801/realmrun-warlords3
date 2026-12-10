/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_MOVIE_AUDIO_H
#define REALMRUN_MOVIE_AUDIO_H

#include <stddef.h>
#include <stdint.h>

/* Movie-audio bridge into the mixer's music slot (T-M2-04/T-M2-05 follow-up,
 * BACKLOG item 9). The movie backend emits native-rate interleaved s16, mono
 * or stereo, 1..192 kHz chunks on the PLAYER thread (movie.h audio sink);
 * the mixer wants device-rate interleaved-stereo s16 on the AUDIO thread.
 * This module is the SDL-free, heap-free seam between them:
 *
 *  - write() (the sink body) converts each chunk to device-rate stereo with
 *    integer-exact Q16 linear interpolation (mono is duplicated to L/R, the
 *    same fixed-point scheme as mixer.c/music.c — no float/double anywhere)
 *    and pushes it into a FIXED bounded ring. No allocation, ever.
 *  - read() (called from the device callback) is a pure copy out of that
 *    ring: no resampling, no allocation, O(frames).
 *
 * Budget (D-019, documented like REALMRUN_MUSIC_SRC_CAP): the ring holds
 * REALMRUN_MOVIE_AUDIO_CAP device-rate stereo frames = 32 KiB inside the
 * audio struct; the platform layer adds one 2048-frame (8 KiB) read scratch.
 * That is ~185 ms of 44.1 kHz audio — several Smacker video frames of
 * headroom for the one-frame-per-next() decode cadence.
 *
 * Overflow policy (?) realmrun-own choice: when the ring is full the OLDEST
 * buffered frame is dropped per pushed frame (drop-oldest) — the dropped
 * audio belongs to video already shown, so this keeps A/V roughly aligned
 * instead of delaying sound behind the picture. No values are invented.
 *
 * Validity (?) realmrun-own choice: chunks outside rate 1000..192000 Hz or
 * channels not 1/2 are discarded whole (Smacker audio is >= 4 kHz in
 * practice; the bound keeps the interpolation loop finite even for absurd
 * decoder output). A rate change between chunks re-anchors the interpolator
 * (phase reset); buffered frames are kept.
 *
 * Determinism: pure int math over caller data — feeding the same chunk
 * sequence twice yields byte-identical ring contents.
 *
 * Threading: NONE inside this module. The ring is single-producer (sink on
 * the player thread) / single-consumer (read on the audio thread); ALL calls
 * (write, read, flush) must be externally serialised — the SDL glue does
 * that with SDL_LockAudioDevice around the sink and the flush, which also
 * excludes the device callback. */

/* Bounded device-rate stereo ring, in frames (s16 stereo => 32 KiB). */
#define REALMRUN_MOVIE_AUDIO_CAP 8192

/* (?) Smallest accepted source rate; see header comment. */
#define REALMRUN_MOVIE_AUDIO_MIN_RATE 1000u

typedef struct {
    uint32_t device_rate;  /* fixed at init; 0 until then (writes no-op) */
    uint32_t src_rate;     /* rate of the stream being interpolated */
    uint64_t pos;          /* Q16 position between prev and the next frame */
    int32_t  prev_l, prev_r; /* last source frame (interpolation anchor) */
    int      have_prev;

    int16_t  buf[REALMRUN_MOVIE_AUDIO_CAP * 2]; /* device-rate stereo ring */
    uint64_t read, write; /* monotonic frame indices; fill = write - read */

    uint64_t writes, drops, discards; /* diagnostics (test/telemetry only) */
} realmrun_movie_audio;

/* Zeroes the bridge for `device_rate` Hz stereo output (0/absent -> 44100).
 * No allocation. */
void realmrun_movie_audio_init(realmrun_movie_audio *m, uint32_t device_rate);

/* Sink body: converts one native-rate chunk (interleaved s16, `channels`
 * 1..2, `rate` Hz) to device-rate stereo and pushes it into the ring.
 * NULL-safe; invalid chunks (see header) are discarded whole. */
void realmrun_movie_audio_write(realmrun_movie_audio *m, const int16_t *samples,
                                size_t frames, unsigned rate, unsigned channels);

/* Copies at most `frames` device-rate interleaved-stereo s16 frames into
 * `out`, writing the actual count to *out_frames (0 when empty — the caller
 * treats the remainder as silence). NULL-safe, no allocation. */
void realmrun_movie_audio_read(realmrun_movie_audio *m, int16_t *out,
                               size_t frames, size_t *out_frames);

/* Drops all buffered audio and resets the interpolator (EOF/skip/start of a
 * new movie): stale movie audio must never bleed into the next phase. */
void realmrun_movie_audio_flush(realmrun_movie_audio *m);

#endif
