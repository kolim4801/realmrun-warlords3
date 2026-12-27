/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE /* macOS hides mkdtemp under strict POSIX */
#include "test_util.h"
#include "../src/core/movie.h"

#include <string.h>
#include <unistd.h>
#ifdef _WIN32
#include <ctype.h>
#endif

/* All video/palette/audio bytes are authored here, no movie fixture. */
typedef struct {
    int present, opens, closes, nexts, allocations;
    int fail_open, fail_next, bad_frame, frames;
    unsigned index;
    uint8_t pixels[4], palette[768];
} fake;

static int fake_available(void *user) { return ((fake *)user)->present; }
static realmrun_err fake_open(void *user, const char *path, void **out)
{
    fake *f = user;
    CHECK(strstr(path, "Clip.bin") != NULL);
    f->opens++;
    f->index = 0;
    /* Count every fake allocation. next only reuses this open-time storage. */
    fake **decoder = malloc(sizeof *decoder);
    f->allocations++;
    if (!decoder) return REALMRUN_E_NOMEM;
    *decoder = f;
    *out = decoder;
    return f->fail_open ? REALMRUN_E_TRUNCATED : REALMRUN_OK;
}
static realmrun_err fake_next(void *decoder, realmrun_movie_frame *frame, int *got,
                              realmrun_movie_audio_sink sink, void *user)
{
    fake *f = *(fake **)decoder;
    f->nexts++;
    *got = 0;
    if (f->fail_next) return REALMRUN_E_TRUNCATED;
    if (f->index == (unsigned)f->frames) return REALMRUN_OK;
    f->palette[3] = (uint8_t)(10 + f->index);
    *frame = (realmrun_movie_frame){f->pixels, sizeof f->pixels, 2,
        2, 2, REALMRUN_MOVIE_INDEX8, f->palette, 40};
    if (f->bad_frame) frame->stride = 0;
    int16_t samples[] = {-32768, 32767, 0, 42};
    if (sink) sink(user, samples, 2, 22050, 2);
    f->index++;
    *got = 1;
    return REALMRUN_OK;
}
static void fake_close(void *decoder)
{
    fake *f = *(fake **)decoder;
    f->closes++;
    free(decoder);
}
static const realmrun_movie_backend fake_backend = {fake_available, fake_open, fake_next, fake_close};

static void audio(void *user, const int16_t *samples, size_t frames, unsigned rate, unsigned channels)
{
    int *calls = user;
    (*calls)++;
    CHECK(frames == 2 && rate == 22050 && channels == 2);
    CHECK(samples[0] == -32768 && samples[1] == 32767 && samples[3] == 42);
}

static void conversion(uint8_t *pixels)
{
    uint8_t pal[768] = {0}, out[768];
    uint8_t indexed[] = {1, 2, 99, 3, 4}; /* 2 rows, padded stride */
    pal[3] = 255;
    pal[7] = 255;
    pal[11] = 255;
    realmrun_movie_frame f = {indexed, sizeof indexed, 3, 2, 2,
        REALMRUN_MOVIE_INDEX8, pal, 1};
    CHECK(realmrun_movie_convert(&f, pixels, REALMRUN_MOVIE_PIXELS, out) == REALMRUN_OK);
    CHECK(memcmp(out, pal, 768) == 0);
    CHECK(pixels[0] == 0 && pixels[79] == 0 && pixels[80] == 1);
    CHECK(pixels[319] == 1 && pixels[320] == 2 && pixels[559] == 2 && pixels[560] == 0);
    CHECK(pixels[240 * 640 + 80] == 3 && pixels[479 * 640 + 559] == 4);
    CHECK(realmrun_movie_convert(&f, pixels, REALMRUN_MOVIE_PIXELS-1, out) == REALMRUN_E_OVERRUN);
    f.data_size--;
    CHECK(realmrun_movie_convert(&f, pixels, REALMRUN_MOVIE_PIXELS, out) == REALMRUN_E_INVALID);
    f.data_size++;
    f.stride = SIZE_MAX;
    CHECK(realmrun_movie_convert(&f, pixels, REALMRUN_MOVIE_PIXELS, out) == REALMRUN_E_INVALID);
    f.stride = 3;
    f.palette = NULL;
    CHECK(realmrun_movie_convert(&f, pixels, REALMRUN_MOVIE_PIXELS, out) == REALMRUN_E_INVALID);
    uint8_t rgb[] = {255, 0, 0, 0, 255, 0, 0, 0, 255, 255, 255, 255};
    f = (realmrun_movie_frame){rgb, sizeof rgb, 6, 2, 2, REALMRUN_MOVIE_RGB24, NULL, 1};
    CHECK(realmrun_movie_convert(&f, pixels, REALMRUN_MOVIE_PIXELS, out) == REALMRUN_OK);
    CHECK(pixels[80] == 224 && pixels[320] == 28);
    CHECK(pixels[240 * 640 + 80] == 3 && pixels[240 * 640 + 320] == 255);
    CHECK(out[224*3] == 255 && out[224*3+1] == 0 && out[224*3+2] == 0);
    CHECK(out[28*3+1] == 255 && out[3*3+2] == 255);
    uint8_t previous[768];
    memcpy(previous, out, 768);
    CHECK(realmrun_movie_convert(&f, pixels, REALMRUN_MOVIE_PIXELS, out) == REALMRUN_OK);
    CHECK(memcmp(previous, out, 768) == 0);
    f.width = 641;
    CHECK(realmrun_movie_convert(&f, pixels, REALMRUN_MOVIE_PIXELS, out) == REALMRUN_E_INVALID);
    f.width = 0;
    CHECK(realmrun_movie_convert(&f, pixels, REALMRUN_MOVIE_PIXELS, out) == REALMRUN_E_INVALID);
    CHECK(realmrun_movie_convert(NULL, pixels, REALMRUN_MOVIE_PIXELS, out) == REALMRUN_E_INVALID);
    /* Wide image: vertical borders; black need not be palette index zero. */
    memset(pal, 255, sizeof pal);
    memset(pal+15, 0, 3);
    f = (realmrun_movie_frame){indexed, 2, 2, 2, 1, REALMRUN_MOVIE_INDEX8, pal, 1};
    CHECK(realmrun_movie_convert(&f, pixels, REALMRUN_MOVIE_PIXELS, out) == REALMRUN_OK);
    CHECK(pixels[0] == 5 && pixels[80*640] == 1 && pixels[400*640] == 5);
}

static void state_machine(realmrun_vfs *vfs, uint8_t *pixels)
{
    fake f = {.present = 1, .frames = 2, .pixels = {1, 2, 3, 4}};
    int audio_calls = 0;
    realmrun_movie_config config = {1, UINT64_C(2147483648), audio, &audio_calls};
    realmrun_movie m;
    realmrun_movie_init(&m, &config, &fake_backend, &f);
    CHECK(m.state == REALMRUN_MOVIE_STOPPED);
    uint8_t pal[768];
    int got = 99;
    CHECK(realmrun_movie_next(&m, pixels, REALMRUN_MOVIE_PIXELS, pal, &got) == REALMRUN_OK && !got);
    CHECK(realmrun_movie_open(&m, vfs, "clip.BIN") == REALMRUN_OK);
    CHECK(m.state == REALMRUN_MOVIE_PLAYING && f.opens == 1);
    int allocations = f.allocations;
    realmrun_movie_set_paused(&m, 1);
    CHECK(realmrun_movie_next(&m, pixels, REALMRUN_MOVIE_PIXELS, pal, &got) == REALMRUN_OK && !got);
    CHECK(f.nexts == 0 && audio_calls == 0);
    realmrun_movie_set_paused(&m, 0);
    CHECK(realmrun_movie_next(&m, pixels, 4, pal, &got) == REALMRUN_E_OVERRUN && !got);
    CHECK(f.nexts == 0);
    CHECK(realmrun_movie_next(&m, pixels, REALMRUN_MOVIE_PIXELS, pal, &got) == REALMRUN_OK && got);
    CHECK(m.duration_ms == 40 && pal[3] == 10 && audio_calls == 1);
    CHECK(realmrun_movie_next(&m, pixels, REALMRUN_MOVIE_PIXELS, pal, &got) == REALMRUN_OK && got);
    CHECK(pal[3] == 11 && audio_calls == 2);
    CHECK(realmrun_movie_next(&m, pixels, REALMRUN_MOVIE_PIXELS, pal, &got) == REALMRUN_OK && !got);
    CHECK(m.state == REALMRUN_MOVIE_ENDED && f.closes == 1 && !m.decoder);
    CHECK(f.allocations == allocations); /* every next, pause and EOF */
    CHECK(realmrun_movie_next(&m, pixels, REALMRUN_MOVIE_PIXELS, pal, &got) == REALMRUN_OK && !got);
    CHECK(f.nexts == 3);
    CHECK(realmrun_movie_open(&m, vfs, "clip.bin") == REALMRUN_OK);
    allocations = f.allocations;
    realmrun_movie_input(&m);
    CHECK(m.state == REALMRUN_MOVIE_SKIPPED && f.closes == 2);
    realmrun_movie_input(&m);
    CHECK(f.closes == 2);
    CHECK(realmrun_movie_next(&m, pixels, REALMRUN_MOVIE_PIXELS, pal, &got) == REALMRUN_OK && !got);
    CHECK(f.allocations == allocations);
    f.fail_open = 1;
    CHECK(realmrun_movie_open(&m, vfs, "clip.bin") == REALMRUN_E_TRUNCATED);
    CHECK(m.state == REALMRUN_MOVIE_ERROR && f.closes == 3 && !m.decoder);
    CHECK(realmrun_movie_next(&m, pixels, REALMRUN_MOVIE_PIXELS, pal, &got) == REALMRUN_E_TRUNCATED && !got);
    f.fail_open = 0;
    CHECK(realmrun_movie_open(&m, vfs, "clip.bin") == REALMRUN_OK);
    f.fail_next = 1;
    CHECK(realmrun_movie_next(&m, pixels, REALMRUN_MOVIE_PIXELS, pal, &got) == REALMRUN_E_TRUNCATED && !got);
    CHECK(m.state == REALMRUN_MOVIE_ERROR && f.closes == 4);
    f.fail_next = 0;
    f.bad_frame = 1;
    CHECK(realmrun_movie_open(&m, vfs, "clip.bin") == REALMRUN_OK);
    CHECK(realmrun_movie_next(&m, pixels, REALMRUN_MOVIE_PIXELS, pal, &got) == REALMRUN_E_INVALID && !got);
    CHECK(m.state == REALMRUN_MOVIE_ERROR && f.closes == 5);
    f.bad_frame = 0;
    CHECK(realmrun_movie_open(&m, vfs, "missing") == REALMRUN_E_NOT_FOUND);
    CHECK(realmrun_movie_open(&m, vfs, "clip.bin") == REALMRUN_OK);
    CHECK(realmrun_movie_open(&m, vfs, "clip.bin") == REALMRUN_OK); /* reopen closes previous */
    CHECK(f.closes == 6);
    realmrun_movie_close(&m);
    realmrun_movie_close(&m);
    CHECK(m.state == REALMRUN_MOVIE_STOPPED && f.closes == 7);
    CHECK(realmrun_movie_next(NULL, pixels, REALMRUN_MOVIE_PIXELS, pal, &got) == REALMRUN_E_INVALID);
}

static void sink_gating(realmrun_vfs *vfs, uint8_t *pixels)
{
    /* T-M2-04/T-M2-05 follow-up: the audio sink fires only while PLAYING.
     * A skipped movie never reaches the backend; a NULL sink (no device /
     * --no-audio) plays the whole clip video-only, unchanged. */
    fake f = {.present = 1, .frames = 1, .pixels = {9, 8, 7, 6}};
    int calls = 0;
    uint8_t pal[768];
    int got = 1;

    realmrun_movie_config skip = {1, UINT64_C(2147483648), audio, &calls};
    realmrun_movie m;
    realmrun_movie_init(&m, &skip, &fake_backend, &f);
    CHECK(realmrun_movie_open(&m, vfs, "clip.BIN") == REALMRUN_OK);
    realmrun_movie_input(&m);
    CHECK(realmrun_movie_next(&m, pixels, REALMRUN_MOVIE_PIXELS, pal, &got)
          == REALMRUN_OK && !got);
    CHECK(m.state == REALMRUN_MOVIE_SKIPPED && calls == 0 && f.nexts == 0);

    /* NULL sink: the clip plays through, the backend observes sink == NULL
     * (video-only, the --no-audio / closed-device path stays unchanged). */
    realmrun_movie_config quiet = {1, UINT64_C(2147483648), NULL, NULL};
    realmrun_movie_init(&m, &quiet, &fake_backend, &f);
    CHECK(realmrun_movie_open(&m, vfs, "clip.BIN") == REALMRUN_OK);
    CHECK(realmrun_movie_next(&m, pixels, REALMRUN_MOVIE_PIXELS, pal, &got)
          == REALMRUN_OK && got);
    CHECK(realmrun_movie_next(&m, pixels, REALMRUN_MOVIE_PIXELS, pal, &got)
          == REALMRUN_OK && !got);
    CHECK(m.state == REALMRUN_MOVIE_ENDED && calls == 0 && f.nexts == 2);
    realmrun_movie_close(&m);
}

static void gating(realmrun_vfs *vfs)
{
    fake f = {.present = 1};
    realmrun_movie m;
    realmrun_movie_config config = {-1, UINT64_C(1073741824), NULL, NULL};
    realmrun_movie_init(&m, &config, &fake_backend, &f);
    CHECK(realmrun_movie_low_ram(0) == 0);
    CHECK(realmrun_movie_low_ram(1) == 1);
    CHECK(realmrun_movie_low_ram(UINT64_C(1073741824)) == 1);
    CHECK(realmrun_movie_low_ram(UINT64_C(1073741825)) == 0);
    CHECK(!realmrun_movie_enabled(&m) && !realmrun_movie_available(&m));
    CHECK(realmrun_movie_open(&m, vfs, "missing") == REALMRUN_E_UNSUPPORTED);
    CHECK(f.opens == 0);
    m.config.enabled = 1;
    CHECK(realmrun_movie_available(&m));
    CHECK(setenv("REALMRUN_NO_MOVIES", "1", 1) == 0);
    CHECK(!realmrun_movie_enabled(&m));
    CHECK(realmrun_movie_open(&m, vfs, "clip.bin") == REALMRUN_E_UNSUPPORTED);
    CHECK(unsetenv("REALMRUN_NO_MOVIES") == 0);
    m.config.enabled = 0;
    CHECK(realmrun_movie_open(&m, vfs, "clip.bin") == REALMRUN_E_UNSUPPORTED);
    m.config.enabled = -1;
    m.config.ram_bytes++;
    CHECK(realmrun_movie_available(&m));
    f.present = 0;
    CHECK(!realmrun_movie_available(&m));
    CHECK(realmrun_movie_open(&m, vfs, "clip.bin") == REALMRUN_E_UNSUPPORTED);
    CHECK(f.opens == 0);
    realmrun_movie_close(&m);
    realmrun_movie_init(&m, NULL, NULL, NULL);
    CHECK(m.config.enabled == -1);
    realmrun_movie_close(&m);
}

static void system_backend(realmrun_vfs *vfs, const char *path)
{
    realmrun_movie m;
    realmrun_movie_config config = {1, 0, NULL, NULL};
    const char *env = getenv("REALMRUN_LIBAV_DIR");
    char *saved_env = env ? strdup(env) : NULL;
    CHECK(!env || saved_env != NULL);
    if (env && !saved_env) return;
    realmrun_movie_init(&m, &config, NULL, NULL);
    int present = realmrun_movie_available(&m);
    {
        CHECK(setenv("REALMRUN_LIBAV_DIR", "/nonexistent/realmrun-libav-test-dir", 1) == 0);
        int fallback_present = realmrun_movie_available(&m);
        if (!saved_env) CHECK(fallback_present == present);
    }
    if (saved_env) {
        CHECK(setenv("REALMRUN_LIBAV_DIR", saved_env, 1) == 0);
        free(saved_env);
    } else {
        CHECK(unsetenv("REALMRUN_LIBAV_DIR") == 0);
    }
    fprintf(stderr, "test_movie: runtime backend %s\n", present ? "loaded" : "unavailable (stub/runtime)");
    realmrun_err expected = present ? REALMRUN_E_INVALID : REALMRUN_E_UNSUPPORTED;
    for (int i = 0; i < 3; ++i) {
        CHECK(realmrun_movie_open(&m, vfs, "clip.bin") == expected);
        CHECK(m.state == REALMRUN_MOVIE_ERROR && !m.decoder);
        realmrun_movie_close(&m);
    }
    /* Public magic followed by zeroes: exercise libav's rejecting open path
     * and partial-context cleanup, without creating a playable SMK fixture. */
    FILE *fp = fopen(path, "wb");
    CHECK(fp != NULL);
    if (fp) {
        uint8_t invalid[104] = {'S', 'M', 'K', '2'};
        CHECK(fwrite(invalid, 1, sizeof invalid, fp) == sizeof invalid);
        CHECK(fclose(fp) == 0);
        realmrun_err e = realmrun_movie_open(&m, vfs, "clip.bin");
        CHECK(e != REALMRUN_OK && !m.decoder);
        if (!present) CHECK(e == REALMRUN_E_UNSUPPORTED);
    }
    realmrun_movie_close(&m);
}

static void count_audio(void *user, const int16_t *samples, size_t frames,
                        unsigned rate, unsigned channels)
{
    size_t *count = user;
    CHECK(samples != NULL && rate > 0 && channels > 0);
    *count += frames;
}

static void real_smk(const char *path, uint8_t *pixels)
{
    const char *slash = strrchr(path, '/');
#ifdef _WIN32
    const char *backslash = strrchr(path, '\\');
    if (backslash && (!slash || backslash > slash)) slash = backslash;
#endif
    const char *name = slash ? slash + 1 : path;
    size_t len = slash ? (size_t)(slash - path) : 1;
    if (slash && !len) len = 1;
#ifdef _WIN32
    if (slash && len == 2 && isalpha((unsigned char)path[0]) && path[1] == ':') len = 3;
#endif
    char *dir = malloc(len + 1);
    CHECK(dir != NULL);
    if (!dir) return;
    if (slash) memcpy(dir, path, len);
    else dir[0] = '.';
    dir[len] = '\0';

    realmrun_vfs *vfs = NULL;
    realmrun_err e = realmrun_vfs_open(&vfs, dir, NULL, NULL);
    CHECK(e == REALMRUN_OK);
    free(dir);
    if (e != REALMRUN_OK) return;
    size_t audio_frames = 0;
    realmrun_movie_config config = {1, 0, count_audio, &audio_frames};
    realmrun_movie m;
    realmrun_movie_init(&m, &config, NULL, NULL);
    e = realmrun_movie_open(&m, vfs, name);
    CHECK(e == REALMRUN_OK);
    if (e == REALMRUN_OK) {
        uint8_t palette[768];
        for (int i = 0; i < 5; ++i) {
            int got = 0;
            e = realmrun_movie_next(&m, pixels, REALMRUN_MOVIE_PIXELS, palette, &got);
            CHECK(e == REALMRUN_OK && got == 1);
            if (e != REALMRUN_OK || !got) break;
            CHECK(m.duration_ms > 0);
        }
        fprintf(stderr, "test_movie: real SMK audio frames: %zu\n", audio_frames);
        CHECK(audio_frames > 0);
    }
    realmrun_movie_close(&m);
    realmrun_vfs_close(vfs);
}

int main(void)
{
    CHECK(unsetenv("REALMRUN_NO_MOVIES") == 0);
    const char *tmpdir = getenv("TMPDIR");
    if (!tmpdir || !*tmpdir)
        tmpdir = access("/srv/storage/tmp", W_OK | X_OK) == 0 ? "/srv/storage/tmp" : "/tmp";
    char root[1024];
    int n = snprintf(root, sizeof root, "%s/realmrun-movie-XXXXXX", tmpdir);
    CHECK(n > 0 && (size_t)n < sizeof root);
    if (n <= 0 || (size_t)n >= sizeof root || !mkdtemp(root)) {
        CHECK(0);
        TEST_EXIT();
    }
    char path[1100];
    snprintf(path, sizeof path, "%s/Clip.bin", root);
    FILE *fp = fopen(path, "wb");
    CHECK(fp != NULL);
    if (!fp) TEST_EXIT();
    CHECK(fputs("synthetic non-movie input", fp) >= 0);
    CHECK(fclose(fp) == 0);
    realmrun_vfs *vfs = NULL;
    CHECK(realmrun_vfs_open(&vfs, root, NULL, NULL) == REALMRUN_OK);
    uint8_t *pixels = malloc(REALMRUN_MOVIE_PIXELS);
    CHECK(pixels != NULL);
    if (vfs && pixels) {
        conversion(pixels);
        state_machine(vfs, pixels);
        sink_gating(vfs, pixels);
        gating(vfs);
        system_backend(vfs, path);
        const char *smk = getenv("REALMRUN_TEST_SMK");
        if (smk && *smk) real_smk(smk, pixels);
    }
    free(pixels);
    realmrun_vfs_close(vfs);
    CHECK(remove(path) == 0);
    CHECK(rmdir(root) == 0);
    TEST_EXIT();
}
