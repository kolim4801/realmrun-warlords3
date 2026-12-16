#include "platform/sidepanel.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
    assert(err == REALMRUN_OK);
}

static void layout(void)
{
    rr_rect l, r;
    int scale;
    int shown = rr_sidepanel_layout(640, 480, 0, 0, 640, 480, &l, &r, &scale);
    assert(!shown);
    shown = rr_sidepanel_layout(1024, 768, 0, 0, 1024, 768, &l, &r, &scale);
    assert(!shown);
    shown = rr_sidepanel_layout(1920, 1080, 240, 0, 1440, 1080, &l, &r, &scale);
    assert(shown);
    assert(scale == 2 && l.w == 240 && r.x == 1680 && r.w == 240);
    shown = rr_sidepanel_layout(1280, 720, 160, 0, 960, 720, &l, &r, &scale);
    assert(shown);
    assert(scale == 1 && l.w == 160 && r.x == 1120 && r.w == 160);
    shown = rr_sidepanel_layout(640, 360, 80, 0, 480, 360, &l, &r, &scale);
    assert(shown == 1);
    assert(scale == 1 && l.w == 80 && r.x == 560 && r.w == 80);
}

static void protocol(realmrun_game *g, rr_protocol *p)
{
    rr_protocol_reset(p);
    for (int i = 0; i < 60; ++i) rr_protocol_add(p, 1, "Line %d", i);
    assert(p->count == 48);
    assert(!strcmp(newest(p), "Line 59"));
    assert(!strcmp(p->text[p->head], "Line 12"));
    rr_protocol_reset(p);
    g->side_count = 4;
    for (int i = 1; i < g->side_count; ++i) g->sides[i].active = 1;
    g->cities.count = 1;
    strcpy(g->cities.cities[0].name, "Oak");
    capture(g, 1);
    rr_protocol_observe(p, g, NULL, -1);
    assert(p->primed && p->count == 0 && p->last_conquest_seq == 1);
    g->turn = 1;
    rr_protocol_observe(p, g, NULL, -1);
    assert(p->count == 1 && !strcmp(newest(p), "Turn 1"));
    capture(g, 2);
    capture(g, 1);
    rr_protocol_observe(p, g, NULL, -1);
    assert(p->count == 3 && !strcmp(p->text[1], "Oak -> Side 2"));
    assert(!strcmp(newest(p), "Oak -> Side 1"));
    rr_protocol_observe(p, g, NULL, -1);
    assert(p->count == 3);
    g->current = 1;
    rr_protocol_observe(p, g, NULL, -1);
    assert(!strcmp(newest(p), "Side 1 turn"));
    g->stacks.stacks[0].used = 1;
    g->stacks.stacks[0].side = 1;
    rr_protocol_observe(p, g, NULL, -1);
    g->stacks.stacks[0].used = 0;
    rr_protocol_observe(p, g, NULL, -1);
    assert(!strcmp(newest(p), "Side 1 -1 stacks"));

    int start = p->head;
    for (int i = 0; i < REALMRUN_GAME_CONQUESTS_MAX + 2; ++i)
        capture(g, 2 + i % 2);
    rr_protocol_observe(p, g, NULL, -1);
    assert(p->head == start + REALMRUN_GAME_CONQUESTS_MAX);
    for (int i = 0; i < REALMRUN_GAME_CONQUESTS_MAX; ++i)
        assert(!strcmp(p->text[start + i], i % 2 ? "Oak -> Side 3" : "Oak -> Side 2"));
}

static void protocol_visibility(realmrun_game *g, rr_protocol *p)
{
    rr_protocol_reset(p);
    g->side_count = 4;
    realmrun_err err = realmrun_fog_init(&g->fog, g->side_count, 4, 4);
    assert(err == REALMRUN_OK);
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

    capture(g, 3);
    g->stacks.stacks[1].used = 0;
    rr_protocol_observe(p, g, NULL, 1);
    assert(p->count == 0 && p->last_conquest_seq == g->conquest_seq);
    realmrun_fog_reveal(&g->fog, 1, city->x, city->y, 0);
    assert(realmrun_fog_visible(&g->fog, 1, city->x, city->y));
    rr_protocol_observe(p, g, NULL, 1);
    assert(p->count == 0);

    capture(g, 2);
    rr_protocol_observe(p, g, NULL, 1);
    assert(p->count == 1 && !strcmp(newest(p), "Oak -> Side 2"));
    realmrun_fog_begin_turn(&g->fog, 1);
    capture(g, 1);
    rr_protocol_observe(p, g, NULL, 1);
    assert(p->count == 2 && !strcmp(newest(p), "Oak -> Side 1"));
    capture(g, 3);
    rr_protocol_observe(p, g, NULL, 1);
    assert(p->count == 3 && !strcmp(newest(p), "Oak -> Side 3"));
    g->stacks.stacks[0].used = 0;
    rr_protocol_observe(p, g, NULL, 1);
    assert(p->count == 4 && !strcmp(newest(p), "Side 1 -1 stacks"));

    g->current = 2;
    rr_protocol_observe(p, g, NULL, 2);
    assert(p->count == 1 && !strcmp(newest(p), "Side 2 turn"));
    realmrun_fog_free(&g->fog);
}

static void wrap_test(rr_protocol *p)
{
    uint32_t pixels[72 * 80];
    rr_protocol_reset(p);
    rr_protocol_add(p, 1, "old entry");
    rr_protocol_add(p, 1, "Storm Giants begin turn");
    rendered_count = 0;
    rr_sidepanel_draw_protocol(pixels, 72, 80, p, NULL);
    assert(rendered_count == 5);
    assert(!strcmp(rendered[1], "Storm"));
    assert(!strcmp(rendered[2], "  Giants"));
    assert(!strcmp(rendered[3], "  begin"));
    assert(!strcmp(rendered[4], "  turn"));
}

static void draw(realmrun_game *g, const rr_protocol *p, int w)
{
    enum { H = 240, GUARD = 16 };
    const uint32_t canary = 0x1234abcdu;
    int count = w * H;
    uint32_t *mem = malloc((count + 2 * GUARD) * sizeof *mem);
    assert(mem);
    for (int mode = 0; mode < 3; ++mode) {
        for (int i = 0; i < count + 2 * GUARD; ++i) mem[i] = canary;
        if (mode == 0) rr_sidepanel_draw_protocol(mem + GUARD, w, H, p, NULL);
        else rr_sidepanel_draw_units(mem + GUARD, w, H, g, mode == 1 ? -1 : 0,
                                     -1, NULL, NULL, NULL, NULL);
        for (int i = 0; i < GUARD; ++i) {
            assert(mem[i] == canary);
            assert(mem[GUARD + count + i] == canary);
        }
        int changed = 0;
        for (int i = 0; i < count; ++i) changed |= mem[GUARD + i] != canary;
        assert(changed);
    }
    free(mem);
}

static void treasury_visibility(realmrun_game *g)
{
    enum { W = 160, H = 120 };
    uint32_t pixels[W * H];
    g->current = 2;
    g->sides[2].treasury = 4321;
    const int viewers[] = {2, 1, -1, REALMRUN_GAME_MAX_SIDES};
    for (size_t i = 0; i < sizeof viewers / sizeof viewers[0]; ++i) {
        rendered_count = 0;
        rr_sidepanel_draw_units(pixels, W, H, g, -1, viewers[i], NULL, NULL, NULL, NULL);
        int shown = 0;
        for (int j = 0; j < rendered_count; ++j)
            shown |= !strcmp(rendered[j], "Gold: 4321");
        assert(shown == (viewers[i] == 2 || viewers[i] == -1));
    }
}

static void check_stack_panel(realmrun_game *g, int viewer, int visible, int full)
{
    enum { W = 160, H = 150 };
    uint32_t pixels[W * H];
    rendered_count = 0;
    rr_sidepanel_draw_units(pixels, W, H, g, 0, viewer, "Iron Guard", NULL, NULL, NULL);
    assert(!strcmp(rendered[0], "UNIT INFORMATION"));
    if (!visible) {
        assert(rendered_count == 2);
        assert(!strcmp(rendered[1], "Unknown stack"));
        return;
    }

    assert(rendered_count == (full ? 7 : 4));
    assert(!strcmp(rendered[1], "Iron Guard"));
    assert(!strcmp(rendered[2], "Tile 2,3"));
    assert(!strcmp(rendered[full ? 4 : 3], "Units: 1"));
    if (full) {
        assert(!strcmp(rendered[3], "Move: Flying"));
        assert(!strcmp(rendered[5], "Unit #7"));
        assert(!strcmp(rendered[6], "MP 4/9"));
    }
}

static void stack_visibility(realmrun_game *g)
{
    realmrun_err err = realmrun_fog_init(&g->fog, g->side_count, 4, 4);
    assert(err == REALMRUN_OK);
    realmrun_stack *s = &g->stacks.stacks[0];
    s->used = 1;
    s->side = 2;
    s->x = 2;
    s->y = 3;
    s->count = 1;
    s->move_type = REALMRUN_MOVE_FLYING;
    s->units[0] = (realmrun_unit){.kind = 7, .move_points = 4, .move_max = 9};
    g->current = 2;

    check_stack_panel(g, 2, 1, 1);
    check_stack_panel(g, -2, 1, 1);
    check_stack_panel(g, 1, 0, 0);
    check_stack_panel(g, REALMRUN_GAME_MAX_SIDES, 0, 0);
    realmrun_fog_reveal(&g->fog, 1, s->x, s->y, 0);
    check_stack_panel(g, 1, 1, 0);
    s->ench_mask = REALMRUN_ENCH_INVISIBLE;
    check_stack_panel(g, 1, 0, 0);
    s->ench_mask = 0;
    realmrun_fog_begin_turn(&g->fog, 1);
    assert(realmrun_fog_explored(&g->fog, 1, s->x, s->y));
    check_stack_panel(g, 1, 0, 0);
    realmrun_fog_share(&g->fog, 1, 2);
    check_stack_panel(g, 1, 1, 1);
    realmrun_fog_free(&g->fog);
}

int main(void)
{
    realmrun_game *g = calloc(1, sizeof *g);
    rr_protocol *p = calloc(1, sizeof *p);
    assert(g && p);
    layout();
    protocol(g, p);
    protocol_visibility(g, p);
    wrap_test(p);
    treasury_visibility(g);
    stack_visibility(g);
    g->stacks.stacks[0].used = 1;
    g->stacks.stacks[0].side = 1;
    g->stacks.stacks[0].count = 1;
    g->stacks.stacks[0].units[0].kind = 1;
    draw(g, p, 160);
    draw(g, p, 72);
    free(p);
    free(g);
    puts("test_sidepanel: OK");
    return 0;
}
