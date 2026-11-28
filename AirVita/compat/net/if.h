/* AirVita: net/if.h shim for the PS Vita. */
#ifndef AIRVITA_NET_IF_H
#define AIRVITA_NET_IF_H

#if defined(__has_include_next)
#if __has_include_next(<net/if.h>)
#include_next <net/if.h>
#endif
#endif

#ifndef IFF_UP
#define IFF_UP        0x1
#endif
#ifndef IFF_LOOPBACK
#define IFF_LOOPBACK  0x8
#endif
#ifndef IFF_RUNNING
#define IFF_RUNNING   0x40
#endif
#ifndef IFF_MULTICAST
#define IFF_MULTICAST 0x8000
#endif

#ifdef __cplusplus
extern "C" {
#endif
unsigned int airvita_if_nametoindex(const char *ifname);
#ifdef __cplusplus
}
#endif
#define if_nametoindex(n) airvita_if_nametoindex(n)

#endif
