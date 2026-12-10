/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Pure-C11 TCP/IP LAN multiplayer transport (see net_mp.h). */
#ifdef _WIN32
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0600 /* WSAPoll and InitOnceExecuteOnce */
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#else
#define _POSIX_C_SOURCE 200809L
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>
#endif

#include "net_mp.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sha256.h"

#ifndef INADDR_BROADCAST
#define INADDR_BROADCAST 0xFFFFFFFFu
#endif

#ifdef _WIN32
typedef WSAPOLLFD net_pollfd;
typedef ULONG net_nfds;
typedef int net_socklen;
typedef int net_io_result;

#define NET_INVALID_SOCKET INVALID_SOCKET
#define socket_close closesocket
#define socket_poll WSAPoll

static BOOL CALLBACK winsock_init_once(PINIT_ONCE once, PVOID param, PVOID *context)
{
    (void)once;
    (void)param;
    (void)context;
    WSADATA wsa;
    return WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
}

static int winsock_startup(void)
{
    static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
    return InitOnceExecuteOnce(&once, winsock_init_once, NULL, NULL);
}

static int socket_valid(realmrun_net_socket fd)
{
    return fd != NET_INVALID_SOCKET;
}

static int socket_connect_pending(void)
{
    int err = WSAGetLastError();
    return err == WSAEWOULDBLOCK || err == WSAEINPROGRESS;
}

static int socket_interrupted(void)
{
    return WSAGetLastError() == WSAEINTR;
}

static int socket_io_retry(void)
{
    int err = WSAGetLastError();
    return err == WSAEWOULDBLOCK || err == WSAEINPROGRESS || err == WSAEINTR;
}

#else
typedef struct pollfd net_pollfd;
typedef nfds_t net_nfds;
typedef socklen_t net_socklen;
typedef ssize_t net_io_result;

#define NET_INVALID_SOCKET (-1)
#define socket_close close
#define socket_poll poll

static int socket_valid(realmrun_net_socket fd)
{
    return fd >= 0;
}

static int socket_connect_pending(void)
{
    return errno == EINPROGRESS;
}

static int socket_interrupted(void)
{
    return errno == EINTR;
}

static int socket_io_retry(void)
{
    return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
}
#endif

/* I/O lengths are bounded by the maximum frame size, which fits in int. */
static net_io_result socket_send(realmrun_net_socket fd, const void *buf, size_t len)
{
#ifdef _WIN32
    return send(fd, buf, (int)len, 0);
#else
    return send(fd, buf, len, MSG_NOSIGNAL);
#endif
}

static net_io_result socket_recv(realmrun_net_socket fd, void *buf, size_t len)
{
#ifdef _WIN32
    return recv(fd, buf, (int)len, 0);
#else
    return recv(fd, buf, len, 0);
#endif
}

static const uint8_t k_rrm_magic[4] = { 'R', 'R', 'M', '1' };

static void w16_le(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static uint16_t r16_le(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static void w32_le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static uint32_t r32_le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int set_nonblock(realmrun_net_socket fd)
{
#ifdef _WIN32
    u_long mode = 1;
    if (ioctlsocket(fd, (long)FIONBIO, &mode) != 0)
        return -1;
#else
    int fl = fcntl(fd, F_GETFL, 0);
    if (fl < 0 || fcntl(fd, F_SETFL, fl | O_NONBLOCK) != 0)
        return -1;
#endif
    return 0;
}

static int set_nonblock_and_nodelay(realmrun_net_socket fd)
{
    if (set_nonblock(fd) != 0) return -1;
    int one = 1;
    (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, (const void *)&one, sizeof(one));
    return 0;
}

static void peer_reset(realmrun_net_peer *p)
{
    if (!p) return;
    if (socket_valid(p->fd)) {
        socket_close(p->fd);
    }
    free(p->rx_body);
    realmrun_net_tx *cur = p->tx_head;
    while (cur) {
        realmrun_net_tx *nxt = cur->next;
        free(cur->data);
        free(cur);
        cur = nxt;
    }
    memset(p, 0, sizeof(*p));
    p->fd = NET_INVALID_SOCKET;
}

static void peer_fail_reset(realmrun_net_mp *net, int idx)
{
    realmrun_net_peer *p = &net->peers[idx];
    int was_joined = p->joined || (net->mode == REALMRUN_NET_CLIENT && net->connected);
    uint8_t prev_side = p->side;
    peer_reset(p);
    if (net->mode == REALMRUN_NET_CLIENT) net->connected = 0;
    if (was_joined) {
        p->pending_bye = 1;
        p->pending_bye_side = prev_side;
    }
}

static void copy_name(char *dst, size_t cap, const char *src, const char *fallback)
{
    const char *s = (src && src[0]) ? src : fallback;
    snprintf(dst, cap, "%s", s);
}

enum { LAN_BEACON_BYTES = 104 };

void realmrun_net_lan_discovery_init(realmrun_net_lan_discovery *d)
{
    if (!d) return;
    memset(d, 0, sizeof(*d));
    d->fd = NET_INVALID_SOCKET;
}

void realmrun_net_lan_discovery_close(realmrun_net_lan_discovery *d)
{
    if (!d) return;
    if (socket_valid(d->fd)) socket_close(d->fd);
    realmrun_net_lan_discovery_init(d);
}

static realmrun_err lan_open(realmrun_net_lan_discovery *d, int option)
{
    realmrun_net_lan_discovery_close(d);
#ifdef _WIN32
    if (!winsock_startup()) return REALMRUN_E_IO;
#endif
    d->fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (!socket_valid(d->fd)) return REALMRUN_E_IO;
    int one = 1;
    if (setsockopt(d->fd, SOL_SOCKET, option, (const void *)&one, sizeof(one)) != 0 ||
        set_nonblock(d->fd) != 0) {
        realmrun_net_lan_discovery_close(d);
        return REALMRUN_E_IO;
    }
    return REALMRUN_OK;
}

void realmrun_net_lan_discovery_update_host(
    realmrun_net_lan_discovery *d, const char *scenario, uint8_t player_count,
    uint8_t max_players)
{
    if (!d || !d->is_host) return;
    if (scenario != d->scenario)
        copy_name(d->scenario, sizeof(d->scenario), scenario, "");
    d->player_count = player_count;
    d->max_players = max_players;
}

realmrun_err realmrun_net_lan_discovery_start_host(
    realmrun_net_lan_discovery *d, uint16_t game_port, const char *host_name,
    const char *scenario, uint8_t player_count, uint8_t max_players,
    uint16_t discovery_port)
{
    if (!d || !game_port) return REALMRUN_E_INVALID;
    realmrun_err err = lan_open(d, SO_BROADCAST);
    if (err != REALMRUN_OK) return err;
    d->is_host = 1;
    d->game_port = game_port;
    d->discovery_port = discovery_port ? discovery_port : REALMRUN_NET_DISCOVERY_PORT;
    copy_name(d->host_name, sizeof(d->host_name), host_name, "Host");
    realmrun_net_lan_discovery_update_host(d, scenario, player_count, max_players);
    return REALMRUN_OK;
}

static realmrun_err lan_start_browser(realmrun_net_lan_discovery *d, uint16_t port)
{
    if (!d) return REALMRUN_E_INVALID;
    realmrun_err err = lan_open(d, SO_REUSEADDR);
    if (err != REALMRUN_OK) return err;
    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(port);
    net_socklen len = sizeof(addr);
    if (bind(d->fd, (struct sockaddr *)&addr, len) != 0 ||
        getsockname(d->fd, (struct sockaddr *)&addr, &len) != 0) {
        realmrun_net_lan_discovery_close(d);
        return REALMRUN_E_IO;
    }
    d->bound_port = ntohs(addr.sin_port);
    d->discovery_port = d->bound_port;
    return REALMRUN_OK;
}

realmrun_err realmrun_net_lan_discovery_start_browser(
    realmrun_net_lan_discovery *d, uint16_t discovery_port)
{
    return lan_start_browser(d, discovery_port ? discovery_port : REALMRUN_NET_DISCOVERY_PORT);
}

realmrun_err realmrun_net_lan_discovery_start_browser_any(realmrun_net_lan_discovery *d)
{
    return lan_start_browser(d, 0);
}

static void lan_send_beacon(realmrun_net_lan_discovery *d)
{
    char packet[LAN_BEACON_BYTES] = "RRL1";
    w16_le((uint8_t *)packet + 4, d->game_port);
    packet[6] = (char)d->player_count;
    packet[7] = (char)d->max_players;
    memcpy(packet + 8, d->host_name, strlen(d->host_name));
    memcpy(packet + 40, d->scenario, strlen(d->scenario));

    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(d->discovery_port);
    addr.sin_addr.s_addr = htonl(INADDR_BROADCAST);
    (void)sendto(d->fd, packet, sizeof(packet), 0,
                 (struct sockaddr *)&addr, sizeof(addr));
    addr.sin_addr.s_addr = htonl(0x7F000001u);
    (void)sendto(d->fd, packet, sizeof(packet), 0,
                 (struct sockaddr *)&addr, sizeof(addr));
}

static void lan_receive_beacons(realmrun_net_lan_discovery *d, uint32_t now_ms)
{
    for (int attempt = 0; attempt < 32; attempt++) {
        /* The extra byte lets POSIX detect a truncated oversized datagram. */
        char packet[LAN_BEACON_BYTES + 1];
        struct sockaddr_in sender;
        net_socklen len = sizeof(sender);
        net_io_result n = recvfrom(d->fd, packet, sizeof(packet), 0,
                                   (struct sockaddr *)&sender, &len);
        if (n < 0) {
#ifdef _WIN32
            if (WSAGetLastError() == WSAEMSGSIZE) continue;
#endif
            if (socket_interrupted()) continue;
            break;
        }
        if (n != LAN_BEACON_BYTES || memcmp(packet, "RRL1", 4) != 0)
            continue;

        realmrun_net_lan_host host = {0};
        host.port = r16_le((const uint8_t *)packet + 4);
        if (!host.port || !inet_ntop(AF_INET, &sender.sin_addr, host.host, sizeof(host.host)))
            continue;
        host.player_count = (uint8_t)packet[6];
        host.max_players = (uint8_t)packet[7];
        memcpy(host.host_name, packet + 8, sizeof(host.host_name) - 1);
        memcpy(host.scenario, packet + 40, sizeof(host.scenario) - 1);
        host.last_seen_ms = now_ms;

        int i = 0;
        for (; i < d->host_count; i++) {
            if (d->hosts[i].port == host.port && strcmp(d->hosts[i].host, host.host) == 0)
                break;
        }
        if (i == REALMRUN_NET_MAX_LAN_HOSTS) continue;
        if (i == d->host_count) d->host_count++;
        d->hosts[i] = host;
    }
}

void realmrun_net_lan_discovery_tick(realmrun_net_lan_discovery *d, uint32_t now_ms)
{
    if (!d || !socket_valid(d->fd)) return;
    if (d->is_host) {
        if (!d->last_beacon_ms || (uint32_t)(now_ms - d->last_beacon_ms) >= 1000u) {
            lan_send_beacon(d);
            d->last_beacon_ms = now_ms ? now_ms : 1u;
        }
        return;
    }

    lan_receive_beacons(d, now_ms);
    int kept = 0;
    for (int i = 0; i < d->host_count; i++) {
        if ((uint32_t)(now_ms - d->hosts[i].last_seen_ms) <= 5000u)
            d->hosts[kept++] = d->hosts[i];
    }
    d->host_count = kept;
}

void realmrun_net_mp_init(realmrun_net_mp *net)
{
    if (!net) return;
    memset(net, 0, sizeof(*net));
    net->mode = REALMRUN_NET_NONE;
    net->listen_fd = NET_INVALID_SOCKET;
    net->next_seq = 1;
    for (int i = 0; i < REALMRUN_NET_MAX_PEERS; i++)
        net->peers[i].fd = NET_INVALID_SOCKET;
}

realmrun_err realmrun_net_mp_host_start(realmrun_net_mp *net, uint16_t port,
                                        const char *player_name)
{
    if (!net) return REALMRUN_E_INVALID;
    realmrun_net_mp_close(net);
    realmrun_net_mp_init(net);

#ifdef _WIN32
    if (!winsock_startup()) return REALMRUN_E_IO;
#endif

    realmrun_net_socket lfd = socket(AF_INET, SOCK_STREAM, 0);
    if (!socket_valid(lfd)) return REALMRUN_E_IO;

#ifdef _WIN32
    BOOL one = TRUE;
    if (setsockopt(lfd, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char *)&one, (int)sizeof(one)) != 0) {
        socket_close(lfd);
        return REALMRUN_E_IO;
    }
#else
    int one = 1;
    (void)setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
#endif
    if (set_nonblock_and_nodelay(lfd) != 0) {
        socket_close(lfd);
        return REALMRUN_E_IO;
    }

    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_ANY);
    sa.sin_port = htons(port);
    int bind_result = bind(lfd, (struct sockaddr *)&sa, sizeof(sa));
    if (bind_result != 0 || listen(lfd, REALMRUN_NET_MAX_PEERS) != 0) {
        socket_close(lfd);
        return REALMRUN_E_IO;
    }

    net_socklen sl = sizeof(sa);
    if (getsockname(lfd, (struct sockaddr *)&sa, &sl) == 0)
        net->bound_port = ntohs(sa.sin_port);
    else
        net->bound_port = port;

    net->mode = REALMRUN_NET_HOST;
    net->listen_fd = lfd;
    net->local_side = 1;
    net->connected = 1;
    copy_name(net->local_name, sizeof(net->local_name), player_name, "Host");
    return REALMRUN_OK;
}

static realmrun_err peer_enqueue(realmrun_net_mp *net, realmrun_net_peer *p,
                                 uint8_t type, uint8_t flags,
                                 const void *payload, size_t len)
{
    if (!p || !p->active || !socket_valid(p->fd)) return REALMRUN_E_INVALID;
    if (len > REALMRUN_SAVEGAME_MAX_BYTES) return REALMRUN_E_OVERRUN;
    if (len > 0 && !payload) return REALMRUN_E_INVALID;

    size_t total = REALMRUN_NET_HEADER_BYTES + len;
    uint8_t *buf = malloc(total);
    realmrun_net_tx *node = calloc(1, sizeof(*node));
    if (!buf || !node) {
        free(buf);
        free(node);
        return REALMRUN_E_NOMEM;
    }

    memcpy(buf, k_rrm_magic, 4);
    buf[4] = type;
    buf[5] = flags;
    w16_le(buf + 6, net->next_seq++);
    w32_le(buf + 8, (uint32_t)len);
    realmrun_sha256 digest;
    realmrun_sha256_compute(len ? payload : (const void *)"", len, &digest);
    memcpy(buf + 12, digest.bytes, 32);
    if (len > 0)
        memcpy(buf + REALMRUN_NET_HEADER_BYTES, payload, len);

    node->data = buf;
    node->len = total;
    node->sent = 0;
    if (p->tx_tail) p->tx_tail->next = node;
    else p->tx_head = node;
    p->tx_tail = node;
    return REALMRUN_OK;
}

static int peer_flush_tx(realmrun_net_mp *net, int idx)
{
    realmrun_net_peer *p = &net->peers[idx];
    while (p->active && socket_valid(p->fd) && p->tx_head) {
        realmrun_net_tx *tx = p->tx_head;
        while (tx->sent < tx->len) {
            net_io_result w = socket_send(p->fd, tx->data + tx->sent, tx->len - tx->sent);
            if (w > 0) {
                tx->sent += (size_t)w;
            } else if (w < 0 && socket_io_retry()) {
                return 0;
            } else {
                peer_fail_reset(net, idx);
                return -1;
            }
        }
        p->tx_head = tx->next;
        if (!p->tx_head) p->tx_tail = NULL;
        free(tx->data);
        free(tx);
    }
    return 0;
}

realmrun_err realmrun_net_mp_join_start(realmrun_net_mp *net, const char *host,
                                        uint16_t port, const char *player_name)
{
    return realmrun_net_mp_join_start_with_token(net, host, port, player_name, 0);
}

realmrun_err realmrun_net_mp_join_start_with_token(
    realmrun_net_mp *net, const char *host, uint16_t port, const char *player_name,
    uint32_t session_token)
{
    if (!net || !host || !host[0] || port == 0)
        return REALMRUN_E_INVALID;
    realmrun_net_mp_close(net);
    realmrun_net_mp_init(net);

#ifdef _WIN32
    if (!winsock_startup()) return REALMRUN_E_IO;
#endif

    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;

    char pstr[16];
    snprintf(pstr, sizeof(pstr), "%u", (unsigned)port);
    if (getaddrinfo(host, pstr, &hints, &res) != 0 || !res)
        return REALMRUN_E_NOT_FOUND;

    realmrun_net_socket cfd = NET_INVALID_SOCKET;
    for (struct addrinfo *it = res; it; it = it->ai_next) {
        cfd = socket(it->ai_family, it->ai_socktype, it->ai_protocol);
        if (!socket_valid(cfd)) continue;
        if (set_nonblock_and_nodelay(cfd) != 0) {
            socket_close(cfd);
            cfd = NET_INVALID_SOCKET;
            continue;
        }
        if (connect(cfd, it->ai_addr, (net_socklen)it->ai_addrlen) == 0)
            break;
        if (socket_connect_pending()) {
#ifdef _WIN32
            fd_set wfds, efds;
            int pr;
            do {
                struct timeval tv = { 2, 500000 };
                FD_ZERO(&wfds);
                FD_ZERO(&efds);
                FD_SET(cfd, &wfds);
                FD_SET(cfd, &efds);
                pr = select(0, NULL, &wfds, &efds, &tv);
            } while (pr < 0 && socket_interrupted());
            if (pr > 0 && (FD_ISSET(cfd, &wfds) || FD_ISSET(cfd, &efds))) {
#else
            net_pollfd pfd;
            pfd.fd = cfd;
            pfd.events = POLLOUT;
            pfd.revents = 0;
            int pr;
            do {
                pr = socket_poll(&pfd, 1, 2500);
            } while (pr < 0 && socket_interrupted());
            if (pr > 0) {
#endif
                int so_err = 0;
                net_socklen slen = sizeof(so_err);
                if (getsockopt(cfd, SOL_SOCKET, SO_ERROR, (void *)&so_err, &slen) == 0 &&
                    so_err == 0)
                    break;
            }
        }
        socket_close(cfd);
        cfd = NET_INVALID_SOCKET;
    }
    freeaddrinfo(res);
    if (!socket_valid(cfd)) return REALMRUN_E_IO;

    net->mode = REALMRUN_NET_CLIENT;
    net->bound_port = port;
    net->local_side = 2;
    net->connected = 1;
    net->session_token = session_token;
    copy_name(net->local_name, sizeof(net->local_name), player_name, "Client");

    net->peers[0].fd = cfd;
    net->peers[0].active = 1;
    net->peers[0].side = 1;
    copy_name(net->peers[0].name, sizeof(net->peers[0].name), "Host", "Host");

    uint8_t hello[4 + REALMRUN_NET_NAME_MAX];
    size_t prefix = session_token ? 4 : 0;
    size_t name_len = strlen(net->local_name);
    if (session_token) w32_le(hello, session_token);
    memcpy(hello + prefix, net->local_name, name_len);
    realmrun_err e = peer_enqueue(net, &net->peers[0], REALMRUN_NET_MSG_HELLO,
                                  session_token != 0, hello, prefix + name_len);
    if (e != REALMRUN_OK) {
        realmrun_net_mp_close(net);
        return e;
    }
    if (peer_flush_tx(net, 0) < 0) {
        realmrun_net_mp_close(net);
        return REALMRUN_E_IO;
    }
    return REALMRUN_OK;
}

static int side_in_use(const realmrun_net_mp *net, uint8_t side,
                       const realmrun_net_peer *except)
{
    for (int i = 0; i < REALMRUN_NET_MAX_PEERS; i++) {
        const realmrun_net_peer *p = &net->peers[i];
        if (p != except && p->active && p->joined && p->side == side) return 1;
    }
    return 0;
}

static uint8_t host_fresh_side(const realmrun_net_mp *net)
{
    uint8_t fallback = 0;
    for (int i = 0; i < REALMRUN_NET_MAX_PEERS; i++) {
        uint8_t side = (uint8_t)(2 + i);
        if (side_in_use(net, side, NULL)) continue;
        if (!net->reserved[i].active) return side;
        if (!fallback) fallback = side;
    }
    return fallback;
}

static uint8_t host_reserved_side(const realmrun_net_mp *net,
                                  const realmrun_net_peer *p, uint32_t token)
{
    for (int i = 0; i < REALMRUN_NET_MAX_PEERS; i++) {
        const realmrun_net_reserved_side *r = &net->reserved[i];
        if (r->active && r->token == token && !side_in_use(net, r->side, p))
            return r->side;
    }
    return 0;
}

static void host_reserve_side(realmrun_net_mp *net, realmrun_net_peer *p, uint32_t token)
{
    for (int i = 0; i < REALMRUN_NET_MAX_PEERS; i++) {
        realmrun_net_reserved_side *r = &net->reserved[i];
        if (r->active && r->token == token) r->active = 0;
    }
    p->session_token = token;
    realmrun_net_reserved_side *r = &net->reserved[p->side - 2];
    r->active = 1;
    r->token = token;
    r->side = p->side;
    memcpy(r->name, p->name, sizeof(r->name));
}

static int host_accept_waiting(realmrun_net_mp *net, int n_accept)
{
    if (net->mode != REALMRUN_NET_HOST || !socket_valid(net->listen_fd))
        return n_accept;
    for (; n_accept < 16; n_accept++) {
        realmrun_net_socket cfd = accept(net->listen_fd, NULL, NULL);
        if (!socket_valid(cfd)) break;
        int slot = -1;
        for (int i = 0; i < REALMRUN_NET_MAX_PEERS; i++) {
            if (!net->peers[i].active && !net->peers[i].pending_bye) {
                slot = i;
                break;
            }
        }
        if (slot < 0 || set_nonblock_and_nodelay(cfd) != 0) {
            socket_close(cfd);
            continue;
        }
        realmrun_net_peer *p = &net->peers[slot];
        peer_reset(p);
        p->fd = cfd;
        p->active = 1;
    }
    return n_accept;
}

static int peer_emit_bye(int idx, uint8_t side, realmrun_net_event *out_ev)
{
    if (!out_ev) return -1;
    memset(out_ev, 0, sizeof(*out_ev));
    out_ev->peer_index = idx;
    out_ev->type = REALMRUN_NET_MSG_BYE;
    out_ev->flags = side;
    return 1;
}

/* Attempt to finish one message frame from peer `idx`.
 * Returns 1 if a complete validated frame (or BYE on joined EOF/error) filled *out_ev,
 * 0 if more bytes needed, -1 if peer closed/errored without emitting an event. */
static int peer_read_one(realmrun_net_mp *net, int idx, realmrun_net_event *out_ev)
{
    realmrun_net_peer *p = &net->peers[idx];
    if (!p->active || !socket_valid(p->fd)) return 0;

    int was_joined = p->joined || (net->mode == REALMRUN_NET_CLIENT && net->connected);
    uint8_t prev_side = p->side;

    while (p->rx_hdr_got < REALMRUN_NET_HEADER_BYTES) {
        net_io_result r = socket_recv(p->fd, p->rx_hdr + p->rx_hdr_got,
                                      REALMRUN_NET_HEADER_BYTES - p->rx_hdr_got);
        if (r > 0) {
            p->rx_hdr_got += (size_t)r;
        } else if (r == 0) {
            peer_reset(p);
            if (net->mode == REALMRUN_NET_CLIENT) net->connected = 0;
            return was_joined ? peer_emit_bye(idx, prev_side, out_ev) : -1;
        } else if (socket_io_retry()) {
            return 0;
        } else {
            peer_reset(p);
            if (net->mode == REALMRUN_NET_CLIENT) net->connected = 0;
            return was_joined ? peer_emit_bye(idx, prev_side, out_ev) : -1;
        }

        if (p->rx_hdr_got == REALMRUN_NET_HEADER_BYTES) {
            if (memcmp(p->rx_hdr, k_rrm_magic, 4) != 0) {
                peer_reset(p);
                if (net->mode == REALMRUN_NET_CLIENT) net->connected = 0;
                return -1;
            }
            uint32_t blen = r32_le(p->rx_hdr + 8);
            if (blen > REALMRUN_SAVEGAME_MAX_BYTES) {
                peer_reset(p);
                if (net->mode == REALMRUN_NET_CLIENT) net->connected = 0;
                return -1;
            }
            p->rx_type = p->rx_hdr[4];
            p->rx_flags = p->rx_hdr[5];
            p->rx_seq = r16_le(p->rx_hdr + 6);
            p->rx_body_len = (size_t)blen;
            p->rx_body_got = 0;
            memcpy(p->rx_sha256, p->rx_hdr + 12, 32);
            free(p->rx_body);
            p->rx_body = NULL;
            if (blen > 0) {
                p->rx_body = malloc(blen + 1u);
                if (!p->rx_body) {
                    peer_reset(p);
                    if (net->mode == REALMRUN_NET_CLIENT) net->connected = 0;
                    return -1;
                }
            }
        }
    }

    while (p->rx_body_got < p->rx_body_len) {
        net_io_result r = socket_recv(p->fd, p->rx_body + p->rx_body_got,
                                      p->rx_body_len - p->rx_body_got);
        if (r > 0) {
            p->rx_body_got += (size_t)r;
        } else if (r == 0) {
            peer_reset(p);
            if (net->mode == REALMRUN_NET_CLIENT) net->connected = 0;
            return was_joined ? peer_emit_bye(idx, prev_side, out_ev) : -1;
        } else if (socket_io_retry()) {
            return 0;
        } else {
            peer_reset(p);
            if (net->mode == REALMRUN_NET_CLIENT) net->connected = 0;
            return was_joined ? peer_emit_bye(idx, prev_side, out_ev) : -1;
        }
    }

    /* Validate SHA-256 checksum over the payload before dispatching. */
    realmrun_sha256 digest;
    realmrun_sha256_compute(
        p->rx_body_len ? (const void *)p->rx_body : (const void *)"",
        p->rx_body_len, &digest);
    if (memcmp(digest.bytes, p->rx_sha256, 32) != 0) {
        peer_reset(p);
        if (net->mode == REALMRUN_NET_CLIENT) net->connected = 0;
        return -1;
    }

    uint8_t *payload = p->rx_body;
    size_t plen = p->rx_body_len;
    if (payload) payload[plen] = '\0';
    uint8_t type = p->rx_type;
    uint8_t flags = p->rx_flags;
    uint16_t seq = p->rx_seq;

    p->rx_body = NULL;
    p->rx_body_len = 0;
    p->rx_body_got = 0;
    p->rx_hdr_got = 0;

    if (type == REALMRUN_NET_MSG_HELLO && net->mode == REALMRUN_NET_HOST) {
        size_t prefix = flags == 1 && plen >= 4 ? 4 : 0;
        uint32_t token = prefix ? r32_le(payload) : 0;
        if (token) {
            for (int i = 0; i < REALMRUN_NET_MAX_PEERS; i++) {
                const realmrun_net_peer *other = &net->peers[i];
                if (i != idx && other->active && other->joined &&
                    other->session_token == token) {
                    free(payload);
                    peer_reset(p);
                    return -1;
                }
            }
        }
        size_t n = plen - prefix;
        if (n > 0) {
            if (n >= REALMRUN_NET_NAME_MAX) n = REALMRUN_NET_NAME_MAX - 1;
            memcpy(p->name, payload + prefix, n);
            p->name[n] = '\0';
        }
        if (!p->joined) {
            uint8_t chosen_side = token ? host_reserved_side(net, p, token) : 0;
            if (!chosen_side) chosen_side = host_fresh_side(net);
            if (!chosen_side) {
                free(payload);
                peer_reset(p);
                return -1;
            }
            p->side = chosen_side;
            p->joined = 1;
            if (!n) snprintf(p->name, sizeof(p->name), "Peer%d", (int)p->side);
            for (int i = 0; i < REALMRUN_NET_MAX_PEERS; i++) {
                realmrun_net_reserved_side *r = &net->reserved[i];
                if (r->active && r->side == chosen_side) r->active = 0;
            }
            if (token) host_reserve_side(net, p, token);
        }
        flags = p->side;
        uint8_t wbuf[1 + REALMRUN_NET_NAME_MAX];
        wbuf[0] = p->side;
        size_t hlen = strlen(net->local_name);
        if (hlen >= REALMRUN_NET_NAME_MAX) hlen = REALMRUN_NET_NAME_MAX - 1;
        memcpy(wbuf + 1, net->local_name, hlen);
        (void)peer_enqueue(net, p, REALMRUN_NET_MSG_WELCOME, p->side, wbuf, 1 + hlen);
        (void)peer_flush_tx(net, idx);
    } else if (type == REALMRUN_NET_MSG_WELCOME && net->mode == REALMRUN_NET_CLIENT) {
        p->joined = 1;
        if (payload && plen >= 1) {
            if (payload[0] >= 2 && payload[0] <= 7)
                net->local_side = payload[0];
            if (plen > 1) {
                size_t hn = plen - 1;
                if (hn >= REALMRUN_NET_NAME_MAX) hn = REALMRUN_NET_NAME_MAX - 1;
                memcpy(p->name, payload + 1, hn);
                p->name[hn] = '\0';
            }
        }
    } else if (type == REALMRUN_NET_MSG_PING) {
        (void)peer_enqueue(net, p, REALMRUN_NET_MSG_PONG, net->local_side, payload, plen);
        (void)peer_flush_tx(net, idx);
    }

    if (out_ev) {
        out_ev->peer_index = idx;
        out_ev->type = type;
        out_ev->flags = flags;
        out_ev->seq = seq;
        out_ev->payload = payload;
        out_ev->len = plen;
    } else {
        free(payload);
    }
    if (type == REALMRUN_NET_MSG_BYE) {
        peer_reset(p);
        if (net->mode == REALMRUN_NET_CLIENT) net->connected = 0;
    }
    return 1;
}

int realmrun_net_mp_poll(realmrun_net_mp *net, int timeout_ms,
                         realmrun_net_event *out_ev)
{
    if (!net || net->mode == REALMRUN_NET_NONE)
        return -1;
    if (out_ev) {
        memset(out_ev, 0, sizeof(*out_ev));
        for (int i = 0; i < REALMRUN_NET_MAX_PEERS; i++) {
            realmrun_net_peer *p = &net->peers[i];
            if (p->pending_bye) {
                p->pending_bye = 0;
                return peer_emit_bye(i, p->pending_bye_side, out_ev);
            }
        }
    }

    int n_accept = host_accept_waiting(net, 0);

    /* Drain any already-buffered data first. */
    for (int i = 0; i < REALMRUN_NET_MAX_PEERS; i++) {
        realmrun_net_peer *p = &net->peers[i];
        if (!p->active) continue;
        if (peer_flush_tx(net, i) < 0) {
            if (out_ev && p->pending_bye) {
                p->pending_bye = 0;
                return peer_emit_bye(i, p->pending_bye_side, out_ev);
            }
            continue;
        }
        int got = peer_read_one(net, i, out_ev);
        if (got > 0) return 1;
    }

    net_pollfd pfds[1 + REALMRUN_NET_MAX_PEERS];
    int pmap[1 + REALMRUN_NET_MAX_PEERS];
    net_nfds nf = 0;

    if (net->mode == REALMRUN_NET_HOST && socket_valid(net->listen_fd)) {
        pfds[nf].fd = net->listen_fd;
        pfds[nf].events = POLLIN;
        pfds[nf].revents = 0;
        pmap[nf++] = -1;
    }
    for (int i = 0; i < REALMRUN_NET_MAX_PEERS; i++) {
        if (!net->peers[i].active || !socket_valid(net->peers[i].fd)) continue;
        pfds[nf].fd = net->peers[i].fd;
        pfds[nf].events = POLLIN | (net->peers[i].tx_head ? POLLOUT : 0);
        pfds[nf].revents = 0;
        pmap[nf++] = i;
    }

    if (nf == 0) return 0;
    if (timeout_ms < 0) timeout_ms = 0;
    int pr = socket_poll(pfds, nf, timeout_ms);
    if (pr <= 0) return 0;

    for (net_nfds k = 0; k < nf; k++) {
        if (pfds[k].revents == 0) continue;
        if (pmap[k] < 0) {
            host_accept_waiting(net, n_accept);
            continue;
        }
        int idx = pmap[k];
        realmrun_net_peer *p = &net->peers[idx];
        if ((pfds[k].revents & POLLOUT) && peer_flush_tx(net, idx) < 0 &&
            out_ev && p->pending_bye) {
            p->pending_bye = 0;
            return peer_emit_bye(idx, p->pending_bye_side, out_ev);
        }
        if (net->peers[idx].active && (pfds[k].revents & (POLLIN | POLLERR | POLLHUP))) {
            int got = peer_read_one(net, idx, out_ev);
            if (got > 0) return 1;
        }
    }
    return 0;
}

realmrun_err realmrun_net_mp_send(realmrun_net_mp *net, int peer_index,
                                  uint8_t type, uint8_t flags,
                                  const void *payload, size_t len)
{
    if (!net || net->mode == REALMRUN_NET_NONE)
        return REALMRUN_E_INVALID;
    if (len > REALMRUN_SAVEGAME_MAX_BYTES) return REALMRUN_E_OVERRUN;
    if (len && !payload) return REALMRUN_E_INVALID;
    if (peer_index >= 0) {
        if (peer_index >= REALMRUN_NET_MAX_PEERS || !net->peers[peer_index].active)
            return REALMRUN_E_NOT_FOUND;
        realmrun_err e = peer_enqueue(net, &net->peers[peer_index], type, flags, payload, len);
        if (e == REALMRUN_OK && peer_flush_tx(net, peer_index) < 0)
            return REALMRUN_E_IO;
        return e;
    }
    int sent_any = 0;
    realmrun_err first_err = REALMRUN_OK;
    for (int i = 0; i < REALMRUN_NET_MAX_PEERS; i++) {
        if (!net->peers[i].active) continue;
        realmrun_err e = peer_enqueue(net, &net->peers[i], type, flags, payload, len);
        if (e == REALMRUN_OK && peer_flush_tx(net, i) < 0) e = REALMRUN_E_IO;
        if (e == REALMRUN_OK) sent_any = 1;
        else if (first_err == REALMRUN_OK) first_err = e;
    }
    if (sent_any) return REALMRUN_OK;
    return first_err != REALMRUN_OK ? first_err : REALMRUN_E_NOT_FOUND;
}

realmrun_err realmrun_net_mp_send_state(realmrun_net_mp *net, int peer_index,
                                        uint8_t active_side,
                                        const uint8_t *rrsv, size_t len)
{
    return realmrun_net_mp_send(net, peer_index, REALMRUN_NET_MSG_SYNC_STATE,
                                active_side, rrsv, len);
}

realmrun_err realmrun_net_mp_send_turn_done(realmrun_net_mp *net, int peer_index,
                                            uint8_t side, const uint8_t *rrsv,
                                            size_t len)
{
    return realmrun_net_mp_send(net, peer_index, REALMRUN_NET_MSG_TURN_DONE,
                                side, rrsv, len);
}

realmrun_err realmrun_net_mp_send_chat(realmrun_net_mp *net, int peer_index,
                                       const char *text)
{
    if (!text) return REALMRUN_E_INVALID;
    return realmrun_net_mp_send(net, peer_index, REALMRUN_NET_MSG_CHAT,
                                net ? net->local_side : 0, text, strlen(text));
}

realmrun_err realmrun_net_mp_send_ping(realmrun_net_mp *net, int peer_index)
{
    return realmrun_net_mp_send(net, peer_index, REALMRUN_NET_MSG_PING,
                                net ? net->local_side : 0, "PING", 4);
}

void realmrun_net_mp_event_free(realmrun_net_event *ev)
{
    if (!ev) return;
    free(ev->payload);
    memset(ev, 0, sizeof(*ev));
}

void realmrun_net_mp_close(realmrun_net_mp *net)
{
    if (!net) return;
    for (int i = 0; i < REALMRUN_NET_MAX_PEERS; i++) {
        if (net->peers[i].active) {
            (void)peer_enqueue(net, &net->peers[i], REALMRUN_NET_MSG_BYE,
                               net->local_side, NULL, 0);
            (void)peer_flush_tx(net, i);
        }
    }
    for (int i = 0; i < REALMRUN_NET_MAX_PEERS; i++) {
        peer_reset(&net->peers[i]);
    }
    if (socket_valid(net->listen_fd)) {
        socket_close(net->listen_fd);
        net->listen_fd = NET_INVALID_SOCKET;
    }
    net->mode = REALMRUN_NET_NONE;
    net->connected = 0;
}

int realmrun_net_mp_peer_count(const realmrun_net_mp *net)
{
    if (!net) return 0;
    int cnt = 0;
    for (int i = 0; i < REALMRUN_NET_MAX_PEERS; i++) {
        if (net->peers[i].active) cnt++;
    }
    return cnt;
}
