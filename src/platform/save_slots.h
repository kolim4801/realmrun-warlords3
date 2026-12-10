/* SPDX-License-Identifier: GPL-3.0-or-later */
/* P1-UI-WIRING: save-slot enumeration for the menu Load screen.
 * Pure C11 + POSIX dirent (no SDL), so the headless script gate
 * (tests/test_ui_wiring.c) can drive it without a window. */
#ifndef REALMRUN_SAVE_SLOTS_H
#define REALMRUN_SAVE_SLOTS_H

#include "../core/savegame.h"

#define REALMRUN_SAVE_SLOTS_MAX 12
#define REALMRUN_SAVE_NAME_MAX  200

typedef struct {
    char name[REALMRUN_SAVE_NAME_MAX]; /* filename only, NUL-terminated */
    long long mtime;                   /* st_mtime seconds; sort key */
    int has_meta;
    realmrun_save_meta meta;
} realmrun_save_slot;

/* Scan `dir` for .sav, .rrsv and .rrpbem files (case-insensitive suffix,
 * regular files only). Retrieve slot metadata from readable .rrsv files.
 * Fills `out` sorted newest-first (mtime ties: name ascending) and returns
 * the count (capped at `max`; 0 = empty or unopenable dir;
 * -1 = the directory became unreadable mid-scan, even if some
 *      entries were already read; the caller should retry). */
int realmrun_save_slots_scan(const char *dir,
                             realmrun_save_slot *out, int max);

#endif
