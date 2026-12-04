/*
 * AirVita Pad - ESP32-S3 firmware
 *
 * The ESP32-S3 is plugged into a USB port of the Mac and presents itself as
 * a wired DualShock 4 (Sony 054C:09CC).  The PS Vita (AirVita, "pad=wifi")
 * sends its buttons and sticks over Wi-Fi; the board turns them into DS4
 * USB input reports.  No Bluetooth, nothing to install on the Mac.
 *
 *   Vita --Wi-Fi (UDP 47820)--> ESP32-S3 --USB--> Mac: "Wireless Controller"
 *
 * Arduino IDE, "esp32" boards by Espressif (3.x), board "ESP32S3 Dev Module":
 *   Outils > USB Mode        : USB-OTG (TinyUSB)
 *   Outils > USB CDC On Boot : Disabled
 * Edit config.h (Wi-Fi name and password) before uploading.
 *
 * Network protocol (little endian):
 *   discovery, Vita -> broadcast:47821  "AVPAD? 1\n"
 *             board -> Vita             "AVPAD! 1 <data port> <name>\n"
 *   input,     Vita -> board:47820      pad_packet_t below, ~60 per second
 *   status,    board -> Vita (1 per s)  "AVPAD+ 1 usb=<0|1> paired=<0|1>\n"
 *                                    or "AVPAD- 1 other-vita\n"
 * The first Vita heard is remembered (its token, in flash); hold BOOT 3 s
 * to forget it.
 *
 * Copyright (c) 2026 AirVita contributors. GPL-3.0-or-later.
 */
#include <Arduino.h>
#include <WiFi.h>
#include <WiFiUdp.h>
#include <Preferences.h>
#include <esp_partition.h>
#include <esp_flash.h>
#include <esp_wifi.h>
#include "USB.h"
#include "USBHID.h"

#include "config.h"

#if ARDUINO_USB_MODE
#error "Outils > USB Mode : choisir « USB-OTG (TinyUSB) »"
#endif
#if ARDUINO_USB_CDC_ON_BOOT
#warning "Outils > USB CDC On Boot : choisir « Disabled » pour que le Mac ne voie que la manette"
#endif

/* ------------------------------------------------------------------ */
/* DualShock 4 (USB) report descriptor: the real layout of report 0x01  */
/* and the feature reports hosts ask for                               */
/* ------------------------------------------------------------------ */

static const uint8_t ds4_descriptor[] = {
    0x05, 0x01,       /* Usage Page (Generic Desktop) */
    0x09, 0x05,       /* Usage (Game Pad) */
    0xA1, 0x01,       /* Collection (Application) */
    0x85, 0x01,       /*   Report ID 1 */
    0x09, 0x30, 0x09, 0x31, 0x09, 0x32, 0x09, 0x35,   /* X Y Z Rz */
    0x15, 0x00, 0x26, 0xFF, 0x00, 0x75, 0x08, 0x95, 0x04, 0x81, 0x02,
    0x09, 0x39,       /*   Hat switch */
    0x15, 0x00, 0x25, 0x07, 0x35, 0x00, 0x46, 0x3B, 0x01, 0x65, 0x14,
    0x75, 0x04, 0x95, 0x01, 0x81, 0x42,
    0x65, 0x00,
    0x05, 0x09, 0x19, 0x01, 0x29, 0x0E,               /* 14 buttons */
    0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x0E, 0x81, 0x02,
    0x06, 0x00, 0xFF, 0x09, 0x20,                     /* 6-bit counter */
    0x75, 0x06, 0x95, 0x01, 0x15, 0x00, 0x25, 0x7F, 0x81, 0x02,
    0x05, 0x01, 0x09, 0x33, 0x09, 0x34,               /* L2 / R2 */
    0x15, 0x00, 0x26, 0xFF, 0x00, 0x75, 0x08, 0x95, 0x02, 0x81, 0x02,
    0x06, 0x00, 0xFF, 0x09, 0x21, 0x95, 0x36, 0x81, 0x02, /* 54 bytes: sensors, touch */
    0x85, 0x05, 0x09, 0x22, 0x95, 0x1F, 0x91, 0x02,   /* output 0x05: rumble, light bar */
    0x85, 0x04, 0x09, 0x23, 0x95, 0x24, 0xB1, 0x02,
    0x85, 0x02, 0x09, 0x24, 0x95, 0x24, 0xB1, 0x02,   /* feature 0x02: calibration */
    0x85, 0x08, 0x09, 0x25, 0x95, 0x03, 0xB1, 0x02,
    0x85, 0x10, 0x09, 0x26, 0x95, 0x04, 0xB1, 0x02,
    0x85, 0x11, 0x09, 0x27, 0x95, 0x02, 0xB1, 0x02,
    0x85, 0x12, 0x06, 0x02, 0xFF, 0x09, 0x21, 0x95, 0x0F, 0xB1, 0x02, /* 0x12: MAC addresses */
    0x85, 0x13, 0x09, 0x22, 0x95, 0x16, 0xB1, 0x02,
    0x85, 0x14, 0x06, 0x05, 0xFF, 0x09, 0x20, 0x95, 0x10, 0xB1, 0x02,
    0x85, 0x15, 0x09, 0x21, 0x95, 0x2C, 0xB1, 0x02,
    0x06, 0x80, 0xFF,
    0x85, 0x81, 0x09, 0x21, 0x95, 0x06, 0xB1, 0x02,   /* 0x81: MAC address */
    0x85, 0xA3, 0x09, 0x43, 0x95, 0x30, 0xB1, 0x02,   /* 0xA3: firmware information */
    0xC0,
};

static const struct { uint8_t id; uint8_t size; } feature_sizes[] = {
    { 0x02, 36 }, { 0x04, 36 }, { 0x08, 3 }, { 0x10, 4 }, { 0x11, 2 }, { 0x12, 15 },
    { 0x13, 22 }, { 0x14, 16 }, { 0x15, 44 }, { 0x81, 6 }, { 0xA3, 48 },
};

/* ------------------------------------------------------------------ */
/* packet from the Vita                                                */
/* ------------------------------------------------------------------ */

typedef struct __attribute__((packed)) {
    char magic[4];        /* "AVP1" */
    uint32_t seq;
    uint8_t token[16];    /* identifies the Vita */
    uint32_t buttons;     /* SceCtrl buttons */
    uint8_t lx, ly, rx, ry;
    uint8_t touch;        /* VITA_NS_TOUCH_* (rear pad zones, HOME/CAPTURE, swap options) */
    uint8_t flags;        /* bit 0: AirVita is in the foreground */
    uint16_t reserved;
} pad_packet_t;

/* SceCtrl */
enum {
    VITA_SELECT = 0x0001, VITA_L3 = 0x0002, VITA_R3 = 0x0004, VITA_START = 0x0008,
    VITA_UP = 0x0010, VITA_RIGHT = 0x0020, VITA_DOWN = 0x0040, VITA_LEFT = 0x0080,
    VITA_L = 0x0100, VITA_R = 0x0200, VITA_L1 = 0x0400, VITA_R1 = 0x0800,
    VITA_TRIANGLE = 0x1000, VITA_CIRCLE = 0x2000, VITA_CROSS = 0x4000, VITA_SQUARE = 0x8000,
};
/* same bits as AirVita/src/touch_map.h */
enum {
    TOUCH_ZL = 1 << 0, TOUCH_L3 = 1 << 1, TOUCH_HOME = 1 << 2, TOUCH_CAPTURE = 1 << 3,
    TOUCH_R3 = 1 << 4, TOUCH_ZR = 1 << 5, TOUCH_SWAP_LEFT = 1 << 6, TOUCH_SWAP_RIGHT = 1 << 7,
};

/* ------------------------------------------------------------------ */

USBHID HID;
WiFiUDP data_udp, discovery_udp;
Preferences prefs;

/* ------------------------------------------------------------------ */
/* Wi-Fi settings: written by the installer in the "avcfg" sector      */
/* (partitions.csv), otherwise the values of config.h                  */
/* ------------------------------------------------------------------ */

#define AVCFG_SUBTYPE 0x99
#define AVCFG_SIZE    142   /* magic 8, ssid 33, password 65, name 32, crc 4 */

static char cfg_ssid[33] = WIFI_SSID;
static char cfg_password[65] = WIFI_PASSWORD;
static char cfg_name[32] = PAD_NAME;
static bool cfg_from_installer = false;

static uint32_t crc32_calc(const uint8_t *data, size_t len)
{
    uint32_t crc = 0xFFFFFFFF;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int k = 0; k < 8; k++) crc = (crc >> 1) ^ (0xEDB88320 & (0 - (crc & 1)));
    }
    return ~crc;
}

static void load_installer_config()
{
    const esp_partition_t *part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA,
                                                           (esp_partition_subtype_t) AVCFG_SUBTYPE, "avcfg");
    uint8_t b[AVCFG_SIZE];
    if (part) {
        if (esp_partition_read(part, 0, b, sizeof(b)) != ESP_OK) return;
    } else {
        /* built without partitions.csv: the installer writes at 0x290000 anyway */
        if (esp_flash_read(esp_flash_default_chip, b, 0x290000, sizeof(b)) != ESP_OK) return;
    }
    if (memcmp(b, "AVCFG01", 8) != 0) return;
    uint32_t crc = (uint32_t) b[138] | (uint32_t) b[139] << 8 | (uint32_t) b[140] << 16 | (uint32_t) b[141] << 24;
    if (crc != crc32_calc(b, 138)) {
        Serial.println("AirVita Pad: avcfg damaged, using config.h");
        return;
    }
    memcpy(cfg_ssid, b + 8, 32);
    cfg_ssid[32] = 0;
    memcpy(cfg_password, b + 41, 64);
    cfg_password[64] = 0;
    if (b[106]) {
        memcpy(cfg_name, b + 106, 31);
        cfg_name[31] = 0;
    }
    cfg_from_installer = true;
}

static uint8_t controller_mac[6];
static pad_packet_t state;            /* last accepted packet */
static bool have_state;
static uint32_t last_packet_ms;
static uint32_t last_seq;
static uint8_t paired_token[16];
static bool paired;
static IPAddress vita_ip;
static uint16_t vita_port;
static uint32_t last_status_ms, last_report_us, last_rejected_status_ms;

/* why the Wi-Fi connection failed (ESP-IDF reason code), shown by the LED */
static volatile uint16_t wifi_reason;
static uint32_t wifi_started_ms;
static bool wifi_low_power;

enum { WIFI_FAIL_NONE, WIFI_FAIL_NOT_FOUND, WIFI_FAIL_PASSWORD, WIFI_FAIL_OTHER };

/* Connect, accepting what recent boxes (Freebox Ultra/Pop, Wi-Fi 6/7) ask
 * for: WPA3 "hash-to-element" as well as the older method, protected
 * management frames, and old WPA/TKIP networks too. */
static void wifi_connect()
{
    WiFi.setMinSecurity(WIFI_AUTH_WPA_PSK);
    WiFi.begin(cfg_ssid, cfg_password);
    wifi_config_t conf;
    if (esp_wifi_get_config(WIFI_IF_STA, &conf) == ESP_OK) {
        conf.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
        conf.sta.pmf_cfg.capable = true;
        conf.sta.pmf_cfg.required = false;
        conf.sta.threshold.authmode = WIFI_AUTH_WPA_PSK;
        esp_wifi_disconnect();
        if (esp_wifi_set_config(WIFI_IF_STA, &conf) == ESP_OK) esp_wifi_connect();
        else WiFi.begin(cfg_ssid, cfg_password);
    }
}

static int wifi_fail_kind()
{
    switch (wifi_reason) {
    case 0: return WIFI_FAIL_NONE;
    case 201: case 210: case 211: case 212:   /* no AP found (name, 5 GHz only, security, signal) */
        return WIFI_FAIL_NOT_FOUND;
    case 14: case 15: case 202: case 204:   /* MIC failure / 4-way handshake: password */
        return WIFI_FAIL_PASSWORD;
    default: return WIFI_FAIL_OTHER;
    }
}
static uint8_t report_counter;
static uint16_t sensor_timestamp;
static uint32_t packets_ok, packets_rejected, reports_sent, outputs_received;
static uint32_t gaps, max_gap_ms;   /* silences of the Vita longer than 100 ms (diagnosis) */

class DS4Device : public USBHIDDevice {
public:
    DS4Device()
    {
        static bool added = false;
        if (!added) {
            added = true;
            HID.addDevice(this, sizeof(ds4_descriptor));
        }
    }

    uint16_t _onGetDescriptor(uint8_t *buffer) override
    {
        memcpy(buffer, ds4_descriptor, sizeof(ds4_descriptor));
        return sizeof(ds4_descriptor);
    }

    /* buffer excludes the report id (TinyUSB adds it) */
    uint16_t _onGetFeature(uint8_t report_id, uint8_t *buffer, uint16_t len) override
    {
        uint8_t data[64];
        uint16_t size = feature_report(report_id, data);
        if (!size) return 0;
        if (size > len) size = len;
        memcpy(buffer, data, size);
        Serial.printf("feature 0x%02X -> %u bytes\n", report_id, (unsigned) size);
        return size;
    }

    void _onSetFeature(uint8_t report_id, const uint8_t *buffer, uint16_t len) override
    {
        (void) buffer;
        Serial.printf("set feature 0x%02X (%u bytes)\n", report_id, (unsigned) len);
    }

    void _onOutput(uint8_t report_id, const uint8_t *buffer, uint16_t len) override
    {
        (void) report_id; (void) buffer; (void) len;
        outputs_received++;   /* rumble / light bar: the Vita has neither */
    }

private:
    static void put_le16(uint8_t *p, int16_t v)
    {
        p[0] = (uint8_t) v;
        p[1] = (uint8_t) ((uint16_t) v >> 8);
    }

    static uint16_t feature_report(uint8_t id, uint8_t *out)
    {
        uint8_t size = 0;
        for (auto &f : feature_sizes)
            if (f.id == id) size = f.size;
        if (!size) return 0;
        memset(out, 0, size);

        switch (id) {
        case 0x02:   /* calibration, USB order: bias, pitch+/-, yaw+/-, roll+/-, speed, accel */
            put_le16(out + 6, 8192);  put_le16(out + 8, -8192);
            put_le16(out + 10, 8192); put_le16(out + 12, -8192);
            put_le16(out + 14, 8192); put_le16(out + 16, -8192);
            put_le16(out + 18, 540);  put_le16(out + 20, 540);
            put_le16(out + 22, 8192); put_le16(out + 24, -8192);
            put_le16(out + 26, 8192); put_le16(out + 28, -8192);
            put_le16(out + 30, 8192); put_le16(out + 32, -8192);
            break;
        case 0x12:   /* controller MAC (reversed), 08 25 00, host MAC */
            for (int i = 0; i < 6; i++) out[i] = controller_mac[5 - i];
            out[6] = 0x08; out[7] = 0x25; out[8] = 0x00;
            break;
        case 0x81:
            for (int i = 0; i < 6; i++) out[i] = controller_mac[5 - i];
            break;
        case 0xA3: { /* firmware information */
            static const char date[] = "Sep 21 2018";
            static const char time[] = "04:50:51";
            memcpy(out, date, sizeof(date) - 1);
            memcpy(out + 16, time, sizeof(time) - 1);
            out[32] = 0x01;          /* hardware version */
            out[40] = 0x01;          /* firmware version */
            out[41] = 0x08;
            break;
        }
        default:
            break;
        }
        return size;
    }
};

DS4Device ds4;

/* ------------------------------------------------------------------ */
/* Vita state -> DS4 input report (63 bytes after the report id)       */
/* ------------------------------------------------------------------ */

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
    return 8;   /* released */
}

static void build_report(uint8_t *r, bool neutral)
{
    memset(r, 0, 63);
    uint32_t b = neutral ? 0 : state.buttons;
    uint8_t t = neutral ? 0 : state.touch;

    r[0] = neutral ? 128 : state.lx;
    r[1] = neutral ? 128 : state.ly;
    r[2] = neutral ? 128 : state.rx;
    r[3] = neutral ? 128 : state.ry;

    /* the Vita has PlayStation buttons: same symbols as the DS4 */
    uint8_t b0 = dpad_hat(b);
    if (b & VITA_SQUARE) b0 |= 0x10;
    if (b & VITA_CROSS) b0 |= 0x20;
    if (b & VITA_CIRCLE) b0 |= 0x40;
    if (b & VITA_TRIANGLE) b0 |= 0x80;
    r[4] = b0;

    /* L / R shoulders, rear pad zones for L2 / R2; swap options as in AirVita */
    bool l1 = b & (VITA_L | VITA_L1), l2 = t & TOUCH_ZL;
    bool r1 = b & (VITA_R | VITA_R1), r2 = t & TOUCH_ZR;
    if (t & TOUCH_SWAP_LEFT) { bool x = l1; l1 = l2; l2 = x; }
    if (t & TOUCH_SWAP_RIGHT) { bool x = r1; r1 = r2; r2 = x; }

    uint8_t b1 = 0;
    if (l1) b1 |= 0x01;
    if (r1) b1 |= 0x02;
    if (l2) b1 |= 0x04;
    if (r2) b1 |= 0x08;
    if (b & VITA_SELECT) b1 |= 0x10;                       /* Share */
    if (b & VITA_START) b1 |= 0x20;                        /* Options */
    if ((b & VITA_L3) || (t & TOUCH_L3)) b1 |= 0x40;
    if ((b & VITA_R3) || (t & TOUCH_R3)) b1 |= 0x80;
    r[5] = b1;

    uint8_t b2 = (uint8_t) (report_counter << 2);
    if (t & TOUCH_HOME) b2 |= 0x01;                        /* PS */
    if (t & TOUCH_CAPTURE) b2 |= 0x02;                     /* touchpad click */
    r[6] = b2;

    r[7] = l2 ? 0xFF : 0x00;                               /* L2 analog */
    r[8] = r2 ? 0xFF : 0x00;                               /* R2 analog */
    r[9] = (uint8_t) sensor_timestamp;
    r[10] = (uint8_t) (sensor_timestamp >> 8);
    /* gyro 0, accelerometer: resting flat, 1 g */
    r[19] = (uint8_t) 8192;
    r[20] = (uint8_t) (8192 >> 8);
    r[29] = 0x1A;                                          /* cable connected, battery 10/10 */
    r[32] = 1;                                             /* one touch report */
    r[33] = report_counter;
    r[34] = 0x80;                                          /* finger 1 up */
    r[38] = 0x80;                                          /* finger 2 up */
}

/* ------------------------------------------------------------------ */
/* network                                                             */
/* ------------------------------------------------------------------ */

static void send_text(const IPAddress &ip, uint16_t port, const char *text)
{
    data_udp.beginPacket(ip, port);
    data_udp.write((const uint8_t *) text, strlen(text));
    data_udp.endPacket();
}

static void handle_discovery()
{
    int size;
    while ((size = discovery_udp.parsePacket()) > 0) {
        char buf[64];
        int n = discovery_udp.read((uint8_t *) buf, sizeof(buf) - 1);
        if (n <= 0) continue;
        buf[n] = 0;
        if (strncmp(buf, "AVPAD? 1", 8)) continue;
        char reply[96];
        snprintf(reply, sizeof(reply), "AVPAD! 1 %d %s\n", PAD_DATA_PORT, cfg_name);
        /* answer from the data socket: the Vita then knows where to send */
        send_text(discovery_udp.remoteIP(), discovery_udp.remotePort(), reply);
        Serial.printf("discovery from %s\n", discovery_udp.remoteIP().toString().c_str());
    }
}

static void handle_data()
{
    int size;
    while ((size = data_udp.parsePacket()) > 0) {
        pad_packet_t p;
        int n = data_udp.read((uint8_t *) &p, sizeof(p));
        if (n != (int) sizeof(p) || memcmp(p.magic, "AVP1", 4)) {
            packets_rejected++;
            continue;
        }
        if (!paired) {
            /* first Vita heard: remember it */
            memcpy(paired_token, p.token, 16);
            prefs.putBytes("token", paired_token, 16);
            paired = true;
            Serial.printf("paired with the Vita at %s\n", data_udp.remoteIP().toString().c_str());
        } else if (memcmp(paired_token, p.token, 16)) {
            packets_rejected++;
            uint32_t now = millis();
            if (now - last_rejected_status_ms > 1000) {
                last_rejected_status_ms = now;
                send_text(data_udp.remoteIP(), data_udp.remotePort(), "AVPAD- 1 other-vita\n");
            }
            continue;
        }
        /* drop late packets; accept a restart of the sequence after a pause */
        uint32_t now = millis();
        bool fresh = !have_state || now - last_packet_ms > PAD_FAILSAFE_MS ||
                     (int32_t) (p.seq - last_seq) > 0;
        if (!fresh) continue;
        if (have_state && now - last_packet_ms > 100) {
            uint32_t gap = now - last_packet_ms;
            gaps++;
            if (gap > max_gap_ms) max_gap_ms = gap;
            if (gap >= PAD_FAILSAFE_MS) Serial.printf("no packet for %u ms: buttons were released\n", (unsigned) gap);
        }
        state = p;
        have_state = true;
        last_seq = p.seq;
        last_packet_ms = now;
        vita_ip = data_udp.remoteIP();
        vita_port = data_udp.remotePort();
        packets_ok++;
    }
}

/* ------------------------------------------------------------------ */
/* status LED (RGB LED of the DevKit boards, if any)                   */
/* ------------------------------------------------------------------ */

/* the RGB LED (WS2812) is on GPIO 48 (ESP32-S3-DevKitC-1 v1.0), 38 (v1.1)
 * or 21 (Waveshare ESP32-S3-Zero and similar): all three are driven, they
 * are free pins on the other boards. Many copies of the DevKitC only light
 * it once their "RGB" pads are soldered. */
#ifndef PAD_LED_PIN
#ifdef RGB_BUILTIN
#define PAD_LED_PIN RGB_BUILTIN
#endif
#endif
#ifndef PAD_LED_PIN2
#define PAD_LED_PIN2 38
#endif
#ifndef PAD_LED_PIN3
#define PAD_LED_PIN3 21
#endif

static void led_write(int pin, uint8_t r, uint8_t g, uint8_t b)
{
#if ESP_ARDUINO_VERSION_MAJOR >= 3
    rgbLedWrite(pin, r, g, b);
#else
    neopixelWrite(pin, r, g, b);
#endif
}

static void led(uint8_t r, uint8_t g, uint8_t b)
{
    static uint32_t last = 0xFFFFFFFF;
    uint32_t c = ((uint32_t) r << 16) | ((uint32_t) g << 8) | b;
    if (c == last) return;
    last = c;
#ifdef PAD_LED_PIN
    led_write(PAD_LED_PIN, r, g, b);
#endif
#if PAD_LED_PIN2 >= 0
    led_write(PAD_LED_PIN2, r, g, b);
#endif
#if PAD_LED_PIN3 >= 0
    led_write(PAD_LED_PIN3, r, g, b);
#endif
}

/* ------------------------------------------------------------------ */

void setup()
{
    Serial.begin(115200);   /* UART port of the board, for diagnostics */
    load_installer_config();

    uint64_t chip = ESP.getEfuseMac();
    for (int i = 0; i < 6; i++) controller_mac[i] = (uint8_t) (chip >> (8 * i));

    prefs.begin("airvita", false);
    paired = prefs.getBytes("token", paired_token, 16) == 16;

    /* a wired DualShock 4 (CUH-ZCT2) as seen by the Mac */
    USB.VID(0x054C);
    USB.PID(0x09CC);
    USB.firmwareVersion(0x0100);
    USB.manufacturerName("Sony Interactive Entertainment");
    USB.productName("Wireless Controller");
    HID.begin();
    USB.begin();

    pinMode(PAD_RESET_PIN, INPUT_PULLUP);

    WiFi.mode(WIFI_STA);
    WiFi.setHostname("airvita-pad");
    WiFi.setSleep(false);          /* Wi-Fi power saving delays packets by up to 100 ms */
    WiFi.setAutoReconnect(true);
    WiFi.onEvent([](WiFiEvent_t event, WiFiEventInfo_t info) {
        (void) event;
        wifi_reason = info.wifi_sta_disconnected.reason;
    }, ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
    WiFi.onEvent([](WiFiEvent_t event, WiFiEventInfo_t info) {
        (void) event; (void) info;
        wifi_reason = 0;
    }, ARDUINO_EVENT_WIFI_STA_GOT_IP);
    wifi_connect();
    wifi_started_ms = millis();

    data_udp.begin(PAD_DATA_PORT);
    discovery_udp.begin(PAD_DISCOVERY_PORT);

    Serial.printf("AirVita Pad: %s, Wi-Fi \"%s\" (%s), paired=%d\n", cfg_name, cfg_ssid,
                  cfg_from_installer ? "installer" : "config.h", paired);
}

void loop()
{
    static wl_status_t last_wifi = WL_IDLE_STATUS;
    static uint32_t reset_pressed_ms, last_log_ms;
    uint32_t now = millis();

    wl_status_t wifi = WiFi.status();

    /* small boards (ESP32-S3-Zero, Super Mini...) often cannot finish the
     * connection at full transmit power (it also looks like a password
     * error): every 20 s without Wi-Fi, switch between reduced and full power */
    if (wifi != WL_CONNECTED && now - wifi_started_ms > 20000) {
        wifi_low_power = !wifi_low_power;
        wifi_started_ms = now;
        Serial.printf("Wi-Fi not connected (reason %u): retrying at %s power\n", (unsigned) wifi_reason,
                      wifi_low_power ? "reduced" : "full");
        WiFi.disconnect();
        WiFi.setTxPower(wifi_low_power ? WIFI_POWER_8_5dBm : WIFI_POWER_19_5dBm);
        wifi_connect();
    }

    if (wifi != last_wifi) {
        last_wifi = wifi;
        if (wifi == WL_CONNECTED)
            Serial.printf("Wi-Fi connected, IP %s\n", WiFi.localIP().toString().c_str());
        else
            Serial.printf("Wi-Fi status %d\n", (int) wifi);
    }

    if (wifi == WL_CONNECTED) {
        handle_discovery();
        handle_data();
    }
    /* read the time again: a packet received just now has last_packet_ms
     * later than the "now" of the top of the loop, and the unsigned
     * difference would wrap around: the buttons would be released for one
     * report, then pressed again (repeated presses on the Mac) */
    now = millis();

    bool alive = have_state && (int32_t) (now - last_packet_ms) < PAD_FAILSAFE_MS && (state.flags & 1);

    /* a DS4 reports every 4 ms; the Vita sends ~60 times a second */
    uint32_t us = micros();
    if (us - last_report_us >= 4000 && HID.ready()) {
        uint8_t report[63];
        sensor_timestamp += (uint16_t) ((us - last_report_us) * 3 / 16);  /* 5.33 us units */
        last_report_us = us;
        build_report(report, !alive);
        if (HID.SendReport(0x01, report, sizeof(report), 4)) {
            reports_sent++;
            report_counter = (report_counter + 1) & 0x3F;
        }
    }

    /* tell the Vita how things are, once a second */
    if (have_state && now - last_status_ms >= 1000 && wifi == WL_CONNECTED) {
        last_status_ms = now;
        char text[64];
        snprintf(text, sizeof(text), "AVPAD+ 1 usb=%d paired=%d\n", HID.ready() ? 1 : 0, paired ? 1 : 0);
        send_text(vita_ip, vita_port, text);
    }

    /* status line for the installer's "board log" (UART port, 115200 bauds) */
    if (now - last_log_ms >= 3000) {
        last_log_ms = now;
        static const char *const names[] = { "attente", "réseau introuvable", "recherche terminée", "connecté",
                                             "mot de passe refusé ou connexion échouée", "connexion perdue",
                                             "déconnecté" };
        const char *w = wifi == WL_NO_SHIELD ? "pas de Wi-Fi" : (int) wifi >= 0 && (int) wifi <= 6 ? names[wifi] : "?";
        if (wifi != WL_CONNECTED) {
            int kind = wifi_fail_kind();
            if (kind == WIFI_FAIL_NOT_FOUND) w = "réseau introuvable (nom, 5 GHz seulement, ou trop loin)";
            else if (kind == WIFI_FAIL_PASSWORD) w = "mot de passe refusé";
        }
        Serial.printf("AVPAD-STATUS wifi=\"%s\" (%s) ssid=\"%s\" ip=%s rssi=%d usb=%d vita=%d paired=%d "
                      "packets=%u rejected=%u gaps=%u maxgap=%u name=\"%s\"\n",
                      w, cfg_from_installer ? "installer" : "config.h", cfg_ssid,
                      wifi == WL_CONNECTED ? WiFi.localIP().toString().c_str() : "-",
                      wifi == WL_CONNECTED ? (int) WiFi.RSSI() : 0, HID.ready() ? 1 : 0, alive ? 1 : 0,
                      paired ? 1 : 0, (unsigned) packets_ok, (unsigned) packets_rejected, (unsigned) gaps,
                      (unsigned) max_gap_ms, cfg_name);
    }

    /* hold BOOT 3 s: forget the paired Vita */
    if (digitalRead(PAD_RESET_PIN) == LOW) {
        if (!reset_pressed_ms) reset_pressed_ms = now ? now : 1;
        if (now - reset_pressed_ms > 3000 && paired) {
            prefs.remove("token");
            paired = false;
            have_state = false;
            Serial.println("paired Vita forgotten");
        }
    } else {
        reset_pressed_ms = 0;
    }

    /* red: no Wi-Fi (slow blink: network not found, fast blink: password
     * refused), blue: waiting for the Vita, green: playing, purple: no USB */
    if (wifi != WL_CONNECTED) {
        int kind = wifi_fail_kind();
        bool on = kind == WIFI_FAIL_NOT_FOUND ? (now / 500) % 2 == 0
                : kind == WIFI_FAIL_PASSWORD  ? (now / 125) % 2 == 0
                : true;
        if (on) led(48, 0, 0);
        else led(0, 0, 0);
    }
    else if (!HID.ready()) led(36, 0, 36);
    else if (alive) led(0, 48, 0);
    else led(0, 0, 48);

    delay(1);
}
