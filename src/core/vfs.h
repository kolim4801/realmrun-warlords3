/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_VFS_H
#define REALMRUN_VFS_H

#include <stddef.h>
#include "error.h"

/* Case-insensitive, read-only virtual filesystem over a data root, with an
 * optional mod-overlay root searched first (T-M1-01).
 *
 * Request paths may use '\\' or '/' as separators (both are accepted and
 * normalised to '/'); every path component is matched case-insensitively
 * against a one-time index built at open time. */
typedef struct realmrun_vfs realmrun_vfs;

/* Opens vfs over `root` (required) and `overlay_root` (optional, may be NULL).
 * Builds a case-insensitive index of every file under both roots.
 *
 * Returns, via *out_collisions (may be NULL), the number of case-only name
 * collisions encountered while indexing (e.g. "Foo.txt" and "FOO.txt" in the
 * same directory) - resolved deterministically by keeping the
 * lexicographically-first actual path. This is informational, not fatal. */
realmrun_err realmrun_vfs_open(realmrun_vfs **out_vfs, const char *root,
                                const char *overlay_root, size_t *out_collisions);

void realmrun_vfs_close(realmrun_vfs *vfs);

/* Resolves a request path (case-insensitive, '\\' or '/' separators) to an
 * absolute real filesystem path, searching the overlay root first. */
realmrun_err realmrun_vfs_resolve(const realmrun_vfs *vfs, const char *request_path,
                                   char *out_path, size_t out_path_size);

/* Returns 1 if the VFS indexes any file under the directory `request_dir`
 * (case-insensitive, '\\' or '/' separators, leading/trailing separators
 * ignored), 0 otherwise. The index holds files only, so this is how a caller
 * tests for a directory's presence without naming a file inside it; an empty
 * request matches the root (1 if either index is non-empty). */
int realmrun_vfs_dir_exists(const realmrun_vfs *vfs, const char *request_dir);

/* Resolves then reads the whole file into a malloc'd buffer (*out_data);
 * caller frees with free(). *out_len receives the byte count. */
realmrun_err realmrun_vfs_read_file(const realmrun_vfs *vfs, const char *request_path,
                                     unsigned char **out_data, size_t *out_len);

/* --- index iteration (game-data records loader, T-M5-05 audit item 2) ----- */

/* Number of indexed files (base index + overlay index; a file shadowed by the
 * overlay is counted in both — resolve() still picks the overlay copy). */
size_t realmrun_vfs_entry_count(const realmrun_vfs *vfs);

/* Copy the lowercase '/'-separated request path of indexed entry `i` into
 * out_request (always NUL-terminated when cap > 0). Entries 0..base_count-1
 * are the base index, the rest the overlay. REALMRUN_E_INVALID on bad args or
 * i >= entry_count. */
realmrun_err realmrun_vfs_entry(const realmrun_vfs *vfs, size_t i,
                                char *out_request, size_t cap);

/* Fills out_dir with the writable per-user save/config directory
 * ($XDG_DATA_HOME/realmrun/, falling back to ~/.local/share/realmrun/) and
 * creates it (mkdir -p) if missing. Never points inside a data root. */
realmrun_err realmrun_vfs_save_dir(char *out_dir, size_t out_dir_size);

#endif
