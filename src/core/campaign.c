/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "campaign.h"

#include <stdio.h>
#include <string.h>

#include "sha256.h"

/* --- little-endian / string helpers (shared shape with records.c) --------- */

static uint16_t read_u16le(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

static uint32_t read_u32le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* Copies a fixed-width slot into a NUL-terminated C string, stopping at the
 * first 0x00 inside the slot; the post-NUL bytes (possibly uninitialised writer
 * memory) are never read into `dst`. `dst_size` is always slot + 1. */
static void read_str(char *dst, size_t dst_size, const uint8_t *src, size_t slot)
{
    size_t n = 0;
    while (n < slot && src[n] != 0) n++;
    size_t copy = n < dst_size - 1 ? n : dst_size - 1;
    memcpy(dst, src, copy);
    dst[copy] = '\0';
}

/* ======================================================================== */
/* CAMPAIGN.DAT - fixed 506-byte record                                     */
/* ======================================================================== */

realmrun_err realmrun_campaign_parse(const uint8_t *data, size_t len, realmrun_campaign *out)
{
    if (!data || !out) return REALMRUN_E_INVALID;
    memset(out, 0, sizeof(*out));
    if (len < REALMRUN_CAMPAIGN_SIZE) return REALMRUN_E_TRUNCATED;
    if (len > REALMRUN_CAMPAIGN_SIZE) return REALMRUN_E_INVALID;

    /* Episode count: u16 @0x2c, 1..10 (high byte 0x2d is 0 in 10/10 -> the
     * >10 check below subsumes the high-byte-zero invariant). */
    uint16_t count = read_u16le(data + REALMRUN_CAMPAIGN_OFF_COUNT);
    if (count < 1 || count > REALMRUN_CAMPAIGN_SLOTS) return REALMRUN_E_INVALID;

    /* The first `count` Table-A slots must be populated (first byte != 0): a
     * count larger than the populated scenario list is rejected. */
    for (uint16_t i = 0; i < count; i++)
        if (data[REALMRUN_CAMPAIGN_OFF_TABLE_A + (size_t)i * REALMRUN_CAMPAIGN_SLOT] == 0)
            return REALMRUN_E_INVALID;

    memcpy(out->raw, data, REALMRUN_CAMPAIGN_SIZE);
    out->raw_len = REALMRUN_CAMPAIGN_SIZE;
    out->episode_count = count;

    read_str(out->code, sizeof(out->code), data + REALMRUN_CAMPAIGN_OFF_CODE, REALMRUN_CAMPAIGN_CODE);
    read_str(out->title, sizeof(out->title), data + REALMRUN_CAMPAIGN_OFF_TITLE, REALMRUN_CAMPAIGN_TITLE);
    read_str(out->realm, sizeof(out->realm), data + REALMRUN_CAMPAIGN_OFF_REALM, REALMRUN_CAMPAIGN_REALM);

    /* Four parallel 9-byte-stride tables; every slot is NUL-stopped, so a
     * zero-filled slot decodes to "" and junk after a NUL is ignored. The
     * 0x88..0xe1 inter-table bytes are never touched. */
    for (int i = 0; i < REALMRUN_CAMPAIGN_SLOTS; i++) {
        size_t s = (size_t)i * REALMRUN_CAMPAIGN_SLOT;
        read_str(out->scenario[i], sizeof(out->scenario[i]),
                 data + REALMRUN_CAMPAIGN_OFF_TABLE_A + s, REALMRUN_CAMPAIGN_SLOT);
        read_str(out->intro[i], sizeof(out->intro[i]),
                 data + REALMRUN_CAMPAIGN_OFF_TABLE_B + s, REALMRUN_CAMPAIGN_SLOT);
        read_str(out->start_text[i], sizeof(out->start_text[i]),
                 data + REALMRUN_CAMPAIGN_OFF_TABLE_C + s, REALMRUN_CAMPAIGN_SLOT);
        read_str(out->end_text[i], sizeof(out->end_text[i]),
                 data + REALMRUN_CAMPAIGN_OFF_TABLE_D + s, REALMRUN_CAMPAIGN_SLOT);
    }
    return REALMRUN_OK;
}

const char *realmrun_campaign_scenario_code(const realmrun_campaign *c, int i)
{
    if (!c || i < 0 || i >= (int)c->episode_count) return NULL;
    return c->scenario[i];
}

/* ======================================================================== */
/* VFS resolution                                                           */
/* ======================================================================== */

realmrun_err realmrun_campaign_resolve_scenario(const realmrun_vfs *vfs,
                                                const char *scenario_root,
                                                const char *code,
                                                char *out_dir, size_t out_dir_size)
{
    if (!vfs || !code || code[0] == '\0') return REALMRUN_E_INVALID;
    const char *root = (scenario_root && scenario_root[0]) ? scenario_root : "SCENARIO";

    char req[1024];
    int n = snprintf(req, sizeof(req), "%s/%s", root, code);
    if (n < 0 || (size_t)n >= sizeof(req)) return REALMRUN_E_INVALID;

    if (!realmrun_vfs_dir_exists(vfs, req)) return REALMRUN_E_NOT_FOUND;

    if (out_dir) {
        if ((size_t)n + 1 > out_dir_size) return REALMRUN_E_INVALID;
        memcpy(out_dir, req, (size_t)n + 1);
    }
    return REALMRUN_OK;
}

static int sidecar_present(const realmrun_vfs *vfs, const char *root,
                           const char *fmt, int i)
{
    char name[64];
    int n = snprintf(name, sizeof(name), fmt, i);
    if (n < 0 || (size_t)n >= sizeof(name)) return 0;

    char req[1024];
    if (root && root[0]) n = snprintf(req, sizeof(req), "%s/%s", root, name);
    else                 n = snprintf(req, sizeof(req), "%s", name);
    if (n < 0 || (size_t)n >= sizeof(req)) return 0;

    char resolved[1024];
    return realmrun_vfs_resolve(vfs, req, resolved, sizeof(resolved)) == REALMRUN_OK;
}

realmrun_err realmrun_campaign_sidecars_detect(const realmrun_vfs *vfs,
                                               const char *campaign_root, int i,
                                               realmrun_campaign_sidecars *out)
{
    if (!vfs || !out || i < 0) return REALMRUN_E_INVALID;
    out->has_opt    = sidecar_present(vfs, campaign_root, "OPT%d.DAT", i);
    out->has_rules  = sidecar_present(vfs, campaign_root, "Rules%d.ini", i);
    out->has_reward = sidecar_present(vfs, campaign_root, "REWARD%d.DAT", i);
    return REALMRUN_OK;
}

/* ======================================================================== */
/* Linear episode advance                                                   */
/* ======================================================================== */

void realmrun_campaign_progress_init(realmrun_campaign_progress *p, const realmrun_campaign *c)
{
    if (!p) return;
    p->count = c ? c->episode_count : 0;
    p->current = 0;
}

int realmrun_campaign_current(const realmrun_campaign_progress *p)
{
    if (!p || p->current >= p->count) return -1;
    return (int)p->current;
}

int realmrun_campaign_finished(const realmrun_campaign_progress *p)
{
    return (p && p->current >= p->count) ? 1 : 0;
}

realmrun_err realmrun_campaign_advance(realmrun_campaign_progress *p)
{
    if (!p) return REALMRUN_E_INVALID;
    if (p->current >= p->count) return REALMRUN_E_OVERRUN;
    p->current++;
    return REALMRUN_OK;
}

/* ======================================================================== */
/* *.w3c packed-campaign reader                                             */
/* ======================================================================== */

realmrun_err realmrun_w3c_open(const uint8_t *data, size_t len,
                               const char *expected_sig_sha256, realmrun_w3c *out)
{
    if (!data || !out || !expected_sig_sha256) return REALMRUN_E_INVALID;
    memset(out, 0, sizeof(*out));
    if (len < REALMRUN_W3C_SIG_SIZE) return REALMRUN_E_TRUNCATED;

    /* Signature identity: compare sha256(first 29 B) to the caller's expected
     * hash (never a hard-coded original string, LEGAL §5). */
    realmrun_sha256 digest;
    realmrun_sha256_compute(data, REALMRUN_W3C_SIG_SIZE, &digest);
    if (!realmrun_sha256_equal_hex(&digest, expected_sig_sha256)) return REALMRUN_E_INVALID;

    /* Version = the last 4 printable chars of the signature (the trailing NUL,
     * and any padding, are skipped). */
    size_t e = REALMRUN_W3C_SIG_SIZE;
    while (e > 0 && !(data[e - 1] >= 0x20 && data[e - 1] <= 0x7e)) e--;
    if (e < REALMRUN_W3C_VERSION) return REALMRUN_E_INVALID;
    for (int k = 0; k < REALMRUN_W3C_VERSION; k++) {
        uint8_t ch = data[e - REALMRUN_W3C_VERSION + k];
        if (ch < 0x20 || ch > 0x7e) return REALMRUN_E_INVALID;
        out->version[k] = (char)ch;
    }
    out->version[REALMRUN_W3C_VERSION] = '\0';

    size_t off = REALMRUN_W3C_SIG_SIZE;

    /* Campaign code (9-byte slot). */
    if (off + REALMRUN_W3C_CODE > len) return REALMRUN_E_TRUNCATED;
    read_str(out->code, sizeof(out->code), data + off, REALMRUN_W3C_CODE);
    off += REALMRUN_W3C_CODE;

    /* Title: u16 length + bytes. */
    if (off + 2 > len) return REALMRUN_E_TRUNCATED;
    uint16_t tlen = read_u16le(data + off);
    off += 2;
    if (off + tlen > len) return REALMRUN_E_OVERRUN;
    out->title_off = off;
    out->title_len = tlen;
    off += tlen;

    /* Directory entry count. */
    if (off + 2 > len) return REALMRUN_E_TRUNCATED;
    out->entry_count = read_u16le(data + off);
    out->dir_off = off + 2;

    /* Walk once to validate every entry header and payload is in-bounds, so
     * realmrun_w3c_entry_get can read without any further checks. */
    size_t p = out->dir_off;
    for (uint16_t i = 0; i < out->entry_count; i++) {
        if (p + 2 > len) return REALMRUN_E_TRUNCATED;
        uint16_t plen = read_u16le(data + p);
        p += 2;
        if (plen == 0 || plen >= REALMRUN_W3C_PATHMAX) return REALMRUN_E_INVALID;
        if (p + plen > len) return REALMRUN_E_OVERRUN;
        p += plen;
        if (p + 8 > len) return REALMRUN_E_TRUNCATED;
        uint32_t psize = read_u32le(data + p);
        uint32_t poff = read_u32le(data + p + 4);
        p += 8;
        if ((size_t)poff > len || psize > len - (size_t)poff) return REALMRUN_E_OVERRUN;
    }

    out->data = data;
    out->len = len;
    return REALMRUN_OK;
}

realmrun_err realmrun_w3c_entry_get(const realmrun_w3c *pack, size_t index,
                                    realmrun_w3c_entry *out)
{
    if (!pack || !pack->data || !out) return REALMRUN_E_INVALID;
    if (index >= pack->entry_count) return REALMRUN_E_OVERRUN;
    memset(out, 0, sizeof(*out));

    /* Skip to entry `index` (all offsets validated by realmrun_w3c_open). */
    size_t p = pack->dir_off;
    for (size_t i = 0; i < index; i++) {
        uint16_t skip = read_u16le(pack->data + p);
        p += 2 + skip + 8;
    }

    uint16_t plen = read_u16le(pack->data + p);
    p += 2;
    memcpy(out->dos_path, pack->data + p, plen);
    out->dos_path[plen] = '\0';
    for (uint16_t k = 0; k < plen; k++) {
        char c = (char)pack->data[p + k];
        out->path[k] = (c == '\\') ? '/' : c;
    }
    out->path[plen] = '\0';
    p += plen;

    out->payload_size = read_u32le(pack->data + p);
    out->payload = pack->data + read_u32le(pack->data + p + 4);
    return REALMRUN_OK;
}

/* ---- campaign story/briefing text, Rules*.ini & Resign*.txt ------------ */

static int camp_is_space(unsigned char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static unsigned char camp_tolower(unsigned char c)
{
    return (c >= 'A' && c <= 'Z') ? (unsigned char)(c - 'A' + 'a') : c;
}

static int camp_ci_prefix(const char *s, size_t rem, const char *lit)
{
    size_t n = strlen(lit);
    if (rem < n) return 0;
    for (size_t i = 0; i < n; i++) {
        if (camp_tolower((unsigned char)s[i]) != camp_tolower((unsigned char)lit[i]))
            return 0;
    }
    return 1;
}

static int camp_ci_eq(const char *a, const char *b)
{
    while (*a && *b) {
        if (camp_tolower((unsigned char)*a) != camp_tolower((unsigned char)*b))
            return 0;
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

static void camp_trim_copy(const char *src, size_t len, char *dst, size_t cap)
{
    size_t s = 0, e = len;
    while (s < e && camp_is_space((unsigned char)src[s])) s++;
    while (e > s && camp_is_space((unsigned char)src[e - 1])) e--;
    size_t n = e - s;
    if (n >= cap) n = cap - 1;
    if (n > 0) memcpy(dst, src + s, n);
    dst[n] = '\0';
}

static void camp_flush_page(realmrun_campaign_text *out, const char *src, size_t len)
{
    if (out->page_count >= REALMRUN_CAMPAIGN_TEXT_MAX_PAGES)
        return;
    char buf[REALMRUN_CAMPAIGN_TEXT_PAGE_MAX];
    size_t o = 0;
    int pending_space = 0;
    int newlines = 0;
    int started = 0;

    for (size_t i = 0; i < len;) {
        size_t rem = len - i;
        if (src[i] == '~') {
            if (camp_ci_prefix(src + i, rem, "~P~")) {
                if (started)
                    newlines = 2;
                pending_space = 0;
                i += 3;
                continue;
            }
            /* Skip any other ~TAG~ marker up to closing '~' (max 8 chars). */
            size_t j = i + 1;
            while (j < len && j - i < 8 && src[j] != '~' &&
                   src[j] != '\r' && src[j] != '\n')
                j++;
            if (j < len && src[j] == '~') {
                i = j + 1;
                continue;
            }
        }
        unsigned char c = (unsigned char)src[i++];
        if (c == '\0')
            continue;
        if (camp_is_space(c)) {
            if (started)
                pending_space = 1;
            continue;
        }
        if (newlines >= 2) {
            if (o + 2 < sizeof(buf)) {
                buf[o++] = '\n';
                buf[o++] = '\n';
            }
            newlines = 0;
            pending_space = 0;
        } else if (pending_space) {
            if (o + 1 < sizeof(buf))
                buf[o++] = ' ';
            pending_space = 0;
        }
        if (o + 1 < sizeof(buf))
            buf[o++] = (char)c;
        started = 1;
    }
    while (o > 0 && (buf[o - 1] == ' ' || buf[o - 1] == '\n'))
        o--;
    if (o == 0)
        return;
    buf[o] = '\0';
    memcpy(out->pages[out->page_count], buf, o + 1);
    out->page_count++;
}

realmrun_err realmrun_campaign_text_parse(const uint8_t *buf, size_t len,
                                          realmrun_campaign_text *out)
{
    if (!out) return REALMRUN_E_INVALID;
    memset(out, 0, sizeof(*out));
    if (!buf || len == 0) return REALMRUN_OK;

    const char *s = (const char *)buf;
    size_t seg_start = 0;
    for (size_t i = 0; i < len;) {
        if (s[i] == '~' && camp_ci_prefix(s + i, len - i, "~PAGE~")) {
            camp_flush_page(out, s + seg_start, i - seg_start);
            i += 6;
            seg_start = i;
        } else {
            i++;
        }
    }
    camp_flush_page(out, s + seg_start, len - seg_start);
    return REALMRUN_OK;
}

realmrun_err realmrun_campaign_rules_parse(const uint8_t *buf, size_t len,
                                           realmrun_campaign_rules *out)
{
    if (!out) return REALMRUN_E_INVALID;
    memset(out, 0, sizeof(*out));
    for (int i = 0; i < REALMRUN_CAMPAIGN_RULE_SLOTS; i++)
        out->slots[i].role = '*';
    if (!buf || len == 0) return REALMRUN_E_TRUNCATED;

    const char *s = (const char *)buf;
    size_t pos = 0;
    int slot = 0;
    while (pos < len && slot < REALMRUN_CAMPAIGN_RULE_SLOTS) {
        size_t eol = pos;
        while (eol < len && s[eol] != '\r' && s[eol] != '\n') eol++;
        char line[160];
        camp_trim_copy(s + pos, eol - pos, line, sizeof(line));
        pos = eol;
        while (pos < len && (s[pos] == '\r' || s[pos] == '\n')) pos++;

        if (!line[0] || line[0] == '[' || line[0] == ';' || line[0] == '#')
            continue;
        char *eq = strchr(line, '=');
        if (!eq)
            continue;

        char key[64], val[64];
        camp_trim_copy(line, (size_t)(eq - line), key, sizeof(key));
        camp_trim_copy(eq + 1, strlen(eq + 1), val, sizeof(val));

        size_t vlen = strlen(val);
        if (vlen != 12 || strspn(val, "0123456789") != 11 ||
            !strchr("HWLK*hwlk", val[11]))
            continue;

        realmrun_campaign_rule_slot *rs = &out->slots[slot];
        if (key[0] && !camp_ci_eq(key, "NULL")) {
            rs->has_name = 1;
            snprintf(rs->name, sizeof(rs->name), "%.31s", key);
        }
        if (vlen > 0) {
            char rc = val[vlen - 1];
            if (rc >= 'a' && rc <= 'z') rc = (char)(rc - 'a' + 'A');
            if (rc == 'H' || rc == 'W' || rc == 'L' || rc == 'K' || rc == '*')
                rs->role = rc;
        }
        slot++;
    }
    if (slot == 0) return REALMRUN_E_INVALID;
    out->loaded = 1;
    return REALMRUN_OK;
}

realmrun_err realmrun_campaign_resign_parse(const uint8_t *buf, size_t len,
                                            realmrun_campaign_resign *out)
{
    if (!out) return REALMRUN_E_INVALID;
    memset(out, 0, sizeof(*out));
    if (!buf || len == 0) return REALMRUN_E_TRUNCATED;

    enum { SEC_NONE = 0, SEC_OPT, SEC_CITIES, SEC_SIDES, SEC_OFFER, SEC_REFUSE };
    int sec = SEC_NONE;
    const char *s = (const char *)buf;
    size_t pos = 0;

    while (pos < len) {
        size_t eol = pos;
        while (eol < len && s[eol] != '\r' && s[eol] != '\n') eol++;
        char line[512];
        camp_trim_copy(s + pos, eol - pos, line, sizeof(line));
        pos = eol;
        while (pos < len && (s[pos] == '\r' || s[pos] == '\n')) pos++;

        if (!line[0]) continue;
        size_t ll = strlen(line);
        if (line[0] == '[' && line[ll - 1] == ']') {
            line[ll - 1] = '\0';
            if (camp_ci_eq(line + 1, "OPTION")) sec = SEC_OPT;
            else if (camp_ci_eq(line + 1, "CITIES")) sec = SEC_CITIES;
            else if (camp_ci_eq(line + 1, "SIDES")) sec = SEC_SIDES;
            else if (camp_ci_eq(line + 1, "RESIGNOFFER")) sec = SEC_OFFER;
            else if (camp_ci_eq(line + 1, "RESIGNREFUSE")) sec = SEC_REFUSE;
            else sec = SEC_NONE;
            continue;
        }

        if (sec == SEC_OPT) {
            if (camp_ci_eq(line, "POWERFUL")) out->option_powerful = 1;
            else if (camp_ci_eq(line, "DIPLOMATIC")) out->option_powerful = 0;
        } else if (sec == SEC_CITIES) {
            if (out->req_city_count < REALMRUN_CAMPAIGN_RESIGN_MAX) {
                snprintf(out->req_cities[out->req_city_count], 32, "%.31s", line);
                out->req_city_count++;
            }
        } else if (sec == SEC_SIDES) {
            if (out->req_side_count < REALMRUN_CAMPAIGN_RESIGN_MAX) {
                snprintf(out->req_sides[out->req_side_count], 32, "%.31s", line);
                out->req_side_count++;
            }
        } else if (sec == SEC_OFFER || sec == SEC_REFUSE) {
            char *dst = (sec == SEC_OFFER) ? out->offer_text : out->refuse_text;
            size_t cap = sizeof(out->offer_text);
            size_t cur = strlen(dst);
            if (cur > 0 && cur + 1 < cap)
                dst[cur++] = ' ';
            if (cur + 1 < cap)
                snprintf(dst + cur, cap - cur, "%s", line);
        }
    }
    return REALMRUN_OK;
}
