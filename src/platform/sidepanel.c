#include "sidepanel.h"
#include "../ui/hud.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int valid(int side) { return side >= 0 && side < REALMRUN_GAME_MAX_SIDES; }

static const char *label(int side, const char *const *names, char buf[32])
{
    if (!valid(side)) return "Unknown";
    if (names && names[side] && *names[side]) return names[side];
    if (!side) return "Neutral";
    snprintf(buf, 32, "Side %d", side);
    return buf;
}

void rr_protocol_reset(rr_protocol *p)
{
    if (p) memset(p, 0, sizeof *p);
}

void rr_protocol_add(rr_protocol *p, int side, const char *fmt, ...)
{
    if (!p || !fmt) return;
    char *line = p->text[p->head];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, RR_PROTO_COLS, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if (n >= RR_PROTO_COLS) line[RR_PROTO_COLS - 2] = '~';
    p->side[p->head] = valid(side) ? side : UINT8_MAX;
    p->head = (p->head + 1) % RR_PROTO_LINES;
    if (p->count < RR_PROTO_LINES) ++p->count;
    ++p->generation;
}

void rr_protocol_observe(rr_protocol *p, const realmrun_game *g, const char *const *names,
                         int viewer_side)
{
    if (!p || !g) return;
    if (p->primed && viewer_side != p->last_viewer) {
        /* Keep the snapshot for detecting changes, but drop the previous viewer's log. */
        p->head = p->count = 0;
        ++p->generation;
    }
    int live[REALMRUN_GAME_MAX_SIDES] = {0};
    char buf[32];
    if (p->primed && g->turn != p->last_turn)
        rr_protocol_add(p, -1, "Turn %d", g->turn);
    if (p->primed && g->current != p->last_current && valid(g->current))
        rr_protocol_add(p, g->current, "%s turn", label(g->current, names, buf));

    int pending = p->primed ? g->conquest_seq - p->last_conquest_seq : 0;
    if (pending > REALMRUN_GAME_CONQUESTS_MAX)
        pending = REALMRUN_GAME_CONQUESTS_MAX;
    for (int offset = pending; offset > 0; --offset) {
        int slot = (g->conquest_head + REALMRUN_GAME_CONQUESTS_MAX - offset) %
                   REALMRUN_GAME_CONQUESTS_MAX;
        const realmrun_conquest *entry = &g->conquests[slot];
        const realmrun_city *c = realmrun_city_at_const(&g->cities, entry->city_index);
        if (c && (viewer_side < 0 || viewer_side == entry->prev_owner ||
                  viewer_side == entry->new_owner ||
                  realmrun_fog_visible(&g->fog, viewer_side, c->x, c->y))) {
            char number[16];
            snprintf(number, sizeof number, "%d", entry->city_index + 1);
            rr_protocol_add(p, entry->new_owner, "%.*s -> %s",
                            (int)sizeof c->name, *c->name ? c->name : number,
                            label(entry->new_owner, names, buf));
        }
    }
    p->last_conquest_seq = g->conquest_seq;

    /* Stack snapshots show only net decreases. A stack spawned and freed
     * between observations leaves no spawn ID or side in the pool. */
    for (int i = 0; i < REALMRUN_STACK_POOL; ++i) {
        const realmrun_stack *s = &g->stacks.stacks[i];
        if (s->used && valid(s->side)) ++live[s->side];
    }
    for (int i = 0; i < REALMRUN_GAME_MAX_SIDES; ++i) {
        if (p->primed && (viewer_side < 0 || viewer_side == i) && live[i] < p->side_stacks[i])
            rr_protocol_add(p, i, "%s -%d stacks", label(i, names, buf),
                            p->side_stacks[i] - live[i]);
        p->side_stacks[i] = live[i];
    }
    p->last_turn = g->turn;
    p->last_current = g->current;
    p->last_viewer = viewer_side;
    p->primed = 1;
}

int rr_sidepanel_layout(int w, int h, int x, int y, int dw, int dh,
                        rr_rect *left, rr_rect *right, int *scale)
{
    (void)y;
    (void)dh;
    int s = h >= 480 ? h / 480 : 1;
    if (scale) *scale = s;
    if (h <= 0 || x < 0 || dw < 0 || x > w || dw > w - x) return 0;
    int rw = w - x - dw;
    if (left) *left = (rr_rect){0, 0, x, h};
    if (right) *right = (rr_rect){x + dw, 0, rw, h};
    return x >= 72 * s && rw >= 72 * s;
}

typedef struct {
    uint32_t *pixels;
    int w, h;
    uint8_t *mask;
} panel;

#define INK 0xffb4d7efu
#define GOLD 0xff67b9edu

static uint32_t tint(const uint8_t rgb[][3], int side)
{
    if (!rgb || !valid(side)) return INK;
    return 0xff000000u | rgb[side][0] | (rgb[side][1] << 8) | (rgb[side][2] << 16);
}

/* Reuse one glyph row for all lines. */
static void line(panel *b, int y, uint32_t color, const char *fmt, ...)
{
    char str[256];
    int cols = (b->w - 12) / 6;
    if (cols <= 0 || y < 0 || y > b->h - 14) return;
    if (cols > 255) cols = 255;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(str, (size_t)cols + 1, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if (n > cols) str[cols - 1] = '~';
    int width = cols * 6;
    memset(b->mask, 0, width * 8);
    realmrun_hud_font_text(b->mask, width, 8, width, 0, 0, str, 1);
    for (int j = 0; j < 8; ++j)
        for (int i = 0; i < width; ++i)
            if (b->mask[j * width + i])
                b->pixels[(size_t)(y + j) * b->w  + 6 + i] = color;
}

/* Return the number of rows, optionally drawing them from top to bottom. */
static int wrapped(panel *b, int y, uint32_t color, const char *text, int draw)
{
    int cols = (b->w - 12) / 6, rows = 0;
    if (cols > 255) cols = 255;
    if (cols < 1) return 0;
    while (*text) {
        char row[256];
        int indent = rows && cols > 2 ? 2 : 0;
        int avail = cols - indent, n = 0, split = -1;
        while (n < avail && text[n]) {
            if (text[n] == ' ') split = n;
            ++n;
        }
        if (text[n] && text[n] != ' ' && split > 0) n = split;
        memset(row, ' ', (size_t)indent);
        memcpy(row + indent, text, (size_t)n);
        row[indent + n] = '\0';
        if (draw) line(b, y + rows * 10, color, "%s", row);
        ++rows;
        text += n;
        while (*text == ' ') ++text;
    }
    return rows;
}

static int begin(panel *b, const char *title)
{
    int w = b->w, h = b->h;
    if (!b->pixels || w <= 0 || h <= 0 || (size_t)w > SIZE_MAX / sizeof(uint32_t) / h)
        return 0;
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            int dx = x < w - x ? x : w - 1 - x;
            int dy = y < h - y ? y : h - 1 - y;
            int edge = dx < dy ? dx : dy;
            uint32_t c = 0xff162332u;
            if (edge < 2 || edge == 4)
                c = (x == edge || y == edge) ? GOLD : 0xff25517fu;
            else if (edge >= 6 && y < 30)
                c = y == 29 ? GOLD : 0xff3477b5u;
            b->pixels[(size_t)y * w + x] = c;
        }
    }
    b->mask = malloc((size_t)(w < 1530 ? w : 1530) * 8);
    if (!b->mask) return 0;
    if (w < 110 && strlen(title) > 10) {
        line(b, 9, 0xff102034u, "UNIT");
        line(b, 19, 0xff102034u, "INFORMATION");
    } else {
        line(b, 14, 0xff102034u, "%s", title);
    }
    return 1;
}

void rr_sidepanel_draw_protocol(uint32_t *rgba, int w, int h, const rr_protocol *p,
                                const uint8_t rgb[][3])
{
    panel b = {rgba, w, h, NULL};
    if (!begin(&b, "PROTOCOL")) return;
    if (p && p->head >= 0 && p->head < RR_PROTO_LINES) {
        int bottom = h - 16;
        for (int i = 0; i < p->count && i < RR_PROTO_LINES; ++i) {
            int k = (p->head + RR_PROTO_LINES - 1 - i) % RR_PROTO_LINES;
            int rows = wrapped(&b, 0, 0, p->text[k], 0);
            int y = bottom - 10 * (rows - 1);
            if (y < 34) break;
            wrapped(&b, y, tint(rgb, p->side[k]), p->text[k], 1);
            bottom = y - 10;
        }
    }
    free(b.mask);
}

void rr_sidepanel_draw_units(uint32_t *rgba, int w, int h, const realmrun_game *g,
                             int index, int viewer_side, const char *side_name, rr_unit_name_fn name,
                             void *user, const uint8_t rgb[][3])
{
    panel b = {rgba, w, h, NULL};
    if (!begin(&b, "UNIT INFORMATION")) return;
    const realmrun_stack *s = NULL;
    if (g && index >= 0 && index < REALMRUN_STACK_POOL && g->stacks.stacks[index].used)
        s = &g->stacks.stacks[index];
    int side = s ? s->side : (g ? g->current : -1);
    int full = viewer_side < 0 || (valid(viewer_side) && viewer_side == side) ||
               (s && realmrun_game_sides_allied(g, viewer_side, side));
    if (s && !full &&
        (!realmrun_fog_visible(&g->fog, viewer_side, s->x, s->y) ||
         !realmrun_game_stack_visible_to(g, s, viewer_side, 0))) {
        line(&b, 36, INK, "Unknown stack");
        free(b.mask);
        return;
    }
    char fallback[32];
    if (!side_name || !*side_name) side_name = label(side, NULL, fallback);
    if (!s) {
        if (w < 116) {
            line(&b, 36, INK, "No stack");
            line(&b, 46, INK, "selected");
        } else {
            line(&b, 36, INK, "No stack selected");
        }
        if (g) {
            line(&b, 64, GOLD, "Turn %d", g->turn);
            int rows = wrapped(&b, 78, tint(rgb, side), side_name, 1);
            if (valid(side) && (viewer_side == side || viewer_side == -1))
                line(&b, 82 + 10 * rows, INK, "Gold: %ld", (long)g->sides[side].treasury);
        }
    } else if (!full) {
        int extra = 10 * (wrapped(&b, 36, tint(rgb, side), side_name, 1) - 1);
        line(&b, 49 + extra, INK, "Tile %u,%u", s->x, s->y);
        line(&b, 62 + extra, GOLD, "Units: %d", s->count);
    } else {
        const char *move = "Unknown";
        switch (s->move_type) {
        case REALMRUN_MOVE_LAND: move = "Land"; break;
        case REALMRUN_MOVE_NAVAL: move = "Naval"; break;
        case REALMRUN_MOVE_FLYING: move = "Flying"; break;
        }
        int extra = 10 * (wrapped(&b, 36, tint(rgb, side), side_name, 1) - 1);
        line(&b, 49 + extra, INK, "Tile %u,%u", s->x, s->y);
        line(&b, 62 + extra, INK, "Move: %s", move);
        line(&b, 75 + extra, GOLD, "Units: %d", s->count);
        int y = 93 + extra;
        for (int i = 0; i < s->count && i < REALMRUN_STACK_MAX_UNITS && y < h; ++i) {
            const realmrun_unit *u = &s->units[i];
            const char *unit = name ? name(u->kind, user) : NULL;
            char generic[24];
            if (!unit || !*unit) {
                snprintf(generic, sizeof generic, "Unit #%u", u->kind);
                unit = generic;
            }
            int rows;
            if (u->kind >= 0x80) {
                size_t len = strlen(unit);
                char *unit_line = len <= SIZE_MAX - 6 ? malloc(len + 6) : NULL;
                if (unit_line) {
                    memcpy(unit_line, "Hero ", 5);
                    memcpy(unit_line + 5, unit, len + 1);
                    rows = wrapped(&b, y, INK, unit_line, 1);
                    free(unit_line);
                } else {
                    rows = wrapped(&b, y, INK, unit, 1);
                }
            } else {
                rows = wrapped(&b, y, INK, unit, 1);
            }
            y += 10 * (rows - 1);
            line(&b, y + 11, INK, "MP %u/%u", u->move_points, u->move_max);
            if (u->medal_rank)
                line(&b, y + 22, GOLD, "%sMedal %u", u->blessed ? "B+ " : "", u->medal_rank);
            else if (u->blessed)
                line(&b, y + 22, GOLD, "Blessed");
            y += 37;
        }
    }
    free(b.mask);
}
