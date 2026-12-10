/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_RUL_H
#define REALMRUN_RUL_H

#include <stddef.h>
#include "error.h"

/* .rul INI-like rules file parser (Default.rul / Frontier.rul grammar,
 * docs/FORMATS.md S-M1-01): [SECTION] + key = value lines, CRLF or LF,
 * `//` comments anywhere, blank lines, unknown sections allowed. */
typedef enum {
    REALMRUN_RUL_INTEGER,
    REALMRUN_RUL_RANGE,
    REALMRUN_RUL_DICE,
    REALMRUN_RUL_ONOFF,
    REALMRUN_RUL_WORD,
} realmrun_rul_value_kind;

typedef struct {
    realmrun_rul_value_kind kind;
    union {
        long integer;                       /* INTEGER */
        struct { long lo, hi; } range;       /* RANGE: "lo,hi" */
        struct { long n, m, k; } dice;       /* DICE: "NdM+K" / "NdM-K" / "NdM" (k=0) */
        int onoff;                           /* ONOFF: 1 = On, 0 = Off */
        char word[64];                       /* WORD: bare alphabetic enum token */
    } v;
} realmrun_rul_value;

typedef struct {
    char key[64];
    realmrun_rul_value value;
} realmrun_rul_entry;

typedef struct {
    char name[32];
    realmrun_rul_entry *entries;
    size_t entry_count;
} realmrun_rul_section;

typedef struct {
    realmrun_rul_section *sections;
    size_t section_count;
} realmrun_rul_doc;

/* Parses rul text already read into memory. On REALMRUN_E_INVALID,
 * *out_error_line (if non-NULL) is set to the 1-based offending line number;
 * set to 0 on success. */
realmrun_err realmrun_rul_parse(const char *text, size_t len, realmrun_rul_doc *out,
                                 int *out_error_line);

void realmrun_rul_free(realmrun_rul_doc *doc);

/* Case-insensitive lookup by section + key. Returns NULL if not found. */
const realmrun_rul_value *realmrun_rul_lookup(const realmrun_rul_doc *doc, const char *section,
                                               const char *key);

#endif
