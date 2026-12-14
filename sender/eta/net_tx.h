/* Network transports for eta-send (design item 32; SPEC 2 and 2.5). SPDX-License-Identifier: MIT
 *
 * Two bindings carry the same ETA packets:
 *   raw Ethernet (EtherType 0x88B5)  Linux net_tx.c (AF_PACKET, CAP_NET_RAW)
 *                                    macOS net_tx_bpf.c (/dev/bpf, root)
 *   IPv6 link-local UDP (SPEC 2.5)   net_tx_udp.c (POSIX sockets, no privileges);
 *                                    a Winsock version mirrors it on Windows.
 * Buffers passed in and out hold ETA packets only. Peers are opaque net_addr
 * values: compare them with net_addr_same, print them with net_addr_str.
 * Build with -DNET_UDP_ONLY where no raw transport exists (Windows). */
#ifndef NET_TX_H
#define NET_TX_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

enum { NET_RAW = 0, NET_UDP = 1 };
#define NET_UDP_PORT    47111   /* SPEC 2.5, until registered */
#define NET_UDP_HEADERS 48      /* IPv6 40 + UDP 8: off max_packet on the UDP binding */

typedef struct {
    uint8_t  kind;      /* NET_RAW or NET_UDP */
    uint8_t  mac[6];    /* NET_RAW */
    uint8_t  ip6[16];   /* NET_UDP: link-local address (network byte order) */
    uint32_t scope;     /* NET_UDP: interface index */
    uint16_t port;      /* NET_UDP: host order. Where to send; not part of the peer's identity */
} net_addr;

typedef struct {
    int fd;
    int ifindex;
    uint8_t kind;            /* binding this transport speaks */
    uint32_t mtu;            /* interface MTU */
    uint32_t max_packet;     /* largest ETA packet: mtu on raw, mtu - 48 on UDP */
    uint8_t mac[6];          /* BPF only: our address, for the Ethernet header */
    uint8_t *rbuf;           /* BPF only: one read holds several packets */
    size_t rcap, rlen, roff;
} net_tx;

/* Each returns 0 / a length, or -errno (open prints why). recv is non-blocking:
 * 0 when nothing is waiting; our own sends are skipped. */
#ifndef NET_UDP_ONLY
int net_raw_open(net_tx *n, const char *ifname);
int net_raw_send(net_tx *n, const uint8_t dst[6], const void *buf, size_t len);
int net_raw_recv(net_tx *n, uint8_t *buf, size_t cap, uint8_t src[6]);
#endif
int net_udp_open(net_tx *n, const char *ifname);
int net_udp_send(net_tx *n, const net_addr *dst, const void *buf, size_t len);
int net_udp_recv(net_tx *n, uint8_t *buf, size_t cap, net_addr *src);

static inline int net_tx_open(net_tx *n, const char *ifname, int kind)
{
    memset(n, 0, sizeof *n);
    n->kind = (uint8_t)kind;
#ifndef NET_UDP_ONLY
    if (kind == NET_RAW) return net_raw_open(n, ifname);
#endif
    return net_udp_open(n, ifname);
}

static inline int net_tx_send(net_tx *n, const net_addr *dst, const void *buf, size_t len)
{
#ifndef NET_UDP_ONLY
    if (n->kind == NET_RAW) return net_raw_send(n, dst->mac, buf, len);
#endif
    return net_udp_send(n, dst, buf, len);
}

static inline int net_tx_recv(net_tx *n, uint8_t *buf, size_t cap, net_addr *src)
{
    memset(src, 0, sizeof *src);
    src->kind = n->kind;
#ifndef NET_UDP_ONLY
    if (n->kind == NET_RAW) return net_raw_recv(n, buf, cap, src->mac);
#endif
    return net_udp_recv(n, buf, cap, src);
}

/* Where HELLO goes: ff:ff:ff:ff:ff:ff, or ff02::1 port 47111 on our interface. */
static inline net_addr net_tx_broadcast(const net_tx *n)
{
    net_addr a = { .kind = n->kind };
    if (n->kind == NET_RAW) {
        memset(a.mac, 0xff, 6);
    } else {
        a.ip6[0] = 0xff; a.ip6[1] = 0x02; a.ip6[15] = 0x01;
        a.scope = (uint32_t)n->ifindex;
        a.port = NET_UDP_PORT;
    }
    return a;
}

/* Same peer? The UDP source port is not part of the identity (SPEC 2.5). */
static inline bool net_addr_same(const net_addr *a, const net_addr *b)
{
    if (a->kind != b->kind) return false;
    if (a->kind == NET_RAW) return !memcmp(a->mac, b->mac, 6);
    return !memcmp(a->ip6, b->ip6, 16) && a->scope == b->scope;
}

/* "3c:06:30:aa:bb:cc" or "udp:[fe80:0:0:0:aaaa:bbff:fecc:ddee%3]:47111" */
static inline const char *net_addr_str(const net_addr *a, char *out, size_t cap)
{
    if (a->kind == NET_RAW) {
        snprintf(out, cap, "%02x:%02x:%02x:%02x:%02x:%02x", a->mac[0], a->mac[1], a->mac[2], a->mac[3], a->mac[4], a->mac[5]);
        return out;
    }
    snprintf(out, cap, "udp:[%x:%x:%x:%x:%x:%x:%x:%x%%%u]:%u",
             a->ip6[0] << 8 | a->ip6[1], a->ip6[2] << 8 | a->ip6[3], a->ip6[4] << 8 | a->ip6[5], a->ip6[6] << 8 | a->ip6[7],
             a->ip6[8] << 8 | a->ip6[9], a->ip6[10] << 8 | a->ip6[11], a->ip6[12] << 8 | a->ip6[13], a->ip6[14] << 8 | a->ip6[15],
             a->scope, a->port);
    return out;
}

#endif
