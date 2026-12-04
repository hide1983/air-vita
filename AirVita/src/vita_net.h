#ifndef AIRVITA_VITA_NET_H
#define AIRVITA_VITA_NET_H

#include <stdint.h>

int airvita_net_init(void);
void airvita_net_term(void);
int airvita_net_connected(void);
int airvita_get_ip_string(char *out, int out_len);
/* name of the Wi-Fi network the Vita is on ("" if none) */
int airvita_get_ssid(char *out, int out_len);
int airvita_get_mac(unsigned char mac[6]);

#endif
