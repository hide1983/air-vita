#ifndef AIRVITA_MOONLIGHT_H
#define AIRVITA_MOONLIGHT_H

/*
 * Built-in Moonlight client: plays games streamed by Sunshine on the Mac,
 * at home or over the Internet, without leaving AirVita.
 *
 *   moonlight-common-c (third_party/)  RTSP, video/audio streams, input
 *   libgamestream      (third_party/)  /serverinfo, pairing, app list, launch
 *
 * Video goes to the same hardware decoder as AirPlay (video_vita.c), the
 * Opus sound to audio_vita.c. The buttons keep going to the Mac through the
 * Bluetooth plugin or the AirVita Pad adapter (Sunshine has no virtual
 * gamepad on macOS); the touchscreen is a trackpad (mouse).
 *
 * All network work happens on a worker thread: the main thread only posts
 * requests and reads the state.
 */

#include <stdint.h>

#define ML_MAX_APPS 12

typedef struct {
    int id;
    char name[64];
} ml_app_t;

typedef enum {
    ML_IDLE = 0,      /* nothing asked yet */
    ML_BUSY,          /* talking to Sunshine */
    ML_NEED_PAIR,     /* Sunshine answers, this Vita is not paired */
    ML_PAIRING,       /* PIN shown, waiting for the Mac */
    ML_READY,         /* paired, app list known */
    ML_STARTING,      /* launching the stream */
    ML_STREAMING,     /* video on screen */
    ML_ERROR,         /* see ml_get_status() */
} ml_state_t;

typedef struct {
    int width, height, fps;
    int bitrate_home;      /* kb/s on the local network */
    int bitrate_internet;  /* kb/s through the Internet */
    int gamepad;           /* also send the buttons to Sunshine (no effect on macOS today) */
} ml_settings_t;

/* key_dir: certificates and unique id, e.g. "ux0:data/AirVita/moonlight" */
int ml_init(const char *key_dir, const char *device_name);
void ml_fini(void);
void ml_set_settings(const ml_settings_t *s);

/* requests (ignored while another one runs) */
void ml_request_connect(const char *address, int internet);
void ml_request_pair(void);
void ml_request_start(int app_id);
void ml_request_stop(int quit_game);

ml_state_t ml_state(void);
int ml_streaming(void);                    /* the video belongs to Moonlight */
void ml_get_status(char *out, int out_len);
void ml_get_pin(char *out, int out_len);   /* "" when not pairing */
void ml_get_address(char *out, int out_len, int *internet);
int ml_get_apps(ml_app_t *out, int max, int *current_game);

/* main thread, while streaming */
void ml_mouse_move(int dx, int dy);
void ml_mouse_button(int button, int pressed);   /* 1 = left, 3 = right */
void ml_controller(uint32_t vita_buttons, uint8_t lx, uint8_t ly, uint8_t rx, uint8_t ry, uint8_t rear);

#endif
