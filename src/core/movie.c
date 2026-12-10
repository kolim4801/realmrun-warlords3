/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "movie.h"

#include <stdlib.h>
#include <string.h>
#include <unistd.h>

uint64_t realmrun_movie_host_ram(void)
{
#if defined(_SC_PHYS_PAGES) && defined(_SC_PAGESIZE)
    long pages = sysconf(_SC_PHYS_PAGES), size = sysconf(_SC_PAGESIZE);
    if (pages > 0 && size > 0 && (uint64_t)pages <= UINT64_MAX / (uint64_t)size)
        return (uint64_t)pages * (uint64_t)size;
#endif
    return 0;
}

int realmrun_movie_low_ram(uint64_t bytes)
{
    return bytes != 0 && bytes <= UINT64_C(1073741824);
}

void realmrun_movie_init(realmrun_movie *m, const realmrun_movie_config *config,
                         const realmrun_movie_backend *backend, void *user)
{
    if (!m) return;
    memset(m, 0, sizeof *m);
    m->config.enabled = -1;
    if (config) m->config = *config;
    if (!m->config.ram_bytes) m->config.ram_bytes = realmrun_movie_host_ram();
    m->backend = backend ? backend : realmrun_movie_libav_backend();
    m->backend_user = user;
}

int realmrun_movie_enabled(const realmrun_movie *m)
{
    const char *off = getenv("REALMRUN_NO_MOVIES");
    if (!m || (off && strcmp(off, "1") == 0) || m->config.enabled == 0) return 0;
    return m->config.enabled > 0 || !realmrun_movie_low_ram(m->config.ram_bytes);
}

int realmrun_movie_available(const realmrun_movie *m)
{
    return realmrun_movie_enabled(m) && m->backend && m->backend->available &&
           m->backend->open && m->backend->next && m->backend->close &&
           m->backend->available(m->backend_user);
}

static void release(realmrun_movie *m)
{
    if (m->decoder) m->backend->close(m->decoder);
    m->decoder = NULL;
}

void realmrun_movie_close(realmrun_movie *m)
{
    if (!m) return;
    release(m);
    m->state = REALMRUN_MOVIE_STOPPED;
    m->error = REALMRUN_OK;
    m->duration_ms = 0;
    m->paused = 0;
}

static realmrun_err fail(realmrun_movie *m, realmrun_err e)
{
    release(m);
    m->state = REALMRUN_MOVIE_ERROR;
    m->error = e;
    return e;
}

realmrun_err realmrun_movie_open(realmrun_movie *m, const realmrun_vfs *vfs, const char *path)
{
    if (!m) return REALMRUN_E_INVALID;
    realmrun_movie_close(m);
    if (!vfs || !path) return fail(m, REALMRUN_E_INVALID);
    if (!realmrun_movie_available(m)) return fail(m, REALMRUN_E_UNSUPPORTED);
    char resolved[4096];
    realmrun_err e = realmrun_vfs_resolve(vfs, path, resolved, sizeof resolved);
    if (e != REALMRUN_OK) return fail(m, e);
    e = m->backend->open(m->backend_user, resolved, &m->decoder);
    if (e != REALMRUN_OK) return fail(m, e);
    if (!m->decoder) return fail(m, REALMRUN_E_INVALID);
    m->state = REALMRUN_MOVIE_PLAYING;
    return REALMRUN_OK;
}

void realmrun_movie_set_paused(realmrun_movie *m, int paused)
{
    if (m) m->paused = !!paused;
}

void realmrun_movie_input(realmrun_movie *m)
{
    if (m && m->state == REALMRUN_MOVIE_PLAYING) {
        release(m);
        m->state = REALMRUN_MOVIE_SKIPPED;
    }
}

realmrun_err realmrun_movie_convert(const realmrun_movie_frame *f, uint8_t *pixels,
                                    size_t capacity, uint8_t palette[768])
{
    if (!f || !pixels || !palette || !f->data || !f->width || !f->height ||
        f->width > REALMRUN_MOVIE_W || f->height > REALMRUN_MOVIE_H ||
        (f->format != REALMRUN_MOVIE_INDEX8 && f->format != REALMRUN_MOVIE_RGB24) ||
        (f->format == REALMRUN_MOVIE_INDEX8 && !f->palette)) return REALMRUN_E_INVALID;
    if (capacity < REALMRUN_MOVIE_PIXELS) return REALMRUN_E_OVERRUN;
    unsigned bpp = f->format == REALMRUN_MOVIE_INDEX8 ? 1 : 3;
    size_t row = (size_t)f->width * bpp;
    if (f->stride < row || f->stride > SIZE_MAX / f->height ||
        f->data_size < f->stride * (f->height - 1) + row) return REALMRUN_E_INVALID;
    if (bpp == 1) memcpy(palette, f->palette, 768);
    else for (unsigned i = 0; i < 256; ++i) {
        palette[3*i] = (uint8_t)(((i >> 5) * 255u) / 7u);
        palette[3*i+1] = (uint8_t)((((i >> 2) & 7u) * 255u) / 7u);
        palette[3*i+2] = (uint8_t)(((i & 3u) * 255u) / 3u);
    }
    unsigned border = 0, best = UINT32_MAX;
    for (unsigned i = 0; i < 256; ++i) {
        unsigned sum = 0;
        for (unsigned j = 0; j < 3; ++j) sum += palette[3*i+j] * palette[3*i+j];
        if (sum < best) { best = sum; border = i; }
    }
    memset(pixels, (int)border, REALMRUN_MOVIE_PIXELS);
    unsigned w = REALMRUN_MOVIE_W, h = REALMRUN_MOVIE_H;
    if (f->width * h > f->height * w) h = f->height * w / f->width;
    else w = f->width * h / f->height;
    unsigned left = (REALMRUN_MOVIE_W - w) / 2, top = (REALMRUN_MOVIE_H - h) / 2;
    for (unsigned y = 0; y < h; ++y) {
        const uint8_t *src = f->data + (size_t)(y * f->height / h) * f->stride;
        uint8_t *dst = pixels + (size_t)(y + top) * REALMRUN_MOVIE_W + left;
        for (unsigned x = 0; x < w; ++x) {
            const uint8_t *p = src + (size_t)(x * f->width / w) * bpp;
            dst[x] = bpp == 1 ? *p : (uint8_t)((p[0] & 0xe0u) | ((p[1] >> 3) & 0x1cu) | (p[2] >> 6));
        }
    }
    return REALMRUN_OK;
}

realmrun_err realmrun_movie_next(realmrun_movie *m, uint8_t *pixels, size_t capacity,
                                 uint8_t palette[768], int *has_frame)
{
    if (has_frame) *has_frame = 0;
    if (!m || !pixels || !palette || !has_frame) return REALMRUN_E_INVALID;
    if (capacity < REALMRUN_MOVIE_PIXELS) return REALMRUN_E_OVERRUN;
    if (m->state == REALMRUN_MOVIE_ERROR) return m->error;
    if (m->state != REALMRUN_MOVIE_PLAYING || m->paused) return REALMRUN_OK;
    realmrun_movie_frame frame = {0};
    int got = 0;
    realmrun_err e = m->backend->next(m->decoder, &frame, &got,
                                      m->config.audio_sink, m->config.audio_user);
    if (e != REALMRUN_OK) return fail(m, e);
    if (!got) {
        release(m);
        m->state = REALMRUN_MOVIE_ENDED;
        return REALMRUN_OK;
    }
    e = realmrun_movie_convert(&frame, pixels, capacity, palette);
    if (e != REALMRUN_OK) return fail(m, e);
    m->duration_ms = frame.duration_ms ? frame.duration_ms : 1;
    *has_frame = 1;
    return REALMRUN_OK;
}
