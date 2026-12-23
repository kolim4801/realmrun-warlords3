/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "sdl_audio.h"

#include <string.h>

static int music_load_worker(void *arg)
{
    realmrun_sdl_audio *a = arg;
    for (;;) {
        uint64_t gen;
        int track, loop, accepted = 0;
        uint32_t rate;
        char path[1024];
        Uint32 wake = 0;
        realmrun_music staged, discard;
        SDL_LockMutex(a->load_mu);
        if (!a->load_queued) {
            a->load_running = 0;
            SDL_CondBroadcast(a->load_cv);
            SDL_UnlockMutex(a->load_mu);
            return 0;
        }
        gen = a->load_queued_gen;
        track = a->load_queued_track;
        loop = a->load_queued_loop;
        rate = a->load_queued_rate;
        memcpy(path, a->load_queued_path, sizeof(path));
        a->load_queued = 0;
        SDL_UnlockMutex(a->load_mu);

        realmrun_music_init(&staged, rate);
        realmrun_err e = realmrun_music_play_path(&staged, path, track, loop);
        SDL_LockMutex(a->load_mu);
        if (gen == a->load_gen && a->dev != 0) {
            discard = a->load_staged;
            a->load_staged = staged;
            a->load_ready = 1;
            a->load_done_gen = gen;
            a->load_err = (int)e;
            a->load_track = track;
            wake = a->wake_event_type;
            accepted = 1;
        } else {
            discard = staged;
        }
        SDL_UnlockMutex(a->load_mu);
        realmrun_music_stop(&discard);
        if (accepted && wake) {
            SDL_Event event;
            SDL_zero(event);
            event.type = wake;
            (void)SDL_PushEvent(&event);
        }
    }
}

static void invalidate_music_load_nonblock(realmrun_sdl_audio *a)
{
    if (!a->load_mu || !a->load_cv) return;
    SDL_LockMutex(a->load_mu);
    ++a->load_gen;
    a->load_queued = 0;
    realmrun_music staged = a->load_staged;
    realmrun_music_init(&a->load_staged, (uint32_t)a->spec.freq);
    a->load_ready = 0;
    SDL_UnlockMutex(a->load_mu);
    realmrun_music_stop(&staged);
}

static void swap_music_with_crossfade(realmrun_sdl_audio *a, realmrun_music *next)
{
    realmrun_music old_fade, old_cur;
    int fade_valid = 0, cur_valid = 0;
    SDL_LockAudioDevice(a->dev);
    realmrun_music_set_paused(next, a->hidden || a->unfocused);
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
    a->music = *next;
    SDL_UnlockAudioDevice(a->dev);
    if (fade_valid) realmrun_music_stop(&old_fade);
    if (cur_valid) realmrun_music_stop(&old_cur);
}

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
    if (!a) return REALMRUN_E_INVALID;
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

    a->load_mu = SDL_CreateMutex();
    if (!a->load_mu) {
        SDL_CloseAudioDevice(a->dev);
        a->dev = 0;
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        return REALMRUN_E_NOMEM;
    }
    a->load_cv = SDL_CreateCond();
    if (!a->load_cv) {
        SDL_DestroyMutex(a->load_mu);
        a->load_mu = NULL;
        SDL_CloseAudioDevice(a->dev);
        a->dev = 0;
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        return REALMRUN_E_NOMEM;
    }

    realmrun_mixer_init(&a->mixer, (uint32_t)a->spec.freq, voices);
    realmrun_music_init(&a->music, (uint32_t)a->spec.freq);
    realmrun_music_init(&a->fadeout_music, (uint32_t)a->spec.freq);
    realmrun_music_init(&a->load_staged, (uint32_t)a->spec.freq);
    realmrun_movie_audio_init(&a->movie, (uint32_t)a->spec.freq);

    SDL_PauseAudioDevice(a->dev, 0); /* start playing */
    return REALMRUN_OK;
}

void realmrun_sdl_audio_close(realmrun_sdl_audio *a)
{
    if (!a) return;
    realmrun_sdl_audio_cancel_pending(a);
    if (a->load_mu) {
        SDL_DestroyMutex(a->load_mu);
        a->load_mu = NULL;
    }
    if (a->load_cv) {
        SDL_DestroyCond(a->load_cv);
        a->load_cv = NULL;
    }
    if (a->dev) {
        SDL_CloseAudioDevice(a->dev);
        a->dev = 0;
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
    }
    realmrun_music_stop(&a->music);
    realmrun_music_stop(&a->fadeout_music);
    a->fadeout_active = 0;
    a->last_async_failed_track = 0;
    a->rotation_remaining = 0;
}

void realmrun_sdl_audio_pump(realmrun_sdl_audio *a)
{
    if (!a || !a->dev || !a->load_mu || !a->load_cv) return;
    SDL_Thread *thread = NULL;
    realmrun_music staged;
    int ready = 0, err = 0, track = 0;
    SDL_LockMutex(a->load_mu);
    if (!a->load_running && a->load_thread) {
        thread = a->load_thread;
        a->load_thread = NULL;
    }
    if (a->load_ready) {
        staged = a->load_staged;
        err = a->load_err;
        track = a->load_track;
        ready = 1;
        a->load_ready = 0;
        realmrun_music_init(&a->load_staged, (uint32_t)a->spec.freq);
    }
    SDL_UnlockMutex(a->load_mu);
    if (thread) SDL_WaitThread(thread, NULL);
    if (ready) {
        if (err == REALMRUN_OK && staged.playing) {
            a->last_async_failed_track = 0;
            a->rotation_remaining = 0;
            swap_music_with_crossfade(a, &staged);
        } else {
            a->last_async_failed_track = track;
            realmrun_music_stop(&staged);
        }
    }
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

int realmrun_sdl_audio_take_async_failure(realmrun_sdl_audio *a, int *out_track)
{
    if (!a || !a->last_async_failed_track) return 0;
    if (out_track) *out_track = a->last_async_failed_track;
    a->last_async_failed_track = 0;
    return 1;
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
    invalidate_music_load_nonblock(a);
    if (!a->vfs) return REALMRUN_E_NOT_FOUND;
    realmrun_music next;
    realmrun_music_init(&next, (uint32_t)a->spec.freq);
    realmrun_err e = realmrun_music_play(&next, a->vfs, track, loop);
    if (e != REALMRUN_OK) return e;
    a->last_async_failed_track = 0;
    a->rotation_remaining = 0;
    swap_music_with_crossfade(a, &next);
    return REALMRUN_OK;
}

void realmrun_sdl_audio_set_wake_event(realmrun_sdl_audio *a, Uint32 wake_event_type)
{
    if (!a || !a->load_mu || !a->load_cv) return;
    SDL_LockMutex(a->load_mu);
    a->wake_event_type = wake_event_type;
    SDL_UnlockMutex(a->load_mu);
}

void realmrun_sdl_audio_cancel_pending(realmrun_sdl_audio *a)
{
    if (!a || !a->load_mu || !a->load_cv) return;
    SDL_LockMutex(a->load_mu);
    a->wake_event_type = 0;
    ++a->load_gen;
    a->load_queued = 0;
    while (a->load_running) SDL_CondWait(a->load_cv, a->load_mu);
    SDL_Thread *thread = a->load_thread;
    a->load_thread = NULL;
    realmrun_music staged = a->load_staged;
    realmrun_music_init(&a->load_staged, (uint32_t)a->spec.freq);
    a->load_ready = 0;
    SDL_UnlockMutex(a->load_mu);
    if (thread) SDL_WaitThread(thread, NULL);
    realmrun_music_stop(&staged);
}

realmrun_err realmrun_sdl_audio_play_music_async(realmrun_sdl_audio *a, int track, int loop)
{
    if (!a || !a->dev || !a->load_mu || !a->load_cv) return REALMRUN_E_INVALID;
    if (!a->vfs) return REALMRUN_E_NOT_FOUND;
    char name[64], path[1024];
    realmrun_err e = realmrun_music_track_path(track, name, sizeof(name));
    if (e != REALMRUN_OK) return e;
    e = realmrun_vfs_resolve(a->vfs, name, path, sizeof(path));
    if (e != REALMRUN_OK) return e;

    SDL_Thread *old_thread = NULL;
    SDL_LockMutex(a->load_mu);
    while (!a->load_running && a->load_thread) {
        old_thread = a->load_thread;
        a->load_thread = NULL;
        SDL_UnlockMutex(a->load_mu);
        SDL_WaitThread(old_thread, NULL);
        SDL_LockMutex(a->load_mu);
    }
    ++a->load_gen;
    realmrun_music staged = a->load_staged;
    realmrun_music_init(&a->load_staged, (uint32_t)a->spec.freq);
    a->load_ready = 0;
    a->load_queued = 1;
    a->load_queued_gen = a->load_gen;
    a->load_queued_track = track;
    a->load_queued_loop = loop;
    a->load_queued_rate = (uint32_t)a->spec.freq;
    memcpy(a->load_queued_path, path, strlen(path) + 1);
    if (!a->load_running) {
        a->load_running = 1;
        a->load_thread = SDL_CreateThread(music_load_worker, "rr_music_load", a);
        if (!a->load_thread) {
            a->load_running = 0;
            a->load_queued = 0;
            e = REALMRUN_E_NOMEM;
        }
    }
    SDL_UnlockMutex(a->load_mu);
    realmrun_music_stop(&staged);
    a->last_async_failed_track = 0;
    return e;
}

void realmrun_sdl_audio_stop_music(realmrun_sdl_audio *a)
{
    if (!a || !a->dev) return;
    invalidate_music_load_nonblock(a);
    a->last_async_failed_track = 0;
    a->rotation_remaining = 0;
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
