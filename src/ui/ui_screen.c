/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "ui.h"

#include <limits.h>
#include <string.h>

/* Explicit little-endian u32 decode (never a misaligned cast): correct on ARM64
 * regardless of char signedness, same contract as src/core/sage_res.c. */
static uint32_t rd_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int is_print(uint8_t b)
{
    return b >= 0x20 && b <= 0x7e;
}

/* ---- geometry helpers ---------------------------------------------------- */

realmrun_ui_rect realmrun_ui_clamp_rect(realmrun_ui_rect r)
{
    /* Work in 64-bit so x+w (x,y,w,h may originate from garbage u32s) can never
     * overflow before we clamp into the canvas. */
    int64_t x0 = r.x, y0 = r.y;
    int64_t x1 = (int64_t)r.x + r.w;
    int64_t y1 = (int64_t)r.y + r.h;

    if (x0 < 0) x0 = 0; else if (x0 > REALMRUN_UI_CANVAS_W) x0 = REALMRUN_UI_CANVAS_W;
    if (y0 < 0) y0 = 0; else if (y0 > REALMRUN_UI_CANVAS_H) y0 = REALMRUN_UI_CANVAS_H;
    if (x1 < 0) x1 = 0; else if (x1 > REALMRUN_UI_CANVAS_W) x1 = REALMRUN_UI_CANVAS_W;
    if (y1 < 0) y1 = 0; else if (y1 > REALMRUN_UI_CANVAS_H) y1 = REALMRUN_UI_CANVAS_H;

    realmrun_ui_rect c;
    c.x = (int)x0;
    c.y = (int)y0;
    c.w = (int)(x1 > x0 ? x1 - x0 : 0);
    c.h = (int)(y1 > y0 ? y1 - y0 : 0);
    return c;
}

void realmrun_ui_clamp_point(int *x, int *y)
{
    if (x) {
        if (*x < 0) *x = 0;
        else if (*x > REALMRUN_UI_CANVAS_W - 1) *x = REALMRUN_UI_CANVAS_W - 1;
    }
    if (y) {
        if (*y < 0) *y = 0;
        else if (*y > REALMRUN_UI_CANVAS_H - 1) *y = REALMRUN_UI_CANVAS_H - 1;
    }
}

static int clamp_i64_to_int(int64_t v)
{
    if (v < (int64_t)INT_MIN) return INT_MIN;
    if (v > (int64_t)INT_MAX) return INT_MAX;
    return (int)v;
}

static int64_t align_x_i64(int64_t anchor_x, int width, uint32_t align)
{
    int64_t w = width > 0 ? (int64_t)width : 0;
    if (align == REALMRUN_UI_ALIGN_CENTER)
        return anchor_x - w / 2;
    if (align == REALMRUN_UI_ALIGN_RIGHT)
        return anchor_x - w;
    return anchor_x;
}

int realmrun_ui_align_x(int anchor_x, int width, uint32_t align)
{
    return clamp_i64_to_int(align_x_i64((int64_t)anchor_x, width, align));
}

realmrun_ui_rect realmrun_ui_node_aligned_rect(const realmrun_ui_node *node,
                                               int width)
{
    realmrun_ui_rect r = { 0, 0, 0, 0 };
    if (!node) return r;
    r = node->rect;
    int w0 = r.w > 0 ? r.w : 0;
    if (width <= 0) {
        r.w = w0;
        return r;
    }
    r.w = width;
    if (node->class_code == 18u || node->class_code == 19u) {
        int64_t anchor_x = r.x;
        if (r.x > INT_MIN && r.x < INT_MAX) {
            if (node->align == REALMRUN_UI_ALIGN_CENTER)
                anchor_x += (int64_t)w0 / 2;
            else if (node->align == REALMRUN_UI_ALIGN_RIGHT)
                anchor_x += (int64_t)w0;
        }
        r.x = clamp_i64_to_int(align_x_i64(anchor_x, width, node->align));
    }
    return r;
}

static int rect_contains_point(realmrun_ui_rect r, int px, int py)
{
    return px >= r.x && px < r.x + r.w && py >= r.y && py < r.y + r.h;
}

/* Does `outer` fully contain `inner` (both clamped rects)? Empty inner rects are
 * never "contained" (a zero-area node has no place in the tree). */
static int rect_contains_rect(realmrun_ui_rect outer, realmrun_ui_rect inner)
{
    if (inner.w <= 0 || inner.h <= 0) return 0;
    return inner.x >= outer.x && inner.y >= outer.y &&
           inner.x + inner.w <= outer.x + outer.w &&
           inner.y + inner.h <= outer.y + outer.h;
}

static int64_t rect_area(realmrun_ui_rect r)
{
    if (r.w <= 0 || r.h <= 0) return 0;
    return (int64_t)r.w * (int64_t)r.h;
}

/* ---- node parsing (44-byte base record, or 24-byte for cls=17) ---------- */

/* Extracts x,y,w,h from the raw columns by class code (S-M3-01b + S-M3-02b).
 * class 1 (container/panel) carries w,h in cols 9,10; class 17 (24-byte static
 * sprite node: cls=17, id, x, y, flag, sec2_idx) resolves w,h from Sec 2 when
 * available (else 0,0); class 19 / default carries w,h in cols 5,6. */
static realmrun_ui_rect rect_for_class(const realmrun_sage_res *res,
                                       const uint32_t c[REALMRUN_UI_NODE_COLS])
{
    realmrun_ui_rect r;
    r.x = (int)c[2];
    r.y = (int)c[3];
    if (c[0] == 1u || c[0] == 21u) { /* class 1 (panel) & class 21 (push-button): w,h in cols 9,10 */
        r.w = (int)c[9];
        r.h = (int)c[10];
    } else if (c[0] == 17u) { /* class 17: 24-B sprite node; w,h in Sec 2 rec c[5] */
        r.w = 0;
        r.h = 0;
        if (res && res->section_count > 2 && res->sections[2].recsize == 32u) {
            uint32_t idx = c[5];
            const uint8_t *rec = realmrun_sage_res_record(res, &res->sections[2], idx);
            if (rec && idx > 0) {
                uint32_t sw = rd_u32(rec + 16);
                uint32_t sh = rd_u32(rec + 20);
                if (sw <= REALMRUN_UI_CANVAS_W && sh <= REALMRUN_UI_CANVAS_H) {
                    r.w = (int)sw;
                    r.h = (int)sh;
                }
            }
        }
    } else {                 /* class 19 / default: cols 5,6 (documented) */
        r.w = (int)c[5];
        r.h = (int)c[6];
        if (c[0] != 18u && c[0] != 19u &&
            (c[5] == 0u || c[6] == 0u ||
             c[5] > REALMRUN_UI_CANVAS_W || c[6] > REALMRUN_UI_CANVAS_H) &&
            c[9] > 0u && c[9] <= REALMRUN_UI_CANVAS_W &&
            c[10] > 0u && c[10] <= REALMRUN_UI_CANVAS_H) {
            r.w = (int)c[9];
            r.h = (int)c[10];
        }
    }
    return r;
}

static size_t parse_node(const realmrun_sage_res *res, const uint8_t *base,
                         realmrun_ui_rect frame, realmrun_ui_node *n)
{
    uint32_t cls = rd_u32(base);
    size_t ncols = (cls == 17u) ? REALMRUN_UI_NODE_SPRITE_COLS : REALMRUN_UI_NODE_COLS;
    for (unsigned k = 0; k < ncols; k++)
        n->cols[k] = rd_u32(base + k * 4u);
    for (unsigned k = (unsigned)ncols; k < REALMRUN_UI_NODE_COLS; k++)
        n->cols[k] = 0;

    n->class_code = n->cols[0];
    n->id = n->cols[1];
    n->fontid = (cls == 17u) ? 0u : n->cols[8];
    if ((n->class_code == 18u || n->class_code == 19u) &&
        n->cols[9] <= REALMRUN_UI_ALIGN_RIGHT) {
        n->align = n->cols[9];
    } else {
        n->align = REALMRUN_UI_ALIGN_LEFT;
    }

    n->rect = rect_for_class(res, n->cols);
    /* S-M3-02b §1: Sec 4 modal dialog widget coordinates are dialog-relative;
     * shift by the dialog frame origin (ox, oy) into 640x480 screen space, and
     * apply cls=18/19 col[9] horizontal alignment to the stored rect before
     * clamping so parenting, hit-testing, and rendering use the aligned rect.
     * Do the coordinate math in int64_t and clamp to int so malformed u32s
     * never overflow signed int. */
    int64_t x = (int64_t)n->rect.x + (int64_t)frame.x;
    int64_t y = (int64_t)n->rect.y + (int64_t)frame.y;
    if (n->class_code == 18u || n->class_code == 19u)
        x = align_x_i64(x, n->rect.w, n->align);
    n->rect.x = clamp_i64_to_int(x);
    n->rect.y = clamp_i64_to_int(y);
    n->clamped = realmrun_ui_clamp_rect(n->rect);
    n->payload_off = 0;
    n->payload_len = 0;
    n->parent = -1;
    n->depth = 0;
    return (cls == 17u) ? REALMRUN_UI_NODE_SPRITE_BASE : REALMRUN_UI_NODE_BASE;
}

/* ---- widget tree by rect containment (documented heuristic) -------------- */

/* The ONE function that encodes the containment rule (parent/child is (?) in
 * S-M3-01b — no portable link field survives the memory dump). Parent of node i
 * = the tightest (smallest-area) node whose clamped rect fully encloses i's.
 * A valid parent must be strictly more enclosing than i, i.e. larger area, or
 * equal area but an earlier node index (pre-order: the outer opens first). That
 * "strictly more enclosing" rule makes the relation acyclic even when two nodes
 * share identical rects. Ties on the smallest area are broken toward the later
 * node index (the most recently opened enclosing node is the immediate parent). */
static int find_parent(const realmrun_ui *ui, const realmrun_ui_screen *scr, int i)
{
    const realmrun_ui_node *ni = &ui->nodes[i];
    realmrun_ui_rect ri = ni->clamped;
    if (ri.w <= 0 || ri.h <= 0) return -1; /* degenerate node: no parent */
    int64_t ai = rect_area(ri);

    int best = -1;
    int64_t best_area = 0;
    for (int jj = 0; jj < scr->node_count; jj++) {
        int j = scr->node_begin + jj;
        if (j == i) continue;
        const realmrun_ui_node *nj = &ui->nodes[j];
        if (!rect_contains_rect(nj->clamped, ri)) continue;
        int64_t aj = rect_area(nj->clamped);
        /* strictly more enclosing than i */
        if (!(aj > ai || (aj == ai && j < i))) continue;
        if (best == -1 || aj < best_area || (aj == best_area && j > best)) {
            best = j;
            best_area = aj;
        }
    }
    return best;
}

/* Depth = length of the parent chain, with a hard iteration cap so a malformed
 * (theoretically impossible) cycle can never spin. */
static int depth_of(const realmrun_ui *ui, int i)
{
    int d = 0;
    int guard = ui->node_count + 1;
    int p = ui->nodes[i].parent;
    while (p != -1 && guard-- > 0) {
        d++;
        p = ui->nodes[p].parent;
    }
    return d;
}

static void build_tree(realmrun_ui *ui, const realmrun_ui_screen *scr)
{
    for (int jj = 0; jj < scr->node_count; jj++) {
        int i = scr->node_begin + jj;
        ui->nodes[i].parent = find_parent(ui, scr, i);
    }
    for (int jj = 0; jj < scr->node_count; jj++) {
        int i = scr->node_begin + jj;
        ui->nodes[i].depth = depth_of(ui, i);
    }
}

/* ---- blob-chain walk + build -------------------------------------------- */

/* Resolves the screen/dialog frame rect for section `section_index` from Sec 4
 * (the modal dialog table: 32-B records of `8 x u32 = (id, sec0_idx, blob_id,
 * w, h, x, y, flags)` where `Sec = 4 + blob_id`, S-M3-02b §1). When `(x, y) ==
 * (0, 0)`, the dialog frame is centered on 640x480 at `ox = (640 - w) / 2`,
 * `oy = (480 - h) / 2`; otherwise `(ox, oy) = (x, y)`. Full-screen Sec 3
 * canvases (or unindexed blobs) keep the default `(0, 0, 640, 480)` frame. */
static realmrun_ui_rect dialog_frame_for_section(const realmrun_sage_res *res,
                                                 size_t section_index)
{
    realmrun_ui_rect frame = { 0, 0, REALMRUN_UI_CANVAS_W, REALMRUN_UI_CANVAS_H };
    if (!res || res->section_count <= 4 || section_index < 5) return frame;

    const realmrun_sage_section *sec4 = &res->sections[4];
    if (sec4->recsize != 32u) return frame;

    uint32_t target_blob_id = (uint32_t)(section_index - 4);
    for (size_t i = 1; i < sec4->count; i++) {
        const uint8_t *rec = realmrun_sage_res_record(res, sec4, i);
        if (!rec) continue;
        uint32_t blob_id = rd_u32(rec + 8);
        if (blob_id != target_blob_id) continue;
        uint32_t w = rd_u32(rec + 12);
        uint32_t h = rd_u32(rec + 16);
        uint32_t x = rd_u32(rec + 20);
        uint32_t y = rd_u32(rec + 24);
        if (w > 0 && w <= REALMRUN_UI_CANVAS_W &&
            h > 0 && h <= REALMRUN_UI_CANVAS_H &&
            x <= REALMRUN_UI_CANVAS_W && y <= REALMRUN_UI_CANVAS_H) {
            int ox = (x == 0 && y == 0)
                     ? ((int)REALMRUN_UI_CANVAS_W - (int)w) / 2
                     : (int)x;
            int oy = (x == 0 && y == 0)
                     ? ((int)REALMRUN_UI_CANVAS_H - (int)h) / 2
                     : (int)y;
            frame.x = ox;
            frame.y = oy;
            frame.w = (int)w;
            frame.h = (int)h;
            break;
        }
    }
    return frame;
}

/* Parses one screen blob [off, off+len) into the node pool, filling `scr`. */
static void parse_blob(realmrun_ui *ui, realmrun_ui_screen *scr,
                       const realmrun_ui_opts *opts)
{
    const uint8_t *data = ui->res->data;
    scr->node_begin = ui->node_count;
    scr->node_count = 0;

    size_t pos = 0;
    while (pos + 4 <= scr->blob_len) {
        uint32_t cls = rd_u32(data + scr->blob_off + pos);
        size_t base_len = (cls == 17u) ? REALMRUN_UI_NODE_SPRITE_BASE
                                       : REALMRUN_UI_NODE_BASE;
        if (pos + base_len > scr->blob_len) break;

        if (ui->node_count >= REALMRUN_UI_MAX_NODES) {
            ui->truncated = 1;
            break;
        }
        const uint8_t *base = data + scr->blob_off + pos;
        realmrun_ui_node *n = &ui->nodes[ui->node_count];
        parse_node(ui->res, base, scr->canvas, n);

        /* Optional variable inline payload (framing (?); default none). Clamp
         * to the bytes left in the blob so the parse never reads past it. */
        size_t after_off = pos + base_len;
        size_t avail = scr->blob_len - after_off;
        size_t pay = 0;
        if (opts && opts->payload_fn) {
            pay = opts->payload_fn(n, data + scr->blob_off + after_off, avail,
                                   opts->payload_user);
            if (pay > avail) pay = avail;
        }
        if (pay > 0) {
            n->payload_off = scr->blob_off + after_off;
            n->payload_len = pay;
        }

        ui->node_count++;
        scr->node_count++;
        pos = after_off + pay; /* base (24 for cls=17, else 44) + bounded payload */
    }

    build_tree(ui, scr);
}

realmrun_err realmrun_ui_build(realmrun_ui *ui, const realmrun_sage_res *res,
                               const realmrun_ui_opts *opts)
{
    if (!ui || !res) return REALMRUN_E_INVALID;

    memset(ui, 0, sizeof(*ui));
    ui->res = res;
    ui->screen_count = 0;
    ui->node_count = 0;
    ui->truncated = 0;

    /* The reader walked the framed chain with NO recsize cap (S-M3-01b
     * invariant 1 + S-M3-02b full 142-section walk). A screen/dialog blob is a
     * single-record section (`sec->count == 1`) or an empty 0-widget screen
     * container (`recsize == 0, nbytes == 0` in the blob chain, e.g. War3.RES
     * Sec 55 / Blob 50 and Sec 123 / Blob 118); the five lookup tables
     * (sections 0-4) all have count > 1 and are naturally excluded. */
    for (size_t s = 0; s < res->section_count; s++) {
        const realmrun_sage_section *sec = &res->sections[s];
        int is_empty_blob = (sec->recsize == 0 && sec->nbytes == 0 &&
                             s >= 5 && s + 1 < res->section_count);
        if (sec->count != 1 && !is_empty_blob) continue;
        if (ui->screen_count >= REALMRUN_UI_MAX_SCREENS) {
            ui->truncated = 1;
            break;
        }
        realmrun_ui_screen *scr = &ui->screens[ui->screen_count];
        memset(scr, 0, sizeof(*scr));
        scr->section_index = s;
        scr->blob_off = sec->records_off;
        scr->blob_len = sec->nbytes;
        scr->canvas = dialog_frame_for_section(res, s);
        scr->modal = 0;

        parse_blob(ui, scr, opts);
        ui->screen_count++;
    }

    return REALMRUN_OK;
}

realmrun_err realmrun_ui_node_label(const realmrun_ui *ui,
                                    const realmrun_ui_node *node,
                                    char *out, size_t out_size)
{
    if (!ui || !node || !out || out_size == 0) return REALMRUN_E_INVALID;
    out[0] = '\0';
    if (node->payload_len == 0) return REALMRUN_E_NOT_FOUND;

    const uint8_t *p = ui->res->data + node->payload_off;
    size_t slot = node->payload_len;
    size_t i = 0;
    while (i < slot) {
        if (!is_print(p[i])) { i++; continue; }
        size_t j = i;
        while (j < slot && is_print(p[j])) j++;
        size_t run = j - i;
        if (j < slot && p[j] == 0x00 && run >= REALMRUN_SAGE_MIN_STRING) {
            size_t copy = run < out_size - 1 ? run : out_size - 1;
            memcpy(out, p + i, copy);
            out[copy] = '\0';
            return REALMRUN_OK;
        }
        i = j; /* skip an unterminated / too-short run and keep scanning */
    }
    return REALMRUN_E_NOT_FOUND;
}

/* ---- hit-testing --------------------------------------------------------- */

int realmrun_ui_hit(const realmrun_ui *ui, const realmrun_ui_screen *scr,
                    int x, int y)
{
    if (!ui || !scr) return -1;
    realmrun_ui_clamp_point(&x, &y);

    int best = -1;
    int best_depth = -1;
    for (int jj = 0; jj < scr->node_count; jj++) {
        int i = scr->node_begin + jj;
        const realmrun_ui_node *n = &ui->nodes[i];
        if (n->clamped.w <= 0 || n->clamped.h <= 0) continue;
        if (!rect_contains_point(n->clamped, x, y)) continue;
        /* Deepest wins; tie-break toward the later node (front-most in the
         * pre-order paint sequence). */
        if (n->depth > best_depth || (n->depth == best_depth && i > best)) {
            best = i;
            best_depth = n->depth;
        }
    }
    return best;
}

/* ---- S-M3-02b per-class payload policy + screen/node lookup ------------- */

size_t realmrun_ui_s_m3_02b_payload(const realmrun_ui_node *base,
                                    const uint8_t *after, size_t avail,
                                    void *user)
{
    (void)after;
    (void)user;
    if (!base) return 0;
    switch (base->class_code) {
    case 1u:  return 88u;  /* 132 B total: 44-B base + 88-B inline label/help */
    case 3u:  return 68u;  /* 112 B total: custom region */
    case 4u:  return 132u; /* 176 B total: radio button */
    case 5u:  return 128u; /* 172 B total: checkbox toggle */
    case 6u:  return 120u; /* 164 B total */
    case 11u: return 60u;  /* 104 B total: slider */
    case 12u: return (avail == 8u) ? 8u : 60u; /* 104 B list (52 B variant) */
    case 13u: return 20u;  /* 64 B total */
    case 14u: return 8u;   /* 52 B total: scrollbar */
    case 17u: return 0u;   /* 24 B total: static sprite */
    case 18u: return 64u;  /* 108 B total: static text label */
    case 19u: return 0u;   /* 44 B total: dynamic text label */
    case 20u: return 4u;   /* 48 B total */
    case 21u: return 132u; /* 176 B total: scroll push-button */
    default:  return 0u;
    }
}

const realmrun_ui_screen *realmrun_ui_find_section(const realmrun_ui *ui,
                                                   size_t section_index)
{
    if (!ui) return NULL;
    for (size_t i = 0; i < ui->screen_count; i++) {
        if (ui->screens[i].section_index == section_index)
            return &ui->screens[i];
    }
    return NULL;
}

const realmrun_ui_node *realmrun_ui_find_node(const realmrun_ui *ui,
                                              const realmrun_ui_screen *scr,
                                              uint32_t id)
{
    if (!ui || !scr) return NULL;
    for (int jj = 0; jj < scr->node_count; jj++) {
        const realmrun_ui_node *n = &ui->nodes[scr->node_begin + jj];
        if (n->id == id)
            return n;
    }
    return NULL;
}
