#include "sidepanel.h"
#include "../ui/hud.h"
#include <float.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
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

static void protocol_add_v(rr_protocol *p, int side, uint8_t is_round, const char *fmt, va_list ap)
{
    if (!p || !fmt) return;
    char *line = p->text[p->head];
    int n = vsnprintf(line, RR_PROTO_COLS, fmt, ap);
    if (n < 0) return;
    if (n >= RR_PROTO_COLS) line[RR_PROTO_COLS - 2] = '~';
    p->side[p->head] = valid(side) ? side : UINT8_MAX;
    p->round[p->head] = is_round;
    p->head = (p->head + 1) % RR_PROTO_LINES;
    if (p->count < RR_PROTO_LINES) ++p->count;
    ++p->generation;
}

void rr_protocol_add(rr_protocol *p, int side, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    protocol_add_v(p, side, 0, fmt, ap);
    va_end(ap);
}

/* The variadic argument is the turn number (int). */
static void protocol_add_round(rr_protocol *p, ...)
{
    va_list ap;
    va_start(ap, p);
    protocol_add_v(p, -1, 1, "Turn %d", ap);
    va_end(ap);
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
    int seed_turn = !p->primed && g->turn >= 1 && p->count == 0;
    if (seed_turn || (p->primed && g->turn != p->last_turn))
        protocol_add_round(p, g->turn);
    if (valid(g->current) && (seed_turn || (p->primed && g->current != p->last_current)))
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

static void curved_project_d(double u, double v, const rr_rect *frame,
                             float *out_x, float *out_y, uint8_t *out_shade)
{
    if (!frame || frame->w <= 0 || frame->h <= 0 || !isfinite(u) || !isfinite(v)) {
        if (out_x) *out_x = 0.0f;
        if (out_y) *out_y = 0.0f;
        if (out_shade) *out_shade = 255;
        return;
    }

    double ku = u, kv = v;
    double dx = (double)frame->x + 0.5 * (double)frame->w *
        (1.0 + ku * (1.0 - (double)RR_CRT_CURVATURE * kv * kv));
    double dy = (double)frame->y + 0.5 * (double)frame->h *
        (1.0 + kv * (1.0 - (double)RR_CRT_CURVATURE * ku * ku));
    double vig = 1.0 - 0.28 * (ku * ku + kv * kv) * 0.5;
    if (!isfinite(dx)) dx = isnan(dx) ? 0.0 : copysign((double)FLT_MAX, dx);
    if (!isfinite(dy)) dy = isnan(dy) ? 0.0 : copysign((double)FLT_MAX, dy);
    if (dx > FLT_MAX) dx = FLT_MAX;
    else if (dx < -FLT_MAX) dx = -FLT_MAX;
    if (dy > FLT_MAX) dy = FLT_MAX;
    else if (dy < -FLT_MAX) dy = -FLT_MAX;
    if (!(vig >= 0.0)) vig = 0.0;
    else if (vig > 1.0) vig = 1.0;
    if (out_x) *out_x = (float)dx;
    if (out_y) *out_y = (float)dy;
    if (out_shade) *out_shade = (uint8_t)(255.0 * vig);
}

void rr_curved_project(float u, float v, const rr_rect *frame,
                       float *out_x, float *out_y, uint8_t *out_shade)
{
    if (!isfinite(u) || !isfinite(v)) {
        if (out_x) *out_x = 0.0f;
        if (out_y) *out_y = 0.0f;
        if (out_shade) *out_shade = 255;
        return;
    }
    curved_project_d(u, v, frame, out_x, out_y, out_shade);
}

static int build_axis_stops(int base_n, int have_split, double s0, double s1,
                            double snap_tol, double *out, int *out_i0, int *out_i1)
{
    int n = base_n + 1;
    for (int i = 0; i < n; ++i)
        out[i] = i == 0 ? -1.0f : i == base_n ? 1.0f :
                 -1.0f + 2.0f * (double)i / (double)base_n;
    if (have_split) {
        double targets[2] = {s0, s1};
        int used_idx = -1;
        for (int t = 0; t < 2; ++t) {
            double target = targets[t];
            if (target <= -1.0f) {
                if (t == 0) used_idx = 0;
                continue;
            }
            if (target >= 1.0f) {
                if (t == 0) used_idx = n - 1;
                continue;
            }
            if (t == 1 && used_idx >= 0 && out[used_idx] == target)
                continue;
            int best = -1;
            for (int i = 1; i < n - 1; ++i)
                if (i != used_idx && (best < 0 || fabs(out[i] - target) < fabs(out[best] - target))) best = i;
            if (best >= 1 && best <= n - 2 && best != used_idx && fabs(out[best] - target) <= snap_tol &&
                out[best - 1] < target && target < out[best + 1]) {
                out[best] = target;
                if (t == 0) used_idx = best;
            } else {
                int i = 1;
                while (i < n && out[i] < target) ++i;
                if ((i == 0 || out[i - 1] < target) && (i == n || target < out[i])) {
                    for (int j = n; j > i; --j) out[j] = out[j - 1];
                    out[i] = target;
                    ++n;
                    if (t == 0) used_idx = i;
                }
            }
        }
    }
    *out_i0 = *out_i1 = 0;
    for (int i = 1; i < n; ++i) {
        if (fabs(out[i] - s0) < fabs(out[*out_i0] - s0)) *out_i0 = i;
        if (fabs(out[i] - s1) < fabs(out[*out_i1] - s1)) *out_i1 = i;
    }
    return n - 1;
}

int rr_curved_mesh_init_split(rr_curved_mesh *mesh, const rr_rect *frame, const rr_rect *split)
{
    if (!mesh) return 0;
    if (!frame || frame->w <= 0 || frame->h <= 0) {
        *mesh = (rr_curved_mesh){0};
        return 0;
    }
    int have_split = split && split->w > 0 && split->h > 0 &&
        (split->x != frame->x || split->y != frame->y || split->w != frame->w || split->h != frame->h);
    rr_rect f = *frame, s = have_split ? *split : *frame;
    double u0 = fmax(-1.0, fmin(1.0, 2.0 * (double)((int64_t)s.x - f.x) / (double)f.w - 1.0));
    double u1 = fmax(-1.0, fmin(1.0, 2.0 * (double)((int64_t)s.x + s.w - f.x) / (double)f.w - 1.0));
    double v0 = fmax(-1.0, fmin(1.0, 2.0 * (double)((int64_t)s.y - f.y) / (double)f.h - 1.0));
    double v1 = fmax(-1.0, fmin(1.0, 2.0 * (double)((int64_t)s.y + s.h - f.y) / (double)f.h - 1.0));
    {
        int ok = 1;
        *mesh = (rr_curved_mesh){0};
        mesh->frame = f;
        mesh->split = s;
        mesh->cols = build_axis_stops(RR_CRT_MESH_COLS, have_split, u0, u1, 1e-9,
                                      mesh->u, &mesh->split_c0, &mesh->split_c1);
        mesh->rows = build_axis_stops(RR_CRT_MESH_ROWS, have_split, v0, v1, 1e-9,
                                      mesh->v, &mesh->split_r0, &mesh->split_r1);
        if (have_split && (mesh->split_c0 >= mesh->split_c1 || mesh->split_r0 >= mesh->split_r1)) ok = 0;
        rr_rect local = {0, 0, f.w, f.h};
        for (int r = 0; ok && r <= mesh->rows; ++r) {
            for (int c = 0; c <= mesh->cols; ++c) {
                float px, py;
                curved_project_d(mesh->u[c], mesh->v[r], &local, &px, &py, &mesh->shade[r][c]);
                px = fmaxf(0.0f, fminf((float)f.w, px));
                py = fmaxf(0.0f, fminf((float)f.h, py));
                mesh->x[r][c] = px;
                mesh->y[r][c] = py;
            }
        }
        for (int r = 0; ok && r < mesh->rows; ++r) {
            for (int c = 0; c < mesh->cols; ++c) {
                float x00 = mesh->x[r][c], y00 = mesh->y[r][c];
                float x01 = mesh->x[r][c + 1], y01 = mesh->y[r][c + 1];
                float x10 = mesh->x[r + 1][c], y10 = mesh->y[r + 1][c];
                float x11 = mesh->x[r + 1][c + 1], y11 = mesh->y[r + 1][c + 1];
                float det0 = (x01 - x00) * (y10 - y00) - (x10 - x00) * (y01 - y00);
                float det1 = (x11 - x01) * (y10 - y01) - (x10 - x01) * (y11 - y01);
                if (!(det0 > 0.0f && det1 > 0.0f)) {
                    ok = 0;
                    break;
                }
            }
        }
        for (int r = 0; ok && r <= mesh->rows; ++r) {
            mesh->row_min_y[r] = INFINITY;
            mesh->row_max_y[r] = -INFINITY;
            for (int c = 0; c <= mesh->cols; ++c) {
                mesh->row_min_y[r] = fminf(mesh->row_min_y[r], mesh->y[r][c]);
                mesh->row_max_y[r] = fmaxf(mesh->row_max_y[r], mesh->y[r][c]);
            }
        }
        if (ok) return 1;
        *mesh = (rr_curved_mesh){0};
        return 0;
    }
}

int rr_curved_unproject_exact(int x, int y, const rr_rect *frame, float *out_u, float *out_v)
{
    if (!frame || frame->w <= 0 || frame->h <= 0) {
        if (out_u) *out_u = 0.0f;
        if (out_v) *out_v = 0.0f;
        return 0;
    }
    int64_t rx = (int64_t)x - frame->x, ry = (int64_t)y - frame->y;
    int in_frame = rx >= 0 && rx < frame->w && ry >= 0 && ry < frame->h;
    double px = rx < 0 ? -1.0 : rx >= frame->w ? 1.0 : 2.0 * ((double)rx + 0.5) / (double)frame->w - 1.0;
    double py = ry < 0 ? -1.0 : ry >= frame->h ? 1.0 : 2.0 * ((double)ry + 0.5) / (double)frame->h - 1.0;
    double u = px, v = py;
    for (int i = 0; i < 6; ++i) {
        double dv = fmax(0.25, 1.0 - (double)RR_CRT_CURVATURE * v * v);
        u = px / dv;
        double du = fmax(0.25, 1.0 - (double)RR_CRT_CURVATURE * u * u);
        v = py / du;
    }
    double cu = !isfinite(u) ? (isnan(u) ? 0.0 : copysign((double)FLT_MAX, u)) : fmax(-(double)FLT_MAX, fmin((double)FLT_MAX, u));
    double cv = !isfinite(v) ? (isnan(v) ? 0.0 : copysign((double)FLT_MAX, v)) : fmax(-(double)FLT_MAX, fmin((double)FLT_MAX, v));
    if (out_u) *out_u = (float)cu;
    if (out_v) *out_v = (float)cv;
    return in_frame && u >= -1.0 && u <= 1.0 && v >= -1.0 && v <= 1.0;
}

int rr_curved_mesh_init(rr_curved_mesh *mesh, const rr_rect *frame)
{
    return rr_curved_mesh_init_split(mesh, frame, NULL);
}

static int curved_triangle_hit(float sx, float sy, const float x[3], const float y[3],
                               const float u[3], const float v[3], float *out_u, float *out_v)
{
    float det = (x[1] - x[0]) * (y[2] - y[0]) - (x[2] - x[0]) * (y[1] - y[0]);
    float e0 = (x[1] - sx) * (y[2] - sy) - (x[2] - sx) * (y[1] - sy);
    float e1 = (x[2] - sx) * (y[0] - sy) - (x[0] - sx) * (y[2] - sy);
    float e2 = (x[0] - sx) * (y[1] - sy) - (x[1] - sx) * (y[0] - sy);
    if (det <= 0.0f || e0 < 0.0f || e1 < 0.0f || e2 < 0.0f) return 0;
    float inv = 1.0f / det, w0 = e0 * inv, w1 = e1 * inv, w2 = e2 * inv;
    if (out_u) *out_u = w0 * u[0] + w1 * u[1] + w2 * u[2];
    if (out_v) *out_v = w0 * v[0] + w1 * v[1] + w2 * v[2];
    return 1;
}

int rr_curved_unproject_mesh(const rr_curved_mesh *mesh, int x, int y, float *out_u, float *out_v)
{
    const rr_rect *frame = mesh ? &mesh->frame : NULL;
    if (!frame || frame->w <= 0 || frame->h <= 0 ||
        mesh->cols <= 0 || mesh->cols > RR_CRT_MESH_MAX_COLS ||
        mesh->rows <= 0 || mesh->rows > RR_CRT_MESH_MAX_ROWS) {
        if (out_u) *out_u = 0.0f;
        if (out_v) *out_v = 0.0f;
        return 0;
    }

    int64_t rx = (int64_t)x - frame->x;
    int64_t ry = (int64_t)y - frame->y;
    int in_frame = rx >= 0 && rx < frame->w && ry >= 0 && ry < frame->h;
    float sx = (float)rx + 0.5f, sy = (float)ry + 0.5f;
    float px = rx < 0 ? -1.0f : rx >= frame->w ? 1.0f : 2.0f * sx / (float)frame->w - 1.0f;
    float py = ry < 0 ? -1.0f : ry >= frame->h ? 1.0f : 2.0f * sy / (float)frame->h - 1.0f;
    if (in_frame) {
        for (int r = 0; r < mesh->rows; ++r) {
            if (sy < mesh->row_min_y[r] || sy > mesh->row_max_y[r + 1]) continue;
            for (int c = 0; c < mesh->cols; ++c) {
                float ua = (float)mesh->u[c], ub = (float)mesh->u[c + 1];
                float va = (float)mesh->v[r], vb = (float)mesh->v[r + 1];
                float xx[4] = {mesh->x[r][c], mesh->x[r][c + 1], mesh->x[r + 1][c], mesh->x[r + 1][c + 1]};
                float yy[4] = {mesh->y[r][c], mesh->y[r][c + 1], mesh->y[r + 1][c], mesh->y[r + 1][c + 1]};
                if (curved_triangle_hit(sx, sy, (float[]){xx[0], xx[1], xx[2]},
                                        (float[]){yy[0], yy[1], yy[2]},
                                        (float[]){ua, ub, ua}, (float[]){va, va, vb}, out_u, out_v) ||
                    curved_triangle_hit(sx, sy, (float[]){xx[1], xx[3], xx[2]},
                                        (float[]){yy[1], yy[3], yy[2]},
                                        (float[]){ub, ub, ua}, (float[]){va, vb, vb}, out_u, out_v))
                    return 1;
            }
        }
    }
    float u = px, v = py;
    for (int i = 0; i < 8; ++i) {
        float dv = fmaxf(0.25f, 1.0f - RR_CRT_CURVATURE * v * v);
        u = px / dv;
        float du = fmaxf(0.25f, 1.0f - RR_CRT_CURVATURE * u * u);
        v = py / du;
    }
    if (out_u) *out_u = u;
    if (out_v) *out_v = v;
    return 0;
}

int rr_curved_unproject(int x, int y, const rr_rect *frame, float *out_u, float *out_v)
{
    rr_curved_mesh mesh = {0};
    rr_curved_mesh_init(&mesh, frame);
    return rr_curved_unproject_mesh(&mesh, x, y, out_u, out_v);
}

typedef struct {
    uint32_t *pixels;
    int w, h;
} panel;

/* SDL_PIXELFORMAT_ABGR8888 packs red in the low byte. */
static uint32_t rgb_px(uint8_t r, uint8_t g, uint8_t b)
{
    return UINT32_C(0xff000000) | ((uint32_t)b << 16) | ((uint32_t)g << 8) | r;
}

#define INK   rgb_px(238, 240, 250)
#define GOLD  rgb_px(255, 218, 102)
#define STEEL rgb_px(158, 178, 223)

enum { CARD_X = 5, TEXT_X = 8, FIRST_CARD_Y = 32, ROW_H = 10, MAX_COLS = 255 };

static uint32_t mix_rgb(uint32_t a, uint32_t b, unsigned t);

static uint32_t tint(const uint8_t rgb[][3], int side)
{
    if (!rgb || !valid(side)) return INK;
    uint8_t r = rgb[side][0], g = rgb[side][1], b = rgb[side][2];
    uint32_t color = rgb_px(r, g, b);
    if (r * 2 + g * 5 + b < 800)
        color = mix_rgb(color, INK, 115); /* 45% of 256 */
    return color;
}

static void pixel(panel *b, int x, int y, uint32_t color)
{
    if ((unsigned)x < (unsigned)b->w && (unsigned)y < (unsigned)b->h)
        b->pixels[(size_t)y * b->w + x] = color;
}

static int columns(const panel *b, int x)
{
    if (b->w <= 0 || x < 0 || x > b->w / 2) return 0;
    int cols = (b->w - 2 * x) / 6;
    return cols > MAX_COLS ? MAX_COLS : cols;
}

static void glyphs(panel *b, int x, int y, uint32_t color, const char *str, int len)
{
    if (len <= 0 || y < 0 || y > b->h - 9) return;
    uint8_t mask[MAX_COLS * 6 * 8];
    int width = len * 6;
    memset(mask, 0, (size_t)width * 8);
    realmrun_hud_font_text(mask, width, 8, width, 0, 0, str, 1);
    for (int j = 0; j < 8; ++j)
        for (int i = 0; i < width; ++i)
            if (mask[j * width + i])
                pixel(b, x + i + 1, y + j + 1, rgb_px(7, 13, 28));
    for (int j = 0; j < 8; ++j)
        for (int i = 0; i < width; ++i)
            if (mask[j * width + i])
                pixel(b, x + i, y + j, color);
}

/* Measure or draw the same word-wrapped rows, with optional continuation indent. */
static int wrapped(panel *b, int x, int y, uint32_t color, const char *str,
                   int max_rows, int hanging, int draw)
{
    int cols = columns(b, x);
    int rows = 0;
    if (cols <= 0) return 0;
    while (*str && rows < max_rows) {
        char row[MAX_COLS + 1];
        int indent = rows && cols > hanging ? hanging : 0;
        int n = 0, split = 0;
        while (n < cols - indent && str[n]) {
            if (str[n] == ' ') split = n;
            ++n;
        }
        if (str[n] && str[n] != ' ' && split > 0) n = split;
        memset(row, ' ', (size_t)indent);
        memcpy(row + indent, str, (size_t)n);
        row[indent + n] = '\0';
        str += n;
        while (*str == ' ') ++str;
        if (*str && rows + 1 == max_rows)
            row[indent + n - 1] = '~';
        if (draw && y <= b->h - 9 && rows <= (b->h - 9 - y) / ROW_H)
            glyphs(b, x, y + rows * ROW_H, color, row, indent + n);
        ++rows;
    }
    return rows;
}

static uint32_t mix_rgb(uint32_t a, uint32_t b, unsigned t)
{
    if (t > 256) t = 256;
    unsigned v = 256 - t;
    return rgb_px(((a & 255) * v + (b & 255) * t) >> 8,
                  (((a >> 8) & 255) * v + ((b >> 8) & 255) * t) >> 8,
                  (((a >> 16) & 255) * v + ((b >> 16) & 255) * t) >> 8);
}

static unsigned smooth(unsigned t)
{
    return (t * t * (768 - 2 * t)) >> 16;
}

static unsigned hash_cell(unsigned x, unsigned y)
{
    uint32_t n = x * UINT32_C(0x9e3779b9) ^ y * UINT32_C(0x85ebca6b);
    n = (n ^ (n >> 16)) * UINT32_C(0x7feb352d);
    return (n ^ (n >> 15)) >> 24;
}

static unsigned marble(unsigned x, unsigned y)
{
    unsigned cx = x >> 5, cy = y >> 5;
    unsigned fx = smooth((x & 31) << 3), fy = smooth((y & 31) << 3);
    unsigned a = hash_cell(cx, cy) * (256 - fx) + hash_cell(cx + 1, cy) * fx;
    unsigned b = hash_cell(cx, cy + 1) * (256 - fx) + hash_cell(cx + 1, cy + 1) * fx;
    unsigned noise = (a * (256 - fy) + b * fy) >> 16;
    unsigned phase = (x * 9 + y * 5 + noise * 3) & 511;
    unsigned wave = phase < 256 ? phase : 511 - phase;
    unsigned vein = smooth(wave);
    return (noise + 3 * ((vein * vein) >> 8)) / 4;
}

static void draw_recess(panel *b, int x, int y, int cw, int ch, int log_well)
{
    if (x < CARD_X) x = CARD_X;
    if (y < FIRST_CARD_Y) y = FIRST_CARD_Y;
    if (cw > b->w - CARD_X - x) cw = b->w - CARD_X - x;
    if (ch > b->h - CARD_X - y) ch = b->h - CARD_X - y;
    if (cw <= 0 || ch <= 0) return;

    uint32_t low = log_well ? rgb_px(9, 17, 38) : rgb_px(32, 45, 84);
    uint32_t high = log_well ? rgb_px(17, 30, 60) : rgb_px(44, 60, 109);
    for (int j = 0; j < ch; ++j) {
        unsigned shade = (unsigned)(((int64_t)j * 128) / ch);
        for (int i = 0; i < cw; ++i) {
            uint32_t c;
            if (i == cw - 1 || j == ch - 1)
                c = rgb_px(16, 24, 48);
            else if (!i || !j)
                c = log_well ? rgb_px(62, 80, 128) : rgb_px(88, 108, 164);
            else
                c = mix_rgb(low, high, shade + marble(x + i, y + j) / 2);
            pixel(b, x + i, y + j, c);
        }
    }
}

static void draw_card(panel *b, int x, int y, int cw, int ch)
{
    draw_recess(b, x, y, cw, ch, 0);
}

static void stud(panel *b, int x, int y)
{
    for (int j = -2; j <= 2; ++j) {
        int half = 2 - (j < 0 ? -j : j);
        for (int i = -half; i <= half; ++i)
            pixel(b, x + i, y + j, (i + j <= 0) ? rgb_px(248, 220, 120)
                                                : rgb_px(142, 90, 22));
    }
    pixel(b, x, y, rgb_px(216, 56, 56));
}

static void title_line(panel *b, int y, uint32_t color, const char *str)
{
    char buf[64];
    int cols = b->w > 12 ? (b->w - 12) / 6 : 0;
    if (cols <= 0) return;
    if (cols >= (int)sizeof buf) cols = (int)sizeof buf - 1;

    int draw_len = (int)strlen(str);
    if (draw_len > cols) {
        if (cols == 1) {
            buf[0] = str[0];
        } else {
            memcpy(buf, str, (size_t)(cols - 1));
            buf[cols - 1] = '~';
        }
        buf[cols] = '\0';
        str = buf;
        draw_len = cols;
    }
    glyphs(b, (b->w - draw_len * 6) / 2, y, color, str, draw_len);
}

static int begin(panel *b, const char *title, const char *top, const char *bottom)
{
    int w = b->w, h = b->h;
    if (!b->pixels || w <= 0 || h <= 0 || (size_t)w > SIZE_MAX / sizeof(uint32_t) / h)
        return 0;
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            int dx = x < w - x ? x : w - 1 - x;
            int dy = y < h - y ? y : h - 1 - y;
            int edge = dx < dy ? dx : dy;
            int lit = x == edge || y == edge;
            uint32_t c;
            if (edge == 0)
                c = rgb_px(92, 58, 14);
            else if (edge == 1)
                c = lit ? rgb_px(248, 220, 120) : rgb_px(142, 90, 22);
            else if (edge == 2)
                c = rgb_px(228, 168, 48);
            else if (edge == 3)
                c = lit ? rgb_px(124, 146, 196) : rgb_px(62, 80, 128);
            else if (edge == 4)
                c = rgb_px(24, 34, 64);
            else if (x >= 5 && x < w - 5 && y >= 6 && y <= 29) {
                if (y == 6 || y == 29 || x == 5 || x == w - 6)
                    c = (y == 6 || x == 5) ? rgb_px(228, 168, 48) : rgb_px(142, 90, 22);
                else
                    c = mix_rgb(rgb_px(38, 54, 100), rgb_px(62, 82, 140),
                                (unsigned)(y - 7) * 256 / 21);
            } else
                c = mix_rgb(rgb_px(8, 19, 43), rgb_px(25, 48, 94), marble(x, y));
            b->pixels[(size_t)y * w + x] = c;
        }
    }
    if (w >= 16 && h >= 16) {
        stud(b, 6, 6);
        stud(b, w - 7, 6);
        stud(b, 6, h - 7);
        stud(b, w - 7, h - 7);
    }
    if (top) {
        title_line(b, 9, GOLD, top);
        title_line(b, 19, INK, bottom);
    } else {
        title_line(b, 14, GOLD, title);
    }
    return 1;
}

void rr_sidepanel_draw_protocol(uint32_t *rgba, int w, int h, const rr_protocol *p,
                                const uint8_t rgb[][3])
{
    panel b = {rgba, w, h};
    if (!begin(&b, "PROTOCOL", NULL, NULL)) return;
    draw_recess(&b, CARD_X, FIRST_CARD_Y, w - 2 * CARD_X, h - FIRST_CARD_Y - 7, 1);
    if (!p || p->head < 0 || p->head >= RR_PROTO_LINES) return;

    int bottom = h - 16;
    int drawn = 0;
    for (int i = 0; i < p->count && i < RR_PROTO_LINES; ++i) {
        int k = (p->head + RR_PROTO_LINES - 1 - i) % RR_PROTO_LINES;
        const char *entry = p->text[k];
        int rows = wrapped(&b, 6, 0, 0, entry, RR_PROTO_COLS, 2, 0);
        if (!rows) continue;
        int y = bottom - ROW_H * (rows - 1);
        if (y < FIRST_CARD_Y + 2) {
            if (drawn || bottom < FIRST_CARD_Y + 2) break;
            rows = (bottom - (FIRST_CARD_Y + 2)) / ROW_H + 1;
            y = bottom - ROW_H * (rows - 1);
        }
        int turn = p->round[k] != 0;
        if (turn && y - 1 >= FIRST_CARD_Y + 1)
            for (int x = TEXT_X; x < w - TEXT_X; ++x)
                pixel(&b, x, y - 1, rgb_px(44, 64, 106));
        wrapped(&b, 6, y, turn ? GOLD : tint(rgb, p->side[k]), entry, rows, 2, 1);
        drawn = 1;
        bottom = y - ROW_H;
    }
}

typedef struct {
    const char *text;
    uint32_t ink;
    int max_rows;
} card_item;

static int card_height(panel *b, int text_x, const card_item *items, int count)
{
    int height = 4;
    for (int i = 0; i < count; ++i)
        height += ROW_H * wrapped(b, text_x, 0, 0, items[i].text, items[i].max_rows, 0, 0);
    return height;
}

static int paint_card(panel *b, int text_x, int y, int height, const card_item *items, int count)
{
    draw_card(b, CARD_X, y, b->w - 2 * CARD_X, height);
    int text_y = y + 2;
    int end = y + height - 2;
    if (end > b->h - CARD_X) end = b->h - CARD_X;
    for (int i = 0; i < count && text_y <= end - 9; ++i) {
        int rows = (end - 9 - text_y) / ROW_H + 1;
        if (rows > items[i].max_rows) rows = items[i].max_rows;
        text_y += ROW_H * wrapped(b, text_x, text_y, items[i].ink, items[i].text, rows, 0, 1);
    }
    return y + height;
}

static void controls(panel *b, int top, int setup)
{
    int cols = columns(b, TEXT_X);
    if (cols < 6) return;

    const card_item items[] = {
        {cols < 8 ? "KEYS" : "CONTROLS", GOLD, 1},
        {cols < 9 ? "S+F11 Filter" : "Shift+F11 Filter", INK, 2},
        {cols < 9 ? "S+F12 Panels" : "Shift+F12 Panels", INK, 2},
        {setup ? (cols < 10 ? "F11 Full" : "F11 Fullscreen")
               : (cols < 7 ? "F10 Opt" : (cols < 10 ? "F10 Opts" : "F10 Options")), INK, 2},
        {setup ? (cols < 9 ? "Esc Quit" : "Esc Back/Quit")
               : (cols < 9 ? "Spc Turn" : "Space End Turn"), INK, 2},
    };
    int count = (int)(sizeof items / sizeof items[0]);
    int height = card_height(b, TEXT_X, items, count);
    int y = b->h - 10 - height;
    if (y >= top)
        paint_card(b, TEXT_X, y, height, items, count);
}

static void draw_no_stack_card(panel *b, const realmrun_game *g, int viewer_side,
                               const char *side_name, const uint8_t rgb[][3],
                               const rr_units_stats *precomputed)
{
    char fallback[32], turn[24], gold[32], cities[24], stacks[24];
    card_item items[7];
    int count = 0;
    int side_name_index = -1;
    int header_split = 0;
    int have_stats = 0;
    int side_cities = 0, side_stacks = 0;
    /* Six-pixel inset leaves (60 - 12) / 6 = 8 columns at width 60. */
    int text_x = b->w < 70 ? CARD_X + 1 : CARD_X + 2;
    int cols = columns(b, text_x);
    int stat_rows = cols < 8 ? 4 : 2;
    if (cols >= 17) {
        items[count++] = (card_item){"No stack selected", STEEL, 1};
    } else if (cols >= 8) {
        header_split = 1;
        items[count++] = (card_item){"No stack", STEEL, 1};
        items[count++] = (card_item){"selected", STEEL, 1};
    } else if (cols >= 5) {
        header_split = 1;
        items[count++] = (card_item){"No", STEEL, 1};
        items[count++] = (card_item){"stack", STEEL, 1};
    } else {
        items[count++] = (card_item){"No stack", STEEL, 2};
    }
    if (g) {
        int side = g->current;
        if (!side_name || !*side_name) side_name = label(side, NULL, fallback);
        snprintf(turn, sizeof turn, "Turn %d", g->turn);
        items[count++] = (card_item){turn, GOLD, stat_rows};
        side_name_index = count;
        items[count++] = (card_item){side_name, tint(rgb, side), 8};
        if (valid(side) && side < g->side_count && (viewer_side == side || viewer_side == -1)) {
            int has_counts = precomputed && precomputed->has_side_counts;
            side_cities = has_counts ? precomputed->side_cities : realmrun_game_side_city_count(g, side);
            side_stacks = has_counts ? precomputed->side_stacks : realmrun_game_side_stack_count(g, side);
            have_stats = 1;
            snprintf(gold, sizeof gold, "Gold: %ld", (long)g->sides[side].treasury);
            snprintf(cities, sizeof cities, "Cities: %d", side_cities);
            snprintf(stacks, sizeof stacks, "Stacks: %d", side_stacks);
            items[count++] = (card_item){gold, INK, stat_rows};
            items[count++] = (card_item){cities, INK, stat_rows};
            items[count++] = (card_item){stacks, INK, stat_rows};
        }
    }
    /* A seven-pixel inset fits all 17 glyphs at a width of 116. */
    int height = card_height(b, text_x, items, count);
    int max_hdr = b->h - 6 - FIRST_CARD_Y;
    if (side_name_index >= 0) {
        while (height > max_hdr && items[side_name_index].max_rows > 1) {
            --items[side_name_index].max_rows;
            height = card_height(b, text_x, items, count);
        }
    }
    if (height > max_hdr) {
        if (have_stats && height > max_hdr) {
            snprintf(cities, sizeof cities, "C:%d", side_cities);
            snprintf(stacks, sizeof stacks, "S:%d", side_stacks);
            height = card_height(b, text_x, items, count);
        }
        if (have_stats && height > max_hdr) {
            snprintf(gold, sizeof gold, "G:%ld", (long)g->sides[g->current].treasury);
            height = card_height(b, text_x, items, count);
        }
        if (g && height > max_hdr) {
            snprintf(turn, sizeof turn, "T%d", g->turn);
            height = card_height(b, text_x, items, count);
        }
        if (height > max_hdr) {
            items[0].text = "None";
            if (header_split) items[1].text = "";
            height = card_height(b, text_x, items, count);
        }
        if (height > max_hdr) {
            items[0].text = "";
            height = card_height(b, text_x, items, count);
        }
    }
    int y = paint_card(b, text_x, FIRST_CARD_Y, height, items, count);
    if (b->h >= 210) controls(b, y + 4, 0);
}

typedef struct {
    char label[8 * MAX_COLS + 8], stats[48], mp_stats[24], compact_stats[32], award[24];
    card_item items[3];
    int height, min_height, compact_height, name_height;
} unit_card;

static int shorten_unit_card_name(panel *b, int text_x, unit_card *card, int max_rows)
{
    card->items[0].max_rows = max_rows;
    int new_height = card_height(b, text_x, card->items, 1);
    int delta = card->name_height - new_height;
    card->name_height = new_height;
    card->compact_height -= delta;
    card->min_height -= delta;
    card->height -= delta;
    return delta;
}

static int reclaim_unit_name_space(panel *b, int text_x, unit_card *cards, int *cur_h,
                                   int max_cards, int *card_space, int needed, int prefer)
{
    int reclaimable = 0;
    for (int i = 0; i < max_cards; ++i) {
        int rows = (cards[i].name_height - 4) / ROW_H;
        if (rows > 1)
            reclaimable += (rows - 1) * ROW_H;
    }
    if (*card_space + reclaimable < needed)
        return 0;
    while (*card_space < needed) {
        int best = -1;
        for (int i = 0; i < max_cards; ++i) {
            int rows = (cards[i].name_height - 4) / ROW_H;
            if (rows <= 1) continue;
            if (best < 0 || cards[i].name_height > cards[best].name_height ||
                (cards[i].name_height == cards[best].name_height && i == prefer))
                best = i;
        }
        if (best < 0) break;
        int rows = (cards[best].name_height - 4) / ROW_H;
        int saved = shorten_unit_card_name(b, text_x, &cards[best], rows - 1);
        if (saved <= 0) break;
        cur_h[best] -= saved;
        *card_space += saved;
    }
    return *card_space >= needed;
}

static void draw_unit_cards(panel *b, int text_x, int y, const realmrun_game *g,
                            const realmrun_stack *s, rr_unit_name_fn name, void *user,
                            const rr_units_stats *precomputed)
{
    enum { CARD_GAP = 3, OVERFLOW_ROW_H = 11 };
    enum { NAME_ONLY = 1, MOVEMENT, STATS, AWARD };
    int cols = columns(b, text_x);
    int bottom = b->h - 6;
    int row_y = bottom - OVERFLOW_ROW_H;
    int count = s->count;
    if (count > REALMRUN_STACK_MAX_UNITS) count = REALMRUN_STACK_MAX_UNITS;
    unit_card cards[REALMRUN_STACK_MAX_UNITS];
    int name_total = 0;
    for (int i = 0; cols > 0 && i < count; ++i) {
        const realmrun_unit *u = &s->units[i];
        const char *unit = name ? name(u->kind, user) : NULL;
        char generic[24];
        if (!unit || !*unit) {
            snprintf(generic, sizeof generic, "Unit #%u", (unsigned)u->kind);
            unit = generic;
        }
        snprintf(cards[i].label, sizeof cards[i].label, "%s%s", u->kind >= 0x80 ? "Hero " : "", unit);
        char *stats = cards[i].stats;
        char *award = cards[i].award;
        size_t stats_size = sizeof cards[i].stats;
        size_t award_size = sizeof cards[i].award;
        int strength, hits;
        if (precomputed && i < precomputed->unit_count) {
            strength = precomputed->strength[i];
            hits = precomputed->hits[i];
        } else {
            realmrun_combat_unit cu;
            realmrun_game_combat_unit_for_unit(g, u, &cu);
            strength = cu.strength;
            hits = cu.hits;
        }
        snprintf(cards[i].mp_stats, sizeof cards[i].mp_stats, "MP %u/%u",
                 (unsigned)u->move_points, (unsigned)u->move_max);
        if (strength > 0 || hits > 0) {
            snprintf(cards[i].compact_stats, sizeof cards[i].compact_stats, "MP %u/%u S%d H%d",
                     (unsigned)u->move_points, (unsigned)u->move_max, strength, hits);
            int n = snprintf(stats, stats_size, "MP %u/%u STR %d HP %d",
                             (unsigned)u->move_points, (unsigned)u->move_max,
                             strength, hits);
            if (n > cols)
                stats = cards[i].compact_stats;
        } else {
            memcpy(cards[i].compact_stats, cards[i].mp_stats, strlen(cards[i].mp_stats) + 1);
            stats = cards[i].mp_stats;
        }
        award[0] = '\0';
        if (u->medal_rank)
            snprintf(award, award_size, "%sMedal %u", u->blessed ? "B+ " : "",
                     (unsigned)u->medal_rank);
        else if (u->blessed)
            snprintf(award, award_size, "Blessed");
        cards[i].items[0] = (card_item){cards[i].label, u->kind >= 0x80 ? GOLD : INK, 8};
        cards[i].items[1] = (card_item){stats, INK, 4};
        cards[i].items[2] = (card_item){award, GOLD, 2};
        cards[i].height = card_height(b, text_x, cards[i].items, 3);
        cards[i].min_height = card_height(b, text_x, cards[i].items, 2);
        cards[i].name_height = card_height(b, text_x, cards[i].items, 1);
        cards[i].items[1].text = cards[i].mp_stats;
        cards[i].compact_height = card_height(b, text_x, cards[i].items, 2);
        cards[i].items[1].text = stats;
        name_total += cards[i].name_height + (i ? CARD_GAP : 0);
    }

    while (cols > 0 && name_total > bottom - y) {
        int best = -1;
        for (int i = 0; i < count; ++i) {
            int rows = (cards[i].name_height - 4) / ROW_H;
            if (rows > 1 && (best < 0 || cards[i].name_height > cards[best].name_height))
                best = i;
        }
        if (best < 0) break;
        int rows = (cards[best].name_height - 4) / ROW_H;
        name_total -= shorten_unit_card_name(b, text_x, &cards[best], rows - 1);
    }

    int overflow = count > 0 && (cols <= 0 || name_total > bottom - y);
    int indicator_y = row_y + 2 < y ? y : row_y + 2;
    int card_space = (overflow ? row_y : bottom) - y;
    int tier[REALMRUN_STACK_MAX_UNITS], cur_h[REALMRUN_STACK_MAX_UNITS];
    int max_cards = 0;
    /* Reserve space for each visible card before adding detail. */
    for (; cols > 0 && max_cards < count; ++max_cards) {
        int height = cards[max_cards].name_height;
        int cost = height + (max_cards ? CARD_GAP : 0);
        if (cost > card_space) break;
        card_space -= cost;
        tier[max_cards] = NAME_ONLY;
        cur_h[max_cards] = height;
    }

    if (overflow && max_cards == 0 && cols > 0) {
        int tight_row_y = bottom - 9;
        if (tight_row_y - y >= 14) {
            row_y = tight_row_y;
            indicator_y = row_y;
            card_space = row_y - y;
        }
        if (cards[0].name_height <= card_space || (card_space - 4) / ROW_H >= 1) {
            if (cards[0].name_height > card_space)
                shorten_unit_card_name(b, text_x, &cards[0], (card_space - 4) / ROW_H);
            tier[0] = NAME_ONLY;
            cur_h[0] = cards[0].name_height;
            max_cards = 1;
            card_space -= cur_h[0];
        }
    }

    for (int i = 0; i < max_cards; ++i) {
        int extra = cards[i].compact_height - cur_h[i];
        if (extra > card_space &&
            !reclaim_unit_name_space(b, text_x, cards, cur_h, max_cards, &card_space, extra, i))
            continue;
        card_space -= extra;
        cur_h[i] = cards[i].compact_height;
        tier[i] = MOVEMENT;
    }
    for (int i = 0; i < max_cards; ++i) {
        int extra = cards[i].min_height - cur_h[i];
        if (tier[i] != MOVEMENT) continue;
        if (extra > card_space &&
            !reclaim_unit_name_space(b, text_x, cards, cur_h, max_cards, &card_space, extra, i))
            continue;
        card_space -= extra;
        cur_h[i] = cards[i].min_height;
        tier[i] = STATS;
    }
    for (int i = 0; i < max_cards; ++i) {
        int extra = cards[i].height - cur_h[i];
        if (tier[i] != STATS || !cards[i].award[0]) continue;
        if (extra > card_space) {
            char folded_label[8 * MAX_COLS + 48];
            snprintf(folded_label, sizeof folded_label, "%s %s", cards[i].label, cards[i].award);
            card_item folded[] = {cards[i].items[0], cards[i].items[1]};
            folded[0].text = folded_label;
            if ((int)strlen(folded_label) <= cols &&
                card_height(b, text_x, folded, 2) <= cur_h[i])
                continue;
            if (!reclaim_unit_name_space(b, text_x, cards, cur_h, max_cards, &card_space, extra, i))
                continue;
        }
        card_space -= extra;
        cur_h[i] = cards[i].height;
        tier[i] = AWARD;
    }
    for (int i = 0; i < max_cards; ++i) {
        char inline_line[8 * MAX_COLS + 96];
        char folded_label[8 * MAX_COLS + 48];
        if (tier[i] == NAME_ONLY && cards[i].items[0].max_rows) {
            const struct {
                const char *stats, *award;
            } candidates[] = {
                {cards[i].compact_stats, cards[i].award},
                {cards[i].compact_stats, NULL},
                {cards[i].mp_stats, cards[i].award},
                {cards[i].mp_stats, NULL},
            };
            card_item inline_item = {inline_line, cards[i].items[0].ink, 1};
            for (size_t j = 0; j < sizeof candidates / sizeof candidates[0]; ++j) {
                const char *award = candidates[j].award;
                if (award && !*award) continue;
                snprintf(inline_line, sizeof inline_line, "%s %s%s%s", cards[i].label,
                         candidates[j].stats, award ? " " : "", award ? award : "");
                if ((int)strlen(inline_line) <= cols &&
                    card_height(b, text_x, &inline_item, 1) <= cur_h[i]) {
                    cards[i].items[0] = inline_item;
                    break;
                }
            }
        }
        if (tier[i] == MOVEMENT)
            cards[i].items[1].text = cards[i].mp_stats;
        if ((tier[i] == MOVEMENT || tier[i] == STATS) && cards[i].award[0]) {
            snprintf(folded_label, sizeof folded_label, "%s %s", cards[i].label, cards[i].award);
            card_item folded[] = {cards[i].items[0], cards[i].items[1]};
            folded[0].text = folded_label;
            if ((int)strlen(folded_label) <= cols &&
                card_height(b, text_x, folded, 2) <= cur_h[i])
                cards[i].items[0] = folded[0];
        }
        int items = tier[i] == NAME_ONLY ? 1 : tier[i] == AWARD ? 3 : 2;
        y = paint_card(b, text_x, y, cur_h[i], cards[i].items, items) + CARD_GAP;
    }

    if (overflow && max_cards < count && indicator_y <= bottom - 8) {
        char more[24];
        int len = snprintf(more, sizeof more, "+%d MORE", count - max_cards);
        if (len > (b->w - 12) / 6)
            len = snprintf(more, sizeof more, "+%d", count - max_cards);
        if (len <= (b->w - 12) / 6)
            title_line(b, indicator_y, GOLD, more);
    }
}

void rr_sidepanel_draw_units(uint32_t *rgba, int w, int h, const realmrun_game *g,
                             int index, int viewer_side, const char *side_name, rr_unit_name_fn name,
                             void *user, const uint8_t rgb[][3])
{
    rr_sidepanel_draw_units_ex(rgba, w, h, g, index, viewer_side, side_name, name, user, rgb, NULL);
}

void rr_sidepanel_draw_units_ex(uint32_t *rgba, int w, int h, const realmrun_game *g,
                                int index, int viewer_side, const char *side_name, rr_unit_name_fn name,
                                void *user, const uint8_t rgb[][3], const rr_units_stats *precomputed)
{
    panel b = {rgba, w, h};
    int narrow = w < 110;
    if (!begin(&b, "UNIT INFORMATION", narrow ? "UNIT" : NULL, "INFORMATION")) return;
    const realmrun_stack *s = NULL;
    if (g && index >= 0 && index < REALMRUN_STACK_POOL && g->stacks.stacks[index].used)
        s = &g->stacks.stacks[index];
    if (!s) {
        draw_no_stack_card(&b, g, viewer_side, side_name, rgb, precomputed);
        return;
    }
    int side = s->side;
    int valid_viewer = valid(viewer_side) && viewer_side < g->side_count;
    int full = viewer_side == -1 || (valid_viewer &&
               (viewer_side == side || realmrun_game_sides_allied(g, viewer_side, side)));
    if (!full &&
        (!valid_viewer || !realmrun_fog_visible(&g->fog, viewer_side, s->x, s->y) ||
         !realmrun_game_stack_visible_to(g, s, viewer_side, 0))) {
        int ux = w < 64 ? CARD_X + 1 : TEXT_X;
        int ucols = columns(&b, ux);
        const char *umsg = ucols < 7 ? "Hidden stack" : "Unknown stack";
        const card_item unknown[] = {{umsg, INK, ucols < 7 ? 2 : 3}};
        int height = card_height(&b, ux, unknown, 1);
        paint_card(&b, ux, FIRST_CARD_Y, height, unknown, 1);
        return;
    }
    int compact = w < 100 && h < 150;
    int text_x = compact ? CARD_X + 1 : TEXT_X;
    char fallback[32];
    if (!side_name || !*side_name) side_name = label(side, NULL, fallback);
    char tile[64], move[20] = "", units[24];
    snprintf(tile, sizeof tile, "Tile %u,%u", (unsigned)s->x, (unsigned)s->y);
    snprintf(units, sizeof units, "Units: %d", s->count);
    const char *mode = NULL;
    if (full) {
        mode = "Unknown";
        switch (s->move_type) {
        case REALMRUN_MOVE_LAND: mode = "Land"; break;
        case REALMRUN_MOVE_NAVAL: mode = "Naval"; break;
        case REALMRUN_MOVE_FLYING: mode = "Flying"; break;
        }
        snprintf(move, sizeof move, compact ? "Mv: %s" : "Move: %s", mode);
    }
    uint32_t accent = tint(rgb, side);
    card_item items[] = {
        {side_name, accent, 8}, {tile, INK, 2}, {move, STEEL, 2}, {units, GOLD, 2},
    };
    int height = card_height(&b, text_x, items, 4);
    int max_hdr = (full && s->count > 0) ? (h - 6 - 14 - 3 - FIRST_CARD_Y)
                                          : (h - 6 - FIRST_CARD_Y);
    if (height > max_hdr) {
        int cols = columns(&b, text_x);
        if (tile[0] && move[0]) {
            char merged[64];
            snprintf(merged, sizeof merged, "%.31s %.19s", tile, move);
            if (wrapped(&b, text_x, 0, 0, merged, 2, 0, 0) == 1) {
                snprintf(tile, sizeof tile, "%s", merged);
                move[0] = '\0';
                height = card_height(&b, text_x, items, 4);
            } else if (mode) {
                snprintf(merged, sizeof merged, "@%u,%u Mv: %s", (unsigned)s->x,
                         (unsigned)s->y, mode);
                if (wrapped(&b, text_x, 0, 0, merged, 2, 0, 0) == 1) {
                    snprintf(tile, sizeof tile, "%s", merged);
                    move[0] = '\0';
                    height = card_height(&b, text_x, items, 4);
                }
            }
        }
        if (height > max_hdr && tile[0] && wrapped(&b, text_x, 0, 0, tile, 2, 0, 0) > 1) {
            snprintf(tile, sizeof tile, "@%u,%u", (unsigned)s->x, (unsigned)s->y);
            height = card_height(&b, text_x, items, 4);
        }
        if (height > max_hdr && wrapped(&b, text_x, 0, 0, units, 2, 0, 0) > 1 && cols < 9) {
            snprintf(units, sizeof units, cols >= 7 ? "Unit:%d" : "U:%d", s->count);
            height = card_height(&b, text_x, items, 4);
        }
        while (height > max_hdr && items[0].max_rows > 1) {
            --items[0].max_rows;
            height = card_height(&b, text_x, items, 4);
        }
        if (height > max_hdr) {
            items[1].max_rows = 1;
            items[2].max_rows = 1;
            height = card_height(&b, text_x, items, 4);
        }
        if (height > max_hdr) {
            tile[0] = '\0';
            height = card_height(&b, text_x, items, 4);
        }
        if (height > max_hdr) {
            move[0] = '\0';
            height = card_height(&b, text_x, items, 4);
        }
    }
    int y = paint_card(&b, text_x, FIRST_CARD_Y, height, items, 4);
    int accent_x = compact ? CARD_X : CARD_X + 1;
    for (int j = FIRST_CARD_Y + 2; j < y - 2 && j < h - CARD_X; ++j)
        pixel(&b, accent_x, j, accent);
    if (full)
        draw_unit_cards(&b, text_x, y + 3, g, s, name, user, precomputed);
}

void rr_sidepanel_draw_setup(uint32_t *rgba, int w, int h, int is_right,
                             const char *display_name, const char *version_str)
{
    panel b = {rgba, w, h};
    int split = !is_right && w < 84;
    if (!begin(&b, is_right ? "DISPLAY" : "WARLORDS III", split ? "WARLORDS" : NULL, "III"))
        return;
    int text_x = w < 64 ? CARD_X + 1 : TEXT_X;
    if (is_right) {
        int cols = columns(&b, text_x);
        const char *panels_msg = w < 106 ? "Panels ON" : "Side Panels: ON";
        const char *aspect_msg = w < 106 ? "4:3: Off" : "Hidden on 4:3";
        const card_item items[] = {
            {cols < 7 ? "Mode:" : "Filter:", STEEL, 1},
            {display_name ? display_name : "", GOLD, 8},
            {panels_msg, INK, 8}, {aspect_msg, STEEL, 8},
        };
        int height = card_height(&b, text_x, items, 4);
        paint_card(&b, text_x, FIRST_CARD_Y, height, items, 4);
    } else {
        char version[64];
        snprintf(version, sizeof version, "realmrun%s%s", version_str && *version_str ? " " : "",
                 version_str ? version_str : "");
        const card_item items[] = {{version, GOLD, 8}, {"64-bit SDL2 Port", INK, 8}};
        int height = card_height(&b, text_x, items, 2);
        int y = paint_card(&b, text_x, FIRST_CARD_Y, height, items, 2);
        controls(&b, y + 4, 1);
    }
}
