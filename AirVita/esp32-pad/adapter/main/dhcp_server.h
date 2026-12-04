/*
 * AirVita Pad - small DHCP server for the "no router" link
 *
 * The board bridges Ethernet frames between its USB network card (the Mac)
 * and its Wi-Fi access point (the Vita). Nobody else hands out addresses on
 * that link, so the board answers DHCP itself, on both sides:
 *   - the Mac (USB side) gets AVDHCP_NET.1, with no router, so its Internet
 *     keeps going through its own Wi-Fi;
 *   - each Wi-Fi station (the Vita) gets AVDHCP_NET.10 and up.
 *
 * Copyright (c) 2026 AirVita contributors. GPL-3.0-or-later.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

/* 192.168.77.0/24: rarely used by home routers */
#define AVDHCP_NET_A 192
#define AVDHCP_NET_B 168
#define AVDHCP_NET_C 77
#define AVDHCP_HOST_MAC    1    /* the Mac, on USB */
#define AVDHCP_HOST_FIRST  10   /* first address for Wi-Fi stations */
#define AVDHCP_HOST_SERVER 254  /* the board's own address (DHCP only) */

/* sends a frame the server built: to the Mac (to_usb) or on the air */
typedef void (*avdhcp_send_fn)(bool to_usb, const uint8_t *frame, uint16_t len);

/* ap_mac: the access point's address (also the Mac's USB card address) */
void avdhcp_init(const uint8_t ap_mac[6], avdhcp_send_fn send);

/* to call on every frame before forwarding it: true means the frame is DHCP
 * and must NOT be forwarded (a client's request, queued for the server, or
 * another server's answer, which would fight with ours) */
bool avdhcp_filter(const uint8_t *frame, uint16_t len, bool from_usb);

/* the Mac (USB side) has been given its address */
bool avdhcp_mac_has_address(void);
