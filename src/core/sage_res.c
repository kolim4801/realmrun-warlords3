/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "sage_res.h"

#include <string.h>

/* Explicit little-endian u32 decode: never a misaligned cast, so it is correct
 * on ARM64 regardless of `char` signedness (tests/test_endian.c pins this). */
static uint32_t rd_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* Copies a fixed-width slot into a NUL-terminated C string, stopping at the
 * first 0x00 inside the slot. If the slot holds no NUL the name is cut at the
 * slot boundary. Bytes after the terminator (uninitialised host memory) are
 * never copied. dst_size is always slot+1, so a terminated name never
 * truncates. (Same contract as records.c read_str.) */
static void read_slot(char *dst, size_t dst_size, const uint8_t *src, size_t slot)
{
    size_t n = 0;
    while (n < slot && src[n] != 0) n++;
    size_t copy = n < dst_size - 1 ? n : dst_size - 1;
    memcpy(dst, src, copy);
    dst[copy] = '\0';
}

static int is_print(uint8_t b)
{
    return b >= 0x20 && b <= 0x7e;
}

/* Case-insensitive match of `prefix` at the start of `s`. */
static int has_prefix_ci(const char *s, const char *prefix)
{
    for (; *prefix; s++, prefix++) {
        unsigned char a = (unsigned char)*s, b = (unsigned char)*prefix;
        if (a >= 'A' && a <= 'Z') a = (unsigned char)(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = (unsigned char)(b - 'A' + 'a');
        if (a != b) return 0;
    }
    return 1;
}

/* Checks whether `off` starts a valid non-empty section header (`recsize > 0`,
 * `nbytes > 0`, `nbytes % recsize == 0`, and records + 12-B trailer or exact-EOF
 * payload fit within `len`), skipping any chained empty `(0, 0)` section headers
 * within `slots_left` section slots. Used to distinguish an empty `(0, 0)`
 * middle section (followed after its 12-B prefix by another valid section,
 * S-M3-02b) from a `(0, 0)` chain terminator followed by a string pool or zero
 * padding (S-M3-01b). */
static int has_valid_following_section(const uint8_t *data, size_t len,
                                       size_t off, size_t slots_left)
{
    while (off + 8 <= len && slots_left > 0) {
        uint32_t recsize = rd_u32(data + off);
        uint32_t nbytes  = rd_u32(data + off + 4);
        size_t remaining = len - (off + 8);
        if (recsize == 0) {
            if (nbytes != 0 || slots_left <= 1) return 0;
            if (remaining < REALMRUN_SAGE_SECTION_TRAILER) return 0;
            off += 8 + REALMRUN_SAGE_SECTION_TRAILER;
            slots_left--;
            continue;
        }
        if (nbytes == 0 || nbytes % recsize != 0) return 0;
        if (remaining >= REALMRUN_SAGE_SECTION_TRAILER &&
            (size_t)nbytes <= remaining - REALMRUN_SAGE_SECTION_TRAILER) {
            return 1;
        }
        if ((size_t)nbytes == remaining) {
            return 1;
        }
        return 0;
    }
    return 0;
}

realmrun_err realmrun_sage_res_parse(const uint8_t *data, size_t len,
                                     realmrun_sage_res *out)
{
    if (!data || !out) return REALMRUN_E_INVALID;
    memset(out, 0, sizeof(*out));

    /* Header is 40 bytes; nothing is read before this length check passes. */
    if (len < REALMRUN_SAGE_HEADER_SIZE) return REALMRUN_E_TRUNCATED;

    /* Invariant 1: magic. */
    if (memcmp(data, REALMRUN_SAGE_MAGIC, REALMRUN_SAGE_MAGIC_LEN) != 0)
        return REALMRUN_E_INVALID;

    uint32_t version      = rd_u32(data + 0x08);
    uint32_t font_count   = rd_u32(data + 0x10);
    uint32_t font_recsize = rd_u32(data + 0x14);
    uint32_t font_dir_b   = rd_u32(data + 0x18);

    /* Invariant 2: sane font count. */
    if (font_count < REALMRUN_SAGE_FONT_MIN || font_count > REALMRUN_SAGE_FONT_MAX)
        return REALMRUN_E_INVALID;
    /* Invariant 3: font recsize == 40 and dir bytes == count*40. */
    if (font_recsize != REALMRUN_SAGE_FONT_RECSIZE) return REALMRUN_E_INVALID;
    if (font_dir_b != font_count * (uint32_t)REALMRUN_SAGE_FONT_RECSIZE)
        return REALMRUN_E_INVALID;
    /* Font directory must fit in the file. */
    if ((size_t)REALMRUN_SAGE_HEADER_SIZE + font_dir_b > len)
        return REALMRUN_E_TRUNCATED;

    out->data = data;
    out->len = len;
    out->version = version;
    out->font_count = font_count;
    out->font_dir_bytes = font_dir_b;

    /* Font directory at 0x28, font_count * 40 bytes (bounds already checked). */
    for (uint32_t i = 0; i < font_count; i++) {
        const uint8_t *rec = data + REALMRUN_SAGE_HEADER_SIZE +
                             (size_t)i * REALMRUN_SAGE_FONT_RECSIZE;
        realmrun_sage_font *f = &out->fonts[i];
        f->tag  = rd_u32(rec + 0x00);
        /* rec+0x04..0x17 is the live handle/pointer block -> ignored. */
        f->size = rd_u32(rec + 0x18);
        f->id   = rd_u32(rec + 0x1c);
        read_slot(f->face, sizeof(f->face), rec + 0x20, REALMRUN_SAGE_FACE_LABEL);
    }

    /* Record-array sections, starting right after the font directory
     * (invariant 4 + S-M3-02b). Stop cleanly at the first header that fails,
     * at EOF, or at the section cap; the remainder is the opaque tail. */
    size_t cur = (size_t)REALMRUN_SAGE_HEADER_SIZE + font_dir_b;
    out->section_count = 0;
    while (out->section_count < REALMRUN_SAGE_MAX_SECTIONS) {
        /* Need an 8-byte header. */
        if (cur + 8 > len) break;
        uint32_t recsize = rd_u32(data + cur);
        uint32_t nbytes  = rd_u32(data + cur + 4);
        uint32_t count   = 0;
        size_t remaining = len - (cur + 8);
        size_t step      = 0;

        if (recsize == 0) {
            /* S-M3-02b vs S-M3-01b: (recsize == 0, nbytes == 0) is an empty
             * count = 0 section (e.g. War3.RES Sec 55 at 0x1cfe8, Sec 123 at
             * 0x38f40) ONLY when a valid following section header exists after
             * its 12-B prefix; otherwise it is the (0, 0) chain terminator
             * before a trailing string pool or zero padding. */
            if (nbytes != 0) break;
            if (remaining < REALMRUN_SAGE_SECTION_TRAILER) break;
            step = 8 + REALMRUN_SAGE_SECTION_TRAILER;
            size_t slots_left = REALMRUN_SAGE_MAX_SECTIONS - out->section_count;
            if (slots_left <= 1 ||
                !has_valid_following_section(data, len, cur + step,
                                             slots_left - 1)) {
                break;
            }
            count = 0;
        } else {
            if (nbytes == 0 || nbytes % recsize != 0) break; /* invariant 4 */
            count = nbytes / recsize;

            /* Non-final sections have header(8) + nbytes + trailer(12) (the
             * next section's 12-B container prefix). The final section at exact
             * EOF (e.g. War3.RES Sec 141 at 0x3c3c0) has 0 trailing prefix
             * bytes (`remaining == nbytes` with `recsize > 0`). */
            if (remaining >= REALMRUN_SAGE_SECTION_TRAILER &&
                (size_t)nbytes <= remaining - REALMRUN_SAGE_SECTION_TRAILER) {
                step = 8 + (size_t)nbytes + REALMRUN_SAGE_SECTION_TRAILER;
            } else if ((size_t)nbytes == remaining) {
                step = 8 + (size_t)nbytes;
            } else {
                break;
            }
        }

        realmrun_sage_section *s = &out->sections[out->section_count++];
        s->recsize = recsize;
        s->nbytes = nbytes;
        s->count = count;
        s->header_off = cur;
        s->records_off = cur + 8;

        cur += step;
    }

    out->tail_off = cur;
    out->tail_len = len - cur;
    return REALMRUN_OK;
}

const uint8_t *realmrun_sage_res_record(const realmrun_sage_res *res,
                                        const realmrun_sage_section *sec,
                                        size_t index)
{
    if (!res || !sec || index >= sec->count) return NULL;
    return res->data + sec->records_off + index * (size_t)sec->recsize;
}

realmrun_err realmrun_sage_res_record_string(const realmrun_sage_res *res,
                                             const realmrun_sage_section *sec,
                                             size_t index, size_t min_len,
                                             char *out, size_t out_size)
{
    if (!res || !sec || !out || out_size == 0) return REALMRUN_E_INVALID;
    const uint8_t *rec = realmrun_sage_res_record(res, sec, index);
    if (!rec) return REALMRUN_E_INVALID;
    if (min_len == 0) min_len = REALMRUN_SAGE_MIN_STRING;

    size_t slot = sec->recsize;
    size_t i = 0;
    while (i < slot) {
        if (!is_print(rec[i])) { i++; continue; }
        /* Printable run starting at i; it must be NUL-terminated within rec. */
        size_t j = i;
        while (j < slot && is_print(rec[j])) j++;
        size_t run = j - i;
        if (j < slot && rec[j] == 0x00 && run >= min_len) {
            size_t copy = run < out_size - 1 ? run : out_size - 1;
            memcpy(out, rec + i, copy);
            out[copy] = '\0';
            return REALMRUN_OK;
        }
        i = j; /* skip the run (unterminated or too short); continue scanning */
    }
    out[0] = '\0';
    return REALMRUN_E_NOT_FOUND;
}

realmrun_sage_ref_kind realmrun_sage_res_classify(const char *s)
{
    if (!s) return REALMRUN_SAGE_REF_OTHER;
    if (has_prefix_ci(s, "picts\\") || has_prefix_ci(s, "edpicts\\"))
        return REALMRUN_SAGE_REF_BITMAP;
    if (has_prefix_ci(s, "dlg_"))
        return REALMRUN_SAGE_REF_WIDGET;
    return REALMRUN_SAGE_REF_OTHER;
}

void realmrun_sage_res_path_to_vfs(const char *ref, char *out, size_t out_size)
{
    if (!out || out_size == 0) return;
    if (!ref) { out[0] = '\0'; return; }
    size_t i = 0;
    for (; ref[i] && i + 1 < out_size; i++)
        out[i] = (ref[i] == '\\') ? '/' : ref[i];
    out[i] = '\0';
}

realmrun_err realmrun_sage_res_record_u32(const realmrun_sage_res *res,
                                          const realmrun_sage_section *sec,
                                          size_t index, size_t off,
                                          uint32_t *out)
{
    if (!res || !sec || !out) return REALMRUN_E_INVALID;
    const uint8_t *rec = realmrun_sage_res_record(res, sec, index);
    if (!rec) return REALMRUN_E_INVALID;
    /* off+4 <= recsize, overflow-safe (recsize fits in size_t, off bounded). */
    if (off > sec->recsize || sec->recsize - off < 4) return REALMRUN_E_OVERRUN;
    *out = rd_u32(rec + off);
    return REALMRUN_OK;
}

realmrun_err realmrun_sage_res_record_rect(const realmrun_sage_res *res,
                                           const realmrun_sage_section *sec,
                                           size_t index, size_t off,
                                           realmrun_sage_rect *out)
{
    if (!res || !sec || !out) return REALMRUN_E_INVALID;
    const uint8_t *rec = realmrun_sage_res_record(res, sec, index);
    if (!rec) return REALMRUN_E_INVALID;
    if (off > sec->recsize || sec->recsize - off < 16) return REALMRUN_E_OVERRUN;
    out->x = rd_u32(rec + off + 0);
    out->y = rd_u32(rec + off + 4);
    out->w = rd_u32(rec + off + 8);
    out->h = rd_u32(rec + off + 12);
    return REALMRUN_OK;
}

const uint8_t *realmrun_sage_res_tail(const realmrun_sage_res *res, size_t *len)
{
    if (!res) return NULL;
    if (len) *len = res->tail_len;
    return res->data + res->tail_off;
}

size_t realmrun_sage_res_scan_strings(const uint8_t *data, size_t len,
                                      size_t min_len,
                                      realmrun_sage_string_cb cb, void *user)
{
    if (!data) return 0;
    if (min_len == 0) min_len = REALMRUN_SAGE_MIN_STRING;

    size_t found = 0;
    size_t i = 0;
    while (i < len) {
        if (!is_print(data[i])) { i++; continue; }
        size_t j = i;
        while (j < len && is_print(data[j])) j++;
        size_t run = j - i;
        /* Count only NUL-terminated runs (spec: NUL-terminated ASCII strings).
         * A run abutting EOF without a terminator is not counted. */
        if (j < len && data[j] == 0x00 && run >= min_len) {
            found++;
            if (cb) {
                /* Build a bounded local copy so the callback gets a C string
                 * without us ever writing into the borrowed buffer. */
                char buf[256];
                size_t copy = run < sizeof(buf) - 1 ? run : sizeof(buf) - 1;
                memcpy(buf, data + i, copy);
                buf[copy] = '\0';
                cb(buf, i, user);
            }
        }
        i = j;
    }
    return found;
}
