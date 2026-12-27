/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "movie.h"

#ifndef REALMRUN_HAVE_LIBAV_HEADERS
static int available(void *user) { (void)user; return 0; }
static realmrun_err open_movie(void *user, const char *path, void **out)
{
    (void)user; (void)path;
    *out = NULL;
    return REALMRUN_E_UNSUPPORTED;
}
static realmrun_err next_frame(void *decoder, realmrun_movie_frame *frame, int *got,
                               realmrun_movie_audio_sink sink, void *user)
{
    (void)decoder; (void)frame; (void)sink; (void)user;
    *got = 0;
    return REALMRUN_E_UNSUPPORTED;
}
static void close_movie(void *decoder) { (void)decoder; }
#else

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/avutil.h>
#include <libavutil/samplefmt.h>

#define STR_INNER(x) #x
#define STR(x) STR_INNER(x)
#ifdef _WIN32
#include <windows.h>
#define LIBAV_HANDLE HMODULE
typedef FARPROC libav_symbol;
#ifndef LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR
#define LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR 0x00000100
#endif
#ifndef LOAD_LIBRARY_SEARCH_APPLICATION_DIR
#define LOAD_LIBRARY_SEARCH_APPLICATION_DIR 0x00000200
#endif
#ifndef LOAD_LIBRARY_SEARCH_SYSTEM32
#define LOAD_LIBRARY_SEARCH_SYSTEM32 0x00000800
#endif
#ifndef LOAD_LIBRARY_SEARCH_DEFAULT_DIRS
#define LOAD_LIBRARY_SEARCH_DEFAULT_DIRS 0x00001000
#endif
#define get_sym(handle, name) GetProcAddress(handle, name)
#define close_lib(handle) FreeLibrary(handle)
#define SONAME(lib, major) lib "-" STR(major) ".dll"
#define LIBAV_PATH_SEP "\\"
#else
#include <dlfcn.h>
#define LIBAV_HANDLE void *
typedef void *libav_symbol;
#define get_sym(handle, name) dlsym(handle, name)
#define close_lib(handle) dlclose(handle)
#define LIBAV_PATH_SEP "/"
#ifdef __APPLE__
#define SONAME(lib, major) "lib" lib "." STR(major) ".dylib"
#else
#define SONAME(lib, major) "lib" lib ".so." STR(major)
#endif
#endif

static LIBAV_HANDLE open_libav_soname(const char *dir, const char *soname)
{
    const char *name = soname;
    char path[4096];
    size_t len = strlen(dir);
    if (len) {
        char last = dir[len - 1];
        const char *sep = last == '/' || last == LIBAV_PATH_SEP[0] ? "" : LIBAV_PATH_SEP;
        int n = snprintf(path, sizeof path, "%s%s%s", dir, sep, soname);
        if (n < 0 || (size_t)n >= sizeof path) return NULL;
        name = path;
    }
#ifdef _WIN32
    char full[4096];
    if (len) {
        DWORD n = GetFullPathNameA(path, (DWORD)sizeof(full), full, NULL);
        if (n == 0 || n >= sizeof(full)) return NULL;
        name = full;
    }
    LIBAV_HANDLE handle = LoadLibraryExA(name, NULL, len ?
        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS :
        LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
#else
    LIBAV_HANDLE handle = dlopen(name, RTLD_NOW | (len ? RTLD_GLOBAL : RTLD_LOCAL));
#endif
    return handle;
}

/* Only public API symbols, resolved at runtime. No direct libav calls. */
#define FORMAT_API(X) \
    X(unsigned, avformat_version, (void)) \
    X(const AVInputFormat *, av_find_input_format, (const char *)) \
    X(AVFormatContext *, avformat_alloc_context, (void)) \
    X(int, avformat_open_input, (AVFormatContext **, const char *, const AVInputFormat *, AVDictionary **)) \
    X(void, avformat_close_input, (AVFormatContext **)) \
    X(int, av_read_frame, (AVFormatContext *, AVPacket *))
#define CODEC_API(X) \
    X(unsigned, avcodec_version, (void)) \
    X(const AVCodec *, avcodec_find_decoder_by_name, (const char *)) \
    X(AVCodecContext *, avcodec_alloc_context3, (const AVCodec *)) \
    X(int, avcodec_parameters_to_context, (AVCodecContext *, const AVCodecParameters *)) \
    X(int, avcodec_open2, (AVCodecContext *, const AVCodec *, AVDictionary **)) \
    X(void, avcodec_free_context, (AVCodecContext **)) \
    X(int, avcodec_send_packet, (AVCodecContext *, const AVPacket *)) \
    X(int, avcodec_receive_frame, (AVCodecContext *, AVFrame *)) \
    X(AVPacket *, av_packet_alloc, (void)) \
    X(void, av_packet_free, (AVPacket **)) \
    X(void, av_packet_unref, (AVPacket *))
#define UTIL_API(X) \
    X(unsigned, avutil_version, (void)) \
    X(AVFrame *, av_frame_alloc, (void)) \
    X(void, av_frame_free, (AVFrame **)) \
    X(void, av_frame_unref, (AVFrame *)) \
    X(int, av_dict_set, (AVDictionary **, const char *, const char *, int)) \
    X(void, av_dict_free, (AVDictionary **))

typedef struct {
    LIBAV_HANDLE format;
    LIBAV_HANDLE codec;
    LIBAV_HANDLE swresample;
    LIBAV_HANDLE util;
#define DECL(ret, name, args) ret (*name) args;
    FORMAT_API(DECL)
    CODEC_API(DECL)
    UTIL_API(DECL)
#undef DECL
} libav_api;

static void unload(libav_api *a)
{
    if (a->format) close_lib(a->format);
    if (a->codec) close_lib(a->codec);
    if (a->swresample) close_lib(a->swresample);
    if (a->util) close_lib(a->util);
    memset(a, 0, sizeof *a);
}

static int load(libav_api *a)
{
    memset(a, 0, sizeof *a);
    const char *dir = getenv("REALMRUN_LIBAV_DIR");
    const char *dirs[] = {dir && *dir ? dir : NULL, "",
#ifdef __APPLE__
        "/opt/homebrew/lib", "/usr/local/lib", "/opt/local/lib",
#endif
    };
    for (size_t i = 0; i < sizeof dirs / sizeof dirs[0]; ++i) {
        if (!dirs[i]) continue;
        a->util = open_libav_soname(dirs[i], SONAME("avutil", LIBAVUTIL_VERSION_MAJOR));
        a->codec = open_libav_soname(dirs[i], SONAME("avcodec", LIBAVCODEC_VERSION_MAJOR));
        if (!a->codec && dirs[i][0] != '\0') {
            const char *names[] = {SONAME("swresample", 6), SONAME("swresample", 5),
                                   SONAME("swresample", 4), SONAME("swresample", 3)};
            for (size_t j = 0; j < sizeof names / sizeof names[0] && !a->codec; ++j) {
                a->swresample = open_libav_soname(dirs[i], names[j]);
                if (!a->swresample) continue;
                a->codec = open_libav_soname(dirs[i], SONAME("avcodec", LIBAVCODEC_VERSION_MAJOR));
                if (!a->codec) {
                    close_lib(a->swresample);
                    a->swresample = NULL;
                }
            }
        }
        a->format = open_libav_soname(dirs[i], SONAME("avformat", LIBAVFORMAT_VERSION_MAJOR));
        if (!a->util || !a->codec || !a->format) goto missing;
#define RESOLVE(handle, name) do { \
            libav_symbol symbol = get_sym(a->handle, #name); \
            if (!symbol) goto missing; \
            _Static_assert(sizeof symbol == sizeof a->name, "libav symbol size mismatch"); \
            memcpy(&a->name, &symbol, sizeof symbol); \
        } while (0);
#define FORMAT(ret, name, args) RESOLVE(format, name)
#define CODEC(ret, name, args) RESOLVE(codec, name)
#define UTIL(ret, name, args) RESOLVE(util, name)
        FORMAT_API(FORMAT)
        CODEC_API(CODEC)
        UTIL_API(UTIL)
#undef UTIL
#undef CODEC
#undef FORMAT
#undef RESOLVE
        if ((a->avformat_version() >> 16) != LIBAVFORMAT_VERSION_MAJOR ||
            (a->avcodec_version() >> 16) != LIBAVCODEC_VERSION_MAJOR ||
            (a->avutil_version() >> 16) != LIBAVUTIL_VERSION_MAJOR) goto missing;
        const AVCodec *video = a->avcodec_find_decoder_by_name("smackvid");
        if (!a->av_find_input_format("smk") || !video ||
            video->id != AV_CODEC_ID_SMACKVIDEO) goto missing;
        return 1;
    missing:
        unload(a);
    }
    return 0;
}

static int available(void *user)
{
    (void)user;
    libav_api api;
    int result = load(&api);
    if (result) unload(&api);
    return result;
}

/* STREAMING decode (D-019). open() probes the header and opens the codecs
 * only — O(1) in movie length, no whole-file read and no /tmp spool. next()
 * pulls and decodes one video frame (or a run of audio) lazily, reusing ONE
 * AVPacket and ONE AVFrame allocated at open. libav internally refills the
 * refcounted buffers those two own per frame; that is the only allocation
 * during playback — OUR code never allocates after open. Bounds: <=640x480
 * source pixels, 8 streams, <=8 MiB per packet, 65536 audio frames/chunk,
 * 192 kHz mono/stereo audio. avformat owns its own bounded buffered I/O over
 * the resolved path; we never buffer the file. */
#define AUDIO_CAP 65536u
#define STREAM_CAP 8u

typedef struct {
    libav_api a;
    AVFormatContext *format;
    AVCodecContext *video_codec, *audio_codec;
    AVPacket *packet;
    AVFrame *frame;
    AVRational time_base;
    uint64_t clock_remainder;
    int video_index, audio_index;
    int flushed;
    uint8_t pixels[REALMRUN_MOVIE_PIXELS * 3];
    uint8_t palette[768];
    int16_t audio[AUDIO_CAP * 2];
} movie_decoder;

static void close_movie(void *decoder)
{
    movie_decoder *d = decoder;
    if (!d) return;
    /* d->a is loaded for the decoder's whole life; release packet/frame/codecs
     * and the format context, then unload the libraries. All calls are
     * NULL-tolerant, so a partially-constructed open cleans up here too. */
    d->a.av_packet_free(&d->packet);
    d->a.av_frame_free(&d->frame);
    d->a.avcodec_free_context(&d->video_codec);
    d->a.avcodec_free_context(&d->audio_codec);
    d->a.avformat_close_input(&d->format);
    unload(&d->a);
    free(d);
}

static uint32_t frame_duration(movie_decoder *d, int64_t frame_ticks)
{
    AVRational tb = d->time_base;
    if (tb.num <= 0 || tb.den <= 0) return 1;
    /* Carry fractional milliseconds rather than drifting at e.g. 15 fps. */
    int64_t dur = frame_ticks > 0 ? frame_ticks : 1;
    if (dur > 1000000) dur = 1000000;
    uint64_t ticks = (uint64_t)tb.num * (uint64_t)dur * 1000 + d->clock_remainder;
    uint64_t ms = ticks / (unsigned)tb.den;
    d->clock_remainder = ticks % (unsigned)tb.den;
    return ms > UINT32_MAX ? UINT32_MAX : ms ? (uint32_t)ms : 1;
}

static realmrun_err emit_video(movie_decoder *d, const AVFrame *f, realmrun_movie_frame *out)
{
    if (f->width <= 0 || f->height <= 0 || f->width > (int)REALMRUN_MOVIE_W ||
        f->height > (int)REALMRUN_MOVIE_H || !f->data[0]) return REALMRUN_E_INVALID;
    unsigned bpp;
    realmrun_movie_format fmt;
    if (f->format == AV_PIX_FMT_PAL8) { bpp = 1; fmt = REALMRUN_MOVIE_INDEX8; }
    else if (f->format == AV_PIX_FMT_RGB24) { bpp = 3; fmt = REALMRUN_MOVIE_RGB24; }
    else return REALMRUN_E_UNSUPPORTED;
    size_t row = (size_t)f->width * bpp;
    if (f->linesize[0] < (int)row) return REALMRUN_E_INVALID;
    AVRational sar = f->sample_aspect_ratio;
    if (sar.num <= 0 || sar.den <= 0)
        sar = d->format->streams[d->video_index]->sample_aspect_ratio;
    int doubled = sar.num > 0 && sar.den == (int64_t)sar.num * 2 &&
                  f->height * 2 <= (int)REALMRUN_MOVIE_H;
    unsigned height = (unsigned)(doubled ? f->height * 2 : f->height);
    for (int y = 0; y < f->height; ++y) {
        size_t out_y = (size_t)(doubled ? y * 2 : y);
        uint8_t *dst = d->pixels + out_y * row;
        const uint8_t *src = f->data[0] + (size_t)y * f->linesize[0];
        memcpy(dst, src, row);
        if (doubled) memcpy(dst + row, src, row);
    }
    if (bpp == 1) {
        if (!f->data[1]) return REALMRUN_E_INVALID;
        for (unsigned i = 0; i < 256; ++i) {
            /* FFmpeg's PAL8 palette is native-endian 0xAARRGGBB. */
            uint32_t color;
            memcpy(&color, f->data[1] + i * 4, sizeof color);
            d->palette[i*3] = (uint8_t)(color >> 16);
            d->palette[i*3+1] = (uint8_t)(color >> 8);
            d->palette[i*3+2] = (uint8_t)color;
        }
    }
#if LIBAVUTIL_VERSION_MAJOR >= 58
    int64_t frame_ticks = f->duration;
#else
    int64_t frame_ticks = f->pkt_duration;
#endif
    *out = (realmrun_movie_frame){d->pixels, row * height, row,
        (unsigned)f->width, height, fmt, d->palette, frame_duration(d, frame_ticks)};
    return REALMRUN_OK;
}

static realmrun_err emit_audio(movie_decoder *d, const AVFrame *f,
                               realmrun_movie_audio_sink sink, void *user)
{
    int channels = f->ch_layout.nb_channels;
    if (channels < 1 || channels > 2 || f->nb_samples < 0 ||
        f->nb_samples > (int)AUDIO_CAP || f->sample_rate <= 0 ||
        f->sample_rate > 192000 || !f->extended_data) return REALMRUN_E_INVALID;
    int planar = f->format == AV_SAMPLE_FMT_U8P || f->format == AV_SAMPLE_FMT_S16P;
    int byte = f->format == AV_SAMPLE_FMT_U8 || f->format == AV_SAMPLE_FMT_U8P;
    if (!byte && f->format != AV_SAMPLE_FMT_S16 && f->format != AV_SAMPLE_FMT_S16P)
        return REALMRUN_E_UNSUPPORTED;
    for (int c = 0; c < channels; ++c)
        if (!f->extended_data[planar ? c : 0]) return REALMRUN_E_INVALID;
    for (int n = 0; n < f->nb_samples; ++n) for (int c = 0; c < channels; ++c) {
        size_t i = planar ? (size_t)n : (size_t)n * channels + c;
        const uint8_t *p = f->extended_data[planar ? c : 0];
        int16_t sample;
        if (byte) sample = (int16_t)(((int)p[i] - 128) * 256);
        else memcpy(&sample, p + i * 2, sizeof sample);
        d->audio[(size_t)n * channels + c] = sample;
    }
    if (sink && f->nb_samples > 0)
        sink(user, d->audio, (size_t)f->nb_samples, (unsigned)f->sample_rate, (unsigned)channels);
    return REALMRUN_OK;
}

static AVCodecContext *open_codec(movie_decoder *d, const char *name, int stream, realmrun_err *e)
{
    const AVCodec *codec = d->a.avcodec_find_decoder_by_name(name);
    if (!codec) { *e = REALMRUN_E_UNSUPPORTED; return NULL; }
    AVCodecContext *ctx = d->a.avcodec_alloc_context3(codec);
    if (!ctx) { *e = REALMRUN_E_NOMEM; return NULL; }
    if (d->a.avcodec_parameters_to_context(ctx, d->format->streams[stream]->codecpar) < 0) {
        d->a.avcodec_free_context(&ctx); *e = REALMRUN_E_INVALID; return NULL;
    }
    ctx->thread_count = 1;
    ctx->max_pixels = REALMRUN_MOVIE_PIXELS;
    ctx->max_samples = AUDIO_CAP * 2;
    if (d->a.avcodec_open2(ctx, codec, NULL) < 0) {
        d->a.avcodec_free_context(&ctx); *e = REALMRUN_E_INVALID; return NULL;
    }
    return ctx;
}

static realmrun_err open_movie(void *user, const char *path, void **out)
{
    (void)user;
    *out = NULL;
    movie_decoder *d = calloc(1, sizeof *d);
    if (!d) return REALMRUN_E_NOMEM;
    if (!load(&d->a)) { free(d); return REALMRUN_E_UNSUPPORTED; }
    d->video_index = d->audio_index = -1;
    realmrun_err e = REALMRUN_E_INVALID;
    AVDictionary *options = NULL;

    d->format = d->a.avformat_alloc_context();
    if (!d->format) { e = REALMRUN_E_NOMEM; goto done; }
    d->format->max_streams = STREAM_CAP;
    d->format->max_index_size = 1024 * 1024;
    d->format->max_picture_buffer = REALMRUN_MOVIE_PIXELS * 4;
    if (d->a.av_dict_set(&options, "protocol_whitelist", "file", 0) < 0) {
        e = REALMRUN_E_NOMEM; goto done;
    }
    /* Forced smk demuxer; this reads only the header. Packets stream lazily in
     * next(), so open stays O(1) in movie length and never buffers the file. */
    int rc = d->a.avformat_open_input(&d->format, path, d->a.av_find_input_format("smk"), &options);
    d->a.av_dict_free(&options);
    options = NULL;
    if (rc < 0) goto done;
    if (!d->format->nb_streams || d->format->nb_streams > STREAM_CAP) goto done;
    for (unsigned i = 0; i < d->format->nb_streams; ++i) {
        const AVCodecParameters *p = d->format->streams[i]->codecpar;
        if (p->codec_id == AV_CODEC_ID_SMACKVIDEO && p->codec_type == AVMEDIA_TYPE_VIDEO) {
            if (d->video_index >= 0 || p->width <= 0 || p->height <= 0 ||
                p->width > (int)REALMRUN_MOVIE_W || p->height > (int)REALMRUN_MOVIE_H) goto done;
            d->video_index = (int)i;
        } else if (p->codec_type == AVMEDIA_TYPE_AUDIO) {
            const char *audio_decoder;
            if (d->audio_index >= 0 || p->sample_rate <= 0 || p->sample_rate > 192000 ||
                p->ch_layout.nb_channels < 1 || p->ch_layout.nb_channels > 2) continue;
            switch (p->codec_id) {
                case AV_CODEC_ID_SMACKAUDIO: audio_decoder = "smackaud"; break;
                case AV_CODEC_ID_PCM_U8: audio_decoder = "pcm_u8"; break;
                case AV_CODEC_ID_PCM_S16LE: audio_decoder = "pcm_s16le"; break;
                default: continue;
            }
            realmrun_err ae = REALMRUN_OK;
            d->audio_codec = open_codec(d, audio_decoder, (int)i, &ae);
            if (d->audio_codec) {
                d->audio_index = (int)i;
            } else if (ae == REALMRUN_E_NOMEM) {
                e = REALMRUN_E_NOMEM;
                goto done;
            }
        } else { e = REALMRUN_E_UNSUPPORTED; goto done; }
    }
    if (d->video_index < 0) goto done;
    d->time_base = d->format->streams[d->video_index]->time_base;
    if (d->time_base.num <= 0 || d->time_base.den <= 0) goto done;

    d->video_codec = open_codec(d, "smackvid", d->video_index, &e);
    if (!d->video_codec) goto done;

    /* One reusable packet and frame for the whole stream (see header comment). */
    d->packet = d->a.av_packet_alloc();
    d->frame = d->a.av_frame_alloc();
    if (!d->packet || !d->frame) { e = REALMRUN_E_NOMEM; goto done; }

    *out = d;
    d = NULL;
    e = REALMRUN_OK;
done:
    if (d) {
        d->a.av_dict_free(&options);
        close_movie(d);
    }
    return e;
}

static realmrun_err next_frame(void *decoder, realmrun_movie_frame *frame, int *got,
                               realmrun_movie_audio_sink sink, void *user)
{
    movie_decoder *d = decoder;
    *got = 0;
    for (;;) {
        /* One video frame per call; the codec may hold more for the next call. */
        int r = d->a.avcodec_receive_frame(d->video_codec, d->frame);
        if (r >= 0) {
            realmrun_err e = emit_video(d, d->frame, frame);
            d->a.av_frame_unref(d->frame);
            if (e != REALMRUN_OK) return e;
            *got = 1;
            return REALMRUN_OK;
        }
        if (r != AVERROR(EAGAIN) && r != AVERROR_EOF) return REALMRUN_E_INVALID;
        int video_eof = r == AVERROR_EOF, audio_eof = 1;
        if (d->audio_codec) {
            int ar;
            while ((ar = d->a.avcodec_receive_frame(d->audio_codec, d->frame)) >= 0) {
                realmrun_err e = emit_audio(d, d->frame, sink, user);
                d->a.av_frame_unref(d->frame);
                if (e != REALMRUN_OK) return e;
            }
            if (ar != AVERROR(EAGAIN) && ar != AVERROR_EOF) return REALMRUN_E_INVALID;
            audio_eof = ar == AVERROR_EOF;
        }
        if (video_eof && audio_eof) return REALMRUN_OK; /* end of stream */
        if (d->flushed) continue; /* draining buffered frames after flush */
        r = d->a.av_read_frame(d->format, d->packet);
        if (r == AVERROR_EOF) {
            if (d->a.avcodec_send_packet(d->video_codec, NULL) < 0) return REALMRUN_E_INVALID;
            if (d->audio_codec && d->a.avcodec_send_packet(d->audio_codec, NULL) < 0)
                return REALMRUN_E_INVALID;
            d->flushed = 1;
            continue;
        }
        if (r < 0) return REALMRUN_E_INVALID;
        int i = d->packet->stream_index;
        if (i < 0 || (unsigned)i >= d->format->nb_streams || d->packet->size < 0) {
            d->a.av_packet_unref(d->packet);
            return REALMRUN_E_INVALID;
        }
        if (d->packet->size > 8 * 1024 * 1024) {
            d->a.av_packet_unref(d->packet);
            return REALMRUN_E_OVERRUN;
        }
        AVCodecContext *codec = i == d->video_index ? d->video_codec
                              : i == d->audio_index ? d->audio_codec : NULL;
        if (codec && d->a.avcodec_send_packet(codec, d->packet) < 0) {
            d->a.av_packet_unref(d->packet);
            return REALMRUN_E_INVALID;
        }
        d->a.av_packet_unref(d->packet);
    }
}
#endif

const realmrun_movie_backend *realmrun_movie_libav_backend(void)
{
    static const realmrun_movie_backend backend = {available, open_movie, next_frame, close_movie};
    return &backend;
}
