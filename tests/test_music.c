/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "test_util.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../src/core/music.h"
#include "../src/core/vfs.h"

/* The CD-track -> MUSIC/TrackNN.ogg map and the graceful-stub paths are tested
 * unconditionally. The streamed-decode block below is compiled only when the
 * vorbis encoder was found at build time (tests/CMakeLists.txt); it synthesises
 * a tiny OGG at test time (no binary audio committed, D-006) and streams it
 * through the real libvorbisfile decoder. */

static void test_track_map(void)
{
    char buf[64];
    CHECK(realmrun_music_track_path(1, buf, sizeof buf) == REALMRUN_OK);
    CHECK(strcmp(buf, "MUSIC/Track01.ogg") == 0);
    CHECK(realmrun_music_track_path(9, buf, sizeof buf) == REALMRUN_OK);
    CHECK(strcmp(buf, "MUSIC/Track09.ogg") == 0);
    CHECK(realmrun_music_track_path(10, buf, sizeof buf) == REALMRUN_OK);
    CHECK(strcmp(buf, "MUSIC/Track10.ogg") == 0);
    CHECK(realmrun_music_track_path(42, buf, sizeof buf) == REALMRUN_OK);
    CHECK(strcmp(buf, "MUSIC/Track42.ogg") == 0);
    CHECK(realmrun_music_track_path(99, buf, sizeof buf) == REALMRUN_OK);
    CHECK(strcmp(buf, "MUSIC/Track99.ogg") == 0);
    CHECK(realmrun_music_track_path(100, buf, sizeof buf) == REALMRUN_OK);
    CHECK(strcmp(buf, "MUSIC/Track100.ogg") == 0);   /* > 99 keeps all digits */

    /* edge numbers */
    CHECK(realmrun_music_track_path(0, buf, sizeof buf) == REALMRUN_E_INVALID);
    CHECK(realmrun_music_track_path(-5, buf, sizeof buf) == REALMRUN_E_INVALID);
    CHECK(realmrun_music_track_path(1, buf, 0) == REALMRUN_E_INVALID);
    CHECK(realmrun_music_track_path(1, NULL, sizeof buf) == REALMRUN_E_INVALID);
    /* too small to hold "MUSIC/Track01.ogg" + NUL */
    CHECK(realmrun_music_track_path(1, buf, 8) == REALMRUN_E_OVERRUN);
}

#ifdef REALMRUN_TEST_HAVE_VORBISENC
#include <math.h>
#include <ogg/ogg.h>
#include <vorbis/vorbisenc.h>
#include <vorbis/vorbisfile.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* Encode `frames` of a quiet 440 Hz tone as one logical Ogg link.
 * Standard libvorbis analysis loop (adapted from the upstream encoder example). */
static int write_ogg_link(FILE *fp, long rate, int channels, long frames, int serial)
{
    vorbis_info vi;
    vorbis_info_init(&vi);
    if (vorbis_encode_init_vbr(&vi, channels, rate, 0.1f) != 0) {
        vorbis_info_clear(&vi);
        return -1;
    }

    vorbis_comment vc;
    vorbis_comment_init(&vc);
    vorbis_dsp_state vd;
    vorbis_analysis_init(&vd, &vi);
    vorbis_block vb;
    vorbis_block_init(&vd, &vb);
    ogg_stream_state os;
    ogg_stream_init(&os, serial);

    ogg_packet h, hc, hb;
    vorbis_analysis_headerout(&vd, &vc, &h, &hc, &hb);
    ogg_stream_packetin(&os, &h);
    ogg_stream_packetin(&os, &hc);
    ogg_stream_packetin(&os, &hb);

    ogg_page og;
    while (ogg_stream_flush(&os, &og)) {
        fwrite(og.header, 1, og.header_len, fp);
        fwrite(og.body, 1, og.body_len, fp);
    }

    long written = 0;
    int done = 0;
    while (!done) {
        long n = frames - written;
        if (n > 1024) n = 1024;
        if (n <= 0) {
            vorbis_analysis_wrote(&vd, 0); /* signal end of stream */
        } else {
            float **buf = vorbis_analysis_buffer(&vd, (int)n);
            for (long i = 0; i < n; i++) {
                float s = 0.25f * (float)sin(2.0 * M_PI * 440.0 * (double)(written + i) / rate);
                for (int c = 0; c < channels; c++) buf[c][i] = s;
            }
            vorbis_analysis_wrote(&vd, (int)n);
            written += n;
        }

        while (vorbis_analysis_blockout(&vd, &vb) == 1) {
            vorbis_analysis(&vb, NULL);
            vorbis_bitrate_addblock(&vb);
            ogg_packet op;
            while (vorbis_bitrate_flushpacket(&vd, &op)) {
                ogg_stream_packetin(&os, &op);
                while (ogg_stream_pageout(&os, &og)) {
                    fwrite(og.header, 1, og.header_len, fp);
                    fwrite(og.body, 1, og.body_len, fp);
                    if (ogg_page_eos(&og)) done = 1;
                }
            }
        }
    }

    ogg_stream_clear(&os);
    vorbis_block_clear(&vb);
    vorbis_dsp_clear(&vd);
    vorbis_comment_clear(&vc);
    vorbis_info_clear(&vi);
    return 0;
}

static int make_ogg(const char *path, long rate, int channels, long frames)
{
    FILE *fp = fopen(path, "wb");
    if (!fp) return -1;
    int result = write_ogg_link(fp, rate, channels, frames, 0x5265616c /* "Real" */);
    if (fclose(fp) != 0) result = -1;
    return result;
}

/* Regression (review P2): every link must match the first link's format.
 * Distinct serials and complete EOS/header pages make real chained streams;
 * verify their metadata so malformed fixtures cannot pass as rejected chains. */
static void test_chained_formats(void)
{
    const char *path = "test_music_chain.ogg";
    const long frames = 4096;
    const struct {
        int channels[3];
        long rates[3];
        int accepted;
    } cases[] = {
        {{1, 1, 1}, {44100, 44100, 44100}, 1},
        {{2, 2, 2}, {44100, 44100, 44100}, 1},
        {{1, 2, 1}, {44100, 44100, 44100}, 0},
        {{2, 1, 2}, {44100, 44100, 44100}, 0},
        {{1, 1, 1}, {44100, 44100, 48000}, 0},
    };

    realmrun_music m;
    realmrun_music_init(&m, 44100);
    for (size_t c = 0; c < sizeof cases / sizeof cases[0]; c++) {
        FILE *fp = fopen(path, "wb");
        CHECK(fp != NULL);
        if (!fp) return;
        for (int link = 0; link < 3; link++) {
            CHECK(write_ogg_link(fp, cases[c].rates[link], cases[c].channels[link],
                                 frames, 0x5265616c + link) == 0);
        }
        CHECK(fclose(fp) == 0);

        OggVorbis_File vf;
        int opened = ov_fopen(path, &vf);
        CHECK(opened == 0);
        if (opened != 0) { remove(path); return; }
        CHECK(ov_streams(&vf) == 3);
        CHECK(ov_pcm_total(&vf, -1) == frames * 3);
        for (int link = 0; link < 3; link++) {
            vorbis_info *vi = ov_info(&vf, link);
            CHECK(vi != NULL);
            if (vi) {
                CHECK(vi->channels == cases[c].channels[link]);
                CHECK(vi->rate == cases[c].rates[link]);
            }
        }
        ov_clear(&vf);

        realmrun_err result = realmrun_music_play_path(&m, path, 1, 0);
        int16_t out[1024 * 2];
        size_t got = 99;
        if (cases[c].accepted) {
            CHECK(result == REALMRUN_OK);
            CHECK(realmrun_music_is_playing(&m) == 1);
            CHECK(realmrun_music_read(&m, out, 1024, &got) == REALMRUN_OK);
            CHECK(got == 1024);
        } else {
            CHECK(result == REALMRUN_E_INVALID);
            CHECK(realmrun_music_is_playing(&m) == 0);
            CHECK(m.decoder == NULL);
            CHECK(realmrun_music_read(&m, out, 1024, &got) == REALMRUN_OK);
            CHECK(got == 0);
        }
        realmrun_music_stop(&m);
    }
    remove(path);
}

static void test_fades(void)
{
    enum { RATE = 22050, FADE_IN = RATE * 35 / 100, FADE_OUT = RATE / 10,
           STEADY = 32, TOTAL = FADE_IN + STEADY + FADE_OUT };
    const char *path = "test_music_fade.ogg";
    CHECK(make_ogg(path, RATE, 2, TOTAL + 128) == 0);

    OggVorbis_File vf;
    int opened = ov_fopen(path, &vf);
    CHECK(opened == 0);
    if (opened != 0) {
        remove(path);
        return;
    }

    int16_t pcm[TOTAL * 2];
    const uint16_t endian = 1;
    size_t bytes = 0;
    while (bytes < sizeof(pcm)) {
        int link;
        long n = ov_read(&vf, (char *)pcm + bytes, (int)(sizeof(pcm) - bytes),
                         *(const unsigned char *)&endian == 0, 2, 1, &link);
        if (n <= 0) break;
        bytes += (size_t)n;
    }
    ov_clear(&vf);
    CHECK(bytes == sizeof(pcm));
    if (bytes != sizeof(pcm)) {
        remove(path);
        return;
    }

    const size_t fade_start = FADE_IN + STEADY;
    realmrun_music m;
    realmrun_music_init(&m, RATE);
    CHECK(realmrun_music_play_path(&m, path, 1, 1) == REALMRUN_OK);
    size_t pos = 0;
    while (pos < TOTAL) {
        if (pos == fade_start) realmrun_music_fade_out(&m, 100);
        int16_t out[257 * 2];
        size_t request = 257;
        if (pos < fade_start && request > fade_start - pos)
            request = fade_start - pos;
        size_t got = 0;
        CHECK(realmrun_music_read(&m, out, request, &got) == REALMRUN_OK);
        size_t expected = request < TOTAL - pos ? request : TOTAL - pos;
        CHECK(got == expected);
        if (got != expected) break;

        for (size_t i = 0; i < got; ++i) {
            size_t frame = pos + i;
            double gain = 1.0;
            if (frame < FADE_IN) gain = (double)frame / FADE_IN;
            if (frame >= fade_start) gain = (double)(TOTAL - frame - 1) / FADE_OUT;
            for (size_t ch = 0; ch < 2; ++ch) {
                int sample = (int)(pcm[frame * 2 + ch] * gain);
                CHECK(abs(out[i * 2 + ch] - sample) <= 1);
                if (frame == 0 || frame == TOTAL - 1) CHECK(out[i * 2 + ch] == 0);
            }
        }
        pos += got;
    }
    CHECK(pos == TOTAL);
    CHECK(!realmrun_music_is_playing(&m));
    int16_t out[2];
    size_t got = 1;
    CHECK(realmrun_music_read(&m, out, 1, &got) == REALMRUN_OK);
    CHECK(got == 0);
    realmrun_music_stop(&m);
    remove(path);
}

static void test_streamed_decode(void)
{
    CHECK(realmrun_music_available() == 1);  /* encoder present => decoder too */

    const char *path = "test_music_tone.ogg";
    const long frames = 8000;                /* ~0.18 s at 44100, several FIFOs */
    CHECK(make_ogg(path, 44100, 2, frames) == 0);

    realmrun_music m;
    realmrun_music_init(&m, 22050);          /* resample 44100 -> 22050 */

    CHECK(realmrun_music_play_path(&m, path, 5, 0) == REALMRUN_OK);
    CHECK(realmrun_music_is_playing(&m) == 1);
    CHECK(m.src_rate == 44100);
    CHECK(m.src_channels == 2);

    int16_t out[1024 * 2];
    size_t got = 0;
    realmrun_err e = realmrun_music_read(&m, out, 1024, &got);
    CHECK(e == REALMRUN_OK);
    CHECK(got > 0 && got <= 1024);
    CHECK(m.src_fill <= REALMRUN_MUSIC_SRC_CAP);  /* bounded FIFO, never the whole file */

    /* no decode while hidden (D-010/D-016): read must do zero work */
    uint64_t calls_before = m.decode_calls;
    realmrun_music_set_paused(&m, 1);
    size_t got_paused = 123;
    CHECK(realmrun_music_read(&m, out, 1024, &got_paused) == REALMRUN_OK);
    CHECK(got_paused == 0);
    CHECK(m.decode_calls == calls_before);        /* decoder was not invoked */
    realmrun_music_set_paused(&m, 0);

    /* drain to the natural end of a non-looping track */
    size_t total = got;
    int guard = 0;
    while (realmrun_music_is_playing(&m) && guard++ < 100000) {
        realmrun_music_read(&m, out, 1024, &got);
        CHECK(m.src_fill <= REALMRUN_MUSIC_SRC_CAP);
        total += got;
        if (got == 0) break;
    }
    CHECK(realmrun_music_is_playing(&m) == 0);     /* finished, stopped itself */
    /* ~frames * 22050/44100 output frames, give or take resample/decoder tail */
    CHECK(total > (size_t)(frames / 2) - 200);
    CHECK(total < (size_t)(frames / 2) + 200);

    realmrun_music_stop(&m);
    CHECK(realmrun_music_is_playing(&m) == 0);

    /* looping: still playing well past the source length */
    CHECK(realmrun_music_play_path(&m, path, 5, 1) == REALMRUN_OK);
    for (int i = 0; i < 20; i++) {
        realmrun_music_read(&m, out, 1024, &got);
        CHECK(m.src_fill <= REALMRUN_MUSIC_SRC_CAP);
    }
    CHECK(realmrun_music_is_playing(&m) == 1);      /* a loop never ends */
    realmrun_music_stop(&m);

    /* a missing real file is an IO error, not a crash */
    CHECK(realmrun_music_play_path(&m, "does_not_exist_xyz.ogg", 1, 0) == REALMRUN_E_IO);
    CHECK(realmrun_music_is_playing(&m) == 0);

    remove(path);
}

/* Regression (review P2): downsampling must not stall. When the resample step
 * advances the read cursor past a full FIFO in a single jump, the old
 * compaction guard (i0 <= src_fill) was skipped: the full FIFO could then never
 * compact, decode_append had no room to add frames, and every later read
 * returned zero frames while playing stayed true. A 48 kHz source resampled to
 * 22050 Hz (fractional step, unlike the exactly-2x case above) stalled after
 * ~1.068 s. Decode well past that point and require the track to run to its
 * natural end instead of getting stuck mid-stream. */
static void test_downsample_no_stall(void)
{
    const char *path = "test_music_48k.ogg";
    const long frames = 72000;               /* 1.5 s at 48000 Hz (> 1.068 s stall) */
    CHECK(make_ogg(path, 48000, 2, frames) == 0);

    realmrun_music m;
    realmrun_music_init(&m, 22050);          /* downsample 48000 -> 22050 */
    CHECK(realmrun_music_play_path(&m, path, 1, 0) == REALMRUN_OK);
    CHECK(m.src_rate == 48000);

    int16_t out[1024 * 2];
    size_t got = 0, total = 0;
    int zero_runs = 0, guard = 0;
    while (realmrun_music_is_playing(&m) && guard++ < 1000000) {
        realmrun_music_read(&m, out, 1024, &got);
        CHECK(m.src_fill <= REALMRUN_MUSIC_SRC_CAP);
        total += got;
        /* a persistent run of empty reads while still playing is the stall */
        if (got == 0) { if (++zero_runs > 2) break; } else zero_runs = 0;
    }
    CHECK(realmrun_music_is_playing(&m) == 0);   /* reached EOF, not a mid-stream stall */

    /* ~frames * 22050/48000 output frames (33075), far past the ~23549 stall */
    size_t expect = (size_t)(frames * 22050 / 48000);
    CHECK(total > expect - 600);
    CHECK(total < expect + 600);

    realmrun_music_stop(&m);
    remove(path);
}

#include <sys/stat.h>
#include <unistd.h>

static void test_vfs_track_lookup(void)
{
    /* Build a tiny data root with a case-mismatched MUSIC dir to prove the VFS
     * resolves "MUSIC/TrackNN.ogg" case-insensitively, then stream through it. */
    const char *root = "test_music_root";
    mkdir(root, 0777);
    char musicdir[128];
    snprintf(musicdir, sizeof musicdir, "%s/music", root);  /* lowercase on disk */
    mkdir(musicdir, 0777);

    char f2[160], f3[160];
    snprintf(f2, sizeof f2, "%s/track02.ogg", musicdir);     /* lowercase on disk */
    snprintf(f3, sizeof f3, "%s/track03.ogg", musicdir);
    CHECK(make_ogg(f2, 44100, 2, 2000) == 0);
    CHECK(make_ogg(f3, 44100, 2, 2000) == 0);

    realmrun_vfs *vfs = NULL;
    CHECK(realmrun_vfs_open(&vfs, root, NULL, NULL) == REALMRUN_OK);
    if (!vfs) return;

    realmrun_music m;
    realmrun_music_init(&m, 44100);

    /* request uses canonical "MUSIC/Track02.ogg" casing; VFS matches on disk */
    CHECK(realmrun_music_play(&m, vfs, 2, 0) == REALMRUN_OK);
    CHECK(realmrun_music_is_playing(&m) == 1);
    CHECK(m.track == 2);

    /* next advances to track 3, which also exists */
    CHECK(realmrun_music_next(&m, vfs) == REALMRUN_OK);
    CHECK(m.track == 3);
    CHECK(realmrun_music_is_playing(&m) == 1);

    /* a track with no file: NOT_FOUND, but the track number is still recorded
     * so a following _next() keeps counting up from it */
    CHECK(realmrun_music_play(&m, vfs, 50, 0) == REALMRUN_E_NOT_FOUND);
    CHECK(realmrun_music_is_playing(&m) == 0);
    CHECK(m.track == 50);
    CHECK(realmrun_music_next(&m, vfs) == REALMRUN_E_NOT_FOUND);
    CHECK(m.track == 51);

    realmrun_music_stop(&m);
    realmrun_vfs_close(vfs);
    remove(f2);
    remove(f3);
    rmdir(musicdir);
    rmdir(root);
}
#endif /* REALMRUN_TEST_HAVE_VORBISENC */

int main(void)
{
    test_track_map();

    /* These run in every build; their behaviour differs only in whether a real
     * decoder is compiled in. */
    {
        realmrun_music m;
        realmrun_music_init(&m, 44100);
        CHECK(m.device_rate == 44100);
        CHECK(realmrun_music_is_playing(&m) == 0);

        /* Reading a stopped player is a no-op regardless of the decoder. */
        int16_t out[64 * 2];
        size_t got = 99;
        CHECK(realmrun_music_read(&m, out, 64, &got) == REALMRUN_OK);
        CHECK(got == 0);

        if (!realmrun_music_available()) {
            /* graceful stub: play reports UNSUPPORTED and nothing crashes */
            realmrun_music_stop(&m);
            CHECK(realmrun_music_is_playing(&m) == 0);
        }
    }

#ifdef REALMRUN_TEST_HAVE_VORBISENC
    test_fades();
    test_streamed_decode();
    test_downsample_no_stall();
    test_chained_formats();
    test_vfs_track_lookup();
#else
    fprintf(stderr, "test_music: vorbis encoder absent at build time - "
                    "streamed-decode block skipped\n");
#endif

    TEST_EXIT();
}
