/* SPDX-License-Identifier: GPL-3.0-or-later */
/* T-M6-04 campaign smoke suite. One invented stand-in campaign per shipped
 * campaign group of the T-M6-04 row (base game / Frontier / Huge Wars / Elves
 * Return - the CODES, TITLES, scenarios and every byte below are invented; no
 * game data, D-006 / LEGAL §5) is built at test time per the S-M6-01a +
 * S-M4-01d fixture recipes and driven through the existing loader + game hooks
 * (T-M6-04a campaign.{c,h} + T-M6-04b campaign_game.{c,h}), exactly as
 * `realmrun-campaign --play --force-win` does:
 *
 *   1. campaign loads  - CAMPAIGN.DAT parse + VFS + campaign_game_init;
 *   2. sides/heroes initialize - active SIDES slots become players, a small
 *      synthetic hero pool is borrowed into every episode game (level-1,
 *      invariants OK);
 *   3. N turns run deterministically per episode through the REAL turn loop
 *      (production select + begin_turn + advance), no winner on the synthetic
 *      board, then the force-win advance walks every episode to `finished`;
 *   4. byte-identical determinism per the repo convention (same-seed re-run
 *      byte-identity, like test_session / test_scn_session): the whole walk is
 *      run TWICE from scratch and the concatenated per-episode RRGS save blobs
 *      + final RRCP progress blob must be byte-identical (memcmp) and hash to
 *      the same SHA-256 (printed to stdout for the CI log); the RRCP blob also
 *      round-trips into a fresh run.
 *
 * This is an L1 SYNTHETIC smoke: it proves the campaign flow layer + game hook
 * compose for multiple campaigns of different episode counts. L3 per-campaign
 * parity vs Proton stays OPEN and is NOT claimed here (MASTER-PLAN T-M6-04). */
#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE
#include "test_util.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "../src/core/campaign.h"
#include "../src/core/campaign_game.h"
#include "../src/core/city.h"
#include "../src/core/game.h"
#include "../src/core/hero.h"
#include "../src/core/scenario.h"
#include "../src/core/sha256.h"
#include "../src/core/vfs.h"

/* ---- smoke plan: 4 stand-in campaigns, varied episode counts + rules ------- */

#define SMOKE_CAMPAIGNS 4
#define SMOKE_TURNS     4
#define SMOKE_HEROES    2

typedef struct {
    const char *code;    /* invented 8.3 campaign code */
    const char *title;   /* invented title */
    uint16_t    episodes; /* 1..10 */
    int         rules_every_episode; /* Rules<i>.ini on every episode */
    int         rules_ep0_only;      /* Rules0.ini only (rest absent) */
} smoke_plan;

static const smoke_plan smoke_plans[SMOKE_CAMPAIGNS] = {
    /* stand-ins for: base-game, Frontier, Huge Wars, Elves Return groups */
    { "SMK1", "First Smoke Run",  2, 1, 0 },
    { "SMK2", "Second Smoke Run", 3, 0, 1 },
    { "SMK3", "Third Smoke Run",  1, 0, 0 },
    { "SMK4", "Fourth Smoke Run", 2, 0, 0 },
};

/* per-episode synthetic scenario city layout (S-M4-01d recipe) */
#define GW 8
#define GH 8
#define GSTRIDE 8
#define GMAP_FILE (REALMRUN_MAP_HEADER + GSTRIDE * GH * REALMRUN_MAP_CELL)

/* ---- byte / file helpers (same shape as test_campaign_game.c) ------------- */

static void put_u16le(uint8_t *buf, size_t off, uint16_t v)
{
    buf[off + 0] = (uint8_t)(v & 0xFF);
    buf[off + 1] = (uint8_t)(v >> 8);
}

static void put_slot(uint8_t *buf, size_t off, const char *s)
{
    size_t n = strlen(s);
    memcpy(buf + off, s, n);
    buf[off + n] = 0x00;
}

static void mkpath(const char *dir, const char *rel)
{
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", dir, rel);
    if (mkdir(path, 0755) != 0) { /* ignore EEXIST */ }
}

static void write_file(const char *dir, const char *rel,
                       const uint8_t *data, size_t len)
{
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", dir, rel);
    FILE *f = fopen(path, "wb");
    if (!f) { fprintf(stderr, "fixture setup failed: %s\n", path); exit(2); }
    if (len) fwrite(data, 1, len, f);
    fclose(f);
}

/* ---- synthetic fixtures (no game bytes) ----------------------------------- */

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
                              int side, uint8_t income, const char *tag)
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
    if (tag) {
        size_t n = strlen(tag);
        memcpy(r + REALMRUN_CITY_OFF_PROD, tag, n);
    }
}

/* Two players + one neutral city per episode scenario. DIRNAME is upper-case
 * while the Table-A code is lower-case -> case-insensitive resolution runs. */
static void build_scenario(const char *campaign_dir, const char *dirname)
{
    char rel[256];
    mkpath(campaign_dir, "SCENARIO"); /* idempotent */
    snprintf(rel, sizeof(rel), "SCENARIO/%s", dirname);
    mkpath(campaign_dir, rel);

    uint8_t mapbuf[GMAP_FILE];
    build_map(mapbuf);
    char f[512];
    snprintf(f, sizeof(f), "SCENARIO/%s/MAP.DAT", dirname);
    write_file(campaign_dir, f, mapbuf, sizeof(mapbuf));

    const int N = 3;
    size_t clen = 2 + (size_t)N * REALMRUN_CITY_STRIDE;
    uint8_t *city = calloc(1, clen);
    put_u16le(city, 0, (uint16_t)N);
    build_city_record(city + 2 + 0 * REALMRUN_CITY_STRIDE, "Alpha", 1, 1, 1, 10, "foot");
    build_city_record(city + 2 + 1 * REALMRUN_CITY_STRIDE, "Bravo", 6, 6, 2, 20, "rider");
    build_city_record(city + 2 + 2 * REALMRUN_CITY_STRIDE, "Nezz",  3, 3, REALMRUN_SIDE_NEUTRAL, 5, "foot");
    snprintf(f, sizeof(f), "SCENARIO/%s/CITY.DAT", dirname);
    write_file(campaign_dir, f, city, clen);
    free(city);

    uint8_t sides[REALMRUN_SIDES_SIZE];
    memset(sides, 0, sizeof(sides));
    sides[1 * REALMRUN_SIDES_RECORD] = 1; /* slot 1 active */
    sides[2 * REALMRUN_SIDES_RECORD] = 1; /* slot 2 active */
    snprintf(f, sizeof(f), "SCENARIO/%s/SIDES.DAT", dirname);
    write_file(campaign_dir, f, sides, sizeof(sides));
}

/* Builds a full smoke-campaign tree in a fresh temp dir:
 *   CAMPAIGN.DAT (`episodes` episodes, codes "sq0"..)
 *   SCENARIO/SQ0.. (upper-case dirs vs lower-case Table-A codes)
 *   OPT<i>.DAT on every episode, REWARD<i>.DAT on all but the last,
 *   Rules<i>.ini per the plan's rules_every_episode / rules_ep0_only flags. */
static void build_smoke_tree(char *dir_out, const smoke_plan *p)
{
    char tmpl[] = "/tmp/realmrun-smoke-XXXXXX";
    char *dir = mkdtemp(tmpl);
    CHECK(dir != NULL);
    if (!dir) { dir_out[0] = '\0'; return; }
    strcpy(dir_out, dir);

    uint8_t cam[REALMRUN_CAMPAIGN_SIZE];
    memset(cam, 0, sizeof(cam));
    put_slot(cam, REALMRUN_CAMPAIGN_OFF_CODE, p->code);
    put_slot(cam, REALMRUN_CAMPAIGN_OFF_TITLE, p->title);
    put_u16le(cam, REALMRUN_CAMPAIGN_OFF_COUNT, p->episodes);
    for (uint16_t i = 0; i < p->episodes; i++) {
        char c[16], dn[16];
        snprintf(c, sizeof(c), "sq%u", (unsigned)i);
        snprintf(dn, sizeof(dn), "SQ%u", (unsigned)i);
        put_slot(cam, REALMRUN_CAMPAIGN_OFF_TABLE_A + (size_t)i * REALMRUN_CAMPAIGN_SLOT, c);
        build_scenario(dir, dn);
    }
    put_slot(cam, REALMRUN_CAMPAIGN_OFF_REALM, "R1");
    write_file(dir, "CAMPAIGN.DAT", cam, sizeof(cam));

    const uint8_t stub[4] = {1, 2, 3, 4};
    const char *rules0 =
        "[HEROES]\r\n"
        "MaxHeroesPerSide = 3\r\n"
        "[COMBAT]\r\n"
        "MedalsForRegulars = On\r\n";
    for (uint16_t i = 0; i < p->episodes; i++) {
        char f[64];
        snprintf(f, sizeof(f), "OPT%u.DAT", (unsigned)i);
        write_file(dir, f, stub, sizeof(stub));
        if (i + 1 < p->episodes) { /* REWARD absent on the last episode */
            /* 18 B = 9 x u16 LE bonus boxes (measured shape, S-M6-01a):
             * invented box[0]=2, box[2]=1, rest 0. */
            uint8_t rew[18];
            memset(rew, 0, sizeof(rew));
            rew[0] = 2;
            rew[4] = 1;
            snprintf(f, sizeof(f), "REWARD%u.DAT", (unsigned)i);
            write_file(dir, f, rew, sizeof(rew));
        }
        if (p->rules_every_episode || (p->rules_ep0_only && i == 0)) {
            snprintf(f, sizeof(f), "Rules%u.ini", (unsigned)i);
            write_file(dir, f, (const uint8_t *)rules0, strlen(rules0));
        }
    }
}

static void teardown_smoke_tree(const char *dir, const smoke_plan *p)
{
    if (!dir || !dir[0]) return;
    char path[1024];
    const char *names[] = {"MAP.DAT", "CITY.DAT", "SIDES.DAT"};
    for (uint16_t i = 0; i < p->episodes; i++) {
        char dn[16];
        snprintf(dn, sizeof(dn), "SQ%u", (unsigned)i);
        for (size_t k = 0; k < 3; k++) {
            snprintf(path, sizeof(path), "%s/SCENARIO/%s/%s", dir, dn, names[k]);
            unlink(path);
        }
        snprintf(path, sizeof(path), "%s/SCENARIO/%s", dir, dn);
        rmdir(path);
        const char *files[] = {"OPT", "REWARD", "Rules"};
        const char *exts[]  = {".DAT", ".DAT", ".ini"};
        for (size_t k = 0; k < 3; k++) {
            snprintf(path, sizeof(path), "%s/%s%u%s", dir, files[k], (unsigned)i, exts[k]);
            unlink(path); /* absent files are a silent no-op */
        }
    }
    snprintf(path, sizeof(path), "%s/SCENARIO", dir); rmdir(path);
    snprintf(path, sizeof(path), "%s/CAMPAIGN.DAT", dir); unlink(path);
    rmdir(dir);
}

/* ---- deterministic smoke walk (mirrors --play --force-win) ---------------- */

typedef struct {
    uint8_t *bytes;   /* concatenated per-episode RRGS blobs + final RRCP blob */
    size_t   len;
    size_t   cap;
    int      episodes_walked;
    int      turns_run;
} smoke_run;

static void run_append(smoke_run *r, const uint8_t *data, size_t len)
{
    if (r->len + len > r->cap) {
        size_t cap = r->cap ? r->cap : 4096;
        while (cap < r->len + len) cap *= 2;
        uint8_t *grown = realloc(r->bytes, cap);
        if (!grown) { fprintf(stderr, "smoke: out of memory\n"); exit(2); }
        r->bytes = grown;
        r->cap = cap;
    }
    memcpy(r->bytes + r->len, data, len);
    r->len += len;
}

/* Loads `dir`'s campaign, walks EVERY episode (start -> assert init -> run
 * SMOKE_TURNS turns through the real loop -> force-win advance) and records
 * the concatenated RRGS/RRCP bytes into `out`. Fully deterministic for a
 * fixed plan + seed: the only RNG is the game's own (cfg.seed). */
static void smoke_walk(const smoke_plan *p, const char *dir, uint64_t seed,
                       smoke_run *out)
{
    memset(out, 0, sizeof(*out));

    realmrun_vfs *vfs = NULL;
    CHECK(realmrun_vfs_open(&vfs, dir, NULL, NULL) == REALMRUN_OK);
    unsigned char *cbuf = NULL;
    size_t clen = 0;
    CHECK(realmrun_vfs_read_file(vfs, "CAMPAIGN.DAT", &cbuf, &clen) == REALMRUN_OK);
    realmrun_campaign cam;
    CHECK(realmrun_campaign_parse(cbuf, clen, &cam) == REALMRUN_OK);
    CHECK(strcmp(cam.code, p->code) == 0);
    CHECK(cam.episode_count == p->episodes);
    free(cbuf);
    if (g_test_failures) { realmrun_vfs_close(vfs); return; }

    /* synthetic hero pool borrowed into every episode game (F-07/F-11 wiring):
     * two level-1 heroes, one per player side, invariants OK. */
    realmrun_hero heroes[SMOKE_HEROES];
    realmrun_hero_init(&heroes[0], "Hx");
    realmrun_hero_init(&heroes[1], "Hy");
    const int hero_sides[SMOKE_HEROES] = {1, 2};
    int hero_moves[SMOKE_HEROES] = {0, 0};

    realmrun_game_config cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.seed           = seed;
    cfg.start_treasury = 100;
    cfg.heroes         = heroes;
    cfg.hero_count     = SMOKE_HEROES;
    cfg.hero_sides     = hero_sides;
    cfg.hero_moves     = hero_moves;

    realmrun_campaign_game *cg = calloc(1, sizeof(*cg));
    CHECK(realmrun_campaign_game_init(cg, &cam, vfs, "SCENARIO") == REALMRUN_OK);

    int guard = 0;
    int carried1 = 0, carried2 = 0; /* per-side gold carried out of ep-1 */
    while (!realmrun_campaign_game_finished(cg)) {
        CHECK(guard++ <= REALMRUN_CAMPAIGN_SLOTS); /* never loop forever */
        const int ep = realmrun_campaign_current(&cg->progress);
        CHECK(ep >= 0 && ep < p->episodes);
        CHECK(realmrun_campaign_game_start_episode(cg, &cfg) == REALMRUN_OK);

        realmrun_game *g = realmrun_campaign_game_current(cg);
        CHECK(g != NULL);
        if (!g) break;

        /* 1+2: the episode game initialized - sides, turn, cities, heroes. */
        CHECK(g->turn == 1 && g->current == 1);
        CHECK(g->sides[1].active && g->sides[2].active);
        CHECK(!g->sides[3].active);
        CHECK(g->cities.count == 3);
        CHECK(g->heroes == heroes && g->hero_count == SMOKE_HEROES);
        CHECK(g->hero_sides[0] == 1 && g->hero_sides[1] == 2);
        CHECK(realmrun_hero_invariants_ok(&heroes[0]));
        CHECK(realmrun_hero_invariants_ok(&heroes[1]));
        CHECK(heroes[0].level == 1 && heroes[1].level == 1);

        /* P2-CAMPAIGN-FLOW: measured-shape REWARD parse (18 B = 9 x u16) */
        CHECK(cg->reward.present == (ep + 1 < p->episodes));
        if (cg->reward.present) {
            CHECK(cg->reward.box[0] == 2);
            CHECK(cg->reward.box[2] == 1);
            CHECK(cg->reward.box[1] == 0 && cg->reward.box[8] == 0);
        } else {
            CHECK(cg->reward.box[0] == 0);
        }

        /* P2-CAMPAIGN-FLOW: carry-over applied onto the fresh episode - the
         * roster was re-initialised after the previous advance, so every
         * restored xp/item/treasury value below can ONLY come from the carry. */
        if (ep >= 1) {
            CHECK(heroes[0].xp == 5);
            CHECK(heroes[0].items.count == 1);
            CHECK(heroes[0].items.slots[0].occupied == 1);
            CHECK(strcmp(heroes[0].items.slots[0].name, "ItX") == 0);
            CHECK(heroes[1].xp == 0 && heroes[1].items.count == 0);
            CHECK(g->sides[1].treasury == cfg.start_treasury + carried1);
            CHECK(g->sides[2].treasury == cfg.start_treasury + carried2);
        }

        /* sidecars + typed rules per the fixture plan */
        const int want_rules = p->rules_every_episode || (p->rules_ep0_only && ep == 0);
        CHECK(cg->sidecars.has_opt == 1);
        CHECK(cg->sidecars.has_rules == want_rules);
        CHECK(cg->sidecars.has_reward == (ep + 1 < p->episodes));
        CHECK(cg->rules_present == want_rules);
        if (want_rules) {
            CHECK(cg->rules.heroes.maxheroesperside.status == REALMRUN_RULE_OK);
            CHECK(cg->rules.heroes.maxheroesperside.v.integer == 3);
        } else {
            CHECK(cg->rules.heroes.maxheroesperside.status == REALMRUN_RULE_MISSING);
        }

        /* 3: N deterministic turns through the real turn loop. */
        for (int i = 0; i < g->cities.count; i++) {
            realmrun_city *c = realmrun_city_at(&g->cities, i);
            if (c && c->side != REALMRUN_SIDE_NEUTRAL && c->prod_count > 0)
                realmrun_city_select(c, 0, g->lookup, g->lookup_user);
        }
        realmrun_game_begin_turn(g);
        int winner = -1;
        for (int t = 0; t < SMOKE_TURNS; t++) {
            winner = realmrun_game_advance(g);
            CHECK(winner == -1); /* both sides keep a city -> no victory */
        }
        CHECK(realmrun_campaign_game_episode_winner(cg) == -1);
        out->turns_run += SMOKE_TURNS;

        /* record the episode's RRGS save blob (the whole game state) */
        size_t sz = realmrun_game_save_size(g);
        CHECK(sz > 0);
        uint8_t *blob = malloc(sz);
        size_t wrote = 0;
        CHECK(realmrun_game_save(g, blob, sz, &wrote) == REALMRUN_OK);
        CHECK(wrote == sz);
        run_append(out, blob, wrote);
        free(blob);

        /* P2-CAMPAIGN-FLOW: episode 0 ends in a REAL win, not a force-win:
         * the hero earns xp + a satchel item, side 2 loses its only city (the
         * core elimination pass then crowns side 1 last-side-standing), and
         * the advance captures ONLY the winning side's roster + treasury plus
         * the banked REWARD boxes - everything later episodes re-apply. */
        if (ep == 0) {
            heroes[0].xp = 5; /* level-1-consistent (level_for_xp(5) == 1) */
            memset(&heroes[0].items, 0, sizeof(heroes[0].items));
            snprintf(heroes[0].items.slots[0].name,
                     sizeof(heroes[0].items.slots[0].name), "ItX");
            heroes[0].items.slots[0].occupied = 1;
            heroes[0].items.count = 1;
            /* real conquest: side 2 loses its city AND its delivered army
             * (the production walk spawned one) - the core elimination pass
             * at end_turn then crowns side 1 last-side-standing. Freeing the
             * beaten stack is what combat resolution does (the sdl endgame
             * pass frees 0-count stacks the same way). */
            for (int si = 0; si < REALMRUN_STACK_POOL; si++) {
                realmrun_stack *st = realmrun_stack_at(&g->stacks, si);
                if (st && st->side == 2) realmrun_stack_free(&g->stacks, si);
            }
            realmrun_city *bravo = realmrun_city_at(&g->cities, 1);
            CHECK(bravo != NULL && bravo->side == 2);
            if (bravo && bravo->side == 2) bravo->side = 1;
            winner = realmrun_game_advance(g);
            CHECK(winner == 1);
            CHECK(realmrun_campaign_game_episode_winner(cg) == 1);
        }

        CHECK(realmrun_campaign_game_advance(cg) == REALMRUN_OK);
        out->episodes_walked++;

        /* capture semantics: win -> only side 1 carried; force-win (no
         * in-game winner) -> every active side carried. Either way the
         * treasury snapshot and banked reward boxes ride along. */
        if (ep == 0) {
            CHECK(cg->carry.hero_count == 1);
            CHECK(strcmp(cg->carry.heroes[0].name, "Hx") == 0);
            CHECK(cg->carry.heroes[0].side == 1);
            CHECK(cg->carry.heroes[0].xp == 5);
            CHECK(cg->carry.heroes[0].items.count == 1);
            CHECK(cg->carry.heroes[0].items.slots[0].occupied == 1);
            CHECK(strcmp(cg->carry.heroes[0].items.slots[0].name, "ItX") == 0);
            CHECK(cg->carry.treasury[2] == 0);
            /* REWARD0 ships unless ep0 is the ONLY episode (SMK3) */
            int rw0 = (1 < p->episodes);
            CHECK(cg->carry.reward_boxes[0] == (uint16_t)(rw0 ? 2 : 0));
            CHECK(cg->carry.reward_boxes[2] == (uint16_t)(rw0 ? 1 : 0));
            /* fresh roster: any value seen in the next episode must come from
             * the carry, not from this still-mutated hero array */
            realmrun_hero_init(&heroes[0], "Hx");
            realmrun_hero_init(&heroes[1], "Hy");
        } else {
            CHECK(cg->carry.hero_count == 2);
            /* cumulative REWARD bank: every episode i <= ep that shipped a
             * REWARD (all but the last episode) contributed its boxes */
            int rewarded = (ep + 1 < p->episodes) ? (ep + 1) : ep;
            CHECK(cg->carry.reward_boxes[0] == (uint16_t)(2 * rewarded));
            CHECK(cg->carry.reward_boxes[2] == (uint16_t)rewarded);
        }
        carried1 = (int)cg->carry.treasury[1];
        carried2 = (int)cg->carry.treasury[2];
    }

    /* the walk ended finished, with every episode played exactly once */
    CHECK(realmrun_campaign_game_finished(cg));
    CHECK(out->episodes_walked == p->episodes);
    CHECK(realmrun_campaign_game_start_episode(cg, &cfg) == REALMRUN_E_OVERRUN);

    /* final RRCP progress blob (finished state) + fresh-run round-trip,
     * including the v3 carry-over roster (skills/spell book/item effects) */
    size_t psz = realmrun_campaign_game_progress_size();
    uint8_t *pblob = malloc(psz);
    CHECK(pblob != NULL);
    size_t pwrote = 0;
    CHECK(realmrun_campaign_game_progress_save(cg, pblob, psz, &pwrote) == REALMRUN_OK);
    CHECK(pwrote <= psz);
    run_append(out, pblob, pwrote);

    realmrun_campaign_game *cg2 = calloc(1, sizeof(*cg2));
    CHECK(realmrun_campaign_game_init(cg2, &cam, vfs, "SCENARIO") == REALMRUN_OK);
    CHECK(realmrun_campaign_game_progress_load(cg2, pblob, pwrote) == REALMRUN_OK);
    CHECK(cg2->progress.count == p->episodes);
    CHECK(realmrun_campaign_game_finished(cg2));
    CHECK(cg2->carry.hero_count == cg->carry.hero_count);
    CHECK(cg2->carry.treasury[1] == cg->carry.treasury[1]);
    CHECK(cg2->carry.reward_boxes[0] == cg->carry.reward_boxes[0]);
    realmrun_campaign_game_free(cg2);
    free(cg2);
    free(pblob);

    realmrun_campaign_game_free(cg);
    free(cg);
    realmrun_vfs_close(vfs);
}

/* ---- one smoke campaign: build once, run twice, compare byte-identical ---- */

static void smoke_campaign(const smoke_plan *p)
{
    char dir[1024] = {0};
    build_smoke_tree(dir, p);
    if (!dir[0]) { return; } /* mkdtemp failure already CHECK-reported */

    const uint64_t seed = 11 + (uint64_t)(p->code[3] - '0');

    smoke_run a, b;
    smoke_walk(p, dir, seed, &a);
    smoke_walk(p, dir, seed, &b);

    CHECK(a.episodes_walked == p->episodes);
    CHECK(b.episodes_walked == a.episodes_walked);
    CHECK(b.turns_run == a.turns_run);
    CHECK(a.turns_run == p->episodes * SMOKE_TURNS);

    /* byte-identical determinism: full concatenated RRGS+RRCP stream */
    CHECK(b.len == a.len);
    CHECK(a.len > 0);
    if (a.len == b.len && a.bytes && b.bytes) {
        CHECK(memcmp(a.bytes, b.bytes, a.len) == 0);
    }

    /* single SHA-256 over the run (printed for the CI log) */
    realmrun_sha256 dg;
    realmrun_sha256_compute(a.bytes, a.len, &dg);
    char hex[65];
    realmrun_sha256_to_hex(&dg, hex);
    printf("campaign_smoke: %s (%u episodes, %d turns) digest %s\n",
           p->code, (unsigned)p->episodes, a.turns_run, hex);

    free(a.bytes);
    free(b.bytes);
    teardown_smoke_tree(dir, p);
}

int main(void)
{
    for (int i = 0; i < SMOKE_CAMPAIGNS; i++) {
        if (g_test_failures) break;
        smoke_campaign(&smoke_plans[i]);
    }
    TEST_EXIT();
}
