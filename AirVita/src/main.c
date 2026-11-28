/*
 * AirVita - AirPlay screen-mirroring receiver + Bluetooth controller for PS Vita
 *
 *  - The Mac sees the Vita as an AirPlay display (UxPlay library port).
 *  - The Vita buttons are sent to the Mac as a Bluetooth "Pro Controller"
 *    through the vita-ns-controller kernel plugin.
 *
 * Copyright (c) 2026 AirVita contributors. GPL-3.0-or-later.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <ctype.h>

#include <psp2/ctrl.h>
#include <psp2/touch.h>
#include <psp2/power.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/io/fcntl.h>
#include <vita2d.h>

#include <openssl/rand.h>

#include "raop.h"
#include "dnssd.h"
#include "logger.h"

#include "vita_ns_pad.h"
#include "touch_map.h"

#include "log.h"
#include "video_vita.h"
#include "audio_vita.h"
#include "mac_remote.h"
#include "pad_wifi.h"
#include "vita_net.h"
#include "vita_compat.h"

#define CONFIG_PATH   AIRVITA_DATA_DIR "/config.txt"
#define KEYFILE_PATH  AIRVITA_DATA_DIR "/airplay.pem"

#define COLOR_BG      RGBA8(0, 0, 0, 255)
#define COLOR_PANEL   RGBA8(20, 26, 38, 225)
#define COLOR_BUTTON  RGBA8(45, 55, 72, 255)
#define COLOR_ACTIVE  RGBA8(26, 132, 220, 255)
#define COLOR_OK      RGBA8(28, 176, 112, 255)
#define COLOR_WARN    RGBA8(230, 160, 40, 255)
#define COLOR_TEXT    RGBA8(242, 246, 255, 255)
#define COLOR_MUTED   RGBA8(170, 183, 204, 255)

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
    int pad_wifi;       /* controller through the AirVita Pad adapter instead of Bluetooth */
    char pad_ip[32];    /* optional: fixed address of the adapter */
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
    cfg.pad_wifi = 0;
    cfg.pad_ip[0] = 0;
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
        else if (!strcmp(key, "pad")) cfg.pad_wifi = !strcmp(val, "wifi");
        else if (!strcmp(key, "pad_ip")) snprintf(cfg.pad_ip, sizeof(cfg.pad_ip), "%s", val);
        else if (!strcmp(key, "swap_l")) cfg.options = (cfg.options & ~VITA_NS_TOUCH_SWAP_LEFT) | (atoi(val) ? VITA_NS_TOUCH_SWAP_LEFT : 0);
        else if (!strcmp(key, "swap_r")) cfg.options = (cfg.options & ~VITA_NS_TOUCH_SWAP_RIGHT) | (atoi(val) ? VITA_NS_TOUCH_SWAP_RIGHT : 0);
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
    fprintf(f, "pad=%s\npad_ip=%s\n", cfg.pad_wifi ? "wifi" : "bt", cfg.pad_ip);
    fprintf(f, "swap_l=%d\nswap_r=%d\n", (cfg.options & VITA_NS_TOUCH_SWAP_LEFT) ? 1 : 0,
            (cfg.options & VITA_NS_TOUCH_SWAP_RIGHT) ? 1 : 0);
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
    if (data->is_h265) return;
    mirroring = true;
    video_submit(data->data, data->data_len, data->ntp_time_local);
}

static void cb_audio_process(void *cls, raop_ntp_t *ntp, audio_decode_struct *data)
{
    (void) cls; (void) ntp;
    if (data->data_len <= 0) return;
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

typedef struct {
    int x, y, w, h;
    const char *label;
} button_t;

enum {
    BTN_HOME = 0,
    BTN_CAPTURE,
    BTN_SWAP_L,
    BTN_SWAP_R,
    BTN_PAIR,
    BTN_APPS,
    BTN_HIDE,
    BTN_COUNT
};

static const button_t buttons[BTN_COUNT] = {
    { 40, 300, 200, 64, "HOME" },
    { 260, 300, 200, 64, "CAPTURE" },
    { 480, 300, 200, 64, "L <-> ZL" },
    { 700, 300, 220, 64, "R <-> ZR" },
    { 40, 390, 290, 64, "MAINTENIR : JUMELER" },
    { 350, 390, 290, 64, "APPLIS DU MAC" },
    { 660, 390, 260, 64, "MASQUER LE MENU" },
};

/* "Applications du Mac" page */
#define APP_COLS 4
#define APP_X(i) (40 + ((i) % APP_COLS) * 222)
#define APP_Y(i) (120 + ((i) / APP_COLS) * 70)
#define APP_W 210
#define APP_H 60

enum { APB_REFRESH = 0, APB_LIST, APB_MODE, APB_BACK, APB_COUNT };
static const button_t app_buttons[APB_COUNT] = {
    { 40, 420, 205, 64, "ACTUALISER" },
    { 265, 420, 205, 64, "LISTE" },
    { 490, 420, 205, 64, "MODE" },
    { 715, 420, 205, 64, "RETOUR" },
};

static int point_in(const button_t *b, int x, int y)
{
    return x >= b->x && x < b->x + b->w && y >= b->y && y < b->y + b->h;
}

static void draw_centered(vita2d_pgf *font, int x, int w, int baseline, float scale,
                          unsigned int color, const char *text)
{
    int tw = vita2d_pgf_text_width(font, scale, text);
    vita2d_pgf_draw_text(font, x + (w - tw) / 2, baseline, color, scale, text);
}

static void draw_button(vita2d_pgf *font, const button_t *b, int active, float progress)
{
    vita2d_draw_rectangle(b->x, b->y, b->w, b->h, active ? COLOR_ACTIVE : COLOR_BUTTON);
    if (progress > 0.0f) {
        vita2d_draw_rectangle(b->x, b->y + b->h - 6, b->w * progress, 6, COLOR_TEXT);
    }
    draw_centered(font, b->x, b->w, b->y + b->h / 2 + 8, 0.85f, COLOR_TEXT, b->label);
}

static void draw_overlay(vita2d_pgf *font, const char *ip, int gate_ok, uint8_t touch_buttons,
                         unsigned int pair_hold, int pair_queued, unsigned int exit_hold)
{
    vita2d_draw_rectangle(20, 20, 920, 504, COLOR_PANEL);
    vita2d_pgf_draw_text(font, 40, 62, COLOR_TEXT, 1.3f, "AirVita");

    char line[160];
    snprintf(line, sizeof(line), "Écran AirPlay : \"%s\"  -  %s:%u", cfg.name, ip, raop_port);
    vita2d_pgf_draw_text(font, 40, 100, COLOR_TEXT, 0.85f, line);

    if (mirroring) {
        unsigned int frames, errors;
        int w, h;
        video_get_stats(&frames, &errors, &w, &h);
        snprintf(line, sizeof(line), "Recopie en cours depuis %s  (%dx%d, %u images, %u erreurs)",
                 client_name[0] ? client_name : "le Mac", w, h, frames, errors);
        vita2d_pgf_draw_text(font, 40, 135, COLOR_OK, 0.8f, line);
    } else if (connections > 0) {
        vita2d_pgf_draw_text(font, 40, 135, COLOR_WARN, 0.8f, "Mac connecté, en attente de la vidéo...");
    } else {
        char mac[64], mac_ip[32];
        if (mac_remote_get_detected(mac, sizeof(mac), mac_ip, sizeof(mac_ip))) {
            snprintf(line, sizeof(line), "Mac \"%s\" trouvé (%s) : toucher LANCER LA RECOPIE", mac, mac_ip);
            vita2d_pgf_draw_text(font, 40, 135, COLOR_OK, 0.8f, line);
        } else {
            vita2d_pgf_draw_text(font, 40, 135, COLOR_MUTED, 0.8f,
                                 "Sur le Mac : Centre de contrôle > Recopie de l'écran > choisir cet écran");
        }
    }

    if (cfg.pad_wifi) {
        pad_wifi_get_status(line, sizeof(line));
        vita2d_pgf_draw_text(font, 40, 170, gate_ok ? COLOR_OK : COLOR_WARN, 0.8f, line);
    } else {
        vita2d_pgf_draw_text(font, 40, 170, gate_ok ? COLOR_OK : COLOR_WARN, 0.8f,
                             gate_ok ? "Manette Bluetooth : active"
                                     : "Manette Bluetooth : plugin kernel introuvable ou non autorisé");
    }

    vita2d_pgf_draw_text(font, 40, 205, COLOR_MUTED, 0.7f,
                         "Pavé arrière : ZL / ZR en haut, L3 / R3 en bas.  Écran avant : toucher pour afficher ce menu.");
    vita2d_pgf_draw_text(font, 40, 232, COLOR_MUTED, 0.7f,
                         "Maintenir SELECT + START 2 secondes pour quitter.");

    char last[128];
    audio_get_status(line, sizeof(line));
    vita2d_pgf_draw_text(font, 40, 258, COLOR_MUTED, 0.7f, line);

    log_last_line(last, sizeof(last));
    vita2d_pgf_draw_text(font, 40, 284, COLOR_MUTED, 0.6f, last);

    for (int i = 0; i < BTN_COUNT; i++) {
        int active = 0;
        float progress = 0.0f;
        if (i == BTN_HOME) active = touch_buttons & VITA_NS_TOUCH_HOME;
        if (i == BTN_CAPTURE) active = touch_buttons & VITA_NS_TOUCH_CAPTURE;
        if (i == BTN_SWAP_L) active = cfg.options & VITA_NS_TOUCH_SWAP_LEFT;
        if (i == BTN_SWAP_R) active = cfg.options & VITA_NS_TOUCH_SWAP_RIGHT;
        if (i == BTN_PAIR) {
            active = pair_queued;
            progress = pair_hold >= HOLD_FRAMES ? 1.0f : (float) pair_hold / HOLD_FRAMES;
        }
        button_t b = buttons[i];
        if (i == BTN_PAIR && cfg.pad_wifi) {
            b.label = "CHERCHER L'ADAPTATEUR";
            active = 0;
            progress = 0.0f;
        }
        if (i == BTN_HIDE && !mirroring) {
            b.label = "LANCER LA RECOPIE";
            active = mac_remote_busy();
        }
        draw_button(font, &b, active, progress);
    }

    if (exit_hold) {
        float p = exit_hold >= HOLD_FRAMES ? 1.0f : (float) exit_hold / HOLD_FRAMES;
        vita2d_draw_rectangle(40, 480, 880, 10, COLOR_BUTTON);
        vita2d_draw_rectangle(40, 480, 880 * p, 10, COLOR_WARN);
    }
}

/* label shrunk / cut to fit the button */
static void draw_fitted(vita2d_pgf *font, int x, int w, int baseline, unsigned int color, const char *text)
{
    char buf[64];
    float scale = 0.85f;
    snprintf(buf, sizeof(buf), "%s", text);
    while (vita2d_pgf_text_width(font, scale, buf) > w - 24 && scale > 0.65f) scale -= 0.05f;
    int len = strlen(buf);
    while (len > 1 && vita2d_pgf_text_width(font, scale, buf) > w - 24) {
        buf[--len] = 0;
        if (len > 3) memcpy(buf + len - 3, "...", 3);
    }
    draw_centered(font, x, w, baseline, scale, color, buf);
}

enum { APP_MODE_OPEN = 0, APP_MODE_SHOW, APP_MODE_QUIT, APP_MODE_COUNT };

static void draw_apps_page(vita2d_pgf *font, const mac_app_t *apps, int count, int list_open,
                           int app_mode, unsigned int exit_hold)
{
    vita2d_draw_rectangle(20, 20, 920, 504, COLOR_PANEL);

    char mac[64], line[160];
    mac_remote_get_mac_name(mac, sizeof(mac));
    snprintf(line, sizeof(line), "%s%s%s", list_open ? "Applications ouvertes" : "Applications favorites",
             mac[0] ? " sur " : "", mac);
    vita2d_pgf_draw_text(font, 40, 62, COLOR_TEXT, 1.1f, line);

    mac_remote_get_status(line, sizeof(line));
    int busy = mac_remote_busy();
    vita2d_pgf_draw_text(font, 40, 98, busy ? COLOR_WARN : COLOR_MUTED, 0.75f, line);

    unsigned int app_color = app_mode == APP_MODE_QUIT ? RGBA8(120, 40, 44, 255)
                           : app_mode == APP_MODE_SHOW ? RGBA8(30, 80, 130, 255) : COLOR_BUTTON;
    for (int i = 0; i < count; i++) {
        int x = APP_X(i), y = APP_Y(i);
        vita2d_draw_rectangle(x, y, APP_W, APP_H, app_color);
        if (apps[i].running) vita2d_draw_rectangle(x, y, 8, APP_H, COLOR_OK);
        draw_fitted(font, x, APP_W, y + APP_H / 2 + 8, COLOR_TEXT, apps[i].name);
    }

    for (int i = 0; i < APB_COUNT; i++) {
        const button_t *b = &app_buttons[i];
        const char *label = b->label;
        int active = 0;
        if (i == APB_LIST) {
            label = list_open ? "LISTE : OUVERTES" : "LISTE : FAVORIS";
            active = list_open;
        } else if (i == APB_MODE) {
            label = app_mode == APP_MODE_QUIT ? "MODE : FERMER"
                  : app_mode == APP_MODE_SHOW ? "MODE : SUR LA VITA" : "MODE : OUVRIR";
            active = app_mode != APP_MODE_OPEN;
        }
        vita2d_draw_rectangle(b->x, b->y, b->w, b->h, active ? COLOR_ACTIVE : COLOR_BUTTON);
        draw_fitted(font, b->x, b->w, b->y + b->h / 2 + 8, COLOR_TEXT, label);
    }
    if (list_open && !count && !busy)
        vita2d_pgf_draw_text(font, 40, 160, COLOR_MUTED, 0.8f, "Aucune application ouverte (toucher ACTUALISER)");
    vita2d_pgf_draw_text(font, 40, 410, COLOR_MUTED, 0.6f,
                         list_open && app_mode == APP_MODE_SHOW ? "Toucher une application pour l'afficher en plein écran sur la Vita."
                         : app_mode == APP_MODE_SHOW ? "Toucher une application ouverte pour l'afficher en plein écran sur la Vita."
                         : app_mode == APP_MODE_QUIT ? "Toucher une application pour la fermer."
                         : cfg.app_fullscreen ? "Barre verte = ouverte. Toucher pour ouvrir en plein écran sur la Vita."
                                              : "Barre verte = ouverte. Toucher pour ouvrir.");

    if (exit_hold) {
        float p = exit_hold >= HOLD_FRAMES ? 1.0f : (float) exit_hold / HOLD_FRAMES;
        vita2d_draw_rectangle(40, 500, 880, 8, COLOR_BUTTON);
        vita2d_draw_rectangle(40, 500, 880 * p, 8, COLOR_WARN);
    }
}

static void draw_message(vita2d_pgf *font, const char *title, const char *msg)
{
    vita2d_start_drawing();
    vita2d_clear_screen();
    vita2d_pgf_draw_text(font, 40, 80, COLOR_TEXT, 1.3f, title);
    vita2d_pgf_draw_text(font, 40, 130, COLOR_MUTED, 0.9f, msg);
    vita2d_end_drawing();
    vita2d_swap_buffers();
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
    if (!token_valid(cfg.agent_token)) {
        unsigned char rnd[16];
        airvita_random_bytes(rnd, sizeof(rnd));
        for (int i = 0; i < 16; i++) sprintf(cfg.agent_token + i * 2, "%02x", rnd[i]);
        config_save();
    }

    scePowerSetArmClockFrequency(444);
    scePowerSetBusClockFrequency(222);
    scePowerSetGpuClockFrequency(222);
    scePowerSetGpuXbarClockFrequency(166);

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

    if (video_init() < 0) {
        draw_message(font, "AirVita", "Erreur : impossible d'initialiser le décodeur vidéo (voir log.txt).");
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
        draw_message(font, "AirVita", "Erreur : impossible d'initialiser le réseau.");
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
        draw_message(font, "AirVita", "Connexion au Wi-Fi... (SELECT + START pour quitter)");
        sceKernelDelayThread(200 * 1000);
    }

    char ip[32];
    airvita_get_ip_string(ip, sizeof(ip));
    LOG("Wi-Fi connected, IP %s", ip);
    mac_remote_init(cfg.name, cfg.agent_token, cfg.mac_ip, cfg.agent_port);
    mac_remote_set_show_after_open(cfg.app_fullscreen);
    if (cfg.pad_wifi) {
        vitaNsPadDisable();   /* the Bluetooth plugin, if installed, stays out of the way */
        pad_wifi_init(cfg.agent_token, cfg.pad_ip);
    }

    /* OpenSSL entropy from the Vita hardware RNG */
    unsigned char seed[64];
    airvita_random_bytes(seed, sizeof(seed));
    RAND_seed(seed, sizeof(seed));

    if (start_airplay() < 0) {
        draw_message(font, "AirVita", "Erreur : le serveur AirPlay n'a pas démarré (voir ux0:data/AirVita/log.txt).");
        sceKernelDelayThread(5 * 1000 * 1000);
        goto out;
    }

    SceCtrlData pad;
    SceTouchData front, rear;
    int overlay = 1;
    int front_latched = 0;
    unsigned int exit_hold = 0, pair_hold = 0;
    int pair_queued = 0;
    int gate_ok = 0;
    unsigned int frame_no = 0;
    int auto_mirror_done = !cfg.auto_mirror;
    int apps_page = 0, app_mode = APP_MODE_OPEN, list_open = 0;
    mac_app_t apps[MAC_REMOTE_MAX_APPS];
    int app_count = 0;

    for (;;) {
        sceKernelPowerTick(SCE_KERNEL_POWER_TICK_DEFAULT);

        if (reset_requested) {
            reset_requested = false;
            restart_httpd();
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
        int pair_touched = 0;

        /* front touchscreen: overlay buttons, or a tap to show the overlay */
        if (front.reportNum == 0) {
            front_latched = 0;
        } else {
            int x = front.report[0].x / 2;
            int y = front.report[0].y / 2;
            if (apps_page) {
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
                if (point_in(&buttons[BTN_PAIR], x, y)) {
                    if (cfg.pad_wifi) {
                        if (!front_latched) pad_wifi_rediscover();
                    } else {
                        pair_touched = 1;
                    }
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
        if (cfg.pad_wifi) {
            pad_wifi_submit(pad.buttons, sticks, touch_buttons | cfg.options, 1);
            gate_ok = pad_wifi_ready();
        } else {
            gate_ok = vitaNsPadSubmitInput(pad.buttons, sticks, touch_buttons | cfg.options) >= 0;
        }

        if (pair_touched) {
            if (pair_hold < HOLD_FRAMES) pair_hold++;
            if (pair_hold >= HOLD_FRAMES && !pair_queued) {
                pair_queued = vitaNsPadStartPairing() >= 0;
                LOG("Bluetooth pairing requested: %s", pair_queued ? "ok" : "refused");
            }
        } else {
            pair_hold = 0;
            pair_queued = 0;
        }

        if ((pad.buttons & (SCE_CTRL_SELECT | SCE_CTRL_START)) == (SCE_CTRL_SELECT | SCE_CTRL_START)) {
            if (exit_hold < HOLD_FRAMES) exit_hold++;
        } else {
            exit_hold = 0;
        }

        /* look for the Mac agent while nothing is mirrored (every 4 s) */
        frame_no++;
        if (!mirroring && connections == 0 && !apps_page && !mac_remote_busy() && frame_no % 240 == 1)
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
        if (mirroring) video_draw();
        if (apps_page) {
            app_count = mac_remote_get_apps(apps, MAC_REMOTE_MAX_APPS);
            draw_apps_page(font, apps, app_count, list_open, app_mode, exit_hold);
        } else if (show_overlay) {
            draw_overlay(font, ip, gate_ok, touch_buttons, pair_hold, pair_queued, exit_hold);
        }
        vita2d_end_drawing();
        vita2d_wait_rendering_done();
        vita2d_swap_buffers();

        if (exit_hold >= HOLD_FRAMES) break;
    }

out:
    LOG("AirVita exiting");
    vitaNsPadDisable();
    mac_remote_fini();
    pad_wifi_fini();
    stop_airplay();
    audio_fini();
    airvita_net_term();
    video_fini();
    if (font) vita2d_free_pgf(font);
    vita2d_fini();
    log_close();
    sceKernelExitProcess(0);
    return 0;
}
