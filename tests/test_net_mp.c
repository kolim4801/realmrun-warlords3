/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Loopback TCP/IP LAN multiplayer tests for src/core/net_mp (Phase 4). */
#ifdef _WIN32
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#define test_socket_close closesocket
#define TEST_INVALID_SOCKET INVALID_SOCKET
#else
#define _POSIX_C_SOURCE 200809L
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#define test_socket_close close
#define TEST_INVALID_SOCKET (-1)
#endif
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/core/net_mp.h"
#include "test_util.h"

static void sleep_10_ms(void)
{
#ifdef _WIN32
    Sleep(10);
#else
    const struct timespec delay = {0, 10000000L};
    nanosleep(&delay, NULL);
#endif
}

static int pump_until_event(realmrun_net_mp *primary, realmrun_net_mp *other,
                            uint8_t want_type, realmrun_net_event *out_ev)
{
    for (int step = 0; step < 80; step++) {
        realmrun_net_event e;
        if (realmrun_net_mp_poll(primary, 5, &e) > 0) {
            if (e.type == want_type) {
                *out_ev = e;
                return 1;
            }
            realmrun_net_mp_event_free(&e);
        }
        if (other) {
            realmrun_net_event oe;
            if (realmrun_net_mp_poll(other, 5, &oe) > 0)
                realmrun_net_mp_event_free(&oe);
        }
    }
    return 0;
}

static void test_host_client_loopback(void)
{
    realmrun_net_mp host, client;
    realmrun_net_mp_init(&host);
    realmrun_net_mp_init(&client);

    CHECK(realmrun_net_mp_host_start(&host, 0, "HostPlayer") == REALMRUN_OK);
    CHECK(host.bound_port > 0);

    CHECK(realmrun_net_mp_join_start(&client, "127.0.0.1", host.bound_port,
                                     "ClientPlayer") == REALMRUN_OK);

    realmrun_net_event ev;
    CHECK(pump_until_event(&host, &client, REALMRUN_NET_MSG_HELLO, &ev) == 1);
    if (ev.type == REALMRUN_NET_MSG_HELLO) {
        CHECK(ev.payload && strcmp((const char *)ev.payload, "ClientPlayer") == 0);
        CHECK(realmrun_net_mp_peer_count(&host) == 1);
        CHECK(host.peers[0].side == 2);
    }
    realmrun_net_mp_event_free(&ev);

    CHECK(pump_until_event(&client, &host, REALMRUN_NET_MSG_WELCOME, &ev) == 1);
    if (ev.type == REALMRUN_NET_MSG_WELCOME) {
        CHECK(client.local_side == 2);
        CHECK(ev.len >= 1 && ev.payload && ev.payload[0] == 2);
    }
    realmrun_net_mp_event_free(&ev);

    /* Host sends an RRSV-shaped SYNC_STATE payload; verify SHA-256 and bytes */
    uint8_t state[256];
    memcpy(state, "RRSV", 4);
    for (size_t i = 4; i < sizeof(state); i++)
        state[i] = (uint8_t)((i * 37u) ^ 0x5Au);

    CHECK(realmrun_net_mp_send_state(&host, -1, 1, state, sizeof(state)) == REALMRUN_OK);
    CHECK(pump_until_event(&client, &host, REALMRUN_NET_MSG_SYNC_STATE, &ev) == 1);
    CHECK(ev.len == sizeof(state));
    CHECK(ev.flags == 1);
    if (ev.payload && ev.len == sizeof(state))
        CHECK(memcmp(ev.payload, state, sizeof(state)) == 0);
    realmrun_net_mp_event_free(&ev);

    /* Client sends TURN_DONE back to host */
    state[10] ^= 0x11u;
    CHECK(realmrun_net_mp_send_turn_done(&client, 0, 2, state, sizeof(state)) == REALMRUN_OK);
    CHECK(pump_until_event(&host, &client, REALMRUN_NET_MSG_TURN_DONE, &ev) == 1);
    CHECK(ev.len == sizeof(state) && ev.flags == 2);
    if (ev.payload && ev.len == sizeof(state))
        CHECK(memcmp(ev.payload, state, sizeof(state)) == 0);
    realmrun_net_mp_event_free(&ev);

    /* CHAT and PING -> PONG */
    CHECK(realmrun_net_mp_send_chat(&host, 0, "Ready for Turn 2!") == REALMRUN_OK);
    CHECK(pump_until_event(&client, &host, REALMRUN_NET_MSG_CHAT, &ev) == 1);
    CHECK(ev.payload && strcmp((const char *)ev.payload, "Ready for Turn 2!") == 0);
    realmrun_net_mp_event_free(&ev);

    CHECK(realmrun_net_mp_send_ping(&client, 0) == REALMRUN_OK);
    /* Host auto-replies PONG inside poll, so pump both sides until client sees PONG */
    for (int step = 0; step < 60; step++) {
        realmrun_net_event he;
        if (realmrun_net_mp_poll(&host, 5, &he) > 0)
            realmrun_net_mp_event_free(&he);
        if (realmrun_net_mp_poll(&client, 5, &ev) > 0) {
            if (ev.type == REALMRUN_NET_MSG_PONG) break;
            realmrun_net_mp_event_free(&ev);
        }
    }
    CHECK(ev.type == REALMRUN_NET_MSG_PONG);
    realmrun_net_mp_event_free(&ev);

    /* Client disconnect sends BYE cleanly */
    realmrun_net_mp_close(&client);
    CHECK(pump_until_event(&host, NULL, REALMRUN_NET_MSG_BYE, &ev) == 1);
    realmrun_net_mp_event_free(&ev);
    CHECK(realmrun_net_mp_peer_count(&host) == 0);

    realmrun_net_mp_close(&host);
}

static void test_corrupt_sha256_rejected(void)
{
    realmrun_net_mp host;
    realmrun_net_mp_init(&host);
    CHECK(realmrun_net_mp_host_start(&host, 0, "HostSec") == REALMRUN_OK);

    realmrun_net_socket raw = socket(AF_INET, SOCK_STREAM, 0);
    CHECK(raw != TEST_INVALID_SOCKET);
    if (raw != TEST_INVALID_SOCKET) {
        struct sockaddr_in sa;
        memset(&sa, 0, sizeof(sa));
        sa.sin_family = AF_INET;
        sa.sin_port = htons(host.bound_port);
        inet_pton(AF_INET, "127.0.0.1", &sa.sin_addr);
        CHECK(connect(raw, (struct sockaddr *)&sa, sizeof(sa)) == 0);

        /* Valid RRM1 header with 4-byte payload, but zeroed (bad) SHA-256 */
        uint8_t frame[REALMRUN_NET_HEADER_BYTES + 4];
        memset(frame, 0, sizeof(frame));
        memcpy(frame, "RRM1", 4);
        frame[4] = REALMRUN_NET_MSG_CHAT;
        frame[8] = 4; /* len = 4 LE */
        memcpy(frame + REALMRUN_NET_HEADER_BYTES, "HACK", 4);
        CHECK(send(raw, (const char *)frame, sizeof(frame), 0) == (int)sizeof(frame));

        for (int step = 0; step < 30; step++) {
            realmrun_net_event ev;
            int pr = realmrun_net_mp_poll(&host, 5, &ev);
            CHECK(pr <= 0); /* corrupted frame must NEVER surface as valid */
            if (pr > 0) realmrun_net_mp_event_free(&ev);
        }
        CHECK(realmrun_net_mp_peer_count(&host) == 0);
        test_socket_close(raw);
    }
    realmrun_net_mp_close(&host);
}

static void test_three_peers_and_abrupt_disconnect(void)
{
    CHECK(REALMRUN_NET_MAX_PEERS == 6);

    realmrun_net_mp host, c1, c2;
    realmrun_net_mp_init(&host);
    realmrun_net_mp_init(&c1);
    realmrun_net_mp_init(&c2);

    CHECK(realmrun_net_mp_host_start(&host, 0, "Host3P") == REALMRUN_OK);
    CHECK(realmrun_net_mp_join_start(&c1, "127.0.0.1", host.bound_port, "Player2") == REALMRUN_OK);
    realmrun_net_event ev;
    CHECK(pump_until_event(&host, &c1, REALMRUN_NET_MSG_HELLO, &ev) == 1);
    realmrun_net_mp_event_free(&ev);
    CHECK(pump_until_event(&c1, &host, REALMRUN_NET_MSG_WELCOME, &ev) == 1);
    CHECK(c1.local_side == 2);
    realmrun_net_mp_event_free(&ev);

    CHECK(realmrun_net_mp_join_start(&c2, "127.0.0.1", host.bound_port, "Player3") == REALMRUN_OK);
    CHECK(pump_until_event(&host, &c2, REALMRUN_NET_MSG_HELLO, &ev) == 1);
    realmrun_net_mp_event_free(&ev);
    CHECK(pump_until_event(&c2, &host, REALMRUN_NET_MSG_WELCOME, &ev) == 1);
    CHECK(c2.local_side == 3);
    realmrun_net_mp_event_free(&ev);
    CHECK(realmrun_net_mp_peer_count(&host) == 2);

    /* c1 sends TURN_DONE; Host relays to c2 */
    uint8_t state[64];
    memset(state, 0x3C, sizeof(state));
    memcpy(state, "RRSV", 4);
    CHECK(realmrun_net_mp_send_turn_done(&c1, 0, 2, state, sizeof(state)) == REALMRUN_OK);
    CHECK(pump_until_event(&host, &c1, REALMRUN_NET_MSG_TURN_DONE, &ev) == 1);
    for (int pi = 0; pi < REALMRUN_NET_MAX_PEERS; pi++) {
        if (pi != ev.peer_index && host.peers[pi].active)
            CHECK(realmrun_net_mp_send_state(&host, pi, 3, ev.payload, ev.len) == REALMRUN_OK);
    }
    realmrun_net_mp_event_free(&ev);
    CHECK(pump_until_event(&c2, &host, REALMRUN_NET_MSG_SYNC_STATE, &ev) == 1);
    CHECK(ev.len == sizeof(state) && memcmp(ev.payload, state, sizeof(state)) == 0);
    realmrun_net_mp_event_free(&ev);

    /* Abrupt close on c2 without MSG_BYE must surface BYE on Host */
    test_socket_close(c2.peers[0].fd);
    c2.peers[0].fd = TEST_INVALID_SOCKET;
    c2.peers[0].active = 0;
    CHECK(pump_until_event(&host, NULL, REALMRUN_NET_MSG_BYE, &ev) == 1);
    CHECK(ev.peer_index == 1);
    realmrun_net_mp_event_free(&ev);
    CHECK(realmrun_net_mp_peer_count(&host) == 1);

    /* Abrupt close on Host peer 0 must surface BYE and clear c1.connected */
    test_socket_close(host.peers[0].fd);
    host.peers[0].fd = TEST_INVALID_SOCKET;
    host.peers[0].active = 0;
    CHECK(pump_until_event(&c1, NULL, REALMRUN_NET_MSG_BYE, &ev) == 1);
    realmrun_net_mp_event_free(&ev);
    CHECK(c1.connected == 0);

    realmrun_net_mp_close(&c1);
    realmrun_net_mp_close(&c2);
    realmrun_net_mp_close(&host);
}

#ifndef _WIN32
static void test_broadcast_survives_send_failure(void)
{
    realmrun_net_mp host, client;
    realmrun_net_mp_init(&host);
    realmrun_net_mp_init(&client);
    host.mode = REALMRUN_NET_HOST;
    client.mode = REALMRUN_NET_CLIENT;

    int failed[2], healthy[2];
    int rc = socketpair(AF_UNIX, SOCK_STREAM, 0, failed);
    CHECK(rc == 0);
    if (rc != 0) return;
    rc = socketpair(AF_UNIX, SOCK_STREAM, 0, healthy);
    CHECK(rc == 0);
    if (rc != 0) {
        close(failed[0]);
        close(failed[1]);
        return;
    }
    int nonblocking = fcntl(healthy[0], F_SETFL, O_NONBLOCK) == 0 &&
                      fcntl(healthy[1], F_SETFL, O_NONBLOCK) == 0;
    CHECK(nonblocking);
    if (!nonblocking) {
        close(failed[0]);
        close(failed[1]);
        close(healthy[0]);
        close(healthy[1]);
        return;
    }

    host.peers[0].fd = failed[0];
    host.peers[0].active = host.peers[0].joined = 1;
    host.peers[0].side = 2;
    host.peers[1].fd = healthy[0];
    host.peers[1].active = host.peers[1].joined = 1;
    host.peers[1].side = 3;
    client.peers[0].fd = healthy[1];
    client.peers[0].active = client.peers[0].joined = 1;
    close(failed[1]);

    static const char message[] = "Still connected";
    CHECK(realmrun_net_mp_send(&host, -1, REALMRUN_NET_MSG_CHAT, 1,
                               message, sizeof(message) - 1) == REALMRUN_OK);
    CHECK(realmrun_net_mp_poll(&host, 0, NULL) == 0);
    realmrun_net_event ev = {0};
    CHECK(realmrun_net_mp_poll(&host, 0, &ev) == 1);
    CHECK(ev.type == REALMRUN_NET_MSG_BYE && ev.peer_index == 0 && ev.flags == 2);
    realmrun_net_mp_event_free(&ev);
    CHECK(realmrun_net_mp_poll(&host, 0, &ev) == 0);
    realmrun_net_mp_event_free(&ev);

    CHECK(realmrun_net_mp_poll(&client, 0, &ev) == 1);
    CHECK(ev.type == REALMRUN_NET_MSG_CHAT && ev.len == sizeof(message) - 1 &&
          ev.payload && memcmp(ev.payload, message, sizeof(message) - 1) == 0);
    realmrun_net_mp_event_free(&ev);
    realmrun_net_mp_close(&host);
    realmrun_net_mp_close(&client);
}
#endif

static void test_lan_discovery(void)
{
    realmrun_net_lan_discovery browser, host;
    realmrun_net_lan_discovery_init(&browser);
    realmrun_net_lan_discovery_init(&host);

    CHECK(realmrun_net_lan_discovery_start_browser_any(&browser) == REALMRUN_OK);
    CHECK(browser.discovery_port != 0);
    CHECK(browser.bound_port == browser.discovery_port);
    CHECK(realmrun_net_lan_discovery_start_host(
        &host, 27733, "LAN host", "The Garden", 2, 6, browser.discovery_port) == REALMRUN_OK);

    const uint32_t now_ms = 100;
    for (int attempt = 0; attempt < 100; attempt++) {
        realmrun_net_lan_discovery_tick(&host, now_ms);
        realmrun_net_lan_discovery_tick(&browser, now_ms);
        int found = 0;
        for (int i = 0; i < browser.host_count; i++)
            if (strcmp(browser.hosts[i].host, "127.0.0.1") == 0) found = 1;
        if (found) break;
        sleep_10_ms();
    }
    for (int i = 0; i < 5; i++) {
        sleep_10_ms();
        realmrun_net_lan_discovery_tick(&host, now_ms);
        realmrun_net_lan_discovery_tick(&browser, now_ms);
    }
    int found_loopback = 0;
    for (int i = 0; i < browser.host_count; i++) {
        const realmrun_net_lan_host *entry = &browser.hosts[i];
        if (strcmp(entry->host, "127.0.0.1") != 0) continue;
        found_loopback++;
        CHECK(entry->port == 27733);
        CHECK(strcmp(entry->host_name, "LAN host") == 0);
        CHECK(strcmp(entry->scenario, "The Garden") == 0);
        CHECK(entry->player_count == 2 && entry->max_players == 6);
        CHECK(entry->last_seen_ms == now_ms);
    }
    CHECK(found_loopback == 1);
    realmrun_net_lan_discovery_close(&host);
    for (int i = 0; i < 5; i++) {
        sleep_10_ms();
        realmrun_net_lan_discovery_tick(&browser, now_ms);
    }
    realmrun_net_lan_discovery_tick(&browser, now_ms + 6000);
    CHECK(browser.host_count == 0);
    realmrun_net_lan_discovery_tick(&browser, now_ms + 12000);
    CHECK(browser.host_count == 0);

    realmrun_net_lan_discovery_close(&browser);
}

static void test_token_reconnect(void)
{
    realmrun_net_mp host, returning, newcomer;
    realmrun_net_mp_init(&host);
    realmrun_net_mp_init(&returning);
    realmrun_net_mp_init(&newcomer);
    const uint32_t token = UINT32_C(0xa1b2c3d4);
    realmrun_net_event ev = {0};

    CHECK(realmrun_net_mp_host_start(&host, 0, "Host") == REALMRUN_OK);
    CHECK(realmrun_net_mp_join_start_with_token(
        &returning, "127.0.0.1", host.bound_port, "Returning", token) == REALMRUN_OK);
    CHECK(returning.session_token == token);
    CHECK(pump_until_event(&host, &returning, REALMRUN_NET_MSG_HELLO, &ev) == 1);
    uint8_t original_side = ev.flags;
    CHECK(original_side == 2);
    realmrun_net_mp_event_free(&ev);

    realmrun_net_mp_close(&returning);
    CHECK(pump_until_event(&host, NULL, REALMRUN_NET_MSG_BYE, &ev) == 1);
    realmrun_net_mp_event_free(&ev);
    CHECK(realmrun_net_mp_peer_count(&host) == 0);

    CHECK(realmrun_net_mp_join_start(
        &newcomer, "127.0.0.1", host.bound_port, "Newcomer") == REALMRUN_OK);
    CHECK(pump_until_event(&host, &newcomer, REALMRUN_NET_MSG_HELLO, &ev) == 1);
    CHECK(ev.flags == 3);
    realmrun_net_mp_event_free(&ev);

    CHECK(realmrun_net_mp_join_start_with_token(
        &returning, "127.0.0.1", host.bound_port, "Returned", token) == REALMRUN_OK);
    CHECK(pump_until_event(&host, &returning, REALMRUN_NET_MSG_HELLO, &ev) == 1);
    CHECK(ev.flags == original_side);
    if (ev.type == REALMRUN_NET_MSG_HELLO) {
        CHECK(host.peers[ev.peer_index].side == original_side);
        CHECK(host.peers[ev.peer_index].session_token == token);
        CHECK(strcmp(host.peers[ev.peer_index].name, "Returned") == 0);
    }
    realmrun_net_mp_event_free(&ev);
    CHECK(pump_until_event(&returning, &host, REALMRUN_NET_MSG_WELCOME, &ev) == 1);
    CHECK(returning.local_side == original_side);
    realmrun_net_mp_event_free(&ev);

    realmrun_net_mp_close(&newcomer);
    realmrun_net_mp_close(&returning);
    realmrun_net_mp_close(&host);
}

int main(void)
{
    test_host_client_loopback();
    test_corrupt_sha256_rejected();
    test_three_peers_and_abrupt_disconnect();
#ifndef _WIN32
    test_broadcast_survives_send_failure();
#endif
    test_lan_discovery();
    test_token_reconnect();
    TEST_EXIT();
}
