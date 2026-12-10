/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "music.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef REALMRUN_HAVE_VORBIS
#include <vorbis/vorbisfile.h>
#endif

#define PHASE_FRAC_BITS 16
#define PHASE_ONE       ((uint64_t)1 << PHASE_FRAC_BITS)

int realmrun_music_available(void)
{
#ifdef REALMRUN_HAVE_VORBIS
    return 1;
#else
    return 0;
#endif
}

realmrun_err realmrun_music_track_path(int track, char *buf, size_t cap)
{
    if (!buf || cap == 0) return REALMRUN_E_INVALID;
    if (track < 1) return REALMRUN_E_INVALID;
    int n = snprintf(buf, cap, "MUSIC/Track%02d.ogg", track);
    if (n < 0 || (size_t)n >= cap) return REALMRUN_E_OVERRUN;
    return REALMRUN_OK;
}

void realmrun_music_init(realmrun_music *m, uint32_t device_rate)
{
    memset(m, 0, sizeof(*m));
    m->device_rate = device_rate ? device_rate : 44100;
}

void realmrun_music_set_loop(realmrun_music *m, int loop) { m->loop = loop ? 1 : 0; }
void realmrun_music_set_paused(realmrun_music *m, int paused) { m->paused = paused ? 1 : 0; }
int  realmrun_music_is_playing(const realmrun_music *m) { return m->playing; }

static void close_decoder(realmrun_music *m)
{
#ifdef REALMRUN_HAVE_VORBIS
    if (m->decoder) {
        ov_clear((OggVorbis_File *)m->decoder); /* also fcloses the FILE* */
        free(m->decoder);
    }
#endif
    m->decoder = NULL;
    m->src_fill = 0;
    m->phase = 0;
    m->eof = 0;
    m->playing = 0;
    m->fade_pos = 0;
    m->fade_len = 0;
    m->fade_out_rem = 0;
    m->gain = 0.0;
    m->fade_out_step = 0.0;
}

void realmrun_music_stop(realmrun_music *m)
{
    close_decoder(m);
    m->track = 0;
}

void realmrun_music_fade_out(realmrun_music *m, unsigned ms)
{
    if (!m->playing) return;
    uint64_t frames = (uint64_t)m->device_rate * ms / 1000;
    if (frames == 0) {
        realmrun_music_stop(m);
        return;
    }

    m->fade_out_rem = frames;
    m->fade_out_step = m->gain / (double)frames;
}

realmrun_err realmrun_music_play_path(realmrun_music *m, const char *real_path, int track, int loop)
{
    close_decoder(m);
    m->track = track;
    m->loop = loop ? 1 : 0;

#ifndef REALMRUN_HAVE_VORBIS
    (void)real_path;
    return REALMRUN_E_UNSUPPORTED;
#else
    FILE *fp = fopen(real_path, "rb");
    if (!fp) return REALMRUN_E_IO;

    OggVorbis_File *vf = calloc(1, sizeof(*vf));
    if (!vf) { fclose(fp); return REALMRUN_E_NOMEM; }

    if (ov_open_callbacks(fp, vf, NULL, 0, OV_CALLBACKS_DEFAULT) < 0) {
        fclose(fp);   /* ov_open failed: it did not take ownership */
        free(vf);
        return REALMRUN_E_INVALID;
    }

    vorbis_info *vi = ov_info(vf, 0);
    if (!vi || vi->rate == 0 || vi->channels < 1) {
        ov_clear(vf);
        free(vf);
        return REALMRUN_E_INVALID;
    }

    /* The FIFO and resampler use one fixed format for the entire track.
     * Validate every logical link before decoding any audio: ov_read can
     * otherwise return a different channel count/rate at a chain boundary. */
    for (int link = 1; link < ov_streams(vf); link++) {
        vorbis_info *next = ov_info(vf, link);
        if (!next || next->rate != vi->rate || next->channels != vi->channels) {
            ov_clear(vf);
            free(vf);
            return REALMRUN_E_INVALID;
        }
    }

    m->src_rate = (uint32_t)vi->rate;
    m->src_channels = vi->channels;
    m->src_fill = 0;
    m->phase = 0;
    m->eof = 0;
    m->decoder = vf;
    m->fade_len = (uint32_t)((uint64_t)m->device_rate * 35 / 100);
    if (m->fade_len == 0) m->gain = 1.0;
    m->playing = 1;
    return REALMRUN_OK;
#endif
}

realmrun_err realmrun_music_play(realmrun_music *m, const realmrun_vfs *vfs, int track, int loop)
{
    char req[64];
    realmrun_err e = realmrun_music_track_path(track, req, sizeof req);
    if (e != REALMRUN_OK) return e;

    char real_path[1024];
    e = realmrun_vfs_resolve(vfs, req, real_path, sizeof real_path);
    if (e != REALMRUN_OK) {
        /* record the intended track so _next still works after a miss */
        close_decoder(m);
        m->track = track;
        m->loop = loop ? 1 : 0;
        return e;
    }
    return realmrun_music_play_path(m, real_path, track, loop);
}

realmrun_err realmrun_music_next(realmrun_music *m, const realmrun_vfs *vfs)
{
    return realmrun_music_play(m, vfs, m->track + 1, m->loop);
}

#ifdef REALMRUN_HAVE_VORBIS
/* Decodes native-rate stereo frames into src_buf until it is comfortably full
 * or the stream ends. One ov_read is one small chunk; the FIFO never grows
 * past REALMRUN_MUSIC_SRC_CAP, so a whole track is never resident at once. */
static void decode_append(realmrun_music *m)
{
    OggVorbis_File *vf = (OggVorbis_File *)m->decoder;

    /* 2 KiB raw => at most 1024 mono / 512 stereo frames per read; keep a
     * full chunk of headroom so we never drop frames that don't fit. */
    int empty_loops = 0;
    while (m->src_fill + 1024 <= REALMRUN_MUSIC_SRC_CAP && !m->eof) {
        char pcm[2048];
        int bitstream = 0;
        long n = ov_read(vf, pcm, (int)sizeof pcm, 0 /*LE*/, 2 /*16-bit*/, 1 /*signed*/,
                         &bitstream);
        m->decode_calls++;

        if (n == 0) { /* end of stream */
            if (m->loop && empty_loops == 0 && ov_pcm_seek(vf, 0) == 0) {
                empty_loops++;
                continue;
            }
            m->eof = 1;
            break;
        }
        empty_loops = 0;
        if (n < 0) { /* hole / corrupt packet: stop this stream */
            m->eof = 1;
            break;
        }

        size_t frames = (size_t)n / (2u * (size_t)m->src_channels);
        const int16_t *s = (const int16_t *)pcm;
        for (size_t k = 0; k < frames && m->src_fill < REALMRUN_MUSIC_SRC_CAP; k++) {
            int16_t l, r;
            if (m->src_channels == 1) {
                l = r = s[k];
            } else {
                l = s[k * (size_t)m->src_channels];
                r = s[k * (size_t)m->src_channels + 1];
            }
            m->src_buf[m->src_fill * 2 + 0] = l;
            m->src_buf[m->src_fill * 2 + 1] = r;
            m->src_fill++;
        }
    }
}
#endif

realmrun_err realmrun_music_read(realmrun_music *m, int16_t *out, size_t frames, size_t *out_frames)
{
    if (out_frames) *out_frames = 0;
    if (!out) return REALMRUN_E_INVALID;
    if (!m->playing || m->paused) return REALMRUN_OK;

#ifndef REALMRUN_HAVE_VORBIS
    (void)frames;
    return REALMRUN_E_UNSUPPORTED;
#else
    if (!m->decoder) return REALMRUN_E_UNSUPPORTED;

    uint64_t step = ((uint64_t)m->src_rate << PHASE_FRAC_BITS) / m->device_rate;
    if (step == 0) step = 1;

    size_t got = 0;
    while (got < frames) {
        size_t i0 = (size_t)(m->phase >> PHASE_FRAC_BITS);

        /* Running low: drop fully-consumed frames to the front, then refill.
         * When downsampling (step > one source frame), phase can advance i0
         * past src_fill in a single step. Drop the whole consumed FIFO in that
         * case too, subtracting the dropped span from phase so any overshoot is
         * preserved - otherwise a full FIFO can never compact and every later
         * read stalls at zero frames while playing stays true. */
        if (i0 + 1 >= m->src_fill && !m->eof) {
            size_t drop = i0 < m->src_fill ? i0 : m->src_fill;
            if (drop > 0) {
                size_t keep = m->src_fill - drop;
                memmove(m->src_buf, m->src_buf + drop * 2, keep * 2 * sizeof(int16_t));
                m->src_fill = keep;
                m->phase -= (uint64_t)drop << PHASE_FRAC_BITS;
            }
            decode_append(m);
        }

        i0 = (size_t)(m->phase >> PHASE_FRAC_BITS);
        if (i0 >= m->src_fill) {
            if (m->eof) m->playing = 0; /* non-looping track finished */
            break;
        }

        size_t i1 = i0 + 1;
        if (i1 >= m->src_fill) i1 = m->src_fill - 1; /* hold last frame at the very end */
        uint32_t frac = (uint32_t)(m->phase & (PHASE_ONE - 1));

        int32_t l0 = m->src_buf[i0 * 2 + 0], l1 = m->src_buf[i1 * 2 + 0];
        int32_t r0 = m->src_buf[i0 * 2 + 1], r1 = m->src_buf[i1 * 2 + 1];
        int32_t left = l0 + (int32_t)(((int64_t)(l1 - l0) * frac) >> PHASE_FRAC_BITS);
        int32_t right = r0 + (int32_t)(((int64_t)(r1 - r0) * frac) >> PHASE_FRAC_BITS);
        if (m->fade_out_rem > 0) {
            m->gain = m->fade_out_step * (double)--m->fade_out_rem;
            /* Keep decoder ownership as at natural EOF. */
            if (m->fade_out_rem == 0) m->playing = 0;
        } else if (m->fade_pos <= m->fade_len && m->fade_len > 0) {
            m->gain = (double)m->fade_pos++ / m->fade_len;
        }
        out[got * 2 + 0] = (int16_t)(left * m->gain);
        out[got * 2 + 1] = (int16_t)(right * m->gain);
        got++;
        m->phase += step;
        if (!m->playing) break;
    }

    if (out_frames) *out_frames = got;
    return REALMRUN_OK;
#endif
}
