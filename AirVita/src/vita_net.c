/*
 * AirVita: PS Vita networking helpers and libc gaps used by the UxPlay
 * library (IPv4 address, MAC address, getifaddrs, random bytes).
 *
 * Copyright (c) 2026 AirVita contributors. GPL-3.0-or-later.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include <psp2/sysmodule.h>
#include <psp2/net/net.h>
#include <psp2/net/netctl.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/rng.h>

#include "vita_compat.h"
#include "ifaddrs.h"
#include "net/if.h"
#include "vita_net.h"

#define NET_MEMORY_SIZE (4 * 1024 * 1024)

static void *net_memory;
static int net_ready;

int airvita_parse_ipv4(const char *src, struct in_addr *dst)
{
    unsigned int a, b, c, d;
    char tail;
    if (!src || !dst) return 0;
    if (sscanf(src, "%u.%u.%u.%u%c", &a, &b, &c, &d, &tail) != 4) return 0;
    if (a > 255 || b > 255 || c > 255 || d > 255) return 0;
    /* network byte order: first octet in lowest address byte */
    dst->s_addr = (uint32_t) a | ((uint32_t) b << 8) | ((uint32_t) c << 16) | ((uint32_t) d << 24);
    return 1;
}

int airvita_net_init(void)
{
    if (net_ready) return 0;

    int ret = sceSysmoduleLoadModule(SCE_SYSMODULE_NET);
    if (ret < 0) return ret;

    SceNetInitParam param;
    net_memory = malloc(NET_MEMORY_SIZE);
    if (!net_memory) return -1;
    param.memory = net_memory;
    param.size = NET_MEMORY_SIZE;
    param.flags = 0;
    ret = sceNetInit(&param);
    /* SCE_NET_ERROR_EBUSY: already initialised by libc, that's fine */
    if (ret < 0 && (unsigned int) ret != 0x80410110) {
        return ret;
    }
    ret = sceNetCtlInit();
    if (ret < 0 && (unsigned int) ret != 0x80412102) { /* already initialised */
        return ret;
    }
    net_ready = 1;
    return 0;
}

void airvita_net_term(void)
{
    if (!net_ready) return;
    sceNetCtlTerm();
    sceNetTerm();
    free(net_memory);
    net_memory = NULL;
    net_ready = 0;
}

int airvita_net_connected(void)
{
    int state = 0;
    if (sceNetCtlInetGetState(&state) < 0) return 0;
    return state == SCE_NETCTL_STATE_CONNECTED;
}

int airvita_get_ip_string(char *out, int out_len)
{
    SceNetCtlInfo info;
    memset(&info, 0, sizeof(info));
    if (sceNetCtlInetGetInfo(SCE_NETCTL_INFO_GET_IP_ADDRESS, &info) < 0) {
        snprintf(out, out_len, "?");
        return -1;
    }
    snprintf(out, out_len, "%s", info.ip_address);
    return 0;
}

int airvita_get_ssid(char *out, int out_len)
{
    SceNetCtlInfo info;
    memset(&info, 0, sizeof(info));
    if (!airvita_net_connected() || sceNetCtlInetGetInfo(SCE_NETCTL_INFO_GET_SSID, &info) < 0) {
        snprintf(out, out_len, "%s", "");
        return -1;
    }
    snprintf(out, out_len, "%.32s", info.ssid);
    return 0;
}

uint32_t airvita_get_ipv4(void)
{
    char ip[32];
    struct in_addr addr;
    if (airvita_get_ip_string(ip, sizeof(ip)) < 0) return 0;
    if (!airvita_parse_ipv4(ip, &addr)) return 0;
    return addr.s_addr;
}

int airvita_get_mac(unsigned char mac[6])
{
    SceNetEtherAddr ether;
    memset(&ether, 0, sizeof(ether));
    int ret = sceNetGetMacAddress(&ether, 0);
    if (ret < 0) return ret;
    memcpy(mac, ether.data, 6);
    return 0;
}

int airvita_random_bytes(void *buf, unsigned int len)
{
    unsigned char *p = buf;
    while (len) {
        unsigned int chunk = len > 64 ? 64 : len;
        if (sceKernelGetRandomNumber(p, chunk) < 0) {
            /* very unlikely: fall back to timer jitter */
            for (unsigned int i = 0; i < chunk; i++) {
                SceUInt64 t = sceKernelGetProcessTimeWide();
                p[i] = (unsigned char) (t ^ (t >> 8) ^ (t >> 16) ^ (i * 151));
            }
        }
        p += chunk;
        len -= chunk;
    }
    return 0;
}

/* ---------------- getifaddrs() for the single Wi-Fi interface ---------------- */

struct airvita_ifaddrs_storage {
    struct ifaddrs ifa;
    struct sockaddr_in addr;
    struct sockaddr_in mask;
    char name[8];
};

int getifaddrs(struct ifaddrs **ifap)
{
    if (!ifap) return -1;
    *ifap = NULL;

    uint32_t ip = airvita_get_ipv4();
    if (!ip) return -1;

    struct airvita_ifaddrs_storage *s = calloc(1, sizeof(*s));
    if (!s) return -1;

    s->addr.sin_family = AF_INET;
    s->addr.sin_addr.s_addr = ip;
    s->mask.sin_family = AF_INET;
    s->mask.sin_addr.s_addr = 0x00FFFFFF; /* 255.255.255.0, network order */
    strcpy(s->name, "wlan0");

    s->ifa.ifa_next = NULL;
    s->ifa.ifa_name = s->name;
    s->ifa.ifa_flags = IFF_UP | IFF_RUNNING | IFF_MULTICAST;
    s->ifa.ifa_addr = (struct sockaddr *) &s->addr;
    s->ifa.ifa_netmask = (struct sockaddr *) &s->mask;
    *ifap = &s->ifa;
    return 0;
}

void freeifaddrs(struct ifaddrs *ifa)
{
    /* ifa is the first member of the storage struct */
    free(ifa);
}

unsigned int airvita_if_nametoindex(const char *ifname)
{
    (void) ifname;
    return 1;
}
