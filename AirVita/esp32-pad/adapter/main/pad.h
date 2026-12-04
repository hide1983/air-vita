/*
 * AirVita Pad - the controller part of the "no router" adapter: the Vita
 * sends its buttons to the board (UDP, 192.168.77.254), the board is a wired
 * DualShock 4 for the Mac, on the same USB plug as the network card.
 * Same protocol as the Arduino firmware (airvita_pad.ino).
 *
 * Copyright (c) 2026 AirVita contributors. GPL-3.0-or-later.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

extern const uint8_t pad_ds4_report_descriptor[];
extern const uint16_t pad_ds4_report_descriptor_len;

/* where a Vita talks from: the board's own Wi-Fi (raw frames, the Vita's
 * hardware address known) or the box network (sockets, sta.c) */
typedef struct {
    bool sta;
    uint8_t mac[6];
    uint32_t ip;          /* host order */
    uint16_t port;
} pad_peer_t;

void pad_init(void);

/* a datagram for the controller: discovery (port 47821) or buttons (47820) */
void pad_message(const pad_peer_t *from, const uint8_t *data, uint16_t n, bool discovery);

/* frames received by the access point: true if they were for the board
 * (controller packets, the Vita looking for the adapter, ARP for the board's
 * address) and must not go to the Mac */
bool pad_filter_wifi(const uint8_t *frame, uint16_t len);

/* the Vita sends its buttons now (AirVita in front); via_box: through the box */
bool pad_alive(bool *via_box);
bool pad_paired(void);

/* one-line state for the log */
void pad_status(char *out, int out_len);
