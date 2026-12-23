/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "sdl_audio.h"

#include <string.h>

/* Audio-thread callback: fill `len` bytes of interleaved-stereo s16 with the
 * streamed music mixed under the sfx voices, in bounded chunks so we never
 * need a buffer larger than REALMRUN_SDL_AUDIO_CHUNK. No allocation here. */
static void audio_callback(void *userdata, Uint8 *stream, int len)
{
    realmrun_sdl_audio *a = (realmrun_sdl_audio *)userdata;
    int16_t *out = (int16_t *)stream;
    size_t total = (size_t)len / (2 * sizeof(int16_t)); /* stereo frames */
    size_t done = 0;

    while (done < total) {
        size_t chunk = total - done;
        if (chunk > REALMRUN_SDL_AUDIO_CHUNK) chunk = REALMRUN_SDL_AUDIO_CHUNK;

        size_t music_frames = 0;
        realmrun_music_read(&a->music, a->music_scratch, chunk, &music_frames);

        if (a->fadeout_active && a->fadeout_music.playing) {
            size_t fade_frames = 0;
            realmrun_music_read(&a->fadeout_music, a->fadeout_scratch, chunk, &fade_frames);
            for (size_t i = 0; i < fade_frames * 2; ++i) {
                int32_t s = a->fadeout_scratch[i] +
                            (i < music_frames * 2 ? a->music_scratch[i] : 0);
                a->music_scratch[i] =
                    (int16_t)(s > 32767 ? 32767 : s < -32768 ? -32768 : s);
            }
            if (fade_frames > music_frames) music_frames = fade_frames;
        }

        /* Movie audio rides the music slot: summed over the streamed music
         * with saturating int add (?) so a --music track and the clip can
         * coexist; frames only one source fills pass through unchanged. */
        size_t movie_frames = 0;
        realmrun_movie_audio_read(&a->movie, a->movie_scratch, chunk, &movie_frames);
        if (movie_frames > 0) {
            for (size_t i = 0; i < movie_frames * 2; ++i) {
                int32_t s = a->movie_scratch[i] +
                            (i < music_frames * 2 ? a->music_scratch[i] : 0);
                a->music_scratch[i] =
                    (int16_t)(s > 32767 ? 32767 : s < -32768 ? -32768 : s);
            }
            if (movie_frames > music_frames) music_frames = movie_frames;
        }

        realmrun_mixer_render(&a->mixer, a->music_scratch, music_frames,
                              out + done * 2, chunk);
        done += chunk;
    }
}

realmrun_err realmrun_sdl_audio_open(realmrun_sdl_audio *a, const realmrun_vfs *vfs,
                                     uint32_t rate, int voices)
{
    memset(a, 0, sizeof(*a));
    a->vfs = vfs;

    if (rate != 22050 && rate != 44100) rate = 44100;

    if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) return REALMRUN_E_IO;

    SDL_AudioSpec want;
    SDL_zero(want);
    want.freq = (int)rate;
    want.format = AUDIO_S16SYS;
    want.channels = 2;
    want.samples = 1024; /* low-latency buffer */
    want.callback = audio_callback;
    want.userdata = a;

    /* Fix format/channels/rate so the callback always gets stereo s16 at the
     * requested rate; only the buffer size may be renegotiated. */
    a->dev = SDL_OpenAudioDevice(NULL, 0, &want, &a->spec,
                                 SDL_AUDIO_ALLOW_SAMPLES_CHANGE);
    if (a->dev == 0) {
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        return REALMRUN_E_IO;
    }

    realmrun_mixer_init(&a->mixer, (uint32_t)a->spec.freq, voices);
    realmrun_music_init(&a->music, (uint32_t)a->spec.freq);
    realmrun_music_init(&a->fadeout_music, (uint32_t)a->spec.freq);
    realmrun_movie_audio_init(&a->movie, (uint32_t)a->spec.freq);

    SDL_PauseAudioDevice(a->dev, 0); /* start playing */
    return REALMRUN_OK;
}

void realmrun_sdl_audio_close(realmrun_sdl_audio *a)
{
    if (a->dev) {
        SDL_CloseAudioDevice(a->dev);
        a->dev = 0;
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
    }
    realmrun_music_stop(&a->music);
    realmrun_music_stop(&a->fadeout_music);
    a->fadeout_active = 0;
}

void realmrun_sdl_audio_pump(realmrun_sdl_audio *a)
{
    if (!a || !a->dev) return;
    realmrun_music old;
    int old_valid = 0;
    SDL_LockAudioDevice(a->dev);
    if (a->fadeout_active && !a->fadeout_music.playing) {
        old = a->fadeout_music;
        realmrun_music_init(&a->fadeout_music, (uint32_t)a->spec.freq);
        a->fadeout_active = 0;
        old_valid = 1;
    }
    SDL_UnlockAudioDevice(a->dev);
    if (old_valid) realmrun_music_stop(&old);
}

int realmrun_sdl_audio_play_sfx(realmrun_sdl_audio *a, const realmrun_sound *snd, int vol, int loop)
{
    SDL_LockAudioDevice(a->dev);
    int v = realmrun_mixer_play(&a->mixer, snd, vol, loop);
    SDL_UnlockAudioDevice(a->dev);
    return v;
}

realmrun_err realmrun_sdl_audio_play_music(realmrun_sdl_audio *a, int track, int loop)
{
    if (!a || !a->dev) return REALMRUN_E_INVALID;
    if (!a->vfs) return REALMRUN_E_NOT_FOUND;
    realmrun_music next, old_fade, old_cur;
    int fade_valid = 0, cur_valid = 0;
    realmrun_music_init(&next, (uint32_t)a->spec.freq);
    realmrun_err e = realmrun_music_play(&next, a->vfs, track, loop);
    if (e != REALMRUN_OK) return e;
    SDL_LockAudioDevice(a->dev);
    realmrun_music_set_paused(&next, a->hidden || a->unfocused);
    if (a->fadeout_active) {
        old_fade = a->fadeout_music;
        fade_valid = 1;
    }
    if (a->music.playing) {
        a->fadeout_music = a->music;
        realmrun_music_fade_out(&a->fadeout_music, 250u);
        a->fadeout_active = 1;
    } else {
        old_cur = a->music;
        cur_valid = 1;
        a->fadeout_active = 0;
        realmrun_music_init(&a->fadeout_music, (uint32_t)a->spec.freq);
    }
    a->music = next;
    SDL_UnlockAudioDevice(a->dev);
    if (fade_valid) realmrun_music_stop(&old_fade);
    if (cur_valid) realmrun_music_stop(&old_cur);
    return REALMRUN_OK;
}

void realmrun_sdl_audio_stop_music(realmrun_sdl_audio *a)
{
    if (!a || !a->dev) return;
    realmrun_music old_cur, old_fade;
    SDL_LockAudioDevice(a->dev);
    old_cur = a->music;
    old_fade = a->fadeout_music;
    realmrun_music_init(&a->music, (uint32_t)a->spec.freq);
    realmrun_music_init(&a->fadeout_music, (uint32_t)a->spec.freq);
    a->fadeout_active = 0;
    SDL_UnlockAudioDevice(a->dev);
    realmrun_music_stop(&old_cur);
    realmrun_music_stop(&old_fade);
}

void realmrun_sdl_audio_set_volumes(realmrun_sdl_audio *a, int master, int sfx, int music)
{
    SDL_LockAudioDevice(a->dev);
    realmrun_mixer_set_master(&a->mixer, master);
    realmrun_mixer_set_sfx(&a->mixer, sfx);
    realmrun_mixer_set_music(&a->mixer, music);
    SDL_UnlockAudioDevice(a->dev);
}

static void update_pause(realmrun_sdl_audio *a, int was_paused)
{
    int paused = a->hidden || a->unfocused;
    if (paused == was_paused || !a->dev) return;

    /* Pausing the device stops callback work (D-010/D-016). */
    SDL_LockAudioDevice(a->dev);
    realmrun_mixer_set_paused(&a->mixer, paused);
    realmrun_music_set_paused(&a->music, paused);
    realmrun_music_set_paused(&a->fadeout_music, paused);
    SDL_UnlockAudioDevice(a->dev);
    SDL_PauseAudioDevice(a->dev, paused);
}

void realmrun_sdl_audio_set_hidden(realmrun_sdl_audio *a, int hidden)
{
    int was_paused = a->hidden || a->unfocused;
    a->hidden = hidden != 0;
    update_pause(a, was_paused);
}

void realmrun_sdl_audio_set_unfocused(realmrun_sdl_audio *a, int unfocused)
{
    int was_paused = a->hidden || a->unfocused;
    a->unfocused = unfocused != 0;
    update_pause(a, was_paused);
}

void realmrun_sdl_audio_movie_sink(void *user, const int16_t *samples,
                                   size_t frames, unsigned rate, unsigned channels)
{
    realmrun_sdl_audio *a = user;
    if (!a || !a->dev) return; /* closed device: discard, never block */
    SDL_LockAudioDevice(a->dev);
    realmrun_movie_audio_write(&a->movie, samples, frames, rate, channels);
    SDL_UnlockAudioDevice(a->dev);
}

void realmrun_sdl_audio_movie_flush(realmrun_sdl_audio *a)
{
    if (!a || !a->dev) return;
    SDL_LockAudioDevice(a->dev);
    realmrun_movie_audio_flush(&a->movie);
    SDL_UnlockAudioDevice(a->dev);
}
