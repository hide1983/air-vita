/*
 * AirVita Pad - "no router" adapter prototype (ESP32-S3, ESP-IDF 5.3)
 *
 * One USB plug on the Mac, everything through the board:
 *
 *   Mac --USB--+-- network card (CDC-NCM) --+-- Wi-Fi access point --> Vita
 *              |                            |   (AirPlay picture and sound)
 *              +-- wired DualShock 4 (HID) <-+-- buttons (UDP from the Vita)
 *
 * The board creates its own 2.4 GHz Wi-Fi (SSID below). The Mac sees a USB
 * network card whose hardware address is the access point's own address, so
 * for the Vita the Mac *is* the access point's host: every frame the Vita sends
 * to it (unicast to that address, broadcast, multicast such as Bonjour) is
 * passed to USB unchanged, and every frame the Mac sends goes on the air
 * unchanged. The board routes nothing; it only answers a few things itself,
 * as 192.168.77.254:
 *   - DHCP on both sides (dhcp_server.c): the Mac gets 192.168.77.1 with no
 *     router (its Internet stays on its own Wi-Fi), the Vita 192.168.77.10.
 *     Internet Sharing must stay OFF for this card (the board drops its answers);
 *   - the controller (pad.c): same protocol as the Arduino firmware;
 *   - the box (sta.c): the board also joins the home box given by the
 *     installer, so the controller works from both networks at once;
 *   - its log, broadcast to the Mac on UDP 47822 (netlog.c): the USB plug has
 *     no endpoint left for a serial port.
 *
 * Copyright (c) 2026 AirVita contributors. GPL-3.0-or-later.
 */
#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_event.h"
#include "esp_check.h"
#include "esp_mac.h"
#include "esp_timer.h"
#include "nvs_flash.h"

#include "esp_wifi.h"
#include "esp_private/wifi.h"

#include "tinyusb.h"
#include "tinyusb_net.h"
#include "tusb.h"

#include "avnet.h"
#include "dhcp_server.h"
#include "netlog.h"
#include "pad.h"
#include "sta.h"
#include "status.h"

/* the board's own Wi-Fi: name and password from the installer (sta.c) */
#define AP_CHANNEL      6                 /* until the box imposes its own */
#define AP_MAX_STA      4
/* how long the Wi-Fi task may wait for room on USB before dropping a frame */
#define WIFI2USB_WAIT_MS 20
/* how many 1 ms waits for room in the Wi-Fi transmit queue before dropping */
#define USB2WIFI_RETRIES 30

static const char *TAG = "AVNET";

/* ------------------------------------------------------------------ */
/* USB: a wired DualShock 4 that also has a network card               */
/* ------------------------------------------------------------------ */

enum { ITF_HID = 0, ITF_NET, ITF_NET_DATA, ITF_TOTAL };
enum { EP_HID = 0x01, EP_NET_NOTIF = 0x02, EP_NET_DATA = 0x03 };
enum { STR_LANG, STR_MANUFACTURER, STR_PRODUCT, STR_SERIAL, STR_NET, STR_MAC, STR_COUNT };

#define CONFIG_TOTAL_LEN (TUD_CONFIG_DESC_LEN + TUD_HID_INOUT_DESC_LEN + TUD_CDC_NCM_DESC_LEN)

static const tusb_desc_device_t device_descriptor = {
    .bLength = sizeof(tusb_desc_device_t),
    .bDescriptorType = TUSB_DESC_DEVICE,
    .bcdUSB = 0x0200,
    /* the network card is an interface association: "miscellaneous" device */
    .bDeviceClass = TUSB_CLASS_MISC,
    .bDeviceSubClass = MISC_SUBCLASS_COMMON,
    .bDeviceProtocol = MISC_PROTOCOL_IAD,
    .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor = 0x054C,                         /* a wired DualShock 4 (CUH-ZCT2) */
    .idProduct = 0x09CC,
    .bcdDevice = 0x0100,
    .iManufacturer = STR_MANUFACTURER,
    .iProduct = STR_PRODUCT,
    .iSerialNumber = STR_SERIAL,
    .bNumConfigurations = 1,
};

static uint8_t config_descriptor[CONFIG_TOTAL_LEN];

static void build_config_descriptor(void)
{
    const uint8_t d[] = {
        TUD_CONFIG_DESCRIPTOR(1, ITF_TOTAL, 0, CONFIG_TOTAL_LEN, 0, 500),
        /* HID first, as on a DS4: interrupt IN + OUT, every 4 ms */
        TUD_HID_INOUT_DESCRIPTOR(ITF_HID, 0, HID_ITF_PROTOCOL_NONE, 0 /* patched below */,
                                 EP_HID, 0x80 | EP_HID, 64, 4),
        TUD_CDC_NCM_DESCRIPTOR(ITF_NET, STR_NET, STR_MAC, 0x80 | EP_NET_NOTIF, 64, EP_NET_DATA,
                               0x80 | EP_NET_DATA, 64, CFG_TUD_NET_MTU),
    };
    _Static_assert(sizeof(d) == CONFIG_TOTAL_LEN, "configuration descriptor size");
    memcpy(config_descriptor, d, sizeof(d));
    /* HID descriptor's report descriptor length (wDescriptorLength) */
    uint8_t *hid = config_descriptor + TUD_CONFIG_DESC_LEN + 9;
    hid[7] = (uint8_t) pad_ds4_report_descriptor_len;
    hid[8] = (uint8_t) (pad_ds4_report_descriptor_len >> 8);
}

static const char *string_descriptors[STR_COUNT] = {
    (const char[]) { 0x09, 0x04 },
    "Sony Interactive Entertainment",
    "Wireless Controller",
    "AirVita",
    "AirVita network",
    "",                                         /* MAC: filled in by tinyusb_net */
};

/* ------------------------------------------------------------------ */
/* the bridge                                                          */
/* ------------------------------------------------------------------ */

static volatile bool ap_started;
static volatile uint32_t bytes_usb2wifi, bytes_wifi2usb;
static volatile uint32_t frames_usb2wifi, frames_wifi2usb;
static volatile uint32_t drops_usb2wifi, drops_wifi2usb;
static volatile uint32_t waits_usb2wifi;   /* frames that had to wait for the Wi-Fi queue */
/* tinyusb_net_send_sync() is not re-entrant: Wi-Fi, DHCP and log tasks share it */
static SemaphoreHandle_t usb_tx_lock;

static esp_err_t usb_send(void *buffer, uint16_t len, void *eb, TickType_t wait)
{
    if (!tud_mounted() || xSemaphoreTake(usb_tx_lock, wait) != pdTRUE) return ESP_FAIL;
    esp_err_t r = tinyusb_net_send_sync(buffer, len, eb, wait);
    xSemaphoreGive(usb_tx_lock);
    return r;
}

bool avnet_usb_up(void) { return tud_mounted(); }

void avnet_send_usb(const uint8_t *frame, uint16_t len)
{
    usb_send((void *) frame, len, NULL, pdMS_TO_TICKS(100));
}

void avnet_send_wifi(const uint8_t *frame, uint16_t len)
{
    if (ap_started) esp_wifi_internal_tx(WIFI_IF_AP, (void *) frame, len);
}

static void dhcp_send(bool to_usb, const uint8_t *frame, uint16_t len)
{
    if (to_usb) avnet_send_usb(frame, len);
    else avnet_send_wifi(frame, len);
}

/* ---- what the Mac sends towards the Vita (diagnosis, every 10 s) ---- */
enum { K_UNI_TCP, K_UNI_UDP, K_UNI_OTHER, K_MDNS, K_SSDP, K_BCAST_UDP, K_MCAST_UDP, K_ARP, K_IPV6, K_OTHER, K_COUNT };
static const char *const kind_names[K_COUNT] = {
    "unicast TCP", "unicast UDP", "unicast other", "mDNS", "SSDP", "broadcast UDP", "multicast UDP", "ARP",
    "IPv6 (dropped)", "other",
};
static volatile uint32_t kind_frames[K_COUNT], kind_bytes[K_COUNT];
#define TOP_PORTS 8
static struct { uint16_t port; uint32_t frames; } top_ports[TOP_PORTS];  /* broadcast/multicast UDP */

static void count_port(uint16_t port)
{
    int free_slot = -1;
    for (int i = 0; i < TOP_PORTS; i++) {
        if (top_ports[i].frames && top_ports[i].port == port) { top_ports[i].frames++; return; }
        if (!top_ports[i].frames && free_slot < 0) free_slot = i;
    }
    if (free_slot >= 0) { top_ports[free_slot].port = port; top_ports[free_slot].frames = 1; }
}

static int classify(const uint8_t *f, uint16_t len)
{
    if (len < 14) return K_OTHER;
    uint16_t type = avnet_rd16(f + 12);
    bool group = f[0] & 1;
    if (type == 0x86DD) return K_IPV6;
    if (type == 0x0806) return K_ARP;
    if (type != 0x0800 || len < 34) return K_OTHER;
    uint8_t proto = f[23];
    if (!group) return proto == 6 ? K_UNI_TCP : proto == 17 ? K_UNI_UDP : K_UNI_OTHER;
    if (proto != 17 || len < 42) return K_OTHER;
    uint16_t dport = avnet_rd16(f + 14 + (f[14] & 0x0F) * 4 + 2);
    if (dport == 5353) return K_MDNS;
    if (dport == 1900) return K_SSDP;
    count_port(dport);
    return f[0] == 0xFF ? K_BCAST_UDP : K_MCAST_UDP;
}

static void log_kinds(void)
{
    char line[400];
    int n = snprintf(line, sizeof(line), "Mac->Vita by kind (10 s):");
    for (int k = 0; k < K_COUNT; k++) {
        uint32_t fr = kind_frames[k], by = kind_bytes[k];
        kind_frames[k] = kind_bytes[k] = 0;
        if (fr && n < (int) sizeof(line) - 40)
            n += snprintf(line + n, sizeof(line) - n, " %s %lu fr/%lu KB;", kind_names[k], (unsigned long) fr,
                          (unsigned long) (by / 1024));
    }
    ESP_LOGI(TAG, "%s", line);
    n = snprintf(line, sizeof(line), "broadcast/multicast UDP ports:");
    for (int i = 0; i < TOP_PORTS; i++) {
        if (top_ports[i].frames)
            n += snprintf(line + n, sizeof(line) - n, " %u x%lu", top_ports[i].port, (unsigned long) top_ports[i].frames);
        top_ports[i].frames = 0;
    }
    ESP_LOGI(TAG, "%s", line);
}

/* Mac -> Vita: an Ethernet frame from the USB card, sent as is by the AP */
static esp_err_t usb_recv_callback(void *buffer, uint16_t len, void *ctx)
{
    (void) ctx;
    const uint8_t *f = buffer;
    if (avdhcp_filter(f, len, true)) return ESP_OK;
    /* for the board's own address: nothing to answer the Mac, not for the air */
    if (len >= 34 && avnet_rd16(f + 12) == 0x0800 && avnet_rd32(f + 30) == avnet_board_ip) return ESP_OK;
    int kind = classify(f, len);
    kind_frames[kind]++;
    kind_bytes[kind] += len;
    /* the Vita has no use for IPv6 (AirVita runs without it): keep the air free */
    if (kind == K_IPV6) return ESP_OK;
    if (!ap_started) {
        drops_usb2wifi++;
        return ESP_OK;
    }
    /* Wi-Fi transmit queue full (a burst of picture): wait a little instead of
     * dropping. Holding the USB task back slows the Mac down by itself (USB
     * flow control); a dropped frame costs a TCP retransmission, and the Mac
     * answers losses by lowering the picture's bitrate. */
    esp_err_t r = ESP_FAIL;
    for (int i = 0; i < USB2WIFI_RETRIES; i++) {
        r = esp_wifi_internal_tx(WIFI_IF_AP, buffer, len);
        if (r == ESP_OK || !ap_started) break;
        if (i == 0) waits_usb2wifi++;
        vTaskDelay(1);
    }
    if (r == ESP_OK) {
        bytes_usb2wifi += len;
        frames_usb2wifi++;
    } else {
        drops_usb2wifi++;
    }
    return ESP_OK;
}

static void wifi_pkt_free(void *eb, void *ctx)
{
    (void) ctx;
    if (eb) esp_wifi_internal_free_rx_buffer(eb);
}

/* Vita -> Mac: a frame received by the AP, handed to USB (freed once sent) */
static esp_err_t pkt_wifi2usb(void *buffer, uint16_t len, void *eb)
{
    if (avdhcp_filter(buffer, len, false) || pad_filter_wifi(buffer, len)) {
        esp_wifi_internal_free_rx_buffer(eb);
        return ESP_OK;
    }
    if (usb_send(buffer, len, eb, pdMS_TO_TICKS(WIFI2USB_WAIT_MS)) != ESP_OK) {
        esp_wifi_internal_free_rx_buffer(eb);
        drops_wifi2usb++;
        return ESP_OK;
    }
    bytes_wifi2usb += len;
    frames_wifi2usb++;
    return ESP_OK;
}

static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void) arg;
    if (base != WIFI_EVENT) return;
    if (id == WIFI_EVENT_AP_START) {
        esp_wifi_internal_reg_rxcb(WIFI_IF_AP, pkt_wifi2usb);
        ap_started = true;
        ESP_LOGI(TAG, "own Wi-Fi \"%s\" up, channel %d", sta_ap_ssid(), AP_CHANNEL);
    } else if (id == WIFI_EVENT_AP_STOP) {
        ap_started = false;
        esp_wifi_internal_reg_rxcb(WIFI_IF_AP, NULL);
        ESP_LOGW(TAG, "access point stopped");
    } else if (id == WIFI_EVENT_AP_STACONNECTED) {
        wifi_event_ap_staconnected_t *e = data;
        ESP_LOGI(TAG, "station " MACSTR " joined", MAC2STR(e->mac));
    } else if (id == WIFI_EVENT_AP_STADISCONNECTED) {
        wifi_event_ap_stadisconnected_t *e = data;
        ESP_LOGI(TAG, "station " MACSTR " left (reason %d)", MAC2STR(e->mac), e->reason);
    }
}

static esp_err_t start_access_point(void)
{
    ESP_RETURN_ON_ERROR(esp_event_loop_create_default(), TAG, "event loop");
    bool box = sta_load_config();
    sta_create_netif();
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_wifi_init(&init), TAG, "wifi init");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event_handler, NULL),
                        TAG, "wifi events");
    ESP_RETURN_ON_ERROR(esp_wifi_set_storage(WIFI_STORAGE_RAM), TAG, "storage");
    /* its own Wi-Fi always; the box too when the installer gave one */
    ESP_RETURN_ON_ERROR(esp_wifi_set_mode(box ? WIFI_MODE_APSTA : WIFI_MODE_AP), TAG, "Wi-Fi mode");

    wifi_config_t ap = { 0 };
    strlcpy((char *) ap.ap.ssid, sta_ap_ssid(), sizeof(ap.ap.ssid));
    ap.ap.ssid_len = strlen(sta_ap_ssid());
    strlcpy((char *) ap.ap.password, sta_ap_password(), sizeof(ap.ap.password));
    ap.ap.channel = AP_CHANNEL;
    ap.ap.authmode = WIFI_AUTH_WPA2_PSK;
    ap.ap.pairwise_cipher = WIFI_CIPHER_TYPE_CCMP;
    ap.ap.max_connection = AP_MAX_STA;
    ap.ap.beacon_interval = 100;
    ESP_RETURN_ON_ERROR(esp_wifi_set_config(WIFI_IF_AP, &ap), TAG, "AP config");
    /* 802.11b/g/n, 20 MHz: what the Vita understands, less interference */
    esp_wifi_set_protocol(WIFI_IF_AP, WIFI_PROTOCOL_11B | WIFI_PROTOCOL_11G | WIFI_PROTOCOL_11N);
    esp_wifi_set_bandwidth(WIFI_IF_AP, WIFI_BW_HT20);
    sta_configure();
    sta_start();
    ESP_RETURN_ON_ERROR(esp_wifi_start(), TAG, "wifi start");
    esp_wifi_set_ps(WIFI_PS_NONE);
    return ESP_OK;
}

static void stats_task(void *arg)
{
    (void) arg;
    int64_t last = esp_timer_get_time();
    for (int tick = 0;; tick++) {
        vTaskDelay(pdMS_TO_TICKS(2000));
        int64_t now = esp_timer_get_time();
        float s = (now - last) / 1e6f;
        last = now;
        uint32_t up = bytes_usb2wifi, down = bytes_wifi2usb;
        uint32_t fu = frames_usb2wifi, fd = frames_wifi2usb;
        uint32_t du = drops_usb2wifi, dd = drops_wifi2usb, wu = waits_usb2wifi;
        waits_usb2wifi = 0;
        bytes_usb2wifi = bytes_wifi2usb = 0;
        frames_usb2wifi = frames_wifi2usb = 0;
        drops_usb2wifi = drops_wifi2usb = 0;
        wifi_sta_list_t list = { 0 };
        esp_wifi_ap_get_sta_list(&list);
        int rssi = list.num ? list.sta[0].rssi : 0;
        ESP_LOGI(TAG, "Mac->Vita %5.0f kbit/s (%lu fr, %lu waited, %lu lost) | Vita->Mac %5.0f kbit/s (%lu fr, %lu lost) | "
                      "stations %d (rssi %d) | usb %s | heap %lu",
                 up * 8 / 1000.0f / s, (unsigned long) fu, (unsigned long) wu, (unsigned long) du,
                 down * 8 / 1000.0f / s, (unsigned long) fd, (unsigned long) dd,
                 list.num, rssi, tud_mounted() ? "up" : "down",
                 (unsigned long) esp_get_free_heap_size());
        if (tick % 5 == 0) {
            char line[200];
            pad_status(line, sizeof(line));
            ESP_LOGI(TAG, "%s", line);
            sta_status(line, sizeof(line));
            ESP_LOGI(TAG, "%s", line);
            log_kinds();
        }
    }
}

void app_main(void)
{
    esp_err_t ret = nvs_flash_init();   /* PHY calibration data, paired Vita */
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    uint8_t ap_mac[6];
    esp_read_mac(ap_mac, ESP_MAC_WIFI_SOFTAP);
    avnet_init(ap_mac);
    usb_tx_lock = xSemaphoreCreateMutex();
    netlog_init();
    avdhcp_init(ap_mac, dhcp_send);
    pad_init();

    build_config_descriptor();
    const tinyusb_config_t tusb_cfg = {
        .device_descriptor = &device_descriptor,
        .string_descriptor = string_descriptors,
        .string_descriptor_count = STR_COUNT,
        .external_phy = false,
        .configuration_descriptor = config_descriptor,
    };
    ESP_ERROR_CHECK(tinyusb_driver_install(&tusb_cfg));

    tinyusb_net_config_t net = {
        .on_recv_callback = usb_recv_callback,
        .free_tx_buffer = wifi_pkt_free,
        .user_context = NULL,
    };
    /* the Mac takes the access point's address: frames for "the AP host" are its */
    memcpy(net.mac_addr, ap_mac, 6);
    ESP_LOGI(TAG, "USB network card address " MACSTR, MAC2STR(net.mac_addr));
    ESP_ERROR_CHECK(tinyusb_net_init(TINYUSB_USBDEV_0, &net));

    ESP_ERROR_CHECK(start_access_point());
    xTaskCreate(stats_task, "stats", 4096, NULL, 2, NULL);
    status_init();
    ESP_LOGI(TAG, "ready: own Wi-Fi \"%s\"%s", sta_ap_ssid(), sta_configured() ? ", box too" : "");
}
