/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Virtual-controller test harness suite (T-M2-10, COUCH-COOP-PLAN §8).
 *
 * Drives up to six SDL virtual game controllers through the real SDL controller
 * glue (src/platform/sdl_controller.c) into the core seat manager, asserting the
 * D-017 / D-018 couch-coop acceptance rows with no hardware, fully headless.
 * Returns VPAD_SKIP (ctest SKIP) when SDL < 2.24 or the virtual driver is
 * unavailable at runtime. */

#include "test_util.h"
#include "vpad_harness.h"

/* Attach `n` pads with distinct GUIDs (product id = index) and pump each one so
 * the seat manager records them in a deterministic connection order. */
static void attach_n(vpad *p, int n, vpad_bus *bus)
{
    for (int i = 0; i < n; i++) {
        char name[32];
        snprintf(name, sizeof name, "vpad-%d", i);
        CHECK(vpad_attach(&p[i], 0x1209, (uint16_t)(0x0100 + i), name) == 0);
        vpad_pump(bus);                 /* let the glue see each ADDED in order */
        CHECK(bus->added == 1);
    }
}

static void detach_all(vpad *p, int n, vpad_bus *bus)
{
    for (int i = 0; i < n; i++) {
        if (p[i].js) {
            vpad_detach(&p[i]);
            vpad_pump(bus);
        }
    }
}

/* 6 pads -> 6 human seats pre-filled 1..6 in connection order (D-018). */
static void test_six_pads_prefill(void)
{
    realmrun_seats m;
    realmrun_seats_init(&m, 6);
    vpad_bus bus;
    vpad_bus_init(&bus, &m);
    vpad pads[6];

    attach_n(pads, 6, &bus);
    CHECK(realmrun_seats_pad_count(&m) == 6);
    CHECK(realmrun_seats_human_limit(&m) == 6);

    realmrun_seats_prefill(&m, REALMRUN_AI_LORD);
    CHECK(realmrun_seats_human_count(&m) == 6);
    for (int i = 0; i < 6; i++) {
        CHECK(m.sides[i].type == REALMRUN_SIDE_HUMAN);
        CHECK(m.sides[i].player == i + 1);                 /* player 1 = first connected */
        CHECK(m.sides[i].dev_kind == REALMRUN_DEV_CONTROLLER);
        CHECK(m.sides[i].instance == pads[i].instance);    /* connection order */
    }
    CHECK(realmrun_seats_can_start(&m));

    detach_all(pads, 6, &bus);
    vpad_bus_shutdown(&bus);
}

/* 3 pads -> at most 3 humans, a 4th human is refused, the rest stay AI. */
static void test_three_pads_fourth_refused(void)
{
    realmrun_seats m;
    realmrun_seats_init(&m, 6);
    vpad_bus bus;
    vpad_bus_init(&bus, &m);
    vpad pads[3];

    attach_n(pads, 3, &bus);
    realmrun_seats_prefill(&m, REALMRUN_AI_KNIGHT);

    CHECK(realmrun_seats_human_count(&m) == 3);
    CHECK(realmrun_seats_human_limit(&m) == 3);
    for (int i = 3; i < 6; i++)
        CHECK(m.sides[i].type == REALMRUN_SIDE_AI);

    /* The 4th human is over the connected-controller limit -> refused. */
    CHECK(realmrun_seats_set_human(&m, 3) == REALMRUN_E_INVALID);
    CHECK(realmrun_seats_human_count(&m) == 3);

    detach_all(pads, 3, &bus);
    vpad_bus_shutdown(&bus);
}

/* 0 pads -> exactly one human seat on the shared keyboard/mouse/touch class. */
static void test_zero_pads_one_kmt(void)
{
    realmrun_seats m;
    realmrun_seats_init(&m, 6);
    vpad_bus bus;
    vpad_bus_init(&bus, &m);

    CHECK(realmrun_seats_pad_count(&m) == 0);
    CHECK(realmrun_seats_human_limit(&m) == 1);
    realmrun_seats_prefill(&m, REALMRUN_AI_KNIGHT);
    CHECK(realmrun_seats_human_count(&m) == 1);
    CHECK(m.sides[0].type == REALMRUN_SIDE_HUMAN);
    CHECK(m.sides[0].dev_kind == REALMRUN_DEV_KMT);
    CHECK(m.sides[0].instance == REALMRUN_INSTANCE_KMT);
    CHECK(realmrun_seats_can_start(&m));

    vpad_bus_shutdown(&bus);
}

/* Live hotplug grows then shrinks the human limit. */
static void test_hotplug_grows_shrinks(void)
{
    realmrun_seats m;
    realmrun_seats_init(&m, 6);
    vpad_bus bus;
    vpad_bus_init(&bus, &m);
    vpad pads[3];

    attach_n(pads, 2, &bus);
    CHECK(realmrun_seats_human_limit(&m) == 2);

    CHECK(vpad_attach(&pads[2], 0x1209, 0x0200, "grow") == 0);   /* plug a 3rd */
    vpad_pump(&bus);
    CHECK(bus.added == 1);
    CHECK(realmrun_seats_pad_count(&m) == 3);
    CHECK(realmrun_seats_human_limit(&m) == 3);                  /* grew */

    vpad_detach(&pads[1]);                                        /* unplug one */
    vpad_pump(&bus);
    CHECK(bus.removed == 1);
    CHECK(realmrun_seats_pad_count(&m) == 2);
    CHECK(realmrun_seats_human_limit(&m) == 2);                  /* shrank */

    vpad_detach(&pads[0]);
    vpad_detach(&pads[2]);
    vpad_pump(&bus);
    vpad_bus_shutdown(&bus);
}

/* Active-seat routing: the inactive pad is ignored (default) or read-only
 * (option); the active pad is delivered. */
static void test_active_routing(void)
{
    realmrun_seats m;
    realmrun_seats_init(&m, 6);
    vpad_bus bus;
    vpad_bus_init(&bus, &m);
    vpad pads[2];

    attach_n(pads, 2, &bus);
    realmrun_seats_prefill(&m, REALMRUN_AI_KNIGHT);      /* side0,1 = humans on pads */
    CHECK(realmrun_seats_activate(&m, 0) == REALMRUN_OK);

    /* inactive pad (seat 1), default ignore mode */
    vpad_button(&pads[1], SDL_CONTROLLER_BUTTON_A, 1);
    vpad_pump(&bus);
    CHECK(bus.route_count == 1);
    CHECK(bus.route[0] == REALMRUN_ROUTE_IGNORE);
    vpad_button(&pads[1], SDL_CONTROLLER_BUTTON_A, 0);
    vpad_pump(&bus);

    /* inactive pad, read-only option */
    realmrun_seats_set_inactive_mode(&m, REALMRUN_INACTIVE_READONLY);
    vpad_button(&pads[1], SDL_CONTROLLER_BUTTON_A, 1);
    vpad_pump(&bus);
    CHECK(bus.route_count == 1);
    CHECK(bus.route[0] == REALMRUN_ROUTE_READONLY);
    CHECK(bus.route_side[0] == 1);
    vpad_button(&pads[1], SDL_CONTROLLER_BUTTON_A, 0);
    vpad_pump(&bus);

    /* active pad (seat 0) is always delivered */
    vpad_button(&pads[0], SDL_CONTROLLER_BUTTON_A, 1);
    vpad_pump(&bus);
    CHECK(bus.route_count == 1);
    CHECK(bus.route[0] == REALMRUN_ROUTE_ACTIVE);
    CHECK(bus.route_side[0] == 0);
    vpad_button(&pads[0], SDL_CONTROLLER_BUTTON_A, 0);
    vpad_pump(&bus);

    detach_all(pads, 2, &bus);
    vpad_bus_shutdown(&bus);
}

/* A button press on an unclaimed connected pad offers to claim a seat. */
static void test_claim_on_button(void)
{
    realmrun_seats m;
    realmrun_seats_init(&m, 6);        /* no prefill: zero-setup join flow */
    vpad_bus bus;
    vpad_bus_init(&bus, &m);
    vpad pads[1];

    attach_n(pads, 1, &bus);
    CHECK(realmrun_seats_human_count(&m) == 0);

    vpad_button(&pads[0], SDL_CONTROLLER_BUTTON_A, 1);
    vpad_pump(&bus);
    CHECK(bus.route_count == 1);
    CHECK(bus.route[0] == REALMRUN_ROUTE_CLAIM);

    int side = -1;
    CHECK(realmrun_seats_claim(&m, pads[0].instance, &side) == REALMRUN_OK);
    CHECK(side == 0);
    CHECK(m.sides[0].type == REALMRUN_SIDE_HUMAN);
    CHECK(m.sides[0].instance == pads[0].instance);
    CHECK(realmrun_seats_human_count(&m) == 1);

    vpad_button(&pads[0], SDL_CONTROLLER_BUTTON_A, 0);
    vpad_pump(&bus);

    detach_all(pads, 1, &bus);
    vpad_bus_shutdown(&bus);
}

/* Two pads with the SAME GUID keep separate seats (routed by instance id). */
static void test_same_guid_separate_seats(void)
{
    realmrun_seats m;
    realmrun_seats_init(&m, 6);
    vpad_bus bus;
    vpad_bus_init(&bus, &m);
    vpad pads[2];

    CHECK(vpad_attach(&pads[0], 0x1209, 0x4242, "twins") == 0);
    vpad_pump(&bus);
    CHECK(vpad_attach(&pads[1], 0x1209, 0x4242, "twins") == 0);
    vpad_pump(&bus);

    CHECK(strcmp(pads[0].guid, pads[1].guid) == 0);        /* identical GUID */
    CHECK(pads[0].instance != pads[1].instance);           /* distinct instances */

    realmrun_seats_prefill(&m, REALMRUN_AI_KNIGHT);
    CHECK(realmrun_seats_human_count(&m) == 2);
    CHECK(m.sides[0].instance == pads[0].instance);
    CHECK(m.sides[1].instance == pads[1].instance);
    CHECK(strcmp(m.sides[0].guid, m.sides[1].guid) == 0);

    /* Routing still distinguishes them by instance, not GUID. */
    CHECK(realmrun_seats_activate(&m, 0) == REALMRUN_OK);
    vpad_button(&pads[1], SDL_CONTROLLER_BUTTON_A, 1);     /* the twin, inactive */
    vpad_pump(&bus);
    CHECK(bus.route_count == 1);
    CHECK(bus.route[0] == REALMRUN_ROUTE_IGNORE);
    vpad_button(&pads[1], SDL_CONTROLLER_BUTTON_A, 0);
    vpad_pump(&bus);

    detach_all(pads, 2, &bus);
    vpad_bus_shutdown(&bus);
}

/* Active-seat disconnect -> pause + prompt; the lock-out guard still reaches the
 * prompt via touch/mouse; reconnect by GUID restores the binding. */
static void test_disconnect_pause_reconnect(void)
{
    realmrun_seats m;
    realmrun_seats_init(&m, 6);
    vpad_bus bus;
    vpad_bus_init(&bus, &m);
    vpad pads[2];

    attach_n(pads, 2, &bus);
    realmrun_seats_prefill(&m, REALMRUN_AI_KNIGHT);
    CHECK(realmrun_seats_activate(&m, 0) == REALMRUN_OK);

    /* Unplug the ACTIVE seat's pad -> pause + prompt. */
    vpad_detach(&pads[0]);
    vpad_pump(&bus);
    CHECK(bus.removed == 1);
    CHECK(realmrun_seats_is_paused(&m));
    CHECK(m.sides[0].state == REALMRUN_SEAT_PAUSED);
    CHECK(m.sides[0].instance == REALMRUN_INSTANCE_NONE);

    /* Lock-out guard: touch/mouse (KMT) still reaches the paused active seat. */
    int side = -2;
    CHECK(vpad_route_kmt(&m, 1, &side) == REALMRUN_ROUTE_ACTIVE);
    CHECK(side == 0);

    /* Reconnect the same controller (same GUID) -> re-binds to its seat. */
    CHECK(vpad_attach(&pads[0], 0x1209, 0x0100, "vpad-0") == 0);
    vpad_pump(&bus);
    CHECK(bus.added == 1);
    CHECK(!realmrun_seats_is_paused(&m));
    CHECK(m.sides[0].state == REALMRUN_SEAT_READY);
    CHECK(m.sides[0].dev_kind == REALMRUN_DEV_CONTROLLER);
    CHECK(m.sides[0].instance == pads[0].instance);

    detach_all(pads, 2, &bus);
    vpad_bus_shutdown(&bus);
}

/* Lock-out guard in setup (no active seat yet): touch/mouse always route so the
 * UI is never unreachable, with or without controllers present. */
static void test_lockout_guard_setup(void)
{
    realmrun_seats m;
    realmrun_seats_init(&m, 6);
    vpad_bus bus;
    vpad_bus_init(&bus, &m);
    vpad pads[1];

    /* No controllers, no active seat (setup): KMT still routes (never ignored). */
    int side = -2;
    CHECK(vpad_route_kmt(&m, 1, &side) == REALMRUN_ROUTE_ACTIVE);

    /* With a controller present but not yet active, KMT is still the fallback. */
    attach_n(pads, 1, &bus);
    realmrun_seats_prefill(&m, REALMRUN_AI_KNIGHT);
    CHECK(vpad_route_kmt(&m, 0, &side) == REALMRUN_ROUTE_ACTIVE);

    detach_all(pads, 1, &bus);
    vpad_bus_shutdown(&bus);
}

/* Reconnect by GUID + serial (SDL's virtual desc carries no serial, so the
 * +serial disambiguation is exercised directly on the pure seat manager): two
 * disconnected seats share a GUID; the serial picks the right one. */
static void test_reconnect_guid_plus_serial(void)
{
    realmrun_seats m;
    realmrun_seats_init(&m, 6);

    /* Two controllers, same GUID, different serials -> two human seats (limit 2),
     * bound in connection order, then both dropped. */
    CHECK(realmrun_seats_pad_added(&m, 10, "DEAD", "S1", NULL) == REALMRUN_OK);
    CHECK(realmrun_seats_pad_added(&m, 11, "DEAD", "S2", NULL) == REALMRUN_OK);
    realmrun_seats_prefill(&m, REALMRUN_AI_KNIGHT);
    CHECK(realmrun_seats_human_count(&m) == 2);
    CHECK(strcmp(m.sides[0].serial, "S1") == 0);
    CHECK(strcmp(m.sides[1].serial, "S2") == 0);
    realmrun_seats_pad_removed(&m, 10);
    realmrun_seats_pad_removed(&m, 11);
    CHECK(m.sides[0].instance == REALMRUN_INSTANCE_NONE);
    CHECK(m.sides[1].instance == REALMRUN_INSTANCE_NONE);

    /* Re-add the "S2" controller: GUID is ambiguous, the serial disambiguates. */
    int rebound = -1;
    CHECK(realmrun_seats_pad_added(&m, 12, "DEAD", "S2", &rebound) == REALMRUN_OK);
    CHECK(rebound == 1);
    CHECK(m.sides[1].instance == 12);
    CHECK(m.sides[1].state == REALMRUN_SEAT_READY);
    CHECK(m.sides[0].instance == REALMRUN_INSTANCE_NONE);   /* untouched */
}

/* Unplug in setup flags a waiting seat and disables Start until it is resolved;
 * replugging the same controller clears the flag (D-018). */
static void test_setup_unplug_flags_start(void)
{
    realmrun_seats m;
    realmrun_seats_init(&m, 6);
    vpad_bus bus;
    vpad_bus_init(&bus, &m);
    vpad pads[2];

    attach_n(pads, 2, &bus);
    realmrun_seats_prefill(&m, REALMRUN_AI_KNIGHT);   /* 2 humans, no active seat */
    CHECK(realmrun_seats_can_start(&m));

    vpad_detach(&pads[1]);                            /* unplug a waiting seat */
    vpad_pump(&bus);
    CHECK(m.sides[1].state == REALMRUN_SEAT_FLAGGED);
    CHECK(!realmrun_seats_can_start(&m));             /* Start disabled */

    CHECK(vpad_attach(&pads[1], 0x1209, 0x0101, "vpad-1") == 0);  /* replug */
    vpad_pump(&bus);
    CHECK(m.sides[1].state == REALMRUN_SEAT_READY);
    CHECK(realmrun_seats_can_start(&m));              /* Start re-enabled */

    detach_all(pads, 2, &bus);
    vpad_bus_shutdown(&bus);
}

int main(void)
{
    if (!vpad_available()) {
        fprintf(stderr, "vpad: SDL virtual controllers unavailable (SDL < 2.24 or "
                        "no virtual driver) -> skipping\n");
        return VPAD_SKIP;
    }

    test_six_pads_prefill();
    test_three_pads_fourth_refused();
    test_zero_pads_one_kmt();
    test_hotplug_grows_shrinks();
    test_active_routing();
    test_claim_on_button();
    test_same_guid_separate_seats();
    test_disconnect_pause_reconnect();
    test_lockout_guard_setup();
    test_setup_unplug_flags_start();
    test_reconnect_guid_plus_serial();

    vpad_quit();
    TEST_EXIT();
}
