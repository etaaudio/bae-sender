/* IPv6 link-local UDP binding (SPEC 2.5) for eta-send. SPDX-License-Identifier: MIT
 * POSIX sockets, Linux and macOS; no privileges needed. A Winsock version for
 * Windows mirrors this file. The sender uses an ephemeral source port; the
 * receiver listens on 47111 and answers the port our packets come from. */
#define __APPLE_USE_RFC_3542   /* macOS: expose IPV6_DONTFRAG */
#include "net_tx.h"
#include "eta_proto.h"
#include <errno.h>
#include <fcntl.h>
#include <net/if.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

static int fail(net_tx *n, const char *what)
{
    int e = errno;
    fprintf(stderr, "eta-send: UDP %s: %s\n", what, strerror(e));
    if (n->fd >= 0) close(n->fd);
    n->fd = -1;
    return -e;
}

int net_udp_open(net_tx *n, const char *ifname)
{
    struct ifreq ifr = { 0 };
    if (strlen(ifname) >= sizeof ifr.ifr_name) return -ENAMETOOLONG;
    strcpy(ifr.ifr_name, ifname);
    n->fd = socket(AF_INET6, SOCK_DGRAM, 0);
    if (n->fd < 0) return fail(n, "socket");
    n->ifindex = (int)if_nametoindex(ifname);
    if (!n->ifindex) return fail(n, ifname);
    if (ioctl(n->fd, SIOCGIFMTU, &ifr) < 0) return fail(n, "interface MTU");
    n->mtu = (uint32_t)ifr.ifr_mtu;
    n->max_packet = n->mtu > NET_UDP_HEADERS ? n->mtu - NET_UDP_HEADERS : 0;

    int one = 1, zero = 0, hops = 1;
    unsigned idx = (unsigned)n->ifindex;
#ifdef SO_BINDTODEVICE   /* Linux: keep to this interface (best effort; scope ids already do for link-local) */
    setsockopt(n->fd, SOL_SOCKET, SO_BINDTODEVICE, ifname, (socklen_t)strlen(ifname));
#endif
#ifdef IPV6_BOUND_IF     /* macOS equivalent */
    setsockopt(n->fd, IPPROTO_IPV6, IPV6_BOUND_IF, &idx, sizeof idx);
#endif
    if (setsockopt(n->fd, IPPROTO_IPV6, IPV6_MULTICAST_IF, &idx, sizeof idx) < 0) return fail(n, "IPV6_MULTICAST_IF");
    setsockopt(n->fd, IPPROTO_IPV6, IPV6_MULTICAST_HOPS, &hops, sizeof hops);
    setsockopt(n->fd, IPPROTO_IPV6, IPV6_MULTICAST_LOOP, &zero, sizeof zero);
#ifdef IPV6_DONTFRAG     /* SPEC 2.5: no fragmentation, so PROBE finds the real limit */
    if (setsockopt(n->fd, IPPROTO_IPV6, IPV6_DONTFRAG, &one, sizeof one) < 0) return fail(n, "IPV6_DONTFRAG");
#else
    (void)one;
#endif
    struct sockaddr_in6 me = { .sin6_family = AF_INET6, .sin6_addr = IN6ADDR_ANY_INIT };   /* ephemeral port */
    if (bind(n->fd, (struct sockaddr *)&me, sizeof me) < 0) return fail(n, "bind");
    if (fcntl(n->fd, F_SETFL, O_NONBLOCK) < 0) return fail(n, "O_NONBLOCK");
    return 0;
}

int net_udp_send(net_tx *n, const net_addr *dst, const void *buf, size_t len)
{
    struct sockaddr_in6 to = { .sin6_family = AF_INET6, .sin6_port = htons(dst->port), .sin6_scope_id = dst->scope };
    memcpy(&to.sin6_addr, dst->ip6, 16);
    for (;;) {
        if (sendto(n->fd, buf, len, 0, (struct sockaddr *)&to, sizeof to) == (ssize_t)len) return 0;
        if (errno == EINTR) continue;
        return errno == ENOBUFS || errno == EAGAIN ? 0 : -errno;   /* a full queue drops this packet, as a wire would */
    }
}

int net_udp_recv(net_tx *n, uint8_t *buf, size_t cap, net_addr *src)
{
    for (;;) {
        struct sockaddr_in6 from;
        socklen_t fl = sizeof from;
        ssize_t r = recvfrom(n->fd, buf, cap, 0, (struct sockaddr *)&from, &fl);
        if (r < 0) {
            if (errno == EINTR) continue;
            return errno == EAGAIN || errno == EWOULDBLOCK ? 0 : -errno;
        }
        const uint8_t *a = from.sin6_addr.s6_addr;
        if (from.sin6_family != AF_INET6 || a[0] != 0xfe || (a[1] & 0xc0) != 0x80) continue;   /* link-local only */
        src->kind = NET_UDP;
        memcpy(src->ip6, a, 16);
        src->scope = from.sin6_scope_id ? from.sin6_scope_id : (uint32_t)n->ifindex;
        src->port = ntohs(from.sin6_port);
        return (int)r;
    }
}
