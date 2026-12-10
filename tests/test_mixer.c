/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "test_util.h"

#include <stdint.h>
#include <string.h>

#include "../src/core/mixer.h"

/* Pack signed 16-bit samples little-endian (the mixer reads bytes p[0]|p[1]<<8,
 * so this stays correct on any endianness and under qemu-aarch64). */
static void pack16(uint8_t *dst, const int16_t *src, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        dst[i * 2 + 0] = (uint8_t)((uint16_t)src[i] & 0xFF);
        dst[i * 2 + 1] = (uint8_t)(((uint16_t)src[i] >> 8) & 0xFF);
    }
}

static realmrun_sound mono16(const uint8_t *pcm, size_t frames, uint32_t rate)
{
    realmrun_sound s = {0};
    s.pcm = pcm; s.frames = frames; s.sample_rate = rate; s.channels = 1; s.bits = 16;
    return s;
}

int main(void)
{
    /* ---- realmrun_sound_from_wav: accept 1/2 ch, 8/16 bit; reject the rest ---- */
    {
        uint8_t pcm[6] = {1, 2, 3, 4, 5, 6};
        realmrun_wav wav = {0};
        wav.channels = 1; wav.bits_per_sample = 16; wav.sample_rate = 22050;
        wav.data = pcm; wav.data_len = 6;
        realmrun_sound s;
        CHECK(realmrun_sound_from_wav(&wav, &s) == REALMRUN_OK);
        CHECK(s.frames == 3);           /* 6 bytes / (1ch * 2B) */
        CHECK(s.channels == 1);
        CHECK(s.bits == 16);
        CHECK(s.sample_rate == 22050);

        wav.channels = 2; wav.bits_per_sample = 8; wav.data_len = 6;
        CHECK(realmrun_sound_from_wav(&wav, &s) == REALMRUN_OK);
        CHECK(s.frames == 3);           /* 6 bytes / (2ch * 1B) */

        wav.channels = 3;               /* unsupported channel count */
        CHECK(realmrun_sound_from_wav(&wav, &s) == REALMRUN_E_UNSUPPORTED);
        wav.channels = 1; wav.bits_per_sample = 24;
        CHECK(realmrun_sound_from_wav(&wav, &s) == REALMRUN_E_UNSUPPORTED);
        wav.bits_per_sample = 16; wav.sample_rate = 0;
        CHECK(realmrun_sound_from_wav(&wav, &s) == REALMRUN_E_UNSUPPORTED);
        CHECK(realmrun_sound_from_wav(NULL, &s) == REALMRUN_E_INVALID);
    }

    /* ---- exact mix of two voices (same rate, unity volume -> bit-exact sum) ---- */
    {
        int16_t a[4] = {100, -200, 300, -400};
        int16_t b[4] = {10, 20, -30, 40};
        uint8_t pa[8], pb[8];
        pack16(pa, a, 4); pack16(pb, b, 4);

        realmrun_mixer m;
        realmrun_mixer_init(&m, 44100, 8);
        realmrun_sound sa = mono16(pa, 4, 44100);
        realmrun_sound sb = mono16(pb, 4, 44100);
        CHECK(realmrun_mixer_play(&m, &sa, REALMRUN_VOL_UNITY, 0) == 0);
        CHECK(realmrun_mixer_play(&m, &sb, REALMRUN_VOL_UNITY, 0) == 1);

        int16_t out[4 * 2];
        realmrun_mixer_render(&m, NULL, 0, out, 4);
        for (int f = 0; f < 4; f++) {
            int32_t want = a[f] + b[f];
            CHECK(out[f * 2 + 0] == want);  /* mono -> both channels equal */
            CHECK(out[f * 2 + 1] == want);
        }
    }

    /* ---- saturating clip on sum overflow ---- */
    {
        int16_t a[2] = {30000, -30000};
        int16_t b[2] = {20000, -20000};
        uint8_t pa[4], pb[4];
        pack16(pa, a, 2); pack16(pb, b, 2);

        realmrun_mixer m;
        realmrun_mixer_init(&m, 44100, 4);
        realmrun_sound sa = mono16(pa, 2, 44100);
        realmrun_sound sb = mono16(pb, 2, 44100);
        realmrun_mixer_play(&m, &sa, REALMRUN_VOL_UNITY, 0);
        realmrun_mixer_play(&m, &sb, REALMRUN_VOL_UNITY, 0);

        int16_t out[2 * 2];
        realmrun_mixer_render(&m, NULL, 0, out, 2);
        CHECK(out[0] == 32767);    /* 50000 clamps high */
        CHECK(out[2] == -32768);   /* -50000 clamps low */
    }

    /* ---- per-voice + master volume scaling ---- */
    {
        int16_t a[1] = {1000};
        uint8_t pa[2];
        pack16(pa, a, 1);
        realmrun_sound sa = mono16(pa, 1, 44100);

        realmrun_mixer m;
        realmrun_mixer_init(&m, 44100, 2);
        realmrun_mixer_play(&m, &sa, REALMRUN_VOL_UNITY / 2, 0);  /* 128/256 */
        int16_t out[2];
        realmrun_mixer_render(&m, NULL, 0, out, 1);
        CHECK(out[0] == 500);   /* 1000 * 0.5 */

        realmrun_mixer_init(&m, 44100, 2);
        realmrun_mixer_set_master(&m, REALMRUN_VOL_UNITY / 2);
        realmrun_mixer_play(&m, &sa, REALMRUN_VOL_UNITY, 0);
        realmrun_mixer_render(&m, NULL, 0, out, 1);
        CHECK(out[0] == 500);   /* master halves it too */
    }

    /* ---- music mixed under the music+master volume ---- */
    {
        realmrun_mixer m;
        realmrun_mixer_init(&m, 44100, 4);
        realmrun_mixer_set_music(&m, REALMRUN_VOL_UNITY / 2);
        int16_t music[2 * 2] = {2000, -2000, 400, 400};
        int16_t out[2 * 2];
        realmrun_mixer_render(&m, music, 2, out, 2);
        CHECK(out[0] == 1000);   /* 2000 * 0.5, no sfx playing */
        CHECK(out[1] == -1000);
        CHECK(out[2] == 200);
        CHECK(out[3] == 200);
    }

    /* ---- resample length: a sound plays for frames * device/src output frames ---- */
    {
        int16_t a[100];
        for (int i = 0; i < 100; i++) a[i] = (int16_t)(i - 50);
        uint8_t pa[200];
        pack16(pa, a, 100);
        int16_t out[512 * 2];

        /* downsample ratio: 22050 source into 44100 device -> ~200 frames */
        realmrun_mixer m;
        realmrun_mixer_init(&m, 44100, 2);
        realmrun_sound s = mono16(pa, 100, 22050);
        realmrun_mixer_play(&m, &s, REALMRUN_VOL_UNITY, 0);
        realmrun_mixer_render(&m, NULL, 0, out, 199);
        CHECK(realmrun_mixer_active_count(&m) == 1);   /* not done yet at 199 */
        realmrun_mixer_render(&m, NULL, 0, out, 1);
        CHECK(realmrun_mixer_active_count(&m) == 0);   /* done at 200 */

        /* upsample ratio: 44100 source into 22050 device -> ~50 frames */
        realmrun_mixer_init(&m, 22050, 2);
        realmrun_sound s2 = mono16(pa, 100, 44100);
        realmrun_mixer_play(&m, &s2, REALMRUN_VOL_UNITY, 0);
        realmrun_mixer_render(&m, NULL, 0, out, 49);
        CHECK(realmrun_mixer_active_count(&m) == 1);
        realmrun_mixer_render(&m, NULL, 0, out, 1);
        CHECK(realmrun_mixer_active_count(&m) == 0);
    }

    /* ---- voice stealing + hard voice limit ---- */
    {
        int16_t a[1] = {1};
        uint8_t pa[2];
        pack16(pa, a, 1);
        realmrun_sound s = mono16(pa, 1, 44100);

        realmrun_mixer m;
        realmrun_mixer_init(&m, 44100, 2);           /* only two voices */
        int v0 = realmrun_mixer_play(&m, &s, REALMRUN_VOL_UNITY, 1); /* loop so it stays active */
        int v1 = realmrun_mixer_play(&m, &s, REALMRUN_VOL_UNITY, 1);
        CHECK(v0 == 0 && v1 == 1);
        CHECK(realmrun_mixer_active_count(&m) == 2);
        int v2 = realmrun_mixer_play(&m, &s, REALMRUN_VOL_UNITY, 1); /* steals oldest (v0) */
        CHECK(v2 == 0);
        CHECK(realmrun_mixer_active_count(&m) == 2); /* never exceeds the limit */

        realmrun_mixer_stop(&m, 0);
        CHECK(realmrun_mixer_voice_active(&m, 0) == 0);
        CHECK(realmrun_mixer_active_count(&m) == 1);
        realmrun_mixer_stop_all(&m);
        CHECK(realmrun_mixer_active_count(&m) == 0);

        /* a single-voice mixer is valid and plays */
        realmrun_mixer z;
        realmrun_mixer_init(&z, 44100, 1);
        CHECK(realmrun_mixer_play(&z, &s, REALMRUN_VOL_UNITY, 0) == 0);
        /* an empty sound is refused on any mixer */
        realmrun_sound empty = {0};
        CHECK(realmrun_mixer_play(&m, &empty, REALMRUN_VOL_UNITY, 0) == -1);
    }

    /* ---- paused: zero output and zero work (voices do not advance) ---- */
    {
        int16_t a[8];
        for (int i = 0; i < 8; i++) a[i] = (int16_t)(1000 + i);
        uint8_t pa[16];
        pack16(pa, a, 8);
        realmrun_sound s = mono16(pa, 8, 44100);

        realmrun_mixer m;
        realmrun_mixer_init(&m, 44100, 2);
        int v = realmrun_mixer_play(&m, &s, REALMRUN_VOL_UNITY, 0);
        CHECK(v == 0);
        uint64_t phase_before = m.voices[v].phase;

        realmrun_mixer_set_paused(&m, 1);
        int16_t out[4 * 2];
        memset(out, 0x7F, sizeof out);
        realmrun_mixer_render(&m, NULL, 0, out, 4);
        for (size_t i = 0; i < 4 * 2; i++) CHECK(out[i] == 0);   /* silence */
        CHECK(m.voices[v].active == 1);                           /* not retired */
        CHECK(m.voices[v].phase == phase_before);                 /* did not advance */

        realmrun_mixer_set_paused(&m, 0);
        realmrun_mixer_render(&m, NULL, 0, out, 4);
        CHECK(out[0] == 1000);                                    /* plays again */
        CHECK(m.voices[v].phase != phase_before);
    }

    /* ---- looping wraps exactly at the source length ---- */
    {
        int16_t a[2] = {100, 200};
        uint8_t pa[4];
        pack16(pa, a, 2);
        realmrun_sound s = mono16(pa, 2, 44100);   /* same rate: step == 1 frame */

        realmrun_mixer m;
        realmrun_mixer_init(&m, 44100, 2);
        realmrun_mixer_play(&m, &s, REALMRUN_VOL_UNITY, 1);
        int16_t out[5 * 2];
        realmrun_mixer_render(&m, NULL, 0, out, 5);
        int16_t want[5] = {100, 200, 100, 200, 100};
        for (int f = 0; f < 5; f++) CHECK(out[f * 2] == want[f]);
        CHECK(realmrun_mixer_active_count(&m) == 1);  /* loops forever */
    }

    TEST_EXIT();
}
