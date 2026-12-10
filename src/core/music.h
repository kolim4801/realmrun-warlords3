/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_MUSIC_H
#define REALMRUN_MUSIC_H

#include <stddef.h>
#include <stdint.h>
#include "error.h"
#include "vfs.h"

/* Streaming music playback (T-M2-04). The original plays CD-audio tracks; the
 * ogg-winmm shim replaces them with MUSIC/TrackNN.ogg (docs/FORMATS.md), so
 * this maps a CD track number to that file name, resolves it case-insensitively
 * through the VFS, and decodes it incrementally.
 *
 * Decoding uses the system libvorbisfile (dynamically linked, see
 * DECISIONS D-020 proposed) and is OPTIONAL: when libvorbisfile is not
 * available at build time the module compiles to graceful stubs -
 * realmrun_music_available() returns 0, play reports REALMRUN_E_UNSUPPORTED and
 * read yields silence, so sound effects keep working and nothing crashes.
 *
 * The decode is streamed in small chunks into a fixed, bounded FIFO; a whole
 * track is never decoded into RAM at once (RAM matters on the 2 GB D-019
 * reference board). Output is device-rate interleaved-stereo s16, resampled
 * from the source rate with integer linear interpolation. No heap allocation
 * happens in realmrun_music_read(); only play/stop open and close the decoder. */

/* Bounded decoded-PCM FIFO size, in source frames (stereo s16 => 16 KiB). */
#define REALMRUN_MUSIC_SRC_CAP 4096

typedef struct {
    uint32_t device_rate;
    int      loop;
    int      paused;
    int      playing;      /* a track is open and not yet finished */
    int      track;        /* current track number (for _next); 0 = none */

    uint32_t src_rate;     /* native sample rate of the open stream */
    int      src_channels; /* native channel count of the open stream */

    int16_t  src_buf[REALMRUN_MUSIC_SRC_CAP * 2]; /* decoded native-rate stereo */
    size_t   src_fill;     /* frames currently buffered */
    uint64_t phase;        /* Q16 read position within src_buf */
    int      eof;          /* decoder reached end and is not looping onward */

    uint64_t decode_calls; /* diagnostic: underlying decode invocations */

    void    *decoder;      /* opaque OggVorbis_File*, heap; NULL when idle/no lib */
    uint32_t fade_pos;
    uint32_t fade_len;
    uint64_t fade_out_rem;
    double   gain;         /* gain used on the last output frame */
    double   fade_out_step;
} realmrun_music;

/* 1 if a real decoder is compiled in, 0 if music is a graceful stub. */
int realmrun_music_available(void);

/* Maps a CD track number (>= 1) to its request path "MUSIC/TrackNN.ogg",
 * zero-padded to at least two digits (Track01, ..., Track99, Track100).
 * Returns REALMRUN_E_INVALID for track < 1, REALMRUN_E_OVERRUN if `buf` is
 * too small. The path uses '/' and is matched case-insensitively by the VFS. */
realmrun_err realmrun_music_track_path(int track, char *buf, size_t cap);

/* Zeroes the player for `device_rate` Hz stereo output. No allocation. */
void realmrun_music_init(realmrun_music *m, uint32_t device_rate);

/* Resolves CD `track` through `vfs` and starts streaming it. `loop` repeats
 * the track at end. Returns REALMRUN_E_NOT_FOUND if the file is absent,
 * REALMRUN_E_UNSUPPORTED if no decoder is compiled in (music stays stopped). */
realmrun_err realmrun_music_play(realmrun_music *m, const realmrun_vfs *vfs, int track, int loop);

/* Like _play but takes a real filesystem path directly (no VFS); `track` is
 * recorded only so _next() can advance from it. Used by tests. */
realmrun_err realmrun_music_play_path(realmrun_music *m, const char *real_path, int track, int loop);

/* Advances to the next track (current + 1), keeping the loop flag. */
realmrun_err realmrun_music_next(realmrun_music *m, const realmrun_vfs *vfs);

void realmrun_music_stop(realmrun_music *m);
/* Fade from the current gain over output frames, then stop. Zero ms stops immediately. */
void realmrun_music_fade_out(realmrun_music *m, unsigned ms);
void realmrun_music_set_loop(realmrun_music *m, int loop);

/* While paused, _read decodes nothing and returns 0 frames (D-010/D-016:
 * no music decode while the window is hidden). */
void realmrun_music_set_paused(realmrun_music *m, int paused);

int  realmrun_music_is_playing(const realmrun_music *m);

/* Fills up to `frames` device-rate interleaved-stereo s16 frames into `out`,
 * writing the actual count to *out_frames (0 while stopped/paused, or fewer
 * than requested at end of a non-looping track). Streams/decodes as needed
 * within the bounded FIFO; no allocation. */
realmrun_err realmrun_music_read(realmrun_music *m, int16_t *out, size_t frames, size_t *out_frames);

#endif
