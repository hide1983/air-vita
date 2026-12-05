#ifndef AIRVITA_MAC_REMOTE_H
#define AIRVITA_MAC_REMOTE_H

/*
 * Ask the Mac to open / quit applications.
 *
 * Talks to the small "airvita-agent" program running on the Mac
 * (mac-agent/ in this repository) over the local network:
 *   TCP 47800 : text commands (HELLO / LIST / RUNNING / OPEN / QUIT / SHOW / SHOWPID / QUITPID /
 *               ICON / ICONPID / MIRROR / AIRPLAYS / AIRPLAY / SCREENS / SCREEN / BYE)
 *   UDP 47801 : discovery ("AIRVITA? 1" broadcast -> "AIRVITA! 1 <port> <name>")
 * The Mac address comes from the AirPlay connection, from config.txt
 * (mac_ip=) or from the UDP discovery.
 */

#include <vita2d.h>

#define MAC_REMOTE_MAX_APPS 16
#define MAC_REMOTE_TCP_PORT 47800
#define MAC_REMOTE_UDP_PORT 47801

typedef struct {
    char name[64];
    int running;
    int pid;          /* open-applications list only, 0 otherwise */
} mac_app_t;

/* token: 32 hex characters identifying this Vita (kept in config.txt) */
int mac_remote_init(const char *device_name, const char *token, const char *mac_ip_override, int port);
void mac_remote_fini(void);

/* AirPlay told us where the Mac is (IPv4 dotted string) */
void mac_remote_set_airplay_ip(const char *ip);

/* asynchronous requests, done by a worker thread; ignored while busy */
void mac_remote_request_list(void);
void mac_remote_request_open(const char *name);
void mac_remote_request_quit(const char *name);
/* move the app window to the Vita screen and put it in full screen */
void mac_remote_request_show(const char *name);
/* OPEN is followed by SHOW (default on) */
void mac_remote_set_show_after_open(int enabled);
/* list the applications open on the Mac (instead of apps.txt), then show
 * one on the Vita screen or quit it */
void mac_remote_request_running(void);
void mac_remote_request_show_pid(int pid, const char *name);
void mac_remote_request_quit_pid(int pid, const char *name);
/* look for the agent on the network (UDP broadcast) */
void mac_remote_request_discover(void);
/* ask the Mac to start (1) / stop (0) AirPlay screen mirroring to this Vita */
void mac_remote_request_mirror(int on);
/* other AirPlay screens seen by the Mac (Apple TV, TV...): mirroring can move there */
#define MAC_REMOTE_MAX_AIRPLAY 8
typedef struct {
    int on;            /* the Mac mirrors to it right now */
    char name[64];
} mac_airplay_t;
void mac_remote_request_airplays(void);
/* mirror to that AirPlay screen instead of this Vita (the Vita's own name: back to the Vita) */
void mac_remote_request_airplay(const char *name);
/* last list, -1 before the first answer */
int mac_remote_get_airplays(mac_airplay_t *out, int max);
/* 1 when the mirroring was moved to another AirPlay screen (its name in out):
 * the applications shown "on the Vita" go there, full screen */
int mac_remote_get_show_target(char *out, int out_len);

/* which Mac screen the Vita shows while mirroring */
#define MAC_REMOTE_MAX_SCREENS 7
typedef struct {
    unsigned int id;   /* CGDirectDisplayID */
    int main;          /* main screen of the Mac (menu bar) */
    int w, h;
    char name[64];
} mac_screen_t;
void mac_remote_request_screens(void);
/* "main", "ext" (the Vita becomes a separate display), "auto" (macOS decides) or a screen id */
void mac_remote_request_screen(const char *choice);
/* last list; choice: the saved setting ("auto", "main", "ext" or an id), shown: the screen the Vita
 * copies right now (0: separate display or not mirroring), vita_on: the Vita display is there.
 * Returns the number of screens, -1 before the first answer. */
int mac_remote_get_screens(mac_screen_t *out, int max, char *choice, int choice_len,
                           unsigned int *shown, int *vita_on);
/* short label of the saved setting, for the main menu */
void mac_remote_get_screen_label(char *out, int out_len);

/* last agent found by the discovery: 1 if one answered */
int mac_remote_get_detected(char *name, int name_len, char *ip, int ip_len);

int mac_remote_busy(void);
/* first pairing with the agent: the 6-digit code to compare with the Mac's window, -1 otherwise */
int mac_remote_get_pairing_code(void);
int mac_remote_get_apps(mac_app_t *out, int max);
void mac_remote_get_status(char *out, int out_len);
void mac_remote_get_mac_name(char *out, int out_len);

/* built-in Moonlight pairing: ask the agent to type the PIN into Sunshine
 * (needs the Sunshine login saved by the installer). 0 if queued. */
int mac_remote_request_sunshine_pin(const char *pin, const char *client_name);

/* application icons, fetched from the Mac after each list.
 * Main (drawing) thread only: the texture is made on first use.
 * NULL while it is not received yet, or when the Mac has none. */
vita2d_texture *mac_remote_get_icon(const char *name);
/* main thread, GPU idle (after vita2d_wait_rendering_done), before mac_remote_fini */
void mac_remote_free_icons(void);

#endif
