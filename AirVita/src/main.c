/*
 * AirVita - AirPlay screen-mirroring receiver + Wi-Fi controller for PS Vita
 *
 *  - The Mac sees the Vita as an AirPlay display (UxPlay library port).
 *  - The Vita buttons go over Wi-Fi to the AirVita Pad adapter (ESP32-S3)
 *    plugged into the Mac, which shows up there as a wired PS4 controller.
 *    No Bluetooth: it shares the Vita's only 2.4 GHz radio with the Wi-Fi of
 *    the mirroring, and loses it for seconds at a time.
 *
 * Copyright (c) 2026 AirVita contributors. GPL-3.0-or-later.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <ctype.h>
#include <strings.h>

#include <psp2/ctrl.h>
#include <psp2/touch.h>
#include <psp2/power.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/io/devctl.h>
#include <psp2/appmgr.h>
#include <vita2d.h>

#include <openssl/rand.h>

#include "raop.h"
#include "dnssd.h"
#include "logger.h"

#include "touch_map.h"

#include "log.h"
#include "video_vita.h"
#include "h264_sps.h"
#include "audio_vita.h"
#include "mac_remote.h"
#include "i18n.h"
#include "moonlight.h"
#include "pad_wifi.h"
#include "ui.h"
#include "vita_net.h"
#include "vita_compat.h"

#define CONFIG_PATH   AIRVITA_DATA_DIR "/config.txt"
/* Wi-Fi page of the system Settings (homebrew cannot choose the network
 * itself: no such call in SceNetCtl). "wifi_uri" in config.txt overrides it;
 * if the system refuses it, the Settings home page opens instead. */
#define WIFI_SETTINGS_URI          "settings_dlg:wifi"
#define WIFI_SETTINGS_FALLBACK_URI "settings_dlg:"
#define KEYFILE_PATH  AIRVITA_DATA_DIR "/airplay.pem"

#define COLOR_BG      RGBA8(0, 0, 0, 255)

#define HOLD_FRAMES   120  /* 2 seconds at 60 Hz */

/* ------------------------------------------------------------------ */
/* configuration                                                      */
/* ------------------------------------------------------------------ */

typedef struct {
    char name[64];
    int width;
    int height;
    int max_fps;
    uint8_t options;   /* VITA_NS_TOUCH_SWAP_LEFT / _RIGHT */
    int pull;          /* drain pictures held by the decoder */
    int audio;         /* play the Mac sound on the Vita */
    int audio_buffer;  /* audio jitter buffer, ms */
    char mac_ip[32];   /* optional: where airvita-agent runs */
    int agent_port;
    char agent_token[40];
    int app_fullscreen; /* OUVRIR also moves the app to the Vita screen, full screen */
    int auto_mirror;    /* ask the Mac agent to start mirroring when AirVita starts */
    char pad_ip[32];    /* optional: fixed address of the adapter */
    char wifi_uri[96];  /* system page opened by the Wi-Fi button */
    char moonlight_id[16]; /* "Jouer à distance": title id of Moonlight */
    char internet_host[128]; /* remote_pad_host: the home box seen from the Internet */
    int stream_fps;        /* built-in Moonlight client */
    int stream_bitrate;    /* kb/s at home */
    int stream_bitrate_internet;
    int stream_gamepad;    /* also send the buttons to Sunshine (no gamepad on macOS today) */
    char extra[1024];   /* other lines (remote_pad_host...), kept as they are */
} config_t;

static config_t cfg;

static void config_defaults(void)
{
    snprintf(cfg.name, sizeof(cfg.name), "PS Vita");
    cfg.width = 960;
    cfg.height = 544;
    cfg.max_fps = 60;
    cfg.options = 0;
    cfg.pull = 1;
    cfg.audio = 1;
    cfg.audio_buffer = 120;
    cfg.mac_ip[0] = 0;
    cfg.agent_port = MAC_REMOTE_TCP_PORT;
    cfg.agent_token[0] = 0;
    cfg.app_fullscreen = 1;
    cfg.auto_mirror = 0;
    cfg.pad_ip[0] = 0;
    snprintf(cfg.wifi_uri, sizeof(cfg.wifi_uri), "%s", WIFI_SETTINGS_URI);
    snprintf(cfg.moonlight_id, sizeof(cfg.moonlight_id), "XYZZ00002");
    cfg.internet_host[0] = 0;
    cfg.stream_fps = 60;
    cfg.stream_bitrate = 8000;
    cfg.stream_bitrate_internet = 3000;
    cfg.stream_gamepad = 0;
    cfg.extra[0] = 0;
}

static void config_load(void)
{
    config_defaults();
    FILE *f = fopen(CONFIG_PATH, "r");
    if (!f) return;
    char line[160];
    while (fgets(line, sizeof(line), f)) {
        char *eq = strchr(line, '=');
        if (!eq || line[0] == '#') continue;
        *eq = 0;
        char *key = line, *val = eq + 1;
        val[strcspn(val, "\r\n")] = 0;
        if (!strcmp(key, "name") && val[0]) snprintf(cfg.name, sizeof(cfg.name), "%s", val);
        else if (!strcmp(key, "width")) cfg.width = atoi(val);
        else if (!strcmp(key, "height")) cfg.height = atoi(val);
        else if (!strcmp(key, "fps")) cfg.max_fps = atoi(val);
        else if (!strcmp(key, "pull")) cfg.pull = atoi(val) ? 1 : 0;
        else if (!strcmp(key, "audio")) cfg.audio = atoi(val) ? 1 : 0;
        else if (!strcmp(key, "audio_buffer")) cfg.audio_buffer = atoi(val);
        else if (!strcmp(key, "mac_ip")) snprintf(cfg.mac_ip, sizeof(cfg.mac_ip), "%s", val);
        else if (!strcmp(key, "agent_port")) cfg.agent_port = atoi(val);
        else if (!strcmp(key, "agent_token")) snprintf(cfg.agent_token, sizeof(cfg.agent_token), "%s", val);
        else if (!strcmp(key, "app_fullscreen")) cfg.app_fullscreen = atoi(val) ? 1 : 0;
        else if (!strcmp(key, "auto_mirror")) cfg.auto_mirror = atoi(val) ? 1 : 0;
        else if (!strcmp(key, "pad")) { /* old "pad=bt|wifi": always the Wi-Fi adapter now */ }
        else if (!strcmp(key, "pad_ip")) snprintf(cfg.pad_ip, sizeof(cfg.pad_ip), "%s", val);
        else if (!strcmp(key, "wifi_uri")) {
            if (val[0]) snprintf(cfg.wifi_uri, sizeof(cfg.wifi_uri), "%s", val);
        }
        else if (!strcmp(key, "swap_l")) cfg.options = (cfg.options & ~VITA_NS_TOUCH_SWAP_LEFT) | (atoi(val) ? VITA_NS_TOUCH_SWAP_LEFT : 0);
        else if (!strcmp(key, "swap_r")) cfg.options = (cfg.options & ~VITA_NS_TOUCH_SWAP_RIGHT) | (atoi(val) ? VITA_NS_TOUCH_SWAP_RIGHT : 0);
        else if (!strcmp(key, "remote_pad_host")) snprintf(cfg.internet_host, sizeof(cfg.internet_host), "%s", val);
        else if (!strcmp(key, "stream_fps")) cfg.stream_fps = atoi(val) >= 45 ? 60 : 30;
        else if (!strcmp(key, "stream_bitrate")) cfg.stream_bitrate = atoi(val);
        else if (!strcmp(key, "stream_bitrate_internet")) cfg.stream_bitrate_internet = atoi(val);
        else if (!strcmp(key, "stream_gamepad")) cfg.stream_gamepad = atoi(val) ? 1 : 0;
        else if (!strcmp(key, "lang")) i18n_en = !strncmp(val, "en", 2);
        else if (!strcmp(key, "moonlight_titleid")) {
            if (strlen(val) == 9) snprintf(cfg.moonlight_id, sizeof(cfg.moonlight_id), "%s", val);
        } else if (key[0] && strlen(cfg.extra) + strlen(key) + strlen(val) + 3 < sizeof(cfg.extra)) {
            /* used by other programs (the Moonlight plugin): keep it */
            strcat(cfg.extra, key);
            strcat(cfg.extra, "=");
            strcat(cfg.extra, val);
            strcat(cfg.extra, "\n");
        }
    }
    fclose(f);
    if (cfg.width < 320 || cfg.width > VIDEO_MAX_WIDTH) cfg.width = 960;
    if (cfg.height < 240 || cfg.height > VIDEO_MAX_HEIGHT) cfg.height = 544;
    if (cfg.audio_buffer < 20 || cfg.audio_buffer > 500) cfg.audio_buffer = 120;
    if (cfg.agent_port <= 0 || cfg.agent_port > 65535) cfg.agent_port = MAC_REMOTE_TCP_PORT;
}

/* 32 hex characters identifying this Vita for airvita-agent on the Mac */
static int token_valid(const char *t)
{
    if (strlen(t) != 32) return 0;
    for (const char *p = t; *p; p++) if (!isxdigit((unsigned char) *p)) return 0;
    return 1;
}

/* never ask the Mac for more than the hardware decoder accepted */
static void config_clamp_to_decoder(void)
{
    if (cfg.width > video_max_width()) cfg.width = video_max_width();
    if (cfg.height > video_max_height()) cfg.height = video_max_height();
    if (cfg.max_fps < 10 || cfg.max_fps > 60) cfg.max_fps = 60;
    if (cfg.max_fps > 30 && cfg.max_fps < 60) cfg.max_fps = 60;   /* only 60 or 30 now (45 removed) */
}

static void config_save(void)
{
    FILE *f = fopen(CONFIG_PATH, "w");
    if (!f) return;
    fprintf(f, "# AirVita configuration\n");
    fprintf(f, "name=%s\nwidth=%d\nheight=%d\nfps=%d\npull=%d\n", cfg.name, cfg.width, cfg.height,
            cfg.max_fps, cfg.pull);
    fprintf(f, "audio=%d\naudio_buffer=%d\n", cfg.audio, cfg.audio_buffer);
    fprintf(f, "mac_ip=%s\nagent_port=%d\nagent_token=%s\napp_fullscreen=%d\nauto_mirror=%d\n", cfg.mac_ip,
            cfg.agent_port, cfg.agent_token, cfg.app_fullscreen, cfg.auto_mirror);
    fprintf(f, "pad_ip=%s\n", cfg.pad_ip);
    if (strcmp(cfg.wifi_uri, WIFI_SETTINGS_URI)) fprintf(f, "wifi_uri=%s\n", cfg.wifi_uri);
    fprintf(f, "swap_l=%d\nswap_r=%d\n", (cfg.options & VITA_NS_TOUCH_SWAP_LEFT) ? 1 : 0,
            (cfg.options & VITA_NS_TOUCH_SWAP_RIGHT) ? 1 : 0);
    fprintf(f, "moonlight_titleid=%s\n", cfg.moonlight_id);
    fprintf(f, "lang=%s\n", i18n_en ? "en" : "fr");
    fprintf(f, "remote_pad_host=%s\n", cfg.internet_host);
    fprintf(f, "stream_fps=%d\nstream_bitrate=%d\nstream_bitrate_internet=%d\nstream_gamepad=%d\n",
            cfg.stream_fps, cfg.stream_bitrate, cfg.stream_bitrate_internet, cfg.stream_gamepad);
    fputs(cfg.extra, f);
    fclose(f);
}

/* ------------------------------------------------------------------ */
/* AirPlay state shared with the UxPlay callbacks                     */
/* ------------------------------------------------------------------ */

static raop_t *raop;
static dnssd_t *dnssd;
static unsigned short raop_port;

static volatile int connections;
static volatile bool mirroring;
static volatile bool reset_requested;
static char client_name[64];

static void cb_log(void *cls, int level, const char *msg)
{
    (void) cls;
    LOG("[%d] %s", level, msg);
    /* raop.c logs "Remote: <ip>" for each new connection: that is the Mac */
    if (msg && !strncmp(msg, "Remote: ", 8)) mac_remote_set_airplay_ip(msg + 8);
}

static void cb_conn_init(void *cls) { (void) cls; connections++; }

static void cb_conn_destroy(void *cls)
{
    (void) cls;
    if (connections > 0) connections--;
}

static void cb_conn_reset(void *cls, int reason)
{
    (void) cls;
    LOG("connection reset (reason %d)", reason);
    mirroring = false;
    reset_requested = true;
    audio_flush();
}

static void cb_conn_feedback(void *cls) { (void) cls; }

static void cb_video_process(void *cls, raop_ntp_t *ntp, video_decode_struct *data)
{
    (void) cls; (void) ntp;
    if (data->is_h265 || ml_streaming()) return;   /* the decoder belongs to Moonlight */
    mirroring = true;
    video_submit(data->data, data->data_len, data->ntp_time_local);
}

static void cb_audio_process(void *cls, raop_ntp_t *ntp, audio_decode_struct *data)
{
    (void) cls; (void) ntp;
    if (data->data_len <= 0 || ml_streaming()) return;
    audio_submit(data->data, data->data_len, data->ct);
}

static void cb_video_pause(void *cls) { (void) cls; }
static void cb_video_resume(void *cls) { (void) cls; }
static void cb_audio_flush(void *cls) { (void) cls; audio_flush(); }
static void cb_video_flush(void *cls) { (void) cls; }
static double cb_audio_set_client_volume(void *cls) { (void) cls; return audio_get_volume(); }
static void cb_audio_set_volume(void *cls, float volume)
{
    (void) cls;
    LOG("audio: volume %.1f dB", (double) volume);
    audio_set_volume(volume);
}
static void cb_audio_set_metadata(void *cls, const void *buffer, int buflen) { (void) cls; (void) buffer; (void) buflen; }
static void cb_audio_set_coverart(void *cls, const void *buffer, int buflen) { (void) cls; (void) buffer; (void) buflen; }
static void cb_audio_stop_coverart(void *cls) { (void) cls; }
static void cb_audio_set_progress(void *cls, uint32_t *start, uint32_t *curr, uint32_t *end)
{
    (void) cls; (void) start; (void) curr; (void) end;
}
static void cb_audio_get_format(void *cls, unsigned char *ct, unsigned short *spf, bool *using_screen,
                                bool *is_media, uint64_t *audio_format)
{
    (void) cls;
    LOG("audio: ct=%d spf=%d usingScreen=%d isMedia=%d format=0x%llx", *ct, *spf, *using_screen,
        *is_media, (unsigned long long) *audio_format);
    audio_flush();
}

static void cb_video_reset(void *cls, reset_type_t type)
{
    (void) cls;
    LOG("video reset (type %d)", (int) type);
    mirroring = false;
    video_reset();
}

static int cb_video_set_codec_and_size(void *cls, video_codec_t codec, unsigned short width_source,
                                       unsigned short height_source, unsigned short x_offset,
                                       unsigned short y_offset, unsigned short width, unsigned short height)
{
    (void) cls;
    LOG("video: codec %d source %ux%u offset %u,%u size %ux%u", (int) codec, width_source,
        height_source, x_offset, y_offset, width, height);
    video_set_source_size(width_source, height_source);
    h264_set_single_ref(1);   /* AirPlay: one reference frame (see h264_sps.h) */
    return 0;
}

static void cb_mirror_video_running(void *cls, bool is_running)
{
    (void) cls;
    mirroring = is_running;
    if (!is_running) {
        video_reset();
        audio_flush();
    }
}

static void cb_report_client_request(void *cls, char *deviceid, char *model, char *name, bool *admit)
{
    (void) cls;
    LOG("connection request from %s (%s) id %s", name ? name : "?", model ? model : "?",
        deviceid ? deviceid : "?");
    snprintf(client_name, sizeof(client_name), "%s", name ? name : "Mac");
    *admit = true;
}

static void cb_display_pin(void *cls, char *pin) { (void) cls; LOG("PIN: %s", pin); }
static void cb_register_client(void *cls, const char *device_id, const char *pk, const char *name)
{
    (void) cls; (void) device_id; (void) pk; (void) name;
}
static bool cb_check_register(void *cls, const char *pk) { (void) cls; (void) pk; return true; }
static const char *cb_passwd(void *cls, int *len) { (void) cls; *len = 0; return NULL; }
static void cb_export_dacp(void *cls, const char *active_remote, const char *dacp_id)
{
    (void) cls; (void) active_remote; (void) dacp_id;
}
static void cb_get_custom_profile(void *cls, const char **profile) { (void) cls; *profile = NULL; }

/* HLS (YouTube-style casting) is disabled; these stay as safe no-ops */
static void cb_on_video_play(void *cls, const char *location, const float start) { (void) cls; (void) location; (void) start; }
static void cb_on_video_scrub(void *cls, const float position) { (void) cls; (void) position; }
static void cb_on_video_rate(void *cls, const float rate) { (void) cls; (void) rate; }
static void cb_on_video_stop(void *cls) { (void) cls; }
static void cb_on_video_acquire_playback_info(void *cls, playback_info_t *info) { (void) cls; (void) info; }
static float cb_on_video_playlist_remove(void *cls) { (void) cls; return 0.0f; }

/* ------------------------------------------------------------------ */
/* AirPlay server start/stop (mirrors uxplay.cpp)                     */
/* ------------------------------------------------------------------ */

static int start_airplay(void)
{
    unsigned char mac[6];
    char mac_str[18];
    int err = 0;

    if (airvita_get_mac(mac) < 0) {
        airvita_random_bytes(mac, sizeof(mac));
        mac[0] = (mac[0] & 0xFE) | 0x02; /* locally administered */
    }
    snprintf(mac_str, sizeof(mac_str), "%02x:%02x:%02x:%02x:%02x:%02x",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);

    dnssd = dnssd_init(cfg.name, strlen(cfg.name), (const char *) mac, sizeof(mac), 0, &err);
    if (err || !dnssd) {
        LOG("dnssd_init failed: %d", err);
        return -1;
    }
    dnssd_set_airplay_features(dnssd, 0, 0);   /* no HLS video */
    dnssd_set_airplay_features(dnssd, 4, 0);
    dnssd_set_airplay_features(dnssd, 42, 0);  /* no H.265 */
    dnssd_set_airplay_features(dnssd, 27, 0);  /* AirPlay 2 pairing, like UxPlay default */

    raop_callbacks_t cbs;
    memset(&cbs, 0, sizeof(cbs));
    cbs.conn_init = cb_conn_init;
    cbs.conn_destroy = cb_conn_destroy;
    cbs.conn_reset = cb_conn_reset;
    cbs.conn_feedback = cb_conn_feedback;
    cbs.audio_process = cb_audio_process;
    cbs.video_process = cb_video_process;
    cbs.audio_flush = cb_audio_flush;
    cbs.video_flush = cb_video_flush;
    cbs.video_pause = cb_video_pause;
    cbs.video_resume = cb_video_resume;
    cbs.audio_set_client_volume = cb_audio_set_client_volume;
    cbs.audio_set_volume = cb_audio_set_volume;
    cbs.audio_get_format = cb_audio_get_format;
    cbs.audio_set_metadata = cb_audio_set_metadata;
    cbs.audio_set_coverart = cb_audio_set_coverart;
    cbs.audio_stop_coverart_rendering = cb_audio_stop_coverart;
    cbs.audio_set_progress = cb_audio_set_progress;
    cbs.report_client_request = cb_report_client_request;
    cbs.display_pin = cb_display_pin;
    cbs.register_client = cb_register_client;
    cbs.check_register = cb_check_register;
    cbs.passwd = cb_passwd;
    cbs.export_dacp = cb_export_dacp;
    cbs.video_reset = cb_video_reset;
    cbs.video_set_codec_and_size = cb_video_set_codec_and_size;
    cbs.get_custom_profile = cb_get_custom_profile;
    cbs.mirror_video_running = cb_mirror_video_running;
    cbs.on_video_play = cb_on_video_play;
    cbs.on_video_scrub = cb_on_video_scrub;
    cbs.on_video_rate = cb_on_video_rate;
    cbs.on_video_stop = cb_on_video_stop;
    cbs.on_video_playlist_remove = cb_on_video_playlist_remove;
    cbs.on_video_acquire_playback_info = cb_on_video_acquire_playback_info;

    raop = raop_init(&cbs);
    if (!raop) {
        LOG("raop_init failed");
        return -2;
    }
    raop_set_log_callback(raop, cb_log, NULL);
    raop_set_log_level(raop, LOGGER_INFO);
    if (raop_init2(raop, 1, mac_str, KEYFILE_PATH)) {
        LOG("raop_init2 failed");
        free(raop);
        raop = NULL;
        return -3;
    }

    raop_set_plist(raop, "width", cfg.width);
    raop_set_plist(raop, "height", cfg.height);
    raop_set_plist(raop, "refreshRate", 60);
    raop_set_plist(raop, "maxFPS", cfg.max_fps);

    unsigned short tcp[3] = {0}, udp[3] = {0};
    raop_set_tcp_ports(raop, tcp);
    raop_set_udp_ports(raop, udp);

    raop_port = raop_get_port(raop);
    raop_start_httpd(raop, &raop_port);
    raop_set_port(raop, raop_port);
    raop_set_dnssd(raop, dnssd);

    if (dnssd_register_raop(dnssd, raop_port)) {
        LOG("dnssd_register_raop failed");
        return -4;
    }
    if (dnssd_register_airplay(dnssd, raop_port)) {
        LOG("dnssd_register_airplay failed");
        return -5;
    }
    LOG("AirPlay receiver \"%s\" ready on port %u (features 0x%llX)", cfg.name, raop_port,
        (unsigned long long) dnssd_get_airplay_features(dnssd));
    return 0;
}

static void stop_airplay(void)
{
    if (raop) {
        raop_destroy(raop);
        raop = NULL;
    }
    if (dnssd) {
        dnssd_unregister_raop(dnssd);
        dnssd_unregister_airplay(dnssd);
        dnssd_destroy(dnssd);
        dnssd = NULL;
    }
}

static void restart_httpd(void)
{
    if (!raop) return;
    LOG("restarting AirPlay server for the next connection");
    raop_stop_httpd(raop);
    raop_remove_known_connections(raop);
    unsigned short port = raop_get_port(raop);
    raop_start_httpd(raop, &port);
    raop_set_port(raop, port);
    video_reset();
}

/* ------------------------------------------------------------------ */
/* UI                                                                 */
/* ------------------------------------------------------------------ */

/* ------------------------------------------------------------------ */
/* "Jouer à distance": Moonlight (game streaming from Sunshine)        */
/* ------------------------------------------------------------------ */

static int moonlight_installed(void)
{
    char path[64];
    SceIoStat st;
    snprintf(path, sizeof(path), "ux0:app/%s/eboot.bin", cfg.moonlight_id);
    return sceIoGetstat(path, &st) >= 0;
}

static int moonlight_ok;          /* refreshed when the menu opens */
static int launch_moonlight;      /* set by the tile: started on exit */

typedef struct {
    int x, y, w, h;
    const char *label;
} button_t;

enum {
    BTN_HOME = 0,
    BTN_CAPTURE,
    BTN_SWAP_L,
    BTN_SWAP_R,
    BTN_ADAPTER,
    BTN_APPS,
    BTN_REMOTE,
    BTN_HIDE,
    BTN_COUNT
};

/* main menu: two rows of 4 tiles */
static const button_t buttons[BTN_COUNT] = {
    { 40, 232, 208, 92, "HOME" },
    { 264, 232, 208, 92, "CAPTURE" },
    { 488, 232, 208, 92, "L / ZL" },
    { 712, 232, 208, 92, "R / ZR" },
    { 40, 340, 208, 92, "JUMELER" },
    { 264, 340, 208, 92, "APPLIS DU MAC" },
    { 488, 340, 208, 92, "A DISTANCE" },
    { 712, 340, 208, 92, "MASQUER" },
};

/* "Applications du Mac" page */
#define APP_COLS 4
#define APP_X(i) (40 + ((i) % APP_COLS) * 222)
#define APP_Y(i) (134 + ((i) / APP_COLS) * 66)
#define APP_W 210
#define APP_H 56
#define APP_ICON 40

enum { APB_REFRESH = 0, APB_LIST, APB_MODE, APB_BACK, APB_COUNT };
static const button_t app_buttons[APB_COUNT] = {
    { 40, 424, 280, 64, "Actualiser" },
    { 600, 34, 320, 44, "Liste" },          /* Favoris | Ouvertes, in the header */
    { 340, 424, 280, 64, "Mode" },
    { 640, 424, 280, 64, "Retour" },
};

/* FR | EN, in the header of the main menu */
static const button_t lang_button = { 196, 36, 104, 40, "LANG" };
/* under the title: the Wi-Fi network the Vita is on, touch to change it */
static const button_t wifi_button = { 34, 74, 362, 30, "WIFI" };
/* next to it: picture rate asked from the Mac, 60 or 30. Fewer pictures =
 * more data per picture (sharper when the bitrate is low), but the Vita's
 * decoder holds a few pictures, so a little more delay */
static const button_t fps_button = { 404, 74, 112, 30, "FPS" };

/* "Écran du Mac" button, in the status card of the main menu */
static const button_t screen_button = { 712, 130, 194, 72, "ECRAN" };

/* "Écran du Mac" page: separate display + up to 7 Mac screens, 2 columns */
#define SCR_X(i) (40 + ((i) % 2) * 444)
#define SCR_Y(i) (134 + ((i) / 2) * 70)
#define SCR_W 436
#define SCR_H 62
/* separate display, maximum sharpness, then the Mac's screens: 4 rows of 2 */
#define SCR_FIXED 2
#define SCR_ENTRIES 8

enum { SCB_REFRESH = 0, SCB_AUTO, SCB_AIRPLAY, SCB_BACK, SCB_COUNT };
static const button_t screen_buttons[SCB_COUNT] = {
    { 40, 424, 205, 64, "Actualiser" },
    { 265, 424, 205, 64, "Réglage du Mac" },
    { 490, 424, 205, 64, "Autre AirPlay" },
    { 715, 424, 205, 64, "Retour" },
};

/* "Autre écran AirPlay" page: same grid as the screens */
enum { AIRB_REFRESH = 0, AIRB_BACK, AIRB_COUNT };
static const button_t airplay_buttons[AIRB_COUNT] = {
    { 40, 424, 280, 64, "Actualiser" },
    { 640, 424, 280, 64, "Retour" },
};

static int point_in(const button_t *b, int x, int y)
{
    return x >= b->x && x < b->x + b->w && y >= b->y && y < b->y + b->h;
}

/* tile: title, subtitle, optional switch (toggle 0/1, -1 = none), hold progress */
static void draw_tile(vita2d_pgf *font, const button_t *b, const char *title, const char *sub,
                      int primary, int pressed, int toggle, float progress)
{
    unsigned int bg = primary ? (pressed ? UI_ACCENT_DOWN : UI_ACCENT) : (pressed ? UI_TILE_DOWN : UI_TILE);
    ui_round_rect(b->x, b->y, b->w, b->h, 16, bg);
    int text_w = b->w - 40 - (toggle >= 0 ? 60 : 0);
    ui_text_fit(font, b->x + 20, b->y + 40, text_w, 0.92f, UI_TEXT, title);
    ui_text_fit(font, b->x + 20, b->y + 66, b->w - 40, 0.62f,
                primary ? RGBA8(224, 231, 255, 255) : UI_MUTED, sub);
    if (toggle >= 0) ui_switch(b->x + b->w - 66, b->y + 18, toggle);
    if (progress > 0.0f) ui_progress(b->x + 20, b->y + b->h - 14, b->w - 40, 6, progress, UI_TRACK, UI_CYAN);
}

/* simple rounded button with a centered label */
static void draw_button(vita2d_pgf *font, const button_t *b, const char *label, unsigned int bg)
{
    ui_round_rect(b->x, b->y, b->w, b->h, 16, bg);
    ui_text_centered(font, b->x, b->w, b->y + b->h / 2 + 9, 0.85f, UI_TEXT, label);
}

static void draw_exit_bar(vita2d_pgf *font, unsigned int exit_hold)
{
    if (!exit_hold) return;
    float p = exit_hold >= HOLD_FRAMES ? 1.0f : (float) exit_hold / HOLD_FRAMES;
    ui_round_rect(330, 470, 300, 44, 22, UI_CARD);
    ui_text_centered(font, 330, 300, 490, 0.66f, UI_TEXT, TR("Fermeture d'AirVita...", "Closing AirVita..."));
    ui_progress(354, 500, 252, 6, p, UI_TRACK, UI_WARN);
}

/* "Réactif · 60" / "Net · 30": the Mac reads maxFPS when it connects, so a
 * running mirroring is restarted (the Mac agent starts it again) */
static void set_picture_rate(int fps)
{
    cfg.max_fps = fps;
    config_save();
    if (raop) raop_set_plist(raop, "maxFPS", fps);
    LOG("picture rate: %d fps%s", fps, connections > 0 ? ", restarting the mirroring" : "");
    if (connections > 0) {
        restart_httpd();
        mac_remote_request_mirror(1);
    }
}

/* the system Settings, Wi-Fi page: AirVita stays open behind it */
static void open_wifi_settings(void)
{
    int r = sceAppMgrLaunchAppByUri(0xFFFFF, cfg.wifi_uri);
    LOG("Wi-Fi settings: %s -> 0x%08X", cfg.wifi_uri, r);
    if (r < 0) {
        r = sceAppMgrLaunchAppByUri(0xFFFFF, WIFI_SETTINGS_FALLBACK_URI);
        LOG("Wi-Fi settings: %s -> 0x%08X", WIFI_SETTINGS_FALLBACK_URI, r);
    }
}

static void draw_overlay(vita2d_pgf *font, const char *ip, int gate_ok, uint8_t touch_buttons,
                         unsigned int exit_hold)
{
    char line[192], detail[192], status[160];
    ui_background(mirroring);

    /* header */
    ui_text_bold(font, 40, 66, 1.55f, UI_TEXT, "AirVita");

    /* language, can be changed at any time */
    const button_t *lb = &lang_button;
    int lhalf = lb->w / 2;
    ui_round_rect(lb->x, lb->y, lb->w, lb->h, lb->h / 2, UI_TILE);
    ui_round_rect(lb->x + 3 + (i18n_en ? lhalf : 0), lb->y + 3, lhalf - 6, lb->h - 6, (lb->h - 6) / 2, UI_ACCENT);
    ui_text_centered(font, lb->x, lhalf, lb->y + 27, 0.68f, i18n_en ? UI_MUTED : UI_TEXT, "FR");
    ui_text_centered(font, lb->x + lhalf, lhalf, lb->y + 27, 0.68f, i18n_en ? UI_TEXT : UI_MUTED, "EN");
    /* Wi-Fi network: touch to open the system's Wi-Fi settings */
    {
        char ssid[40];
        airvita_get_ssid(ssid, sizeof(ssid));
        const button_t *wb = &wifi_button;
        ui_round_rect(wb->x, wb->y, wb->w, wb->h, wb->h / 2, UI_TILE);
        snprintf(line, sizeof(line), TR("Wi-Fi « %s »  ·  %s  ›", "Wi-Fi \"%s\"  ·  %s  ›"),
                 ssid[0] ? ssid : "?", ip);
        ui_text_fit(font, wb->x + 14, wb->y + 21, wb->w - 24, 0.62f, UI_MUTED, line);

        const button_t *fb = &fps_button;
        int fps = cfg.max_fps;
        ui_round_rect(fb->x, fb->y, fb->w, fb->h, fb->h / 2, fps <= 30 ? UI_ACCENT : UI_TILE);
        ui_text_centered(font, fb->x, fb->w, fb->y + 21, 0.6f, UI_TEXT,
                         fps <= 30 ? TR("Net · 30", "Sharp · 30") : TR("Réactif · 60", "Fast · 60"));
    }

    /* header pills: controller and sound, right-aligned */
    const char *pad_text;
    unsigned int pad_dot;
    pad_text = gate_ok ? TR("Manette Wi-Fi", "Wi-Fi controller") : TR("Manette Wi-Fi : recherche", "Wi-Fi controller: searching");
    pad_dot = gate_ok ? UI_OK : UI_WARN;
    int ast = audio_get_state();
    unsigned int audio_dot = ast == AUDIO_ST_PLAY ? UI_OK
                           : (ast == AUDIO_ST_OFF || ast == AUDIO_ST_MISSING) ? UI_DIM : UI_WARN;
    const char *audio_text = ast == AUDIO_ST_PLAY ? TR("lecture", "playing")
                           : ast == AUDIO_ST_OFF ? TR("coupé", "off")
                           : ast == AUDIO_ST_MISSING ? TR("indisponible", "unavailable")
                           : ast == AUDIO_ST_WAIT ? TR("en attente", "waiting") : TR("prêt", "ready");
    snprintf(detail, sizeof(detail), TR("Son : %s", "Sound: %s"), audio_text);
    int pw = ui_pill_width(font, 250, pad_dot, pad_text);
    int aw = ui_pill_width(font, 300, audio_dot, detail);
    ui_pill(font, 920 - pw, 36, 250, pad_dot, pad_text);
    ui_pill(font, 920 - pw - 10 - aw, 36, 300, audio_dot, detail);

    /* status card */
    ui_round_rect(40, 116, 880, 100, 18, UI_CARD);
    unsigned int orb;
    int pulse = 0;
    char mac[64], mac_ip[32];
    if (mirroring) {
        unsigned int frames, errors;
        int w, h;
        video_get_stats(&frames, &errors, &w, &h);
        orb = UI_OK;
        pulse = 1;
        snprintf(line, sizeof(line), TR("Recopie en cours", "Mirroring"));
        snprintf(detail, sizeof(detail), TR("%s  ·  %dx%d  ·  %u images%s", "%s  ·  %dx%d  ·  %u frames%s"), client_name[0] ? client_name : "Mac",
                 w, h, frames, errors ? TR("  ·  erreurs de décodage", "  ·  decoding errors") : "");
    } else if (connections > 0) {
        orb = UI_WARN;
        pulse = 1;
        snprintf(line, sizeof(line), TR("Mac connecté", "Mac connected"));
        snprintf(detail, sizeof(detail), TR("En attente de l'image...", "Waiting for the picture..."));
    } else if (mac_remote_get_detected(mac, sizeof(mac), mac_ip, sizeof(mac_ip))) {
        orb = UI_CYAN;
        snprintf(line, sizeof(line), TR("%s est prêt", "%s is ready"), mac);
        snprintf(detail, sizeof(detail), TR("Touche « Lancer la recopie », ou choisis « %s » dans la recopie d'écran du Mac", "Touch \"Start mirroring\", or pick \"%s\" in the Mac's Screen Mirroring"),
                 cfg.name);
    } else {
        orb = UI_DIM;
        snprintf(line, sizeof(line), TR("En attente du Mac", "Waiting for the Mac"));
        snprintf(detail, sizeof(detail), TR("Sur le Mac : Centre de contrôle > Recopie de l'écran > « %s »", "On the Mac: Control Center > Screen Mirroring > \"%s\""), cfg.name);
    }
    ui_orb(92, 166, orb, pulse);
    ui_text_fit(font, 132, 158, 548, 1.0f, UI_TEXT, line);
    ui_text_fit(font, 132, 190, 548, 0.68f, UI_MUTED, detail);
    if (mac_remote_busy()) ui_spinner(682, 166, UI_MUTED);

    /* which Mac screen the Vita shows */
    char screen_label[64];
    mac_remote_get_screen_label(screen_label, sizeof(screen_label));
    const button_t *sb = &screen_button;
    ui_round_rect(sb->x, sb->y, sb->w, sb->h, 14, UI_TILE);
    ui_round_rect(sb->x + 16, sb->y + 16, 30, 21, 4, UI_MUTED);
    ui_round_rect(sb->x + 19, sb->y + 19, 24, 15, 2, UI_TILE);
    ui_round_rect(sb->x + 27, sb->y + 38, 8, 4, 1, UI_MUTED);
    ui_text_fit(font, sb->x + 56, sb->y + 33, sb->w - 66, 0.74f, UI_TEXT, TR("Écran du Mac", "Mac screen"));
    ui_text_fit(font, sb->x + 16, sb->y + 60, sb->w - 28, 0.58f, UI_MUTED, screen_label);

    /* tiles */
    draw_tile(font, &buttons[BTN_HOME], "Home / PS", TR("Bouton système", "System button"), 0,
              touch_buttons & VITA_NS_TOUCH_HOME, -1, 0.0f);
    draw_tile(font, &buttons[BTN_CAPTURE], "Capture", TR("Capture / clic du pavé", "Capture / touchpad click"), 0,
              touch_buttons & VITA_NS_TOUCH_CAPTURE, -1, 0.0f);
    draw_tile(font, &buttons[BTN_SWAP_L], "L / ZL", TR("Inverser L et ZL", "Swap L and ZL"), 0, 0,
              (cfg.options & VITA_NS_TOUCH_SWAP_LEFT) ? 1 : 0, 0.0f);
    draw_tile(font, &buttons[BTN_SWAP_R], "R / ZR", TR("Inverser R et ZR", "Swap R and ZR"), 0, 0,
              (cfg.options & VITA_NS_TOUCH_SWAP_RIGHT) ? 1 : 0, 0.0f);

    {
        pad_wifi_get_status(status, sizeof(status));
        const char *s = strstr(status, ": ");   /* without "Manette Wi-Fi : " / "Wi-Fi controller: " */
        s = s ? s + 2 : status;
        draw_tile(font, &buttons[BTN_ADAPTER], TR("Adaptateur Wi-Fi", "Wi-Fi adapter"), s, 0, 0, -1, 0.0f);
    }
    draw_tile(font, &buttons[BTN_APPS], TR("Applis du Mac", "Mac apps"), TR("Ouvrir · afficher · fermer", "Open · show · quit"), 0, 0, -1, 0.0f);
    draw_tile(font, &buttons[BTN_REMOTE], TR("Jouer à distance", "Remote play"), TR("Sunshine · expérimental", "Sunshine · experimental"), 0, 0, -1, 0.0f);
    if (mirroring) {
        draw_tile(font, &buttons[BTN_HIDE], TR("Masquer", "Hide"), TR("Toucher l'écran : menu", "Touch the screen: menu"), 0, 0, -1, 0.0f);
    } else {
        draw_tile(font, &buttons[BTN_HIDE], TR("Lancer la recopie", "Start mirroring"),
                  mac_remote_busy() ? TR("Demande en cours...", "Asking...") : TR("Sur cette Vita", "On this Vita"),
                  1, mac_remote_busy(), -1, 0.0f);
    }

    /* footer */
    ui_text(font, 40, 470, 0.6f, UI_DIM,
            TR("Pavé arrière : haut = ZL / ZR, bas = L3 / R3     ·     Écran : toucher pour afficher ce menu", "Rear pad: top = ZL / ZR, bottom = L3 / R3     ·     Screen: touch to show this menu"));
    ui_text(font, 40, 494, 0.6f, UI_DIM, TR("SELECT + START (2 s) : quitter", "SELECT + START (2 s): quit"));
    char last[160];
    log_last_line(last, sizeof(last));
    ui_text_fit(font, 40, 524, 880, 0.52f, ui_alpha(UI_DIM, 170), last);

    draw_exit_bar(font, exit_hold);
}

enum { APP_MODE_OPEN = 0, APP_MODE_SHOW, APP_MODE_QUIT, APP_MODE_COUNT };

static void draw_apps_page(vita2d_pgf *font, const mac_app_t *apps, int count, int list_open,
                           int app_mode, unsigned int exit_hold)
{
    char mac[64], line[192];
    ui_background(mirroring);

    /* header */
    mac_remote_get_mac_name(mac, sizeof(mac));
    ui_text_bold(font, 40, 66, 1.3f, UI_TEXT, list_open ? TR("Applications ouvertes", "Open applications") : TR("Applications favorites", "Favorite applications"));
    snprintf(line, sizeof(line), TR("sur %s", "on %s"), mac[0] ? mac : TR("le Mac", "the Mac"));
    ui_text_fit(font, 40, 94, 520, 0.7f, UI_MUTED, line);

    /* Favoris | Ouvertes */
    const button_t *seg = &app_buttons[APB_LIST];
    int half = seg->w / 2;
    ui_round_rect(seg->x, seg->y, seg->w, seg->h, seg->h / 2, UI_TILE);
    ui_round_rect(seg->x + 4 + (list_open ? half : 0), seg->y + 4, half - 8, seg->h - 8, (seg->h - 8) / 2, UI_ACCENT);
    ui_text_centered(font, seg->x, half, seg->y + 29, 0.74f, list_open ? UI_MUTED : UI_TEXT, TR("Favoris", "Favorites"));
    ui_text_centered(font, seg->x + half, half, seg->y + 29, 0.74f, list_open ? UI_TEXT : UI_MUTED, TR("Ouvertes", "Open"));

    /* status */
    int busy = mac_remote_busy();
    mac_remote_get_status(line, sizeof(line));
    if (busy) ui_spinner(48, 113, UI_WARN);
    ui_text_fit(font, busy ? 92 : 40, 118, 830, 0.64f, busy ? UI_WARN : UI_MUTED, line);

    /* applications */
    unsigned int card = app_mode == APP_MODE_QUIT ? RGBA8(88, 34, 48, 240)
                      : app_mode == APP_MODE_SHOW ? RGBA8(30, 60, 102, 240) : UI_TILE;
    for (int i = 0; i < count; i++) {
        int x = APP_X(i), y = APP_Y(i);
        ui_round_rect(x, y, APP_W, APP_H, 14, card);
        /* icon from the Mac, or a tile with the first letter while it loads */
        int ix = x + 8, iy = y + (APP_H - APP_ICON) / 2;
        vita2d_texture *icon = mac_remote_get_icon(apps[i].name);
        if (icon) {
            float sx = (float) APP_ICON / vita2d_texture_get_width(icon);
            float sy = (float) APP_ICON / vita2d_texture_get_height(icon);
            vita2d_draw_texture_scale(icon, ix, iy, sx, sy);
        } else {
            char initial[8] = "?";
            const unsigned char *n = (const unsigned char *) apps[i].name;
            int len = n[0] < 0x80 ? 1 : (n[0] >> 5) == 6 ? 2 : (n[0] >> 4) == 14 ? 3 : 4;
            if (n[0]) {
                memcpy(initial, n, len);
                initial[len] = 0;
                if (len == 1 && initial[0] >= 'a' && initial[0] <= 'z') initial[0] -= 32;
            }
            ui_round_rect(ix, iy, APP_ICON, APP_ICON, 10, UI_TRACK);
            ui_text_centered(font, ix, APP_ICON, iy + 28, 0.9f, UI_MUTED, initial);
        }
        /* open on the Mac: green dot on the corner of the icon */
        if (apps[i].running) {
            vita2d_draw_fill_circle(ix + APP_ICON - 2, iy + APP_ICON - 2, 7, RGBA8(15, 23, 42, 255));
            vita2d_draw_fill_circle(ix + APP_ICON - 2, iy + APP_ICON - 2, 5, UI_OK);
        }
        ui_text_fit(font, ix + APP_ICON + 10, y + APP_H / 2 + 8, APP_W - APP_ICON - 26, 0.76f, UI_TEXT,
                    apps[i].name);
    }
    if (!count && !busy) {
        ui_round_rect(40, 134, 880, 254, 18, ui_alpha(UI_CARD, 140));
        ui_text_centered(font, 40, 880, 250, 0.85f, UI_MUTED,
                         list_open ? TR("Aucune application ouverte", "No open application") : TR("Aucune application favorite", "No favorite application"));
        ui_text_centered(font, 40, 880, 282, 0.64f, UI_DIM,
                         list_open ? TR("Touche « Actualiser » après en avoir ouvert une sur le Mac", "Touch \"Refresh\" after opening one on the Mac")
                                   : TR("Choisis-les sur le Mac avec l'assistant Installer AirVita", "Pick them on the Mac with the AirVita Installer"));
    }

    /* hint: the applications go to the Vita, or to the AirPlay screen the mirroring was moved to */
    char target[64], hint_buf[192], mode_buf[96];
    int other = mac_remote_get_show_target(target, sizeof(target));
    if (other) {
        if (app_mode == APP_MODE_QUIT)
            snprintf(hint_buf, sizeof(hint_buf), "%s", TR("Toucher une application pour la fermer", "Touch an application to quit it"));
        else if (app_mode == APP_MODE_SHOW)
            snprintf(hint_buf, sizeof(hint_buf), TR("Toucher une application ouverte pour l'afficher en plein écran sur « %s »",
                                                    "Touch an open application to show it full screen on \"%s\""), target);
        else if (cfg.app_fullscreen)
            snprintf(hint_buf, sizeof(hint_buf), TR("Point vert = déjà ouverte  ·  toucher pour l'ouvrir en plein écran sur « %s »",
                                                    "Green dot = already open  ·  touch to open it full screen on \"%s\""), target);
        else
            snprintf(hint_buf, sizeof(hint_buf), "%s", TR("Point vert = déjà ouverte  ·  toucher pour l'ouvrir", "Green dot = already open  ·  touch to open it"));
    } else {
        snprintf(hint_buf, sizeof(hint_buf), "%s",
                 list_open && app_mode == APP_MODE_SHOW ? TR("Toucher une application pour l'afficher en plein écran sur la Vita", "Touch an application to show it full screen on the Vita")
                 : app_mode == APP_MODE_SHOW ? TR("Toucher une application ouverte pour l'afficher en plein écran sur la Vita", "Touch an open application to show it full screen on the Vita")
                 : app_mode == APP_MODE_QUIT ? TR("Toucher une application pour la fermer", "Touch an application to quit it")
                 : cfg.app_fullscreen ? TR("Point vert = déjà ouverte  ·  toucher pour l'ouvrir en plein écran sur la Vita", "Green dot = already open  ·  touch to open it full screen on the Vita")
                                      : TR("Point vert = déjà ouverte  ·  toucher pour l'ouvrir", "Green dot = already open  ·  touch to open it"));
    }
    const char *hint = hint_buf;
    ui_text_fit(font, 40, 410, 880, 0.6f, UI_DIM, hint);

    /* bottom buttons */
    draw_button(font, &app_buttons[APB_REFRESH], TR("Actualiser", "Refresh"), UI_TILE);
    const char *mode = app_mode == APP_MODE_QUIT ? TR("Mode : fermer", "Mode: quit")
                     : app_mode == APP_MODE_SHOW ? TR("Mode : sur la Vita", "Mode: on the Vita") : TR("Mode : ouvrir", "Mode: open");
    if (other && app_mode == APP_MODE_SHOW) {
        char shortname[20];   /* the button is narrow: keep whole UTF-8 characters */
        snprintf(shortname, sizeof(shortname), "%.14s", target);
        size_t k = strlen(shortname);
        while (k > 0 && ((unsigned char) shortname[k - 1] & 0xC0) == 0x80) k--;
        if (k > 0 && (unsigned char) shortname[k - 1] >= 0xC0) k--;
        if (strlen(target) > 14) shortname[k] = 0;
        snprintf(mode_buf, sizeof(mode_buf), TR("Mode : sur %s", "Mode: on %s"), shortname);
        mode = mode_buf;
    }
    unsigned int mode_bg = app_mode == APP_MODE_QUIT ? RGBA8(185, 56, 72, 255)
                         : app_mode == APP_MODE_SHOW ? RGBA8(37, 99, 180, 255) : UI_ACCENT;
    draw_button(font, &app_buttons[APB_MODE], mode, mode_bg);
    draw_button(font, &app_buttons[APB_BACK], TR("Retour", "Back"), UI_TILE);

    draw_exit_bar(font, exit_hold);
}

/* small screen drawing; two of them for the separate display */
static void draw_screen_glyph(int x, int y, unsigned int color, unsigned int bg, int twin)
{
    for (int k = 0; k < (twin ? 2 : 1); k++) {
        int gx = x + (twin ? k * 20 - 8 : 0), gy = y + (twin ? k * 6 - 3 : 0);
        ui_round_rect(gx, gy, 34, 24, 4, color);
        ui_round_rect(gx + 3, gy + 3, 28, 18, 2, bg);
    }
    ui_round_rect(x + 13, y + 26 + (twin ? 3 : 0), 8, 4, 1, color);
}

static int screen_selected(const char *choice, const mac_screen_t *s)
{
    if (!strcmp(choice, "main")) return s->main;
    return (unsigned int) strtoul(choice, NULL, 10) == s->id && s->id;
}

static void draw_screens_page(vita2d_pgf *font, unsigned int exit_hold)
{
    char mac[64], line[192], choice[16];
    mac_screen_t list[MAC_REMOTE_MAX_SCREENS];
    unsigned int shown = 0;
    int vita_on = 0;
    int n = mac_remote_get_screens(list, MAC_REMOTE_MAX_SCREENS, choice, sizeof(choice), &shown, &vita_on);
    ui_background(mirroring);

    mac_remote_get_mac_name(mac, sizeof(mac));
    ui_text_bold(font, 40, 66, 1.3f, UI_TEXT, TR("Écran recopié sur la Vita", "Screen mirrored on the Vita"));
    snprintf(line, sizeof(line), TR("Choisis l'écran de %s que la Vita affiche", "Pick the screen of %s that the Vita shows"), mac[0] ? mac : TR("ton Mac", "your Mac"));
    ui_text_fit(font, 40, 94, 880, 0.7f, UI_MUTED, line);

    int busy = mac_remote_busy();
    mac_remote_get_status(line, sizeof(line));
    if (busy) ui_spinner(48, 113, UI_WARN);
    ui_text_fit(font, busy ? 92 : 40, 118, 830, 0.64f, busy ? UI_WARN : UI_MUTED, line);

    if (n < 0) {
        ui_round_rect(40, 134, 880, 254, 18, ui_alpha(UI_CARD, 140));
        ui_text_centered(font, 40, 880, 262, 0.8f, UI_MUTED, busy ? TR("Demande de la liste au Mac...", "Asking the Mac for the list...") : TR("Touche « Actualiser »", "Touch \"Refresh\""));
    } else {
        for (int i = 0; i < SCR_FIXED + n && i < SCR_ENTRIES; i++) {
            int x = SCR_X(i), y = SCR_Y(i);
            int sel, live;
            const char *title;
            char sub[128];
            if (i == 0) {
                sel = !strcmp(choice, "ext");
                live = vita_on && shown == 0;
                title = TR("Écran séparé", "Separate display");
                snprintf(sub, sizeof(sub), "%s", live ? TR("Affiché sur la Vita  ·  bureau étendu", "Shown on the Vita  ·  extended desktop")
                                                      : TR("La Vita devient un écran à part (étendre)", "The Vita becomes a screen of its own (extend)"));
            } else if (i == 1) {
                sel = !strcmp(choice, "sharp");
                live = sel && vita_on;
                title = TR("Netteté maximale", "Maximum sharpness");
                snprintf(sub, sizeof(sub), "%s", TR("Le Mac passe à la taille de la Vita (écran du Mac grossier)",
                                                    "The Mac uses the Vita's size (coarse on the Mac)"));
            } else {
                const mac_screen_t *sc = &list[i - SCR_FIXED];
                sel = screen_selected(choice, sc) && strcmp(choice, "sharp");
                live = vita_on && shown == sc->id;
                title = sc->name;
                snprintf(sub, sizeof(sub), "%s%d x %d%s", live ? TR("Affiché sur la Vita  ·  ", "Shown on the Vita  ·  ") : "", sc->w, sc->h,
                         sc->main ? TR("  ·  principal", "  ·  main") : "");
            }
            ui_round_rect(x, y, SCR_W, SCR_H, 14, sel ? UI_ACCENT : UI_TILE);
            draw_screen_glyph(x + 22, y + 15, sel ? UI_TEXT : UI_MUTED, sel ? UI_ACCENT : UI_TILE, i == 0);
            ui_text_fit(font, x + 80, y + 27, SCR_W - 110, 0.78f, UI_TEXT, title);
            ui_text_fit(font, x + 80, y + 51, SCR_W - 110, 0.58f, sel ? RGBA8(224, 231, 255, 255) : UI_MUTED, sub);
            if (live) {
                vita2d_draw_fill_circle(x + SCR_W - 20, y + SCR_H / 2, 6, UI_OK);
            }
        }
    }

    draw_button(font, &screen_buttons[SCB_REFRESH], TR("Actualiser", "Refresh"), UI_TILE);
    draw_button(font, &screen_buttons[SCB_AUTO], TR("Réglage du Mac", "Mac setting"), !strcmp(choice, "auto") ? UI_ACCENT : UI_TILE);
    draw_button(font, &screen_buttons[SCB_AIRPLAY], TR("Autre AirPlay", "Other AirPlay"), UI_TILE);
    draw_button(font, &screen_buttons[SCB_BACK], TR("Retour", "Back"), UI_TILE);

    draw_exit_bar(font, exit_hold);
}

static int is_this_vita(const char *airplay_name)
{
    return !strcasecmp(airplay_name, cfg.name);
}

static void draw_airplay_page(vita2d_pgf *font, unsigned int exit_hold)
{
    char mac[64], line[192];
    mac_airplay_t list[MAC_REMOTE_MAX_AIRPLAY];
    int n = mac_remote_get_airplays(list, MAC_REMOTE_MAX_AIRPLAY);
    ui_background(mirroring);

    mac_remote_get_mac_name(mac, sizeof(mac));
    ui_text_bold(font, 40, 66, 1.3f, UI_TEXT, TR("Recopier sur un autre écran", "Mirror to another screen"));
    snprintf(line, sizeof(line), TR("Écrans AirPlay vus par %s : Apple TV, téléviseur, autre Vita...",
                                    "AirPlay screens seen by %s: Apple TV, TV, another Vita..."),
             mac[0] ? mac : TR("ton Mac", "your Mac"));
    ui_text_fit(font, 40, 94, 880, 0.7f, UI_MUTED, line);

    int busy = mac_remote_busy();
    mac_remote_get_status(line, sizeof(line));
    if (busy) ui_spinner(48, 113, UI_WARN);
    ui_text_fit(font, busy ? 92 : 40, 118, 830, 0.64f, busy ? UI_WARN : UI_MUTED, line);

    if (n <= 0) {
        ui_round_rect(40, 134, 880, 254, 18, ui_alpha(UI_CARD, 140));
        ui_text_centered(font, 40, 880, 252, 0.8f, UI_MUTED,
                         busy ? TR("Le Mac cherche les écrans AirPlay...", "The Mac is looking for AirPlay screens...")
                              : n == 0 ? TR("Aucun écran AirPlay trouvé", "No AirPlay screen found")
                                       : TR("Touche « Actualiser »", "Touch \"Refresh\""));
        if (!busy && n == 0)
            ui_text_centered(font, 40, 880, 284, 0.64f, UI_DIM,
                             TR("Allume l'écran et mets-le sur le même réseau que le Mac",
                                "Turn the screen on and put it on the same network as the Mac"));
    } else {
        for (int i = 0; i < n && i < SCR_ENTRIES; i++) {
            int x = SCR_X(i), y = SCR_Y(i);
            int self = is_this_vita(list[i].name), on = list[i].on;
            const char *sub = self ? (on ? TR("Cette Vita  ·  recopie en cours", "This Vita  ·  mirroring")
                                         : TR("Cette Vita  ·  toucher pour revenir ici", "This Vita  ·  touch to come back here"))
                                   : (on ? TR("Recopie en cours", "Mirroring")
                                         : TR("Toucher pour y passer la recopie", "Touch to move the mirroring there"));
            ui_round_rect(x, y, SCR_W, SCR_H, 14, on ? UI_ACCENT : UI_TILE);
            draw_screen_glyph(x + 22, y + 15, on ? UI_TEXT : UI_MUTED, on ? UI_ACCENT : UI_TILE, 0);
            ui_text_fit(font, x + 80, y + 27, SCR_W - 110, 0.78f, UI_TEXT, list[i].name);
            ui_text_fit(font, x + 80, y + 51, SCR_W - 110, 0.58f, on ? RGBA8(224, 231, 255, 255) : UI_MUTED, sub);
            if (on) vita2d_draw_fill_circle(x + SCR_W - 20, y + SCR_H / 2, 6, UI_OK);
        }
    }

    draw_button(font, &airplay_buttons[AIRB_REFRESH], TR("Actualiser", "Refresh"), UI_TILE);
    draw_button(font, &airplay_buttons[AIRB_BACK], TR("Retour", "Back"), UI_TILE);
    draw_exit_bar(font, exit_hold);
}

/* ------------------------------------------------------------------ */
/* "Jouer à distance" (remote play): built-in Moonlight client (Sunshine on the Mac) */
/* ------------------------------------------------------------------ */

enum { MLB_MAIN = 0, MLB_SECOND, MLB_BACK, MLB_WHERE, MLB_COUNT };
static const button_t ml_buttons[MLB_COUNT] = {
    { 40, 424, 280, 64, "PRINCIPAL" },
    { 340, 424, 280, 64, "SECOND" },
    { 640, 424, 280, 64, "RETOUR" },
    { 600, 34, 320, 44, "MAISON / INTERNET" },
};

/* address of Sunshine: the Mac found by the agent at home, or the box */
static int ml_home_address(char *out, int out_len)
{
    if (mac_remote_get_detected(NULL, 0, out, out_len) && out[0]) return 1;
    if (cfg.mac_ip[0]) {
        snprintf(out, out_len, "%s", cfg.mac_ip);
        return 1;
    }
    out[0] = 0;
    return 0;
}

static void ml_connect(int internet)
{
    char addr[128];
    if (internet) snprintf(addr, sizeof(addr), "%s", cfg.internet_host);
    else ml_home_address(addr, sizeof(addr));
    if (addr[0]) ml_request_connect(addr, internet);
}

static const char *ml_second_label(ml_state_t st, int current_game)
{
    if (st == ML_READY && current_game) return TR("Fermer le jeu", "Quit the game");
    if (moonlight_ok) return TR("Appli Moonlight", "Moonlight app");
    return NULL;
}

static void draw_moonlight_page(vita2d_pgf *font, int internet, unsigned int exit_hold)
{
    char line[200], addr[128], pin[8];
    ml_app_t list[ML_MAX_APPS];
    int current = 0;
    ml_state_t st = ml_state();
    int count = st == ML_READY ? ml_get_apps(list, ML_MAX_APPS, &current) : 0;

    ui_background(0);
    const char *ml_title = TR("Jouer avec Sunshine", "Play with Sunshine");
    ui_text_bold(font, 40, 66, 1.3f, UI_TEXT, ml_title);
    /* remote play is still experimental */
    ui_pill(font, 40 + ui_text_width(font, 1.3f, ml_title) + 18, 40, 200, UI_WARN, TR("Expérimental", "Experimental"));
    if (internet) snprintf(addr, sizeof(addr), "%s", cfg.internet_host);
    else if (!ml_home_address(addr, sizeof(addr))) snprintf(addr, sizeof(addr), TR("Mac pas encore trouvé", "Mac not found yet"));
    snprintf(line, sizeof(line), "%s  ·  %s", internet ? TR("Par Internet", "Over the Internet") : TR("Mac de la maison", "Mac at home"), addr[0] ? addr : TR("adresse de la box à régler dans l'assistant", "set the router address in the installer"));
    ui_text_fit(font, 40, 94, 540, 0.7f, UI_MUTED, line);

    /* Maison | Internet */
    const button_t *seg = &ml_buttons[MLB_WHERE];
    int half = seg->w / 2;
    ui_round_rect(seg->x, seg->y, seg->w, seg->h, seg->h / 2, UI_TILE);
    ui_round_rect(seg->x + 4 + (internet ? half : 0), seg->y + 4, half - 8, seg->h - 8, (seg->h - 8) / 2, UI_ACCENT);
    ui_text_centered(font, seg->x, half, seg->y + 29, 0.74f, internet ? UI_MUTED : UI_TEXT, TR("Maison", "Home"));
    ui_text_centered(font, seg->x + half, half, seg->y + 29, 0.74f, internet ? UI_TEXT : UI_MUTED, "Internet");

    /* status */
    int busy = st == ML_BUSY || st == ML_PAIRING || st == ML_STARTING;
    ml_get_status(line, sizeof(line));
    if (busy) ui_spinner(48, 113, UI_WARN);
    ui_text_fit(font, busy ? 92 : 40, 118, 830, 0.64f,
                st == ML_ERROR ? UI_BAD : busy ? UI_WARN : UI_MUTED, line);

    if (st == ML_READY) {
        for (int i = 0; i < count; i++) {
            int x = APP_X(i), y = APP_Y(i);
            int running_game = current && list[i].id == current;
            ui_round_rect(x, y, APP_W, APP_H, 14, running_game ? RGBA8(22, 78, 64, 240) : UI_TILE);
            int ix = x + 8, iy = y + (APP_H - APP_ICON) / 2;
            char initial[8] = "?";
            const unsigned char *n = (const unsigned char *) list[i].name;
            int len = n[0] < 0x80 ? 1 : (n[0] >> 5) == 6 ? 2 : (n[0] >> 4) == 14 ? 3 : 4;
            if (n[0]) {
                memcpy(initial, n, len);
                initial[len] = 0;
                if (len == 1 && initial[0] >= 'a' && initial[0] <= 'z') initial[0] -= 32;
            }
            ui_round_rect(ix, iy, APP_ICON, APP_ICON, 10, ui_alpha(UI_ACCENT, 200));
            ui_text_centered(font, ix, APP_ICON, iy + 28, 0.9f, UI_TEXT, initial);
            if (running_game) {
                vita2d_draw_fill_circle(ix + APP_ICON - 2, iy + APP_ICON - 2, 7, RGBA8(15, 23, 42, 255));
                vita2d_draw_fill_circle(ix + APP_ICON - 2, iy + APP_ICON - 2, 5, UI_OK);
            }
            ui_text_fit(font, ix + APP_ICON + 10, y + APP_H / 2 + 8, APP_W - APP_ICON - 26, 0.76f, UI_TEXT,
                        list[i].name);
        }
        ui_text(font, 40, 410, 0.6f, UI_DIM, current ? TR("Point vert = partie en cours (reprise)  ·  toucher un jeu pour jouer", "Green dot = game in progress (resume)  ·  touch a game to play")
                                                     : TR("Toucher un jeu pour jouer  ·  SELECT + START (2 s) pendant le jeu : revenir ici", "Touch a game to play  ·  SELECT + START (2 s) while playing: come back here"));
    } else if (st == ML_PAIRING) {
        ml_get_pin(pin, sizeof(pin));
        ui_round_rect(40, 140, 880, 250, 18, UI_CARD);
        ui_text_centered(font, 40, 880, 190, 0.8f, UI_MUTED, TR("Code d'appairage", "Pairing code"));
        ui_text_centered(font, 40, 880, 290, 3.2f, UI_TEXT, pin[0] ? pin : "....");
        ui_text_centered(font, 40, 880, 350, 0.66f, UI_MUTED,
                         internet ? TR("Sur le Mac : Sunshine > PIN, tape ce code et le nom de la Vita", "On the Mac: Sunshine > PIN, type this code and the Vita's name")
                                  : TR("Le Mac le tape tout seul dans Sunshine (sinon : Sunshine > PIN)", "The Mac types it into Sunshine by itself (otherwise: Sunshine > PIN)"));
    } else {
        const char *title, *text;
        switch (st) {
        case ML_NEED_PAIR:
            title = TR("Appairage nécessaire", "Pairing needed");
            text = TR("Une seule fois : touche « Appairer ». À la maison, l'agent AirVita tape le code dans Sunshine pour toi.", "Only once: touch \"Pair\". At home, the AirVita agent types the code into Sunshine for you.");
            break;
        case ML_ERROR:
            title = TR("Ça n'a pas marché", "That did not work");
            text = internet ? TR("Vérifie que Sunshine tourne sur le Mac et que la box redirige ses ports (assistant, étape « À distance »).", "Check that Sunshine runs on the Mac and that the router forwards its ports (installer, \"Remote\" step).")
                            : TR("Vérifie que Sunshine est installé et ouvert sur le Mac (assistant, étape « À distance »).", "Check that Sunshine is installed and open on the Mac (installer, \"Remote\" step).");
            break;
        case ML_BUSY:
        case ML_STARTING:
            title = TR("Un instant...", "One moment...");
            text = TR("La Vita parle à Sunshine.", "The Vita is talking to Sunshine.");
            break;
        default:
            title = TR("Jouer aux jeux du Mac", "Play the Mac's games");
            text = TR("Sunshine envoie l'image et le son ; les touches passent par l'adaptateur Wi-Fi et l'écran sert de souris.", "Sunshine sends the picture and the sound; the buttons go through the Wi-Fi adapter and the screen is a mouse.");
            break;
        }
        ui_round_rect(40, 140, 880, 250, 18, ui_alpha(UI_CARD, 200));
        ui_text_centered(font, 40, 880, 220, 1.0f, UI_TEXT, title);
        ui_text_wrap(font, 90, 262, 780, 28, 0.7f, UI_MUTED, text, 1, 3);
    }

    /* bottom buttons */
    const char *main_label = st == ML_NEED_PAIR ? TR("Appairer", "Pair") : st == ML_IDLE ? TR("Connecter", "Connect") : TR("Actualiser", "Refresh");
    draw_button(font, &ml_buttons[MLB_MAIN], main_label, st == ML_NEED_PAIR ? UI_ACCENT : UI_TILE);
    const char *second = ml_second_label(st, current);
    if (second) draw_button(font, &ml_buttons[MLB_SECOND], second,
                            st == ML_READY && current ? RGBA8(185, 56, 72, 255) : UI_TILE);
    draw_button(font, &ml_buttons[MLB_BACK], TR("Retour", "Back"), UI_TILE);
    draw_exit_bar(font, exit_hold);
}

/* while playing: a short reminder, and the hold-to-leave bar */
static void draw_stream_hud(vita2d_pgf *font, unsigned int frames_since_start, unsigned int exit_hold)
{
    if (frames_since_start < 300) {
        ui_round_rect(210, 486, 540, 40, 20, ui_alpha(UI_CARD, 210));
        ui_text_centered(font, 210, 540, 512, 0.62f, UI_TEXT,
                         TR("Écran = souris (toucher = clic)  ·  SELECT + START (2 s) : quitter", "Screen = mouse (touch = click)  ·  SELECT + START (2 s): quit"));
    }
    if (exit_hold) {
        float p = exit_hold >= HOLD_FRAMES ? 1.0f : (float) exit_hold / HOLD_FRAMES;
        ui_round_rect(330, 430, 300, 44, 22, UI_CARD);
        ui_text_centered(font, 330, 300, 450, 0.66f, UI_TEXT, TR("Retour à AirVita...", "Back to AirVita..."));
        ui_progress(354, 460, 252, 6, p, UI_TRACK, UI_WARN);
    }
}

/* first pairing with the Mac: the code in big, over whatever page is shown */
static void draw_pairing(vita2d_pgf *font, int code)
{
    char digits[16];
    snprintf(digits, sizeof(digits), "%03d %03d", code / 1000, code % 1000);
    vita2d_draw_rectangle(0, 0, UI_W, UI_H, RGBA8(2, 6, 23, 190));
    ui_round_rect(170, 96, 620, 352, 24, UI_CARD);
    ui_round_rect(170, 96, 620, 6, 3, UI_ACCENT);
    ui_text_centered(font, 170, 620, 150, 0.95f, UI_TEXT, TR("Appairage avec le Mac", "Pairing with the Mac"));
    ui_text_centered(font, 170, 620, 184, 0.62f, UI_MUTED, TR("Code d'appairage", "Pairing code"));
    float scale = 3.2f;
    int w = ui_text_width(font, scale, digits);
    ui_round_rect(230, 206, 500, 108, 18, UI_TILE);
    ui_text_bold(font, 480 - w / 2, 292, scale, UI_CYAN, digits);
    ui_text_wrap(font, 200, 352, 560, 26, 0.66f, UI_TEXT,
                 TR("Clique sur « Autoriser » sur le Mac seulement s'il affiche exactement ce code.",
                    "Click \"Allow\" on the Mac only if it shows exactly this code."), 1, 2);
    unsigned int pulse = 120 + (ui_tick() * 4) % 120;
    ui_text_centered(font, 170, 620, 424, 0.58f, ui_alpha(UI_MUTED, pulse),
                     TR("En attente de la réponse du Mac...", "Waiting for the Mac's answer..."));
}

static void draw_message(vita2d_pgf *font, const char *title, const char *msg, int busy)
{
    vita2d_start_drawing();
    vita2d_clear_screen();
    ui_begin_frame();
    ui_background(0);
    ui_round_rect(170, 156, 620, 232, 24, UI_CARD);
    int tw = ui_text_width(font, 1.4f, title);
    ui_text_bold(font, 480 - tw / 2, 222, 1.4f, UI_TEXT, title);
    ui_text_wrap(font, 200, 268, 560, 28, 0.76f, UI_MUTED, msg, 1, 3);
    if (busy) ui_spinner(466, 356, UI_ACCENT);
    vita2d_end_drawing();
    vita2d_swap_buffers();
}

/* AirVita is built UNSAFE (clock frequencies, launching other applications):
   with "Enable unsafe homebrew" off in HENkaku Settings it runs in safe mode
   and can crash (C2-12828-1). Same test as VitaShell. */
static int unsafe_homebrew_disabled(void)
{
    return sceIoDevctl("ux0:", 0x3001, NULL, 0, NULL, 0) == (int) 0x80010030;
}

/* a message that stays until a button is pressed (or 60 s) */
static void wait_message(vita2d_pgf *font, const char *title, const char *msg)
{
    const char *hint = TR("Appuie sur une touche pour quitter", "Press any button to quit");
    SceCtrlData pad, prev;
    memset(&prev, 0, sizeof(prev));
    sceCtrlPeekBufferPositive(0, &prev, 1);
    for (int i = 0; i < 60 * 60; i++) {           /* vblank wait: 60 frames/s */
        vita2d_start_drawing();
        vita2d_clear_screen();
        ui_begin_frame();
        ui_background(0);
        ui_round_rect(170, 156, 620, 232, 24, UI_CARD);
        int tw = ui_text_width(font, 1.4f, title);
        ui_text_bold(font, 480 - tw / 2, 222, 1.4f, UI_TEXT, title);
        ui_text_wrap(font, 200, 268, 560, 28, 0.76f, UI_MUTED, msg, 1, 2);
        ui_text_centered(font, 170, 620, 360, 0.72f, UI_ACCENT, hint);
        vita2d_end_drawing();
        vita2d_swap_buffers();
        memset(&pad, 0, sizeof(pad));
        sceCtrlPeekBufferPositive(0, &pad, 1);
        if (pad.buttons & ~prev.buttons) break;
        prev = pad;
    }
}

/* rear touchpad -> ZL / ZR / L3 / R3 */
static uint8_t rear_touch_buttons(const SceTouchData *rear)
{
    uint8_t b = 0;
    for (SceUInt32 i = 0; i < rear->reportNum && i < SCE_TOUCH_MAX_REPORT; i++) {
        int x = rear->report[i].x;
        int y = rear->report[i].y;
        int left = x < 960;
        int top = y < 500;
        if (top) b |= left ? VITA_NS_TOUCH_ZL : VITA_NS_TOUCH_ZR;
        else b |= left ? VITA_NS_TOUCH_L3 : VITA_NS_TOUCH_R3;
    }
    return b;
}

/* ------------------------------------------------------------------ */

int main(void)
{
    log_init();
    LOG("AirVita starting");
    config_load();
    moonlight_ok = moonlight_installed();
    if (!token_valid(cfg.agent_token)) {
        unsigned char rnd[16];
        airvita_random_bytes(rnd, sizeof(rnd));
        for (int i = 0; i < 16; i++) sprintf(cfg.agent_token + i * 2, "%02x", rnd[i]);
        config_save();
    }

    sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG_WIDE);
    sceTouchSetSamplingState(SCE_TOUCH_PORT_FRONT, SCE_TOUCH_SAMPLING_STATE_START);
    sceTouchSetSamplingState(SCE_TOUCH_PORT_BACK, SCE_TOUCH_SAMPLING_STATE_START);

    if (vita2d_init() < 0) {
        LOG("vita2d_init failed");
        return 1;
    }
    vita2d_set_clear_color(COLOR_BG);
    vita2d_set_vblank_wait(1);
    vita2d_pgf *font = vita2d_load_default_pgf();

    if (unsafe_homebrew_disabled()) {
        LOG("\"Enable unsafe homebrew\" is off in HENkaku Settings: stopping");
        wait_message(font, "AirVita",
                     TR("Active « Enable unsafe homebrew » dans Paramètres > HENkaku Settings, puis relance AirVita.",
                        "Turn on \"Enable unsafe homebrew\" in Settings > HENkaku Settings, then start AirVita again."));
        goto out;
    }

    scePowerSetArmClockFrequency(444);
    scePowerSetBusClockFrequency(222);
    scePowerSetGpuClockFrequency(222);
    scePowerSetGpuXbarClockFrequency(166);

    if (video_init() < 0) {
        draw_message(font, "AirVita", TR("Impossible d'initialiser le décodeur vidéo (voir ux0:data/AirVita/log.txt).", "Cannot start the video decoder (see ux0:data/AirVita/log.txt)."), 0);
        sceKernelDelayThread(5 * 1000 * 1000);
        goto out;
    }
    config_clamp_to_decoder();
    video_set_pull(cfg.pull);
    LOG("config: %dx%d, %d fps, decoder pulls %s", cfg.width, cfg.height, cfg.max_fps,
        cfg.pull ? "on" : "off");

    if (cfg.audio) audio_init(cfg.audio_buffer);
    else LOG("audio: disabled in config.txt");

    int ret = airvita_net_init();
    if (ret < 0) {
        LOG("network init failed: 0x%08X", ret);
        draw_message(font, "AirVita", TR("Impossible d'initialiser le réseau.", "Cannot start the network."), 0);
        sceKernelDelayThread(5 * 1000 * 1000);
        goto out;
    }

    /* wait for Wi-Fi */
    while (!airvita_net_connected()) {
        SceCtrlData pad;
        sceCtrlPeekBufferPositive(0, &pad, 1);
        if ((pad.buttons & (SCE_CTRL_SELECT | SCE_CTRL_START)) == (SCE_CTRL_SELECT | SCE_CTRL_START)) {
            goto out;
        }
        draw_message(font, "AirVita", TR("Connexion au Wi-Fi...  (SELECT + START pour quitter)", "Connecting to Wi-Fi...  (SELECT + START to quit)"), 1);
        sceKernelDelayThread(50 * 1000);
    }

    char ip[32];
    airvita_get_ip_string(ip, sizeof(ip));
    LOG("Wi-Fi connected, IP %s", ip);
    mac_remote_init(cfg.name, cfg.agent_token, cfg.mac_ip, cfg.agent_port);
    mac_remote_set_show_after_open(cfg.app_fullscreen);
    pad_wifi_init(cfg.agent_token, cfg.pad_ip);

    /* OpenSSL entropy from the Vita hardware RNG */
    unsigned char seed[64];
    airvita_random_bytes(seed, sizeof(seed));
    RAND_seed(seed, sizeof(seed));

    /* built-in Moonlight client ("Jouer à distance") */
    ml_settings_t mls = {
        .width = 960, .height = 544, .fps = cfg.stream_fps,
        .bitrate_home = cfg.stream_bitrate < 500 ? 500 : cfg.stream_bitrate > 20000 ? 20000 : cfg.stream_bitrate,
        .bitrate_internet = cfg.stream_bitrate_internet < 500 ? 500
                          : cfg.stream_bitrate_internet > 20000 ? 20000 : cfg.stream_bitrate_internet,
        .gamepad = cfg.stream_gamepad,
    };
    ml_init("ux0:data/AirVita/moonlight", cfg.name);
    ml_set_settings(&mls);

    if (start_airplay() < 0) {
        draw_message(font, "AirVita", TR("Le serveur AirPlay n'a pas démarré (voir ux0:data/AirVita/log.txt).", "The AirPlay server did not start (see ux0:data/AirVita/log.txt)."), 0);
        sceKernelDelayThread(5 * 1000 * 1000);
        goto out;
    }

    SceCtrlData pad;
    SceTouchData front, rear;
    int overlay = 1;
    int front_latched = 0;
    unsigned int exit_hold = 0;
    int gate_ok = 0;
    unsigned int frame_no = 0;
    int auto_mirror_done = !cfg.auto_mirror;
    int apps_page = 0, app_mode = APP_MODE_OPEN, list_open = 0;
    int screen_page = 0, airplay_page = 0;
    mac_app_t apps[MAC_REMOTE_MAX_APPS];
    int app_count = 0;
    int ml_page = 0, ml_internet = 0, was_streaming = 0;
    unsigned int stream_frames = 0;
    /* trackpad while streaming */
    int tp_down = 0, tp_x = 0, tp_y = 0, tp_moved = 0, tp_fingers = 0;
    float tp_rx = 0.0f, tp_ry = 0.0f;
    SceUInt64 tp_start = 0;

    for (;;) {
        sceKernelPowerTick(SCE_KERNEL_POWER_TICK_DEFAULT);

        if (reset_requested) {
            reset_requested = false;
            restart_httpd();
        }

        /* another Wi-Fi network (Settings opened from the Wi-Fi button, or the
         * Vita moved between the box and the adapter's own Wi-Fi): new address,
         * so announce the AirPlay screen again and look for the adapter again */
        if (frame_no % 60 == 30 && airvita_net_connected()) {
            char now_ip[32];
            if (airvita_get_ip_string(now_ip, sizeof(now_ip)) == 0 && now_ip[0] && strcmp(now_ip, "0.0.0.0") &&
                strcmp(now_ip, ip)) {
                char ssid[40];
                airvita_get_ssid(ssid, sizeof(ssid));
                LOG("network changed: \"%s\", IP %s (was %s)", ssid, now_ip, ip);
                snprintf(ip, sizeof(ip), "%s", now_ip);
                pad_wifi_rediscover();
                if (!mirroring && connections == 0) {
                    stop_airplay();
                    if (start_airplay() < 0) LOG("AirPlay server did not restart");
                }
            }
        }

        memset(&pad, 0, sizeof(pad));
        if (sceCtrlPeekBufferPositive(0, &pad, 1) < 1) {
            pad.buttons = 0;
            pad.lx = pad.ly = pad.rx = pad.ry = 128;
        }
        memset(&front, 0, sizeof(front));
        memset(&rear, 0, sizeof(rear));
        sceTouchPeek(SCE_TOUCH_PORT_FRONT, &front, 1);
        sceTouchPeek(SCE_TOUCH_PORT_BACK, &rear, 1);

        uint8_t touch_buttons = rear_touch_buttons(&rear);

        int streaming_now = ml_streaming();
        if (streaming_now && !was_streaming) {
            stream_frames = 0;
            tp_down = 0;
        }
        was_streaming = streaming_now;
        if (streaming_now) stream_frames++;

        /* front touchscreen */
        if (streaming_now) {
            /* trackpad: slide = mouse, short tap = left click, two-finger tap = right click */
            if (front.reportNum > 0) {
                int x = front.report[0].x, y = front.report[0].y;   /* 1920 x 1088 */
                if (!tp_down) {
                    tp_down = 1;
                    tp_x = x;
                    tp_y = y;
                    tp_moved = 0;
                    tp_fingers = front.reportNum;
                    tp_rx = tp_ry = 0.0f;
                    tp_start = sceKernelGetProcessTimeWide();
                } else {
                    if ((int) front.reportNum > tp_fingers) tp_fingers = front.reportNum;
                    float dx = (x - tp_x) * 0.75f + tp_rx, dy = (y - tp_y) * 0.75f + tp_ry;
                    int ix = (int) dx, iy = (int) dy;
                    tp_rx = dx - ix;
                    tp_ry = dy - iy;
                    tp_moved += abs(x - tp_x) + abs(y - tp_y);
                    tp_x = x;
                    tp_y = y;
                    if (tp_fingers == 1) ml_mouse_move(ix, iy);
                }
            } else if (tp_down) {
                tp_down = 0;
                if (tp_moved < 24 && sceKernelGetProcessTimeWide() - tp_start < 250000) {
                    int button = tp_fingers >= 2 ? 3 : 1;
                    ml_mouse_button(button, 1);
                    ml_mouse_button(button, 0);
                }
            }
            front_latched = front.reportNum > 0;
        } else if (front.reportNum == 0) {
            front_latched = 0;
        } else if (ml_page) {
            int x = front.report[0].x / 2;
            int y = front.report[0].y / 2;
            if (!front_latched) {
                ml_state_t st = ml_state();
                ml_app_t games[ML_MAX_APPS];
                int current = 0;
                int n = st == ML_READY ? ml_get_apps(games, ML_MAX_APPS, &current) : 0;
                for (int i = 0; i < n; i++) {
                    button_t b = { APP_X(i), APP_Y(i), APP_W, APP_H, NULL };
                    if (point_in(&b, x, y)) ml_request_start(games[i].id);
                }
                if (point_in(&ml_buttons[MLB_WHERE], x, y)) {
                    ml_internet = !ml_internet;
                    ml_connect(ml_internet);
                } else if (point_in(&ml_buttons[MLB_MAIN], x, y)) {
                    if (st == ML_NEED_PAIR) ml_request_pair();
                    else ml_connect(ml_internet);
                } else if (point_in(&ml_buttons[MLB_SECOND], x, y)) {
                    if (st == ML_READY && current) {
                        ml_request_stop(1);   /* closes the game on the Mac */
                    } else if (moonlight_ok) {
                        LOG("starting Moonlight (%s)", cfg.moonlight_id);
                        launch_moonlight = 1;
                        draw_message(font, TR("Jouer à distance", "Remote play"), TR("Ouverture de l'appli Moonlight...", "Opening the Moonlight app..."), 1);
                        break;
                    }
                } else if (point_in(&ml_buttons[MLB_BACK], x, y)) {
                    ml_page = 0;
                }
            }
            front_latched = 1;
        } else {
            int x = front.report[0].x / 2;
            int y = front.report[0].y / 2;
            if (airplay_page) {
                if (!front_latched && !mac_remote_busy()) {
                    mac_airplay_t list[MAC_REMOTE_MAX_AIRPLAY];
                    int n = mac_remote_get_airplays(list, MAC_REMOTE_MAX_AIRPLAY);
                    for (int i = 0; i < n && i < SCR_ENTRIES; i++) {
                        button_t b = { SCR_X(i), SCR_Y(i), SCR_W, SCR_H, NULL };
                        if (point_in(&b, x, y) && !list[i].on) mac_remote_request_airplay(list[i].name);
                    }
                    if (point_in(&airplay_buttons[AIRB_REFRESH], x, y)) mac_remote_request_airplays();
                }
                if (!front_latched && point_in(&airplay_buttons[AIRB_BACK], x, y)) {
                    airplay_page = 0;
                    mac_remote_request_screens();
                }
                front_latched = 1;
            } else if (screen_page) {
                if (!front_latched && !mac_remote_busy()) {
                    mac_screen_t list[MAC_REMOTE_MAX_SCREENS];
                    int n = mac_remote_get_screens(list, MAC_REMOTE_MAX_SCREENS, NULL, 0, NULL, NULL);
                    for (int i = 0; i < SCR_FIXED + n && i < SCR_ENTRIES; i++) {
                        button_t b = { SCR_X(i), SCR_Y(i), SCR_W, SCR_H, NULL };
                        if (!point_in(&b, x, y)) continue;
                        if (i == 0) {
                            mac_remote_request_screen("ext");
                        } else if (i == 1) {
                            mac_remote_request_screen("sharp");
                        } else {
                            char id[16];
                            snprintf(id, sizeof(id), "%u", list[i - SCR_FIXED].id);
                            mac_remote_request_screen(id);
                        }
                    }
                    if (point_in(&screen_buttons[SCB_REFRESH], x, y)) mac_remote_request_screens();
                    else if (point_in(&screen_buttons[SCB_AUTO], x, y)) mac_remote_request_screen("auto");
                    else if (point_in(&screen_buttons[SCB_AIRPLAY], x, y)) {
                        airplay_page = 1;
                        mac_remote_request_airplays();
                    }
                }
                if (!front_latched && point_in(&screen_buttons[SCB_BACK], x, y)) screen_page = 0;
                front_latched = 1;
            } else if (apps_page) {
                if (!front_latched) {
                    for (int i = 0; i < app_count; i++) {
                        button_t b = { APP_X(i), APP_Y(i), APP_W, APP_H, NULL };
                        if (!point_in(&b, x, y)) continue;
                        if (list_open) {
                            /* open applications: show on the Vita or quit, by pid */
                            if (app_mode == APP_MODE_QUIT) mac_remote_request_quit_pid(apps[i].pid, apps[i].name);
                            else mac_remote_request_show_pid(apps[i].pid, apps[i].name);
                        } else if (app_mode == APP_MODE_QUIT) {
                            mac_remote_request_quit(apps[i].name);
                        } else if (app_mode == APP_MODE_SHOW) {
                            mac_remote_request_show(apps[i].name);
                        } else {
                            mac_remote_request_open(apps[i].name);
                        }
                    }
                    if (point_in(&app_buttons[APB_REFRESH], x, y)) {
                        if (list_open) mac_remote_request_running();
                        else mac_remote_request_list();
                    } else if (point_in(&app_buttons[APB_LIST], x, y) && !mac_remote_busy()) {
                        list_open = !list_open;
                        app_mode = list_open ? APP_MODE_SHOW : APP_MODE_OPEN;
                        if (list_open) mac_remote_request_running();
                        else mac_remote_request_list();
                    } else if (point_in(&app_buttons[APB_MODE], x, y)) {
                        if (list_open) app_mode = app_mode == APP_MODE_SHOW ? APP_MODE_QUIT : APP_MODE_SHOW;
                        else app_mode = (app_mode + 1) % APP_MODE_COUNT;
                    } else if (point_in(&app_buttons[APB_BACK], x, y)) {
                        apps_page = 0;
                    }
                }
                front_latched = 1;
            } else if (!overlay) {
                if (!front_latched) overlay = 1;
                front_latched = 1;
            } else {
                if (point_in(&buttons[BTN_HOME], x, y)) touch_buttons |= VITA_NS_TOUCH_HOME;
                if (point_in(&buttons[BTN_CAPTURE], x, y)) touch_buttons |= VITA_NS_TOUCH_CAPTURE;
                if (point_in(&buttons[BTN_ADAPTER], x, y)) {
                    if (!front_latched) pad_wifi_rediscover();
                }
                if (!front_latched) {
                    if (point_in(&buttons[BTN_SWAP_L], x, y)) {
                        cfg.options ^= VITA_NS_TOUCH_SWAP_LEFT;
                        config_save();
                    } else if (point_in(&buttons[BTN_SWAP_R], x, y)) {
                        cfg.options ^= VITA_NS_TOUCH_SWAP_RIGHT;
                        config_save();
                    } else if (point_in(&buttons[BTN_HIDE], x, y)) {
                        if (mirroring) overlay = 0;
                        else mac_remote_request_mirror(1);   /* the Mac agent starts AirPlay */
                    } else if (point_in(&buttons[BTN_REMOTE], x, y)) {
                        moonlight_ok = moonlight_installed();
                        ml_page = 1;
                        /* at home when the agent knows the Mac, otherwise through the box */
                        char home[64];
                        ml_internet = !ml_home_address(home, sizeof(home)) && cfg.internet_host[0];
                        if (ml_state() == ML_IDLE || ml_state() == ML_ERROR) ml_connect(ml_internet);
                    } else if (point_in(&wifi_button, x, y)) {
                        open_wifi_settings();
                    } else if (point_in(&fps_button, x, y)) {
                        /* 60 <-> 30 (45 was tried: a 30 fps game then came out at 15) */
                        set_picture_rate(cfg.max_fps > 30 ? 30 : 60);
                    } else if (point_in(&lang_button, x, y)) {
                        i18n_en = !i18n_en;
                        LOG("language: %s", i18n_en ? "en" : "fr");
                        config_save();
                    } else if (point_in(&screen_button, x, y)) {
                        screen_page = 1;
                        mac_remote_request_screens();
                    } else if (point_in(&buttons[BTN_APPS], x, y)) {
                        apps_page = 1;
                        app_mode = list_open ? APP_MODE_SHOW : APP_MODE_OPEN;
                        if (list_open) mac_remote_request_running();
                        else mac_remote_request_list();
                    }
                }
                front_latched = 1;
            }
        }

        uint32_t sticks = (uint32_t) pad.lx | ((uint32_t) pad.ly << 8) |
                          ((uint32_t) pad.rx << 16) | ((uint32_t) pad.ry << 24);
        if (streaming_now) ml_controller(pad.buttons, pad.lx, pad.ly, pad.rx, pad.ry, touch_buttons);
        pad_wifi_submit(pad.buttons, sticks, touch_buttons | cfg.options, 1);
        gate_ok = pad_wifi_ready();

        if ((pad.buttons & (SCE_CTRL_SELECT | SCE_CTRL_START)) == (SCE_CTRL_SELECT | SCE_CTRL_START)) {
            if (exit_hold < HOLD_FRAMES) exit_hold++;
        } else {
            exit_hold = 0;
        }

        /* look for the Mac agent while nothing is mirrored (every 4 s) */
        frame_no++;
        if (!mirroring && connections == 0 && !apps_page && !screen_page && !airplay_page && !streaming_now && !mac_remote_busy() &&
            frame_no % 240 == 1)
            mac_remote_request_discover();
        if (!auto_mirror_done && !mirroring && connections == 0 && !mac_remote_busy() &&
            mac_remote_get_detected(NULL, 0, NULL, 0)) {
            auto_mirror_done = 1;
            LOG("auto_mirror: asking the Mac to start mirroring");
            mac_remote_request_mirror(1);
        }

        /* the overlay is always shown while nothing is being mirrored */
        int show_overlay = overlay || !mirroring;

        vita2d_start_drawing();
        vita2d_clear_screen();
        ui_begin_frame();
        if (mirroring || streaming_now) video_draw();
        if (streaming_now) {
            draw_stream_hud(font, stream_frames, exit_hold);
        } else if (ml_page) {
            draw_moonlight_page(font, ml_internet, exit_hold);
        } else if (airplay_page) {
            draw_airplay_page(font, exit_hold);
        } else if (screen_page) {
            draw_screens_page(font, exit_hold);
        } else if (apps_page) {
            app_count = mac_remote_get_apps(apps, MAC_REMOTE_MAX_APPS);
            draw_apps_page(font, apps, app_count, list_open, app_mode, exit_hold);
        } else if (show_overlay) {
            draw_overlay(font, ip, gate_ok, touch_buttons, exit_hold);
        }
        int pairing = mac_remote_get_pairing_code();
        if (pairing >= 0 && !streaming_now) draw_pairing(font, pairing);
        vita2d_end_drawing();
        vita2d_wait_rendering_done();
        vita2d_swap_buffers();

        if (exit_hold >= HOLD_FRAMES) {
            if (!streaming_now) break;
            /* while playing, SELECT + START leaves the game (it keeps running on the Mac) */
            ml_request_stop(0);
            ml_page = 1;
            exit_hold = 0;
            for (int i = 0; i < 120 && ml_streaming(); i++) sceKernelDelayThread(25 * 1000);
            /* wait for the buttons to be released, so AirVita does not quit too */
            do {
                sceCtrlPeekBufferPositive(0, &pad, 1);
                sceKernelDelayThread(16 * 1000);
            } while (pad.buttons & (SCE_CTRL_SELECT | SCE_CTRL_START));
        }
    }

out:
    LOG("AirVita exiting");
    ml_fini();
    vita2d_wait_rendering_done();
    mac_remote_free_icons();
    mac_remote_fini();
    pad_wifi_fini();
    stop_airplay();
    audio_fini();
    airvita_net_term();
    video_fini();
    if (font) vita2d_free_pgf(font);
    vita2d_fini();
    if (launch_moonlight) {
        /* the system starts it once AirVita has quit */
        char uri[64];
        snprintf(uri, sizeof(uri), "psgm:play?titleid=%s", cfg.moonlight_id);
        int r = sceAppMgrLaunchAppByUri(0xFFFFF, uri);
        LOG("launch %s: 0x%08X", uri, r);
    }
    log_close();
    sceKernelExitProcess(0);
    return 0;
}
