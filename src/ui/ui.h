/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_UI_H
#define REALMRUN_UI_H

#include <stddef.h>
#include <stdint.h>
#include "../core/error.h"
#include "../core/sage_res.h"

/* SAGE UI screen/widget engine (T-M3-03). Built ONLY from docs/FORMATS.md
 * §"Tail layout tree (S-M3-01b)" on top of the T-M3-02 reader (src/core/
 * sage_res.*). No SDL: rendering is into an abstract 8-bit 640x480 indexed
 * framebuffer via caller callbacks; the SDL glue (if any) lives in src/platform.
 *
 * What the spec gives us (and what it leaves (?)):
 *  - The section framing continues past the five lookup sections as a chain of
 *    single-record "screen blobs" (recsize == nbytes), ending at a (0,0) dword
 *    pair (main files) or at EOF (editor file). We walk that chain WITHOUT any
 *    recsize cap and expose one screen per single-record blob (invariants 1-2).
 *  - A node is a 44-byte base record of 11 little-endian u32 columns, optionally
 *    followed by a variable inline payload whose framing is (?). col0 = numeric
 *    class code (vocab {1,2,3,4,5,6,10,17,18,19,21,23,27,...}); col1 = id;
 *    the geometry columns are class-dependent (polymorphic): the spec documents
 *    class 19 as x@col2 y@col3 w@col5 h@col6 and class 1 as w@col9 h@col10, with
 *    col8 = font id. Every other column, and every other class's field map, is
 *    (?) and kept RAW in node.cols[] — never guessed (invariant 3).
 *  - Geometry is u32 pixels in the fixed 640x480 render space, fitting the
 *    ABSOLUTE envelope (leaning absolute, (?)); we clamp every rect and every
 *    hit-test point to that 640x480 canvas (invariant 5).
 *  - No portable parent/child link survives the memory dump, so the tree is
 *    rebuilt from rect CONTAINMENT (a documented heuristic, isolated in one
 *    function); node order within a blob is the pre-order/sibling walk.
 *
 * Memory. Like sage_res, this borrows the caller's buffer: the realmrun_sage_res
 * (and its backing bytes) must outlive the realmrun_ui. The engine allocates
 * nothing on the heap; screens and nodes live in fixed pools inside the caller-
 * allocated realmrun_ui (which is ~2 MiB, so allocate it once on the heap or as
 * static storage, not on a small stack). */

#define REALMRUN_UI_CANVAS_W  REALMRUN_SAGE_WIDTH   /* 640 */
#define REALMRUN_UI_CANVAS_H  REALMRUN_SAGE_HEIGHT  /* 480 */

#define REALMRUN_UI_NODE_COLS        11u /* u32 columns in the 44-byte base record */
#define REALMRUN_UI_NODE_BASE        44u /* bytes in the base record (11 * 4) */
#define REALMRUN_UI_NODE_SPRITE_COLS 6u  /* u32 columns in a cls=17 sprite node */
#define REALMRUN_UI_NODE_SPRITE_BASE 24u /* bytes in a cls=17 sprite node (6 * 4) */

/* Fixed-pool bounds (War3.RES carries 137 screen/dialog blobs in Sec 5..141;
 * S-M3-02b). */
#define REALMRUN_UI_MAX_SCREENS 144
#define REALMRUN_UI_MAX_NODES   16384
#define REALMRUN_UI_STACK_MAX   32

/* Horizontal text alignment for cls=18 / cls=19 nodes (cols[9] in {0, 1, 2};
 * S-M3-02b §1). */
typedef enum {
    REALMRUN_UI_ALIGN_LEFT   = 0,
    REALMRUN_UI_ALIGN_CENTER = 1,
    REALMRUN_UI_ALIGN_RIGHT  = 2
} realmrun_ui_align;

/* Integer rect in 640x480 space. Signed so a clamp/intersection is well defined
 * even when a raw u32 field is garbage (a dumped host pointer, per S-M3-01). */
typedef struct {
    int x, y, w, h;
} realmrun_ui_rect;

/* One parsed widget node (a 44-byte base record, or 24-byte for cls=17 sprite
 * nodes, + an optional inline payload). */
typedef struct {
    uint32_t cols[REALMRUN_UI_NODE_COLS]; /* raw LE columns (6 for cls=17, else 11) */

    uint32_t class_code;  /* cols[0]: numeric widget class (switch on this) */
    uint32_t id;          /* cols[1]: node id / ordinal within the blob */
    uint32_t fontid;      /* cols[8]: per-node font id (?) — indexes the font dir */
    uint32_t align;       /* cls=18/19 cols[9] horizontal align (0=L, 1=C, 2=R) */

    realmrun_ui_rect rect;    /* class-switched x,y,w,h (+ Sec 4 ox,oy & cls=18/19 align) */
    realmrun_ui_rect clamped; /* rect intersected with the 640x480 canvas */

    size_t payload_off;   /* absolute file offset of the inline payload (0 = none) */
    size_t payload_len;   /* bytes of inline payload consumed after the base record */

    int parent;           /* node index of the containing node, or -1 (top-level) */
    int depth;            /* tree depth derived from the containment chain (0 = top) */
} realmrun_ui_node;

/* One screen/dialog = one single-record blob in the framed chain. */
typedef struct {
    size_t section_index; /* index of this blob in the framed-section walk */
    size_t blob_off;      /* file offset of the node stream (the single record) */
    size_t blob_len;      /* node-stream length in bytes (== recsize == nbytes) */
    realmrun_ui_rect canvas; /* 640x480 (the fixed render space every tree lays out in) */

    int node_begin;       /* first node index in realmrun_ui.nodes for this screen */
    int node_count;       /* number of nodes belonging to this screen */
    int modal;            /* set by the screen stack when pushed modal */
} realmrun_ui_screen;

/* Policy for the variable inline payload that may follow a node's 44-byte base.
 * The REAL framing is (?) in S-M3-01b (the length is not a cleanly isolated
 * field), so the engine never guesses it: with no policy (NULL fn) every node is
 * exactly 44 bytes (the base record, no payload consumed). A caller that knows
 * the framing (e.g. a test driving a synthetic fixture, or T-M3-04 once Proton
 * comparison resolves it) supplies a function returning the payload byte count.
 * `base` is the already-parsed node, `after` points at the first byte past its
 * base record, `avail` is how many bytes remain in the blob; the engine advances
 * 44 + min(returned, avail) and never reads past the blob. */
typedef size_t (*realmrun_ui_payload_fn)(const realmrun_ui_node *base,
                                         const uint8_t *after, size_t avail,
                                         void *user);

typedef struct {
    realmrun_ui_payload_fn payload_fn; /* NULL -> 44-byte stride, no payload */
    void *payload_user;
} realmrun_ui_opts;

/* The engine context: borrows `res`, owns the fixed screen/node pools. */
typedef struct {
    const realmrun_sage_res *res; /* borrowed; must outlive this struct */

    realmrun_ui_screen screens[REALMRUN_UI_MAX_SCREENS];
    size_t screen_count;

    realmrun_ui_node nodes[REALMRUN_UI_MAX_NODES];
    int node_count;

    int truncated; /* set if a pool filled up and some data was dropped */
} realmrun_ui;

/* ---- build (a,b,c) ------------------------------------------------------- */

/* Walks the single-record screen-blob chain in `res` (no recsize cap, per
 * S-M3-01b invariants 1-2), parses each blob's node stream (44-byte base records
 * by class code, plus any inline payload per `opts`), and rebuilds each screen's
 * widget tree by rect containment. `opts` may be NULL (defaults: no payload).
 * screen_count == 0 is a valid result (a file with no layout blobs). Returns
 * REALMRUN_E_INVALID on bad args, else REALMRUN_OK. */
realmrun_err realmrun_ui_build(realmrun_ui *ui, const realmrun_sage_res *res,
                               const realmrun_ui_opts *opts);

/* Extracts the node's inline-payload label: the first NUL-terminated printable
 * ASCII run (>= REALMRUN_SAGE_MIN_STRING chars) inside its payload, truncated at
 * the first NUL (post-NUL bytes ignored — S-M3-01 rule 5 / invariant 4). Always
 * NUL-terminates `out`. REALMRUN_E_NOT_FOUND if the node has no payload label. */
/* Per-class inline payload length policy from S-M3-02b §1 (total record size
 * minus the 44-B base record, or 0 for 24-B cls=17 sprite and 44-B cls=19
 * dynamic label nodes: cls=1->88, cls=3->68, cls=4->132, cls=5->128,
 * cls=6->120, cls=11->60, cls=12->60 [8 when avail==8], cls=13->20, cls=14->8,
 * cls=18->64, cls=20->4, cls=21->132). Pass in realmrun_ui_opts.payload_fn to
 * walk multi-class screens such as War3.RES Sec 11 / Blob 6 (SetupScr.pcx). */
size_t realmrun_ui_s_m3_02b_payload(const realmrun_ui_node *base,
                                    const uint8_t *after, size_t avail,
                                    void *user);

/* Look up a parsed screen by its .RES section index (e.g. 11 for Sec 11 /
 * Blob 6 SetupScr.pcx), or NULL if absent. */
const realmrun_ui_screen *realmrun_ui_find_section(const realmrun_ui *ui,
                                                   size_t section_index);

/* Look up the first node with `node->id == id` on `scr`, or NULL if absent. */
const realmrun_ui_node *realmrun_ui_find_node(const realmrun_ui *ui,
                                              const realmrun_ui_screen *scr,
                                              uint32_t id);

realmrun_err realmrun_ui_node_label(const realmrun_ui *ui,
                                    const realmrun_ui_node *node,
                                    char *out, size_t out_size);

/* ---- geometry helpers (e) ------------------------------------------------ */

/* Intersect `r` with the 640x480 canvas (clamp overflow; empty -> zero w/h). */
realmrun_ui_rect realmrun_ui_clamp_rect(realmrun_ui_rect r);

/* Clamp a point into the canvas: x -> [0,639], y -> [0,479]. */
void realmrun_ui_clamp_point(int *x, int *y);

/* Computes the left-edge X coordinate for a horizontal anchor `anchor_x` and
 * `width` given `align` (0 = left at anchor_x, 1 = centered on anchor_x,
 * 2 = right-aligned at anchor_x; S-M3-02b §1). Overflow-safe in int64. */
int realmrun_ui_align_x(int anchor_x, int width, uint32_t align);

/* Returns `node->rect` (which already includes cls=18 / cls=19 col[9]
 * horizontal alignment for `node->rect.w`) re-aligned to `width` when
 * `width > 0` (or `node->rect` with non-negative width when `width <= 0`). */
realmrun_ui_rect realmrun_ui_node_aligned_rect(const realmrun_ui_node *node,
                                               int width);

/* ---- hit-testing (e) ----------------------------------------------------- */

/* Deepest-rect-wins hit test on `scr`: clamps (x,y) to the canvas, then returns
 * the node index (into ui->nodes) of the deepest node whose clamped rect
 * contains the point, tie-broken by latest node order (front-most). -1 if none
 * (including an empty screen). */
int realmrun_ui_hit(const realmrun_ui *ui, const realmrun_ui_screen *scr,
                    int x, int y);

/* ---- screen stack (d) ---------------------------------------------------- */

typedef struct {
    realmrun_ui_screen *items[REALMRUN_UI_STACK_MAX];
    int count;
} realmrun_ui_stack;

void realmrun_ui_stack_init(realmrun_ui_stack *s);
/* Push `scr` as the new top; `modal` sets scr->modal. Returns 0 on success,
 * -1 if full or on bad args. */
int realmrun_ui_stack_push(realmrun_ui_stack *s, realmrun_ui_screen *scr, int modal);
/* Pop and return the former top (NULL if empty). */
realmrun_ui_screen *realmrun_ui_stack_pop(realmrun_ui_stack *s);
/* Current top without removing it (NULL if empty). */
realmrun_ui_screen *realmrun_ui_stack_top(const realmrun_ui_stack *s);
/* 1 if the top screen is modal (blocks the screens beneath it), else 0. */
int realmrun_ui_stack_top_is_modal(const realmrun_ui_stack *s);

/* ---- renderer (f) -------------------------------------------------------- */

/* Placeholder draw callback for one node's bitmap art / text. Invoked with the
 * node and its clamped on-canvas rect; the framebuffer is 8-bit indexed, 640
 * bytes per row, REALMRUN_UI_CANVAS_H rows. Real fonts/bitmaps arrive in T-M3-04;
 * until then these let a caller stub or record what would be drawn. */
typedef void (*realmrun_ui_draw_cb)(uint8_t *fb, const realmrun_ui *ui,
                                    const realmrun_ui_screen *scr,
                                    const realmrun_ui_node *node,
                                    realmrun_ui_rect dst, void *user);

typedef struct {
    uint8_t fill;   /* palette index each node's interior is filled with */
    uint8_t border; /* palette index for the 1px node border */
    realmrun_ui_draw_cb bitmap; /* per node (future: resolve picts\ by index); may be NULL */
    realmrun_ui_draw_cb text;   /* per node that carries an inline label; may be NULL */
    void *user;
} realmrun_ui_render_opts;

/* Renders `scr` into `fb` (REALMRUN_UI_CANVAS_W*REALMRUN_UI_CANVAS_H bytes, 8-bit
 * indexed). Nodes are drawn in pre-order (node order), so children paint over
 * their parents. For each node: fill + border its clamped rect (skipping empty
 * rects), invoke the bitmap callback, and — if the node has an inline label and
 * a text callback is set — invoke the text callback. `fb` is never written
 * outside the canvas. `opts` may be NULL (fill=1, border=15, no callbacks). */
void realmrun_ui_render(const realmrun_ui *ui, const realmrun_ui_screen *scr,
                        uint8_t *fb, const realmrun_ui_render_opts *opts);

/* ---- input routing + focus (g) ------------------------------------------- */

typedef enum {
    REALMRUN_UI_PTR_DOWN = 0,
    REALMRUN_UI_PTR_UP,
    REALMRUN_UI_PTR_MOVE
} realmrun_ui_ptr_event;

typedef struct {
    int hovered; /* node under the pointer after the last MOVE (-1 none) */
    int focused; /* focused node (set on DOWN, moved by focus_next/prev) (-1 none) */
    int pressed; /* node captured on DOWN until the next UP (-1 none) */
} realmrun_ui_input;

void realmrun_ui_input_init(realmrun_ui_input *in);

/* Routes one pointer event at (x,y) to `scr` and returns the hit node index
 * (-1 none). DOWN sets pressed + focused to the hit node; MOVE sets hovered; UP
 * clears pressed (returning the node released over). (x,y) are clamped to the
 * canvas by the hit test. */
int realmrun_ui_input_pointer(realmrun_ui_input *in, const realmrun_ui *ui,
                              const realmrun_ui_screen *scr,
                              realmrun_ui_ptr_event ev, int x, int y);

/* Moves focus to the next / previous focusable node in tree (pre-order) order,
 * wrapping around; returns the newly focused node index (-1 if the screen has no
 * focusable node). A node is focusable when its clamped rect is non-empty. */
int realmrun_ui_input_focus_next(realmrun_ui_input *in, const realmrun_ui *ui,
                                 const realmrun_ui_screen *scr);
int realmrun_ui_input_focus_prev(realmrun_ui_input *in, const realmrun_ui *ui,
                                 const realmrun_ui_screen *scr);

#endif
