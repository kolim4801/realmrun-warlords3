/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "fog.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

static _Atomic uint64_t g_next_fog_id = 1u;

static uint8_t *explored_bits(const realmrun_fog *f, int side)
{
    return f->bits + (size_t)side * f->stride;
}

static uint8_t *visible_bits(const realmrun_fog *f, int side)
{
    return f->bits + ((size_t)f->side_count + (size_t)side) * f->stride;
}

static uint8_t *own_explored_bits(const realmrun_fog *f, int side)
{
    return f->own_bits + (size_t)side * f->stride;
}

static uint8_t *own_visible_bits(const realmrun_fog *f, int side)
{
    return own_explored_bits(f, side) + (size_t)f->side_count * f->stride;
}

static void bit_set(uint8_t *b, size_t i) { b[i >> 3] |= (uint8_t)(1u << (i & 7u)); }
static int  bit_get(const uint8_t *b, size_t i) { return (b[i >> 3] >> (i & 7u)) & 1u; }

realmrun_err realmrun_fog_init(realmrun_fog *f, int side_count,
                               unsigned width, unsigned height)
{
    if (!f) return REALMRUN_E_INVALID;
    memset(f, 0, sizeof(*f));
    if (side_count <= 0 || width == 0 || height == 0) return REALMRUN_E_INVALID;
    size_t sides = (size_t)side_count;
    size_t w = (size_t)width;
    size_t h = (size_t)height;
    if (sides > SIZE_MAX / sides) return REALMRUN_E_INVALID;
    if (w > SIZE_MAX / h) return REALMRUN_E_INVALID;
    size_t cells = w * h;
    if (cells > SIZE_MAX - 7u) return REALMRUN_E_INVALID;
    size_t stride = (cells + 7u) / 8u;
    if (sides > SIZE_MAX / 2u || (sides * 2u) > SIZE_MAX / stride)
        return REALMRUN_E_INVALID;
    size_t total = sides * 2u * stride;

    f->side_count = side_count;
    f->width = width;
    f->height = height;
    f->cells = cells;
    f->stride = stride;

    f->bits = calloc(1, total); /* all-zero = all unexplored, invisible */
    f->own_bits = calloc(1, total);
    f->ally_matrix = calloc(sides * sides, 1);
    if (!f->bits || !f->own_bits || !f->ally_matrix) {
        realmrun_fog_free(f);
        return REALMRUN_E_NOMEM;
    }
    f->id = atomic_fetch_add_explicit(&g_next_fog_id, 1u, memory_order_relaxed);
    f->gen = 1u;
    return REALMRUN_OK;
}

void realmrun_fog_free(realmrun_fog *f)
{
    if (!f) return;
    free(f->bits);
    free(f->own_bits);
    free(f->ally_matrix);
    memset(f, 0, sizeof(*f));
}

void realmrun_fog_begin_turn(realmrun_fog *f, int side)
{
    if (!f || !f->bits || side < 0 || side >= f->side_count) return;
    f->gen++;
    uint8_t *vis_side = visible_bits(f, side);
    memset(vis_side, 0, f->stride);
    if (!f->ally_matrix || !f->own_bits) {
        if (f->own_bits) memset(own_visible_bits(f, side), 0, f->stride);
        return;
    }

    size_t sides = (size_t)f->side_count;
    uint8_t *own_side = own_visible_bits(f, side);
    uint8_t *exp_side = explored_bits(f, side);
    const uint8_t *side_allies = f->ally_matrix + (size_t)side * sides;
    for (int k = 0; k < f->side_count; k++) {
        if (k == side || !side_allies[k]) continue;
        const uint8_t *ally_vis = own_visible_bits(f, k);
        for (size_t i = 0; i < f->stride; i++) {
            vis_side[i] |= ally_vis[i];
            exp_side[i] |= ally_vis[i];
        }
    }

    int first_dst = 0;
    for (; first_dst < f->side_count; first_dst++) {
        if (first_dst != side && f->ally_matrix[(size_t)first_dst * sides + (size_t)side])
            break;
    }
    if (first_dst == f->side_count) {
        memset(own_side, 0, f->stride);
        return;
    }

    int same_rep[64];
    if (f->side_count <= 64) {
        uint64_t rows[64] = {0};
        for (int dst = 0; dst < f->side_count; dst++) {
            same_rep[dst] = -1;
            const uint8_t *allies = f->ally_matrix + (size_t)dst * sides;
            if (dst == side || !allies[side]) continue;
            for (int k = 0; k < f->side_count; k++) {
                if (k != side && (k == dst || allies[k]))
                    rows[dst] |= UINT64_C(1) << k;
            }
            /* Dependent rows include their own side, so zero rows never match. */
            for (int rep = first_dst; rep < dst; rep++) {
                if (rows[rep] == rows[dst]) {
                    same_rep[dst] = rep;
                    break;
                }
            }
        }
    }

    for (size_t i = 0; i < f->stride; i++) {
        uint8_t cleared = own_side[i];
        if (!cleared) continue;
        own_side[i] = 0u;

        uint8_t any_other = 0u;
        for (int k = 0; k < f->side_count && any_other != cleared; k++) {
            if (k != side) any_other |= own_visible_bits(f, k)[i] & cleared;
        }

        for (int dst = first_dst; dst < f->side_count; dst++) {
            const uint8_t *allies = f->ally_matrix + (size_t)dst * sides;
            if (dst == side || !allies[side]) continue;
            uint8_t keep = own_visible_bits(f, dst)[i] & cleared;
            if (any_other != 0u) {
                if (f->side_count <= 64 && same_rep[dst] >= 0) {
                    /* The earlier row already computed this byte's shared sight. */
                    keep |= visible_bits(f, same_rep[dst])[i] & cleared;
                } else {
                    for (int k = 0; k < f->side_count && keep != cleared; k++) {
                        if (k != dst && k != side && allies[k])
                            keep |= own_visible_bits(f, k)[i] & cleared;
                    }
                }
            }
            uint8_t *vis_dst = visible_bits(f, dst);
            vis_dst[i] = (uint8_t)((vis_dst[i] & (uint8_t)~cleared) | keep);
            explored_bits(f, dst)[i] |= keep;
        }
    }
}

static void reveal_square(const realmrun_fog *f, uint8_t *exp, uint8_t *vis,
                          unsigned cx, unsigned cy, unsigned r)
{
    unsigned lo_x = (cx > r) ? (cx - r) : 0u;
    unsigned lo_y = (cy > r) ? (cy - r) : 0u;
    if (lo_x >= f->width || lo_y >= f->height) return;
    unsigned max_x = f->width - 1u, max_y = f->height - 1u;
    unsigned hi_x = (r >= max_x || cx >= max_x - r) ? max_x : (cx + r);
    unsigned hi_y = (r >= max_y || cy >= max_y - r) ? max_y : (cy + r);

    for (size_t y = lo_y; y <= (size_t)hi_y; y++)
        for (size_t x = lo_x; x <= (size_t)hi_x; x++) {
            size_t i = y * f->width + x;
            bit_set(exp, i);
            bit_set(vis, i);
        }
}

void realmrun_fog_reveal_own(realmrun_fog *f, int side,
                             unsigned cx, unsigned cy, unsigned r)
{
    if (!f || !f->own_bits || side < 0 || side >= f->side_count) return;
    f->gen++;
    reveal_square(f, own_explored_bits(f, side), own_visible_bits(f, side), cx, cy, r);
}

void realmrun_fog_reveal(realmrun_fog *f, int side,
                         unsigned cx, unsigned cy, unsigned r)
{
    if (!f || !f->bits || side < 0 || side >= f->side_count) return;
    f->gen++;
    reveal_square(f, explored_bits(f, side), visible_bits(f, side), cx, cy, r);
    realmrun_fog_reveal_own(f, side, cx, cy, r);
    if (f->ally_matrix) {
        for (int dst = 0; dst < f->side_count; dst++) {
            if (dst != side &&
                f->ally_matrix[(size_t)dst * (size_t)f->side_count + (size_t)side] != 0u)
                reveal_square(f, explored_bits(f, dst), visible_bits(f, dst), cx, cy, r);
        }
    }
}

void realmrun_fog_share(realmrun_fog *f, int dst_side, int src_side)
{
    if (!f || !f->bits || dst_side < 0 || dst_side >= f->side_count ||
        src_side < 0 || src_side >= f->side_count || dst_side == src_side)
        return;
    f->gen++;
    if (f->ally_matrix)
        f->ally_matrix[(size_t)dst_side * (size_t)f->side_count + (size_t)src_side] = 1u;

    uint8_t *dst_explored = explored_bits(f, dst_side);
    uint8_t *dst_visible = visible_bits(f, dst_side);
    const uint8_t *src_explored = f->own_bits ? own_explored_bits(f, src_side)
                                             : explored_bits(f, src_side);
    const uint8_t *src_visible = f->own_bits ? own_visible_bits(f, src_side)
                                            : visible_bits(f, src_side);
    for (size_t i = 0; i < f->stride; i++) {
        dst_explored[i] |= src_explored[i] | src_visible[i];
        dst_visible[i] |= src_visible[i];
    }
}

void realmrun_fog_sync_allies(realmrun_fog *f, const uint8_t *ally_matrix, int side_count)
{
    if (!f || !f->bits || !f->own_bits || !f->ally_matrix || !ally_matrix || side_count <= 0 ||
        side_count != f->side_count || !f->stride ||
        (size_t)side_count > SIZE_MAX / 2u / f->stride ||
        (size_t)side_count > SIZE_MAX / (size_t)side_count)
        return;

    f->gen++;
    for (int a = 0; a < side_count; a++) {
        uint8_t *dst_explored = explored_bits(f, a);
        const uint8_t *src_explored = own_explored_bits(f, a);
        memcpy(visible_bits(f, a), own_visible_bits(f, a), f->stride);
        for (size_t i = 0; i < f->stride; i++)
            dst_explored[i] |= src_explored[i];
        for (int b = 0; b < side_count; b++) {
            size_t idx = (size_t)a * (size_t)side_count + (size_t)b;
            f->ally_matrix[idx] = (a != b && ally_matrix[idx]) ? 1u : 0u;
            if (f->ally_matrix[idx])
                realmrun_fog_share(f, a, b);
        }
    }
}

int realmrun_fog_explored(const realmrun_fog *f, int side, unsigned x, unsigned y)
{
    if (!f || !f->bits || side < 0 || side >= f->side_count || x >= f->width || y >= f->height)
        return 0;
    return bit_get(explored_bits(f, side), (size_t)y * f->width + x);
}

int realmrun_fog_visible(const realmrun_fog *f, int side, unsigned x, unsigned y)
{
    if (!f || !f->bits || side < 0 || side >= f->side_count || x >= f->width || y >= f->height)
        return 0;
    return bit_get(visible_bits(f, side), (size_t)y * f->width + x);
}

int realmrun_fog_has_visible(const realmrun_fog *f, int side)
{
    if (!f || !f->bits || side < 0 || side >= f->side_count) return 0;
    const uint8_t *vis = visible_bits(f, side);
    for (size_t i = 0; i < f->stride; i++) {
        if (vis[i]) return 1;
    }
    return 0;
}

void realmrun_fog_sight_table_neutral(realmrun_fog_sight_table *t)
{
    if (!t) return;
    for (int i = 0; i < REALMRUN_MOVE_TYPE_COUNT; i++)
        t->radius[i] = REALMRUN_FOG_SIGHT;
}

unsigned realmrun_fog_sight_radius(const realmrun_fog_sight_table *t,
                                   int move_type)
{
    if (!t || move_type < 0 || move_type >= REALMRUN_MOVE_TYPE_COUNT)
        return REALMRUN_FOG_SIGHT;
    return t->radius[move_type] ? t->radius[move_type] : REALMRUN_FOG_SIGHT;
}
