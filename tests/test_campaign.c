/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE /* macOS hides mkdtemp under strict POSIX */
#include "test_util.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "../src/core/campaign.h"
#include "../src/core/sha256.h"
#include "../src/core/vfs.h"

/* Every fixture is built at test time from the S-M6-01a synthetic-fixture
 * recipe - invented 8.3 codes, invented signature, no game bytes/names. */

static void put_u16le(uint8_t *buf, size_t off, uint16_t v)
{
    buf[off + 0] = (uint8_t)(v & 0xFF);
    buf[off + 1] = (uint8_t)(v >> 8);
}

static void put_u32le(uint8_t *buf, size_t off, uint32_t v)
{
    buf[off + 0] = (uint8_t)(v & 0xFF);
    buf[off + 1] = (uint8_t)((v >> 8) & 0xFF);
    buf[off + 2] = (uint8_t)((v >> 16) & 0xFF);
    buf[off + 3] = (uint8_t)((v >> 24) & 0xFF);
}

/* Writes a NUL-terminated string into a slot (used for 9-byte code slots). */
static void put_slot(uint8_t *buf, size_t off, const char *s)
{
    size_t n = strlen(s);
    memcpy(buf + off, s, n);
    buf[off + n] = 0x00;
}

/* ---- CAMPAIGN.DAT builder ------------------------------------------------ */
/* Builds a 506-byte record: code "CAMP", title "Test Campaign", N episodes,
 * Table A codes "scn0".."scn<N-1>", Table C start-text "st<i>", Table D
 * end-text "et<i>", realm "R1". Tables B are left zero. The 0x88..0xe1
 * inter-table region is filled with a 0xAA sentinel to prove the reader ignores
 * it. */
#define SENTINEL 0xAA
static void build_campaign(uint8_t buf[REALMRUN_CAMPAIGN_SIZE], uint16_t n)
{
    memset(buf, 0, REALMRUN_CAMPAIGN_SIZE);
    put_slot(buf, REALMRUN_CAMPAIGN_OFF_CODE, "CAMP");
    put_slot(buf, REALMRUN_CAMPAIGN_OFF_TITLE, "Test Campaign");
    put_u16le(buf, REALMRUN_CAMPAIGN_OFF_COUNT, n);
    for (uint16_t i = 0; i < n; i++) {
        char code[16], st[16], et[16];
        size_t s = (size_t)i * REALMRUN_CAMPAIGN_SLOT;
        snprintf(code, sizeof(code), "scn%u", i);
        snprintf(st, sizeof(st), "st%u", i);
        snprintf(et, sizeof(et), "et%u", i);
        put_slot(buf, REALMRUN_CAMPAIGN_OFF_TABLE_A + s, code);
        put_slot(buf, REALMRUN_CAMPAIGN_OFF_TABLE_C + s, st);
        put_slot(buf, REALMRUN_CAMPAIGN_OFF_TABLE_D + s, et);
    }
    put_slot(buf, REALMRUN_CAMPAIGN_OFF_REALM, "R1");
    /* sentinel across the whole inter-table region 0x88..0xe1 */
    for (size_t o = 0x88; o < 0xe2; o++) buf[o] = SENTINEL;
}

static void test_parse_good(void)
{
    uint8_t buf[REALMRUN_CAMPAIGN_SIZE];
    build_campaign(buf, 4);

    realmrun_campaign c;
    CHECK(realmrun_campaign_parse(buf, sizeof(buf), &c) == REALMRUN_OK);
    CHECK(strcmp(c.code, "CAMP") == 0);
    CHECK(strcmp(c.title, "Test Campaign") == 0);
    CHECK(strcmp(c.realm, "R1") == 0);
    CHECK(c.episode_count == 4);
    CHECK(strcmp(c.scenario[0], "scn0") == 0);
    CHECK(strcmp(c.scenario[3], "scn3") == 0);
    CHECK(strcmp(c.start_text[1], "st1") == 0);
    CHECK(strcmp(c.end_text[2], "et2") == 0);
    /* Table B left zero -> empty string */
    CHECK(c.intro[0][0] == '\0');
    /* raw retained verbatim incl. the sentinel region */
    CHECK(c.raw_len == REALMRUN_CAMPAIGN_SIZE);
    CHECK(c.raw[0x88] == SENTINEL && c.raw[0xe1] == SENTINEL);
    /* accessor */
    CHECK(realmrun_campaign_scenario_code(&c, 0) != NULL);
    CHECK(strcmp(realmrun_campaign_scenario_code(&c, 2), "scn2") == 0);
    CHECK(realmrun_campaign_scenario_code(&c, 4) == NULL); /* >= count */
    CHECK(realmrun_campaign_scenario_code(&c, -1) == NULL);
}

static void test_parse_sizes(void)
{
    uint8_t buf[REALMRUN_CAMPAIGN_SIZE + 1];
    build_campaign(buf, 6);
    realmrun_campaign c;
    /* exact */
    CHECK(realmrun_campaign_parse(buf, REALMRUN_CAMPAIGN_SIZE, &c) == REALMRUN_OK);
    CHECK(c.episode_count == 6);
    /* short -> TRUNCATED */
    CHECK(realmrun_campaign_parse(buf, REALMRUN_CAMPAIGN_SIZE - 1, &c) == REALMRUN_E_TRUNCATED);
    /* long -> INVALID */
    CHECK(realmrun_campaign_parse(buf, REALMRUN_CAMPAIGN_SIZE + 1, &c) == REALMRUN_E_INVALID);
    /* null args */
    CHECK(realmrun_campaign_parse(NULL, REALMRUN_CAMPAIGN_SIZE, &c) == REALMRUN_E_INVALID);
    CHECK(realmrun_campaign_parse(buf, REALMRUN_CAMPAIGN_SIZE, NULL) == REALMRUN_E_INVALID);
}

static void test_parse_bad_count(void)
{
    uint8_t buf[REALMRUN_CAMPAIGN_SIZE];
    realmrun_campaign c;

    /* count 0 -> INVALID */
    build_campaign(buf, 4);
    put_u16le(buf, REALMRUN_CAMPAIGN_OFF_COUNT, 0);
    CHECK(realmrun_campaign_parse(buf, sizeof(buf), &c) == REALMRUN_E_INVALID);

    /* count 11 (> 10 slots) -> INVALID */
    build_campaign(buf, 4);
    put_u16le(buf, REALMRUN_CAMPAIGN_OFF_COUNT, 11);
    CHECK(realmrun_campaign_parse(buf, sizeof(buf), &c) == REALMRUN_E_INVALID);

    /* count larger than populated Table-A slots -> INVALID: 4 real slots but
     * count says 5 (slot 4 is zero-filled). */
    build_campaign(buf, 4);
    put_u16le(buf, REALMRUN_CAMPAIGN_OFF_COUNT, 5);
    CHECK(realmrun_campaign_parse(buf, sizeof(buf), &c) == REALMRUN_E_INVALID);

    /* high byte non-zero (0x2d) makes count > 10 -> INVALID */
    build_campaign(buf, 4);
    buf[REALMRUN_CAMPAIGN_OFF_COUNT + 1] = 0x01; /* count becomes 0x0104 */
    CHECK(realmrun_campaign_parse(buf, sizeof(buf), &c) == REALMRUN_E_INVALID);
}

static void test_parse_junk_after_nul(void)
{
    uint8_t buf[REALMRUN_CAMPAIGN_SIZE];
    build_campaign(buf, 2);
    /* Stuff junk into the code slot after its NUL and into a Table-A slot. */
    put_slot(buf, REALMRUN_CAMPAIGN_OFF_CODE, "AB"); /* "AB\0" */
    buf[REALMRUN_CAMPAIGN_OFF_CODE + 3] = 'Z';       /* junk after NUL */
    buf[REALMRUN_CAMPAIGN_OFF_CODE + 8] = 'Q';       /* last slot byte, junk */
    put_slot(buf, REALMRUN_CAMPAIGN_OFF_TABLE_A, "m0"); /* "m0\0" */
    buf[REALMRUN_CAMPAIGN_OFF_TABLE_A + 3] = 'X';

    realmrun_campaign c;
    CHECK(realmrun_campaign_parse(buf, sizeof(buf), &c) == REALMRUN_OK);
    CHECK(strcmp(c.code, "AB") == 0);        /* cut at the first NUL */
    CHECK(strcmp(c.scenario[0], "m0") == 0); /* junk after NUL ignored */
}

/* ---- directory / VFS resolution ------------------------------------------ */

static void mkpath(const char *dir, const char *rel)
{
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", dir, rel);
    if (mkdir(path, 0755) != 0) { /* ignore EEXIST */ }
}

static void write_file(const char *dir, const char *rel, const uint8_t *data, size_t len)
{
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", dir, rel);
    FILE *f = fopen(path, "wb");
    if (!f) { fprintf(stderr, "fixture setup failed: %s\n", path); exit(2); }
    if (len) fwrite(data, 1, len, f);
    fclose(f);
}

static void rm_file(const char *dir, const char *rel)
{
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", dir, rel);
    unlink(path);
}

static void test_directory_resolution(void)
{
    char tmpl[] = "/tmp/realmrun-camp-XXXXXX";
    char *dir = mkdtemp(tmpl);
    CHECK(dir != NULL);
    if (!dir) return;

    const uint16_t N = 3;
    uint8_t buf[REALMRUN_CAMPAIGN_SIZE];
    build_campaign(buf, N);
    write_file(dir, "CAMPAIGN.DAT", buf, sizeof(buf));

    /* SCENARIO/<code> dirs. Use UPPER-case dir names against lower-case Table-A
     * codes to exercise case-insensitive resolution. Each gets a MAP.DAT so the
     * dir is non-empty (the index holds files only). */
    mkpath(dir, "SCENARIO");
    const uint8_t stub[4] = {1, 2, 3, 4};
    mkpath(dir, "SCENARIO/SCN0");
    write_file(dir, "SCENARIO/SCN0/MAP.DAT", stub, sizeof(stub));
    mkpath(dir, "SCENARIO/SCN1");
    write_file(dir, "SCENARIO/SCN1/MAP.DAT", stub, sizeof(stub));
    /* scn2 deliberately MISSING -> NOT_FOUND */

    /* Per-episode sidecars: OPT+Rules for all; REWARD omitted for the last
     * episode (count-1 case). */
    for (uint16_t i = 0; i < N; i++) {
        char name[32];
        snprintf(name, sizeof(name), "OPT%u.DAT", i);
        write_file(dir, name, stub, sizeof(stub));
        snprintf(name, sizeof(name), "Rules%u.ini", i);
        write_file(dir, name, stub, sizeof(stub));
        if (i < N - 1) {
            snprintf(name, sizeof(name), "REWARD%u.DAT", i);
            write_file(dir, name, stub, sizeof(stub));
        }
    }

    realmrun_vfs *vfs = NULL;
    CHECK(realmrun_vfs_open(&vfs, dir, NULL, NULL) == REALMRUN_OK);
    if (vfs) {
        /* scn0/scn1 resolve (case-insensitively), scn2 does not */
        char out[1024];
        CHECK(realmrun_campaign_resolve_scenario(vfs, "SCENARIO", "scn0", out, sizeof(out)) == REALMRUN_OK);
        CHECK(strcmp(out, "SCENARIO/scn0") == 0);
        CHECK(realmrun_campaign_resolve_scenario(vfs, "SCENARIO", "scn1", NULL, 0) == REALMRUN_OK);
        CHECK(realmrun_campaign_resolve_scenario(vfs, "SCENARIO", "scn2", NULL, 0) == REALMRUN_E_NOT_FOUND);
        /* default scenario root when NULL */
        CHECK(realmrun_campaign_resolve_scenario(vfs, NULL, "scn0", NULL, 0) == REALMRUN_OK);
        /* bad args */
        CHECK(realmrun_campaign_resolve_scenario(vfs, "SCENARIO", "", NULL, 0) == REALMRUN_E_INVALID);

        /* sidecars: present for 0..N-1, reward absent on the last */
        for (uint16_t i = 0; i < N; i++) {
            realmrun_campaign_sidecars sc;
            CHECK(realmrun_campaign_sidecars_detect(vfs, "", (int)i, &sc) == REALMRUN_OK);
            CHECK(sc.has_opt == 1);
            CHECK(sc.has_rules == 1);
            CHECK(sc.has_reward == (i < N - 1 ? 1 : 0));
        }

        /* vfs_dir_exists directly: present dir, absent dir, root */
        CHECK(realmrun_vfs_dir_exists(vfs, "SCENARIO") == 1);
        CHECK(realmrun_vfs_dir_exists(vfs, "scenario/scn0") == 1);
        CHECK(realmrun_vfs_dir_exists(vfs, "SCENARIO/scn2") == 0);
        CHECK(realmrun_vfs_dir_exists(vfs, "nope") == 0);
        CHECK(realmrun_vfs_dir_exists(vfs, "") == 1);

        realmrun_vfs_close(vfs);
    }

    /* teardown */
    rm_file(dir, "SCENARIO/SCN0/MAP.DAT");
    rm_file(dir, "SCENARIO/SCN1/MAP.DAT");
    char p[1024];
    snprintf(p, sizeof(p), "%s/SCENARIO/SCN0", dir); rmdir(p);
    snprintf(p, sizeof(p), "%s/SCENARIO/SCN1", dir); rmdir(p);
    snprintf(p, sizeof(p), "%s/SCENARIO", dir); rmdir(p);
    for (uint16_t i = 0; i < N; i++) {
        char name[32];
        snprintf(name, sizeof(name), "OPT%u.DAT", i); rm_file(dir, name);
        snprintf(name, sizeof(name), "Rules%u.ini", i); rm_file(dir, name);
        snprintf(name, sizeof(name), "REWARD%u.DAT", i); rm_file(dir, name);
    }
    rm_file(dir, "CAMPAIGN.DAT");
    rmdir(dir);
}

/* ---- linear advance ------------------------------------------------------ */

static void test_advance(void)
{
    uint8_t buf[REALMRUN_CAMPAIGN_SIZE];
    build_campaign(buf, 3);
    realmrun_campaign c;
    CHECK(realmrun_campaign_parse(buf, sizeof(buf), &c) == REALMRUN_OK);

    realmrun_campaign_progress p;
    realmrun_campaign_progress_init(&p, &c);
    CHECK(realmrun_campaign_current(&p) == 0);
    CHECK(!realmrun_campaign_finished(&p));

    /* a loss/resign does NOT advance: we simply don't call advance */
    CHECK(realmrun_campaign_current(&p) == 0);

    /* win -> next */
    CHECK(realmrun_campaign_advance(&p) == REALMRUN_OK);
    CHECK(realmrun_campaign_current(&p) == 1);
    CHECK(realmrun_campaign_advance(&p) == REALMRUN_OK);
    CHECK(realmrun_campaign_current(&p) == 2);
    CHECK(!realmrun_campaign_finished(&p));

    /* advancing past the last episode finishes the campaign */
    CHECK(realmrun_campaign_advance(&p) == REALMRUN_OK);
    CHECK(realmrun_campaign_finished(&p));
    CHECK(realmrun_campaign_current(&p) == -1);

    /* no advance past the end */
    CHECK(realmrun_campaign_advance(&p) == REALMRUN_E_OVERRUN);
    CHECK(realmrun_campaign_finished(&p));

    /* null safety */
    CHECK(realmrun_campaign_advance(NULL) == REALMRUN_E_INVALID);
    CHECK(realmrun_campaign_current(NULL) == -1);
    CHECK(realmrun_campaign_finished(NULL) == 0);
}

/* ---- .w3c packed campaign ------------------------------------------------ */

/* Builds an invented 29-byte signature ending in the printable version "2.00"
 * then a trailing NUL, plus some leading container bytes. */
static void build_w3c_signature(uint8_t sig[REALMRUN_W3C_SIG_SIZE])
{
    memset(sig, 0, REALMRUN_W3C_SIG_SIZE);
    /* invented leading magic text (not an original string) */
    const char *lead = "RRC-PACK-FIXTURE-CONTAINER";
    size_t ln = strlen(lead); /* 26 */
    memcpy(sig, lead, ln);
    /* bytes 24..27 = "2.00", byte 28 = NUL (ln=26 so overwrite tail) */
    memcpy(sig + 24, "2.00", 4);
    sig[28] = 0x00;
}

/* Builds a tiny .w3c pack into `buf`, returns its length. Two entries:
 * CAMPAIGN\X\CAMPAIGN.DAT and SCENARIO\Y\MAP.DAT, each with a small payload. */
static size_t build_w3c(uint8_t *buf, size_t cap)
{
    uint8_t sig[REALMRUN_W3C_SIG_SIZE];
    build_w3c_signature(sig);

    const char *p0 = "CAMPAIGN\\X\\CAMPAIGN.DAT";
    const char *p1 = "SCENARIO\\Y\\MAP.DAT";
    const uint8_t pay0[5] = {10, 20, 30, 40, 50};
    const uint8_t pay1[3] = {7, 8, 9};

    /* Lay out the directory first, then payloads; patch payload offsets. */
    size_t o = 0;
    memcpy(buf + o, sig, REALMRUN_W3C_SIG_SIZE); o += REALMRUN_W3C_SIG_SIZE;
    put_slot(buf, o, "PACKCODE"); o += REALMRUN_W3C_CODE; /* code slot (9 B) */
    const char *title = "Packed Fixture";
    uint16_t tlen = (uint16_t)strlen(title);
    put_u16le(buf, o, tlen); o += 2;
    memcpy(buf + o, title, tlen); o += tlen;
    put_u16le(buf, o, 2); o += 2; /* entry count */

    /* entry 0 header (payload offset patched later) */
    size_t e0_off_field, e1_off_field;
    uint16_t l0 = (uint16_t)strlen(p0);
    put_u16le(buf, o, l0); o += 2;
    memcpy(buf + o, p0, l0); o += l0;
    put_u32le(buf, o, (uint32_t)sizeof(pay0)); o += 4;
    e0_off_field = o; o += 4;
    /* entry 1 header */
    uint16_t l1 = (uint16_t)strlen(p1);
    put_u16le(buf, o, l1); o += 2;
    memcpy(buf + o, p1, l1); o += l1;
    put_u32le(buf, o, (uint32_t)sizeof(pay1)); o += 4;
    e1_off_field = o; o += 4;

    /* payloads */
    put_u32le(buf, e0_off_field, (uint32_t)o);
    memcpy(buf + o, pay0, sizeof(pay0)); o += sizeof(pay0);
    put_u32le(buf, e1_off_field, (uint32_t)o);
    memcpy(buf + o, pay1, sizeof(pay1)); o += sizeof(pay1);

    CHECK(o <= cap);
    return o;
}

static void test_w3c(void)
{
    uint8_t buf[512];
    size_t len = build_w3c(buf, sizeof(buf));

    /* compute the expected signature hash the way the test injects it */
    realmrun_sha256 d;
    realmrun_sha256_compute(buf, REALMRUN_W3C_SIG_SIZE, &d);
    char hex[65];
    realmrun_sha256_to_hex(&d, hex);

    realmrun_w3c pack;
    CHECK(realmrun_w3c_open(buf, len, hex, &pack) == REALMRUN_OK);
    CHECK(strcmp(pack.version, "2.00") == 0);
    CHECK(strcmp(pack.code, "PACKCODE") == 0);
    CHECK(pack.entry_count == 2);

    realmrun_w3c_entry e0, e1;
    CHECK(realmrun_w3c_entry_get(&pack, 0, &e0) == REALMRUN_OK);
    /* DOS backslash path normalised to '/' for the case-insensitive VFS */
    CHECK(strcmp(e0.dos_path, "CAMPAIGN\\X\\CAMPAIGN.DAT") == 0);
    CHECK(strcmp(e0.path, "CAMPAIGN/X/CAMPAIGN.DAT") == 0);
    CHECK(e0.payload_size == 5);
    CHECK(e0.payload[0] == 10 && e0.payload[4] == 50);

    CHECK(realmrun_w3c_entry_get(&pack, 1, &e1) == REALMRUN_OK);
    CHECK(strcmp(e1.path, "SCENARIO/Y/MAP.DAT") == 0);
    CHECK(e1.payload_size == 3);
    CHECK(e1.payload[0] == 7 && e1.payload[2] == 9);

    /* out of range */
    CHECK(realmrun_w3c_entry_get(&pack, 2, &e0) == REALMRUN_E_OVERRUN);

    /* wrong signature hash -> INVALID */
    char wrong[65];
    memcpy(wrong, hex, 65);
    wrong[0] = (wrong[0] == '0') ? '1' : '0';
    CHECK(realmrun_w3c_open(buf, len, wrong, &pack) == REALMRUN_E_INVALID);

    /* truncated buffer -> short */
    CHECK(realmrun_w3c_open(buf, REALMRUN_W3C_SIG_SIZE - 1, hex, &pack) == REALMRUN_E_TRUNCATED);

    /* null args */
    CHECK(realmrun_w3c_open(NULL, len, hex, &pack) == REALMRUN_E_INVALID);
    CHECK(realmrun_w3c_open(buf, len, NULL, &pack) == REALMRUN_E_INVALID);
}

/* The .w3c unpacker round-trips: mapping each DOS-backslash path through a VFS
 * over the unpacked tree finds the same file (case-insensitively). */
static void test_w3c_vfs_roundtrip(void)
{
    uint8_t buf[512];
    size_t len = build_w3c(buf, sizeof(buf));
    realmrun_sha256 d;
    realmrun_sha256_compute(buf, REALMRUN_W3C_SIG_SIZE, &d);
    char hex[65];
    realmrun_sha256_to_hex(&d, hex);

    realmrun_w3c pack;
    CHECK(realmrun_w3c_open(buf, len, hex, &pack) == REALMRUN_OK);

    char tmpl[] = "/tmp/realmrun-w3c-XXXXXX";
    char *dir = mkdtemp(tmpl);
    CHECK(dir != NULL);
    if (!dir) return;

    /* "unpack" every entry to disk using lower-case dirs (the real case will
     * differ from the stored path - the VFS must still resolve it). */
    mkpath(dir, "campaign");
    mkpath(dir, "campaign/x");
    mkpath(dir, "scenario");
    mkpath(dir, "scenario/y");
    for (size_t i = 0; i < pack.entry_count; i++) {
        realmrun_w3c_entry e;
        CHECK(realmrun_w3c_entry_get(&pack, i, &e) == REALMRUN_OK);
        /* lower-case the normalised path for the on-disk copy */
        char lower[REALMRUN_W3C_PATHMAX];
        size_t n = strlen(e.path);
        for (size_t k = 0; k <= n; k++) {
            char ch = e.path[k];
            lower[k] = (ch >= 'A' && ch <= 'Z') ? (char)(ch - 'A' + 'a') : ch;
        }
        write_file(dir, lower, e.payload, e.payload_size);
    }

    realmrun_vfs *vfs = NULL;
    CHECK(realmrun_vfs_open(&vfs, dir, NULL, NULL) == REALMRUN_OK);
    if (vfs) {
        for (size_t i = 0; i < pack.entry_count; i++) {
            realmrun_w3c_entry e;
            realmrun_w3c_entry_get(&pack, i, &e);
            /* resolve the ORIGINAL backslash path straight through the VFS */
            unsigned char *rd = NULL;
            size_t rn = 0;
            CHECK(realmrun_vfs_read_file(vfs, e.dos_path, &rd, &rn) == REALMRUN_OK);
            CHECK(rn == e.payload_size);
            if (rd && rn == e.payload_size)
                CHECK(memcmp(rd, e.payload, rn) == 0);
            free(rd);
        }
        realmrun_vfs_close(vfs);
    }

    /* teardown */
    rm_file(dir, "campaign/x/campaign.dat");
    rm_file(dir, "scenario/y/map.dat");
    char p[1024];
    snprintf(p, sizeof(p), "%s/campaign/x", dir); rmdir(p);
    snprintf(p, sizeof(p), "%s/campaign", dir); rmdir(p);
    snprintf(p, sizeof(p), "%s/scenario/y", dir); rmdir(p);
    snprintf(p, sizeof(p), "%s/scenario", dir); rmdir(p);
    rmdir(dir);
}

static void test_campaign_text_rules_resign(void)
{
    static const char k_story[] =
        "Line one\r\nline two.\r\n"
        "~PAGE~\r\n~E~\r\n\r\n~P~\r\nSecond page   wrapped\nhere.\r\n~H~\r\n";
    realmrun_campaign_text ct;
    CHECK(realmrun_campaign_text_parse((const uint8_t *)k_story, strlen(k_story), &ct) == REALMRUN_OK);
    CHECK(ct.page_count == 2);
    CHECK(strcmp(ct.pages[0], "Line one line two.") == 0);
    CHECK(strcmp(ct.pages[1], "Second page wrapped here.") == 0);

    static const char k_para[] = "First para.\r\n~H~\r\n~P~\r\nSecond para.\r\n";
    CHECK(realmrun_campaign_text_parse((const uint8_t *)k_para, strlen(k_para), &ct) == REALMRUN_OK);
    CHECK(ct.page_count == 1);
    CHECK(strcmp(ct.pages[0], "First para.\n\nSecond para.") == 0);

    static const char k_rules[] =
        "NULL=00000000000*\r\n"
        "Gnolls=55055000000W\r\n"
        "Dwarfs=55055000000H\r\n"
        "NULL=00000000000*\r\n"
        "NULL=00000000000*\r\n"
        "Lysea=55055000000W\r\n"
        "Giants=55055000000W\r\n"
        "Gorag=55055000000W\r\n";
    realmrun_campaign_rules cr;
    CHECK(realmrun_campaign_rules_parse((const uint8_t *)k_rules, strlen(k_rules), &cr) == REALMRUN_OK);
    CHECK(cr.loaded == 1);
    CHECK(cr.slots[0].has_name == 0 && cr.slots[0].role == '*');
    CHECK(cr.slots[1].has_name == 1 && strcmp(cr.slots[1].name, "Gnolls") == 0 && cr.slots[1].role == 'W');
    CHECK(cr.slots[2].has_name == 1 && strcmp(cr.slots[2].name, "Dwarfs") == 0 && cr.slots[2].role == 'H');
    CHECK(cr.slots[3].has_name == 0 && cr.slots[3].role == '*');
    CHECK(cr.slots[7].has_name == 1 && strcmp(cr.slots[7].name, "Gorag") == 0 && cr.slots[7].role == 'W');

    static const char k_resign[] =
        "[OPTION]\r\nPOWERFUL\r\n\r\n[CITIES]\r\nUpper Bridge\r\nHall of Pillars\r\n\r\n"
        "[SIDES]\r\nGnolls\r\n\r\n[RESIGNOFFER]\r\nEnemies beg for mercy.\r\n\r\n"
        "[RESIGNREFUSE]\r\nNo mercy!\r\n";
    realmrun_campaign_resign rs;
    CHECK(realmrun_campaign_resign_parse((const uint8_t *)k_resign, strlen(k_resign), &rs) == REALMRUN_OK);
    CHECK(rs.option_powerful == 1);
    CHECK(rs.req_city_count == 2);
    CHECK(strcmp(rs.req_cities[0], "Upper Bridge") == 0);
    CHECK(strcmp(rs.req_cities[1], "Hall of Pillars") == 0);
    CHECK(rs.req_side_count == 1 && strcmp(rs.req_sides[0], "Gnolls") == 0);
    CHECK(strcmp(rs.offer_text, "Enemies beg for mercy.") == 0);
    CHECK(strcmp(rs.refuse_text, "No mercy!") == 0);
}

int main(void)
{
    test_parse_good();
    test_parse_sizes();
    test_parse_bad_count();
    test_parse_junk_after_nul();
    test_directory_resolution();
    test_advance();
    test_w3c();
    test_w3c_vfs_roundtrip();
    test_campaign_text_rules_resign();
    TEST_EXIT();
}
