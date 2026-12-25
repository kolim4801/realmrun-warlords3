/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_SDL_AUDIO_H
#define REALMRUN_SDL_AUDIO_H

/* SDL2 <-> core audio glue (T-M2-04), the ONLY audio code that touches SDL.
 * Compiled only when SDL2 is available (see CMakeLists.txt); the mixer and
 * music streamer it drives live in src/core and are pure C11, testable without
 * SDL. It opens one SDL audio device whose callback pulls streamed music
 * (music.h) and renders it together with the sfx voices (mixer.h) into the
 * device buffer. When the window is hidden the device is PAUSED (D-010/D-016):
 * SDL stops calling the callback entirely, so no mixing and no music decode
 * happen - the device is not fed manual silence. */

#include <SDL.h>
#include <stdint.h>

#include "../core/mixer.h"
#include "../core/music.h"
#include "../core/movie_audio.h"
#include "../core/vfs.h"

/* Internal scratch size (frames) the callback mixes per iteration; the device
 * buffer is processed in chunks of at most this, so the obtained SDL buffer
 * size does not have to be known at compile time. */
#define REALMRUN_SDL_AUDIO_CHUNK 2048
#define REALMRUN_SDL_AUDIO_RING_FRAMES 65536u

/* Tagged so src/platform/sdl_loop.h can forward-declare the borrowed pointer
 * (T-M2-04 runtime wiring) without pulling SDL into that header. */
typedef struct realmrun_sdl_audio {
    SDL_AudioDeviceID dev;
    SDL_AudioSpec     spec;       /* obtained spec */
    int               hidden;
    int               unfocused;
    realmrun_mixer    mixer;
    realmrun_music    music;   /* playback status for frontend rotation */
    realmrun_movie_audio movie;   /* movie sink -> music slot (T-M2-04/05) */
    const realmrun_vfs *vfs;      /* for music track lookup; may be NULL */
    SDL_mutex        *load_mu;
    SDL_cond         *load_cv;
    SDL_Thread       *load_thread;
    int               load_running;
    int               load_quit;
    int               cmd_stop;
    int               load_queued;
    int               load_queued_track;
    int               load_queued_loop;
    int               load_queued_sync;
    char              load_queued_path[1024];
    int               load_ready;
    int               load_err;
    int               load_track;
    int               last_async_failed_track;
    int               rotation_remaining;
    uint64_t          load_gen;
    uint64_t          load_done_gen;
    Uint32            wake_event_type;
    int               music_status_track;
    int               music_status_loop;
    int               music_status_playing;
    int               music_status_changed;
    int               music_status_eof;
    int16_t          *ring_buf;
    SDL_atomic_t      ring_read;
    SDL_atomic_t      ring_write;
    SDL_atomic_t      ring_reset_req;
    SDL_atomic_t      ring_paused;
    int16_t           music_scratch[REALMRUN_SDL_AUDIO_CHUNK * 2];
    int16_t           movie_scratch[REALMRUN_SDL_AUDIO_CHUNK * 2];
} realmrun_sdl_audio;

/* Opens an audio device at `rate` Hz (22050 or 44100) interleaved-stereo s16
 * with a low latency buffer, and inits the mixer (`voices` <= 0 => default)
 * and music streamer. `vfs` resolves MUSIC/TrackNN.ogg for play_music (may be
 * NULL to disable music lookup). The device starts PLAYING (unpaused).
 * Returns REALMRUN_E_IO if SDL could not open a device. */
realmrun_err realmrun_sdl_audio_open(realmrun_sdl_audio *a, const realmrun_vfs *vfs,
                                     uint32_t rate, int voices);

void realmrun_sdl_audio_close(realmrun_sdl_audio *a);

/* Publish music playback status and collect asynchronous load results. */
void realmrun_sdl_audio_pump(realmrun_sdl_audio *a);
int realmrun_sdl_audio_take_async_failure(realmrun_sdl_audio *a, int *out_track);

/* Thread-safe (locks the device) sfx trigger; returns the mixer voice handle
 * or -1. `snd` and its PCM must outlive playback. */
int  realmrun_sdl_audio_play_sfx(realmrun_sdl_audio *a, const realmrun_sound *snd, int vol, int loop);
int  realmrun_sdl_audio_play_sfx_ex(realmrun_sdl_audio *a, const realmrun_sound *snd,
                                    const realmrun_mixer_play_params *params);
void realmrun_sdl_audio_set_audio_mode(realmrun_sdl_audio *a, int mode);

realmrun_err realmrun_sdl_audio_play_music(realmrun_sdl_audio *a, int track, int loop);
/* Music loading controls and pump are called from the main thread. Call
 * cancel_pending before SDL_Quit() whenever async loading has been used.
 * Exclude other audio calls while closing or destroying this object. */
void realmrun_sdl_audio_set_wake_event(realmrun_sdl_audio *a, Uint32 wake_event_type);
void realmrun_sdl_audio_cancel_pending(realmrun_sdl_audio *a);
realmrun_err realmrun_sdl_audio_play_music_async(realmrun_sdl_audio *a, int track, int loop);
void realmrun_sdl_audio_stop_music(realmrun_sdl_audio *a);

void realmrun_sdl_audio_set_volumes(realmrun_sdl_audio *a, int master, int sfx, int music);

/* Pause the device while either hidden or unfocused. When paused SDL
 * stops calling the callback, so no mixing and no music decode run. */
void realmrun_sdl_audio_set_hidden(realmrun_sdl_audio *a, int hidden);
void realmrun_sdl_audio_set_unfocused(realmrun_sdl_audio *a, int unfocused);

/* Movie-audio sink (T-M2-04/T-M2-05 follow-up, BACKLOG item 9): matches
 * realmrun_movie_audio_sink and is set as realmrun_movie_config.audio_sink
 * while a movie plays with a live device. It resamples the player-thread
 * chunk into the bounded device-rate ring (movie_audio.h) under the device
 * lock, which also excludes the callback — that serialises the ring's only
 * two threads. `user` is the realmrun_sdl_audio; a closed device discards. */
void realmrun_sdl_audio_movie_sink(void *user, const int16_t *samples,
                                   size_t frames, unsigned rate, unsigned channels);

/* Thread-safe (locks the device): drops buffered movie audio and resets the
 * resampler — called at movie start (no leftovers) and EOF/skip (stale audio
 * must never bleed into the next phase). */
void realmrun_sdl_audio_movie_flush(realmrun_sdl_audio *a);

#endif
