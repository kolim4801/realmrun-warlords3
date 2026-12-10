/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "test_util.h"

#include "../src/core/seat_overlay.h"
#include "../src/core/redraw.h"
#include "../src/core/seats.h"

#include <string.h>
#include <limits.h>

/* Banner shown on hand-over and dismissed only by the next seat's press. */
static void test_banner_shown_and_dismissed(void)
{
    realmrun_seat_overlay o;
    realmrun_seat_overlay_init(&o, NULL);
    realmrun_seat_overlay_set_seat(&o, 0, 1, 10, "Ada");
    realmrun_seat_overlay_set_seat(&o, 1, 2, 20, "Ben");

    CHECK(realmrun_seat_overlay_banner_up(&o) == 0);
    CHECK(realmrun_seat_overlay_marks(&o) == 0); /* setup emits no redraw */

    /* turn hand-over to seat 1 (side 0) -> banner up, blocks input, one redraw */
    CHECK(realmrun_seat_overlay_handover(&o, 0) == REALMRUN_OK);
    CHECK(realmrun_seat_overlay_banner_up(&o) == 1);
    CHECK(realmrun_seat_overlay_blocks_input(&o) == 1);
    CHECK(realmrun_seat_overlay_active_side(&o) == 0);
    CHECK(realmrun_seat_overlay_marks(&o) == 1);

    /* the banner's own seat presses a button -> dismissed, one more redraw */
    CHECK(realmrun_seat_overlay_confirm(&o, 0, 1) == 1);
    CHECK(realmrun_seat_overlay_banner_up(&o) == 0);
    CHECK(realmrun_seat_overlay_blocks_input(&o) == 0);
    CHECK(realmrun_seat_overlay_marks(&o) == 2);

    /* hand-over to a side with no registered seat is refused, no change */
    CHECK(realmrun_seat_overlay_handover(&o, 5) == REALMRUN_E_INVALID);
    CHECK(realmrun_seat_overlay_banner_up(&o) == 0);
    CHECK(realmrun_seat_overlay_marks(&o) == 2);
}

/* Wrong-seat input (and non-presses) are ignored while the banner is up. */
static void test_wrong_seat_ignored_while_banner_up(void)
{
    realmrun_seat_overlay o;
    realmrun_seat_overlay_init(&o, NULL);
    realmrun_seat_overlay_set_seat(&o, 2, 3, 30, "Cy");
    realmrun_seat_overlay_set_seat(&o, 3, 4, 40, "Di");

    realmrun_seat_overlay_handover(&o, 2);
    uint64_t marks0 = realmrun_seat_overlay_marks(&o);

    /* a press from a different seat: ignored, banner stays up, no redraw */
    CHECK(realmrun_seat_overlay_confirm(&o, 3, 1) == 0);
    CHECK(realmrun_seat_overlay_banner_up(&o) == 1);
    CHECK(realmrun_seat_overlay_blocks_input(&o) == 1);

    /* a non-press from the right seat: ignored (press required) */
    CHECK(realmrun_seat_overlay_confirm(&o, 2, 0) == 0);
    CHECK(realmrun_seat_overlay_banner_up(&o) == 1);
    CHECK(realmrun_seat_overlay_marks(&o) == marks0); /* nothing marked */

    /* the right seat's press finally dismisses it */
    CHECK(realmrun_seat_overlay_confirm(&o, 2, 1) == 1);
    CHECK(realmrun_seat_overlay_banner_up(&o) == 0);
}

/* 0 redraw requests while merely waiting; a press with no banner does nothing. */
static void test_zero_presents_while_waiting(void)
{
    realmrun_redraw rd;
    realmrun_redraw_init(&rd, NULL);
    realmrun_seat_overlay_config cfg = { 640, 480, 0xFF, 0x00, &rd };
    realmrun_seat_overlay o;
    realmrun_seat_overlay_init(&o, &cfg);
    realmrun_seat_overlay_set_seat(&o, 0, 1, 10, "Ada");

    realmrun_seat_overlay_handover(&o, 0);

    /* present the hand-over once */
    realmrun_redraw_wake(&rd);
    CHECK(realmrun_redraw_should_present(&rd) == 1);
    realmrun_redraw_region r;
    realmrun_redraw_take_region(&rd, &r);

    /* now WAIT: the banner blocks input and sits there. No overlay activity,
     * no new wake -> zero presents, indefinitely (D-016). */
    realmrun_redraw_stats st0;
    realmrun_redraw_get_stats(&rd, &st0);
    for (int i = 0; i < 100; i++) {
        /* Even unrelated event wakes must not cause another present. */
        realmrun_redraw_wake(&rd);
        CHECK(realmrun_redraw_wait_timeout_ms(&rd, (uint32_t)i) == -1);
        /* stray input that does not dismiss the banner marks nothing */
        (void)realmrun_seat_overlay_confirm(&o, 9, 1); /* wrong seat */
        CHECK(realmrun_redraw_should_present(&rd) == 0);
    }
    realmrun_redraw_stats st1;
    realmrun_redraw_get_stats(&rd, &st1);
    CHECK(st1.presents == st0.presents); /* 0 further presents while waiting */
    CHECK(realmrun_seat_overlay_marks(&o) ==
          1); /* only the hand-over emitted a redraw */
}

/* Each state change emits exactly one dirty rect into the redraw scheduler. */
static void test_one_dirty_rect_per_change(void)
{
    realmrun_redraw rd;
    realmrun_redraw_init(&rd, NULL);
    realmrun_seat_overlay_config cfg = { 640, 480, 0xFF, 0x00, &rd };
    realmrun_seat_overlay o;
    realmrun_seat_overlay_init(&o, &cfg);
    realmrun_seat_overlay_set_seat(&o, 0, 1, 10, "Ada");
    realmrun_seat_overlay_set_seat(&o, 1, 2, 20, "Ben");

    realmrun_redraw_region r;

    /* hand-over -> exactly one rect */
    realmrun_redraw_wake(&rd);
    realmrun_seat_overlay_handover(&o, 0);
    CHECK(realmrun_redraw_should_present(&rd) == 1);
    realmrun_redraw_take_region(&rd, &r);
    CHECK(r.full == 0);
    CHECK(r.nrects == 1);

    /* dismiss -> exactly one rect */
    realmrun_redraw_wake(&rd);
    CHECK(realmrun_seat_overlay_confirm(&o, 0, 1) == 1);
    CHECK(realmrun_redraw_should_present(&rd) == 1);
    realmrun_redraw_take_region(&rd, &r);
    CHECK(r.nrects == 1);

    /* disconnect -> exactly one rect */
    realmrun_redraw_wake(&rd);
    realmrun_seat_overlay_disconnect(&o, 1);
    CHECK(realmrun_redraw_should_present(&rd) == 1);
    realmrun_redraw_take_region(&rd, &r);
    CHECK(r.nrects == 1);
}

/* Disconnect badge appears on disconnect, clears on reconnect; idempotent. */
static void test_badge_disconnect_reconnect(void)
{
    realmrun_seat_overlay o;
    realmrun_seat_overlay_init(&o, NULL);
    realmrun_seat_overlay_set_seat(&o, 0, 1, 10, "Ada");
    realmrun_seat_overlay_set_seat(&o, 1, 2, 20, "Ben");

    CHECK(realmrun_seat_overlay_is_disconnected(&o, 0) == 0);

    realmrun_seat_overlay_disconnect(&o, 0);
    CHECK(realmrun_seat_overlay_is_disconnected(&o, 0) == 1);
    CHECK(realmrun_seat_overlay_marks(&o) == 1);

    /* a second disconnect is a no-op (no extra redraw) */
    realmrun_seat_overlay_disconnect(&o, 0);
    CHECK(realmrun_seat_overlay_marks(&o) == 1);

    /* another seat's badge is independent */
    realmrun_seat_overlay_disconnect(&o, 1);
    CHECK(realmrun_seat_overlay_is_disconnected(&o, 1) == 1);
    CHECK(realmrun_seat_overlay_is_disconnected(&o, 0) == 1);
    CHECK(realmrun_seat_overlay_marks(&o) == 2);

    /* reconnect clears the badge, one redraw; reconnect again is a no-op */
    realmrun_seat_overlay_reconnect(&o, 0);
    CHECK(realmrun_seat_overlay_is_disconnected(&o, 0) == 0);
    CHECK(realmrun_seat_overlay_marks(&o) == 3);
    realmrun_seat_overlay_reconnect(&o, 0);
    CHECK(realmrun_seat_overlay_marks(&o) == 3);

    /* disconnect of an unregistered side does nothing */
    realmrun_seat_overlay_disconnect(&o, 4);
    CHECK(realmrun_seat_overlay_is_disconnected(&o, 4) == 0);
    CHECK(realmrun_seat_overlay_marks(&o) == 3);
}

/* Per-seat tint is distinct, and the active tint follows hand-over. */
static void test_tint_per_seat_distinct(void)
{
    realmrun_seat_overlay o;
    realmrun_seat_overlay_init(&o, NULL);
    realmrun_seat_overlay_set_seat(&o, 0, 1, 11, "Ada");
    realmrun_seat_overlay_set_seat(&o, 1, 2, 22, "Ben");
    realmrun_seat_overlay_set_seat(&o, 2, 3, 33, "Cy");

    /* distinct colours per seat */
    int c0 = realmrun_seat_overlay_seat_colour(&o, 0);
    int c1 = realmrun_seat_overlay_seat_colour(&o, 1);
    int c2 = realmrun_seat_overlay_seat_colour(&o, 2);
    CHECK(c0 != c1 && c1 != c2 && c0 != c2);
    CHECK(realmrun_seat_overlay_seat_colour(&o, 5) == -1); /* unregistered */

    /* no active seat yet */
    CHECK(realmrun_seat_overlay_active_colour(&o) == -1);

    realmrun_seat_overlay_handover(&o, 0);
    CHECK(realmrun_seat_overlay_active_colour(&o) == c0);
    realmrun_seat_overlay_confirm(&o, 0, 1);

    realmrun_seat_overlay_handover(&o, 2);
    CHECK(realmrun_seat_overlay_active_colour(&o) == c2);
    CHECK(realmrun_seat_overlay_active_colour(&o) != c0); /* tint switched */
}

/* Identity is redundant: a non-colour cue distinguishes seats of equal colour. */
static void test_non_colour_cue_present(void)
{
    /* icon shapes differ per seat number */
    CHECK(realmrun_seat_overlay_icon_for(1) != realmrun_seat_overlay_icon_for(2));
    CHECK(realmrun_seat_overlay_icon_for(2) != realmrun_seat_overlay_icon_for(3));

    /* render two seats that share the SAME colour but differ in seat number:
     * the drawn banners must differ (icon + pips), so colour is not the only
     * signal (COUCH-COOP-PLAN §6, colour-blind safe). */
    enum { W = 640, H = 480 };
    static uint8_t buf_a[W * H];
    static uint8_t buf_b[W * H];
    memset(buf_a, 0, sizeof(buf_a));
    memset(buf_b, 0, sizeof(buf_b));

    realmrun_overlay_fb fa = { buf_a, W, H, 0 };
    realmrun_overlay_fb fb = { buf_b, W, H, 0 };

    realmrun_seat_overlay a;
    realmrun_seat_overlay_init(&a, NULL);
    realmrun_seat_overlay_set_seat(&a, 0, 1, 77, "One"); /* colour 77, seat 1 */
    realmrun_seat_overlay_handover(&a, 0);
    realmrun_seat_overlay_render(&a, &fa);

    realmrun_seat_overlay b;
    realmrun_seat_overlay_init(&b, NULL);
    realmrun_seat_overlay_set_seat(&b, 0, 3, 77, "Three"); /* same colour 77, seat 3 */
    realmrun_seat_overlay_handover(&b, 0);
    realmrun_seat_overlay_render(&b, &fb);

    CHECK(memcmp(buf_a, buf_b, sizeof(buf_a)) != 0); /* distinguishable w/o colour */

    /* both actually drew something (the banner colour fill is present) */
    int drew_a = 0, drew_b = 0;
    for (size_t i = 0; i < sizeof(buf_a); i++) {
        if (buf_a[i] == 77) drew_a = 1;
        if (buf_b[i] == 77) drew_b = 1;
    }
    CHECK(drew_a && drew_b);
}

/* Render clips to the framebuffer (sanitizer: no out-of-bounds writes). */
static void test_render_clips(void)
{
    enum { W = 64, H = 48 };
    static uint8_t buf[W * H];
    memset(buf, 0, sizeof(buf));
    realmrun_overlay_fb fb = { buf, W, H, 0 };

    realmrun_seat_overlay o;
    realmrun_seat_overlay_init(&o, NULL); /* layout sized for 640x480 */
    realmrun_seat_overlay_set_seat(&o, 7, 6, 60, "Zed"); /* last side, max seat */
    realmrun_seat_overlay_handover(&o, 7);
    realmrun_seat_overlay_disconnect(&o, 7);

    /* banner/badge rects computed for 640x480 land off this tiny buffer; render
     * must clip rather than scribble. A cursor at the far corner too. */
    realmrun_seat_overlay_set_cursor(&o, W - 1, H - 1);
    realmrun_seat_overlay_render(&o, &fb);
    /* nothing to assert beyond "did not crash / ASan clean"; touch the buffer */
    CHECK(buf[(H - 1) * W + W - 1] == o.frame);
    CHECK(buf[0] == 0);
}

/* The seats.* bridge pulls identity straight from the seat manager. */
static void test_sync_from_seats(void)
{
    realmrun_seats m;
    realmrun_seats_init(&m, 3);
    realmrun_seats_set_side_meta(&m, 0, "Storm", 44, 0);
    realmrun_seats_set_side_meta(&m, 1, "Flame", 55, 0);
    /* make side 0 a human seat, leave side 1 as AI */
    CHECK(realmrun_seats_set_human(&m, 0) == REALMRUN_OK);
    realmrun_seats_rename(&m, 0, "Ada");

    realmrun_seat_overlay o;
    realmrun_seat_overlay_init(&o, NULL);

    CHECK(realmrun_seat_overlay_sync_seat(&o, &m, 0) == REALMRUN_OK);
    CHECK(realmrun_seat_overlay_seat_colour(&o, 0) == 44);
    CHECK(realmrun_seat_overlay_handover(&o, 0) == REALMRUN_OK); /* registered */

    /* an AI side registers no seat */
    CHECK(realmrun_seat_overlay_sync_seat(&o, &m, 1) == REALMRUN_OK);
    CHECK(realmrun_seat_overlay_seat_colour(&o, 1) == -1);
    CHECK(realmrun_seat_overlay_handover(&o, 1) == REALMRUN_E_INVALID);
}

/* Confirmation must follow real routing, including readonly inactive pads,
 * shared fallback and an explicitly claimed replacement controller. */
static void test_routed_confirm_and_claim(void)
{
    realmrun_seats m;
    realmrun_seats_init(&m, 3);
    CHECK(realmrun_seats_pad_added(&m, 10, "pad-a", "a", NULL) == REALMRUN_OK);
    CHECK(realmrun_seats_pad_added(&m, 20, "pad-b", "b", NULL) == REALMRUN_OK);
    realmrun_seats_prefill(&m, REALMRUN_AI_KNIGHT);
    realmrun_seat_overlay o;
    realmrun_seat_overlay_init(&o, NULL);
    for (int i = 0; i < 2; i++)
        CHECK(realmrun_seat_overlay_sync_seat(&o, &m, i) == REALMRUN_OK);
    CHECK(realmrun_seats_activate(&m, 1) == REALMRUN_OK);
    CHECK(realmrun_seat_overlay_handover(&o, 1) == REALMRUN_OK);

    int side = -1;
    realmrun_input_event ev = { REALMRUN_DEV_CONTROLLER, 10, 1 };
    CHECK(realmrun_seats_route(&m, &ev, &side) == REALMRUN_ROUTE_IGNORE);
    CHECK(realmrun_seat_overlay_confirm(&o, side, ev.is_button_press) == 0);
    realmrun_seats_set_inactive_mode(&m, REALMRUN_INACTIVE_READONLY);
    CHECK(realmrun_seats_route(&m, &ev, &side) == REALMRUN_ROUTE_READONLY);
    CHECK(realmrun_seat_overlay_confirm(&o, side, ev.is_button_press) == 0);
    ev.instance = 20;
    ev.is_button_press = 0;
    CHECK(realmrun_seats_route(&m, &ev, &side) == REALMRUN_ROUTE_ACTIVE);
    CHECK(realmrun_seat_overlay_confirm(&o, side, ev.is_button_press) == 0);
    ev.is_button_press = 1;
    CHECK(realmrun_seat_overlay_confirm(&o, side, ev.is_button_press) == 1);
    CHECK(realmrun_seat_overlay_confirm(&o, side, ev.is_button_press) == 0);

    realmrun_seats_pad_removed(&m, 20);
    CHECK(realmrun_seat_overlay_sync_seat(&o, &m, 1) == REALMRUN_OK);
    CHECK(realmrun_seat_overlay_handover(&o, 1) == REALMRUN_OK);
    CHECK(realmrun_seats_pad_added(&m, 30, "replacement", "c", NULL) == REALMRUN_OK);
    ev.instance = 30;
    CHECK(realmrun_seats_route(&m, &ev, &side) == REALMRUN_ROUTE_CLAIM);
    CHECK(realmrun_seat_overlay_confirm(&o, side, 1) == 0);
    CHECK(realmrun_seats_claim_side(&m, 30, 1) == REALMRUN_OK);
    CHECK(realmrun_seat_overlay_sync_seat(&o, &m, 1) == REALMRUN_OK);
    CHECK(!realmrun_seat_overlay_is_disconnected(&o, 1));
    CHECK(realmrun_seats_route(&m, &ev, &side) == REALMRUN_ROUTE_ACTIVE);
    CHECK(realmrun_seat_overlay_confirm(&o, side, 1) == 1);

    CHECK(realmrun_seat_overlay_handover(&o, 1) == REALMRUN_OK);
    ev.kind = REALMRUN_DEV_KMT;
    CHECK(realmrun_seats_route(&m, &ev, &side) == REALMRUN_ROUTE_ACTIVE);
    CHECK(realmrun_seat_overlay_confirm(&o, side, 1) == 1);
}

static void test_sync_guid_serial_badges(void)
{
    realmrun_seats m;
    realmrun_seats_init(&m, 2);
    CHECK(realmrun_seats_pad_added(&m, 10, "same-guid", "a", NULL) == REALMRUN_OK);
    CHECK(realmrun_seats_pad_added(&m, 20, "same-guid", "b", NULL) == REALMRUN_OK);
    realmrun_seats_prefill(&m, REALMRUN_AI_KNIGHT);
    CHECK(realmrun_seats_activate(&m, 0) == REALMRUN_OK);
    realmrun_seat_overlay o;
    realmrun_seat_overlay_init(&o, NULL);
    for (int i = 0; i < 2; i++)
        CHECK(realmrun_seat_overlay_sync_seat(&o, &m, i) == REALMRUN_OK);
    CHECK(o.marks == 0);
    realmrun_seats_pad_removed(&m, 10); /* active -> PAUSED */
    realmrun_seats_pad_removed(&m, 20); /* waiting -> FLAGGED */
    for (int i = 0; i < 2; i++) {
        CHECK(realmrun_seat_overlay_sync_seat(&o, &m, i) == REALMRUN_OK);
        CHECK(realmrun_seat_overlay_is_disconnected(&o, i));
    }
    CHECK(o.marks == 2);
    int rebound = -1;
    CHECK(realmrun_seats_pad_added(&m, 30, "other-guid", "a", &rebound) == REALMRUN_OK);
    CHECK(rebound == -1);
    CHECK(realmrun_seats_pad_added(&m, 40, "same-guid", "wrong", &rebound) == REALMRUN_OK);
    CHECK(rebound == -1); /* ambiguous GUID cannot clear either badge */
    for (int i = 0; i < 2; i++)
        CHECK(realmrun_seat_overlay_sync_seat(&o, &m, i) == REALMRUN_OK);
    CHECK(o.marks == 2);
    CHECK(realmrun_seats_pad_added(&m, 50, "same-guid", "b", &rebound) == REALMRUN_OK);
    CHECK(rebound == 1);
    for (int i = 0; i < 2; i++)
        CHECK(realmrun_seat_overlay_sync_seat(&o, &m, i) == REALMRUN_OK);
    CHECK(realmrun_seat_overlay_is_disconnected(&o, 0));
    CHECK(!realmrun_seat_overlay_is_disconnected(&o, 1));
    CHECK(o.marks == 3);
    CHECK(realmrun_seats_pad_added(&m, 55, "same-guid", "wrong", &rebound) == REALMRUN_OK);
    CHECK(rebound == -1); /* a unique GUID must not override known serials */
    CHECK(realmrun_seat_overlay_sync_seat(&o, &m, 0) == REALMRUN_OK);
    CHECK(realmrun_seat_overlay_is_disconnected(&o, 0));
    CHECK(o.marks == 3);
    CHECK(realmrun_seats_pad_added(&m, 60, "same-guid", "a", &rebound) == REALMRUN_OK);
    CHECK(rebound == 0);
    CHECK(realmrun_seat_overlay_sync_seat(&o, &m, 0) == REALMRUN_OK);
    CHECK(!realmrun_seat_overlay_is_disconnected(&o, 0));
    CHECK(o.marks == 4);
}

enum { FB_W = 640, FB_H = 480 };
static uint8_t before_pixels[FB_W * FB_H];
static uint8_t after_pixels[FB_W * FB_H];

static void snapshot(const realmrun_seat_overlay *o)
{
    realmrun_overlay_fb fb = { before_pixels, FB_W, FB_H, 0 };
    memset(before_pixels, 7, sizeof(before_pixels));
    realmrun_seat_overlay_render(o, &fb);
}

/* Compare actual pixels, not just counters: erased marks and newly drawn
 * pixels must all be covered by the one dirty rect sent to redraw.*. */
static void expect_one_change(const realmrun_seat_overlay *o, realmrun_redraw *rd)
{
    realmrun_overlay_fb fb = { after_pixels, FB_W, FB_H, 0 };
    memset(after_pixels, 7, sizeof(after_pixels));
    uint64_t marks = o->marks;
    realmrun_seat_overlay_render(o, &fb);
    CHECK(o->marks == marks); /* rendering itself never schedules work */
    realmrun_redraw_wake(rd);
    CHECK(realmrun_redraw_should_present(rd));
    realmrun_redraw_region region;
    realmrun_redraw_take_region(rd, &region);
    CHECK(!region.full && region.nrects == 1);
    realmrun_rect r = region.rects[0];
    int changed = 0;
    for (int y = 0; y < FB_H; y++) {
        for (int x = 0; x < FB_W; x++) {
            int i = y * FB_W + x;
            if (before_pixels[i] == after_pixels[i]) continue;
            changed = 1;
            CHECK(x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h);
        }
    }
    CHECK(changed);
    CHECK(!realmrun_redraw_should_present(rd));
}

static void test_dirty_pixels_and_duplicate_events(void)
{
    realmrun_redraw rd;
    realmrun_redraw_init(&rd, NULL);
    realmrun_seat_overlay_config cfg = { FB_W, FB_H, 255, 0, &rd };
    realmrun_seat_overlay o;
    realmrun_seat_overlay_init(&o, &cfg);
    CHECK(realmrun_seat_overlay_set_seat(&o, 0, 6, 10, "Six") == REALMRUN_OK);
    CHECK(realmrun_seat_overlay_set_seat(&o, 1, 2, 20, "Two") == REALMRUN_OK);
    realmrun_seat_overlay_set_cursor(&o, 30, 400); /* invisible until active */
    CHECK(o.marks == 0);
    snapshot(&o);
    CHECK(realmrun_seat_overlay_handover(&o, 0) == REALMRUN_OK);
    expect_one_change(&o, &rd); /* banner AND cursor are covered */
    uint64_t marks = o.marks;
    CHECK(realmrun_seat_overlay_handover(&o, 0) == REALMRUN_OK);
    realmrun_seat_overlay_set_cursor(&o, 30, 400);
    CHECK(o.marks == marks);
    realmrun_redraw_wake(&rd);
    CHECK(!realmrun_redraw_should_present(&rd));

    snapshot(&o);
    CHECK(realmrun_seat_overlay_confirm(&o, 0, 1));
    expect_one_change(&o, &rd);
    snapshot(&o);
    CHECK(realmrun_seat_overlay_handover(&o, 1) == REALMRUN_OK);
    expect_one_change(&o, &rd); /* old cursor tint must also be uploaded */
    snapshot(&o);
    realmrun_seat_overlay_disconnect(&o, 0);
    expect_one_change(&o, &rd);
    snapshot(&o);
    realmrun_seat_overlay_reconnect(&o, 0);
    expect_one_change(&o, &rd);
    snapshot(&o);
    realmrun_seat_overlay_set_cursor(&o, 600, 450);
    expect_one_change(&o, &rd); /* both old and new marker rectangles */
    snapshot(&o);
    realmrun_seat_overlay_set_cursor(&o, INT_MAX, INT_MIN);
    expect_one_change(&o, &rd); /* hide, erasing old cursor */
    CHECK(o.marks == marks + 6);
}

static void test_visible_identity_edit_and_removal(void)
{
    realmrun_seats m;
    realmrun_seats_init(&m, 1);
    realmrun_seats_prefill(&m, REALMRUN_AI_KNIGHT);
    realmrun_redraw rd;
    realmrun_redraw_init(&rd, NULL);
    realmrun_seat_overlay_config cfg = { FB_W, FB_H, 255, 0, &rd };
    realmrun_seat_overlay o;
    realmrun_seat_overlay_init(&o, &cfg);
    CHECK(realmrun_seat_overlay_sync_seat(&o, &m, 0) == REALMRUN_OK);
    snapshot(&o);
    CHECK(realmrun_seat_overlay_handover(&o, 0) == REALMRUN_OK);
    expect_one_change(&o, &rd);
    snapshot(&o);
    realmrun_seat_overlay_set_cursor(&o, 40, 400);
    expect_one_change(&o, &rd);
    snapshot(&o);
    realmrun_seat_overlay_disconnect(&o, 0);
    expect_one_change(&o, &rd);

    snapshot(&o);
    CHECK(realmrun_seats_set_side_meta(&m, 0, "New", 44, 0) == REALMRUN_OK);
    CHECK(realmrun_seats_rename(&m, 0, "New player") == REALMRUN_OK);
    uint64_t marks = o.marks;
    CHECK(realmrun_seat_overlay_sync_seat(&o, &m, 0) == REALMRUN_OK);
    CHECK(o.marks == marks + 1); /* identity + badge clear in one event */
    expect_one_change(&o, &rd);
    CHECK(!strcmp(o.seats[0].name, "New player"));
    CHECK(realmrun_seat_overlay_sync_seat(&o, &m, 0) == REALMRUN_OK);
    CHECK(o.marks == marks + 1);

    snapshot(&o);
    CHECK(realmrun_seats_set_ai(&m, 0, REALMRUN_AI_KNIGHT) == REALMRUN_OK);
    CHECK(realmrun_seat_overlay_sync_seat(&o, &m, 0) == REALMRUN_OK);
    expect_one_change(&o, &rd);
    CHECK(!realmrun_seat_overlay_blocks_input(&o));
    CHECK(realmrun_seat_overlay_active_side(&o) == -1);
    CHECK(realmrun_seat_overlay_active_colour(&o) == -1);
}

/* All six cursor marks fit the declared box and carry countable seat pips,
 * even when the side colour equals ink. Same-colour shapes are all distinct. */
static void test_six_accessible_cursor_marks(void)
{
    uint8_t images[6][28 * 28];
    for (int seat = 1; seat <= 6; seat++) {
        realmrun_seat_overlay o;
        realmrun_seat_overlay_init(&o, NULL);
        CHECK(realmrun_seat_overlay_set_seat(&o, 0, seat, 255, "") == REALMRUN_OK);
        CHECK(realmrun_seat_overlay_handover(&o, 0) == REALMRUN_OK);
        realmrun_seat_overlay_set_cursor(&o, 0, 0);
        realmrun_overlay_fb fb = { images[seat - 1], 28, 28, 0 };
        memset(images[seat - 1], 19, sizeof(images[0]));
        realmrun_seat_overlay_render(&o, &fb);
        int pips = 0;
        for (int x = 2; x < 26; x++)
            if (images[seat - 1][24 * 28 + x] == o.ink &&
                (x == 2 || images[seat - 1][24 * 28 + x - 1] != o.ink)) pips++;
        int start = 2 + (24 - (seat * 4 - 2)) / 2;
        for (int i = 0; i < seat; i++) {
            CHECK(images[seat - 1][24 * 28 + start + i * 4] == o.ink);
            if (i + 1 < seat)
                CHECK(images[seat - 1][24 * 28 + start + i * 4 + 2] == o.frame);
        }
        CHECK(pips == seat);
        CHECK(images[seat - 1][2 * 28 + 3] == o.frame); /* contrasting icon backing */
        for (int previous = 0; previous < seat - 1; previous++)
            CHECK(memcmp(images[previous], images[seat - 1], sizeof(images[0])) != 0);
    }
}

static void test_validation_pitch_and_extremes(void)
{
    realmrun_seat_overlay o;
    realmrun_seat_overlay_config cfg = { 32, 32, 255, 255, NULL };
    realmrun_seat_overlay_init(&o, &cfg);
    CHECK(o.ink != o.frame);
    realmrun_seat_overlay original = o;
    CHECK(realmrun_seat_overlay_set_seat(&o, -1, 1, 0, "") == REALMRUN_E_INVALID);
    CHECK(realmrun_seat_overlay_set_seat(&o, 0, INT_MIN, 0, "") == REALMRUN_E_INVALID);
    CHECK(realmrun_seat_overlay_set_seat(&o, 0, 9, 0, "") == REALMRUN_E_INVALID);
    CHECK(realmrun_seat_overlay_set_seat(&o, 0, 1, -1, "") == REALMRUN_E_INVALID);
    CHECK(realmrun_seat_overlay_set_seat(&o, 0, 1, 256, "") == REALMRUN_E_INVALID);
    CHECK(memcmp(&o, &original, sizeof(o)) == 0);
    CHECK(realmrun_seat_overlay_icon_for(INT_MIN) == 0);
    CHECK(realmrun_seat_overlay_sync_seat(&o, NULL, 0) == REALMRUN_E_INVALID);
    CHECK(realmrun_seat_overlay_set_seat(&o, 6, 7, 10, "Seven") == REALMRUN_OK);
    CHECK(realmrun_seat_overlay_set_seat(&o, 7, 8, 0, NULL) == REALMRUN_OK);

    realmrun_seats hm;
    realmrun_seats_init(&hm, 8);
    realmrun_seats_set_hotseat(&hm, 1);
    for (int i = 0; i < 8; i++) {
        CHECK(realmrun_seats_assign_human(&hm, i, "P", i + 1, REALMRUN_INSTANCE_KMT) == REALMRUN_OK);
        CHECK(realmrun_seat_overlay_sync_seat(&o, &hm, i) == REALMRUN_OK);
    }
    CHECK(o.seats[6].seat_number == 7 && o.seats[7].seat_number == 8);
    CHECK(realmrun_seat_overlay_handover(&o, 7) == REALMRUN_OK);
    realmrun_seat_overlay_disconnect(&o, 7);
    realmrun_seat_overlay_set_cursor(&o, 31, 31);

    enum { W = 32, H = 32, PITCH = 40, GUARD = 16 };
    uint8_t storage[GUARD + PITCH * H + GUARD];
    memset(storage, 123, sizeof(storage));
    realmrun_overlay_fb fb = { storage + GUARD, W, H, W - 1 };
    realmrun_seat_overlay_render(&o, &fb); /* short pitch rejected */
    fb.pitch = -1;
    realmrun_seat_overlay_render(&o, &fb); /* negative pitch rejected */
    for (size_t i = 0; i < sizeof(storage); i++) CHECK(storage[i] == 123);
    fb.pitch = PITCH;
    realmrun_seat_overlay_render(&o, &fb);
    for (int i = 0; i < GUARD; i++) {
        CHECK(storage[i] == 123);
        CHECK(storage[GUARD + PITCH * H + i] == 123);
    }
    for (int y = 0; y < H; y++)
        for (int x = W; x < PITCH; x++)
            CHECK(storage[GUARD + y * PITCH + x] == 123);
    CHECK(storage[GUARD + 31 * PITCH + 31] == o.frame);

    cfg.fb_w = INT_MAX;
    cfg.fb_h = INT_MAX;
    realmrun_seat_overlay_init(&o, &cfg);
    CHECK(realmrun_seat_overlay_set_seat(&o, 0, 6, 10, "") == REALMRUN_OK);
    realmrun_seat_overlay_set_cursor(&o, INT_MAX - 1, INT_MAX - 1);
    CHECK(realmrun_seat_overlay_handover(&o, 0) == REALMRUN_OK);
    realmrun_seat_overlay_render(&o, &fb); /* far outside target, bounded work */
    realmrun_seat_overlay_set_cursor(&o, INT_MIN, INT_MAX);
    CHECK(o.cursor_x == -1);
}

int main(void)
{
    test_banner_shown_and_dismissed();
    test_wrong_seat_ignored_while_banner_up();
    test_zero_presents_while_waiting();
    test_one_dirty_rect_per_change();
    test_badge_disconnect_reconnect();
    test_tint_per_seat_distinct();
    test_non_colour_cue_present();
    test_render_clips();
    test_sync_from_seats();
    test_routed_confirm_and_claim();
    test_sync_guid_serial_badges();
    test_dirty_pixels_and_duplicate_events();
    test_visible_identity_edit_and_removal();
    test_six_accessible_cursor_marks();
    test_validation_pitch_and_extremes();
    TEST_EXIT();
}
