/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_MOVIE_API_H
#define REALMRUN_MOVIE_API_H

#include <stddef.h>
#include <stdint.h>
#include "error.h"
#include "vfs.h"

#define REALMRUN_MOVIE_W 640u
#define REALMRUN_MOVIE_H 480u
#define REALMRUN_MOVIE_PIXELS (REALMRUN_MOVIE_W * REALMRUN_MOVIE_H)

typedef enum { REALMRUN_MOVIE_INDEX8, REALMRUN_MOVIE_RGB24 } realmrun_movie_format;
typedef enum {
    REALMRUN_MOVIE_STOPPED, REALMRUN_MOVIE_PLAYING, REALMRUN_MOVIE_ENDED,
    REALMRUN_MOVIE_SKIPPED, REALMRUN_MOVIE_ERROR
} realmrun_movie_state;

/* Borrowed until the next backend call. Only positive strides are accepted;
 * data_size includes any row padding. Indexed palettes are 256 RGB triples. */
typedef struct {
    const uint8_t *data;
    size_t data_size, stride;
    unsigned width, height;
    realmrun_movie_format format;
    const uint8_t *palette;
    uint32_t duration_ms;
} realmrun_movie_frame;

/* Native-rate interleaved s16, mono or stereo, borrowed during the call.
 * The consumer queues/resamples it for its audio device; never retain samples.
 * Called on the player's thread, not the device callback. NULL discards audio. */
typedef void (*realmrun_movie_audio_sink)(void *user, const int16_t *samples,
                                        size_t frames, unsigned rate, unsigned channels);

/* open may allocate; next must use bounded storage reserved by open. next
 * returns OK with *has_frame=0 at EOF. close accepts partial/failed opens.
 * All methods are synchronous. backend/user must outlive the player. */
typedef struct {
    int (*available)(void *user);
    realmrun_err (*open)(void *user, const char *path, void **decoder);
    realmrun_err (*next)(void *decoder, realmrun_movie_frame *frame, int *has_frame,
                         realmrun_movie_audio_sink sink, void *sink_user);
    void (*close)(void *decoder);
} realmrun_movie_backend;

typedef struct {
    int enabled;          /* -1 auto (default), 0 disabled, 1 override low-RAM */
    uint64_t ram_bytes;   /* 0 queries host; <=1 GiB disables in auto mode */
    realmrun_movie_audio_sink audio_sink;
    void *audio_user;
} realmrun_movie_config;

typedef struct {
    realmrun_movie_config config;
    const realmrun_movie_backend *backend;
    void *backend_user, *decoder;
    realmrun_movie_state state;
    realmrun_err error;
    int paused;
    uint32_t duration_ms; /* last frame duration: schedule next wake, no fps cap */
} realmrun_movie;

/* NULL config uses auto/host defaults; NULL backend selects system libav.
 * Initialise once before any other call; close before reinitialising. */
void realmrun_movie_init(realmrun_movie *m, const realmrun_movie_config *config,
                         const realmrun_movie_backend *backend, void *backend_user);
uint64_t realmrun_movie_host_ram(void);
int realmrun_movie_low_ram(uint64_t bytes); /* unknown (0) is not low-RAM */
int realmrun_movie_enabled(const realmrun_movie *m);
int realmrun_movie_available(const realmrun_movie *m);
/* Disabled, absent headers/runtime/symbols/ABI/decoder: E_UNSUPPORTED before
 * VFS lookup. Invalid args: E_INVALID. Missing VFS path: E_NOT_FOUND.
 * Backend format/corruption/resource errors propagate; failure leaves ERROR. */
realmrun_err realmrun_movie_open(realmrun_movie *m, const realmrun_vfs *vfs, const char *path);
void realmrun_movie_close(realmrun_movie *m);
void realmrun_movie_set_paused(realmrun_movie *m, int paused);
void realmrun_movie_input(realmrun_movie *m); /* any input skips an open movie */
/* Writes aspect-fit nearest 640x480 indices + 768 RGB bytes to caller storage.
 * Indexed colours are preserved; RGB uses deterministic RGB332. Border uses
 * the palette colour closest to black. No allocation. has_frame=0 while
 * paused/stopped/ended/skipped and at EOF; errors transition to ERROR.
 * On has_frame=1 mark the whole framebuffer dirty (palette may have changed).
 * Calling thread schedules from duration_ms and does not call while hidden. */
realmrun_err realmrun_movie_next(realmrun_movie *m, uint8_t *pixels, size_t capacity,
                                 uint8_t palette[768], int *has_frame);
realmrun_err realmrun_movie_convert(const realmrun_movie_frame *frame, uint8_t *pixels,
                                    size_t capacity, uint8_t palette[768]);
const realmrun_movie_backend *realmrun_movie_libav_backend(void);

#endif
