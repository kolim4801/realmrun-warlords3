/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_NET_MP_H
#define REALMRUN_NET_MP_H

#include <stddef.h>
#include <stdint.h>

#include "error.h"
#include "savegame.h"

/* Pure-C11 TCP/IP LAN multiplayer transport for realmrun (Phase 4).
 *
 * Wire framing ("RRM1", 44-byte header, little-endian + SHA-256 payload guard):
 *   +0   char[4]   magic "RRM1"
 *   +4   u8        msg type (REALMRUN_NET_MSG_*)
 *   +5   u8        flags (e.g. side index or delivery hint)
 *   +6   u16 LE    seq
 *   +8   u32 LE    payload length (<= REALMRUN_SAVEGAME_MAX_BYTES)
 *   +12  u8[32]    SHA-256 digest of payload[0..len)
 *   +44  u8[len]   payload bytes
 *
 * Non-blocking sockets + poll()-driven I/O; zero SDL dependencies. */

#define REALMRUN_NET_DEFAULT_PORT 7733
#define REALMRUN_NET_MAX_PEERS    6
#define REALMRUN_NET_NAME_MAX     32
#define REALMRUN_NET_HEADER_BYTES 44u
#define REALMRUN_NET_DISCOVERY_PORT 7734
#define REALMRUN_NET_MAX_LAN_HOSTS 8

typedef enum {
    REALMRUN_NET_NONE   = 0,
    REALMRUN_NET_HOST   = 1,
    REALMRUN_NET_CLIENT = 2
} realmrun_net_mode;

typedef enum {
    REALMRUN_NET_MSG_HELLO      = 1,
    REALMRUN_NET_MSG_WELCOME    = 2,
    REALMRUN_NET_MSG_SYNC_STATE = 3,
    REALMRUN_NET_MSG_TURN_DONE  = 4,
    REALMRUN_NET_MSG_CHAT       = 5,
    REALMRUN_NET_MSG_PING       = 6,
    REALMRUN_NET_MSG_PONG       = 7,
    REALMRUN_NET_MSG_BYE        = 8
} realmrun_net_msg_type;

typedef struct realmrun_net_tx {
    uint8_t *data;
    size_t   len;
    size_t   sent;
    struct realmrun_net_tx *next;
} realmrun_net_tx;

#ifdef _WIN32
typedef uintptr_t realmrun_net_socket;
#else
typedef int realmrun_net_socket;
#endif

typedef struct {
    char host[64];
    uint16_t port;
    char host_name[REALMRUN_NET_NAME_MAX];
    char scenario[64];
    uint8_t player_count;
    uint8_t max_players;
    uint32_t last_seen_ms;
} realmrun_net_lan_host;

typedef struct {
    realmrun_net_socket fd;
    int is_host;
    uint16_t game_port;
    uint16_t discovery_port;
    uint16_t bound_port;
    uint32_t last_beacon_ms;
    char host_name[REALMRUN_NET_NAME_MAX];
    char scenario[64];
    uint8_t player_count;
    uint8_t max_players;
    realmrun_net_lan_host hosts[REALMRUN_NET_MAX_LAN_HOSTS];
    int host_count;
} realmrun_net_lan_discovery;

void realmrun_net_lan_discovery_init(realmrun_net_lan_discovery *d);
realmrun_err realmrun_net_lan_discovery_start_host(
    realmrun_net_lan_discovery *d, uint16_t game_port, const char *host_name,
    const char *scenario, uint8_t player_count, uint8_t max_players,
    uint16_t discovery_port);
realmrun_err realmrun_net_lan_discovery_start_browser(
    realmrun_net_lan_discovery *d, uint16_t discovery_port);
/* Bind an ephemeral port and store it in discovery_port. */
realmrun_err realmrun_net_lan_discovery_start_browser_any(realmrun_net_lan_discovery *d);
void realmrun_net_lan_discovery_update_host(
    realmrun_net_lan_discovery *d, const char *scenario, uint8_t player_count,
    uint8_t max_players);
void realmrun_net_lan_discovery_tick(realmrun_net_lan_discovery *d, uint32_t now_ms);
void realmrun_net_lan_discovery_close(realmrun_net_lan_discovery *d);

typedef struct {
    realmrun_net_socket fd;
    int      active;
    int      joined;
    uint8_t  side;
    uint8_t  pending_bye;
    uint8_t  pending_bye_side;
    uint32_t session_token;
    char     name[REALMRUN_NET_NAME_MAX];

    uint8_t  rx_hdr[REALMRUN_NET_HEADER_BYTES];
    size_t   rx_hdr_got;
    uint8_t *rx_body;
    size_t   rx_body_len;
    size_t   rx_body_got;
    uint8_t  rx_sha256[32];
    uint8_t  rx_type;
    uint8_t  rx_flags;
    uint16_t rx_seq;

    realmrun_net_tx *tx_head;
    realmrun_net_tx *tx_tail;
} realmrun_net_peer;

typedef struct {
    int      peer_index;
    uint8_t  type;
    uint8_t  flags;
    uint16_t seq;
    uint8_t *payload; /* caller owns; release via realmrun_net_mp_event_free() */
    size_t   len;
} realmrun_net_event;

typedef struct {
    uint32_t token;
    uint8_t side;
    int active;
    char name[REALMRUN_NET_NAME_MAX];
} realmrun_net_reserved_side;

typedef struct {
    realmrun_net_mode mode;
    realmrun_net_socket listen_fd;
    uint16_t          bound_port;
    uint16_t          next_seq;
    uint8_t           local_side;
    int               connected;
    uint32_t          session_token;
    char              local_name[REALMRUN_NET_NAME_MAX];
    realmrun_net_peer peers[REALMRUN_NET_MAX_PEERS];
    realmrun_net_reserved_side reserved[REALMRUN_NET_MAX_PEERS];
} realmrun_net_mp;

void realmrun_net_mp_init(realmrun_net_mp *net);

/* Start hosting on `port` (0 binds an ephemeral port stored in net->bound_port). */
realmrun_err realmrun_net_mp_host_start(realmrun_net_mp *net, uint16_t port,
                                        const char *player_name);

/* Connect to `host`:`port` and queue an initial HELLO carrying `player_name`. */
realmrun_err realmrun_net_mp_join_start(realmrun_net_mp *net, const char *host,
                                        uint16_t port, const char *player_name);
realmrun_err realmrun_net_mp_join_start_with_token(
    realmrun_net_mp *net, const char *host, uint16_t port, const char *player_name,
    uint32_t session_token);

/* Flush pending TX queues, accept incoming peers (host), and read at most one
 * complete validated message into *out_ev. Returns >0 if *out_ev is populated,
 * 0 if no complete frame is ready yet, <0 on invalid args / fatal state. */
int realmrun_net_mp_poll(realmrun_net_mp *net, int timeout_ms,
                         realmrun_net_event *out_ev);

/* Queue a framed message to `peer_index` (0..REALMRUN_NET_MAX_PEERS-1, or -1 to
 * broadcast to all active peers). Flushes non-blocking immediately when writable. */
realmrun_err realmrun_net_mp_send(realmrun_net_mp *net, int peer_index,
                                  uint8_t type, uint8_t flags,
                                  const void *payload, size_t len);

realmrun_err realmrun_net_mp_send_state(realmrun_net_mp *net, int peer_index,
                                        uint8_t active_side,
                                        const uint8_t *rrsv, size_t len);
realmrun_err realmrun_net_mp_send_turn_done(realmrun_net_mp *net, int peer_index,
                                            uint8_t side, const uint8_t *rrsv,
                                            size_t len);
realmrun_err realmrun_net_mp_send_chat(realmrun_net_mp *net, int peer_index,
                                       const char *text);
realmrun_err realmrun_net_mp_send_ping(realmrun_net_mp *net, int peer_index);

void realmrun_net_mp_event_free(realmrun_net_event *ev);
void realmrun_net_mp_close(realmrun_net_mp *net);

/* Count active connected peers. */
int realmrun_net_mp_peer_count(const realmrun_net_mp *net);

#endif
