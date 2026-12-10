/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include <SDL.h>
#include <ctype.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../src/core/bmp.h"
#include "../src/core/error.h"
#include "../src/core/pcx.h"
#include "../src/core/vfs.h"

static int read_whole_file(const char *path, unsigned char **out_data, size_t *out_len)
{
    int fd = open(path, O_RDONLY | O_NONBLOCK);
    if (fd < 0) return -1;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        close(fd);
        return -1;
    }
    FILE *f = fdopen(fd, "rb");
    if (!f) {
        close(fd);
        return -1;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return -1;
    }
    long size = ftell(f);
    if (size < 0 || (size_t)size > (64u * 1024u * 1024u) || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return -1;
    }
    unsigned char *buf = malloc((size_t)size > 0 ? (size_t)size : 1);
    if (!buf) {
        fclose(f);
        return -1;
    }
    size_t got = size > 0 ? fread(buf, 1, (size_t)size, f) : 0;
    fclose(f);
    if (got != (size_t)size) {
        free(buf);
        return -1;
    }
    *out_data = buf;
    *out_len = (size_t)size;
    return 0;
}

static int write_ppm(const char *path, const realmrun_pcx *img)
{
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    fprintf(f, "P6\n%u %u\n255\n", img->width, img->height);
    for (size_t i = 0; i < (size_t)img->width * img->height; i++) {
        uint8_t idx = img->pixels[i];
        if (fwrite(img->palette + 3u * idx, 1, 3, f) != 3) {
            fclose(f);
            return -1;
        }
    }
    fclose(f);
    return 0;
}

/* Case-insensitive test for a trailing ".bmp" extension. */
static int has_bmp_ext(const char *path)
{
    size_t n = strlen(path);
    if (n < 4) return 0;
    const char *e = path + n - 4;
    return e[0] == '.' && tolower((unsigned char)e[1]) == 'b' &&
           tolower((unsigned char)e[2]) == 'm' && tolower((unsigned char)e[3]) == 'p';
}

static void compute_fit_rect(int img_w, int img_h, int win_w, int win_h, SDL_Rect *out)
{
    double scale_x = (double)win_w / img_w;
    double scale_y = (double)win_h / img_h;
    double scale = scale_x < scale_y ? scale_x : scale_y;
    if (scale <= 0.0) scale = 1.0;
    int dst_w = (int)(img_w * scale);
    int dst_h = (int)(img_h * scale);
    out->w = dst_w;
    out->h = dst_h;
    out->x = (win_w - dst_w) / 2;
    out->y = (win_h - dst_h) / 2;
}

int main(int argc, char **argv)
{
    const char *data_dir = NULL;
    const char *file_arg = NULL;
    const char *dump_path = NULL;
    int fullscreen = 0;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--data") == 0 && i + 1 < argc) {
            data_dir = argv[++i];
        } else if (strcmp(argv[i], "--dump") == 0 && i + 1 < argc) {
            dump_path = argv[++i];
        } else if (strcmp(argv[i], "--fullscreen") == 0) {
            fullscreen = 1;
        } else if (!file_arg) {
            file_arg = argv[i];
        } else {
            fprintf(stderr, "realmrun-view: unexpected argument '%s'\n", argv[i]);
            return 1;
        }
    }

    if (!file_arg) {
        fprintf(stderr, "usage: realmrun-view [--data DIR] [--fullscreen] FILE.pcx|FILE.bmp [--dump out.ppm]\n");
        return 1;
    }

    unsigned char *data = NULL;
    size_t len = 0;
    realmrun_vfs *vfs = NULL;

    if (data_dir) {
        realmrun_err verr = realmrun_vfs_open(&vfs, data_dir, NULL, NULL);
        if (verr != REALMRUN_OK) {
            fprintf(stderr, "realmrun-view: cannot open data root '%s': %s\n", data_dir,
                    realmrun_strerror(verr));
            return 1;
        }
        verr = realmrun_vfs_read_file(vfs, file_arg, &data, &len);
        realmrun_vfs_close(vfs);
        if (verr != REALMRUN_OK) {
            fprintf(stderr, "realmrun-view: cannot read '%s': %s\n", file_arg, realmrun_strerror(verr));
            return 1;
        }
    } else {
        if (read_whole_file(file_arg, &data, &len) != 0) {
            fprintf(stderr, "realmrun-view: cannot read '%s'\n", file_arg);
            return 1;
        }
    }

    /* PCX and BMP decode into the same shape (indices + 768-byte RGB palette);
     * carry both in a realmrun_pcx and free with realmrun_pcx_free either way. */
    realmrun_pcx img;
    realmrun_err derr;
    if (has_bmp_ext(file_arg)) {
        realmrun_bmp bmp;
        derr = realmrun_bmp_decode(data, len, &bmp);
        if (derr == REALMRUN_OK) {
            memset(&img, 0, sizeof(img));
            img.width = bmp.width;
            img.height = bmp.height;
            img.pixels = bmp.pixels; /* ownership transferred to img */
            memcpy(img.palette, bmp.palette, sizeof(img.palette));
        }
    } else {
        derr = realmrun_pcx_decode(data, len, &img);
    }
    free(data);
    if (derr != REALMRUN_OK) {
        fprintf(stderr, "realmrun-view: cannot decode '%s': %s\n", file_arg, realmrun_strerror(derr));
        return 1;
    }

    printf("%s: %ux%u\n", file_arg, img.width, img.height);

    if (dump_path) {
        int werr = write_ppm(dump_path, &img);
        realmrun_pcx_free(&img);
        if (werr != 0) {
            fprintf(stderr, "realmrun-view: cannot write '%s'\n", dump_path);
            return 1;
        }
        return 0;
    }

    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        fprintf(stderr, "realmrun-view: SDL_Init failed: %s\n", SDL_GetError());
        realmrun_pcx_free(&img);
        return 1;
    }

    SDL_Window *window = SDL_CreateWindow(file_arg, SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED,
                                           img.width, img.height,
                                           SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI |
                                               (fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0));
    if (!window) {
        fprintf(stderr, "realmrun-view: SDL_CreateWindow failed: %s\n", SDL_GetError());
        SDL_Quit();
        realmrun_pcx_free(&img);
        return 1;
    }

    SDL_Renderer *renderer = SDL_CreateRenderer(window, -1, 0);
    if (!renderer) {
        fprintf(stderr, "realmrun-view: SDL_CreateRenderer failed: %s\n", SDL_GetError());
        SDL_DestroyWindow(window);
        SDL_Quit();
        realmrun_pcx_free(&img);
        return 1;
    }

    unsigned char *rgba = malloc((size_t)img.width * img.height * 4u);
    if (!rgba) {
        fprintf(stderr, "realmrun-view: out of memory\n");
        SDL_DestroyRenderer(renderer);
        SDL_DestroyWindow(window);
        SDL_Quit();
        realmrun_pcx_free(&img);
        return 1;
    }
    for (size_t i = 0; i < (size_t)img.width * img.height; i++) {
        uint8_t idx = img.pixels[i];
        const uint8_t *rgb = img.palette + 3u * idx;
        rgba[4 * i + 0] = rgb[0];
        rgba[4 * i + 1] = rgb[1];
        rgba[4 * i + 2] = rgb[2];
        rgba[4 * i + 3] = 0xFF;
    }

    SDL_Texture *texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32,
                                              SDL_TEXTUREACCESS_STATIC, img.width, img.height);
    if (!texture || SDL_UpdateTexture(texture, NULL, rgba, img.width * 4) != 0) {
        fprintf(stderr, "realmrun-view: texture setup failed: %s\n", SDL_GetError());
        free(rgba);
        if (texture) SDL_DestroyTexture(texture);
        SDL_DestroyRenderer(renderer);
        SDL_DestroyWindow(window);
        SDL_Quit();
        realmrun_pcx_free(&img);
        return 1;
    }
    free(rgba);
    SDL_SetTextureScaleMode(texture, SDL_ScaleModeNearest);

    int running = 1;
    int need_redraw = 1;
    while (running) {
        SDL_Event ev;
        if (!SDL_WaitEvent(&ev)) break;
        do {
            if (ev.type == SDL_QUIT) {
                running = 0;
            } else if (ev.type == SDL_KEYDOWN && ev.key.keysym.sym == SDLK_ESCAPE) {
                running = 0;
            } else if (ev.type == SDL_WINDOWEVENT &&
                       (ev.window.event == SDL_WINDOWEVENT_RESIZED ||
                        ev.window.event == SDL_WINDOWEVENT_EXPOSED)) {
                need_redraw = 1;
            }
        } while (running && SDL_PollEvent(&ev));

        if (!running) break;
        if (need_redraw) {
            int win_w, win_h;
            if (SDL_GetRendererOutputSize(renderer, &win_w, &win_h) != 0)
                SDL_GetWindowSize(window, &win_w, &win_h);
            SDL_Rect dst;
            compute_fit_rect(img.width, img.height, win_w, win_h, &dst);

            SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
            SDL_RenderClear(renderer);
            SDL_RenderCopy(renderer, texture, NULL, &dst);
            SDL_RenderPresent(renderer);
            need_redraw = 0;
        }
    }

    SDL_DestroyTexture(texture);
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    realmrun_pcx_free(&img);
    return 0;
}
