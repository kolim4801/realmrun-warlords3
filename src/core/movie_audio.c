/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "movie_audio.h"

#include <string.h>

#define PHASE_FRAC_BITS 16
#define PHASE_ONE       ((uint64_t)1 << PHASE_FRAC_BITS)

void realmrun_movie_audio_init(realmrun_movie_audio *m, uint32_t device_rate)
{
    if (!m) return;
    memset(m, 0, sizeof *m);
    m->device_rate = device_rate ? device_rate : 44100u;
}

/* Ring push with the documented drop-oldest overflow policy (?). */
static void push(realmrun_movie_audio *m, int32_t l, int32_t r)
{
    if (m->write - m->read >= REALMRUN_MOVIE_AUDIO_CAP) {
        m->read++; /* ring full: drop the oldest buffered frame */
        m->drops++;
    }
    int16_t *slot = m->buf + (size_t)(m->write % REALMRUN_MOVIE_AUDIO_CAP) * 2;
    slot[0] = (int16_t)l;
    slot[1] = (int16_t)r;
    m->write++;
}

void realmrun_movie_audio_write(realmrun_movie_audio *m, const int16_t *samples,
                                size_t frames, unsigned rate, unsigned channels)
{
    if (!m || !samples) return;
    if (!m->device_rate) return;
    if (rate < REALMRUN_MOVIE_AUDIO_MIN_RATE || rate > 192000u ||
        (channels != 1 && channels != 2)) {
        m->discards++; /* documented validity bound (?), never a guess */
        return;
    }
    if (frames == 0) return;

    if (rate != m->src_rate) {
        /* Format change between chunks: keep buffered audio, re-anchor. (?) */
        m->src_rate = rate;
        m->pos = 0;
        m->have_prev = 0;
    }

    uint64_t step = ((uint64_t)rate << PHASE_FRAC_BITS) / m->device_rate;
    if (step == 0) step = 1; /* below MIN_RATE this cannot happen; guard */

    for (size_t k = 0; k < frames; ++k) {
        int32_t l, r;
        if (channels == 1) {
            l = r = samples[k]; /* mono: duplicate to both channels */
        } else {
            l = samples[k * 2];
            r = samples[k * 2 + 1];
        }
        if (!m->have_prev) {
            m->prev_l = l;
            m->prev_r = r;
            m->have_prev = 1;
            m->pos = 0;
            continue;
        }
        /* Emit every output frame that lies between prev and this sample.
         * step >= 1 keeps the loop finite; pos < PHASE_ONE on entry. */
        while (m->pos < PHASE_ONE) {
            uint32_t frac = (uint32_t)(m->pos & (PHASE_ONE - 1));
            int32_t l_out = m->prev_l +
                (int32_t)(((int64_t)(l - m->prev_l) * (int64_t)frac) >> PHASE_FRAC_BITS);
            int32_t r_out = m->prev_r +
                (int32_t)(((int64_t)(r - m->prev_r) * (int64_t)frac) >> PHASE_FRAC_BITS);
            push(m, l_out, r_out);
            m->pos += step;
        }
        m->pos -= PHASE_ONE; /* may stay >= PHASE_ONE: frame emits nothing */
        m->prev_l = l;
        m->prev_r = r;
    }
    m->writes++;
}

void realmrun_movie_audio_read(realmrun_movie_audio *m, int16_t *out,
                               size_t frames, size_t *out_frames)
{
    if (out_frames) *out_frames = 0;
    if (!m || !out) return;

    uint64_t avail = m->write - m->read; /* bounded by CAP */
    if (frames > avail) frames = (size_t)avail;

    size_t done = 0;
    while (done < frames) {
        size_t at = (size_t)(m->read % REALMRUN_MOVIE_AUDIO_CAP);
        size_t contig = REALMRUN_MOVIE_AUDIO_CAP - at; /* frames until wrap */
        if (contig > frames - done) contig = frames - done;
        memcpy(out + done * 2, m->buf + at * 2, contig * 2 * sizeof(int16_t));
        m->read += contig;
        done += contig;
    }
    if (out_frames) *out_frames = done;
}

void realmrun_movie_audio_flush(realmrun_movie_audio *m)
{
    if (!m) return;
    m->read = m->write = 0;
    m->pos = 0;
    m->have_prev = 0;
    m->src_rate = 0;
}
