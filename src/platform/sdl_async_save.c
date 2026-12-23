/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "sdl_async_save.h"

#include <SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <windows.h>
#endif

static struct {
    SDL_mutex *mutex;
    SDL_cond *cond;
    SDL_Thread *thread;
    char *dir;
    uint8_t *blob;
    size_t len;
    int has_pending;
    int writing;
    int quit;
} save_state;

static int replace_file(const char *src, const char *dst)
{
#ifdef _WIN32
    return MoveFileExA(src, dst, MOVEFILE_REPLACE_EXISTING) ? 0 : -1;
#else
    return rename(src, dst);
#endif
}

static int is_regular_file(const char *path)
{
#ifdef _WIN32
    struct _stat st;
    return _stat(path, &st) == 0 && (st.st_mode & _S_IFMT) == _S_IFREG;
#else
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
#endif
}

static void write_save(const char *dir, const uint8_t *blob, size_t len)
{
    size_t n = strlen(dir);
    if (n > SIZE_MAX - 32)
        return;
    size_t cap = n + 32;
    char *src = malloc(cap), *dst = malloc(cap);
    if (!src || !dst) {
        free(src);
        free(dst);
        return;
    }
    snprintf(src, cap, "%s/autosave_tmp.rrsv", dir);
    FILE *file = fopen(src, "wb");
    if (file) {
        int ok = fwrite(blob, 1, len, file) == len;
        if (fflush(file) != 0)
            ok = 0;
        if (fclose(file) != 0)
            ok = 0;
        if (ok) {
            for (int i = 4; i >= 1; --i) {
                snprintf(src, cap, "%s/autosave_%d.rrsv", dir, i);
                snprintf(dst, cap, "%s/autosave_%d.rrsv", dir, i + 1);
                if (is_regular_file(src))
                    (void)replace_file(src, dst);
            }
            snprintf(src, cap, "%s/autosave_tmp.rrsv", dir);
            snprintf(dst, cap, "%s/autosave_1.rrsv", dir);
            (void)replace_file(src, dst);
        } else {
            (void)remove(src);
        }
    }
    free(src);
    free(dst);
}

static int save_worker(void *unused)
{
    (void)unused;
    SDL_LockMutex(save_state.mutex);
    for (;;) {
        while (!save_state.has_pending && !save_state.quit)
            SDL_CondWait(save_state.cond, save_state.mutex);
        if (!save_state.has_pending && save_state.quit)
            break;
        char *dir = save_state.dir;
        uint8_t *blob = save_state.blob;
        size_t len = save_state.len;
        save_state.dir = NULL;
        save_state.blob = NULL;
        save_state.has_pending = 0;
        save_state.writing = 1;
        SDL_UnlockMutex(save_state.mutex);
        write_save(dir, blob, len);
        free(dir);
        free(blob);
        SDL_LockMutex(save_state.mutex);
        save_state.writing = 0;
        SDL_CondBroadcast(save_state.cond);
    }
    SDL_UnlockMutex(save_state.mutex);
    return 0;
}

void sdl_async_save_init(void)
{
    if (save_state.thread)
        return;
    save_state.mutex = SDL_CreateMutex();
    if (!save_state.mutex)
        return;
    save_state.cond = SDL_CreateCond();
    if (save_state.cond)
        save_state.thread = SDL_CreateThread(save_worker, "rr_autosave", NULL);
    if (!save_state.thread) {
        if (save_state.cond)
            SDL_DestroyCond(save_state.cond);
        SDL_DestroyMutex(save_state.mutex);
        memset(&save_state, 0, sizeof(save_state));
    }
}

void sdl_async_save_submit(const char *dir, uint8_t *blob, size_t len)
{
    if (!dir || !*dir || !blob || !len) {
        free(blob);
        return;
    }
    if (!save_state.thread || getenv("REALMRUN_AUTOSAVE_TEST")) {
        sdl_async_save_flush();
        write_save(dir, blob, len);
        free(blob);
        return;
    }
    size_t n = strlen(dir);
    char *copy = n == SIZE_MAX ? NULL : malloc(n + 1);
    if (!copy) {
        sdl_async_save_flush();
        write_save(dir, blob, len);
        free(blob);
        return;
    }
    memcpy(copy, dir, n + 1);
    SDL_LockMutex(save_state.mutex);
    free(save_state.dir);
    free(save_state.blob);
    save_state.dir = copy;
    save_state.blob = blob;
    save_state.len = len;
    save_state.has_pending = 1;
    SDL_CondSignal(save_state.cond);
    SDL_UnlockMutex(save_state.mutex);
}

void sdl_async_save_flush(void)
{
    if (!save_state.thread)
        return;
    SDL_LockMutex(save_state.mutex);
    while (save_state.writing || save_state.has_pending)
        SDL_CondWait(save_state.cond, save_state.mutex);
    SDL_UnlockMutex(save_state.mutex);
}

void sdl_async_save_shutdown(void)
{
    if (!save_state.thread)
        return;
    SDL_LockMutex(save_state.mutex);
    save_state.quit = 1;
    SDL_CondSignal(save_state.cond);
    SDL_UnlockMutex(save_state.mutex);
    SDL_WaitThread(save_state.thread, NULL);
    free(save_state.dir);
    free(save_state.blob);
    SDL_DestroyCond(save_state.cond);
    SDL_DestroyMutex(save_state.mutex);
    memset(&save_state, 0, sizeof(save_state));
}
