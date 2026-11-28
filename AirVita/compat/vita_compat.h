/*
 * AirVita: compatibility definitions force-included (-include) into every
 * UxPlay library source when building for the PS Vita.
 *
 * Copyright (c) 2026 AirVita contributors. LGPL-2.1-or-later.
 */
#ifndef AIRVITA_VITA_COMPAT_H
#define AIRVITA_VITA_COMPAT_H

#ifdef __vita__

#include <stdint.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>

/* 64-bit byte order helpers (the Vita CPU is little-endian) */
#ifndef htonll
#define htonll(x) __builtin_bswap64((uint64_t)(x))
#endif
#ifndef ntohll
#define ntohll(x) __builtin_bswap64((uint64_t)(x))
#endif

#ifndef SOL_TCP
#define SOL_TCP IPPROTO_TCP
#endif

#ifndef MSG_DONTWAIT
#define MSG_DONTWAIT 0x80
#endif

/* IPv4 multicast (values match the Vita network stack, BSD numbering) */
#ifndef IP_ADD_MEMBERSHIP
#define IP_MULTICAST_IF     9
#define IP_MULTICAST_TTL   10
#define IP_MULTICAST_LOOP  11
#define IP_ADD_MEMBERSHIP  12
#define IP_DROP_MEMBERSHIP 13
struct ip_mreq {
    struct in_addr imr_multiaddr;
    struct in_addr imr_interface;
};
#endif

/*
 * The Vita network stack has no IPv6.  UxPlay still references the IPv6
 * types in code paths that are never reached when the Mac connects over
 * IPv4, so provide the declarations when the SDK does not.
 */
/* The SDK may ship only part of the IPv6 API: fill in each missing piece. */
#ifndef AF_INET6
#define AF_INET6 28
#endif
#ifndef IPPROTO_IPV6
#define IPPROTO_IPV6 41
#endif

#ifndef IPV6_V6ONLY
/* no IPv6 socket types at all */
struct in6_addr {
    union {
        uint8_t  __u6_addr8[16];
        uint16_t __u6_addr16[8];
        uint32_t __u6_addr32[4];
    } __u6_addr;
};
#ifndef s6_addr
#define s6_addr __u6_addr.__u6_addr8
#endif
struct sockaddr_in6 {
    uint8_t  sin6_len;
    uint8_t  sin6_family;
    uint16_t sin6_port;
    uint32_t sin6_flowinfo;
    struct in6_addr sin6_addr;
    uint32_t sin6_scope_id;
};
#define IPV6_V6ONLY 27
#endif

#ifndef IPV6_MULTICAST_IF
#define IPV6_MULTICAST_IF    9
#endif
#ifndef IPV6_MULTICAST_HOPS
#define IPV6_MULTICAST_HOPS 10
#endif
#ifndef IPV6_MULTICAST_LOOP
#define IPV6_MULTICAST_LOOP 11
#endif
#ifndef IPV6_JOIN_GROUP
#define IPV6_JOIN_GROUP     12
struct ipv6_mreq {
    struct in6_addr ipv6mr_multiaddr;
    unsigned int    ipv6mr_interface;
};
#endif

/* always use our own all-zero address (the SDK may declare but not define it) */
static const struct in6_addr airvita_in6addr_any;
#undef in6addr_any
#define in6addr_any airvita_in6addr_any

#ifndef IN6_IS_ADDR_UNSPECIFIED
#define IN6_IS_ADDR_UNSPECIFIED(a) \
    ((a)->s6_addr[0] == 0 && (a)->s6_addr[1] == 0 && (a)->s6_addr[2] == 0 && (a)->s6_addr[3] == 0 && \
     (a)->s6_addr[4] == 0 && (a)->s6_addr[5] == 0 && (a)->s6_addr[6] == 0 && (a)->s6_addr[7] == 0 && \
     (a)->s6_addr[8] == 0 && (a)->s6_addr[9] == 0 && (a)->s6_addr[10] == 0 && (a)->s6_addr[11] == 0 && \
     (a)->s6_addr[12] == 0 && (a)->s6_addr[13] == 0 && (a)->s6_addr[14] == 0 && (a)->s6_addr[15] == 0)
#endif
#ifndef IN6_IS_ADDR_LOOPBACK
#define IN6_IS_ADDR_LOOPBACK(a) \
    ((a)->s6_addr[0] == 0 && (a)->s6_addr[1] == 0 && (a)->s6_addr[2] == 0 && (a)->s6_addr[3] == 0 && \
     (a)->s6_addr[4] == 0 && (a)->s6_addr[5] == 0 && (a)->s6_addr[6] == 0 && (a)->s6_addr[7] == 0 && \
     (a)->s6_addr[8] == 0 && (a)->s6_addr[9] == 0 && (a)->s6_addr[10] == 0 && (a)->s6_addr[11] == 0 && \
     (a)->s6_addr[12] == 0 && (a)->s6_addr[13] == 0 && (a)->s6_addr[14] == 0 && (a)->s6_addr[15] == 1)
#endif
#ifndef IN6_IS_ADDR_LINKLOCAL
#define IN6_IS_ADDR_LINKLOCAL(a) \
    ((a)->s6_addr[0] == 0xfe && ((a)->s6_addr[1] & 0xc0) == 0x80)
#endif

/* Helpers implemented in src/vita_net.c */
#ifdef __cplusplus
extern "C" {
#endif
uint32_t airvita_get_ipv4(void);           /* network byte order, 0 if unknown */
int airvita_random_bytes(void *buf, unsigned int len);
int airvita_parse_ipv4(const char *src, struct in_addr *dst);
#ifdef __cplusplus
}
#endif

#endif /* __vita__ */
#endif /* AIRVITA_VITA_COMPAT_H */
