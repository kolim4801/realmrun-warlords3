/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_MANIFEST_H
#define REALMRUN_MANIFEST_H

#include <stddef.h>
#include "error.h"
#include "vfs.h"

/* manifests/<name>.sha256.txt grammar (docs/FORMATS.md S-M1-01): "#" comments and
 * blank lines are skipped; the two data-line shapes (per-file, with a
 * base/mod/shim kind column, and per-archive, free-text name + parenthetical)
 * both carry a 64-hex-lowercase sha256 and a name to resolve through the VFS. */
typedef struct {
    char hash_hex[65];
    char name[256];  /* filename (per-file shape) or free-text name (per-archive shape) */
    char kind[8];     /* "base" / "mod" / "shim", empty for the per-archive shape */
    int kind_uncertain; /* trailing '?' on the kind token */
    char note[256];   /* parenthetical text, empty if none */
} realmrun_manifest_entry;

typedef struct {
    realmrun_manifest_entry *entries;
    size_t count;
} realmrun_manifest;

/* Parses manifest text already read into memory. On REALMRUN_E_INVALID,
 * *out_error_line (if non-NULL) is set to the 1-based offending line number. */
realmrun_err realmrun_manifest_parse(const char *text, size_t len, realmrun_manifest *out,
                                      int *out_error_line);

void realmrun_manifest_free(realmrun_manifest *m);

typedef struct {
    char **missing;     /* names not found under the VFS root; owned */
    size_t missing_count;
    char **mismatched;  /* names found but with a different sha256; owned */
    size_t mismatched_count;
} realmrun_manifest_check_result;

/* Checks every per-file manifest entry against `vfs` by name
 * (case-insensitive, resolved through the VFS index) and SHA-256.
 * Per-archive entries (empty `kind`) name an archive, not a data-root
 * file, and are never checked or reported missing. Extra files under the
 * VFS root with no manifest entry are not reported - the manifest is an
 * allow-list, not exhaustive coverage. */
realmrun_err realmrun_manifest_check(const realmrun_manifest *m, const realmrun_vfs *vfs,
                                      realmrun_manifest_check_result *out);

void realmrun_manifest_check_result_free(realmrun_manifest_check_result *r);

#endif
