/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "savegame.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "sha256.h"

/* RRSV v1 container (docs/SAVEGAME.md). Integers use explicit little-endian
 * encoding. */

static const uint8_t SG_MAGIC[4] = {'R', 'R', 'S', 'V'};

/* header: magic(4) + version u16(2) + section_count u16(2) */
#define SG_HEADER_BYTES 8
/* table entry: type u16(2) + offset u32(4) + length u32(4) + sha256 digest(32) */
#define SG_ENTRY_BYTES  (2 + 4 + 4 + 32)

/* fixed per-record sizes of the explicitly-encoded sections */
#define SG_ITEM_REC   ((size_t)(REALMRUN_ITEM_NAME + 1) + (REALMRUN_ITEM_ID + 1) + 2 + 8 + 1)
#define SG_HERO_REC   ((size_t)(REALMRUN_HERO_NAME + 1) + 8 + 4 + 4 + \
                       (size_t)REALMRUN_ITEM_SLOTS * SG_ITEM_REC)
#define SG_QUEST_REC  ((size_t)(1 + 1 + 1 + 4 + 4 + 4))
#define SG_QSIDE_REC  ((size_t)(4 + 4) + (size_t)REALMRUN_QUEST_SLOTS * SG_QUEST_REC)
#define SG_CODEPATCH_BYTES ((size_t)1 + REALMRUN_CODEPATCH_GROUP_COUNT)
#define SG_META_BYTES 152

/* ---- little-endian byte writer over a pre-sized buffer (mirrors game.c) ---- */
typedef struct { uint8_t *p; size_t pos; } wr;
static void w8(wr *w, uint8_t v)   { w->p[w->pos++] = v; }
static void w16(wr *w, uint16_t v) { w8(w, (uint8_t)v); w8(w, (uint8_t)(v >> 8)); }
static void w32(wr *w, uint32_t v) { w16(w, (uint16_t)v); w16(w, (uint16_t)(v >> 16)); }
static void w64(wr *w, uint64_t v) { w32(w, (uint32_t)v); w32(w, (uint32_t)(v >> 32)); }
static void wbuf(wr *w, const void *b, size_t n) { memcpy(w->p + w->pos, b, n); w->pos += n; }

/* ---- bounded little-endian reader (mirrors game.c) ---- */
typedef struct { const uint8_t *p; size_t len, pos; int err; } rd;
static int rneed(rd *r, size_t n) { if (r->err || r->pos + n > r->len) { r->err = 1; return 0; } return 1; }
static uint8_t  r8(rd *r)  { if (!rneed(r, 1)) return 0; return r->p[r->pos++]; }
static uint16_t r16(rd *r) { uint16_t a = r8(r); return (uint16_t)(a | ((uint16_t)r8(r) << 8)); }
static uint32_t r32(rd *r) { uint32_t a = r16(r); return a | ((uint32_t)r16(r) << 16); }
static uint64_t r64(rd *r) { uint64_t a = r32(r); return a | ((uint64_t)r32(r) << 32); }
static void rstr(rd *r, char *b, size_t n) { /* raw copy, force NUL-termination */
    if (!rneed(r, n)) { memset(b, 0, n); return; }
    memcpy(b, r->p + r->pos, n); r->pos += n; b[n - 1] = '\0';
}

static void write_meta_name(wr *w, const char *name, size_t cap)
{
    size_t n = 0;
    while (n < cap - 1 && name[n]) n++;
    wbuf(w, name, n);
    memset(w->p + w->pos, 0, cap - n);
    w->pos += cap - n;
}

static void write_meta(wr *w, const realmrun_save_meta *m)
{
    wbuf(w, "RRMT", 4);
    w16(w, 1);
    w16(w, 0);
    w32(w, (uint32_t)m->turn);
    w32(w, (uint32_t)m->active_side);
    w64(w, (uint64_t)m->saved_unix);
    write_meta_name(w, m->scenario, sizeof m->scenario);
    write_meta_name(w, m->empire, sizeof m->empire);
}

realmrun_err realmrun_save_meta_encode(const realmrun_save_meta *m,
                                       uint8_t **out_buf, size_t *out_len)
{
    if (!m || !out_buf || !out_len) return REALMRUN_E_INVALID;
    *out_len = 0;
    *out_buf = malloc(SG_META_BYTES);
    if (!*out_buf) return REALMRUN_E_NOMEM;
    wr w = { *out_buf, 0 };
    write_meta(&w, m);
    *out_len = w.pos;
    return REALMRUN_OK;
}

realmrun_err realmrun_save_meta_decode(const uint8_t *buf, size_t len,
                                       realmrun_save_meta *out)
{
    if (!buf || !out) return REALMRUN_E_INVALID;
    if (len < SG_META_BYTES) return REALMRUN_E_TRUNCATED;
    if (memcmp(buf, "RRMT", 4) != 0) return REALMRUN_E_INVALID;
    rd r = { buf, len, 4, 0 };
    if (r16(&r) != 1) return REALMRUN_E_UNSUPPORTED;
    if (r16(&r) != 0 || len != SG_META_BYTES) return REALMRUN_E_INVALID;
    realmrun_save_meta m = {0};
    m.turn = (int32_t)r32(&r);
    m.active_side = (int32_t)r32(&r);
    m.saved_unix = (int64_t)r64(&r);
    rstr(&r, m.scenario, sizeof m.scenario);
    rstr(&r, m.empire, sizeof m.empire);
    *out = m;
    return REALMRUN_OK;
}

/* ================================ save ================================= */

static int hero_count_ok(int n)  { return n >= 0 && n <= REALMRUN_SAVEGAME_MAX_HEROES; }
static int quest_count_ok(int n) { return n >= 0 && n <= REALMRUN_SAVEGAME_MAX_QUESTS; }

/* The codepatch config to record: the explicit override, else the game's
 * borrowed pointer (may be NULL => no codepatch section). */
static const realmrun_codepatch *save_codepatch(const realmrun_savegame *sv)
{
    if (sv->codepatch) return sv->codepatch;
    return sv->game ? sv->game->codepatch : NULL;
}

static int has_heroes(const realmrun_savegame *sv) { return sv->heroes && sv->hero_count > 0; }
static int has_quests(const realmrun_savegame *sv) { return sv->quests && sv->quest_count > 0; }
static int has_hero_state(const realmrun_savegame *sv)
{
    return sv->hero_state && sv->hero_state_count > 0;
}

/* The diplomacy blob is self-sized by realmrun_diplo_save_size (0 on a NULL or
 * out-of-range side_count); a supplied-but-invalid state is rejected up front. */
static int diplo_ok(const realmrun_savegame *sv)
{
    return !sv->diplomacy || realmrun_diplo_save_size(sv->diplomacy) > 0;
}

static int seats_ok(const realmrun_savegame *sv)
{
    return !sv->seats || realmrun_seats_save_size(sv->seats) > 0;
}

static int hero_state_ok(const realmrun_savegame *sv)
{
    if (!hero_count_ok(sv->hero_state_count)) return 0;
    if (sv->hero_state_count > 0 && !sv->hero_state) return 0;
    return !has_hero_state(sv) ||
           realmrun_heroes_save_size(sv->hero_state, sv->hero_state_count) > 0;
}

/* The frontend blob is opaque here; only its size is container-relevant. A
 * NULL / zero-length blob omits the section; an over-cap blob is rejected. */
static int has_frontend(const realmrun_savegame *sv)
{
    return sv->frontend && sv->frontend_len > 0;
}

static int frontend_ok(const realmrun_savegame *sv)
{
    return !sv->frontend || sv->frontend_len <= REALMRUN_SAVEGAME_MAX_FRONTEND;
}

static int history_ok(const realmrun_savegame *sv)
{
    return !sv->history || realmrun_history_save_size(sv->history) > 0;
}

size_t realmrun_savegame_size(const realmrun_savegame *sv)
{
    if (!sv || !sv->game) return 0;
    if (!hero_count_ok(sv->hero_count) || !quest_count_ok(sv->quest_count)) return 0;
    if (!diplo_ok(sv) || !seats_ok(sv) || !hero_state_ok(sv) || !frontend_ok(sv) ||
        !history_ok(sv))
        return 0;

    int nsec = 1; /* GAME, always present */
    size_t pay = realmrun_game_save_size(sv->game);
    if (save_codepatch(sv)) { nsec++; pay += SG_CODEPATCH_BYTES; }
    if (sv->campaign)       { nsec++; pay += realmrun_campaign_game_progress_len(sv->campaign); }
    if (has_heroes(sv))     { nsec++; pay += 2 + (size_t)sv->hero_count  * SG_HERO_REC; }
    if (has_quests(sv))     { nsec++; pay += 2 + (size_t)sv->quest_count * SG_QSIDE_REC; }
    if (sv->diplomacy)      { nsec++; pay += realmrun_diplo_save_size(sv->diplomacy); }
    if (sv->seats)          { nsec++; pay += realmrun_seats_save_size(sv->seats); }
    if (has_hero_state(sv)) {
        nsec++;
        pay += realmrun_heroes_save_size(sv->hero_state, sv->hero_state_count);
    }
    if (has_frontend(sv)) { nsec++; pay += sv->frontend_len; }
    if (sv->history)      { nsec++; pay += realmrun_history_save_size(sv->history); }
    if (sv->meta)         { nsec++; pay += SG_META_BYTES; }

    return SG_HEADER_BYTES + (size_t)nsec * SG_ENTRY_BYTES + pay;
}

static void write_hero(wr *w, const realmrun_hero *h)
{
    wbuf(w, h->name, REALMRUN_HERO_NAME + 1);
    w64(w, (uint64_t)(int64_t)h->xp);
    w32(w, (uint32_t)(int32_t)h->level);
    w32(w, (uint32_t)(int32_t)h->items.count);
    for (int s = 0; s < REALMRUN_ITEM_SLOTS; s++) {
        const realmrun_item *it = &h->items.slots[s];
        wbuf(w, it->name, REALMRUN_ITEM_NAME + 1);
        wbuf(w, it->id, REALMRUN_ITEM_ID + 1);
        w16(w, it->value);
        w64(w, (uint64_t)(int64_t)it->combat_bonus);
        w8(w, (uint8_t)(it->occupied ? 1 : 0));
    }
}

static void write_qside(wr *w, const realmrun_quest_side *qs)
{
    w32(w, (uint32_t)(int32_t)qs->block_until);
    w32(w, (uint32_t)(int32_t)qs->last_take_turn);
    for (int s = 0; s < REALMRUN_QUEST_SLOTS; s++) {
        const realmrun_quest *q = &qs->quests[s];
        w8(w, (uint8_t)(q->active ? 1 : 0));
        w8(w, (uint8_t)q->type);
        w8(w, (uint8_t)q->difficulty);
        w32(w, (uint32_t)(int32_t)q->hero);
        w32(w, (uint32_t)(int32_t)q->taken_turn);
        w32(w, (uint32_t)(int32_t)q->progress);
    }
}

/* Serialise one section's payload into p[0..len). The GAME and CAMPAIGN
 * payloads delegate to the existing module codecs (RRGS / RRCP blobs). */
static realmrun_err write_payload(const realmrun_savegame *sv,
                                  const realmrun_codepatch *cp,
                                  uint16_t type, uint8_t *p, size_t len)
{
    wr w = { p, 0 };
    switch (type) {
    case REALMRUN_SAVEGAME_SEC_GAME: {
        size_t wl = 0;
        realmrun_err e = realmrun_game_save(sv->game, p, len, &wl);
        if (e != REALMRUN_OK) return e;
        return wl == len ? REALMRUN_OK : REALMRUN_E_INVALID;
    }
    case REALMRUN_SAVEGAME_SEC_CODEPATCH:
        w8(&w, (uint8_t)(cp->master ? 1 : 0));
        for (int g = 0; g < REALMRUN_CODEPATCH_GROUP_COUNT; g++)
            w8(&w, (uint8_t)(cp->group[g] ? 1 : 0));
        return REALMRUN_OK;
    case REALMRUN_SAVEGAME_SEC_CAMPAIGN: {
        size_t wl = 0;
        realmrun_err e = realmrun_campaign_game_progress_save(sv->campaign, p, len, &wl);
        if (e != REALMRUN_OK) return e;
        return wl == len ? REALMRUN_OK : REALMRUN_E_INVALID;
    }
    case REALMRUN_SAVEGAME_SEC_HEROES:
        w16(&w, (uint16_t)sv->hero_count);
        for (int i = 0; i < sv->hero_count; i++) write_hero(&w, &sv->heroes[i]);
        return REALMRUN_OK;
    case REALMRUN_SAVEGAME_SEC_QUESTS:
        w16(&w, (uint16_t)sv->quest_count);
        for (int i = 0; i < sv->quest_count; i++) write_qside(&w, &sv->quests[i]);
        return REALMRUN_OK;
    case REALMRUN_SAVEGAME_SEC_DIPLOMACY: {
        size_t wl = 0;
        realmrun_err e = realmrun_diplo_save(sv->diplomacy, p, len, &wl);
        if (e != REALMRUN_OK) return e;
        return wl == len ? REALMRUN_OK : REALMRUN_E_INVALID;
    }
    case REALMRUN_SAVEGAME_SEC_SEATS: {
        size_t wl = realmrun_seats_save(sv->seats, p, len);
        return wl == len ? REALMRUN_OK : REALMRUN_E_INVALID;
    }
    case REALMRUN_SAVEGAME_SEC_HERO_STATE: {
        size_t wl = realmrun_heroes_save(sv->hero_state, sv->hero_state_count, p, len);
        return wl == len ? REALMRUN_OK : REALMRUN_E_INVALID;
    }
    case REALMRUN_SAVEGAME_SEC_FRONTEND:
        memcpy(p, sv->frontend, len);
        return REALMRUN_OK;
    case REALMRUN_SAVEGAME_SEC_HISTORY: {
        size_t wl = 0;
        realmrun_err e = realmrun_history_save(sv->history, p, len, &wl);
        if (e != REALMRUN_OK) return e;
        return wl == len ? REALMRUN_OK : REALMRUN_E_INVALID;
    }
    case REALMRUN_SAVEGAME_SEC_META:
        write_meta(&w, sv->meta);
        return REALMRUN_OK;
    }
    return REALMRUN_E_INVALID;
}

realmrun_err realmrun_savegame_save(const realmrun_savegame *sv,
                                    uint8_t *buf, size_t cap, size_t *out_len)
{
    if (!sv || !sv->game || !buf) return REALMRUN_E_INVALID;
    if (!hero_count_ok(sv->hero_count) || !quest_count_ok(sv->quest_count))
        return REALMRUN_E_INVALID;
    if (!diplo_ok(sv) || !seats_ok(sv) || !hero_state_ok(sv) || !frontend_ok(sv) ||
        !history_ok(sv))
        return REALMRUN_E_INVALID;

    size_t need = realmrun_savegame_size(sv);
    if (cap < need) return REALMRUN_E_OVERRUN;

    /* Enumerate present sections in canonical (ascending type) order. */
    struct { uint16_t type; size_t len; } plan[REALMRUN_SAVEGAME_MAX_SECTIONS];
    int n = 0;
    plan[n].type = REALMRUN_SAVEGAME_SEC_GAME;
    plan[n].len  = realmrun_game_save_size(sv->game); n++;
    const realmrun_codepatch *cp = save_codepatch(sv);
    if (cp) { plan[n].type = REALMRUN_SAVEGAME_SEC_CODEPATCH; plan[n].len = SG_CODEPATCH_BYTES; n++; }
    if (sv->campaign) { plan[n].type = REALMRUN_SAVEGAME_SEC_CAMPAIGN;
                        plan[n].len = realmrun_campaign_game_progress_len(sv->campaign); n++; }
    if (has_heroes(sv)) { plan[n].type = REALMRUN_SAVEGAME_SEC_HEROES;
                          plan[n].len = 2 + (size_t)sv->hero_count * SG_HERO_REC; n++; }
    if (has_quests(sv)) { plan[n].type = REALMRUN_SAVEGAME_SEC_QUESTS;
                          plan[n].len = 2 + (size_t)sv->quest_count * SG_QSIDE_REC; n++; }
    if (sv->diplomacy) { plan[n].type = REALMRUN_SAVEGAME_SEC_DIPLOMACY;
                         plan[n].len = realmrun_diplo_save_size(sv->diplomacy); n++; }
    if (sv->seats)     { plan[n].type = REALMRUN_SAVEGAME_SEC_SEATS;
                         plan[n].len = realmrun_seats_save_size(sv->seats); n++; }
    if (has_hero_state(sv)) {
        plan[n].type = REALMRUN_SAVEGAME_SEC_HERO_STATE;
        plan[n].len  = realmrun_heroes_save_size(sv->hero_state, sv->hero_state_count);
        n++;
    }
    if (has_frontend(sv)) { plan[n].type = REALMRUN_SAVEGAME_SEC_FRONTEND;
                            plan[n].len = sv->frontend_len; n++; }
    if (sv->history)      { plan[n].type = REALMRUN_SAVEGAME_SEC_HISTORY;
                            plan[n].len = realmrun_history_save_size(sv->history); n++; }
    if (sv->meta)         { plan[n].type = REALMRUN_SAVEGAME_SEC_META;
                            plan[n].len = SG_META_BYTES; n++; }

    size_t payload_base = SG_HEADER_BYTES + (size_t)n * SG_ENTRY_BYTES;

    /* Write the payloads first (offsets are known), recording each offset. */
    size_t off[REALMRUN_SAVEGAME_MAX_SECTIONS];
    size_t cur = payload_base;
    for (int i = 0; i < n; i++) {
        off[i] = cur;
        realmrun_err e = write_payload(sv, cp, plan[i].type, buf + cur, plan[i].len);
        if (e != REALMRUN_OK) return e;
        cur += plan[i].len;
    }

    /* Header + section table (digest each written payload). */
    wr w = { buf, 0 };
    wbuf(&w, SG_MAGIC, 4);
    w16(&w, REALMRUN_SAVEGAME_VERSION);
    w16(&w, (uint16_t)n);
    for (int i = 0; i < n; i++) {
        realmrun_sha256 d;
        realmrun_sha256_compute(buf + off[i], plan[i].len, &d);
        w16(&w, plan[i].type);
        w32(&w, (uint32_t)off[i]);
        w32(&w, (uint32_t)plan[i].len);
        wbuf(&w, d.bytes, 32);
    }

    if (out_len) *out_len = need;
    return REALMRUN_OK;
}

/* ================================ load ================================= */

/* A section located in the RRSV table. */
typedef struct { size_t off, len; const uint8_t *digest; int present; } sg_sec;

#define SG_SECTION_COUNT (REALMRUN_SAVEGAME_SEC_META + 1)
#define SG_MAX_TABLE_END (SG_HEADER_BYTES + REALMRUN_SAVEGAME_MAX_SECTIONS * SG_ENTRY_BYTES)

static realmrun_err read_table(const uint8_t *buf, size_t table_len, size_t file_len,
                               sg_sec sections[SG_SECTION_COUNT])
{
    if (table_len < SG_HEADER_BYTES) return REALMRUN_E_TRUNCATED;
    if (memcmp(buf, SG_MAGIC, 4) != 0) return REALMRUN_E_INVALID;
    rd r = { buf, table_len, 4, 0 };
    uint16_t version = r16(&r);
    uint16_t count = r16(&r);
    if (version > REALMRUN_SAVEGAME_VERSION) return REALMRUN_E_UNSUPPORTED;
    if (version == 0 || count > REALMRUN_SAVEGAME_MAX_SECTIONS) return REALMRUN_E_INVALID;
    size_t payload_base = SG_HEADER_BYTES + (size_t)count * SG_ENTRY_BYTES;
    if (payload_base > table_len) return REALMRUN_E_TRUNCATED;

    for (uint16_t i = 0; i < count; i++) {
        uint16_t type = r16(&r);
        uint32_t off = r32(&r);
        uint32_t len = r32(&r);
        if (type == 0 || type >= SG_SECTION_COUNT || sections[type].present ||
            off < payload_base)
            return REALMRUN_E_INVALID;
        if (off > file_len || len > file_len - off) return REALMRUN_E_TRUNCATED;
        sections[type] = (sg_sec){ off, len, buf + r.pos, 1 };
        r.pos += 32;
    }
    return sections[REALMRUN_SAVEGAME_SEC_GAME].present ? REALMRUN_OK : REALMRUN_E_INVALID;
}

static int digest_matches(const uint8_t *buf, size_t len, const uint8_t *digest)
{
    realmrun_sha256 have;
    realmrun_sha256_compute(buf, len, &have);
    return memcmp(have.bytes, digest, sizeof have.bytes) == 0;
}

static realmrun_err peek_meta(FILE *f, const char *path, realmrun_save_meta *out)
{
    if (fseek(f, 0, SEEK_END) != 0) return REALMRUN_E_IO;
    long file_len = ftell(f);
    if (file_len < 0 || fseek(f, 0, SEEK_SET) != 0) return REALMRUN_E_IO;
    if ((unsigned long)file_len > REALMRUN_SAVEGAME_MAX_BYTES)
        return REALMRUN_E_OVERRUN;
    uint8_t table[SG_MAX_TABLE_END];
    size_t table_len = fread(table, 1, sizeof table, f);
    if (ferror(f)) return REALMRUN_E_IO;
    sg_sec sections[SG_SECTION_COUNT] = {0};
    realmrun_err e = read_table(table, table_len, (size_t)file_len, sections);
    if (e != REALMRUN_OK) return e;

    int has_meta = sections[REALMRUN_SAVEGAME_SEC_META].present;
    sg_sec section = sections[has_meta ? REALMRUN_SAVEGAME_SEC_META : REALMRUN_SAVEGAME_SEC_GAME];
    uint8_t payload[SG_META_BYTES];
    size_t want = has_meta ? SG_META_BYTES : 16;
    if (section.len < want) return REALMRUN_E_TRUNCATED;
    if (has_meta && section.len != want) return REALMRUN_E_INVALID;
    if (fseek(f, (long)section.off, SEEK_SET) != 0) return REALMRUN_E_IO;
    if (fread(payload, 1, want, f) != want)
        return ferror(f) ? REALMRUN_E_IO : REALMRUN_E_TRUNCATED;
    if (has_meta) {
        if (!digest_matches(payload, want, section.digest)) return REALMRUN_E_INVALID;
        return realmrun_save_meta_decode(payload, want, out);
    }

    /* Legacy peeking only reads the fixed RRGS header. */
    if (memcmp(payload, "RRGS", 4) != 0) return REALMRUN_E_INVALID;
    struct stat st;
    if (stat(path, &st) != 0) return REALMRUN_E_IO;
    rd r = { payload, want, 8, 0 };
    realmrun_save_meta m = {0};
    m.turn = (int32_t)r32(&r);
    m.active_side = (int32_t)r32(&r);
    m.saved_unix = (int64_t)st.st_mtime;
    *out = m;
    return REALMRUN_OK;
}

realmrun_err realmrun_savegame_peek_meta(const char *path, realmrun_save_meta *out)
{
    if (!path || !out) return REALMRUN_E_INVALID;
    FILE *f = fopen(path, "rb");
    if (!f) return errno == ENOENT ? REALMRUN_E_NOT_FOUND : REALMRUN_E_IO;
    realmrun_save_meta meta;
    realmrun_err e = peek_meta(f, path, &meta);
    if (fclose(f) != 0 && e == REALMRUN_OK) e = REALMRUN_E_IO;
    if (e == REALMRUN_OK) *out = meta;
    return e;
}

/* Validate (but do NOT commit) a heroes/quests array section: the declared
 * record count must fit the caller's capacity and every field must be in
 * range, so the later commit cannot fail. */
static realmrun_err validate_heroes(const uint8_t *buf, sg_sec s,
                                    const realmrun_savegame_dst *dst,
                                    int superseded_by_hs)
{
    rd r = { buf + s.off, s.len, 0, 0 };
    uint16_t count = r16(&r);
    if (r.err) return REALMRUN_E_INVALID;
    if (count > REALMRUN_SAVEGAME_MAX_HEROES) return REALMRUN_E_INVALID;
    if (!superseded_by_hs && (!dst->heroes || (int)count > dst->hero_cap))
        return REALMRUN_E_OVERRUN;
    if (s.len != 2 + (size_t)count * SG_HERO_REC) return REALMRUN_E_INVALID;
    for (uint16_t i = 0; i < count; i++) {
        char nm[REALMRUN_HERO_NAME + 1];
        rstr(&r, nm, sizeof nm);
        int64_t xp = (int64_t)r64(&r);
        int32_t level = (int32_t)r32(&r);
        int32_t inv = (int32_t)r32(&r);
        if (xp < 0) return REALMRUN_E_INVALID;
        if (level < 1 || level > REALMRUN_HERO_MAX_LEVEL) return REALMRUN_E_INVALID;
        if (inv < 0 || inv > REALMRUN_ITEM_SLOTS) return REALMRUN_E_INVALID;
        for (int sidx = 0; sidx < REALMRUN_ITEM_SLOTS; sidx++) {
            char in[REALMRUN_ITEM_NAME + 1], id[REALMRUN_ITEM_ID + 1];
            rstr(&r, in, sizeof in);
            rstr(&r, id, sizeof id);
            (void)r16(&r);              /* value: any u16 */
            (void)r64(&r);              /* combat_bonus: any i64 */
            uint8_t occ = r8(&r);
            if (occ > 1) return REALMRUN_E_INVALID;
        }
    }
    return r.err ? REALMRUN_E_INVALID : REALMRUN_OK;
}

static realmrun_err validate_quests(const uint8_t *buf, sg_sec s,
                                    const realmrun_savegame_dst *dst)
{
    rd r = { buf + s.off, s.len, 0, 0 };
    uint16_t count = r16(&r);
    if (r.err) return REALMRUN_E_INVALID;
    if (count > REALMRUN_SAVEGAME_MAX_QUESTS) return REALMRUN_E_INVALID;
    if (!dst->quests || (int)count > dst->quest_cap) return REALMRUN_E_OVERRUN;
    if (s.len != 2 + (size_t)count * SG_QSIDE_REC) return REALMRUN_E_INVALID;
    for (uint16_t i = 0; i < count; i++) {
        (void)r32(&r);                 /* block_until */
        (void)r32(&r);                 /* last_take_turn */
        for (int sidx = 0; sidx < REALMRUN_QUEST_SLOTS; sidx++) {
            uint8_t active = r8(&r), type = r8(&r), diff = r8(&r);
            (void)r32(&r); (void)r32(&r); (void)r32(&r); /* hero/taken/progress */
            if (active > 1) return REALMRUN_E_INVALID;
            if (type > REALMRUN_QUEST_TYPE_OTHER) return REALMRUN_E_INVALID;
            if (diff > REALMRUN_QUEST_HARD) return REALMRUN_E_INVALID;
        }
    }
    return r.err ? REALMRUN_E_INVALID : REALMRUN_OK;
}

/* Commit a pre-validated heroes section into the caller's array. Infallible. */
static void commit_heroes(const uint8_t *buf, sg_sec s, const realmrun_savegame_dst *dst)
{
    rd r = { buf + s.off, s.len, 0, 0 };
    uint16_t count = r16(&r);
    for (uint16_t i = 0; i < count; i++) {
        realmrun_hero *h = &dst->heroes[i];
        realmrun_hero_init(h, NULL);
        rstr(&r, h->name, sizeof h->name);
        h->xp = (long)(int64_t)r64(&r);
        h->level = (int)(int32_t)r32(&r);
        int inv = (int)(int32_t)r32(&r);
        realmrun_inventory_init(&h->items);
        h->items.count = inv;
        for (int sidx = 0; sidx < REALMRUN_ITEM_SLOTS; sidx++) {
            realmrun_item *it = &h->items.slots[sidx];
            rstr(&r, it->name, sizeof it->name);
            rstr(&r, it->id, sizeof it->id);
            it->value = r16(&r);
            it->combat_bonus = (long)(int64_t)r64(&r);
            it->occupied = r8(&r) ? 1 : 0;
        }
    }
    if (dst->hero_count) *dst->hero_count = (int)count;
}

static void commit_quests(const uint8_t *buf, sg_sec s, const realmrun_savegame_dst *dst)
{
    rd r = { buf + s.off, s.len, 0, 0 };
    uint16_t count = r16(&r);
    for (uint16_t i = 0; i < count; i++) {
        realmrun_quest_side *qs = &dst->quests[i];
        realmrun_quest_side_init(qs);
        qs->block_until    = (int)(int32_t)r32(&r);
        qs->last_take_turn = (int)(int32_t)r32(&r);
        for (int sidx = 0; sidx < REALMRUN_QUEST_SLOTS; sidx++) {
            realmrun_quest *q = &qs->quests[sidx];
            q->active     = r8(&r) ? 1 : 0;
            q->type       = (realmrun_quest_type)r8(&r);
            q->difficulty = (realmrun_quest_difficulty)r8(&r);
            q->hero       = (int)(int32_t)r32(&r);
            q->taken_turn = (int)(int32_t)r32(&r);
            q->progress   = (int)(int32_t)r32(&r);
        }
    }
    if (dst->quest_count) *dst->quest_count = (int)count;
}

realmrun_err realmrun_savegame_load(const realmrun_savegame_dst *dst,
                                    const uint8_t *buf, size_t len)
{
    if (!dst || !dst->game || !dst->map || !dst->cfg || !buf) return REALMRUN_E_INVALID;
    if (len > REALMRUN_SAVEGAME_MAX_BYTES) return REALMRUN_E_OVERRUN;
    sg_sec sections[SG_SECTION_COUNT] = {0};
    realmrun_err table_err = read_table(buf, len, len, sections);
    if (table_err != REALMRUN_OK) return table_err;
    for (unsigned type = 1; type < SG_SECTION_COUNT; type++) {
        sg_sec section = sections[type];
        if (section.present && !digest_matches(buf + section.off, section.len, section.digest))
            return REALMRUN_E_INVALID;
    }

    sg_sec game = sections[REALMRUN_SAVEGAME_SEC_GAME];
    sg_sec codepatch = sections[REALMRUN_SAVEGAME_SEC_CODEPATCH];
    sg_sec campaign = sections[REALMRUN_SAVEGAME_SEC_CAMPAIGN];
    sg_sec heroes = sections[REALMRUN_SAVEGAME_SEC_HEROES];
    sg_sec quests = sections[REALMRUN_SAVEGAME_SEC_QUESTS];
    sg_sec diplomacy = sections[REALMRUN_SAVEGAME_SEC_DIPLOMACY];
    sg_sec seats = sections[REALMRUN_SAVEGAME_SEC_SEATS];
    sg_sec hero_state = sections[REALMRUN_SAVEGAME_SEC_HERO_STATE];
    sg_sec frontend = sections[REALMRUN_SAVEGAME_SEC_FRONTEND];
    sg_sec history = sections[REALMRUN_SAVEGAME_SEC_HISTORY];
    sg_sec meta = sections[REALMRUN_SAVEGAME_SEC_META];
    realmrun_save_meta meta_tmp;
    int meta_present = meta.present && dst->meta;
    if (meta_present) {
        realmrun_err e = realmrun_save_meta_decode(buf + meta.off, meta.len, &meta_tmp);
        if (e != REALMRUN_OK) return e;
    }

    const realmrun_her *her_recs = dst->her_records
                                       ? dst->her_records
                                       : (dst->cfg ? dst->cfg->her_records : NULL);
    size_t her_cnt = dst->her_records
                         ? dst->her_count
                         : (dst->cfg ? dst->cfg->her_count : 0);
    const realmrun_itm *itm_recs = dst->itm_records
                                       ? dst->itm_records
                                       : (dst->cfg ? dst->cfg->itm_records : NULL);
    size_t itm_cnt = dst->itm_records
                         ? dst->itm_count
                         : (dst->cfg ? dst->cfg->itm_count : 0);
    realmrun_hero *hs_dst = dst->hero_state ? dst->hero_state : dst->heroes;
    int hs_cap = dst->hero_state
                     ? dst->hero_state_cap
                     : (dst->hero_state_cap > 0 ? dst->hero_state_cap : dst->hero_cap);
    int hs_aliases_heroes = (hs_dst != NULL && hs_dst == dst->heroes);
    int hs_supersedes_heroes = hero_state.present &&
                               (hs_aliases_heroes || !dst->heroes);

    /* Validate the optional sections up front so their commits cannot fail. */
    if (codepatch.present) {
        if (codepatch.len != SG_CODEPATCH_BYTES) return REALMRUN_E_INVALID;
        const uint8_t *p = buf + codepatch.off;
        for (size_t k = 0; k < codepatch.len; k++)
            if (p[k] > 1) return REALMRUN_E_INVALID; /* every flag is 0/1 */
    }
    if (heroes.present) {
        realmrun_err e = validate_heroes(buf, heroes, dst, hs_supersedes_heroes);
        if (e != REALMRUN_OK) return e;
    }
    if (quests.present) {
        realmrun_err e = validate_quests(buf, quests, dst);
        if (e != REALMRUN_OK) return e;
    }
    if (hero_state.present) {
        int has_buf = (hs_dst != NULL);
        realmrun_err e = realmrun_heroes_validate(
            buf + hero_state.off, hero_state.len, her_recs, her_cnt,
            itm_recs, itm_cnt, has_buf, hs_cap);
        if (e != REALMRUN_OK) return e;
    }
    /* Decode the diplomacy blob into a LOCAL temporary now (no destination is
     * touched): realmrun_diplo_load is itself atomic, so a malformed section
     * fails the whole load here, before any commit, and the realmrun_diplo_state
     * is trivially copyable so the later commit is an infallible struct copy. */
    realmrun_diplo_state diplo_tmp;
    int diplo_present = 0;
    if (diplomacy.present && dst->diplomacy) {
        realmrun_err e = realmrun_diplo_load(&diplo_tmp, buf + diplomacy.off, diplomacy.len);
        if (e != REALMRUN_OK) return e;
        diplo_present = 1;
    }
    realmrun_seats seats_tmp;
    int seats_present = 0;
    if (seats.present) {
        realmrun_err e = realmrun_seats_load(buf + seats.off, seats.len, &seats_tmp);
        if (e != REALMRUN_OK) return e;
        if (dst->seats)
            seats_present = 1;
    }
    /* The frontend blob is opaque to the container: bound its size now so the
     * later memcpy commit cannot fail. A NULL destination is an opt-out (the
     * section is skipped), unlike the heroes/quests arrays. */
    if (frontend.present) {
        if (frontend.len > REALMRUN_SAVEGAME_MAX_FRONTEND) return REALMRUN_E_INVALID;
        if (dst->frontend && frontend.len > dst->frontend_cap)
            return REALMRUN_E_OVERRUN;
    }
    realmrun_history *history_tmp = NULL;
    int history_present = 0;
    if (history.present) {
        history_tmp = malloc(sizeof(*history_tmp));
        if (!history_tmp) return REALMRUN_E_NOMEM;
        realmrun_err e = realmrun_history_load(history_tmp, buf + history.off,
                                               history.len);
        if (e != REALMRUN_OK) {
            free(history_tmp);
            return e;
        }
        if (dst->history)
            history_present = 1;
    }

    /* ---- pass B: commit. Campaign first (rolled back on a later failure),
     * then the game (the only other fallible commit); everything after the
     * game commit is pre-validated and infallible. ---- */
    int camp_restored = 0;
    realmrun_campaign_progress camp_prev = {0, 0};
    realmrun_campaign_carry carry_prev;
    memset(&carry_prev, 0, sizeof(carry_prev));
    if (campaign.present && dst->campaign) {
        camp_prev = dst->campaign->progress; /* snapshot for rollback */
        carry_prev = dst->campaign->carry; /* P2-CAMPAIGN-CARRY-EXT: the RRCP
            * load restores progress AND carry - roll both back, or a failed
            * game_load would leave a next-episode carry on the old episode. */
        realmrun_err e = realmrun_campaign_game_progress_load(
            dst->campaign, buf + campaign.off, campaign.len);
        if (e != REALMRUN_OK) {
            free(history_tmp);
            return e; /* progress_load writes nothing on error */
        }
        camp_restored = 1;
    }

    realmrun_err e = realmrun_game_load(dst->game, buf + game.off, game.len,
                                        dst->map, dst->cfg);
    if (e != REALMRUN_OK) {
        if (camp_restored) {
            dst->campaign->progress = camp_prev; /* roll back */
            dst->campaign->carry = carry_prev;
        }
        free(history_tmp);
        return e;
    }
    /* The has_campaign flag is set only after the game commit succeeded, so a
     * failed load leaves it untouched (atomic load). */
    if (dst->has_campaign) *dst->has_campaign = camp_restored;

    if (codepatch.present && dst->codepatch) {
        const uint8_t *p = buf + codepatch.off;
        dst->codepatch->master = p[0] ? 1 : 0;
        for (int g = 0; g < REALMRUN_CODEPATCH_GROUP_COUNT; g++)
            dst->codepatch->group[g] = p[1 + g] ? 1 : 0;
        if (dst->has_codepatch) *dst->has_codepatch = 1;
    } else if (dst->has_codepatch) {
        *dst->has_codepatch = 0;
    }

    if (heroes.present && !hs_supersedes_heroes) commit_heroes(buf, heroes, dst);
    else if (dst->hero_count) *dst->hero_count = 0;

    if (quests.present) commit_quests(buf, quests, dst);
    else if (dst->quest_count) *dst->quest_count = 0;

    if (diplo_present) {
        *dst->diplomacy = diplo_tmp; /* pre-validated: infallible struct copy */
        if (dst->has_diplomacy) *dst->has_diplomacy = 1;
    } else if (dst->has_diplomacy) {
        *dst->has_diplomacy = 0;
    }

    if (seats_present) {
        *dst->seats = seats_tmp; /* pre-validated: infallible struct copy */
        if (dst->has_seats) *dst->has_seats = 1;
    } else if (dst->has_seats) {
        *dst->has_seats = 0;
    }

    if (hero_state.present) {
        int hs_cnt = 0;
        if (hs_dst) {
            (void)realmrun_heroes_load(buf + hero_state.off, hero_state.len,
                                       her_recs, her_cnt, itm_recs, itm_cnt,
                                       hs_dst, hs_cap, &hs_cnt);
        }
        if (dst->hero_state_count) *dst->hero_state_count = hs_cnt;
        if (hs_aliases_heroes && dst->hero_count) {
            *dst->hero_count = hs_cnt;
        }
        if (dst->has_hero_state) *dst->has_hero_state = 1;
    } else {
        if (dst->hero_state_count) *dst->hero_state_count = 0;
        if (dst->has_hero_state) *dst->has_hero_state = 0;
    }

    if (frontend.present && dst->frontend) {
        memcpy(dst->frontend, buf + frontend.off, frontend.len); /* pre-sized */
        if (dst->frontend_len) *dst->frontend_len = frontend.len;
        if (dst->has_frontend) *dst->has_frontend = 1;
    } else {
        /* Absent section or opt-out: report the absence on BOTH out-paramters
         * (a stale *frontend_len from a previous load must not survive). */
        if (dst->frontend_len) *dst->frontend_len = 0;
        if (dst->has_frontend) *dst->has_frontend = 0;
    }

    if (history_present) {
        *dst->history = *history_tmp;
        if (dst->has_history) *dst->has_history = 1;
    } else if (dst->has_history) {
        *dst->has_history = 0;
    }
    if (meta_present) *dst->meta = meta_tmp;
    if (dst->has_meta) *dst->has_meta = meta_present;
    free(history_tmp);

    return REALMRUN_OK;
}
