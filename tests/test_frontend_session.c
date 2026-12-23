/* SPDX-License-Identifier: GPL-3.0-or-later */
/* T-M6-05a front-end session glue; synthetic fixtures only, no original bytes.
 * Mirrors the fixture recipe of tests/test_session.c / test_scn_session.sh. */
#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE
#include "test_util.h"

#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../src/core/campaign_game.h"
#include "../src/core/frontend_session.h"
#include "../src/core/savegame.h"
#include "../src/core/scenario.h"
#include "../src/core/sha256.h"
#include "../src/core/diplo_game.h"

/* ------------------------------------------------------------------ */
/* Synthetic scenario fixture (same shape as tests/test_session.c)      */
/* ------------------------------------------------------------------ */

typedef struct {
    const char *name;
    uint16_t    x, y;
    int         side;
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
    r[REALMRUN_CITY_OFF_LEVEL]  = 2;
    r[REALMRUN_CITY_OFF_INCOME] = 5;
    r[REALMRUN_CITY_OFF_OWNER]  = (uint8_t)c->side;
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

static void make_fixture(char *dir_out, unsigned W, unsigned H, unsigned stride,
                         const city_spec *cities, int ncities,
                         const int *active, int nactive)
{
    const char *tmpdir = getenv("TMPDIR");
    char tmpl[1024];
    int len = snprintf(tmpl, sizeof(tmpl), "%s/realmrun-fes-XXXXXX",
                       tmpdir && *tmpdir ? tmpdir : ".");
    if (len < 0 || (size_t)len >= sizeof(tmpl)) exit(2);
    char *dir = mkdtemp(tmpl);
    CHECK(dir != NULL);
    if (!dir) exit(2);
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
}

static void cleanup_fixture(const char *dir)
{
    const char *names[] = {"MAP.DAT", "CITY.DAT", "SIDES.DAT", "SITE.DAT",
                           "RUIN.DAT", "TERRAIN.DAT"};
    char path[1024];
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        snprintf(path, sizeof(path), "%s/%s", dir, names[i]);
        unlink(path);
    }
    rmdir(dir);
}

/* One-ruin RUIN.DAT (same record shape as tests/test_hud.c). */
static void write_ruins(const char *dir, unsigned rx, unsigned ry)
{
    uint8_t ruin[2 + REALMRUN_RUIN_STRIDE];
    memset(ruin, 0, sizeof(ruin));
    put_u16le(ruin, 0, 1);
    put_u16le(ruin, 2 + REALMRUN_RUIN_X, (uint16_t)rx);
    put_u16le(ruin, 2 + REALMRUN_RUIN_Y, (uint16_t)ry);
    write_file(dir, "RUIN.DAT", ruin, sizeof(ruin));
}

static void unlink_ruin_dat(const char *dir)
{
    char path[1100]; /* dir (<=1023) + "/RUIN.DAT" fits */
    snprintf(path, sizeof(path), "%s/RUIN.DAT", dir);
    unlink(path);
}

/* Save the session via the glue and read the file back into a malloc'd buffer. */
static uint8_t *save_and_read(realmrun_frontend_session *fs, const char *path, size_t *out_len)
{
    CHECK(realmrun_frontend_session_save_file(fs, path) == REALMRUN_OK);
    FILE *f = fopen(path, "rb");
    CHECK(f != NULL);
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = malloc(n > 0 ? (size_t)n : 1);
    CHECK(buf && fread(buf, 1, (size_t)n, f) == (size_t)n);
    fclose(f);
    *out_len = (size_t)n;
    return buf;
}

static realmrun_frontend_session *alloc_fs(void)
{
    realmrun_frontend_session *fs = calloc(1, sizeof(*fs));
    CHECK(fs != NULL);
    return fs;
}

static void test_invalid_and_lifecycle(const realmrun_frontend_opts *opts_in,
                                       const char *savea)
{
    realmrun_frontend_opts opts = *opts_in;
    realmrun_frontend_session *fs = alloc_fs();
    CHECK(realmrun_frontend_session_open(NULL, &opts) == REALMRUN_E_INVALID);
    CHECK(realmrun_frontend_session_open(fs, NULL) == REALMRUN_E_INVALID);
    realmrun_frontend_opts bad = opts;
    bad.scenario_dir = NULL;
    CHECK(realmrun_frontend_session_open(fs, &bad) == REALMRUN_E_INVALID);
    bad = opts;
    bad.scenario_dir = "/no/such/scenario/dir";
    CHECK(realmrun_frontend_session_open(fs, &bad) != REALMRUN_OK);
    bad = opts;
    bad.ai_difficulty = 4;
    CHECK(realmrun_frontend_session_open(fs, &bad) == REALMRUN_E_INVALID);
    bad = opts;
    bad.ai_difficulty = -1;
    CHECK(realmrun_frontend_session_open(fs, &bad) == REALMRUN_E_INVALID);
    bad = opts;
    bad.ai_difficulty = INT_MAX;
    CHECK(realmrun_frontend_session_open(fs, &bad) == REALMRUN_E_INVALID);
    bad = opts;
    bad.ai_difficulty = INT_MIN;
    CHECK(realmrun_frontend_session_open(fs, &bad) == REALMRUN_E_INVALID);
    bad = opts;
    bad.ai_mask = 1u; /* side 0 (neutral) cannot be AI */
    CHECK(realmrun_frontend_session_open(fs, &bad) == REALMRUN_E_INVALID);
    bad = opts;
    bad.ai_mask = (1u << REALMRUN_GAME_MAX_SIDES); /* bit >= side_count is invalid */
    CHECK(realmrun_frontend_session_open(fs, &bad) == REALMRUN_E_INVALID);
    /* Accessors on a never-opened handle are safe. */
    CHECK(realmrun_frontend_session_current_side(fs) == -1);
    CHECK(realmrun_frontend_session_side_count(fs) == 0);
    CHECK(realmrun_frontend_session_end_turn(fs) == -1);
    CHECK(realmrun_frontend_session_save_file(fs, savea) == REALMRUN_E_INVALID);

    /* --- open + render + turn-begin lifecycle (T-M6-05c §3.6) --------- */
    CHECK(realmrun_frontend_session_open(fs, &opts) == REALMRUN_OK);
    CHECK(realmrun_frontend_session_current_side(fs) == 1); /* lowest active */
    CHECK(realmrun_frontend_session_side_count(fs) == REALMRUN_GAME_MAX_SIDES);
    CHECK(realmrun_frontend_session_palette(fs) != NULL);
    /* Fresh open immediately runs begin_turn for starting side 1 (city income +5
     * credited, fog revealed around side 1's city at (0,0)), while side 2 has
     * not yet begun its turn. */
    CHECK(fs->session.game.sides[1].treasury == 105);
    CHECK(fs->session.game.sides[2].treasury == 100);
    CHECK(realmrun_fog_visible(&fs->session.game.fog, 1, 0, 0) == 1);
    CHECK(realmrun_fog_visible(&fs->session.game.fog, 2, 5, 5) == 0);

    enum { FBW = 64, FBH = 48 };
    uint8_t *fb = calloc(FBW * FBH, 1);
    CHECK(fb != NULL);
    realmrun_frontend_session_set_viewport(fs, FBW, FBH);
    realmrun_frontend_session_render(fs, fb, FBW, FBH); /* must not crash / escape fb */
    /* NULL / zero-size render is a safe no-op. */
    realmrun_frontend_session_render(fs, NULL, FBW, FBH);
    realmrun_frontend_session_render(fs, fb, 0, 0);
    free(fb);

    /* --- end-turn advances exactly one side and begins the new side's turn --- */
    CHECK(realmrun_frontend_session_end_turn(fs) == -1); /* no winner yet */
    CHECK(realmrun_frontend_session_current_side(fs) == 2);
    /* Side 2's turn is immediately begun after side 1's end_turn. */
    CHECK(fs->session.game.sides[2].treasury == 105);
    CHECK(realmrun_fog_visible(&fs->session.game.fog, 2, 5, 5) == 1);
    CHECK(realmrun_frontend_session_end_turn(fs) == -1);
    CHECK(realmrun_frontend_session_current_side(fs) == 1); /* wrapped round */
    CHECK(fs->session.game.turn == 2);
    CHECK(fs->session.game.sides[1].treasury > 105); /* round-2 begin_turn ran for side 1 */

    realmrun_frontend_session_close(fs);
    free(fs);

    /* --- ai-sides parse/validation errors ----------------------------- */
    unsigned pmask = 0;
    CHECK(realmrun_frontend_session_parse_ai_sides(NULL, 8, &pmask) == REALMRUN_E_INVALID);
    CHECK(realmrun_frontend_session_parse_ai_sides("1", 8, NULL) == REALMRUN_E_INVALID);
    CHECK(realmrun_frontend_session_parse_ai_sides("", 8, &pmask) == REALMRUN_E_INVALID);
    CHECK(realmrun_frontend_session_parse_ai_sides("1", 1, &pmask) == REALMRUN_E_INVALID);
    CHECK(realmrun_frontend_session_parse_ai_sides("0", 8, &pmask) == REALMRUN_E_INVALID);
    CHECK(realmrun_frontend_session_parse_ai_sides("-1", 8, &pmask) == REALMRUN_E_INVALID);
    CHECK(realmrun_frontend_session_parse_ai_sides("8", 8, &pmask) == REALMRUN_E_INVALID);
    CHECK(realmrun_frontend_session_parse_ai_sides("9", 8, &pmask) == REALMRUN_E_INVALID);
    CHECK(realmrun_frontend_session_parse_ai_sides("3", 3, &pmask) == REALMRUN_E_INVALID);
    CHECK(realmrun_frontend_session_parse_ai_sides("1,", 8, &pmask) == REALMRUN_E_INVALID);
    CHECK(realmrun_frontend_session_parse_ai_sides(",1", 8, &pmask) == REALMRUN_E_INVALID);
    CHECK(realmrun_frontend_session_parse_ai_sides("1,,2", 8, &pmask) == REALMRUN_E_INVALID);
    CHECK(realmrun_frontend_session_parse_ai_sides("foo", 8, &pmask) == REALMRUN_E_INVALID);
    CHECK(realmrun_frontend_session_parse_ai_sides("1,bar", 8, &pmask) == REALMRUN_E_INVALID);
    CHECK(realmrun_frontend_session_parse_ai_sides("1,2x", 8, &pmask) == REALMRUN_E_INVALID);
    CHECK(realmrun_frontend_session_parse_ai_sides(" 1", 8, &pmask) == REALMRUN_E_INVALID);
    CHECK(realmrun_frontend_session_parse_ai_sides("1,2", 8, &pmask) == REALMRUN_OK);
    CHECK(pmask == ((1u << 1) | (1u << 2)));
    CHECK(realmrun_frontend_session_parse_ai_sides("2", 8, &pmask) == REALMRUN_OK);
    CHECK(pmask == (1u << 2));
    CHECK(realmrun_frontend_session_parse_ai_sides("1,3,7", 8, &pmask) == REALMRUN_OK);
    CHECK(pmask == ((1u << 1) | (1u << 3) | (1u << 7)));

    /* 'none' parses to mask 0 */
    CHECK(realmrun_frontend_session_parse_ai_sides("none", 8, &pmask) == REALMRUN_OK);
    CHECK(pmask == 0);
    CHECK(realmrun_frontend_session_parse_ai_sides("none,", 8, &pmask) == REALMRUN_E_INVALID);
    CHECK(realmrun_frontend_session_parse_ai_sides("none,1", 8, &pmask) == REALMRUN_E_INVALID);
    CHECK(realmrun_frontend_session_parse_ai_sides("NONE", 8, &pmask) == REALMRUN_E_INVALID);

    /* side_count bounds: 2 <= side_count <= REALMRUN_GAME_MAX_SIDES (9) */
    CHECK(realmrun_frontend_session_parse_ai_sides("1", REALMRUN_GAME_MAX_SIDES + 1, &pmask) == REALMRUN_E_INVALID);
    CHECK(realmrun_frontend_session_parse_ai_sides("1", 100, &pmask) == REALMRUN_E_INVALID);
    CHECK(realmrun_frontend_session_parse_ai_sides("1", 0, &pmask) == REALMRUN_E_INVALID);
    CHECK(realmrun_frontend_session_parse_ai_sides("1", -1, &pmask) == REALMRUN_E_INVALID);
    CHECK(realmrun_frontend_session_parse_ai_sides("none", REALMRUN_GAME_MAX_SIDES + 1, &pmask) == REALMRUN_E_INVALID);
    CHECK(realmrun_frontend_session_parse_ai_sides("none", 0, &pmask) == REALMRUN_E_INVALID);
    CHECK(realmrun_frontend_session_parse_ai_sides("none", 1, &pmask) == REALMRUN_E_INVALID);
    CHECK(realmrun_frontend_session_parse_ai_sides("1", REALMRUN_GAME_MAX_SIDES, &pmask) == REALMRUN_OK);
    CHECK(pmask == (1u << 1));

    /* --- ai-difficulty validation (including overflow) --------------- */
    CHECK(realmrun_frontend_session_validate_ai_difficulty(1) == REALMRUN_OK);
    CHECK(realmrun_frontend_session_validate_ai_difficulty(2) == REALMRUN_OK);
    CHECK(realmrun_frontend_session_validate_ai_difficulty(3) == REALMRUN_OK);
    CHECK(realmrun_frontend_session_validate_ai_difficulty(0) == REALMRUN_E_INVALID);
    CHECK(realmrun_frontend_session_validate_ai_difficulty(4) == REALMRUN_E_INVALID);
    CHECK(realmrun_frontend_session_validate_ai_difficulty(-1) == REALMRUN_E_INVALID);
    CHECK(realmrun_frontend_session_validate_ai_difficulty(INT_MAX) == REALMRUN_E_INVALID);
    CHECK(realmrun_frontend_session_validate_ai_difficulty(INT_MIN) == REALMRUN_E_INVALID);
}

static void test_ai_sides_and_roundtrip(const realmrun_frontend_opts *opts_in,
                                        const char *dir, const char *savea,
                                        const char *saveb, const char *bigpath)
{
    realmrun_frontend_opts opts = *opts_in;

    /* --- pure human hotseat via 'none' advances one side per input --- */
    realmrun_frontend_opts none_opts = opts;
    none_opts.have_ai_mask = 1;
    CHECK(realmrun_frontend_session_parse_ai_sides("none", 8, &none_opts.ai_mask) == REALMRUN_OK);
    CHECK(none_opts.ai_mask == 0);
    realmrun_frontend_session *none_fs = alloc_fs();
    CHECK(realmrun_frontend_session_open(none_fs, &none_opts) == REALMRUN_OK);
    CHECK(realmrun_frontend_session_current_side(none_fs) == 1);
    CHECK(realmrun_frontend_session_end_turn(none_fs) == -1);
    CHECK(realmrun_frontend_session_current_side(none_fs) == 2);
    CHECK(realmrun_frontend_session_end_turn(none_fs) == -1);
    CHECK(realmrun_frontend_session_current_side(none_fs) == 1);
    realmrun_frontend_session_close(none_fs);
    free(none_fs);

    /* --- auto-advance lands on the next human side -------------------- */
    realmrun_frontend_opts auto_opts = opts;
    auto_opts.have_ai_mask = 1;
    auto_opts.ai_mask = (1u << 2); /* side 1 human, side 2 AI */
    realmrun_frontend_session *auto_fs = alloc_fs();
    CHECK(realmrun_frontend_session_open(auto_fs, &auto_opts) == REALMRUN_OK);
    CHECK(realmrun_frontend_session_current_side(auto_fs) == 1);
    CHECK(auto_fs->session.game.turn == 1);
    /* Ending human side 1's turn auto-advances AI side 2 and lands back on human side 1. */
    CHECK(realmrun_frontend_session_end_turn(auto_fs) == -1);
    CHECK(realmrun_frontend_session_current_side(auto_fs) == 1);
    CHECK(auto_fs->session.game.turn == 2);
    realmrun_frontend_session_close(auto_fs);
    free(auto_fs);

    /* --- all-AI bound = one round ------------------------------------- */
    realmrun_frontend_opts all_ai_opts = opts;
    all_ai_opts.have_ai_mask = 1;
    all_ai_opts.ai_mask = 0xFEu; /* all player sides AI */
    realmrun_frontend_session *all_fs = alloc_fs();
    CHECK(realmrun_frontend_session_open(all_fs, &all_ai_opts) == REALMRUN_OK);
    CHECK(realmrun_frontend_session_current_side(all_fs) == 1);
    CHECK(all_fs->session.game.turn == 1);
    /* One end-turn input steps exactly one full round (side 1 then side 2) and halts. */
    CHECK(realmrun_frontend_session_end_turn(all_fs) == -1);
    CHECK(realmrun_frontend_session_current_side(all_fs) == 1);
    CHECK(all_fs->session.game.turn == 2);
    /* Next input steps exactly another full round. */
    CHECK(realmrun_frontend_session_end_turn(all_fs) == -1);
    CHECK(realmrun_frontend_session_current_side(all_fs) == 1);
    CHECK(all_fs->session.game.turn == 3);
    realmrun_frontend_session_close(all_fs);
    free(all_fs);

    /* --- elimination mid-round: bound prevents second step on any side - */
    char elim_dir[1024];
    const city_spec elim_cs[] = {{"Home", 0, 0, 1}, {"Other", 5, 5, 2}};
    const int elim_active[] = {1, 2, 3};
    make_fixture(elim_dir, 6, 6, 8, elim_cs, 2, elim_active, 3);

    realmrun_frontend_opts elim_opts = opts;
    elim_opts.scenario_dir = elim_dir;
    elim_opts.have_ai_mask = 1;
    elim_opts.ai_mask = (1u << 1) | (1u << 2) | (1u << 3); /* all 3 AI */
    realmrun_frontend_session *elim_fs = alloc_fs();
    CHECK(realmrun_frontend_session_open(elim_fs, &elim_opts) == REALMRUN_OK);
    CHECK(realmrun_frontend_session_current_side(elim_fs) == 1);
    CHECK(elim_fs->session.game.turn == 1);
    CHECK(elim_fs->session.game.sides[1].active == 1);
    CHECK(elim_fs->session.game.sides[2].active == 1);
    CHECK(elim_fs->session.game.sides[3].active == 1);

    CHECK(realmrun_frontend_session_end_turn(elim_fs) == -1);
    CHECK(realmrun_frontend_session_current_side(elim_fs) == 1);
    CHECK(elim_fs->session.game.turn == 2);
    CHECK(elim_fs->session.game.sides[3].active == 0);

    CHECK(realmrun_frontend_session_end_turn(elim_fs) == -1);
    CHECK(realmrun_frontend_session_current_side(elim_fs) == 1);
    CHECK(elim_fs->session.game.turn == 3);

    realmrun_frontend_session_close(elim_fs);
    free(elim_fs);
    cleanup_fixture(elim_dir);

    /* --- save / load round trip is byte-identical --------------------- */
    realmrun_frontend_session *fs = alloc_fs();
    realmrun_frontend_session *loaded = alloc_fs();
    CHECK(realmrun_frontend_session_open(fs, &opts) == REALMRUN_OK);
    size_t na = 0;
    uint8_t *a = save_and_read(fs, savea, &na);

    realmrun_frontend_opts lopts = opts;
    lopts.load_path = savea;
    CHECK(realmrun_frontend_session_open(loaded, &lopts) == REALMRUN_OK);
    CHECK(realmrun_frontend_session_current_side(loaded) ==
          realmrun_frontend_session_current_side(fs));
    CHECK(loaded->session.game.sides[1].treasury == fs->session.game.sides[1].treasury);
    size_t nb = 0;
    uint8_t *b = save_and_read(loaded, saveb, &nb);
    CHECK(a && b && na == nb && na > 0 && memcmp(a, b, na) == 0);
    free(a);
    free(b);
    realmrun_frontend_session_close(loaded);
    realmrun_frontend_session_close(fs);
    free(fs);

    /* --- completeness-audit round trip (2026-11-15) -------------------- */
    {
        char qdir[1024];
        const city_spec q_cs[] = { {"QuestHome", 0, 0, 1}, {"QuestFoe", 5, 5, 2} };
        const int q_active[] = { 1, 2 };
        make_fixture(qdir, 6, 6, 8, q_cs, 2, q_active, 2);
        write_ruins(qdir, 3, 3);

        realmrun_frontend_opts qopts;
        memset(&qopts, 0, sizeof qopts);
        qopts.scenario_dir = qdir;
        qopts.seed = 11;
        qopts.start_treasury = 100;

        realmrun_frontend_session *q = alloc_fs();
        CHECK(realmrun_frontend_session_open(q, &qopts) == REALMRUN_OK);
        int side = realmrun_frontend_session_current_side(q);
        CHECK(side == 1);
        int qs = -1;
        CHECK(realmrun_frontend_take_quest_for_side(q, side,
                                                    REALMRUN_QUEST_EASY,
                                                    &qs) == 1);
        CHECK(qs >= 0 && qs < REALMRUN_QUEST_SLOTS);
        CHECK(q->session.game.quests[side].quests[qs].active == 1);

        realmrun_placement rp;
        CHECK(realmrun_placement_get(realmrun_scenario_ruins(q->scn), 0,
                                     &rp) == REALMRUN_OK);
        int si = realmrun_stack_spawn(&q->session.game.stacks, side,
                                      rp.x, rp.y, REALMRUN_MOVE_LAND);
        CHECK(si >= 0);
        realmrun_unit qu = { 4, 4, 0, 0, 0, 0, 0, 0 };
        CHECK(realmrun_stack_add_unit(&q->session.game.stacks.stacks[si],
                                      qu) == REALMRUN_OK);
        realmrun_ruin_table rt;
        memset(&rt, 0, sizeof rt);
        rt.weight[REALMRUN_RUIN_NOTHING] = 1;
        CHECK(realmrun_ruin_search_apply(&q->ruin_search, q->scn,
                                         &q->session.game, side, si,
                                         &rt, NULL) == REALMRUN_RUIN_SEARCH_OK);
        CHECK(realmrun_ruin_search_done(&q->ruin_search, 0) == 1);
        realmrun_frontend_mark_ruin_seen_searched(q, side, 0);
        CHECK(realmrun_frontend_ruin_seen_searched(q, side, 0) == 1);

        realmrun_item qitem;
        memset(&qitem, 0, sizeof qitem);
        strcpy(qitem.name, "Audit token");
        qitem.occupied = 1;
        qitem.combat_bonus = 3;
        CHECK(realmrun_frontend_drop_ground_item(q, rp.x, rp.y, &qitem,
                                                 0) == 1);
        CHECK(realmrun_frontend_has_ground_item_at(q, rp.x, rp.y) == 1);

        realmrun_hero qh;
        realmrun_hero_init(&qh, "Audit hero");
        int qhs = side;
        q->session.game.heroes = &qh;
        q->session.game.hero_count = 1;
        q->session.game.hero_sides = &qhs;
        realmrun_diplo_snapshot snap;
        realmrun_diplo_game_snapshot(&q->session.game, &snap);
        CHECK(snap.hero_count[side] == 1);
        q->session.game.heroes = NULL;
        q->session.game.hero_count = 0;
        q->session.game.hero_sides = NULL;

        char qsave[1100], qsave2[1100];
        snprintf(qsave, sizeof qsave, "%s/q.save", qdir);
        snprintf(qsave2, sizeof qsave2, "%s/q2.save", qdir);
        size_t qa_len = 0;
        uint8_t *qa = save_and_read(q, qsave, &qa_len);

        realmrun_frontend_opts qload = qopts;
        qload.load_path = qsave;
        realmrun_frontend_session *ql = alloc_fs();
        CHECK(realmrun_frontend_session_open(ql, &qload) == REALMRUN_OK);
        CHECK(realmrun_ruin_search_done(&ql->ruin_search, 0) == 1);
        CHECK(realmrun_frontend_ruin_seen_searched(ql, side, 0) == 1);
        CHECK(ql->session.game.quests[side].quests[qs].active == 1);
        CHECK(q->quest_target_kind[side][qs] == 2);
        CHECK(ql->quest_target_kind[side][qs] == q->quest_target_kind[side][qs]);
        CHECK(realmrun_frontend_has_ground_item_at(ql, rp.x, rp.y) == 1);
        size_t qb_len = 0;
        uint8_t *qb = save_and_read(ql, qsave2, &qb_len);
        CHECK(qa && qb && qa_len == qb_len && qa_len > 0 &&
              memcmp(qa, qb, qa_len) == 0);
        free(qa);
        free(qb);
        unlink(qsave);
        unlink(qsave2);
        unlink_ruin_dat(qdir);
        realmrun_frontend_session_close(ql);
        realmrun_frontend_session_close(q);
        free(ql);
        free(q);
        cleanup_fixture(qdir);
    }

    /* --- load error paths --------------------------------------------- */
    lopts = opts;
    lopts.load_path = "/no/such/save/file";
    memset(loaded, 0, sizeof(*loaded));
    CHECK(realmrun_frontend_session_open(loaded, &lopts) == REALMRUN_E_NOT_FOUND);

    write_file(dir, "a.save", (const uint8_t *)"garbage-not-a-save", 18);
    lopts.load_path = savea;
    memset(loaded, 0, sizeof(*loaded));
    CHECK(realmrun_frontend_session_open(loaded, &lopts) != REALMRUN_OK);

    FILE *big = fopen(bigpath, "wb");
    CHECK(big != NULL);
    if (big) {
        CHECK(fseek(big, (long)REALMRUN_FRONTEND_LOAD_MAX, SEEK_SET) == 0);
        fputc(0, big); /* size == cap + 1 */
        fclose(big);
    }
    lopts.load_path = bigpath;
    memset(loaded, 0, sizeof(*loaded));
    CHECK(realmrun_frontend_session_open(loaded, &lopts) == REALMRUN_E_INVALID);
    free(loaded);

    unlink(savea);
    unlink(saveb);
    unlink(bigpath);
}

static void test_hotseat_and_finding_3_9(const char *savea, const char *saveb,
                                         const realmrun_frontend_opts *opts_in)
{
    realmrun_frontend_opts opts = *opts_in;

    /* --- T-M4-06 slice 1: hotseat turn flow via frontend_session ------ */
    {
        char hs_dir[1024];
        const city_spec hs_cs[] = {
            {"Cap1", 10, 12, 1},
            {"CapAI", 3, 3, 2},
            {"Cap3", 20, 18, 3}
        };
        const int hs_active[] = {1, 2, 3};
        make_fixture(hs_dir, 32, 32, 32, hs_cs, 3, hs_active, 3);

        realmrun_seats seats;
        realmrun_seats_init(&seats, 8);
        realmrun_seats_set_hotseat(&seats, 1);
        int rebound = -1;
        CHECK(realmrun_seats_pad_added(&seats, 10, "HS-GUID-1", "HS-SN-1", &rebound) == REALMRUN_OK);
        CHECK(realmrun_seats_pad_added(&seats, 11, "HS-GUID-2", "HS-SN-2", &rebound) == REALMRUN_OK);
        CHECK(realmrun_seats_assign_human(&seats, 1, "Alice", 1, 10) == REALMRUN_OK);
        CHECK(realmrun_seats_set_ai(&seats, 2, REALMRUN_AI_KNIGHT) == REALMRUN_OK);
        CHECK(realmrun_seats_assign_human(&seats, 3, "Bob", 3, 11) == REALMRUN_OK);

        realmrun_frontend_opts hs_opts;
        memset(&hs_opts, 0, sizeof(hs_opts));
        hs_opts.scenario_dir = hs_dir;
        hs_opts.seed = 123;
        hs_opts.start_treasury = 100;
        hs_opts.tile_px = 16;
        hs_opts.seats = &seats;

        realmrun_frontend_session *hs = alloc_fs();
        CHECK(realmrun_frontend_session_open(hs, &hs_opts) == REALMRUN_OK);
        realmrun_frontend_session_set_viewport(hs, 128, 96);
        CHECK(hs->view.scroll_x == 10 * 16 + 8 - 128 / 2);
        CHECK(hs->view.scroll_y == 12 * 16 + 8 - 96 / 2);

        CHECK(realmrun_frontend_session_current_side(hs) == 1);
        CHECK(realmrun_frontend_session_banner_up(hs) == 1);
        CHECK(realmrun_frontend_session_modals_up(hs) == 0);
        CHECK(realmrun_frontend_session_sprites_hidden(hs) == 1);
        CHECK(realmrun_frontend_session_stack_palette_hidden(hs) == 1);

        CHECK(realmrun_frontend_session_end_turn(hs) == -1);
        CHECK(realmrun_frontend_session_resign(hs) == REALMRUN_E_INVALID);

        CHECK(realmrun_frontend_session_confirm(hs) == 1);
        CHECK(realmrun_frontend_session_banner_up(hs) == 0);
        CHECK(realmrun_frontend_session_modals_up(hs) == 1);
        CHECK(realmrun_frontend_session_sprites_hidden(hs) == 0);
        CHECK(realmrun_frontend_session_stack_palette_hidden(hs) == 0);
        CHECK(realmrun_frontend_session_end_turn(hs) == -1);
        CHECK(realmrun_frontend_session_resign(hs) == REALMRUN_E_INVALID);

        CHECK(realmrun_frontend_session_confirm(hs) == 1);
        CHECK(realmrun_frontend_session_modals_up(hs) == 0);

        char hs_save[1100];
        snprintf(hs_save, sizeof(hs_save), "%s/hs.save", hs_dir);
        CHECK(realmrun_frontend_session_save_file(hs, hs_save) == REALMRUN_OK);
        {
            realmrun_seats loaded_seats;
            realmrun_seats_init(&loaded_seats, 1);
            realmrun_frontend_opts load_opts;
            memset(&load_opts, 0, sizeof(load_opts));
            load_opts.scenario_dir = hs_dir;
            load_opts.load_path = hs_save;
            load_opts.tile_px = 16;
            load_opts.seats = &loaded_seats;
            realmrun_frontend_session *hs_loaded = alloc_fs();
            CHECK(realmrun_frontend_session_open(hs_loaded, &load_opts) == REALMRUN_OK);
            realmrun_frontend_session_set_viewport(hs_loaded, 128, 96);
            CHECK(hs_loaded->have_ai_mask == 1);
            CHECK(hs_loaded->ai_mask == (1u << 2));
            CHECK(hs_loaded->view.scroll_x == 10 * 16 + 8 - 128 / 2);
            CHECK(hs_loaded->view.scroll_y == 12 * 16 + 8 - 96 / 2);
            CHECK(realmrun_frontend_session_end_turn(hs_loaded) == -1);
            CHECK(realmrun_frontend_session_current_side(hs_loaded) == 3);
            CHECK(realmrun_frontend_session_banner_up(hs_loaded) == 1);
            CHECK(realmrun_frontend_session_confirm(hs_loaded) == 1);
            CHECK(realmrun_frontend_session_confirm(hs_loaded) == 1);
            CHECK(realmrun_frontend_session_resign(hs_loaded) == REALMRUN_OK);
            CHECK(!realmrun_frontend_session_is_defeated(hs_loaded));
            CHECK(realmrun_frontend_session_current_side(hs_loaded) == 1);
            realmrun_frontend_session_close(hs_loaded);
            free(hs_loaded);
        }
        unlink(hs_save);

        realmrun_seats_pad_removed(&seats, 10);
        CHECK(realmrun_frontend_session_is_paused(hs) == 1);
        CHECK(realmrun_frontend_session_end_turn(hs) == -1);
        CHECK(realmrun_frontend_session_current_side(hs) == 1);

        CHECK(realmrun_seats_claim_active(&seats, 11) == REALMRUN_OK);
        CHECK(realmrun_frontend_session_is_paused(hs) == 0);

        CHECK(realmrun_frontend_session_end_turn(hs) == -1);
        CHECK(realmrun_frontend_session_current_side(hs) == 3);
        CHECK(realmrun_frontend_session_banner_up(hs) == 1);
        CHECK(realmrun_frontend_session_sprites_hidden(hs) == 1);
        CHECK(hs->view.scroll_x == 20 * 16 + 8 - 128 / 2);
        CHECK(hs->view.scroll_y == 18 * 16 + 8 - 96 / 2);

        CHECK(realmrun_frontend_session_confirm(hs) == 1);
        CHECK(realmrun_frontend_session_confirm(hs) == 1);
        CHECK(seats.ai_turns_advanced == 1);
        CHECK(realmrun_frontend_session_resign(hs) == REALMRUN_OK);
        CHECK(!realmrun_frontend_session_is_defeated(hs));
        CHECK(realmrun_frontend_session_current_side(hs) == 1);
        CHECK(realmrun_frontend_session_banner_up(hs) == 1);
        CHECK(seats.ai_turns_advanced == 1);

        CHECK(realmrun_frontend_session_confirm(hs) == 1);
        CHECK(realmrun_frontend_session_confirm(hs) == 1);
        CHECK(realmrun_frontend_session_resign(hs) == REALMRUN_OK);
        CHECK(realmrun_frontend_session_is_defeated(hs) == 1);
        CHECK(seats.ai_turns_advanced == 1);

        realmrun_frontend_session_attach_seats(hs, NULL);
        CHECK(realmrun_frontend_session_is_defeated(hs) == 0);

        realmrun_frontend_session_close(hs);
        free(hs);

        /* Finding 3 & 9 */
        {
            realmrun_seats s_guard;
            realmrun_seats_init(&s_guard, 8);
            CHECK(realmrun_seats_assign_human(&s_guard, 1, "H1", 1, REALMRUN_INSTANCE_KMT) == REALMRUN_OK);
            realmrun_seats s_snap = s_guard;
            realmrun_frontend_opts bad_opts = hs_opts;
            bad_opts.seats = &s_guard;
            bad_opts.ai_mask = 1u;
            realmrun_frontend_session *bad_fs = alloc_fs();
            CHECK(realmrun_frontend_session_open(bad_fs, &bad_opts) == REALMRUN_E_INVALID);
            CHECK(memcmp(&s_guard, &s_snap, sizeof(s_snap)) == 0);
            free(bad_fs);

            realmrun_seats s_exp;
            realmrun_seats_init(&s_exp, 8);
            CHECK(realmrun_seats_assign_human(&s_exp, 1, "H1", 1, REALMRUN_INSTANCE_KMT) == REALMRUN_OK);
            CHECK(realmrun_seats_assign_human(&s_exp, 3, "H3", 3, REALMRUN_INSTANCE_KMT) == REALMRUN_OK);
            realmrun_frontend_opts exp_opts = hs_opts;
            exp_opts.seats = &s_exp;
            exp_opts.have_ai_mask = 1;
            exp_opts.ai_mask = (1u << 1) | (1u << 2);
            realmrun_frontend_session *exp_fs = alloc_fs();
            CHECK(realmrun_frontend_session_open(exp_fs, &exp_opts) == REALMRUN_OK);
            CHECK(realmrun_frontend_session_current_side(exp_fs) == 3);
            CHECK(s_exp.active == 3 && s_exp.ai_turns_advanced == 2);
            realmrun_frontend_session_close(exp_fs);
            free(exp_fs);

            realmrun_seats s_res;
            realmrun_seats_init(&s_res, 8);
            CHECK(realmrun_seats_assign_human(&s_res, 1, "H1", 1, REALMRUN_INSTANCE_KMT) == REALMRUN_OK);
            CHECK(realmrun_seats_set_ai(&s_res, 2, REALMRUN_AI_KNIGHT) == REALMRUN_OK);
            CHECK(realmrun_seats_assign_human(&s_res, 3, "H3", 3, REALMRUN_INSTANCE_KMT) == REALMRUN_OK);
            realmrun_frontend_opts res_opts = hs_opts;
            res_opts.seats = &s_res;
            realmrun_frontend_session *res_fs = alloc_fs();
            CHECK(realmrun_frontend_session_open(res_fs, &res_opts) == REALMRUN_OK);
            CHECK(realmrun_frontend_session_confirm(res_fs) == 1);
            CHECK(realmrun_frontend_session_confirm(res_fs) == 1);
            CHECK(realmrun_frontend_session_resign(res_fs) == REALMRUN_OK);
            CHECK(realmrun_frontend_session_current_side(res_fs) == 3);
            CHECK(s_res.active == 3 && s_res.ai_turns_advanced == 1);
            realmrun_frontend_session_close(res_fs);
            free(res_fs);

            realmrun_seats s_ai;
            realmrun_seats_init(&s_ai, 8);
            CHECK(realmrun_seats_assign_human(&s_ai, 1, "H1", 1, REALMRUN_INSTANCE_KMT) == REALMRUN_OK);
            CHECK(realmrun_seats_set_ai(&s_ai, 2, REALMRUN_AI_KNIGHT) == REALMRUN_OK);
            CHECK(realmrun_seats_assign_human(&s_ai, 3, "H3", 3, REALMRUN_INSTANCE_KMT) == REALMRUN_OK);
            realmrun_frontend_opts ai_opts = hs_opts;
            ai_opts.seats = &s_ai;
            realmrun_frontend_session *ai_fs = alloc_fs();
            CHECK(realmrun_frontend_session_open(ai_fs, &ai_opts) == REALMRUN_OK);
            CHECK(realmrun_session_end_turn(&ai_fs->session) == -1);
            CHECK(ai_fs->session.game.current == 2 && ai_fs->session.game.turn == 1);
            CHECK(s_ai.phase == REALMRUN_HOTSEAT_PHASE_AI);
            size_t n_ai1 = 0, n_ai2 = 0;
            uint8_t *b_ai1 = save_and_read(ai_fs, hs_save, &n_ai1);
            realmrun_frontend_session_close(ai_fs);
            memset(ai_fs, 0, sizeof(*ai_fs));

            realmrun_seats s_ai_loaded;
            realmrun_seats_init(&s_ai_loaded, 1);
            realmrun_frontend_opts ai_lopts = hs_opts;
            ai_lopts.load_path = hs_save;
            ai_lopts.seats = &s_ai_loaded;
            CHECK(realmrun_frontend_session_open(ai_fs, &ai_lopts) == REALMRUN_OK);
            CHECK(realmrun_frontend_session_current_side(ai_fs) == 2);
            CHECK(ai_fs->session.game.turn == 1);
            CHECK(s_ai_loaded.phase == REALMRUN_HOTSEAT_PHASE_AI && s_ai_loaded.active == -1);
            char hs_save2[1100];
            snprintf(hs_save2, sizeof(hs_save2), "%s/hs2.save", hs_dir);
            uint8_t *b_ai2 = save_and_read(ai_fs, hs_save2, &n_ai2);
            CHECK(b_ai1 && b_ai2 && n_ai1 == n_ai2 && memcmp(b_ai1, b_ai2, n_ai1) == 0);
            free(b_ai1);
            free(b_ai2);
            unlink(hs_save2);

            CHECK(realmrun_frontend_session_end_turn(ai_fs) == -1);
            CHECK(realmrun_frontend_session_current_side(ai_fs) == 3);
            CHECK(s_ai_loaded.active == 3 && realmrun_frontend_session_banner_up(ai_fs) == 1);
            realmrun_frontend_session_close(ai_fs);
            free(ai_fs);
            unlink(hs_save);

            /* Round 3 fix1 & fix3 + byte-identical save->load->save round-trips */
            {
                char rsave1[1100], rsave2[1100];
                snprintf(rsave1, sizeof(rsave1), "%s/r1.save", hs_dir);
                snprintf(rsave2, sizeof(rsave2), "%s/r2.save", hs_dir);

                realmrun_seats sp_2h;
                realmrun_seats_init(&sp_2h, 8);
                CHECK(realmrun_seats_pad_added(&sp_2h, 30, "G30", "S30", NULL) == REALMRUN_OK);
                CHECK(realmrun_seats_pad_added(&sp_2h, 31, "G31", "S31", NULL) == REALMRUN_OK);
                realmrun_seats_prefill(&sp_2h, REALMRUN_AI_KNIGHT);
                realmrun_frontend_opts o_2h = hs_opts;
                o_2h.seats = &sp_2h;
                o_2h.have_ai_mask = 1;
                o_2h.ai_mask = (1u << 2);
                realmrun_frontend_session *fs_2h = alloc_fs();
                realmrun_frontend_session *fs_2h_load = alloc_fs();
                CHECK(realmrun_frontend_session_open(fs_2h, &o_2h) == REALMRUN_OK);
                CHECK(sp_2h.sides[0].type == REALMRUN_SIDE_UNUSED);
                CHECK(sp_2h.sides[1].type == REALMRUN_SIDE_HUMAN && sp_2h.sides[1].player == 1 && sp_2h.sides[1].instance == 30);
                CHECK(sp_2h.sides[2].type == REALMRUN_SIDE_AI);
                CHECK(sp_2h.sides[3].type == REALMRUN_SIDE_HUMAN && sp_2h.sides[3].player == 2 && sp_2h.sides[3].instance == 31);
                size_t n1 = 0, n2 = 0;
                uint8_t *b1 = save_and_read(fs_2h, rsave1, &n1);
                realmrun_seats sp_2h_load;
                realmrun_seats_init(&sp_2h_load, 1);
                realmrun_frontend_opts o_2h_load = hs_opts;
                o_2h_load.load_path = rsave1;
                o_2h_load.seats = &sp_2h_load;
                CHECK(realmrun_frontend_session_open(fs_2h_load, &o_2h_load) == REALMRUN_OK);
                uint8_t *b2 = save_and_read(fs_2h_load, rsave2, &n2);
                CHECK(b1 && b2 && n1 == n2 && memcmp(b1, b2, n1) == 0);
                free(b1); free(b2);
                unlink(rsave1); unlink(rsave2);
                realmrun_frontend_session_close(fs_2h_load);
                realmrun_frontend_session_close(fs_2h);
                free(fs_2h_load);
                free(fs_2h);

                realmrun_seats sp_inact;
                realmrun_seats_init(&sp_inact, 8);
                CHECK(realmrun_seats_assign_human(&sp_inact, 6, "Moved", 6, REALMRUN_INSTANCE_KMT) == REALMRUN_OK);
                realmrun_frontend_opts o_inact = hs_opts;
                o_inact.seats = &sp_inact;
                realmrun_frontend_session *fs_inact = alloc_fs();
                CHECK(realmrun_frontend_session_open(fs_inact, &o_inact) == REALMRUN_OK);
                CHECK(!realmrun_frontend_session_is_defeated(fs_inact));
                CHECK(sp_inact.sides[6].type == REALMRUN_SIDE_UNUSED && sp_inact.sides[6].eliminated == 0);
                CHECK(sp_inact.sides[1].type == REALMRUN_SIDE_HUMAN && sp_inact.sides[1].eliminated == 0);
                CHECK(sp_inact.active == 1 && realmrun_frontend_session_banner_up(fs_inact) == 1);
                realmrun_frontend_session_close(fs_inact);
                free(fs_inact);

                realmrun_seats sp_all_ai;
                realmrun_seats_init(&sp_all_ai, 8);
                realmrun_frontend_opts o_all_ai = hs_opts;
                o_all_ai.seats = &sp_all_ai;
                o_all_ai.have_ai_mask = 1;
                o_all_ai.ai_mask = (1u << 1) | (1u << 2) | (1u << 3);
                realmrun_frontend_session *fs_all_ai = alloc_fs();
                realmrun_frontend_session *fs_all_ai_load = alloc_fs();
                CHECK(realmrun_frontend_session_open(fs_all_ai, &o_all_ai) == REALMRUN_OK);
                CHECK(realmrun_frontend_session_current_side(fs_all_ai) == 1);
                CHECK(fs_all_ai->session.game.turn == 1);
                CHECK(sp_all_ai.phase == REALMRUN_HOTSEAT_PHASE_AI && sp_all_ai.active == -1);
                CHECK(sp_all_ai.turn == 1 && sp_all_ai.ai_turns_advanced == 0);
                b1 = save_and_read(fs_all_ai, rsave1, &n1);
                realmrun_seats sp_all_ai_load;
                realmrun_seats_init(&sp_all_ai_load, 1);
                realmrun_frontend_opts o_all_ai_load = hs_opts;
                o_all_ai_load.load_path = rsave1;
                o_all_ai_load.seats = &sp_all_ai_load;
                CHECK(realmrun_frontend_session_open(fs_all_ai_load, &o_all_ai_load) == REALMRUN_OK);
                CHECK(realmrun_frontend_session_current_side(fs_all_ai_load) == 1);
                CHECK(fs_all_ai_load->session.game.turn == 1);
                b2 = save_and_read(fs_all_ai_load, rsave2, &n2);
                CHECK(b1 && b2 && n1 == n2 && memcmp(b1, b2, n1) == 0);
                free(b1); free(b2);
                unlink(rsave1); unlink(rsave2);
                realmrun_frontend_session_close(fs_all_ai_load);
                realmrun_frontend_session_close(fs_all_ai);
                free(fs_all_ai_load);
                free(fs_all_ai);

                realmrun_seats sp_def;
                realmrun_seats_init(&sp_def, 8);
                CHECK(realmrun_seats_assign_human(&sp_def, 1, "OnlyH", 1, REALMRUN_INSTANCE_KMT) == REALMRUN_OK);
                realmrun_frontend_opts o_def = hs_opts;
                o_def.seats = &sp_def;
                realmrun_frontend_session *fs_def = alloc_fs();
                realmrun_frontend_session *fs_def_load = alloc_fs();
                CHECK(realmrun_frontend_session_open(fs_def, &o_def) == REALMRUN_OK);
                CHECK(realmrun_frontend_session_confirm(fs_def) == 1);
                CHECK(realmrun_frontend_session_confirm(fs_def) == 1);
                CHECK(realmrun_frontend_session_resign(fs_def) == REALMRUN_OK);
                CHECK(realmrun_frontend_session_is_defeated(fs_def) == 1);
                CHECK(sp_def.phase == REALMRUN_HOTSEAT_PHASE_DEFEAT && sp_def.defeat == 1);
                b1 = save_and_read(fs_def, rsave1, &n1);
                realmrun_seats sp_def_load;
                realmrun_seats_init(&sp_def_load, 1);
                realmrun_frontend_opts o_def_load = hs_opts;
                o_def_load.load_path = rsave1;
                o_def_load.seats = &sp_def_load;
                CHECK(realmrun_frontend_session_open(fs_def_load, &o_def_load) == REALMRUN_OK);
                CHECK(realmrun_frontend_session_is_defeated(fs_def_load) == 1);
                CHECK(sp_def_load.phase == REALMRUN_HOTSEAT_PHASE_DEFEAT && sp_def_load.defeat == 1);
                b2 = save_and_read(fs_def_load, rsave2, &n2);
                CHECK(b1 && b2 && n1 == n2 && memcmp(b1, b2, n1) == 0);
                free(b1); free(b2);
                unlink(rsave1); unlink(rsave2);
                realmrun_frontend_session_close(fs_def_load);
                realmrun_frontend_session_close(fs_def);
                free(fs_def_load);
                free(fs_def);
            }
        }

        cleanup_fixture(hs_dir);
    }

    /* Finding 2 & Finding 3: 2-side resign and SEC_SEATS preservation */
    {
        realmrun_seats s2;
        realmrun_seats_init(&s2, 8);
        CHECK(realmrun_seats_assign_human(&s2, 1, "H1", 1, REALMRUN_INSTANCE_KMT) == REALMRUN_OK);
        CHECK(realmrun_seats_assign_human(&s2, 2, "H2", 2, REALMRUN_INSTANCE_KMT) == REALMRUN_OK);
        realmrun_frontend_opts o2 = opts;
        o2.seats = &s2;
        realmrun_frontend_session *fs2 = alloc_fs();
        CHECK(realmrun_frontend_session_open(fs2, &o2) == REALMRUN_OK);
        CHECK(realmrun_frontend_session_confirm(fs2) == 1);
        CHECK(realmrun_frontend_session_confirm(fs2) == 1);
        CHECK(realmrun_frontend_session_resign(fs2) == REALMRUN_OK);
        CHECK(realmrun_frontend_session_current_side(fs2) == 2);
        CHECK(s2.active == 2 && realmrun_frontend_session_banner_up(fs2) == 1);
        CHECK(realmrun_frontend_session_confirm(fs2) == 1);
        CHECK(s2.phase == REALMRUN_HOTSEAT_PHASE_MODALS && s2.sides[1].eliminated == 1);
        size_t n2a = 0, n2b = 0;
        uint8_t *b2a = save_and_read(fs2, savea, &n2a);
        realmrun_seats s2_load;
        realmrun_seats_init(&s2_load, 1);
        realmrun_frontend_opts o2_load = o2;
        o2_load.load_path = savea;
        o2_load.seats = &s2_load;
        o2_load.have_ai_mask = 1;
        o2_load.ai_mask = (1u << 2);
        realmrun_frontend_session *fs2_load = alloc_fs();
        CHECK(realmrun_frontend_session_open(fs2_load, &o2_load) == REALMRUN_OK);
        CHECK(fs2_load->ai_mask == 0u);
        CHECK(s2_load.phase == REALMRUN_HOTSEAT_PHASE_MODALS);
        CHECK(s2_load.sides[1].type == REALMRUN_SIDE_HUMAN && s2_load.sides[1].eliminated == 1);
        CHECK(s2_load.sides[2].type == REALMRUN_SIDE_HUMAN && s2_load.sides[2].eliminated == 0);
        uint8_t *b2b = save_and_read(fs2_load, saveb, &n2b);
        CHECK(b2a && b2b && n2a == n2b && memcmp(b2a, b2b, n2a) == 0);
        free(b2a);
        free(b2b);
        unlink(savea);
        unlink(saveb);
        realmrun_frontend_session_close(fs2_load);
        memset(fs2_load, 0, sizeof(*fs2_load));

        CHECK(realmrun_frontend_session_confirm(fs2) == 1);
        CHECK(realmrun_frontend_session_resign(fs2) == REALMRUN_OK);
        CHECK(realmrun_frontend_session_is_defeated(fs2) == 1);
        CHECK(fs2->session.game.current == -1);
        b2a = save_and_read(fs2, savea, &n2a);
        realmrun_seats_init(&s2_load, 1);
        CHECK(realmrun_frontend_session_open(fs2_load, &o2_load) == REALMRUN_OK);
        CHECK(realmrun_frontend_session_is_defeated(fs2_load) == 1);
        CHECK(s2_load.phase == REALMRUN_HOTSEAT_PHASE_DEFEAT && s2_load.defeat == 1);
        b2b = save_and_read(fs2_load, saveb, &n2b);
        CHECK(b2a && b2b && n2a == n2b && memcmp(b2a, b2b, n2a) == 0);
        free(b2a);
        free(b2b);
        unlink(savea);
        unlink(saveb);
        realmrun_frontend_session_close(fs2_load);
        realmrun_frontend_session_close(fs2);
        free(fs2_load);
        free(fs2);
    }
}

static void test_round5_and_codepatch(const realmrun_frontend_opts *opts_in,
                                    const char *savea)
{
    realmrun_frontend_opts opts = *opts_in;

    /* Round 5 fixes (fix1 & fix5) */
    {
        char f5_dir[1024];
        const city_spec f5_cs[] = {
            {"Cap1", 10, 12, 1},
            {"Cap2", 16, 20, 2},
            {"Cap3", 20, 18, 3}
        };
        const int f5_active[] = {1, 2, 3};
        make_fixture(f5_dir, 32, 32, 32, f5_cs, 3, f5_active, 3);

        realmrun_seats s_f1;
        realmrun_seats_init(&s_f1, 8);
        realmrun_frontend_opts o_f1;
        memset(&o_f1, 0, sizeof(o_f1));
        o_f1.scenario_dir = f5_dir;
        o_f1.seed = 42;
        o_f1.start_treasury = 100;
        o_f1.tile_px = 16;
        o_f1.seats = &s_f1;
        o_f1.have_ai_mask = 1;
        o_f1.ai_mask = (1u << 2) | (1u << 4);

        realmrun_frontend_session *fs_f1 = alloc_fs();
        CHECK(realmrun_frontend_session_open(fs_f1, &o_f1) == REALMRUN_OK);
        CHECK(s_f1.sides[0].type == REALMRUN_SIDE_UNUSED);
        CHECK(s_f1.sides[1].type == REALMRUN_SIDE_HUMAN && !s_f1.sides[1].eliminated);
        CHECK(s_f1.sides[2].type == REALMRUN_SIDE_AI && !s_f1.sides[2].eliminated);
        CHECK(s_f1.sides[3].type == REALMRUN_SIDE_HUMAN && !s_f1.sides[3].eliminated);
        CHECK(s_f1.sides[4].type == REALMRUN_SIDE_UNUSED);
        CHECK(fs_f1->ai_mask == (1u << 2));
        CHECK(realmrun_frontend_session_current_side(fs_f1) == 1);
        CHECK(s_f1.active == 1 && s_f1.phase == REALMRUN_HOTSEAT_PHASE_BANNER);
        CHECK(realmrun_seats_with_game_invariants_ok(&s_f1, &fs_f1->session.game) == 1);

        CHECK(realmrun_seats_set_human(&s_f1, 2) == REALMRUN_OK);
        CHECK(realmrun_seats_set_ai(&s_f1, 3, REALMRUN_AI_KNIGHT) == REALMRUN_OK);
        CHECK(realmrun_frontend_session_confirm(fs_f1) == 1);
        CHECK(realmrun_frontend_session_confirm(fs_f1) == 1);
        CHECK(realmrun_frontend_session_end_turn(fs_f1) == -1);
        CHECK(realmrun_frontend_session_current_side(fs_f1) == 2);
        CHECK(fs_f1->ai_mask == (1u << 3));
        CHECK(s_f1.active == 2 && s_f1.phase == REALMRUN_HOTSEAT_PHASE_BANNER);
        CHECK(realmrun_frontend_session_confirm(fs_f1) == 1);
        CHECK(realmrun_frontend_session_confirm(fs_f1) == 1);
        CHECK(realmrun_frontend_session_end_turn(fs_f1) == -1);
        CHECK(realmrun_frontend_session_current_side(fs_f1) == 1);
        CHECK(s_f1.active == 1 && s_f1.phase == REALMRUN_HOTSEAT_PHASE_BANNER);
        CHECK(realmrun_seats_with_game_invariants_ok(&s_f1, &fs_f1->session.game) == 1);

        realmrun_frontend_session_close(fs_f1);
        free(fs_f1);
        cleanup_fixture(f5_dir);
    }

    /* 12-wire3a: codepatch defaults, overrides & save persistence */
    {
        realmrun_frontend_opts o_cp = opts;
        realmrun_frontend_session *fs_cp = alloc_fs();
        CHECK(realmrun_frontend_session_open(fs_cp, &o_cp) == REALMRUN_OK);
        CHECK(fs_cp->codepatch.master == 1);
        CHECK(fs_cp->cfg.codepatch == &fs_cp->codepatch);
        CHECK(fs_cp->session.codepatch == &fs_cp->codepatch);
        CHECK(fs_cp->session.game.codepatch == &fs_cp->codepatch);
        CHECK(realmrun_codepatch_enabled(&fs_cp->codepatch, REALMRUN_CODEPATCH_F01) == 1);
        CHECK(realmrun_codepatch_enabled(&fs_cp->codepatch, REALMRUN_CODEPATCH_F13) == 1);
        CHECK(realmrun_codepatch_enabled(&fs_cp->codepatch, REALMRUN_CODEPATCH_F20) == 0);
        realmrun_frontend_session_close(fs_cp);
        memset(fs_cp, 0, sizeof(*fs_cp));

        realmrun_codepatch custom;
        realmrun_codepatch_defaults(&custom);
        custom.group[REALMRUN_CODEPATCH_G_PRODUCTION_TIME] = 1;
        custom.group[REALMRUN_CODEPATCH_G_CITY] = 0;
        o_cp.codepatch = &custom;
        CHECK(realmrun_frontend_session_open(fs_cp, &o_cp) == REALMRUN_OK);
        CHECK(fs_cp->codepatch.master == 1);
        CHECK(realmrun_codepatch_enabled(&fs_cp->codepatch, REALMRUN_CODEPATCH_F20) == 1);
        CHECK(realmrun_codepatch_enabled(&fs_cp->codepatch, REALMRUN_CODEPATCH_F13) == 0);
        CHECK(realmrun_frontend_session_save_file(fs_cp, savea) == REALMRUN_OK);
        realmrun_frontend_session_close(fs_cp);
        memset(fs_cp, 0, sizeof(*fs_cp));

        realmrun_codepatch vanilla = {0};
        o_cp.codepatch = &vanilla;
        CHECK(realmrun_frontend_session_open(fs_cp, &o_cp) == REALMRUN_OK);
        CHECK(fs_cp->codepatch.master == 0);
        CHECK(realmrun_codepatch_enabled(&fs_cp->codepatch, REALMRUN_CODEPATCH_F01) == 0);
        realmrun_frontend_session_close(fs_cp);
        free(fs_cp);

        realmrun_frontend_opts o_cp_load = opts;
        o_cp_load.load_path = savea;
        o_cp_load.codepatch = &vanilla;
        realmrun_frontend_session *fs_cp_load = alloc_fs();
        CHECK(realmrun_frontend_session_open(fs_cp_load, &o_cp_load) == REALMRUN_OK);
        CHECK(fs_cp_load->codepatch.master == 1);
        CHECK(realmrun_codepatch_enabled(&fs_cp_load->codepatch, REALMRUN_CODEPATCH_F20) == 1);
        CHECK(realmrun_codepatch_enabled(&fs_cp_load->codepatch, REALMRUN_CODEPATCH_F13) == 0);
        realmrun_frontend_session_close(fs_cp_load);
        free(fs_cp_load);
        unlink(savea);
    }
}

static void test_setup_carry_and_quests(void)
{
    /* T-M4-06 slice 2 */
    {
        char s2_dir[1024];
        const city_spec s2_cs[] = {
            {"Cap1", 10, 12, 1},
            {"Cap2", 16, 20, 2},
            {"Cap3", 20, 18, 3}
        };
        const int s2_active[] = {0, 2, 5, REALMRUN_SIDES_NEUTRAL_SLOT};
        make_fixture(s2_dir, 32, 32, 32, s2_cs, 3, s2_active, 4);

        realmrun_scenario *scn_tmp = NULL;
        CHECK(realmrun_scenario_open(&scn_tmp, s2_dir) == REALMRUN_OK);
        const realmrun_sides *sides_s2 = realmrun_scenario_sides(scn_tmp);
        CHECK(sides_s2 != NULL && realmrun_sides_active_count(sides_s2) == 3);

        realmrun_newgame_setup setup_s2;
        CHECK(realmrun_newgame_setup_init(&setup_s2, sides_s2,
                                          REALMRUN_SETUP_SRC_PROVISIONAL) == REALMRUN_OK);
        CHECK(realmrun_newgame_setup_set_slot(&setup_s2, 0, REALMRUN_SLOT_AI_KNIGHT) == REALMRUN_OK);
        CHECK(realmrun_newgame_setup_set_slot(&setup_s2, 2, REALMRUN_SLOT_HUMAN) == REALMRUN_OK);
        CHECK(realmrun_newgame_setup_set_slot(&setup_s2, 5, REALMRUN_SLOT_HUMAN) == REALMRUN_OK);
        realmrun_scenario_close(scn_tmp);

        realmrun_seats seats_s2;
        realmrun_seats_init(&seats_s2, 8);
        realmrun_seats snap_seats = seats_s2;

        realmrun_newgame_setup bad_s2 = setup_s2;
        bad_s2.control[1] = REALMRUN_SLOT_HUMAN;
        realmrun_frontend_opts o_bad = {0};
        o_bad.scenario_dir = s2_dir;
        o_bad.seats = &seats_s2;
        o_bad.setup = &bad_s2;
        realmrun_frontend_session *fs_bad = alloc_fs();
        CHECK(realmrun_frontend_session_open(fs_bad, &o_bad) == REALMRUN_E_INVALID);
        CHECK(fs_bad->opened == 0);
        CHECK(memcmp(&seats_s2, &snap_seats, sizeof(seats_s2)) == 0);
        free(fs_bad);

        realmrun_frontend_opts o_s2 = {0};
        o_s2.scenario_dir = s2_dir;
        o_s2.seed = 77;
        o_s2.start_treasury = 120;
        o_s2.tile_px = 16;
        o_s2.seats = &seats_s2;
        o_s2.setup = &setup_s2;

        realmrun_frontend_session *fs_s2 = alloc_fs();
        CHECK(realmrun_frontend_session_open(fs_s2, &o_s2) == REALMRUN_OK);
        CHECK(realmrun_seats_invariants_ok(&seats_s2) == 1);
        CHECK(realmrun_seats_with_game_invariants_ok(&seats_s2, &fs_s2->session.game) == 1);
        CHECK(fs_s2->ai_mask == (1u << 1));
        CHECK(realmrun_frontend_session_current_side(fs_s2) == 2);
        CHECK(seats_s2.active == 2 && seats_s2.phase == REALMRUN_HOTSEAT_PHASE_BANNER);
        CHECK(seats_s2.sides[1].type == REALMRUN_SIDE_AI && seats_s2.sides[1].colour == 0);
        CHECK(seats_s2.sides[2].type == REALMRUN_SIDE_HUMAN && seats_s2.sides[2].player == 1 && seats_s2.sides[2].colour == 2);
        CHECK(seats_s2.sides[3].type == REALMRUN_SIDE_HUMAN && seats_s2.sides[3].player == 2 && seats_s2.sides[3].colour == 5);

        char s2_save[1060];
        snprintf(s2_save, sizeof(s2_save), "%s/newgame.sav", s2_dir);
        CHECK(realmrun_frontend_session_save_file(fs_s2, s2_save) == REALMRUN_OK);

        realmrun_seats seats_s2_load = {0};
        realmrun_frontend_opts o_s2_load = o_s2;
        o_s2_load.load_path = s2_save;
        o_s2_load.seats = &seats_s2_load;
        realmrun_frontend_session *fs_s2_load = alloc_fs();
        CHECK(realmrun_frontend_session_open(fs_s2_load, &o_s2_load) == REALMRUN_OK);
        CHECK(realmrun_seats_invariants_ok(&seats_s2_load) == 1);
        CHECK(realmrun_seats_with_game_invariants_ok(&seats_s2_load, &fs_s2_load->session.game) == 1);
        CHECK(seats_s2_load.sides[1].colour == 0 && seats_s2_load.sides[2].colour == 2 &&
              seats_s2_load.sides[3].colour == 5);
        CHECK(fs_s2_load->ai_mask == (1u << 1));

        unlink(s2_save);
        realmrun_frontend_session_close(fs_s2_load);
        realmrun_frontend_session_close(fs_s2);
        free(fs_s2_load);
        free(fs_s2);

        realmrun_frontend_opts o_no_seats = o_s2;
        o_no_seats.seats = NULL;
        realmrun_frontend_session *fs_no_seats = alloc_fs();
        CHECK(realmrun_frontend_session_open(fs_no_seats, &o_no_seats) == REALMRUN_OK);
        CHECK(fs_no_seats->session.seats == NULL);
        CHECK(fs_no_seats->ai_mask == (1u << 1));
        CHECK(realmrun_frontend_session_current_side(fs_no_seats) == 2);
        realmrun_frontend_session_close(fs_no_seats);
        free(fs_no_seats);

        realmrun_campaign_carry carry;
        memset(&carry, 0, sizeof carry);
        carry.treasury[1] = 250;
        carry.reward_sides = 0x01;
        carry.reward_boxes[0] = 1;
        carry.reward_boxes[3] = 1;
        o_no_seats.campaign_carry = &carry;
        realmrun_frontend_session *fs_carry = alloc_fs();
        CHECK(realmrun_frontend_session_open(fs_carry, &o_no_seats) == REALMRUN_OK);
        CHECK(realmrun_frontend_session_current_side(fs_carry) == 2);
        CHECK(fs_carry->session.game.sides[1].unit_bonus.strength == 1);
        CHECK(fs_carry->session.game.sides[1].unit_bonus.move == 2);
        CHECK(fs_carry->session.game.sides[1].treasury >= 350);
        CHECK(fs_carry->session.game.sides[2].unit_bonus.strength == 0);
        CHECK(fs_carry->session.game.sides[2].unit_bonus.move == 0);

        char carry_save[1100];
        snprintf(carry_save, sizeof(carry_save), "%s/carry.save", s2_dir);
        CHECK(realmrun_frontend_session_save_file(fs_carry, carry_save) == REALMRUN_OK);
        int32_t carry_t1 = fs_carry->session.game.sides[1].treasury;
        o_no_seats.load_path = carry_save;
        realmrun_frontend_session *fs_carry_load = alloc_fs();
        CHECK(realmrun_frontend_session_open(fs_carry_load, &o_no_seats) == REALMRUN_OK);
        CHECK(fs_carry_load->session.game.sides[1].treasury == carry_t1);
        CHECK(fs_carry_load->session.game.sides[1].unit_bonus.strength == 1);
        realmrun_frontend_session_close(fs_carry_load);
        free(fs_carry_load);
        unlink(carry_save);
        realmrun_frontend_session_close(fs_carry);
        free(fs_carry);

        cleanup_fixture(s2_dir);

        /* Per-side AI difficulty verification */
        char ai_dir[1024];
        const city_spec ai_cs[] = {
            {"HCap",  2,  2, 1},
            {"AICap", 2, 10, 2},
            {"NeutA", 6,  6, 0},
            {"NeutB", 6, 10, 0},
            {"NeutC", 6, 14, 0},
        };
        const int ai_active[] = {0, 1};
        make_fixture(ai_dir, 20, 20, 32, ai_cs, 5, ai_active, 2);

        realmrun_scenario *scn_ai = NULL;
        CHECK(realmrun_scenario_open(&scn_ai, ai_dir) == REALMRUN_OK);
        const realmrun_sides *sides_ai = realmrun_scenario_sides(scn_ai);
        CHECK(sides_ai != NULL);

        const realmrun_slot_control ai_ctrls[3] = {
            REALMRUN_SLOT_AI_KNIGHT,
            REALMRUN_SLOT_AI_LORD,
            REALMRUN_SLOT_AI_WARLORD,
        };
        const int expected_neutrals_captured[3] = {1, 2, 3};

        for (int pass = 0; pass < 2; pass++) {
            for (int k = 0; k < 3; k++) {
                realmrun_newgame_setup setup_ai;
                CHECK(realmrun_newgame_setup_init(&setup_ai, sides_ai,
                                                  REALMRUN_SETUP_SRC_PROVISIONAL) == REALMRUN_OK);
                CHECK(realmrun_newgame_setup_set_slot(&setup_ai, 0, REALMRUN_SLOT_HUMAN) == REALMRUN_OK);
                CHECK(realmrun_newgame_setup_set_slot(&setup_ai, 1, ai_ctrls[k]) == REALMRUN_OK);

                realmrun_seats seats_ai;
                realmrun_seats_init(&seats_ai, 8);
                realmrun_frontend_opts o_ai = {0};
                o_ai.scenario_dir = ai_dir;
                o_ai.seed = 99;
                o_ai.start_treasury = 100;
                o_ai.tile_px = 16;
                o_ai.setup = &setup_ai;
                o_ai.seats = (pass == 0) ? &seats_ai : NULL;

                realmrun_frontend_session *fs_ai = alloc_fs();
                CHECK(realmrun_frontend_session_open(fs_ai, &o_ai) == REALMRUN_OK);
                CHECK(realmrun_frontend_session_current_side(fs_ai) == 1);
                if (pass == 0) {
                    CHECK(realmrun_frontend_session_confirm(fs_ai) == 1);
                    CHECK(realmrun_frontend_session_confirm(fs_ai) == 1);
                }

                realmrun_unit u = {4, 4, 0, 0, 0, 0, 0, 0};
                int s_a = realmrun_stack_spawn(&fs_ai->session.game.stacks, 2, 5, 6, REALMRUN_MOVE_LAND);
                int s_b = realmrun_stack_spawn(&fs_ai->session.game.stacks, 2, 5, 10, REALMRUN_MOVE_LAND);
                int s_c = realmrun_stack_spawn(&fs_ai->session.game.stacks, 2, 5, 14, REALMRUN_MOVE_LAND);
                CHECK(s_a >= 0 && s_b >= 0 && s_c >= 0);
                CHECK(realmrun_stack_add_unit(realmrun_stack_at(&fs_ai->session.game.stacks, s_a), u) == REALMRUN_OK);
                CHECK(realmrun_stack_add_unit(realmrun_stack_at(&fs_ai->session.game.stacks, s_b), u) == REALMRUN_OK);
                CHECK(realmrun_stack_add_unit(realmrun_stack_at(&fs_ai->session.game.stacks, s_c), u) == REALMRUN_OK);

                CHECK(realmrun_frontend_session_end_turn(fs_ai) == -1);
                CHECK(realmrun_frontend_session_current_side(fs_ai) == 1);
                int owned_by_ai = realmrun_game_side_city_count(&fs_ai->session.game, 2);
                CHECK(owned_by_ai == 1 + expected_neutrals_captured[k]);

                realmrun_frontend_session_close(fs_ai);
                free(fs_ai);
            }
        }

        {
            uint8_t sides_1based[REALMRUN_SIDES_SIZE];
            memset(sides_1based, 0, sizeof(sides_1based));
            sides_1based[1 * REALMRUN_SIDES_RECORD] = 1;
            sides_1based[2 * REALMRUN_SIDES_RECORD] = 1;
            write_file(ai_dir, "SIDES.DAT", sides_1based, sizeof(sides_1based));
        }
        for (int diff = 1; diff <= 3; diff++) {
            realmrun_seats seats_legacy_diff;
            realmrun_seats_init(&seats_legacy_diff, 8);
            realmrun_seats_prefill(&seats_legacy_diff, REALMRUN_AI_KNIGHT);
            realmrun_frontend_opts o_diff = {0};
            o_diff.scenario_dir = ai_dir;
            o_diff.seed = 99;
            o_diff.start_treasury = 100;
            o_diff.tile_px = 16;
            o_diff.ai_difficulty = diff;
            o_diff.seats = &seats_legacy_diff;
            o_diff.setup = NULL;

            realmrun_frontend_session *fs_diff = alloc_fs();
            CHECK(realmrun_frontend_session_open(fs_diff, &o_diff) == REALMRUN_OK);
            CHECK(seats_legacy_diff.setup_ai_levels == 0);
            CHECK(fs_diff->has_setup_ai_levels == 0);
            CHECK(seats_legacy_diff.sides[2].type == REALMRUN_SIDE_AI &&
                  seats_legacy_diff.sides[2].ai_level == REALMRUN_AI_KNIGHT);
            CHECK(realmrun_frontend_session_confirm(fs_diff) == 1);
            CHECK(realmrun_frontend_session_confirm(fs_diff) == 1);

            realmrun_unit u = {4, 4, 0, 0, 0, 0, 0, 0};
            int s_a = realmrun_stack_spawn(&fs_diff->session.game.stacks, 2, 5, 6, REALMRUN_MOVE_LAND);
            int s_b = realmrun_stack_spawn(&fs_diff->session.game.stacks, 2, 5, 10, REALMRUN_MOVE_LAND);
            int s_c = realmrun_stack_spawn(&fs_diff->session.game.stacks, 2, 5, 14, REALMRUN_MOVE_LAND);
            CHECK(s_a >= 0 && s_b >= 0 && s_c >= 0);
            CHECK(realmrun_stack_add_unit(realmrun_stack_at(&fs_diff->session.game.stacks, s_a), u) == REALMRUN_OK);
            CHECK(realmrun_stack_add_unit(realmrun_stack_at(&fs_diff->session.game.stacks, s_b), u) == REALMRUN_OK);
            CHECK(realmrun_stack_add_unit(realmrun_stack_at(&fs_diff->session.game.stacks, s_c), u) == REALMRUN_OK);

            CHECK(realmrun_frontend_session_end_turn(fs_diff) == -1);
            int owned_by_ai = realmrun_game_side_city_count(&fs_diff->session.game, 2);
            CHECK(owned_by_ai == 1 + expected_neutrals_captured[diff - 1]);
            realmrun_frontend_session_close(fs_diff);
            free(fs_diff);
        }

        realmrun_scenario_close(scn_ai);
        cleanup_fixture(ai_dir);
    }

    /* P1-QUEST-DATA: data-driven objectives + army blessing */
    {
        char bdir[1024];
        const city_spec b_cs[] = { {"BlessHome", 0, 0, 1}, {"BlessFoe", 5, 5, 2} };
        const int b_active[] = { 1, 2 };
        make_fixture(bdir, 6, 6, 8, b_cs, 2, b_active, 2);

        uint8_t site[2 + 2 * REALMRUN_SITE_STRIDE];
        memset(site, 0, sizeof(site));
        put_u16le(site, 0, 2);
        site[2 + 144] = 3;
        put_u16le(site, 2 + REALMRUN_SITE_X, 2);
        put_u16le(site, 2 + REALMRUN_SITE_Y, 2);
        uint8_t *rec = site + 2 + REALMRUN_SITE_STRIDE;
        rec[144] = 1; /* Gold mine. */
        rec[152] = 0;
        put_u16le(rec, REALMRUN_SITE_X, 3);
        put_u16le(rec, REALMRUN_SITE_Y, 2);
        write_file(bdir, "SITE.DAT", site, sizeof(site));

        realmrun_frontend_opts bopts;
        memset(&bopts, 0, sizeof bopts);
        bopts.scenario_dir = bdir;
        bopts.seed = 3;
        bopts.start_treasury = 100;
        bopts.have_ai_mask = 1;
        bopts.ai_mask = 0;
        realmrun_codepatch bcp;
        realmrun_codepatch_defaults(&bcp);
        bcp.master = 1;
        bcp.group[realmrun_codepatch_fix_group(REALMRUN_CODEPATCH_F18)] = 1;
        bopts.codepatch = &bcp;

        realmrun_frontend_session *bf = alloc_fs();
        CHECK(realmrun_frontend_session_open(bf, &bopts) == REALMRUN_OK);
        int bside = realmrun_frontend_session_current_side(bf);
        CHECK(bside == 1);

        realmrun_rules brules;
        memset(&brules, 0, sizeof(brules));
        brules.quests.easyquests.shape  = REALMRUN_RULE_SHAPE_ONOFF;
        brules.quests.easyquests.status = REALMRUN_RULE_OK;
        brules.quests.easyquests.v.onoff = 1;
        brules.quests.questdifficulty.shape  = REALMRUN_RULE_SHAPE_TIER;
        brules.quests.questdifficulty.status = REALMRUN_RULE_OK;
        brules.quests.questdifficulty.v.tier = REALMRUN_TIER_HIGH;
        bf->session.game.rules = &brules;

        int bslot = -1;
        CHECK(realmrun_frontend_take_quest_for_side(bf, bside,
                                                    REALMRUN_QUEST_EASY,
                                                    &bslot) == 1);
        CHECK(bslot >= 0 && bslot < REALMRUN_QUEST_SLOTS);
        CHECK(bf->quest_target_kind[bside][bslot] == REALMRUN_QUEST_KIND_CITY);
        CHECK(bf->quest_target_x[bside][bslot] == 5 &&
              bf->quest_target_y[bside][bslot] == 5);
        bf->session.game.rules = NULL;

        realmrun_game *bg = &bf->session.game;
        int bstk = realmrun_stack_spawn(&bg->stacks, bside, 2, 2,
                                        REALMRUN_MOVE_LAND);
        CHECK(bstk >= 0);
        realmrun_stack *bs = realmrun_stack_at(&bg->stacks, bstk);
        realmrun_unit bu = {4, 4, 0, 0, 0, 0, 0, 0};
        CHECK(realmrun_stack_add_unit(bs, bu) == REALMRUN_OK);
        CHECK(realmrun_stack_add_unit(bs, bu) == REALMRUN_OK);
        CHECK(bs->count == 2);
        CHECK(bs->units[0].blessed == 0 && bs->units[1].blessed == 0);

        long bxp = 0;
        CHECK(realmrun_frontend_check_step_events(bf, bside, bstk, 2, 2,
                                                  &bxp) == 1);
        CHECK(bs->units[0].blessed == 1 && bs->units[1].blessed == 1);

        realmrun_combat_unit cu0, cu1;
        realmrun_game_combat_unit_for_unit(bg, &bs->units[0], &cu0);
        realmrun_game_combat_unit_for_unit(bg, &bs->units[1], &cu1);
        CHECK(cu0.strength == REALMRUN_GAME_UNIT_STRENGTH +
                                  REALMRUN_GAME_BLESS_STRENGTH);
        CHECK(cu1.strength == cu0.strength);
        realmrun_game_combat_unit_for_unit(bg, &bu, &cu0);
        CHECK(cu0.strength == REALMRUN_GAME_UNIT_STRENGTH);

        char bsave[1200];
        snprintf(bsave, sizeof(bsave), "%s/b.save", bdir);
        CHECK(realmrun_frontend_session_save_file(bf, bsave) == REALMRUN_OK);
        realmrun_frontend_opts bload = bopts;
        bload.load_path = bsave;
        realmrun_frontend_session *bl = alloc_fs();
        CHECK(realmrun_frontend_session_open(bl, &bload) == REALMRUN_OK);
        const realmrun_stack *bls = NULL;
        for (int i = 0; i < REALMRUN_STACK_POOL && !bls; i++) {
            const realmrun_stack *cand =
                realmrun_stack_at_const(&bl->session.game.stacks, i);
            if (cand && cand->used && cand->x == 2 && cand->y == 2 &&
                cand->side == bside)
                bls = cand;
        }
        CHECK(bls && bls->count == 2 && bls->units[0].blessed == 1 &&
              bls->units[1].blessed == 1);
        realmrun_frontend_session_close(bl);
        free(bl);

        unlink(bsave);

        realmrun_unit bu2 = {4, 4, 0, 0, 0, 0, 0, 0};
        CHECK(realmrun_stack_add_unit(bs, bu2) == REALMRUN_OK);
        CHECK(bs->units[2].blessed == 0);
        bxp = 0;
        CHECK(realmrun_frontend_check_step_events(bf, bside, bstk, 2, 2,
                                                  &bxp) == 1);
        CHECK(bs->units[2].blessed == 1);

        CHECK(bf->site_owner[1] == 0);
        bs->x = 3;
        CHECK(realmrun_frontend_check_step_events(bf, bside, bstk, 3, 2,
                                                  NULL) == 1);
        CHECK(bf->site_owner[1] == bside);
        realmrun_stack_free(&bg->stacks, bstk);
        bg->cities.cities[0].selected = -1;
        for (int round = 0; round < 2; round++) {
            int32_t before = bg->sides[bside].treasury;
            CHECK(realmrun_frontend_session_end_turn(bf) == -1);
            CHECK(realmrun_frontend_session_current_side(bf) == 2);
            CHECK(bg->sides[bside].treasury == before);
            CHECK(realmrun_frontend_session_end_turn(bf) == -1);
            CHECK(realmrun_frontend_session_current_side(bf) == bside);
            CHECK(bg->sides[bside].treasury == before + 5 + 50);
        }
        realmrun_frontend_session_close(bf);
        free(bf);
        cleanup_fixture(bdir);
    }
}

static int hire_test_hero(realmrun_frontend_session *fs)
{
    fs->ai_mask = 0;
    fs->session.game.sides[1].treasury = 1000;
    int hid = -1;
    CHECK(realmrun_frontend_roll_hero_offer(fs, 1, 1) == 1);
    CHECK(realmrun_frontend_accept_hero_offer(fs, &hid) == 1);
    return hid;
}

static void test_load_blob_resets_popups_and_dead_heroes(
    const realmrun_frontend_opts *opts)
{
    realmrun_frontend_session *fs = alloc_fs();
    CHECK(realmrun_frontend_session_open(fs, opts) == REALMRUN_OK);
    int live = hire_test_hero(fs);
    if (live >= 0) {
        int dead = REALMRUN_FRONTEND_HERO_POOL - 1;
        CHECK(live != dead);
        fs->hero_pool[live].xp = 7;

        uint8_t *blob = NULL;
        size_t len = 0;
        CHECK(realmrun_frontend_session_save_blob(fs, &blob, &len) == REALMRUN_OK);
        fs->hero_pool[live].xp = 0;
        realmrun_hero_init(&fs->hero_pool[dead], "Stale");
        fs->hero_sides[dead] = 1;
        fs->hero_moves[dead] = 29;
        fs->hero_last_x[dead] = 3;
        fs->hero_last_y[dead] = 4;
        memset(&fs->hero_offer, 1, sizeof(fs->hero_offer));
        fs->pending_levelup_hero = live;
        fs->pending_death_side = 1;
        memset(fs->sfx_pending, 1, sizeof(fs->sfx_pending));
        fs->victory_shown_seq = 99;
        CHECK(fs->cfg.heroes == NULL);
        CHECK(realmrun_frontend_session_load_blob(fs, blob, len) == REALMRUN_OK);

        const realmrun_hero_offer empty_offer = {0};
        const uint8_t empty_sfx[REALMRUN_SFX_COUNT] = {0};
        CHECK(memcmp(&fs->hero_offer, &empty_offer, sizeof(empty_offer)) == 0);
        CHECK(fs->pending_levelup_hero == -1);
        CHECK(fs->pending_death_side == 0);
        CHECK(memcmp(fs->sfx_pending, empty_sfx, sizeof(empty_sfx)) == 0);
        CHECK(fs->victory_shown_seq == fs->session.game.conquest_seq);
        CHECK(fs->hero_sides[dead] == 0 && fs->hero_moves[dead] == 16);
        CHECK(fs->hero_last_x[dead] == 0 && fs->hero_last_y[dead] == 0);
        CHECK(fs->hero_pool[dead].name[0] == '\0');
        CHECK(fs->session.game.heroes == fs->hero_pool);
        CHECK(fs->cfg.heroes == fs->hero_pool);
        CHECK(fs->hero_sides[live] == 1 && fs->hero_pool[live].xp == 7);

        realmrun_frontend_session *fresh = alloc_fs();
        CHECK(realmrun_frontend_session_open(fresh, opts) == REALMRUN_OK);
        CHECK(fresh->cfg.heroes == NULL && fresh->session.game.heroes == NULL);
        CHECK(realmrun_frontend_session_load_blob(fresh, blob, len) == REALMRUN_OK);
        CHECK(fresh->cfg.heroes == fresh->hero_pool);
        CHECK(fresh->session.game.heroes == fresh->hero_pool);
        CHECK(fresh->hero_sides[live] == 1 && fresh->hero_pool[live].xp == 7);
        CHECK(fresh->hero_moves[live] == fs->hero_moves[live]);
        CHECK(fresh->hero_pool[live].skill_ap_costs[0] ==
              fs->hero_pool[live].skill_ap_costs[0]);
        CHECK(fresh->hero_sides[dead] == 0 &&
              fresh->hero_pool[dead].name[0] == '\0');
        realmrun_frontend_session_close(fresh);
        free(fresh);
        free(blob);
    }
    realmrun_frontend_session_close(fs);
    free(fs);
}

static void test_roll_hero_offer_ai_atomic_and_razed(
    const realmrun_frontend_opts *opts)
{
    realmrun_frontend_session *fs = alloc_fs();
    CHECK(realmrun_frontend_session_open(fs, opts) == REALMRUN_OK);
    fs->ai_mask = 1u << 1;
    realmrun_game *g = &fs->session.game;
    g->sides[1].treasury = 1000;
    fs->side_paid_hires[1] = 1;
    realmrun_stack_pool_init(&g->stacks);

    g->cities.cities[0].razed = 1;
    CHECK(realmrun_frontend_roll_hero_offer(fs, 1, 1) == 0);
    CHECK(g->sides[1].treasury == 1000 && fs->side_paid_hires[1] == 1);

    /* An intact city passes the offer checks, but spawn has no free stack. */
    g->cities.cities[0].razed = 0;
    for (int i = 0; i < REALMRUN_STACK_POOL; i++)
        CHECK(realmrun_stack_spawn(&g->stacks, 2, 2, 2, REALMRUN_MOVE_LAND) >= 0);
    CHECK(realmrun_frontend_roll_hero_offer(fs, 1, 1) == 0);
    CHECK(g->sides[1].treasury == 1000 && fs->side_paid_hires[1] == 1);

    realmrun_stack_free(&g->stacks, 0);
    CHECK(realmrun_frontend_roll_hero_offer(fs, 1, 1) == 1);
    CHECK(g->sides[1].treasury < 1000 && fs->side_paid_hires[1] == 2);
    realmrun_frontend_session_close(fs);
    free(fs);
}

static void test_learn_hero_skill_group_move_stack_only(
    const realmrun_frontend_opts *opts)
{
    realmrun_frontend_session *fs = alloc_fs();
    CHECK(realmrun_frontend_session_open(fs, opts) == REALMRUN_OK);
    realmrun_stack_pool *stacks = &fs->session.game.stacks;
    realmrun_stack_pool_init(stacks);
    int hid = hire_test_hero(fs);
    realmrun_stack *own = realmrun_stack_at(stacks, 0);
    int other_si = realmrun_stack_spawn(stacks, 1, 2, 2, REALMRUN_MOVE_LAND);
    realmrun_stack *other = realmrun_stack_at(stacks, other_si);
    CHECK(hid >= 0 && own && other);
    if (hid >= 0 && own && other) {
        realmrun_unit troop = {.move_max = 9, .move_points = 5};
        CHECK(realmrun_stack_add_unit(own, troop) == REALMRUN_OK);
        CHECK(realmrun_stack_add_unit(other, troop) == REALMRUN_OK);
        realmrun_hero *hero = &fs->hero_pool[hid];
        hero->class_skills[0] = (realmrun_effect_slot){
            .effect_code = REALMRUN_EFFECT_GROUP_MOVE, .param1 = 3
        };
        hero->ap = hero->skill_ap_costs[0] = 1;

        CHECK(realmrun_frontend_learn_hero_skill(fs, 1, 1) == REALMRUN_OK);
        CHECK(realmrun_hero_skill_learned(hero, 1));
        CHECK(fs->hero_moves[hid] == 19);
        CHECK(own->units[0].move_max == 19 && own->units[0].move_points == 19);
        CHECK(own->units[1].move_max == 12 && own->units[1].move_points == 8);
        CHECK(other->units[0].move_max == 9 && other->units[0].move_points == 5);
    }
    realmrun_frontend_session_close(fs);
    free(fs);
}

static void test_trade_hero_item_requires_same_tile(void)
{
    realmrun_frontend_session *fs = alloc_fs();
    fs->opened = 1;
    fs->session.game.current = 1;
    realmrun_stack_pool *stacks = &fs->session.game.stacks;
    realmrun_stack_pool_init(stacks);
    realmrun_stack *src = realmrun_stack_at(
        stacks, realmrun_stack_spawn(stacks, 1, 2, 2, REALMRUN_MOVE_LAND));
    realmrun_stack *dst = realmrun_stack_at(
        stacks, realmrun_stack_spawn(stacks, 1, 2, 3, REALMRUN_MOVE_LAND));
    CHECK(src && dst);
    if (src && dst) {
        realmrun_hero_init(&fs->hero_pool[0], "Source");
        realmrun_hero_init(&fs->hero_pool[1], "Recipient");
        fs->hero_sides[0] = fs->hero_sides[1] = 1;
        realmrun_unit src_unit = {.kind = REALMRUN_GAME_HERO_KIND_BASE};
        realmrun_unit dst_unit = {.kind = REALMRUN_GAME_HERO_KIND_BASE + 1};
        CHECK(realmrun_stack_add_unit(src, src_unit) == REALMRUN_OK);
        realmrun_inventory *src_items = &fs->hero_pool[0].items;
        realmrun_inventory *dst_items = &fs->hero_pool[1].items;
        realmrun_item item = {.name = "Ring"};
        CHECK(realmrun_item_equip(src_items, &item, NULL) == REALMRUN_OK);

        CHECK(realmrun_frontend_trade_hero_item(fs, 1, 0, 0, 1) == 0);
        CHECK(realmrun_stack_add_unit(dst, dst_unit) == REALMRUN_OK);
        CHECK(realmrun_frontend_trade_hero_item(fs, 1, 0, 0, 1) == 0);
        CHECK(src_items->count == 1 && dst_items->count == 0);

        dst->y = src->y;
        fs->session.game.current = 2;
        CHECK(realmrun_frontend_trade_hero_item(fs, 1, 0, 0, 1) == 0);
        fs->session.game.current = 1;
        CHECK(realmrun_frontend_trade_hero_item(fs, 1, 0, 0, 1) == 1);
        CHECK(src_items->count == 0 && dst_items->count == 1);
        CHECK(strcmp(dst_items->slots[0].name, item.name) == 0);
    }
    free(fs);
}

static void test_city_2x2_and_razed_events(const realmrun_frontend_opts *opts)
{
    realmrun_frontend_session *fs = alloc_fs();
    CHECK(realmrun_frontend_session_open(fs, opts) == REALMRUN_OK);
    realmrun_game *g = &fs->session.game;
    realmrun_stack_pool_init(&g->stacks);
    int hid = hire_test_hero(fs);
    /* Keep the target's full footprint inside the shared 6x6 fixture. */
    realmrun_city *city = &g->cities.cities[1];
    city->x = 4;
    city->y = 4;
    unsigned x = city->x + 1u, y = city->y + 1u;
    realmrun_quest_side empty_quests = g->quests[1];
    int slot = -1;
    city->razed = 1;
    CHECK(realmrun_frontend_take_quest_for_side(fs, 1, REALMRUN_QUEST_AVERAGE,
                                               &slot) == 1);
    if (slot >= 0)
        CHECK(fs->quest_target_kind[1][slot] == REALMRUN_QUEST_KIND_BATTLES);
    g->quests[1] = empty_quests;
    city->razed = 0;
    CHECK(realmrun_frontend_take_quest_for_side(fs, 1, REALMRUN_QUEST_AVERAGE,
                                               &slot) == 1);
    if (hid >= 0 && slot >= 0) {
        CHECK(fs->quest_target_kind[1][slot] == REALMRUN_QUEST_KIND_CITY);
        realmrun_quest_side city_quest = g->quests[1];
        realmrun_rules rules = {0};
        rules.heroes.xpforvictoryincity.status = REALMRUN_RULE_OK;
        rules.heroes.xpforvictoryincity.v.integer = 31;
        rules.heroes.xpforvictoryinopen.status = REALMRUN_RULE_OK;
        rules.heroes.xpforvictoryinopen.v.integer = 5;
        g->rules = &rules;
        realmrun_hero *hero = &fs->hero_pool[hid];
        realmrun_stack *st = realmrun_stack_at(&g->stacks, 0);
        st->x = (uint16_t)x;
        st->y = (uint16_t)y;

        city->side = 1;
        city->razed = 1;
        CHECK(realmrun_frontend_check_step_events(fs, 1, 0, x, y, NULL) == 0);
        CHECK(realmrun_frontend_on_battle_won(fs, 1, 0, x, y) == 0);
        CHECK(hero->xp == 5);
        CHECK(realmrun_frontend_active_quest_slot(fs, 1) == slot);

        city->razed = 0;
        city->side = 2;
        CHECK(realmrun_frontend_on_battle_won(fs, 1, 0, x, y) == 0);
        CHECK(realmrun_frontend_active_quest_slot(fs, 1) == slot);

        city->side = 1;
        CHECK(realmrun_frontend_on_battle_won(fs, 1, 0, x, y) == 1);
        CHECK(hero->xp == 5 + 31 + 31 + realmrun_quest_xp(&rules, REALMRUN_QUEST_AVERAGE));
        CHECK(realmrun_frontend_active_quest_slot(fs, 1) == -1);

        g->quests[1] = city_quest;
        CHECK(realmrun_frontend_check_step_events(fs, 1, 0, x, y, NULL) == 1);
        CHECK(realmrun_frontend_active_quest_slot(fs, 1) == -1);
        g->rules = NULL;
    }
    realmrun_frontend_session_close(fs);
    free(fs);
}

static void write_test_sites(const char *dir, const city_spec *sites, size_t count)
{
    uint8_t data[2 + 4 * REALMRUN_SITE_STRIDE] = {0};
    CHECK(count <= 4);
    if (count > 4) return;
    put_u16le(data, 0, (uint16_t)count);
    for (size_t i = 0; i < count; i++) {
        uint8_t *rec = data + 2 + i * REALMRUN_SITE_STRIDE;
        memcpy(rec, sites[i].name, strlen(sites[i].name));
        put_u16le(rec, REALMRUN_SITE_X, sites[i].x);
        put_u16le(rec, REALMRUN_SITE_Y, sites[i].y);
    }
    write_file(dir, "SITE.DAT", data, 2 + count * REALMRUN_SITE_STRIDE);
}

static void check_restored_site_state(realmrun_frontend_session *fs, int stack)
{
    CHECK(fs->site_razed[0] == 1);
    CHECK(fs->site_owner[0] == 0);
    CHECK(fs->site_owner[1] == 1);
    CHECK(fs->site_used_turn[2] == 1);
    CHECK(fs->site_visited_mask[3] == (1u << 0));
    int32_t gold = fs->session.game.sides[1].treasury;
    CHECK(realmrun_frontend_raze_site(fs, 0, 1) == 0);
    CHECK(fs->session.game.sides[1].treasury == gold);
    CHECK(realmrun_frontend_check_step_events(fs, 1, stack, 5, 2, NULL) == 0);
    CHECK(fs->site_visited_mask[3] == (1u << 0));
}

static uint32_t rrsv_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void rrsv_put_u32(uint8_t *p, uint32_t v)
{
    put_u16le(p, 0, (uint16_t)v);
    put_u16le(p, 2, (uint16_t)(v >> 16));
}

/* Downgrade section 9 of a freshly encoded RRSV, preserving later sections. */
static size_t downgrade_rrfs_to_v1(uint8_t *blob, size_t len, int q_sides)
{
    enum { header = 8, entry = 42, quest_off = 38, quest_row = 8 * 30,
           ground_bytes = REALMRUN_FRONTEND_MAX_GROUND_ITEMS * 106,
           v2_ground = quest_off + 9 * quest_row,
           v2_size = v2_ground + ground_bytes + 4 * REALMRUN_FRONTEND_MAX_SITES,
           v3_size = v2_size + REALMRUN_GAME_MAX_SIDES *
                     ((REALMRUN_RUIN_SEARCH_TRACKED + 31) / 32) * 4 };
    if (q_sides != 8 && q_sides != 9) return 0;
    size_t v1_ground = quest_off + (size_t)q_sides * quest_row;
    size_t v1_size = v1_ground + ground_bytes;
    if (!blob || len < header || memcmp(blob, "RRSV", 4) != 0) return 0;
    size_t count = blob[6] | ((size_t)blob[7] << 8);
    if (count > (len - header) / entry) return 0;
    size_t table_end = header + count * entry;
    for (size_t i = header; i < table_end; i += entry) {
        uint8_t *sec = blob + i;
        if (sec[0] != REALMRUN_SAVEGAME_SEC_FRONTEND || sec[1] != 0) continue;
        size_t off = rrsv_u32(sec + 2);
        size_t sec_size = rrsv_u32(sec + 6);
        if (off < table_end || off > len ||
            (sec_size != v2_size && sec_size != v3_size) ||
            len - off < sec_size) return 0;
        uint8_t *rrfs = blob + off;
        uint16_t ver = rrfs[0] | ((uint16_t)rrfs[1] << 8);
        if (!((ver == 2 && sec_size == v2_size) ||
              (ver == 3 && sec_size == v3_size))) return 0;

        memmove(rrfs + v1_ground, rrfs + v2_ground, ground_bytes);
        memmove(rrfs + v1_size, rrfs + sec_size, len - off - sec_size);
        put_u16le(rrfs, 0, 1);
        rrsv_put_u32(sec + 6, v1_size);
        realmrun_sha256 digest;
        realmrun_sha256_compute(rrfs, v1_size, &digest);
        memcpy(sec + 10, digest.bytes, sizeof(digest.bytes));
        for (size_t j = header; j < table_end; j += entry) {
            uint8_t *offset = blob + j + 2;
            uint32_t old = rrsv_u32(offset);
            if (old > off) rrsv_put_u32(offset, old - (sec_size - v1_size));
        }
        return len - (sec_size - v1_size);
    }
    return 0;
}

static void test_site_state_roundtrip(const realmrun_frontend_opts *opts,
                                      const char *path)
{
    const city_spec sites[] = {
        {"Trove", 2, 2, 0}, {"Mine", 3, 2, 0},
        {"Stables", 4, 2, 0}, {"Library", 5, 2, 0}
    };
    write_test_sites(opts->scenario_dir, sites, sizeof(sites) / sizeof(sites[0]));
    realmrun_frontend_session *fs = alloc_fs();
    CHECK(realmrun_frontend_session_open(fs, opts) == REALMRUN_OK);
    realmrun_stack_pool *pool = &fs->session.game.stacks;
    int idx = realmrun_stack_spawn(pool, 1, 2, 2, REALMRUN_MOVE_LAND);
    realmrun_stack *stack = realmrun_stack_at(pool, idx);
    CHECK(stack != NULL);
    if (stack) {
        realmrun_unit unit = {4, 4, 0, 0, 0, 0, 0, 0};
        CHECK(realmrun_stack_add_unit(stack, unit) == REALMRUN_OK);
        CHECK(realmrun_frontend_raze_site(fs, 1, 1) == 0);
        CHECK(realmrun_frontend_raze_site(fs, 0, 2) == 0);
        CHECK(realmrun_frontend_raze_site(fs, 0, 1) == 1);
        realmrun_stack_set_pos(stack, 3, 2);
        CHECK(realmrun_frontend_check_step_events(fs, 1, idx, 3, 2, NULL) == 1);
        realmrun_stack_set_pos(stack, 4, 2);
        CHECK(realmrun_frontend_check_step_events(fs, 1, idx, 4, 2, NULL) == 1);
        realmrun_stack_set_pos(stack, 5, 2);
        CHECK(realmrun_frontend_check_step_events(fs, 1, idx, 5, 2, NULL) == 1);

        CHECK(realmrun_frontend_session_save_file(fs, path) == REALMRUN_OK);
        realmrun_frontend_opts load = *opts;
        load.load_path = path;
        realmrun_frontend_session *loaded = alloc_fs();
        CHECK(realmrun_frontend_session_open(loaded, &load) == REALMRUN_OK);
        check_restored_site_state(loaded, idx);
        realmrun_frontend_session_close(loaded);
        unlink(path);

        uint8_t *blob = NULL;
        size_t len = 0;
        const realmrun_item token = {.name = "Legacy token", .occupied = 1};
        CHECK(realmrun_frontend_drop_ground_item(fs, 3, 2, &token, 0) == 1);
        fs->quest_target_x[7][0] = 3;
        fs->quest_target_x[8][0] = 4;
        CHECK(realmrun_frontend_session_save_blob(fs, &blob, &len) == REALMRUN_OK);
        CHECK(realmrun_frontend_session_open(loaded, opts) == REALMRUN_OK);
        CHECK(realmrun_frontend_session_load_blob(loaded, blob, len) == REALMRUN_OK);
        check_restored_site_state(loaded, idx);
        CHECK(loaded->quest_target_x[8][0] == 4);
        uint8_t *blob9 = malloc(len);
        CHECK(blob9 != NULL);
        if (blob9) {
            memcpy(blob9, blob, len);
            size_t v1_9_len = downgrade_rrfs_to_v1(blob9, len, 9);
            CHECK(v1_9_len != 0);
            if (v1_9_len) {
                CHECK(realmrun_frontend_session_load_blob(loaded, blob9, v1_9_len) == REALMRUN_OK);
                CHECK(loaded->quest_target_x[7][0] == 3);
                CHECK(loaded->quest_target_x[8][0] == 4);
                CHECK(realmrun_frontend_has_ground_item_at(loaded, 3, 2) == 1);
                for (size_t i = 0; i < REALMRUN_FRONTEND_MAX_SITES; i++) {
                    CHECK(loaded->site_razed[i] == 0);
                    CHECK(loaded->site_owner[i] == 0);
                    CHECK(loaded->site_used_turn[i] == 0);
                    CHECK(loaded->site_visited_mask[i] == 0);
                }
            }
            free(blob9);
        }
        CHECK(realmrun_frontend_session_load_blob(loaded, blob, len) == REALMRUN_OK);
        size_t v1_len = downgrade_rrfs_to_v1(blob, len, 8);
        CHECK(v1_len != 0);
        if (v1_len) {
            /* Reload into the same session, with the v2 site state still set. */
            CHECK(realmrun_frontend_session_load_blob(loaded, blob, v1_len) == REALMRUN_OK);
            CHECK(loaded->quest_target_x[7][0] == 3);
            CHECK(loaded->quest_target_x[8][0] == 0);
            CHECK(realmrun_frontend_has_ground_item_at(loaded, 3, 2) == 1);
            for (size_t i = 0; i < REALMRUN_FRONTEND_MAX_SITES; i++) {
                CHECK(loaded->site_razed[i] == 0);
                CHECK(loaded->site_owner[i] == 0);
                CHECK(loaded->site_used_turn[i] == 0);
                CHECK(loaded->site_visited_mask[i] == 0);
            }
        }
        free(blob);
        realmrun_frontend_session_close(loaded);
        free(loaded);
    }
    realmrun_frontend_session_close(fs);
    free(fs);
}

static void test_portal_destination(const realmrun_frontend_opts *opts)
{
    const city_spec sites[] = {
        {"Portal", 2, 2, 0}, {"Portal", 5, 2, 0},
        {"Portal", 3, 2, 0}, {"Portal", 4, 2, 0}
    };
    write_test_sites(opts->scenario_dir, sites, sizeof(sites) / sizeof(sites[0]));
    uint8_t terrain[REALMRUN_TERRAIN_SIZE] = {0};
    put_u16le(terrain, 0, 2);
    memcpy(terrain + 6, "plain", 5);
    memcpy(terrain + 15, "wall", 4);
    write_file(opts->scenario_dir, "TERRAIN.DAT", terrain, sizeof(terrain));

    realmrun_frontend_session *fs = alloc_fs();
    CHECK(realmrun_frontend_session_open(fs, opts) == REALMRUN_OK);
    realmrun_game *game = &fs->session.game;
    const realmrun_map *original = game->map;
    CHECK(original != NULL);
    if (!original) {
        realmrun_frontend_session_close(fs);
        free(fs);
        return;
    }
    realmrun_map map = *original;
    /* The scenario parser rejects out-of-bounds sites. Narrow the live map
     * after open to put the first destination outside its bounds. */
    map.width = 5;
    uint8_t cells[8 * 6 * REALMRUN_MAP_CELL] = {0};
    cells[(2u * map.row_stride + 3u) * REALMRUN_MAP_CELL] = 1; /* wall slot */
    map.cells = cells;
    map.cell_bytes = sizeof(cells);
    game->map = &map;
    int idx = realmrun_stack_spawn(&game->stacks, 1, 2, 2, REALMRUN_MOVE_LAND);
    realmrun_stack *stack = realmrun_stack_at(&game->stacks, idx);
    CHECK(stack != NULL);
    if (stack) {
        realmrun_unit unit = {4, 4, 0, 0, 0, 0, 0, 0};
        CHECK(realmrun_stack_add_unit(stack, unit) == REALMRUN_OK);
        fs->site_razed[3] = 1;
        CHECK(realmrun_frontend_check_step_events(fs, 1, idx, 2, 2, NULL) == 0);
        CHECK(stack->x == 2 && stack->y == 2);
        CHECK(fs->site_used_turn[0] == 0);

        fs->site_razed[3] = 0;
        CHECK(realmrun_frontend_check_step_events(fs, 1, idx, 2, 2, NULL) == 1);
        CHECK(stack->x == 4 && stack->y == 2);
        CHECK(fs->site_used_turn[0] == 1 && fs->site_used_turn[3] == 1);
        CHECK(fs->site_used_turn[1] == 0 && fs->site_used_turn[2] == 0);
    }
    game->map = original;
    realmrun_frontend_session_close(fs);
    free(fs);
}

static void test_allied_fog_survives_turn_handoff(const realmrun_frontend_opts *base_opts)
{
    char dir[1024];
    /* A third side keeps the alliance from ending the game. */
    const city_spec cities[] = {
        {"Home", 0, 0, 1}, {"Other", 10, 10, 2}, {"Rival", 0, 10, 3}
    };
    const int active[] = {1, 2, 3};
    make_fixture(dir, 12, 12, 16, cities, 3, active, 3);

    realmrun_frontend_opts opts = *base_opts;
    opts.scenario_dir = dir;
    opts.have_ai_mask = 1;
    opts.ai_mask = 0;
    realmrun_frontend_session *fs = alloc_fs();
    if (fs) {
        realmrun_err err = realmrun_frontend_session_open(fs, &opts);
        CHECK(err == REALMRUN_OK);
        if (err == REALMRUN_OK) {
            CHECK(fs->session.game.current == 1);
            CHECK(realmrun_fog_visible(&fs->session.game.fog, 2, 3, 3) == 0);
            CHECK(realmrun_fog_explored(&fs->session.game.fog, 2, 3, 3) == 0);
            realmrun_diplo_ally(&fs->session.diplomacy, 1, 2);
            realmrun_fog_reveal(&fs->session.game.fog, 1, 3, 3, 1u);

            CHECK(realmrun_frontend_session_end_turn(fs) == -1);

            CHECK(fs->session.game.current == 2);
            CHECK(realmrun_fog_visible(&fs->session.game.fog, 2, 3, 3) == 1);
            CHECK(realmrun_fog_explored(&fs->session.game.fog, 2, 3, 3) == 1);
            realmrun_frontend_session_close(fs);
        }
        free(fs);
    }
    cleanup_fixture(dir);
}

static void check_terrain_cache_render(realmrun_frontend_session *fs, int dst_x, int dst_y)
{
    enum { FB_W = 80, FB_H = 67 };
    uint8_t cached[FB_W * FB_H], direct[FB_W * FB_H];
    memset(cached, 255, sizeof(cached));
    memset(direct, 255, sizeof(direct));
    realmrun_map_view view = fs->view;
    realmrun_map_render(&view, &fs->scene, direct, FB_W, FB_H, dst_x, dst_y);
    realmrun_frontend_session_render_at(fs, cached, FB_W, FB_H, dst_x, dst_y);
    CHECK(memcmp(cached, direct, sizeof(cached)) == 0);
    CHECK(fs->view.dirty == 0);
}

static void test_terrain_scroll_cache(void)
{
    enum { MAP_W = 8, MAP_H = 8, VIEW_W = 67, VIEW_H = 57, CITY_W = 630, CITY_H = 450 };
    uint8_t cells[MAP_W * MAP_H * REALMRUN_MAP_CELL] = {0};
    uint8_t ramp[REALMRUN_TERRCOL_SIZE] = {0};
    realmrun_frontend_session *fs = calloc(1, sizeof(*fs));
    realmrun_map_sprites *sprites = calloc(1, sizeof(*sprites));
    uint8_t *city_pixels = malloc(CITY_W * CITY_H);
    uint8_t *terrain_pixels = malloc(384 * 768);
    CHECK(fs && sprites && city_pixels && terrain_pixels);
    if (!fs || !sprites || !city_pixels || !terrain_pixels) {
        free(terrain_pixels);
        free(fs);
        free(sprites);
        free(city_pixels);
        return;
    }

    for (unsigned y = 0; y < MAP_H; y++) {
        for (unsigned x = 0; x < MAP_W; x++) {
            uint8_t *cell = cells + (y * MAP_W + x) * REALMRUN_MAP_CELL;
            cell[REALMRUN_CELL_AREA] = (uint8_t)(x + 2 * y + 1);
            cell[REALMRUN_CELL_GRAPHIC] = (uint8_t)(((2 * x + y) % 8) * 32);
        }
    }
    for (unsigned i = 0; i < REALMRUN_TERRCOL_RECORDS * REALMRUN_TERRCOL_RAMP; i++) {
        size_t off = REALMRUN_TERRCOL_HEADER + (i / REALMRUN_TERRCOL_RAMP) *
                     REALMRUN_TERRCOL_STRIDE + 2 * (i % REALMRUN_TERRCOL_RAMP);
        put_u16le(ramp, off, (uint16_t)(16 + i));
    }
    realmrun_map map = {
        .width = MAP_W, .height = MAP_H, .row_stride = MAP_W, .log2_stride = 3,
        .padded_tiles = MAP_W * MAP_H, .cells = cells, .cell_bytes = sizeof(cells)
    };
    realmrun_terrcol terrcol;
    CHECK(realmrun_terrcol_parse(ramp, sizeof(ramp), &terrcol) == REALMRUN_OK);

    /* A synthetic city sheet whose flag and roof pixels vary by owner and tick. */
    for (unsigned y = 0; y < CITY_H; y++)
        for (unsigned x = 0; x < CITY_W; x++)
            city_pixels[y * CITY_W + x] = (uint8_t)(24 + (x + 3 * y) % 180);
    for (unsigned i = 0; i < 256; i++)
        sprites->city_lut[0][i] = (uint8_t)i;
    sprites->city_styles[0] = (realmrun_pcx){ .width = CITY_W, .height = CITY_H,
                                             .pixels = city_pixels };
    sprites->any_loaded = sprites->have_city[0] = 1;
    for (unsigned i = 0; i < 384u * 768u; i++)
        terrain_pixels[i] = (uint8_t)(1 + (i / 384 + i % 384) % 200);
    sprites->terrain[0] = (realmrun_pcx){ .width = 384, .height = 768, .pixels = terrain_pixels };
    sprites->woods = sprites->road = sprites->ruin_types[0] = sprites->terrain[0];
    sprites->have_terrain[0] = sprites->have_woods = sprites->have_road = sprites->have_ruin[0] = 1;
    for (unsigned i = 0; i < 256; i++)
        sprites->terrain_lut[0][i] = sprites->woods_lut[i] = sprites->road_lut[i] = sprites->ruin_lut[0][i] = (uint8_t)i;
    cells[(2 * MAP_W + 2) * REALMRUN_MAP_CELL + REALMRUN_CELL_STRUCTURE] = 0x41;
    uint8_t ruin_record[145] = {0};
    put_u16le(ruin_record, 0, 3);
    put_u16le(ruin_record, 2, 2);
    realmrun_placement_table ruins = { .records = ruin_record, .count = 1, .stride = 145, .x_off = 0, .y_off = 2 };

    realmrun_placement_table placements = {0};
    realmrun_city_table cities = { .count = 1, .cities = {{ .x = 2, .y = 2,
                                                           .side = 1, .level = 1 }} };
    fs->scene = (realmrun_map_scene){
        .map = &map, .terrcol = &terrcol, .sprites = sprites,
        .cities = &placements, .live_cities = &cities, .ruins = &ruins
    };
    fs->opened = 1;
    realmrun_map_view_init(&fs->view, VIEW_W, VIEW_H, 24);
    CHECK(realmrun_map_view_scroll_by(&fs->view, &map, 30, 27));
    check_terrain_cache_render(fs, 0, 0); /* no buffer before set_viewport */
    CHECK(fs->terrain_cache == NULL);
    realmrun_frontend_session_set_viewport(fs, VIEW_W, VIEW_H);
    CHECK(fs->terrain_cache && fs->terrain_cache_cap == VIEW_W * VIEW_H);
    check_terrain_cache_render(fs, 0, 0);
    CHECK(fs->tc_valid);
    check_terrain_cache_render(fs, 0, 0);
    realmrun_frontend_session_invalidate_terrain(fs);
    CHECK(!fs->tc_valid);
    check_terrain_cache_render(fs, 0, 0);
    for (unsigned tick = 0; tick < 4; tick++) {
        fs->view.anim_tick = (uint8_t)tick;
        check_terrain_cache_render(fs, 0, 0);
    }
    realmrun_rect anim_rects[16];
    CHECK(realmrun_frontend_session_anim_dirty_rects(fs, 0, 0, VIEW_W, VIEW_H, anim_rects, 16) > 0);
    sprites->have_terrain[0] = 0;
    fs->scene.cities = NULL;
    CHECK(realmrun_frontend_session_anim_dirty_rects(fs, 0, 0, VIEW_W, VIEW_H, anim_rects, 16) == 0);
    sprites->have_terrain[0] = 1;
    fs->scene.cities = &placements;
    cells[(2 * MAP_W + 2) * REALMRUN_MAP_CELL + REALMRUN_CELL_GRAPHIC] ^= 7;
    realmrun_frontend_session_invalidate_terrain(fs);
    check_terrain_cache_render(fs, 0, 0);
    cells[(2 * MAP_W + 2) * REALMRUN_MAP_CELL + REALMRUN_CELL_GRAPHIC] ^= 3;
    fs->view.dirty = 1;
    check_terrain_cache_render(fs, 0, 0);

    const int moves[][2] = {
        {7, 0}, {-7, 0}, {0, 11}, {0, -11},
        {5, 9}, {-5, -9}, {4, -6}, {-4, 6}, {VIEW_W, 0}, {-VIEW_W, 0}
    };
    for (size_t i = 0; i < sizeof(moves) / sizeof(moves[0]); i++) {
        CHECK(realmrun_map_view_scroll_by(&fs->view, &map, moves[i][0], moves[i][1]));
        check_terrain_cache_render(fs, 0, 0);
        CHECK(fs->tc_scroll_x == fs->view.scroll_x && fs->tc_scroll_y == fs->view.scroll_y);
    }
    CHECK(realmrun_map_view_set_zoom(&fs->view, &map, 27));
    check_terrain_cache_render(fs, 0, 0);
    fs->view.anim_tick++;
    check_terrain_cache_render(fs, 0, 0);
    fs->view.shade_areas = 1;
    check_terrain_cache_render(fs, 0, 0);
    cities.cities[0].side = 2;
    check_terrain_cache_render(fs, 0, 0);
    cities.cities[0].razed = 1;
    check_terrain_cache_render(fs, 0, 0);
    check_terrain_cache_render(fs, -12, -9);
    check_terrain_cache_render(fs, 27, 21);
    check_terrain_cache_render(fs, INT_MAX, INT_MIN);

    realmrun_frontend_session_set_viewport(fs, VIEW_W - 1, VIEW_H - 1);
    CHECK(!fs->tc_valid);
    check_terrain_cache_render(fs, -5, 8);
    realmrun_frontend_session_set_viewport(fs, 4096, 1025);
    CHECK(!fs->tc_valid && fs->terrain_cache_cap == VIEW_W * VIEW_H);
    check_terrain_cache_render(fs, 0, 0);
    CHECK(!fs->tc_valid);

    realmrun_frontend_session_close(fs);
    CHECK(fs->terrain_cache == NULL);
    free(fs);
    free(terrain_pixels);
    free(city_pixels);
    free(sprites);
}

int main(void)
{
    char dir[1024];
    const city_spec cs[] = {{"Home", 0, 0, 1}, {"Other", 5, 5, 2}};
    const int active[] = {1, 2};
    make_fixture(dir, 6, 6, 8, cs, 2, active, 2);

    char savea[1064], saveb[1064], bigpath[1064];
    snprintf(savea, sizeof(savea), "%s/a.save", dir);
    snprintf(saveb, sizeof(saveb), "%s/b.save", dir);
    snprintf(bigpath, sizeof(bigpath), "%s/big.save", dir);

    realmrun_frontend_opts opts;
    memset(&opts, 0, sizeof opts);
    opts.scenario_dir = dir;
    opts.seed = 7;
    opts.start_treasury = 100;

    test_invalid_and_lifecycle(&opts, savea);
    test_ai_sides_and_roundtrip(&opts, dir, savea, saveb, bigpath);
    test_hotseat_and_finding_3_9(savea, saveb, &opts);
    test_round5_and_codepatch(&opts, savea);
    test_setup_carry_and_quests();
    test_load_blob_resets_popups_and_dead_heroes(&opts);
    test_roll_hero_offer_ai_atomic_and_razed(&opts);
    test_learn_hero_skill_group_move_stack_only(&opts);
    test_trade_hero_item_requires_same_tile();
    test_city_2x2_and_razed_events(&opts);
    test_site_state_roundtrip(&opts, savea);
    test_portal_destination(&opts);
    test_allied_fog_survives_turn_handoff(&opts);
    test_terrain_scroll_cache();

    cleanup_fixture(dir);
    TEST_EXIT();
}
