/*
 * AirVita Pad - shared network helpers (see avnet.h)
 *
 * Copyright (c) 2026 AirVita contributors. GPL-3.0-or-later.
 */
#include "avnet.h"

#include <string.h>

#include "dhcp_server.h"

uint8_t avnet_ap_mac[6];
uint8_t avnet_usb_mac[6];
uint32_t avnet_board_ip;

void avnet_init(const uint8_t ap_mac[6])
{
    memcpy(avnet_ap_mac, ap_mac, 6);
    memcpy(avnet_usb_mac, ap_mac, 6);
    avnet_usb_mac[0] |= 0x02;                   /* locally administered */
    avnet_usb_mac[5] ^= 0x55;
    avnet_board_ip = (uint32_t) AVDHCP_NET_A << 24 | AVDHCP_NET_B << 16 | AVDHCP_NET_C << 8 | AVDHCP_HOST_SERVER;
}

uint16_t avnet_checksum(const uint8_t *p, int n, uint32_t sum)
{
    for (int i = 0; i + 1 < n; i += 2) sum += avnet_rd16(p + i);
    if (n & 1) sum += (uint32_t) p[n - 1] << 8;
    while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
    return (uint16_t) ~sum;
}

const uint8_t *avnet_udp_of(const uint8_t *f, uint16_t len, uint16_t *udp_len)
{
    if (len < AVNET_HDR_LEN || avnet_rd16(f + 12) != 0x0800) return NULL;
    const uint8_t *ip = f + AVNET_ETH_LEN;
    if ((ip[0] >> 4) != 4 || ip[9] != 17) return NULL;
    uint16_t ihl = (ip[0] & 0x0F) * 4;
    if ((avnet_rd16(ip + 6) & 0x3FFF) != 0) return NULL;      /* fragment */
    if (ihl < AVNET_IP_LEN || len < AVNET_ETH_LEN + ihl + AVNET_UDP_LEN) return NULL;
    uint16_t total = avnet_rd16(ip + 2);
    if (total < ihl + AVNET_UDP_LEN || AVNET_ETH_LEN + total > len) return NULL;
    *udp_len = total - ihl;
    return ip + ihl;
}

uint16_t avnet_build_udp(uint8_t *f, const uint8_t dst_mac[6], const uint8_t src_mac[6], uint32_t src_ip,
                         uint16_t src_port, uint32_t dst_ip, uint16_t dst_port, const void *payload,
                         uint16_t payload_len)
{
    uint8_t *ip = f + AVNET_ETH_LEN, *udp = ip + AVNET_IP_LEN;
    if (payload) memcpy(udp + AVNET_UDP_LEN, payload, payload_len);
    memcpy(f, dst_mac, 6);
    memcpy(f + 6, src_mac, 6);
    avnet_wr16(f + 12, 0x0800);

    memset(ip, 0, AVNET_IP_LEN);
    ip[0] = 0x45;
    avnet_wr16(ip + 2, AVNET_IP_LEN + AVNET_UDP_LEN + payload_len);
    ip[8] = 64;
    ip[9] = 17;
    avnet_wr32(ip + 12, src_ip);
    avnet_wr32(ip + 16, dst_ip);
    avnet_wr16(ip + 10, avnet_checksum(ip, AVNET_IP_LEN, 0));

    uint16_t ulen = AVNET_UDP_LEN + payload_len;
    avnet_wr16(udp, src_port);
    avnet_wr16(udp + 2, dst_port);
    avnet_wr16(udp + 4, ulen);
    avnet_wr16(udp + 6, 0);
    /* pseudo-header: addresses, protocol, length */
    uint32_t sum = (src_ip >> 16) + (src_ip & 0xFFFF) + (dst_ip >> 16) + (dst_ip & 0xFFFF) + 17 + ulen;
    uint16_t c = avnet_checksum(udp, ulen, sum);
    avnet_wr16(udp + 6, c ? c : 0xFFFF);
    return AVNET_HDR_LEN + payload_len;
}
