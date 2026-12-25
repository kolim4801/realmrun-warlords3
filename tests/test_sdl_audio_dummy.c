/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE /* macOS hides mkdtemp under strict POSIX */
#include "test_util.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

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
    CHECK(a.ring_buf != NULL);
    CHECK(SDL_AtomicGet(&a.ring_read) == SDL_AtomicGet(&a.ring_write));
    CHECK(realmrun_sdl_audio_play_music(&a, 1, 1) == REALMRUN_E_NOT_FOUND);
    realmrun_sdl_audio_set_wake_event(&a, SDL_USEREVENT);
    CHECK(realmrun_sdl_audio_play_music_async(&a, 1, 1) == REALMRUN_E_NOT_FOUND);
    realmrun_sdl_audio_pump(&a);
    realmrun_sdl_audio_stop_music(&a);
    realmrun_sdl_audio_pump(&a);
    CHECK(a.music.playing == 0);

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

    for (int mode = 0; mode <= 2; ++mode) {
        realmrun_sdl_audio_set_audio_mode(&a, mode);
        CHECK(a.mixer.audio_mode == mode);
    }
    realmrun_mixer_play_params params = {REALMRUN_VOL_UNITY, 1, 0, 256, 128, 0};
    int vx = realmrun_sdl_audio_play_sfx_ex(&a, &snd, &params);
    CHECK(vx >= 0 && vx < REALMRUN_MIXER_MAX_VOICES);
    CHECK(realmrun_mixer_voice_active(&a.mixer, vx) == 1);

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
    CHECK(SDL_AtomicGet(&a.ring_paused) == 1);
    realmrun_sdl_audio_set_unfocused(&a, 1);
    realmrun_sdl_audio_set_hidden(&a, 0);
    CHECK(SDL_AtomicGet(&a.ring_paused) == 1);
    realmrun_sdl_audio_set_unfocused(&a, 0);
    CHECK(a.mixer.paused == 0);
    CHECK(SDL_AtomicGet(&a.ring_paused) == 0);
    realmrun_sdl_audio_set_unfocused(&a, 1);
    CHECK(SDL_AtomicGet(&a.ring_paused) == 1);
    realmrun_sdl_audio_set_unfocused(&a, 0);
    CHECK(SDL_AtomicGet(&a.ring_paused) == 0);

    /* Volume setters clamp, they never crash on out-of-range input. */
    realmrun_sdl_audio_set_volumes(&a, 0, 9999, -5);

    realmrun_sdl_audio_close(&a);
    CHECK(a.dev == 0);
    CHECK(realmrun_sdl_audio_play_sfx_ex(&a, &snd, &params) == -1);
    CHECK(realmrun_sdl_audio_play_sfx_ex(NULL, &snd, &params) == -1);
    realmrun_sdl_audio_set_audio_mode(&a, 0);
    realmrun_sdl_audio_set_audio_mode(NULL, 0);

    /* A resolvable invalid Ogg exercises worker cleanup even without Vorbis. */
    const char *tmp = getenv("TMPDIR");
    if (!tmp || !*tmp) tmp = "/tmp";
    char root[1024];
    size_t tmp_len = strlen(tmp);
    while (tmp_len > 1 && tmp[tmp_len - 1] == '/') --tmp_len;
    CHECK(tmp_len < sizeof(root) - sizeof("/rr_audio_XXXXXX"));
    if (tmp_len >= sizeof(root) - sizeof("/rr_audio_XXXXXX")) TEST_EXIT();
    int root_len = snprintf(root, sizeof(root), "%.*s%srr_audio_XXXXXX",
                            (int)tmp_len, tmp, tmp_len == 1 && tmp[0] == '/' ? "" : "/");
    CHECK(root_len > 0 && (size_t)root_len < sizeof(root));
    if (root_len <= 0 || (size_t)root_len >= sizeof(root)) TEST_EXIT();
    char *dir = mkdtemp(root);
    CHECK(dir != NULL);
    if (dir) {
        char music_dir[sizeof(root) + 6], track_path[sizeof(root) + 18];
        snprintf(music_dir, sizeof(music_dir), "%s/MUSIC", dir);
        snprintf(track_path, sizeof(track_path), "%s/Track01.ogg", music_dir);
        CHECK(mkdir(music_dir, 0700) == 0);
        FILE *file = fopen(track_path, "wb");
        CHECK(file != NULL);
        if (file) {
            CHECK(fputs("invalid ogg", file) >= 0);
            CHECK(fclose(file) == 0);
            realmrun_vfs *vfs = NULL;
            CHECK(realmrun_vfs_open(&vfs, dir, NULL, NULL) == REALMRUN_OK);
            if (vfs) {
                if (realmrun_sdl_audio_open(&a, vfs, 22050, 0) == REALMRUN_OK) {
                    realmrun_sdl_audio_set_wake_event(&a, SDL_USEREVENT);
                    CHECK(realmrun_sdl_audio_play_music_async(&a, 2, 1) == REALMRUN_E_NOT_FOUND);
                    CHECK(realmrun_sdl_audio_play_music_async(&a, 1, 1) == REALMRUN_OK);
                    SDL_LockMutex(a.load_mu);
                    while (a.load_queued || a.load_running) SDL_CondWait(a.load_cv, a.load_mu);
                    SDL_UnlockMutex(a.load_mu);
                    realmrun_sdl_audio_pump(&a);
                    int failed_track = 0;
                    CHECK(realmrun_sdl_audio_take_async_failure(&a, &failed_track) == 1);
                    CHECK(failed_track == 1);
                    CHECK(realmrun_sdl_audio_take_async_failure(&a, &failed_track) == 0);
                    CHECK(realmrun_sdl_audio_play_music_async(&a, 1, 1) == REALMRUN_OK);
                    realmrun_sdl_audio_stop_music(&a);
                    CHECK(a.music.playing == 0);
                    SDL_LockMutex(a.load_mu);
                    CHECK(!a.load_queued && !a.load_ready);
                    SDL_UnlockMutex(a.load_mu);
                    CHECK(realmrun_sdl_audio_play_music_async(&a, 1, 1) == REALMRUN_OK);
                    CHECK(realmrun_sdl_audio_play_music(&a, 2, 1) == REALMRUN_E_NOT_FOUND);
                    SDL_LockMutex(a.load_mu);
                    CHECK(!a.load_queued && !a.load_ready);
                    SDL_UnlockMutex(a.load_mu);
                    for (int i = 0; i < 32; ++i) {
                        CHECK(realmrun_sdl_audio_play_music_async(&a, 2, 1) == REALMRUN_E_NOT_FOUND);
                        CHECK(realmrun_sdl_audio_play_music_async(&a, 1, 1) == REALMRUN_OK);
                    }
                    realmrun_sdl_audio_cancel_pending(&a);
                    CHECK(a.load_thread == NULL);
                    SDL_LockMutex(a.load_mu);
                    CHECK(!a.load_running && !a.load_queued && !a.load_ready);
                    SDL_UnlockMutex(a.load_mu);
                    CHECK(realmrun_sdl_audio_play_music_async(&a, 1, 1) == REALMRUN_OK);
                    CHECK(a.load_thread != NULL);
                    realmrun_sdl_audio_close(&a);
                    CHECK(a.dev == 0 && a.load_mu == NULL);
                } else {
                    CHECK(0);
                }
                realmrun_vfs_close(vfs);
            }
            unlink(track_path);
        }
        rmdir(music_dir);
        rmdir(dir);
    }

    TEST_EXIT();
}
