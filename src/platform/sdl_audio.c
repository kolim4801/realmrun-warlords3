/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "sdl_audio.h"

#include <stdlib.h>
#include <string.h>

#define RING_MASK (REALMRUN_SDL_AUDIO_RING_FRAMES - 1u)
#define MUSIC_PREFILL_FRAMES 8192u

static void mix_pcm(int16_t *dst, size_t frames, const int16_t *src, size_t src_frames)
{
    for (size_t i = 0; i < src_frames * 2; ++i) {
        int32_t s = src[i] + (i < frames * 2 ? dst[i] : 0);
        dst[i] = (int16_t)(s > 32767 ? 32767 : s < -32768 ? -32768 : s);
    }
}

static size_t fill_music_ring(realmrun_sdl_audio *a, realmrun_music *music,
                              realmrun_music *fadeout, size_t limit)
{
    if (SDL_AtomicGet(&a->ring_paused) || SDL_AtomicGet(&a->ring_reset_req))
        return 0;

    unsigned write = (unsigned)SDL_AtomicGet(&a->ring_write);
    unsigned read = (unsigned)SDL_AtomicGet(&a->ring_read);
    SDL_MemoryBarrierAcquire();
    size_t chunk = (read - write - 1u) & RING_MASK;
    if (chunk > REALMRUN_SDL_AUDIO_RING_FRAMES - write)
        chunk = REALMRUN_SDL_AUDIO_RING_FRAMES - write;
    if (chunk > limit) chunk = limit;
    if (!chunk) return 0;

    int16_t *dst = a->ring_buf + write * 2u;
    int16_t fade_pcm[REALMRUN_SDL_AUDIO_CHUNK * 2];
    size_t frames, fade_frames;
    realmrun_music_read(music, dst, chunk, &frames);
    realmrun_music_read(fadeout, fade_pcm, chunk, &fade_frames);
    mix_pcm(dst, frames, fade_pcm, fade_frames);
    if (fade_frames > frames) frames = fade_frames;

    SDL_MemoryBarrierRelease();
    SDL_AtomicSet(&a->ring_write, (int)((write + frames) & RING_MASK));
    if (!music->playing && music->decoder) realmrun_music_stop(music);
    if (!fadeout->playing && fadeout->decoder) realmrun_music_stop(fadeout);
    return frames;
}

static int music_load_worker(void *arg)
{
    realmrun_sdl_audio *a = arg;
    realmrun_music music, fadeout;
    realmrun_music_init(&music, (uint32_t)a->spec.freq);
    realmrun_music_init(&fadeout, (uint32_t)a->spec.freq);

    SDL_LockMutex(a->load_mu);
    while (!a->load_quit) {
        if (a->cmd_stop) {
            a->cmd_stop = 0;
            a->load_running = 1;
            SDL_UnlockMutex(a->load_mu);
            realmrun_music_stop(&music);
            realmrun_music_stop(&fadeout);
            /* The producer is between writes. Exclude the consumer for reset. */
            SDL_LockAudioDevice(a->dev);
            SDL_AtomicSet(&a->ring_read, 0);
            SDL_AtomicSet(&a->ring_write, 0);
            SDL_UnlockAudioDevice(a->dev);
            SDL_LockMutex(a->load_mu);
            if (!a->cmd_stop) SDL_AtomicSet(&a->ring_reset_req, 0);
            a->load_running = 0;
            SDL_CondBroadcast(a->load_cv);
            continue;
        }

        if (a->load_queued) {
            uint64_t gen = a->load_gen;
            int track = a->load_queued_track;
            int loop = a->load_queued_loop;
            int sync = a->load_queued_sync;
            char path[sizeof(a->load_queued_path)];
            memcpy(path, a->load_queued_path, sizeof(path));
            a->load_queued = 0;
            a->load_running = 1;
            SDL_UnlockMutex(a->load_mu);

            realmrun_music next;
            realmrun_music_init(&next, (uint32_t)a->spec.freq);
            realmrun_err err = realmrun_music_play_path(&next, path, track, loop);

            SDL_LockMutex(a->load_mu);
            if (gen == a->load_gen && !a->load_quit && err == REALMRUN_OK) {
                SDL_AtomicSet(&a->ring_reset_req, 1);
                SDL_UnlockMutex(a->load_mu);
                /* The producer is idle; exclude the callback while resetting. */
                SDL_LockAudioDevice(a->dev);
                SDL_AtomicSet(&a->ring_read, 0);
                SDL_AtomicSet(&a->ring_write, 0);
                SDL_UnlockAudioDevice(a->dev);
                SDL_LockMutex(a->load_mu);
                if (!a->cmd_stop) SDL_AtomicSet(&a->ring_reset_req, 0);
            }
            if (gen == a->load_gen && !a->load_quit && err == REALMRUN_OK) {
                a->music_status_track = track;
                a->music_status_loop = loop;
                a->music_status_playing = 1;
                a->music_status_changed = 1;
                a->music_status_eof = 0;
                SDL_UnlockMutex(a->load_mu);

                if (music.playing) {
                    realmrun_music_stop(&fadeout);
                    fadeout = music;
                    realmrun_music_fade_out(&fadeout, 250u);
                }
                music = next;

                size_t prefetched = 0;
                SDL_LockMutex(a->load_mu);
                while (gen == a->load_gen && !a->load_quit &&
                       prefetched < MUSIC_PREFILL_FRAMES && (music.playing || fadeout.playing)) {
                    SDL_UnlockMutex(a->load_mu);
                    size_t frames = fill_music_ring(a, &music, &fadeout, REALMRUN_SDL_AUDIO_CHUNK);
                    SDL_LockMutex(a->load_mu);
                    if (!frames) break;
                    prefetched += frames;
                }
            } else {
                SDL_UnlockMutex(a->load_mu);
                realmrun_music_stop(&next);
                SDL_LockMutex(a->load_mu);
            }

            if (gen == a->load_gen && !a->load_quit) {
                a->load_done_gen = gen;
                a->load_err = err;
                a->load_track = track;
                a->load_ready = !sync;
                Uint32 wake = sync ? 0 : a->wake_event_type;
                if (wake) {
                    SDL_Event event;
                    SDL_zero(event);
                    event.type = wake;
                    SDL_UnlockMutex(a->load_mu);
                    (void)SDL_PushEvent(&event);
                    SDL_LockMutex(a->load_mu);
                }
            }
            a->load_running = 0;
            SDL_CondBroadcast(a->load_cv);
            continue;
        }

        if (!music.playing && !fadeout.playing) {
            if (a->music_status_playing) {
                if (SDL_AtomicGet(&a->ring_read) != SDL_AtomicGet(&a->ring_write)) {
                    SDL_CondWaitTimeout(a->load_cv, a->load_mu, 10);
                    continue;
                }
                a->music_status_playing = 0;
                a->music_status_eof = !a->music_status_loop;
                SDL_CondBroadcast(a->load_cv);
            }
            SDL_CondWait(a->load_cv, a->load_mu);
        } else if (SDL_AtomicGet(&a->ring_paused)) {
            SDL_CondWait(a->load_cv, a->load_mu);
        } else {
            SDL_UnlockMutex(a->load_mu);
            size_t frames = fill_music_ring(a, &music, &fadeout, REALMRUN_SDL_AUDIO_CHUNK);
            SDL_LockMutex(a->load_mu);
            if (!frames && (music.playing || fadeout.playing) && !a->load_queued &&
                !a->cmd_stop && !a->load_quit && !SDL_AtomicGet(&a->ring_paused))
                SDL_CondWaitTimeout(a->load_cv, a->load_mu, 10);
        }
    }
    SDL_UnlockMutex(a->load_mu);
    realmrun_music_stop(&music);
    realmrun_music_stop(&fadeout);
    return 0;
}

static size_t read_music_ring(realmrun_sdl_audio *a, size_t chunk)
{
    if (SDL_AtomicGet(&a->ring_reset_req)) return 0;

    unsigned read = (unsigned)SDL_AtomicGet(&a->ring_read);
    unsigned write = (unsigned)SDL_AtomicGet(&a->ring_write);
    SDL_MemoryBarrierAcquire();
    size_t frames = (write - read) & RING_MASK;
    if (frames > chunk) frames = chunk;
    if (!frames) return 0;

    size_t first = REALMRUN_SDL_AUDIO_RING_FRAMES - read;
    if (first > frames) first = frames;
    memcpy(a->music_scratch, a->ring_buf + read * 2u, first * 2u * sizeof(int16_t));
    if (first < frames)
        memcpy(a->music_scratch + first * 2u, a->ring_buf,
               (frames - first) * 2u * sizeof(int16_t));

    SDL_MemoryBarrierRelease();
    SDL_AtomicSet(&a->ring_read, (int)((read + frames) & RING_MASK));
    return frames;
}

/* Audio-thread callback: fill `len` bytes of interleaved stereo s16 with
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

        size_t music_frames = read_music_ring(a, chunk);

        /* Movie audio rides the music slot: summed over the streamed music
         * with saturating integer addition so a --music track and the clip can
         * coexist; frames only one source fills pass through unchanged. */
        size_t movie_frames = 0;
        realmrun_movie_audio_read(&a->movie, a->movie_scratch, chunk, &movie_frames);
        mix_pcm(a->music_scratch, music_frames, a->movie_scratch, movie_frames);
        if (movie_frames > music_frames) music_frames = movie_frames;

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

    a->ring_buf = calloc(REALMRUN_SDL_AUDIO_RING_FRAMES * 2u, sizeof(int16_t));
    a->load_mu = SDL_CreateMutex();
    a->load_cv = SDL_CreateCond();
    if (!a->ring_buf || !a->load_mu || !a->load_cv) {
        realmrun_sdl_audio_close(a);
        return REALMRUN_E_NOMEM;
    }

    realmrun_mixer_init(&a->mixer, (uint32_t)a->spec.freq, voices);
    realmrun_movie_audio_init(&a->movie, (uint32_t)a->spec.freq);
    a->load_thread = SDL_CreateThread(music_load_worker, "rr_music_load", a);
    if (!a->load_thread) {
        realmrun_sdl_audio_close(a);
        return REALMRUN_E_NOMEM;
    }

    SDL_PauseAudioDevice(a->dev, 0);
    return REALMRUN_OK;
}

void realmrun_sdl_audio_close(realmrun_sdl_audio *a)
{
    if (!a) return;
    realmrun_sdl_audio_cancel_pending(a);
    if (a->dev && SDL_WasInit(SDL_INIT_AUDIO)) {
        SDL_CloseAudioDevice(a->dev);
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
    }
    a->dev = 0;
    if (a->load_cv) SDL_DestroyCond(a->load_cv);
    if (a->load_mu) SDL_DestroyMutex(a->load_mu);
    a->load_cv = NULL;
    a->load_mu = NULL;
    free(a->ring_buf);
    a->ring_buf = NULL;
    a->last_async_failed_track = 0;
    a->rotation_remaining = 0;
}

void realmrun_sdl_audio_pump(realmrun_sdl_audio *a)
{
    if (!a || !a->dev) return;
    SDL_LockMutex(a->load_mu);
    if (a->load_ready) {
        if (a->load_err == REALMRUN_OK) {
            a->last_async_failed_track = 0;
            a->rotation_remaining = 0;
        } else {
            a->last_async_failed_track = a->load_track;
        }
        a->load_ready = 0;
    }
    int changed = a->music_status_changed;
    int track = a->music_status_track;
    int loop = a->music_status_loop;
    int playing = a->music_status_playing;
    int eof = a->music_status_eof && !a->load_queued && !a->load_running &&
              SDL_AtomicGet(&a->ring_read) == SDL_AtomicGet(&a->ring_write);
    a->music_status_changed = 0;
    if (eof) a->music_status_eof = 0;
    SDL_UnlockMutex(a->load_mu);

    SDL_LockAudioDevice(a->dev);
    a->music.track = track;
    a->music.loop = loop;
    a->music.playing = playing;
    if (changed) a->music.eof = 0;
    if (eof) a->music.eof = 1;
    SDL_UnlockAudioDevice(a->dev);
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

int realmrun_sdl_audio_play_sfx_ex(realmrun_sdl_audio *a, const realmrun_sound *snd,
                                    const realmrun_mixer_play_params *params)
{
    if (!a || !a->dev) return -1;
    SDL_LockAudioDevice(a->dev);
    int v = realmrun_mixer_play_ex(&a->mixer, snd, params);
    SDL_UnlockAudioDevice(a->dev);
    return v;
}

void realmrun_sdl_audio_set_audio_mode(realmrun_sdl_audio *a, int mode)
{
    if (!a || !a->dev) return;
    SDL_LockAudioDevice(a->dev);
    realmrun_mixer_set_audio_mode(&a->mixer, mode);
    SDL_UnlockAudioDevice(a->dev);
}

/* Called with load_mu held. An open already in flight is discarded by gen. */
static void invalidate_music_load(realmrun_sdl_audio *a)
{
    ++a->load_gen;
    a->load_queued = 0;
    a->load_ready = 0;
}

static realmrun_err queue_music(realmrun_sdl_audio *a, int track, int loop, int sync)
{
    if (!a || !a->dev || !a->load_mu || !a->load_cv) return REALMRUN_E_INVALID;
    if (sync) {
        SDL_LockMutex(a->load_mu);
        invalidate_music_load(a);
        SDL_UnlockMutex(a->load_mu);
    }
    if (!a->vfs) return REALMRUN_E_NOT_FOUND;
    char name[64], path[sizeof(a->load_queued_path)];
    realmrun_err err = realmrun_music_track_path(track, name, sizeof(name));
    if (err != REALMRUN_OK) return err;
    err = realmrun_vfs_resolve(a->vfs, name, path, sizeof(path));
    if (err != REALMRUN_OK) return err;

    SDL_LockMutex(a->load_mu);
    if (!a->load_thread) {
        a->load_quit = 0;
        a->load_thread = SDL_CreateThread(music_load_worker, "rr_music_load", a);
        if (!a->load_thread) {
            SDL_UnlockMutex(a->load_mu);
            return REALMRUN_E_NOMEM;
        }
    }
    invalidate_music_load(a);
    uint64_t gen = a->load_gen;
    a->load_queued_track = track;
    a->load_queued_loop = loop;
    a->load_queued_sync = sync;
    memcpy(a->load_queued_path, path, strlen(path) + 1);
    a->load_queued = 1;
    SDL_CondSignal(a->load_cv);
    if (sync) {
        while (a->load_done_gen != gen) SDL_CondWait(a->load_cv, a->load_mu);
        err = a->load_err;
    }
    SDL_UnlockMutex(a->load_mu);

    if (err == REALMRUN_OK) {
        a->last_async_failed_track = 0;
        if (sync) {
            a->rotation_remaining = 0;
            realmrun_sdl_audio_pump(a);
        }
    }
    return err;
}

realmrun_err realmrun_sdl_audio_play_music(realmrun_sdl_audio *a, int track, int loop)
{
    return queue_music(a, track, loop, 1);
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
    a->load_quit = 1;
    a->wake_event_type = 0;
    invalidate_music_load(a);
    SDL_Thread *thread = a->load_thread;
    SDL_CondSignal(a->load_cv);
    SDL_UnlockMutex(a->load_mu);
    if (thread) SDL_WaitThread(thread, NULL);
    SDL_LockMutex(a->load_mu);
    a->load_thread = NULL;
    a->load_running = 0;
    a->load_quit = 0;
    a->cmd_stop = 0;
    SDL_UnlockMutex(a->load_mu);
    if (a->dev && SDL_WasInit(SDL_INIT_AUDIO)) {
        SDL_LockAudioDevice(a->dev);
        SDL_AtomicSet(&a->ring_read, 0);
        SDL_AtomicSet(&a->ring_write, 0);
        SDL_AtomicSet(&a->ring_reset_req, 0);
        SDL_UnlockAudioDevice(a->dev);
    }
}

realmrun_err realmrun_sdl_audio_play_music_async(realmrun_sdl_audio *a, int track, int loop)
{
    return queue_music(a, track, loop, 0);
}

void realmrun_sdl_audio_stop_music(realmrun_sdl_audio *a)
{
    if (!a || !a->dev) return;
    SDL_LockMutex(a->load_mu);
    invalidate_music_load(a);
    SDL_AtomicSet(&a->ring_reset_req, 1);
    a->cmd_stop = 1;
    a->music_status_track = 0;
    a->music_status_loop = 0;
    a->music_status_playing = 0;
    a->music_status_changed = 1;
    a->music_status_eof = 0;
    SDL_CondSignal(a->load_cv);
    SDL_UnlockMutex(a->load_mu);

    a->last_async_failed_track = 0;
    a->rotation_remaining = 0;
    realmrun_sdl_audio_pump(a);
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
    SDL_UnlockAudioDevice(a->dev);
    SDL_PauseAudioDevice(a->dev, paused);
    SDL_LockMutex(a->load_mu);
    SDL_AtomicSet(&a->ring_paused, paused);
    SDL_CondSignal(a->load_cv);
    SDL_UnlockMutex(a->load_mu);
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
