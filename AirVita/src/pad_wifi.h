#ifndef AIRVITA_PAD_WIFI_H
#define AIRVITA_PAD_WIFI_H

#include <stdint.h>

/*
 * Controller over Wi-Fi ("pad=wifi" in config.txt).
 *
 * The buttons go to the "AirVita Pad" adapter (ESP32-S3, esp32-pad/), plugged
 * into the Mac, which presents itself to macOS as a wired DualShock 4.
 * The Mac itself can play that part (airvita-vpad), when macOS allows it.
 * Protocol version 2, signed packets (common/avsec.h):
 *   discovery : broadcast "AVPAD? 2" to UDP 47821, answer "AVPAD! 2 <port> <paired> <name>"
 *   pairing   : "AVKEY 2 <key>" to an adapter that says paired=0 (local network)
 *   input     : 40-byte signed packets to UDP 47820, 100 per second and at once on a change
 *   status    : "AVPAD+ 2 usb=<0|1> paired=<0|1>" or "AVPAD- 2 other-vita"
 * The main loop gives the state (pad_wifi_submit); a sender thread does the
 * network side, so a held button stays held when the main loop pauses.
 */

#define PAD_WIFI_DATA_PORT 47820
#define PAD_WIFI_DISCOVERY_PORT 47821

/* token: the 32 hex characters of agent_token; pad_ip: optional fixed address */
int pad_wifi_init(const char *token_hex, const char *pad_ip);
void pad_wifi_fini(void);

/* once per frame (keeps the latest state for the sender thread): Vita buttons (SCE_CTRL_*), sticks (lx | ly << 8 | rx << 16 | ry << 24), touch_map.h zones; active = 0 sends
 * a neutral state (everything released) */
void pad_wifi_submit(uint32_t buttons, uint32_t sticks, uint8_t touch_buttons, int active);

/* look for the adapter again (overlay button) */
void pad_wifi_rediscover(void);

/* 1 = the adapter answers and its USB side is connected to the Mac */
int pad_wifi_ready(void);
void pad_wifi_get_status(char *out, int out_len);

#endif
