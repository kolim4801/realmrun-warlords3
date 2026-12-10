/* SPDX-License-Identifier: GPL-3.0-or-later */
/* T-M6-03b live stack-vs-stack attack-bridge tests. Synthetic scenario dirs built
 * at test time from the S-M4-01d recipe (MAP + CITY records + active SIDES) — no
 * game bytes/names/numbers. Covers: adjacency/side/ownership/defender validation
 * with NO mutation on an invalid call, a deterministic outcome per seed, the
 * losing stack removed, a win rolling into a city capture, and the attacker moving
 * onto the vacated city tile. The combat stats are realmrun's own neutral
 * placeholders (game.h), NOT original numbers. */
#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE
#include "test_util.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../src/core/game.h"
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

static int city_index_at(const realmrun_game *g, unsigned x, unsigned y)
{
    for (int i = 0; i < g->cities.count; i++)
        if (g->cities.cities[i].x == x && g->cities.cities[i].y == y) return i;
    return -1;
}

/* Spawn a land stack of `side` at (x,y) with `n` units, each move allowance 2. */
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

/* ------------------------------------------------------------------ */
/* Tests                                                                */
/* ------------------------------------------------------------------ */

/* Every validation failure returns E_INVALID and mutates nothing. */
static void test_validation(void)
{
    char dir[1024];
    const city_spec cs[] = {
        {"Home", 0, 0, 100, 1},
        {"Tgt",  2, 2, 100, REALMRUN_SIDE_NEUTRAL},
    };
    const int active[] = {1, 2};

    realmrun_scenario *scn = open_fixture(dir, 6, 6, 8, cs, 2, active, 2);
    if (scn) {
        realmrun_game *g = calloc(1, sizeof(*g));
        realmrun_game_config cfg = cfg_seed(7);
        CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);
        CHECK(g->current == 1);

        const realmrun_spl fortify = {
            .mana_cost = 1,
            .effect_count = 1,
            .effects = {{.effect_code = REALMRUN_EFFECT_FORTIFY, .param1 = 1}},
        };
        int home = city_index_at(g, 0, 0);
        int target = city_index_at(g, 2, 2);
        CHECK(home >= 0 && target >= 0);
        if (home >= 0 && target >= 0) {
            g->sides[1].mana = 2;
            CHECK(realmrun_game_cast_spell(g, 1, 0, &fortify, 2, 2, NULL) == REALMRUN_OK);
            CHECK(g->cities.cities[target].defence == 100);
            CHECK(realmrun_game_cast_spell(g, 1, 0, &fortify, 0, 0, NULL) == REALMRUN_OK);
            CHECK(g->cities.cities[home].defence == 115);
        }

        int atk = spawn_stack(g, 1, 1, 1, 2);  /* diagonally adjacent to (2,2) */
        int def = spawn_stack(g, 2, 2, 2, 1);  /* defender on the target city  */
        int lone = spawn_stack(g, 1, 4, 4, 2); /* no foreign neighbour         */
        int enemy = spawn_stack(g, 2, 5, 5, 1);/* side-2 stack (not current)   */
        realmrun_game_refresh_side_fog(g, 1);

        realmrun_game_attack_result r;

        /* NULL game / NULL rng. */
        CHECK(realmrun_game_attack(NULL, atk, 2, 2, &g->rng, &r) == REALMRUN_E_INVALID);
        CHECK(realmrun_game_attack(g, atk, 2, 2, NULL, &r) == REALMRUN_E_INVALID);

        /* Dead/out-of-range attacker. */
        CHECK(realmrun_game_attack(g, -1, 2, 2, &g->rng, &r) == REALMRUN_E_INVALID);
        CHECK(realmrun_game_attack(g, REALMRUN_STACK_POOL, 2, 2, &g->rng, &r) == REALMRUN_E_INVALID);

        /* Attacker not owned by the current side (side 2 while current == 1). */
        CHECK(realmrun_game_attack(g, enemy, 2, 2, &g->rng, &r) == REALMRUN_E_INVALID);

        /* Target off the map. */
        CHECK(realmrun_game_attack(g, atk, 99, 99, &g->rng, &r) == REALMRUN_E_INVALID);

        /* Non-adjacent and same-tile targets. */
        CHECK(realmrun_game_attack(g, atk, 4, 4, &g->rng, &r) == REALMRUN_E_INVALID);
        CHECK(realmrun_game_attack(g, atk, 1, 1, &g->rng, &r) == REALMRUN_E_INVALID);

        /* Adjacent to an EMPTY tile (no foreign defender) => E_INVALID. The lone
         * stack sits at (4,4); (4,3) is bare terrain. */
        CHECK(realmrun_game_attack(g, lone, 4, 3, &g->rng, &r) == REALMRUN_E_INVALID);

        /* A stack with no movement remaining cannot attack a visible defender. */
        realmrun_stack *attacker = realmrun_stack_at(&g->stacks, atk);
        const uint16_t saved_mp = attacker->units[0].move_points;
        attacker->units[0].move_points = 0;
        memset(&r, 0xA5, sizeof(r));
        CHECK(realmrun_fog_visible(&g->fog, 1, 2, 2) == 1);
        CHECK(realmrun_game_attack(g, atk, 2, 2, &g->rng, &r) == REALMRUN_E_INVALID);
        attacker->units[0].move_points = saved_mp;

        CHECK(r.outcome == REALMRUN_COMBAT_ATTACKER_WINS && r.rounds == 0 &&
              r.attacker_survivors == 0 && r.defender_survivors == 0 &&
              r.city_captured == 0);
        CHECK(realmrun_stack_at(&g->stacks, atk)->count == 2);
        CHECK(realmrun_stack_at(&g->stacks, def)->count == 1);
        CHECK(g->cities.cities[city_index_at(g, 2, 2)].side == REALMRUN_SIDE_NEUTRAL);

        realmrun_game_free(g);
        free(g);
        realmrun_scenario_close(scn);
    }
    cleanup_fixture(dir);
}

/* Two same-seed attacks on identical state produce identical results. */
static void test_deterministic(void)
{
    char dir[1024];
    const city_spec cs[] = {
        {"Home", 0, 0, 100, 1},
        {"Tgt",  2, 2, 100, 2},
    };
    const int active[] = {1, 2};

    realmrun_scenario *scn = open_fixture(dir, 6, 6, 8, cs, 2, active, 2);
    if (scn) {
        realmrun_game_attack_result r[2];
        int atk_left[2], def_used[2];
        for (int run = 0; run < 2; run++) {
            realmrun_game *g = calloc(1, sizeof(*g));
            realmrun_game_config cfg = cfg_seed(42);
            CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);
            int atk = spawn_stack(g, 1, 1, 1, 3);
            spawn_stack(g, 2, 2, 2, 3);
            realmrun_game_refresh_side_fog(g, 1);
            CHECK(realmrun_game_attack(g, atk, 2, 2, &g->rng, &r[run]) == REALMRUN_OK);
            const realmrun_stack *as = realmrun_stack_at(&g->stacks, atk);
            atk_left[run] = as ? as->count : 0;
            def_used[run] = realmrun_game_side_stack_count(g, 2);
            realmrun_game_free(g);
            free(g);
        }
        CHECK(r[0].outcome == r[1].outcome);
        CHECK(r[0].attacker_survivors == r[1].attacker_survivors);
        CHECK(r[0].defender_survivors == r[1].defender_survivors);
        CHECK(r[0].rounds == r[1].rounds);
        CHECK(r[0].city_captured == r[1].city_captured);
        CHECK(atk_left[0] == atk_left[1]);
        CHECK(def_used[0] == def_used[1]);
        realmrun_scenario_close(scn);
    }
    cleanup_fixture(dir);
}

/* A decisive win: a strong attacker destroys a lone defender on an UNDEFENDED-
 * walled (defence 0) enemy city, the defender stack is removed, the city is
 * captured, and the attacker moves onto the city tile keeping its survivors. */
static void test_win_capture(void)
{
    char dir[1024];
    const city_spec cs[] = {
        {"Home", 0, 0, 100, 1},
        {"Tgt",  2, 2, 0,   2}, /* enemy city, zero defence => no fortify bonus */
    };
    const int active[] = {1, 2};

    realmrun_scenario *scn = open_fixture(dir, 6, 6, 8, cs, 2, active, 2);
    if (scn) {
        /* Most seeds give the 8-vs-1 attacker a win (defender needs 8 wins in a
         * row, p = 1/256); scan a few so the capture assertion is deterministic. */
        int found = 0;
        for (uint64_t seed = 0; seed < 32 && !found; seed++) {
            realmrun_game *g = calloc(1, sizeof(*g));
            realmrun_game_config cfg = cfg_seed(seed);
            CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);
            int atk = spawn_stack(g, 1, 1, 1, 8);
            int def = spawn_stack(g, 2, 2, 2, 1);
            realmrun_game_refresh_side_fog(g, 1);
            int tci = city_index_at(g, 2, 2);

            realmrun_game_attack_result r;
            CHECK(realmrun_game_attack(g, atk, 2, 2, &g->rng, &r) == REALMRUN_OK);

            if (r.outcome == REALMRUN_COMBAT_ATTACKER_WINS) {
                found = 1;
                CHECK(r.city_captured == 1);
                CHECK(r.defender_survivors == 0);
                CHECK(r.attacker_survivors > 0);
                /* defender stack gone, attacker on the city tile, city ours */
                CHECK(realmrun_stack_at(&g->stacks, def) == NULL);
                const realmrun_stack *as = realmrun_stack_at(&g->stacks, atk);
                CHECK(as && as->x == 2 && as->y == 2);
                CHECK(as->count == r.attacker_survivors);
                CHECK(g->cities.cities[tci].side == 1);
                CHECK(realmrun_game_side_stack_count(g, 2) == 0);
            }
            realmrun_game_free(g);
            free(g);
        }
        CHECK(found);
        realmrun_scenario_close(scn);
    }
    cleanup_fixture(dir);
}

static void test_win_city_still_defended(void)
{
    char dir[1024];
    const city_spec cs[] = {{"Home", 0, 0, 100, 1}, {"Tgt", 2, 2, 0, 2}};
    const int active[] = {1, 2};
    realmrun_scenario *scn = open_fixture(dir, 6, 6, 8, cs, 2, active, 2);
    if (scn) {
        int won = 0;
        for (uint64_t seed = 0; seed < 32 && !won; seed++) {
            realmrun_game *g = calloc(1, sizeof(*g));
            realmrun_game_config cfg = cfg_seed(seed);
            CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);
            int atk = spawn_stack(g, 1, 1, 1, 8);
            int def = spawn_stack(g, 2, 2, 2, 1);
            int garrison = spawn_stack(g, 2, 3, 3, 1);
            realmrun_game_refresh_side_fog(g, 1);
            int tci = city_index_at(g, 2, 2);

            realmrun_game_attack_result r = {0};
            realmrun_err e = realmrun_game_attack(g, atk, 2, 2, &g->rng, &r);
            CHECK(e == REALMRUN_OK);
            if (e == REALMRUN_OK && r.outcome == REALMRUN_COMBAT_ATTACKER_WINS) {
                won = 1;
                CHECK(r.city_captured == 0);
                CHECK(tci >= 0 && g->cities.cities[tci].side == 2);
                CHECK(realmrun_stack_at(&g->stacks, def) == NULL);
                const realmrun_stack *s = realmrun_stack_at(&g->stacks, garrison);
                CHECK(s && s->side == 2 && s->x == 3u && s->y == 3u && s->count == 1);
            }
            realmrun_game_free(g);
            free(g);
        }
        CHECK(won);
        realmrun_scenario_close(scn);
    }
    cleanup_fixture(dir);
}

/* A decisive loss: a lone attacker against a strong fortified defender is
 * destroyed, the defender keeps the city, and nothing is captured. */
static void test_loss(void)
{
    char dir[1024];
    const city_spec cs[] = {
        {"Home", 0, 0, 100, 1},
        {"Tgt",  2, 2, 100, 2}, /* strong defence + big garrison */
    };
    const int active[] = {1, 2};

    realmrun_scenario *scn = open_fixture(dir, 6, 6, 8, cs, 2, active, 2);
    if (scn) {
        int found = 0;
        for (uint64_t seed = 0; seed < 32 && !found; seed++) {
            realmrun_game *g = calloc(1, sizeof(*g));
            realmrun_game_config cfg = cfg_seed(seed);
            CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);
            int atk = spawn_stack(g, 1, 1, 1, 1);
            int def = spawn_stack(g, 2, 2, 2, 8);
            realmrun_game_refresh_side_fog(g, 1);
            int tci = city_index_at(g, 2, 2);

            realmrun_game_attack_result r;
            CHECK(realmrun_game_attack(g, atk, 2, 2, &g->rng, &r) == REALMRUN_OK);

            if (r.outcome == REALMRUN_COMBAT_DEFENDER_WINS) {
                found = 1;
                CHECK(r.city_captured == 0);
                CHECK(r.attacker_survivors == 0);
                CHECK(r.defender_survivors > 0);
                CHECK(realmrun_stack_at(&g->stacks, atk) == NULL); /* attacker gone */
                const realmrun_stack *ds = realmrun_stack_at(&g->stacks, def);
                CHECK(ds && ds->x == 2 && ds->y == 2);             /* defender holds */
                CHECK(g->cities.cities[tci].side == 2);            /* city unchanged */
            }
            realmrun_game_free(g);
            free(g);
        }
        CHECK(found);
        realmrun_scenario_close(scn);
    }
    cleanup_fixture(dir);
}

/* Attacking a foreign stack on OPEN ground (no city on the tile): the loser is
 * removed and no capture happens regardless of who wins. */
static void test_open_field(void)
{
    char dir[1024];
    const city_spec cs[] = {
        {"Home", 0, 0, 100, 1}, /* only city; (2,2) is bare terrain */
    };
    const int active[] = {1, 2};

    realmrun_scenario *scn = open_fixture(dir, 6, 6, 8, cs, 1, active, 2);
    if (scn) {
        realmrun_game *g = calloc(1, sizeof(*g));
        realmrun_game_config cfg = cfg_seed(3);
        CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);
        int atk = spawn_stack(g, 1, 1, 1, 4);
        int def = spawn_stack(g, 2, 2, 2, 1);
        realmrun_game_refresh_side_fog(g, 1);

        realmrun_game_attack_result r;
        CHECK(realmrun_game_attack(g, atk, 2, 2, &g->rng, &r) == REALMRUN_OK);
        CHECK(r.city_captured == 0);
        /* Exactly one of the two stacks remains; the loser was freed. */
        int alive = (realmrun_stack_at(&g->stacks, atk) != NULL) +
                    (realmrun_stack_at(&g->stacks, def) != NULL);
        CHECK(alive == 1);
        if (r.outcome == REALMRUN_COMBAT_ATTACKER_WINS) {
            const realmrun_stack *as = realmrun_stack_at(&g->stacks, atk);
            CHECK(as && as->x == 1 && as->y == 1); /* winner stays put (no city) */
        }
        realmrun_game_free(g);
        free(g);
        realmrun_scenario_close(scn);
    }
    cleanup_fixture(dir);
}

static void hero_last_lookup(uint8_t kind, const realmrun_codepatch *cfg,
                             realmrun_combat_unit *out, void *user)
{
    (void)cfg;
    (void)user;
    int hero = kind == REALMRUN_GAME_HERO_KIND_BASE;
    *out = realmrun_combat_unit_make(hero ? "Hero" : "Regular",
                                     hero ? 3 : 1, 1, hero);
}

static void test_sort_w3dlr_hero_last(void)
{
    char dir[1024];
    const city_spec cs[] = {{"Home", 0, 0, 100, 1}};
    const int active[] = {1, 2};

    realmrun_scenario *scn = open_fixture(dir, 6, 6, 8, cs, 1, active, 2);
    if (scn) {
        int found = 0;
        for (uint64_t seed = 0; seed < 32 && !found; seed++) {
            realmrun_game *g = calloc(1, sizeof(*g));
            realmrun_game_config cfg = cfg_seed(seed);
            cfg.combat_lookup = hero_last_lookup;
            CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);
            int atk = spawn_stack(g, 1, 1, 1, 2);
            spawn_stack(g, 2, 2, 2, 1);
            realmrun_game_refresh_side_fog(g, 1);
            realmrun_stack *as = realmrun_stack_at(&g->stacks, atk);
            CHECK(as && as->count == 2);
            if (as && as->count == 2) {
                as->units[0].kind = REALMRUN_GAME_HERO_KIND_BASE;

                realmrun_game_attack_result r;
                CHECK(realmrun_game_attack(g, atk, 2, 2, &g->rng, &r) == REALMRUN_OK);
                if (r.attacker_survivors == 1) {
                    found = 1;
                    CHECK(r.outcome == REALMRUN_COMBAT_ATTACKER_WINS);
                    as = realmrun_stack_at(&g->stacks, atk);
                    CHECK(as && as->count == 1 &&
                          as->units[0].kind == REALMRUN_GAME_HERO_KIND_BASE);
                }
            }
            realmrun_game_free(g);
            free(g);
        }
        CHECK(found);
        realmrun_scenario_close(scn);
    }
    cleanup_fixture(dir);
}

static void test_siege_multi_stack_city(int empty_defender, int already_adjacent,
                                       uint16_t move_points)
{
    char dir[1024];
    const city_spec cs[] = {
        {"Home", 0, 0, 100, 1},
        {"Tgt", 2, 2, 0, 2},
    };
    const int active[] = {1, 2};

    realmrun_scenario *scn = open_fixture(dir, 6, 6, 8, cs, 2, active, 2);
    if (scn) {
        int found = 0;
        for (uint64_t seed = 0; seed < 32 && !found; seed++) {
            realmrun_game *g = calloc(1, sizeof(*g));
            realmrun_game_config cfg = cfg_seed(seed);
            CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);
            int atk = spawn_stack(g, 1, 1, already_adjacent ? 2 : 1, 8);
            realmrun_stack *attacker = realmrun_stack_at(&g->stacks, atk);
            for (int i = 0; i < attacker->count; i++) {
                attacker->units[i].move_points = move_points;
                attacker->units[i].move_max = move_points;
            }
            int def1 = spawn_stack(g, 2, 2, 2, 1);
            int def2 = spawn_stack(g, 2, already_adjacent ? 2 : 3, 3,
                                   empty_defender ? 0 : 1);
            int tci = city_index_at(g, 2, 2);
            CHECK(def1 >= 0 && def2 >= 0 && def1 != def2);

            realmrun_game_refresh_side_fog(g, 1);
            realmrun_game_attack_result r;
            realmrun_err err = realmrun_game_attack_siege(g, atk, 2, 2, &g->rng, &r);
            CHECK(err == REALMRUN_OK);
            if (r.outcome == REALMRUN_COMBAT_ATTACKER_WINS) {
                found = 1;
                CHECK(realmrun_stack_at(&g->stacks, def1) == NULL);
                if (empty_defender) {
                    const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, atk);
                    CHECK(r.city_captured == 1);
                    CHECK(tci >= 0 && g->cities.cities[tci].side == 1);
                    CHECK(s && s->x == 2u && s->y == 2u);
                    CHECK(realmrun_stack_move_points(s) == move_points - 1u);
                } else if ((!already_adjacent && move_points == 2u) ||
                           (already_adjacent && move_points == 1u)) {
                    const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, atk);
                    CHECK(s && s->x == 1u && s->y == (already_adjacent ? 2u : 1u));
                    CHECK(!r.city_captured);
                    CHECK(tci >= 0 && g->cities.cities[tci].side == 2);
                    const realmrun_stack *d = realmrun_stack_at_const(&g->stacks, def2);
                    CHECK(d && d->count == 1);
                    CHECK(realmrun_stack_move_points(s) == (already_adjacent ? 0u : 1u));
                } else {
                    CHECK(r.city_captured == 1);
                    CHECK(realmrun_stack_at(&g->stacks, def2) == NULL);
                    CHECK(tci >= 0 && g->cities.cities[tci].side == 1);
                    CHECK(realmrun_game_side_stack_count(g, 2) == 0);
                    CHECK(realmrun_stack_move_points(attacker) == 0u);
                    if (already_adjacent)
                        CHECK(attacker->x == 2 && attacker->y == 3);
                }
            }
            realmrun_game_free(g);
            free(g);
        }
        CHECK(found);
        realmrun_scenario_close(scn);
    }
    cleanup_fixture(dir);
}

static void test_siege_skips_unrelated_hostile_city(void)
{
    char dir[1024];
    const city_spec cs[] = {
        {"Home", 0, 0, 100, 1},
        {"Tgt",  2, 2, 0,   2},
        {"Trap", 0, 2, 0,   3},
    };
    const int active[] = {1, 2, 3};

    realmrun_scenario *scn = open_fixture(dir, 6, 6, 8, cs, 3, active, 3);
    if (scn) {
        int found = 0;
        for (uint64_t seed = 0; seed < 32 && !found; seed++) {
            realmrun_game *g = calloc(1, sizeof(*g));
            realmrun_game_config cfg = cfg_seed(seed);
            CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);

            uint8_t trn[512] = {0};
            trn[0] = 2u;
            memcpy(trn + 6u, "pln", 4u);
            memcpy(trn + 15u, "wtr", 4u);
            memcpy(trn + 434u, "nvl", 4u);
            memcpy(trn + 443u, "fly", 4u);
            memset(trn + 448u, 0xFFu, 20u);
            memcpy(g->terrain_blob, trn, sizeof(trn));
            g->terrain_len = sizeof(trn);

            realmrun_map patched_map = *g->map;
            uint8_t cells_copy[8u * 6u * REALMRUN_MAP_CELL];
            CHECK(patched_map.cell_bytes <= sizeof(cells_copy));
            memcpy(cells_copy, g->map->cells, patched_map.cell_bytes);
            cells_copy[(2u * patched_map.row_stride + 2u) * REALMRUN_MAP_CELL] = 1u;
            patched_map.cells = cells_copy;
            g->map = &patched_map;

            int atk = spawn_stack(g, 1, 1, 1, 8);
            realmrun_stack *attacker = realmrun_stack_at(&g->stacks, atk);
            for (int i = 0; i < attacker->count; i++) {
                attacker->units[i].move_points = 4u;
                attacker->units[i].move_max = 4u;
            }
            int def1 = spawn_stack(g, 2, 2, 2, 1);
            int def2 = spawn_stack(g, 2, 2, 3, 1);
            int tgt_ci = city_index_at(g, 2, 2);
            int trap_ci = city_index_at(g, 0, 2);
            CHECK(def1 >= 0 && def2 >= 0 && tgt_ci >= 0 && trap_ci >= 0);

            realmrun_game_refresh_side_fog(g, 1);
            realmrun_game_attack_result r;
            CHECK(realmrun_game_attack_siege(g, atk, 2, 2, &g->rng, &r) == REALMRUN_OK);
            if (r.outcome == REALMRUN_COMBAT_ATTACKER_WINS) {
                found = 1;
                const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, atk);
                CHECK(realmrun_stack_at(&g->stacks, def1) == NULL);
                CHECK(realmrun_stack_at(&g->stacks, def2) != NULL);
                CHECK(!r.city_captured);
                CHECK(g->cities.cities[tgt_ci].side == 2);
                CHECK(g->cities.cities[trap_ci].side == 3);
                CHECK(s && s->x == 1 && s->y == 1);
            }
            realmrun_game_free(g);
            free(g);
        }
        CHECK(found);
        realmrun_scenario_close(scn);
    }
    cleanup_fixture(dir);
}

static void test_siege_picks_reachable_defender(void)
{
    char dir[1024];
    const city_spec cs[] = {
        {"Home", 0, 0, 100, 1},
        {"Tgt",  2, 2, 0,   2},
    };
    const int active[] = {1, 2};

    realmrun_scenario *scn = open_fixture(dir, 6, 6, 8, cs, 2, active, 2);
    if (scn) {
        int found = 0;
        for (uint64_t seed = 0; seed < 32 && !found; seed++) {
            realmrun_game *g = calloc(1, sizeof(*g));
            realmrun_game_config cfg = cfg_seed(seed);
            CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);
            int atk = spawn_stack(g, 1, 1, 2, 8);
            int def1 = spawn_stack(g, 2, 2, 2, 1);
            int def2 = spawn_stack(g, 2, 3, 2, 1);
            int def3 = spawn_stack(g, 2, 2, 3, 1);
            int tci = city_index_at(g, 2, 2);
            CHECK(def1 >= 0 && def2 >= 0 && def3 >= 0 && tci >= 0);

            realmrun_game_refresh_side_fog(g, 1);
            realmrun_game_attack_result r;
            CHECK(realmrun_game_attack_siege(g, atk, 2, 2, &g->rng, &r) == REALMRUN_OK);
            if (r.outcome == REALMRUN_COMBAT_ATTACKER_WINS &&
                realmrun_stack_at(&g->stacks, def1) == NULL &&
                realmrun_stack_at(&g->stacks, def3) == NULL) {
                found = 1;
                const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, atk);
                CHECK(realmrun_stack_at(&g->stacks, def2) != NULL);
                CHECK(!r.city_captured);
                CHECK(g->cities.cities[tci].side == 2);
                CHECK(s && s->x == 1 && s->y == 2);
            }
            realmrun_game_free(g);
            free(g);
        }
        CHECK(found);
        realmrun_scenario_close(scn);
    }
    cleanup_fixture(dir);
}

static void test_siege_reposition_reveals_fog(void)
{
    char dir[1024];
    const city_spec cs[] = {
        {"Home", 0, 0, 100, 1},
        {"Tgt",  3, 3, 0,   2},
    };
    const int active[] = {1, 2};

    realmrun_scenario *scn = open_fixture(dir, 8, 8, 8, cs, 2, active, 2);
    if (scn) {
        int found = 0;
        for (uint64_t seed = 0; seed < 32 && !found; seed++) {
            realmrun_game *g = calloc(1, sizeof(*g));
            realmrun_game_config cfg = cfg_seed(seed);
            cfg.sight = 2u;
            CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);

            realmrun_map patched_map = *g->map;
            uint8_t cells_copy[8u * 8u * REALMRUN_MAP_CELL];
            CHECK(patched_map.cell_bytes <= sizeof(cells_copy));
            memcpy(cells_copy, g->map->cells, patched_map.cell_bytes);
            cells_copy[(2u * patched_map.row_stride + 3u) * REALMRUN_MAP_CELL +
                       REALMRUN_CELL_ROAD] = 1u;
            patched_map.cells = cells_copy;
            g->map = &patched_map;

            int atk = spawn_stack(g, 1, 2, 2, 8);
            realmrun_stack *attacker = realmrun_stack_at(&g->stacks, atk);
            for (int i = 0; i < attacker->count; i++) {
                attacker->units[i].move_points = 3u;
                attacker->units[i].move_max = 3u;
            }
            int def1 = spawn_stack(g, 2, 3, 3, 1);
            int def2 = spawn_stack(g, 2, 4, 3, 1);
            int def3 = spawn_stack(g, 2, 4, 4, 1);
            CHECK(def1 >= 0 && def2 >= 0 && def3 >= 0);

            realmrun_game_refresh_side_fog(g, 1);
            CHECK(realmrun_fog_visible(&g->fog, 1, 5, 0) == 0);

            realmrun_game_attack_result r;
            CHECK(realmrun_game_attack_siege(g, atk, 3, 3, &g->rng, &r) == REALMRUN_OK);
            const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, atk);
            if (r.outcome == REALMRUN_COMBAT_ATTACKER_WINS &&
                s && s->x == 3u && s->y == 2u) {
                found = 1;
                CHECK(!r.city_captured);
                CHECK(realmrun_fog_visible(&g->fog, 1, 5, 0) == 1);
            }
            realmrun_game_free(g);
            free(g);
        }
        CHECK(found);
        realmrun_scenario_close(scn);
    }
    cleanup_fixture(dir);
}

static void test_siege_skips_allied_defender(void)
{
    char dir[1024];
    const city_spec cs[] = {
        {"Home", 0, 0, 100, 1},
        {"Tgt", 2, 2, 0, 3},
    };
    const int active[] = {1, 2, 3};
    realmrun_scenario *scn = open_fixture(dir, 6, 6, 8, cs, 2, active, 3);
    CHECK(scn != NULL);
    if (!scn) return;

    realmrun_game *g = calloc(1, sizeof(*g));
    realmrun_game_config cfg = cfg_seed(0);
    cfg.sight = 1u;
    CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);
    int atk = spawn_stack(g, 1, 1, 1, 8);
    realmrun_stack *attacker = realmrun_stack_at(&g->stacks, atk);
    for (int i = 0; i < attacker->count; i++) {
        attacker->units[i].move_points = 4u;
        attacker->units[i].move_max = 4u;
    }
    int def = spawn_stack(g, 3, 2, 2, 1);
    int ally = spawn_stack(g, 2, 3, 2, 1);
    realmrun_game_refresh_side_fog(g, 2);
    realmrun_fog_share(&g->fog, 1, 2);
    realmrun_game_refresh_side_fog(g, 1);
    CHECK(realmrun_game_stack_visible_to(
              g, realmrun_stack_at_const(&g->stacks, ally), 1, 0));

    realmrun_game_attack_result r;
    CHECK(realmrun_game_attack_siege(g, atk, 2, 2, &g->rng, &r) == REALMRUN_OK);
    CHECK(r.outcome == REALMRUN_COMBAT_ATTACKER_WINS);
    CHECK(realmrun_stack_at_const(&g->stacks, def) == NULL);
    const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, ally);
    CHECK(s && s->side == 2 && s->x == 3u && s->y == 2u && s->count == 1);
    CHECK(r.city_captured == 0 && g->cities.cities[1].side == 3);
    s = realmrun_stack_at_const(&g->stacks, atk);
    CHECK(s && s->x == 1u && s->y == 1u);

    realmrun_game_free(g);
    free(g);
    realmrun_scenario_close(scn);
    cleanup_fixture(dir);
}

static void test_siege_skips_invisible_defender(void)
{
    char dir[1024];
    const city_spec cs[] = {
        {"Home", 0, 0, 100, 1},
        {"Tgt",  2, 2, 0,   2},
    };
    const int active[] = {1, 2};

    realmrun_scenario *scn = open_fixture(dir, 6, 6, 8, cs, 2, active, 2);
    if (scn) {
        int found = 0;
        for (uint64_t seed = 0; seed < 32 && !found; seed++) {
            realmrun_game *g = calloc(1, sizeof(*g));
            realmrun_game_config cfg = cfg_seed(seed);
            cfg.sight = 2u;
            CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);
            int atk = spawn_stack(g, 1, 1, 1, 8);
            realmrun_stack *attacker = realmrun_stack_at(&g->stacks, atk);
            for (int i = 0; i < attacker->count; i++) {
                attacker->units[i].move_points = 4u;
                attacker->units[i].move_max = 4u;
            }
            int def1 = spawn_stack(g, 2, 2, 2, 1);
            int def2 = spawn_stack(g, 2, 3, 3, 1);
            realmrun_stack *d2 = realmrun_stack_at(&g->stacks, def2);
            CHECK(def1 >= 0 && d2 != NULL);
            d2->ench_mask = REALMRUN_ENCH_INVISIBLE;
            realmrun_game_refresh_side_fog(g, 1);

            realmrun_game_attack_result r;
            CHECK(realmrun_game_attack_siege(g, atk, 2, 2, &g->rng, &r) == REALMRUN_OK);
            if (r.outcome == REALMRUN_COMBAT_ATTACKER_WINS) {
                found = 1;
                const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, atk);
                CHECK(realmrun_stack_at(&g->stacks, def1) == NULL);
                CHECK(realmrun_stack_at(&g->stacks, def2) != NULL);
                CHECK(!r.city_captured);
                CHECK(s && s->x == 1u && s->y == 1u);
            }
            realmrun_game_free(g);
            free(g);
        }
        CHECK(found);
        realmrun_scenario_close(scn);
    }
    cleanup_fixture(dir);
}

static void test_siege_skips_unrevealed_fog(void)
{
    char dir[1024];
    const city_spec cs[] = {
        {"Home", 0, 0, 100, 1},
        {"Tgt",  2, 2, 0,   2},
    };
    const int active[] = {1, 2};

    realmrun_scenario *scn = open_fixture(dir, 6, 6, 8, cs, 2, active, 2);
    if (scn) {
        int found = 0;
        for (uint64_t seed = 0; seed < 32 && !found; seed++) {
            realmrun_game *g = calloc(1, sizeof(*g));
            realmrun_game_config cfg = cfg_seed(seed);
            cfg.sight = 2u;
            CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);
            int atk = spawn_stack(g, 1, 1, 1, 8);
            realmrun_stack *attacker = realmrun_stack_at(&g->stacks, atk);
            for (int i = 0; i < attacker->count; i++) {
                attacker->units[i].move_points = 4u;
                attacker->units[i].move_max = 4u;
            }
            int def1 = spawn_stack(g, 2, 2, 2, 1);
            int def2 = spawn_stack(g, 2, 3, 3, 1);
            realmrun_stack *d2 = realmrun_stack_at(&g->stacks, def2);
            CHECK(def1 >= 0 && d2 != NULL);
            d2->ench_mask = 0;
            realmrun_fog_reveal(&g->fog, 1, 2, 2, 0);

            realmrun_game_attack_result r;
            CHECK(realmrun_game_attack_siege(g, atk, 2, 2, &g->rng, &r) == REALMRUN_OK);
            if (r.outcome == REALMRUN_COMBAT_ATTACKER_WINS) {
                found = 1;
                const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, atk);
                CHECK(realmrun_stack_at(&g->stacks, def1) == NULL);
                CHECK(realmrun_stack_at(&g->stacks, def2) != NULL);
                CHECK(!r.city_captured);
                CHECK(s && s->x == 1u && s->y == 1u);
            }
            realmrun_game_free(g);
            free(g);
        }
        CHECK(found);
        realmrun_scenario_close(scn);
    }
    cleanup_fixture(dir);
}

static void test_siege_visible_stack_sharing_tile_with_invisible(void)
{
    char dir[1024];
    const city_spec cs[] = {
        {"Home", 0, 0, 100, 1},
        {"Tgt",  2, 2, 0,   2},
    };
    const int active[] = {1, 2};

    realmrun_scenario *scn = open_fixture(dir, 6, 6, 8, cs, 2, active, 2);
    if (scn) {
        int found = 0;
        for (uint64_t seed = 0; seed < 32 && !found; seed++) {
            realmrun_game *g = calloc(1, sizeof(*g));
            realmrun_game_config cfg = cfg_seed(seed);
            cfg.sight = 2u;
            CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);
            int atk = spawn_stack(g, 1, 1, 1, 8);
            realmrun_stack *attacker = realmrun_stack_at(&g->stacks, atk);
            for (int i = 0; i < attacker->count; i++) {
                attacker->units[i].move_points = 5u;
                attacker->units[i].move_max = 5u;
            }
            int def1 = spawn_stack(g, 2, 2, 2, 1);
            int def_inv = spawn_stack(g, 2, 3, 3, 1);
            realmrun_stack *invisible = realmrun_stack_at(&g->stacks, def_inv);
            CHECK(def1 >= 0 && invisible != NULL);
            invisible->ench_mask = REALMRUN_ENCH_INVISIBLE;
            int def_vis = spawn_stack(g, 2, 3, 3, 1);
            CHECK(def_vis >= 0 && def_vis != def_inv);
            realmrun_game_refresh_side_fog(g, 1);

            realmrun_game_attack_result r;
            CHECK(realmrun_game_attack_siege(g, atk, 2, 2, &g->rng, &r) == REALMRUN_OK);
            if (r.outcome == REALMRUN_COMBAT_ATTACKER_WINS) {
                found = 1;
                CHECK(realmrun_stack_at(&g->stacks, def1) == NULL);
                CHECK(realmrun_stack_at(&g->stacks, def_vis) == NULL);
                CHECK(realmrun_stack_at(&g->stacks, def_inv) == NULL);
                CHECK(r.city_captured == 1);
            }
            realmrun_game_free(g);
            free(g);
        }
        CHECK(found);
        realmrun_scenario_close(scn);
    }
    cleanup_fixture(dir);
}

static void test_siege_rollback_no_temp_fog_reveal(void)
{
    char dir[1024];
    const city_spec cs[] = {
        {"Home", 0, 0, 100, 1},
        {"Tgt",  3, 3, 0,   2},
    };
    const int active[] = {1, 2};

    realmrun_scenario *scn = open_fixture(dir, 8, 8, 8, cs, 2, active, 2);
    if (scn) {
        int found = 0;
        for (uint64_t seed = 0; seed < 32 && !found; seed++) {
            realmrun_game *g = calloc(1, sizeof(*g));
            realmrun_game_config cfg = cfg_seed(seed);
            cfg.sight = 2u;
            CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);
            int atk = spawn_stack(g, 1, 2, 2, 8);
            realmrun_stack *attacker = realmrun_stack_at(&g->stacks, atk);
            for (int i = 0; i < attacker->count; i++) {
                attacker->units[i].move_points = 4u;
                attacker->units[i].move_max = 4u;
            }
            int def1 = spawn_stack(g, 2, 3, 3, 1);
            int def2 = spawn_stack(g, 2, 4, 4, 1);
            int def3 = spawn_stack(g, 2, 3, 4, 1);
            CHECK(def1 >= 0 && def2 >= 0 && def3 >= 0);
            realmrun_stack_at(&g->stacks, def3)->ench_mask = REALMRUN_ENCH_INVISIBLE;
            realmrun_game_refresh_side_fog(g, 1);
            CHECK(realmrun_fog_visible(&g->fog, 1, 5, 5) == 0);

            realmrun_game_attack_result r;
            CHECK(realmrun_game_attack_siege(g, atk, 3, 3, &g->rng, &r) == REALMRUN_OK);
            if (r.outcome == REALMRUN_COMBAT_ATTACKER_WINS &&
                realmrun_stack_at(&g->stacks, def2) == NULL) {
                found = 1;
                const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, atk);
                CHECK(realmrun_stack_at(&g->stacks, def1) == NULL);
                CHECK(!r.city_captured);
                CHECK(s && s->x == 2u && s->y == 2u);
                CHECK(realmrun_fog_visible(&g->fog, 1, 5, 5) == 0);
                CHECK(realmrun_fog_explored(&g->fog, 1, 5, 5) == 0);
            }
            realmrun_game_free(g);
            free(g);
        }
        CHECK(found);
        realmrun_scenario_close(scn);
    }
    cleanup_fixture(dir);
}

static void test_attack_stranded_relocation_survivor_count(void)
{
    char dir[1024];
    const city_spec cs[] = {
        {"Home", 4, 4, 100, 1},
        {"Tgt",  0, 4, 0,   2},
    };
    const int active[] = {1, 2};

    realmrun_scenario *scn = open_fixture(dir, 6, 6, 8, cs, 2, active, 2);
    if (scn) {
        int found = 0;
        for (uint64_t seed = 0; seed < 32 && !found; seed++) {
            realmrun_game *g = calloc(1, sizeof(*g));
            realmrun_game_config cfg = cfg_seed(seed);
            CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);

            uint8_t trn[512] = {0};
            trn[0] = 2u;
            memcpy(trn + 6u, "pln", 4u);
            memcpy(trn + 15u, "wtr", 4u);
            memcpy(trn + 434u, "nvl", 4u);
            memcpy(trn + 443u, "fly", 4u);
            memset(trn + 448u, 0xFFu, 20u);
            memcpy(g->terrain_blob, trn, sizeof(trn));
            g->terrain_len = sizeof(trn);

            const realmrun_map *orig_map = g->map;
            realmrun_map patched_map = *orig_map;
            uint8_t cells_copy[8u * 6u * REALMRUN_MAP_CELL];
            CHECK(patched_map.cell_bytes <= sizeof(cells_copy));
            memcpy(cells_copy, orig_map->cells, patched_map.cell_bytes);
            for (unsigned y = 0; y < 3; y++) {
                for (unsigned x = 0; x < 3; x++)
                    cells_copy[(y * patched_map.row_stride + x) * REALMRUN_MAP_CELL] = 1u;
            }
            patched_map.cells = cells_copy;
            g->map = &patched_map;

            /* The land units lose flight when combat recomputes movement. */
            int atk = spawn_stack(g, 1, 1, 1, 4);
            realmrun_stack_at(&g->stacks, atk)->move_type = REALMRUN_MOVE_FLYING;
            int def = spawn_stack(g, 2, 2, 1, 1);

            realmrun_game_attack_result r = {0};
            realmrun_game_refresh_side_fog(g, 1);
            CHECK(realmrun_game_attack(g, atk, 2, 1, &g->rng, &r) == REALMRUN_OK);
            if (realmrun_stack_at(&g->stacks, def) == NULL) {
                found = 1;
                CHECK(r.outcome == REALMRUN_COMBAT_ATTACKER_WINS);
                CHECK(r.attacker_survivors == 0);
                CHECK(r.defender_survivors == 0);
                CHECK(realmrun_stack_at(&g->stacks, atk) == NULL);
            }
            g->map = orig_map;
            realmrun_game_free(g);
            free(g);
        }
        CHECK(found);

        int found_city = 0;
        for (uint64_t seed = 0; seed < 32 && !found_city; seed++) {
            realmrun_game *g = calloc(1, sizeof(*g));
            realmrun_game_config cfg = cfg_seed(seed);
            CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);

            uint8_t trn[512] = {0};
            trn[0] = 2u;
            memcpy(trn + 6u, "pln", 4u);
            memcpy(trn + 15u, "wtr", 4u);
            memcpy(trn + 434u, "nvl", 4u);
            memcpy(trn + 443u, "fly", 4u);
            memset(trn + 448u, 0xFFu, 20u);
            memcpy(g->terrain_blob, trn, sizeof(trn));
            g->terrain_len = sizeof(trn);

            const realmrun_map *orig_map = g->map;
            realmrun_map patched_map = *orig_map;
            uint8_t cells_copy[8u * 6u * REALMRUN_MAP_CELL];
            CHECK(patched_map.cell_bytes <= sizeof(cells_copy));
            memcpy(cells_copy, orig_map->cells, patched_map.cell_bytes);
            for (unsigned y = 0; y < 3; y++) {
                for (unsigned x = 0; x < 3; x++)
                    cells_copy[(y * patched_map.row_stride + x) * REALMRUN_MAP_CELL] = 1u;
            }
            patched_map.cells = cells_copy;
            g->map = &patched_map;

            g->cities.cities[1].x = 2;
            g->cities.cities[1].y = 0;

            int atk = spawn_stack(g, 1, 1, 1, 4);
            realmrun_stack_at(&g->stacks, atk)->move_type = REALMRUN_MOVE_FLYING;
            int def = spawn_stack(g, 2, 2, 1, 1);

            realmrun_game_attack_result r = {0};
            realmrun_game_refresh_side_fog(g, 1);
            CHECK(realmrun_game_attack(g, atk, 2, 1, &g->rng, &r) == REALMRUN_OK);
            if (realmrun_stack_at(&g->stacks, def) == NULL) {
                found_city = 1;
                CHECK(r.city_captured == 0);
                CHECK(r.attacker_survivors == 0);
                CHECK(r.outcome == REALMRUN_COMBAT_ATTACKER_WINS);
                CHECK(g->cities.cities[1].side == 2);
                CHECK(realmrun_stack_at(&g->stacks, atk) == NULL);
            }
            g->map = orig_map;
            realmrun_game_free(g);
            free(g);
        }
        CHECK(found_city);
        realmrun_scenario_close(scn);
    }
    cleanup_fixture(dir);
}

static void test_attack_fog_and_siege_opening_visibility(void)
{
    char dir[1024];
    const city_spec cs[] = {
        {"Home", 0, 0, 100, 1},
        {"Tgt",  6, 6, 0,   2},
    };
    const int active[] = {1, 2};

    realmrun_scenario *scn = open_fixture(dir, 10, 10, 16, cs, 2, active, 2);
    if (scn) {
        int found = 0;
        for (uint64_t seed = 0; seed < 32 && !found; seed++) {
            realmrun_game *g = calloc(1, sizeof(*g));
            realmrun_game_config cfg = cfg_seed(seed);
            cfg.sight = 1u;
            CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);

            int atk1 = spawn_stack(g, 1, 5, 5, 4);
            int def1 = spawn_stack(g, 2, 6, 6, 1);
            int atk2 = spawn_stack(g, 1, 3, 1, 4);
            int fdef = spawn_stack(g, 2, 4, 1, 1);
            CHECK(atk1 >= 0 && def1 >= 0 && atk2 >= 0 && fdef >= 0);

            realmrun_fog_begin_turn(&g->fog, 1);
            CHECK(realmrun_fog_visible(&g->fog, 1, 6, 6) == 0);

            realmrun_game_attack_result r = {0};
            CHECK(realmrun_game_attack_siege(g, atk1, 6, 6, &g->rng, &r) ==
                  REALMRUN_E_INVALID);
            CHECK(realmrun_stack_at(&g->stacks, def1) != NULL);

            memset(&r, 0xA5, sizeof(r));
            CHECK(realmrun_game_attack(g, atk1, 6, 6, &g->rng, &r) == REALMRUN_E_INVALID);
            CHECK(r.outcome == REALMRUN_COMBAT_ATTACKER_WINS && r.rounds == 0 &&
                  r.attacker_survivors == 0 && r.defender_survivors == 0 &&
                  r.city_captured == 0);
            CHECK(realmrun_stack_at(&g->stacks, def1) != NULL);

            realmrun_game_refresh_side_fog(g, 1);
            realmrun_game_refresh_side_fog(g, 2);
            realmrun_fog_reveal(&g->fog, 2, 0, 9, 0);
            CHECK(realmrun_fog_visible(&g->fog, 2, 0, 9) == 1);
            CHECK(realmrun_fog_visible(&g->fog, 2, 4, 1) == 1);
            CHECK(realmrun_game_attack(g, atk2, 4, 1, &g->rng, &r) == REALMRUN_OK);
            if (r.outcome == REALMRUN_COMBAT_ATTACKER_WINS) {
                found = 1;
                CHECK(realmrun_stack_at(&g->stacks, fdef) == NULL);
                CHECK(realmrun_fog_visible(&g->fog, 2, 4, 1) == 0);
                CHECK(realmrun_fog_visible(&g->fog, 2, 0, 9) == 1);
            }
            realmrun_game_free(g);
            free(g);
        }
        CHECK(found);
        realmrun_scenario_close(scn);
    }
    cleanup_fixture(dir);
}

static void test_attack_naval_city_capture(void)
{
    char dir[1024];
    const city_spec cs[] = {
        {"Home", 0, 0, 100, 1},
        {"Tgt", 3, 2, 0, 2},
    };
    const int active[] = {1, 2};

    realmrun_scenario *scn = open_fixture(dir, 6, 6, 8, cs, 2, active, 2);
    if (scn) {
        uint8_t trn[REALMRUN_TERRAIN_SIZE] = {0};
        trn[0] = 2u;
        memcpy(trn + 6u, "pln", 4u);
        memcpy(trn + 15u, "wtr", 4u); /* The water tag blocks land movement. */
        memcpy(trn + 434u, "nvl", 4u);
        memcpy(trn + 443u, "fly", 4u);

        for (int embarked = 0; embarked <= 1; embarked++) {
            int found = 0;
            for (uint64_t seed = 0; seed < 32 && !found; seed++) {
                realmrun_game *g = calloc(1, sizeof(*g));
                realmrun_game_config cfg = cfg_seed(seed);
                CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);
                memcpy(g->terrain_blob, trn, sizeof(trn));
                g->terrain_len = sizeof(trn);

                const realmrun_map *orig_map = g->map;
                realmrun_map patched_map = *orig_map;
                uint8_t cells[8u * 6u * REALMRUN_MAP_CELL];
                CHECK(patched_map.cell_bytes <= sizeof(cells));
                memcpy(cells, orig_map->cells, patched_map.cell_bytes);
                for (unsigned y = 0; y < 6u; y++) {
                    for (unsigned x = 0; x < 6u; x++)
                        cells[(y * patched_map.row_stride + x) * REALMRUN_MAP_CELL] =
                            x < 3u ? 1u : 0u;
                }
                patched_map.cells = cells;
                g->map = &patched_map;

                int ship;
                if (embarked) {
                    ship = spawn_stack(g, 1, 2, 2, 4);
                    realmrun_stack_at(&g->stacks, ship)->move_type = REALMRUN_MOVE_NAVAL;
                } else {
                    ship = realmrun_stack_spawn(&g->stacks, 1, 2, 2, REALMRUN_MOVE_NAVAL);
                    realmrun_stack *s = realmrun_stack_at(&g->stacks, ship);
                    CHECK(s != NULL);
                    const realmrun_unit unit = {.move_points = 4u, .move_max = 4u};
                    for (int i = 0; i < 4; i++)
                        CHECK(realmrun_stack_add_unit_typed(s, unit, REALMRUN_MOVE_NAVAL, 0) ==
                              REALMRUN_OK);
                }
                int def = spawn_stack(g, 2, 3, 2, 1);
                int tci = city_index_at(g, 3, 2);

                realmrun_game_attack_result r = {0};
                realmrun_game_refresh_side_fog(g, 1);
                CHECK(realmrun_game_attack(g, ship, 3, 2, &g->rng, &r) == REALMRUN_OK);
                if (r.outcome == REALMRUN_COMBAT_ATTACKER_WINS) {
                    found = 1;
                    CHECK(realmrun_stack_at(&g->stacks, def) == NULL);
                    const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, ship);
                    if (embarked) {
                        CHECK(r.city_captured == 1);
                        CHECK(tci >= 0 && g->cities.cities[tci].side == 1);
                        CHECK(s && s->move_type == REALMRUN_MOVE_LAND && s->x == 3u && s->y == 2u);
                    } else {
                        CHECK(r.city_captured == 0);
                        CHECK(tci >= 0 && g->cities.cities[tci].side == 2);
                        CHECK(s && s->move_type == REALMRUN_MOVE_NAVAL && s->x == 2u && s->y == 2u);
                    }
                }
                g->map = orig_map;
                realmrun_game_free(g);
                free(g);
            }
            CHECK(found);
        }
        realmrun_scenario_close(scn);
    }
    cleanup_fixture(dir);
}

static void test_siege_naval_retreat_merges_with_adjacent_fleet(void)
{
    char dir[1024];
    const city_spec cs[] = {{"Port", 3, 2, 0, 2}};
    const int active[] = {1, 2};
    realmrun_scenario *scn = open_fixture(dir, 6, 6, 8, cs, 1, active, 2);
    int found = 0;
    if (scn) {
        uint8_t trn[REALMRUN_TERRAIN_SIZE] = {0};
        trn[0] = 2u;
        memcpy(trn + 6u, "pln", sizeof("pln"));
        memcpy(trn + 15u, "wtr", sizeof("wtr"));
        memcpy(trn + 434u, "nvl", sizeof("nvl"));
        memcpy(trn + 443u, "fly", sizeof("fly"));

        for (uint64_t seed = 0; seed <= 64u && !found; seed++) {
            realmrun_game *g = calloc(1, sizeof(*g));
            realmrun_game_config cfg = cfg_seed(seed);
            cfg.terrain_blob = trn;
            cfg.terrain_len = sizeof(trn);
            CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);

            const realmrun_map *orig_map = g->map;
            realmrun_map patched_map = *orig_map;
            uint8_t cells[8u * 6u * REALMRUN_MAP_CELL];
            CHECK(patched_map.cell_bytes <= sizeof(cells));
            memcpy(cells, orig_map->cells, patched_map.cell_bytes);
            for (unsigned y = 0; y < 6u; y++) {
                for (unsigned x = 0; x < 6u; x++)
                    cells[(y * patched_map.row_stride + x) * REALMRUN_MAP_CELL] = 0u;
            }
            cells[(patched_map.row_stride + 2u) * REALMRUN_MAP_CELL] = 1u;
            cells[(2u * patched_map.row_stride + 2u) * REALMRUN_MAP_CELL] = 1u;
            cells[(2u * patched_map.row_stride + 3u) * REALMRUN_MAP_CELL] = 1u;
            patched_map.cells = cells;
            g->map = &patched_map;

            const realmrun_unit ship = {.move_points = 10u, .move_max = 10u};
            int atk = realmrun_stack_spawn(&g->stacks, 1, 2, 2, REALMRUN_MOVE_NAVAL);
            int blocker_idx = realmrun_stack_spawn(&g->stacks, 1, 2, 2, REALMRUN_MOVE_NAVAL);
            int buddy_idx = realmrun_stack_spawn(&g->stacks, 1, 2, 1, REALMRUN_MOVE_NAVAL);
            realmrun_stack *attacker = realmrun_stack_at(&g->stacks, atk);
            realmrun_stack *blocker = realmrun_stack_at(&g->stacks, blocker_idx);
            realmrun_stack *buddy = realmrun_stack_at(&g->stacks, buddy_idx);
            CHECK(attacker && blocker && buddy);
            for (int i = 0; i < 3; i++)
                CHECK(realmrun_stack_add_unit_typed(attacker, ship, REALMRUN_MOVE_NAVAL, 0) ==
                      REALMRUN_OK);
            for (int i = 0; i < 8; i++)
                CHECK(realmrun_stack_add_unit_typed(blocker, ship, REALMRUN_MOVE_NAVAL, 0) ==
                      REALMRUN_OK);
            for (int i = 0; i < 2; i++)
                CHECK(realmrun_stack_add_unit_typed(buddy, ship, REALMRUN_MOVE_NAVAL, 0) ==
                      REALMRUN_OK);

            spawn_stack(g, 2, 3, 2, 1);
            spawn_stack(g, 2, 4, 2, 1);
            int hidden = spawn_stack(g, 2, 3, 3, 1);
            realmrun_stack_at(&g->stacks, hidden)->ench_mask |= REALMRUN_ENCH_INVISIBLE;
            realmrun_game_refresh_side_fog(g, 1);

            realmrun_game_attack_result r = {0};
            CHECK(realmrun_game_attack_siege(g, atk, 3, 2, &g->rng, &r) == REALMRUN_OK);
            if (r.outcome == REALMRUN_COMBAT_ATTACKER_WINS) {
                CHECK(r.city_captured == 0);
                CHECK(r.attacker_survivors > 0);
                CHECK(realmrun_stack_at(&g->stacks, atk) == NULL);
                CHECK(buddy->count == 2 + r.attacker_survivors);
                CHECK(buddy->move_type == REALMRUN_MOVE_NAVAL);
                found = 1;
            }
            g->map = orig_map;
            realmrun_game_free(g);
            free(g);
        }
        realmrun_scenario_close(scn);
    }
    cleanup_fixture(dir);
    CHECK(found);
}

static void test_attack_evacuates_surviving_flyer(void)
{
    char dir[1024];
    const city_spec cities[] = {{"Home", 0, 0, 0, 1}, {"Enemy", 4, 4, 0, 2}};
    const int active[] = {1, 2};
    realmrun_scenario *scn = open_fixture(dir, 6, 6, 8, cities, 2, active, 2);
    if (!scn) return;

    uint8_t terrain[REALMRUN_TERRAIN_SIZE] = {0};
    terrain[0] = 1;
    memcpy(terrain + 6, "pln", sizeof("pln"));
    const realmrun_map *map = realmrun_scenario_map(scn);
    realmrun_move_cost_table costs;
    CHECK(realmrun_move_cost_table_from_terrain(&costs, terrain, sizeof(terrain)));
    CHECK(realmrun_move_tile_cost_slot0(&costs, REALMRUN_MOVE_LAND, map, 2, 2) !=
          REALMRUN_COST_IMPASSABLE);
    CHECK(realmrun_move_tile_cost_slot0(&costs, REALMRUN_MOVE_FLYING, map, 2, 2) ==
          REALMRUN_COST_IMPASSABLE);

    int found = 0;
    for (uint64_t seed = 0; seed < 32 && !found; seed++) {
        realmrun_game_config cfg = cfg_seed(seed);
        cfg.terrain_blob = terrain;
        cfg.terrain_len = sizeof(terrain);
        realmrun_game *g = calloc(1, sizeof(*g));
        CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);
        int atk = spawn_stack(g, 1, 2, 2, 1);
        realmrun_stack *s = realmrun_stack_at(&g->stacks, atk);
        const realmrun_unit flyer = {.move_points = 2, .move_max = 2};
        CHECK(realmrun_stack_add_unit_typed(s, flyer, REALMRUN_MOVE_FLYING, 0) == REALMRUN_OK);
        CHECK(s->move_type == REALMRUN_MOVE_LAND);
        spawn_stack(g, 2, 3, 2, 1);
        realmrun_game_refresh_side_fog(g, 1);

        realmrun_game_attack_result result = {0};
        CHECK(realmrun_game_attack(g, atk, 3, 2, &g->rng, &result) == REALMRUN_OK);
        s = realmrun_stack_at(&g->stacks, atk);
        if (s && s->count == 1 && s->unit_move_types[0] == REALMRUN_MOVE_FLYING) {
            found = 1;
            CHECK(result.attacker_survivors == 1);
            CHECK(s->move_type == REALMRUN_MOVE_FLYING && s->x == 1 && s->y == 1);
            size_t size = realmrun_game_save_size(g), len = 0;
            uint8_t *blob = malloc(size);
            CHECK(blob != NULL);
            CHECK(realmrun_game_save(g, blob, size, &len) == REALMRUN_OK);
            CHECK(realmrun_game_load(g, blob, len, map, &cfg) == REALMRUN_OK);
            free(blob);
        }
        realmrun_game_free(g);
        free(g);
    }
    CHECK(found);
    realmrun_scenario_close(scn);
    cleanup_fixture(dir);
}

static void test_siege_counts_evacuated_attackers(void)
{
    char dir[1024];
    const city_spec cities[] = {{"Enemy", 3, 2, 0, 2}};
    const int active[] = {1, 2};
    realmrun_scenario *scn = open_fixture(dir, 6, 6, 8, cities, 1, active, 2);
    if (!scn) return;

    uint8_t terrain[REALMRUN_TERRAIN_SIZE] = {0};
    terrain[0] = 2u;
    memcpy(terrain + 6u, "pln", sizeof("pln"));
    memcpy(terrain + 15u, "wtr", sizeof("wtr"));
    memcpy(terrain + 443u, "fly", sizeof("fly"));
    const realmrun_map *map = realmrun_scenario_map(scn);
    realmrun_map siege_map = *map;
    uint8_t cells[8u * 6u * REALMRUN_MAP_CELL];
    CHECK(siege_map.cell_bytes <= sizeof(cells));
    memcpy(cells, map->cells, siege_map.cell_bytes);
    for (unsigned y = 1; y <= 3; y++)
        for (unsigned x = 1; x <= 3; x++)
            cells[(y * siege_map.row_stride + x) * REALMRUN_MAP_CELL] = 1u;
    cells[(2u * siege_map.row_stride + 1u) * REALMRUN_MAP_CELL] = 0u;
    siege_map.cells = cells;

    int found = 0;
    for (uint64_t seed = 0; seed < 32 && !found; seed++) {
        realmrun_game_config cfg = cfg_seed(seed);
        cfg.terrain_blob = terrain;
        cfg.terrain_len = sizeof(terrain);
        realmrun_game *g = calloc(1, sizeof(*g));
        CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);
        g->map = &siege_map;

        int atk = spawn_stack(g, 1, 2, 2, 2);
        realmrun_stack *s = realmrun_stack_at(&g->stacks, atk);
        const realmrun_unit flyer = {.move_points = 4u, .move_max = 4u};
        for (int i = 0; i < 2; i++)
            CHECK(realmrun_stack_add_unit_typed(s, flyer, REALMRUN_MOVE_FLYING, 0) ==
                  REALMRUN_OK);
        /* Start with the mixed stack flagged as flying over water. Battle 1
         * recomputes it as land while both unit types survive. The only
         * adjacent land tile holds the friendly stack, so the ground troops
         * merge there and the flyers stay within reach of both defenders. */
        s->move_type = REALMRUN_MOVE_FLYING;
        int buddy_idx = spawn_stack(g, 1, 1, 2, 1);
        int first_def = spawn_stack(g, 2, 3, 2, 1);
        int second_def = spawn_stack(g, 2, 3, 3, 1);
        realmrun_game_refresh_side_fog(g, 1);

        realmrun_game_attack_result r = {0};
        CHECK(realmrun_game_attack_siege(g, atk, 3, 2, &g->rng, &r) == REALMRUN_OK);
        s = realmrun_stack_at(&g->stacks, atk);
        const realmrun_stack *buddy = realmrun_stack_at_const(&g->stacks, buddy_idx);
        CHECK(buddy != NULL);
        if (buddy && buddy->count > 1 && s && r.city_captured) {
            const int evacuated = buddy->count - 1;
            const int post_battle2_live = s->count;
            CHECK(r.outcome == REALMRUN_COMBAT_ATTACKER_WINS);
            CHECK(realmrun_stack_at(&g->stacks, first_def) == NULL);
            CHECK(realmrun_stack_at(&g->stacks, second_def) == NULL);
            CHECK(s->x == 3u && s->y == 3u);
            CHECK(post_battle2_live > 0 && s->move_type == REALMRUN_MOVE_FLYING);
            for (int i = 1; i < buddy->count; i++)
                CHECK(buddy->unit_move_types[i] == REALMRUN_MOVE_LAND);
            CHECK(r.attacker_survivors == evacuated + post_battle2_live);
            found = 1;
        }
        g->map = map;
        realmrun_game_free(g);
        free(g);
    }
    CHECK(found);
    realmrun_scenario_close(scn);
    cleanup_fixture(dir);
}

int main(void)
{
    test_validation();
    test_deterministic();
    test_win_capture();
    test_win_city_still_defended();
    test_loss();
    test_open_field();
    test_sort_w3dlr_hero_last();
    test_siege_multi_stack_city(0, 0, 4);
    test_siege_multi_stack_city(1, 0, 4);
    test_siege_multi_stack_city(0, 0, 2);
    test_siege_multi_stack_city(0, 1, 1);
    test_siege_multi_stack_city(0, 1, 2);
    test_siege_skips_unrelated_hostile_city();
    test_siege_picks_reachable_defender();
    test_siege_reposition_reveals_fog();
    test_siege_skips_allied_defender();
    test_siege_skips_invisible_defender();
    test_siege_skips_unrevealed_fog();
    test_siege_visible_stack_sharing_tile_with_invisible();
    test_siege_rollback_no_temp_fog_reveal();
    test_attack_stranded_relocation_survivor_count();
    test_attack_evacuates_surviving_flyer();
    test_attack_fog_and_siege_opening_visibility();
    test_attack_naval_city_capture();
    test_siege_naval_retreat_merges_with_adjacent_fleet();
    test_siege_counts_evacuated_attackers();
    TEST_EXIT();
}
