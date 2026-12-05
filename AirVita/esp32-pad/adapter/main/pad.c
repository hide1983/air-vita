/*
 * AirVita Pad - controller over the adapter's own Wi-Fi (see pad.h)
 *
 * Protocol version 2, signed packets (common/avsec.h):
 *   discovery, Vita -> broadcast:47821  "AVPAD? 2\n"
 *             board -> Vita             "AVPAD! 2 <data port> <paired 0|1> <name>\n"
 *   pairing,   Vita -> board:47820      "AVKEY 2 <key>\n" (only while not paired)
 *   input,     Vita -> board:47820      avsec_pad_packet_t, ~100 per second
 *   status,    board -> Vita (1 per s)  "AVPAD+ 2 usb=<0|1> paired=<0|1>\n"
 *                                    or "AVPAD- 2 other-vita\n"
 * The first Vita key received is remembered (in NVS, same place as the token
 * of the version 1 firmware: an adapter already paired stays paired); every
 * packet must carry that Vita's id and signature. Hold BOOT 3 s to forget it.
 *
 * Copyright (c) 2026 AirVita contributors. GPL-3.0-or-later.
 */
#include "pad.h"

#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_timer.h"
#include "nvs.h"
#include "tusb.h"

#include "avnet.h"
#include "avsec.h"
#include "sta.h"

static const char *TAG = "AVPAD";

#define PAD_FAILSAFE_MS 900
#define PAD_RESET_GPIO  GPIO_NUM_0

/* ------------------------------------------------------------------ */
/* DualShock 4 (USB) report descriptor, as in airvita_pad.ino          */
/* ------------------------------------------------------------------ */

const uint8_t pad_ds4_report_descriptor[] = {
    0x05, 0x01, 0x09, 0x05, 0xA1, 0x01,
    0x85, 0x01,
    0x09, 0x30, 0x09, 0x31, 0x09, 0x32, 0x09, 0x35,
    0x15, 0x00, 0x26, 0xFF, 0x00, 0x75, 0x08, 0x95, 0x04, 0x81, 0x02,
    0x09, 0x39,
    0x15, 0x00, 0x25, 0x07, 0x35, 0x00, 0x46, 0x3B, 0x01, 0x65, 0x14,
    0x75, 0x04, 0x95, 0x01, 0x81, 0x42,
    0x65, 0x00,
    0x05, 0x09, 0x19, 0x01, 0x29, 0x0E,
    0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x0E, 0x81, 0x02,
    0x06, 0x00, 0xFF, 0x09, 0x20,
    0x75, 0x06, 0x95, 0x01, 0x15, 0x00, 0x25, 0x7F, 0x81, 0x02,
    0x05, 0x01, 0x09, 0x33, 0x09, 0x34,
    0x15, 0x00, 0x26, 0xFF, 0x00, 0x75, 0x08, 0x95, 0x02, 0x81, 0x02,
    0x06, 0x00, 0xFF, 0x09, 0x21, 0x95, 0x36, 0x81, 0x02,
    0x85, 0x05, 0x09, 0x22, 0x95, 0x1F, 0x91, 0x02,
    0x85, 0x04, 0x09, 0x23, 0x95, 0x24, 0xB1, 0x02,
    0x85, 0x02, 0x09, 0x24, 0x95, 0x24, 0xB1, 0x02,
    0x85, 0x08, 0x09, 0x25, 0x95, 0x03, 0xB1, 0x02,
    0x85, 0x10, 0x09, 0x26, 0x95, 0x04, 0xB1, 0x02,
    0x85, 0x11, 0x09, 0x27, 0x95, 0x02, 0xB1, 0x02,
    0x85, 0x12, 0x06, 0x02, 0xFF, 0x09, 0x21, 0x95, 0x0F, 0xB1, 0x02,
    0x85, 0x13, 0x09, 0x22, 0x95, 0x16, 0xB1, 0x02,
    0x85, 0x14, 0x06, 0x05, 0xFF, 0x09, 0x20, 0x95, 0x10, 0xB1, 0x02,
    0x85, 0x15, 0x09, 0x21, 0x95, 0x2C, 0xB1, 0x02,
    0x06, 0x80, 0xFF,
    0x85, 0x81, 0x09, 0x21, 0x95, 0x06, 0xB1, 0x02,
    0x85, 0xA3, 0x09, 0x43, 0x95, 0x30, 0xB1, 0x02,
    0xC0,
};
const uint16_t pad_ds4_report_descriptor_len = sizeof(pad_ds4_report_descriptor);

static const struct { uint8_t id; uint8_t size; } feature_sizes[] = {
    { 0x02, 36 }, { 0x04, 36 }, { 0x08, 3 }, { 0x10, 4 }, { 0x11, 2 }, { 0x12, 15 },
    { 0x13, 22 }, { 0x14, 16 }, { 0x15, 44 }, { 0x81, 6 }, { 0xA3, 48 },
};

/* ------------------------------------------------------------------ */
/* packet from the Vita                                                */
/* ------------------------------------------------------------------ */

typedef avsec_pad_packet_t pad_packet_t;   /* "AVP2", signed */

enum {
    VITA_SELECT = 0x0001, VITA_L3 = 0x0002, VITA_R3 = 0x0004, VITA_START = 0x0008,
    VITA_UP = 0x0010, VITA_RIGHT = 0x0020, VITA_DOWN = 0x0040, VITA_LEFT = 0x0080,
    VITA_L = 0x0100, VITA_R = 0x0200, VITA_L1 = 0x0400, VITA_R1 = 0x0800,
    VITA_TRIANGLE = 0x1000, VITA_CIRCLE = 0x2000, VITA_CROSS = 0x4000, VITA_SQUARE = 0x8000,
};
enum {
    TOUCH_ZL = 1 << 0, TOUCH_L3 = 1 << 1, TOUCH_HOME = 1 << 2, TOUCH_CAPTURE = 1 << 3,
    TOUCH_R3 = 1 << 4, TOUCH_ZR = 1 << 5, TOUCH_SWAP_LEFT = 1 << 6, TOUCH_SWAP_RIGHT = 1 << 7,
};

/* ------------------------------------------------------------------ */

static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static pad_packet_t s_state;          /* last accepted packet */
static bool s_have_state;
static uint32_t s_last_packet_ms;
static uint8_t s_token[16];           /* the paired Vita's key */
static uint8_t s_id[AVSEC_ID_LEN];
static avsec_replay_t s_replay;
static bool s_paired;
static bool s_save_token;             /* new pairing to write (not from the Wi-Fi task) */
static pad_peer_t s_vita;              /* where the paired Vita talks from */
static uint32_t s_last_rejected_ms;
static uint8_t s_controller_mac[6];
static uint32_t s_packets_ok, s_packets_rejected, s_reports_sent, s_gaps, s_max_gap_ms;

static uint32_t now_ms(void) { return (uint32_t) (esp_timer_get_time() / 1000); }

static void send_text(const pad_peer_t *to, const char *text)
{
    uint16_t n = (uint16_t) strnlen(text, 127);
    if (to->sta) {
        sta_send(to->ip, to->port, text, n);
        return;
    }
    uint8_t f[AVNET_HDR_LEN + 128];
    uint16_t len = avnet_build_udp(f, to->mac, avnet_ap_mac, avnet_board_ip, AVNET_PAD_DATA_PORT, to->ip,
                                   to->port, text, n);
    avnet_send_wifi(f, len);
}

/* ARP request for the board's address: answer as the access point */
static bool handle_arp(const uint8_t *f, uint16_t len)
{
    if (len < 42 || avnet_rd16(f + 12) != 0x0806) return false;
    const uint8_t *a = f + 14;
    if (avnet_rd16(a) != 1 || avnet_rd16(a + 2) != 0x0800 || a[4] != 6 || a[5] != 4) return false;
    if (avnet_rd32(a + 24) != avnet_board_ip) return false;
    if (avnet_rd16(a + 6) != 1) return true;    /* a reply about us: keep it here */
    uint8_t r[42];
    memcpy(r, a + 8, 6);                        /* to the asker */
    memcpy(r + 6, avnet_ap_mac, 6);
    avnet_wr16(r + 12, 0x0806);
    uint8_t *p = r + 14;
    avnet_wr16(p, 1); avnet_wr16(p + 2, 0x0800); p[4] = 6; p[5] = 4;
    avnet_wr16(p + 6, 2);                       /* reply */
    memcpy(p + 8, avnet_ap_mac, 6);
    avnet_wr32(p + 14, avnet_board_ip);
    memcpy(p + 18, a + 8, 10);                  /* asker's address and IP */
    avnet_send_wifi(r, sizeof(r));
    return true;
}

static void handle_key(const pad_peer_t *from, const uint8_t *data, uint16_t n)
{
    /* "AVKEY 2 <32 hex>" */
    uint8_t key[AVSEC_KEY_LEN];
    if (n < 8 + AVSEC_KEY_LEN * 2 || memcmp(data, "AVKEY 2 ", 8) ||
        avsec_unhex((const char *) data + 8, key, sizeof(key))) {
        s_packets_rejected++;
        return;
    }
    if (s_paired) {
        if (!avsec_equal(key, s_token, sizeof(key))) send_text(from, "AVPAD- 2 other-vita\n");
        return;
    }
    taskENTER_CRITICAL(&s_lock);
    memcpy(s_token, key, sizeof(key));
    avsec_id(s_token, s_id);
    memset(&s_replay, 0, sizeof(s_replay));
    s_paired = true;
    s_save_token = true;
    taskEXIT_CRITICAL(&s_lock);
    ESP_LOGI(TAG, "paired with a Vita (key received)");
}

static void handle_packet(const pad_peer_t *from, const uint8_t *data, uint16_t n)
{
    if (n >= 8 && !memcmp(data, "AVKEY ", 6)) {
        handle_key(from, data, n);
        return;
    }
    pad_packet_t p;
    if (n != sizeof(p) || memcmp(data, "AVP2", 4)) {
        s_packets_rejected++;
        return;
    }
    memcpy(&p, data, sizeof(p));
    uint32_t now = now_ms();
    if (!s_paired || !avsec_equal(p.id, s_id, sizeof(s_id)) || !avsec_packet_check(s_token, data)) {
        s_packets_rejected++;
        if (s_paired && now - s_last_rejected_ms > 1000) {
            s_last_rejected_ms = now;
            send_text(from, "AVPAD- 2 other-vita\n");
        }
        return;
    }
    taskENTER_CRITICAL(&s_lock);
    bool fresh = avsec_replay_accept(&s_replay, p.session, p.seq);
    bool moved = fresh && s_have_state && (s_vita.sta != from->sta || s_vita.ip != from->ip);
    if (fresh) {
        if (s_have_state && !moved && now - s_last_packet_ms > 100) {
            uint32_t gap = now - s_last_packet_ms;
            s_gaps++;
            if (gap > s_max_gap_ms) s_max_gap_ms = gap;
        }
        s_state = p;
        s_have_state = true;
        s_last_packet_ms = now;
        s_vita = *from;
        s_packets_ok++;
    }
    taskEXIT_CRITICAL(&s_lock);
    if (moved) ESP_LOGI(TAG, "the Vita now talks through %s", from->sta ? "the box" : "the board's own Wi-Fi");
}

void pad_message(const pad_peer_t *from, const uint8_t *data, uint16_t n, bool discovery)
{
    if (discovery) {
        if (n >= 7 && !memcmp(data, "AVPAD? ", 7)) {
            char reply[80];
            snprintf(reply, sizeof(reply), "AVPAD! 2 %d %d %s\n", AVNET_PAD_DATA_PORT, s_paired ? 1 : 0,
                     sta_pad_name());
            send_text(from, reply);
        }
        return;
    }
    handle_packet(from, data, n);
}

bool pad_filter_wifi(const uint8_t *f, uint16_t len)
{
    if (handle_arp(f, len)) return true;
    uint16_t ulen;
    const uint8_t *udp = avnet_udp_of(f, len, &ulen);
    if (!udp) {
        /* anything else addressed to the board's IP is not for the Mac */
        return len >= 34 && avnet_rd16(f + 12) == 0x0800 && avnet_rd32(f + 30) == avnet_board_ip;
    }
    const uint8_t *ip = f + AVNET_ETH_LEN;
    uint32_t src_ip = avnet_rd32(ip + 12), dst_ip = avnet_rd32(ip + 16);
    uint16_t sport = avnet_rd16(udp), dport = avnet_rd16(udp + 2);
    const uint8_t *data = udp + AVNET_UDP_LEN;
    uint16_t n = ulen - AVNET_UDP_LEN;

    pad_peer_t peer = { .sta = false, .ip = src_ip, .port = sport };
    memcpy(peer.mac, f + 6, 6);
    if (dport == AVNET_PAD_DISCOVERY_PORT) {
        pad_message(&peer, data, n, true);
        return true;
    }
    if (dst_ip != avnet_board_ip) return false;
    if (dport == AVNET_PAD_DATA_PORT) pad_message(&peer, data, n, false);
    return true;
}

/* ------------------------------------------------------------------ */
/* Vita state -> DS4 input report (63 bytes after the report id)       */
/* ------------------------------------------------------------------ */

static uint8_t report_counter;
static uint16_t sensor_timestamp;

static uint8_t dpad_hat(uint32_t b)
{
    bool up = b & VITA_UP, down = b & VITA_DOWN, left = b & VITA_LEFT, right = b & VITA_RIGHT;
    if (up && right) return 1;
    if (down && right) return 3;
    if (down && left) return 5;
    if (up && left) return 7;
    if (up) return 0;
    if (right) return 2;
    if (down) return 4;
    if (left) return 6;
    return 8;
}

static void build_report(uint8_t *r, const pad_packet_t *s, bool neutral)
{
    memset(r, 0, 63);
    uint32_t b = neutral ? 0 : s->buttons;
    uint8_t t = neutral ? 0 : s->touch;
    r[0] = neutral ? 128 : s->lx;
    r[1] = neutral ? 128 : s->ly;
    r[2] = neutral ? 128 : s->rx;
    r[3] = neutral ? 128 : s->ry;

    uint8_t b0 = dpad_hat(b);
    if (b & VITA_SQUARE) b0 |= 0x10;
    if (b & VITA_CROSS) b0 |= 0x20;
    if (b & VITA_CIRCLE) b0 |= 0x40;
    if (b & VITA_TRIANGLE) b0 |= 0x80;
    r[4] = b0;

    bool l1 = b & (VITA_L | VITA_L1), l2 = t & TOUCH_ZL;
    bool r1 = b & (VITA_R | VITA_R1), r2 = t & TOUCH_ZR;
    if (t & TOUCH_SWAP_LEFT) { bool x = l1; l1 = l2; l2 = x; }
    if (t & TOUCH_SWAP_RIGHT) { bool x = r1; r1 = r2; r2 = x; }
    uint8_t b1 = 0;
    if (l1) b1 |= 0x01;
    if (r1) b1 |= 0x02;
    if (l2) b1 |= 0x04;
    if (r2) b1 |= 0x08;
    if (b & VITA_SELECT) b1 |= 0x10;
    if (b & VITA_START) b1 |= 0x20;
    if ((b & VITA_L3) || (t & TOUCH_L3)) b1 |= 0x40;
    if ((b & VITA_R3) || (t & TOUCH_R3)) b1 |= 0x80;
    r[5] = b1;

    uint8_t b2 = (uint8_t) (report_counter << 2);
    if (t & TOUCH_HOME) b2 |= 0x01;
    if (t & TOUCH_CAPTURE) b2 |= 0x02;
    r[6] = b2;
    r[7] = l2 ? 0xFF : 0x00;
    r[8] = r2 ? 0xFF : 0x00;
    r[9] = (uint8_t) sensor_timestamp;
    r[10] = (uint8_t) (sensor_timestamp >> 8);
    r[19] = (uint8_t) 8192;                     /* accelerometer: flat, 1 g */
    r[20] = (uint8_t) (8192 >> 8);
    r[29] = 0x1A;                               /* cable, battery full */
    r[32] = 1;
    r[33] = report_counter;
    r[34] = 0x80;
    r[38] = 0x80;
}

static void put_le16(uint8_t *p, int16_t v)
{
    p[0] = (uint8_t) v;
    p[1] = (uint8_t) ((uint16_t) v >> 8);
}

/* ------------------------------------------------------------------ */
/* TinyUSB HID callbacks                                               */
/* ------------------------------------------------------------------ */

uint8_t const *tud_hid_descriptor_report_cb(uint8_t instance)
{
    (void) instance;
    return pad_ds4_report_descriptor;
}

/* TinyUSB puts the report id in front itself */
uint16_t tud_hid_get_report_cb(uint8_t instance, uint8_t report_id, hid_report_type_t type, uint8_t *out,
                               uint16_t reqlen)
{
    (void) instance;
    if (type != HID_REPORT_TYPE_FEATURE) return 0;
    uint8_t size = 0;
    for (size_t i = 0; i < sizeof(feature_sizes) / sizeof(feature_sizes[0]); i++)
        if (feature_sizes[i].id == report_id) size = feature_sizes[i].size;
    if (!size) return 0;
    uint8_t d[64] = { 0 };
    switch (report_id) {
    case 0x02:   /* calibration */
        put_le16(d + 6, 8192);  put_le16(d + 8, -8192);
        put_le16(d + 10, 8192); put_le16(d + 12, -8192);
        put_le16(d + 14, 8192); put_le16(d + 16, -8192);
        put_le16(d + 18, 540);  put_le16(d + 20, 540);
        put_le16(d + 22, 8192); put_le16(d + 24, -8192);
        put_le16(d + 26, 8192); put_le16(d + 28, -8192);
        put_le16(d + 30, 8192); put_le16(d + 32, -8192);
        break;
    case 0x12:
        for (int i = 0; i < 6; i++) d[i] = s_controller_mac[5 - i];
        d[6] = 0x08; d[7] = 0x25; d[8] = 0x00;
        break;
    case 0x81:
        for (int i = 0; i < 6; i++) d[i] = s_controller_mac[5 - i];
        break;
    case 0xA3: {
        static const char date[] = "Sep 21 2018", time[] = "04:50:51";
        memcpy(d, date, sizeof(date) - 1);
        memcpy(d + 16, time, sizeof(time) - 1);
        d[32] = 0x01; d[40] = 0x01; d[41] = 0x08;
        break;
    }
    default:
        break;
    }
    if (size > reqlen) size = (uint8_t) reqlen;
    memcpy(out, d, size);
    return size;
}

void tud_hid_set_report_cb(uint8_t instance, uint8_t report_id, hid_report_type_t type, uint8_t const *buf,
                           uint16_t len)
{
    (void) instance; (void) report_id; (void) type; (void) buf; (void) len;
    /* rumble / light bar: the Vita has neither */
}

/* ------------------------------------------------------------------ */

static void pad_task(void *arg)
{
    (void) arg;
    nvs_handle_t nvs = 0;
    nvs_open("airvita", NVS_READWRITE, &nvs);
    TickType_t wake = xTaskGetTickCount();
    uint32_t last_status_ms = 0, reset_pressed_ms = 0;
    int64_t last_report_us = esp_timer_get_time();

    for (;;) {
        vTaskDelayUntil(&wake, pdMS_TO_TICKS(4));   /* a DS4 reports every 4 ms */
        uint32_t now = now_ms();

        pad_packet_t s;
        bool alive;
        pad_peer_t vita;
        taskENTER_CRITICAL(&s_lock);
        s = s_state;
        alive = s_have_state && (int32_t) (now - s_last_packet_ms) < PAD_FAILSAFE_MS && (s.flags & 1);
        bool have = s_have_state;
        vita = s_vita;
        taskEXIT_CRITICAL(&s_lock);

        if (tud_mounted() && tud_hid_ready()) {
            int64_t us = esp_timer_get_time();
            sensor_timestamp += (uint16_t) ((us - last_report_us) * 3 / 16);   /* 5.33 us units */
            last_report_us = us;
            uint8_t report[63];
            build_report(report, &s, !alive);
            if (tud_hid_report(0x01, report, sizeof(report))) {
                s_reports_sent++;
                report_counter = (report_counter + 1) & 0x3F;
            }
        }

        if (s_save_token && nvs) {
            s_save_token = false;
            nvs_set_blob(nvs, "token", s_token, 16);
            nvs_commit(nvs);
            ESP_LOGI(TAG, "paired with the Vita at %lu.%lu.%lu.%lu", (unsigned long) (vita.ip >> 24),
                     (unsigned long) ((vita.ip >> 16) & 255), (unsigned long) ((vita.ip >> 8) & 255),
                     (unsigned long) (vita.ip & 255));
        }

        if (have && now - last_status_ms >= 1000) {
            last_status_ms = now;
            char text[64];
            snprintf(text, sizeof(text), "AVPAD+ 2 usb=%d paired=%d\n", tud_mounted() ? 1 : 0, s_paired ? 1 : 0);
            send_text(&vita, text);
        }

        /* hold BOOT 3 s: forget the paired Vita */
        if (gpio_get_level(PAD_RESET_GPIO) == 0) {
            if (!reset_pressed_ms) reset_pressed_ms = now ? now : 1;
            if (now - reset_pressed_ms > 3000 && s_paired) {
                s_paired = false;
                taskENTER_CRITICAL(&s_lock);
                s_have_state = false;
                memset(&s_replay, 0, sizeof(s_replay));
                taskEXIT_CRITICAL(&s_lock);
                if (nvs) { nvs_erase_key(nvs, "token"); nvs_commit(nvs); }
                ESP_LOGI(TAG, "paired Vita forgotten");
            }
        } else {
            reset_pressed_ms = 0;
        }
    }
}

bool pad_alive(bool *via_box)
{
    uint32_t now = now_ms();
    taskENTER_CRITICAL(&s_lock);
    bool alive = s_have_state && (int32_t) (now - s_last_packet_ms) < PAD_FAILSAFE_MS && (s_state.flags & 1);
    bool box = s_vita.sta;
    taskEXIT_CRITICAL(&s_lock);
    if (via_box) *via_box = box;
    return alive;
}

bool pad_paired(void) { return s_paired; }

void pad_status(char *out, int out_len)
{
    uint32_t now = now_ms();
    bool alive = s_have_state && (int32_t) (now - s_last_packet_ms) < PAD_FAILSAFE_MS && (s_state.flags & 1);
    snprintf(out, out_len, "pad: hid %s, vita %s%s, paired %d, packets %lu, rejected %lu, reports %lu, gaps %lu (max %lu ms)",
             tud_mounted() && tud_hid_ready() ? "up" : "down", alive ? "playing" : "-",
             alive ? (s_vita.sta ? " (box)" : " (own Wi-Fi)") : "", s_paired ? 1 : 0,
             (unsigned long) s_packets_ok, (unsigned long) s_packets_rejected, (unsigned long) s_reports_sent,
             (unsigned long) s_gaps, (unsigned long) s_max_gap_ms);
}

void pad_init(void)
{
    esp_read_mac(s_controller_mac, ESP_MAC_BT);
    nvs_handle_t nvs;
    if (nvs_open("airvita", NVS_READONLY, &nvs) == ESP_OK) {
        size_t n = sizeof(s_token);
        s_paired = nvs_get_blob(nvs, "token", s_token, &n) == ESP_OK && n == 16;
        nvs_close(nvs);
    }
    if (s_paired) avsec_id(s_token, s_id);
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << PAD_RESET_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    gpio_config(&io);
    xTaskCreatePinnedToCore(pad_task, "pad", 4096, NULL, 6, NULL, 1);
    ESP_LOGI(TAG, "controller ready (paired=%d)", s_paired);
}
