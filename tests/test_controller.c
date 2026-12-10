/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "test_util.h"

#include <math.h>
#include <string.h>

#include "../src/core/controller.h"
#include "../src/core/seats.h"

#define MAXACT 8

/* Press then release a button, returning the action emitted on the press. */
static realmrun_ctrl_action press(realmrun_ctrl_state *st, realmrun_ctrl_button btn)
{
    realmrun_ctrl_action out[MAXACT];
    memset(out, 0, sizeof out);
    int n = realmrun_ctrl_button_event(st, btn, 1, 0, out, MAXACT);
    CHECK(n == 1);
    realmrun_ctrl_action a = out[0];
    realmrun_ctrl_button_event(st, btn, 0, 0, out, MAXACT);   /* release, keep state tidy */
    return a;
}

static void chk_key(realmrun_ctrl_state *st, realmrun_ctrl_button btn, int key, unsigned mods)
{
    realmrun_ctrl_action a = press(st, btn);
    CHECK(a.kind == REALMRUN_CA_KEY);
    CHECK(a.key == key);
    CHECK(a.mods == mods);
    CHECK(a.pressed == 1);
}

static void chk_kind(realmrun_ctrl_state *st, realmrun_ctrl_button btn,
                     realmrun_ctrl_action_kind kind)
{
    realmrun_ctrl_action a = press(st, btn);
    CHECK(a.kind == kind);
}

/* --- both layers map exactly as settings-inventory §Controller ---------- */

static void test_base_layer(void)
{
    realmrun_ctrl_state st;
    realmrun_ctrl_state_init(&st, realmrun_ctrl_layout_claw_default(), NULL);
    CHECK(realmrun_ctrl_current_layer(&st) == 0);

    chk_kind(&st, REALMRUN_CBTN_A, REALMRUN_CA_MOUSE_LEFT);
    chk_kind(&st, REALMRUN_CBTN_RTRIGGER, REALMRUN_CA_MOUSE_LEFT);
    chk_kind(&st, REALMRUN_CBTN_LTRIGGER, REALMRUN_CA_MOUSE_RIGHT);
    chk_key(&st, REALMRUN_CBTN_B, REALMRUN_KEY_ESC, 0);
    chk_key(&st, REALMRUN_CBTN_X, REALMRUN_KEY_TAB, 0);
    chk_key(&st, REALMRUN_CBTN_Y, 'P', 0);
    chk_key(&st, REALMRUN_CBTN_START, REALMRUN_KEY_ENTER, 0);
    chk_key(&st, REALMRUN_CBTN_BACK, REALMRUN_KEY_F5, 0);
    chk_key(&st, REALMRUN_CBTN_L3, '0', 0);
    chk_key(&st, REALMRUN_CBTN_R3, REALMRUN_KEY_SPACE, 0);
    chk_key(&st, REALMRUN_CBTN_LB, REALMRUN_KEY_LCTRL, 0);
    chk_key(&st, REALMRUN_CBTN_DPAD_UP, 'H', 0);
    chk_key(&st, REALMRUN_CBTN_DPAD_RIGHT, 'S', 0);
    chk_key(&st, REALMRUN_CBTN_DPAD_DOWN, REALMRUN_KEY_INSERT, 0);
    chk_key(&st, REALMRUN_CBTN_DPAD_LEFT, REALMRUN_KEY_END, 0);

    /* RB is the layer-shift button: it emits LAYER_SHIFT, not a game action. */
    realmrun_ctrl_action out[MAXACT];
    int n = realmrun_ctrl_button_event(&st, REALMRUN_CBTN_RB, 1, 0, out, MAXACT);
    CHECK(n == 1 && out[0].kind == REALMRUN_CA_LAYER_SHIFT && out[0].pressed == 1);
    CHECK(realmrun_ctrl_current_layer(&st) == 1);
    realmrun_ctrl_button_event(&st, REALMRUN_CBTN_RB, 0, 0, out, MAXACT);
    CHECK(realmrun_ctrl_current_layer(&st) == 0);
}

static void test_shift_layer(void)
{
    realmrun_ctrl_state st;
    realmrun_ctrl_action out[MAXACT];
    realmrun_ctrl_state_init(&st, realmrun_ctrl_layout_claw_default(), NULL);

    /* hold RB -> shift layer */
    realmrun_ctrl_button_event(&st, REALMRUN_CBTN_RB, 1, 0, out, MAXACT);
    CHECK(realmrun_ctrl_current_layer(&st) == 1);

    chk_key(&st, REALMRUN_CBTN_X, REALMRUN_KEY_F2, 0);
    chk_key(&st, REALMRUN_CBTN_Y, 'L', REALMRUN_CMOD_CTRL);
    chk_key(&st, REALMRUN_CBTN_BACK, REALMRUN_KEY_F1, 0);
    chk_kind(&st, REALMRUN_CBTN_START, REALMRUN_CA_OSK);
    chk_key(&st, REALMRUN_CBTN_L3, REALMRUN_KEY_HOME, 0);
    chk_key(&st, REALMRUN_CBTN_R3, 'U', REALMRUN_CMOD_CTRL);
    chk_key(&st, REALMRUN_CBTN_LB, REALMRUN_KEY_LSHIFT, 0);
    chk_key(&st, REALMRUN_CBTN_DPAD_UP, 'S', REALMRUN_CMOD_SHIFT);
    chk_key(&st, REALMRUN_CBTN_DPAD_RIGHT, 'D', REALMRUN_CMOD_SHIFT);
    chk_key(&st, REALMRUN_CBTN_DPAD_DOWN, 'E', REALMRUN_CMOD_CTRL);
    chk_key(&st, REALMRUN_CBTN_DPAD_LEFT, 'Q', 0);

    /* unlisted controls inherit the base layer while RB is held */
    chk_kind(&st, REALMRUN_CBTN_A, REALMRUN_CA_MOUSE_LEFT);   /* A still left click */
    chk_key(&st, REALMRUN_CBTN_B, REALMRUN_KEY_ESC, 0);       /* B still Esc        */

    realmrun_ctrl_button_event(&st, REALMRUN_CBTN_RB, 0, 0, out, MAXACT);
}

static void test_hold_rb_switch_mid_press(void)
{
    realmrun_ctrl_state st;
    realmrun_ctrl_action out[MAXACT];
    realmrun_ctrl_state_init(&st, realmrun_ctrl_layout_claw_default(), NULL);

    /* RB down -> layer 1; X press now means F2 (not Tab) */
    realmrun_ctrl_button_event(&st, REALMRUN_CBTN_RB, 1, 0, out, MAXACT);
    int n = realmrun_ctrl_button_event(&st, REALMRUN_CBTN_X, 1, 0, out, MAXACT);
    CHECK(n == 1 && out[0].kind == REALMRUN_CA_KEY && out[0].key == REALMRUN_KEY_F2);
    /* X is still held when RB is released mid-press */
    realmrun_ctrl_button_event(&st, REALMRUN_CBTN_X, 0, 0, out, MAXACT);

    /* release RB -> back to layer 0; Y now means P again */
    realmrun_ctrl_button_event(&st, REALMRUN_CBTN_RB, 0, 0, out, MAXACT);
    CHECK(realmrun_ctrl_current_layer(&st) == 0);
    n = realmrun_ctrl_button_event(&st, REALMRUN_CBTN_Y, 1, 0, out, MAXACT);
    CHECK(n == 1 && out[0].kind == REALMRUN_CA_KEY && out[0].key == 'P');
    realmrun_ctrl_button_event(&st, REALMRUN_CBTN_Y, 0, 0, out, MAXACT);
}

/* --- analog stick: deadzone + repeat deadline (no internal timers) ------ */

static void test_deadzone(void)
{
    realmrun_ctrl_state st;
    realmrun_ctrl_action out[MAXACT];
    realmrun_ctrl_state_init(&st, realmrun_ctrl_layout_claw_default(), NULL);

    /* right stick nudged inside the 0.25 deadzone (0.1 of full scale): no move */
    int n = realmrun_ctrl_axis_event(&st, REALMRUN_CAXIS_RIGHTX, (int32_t)(0.1f * 32767), 0,
                                     out, MAXACT);
    CHECK(n == 0);
    CHECK(realmrun_ctrl_next_deadline(&st, NULL) == 0);
    CHECK(realmrun_ctrl_tick(&st, 100, out, MAXACT) == 0);

    /* push it to 0.8 of full scale: now it drives the pointer */
    realmrun_ctrl_axis_event(&st, REALMRUN_CAXIS_RIGHTX, (int32_t)(0.8f * 32767), 0, out, MAXACT);
    uint32_t due = 0;
    CHECK(realmrun_ctrl_next_deadline(&st, &due) == 1);
    CHECK(due == 16);                               /* stick_t 0 + repeat_ms 16 */
    CHECK(realmrun_ctrl_tick(&st, 0, out, MAXACT) == 0);   /* no time elapsed yet */

    n = realmrun_ctrl_tick(&st, 16, out, MAXACT);
    CHECK(n == 1 && out[0].kind == REALMRUN_CA_POINTER);
    CHECK(out[0].dx > 0.0f);                         /* +X deflection -> +dx */
    CHECK(fabsf(out[0].dy) < 1e-4f);

    /* re-centre: no more movement, block forever */
    realmrun_ctrl_axis_event(&st, REALMRUN_CAXIS_RIGHTX, 0, 20, out, MAXACT);
    CHECK(realmrun_ctrl_next_deadline(&st, NULL) == 0);
    CHECK(realmrun_ctrl_tick(&st, 40, out, MAXACT) == 0);
}

static void test_repeat_and_scroll(void)
{
    realmrun_ctrl_state st;
    realmrun_ctrl_action out[MAXACT];
    realmrun_ctrl_state_init(&st, realmrun_ctrl_layout_claw_default(), NULL);

    /* left stick = map scroll; deflect -Y (up) */
    realmrun_ctrl_axis_event(&st, REALMRUN_CAXIS_LEFTY, (int32_t)(-0.9f * 32767), 0, out, MAXACT);
    uint32_t due = 0;
    CHECK(realmrun_ctrl_next_deadline(&st, &due) == 1 && due == 16);

    int n = realmrun_ctrl_tick(&st, 16, out, MAXACT);
    CHECK(n == 1 && out[0].kind == REALMRUN_CA_SCROLL);
    CHECK(out[0].dy < 0.0f);

    /* the deadline advances with each emit (repeat) */
    CHECK(realmrun_ctrl_next_deadline(&st, &due) == 1 && due == 32);
    n = realmrun_ctrl_tick(&st, 32, out, MAXACT);
    CHECK(n == 1 && out[0].kind == REALMRUN_CA_SCROLL);
}

/* --- hotplug add/remove, forwarded into the seat manager ---------------- */

static void test_hotplug_bookkeeping(void)
{
    realmrun_ctrl_manager mgr;
    realmrun_ctrl_manager_init(&mgr);

    CHECK(realmrun_ctrl_pad_count(&mgr) == 0);
    CHECK(realmrun_ctrl_added(&mgr, NULL, 10, "G0", "", NULL, NULL) == REALMRUN_OK);
    CHECK(realmrun_ctrl_added(&mgr, NULL, 11, "G1", "", NULL, NULL) == REALMRUN_OK);
    CHECK(realmrun_ctrl_pad_count(&mgr) == 2);
    CHECK(realmrun_ctrl_pad_state(&mgr, 10) != NULL);
    CHECK(realmrun_ctrl_pad_state(&mgr, 99) == NULL);

    /* a tracked pad gets its own live mapper (default claw-default layout) */
    realmrun_ctrl_state *m = realmrun_ctrl_pad_state(&mgr, 11);
    realmrun_ctrl_action out[MAXACT];
    int n = realmrun_ctrl_button_event(m, REALMRUN_CBTN_B, 1, 0, out, MAXACT);
    CHECK(n == 1 && out[0].kind == REALMRUN_CA_KEY && out[0].key == REALMRUN_KEY_ESC);

    realmrun_ctrl_removed(&mgr, NULL, 10);
    CHECK(realmrun_ctrl_pad_count(&mgr) == 1);
    CHECK(realmrun_ctrl_pad_state(&mgr, 10) == NULL);
    realmrun_ctrl_removed(&mgr, NULL, 11);
    CHECK(realmrun_ctrl_pad_count(&mgr) == 0);
}

static void test_hotplug_into_seats(void)
{
    realmrun_ctrl_manager mgr;
    realmrun_ctrl_manager_init(&mgr);
    realmrun_seats s;
    realmrun_seats_init(&s, 4);

    /* add forwards to the seat manager: pad tracked there too, unclaimed */
    int rebound = 123;
    CHECK(realmrun_ctrl_added(&mgr, &s, 20, "GUID-A", "SER-A", NULL, &rebound) == REALMRUN_OK);
    CHECK(rebound == -1);
    CHECK(realmrun_seats_pad_count(&s) == 1);

    /* claim it for a seat, unplug, re-plug the same controller (new instance id) */
    int side = -1;
    CHECK(realmrun_seats_claim(&s, 20, &side) == REALMRUN_OK);
    CHECK(side >= 0);

    realmrun_ctrl_removed(&mgr, &s, 20);
    CHECK(realmrun_ctrl_pad_count(&mgr) == 0);
    CHECK(realmrun_seats_pad_count(&s) == 0);

    int rebound2 = -1;
    CHECK(realmrun_ctrl_added(&mgr, &s, 21, "GUID-A", "SER-A", NULL, &rebound2) == REALMRUN_OK);
    CHECK(rebound2 == side);              /* re-bound to the same seat by GUID+serial */
    CHECK(realmrun_ctrl_pad_count(&mgr) == 1);
}

/* --- layout as data: serialise / parse / reset (feeds T-M2-07) ---------- */

static void test_layout_roundtrip(void)
{
    realmrun_ctrl_layout a;
    realmrun_ctrl_layout_reset(&a);
    CHECK(strcmp(a.id, "claw-default") == 0);

    char buf[REALMRUN_CTRL_SERIAL_CAP];
    size_t len = 0;
    CHECK(realmrun_ctrl_layout_serialize(&a, buf, sizeof buf, &len) == REALMRUN_OK);
    CHECK(len > 0 && buf[len] == '\0');

    realmrun_ctrl_layout b;
    CHECK(realmrun_ctrl_layout_deserialize(buf, len, &b) == REALMRUN_OK);
    CHECK(memcmp(&a, &b, sizeof a) == 0);   /* exact round trip incl. the id */
}

static void test_layout_parse_errors(void)
{
    realmrun_ctrl_layout out;
    /* a binding before any [layerN] section is rejected */
    const char *bad1 = "version=1\na=mouse_left\n";
    CHECK(realmrun_ctrl_layout_deserialize(bad1, strlen(bad1), &out) == REALMRUN_E_INVALID);
    /* an unknown action token is rejected */
    const char *bad2 = "[layer0]\na=teleport\n";
    CHECK(realmrun_ctrl_layout_deserialize(bad2, strlen(bad2), &out) == REALMRUN_E_INVALID);
    /* a minimal valid fragment parses, unset controls default sensibly */
    const char *ok = "id=mine\n[layer0]\na=key:ctrl+shift+q\nlstick=scroll\n";
    CHECK(realmrun_ctrl_layout_deserialize(ok, strlen(ok), &out) == REALMRUN_OK);
    CHECK(out.layers[0].buttons[REALMRUN_CBTN_A].kind == REALMRUN_CA_KEY);
    CHECK(out.layers[0].buttons[REALMRUN_CBTN_A].key == 'Q');
    CHECK(out.layers[0].buttons[REALMRUN_CBTN_A].mods ==
          (REALMRUN_CMOD_CTRL | REALMRUN_CMOD_SHIFT));
    CHECK(out.layers[0].buttons[REALMRUN_CBTN_B].kind == REALMRUN_CA_NONE);
    CHECK(out.layers[0].sticks[REALMRUN_CSTICK_LEFT] == REALMRUN_CROLE_SCROLL);
    CHECK(out.layers[1].buttons[REALMRUN_CBTN_A].kind == REALMRUN_CA_INHERIT);
}

int main(void)
{
    test_base_layer();
    test_shift_layer();
    test_hold_rb_switch_mid_press();
    test_deadzone();
    test_repeat_and_scroll();
    test_hotplug_bookkeeping();
    test_hotplug_into_seats();
    test_layout_roundtrip();
    test_layout_parse_errors();
    TEST_EXIT();
}
