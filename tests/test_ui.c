/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "test_util.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "../src/core/sage_res.h"
#include "../src/ui/ui.h"

/* ------------------------------------------------------------------------- *
 * Synthetic fixture (docs/FORMATS.md §"Tail layout tree (S-M3-01b)" ->
 * "Synthetic-fixture recipe"). Built entirely from little-endian constants at
 * test runtime: NO game bytes. It is a valid S-M3-01 file (header + 2-font dir
 * + five multi-record lookup sections) EXTENDED with a tail: a section-3-style
 * canvas table, two single-record screen blobs, an optional (0,0) terminator
 * and an optional "not-flat" string pool.
 *
 * The real inline-payload framing is (?) in S-M3-01b, so this test documents
 * ITS OWN payload-length convention (per the recipe's instruction): for a
 * class-19 node, column 9 is the S-M3-02b horizontal alignment code (0=left,
 * 1=center, 2=right) and a non-zero column 10 holds the inline payload's byte
 * length. The engine itself never reads column 10 as a length (default =
 * 44-byte stride); the convention lives only in the test policy `fx_payload`
 * below. For a class-1 node columns 9/10 are the documented w,h, so the policy
 * is scoped to class 19 to avoid any collision.
 * ------------------------------------------------------------------------- */

#include <limits.h>

#define FILL 0xAA /* non-printable filler / "uninitialised host memory" */

static void put_u32(uint8_t *b, size_t off, uint32_t v)
{
    b[off + 0] = (uint8_t)(v & 0xFF);
    b[off + 1] = (uint8_t)((v >> 8) & 0xFF);
    b[off + 2] = (uint8_t)((v >> 16) & 0xFF);
    b[off + 3] = (uint8_t)((v >> 24) & 0xFF);
}

/* Writes an 11-column 44-byte base node at `off`. */
static void put_node(uint8_t *b, size_t off, const uint32_t cols[11])
{
    for (unsigned k = 0; k < 11; k++)
        put_u32(b, off + k * 4u, cols[k]);
}

/* A framed section header (recsize, nbytes) at `*p`; advances past the header,
 * leaves the caller to fill `nbytes` of records, then the caller calls
 * put_trailer. Returns the records offset. */
static size_t put_hdr(uint8_t *b, size_t *p, uint32_t recsize, uint32_t nbytes)
{
    put_u32(b, *p, recsize);
    put_u32(b, *p + 4, nbytes);
    *p += 8;
    size_t rec_off = *p;
    *p += nbytes;
    return rec_off;
}

static void put_trailer(uint8_t *b, size_t *p)
{
    memset(b + *p, FILL, REALMRUN_SAGE_SECTION_TRAILER);
    *p += REALMRUN_SAGE_SECTION_TRAILER;
}

/* Column templates. */
static void cols_container(uint32_t c[11], uint32_t id)
{
    memset(c, 0, 11 * sizeof(uint32_t));
    c[0] = 1;   c[1] = id;
    c[2] = 0;   c[3] = 0;      /* x,y */
    c[9] = 640; c[10] = 480;   /* class-1 w,h in cols 9,10 (documented) */
}

static void cols_widget19(uint32_t c[11], uint32_t id, uint32_t x, uint32_t y,
                          uint32_t w, uint32_t h, uint32_t fontid,
                          uint32_t align, uint32_t payload_len)
{
    memset(c, 0, 11 * sizeof(uint32_t));
    c[0] = 19;  c[1] = id;
    c[2] = x;   c[3] = y;
    c[5] = w;   c[6] = h;       /* class-19 w,h in cols 5,6 (documented) */
    c[8] = fontid;
    c[9] = align;               /* S-M3-02b col[9] align (0=L, 1=C, 2=R) */
    c[10] = payload_len;        /* test-only payload length convention */
}

/* Builds the fixture into `b` (large enough). `with_pool`: 1 = main-game style
 * ((0,0) terminator + trailing string pool), 0 = editor style (chain runs to
 * EOF, no terminator, no pool). Returns the total byte length. Out-params give
 * useful offsets for the malformed-walk and tail tests. */
typedef struct {
    size_t blob1_hdr; /* file offset of the second screen blob's section header */
    size_t term_off;  /* file offset of the (0,0) chain terminator */
} fx_offsets;

static size_t build_fixture(uint8_t *b, int with_pool, fx_offsets *off)
{
    size_t p = 0;
    memset(b, FILL, 2048);

    /* --- header (40 B) --- */
    memcpy(b, "[SAGE40]", 8);
    put_u32(b, 0x08, 1);        /* version */
    put_u32(b, 0x0c, 0);
    put_u32(b, 0x10, 2);        /* font count */
    put_u32(b, 0x14, 40);       /* font recsize */
    put_u32(b, 0x18, 80);       /* font dir bytes == 2*40 */
    put_u32(b, 0x1c, 0);
    put_u32(b, 0x20, 0x8200);
    put_u32(b, 0x24, 0x5f80abcd);
    p = 40;

    /* --- font dir (2 x 40 B) --- */
    put_u32(b, 0x28 + 0x1c, 1);           /* id */
    memcpy(b + 0x28 + 0x20, "Arial", 6);
    put_u32(b, 0x28 + 40 + 0x1c, 2);      /* id */
    memcpy(b + 0x28 + 40 + 0x20, "Uncial A", 8);
    p = 40 + 80;

    /* --- five multi-record lookup sections (0-4): nrec != 1 so the UI walk
     * excludes them. Content is irrelevant to T-M3-03; just well-framed. --- */
    put_hdr(b, &p, 60, 120); put_trailer(b, &p); /* section 0 */
    put_hdr(b, &p, 52, 104); put_trailer(b, &p); /* section 1 */
    put_hdr(b, &p, 32, 64);  put_trailer(b, &p); /* section 2 */
    size_t s3 = put_hdr(b, &p, 20, 40);          /* section 3: canvas-style */
    put_u32(b, s3 + 8, 640); put_u32(b, s3 + 12, 480);
    put_trailer(b, &p);
    put_hdr(b, &p, 32, 64);  put_trailer(b, &p); /* section 4: geometry */

    /* --- appended section-3-style canvas table for screen 0 (2 records so it
     * is NOT mistaken for a single-record screen blob; recipe step 1) --- */
    size_t cvs = put_hdr(b, &p, 20, 40);
    put_u32(b, cvs + 0, 0); put_u32(b, cvs + 4, 0);
    put_u32(b, cvs + 8, 640); put_u32(b, cvs + 12, 480);
    put_trailer(b, &p);

    /* --- screen blob 0: container + label(+payload) + button (recipe step 2) --- */
    {
        uint32_t c[11];
        uint32_t nbytes = 44u + (44u + 10u) + 44u; /* 142 */
        size_t r = put_hdr(b, &p, nbytes, nbytes);
        size_t o = r;
        cols_container(c, 1);                              put_node(b, o, c); o += 44;
        cols_widget19(c, 2, 40, 40, 200, 16, 1, 0, 10);    put_node(b, o, c); o += 44;
        /* inline payload: NUL-terminated label then non-zero filler (proves the
         * reader stops at the NUL and the 44+payload stride reaches the button) */
        memcpy(b + o, "Hello", 5); b[o + 5] = 0x00;
        memset(b + o + 6, FILL, 4); o += 10;
        cols_widget19(c, 3, 40, 80, 120, 24, 1, 0, 0);     put_node(b, o, c); o += 44;
        (void)o;
        put_trailer(b, &p);
    }

    /* --- screen blob 1: container + one node that overflows the canvas --- */
    if (off) off->blob1_hdr = p;
    {
        uint32_t c[11];
        uint32_t nbytes = 44u + 44u; /* 88 */
        size_t r = put_hdr(b, &p, nbytes, nbytes);
        size_t o = r;
        cols_container(c, 1);                              put_node(b, o, c); o += 44;
        cols_widget19(c, 2, 600, 50, 200, 30, 0, 0, 0);    put_node(b, o, c); o += 44;
        (void)o;
        put_trailer(b, &p);
    }

    if (off) off->term_off = p;
    if (with_pool) {
        put_u32(b, p, 0); put_u32(b, p + 4, 0); p += 8; /* (0,0) chain terminator */
        /* a "not-flat" pool: one filler byte then NUL-separated ASCII tokens */
        b[p++] = 0x07;
        memcpy(b + p, "TESTPOOL", 8); p += 8; b[p++] = 0x00;
        memcpy(b + p, "ABCDEF", 6);   p += 6; b[p++] = 0x00;
    }
    /* editor style (with_pool==0): nothing after blob 1 -> the walk ends at EOF */

    return p;
}

/* Test payload policy: see the header comment. Scoped to class 19. */
static size_t fx_payload(const realmrun_ui_node *n, const uint8_t *after,
                         size_t avail, void *user)
{
    (void)after; (void)user; (void)avail;
    if (n->class_code == 19 && n->cols[10] != 0)
        return n->cols[10];
    return 0;
}

/* ------------------------------------------------------------------------- */

static const realmrun_ui_node *node_at(const realmrun_ui *ui,
                                       const realmrun_ui_screen *scr, int local)
{
    return &ui->nodes[scr->node_begin + local];
}

static void test_chain_and_parse(realmrun_ui *ui)
{
    uint8_t b[2048];
    fx_offsets off;
    size_t len = build_fixture(b, 1, &off);

    realmrun_sage_res res;
    CHECK(realmrun_sage_res_parse(b, len, &res) == REALMRUN_OK);
    /* (0,0) terminator followed by 17 B (>= 12 B) of string pool must stop the
     * section walk at term_off without swallowing the pool as a 9th section. */
    CHECK(res.section_count == 8);
    CHECK(res.tail_off == off.term_off);
    CHECK(res.tail_len == len - off.term_off);
    size_t tlen = 0;
    const uint8_t *tail = realmrun_sage_res_tail(&res, &tlen);
    CHECK(realmrun_sage_res_scan_strings(tail, tlen, 0, NULL, NULL) == 2);

    realmrun_ui_opts opts = { fx_payload, NULL };
    CHECK(realmrun_ui_build(ui, &res, &opts) == REALMRUN_OK);

    /* chain walk w/o recsize cap: exactly the two single-record screen blobs
     * (lookup sections + the 2-record canvas table are excluded). */
    CHECK(ui->screen_count == 2);
    CHECK(ui->truncated == 0);

    const realmrun_ui_screen *s0 = &ui->screens[0];
    CHECK(s0->node_count == 3);

    /* class-switch parse: class-1 container rect from cols 9,10; class-19
     * label/button rect from cols 5,6; fontid from col 8. */
    const realmrun_ui_node *container = node_at(ui, s0, 0);
    CHECK(container->class_code == 1);
    CHECK(container->rect.x == 0 && container->rect.y == 0);
    CHECK(container->rect.w == 640 && container->rect.h == 480);
    CHECK(container->depth == 0 && container->parent == -1);

    const realmrun_ui_node *label = node_at(ui, s0, 1);
    CHECK(label->class_code == 19);
    CHECK(label->rect.x == 40 && label->rect.y == 40);
    CHECK(label->rect.w == 200 && label->rect.h == 16);
    CHECK(label->fontid == 1);
    CHECK(label->depth == 1);
    CHECK(label->parent == s0->node_begin + 0); /* parent = container */

    /* variable payload skipped at the NUL, junk ignored, and the button parses
     * correctly AFTER the payload (proving the 44+payload stride). */
    char buf[64];
    CHECK(realmrun_ui_node_label(ui, label, buf, sizeof(buf)) == REALMRUN_OK);
    CHECK(strcmp(buf, "Hello") == 0);

    const realmrun_ui_node *button = node_at(ui, s0, 2);
    CHECK(button->class_code == 19);
    CHECK(button->rect.x == 40 && button->rect.y == 80);
    CHECK(button->rect.w == 120 && button->rect.h == 24);
    CHECK(button->fontid == 1);
    CHECK(realmrun_ui_node_label(ui, button, buf, sizeof(buf)) == REALMRUN_E_NOT_FOUND);
}

static void test_hit_and_clamp(realmrun_ui *ui)
{
    uint8_t b[2048];
    size_t len = build_fixture(b, 1, NULL);
    realmrun_sage_res res;
    CHECK(realmrun_sage_res_parse(b, len, &res) == REALMRUN_OK);
    realmrun_ui_opts opts = { fx_payload, NULL };
    CHECK(realmrun_ui_build(ui, &res, &opts) == REALMRUN_OK);

    const realmrun_ui_screen *s0 = &ui->screens[0];
    int container = s0->node_begin + 0;
    int label = s0->node_begin + 1;
    int bbutton = s0->node_begin + 2;

    /* deepest-rect-wins: a point in the button hits the button (depth 1), not
     * the enclosing container (depth 0). */
    CHECK(realmrun_ui_hit(ui, s0, 50, 90) == bbutton);
    /* a point inside the label hits the label. */
    CHECK(realmrun_ui_hit(ui, s0, 50, 45) == label);
    /* a point in the container but in neither child hits the container. */
    CHECK(realmrun_ui_hit(ui, s0, 300, 300) == container);

    /* canvas clamp: the overflow node (x+w = 800 > 640) keeps its raw rect but
     * its clamped rect is cut to the canvas. */
    const realmrun_ui_screen *s1 = &ui->screens[1];
    const realmrun_ui_node *overflow = node_at(ui, s1, 1);
    CHECK(overflow->rect.w == 200);           /* raw, as authored */
    CHECK(overflow->clamped.x == 600);
    CHECK(overflow->clamped.w == 40);          /* 640 - 600 */
    CHECK(overflow->clamped.h == 30);

    /* a click past the right edge is clamped into the canvas and still lands on
     * the (clamped) overflow node. */
    int ovf = s1->node_begin + 1;
    CHECK(realmrun_ui_hit(ui, s1, 639, 60) == ovf);
    CHECK(realmrun_ui_hit(ui, s1, 700, 60) == ovf); /* 700 -> clamped 639 */

    int px = 700, py = 500;
    realmrun_ui_clamp_point(&px, &py);
    CHECK(px == 639 && py == 479);
    px = -5; py = -5;
    realmrun_ui_clamp_point(&px, &py);
    CHECK(px == 0 && py == 0);

    /* empty screen / bad args */
    CHECK(realmrun_ui_hit(ui, NULL, 0, 0) == -1);
}

static void test_pool_absent(realmrun_ui *ui)
{
    uint8_t b[2048];
    size_t len = build_fixture(b, 0, NULL); /* editor style: no (0,0), no pool */
    realmrun_sage_res res;
    CHECK(realmrun_sage_res_parse(b, len, &res) == REALMRUN_OK);
    realmrun_ui_opts opts = { fx_payload, NULL };
    CHECK(realmrun_ui_build(ui, &res, &opts) == REALMRUN_OK);
    /* chain ends at EOF; both screens still found. */
    CHECK(ui->screen_count == 2);
    CHECK(ui->screens[0].node_count == 3);
    CHECK(ui->screens[1].node_count == 2);
}

static void test_malformed_blob(realmrun_ui *ui)
{
    uint8_t b[2048];
    fx_offsets off;
    size_t len = build_fixture(b, 1, &off);

    /* Corrupt blob 1's header so nbytes % recsize != 0: the framed walk stops
     * at that section, so only the first screen blob is seen, and nothing is
     * read past the bad header. */
    put_u32(b, off.blob1_hdr + 4, 87); /* was 88 (== recsize); 87 % 88 != 0 */

    realmrun_sage_res res;
    CHECK(realmrun_sage_res_parse(b, len, &res) == REALMRUN_OK);
    realmrun_ui_opts opts = { fx_payload, NULL };
    CHECK(realmrun_ui_build(ui, &res, &opts) == REALMRUN_OK);
    CHECK(ui->screen_count == 1);
}

static void test_default_policy_bounds(realmrun_ui *ui)
{
    /* With the default (NULL) policy the engine never consumes a payload: every
     * node is a 44-byte base record. The label's inline bytes then parse as a
     * (garbage) node, so the third node is NOT the button — proving the payload
     * policy is what makes the stride correct. No over-read either way (ASan). */
    uint8_t b[2048];
    size_t len = build_fixture(b, 1, NULL);
    realmrun_sage_res res;
    CHECK(realmrun_sage_res_parse(b, len, &res) == REALMRUN_OK);
    CHECK(realmrun_ui_build(ui, &res, NULL) == REALMRUN_OK);
    CHECK(ui->screen_count == 2);
    const realmrun_ui_screen *s0 = &ui->screens[0];
    CHECK(s0->node_count == 3);
    /* node 2 under the default stride starts inside "Hello..." -> not the
     * class-19 button at (40,80,120,24). */
    const realmrun_ui_node *n2 = node_at(ui, s0, 2);
    CHECK(!(n2->class_code == 19 && n2->rect.x == 40 && n2->rect.y == 80));
}

static void test_screen_stack(realmrun_ui *ui)
{
    uint8_t b[2048];
    size_t len = build_fixture(b, 1, NULL);
    realmrun_sage_res res;
    CHECK(realmrun_sage_res_parse(b, len, &res) == REALMRUN_OK);
    realmrun_ui_opts opts = { fx_payload, NULL };
    CHECK(realmrun_ui_build(ui, &res, &opts) == REALMRUN_OK);

    realmrun_ui_stack st;
    realmrun_ui_stack_init(&st);
    CHECK(realmrun_ui_stack_top(&st) == NULL);
    CHECK(realmrun_ui_stack_pop(&st) == NULL);

    CHECK(realmrun_ui_stack_push(&st, &ui->screens[0], 0) == 0);
    CHECK(realmrun_ui_stack_top(&st) == &ui->screens[0]);
    CHECK(realmrun_ui_stack_top_is_modal(&st) == 0);

    CHECK(realmrun_ui_stack_push(&st, &ui->screens[1], 1) == 0); /* modal */
    CHECK(realmrun_ui_stack_top(&st) == &ui->screens[1]);
    CHECK(realmrun_ui_stack_top_is_modal(&st) == 1);

    CHECK(realmrun_ui_stack_pop(&st) == &ui->screens[1]);
    CHECK(realmrun_ui_stack_top(&st) == &ui->screens[0]);
    CHECK(realmrun_ui_stack_top_is_modal(&st) == 0);
    CHECK(realmrun_ui_stack_pop(&st) == &ui->screens[0]);
    CHECK(realmrun_ui_stack_top(&st) == NULL);
}

static void test_input_and_focus(realmrun_ui *ui)
{
    uint8_t b[2048];
    size_t len = build_fixture(b, 1, NULL);
    realmrun_sage_res res;
    CHECK(realmrun_sage_res_parse(b, len, &res) == REALMRUN_OK);
    realmrun_ui_opts opts = { fx_payload, NULL };
    CHECK(realmrun_ui_build(ui, &res, &opts) == REALMRUN_OK);

    const realmrun_ui_screen *s0 = &ui->screens[0];
    int container = s0->node_begin + 0;
    int label = s0->node_begin + 1;
    int bbutton = s0->node_begin + 2;

    realmrun_ui_input in;
    realmrun_ui_input_init(&in);
    CHECK(in.focused == -1 && in.pressed == -1 && in.hovered == -1);

    /* pointer down on the button captures + focuses it */
    CHECK(realmrun_ui_input_pointer(&in, ui, s0, REALMRUN_UI_PTR_DOWN, 50, 90) == bbutton);
    CHECK(in.pressed == bbutton && in.focused == bbutton);
    /* move into the container-only area updates hover, keeps the press */
    CHECK(realmrun_ui_input_pointer(&in, ui, s0, REALMRUN_UI_PTR_MOVE, 300, 300) == container);
    CHECK(in.hovered == container && in.pressed == bbutton);
    /* up releases the press */
    CHECK(realmrun_ui_input_pointer(&in, ui, s0, REALMRUN_UI_PTR_UP, 300, 300) == container);
    CHECK(in.pressed == -1);

    /* focus traversal in tree (pre-order == node) order over the 3 focusable
     * nodes, wrapping. */
    realmrun_ui_input_init(&in);
    CHECK(realmrun_ui_input_focus_next(&in, ui, s0) == container);
    CHECK(realmrun_ui_input_focus_next(&in, ui, s0) == label);
    CHECK(realmrun_ui_input_focus_next(&in, ui, s0) == bbutton);
    CHECK(realmrun_ui_input_focus_next(&in, ui, s0) == container); /* wrap */
    CHECK(realmrun_ui_input_focus_prev(&in, ui, s0) == bbutton);   /* wrap back */
    CHECK(realmrun_ui_input_focus_prev(&in, ui, s0) == label);
    CHECK(realmrun_ui_input_focus_prev(&in, ui, s0) == container);

    /* prev from a fresh (no-focus) state goes to the last focusable node. */
    realmrun_ui_input_init(&in);
    CHECK(realmrun_ui_input_focus_prev(&in, ui, s0) == bbutton);
}

/* Renderer: records which nodes got a text / bitmap callback. */
typedef struct { int text_calls; int bitmap_calls; uint32_t last_text_id; } draw_rec;

static void rec_text(uint8_t *fb, const realmrun_ui *ui, const realmrun_ui_screen *scr,
                     const realmrun_ui_node *node, realmrun_ui_rect dst, void *user)
{
    (void)fb; (void)ui; (void)scr; (void)dst;
    draw_rec *d = user;
    d->text_calls++;
    d->last_text_id = node->id;
}

static void rec_bitmap(uint8_t *fb, const realmrun_ui *ui, const realmrun_ui_screen *scr,
                       const realmrun_ui_node *node, realmrun_ui_rect dst, void *user)
{
    (void)fb; (void)ui; (void)scr; (void)node; (void)dst;
    draw_rec *d = user;
    d->bitmap_calls++;
}

static void test_render(realmrun_ui *ui)
{
    uint8_t b[2048];
    size_t len = build_fixture(b, 1, NULL);
    realmrun_sage_res res;
    CHECK(realmrun_sage_res_parse(b, len, &res) == REALMRUN_OK);
    realmrun_ui_opts opts = { fx_payload, NULL };
    CHECK(realmrun_ui_build(ui, &res, &opts) == REALMRUN_OK);

    uint8_t *fb = calloc(1, (size_t)REALMRUN_UI_CANVAS_W * REALMRUN_UI_CANVAS_H);
    CHECK(fb != NULL);
    if (!fb) return;

    draw_rec rec = { 0, 0, 0 };
    realmrun_ui_render_opts ro = { 7, 15, rec_bitmap, rec_text, &rec };
    realmrun_ui_render(ui, &ui->screens[0], fb, &ro);

    /* button interior filled with the fill index (container painted first,
     * button over it — both use fill 7 here). */
    CHECK(fb[(size_t)90 * REALMRUN_UI_CANVAS_W + 50] == 7);
    /* container's left border column is the border index. */
    CHECK(fb[(size_t)240 * REALMRUN_UI_CANVAS_W + 0] == 15);
    /* text callback fired once, for the only node with an inline label. */
    CHECK(rec.text_calls == 1);
    CHECK(rec.last_text_id == 2); /* the label node id */
    /* bitmap callback fired for every drawn node (3 in screen 0). */
    CHECK(rec.bitmap_calls == 3);

    /* NULL opts must still render without a crash or OOB (ASan). */
    memset(fb, 0, (size_t)REALMRUN_UI_CANVAS_W * REALMRUN_UI_CANVAS_H);
    realmrun_ui_render(ui, &ui->screens[1], fb, NULL);

    free(fb);
}

/* S-M3-02b: cls=17 static sprite nodes are 24 B (6 x u32: cls=17, id, x, y,
 * flag, sec2_idx) instead of 44 B, resolving w,h from Sec 2 when indexed. */
static void test_cls17_sprite_stride(realmrun_ui *ui)
{
    uint8_t b[2048];
    size_t p = 0;
    memset(b, FILL, sizeof(b));

    memcpy(b, "[SAGE40]", 8);
    put_u32(b, 0x08, 1);
    put_u32(b, 0x10, 1);
    put_u32(b, 0x14, 40);
    put_u32(b, 0x18, 40);
    put_u32(b, 0x28 + 0x1c, 1);
    memcpy(b + 0x28 + 0x20, "Arial", 6);
    p = 80;

    /* Sec 0..4 lookup tables; Sec 2 holds sprite sub-rects (32 B x 2). */
    put_hdr(b, &p, 60, 120); put_trailer(b, &p); /* Sec 0 */
    put_hdr(b, &p, 52, 104); put_trailer(b, &p); /* Sec 1 */
    size_t s2 = put_hdr(b, &p, 32, 64);          /* Sec 2 */
    memset(b + s2, 0, 64);
    /* Sec 2 rec 1: (id=1, sec0_idx=2, x=0, y=0, w=48, h=48, rx=0, ry=0) */
    put_u32(b, s2 + 32 + 0,  1);
    put_u32(b, s2 + 32 + 4,  2);
    put_u32(b, s2 + 32 + 16, 48);
    put_u32(b, s2 + 32 + 20, 48);
    put_trailer(b, &p);
    put_hdr(b, &p, 20, 40);  put_trailer(b, &p); /* Sec 3 */
    put_hdr(b, &p, 32, 64);  put_trailer(b, &p); /* Sec 4 */

    /* Sec 5 (Blob 0) at exact EOF (0 trailing bytes):
     *   node 0: cls=1 container (44 B)
     *   node 1: cls=17 sprite (24 B, sec2_idx=1 -> 48x48)
     *   node 2: cls=17 sprite (24 B, sec2_idx=0 -> 0x0)
     *   node 3: cls=19 widget (44 B)
     * Total = 44 + 24 + 24 + 44 = 136 B. */
    uint32_t nbytes = 44u + 24u + 24u + 44u;
    size_t r = put_hdr(b, &p, nbytes, nbytes);
    size_t o = r;
    uint32_t c[11];
    cols_container(c, 1);
    put_node(b, o, c); o += 44;

    /* cls=17 node 1 (24 B) */
    put_u32(b, o + 0,  17);
    put_u32(b, o + 4,  10);
    put_u32(b, o + 8,  100);
    put_u32(b, o + 12, 120);
    put_u32(b, o + 16, 1);
    put_u32(b, o + 20, 1);
    o += 24;

    /* cls=17 node 2 (24 B) */
    put_u32(b, o + 0,  17);
    put_u32(b, o + 4,  11);
    put_u32(b, o + 8,  160);
    put_u32(b, o + 12, 120);
    put_u32(b, o + 16, 0);
    put_u32(b, o + 20, 0);
    o += 24;

    /* cls=19 node 3 (44 B) following the two 24-B sprite nodes */
    cols_widget19(c, 20, 220, 120, 80, 24, 1, 0, 0);
    put_node(b, o, c); o += 44;
    CHECK(o == p);

    realmrun_sage_res res;
    CHECK(realmrun_sage_res_parse(b, p, &res) == REALMRUN_OK);
    CHECK(res.section_count == 6);
    CHECK(realmrun_ui_build(ui, &res, NULL) == REALMRUN_OK);
    CHECK(ui->screen_count == 1);

    const realmrun_ui_screen *scr = &ui->screens[0];
    CHECK(scr->node_count == 4);

    const realmrun_ui_node *sp1 = node_at(ui, scr, 1);
    CHECK(sp1->class_code == 17 && sp1->id == 10);
    CHECK(sp1->rect.x == 100 && sp1->rect.y == 120);
    CHECK(sp1->rect.w == 48 && sp1->rect.h == 48);
    CHECK(sp1->cols[4] == 1 && sp1->cols[5] == 1);
    CHECK(sp1->fontid == 0);

    const realmrun_ui_node *sp2 = node_at(ui, scr, 2);
    CHECK(sp2->class_code == 17 && sp2->id == 11);
    CHECK(sp2->rect.x == 160 && sp2->rect.y == 120);
    CHECK(sp2->rect.w == 0 && sp2->rect.h == 0);

    const realmrun_ui_node *btn = node_at(ui, scr, 3);
    CHECK(btn->class_code == 19 && btn->id == 20);
    CHECK(btn->rect.x == 220 && btn->rect.y == 120);
    CHECK(btn->rect.w == 80 && btn->rect.h == 24);
    CHECK(btn->fontid == 1);
}

/* S-M3-02b: Sec 4 modal dialog frame origin offsets (centered ox=(640-w)/2,
 * oy=(480-h)/2 when x==0, y==0, or explicit x,y) and cls=18/cls=19 col[9]
 * horizontal alignment (0 = left, 1 = center, 2 = right). */
static void test_sec4_dialog_origin_and_alignment(realmrun_ui *ui)
{
    uint8_t b[4096];
    size_t p = 0;
    memset(b, FILL, sizeof(b));

    memcpy(b, "[SAGE40]", 8);
    put_u32(b, 0x08, 1);
    put_u32(b, 0x10, 1);
    put_u32(b, 0x14, 40);
    put_u32(b, 0x18, 40);
    put_u32(b, 0x28 + 0x1c, 1);
    memcpy(b + 0x28 + 0x20, "Arial", 6);
    p = 80;

    put_hdr(b, &p, 60, 120); put_trailer(b, &p); /* Sec 0 */
    put_hdr(b, &p, 52, 104); put_trailer(b, &p); /* Sec 1 */
    put_hdr(b, &p, 32, 64);  put_trailer(b, &p); /* Sec 2 */

    /* Sec 3: full-screen canvas table (20 B x 2; rec 1 -> blob_id=1 = Sec 5). */
    size_t s3 = put_hdr(b, &p, 20, 40);
    memset(b + s3, 0, 40);
    put_u32(b, s3 + 20 + 0,  1);
    put_u32(b, s3 + 20 + 4,  1);
    put_u32(b, s3 + 20 + 8,  1);   /* blob_id = 1 -> Sec 5 */
    put_u32(b, s3 + 20 + 12, 640);
    put_u32(b, s3 + 20 + 16, 480);
    put_trailer(b, &p);

    /* Sec 4: modal dialog table (32 B x 4):
     *   rec 0: unused slot (populated with conflicting blob_id=2 to verify
     *          dialog_frame_for_section skips rec 0 per S-M3-02b §1)
     *   rec 1: blob_id=2 (Sec 6), w=350, h=436, x=0, y=0 -> ox=145, oy=22
     *   rec 2: blob_id=3 (Sec 7), invalid w=9999 (> 640) -> skipped, keeps scanning
     *   rec 3: blob_id=3 (Sec 7), w=200, h=100, x=50, y=70 -> ox=50, oy=70 */
    size_t s4 = put_hdr(b, &p, 32, 128);
    memset(b + s4, 0, 128);
    put_u32(b, s4 + 0  + 0,  99);
    put_u32(b, s4 + 0  + 8,  2);   /* rec 0: unused slot, must be ignored */
    put_u32(b, s4 + 0  + 12, 100);
    put_u32(b, s4 + 0  + 16, 100);
    put_u32(b, s4 + 0  + 20, 1);
    put_u32(b, s4 + 0  + 24, 1);

    put_u32(b, s4 + 32 + 0,  1);
    put_u32(b, s4 + 32 + 8,  2);   /* blob_id = 2 -> Sec 6 */
    put_u32(b, s4 + 32 + 12, 350); /* w */
    put_u32(b, s4 + 32 + 16, 436); /* h */
    put_u32(b, s4 + 32 + 20, 0);   /* x = 0 (centered) */
    put_u32(b, s4 + 32 + 24, 0);   /* y = 0 (centered) */

    put_u32(b, s4 + 64 + 0,  2);
    put_u32(b, s4 + 64 + 8,  3);   /* blob_id = 3 with out-of-range w -> skipped */
    put_u32(b, s4 + 64 + 12, 9999);
    put_u32(b, s4 + 64 + 16, 100);
    put_u32(b, s4 + 64 + 20, 10);
    put_u32(b, s4 + 64 + 24, 10);

    put_u32(b, s4 + 96 + 0,  3);
    put_u32(b, s4 + 96 + 8,  3);   /* blob_id = 3 -> Sec 7 */
    put_u32(b, s4 + 96 + 12, 200); /* w */
    put_u32(b, s4 + 96 + 16, 100); /* h */
    put_u32(b, s4 + 96 + 20, 50);  /* explicit x */
    put_u32(b, s4 + 96 + 24, 70);  /* explicit y */
    put_trailer(b, &p);

    uint32_t c[11];
    /* Sec 5 (Blob 0): full-screen canvas with a hotspot (x=214..434, y=120..156)
     * enclosing a centered cls=19 label (anchor x=320, w=120 -> x=260..380),
     * plus left-aligned cls=19 and right-aligned cls=18 labels. */
    {
        size_t r = put_hdr(b, &p, 44u * 4u, 44u * 4u);
        cols_widget19(c, 1, 100, 50,  80, 16, 1, 0, 0); /* col[9]=0 left */
        put_node(b, r + 0, c);
        memset(c, 0, sizeof(c));
        c[0] = 1; c[1] = 10; c[2] = 214; c[3] = 120; c[9] = 220; c[10] = 36;
        put_node(b, r + 44, c);
        cols_widget19(c, 2, 320, 130, 120, 16, 1, 1, 0); /* col[9]=1 center */
        put_node(b, r + 88, c);
        cols_widget19(c, 3, 600, 200, 100, 16, 1, 2, 0); /* col[9]=2 right */
        c[0] = 18;                                       /* cls=18 static text */
        put_node(b, r + 132, c);
        put_trailer(b, &p);
    }

    /* Sec 6 (Blob 1): centered modal dialog (ox=145, oy=22) + malformed u32
     * coordinates to verify int64 overflow-safe origin shift & alignment. */
    {
        size_t r = put_hdr(b, &p, 44u * 3u, 44u * 3u);
        cols_widget19(c, 1, 10, 20, 100, 30, 1, 1, 0);
        put_node(b, r + 0, c);
        cols_widget19(c, 2, 0x7fffffffu, 0x7fffffffu, 0x7fffffffu, 16, 1, 0, 0);
        put_node(b, r + 44, c);
        cols_widget19(c, 3, 0x80000000u, 0x80000000u, 0x5f829f93u, 16, 1, 2, 0);
        put_node(b, r + 88, c);
        put_trailer(b, &p);
    }

    /* Sec 7 (Blob 2) at exact EOF: positioned modal dialog (ox=50, oy=70) */
    {
        size_t r = put_hdr(b, &p, 44u, 44u);
        cols_widget19(c, 1, 15, 25, 60, 20, 1, 0, 0);
        put_node(b, r, c);
    }

    realmrun_sage_res res;
    CHECK(realmrun_sage_res_parse(b, p, &res) == REALMRUN_OK);
    CHECK(realmrun_ui_build(ui, &res, NULL) == REALMRUN_OK);
    CHECK(ui->screen_count == 3);

    /* Sec 5: alignment codes 0=left, 1=center, 2=right applied to rect & clamped */
    const realmrun_ui_screen *s0 = &ui->screens[0];
    const realmrun_ui_node *n_left   = node_at(ui, s0, 0);
    const realmrun_ui_node *n_hot    = node_at(ui, s0, 1);
    const realmrun_ui_node *n_center = node_at(ui, s0, 2);
    const realmrun_ui_node *n_right  = node_at(ui, s0, 3);
    CHECK(n_left->align == REALMRUN_UI_ALIGN_LEFT);
    CHECK(n_center->align == REALMRUN_UI_ALIGN_CENTER);
    CHECK(n_right->align == REALMRUN_UI_ALIGN_RIGHT);
    CHECK(n_left->rect.x == 100 && n_left->clamped.x == 100 && n_left->clamped.w == 80);
    CHECK(n_center->rect.x == 260 && n_center->clamped.x == 260 && n_center->clamped.w == 120);
    CHECK(n_right->rect.x == 500 && n_right->clamped.x == 500 && n_right->clamped.w == 100);
    /* Centered label (260..380) is enclosed by hotspot (214..434) and hit-testable */
    CHECK(n_center->parent == s0->node_begin + 1 && n_center->depth == 1);
    (void)n_hot;
    CHECK(realmrun_ui_hit(ui, s0, 270, 135) == s0->node_begin + 2);
    CHECK(realmrun_ui_hit(ui, s0, 510, 205) == s0->node_begin + 3);
    CHECK(realmrun_ui_node_aligned_rect(n_left, 0).x == 100);
    CHECK(realmrun_ui_node_aligned_rect(n_center, 0).x == 260);
    CHECK(realmrun_ui_node_aligned_rect(n_center, 80).x == 320 - 80 / 2);
    CHECK(realmrun_ui_node_aligned_rect(n_right, 0).x == 500);
    CHECK(realmrun_ui_node_aligned_rect(n_right, 60).x == 600 - 60);

    /* Sec 6: centered dialog frame (145, 22, 350, 436) shifts widget (10, 20)
     * to anchor (155, 42) and centers w=100 at x = 155 - 50 = 105. */
    const realmrun_ui_screen *s1 = &ui->screens[1];
    CHECK(s1->canvas.x == 145 && s1->canvas.y == 22);
    CHECK(s1->canvas.w == 350 && s1->canvas.h == 436);
    const realmrun_ui_node *dlg_n = node_at(ui, s1, 0);
    CHECK(dlg_n->align == REALMRUN_UI_ALIGN_CENTER);
    CHECK(dlg_n->rect.x == 145 + 10 - 100 / 2 && dlg_n->rect.y == 22 + 20);
    CHECK(dlg_n->clamped.x == 105 && dlg_n->clamped.w == 100);
    CHECK(realmrun_ui_node_aligned_rect(dlg_n, 0).x == 105);

    /* Malformed u32 nodes in Sec 6 clamp cleanly to empty without UB. */
    const realmrun_ui_node *ovf_pos = node_at(ui, s1, 1);
    const realmrun_ui_node *ovf_neg = node_at(ui, s1, 2);
    CHECK(ovf_pos->rect.x == INT_MAX && ovf_pos->rect.y == INT_MAX);
    CHECK(ovf_pos->clamped.w == 0 && ovf_pos->clamped.h == 0);
    CHECK(ovf_neg->rect.x == INT_MIN);
    CHECK(ovf_neg->clamped.w == 0 && ovf_neg->clamped.h == 0);
    CHECK(realmrun_ui_align_x(INT_MIN, 100, REALMRUN_UI_ALIGN_RIGHT) == INT_MIN);
    CHECK(realmrun_ui_align_x(INT_MIN, INT_MAX, REALMRUN_UI_ALIGN_CENTER) == INT_MIN);
    CHECK(realmrun_ui_node_aligned_rect(ovf_neg, 100).x == INT_MIN);

    /* Sec 7: explicit dialog frame (50, 70, 200, 100) found past invalid rec 2 */
    const realmrun_ui_screen *s2 = &ui->screens[2];
    CHECK(s2->canvas.x == 50 && s2->canvas.y == 70);
    CHECK(s2->canvas.w == 200 && s2->canvas.h == 100);
    const realmrun_ui_node *pop_n = node_at(ui, s2, 0);
    CHECK(pop_n->rect.x == 50 + 15 && pop_n->rect.y == 70 + 25);
}

/* S-M3-02b: 142 sections (5 lookup tables + 137 screen/dialog blobs, including
 * empty middle Sec 55 / Blob 50 and Sec 123 / Blob 118 and EOF Sec 141) load
 * without truncation. */
static void test_142_sections_137_blobs(realmrun_ui *ui)
{
    uint8_t *b = malloc(16384);
    CHECK(b != NULL);
    if (!b) return;
    memset(b, FILL, 16384);

    memcpy(b, "[SAGE40]", 8);
    put_u32(b, 0x08, 1);
    put_u32(b, 0x10, 1);
    put_u32(b, 0x14, 40);
    put_u32(b, 0x18, 40);
    put_u32(b, 0x28 + 0x1c, 1);
    memcpy(b + 0x28 + 0x20, "Arial", 6);

    size_t p = 80;
    uint32_t c[11];
    cols_container(c, 1);
    for (size_t s = 0; s < 142; s++) {
        if (s == 55 || s == 123) {
            put_hdr(b, &p, 0, 0);
            put_trailer(b, &p);
        } else if (s < 5) {
            size_t r = put_hdr(b, &p, 32, 64);
            memset(b + r, 0, 64);
            put_trailer(b, &p);
        } else {
            size_t r = put_hdr(b, &p, 44, 44);
            put_node(b, r, c);
            if (s < 141) put_trailer(b, &p);
        }
    }

    realmrun_sage_res res;
    CHECK(realmrun_sage_res_parse(b, p, &res) == REALMRUN_OK);
    CHECK(res.section_count == 142);
    CHECK(realmrun_ui_build(ui, &res, NULL) == REALMRUN_OK);
    CHECK(ui->screen_count == 137);
    CHECK(ui->truncated == 0);
    CHECK(ui->screens[50].section_index == 55 && ui->screens[50].node_count == 0);
    CHECK(ui->screens[118].section_index == 123 && ui->screens[118].node_count == 0);
    CHECK(ui->screens[136].section_index == 141 && ui->screens[136].node_count == 1);

    free(b);
}

/* Builds a fixture exercising S-M3-02b paths (Sec 2 sprite sub-rects, Sec 4
 * dialog frames, cls=17 24-B sprite nodes, cls=18/19 alignment incl. extreme
 * u32 coordinates, an empty (0,0) middle section, and a (0,0) terminator
 * followed by >= 12 B of pool) for truncation fuzzing. */
static size_t build_s_m3_02b_fixture(uint8_t *b)
{
    size_t p = 0;
    memset(b, FILL, 2048);

    memcpy(b, "[SAGE40]", 8);
    put_u32(b, 0x08, 1);
    put_u32(b, 0x10, 1);
    put_u32(b, 0x14, 40);
    put_u32(b, 0x18, 40);
    put_u32(b, 0x28 + 0x1c, 1);
    memcpy(b + 0x28 + 0x20, "Arial", 6);
    p = 80;

    put_hdr(b, &p, 60, 120); put_trailer(b, &p); /* Sec 0 */
    put_hdr(b, &p, 52, 104); put_trailer(b, &p); /* Sec 1 */
    size_t s2 = put_hdr(b, &p, 32, 64);          /* Sec 2 */
    memset(b + s2, 0, 64);
    put_u32(b, s2 + 32 + 0,  1);
    put_u32(b, s2 + 32 + 16, 48);
    put_u32(b, s2 + 32 + 20, 48);
    put_trailer(b, &p);
    put_hdr(b, &p, 20, 40);  put_trailer(b, &p); /* Sec 3 */
    size_t s4 = put_hdr(b, &p, 32, 64);          /* Sec 4 */
    memset(b + s4, 0, 64);
    put_u32(b, s4 + 32 + 0,  1);
    put_u32(b, s4 + 32 + 8,  1);   /* blob_id = 1 -> Sec 5 */
    put_u32(b, s4 + 32 + 12, 350);
    put_u32(b, s4 + 32 + 16, 436);
    put_trailer(b, &p);

    /* Sec 5 (Blob 0): cls=1 + cls=17 (24 B) + cls=19 center + cls=18 right */
    {
        uint32_t c[11];
        uint32_t nbytes = 44u + 24u + 44u + 44u;
        size_t r = put_hdr(b, &p, nbytes, nbytes);
        size_t o = r;
        cols_container(c, 1);
        put_node(b, o, c); o += 44;
        put_u32(b, o + 0, 17); put_u32(b, o + 4, 2);
        put_u32(b, o + 8, 20); put_u32(b, o + 12, 30);
        put_u32(b, o + 16, 1); put_u32(b, o + 20, 1);
        o += 24;
        cols_widget19(c, 3, 160, 80, 120, 16, 1, 1, 0);
        put_node(b, o, c); o += 44;
        cols_widget19(c, 4, 300, 120, 80, 16, 1, 2, 0);
        c[0] = 18;
        put_node(b, o, c); o += 44;
        (void)o;
        put_trailer(b, &p);
    }

    /* Sec 6 (Blob 1): empty (0,0) middle section */
    put_hdr(b, &p, 0, 0);
    put_trailer(b, &p);

    /* Sec 7 (Blob 2): single-record screen blob after the empty middle section */
    {
        uint32_t c[11];
        size_t r = put_hdr(b, &p, 44u, 44u);
        cols_widget19(c, 1, 50, 60, 100, 20, 1, 0, 0);
        put_node(b, r, c);
        put_trailer(b, &p);
    }

    /* (0,0) chain terminator followed by >= 12 B of string pool */
    put_u32(b, p, 0); put_u32(b, p + 4, 0); p += 8;
    b[p++] = 0x07;
    memcpy(b + p, "FUZZPOOL1", 9); p += 9; b[p++] = 0x00;
    memcpy(b + p, "FUZZPOOL2", 9); p += 9; b[p++] = 0x00;
    return p;
}

static void run_fuzz_over(realmrun_ui *ui, uint8_t *fb, const uint8_t *b,
                          size_t total, const realmrun_ui_opts *opts)
{
    for (size_t len = 0; len <= total; len++) {
        realmrun_sage_res res;
        if (realmrun_sage_res_parse(b, len, &res) != REALMRUN_OK) continue;
        if (realmrun_ui_build(ui, &res, opts) != REALMRUN_OK) continue;

        /* every accepted screen/node must sit within the parsed buffer */
        for (size_t s = 0; s < ui->screen_count; s++) {
            const realmrun_ui_screen *scr = &ui->screens[s];
            CHECK(scr->blob_off + scr->blob_len <= len);
            for (int jj = 0; jj < scr->node_count; jj++) {
                const realmrun_ui_node *n = node_at(ui, scr, jj);
                CHECK(n->payload_off + n->payload_len <= len);
                char lbl[64];
                realmrun_ui_node_label(ui, n, lbl, sizeof(lbl));
                (void)realmrun_ui_node_aligned_rect(n, 0);
                (void)realmrun_ui_node_aligned_rect(n, 64);
                (void)realmrun_ui_align_x(n->rect.x, n->rect.w, n->align);
            }
            /* hit tests across and beyond the canvas, plus a render */
            realmrun_ui_hit(ui, scr, -10, -10);
            realmrun_ui_hit(ui, scr, 320, 240);
            realmrun_ui_hit(ui, scr, 5000, 5000);
            realmrun_ui_render(ui, scr, fb, NULL);

            realmrun_ui_input in;
            realmrun_ui_input_init(&in);
            realmrun_ui_input_pointer(&in, ui, scr, REALMRUN_UI_PTR_DOWN, 320, 240);
            realmrun_ui_input_focus_next(&in, ui, scr);
            realmrun_ui_input_focus_prev(&in, ui, scr);
        }
    }
}

/* Truncation fuzz: parse + build + exercise every accessor over every prefix
 * length of both the S-M3-01b and S-M3-02b fixtures; ASan/UBSan catch any
 * over-read or signed overflow. */
static void test_truncation_fuzz(realmrun_ui *ui, uint8_t *fb)
{
    uint8_t b[2048];
    realmrun_ui_opts opts = { fx_payload, NULL };
    size_t total = build_fixture(b, 1, NULL);
    run_fuzz_over(ui, fb, b, total, &opts);

    size_t total2 = build_s_m3_02b_fixture(b);
    run_fuzz_over(ui, fb, b, total2, NULL);
}

int main(void)
{
    /* the engine context is ~2 MiB: heap-allocate it once and reuse. */
    realmrun_ui *ui = malloc(sizeof(*ui));
    uint8_t *fb = calloc(1, (size_t)REALMRUN_UI_CANVAS_W * REALMRUN_UI_CANVAS_H);
    CHECK(ui != NULL && fb != NULL);
    if (!ui || !fb) { free(ui); free(fb); TEST_EXIT(); }

    test_chain_and_parse(ui);
    test_hit_and_clamp(ui);
    test_pool_absent(ui);
    test_malformed_blob(ui);
    test_default_policy_bounds(ui);
    test_screen_stack(ui);
    test_input_and_focus(ui);
    test_render(ui);
    test_cls17_sprite_stride(ui);
    test_sec4_dialog_origin_and_alignment(ui);
    test_142_sections_137_blobs(ui);
    test_truncation_fuzz(ui, fb);

    free(fb);
    free(ui);
    TEST_EXIT();
}
