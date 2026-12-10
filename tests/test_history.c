/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "test_util.h"

#include <string.h>

#include "../src/core/game.h"
#include "../src/core/history.h"

static void setup_game(realmrun_game *g)
{
    memset(g, 0, sizeof(*g));
    g->side_count = 4;
    g->turn = 1;
    g->current = 1;
    g->sides[1].active = 1;
    g->sides[1].treasury = 250;
    g->sides[2].active = 1;
    g->sides[2].treasury = 120;
    g->cities.count = 3;
    g->cities.cities[0].side = 1;
    g->cities.cities[1].side = 1;
    g->cities.cities[2].side = 2;
    realmrun_stack_pool_init(&g->stacks);
    int s1 = realmrun_stack_spawn(&g->stacks, 1, 2, 2, 0);
    CHECK(s1 >= 0);
    realmrun_unit u = {0};
    u.move_max = 12;
    u.move_points = 12;
    CHECK(realmrun_stack_add_unit(&g->stacks.stacks[s1], u) == REALMRUN_OK);
    CHECK(realmrun_stack_add_unit(&g->stacks.stacks[s1], u) == REALMRUN_OK);
    int s2 = realmrun_stack_spawn(&g->stacks, 2, 5, 5, 0);
    CHECK(s2 >= 0);
    CHECK(realmrun_stack_add_unit(&g->stacks.stacks[s2], u) == REALMRUN_OK);
}

int main(void)
{
    realmrun_game g;
    setup_game(&g);

    realmrun_history h;
    realmrun_history_init(&h, 4);
    CHECK(h.side_count == 4);
    CHECK(h.count == 0);

    realmrun_history_record(&h, &g);
    CHECK(h.count == 1);
    CHECK(h.samples[0].turn == 1);
    CHECK(h.samples[0].cities[1] == 2);
    CHECK(h.samples[0].cities[2] == 1);
    CHECK(h.samples[0].armies[1] == 2);
    CHECK(h.samples[0].armies[2] == 1);
    CHECK(h.samples[0].gold[1] == 250);
    CHECK(h.samples[0].score[1] == 2u * 100u + 2u * 10u + 25u);

    /* Same turn overwrites in-place instead of duplicating. */
    g.sides[1].treasury = 300;
    realmrun_history_record(&h, &g);
    CHECK(h.count == 1);
    CHECK(h.samples[0].gold[1] == 300);

    /* Next turns append chronologically and cap cleanly at MAX_TURNS. */
    for (int t = 2; t <= REALMRUN_HISTORY_MAX_TURNS + 5; t++) {
        g.turn = (uint16_t)t;
        g.sides[2].treasury += 50;
        realmrun_history_record(&h, &g);
    }
    CHECK(h.count == REALMRUN_HISTORY_MAX_TURNS);
    CHECK(h.samples[0].turn == 1);
    CHECK(h.samples[h.count - 1].turn == REALMRUN_HISTORY_MAX_TURNS + 5);

    /* Byte-identical little-endian save/load round-trip. */
    size_t sz = realmrun_history_save_size(&h);
    CHECK(sz > 0);
    uint8_t buf[sizeof(realmrun_history) + 256];
    size_t out_len = 0;
    CHECK(realmrun_history_save(&h, buf, sizeof(buf), &out_len) == REALMRUN_OK);
    CHECK(out_len == sz);

    realmrun_history h2;
    CHECK(realmrun_history_load(&h2, buf, out_len) == REALMRUN_OK);
    CHECK(h2.count == h.count);
    CHECK(h2.side_count == h.side_count);
    CHECK(h2.samples[0].turn == 1);
    CHECK(h2.samples[h2.count - 1].gold[2] == h.samples[h.count - 1].gold[2]);

    uint8_t buf2[sizeof(realmrun_history) + 256];
    size_t out_len2 = 0;
    CHECK(realmrun_history_save(&h2, buf2, sizeof(buf2), &out_len2) == REALMRUN_OK);
    CHECK(out_len2 == out_len);
    CHECK(memcmp(buf, buf2, out_len) == 0);

    /* RRHT v1 stores eight entries per field. */
    const uint8_t legacy[10 + 2 + 8 * 12] = {
        'R', 'R', 'H', 'T', 1, 0, 4, 0, 1, 0,
        7, 0,                                      /* turn @10 */
        [12 + 2] = 2, [12 + 4] = 1,                /* cities @12 */
        [28 + 2] = 3, [28 + 4] = 4,                /* armies @28 */
        [44 + 4] = 250, [44 + 8] = 120,            /* gold @44 */
        [76 + 4] = 255, [76 + 8] = 152,            /* score @76 */
    };
    memset(&h2, 0x5A, sizeof(h2));
    CHECK(realmrun_history_load(&h2, legacy, sizeof(legacy)) == REALMRUN_OK);
    CHECK(h2.side_count == 4);
    CHECK(h2.count == 1);
    CHECK(h2.samples[0].turn == 7);
    CHECK(h2.samples[0].cities[1] == 2 && h2.samples[0].cities[2] == 1);
    CHECK(h2.samples[0].armies[1] == 3 && h2.samples[0].armies[2] == 4);
    CHECK(h2.samples[0].gold[1] == 250 && h2.samples[0].gold[2] == 120);
    CHECK(h2.samples[0].score[1] == 255 && h2.samples[0].score[2] == 152);
    CHECK(h2.samples[0].score[8] == 0);

    /* Rejection paths: truncated, bad magic, unsupported version, trailing junk. */
    realmrun_history h_bad;
    memset(&h_bad, 0x5A, sizeof(h_bad));
    CHECK(realmrun_history_load(&h_bad, buf, 4) == REALMRUN_E_TRUNCATED);
    buf[0] = 'X';
    CHECK(realmrun_history_load(&h_bad, buf, out_len) == REALMRUN_E_INVALID);
    buf[0] = 'R';
    buf[4] = 99;
    CHECK(realmrun_history_load(&h_bad, buf, out_len) == REALMRUN_E_UNSUPPORTED);
    buf[4] = REALMRUN_HISTORY_VERSION;
    CHECK(realmrun_history_load(&h_bad, buf, out_len - 1) == REALMRUN_E_TRUNCATED);

    TEST_EXIT();
}
