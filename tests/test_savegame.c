/* SPDX-License-Identifier: GPL-3.0-or-later */
/* T-M6-02a RRSV v1 own-format save container tests. A synthetic scenario
 * directory is built at test time per the S-M4-01d fixture recipe (MAP + CITY
 * production records + active SIDES slots) — no game bytes/names/numbers. The
 * hero/item/quest/codepatch/campaign section payloads are synthetic too. Covers
 * the full round-trip (save -> load into a fresh game -> byte-identical re-save
 * and identical continued simulation), every optional section, and the
 * corrupt/truncated/bad-version/oversize/digest-mismatch rejections (each with
 * its distinct error code). Determinism across arm64 is covered by the qemu CI. */
#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE
#include "test_util.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../src/core/savegame.h"
#include "../src/core/scenario.h"
#include "../src/core/diplomacy.h"

/* RRSV header is magic(4) + version u16(2) + section_count u16(2); the first
 * section-table entry's type field therefore begins at byte 8. */
#define SG_HEADER_BYTES 8

#define GW 8
#define GH 8
#define GSTRIDE 8
#define GMAP_FILE (REALMRUN_MAP_HEADER + GSTRIDE * GH * REALMRUN_MAP_CELL)

static void put_u16le(uint8_t *buf, size_t off, uint16_t v)
{
    buf[off + 0] = (uint8_t)(v & 0xFF);
    buf[off + 1] = (uint8_t)(v >> 8);
}

static void build_map(uint8_t *buf)
{
    memset(buf, 0, GMAP_FILE);
    put_u16le(buf, 0, GW);
    put_u16le(buf, 2, GH);
    put_u16le(buf, 4, GSTRIDE);
    put_u16le(buf, 6, 3);
    put_u16le(buf, 8, GSTRIDE * GH);
    put_u16le(buf, 10, REALMRUN_MAP_MINI_H);
    put_u16le(buf, 12, REALMRUN_MAP_MINI_W);
}

static void build_city_record(uint8_t *r, const char *name, uint16_t x, uint16_t y,
                              int side, uint8_t income, const char *const *tags, int ntags)
{
    memset(r, 0, REALMRUN_CITY_STRIDE);
    if (name) { size_t n = strlen(name); memcpy(r, name, n); }
    put_u16le(r, REALMRUN_CITY_X, x);
    put_u16le(r, REALMRUN_CITY_Y, y);
    r[REALMRUN_CITY_OFF_DEFENCE] = 100;
    r[REALMRUN_CITY_OFF_LEVEL]   = 2;
    r[REALMRUN_CITY_OFF_INCOME]  = income;
    r[REALMRUN_CITY_OFF_STYLE]   = 0;
    r[REALMRUN_CITY_OFF_OWNER]   = (uint8_t)side;
    size_t off = REALMRUN_CITY_OFF_PROD;
    for (int i = 0; i < ntags; i++) {
        size_t n = strlen(tags[i]);
        memcpy(r + off, tags[i], n);
        off += n + 1;
    }
}

static void write_file(const char *dir, const char *name, const uint8_t *data, size_t len)
{
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    FILE *f = fopen(path, "wb");
    if (!f) { fprintf(stderr, "fixture setup failed: %s\n", path); exit(2); }
    if (len) fwrite(data, 1, len, f);
    fclose(f);
}

static realmrun_scenario *open_fixture(char *dir_out)
{
    char tmpl[1024];
    const char *tmpdir = getenv("TMPDIR");
    if (!tmpdir || !*tmpdir) tmpdir = "/tmp";
    int n = snprintf(tmpl, sizeof tmpl, "%s/realmrun-savegame-XXXXXX", tmpdir);
    if (n < 0 || (size_t)n >= sizeof tmpl) {
        CHECK(0);
        return NULL;
    }
    char *dir = mkdtemp(tmpl);
    CHECK(dir != NULL);
    if (!dir) return NULL;
    strcpy(dir_out, dir);

    uint8_t mapbuf[GMAP_FILE];
    build_map(mapbuf);
    write_file(dir, "MAP.DAT", mapbuf, sizeof(mapbuf));

    const int N = 3;
    size_t clen = 2 + (size_t)N * REALMRUN_CITY_STRIDE;
    uint8_t *city = calloc(1, clen);
    put_u16le(city, 0, (uint16_t)N);
    const char *foot[] = {"foot"};
    const char *rider[] = {"rider"};
    build_city_record(city + 2 + 0 * REALMRUN_CITY_STRIDE, "Alpha", 1, 1, 1, 10, foot, 1);
    build_city_record(city + 2 + 1 * REALMRUN_CITY_STRIDE, "Bravo", 6, 6, 2, 20, rider, 1);
    build_city_record(city + 2 + 2 * REALMRUN_CITY_STRIDE, "Nez", 3, 3, REALMRUN_SIDE_NEUTRAL, 5, foot, 1);
    write_file(dir, "CITY.DAT", city, clen);
    free(city);

    uint8_t sides[REALMRUN_SIDES_SIZE];
    memset(sides, 0, sizeof(sides));
    sides[1 * REALMRUN_SIDES_RECORD] = 1;
    sides[2 * REALMRUN_SIDES_RECORD] = 1;
    write_file(dir, "SIDES.DAT", sides, sizeof(sides));

    realmrun_scenario *scn = NULL;
    CHECK(realmrun_scenario_open(&scn, dir) == REALMRUN_OK);
    return scn;
}

static void cleanup_fixture(const char *dir)
{
    const char *names[] = {"MAP.DAT", "CITY.DAT", "SIDES.DAT"};
    char path[1024 + sizeof("/SIDES.DAT")];
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        snprintf(path, sizeof(path), "%s/%s", dir, names[i]);
        unlink(path);
    }
    rmdir(dir);
}

static realmrun_game_config base_cfg(void)
{
    realmrun_game_config cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.seed = 42;
    cfg.start_treasury = 100;
    return cfg;
}

/* Advance a game through a fixed script so two runs / a reload are comparable. */
static void script(realmrun_game *g, int k)
{
    for (int i = 0; i < g->cities.count; i++) {
        realmrun_city *c = &g->cities.cities[i];
        if (c->side != REALMRUN_SIDE_NEUTRAL && c->prod_count > 0)
            realmrun_city_select(c, 0, g->lookup, g->lookup_user);
    }
    realmrun_game_begin_turn(g);
    for (int i = 0; i < k; i++)
        if (realmrun_game_advance(g) >= 0) break;
}

/* ---- synthetic optional-section payloads (NOT game data) ---- */

static void build_heroes(realmrun_hero *h) /* two heroes, one with items */
{
    realmrun_hero_init(&h[0], "Scout");
    h[0].xp = 120; h[0].level = 3;
    realmrun_item sword;
    memset(&sword, 0, sizeof sword);
    strcpy(sword.name, "Blade"); strcpy(sword.id, "itm001");
    sword.value = 42; sword.combat_bonus = 5; sword.occupied = 1;
    CHECK(realmrun_item_equip(&h[0].items, &sword, NULL) == REALMRUN_OK);

    realmrun_hero_init(&h[1], "Mage");
    h[1].xp = 0; h[1].level = 1;
}

static void build_quests(realmrun_quest_side *q) /* one side with an active quest */
{
    realmrun_quest_side_init(&q[0]);
    q[0].block_until = 4;
    q[0].last_take_turn = 2;
    q[0].quests[0].active = 1;
    q[0].quests[0].type = REALMRUN_QUEST_TYPE_GOLD;
    q[0].quests[0].difficulty = REALMRUN_QUEST_AVERAGE;
    q[0].quests[0].hero = 1;
    q[0].quests[0].taken_turn = 2;
    q[0].quests[0].progress = 1;

    realmrun_quest_side_init(&q[1]);
}

static uint8_t *save_blob(const realmrun_savegame *sv, size_t *out_len)
{
    size_t sz = realmrun_savegame_size(sv);
    CHECK(sz > 0);
    uint8_t *b = malloc(sz);
    CHECK(realmrun_savegame_save(sv, b, sz, out_len) == REALMRUN_OK);
    CHECK(*out_len == sz);
    return b;
}

static void check_meta(const realmrun_save_meta *got, const realmrun_save_meta *want)
{
    CHECK(got->turn == want->turn);
    CHECK(got->active_side == want->active_side);
    CHECK(got->saved_unix == want->saved_unix);
    CHECK(strcmp(got->scenario, want->scenario) == 0);
    CHECK(strcmp(got->empire, want->empire) == 0);
}

static void test_meta_codec(void)
{
    realmrun_save_meta meta = { 0x01020304, -1, INT64_C(0x0102030405060708), "Testland", "Blue" };
    memset(meta.scenario + 9, 'x', sizeof meta.scenario - 9);
    uint8_t *buf = NULL;
    size_t len = 0;
    CHECK(realmrun_save_meta_encode(&meta, &buf, &len) == REALMRUN_OK);
    CHECK(len == 152);
    if (!buf || len != 152) {
        free(buf);
        return;
    }
    const uint8_t header[] = {
        'R', 'R', 'M', 'T', 1, 0, 0, 0, 4, 3, 2, 1, 255, 255, 255, 255,
        8, 7, 6, 5, 4, 3, 2, 1
    };
    const char scenario[64] = "Testland";
    const char empire[64] = "Blue";
    CHECK(memcmp(buf, header, sizeof header) == 0);
    CHECK(memcmp(buf + 24, scenario, sizeof scenario) == 0);
    CHECK(memcmp(buf + 88, empire, sizeof empire) == 0);
    realmrun_save_meta got = {0};
    CHECK(realmrun_save_meta_decode(buf, len, &got) == REALMRUN_OK);
    check_meta(&got, &meta);
    CHECK(realmrun_save_meta_decode(buf, len - 1, &got) == REALMRUN_E_TRUNCATED);
    buf[4] = 2;
    CHECK(realmrun_save_meta_decode(buf, len, &got) == REALMRUN_E_UNSUPPORTED);
    check_meta(&got, &meta);
    free(buf);
}

static void test_meta_section(const realmrun_scenario *scn, const char *dir)
{
    realmrun_game *game = calloc(1, sizeof(*game));
    realmrun_game *loaded = calloc(1, sizeof(*loaded));
    realmrun_game_config cfg = base_cfg();
    CHECK(realmrun_game_init(game, scn, &cfg) == REALMRUN_OK);
    script(game, 4);
    realmrun_save_meta meta = { game->turn, game->current, INT64_C(4102444800),
                                "Testland", "Blue" };
    realmrun_savegame sv = { .game = game, .meta = &meta };
    size_t len = 0;
    uint8_t *buf = save_blob(&sv, &len);
    realmrun_savegame_dst dst = { .game = loaded, .map = realmrun_scenario_map(scn), .cfg = &cfg };
    CHECK(realmrun_savegame_load(&dst, buf, len) == REALMRUN_OK);
    CHECK(loaded->turn == game->turn && loaded->current == game->current);
    realmrun_game_free(loaded);

    realmrun_save_meta got = {0};
    int has_meta = 0;
    dst.meta = &got;
    dst.has_meta = &has_meta;
    CHECK(realmrun_savegame_load(&dst, buf, len) == REALMRUN_OK);
    CHECK(has_meta == 1);
    check_meta(&got, &meta);
    realmrun_game_free(loaded);

    const char *name = "metadata.rrsv";
    char path[2048];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    write_file(dir, name, buf, len);
    memset(&got, 0, sizeof got);
    CHECK(realmrun_savegame_peek_meta(path, &got) == REALMRUN_OK);
    check_meta(&got, &meta);
    buf[len - 1] ^= 1;
    write_file(dir, name, buf, len);
    CHECK(realmrun_savegame_peek_meta(path, &got) == REALMRUN_E_INVALID);
    free(buf);

    sv.meta = NULL;
    buf = save_blob(&sv, &len);
    CHECK(realmrun_savegame_load(&dst, buf, len) == REALMRUN_OK);
    CHECK(has_meta == 0);
    realmrun_game_free(loaded);
    write_file(dir, name, buf, len);
    struct stat st = {0};
    CHECK(stat(path, &st) == 0);
    realmrun_save_meta legacy = { .turn = game->turn, .active_side = game->current,
                                  .saved_unix = (int64_t)st.st_mtime };
    CHECK(realmrun_savegame_peek_meta(path, &got) == REALMRUN_OK);
    check_meta(&got, &legacy);

    unlink(path);
    free(buf);
    free(loaded);
    realmrun_game_free(game);
    free(game);
}

static void test_full_round_trip(const realmrun_scenario *scn)
{
    const realmrun_map *map = realmrun_scenario_map(scn);

    realmrun_game *g1 = calloc(1, sizeof(*g1));
    realmrun_game_config cfg = base_cfg();
    CHECK(realmrun_game_init(g1, scn, &cfg) == REALMRUN_OK);
    script(g1, 4);

    realmrun_codepatch cp;
    realmrun_codepatch_defaults(&cp);
    cp.master = 1;
    cp.group[REALMRUN_CODEPATCH_G_PRODUCTION_TIME] = 1; /* non-default, to prove it round-trips */

    realmrun_hero heroes[2];
    build_heroes(heroes);
    realmrun_quest_side quests[2];
    build_quests(quests);

    /* A hand-built campaign + progress (no DAT/VFS needed for the blob codec). */
    realmrun_campaign camp;
    memset(&camp, 0, sizeof camp);
    strcpy(camp.code, "DEMO");
    camp.episode_count = 3;
    realmrun_campaign_game cg;
    memset(&cg, 0, sizeof cg);
    cg.campaign = &camp;
    cg.progress.count = 3;
    cg.progress.current = 1;

    realmrun_savegame sv;
    memset(&sv, 0, sizeof sv);
    sv.game = g1;
    sv.codepatch = &cp;
    sv.campaign = &cg;
    sv.heroes = heroes; sv.hero_count = 2;
    sv.quests = quests; sv.quest_count = 2;

    size_t len1 = 0;
    uint8_t *b1 = save_blob(&sv, &len1);

    /* Load into fresh destinations. */
    realmrun_game *g2 = calloc(1, sizeof(*g2));
    realmrun_codepatch cp2;
    memset(&cp2, 0, sizeof cp2);
    realmrun_campaign_game cg2;
    memset(&cg2, 0, sizeof cg2);
    cg2.campaign = &camp; /* same identity for the RRCP check */
    realmrun_hero heroes2[4];
    realmrun_quest_side quests2[REALMRUN_SAVEGAME_MAX_QUESTS];
    int hc = -1, qc = -1, has_cp = -1, has_camp = -1;

    realmrun_savegame_dst dst;
    memset(&dst, 0, sizeof dst);
    dst.game = g2; dst.map = map; dst.cfg = &cfg;
    dst.codepatch = &cp2; dst.has_codepatch = &has_cp;
    dst.campaign = &cg2; dst.has_campaign = &has_camp;
    dst.heroes = heroes2; dst.hero_cap = 4; dst.hero_count = &hc;
    dst.quests = quests2; dst.quest_cap = REALMRUN_SAVEGAME_MAX_QUESTS; dst.quest_count = &qc;

    CHECK(realmrun_savegame_load(&dst, b1, len1) == REALMRUN_OK);

    /* Every optional section decoded. */
    CHECK(has_cp == 1 && has_camp == 1);
    CHECK(hc == 2 && qc == 2);
    CHECK(memcmp(&cp2, &cp, sizeof cp) == 0);
    CHECK(cg2.progress.count == 3 && cg2.progress.current == 1);
    CHECK(strcmp(heroes2[0].name, "Scout") == 0);
    CHECK(heroes2[0].xp == 120 && heroes2[0].level == 3);
    CHECK(heroes2[0].items.count == 1);
    CHECK(heroes2[0].items.slots[0].occupied && heroes2[0].items.slots[0].combat_bonus == 5);
    CHECK(strcmp(heroes2[0].items.slots[0].name, "Blade") == 0);
    CHECK(heroes2[1].level == 1 && heroes2[1].items.count == 0);
    CHECK(quests2[0].block_until == 4 && quests2[0].last_take_turn == 2);
    CHECK(quests2[0].quests[0].active && quests2[0].quests[0].type == REALMRUN_QUEST_TYPE_GOLD);
    CHECK(quests2[0].quests[0].difficulty == REALMRUN_QUEST_AVERAGE);

    /* Game state survived. */
    CHECK(g2->turn == g1->turn && g2->current == g1->current);
    CHECK(g2->sides[1].treasury == g1->sides[1].treasury);

    /* Re-save from the loaded objects must reproduce the same bytes. */
    realmrun_savegame sv2;
    memset(&sv2, 0, sizeof sv2);
    sv2.game = g2;
    sv2.codepatch = &cp2;
    sv2.campaign = &cg2;
    sv2.heroes = heroes2; sv2.hero_count = hc;
    sv2.quests = quests2; sv2.quest_count = qc;
    size_t len2 = 0;
    uint8_t *b2 = save_blob(&sv2, &len2);
    CHECK(len1 == len2 && memcmp(b1, b2, len1) == 0);

    /* Determinism after load: both advance identically (game-only re-save). */
    realmrun_game_advance(g1);
    realmrun_game_advance(g2);
    realmrun_savegame a = {0}, b = {0};
    a.game = g1; b.game = g2;
    size_t la = 0, lb = 0;
    uint8_t *ba = save_blob(&a, &la);
    uint8_t *bb = save_blob(&b, &lb);
    CHECK(la == lb && memcmp(ba, bb, la) == 0);

    free(ba); free(bb); free(b1); free(b2);
    realmrun_game_free(g1); free(g1);
    realmrun_game_free(g2); free(g2);
}

static void test_game_only(const realmrun_scenario *scn)
{
    const realmrun_map *map = realmrun_scenario_map(scn);
    realmrun_game *g1 = calloc(1, sizeof(*g1));
    realmrun_game_config cfg = base_cfg();
    CHECK(realmrun_game_init(g1, scn, &cfg) == REALMRUN_OK);
    script(g1, 3);

    realmrun_savegame sv = {0};
    sv.game = g1;
    size_t len = 0;
    uint8_t *b = save_blob(&sv, &len);

    realmrun_game *g2 = calloc(1, sizeof(*g2));
    int hc = -1, qc = -1, has_cp = -1, has_camp = -1;
    realmrun_savegame_dst dst = {0};
    dst.game = g2; dst.map = map; dst.cfg = &cfg;
    dst.has_codepatch = &has_cp; dst.has_campaign = &has_camp;
    dst.hero_count = &hc; dst.quest_count = &qc;
    CHECK(realmrun_savegame_load(&dst, b, len) == REALMRUN_OK);
    /* No optional sections present. */
    CHECK(has_cp == 0 && has_camp == 0 && hc == 0 && qc == 0);
    CHECK(g2->turn == g1->turn && g2->current == g1->current);

    free(b);
    realmrun_game_free(g1); free(g1);
    realmrun_game_free(g2); free(g2);
}

static void test_rejections(const realmrun_scenario *scn)
{
    const realmrun_map *map = realmrun_scenario_map(scn);
    realmrun_game *g1 = calloc(1, sizeof(*g1));
    realmrun_game_config cfg = base_cfg();
    CHECK(realmrun_game_init(g1, scn, &cfg) == REALMRUN_OK);
    script(g1, 2);

    realmrun_hero heroes[1];
    realmrun_hero_init(&heroes[0], "Solo");
    realmrun_savegame sv = {0};
    sv.game = g1;
    sv.heroes = heroes; sv.hero_count = 1;
    size_t len = 0;
    uint8_t *b = save_blob(&sv, &len);

    realmrun_game *g2 = calloc(1, sizeof(*g2));
    realmrun_hero heroes2[4];
    int hc = 0;
    realmrun_savegame_dst dst = {0};
    dst.game = g2; dst.map = map; dst.cfg = &cfg;
    dst.heroes = heroes2; dst.hero_cap = 4; dst.hero_count = &hc;

    /* Good blob loads. */
    CHECK(realmrun_savegame_load(&dst, b, len) == REALMRUN_OK);

    /* Bad magic -> INVALID. */
    uint8_t *bad = malloc(len);
    memcpy(bad, b, len); bad[0] = 'X';
    CHECK(realmrun_savegame_load(&dst, bad, len) == REALMRUN_E_INVALID);

    /* Newer version -> UNSUPPORTED. */
    memcpy(bad, b, len); bad[4] = REALMRUN_SAVEGAME_VERSION + 1;
    CHECK(realmrun_savegame_load(&dst, bad, len) == REALMRUN_E_UNSUPPORTED);

    /* Digest mismatch (flip a payload byte) -> INVALID (corrupt). */
    memcpy(bad, b, len); bad[len - 1] ^= 0xFF;
    CHECK(realmrun_savegame_load(&dst, bad, len) == REALMRUN_E_INVALID);

    /* Truncated -> TRUNCATED (last section runs past the shortened end). */
    CHECK(realmrun_savegame_load(&dst, b, len - 1) == REALMRUN_E_TRUNCATED);
    /* Shorter than the header -> TRUNCATED. */
    CHECK(realmrun_savegame_load(&dst, b, 4) == REALMRUN_E_TRUNCATED);

    /* Oversize declared length -> OVERRUN (checked before any read). */
    CHECK(realmrun_savegame_load(&dst, b, (size_t)REALMRUN_SAVEGAME_MAX_BYTES + 1)
          == REALMRUN_E_OVERRUN);

    /* Missing GAME: rewrite the first table entry's type (GAME->CODEPATCH). The
     * digest is over the payload, not the table entry, so it still matches. */
    memcpy(bad, b, len);
    put_u16le(bad, SG_HEADER_BYTES, REALMRUN_SAVEGAME_SEC_CODEPATCH);
    CHECK(realmrun_savegame_load(&dst, bad, len) == REALMRUN_E_INVALID);

    /* Hero section with no room -> OVERRUN. */
    realmrun_savegame_dst small = dst;
    small.hero_cap = 0;
    CHECK(realmrun_savegame_load(&small, b, len) == REALMRUN_E_OVERRUN);

    /* NULL args -> INVALID. */
    CHECK(realmrun_savegame_load(NULL, b, len) == REALMRUN_E_INVALID);
    realmrun_savegame_dst nogame = dst; nogame.game = NULL;
    CHECK(realmrun_savegame_load(&nogame, b, len) == REALMRUN_E_INVALID);

    free(bad); free(b);
    realmrun_game_free(g1); free(g1);
    realmrun_game_free(g2); free(g2);
}

/* ---- synthetic diplomacy state (NOT game data) ---- */

static void build_diplo(realmrun_diplo_state *st) /* 4 sides, varied per-pair state */
{
    realmrun_diplo_init(st, 4);
    realmrun_diplo_set_direction(st, REALMRUN_DIPLO_DIR_CORRECTED);
    realmrun_diplo_declare_war(st, 1, 2);
    realmrun_diplo_ally(st, 1, 3);
    realmrun_diplo_offer_alliance(st, 2, 3);
    realmrun_diplo_record_treachery(st, 2, 1);
    realmrun_diplo_record_bribe(st, 3, 1, 2000);
    realmrun_diplo_record_razing(st, 2, 3, 2);
    realmrun_diplo_set_bias(st, 0, 1, -7);
    realmrun_diplo_update_all(st, NULL, NULL); /* populate the cached ire */
}

/* A diplomacy load must be all-or-nothing: on any error every destination stays
 * exactly as the caller left it. This fills sentinels to prove it. */
static void check_dst_untouched(const realmrun_savegame_dst *dst,
                                const realmrun_game *g2_before)
{
    (void)g2_before;
    CHECK(*dst->hero_count == -1 && *dst->quest_count == -1);
    CHECK(*dst->has_codepatch == -1 && *dst->has_campaign == -1);
    CHECK(*dst->has_diplomacy == -1);
}

static void test_diplomacy_section(const realmrun_scenario *scn)
{
    const realmrun_map *map = realmrun_scenario_map(scn);

    realmrun_game *g1 = calloc(1, sizeof(*g1));
    realmrun_game_config cfg = base_cfg();
    CHECK(realmrun_game_init(g1, scn, &cfg) == REALMRUN_OK);
    script(g1, 3);

    realmrun_diplo_state diplo;
    build_diplo(&diplo);

    realmrun_savegame sv = {0};
    sv.game = g1;
    sv.diplomacy = &diplo;
    size_t len1 = 0;
    uint8_t *b1 = save_blob(&sv, &len1);

    /* --- round trip: dispositions equal per pair --- */
    realmrun_game *g2 = calloc(1, sizeof(*g2));
    realmrun_diplo_state diplo2;
    realmrun_diplo_init(&diplo2, 1); /* caller-initialised to something unrelated */
    int hc = -1, qc = -1, has_cp = -1, has_camp = -1, has_dip = -1;
    realmrun_savegame_dst dst = {0};
    dst.game = g2; dst.map = map; dst.cfg = &cfg;
    dst.has_codepatch = &has_cp; dst.has_campaign = &has_camp;
    dst.hero_count = &hc; dst.quest_count = &qc;
    dst.diplomacy = &diplo2; dst.has_diplomacy = &has_dip;
    CHECK(realmrun_savegame_load(&dst, b1, len1) == REALMRUN_OK);
    CHECK(has_dip == 1);
    CHECK(diplo2.side_count == diplo.side_count);
    CHECK(diplo2.direction == diplo.direction);
    for (int s = 0; s < diplo.side_count; s++)
        for (int m = 0; m < diplo.side_count; m++) {
            CHECK(realmrun_diplo_relation_of(&diplo2, s, m)
                  == realmrun_diplo_relation_of(&diplo, s, m));
            CHECK(realmrun_diplo_disposition(&diplo2, s, m)
                  == realmrun_diplo_disposition(&diplo, s, m));
        }

    /* Re-save from the loaded state reproduces the same bytes. */
    realmrun_savegame sv2 = {0};
    sv2.game = g2; sv2.diplomacy = &diplo2;
    size_t len2 = 0;
    uint8_t *b2 = save_blob(&sv2, &len2);
    CHECK(len1 == len2 && memcmp(b1, b2, len1) == 0);

    /* --- save without diplomacy -> section absent, dst left as initialised --- */
    realmrun_savegame svn = {0};
    svn.game = g1;
    size_t lenn = 0;
    uint8_t *bn = save_blob(&svn, &lenn);
    realmrun_diplo_state diplo3;
    build_diplo(&diplo3);                 /* pre-filled; must survive untouched */
    realmrun_diplo_state diplo3_copy = diplo3;
    realmrun_game *g3 = calloc(1, sizeof(*g3));
    int hd = -1;
    realmrun_savegame_dst dstn = {0};
    dstn.game = g3; dstn.map = map; dstn.cfg = &cfg;
    dstn.diplomacy = &diplo3; dstn.has_diplomacy = &hd;
    CHECK(realmrun_savegame_load(&dstn, bn, lenn) == REALMRUN_OK);
    CHECK(hd == 0); /* absence reported */
    CHECK(memcmp(&diplo3, &diplo3_copy, sizeof diplo3) == 0); /* untouched */
    realmrun_game_free(g3); free(g3);

    /* A no-diplomacy blob is byte-identical to an "old-format" save (the
     * section is optional, so no container-version bump) and loads with NULL
     * diplomacy destination too. */
    realmrun_game *g4 = calloc(1, sizeof(*g4));
    int hd4 = -1;
    realmrun_savegame_dst dst4 = {0};
    dst4.game = g4; dst4.map = map; dst4.cfg = &cfg;
    dst4.has_diplomacy = &hd4; /* diplomacy destination intentionally NULL */
    CHECK(realmrun_savegame_load(&dst4, bn, lenn) == REALMRUN_OK);
    CHECK(hd4 == 0);
    realmrun_game_free(g4); free(g4);
    free(bn);

    /* --- corrupted diplomacy section rejected, every dst unchanged --- */
    realmrun_game *gc = calloc(1, sizeof(*gc));
    realmrun_diplo_state diploc;
    realmrun_diplo_init(&diploc, 1);
    realmrun_diplo_state diploc_copy = diploc;
    int chc = -1, cqc = -1, chcp = -1, chcamp = -1, chdip = -1;
    realmrun_savegame_dst dstc = {0};
    dstc.game = gc; dstc.map = map; dstc.cfg = &cfg;
    dstc.has_codepatch = &chcp; dstc.has_campaign = &chcamp;
    dstc.hero_count = &chc; dstc.quest_count = &cqc;
    dstc.diplomacy = &diploc; dstc.has_diplomacy = &chdip;
    uint8_t *bad = malloc(len1);
    memcpy(bad, b1, len1);
    bad[len1 - 1] ^= 0xFF; /* flip a byte in the (last) diplomacy payload */
    CHECK(realmrun_savegame_load(&dstc, bad, len1) == REALMRUN_E_INVALID);
    check_dst_untouched(&dstc, gc);
    CHECK(memcmp(&diploc, &diploc_copy, sizeof diploc) == 0); /* diplomacy intact */
    free(bad);
    realmrun_game_free(gc); free(gc);

    /* --- truncation sweep over the diplomacy-bearing blob: never OK, no crash --- */
    for (size_t t = 0; t < len1; t++) {
        realmrun_game *gt = calloc(1, sizeof(*gt));
        realmrun_diplo_state dipt;
        realmrun_diplo_init(&dipt, 1);
        int th = -1, tq = -1, tcp = -1, tca = -1, td = -1;
        realmrun_savegame_dst dstt = {0};
        dstt.game = gt; dstt.map = map; dstt.cfg = &cfg;
        dstt.has_codepatch = &tcp; dstt.has_campaign = &tca;
        dstt.hero_count = &th; dstt.quest_count = &tq;
        dstt.diplomacy = &dipt; dstt.has_diplomacy = &td;
        realmrun_err e = realmrun_savegame_load(&dstt, b1, t);
        CHECK(e != REALMRUN_OK);
        realmrun_game_free(gt); free(gt);
    }

    free(b1); free(b2);
    realmrun_game_free(g1); free(g1);
    realmrun_game_free(g2); free(g2);
}

static void test_seats_section(const realmrun_scenario *scn)
{
    const realmrun_map *map = realmrun_scenario_map(scn);

    realmrun_game *g1 = calloc(1, sizeof(*g1));
    realmrun_game_config cfg = base_cfg();
    CHECK(realmrun_game_init(g1, scn, &cfg) == REALMRUN_OK);
    script(g1, 2);

    /* Save without seats (sv.seats == NULL) for baseline comparison */
    realmrun_savegame sv_no_seats = {0};
    sv_no_seats.game = g1;
    size_t len_no = 0;
    uint8_t *b_no = save_blob(&sv_no_seats, &len_no);

    /* Build a hotseat seats table with 2 human sides and a synthetic pad
     * (slot 0 neutral/unused, slots 1..2 human sides 1..2) */
    realmrun_seats seats1;
    realmrun_seats_init(&seats1, 3);
    realmrun_seats_set_hotseat(&seats1, 1);
    CHECK(realmrun_seats_set_side_meta(&seats1, 0, "Neutral", 0, 1) == REALMRUN_OK);
    CHECK(realmrun_seats_set_unused(&seats1, 0) == REALMRUN_OK);
    int rebound = -1;
    CHECK(realmrun_seats_pad_added(&seats1, 42, "PAD-GUID-1", "PAD-SN-1", &rebound) == REALMRUN_OK);
    CHECK(realmrun_seats_assign_human(&seats1, 1, "HeroOne", 2, 42) == REALMRUN_OK);
    CHECK(realmrun_seats_assign_human(&seats1, 2, "HeroTwo", 3, REALMRUN_INSTANCE_KMT) == REALMRUN_OK);
    CHECK(realmrun_seats_set_capital(&seats1, 1, 1, 1) == REALMRUN_OK);
    CHECK(realmrun_seats_set_capital(&seats1, 2, 6, 6) == REALMRUN_OK);
    CHECK(realmrun_seats_start_game(&seats1) == REALMRUN_OK);
    CHECK(seats1.active == 1);
    CHECK(seats1.ai_turns_advanced == 0);

    realmrun_savegame sv_with_seats = {0};
    sv_with_seats.game = g1;
    sv_with_seats.seats = &seats1;
    size_t len_with = 0;
    uint8_t *b_with = save_blob(&sv_with_seats, &len_with);
    CHECK(len_with > len_no);

    /* Load save with seats into dst */
    realmrun_game *g2 = calloc(1, sizeof(*g2));
    realmrun_seats seats2;
    realmrun_seats_init(&seats2, 1);
    int has_seats = -1;
    realmrun_savegame_dst dst = {0};
    dst.game = g2; dst.map = map; dst.cfg = &cfg;
    dst.seats = &seats2; dst.has_seats = &has_seats;
    CHECK(realmrun_savegame_load(&dst, b_with, len_with) == REALMRUN_OK);
    CHECK(has_seats == 1);
    CHECK(seats2.side_count == 3);
    CHECK(seats2.hotseat_mode == 1);
    CHECK(seats2.sides[1].type == REALMRUN_SIDE_HUMAN);
    CHECK(seats2.sides[1].player == 1);
    CHECK(strcmp(seats2.sides[1].player_name, "HeroOne") == 0);
    CHECK(seats2.sides[2].type == REALMRUN_SIDE_HUMAN);
    CHECK(seats2.sides[2].player == 2);
    CHECK(strcmp(seats2.sides[2].player_name, "HeroTwo") == 0);
    /* Device IDs are never stored in savegames */
    CHECK(realmrun_seats_pad_count(&seats2) == 0);
    CHECK(seats2.sides[1].guid[0] == '\0');
    CHECK(seats2.sides[1].dev_kind == REALMRUN_DEV_KMT);

    /* Re-saving from loaded seats produces identical bytes */
    realmrun_savegame sv_resave = {0};
    sv_resave.game = g2;
    sv_resave.seats = &seats2;
    size_t len_re = 0;
    uint8_t *b_re = save_blob(&sv_resave, &len_re);
    CHECK(len_with == len_re && memcmp(b_with, b_re, len_with) == 0);

    /* Old save compatibility: loading b_no (no SEATS section) succeeds with
     * has_seats == 0 and leaves dst.seats untouched. */
    realmrun_seats seats_untouched = seats2;
    realmrun_game *g3 = calloc(1, sizeof(*g3));
    int has_seats_old = -1;
    realmrun_savegame_dst dst_old = {0};
    dst_old.game = g3; dst_old.map = map; dst_old.cfg = &cfg;
    dst_old.seats = &seats_untouched; dst_old.has_seats = &has_seats_old;
    CHECK(realmrun_savegame_load(&dst_old, b_no, len_no) == REALMRUN_OK);
    CHECK(has_seats_old == 0);
    CHECK(memcmp(&seats_untouched, &seats2, sizeof(seats2)) == 0);

    /* Corrupt SEATS section is rejected atomically without touching dst.seats */
    uint8_t *bad = malloc(len_with);
    memcpy(bad, b_with, len_with);
    bad[len_with - 1] ^= 0xFF;
    realmrun_game *g4 = calloc(1, sizeof(*g4));
    int has_seats_bad = -1;
    realmrun_savegame_dst dst_bad = {0};
    dst_bad.game = g4; dst_bad.map = map; dst_bad.cfg = &cfg;
    dst_bad.seats = &seats_untouched; dst_bad.has_seats = &has_seats_bad;
    CHECK(realmrun_savegame_load(&dst_bad, bad, len_with) == REALMRUN_E_INVALID);
    CHECK(has_seats_bad == -1);
    CHECK(memcmp(&seats_untouched, &seats2, sizeof(seats2)) == 0);

    free(bad);
    free(b_no); free(b_with); free(b_re);
    realmrun_game_free(g1); free(g1);
    realmrun_game_free(g2); free(g2);
    realmrun_game_free(g3); free(g3);
    realmrun_game_free(g4); free(g4);
}

/* ---- synthetic .HER / .ITM builders for SEC_HERO_STATE tests ---- */

static void sg_write_nul_slot(uint8_t *dst, size_t slot_len, const char *s)
{
    memset(dst, 0, slot_len);
    size_t n = s ? strlen(s) : 0;
    if (n >= slot_len) n = slot_len - 1;
    if (n > 0) memcpy(dst, s, n);
}

static void sg_pack_effect_slot(uint8_t out[REALMRUN_EFFECT_SLOT_SIZE],
                                uint16_t code, uint16_t p1, uint16_t p2,
                                const char *ref)
{
    memset(out, 0, REALMRUN_EFFECT_SLOT_SIZE);
    put_u16le(out, 0x00, code);
    put_u16le(out, 0x02, p1);
    put_u16le(out, 0x04, p2);
    if (ref) {
        size_t n = strlen(ref);
        if (n > REALMRUN_EFFECT_REF_LEN) n = REALMRUN_EFFECT_REF_LEN;
        memcpy(out + 0x06, ref, n);
    }
}

static void sg_make_her(uint8_t buf[REALMRUN_HER_SIZE],
                        const char *cname, const char *id, uint16_t start_ap)
{
    memset(buf, 0, REALMRUN_HER_SIZE);
    sg_write_nul_slot(buf + 0x00, 32, cname);
    sg_write_nul_slot(buf + 0x20, 32, cname);
    sg_write_nul_slot(buf + 0x40, 128, "Synthetic class.");
    sg_write_nul_slot(buf + 0xc0, 9, id);
    sg_write_nul_slot(buf + 0xc9, 9, id);
    sg_write_nul_slot(buf + 0xd2, 9, id);
    buf[0x9a] = 4; /* strength */
    buf[0x9b] = 12; /* move */
    buf[0x9c] = 2; /* hits */

    for (int i = 0; i < REALMRUN_HERO_LEVELS; i++) {
        char m[16], f[16];
        snprintf(m, sizeof(m), "TitleM%d", i + 1);
        snprintf(f, sizeof(f), "TitleF%d", i + 1);
        sg_write_nul_slot(buf + REALMRUN_HER_MALE_TITLES_OFF + (size_t)i * 32u, 32, m);
        sg_write_nul_slot(buf + REALMRUN_HER_FEMALE_TITLES_OFF + (size_t)i * 32u, 32, f);
    }
    put_u16le(buf, REALMRUN_HER_STARTING_AP_OFF, start_ap);

    static const uint16_t k_xp[REALMRUN_HERO_LEVELS] = {
        15, 35, 65, 105, 155, 215, 285, 365, 0, 0
    };
    static const uint16_t k_ap[REALMRUN_HERO_LEVELS] = {
        1, 2, 2, 3, 3, 4, 4, 5, 6, 0
    };
    static const uint16_t k_cost[REALMRUN_HERO_LEVELS] = {
        1, 1, 2, 2, 2, 3, 1, 3, 3, 4
    };
    for (int i = 0; i < REALMRUN_HERO_LEVELS; i++) {
        put_u16le(buf, REALMRUN_HER_XP_THRESH_OFF + (size_t)i * 2u, k_xp[i]);
        put_u16le(buf, REALMRUN_HER_AP_GRANTS_OFF + (size_t)i * 2u, k_ap[i]);
        put_u16le(buf, REALMRUN_HER_AP_COSTS_OFF + (size_t)i * 2u, k_cost[i]);
    }
    sg_pack_effect_slot(buf + REALMRUN_HER_SKILLS_OFF + 0u * 16u,
                        REALMRUN_EFFECT_LEADERSHIP, 1, 0, "");
    sg_pack_effect_slot(buf + REALMRUN_HER_SKILLS_OFF + 1u * 16u,
                        REALMRUN_EFFECT_PERSONAL_MOVE, 4, 0, "");
    sg_pack_effect_slot(buf + REALMRUN_HER_SKILLS_OFF + 2u * 16u,
                        REALMRUN_EFFECT_LEARN_SPELL, 0, 0, "spl_tst1");
    sg_pack_effect_slot(buf + REALMRUN_HER_SKILLS_OFF + 3u * 16u,
                        REALMRUN_EFFECT_PERSONAL_STR, 2, 0, "");
    sg_pack_effect_slot(buf + REALMRUN_HER_SKILLS_OFF + 4u * 16u,
                        REALMRUN_EFFECT_ENGINEERING, 2, 0, "");
    sg_pack_effect_slot(buf + REALMRUN_HER_SKILLS_OFF + 5u * 16u,
                        REALMRUN_EFFECT_LEARN_SPELL, 0, 0, "SPL_SUM1");
    sg_pack_effect_slot(buf + REALMRUN_HER_SKILLS_OFF + 6u * 16u,
                        REALMRUN_EFFECT_NONE, 0, 0, "");
    sg_pack_effect_slot(buf + REALMRUN_HER_SKILLS_OFF + 7u * 16u,
                        REALMRUN_EFFECT_PERSONAL_HITS, 1, 0, "");
    sg_pack_effect_slot(buf + REALMRUN_HER_SKILLS_OFF + 8u * 16u,
                        REALMRUN_EFFECT_GROUP_WALLS, 1, 0, "");
    sg_pack_effect_slot(buf + REALMRUN_HER_SKILLS_OFF + 9u * 16u,
                        REALMRUN_EFFECT_LEARN_SPELL, 0, 0, "spl_top9");
}

static void sg_make_itm(uint8_t buf[REALMRUN_ITM_SIZE_MIN],
                        const char *name, const char *id, uint16_t val,
                        uint16_t e0, uint16_t p0, uint16_t e1, uint16_t p1)
{
    memset(buf, 0, REALMRUN_ITM_SIZE_MIN);
    sg_write_nul_slot(buf + 0x00, 32, name);
    sg_write_nul_slot(buf + 0x20, 128, "Synthetic item.");
    sg_write_nul_slot(buf + 0xa0, 16, id);
    put_u16le(buf, 0xb4, val);
    sg_pack_effect_slot(buf + REALMRUN_ITM_EFFECTS_OFF, e0, p0, 0, "");
    sg_pack_effect_slot(buf + REALMRUN_ITM_EFFECTS_OFF + REALMRUN_EFFECT_SLOT_SIZE,
                        e1, p1, 0, "");
}

/* Check that a failed load left every destination completely untouched. */
static void assert_bad_hero_state_rejected(const realmrun_savegame *sv_bad,
                                           const realmrun_map *map,
                                           const realmrun_game_config *cfg,
                                           const realmrun_her *her_cat, size_t her_cnt,
                                           const realmrun_itm *itm_cat, size_t itm_cnt,
                                           realmrun_err expected_err)
{
    size_t blen = 0;
    uint8_t *b = save_blob(sv_bad, &blen);
    realmrun_game *g_dst = calloc(1, sizeof(*g_dst));
    realmrun_hero hs_dst[3];
    for (int i = 0; i < 3; i++) {
        realmrun_hero_init(&hs_dst[i], "Sentinel");
        hs_dst[i].xp = 777;
    }
    realmrun_hero hs_snap[3];
    memcpy(hs_snap, hs_dst, sizeof(hs_dst));
    int hsc = -1, hhs = -1, hc = -1, qc = -1, hcp = -1, hca = -1, hdp = -1, hst = -1;
    realmrun_savegame_dst dst = {0};
    dst.game = g_dst; dst.map = map; dst.cfg = cfg;
    dst.has_codepatch = &hcp; dst.has_campaign = &hca;
    dst.hero_count = &hc; dst.quest_count = &qc;
    dst.has_diplomacy = &hdp; dst.has_seats = &hst;
    dst.hero_state = hs_dst; dst.hero_state_cap = 3;
    dst.hero_state_count = &hsc; dst.has_hero_state = &hhs;
    dst.her_records = her_cat; dst.her_count = her_cnt;
    dst.itm_records = itm_cat; dst.itm_count = itm_cnt;

    CHECK(realmrun_savegame_load(&dst, b, blen) == expected_err);
    CHECK(hsc == -1 && hhs == -1 && hc == -1 && qc == -1);
    CHECK(hcp == -1 && hca == -1 && hdp == -1 && hst == -1);
    CHECK(g_dst->turn == 0 && g_dst->fog.bits == NULL);
    CHECK(memcmp(hs_dst, hs_snap, sizeof(hs_dst)) == 0);

    free(b);
    realmrun_game_free(g_dst); free(g_dst);
}

static void test_hero_state_section(const realmrun_scenario *scn)
{
    const realmrun_map *map = realmrun_scenario_map(scn);

    uint8_t her_b0[REALMRUN_HER_SIZE], her_b1[REALMRUN_HER_SIZE];
    sg_make_her(her_b0, "Paladin", "synpal", 4);
    sg_make_her(her_b1, "Archmage", "synmag", 5);
    realmrun_her her_cat[2];
    CHECK(realmrun_her_read(her_b0, sizeof(her_b0), &her_cat[0]) == REALMRUN_OK);
    CHECK(realmrun_her_read(her_b1, sizeof(her_b1), &her_cat[1]) == REALMRUN_OK);

    uint8_t itm_b0[REALMRUN_ITM_SIZE_MIN], itm_b1[REALMRUN_ITM_SIZE_MIN];
    sg_make_itm(itm_b0, "Runeblade", "itm_rune", 500,
                REALMRUN_EFFECT_PERSONAL_STR, 3, REALMRUN_EFFECT_GROUP_MOVE, 2);
    sg_make_itm(itm_b1, "SkyCloak", "itm_sky", 350,
                REALMRUN_EFFECT_PERSONAL_FLIGHT, 0, REALMRUN_EFFECT_NONE, 0);
    realmrun_itm itm_cat[2];
    CHECK(realmrun_itm_read(itm_b0, sizeof(itm_b0), &itm_cat[0]) == REALMRUN_OK);
    CHECK(realmrun_itm_read(itm_b1, sizeof(itm_b1), &itm_cat[1]) == REALMRUN_OK);

    realmrun_game *g1 = calloc(1, sizeof(*g1));
    realmrun_game_config cfg = base_cfg();
    cfg.her_records = her_cat; cfg.her_count = 2;
    cfg.itm_records = itm_cat; cfg.itm_count = 2;
    CHECK(realmrun_game_init(g1, scn, &cfg) == REALMRUN_OK);
    script(g1, 2);

    /* Save without hero_state section (old save baseline). */
    realmrun_savegame sv_old = {0};
    sv_old.game = g1;
    size_t len_old = 0;
    uint8_t *b_old = save_blob(&sv_old, &len_old);

    /* Build 3 heroes:
     * - h[0]: class-bound by index 0 ("synpal"), reaches L4 (xp=65, ap=9),
     *   learns tiers 1..3 (spending 4 AP -> ap=5, learns spell "spl_tst1"),
     *   drops XP to 20 (level=2, ap_granted_level=4 preserved!), equips
     *   catalog-indexed item 0 ("itm_rune") and stem-bound item 1 ("itm_sky").
     * - h[1]: class-bound by stem only (her_index == -1, "synmag"), reaches
     *   L6 (xp=160 -> grants L2..L6 = 1+2+2+3+3 = 11 + start 5 = 16 AP),
     *   learns tiers 1..6 (spending 1+1+2+2+2+3 = 11 AP -> ap=5, learns
     *   spells "spl_tst1" and "SPL_SUM1").
     * - h[2]: classless hero (has_class == 0, level=3 at xp=25) with a custom
     *   inline item. */
    realmrun_hero h1[3];
    realmrun_hero_init(&h1[0], "Sir Valen");
    CHECK(realmrun_hero_bind_her_index(&h1[0], her_cat, 2, 0) == REALMRUN_OK);
    CHECK(realmrun_hero_gain_xp(&h1[0], 65) == 3);
    CHECK(realmrun_hero_learn_skill(&h1[0], 1) == REALMRUN_OK);
    CHECK(realmrun_hero_learn_skill(&h1[0], 2) == REALMRUN_OK);
    CHECK(realmrun_hero_learn_skill(&h1[0], 3) == REALMRUN_OK);
    CHECK(realmrun_hero_gain_xp(&h1[0], -45) == 0); /* xp=20 -> L2, ap_granted_level=4 */
    realmrun_item it0, it1;
    memset(&it0, 0, sizeof(it0));
    it0.combat_bonus = 4;
    CHECK(realmrun_item_bind_itm(&it0, &itm_cat[0], 0) == REALMRUN_OK);
    CHECK(realmrun_item_from_itm(&itm_cat[1], &it1) == REALMRUN_OK);
    it1.combat_bonus = 2;
    CHECK(realmrun_item_equip(&h1[0].items, &it0, NULL) == REALMRUN_OK);
    CHECK(realmrun_item_equip(&h1[0].items, &it1, NULL) == REALMRUN_OK);

    CHECK(realmrun_hero_from_her(&her_cat[1], &h1[1]) == REALMRUN_OK);
    CHECK(realmrun_hero_gain_xp(&h1[1], 160) == 5);
    for (int t = 1; t <= 6; t++) {
        CHECK(realmrun_hero_learn_skill(&h1[1], t) == REALMRUN_OK);
    }

    realmrun_hero_init(&h1[2], "Freebooter");
    CHECK(realmrun_hero_gain_xp(&h1[2], 25) == 2); /* L3 on synthetic ladder */
    realmrun_item custom_it;
    memset(&custom_it, 0, sizeof(custom_it));
    strcpy(custom_it.name, "Dagger");
    strcpy(custom_it.id, "dag01");
    custom_it.value = 15;
    custom_it.combat_bonus = 1;
    custom_it.occupied = 1;
    CHECK(realmrun_item_equip(&h1[2].items, &custom_it, NULL) == REALMRUN_OK);

    /* 1. Round-trip with SEC_HERO_STATE (RRHR v1) */
    realmrun_savegame sv_with = {0};
    sv_with.game = g1;
    sv_with.hero_state = h1;
    sv_with.hero_state_count = 3;
    size_t len_with = 0;
    uint8_t *b_with = save_blob(&sv_with, &len_with);
    CHECK(len_with > len_old);

    realmrun_game *g2 = calloc(1, sizeof(*g2));
    realmrun_hero h2[4];
    memset(h2, 0, sizeof(h2));
    int hsc = -1, has_hs = -1;
    realmrun_savegame_dst dst = {0};
    dst.game = g2; dst.map = map; dst.cfg = &cfg;
    dst.hero_state = h2; dst.hero_state_cap = 4;
    dst.hero_state_count = &hsc; dst.has_hero_state = &has_hs;
    CHECK(realmrun_savegame_load(&dst, b_with, len_with) == REALMRUN_OK);
    CHECK(has_hs == 1 && hsc == 3);

    /* Verify h2[0]: class rebound, titles restored, XP/level, AP, ap_granted_level,
     * learned skills, spellbook, and items with EffectSlots! */
    CHECK(strcmp(h2[0].name, "Sir Valen") == 0);
    CHECK(h2[0].has_class == 1 && h2[0].her_index == 0);
    CHECK(strcmp(h2[0].her_id, "synpal") == 0);
    CHECK(strcmp(realmrun_hero_title_for_level(&h2[0], 2, 0), "TitleM2") == 0);
    CHECK(h2[0].xp == 20 && h2[0].level == 2);
    CHECK(h2[0].ap == 5 && h2[0].ap_granted_level == 4);
    CHECK(h2[0].learned_skill_count == 3);
    CHECK(realmrun_hero_skill_learned(&h2[0], 1) == 1);
    CHECK(realmrun_hero_skill_learned(&h2[0], 2) == 1);
    CHECK(realmrun_hero_skill_learned(&h2[0], 3) == 1);
    CHECK(realmrun_hero_skill_learned(&h2[0], 4) == 0);
    CHECK(h2[0].spell_count == 1 && realmrun_hero_knows_spell(&h2[0], "spl_tst1") == 1);
    CHECK(h2[0].items.count == 2);
    CHECK(h2[0].items.slots[0].occupied == 1 && h2[0].items.slots[0].has_itm == 1);
    CHECK(h2[0].items.slots[0].itm_index == 0 && h2[0].items.slots[0].combat_bonus == 4);
    CHECK(h2[0].items.slots[0].effect_count == 2);
    CHECK(h2[0].items.slots[0].effects[0].effect_code == REALMRUN_EFFECT_PERSONAL_STR);
    CHECK(h2[0].items.slots[0].effects[0].param1 == 3);
    CHECK(h2[0].items.slots[1].occupied == 1 && h2[0].items.slots[1].has_itm == 1);
    CHECK(h2[0].items.slots[1].itm_index == -1 && h2[0].items.slots[1].combat_bonus == 2);
    CHECK(h2[0].items.slots[1].effect_count == 1);
    CHECK(h2[0].items.slots[1].effects[0].effect_code == REALMRUN_EFFECT_PERSONAL_FLIGHT);

    /* Verify h2[1]: stem-bound ("synmag", her_index == -1), 6 learned skills, 2 spells */
    CHECK(strcmp(h2[1].name, "Archmage") == 0);
    CHECK(h2[1].has_class == 1 && h2[1].her_index == -1);
    CHECK(strcmp(h2[1].her_id, "synmag") == 0);
    CHECK(h2[1].xp == 160 && h2[1].level == 6);
    CHECK(h2[1].ap == 5 && h2[1].ap_granted_level == 6);
    CHECK(h2[1].learned_skill_count == 6 && h2[1].spell_count == 2);
    CHECK(realmrun_hero_knows_spell(&h2[1], "spl_tst1") == 1);
    CHECK(realmrun_hero_knows_spell(&h2[1], "SPL_SUM1") == 1);

    /* Verify h2[2]: classless hero with custom inline item */
    CHECK(strcmp(h2[2].name, "Freebooter") == 0);
    CHECK(h2[2].has_class == 0 && h2[2].her_index == -1 && h2[2].her_id[0] == '\0');
    CHECK(h2[2].xp == 25 && h2[2].level == 3 && h2[2].ap == 0);
    CHECK(h2[2].items.count == 1 && h2[2].items.slots[0].combat_bonus == 1);

    /* Re-saving from loaded hero_state reproduces identical bytes */
    realmrun_savegame sv_re = {0};
    sv_re.game = g2;
    sv_re.hero_state = h2;
    sv_re.hero_state_count = hsc;
    size_t len_re = 0;
    uint8_t *b_re = save_blob(&sv_re, &len_re);
    CHECK(len_with == len_re && memcmp(b_with, b_re, len_with) == 0);

    /* 2. Old save without SEC_HERO_STATE loads unchanged (has_hero_state == 0,
     * dst.hero_state untouched) */
    realmrun_hero h_untouched[3];
    memcpy(h_untouched, h2, sizeof(h_untouched));
    realmrun_game *g3 = calloc(1, sizeof(*g3));
    int hsc_old = -1, has_hs_old = -1;
    realmrun_savegame_dst dst_old = {0};
    dst_old.game = g3; dst_old.map = map; dst_old.cfg = &cfg;
    dst_old.hero_state = h_untouched; dst_old.hero_state_cap = 3;
    dst_old.hero_state_count = &hsc_old; dst_old.has_hero_state = &has_hs_old;
    CHECK(realmrun_savegame_load(&dst_old, b_old, len_old) == REALMRUN_OK);
    CHECK(has_hs_old == 0 && hsc_old == 0);
    CHECK(memcmp(h_untouched, h2, sizeof(h_untouched)) == 0);

    /* 3. Corrupt and truncated SEC_HERO_STATE rejected atomically */
    uint8_t *bad = malloc(len_with);
    memcpy(bad, b_with, len_with);
    bad[len_with - 1] ^= 0xFF; /* flip byte in SEC_HERO_STATE payload */
    realmrun_game *g4 = calloc(1, sizeof(*g4));
    int hsc_bad = -1, has_hs_bad = -1;
    realmrun_savegame_dst dst_bad = {0};
    dst_bad.game = g4; dst_bad.map = map; dst_bad.cfg = &cfg;
    dst_bad.hero_state = h_untouched; dst_bad.hero_state_cap = 3;
    dst_bad.hero_state_count = &hsc_bad; dst_bad.has_hero_state = &has_hs_bad;
    CHECK(realmrun_savegame_load(&dst_bad, bad, len_with) == REALMRUN_E_INVALID);
    CHECK(has_hs_bad == -1 && hsc_bad == -1);
    CHECK(memcmp(h_untouched, h2, sizeof(h_untouched)) == 0);
    free(bad);

    /* Full truncation sweep across b_with: every truncated length rejected atomically */
    for (size_t t = 0; t < len_with; t++) {
        realmrun_game *gt = calloc(1, sizeof(*gt));
        int thsc = -1, thhs = -1;
        realmrun_savegame_dst dstt = {0};
        dstt.game = gt; dstt.map = map; dstt.cfg = &cfg;
        dstt.hero_state = h_untouched; dstt.hero_state_cap = 3;
        dstt.hero_state_count = &thsc; dstt.has_hero_state = &thhs;
        CHECK(realmrun_savegame_load(&dstt, b_with, t) != REALMRUN_OK);
        CHECK(thsc == -1 && thhs == -1);
        CHECK(memcmp(h_untouched, h2, sizeof(h_untouched)) == 0);
        realmrun_game_free(gt); free(gt);
    }

    /* Insufficient caller hero_state_cap rejected with REALMRUN_E_OVERRUN */
    realmrun_game *g_cap = calloc(1, sizeof(*g_cap));
    int cap_hsc = -1, cap_hhs = -1;
    realmrun_savegame_dst dst_cap = {0};
    dst_cap.game = g_cap; dst_cap.map = map; dst_cap.cfg = &cfg;
    dst_cap.hero_state = h_untouched; dst_cap.hero_state_cap = 2; /* < 3 */
    dst_cap.hero_state_count = &cap_hsc; dst_cap.has_hero_state = &cap_hhs;
    CHECK(realmrun_savegame_load(&dst_cap, b_with, len_with) == REALMRUN_E_OVERRUN);
    CHECK(cap_hsc == -1 && cap_hhs == -1);
    CHECK(memcmp(h_untouched, h2, sizeof(h_untouched)) == 0);
    realmrun_game_free(g_cap); free(g_cap);

    /* 4. Out-of-range indices rejected atomically */
    realmrun_hero h_mut[3];
    realmrun_savegame sv_mut = {0};
    sv_mut.game = g1;
    sv_mut.hero_state = h_mut;
    sv_mut.hero_state_count = 3;

    /* 4a: her_index < -1 */
    memcpy(h_mut, h1, sizeof(h1));
    h_mut[0].her_index = -2;
    assert_bad_hero_state_rejected(&sv_mut, map, &cfg, her_cat, 2, itm_cat, 2,
                                   REALMRUN_E_INVALID);

    /* 4b: her_index >= her_count */
    memcpy(h_mut, h1, sizeof(h1));
    h_mut[0].her_index = 2;
    assert_bad_hero_state_rejected(&sv_mut, map, &cfg, her_cat, 2, itm_cat, 2,
                                   REALMRUN_E_INVALID);

    /* 4c: her_index points to a catalog entry whose stem mismatches her_id */
    memcpy(h_mut, h1, sizeof(h1));
    h_mut[0].her_index = 1; /* her_cat[1] is "synmag", but h_mut[0].her_id is "synpal" */
    assert_bad_hero_state_rejected(&sv_mut, map, &cfg, her_cat, 2, itm_cat, 2,
                                   REALMRUN_E_INVALID);

    /* 4d: itm_index < -1 */
    memcpy(h_mut, h1, sizeof(h1));
    h_mut[0].items.slots[0].itm_index = -2;
    assert_bad_hero_state_rejected(&sv_mut, map, &cfg, her_cat, 2, itm_cat, 2,
                                   REALMRUN_E_INVALID);

    /* 4e: itm_index >= itm_count */
    memcpy(h_mut, h1, sizeof(h1));
    h_mut[0].items.slots[0].itm_index = 2;
    assert_bad_hero_state_rejected(&sv_mut, map, &cfg, her_cat, 2, itm_cat, 2,
                                   REALMRUN_E_INVALID);

    /* 4f: itm_index mismatches item id stem */
    memcpy(h_mut, h1, sizeof(h1));
    h_mut[0].items.slots[0].itm_index = 1; /* itm_cat[1] is "itm_sky", slot[0].id is "itm_rune" */
    assert_bad_hero_state_rejected(&sv_mut, map, &cfg, her_cat, 2, itm_cat, 2,
                                   REALMRUN_E_INVALID);

    /* 5. Unknown .HER stem (and unknown .ITM stem / missing catalog) rejected atomically */
    memcpy(h_mut, h1, sizeof(h1));
    strcpy(h_mut[1].her_id, "no_such");
    assert_bad_hero_state_rejected(&sv_mut, map, &cfg, her_cat, 2, itm_cat, 2,
                                   REALMRUN_E_INVALID);

    /* Empty her_id when her_index == -1 */
    memcpy(h_mut, h1, sizeof(h1));
    h_mut[1].her_id[0] = '\0';
    assert_bad_hero_state_rejected(&sv_mut, map, &cfg, her_cat, 2, itm_cat, 2,
                                   REALMRUN_E_INVALID);

    /* Unknown .ITM stem when has_itm == 1 and itm_records is supplied */
    memcpy(h_mut, h1, sizeof(h1));
    strcpy(h_mut[0].items.slots[1].id, "no_itm");
    assert_bad_hero_state_rejected(&sv_mut, map, &cfg, her_cat, 2, itm_cat, 2,
                                   REALMRUN_E_INVALID);

    /* 6. Invariant mismatches rejected atomically */
    /* 6a: spell_count > REALMRUN_HERO_MAX_SPELLS */
    memcpy(h_mut, h1, sizeof(h1));
    h_mut[0].spell_count = REALMRUN_HERO_MAX_SPELLS + 1;
    assert_bad_hero_state_rejected(&sv_mut, map, &cfg, her_cat, 2, itm_cat, 2,
                                   REALMRUN_E_INVALID);

    /* 6b: AP accounting mismatch (extra AP not accounted for by starting_ap + grants - spent) */
    memcpy(h_mut, h1, sizeof(h1));
    h_mut[0].ap += 1;
    assert_bad_hero_state_rejected(&sv_mut, map, &cfg, her_cat, 2, itm_cat, 2,
                                   REALMRUN_E_INVALID);

    /* 6c: ap_granted_level < level */
    memcpy(h_mut, h1, sizeof(h1));
    h_mut[1].ap_granted_level = 3; /* level is 6 */
    assert_bad_hero_state_rejected(&sv_mut, map, &cfg, her_cat, 2, itm_cat, 2,
                                   REALMRUN_E_INVALID);

    /* 6d: level does not match xp against bound .HER xp_thresholds */
    memcpy(h_mut, h1, sizeof(h1));
    h_mut[0].level = 4; /* xp is 20 -> level 2 */
    assert_bad_hero_state_rejected(&sv_mut, map, &cfg, her_cat, 2, itm_cat, 2,
                                   REALMRUN_E_INVALID);

    /* 6e: free-choice skill selection (DLG_ABIL.PCX: tier 2 & 3 learned while
     * tier 1 is unlearned) round-trips cleanly through RRHR v1, while learning
     * an unlearnable 0-cost slot is still rejected atomically. */
    memcpy(h_mut, h1, sizeof(h1));
    h_mut[0].skill_learned[0] = 0;
    h_mut[0].learned_skill_count = 2;
    h_mut[0].ap += 1; /* keep AP sum consistent */
    {
        size_t free_len = 0;
        uint8_t *b_free = save_blob(&sv_mut, &free_len);
        realmrun_game *g_free = calloc(1, sizeof(*g_free));
        realmrun_hero h_free[3] = {0};
        int fc = -1, fhas = -1;
        realmrun_savegame_dst dst_free = {0};
        dst_free.game = g_free; dst_free.map = map; dst_free.cfg = &cfg;
        dst_free.hero_state = h_free; dst_free.hero_state_cap = 3;
        dst_free.hero_state_count = &fc; dst_free.has_hero_state = &fhas;
        CHECK(realmrun_savegame_load(&dst_free, b_free, free_len) == REALMRUN_OK);
        CHECK(h_free[0].skill_learned[0] == 0 && h_free[0].skill_learned[1] == 1 &&
              h_free[0].skill_learned[2] == 1 && h_free[0].learned_skill_count == 2);
        free(b_free);
        realmrun_game_free(g_free); free(g_free);
    }

    /* 6f: learned_skill_count disagrees with skill_learned[] sum */
    memcpy(h_mut, h1, sizeof(h1));
    h_mut[0].learned_skill_count = 2; /* 3 bits set in skill_learned */
    assert_bad_hero_state_rejected(&sv_mut, map, &cfg, her_cat, 2, itm_cat, 2,
                                   REALMRUN_E_INVALID);

    /* 6g: learned LEARN_SPELL tier missing from spellbook */
    memcpy(h_mut, h1, sizeof(h1));
    h_mut[0].spell_count = 0;
    memset(h_mut[0].spellbook, 0, sizeof(h_mut[0].spellbook));
    assert_bad_hero_state_rejected(&sv_mut, map, &cfg, her_cat, 2, itm_cat, 2,
                                   REALMRUN_E_INVALID);

    /* 7. Review r1 regressions (Findings 1..4): */
    /* 7a (Finding 1): has_itm == 1 with itm_index == 0 and empty id "" rejected */
    memcpy(h_mut, h1, sizeof(h1));
    h_mut[0].items.slots[0].id[0] = '\0';
    assert_bad_hero_state_rejected(&sv_mut, map, &cfg, her_cat, 2, itm_cat, 2,
                                   REALMRUN_E_INVALID);

    /* 7b (Finding 1): has_itm == 1, itm_index == -1, id == "", name == "" rejected
     * even when itm_records == NULL */
    memcpy(h_mut, h1, sizeof(h1));
    h_mut[0].items.slots[1].itm_index = -1;
    h_mut[0].items.slots[1].id[0] = '\0';
    h_mut[0].items.slots[1].name[0] = '\0';
    {
        realmrun_game_config cfg_no_itm = cfg;
        cfg_no_itm.itm_records = NULL;
        cfg_no_itm.itm_count = 0;
        assert_bad_hero_state_rejected(&sv_mut, map, &cfg_no_itm, her_cat, 2, NULL, 0,
                                       REALMRUN_E_INVALID);
    }

    /* 7c (Finding 2): her_index == 0 with empty her_id "" rejected */
    memcpy(h_mut, h1, sizeof(h1));
    h_mut[0].her_id[0] = '\0';
    assert_bad_hero_state_rejected(&sv_mut, map, &cfg, her_cat, 2, itm_cat, 2,
                                   REALMRUN_E_INVALID);

    /* 7d (Findings 1, 2, 3): RRSV save -> load -> save byte-identical for
     * empty hero.name (""), case-variant her_id ("SYNPAL"), bound item with
     * empty item.name (""), case-variant item.id ("ITM_RUNE"), modified
     * item.value (777 != 500), and 10-char EffectSlot ref_codes
     * ("abcdef.spl", "abcdef.arm"). */
    {
        uint8_t itm10_raw[REALMRUN_ITM_SIZE_MIN];
        sg_make_itm(itm10_raw, "Runeblade", "itm_rune", 500,
                    REALMRUN_EFFECT_SUMMON_ARMY, 1, REALMRUN_EFFECT_SUMMON_ARMY, 1);
        sg_pack_effect_slot(itm10_raw + REALMRUN_ITM_EFFECTS_OFF,
                            REALMRUN_EFFECT_SUMMON_ARMY, 1, 2, "abcdef.spl");
        sg_pack_effect_slot(itm10_raw + REALMRUN_ITM_EFFECTS_OFF + REALMRUN_EFFECT_SLOT_SIZE,
                            REALMRUN_EFFECT_SUMMON_ARMY, 1, 2, "abcdef.arm");
        realmrun_itm itm10_cat[2];
        CHECK(realmrun_itm_read(itm10_raw, sizeof(itm10_raw), &itm10_cat[0]) == REALMRUN_OK);
        itm10_cat[1] = itm_cat[1];

        realmrun_hero h_edge[1];
        h_edge[0] = h1[0];
        h_edge[0].name[0] = '\0';
        strcpy(h_edge[0].her_id, "SYNPAL");
        realmrun_inventory_init(&h_edge[0].items);
        realmrun_item it_edge;
        memset(&it_edge, 0, sizeof(it_edge));
        it_edge.combat_bonus = 6;
        CHECK(realmrun_item_bind_itm(&it_edge, &itm10_cat[0], 0) == REALMRUN_OK);
        it_edge.name[0] = '\0';
        strcpy(it_edge.id, "ITM_RUNE");
        it_edge.value = 777;
        CHECK(realmrun_item_equip(&h_edge[0].items, &it_edge, NULL) == REALMRUN_OK);

        realmrun_savegame sv_edge = {0};
        sv_edge.game = g1;
        sv_edge.hero_state = h_edge;
        sv_edge.hero_state_count = 1;
        size_t len_edge1 = 0;
        uint8_t *b_edge1 = save_blob(&sv_edge, &len_edge1);

        realmrun_game *g_edge = calloc(1, sizeof(*g_edge));
        realmrun_hero h_edge_out[1];
        memset(h_edge_out, 0, sizeof(h_edge_out));
        int edge_cnt = -1, edge_has = -1;
        realmrun_savegame_dst dst_edge = {0};
        dst_edge.game = g_edge; dst_edge.map = map; dst_edge.cfg = &cfg;
        dst_edge.her_records = her_cat; dst_edge.her_count = 2;
        dst_edge.itm_records = itm10_cat; dst_edge.itm_count = 2;
        dst_edge.hero_state = h_edge_out; dst_edge.hero_state_cap = 1;
        dst_edge.hero_state_count = &edge_cnt; dst_edge.has_hero_state = &edge_has;
        CHECK(realmrun_savegame_load(&dst_edge, b_edge1, len_edge1) == REALMRUN_OK);
        CHECK(edge_has == 1 && edge_cnt == 1);
        CHECK(h_edge_out[0].name[0] == '\0');
        CHECK(strcmp(h_edge_out[0].her_id, "SYNPAL") == 0);
        CHECK(h_edge_out[0].items.slots[0].name[0] == '\0');
        CHECK(strcmp(h_edge_out[0].items.slots[0].id, "ITM_RUNE") == 0);
        CHECK(h_edge_out[0].items.slots[0].value == 777);
        CHECK(strcmp(h_edge_out[0].items.slots[0].effects[0].ref_code, "abcdef.spl") == 0);
        CHECK(strcmp(h_edge_out[0].items.slots[0].effects[1].ref_code, "abcdef.arm") == 0);

        realmrun_savegame sv_edge2 = {0};
        sv_edge2.game = g_edge;
        sv_edge2.hero_state = h_edge_out;
        sv_edge2.hero_state_count = edge_cnt;
        size_t len_edge2 = 0;
        uint8_t *b_edge2 = save_blob(&sv_edge2, &len_edge2);
        CHECK(len_edge1 == len_edge2 && memcmp(b_edge1, b_edge2, len_edge1) == 0);

        free(b_edge1); free(b_edge2);
        realmrun_game_free(g_edge); free(g_edge);
    }

    /* 7e (Finding 4): NULL destination buffers (dst.hero_state == NULL &&
     * dst.heroes == NULL) with dst.hero_state_cap > 0 must return
     * REALMRUN_E_OVERRUN when SEC_HERO_STATE has count > 0. */
    {
        realmrun_game *g_nb = calloc(1, sizeof(*g_nb));
        int nb_cnt = -1, nb_has = -1;
        realmrun_savegame_dst dst_nb = {0};
        dst_nb.game = g_nb; dst_nb.map = map; dst_nb.cfg = &cfg;
        dst_nb.hero_state = NULL;
        dst_nb.heroes = NULL;
        dst_nb.hero_state_cap = 4; /* non-zero cap, but NULL buffer! */
        dst_nb.hero_state_count = &nb_cnt;
        dst_nb.has_hero_state = &nb_has;
        CHECK(realmrun_savegame_load(&dst_nb, b_with, len_with) == REALMRUN_E_OVERRUN);
        CHECK(nb_cnt == -1 && nb_has == -1);
        CHECK(g_nb->turn == 0 && g_nb->fog.bits == NULL);
        realmrun_game_free(g_nb); free(g_nb);
    }

    /* 7f (Finding 4): Section precedence when BOTH SEC_HEROES (2 legacy heroes)
     * and SEC_HERO_STATE (3 full heroes) are present in the same save:
     *  - Shared buffer (dst.heroes set, dst.hero_state == NULL): SEC_HERO_STATE
     *    supersedes SEC_HEROES and sets both *hero_count and *hero_state_count
     *    to 3;
     *  - Separate buffers (dst.heroes != dst.hero_state): each buffer and count
     *    receives its own section's records (2 and 3 respectively). */
    {
        realmrun_hero h_legacy[2];
        realmrun_hero_init(&h_legacy[0], "LegacyOne");
        h_legacy[0].xp = 10; h_legacy[0].level = 2;
        realmrun_hero_init(&h_legacy[1], "LegacyTwo");
        h_legacy[1].xp = 25; h_legacy[1].level = 3;

        realmrun_savegame sv_both = {0};
        sv_both.game = g1;
        sv_both.heroes = h_legacy;
        sv_both.hero_count = 2;
        sv_both.hero_state = h1;
        sv_both.hero_state_count = 3;
        size_t len_both = 0;
        uint8_t *b_both = save_blob(&sv_both, &len_both);

        /* Shared buffer via dst.heroes (dst.hero_state == NULL) */
        realmrun_game *g_sh = calloc(1, sizeof(*g_sh));
        realmrun_hero h_shared[4];
        memset(h_shared, 0, sizeof(h_shared));
        int sh_hc = -1, sh_hsc = -1, sh_has = -1;
        realmrun_savegame_dst dst_sh = {0};
        dst_sh.game = g_sh; dst_sh.map = map; dst_sh.cfg = &cfg;
        dst_sh.heroes = h_shared; dst_sh.hero_cap = 4;
        dst_sh.hero_count = &sh_hc;
        dst_sh.hero_state_count = &sh_hsc;
        dst_sh.has_hero_state = &sh_has;
        CHECK(realmrun_savegame_load(&dst_sh, b_both, len_both) == REALMRUN_OK);
        CHECK(sh_has == 1 && sh_hc == 3 && sh_hsc == 3);
        CHECK(strcmp(h_shared[0].name, "Sir Valen") == 0 && h_shared[0].has_class == 1);
        CHECK(strcmp(h_shared[1].name, "Archmage") == 0 && h_shared[1].has_class == 1);
        CHECK(strcmp(h_shared[2].name, "Freebooter") == 0);
        realmrun_game_free(g_sh); free(g_sh);

        /* Separate buffers (dst.heroes != dst.hero_state) */
        realmrun_game *g_sep = calloc(1, sizeof(*g_sep));
        realmrun_hero h_sep_leg[4], h_sep_full[4];
        memset(h_sep_leg, 0, sizeof(h_sep_leg));
        memset(h_sep_full, 0, sizeof(h_sep_full));
        int sep_hc = -1, sep_hsc = -1, sep_has = -1;
        realmrun_savegame_dst dst_sep = {0};
        dst_sep.game = g_sep; dst_sep.map = map; dst_sep.cfg = &cfg;
        dst_sep.heroes = h_sep_leg; dst_sep.hero_cap = 4;
        dst_sep.hero_count = &sep_hc;
        dst_sep.hero_state = h_sep_full; dst_sep.hero_state_cap = 4;
        dst_sep.hero_state_count = &sep_hsc;
        dst_sep.has_hero_state = &sep_has;
        CHECK(realmrun_savegame_load(&dst_sep, b_both, len_both) == REALMRUN_OK);
        CHECK(sep_has == 1 && sep_hc == 2 && sep_hsc == 3);
        CHECK(strcmp(h_sep_leg[0].name, "LegacyOne") == 0 && h_sep_leg[0].has_class == 0);
        CHECK(strcmp(h_sep_leg[1].name, "LegacyTwo") == 0 && h_sep_leg[1].has_class == 0);
        CHECK(strcmp(h_sep_full[0].name, "Sir Valen") == 0 && h_sep_full[0].has_class == 1);
        CHECK(strcmp(h_sep_full[1].name, "Archmage") == 0 && h_sep_full[1].has_class == 1);
        CHECK(strcmp(h_sep_full[2].name, "Freebooter") == 0);
        realmrun_game_free(g_sep); free(g_sep);

        free(b_both);
    }

    /* 7g (v1.3.0): SEC_HISTORY optional round-trip and backwards compatibility
     * (b_old loaded above omits SEC_HISTORY and preserves has_history==0). */
    {
        realmrun_history hist_src;
        realmrun_history_init(&hist_src, g1->side_count);
        g1->turn = 1;
        realmrun_history_record(&hist_src, g1);
        g1->turn = 2;
        g1->sides[1].treasury += 75;
        realmrun_history_record(&hist_src, g1);

        realmrun_savegame sv_hist = {0};
        sv_hist.game = g1;
        sv_hist.history = &hist_src;
        size_t len_hist = 0;
        uint8_t *b_hist = save_blob(&sv_hist, &len_hist);

        realmrun_game *g_h = calloc(1, sizeof(*g_h));
        realmrun_history hist_dst;
        int has_h = -1;
        realmrun_savegame_dst dst_h = {0};
        dst_h.game = g_h; dst_h.map = map; dst_h.cfg = &cfg;
        dst_h.history = &hist_dst; dst_h.has_history = &has_h;
        CHECK(realmrun_savegame_load(&dst_h, b_hist, len_hist) == REALMRUN_OK);
        CHECK(has_h == 1);
        CHECK(hist_dst.count == 2);
        CHECK(hist_dst.samples[1].turn == 2);
        CHECK(hist_dst.samples[1].gold[1] == g1->sides[1].treasury);
        realmrun_game_free(g_h); free(g_h);

        /* Pre-v1.3.0 save without SEC_HISTORY loads cleanly with has_history==0. */
        realmrun_game *g_noh = calloc(1, sizeof(*g_noh));
        int has_noh = -1;
        realmrun_savegame_dst dst_noh = {0};
        dst_noh.game = g_noh; dst_noh.map = map; dst_noh.cfg = &cfg;
        dst_noh.history = &hist_dst; dst_noh.has_history = &has_noh;
        CHECK(realmrun_savegame_load(&dst_noh, b_old, len_old) == REALMRUN_OK);
        CHECK(has_noh == 0);
        realmrun_game_free(g_noh); free(g_noh);
        free(b_hist);
    }

    free(b_old); free(b_with); free(b_re);
    realmrun_game_free(g1); free(g1);
    realmrun_game_free(g2); free(g2);
    realmrun_game_free(g3); free(g3);
    realmrun_game_free(g4); free(g4);
}

int main(void)
{
    char dir[1024];
    realmrun_scenario *scn = open_fixture(dir);
    test_meta_codec();
    if (scn) {
        test_meta_section(scn, dir);
        test_full_round_trip(scn);
        test_game_only(scn);
        test_rejections(scn);
        test_diplomacy_section(scn);
        test_seats_section(scn);
        test_hero_state_section(scn);
        realmrun_scenario_close(scn);
    }
    cleanup_fixture(dir);
    TEST_EXIT();
}
