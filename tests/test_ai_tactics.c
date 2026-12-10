/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "ai.h"
#include "diplomacy.h"
#include "game.h"
#include "map_render.h"
#include "movement.h"
#include "records.h"
#include "rng.h"
#include "ruin_search.h"
#include "scenario.h"

#define CHECK(cond)                                                        \
    do {                                                                   \
        if (!(cond)) {                                                     \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            exit(1);                                                       \
        }                                                                  \
    } while (0)

static realmrun_map *make_test_map(unsigned w, unsigned h, uint8_t cell0, uint8_t cell1)
{
    realmrun_map *m = calloc(1, sizeof(*m));
    CHECK(m != NULL);
    unsigned rs = 1u;
    unsigned lg = 0u;
    while (rs < w) { rs <<= 1u; lg++; }
    m->width = (uint16_t)w;
    m->height = (uint16_t)h;
    m->row_stride = (uint16_t)rs;
    m->log2_stride = (uint16_t)lg;
    m->padded_tiles = (uint16_t)(rs * h);
    m->cell_bytes = (size_t)m->padded_tiles * REALMRUN_MAP_CELL;
    uint8_t *raw = calloc((size_t)m->padded_tiles, REALMRUN_MAP_CELL);
    CHECK(raw != NULL);
    for (unsigned y = 0; y < h; y++) {
        for (unsigned x = 0; x < w; x++) {
            uint8_t *c = raw + ((size_t)y * rs + x) * REALMRUN_MAP_CELL;
            c[0] = cell0;
            c[REALMRUN_CELL_CLASS] = cell1;
        }
    }
    m->cells = raw;
    return m;
}

static void free_test_map(realmrun_map *m)
{
    if (!m) return;
    free((void *)m->cells);
    free(m);
}

static realmrun_arm make_arm(const char *id, uint8_t str, uint8_t mv,
                             uint8_t hits, uint8_t turns, uint16_t cost)
{
    realmrun_arm a;
    memset(&a, 0, sizeof(a));
    snprintf(a.id, sizeof(a.id), "%s", id);
    snprintf(a.name, sizeof(a.name), "%s", id);
    a.stats[REALMRUN_ARM_STAT_STRENGTH] = str;
    a.stats[REALMRUN_ARM_STAT_MOVE] = mv;
    a.stats[REALMRUN_ARM_STAT_HITS] = hits;
    a.stats[REALMRUN_ARM_STAT_BUILD] = turns;
    a.raw[REALMRUN_ARM_OFF_COST + 0] = (uint8_t)(cost & 0xFFu);
    a.raw[REALMRUN_ARM_OFF_COST + 1] = (uint8_t)((cost >> 8) & 0xFFu);
    return a;
}

static realmrun_unit make_unit(uint16_t mv, uint8_t kind)
{
    realmrun_unit u;
    memset(&u, 0, sizeof(u));
    u.move_max = mv;
    u.move_points = mv;
    u.kind = kind;
    return u;
}

static int add_stack(realmrun_stack_pool *pool, int side, unsigned x, unsigned y,
                     realmrun_unit u, int count)
{
    int idx = realmrun_stack_spawn(pool, side, x, y, REALMRUN_MOVE_LAND);
    CHECK(idx >= 0);
    for (int i = 0; i < count; i++)
        CHECK(realmrun_stack_add_unit(&pool->stacks[idx], u) == REALMRUN_OK);
    return idx;
}

static realmrun_ai_config make_cfg(int difficulty, const realmrun_move_cost_table *costs,
                                   int use_slot0)
{
    realmrun_ai_config c;
    memset(&c, 0, sizeof(c));
    c.difficulty = difficulty;
    c.costs = costs;
    c.use_slot0 = use_slot0;
    return c;
}

static void init_game_base(realmrun_game *g, const realmrun_map *m)
{
    memset(g, 0, sizeof(*g));
    g->map = m;
    g->turn = 1;
    g->current = 1;
    g->side_count = 3;
    for (int i = 0; i < REALMRUN_CITY_POOL; i++) {
        g->cities.cities[i].level = 1;
        g->cities.cities[i].income = 20;
        g->cities.cities[i].selected = -1;
        g->cities.cities[i].vector_to = -1;
    }
    realmrun_stack_pool_init(&g->stacks);
    for (int s = 1; s < 3; s++) {
        g->sides[s].active = 1;
        g->sides[s].treasury = 500;
    }
    realmrun_rng_seed(&g->rng, 12345u);
    CHECK(realmrun_fog_init(&g->fog, g->side_count, m->width, m->height) == REALMRUN_OK);
}

static realmrun_move_cost_table make_slot0_costs(void)
{
    realmrun_move_cost_table c;
    for (int mt = 0; mt < REALMRUN_MOVE_TYPE_COUNT; mt++) {
        for (int s = 0; s < 256; s++)
            c.enter[mt][s] = REALMRUN_COST_IMPASSABLE;
        c.enter[mt][0] = 2u; /* only terrain slot 0 is passable */
    }
    c.road_cost[REALMRUN_MOVE_LAND] = 1u;
    c.road_cost[REALMRUN_MOVE_NAVAL] = 1u;
    c.road_cost[REALMRUN_MOVE_FLYING] = 0u;
    return c;
}

static void test_slot0_ai_pathing(void)
{
    /* MAP cell[0]=0 (slot 0 passable), cell[1]=20 (IMPASSABLE in slot0 table). */
    realmrun_map *m = make_test_map(32, 32, 0u, 20u);
    realmrun_move_cost_table costs = make_slot0_costs();

    realmrun_game g;
    init_game_base(&g, m);
    g.cities.count = 1;
    g.cities.cities[0].x = 6;
    g.cities.cities[0].y = 4;
    g.cities.cities[0].side = REALMRUN_SIDE_NEUTRAL;

    realmrun_unit u = make_unit(16u, 0u);
    (void)add_stack(&g.stacks, 1, 2, 4, u, 1);

    /* Without use_slot0, AI reads cell[1]==20 (impassable) and stalls. */
    realmrun_ai_config cfg0 = make_cfg(REALMRUN_AI_LEVEL_LORD, &costs, 0);
    realmrun_ai_report rep0;
    CHECK(realmrun_ai_take_turn(&g, 1, &cfg0, &g.rng, &rep0) == REALMRUN_OK);
    CHECK(rep0.stacks_moved == 0);
    CHECK(rep0.cities_captured == 0);

    /* With use_slot0=1, AI reads cell[0]&0x1F==0 and captures the city! */
    realmrun_ai_config cfg1 = make_cfg(REALMRUN_AI_LEVEL_LORD, &costs, 1);
    realmrun_ai_report rep1;
    CHECK(realmrun_ai_take_turn(&g, 1, &cfg1, &g.rng, &rep1) == REALMRUN_OK);
    CHECK(rep1.stacks_moved == 1);
    CHECK(rep1.cities_captured == 1);
    CHECK(g.cities.cities[0].side == 1);

    realmrun_fog_free(&g.fog);
    free_test_map(m);
}

static void test_tactical_blocker_and_neutral_cap(void)
{
    realmrun_map *m = make_test_map(32, 32, 0u, 0u);
    /* Build an impassable canyon north & south of y=2 between x=3..5 so the stack
     * at (2,2) must fight through the enemy blocker at (4,2) to reach (6,2). */
    for (unsigned bx = 3; bx <= 5; bx++) {
        uint8_t *cn = (uint8_t *)m->cells + ((size_t)1 * m->row_stride + bx) * REALMRUN_MAP_CELL;
        uint8_t *cs = (uint8_t *)m->cells + ((size_t)3 * m->row_stride + bx) * REALMRUN_MAP_CELL;
        cn[0] = 1u; cn[REALMRUN_CELL_CLASS] = 1u;
        cs[0] = 1u; cs[REALMRUN_CELL_CLASS] = 1u;
    }
    realmrun_move_cost_table costs = make_slot0_costs();
    realmrun_arm arms[2] = {
        make_arm("GOBLIN", 2, 12, 1, 1, 30),
        make_arm("DRAGON", 9, 20, 4, 2, 200),
    };

    realmrun_game g;
    init_game_base(&g, m);
    g.arms = arms;
    g.arm_count = 2;

    /* Side 1 production city + 3 neutral targets */
    g.cities.count = 4;
    g.cities.cities[0].x = 2; g.cities.cities[0].y = 2; g.cities.cities[0].side = 1;
    g.cities.cities[0].prod_count = 2;
    snprintf(g.cities.cities[0].prod[0], 16, "GOBLIN");
    snprintf(g.cities.cities[0].prod[1], 16, "DRAGON");
    g.cities.cities[0].selected = -1;

    g.cities.cities[1].x = 6;  g.cities.cities[1].y = 2; g.cities.cities[1].side = REALMRUN_SIDE_NEUTRAL;
    g.cities.cities[2].x = 12; g.cities.cities[2].y = 2; g.cities.cities[2].side = REALMRUN_SIDE_NEUTRAL;
    g.cities.cities[3].x = 2;  g.cities.cities[3].y = 8; g.cities.cities[3].side = REALMRUN_SIDE_NEUTRAL;

    /* Strong AI stack at (2,2), weak corridor blocker at (4,2) before neutral (6,2),
     * plus 2 more stacks capturing the other 2 neutrals simultaneously under Lord! */
    realmrun_unit strong = make_unit(24u, 1u);
    realmrun_unit weak   = make_unit(10u, 0u);
    (void)add_stack(&g.stacks, 1, 2, 2, strong, 3);
    (void)add_stack(&g.stacks, 2, 4, 2, weak, 1);
    (void)add_stack(&g.stacks, 1, 9, 2, strong, 1);
    (void)add_stack(&g.stacks, 1, 2, 6, strong, 1);

    realmrun_ai_config cfg = make_cfg(REALMRUN_AI_LEVEL_LORD, &costs, 1);
    realmrun_ai_report rep;
    realmrun_game_refresh_side_fog(&g, 1);
    CHECK(realmrun_ai_take_turn(&g, 1, &cfg, &g.rng, &rep) == REALMRUN_OK);
    /* Tactical AI picks higher value/turn DRAGON slot */
    CHECK(g.cities.cities[0].selected == 1);
    /* Fights the corridor blocker AND expands across multiple neutrals on Lord */
    CHECK(rep.attacks >= 1);
    CHECK(rep.cities_captured >= 2);
    CHECK(realmrun_game_side_city_count(&g, 1) >= 3);

    realmrun_fog_free(&g.fog);
    free_test_map(m);
}

static void test_tactical_merge_and_threatened_garrison(void)
{
    realmrun_map *m = make_test_map(32, 32, 0u, 0u);
    realmrun_move_cost_table costs = make_slot0_costs();
    realmrun_arm arms[1] = { make_arm("INF", 5, 14, 2, 1, 50) };

    realmrun_game g;
    init_game_base(&g, m);
    g.arms = arms;
    g.arm_count = 1;
    g.cities.count = 2;
    g.cities.cities[0].x = 2; g.cities.cities[0].y = 2; g.cities.cities[0].side = 1;
    g.cities.cities[1].x = 25; g.cities.cities[1].y = 25; g.cities.cities[1].side = REALMRUN_SIDE_NEUTRAL;

    /* Unthreatened pair at (12,12) and (13,12) -> must merge before march! */
    realmrun_unit u = make_unit(14u, 0u);
    (void)add_stack(&g.stacks, 1, 12, 12, u, 1);
    (void)add_stack(&g.stacks, 1, 13, 12, u, 1);

    realmrun_ai_config cfg = make_cfg(REALMRUN_AI_LEVEL_WARLORD, &costs, 1);
    CHECK(realmrun_ai_take_turn(&g, 1, &cfg, &g.rng, NULL) == REALMRUN_OK);

    /* Unthreatened pair merged into a 2-unit stack */
    int merged_ok = 0;
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        const realmrun_stack *st = realmrun_stack_at_const(&g.stacks, i);
        if (st && st->side == 1 && st->count == 2)
            merged_ok = 1;
    }
    CHECK(merged_ok == 1);

    /* Sole threatened garrison stays on threatened city even with nearby friendly peer */
    realmrun_game g2;
    init_game_base(&g2, m);
    g2.arms = arms;
    g2.arm_count = 1;
    g2.cities.count = 2;
    g2.cities.cities[0].x = 2;  g2.cities.cities[0].y = 2;  g2.cities.cities[0].side = 1;
    g2.cities.cities[1].x = 28; g2.cities.cities[1].y = 28; g2.cities.cities[1].side = REALMRUN_SIDE_NEUTRAL;
    int gidx = add_stack(&g2.stacks, 1, 2, 2, u, 1); /* sole garrison */
    (void)add_stack(&g2.stacks, 1, 4, 2, u, 1);      /* nearby peer */
    (void)add_stack(&g2.stacks, 2, 5, 5, u, 1);      /* hostile threat dist <= 6 */
    CHECK(realmrun_ai_take_turn(&g2, 1, &cfg, &g2.rng, NULL) == REALMRUN_OK);
    const realmrun_stack *gstay = realmrun_stack_at_const(&g2.stacks, gidx);
    CHECK(gstay != NULL);

    realmrun_fog_free(&g.fog);
    realmrun_fog_free(&g2.fog);
    free_test_map(m);
}

static void test_tactical_upgrade_and_vectoring(void)
{
    realmrun_map *m = make_test_map(40, 40, 0u, 0u);
    realmrun_move_cost_table costs = make_slot0_costs();
    realmrun_arm arms[1] = { make_arm("INF", 5, 14, 2, 1, 50) };

    realmrun_game g;
    init_game_base(&g, m);
    g.arms = arms;
    g.arm_count = 1;
    g.sides[1].treasury = 800;

    g.cities.count = 4;
    for (int i = 0; i < 4; i++) {
        g.cities.cities[i].level = 1;
        g.cities.cities[i].vector_to = -1;
    }
    /* Cities 0..2 owned by side 1: city 0 rear (2,2), city 1 mid (12,2), city 2 frontline (28,2) */
    g.cities.cities[0].x = 2;  g.cities.cities[0].y = 2;  g.cities.cities[0].side = 1;
    g.cities.cities[1].x = 12; g.cities.cities[1].y = 2;  g.cities.cities[1].side = 1;
    g.cities.cities[2].x = 28; g.cities.cities[2].y = 2;  g.cities.cities[2].side = 1;
    /* Hostile city 3 at (32,2) */
    g.cities.cities[3].x = 32; g.cities.cities[3].y = 2;  g.cities.cities[3].side = 2;

    realmrun_ai_config cfg = make_cfg(REALMRUN_AI_LEVEL_LORD, &costs, 1);
    CHECK(realmrun_ai_take_turn(&g, 1, &cfg, &g.rng, NULL) == REALMRUN_OK);

    CHECK(g.cities.cities[0].level == 2); /* upgraded */
    CHECK(g.sides[1].treasury < 800);
    CHECK(g.cities.cities[0].vector_to == 2); /* vectored rear city -> frontline city 2 */
    CHECK(g.cities.cities[2].vector_to == -1);

    realmrun_fog_free(&g.fog);
    free_test_map(m);
}

static void put_u16le_buf(uint8_t *buf, size_t off, uint16_t v)
{
    buf[off + 0] = (uint8_t)(v & 0xFFu);
    buf[off + 1] = (uint8_t)(v >> 8u);
}

static void test_tactical_skips_razed_city(void)
{
    realmrun_map *m = make_test_map(16, 16, 0u, 0u);
    realmrun_move_cost_table costs = make_slot0_costs();
    realmrun_arm arms[1] = { make_arm("INF", 5, 12, 2, 1, 50) };

    realmrun_game g;
    init_game_base(&g, m);
    g.arms = arms;
    g.arm_count = 1;
    g.cities.count = 2;
    /* City 0 is closer (4,2) but RAZED; City 1 is intact neutral at (9,2). */
    g.cities.cities[0].x = 4; g.cities.cities[0].y = 2;
    g.cities.cities[0].side = REALMRUN_SIDE_NEUTRAL;
    g.cities.cities[0].razed = 1;
    g.cities.cities[1].x = 9; g.cities.cities[1].y = 2;
    g.cities.cities[1].side = REALMRUN_SIDE_NEUTRAL;

    int si = add_stack(&g.stacks, 1, 1, 2, make_unit(12, 0), 2);
    realmrun_ai_config cfg = make_cfg(REALMRUN_AI_LEVEL_WARLORD, &costs, 1);
    CHECK(realmrun_ai_take_turn(&g, 1, &cfg, &g.rng, NULL) == REALMRUN_OK);

    /* AI bypassed razed city 0 and headed past x=4 toward intact city 1. */
    CHECK(g.cities.cities[0].side == REALMRUN_SIDE_NEUTRAL);
    CHECK(g.stacks.stacks[si].x > 4u);

    realmrun_fog_free(&g.fog);
    free_test_map(m);
}

static void test_tactical_buys_stronger_slot(void)
{
    realmrun_map *m = make_test_map(20, 20, 0u, 0u);
    realmrun_move_cost_table costs = make_slot0_costs();
    realmrun_arm arms[3] = {
        make_arm("INF", 4, 12, 2, 1, 50),
        make_arm("DRAG", 8, 16, 3, 2, 250),
        make_arm("HYDRA", 9, 20, 4, 4, 1200)
    };

    realmrun_game g;
    init_game_base(&g, m);
    g.arms = arms;
    g.arm_count = 3;
    g.sides[1].treasury = 750;
    g.cities.count = 2;
    g.cities.cities[0].x = 2; g.cities.cities[0].y = 2; g.cities.cities[0].side = 1;
    g.cities.cities[0].level = 2;
    g.cities.cities[0].prod_count = 1;
    snprintf(g.cities.cities[0].prod[0], 16, "INF");
    g.cities.cities[0].selected = -1;
    g.cities.cities[0].vector_to = -1;
    g.cities.cities[1].x = 18; g.cities.cities[1].y = 18; g.cities.cities[1].side = 2;
    g.cities.cities[1].level = 2;

    realmrun_ai_config cfg = make_cfg(REALMRUN_AI_LEVEL_LORD, &costs, 1);
    CHECK(realmrun_ai_take_turn(&g, 1, &cfg, &g.rng, NULL) == REALMRUN_OK);

    CHECK(g.cities.cities[0].prod_count == 2);
    /* Must pick standard <=500g DRAG, never special 1200g HYDRA */
    CHECK(strcmp(g.cities.cities[0].prod[1], "DRAG") == 0);

    realmrun_fog_free(&g.fog);
    free_test_map(m);
}

static void test_tactical_merge_radius3_assault(void)
{
    realmrun_map *m = make_test_map(20, 20, 0u, 0u);
    realmrun_move_cost_table costs = make_slot0_costs();
    realmrun_arm arms[1] = { make_arm("INF", 5, 14, 2, 1, 50) };

    realmrun_game g;
    init_game_base(&g, m);
    g.arms = arms;
    g.arm_count = 1;
    g.cities.count = 2;
    g.cities.cities[0].x = 2;  g.cities.cities[0].y = 2; g.cities.cities[0].side = 1;
    g.cities.cities[0].level = 1;
    /* Defended enemy city within 8 tiles of friendly stacks 3 tiles apart, with
     * the defender stationed on the SE tile (11,6) of the 2x2 footprint! */
    g.cities.cities[1].x = 10; g.cities.cities[1].y = 5; g.cities.cities[1].side = 2;
    g.cities.cities[1].level = 2;
    (void)add_stack(&g.stacks, 2, 11, 6, make_unit(14, 0), 7);

    int sa = add_stack(&g.stacks, 1, 4, 5, make_unit(14, 0), 2);
    int sb = add_stack(&g.stacks, 1, 7, 5, make_unit(14, 0), 3); /* 3 tiles from sa */

    realmrun_ai_config cfg = make_cfg(REALMRUN_AI_LEVEL_LORD, &costs, 1);
    CHECK(realmrun_ai_take_turn(&g, 1, &cfg, &g.rng, NULL) == REALMRUN_OK);

    /* Stack sa (count 2) merged into sb (count 3) across distance 3 -> combined 5 units! */
    CHECK(!g.stacks.stacks[sa].used || g.stacks.stacks[sa].count == 0);
    CHECK(g.stacks.stacks[sb].used && g.stacks.stacks[sb].count == 5);

    realmrun_fog_free(&g.fog);
    free_test_map(m);
}

static void test_tactical_hero_searches_nearby_ruin(void)
{
    char tmpl[] = "/tmp/realmrun-airuin-XXXXXX";
    char *dir = mkdtemp(tmpl);
    CHECK(dir != NULL);

    uint8_t mapbuf[REALMRUN_MAP_HEADER + 16u * 16u * REALMRUN_MAP_CELL];
    memset(mapbuf, 0, sizeof(mapbuf));
    put_u16le_buf(mapbuf, 0, 16);
    put_u16le_buf(mapbuf, 2, 16);
    put_u16le_buf(mapbuf, 4, 16);
    put_u16le_buf(mapbuf, 6, 4);
    put_u16le_buf(mapbuf, 8, 256);
    put_u16le_buf(mapbuf, 10, REALMRUN_MAP_MINI_H);
    put_u16le_buf(mapbuf, 12, REALMRUN_MAP_MINI_W);

    char p1[1024], p2[1024];
    snprintf(p1, sizeof(p1), "%s/MAP.DAT", dir);
    FILE *f1 = fopen(p1, "wb"); CHECK(f1 != NULL);
    fwrite(mapbuf, 1, sizeof(mapbuf), f1); fclose(f1);

    uint8_t ruin[2 + REALMRUN_RUIN_STRIDE];
    memset(ruin, 0, sizeof(ruin));
    put_u16le_buf(ruin, 0, 1);
    put_u16le_buf(ruin, 2 + REALMRUN_RUIN_X, 5);
    put_u16le_buf(ruin, 2 + REALMRUN_RUIN_Y, 2);
    snprintf(p2, sizeof(p2), "%s/RUIN.DAT", dir);
    FILE *f2 = fopen(p2, "wb"); CHECK(f2 != NULL);
    fwrite(ruin, 1, sizeof(ruin), f2); fclose(f2);

    realmrun_scenario *scn = NULL;
    CHECK(realmrun_scenario_open(&scn, dir) == REALMRUN_OK);
    CHECK(scn != NULL);

    realmrun_map *m = make_test_map(16, 16, 0u, 0u);
    realmrun_move_cost_table costs = make_slot0_costs();
    realmrun_arm arms[1] = { make_arm("INF", 5, 16, 2, 1, 50) };
    realmrun_ruin_search_state rs;
    realmrun_ruin_search_init(&rs);

    realmrun_game g;
    init_game_base(&g, m);
    g.arms = arms;
    g.arm_count = 1;
    g.cities.count = 1;
    g.cities.cities[0].x = 14; g.cities.cities[0].y = 14; g.cities.cities[0].side = 2;

    realmrun_unit hero = make_unit(16, (uint8_t)REALMRUN_GAME_HERO_KIND_BASE);
    (void)add_stack(&g.stacks, 1, 2, 2, hero, 1);

    realmrun_ai_config cfg = make_cfg(REALMRUN_AI_LEVEL_WARLORD, &costs, 1);
    cfg.scn = scn;
    cfg.ruin_search = &rs;
    CHECK(realmrun_ai_take_turn(&g, 1, &cfg, &g.rng, NULL) == REALMRUN_OK);

    CHECK(realmrun_ruin_search_done(&rs, 0) == 1);

    realmrun_scenario_close(scn);
    unlink(p1); unlink(p2); rmdir(dir);
    realmrun_fog_free(&g.fog);
    free_test_map(m);
}

static void test_tactical_spell_fallback_when_top_untargetable(void)
{
    realmrun_map *m = make_test_map(12, 12, 0u, 0u);
    realmrun_move_cost_table costs = make_slot0_costs();
    realmrun_arm arm = make_arm("INF", 4, 12, 2, 1, 50);
    const realmrun_spl spells[] = {
        {
            .name = "Fortify",
            .mana_cost = 5,
            .effect_count = 1,
            .effects = {{.effect_code = REALMRUN_EFFECT_FORTIFY, .param1 = 2}},
        },
        {
            .name = "Siege",
            .mana_cost = 5,
            .effect_count = 1,
            .effects = {{.effect_code = REALMRUN_EFFECT_SIEGE, .param1 = 1}},
        },
    };

    realmrun_game g;
    init_game_base(&g, m);
    g.arms = &arm;
    g.arm_count = 1;
    g.spells = spells;
    g.spell_count = 2;
    g.sides[1].mana = 5;
    g.cities.count = 2;
    g.cities.cities[0].x = 2;
    g.cities.cities[0].y = 2;
    g.cities.cities[0].side = 1;
    g.cities.cities[1].x = 8;
    g.cities.cities[1].y = 8;
    g.cities.cities[1].side = 2;
    g.cities.cities[1].defence = 30;
    realmrun_fog_reveal(&g.fog, 1, 8, 8, 0);

    CHECK(realmrun_ai_pick_spell(NULL, spells, NULL, 2, 5, g.codepatch, NULL) == 0);
    realmrun_ai_config cfg = make_cfg(REALMRUN_AI_LEVEL_LORD, &costs, 1);
    CHECK(realmrun_ai_take_turn(&g, 1, &cfg, &g.rng, NULL) == REALMRUN_OK);
    CHECK(g.sides[1].mana == 0);
    CHECK(g.cities.cities[1].defence < 30);

    realmrun_fog_free(&g.fog);
    free_test_map(m);
}

static void test_tactical_spell_multislot_aims_later_hostile_slot(void)
{
    realmrun_map *m = make_test_map(12, 12, 0u, 0u);
    realmrun_move_cost_table costs = make_slot0_costs();
    realmrun_ai_config cfg = make_cfg(REALMRUN_AI_LEVEL_LORD, &costs, 1);
    realmrun_arm arm = make_arm("INF", 4, 12, 2, 1, 50);
    const realmrun_spl spell = {
        .name = "Lead Siege",
        .mana_cost = 5,
        .effect_count = 2,
        .effects = {
            {.effect_code = REALMRUN_EFFECT_LEADERSHIP, .param1 = 2},
            {.effect_code = REALMRUN_EFFECT_SIEGE, .param1 = 1},
        },
    };

    for (int city_side = 1; city_side <= 2; city_side++) {
        realmrun_game g;
        init_game_base(&g, m);
        realmrun_hero hero = {0};
        g.arms = &arm;
        g.arm_count = 1;
        g.heroes = &hero;
        g.hero_count = 1;
        g.spells = &spell;
        g.spell_count = 1;
        g.sides[1].mana = spell.mana_cost;
        int hero_stack = add_stack(&g.stacks, 1, 2, 2,
                                   make_unit(0, REALMRUN_GAME_HERO_KIND_BASE), 1);
        g.cities.count = 2;
        g.cities.cities[0].x = 2;
        g.cities.cities[0].y = 2;
        g.cities.cities[0].side = 1;
        g.cities.cities[1].x = 10;
        g.cities.cities[1].y = 10;
        g.cities.cities[1].side = city_side;
        g.cities.cities[1].defence = 30;
        realmrun_fog_reveal(&g.fog, 1, 10, 10, 0);

        CHECK(realmrun_ai_take_turn(&g, 1, &cfg, &g.rng, NULL) == REALMRUN_OK);
        if (city_side == 2) {
            CHECK(g.sides[1].mana == 0);
            CHECK(g.cities.cities[1].defence < 30);
        } else {
            CHECK(g.sides[1].mana == 0);
            CHECK((g.stacks.stacks[hero_stack].ench_mask & REALMRUN_ENCH_MORALE) != 0u);
            CHECK(g.cities.cities[1].defence == 30);

            g.sides[1].mana = spell.mana_cost;
            CHECK(realmrun_ai_take_turn(&g, 1, &cfg, &g.rng, NULL) == REALMRUN_OK);
            CHECK(g.sides[1].mana == spell.mana_cost);
        }
        realmrun_fog_free(&g.fog);
    }
    free_test_map(m);
}

static void test_tactical_spell_skips_active_enchantment(void)
{
    realmrun_map *m = make_test_map(8, 8, 0u, 0u);
    realmrun_move_cost_table costs = make_slot0_costs();
    realmrun_ai_config cfg = make_cfg(REALMRUN_AI_LEVEL_LORD, &costs, 1);
    realmrun_arm arm = make_arm("INF", 4, 12, 2, 1, 50);
    const realmrun_spl spells[] = {
        {.name = "Flight", .mana_cost = 5, .effect_count = 1,
         .effects = {{.effect_code = REALMRUN_EFFECT_GROUP_FLIGHT, .param1 = 1}}},
        {.name = "Curse", .mana_cost = 5, .effect_count = 1,
         .effects = {{.effect_code = REALMRUN_EFFECT_ENEMY_CURSE, .param1 = 1}}},
    };

    realmrun_game g;
    init_game_base(&g, m);
    g.arms = &arm;
    g.arm_count = 1;
    g.spells = spells;
    g.spell_count = sizeof(spells) / sizeof(spells[0]);
    g.sides[1].mana = 50;
    int friendly = add_stack(&g.stacks, 1, 1, 1, make_unit(0, 0), 1);
    int enemy = add_stack(&g.stacks, 2, 6, 6, make_unit(0, 0), 1);
    realmrun_fog_reveal(&g.fog, 1, 6, 6, 0);

    CHECK(realmrun_ai_take_turn(&g, 1, &cfg, &g.rng, NULL) == REALMRUN_OK);
    CHECK(g.sides[1].mana == 40);
    CHECK((g.stacks.stacks[friendly].ench_mask & REALMRUN_ENCH_FLY) != 0u);
    CHECK((g.stacks.stacks[enemy].ench_mask & REALMRUN_ENCH_CURSE) != 0u);

    realmrun_fog_free(&g.fog);
    free_test_map(m);
}

static void test_naval_enemy_port_skips_impassable_anchor(void)
{
    realmrun_map *m = make_test_map(8, 8, 1u, 0u);
    ((uint8_t *)m->cells)[(3u * m->row_stride + 4u) * REALMRUN_MAP_CELL] = 0u;
    realmrun_move_cost_table costs = make_slot0_costs();
    costs.enter[REALMRUN_MOVE_NAVAL][0] = REALMRUN_COST_IMPASSABLE;
    costs.enter[REALMRUN_MOVE_NAVAL][1] = 2u;
    realmrun_ai_config cfg = make_cfg(REALMRUN_AI_LEVEL_LORD, &costs, 1);
    realmrun_arm arm = make_arm("INF", 4, 12, 2, 1, 50);

    realmrun_game g;
    init_game_base(&g, m);
    g.arms = &arm;
    g.arm_count = 1;
    g.cities.count = 2;
    g.cities.cities[0].x = 2;
    g.cities.cities[0].y = 3;
    g.cities.cities[0].side = 2;
    g.cities.cities[1].x = 4;
    g.cities.cities[1].y = 3;
    g.cities.cities[1].side = 2;
    int fleet = add_stack(&g.stacks, 1, 3, 2, make_unit(2, 0), 1);
    g.stacks.stacks[fleet].move_type = REALMRUN_MOVE_NAVAL;

    realmrun_ai_report rep;
    realmrun_game_refresh_side_fog(&g, 1);
    CHECK(realmrun_ai_take_turn(&g, 1, &cfg, &g.rng, &rep) == REALMRUN_OK);
    CHECK(rep.cities_captured == 1);
    CHECK(g.cities.cities[0].side == 2 && g.cities.cities[1].side == 1);
    const realmrun_stack *s = realmrun_stack_at_const(&g.stacks, fleet);
    CHECK(s && s->x == 4 && s->y == 3 && s->move_type == REALMRUN_MOVE_LAND);

    realmrun_fog_free(&g.fog);
    free_test_map(m);
}

static void test_naval_enemy_port_checks_full_footprint(void)
{
    const unsigned cx = 4, cy = 3;
    realmrun_map *m = make_test_map(8, 8, 1u, 0u);
    for (unsigned y = cy; y <= cy + 1; y++)
        for (unsigned x = cx; x <= cx + 1; x++)
            ((uint8_t *)m->cells)[(y * m->row_stride + x) * REALMRUN_MAP_CELL] = 0u;
    realmrun_move_cost_table costs = make_slot0_costs();
    costs.enter[REALMRUN_MOVE_NAVAL][0] = REALMRUN_COST_IMPASSABLE;
    costs.enter[REALMRUN_MOVE_NAVAL][1] = 2u;
    realmrun_ai_config cfg = make_cfg(REALMRUN_AI_LEVEL_LORD, &costs, 1);
    realmrun_arm arm = make_arm("INF", 4, 12, 2, 1, 50);

    for (int defended = 1; defended >= 0; defended--) {
        realmrun_game g;
        init_game_base(&g, m);
        g.arms = &arm;
        g.arm_count = 1;
        g.cities.count = 1;
        g.cities.cities[0].x = cx;
        g.cities.cities[0].y = cy;
        g.cities.cities[0].side = 2;
        int fleet = add_stack(&g.stacks, 1, cx, cy - 1, make_unit(12, 0), 1);
        g.stacks.stacks[fleet].move_type = REALMRUN_MOVE_NAVAL;
        if (defended)
            (void)add_stack(&g.stacks, 2, cx + 1, cy, make_unit(12, 0), 4);

        realmrun_ai_report rep;
        realmrun_game_refresh_side_fog(&g, 1);
        CHECK(realmrun_ai_take_turn(&g, 1, &cfg, &g.rng, &rep) == REALMRUN_OK);
        const realmrun_stack *s = realmrun_stack_at_const(&g.stacks, fleet);
        CHECK(s != NULL);
        CHECK(rep.attacks == 0);
        if (defended) {
            CHECK(rep.blocked > 0);
            CHECK(rep.cities_captured == 0 && g.cities.cities[0].side == 2);
            CHECK(s->x == cx && s->y == cy - 1 && s->move_type == REALMRUN_MOVE_NAVAL);
        } else {
            CHECK(rep.cities_captured == 1 && g.cities.cities[0].side == 1);
            CHECK(rep.stacks_moved == 1);
            CHECK(s->x == cx && s->y == cy && s->move_type == REALMRUN_MOVE_LAND);
        }
        realmrun_fog_free(&g.fog);
    }

    /* Water covers only the anchor; the rest of the footprint is land. */
    ((uint8_t *)m->cells)[(cy * m->row_stride + cx) * REALMRUN_MAP_CELL] = 1u;
    realmrun_game g;
    init_game_base(&g, m);
    g.arms = &arm;
    g.arm_count = 1;
    g.cities.count = 1;
    g.cities.cities[0].x = cx;
    g.cities.cities[0].y = cy;
    g.cities.cities[0].side = 2;
    int fleet = add_stack(&g.stacks, 1, cx, 0, make_unit(12, 0), 1);
    g.stacks.stacks[fleet].move_type = REALMRUN_MOVE_NAVAL;

    realmrun_ai_report rep;
    realmrun_game_refresh_side_fog(&g, 1);
    CHECK(realmrun_ai_take_turn(&g, 1, &cfg, &g.rng, &rep) == REALMRUN_OK);
    const realmrun_stack *s = realmrun_stack_at_const(&g.stacks, fleet);
    CHECK(s && s->x == cx && s->y == 0 && s->move_type == REALMRUN_MOVE_NAVAL);
    CHECK(rep.stacks_moved == 0 && rep.cities_captured == 0);
    CHECK(g.cities.cities[0].side == 2);
    realmrun_fog_free(&g.fog);
    free_test_map(m);
}

static void test_tactical_dispel_movement_and_slot_fallback(void)
{
    realmrun_map *m = make_test_map(8, 8, 0u, 0u);
    realmrun_move_cost_table costs = make_slot0_costs();
    realmrun_ai_config cfg = make_cfg(REALMRUN_AI_LEVEL_LORD, &costs, 1);
    realmrun_arm arm = make_arm("INF", 4, 12, 2, 1, 50);
    realmrun_spl spell = {
        .name = "Dispel Flight",
        .mana_cost = 5,
        .effect_count = 1,
        .effects = {{.effect_code = REALMRUN_EFFECT_DISPEL, .param1 = 2}},
    };

    for (int boosted = 1; boosted >= 0; boosted--) {
        realmrun_game g;
        init_game_base(&g, m);
        g.arms = &arm;
        g.arm_count = 1;
        g.spells = &spell;
        g.spell_count = 1;
        g.sides[1].mana = spell.mana_cost;
        int friendly = add_stack(&g.stacks, 1, 1, 1, make_unit(0, 0), 1);
        realmrun_unit unit = make_unit(4, 0);
        uint16_t allowance = realmrun_game_unit_move_allowance(&g, 2, unit.move_max);
        unit.move_points = allowance + (boosted ? 3u : 0u);
        int enemy = add_stack(&g.stacks, 2, 6, 6, unit, 1);
        realmrun_fog_reveal(&g.fog, 1, 6, 6, 0);
        realmrun_stack *target = &g.stacks.stacks[enemy];
        CHECK(target->ench_mask == 0);

        if (!boosted) {
            spell.effect_count = 2;
            spell.effects[1] = (realmrun_effect_slot){
                .effect_code = REALMRUN_EFFECT_GROUP_FLIGHT, .param1 = 1,
            };
        }
        CHECK(realmrun_ai_take_turn(&g, 1, &cfg, &g.rng, NULL) == REALMRUN_OK);
        CHECK(g.sides[1].mana == 0);
        CHECK(target->units[0].move_points == allowance);
        if (!boosted)
            CHECK((g.stacks.stacks[friendly].ench_mask & REALMRUN_ENCH_FLY) != 0);
        realmrun_fog_free(&g.fog);
    }
    free_test_map(m);
}

static void test_naval_enemy_port_prefers_weaker_defender(void)
{
    const unsigned cx = 4, cy = 3;
    realmrun_map *m = make_test_map(8, 8, 1u, 0u);
    for (unsigned y = cy; y <= cy + 1; y++)
        for (unsigned x = cx; x <= cx + 1; x++)
            ((uint8_t *)m->cells)[(y * m->row_stride + x) * REALMRUN_MAP_CELL] = 0u;
    realmrun_move_cost_table costs = make_slot0_costs();
    costs.enter[REALMRUN_MOVE_NAVAL][0] = REALMRUN_COST_IMPASSABLE;
    costs.enter[REALMRUN_MOVE_NAVAL][1] = 2u;
    realmrun_ai_config cfg = make_cfg(REALMRUN_AI_LEVEL_LORD, &costs, 1);
    realmrun_arm arm = make_arm("INF", 4, 12, 2, 1, 50);

    for (int both_attackable = 0; both_attackable <= 1; both_attackable++) {
        int fleet_units = both_attackable ? 6 : 3;
        int strong_units = both_attackable ? 2 : 8;
        int weak_units = 1;
        realmrun_game g;
        init_game_base(&g, m);
        g.arms = &arm;
        g.arm_count = 1;
        g.cities.count = 1;
        g.cities.cities[0].x = cx;
        g.cities.cities[0].y = cy;
        g.cities.cities[0].side = 2;
        int fleet = add_stack(&g.stacks, 1, cx, cy - 1, make_unit(1, 0), fleet_units);
        g.stacks.stacks[fleet].move_type = REALMRUN_MOVE_NAVAL;
        int strong = add_stack(&g.stacks, 2, cx, cy, make_unit(12, 0), strong_units);
        int weak = add_stack(&g.stacks, 2, cx + 1, cy, make_unit(12, 0), weak_units);

        realmrun_ai_report rep;
        realmrun_game_refresh_side_fog(&g, 1);
        CHECK(realmrun_ai_take_turn(&g, 1, &cfg, &g.rng, &rep) == REALMRUN_OK);
        CHECK(rep.attacks == 1 && rep.cities_captured == 0);
        CHECK(realmrun_stack_at_const(&g.stacks, fleet) != NULL);
        CHECK(realmrun_stack_at_const(&g.stacks, strong) != NULL);
        CHECK(realmrun_stack_at_const(&g.stacks, weak) == NULL);

        realmrun_fog_free(&g.fog);
    }
    free_test_map(m);
}

int main(void)
{
    test_slot0_ai_pathing();
    test_tactical_blocker_and_neutral_cap();
    test_tactical_merge_and_threatened_garrison();
    test_tactical_upgrade_and_vectoring();
    test_tactical_skips_razed_city();
    test_tactical_buys_stronger_slot();
    test_tactical_merge_radius3_assault();
    test_tactical_hero_searches_nearby_ruin();
    test_tactical_spell_fallback_when_top_untargetable();
    test_tactical_spell_multislot_aims_later_hostile_slot();
    test_tactical_spell_skips_active_enchantment();
    test_naval_enemy_port_skips_impassable_anchor();
    test_naval_enemy_port_checks_full_footprint();
    test_naval_enemy_port_prefers_weaker_defender();
    test_tactical_dispel_movement_and_slot_fallback();
    printf("test_ai_tactics: all checks passed\n");
    return 0;
}
