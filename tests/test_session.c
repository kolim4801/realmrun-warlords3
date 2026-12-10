/* SPDX-License-Identifier: GPL-3.0-or-later */
/* T-M6-04a session integration; synthetic fixtures only, no original bytes. */
#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE
#include "test_util.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../src/core/session.h"
#include "../src/core/savegame.h"
#include "../src/core/sha256.h"
#include "../src/core/diplo_game.h"
#include "../src/core/map_render.h" /* REALMRUN_CELL_CLASS */
#include "../src/core/movement.h"  /* REALMRUN_MOVE_LAND */
#include "../src/core/scenario.h"

/* ------------------------------------------------------------------ */
/* Synthetic scenario fixture (mirrors tests/test_ai.c)                 */
/* ------------------------------------------------------------------ */

typedef struct {
    const char *name;
    uint16_t    x, y;
    uint8_t     defence; /* CITY @160 */
    int         side;    /* REALMRUN_SIDE_NEUTRAL or a side id */
} city_spec;

static void put_u16le(uint8_t *buf, size_t off, uint16_t v)
{
    buf[off + 0] = (uint8_t)(v & 0xFF);
    buf[off + 1] = (uint8_t)(v >> 8);
}

static void build_city_record(uint8_t *r, const city_spec *c)
{
    memset(r, 0, REALMRUN_CITY_STRIDE);
    if (c->name) { size_t n = strlen(c->name); memcpy(r, c->name, n); }
    put_u16le(r, REALMRUN_CITY_X, c->x);
    put_u16le(r, REALMRUN_CITY_Y, c->y);
    r[REALMRUN_CITY_OFF_DEFENCE] = c->defence;
    r[REALMRUN_CITY_OFF_LEVEL]   = 2;
    r[REALMRUN_CITY_OFF_INCOME]  = 5;
    r[REALMRUN_CITY_OFF_STYLE]   = 0;
    r[REALMRUN_CITY_OFF_OWNER]   = (uint8_t)c->side;
    memcpy(r + REALMRUN_CITY_OFF_PROD, "foot", 4);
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

static realmrun_scenario *open_fixture(char *dir_out, unsigned W, unsigned H, unsigned stride,
                                       const city_spec *cities, int ncities,
                                       const int *active, int nactive)
{
    char tmpl[] = "/tmp/realmrun-gatk-XXXXXX";
    char *dir = mkdtemp(tmpl);
    CHECK(dir != NULL);
    if (!dir) return NULL;
    strcpy(dir_out, dir);

    size_t mapfile = REALMRUN_MAP_HEADER + (size_t)stride * H * REALMRUN_MAP_CELL;
    uint8_t *mapbuf = calloc(1, mapfile);
    put_u16le(mapbuf, 0, (uint16_t)W);
    put_u16le(mapbuf, 2, (uint16_t)H);
    put_u16le(mapbuf, 4, (uint16_t)stride);
    uint16_t log2s = 0;
    while ((1u << log2s) < stride) log2s++;
    put_u16le(mapbuf, 6, log2s);
    put_u16le(mapbuf, 8, (uint16_t)(stride * H));
    put_u16le(mapbuf, 10, REALMRUN_MAP_MINI_H);
    put_u16le(mapbuf, 12, REALMRUN_MAP_MINI_W);
    write_file(dir, "MAP.DAT", mapbuf, mapfile);
    free(mapbuf);

    size_t clen = 2 + (size_t)ncities * REALMRUN_CITY_STRIDE;
    uint8_t *city = calloc(1, clen);
    put_u16le(city, 0, (uint16_t)ncities);
    for (int i = 0; i < ncities; i++)
        build_city_record(city + 2 + (size_t)i * REALMRUN_CITY_STRIDE, &cities[i]);
    write_file(dir, "CITY.DAT", city, clen);
    free(city);

    uint8_t sides[REALMRUN_SIDES_SIZE];
    memset(sides, 0, sizeof(sides));
    for (int i = 0; i < nactive; i++)
        sides[active[i] * REALMRUN_SIDES_RECORD] = 1;
    write_file(dir, "SIDES.DAT", sides, sizeof(sides));

    realmrun_scenario *scn = NULL;
    CHECK(realmrun_scenario_open(&scn, dir) == REALMRUN_OK);
    return scn;
}

static void cleanup_fixture(const char *dir)
{
    const char *names[] = {"MAP.DAT", "CITY.DAT", "SIDES.DAT"};
    char path[1024];
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        snprintf(path, sizeof(path), "%s/%s", dir, names[i]);
        unlink(path);
    }
    rmdir(dir);
}

static realmrun_game_config cfg_seed(uint64_t seed)
{
    realmrun_game_config cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.seed = seed;
    cfg.start_treasury = 100;
    return cfg;
}

static int spawn_stack(realmrun_game *g, int side, unsigned x, unsigned y, int n)
{
    int idx = realmrun_stack_spawn(&g->stacks, side, x, y, REALMRUN_MOVE_LAND);
    CHECK(idx >= 0);
    realmrun_stack *s = realmrun_stack_at(&g->stacks, idx);
    for (int i = 0; i < n; i++) {
        realmrun_unit u = {0};
        u.move_points = 2;
        u.move_max = 2;
        u.kind = 0;
        CHECK(realmrun_stack_add_unit(s, u) == REALMRUN_OK);
    }
    return idx;
}

static uint8_t *save(const realmrun_session *s, size_t *n)
{
    *n = realmrun_session_save_size(s);
    uint8_t *b = malloc(*n);
    CHECK(b != NULL);
    CHECK(realmrun_session_save(s, b, *n, NULL) == REALMRUN_OK);
    return b;
}
static void unchanged(const realmrun_session *s, const uint8_t *before, size_t n)
{
    size_t m;
    uint8_t *after = save(s, &m);
    CHECK(m == n && memcmp(before, after, n) == 0);
    free(after);
}
typedef struct {
    int calls, defender;
} attack_log;
static void log_attack(void *ctx, int attacker, int defender,
                       const realmrun_game_attack_result *r)
{
    attack_log *log = ctx;
    CHECK(attacker == 1);
    CHECK(defender == log->defender);
    CHECK(r != NULL && r->rounds > 0);
    ++log->calls;
}

static void test_ai_session(void)
{
    char dir[1024];
    const city_spec cs[] = {{"Home",0,0,0,1},{"Target",2,2,0,2},
                            {"Target2",4,4,0,2}};
    const int active[] = {1,2};
    realmrun_scenario *scn = open_fixture(dir,6,6,8,cs,3,active,2);
    realmrun_game_config gc = cfg_seed(42);
    realmrun_session *a = calloc(1,sizeof(*a)), *b = calloc(1,sizeof(*b));
    /* Foreign first defender may differ from city owner; second defender must
     * not be selected. Two attacks also exercise exactly-once event delivery. */
    for (int defender=0; defender<=2; ++defender) {
        CHECK(realmrun_session_init(a,scn,&gc) == REALMRUN_OK);
        CHECK(realmrun_session_init(b,scn,&gc) == REALMRUN_OK);
        for (int k=0;k<2;++k) {
            realmrun_session *s = k ? b : a;
            realmrun_diplo_declare_war(&s->diplomacy,1,2);
            s->diplomacy.treachery[1][2] = 3;
            spawn_stack(&s->game,1,1,1,8);
            spawn_stack(&s->game,defender,2,2,1);
            spawn_stack(&s->game,2,2,2,1);
            spawn_stack(&s->game,1,3,4,8);
            spawn_stack(&s->game,defender,4,4,1);
            realmrun_game_refresh_side_fog(&s->game, 1);
        }
        attack_log log = {0,defender};
        realmrun_ai_config cfg = {0};
        cfg.difficulty = 2;
        cfg.on_attack = log_attack; cfg.on_attack_ctx = &log;
        realmrun_ai_report ra, rb;
        /* defender 1 is friendly: the first FOREIGN stack is side 2. */
        if (defender == 1) log.defender = 2;
        CHECK(realmrun_ai_take_turn(&a->game,1,&cfg,&a->game.rng,&ra) == REALMRUN_OK);
        cfg.on_attack = NULL;
        CHECK(realmrun_ai_take_turn(&b->game,1,&cfg,&b->game.rng,&rb) == REALMRUN_OK);
        CHECK(log.calls == ra.attacks && log.calls == (defender == 1 ? 1 : 2));
        CHECK(memcmp(&ra,&rb,sizeof(ra)) == 0);
        size_t n; uint8_t *bytes = save(a,&n);
        unchanged(b,bytes,n); free(bytes);
        realmrun_session_free(a); realmrun_session_free(b);
    }
    for (int neutral=0;neutral<2;++neutral) {
        for (int k=0;k<2;++k) {
            realmrun_session *s = k ? b : a;
            CHECK(realmrun_session_init(s,scn,&gc) == REALMRUN_OK);
            realmrun_diplo_declare_war(&s->diplomacy,1,2);
            s->diplomacy.treachery[1][2] = 3;
            spawn_stack(&s->game,1,1,1,8);
            spawn_stack(&s->game,neutral ? 0 : 2,2,2,1);
            realmrun_game_refresh_side_fog(&s->game, 1);
        }
        realmrun_diplo_state expected = a->diplomacy;
        if (!neutral) realmrun_diplo_game_on_attack(&expected,1,2);
        /* T-M6-03e: no disposition recompute has run yet (that is
         * session_end_turn's job), so side 1's cached ire toward side 2 is
         * still the fresh-init 0 -- "low" by realmrun_ai_peace_policy's own
         * threshold -- and the policy offers peace after this successful
         * turn, even though treachery[1][2]=3 was set directly on the state
         * (bypassing the disposition update that would otherwise raise it). */
        realmrun_diplo_offer_peace(&expected,1,2);
        realmrun_ai_report r;
        CHECK(realmrun_session_ai_turn(a,2,NULL,NULL,&r) == REALMRUN_OK);
        CHECK(r.attacks == 1);
        CHECK(a->game.current == 1);
        CHECK(memcmp(&expected,&a->diplomacy,sizeof(expected)) == 0);
        CHECK(a->diplomacy.treachery[1][2] == 3);
        CHECK(a->diplomacy.relation[1][2] == REALMRUN_DIPLO_WAR);
        CHECK(realmrun_session_ai_turn(b,2,NULL,NULL,NULL) == REALMRUN_OK);
        size_t n; uint8_t *bytes = save(a,&n);
        unchanged(b,bytes,n); free(bytes);
        /* Continue same-seed games through several side turns, checking the
         * entire session save (game RNG and diplomacy included) each time. */
        for (int turn=0;turn<6;++turn) {
            CHECK(realmrun_session_end_turn(a) == realmrun_session_end_turn(b));
            realmrun_game_begin_turn(&a->game); realmrun_game_begin_turn(&b->game);
            CHECK(realmrun_session_ai_turn(a,2,NULL,NULL,NULL) == REALMRUN_OK);
            CHECK(realmrun_session_ai_turn(b,2,NULL,NULL,NULL) == REALMRUN_OK);
            bytes = save(a,&n); unchanged(b,bytes,n); free(bytes);
        }
        /* Rejections zero the report and cannot change either state or RNG. */
        bytes = save(a,&n);
        realmrun_path_scratch tiny = {0};
        CHECK(realmrun_session_ai_turn(a,2,NULL,&tiny,&r) == REALMRUN_E_NOMEM);
        CHECK(realmrun_ai_report_actions(&r) == 0);
        unchanged(a,bytes,n); free(bytes);
        ++a->diplomacy.side_count;
        CHECK(realmrun_session_ai_turn(a,2,NULL,NULL,&r) == REALMRUN_E_INVALID);
        CHECK(realmrun_ai_report_actions(&r) == 0);
        --a->diplomacy.side_count;
        a->game.current = 0;
        memset(&r,0x7f,sizeof(r));
        CHECK(realmrun_session_ai_turn(a,2,NULL,NULL,&r) == REALMRUN_E_INVALID);
        CHECK(realmrun_ai_report_actions(&r) == 0);
        realmrun_session_free(a); realmrun_session_free(b);
    }
    realmrun_ai_report r;
    memset(&r,0x7f,sizeof(r));
    CHECK(realmrun_session_ai_turn(NULL,2,NULL,NULL,&r) == REALMRUN_E_INVALID);
    CHECK(realmrun_ai_report_actions(&r) == 0);
    CHECK(realmrun_session_ai_turn(a,2,NULL,NULL,NULL) == REALMRUN_E_INVALID);
    free(a); free(b);
    realmrun_scenario_close(scn); cleanup_fixture(dir);
}

/* T-M6-03e: realmrun_session_ai_turn wires in realmrun_ai_peace_policy only
 * after a successful AI turn. Disposition cache values are set directly (as
 * elsewhere in this file) to make the offer/accept outcome deterministic
 * without depending on the exact FORMATS disposition arithmetic -- this test
 * is about the SESSION WIRING (runs post-success, mutates diplomacy, same-seed
 * sessions stay byte-identical, a rejected call never touches diplomacy), not
 * the policy's own threshold math (covered in tests/test_ai.c). */
static void test_peace_session(void)
{
    char dir[1024];
    const city_spec cs[] = {{"Home",0,0,0,1},{"Other",2,2,0,2}};
    const int active[] = {1,2};
    realmrun_scenario *scn = open_fixture(dir,4,4,4,cs,2,active,2);
    realmrun_game_config gc = cfg_seed(5);
    realmrun_session *a = calloc(1,sizeof(*a)), *b = calloc(1,sizeof(*b));

    for (int k=0;k<2;++k) {
        realmrun_session *s = k ? b : a;
        CHECK(realmrun_session_init(s,scn,&gc) == REALMRUN_OK);
        realmrun_diplo_declare_war(&s->diplomacy,1,2);
        s->diplomacy.disp[1][2] = 5; /* low ire: side 1 offers side 2 peace */
        spawn_stack(&s->game,1,0,0,1);
        spawn_stack(&s->game,2,2,2,1);
    }

    /* Side 1's turn (difficulty 1: never targets an enemy-owned city, so no
     * attack/movement muddies the diplomacy assertions below). */
    realmrun_ai_report r;
    CHECK(realmrun_session_ai_turn(a,1,NULL,NULL,&r) == REALMRUN_OK);
    CHECK(realmrun_diplo_peace_offer_pending(&a->diplomacy,1,2) == 1);
    CHECK(realmrun_diplo_relation_of(&a->diplomacy,1,2) == REALMRUN_DIPLO_WAR);
    CHECK(realmrun_session_ai_turn(b,1,NULL,NULL,NULL) == REALMRUN_OK);
    size_t n; uint8_t *bytes = save(a,&n);
    unchanged(b,bytes,n); free(bytes);

    /* End the turn (recomputes the cached disposition for every pair) and
     * re-pin side 2's ire toward side 1 low, so side 2 accepts the pending
     * offer on its own turn. */
    CHECK(realmrun_session_end_turn(a) == -1);
    CHECK(realmrun_session_end_turn(b) == -1);
    realmrun_game_begin_turn(&a->game); realmrun_game_begin_turn(&b->game);
    a->diplomacy.disp[2][1] = 5; b->diplomacy.disp[2][1] = 5;
    CHECK(realmrun_session_ai_turn(a,1,NULL,NULL,&r) == REALMRUN_OK);
    CHECK(realmrun_diplo_relation_of(&a->diplomacy,1,2) == REALMRUN_DIPLO_PEACE);
    CHECK(realmrun_diplo_peace_offer_pending(&a->diplomacy,1,2) == 0);
    CHECK(realmrun_diplo_peace_offer_pending(&a->diplomacy,2,1) == 0);
    CHECK(realmrun_session_ai_turn(b,1,NULL,NULL,NULL) == REALMRUN_OK);
    bytes = save(a,&n); unchanged(b,bytes,n); free(bytes);

    /* A rejected call (bad path scratch) leaves diplomacy -- including a
     * freshly pending offer -- fully untouched, exactly like every other
     * AI-turn rejection. */
    CHECK(realmrun_session_end_turn(a) == -1);
    realmrun_game_begin_turn(&a->game);
    CHECK(a->game.current == 1);
    realmrun_diplo_declare_war(&a->diplomacy,1,2);
    a->diplomacy.disp[1][2] = 5;
    bytes = save(a,&n);
    realmrun_path_scratch tiny = {0};
    CHECK(realmrun_session_ai_turn(a,1,NULL,&tiny,&r) == REALMRUN_E_NOMEM);
    CHECK(realmrun_ai_report_actions(&r) == 0);
    unchanged(a,bytes,n);
    free(bytes);

    realmrun_session_free(a); realmrun_session_free(b);
    free(a); free(b);
    realmrun_scenario_close(scn); cleanup_fixture(dir);
}

/* T-M6-04d: optional borrowed campaign attachment on save/load. A synthetic
 * realmrun_campaign (code + episode_count only, as test_savegame.c already
 * does for the RRCP identity check) stands in for a parsed CAMPAIGN.DAT -
 * no game bytes/names/numbers. */
static void test_campaign_session(void)
{
    char dir[1024];
    const city_spec cs[] = {{"Home",0,0,0,1},{"Other",5,5,0,2}};
    const int active[] = {1,2};
    realmrun_scenario *scn = open_fixture(dir,6,6,8,cs,2,active,2);
    realmrun_game_config cfg = cfg_seed(99);

    realmrun_campaign camp; memset(&camp,0,sizeof camp);
    strcpy(camp.code,"DEMO"); camp.episode_count = 3;
    realmrun_campaign_game cg; memset(&cg,0,sizeof cg);
    cg.campaign = &camp; cg.progress.count = 3; cg.progress.current = 1;

    realmrun_session *s = calloc(1,sizeof(*s));
    realmrun_session *sd = calloc(1,sizeof(*sd)); /* never attached: baseline */
    CHECK(realmrun_session_init(s,scn,&cfg) == REALMRUN_OK);
    CHECK(realmrun_session_init(sd,scn,&cfg) == REALMRUN_OK);

    /* Detached (default) save is byte-identical to before this feature. */
    size_t n0, nd0;
    uint8_t *b0 = save(s,&n0);
    unchanged(sd,b0,n0);
    free(b0);

    /* Attach then detach again: still byte-identical (NULL fully opts out). */
    realmrun_session_attach_campaign(s,&cg);
    realmrun_session_attach_campaign(s,NULL);
    b0 = save(s,&n0);
    unchanged(sd,b0,n0);
    free(b0);
    realmrun_session_attach_campaign(NULL,&cg); /* NULL session: no-op, no crash */

    /* Attached: save grows (carries the CAMPAIGN section) and round-trips. */
    cg.carry.hero_count = 1;
    cg.carry.heroes[0] = (realmrun_campaign_carry_hero){
        .name = "Scout", .side = 1, .xp = 125, .level = 2, .ap_granted_level = 2,
        .items = {.slots = {{.name = "Ring", .id = "ring", .value = 17,
                             .occupied = 1, .itm_index = -1}}, .count = 1}
    };
    cg.carry.treasury[1] = 437;
    cg.carry.reward_boxes[0] = 2;
    cg.carry.reward_boxes[REALMRUN_CAMPAIGN_REWARD_BOXES - 1] = 257;
    realmrun_session_attach_campaign(s,&cg);
    size_t n1; uint8_t *b1 = save(s,&n1);
    CHECK(n1 > n0);

    realmrun_session *loaded = calloc(1,sizeof(*loaded));
    realmrun_campaign_game cg_dst; memset(&cg_dst,0,sizeof cg_dst);
    cg_dst.campaign = &camp; /* same identity as `camp`, zero progress */
    realmrun_session_attach_campaign(loaded,&cg_dst);
    CHECK(realmrun_session_load(loaded,b1,n1,s->game.map,&cfg,NULL) == REALMRUN_OK);
    CHECK(loaded->campaign == &cg_dst); /* attachment kept across a load */
    CHECK(cg_dst.progress.count == 3 && cg_dst.progress.current == 1);
    CHECK(cg_dst.carry.hero_count == 1);
    const realmrun_campaign_carry_hero *hero = &cg_dst.carry.heroes[0];
    CHECK(hero->xp == 125 && hero->items.count == 1);
    CHECK(hero->items.slots[0].occupied == 1 && hero->items.slots[0].value == 17);
    CHECK(strcmp(hero->items.slots[0].id, "ring") == 0);
    CHECK(memcmp(cg_dst.carry.treasury, cg.carry.treasury, sizeof cg.carry.treasury) == 0);
    CHECK(memcmp(cg_dst.carry.reward_boxes, cg.carry.reward_boxes, sizeof cg.carry.reward_boxes) == 0);
    unchanged(loaded,b1,n1); /* re-save reproduces the same bytes */

    /* Identity mismatch: rejected, and atomically (nothing on `loaded2`
     * changes, including the mismatched campaign's own progress). */
    realmrun_campaign camp_wrong; memset(&camp_wrong,0,sizeof camp_wrong);
    strcpy(camp_wrong.code,"OTHR"); camp_wrong.episode_count = 3;
    realmrun_campaign_game cg_wrong; memset(&cg_wrong,0,sizeof cg_wrong);
    cg_wrong.campaign = &camp_wrong; cg_wrong.progress.count = 3;
    cg_wrong.progress.current = 2;
    realmrun_session *loaded2 = calloc(1,sizeof(*loaded2));
    CHECK(realmrun_session_init(loaded2,scn,&cfg) == REALMRUN_OK);
    realmrun_session_attach_campaign(loaded2,&cg_wrong);
    size_t n2; uint8_t *before2 = save(loaded2,&n2);
    CHECK(realmrun_session_load(loaded2,b1,n1,s->game.map,&cfg,NULL) == REALMRUN_E_INVALID);
    unchanged(loaded2,before2,n2);
    CHECK(loaded2->campaign == &cg_wrong);
    CHECK(cg_wrong.progress.count == 3 && cg_wrong.progress.current == 2);
    free(before2);
    realmrun_session_free(loaded2); free(loaded2);

    /* A CAMPAIGN section with nothing attached is rejected (own choice: never
     * silently drop progress), atomically. */
    realmrun_session *loaded3 = calloc(1,sizeof(*loaded3));
    CHECK(realmrun_session_init(loaded3,scn,&cfg) == REALMRUN_OK);
    size_t n3; uint8_t *before3 = save(loaded3,&n3);
    CHECK(realmrun_session_load(loaded3,b1,n1,s->game.map,&cfg,NULL) == REALMRUN_E_INVALID);
    unchanged(loaded3,before3,n3);
    CHECK(loaded3->campaign == NULL);
    free(before3);
    realmrun_session_free(loaded3); free(loaded3);
    free(b1);

    /* A save with NO CAMPAIGN section leaves an attached campaign's own
     * progress untouched. */
    uint8_t *bnc = save(sd,&nd0);
    realmrun_session *loaded4 = calloc(1,sizeof(*loaded4));
    realmrun_campaign_game cg4; memset(&cg4,0,sizeof cg4);
    cg4.campaign = &camp; cg4.progress.count = 3; cg4.progress.current = 2;
    realmrun_session_attach_campaign(loaded4,&cg4);
    CHECK(realmrun_session_load(loaded4,bnc,nd0,s->game.map,&cfg,NULL) == REALMRUN_OK);
    CHECK(loaded4->campaign == &cg4);
    CHECK(cg4.progress.count == 3 && cg4.progress.current == 2);
    free(bnc);
    realmrun_session_free(loaded4); free(loaded4);

    realmrun_session_free(s); realmrun_session_free(sd); realmrun_session_free(loaded);
    free(s); free(sd); free(loaded);
    realmrun_scenario_close(scn); cleanup_fixture(dir);
}

static int patch_rrsv_game_current(uint8_t *blob, size_t len, int32_t new_cur, int set_side2_active)
{
    if (!blob || len < 8 || memcmp(blob, "RRSV", 4) != 0) return 0;
    unsigned count = (unsigned)blob[6] | ((unsigned)blob[7] << 8);
    if (count > (len - 8) / 42) return 0;
    for (unsigned i = 0; i < count; ++i) {
        uint8_t *sec = blob + 8 + (size_t)i * 42;
        unsigned type = (unsigned)sec[0] | ((unsigned)sec[1] << 8);
        if (type != REALMRUN_SAVEGAME_SEC_GAME) continue;
        uint32_t off = (uint32_t)sec[2] | ((uint32_t)sec[3] << 8) |
                       ((uint32_t)sec[4] << 16) | ((uint32_t)sec[5] << 24);
        uint32_t slen = (uint32_t)sec[6] | ((uint32_t)sec[7] << 8) |
                        ((uint32_t)sec[8] << 16) | ((uint32_t)sec[9] << 24);
        if (off > len || slen > len - off || slen < 16 + 3 * 15) return 0;
        uint32_t cur = (uint32_t)new_cur;
        for (unsigned j = 0; j < 4; ++j)
            blob[off + 12 + j] = (uint8_t)(cur >> (8 * j));
        if (set_side2_active) blob[off + 16 + 2 * 15] = 1;
        realmrun_sha256 d;
        realmrun_sha256_compute(blob + off, slen, &d);
        memcpy(sec + 10, d.bytes, sizeof d.bytes);
        return 1;
    }
    return 0;
}

/* T-M4-06 slice 1: optional borrowed seats attachment on session: turn-begin
 * hook, resign (cities razed to neutral level-0 ruins, stacks removed, last
 * human eliminated -> defeat), save/load roundtrip, and old-save compatibility. */
static void test_seats_session(void)
{
    char dir[1024];
    const city_spec cs[] = {{"Cap1", 1, 2, 10, 1}, {"Cap2", 4, 3, 10, 2}, {"Cap3", 5, 5, 10, 3}};
    const int active[] = {1, 2, 3};
    realmrun_scenario *scn = open_fixture(dir, 6, 6, 8, cs, 3, active, 3);
    realmrun_game_config cfg = cfg_seed(77);

    realmrun_session *s = calloc(1, sizeof(*s));
    realmrun_session *sd = calloc(1, sizeof(*sd));
    CHECK(realmrun_session_init(s, scn, &cfg) == REALMRUN_OK);
    CHECK(realmrun_session_init(sd, scn, &cfg) == REALMRUN_OK);

    /* Detached save is byte-identical to baseline */
    size_t n0 = 0;
    uint8_t *b0 = save(s, &n0);
    unchanged(sd, b0, n0);

    realmrun_seats seats;
    realmrun_seats_init(&seats, s->game.side_count);
    realmrun_seats_set_hotseat(&seats, 1);
    CHECK(realmrun_seats_assign_human(&seats, 1, "P1", 1, REALMRUN_INSTANCE_KMT) == REALMRUN_OK);
    CHECK(realmrun_seats_set_ai(&seats, 2, REALMRUN_AI_KNIGHT) == REALMRUN_OK);
    CHECK(realmrun_seats_assign_human(&seats, 3, "P2", 3, REALMRUN_INSTANCE_KMT) == REALMRUN_OK);

    realmrun_session_attach_seats(s, &seats);
    CHECK(s->seats == &seats);
    /* Slot 0 (neutral) and inactive scenario slots 4..7 are synced to UNUSED */
    CHECK(seats.sides[0].type == REALMRUN_SIDE_UNUSED);
    for (int i = 4; i < s->game.side_count; i++)
        CHECK(seats.sides[i].type == REALMRUN_SIDE_UNUSED);

    /* A 4-entry seat table (side_count < 8) with 1-based side indices 1..3
     * also maps 1:1 without marking side 3 eliminated */
    realmrun_seats seats_short;
    realmrun_seats_init(&seats_short, 4);
    realmrun_seats_set_hotseat(&seats_short, 1);
    CHECK(realmrun_seats_assign_human(&seats_short, 1, "P1", 1, REALMRUN_INSTANCE_KMT) == REALMRUN_OK);
    CHECK(realmrun_seats_set_ai(&seats_short, 2, REALMRUN_AI_KNIGHT) == REALMRUN_OK);
    CHECK(realmrun_seats_assign_human(&seats_short, 3, "P2", 3, REALMRUN_INSTANCE_KMT) == REALMRUN_OK);
    realmrun_session_attach_seats(sd, &seats_short);
    CHECK(seats_short.sides[0].type == REALMRUN_SIDE_UNUSED);
    CHECK(seats_short.sides[1].eliminated == 0);
    CHECK(seats_short.sides[3].eliminated == 0);
    realmrun_session_attach_seats(sd, NULL);

    /* Sync capitals and begin turn 1 for side 1 */
    CHECK(realmrun_session_begin_turn(s) == REALMRUN_OK);
    CHECK(realmrun_seats_active(&seats) == 1);
    CHECK(realmrun_seats_banner_up(&seats) == 1);
    uint16_t cx = 0, cy = 0;
    realmrun_seats_camera_target(&seats, &cx, &cy);
    CHECK(cx == 1 && cy == 2);

    /* Save with seats attached grows and round-trips into a fresh session */
    size_t n1 = 0;
    uint8_t *b1 = save(s, &n1);
    CHECK(n1 > n0);

    realmrun_session *loaded = calloc(1, sizeof(*loaded));
    realmrun_seats loaded_seats;
    realmrun_seats_init(&loaded_seats, 1);
    realmrun_session_attach_seats(loaded, &loaded_seats);
    CHECK(realmrun_session_load(loaded, b1, n1, s->game.map, &cfg, NULL) == REALMRUN_OK);
    CHECK(loaded->seats == &loaded_seats);
    CHECK(loaded_seats.hotseat_mode == 1);
    CHECK(loaded_seats.sides[1].type == REALMRUN_SIDE_HUMAN);
    CHECK(loaded_seats.sides[3].type == REALMRUN_SIDE_HUMAN);
    unchanged(loaded, b1, n1);

    /* Cross-validation: a SEC_SEATS section whose active seat or turn disagrees
     * with SEC_GAME is rejected atomically by realmrun_session_load */
    {
        realmrun_seats orig_seats = s->seats ? *s->seats : (realmrun_seats){0};
        s->seats->active = 3; /* disagrees with s->game.current == 1 */
        size_t n_bad = 0;
        uint8_t *b_bad = save(s, &n_bad);
        *s->seats = orig_seats;

        realmrun_seats snap = loaded_seats;
        CHECK(realmrun_session_load(loaded, b_bad, n_bad, s->game.map, &cfg, NULL) ==
              REALMRUN_E_INVALID);
        CHECK(memcmp(&loaded_seats, &snap, sizeof(snap)) == 0);
        free(b_bad);
    }

    /* Old save (b0, no SEATS section) loads cleanly when seats are attached,
     * resyncing loaded_seats from the loaded game instead of leaving stale state */
    loaded_seats.turn = 99;
    loaded_seats.sides[1].eliminated = 1;
    loaded_seats.sides[1].instance = REALMRUN_INSTANCE_NONE;
    loaded_seats.active = 3;
    CHECK(realmrun_session_load(loaded, b0, n0, s->game.map, &cfg, NULL) == REALMRUN_OK);
    CHECK(loaded_seats.turn == (int)loaded->game.turn);
    CHECK(loaded_seats.sides[1].eliminated == 0);
    CHECK(loaded_seats.sides[1].instance == REALMRUN_INSTANCE_KMT);
    CHECK(loaded_seats.active == 1);
    CHECK(loaded_seats.sides[1].capital_x == 1 && loaded_seats.sides[1].capital_y == 2);

    /* Finding 4: loading b0 (no SEC_SEATS) into a session with blank seats
     * (side_count=1, side_count=8 all-AI, prefill slot-0 human, or eliminated
     * controller seat) grows side_count, ensures a live human, and restores
     * controller PAUSED state so claim_active works */
    {
        realmrun_seats s1;
        realmrun_seats_init(&s1, 1);
        realmrun_session_attach_seats(loaded, &s1);
        CHECK(realmrun_session_load(loaded, b0, n0, s->game.map, &cfg, NULL) == REALMRUN_OK);
        CHECK(s1.side_count == loaded->game.side_count);
        CHECK(s1.sides[1].type == REALMRUN_SIDE_HUMAN);
        CHECK(s1.active == 1 && s1.phase == REALMRUN_HOTSEAT_PHASE_BANNER);

        realmrun_seats sp;
        realmrun_seats_init(&sp, 8);
        realmrun_seats_prefill(&sp, REALMRUN_AI_KNIGHT);
        realmrun_session_attach_seats(loaded, &sp);
        CHECK(realmrun_session_load(loaded, b0, n0, s->game.map, &cfg, NULL) == REALMRUN_OK);
        CHECK(sp.sides[0].type == REALMRUN_SIDE_UNUSED);
        CHECK(sp.sides[1].type == REALMRUN_SIDE_HUMAN);
        CHECK(sp.active == 1);

        /* Previously eliminated controller seat on side 1 becomes PAUSED on resync */
        CHECK(realmrun_seats_pad_added(&sp, 10, "G1", "S1", NULL) == REALMRUN_OK);
        CHECK(realmrun_seats_bind(&sp, 1, REALMRUN_DEV_CONTROLLER, 10, "G1", "S1") == REALMRUN_OK);
        sp.sides[1].eliminated = 1;
        sp.sides[1].instance = REALMRUN_INSTANCE_NONE;
        sp.sides[1].state = REALMRUN_SEAT_READY;
        CHECK(realmrun_session_load(loaded, b0, n0, s->game.map, &cfg, NULL) == REALMRUN_OK);
        CHECK(sp.sides[1].eliminated == 0);
        CHECK(realmrun_seats_is_paused(&sp) == 1);
        CHECK(realmrun_seats_claim_active(&sp, 10) == REALMRUN_OK);
        CHECK(realmrun_seats_is_paused(&sp) == 0);

        realmrun_session_attach_seats(loaded, &loaded_seats);
        CHECK(realmrun_session_load(loaded, b1, n1, s->game.map, &cfg, NULL) == REALMRUN_OK);
    }

    /* Finding 7: SEC_SEATS with side_count < active game side is rejected */
    {
        realmrun_seats orig_seats = *s->seats;
        s->seats->side_count = 2; /* side 3 is active in s->game */
        size_t n_short = 0;
        uint8_t *b_short = save(s, &n_short);
        *s->seats = orig_seats;
        CHECK(realmrun_session_load(loaded, b_short, n_short, s->game.map, &cfg, NULL) ==
              REALMRUN_E_INVALID);
        free(b_short);
    }

    /* Finding 1: normal realmrun_session_end_turn keeps seats synced with game
     * across human -> AI -> human -> round wrap, and every step round-trips */
    {
        CHECK(realmrun_session_end_turn(s) == -1);
        CHECK(s->game.current == 2);
        CHECK(seats.phase == REALMRUN_HOTSEAT_PHASE_AI && seats.active == -1);
        CHECK(seats.turn == (int)s->game.turn && seats.ai_turns_advanced == 0);
        size_t ns = 0;
        uint8_t *bs = save(s, &ns);
        CHECK(realmrun_session_load(loaded, bs, ns, s->game.map, &cfg, NULL) == REALMRUN_OK);
        unchanged(loaded, bs, ns);
        free(bs);

        CHECK(realmrun_session_end_turn(s) == -1);
        CHECK(s->game.current == 3);
        CHECK(seats.phase == REALMRUN_HOTSEAT_PHASE_BANNER && seats.active == 3);
        CHECK(seats.turn == (int)s->game.turn && seats.ai_turns_advanced == 1);
        bs = save(s, &ns);
        CHECK(realmrun_session_load(loaded, bs, ns, s->game.map, &cfg, NULL) == REALMRUN_OK);
        unchanged(loaded, bs, ns);
        free(bs);

        CHECK(realmrun_session_end_turn(s) == -1);
        CHECK(s->game.current == 1 && s->game.turn == 2);
        CHECK(seats.phase == REALMRUN_HOTSEAT_PHASE_BANNER && seats.active == 1);
        CHECK(seats.turn == 2 && seats.ai_turns_advanced == 1);
        bs = save(s, &ns);
        CHECK(realmrun_session_load(loaded, bs, ns, s->game.map, &cfg, NULL) == REALMRUN_OK);
        unchanged(loaded, bs, ns);
        free(bs);
    }

    /* Spawn a stack for side 1 and resign side 1: city razed to neutral level-0,
     * stack removed, side 1 inactive, seat 1 eliminated, and seats enters AI phase
     * for side 2 (matching s->game.current == 2) so saving and reloading right
     * after resign succeeds and round-trips (Finding 3). */
    int st_idx = spawn_stack(&s->game, 1, 1, 2, 2);
    CHECK(st_idx >= 0);
    s->diplomacy.relation[1][3] = REALMRUN_DIPLO_ALLIED;
    s->diplomacy.relation[3][1] = REALMRUN_DIPLO_ALLIED;
    s->game.cities.cities[2].vector_to = 0;
    CHECK(realmrun_session_resign(s) == REALMRUN_OK);
    CHECK(s->game.sides[1].active == 0);
    CHECK(s->game.cities.cities[0].side == REALMRUN_SIDE_NEUTRAL);
    CHECK(s->game.cities.cities[0].level == 0);
    CHECK(s->game.cities.cities[0].razed == 1);
    CHECK(s->game.cities.cities[2].vector_to == -1);
    CHECK(s->game.stacks.stacks[st_idx].used == 0);
    CHECK(seats.sides[1].eliminated == 1);
    CHECK(!realmrun_seats_is_defeated(&seats));
    CHECK(s->game.current == 2);
    CHECK(seats.phase == REALMRUN_HOTSEAT_PHASE_AI);
    CHECK(realmrun_seats_active(&seats) == -1);
    CHECK(seats.ai_turns_advanced == 1);

    size_t n_res = 0;
    uint8_t *b_res = save(s, &n_res);
    CHECK(realmrun_session_load(loaded, b_res, n_res, s->game.map, &cfg, NULL) == REALMRUN_OK);
    CHECK(loaded->game.current == 2);
    CHECK(loaded_seats.phase == REALMRUN_HOTSEAT_PHASE_AI);
    CHECK(realmrun_seats_active(&loaded_seats) == -1);
    unchanged(loaded, b_res, n_res);
    free(b_res);

    /* Advance past AI side 2 to human side 3, then resign last human side 3 -> defeat state */
    CHECK(realmrun_session_end_turn(s) == -1);
    CHECK(s->game.current == 3);
    CHECK(realmrun_seats_active(&seats) == 3);
    CHECK(seats.ai_turns_advanced == 2);
    CHECK(realmrun_session_resign(s) == REALMRUN_OK);
    CHECK(s->game.sides[3].active == 0);
    CHECK(s->game.current == 2);
    CHECK(seats.sides[3].eliminated == 1);
    CHECK(realmrun_seats_is_defeated(&seats) == 1);
    b_res = save(s, &n_res);
    CHECK(realmrun_session_load(loaded, b_res, n_res, s->game.map, &cfg, NULL) == REALMRUN_OK);
    unchanged(loaded, b_res, n_res);
    free(b_res);

    /* Finding 2: 2-side human-vs-human resign moves game.current and seats.active
     * to winning side 2 so save->load succeeds and round-trips */
    {
        char dir2[1024];
        const city_spec cs2[] = {{"C1", 1, 1, 0, 1}, {"C2", 4, 4, 0, 2}};
        const int act2[] = {1, 2};
        realmrun_scenario *scn2 = open_fixture(dir2, 6, 6, 8, cs2, 2, act2, 2);
        realmrun_session *s2 = calloc(1, sizeof(*s2));
        CHECK(realmrun_session_init(s2, scn2, &cfg) == REALMRUN_OK);
        realmrun_seats st2;
        realmrun_seats_init(&st2, 8);
        CHECK(realmrun_seats_assign_human(&st2, 1, "H1", 1, REALMRUN_INSTANCE_KMT) == REALMRUN_OK);
        CHECK(realmrun_seats_assign_human(&st2, 2, "H2", 2, REALMRUN_INSTANCE_KMT) == REALMRUN_OK);
        realmrun_session_attach_seats(s2, &st2);
        CHECK(realmrun_session_resign(s2) == REALMRUN_OK);
        CHECK(s2->game.current == 2);
        CHECK(st2.active == 2 && st2.phase == REALMRUN_HOTSEAT_PHASE_BANNER);
        size_t n2 = 0;
        uint8_t *b2 = save(s2, &n2);
        CHECK(realmrun_session_load(loaded, b2, n2, s2->game.map, &cfg, NULL) == REALMRUN_OK);
        unchanged(loaded, b2, n2);
        free(b2);
        realmrun_session_free(s2);
        free(s2);
        realmrun_scenario_close(scn2);
        cleanup_fixture(dir2);
    }

    /* Round 3 fixes (fix1, fix2, fix4, fix5) and byte-identical save->load->save
     * round-trips with SEC_SEATS for (a) hotseat 2H+1AI, (b) all-AI, (c) post-defeat */
    {
        realmrun_session *sr = calloc(1, sizeof(*sr));
        CHECK(realmrun_session_init(sr, scn, &cfg) == REALMRUN_OK);

        /* fix1a: 2-pad prefill (0-based sides[0]=P1, sides[1]=P2) maps onto
         * active empire sides 1 and 2 in order without dropping Player 1 */
        realmrun_seats sp2;
        realmrun_seats_init(&sp2, 8);
        CHECK(realmrun_seats_pad_added(&sp2, 10, "PAD-G1", "PAD-S1", NULL) == REALMRUN_OK);
        CHECK(realmrun_seats_pad_added(&sp2, 11, "PAD-G2", "PAD-S2", NULL) == REALMRUN_OK);
        realmrun_seats_prefill(&sp2, REALMRUN_AI_LORD);
        CHECK(sp2.sides[0].type == REALMRUN_SIDE_HUMAN && sp2.sides[0].player == 1);
        CHECK(sp2.sides[1].type == REALMRUN_SIDE_HUMAN && sp2.sides[1].player == 2);
        realmrun_session_attach_seats(sr, &sp2);
        CHECK(sp2.sides[0].type == REALMRUN_SIDE_UNUSED);
        CHECK(sp2.sides[1].type == REALMRUN_SIDE_HUMAN);
        CHECK(sp2.sides[1].player == 1 && sp2.sides[1].instance == 10);
        CHECK(sp2.sides[2].type == REALMRUN_SIDE_HUMAN);
        CHECK(sp2.sides[2].player == 2 && sp2.sides[2].instance == 11);
        CHECK(sp2.sides[3].type == REALMRUN_SIDE_AI && sp2.sides[3].ai_level == REALMRUN_AI_LORD);
        CHECK(sp2.active == 1 && sp2.phase == REALMRUN_HOTSEAT_PHASE_BANNER && sp2.defeat == 0);

        /* fix1b: human configured on an inactive scenario side (side 5) is moved
         * to the next free active side (side 1) and never marked eliminated / DEFEAT */
        realmrun_seats sinact;
        realmrun_seats_init(&sinact, 8);
        CHECK(realmrun_seats_assign_human(&sinact, 5, "Solo", 5, REALMRUN_INSTANCE_KMT) == REALMRUN_OK);
        realmrun_session_attach_seats(sr, &sinact);
        CHECK(sinact.sides[5].type == REALMRUN_SIDE_UNUSED && sinact.sides[5].eliminated == 0);
        CHECK(sinact.sides[1].type == REALMRUN_SIDE_HUMAN && sinact.sides[1].eliminated == 0);
        CHECK(strcmp(sinact.sides[1].player_name, "Solo") == 0);
        CHECK(sinact.defeat == 0 && sinact.phase == REALMRUN_HOTSEAT_PHASE_BANNER && sinact.active == 1);

        /* fix2: re-attaching a seats struct with stale eliminated/defeat flags
         * clears them for active game sides so save->load succeeds and round-trips */
        sinact.sides[1].eliminated = 1;
        sinact.sides[2].eliminated = 1;
        sinact.defeat = 1;
        sinact.phase = REALMRUN_HOTSEAT_PHASE_DEFEAT;
        sinact.active = -1;
        realmrun_session_attach_seats(sr, &sinact);
        CHECK(sinact.defeat == 0);
        CHECK(sinact.sides[1].eliminated == 0 && sinact.sides[2].eliminated == 0);
        CHECK(sinact.active == 1 && sinact.phase == REALMRUN_HOTSEAT_PHASE_BANNER);
        size_t nr = 0;
        uint8_t *br = save(sr, &nr);
        CHECK(realmrun_session_load(loaded, br, nr, sr->game.map, &cfg, NULL) == REALMRUN_OK);
        unchanged(loaded, br, nr);
        free(br);

        /* fix4: realmrun_seats_claim on an attached session skips neutral slot 0
         * (REALMRUN_SIDE_UNUSED) and claims active AI side 2 */
        CHECK(realmrun_seats_pad_added(&sinact, 25, "CLAIM-G", "CLAIM-S", NULL) == REALMRUN_OK);
        int claimed = -1;
        CHECK(realmrun_seats_claim(&sinact, 25, &claimed) == REALMRUN_OK);
        CHECK(claimed == 2);
        CHECK(sinact.sides[0].type == REALMRUN_SIDE_UNUSED);
        CHECK(sinact.sides[2].type == REALMRUN_SIDE_HUMAN && sinact.sides[2].instance == 25);
        br = save(sr, &nr);
        CHECK(realmrun_session_load(loaded, br, nr, sr->game.map, &cfg, NULL) == REALMRUN_OK);
        unchanged(loaded, br, nr);
        free(br);

        /* (a) save->load->save byte-identical round-trip for hotseat 2 humans + 1 AI,
         * including when has_capital == 0 on a side that owns a city in SEC_GAME (fix5) */
        sinact.sides[2].has_capital = 0;
        sinact.sides[2].capital_x = 0;
        sinact.sides[2].capital_y = 0;
        br = save(sr, &nr);
        CHECK(realmrun_session_load(loaded, br, nr, sr->game.map, &cfg, NULL) == REALMRUN_OK);
        CHECK(loaded_seats.sides[2].has_capital == 0);
        unchanged(loaded, br, nr);
        free(br);

        /* (b) save->load->save byte-identical round-trip for all-AI session with SEC_SEATS */
        realmrun_seats sai;
        realmrun_seats_init(&sai, 8);
        realmrun_session_attach_seats(sr, &sai);
        CHECK(realmrun_seats_human_count(&sai) == 0);
        CHECK(sai.sides[0].type == REALMRUN_SIDE_UNUSED);
        CHECK(sai.sides[1].type == REALMRUN_SIDE_AI);
        CHECK(sai.sides[2].type == REALMRUN_SIDE_AI);
        CHECK(sai.sides[3].type == REALMRUN_SIDE_AI);
        CHECK(sai.phase == REALMRUN_HOTSEAT_PHASE_AI && sai.active == -1 && sai.turn == 1);
        br = save(sr, &nr);
        CHECK(realmrun_session_load(loaded, br, nr, sr->game.map, &cfg, NULL) == REALMRUN_OK);
        CHECK(loaded_seats.phase == REALMRUN_HOTSEAT_PHASE_AI && loaded_seats.active == -1);
        unchanged(loaded, br, nr);
        free(br);

        /* fix5: session_validate_seats_with_game rejects DEFEAT when human_count == 0
         * and rejects DEFEAT when seats.turn != game.turn */
        sai.phase = REALMRUN_HOTSEAT_PHASE_DEFEAT;
        sai.defeat = 1;
        br = save(sr, &nr);
        CHECK(realmrun_session_load(loaded, br, nr, sr->game.map, &cfg, NULL) == REALMRUN_E_INVALID);
        free(br);

        /* (c) save->load->save byte-identical round-trip for post-defeat state,
         * and rejection when seats.turn != game.turn in DEFEAT (fix5) */
        CHECK(realmrun_seats_assign_human(&sinact, 1, "LastH", 1, REALMRUN_INSTANCE_KMT) == REALMRUN_OK);
        CHECK(realmrun_seats_set_ai(&sinact, 2, REALMRUN_AI_KNIGHT) == REALMRUN_OK);
        CHECK(realmrun_seats_set_ai(&sinact, 3, REALMRUN_AI_KNIGHT) == REALMRUN_OK);
        realmrun_session_attach_seats(sr, &sinact);
        CHECK(realmrun_session_resign(sr) == REALMRUN_OK);
        CHECK(sinact.phase == REALMRUN_HOTSEAT_PHASE_DEFEAT && sinact.defeat == 1);
        br = save(sr, &nr);
        CHECK(realmrun_session_load(loaded, br, nr, sr->game.map, &cfg, NULL) == REALMRUN_OK);
        CHECK(loaded_seats.phase == REALMRUN_HOTSEAT_PHASE_DEFEAT && loaded_seats.defeat == 1);
        unchanged(loaded, br, nr);
        free(br);

        sinact.turn = (int)sr->game.turn + 1;
        br = save(sr, &nr);
        CHECK(realmrun_session_load(loaded, br, nr, sr->game.map, &cfg, NULL) == REALMRUN_E_INVALID);
        free(br);

        realmrun_session_free(sr);
        free(sr);
    }

    /* Round 4 fixes (Findings 1, 2, 4, 5, 6) + save->load->save byte identity for
     * DEFEAT (including current == -1), PHASE_AI on non-lowest AI side, and eliminated AI side */
    {
        /* Finding 1 & eliminated AI side byte-identity:
         * AI side 2 loses its city and is eliminated at end_turn; seats.sides[2].eliminated == 1
         * survives session save->load->save byte-identically, and a corrupt SEC_SEATS with
         * sides[2].eliminated == 0 on inactive game side 2 is rejected */
        realmrun_session *s_el = calloc(1, sizeof(*s_el));
        CHECK(realmrun_session_init(s_el, scn, &cfg) == REALMRUN_OK);
        realmrun_seats st_el;
        realmrun_seats_init(&st_el, 8);
        CHECK(realmrun_seats_assign_human(&st_el, 1, "H1", 1, REALMRUN_INSTANCE_KMT) == REALMRUN_OK);
        CHECK(realmrun_seats_set_ai(&st_el, 2, REALMRUN_AI_LORD) == REALMRUN_OK);
        CHECK(realmrun_seats_set_ai(&st_el, 3, REALMRUN_AI_WARLORD) == REALMRUN_OK);
        realmrun_session_attach_seats(s_el, &st_el);
        /* Raze AI side 2's city so end_turn eliminates side 2 */
        for (int ci = 0; ci < s_el->game.cities.count; ci++) {
            if (s_el->game.cities.cities[ci].side == 2)
                realmrun_city_capture(&s_el->game.cities.cities[ci], REALMRUN_SIDE_NEUTRAL);
        }
        CHECK(realmrun_session_end_turn(s_el) == -1);
        CHECK(s_el->game.sides[2].active == 0);
        CHECK(st_el.sides[2].type == REALMRUN_SIDE_AI && st_el.sides[2].eliminated == 1);
        CHECK(s_el->game.current == 3 && st_el.phase == REALMRUN_HOTSEAT_PHASE_AI && st_el.ai_side == 3);
        size_t n_el = 0;
        uint8_t *b_el = save(s_el, &n_el);
        CHECK(realmrun_session_load(loaded, b_el, n_el, s_el->game.map, &cfg, NULL) == REALMRUN_OK);
        CHECK(loaded_seats.sides[2].type == REALMRUN_SIDE_AI && loaded_seats.sides[2].eliminated == 1);
        CHECK(loaded_seats.phase == REALMRUN_HOTSEAT_PHASE_AI && loaded_seats.ai_side == 3);
        unchanged(loaded, b_el, n_el);
        free(b_el);

        /* Corrupt SEC_SEATS with non-eliminated AI on inactive game side 2 is rejected */
        st_el.sides[2].eliminated = 0;
        b_el = save(s_el, &n_el);
        st_el.sides[2].eliminated = 1;
        CHECK(realmrun_session_load(loaded, b_el, n_el, s_el->game.map, &cfg, NULL) == REALMRUN_E_INVALID);
        free(b_el);
        realmrun_session_free(s_el);
        free(s_el);

        /* Finding 5 & PHASE_AI on non-lowest live AI side byte-identity:
         * Side 1 = live AI, Side 2 = live Human, Side 3 = live AI, current == 3 (PHASE_AI, ai_side == 3).
         * save->load->save is byte-identical, loaded_seats.ai_side == 3, and ai_side != game.current is rejected */
        realmrun_session *s_ai3 = calloc(1, sizeof(*s_ai3));
        CHECK(realmrun_session_init(s_ai3, scn, &cfg) == REALMRUN_OK);
        realmrun_seats st_ai3;
        realmrun_seats_init(&st_ai3, 8);
        CHECK(realmrun_seats_set_ai(&st_ai3, 1, REALMRUN_AI_KNIGHT) == REALMRUN_OK);
        CHECK(realmrun_seats_assign_human(&st_ai3, 2, "H2", 2, REALMRUN_INSTANCE_KMT) == REALMRUN_OK);
        CHECK(realmrun_seats_set_ai(&st_ai3, 3, REALMRUN_AI_WARLORD) == REALMRUN_OK);
        realmrun_session_attach_seats(s_ai3, &st_ai3);
        CHECK(s_ai3->game.current == 1 && st_ai3.phase == REALMRUN_HOTSEAT_PHASE_AI && st_ai3.ai_side == 1);
        CHECK(realmrun_session_end_turn(s_ai3) == -1);
        CHECK(s_ai3->game.current == 2 && st_ai3.active == 2);
        CHECK(realmrun_session_end_turn(s_ai3) == -1);
        CHECK(s_ai3->game.current == 3 && st_ai3.phase == REALMRUN_HOTSEAT_PHASE_AI && st_ai3.ai_side == 3);
        CHECK(st_ai3.sides[1].type == REALMRUN_SIDE_AI && st_ai3.sides[1].eliminated == 0);
        size_t n_ai3 = 0;
        uint8_t *b_ai3 = save(s_ai3, &n_ai3);
        CHECK(realmrun_session_load(loaded, b_ai3, n_ai3, s_ai3->game.map, &cfg, NULL) == REALMRUN_OK);
        CHECK(loaded_seats.phase == REALMRUN_HOTSEAT_PHASE_AI && loaded_seats.ai_side == 3);
        unchanged(loaded, b_ai3, n_ai3);
        free(b_ai3);

        /* Corrupt ai_side == 1 while game.current == 3 is rejected by session_load */
        st_ai3.ai_side = 1;
        b_ai3 = save(s_ai3, &n_ai3);
        st_ai3.ai_side = 3;
        CHECK(realmrun_session_load(loaded, b_ai3, n_ai3, s_ai3->game.map, &cfg, NULL) == REALMRUN_E_INVALID);
        free(b_ai3);

        /* Finding 4: attached seat mutations during PHASE_AI, active play, and DEFEAT */
        /* During PHASE_AI (ai_side == 3), mutating acting side 3 to human/unused is rejected,
         * while claim skips side 3 and claims non-acting live AI side 1 */
        st_ai3.sides[3].allow_unused = 1;
        CHECK(realmrun_seats_set_human(&st_ai3, 3) == REALMRUN_E_INVALID);
        CHECK(realmrun_seats_assign_human(&st_ai3, 3, "Bad", 3, REALMRUN_INSTANCE_KMT) == REALMRUN_E_INVALID);
        CHECK(realmrun_seats_set_unused(&st_ai3, 3) == REALMRUN_E_INVALID);
        CHECK(realmrun_seats_activate(&st_ai3, 2) == REALMRUN_E_INVALID);
        CHECK(realmrun_seats_pad_added(&st_ai3, 40, "G40", "S40", NULL) == REALMRUN_OK);
        int cside = -1;
        CHECK(realmrun_seats_claim(&st_ai3, 40, &cside) == REALMRUN_OK);
        CHECK(cside == 1 && st_ai3.ai_side == 3 && st_ai3.phase == REALMRUN_HOTSEAT_PHASE_AI);
        b_ai3 = save(s_ai3, &n_ai3);
        CHECK(realmrun_session_load(loaded, b_ai3, n_ai3, s_ai3->game.map, &cfg, NULL) == REALMRUN_OK);
        unchanged(loaded, b_ai3, n_ai3);
        free(b_ai3);

        /* Advance to human side 1 (Turn 2): attached mutations on neutral slot 0,
         * inactive slot 4, or set_unused on active side 1 are rejected; set_ai on
         * active side 1 transitions to PHASE_AI (ai_side == 1) and saves/loads cleanly */
        CHECK(realmrun_session_end_turn(s_ai3) == -1);
        CHECK(s_ai3->game.current == 1 && st_ai3.active == 1);
        st_ai3.sides[1].allow_unused = 1;
        CHECK(realmrun_seats_set_unused(&st_ai3, 1) == REALMRUN_E_INVALID);
        CHECK(realmrun_seats_set_human(&st_ai3, 0) == REALMRUN_E_INVALID);
        CHECK(realmrun_seats_assign_human(&st_ai3, 4, "Inact", 4, REALMRUN_INSTANCE_KMT) == REALMRUN_E_INVALID);
        CHECK(realmrun_seats_set_ai(&st_ai3, 4, REALMRUN_AI_KNIGHT) == REALMRUN_E_INVALID);
        CHECK(realmrun_seats_activate(&st_ai3, 2) == REALMRUN_E_INVALID);
        CHECK(realmrun_seats_activate(&st_ai3, -1) == REALMRUN_E_INVALID);
        CHECK(realmrun_seats_set_ai(&st_ai3, 1, REALMRUN_AI_LORD) == REALMRUN_OK);
        CHECK(st_ai3.phase == REALMRUN_HOTSEAT_PHASE_AI && st_ai3.active == -1 && st_ai3.ai_side == 1);
        b_ai3 = save(s_ai3, &n_ai3);
        CHECK(realmrun_session_load(loaded, b_ai3, n_ai3, s_ai3->game.map, &cfg, NULL) == REALMRUN_OK);
        unchanged(loaded, b_ai3, n_ai3);
        free(b_ai3);
        realmrun_session_free(s_ai3);
        free(s_ai3);

        /* Finding 2 & Finding 4 in DEFEAT: eliminating/resigning the last active side
         * (leaving 0 active sides and game.current == -1) saves and loads cleanly,
         * save->load->save is byte-identical, and seat mutations in DEFEAT are rejected */
        char dir2[1024];
        const city_spec cs2[] = {{"C1", 1, 1, 0, 1}, {"C2", 4, 4, 0, 2}};
        const int act2[] = {1, 2};
        realmrun_scenario *scn2 = open_fixture(dir2, 6, 6, 8, cs2, 2, act2, 2);
        realmrun_session *s_last = calloc(1, sizeof(*s_last));
        CHECK(realmrun_session_init(s_last, scn2, &cfg) == REALMRUN_OK);
        realmrun_seats st_last;
        realmrun_seats_init(&st_last, 8);
        CHECK(realmrun_seats_assign_human(&st_last, 1, "H1", 1, REALMRUN_INSTANCE_KMT) == REALMRUN_OK);
        CHECK(realmrun_seats_assign_human(&st_last, 2, "H2", 2, REALMRUN_INSTANCE_KMT) == REALMRUN_OK);
        realmrun_session_attach_seats(s_last, &st_last);
        CHECK(realmrun_session_resign(s_last) == REALMRUN_OK);
        CHECK(s_last->game.current == 2 && st_last.active == 2);
        CHECK(realmrun_session_resign(s_last) == REALMRUN_OK);
        CHECK(s_last->game.current == -1);
        CHECK(st_last.phase == REALMRUN_HOTSEAT_PHASE_DEFEAT && st_last.defeat == 1 && st_last.active == -1);
        /* Reject seat mutations while in DEFEAT */
        CHECK(realmrun_seats_set_human(&st_last, 1) == REALMRUN_E_INVALID);
        CHECK(realmrun_seats_assign_human(&st_last, 1, "Revive", 1, REALMRUN_INSTANCE_KMT) == REALMRUN_E_INVALID);
        CHECK(realmrun_seats_set_ai(&st_last, 1, REALMRUN_AI_KNIGHT) == REALMRUN_E_INVALID);
        st_last.sides[1].allow_unused = 1;
        CHECK(realmrun_seats_set_unused(&st_last, 1) == REALMRUN_E_INVALID);
        size_t n_last = 0;
        uint8_t *b_last = save(s_last, &n_last);
        CHECK(realmrun_session_load(loaded, b_last, n_last, s_last->game.map, &cfg, NULL) == REALMRUN_OK);
        CHECK(loaded->game.current == -1);
        CHECK(loaded_seats.phase == REALMRUN_HOTSEAT_PHASE_DEFEAT && loaded_seats.defeat == 1);
        unchanged(loaded, b_last, n_last);
        CHECK(patch_rrsv_game_current(b_last, n_last, -1, 1));
        CHECK(realmrun_session_load(loaded, b_last, n_last, s_last->game.map, &cfg, NULL) == REALMRUN_E_INVALID);
        free(b_last);

        /* Corrupt state with current == -1 while side 2 is still active is rejected at save */
        s_last->game.sides[2].active = 1;
        st_last.sides[2].eliminated = 0;
        n_last = realmrun_session_save_size(s_last);
        b_last = malloc(n_last);
        CHECK(b_last != NULL);
        CHECK(realmrun_session_save(s_last, b_last, n_last, NULL) == REALMRUN_E_INVALID);
        free(b_last);
        realmrun_session_free(s_last);
        free(s_last);
        realmrun_scenario_close(scn2);
        cleanup_fixture(dir2);

        /* Finding 6: 0-based attach shift moves pre-configured capitals with the side
         * and refreshes unconfigured capitals from game */
        realmrun_session *s_cap = calloc(1, sizeof(*s_cap));
        CHECK(realmrun_session_init(s_cap, scn, &cfg) == REALMRUN_OK);
        realmrun_seats st_cap;
        realmrun_seats_init(&st_cap, 8);
        CHECK(realmrun_seats_pad_added(&st_cap, 60, "G60", "S60", NULL) == REALMRUN_OK);
        CHECK(realmrun_seats_pad_added(&st_cap, 61, "G61", "S61", NULL) == REALMRUN_OK);
        realmrun_seats_prefill(&st_cap, REALMRUN_AI_KNIGHT);
        /* Set custom capital on 0-based slot 0 (Player 1), leave slot 1 (Player 2) unset */
        CHECK(realmrun_seats_set_capital(&st_cap, 0, 11, 22) == REALMRUN_OK);
        CHECK(st_cap.sides[1].has_capital == 0);
        realmrun_session_attach_seats(s_cap, &st_cap);
        CHECK(st_cap.sides[0].has_capital == 0 && st_cap.sides[0].capital_x == 0);
        /* Player 1 shifted to side 1 with its custom capital (11, 22) */
        CHECK(st_cap.sides[1].has_capital == 1);
        CHECK(st_cap.sides[1].capital_x == 11 && st_cap.sides[1].capital_y == 22);
        CHECK(st_cap.camera_x == 11 && st_cap.camera_y == 22);
        /* Player 2 shifted to side 2 and refreshed its capital from side 2's city (4, 3) */
        CHECK(st_cap.sides[2].has_capital == 1);
        CHECK(st_cap.sides[2].capital_x == 4 && st_cap.sides[2].capital_y == 3);
        realmrun_session_free(s_cap);
        free(s_cap);
    }

    /* Round 5 fixes (fix2, fix4, fix5) + deterministic randomized sequence test on attached seats */
    {
        /* fix2a: session_attach_seats_ex clears stale PHASE_AI when re-attaching */
        realmrun_session *s_f2 = calloc(1, sizeof(*s_f2));
        CHECK(realmrun_session_init(s_f2, scn, &cfg) == REALMRUN_OK);
        realmrun_seats st_f2;
        realmrun_seats_init(&st_f2, 8);
        CHECK(realmrun_seats_assign_human(&st_f2, 1, "H1", 1, REALMRUN_INSTANCE_KMT) == REALMRUN_OK);
        CHECK(realmrun_seats_set_ai(&st_f2, 2, REALMRUN_AI_KNIGHT) == REALMRUN_OK);
        CHECK(realmrun_seats_begin_turn(&st_f2, 2) == REALMRUN_OK);
        CHECK(st_f2.phase == REALMRUN_HOTSEAT_PHASE_AI && st_f2.ai_side == 2);
        realmrun_session_attach_seats(s_f2, &st_f2);
        CHECK(st_f2.phase == REALMRUN_HOTSEAT_PHASE_BANNER && st_f2.active == 1 && st_f2.ai_side == -1);
        CHECK(realmrun_seats_with_game_invariants_ok(&st_f2, &s_f2->game) == 1);

        /* fix2b: session_attach_seats_ex with n_active == 0 (current == -1) keeps
         * configured sides (marked eliminated) and enters DEFEAT instead of wiping to UNUSED */
        for (int gs = 1; gs < s_f2->game.side_count; gs++)
            s_f2->game.sides[gs].active = 0;
        s_f2->game.current = -1;
        realmrun_seats st_dead;
        realmrun_seats_init(&st_dead, 8);
        CHECK(realmrun_seats_assign_human(&st_dead, 1, "FallenH", 1, REALMRUN_INSTANCE_KMT) == REALMRUN_OK);
        CHECK(realmrun_seats_set_ai(&st_dead, 2, REALMRUN_AI_LORD) == REALMRUN_OK);
        realmrun_session_attach_seats(s_f2, &st_dead);
        CHECK(st_dead.sides[0].type == REALMRUN_SIDE_UNUSED && st_dead.sides[0].eliminated == 0);
        CHECK(st_dead.sides[1].type == REALMRUN_SIDE_HUMAN && st_dead.sides[1].eliminated == 1);
        CHECK(st_dead.sides[1].instance == REALMRUN_INSTANCE_NONE);
        CHECK(st_dead.sides[2].type == REALMRUN_SIDE_AI && st_dead.sides[2].eliminated == 1);
        CHECK(st_dead.phase == REALMRUN_HOTSEAT_PHASE_DEFEAT && st_dead.defeat == 1);
        CHECK(st_dead.active == -1 && st_dead.ai_side == -1);
        CHECK(realmrun_seats_with_game_invariants_ok(&st_dead, &s_f2->game) == 1);
        size_t n_f2 = 0;
        uint8_t *b_f2 = save(s_f2, &n_f2);
        CHECK(realmrun_session_load(loaded, b_f2, n_f2, s_f2->game.map, &cfg, NULL) == REALMRUN_OK);
        CHECK(realmrun_seats_with_game_invariants_ok(&loaded_seats, &loaded->game) == 1);
        unchanged(loaded, b_f2, n_f2);
        free(b_f2);

        /* Old save without SEC_SEATS (even with n_active == 0) still loads cleanly */
        realmrun_session_attach_seats(s_f2, NULL);
        b_f2 = save(s_f2, &n_f2);
        CHECK(realmrun_session_load(loaded, b_f2, n_f2, s_f2->game.map, &cfg, NULL) == REALMRUN_OK);
        CHECK(realmrun_seats_with_game_invariants_ok(&loaded_seats, &loaded->game) == 1);
        CHECK(loaded_seats.phase == REALMRUN_HOTSEAT_PHASE_DEFEAT && loaded_seats.defeat == 1);
        free(b_f2);
        realmrun_session_free(s_f2);
        free(s_f2);

        /* fix4 & fix5 on attached session:
         * - slot 0 type != UNUSED (e.g. AI) rejected by session_load
         * - DEFEAT with invalid game.current (0, -1 while AI active, or inactive side) rejected
         * - eliminated human after load has instance == REALMRUN_INSTANCE_NONE */
        realmrun_session *s_f5 = calloc(1, sizeof(*s_f5));
        CHECK(realmrun_session_init(s_f5, scn, &cfg) == REALMRUN_OK);
        realmrun_seats st_f5;
        realmrun_seats_init(&st_f5, 8);
        CHECK(realmrun_seats_assign_human(&st_f5, 1, "H1", 1, REALMRUN_INSTANCE_KMT) == REALMRUN_OK);
        CHECK(realmrun_seats_set_ai(&st_f5, 2, REALMRUN_AI_KNIGHT) == REALMRUN_OK);
        CHECK(realmrun_seats_set_ai(&st_f5, 3, REALMRUN_AI_KNIGHT) == REALMRUN_OK);
        realmrun_session_attach_seats(s_f5, &st_f5);
        /* Direct eliminate/resign/start_game/advance_turn on attached seats rejected */
        CHECK(realmrun_seats_eliminate(&st_f5, 2) == REALMRUN_E_INVALID);
        CHECK(realmrun_seats_resign(&st_f5, 1) == REALMRUN_E_INVALID);
        CHECK(realmrun_seats_start_game(&st_f5) == REALMRUN_E_INVALID);
        CHECK(realmrun_seats_advance_turn(&st_f5) == REALMRUN_E_INVALID);

        /* Corrupt slot 0 as AI -> rejected by session_validate_seats_with_game */
        st_f5.sides[0].type = REALMRUN_SIDE_AI;
        size_t n_f5 = 0;
        uint8_t *b_f5 = save(s_f5, &n_f5);
        st_f5.sides[0].type = REALMRUN_SIDE_UNUSED;
        CHECK(realmrun_session_load(loaded, b_f5, n_f5, s_f5->game.map, &cfg, NULL) == REALMRUN_E_INVALID);
        free(b_f5);

        /* Resign H1 -> enters DEFEAT while AI sides 2 and 3 remain active (game.current == 2) */
        CHECK(realmrun_session_resign(s_f5) == REALMRUN_OK);
        CHECK(st_f5.phase == REALMRUN_HOTSEAT_PHASE_DEFEAT && s_f5->game.current == 2);
        CHECK(realmrun_seats_with_game_invariants_ok(&st_f5, &s_f5->game) == 1);
        b_f5 = save(s_f5, &n_f5);
        CHECK(realmrun_session_load(loaded, b_f5, n_f5, s_f5->game.map, &cfg, NULL) == REALMRUN_OK);
        CHECK(loaded_seats.sides[1].type == REALMRUN_SIDE_HUMAN && loaded_seats.sides[1].eliminated == 1);
        CHECK(loaded_seats.sides[1].instance == REALMRUN_INSTANCE_NONE);
        unchanged(loaded, b_f5, n_f5);
        CHECK(patch_rrsv_game_current(b_f5, n_f5, -1, 0));
        CHECK(realmrun_session_load(loaded, b_f5, n_f5, s_f5->game.map, &cfg, NULL) == REALMRUN_E_INVALID);
        CHECK(patch_rrsv_game_current(b_f5, n_f5, 1, 0));
        CHECK(realmrun_session_load(loaded, b_f5, n_f5, s_f5->game.map, &cfg, NULL) == REALMRUN_E_INVALID);
        free(b_f5);

        /* Corrupt game.current in DEFEAT (while AI side 2 is active): -1 and inactive side 1 rejected at save */
        n_f5 = realmrun_session_save_size(s_f5);
        b_f5 = malloc(n_f5);
        CHECK(b_f5 != NULL);
        s_f5->game.current = -1;
        CHECK(realmrun_session_save(s_f5, b_f5, n_f5, NULL) == REALMRUN_E_INVALID);
        s_f5->game.current = 1; /* inactive side 1 */
        CHECK(realmrun_session_save(s_f5, b_f5, n_f5, NULL) == REALMRUN_E_INVALID);
        s_f5->game.current = 2;
        free(b_f5);
        realmrun_session_free(s_f5);
        free(s_f5);

        /* Deterministic randomized sequence test on attached session + seats:
         * 2000 ops of set_human / assign_human / set_ai / set_unused / claim /
         * eliminate / advance_turn / session_end_turn / session_resign / confirm /
         * save / load, asserting realmrun_seats_with_game_invariants_ok and
         * save->load->save byte identity after every op. */
        uint32_t rng = 0x5E551045u;
        realmrun_session *s_rnd = calloc(1, sizeof(*s_rnd));
        realmrun_seats st_rnd;
        realmrun_seats_init(&st_rnd, 8);
        CHECK(realmrun_session_init(s_rnd, scn, &cfg) == REALMRUN_OK);
        realmrun_session_attach_seats(s_rnd, &st_rnd);

        for (int step = 0; step < 2000; step++) {
            rng = rng * 1664525u + 1013904223u;
            int op = (int)(rng % 12u);
            rng = rng * 1664525u + 1013904223u;
            int side = (int)(rng % (uint32_t)st_rnd.side_count);

            if (step % 100 == 0 || st_rnd.defeat) {
                realmrun_session_free(s_rnd);
                CHECK(realmrun_session_init(s_rnd, scn, &cfg) == REALMRUN_OK);
                realmrun_seats_init(&st_rnd, 8);
                if ((rng >> 8) & 1u)
                    (void)realmrun_seats_assign_human(&st_rnd, 1, "H1", 1, REALMRUN_INSTANCE_KMT);
                if ((rng >> 9) & 1u)
                    (void)realmrun_seats_assign_human(&st_rnd, 2, "H2", 2, REALMRUN_INSTANCE_KMT);
                if ((rng >> 10) & 1u)
                    (void)realmrun_seats_assign_human(&st_rnd, 3, "H3", 3, REALMRUN_INSTANCE_KMT);
                realmrun_session_attach_seats(s_rnd, &st_rnd);
            } else {
                switch (op) {
                    case 0:
                        (void)realmrun_seats_set_human(&st_rnd, side);
                        break;
                    case 1:
                        (void)realmrun_seats_assign_human(&st_rnd, side, "P", side, REALMRUN_INSTANCE_KMT);
                        break;
                    case 2: {
                        realmrun_ai_level lvl = (realmrun_ai_level)(1 + ((rng >> 11) % 3u));
                        (void)realmrun_seats_set_ai(&st_rnd, side, lvl);
                        break;
                    }
                    case 3:
                        st_rnd.sides[side].allow_unused = 1;
                        (void)realmrun_seats_set_unused(&st_rnd, side);
                        break;
                    case 4: {
                        realmrun_instance_id inst = (realmrun_instance_id)(20 + (side % 4));
                        (void)realmrun_seats_pad_added(&st_rnd, inst, "SG", "SS", NULL);
                        int out_s = -1;
                        (void)realmrun_seats_claim(&st_rnd, inst, &out_s);
                        break;
                    }
                    case 5:
                        CHECK(realmrun_seats_eliminate(&st_rnd, side) == REALMRUN_E_INVALID);
                        break;
                    case 6:
                        CHECK(realmrun_seats_advance_turn(&st_rnd) == REALMRUN_E_INVALID);
                        break;
                    case 7:
                        (void)realmrun_session_end_turn(s_rnd);
                        break;
                    case 8:
                        (void)realmrun_session_resign(s_rnd);
                        break;
                    case 9:
                        (void)realmrun_seats_confirm(&st_rnd);
                        break;
                    case 10:
                        (void)realmrun_session_begin_turn(s_rnd);
                        break;
                    case 11: {
                        size_t nr = 0;
                        uint8_t *br = save(s_rnd, &nr);
                        CHECK(realmrun_session_load(s_rnd, br, nr, s_rnd->game.map, &cfg, NULL) == REALMRUN_OK);
                        free(br);
                        break;
                    }
                }
            }

            CHECK(realmrun_seats_invariants_ok(&st_rnd) == 1);
            CHECK(realmrun_seats_with_game_invariants_ok(&st_rnd, &s_rnd->game) == 1);
            size_t nr = 0;
            uint8_t *br = save(s_rnd, &nr);
            CHECK(realmrun_session_load(loaded, br, nr, s_rnd->game.map, &cfg, NULL) == REALMRUN_OK);
            CHECK(realmrun_seats_invariants_ok(&loaded_seats) == 1);
            CHECK(realmrun_seats_with_game_invariants_ok(&loaded_seats, &loaded->game) == 1);
            unchanged(loaded, br, nr);
            free(br);
        }

        realmrun_session_free(s_rnd);
        free(s_rnd);
    }

    free(b0); free(b1);
    realmrun_session_free(s); realmrun_session_free(sd); realmrun_session_free(loaded);
    free(s); free(sd); free(loaded);
    realmrun_scenario_close(scn); cleanup_fixture(dir);
}

static void test_allied_shared_fog_and_winner(void)
{
    char dir[1024] = {0};
    const unsigned x1 = 0, y1 = 0, x2 = 5, y2 = 5;
    const city_spec cities[] = {
        {"Home", x1, y1, 0, 1},
        {"Ally", x2, y2, 0, 2},
        {"Rival", 0, 5, 0, 3},
    };
    const int active[] = {1, 2, 3};
    realmrun_scenario *scn = open_fixture(dir, 6, 6, 8, cities, 3, active, 3);
    if (!scn) {
        if (dir[0]) cleanup_fixture(dir);
        return;
    }

    realmrun_game_config gc = cfg_seed(42);
    realmrun_session s = {0};
    realmrun_err err = realmrun_session_init(&s, scn, &gc);
    CHECK(err == REALMRUN_OK);
    if (err == REALMRUN_OK) {
        CHECK(s.game.sides[3].active == 1);
        s.game.current = 2;
        CHECK(realmrun_session_begin_turn(&s) == REALMRUN_OK);
        s.game.current = 1;
        CHECK(realmrun_session_begin_turn(&s) == REALMRUN_OK);
        CHECK(realmrun_fog_visible(&s.game.fog, 1, x2, y2) == 0);
        CHECK(realmrun_fog_visible(&s.game.fog, 2, x1, y1) == 0);
        CHECK(realmrun_session_allied_winner(&s) == -1);

        realmrun_diplo_ally(&s.diplomacy, 1, 2);
        CHECK(realmrun_session_begin_turn(&s) == REALMRUN_OK);
        CHECK(realmrun_fog_visible(&s.game.fog, 1, x2, y2) == 1);
        CHECK(realmrun_fog_explored(&s.game.fog, 1, x2, y2) == 1);
        CHECK(realmrun_fog_visible(&s.game.fog, 2, x1, y1) == 1);
        CHECK(realmrun_fog_explored(&s.game.fog, 2, x1, y1) == 1);
        CHECK(realmrun_session_allied_winner(&s) == -1);

        realmrun_diplo_ally(&s.diplomacy, 2, 3);
        CHECK(realmrun_diplo_relation_of(&s.diplomacy, 1, 3) != REALMRUN_DIPLO_ALLIED);
        CHECK(realmrun_session_begin_turn(&s) == REALMRUN_OK);
        CHECK(realmrun_fog_visible(&s.game.fog, 2, 0, 5) == 1);
        CHECK(realmrun_fog_visible(&s.game.fog, 1, 0, 5) == 0);
        CHECK(realmrun_fog_visible(&s.game.fog, 3, x1, y1) == 0);
        CHECK(realmrun_fog_visible(&s.game.fog, 1, x2, y2) == 1);

        realmrun_diplo_declare_war(&s.diplomacy, 1, 2);
        CHECK(realmrun_session_begin_turn(&s) == REALMRUN_OK);
        CHECK(realmrun_fog_visible(&s.game.fog, 1, x2, y2) == 0);
        realmrun_diplo_ally(&s.diplomacy, 1, 2);

        s.game.cities.cities[2].side = REALMRUN_SIDE_NEUTRAL;
        s.game.sides[3].active = 0;
        int winner = realmrun_session_allied_winner(&s);
        CHECK(winner > 0);
        /* Extra sight outside the cities' standard vision. */
        CHECK(!realmrun_fog_visible(&s.game.fog, 1, 5, 0));
        CHECK(!realmrun_fog_visible(&s.game.fog, 2, 5, 0));
        realmrun_fog_reveal(&s.game.fog, 1, 5, 0, 0);
        CHECK(realmrun_fog_visible(&s.game.fog, 1, 5, 0));
        CHECK(!realmrun_fog_visible(&s.game.fog, 2, 5, 0));
        CHECK(realmrun_session_end_turn(&s) == winner);
        CHECK(realmrun_fog_visible(&s.game.fog, 1, 5, 0));
        CHECK(realmrun_fog_visible(&s.game.fog, 2, 5, 0));
    }
    realmrun_session_free(&s);
    realmrun_scenario_close(scn);
    cleanup_fixture(dir);
}

int main(void)
{
    test_ai_session();
    test_peace_session();
    test_campaign_session();
    test_seats_session();
    char dir[1024];
    const city_spec cs[] = {{"Home",0,0,0,1},{"Other",5,5,0,2}};
    const int active[] = {1,2};
    realmrun_scenario *scn = open_fixture(dir,6,6,8,cs,2,active,2);
    realmrun_session *s = calloc(1,sizeof(*s));
    realmrun_session *loaded = calloc(1,sizeof(*loaded));
    realmrun_game_config cfg = cfg_seed(7);
    realmrun_codepatch patch = {0}, restored = {0};
    cfg.codepatch = &patch;
    CHECK(realmrun_session_init(NULL,scn,&cfg) == REALMRUN_E_INVALID);
    CHECK(realmrun_session_init(s,NULL,&cfg) == REALMRUN_E_INVALID);
    CHECK(realmrun_session_init(s,scn,NULL) == REALMRUN_E_INVALID);
    CHECK(realmrun_session_init(s,scn,&cfg) == REALMRUN_OK);
    CHECK(s->game.side_count == s->diplomacy.side_count);
    CHECK(s->codepatch == &patch && s->game.codepatch == &patch);
    int attacker = spawn_stack(&s->game,1,1,1,3);
    spawn_stack(&s->game,2,2,2,1);
    realmrun_game_refresh_side_fog(&s->game, 1);
    size_t n;
    uint8_t *before = save(s,&n);
    realmrun_game_attack_result r;
    const int invalid[] = {-1,REALMRUN_STACK_POOL};
    for (size_t i=0;i<sizeof(invalid)/sizeof(invalid[0]);++i) {
        CHECK(realmrun_session_attack(s,invalid[i],2,2,&r) == REALMRUN_E_INVALID);
        unchanged(s,before,n);
    }
    CHECK(realmrun_session_attack(s,attacker,999,2,&r) == REALMRUN_E_INVALID);
    CHECK(realmrun_session_attack(s,attacker,5,5,&r) == REALMRUN_E_INVALID);
    CHECK(realmrun_session_attack(s,attacker,1,1,&r) == REALMRUN_E_INVALID);
    CHECK(realmrun_session_attack(s,attacker,0,1,&r) == REALMRUN_E_INVALID);
    CHECK(realmrun_session_attack(NULL,attacker,2,2,&r) == REALMRUN_E_INVALID);
    CHECK(r.rounds == 0);
    unchanged(s,before,n);
    free(before);
    s->diplomacy.relation[1][2] = REALMRUN_DIPLO_ALLIED;
    s->diplomacy.relation[2][1] = REALMRUN_DIPLO_ALLIED;
    size_t na;
    uint8_t *before_allied = save(s,&na);
    realmrun_stack *attacking_stack = realmrun_stack_at(&s->game.stacks,attacker);
    uint16_t move_points[REALMRUN_STACK_MAX_UNITS];
    int unit_count = attacking_stack->count;
    for (int i=0;i<unit_count;++i) {
        move_points[i] = attacking_stack->units[i].move_points;
        attacking_stack->units[i].move_points = 0;
    }
    CHECK(realmrun_session_attack(s,attacker,2,2,&r) == REALMRUN_E_INVALID &&
          r.rounds == 0);
    CHECK(s->diplomacy.treachery[1][2] == 0 &&
          s->diplomacy.relation[1][2] == REALMRUN_DIPLO_ALLIED);
    for (int i=0;i<unit_count;++i)
        attacking_stack->units[i].move_points = move_points[i];
    unchanged(s,before_allied,na);
    free(before_allied);
    CHECK(realmrun_session_attack(s,attacker,2,2,&r) == REALMRUN_OK);
    CHECK(s->diplomacy.treachery[1][2] == 1);
    CHECK(s->diplomacy.relation[1][2] == REALMRUN_DIPLO_WAR);
    /* Already-war attacks do not add treachery; neutral attacks never do. */
    int second = spawn_stack(&s->game,1,3,1,1);
    spawn_stack(&s->game,2,4,2,8);
    realmrun_game_refresh_side_fog(&s->game, 1);
    CHECK(realmrun_session_attack(s,second,4,2,NULL) == REALMRUN_OK);
    CHECK(s->diplomacy.treachery[1][2] == 1);
    realmrun_diplo_state neutral_before = s->diplomacy;
    int third = spawn_stack(&s->game,1,0,3,1);
    spawn_stack(&s->game,0,1,3,1);
    realmrun_game_refresh_side_fog(&s->game, 1);
    CHECK(realmrun_session_attack(s,third,1,3,NULL) == REALMRUN_OK);
    CHECK(memcmp(&neutral_before,&s->diplomacy,sizeof(neutral_before)) == 0);
    int fourth = spawn_stack(&s->game,1,3,3,1);
    spawn_stack(&s->game,3,4,3,1);
    CHECK(s->diplomacy.relation[1][3] == REALMRUN_DIPLO_PEACE);
    realmrun_game_refresh_side_fog(&s->game, 1);
    CHECK(realmrun_session_attack(s,fourth,4,3,NULL) == REALMRUN_OK);
    CHECK(s->diplomacy.treachery[1][3] == 1);
    CHECK(s->diplomacy.relation[1][3] == REALMRUN_DIPLO_WAR);
    /* Every side turn, not only the round wrap: compare a manual bridge call. */
    for (int i=0;i<3;++i) {
        s->diplomacy.disp[1][2] = 12345;
        realmrun_diplo_state expected = s->diplomacy;
        CHECK(realmrun_session_end_turn(s) == -1);
        realmrun_diplo_game_end_turn(&expected,&s->game,&patch);
        CHECK(memcmp(&expected,&s->diplomacy,sizeof(expected)) == 0);
    }
    before = save(s,&n);
    CHECK(realmrun_session_load(loaded,before,n,s->game.map,&cfg,&restored) == REALMRUN_OK);
    CHECK(loaded->codepatch == &restored && loaded->game.codepatch == &restored);
    unchanged(loaded,before,n);
    /* Existing initialized destination and caller config both stay unchanged. */
    before[n-1] ^= 1;
    realmrun_codepatch old_patch = restored;
    size_t m;
    uint8_t *good = save(loaded,&m);
    CHECK(realmrun_session_load(loaded,before,n,s->game.map,&cfg,&restored) != REALMRUN_OK);
    unchanged(loaded,good,m);
    CHECK(memcmp(&restored,&old_patch,sizeof(restored)) == 0);
    before[n-1] ^= 1;
    CHECK(realmrun_session_load(loaded,before,n,s->game.map,&cfg,NULL) == REALMRUN_E_INVALID);
    unchanged(loaded,good,m);
    CHECK(realmrun_session_load(loaded,before,7,s->game.map,&cfg,&restored) != REALMRUN_OK);
    unchanged(loaded,good,m);
    CHECK(realmrun_session_load(loaded,NULL,0,s->game.map,&cfg,&restored) != REALMRUN_OK);
    CHECK(realmrun_session_load(loaded,before,n,NULL,&cfg,&restored) != REALMRUN_OK);
    CHECK(realmrun_session_load(loaded,before,n,s->game.map,NULL,&restored) != REALMRUN_OK);
    unchanged(loaded,good,m);
    /* A valid container with inconsistent aggregate side counts is rejected. */
    realmrun_diplo_state wrong;
    realmrun_diplo_init(&wrong,2);
    realmrun_savegame inconsistent = {0};
    inconsistent.game = &s->game; inconsistent.diplomacy = &wrong;
    size_t bad_n = realmrun_savegame_size(&inconsistent);
    uint8_t *bad = malloc(bad_n);
    CHECK(realmrun_savegame_save(&inconsistent,bad,bad_n,NULL) == REALMRUN_OK);
    CHECK(realmrun_session_load(loaded,bad,bad_n,s->game.map,&cfg,&restored) == REALMRUN_E_INVALID);
    unchanged(loaded,good,m);
    free(bad); free(good); free(before);
    /* Legacy RRSV with no diplomacy/config: fresh diplomacy replaces old state. */
    realmrun_savegame legacy = {0};
    legacy.game = &s->game;
    const realmrun_codepatch *original = s->game.codepatch;
    s->game.codepatch = NULL;
    n = realmrun_savegame_size(&legacy);
    before = malloc(n);
    CHECK(realmrun_savegame_save(&legacy,before,n,NULL) == REALMRUN_OK);
    s->game.codepatch = original;
    CHECK(realmrun_session_load(loaded,before,n,s->game.map,&cfg,NULL) == REALMRUN_OK);
    realmrun_diplo_state fresh;
    realmrun_diplo_init(&fresh,s->game.side_count);
    CHECK(memcmp(&loaded->diplomacy,&fresh,sizeof(fresh)) == 0);
    free(before);
    CHECK(realmrun_session_save_size(NULL) == 0);
    CHECK(realmrun_session_save(NULL,NULL,0,NULL) == REALMRUN_E_INVALID);
    CHECK(realmrun_session_save(s,NULL,0,NULL) == REALMRUN_E_INVALID);
    uint8_t small[1];
    CHECK(realmrun_session_save(s,small,1,NULL) == REALMRUN_E_OVERRUN);
    CHECK(realmrun_session_load(NULL,NULL,0,NULL,NULL,NULL) == REALMRUN_E_INVALID);

    /* Session save/load with attached heroes (.HER class, XP/level, AP, skills,
     * spells, and .ITM items via SEC_HERO_STATE): */
    {
        uint8_t her_raw[REALMRUN_HER_SIZE];
        memset(her_raw, 0, sizeof(her_raw));
        memcpy(her_raw + 0x00, "SessionKnight", 13);
        memcpy(her_raw + 0x20, "SessionKnight", 13);
        memcpy(her_raw + 0xc0, "sesknt", 6);
        her_raw[REALMRUN_HER_STARTING_AP_OFF] = 4;
        her_raw[REALMRUN_HER_XP_THRESH_OFF + 0] = 20;
        her_raw[REALMRUN_HER_XP_THRESH_OFF + 2] = 50;
        her_raw[REALMRUN_HER_AP_GRANTS_OFF + 0] = 2;
        her_raw[REALMRUN_HER_AP_GRANTS_OFF + 2] = 3;
        her_raw[REALMRUN_HER_SKILLS_OFF + 0] = REALMRUN_EFFECT_LEADERSHIP;
        her_raw[REALMRUN_HER_SKILLS_OFF + 2] = 1;
        her_raw[REALMRUN_HER_SKILLS_OFF + 16] = REALMRUN_EFFECT_LEARN_SPELL;
        memcpy(her_raw + REALMRUN_HER_SKILLS_OFF + 16 + 6, "spl_ses1", 8);
        her_raw[REALMRUN_HER_AP_COSTS_OFF + 0] = 1;
        her_raw[REALMRUN_HER_AP_COSTS_OFF + 2] = 2;
        realmrun_her her_rec;
        CHECK(realmrun_her_read(her_raw, sizeof(her_raw), &her_rec) == REALMRUN_OK);

        uint8_t itm_raw[REALMRUN_ITM_SIZE_MIN];
        memset(itm_raw, 0, sizeof(itm_raw));
        memcpy(itm_raw + 0x00, "SessionHelm", 11);
        memcpy(itm_raw + 0xa0, "itm_shelm", 9);
        itm_raw[0xb4] = 80;
        itm_raw[REALMRUN_ITM_EFFECTS_OFF] = REALMRUN_EFFECT_PERSONAL_STR;
        itm_raw[REALMRUN_ITM_EFFECTS_OFF + 2] = 2;
        realmrun_itm itm_rec;
        CHECK(realmrun_itm_read(itm_raw, sizeof(itm_raw), &itm_rec) == REALMRUN_OK);

        realmrun_hero sh1[1], sh2[1];
        CHECK(realmrun_hero_from_her(&her_rec, &sh1[0]) == REALMRUN_OK);
        CHECK(realmrun_hero_gain_xp(&sh1[0], 50) == 2); /* L3: ap = 4 + 2 + 3 = 9 */
        CHECK(realmrun_hero_learn_skill(&sh1[0], 1) == REALMRUN_OK);
        CHECK(realmrun_hero_learn_skill(&sh1[0], 2) == REALMRUN_OK);
        realmrun_item helm;
        memset(&helm, 0, sizeof(helm));
        helm.combat_bonus = 3;
        CHECK(realmrun_item_bind_itm(&helm, &itm_rec, 0) == REALMRUN_OK);
        CHECK(realmrun_item_equip(&sh1[0].items, &helm, NULL) == REALMRUN_OK);

        s->game.heroes = sh1;
        s->game.hero_count = 1;
        s->game.her_records = &her_rec;
        s->game.her_count = 1;
        s->game.itm_records = &itm_rec;
        s->game.itm_count = 1;

        size_t hs_n = 0;
        uint8_t *hs_blob = save(s, &hs_n);

        realmrun_hero_init(&sh2[0], "Blank");
        realmrun_hero sh2_snap = sh2[0];
        realmrun_game_config hcfg = cfg;
        hcfg.heroes = sh2;
        hcfg.hero_count = 1;
        hcfg.her_records = &her_rec;
        hcfg.her_count = 1;
        hcfg.itm_records = &itm_rec;
        hcfg.itm_count = 1;

        /* If a later session check fails (patch == NULL when SEC_CODEPATCH is
         * present), sh2[0] must remain untouched! */
        CHECK(realmrun_session_load(loaded, hs_blob, hs_n, s->game.map, &hcfg, NULL) ==
              REALMRUN_E_INVALID);
        CHECK(memcmp(&sh2[0], &sh2_snap, sizeof(sh2_snap)) == 0);

        /* If cfg.heroes == NULL (even with hero_count > 0), session_load returns
         * REALMRUN_E_OVERRUN without mutating loaded. */
        realmrun_game_config hcfg_null = hcfg;
        hcfg_null.heroes = NULL;
        hcfg_null.hero_count = 1;
        CHECK(realmrun_session_load(loaded, hs_blob, hs_n, s->game.map, &hcfg_null, &restored) ==
              REALMRUN_E_OVERRUN);

        /* Valid session load restores sh2[0] and re-saves byte-identically */
        CHECK(realmrun_session_load(loaded, hs_blob, hs_n, s->game.map, &hcfg, &restored) ==
              REALMRUN_OK);
        CHECK(sh2[0].has_class == 1 && sh2[0].level == 3 && sh2[0].ap == 6);
        CHECK(sh2[0].learned_skill_count == 2 && sh2[0].spell_count == 1);
        CHECK(realmrun_hero_knows_spell(&sh2[0], "spl_ses1") == 1);
        CHECK(sh2[0].items.count == 1 && sh2[0].items.slots[0].itm_index == 0);

        size_t hs_n2 = 0;
        uint8_t *hs_blob2 = save(loaded, &hs_n2);
        CHECK(hs_n == hs_n2 && memcmp(hs_blob, hs_blob2, hs_n) == 0);
        free(hs_blob);
        free(hs_blob2);
    }
    CHECK(realmrun_session_end_turn(NULL) == -1);
    realmrun_session_free(s); realmrun_session_free(s);
    CHECK(realmrun_session_end_turn(s) == -1);
    realmrun_session_free(NULL); realmrun_session_free(loaded);
    free(s); free(loaded);
    realmrun_scenario_close(scn); cleanup_fixture(dir);

    /* ================================================================== */
    /* T-M4-06 slice 2: new-game seats from SIDES.DAT (2, 3, and 8 active  */
    /* slots, mixed Human/AI/Off, neutral slot 8 ignored, atomic rejection */
    /* of invalid setups, save -> load -> save round-trip & invariants)    */
    /* ================================================================== */
    {
        const city_spec cs8[] = {
            {"C1", 0, 0, 2, 1},
            {"C2", 2, 0, 2, 2},
            {"C3", 4, 0, 2, 3},
            {"C4", 0, 2, 2, 4},
            {"C5", 2, 2, 2, 5},
            {"C6", 4, 2, 2, 6},
            {"C7", 0, 4, 2, 7},
        };

        /* --- Case A: 2 active slots ({0, 1}) + neutral slot 8 active --- */
        {
            char d2[1024];
            const int act2[] = {0, 1, REALMRUN_SIDES_NEUTRAL_SLOT};
            realmrun_scenario *scn2 = open_fixture(d2, 6, 6, 8, cs8, 3, act2, 3);
            const realmrun_sides *sides2 = realmrun_scenario_sides(scn2);
            CHECK(sides2 != NULL);
            CHECK(realmrun_sides_active_count(sides2) == 2);

            realmrun_newgame_setup setup2;
            CHECK(realmrun_newgame_setup_init(&setup2, sides2,
                                              REALMRUN_SETUP_SRC_PROVISIONAL) == REALMRUN_OK);
            strcpy(setup2.name[0], "WhiteDawn");
            strcpy(setup2.name[1], "YellowSun");
            strcpy(setup2.player_name[0], "LadyWhite");

            realmrun_game_config c2 = cfg_seed(101);
            realmrun_session s2 = {0};
            realmrun_seats seats2 = {0};
            unsigned ai_mask2 = 0;
            CHECK(realmrun_session_init_newgame(&s2, scn2, &c2, &setup2,
                                                &seats2, &ai_mask2) == REALMRUN_OK);
            CHECK(realmrun_seats_invariants_ok(&seats2) == 1);
            CHECK(realmrun_seats_with_game_invariants_ok(&seats2, &s2.game) == 1);
            /* Slot 0 (Human, colour 0) -> gs 1; Slot 1 (AI Lord, colour 1) -> gs 2 */
            CHECK(s2.game.sides[0].active == 0);
            CHECK(s2.game.sides[1].active == 1);
            CHECK(s2.game.sides[2].active == 1);
            for (int gs = 3; gs < REALMRUN_GAME_MAX_SIDES; gs++)
                CHECK(s2.game.sides[gs].active == 0);
            /* City C3 (initially side 3) was neutralized since side 3 is Off */
            CHECK(s2.game.cities.cities[2].side == REALMRUN_SIDE_NEUTRAL);
            CHECK(seats2.sides[1].type == REALMRUN_SIDE_HUMAN);
            CHECK(seats2.sides[1].player == 1);
            CHECK(seats2.sides[1].colour == 0);
            CHECK(strcmp(seats2.sides[1].player_name, "LadyWhite") == 0);
            CHECK(seats2.sides[2].type == REALMRUN_SIDE_AI);
            CHECK(seats2.sides[2].ai_level == REALMRUN_AI_LORD);
            CHECK(seats2.sides[2].colour == 1);
            CHECK(ai_mask2 == (1u << 2));
            CHECK(s2.game.current == 1 && seats2.active == 1 &&
                  seats2.phase == REALMRUN_HOTSEAT_PHASE_BANNER);

            /* Step through begin_turn, confirm, end_turn (to AI side 2), end_turn (wrap to Turn 2) */
            CHECK(realmrun_session_begin_turn(&s2) == REALMRUN_OK);
            CHECK(realmrun_seats_with_game_invariants_ok(&seats2, &s2.game) == 1);
            CHECK(realmrun_seats_confirm(&seats2) == 1);
            CHECK(realmrun_seats_confirm(&seats2) == 1);
            CHECK(seats2.phase == REALMRUN_HOTSEAT_PHASE_PLAYING);
            CHECK(realmrun_seats_with_game_invariants_ok(&seats2, &s2.game) == 1);

            /* Save -> load -> save round-trip of the new game */
            size_t sz1 = 0, sz2 = 0;
            uint8_t *b1 = save(&s2, &sz1);
            realmrun_session s2_loaded = {0};
            realmrun_seats seats2_loaded = {0};
            realmrun_session_attach_seats(&s2_loaded, &seats2_loaded);
            CHECK(realmrun_session_load(&s2_loaded, b1, sz1, s2.game.map, &c2, NULL) == REALMRUN_OK);
            CHECK(realmrun_seats_invariants_ok(&seats2_loaded) == 1);
            CHECK(realmrun_seats_with_game_invariants_ok(&seats2_loaded, &s2_loaded.game) == 1);
            CHECK(seats2_loaded.sides[1].colour == 0 && seats2_loaded.sides[1].player == 1);
            CHECK(seats2_loaded.sides[2].colour == 1 && seats2_loaded.sides[2].ai_level == REALMRUN_AI_LORD);
            uint8_t *b2 = save(&s2_loaded, &sz2);
            CHECK(sz1 == sz2 && memcmp(b1, b2, sz1) == 0);
            free(b1);
            free(b2);
            realmrun_session_free(&s2_loaded);

            /* Advance turn to AI side 2, then back to Human side 1 on Turn 2 */
            CHECK(realmrun_session_end_turn(&s2) == -1);
            CHECK(s2.game.current == 2 && seats2.phase == REALMRUN_HOTSEAT_PHASE_AI &&
                  seats2.ai_side == 2 && seats2.active == -1);
            CHECK(realmrun_seats_with_game_invariants_ok(&seats2, &s2.game) == 1);
            CHECK(realmrun_session_end_turn(&s2) == -1);
            CHECK(s2.game.current == 1 && s2.game.turn == 2 && seats2.turn == 2 &&
                  seats2.active == 1 && seats2.phase == REALMRUN_HOTSEAT_PHASE_BANNER);
            CHECK(realmrun_seats_with_game_invariants_ok(&seats2, &s2.game) == 1);

            realmrun_session_free(&s2);
            realmrun_scenario_close(scn2);
            cleanup_fixture(d2);
        }

        /* --- Case B: 3 active slots ({1, 3, 6}) + neutral slot 8 active --- */
        {
            char d3[1024];
            const int act3[] = {1, 3, 6, REALMRUN_SIDES_NEUTRAL_SLOT};
            realmrun_scenario *scn3 = open_fixture(d3, 6, 6, 8, cs8, 7, act3, 4);
            const realmrun_sides *sides3 = realmrun_scenario_sides(scn3);
            CHECK(realmrun_sides_active_count(sides3) == 3);

            realmrun_newgame_setup setup3;
            CHECK(realmrun_newgame_setup_init(&setup3, sides3,
                                              REALMRUN_SETUP_SRC_PROVISIONAL) == REALMRUN_OK);
            /* Slot 1: AI Knight; Slot 3: Human (seat 1); Slot 6: Human (seat 2) */
            CHECK(realmrun_newgame_setup_set_slot(&setup3, 1, REALMRUN_SLOT_AI_KNIGHT) == REALMRUN_OK);
            CHECK(realmrun_newgame_setup_set_slot(&setup3, 3, REALMRUN_SLOT_HUMAN) == REALMRUN_OK);
            CHECK(realmrun_newgame_setup_set_slot(&setup3, 6, REALMRUN_SLOT_HUMAN) == REALMRUN_OK);

            realmrun_game_config c3 = cfg_seed(202);
            realmrun_session s3 = {0};
            realmrun_seats seats3 = {0};
            unsigned ai_mask3 = 0;
            CHECK(realmrun_session_init_newgame(&s3, scn3, &c3, &setup3,
                                                &seats3, &ai_mask3) == REALMRUN_OK);
            CHECK(realmrun_seats_invariants_ok(&seats3) == 1);
            CHECK(realmrun_seats_with_game_invariants_ok(&seats3, &s3.game) == 1);
            CHECK(ai_mask3 == (1u << 1));
            CHECK(s3.game.sides[1].active == 1 && seats3.sides[1].type == REALMRUN_SIDE_AI &&
                  seats3.sides[1].ai_level == REALMRUN_AI_KNIGHT && seats3.sides[1].colour == 1);
            CHECK(s3.game.sides[3].active == 1 && seats3.sides[3].type == REALMRUN_SIDE_HUMAN &&
                  seats3.sides[3].player == 1 && seats3.sides[3].colour == 3);
            CHECK(s3.game.sides[6].active == 1 && seats3.sides[6].type == REALMRUN_SIDE_HUMAN &&
                  seats3.sides[6].player == 2 && seats3.sides[6].colour == 6);
            CHECK(s3.game.sides[2].active == 0 && seats3.sides[2].type == REALMRUN_SIDE_UNUSED);
            CHECK(s3.game.sides[4].active == 0 && seats3.sides[4].type == REALMRUN_SIDE_UNUSED);
            CHECK(s3.game.sides[5].active == 0 && seats3.sides[5].type == REALMRUN_SIDE_UNUSED);
            CHECK(s3.game.sides[7].active == 0 && seats3.sides[7].type == REALMRUN_SIDE_UNUSED);
            /* Initial side is AI side 1 -> PHASE_AI */
            CHECK(s3.game.current == 1 && seats3.phase == REALMRUN_HOTSEAT_PHASE_AI &&
                  seats3.ai_side == 1 && seats3.active == -1);

            /* Save -> load -> save round-trip in PHASE_AI */
            size_t sz1 = 0, sz2 = 0;
            uint8_t *b1 = save(&s3, &sz1);
            realmrun_session s3_loaded = {0};
            realmrun_seats seats3_loaded = {0};
            realmrun_session_attach_seats(&s3_loaded, &seats3_loaded);
            CHECK(realmrun_session_load(&s3_loaded, b1, sz1, s3.game.map, &c3, NULL) == REALMRUN_OK);
            CHECK(realmrun_seats_with_game_invariants_ok(&seats3_loaded, &s3_loaded.game) == 1);
            uint8_t *b2 = save(&s3_loaded, &sz2);
            CHECK(sz1 == sz2 && memcmp(b1, b2, sz1) == 0);
            free(b1);
            free(b2);
            realmrun_session_free(&s3_loaded);

            realmrun_session_free(&s3);
            realmrun_scenario_close(scn3);
            cleanup_fixture(d3);
        }

        /* --- Case C: 8 active slots ({0..7}) + neutral slot 8 active,
         *     mixed Human / AI / Off + invalid setups rejected atomically --- */
        {
            char d8[1024];
            const int act8[] = {0, 1, 2, 3, 4, 5, 6, 7, REALMRUN_SIDES_NEUTRAL_SLOT};
            realmrun_scenario *scn8 = open_fixture(d8, 6, 6, 8, cs8, 7, act8, 9);
            const realmrun_sides *sides8 = realmrun_scenario_sides(scn8);
            CHECK(realmrun_sides_active_count(sides8) == 8);

            realmrun_newgame_setup setup8;
            CHECK(realmrun_newgame_setup_init(&setup8, sides8,
                                              REALMRUN_SETUP_SRC_PROVISIONAL) == REALMRUN_OK);
            /* Default 8-slot setup (Slot 0 Human, Slots 1..7 AI Lord) applies cleanly */
            realmrun_game_config c8 = cfg_seed(303);
            realmrun_session s8 = {0};
            realmrun_seats seats8 = {0};
            unsigned ai_mask8 = 0;
            CHECK(realmrun_session_init_newgame(&s8, scn8, &c8, &setup8,
                                                &seats8, &ai_mask8) == REALMRUN_OK);
            CHECK(s8.game.side_count == 9);
            for (int gs = 1; gs <= 8; gs++) {
                CHECK(s8.game.sides[gs].active == 1);
                CHECK(seats8.sides[gs].colour == gs - 1);
            }
            CHECK(realmrun_seats_invariants_ok(&seats8) == 1);
            CHECK(realmrun_seats_with_game_invariants_ok(&seats8, &s8.game) == 1);

            /* Now apply a mixed Human / AI / Off setup across the 8 active slots:
             * Slot 0: Off, Slot 1: Human (seat 1), Slot 2: AI Knight,
             * Slot 3: Human (seat 2), Slot 4: Off, Slot 5: AI Warlord,
             * Slot 6: Human (seat 3), Slot 7: AI Lord */
            CHECK(realmrun_newgame_setup_set_slot(&setup8, 0, REALMRUN_SLOT_OFF) == REALMRUN_OK);
            CHECK(realmrun_newgame_setup_set_slot(&setup8, 1, REALMRUN_SLOT_HUMAN) == REALMRUN_OK);
            CHECK(realmrun_newgame_setup_set_slot(&setup8, 2, REALMRUN_SLOT_AI_KNIGHT) == REALMRUN_OK);
            CHECK(realmrun_newgame_setup_set_slot(&setup8, 3, REALMRUN_SLOT_HUMAN) == REALMRUN_OK);
            CHECK(realmrun_newgame_setup_set_slot(&setup8, 4, REALMRUN_SLOT_OFF) == REALMRUN_OK);
            CHECK(realmrun_newgame_setup_set_slot(&setup8, 5, REALMRUN_SLOT_AI_WARLORD) == REALMRUN_OK);
            CHECK(realmrun_newgame_setup_set_slot(&setup8, 6, REALMRUN_SLOT_HUMAN) == REALMRUN_OK);
            CHECK(realmrun_newgame_setup_set_slot(&setup8, 7, REALMRUN_SLOT_AI_LORD) == REALMRUN_OK);

            /* Re-applying apply_session to an already-applied session s8 is
             * rejected atomically (Finding 4), leaving s8 & seats8 untouched;
             * applying to a freshly initialized session succeeds. */
            CHECK(realmrun_newgame_setup_apply_session(&setup8, sides8, &s8,
                                                       &seats8, &ai_mask8) == REALMRUN_E_INVALID);
            realmrun_session_free(&s8);
            CHECK(realmrun_session_init(&s8, scn8, &c8) == REALMRUN_OK);
            CHECK(realmrun_newgame_setup_apply_session(&setup8, sides8, &s8,
                                                       &seats8, &ai_mask8) == REALMRUN_OK);
            CHECK(seats8.session_attached == 1);
            CHECK(realmrun_seats_invariants_ok(&seats8) == 1);
            CHECK(realmrun_seats_with_game_invariants_ok(&seats8, &s8.game) == 1);
            CHECK(ai_mask8 == ((1u << 2) | (1u << 5) | (1u << 7)));
            CHECK(s8.game.sides[1].active == 1 && seats8.sides[1].type == REALMRUN_SIDE_HUMAN && seats8.sides[1].player == 1 && seats8.sides[1].colour == 1);
            CHECK(s8.game.sides[2].active == 1 && seats8.sides[2].type == REALMRUN_SIDE_AI && seats8.sides[2].ai_level == REALMRUN_AI_KNIGHT && seats8.sides[2].colour == 2);
            CHECK(s8.game.sides[3].active == 1 && seats8.sides[3].type == REALMRUN_SIDE_HUMAN && seats8.sides[3].player == 2 && seats8.sides[3].colour == 3);
            CHECK(s8.game.sides[4].active == 0 && seats8.sides[4].type == REALMRUN_SIDE_UNUSED);
            CHECK(s8.game.sides[5].active == 1 && seats8.sides[5].type == REALMRUN_SIDE_AI && seats8.sides[5].ai_level == REALMRUN_AI_WARLORD && seats8.sides[5].colour == 5);
            CHECK(s8.game.sides[6].active == 1 && seats8.sides[6].type == REALMRUN_SIDE_HUMAN && seats8.sides[6].player == 3 && seats8.sides[6].colour == 6);
            CHECK(s8.game.sides[7].active == 1 && seats8.sides[7].type == REALMRUN_SIDE_AI && seats8.sides[7].ai_level == REALMRUN_AI_LORD && seats8.sides[7].colour == 7);

            /* Snapshot valid session & seats, then verify invalid setups are rejected atomically */
            size_t snap_len = 0;
            uint8_t *snap_blob = save(&s8, &snap_len);
            realmrun_seats snap_seats = seats8;
            unsigned snap_mask = ai_mask8;

            /* 1) 0 humans + 0 AI */
            realmrun_newgame_setup bad0 = setup8;
            for (int i = 0; i < REALMRUN_SIDES_COUNT; i++)
                bad0.control[i] = REALMRUN_SLOT_OFF;
            CHECK(realmrun_newgame_setup_apply_session(&bad0, sides8, &s8, &seats8, &ai_mask8) == REALMRUN_E_INVALID);
            CHECK(realmrun_session_init_newgame(&s8, scn8, &c8, &bad0, &seats8, &ai_mask8) == REALMRUN_E_INVALID);
            unchanged(&s8, snap_blob, snap_len);
            CHECK(memcmp(&seats8, &snap_seats, sizeof(seats8)) == 0 && ai_mask8 == snap_mask);

            /* 2) > 6 human seats (7 humans) */
            realmrun_newgame_setup bad7 = setup8;
            for (int i = 0; i < 7; i++)
                bad7.control[i] = REALMRUN_SLOT_HUMAN;
            bad7.control[7] = REALMRUN_SLOT_OFF;
            CHECK(realmrun_newgame_setup_apply_session(&bad7, sides8, &s8, &seats8, &ai_mask8) == REALMRUN_E_INVALID);
            CHECK(realmrun_session_init_newgame(&s8, scn8, &c8, &bad7, &seats8, &ai_mask8) == REALMRUN_E_INVALID);
            unchanged(&s8, snap_blob, snap_len);
            CHECK(memcmp(&seats8, &snap_seats, sizeof(seats8)) == 0 && ai_mask8 == snap_mask);

            /* 3) Save -> load -> save round-trip of the 8-slot mixed new game */
            realmrun_session s8_loaded = {0};
            realmrun_seats seats8_loaded = {0};
            realmrun_session_attach_seats(&s8_loaded, &seats8_loaded);
            CHECK(realmrun_session_load(&s8_loaded, snap_blob, snap_len, s8.game.map, &c8, NULL) == REALMRUN_OK);
            CHECK(realmrun_seats_invariants_ok(&seats8_loaded) == 1);
            CHECK(realmrun_seats_with_game_invariants_ok(&seats8_loaded, &s8_loaded.game) == 1);
            unchanged(&s8_loaded, snap_blob, snap_len);

            free(snap_blob);
            realmrun_session_free(&s8_loaded);
            realmrun_session_free(&s8);
            realmrun_scenario_close(scn8);
            cleanup_fixture(d8);
        }

        /* --- Case D: PR111 r1 Finding 1 & Finding 4 regressions --- */
        {
            /* Finding 1: realmrun_newgame_setup_apply_seats with active slots
             * {0, 2, 5} and OFF/inactive slots in between mapped onto a session
             * via realmrun_session_attach_seats keeps side order, names, colours,
             * and AI levels without scrambling or dropping sides, and uses the
             * same 0-based check in the n_active == 0 branch. */
            uint8_t raw_f1[REALMRUN_SIDES_SIZE];
            memset(raw_f1, 0, sizeof(raw_f1));
            const int act_f1[3] = {0, 2, 5};
            const char *nm_f1[3] = {"WhiteZero", "OrangeTwo", "BlueFive"};
            for (int k = 0; k < 3; k++) {
                uint8_t *rec = raw_f1 + (size_t)act_f1[k] * REALMRUN_SIDES_RECORD;
                rec[REALMRUN_SIDE_OFF_ACTIVE] = 1;
                strcpy((char *)(rec + REALMRUN_SIDE_OFF_NAME), nm_f1[k]);
            }
            realmrun_sides sides_f1;
            CHECK(realmrun_sides_parse(raw_f1, sizeof(raw_f1), &sides_f1) == REALMRUN_OK);

            realmrun_newgame_setup setup_f1;
            CHECK(realmrun_newgame_setup_init(&setup_f1, &sides_f1,
                                              REALMRUN_SETUP_SRC_PROVISIONAL) == REALMRUN_OK);
            /* Subcase 1a: Slot 0 = AI Lord, Slot 2 = Human (seat 1), Slot 5 = AI Warlord */
            CHECK(realmrun_newgame_setup_set_slot(&setup_f1, 0, REALMRUN_SLOT_AI_LORD) == REALMRUN_OK);
            CHECK(realmrun_newgame_setup_set_slot(&setup_f1, 2, REALMRUN_SLOT_HUMAN) == REALMRUN_OK);
            CHECK(realmrun_newgame_setup_set_slot(&setup_f1, 5, REALMRUN_SLOT_AI_WARLORD) == REALMRUN_OK);

            realmrun_seats seats_f1;
            realmrun_seats_init(&seats_f1, 8);
            unsigned mask_f1 = 0;
            CHECK(realmrun_newgame_setup_apply_seats(&setup_f1, &sides_f1, &seats_f1, &mask_f1) == REALMRUN_OK);
            CHECK(seats_f1.sides[0].type == REALMRUN_SIDE_AI && seats_f1.sides[0].ai_level == REALMRUN_AI_LORD);
            CHECK(seats_f1.sides[1].type == REALMRUN_SIDE_UNUSED);
            CHECK(seats_f1.sides[2].type == REALMRUN_SIDE_HUMAN && seats_f1.sides[2].player == 1);
            CHECK(seats_f1.sides[5].type == REALMRUN_SIDE_AI && seats_f1.sides[5].ai_level == REALMRUN_AI_WARLORD);

            char d_f1[1024];
            const int scn_act3[] = {1, 2, 3};
            realmrun_scenario *scn_f1 = open_fixture(d_f1, 6, 6, 8, cs8, 3, scn_act3, 3);
            realmrun_game_config c_f1 = cfg_seed(404);
            realmrun_session s_f1 = {0};
            CHECK(realmrun_session_init(&s_f1, scn_f1, &c_f1) == REALMRUN_OK);
            realmrun_session_attach_seats(&s_f1, &seats_f1);
            CHECK(realmrun_seats_invariants_ok(&seats_f1) == 1);
            CHECK(realmrun_seats_with_game_invariants_ok(&seats_f1, &s_f1.game) == 1);
            /* Active slots {0, 2, 5} map in order to active game sides {1, 2, 3} */
            CHECK(seats_f1.sides[1].type == REALMRUN_SIDE_AI &&
                  seats_f1.sides[1].ai_level == REALMRUN_AI_LORD &&
                  seats_f1.sides[1].colour == 0 &&
                  strcmp(seats_f1.sides[1].name, "WhiteZero") == 0);
            CHECK(seats_f1.sides[2].type == REALMRUN_SIDE_HUMAN &&
                  seats_f1.sides[2].player == 1 &&
                  seats_f1.sides[2].colour == 2 &&
                  strcmp(seats_f1.sides[2].name, "OrangeTwo") == 0);
            CHECK(seats_f1.sides[3].type == REALMRUN_SIDE_AI &&
                  seats_f1.sides[3].ai_level == REALMRUN_AI_WARLORD &&
                  seats_f1.sides[3].colour == 5 &&
                  strcmp(seats_f1.sides[3].name, "BlueFive") == 0);
            realmrun_session_free(&s_f1);

            /* Subcase 1b: Slot 0 = AI Lord, Slot 2 = Human (seat 1), Slot 5 = Human (seat 2):
             * slot 5 maps to gs 3 without clobbering slot 0's AI side at gs 1 */
            CHECK(realmrun_newgame_setup_set_slot(&setup_f1, 5, REALMRUN_SLOT_HUMAN) == REALMRUN_OK);
            realmrun_seats_init(&seats_f1, 8);
            CHECK(realmrun_newgame_setup_apply_seats(&setup_f1, &sides_f1, &seats_f1, &mask_f1) == REALMRUN_OK);
            CHECK(realmrun_session_init(&s_f1, scn_f1, &c_f1) == REALMRUN_OK);
            realmrun_session_attach_seats(&s_f1, &seats_f1);
            CHECK(realmrun_seats_invariants_ok(&seats_f1) == 1);
            CHECK(realmrun_seats_with_game_invariants_ok(&seats_f1, &s_f1.game) == 1);
            CHECK(seats_f1.sides[1].type == REALMRUN_SIDE_AI &&
                  seats_f1.sides[1].ai_level == REALMRUN_AI_LORD &&
                  seats_f1.sides[1].colour == 0 &&
                  strcmp(seats_f1.sides[1].name, "WhiteZero") == 0);
            CHECK(seats_f1.sides[2].type == REALMRUN_SIDE_HUMAN &&
                  seats_f1.sides[2].player == 1 &&
                  seats_f1.sides[2].colour == 2 &&
                  strcmp(seats_f1.sides[2].name, "OrangeTwo") == 0);
            CHECK(seats_f1.sides[3].type == REALMRUN_SIDE_HUMAN &&
                  seats_f1.sides[3].player == 2 &&
                  seats_f1.sides[3].colour == 5 &&
                  strcmp(seats_f1.sides[3].name, "BlueFive") == 0);

            /* Subcase 1c: n_active == 0 branch with slot 0 = AI:
             * non-UNUSED slots {0, 2, 5} map in slot order onto free sides {1, 2, 3} */
            realmrun_session_attach_seats(&s_f1, NULL);
            for (int gs = 1; gs < s_f1.game.side_count; gs++)
                s_f1.game.sides[gs].active = 0;
            s_f1.game.current = -1;
            realmrun_seats seats_f1_zero;
            realmrun_seats_init(&seats_f1_zero, 8);
            CHECK(realmrun_newgame_setup_apply_seats(&setup_f1, &sides_f1, &seats_f1_zero, &mask_f1) == REALMRUN_OK);
            CHECK(seats_f1_zero.slot_indexed == 1);
            realmrun_session_attach_seats(&s_f1, &seats_f1_zero);
            CHECK(seats_f1_zero.slot_indexed == 0);
            CHECK(realmrun_seats_invariants_ok(&seats_f1_zero) == 1);
            CHECK(realmrun_seats_with_game_invariants_ok(&seats_f1_zero, &s_f1.game) == 1);
            CHECK(seats_f1_zero.sides[1].type == REALMRUN_SIDE_AI &&
                  seats_f1_zero.sides[1].ai_level == REALMRUN_AI_LORD &&
                  seats_f1_zero.sides[1].colour == 0 &&
                  seats_f1_zero.sides[1].eliminated == 1);
            CHECK(seats_f1_zero.sides[2].type == REALMRUN_SIDE_HUMAN &&
                  seats_f1_zero.sides[2].player == 1 &&
                  seats_f1_zero.sides[2].colour == 2 &&
                  seats_f1_zero.sides[2].eliminated == 1);
            CHECK(seats_f1_zero.sides[3].type == REALMRUN_SIDE_HUMAN &&
                  seats_f1_zero.sides[3].player == 2 &&
                  seats_f1_zero.sides[3].colour == 5 &&
                  seats_f1_zero.sides[3].eliminated == 1);
            for (int gs = 4; gs < REALMRUN_SIDES_MAX; gs++)
                CHECK(seats_f1_zero.sides[gs].type == REALMRUN_SIDE_UNUSED);
            CHECK(seats_f1_zero.phase == REALMRUN_HOTSEAT_PHASE_DEFEAT &&
                  seats_f1_zero.defeat == 1);
            realmrun_session_free(&s_f1);

            /* PR111 r2 Finding 1 regressions:
             * (a) slot 0 OFF because SIDES.DAT has active slots {1, 3, 6},
             * (b) slot 0 OFF because player set {0=OFF, 2=HUMAN, 5=AI_WARLORD},
             * (c) active slots {0, 2, 7} (both when slot 7 is AI_WARLORD and
             *     when slot 7 is HUMAN with slot 0 = AI_LORD, in both
             *     n_active > 0 and n_active == 0). */
            {
                /* (a) Active slots {1, 3, 6} (slot 0 inactive/OFF) */
                uint8_t raw_136[REALMRUN_SIDES_SIZE];
                memset(raw_136, 0, sizeof(raw_136));
                const int act_136[3] = {1, 3, 6};
                const char *nm_136[3] = {"YellowOne", "RedThree", "CyanSix"};
                for (int k = 0; k < 3; k++) {
                    uint8_t *rec = raw_136 + (size_t)act_136[k] * REALMRUN_SIDES_RECORD;
                    rec[REALMRUN_SIDE_OFF_ACTIVE] = 1;
                    strcpy((char *)(rec + REALMRUN_SIDE_OFF_NAME), nm_136[k]);
                }
                realmrun_sides sides_136;
                CHECK(realmrun_sides_parse(raw_136, sizeof(raw_136), &sides_136) == REALMRUN_OK);
                realmrun_newgame_setup setup_136;
                CHECK(realmrun_newgame_setup_init(&setup_136, &sides_136,
                                                  REALMRUN_SETUP_SRC_PROVISIONAL) == REALMRUN_OK);
                CHECK(setup_136.control[0] == REALMRUN_SLOT_OFF);
                CHECK(realmrun_newgame_setup_set_slot(&setup_136, 1, REALMRUN_SLOT_AI_WARLORD) == REALMRUN_OK);
                CHECK(realmrun_newgame_setup_set_slot(&setup_136, 3, REALMRUN_SLOT_HUMAN) == REALMRUN_OK);
                CHECK(realmrun_newgame_setup_set_slot(&setup_136, 6, REALMRUN_SLOT_HUMAN) == REALMRUN_OK);

                realmrun_seats seats_136;
                realmrun_seats_init(&seats_136, 8);
                unsigned mask_136 = 0;
                CHECK(realmrun_newgame_setup_apply_seats(&setup_136, &sides_136, &seats_136, &mask_136) == REALMRUN_OK);
                CHECK(seats_136.sides[0].type == REALMRUN_SIDE_UNUSED);
                CHECK(seats_136.slot_indexed == 1);

                realmrun_session s_136 = {0};
                CHECK(realmrun_session_init(&s_136, scn_f1, &c_f1) == REALMRUN_OK);
                realmrun_session_attach_seats(&s_136, &seats_136);
                CHECK(seats_136.slot_indexed == 0);
                CHECK(realmrun_seats_invariants_ok(&seats_136) == 1);
                CHECK(realmrun_seats_with_game_invariants_ok(&seats_136, &s_136.game) == 1);
                CHECK(seats_136.sides[1].type == REALMRUN_SIDE_AI &&
                      seats_136.sides[1].ai_level == REALMRUN_AI_WARLORD &&
                      seats_136.sides[1].colour == 1 &&
                      strcmp(seats_136.sides[1].name, "YellowOne") == 0);
                CHECK(seats_136.sides[2].type == REALMRUN_SIDE_HUMAN &&
                      seats_136.sides[2].player == 1 &&
                      seats_136.sides[2].colour == 3 &&
                      strcmp(seats_136.sides[2].name, "RedThree") == 0);
                CHECK(seats_136.sides[3].type == REALMRUN_SIDE_HUMAN &&
                      seats_136.sides[3].player == 2 &&
                      seats_136.sides[3].colour == 6 &&
                      strcmp(seats_136.sides[3].name, "CyanSix") == 0);
                realmrun_session_free(&s_136);

                /* (b) {0=OFF, 2=HUMAN, 5=AI_WARLORD} on active slots {0, 2, 5} */
                realmrun_newgame_setup setup_0off = setup_f1;
                CHECK(realmrun_newgame_setup_set_slot(&setup_0off, 0, REALMRUN_SLOT_OFF) == REALMRUN_OK);
                CHECK(realmrun_newgame_setup_set_slot(&setup_0off, 2, REALMRUN_SLOT_HUMAN) == REALMRUN_OK);
                CHECK(realmrun_newgame_setup_set_slot(&setup_0off, 5, REALMRUN_SLOT_AI_WARLORD) == REALMRUN_OK);

                realmrun_seats seats_0off;
                realmrun_seats_init(&seats_0off, 8);
                unsigned mask_0off = 0;
                CHECK(realmrun_newgame_setup_apply_seats(&setup_0off, &sides_f1, &seats_0off, &mask_0off) == REALMRUN_OK);
                CHECK(seats_0off.sides[0].type == REALMRUN_SIDE_UNUSED);
                CHECK(seats_0off.slot_indexed == 1);

                realmrun_session s_0off = {0};
                CHECK(realmrun_session_init(&s_0off, scn_f1, &c_f1) == REALMRUN_OK);
                /* Compact active sides to {1, 2} (2 active sides) */
                s_0off.game.sides[3].active = 0;
                realmrun_session_attach_seats(&s_0off, &seats_0off);
                CHECK(realmrun_seats_invariants_ok(&seats_0off) == 1);
                CHECK(realmrun_seats_with_game_invariants_ok(&seats_0off, &s_0off.game) == 1);
                CHECK(seats_0off.sides[1].type == REALMRUN_SIDE_HUMAN &&
                      seats_0off.sides[1].player == 1 &&
                      seats_0off.sides[1].colour == 2 &&
                      strcmp(seats_0off.sides[1].name, "OrangeTwo") == 0);
                CHECK(seats_0off.sides[2].type == REALMRUN_SIDE_AI &&
                      seats_0off.sides[2].ai_level == REALMRUN_AI_WARLORD &&
                      seats_0off.sides[2].colour == 5 &&
                      strcmp(seats_0off.sides[2].name, "BlueFive") == 0);
                CHECK(seats_0off.sides[3].type == REALMRUN_SIDE_UNUSED);
                realmrun_session_free(&s_0off);

                /* (c) Active slots {0, 2, 7} in both n_active > 0 and n_active == 0 */
                uint8_t raw_027[REALMRUN_SIDES_SIZE];
                memset(raw_027, 0, sizeof(raw_027));
                const int act_027[3] = {0, 2, 7};
                const char *nm_027[3] = {"WhiteZero", "OrangeTwo", "BlackSeven"};
                for (int k = 0; k < 3; k++) {
                    uint8_t *rec = raw_027 + (size_t)act_027[k] * REALMRUN_SIDES_RECORD;
                    rec[REALMRUN_SIDE_OFF_ACTIVE] = 1;
                    strcpy((char *)(rec + REALMRUN_SIDE_OFF_NAME), nm_027[k]);
                }
                realmrun_sides sides_027;
                CHECK(realmrun_sides_parse(raw_027, sizeof(raw_027), &sides_027) == REALMRUN_OK);
                realmrun_newgame_setup setup_027;
                CHECK(realmrun_newgame_setup_init(&setup_027, &sides_027,
                                                  REALMRUN_SETUP_SRC_PROVISIONAL) == REALMRUN_OK);

                /* (c1) Slot 0 = HUMAN, Slot 2 = AI_LORD, Slot 7 = AI_WARLORD */
                CHECK(realmrun_newgame_setup_set_slot(&setup_027, 0, REALMRUN_SLOT_HUMAN) == REALMRUN_OK);
                CHECK(realmrun_newgame_setup_set_slot(&setup_027, 2, REALMRUN_SLOT_AI_LORD) == REALMRUN_OK);
                CHECK(realmrun_newgame_setup_set_slot(&setup_027, 7, REALMRUN_SLOT_AI_WARLORD) == REALMRUN_OK);

                realmrun_seats seats_027_ai;
                realmrun_seats_init(&seats_027_ai, 8);
                CHECK(realmrun_newgame_setup_apply_seats(&setup_027, &sides_027, &seats_027_ai, NULL) == REALMRUN_OK);
                realmrun_session s_027 = {0};
                CHECK(realmrun_session_init(&s_027, scn_f1, &c_f1) == REALMRUN_OK);
                for (int gs = 1; gs < s_027.game.side_count; gs++)
                    s_027.game.sides[gs].active = 0;
                s_027.game.current = -1;
                /* n_active == 0: slot 7 (AI_WARLORD) maps to gs=3 and is NOT dropped */
                realmrun_session_attach_seats(&s_027, &seats_027_ai);
                CHECK(realmrun_seats_invariants_ok(&seats_027_ai) == 1);
                CHECK(realmrun_seats_with_game_invariants_ok(&seats_027_ai, &s_027.game) == 1);
                CHECK(seats_027_ai.sides[1].type == REALMRUN_SIDE_HUMAN &&
                      seats_027_ai.sides[1].colour == 0 &&
                      seats_027_ai.sides[1].eliminated == 1);
                CHECK(seats_027_ai.sides[2].type == REALMRUN_SIDE_AI &&
                      seats_027_ai.sides[2].ai_level == REALMRUN_AI_LORD &&
                      seats_027_ai.sides[2].colour == 2 &&
                      seats_027_ai.sides[2].eliminated == 1);
                CHECK(seats_027_ai.sides[3].type == REALMRUN_SIDE_AI &&
                      seats_027_ai.sides[3].ai_level == REALMRUN_AI_WARLORD &&
                      seats_027_ai.sides[3].colour == 7 &&
                      strcmp(seats_027_ai.sides[3].name, "BlackSeven") == 0 &&
                      seats_027_ai.sides[3].eliminated == 1);

                /* (c2) Slot 0 = AI_LORD, Slot 2 = AI_KNIGHT, Slot 7 = HUMAN:
                 * in both n_active > 0 and n_active == 0, slot 7 maps to gs=3
                 * and NEVER clobbers slot 0's AI_LORD at gs=1 */
                CHECK(realmrun_newgame_setup_set_slot(&setup_027, 0, REALMRUN_SLOT_AI_LORD) == REALMRUN_OK);
                CHECK(realmrun_newgame_setup_set_slot(&setup_027, 2, REALMRUN_SLOT_AI_KNIGHT) == REALMRUN_OK);
                CHECK(realmrun_newgame_setup_set_slot(&setup_027, 7, REALMRUN_SLOT_HUMAN) == REALMRUN_OK);

                realmrun_seats seats_027_h;
                realmrun_seats_init(&seats_027_h, 8);
                CHECK(realmrun_newgame_setup_apply_seats(&setup_027, &sides_027, &seats_027_h, NULL) == REALMRUN_OK);
                realmrun_session_attach_seats(&s_027, NULL);
                realmrun_session_attach_seats(&s_027, &seats_027_h);
                CHECK(realmrun_seats_invariants_ok(&seats_027_h) == 1);
                CHECK(realmrun_seats_with_game_invariants_ok(&seats_027_h, &s_027.game) == 1);
                CHECK(seats_027_h.sides[1].type == REALMRUN_SIDE_AI &&
                      seats_027_h.sides[1].ai_level == REALMRUN_AI_LORD &&
                      seats_027_h.sides[1].colour == 0 &&
                      seats_027_h.sides[1].eliminated == 1);
                CHECK(seats_027_h.sides[2].type == REALMRUN_SIDE_AI &&
                      seats_027_h.sides[2].ai_level == REALMRUN_AI_KNIGHT &&
                      seats_027_h.sides[2].colour == 2 &&
                      seats_027_h.sides[2].eliminated == 1);
                CHECK(seats_027_h.sides[3].type == REALMRUN_SIDE_HUMAN &&
                      seats_027_h.sides[3].player == 1 &&
                      seats_027_h.sides[3].colour == 7 &&
                      strcmp(seats_027_h.sides[3].name, "BlackSeven") == 0 &&
                      seats_027_h.sides[3].eliminated == 1);
                realmrun_session_free(&s_027);

                /* Also verify n_active > 0 with {0=AI_LORD, 2=AI_KNIGHT, 7=HUMAN} */
                CHECK(realmrun_session_init(&s_027, scn_f1, &c_f1) == REALMRUN_OK);
                realmrun_seats_init(&seats_027_h, 8);
                CHECK(realmrun_newgame_setup_apply_seats(&setup_027, &sides_027, &seats_027_h, NULL) == REALMRUN_OK);
                realmrun_session_attach_seats(&s_027, &seats_027_h);
                CHECK(realmrun_seats_invariants_ok(&seats_027_h) == 1);
                CHECK(realmrun_seats_with_game_invariants_ok(&seats_027_h, &s_027.game) == 1);
                CHECK(seats_027_h.sides[1].type == REALMRUN_SIDE_AI &&
                      seats_027_h.sides[1].ai_level == REALMRUN_AI_LORD &&
                      seats_027_h.sides[1].colour == 0);
                CHECK(seats_027_h.sides[2].type == REALMRUN_SIDE_AI &&
                      seats_027_h.sides[2].ai_level == REALMRUN_AI_KNIGHT &&
                      seats_027_h.sides[2].colour == 2);
                CHECK(seats_027_h.sides[3].type == REALMRUN_SIDE_HUMAN &&
                      seats_027_h.sides[3].player == 1 &&
                      seats_027_h.sides[3].colour == 7);
                realmrun_session_free(&s_027);
            }

            /* Finding 4: standalone realmrun_newgame_setup_apply_game preserves
             * seats.session_attached == 0 (allowing standalone seats mutators) and
             * rejects re-application on an already-applied game without stripping
             * cities or stacks. */
            const realmrun_sides *scn_sides = realmrun_scenario_sides(scn_f1);
            realmrun_newgame_setup setup_g;
            CHECK(realmrun_newgame_setup_init(&setup_g, scn_sides,
                                              REALMRUN_SETUP_SRC_PROVISIONAL) == REALMRUN_OK);
            CHECK(realmrun_newgame_setup_set_slot(&setup_g, 1, REALMRUN_SLOT_HUMAN) == REALMRUN_OK);
            CHECK(realmrun_newgame_setup_set_slot(&setup_g, 2, REALMRUN_SLOT_HUMAN) == REALMRUN_OK);
            CHECK(realmrun_newgame_setup_set_slot(&setup_g, 3, REALMRUN_SLOT_OFF) == REALMRUN_OK);

            realmrun_game g_standalone = {0};
            CHECK(realmrun_game_init(&g_standalone, scn_f1, &c_f1) == REALMRUN_OK);
            int st_s1 = realmrun_stack_spawn(&g_standalone.stacks, 1, 0, 0, REALMRUN_MOVE_LAND);
            int st_s3 = realmrun_stack_spawn(&g_standalone.stacks, 3, 2, 0, REALMRUN_MOVE_LAND);
            CHECK(st_s1 >= 0 && st_s3 >= 0);

            realmrun_seats seats_standalone;
            realmrun_seats_init(&seats_standalone, 8);
            unsigned mask_standalone = 0;
            CHECK(realmrun_newgame_setup_apply_game(&setup_g, scn_sides, &g_standalone,
                                                    &seats_standalone, &mask_standalone) == REALMRUN_OK);
            /* Standalone seats stays detached (session_attached == 0) so standalone mutators work */
            CHECK(seats_standalone.session_attached == 0);
            CHECK(realmrun_seats_invariants_ok(&seats_standalone) == 1);
            CHECK(realmrun_seats_with_game_invariants_ok(&seats_standalone, &g_standalone) == 1);
            CHECK(realmrun_seats_confirm(&seats_standalone) == 1);
            CHECK(realmrun_seats_confirm(&seats_standalone) == 1);
            CHECK(realmrun_seats_advance_turn(&seats_standalone) == REALMRUN_OK &&
                  seats_standalone.active == 2);
            CHECK(realmrun_seats_resign(&seats_standalone, 2) == REALMRUN_OK);

            /* Re-applying apply_game to g_standalone is rejected atomically:
             * side 1's city, stack, and treasury remain intact. */
            realmrun_newgame_setup setup_g2 = setup_g;
            CHECK(realmrun_newgame_setup_set_slot(&setup_g2, 1, REALMRUN_SLOT_OFF) == REALMRUN_OK);
            CHECK(realmrun_newgame_setup_set_slot(&setup_g2, 2, REALMRUN_SLOT_HUMAN) == REALMRUN_OK);
            CHECK(realmrun_newgame_setup_set_slot(&setup_g2, 3, REALMRUN_SLOT_HUMAN) == REALMRUN_OK);
            realmrun_seats snap_standalone = seats_standalone;
            unsigned snap_mask_st = mask_standalone;
            CHECK(realmrun_newgame_setup_apply_game(&setup_g2, scn_sides, &g_standalone,
                                                    &seats_standalone, &mask_standalone) == REALMRUN_E_INVALID);
            CHECK(g_standalone.sides[1].active == 1 && g_standalone.sides[1].treasury == c_f1.start_treasury);
            CHECK(g_standalone.cities.cities[0].side == 1);
            CHECK(realmrun_stack_at_const(&g_standalone.stacks, st_s1) != NULL);
            CHECK(memcmp(&seats_standalone, &snap_standalone, sizeof(seats_standalone)) == 0);
            CHECK(mask_standalone == snap_mask_st);

            realmrun_game_free(&g_standalone);
            realmrun_scenario_close(scn_f1);
            cleanup_fixture(d_f1);
        }
    }
    test_allied_shared_fog_and_winner();
    TEST_EXIT();
}
