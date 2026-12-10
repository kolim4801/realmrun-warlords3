/* SPDX-License-Identifier: GPL-3.0-or-later */
/* P1-UI-WIRING: save-slot enumeration (see save_slots.h). */
#define _POSIX_C_SOURCE 200809L

#include "save_slots.h"

#include <dirent.h>
#include <sys/stat.h>

#include <stdio.h>
#include <ctype.h>
#include <errno.h>
#include <string.h>

typedef enum { SAVE_NONE, SAVE_RRSV, SAVE_OTHER } save_kind;

static save_kind save_kind_for_name(const char *name)
{
    size_t n = strlen(name);
    if (n >= 4 && name[n - 4] == '.' &&
        tolower((unsigned char)name[n - 3]) == 's' &&
        tolower((unsigned char)name[n - 2]) == 'a' &&
        tolower((unsigned char)name[n - 1]) == 'v')
        return SAVE_OTHER;
    if (n >= 5 && name[n - 5] == '.' &&
        tolower((unsigned char)name[n - 4]) == 'r' &&
        tolower((unsigned char)name[n - 3]) == 'r' &&
        tolower((unsigned char)name[n - 2]) == 's' &&
        tolower((unsigned char)name[n - 1]) == 'v')
        return SAVE_RRSV;
    if (n >= 7 && name[n - 7] == '.' &&
        tolower((unsigned char)name[n - 6]) == 'r' &&
        tolower((unsigned char)name[n - 5]) == 'r' &&
        tolower((unsigned char)name[n - 4]) == 'p' &&
        tolower((unsigned char)name[n - 3]) == 'b' &&
        tolower((unsigned char)name[n - 2]) == 'e' &&
        tolower((unsigned char)name[n - 1]) == 'm')
        return SAVE_OTHER;
    return SAVE_NONE;
}

static int slot_after(const realmrun_save_slot *a, const realmrun_save_slot *b)
{
    /* Newest first; name ascending breaks mtime ties (deterministic). */
    if (a->mtime != b->mtime) return a->mtime < b->mtime;
    return strcmp(a->name, b->name) > 0;
}

int realmrun_save_slots_scan(const char *dir,
                             realmrun_save_slot *out, int max)
{
    if (!dir || !dir[0] || !out || max <= 0) return 0;
    DIR *d = opendir(dir);
    if (!d) return 0;
    int n = 0;
    struct dirent *e;
    for (;;) {
        errno = 0; /* per-call: body stat calls may set it */
        e = readdir(d);
        if (!e)
            break;
        save_kind kind = save_kind_for_name(e->d_name);
        if (kind == SAVE_NONE) continue;
        size_t dlen = strlen(e->d_name);
        if (dlen >= REALMRUN_SAVE_NAME_MAX) continue; /* no silent truncation */
        char path[REALMRUN_SAVE_NAME_MAX + 512];
        if (snprintf(path, sizeof(path), "%s/%s", dir, e->d_name) >=
            (int)sizeof(path))
            continue;
        struct stat st;
        if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) continue;
        realmrun_save_slot slot;
        memset(&slot, 0, sizeof(slot));
        memcpy(slot.name, e->d_name, dlen + 1);
        slot.mtime = (long long)st.st_mtime;
        if (kind == SAVE_RRSV && realmrun_savegame_peek_meta(path, &slot.meta) == REALMRUN_OK)
            slot.has_meta = 1;
        if (n < max) {
            out[n++] = slot;
            /* insertion sort keeps the newest-first order without alloc */
            for (int i = n - 1; i > 0 && slot_after(&out[i - 1], &out[i]); i--) {
                realmrun_save_slot t = out[i - 1];
                out[i - 1] = out[i];
                out[i] = t;
            }
        } else if (slot_after(&out[n - 1], &slot)) {
            /* newer than the oldest of a full list: replace and re-place */
            out[n - 1] = slot;
            for (int i = n - 1; i > 0 && slot_after(&out[i - 1], &out[i]); i--) {
                realmrun_save_slot t = out[i - 1];
                out[i - 1] = out[i];
                out[i] = t;
            }
        }
    }
    int read_err = (errno != 0); /* partial results are not trusted for selection */
    closedir(d);
    return read_err ? -1 : n; /* -1 = read error, 0 = clean empty */
}
