/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "test_util.h"

#include <stdio.h>
#include <string.h>

#include "../src/core/seats.h"

/* Synthetic virtual pads only -- no SDL, no game data (D-006, COUCH-COOP-PLAN §8).
 * Each helper mints a deterministic GUID/serial so connection order and GUID
 * re-binding can be asserted. */

static void add_pad(realmrun_seats *m, realmrun_instance_id id, const char *guid,
                    const char *serial, int *rebound)
{
    int r = -999;
    realmrun_err e = realmrun_seats_pad_added(m, id, guid, serial, &r);
    CHECK(e == REALMRUN_OK);
    if (rebound) *rebound = r;
}

/* n pads with distinct GUIDs/serials, instance ids 10, 11, ... */
static void add_distinct_pads(realmrun_seats *m, int n)
{
    static const char *guids[6] = { "GUID-A", "GUID-B", "GUID-C",
                                    "GUID-D", "GUID-E", "GUID-F" };
    static const char *serials[6] = { "SNA", "SNB", "SNC", "SND", "SNE", "SNF" };
    for (int i = 0; i < n; i++)
        add_pad(m, 10 + i, guids[i], serials[i], NULL);
}

static int count_human(const realmrun_seats *m)
{
    return realmrun_seats_human_count(m);
}

int main(void)
{
    /* === D-018: 6 pads -> 6 human seats pre-filled 1-6 in connection order === */
    {
        realmrun_seats m;
        realmrun_seats_init(&m, 8);           /* scenario with 8 sides */
        add_distinct_pads(&m, 6);
        realmrun_seats_prefill(&m, REALMRUN_AI_LORD);

        CHECK(realmrun_seats_pad_count(&m) == 6);
        CHECK(realmrun_seats_human_limit(&m) == 6);
        CHECK(count_human(&m) == 6);
        CHECK(realmrun_seats_can_start(&m));

        /* first six sides human, players 1..6 in connection (instance) order */
        for (int i = 0; i < 6; i++) {
            CHECK(m.sides[i].type == REALMRUN_SIDE_HUMAN);
            CHECK(m.sides[i].player == i + 1);
            CHECK(m.sides[i].dev_kind == REALMRUN_DEV_CONTROLLER);
            CHECK(m.sides[i].instance == 10 + i);
        }
        /* remaining two sides AI at the requested default level */
        for (int i = 6; i < 8; i++) {
            CHECK(m.sides[i].type == REALMRUN_SIDE_AI);
            CHECK(m.sides[i].ai_level == REALMRUN_AI_LORD);
        }
    }

    /* === 3 pads -> at most 3 humans, a 4th human refused, rest AI === */
    {
        realmrun_seats m;
        realmrun_seats_init(&m, 6);
        add_distinct_pads(&m, 3);
        realmrun_seats_prefill(&m, REALMRUN_AI_KNIGHT);

        CHECK(realmrun_seats_human_limit(&m) == 3);
        CHECK(count_human(&m) == 3);
        CHECK(realmrun_seats_can_start(&m));
        CHECK(m.sides[3].type == REALMRUN_SIDE_AI);

        /* promoting a 4th side to human is refused over the limit */
        realmrun_err e = realmrun_seats_set_human(&m, 3);
        CHECK(e == REALMRUN_E_INVALID);
        CHECK(count_human(&m) == 3);
    }

    /* === 0 pads -> exactly one human seat on the shared KMT device === */
    {
        realmrun_seats m;
        realmrun_seats_init(&m, 4);
        realmrun_seats_prefill(&m, REALMRUN_AI_WARLORD);

        CHECK(realmrun_seats_pad_count(&m) == 0);
        CHECK(realmrun_seats_human_limit(&m) == 1);
        CHECK(count_human(&m) == 1);
        CHECK(m.sides[0].type == REALMRUN_SIDE_HUMAN);
        CHECK(m.sides[0].dev_kind == REALMRUN_DEV_KMT);
        CHECK(m.sides[0].instance == REALMRUN_INSTANCE_KMT);
        CHECK(m.sides[0].player == 1);
        CHECK(m.sides[1].type == REALMRUN_SIDE_AI);
        CHECK(m.sides[1].ai_level == REALMRUN_AI_WARLORD);
        CHECK(realmrun_seats_can_start(&m));
    }

    /* === live hotplug in setup grows the limit and adds a pre-filled seat === */
    {
        realmrun_seats m;
        realmrun_seats_init(&m, 6);
        add_distinct_pads(&m, 2);
        realmrun_seats_prefill(&m, REALMRUN_AI_KNIGHT);
        CHECK(count_human(&m) == 2);
        CHECK(realmrun_seats_human_limit(&m) == 2);

        /* plug a third pad, re-run the auto pre-fill (screen redraw on the event) */
        add_pad(&m, 30, "GUID-NEW", "SN3", NULL);
        CHECK(realmrun_seats_human_limit(&m) == 3);
        realmrun_seats_prefill(&m, REALMRUN_AI_KNIGHT);
        CHECK(count_human(&m) == 3);
        CHECK(m.sides[2].type == REALMRUN_SIDE_HUMAN);
        CHECK(m.sides[2].instance == 30);
    }

    /* === unplug during setup: seat FLAGGED, Start disabled until resolved (Q10) === */
    {
        realmrun_seats m;
        realmrun_seats_init(&m, 4);
        add_distinct_pads(&m, 2);
        realmrun_seats_prefill(&m, REALMRUN_AI_KNIGHT);
        CHECK(realmrun_seats_can_start(&m));

        /* no active turn in setup -> active == -1, so the seat is flagged, not paused */
        realmrun_seats_pad_removed(&m, 11);
        CHECK(m.sides[1].state == REALMRUN_SEAT_FLAGGED);
        CHECK(m.sides[1].instance == REALMRUN_INSTANCE_NONE);
        CHECK(!realmrun_seats_can_start(&m));          /* Start disabled while flagged */
        CHECK(realmrun_seats_human_limit(&m) == 1);    /* limit shrank to 1 connected pad */

        /* resolve by setting that side to AI -> Start enabled again */
        realmrun_err e = realmrun_seats_set_ai(&m, 1, REALMRUN_AI_LORD);
        CHECK(e == REALMRUN_OK);
        CHECK(count_human(&m) == 1);
        CHECK(realmrun_seats_can_start(&m));
    }

    /* === reconnect by GUID+serial clears the flag === */
    {
        realmrun_seats m;
        realmrun_seats_init(&m, 4);
        add_distinct_pads(&m, 2);
        realmrun_seats_prefill(&m, REALMRUN_AI_KNIGHT);

        realmrun_seats_pad_removed(&m, 11);
        CHECK(m.sides[1].state == REALMRUN_SEAT_FLAGGED);

        /* SDL hands out a fresh instance id on re-plug; GUID+serial re-bind */
        int rebound = -1;
        add_pad(&m, 99, "GUID-B", "SNB", &rebound);
        CHECK(rebound == 1);
        CHECK(m.sides[1].state == REALMRUN_SEAT_READY);
        CHECK(m.sides[1].instance == 99);
        CHECK(realmrun_seats_can_start(&m));
    }

    /* === two identical pads (same GUID, no serial) keep separate seats (C2) === */
    {
        realmrun_seats m;
        realmrun_seats_init(&m, 4);
        add_pad(&m, 20, "SAME-GUID", "", NULL);
        add_pad(&m, 21, "SAME-GUID", "", NULL);
        realmrun_seats_prefill(&m, REALMRUN_AI_KNIGHT);

        CHECK(count_human(&m) == 2);
        CHECK(m.sides[0].instance == 20);
        CHECK(m.sides[1].instance == 21);
        CHECK(m.sides[0].instance != m.sides[1].instance);

        /* ambiguous reconnect (same GUID, empty serial) does NOT auto-rebind;
         * it falls back to press-to-claim */
        realmrun_seats_pad_removed(&m, 20);
        realmrun_seats_pad_removed(&m, 21);
        int rebound = -2;
        add_pad(&m, 40, "SAME-GUID", "", &rebound);
        CHECK(rebound == -1);                 /* ambiguous -> left unclaimed */

        /* resolve it with the explicit "press a button to claim seat N" prompt */
        realmrun_err e = realmrun_seats_claim_side(&m, 40, 0);
        CHECK(e == REALMRUN_OK);
        CHECK(m.sides[0].instance == 40);
        CHECK(m.sides[0].state == REALMRUN_SEAT_READY);
    }

    /* === routing: active seat's pad acts; a foreign seat's pad is ignored;
     *     shared KMT acts for the active seat === */
    {
        realmrun_seats m;
        realmrun_seats_init(&m, 4);
        add_distinct_pads(&m, 2);
        realmrun_seats_prefill(&m, REALMRUN_AI_KNIGHT);
        realmrun_seats_activate(&m, 0);        /* seat 0's turn */
        CHECK(realmrun_seats_active(&m) == 0);

        int seat = -5;
        realmrun_input_event ev;

        /* active seat's controller -> delivered */
        ev = (realmrun_input_event){ REALMRUN_DEV_CONTROLLER, 10, 1 };
        CHECK(realmrun_seats_route(&m, &ev, &seat) == REALMRUN_ROUTE_ACTIVE);
        CHECK(seat == 0);

        /* another seat's controller (instance 11, seat 1) -> ignored by default */
        ev = (realmrun_input_event){ REALMRUN_DEV_CONTROLLER, 11, 1 };
        CHECK(realmrun_seats_route(&m, &ev, &seat) == REALMRUN_ROUTE_IGNORE);

        /* shared keyboard/mouse/touch -> acts for the active seat */
        ev = (realmrun_input_event){ REALMRUN_DEV_KMT, REALMRUN_INSTANCE_KMT, 0 };
        CHECK(realmrun_seats_route(&m, &ev, &seat) == REALMRUN_ROUTE_ACTIVE);
        CHECK(seat == 0);

        /* an unclaimed pad's button press -> offered as a claim, not game input */
        add_pad(&m, 50, "GUID-UNCLAIMED", "SNU", NULL);
        ev = (realmrun_input_event){ REALMRUN_DEV_CONTROLLER, 50, 1 };
        CHECK(realmrun_seats_route(&m, &ev, &seat) == REALMRUN_ROUTE_CLAIM);
        /* ...but an idle (non-press) event from it is simply ignored */
        ev = (realmrun_input_event){ REALMRUN_DEV_CONTROLLER, 50, 0 };
        CHECK(realmrun_seats_route(&m, &ev, &seat) == REALMRUN_ROUTE_IGNORE);

        /* readonly mode: the foreign pad is delivered as look/info only */
        realmrun_seats_set_inactive_mode(&m, REALMRUN_INACTIVE_READONLY);
        ev = (realmrun_input_event){ REALMRUN_DEV_CONTROLLER, 11, 1 };
        CHECK(realmrun_seats_route(&m, &ev, &seat) == REALMRUN_ROUTE_READONLY);
        CHECK(seat == 1);
    }

    /* === active seat disconnect pauses the game; lock-out guard still reaches
     *     the prompt via KMT; reconnect resumes === */
    {
        realmrun_seats m;
        realmrun_seats_init(&m, 4);
        add_distinct_pads(&m, 2);
        realmrun_seats_prefill(&m, REALMRUN_AI_KNIGHT);
        realmrun_seats_activate(&m, 0);

        realmrun_seats_pad_removed(&m, 10);            /* active seat's pad gone mid-turn */
        CHECK(m.sides[0].state == REALMRUN_SEAT_PAUSED);
        CHECK(realmrun_seats_is_paused(&m));

        /* lock-out guard: shared KMT still routes to the (paused) active seat so
         * the pause prompt and options stay reachable (D-015) */
        int seat = -1;
        realmrun_input_event kmt = { REALMRUN_DEV_KMT, REALMRUN_INSTANCE_KMT, 1 };
        CHECK(realmrun_seats_route(&m, &kmt, &seat) == REALMRUN_ROUTE_ACTIVE);
        CHECK(seat == 0);

        /* reconnect the same pad by GUID+serial resumes the seat */
        int rebound = -1;
        add_pad(&m, 70, "GUID-A", "SNA", &rebound);
        CHECK(rebound == 0);
        CHECK(!realmrun_seats_is_paused(&m));
        CHECK(m.sides[0].state == REALMRUN_SEAT_READY);
    }

    /* === zero-setup join: claim an unclaimed pad to the next free seat === */
    {
        realmrun_seats m;
        realmrun_seats_init(&m, 4);
        add_distinct_pads(&m, 1);
        realmrun_seats_prefill(&m, REALMRUN_AI_KNIGHT);
        CHECK(count_human(&m) == 1);

        add_pad(&m, 60, "GUID-JOIN", "SNJ", NULL);     /* a second pad arrives */
        int side = -1;
        realmrun_err e = realmrun_seats_claim(&m, 60, &side);
        CHECK(e == REALMRUN_OK);
        CHECK(side == 1);                               /* lowest free side */
        CHECK(m.sides[1].type == REALMRUN_SIDE_HUMAN);
        CHECK(m.sides[1].instance == 60);
        CHECK(m.sides[1].player == 2);
        CHECK(count_human(&m) == 2);

        /* claiming an already-bound pad is refused */
        CHECK(realmrun_seats_claim(&m, 60, &side) == REALMRUN_E_INVALID);
        /* claiming a non-existent pad reports not-found */
        CHECK(realmrun_seats_claim(&m, 12345, &side) == REALMRUN_E_NOT_FOUND);
    }

    /* === reorder / reassign / rename === */
    {
        realmrun_seats m;
        realmrun_seats_init(&m, 4);
        add_distinct_pads(&m, 2);
        realmrun_seats_prefill(&m, REALMRUN_AI_KNIGHT);

        CHECK(realmrun_seats_rename(&m, 0, "Michael") == REALMRUN_OK);
        CHECK(strcmp(m.sides[0].player_name, "Michael") == 0);

        /* swap who is player 1 / player 2 */
        CHECK(m.sides[0].player == 1 && m.sides[1].player == 2);
        CHECK(realmrun_seats_reorder(&m, 0, 1) == REALMRUN_OK);
        CHECK(m.sides[0].player == 2 && m.sides[1].player == 1);

        /* reassigning a human side to AI frees a slot and drops it from active */
        realmrun_seats_activate(&m, 1);
        CHECK(realmrun_seats_set_ai(&m, 1, REALMRUN_AI_WARLORD) == REALMRUN_OK);
        CHECK(m.sides[1].type == REALMRUN_SIDE_AI);
        CHECK(realmrun_seats_active(&m) == -1);

        /* a non-human side cannot be reordered/renamed/activated */
        CHECK(realmrun_seats_reorder(&m, 0, 1) == REALMRUN_E_INVALID);
        CHECK(realmrun_seats_rename(&m, 1, "x") == REALMRUN_E_INVALID);
        CHECK(realmrun_seats_activate(&m, 1) == REALMRUN_E_INVALID);
    }

    /* === "not used" only where the scenario allows it === */
    {
        realmrun_seats m;
        realmrun_seats_init(&m, 3);
        realmrun_seats_set_side_meta(&m, 0, "Alpha", 1, 0);   /* not allowed unused */
        realmrun_seats_set_side_meta(&m, 1, "Beta", 2, 1);    /* allowed unused */
        CHECK(realmrun_seats_set_unused(&m, 0) == REALMRUN_E_INVALID);
        CHECK(realmrun_seats_set_unused(&m, 1) == REALMRUN_OK);
        CHECK(m.sides[1].type == REALMRUN_SIDE_UNUSED);
    }

    /* === "Same as last game": serialise -> deserialise round-trip, then
     *     re-bind pads by GUID+serial === */
    {
        realmrun_seats m;
        realmrun_seats_init(&m, 4);
        realmrun_seats_set_side_meta(&m, 0, "Sirians", 3, 0);
        realmrun_seats_set_side_meta(&m, 1, "Storm Giants", 5, 1);
        realmrun_seats_set_side_meta(&m, 2, "Grey Dwarves", 7, 1);
        realmrun_seats_set_side_meta(&m, 3, "Orcs of Kor", 9, 1);
        add_distinct_pads(&m, 2);
        realmrun_seats_prefill(&m, REALMRUN_AI_LORD);
        realmrun_seats_rename(&m, 0, "Michael");
        realmrun_seats_rename(&m, 1, "Guest");
        realmrun_seats_set_inactive_mode(&m, REALMRUN_INACTIVE_READONLY);

        char buf[REALMRUN_SEATS_SERIAL_CAP];
        size_t len = 0;
        CHECK(realmrun_seats_serialize(&m, buf, sizeof(buf), &len) == REALMRUN_OK);
        CHECK(len > 0 && buf[len] == '\0');

        realmrun_seats r;
        CHECK(realmrun_seats_deserialize(buf, len, &r) == REALMRUN_OK);

        /* persistent assignment restored exactly */
        CHECK(r.side_count == 4);
        CHECK(r.inactive_mode == REALMRUN_INACTIVE_READONLY);
        CHECK(strcmp(r.sides[0].name, "Sirians") == 0);
        CHECK(strcmp(r.sides[1].name, "Storm Giants") == 0);
        CHECK(r.sides[1].allow_unused == 1 && r.sides[0].allow_unused == 0);
        CHECK(r.sides[0].colour == 3 && r.sides[3].colour == 9);
        CHECK(r.sides[0].type == REALMRUN_SIDE_HUMAN);
        CHECK(r.sides[1].type == REALMRUN_SIDE_HUMAN);
        CHECK(r.sides[2].type == REALMRUN_SIDE_AI && r.sides[2].ai_level == REALMRUN_AI_LORD);
        CHECK(strcmp(r.sides[0].player_name, "Michael") == 0);
        CHECK(strcmp(r.sides[1].player_name, "Guest") == 0);
        CHECK(r.sides[0].player == 1 && r.sides[1].player == 2);
        CHECK(strcmp(r.sides[0].guid, "GUID-A") == 0);
        CHECK(strcmp(r.sides[1].serial, "SNB") == 0);

        /* controller seats come back disconnected (FLAGGED), pending their pad */
        CHECK(r.sides[0].dev_kind == REALMRUN_DEV_CONTROLLER);
        CHECK(r.sides[0].instance == REALMRUN_INSTANCE_NONE);
        CHECK(r.sides[0].state == REALMRUN_SEAT_FLAGGED);
        CHECK(!realmrun_seats_can_start(&r));

        /* re-plugging the known pads re-binds them by GUID+serial */
        int rebound = -1;
        add_pad(&r, 200, "GUID-A", "SNA", &rebound);
        CHECK(rebound == 0);
        add_pad(&r, 201, "GUID-B", "SNB", &rebound);
        CHECK(rebound == 1);
        CHECK(r.sides[0].state == REALMRUN_SEAT_READY);
        CHECK(r.sides[1].state == REALMRUN_SEAT_READY);
        CHECK(realmrun_seats_can_start(&r));
    }

    /* === KMT-only "Same as last game" restores a READY seat (0-pad case) === */
    {
        realmrun_seats m;
        realmrun_seats_init(&m, 3);
        realmrun_seats_set_side_meta(&m, 0, "Solo", 1, 0);
        realmrun_seats_prefill(&m, REALMRUN_AI_KNIGHT);   /* 0 pads -> 1 KMT seat */

        char buf[REALMRUN_SEATS_SERIAL_CAP];
        size_t len = 0;
        CHECK(realmrun_seats_serialize(&m, buf, sizeof(buf), &len) == REALMRUN_OK);

        realmrun_seats r;
        CHECK(realmrun_seats_deserialize(buf, len, &r) == REALMRUN_OK);
        CHECK(r.sides[0].type == REALMRUN_SIDE_HUMAN);
        CHECK(r.sides[0].dev_kind == REALMRUN_DEV_KMT);
        CHECK(r.sides[0].state == REALMRUN_SEAT_READY);   /* KMT always present */
        CHECK(realmrun_seats_can_start(&r));
    }

    /* === malformed / truncated input is rejected, not crashed === */
    {
        realmrun_seats r;
        /* missing "sides=" and "version=" */
        CHECK(realmrun_seats_deserialize("garbage\n", 8, &r) == REALMRUN_E_INVALID);
        /* a line with no '=' */
        CHECK(realmrun_seats_deserialize("version=1\nsides=2\nnokeyvalue\n",
                                         (size_t)strlen("version=1\nsides=2\nnokeyvalue\n"),
                                         &r) == REALMRUN_E_INVALID);
        /* side count out of range */
        CHECK(realmrun_seats_deserialize("version=1\nsides=99\n",
                                         (size_t)strlen("version=1\nsides=99\n"),
                                         &r) == REALMRUN_E_INVALID);
        /* a side index past the declared side count */
        CHECK(realmrun_seats_deserialize("version=1\nsides=2\ns5.type=human\n",
                                         (size_t)strlen("version=1\nsides=2\ns5.type=human\n"),
                                         &r) == REALMRUN_E_INVALID);
        /* wrong version */
        CHECK(realmrun_seats_deserialize("version=2\nsides=2\n",
                                         (size_t)strlen("version=2\nsides=2\n"),
                                         &r) == REALMRUN_E_INVALID);
        /* empty input */
        CHECK(realmrun_seats_deserialize("", 0, &r) == REALMRUN_E_INVALID);
    }

    /* === a too-small serialise buffer reports overrun, never overflows === */
    {
        realmrun_seats m;
        realmrun_seats_init(&m, 6);
        add_distinct_pads(&m, 6);
        realmrun_seats_prefill(&m, REALMRUN_AI_KNIGHT);
        char tiny[16];
        size_t len = 12345;
        CHECK(realmrun_seats_serialize(&m, tiny, sizeof(tiny), &len) == REALMRUN_E_OVERRUN);
        CHECK(len == 0);
    }

    /* === a 7th controller is tracked but never grows the human limit past 6 === */
    {
        realmrun_seats m;
        realmrun_seats_init(&m, 8);
        add_distinct_pads(&m, 6);
        add_pad(&m, 16, "GUID-G", "SNG", NULL);
        add_pad(&m, 17, "GUID-H", "SNH", NULL);       /* 8 pads tracked */
        CHECK(realmrun_seats_pad_count(&m) == 8);
        CHECK(realmrun_seats_human_limit(&m) == 6);    /* capped at SEATS_MAX */
        realmrun_seats_prefill(&m, REALMRUN_AI_KNIGHT);
        CHECK(count_human(&m) == 6);
    }

    /* === file round-trip through the stdio wrappers === */
    {
        realmrun_seats m;
        realmrun_seats_init(&m, 3);
        realmrun_seats_set_side_meta(&m, 0, "FileSide", 2, 0);
        add_distinct_pads(&m, 1);
        realmrun_seats_prefill(&m, REALMRUN_AI_LORD);

        const char *path = "test_seats_last_setup.tmp";
        CHECK(realmrun_seats_save_file(&m, path) == REALMRUN_OK);

        realmrun_seats r;
        CHECK(realmrun_seats_load_file(path, &r) == REALMRUN_OK);
        CHECK(r.side_count == 3);
        CHECK(strcmp(r.sides[0].name, "FileSide") == 0);
        CHECK(r.sides[0].type == REALMRUN_SIDE_HUMAN);
        remove(path);

        CHECK(realmrun_seats_load_file("no_such_file.tmp", &r) == REALMRUN_E_NOT_FOUND);
    }

    /* === hostile names / keys cannot corrupt or overflow the parser === */
    {
        realmrun_seats m;
        realmrun_seats_init(&m, 2);
        realmrun_seats_set_side_meta(&m, 0, "Evil\nsides=8", 1, 0);
        CHECK(strchr(m.sides[0].name, '\n') == NULL);
        char buf[REALMRUN_SEATS_SERIAL_CAP];
        size_t n = 0;
        CHECK(realmrun_seats_serialize(&m, buf, sizeof(buf), &n) == REALMRUN_OK);
        realmrun_seats r;
        CHECK(realmrun_seats_deserialize(buf, n, &r) == REALMRUN_OK);
        CHECK(r.side_count == 2);

        const char *big = "version=1\nsides=2\ns99999999999999999999.name=x\n";
        CHECK(realmrun_seats_deserialize(big, strlen(big), &r) == REALMRUN_OK);
        CHECK(r.side_count == 2);
    }

    /* === T-M4-06 slice 1: 2..8 human sides seat table in hotseat mode === */
    {
        for (int n = 2; n <= REALMRUN_HOTSEAT_SEATS_MAX; n++) {
            realmrun_seats m;
            realmrun_seats_init(&m, n);
            realmrun_seats_set_hotseat(&m, 1);
            CHECK(realmrun_seats_human_limit(&m) == n);

            for (int s = 0; s < n; s++) {
                char pname[16];
                snprintf(pname, sizeof(pname), "Player%d", s + 1);
                CHECK(realmrun_seats_assign_human(&m, s, pname, s + 10,
                                                  REALMRUN_INSTANCE_KMT) == REALMRUN_OK);
                CHECK(realmrun_seats_set_capital(&m, s, (uint16_t)(s * 3 + 1),
                                                 (uint16_t)(s * 2 + 4)) == REALMRUN_OK);
            }
            CHECK(realmrun_seats_human_count(&m) == n);
            CHECK(realmrun_seats_alive_human_count(&m) == n);
            CHECK(realmrun_seats_can_start(&m));

            realmrun_seat_entry table[REALMRUN_HOTSEAT_SEATS_MAX];
            int count = realmrun_seats_table(&m, table, REALMRUN_HOTSEAT_SEATS_MAX);
            CHECK(count == n);
            for (int i = 0; i < n; i++) {
                CHECK(table[i].seat == i + 1);
                CHECK(table[i].side == i);
                CHECK(table[i].colour == i + 10);
                CHECK(table[i].instance == REALMRUN_INSTANCE_KMT);
                CHECK(table[i].eliminated == 0);
                realmrun_seat_entry single;
                CHECK(realmrun_seats_get_seat(&m, i, &single) == REALMRUN_OK);
                CHECK(single.side == table[i].side);
                CHECK(strcmp(single.name, table[i].name) == 0);
            }
        }
    }

    /* === T-M4-06 slice 1: mixed human/AI activation order, banner every human
     *     turn incl. turn 1, camera = capital, sprites/stack palette hidden
     *     while banner up, confirm -> start-of-turn modals -> playing === */
    {
        realmrun_seats m;
        realmrun_seats_init(&m, 6);
        realmrun_seats_set_hotseat(&m, 1);
        /* Side 0: Human 1, Side 1: AI, Side 2: AI, Side 3: Human 2, Side 4: AI, Side 5: Human 3 */
        CHECK(realmrun_seats_assign_human(&m, 0, "Ada", 1, REALMRUN_INSTANCE_KMT) == REALMRUN_OK);
        CHECK(realmrun_seats_set_ai(&m, 1, REALMRUN_AI_KNIGHT) == REALMRUN_OK);
        CHECK(realmrun_seats_set_ai(&m, 2, REALMRUN_AI_LORD) == REALMRUN_OK);
        CHECK(realmrun_seats_assign_human(&m, 3, "Bela", 4, REALMRUN_INSTANCE_KMT) == REALMRUN_OK);
        CHECK(realmrun_seats_set_ai(&m, 4, REALMRUN_AI_WARLORD) == REALMRUN_OK);
        CHECK(realmrun_seats_assign_human(&m, 5, "Cyra", 6, REALMRUN_INSTANCE_KMT) == REALMRUN_OK);

        CHECK(realmrun_seats_set_capital(&m, 0, 12, 34) == REALMRUN_OK);
        CHECK(realmrun_seats_set_capital(&m, 3, 56, 78) == REALMRUN_OK);
        CHECK(realmrun_seats_set_capital(&m, 5, 90, 21) == REALMRUN_OK);

        /* Start game -> Turn 1, Side 0 (Human 1) activated with hand-over banner up */
        CHECK(realmrun_seats_start_game(&m) == REALMRUN_OK);
        CHECK(m.turn == 1);
        CHECK(realmrun_seats_active(&m) == 0);
        CHECK(realmrun_seats_banner_up(&m) == 1);
        CHECK(realmrun_seats_modals_up(&m) == 0);
        CHECK(realmrun_seats_sprites_hidden(&m) == 1);
        CHECK(realmrun_seats_stack_palette_hidden(&m) == 1);
        uint16_t cx = 0, cy = 0;
        realmrun_seats_camera_target(&m, &cx, &cy);
        CHECK(cx == 12 && cy == 34);

        /* Dismiss banner -> start-of-turn modals shown, tactical sprites & stack palette visible */
        CHECK(realmrun_seats_confirm(&m) == 1);
        CHECK(realmrun_seats_banner_up(&m) == 0);
        CHECK(realmrun_seats_modals_up(&m) == 1);
        CHECK(realmrun_seats_sprites_hidden(&m) == 0);
        CHECK(realmrun_seats_stack_palette_hidden(&m) == 0);

        /* Dismiss start-of-turn modals -> active play */
        CHECK(realmrun_seats_confirm(&m) == 1);
        CHECK(realmrun_seats_modals_up(&m) == 0);
        CHECK(m.phase == REALMRUN_HOTSEAT_PHASE_PLAYING);

        /* Advance turn: AI sides 1 and 2 auto-advance, lands on Human 2 (side 3) with banner up */
        CHECK(realmrun_seats_advance_turn(&m) == REALMRUN_OK);
        CHECK(m.turn == 1);
        CHECK(m.ai_turns_advanced == 2);
        CHECK(realmrun_seats_active(&m) == 3);
        CHECK(realmrun_seats_banner_up(&m) == 1);
        CHECK(realmrun_seats_sprites_hidden(&m) == 1);
        CHECK(realmrun_seats_stack_palette_hidden(&m) == 1);
        realmrun_seats_camera_target(&m, &cx, &cy);
        CHECK(cx == 56 && cy == 78);

        /* Dismiss banner via input event + dismiss modals */
        realmrun_input_event kmt = { REALMRUN_DEV_KMT, REALMRUN_INSTANCE_KMT, 1 };
        CHECK(realmrun_seats_confirm_banner_event(&m, &kmt) == 1);
        CHECK(realmrun_seats_banner_up(&m) == 0);
        CHECK(realmrun_seats_modals_up(&m) == 1);
        CHECK(realmrun_seats_dismiss_modals(&m) == 1);
        CHECK(m.phase == REALMRUN_HOTSEAT_PHASE_PLAYING);

        /* Advance turn: AI side 4 auto-advances, lands on Human 3 (side 5) with banner up */
        CHECK(realmrun_seats_advance_turn(&m) == REALMRUN_OK);
        CHECK(m.turn == 1);
        CHECK(m.ai_turns_advanced == 3);
        CHECK(realmrun_seats_active(&m) == 5);
        CHECK(realmrun_seats_banner_up(&m) == 1);
        realmrun_seats_camera_target(&m, &cx, &cy);
        CHECK(cx == 90 && cy == 21);
        CHECK(realmrun_seats_confirm_banner(&m) == 1);
        CHECK(realmrun_seats_dismiss_modals(&m) == 1);

        /* Advance turn wraps around to Turn 2, Side 0 (Human 1) with banner up again */
        CHECK(realmrun_seats_advance_turn(&m) == REALMRUN_OK);
        CHECK(m.turn == 2);
        CHECK(realmrun_seats_active(&m) == 0);
        CHECK(realmrun_seats_banner_up(&m) == 1);
        realmrun_seats_camera_target(&m, &cx, &cy);
        CHECK(cx == 12 && cy == 34);
    }

    /* === T-M4-06 slice 1: resign of human side & last-human-eliminated -> defeat === */
    {
        realmrun_seats m;
        realmrun_seats_init(&m, 4);
        realmrun_seats_set_hotseat(&m, 1);
        CHECK(realmrun_seats_assign_human(&m, 0, "P1", 1, REALMRUN_INSTANCE_KMT) == REALMRUN_OK);
        CHECK(realmrun_seats_set_ai(&m, 1, REALMRUN_AI_KNIGHT) == REALMRUN_OK);
        CHECK(realmrun_seats_assign_human(&m, 2, "P2", 2, REALMRUN_INSTANCE_KMT) == REALMRUN_OK);
        CHECK(realmrun_seats_set_ai(&m, 3, REALMRUN_AI_KNIGHT) == REALMRUN_OK);

        CHECK(realmrun_seats_start_game(&m) == REALMRUN_OK);
        CHECK(realmrun_seats_alive_human_count(&m) == 2);
        CHECK(!realmrun_seats_is_defeated(&m));

        /* Active human (side 0) resigns -> side 0 eliminated, AI side 1 skipped,
         * side 2 activated with banner up */
        CHECK(realmrun_seats_resign(&m, 0) == REALMRUN_OK);
        CHECK(m.sides[0].eliminated == 1);
        CHECK(realmrun_seats_alive_human_count(&m) == 1);
        CHECK(!realmrun_seats_is_defeated(&m));
        CHECK(realmrun_seats_active(&m) == 2);
        CHECK(realmrun_seats_banner_up(&m) == 1);

        /* Resigning an already-eliminated or AI side is rejected */
        CHECK(realmrun_seats_resign(&m, 0) == REALMRUN_E_INVALID);
        CHECK(realmrun_seats_resign(&m, 1) == REALMRUN_E_INVALID);

        /* Last remaining human (side 2) resigns -> defeat state */
        CHECK(realmrun_seats_resign(&m, 2) == REALMRUN_OK);
        CHECK(realmrun_seats_alive_human_count(&m) == 0);
        CHECK(realmrun_seats_is_defeated(&m) == 1);
        CHECK(m.phase == REALMRUN_HOTSEAT_PHASE_DEFEAT);
        CHECK(realmrun_seats_active(&m) == -1);
        CHECK(realmrun_seats_banner_up(&m) == 0);
        CHECK(realmrun_seats_advance_turn(&m) == REALMRUN_E_INVALID);
    }

    /* === T-M4-06 slice 1: disconnect of active seat controller -> pause+prompt
     *     until any controller claims it === */
    {
        realmrun_seats m;
        realmrun_seats_init(&m, 2);
        realmrun_seats_set_hotseat(&m, 1);
        add_pad(&m, 10, "GUID-1", "SN1", NULL);
        add_pad(&m, 11, "GUID-2", "SN2", NULL);
        add_pad(&m, 12, "GUID-SPARE", "SN3", NULL);
        CHECK(realmrun_seats_assign_human(&m, 0, "P1", 1, 10) == REALMRUN_OK);
        CHECK(realmrun_seats_assign_human(&m, 1, "P2", 2, 11) == REALMRUN_OK);

        CHECK(realmrun_seats_start_game(&m) == REALMRUN_OK);
        CHECK(realmrun_seats_banner_up(&m) == 1);

        /* Disconnect active seat's controller (10) -> pause+prompt state */
        realmrun_seats_pad_removed(&m, 10);
        CHECK(realmrun_seats_is_paused(&m) == 1);
        CHECK(realmrun_seats_pause_prompt_up(&m) == 1);

        /* While paused, banner confirm and turn advance are blocked */
        CHECK(realmrun_seats_confirm_banner(&m) == 0);
        CHECK(realmrun_seats_advance_turn(&m) == REALMRUN_E_INVALID);

        /* Another connected controller (even P2's pad 11 or spare pad 12) can
         * claim the paused active seat to resume play */
        CHECK(realmrun_seats_claim_active(&m, 12) == REALMRUN_OK);
        CHECK(realmrun_seats_is_paused(&m) == 0);
        CHECK(realmrun_seats_pause_prompt_up(&m) == 0);
        CHECK(m.sides[0].instance == 12);
        CHECK(realmrun_seats_confirm_banner(&m) == 1);
        CHECK(realmrun_seats_dismiss_modals(&m) == 1);
    }

    /* === T-M4-06 slice 1: binary RRST save/load roundtrip stores seat->side
     *     mapping and never stores device IDs === */
    {
        realmrun_seats m;
        realmrun_seats_init(&m, 4);
        realmrun_seats_set_hotseat(&m, 1);
        add_pad(&m, 10, "SECRET-GUID-A", "SECRET-SN-A", NULL);
        add_pad(&m, 11, "SECRET-GUID-B", "SECRET-SN-B", NULL);
        realmrun_seats_set_side_meta(&m, 0, "Dawn", 1, 0);
        realmrun_seats_set_side_meta(&m, 1, "Dusk", 2, 0);
        realmrun_seats_set_side_meta(&m, 2, "Frost", 3, 1);
        realmrun_seats_set_side_meta(&m, 3, "Flame", 4, 1);
        CHECK(realmrun_seats_assign_human(&m, 0, "Alice", 1, 10) == REALMRUN_OK);
        CHECK(realmrun_seats_set_ai(&m, 1, REALMRUN_AI_LORD) == REALMRUN_OK);
        CHECK(realmrun_seats_assign_human(&m, 2, "Bob", 3, 11) == REALMRUN_OK);
        CHECK(realmrun_seats_set_unused(&m, 3) == REALMRUN_OK);
        CHECK(realmrun_seats_set_capital(&m, 0, 10, 20) == REALMRUN_OK);
        CHECK(realmrun_seats_set_capital(&m, 2, 30, 40) == REALMRUN_OK);
        CHECK(realmrun_seats_start_game(&m) == REALMRUN_OK);
        CHECK(realmrun_seats_confirm_banner(&m) == 1);
        CHECK(realmrun_seats_dismiss_modals(&m) == 1);

        size_t sz = realmrun_seats_save_size(&m);
        CHECK(sz > 0);
        uint8_t buf[2048];
        size_t written = realmrun_seats_save(&m, buf, sizeof(buf));
        CHECK(written == sz);

        /* Verify neither GUID strings nor serials appear in the saved binary */
        for (size_t i = 0; i + 6 <= written; i++) {
            CHECK(memcmp(buf + i, "SECRET", 6) != 0);
        }

        realmrun_seats loaded;
        CHECK(realmrun_seats_load(buf, written, &loaded) == REALMRUN_OK);
        CHECK(loaded.side_count == 4);
        CHECK(loaded.hotseat_mode == 1);
        CHECK(loaded.active == 0);
        CHECK(loaded.turn == 1);
        CHECK(loaded.phase == REALMRUN_HOTSEAT_PHASE_PLAYING);
        CHECK(loaded.sides[0].type == REALMRUN_SIDE_HUMAN);
        CHECK(loaded.sides[0].player == 1);
        CHECK(strcmp(loaded.sides[0].player_name, "Alice") == 0);
        CHECK(loaded.sides[1].type == REALMRUN_SIDE_AI);
        CHECK(loaded.sides[1].ai_level == REALMRUN_AI_LORD);
        CHECK(loaded.sides[2].type == REALMRUN_SIDE_HUMAN);
        CHECK(loaded.sides[2].player == 2);
        CHECK(strcmp(loaded.sides[2].player_name, "Bob") == 0);
        CHECK(loaded.sides[3].type == REALMRUN_SIDE_UNUSED);

        /* Device IDs were NOT stored: loaded seats have empty GUID/serial and KMT binding */
        CHECK(realmrun_seats_pad_count(&loaded) == 0);
        CHECK(loaded.sides[0].guid[0] == '\0' && loaded.sides[0].serial[0] == '\0');
        CHECK(loaded.sides[0].dev_kind == REALMRUN_DEV_KMT);
        CHECK(loaded.sides[0].instance == REALMRUN_INSTANCE_KMT);
        CHECK(loaded.sides[0].state == REALMRUN_SEAT_READY);

        uint16_t cx = 0, cy = 0;
        CHECK(realmrun_seats_get_capital(&loaded, 0, &cx, &cy) == REALMRUN_OK && cx == 10 && cy == 20);
        CHECK(realmrun_seats_get_capital(&loaded, 2, &cx, &cy) == REALMRUN_OK && cx == 30 && cy == 40);

        /* Corrupt / truncated / unsupported version rejections */
        CHECK(realmrun_seats_load(buf, written - 1, &loaded) == REALMRUN_E_TRUNCATED);
        CHECK(realmrun_seats_load(buf, 4, &loaded) == REALMRUN_E_TRUNCATED);
        uint8_t bad[2048];
        memcpy(bad, buf, written);
        bad[0] = 'X';
        CHECK(realmrun_seats_load(bad, written, &loaded) == REALMRUN_E_INVALID);
        /* < 16-byte blobs: magic & version checked before full header size */
        CHECK(realmrun_seats_load(bad, 4, &loaded) == REALMRUN_E_INVALID);
        CHECK(realmrun_seats_load(bad, 8, &loaded) == REALMRUN_E_INVALID);
        memcpy(bad, buf, written);
        bad[4] = 0;
        CHECK(realmrun_seats_load(bad, 5, &loaded) == REALMRUN_E_INVALID);
        bad[4] = 99;
        CHECK(realmrun_seats_load(bad, 5, &loaded) == REALMRUN_E_UNSUPPORTED);
        CHECK(realmrun_seats_load(bad, written, &loaded) == REALMRUN_E_UNSUPPORTED);

        /* State-invariant rejections in realmrun_seats_load */
        /* 1) Eliminated active side rejected */
        memcpy(bad, buf, written);
        bad[20 + 3] = 1; /* side 0 (active) marked eliminated */
        CHECK(realmrun_seats_load(bad, written, &loaded) == REALMRUN_E_INVALID);

        /* 2) phase in BANNER/MODALS/PLAYING with active == -1 rejected */
        memcpy(bad, buf, written);
        bad[8] = (uint8_t)(int8_t)-1;
        bad[9] = (uint8_t)REALMRUN_HOTSEAT_PHASE_BANNER;
        CHECK(realmrun_seats_load(bad, written, &loaded) == REALMRUN_E_INVALID);
        bad[9] = (uint8_t)REALMRUN_HOTSEAT_PHASE_MODALS;
        CHECK(realmrun_seats_load(bad, written, &loaded) == REALMRUN_E_INVALID);
        bad[9] = (uint8_t)REALMRUN_HOTSEAT_PHASE_PLAYING;
        CHECK(realmrun_seats_load(bad, written, &loaded) == REALMRUN_E_INVALID);

        /* 3) phase in NONE/AI/DEFEAT with active >= 0 rejected, and DEFEAT with live humans rejected */
        memcpy(bad, buf, written);
        bad[8] = 0;
        bad[9] = (uint8_t)REALMRUN_HOTSEAT_PHASE_NONE;
        CHECK(realmrun_seats_load(bad, written, &loaded) == REALMRUN_E_INVALID);
        bad[9] = (uint8_t)REALMRUN_HOTSEAT_PHASE_AI;
        CHECK(realmrun_seats_load(bad, written, &loaded) == REALMRUN_E_INVALID);
        bad[9] = (uint8_t)REALMRUN_HOTSEAT_PHASE_DEFEAT;
        CHECK(realmrun_seats_load(bad, written, &loaded) == REALMRUN_E_INVALID);
        bad[8] = (uint8_t)(int8_t)-1;
        bad[9] = (uint8_t)REALMRUN_HOTSEAT_PHASE_DEFEAT; /* live humans still exist */
        CHECK(realmrun_seats_load(bad, written, &loaded) == REALMRUN_E_INVALID);

        /* 4) Non-canonical string bytes (control char or non-zero trailing byte after NUL) rejected */
        memcpy(bad, buf, written);
        bad[20 + 16] = '\n';
        CHECK(realmrun_seats_load(bad, written, &loaded) == REALMRUN_E_INVALID);
        memcpy(bad, buf, written);
        bad[20 + 16 + 10] = 'Z'; /* trailing byte after NUL */
        CHECK(realmrun_seats_load(bad, written, &loaded) == REALMRUN_E_INVALID);

        /* 5) Turn out of u16 range rejected by save_size/save */
        realmrun_seats bad_turn = m;
        bad_turn.turn = 70000;
        CHECK(realmrun_seats_save_size(&bad_turn) == 0);
        CHECK(realmrun_seats_save(&bad_turn, bad, sizeof(bad)) == 0);
    }

    /* === T-M4-06 fix1: 8 human sides toggling human -> AI -> human reuses
     *     player slots 1..8 and round-trips through RRST; hotseat_mode=0 with
     *     >6 humans is rejected === */
    {
        realmrun_seats m;
        realmrun_seats_init(&m, 8);
        realmrun_seats_set_hotseat(&m, 1);
        for (int i = 0; i < 8; i++)
            CHECK(realmrun_seats_assign_human(&m, i, "P", i, REALMRUN_INSTANCE_KMT) == REALMRUN_OK);
        CHECK(realmrun_seats_set_ai(&m, 0, REALMRUN_AI_KNIGHT) == REALMRUN_OK);
        CHECK(realmrun_seats_assign_human(&m, 0, "P1Again", 0, REALMRUN_INSTANCE_KMT) == REALMRUN_OK);
        CHECK(m.sides[0].player >= 1 && m.sides[0].player <= REALMRUN_SIDES_MAX);

        uint8_t buf[2048];
        size_t n = realmrun_seats_save(&m, buf, sizeof(buf));
        CHECK(n > 0);
        realmrun_seats loaded;
        CHECK(realmrun_seats_load(buf, n, &loaded) == REALMRUN_OK);
        CHECK(loaded.sides[0].player == m.sides[0].player);

        /* Flipping hotseat_mode=0 in header when 8 humans exist is rejected */
        buf[7] = 0;
        CHECK(realmrun_seats_load(buf, n, &loaded) == REALMRUN_E_INVALID);

        /* deserialize rejects duplicate or out-of-range player numbers */
        const char *dup_p = "version=1\nsides=2\ns0.type=human\ns0.player=1\ns1.type=human\ns1.player=1\n";
        CHECK(realmrun_seats_deserialize(dup_p, strlen(dup_p), &loaded) == REALMRUN_E_INVALID);
        const char *oob_p = "version=1\nsides=2\ns0.type=human\ns0.player=10\ns1.type=human\ns1.player=2\n";
        CHECK(realmrun_seats_deserialize(oob_p, strlen(oob_p), &loaded) == REALMRUN_E_INVALID);
    }

    /* === T-M4-06 fix1: shared controller unplug in hotseat_mode pauses active
     *     seat even when not lowest-indexed, and foreign bound pad can claim
     *     paused active seat === */
    {
        realmrun_seats m;
        realmrun_seats_init(&m, 3);
        realmrun_seats_set_hotseat(&m, 1);
        add_pad(&m, 10, "SHARED-GUID", "SHARED-SN", NULL);
        add_pad(&m, 11, "OTHER-GUID", "OTHER-SN", NULL);
        /* Both side 0 and side 1 share controller 10; side 2 uses controller 11 */
        CHECK(realmrun_seats_assign_human(&m, 0, "P1", 1, 10) == REALMRUN_OK);
        CHECK(realmrun_seats_assign_human(&m, 1, "P2", 2, 10) == REALMRUN_OK);
        CHECK(realmrun_seats_assign_human(&m, 2, "P3", 3, 11) == REALMRUN_OK);

        CHECK(realmrun_seats_begin_turn(&m, 1) == REALMRUN_OK);
        CHECK(realmrun_seats_active(&m) == 1);

        /* Unplug shared controller 10 while side 1 is active */
        realmrun_seats_pad_removed(&m, 10);
        CHECK(m.sides[0].instance == REALMRUN_INSTANCE_NONE);
        CHECK(m.sides[0].state == REALMRUN_SEAT_FLAGGED);
        CHECK(m.sides[1].instance == REALMRUN_INSTANCE_NONE);
        CHECK(m.sides[1].state == REALMRUN_SEAT_PAUSED);
        CHECK(realmrun_seats_is_paused(&m) == 1);

        /* While side 1 is paused, pressing a button on side 2's bound pad (11)
         * routes as REALMRUN_ROUTE_CLAIM so it can claim the paused seat */
        int routed_side = -99;
        realmrun_input_event ev = { REALMRUN_DEV_CONTROLLER, 11, 1 };
        CHECK(realmrun_seats_route(&m, &ev, &routed_side) == REALMRUN_ROUTE_CLAIM);

        /* Replugging shared controller (with serial) rebinds paused active side 1
         * first and also rebinds side 0 sharing the same GUID+serial (Finding 5) */
        int rebound = -99;
        add_pad(&m, 12, "SHARED-GUID", "SHARED-SN", &rebound);
        CHECK(rebound == 1);
        CHECK(m.sides[1].instance == 12);
        CHECK(m.sides[1].state == REALMRUN_SEAT_READY);
        CHECK(m.sides[0].instance == 12);
        CHECK(m.sides[0].state == REALMRUN_SEAT_READY);
        CHECK(realmrun_seats_is_paused(&m) == 0);

        /* Shared controller with empty serial in hotseat_mode also rebinds both
         * seats and unpauses active seat on replug (Finding 5) */
        realmrun_seats m_nosn;
        realmrun_seats_init(&m_nosn, 3);
        realmrun_seats_set_hotseat(&m_nosn, 1);
        add_pad(&m_nosn, 20, "NOSN-GUID", "", NULL);
        CHECK(realmrun_seats_assign_human(&m_nosn, 0, "P1", 1, 20) == REALMRUN_OK);
        CHECK(realmrun_seats_assign_human(&m_nosn, 1, "P2", 2, 20) == REALMRUN_OK);
        CHECK(realmrun_seats_begin_turn(&m_nosn, 1) == REALMRUN_OK);
        realmrun_seats_pad_removed(&m_nosn, 20);
        CHECK(realmrun_seats_is_paused(&m_nosn) == 1);
        rebound = -99;
        add_pad(&m_nosn, 21, "NOSN-GUID", "", &rebound);
        CHECK(rebound == 1);
        CHECK(m_nosn.sides[0].instance == 21);
        CHECK(m_nosn.sides[0].state == REALMRUN_SEAT_READY);
        CHECK(m_nosn.sides[1].instance == 21);
        CHECK(m_nosn.sides[1].state == REALMRUN_SEAT_READY);
        CHECK(realmrun_seats_is_paused(&m_nosn) == 0);

        /* Eliminated controller seats are skipped on replug and cannot steal
         * rebinds or block claims (Finding 6) */
        CHECK(realmrun_seats_eliminate(&m, 0) == REALMRUN_OK);
        realmrun_seats_pad_removed(&m, 12);
        CHECK(realmrun_seats_is_paused(&m) == 1);
        rebound = -99;
        add_pad(&m, 13, "SHARED-GUID", "SHARED-SN", &rebound);
        CHECK(rebound == 1);
        CHECK(m.sides[0].instance == REALMRUN_INSTANCE_NONE);
        CHECK(m.sides[1].instance == 13);
        CHECK(realmrun_seats_is_paused(&m) == 0);
        CHECK(realmrun_seats_bind(&m, 0, REALMRUN_DEV_CONTROLLER, 13, "G", "S") == REALMRUN_E_INVALID);
        CHECK(realmrun_seats_claim_side(&m, 13, 0) == REALMRUN_E_INVALID);

        /* Mutation APIs preserve RRST save->load validity (Finding 8) */
        {
            uint8_t sbuf[2048];
            realmrun_seats mut, out;
            realmrun_seats_init(&mut, 4);
            CHECK(realmrun_seats_set_human(&mut, 1) == REALMRUN_OK);
            CHECK(realmrun_seats_activate(&mut, 1) == REALMRUN_OK);
            CHECK(mut.phase == REALMRUN_HOTSEAT_PHASE_PLAYING);
            size_t sn = realmrun_seats_save(&mut, sbuf, sizeof(sbuf));
            CHECK(sn > 0 && realmrun_seats_load(sbuf, sn, &out) == REALMRUN_OK);

            CHECK(realmrun_seats_set_ai(&mut, 1, REALMRUN_AI_KNIGHT) == REALMRUN_OK);
            CHECK(mut.active == -1 && mut.phase == REALMRUN_HOTSEAT_PHASE_NONE);
            sn = realmrun_seats_save(&mut, sbuf, sizeof(sbuf));
            CHECK(sn > 0 && realmrun_seats_load(sbuf, sn, &out) == REALMRUN_OK);

            CHECK(realmrun_seats_assign_human(&mut, 1, "P1", 1, REALMRUN_INSTANCE_KMT) == REALMRUN_OK);
            CHECK(realmrun_seats_assign_human(&mut, 2, "P2", 2, REALMRUN_INSTANCE_KMT) == REALMRUN_OK);
            CHECK(realmrun_seats_begin_turn(&mut, 1) == REALMRUN_OK);
            mut.sides[1].allow_unused = 1;
            CHECK(realmrun_seats_set_unused(&mut, 1) == REALMRUN_OK);
            CHECK(mut.active == -1 && mut.phase == REALMRUN_HOTSEAT_PHASE_NONE && mut.banner_up == 0);
            sn = realmrun_seats_save(&mut, sbuf, sizeof(sbuf));
            CHECK(sn > 0 && realmrun_seats_load(sbuf, sn, &out) == REALMRUN_OK);

            CHECK(realmrun_seats_eliminate(&mut, 2) == REALMRUN_OK);
            CHECK(realmrun_seats_activate(&mut, 2) == REALMRUN_E_INVALID);

            /* set_hotseat(0) is refused when >6 humans exist */
            realmrun_seats m8;
            realmrun_seats_init(&m8, 8);
            for (int i = 0; i < 8; i++)
                CHECK(realmrun_seats_assign_human(&m8, i, "H", i, REALMRUN_INSTANCE_KMT) == REALMRUN_OK);
            realmrun_seats_set_hotseat(&m8, 0);
            CHECK(m8.hotseat_mode == 1);
            sn = realmrun_seats_save(&m8, sbuf, sizeof(sbuf));
            CHECK(sn > 0 && realmrun_seats_load(sbuf, sn, &out) == REALMRUN_OK);
        }

        /* assign_human is atomic on REALMRUN_E_OVERRUN when pads[] is full */
        realmrun_seats full;
        realmrun_seats_init(&full, 4);
        for (int i = 0; i < REALMRUN_PADS_MAX; i++)
            add_pad(&full, 100 + i, "G", "S", NULL);
        realmrun_seats snapshot = full;
        CHECK(realmrun_seats_assign_human(&full, 2, "Overflow", 5, 999) == REALMRUN_E_OVERRUN);
        CHECK(memcmp(&full, &snapshot, sizeof(full)) == 0);
    }

    /* === Round 3 fixes: claim skips UNUSED/neutral/eliminated (fix4),
     *     DEFEAT requires >=1 human ever (fix5), and advance_turn in PHASE_AI
     *     advances from current AI side without restarting (fix6) === */
    {
        /* fix4: realmrun_seats_claim only claims live AI sides, never UNUSED (incl. neutral 0) or eliminated */
        realmrun_seats mc;
        realmrun_seats_init(&mc, 5);
        mc.sides[0].allow_unused = 1;
        CHECK(realmrun_seats_set_unused(&mc, 0) == REALMRUN_OK); /* neutral slot 0 */
        CHECK(realmrun_seats_assign_human(&mc, 1, "H1", 1, REALMRUN_INSTANCE_KMT) == REALMRUN_OK);
        mc.sides[2].allow_unused = 1;
        CHECK(realmrun_seats_set_unused(&mc, 2) == REALMRUN_OK); /* inactive slot 2 */
        CHECK(realmrun_seats_eliminate(&mc, 3) == REALMRUN_OK);  /* eliminated AI slot 3 */
        /* Only slot 4 is a live AI side */
        add_pad(&mc, 50, "CLAIM-GUID-1", "CLAIM-SN-1", NULL);
        add_pad(&mc, 51, "CLAIM-GUID-2", "CLAIM-SN-2", NULL);
        int claimed_side = -99;
        CHECK(realmrun_seats_claim(&mc, 50, &claimed_side) == REALMRUN_OK);
        CHECK(claimed_side == 4);
        CHECK(mc.sides[0].type == REALMRUN_SIDE_UNUSED);
        CHECK(mc.sides[2].type == REALMRUN_SIDE_UNUSED);
        CHECK(mc.sides[4].type == REALMRUN_SIDE_HUMAN && mc.sides[4].instance == 50);
        /* No more live AI sides remain -> second claim is rejected */
        CHECK(realmrun_seats_claim(&mc, 51, &claimed_side) == REALMRUN_E_INVALID);
        CHECK(claimed_side == -1);

        /* fix5: DEFEAT requires >= 1 human ever (all-AI cannot enter or load DEFEAT) */
        realmrun_seats mai;
        realmrun_seats_init(&mai, 4);
        mai.sides[0].allow_unused = 1;
        CHECK(realmrun_seats_set_unused(&mai, 0) == REALMRUN_OK);
        CHECK(realmrun_seats_eliminate(&mai, 1) == REALMRUN_OK);
        CHECK(mai.defeat == 0 && mai.phase != REALMRUN_HOTSEAT_PHASE_DEFEAT);
        CHECK(realmrun_seats_advance_turn(&mai) == REALMRUN_E_INVALID);
        uint8_t ai_buf[2048];
        size_t ai_n = realmrun_seats_save(&mai, ai_buf, sizeof(ai_buf));
        CHECK(ai_n > 0);
        ai_buf[8] = (uint8_t)(int8_t)-1;
        ai_buf[9] = (uint8_t)REALMRUN_HOTSEAT_PHASE_DEFEAT;
        realmrun_seats ai_out;
        CHECK(realmrun_seats_load(ai_buf, ai_n, &ai_out) == REALMRUN_E_INVALID);

        /* fix6: realmrun_seats_advance_turn during PHASE_AI advances from the
         * current AI side instead of restarting at Turn 1 */
        realmrun_seats ma;
        realmrun_seats_init(&ma, 5);
        ma.sides[0].allow_unused = 1;
        CHECK(realmrun_seats_set_unused(&ma, 0) == REALMRUN_OK);
        CHECK(realmrun_seats_assign_human(&ma, 1, "H1", 1, REALMRUN_INSTANCE_KMT) == REALMRUN_OK);
        CHECK(realmrun_seats_set_ai(&ma, 2, REALMRUN_AI_KNIGHT) == REALMRUN_OK);
        CHECK(realmrun_seats_assign_human(&ma, 3, "H3", 3, REALMRUN_INSTANCE_KMT) == REALMRUN_OK);
        CHECK(realmrun_seats_set_ai(&ma, 4, REALMRUN_AI_LORD) == REALMRUN_OK);
        ma.turn = 3;
        ma.ai_turns_advanced = 4;
        CHECK(realmrun_seats_begin_turn(&ma, 2) == REALMRUN_OK);
        CHECK(ma.phase == REALMRUN_HOTSEAT_PHASE_AI && ma.active == -1);
        CHECK(realmrun_seats_advance_turn(&ma) == REALMRUN_OK);
        CHECK(ma.active == 3);
        CHECK(ma.phase == REALMRUN_HOTSEAT_PHASE_BANNER);
        CHECK(ma.turn == 3);              /* NOT reset to 1 */
        CHECK(ma.ai_turns_advanced == 5); /* incremented from 4, NOT reset to 0 */

        /* Advancing from AI side 4 at end of round 3 wraps to human side 1 at turn 4 */
        CHECK(realmrun_seats_begin_turn(&ma, 4) == REALMRUN_OK);
        CHECK(ma.phase == REALMRUN_HOTSEAT_PHASE_AI && ma.active == -1);
        CHECK(realmrun_seats_advance_turn(&ma) == REALMRUN_OK);
        CHECK(ma.active == 1);
        CHECK(ma.phase == REALMRUN_HOTSEAT_PHASE_BANNER);
        CHECK(ma.turn == 4);
        CHECK(ma.ai_turns_advanced == 6);
    }

    /* === Round 4 fixes: eliminated AI side round-trip (Finding 1),
     *     PHASE_AI / DEFEAT mutation guards (Finding 4), and ai_side
     *     persistence + PHASE_AI validation (Finding 5) === */
    {
        /* Finding 1: eliminated AI side survives RRST save->load->save byte-identically,
         * while UNUSED with eliminated=1 is rejected */
        realmrun_seats m1, m1_load;
        realmrun_seats_init(&m1, 4);
        m1.sides[0].allow_unused = 1;
        CHECK(realmrun_seats_set_unused(&m1, 0) == REALMRUN_OK);
        CHECK(realmrun_seats_assign_human(&m1, 1, "H1", 1, REALMRUN_INSTANCE_KMT) == REALMRUN_OK);
        CHECK(realmrun_seats_set_ai(&m1, 2, REALMRUN_AI_LORD) == REALMRUN_OK);
        CHECK(realmrun_seats_set_ai(&m1, 3, REALMRUN_AI_WARLORD) == REALMRUN_OK);
        CHECK(realmrun_seats_begin_turn(&m1, 1) == REALMRUN_OK);
        CHECK(realmrun_seats_eliminate(&m1, 2) == REALMRUN_OK);
        CHECK(m1.sides[2].type == REALMRUN_SIDE_AI && m1.sides[2].eliminated == 1);

        uint8_t b1[2048], b2[2048];
        size_t n1 = realmrun_seats_save(&m1, b1, sizeof(b1));
        CHECK(n1 > 0);
        CHECK(realmrun_seats_load(b1, n1, &m1_load) == REALMRUN_OK);
        CHECK(m1_load.sides[2].type == REALMRUN_SIDE_AI && m1_load.sides[2].eliminated == 1);
        size_t n2 = realmrun_seats_save(&m1_load, b2, sizeof(b2));
        CHECK(n1 == n2 && memcmp(b1, b2, n1) == 0);

        /* UNUSED side with eliminated == 1 is rejected */
        uint8_t bad_u[2048];
        memcpy(bad_u, b1, n1);
        bad_u[20 + 3] = 1; /* side 0 is UNUSED; set eliminated=1 */
        CHECK(realmrun_seats_load(bad_u, n1, &m1_load) == REALMRUN_E_INVALID);

        /* Finding 5: PHASE_AI on non-lowest live AI side (side 3 while side 1 is also live AI)
         * round-trips ai_side byte-identically, and PHASE_AI without a live AI side is rejected */
        realmrun_seats m5, m5_load;
        realmrun_seats_init(&m5, 4);
        m5.sides[0].allow_unused = 1;
        CHECK(realmrun_seats_set_unused(&m5, 0) == REALMRUN_OK);
        CHECK(realmrun_seats_set_ai(&m5, 1, REALMRUN_AI_KNIGHT) == REALMRUN_OK);
        CHECK(realmrun_seats_assign_human(&m5, 2, "H2", 2, REALMRUN_INSTANCE_KMT) == REALMRUN_OK);
        CHECK(realmrun_seats_set_ai(&m5, 3, REALMRUN_AI_WARLORD) == REALMRUN_OK);
        m5.turn = 2;
        CHECK(realmrun_seats_begin_turn(&m5, 3) == REALMRUN_OK);
        CHECK(m5.phase == REALMRUN_HOTSEAT_PHASE_AI && m5.ai_side == 3);

        n1 = realmrun_seats_save(&m5, b1, sizeof(b1));
        CHECK(n1 > 0);
        CHECK(realmrun_seats_load(b1, n1, &m5_load) == REALMRUN_OK);
        CHECK(m5_load.phase == REALMRUN_HOTSEAT_PHASE_AI && m5_load.ai_side == 3);
        n2 = realmrun_seats_save(&m5_load, b2, sizeof(b2));
        CHECK(n1 == n2 && memcmp(b1, b2, n1) == 0);
        /* Advancing from loaded side 3 wraps round 2 -> 3, steps AI side 1, and lands on H2 */
        CHECK(realmrun_seats_advance_turn(&m5_load) == REALMRUN_OK);
        CHECK(m5_load.turn == 3 && m5_load.active == 2 && m5_load.ai_turns_advanced == 2);

        /* Corrupt ai_side in PHASE_AI (e.g. -1, human side 2, or eliminated AI) is rejected */
        memcpy(bad_u, b1, n1);
        bad_u[16] = (uint8_t)(int8_t)-1;
        CHECK(realmrun_seats_load(bad_u, n1, &m5_load) == REALMRUN_E_INVALID);
        bad_u[16] = 2; /* human side */
        CHECK(realmrun_seats_load(bad_u, n1, &m5_load) == REALMRUN_E_INVALID);

        /* Finding 4: during PHASE_AI, mutating the acting AI side (side 3) to human/unused
         * is rejected, and claim skips the acting AI side */
        m5.sides[3].allow_unused = 1;
        CHECK(realmrun_seats_set_human(&m5, 3) == REALMRUN_E_INVALID);
        CHECK(realmrun_seats_assign_human(&m5, 3, "Bad", 3, REALMRUN_INSTANCE_KMT) == REALMRUN_E_INVALID);
        CHECK(realmrun_seats_set_unused(&m5, 3) == REALMRUN_E_INVALID);
        add_pad(&m5, 70, "AI-CLAIM-1", "SN-1", NULL);
        add_pad(&m5, 71, "AI-CLAIM-2", "SN-2", NULL);
        int cside = -1;
        CHECK(realmrun_seats_claim(&m5, 70, &cside) == REALMRUN_OK);
        CHECK(cside == 1); /* non-acting AI side 1 claimed */
        CHECK(m5.ai_side == 3 && m5.phase == REALMRUN_HOTSEAT_PHASE_AI);
        /* Only acting AI side 3 remains AI -> second claim is rejected */
        CHECK(realmrun_seats_claim(&m5, 71, &cside) == REALMRUN_E_INVALID);
        CHECK(m5.sides[3].type == REALMRUN_SIDE_AI && m5.ai_side == 3);

        /* Finding 4: during DEFEAT, seat mutations (claim, set_human, assign_human,
         * set_ai, set_unused, activate>=0) are rejected and DEFEAT save->load->save is byte-identical */
        realmrun_seats md, md_load;
        realmrun_seats_init(&md, 3);
        md.sides[0].allow_unused = 1;
        md.sides[1].allow_unused = 1;
        CHECK(realmrun_seats_set_unused(&md, 0) == REALMRUN_OK);
        CHECK(realmrun_seats_assign_human(&md, 1, "LastH", 1, REALMRUN_INSTANCE_KMT) == REALMRUN_OK);
        CHECK(realmrun_seats_set_ai(&md, 2, REALMRUN_AI_KNIGHT) == REALMRUN_OK);
        CHECK(realmrun_seats_begin_turn(&md, 1) == REALMRUN_OK);
        CHECK(realmrun_seats_resign(&md, 1) == REALMRUN_OK);
        CHECK(md.phase == REALMRUN_HOTSEAT_PHASE_DEFEAT && md.defeat == 1);
        add_pad(&md, 72, "DEF-PAD", "DEF-SN", NULL);
        CHECK(realmrun_seats_claim(&md, 72, &cside) == REALMRUN_E_INVALID);
        CHECK(realmrun_seats_set_human(&md, 1) == REALMRUN_E_INVALID);
        CHECK(realmrun_seats_set_human(&md, 2) == REALMRUN_E_INVALID);
        CHECK(realmrun_seats_assign_human(&md, 2, "NewH", 2, REALMRUN_INSTANCE_KMT) == REALMRUN_E_INVALID);
        CHECK(realmrun_seats_set_ai(&md, 1, REALMRUN_AI_KNIGHT) == REALMRUN_E_INVALID);
        CHECK(realmrun_seats_set_unused(&md, 1) == REALMRUN_E_INVALID);
        CHECK(realmrun_seats_activate(&md, 1) == REALMRUN_E_INVALID);
        n1 = realmrun_seats_save(&md, b1, sizeof(b1));
        CHECK(n1 > 0);
        CHECK(realmrun_seats_load(b1, n1, &md_load) == REALMRUN_OK);
        n2 = realmrun_seats_save(&md_load, b2, sizeof(b2));
        CHECK(n1 == n2 && memcmp(b1, b2, n1) == 0);
    }

    /* === Round 5 fixes (fix3, fix4, fix5) + deterministic randomized sequence test === */
    {
        /* fix3: realmrun_seats_set_ai (and set_unused) on the active last live human
         * captures prev_phase before seats_activate_internal and enters DEFEAT */
        realmrun_seats mf3;
        realmrun_seats_init(&mf3, 4);
        mf3.sides[0].allow_unused = 1;
        CHECK(realmrun_seats_set_unused(&mf3, 0) == REALMRUN_OK);
        CHECK(realmrun_seats_assign_human(&mf3, 1, "H1", 1, REALMRUN_INSTANCE_KMT) == REALMRUN_OK);
        CHECK(realmrun_seats_assign_human(&mf3, 2, "H2", 2, REALMRUN_INSTANCE_KMT) == REALMRUN_OK);
        CHECK(realmrun_seats_set_ai(&mf3, 3, REALMRUN_AI_KNIGHT) == REALMRUN_OK);
        CHECK(realmrun_seats_start_game(&mf3) == REALMRUN_OK);
        CHECK(mf3.active == 1 && mf3.phase == REALMRUN_HOTSEAT_PHASE_BANNER);
        /* Eliminate side 1 -> advances to side 2 (now the last live human, active == 2) */
        CHECK(realmrun_seats_resign(&mf3, 1) == REALMRUN_OK);
        CHECK(mf3.sides[1].eliminated == 1);
        CHECK(mf3.active == 2 && mf3.phase == REALMRUN_HOTSEAT_PHASE_BANNER);
        CHECK(realmrun_seats_invariants_ok(&mf3) == 1);
        /* Convert active side 2 to AI -> must enter DEFEAT because side 1 was an eliminated human */
        CHECK(realmrun_seats_set_ai(&mf3, 2, REALMRUN_AI_LORD) == REALMRUN_OK);
        CHECK(mf3.phase == REALMRUN_HOTSEAT_PHASE_DEFEAT && mf3.defeat == 1);
        CHECK(mf3.active == -1 && mf3.ai_side == -1);
        CHECK(realmrun_seats_invariants_ok(&mf3) == 1);

        /* Same for set_unused on the active last live human */
        realmrun_seats mf3u;
        realmrun_seats_init(&mf3u, 4);
        mf3u.sides[0].allow_unused = 1;
        mf3u.sides[2].allow_unused = 1;
        CHECK(realmrun_seats_set_unused(&mf3u, 0) == REALMRUN_OK);
        CHECK(realmrun_seats_assign_human(&mf3u, 1, "H1", 1, REALMRUN_INSTANCE_KMT) == REALMRUN_OK);
        CHECK(realmrun_seats_assign_human(&mf3u, 2, "H2", 2, REALMRUN_INSTANCE_KMT) == REALMRUN_OK);
        CHECK(realmrun_seats_start_game(&mf3u) == REALMRUN_OK);
        CHECK(realmrun_seats_resign(&mf3u, 1) == REALMRUN_OK);
        CHECK(mf3u.active == 2);
        CHECK(realmrun_seats_set_unused(&mf3u, 2) == REALMRUN_OK);
        CHECK(mf3u.phase == REALMRUN_HOTSEAT_PHASE_DEFEAT && mf3u.defeat == 1);
        CHECK(realmrun_seats_invariants_ok(&mf3u) == 1);

        /* fix4: realmrun_seats_eliminate on ai_side in all-AI PHASE_AI advances ai_side
         * to next live AI (wrapping turn on wrap) or clears ai_side/phase to NONE;
         * eliminate/start_game/advance_turn rejected in DEFEAT and when session_attached */
        realmrun_seats mf4;
        realmrun_seats_init(&mf4, 4);
        mf4.sides[0].allow_unused = 1;
        CHECK(realmrun_seats_set_unused(&mf4, 0) == REALMRUN_OK);
        CHECK(realmrun_seats_begin_turn(&mf4, 2) == REALMRUN_OK);
        CHECK(mf4.phase == REALMRUN_HOTSEAT_PHASE_AI && mf4.ai_side == 2 && mf4.turn == 1);
        CHECK(realmrun_seats_invariants_ok(&mf4) == 1);
        /* Eliminate acting AI side 2 -> advances to live AI side 3 on turn 1 */
        CHECK(realmrun_seats_eliminate(&mf4, 2) == REALMRUN_OK);
        CHECK(mf4.phase == REALMRUN_HOTSEAT_PHASE_AI && mf4.ai_side == 3 && mf4.turn == 1);
        CHECK(realmrun_seats_invariants_ok(&mf4) == 1);
        /* Eliminate acting AI side 3 -> wraps to turn 2, live AI side 1 */
        CHECK(realmrun_seats_eliminate(&mf4, 3) == REALMRUN_OK);
        CHECK(mf4.phase == REALMRUN_HOTSEAT_PHASE_AI && mf4.ai_side == 1 && mf4.turn == 2);
        CHECK(realmrun_seats_invariants_ok(&mf4) == 1);
        /* Eliminate last live AI side 1 -> clears ai_side=-1 and phase=NONE */
        CHECK(realmrun_seats_eliminate(&mf4, 1) == REALMRUN_OK);
        CHECK(mf4.phase == REALMRUN_HOTSEAT_PHASE_NONE && mf4.ai_side == -1 && mf4.active == -1);
        CHECK(realmrun_seats_invariants_ok(&mf4) == 1);

        /* Reject eliminate, start_game, advance_turn in DEFEAT */
        CHECK(realmrun_seats_eliminate(&mf3, 3) == REALMRUN_E_INVALID);
        CHECK(realmrun_seats_start_game(&mf3) == REALMRUN_E_INVALID);
        CHECK(realmrun_seats_advance_turn(&mf3) == REALMRUN_E_INVALID);

        /* Reject eliminate, resign, start_game, advance_turn when session_attached */
        realmrun_seats mf4_att;
        realmrun_seats_init(&mf4_att, 4);
        mf4_att.sides[0].allow_unused = 1;
        CHECK(realmrun_seats_set_unused(&mf4_att, 0) == REALMRUN_OK);
        CHECK(realmrun_seats_assign_human(&mf4_att, 1, "H1", 1, REALMRUN_INSTANCE_KMT) == REALMRUN_OK);
        CHECK(realmrun_seats_begin_turn(&mf4_att, 1) == REALMRUN_OK);
        mf4_att.session_attached = 1;
        CHECK(realmrun_seats_eliminate(&mf4_att, 2) == REALMRUN_E_INVALID);
        CHECK(realmrun_seats_resign(&mf4_att, 1) == REALMRUN_E_INVALID);
        CHECK(realmrun_seats_start_game(&mf4_att) == REALMRUN_E_INVALID);
        CHECK(realmrun_seats_advance_turn(&mf4_att) == REALMRUN_E_INVALID);
        CHECK(realmrun_seats_begin_turn(&mf4_att, 2) == REALMRUN_E_INVALID);
        CHECK(realmrun_seats_invariants_ok(&mf4_att) == 1);

        /* fix5: realmrun_seats_load keeps instance == REALMRUN_INSTANCE_NONE on
         * eliminated human seats (matching runtime elimination and byte identity) */
        uint8_t b1[2048], b2[2048];
        realmrun_seats mf5_load;
        size_t n1 = realmrun_seats_save(&mf3, b1, sizeof(b1));
        CHECK(n1 > 0);
        CHECK(realmrun_seats_load(b1, n1, &mf5_load) == REALMRUN_OK);
        CHECK(mf5_load.sides[1].type == REALMRUN_SIDE_HUMAN && mf5_load.sides[1].eliminated == 1);
        CHECK(mf5_load.sides[1].instance == REALMRUN_INSTANCE_NONE);
        CHECK(mf5_load.sides[1].state == REALMRUN_SEAT_READY);
        CHECK(realmrun_seats_invariants_ok(&mf5_load) == 1);
        size_t n2 = realmrun_seats_save(&mf5_load, b2, sizeof(b2));
        CHECK(n1 == n2 && memcmp(b1, b2, n1) == 0);

        /* Deterministic randomized sequence test on detached seats:
         * 3000 ops of set_human / assign_human / set_ai / set_unused / claim /
         * eliminate / resign / start_game / begin_turn / advance_turn / confirm /
         * save / load, asserting realmrun_seats_invariants_ok and save->load->save
         * byte identity after every op. */
        uint32_t rng = 0xC0FFEE55u;
        realmrun_seats mr;
        realmrun_seats_init(&mr, 6);
        for (int step = 0; step < 3000; step++) {
            rng = rng * 1664525u + 1013904223u;
            int op = (int)(rng % 14u);
            rng = rng * 1664525u + 1013904223u;
            int side = (int)(rng % (uint32_t)mr.side_count);

            if (step % 150 == 0) {
                int sc = 2 + (int)((rng >> 8) % (uint32_t)(REALMRUN_SIDES_MAX - 1));
                realmrun_seats_init(&mr, sc);
                if ((rng >> 16) & 1u)
                    realmrun_seats_set_hotseat(&mr, 1);
                for (int i = 0; i < sc; i++)
                    mr.sides[i].allow_unused = (int)((rng >> (unsigned)(i + 1)) & 1u);
            } else {
                switch (op) {
                    case 0:
                        (void)realmrun_seats_set_human(&mr, side);
                        break;
                    case 1:
                        (void)realmrun_seats_assign_human(
                            &mr, side, "P", side,
                            ((rng >> 12) & 1u) ? (realmrun_instance_id)(10 + (side % 4))
                                               : REALMRUN_INSTANCE_KMT);
                        break;
                    case 2: {
                        realmrun_ai_level lvl = (realmrun_ai_level)(1 + ((rng >> 10) % 3u));
                        (void)realmrun_seats_set_ai(&mr, side, lvl);
                        break;
                    }
                    case 3:
                        mr.sides[side].allow_unused = 1;
                        (void)realmrun_seats_set_unused(&mr, side);
                        break;
                    case 4: {
                        realmrun_instance_id inst = (realmrun_instance_id)(10 + (side % 4));
                        (void)realmrun_seats_pad_added(&mr, inst, "RGUID", "RSN", NULL);
                        int out_s = -1;
                        (void)realmrun_seats_claim(&mr, inst, &out_s);
                        break;
                    }
                    case 5:
                        (void)realmrun_seats_eliminate(&mr, side);
                        break;
                    case 6:
                        (void)realmrun_seats_resign(&mr, side);
                        break;
                    case 7:
                        (void)realmrun_seats_start_game(&mr);
                        break;
                    case 8:
                        (void)realmrun_seats_begin_turn(&mr, side);
                        break;
                    case 9:
                        (void)realmrun_seats_advance_turn(&mr);
                        break;
                    case 10:
                        (void)realmrun_seats_confirm(&mr);
                        break;
                    case 11:
                        (void)realmrun_seats_activate(&mr, ((rng >> 9) & 1u) ? -1 : side);
                        break;
                    case 12: {
                        realmrun_instance_id inst = (realmrun_instance_id)(10 + (side % 4));
                        if ((rng >> 11) & 1u)
                            realmrun_seats_pad_removed(&mr, inst);
                        else
                            (void)realmrun_seats_claim_active(&mr, inst);
                        break;
                    }
                    case 13: {
                        size_t sn = realmrun_seats_save(&mr, b1, sizeof(b1));
                        CHECK(sn > 0);
                        CHECK(realmrun_seats_load(b1, sn, &mr) == REALMRUN_OK);
                        break;
                    }
                }
            }

            CHECK(realmrun_seats_invariants_ok(&mr) == 1);
            size_t s1 = realmrun_seats_save(&mr, b1, sizeof(b1));
            CHECK(s1 > 0);
            realmrun_seats mr_load;
            CHECK(realmrun_seats_load(b1, s1, &mr_load) == REALMRUN_OK);
            CHECK(realmrun_seats_invariants_ok(&mr_load) == 1);
            size_t s2 = realmrun_seats_save(&mr_load, b2, sizeof(b2));
            CHECK(s1 == s2 && memcmp(b1, b2, s1) == 0);
        }
    }

    /* === T-M4-06 slice 2: new-game setup from SIDES.DAT (2, 3, 8 active slots,
     *     5-state cycler, level_source parameter, fixed colour by slot, neutral
     *     slot 8 ignored, atomic rejection of invalid setups) === */
    {
        CHECK(REALMRUN_SEATS_MAX == 6);
        CHECK(realmrun_slot_fixed_colour(-1) == -1);
        CHECK(realmrun_slot_fixed_colour(REALMRUN_SIDES_NEUTRAL_SLOT) == -1);
        for (int s = 0; s < REALMRUN_SIDES_COUNT; s++)
            CHECK(realmrun_slot_fixed_colour(s) == s);

        /* Helper lambda-style block: build a synthetic 4068-byte SIDES.DAT */
        uint8_t raw[REALMRUN_SIDES_SIZE];
        realmrun_sides sides;

        /* 1) 2 active slots ({0, 1}), neutral slot 8 active (u8@0 = 1) -> ignored */
        memset(raw, 0, sizeof(raw));
        raw[0 * REALMRUN_SIDES_RECORD + REALMRUN_SIDE_OFF_ACTIVE] = 1;
        strcpy((char *)(raw + 0 * REALMRUN_SIDES_RECORD + REALMRUN_SIDE_OFF_NAME), "SlotZero");
        raw[1 * REALMRUN_SIDES_RECORD + REALMRUN_SIDE_OFF_ACTIVE] = 1;
        strcpy((char *)(raw + 1 * REALMRUN_SIDES_RECORD + REALMRUN_SIDE_OFF_NAME), "SlotOne");
        /* Neutral slot 8 marked active=1 with a name -> must be ignored */
        raw[REALMRUN_SIDES_NEUTRAL_OFF + REALMRUN_SIDE_OFF_ACTIVE] = 1;
        strcpy((char *)(raw + REALMRUN_SIDES_NEUTRAL_OFF + REALMRUN_SIDE_OFF_NAME), "Neutrals");
        CHECK(realmrun_sides_parse(raw, sizeof(raw), &sides) == REALMRUN_OK);
        CHECK(realmrun_sides_active_count(&sides) == 2);

        realmrun_newgame_setup setup2;
        CHECK(realmrun_newgame_setup_init(&setup2, &sides,
                                          REALMRUN_SETUP_SRC_PROVISIONAL) == REALMRUN_OK);
        CHECK(setup2.active[0] == 1 && setup2.active[1] == 1);
        for (int s = 2; s < REALMRUN_SIDES_COUNT; s++) {
            CHECK(setup2.active[s] == 0);
            CHECK(setup2.control[s] == REALMRUN_SLOT_OFF);
        }
        CHECK(setup2.control[0] == REALMRUN_SLOT_HUMAN);
        CHECK(setup2.control[1] == REALMRUN_SETUP_PROVISIONAL_AI);
        for (int s = 0; s < REALMRUN_SIDES_COUNT; s++)
            CHECK(setup2.colour[s] == s);

        /* 5-state level cycler on active slot 0 (forward & reverse) */
        CHECK(realmrun_newgame_setup_cycle_slot(&setup2, 0, 1) == REALMRUN_OK);
        CHECK(setup2.control[0] == REALMRUN_SLOT_AI_KNIGHT);
        CHECK(realmrun_newgame_setup_cycle_slot(&setup2, 0, 1) == REALMRUN_OK);
        CHECK(setup2.control[0] == REALMRUN_SLOT_AI_LORD);
        CHECK(realmrun_newgame_setup_cycle_slot(&setup2, 0, 1) == REALMRUN_OK);
        CHECK(setup2.control[0] == REALMRUN_SLOT_AI_WARLORD);
        CHECK(realmrun_newgame_setup_cycle_slot(&setup2, 0, 1) == REALMRUN_OK);
        CHECK(setup2.control[0] == REALMRUN_SLOT_OFF);
        CHECK(realmrun_newgame_setup_cycle_slot(&setup2, 0, 1) == REALMRUN_OK);
        CHECK(setup2.control[0] == REALMRUN_SLOT_HUMAN);
        /* Reverse cycle */
        CHECK(realmrun_newgame_setup_cycle_slot(&setup2, 0, -1) == REALMRUN_OK);
        CHECK(setup2.control[0] == REALMRUN_SLOT_OFF);
        CHECK(realmrun_newgame_setup_cycle_slot(&setup2, 0, -1) == REALMRUN_OK);
        CHECK(setup2.control[0] == REALMRUN_SLOT_AI_WARLORD);
        CHECK(realmrun_newgame_setup_cycle_slot(&setup2, 0, -1) == REALMRUN_OK);
        CHECK(setup2.control[0] == REALMRUN_SLOT_AI_LORD);
        CHECK(realmrun_newgame_setup_cycle_slot(&setup2, 0, -1) == REALMRUN_OK);
        CHECK(setup2.control[0] == REALMRUN_SLOT_AI_KNIGHT);
        CHECK(realmrun_newgame_setup_cycle_slot(&setup2, 0, -1) == REALMRUN_OK);
        CHECK(setup2.control[0] == REALMRUN_SLOT_HUMAN);

        /* Inactive slots (2..7) and neutral slot 8 cannot be cycled or set playable */
        CHECK(realmrun_newgame_setup_cycle_slot(&setup2, 2, 1) == REALMRUN_E_INVALID);
        CHECK(realmrun_newgame_setup_cycle_slot(&setup2, 8, 1) == REALMRUN_E_INVALID);
        CHECK(realmrun_newgame_setup_set_slot(&setup2, 2, REALMRUN_SLOT_HUMAN) == REALMRUN_E_INVALID);
        CHECK(realmrun_newgame_setup_set_slot(&setup2, 2, REALMRUN_SLOT_OFF) == REALMRUN_OK);
        CHECK(realmrun_newgame_setup_set_slot(&setup2, 8, REALMRUN_SLOT_OFF) == REALMRUN_E_INVALID);

        realmrun_seats applied;
        memset(&applied, 0, sizeof(applied));
        unsigned ai_mask = 0xDEADBEEFu;
        CHECK(realmrun_newgame_setup_apply_seats(&setup2, &sides, &applied, &ai_mask) == REALMRUN_OK);
        CHECK(realmrun_seats_invariants_ok(&applied) == 1);
        CHECK(applied.sides[0].type == REALMRUN_SIDE_HUMAN);
        CHECK(applied.sides[0].player == 1);
        CHECK(applied.sides[0].colour == 0);
        CHECK(strcmp(applied.sides[0].name, "SlotZero") == 0);
        CHECK(applied.sides[1].type == REALMRUN_SIDE_AI);
        CHECK(applied.sides[1].ai_level == REALMRUN_AI_LORD);
        CHECK(applied.sides[1].colour == 1);
        CHECK(strcmp(applied.sides[1].name, "SlotOne") == 0);
        for (int s = 2; s < REALMRUN_SIDES_COUNT; s++) {
            CHECK(applied.sides[s].type == REALMRUN_SIDE_UNUSED);
            CHECK(applied.sides[s].colour == s);
        }
        CHECK(ai_mask == (1u << 1));

        /* 1b) seats -> setup bridge (T-M4-06 slice 2 wiring): a completed
         * interactive setup screen (realmrun_seats) converts back into a
         * realmrun_newgame_setup that frontend_session_open consumes. */
        {
            realmrun_newgame_setup bridged;
            CHECK(realmrun_newgame_setup_from_seats(NULL, &sides, &bridged) == REALMRUN_E_INVALID);
            CHECK(realmrun_newgame_setup_from_seats(&applied, &sides, NULL) == REALMRUN_E_INVALID);
            CHECK(realmrun_newgame_setup_from_seats(&applied, &sides, &bridged) == REALMRUN_OK);
            CHECK(bridged.control[0] == REALMRUN_SLOT_HUMAN);
            CHECK(bridged.controller[0] == REALMRUN_INSTANCE_KMT);
            CHECK(bridged.control[1] == REALMRUN_SLOT_AI_LORD);
            CHECK(strcmp(bridged.name[0], "SlotZero") == 0);
            CHECK(strcmp(bridged.name[1], "SlotOne") == 0);
            for (int s = 2; s < REALMRUN_SIDES_COUNT; s++)
                CHECK(bridged.control[s] == REALMRUN_SLOT_OFF);

            /* Round-trip: bridge -> apply reproduces the seats exactly. */
            realmrun_seats rt;
            memset(&rt, 0, sizeof(rt));
            unsigned rt_mask = 0;
            CHECK(realmrun_newgame_setup_apply_seats(&bridged, &sides, &rt, &rt_mask) == REALMRUN_OK);
            CHECK(rt.sides[0].type == REALMRUN_SIDE_HUMAN);
            CHECK(rt.sides[0].player == 1);
            CHECK(strcmp(rt.sides[0].name, "SlotZero") == 0);
            CHECK(rt.sides[1].type == REALMRUN_SIDE_AI);
            CHECK(rt.sides[1].ai_level == REALMRUN_AI_LORD);
            CHECK(rt_mask == (1u << 1));

            /* A pad-bound human seat carries its controller instance + name. */
            bridged.control[1] = REALMRUN_SLOT_HUMAN;
            bridged.controller[1] = 7;
            strcpy(bridged.player_name[1], "Bob");
            CHECK(realmrun_newgame_setup_apply_seats(&bridged, &sides, &rt, &rt_mask) == REALMRUN_OK);
            CHECK(rt.sides[1].type == REALMRUN_SIDE_HUMAN);
            CHECK(rt.sides[1].instance == 7);
            CHECK(rt.sides[1].dev_kind == REALMRUN_DEV_CONTROLLER);
            CHECK(strcmp(rt.sides[1].player_name, "Bob") == 0);
            realmrun_newgame_setup back;
            CHECK(realmrun_newgame_setup_from_seats(&rt, &sides, &back) == REALMRUN_OK);
            CHECK(back.control[1] == REALMRUN_SLOT_HUMAN);
            CHECK(back.controller[1] == 7);
            CHECK(strcmp(back.player_name[1], "Bob") == 0);

            /* A disconnected pad (INSTANCE_NONE) degrades to the shared KMT. */
            rt.sides[1].instance = REALMRUN_INSTANCE_NONE;
            CHECK(realmrun_newgame_setup_from_seats(&rt, &sides, &back) == REALMRUN_OK);
            CHECK(back.controller[1] == REALMRUN_INSTANCE_KMT);

            /* All-OFF seats (no human, no AI) are rejected by validation.
             * (A zeroed seats with only side_count set has every side UNUSED;
             * seats_init would pre-fill a default human KMT seat instead.) */
            realmrun_seats alloff;
            memset(&alloff, 0, sizeof(alloff));
            alloff.side_count = REALMRUN_SIDES_COUNT;
            CHECK(realmrun_newgame_setup_from_seats(&alloff, &sides, &back) == REALMRUN_E_INVALID);
        }

        /* 2) 3 active non-contiguous slots ({0, 2, 5}), reading i16@216 & u16@210 */
        memset(raw, 0, sizeof(raw));
        const int act3[3] = {0, 2, 5};
        const char *nm3[3] = {"WhiteSide", "OrangeSide", "BlueSide"};
        const int16_t i216[3] = {1, -1, 2};    /* Lord, Human, Warlord */
        const uint16_t u210[3] = {1, 0, 3};    /* Knight, Human, Warlord */
        for (int k = 0; k < 3; k++) {
            uint8_t *rec = raw + (size_t)act3[k] * REALMRUN_SIDES_RECORD;
            rec[REALMRUN_SIDE_OFF_ACTIVE] = 1;
            strcpy((char *)(rec + REALMRUN_SIDE_OFF_NAME), nm3[k]);
            uint16_t v216 = (uint16_t)i216[k];
            rec[REALMRUN_SIDE_OFF_I16_216 + 0] = (uint8_t)(v216 & 0xFFu);
            rec[REALMRUN_SIDE_OFF_I16_216 + 1] = (uint8_t)(v216 >> 8);
            rec[REALMRUN_SIDE_OFF_U16_210 + 0] = (uint8_t)(u210[k] & 0xFFu);
            rec[REALMRUN_SIDE_OFF_U16_210 + 1] = (uint8_t)(u210[k] >> 8);
        }
        CHECK(realmrun_sides_parse(raw, sizeof(raw), &sides) == REALMRUN_OK);
        CHECK(realmrun_sides_active_count(&sides) == 3);

        realmrun_newgame_setup setup3;
        CHECK(realmrun_newgame_setup_init(&setup3, &sides,
                                          REALMRUN_SETUP_SRC_I16_216) == REALMRUN_OK);
        CHECK(setup3.control[0] == REALMRUN_SLOT_AI_LORD);
        CHECK(setup3.control[1] == REALMRUN_SLOT_OFF);
        CHECK(setup3.control[2] == REALMRUN_SLOT_HUMAN);
        CHECK(setup3.control[5] == REALMRUN_SLOT_AI_WARLORD);

        CHECK(realmrun_newgame_setup_init(&setup3, &sides,
                                          REALMRUN_SETUP_SRC_U16_210) == REALMRUN_OK);
        CHECK(setup3.control[0] == REALMRUN_SLOT_AI_KNIGHT);
        CHECK(setup3.control[2] == REALMRUN_SLOT_HUMAN);
        CHECK(setup3.control[5] == REALMRUN_SLOT_AI_WARLORD);

        /* Set slot 5 to Human too (so slots 2 and 5 are Human, slot 0 is AI Knight) */
        CHECK(realmrun_newgame_setup_set_slot(&setup3, 5, REALMRUN_SLOT_HUMAN) == REALMRUN_OK);
        CHECK(realmrun_newgame_setup_apply_seats(&setup3, &sides, &applied, &ai_mask) == REALMRUN_OK);
        CHECK(realmrun_seats_invariants_ok(&applied) == 1);
        CHECK(applied.sides[0].type == REALMRUN_SIDE_AI &&
              applied.sides[0].ai_level == REALMRUN_AI_KNIGHT &&
              applied.sides[0].colour == 0);
        CHECK(applied.sides[2].type == REALMRUN_SIDE_HUMAN &&
              applied.sides[2].player == 1 &&
              applied.sides[2].colour == 2);
        CHECK(applied.sides[5].type == REALMRUN_SIDE_HUMAN &&
              applied.sides[5].player == 2 &&
              applied.sides[5].colour == 5);
        CHECK(ai_mask == (1u << 0));

        /* 3) 8 active slots (0..7), mixed Human / AI / Off */
        memset(raw, 0, sizeof(raw));
        for (int s = 0; s < REALMRUN_SIDES_COUNT; s++) {
            uint8_t *rec = raw + (size_t)s * REALMRUN_SIDES_RECORD;
            rec[REALMRUN_SIDE_OFF_ACTIVE] = 1;
            snprintf((char *)(rec + REALMRUN_SIDE_OFF_NAME), 32, "Empire%d", s);
            /* All i16@216 = -1 (as in RANDOM/Grass): init must cap humans at 6 */
            rec[REALMRUN_SIDE_OFF_I16_216 + 0] = 0xFFu;
            rec[REALMRUN_SIDE_OFF_I16_216 + 1] = 0xFFu;
        }
        raw[REALMRUN_SIDES_NEUTRAL_OFF + REALMRUN_SIDE_OFF_ACTIVE] = 1;
        CHECK(realmrun_sides_parse(raw, sizeof(raw), &sides) == REALMRUN_OK);
        CHECK(realmrun_sides_active_count(&sides) == 8);

        realmrun_newgame_setup setup8;
        CHECK(realmrun_newgame_setup_init(&setup8, &sides,
                                          REALMRUN_SETUP_SRC_I16_216) == REALMRUN_OK);
        /* Slots 0..5 -> Human (6 max), slots 6..7 -> demoted to provisional AI */
        for (int s = 0; s < 6; s++)
            CHECK(setup8.control[s] == REALMRUN_SLOT_HUMAN);
        CHECK(setup8.control[6] == REALMRUN_SETUP_PROVISIONAL_AI);
        CHECK(setup8.control[7] == REALMRUN_SETUP_PROVISIONAL_AI);
        CHECK(realmrun_newgame_setup_validate(&setup8, &sides) == REALMRUN_OK);

        /* Configure mixed Human / AI / Off across all 8 slots:
         * slot 0: Off, slot 1: Human (seat 1), slot 2: AI Knight,
         * slot 3: Off, slot 4: Human (seat 2), slot 5: AI Lord,
         * slot 6: AI Warlord, slot 7: Human (seat 3) */
        CHECK(realmrun_newgame_setup_set_slot(&setup8, 0, REALMRUN_SLOT_OFF) == REALMRUN_OK);
        CHECK(realmrun_newgame_setup_set_slot(&setup8, 1, REALMRUN_SLOT_HUMAN) == REALMRUN_OK);
        CHECK(realmrun_newgame_setup_set_slot(&setup8, 2, REALMRUN_SLOT_AI_KNIGHT) == REALMRUN_OK);
        CHECK(realmrun_newgame_setup_set_slot(&setup8, 3, REALMRUN_SLOT_OFF) == REALMRUN_OK);
        CHECK(realmrun_newgame_setup_set_slot(&setup8, 4, REALMRUN_SLOT_HUMAN) == REALMRUN_OK);
        CHECK(realmrun_newgame_setup_set_slot(&setup8, 5, REALMRUN_SLOT_AI_LORD) == REALMRUN_OK);
        CHECK(realmrun_newgame_setup_set_slot(&setup8, 6, REALMRUN_SLOT_AI_WARLORD) == REALMRUN_OK);
        CHECK(realmrun_newgame_setup_set_slot(&setup8, 7, REALMRUN_SLOT_HUMAN) == REALMRUN_OK);

        CHECK(realmrun_newgame_setup_apply_seats(&setup8, &sides, &applied, &ai_mask) == REALMRUN_OK);
        CHECK(realmrun_seats_invariants_ok(&applied) == 1);
        CHECK(applied.sides[0].type == REALMRUN_SIDE_UNUSED && applied.sides[0].colour == 0);
        CHECK(applied.sides[1].type == REALMRUN_SIDE_HUMAN && applied.sides[1].player == 1 && applied.sides[1].colour == 1);
        CHECK(applied.sides[2].type == REALMRUN_SIDE_AI && applied.sides[2].ai_level == REALMRUN_AI_KNIGHT && applied.sides[2].colour == 2);
        CHECK(applied.sides[3].type == REALMRUN_SIDE_UNUSED && applied.sides[3].colour == 3);
        CHECK(applied.sides[4].type == REALMRUN_SIDE_HUMAN && applied.sides[4].player == 2 && applied.sides[4].colour == 4);
        CHECK(applied.sides[5].type == REALMRUN_SIDE_AI && applied.sides[5].ai_level == REALMRUN_AI_LORD && applied.sides[5].colour == 5);
        CHECK(applied.sides[6].type == REALMRUN_SIDE_AI && applied.sides[6].ai_level == REALMRUN_AI_WARLORD && applied.sides[6].colour == 6);
        CHECK(applied.sides[7].type == REALMRUN_SIDE_HUMAN && applied.sides[7].player == 3 && applied.sides[7].colour == 7);
        CHECK(ai_mask == ((1u << 2) | (1u << 5) | (1u << 6)));

        realmrun_seat_entry table[8];
        CHECK(realmrun_seats_table(&applied, table, 8) == 3);
        CHECK(table[0].seat == 1 && table[0].side == 1 && table[0].colour == 1);
        CHECK(table[1].seat == 2 && table[1].side == 4 && table[1].colour == 4);
        CHECK(table[2].seat == 3 && table[2].side == 7 && table[2].colour == 7);

        /* 4) Invalid setups rejected atomically (applied & ai_mask untouched) */
        realmrun_seats snap_seats = applied;
        unsigned snap_mask = ai_mask;

        /* 4a) 0 humans + 0 AI (all slots Off) */
        realmrun_newgame_setup bad_zero = setup8;
        for (int s = 0; s < REALMRUN_SIDES_COUNT; s++)
            bad_zero.control[s] = REALMRUN_SLOT_OFF;
        CHECK(realmrun_newgame_setup_validate(&bad_zero, &sides) == REALMRUN_E_INVALID);
        CHECK(realmrun_newgame_setup_apply_seats(&bad_zero, &sides, &applied, &ai_mask) == REALMRUN_E_INVALID);
        CHECK(memcmp(&applied, &snap_seats, sizeof(applied)) == 0 && ai_mask == snap_mask);

        /* 4b) >6 human seats (7 humans) */
        realmrun_newgame_setup bad_7h = setup8;
        for (int s = 0; s < 7; s++)
            bad_7h.control[s] = REALMRUN_SLOT_HUMAN;
        bad_7h.control[7] = REALMRUN_SLOT_AI_KNIGHT;
        CHECK(realmrun_newgame_setup_validate(&bad_7h, &sides) == REALMRUN_E_INVALID);
        CHECK(realmrun_newgame_setup_apply_seats(&bad_7h, &sides, &applied, &ai_mask) == REALMRUN_E_INVALID);
        CHECK(memcmp(&applied, &snap_seats, sizeof(applied)) == 0 && ai_mask == snap_mask);

        /* 4c) Slot not active in SIDES.DAT (using 2-slot SIDES where slot 4 is inactive) */
        uint8_t raw2[REALMRUN_SIDES_SIZE];
        memset(raw2, 0, sizeof(raw2));
        raw2[0 * REALMRUN_SIDES_RECORD + REALMRUN_SIDE_OFF_ACTIVE] = 1;
        raw2[1 * REALMRUN_SIDES_RECORD + REALMRUN_SIDE_OFF_ACTIVE] = 1;
        realmrun_sides sides2;
        CHECK(realmrun_sides_parse(raw2, sizeof(raw2), &sides2) == REALMRUN_OK);
        realmrun_newgame_setup bad_inact = setup2;
        bad_inact.control[4] = REALMRUN_SLOT_AI_KNIGHT; /* slot 4 is inactive in sides2 */
        CHECK(realmrun_newgame_setup_validate(&bad_inact, &sides2) == REALMRUN_E_INVALID);
        CHECK(realmrun_newgame_setup_apply_seats(&bad_inact, &sides2, &applied, &ai_mask) == REALMRUN_E_INVALID);
        CHECK(memcmp(&applied, &snap_seats, sizeof(applied)) == 0 && ai_mask == snap_mask);

        /* 4d) Tampered fixed colour or invalid control enum value */
        realmrun_newgame_setup bad_col = setup2;
        bad_col.colour[1] = 5;
        CHECK(realmrun_newgame_setup_validate(&bad_col, &sides2) == REALMRUN_E_INVALID);
        CHECK(realmrun_newgame_setup_apply_seats(&bad_col, &sides2, &applied, &ai_mask) == REALMRUN_E_INVALID);
        CHECK(memcmp(&applied, &snap_seats, sizeof(applied)) == 0 && ai_mask == snap_mask);

        realmrun_newgame_setup bad_enum = setup2;
        bad_enum.control[0] = (realmrun_slot_control)99;
        CHECK(realmrun_newgame_setup_validate(&bad_enum, &sides2) == REALMRUN_E_INVALID);
        CHECK(realmrun_newgame_setup_apply_seats(&bad_enum, &sides2, &applied, &ai_mask) == REALMRUN_E_INVALID);
        CHECK(memcmp(&applied, &snap_seats, sizeof(applied)) == 0 && ai_mask == snap_mask);

        /* 4e) Fewer than 2 active playable slots in SIDES.DAT (even with neutral slot 8 active) */
        uint8_t raw1[REALMRUN_SIDES_SIZE];
        memset(raw1, 0, sizeof(raw1));
        raw1[0 * REALMRUN_SIDES_RECORD + REALMRUN_SIDE_OFF_ACTIVE] = 1;
        raw1[REALMRUN_SIDES_NEUTRAL_OFF + REALMRUN_SIDE_OFF_ACTIVE] = 1;
        realmrun_sides sides1;
        CHECK(realmrun_sides_parse(raw1, sizeof(raw1), &sides1) == REALMRUN_OK);
        realmrun_newgame_setup snap_setup = setup2;
        CHECK(realmrun_newgame_setup_init(&setup2, &sides1, REALMRUN_SETUP_SRC_PROVISIONAL) == REALMRUN_E_INVALID);
        CHECK(memcmp(&setup2, &snap_setup, sizeof(setup2)) == 0);

        /* 5) PR111 r1 Finding 2 regressions:
         *    - exact colour[slot] == slot (tampering colour[1..7] = 0 rejected),
         *    - boolean active[slot] (active[slot] > 1 rejected),
         *    - active[slot] consistent with sides (tampering active[1] = 0 on an
         *      active SIDES slot rejected even when control[1] is AI or OFF),
         *    - valid controller IDs (< REALMRUN_INSTANCE_KMT rejected). */
        realmrun_newgame_setup bad_col0 = setup2;
        bad_col0.colour[1] = 0; /* tampered to slot 0's colour */
        CHECK(realmrun_newgame_setup_validate(&bad_col0, &sides2) == REALMRUN_E_INVALID);
        CHECK(realmrun_newgame_setup_validate(&bad_col0, NULL) == REALMRUN_E_INVALID);
        CHECK(realmrun_newgame_setup_apply_seats(&bad_col0, &sides2, &applied, &ai_mask) == REALMRUN_E_INVALID);
        CHECK(memcmp(&applied, &snap_seats, sizeof(applied)) == 0 && ai_mask == snap_mask);

        realmrun_newgame_setup bad_bool = setup2;
        bad_bool.active[0] = 2; /* non-boolean */
        CHECK(realmrun_newgame_setup_validate(&bad_bool, &sides2) == REALMRUN_E_INVALID);
        CHECK(realmrun_newgame_setup_validate(&bad_bool, NULL) == REALMRUN_E_INVALID);
        CHECK(realmrun_newgame_setup_apply_seats(&bad_bool, &sides2, &applied, &ai_mask) == REALMRUN_E_INVALID);
        CHECK(memcmp(&applied, &snap_seats, sizeof(applied)) == 0 && ai_mask == snap_mask);

        realmrun_newgame_setup bad_act_mismatch = setup2;
        bad_act_mismatch.active[1] = 0; /* slot 1 is active in sides2 */
        CHECK(realmrun_newgame_setup_validate(&bad_act_mismatch, &sides2) == REALMRUN_E_INVALID);
        bad_act_mismatch.control[1] = REALMRUN_SLOT_OFF;
        CHECK(realmrun_newgame_setup_validate(&bad_act_mismatch, &sides2) == REALMRUN_E_INVALID);
        CHECK(realmrun_newgame_setup_apply_seats(&bad_act_mismatch, &sides2, &applied, &ai_mask) == REALMRUN_E_INVALID);
        CHECK(memcmp(&applied, &snap_seats, sizeof(applied)) == 0 && ai_mask == snap_mask);

        realmrun_newgame_setup bad_ctrl = setup2;
        bad_ctrl.controller[0] = (realmrun_instance_id)-3; /* < REALMRUN_INSTANCE_KMT */
        CHECK(realmrun_newgame_setup_validate(&bad_ctrl, &sides2) == REALMRUN_E_INVALID);
        CHECK(realmrun_newgame_setup_apply_seats(&bad_ctrl, &sides2, &applied, &ai_mask) == REALMRUN_E_INVALID);
        CHECK(memcmp(&applied, &snap_seats, sizeof(applied)) == 0 && ai_mask == snap_mask);

        /* 6) PR111 r1 Finding 3 regressions:
         *    - 1-human setup with a controller sets hotseat_mode = 0 (while >=2
         *      humans sets hotseat_mode = 1),
         *    - session-attached out_seats is rejected atomically. */
        realmrun_newgame_setup setup_1h_pad = setup2;
        setup_1h_pad.controller[0] = 0; /* controller instance 0 on the single human slot */
        realmrun_seats seats_1h_pad;
        realmrun_seats_init(&seats_1h_pad, 8);
        unsigned mask_1h_pad = 0;
        CHECK(realmrun_newgame_setup_apply_seats(&setup_1h_pad, &sides2, &seats_1h_pad, &mask_1h_pad) == REALMRUN_OK);
        CHECK(realmrun_seats_invariants_ok(&seats_1h_pad) == 1);
        CHECK(seats_1h_pad.hotseat_mode == 0);
        CHECK(seats_1h_pad.sides[0].type == REALMRUN_SIDE_HUMAN &&
              seats_1h_pad.sides[0].dev_kind == REALMRUN_DEV_CONTROLLER &&
              seats_1h_pad.sides[0].instance == 0);

        realmrun_newgame_setup setup_2h_pad = setup2;
        setup_2h_pad.controller[0] = 0;
        CHECK(realmrun_newgame_setup_set_slot(&setup_2h_pad, 1, REALMRUN_SLOT_HUMAN) == REALMRUN_OK);
        CHECK(realmrun_newgame_setup_apply_seats(&setup_2h_pad, &sides2, &seats_1h_pad, &mask_1h_pad) == REALMRUN_OK);
        CHECK(seats_1h_pad.hotseat_mode == 1);

        realmrun_seats attached_seats = applied;
        attached_seats.sides[0].type = REALMRUN_SIDE_UNUSED;
        attached_seats.sides[0].eliminated = 0;
        attached_seats.sides[0].player = 0;
        attached_seats.sides[0].dev_kind = REALMRUN_DEV_NONE;
        attached_seats.sides[0].instance = REALMRUN_INSTANCE_NONE;
        attached_seats.sides[0].player_name[0] = '\0';
        attached_seats.active = 1;
        attached_seats.phase = REALMRUN_HOTSEAT_PHASE_BANNER;
        attached_seats.banner_up = 1;
        attached_seats.sprites_hidden = 1;
        attached_seats.stack_palette_hidden = 1;
        attached_seats.session_attached = 1;
        CHECK(realmrun_seats_invariants_ok(&attached_seats) == 1);
        realmrun_seats snap_attached = attached_seats;
        unsigned snap_attached_mask = 0x55u;
        unsigned test_attached_mask = snap_attached_mask;
        CHECK(realmrun_newgame_setup_apply_seats(&setup2, &sides2, &attached_seats, &test_attached_mask) == REALMRUN_E_INVALID);
        CHECK(memcmp(&attached_seats, &snap_attached, sizeof(attached_seats)) == 0);
        CHECK(test_attached_mask == snap_attached_mask);

        /* 7) PR111 r2 Finding 1: realmrun_newgame_setup_apply_seats sets
         *    explicit slot_indexed == 1 and setup_ai_levels == 1 markers
         *    (whereas realmrun_seats_init leaves both 0), including when
         *    slot 0 is REALMRUN_SLOT_OFF. */
        realmrun_seats fresh_init;
        realmrun_seats_init(&fresh_init, 8);
        CHECK(fresh_init.slot_indexed == 0);
        CHECK(fresh_init.setup_ai_levels == 0);
        CHECK(applied.slot_indexed == 1);
        CHECK(applied.setup_ai_levels == 1);
    }

    TEST_EXIT();
}
