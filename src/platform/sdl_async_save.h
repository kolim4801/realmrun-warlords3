/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_SDL_ASYNC_SAVE_H
#define REALMRUN_SDL_ASYNC_SAVE_H

#include <stddef.h>
#include <stdint.h>

/* Call these functions from the main thread. submit always takes ownership of
 * blob, including for invalid arguments; it must be allocated with malloc.
 * dir is copied before submit returns. */
void sdl_async_save_init(void);
void sdl_async_save_submit(const char *dir, uint8_t *blob, size_t len);
void sdl_async_save_flush(void);
void sdl_async_save_shutdown(void);

#endif
