/*
 * AirVita Pad - small DHCP server for the "no router" link (see dhcp_server.h)
 *
 * Requests are spotted in the forwarding paths (USB task, Wi-Fi task), copied
 * into a queue and answered by a task of their own: answering from the USB
 * task itself would wait for that same task to send.
 *
 * Copyright (c) 2026 AirVita contributors. GPL-3.0-or-later.
 */
#include "dhcp_server.h"

#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_mac.h"

static const char *TAG = "AVDHCP";

#define LEASE_SECONDS 86400
#define MAX_LEASES    16
#define MAX_FRAME     640

/* frame layout (Ethernet II, IPv4 without options in what we build) */
#define ETH_LEN  14
#define IP_LEN   20
#define UDP_LEN  8
#define BOOTP_FIXED 236          /* op .. file */
#define DHCP_MAGIC 0x63825363u

enum { DHCPDISCOVER = 1, DHCPOFFER, DHCPREQUEST, DHCPDECLINE, DHCPACK, DHCPNAK, DHCPRELEASE, DHCPINFORM };

typedef struct {
    bool from_usb;
    uint16_t len;
    uint8_t data[MAX_FRAME];
} request_t;

typedef struct {
    bool used;
    uint8_t mac[6];
    uint8_t host;
} lease_t;

static uint8_t s_ap_mac[6];       /* Wi-Fi side source address (as the AP) */
static uint8_t s_usb_src_mac[6];  /* USB side source address (not the Mac's own) */
static avdhcp_send_fn s_send;
static QueueHandle_t s_queue;
static lease_t s_leases[MAX_LEASES];

static inline uint16_t rd16(const uint8_t *p) { return (uint16_t) (p[0] << 8 | p[1]); }
static inline uint32_t rd32(const uint8_t *p) { return (uint32_t) p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static inline void wr16(uint8_t *p, uint16_t v) { p[0] = v >> 8; p[1] = v; }
static inline void wr32(uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }

static uint32_t net_ip(uint8_t host)
{
    return (uint32_t) AVDHCP_NET_A << 24 | AVDHCP_NET_B << 16 | AVDHCP_NET_C << 8 | host;
}

static bool in_subnet(uint32_t ip)
{
    return (ip >> 8) == (net_ip(0) >> 8);
}

/* the UDP part of an IPv4 frame, or NULL; *udp_len set */
static const uint8_t *udp_of(const uint8_t *f, uint16_t len, uint16_t *udp_len)
{
    if (len < ETH_LEN + IP_LEN + UDP_LEN || rd16(f + 12) != 0x0800) return NULL;
    const uint8_t *ip = f + ETH_LEN;
    if ((ip[0] >> 4) != 4 || ip[9] != 17) return NULL;
    uint16_t ihl = (ip[0] & 0x0F) * 4;
    if ((rd16(ip + 6) & 0x3FFF) != 0) return NULL;       /* fragment */
    if (ihl < IP_LEN || len < ETH_LEN + ihl + UDP_LEN) return NULL;
    uint16_t total = rd16(ip + 2);
    if (total < ihl + UDP_LEN || ETH_LEN + total > len) return NULL;
    *udp_len = total - ihl;
    return ip + ihl;
}

bool avdhcp_filter(const uint8_t *frame, uint16_t len, bool from_usb)
{
    uint16_t ulen;
    const uint8_t *udp = udp_of(frame, len, &ulen);
    if (!udp) return false;
    uint16_t sport = rd16(udp), dport = rd16(udp + 2);
    if (dport == 67) {                         /* a client asking: ours to answer */
        if (s_queue && len <= MAX_FRAME) {
            request_t *r = malloc(sizeof(*r));
            if (r) {
                r->from_usb = from_usb;
                r->len = len;
                memcpy(r->data, frame, len);
                if (xQueueSend(s_queue, &r, 0) != pdTRUE) free(r);
            }
        }
        return true;
    }
    return sport == 67 && dport == 68;         /* another server answering */
}

static uint16_t ip_checksum(const uint8_t *p, int n)
{
    uint32_t sum = 0;
    for (int i = 0; i + 1 < n; i += 2) sum += rd16(p + i);
    if (n & 1) sum += p[n - 1] << 8;
    while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
    return (uint16_t) ~sum;
}

static lease_t *lease_find(const uint8_t *mac)
{
    for (int i = 0; i < MAX_LEASES; i++)
        if (s_leases[i].used && memcmp(s_leases[i].mac, mac, 6) == 0) return &s_leases[i];
    return NULL;
}

static bool host_taken(uint8_t host, const uint8_t *except_mac)
{
    for (int i = 0; i < MAX_LEASES; i++)
        if (s_leases[i].used && s_leases[i].host == host && memcmp(s_leases[i].mac, except_mac, 6) != 0)
            return true;
    return false;
}

/* the client's address: the Mac always .1, stations .10 and up (kept by
 * address; wanted: what the client asks for, when free and in range) */
static lease_t *lease_for(const uint8_t *mac, bool from_usb, uint8_t wanted)
{
    lease_t *l = lease_find(mac);
    if (l) return l;
    uint8_t host = 0;
    if (from_usb) {
        host = AVDHCP_HOST_MAC;
    } else if (wanted >= AVDHCP_HOST_FIRST && wanted < AVDHCP_HOST_SERVER && !host_taken(wanted, mac)) {
        host = wanted;
    } else {
        for (int h = AVDHCP_HOST_FIRST; h < AVDHCP_HOST_SERVER; h++)
            if (!host_taken(h, mac)) { host = h; break; }
    }
    if (!host) return NULL;
    for (int i = 0; i < MAX_LEASES; i++) {
        if (!s_leases[i].used) { l = &s_leases[i]; break; }
    }
    if (!l) {                                   /* full: forget the oldest station */
        for (int i = 0; i < MAX_LEASES - 1; i++) s_leases[i] = s_leases[i + 1];
        l = &s_leases[MAX_LEASES - 1];
    }
    l->used = true;
    memcpy(l->mac, mac, 6);
    l->host = host;
    return l;
}

static uint8_t *opt_u32(uint8_t *o, uint8_t code, uint32_t v)
{
    o[0] = code; o[1] = 4; wr32(o + 2, v);
    return o + 6;
}

static void reply(const request_t *rq, const uint8_t *bootp, uint8_t type, uint32_t yiaddr)
{
    uint8_t f[ETH_LEN + IP_LEN + UDP_LEN + BOOTP_FIXED + 4 + 80] = { 0 };
    uint8_t *eth = f, *ip = f + ETH_LEN, *udp = ip + IP_LEN, *b = udp + UDP_LEN;
    const uint8_t *chaddr = bootp + 28;

    /* Ethernet: to the client, from the AP (Wi-Fi) or a board address (USB) */
    memcpy(eth, chaddr, 6);
    memcpy(eth + 6, rq->from_usb ? s_usb_src_mac : s_ap_mac, 6);
    wr16(eth + 12, 0x0800);

    /* BOOTP */
    b[0] = 2;                                   /* reply */
    b[1] = 1; b[2] = 6;                         /* Ethernet, 6-byte address */
    memcpy(b + 4, bootp + 4, 4);                /* xid */
    memcpy(b + 10, bootp + 10, 2);              /* flags */
    wr32(b + 16, yiaddr);
    wr32(b + 20, net_ip(AVDHCP_HOST_SERVER));   /* siaddr */
    memcpy(b + 24, bootp + 24, 4);              /* giaddr */
    memcpy(b + 28, chaddr, 16);
    wr32(b + BOOTP_FIXED, DHCP_MAGIC);

    uint8_t *o = b + BOOTP_FIXED + 4;
    *o++ = 53; *o++ = 1; *o++ = type;
    o = opt_u32(o, 54, net_ip(AVDHCP_HOST_SERVER));
    if (type != DHCPNAK) {
        o = opt_u32(o, 51, LEASE_SECONDS);
        o = opt_u32(o, 58, LEASE_SECONDS / 2);
        o = opt_u32(o, 59, LEASE_SECONDS * 7 / 8);
        o = opt_u32(o, 1, 0xFFFFFF00);
        o = opt_u32(o, 28, net_ip(255));
        if (!rq->from_usb) {
            /* the Vita: the Mac as router and name server (nothing goes
             * further, but some network code wants one). The Mac gets no
             * router, so its Internet stays on its own Wi-Fi. */
            o = opt_u32(o, 3, net_ip(AVDHCP_HOST_MAC));
            o = opt_u32(o, 6, net_ip(AVDHCP_HOST_MAC));
        }
    }
    *o++ = 255;
    int blen = o - b;
    if (blen < 300) blen = 300;                 /* BOOTP minimum */

    /* UDP 67 -> 68, no checksum (allowed in IPv4) */
    wr16(udp, 67); wr16(udp + 2, 68); wr16(udp + 4, UDP_LEN + blen);
    /* IPv4, broadcast: works whatever the client knows yet */
    ip[0] = 0x45; ip[8] = 64; ip[9] = 17;
    wr16(ip + 2, IP_LEN + UDP_LEN + blen);
    wr32(ip + 12, net_ip(AVDHCP_HOST_SERVER));
    wr32(ip + 16, 0xFFFFFFFF);
    wr16(ip + 10, ip_checksum(ip, IP_LEN));

    s_send(rq->from_usb, f, ETH_LEN + IP_LEN + UDP_LEN + blen);
}

static void handle(const request_t *rq)
{
    uint16_t ulen;
    const uint8_t *udp = udp_of(rq->data, rq->len, &ulen);
    if (!udp || ulen < UDP_LEN + BOOTP_FIXED + 4) return;
    const uint8_t *b = udp + UDP_LEN;
    const uint8_t *end = udp + ulen;
    if (b[0] != 1 || b[1] != 1 || b[2] != 6 || rd32(b + BOOTP_FIXED) != DHCP_MAGIC) return;

    uint8_t type = 0;
    uint32_t requested = 0, server = 0;
    for (const uint8_t *o = b + BOOTP_FIXED + 4; o < end && *o != 255;) {
        if (*o == 0) { o++; continue; }
        if (o + 2 > end || o + 2 + o[1] > end) break;
        if (o[0] == 53 && o[1] >= 1) type = o[2];
        if (o[0] == 50 && o[1] >= 4) requested = rd32(o + 2);
        if (o[0] == 54 && o[1] >= 4) server = rd32(o + 2);
        o += 2 + o[1];
    }
    const uint8_t *mac = b + 28;
    uint32_t ciaddr = rd32(b + 12);
    const char *who = rq->from_usb ? "Mac (USB)" : "Wi-Fi";

    if (type == DHCPDISCOVER) {
        uint8_t wanted = in_subnet(requested) ? (uint8_t) requested : 0;
        lease_t *l = lease_for(mac, rq->from_usb, wanted);
        if (!l) { ESP_LOGW(TAG, "%s " MACSTR ": no address left", who, MAC2STR(mac)); return; }
        reply(rq, b, DHCPOFFER, net_ip(l->host));
    } else if (type == DHCPREQUEST) {
        if (server && server != net_ip(AVDHCP_HOST_SERVER)) {
            /* the client chose another server's offer: forget ours */
            lease_t *l = lease_find(mac);
            if (l) l->used = false;
            return;
        }
        uint32_t want = requested ? requested : ciaddr;
        if (!in_subnet(want)) {
            /* an address from another network (Internet Sharing, a box):
             * NAK so the client starts over at once instead of timing out */
            ESP_LOGI(TAG, "%s " MACSTR " asks for %lu.%lu.%lu.%lu: not here, NAK", who, MAC2STR(mac),
                     (unsigned long) (want >> 24), (unsigned long) ((want >> 16) & 255),
                     (unsigned long) ((want >> 8) & 255), (unsigned long) (want & 255));
            reply(rq, b, DHCPNAK, 0);
            return;
        }
        lease_t *l = lease_for(mac, rq->from_usb, (uint8_t) want);
        if (!l || net_ip(l->host) != want) {
            reply(rq, b, DHCPNAK, 0);
            return;
        }
        reply(rq, b, DHCPACK, want);
        ESP_LOGI(TAG, "%s " MACSTR " -> %d.%d.%d.%d", who, MAC2STR(mac),
                 AVDHCP_NET_A, AVDHCP_NET_B, AVDHCP_NET_C, l->host);
    } else if (type == DHCPRELEASE) {
        lease_t *l = lease_find(mac);
        if (l && !rq->from_usb) l->used = false;
    }
}

bool avdhcp_mac_has_address(void)
{
    for (int i = 0; i < MAX_LEASES; i++)
        if (s_leases[i].used && s_leases[i].host == AVDHCP_HOST_MAC) return true;
    return false;
}

static void dhcp_task(void *arg)
{
    (void) arg;
    for (;;) {
        request_t *r;
        if (xQueueReceive(s_queue, &r, portMAX_DELAY) == pdTRUE) {
            handle(r);
            free(r);
        }
    }
}

void avdhcp_init(const uint8_t ap_mac[6], avdhcp_send_fn send)
{
    memcpy(s_ap_mac, ap_mac, 6);
    memcpy(s_usb_src_mac, ap_mac, 6);
    s_usb_src_mac[0] |= 0x02;                   /* locally administered */
    s_usb_src_mac[5] ^= 0x55;
    s_send = send;
    s_queue = xQueueCreate(8, sizeof(request_t *));
    xTaskCreate(dhcp_task, "avdhcp", 4096, NULL, 5, NULL);
    ESP_LOGI(TAG, "addresses %d.%d.%d.0/24: Mac .%d, Vita .%d and up", AVDHCP_NET_A, AVDHCP_NET_B,
             AVDHCP_NET_C, AVDHCP_HOST_MAC, AVDHCP_HOST_FIRST);
}
