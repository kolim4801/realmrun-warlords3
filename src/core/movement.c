/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "movement.h"

#include <stdlib.h>
#include <string.h>

#include "map_render.h" /* REALMRUN_CELL_CLASS / REALMRUN_CELL_ROAD (MAP +1/+9) */

/* Fixed 8-neighbour expansion order (row-major: NW,N,NE,W,E,SW,S,SE). The order
 * is part of the deterministic tie-break, so it must never be reordered. */
static const int DX8[8] = { -1, 0, 1, -1, 1, -1, 0, 1 };
static const int DY8[8] = { -1, -1, -1, 0, 0, 1, 1, 1 };

void realmrun_move_cost_table_neutral(realmrun_move_cost_table *t)
{
    if (!t) return;
    t->from_terrain = 0u;
    for (int mt = 0; mt < REALMRUN_MOVE_TYPE_COUNT; mt++)
        for (int c = 0; c < 256; c++)
            t->enter[mt][c] = REALMRUN_MOVE_STEP_PLACEHOLDER;
    t->road_cost[REALMRUN_MOVE_LAND]   = 1;
    t->road_cost[REALMRUN_MOVE_NAVAL]  = 0u;
    t->road_cost[REALMRUN_MOVE_FLYING] = 0; /* flyers ignore roads */
}

/* --- TERRAIN.DAT movement layer (P1-MOVE-DATA; S-M4-01d/-01e facts only) -- */

/* Length of the printable NUL-terminated tag at `off` (chars ASCII 33..126,
 * NUL within `max` bytes of the slot), or 0 when the slot holds no tag. */
static int terrain_tag_at(const uint8_t *trn, size_t tlen, size_t off, size_t max)
{
    if (off >= tlen || trn[off] < 33u || trn[off] > 126u) return 0;
    size_t k = off + 1u;
    while (k < tlen && k < off + max && trn[k] != 0u) {
        if (trn[k] < 33u || trn[k] > 126u) return 0;
        k++;
    }
    if (k >= tlen || k >= off + max) return 0; /* no NUL inside the slot */
    return (int)(k - off);
}

int realmrun_move_cost_table_from_terrain(realmrun_move_cost_table *t,
                                          const uint8_t *trn, size_t tlen)
{
    if (!t) return 0;
    realmrun_move_cost_table_neutral(t);
    if (!trn || tlen < 8u) return 0;

    /* u16 count@0 bounds the type-tag table (10..22 measured; synthetic
     * fixtures may stay below). Reject a count beyond the measured 22-slot
     * bound or beyond the tags actually present (S-M4-01d negative). */
    unsigned n = (unsigned)trn[0] | ((unsigned)trn[1] << 8);
    if (n < 1u || n > 22u) return 0;
    for (unsigned s = 0; s < n; s++)
        if (terrain_tag_at(trn, tlen, 6u + (size_t)s * 9u, 9u) == 0)
            return 0;

    /* Tail movement-type capability tokens — measured on the owner corpus
     * (P2-TERRAIN-MASKS, 25/25 scenario TERRAIN.DAT, 5 distinct terrain
     * sets): swim/water, naval @434 and flying/wings @443 tokens sit at
     * identical offsets in every file. A blob too short to carry a token,
     * or an unprintable one, means the terrain set lacks that move type. */
    int naval_ok = (tlen > 434u && terrain_tag_at(trn, tlen, 434u, 9u) != 0);
    int fly_ok   = (tlen > 443u && terrain_tag_at(trn, tlen, 443u, 9u) != 0);

    /* Per-slot movement-cost cells — measured (P2-TERRAIN-MASKS): a fixed
     * 22-entry u16-LE small-int table at offset 204, slot-indexed like the
     * type-tag table (values 0..9 across the corpus: plains/floor 0, water
     * 1, hills 2, forest/peaks 4, marsh/desert 6, walls 5, animated 8).
     * The former (?) 0xFF tail masks (448..507) measured corpus-CONSTANT —
     * only @464 (8/9) and @507 (1/0) vary, tracking the city/cave sets —
     * and carry no per-type passability, so per-family blocking still
     * derives from the file's own type-tag text: walls/high rock/animated
     * block everything; peaks/lava and underground chasm water block
     * land+naval UNLESS a measured cost cell proves the slot enterable;
     * surface water is the naval layer (gated by the ship token) and
     * blocks land. */
    char s0[10];
    memset(s0, 0, sizeof(s0));
    {
        int k = 0;
        while (k < 9 && trn[6u + (size_t)k] >= 33u && trn[6u + (size_t)k] <= 126u) {
            char ch = (char)trn[6u + (size_t)k];
            if (ch >= 'A' && ch <= 'Z') ch = (char)(ch + 32);
            s0[k] = ch;
            k++;
        }
    }
    int is_underground = (strncmp(s0, "dng", 3) == 0 ||
                          strncmp(s0, "cav", 3) == 0 ||
                          strncmp(s0, "cit", 3) == 0);

    for (int mt = 0; mt < REALMRUN_MOVE_TYPE_COUNT; mt++)
        for (int s = 0; s < 256; s++)
            t->enter[mt][s] = REALMRUN_COST_IMPASSABLE;
    for (unsigned s = 0; s < n; s++) {
        size_t off = 6u + (size_t)s * 9u;
        char tag[10];
        memset(tag, 0, sizeof(tag));
        for (int k = 0; k < 9; k++) {
            char ch = (char)trn[off + (size_t)k];
            if (ch < 33 || ch > 126) break;
            if (ch >= 'A' && ch <= 'Z') ch = (char)(ch + 32);
            tag[k] = ch;
        }
        /* Measured cost cell for this slot; 0, out-of-scale or absent ->
         * documented placeholder (no invented differentiation). */
        uint16_t slot_c = REALMRUN_MOVE_STEP_PLACEHOLDER;
        {
            size_t co = 204u + (size_t)s * 2u;
            if (co + 1u < tlen) {
                unsigned v = (unsigned)trn[co] | ((unsigned)trn[co + 1u] << 8);
                if (v >= 1u && v <= 9u) slot_c = (uint16_t)v;
            }
        }
        uint16_t land_c  = slot_c;
        uint16_t naval_c = REALMRUN_COST_IMPASSABLE;
        uint16_t fly_c   = fly_ok ? slot_c : REALMRUN_COST_IMPASSABLE;
        if (strstr(tag, "wall") || strstr(tag, "anim") ||
            strstr(tag, "hrock")) {
            land_c = naval_c = fly_c = REALMRUN_COST_IMPASSABLE;
        } else if (strstr(tag, "mnt") || strstr(tag, "mth") ||
                   strstr(tag, "mount") || strstr(tag, "lava") ||
                   strstr(tag, "mag")) {
            land_c = naval_c = REALMRUN_COST_IMPASSABLE;
            /* A measured small-int cell proves the slot enterable (peaks
             * cost 4, lava/magma 1 in the corpus): land enters at the
             * measured cost; without a cell the tag reading blocks. */
            if (slot_c != REALMRUN_MOVE_STEP_PLACEHOLDER)
                land_c = slot_c;
        } else if (strstr(tag, "dngwtr") || strstr(tag, "cav_wtr") ||
                   strstr(tag, "cit_wtr")) {
            land_c = naval_c = REALMRUN_COST_IMPASSABLE;
        } else if (strstr(tag, "water") || strstr(tag, "dwtr") ||
                   strstr(tag, "wtr") || strstr(tag, "shore") ||
                   strstr(tag, "river")) {
            if (is_underground) {
                land_c = naval_c = REALMRUN_COST_IMPASSABLE;
            } else {
                land_c = REALMRUN_COST_IMPASSABLE;
                naval_c = naval_ok ? slot_c : REALMRUN_COST_IMPASSABLE;
            }
        }
        t->enter[REALMRUN_MOVE_LAND][s]   = land_c;
        t->enter[REALMRUN_MOVE_NAVAL][s]  = naval_c;
        t->enter[REALMRUN_MOVE_FLYING][s] = fly_c;
    }
    /* Roads keep the neutral modifier (land cheaper, flying ignores). */
    t->road_cost[REALMRUN_MOVE_LAND]   = 1u;
    t->road_cost[REALMRUN_MOVE_NAVAL]  = 0u;
    t->road_cost[REALMRUN_MOVE_FLYING] = 0u;
    t->from_terrain = 1u;
    return 1;
}

static uint16_t move_tile_cost_impl(const realmrun_move_cost_table *t,
                                    realmrun_move_type mt, const realmrun_map *m,
                                    unsigned x, unsigned y, int slot0_mode)
{
    if (!t || !m || (unsigned)mt >= (unsigned)REALMRUN_MOVE_TYPE_COUNT)
        return REALMRUN_COST_IMPASSABLE;
    if (!realmrun_map_in_map(m, x, y)) return REALMRUN_COST_IMPASSABLE;
    const uint8_t *cell = realmrun_map_cell(m, x, y);
    if (!cell) return REALMRUN_COST_IMPASSABLE;

    unsigned cls = slot0_mode ? (unsigned)(cell[0] & 0x1Fu)
                              : (unsigned)cell[REALMRUN_CELL_CLASS];
    unsigned st_raw  = cell[REALMRUN_CELL_STRUCTURE];
    unsigned st_code = st_raw & 0x3Fu;
    unsigned road = (st_code == 1u) ? 1u
                  : (st_code == 0u ? (unsigned)(cell[REALMRUN_CELL_ROAD] & 0x0Fu) : 0u);
    if (slot0_mode && st_code == REALMRUN_STRUCT_CITY && mt != REALMRUN_MOVE_NAVAL)
        return 2u;
    uint16_t base = t->enter[mt][cls];
    if (slot0_mode && (st_raw & 0x40u) != 0 && mt == REALMRUN_MOVE_LAND &&
        base != REALMRUN_COST_IMPASSABLE && base < 3u)
        base = 3u;
    if (base == REALMRUN_COST_IMPASSABLE) {
        if (slot0_mode && road && mt == REALMRUN_MOVE_LAND && t->road_cost[mt] &&
            t->enter[REALMRUN_MOVE_FLYING][cls] != REALMRUN_COST_IMPASSABLE)
            return t->road_cost[mt];
        return REALMRUN_COST_IMPASSABLE;
    }

    /* Road modifier: a nonzero road nibble lowers the enter cost to road_cost
     * when that is enabled (nonzero) and cheaper. Never crosses impassability. */
    uint16_t rc = t->road_cost[mt];
    if (road && rc && rc < base) return rc;
    return base;
}

uint16_t realmrun_move_tile_cost(const realmrun_move_cost_table *t,
                                 realmrun_move_type mt, const realmrun_map *m,
                                 unsigned x, unsigned y)
{
    return move_tile_cost_impl(t, mt, m, x, y, 0);
}

uint16_t realmrun_move_tile_cost_slot0(const realmrun_move_cost_table *t,
                                       realmrun_move_type mt, const realmrun_map *m,
                                       unsigned x, unsigned y)
{
    return move_tile_cost_impl(t, mt, m, x, y, 1);
}

/* ------------------------------------------------------------------ */
/* Dijkstra over the in-map grid with a bounded integer-bucket queue    */
/* (Dial's algorithm). No priority heap, no allocation in the search    */
/* loop: one block is allocated here and reused for the whole search.   */
/* ------------------------------------------------------------------ */
typedef struct {
    uint32_t *dist;   /* best cost per node, UINT32_MAX = unseen */
    int32_t  *prev;   /* came-from node, -1 = none */
    uint8_t  *inq;    /* 1 = currently queued */
    uint8_t  *settled;/* 1 = final cost known */
    int32_t  *bnext;  /* intrusive FIFO bucket list: next node, -1 = end */
    int32_t  *bprev;  /* intrusive FIFO bucket list: prev node, -1 = head */
    int32_t  *head;   /* per-bucket head node, -1 = empty */
    int32_t  *tail;   /* per-bucket tail node, -1 = empty */
    uint32_t  mod;    /* bucket count = max step cost + 1 */
    size_t    cells;
} dijkstra;

/* Largest finite step cost in the table for move type `mt` (terrain + road), so
 * Dial's modulus can cover every edge length. Public so callers can size the
 * heap-free scratch (realmrun_path_scratch_bytes). */
uint32_t realmrun_move_cost_table_max_step(const realmrun_move_cost_table *t,
                                           realmrun_move_type mt)
{
    if (!t || (unsigned)mt >= (unsigned)REALMRUN_MOVE_TYPE_COUNT) return 0;
    uint32_t mx = 0;
    for (int c = 0; c < 256; c++) {
        uint16_t v = t->enter[mt][c];
        if (v != REALMRUN_COST_IMPASSABLE && v > mx) mx = v;
    }
    if (t->road_cost[mt] > mx) mx = t->road_cost[mt];
    /* slot0_mode synthesizes costs up to 2 (city) and 3 (woods overlay 0x40),
     * so Dial's modulus (max_step + 1) must always accommodate at least 3. */
    if (mx < 3u) mx = 3u;
    return mx;
}

/* Checked size_t multiply/add: once *ok is cleared it stays cleared and every
 * result is 0, so an overflow anywhere in the byte-size sum poisons the whole
 * result. Keeps realmrun_path_scratch_bytes from ever returning a wrapped size
 * (which a caller would then undersize a buffer to). */
static size_t ck_mul(size_t a, size_t b, int *ok)
{
    if (!*ok) return 0;
    if (a != 0 && b > SIZE_MAX / a) { *ok = 0; return 0; }
    return a * b;
}

static size_t ck_add(size_t a, size_t b, int *ok)
{
    if (!*ok) return 0;
    if (a > SIZE_MAX - b) { *ok = 0; return 0; }
    return a + b;
}

size_t realmrun_path_scratch_bytes(size_t cells, uint32_t max_step)
{
    int ok = 1;
    size_t u32 = sizeof(uint32_t);
    size_t mod   = ck_add((size_t)max_step, 1u, &ok); /* >=1 even when every step is free */
    size_t cell4 = ck_mul(ck_mul(4u, cells, &ok), u32, &ok); /* dist, prev, bnext, bprev */
    size_t bkt   = ck_mul(ck_mul(2u, mod, &ok), u32, &ok);   /* head, tail */
    size_t flags = ck_mul(2u, cells, &ok);                   /* inq, settled */
    size_t total = ck_add(cell4, bkt, &ok);
    total = ck_add(total, flags, &ok);
    total = ck_add(total, u32 - 1u, &ok);                    /* align the base to the 4-byte arrays */
    /* 0 = unrepresentable: the caller cannot size a buffer for this (cells,
     * max_step), so dj_place / the finders reject it instead of trusting a wrap. */
    return ok ? total : 0;
}

/* Carves the dijkstra working arrays out of caller-owned `buf` (no allocation).
 * Returns 1 on success, 0 if `buf` is NULL or `size` is too small. The 4-byte
 * arrays are placed first from a 4-byte-aligned base, then the 1-byte arrays, so
 * no interior padding is needed. */
static int dj_place(dijkstra *d, void *buf, size_t size, size_t cells, uint32_t max_step)
{
    memset(d, 0, sizeof(*d));
    size_t need = realmrun_path_scratch_bytes(cells, max_step);
    /* need == 0 means the size overflowed size_t: reject so a wrapped size can
     * never satisfy `size < need` and let the search carve oversized arrays. */
    if (!buf || need == 0 || size < need) return 0;
    d->cells = cells;
    d->mod = max_step + 1; /* >=1 even when every step is free */

    uintptr_t a = sizeof(uint32_t) - 1u;
    uint8_t *p = (uint8_t *)(((uintptr_t)buf + a) & ~a);
    d->dist  = (uint32_t *)p; p += cells * sizeof(uint32_t);
    d->prev  = (int32_t *)p;  p += cells * sizeof(int32_t);
    d->bnext = (int32_t *)p;  p += cells * sizeof(int32_t);
    d->bprev = (int32_t *)p;  p += cells * sizeof(int32_t);
    d->head  = (int32_t *)p;  p += (size_t)d->mod * sizeof(int32_t);
    d->tail  = (int32_t *)p;  p += (size_t)d->mod * sizeof(int32_t);
    d->inq     = p;           p += cells;
    d->settled = p;           p += cells;

    for (size_t i = 0; i < cells; i++) {
        d->dist[i] = UINT32_MAX;
        d->prev[i] = -1;
        d->inq[i] = 0;
        d->settled[i] = 0;
    }
    for (uint32_t b = 0; b < d->mod; b++) { d->head[b] = -1; d->tail[b] = -1; }
    return 1;
}

static void bucket_remove(dijkstra *d, int32_t node, uint32_t dist)
{
    uint32_t b = dist % d->mod;
    int32_t pr = d->bprev[node], nx = d->bnext[node];
    if (pr >= 0) d->bnext[pr] = nx; else d->head[b] = nx;
    if (nx >= 0) d->bprev[nx] = pr; else d->tail[b] = pr;
}

static void bucket_append(dijkstra *d, int32_t node, uint32_t dist)
{
    uint32_t b = dist % d->mod;
    d->bnext[node] = -1;
    d->bprev[node] = d->tail[b];
    if (d->tail[b] >= 0) d->bnext[d->tail[b]] = node; else d->head[b] = node;
    d->tail[b] = node;
}

/* Runs the search from `src`, settling nodes whose cost is <= cap until
 * stop_dst is settled (negative = full flood). Fills d->dist / d->prev.
 * `cap` is the hard distance limit (UINT32_MAX = none). */
static void dj_run_mode_fog(dijkstra *d, const realmrun_map *m,
                        const realmrun_move_cost_table *t, realmrun_move_type mt,
                        unsigned sx, unsigned sy, uint32_t cap, int slot0_mode,
                        realmrun_tile_explored_fn is_explored,
                        const void *explored_ctx, uint16_t unk_cost,
                        realmrun_tile_explored_fn is_blocked,
                        const void *blocked_ctx,
                        realmrun_tile_blocked_fn is_turn_blocked,
                        const void *turn_blocked_ctx, uint32_t turn_budget, uint32_t turn_max_mp,
                        int32_t stop_dst)
{
    int turn_aware = (is_turn_blocked != NULL || turn_budget > 0u || turn_max_mp > 0u);
    unsigned W = m->width, H = m->height;
    int32_t src = (int32_t)(sy * W + sx);
    d->dist[src] = 0;
    bucket_append(d, src, 0);
    d->inq[src] = 1;
    size_t queued = 1;
    uint32_t cur = 0;

    while (queued > 0) {
        /* Advance to the next non-empty bucket. Every queued node has distance
         * in [cur, cur + mod - 1], so at most `mod` buckets are scanned. */
        uint32_t scanned = 0;
        while (d->head[cur % d->mod] < 0 && scanned <= d->mod) { cur++; scanned++; }
        if (d->head[cur % d->mod] < 0) break; /* defensive: nothing live */

        int32_t node = d->head[cur % d->mod];
        bucket_remove(d, node, cur);
        d->inq[node] = 0;
        queued--;
        if (d->settled[node]) continue; /* defensive: no stale entries expected */
        d->settled[node] = 1;
        if (stop_dst >= 0 && node == stop_dst) break;
        /* d->dist[node] == cur here. */

        unsigned nx = (unsigned)node % W, ny = (unsigned)node / W;
        for (int k = 0; k < 8; k++) {
            int tx = (int)nx + DX8[k], ty = (int)ny + DY8[k];
            if (tx < 0 || ty < 0 || (unsigned)tx >= W || (unsigned)ty >= H) continue;
            int32_t nb = (int32_t)((unsigned)ty * W + (unsigned)tx);
            if (d->settled[nb]) continue;
            if (is_blocked && is_blocked(blocked_ctx, (unsigned)tx, (unsigned)ty)) continue;
            uint16_t step = (is_explored && !is_explored(explored_ctx, (unsigned)tx, (unsigned)ty))
                ? unk_cost
                : move_tile_cost_impl(t, mt, m, (unsigned)tx, (unsigned)ty, slot0_mode);
            if (step == REALMRUN_COST_IMPASSABLE) continue;
            uint32_t eff_step = (turn_aware && step == 0u) ? 1u : step;
            if (turn_aware) {
                if (cur < turn_budget) {
                    uint32_t rem = turn_budget - cur;
                    if (eff_step > rem ||
                        (is_turn_blocked && is_turn_blocked(turn_blocked_ctx, (unsigned)tx, (unsigned)ty))) {
                        if (turn_max_mp == 0u || eff_step > turn_max_mp) continue;
                        eff_step = rem + eff_step;
                    }
                } else {
                    if (turn_max_mp == 0u || eff_step > turn_max_mp) continue;
                    uint32_t rem = turn_max_mp - ((cur - turn_budget) % turn_max_mp);
                    if (eff_step > rem)
                        eff_step = rem + eff_step;
                }
            }
            if (eff_step > cap - cur) continue;
            uint32_t nd = cur + eff_step;
            if (nd < d->dist[nb]) {
                if (d->inq[nb]) { bucket_remove(d, nb, d->dist[nb]); }
                else { queued++; }
                d->dist[nb] = nd;
                d->prev[nb] = node;
                bucket_append(d, nb, nd);
                d->inq[nb] = 1;
            }
        }
    }
}

static void dj_run_mode(dijkstra *d, const realmrun_map *m,
                        const realmrun_move_cost_table *t, realmrun_move_type mt,
                        unsigned sx, unsigned sy, uint32_t cap, int slot0_mode)
{ dj_run_mode_fog(d, m, t, mt, sx, sy, cap, slot0_mode, NULL, NULL, 0u, NULL, NULL, NULL, NULL, 0u, 0u, -1); }

static void dj_run(dijkstra *d, const realmrun_map *m,
                   const realmrun_move_cost_table *t, realmrun_move_type mt,
                   unsigned sx, unsigned sy, uint32_t cap)
{
    dj_run_mode(d, m, t, mt, sx, sy, cap, 0);
}

static int endpoints_ok(const realmrun_map *m, unsigned sx, unsigned sy,
                        unsigned dx, unsigned dy)
{
    return realmrun_map_in_map(m, sx, sy) && realmrun_map_in_map(m, dx, dy);
}

realmrun_err realmrun_path_find_scratch(const realmrun_map *m,
                                        const realmrun_move_cost_table *t,
                                        realmrun_move_type mt,
                                        unsigned sx, unsigned sy,
                                        unsigned dx, unsigned dy,
                                        uint32_t max_cost,
                                        realmrun_point *out, size_t out_cap,
                                        size_t *out_len, uint32_t *out_cost,
                                        realmrun_path_scratch *scratch)
{
    if (!m || !t || !out || !out_len || !scratch ||
        (unsigned)mt >= (unsigned)REALMRUN_MOVE_TYPE_COUNT)
        return REALMRUN_E_INVALID;
    if (!endpoints_ok(m, sx, sy, dx, dy)) return REALMRUN_E_INVALID;

    unsigned W = m->width, H = m->height;
    size_t cells = (size_t)W * H;
    if (cells == 0) return REALMRUN_E_INVALID;

    /* Trivial path: already at the destination (no scratch needed). */
    if (sx == dx && sy == dy) {
        if (out_cap < 1) return REALMRUN_E_OVERRUN;
        out[0].x = (uint16_t)sx; out[0].y = (uint16_t)sy;
        *out_len = 1;
        if (out_cost) *out_cost = 0;
        return REALMRUN_OK;
    }

    dijkstra d;
    if (!dj_place(&d, scratch->buf, scratch->size, cells,
                  realmrun_move_cost_table_max_step(t, mt)))
        return REALMRUN_E_NOMEM; /* scratch NULL or too small for this map/table */
    uint32_t cap = max_cost ? max_cost : UINT32_MAX;
    dj_run(&d, m, t, mt, sx, sy, cap);

    int32_t dst = (int32_t)(dy * W + dx);
    if (!d.settled[dst]) return REALMRUN_E_NOT_FOUND;

    /* Count path length by walking prev[], then write START..DEST forwards. */
    size_t len = 0;
    for (int32_t n = dst; n >= 0; n = d.prev[n]) len++;
    if (len > out_cap) return REALMRUN_E_OVERRUN;
    size_t i = len;
    for (int32_t n = dst; n >= 0; n = d.prev[n]) {
        i--;
        out[i].x = (uint16_t)((unsigned)n % W);
        out[i].y = (uint16_t)((unsigned)n / W);
    }
    *out_len = len;
    if (out_cost) *out_cost = d.dist[dst];
    return REALMRUN_OK;
}

realmrun_err realmrun_path_find_fog_blocked_scratch(const realmrun_map *m,
                                            const realmrun_move_cost_table *t,
                                            realmrun_move_type mt,
                                            int slot0_mode,
                                            realmrun_tile_explored_fn is_explored,
                                            const void *explored_ctx,
                                            uint16_t unk_cost,
                                            realmrun_tile_explored_fn is_blocked,
                                            const void *blocked_ctx,
                                            unsigned sx, unsigned sy,
                                            unsigned dx, unsigned dy,
                                            uint32_t max_cost,
                                            realmrun_point *out, size_t out_cap,
                                            size_t *out_len, uint32_t *out_cost,
                                            realmrun_path_scratch *scratch)
{
    return realmrun_path_find_fog_blocked_turn_scratch(m, t, mt, slot0_mode,
                    is_explored, explored_ctx, unk_cost, is_blocked, blocked_ctx,
                    NULL, NULL, 0u, 0u, sx, sy, dx, dy, max_cost, out, out_cap,
                    out_len, out_cost, scratch);
}

realmrun_err realmrun_path_find_fog_blocked_turn_scratch(const realmrun_map *m,
                                            const realmrun_move_cost_table *t,
                                            realmrun_move_type mt,
                                            int slot0_mode,
                                            realmrun_tile_explored_fn is_explored,
                                            const void *explored_ctx,
                                            uint16_t unk_cost,
                                            realmrun_tile_explored_fn is_blocked,
                                            const void *blocked_ctx,
                                            realmrun_tile_blocked_fn is_turn_blocked,
                                            const void *turn_blocked_ctx,
                                            uint32_t turn_budget,
                                            uint32_t turn_max_mp,
                                            unsigned sx, unsigned sy,
                                            unsigned dx, unsigned dy,
                                            uint32_t max_cost,
                                            realmrun_point *out, size_t out_cap,
                                            size_t *out_len, uint32_t *out_cost,
                                            realmrun_path_scratch *scratch)
{
    if (!m || !t || !out || !out_len ||
        (unsigned)mt >= (unsigned)REALMRUN_MOVE_TYPE_COUNT)
        return REALMRUN_E_INVALID;
    if (!endpoints_ok(m, sx, sy, dx, dy) || (is_explored && unk_cost == 0u))
        return REALMRUN_E_INVALID;

    unsigned W = m->width, H = m->height;
    size_t cells = (size_t)W * H;
    if (cells == 0) return REALMRUN_E_INVALID;

    if (sx == dx && sy == dy) {
        if (out_cap < 1) return REALMRUN_E_OVERRUN;
        out[0].x = (uint16_t)sx; out[0].y = (uint16_t)sy;
        *out_len = 1;
        if (out_cost) *out_cost = 0;
        return REALMRUN_OK;
    }
    if (is_blocked && is_blocked(blocked_ctx, dx, dy)) return REALMRUN_E_NOT_FOUND;

    uint32_t max_step = realmrun_move_cost_table_max_step(t, mt);
    if (is_explored && unk_cost != REALMRUN_COST_IMPASSABLE && unk_cost > max_step)
        max_step = unk_cost;
    if (is_turn_blocked || turn_budget > 0u || turn_max_mp > 0u) {
        max_step = max_step < 1u ? 1u : max_step;
        /* Reserve one more value for the bucket count. */
        uint32_t max_wait = (turn_max_mp > turn_budget) ? turn_max_mp : turn_budget;
        if (max_wait >= UINT32_MAX - max_step) return REALMRUN_E_INVALID;
        max_step += max_wait;
    }

    void *owned_buf = NULL;
    void *buf;
    size_t sz;
    if (scratch) {
        buf = scratch->buf;
        sz = scratch->size;
    } else {
        size_t need = realmrun_path_scratch_bytes(cells, max_step);
        if (need == 0) return REALMRUN_E_NOMEM;
        owned_buf = malloc(need);
        if (!owned_buf) return REALMRUN_E_NOMEM;
        buf = owned_buf;
        sz = need;
    }

    dijkstra d;
    if (!dj_place(&d, buf, sz, cells, max_step)) {
        free(owned_buf);
        return REALMRUN_E_NOMEM;
    }
    int32_t dst = (int32_t)(dy * W + dx);
    dj_run_mode_fog(&d, m, t, mt, sx, sy, max_cost ? max_cost : UINT32_MAX,
                    slot0_mode ? 1 : 0, is_explored, explored_ctx, unk_cost,
                    is_blocked, blocked_ctx, is_turn_blocked, turn_blocked_ctx,
                    turn_budget, turn_max_mp, dst);
    if (!d.settled[dst]) {
        free(owned_buf);
        return REALMRUN_E_NOT_FOUND;
    }

    /* Count backwards, then write START..DEST forwards. */
    size_t len = 0;
    for (int32_t n = dst; n >= 0; n = d.prev[n]) len++;
    if (len > out_cap) {
        free(owned_buf);
        return REALMRUN_E_OVERRUN;
    }
    size_t i = len;
    for (int32_t n = dst; n >= 0; n = d.prev[n]) {
        i--;
        out[i].x = (uint16_t)((unsigned)n % W);
        out[i].y = (uint16_t)((unsigned)n / W);
    }
    *out_len = len;
    if (out_cost) *out_cost = d.dist[dst];
    free(owned_buf);
    return REALMRUN_OK;
}

realmrun_err realmrun_path_find_fog_scratch(const realmrun_map *m,
                                            const realmrun_move_cost_table *t,
                                            realmrun_move_type mt,
                                            int slot0_mode,
                                            realmrun_tile_explored_fn is_explored,
                                            const void *explored_ctx,
                                            uint16_t unk_cost,
                                            unsigned sx, unsigned sy,
                                            unsigned dx, unsigned dy,
                                            uint32_t max_cost,
                                            realmrun_point *out, size_t out_cap,
                                            size_t *out_len, uint32_t *out_cost,
                                            realmrun_path_scratch *scratch)
{ return realmrun_path_find_fog_blocked_scratch(m, t, mt, slot0_mode, is_explored, explored_ctx, unk_cost, NULL, NULL, sx, sy, dx, dy, max_cost, out, out_cap, out_len, out_cost, scratch); }

static realmrun_err path_flood_scratch_mode(const realmrun_map *m,
                                            const realmrun_move_cost_table *t,
                                            realmrun_move_type mt,
                                            unsigned sx, unsigned sy,
                                            uint32_t max_cost,
                                            realmrun_path_scratch *scratch,
                                            realmrun_path_flood *out,
                                            int slot0_mode)
{
    if (!m || !t || !scratch || !out ||
        (unsigned)mt >= (unsigned)REALMRUN_MOVE_TYPE_COUNT)
        return REALMRUN_E_INVALID;
    if (!realmrun_map_in_map(m, sx, sy)) return REALMRUN_E_INVALID;

    unsigned W = m->width, H = m->height;
    size_t cells = (size_t)W * H;
    if (cells == 0) return REALMRUN_E_INVALID;

    /* One flood over the caller's scratch; dj_place validates size (no heap). The
     * working arrays persist in scratch->buf after we return, so the view in *out
     * stays valid until the caller reuses the block. */
    dijkstra d;
    if (!dj_place(&d, scratch->buf, scratch->size, cells,
                  realmrun_move_cost_table_max_step(t, mt)))
        return REALMRUN_E_NOMEM; /* scratch NULL or too small for this map/table */
    uint32_t cap = max_cost ? max_cost : UINT32_MAX;
    dj_run_mode(&d, m, t, mt, sx, sy, cap, slot0_mode);

    out->dist    = d.dist;
    out->prev    = d.prev;
    out->settled = d.settled;
    out->width   = W;
    out->height  = H;
    out->sx      = sx;
    out->sy      = sy;
    return REALMRUN_OK;
}

realmrun_err realmrun_path_flood_scratch(const realmrun_map *m,
                                         const realmrun_move_cost_table *t,
                                         realmrun_move_type mt,
                                         unsigned sx, unsigned sy,
                                         uint32_t max_cost,
                                         realmrun_path_scratch *scratch,
                                         realmrun_path_flood *out)
{
    return path_flood_scratch_mode(m, t, mt, sx, sy, max_cost, scratch, out, 0);
}

realmrun_err realmrun_path_flood_scratch_slot0(const realmrun_map *m,
                                               const realmrun_move_cost_table *t,
                                               realmrun_move_type mt,
                                               unsigned sx, unsigned sy,
                                               uint32_t max_cost,
                                               realmrun_path_scratch *scratch,
                                               realmrun_path_flood *out)
{
    return path_flood_scratch_mode(m, t, mt, sx, sy, max_cost, scratch, out, 1);
}

realmrun_err realmrun_path_flood_fog_blocked_turn_scratch(
    const realmrun_map *m, const realmrun_move_cost_table *t,
    realmrun_move_type mt, int slot0_mode,
    realmrun_tile_explored_fn is_explored, const void *explored_ctx,
    uint16_t unk_cost, realmrun_tile_explored_fn is_blocked,
    const void *blocked_ctx, realmrun_tile_blocked_fn is_turn_blocked,
    const void *turn_blocked_ctx, uint32_t turn_budget, uint32_t turn_max_mp,
    unsigned sx, unsigned sy, uint32_t max_cost,
    realmrun_path_scratch *scratch, realmrun_path_flood *out)
{
    if (!m || !t || !scratch || !out ||
        (unsigned)mt >= (unsigned)REALMRUN_MOVE_TYPE_COUNT ||
        !realmrun_map_in_map(m, sx, sy) || (is_explored && unk_cost == 0u))
        return REALMRUN_E_INVALID;
    unsigned W = m->width, H = m->height;
    size_t cells = (size_t)W * H;
    if (cells == 0) return REALMRUN_E_INVALID;

    uint32_t max_step = realmrun_move_cost_table_max_step(t, mt);
    if (is_explored && unk_cost != REALMRUN_COST_IMPASSABLE && unk_cost > max_step)
        max_step = unk_cost;
    if (is_turn_blocked || turn_budget > 0u || turn_max_mp > 0u) {
        max_step = max_step < 1u ? 1u : max_step;
        uint32_t max_wait = (turn_max_mp > turn_budget) ? turn_max_mp : turn_budget;
        if (max_wait >= UINT32_MAX - max_step) return REALMRUN_E_INVALID;
        max_step += max_wait;
    }
    dijkstra d;
    if (!dj_place(&d, scratch->buf, scratch->size, cells, max_step))
        return REALMRUN_E_NOMEM;
    dj_run_mode_fog(&d, m, t, mt, sx, sy, max_cost ? max_cost : UINT32_MAX,
                    slot0_mode ? 1 : 0, is_explored, explored_ctx, unk_cost,
                    is_blocked, blocked_ctx, is_turn_blocked, turn_blocked_ctx,
                    turn_budget, turn_max_mp, -1);
    out->dist = d.dist; out->prev = d.prev; out->settled = d.settled;
    out->width = W; out->height = H; out->sx = sx; out->sy = sy;
    return REALMRUN_OK;
}

realmrun_err realmrun_path_flood_route(const realmrun_path_flood *fl,
                                       unsigned dx, unsigned dy,
                                       realmrun_point *out, size_t out_cap,
                                       size_t *out_len, uint32_t *out_cost)
{
    if (!fl || !out || !out_len || !fl->dist || !fl->prev || !fl->settled)
        return REALMRUN_E_INVALID;
    if (dx >= fl->width || dy >= fl->height) return REALMRUN_E_INVALID;

    unsigned W = fl->width;
    int32_t dst = (int32_t)(dy * W + dx);
    if (!fl->settled[dst]) return REALMRUN_E_NOT_FOUND;

    /* Count path length by walking prev[], then write SOURCE..DEST forwards —
     * the exact reconstruction realmrun_path_find_scratch performs, so the route
     * (including the trivial source==dest case: len 1, cost 0) is byte-identical. */
    size_t len = 0;
    for (int32_t n = dst; n >= 0; n = fl->prev[n]) len++;
    if (len > out_cap) return REALMRUN_E_OVERRUN;
    size_t i = len;
    for (int32_t n = dst; n >= 0; n = fl->prev[n]) {
        i--;
        out[i].x = (uint16_t)((unsigned)n % W);
        out[i].y = (uint16_t)((unsigned)n / W);
    }
    *out_len = len;
    if (out_cost) *out_cost = fl->dist[dst];
    return REALMRUN_OK;
}

realmrun_err realmrun_path_find(const realmrun_map *m,
                                const realmrun_move_cost_table *t,
                                realmrun_move_type mt,
                                unsigned sx, unsigned sy,
                                unsigned dx, unsigned dy,
                                uint32_t max_cost,
                                realmrun_point *out, size_t out_cap,
                                size_t *out_len, uint32_t *out_cost)
{
    /* Heap wrapper: allocate a scratch block, run the heap-free search, free it.
     * Behaviour and signature are unchanged from the original finder. Validate
     * args/endpoints and serve the trivial start==dest path BEFORE allocating, so
     * bad input and a zero-length query cost no heap (as the original finder did)
     * and return the same error codes the scratch finder would. */
    if (!m || !t || !out || !out_len ||
        (unsigned)mt >= (unsigned)REALMRUN_MOVE_TYPE_COUNT)
        return REALMRUN_E_INVALID;
    if (!endpoints_ok(m, sx, sy, dx, dy)) return REALMRUN_E_INVALID;

    size_t cells = (size_t)m->width * m->height;
    if (cells == 0) return REALMRUN_E_INVALID;

    if (sx == dx && sy == dy) {
        if (out_cap < 1) return REALMRUN_E_OVERRUN;
        out[0].x = (uint16_t)sx; out[0].y = (uint16_t)sy;
        *out_len = 1;
        if (out_cost) *out_cost = 0;
        return REALMRUN_OK;
    }

    size_t need = realmrun_path_scratch_bytes(cells,
                      realmrun_move_cost_table_max_step(t, mt));
    void *buf = malloc(need);
    if (!buf) return REALMRUN_E_NOMEM;
    realmrun_path_scratch sc = { buf, need };
    realmrun_err e = realmrun_path_find_scratch(m, t, mt, sx, sy, dx, dy, max_cost,
                                                out, out_cap, out_len, out_cost, &sc);
    free(buf);
    return e;
}

realmrun_err realmrun_path_find_slot0(const realmrun_map *m,
                                      const realmrun_move_cost_table *t,
                                      realmrun_move_type mt,
                                      unsigned sx, unsigned sy,
                                      unsigned dx, unsigned dy,
                                      uint32_t max_cost,
                                      realmrun_point *out, size_t out_cap,
                                      size_t *out_len, uint32_t *out_cost)
{
    if (!m || !t || !out || !out_len ||
        (unsigned)mt >= (unsigned)REALMRUN_MOVE_TYPE_COUNT)
        return REALMRUN_E_INVALID;
    if (!endpoints_ok(m, sx, sy, dx, dy)) return REALMRUN_E_INVALID;

    unsigned W = m->width, H = m->height;
    size_t cells = (size_t)W * H;
    if (cells == 0) return REALMRUN_E_INVALID;

    if (sx == dx && sy == dy) {
        if (out_cap < 1) return REALMRUN_E_OVERRUN;
        out[0].x = (uint16_t)sx; out[0].y = (uint16_t)sy;
        *out_len = 1;
        if (out_cost) *out_cost = 0;
        return REALMRUN_OK;
    }

    size_t need = realmrun_path_scratch_bytes(cells,
                      realmrun_move_cost_table_max_step(t, mt));
    void *buf = malloc(need);
    if (!buf) return REALMRUN_E_NOMEM;
    dijkstra d;
    if (!dj_place(&d, buf, need, cells, realmrun_move_cost_table_max_step(t, mt))) {
        free(buf);
        return REALMRUN_E_NOMEM;
    }
    uint32_t cap = max_cost ? max_cost : UINT32_MAX;
    dj_run_mode(&d, m, t, mt, sx, sy, cap, 1);

    int32_t dst = (int32_t)(dy * W + dx);
    if (!d.settled[dst]) {
        free(buf);
        return REALMRUN_E_NOT_FOUND;
    }
    size_t len = 0;
    for (int32_t n = dst; n >= 0; n = d.prev[n]) len++;
    if (len > out_cap) {
        free(buf);
        return REALMRUN_E_OVERRUN;
    }
    size_t i = len;
    for (int32_t n = dst; n >= 0; n = d.prev[n]) {
        i--;
        out[i].x = (uint16_t)((unsigned)n % W);
        out[i].y = (uint16_t)((unsigned)n / W);
    }
    *out_len = len;
    if (out_cost) *out_cost = d.dist[dst];
    free(buf);
    return REALMRUN_OK;
}

realmrun_err realmrun_reachable(const realmrun_map *m,
                                const realmrun_move_cost_table *t,
                                realmrun_move_type mt,
                                unsigned sx, unsigned sy,
                                uint32_t budget,
                                uint8_t *out_reachable, uint32_t *out_dist)
{
    if (!m || !t || !out_reachable || (unsigned)mt >= (unsigned)REALMRUN_MOVE_TYPE_COUNT)
        return REALMRUN_E_INVALID;
    if (!realmrun_map_in_map(m, sx, sy)) return REALMRUN_E_INVALID;

    unsigned W = m->width, H = m->height;
    size_t cells = (size_t)W * H;
    if (cells == 0) return REALMRUN_E_INVALID;

    uint32_t max_step = realmrun_move_cost_table_max_step(t, mt);
    void *buf = malloc(realmrun_path_scratch_bytes(cells, max_step));
    if (!buf) return REALMRUN_E_NOMEM;
    dijkstra d;
    if (!dj_place(&d, buf, realmrun_path_scratch_bytes(cells, max_step), cells, max_step)) {
        free(buf);
        return REALMRUN_E_NOMEM;
    }
    dj_run(&d, m, t, mt, sx, sy, budget);

    for (size_t i = 0; i < cells; i++) {
        int reach = d.settled[i] && d.dist[i] <= budget;
        out_reachable[i] = reach ? 1u : 0u;
        if (out_dist) out_dist[i] = reach ? d.dist[i] : UINT32_MAX;
    }
    free(buf);
    return REALMRUN_OK;
}

static size_t path_turn_reach_mode(const realmrun_map *m,
                                   const realmrun_move_cost_table *t,
                                   realmrun_move_type mt,
                                   const realmrun_point *path, size_t len,
                                   uint32_t budget, int slot0_mode)
{
    if (!m || !t || !path || len == 0) return 0;
    uint32_t spent = 0;
    size_t reached = 1; /* always keep the start */
    for (size_t i = 1; i < len; i++) {
        uint16_t step = move_tile_cost_impl(t, mt, m, path[i].x, path[i].y, slot0_mode);
        if (step == REALMRUN_COST_IMPASSABLE) break;
        if (step > budget - spent) break; /* overflow-safe: no fractional tile */
        spent += step;
        reached = i + 1;
    }
    return reached;
}

size_t realmrun_path_turn_reach(const realmrun_map *m,
                                const realmrun_move_cost_table *t,
                                realmrun_move_type mt,
                                const realmrun_point *path, size_t len,
                                uint32_t budget)
{
    return path_turn_reach_mode(m, t, mt, path, len, budget, 0);
}

size_t realmrun_path_turn_reach_slot0(const realmrun_map *m,
                                      const realmrun_move_cost_table *t,
                                      realmrun_move_type mt,
                                      const realmrun_point *path, size_t len,
                                      uint32_t budget)
{
    return path_turn_reach_mode(m, t, mt, path, len, budget, 1);
}
