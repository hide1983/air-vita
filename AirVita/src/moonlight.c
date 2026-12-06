/*
 * AirVita: built-in Moonlight client (see moonlight.h).
 *
 * Copyright (c) 2026 AirVita contributors. GPL-3.0-or-later.
 * Uses moonlight-common-c and libgamestream (Moonlight project, GPL-3.0).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <pthread.h>
#include <unistd.h>

#ifndef AIRVITA_HAVE_MOONLIGHT
/* built without curl/openssl/expat: the page explains what is missing */
#include "moonlight.h"
#include "i18n.h"
int ml_init(const char *key_dir, const char *device_name) { (void) key_dir; (void) device_name; return -1; }
void ml_fini(void) {}
void ml_set_settings(const ml_settings_t *s) { (void) s; }
void ml_request_connect(const char *address, int internet) { (void) address; (void) internet; }
void ml_request_pair(void) {}
void ml_request_start(int app_id) { (void) app_id; }
void ml_request_stop(int quit_game) { (void) quit_game; }
ml_state_t ml_state(void) { return ML_ERROR; }
int ml_streaming(void) { return 0; }
void ml_get_status(char *out, int out_len)
{
    snprintf(out, out_len, TR("AirVita a été compilé sans Moonlight intégré (vdpm curl expat, puis recompiler)", "AirVita was built without built-in Moonlight (vdpm curl expat, then rebuild)"));
}
void ml_get_pin(char *out, int out_len) { if (out_len) out[0] = 0; }
void ml_get_address(char *out, int out_len, int *internet) { if (out_len) out[0] = 0; if (internet) *internet = 0; }
int ml_get_apps(ml_app_t *out, int max, int *current_game) { (void) out; (void) max; if (current_game) *current_game = 0; return 0; }
void ml_mouse_move(int dx, int dy) { (void) dx; (void) dy; }
void ml_mouse_button(int button, int pressed) { (void) button; (void) pressed; }
void ml_controller(uint32_t b, uint8_t lx, uint8_t ly, uint8_t rx, uint8_t ry, uint8_t rear)
{
    (void) b; (void) lx; (void) ly; (void) rx; (void) ry; (void) rear;
}
#else

#include <openssl/rand.h>
#include <Limelight.h>

#include "client.h"
#include "errors.h"

#include "moonlight.h"
#include "video_vita.h"
#include "h264_sps.h"
#include "audio_vita.h"
#include "mac_remote.h"
#include "log.h"
#include "i18n.h"

/* Vita buttons (psp2/ctrl.h), repeated here to keep this file portable */
#define VB_SELECT   0x00000001
#define VB_L3       0x00000002
#define VB_R3       0x00000004
#define VB_START    0x00000008
#define VB_UP       0x00000010
#define VB_RIGHT    0x00000020
#define VB_DOWN     0x00000040
#define VB_LEFT     0x00000080
#define VB_LTRIGGER 0x00000100
#define VB_RTRIGGER 0x00000200
#define VB_TRIANGLE 0x00001000
#define VB_CIRCLE   0x00002000
#define VB_CROSS    0x00004000
#define VB_SQUARE   0x00008000

#define REAR_ZL 0x01   /* same bits as touch_map.h */
#define REAR_ZR 0x02
#define REAR_L3 0x04
#define REAR_R3 0x08

#define VIDEO_BUFFER_SIZE (1024 * 1024)

enum { REQ_NONE = 0, REQ_CONNECT, REQ_PAIR, REQ_START, REQ_STOP };

static pthread_t worker;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static volatile int running;

static char key_dir[128];
static char device_name[64];
static ml_settings_t settings = { 960, 544, 60, 8000, 3000, 0 };

/* request posted by the main thread */
static int req_type;
static int req_arg;
static char req_address[128];
static int req_internet;

/* state, read by the main thread (under lock) */
static volatile ml_state_t state = ML_IDLE;
static char status[192];
static char pin[8];
static ml_app_t apps[ML_MAX_APPS];
static int app_count;

/* connection */
static SERVER_DATA server;
static char address[128];
static int internet;
static int connected_server;       /* gs_init succeeded for `address` */
static volatile int streaming;      /* LiStartConnection succeeded */
static volatile int terminated;     /* connectionTerminated() came */
static volatile int terminate_code;

/* video */
static unsigned char *video_buffer;

/* ------------------------------------------------------------------ */

static void set_state(ml_state_t s, const char *fmt, ...)
{
    char text[sizeof(status)];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    pthread_mutex_lock(&lock);
    state = s;
    snprintf(status, sizeof(status), "%s", text);
    pthread_mutex_unlock(&lock);
    LOG("moonlight: %s", text);
}

static const char *gs_message(int r)
{
    switch (r) {
    case GS_OUT_OF_MEMORY: return TR("mémoire insuffisante", "out of memory");
    case GS_INVALID: return TR("réponse invalide", "invalid answer");
    case GS_WRONG_STATE: return TR("état inattendu", "unexpected state");
    case GS_IO_ERROR: return TR("fichiers de clés illisibles", "key files unreadable");
    case GS_UNSUPPORTED_VERSION: return TR("version de Sunshine non prise en charge", "Sunshine version not supported");
    case GS_NOT_SUPPORTED_MODE: return TR("résolution refusée", "resolution refused");
    default: return gs_error ? gs_error : TR("échec", "failed");
    }
}

/* ------------------------------------------------------------------ */
/* video: Annex-B decode units -> hardware decoder                    */
/* ------------------------------------------------------------------ */

static int dr_setup(int format, int width, int height, int fps, void *ctx, int flags)
{
    (void) ctx; (void) flags;
    LOG("moonlight: video 0x%x %dx%d %d fps", format, width, height, fps);
    if (!(format & VIDEO_FORMAT_MASK_H264)) return -1;
    if (!video_buffer) video_buffer = malloc(VIDEO_BUFFER_SIZE);
    if (!video_buffer) return -1;
    video_reset();
    video_set_source_size(width, height);
    h264_set_single_ref(0);   /* Moonlight: the stream's own reference count */
    return 0;
}

static void dr_cleanup(void)
{
    video_reset();
}

static int dr_submit(PDECODE_UNIT du)
{
    if (du->fullLength <= 0 || du->fullLength > VIDEO_BUFFER_SIZE) return DR_NEED_IDR;
    int len = 0;
    for (PLENTRY e = du->bufferList; e; e = e->next) {
        memcpy(video_buffer + len, e->data, e->length);
        len += e->length;
    }
    unsigned int frames0, errors0, frames1, errors1;
    int w, h;
    video_get_stats(&frames0, &errors0, &w, &h);
    video_submit(video_buffer, len, 0);
    video_get_stats(&frames1, &errors1, &w, &h);
    /* a picture the decoder refused: ask Sunshine for a fresh keyframe */
    return errors1 != errors0 ? DR_NEED_IDR : DR_OK;
}

/* ------------------------------------------------------------------ */
/* audio: Opus stereo -> audio_vita (ffmpeg's Opus decoder)           */
/* ------------------------------------------------------------------ */

static int ar_init(int config, const POPUS_MULTISTREAM_CONFIGURATION opus, void *ctx, int flags)
{
    (void) config; (void) ctx; (void) flags;
    LOG("moonlight: audio %d Hz, %d channels, %d streams, %d coupled, %d samples/frame",
        opus->sampleRate, opus->channelCount, opus->streams, opus->coupledStreams, opus->samplesPerFrame);
    if (opus->channelCount != 2 || opus->streams != 1) {
        LOG("moonlight: only stereo sound is supported");
        return -1;
    }
    if (!audio_ready() && audio_init(80) < 0) {
        LOG("moonlight: no sound output (ffmpeg missing?)");
        return 0;   /* the picture can still come */
    }
    audio_flush();
    return 0;
}

static void ar_stop(void)
{
    audio_flush();
}

static void ar_decode(char *data, int len)
{
    if (len > 0) audio_submit((const unsigned char *) data, len, AUDIO_CT_OPUS);
}

/* ------------------------------------------------------------------ */
/* connection events                                                  */
/* ------------------------------------------------------------------ */

static void cl_stage_failed(int stage, int code)
{
    LOG("moonlight: stage %s failed (%d)", LiGetStageName(stage), code);
}

static void cl_started(void)
{
    LOG("moonlight: connection started");
}

static void cl_terminated(int code)
{
    LOG("moonlight: connection terminated (%d)", code);
    terminate_code = code;
    terminated = 1;   /* the worker stops it: never from this callback */
}

static void cl_log(const char *fmt, ...)
{
    char line[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    size_t n = strlen(line);
    while (n && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = 0;
    LOG("moonlight: %s", line);
}

static void cl_status(int status_code)
{
    if (status_code == CONN_STATUS_POOR) LOG("moonlight: poor connection");
}

/* ------------------------------------------------------------------ */
/* worker                                                             */
/* ------------------------------------------------------------------ */

static void fetch_apps(void)
{
    PAPP_LIST list = NULL;
    int r = gs_applist(&server, &list);
    pthread_mutex_lock(&lock);
    app_count = 0;
    for (PAPP_LIST a = list; a && app_count < ML_MAX_APPS; a = a->next) {
        apps[app_count].id = a->id;
        snprintf(apps[app_count].name, sizeof(apps[app_count].name), "%s", a->name ? a->name : "?");
        app_count++;
    }
    pthread_mutex_unlock(&lock);
    while (list) {
        PAPP_LIST next = list->next;
        free(list->name);
        free(list);
        list = next;
    }
    if (r != GS_OK) {
        set_state(ML_ERROR, TR("Liste des jeux illisible : %s", "Game list unreadable: %s"), gs_message(r));
    } else {
        set_state(ML_READY, TR("%d jeu(x) sur Sunshine%s", "%d game(s) on Sunshine%s"), app_count,
                  server.currentGame ? TR(" (une partie est en cours)", " (a game is in progress)") : "");
    }
}

static void do_connect(void)
{
    char ip_text[128];
    snprintf(ip_text, sizeof(ip_text), "%s", address);
    set_state(ML_BUSY, TR("Connexion à Sunshine (%s)... La première fois, la Vita crée ses clés (jusqu'à une minute).", "Connecting to Sunshine (%s)... The first time, the Vita creates its keys (up to a minute)."),
              ip_text);
    connected_server = 0;
    memset(&server, 0, sizeof(server));
    int r = gs_init(&server, address, 47989, key_dir, 0, true);
    if (r != GS_OK) {
        set_state(ML_ERROR, TR("Sunshine ne répond pas sur %s : %s", "Sunshine does not answer on %s: %s"), ip_text, gs_message(r));
        return;
    }
    connected_server = 1;
    LOG("moonlight: %s, paired %d, current game %d, https port %u", server.serverInfo.serverInfoAppVersion
        ? server.serverInfo.serverInfoAppVersion : "?", server.paired, server.currentGame, server.httpsPort);
    if (!server.paired) {
        set_state(ML_NEED_PAIR, TR("Cette Vita n'est pas encore appairée avec Sunshine", "This Vita is not paired with Sunshine yet"));
        return;
    }
    fetch_apps();
}

static void do_pair(void)
{
    if (!connected_server) {
        do_connect();
        if (!connected_server) return;
    }
    unsigned char rnd[2];
    RAND_bytes(rnd, sizeof(rnd));
    char code[8];
    snprintf(code, sizeof(code), "%04u", (unsigned) ((rnd[0] << 8 | rnd[1]) % 10000));
    pthread_mutex_lock(&lock);
    snprintf(pin, sizeof(pin), "%s", code);
    pthread_mutex_unlock(&lock);

    if (!internet) {
        /* at home the AirVita agent types the PIN into Sunshine for us */
        for (int i = 0; i < 40 && mac_remote_request_sunshine_pin(code, device_name) < 0; i++) usleep(50 * 1000);
        set_state(ML_PAIRING, TR("Appairage... (le Mac tape le code tout seul ; sinon, tape-le dans Sunshine > PIN)", "Pairing... (the Mac types the code by itself; otherwise, type it in Sunshine > PIN)"));
    } else {
        set_state(ML_PAIRING, TR("Tape ce code dans Sunshine > PIN, sur le Mac", "Type this code in Sunshine > PIN, on the Mac"));
    }

    int r = gs_pair(&server, code);
    pthread_mutex_lock(&lock);
    pin[0] = 0;
    pthread_mutex_unlock(&lock);
    if (r != GS_OK) {
        set_state(ML_NEED_PAIR, TR("Appairage refusé : %s", "Pairing refused: %s"), gs_message(r));
        return;
    }
    LOG("moonlight: paired");
    fetch_apps();
}

static void do_start(int app_id)
{
    if (!connected_server || !server.paired) {
        set_state(ML_ERROR, TR("Pas connecté à Sunshine", "Not connected to Sunshine"));
        return;
    }
    set_state(ML_STARTING, TR("Lancement du jeu...", "Starting the game..."));

    /* another game already running on the Mac: close it first */
    if (server.currentGame && server.currentGame != app_id) {
        int q = gs_quit_app(&server);
        LOG("moonlight: quit current game %d: %d", server.currentGame, q);
        server.currentGame = 0;
    }

    STREAM_CONFIGURATION cfg;
    LiInitializeStreamConfiguration(&cfg);
    cfg.width = settings.width;
    cfg.height = settings.height;
    cfg.fps = settings.fps;
    cfg.bitrate = internet ? settings.bitrate_internet : settings.bitrate_home;
    cfg.packetSize = internet ? 1024 : 1392;
    cfg.streamingRemotely = internet ? STREAM_CFG_REMOTE : STREAM_CFG_AUTO;
    cfg.audioConfiguration = AUDIO_CONFIGURATION_STEREO;
    cfg.supportedVideoFormats = VIDEO_FORMAT_H264;
    cfg.clientRefreshRateX100 = 6000;
    /* the Vita CPU cannot decrypt the video in time: only the sound */
    cfg.encryptionFlags = ENCFLG_AUDIO;

    int r = gs_start_app(&server, &cfg, app_id, false, false, settings.gamepad ? 1 : 0);
    if (r != GS_OK) {
        set_state(ML_ERROR, TR("Sunshine refuse de lancer le jeu : %s", "Sunshine refuses to start the game: %s"), gs_message(r));
        return;
    }

    CONNECTION_LISTENER_CALLBACKS cl;
    LiInitializeConnectionCallbacks(&cl);
    cl.stageFailed = cl_stage_failed;
    cl.connectionStarted = cl_started;
    cl.connectionTerminated = cl_terminated;
    cl.logMessage = cl_log;
    cl.connectionStatusUpdate = cl_status;

    DECODER_RENDERER_CALLBACKS dr;
    LiInitializeVideoCallbacks(&dr);
    dr.setup = dr_setup;
    dr.cleanup = dr_cleanup;
    dr.submitDecodeUnit = dr_submit;

    AUDIO_RENDERER_CALLBACKS ar;
    LiInitializeAudioCallbacks(&ar);
    ar.init = ar_init;
    ar.stop = ar_stop;
    ar.decodeAndPlaySample = ar_decode;

    terminated = 0;
    r = LiStartConnection(&server.serverInfo, &cfg, &cl, &dr, &ar, NULL, 0, NULL, 0);
    if (r != 0) {
        set_state(ML_ERROR, TR("Connexion au flux impossible (%d). À distance : vérifier les ports de Sunshine sur la box.", "Cannot connect to the stream (%d). Remote: check the Sunshine ports on the router."), r);
        return;
    }
    if (settings.gamepad) {
        LiSendControllerArrivalEvent(0, 1, LI_CTYPE_PS, 0xFFFFFFFF, LI_CCAP_ANALOG_TRIGGERS);
    }
    streaming = 1;
    set_state(ML_STREAMING, TR("En jeu", "Playing"));
}

static void do_stop(int quit_game)
{
    if (streaming) {
        streaming = 0;
        LiStopConnection();
    }
    video_reset();
    audio_flush();
    if (quit_game && connected_server) {
        int q = gs_quit_app(&server);
        LOG("moonlight: quit game: %d", q);
        server.currentGame = 0;
    }
    if (connected_server && server.paired) fetch_apps();
    else set_state(ML_IDLE, TR("Flux arrêté", "Stream stopped"));
}

static void *worker_main(void *arg)
{
    (void) arg;
    while (running) {
        if (streaming && terminated) {
            int code = terminate_code;
            streaming = 0;
            LiStopConnection();
            video_reset();
            audio_flush();
            if (connected_server) fetch_apps();
            set_state(ML_ERROR, code == 0 ? TR("Le jeu s'est fermé sur le Mac", "The game was closed on the Mac")
                                          : TR("Connexion perdue (code %d)", "Connection lost (code %d)"), code);
        }

        pthread_mutex_lock(&lock);
        int type = req_type, arg_value = req_arg;
        if (type == REQ_CONNECT) {
            snprintf(address, sizeof(address), "%s", req_address);
            internet = req_internet;
        }
        req_type = REQ_NONE;
        pthread_mutex_unlock(&lock);

        switch (type) {
        case REQ_CONNECT: do_connect(); break;
        case REQ_PAIR: do_pair(); break;
        case REQ_START: do_start(arg_value); break;
        case REQ_STOP: do_stop(arg_value); break;
        default: usleep(20 * 1000); break;
        }
    }
    if (streaming) {
        streaming = 0;
        LiStopConnection();
    }
    return NULL;
}

/* ------------------------------------------------------------------ */
/* public API                                                         */
/* ------------------------------------------------------------------ */

int ml_init(const char *dir, const char *name)
{
    if (running) return 0;
    snprintf(key_dir, sizeof(key_dir), "%s", dir);
    snprintf(device_name, sizeof(device_name), "%s", name && name[0] ? name : "PS Vita");
    running = 1;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 512 * 1024);   /* RSA key generation, curl, OpenSSL */
    int r = pthread_create(&worker, &attr, worker_main, NULL);
    pthread_attr_destroy(&attr);
    if (r != 0) {
        running = 0;
        LOG("moonlight: cannot start the worker (%d)", r);
        return -1;
    }
    snprintf(status, sizeof(status), TR("Prêt", "Ready"));
    return 0;
}

void ml_fini(void)
{
    if (!running) return;
    running = 0;
    pthread_join(worker, NULL);
    free(video_buffer);
    video_buffer = NULL;
}

void ml_set_settings(const ml_settings_t *s)
{
    pthread_mutex_lock(&lock);
    settings = *s;
    pthread_mutex_unlock(&lock);
}

static void post(int type, int arg)
{
    pthread_mutex_lock(&lock);
    if (req_type == REQ_NONE) {
        req_type = type;
        req_arg = arg;
    }
    pthread_mutex_unlock(&lock);
}

void ml_request_connect(const char *addr, int is_internet)
{
    if (!addr || !addr[0]) return;
    pthread_mutex_lock(&lock);
    if (req_type == REQ_NONE && state != ML_BUSY && state != ML_PAIRING && state != ML_STARTING) {
        snprintf(req_address, sizeof(req_address), "%s", addr);
        req_internet = is_internet;
        req_type = REQ_CONNECT;
    }
    pthread_mutex_unlock(&lock);
}

void ml_request_pair(void) { post(REQ_PAIR, 0); }
void ml_request_start(int app_id) { post(REQ_START, app_id); }
void ml_request_stop(int quit_game) { post(REQ_STOP, quit_game); }

ml_state_t ml_state(void) { return state; }
int ml_streaming(void) { return streaming; }

void ml_get_status(char *out, int out_len)
{
    pthread_mutex_lock(&lock);
    snprintf(out, out_len, "%s", status);
    pthread_mutex_unlock(&lock);
}

void ml_get_pin(char *out, int out_len)
{
    pthread_mutex_lock(&lock);
    snprintf(out, out_len, "%s", pin);
    pthread_mutex_unlock(&lock);
}

void ml_get_address(char *out, int out_len, int *is_internet)
{
    pthread_mutex_lock(&lock);
    snprintf(out, out_len, "%s", address);
    if (is_internet) *is_internet = internet;
    pthread_mutex_unlock(&lock);
}

int ml_get_apps(ml_app_t *out, int max, int *current_game)
{
    pthread_mutex_lock(&lock);
    int n = app_count < max ? app_count : max;
    memcpy(out, apps, n * sizeof(ml_app_t));
    if (current_game) *current_game = server.currentGame;
    pthread_mutex_unlock(&lock);
    return n;
}

void ml_mouse_move(int dx, int dy)
{
    if (streaming && (dx || dy)) LiSendMouseMoveEvent((short) dx, (short) dy);
}

void ml_mouse_button(int button, int pressed)
{
    if (!streaming) return;
    LiSendMouseButtonEvent(pressed ? BUTTON_ACTION_PRESS : BUTTON_ACTION_RELEASE,
                           button == 3 ? BUTTON_RIGHT : BUTTON_LEFT);
}

static short stick(uint8_t v, int invert)
{
    int s = ((int) v - 128) * 256;
    if (invert) s = -s;
    if (s > 32767) s = 32767;
    if (s < -32768) s = -32768;
    return (short) s;
}

void ml_controller(uint32_t b, uint8_t lx, uint8_t ly, uint8_t rx, uint8_t ry, uint8_t rear)
{
    if (!streaming || !settings.gamepad) return;
    int flags = 0;
    if (b & VB_CROSS) flags |= A_FLAG;
    if (b & VB_CIRCLE) flags |= B_FLAG;
    if (b & VB_SQUARE) flags |= X_FLAG;
    if (b & VB_TRIANGLE) flags |= Y_FLAG;
    if (b & VB_UP) flags |= UP_FLAG;
    if (b & VB_DOWN) flags |= DOWN_FLAG;
    if (b & VB_LEFT) flags |= LEFT_FLAG;
    if (b & VB_RIGHT) flags |= RIGHT_FLAG;
    if (b & VB_LTRIGGER) flags |= LB_FLAG;
    if (b & VB_RTRIGGER) flags |= RB_FLAG;
    if (b & VB_START) flags |= PLAY_FLAG;
    if (b & VB_SELECT) flags |= BACK_FLAG;
    if ((b & VB_L3) || (rear & REAR_L3)) flags |= LS_CLK_FLAG;
    if ((b & VB_R3) || (rear & REAR_R3)) flags |= RS_CLK_FLAG;
    LiSendMultiControllerEvent(0, 1, flags, (rear & REAR_ZL) ? 0xFF : 0, (rear & REAR_ZR) ? 0xFF : 0,
                               stick(lx, 0), stick(ly, 1), stick(rx, 0), stick(ry, 1));
}

#endif /* AIRVITA_HAVE_MOONLIGHT */
