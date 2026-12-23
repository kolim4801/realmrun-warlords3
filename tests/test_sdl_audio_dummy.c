/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "test_util.h"

#include <stdint.h>
#include <string.h>

#include "../src/platform/sdl_audio.h"

/* Headless exercise of the SDL audio-device glue (audit item P0-WIRE-SFX):
 * ctest runs this with SDL_AUDIODRIVER=dummy (see the ENVIRONMENT property),
 * so realmrun_sdl_audio_open gets a real SDL device with a callback-driven
 * mixer without touching sound hardware. Covers the play_sfx caller contract
 * the gameplay wiring relies on: voice handles from play_sfx, mixer voice
 * state, music lookup failing closed without a VFS, and the hidden-pause
 * round-trip. */
int main(void)
{
    realmrun_sdl_audio a;

    /* No VFS: the device must still open (sfx-only mode) and music lookup
     * must fail closed rather than crash. If even the dummy driver is
     * unavailable, skip (ctest SKIP_RETURN_CODE 77). */
    if (realmrun_sdl_audio_open(&a, NULL, 22050, 0) != REALMRUN_OK)
        return 77;
    CHECK(a.dev != 0);
    CHECK(realmrun_sdl_audio_play_music(&a, 1, 1) == REALMRUN_E_NOT_FOUND);
    realmrun_sdl_audio_pump(&a);
    CHECK(a.fadeout_active == 0);
    SDL_LockAudioDevice(a.dev);
    a.fadeout_active = 1;
    a.fadeout_music.playing = 0;
    SDL_UnlockAudioDevice(a.dev);
    realmrun_sdl_audio_pump(&a);
    CHECK(a.fadeout_active == 0);
    realmrun_sdl_audio_stop_music(&a);

    /* A playable mono 16-bit sound (the format realmrun_sound_from_wav
     * accepts): one full second of PCM, so the parallel audio callback cannot
     * have drained the voice between play_sfx and the activity checks (the
     * dummy driver really pulls the callback). */
    static uint8_t pcm[22050 * 2];
    memset(pcm, 0, sizeof(pcm));
    realmrun_sound snd = {0};
    snd.pcm = pcm;
    snd.frames = sizeof(pcm) / 2; /* mono 16-bit -> 22050 frames = 1 s */
    snd.sample_rate = 22050;
    snd.channels = 1;
    snd.bits = 16;

    int v = realmrun_sdl_audio_play_sfx(&a, &snd, REALMRUN_VOL_UNITY, 0);
    CHECK(v >= 0);
    CHECK(v < REALMRUN_MIXER_MAX_VOICES);
    CHECK(realmrun_mixer_voice_active(&a.mixer, v) == 1);
    CHECK(realmrun_mixer_active_count(&a.mixer) >= 1);

    /* A second trigger gets its own (or a stolen) voice handle - never -1. */
    int v2 = realmrun_sdl_audio_play_sfx(&a, &snd, REALMRUN_VOL_UNITY, 0);
    CHECK(v2 >= 0);

    /* Empty sound is rejected with -1 instead of starting a voice. */
    realmrun_sound empty = {0};
    CHECK(realmrun_sdl_audio_play_sfx(&a, &empty, REALMRUN_VOL_UNITY, 0) == -1);

    /* Hidden-pause round-trip (D-010/D-016): pauses both the mixer and the
     * device itself, then resumes. */
    realmrun_sdl_audio_set_hidden(&a, 1);
    CHECK(a.mixer.paused == 1);
    realmrun_sdl_audio_set_hidden(&a, 0);
    CHECK(a.mixer.paused == 0);

    /* Volume setters clamp, they never crash on out-of-range input. */
    realmrun_sdl_audio_set_volumes(&a, 0, 9999, -5);

    realmrun_sdl_audio_close(&a);
    CHECK(a.dev == 0);

    TEST_EXIT();
}
