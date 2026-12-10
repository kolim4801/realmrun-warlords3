/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_SAGE_RES_H
#define REALMRUN_SAGE_RES_H

#include <stddef.h>
#include <stdint.h>
#include "error.h"

/* Reader for the SSG "SAGE 4" UI resource container (DATA/War3.RES,
 * mpwar3.res, War3Ed.RES), magic "[SAGE40]". Spec: docs/FORMATS.md
 * §"SAGE RES layout spec (S-M3-01)" (T-M3-02).
 *
 * Nature of the format (read this first). A .RES file is a raw dump of
 * in-memory SSG C++ containers written straight to disk, so it is riddled with
 * live host pointers and uninitialised heap bytes interleaved with the real
 * data. A robust reader therefore keys ONLY off the sizes/counts in the
 * section headers and the NUL-terminated name/reference strings; it must never
 * dereference, range-check against the file, or re-serialise the embedded
 * 32-bit pointer fields (invariant 6). All multi-byte integers are
 * little-endian (x86 dump); this reader decodes every one with explicit byte
 * shifts so it is correct on ARM64 too (see tests/test_endian.c).
 *
 * Scope (T-M3-02 first pass). The reader exposes the 40-byte file header, the
 * font directory, and the chain of fixed-size record-array sections, plus the
 * NUL-terminated name/ref strings and 640x480 geometry dwords inside those
 * records. The bulk tail (per-screen layout trees + UI string pool) has an
 * unknown grammar (deferred to S-M3-01b) and is exposed only as an opaque,
 * string-scannable blob.
 *
 * Memory. The parse borrows the caller's buffer (no copy, no heap): `data`
 * must stay alive and unmodified for as long as the returned struct is used.
 * There is nothing to free. The struct is plain data the caller allocates. */

#define REALMRUN_SAGE_MAGIC        "[SAGE40]"
#define REALMRUN_SAGE_MAGIC_LEN    8
#define REALMRUN_SAGE_HEADER_SIZE  0x28  /* 40 bytes */
#define REALMRUN_SAGE_FONT_RECSIZE 40    /* @0x14, stride of the font directory */
#define REALMRUN_SAGE_FACE_LABEL   8     /* @0x20 in a font record, 8-byte slot */

/* Font-count sanity window (invariant 2): observed 7-8; accept a generous
 * range, reject 0 and absurd values. */
#define REALMRUN_SAGE_FONT_MIN     1
#define REALMRUN_SAGE_FONT_MAX     64

/* 12-byte dumped-container trailer after each section's records (junk). */
#define REALMRUN_SAGE_SECTION_TRAILER 12

/* Fixed 640x480 render space UI geometry is authored in (D-008/D-010): the
 * dword pair 0x00000280 0x000001e0 recurs throughout the geometry sections. */
#define REALMRUN_SAGE_WIDTH  640
#define REALMRUN_SAGE_HEIGHT 480

/* Default minimum length (printable chars) of a scanned name/ref string, to
 * skip 1-2 byte pointer-fragment noise (spec counts strings >= 3 chars). */
#define REALMRUN_SAGE_MIN_STRING 3

/* The section walk stops cleanly (treating the rest as tail) once this many
 * record-array sections have been accepted; War3.RES has 142 sections
 * (Sec 0..141, S-M3-02b). */
#define REALMRUN_SAGE_MAX_SECTIONS 144

/* One UI font from the font directory. Only `id` and `face` are portable; the
 * `tag` @0x00 and `size` @0x18 fields carry unconfirmed meaning (?), and the
 * 20-byte @0x04 handle block is live pointers (not exposed). */
typedef struct {
    uint32_t tag;   /* @0x00 type tag / flags (?) */
    uint32_t size;  /* @0x18 point size or glyph/table count (?) */
    uint32_t id;    /* @0x1c font id */
    char face[REALMRUN_SAGE_FACE_LABEL + 1]; /* @0x20, NUL-term (truncated at 8) */
} realmrun_sage_font;

/* Classification of a record's name/ref string by the structural prefixes the
 * spec documents; everything else is OTHER (matched case-insensitively). */
typedef enum {
    REALMRUN_SAGE_REF_OTHER = 0,
    REALMRUN_SAGE_REF_BITMAP,  /* "picts\..." or "edpicts\..." bitmap path */
    REALMRUN_SAGE_REF_WIDGET,  /* "dlg_..." widget / dialog name */
} realmrun_sage_ref_kind;

/* One record-array section header (invariant 4 + S-M3-02b). `records_off` is
 * the file offset of the first record; `count == nbytes / recsize` when
 * `recsize > 0`, or `0` for an empty `(recsize == 0, nbytes == 0)` section. */
typedef struct {
    uint32_t recsize;      /* bytes per record (divides nbytes; 0 if empty) */
    uint32_t count;        /* nbytes / recsize (0 when recsize == 0) */
    uint32_t nbytes;       /* total record bytes */
    size_t   header_off;   /* file offset of this 8-byte section header */
    size_t   records_off;  /* file offset of record 0 (header_off + 8) */
} realmrun_sage_section;

/* x,y,w,h geometry quad read from a geometry record (640x480 space). */
typedef struct {
    uint32_t x, y, w, h;
} realmrun_sage_rect;

typedef struct {
    const uint8_t *data;   /* borrowed buffer; caller keeps it alive */
    size_t len;

    uint32_t version;         /* @0x08 (1 observed) */
    uint32_t font_count;      /* @0x10 */
    uint32_t font_dir_bytes;  /* @0x18 (== font_count * 40) */

    realmrun_sage_font fonts[REALMRUN_SAGE_FONT_MAX];

    size_t section_count;
    realmrun_sage_section sections[REALMRUN_SAGE_MAX_SECTIONS];

    size_t tail_off;  /* where the clean section walk stopped (start of tail) */
    size_t tail_len;  /* len - tail_off */
} realmrun_sage_res;

/* Parses `data`/`len` into *out (borrowing the buffer). Validates the magic,
 * font-count window, font recsize == 40 and font_dir_bytes == count*40, and
 * that the font directory fits in the file; then walks the record-array
 * sections, stopping cleanly at the first header that fails invariant 4 (that
 * failure is expected after the stable sections, not an error). Returns:
 *   REALMRUN_E_INVALID    bad args / bad magic / header invariant violated
 *   REALMRUN_E_TRUNCATED  file ends before the header or font directory
 *   REALMRUN_OK           parsed; sections[] + tail populated */
realmrun_err realmrun_sage_res_parse(const uint8_t *data, size_t len,
                                     realmrun_sage_res *out);

/* Borrowed pointer to record `index` of `sec` (NULL if out of range). */
const uint8_t *realmrun_sage_res_record(const realmrun_sage_res *res,
                                        const realmrun_sage_section *sec,
                                        size_t index);

/* Extracts the first NUL-terminated ASCII string of at least `min_len`
 * printable chars found inside record `index` of `sec` into `out`
 * (always NUL-terminated; copy truncated to out_size-1). A string must be
 * terminated by a 0x00 within the record (invariant 5); bytes after the
 * terminator are never interpreted. Pass min_len 0 to use the default
 * REALMRUN_SAGE_MIN_STRING. Returns REALMRUN_E_NOT_FOUND if the record holds
 * no such string, REALMRUN_E_INVALID on bad args. */
realmrun_err realmrun_sage_res_record_string(const realmrun_sage_res *res,
                                             const realmrun_sage_section *sec,
                                             size_t index, size_t min_len,
                                             char *out, size_t out_size);

/* Classifies a name/ref string by the spec's structural prefixes. */
realmrun_sage_ref_kind realmrun_sage_res_classify(const char *s);

/* Translates DOS '\' separators in a path ref to '/' into `out` (NUL-term,
 * truncated to out_size-1), matching the VFS convention (T-M1-01: both
 * separators accepted, resolved case-insensitively). Non-path refs are copied
 * through unchanged. */
void realmrun_sage_res_path_to_vfs(const char *ref, char *out, size_t out_size);

/* Reads a little-endian u32 at byte offset `off` within record `index` of
 * `sec` (explicit byte shifts, ARM64-safe). REALMRUN_E_OVERRUN if the dword
 * would read past the record, REALMRUN_E_INVALID on bad args. */
realmrun_err realmrun_sage_res_record_u32(const realmrun_sage_res *res,
                                          const realmrun_sage_section *sec,
                                          size_t index, size_t off,
                                          uint32_t *out);

/* Reads four consecutive little-endian u32s (x,y,w,h) starting at byte offset
 * `off` within record `index` of `sec` into *out. Same error contract as
 * realmrun_sage_res_record_u32 (needs off+16 <= recsize). The in-record offset
 * of the real geometry quad is (?) in S-M3-01; the caller supplies it. */
realmrun_err realmrun_sage_res_record_rect(const realmrun_sage_res *res,
                                           const realmrun_sage_section *sec,
                                           size_t index, size_t off,
                                           realmrun_sage_rect *out);

/* Borrowed pointer to the opaque tail blob; *len receives tail_len. */
const uint8_t *realmrun_sage_res_tail(const realmrun_sage_res *res, size_t *len);

/* Callback for realmrun_sage_res_scan_strings: `s` is one NUL-terminated ASCII
 * string, `off` its byte offset within the scanned range. */
typedef void (*realmrun_sage_string_cb)(const char *s, size_t off, void *user);

/* Scans [data, data+len) for maximal runs of printable ASCII (0x20..0x7e) of
 * at least `min_len` chars that are NUL-terminated within the range, invoking
 * `cb` (may be NULL) for each. Pass min_len 0 for REALMRUN_SAGE_MIN_STRING.
 * Returns the number of strings found. Used for the opaque tail string pool
 * and the CLI ref/string counts; it never dereferences any embedded pointer
 * and never reads past `len`. */
size_t realmrun_sage_res_scan_strings(const uint8_t *data, size_t len,
                                      size_t min_len,
                                      realmrun_sage_string_cb cb, void *user);

#endif
