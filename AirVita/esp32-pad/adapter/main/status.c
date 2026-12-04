/*
 * AirVita Pad - status LED and the status line read by the installer
 *
 * LED (WS2812, on GPIO 21, 48 and 38: the Waveshare ESP32-S3-Zero / Mini and
 * the two DevKitC-1 versions; free pins on the other boards):
 *   purple          the Mac does not see the board (USB)
 *   green           the Vita sends its buttons
 *   red, slow blink box not found (name, 5 GHz only, too far)
 *   red, fast blink box password refused
 *   blue            ready (own Wi-Fi up, box joined or none configured)
 *
 * Every 3 s, in the log (USB network, UDP 47822, and the UART port):
 *   AVPAD-STATUS wifi="..." ssid="<box>" ip=<box address|-> rssi=<dBm> usb=<0|1>
 *                vita=<0|1> via=<box|own|-> ap="<own Wi-Fi>" ap_ip=192.168.77.254
 *                stations=<n> paired=<0|1> name="<adapter name>"
 *
 * Copyright (c) 2026 AirVita contributors. GPL-3.0-or-later.
 */
#include "status.h"

#include <stdio.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "led_strip.h"
#include "tusb.h"

#include "pad.h"
#include "sta.h"

static const char *TAG = "AVPAD";

static const int led_pins[] = { 21, 48, 38 };
#define LED_COUNT (sizeof(led_pins) / sizeof(led_pins[0]))
static led_strip_handle_t leds[LED_COUNT];

enum { BOX_OK, BOX_NONE, BOX_NOT_FOUND, BOX_PASSWORD, BOX_OTHER };

static int box_state(void)
{
    if (!sta_configured()) return BOX_NONE;
    if (sta_connected()) return BOX_OK;
    switch (sta_reason()) {
    case 201: case 210: case 211: case 212: return BOX_NOT_FOUND;   /* no AP found */
    case 14: case 15: case 202: case 204: return BOX_PASSWORD;      /* handshake: password */
    default: return BOX_OTHER;
    }
}

static void led_set(uint8_t r, uint8_t g, uint8_t b)
{
    static uint32_t last = 0xFFFFFFFF;
    uint32_t c = (uint32_t) r << 16 | (uint32_t) g << 8 | b;
    if (c == last) return;
    last = c;
    for (unsigned i = 0; i < LED_COUNT; i++) {
        if (!leds[i]) continue;
        led_strip_set_pixel(leds[i], 0, r, g, b);
        led_strip_refresh(leds[i]);
    }
}

static void status_task(void *arg)
{
    (void) arg;
    int64_t last_line = 0;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(60));
        int64_t now = esp_timer_get_time();
        bool via_box = false;
        bool alive = pad_alive(&via_box);
        bool usb = tud_mounted();
        int box = box_state();
        wifi_sta_list_t list = { 0 };
        esp_wifi_ap_get_sta_list(&list);

        unsigned ms = (unsigned) (now / 1000);
        if (!usb) led_set(36, 0, 36);
        else if (alive) led_set(0, 48, 0);
        else if ((box == BOX_NOT_FOUND || box == BOX_PASSWORD || box == BOX_OTHER) && list.num == 0) {
            bool on = box == BOX_NOT_FOUND ? (ms / 500) % 2 == 0 : box == BOX_PASSWORD ? (ms / 125) % 2 == 0 : true;
            if (on) led_set(48, 0, 0);
            else led_set(0, 0, 0);
        } else led_set(0, 0, 48);

        if (now - last_line < 3000000) continue;
        last_line = now;
        const char *w = box == BOX_OK ? "connecté" : box == BOX_NONE ? "aucune box (Wi-Fi de la carte seulement)"
                      : box == BOX_NOT_FOUND ? "réseau introuvable (nom, 5 GHz seulement, ou trop loin)"
                      : box == BOX_PASSWORD ? "mot de passe refusé" : "connexion en cours";
        char ip[16] = "-";
        int rssi = 0;
        if (box == BOX_OK) {
            uint32_t a = sta_ip();
            snprintf(ip, sizeof(ip), "%lu.%lu.%lu.%lu", (unsigned long) (a >> 24), (unsigned long) ((a >> 16) & 255),
                     (unsigned long) ((a >> 8) & 255), (unsigned long) (a & 255));
            wifi_ap_record_t ap;
            if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) rssi = ap.rssi;
        }
        ESP_LOGI(TAG, "AVPAD-STATUS wifi=\"%s\" ssid=\"%s\" ip=%s rssi=%d usb=%d vita=%d via=%s ap=\"%s\" "
                      "ap_ip=192.168.77.254 stations=%d paired=%d name=\"%s\"",
                 w, sta_configured() ? sta_ssid() : "", ip, rssi, usb ? 1 : 0, alive ? 1 : 0,
                 alive ? (via_box ? "box" : "own") : "-", sta_ap_ssid(), list.num, pad_paired() ? 1 : 0,
                 sta_pad_name());
    }
}

void status_init(void)
{
    for (unsigned i = 0; i < LED_COUNT; i++) {
        led_strip_config_t cfg = {
            .strip_gpio_num = led_pins[i],
            .max_leds = 1,
            .led_pixel_format = LED_PIXEL_FORMAT_GRB,
            .led_model = LED_MODEL_WS2812,
        };
        led_strip_rmt_config_t rmt = {
            .clk_src = RMT_CLK_SRC_DEFAULT,
            .resolution_hz = 10 * 1000 * 1000,
            .flags.with_dma = false,
        };
        if (led_strip_new_rmt_device(&cfg, &rmt, &leds[i]) != ESP_OK) leds[i] = NULL;
    }
    xTaskCreate(status_task, "status", 4096, NULL, 2, NULL);
}
