/* SPDX-License-Identifier: GPL-3.0-or-later */
/* T-M4-05 runtime city + production tests. Fixtures are built at test time from
 * the S-M4-01d CITY production/economy recipe (defence@160, level@166, gold@167,
 * style@168, owner@169, up to four NUL-terminated army tags @170..205) — no game
 * bytes, names or numbers are copied. */
#include "test_util.h"

#include <stdint.h>
#include <string.h>

#include "../src/core/city.h"
#include "../src/core/game.h"
#include "../src/core/movement.h" /* REALMRUN_MOVE_LAND */
#include "../src/core/scenario.h"
#include "../src/core/stack.h"

static void put_u16le(uint8_t *buf, size_t off, uint16_t v)
{
    buf[off + 0] = (uint8_t)(v & 0xFF);
    buf[off + 1] = (uint8_t)(v >> 8);
}

/* Build one 208-byte CITY record with economy fields + packed production tags. */
static void build_record(uint8_t *r, const char *name, uint16_t x, uint16_t y,
                         int side, uint8_t level, uint8_t income, uint8_t defence,
                         uint8_t style, const char *const *tags, int ntags)
{
    memset(r, 0xAA, REALMRUN_CITY_STRIDE); /* uninitialised-tail simulation */
    /* name@0 */
    memset(r, 0, REALMRUN_SCN_NAME);
    if (name) { size_t n = strlen(name); memcpy(r, name, n); r[n] = 0; }
    put_u16le(r, REALMRUN_CITY_X, x);
    put_u16le(r, REALMRUN_CITY_Y, y);
    r[REALMRUN_CITY_OFF_DEFENCE] = defence;
    r[REALMRUN_CITY_OFF_LEVEL]   = level;
    r[REALMRUN_CITY_OFF_INCOME]  = income;
    r[REALMRUN_CITY_OFF_STYLE]   = style;
    r[REALMRUN_CITY_OFF_OWNER]   = (uint8_t)side;
    /* production tags @170.., NUL-terminated and packed; clear the window first */
    memset(r + REALMRUN_CITY_OFF_PROD, 0, REALMRUN_CITY_PROD_END - REALMRUN_CITY_OFF_PROD);
    size_t off = REALMRUN_CITY_OFF_PROD;
    for (int i = 0; i < ntags; i++) {
        size_t n = strlen(tags[i]);
        memcpy(r + off, tags[i], n);
        r[off + n] = 0;
        off += n + 1;
    }
}

static void test_record_parse(void)
{
    const char *tags[] = {"foot", "rider", "flyer"};
    uint8_t r[REALMRUN_CITY_STRIDE];
    build_record(r, "Keep", 3, 4, 2, 3, 25, 100, 1, tags, 3);

    realmrun_city c;
    CHECK(realmrun_city_from_record(r, "Keep", 3, 4, &c) == REALMRUN_OK);
    CHECK(strcmp(c.name, "Keep") == 0);
    CHECK(c.x == 3 && c.y == 4);
    CHECK(c.side == 2);
    CHECK(c.level == 3 && c.income == 25 && c.defence == 100 && c.style == 1);
    CHECK(c.prod_count == 3);
    CHECK(strcmp(c.prod[0], "foot") == 0);
    CHECK(strcmp(c.prod[1], "rider") == 0);
    CHECK(strcmp(c.prod[2], "flyer") == 0);
    CHECK(c.selected == -1 && c.turns_left == 0);

    /* Neutral city still carries production tags (S-M4-01d). */
    build_record(r, "Hamlet", 1, 1, REALMRUN_SIDE_NEUTRAL, 1, 10, 100, 0, tags, 2);
    CHECK(realmrun_city_from_record(r, "Hamlet", 1, 1, &c) == REALMRUN_OK);
    CHECK(c.side == REALMRUN_SIDE_NEUTRAL);
    CHECK(c.prod_count == 2);

    /* Zero production tags is valid. */
    build_record(r, "Bare", 0, 0, 1, 2, 20, 100, 2, NULL, 0);
    CHECK(realmrun_city_from_record(r, "Bare", 0, 0, &c) == REALMRUN_OK);
    CHECK(c.prod_count == 0);

    /* Real CITY.DAT 4 x 9-byte fixed-stride slots at 170, 179, 188, 197 with
     * uninitialised post-NUL tail bytes and an empty 4th slot with junk tail. */
    build_record(r, "Fixed", 2, 3, 1, 2, 20, 100, 0, NULL, 0);
    memset(r + REALMRUN_CITY_OFF_PROD, 0xCC,
           REALMRUN_CITY_PROD_END - REALMRUN_CITY_OFF_PROD);
    memcpy(r + 170, "pikeman", 8);   /* slot 0: NUL at 177, byte 178 = 0xCC */
    memcpy(r + 179, "archer", 7);    /* slot 1: NUL at 185, bytes 186..187 = 0xCC */
    memcpy(r + 188, "cavalry", 8);   /* slot 2: NUL at 195, byte 196 = 0xCC */
    r[197] = 0;                      /* slot 3: empty (first byte NUL), 198..205 = 0xCC */
    CHECK(realmrun_city_from_record(r, "Fixed", 2, 3, &c) == REALMRUN_OK);
    CHECK(c.prod_count == 3);
    CHECK(strcmp(c.prod[0], "pikeman") == 0);
    CHECK(strcmp(c.prod[1], "archer") == 0);
    CHECK(strcmp(c.prod[2], "cavalry") == 0);

    /* Stale bytes look like extra packed tags even with a zero-filled tail. */
    memcpy(r + 170, "harpy\0ut", 9);
    memcpy(r + 179, "spearmen", 9);
    memcpy(r + 188, "spiders\0 ", 9);
    memcpy(r + 197, "\0L\0\x01\0\0\0\0", 9);
    CHECK(realmrun_city_from_record(r, "Fixed", 2, 3, &c) == REALMRUN_OK);
    CHECK(c.prod_count == 3);
    CHECK(strcmp(c.prod[0], "harpy") == 0);
    CHECK(strcmp(c.prod[1], "spearmen") == 0);
    CHECK(strcmp(c.prod[2], "spiders") == 0);
    CHECK(c.prod[3][0] == '\0');

    memcpy(r + 188, "catapult", 9);
    memcpy(r + 197, "ogres\0\0\0", 9);
    CHECK(realmrun_city_from_record(r, "Fixed", 2, 3, &c) == REALMRUN_OK);
    CHECK(c.prod_count == 4);
    CHECK(strcmp(c.prod[0], "harpy") == 0);
    CHECK(strcmp(c.prod[1], "spearmen") == 0);
    CHECK(strcmp(c.prod[2], "catapult") == 0);
    CHECK(strcmp(c.prod[3], "ogres") == 0);

    /* Five apparent packed tags before the zero-filled empty slots. */
    memcpy(r + 170, "elf\0x\0yz", 9);
    memcpy(r + 179, "orc\0junk", 9);
    memset(r + 188, 0, REALMRUN_CITY_PROD_END - 188);
    CHECK(realmrun_city_from_record(r, "Fixed", 2, 3, &c) == REALMRUN_OK);
    CHECK(c.prod_count == 2);
    CHECK(strcmp(c.prod[0], "elf") == 0);
    CHECK(strcmp(c.prod[1], "orc") == 0);

    /* A full fixed record can also carry stale bytes in its final slot. */
    memcpy(r + 188, "catapult", 9);
    memcpy(r + 197, "ogres\0xy", 9);
    CHECK(realmrun_city_from_record(r, "Fixed", 2, 3, &c) == REALMRUN_OK);
    CHECK(c.prod_count == 4);
    CHECK(strcmp(c.prod[0], "elf") == 0);
    CHECK(strcmp(c.prod[1], "orc") == 0);
    CHECK(strcmp(c.prod[2], "catapult") == 0);
    CHECK(strcmp(c.prod[3], "ogres") == 0);
}

static void test_record_negatives(void)
{
    const char *tags[] = {"a", "b", "c", "d", "e"};
    uint8_t r[REALMRUN_CITY_STRIDE];
    realmrun_city c;

    /* style >= 4 -> invalid (no matching MISC city style). */
    build_record(r, "X", 0, 0, 1, 1, 10, 100, 4, tags, 1);
    CHECK(realmrun_city_from_record(r, "X", 0, 0, &c) == REALMRUN_E_INVALID);

    /* fifth production tag -> invalid. */
    build_record(r, "X", 0, 0, 1, 1, 10, 100, 0, tags, 5);
    CHECK(realmrun_city_from_record(r, "X", 0, 0, &c) == REALMRUN_E_INVALID);

    const char *long_tags[] = {"foot", "rider", "flyer", "mage", "extra"};
    build_record(r, "X", 0, 0, 1, 1, 10, 100, 0, long_tags, 5);
    CHECK(realmrun_city_from_record(r, "X", 0, 0, &c) == REALMRUN_E_INVALID);

    /* a tag with no NUL inside [170,206) -> invalid (fill the window, no NUL). */
    build_record(r, "X", 0, 0, 1, 1, 10, 100, 0, NULL, 0);
    memset(r + REALMRUN_CITY_OFF_PROD, 'z',
           REALMRUN_CITY_PROD_END - REALMRUN_CITY_OFF_PROD);
    CHECK(realmrun_city_from_record(r, "X", 0, 0, &c) == REALMRUN_E_INVALID);

    CHECK(realmrun_city_from_record(NULL, "X", 0, 0, &c) == REALMRUN_E_INVALID);
}

/* Build a count-prefixed CITY.DAT buffer and parse it into a placement table. */
static void test_table_build(void)
{
    const int N = 3;
    size_t len = 2 + (size_t)N * REALMRUN_CITY_STRIDE;
    uint8_t *buf = calloc(1, len);
    put_u16le(buf, 0, (uint16_t)N);
    const char *t0[] = {"foot"};
    const char *t1[] = {"rider", "flyer"};
    build_record(buf + 2 + 0 * REALMRUN_CITY_STRIDE, "A", 0, 0, 1, 1, 10, 100, 0, t0, 1);
    build_record(buf + 2 + 1 * REALMRUN_CITY_STRIDE, "B", 1, 1, 2, 2, 20, 100, 1, t1, 2);
    build_record(buf + 2 + 2 * REALMRUN_CITY_STRIDE, "C", 2, 2, REALMRUN_SIDE_NEUTRAL, 3, 30, 80, 2, t0, 1);

    realmrun_placement_table pt;
    CHECK(realmrun_city_table_parse(buf, len, NULL, &pt) == REALMRUN_OK);

    realmrun_city_table tbl;
    CHECK(realmrun_city_table_build(&tbl, &pt) == REALMRUN_OK);
    CHECK(tbl.count == N);
    CHECK(realmrun_city_at(&tbl, 0)->side == 1);
    CHECK(realmrun_city_at(&tbl, 1)->side == 2);
    CHECK(realmrun_city_at(&tbl, 2)->side == REALMRUN_SIDE_NEUTRAL);
    CHECK(realmrun_city_at(&tbl, 2)->defence == 80);
    CHECK(realmrun_city_at(&tbl, N) == NULL);

    CHECK(realmrun_city_table_build(&tbl, NULL) == REALMRUN_E_INVALID);
    CHECK(tbl.count == 0);
    free(buf);
}

static void test_capture_and_select(void)
{
    const char *tags[] = {"foot", "rider"};
    uint8_t r[REALMRUN_CITY_STRIDE];
    build_record(r, "Keep", 5, 5, 1, 2, 15, 100, 0, tags, 2);
    realmrun_city c;
    CHECK(realmrun_city_from_record(r, "Keep", 5, 5, &c) == REALMRUN_OK);

    /* select slot 1 with the neutral lookup (build_turns = 2). */
    CHECK(realmrun_city_select(&c, 1, NULL, NULL) == REALMRUN_OK);
    CHECK(c.selected == 1 && c.turns_left == (int)REALMRUN_PROD_TURNS);
    /* out-of-range slot refused; cancel with a negative slot. */
    CHECK(realmrun_city_select(&c, 2, NULL, NULL) == REALMRUN_E_INVALID);
    CHECK(realmrun_city_select(&c, -1, NULL, NULL) == REALMRUN_OK);
    CHECK(c.selected == -1 && c.turns_left == 0);

    /* capture transfers ownership and clears production. */
    CHECK(realmrun_city_select(&c, 0, NULL, NULL) == REALMRUN_OK);
    realmrun_city_capture(&c, 3);
    CHECK(c.side == 3 && c.selected == -1 && c.turns_left == 0);
}

static void test_tick_and_spawn(void)
{
    const char *tags[] = {"foot", "rider"};
    uint8_t r[REALMRUN_CITY_STRIDE];
    build_record(r, "Keep", 6, 7, 1, 2, 15, 100, 0, tags, 2);
    realmrun_city c;
    CHECK(realmrun_city_from_record(r, "Keep", 6, 7, &c) == REALMRUN_OK);

    realmrun_stack_pool pool;
    realmrun_stack_pool_init(&pool);

    /* nothing selected -> tick is a no-op, spawn refuses. */
    CHECK(realmrun_city_tick(&c) == 0);
    CHECK(realmrun_city_spawn(&c, &pool, NULL, NULL) == -1);

    CHECK(realmrun_city_select(&c, 0, NULL, NULL) == REALMRUN_OK); /* slot 0, 2 turns */
    CHECK(realmrun_city_tick(&c) == 0); /* turns_left 2 -> 1 */
    CHECK(realmrun_city_tick(&c) == 1); /* 1 -> 0, ready */
    /* held ready: a further tick still reports ready without going negative. */
    CHECK(realmrun_city_tick(&c) == 1);
    CHECK(c.turns_left == 0);

    int idx = realmrun_city_spawn(&c, &pool, NULL, NULL);
    CHECK(idx >= 0);
    realmrun_stack *s = realmrun_stack_at(&pool, idx);
    CHECK(s && s->count == 1);
    CHECK(s->side == 1 && s->x == 6 && s->y == 7);
    CHECK(s->units[0].kind == 0); /* opaque tag = selected slot */
    CHECK(s->units[0].move_max == (uint16_t)REALMRUN_PROD_MOVE);
    CHECK(s->move_type == REALMRUN_MOVE_LAND);

    /* restart then spawn again -> merges into the same stack on the city tile. */
    realmrun_city_restart(&c, NULL, NULL);
    CHECK(c.turns_left == (int)REALMRUN_PROD_TURNS);
    int idx2 = realmrun_city_spawn(&c, &pool, NULL, NULL);
    CHECK(idx2 == idx);
    CHECK(realmrun_stack_at(&pool, idx)->count == 2);
}

static void test_arm_flying_and_naval_recompute(void)
{
    uint8_t ltinf[REALMRUN_ARM_SIZE] = {[0x9b] = 12, [0x9d] = 1};
    uint8_t dragon[REALMRUN_ARM_SIZE] = {[0x9b] = 26, [0x9d] = 5};
    uint8_t barge[REALMRUN_ARM_SIZE] = {[0x9b] = 18, [0x9d] = 1};
    uint8_t skiff[REALMRUN_ARM_SIZE] = {[0x9b] = 22, [0x9d] = 2};
    uint8_t seaelf[REALMRUN_ARM_SIZE] = {[0x9b] = 18, [0x9d] = 1};
    memcpy(ltinf, "Infantry", sizeof("Infantry"));
    memcpy(ltinf + 0x90, "ltinf", sizeof("ltinf"));
    memcpy(dragon, "Green Dragons", sizeof("Green Dragons"));
    memcpy(dragon + 0x90, "dragon", sizeof("dragon"));
    memcpy(dragon + 0xb2, "Fly", sizeof("Fly"));
    memcpy(barge, "Barge", sizeof("Barge"));
    memcpy(barge + 0x90, "barge", sizeof("barge"));
    memcpy(skiff, "Skiff", sizeof("Skiff"));
    memcpy(skiff + 0x90, "skiff", sizeof("skiff"));
    memcpy(skiff + 0xa0, "ship", sizeof("ship"));
    memcpy(seaelf, "Sea Elf", sizeof("Sea Elf"));
    memcpy(seaelf + 0x90, "seaelf", sizeof("seaelf"));
    memcpy(seaelf + 0xb2, "swim", sizeof("swim"));

    const uint8_t *raw[] = {ltinf, dragon, barge, skiff, seaelf};
    const int expected[] = {REALMRUN_MOVE_LAND, REALMRUN_MOVE_FLYING,
                            REALMRUN_MOVE_NAVAL, REALMRUN_MOVE_NAVAL,
                            REALMRUN_MOVE_NAVAL};
    realmrun_arm arms[sizeof(raw) / sizeof(raw[0])];
    memset(arms, 0, sizeof(arms));
    for (size_t i = 0; i < sizeof(arms) / sizeof(arms[0]); i++) {
        realmrun_err err = realmrun_arm_read(raw[i], REALMRUN_ARM_SIZE, &arms[i]);
        CHECK(err == REALMRUN_OK);
        if (err != REALMRUN_OK) return;
        realmrun_unit_spec spec;
        realmrun_unit_spec_from_arm(&arms[i], NULL, &spec);
        CHECK(spec.move_type == expected[i]);
    }

    const realmrun_arm worshipper = {
        .name = "Worshipper", .id = "worshp", .type_name = "",
        .raw_len = 0,
    };
    realmrun_unit_spec worshipper_spec;
    realmrun_unit_spec_from_arm(&worshipper, NULL, &worshipper_spec);
    CHECK(worshipper_spec.move_type == REALMRUN_MOVE_LAND);

    const realmrun_arm friendship = {
        .name = "Friendship", .id = "friendsh", .type_name = "friendship",
        .raw_len = 0,
    };
    realmrun_unit_spec friendship_spec;
    realmrun_unit_spec_from_arm(&friendship, NULL, &friendship_spec);
    CHECK(friendship_spec.move_type == REALMRUN_MOVE_LAND);

    const realmrun_arm ship_guard = {
        .name = "Ship Guard", .id = "shpgrd", .type_name = "Ship Guard",
        .raw_len = 0,
    };
    realmrun_unit_spec ship_guard_spec;
    realmrun_unit_spec_from_arm(&ship_guard, NULL, &ship_guard_spec);
    CHECK(ship_guard_spec.move_type == REALMRUN_MOVE_LAND);

    realmrun_game g = {0};
    g.side_count = 2;
    g.current = 1;
    g.sides[1].active = 1;
    g.arms = arms;
    g.arm_count = sizeof(arms) / sizeof(arms[0]);
    int s_land = realmrun_stack_spawn(&g.stacks, 1, 2, 2, REALMRUN_MOVE_LAND);
    int s_fly = realmrun_stack_spawn(&g.stacks, 1, 2, 2, REALMRUN_MOVE_FLYING);
    CHECK(s_land >= 0 && s_fly >= 0 && s_land != s_fly);
    if (s_land < 0 || s_fly < 0 || s_land == s_fly) return;
    realmrun_stack *land = &g.stacks.stacks[s_land];
    realmrun_stack *fly = &g.stacks.stacks[s_fly];
    CHECK(realmrun_stack_add_unit(land, (realmrun_unit){
        .kind = 0, .move_max = 12, .move_points = 12}) == REALMRUN_OK);
    CHECK(realmrun_stack_add_unit(fly, (realmrun_unit){
        .kind = 1, .move_max = 26, .move_points = 26}) == REALMRUN_OK);
    CHECK(realmrun_game_merge_stacks(&g, NULL, 0, s_land, s_fly) == REALMRUN_OK);
    CHECK(!fly->used);
    CHECK(land->count == 2);
    CHECK(land->move_type == REALMRUN_MOVE_LAND);

    int s_split = realmrun_game_split_stack(&g, s_land, 1);
    CHECK(s_split >= 0);
    if (s_split < 0) return;
    realmrun_stack *split = &g.stacks.stacks[s_split];
    CHECK(land->count == 1);
    CHECK(land->move_type == REALMRUN_MOVE_LAND);
    CHECK(split->count == 1);
    CHECK(split->units[0].kind == 1);
    CHECK(split->move_type == REALMRUN_MOVE_FLYING);

    int s_naval = realmrun_stack_spawn(&g.stacks, 1, 3, 2, REALMRUN_MOVE_NAVAL);
    CHECK(s_naval >= 0);
    if (s_naval < 0) return;
    realmrun_stack *naval = &g.stacks.stacks[s_naval];
    CHECK(realmrun_stack_add_unit(naval, (realmrun_unit){
        .kind = 2, .move_max = 18, .move_points = 18}) == REALMRUN_OK);
    naval->unit_move_types[0] = REALMRUN_MOVE_LAND; naval->unit_move_types_valid = 0u;
    realmrun_game_recompute_stack_move_type(&g, naval);
    CHECK(naval->unit_move_types_valid == 1u &&
          naval->move_type == REALMRUN_MOVE_NAVAL &&
          naval->unit_move_types[0] == REALMRUN_MOVE_NAVAL);

    int s_land_barge = realmrun_stack_spawn(&g.stacks, 1, 4, 2, REALMRUN_MOVE_LAND);
    CHECK(s_land_barge >= 0);
    if (s_land_barge < 0) return;
    realmrun_stack *land_barge = &g.stacks.stacks[s_land_barge];
    CHECK(realmrun_stack_add_unit(land_barge, (realmrun_unit){
        .kind = 2, .move_max = 18, .move_points = 18}) == REALMRUN_OK);
    land_barge->unit_move_types[0] = REALMRUN_MOVE_NAVAL; land_barge->unit_move_types_valid = 0u;
    realmrun_game_recompute_stack_move_type(&g, land_barge);
    CHECK(land_barge->unit_move_types_valid == 1u &&
          land_barge->move_type == REALMRUN_MOVE_LAND &&
          land_barge->unit_move_types[0] == REALMRUN_MOVE_LAND);
}

static void test_rebuild_requires_fallback(void)
{
    realmrun_city c;
    memset(&c, 0, sizeof(c));
    c.razed = 1;
    char oversized[REALMRUN_CITY_TAG_MAX + 1];
    memset(oversized, 'x', sizeof(oversized) - 1);
    oversized[sizeof(oversized) - 1] = '\0';

    CHECK(realmrun_city_rebuild(&c, 1, NULL) == REALMRUN_E_INVALID);
    CHECK(c.razed == 1 && c.side == 0 && c.prod_count == 0 && c.prod[0][0] == '\0');
    CHECK(realmrun_city_rebuild(&c, 1, "") == REALMRUN_E_INVALID);
    CHECK(c.razed == 1 && c.side == 0 && c.prod_count == 0 && c.prod[0][0] == '\0');
    CHECK(realmrun_city_rebuild(&c, 1, oversized) == REALMRUN_E_INVALID);
    CHECK(c.razed == 1 && c.side == 0 && c.prod_count == 0 && c.prod[0][0] == '\0');
    CHECK(realmrun_city_rebuild(&c, 1, "ltinf") == REALMRUN_OK);
    CHECK(c.razed == 0 && c.side == 1 && c.prod_count == 1);
    CHECK(memchr(c.prod[0], '\0', sizeof(c.prod[0])) != NULL &&
          strcmp(c.prod[0], "ltinf") == 0);
}

int main(void)
{
    test_record_parse();
    test_record_negatives();
    test_table_build();
    test_capture_and_select();
    test_tick_and_spawn();
    test_arm_flying_and_naval_recompute();
    test_rebuild_requires_fallback();
    TEST_EXIT();
}
