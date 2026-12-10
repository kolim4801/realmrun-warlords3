/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_CAMPAIGN_H
#define REALMRUN_CAMPAIGN_H

#include <stddef.h>
#include <stdint.h>
#include "error.h"
#include "vfs.h"

/* Warlords III campaign-flow reader (docs/FORMATS.md §"Campaign flow spec
 * (S-M6-01a)", T-M6-04a). Pure C11, no heap: every struct here is fixed-size
 * and borrows (never owns) the buffers it points at.
 *
 * Three layers, mirroring the M1-record / scenario split:
 *  - realmrun_campaign_parse(): decodes the fixed 506-byte CAMPAIGN.DAT record
 *    (short header + four parallel 9-byte-stride name tables of 10 slots + the
 *    realm name) into a fixed-size struct. Pure; borrows nothing.
 *  - the VFS helpers resolve each Table-A scenario code to a SCENARIO/<code>
 *    directory case-insensitively, and detect the per-episode OPT/Rules/REWARD
 *    sidecars - PRESENCE ONLY; their internal layout is (?) in S-M6-01a and is
 *    not decoded here.
 *  - realmrun_campaign_progress: the linear episode-advance state machine
 *    (current episode, advance-on-win, finished).
 *
 * Flow is LINEAR (S-M6-01a): one ordered scenario list (Table A); a win
 * advances to the next episode; there is NO branch-target / conditional
 * next-scenario field and NO heroes/armies/gold carry-over record in
 * CAMPAIGN.DAT. Carry-over lives in the save roster; per-episode balancing in
 * Rules<i>.ini; completion bonuses in REWARD<i>.DAT - none decoded here.
 *
 * Conventions shared with the record readers: little-endian; a name slot is a
 * fixed-width field cut at the first 0x00 inside the slot, so junk bytes after
 * the NUL (uninitialised writer memory) are never exposed. */

#define REALMRUN_CAMPAIGN_SIZE   506 /* fixed record size (10/10) */
#define REALMRUN_CAMPAIGN_SLOTS  10  /* table slots == max episodes */
#define REALMRUN_CAMPAIGN_SLOT   9   /* 8.3 code + NUL -> 9-byte slot stride */
#define REALMRUN_CAMPAIGN_CODE   9   /* campaign code field width @0x00 */
#define REALMRUN_CAMPAIGN_TITLE  35  /* title header region 0x09..0x2b */
#define REALMRUN_CAMPAIGN_REALM  10  /* realm/world name field width @0x1f0 */

/* measured field offsets (little-endian) */
#define REALMRUN_CAMPAIGN_OFF_CODE    0x00
#define REALMRUN_CAMPAIGN_OFF_TITLE   0x09
#define REALMRUN_CAMPAIGN_OFF_COUNT   0x2c
#define REALMRUN_CAMPAIGN_OFF_TABLE_A 0x2e  /* scenario-map codes (play order) */
#define REALMRUN_CAMPAIGN_OFF_TABLE_B 0xe2  /* briefing/intro picture base-names */
#define REALMRUN_CAMPAIGN_OFF_TABLE_C 0x13c /* start-text base-names */
#define REALMRUN_CAMPAIGN_OFF_TABLE_D 0x196 /* ending/win-text base-names */
#define REALMRUN_CAMPAIGN_OFF_REALM   0x1f0

typedef struct {
    char code[REALMRUN_CAMPAIGN_CODE + 1];   /* @0x00 8.3, matches dir name (case-insensitive) */
    char title[REALMRUN_CAMPAIGN_TITLE + 1]; /* @0x09 NUL-term in the header region */
    uint16_t episode_count;                  /* @0x2c, validated 1..10 */
    /* four parallel 10-slot, 9-byte-stride tables; the first `episode_count`
     * slots of Table A are the play order. Tables B/D are partly populated in
     * the corpus (all-zero slots are the empty string). */
    char scenario[REALMRUN_CAMPAIGN_SLOTS][REALMRUN_CAMPAIGN_SLOT + 1];   /* A @0x2e */
    char intro[REALMRUN_CAMPAIGN_SLOTS][REALMRUN_CAMPAIGN_SLOT + 1];      /* B @0xe2 */
    char start_text[REALMRUN_CAMPAIGN_SLOTS][REALMRUN_CAMPAIGN_SLOT + 1]; /* C @0x13c */
    char end_text[REALMRUN_CAMPAIGN_SLOTS][REALMRUN_CAMPAIGN_SLOT + 1];   /* D @0x196 */
    char realm[REALMRUN_CAMPAIGN_REALM + 1]; /* @0x1f0 realm/world name */
    uint8_t raw[REALMRUN_CAMPAIGN_SIZE];
    size_t raw_len;
} realmrun_campaign;

/* Parses a 506-byte CAMPAIGN.DAT buffer into *out. The u16 episode count @0x2c
 * must be 1..10 (its high byte 0x2d is 0 in 10/10), and the first `count`
 * Table-A slots must be non-empty - a count larger than the populated Table-A
 * list is rejected (S-M6-01a negative case). The 0x88..0xe1 inter-table region
 * is uninitialised writer memory and is deliberately NOT decoded (a non-zero
 * byte there must not become a field). Short -> REALMRUN_E_TRUNCATED; wrong size
 * or bad count -> REALMRUN_E_INVALID. Borrows nothing. */
realmrun_err realmrun_campaign_parse(const uint8_t *data, size_t len, realmrun_campaign *out);

/* Table-A scenario-map code for episode `i` (0-based), or NULL if i is out of
 * range (i < 0 or i >= episode_count). */
const char *realmrun_campaign_scenario_code(const realmrun_campaign *c, int i);

/* --- VFS resolution (case-insensitive) ------------------------------------ */

/* Resolves a Table-A scenario `code` to a directory under `scenario_root`
 * (default "SCENARIO" when NULL/empty) through the case-insensitive VFS; a
 * directory is "present" if the VFS indexes any file beneath it. On success
 * returns REALMRUN_OK and, if `out_dir` is non-NULL, writes the resolved request
 * path "<scenario_root>/<code>". REALMRUN_E_NOT_FOUND if no such directory,
 * REALMRUN_E_INVALID on bad args / overflow. */
realmrun_err realmrun_campaign_resolve_scenario(const realmrun_vfs *vfs,
                                                const char *scenario_root,
                                                const char *code,
                                                char *out_dir, size_t out_dir_size);

typedef struct {
    int has_opt;    /* OPT<i>.DAT present */
    int has_rules;  /* Rules<i>.ini present */
    int has_reward; /* REWARD<i>.DAT present (often absent for the last episode) */
} realmrun_campaign_sidecars;

/* Detects the per-episode OPT<i>.DAT / Rules<i>.ini / REWARD<i>.DAT sidecars for
 * episode `i` under `campaign_root` (the request-path prefix of the campaign
 * directory, e.g. "" when the VFS root is the campaign dir) through the
 * case-insensitive VFS. Presence only; contents are not decoded. Always returns
 * REALMRUN_OK for valid args (absence is a 0 flag, not an error). */
realmrun_err realmrun_campaign_sidecars_detect(const realmrun_vfs *vfs,
                                               const char *campaign_root, int i,
                                               realmrun_campaign_sidecars *out);

/* --- linear episode advance ----------------------------------------------- */

typedef struct {
    uint16_t count;   /* total episodes */
    uint16_t current; /* 0-based current episode; == count once finished */
} realmrun_campaign_progress;

/* Starts progress at episode 0 for a parsed campaign (count 0 if `c` is NULL). */
void realmrun_campaign_progress_init(realmrun_campaign_progress *p, const realmrun_campaign *c);

/* 0-based current episode, or -1 when the campaign is finished. */
int realmrun_campaign_current(const realmrun_campaign_progress *p);

/* 1 once every episode has been advanced past (current == count), else 0. */
int realmrun_campaign_finished(const realmrun_campaign_progress *p);

/* Advances to the next episode - a WIN. Loss/resign do NOT advance (the caller
 * simply does not call this and shows the loss/resign text). REALMRUN_E_OVERRUN
 * if already finished, REALMRUN_E_INVALID if `p` is NULL. */
realmrun_err realmrun_campaign_advance(realmrun_campaign_progress *p);

/* ======================================================================== */
/* *.w3c - packed campaign package                                          */
/* ======================================================================== */

#define REALMRUN_W3C_SIG_SIZE 29  /* signature magic incl. NUL */
#define REALMRUN_W3C_VERSION  4    /* version chars, e.g. "2.00" */
#define REALMRUN_W3C_CODE     9    /* 8.3 campaign code + NUL */
#define REALMRUN_W3C_PATHMAX  256  /* embedded-path cap */

typedef struct {
    const uint8_t *data; /* borrowed whole-pack buffer */
    size_t len;
    char version[REALMRUN_W3C_VERSION + 1]; /* last 4 printable sig chars, e.g. "2.00" */
    char code[REALMRUN_W3C_CODE + 1];       /* campaign code after the signature */
    size_t title_off;                       /* internal: title byte offset */
    uint16_t title_len;
    size_t dir_off;                         /* internal: first directory entry offset */
    uint16_t entry_count;
} realmrun_w3c;

typedef struct {
    char path[REALMRUN_W3C_PATHMAX];     /* normalised '/'-separated VFS request path */
    char dos_path[REALMRUN_W3C_PATHMAX]; /* original CAMPAIGN\..\.. backslash path */
    const uint8_t *payload;              /* borrowed, inside the pack buffer */
    size_t payload_size;
} realmrun_w3c_entry;

/* Opens a packed .w3c campaign. Because the original per-entry header offsets
 * stay (?) in S-M6-01a, the directory layout below is our clean-room container
 * (used by our own pack/unpack later); the measured parts - a 29-byte signature
 * magic whose last printable chars are the version, followed by the campaign
 * code and title, then an embedded directory of DOS-backslash
 * CAMPAIGN\..\.. / SCENARIO\..\.. paths with size/offset metadata and payloads -
 * match the spec. Layout:
 *   [0]      29 B signature magic (sha256-verified); last 4 printable chars = version
 *   [29]      9 B campaign code (8.3 + NUL, NUL-stop)
 *   [38]     u16 LE title length T, then T title bytes
 *   [40+T]   u16 LE directory entry count N, then N entries:
 *              u16 LE path length P, P path bytes (DOS '\' separators),
 *              u32 LE payload size, u32 LE payload offset (absolute, into buffer)
 *   payload bytes stored elsewhere in the buffer (typically after the directory).
 *
 * `expected_sig_sha256` is the 64-char lowercase hex of the expected signature
 * hash; the CALLER supplies it (tests inject their invented fixture's hash) so
 * no original signature string is ever hard-coded (LEGAL §5). Verifies
 * sha256(first 29 B) == expected, parses version/code/title/directory and
 * bounds-checks every entry and payload. Borrows `data`. REALMRUN_E_TRUNCATED if
 * short, REALMRUN_E_INVALID on signature mismatch / bad field, REALMRUN_E_OVERRUN
 * if a declared path or payload runs past the buffer. */
realmrun_err realmrun_w3c_open(const uint8_t *data, size_t len,
                               const char *expected_sig_sha256, realmrun_w3c *out);

/* Reads directory entry `index` (0-based) into *out, normalising its DOS
 * backslash path to the '/'-separated, case-insensitive form the VFS accepts
 * (so entry->path resolves against a VFS over the unpacked tree - the
 * round-trip). REALMRUN_E_OVERRUN if index >= entry_count, REALMRUN_E_INVALID on
 * bad args. */
realmrun_err realmrun_w3c_entry_get(const realmrun_w3c *pack, size_t index,
                                    realmrun_w3c_entry *out);

/* ---- campaign story/briefing text, Rules*.ini & Resign*.txt ------------ */

#define REALMRUN_CAMPAIGN_TEXT_MAX_PAGES 16
#define REALMRUN_CAMPAIGN_TEXT_PAGE_MAX  1024
#define REALMRUN_CAMPAIGN_RULE_SLOTS     8
#define REALMRUN_CAMPAIGN_RESIGN_MAX     8

typedef struct {
    int  page_count;
    char pages[REALMRUN_CAMPAIGN_TEXT_MAX_PAGES][REALMRUN_CAMPAIGN_TEXT_PAGE_MAX];
} realmrun_campaign_text;

typedef struct {
    int  has_name;
    char name[32];
    char role; /* 'H' (human), 'W'/'L'/'K' (AI tier), '*' (defer to SIDES.DAT) */
} realmrun_campaign_rule_slot;

typedef struct {
    int                         loaded;
    realmrun_campaign_rule_slot slots[REALMRUN_CAMPAIGN_RULE_SLOTS];
} realmrun_campaign_rules;

typedef struct {
    int  option_powerful; /* 0 = DIPLOMATIC, 1 = POWERFUL */
    int  req_city_count;
    char req_cities[REALMRUN_CAMPAIGN_RESIGN_MAX][32];
    int  req_side_count;
    char req_sides[REALMRUN_CAMPAIGN_RESIGN_MAX][32];
    char offer_text[512];
    char refuse_text[512];
} realmrun_campaign_resign;

/* Parses Campn.txt / stext*.TXT / LOSS*.TXT: splits pages on `~PAGE~`, expands
 * `~P~` to paragraph breaks (`\n\n`), strips other `~X~` markers (`~E~`/`~H~`),
 * and folds intra-paragraph line wraps cleanly. Zero dynamic allocation. */
realmrun_err realmrun_campaign_text_parse(const uint8_t *buf, size_t len,
                                          realmrun_campaign_text *out);

/* Parses Rules*.ini (`NameOrNULL=11digits<RoleChar>`, up to 8 side slots). */
realmrun_err realmrun_campaign_rules_parse(const uint8_t *buf, size_t len,
                                           realmrun_campaign_rules *out);

/* Parses Resign*.txt (`[OPTION]`, `[CITIES]`, `[SIDES]`, `[RESIGNOFFER]`,
 * `[RESIGNREFUSE]`). */
realmrun_err realmrun_campaign_resign_parse(const uint8_t *buf, size_t len,
                                            realmrun_campaign_resign *out);

#endif
