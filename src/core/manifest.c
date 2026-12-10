/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "manifest.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include "sha256.h"

typedef struct {
    realmrun_manifest_entry *items;
    size_t count;
    size_t cap;
} grow_entries;

static realmrun_err push(grow_entries *ga, const realmrun_manifest_entry *e)
{
    if (ga->count == ga->cap) {
        size_t new_cap = ga->cap ? ga->cap * 2 : 16;
        realmrun_manifest_entry *n = realloc(ga->items, new_cap * sizeof(*n));
        if (!n) return REALMRUN_E_NOMEM;
        ga->items = n;
        ga->cap = new_cap;
    }
    ga->items[ga->count++] = *e;
    return REALMRUN_OK;
}

static int is_hex_lower(char c)
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
}

static const char *skip_ws(const char *s, const char *e)
{
    while (s < e && (*s == ' ' || *s == '\t')) s++;
    return s;
}

static const char *trim_trailing_ws(const char *s, const char *e)
{
    while (e > s && (e[-1] == ' ' || e[-1] == '\t')) e--;
    return e;
}

/* Finds the first run of >= 2 whitespace chars in [s, e); single spaces
 * (legal inside free-text names) are skipped over, not treated as a split
 * point. Returns 1 and sets the run bounds if found, 0 otherwise. */
static int find_ws_run(const char *s, const char *e, const char **run_s, const char **run_e)
{
    const char *p = s;
    while (p < e) {
        if (*p == ' ' || *p == '\t') {
            const char *q = p;
            while (q < e && (*q == ' ' || *q == '\t')) q++;
            if (q - p >= 2) {
                *run_s = p;
                *run_e = q;
                return 1;
            }
            p = q;
        } else {
            p++;
        }
    }
    return 0;
}

static int copy_bounded(char *dst, size_t dst_size, const char *src, size_t src_len)
{
    if (src_len >= dst_size) return -1;
    memcpy(dst, src, src_len);
    dst[src_len] = '\0';
    return 0;
}

/* Extracts the text strictly between the first '(' and the last ')' of
 * [s, e) (after trimming trailing whitespace from e). Requires the trimmed
 * span to end with ')' and contain a '(' before it. */
static int extract_parenthetical(const char *s, const char *e, char *out, size_t out_size)
{
    e = trim_trailing_ws(s, e);
    if (e <= s || e[-1] != ')') return -1;
    const char *open = NULL;
    for (const char *p = s; p < e; p++) {
        if (*p == '(') {
            open = p;
            break;
        }
    }
    if (!open || open + 1 > e - 1) return -1;
    return copy_bounded(out, out_size, open + 1, (size_t)((e - 1) - (open + 1)));
}

static realmrun_err parse_line(const char *s, const char *e, realmrun_manifest_entry *out)
{
    memset(out, 0, sizeof(*out));

    size_t len = (size_t)(e - s);
    if (len < 64) return REALMRUN_E_INVALID;
    for (size_t i = 0; i < 64; i++) {
        if (!is_hex_lower(s[i])) return REALMRUN_E_INVALID;
    }
    memcpy(out->hash_hex, s, 64);
    out->hash_hex[64] = '\0';

    const char *rest = s + 64;
    if (rest >= e || !(*rest == ' ' || *rest == '\t')) return REALMRUN_E_INVALID;
    rest = skip_ws(rest, e);
    if (rest >= e) return REALMRUN_E_INVALID;

    const char *run_s, *run_e;
    if (find_ws_run(rest, e, &run_s, &run_e)) {
        /* per-file shape: hash  filename  kind[?] [(note)] */
        if (copy_bounded(out->name, sizeof(out->name), rest, (size_t)(run_s - rest)) != 0)
            return REALMRUN_E_INVALID;

        const char *kind_start = skip_ws(run_e, e);
        if (kind_start >= e) return REALMRUN_E_INVALID;
        const char *kind_end = kind_start;
        while (kind_end < e && *kind_end != ' ' && *kind_end != '\t') kind_end++;

        const char *kb = kind_start, *ke = kind_end;
        int uncertain = 0;
        if (ke > kb && ke[-1] == '?') {
            uncertain = 1;
            ke--;
        }
        size_t kind_len = (size_t)(ke - kb);
        if (kind_len == 0 || kind_len >= sizeof(out->kind)) return REALMRUN_E_INVALID;
        if (!(kind_len == 4 && memcmp(kb, "base", 4) == 0) &&
            !(kind_len == 3 && memcmp(kb, "mod", 3) == 0) &&
            !(kind_len == 4 && memcmp(kb, "shim", 4) == 0))
            return REALMRUN_E_INVALID;
        memcpy(out->kind, kb, kind_len);
        out->kind[kind_len] = '\0';
        out->kind_uncertain = uncertain;

        const char *note_region_s = skip_ws(kind_end, e);
        if (note_region_s < e) {
            if (extract_parenthetical(note_region_s, e, out->note, sizeof(out->note)) != 0)
                return REALMRUN_E_INVALID;
        }
        return REALMRUN_OK;
    }

    /* per-archive shape: hash  name (source[, note]) */
    const char *open = NULL;
    for (const char *p = rest; p < e; p++) {
        if (*p == '(') {
            open = p;
            break;
        }
    }
    if (!open) return REALMRUN_E_INVALID;

    const char *name_e = trim_trailing_ws(rest, open);
    if (name_e <= rest) return REALMRUN_E_INVALID;
    if (copy_bounded(out->name, sizeof(out->name), rest, (size_t)(name_e - rest)) != 0)
        return REALMRUN_E_INVALID;

    if (extract_parenthetical(open, e, out->note, sizeof(out->note)) != 0) return REALMRUN_E_INVALID;
    return REALMRUN_OK;
}

realmrun_err realmrun_manifest_parse(const char *text, size_t len, realmrun_manifest *out,
                                      int *out_error_line)
{
    if (out_error_line) *out_error_line = 0;
    if (!text || !out) return REALMRUN_E_INVALID;
    memset(out, 0, sizeof(*out));

    grow_entries ga = {0};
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

        const char *ts = skip_ws(line_start, line_end);
        const char *te = trim_trailing_ws(line_start, line_end);
        if (te <= ts) continue; /* blank line */
        if (line_start[0] == '#') continue; /* comment */

        realmrun_manifest_entry entry;
        err = parse_line(line_start, te, &entry);
        if (err != REALMRUN_OK) break;

        err = push(&ga, &entry);
        if (err != REALMRUN_OK) break;
    }

    if (err != REALMRUN_OK) {
        free(ga.items);
        if (out_error_line && err == REALMRUN_E_INVALID) *out_error_line = line_no;
        return err;
    }

    out->entries = ga.items;
    out->count = ga.count;
    return REALMRUN_OK;
}

void realmrun_manifest_free(realmrun_manifest *m)
{
    if (!m) return;
    free(m->entries);
    m->entries = NULL;
    m->count = 0;
}

static realmrun_err str_list_push(char ***list, size_t *count, size_t *cap, const char *s)
{
    if (*count == *cap) {
        size_t new_cap = *cap ? *cap * 2 : 8;
        char **n = realloc(*list, new_cap * sizeof(*n));
        if (!n) return REALMRUN_E_NOMEM;
        *list = n;
        *cap = new_cap;
    }
    char *copy = malloc(strlen(s) + 1);
    if (!copy) return REALMRUN_E_NOMEM;
    memcpy(copy, s, strlen(s) + 1);
    (*list)[(*count)++] = copy;
    return REALMRUN_OK;
}

realmrun_err realmrun_manifest_check(const realmrun_manifest *m, const realmrun_vfs *vfs,
                                      realmrun_manifest_check_result *out)
{
    if (!m || !vfs || !out) return REALMRUN_E_INVALID;
    memset(out, 0, sizeof(*out));

    size_t missing_cap = 0, mismatched_cap = 0;
    realmrun_err err = REALMRUN_OK;

    for (size_t i = 0; i < m->count; i++) {
        const realmrun_manifest_entry *e = &m->entries[i];

        /* Per-archive rows (no kind token) name an archive, not a file
         * under the data root - there's nothing in the VFS to resolve. */
        if (e->kind[0] == '\0') continue;

        unsigned char *data;
        size_t data_len;
        realmrun_err rerr = realmrun_vfs_read_file(vfs, e->name, &data, &data_len);
        if (rerr == REALMRUN_E_NOT_FOUND) {
            err = str_list_push(&out->missing, &out->missing_count, &missing_cap, e->name);
            if (err != REALMRUN_OK) break;
            continue;
        }
        if (rerr != REALMRUN_OK) {
            err = rerr;
            break;
        }

        realmrun_sha256 digest;
        realmrun_sha256_compute(data, data_len, &digest);
        free(data);

        if (!realmrun_sha256_equal_hex(&digest, e->hash_hex)) {
            err = str_list_push(&out->mismatched, &out->mismatched_count, &mismatched_cap, e->name);
            if (err != REALMRUN_OK) break;
        }
    }

    if (err != REALMRUN_OK) {
        realmrun_manifest_check_result_free(out);
        return err;
    }
    return REALMRUN_OK;
}

void realmrun_manifest_check_result_free(realmrun_manifest_check_result *r)
{
    if (!r) return;
    for (size_t i = 0; i < r->missing_count; i++) free(r->missing[i]);
    free(r->missing);
    for (size_t i = 0; i < r->mismatched_count; i++) free(r->mismatched[i]);
    free(r->mismatched);
    memset(r, 0, sizeof(*r));
}
