/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "rul.h"

#include <ctype.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    realmrun_rul_entry *items;
    size_t count;
    size_t cap;
} grow_entries;

typedef struct {
    char name[32];
    grow_entries entries;
} grow_section;

typedef struct {
    grow_section *items;
    size_t count;
    size_t cap;
} grow_sections;

static int ascii_strcasecmp(const char *a, const char *b)
{
    while (*a && *b) {
        int ca = tolower((unsigned char)*a);
        int cb = tolower((unsigned char)*b);
        if (ca != cb) return ca - cb;
        a++;
        b++;
    }
    return (unsigned char)*a - (unsigned char)*b;
}

static realmrun_err push_entry(grow_entries *ga, const char *key, size_t key_len,
                                const realmrun_rul_value *value)
{
    if (key_len >= sizeof(((realmrun_rul_entry *)0)->key)) return REALMRUN_E_INVALID;
    if (ga->count == ga->cap) {
        size_t new_cap = ga->cap ? ga->cap * 2 : 16;
        realmrun_rul_entry *n = realloc(ga->items, new_cap * sizeof(*n));
        if (!n) return REALMRUN_E_NOMEM;
        ga->items = n;
        ga->cap = new_cap;
    }
    memcpy(ga->items[ga->count].key, key, key_len);
    ga->items[ga->count].key[key_len] = '\0';
    ga->items[ga->count].value = *value;
    ga->count++;
    return REALMRUN_OK;
}

static realmrun_err push_section(grow_sections *gs, const char *name, size_t name_len, size_t *out_idx)
{
    if (name_len >= sizeof(((grow_section *)0)->name)) return REALMRUN_E_INVALID;
    if (gs->count == gs->cap) {
        size_t new_cap = gs->cap ? gs->cap * 2 : 16;
        grow_section *n = realloc(gs->items, new_cap * sizeof(*n));
        if (!n) return REALMRUN_E_NOMEM;
        gs->items = n;
        gs->cap = new_cap;
    }
    grow_section *s = &gs->items[gs->count];
    memset(s, 0, sizeof(*s));
    memcpy(s->name, name, name_len);
    s->name[name_len] = '\0';
    *out_idx = gs->count;
    gs->count++;
    return REALMRUN_OK;
}

static void free_grow_sections(grow_sections *gs)
{
    for (size_t i = 0; i < gs->count; i++) free(gs->items[i].entries.items);
    free(gs->items);
    gs->items = NULL;
    gs->count = gs->cap = 0;
}

/* Parses 1*DIGIT starting at s[*i], advancing *i past the digits consumed.
 * Shared by every integer/range/dice loop below so overflow is rejected in
 * one place instead of risking signed-overflow UB in each caller. Returns 0
 * (leaving *i unchanged) if there is no digit at *i or the value would
 * overflow `long` - either way the caller treats it as "not this shape". */
static int parse_digits(const char *s, size_t len, size_t *i, long *out)
{
    size_t start = *i;
    long val = 0;
    while (*i < len && isdigit((unsigned char)s[*i])) {
        int d = s[*i] - '0';
        if (val > (LONG_MAX - d) / 10) return 0;
        val = val * 10 + d;
        (*i)++;
    }
    if (*i == start) return 0;
    *out = val;
    return 1;
}

/* Classifies a trimmed value string into one of the five shapes. Every
 * branch requires a full match of [s, s+len) - partial matches fall through
 * to the next shape, and an unrecognised value is rejected rather than
 * guessed at. */
static int parse_value(const char *s, size_t len, realmrun_rul_value *out)
{
    if (len == 2 && s[0] == 'O' && s[1] == 'n') {
        out->kind = REALMRUN_RUL_ONOFF;
        out->v.onoff = 1;
        return 1;
    }
    if (len == 3 && memcmp(s, "Off", 3) == 0) {
        out->kind = REALMRUN_RUL_ONOFF;
        out->v.onoff = 0;
        return 1;
    }

    /* dice: 1*DIGIT "d" 1*DIGIT [("+"/"-") 1*DIGIT] */
    {
        size_t i = 0;
        long n;
        if (parse_digits(s, len, &i, &n) && i < len && s[i] == 'd') {
            i++;
            long m;
            if (parse_digits(s, len, &i, &m)) {
                long k = 0;
                if (i < len && (s[i] == '+' || s[i] == '-')) {
                    int neg = (s[i] == '-');
                    size_t save = i;
                    i++;
                    long kmag;
                    if (parse_digits(s, len, &i, &kmag)) {
                        k = neg ? -kmag : kmag;
                    } else {
                        i = save; /* dangling sign: not a valid modifier, don't consume it */
                    }
                }
                if (i == len) {
                    out->kind = REALMRUN_RUL_DICE;
                    out->v.dice.n = n;
                    out->v.dice.m = m;
                    out->v.dice.k = k;
                    return 1;
                }
            }
        }
    }

    /* range: integer "," integer */
    {
        size_t i = 0;
        int sign1 = 1;
        if (i < len && s[i] == '-') {
            sign1 = -1;
            i++;
        }
        long lo;
        if (parse_digits(s, len, &i, &lo) && i < len && s[i] == ',') {
            i++;
            int sign2 = 1;
            if (i < len && s[i] == '-') {
                sign2 = -1;
                i++;
            }
            long hi;
            if (parse_digits(s, len, &i, &hi) && i == len) {
                out->kind = REALMRUN_RUL_RANGE;
                out->v.range.lo = sign1 * lo;
                out->v.range.hi = sign2 * hi;
                return 1;
            }
        }
    }

    /* integer: ["-"] 1*DIGIT */
    {
        size_t i = 0;
        int sign = 1;
        if (i < len && s[i] == '-') {
            sign = -1;
            i++;
        }
        long val;
        if (parse_digits(s, len, &i, &val) && i == len) {
            out->kind = REALMRUN_RUL_INTEGER;
            out->v.integer = sign * val;
            return 1;
        }
    }

    /* word: 1*ALPHA */
    if (len > 0 && len < sizeof(out->v.word)) {
        int ok = 1;
        for (size_t i = 0; i < len; i++) {
            if (!isalpha((unsigned char)s[i])) {
                ok = 0;
                break;
            }
        }
        if (ok) {
            out->kind = REALMRUN_RUL_WORD;
            memcpy(out->v.word, s, len);
            out->v.word[len] = '\0';
            return 1;
        }
    }

    return 0;
}

static void trim_ws(const char **s, const char **e)
{
    while (*s < *e && (**s == ' ' || **s == '\t')) (*s)++;
    while (*e > *s && ((*e)[-1] == ' ' || (*e)[-1] == '\t')) (*e)--;
}

realmrun_err realmrun_rul_parse(const char *text, size_t len, realmrun_rul_doc *out, int *out_error_line)
{
    if (out_error_line) *out_error_line = 0;
    if (!text || !out) return REALMRUN_E_INVALID;
    memset(out, 0, sizeof(*out));

    grow_sections secs = {0};
    long cur_idx = -1;
    int line_no = 0;
    realmrun_err err = REALMRUN_OK;

    const char *p = text;
    const char *end = text + len;

    while (p < end) {
        line_no++;
        const char *line_start = p;
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        const char *line_end = nl ? nl : end;
        p = nl ? nl + 1 : end;
        if (line_end > line_start && line_end[-1] == '\r') line_end--;

        const char *s = line_start;
        const char *e = line_end;
        trim_ws(&s, &e);
        size_t llen = (size_t)(e - s);

        if (llen == 0) continue;                              /* blank line */
        if (llen >= 2 && s[0] == '/' && s[1] == '/') continue; /* comment, anywhere */

        if (s[0] == '[') {
            if (e[-1] != ']') {
                err = REALMRUN_E_INVALID;
                break;
            }
            const char *name_s = s + 1;
            const char *name_e = e - 1;
            size_t name_len = (size_t)(name_e - name_s);
            int ok = name_len > 0;
            for (size_t i = 0; ok && i < name_len; i++) {
                if (!(name_s[i] >= 'A' && name_s[i] <= 'Z')) ok = 0;
            }
            if (!ok) {
                err = REALMRUN_E_INVALID;
                break;
            }
            size_t idx;
            err = push_section(&secs, name_s, name_len, &idx);
            if (err != REALMRUN_OK) break;
            cur_idx = (long)idx;
            continue;
        }

        if (cur_idx < 0) {
            err = REALMRUN_E_INVALID; /* key=value line before any [SECTION] */
            break;
        }

        const char *eq = memchr(s, '=', llen);
        if (!eq) {
            err = REALMRUN_E_INVALID;
            break;
        }

        const char *key_s = s;
        const char *key_e = eq;
        trim_ws(&key_s, &key_e);
        size_t key_len = (size_t)(key_e - key_s);
        int key_ok = key_len > 0 && isalpha((unsigned char)key_s[0]);
        for (size_t i = 0; key_ok && i < key_len; i++) {
            unsigned char c = (unsigned char)key_s[i];
            if (!(isalpha(c) || isdigit(c))) key_ok = 0;
        }
        if (!key_ok) {
            err = REALMRUN_E_INVALID;
            break;
        }

        const char *val_s = eq + 1;
        const char *val_e = e;
        trim_ws(&val_s, &val_e);
        size_t val_len = (size_t)(val_e - val_s);
        if (val_len == 0) {
            err = REALMRUN_E_INVALID;
            break;
        }

        realmrun_rul_value value;
        if (!parse_value(val_s, val_len, &value)) {
            err = REALMRUN_E_INVALID;
            break;
        }

        err = push_entry(&secs.items[cur_idx].entries, key_s, key_len, &value);
        if (err != REALMRUN_OK) break;
    }

    if (err != REALMRUN_OK) {
        free_grow_sections(&secs);
        if (out_error_line && err == REALMRUN_E_INVALID) *out_error_line = line_no;
        return err;
    }

    realmrun_rul_section *final_secs = NULL;
    if (secs.count > 0) {
        final_secs = calloc(secs.count, sizeof(*final_secs));
        if (!final_secs) {
            free_grow_sections(&secs);
            return REALMRUN_E_NOMEM;
        }
        for (size_t i = 0; i < secs.count; i++) {
            memcpy(final_secs[i].name, secs.items[i].name, sizeof(final_secs[i].name));
            final_secs[i].entries = secs.items[i].entries.items;
            final_secs[i].entry_count = secs.items[i].entries.count;
        }
    }
    free(secs.items);

    out->sections = final_secs;
    out->section_count = secs.count;
    return REALMRUN_OK;
}

void realmrun_rul_free(realmrun_rul_doc *doc)
{
    if (!doc) return;
    for (size_t i = 0; i < doc->section_count; i++) free(doc->sections[i].entries);
    free(doc->sections);
    doc->sections = NULL;
    doc->section_count = 0;
}

const realmrun_rul_value *realmrun_rul_lookup(const realmrun_rul_doc *doc, const char *section,
                                               const char *key)
{
    if (!doc || !section || !key) return NULL;
    for (size_t i = 0; i < doc->section_count; i++) {
        if (ascii_strcasecmp(doc->sections[i].name, section) != 0) continue;
        const realmrun_rul_section *sec = &doc->sections[i];
        for (size_t j = 0; j < sec->entry_count; j++) {
            if (ascii_strcasecmp(sec->entries[j].key, key) == 0) return &sec->entries[j].value;
        }
    }
    return NULL;
}
