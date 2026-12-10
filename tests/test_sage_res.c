/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "test_util.h"

#include <stdint.h>
#include <string.h>

#include "../src/core/sage_res.h"

/* ------------------------------------------------------------------------- *
 * Synthetic fixture builder (docs/FORMATS.md §"SAGE RES layout spec
 * (S-M3-01)" -> "Synthetic-fixture recipe"). Built entirely from constants,
 * little-endian, at test runtime: no game bytes. In-record offsets chosen by
 * this test (documented inline) because the spec leaves them (?).
 * ------------------------------------------------------------------------- */

#define FILL 0xAA /* non-printable filler / "uninitialised host memory" */

/* Deterministic layout offsets (see build_fixture):
 *   header 40 B, font dir 2*40=80 B, section 0 (recsize 60, 2 recs) = 140 B,
 *   section 1 (recsize 32, 2 recs) = 84 B, then a 23-B tail ((0,0) + 15-B pool). */
#define FX_SEC0_HDR  120u
#define FX_SEC1_HDR  260u
#define FX_TAIL_OFF  344u
#define FX_TOTAL     367u

/* In-record offset of the name/ref field this fixture uses for section 0. */
#define FX_NAME_OFF  4u

static void put_u32(uint8_t *b, size_t off, uint32_t v)
{
    b[off + 0] = (uint8_t)(v & 0xFF);
    b[off + 1] = (uint8_t)((v >> 8) & 0xFF);
    b[off + 2] = (uint8_t)((v >> 16) & 0xFF);
    b[off + 3] = (uint8_t)((v >> 24) & 0xFF);
}

/* Writes an ASCII string + a single NUL at `off`; leaves the rest untouched. */
static void put_str(uint8_t *b, size_t off, const char *s)
{
    size_t n = strlen(s);
    memcpy(b + off, s, n);
    b[off + n] = 0x00;
}

/* Builds the canonical fixture into `b` (>= FX_TOTAL); returns its length. */
static size_t build_fixture(uint8_t *b)
{
    memset(b, FILL, FX_TOTAL);

    /* --- header (40 B) --- */
    memcpy(b, "[SAGE40]", 8);
    put_u32(b, 0x08, 1);        /* version */
    put_u32(b, 0x0c, 0);        /* reserved */
    put_u32(b, 0x10, 2);        /* font count */
    put_u32(b, 0x14, 40);       /* font recsize */
    put_u32(b, 0x18, 80);       /* font dir bytes == 2*40 */
    put_u32(b, 0x1c, 0);        /* reserved */
    put_u32(b, 0x20, 0x8200);   /* (?) */
    put_u32(b, 0x24, 0x5f80abcd); /* process pointer - junk */

    /* --- font directory (2 x 40 B at 0x28) --- */
    size_t f0 = 0x28, f1 = 0x28 + 40;
    /* rec 0: tag 0, 20 B junk (incl non-zero FILL already), size 12, id 1,
     * face "Arial" + NUL + 2 filler bytes (fits, terminated). */
    put_u32(b, f0 + 0x00, 0);
    memset(b + f0 + 0x04, FILL, 20);
    put_u32(b, f0 + 0x18, 12);
    put_u32(b, f0 + 0x1c, 1);
    put_str(b, f0 + 0x20, "Arial");       /* 5 chars + NUL, 2 filler left */
    /* rec 1: tag "TT\0\0" (0x00005454), size 12, id 2, face exactly 8 chars
     * with NO terminator (truncation case). */
    put_u32(b, f1 + 0x00, 0x00005454);
    memset(b + f1 + 0x04, FILL, 20);
    put_u32(b, f1 + 0x18, 12);
    put_u32(b, f1 + 0x1c, 2);
    memcpy(b + f1 + 0x20, "Uncial A", 8); /* 8 chars, no NUL in the slot */

    /* --- section 0: recsize 60, 2 records (120 B) + 12-B trailer --- */
    size_t s0 = FX_SEC0_HDR;
    put_u32(b, s0 + 0, 60);
    put_u32(b, s0 + 4, 120);
    size_t r00 = s0 + 8, r01 = r00 + 60;
    /* record 0: junk dword @0, widget name @FX_NAME_OFF, printable post-NUL
     * junk to prove the reader cuts at the first NUL. */
    put_u32(b, r00 + 0, 0xAAAAAAAAu);
    put_str(b, r00 + FX_NAME_OFF, "dlg_main");
    memcpy(b + r00 + FX_NAME_OFF + 8 + 1, "XYZ", 3); /* post-NUL printable junk */
    /* record 1: bitmap path ref @FX_NAME_OFF. */
    put_u32(b, r01 + 0, 0xAAAAAAAAu);
    put_str(b, r01 + FX_NAME_OFF, "picts\\bg.bmp");
    memset(b + r00 + 120, FILL, 12); /* trailer (junk) */

    /* --- section 1: recsize 32, 2 records (64 B) + 12-B trailer --- */
    size_t s1 = FX_SEC1_HDR;
    put_u32(b, s1 + 0, 32);
    put_u32(b, s1 + 4, 64);
    size_t g0 = s1 + 8, g1 = g0 + 32;
    /* geometry quad at in-record offset 0: x,y small, w=640, h=480. */
    put_u32(b, g0 + 0, 10);  put_u32(b, g0 + 4, 20);
    put_u32(b, g0 + 8, 640); put_u32(b, g0 + 12, 480);
    put_u32(b, g1 + 0, 100); put_u32(b, g1 + 4, 200);
    put_u32(b, g1 + 8, 640); put_u32(b, g1 + 12, 480);
    memset(b + g0 + 64, FILL, 12); /* trailer (junk) */

    /* --- tail: a (0,0) chain terminator followed by >= 12 B of string pool
     * stops the walk cleanly without swallowing the pool as a trailer. --- */
    size_t t = FX_TAIL_OFF;
    put_u32(b, t + 0, 0);  /* recsize 0 -> walk stops here, tail starts here */
    put_u32(b, t + 4, 0);
    put_str(b, t + 8, "ABCDEFGHIJKLMN"); /* 15 B (>= 12 B trailer size) */
    return FX_TOTAL;
}

/* ------------------------------------------------------------------------- */

static void test_header_and_fonts(const uint8_t *fx, size_t len)
{
    realmrun_sage_res res;
    CHECK(realmrun_sage_res_parse(fx, len, &res) == REALMRUN_OK);
    CHECK(res.version == 1);
    CHECK(res.font_count == 2);
    CHECK(res.font_dir_bytes == 80);

    CHECK(res.fonts[0].id == 1);
    CHECK(res.fonts[0].size == 12);
    CHECK(res.fonts[0].tag == 0);
    CHECK(strcmp(res.fonts[0].face, "Arial") == 0);

    CHECK(res.fonts[1].id == 2);
    CHECK(res.fonts[1].tag == 0x00005454);
    /* exactly 8 chars, truncated at the slot with no terminator */
    CHECK(strcmp(res.fonts[1].face, "Uncial A") == 0);
    CHECK(strlen(res.fonts[1].face) == 8);
}

static void test_sections(const uint8_t *fx, size_t len)
{
    realmrun_sage_res res;
    CHECK(realmrun_sage_res_parse(fx, len, &res) == REALMRUN_OK);
    CHECK(res.section_count == 2);

    /* section 0: two name-bearing records */
    const realmrun_sage_section *s0 = &res.sections[0];
    CHECK(s0->recsize == 60);
    CHECK(s0->count == 2);

    char buf[64];
    CHECK(realmrun_sage_res_record_string(&res, s0, 0, 0, buf, sizeof(buf)) == REALMRUN_OK);
    CHECK(strcmp(buf, "dlg_main") == 0); /* post-NUL "XYZ" junk ignored */
    CHECK(realmrun_sage_res_classify(buf) == REALMRUN_SAGE_REF_WIDGET);

    CHECK(realmrun_sage_res_record_string(&res, s0, 1, 0, buf, sizeof(buf)) == REALMRUN_OK);
    CHECK(strcmp(buf, "picts\\bg.bmp") == 0);
    CHECK(realmrun_sage_res_classify(buf) == REALMRUN_SAGE_REF_BITMAP);

    /* path translation reuses the VFS convention ('\\' -> '/') */
    char vfs[64];
    realmrun_sage_res_path_to_vfs(buf, vfs, sizeof(vfs));
    CHECK(strcmp(vfs, "picts/bg.bmp") == 0);

    /* out-of-range record index */
    CHECK(realmrun_sage_res_record(&res, s0, 2) == NULL);
    CHECK(realmrun_sage_res_record_string(&res, s0, 2, 0, buf, sizeof(buf)) == REALMRUN_E_INVALID);

    /* section 1: 640x480 geometry */
    const realmrun_sage_section *s1 = &res.sections[1];
    CHECK(s1->recsize == 32);
    CHECK(s1->count == 2);

    realmrun_sage_rect rc;
    CHECK(realmrun_sage_res_record_rect(&res, s1, 0, 0, &rc) == REALMRUN_OK);
    CHECK(rc.x == 10 && rc.y == 20 && rc.w == 640 && rc.h == 480);
    CHECK(realmrun_sage_res_record_rect(&res, s1, 1, 0, &rc) == REALMRUN_OK);
    CHECK(rc.w == REALMRUN_SAGE_WIDTH && rc.h == REALMRUN_SAGE_HEIGHT);

    uint32_t dw = 0;
    CHECK(realmrun_sage_res_record_u32(&res, s1, 0, 8, &dw) == REALMRUN_OK);
    CHECK(dw == 640);
    /* dword read past the record boundary -> OVERRUN, no over-read */
    CHECK(realmrun_sage_res_record_u32(&res, s1, 0, 29, &dw) == REALMRUN_E_OVERRUN);
    CHECK(realmrun_sage_res_record_u32(&res, s1, 0, 32, &dw) == REALMRUN_E_OVERRUN);
    CHECK(realmrun_sage_res_record_rect(&res, s1, 0, 20, &rc) == REALMRUN_E_OVERRUN);
}

static void test_tail(const uint8_t *fx, size_t len)
{
    realmrun_sage_res res;
    CHECK(realmrun_sage_res_parse(fx, len, &res) == REALMRUN_OK);
    CHECK(res.tail_off == FX_TAIL_OFF);
    CHECK(res.tail_len == FX_TOTAL - FX_TAIL_OFF);

    size_t tlen = 0;
    const uint8_t *tail = realmrun_sage_res_tail(&res, &tlen);
    CHECK(tail == fx + FX_TAIL_OFF);
    CHECK(tlen == res.tail_len);
    /* one NUL-terminated string ("ABCDEFGH") in the tail */
    CHECK(realmrun_sage_res_scan_strings(tail, tlen, 0, NULL, NULL) == 1);
}

static void test_classify_and_path(void)
{
    CHECK(realmrun_sage_res_classify("dlg_window") == REALMRUN_SAGE_REF_WIDGET);
    CHECK(realmrun_sage_res_classify("picts\\x.bmp") == REALMRUN_SAGE_REF_BITMAP);
    CHECK(realmrun_sage_res_classify("edpicts\\y.bmp") == REALMRUN_SAGE_REF_BITMAP);
    CHECK(realmrun_sage_res_classify("Arial") == REALMRUN_SAGE_REF_OTHER);
    CHECK(realmrun_sage_res_classify("") == REALMRUN_SAGE_REF_OTHER);
    CHECK(realmrun_sage_res_classify(NULL) == REALMRUN_SAGE_REF_OTHER);
    /* prefixes matched case-insensitively (real refs mix case) */
    CHECK(realmrun_sage_res_classify("PICTS\\A.BMP") == REALMRUN_SAGE_REF_BITMAP);
    CHECK(realmrun_sage_res_classify("DLG_X") == REALMRUN_SAGE_REF_WIDGET);

    char out[16];
    realmrun_sage_res_path_to_vfs("a\\b\\c", out, sizeof(out));
    CHECK(strcmp(out, "a/b/c") == 0);
    realmrun_sage_res_path_to_vfs("noslash", out, sizeof(out));
    CHECK(strcmp(out, "noslash") == 0);
    realmrun_sage_res_path_to_vfs(NULL, out, sizeof(out));
    CHECK(out[0] == '\0');
    /* truncation into a short buffer stays NUL-terminated */
    char tiny[4];
    realmrun_sage_res_path_to_vfs("a\\bcdef", tiny, sizeof(tiny));
    CHECK(strcmp(tiny, "a/b") == 0);
}

static void test_rejections(const uint8_t *fx)
{
    uint8_t buf[FX_TOTAL];
    realmrun_sage_res res;

    /* not a SAGE file */
    uint8_t junk[64];
    memset(junk, 0x11, sizeof(junk));
    CHECK(realmrun_sage_res_parse(junk, sizeof(junk), &res) == REALMRUN_E_INVALID);

    /* too short for even the header */
    CHECK(realmrun_sage_res_parse(fx, 39, &res) == REALMRUN_E_TRUNCATED);

    /* bad args */
    CHECK(realmrun_sage_res_parse(NULL, 100, &res) == REALMRUN_E_INVALID);
    CHECK(realmrun_sage_res_parse(fx, FX_TOTAL, NULL) == REALMRUN_E_INVALID);

    /* font count 0 (invariant 2) */
    memcpy(buf, fx, FX_TOTAL);
    put_u32(buf, 0x10, 0);
    CHECK(realmrun_sage_res_parse(buf, FX_TOTAL, &res) == REALMRUN_E_INVALID);

    /* font count absurd (> FONT_MAX) */
    memcpy(buf, fx, FX_TOTAL);
    put_u32(buf, 0x10, 1000);
    CHECK(realmrun_sage_res_parse(buf, FX_TOTAL, &res) == REALMRUN_E_INVALID);

    /* font recsize != 40 (invariant 3) */
    memcpy(buf, fx, FX_TOTAL);
    put_u32(buf, 0x14, 41);
    CHECK(realmrun_sage_res_parse(buf, FX_TOTAL, &res) == REALMRUN_E_INVALID);

    /* font dir bytes != count*40 (invariant 3) */
    memcpy(buf, fx, FX_TOTAL);
    put_u32(buf, 0x18, 84);
    CHECK(realmrun_sage_res_parse(buf, FX_TOTAL, &res) == REALMRUN_E_INVALID);

    /* font directory does not fit in the file */
    memcpy(buf, fx, FX_TOTAL);
    put_u32(buf, 0x10, 20);        /* count 20 */
    put_u32(buf, 0x18, 20 * 40);   /* consistent dir bytes = 800 > file */
    CHECK(realmrun_sage_res_parse(buf, FX_TOTAL, &res) == REALMRUN_E_TRUNCATED);
}

static void test_malformed_section_becomes_tail(const uint8_t *fx)
{
    /* Corrupt section 0's header so nbytes % recsize != 0: the walk must stop
     * at section 0 (0 sections parsed) and treat everything from there as the
     * opaque tail -- not an error. */
    uint8_t buf[FX_TOTAL];
    memcpy(buf, fx, FX_TOTAL);
    put_u32(buf, FX_SEC0_HDR + 4, 121); /* nbytes 121, not a multiple of 60 */

    realmrun_sage_res res;
    CHECK(realmrun_sage_res_parse(buf, FX_TOTAL, &res) == REALMRUN_OK);
    CHECK(res.section_count == 0);
    CHECK(res.tail_off == FX_SEC0_HDR);

    /* recsize == 0 at the section start also just ends the walk. */
    memcpy(buf, fx, FX_TOTAL);
    put_u32(buf, FX_SEC0_HDR + 0, 0);
    CHECK(realmrun_sage_res_parse(buf, FX_TOTAL, &res) == REALMRUN_OK);
    CHECK(res.section_count == 0);
    CHECK(res.tail_off == FX_SEC0_HDR);

    /* A section header claiming more bytes than remain ends the walk (no
     * over-read of the records). */
    memcpy(buf, fx, FX_TOTAL);
    put_u32(buf, FX_SEC0_HDR + 4, 60 * 100000); /* clean multiple, but huge */
    CHECK(realmrun_sage_res_parse(buf, FX_TOTAL, &res) == REALMRUN_OK);
    CHECK(res.section_count == 0);
    CHECK(res.tail_off == FX_SEC0_HDR);
}

/* Exercises every accessor so ASan/UBSan can catch any over-read; safe for any
 * successfully-parsed (possibly truncated) buffer. */
static void walk_everything(const realmrun_sage_res *res)
{
    char buf[256];
    for (size_t s = 0; s < res->section_count; s++) {
        const realmrun_sage_section *sec = &res->sections[s];
        for (size_t i = 0; i < sec->count; i++) {
            const uint8_t *rec = realmrun_sage_res_record(res, sec, i);
            CHECK(rec != NULL);
            realmrun_sage_res_record_string(res, sec, i, 0, buf, sizeof(buf));
            uint32_t dw;
            for (size_t off = 0; off + 4 <= sec->recsize; off += 4)
                realmrun_sage_res_record_u32(res, sec, i, off, &dw);
            realmrun_sage_rect rc;
            realmrun_sage_res_record_rect(res, sec, i, 0, &rc);
        }
    }
    size_t tlen = 0;
    const uint8_t *tail = realmrun_sage_res_tail(res, &tlen);
    realmrun_sage_res_scan_strings(tail, tlen, 0, NULL, NULL);
}

/* Truncation fuzz: parse every prefix length 0..FX_TOTAL of the fixture and
 * confirm no crash / over-read (checked by ASan), and that a buffer accepted
 * at a given length exposes only in-bounds records. */
static void test_truncation_fuzz(const uint8_t *fx)
{
    for (size_t len = 0; len <= FX_TOTAL; len++) {
        realmrun_sage_res res;
        realmrun_err e = realmrun_sage_res_parse(fx, len, &res);
        if (e == REALMRUN_OK) {
            /* Everything the parse accepted must sit within `len`. Non-final
             * sections (and any section followed by a non-empty tail) include
             * the 12-byte trailer; the final section at exact EOF has 0
             * trailing bytes (S-M3-02b). */
            for (size_t s = 0; s < res.section_count; s++) {
                const realmrun_sage_section *sec = &res.sections[s];
                size_t trailer = (s + 1 < res.section_count || res.tail_len > 0)
                                 ? REALMRUN_SAGE_SECTION_TRAILER : 0;
                size_t end = sec->records_off + (size_t)sec->nbytes + trailer;
                CHECK(end <= len);
            }
            CHECK(res.tail_off <= len);
            CHECK(res.tail_off + res.tail_len == len);
            walk_everything(&res);
        }
    }
}

/* S-M3-02b: empty (recsize == 0, nbytes == 0) middle sections advance 8 + 12 =
 * 20 B with count == 0 rather than stopping the walk, and the final section at
 * exact EOF has 0 trailing prefix bytes. */
static void test_empty_middle_and_eof_last_section(void)
{
    uint8_t buf[512];
    memset(buf, FILL, sizeof(buf));

    /* Header (40 B) + 1 font record (40 B) = 80 B. */
    memcpy(buf, "[SAGE40]", 8);
    put_u32(buf, 0x08, 1);
    put_u32(buf, 0x10, 1);
    put_u32(buf, 0x14, 40);
    put_u32(buf, 0x18, 40);
    put_u32(buf, 0x28 + 0x18, 12);
    put_u32(buf, 0x28 + 0x1c, 1);
    put_str(buf, 0x28 + 0x20, "Arial");

    size_t p = 80;
    /* Sec 0: recsize 32, nbytes 64 (2 records) + 12-B trailer = 84 B. */
    put_u32(buf, p + 0, 32);
    put_u32(buf, p + 4, 64);
    put_u32(buf, p + 8, 111);
    p += 8 + 64 + REALMRUN_SAGE_SECTION_TRAILER;

    /* Sec 1: empty (recsize 0, nbytes 0) + 12-B next-section prefix = 20 B. */
    size_t empty_hdr = p;
    put_u32(buf, p + 0, 0);
    put_u32(buf, p + 4, 0);
    p += 8 + REALMRUN_SAGE_SECTION_TRAILER;

    /* Sec 2 (final section at exact EOF): recsize 20, nbytes 40 (2 records),
     * 0 trailing prefix bytes. */
    size_t eof_hdr = p;
    put_u32(buf, p + 0, 20);
    put_u32(buf, p + 4, 40);
    put_u32(buf, p + 8 + 0, 222);
    put_u32(buf, p + 8 + 20, 333);
    p += 8 + 40;

    realmrun_sage_res res;
    CHECK(realmrun_sage_res_parse(buf, p, &res) == REALMRUN_OK);
    CHECK(res.section_count == 3);
    CHECK(res.tail_off == p);
    CHECK(res.tail_len == 0);

    CHECK(res.sections[0].recsize == 32 && res.sections[0].count == 2);
    CHECK(res.sections[1].header_off == empty_hdr);
    CHECK(res.sections[1].recsize == 0);
    CHECK(res.sections[1].nbytes == 0);
    CHECK(res.sections[1].count == 0);
    CHECK(realmrun_sage_res_record(&res, &res.sections[1], 0) == NULL);

    CHECK(res.sections[2].header_off == empty_hdr + 20);
    CHECK(res.sections[2].header_off == eof_hdr);
    CHECK(res.sections[2].recsize == 20);
    CHECK(res.sections[2].nbytes == 40);
    CHECK(res.sections[2].count == 2);
    CHECK(res.sections[2].records_off + res.sections[2].nbytes == p);

    uint32_t v0 = 0, v1 = 0;
    CHECK(realmrun_sage_res_record_u32(&res, &res.sections[2], 0, 0, &v0) == REALMRUN_OK);
    CHECK(realmrun_sage_res_record_u32(&res, &res.sections[2], 1, 0, &v1) == REALMRUN_OK);
    CHECK(v0 == 222 && v1 == 333);
    walk_everything(&res);

    /* Truncation fuzz over the empty-middle + exact-EOF fixture. */
    for (size_t len = 0; len <= p; len++) {
        realmrun_sage_res r2;
        if (realmrun_sage_res_parse(buf, len, &r2) == REALMRUN_OK) {
            CHECK(r2.tail_off <= len);
            CHECK(r2.tail_off + r2.tail_len == len);
            walk_everything(&r2);
        }
    }

    /* A (0,0) terminator followed by >= 40 B of zero padding (no valid
     * non-empty following section) must stop at the first (0,0) and never emit
     * bogus empty sections. */
    size_t term_off = 80 + (8 + 64 + REALMRUN_SAGE_SECTION_TRAILER);
    memset(buf + term_off, 0, 64);
    CHECK(realmrun_sage_res_parse(buf, term_off + 64, &res) == REALMRUN_OK);
    CHECK(res.section_count == 1);
    CHECK(res.tail_off == term_off);
    CHECK(res.tail_len == 64);
}

/* S-M3-02b: full 142-section walk (>64 sections, empty Sec 55 and Sec 123, and
 * final Sec 141 at exact EOF with 0 trailing bytes). */
static void test_142_sections_walk(void)
{
    CHECK(REALMRUN_SAGE_MAX_SECTIONS >= 144);

    uint8_t buf[16384];
    memset(buf, FILL, sizeof(buf));

    memcpy(buf, "[SAGE40]", 8);
    put_u32(buf, 0x08, 1);
    put_u32(buf, 0x10, 1);
    put_u32(buf, 0x14, 40);
    put_u32(buf, 0x18, 40);
    put_u32(buf, 0x28 + 0x18, 12);
    put_u32(buf, 0x28 + 0x1c, 1);
    put_str(buf, 0x28 + 0x20, "Arial");

    size_t p = 80;
    for (size_t s = 0; s < 142; s++) {
        if (s == 55 || s == 123) {
            /* Empty 0-widget section (recsize 0, nbytes 0) + 12-B prefix. */
            put_u32(buf, p + 0, 0);
            put_u32(buf, p + 4, 0);
            p += 8 + REALMRUN_SAGE_SECTION_TRAILER;
        } else if (s < 5) {
            /* Multi-record lookup table (2 records of 20 B). */
            put_u32(buf, p + 0, 20);
            put_u32(buf, p + 4, 40);
            p += 8 + 40 + REALMRUN_SAGE_SECTION_TRAILER;
        } else {
            /* Single-record screen/dialog blob (44 B); Sec 141 has 0 trailer. */
            put_u32(buf, p + 0, 44);
            put_u32(buf, p + 4, 44);
            put_u32(buf, p + 8, (uint32_t)s);
            p += 8 + 44 + (s == 141 ? 0 : REALMRUN_SAGE_SECTION_TRAILER);
        }
    }

    realmrun_sage_res res;
    CHECK(realmrun_sage_res_parse(buf, p, &res) == REALMRUN_OK);
    CHECK(res.section_count == 142);
    CHECK(res.tail_off == p);
    CHECK(res.tail_len == 0);

    CHECK(res.sections[55].recsize == 0 && res.sections[55].count == 0);
    CHECK(res.sections[56].header_off == res.sections[55].header_off + 20);
    CHECK(res.sections[123].recsize == 0 && res.sections[123].count == 0);
    CHECK(res.sections[124].header_off == res.sections[123].header_off + 20);
    CHECK(res.sections[141].recsize == 44 && res.sections[141].count == 1);
    CHECK(res.sections[141].records_off + res.sections[141].nbytes == p);

    uint32_t last_tag = 0;
    CHECK(realmrun_sage_res_record_u32(&res, &res.sections[141], 0, 0, &last_tag) == REALMRUN_OK);
    CHECK(last_tag == 141);
    walk_everything(&res);
}

int main(void)
{
    uint8_t fx[FX_TOTAL];
    size_t len = build_fixture(fx);
    CHECK(len == FX_TOTAL);

    test_header_and_fonts(fx, len);
    test_sections(fx, len);
    test_tail(fx, len);
    test_classify_and_path();
    test_rejections(fx);
    test_malformed_section_becomes_tail(fx);
    test_truncation_fuzz(fx);
    test_empty_middle_and_eof_last_section();
    test_142_sections_walk();

    TEST_EXIT();
}
