#include "platform/sidepanel.h"
#include <float.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TEST_CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); abort(); } } while (0)

static char rendered[128][256];
static int rendered_count;
void realmrun_hud_font_text(uint8_t *fb, int w, int h, int pitch,
                            int x, int y, const char *str, uint8_t idx)
{
    if (rendered_count < 128)
        snprintf(rendered[rendered_count++], sizeof rendered[0], "%s", str);
    if (*str && x >= 0 && x < w && y >= 0 && y < h)
        fb[y * pitch + x] = idx;
}

static const char *newest(const rr_protocol *p)
{
    return p->text[(p->head + RR_PROTO_LINES - 1) % RR_PROTO_LINES];
}

static void capture(realmrun_game *g, int side)
{
    realmrun_err err = realmrun_game_capture_city(g, 0, side);
    TEST_CHECK(err == REALMRUN_OK);
}

static void layout(void)
{
    rr_rect l, r;
    int scale;
    int shown = rr_sidepanel_layout(640, 480, 0, 0, 640, 480, &l, &r, &scale);
    TEST_CHECK(!shown);
    shown = rr_sidepanel_layout(1024, 768, 0, 0, 1024, 768, &l, &r, &scale);
    TEST_CHECK(!shown);
    shown = rr_sidepanel_layout(1920, 1080, 240, 0, 1440, 1080, &l, &r, &scale);
    TEST_CHECK(shown);
    TEST_CHECK(scale == 2 && l.w == 240 && r.x == 1680 && r.w == 240);
    shown = rr_sidepanel_layout(1280, 720, 160, 0, 960, 720, &l, &r, &scale);
    TEST_CHECK(shown);
    TEST_CHECK(scale == 1 && l.w == 160 && r.x == 1120 && r.w == 160);
    shown = rr_sidepanel_layout(640, 360, 80, 0, 480, 360, &l, &r, &scale);
    TEST_CHECK(shown == 1);
    TEST_CHECK(scale == 1 && l.w == 80 && r.x == 560 && r.w == 80);
}

static void protocol(realmrun_game *g, rr_protocol *p)
{
    rr_protocol_reset(p);
    for (int i = 0; i < 60; ++i) rr_protocol_add(p, 1, "Line %d", i);
    TEST_CHECK(p->count == 48);
    TEST_CHECK(!strcmp(newest(p), "Line 59"));
    TEST_CHECK(!strcmp(p->text[p->head], "Line 12"));
    rr_protocol_reset(p);
    g->side_count = 4;
    for (int i = 1; i < g->side_count; ++i) g->sides[i].active = 1;
    g->cities.count = 1;
    strcpy(g->cities.cities[0].name, "Oak");
    capture(g, 1);
    rr_protocol_observe(p, g, NULL, -1);
    TEST_CHECK(p->primed && p->count == 0 && p->last_conquest_seq == 1);
    g->turn = 1;
    rr_protocol_observe(p, g, NULL, -1);
    TEST_CHECK(p->count == 1 && !strcmp(newest(p), "Turn 1"));

    rr_protocol_reset(p);
    g->current = 1;
    rr_protocol_observe(p, g, NULL, -1);
    TEST_CHECK(p->primed && p->count == 2 && p->last_conquest_seq == 1);
    TEST_CHECK(!strcmp(p->text[0], "Turn 1"));
    TEST_CHECK(!strcmp(newest(p), "Side 1 turn"));

    capture(g, 2);
    capture(g, 1);
    rr_protocol_observe(p, g, NULL, -1);
    TEST_CHECK(p->count == 4 && !strcmp(p->text[2], "Oak -> Side 2"));
    TEST_CHECK(!strcmp(newest(p), "Oak -> Side 1"));
    rr_protocol_observe(p, g, NULL, -1);
    TEST_CHECK(p->count == 4);
    g->current = 2;
    rr_protocol_observe(p, g, NULL, -1);
    TEST_CHECK(!strcmp(newest(p), "Side 2 turn"));
    g->stacks.stacks[0].used = 1;
    g->stacks.stacks[0].side = 1;
    rr_protocol_observe(p, g, NULL, -1);
    g->stacks.stacks[0].used = 0;
    rr_protocol_observe(p, g, NULL, -1);
    TEST_CHECK(!strcmp(newest(p), "Side 1 -1 stacks"));

    int start = p->head;
    for (int i = 0; i < REALMRUN_GAME_CONQUESTS_MAX + 2; ++i)
        capture(g, 2 + i % 2);
    rr_protocol_observe(p, g, NULL, -1);
    TEST_CHECK(p->head == start + REALMRUN_GAME_CONQUESTS_MAX);
    for (int i = 0; i < REALMRUN_GAME_CONQUESTS_MAX; ++i)
        TEST_CHECK(!strcmp(p->text[start + i], i % 2 ? "Oak -> Side 3" : "Oak -> Side 2"));
}

static void protocol_visibility(realmrun_game *g, rr_protocol *p)
{
    rr_protocol_reset(p);
    g->side_count = 4;
    g->turn = 1;
    g->current = 1;
    realmrun_err err = realmrun_fog_init(&g->fog, g->side_count, 4, 4);
    TEST_CHECK(err == REALMRUN_OK);
    realmrun_city *city = &g->cities.cities[0];
    city->x = city->y = 2;
    city->side = 2;
    g->stacks.stacks[0].used = 1;
    g->stacks.stacks[0].side = 1;
    g->stacks.stacks[1].used = 1;
    g->stacks.stacks[1].side = 2;
    realmrun_fog_reveal(&g->fog, 1, city->x, city->y, 0);
    realmrun_fog_begin_turn(&g->fog, 1);
    realmrun_fog_reveal(&g->fog, 2, city->x, city->y, 0);
    rr_protocol_observe(p, g, NULL, 1);
    TEST_CHECK(p->count == 2 && !strcmp(p->text[0], "Turn 1"));
    TEST_CHECK(!strcmp(newest(p), "Side 1 turn"));

    capture(g, 3);
    g->stacks.stacks[1].used = 0;
    rr_protocol_observe(p, g, NULL, 1);
    TEST_CHECK(p->count == 2 && p->last_conquest_seq == g->conquest_seq);
    realmrun_fog_reveal(&g->fog, 1, city->x, city->y, 0);
    TEST_CHECK(realmrun_fog_visible(&g->fog, 1, city->x, city->y));
    rr_protocol_observe(p, g, NULL, 1);
    TEST_CHECK(p->count == 2);

    capture(g, 2);
    rr_protocol_observe(p, g, NULL, 1);
    TEST_CHECK(p->count == 3 && !strcmp(newest(p), "Oak -> Side 2"));
    realmrun_fog_begin_turn(&g->fog, 1);
    capture(g, 1);
    rr_protocol_observe(p, g, NULL, 1);
    TEST_CHECK(p->count == 4 && !strcmp(newest(p), "Oak -> Side 1"));
    capture(g, 3);
    rr_protocol_observe(p, g, NULL, 1);
    TEST_CHECK(p->count == 5 && !strcmp(newest(p), "Oak -> Side 3"));
    g->stacks.stacks[0].used = 0;
    rr_protocol_observe(p, g, NULL, 1);
    TEST_CHECK(p->count == 6 && !strcmp(newest(p), "Side 1 -1 stacks"));

    unsigned gen = p->generation;
    /* With turn/current unchanged, primed prevents a spurious Turn 1 re-seed. */
    rr_protocol_observe(p, g, NULL, 2);
    TEST_CHECK(p->generation == gen + 1 && p->count == 0);

    g->current = 2;
    rr_protocol_observe(p, g, NULL, 2);
    TEST_CHECK(p->count == 1 && !strcmp(newest(p), "Side 2 turn"));
    realmrun_fog_free(&g->fog);
}

static void protocol_round_header(realmrun_game *g, rr_protocol *p)
{
    enum { W = 192, H = 96, CONQUEST_Y = H - 16, FACTION_Y = CONQUEST_Y - 10,
           ROUND_Y = FACTION_Y - 10 };
    const char *const names[REALMRUN_GAME_MAX_SIDES] = {[1] = "Turn Wardens"};
    const uint8_t rgb[REALMRUN_GAME_MAX_SIDES][3] = {[1] = {32, 180, 96}};
    const uint32_t gold = 0xff66daffu, faction = 0xff60b420u, divider = 0xff6a402cu;
    uint32_t pixels[W * H];

    rr_protocol_reset(p);
    g->turn = 1;
    g->current = 1;
    g->cities.cities[0].side = 2;
    strcpy(g->cities.cities[0].name, "Turn Keep");
    rr_protocol_observe(p, g, names, -1);
    capture(g, 1);
    rr_protocol_observe(p, g, names, -1);

    TEST_CHECK(p->count == 3);
    TEST_CHECK(!strcmp(p->text[0], "Turn 1") && p->round[0] == 1);
    TEST_CHECK(!strcmp(p->text[1], "Turn Wardens turn") && p->round[1] == 0);
    TEST_CHECK(!strcmp(p->text[2], "Turn Keep -> Turn Wardens") && p->round[2] == 0);

    rr_sidepanel_draw_protocol(pixels, W, H, p, rgb);
    TEST_CHECK(pixels[ROUND_Y * W + 6] == gold);
    TEST_CHECK(pixels[FACTION_Y * W + 6] == faction);
    TEST_CHECK(pixels[CONQUEST_Y * W + 6] == faction);
    for (int x = 8; x < W - 8; ++x) {
        TEST_CHECK(pixels[(ROUND_Y - 1) * W + x] == divider);
        TEST_CHECK(pixels[(FACTION_Y - 1) * W + x] != divider);
        TEST_CHECK(pixels[(CONQUEST_Y - 1) * W + x] != divider);
    }

    /* Fit Turn 2 and a newer entry, with Turn 2 just below the top bevel. */
    enum { SCROLLED_H = 60, OLDEST_Y = SCROLLED_H - 16 - 10 };
    g->turn = 2;
    rr_protocol_observe(p, g, names, -1);
    rr_protocol_add(p, 1, "Newer entry");
    rendered_count = 0;
    rr_sidepanel_draw_protocol(pixels, W, SCROLLED_H, p, rgb);
    TEST_CHECK(rendered_count == 3 && !strcmp(rendered[2], "Turn 2"));
    TEST_CHECK(pixels[OLDEST_Y * W + 6] == gold);
    for (int x = 8; x < W - 8; ++x) {
        TEST_CHECK(pixels[(OLDEST_Y - 1) * W + x] == divider);
        TEST_CHECK(pixels[(OLDEST_Y - 2) * W + x] == UINT32_C(0xff80503e));
    }
}

static void wrap_test(rr_protocol *p)
{
    uint32_t pixels[72 * 80];
    rr_protocol_reset(p);
    rr_protocol_add(p, 1, "old entry");
    rr_protocol_add(p, 1, "Storm Giants begin turn");
    rendered_count = 0;
    rr_sidepanel_draw_protocol(pixels, 72, 80, p, NULL);
    TEST_CHECK(rendered_count == 5);
    TEST_CHECK(!strcmp(rendered[0], "PROTOCOL"));
    TEST_CHECK(!strcmp(rendered[1], "Storm"));
    TEST_CHECK(!strcmp(rendered[2], "  Giants"));
    TEST_CHECK(!strcmp(rendered[3], "  begin"));
    TEST_CHECK(!strcmp(rendered[4], "  turn"));

    rr_protocol_add(p, 1, "Storm Giants begin turn today");
    rendered_count = 0;
    rr_sidepanel_draw_protocol(pixels, 72, 80, p, NULL);
    TEST_CHECK(rendered_count == 5);
    TEST_CHECK(!strcmp(rendered[1], "Storm"));
    TEST_CHECK(!strcmp(rendered[4], "  tur~"));

    rr_protocol_reset(p);
    rr_protocol_add(p, 1, "Storm Giants begin turn today");
    rr_protocol_add(p, 1, "");
    rendered_count = 0;
    rr_sidepanel_draw_protocol(pixels, 72, 60, p, NULL);
    TEST_CHECK(rendered_count >= 2);
    TEST_CHECK(!strcmp(rendered[0], "PROTOCOL"));
    TEST_CHECK(!strcmp(rendered[1], "Storm"));
}

static void draw(realmrun_game *g, const rr_protocol *p, int w)
{
    enum { H = 240, GUARD = 16 };
    const uint32_t canary = 0x1234abcdu;
    int count = w * H;
    uint32_t *mem = malloc((count + 2 * GUARD) * sizeof *mem);
    TEST_CHECK(mem);
    for (int mode = 0; mode < 3; ++mode) {
        for (int i = 0; i < count + 2 * GUARD; ++i) mem[i] = canary;
        if (mode == 0) rr_sidepanel_draw_protocol(mem + GUARD, w, H, p, NULL);
        else rr_sidepanel_draw_units(mem + GUARD, w, H, g, mode == 1 ? -1 : 0,
                                     -1, NULL, NULL, NULL, NULL);
        for (int i = 0; i < GUARD; ++i) {
            TEST_CHECK(mem[i] == canary);
            TEST_CHECK(mem[GUARD + count + i] == canary);
        }
        int changed = 0;
        for (int i = 0; i < count; ++i) changed |= mem[GUARD + i] != canary;
        TEST_CHECK(changed);
    }
    free(mem);
}

static void no_stack_without_game(void)
{
    enum { W = 160, H = 120 };
    uint32_t pixels[W * H];
    const int widths[] = {W, 116, 115, 60};
    for (size_t i = 0; i < sizeof widths / sizeof widths[0]; ++i) {
        int split = widths[i] < 116;
        int narrow = widths[i] < 110;
        rendered_count = 0;
        rr_sidepanel_draw_units(pixels, widths[i], H, NULL, -1, -1, NULL, NULL, NULL, NULL);
        TEST_CHECK(rendered_count == 2 + split + narrow);
        TEST_CHECK(!strcmp(rendered[0], narrow ? "UNIT" : "UNIT INFORMATION"));
        if (narrow) TEST_CHECK(!strcmp(rendered[1], "INFORMA~"));
        TEST_CHECK(!strcmp(rendered[1 + narrow], split ? "No stack" : "No stack selected"));
        if (split) TEST_CHECK(!strcmp(rendered[2 + narrow], "selected"));
    }
}

static void treasury_visibility(realmrun_game *g)
{
    uint32_t narrow_pixels[50 * 240];
    g->side_count = 3;
    g->current = 2;
    g->sides[g->current].treasury = 1000000;
    rendered_count = 0;
    rr_sidepanel_draw_units(narrow_pixels, 50, 240, NULL, -1, -1, NULL, NULL, NULL, NULL);
    TEST_CHECK(!strcmp(rendered[2], "No") && !strcmp(rendered[3], "stack"));
    TEST_CHECK(!strchr(rendered[2], '~') && !strchr(rendered[3], '~'));
    rendered_count = 0;
    rr_sidepanel_draw_units(narrow_pixels, 50, 240, g, -1, -1, NULL, NULL, NULL, NULL);
    char gold_digits[8] = {0};
    size_t gold_len = 0;
    int in_gold = 0;
    TEST_CHECK(rendered_count >= 5);
    for (int i = 2; i < rendered_count; ++i) {
        TEST_CHECK(!strchr(rendered[i], '~'));
        if (strstr(rendered[i], "Gold:")) in_gold = 1;
        if (strstr(rendered[i], "Cities:") || strstr(rendered[i], "Stacks:")) in_gold = 0;
        if (in_gold) {
            for (const char *p = rendered[i]; *p; ++p)
                if (*p >= '0' && *p <= '9' && gold_len < sizeof gold_digits - 1)
                    gold_digits[gold_len++] = *p;
        }
    }
    TEST_CHECK(gold_len == 7 && !strcmp(gold_digits, "1000000"));
    uint32_t narrow_short[50 * 120];
    g->turn = 100;
    g->cities.cities[0].side = 2;
    g->stacks.stacks[0].used = 1;
    g->stacks.stacks[0].side = 2;
    rendered_count = 0;
    rr_sidepanel_draw_units(narrow_short, 50, 120, g, -1, -1,
                            "Northern Iron Alliance", NULL, NULL, NULL);
    char compact_gold_digits[8] = {0};
    size_t compact_gold_len = 0;
    int compact_in_gold = 0;
    int saw_turn = 0, saw_cities = 0, saw_stacks = 0;
    for (int i = 2; i < rendered_count; ++i) {
        if (strncmp(rendered[i], "North", 5) != 0)
            TEST_CHECK(!strchr(rendered[i], '~'));
        saw_turn |= strcmp(rendered[i], "T100") == 0;
        if (strstr(rendered[i], "G:")) compact_in_gold = 1;
        if (strstr(rendered[i], "C:") || strstr(rendered[i], "S:")) compact_in_gold = 0;
        saw_cities |= strstr(rendered[i], "C:1") != NULL;
        saw_stacks |= strstr(rendered[i], "S:1") != NULL;
        if (compact_in_gold) {
            for (const char *p = rendered[i]; *p; ++p)
                if (*p >= '0' && *p <= '9' && compact_gold_len < sizeof compact_gold_digits - 1)
                    compact_gold_digits[compact_gold_len++] = *p;
        }
    }
    TEST_CHECK(saw_turn);
    TEST_CHECK(compact_gold_len == 7 && !strcmp(compact_gold_digits, "1000000"));
    TEST_CHECK(saw_cities && saw_stacks);
    g->turn = 0;
    g->cities.cities[0].side = 0;
    g->stacks.stacks[0] = (realmrun_stack){0};
    enum { W = 160, H = 120 };
    uint32_t pixels[W * H];
    g->turn = 0;
    g->current = 2;
    g->sides[2].treasury = 4321;
    g->cities.cities[0].side = 2;
    g->stacks.stacks[0].used = 1;
    g->stacks.stacks[0].side = 2;
    const int viewers[] = {2, 1, -1, -2, REALMRUN_GAME_MAX_SIDES};
    for (size_t i = 0; i < sizeof viewers / sizeof viewers[0]; ++i) {
        rendered_count = 0;
        rr_sidepanel_draw_units(pixels, W, H, g, -1, viewers[i], NULL, NULL, NULL, NULL);
        int shown = viewers[i] == 2 || viewers[i] == -1;
        TEST_CHECK(rendered_count == (shown ? 7 : 4));
        TEST_CHECK(!strcmp(rendered[0], "UNIT INFORMATION"));
        TEST_CHECK(!strcmp(rendered[1], "No stack selected"));
        TEST_CHECK(!strcmp(rendered[2], "Turn 0"));
        TEST_CHECK(!strcmp(rendered[3], "Side 2"));
        if (shown) {
            TEST_CHECK(!strcmp(rendered[4], "Gold: 4321"));
            TEST_CHECK(!strcmp(rendered[5], "Cities: 1"));
            TEST_CHECK(!strcmp(rendered[6], "Stacks: 1"));
        }
    }
    uint32_t cached[W * H];
    const rr_units_stats stats = {.has_side_counts = 1, .side_cities = 1, .side_stacks = 1};
    rr_sidepanel_draw_units(pixels, W, H, g, -1, 2, NULL, NULL, NULL, NULL);
    rendered_count = 0;
    rr_sidepanel_draw_units_ex(cached, W, H, g, -1, 2, NULL, NULL, NULL, NULL, &stats);
    TEST_CHECK(memcmp(pixels, cached, sizeof pixels) == 0);
    TEST_CHECK(!strcmp(rendered[5], "Cities: 1") && !strcmp(rendered[6], "Stacks: 1"));
}

static void check_stack_panel(realmrun_game *g, int viewer, int visible, int full)
{
    enum { W = 160, H = 120 };
    const uint8_t rgb[REALMRUN_GAME_MAX_SIDES][3] = {[2] = {64, 96, 128}};
    uint32_t pixels[W * H];
    rendered_count = 0;
    rr_sidepanel_draw_units(pixels, W, H, g, 0, viewer, "Iron Guard", NULL, NULL, rgb);
    TEST_CHECK(!strcmp(rendered[0], "UNIT INFORMATION"));
    if (!visible) {
        TEST_CHECK(rendered_count == 2);
        TEST_CHECK(!strcmp(rendered[1], "Unknown stack"));
        return;
    }

    TEST_CHECK(rendered_count == (full ? 7 : 4));
    TEST_CHECK(!strcmp(rendered[1], "Iron Guard"));
    TEST_CHECK(!strcmp(rendered[2], "Tile 2,3"));
    TEST_CHECK(!strcmp(rendered[full ? 4 : 3], "Units: 1"));
    if (viewer == 1 && !full) {
        const uint32_t faction_tint = UINT32_C(0xffb6a08e);
        TEST_CHECK(pixels[34 * W + 8] == faction_tint); /* First side-name pixel from the font stub. */
        TEST_CHECK(pixels[34 * W + 6] == faction_tint); /* Left header accent. */
    }
    if (full) {
        TEST_CHECK(!strcmp(rendered[3], "Move: Flying"));
        TEST_CHECK(!strcmp(rendered[5], "Unit #7"));
        TEST_CHECK(!strcmp(rendered[6], "MP 4/9 STR 1 HP 1"));
    }
}

static const char *long_unit_name(uint8_t kind, void *user)
{
    (void)kind;
    (void)user;
    return "Golden Griffin Guard Captain";
}

static const char *provided_unit_name(uint8_t kind, void *user)
{
    (void)kind;
    return user;
}

static void short_unit_card_regression(realmrun_game *g)
{
    enum { W = 160, H = 120 };
    uint32_t pixels[W * H];
    realmrun_stack *s = &g->stacks.stacks[0];
    realmrun_unit *u = &s->units[0];
    realmrun_unit original = *u;
    u->kind = 1;
    {
        enum { WIDE_W = 800, WIDE_H = 200 };
        uint32_t wide_pixels[WIDE_W * WIDE_H];
        char unit_name[121];
        memset(unit_name, 'A', sizeof unit_name - 1);
        unit_name[sizeof unit_name - 1] = '\0';
        rendered_count = 0;
        rr_sidepanel_draw_units(wide_pixels, WIDE_W, WIDE_H, g, 0, 2,
                                "Iron Guard", provided_unit_name, unit_name, NULL);
        TEST_CHECK(rendered_count > 5 && !strcmp(rendered[5], unit_name));
    }
    rendered_count = 0;
    rr_sidepanel_draw_units(pixels, W, H, g, 0, 2, "Iron Guard", NULL, NULL, NULL);
    TEST_CHECK(rendered_count == 7);
    TEST_CHECK(!strcmp(rendered[5], "Unit #1"));
    TEST_CHECK(!strcmp(rendered[6], "MP 4/9 STR 1 HP 1"));

    uint32_t cached[W * H];
    const rr_units_stats stats = {.unit_count = 1, .strength = {1}, .hits = {1}};
    rendered_count = 0;
    rr_sidepanel_draw_units_ex(cached, W, H, g, 0, 2, "Iron Guard", NULL, NULL, NULL, &stats);
    TEST_CHECK(memcmp(pixels, cached, sizeof pixels) == 0);
    TEST_CHECK(!strcmp(rendered[6], "MP 4/9 STR 1 HP 1"));
    const rr_units_stats empty_stats = {0};
    rendered_count = 0;
    rr_sidepanel_draw_units_ex(cached, W, H, g, 0, 2, "Iron Guard", NULL, NULL, NULL, &empty_stats);
    TEST_CHECK(memcmp(pixels, cached, sizeof pixels) == 0);

    rendered_count = 0;
    rr_sidepanel_draw_units(pixels, W, H, g, 0, 2, "Iron Guard", long_unit_name, NULL, NULL);
    TEST_CHECK(rendered_count == 8);
    TEST_CHECK(!strcmp(rendered[5], "Golden Griffin Guard"));
    TEST_CHECK(!strcmp(rendered[6], "Captain"));
    TEST_CHECK(!strcmp(rendered[7], "MP 4/9 STR 1 HP 1"));

    {
        uint32_t tall_pixels[120 * 240];
        char unit_name[] = "Ancient Imperial Winged Dragon Rider of Agaria";
        rendered_count = 0;
        rr_sidepanel_draw_units(tall_pixels, 120, 240, g, 0, 2,
                                "Iron Guard", provided_unit_name, unit_name, NULL);
        TEST_CHECK(rendered_count >= 8);
        TEST_CHECK(!strcmp(rendered[5], "Ancient Imperial"));
        TEST_CHECK(!strcmp(rendered[6], "Winged Dragon"));
        TEST_CHECK(!strcmp(rendered[7], "Rider of Agaria"));
        for (int i = 5; i <= 7; ++i) TEST_CHECK(!strchr(rendered[i], '~'));
    }

    {
        char unit_name[91];
        memset(unit_name, 'A', sizeof unit_name - 1);
        unit_name[sizeof unit_name - 1] = '\0';
        rendered_count = 0;
        rr_sidepanel_draw_units(pixels, W, H, g, 0, 2, "Iron Guard",
                                provided_unit_name, unit_name, NULL);
        TEST_CHECK(rendered_count == 8);
        TEST_CHECK(!strcmp(rendered[5], "AAAAAAAAAAAAAAAAAAAAAAAA"));
        TEST_CHECK(!strcmp(rendered[6], "AAAAAAAAAAAAAAAAAAAAAAA~"));
        TEST_CHECK(!strcmp(rendered[7], "MP 4/9 STR 1 HP 1"));

        u->medal_rank = 1;
        rendered_count = 0;
        rr_sidepanel_draw_units(pixels, W, H, g, 0, 2, "Iron Guard",
                                provided_unit_name, unit_name, NULL);
        TEST_CHECK(rendered_count == 8);
        TEST_CHECK(!strcmp(rendered[5], "AAAAAAAAAAAAAAAAAAAAAAA~"));
        TEST_CHECK(!strcmp(rendered[6], "MP 4/9 STR 1 HP 1"));
        TEST_CHECK(!strcmp(rendered[7], "Medal 1"));
        u->medal_rank = 0;

        s->count = 2;
        rendered_count = 0;
        rr_sidepanel_draw_units(pixels, W, H, g, 0, 2, "Iron Guard",
                                provided_unit_name, unit_name, NULL);
        TEST_CHECK(rendered_count == 7);
        TEST_CHECK(!strcmp(rendered[5], "AAAAAAAAAAAAAAAAAAAAAAA~"));
        TEST_CHECK(!strcmp(rendered[6], "AAAAAAAAAAAAAAAAAAAAAAA~"));
        s->count = 1;
    }

    rendered_count = 0;
    rr_sidepanel_draw_units(pixels, W, 96, g, 0, 2, "Iron Guard", NULL, NULL, NULL);
    TEST_CHECK(rendered_count == 5);
    TEST_CHECK(!strcmp(rendered[0], "UNIT INFORMATION"));
    TEST_CHECK(!strcmp(rendered[1], "Iron Guard"));
    TEST_CHECK(!strcmp(rendered[2], "Tile 2,3 Move: Flying"));
    TEST_CHECK(!strcmp(rendered[3], "Units: 1"));
    TEST_CHECK(!strcmp(rendered[4], "Unit #1 MP 4/9 S1 H1"));

    rendered_count = 0;
    rr_sidepanel_draw_units(pixels, W, 106, g, 0, 2,
                            "Northern Iron Highlanders", NULL, NULL, NULL);
    TEST_CHECK(rendered_count == 6);
    TEST_CHECK(!strcmp(rendered[1], "Northern Iron"));
    TEST_CHECK(!strcmp(rendered[2], "Highlanders"));
    TEST_CHECK(!strcmp(rendered[3], "Tile 2,3 Move: Flying"));
    TEST_CHECK(!strcmp(rendered[4], "Units: 1"));
    TEST_CHECK(!strcmp(rendered[5], "Unit #1 MP 4/9 S1 H1"));

    rendered_count = 0;
    rr_sidepanel_draw_units(pixels, W, 90, g, 0, 2, "Iron Guard", NULL, NULL, NULL);
    TEST_CHECK(rendered_count == 5);
    TEST_CHECK(!strcmp(rendered[2], "Tile 2,3 Move: Flying"));
    TEST_CHECK(!strcmp(rendered[4], "Unit #1 MP 4/9 S1 H1"));
    s->count = 2;
    rendered_count = 0;
    rr_sidepanel_draw_units(pixels, W, 90, g, 0, 2, "Iron Guard", NULL, NULL, NULL);
    TEST_CHECK(!strcmp(rendered[4], "+2 MORE"));

    rendered_count = 0;
    rr_sidepanel_draw_units(pixels, W, 108, g, 0, 2, "Iron Guard", NULL, NULL, NULL);
    TEST_CHECK(rendered_count == 7);
    TEST_CHECK(!strcmp(rendered[3], "Move: Flying"));
    TEST_CHECK(!strcmp(rendered[4], "Units: 2"));
    TEST_CHECK(!strncmp(rendered[5], "Unit #1", 7));
    TEST_CHECK(!strcmp(rendered[6], "+1 MORE"));

    s->count = 1;

    u->move_points = 14;
    u->move_max = 19;
    rendered_count = 0;
    rr_sidepanel_draw_units(pixels, 120, H, g, 0, 2, "Iron Guard", NULL, NULL, NULL);
    TEST_CHECK(rendered_count == 7);
    TEST_CHECK(!strcmp(rendered[5], "Unit #1"));
    TEST_CHECK(!strcmp(rendered[6], "MP 14/19 S1 H1"));

    uint32_t narrow_pixels[60 * 200];
    rendered_count = 0;
    rr_sidepanel_draw_units(narrow_pixels, 60, 200, g, 0, 2, "Iron Guard", NULL, NULL, NULL);
    TEST_CHECK(rendered_count >= 2);
    TEST_CHECK(!strcmp(rendered[0], "UNIT"));
    TEST_CHECK(!strcmp(rendered[1], "INFORMA~"));
    /* The font stub marks the first pixel of each centered title. */
    TEST_CHECK(narrow_pixels[9 * 60 + 18] == UINT32_C(0xff66daff));
    TEST_CHECK(narrow_pixels[19 * 60 + 6] == UINT32_C(0xfffaf0ee));
    int found_mp = 0, found_move = 0, found_s = 0, found_h = 0;
    for (int i = 0; i < rendered_count; ++i) {
        if (!strcmp(rendered[i], "MP")) found_mp = 1;
        if (!strcmp(rendered[i], "14/19")) found_move = 1;
        if (!strcmp(rendered[i], "S1 H1")) found_s = found_h = 1;
    }
    TEST_CHECK(found_mp && found_move && found_s && found_h);

    u->kind = 0x80;
    rendered_count = 0;
    rr_sidepanel_draw_units(pixels, W, H, g, 0, 2, "Iron Guard", NULL, NULL, NULL);
    TEST_CHECK(rendered_count == 7);
    TEST_CHECK(!strcmp(rendered[5], "Hero Unit #128"));
    *u = original;
}

static void compact_unit_card_regression(realmrun_game *g)
{
    enum { W = 72, H = 120, TALL_H = 126, WIDE_W = 160 };
    uint32_t pixels[WIDE_W * TALL_H];

    rendered_count = 0;
    rr_sidepanel_draw_units(pixels, W, H, g, 0, 1, "Iron Guard", NULL, NULL, NULL);
    TEST_CHECK(rendered_count == 9);
    TEST_CHECK(!strcmp(rendered[2], "Iron Guard"));
    TEST_CHECK(!strcmp(rendered[4], "Mv: Flying"));
    TEST_CHECK(!strcmp(rendered[6], "Unit #7"));
    TEST_CHECK(!strcmp(rendered[7], "MP 4/9 S1"));
    TEST_CHECK(!strcmp(rendered[8], "H1"));

    realmrun_stack *s = &g->stacks.stacks[0];
    s->count = 3;
    s->units[1] = s->units[0];
    s->units[2] = s->units[0];
    rendered_count = 0;
    rr_sidepanel_draw_units(pixels, W, TALL_H, g, 0, 1, "Iron Guard", NULL, NULL, NULL);
    TEST_CHECK(rendered_count == 9);
    TEST_CHECK(!strcmp(rendered[6], "Unit #7"));
    TEST_CHECK(!strcmp(rendered[7], "MP 4/9"));
    TEST_CHECK(!strcmp(rendered[8], "+2 MORE"));

    s->count = 2;
    rendered_count = 0;
    rr_sidepanel_draw_units(pixels, WIDE_W, TALL_H, g, 0, 1, "Iron Guard", NULL, NULL, NULL);
    TEST_CHECK(rendered_count == 8);
    TEST_CHECK(!strcmp(rendered[4], "Units: 2"));
    TEST_CHECK(!strcmp(rendered[5], "Unit #7"));
    TEST_CHECK(!strcmp(rendered[6], "MP 4/9 STR 1 HP 1"));
    TEST_CHECK(!strcmp(rendered[7], "Unit #7 MP 4/9 S1 H1"));
    s->count = 1;
}

static void unit_card_overflow(realmrun_game *g)
{
    enum { W = 160, H = 134, AWARD_H = 150, FIT_H = 160, COUNT = 6 };
    uint32_t pixels[W * FIT_H];
    realmrun_stack *s = &g->stacks.stacks[0];
    int original_count = s->count;
    s->count = COUNT;
    for (int i = 1; i < COUNT; ++i) s->units[i] = s->units[0];

    rendered_count = 0;
    rr_sidepanel_draw_units(pixels, W, H, g, 0, 2, "Iron Guard", NULL, NULL, NULL);
    TEST_CHECK(rendered_count == 8);
    TEST_CHECK(!strcmp(rendered[4], "Units: 6"));
    TEST_CHECK(!strcmp(rendered[5], "Unit #7 MP 4/9 S1 H1"));
    TEST_CHECK(!strcmp(rendered[6], "Unit #7 MP 4/9 S1 H1"));
    TEST_CHECK(!strcmp(rendered[7], "+4 MORE"));

    /* Two shortened names and one stats row fit above the overflow indicator. */
    rendered_count = 0;
    rr_sidepanel_draw_units(pixels, W, 137, g, 0, 2, "Iron Guard", long_unit_name, NULL, NULL);
    TEST_CHECK(!strcmp(rendered[5], "Golden Griffin Guar~"));
    TEST_CHECK(!strcmp(rendered[6], "MP 4/9 STR 1 HP 1"));
    TEST_CHECK(rendered_count == 9);
    TEST_CHECK(!strcmp(rendered[7], "Golden Griffin Guar~"));
    TEST_CHECK(!strcmp(rendered[8], "+4 MORE"));

    s->count = 2;
    rendered_count = 0;
    rr_sidepanel_draw_units(pixels, W, 110, g, 0, 2, "Iron Guard", NULL, NULL, NULL);
    TEST_CHECK(rendered_count == 7);
    TEST_CHECK(!strcmp(rendered[5], "Unit #7 MP 4/9 S1 H1"));
    TEST_CHECK(!strcmp(rendered[6], "+1 MORE"));

    s->count = COUNT;
    rendered_count = 0;
    rr_sidepanel_draw_units(pixels, W, 96, g, 0, 2, "Iron Guard", NULL, NULL, NULL);
    TEST_CHECK(rendered_count == 5);
    TEST_CHECK(!strcmp(rendered[3], "Units: 6"));
    TEST_CHECK(!strcmp(rendered[2], "Tile 2,3 Move: Flying"));
    TEST_CHECK(!strcmp(rendered[4], "+6 MORE"));

    s->count = 1;
    rendered_count = 0;
    rr_sidepanel_draw_units(pixels, W, 96, g, 0, 2, "The Northern Highlanders", NULL, NULL, NULL);
    TEST_CHECK(rendered_count == 5);
    TEST_CHECK(!strcmp(rendered[4], "Unit #7 MP 4/9 S1 H1"));

    s->count = 3;
    realmrun_unit lead = s->units[0];
    s->units[0].medal_rank = 1;
    rendered_count = 0;
    rr_sidepanel_draw_units(pixels, W, AWARD_H, g, 0, 2, "Iron Guard", NULL, NULL, NULL);
    TEST_CHECK(rendered_count == 9);
    TEST_CHECK(!strcmp(rendered[4], "Units: 3"));
    TEST_CHECK(!strcmp(rendered[5], "Unit #7 Medal 1"));
    TEST_CHECK(!strcmp(rendered[6], "MP 4/9 STR 1 HP 1"));
    TEST_CHECK(!strcmp(rendered[7], "Unit #7 MP 4/9 S1 H1"));
    TEST_CHECK(!strcmp(rendered[8], "Unit #7 MP 4/9 S1 H1"));

    rendered_count = 0;
    rr_sidepanel_draw_units(pixels, W, FIT_H, g, 0, 2, "Iron Guard", NULL, NULL, NULL);
    TEST_CHECK(rendered_count == 10);
    TEST_CHECK(!strcmp(rendered[4], "Units: 3"));
    TEST_CHECK(!strcmp(rendered[5], "Unit #7 Medal 1"));
    TEST_CHECK(!strcmp(rendered[6], "MP 4/9 STR 1 HP 1"));
    TEST_CHECK(!strcmp(rendered[7], "Unit #7"));
    TEST_CHECK(!strcmp(rendered[8], "MP 4/9 STR 1 HP 1"));
    TEST_CHECK(!strcmp(rendered[9], "Unit #7 MP 4/9 S1 H1"));

    s->units[0] = lead;
    s->count = original_count;
}

static void narrow_enemy_stack_count(const realmrun_game *g)
{
    enum { W = 60, H = 200 };
    uint32_t pixels[W * H];
    rendered_count = 0;
    rr_sidepanel_draw_units(pixels, W, H, g, 0, 1, "Iron Guard", NULL, NULL, NULL);
    TEST_CHECK(rendered_count == 8);
    TEST_CHECK(!strcmp(rendered[6], "Units:"));
    TEST_CHECK(!strcmp(rendered[7], "1"));
}

static void narrow_visible_enemy_stack_regression(realmrun_game *g)
{
    enum { W = 60, MAX_H = 80 };
    uint32_t pixels[W * MAX_H];
    realmrun_stack *s = &g->stacks.stacks[0];
    realmrun_stack original = *s;
    s->x = 12;
    s->y = 34;
    s->count = 4;
    realmrun_fog_reveal(&g->fog, 1, s->x, s->y, 0);

    const int heights[] = {80, 68};
    for (size_t h = 0; h < sizeof heights / sizeof heights[0]; ++h) {
        rendered_count = 0;
        rr_sidepanel_draw_units(pixels, W, heights[h], g, 0, 1,
                                "Iron Guard", NULL, NULL, NULL);
        int found_units = 0, found_tile = 0;
        for (int i = 0; i < rendered_count; ++i) {
            if (!strcmp(rendered[i], "Units: 4")) found_units = 1;
            if (!strcmp(rendered[i], "@12,34")) found_tile = 1;
            if (strstr(rendered[i], "Units: 4") || strstr(rendered[i], "@12,34"))
                TEST_CHECK(!strchr(rendered[i], '~'));
        }
        TEST_CHECK(found_units);
        if (heights[h] == 80)
            TEST_CHECK(found_tile);
        else
            TEST_CHECK(!found_tile);
    }

    s->count = 12;
    rendered_count = 0;
    rr_sidepanel_draw_units(pixels, W, 80, g, 0, 1,
                            "Iron Guard", NULL, NULL, NULL);
    int found_twelve = 0;
    for (int i = 0; i < rendered_count; ++i) {
        if (!strcmp(rendered[i], "Unit:12") || !strcmp(rendered[i], "Units: 12"))
            found_twelve = 1;
        if (strstr(rendered[i], "Unit:12") || strstr(rendered[i], "Units: 12"))
            TEST_CHECK(!strchr(rendered[i], '~'));
    }
    TEST_CHECK(found_twelve);
    *s = original;
}

static void narrow_faction_name(const realmrun_game *g)
{
    enum { W = 72, H = 240 };
    uint32_t pixels[W * H];
    const char *name = "The Northern Iron Alliance";
    const char *rows[] = {"The", "Northern", "Iron", "Alliance"};
    for (int selected = -1; selected <= 0; ++selected) {
        int first_row = selected < 0 ? 5 : 2;
        int row_count = (int)(sizeof rows / sizeof rows[0]);
        rendered_count = 0;
        rr_sidepanel_draw_units(pixels, W, H, g, selected, 2, name, NULL, NULL, NULL);
        TEST_CHECK(rendered_count >= first_row + row_count);
        for (int i = 0; i < row_count; ++i)
            TEST_CHECK(!strcmp(rendered[first_row + i], rows[i]));
    }
}

static void stack_visibility(realmrun_game *g)
{
    realmrun_err err = realmrun_fog_init(&g->fog, g->side_count, 64, 64);
    TEST_CHECK(err == REALMRUN_OK);
    realmrun_stack *s = &g->stacks.stacks[0];
    s->used = 1;
    s->side = 2;
    s->x = 2;
    s->y = 3;
    s->count = 1;
    s->move_type = REALMRUN_MOVE_FLYING;
    s->units[0] = (realmrun_unit){.kind = 7, .move_points = 4, .move_max = 9};
    g->current = 2;

    narrow_faction_name(g);
    short_unit_card_regression(g);
    unit_card_overflow(g);
    check_stack_panel(g, 2, 1, 1);
    check_stack_panel(g, -1, 1, 1);
    check_stack_panel(g, -2, 0, 0);
    check_stack_panel(g, 1, 0, 0);
    uint32_t hidden_pixels[50 * 120];
    rendered_count = 0;
    rr_sidepanel_draw_units(hidden_pixels, 50, 120, g, 0, 1, NULL, NULL, NULL, NULL);
    TEST_CHECK(rendered_count == 4);
    TEST_CHECK(!strcmp(rendered[2], "Hidden") && !strcmp(rendered[3], "stack"));
    for (int i = 2; i < rendered_count; ++i) TEST_CHECK(!strchr(rendered[i], '~'));
    check_stack_panel(g, REALMRUN_GAME_MAX_SIDES, 0, 0);
    realmrun_fog_reveal(&g->fog, 1, s->x, s->y, 0);
    check_stack_panel(g, 1, 1, 0);
    narrow_visible_enemy_stack_regression(g);
    narrow_enemy_stack_count(g);
    s->ench_mask = REALMRUN_ENCH_INVISIBLE;
    check_stack_panel(g, 1, 0, 0);
    check_stack_panel(g, -1, 1, 1);
    check_stack_panel(g, -2, 0, 0);
    s->ench_mask = 0;
    realmrun_fog_begin_turn(&g->fog, 1);
    TEST_CHECK(realmrun_fog_explored(&g->fog, 1, s->x, s->y));
    check_stack_panel(g, 1, 0, 0);
    realmrun_fog_share(&g->fog, 1, 2);
    check_stack_panel(g, 1, 1, 1);
    compact_unit_card_regression(g);
    realmrun_fog_free(&g->fog);
}

static void setup_panel_draw(void)
{
    enum { H = 240, GUARD = 16 };
    const uint32_t canary = 0x1234abcdu;
    const int widths[] = {120, 72, 82, 83, 84};
    for (size_t i = 0; i < sizeof widths / sizeof widths[0]; ++i) {
        int w = widths[i], count = w * H;
        uint32_t *mem = malloc((count + 2 * GUARD) * sizeof *mem);
        TEST_CHECK(mem);
        for (int is_right = 0; is_right < 2; ++is_right) {
            for (int j = 0; j < count + 2 * GUARD; ++j) mem[j] = canary;
            rendered_count = 0;
            rr_sidepanel_draw_setup(mem + GUARD, w, H, is_right, "Sharp", "v1.11.0");
            for (int j = 0; j < GUARD; ++j) {
                TEST_CHECK(mem[j] == canary);
                TEST_CHECK(mem[GUARD + count + j] == canary);
            }
            for (int j = 0; j < count; ++j) TEST_CHECK(mem[GUARD + j] != canary);

            TEST_CHECK(rendered_count >= 4);
            if (is_right) {
                TEST_CHECK(!strcmp(rendered[0], "DISPLAY"));
                TEST_CHECK(!strcmp(rendered[1], "Filter:"));
                TEST_CHECK(!strcmp(rendered[2], "Sharp"));
                if (w == 72) {
                    int found_on = 0;
                    for (int j = 0; j < rendered_count; ++j)
                        if (strstr(rendered[j], "ON")) found_on = 1;
                    TEST_CHECK(found_on);
                }
            } else if (w < 84) {
                TEST_CHECK(!strcmp(rendered[0], "WARLORDS"));
                TEST_CHECK(!strcmp(rendered[1], "III"));
                TEST_CHECK(!strcmp(rendered[2], "realmrun"));
                TEST_CHECK(!strcmp(rendered[3], "v1.11.0"));
            } else {
                TEST_CHECK(!strcmp(rendered[0], "WARLORDS III"));
                TEST_CHECK(!strcmp(rendered[1], w == 84 ? "realmrun" : "realmrun v1.11.0"));
            }
        }
        free(mem);
    }
}

static void narrow_controls(void)
{
    enum { H = 240, MAX_W = 76 };
    uint32_t pixels[MAX_W * H];
    const int widths[] = {60, 50, 56, 64, 72, MAX_W};
    for (size_t i = 0; i < sizeof widths / sizeof widths[0]; ++i) {
        int w = widths[i];
        for (int setup = 0; setup < 2; ++setup) {
            rendered_count = 0;
            if (setup)
                rr_sidepanel_draw_setup(pixels, w, H, 0, "Sharp", "v1.11.0");
            else
                rr_sidepanel_draw_units(pixels, w, H, NULL, -1, -1, NULL, NULL, NULL, NULL);

            if (w == 50) {
                if (setup) {
                    TEST_CHECK(rendered_count == 9);
                    for (int j = 2; j < rendered_count; ++j)
                        TEST_CHECK(!strchr(rendered[j], '~'));
                    const char *body[] = {"realmr", "un", "v1.11.", "0", "64-bit", "SDL2", "Port"};
                    for (int j = 0; j < 7; ++j) TEST_CHECK(!strcmp(rendered[j + 2], body[j]));
                } else {
                    TEST_CHECK(rendered_count == 4);
                }
                continue;
            }

            const char *mode_shortcut = setup ? "F11" : "F10";
            const char *mode_action = setup ? "Full" : (w == 56 ? "Opt" : "Opts");
            if (w >= 76)
                mode_action = setup ? "Fullscreen" : "Options";
            else if (w >= 64) {
                mode_shortcut = setup ? "F11 Full" : "F10 Opts";
                mode_action = NULL;
            }
            const char *last_control = setup ? "Esc" : "Spc";
            const char *last_action = setup ? "Quit" : "Turn";
            if (w >= 72) {
                last_control = setup ? "Esc" : "Space End";
                last_action = setup ? "Back/Quit" : "Turn";
            } else if (w >= 64) {
                last_control = setup ? "Esc Quit" : "Spc Turn";
                last_action = NULL;
            }
            const char *rows[] = {
                w < 64 ? "KEYS" : "CONTROLS",
                w < 72 ? "S+F11" : "Shift+F11", "Filter",
                w < 72 ? "S+F12" : "Shift+F12", "Panels",
                mode_shortcut, mode_action, last_control, last_action,
            };
            int actual = rendered_count;
            for (size_t row = sizeof rows / sizeof rows[0]; row > 0; --row) {
                if (!rows[row - 1]) continue;
                TEST_CHECK(actual > 0);
                TEST_CHECK(!strcmp(rendered[--actual], rows[row - 1]));
            }
        }
    }

    rendered_count = 0;
    rr_sidepanel_draw_setup(pixels, 50, H, 1, "Linear Smooth", "v1.11.0");
    TEST_CHECK(rendered_count == 8);
    for (int j = 1; j < 8; ++j) TEST_CHECK(!strchr(rendered[j], '~'));
    const char *body[] = {"Mode:", "Linear", "Smooth", "Panels", "ON", "4:3:", "Off"};
    for (int j = 0; j < 7; ++j) TEST_CHECK(!strcmp(rendered[j + 1], body[j]));
}


static void curved_seam_and_roundtrip(void)
{
    int init_ok;
    rr_rect frame = {0, 0, 1920, 1080};
    rr_curved_mesh dirty;
    memset(&dirty, 0xA5, sizeof dirty);
    dirty.frame = frame;
    TEST_CHECK(rr_curved_mesh_init(&dirty, &frame) == 1);
    float projected_x, projected_y;
    rr_curved_project(-1.0f, -1.0f, &frame, &projected_x, &projected_y, NULL);
    TEST_CHECK(fabsf(dirty.x[0][0] - projected_x) < 1e-4f &&
           fabsf(dirty.y[0][0] - projected_y) < 1e-4f);
    TEST_CHECK(rr_curved_unproject_mesh(&dirty, 960, 540, NULL, NULL) == 1);
    rr_rect split_cases[] = {{240, 0, 1440, 1080}, {320, 60, 1280, 960}};
    for (int k = 0; k < 2; ++k) {
        rr_rect split = split_cases[k];
        rr_curved_mesh sm;
        init_ok = rr_curved_mesh_init_split(&sm, &frame, &split); TEST_CHECK(init_ok);
        TEST_CHECK(sm.split_c0 > 0 && sm.split_c0 < sm.split_c1 && sm.split_c1 < sm.cols);
        TEST_CHECK(sm.split_r0 < sm.split_r1);
        if (k == 1) TEST_CHECK(sm.split_r0 > 0 && sm.split_r1 < sm.rows);
        double u0 = 2.0 * split.x / frame.w - 1.0;
        double u1 = 2.0 * (split.x + split.w) / frame.w - 1.0;
        double v0 = 2.0 * split.y / frame.h - 1.0;
        double v1 = 2.0 * (split.y + split.h) / frame.h - 1.0;
        TEST_CHECK(fabs(sm.u[sm.split_c0] - u0) < 1e-6);
        TEST_CHECK(fabs(sm.u[sm.split_c1] - u1) < 1e-6);
        TEST_CHECK(fabs(sm.v[sm.split_r0] - v0) < 1e-6);
        TEST_CHECK(fabs(sm.v[sm.split_r1] - v1) < 1e-6);
        {
            for (int r = 0; r <= sm.rows; ++r) {
                for (int c = 0; c <= sm.cols; ++c) {
                    if (r == sm.rows || c == sm.cols) continue;
                    float x00 = sm.x[r][c], y00 = sm.y[r][c];
                    float x01 = sm.x[r][c + 1], y01 = sm.y[r][c + 1];
                    float x10 = sm.x[r + 1][c], y10 = sm.y[r + 1][c];
                    float x11 = sm.x[r + 1][c + 1], y11 = sm.y[r + 1][c + 1];
                    float det0 = (x01 - x00) * (y10 - y00) - (x10 - x00) * (y01 - y00);
                    float det1 = (x11 - x01) * (y10 - y01) - (x10 - x01) * (y11 - y01);
                    TEST_CHECK(det0 > 0.0f && det1 > 0.0f);
                }
            }
            for (int row = 1; row < 20; ++row) {
                for (int col = 1; col < 20; ++col) {
                    float u = -1.0f + 2.0f * col / 20.0f;
                    float v = -1.0f + 2.0f * row / 20.0f;
                    float x, y, u2, v2;
                    rr_curved_project(u, v, &frame, &x, &y, NULL);
                    TEST_CHECK(rr_curved_unproject_mesh(&sm, (int)roundf(x), (int)roundf(y), &u2, &v2));
                    TEST_CHECK(fabsf(u2 - u) < 0.004f && fabsf(v2 - v) < 0.004f);
                }
            }
        }
    }
    rr_rect small_rects[] = {{0, 0, 20, 16}, {0, 0, 2, 2}};
    for (int k = 0; k < 2; ++k) {
        rr_curved_mesh sm;
        init_ok = rr_curved_mesh_init_split(&sm, &small_rects[k], NULL); TEST_CHECK(init_ok);
        TEST_CHECK(sm.cols <= RR_CRT_MESH_COLS && sm.rows <= RR_CRT_MESH_ROWS);
        for (int r = 0; r <= sm.rows; ++r) {
            for (int c = 0; c <= sm.cols; ++c) {
                if (r == sm.rows || c == sm.cols) continue;
                float x00 = sm.x[r][c], y00 = sm.y[r][c];
                float x01 = sm.x[r][c + 1], y01 = sm.y[r][c + 1];
                float x10 = sm.x[r + 1][c], y10 = sm.y[r + 1][c];
                float x11 = sm.x[r + 1][c + 1], y11 = sm.y[r + 1][c + 1];
                float det0 = (x01 - x00) * (y10 - y00) - (x10 - x00) * (y01 - y00);
                float det1 = (x11 - x01) * (y10 - y01) - (x10 - x01) * (y11 - y01);
                TEST_CHECK(det0 > 0.0f && det1 > 0.0f);
            }
        }
    }
    rr_rect one_px = {960, 0, 1, 1080};
    rr_curved_mesh one_m = {0};
    init_ok = rr_curved_mesh_init_split(&one_m, &frame, &one_px); TEST_CHECK(init_ok);
    TEST_CHECK(one_m.split_c0 < one_m.split_c1);
    rr_rect wide = {0, 0, 2000001, 1080};
    rr_rect wide_split = {1, 0, 1, 1080};
    rr_curved_mesh wide_m;
    for (int i = 0; i < 2; ++i) {
        wide_split.x = i == 0 ? 1 : 1000000;
        init_ok = rr_curved_mesh_init_split(&wide_m, &wide, &wide_split); TEST_CHECK(init_ok);
        TEST_CHECK(wide_m.split_c0 < wide_m.split_c1);
        for (int r = 0; r < wide_m.rows; ++r) {
            for (int c = 0; c < wide_m.cols; ++c) {
                float x00 = wide_m.x[r][c], y00 = wide_m.y[r][c];
                float x01 = wide_m.x[r][c + 1], y01 = wide_m.y[r][c + 1];
                float x10 = wide_m.x[r + 1][c], y10 = wide_m.y[r + 1][c];
                float x11 = wide_m.x[r + 1][c + 1], y11 = wide_m.y[r + 1][c + 1];
                float det0 = (x01 - x00) * (y10 - y00) - (x10 - x00) * (y01 - y00);
                float det1 = (x11 - x01) * (y10 - y01) - (x10 - x01) * (y11 - y01);
                TEST_CHECK(det0 > 0.0f && det1 > 0.0f);
            }
        }
    }
    rr_rect ultra = {0, 0, 134217728, 1080};
    rr_rect ultra_split = {67108865, 0, 1, 1080};
    rr_curved_mesh ultra_m;
    init_ok = rr_curved_mesh_init_split(&ultra_m, &ultra, &ultra_split);
    TEST_CHECK(init_ok == 0 && ultra_m.cols == 0 && ultra_m.rows == 0);
    for (int r = 0; r < one_m.rows; ++r) {
        for (int c = 0; c < one_m.cols; ++c) {
            float x00 = one_m.x[r][c], y00 = one_m.y[r][c];
            float x01 = one_m.x[r][c + 1], y01 = one_m.y[r][c + 1];
            float x10 = one_m.x[r + 1][c], y10 = one_m.y[r + 1][c];
            float x11 = one_m.x[r + 1][c + 1], y11 = one_m.y[r + 1][c + 1];
            float det0 = (x01 - x00) * (y10 - y00) - (x10 - x00) * (y01 - y00);
            float det1 = (x11 - x01) * (y10 - y01) - (x10 - x01) * (y11 - y01);
            TEST_CHECK(det0 > 0.0f && det1 > 0.0f);
        }
    }
    rr_rect odd = {0, 0, 1920, 1084}, odd_split = {240, 1, 1440, 1082};
    rr_curved_mesh odd_m;
    init_ok = rr_curved_mesh_init_split(&odd_m, &odd, &odd_split); TEST_CHECK(init_ok);
    TEST_CHECK(odd_m.split_r0 == 1 && odd_m.split_r1 == odd_m.rows - 1);
    for (int r = 0; r < odd_m.rows; ++r) {
        for (int c = 0; c < odd_m.cols; ++c) {
            float x00 = odd_m.x[r][c], y00 = odd_m.y[r][c];
            float x01 = odd_m.x[r][c + 1], y01 = odd_m.y[r][c + 1];
            float x10 = odd_m.x[r + 1][c], y10 = odd_m.y[r + 1][c];
            float x11 = odd_m.x[r + 1][c + 1], y11 = odd_m.y[r + 1][c + 1];
            float det0 = (x01 - x00) * (y10 - y00) - (x10 - x00) * (y01 - y00);
            float det1 = (x11 - x01) * (y10 - y01) - (x10 - x01) * (y11 - y01);
            TEST_CHECK(det0 > 0.0f && det1 > 0.0f);
        }
    }
    rr_rect off_frame = {0, 0, 1920, 1080}, off_split = {241, 0, 1438, 1080};
    rr_curved_mesh off_m;
    init_ok = rr_curved_mesh_init_split(&off_m, &off_frame, &off_split); TEST_CHECK(init_ok);
    TEST_CHECK(fabs(off_m.u[off_m.split_c0] - (2.0 * 241.0 / 1920.0 - 1.0)) < 1e-6);
    TEST_CHECK(fabs(off_m.u[off_m.split_c1] - (2.0 * 1679.0 / 1920.0 - 1.0)) < 1e-6);
    for (int r = 0; r < off_m.rows; ++r) {
        for (int c = 0; c < off_m.cols; ++c) {
            float x00 = off_m.x[r][c], y00 = off_m.y[r][c];
            float x01 = off_m.x[r][c + 1], y01 = off_m.y[r][c + 1];
            float x10 = off_m.x[r + 1][c], y10 = off_m.y[r + 1][c];
            float x11 = off_m.x[r + 1][c + 1], y11 = off_m.y[r + 1][c + 1];
            float det0 = (x01 - x00) * (y10 - y00) - (x10 - x00) * (y01 - y00);
            float det1 = (x11 - x01) * (y10 - y01) - (x10 - x01) * (y11 - y01);
            TEST_CHECK(det0 > 0.0f && det1 > 0.0f);
        }
    }
    rr_rect thin = {33554432, 0, 1, 100};
    rr_curved_mesh thin_m = {0};
    TEST_CHECK(rr_curved_mesh_init(&thin_m, &thin) == 1);
    for (int row = 0; row <= RR_CRT_MESH_ROWS; ++row) {
        for (int col = 0; col <= RR_CRT_MESH_COLS; ++col) {
            float mx = thin_m.x[row][col], my = thin_m.y[row][col];
            TEST_CHECK(mx >= 0.0f && mx <= (float)thin.w && my >= 0.0f && my <= (float)thin.h);
        }
    }
    TEST_CHECK(rr_curved_unproject_mesh(&thin_m, thin.x, 50, NULL, NULL) == 1);
    for (int sx = -1; sx <= 1; sx += 2) {
        for (int sy = -1; sy <= 1; sy += 2) {
            float x, y;
            rr_curved_project((float)sx, (float)sy, &frame, &x, &y, NULL);
            float inset_x = frame.w * 0.5f * RR_CRT_CURVATURE;
            float inset_y = frame.h * 0.5f * RR_CRT_CURVATURE;
            TEST_CHECK(fabsf(x - (sx < 0 ? inset_x : frame.w - inset_x)) < 1e-4f);
            TEST_CHECK(fabsf(y - (sy < 0 ? inset_y : frame.h - inset_y)) < 1e-4f);
        }
    }
    rr_rect frames[] = {{0, 0, 1920, 1080}, {0, 0, 1280, 960}};
    for (int f = 0; f < 2; ++f) {
        for (int row = 1; row < 20; ++row) {
            for (int col = 1; col < 20; ++col) {
                float u = -1.0f + 2.0f * col / 20.0f;
                float v = -1.0f + 2.0f * row / 20.0f;
                float x, y, u2, v2;
                rr_curved_project(u, v, &frames[f], &x, &y, NULL);
                TEST_CHECK(rr_curved_unproject((int)roundf(x), (int)roundf(y), &frames[f], &u2, &v2) == 1);
                TEST_CHECK(fabsf(u2 - u) < 0.004f && fabsf(v2 - v) < 0.004f);
                TEST_CHECK(rr_curved_unproject_exact((int)floorf(x), (int)floorf(y), &frames[f], &u2, &v2) == 1);
                TEST_CHECK(fabsf(u2 - u) < 0.002f && fabsf(v2 - v) < 0.002f);
            }
        }
    }
    float u, v, x = 1.0f, y = 1.0f;
    uint8_t shade = 0;
    TEST_CHECK(rr_curved_unproject(120, 540, &frame, &u, &v) == 1);
    TEST_CHECK(frame.x + (u + 1.0f) * 0.5f * frame.w < 240.0f);
    TEST_CHECK(rr_curved_unproject(4, 4, &frame, &u, &v) == 0);
    TEST_CHECK(rr_curved_unproject_exact(4, 4, &frame, &u, &v) == 0);
    rr_rect big = {0, 0, 60000, 60000};
    rr_curved_project(FLT_MAX, FLT_MAX, &big, &x, &y, &shade);
    TEST_CHECK(isfinite(x) && isfinite(y));
    rr_curved_project(0.0f, FLT_MAX, &big, &x, &y, &shade);
    TEST_CHECK(isfinite(x) && isfinite(y));
    rr_curved_mesh big_m = {0};
    TEST_CHECK(rr_curved_mesh_init(&big_m, &big) == 1);
    float x0 = big_m.x[0][0] + big.x, y0 = big_m.y[0][0] + big.y;
    float x1 = big_m.x[0][1] + big.x, y1 = big_m.y[0][1] + big.y;
    int px = (int)floorf(0.5f * (x0 + x1));
    float chord_y = y0 + ((px + 0.5f - x0) / (x1 - x0)) * (y1 - y0);
    int py = (int)floorf(chord_y);
    if (py + 0.5f >= chord_y) --py;
    float edge_u = ((px + 0.5f) / (0.5f * big.w) - 1.0f) / (1.0f - RR_CRT_CURVATURE);
    float smooth_y;
    rr_curved_project(edge_u, -1.0f, &big, NULL, &smooth_y, NULL);
    TEST_CHECK(smooth_y < py + 0.5f && py + 0.5f < chord_y);
    TEST_CHECK(rr_curved_unproject(px, py, &big, &u, &v) == 0);
    rr_curved_project(NAN, 0.0f, &frame, &x, &y, &shade);
    TEST_CHECK(x == 0.0f && y == 0.0f && shade == 255);
    rr_curved_project(1e30f, 0.0f, &frame, &x, &y, &shade);
    TEST_CHECK(shade == 0);
    frame = (rr_rect){0, 0, 0, 0};
    TEST_CHECK(rr_curved_unproject(0, 0, &frame, &u, &v) == 0);
    TEST_CHECK(rr_curved_unproject_exact(0, 0, &frame, &u, &v) == 0);
    TEST_CHECK(u == 0.0f && v == 0.0f);
    rr_curved_project(0.0f, 0.0f, &frame, &x, &y, &shade);
    TEST_CHECK(x == 0.0f && y == 0.0f && shade == 255);
}
int main(void)
{
    realmrun_game *g = calloc(1, sizeof *g);
    rr_protocol *p = calloc(1, sizeof *p);
    TEST_CHECK(g && p);
    curved_seam_and_roundtrip();
    layout();
    protocol(g, p);
    protocol_visibility(g, p);
    protocol_round_header(g, p);
    wrap_test(p);
    no_stack_without_game();
    treasury_visibility(g);
    stack_visibility(g);
    g->stacks.stacks[0].used = 1;
    g->stacks.stacks[0].side = 1;
    g->stacks.stacks[0].count = 1;
    g->stacks.stacks[0].units[0].kind = 1;
    draw(g, p, 160);
    draw(g, p, 72);
    setup_panel_draw();
    narrow_controls();
    free(p);
    free(g);
    puts("test_sidepanel: OK");
    return 0;
}
