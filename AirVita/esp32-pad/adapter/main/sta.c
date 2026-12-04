/*
 * AirVita Pad - the box side (see sta.h)
 *
 * Joining the box: what recent boxes ask for (WPA3 "hash-to-element" as well
 * as the older method, protected management frames, old WPA/TKIP too), as the
 * Arduino firmware does. Small boards sometimes cannot finish the connection
 * at full transmit power: after two failures, every other try is at reduced
 * power.
 *
 * Looking for the box makes the radio leave the access point's channel for a
 * moment: while a Vita is on the board's own Wi-Fi and the box is not there
 * (travelling), the board stops looking, so the picture does not stutter.
 *
 * Copyright (c) 2026 AirVita contributors. GPL-3.0-or-later.
 */
#include "sta.h"

#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_event.h"
#include "esp_flash.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "lwip/sockets.h"

#include "avnet.h"
#include "pad.h"

static const char *TAG = "AVSTA";

/* "avcfg" sector written by the installer:
 *   AVCFG01: magic 8, box ssid 33, box password 65, name 32, crc 4          (142)
 *   AVCFG02: the same, then the board's own Wi-Fi: ssid 33, password 65,
 *            crc 4 (of the 236 bytes before it)                            (240) */
#define AVCFG_OFFSET 0x290000
#define AVCFG_SIZE   240
#define AP_DEFAULT_SSID     "AirVita-Pad"
#define AP_DEFAULT_PASSWORD "airvita2026"

#define RETRY_MS         10000  /* box not found: try again */
#define LOW_POWER_DBM4   34     /* 8.5 dBm, in 0.25 dBm units */
#define FULL_POWER_DBM4  78     /* 19.5 dBm */

static char s_ssid[33], s_password[65], s_name[32] = "AirVita Pad";
static char s_ap_ssid[33] = AP_DEFAULT_SSID, s_ap_password[65] = AP_DEFAULT_PASSWORD;
static bool s_configured;
static esp_netif_t *s_netif;
static volatile bool s_connected, s_connecting;
static volatile uint16_t s_reason;
static volatile uint32_t s_ip;
static volatile int64_t s_last_try_us;
static int s_failures;
static int s_data_sock = -1, s_disc_sock = -1;

static uint32_t crc32_calc(const uint8_t *d, size_t n)
{
    uint32_t crc = 0xFFFFFFFF;
    for (size_t i = 0; i < n; i++) {
        crc ^= d[i];
        for (int k = 0; k < 8; k++) crc = (crc >> 1) ^ (0xEDB88320 & (0 - (crc & 1)));
    }
    return ~crc;
}

static uint32_t rd_le32(const uint8_t *p)
{
    return (uint32_t) p[0] | (uint32_t) p[1] << 8 | (uint32_t) p[2] << 16 | (uint32_t) p[3] << 24;
}

bool sta_load_config(void)
{
    uint8_t b[AVCFG_SIZE];
    if (esp_flash_read(esp_flash_default_chip, b, AVCFG_OFFSET, sizeof(b)) != ESP_OK) return false;
    int v2 = !memcmp(b, "AVCFG02", 8);
    if (!v2 && memcmp(b, "AVCFG01", 8) != 0) {
        ESP_LOGW(TAG, "no settings from the installer: own Wi-Fi \"%s\" only, no box", s_ap_ssid);
        return false;
    }
    int crc_at = v2 ? 236 : 138;
    if (rd_le32(b + crc_at) != crc32_calc(b, crc_at)) {
        ESP_LOGW(TAG, "avcfg damaged: own Wi-Fi \"%s\" only, no box", s_ap_ssid);
        return false;
    }
    memcpy(s_ssid, b + 8, 32);
    memcpy(s_password, b + 41, 64);
    if (b[106]) memcpy(s_name, b + 106, 31);
    if (v2) {
        if (b[138]) {
            memset(s_ap_ssid, 0, sizeof(s_ap_ssid));
            memcpy(s_ap_ssid, b + 138, 32);
        }
        if (strnlen((const char *) b + 171, 64) >= 8) {
            memset(s_ap_password, 0, sizeof(s_ap_password));
            memcpy(s_ap_password, b + 171, 64);
        }
    }
    s_configured = s_ssid[0] != 0;
    ESP_LOGI(TAG, "box \"%s\", own Wi-Fi \"%s\", adapter name \"%s\"", s_configured ? s_ssid : "(none)",
             s_ap_ssid, s_name);
    return s_configured;
}

const char *sta_ap_ssid(void) { return s_ap_ssid; }
const char *sta_ap_password(void) { return s_ap_password; }
bool sta_configured(void) { return s_configured; }
bool sta_connected(void) { return s_connected; }
uint16_t sta_reason(void) { return s_reason; }
const char *sta_ssid(void) { return s_ssid; }
uint32_t sta_ip(void) { return s_ip; }

const char *sta_pad_name(void) { return s_name; }

static void try_connect(void)
{
    s_last_try_us = esp_timer_get_time();
    s_connecting = true;
    if (s_failures >= 2) esp_wifi_set_max_tx_power((s_failures & 1) ? LOW_POWER_DBM4 : FULL_POWER_DBM4);
    esp_wifi_connect();
}

static void event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void) arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        try_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_CONNECTED) {
        wifi_event_sta_connected_t *e = data;
        ESP_LOGI(TAG, "joined the box \"%s\" (channel %d): the board's own Wi-Fi follows that channel",
                 s_ssid, e->channel);
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t *e = data;
        bool was = s_connected;
        s_connected = false;
        s_connecting = false;
        s_ip = 0;
        s_reason = e->reason;
        s_failures++;
        if (was) ESP_LOGW(TAG, "box \"%s\" lost (reason %d)", s_ssid, e->reason);
        else if (s_failures <= 3 || s_failures % 30 == 0)
            ESP_LOGI(TAG, "box \"%s\" not joined (reason %d, try %d)", s_ssid, e->reason, s_failures);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *e = data;
        s_ip = ntohl(e->ip_info.ip.addr);
        s_connected = true;
        s_connecting = false;
        s_failures = 0;
        s_reason = 0;
        ESP_LOGI(TAG, "on the box network: " IPSTR " (the Vita finds the controller there too)",
                 IP2STR(&e->ip_info.ip));
    }
}

void sta_create_netif(void)
{
    ESP_ERROR_CHECK(esp_netif_init());
    s_netif = esp_netif_create_default_wifi_sta();
    esp_netif_set_hostname(s_netif, "airvita-pad");
}

void sta_configure(void)
{
    if (!s_configured) return;
    wifi_config_t c = { 0 };
    memcpy(c.sta.ssid, s_ssid, sizeof(c.sta.ssid));
    memcpy(c.sta.password, s_password, sizeof(c.sta.password));
    c.sta.threshold.authmode = s_password[0] ? WIFI_AUTH_WPA_PSK : WIFI_AUTH_OPEN;
    c.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
    c.sta.pmf_cfg.capable = true;
    c.sta.pmf_cfg.required = false;
    c.sta.scan_method = WIFI_FAST_SCAN;
    c.sta.failure_retry_cnt = 1;
    esp_wifi_set_config(WIFI_IF_STA, &c);
}

void sta_send(uint32_t ip, uint16_t port, const char *text, uint16_t len)
{
    if (s_data_sock < 0 || !s_connected) return;
    struct sockaddr_in to = { 0 };
    to.sin_family = AF_INET;
    to.sin_port = htons(port);
    to.sin_addr.s_addr = htonl(ip);
    sendto(s_data_sock, text, len, 0, (struct sockaddr *) &to, sizeof(to));
}

static int open_udp(uint16_t port)
{
    int s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s < 0) return -1;
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    setsockopt(s, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));
    struct sockaddr_in a = { 0 };
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(s, (struct sockaddr *) &a, sizeof(a)) < 0) {
        close(s);
        return -1;
    }
    return s;
}

static void sta_task(void *arg)
{
    (void) arg;
    s_data_sock = open_udp(AVNET_PAD_DATA_PORT);
    s_disc_sock = open_udp(AVNET_PAD_DISCOVERY_PORT);
    if (s_data_sock < 0 || s_disc_sock < 0) ESP_LOGE(TAG, "controller sockets not open");
    uint8_t buf[128];
    for (;;) {
        fd_set fds;
        FD_ZERO(&fds);
        int maxfd = -1;
        if (s_data_sock >= 0) { FD_SET(s_data_sock, &fds); maxfd = s_data_sock; }
        if (s_disc_sock >= 0) { FD_SET(s_disc_sock, &fds); if (s_disc_sock > maxfd) maxfd = s_disc_sock; }
        struct timeval tv = { .tv_sec = 0, .tv_usec = 200000 };
        int n = maxfd >= 0 ? select(maxfd + 1, &fds, NULL, NULL, &tv) : (vTaskDelay(pdMS_TO_TICKS(200)), 0);
        for (int i = 0; n > 0 && i < 2; i++) {
            int s = i == 0 ? s_data_sock : s_disc_sock;
            if (s < 0 || !FD_ISSET(s, &fds)) continue;
            struct sockaddr_in from;
            socklen_t fl = sizeof(from);
            int r = recvfrom(s, buf, sizeof(buf), 0, (struct sockaddr *) &from, &fl);
            if (r <= 0) continue;
            pad_peer_t peer = { .sta = true, .ip = ntohl(from.sin_addr.s_addr), .port = ntohs(from.sin_port) };
            pad_message(&peer, buf, (uint16_t) r, s == s_disc_sock);
        }

        /* look for the box again, unless a Vita is on the board's own Wi-Fi */
        if (s_configured && !s_connected && !s_connecting &&
            esp_timer_get_time() - s_last_try_us > (int64_t) RETRY_MS * 1000) {
            wifi_sta_list_t list = { 0 };
            esp_wifi_ap_get_sta_list(&list);
            if (list.num == 0) try_connect();
        }
    }
}

void sta_start(void)
{
    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, event_handler, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, event_handler, NULL);
    xTaskCreate(sta_task, "sta", 4096, NULL, 5, NULL);
}

void sta_status(char *out, int out_len)
{
    if (!s_configured) {
        snprintf(out, out_len, "box: not configured");
    } else if (s_connected) {
        wifi_ap_record_t ap;
        int rssi = esp_wifi_sta_get_ap_info(&ap) == ESP_OK ? ap.rssi : 0;
        snprintf(out, out_len, "box: \"%s\" %lu.%lu.%lu.%lu rssi %d", s_ssid, (unsigned long) (s_ip >> 24),
                 (unsigned long) ((s_ip >> 16) & 255), (unsigned long) ((s_ip >> 8) & 255),
                 (unsigned long) (s_ip & 255), rssi);
    } else {
        snprintf(out, out_len, "box: \"%s\" not joined (reason %u, %d tries)", s_ssid, (unsigned) s_reason,
                 s_failures);
    }
}
