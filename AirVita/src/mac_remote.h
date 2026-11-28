#ifndef AIRVITA_MAC_REMOTE_H
#define AIRVITA_MAC_REMOTE_H

/*
 * Ask the Mac to open / quit applications.
 *
 * Talks to the small "airvita-agent" program running on the Mac
 * (mac-agent/ in this repository) over the local network:
 *   TCP 47800 : text commands (HELLO / LIST / RUNNING / OPEN / QUIT / SHOW / SHOWPID / QUITPID / MIRROR / BYE)
 *   UDP 47801 : discovery ("AIRVITA? 1" broadcast -> "AIRVITA! 1 <port> <name>")
 * The Mac address comes from the AirPlay connection, from config.txt
 * (mac_ip=) or from the UDP discovery.
 */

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
/* last agent found by the discovery: 1 if one answered */
int mac_remote_get_detected(char *name, int name_len, char *ip, int ip_len);

int mac_remote_busy(void);
int mac_remote_get_apps(mac_app_t *out, int max);
void mac_remote_get_status(char *out, int out_len);
void mac_remote_get_mac_name(char *out, int out_len);

#endif
