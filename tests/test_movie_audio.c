/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Movie-audio bridge tests (T-M2-04/T-M2-05 follow-up, BACKLOG item 9):
 * rate conversion, mono->stereo, ring rollover/overflow (drop-oldest),
 * underrun->silence, flush, validity bounds, NULL safety and byte-identical
 * determinism. Synthetic PCM only — no game data, no SMK fixture (D-006). */
#include "test_util.h"
#include "../src/core/movie_audio.h"

#include <string.h>

static size_t drain(realmrun_movie_audio *m, int16_t *out, size_t cap)
{
    size_t n = 0;
    realmrun_movie_audio_read(m, out, cap, &n);
    return n;
}

/* Writes `count` passthrough-rate stereo frames L=start+i, R=start+i+30000. */
static void write_ramp(realmrun_movie_audio *m, int base, size_t count)
{
    int16_t chunk[512];
    for (size_t off = 0; off < count; off += sizeof chunk / 4) {
        size_t n = count - off;
        if (n > sizeof chunk / 4) n = sizeof chunk / 4;
        for (size_t i = 0; i < n; ++i) {
            chunk[i * 2] = (int16_t)(base + (int)(off + i));
            chunk[i * 2 + 1] = (int16_t)(base + (int)(off + i) + 30000);
        }
        realmrun_movie_audio_write(m, chunk, n, 44100, 2);
    }
}

static void passthrough(void)
{
    /* Identical rate, stereo: causal linear interpolation delays by one
     * source frame, so N frames yield N-1 exact copies (values 0..N-2). */
    realmrun_movie_audio m;
    realmrun_movie_audio_init(&m, 44100);
    int16_t in[8 * 2];
    for (int i = 0; i < 8; ++i) {
        in[i * 2] = (int16_t)(i * 100);
        in[i * 2 + 1] = (int16_t)(-i * 100);
    }
    realmrun_movie_audio_write(&m, in, 8, 44100, 2);
    int16_t out[8 * 2];
    memset(out, 0x7F, sizeof out);
    CHECK(drain(&m, out, 8) == 7);
    for (int i = 0; i < 7; ++i) {
        CHECK(out[i * 2] == in[i * 2] && out[i * 2 + 1] == in[i * 2 + 1]);
    }

    /* Mono is duplicated to both channels. */
    realmrun_movie_audio_flush(&m);
    int16_t mono[5] = {0, 1234, 2468, 3702, -3702};
    realmrun_movie_audio_write(&m, mono, 5, 44100, 1);
    CHECK(drain(&m, out, 5) == 4);
    for (int i = 0; i < 4; ++i) CHECK(out[i * 2] == mono[i] && out[i * 2 + 1] == mono[i]);

    /* Stereo channels stay distinct. */
    realmrun_movie_audio_flush(&m);
    int16_t st[2 * 2] = {7, 10007, 8, 10008};
    realmrun_movie_audio_write(&m, st, 2, 44100, 2);
    CHECK(drain(&m, out, 2) == 1);
    CHECK(out[0] == 7 && out[1] == 10007);
}

static void resample(void)
{
    int16_t out[64 * 2];

    /* 22050 -> 44100 mono [0,1000,0,1000]: exact halves, mono duplicated. */
    realmrun_movie_audio up;
    realmrun_movie_audio_init(&up, 44100);
    int16_t in[4] = {0, 1000, 0, 1000};
    realmrun_movie_audio_write(&up, in, 4, 22050, 1);
    CHECK(drain(&up, out, 64) == 6);
    static const int16_t want[6] = {0, 500, 1000, 500, 0, 500};
    for (int i = 0; i < 6; ++i) CHECK(out[i * 2] == want[i] && out[i * 2 + 1] == want[i]);

    /* 44100 -> 22050 mono [0,1000,2000,3000]: deterministic decimation
     * (every other frame, anchored at the first). */
    realmrun_movie_audio down;
    realmrun_movie_audio_init(&down, 22050);
    int16_t din[4] = {0, 1000, 2000, 3000};
    realmrun_movie_audio_write(&down, din, 4, 44100, 1);
    CHECK(drain(&down, out, 64) == 2);
    CHECK(out[0] == 0 && out[1] == 0 && out[2] == 2000 && out[3] == 2000);

    /* Validity bounds (?): 1000 and 192000 Hz accepted, 999 rejected. */
    realmrun_movie_audio edge;
    realmrun_movie_audio_init(&edge, 44100);
    int16_t two[2] = {0, 1000};
    realmrun_movie_audio_write(&edge, two, 2, 999, 1);
    CHECK(edge.discards == 1 && drain(&edge, out, 64) == 0);
    realmrun_movie_audio_write(&edge, two, 2, 1000, 1);
    CHECK(drain(&edge, out, 64) == 45); /* 44.1 outputs per source frame */
    CHECK(out[0] == 0 && out[2] == (int16_t)((1000 * 1486) >> 16));

    realmrun_movie_audio_flush(&edge);
    int16_t tri[3] = {0, 30000, -30000};
    realmrun_movie_audio_write(&edge, tri, 3, 192000, 1);
    CHECK(drain(&edge, out, 64) == 1 && out[0] == 0 && out[1] == 0);
    realmrun_movie_audio_write(&edge, tri, 3, 192001, 1);
    realmrun_movie_audio_write(&edge, tri, 3, 0, 1);
    realmrun_movie_audio_write(&edge, tri, 3, 44100, 0);
    realmrun_movie_audio_write(&edge, tri, 3, 44100, 3);
    CHECK(edge.discards == 5 && drain(&edge, out, 64) == 0);
}

static void ring_bounds(void)
{
    int16_t *out = malloc(REALMRUN_MOVIE_AUDIO_CAP * 2 * sizeof(int16_t));
    CHECK(out != NULL);
    if (!out) return;

    /* Overflow: CAP+16 written frames push CAP-1 out; the oldest 15 of
     * those are dropped (drop-oldest ?) and the newest CAP survive. */
    realmrun_movie_audio m;
    realmrun_movie_audio_init(&m, 44100);
    write_ramp(&m, 0, REALMRUN_MOVIE_AUDIO_CAP + 16);
    CHECK(m.drops == 15);
    CHECK(drain(&m, out, REALMRUN_MOVIE_AUDIO_CAP) == REALMRUN_MOVIE_AUDIO_CAP);
    CHECK(out[0] == 15 && out[1] == 15 + 30000); /* oldest survivor */
    CHECK(out[(REALMRUN_MOVIE_AUDIO_CAP - 1) * 2] == (int16_t)(REALMRUN_MOVIE_AUDIO_CAP + 14));
    CHECK(out[(REALMRUN_MOVIE_AUDIO_CAP - 1) * 2 + 1] == (int16_t)(REALMRUN_MOVIE_AUDIO_CAP + 14 + 30000));

    /* Rollover: partial read, then writes that wrap the ring keep the
     * stream contiguous (the last written frame is still interpolating). */
    realmrun_movie_audio_flush(&m);
    write_ramp(&m, 0, 8000);
    CHECK(drain(&m, out, REALMRUN_MOVIE_AUDIO_CAP) == 7999);
    CHECK(out[0] == 0 && out[7998 * 2] == 7998);
    write_ramp(&m, 8000, 4000); /* slots wrap at 8192 */
    CHECK(drain(&m, out, REALMRUN_MOVIE_AUDIO_CAP) == 4000);
    CHECK(out[0] == 7999 && out[3999 * 2] == 11998);
    CHECK(out[3999 * 2 + 1] == (int16_t)(11998 + 30000));

    /* Underrun -> silence: an empty ring returns 0 frames and the caller's
     * buffer is untouched. */
    memset(out, 0x5A, 64 * 2 * sizeof(int16_t));
    size_t got = drain(&m, out, 64);
    CHECK(got == 0);
    for (int i = 0; i < 64 * 2; ++i) CHECK(out[i] == (int16_t)0x5A5A);

    /* Flush drops everything, then the bridge keeps working. */
    write_ramp(&m, 20000, 100);
    realmrun_movie_audio_flush(&m);
    CHECK(drain(&m, out, 64) == 0);
    write_ramp(&m, 0, 3);
    CHECK(drain(&m, out, 64) == 2 && out[0] == 0 && out[2] == 1);

    free(out);
}

static void determinism(void)
{
    /* Same chunk sequence twice -> byte-identical output, including a
     * mid-stream rate change (re-anchor) and mono/stereo mixes. */
    static const int16_t a[4] = {0, 1000, -1000, 500};
    static const int16_t b[6] = {1, 2, 3, 4, 5, 6};
    static const int16_t c[3] = {100, -200, 300};

    realmrun_movie_audio m1, m2;
    realmrun_movie_audio_init(&m1, 44100);
    realmrun_movie_audio_init(&m2, 44100);
    int16_t o1[512 * 2], o2[512 * 2];

    realmrun_movie_audio_write(&m1, a, 4, 22050, 1);
    realmrun_movie_audio_write(&m1, b, 3, 44100, 2);
    realmrun_movie_audio_write(&m1, c, 3, 192000, 1);
    realmrun_movie_audio_write(&m2, a, 4, 22050, 1);
    realmrun_movie_audio_write(&m2, b, 3, 44100, 2);
    realmrun_movie_audio_write(&m2, c, 3, 192000, 1);

    size_t n1 = drain(&m1, o1, 512), n2 = drain(&m2, o2, 512);
    CHECK(n1 == n2 && n1 > 0);
    CHECK(memcmp(o1, o2, n1 * 2 * sizeof(int16_t)) == 0);

    /* Re-feed after flush reproduces the exact same bytes. */
    realmrun_movie_audio_flush(&m1);
    realmrun_movie_audio_write(&m1, a, 4, 22050, 1);
    realmrun_movie_audio_write(&m1, b, 3, 44100, 2);
    realmrun_movie_audio_write(&m1, c, 3, 192000, 1);
    CHECK(drain(&m1, o2, 512) == n1);
    CHECK(memcmp(o1, o2, n1 * 2 * sizeof(int16_t)) == 0);
}

static void null_safety(void)
{
    int16_t buf[4] = {1, 2, 3, 4}, out[8];
    realmrun_movie_audio_init(NULL, 44100);
    realmrun_movie_audio_flush(NULL);
    realmrun_movie_audio_write(NULL, buf, 2, 44100, 2);

    realmrun_movie_audio m;
    realmrun_movie_audio_init(&m, 44100);
    realmrun_movie_audio_write(&m, NULL, 4, 44100, 2);
    realmrun_movie_audio_write(&m, buf, 0, 44100, 2);
    CHECK(m.writes == 0 && drain(&m, out, 8) == 0);
    realmrun_movie_audio_read(&m, NULL, 4, NULL);
    realmrun_movie_audio_read(NULL, out, 4, NULL);
    realmrun_movie_audio_read(NULL, NULL, 4, NULL);

    /* Zeroed (never inited, e.g. a closed device) is inert: writes no-op. */
    realmrun_movie_audio z;
    memset(&z, 0, sizeof z);
    realmrun_movie_audio_write(&z, buf, 2, 44100, 2);
    CHECK(drain(&z, out, 8) == 0);
    realmrun_movie_audio_flush(&z);
    CHECK(drain(&z, out, 8) == 0);

    /* init(0) falls back to 44100: passthrough works. */
    realmrun_movie_audio_init(&m, 0);
    realmrun_movie_audio_write(&m, buf, 2, 44100, 2);
    CHECK(drain(&m, out, 8) == 1 && out[0] == 1 && out[1] == 2);
}

int main(void)
{
    passthrough();
    resample();
    ring_bounds();
    determinism();
    null_safety();
    TEST_EXIT();
}
