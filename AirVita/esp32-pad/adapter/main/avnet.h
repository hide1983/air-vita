/*
 * AirVita Pad - what the board's own small network services share
 * (DHCP server, controller, log): addresses and a UDP frame builder.
 *
 * The board has no IP stack: it bridges Ethernet frames between USB (Mac)
 * and its Wi-Fi access point (Vita) and answers a few things itself, as
 * 192.168.77.254.
 *
 * Copyright (c) 2026 AirVita contributors. GPL-3.0-or-later.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define AVNET_PAD_DATA_PORT      47820   /* buttons sent by the Vita */
#define AVNET_PAD_DISCOVERY_PORT 47821   /* the Vita looking for the adapter */
#define AVNET_LOG_PORT           47822   /* board log, broadcast to the Mac */

#define AVNET_ETH_LEN 14
#define AVNET_IP_LEN  20
#define AVNET_UDP_LEN 8
#define AVNET_HDR_LEN (AVNET_ETH_LEN + AVNET_IP_LEN + AVNET_UDP_LEN)

extern uint8_t avnet_ap_mac[6];    /* Wi-Fi side source address (and the Mac's USB card) */
extern uint8_t avnet_usb_mac[6];   /* the board's own address on the USB side */
extern uint32_t avnet_board_ip;    /* 192.168.77.254 */

void avnet_init(const uint8_t ap_mac[6]);

static inline uint16_t avnet_rd16(const uint8_t *p) { return (uint16_t) (p[0] << 8 | p[1]); }
static inline uint32_t avnet_rd32(const uint8_t *p)
{
    return (uint32_t) p[0] << 24 | (uint32_t) p[1] << 16 | (uint32_t) p[2] << 8 | p[3];
}
static inline void avnet_wr16(uint8_t *p, uint16_t v) { p[0] = v >> 8; p[1] = (uint8_t) v; }
static inline void avnet_wr32(uint8_t *p, uint32_t v)
{
    p[0] = v >> 24; p[1] = (uint8_t) (v >> 16); p[2] = (uint8_t) (v >> 8); p[3] = (uint8_t) v;
}

uint16_t avnet_checksum(const uint8_t *p, int n, uint32_t initial);

/* the UDP header of an IPv4 frame (NULL if it is not one); *udp_len is the
 * UDP length (header included) */
const uint8_t *avnet_udp_of(const uint8_t *frame, uint16_t len, uint16_t *udp_len);

/* builds an Ethernet + IPv4 + UDP frame around payload (already copied at
 * f + AVNET_HDR_LEN, or copied here when payload != NULL); returns its length */
uint16_t avnet_build_udp(uint8_t *f, const uint8_t dst_mac[6], const uint8_t src_mac[6], uint32_t src_ip,
                         uint16_t src_port, uint32_t dst_ip, uint16_t dst_port, const void *payload,
                         uint16_t payload_len);

/* sending (usbnet_proto.c) */
void avnet_send_usb(const uint8_t *frame, uint16_t len);
void avnet_send_wifi(const uint8_t *frame, uint16_t len);
bool avnet_usb_up(void);
