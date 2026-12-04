/*
 * AirVita Pad - the box side: while the board keeps its own Wi-Fi (access
 * point, "no router" mode), it also joins the home box with the name and
 * password the installer wrote in the "avcfg" sector (0x290000). The Vita can
 * then use the controller from either network: the box, or the board's own.
 *
 * Copyright (c) 2026 AirVita contributors. GPL-3.0-or-later.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

/* reads avcfg (box and own Wi-Fi); to call before the Wi-Fi starts.
 * false: no box configured (own Wi-Fi only) */
bool sta_load_config(void);
/* name given by the installer ("AirVita Pad" if none) */
const char *sta_pad_name(void);
/* the board's own Wi-Fi (installer's choice, else AirVita-Pad / airvita2026) */
const char *sta_ap_ssid(void);
const char *sta_ap_password(void);
/* state of the box side */
bool sta_configured(void);
bool sta_connected(void);
uint16_t sta_reason(void);      /* last disconnection reason (ESP-IDF), 0 if none */
const char *sta_ssid(void);
uint32_t sta_ip(void);          /* host order, 0 if none */

/* creates the station interface (before esp_wifi_init) */
void sta_create_netif(void);
/* the station part of the Wi-Fi configuration (after esp_wifi_set_mode) */
void sta_configure(void);
/* controller sockets and reconnection, once the Wi-Fi has started */
void sta_start(void);

/* a text answer to a Vita on the box network (from the data port) */
void sta_send(uint32_t ip, uint16_t port, const char *text, uint16_t len);

void sta_status(char *out, int out_len);
