/*
 * AirVita - controller over Wi-Fi through the "AirVita Pad" adapter (see pad_wifi.h)
 *
 * Copyright (c) 2026 AirVita contributors. GPL-3.0-or-later.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <pthread.h>

#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>

#include "pad_wifi.h"
#include "i18n.h"
#include "log.h"

#define DISCOVERY_INTERVAL_US 1000000ULL
#define STATUS_TIMEOUT_US     3000000ULL
/* the sender thread resends the state 100 times a second, and at once when it
 * changes: a held button stays held even when the main loop or the Wi-Fi
 * pauses for a moment (the adapter releases everything after 900 ms of silence) */
#define RESEND_US             10000ULL
#define SENDER_TICK_US        2000

typedef struct __attribute__((packed)) {
    char magic[4];        /* "AVP1" */
    uint32_t seq;
    uint8_t token[16];
    uint32_t buttons;
    uint8_t lx, ly, rx, ry;
    uint8_t touch;
    uint8_t flags;        /* bit 0: active */
    uint16_t reserved;
} pad_packet_t;

_Static_assert(sizeof(pad_packet_t) == 36, "pad packet layout");

static int sock = -1;
static uint8_t token[16];
static uint32_t seq;

static struct sockaddr_in pad_addr;
static int found;
static char pad_name[48];
static char pad_ip_str[32];
static struct in_addr fixed_ip;
static int have_fixed_ip;

static pthread_t sender;
static volatile int sender_run;
static pthread_mutex_t state_lock = PTHREAD_MUTEX_INITIALIZER;
static pad_packet_t cur;          /* latest state from the main loop (state_lock) */
static int cur_changed;

static uint64_t last_discovery_us, last_status_us;

static void *sender_main(void *arg);
static int usb_ok, rejected;
static unsigned int packets_sent, send_errors;

static uint64_t now_us(void) { return sceKernelGetProcessTimeWide(); }

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void set_nonblocking(int fd)
{
#ifdef SO_NBIO
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_NBIO, &one, sizeof(one));
#else
    int fl = fcntl(fd, F_GETFL, 0);
    if (fl >= 0) fcntl(fd, F_SETFL, fl | O_NONBLOCK);
#endif
}

int pad_wifi_init(const char *token_hex, const char *pad_ip)
{
    memset(token, 0, sizeof(token));
    for (int i = 0; token_hex && i < 16 && token_hex[i * 2] && token_hex[i * 2 + 1]; i++) {
        int hi = hexval(token_hex[i * 2]), lo = hexval(token_hex[i * 2 + 1]);
        if (hi < 0 || lo < 0) break;
        token[i] = (uint8_t) (hi << 4 | lo);
    }
    have_fixed_ip = pad_ip && pad_ip[0] && inet_pton(AF_INET, pad_ip, &fixed_ip) == 1;

    sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (sock < 0) {
        LOG("pad: socket failed (errno %d)", errno);
        return -1;
    }
    int one = 1;
    setsockopt(sock, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));
    set_nonblocking(sock);

    struct sockaddr_in any;
    memset(&any, 0, sizeof(any));
    any.sin_family = AF_INET;
    any.sin_port = 0;
    any.sin_addr.s_addr = htonl(INADDR_ANY);
    bind(sock, (struct sockaddr *) &any, sizeof(any));

    memset(&cur, 0, sizeof(cur));
    memcpy(cur.magic, "AVP1", 4);
    cur.lx = cur.ly = cur.rx = cur.ry = 128;

    sender_run = 1;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 64 * 1024);
    if (pthread_create(&sender, &attr, sender_main, NULL) != 0) {
        sender_run = 0;
        LOG("pad: sender thread failed, sending from the main loop");
    }
    pthread_attr_destroy(&attr);

    LOG("pad: Wi-Fi controller mode%s%s", have_fixed_ip ? ", adapter at " : "", have_fixed_ip ? pad_ip : "");
    return 0;
}

static void send_state(const pad_packet_t *st);

void pad_wifi_fini(void)
{
    if (sock >= 0) {
        if (sender_run) {
            sender_run = 0;
            pthread_join(sender, NULL);
        }
        /* leave the controller released on the Mac */
        pad_packet_t p;
        memset(&p, 0, sizeof(p));
        memcpy(p.magic, "AVP1", 4);
        p.lx = p.ly = p.rx = p.ry = 128;
        p.touch = cur.touch & 0xC0;
        if (found) {
            send_state(&p);
            send_state(&p);
        }
        close(sock);
        sock = -1;
    }
}

void pad_wifi_rediscover(void)
{
    found = 0;
    rejected = 0;
    last_discovery_us = 0;
}

static void send_discovery(void)
{
    static const char probe[] = "AVPAD? 1\n";
    struct sockaddr_in to;
    memset(&to, 0, sizeof(to));
    to.sin_family = AF_INET;
    to.sin_port = htons(PAD_WIFI_DISCOVERY_PORT);
    to.sin_addr.s_addr = have_fixed_ip ? fixed_ip.s_addr : htonl(INADDR_BROADCAST);
    sendto(sock, probe, sizeof(probe) - 1, 0, (struct sockaddr *) &to, sizeof(to));
}

static void handle_message(char *buf, const struct sockaddr_in *from)
{
    buf[strcspn(buf, "\r\n")] = 0;
    char ip[32];
    inet_ntop(AF_INET, &from->sin_addr, ip, sizeof(ip));

    int port = 0, off = 0;
    if (sscanf(buf, "AVPAD! 1 %d %n", &port, &off) >= 1 && port > 0 && port < 65536) {
        int changed = !found || pad_addr.sin_addr.s_addr != from->sin_addr.s_addr ||
                      pad_addr.sin_port != htons(port);
        memset(&pad_addr, 0, sizeof(pad_addr));
        pad_addr.sin_family = AF_INET;
        pad_addr.sin_addr = from->sin_addr;
        pad_addr.sin_port = htons(port);
        pthread_mutex_lock(&state_lock);
        snprintf(pad_name, sizeof(pad_name), "%s", off > 0 && buf[off] ? buf + off : "AirVita Pad");
        snprintf(pad_ip_str, sizeof(pad_ip_str), "%s", ip);
        pthread_mutex_unlock(&state_lock);
        found = 1;
        last_status_us = now_us();
        if (changed) LOG("pad: adapter \"%s\" at %s:%d", pad_name, ip, port);
    } else if (!strncmp(buf, "AVPAD+ 1", 8)) {
        const char *u = strstr(buf, "usb=");
        int usb = u ? atoi(u + 4) : 0;
        if (usb != usb_ok) LOG("pad: adapter USB %s", usb ? "connected to the Mac" : "not connected");
        usb_ok = usb;
        rejected = 0;
        last_status_us = now_us();
    } else if (!strncmp(buf, "AVPAD- 1", 8)) {
        if (!rejected) LOG("pad: the adapter is paired with another Vita");
        rejected = 1;
        last_status_us = now_us();
    }
}

static void poll_incoming(void)
{
    for (int i = 0; i < 8; i++) {
        char buf[128];
        struct sockaddr_in from;
        socklen_t flen = sizeof(from);
        int r = recvfrom(sock, buf, sizeof(buf) - 1, 0, (struct sockaddr *) &from, &flen);
        if (r <= 0) break;
        buf[r] = 0;
        handle_message(buf, &from);
    }
}

static void send_state(const pad_packet_t *st)
{
    pad_packet_t p = *st;
    p.seq = ++seq;
    memcpy(p.token, token, sizeof(token));
    if (sendto(sock, &p, sizeof(p), 0, (struct sockaddr *) &pad_addr, sizeof(pad_addr)) == (int) sizeof(p)) {
        packets_sent++;
    } else if (send_errors++ < 5) {
        LOG("pad: sendto failed (errno %d)", errno);
    }
}

/* network side: discovery, status messages, and the input packets */
static void network_tick(uint64_t *last_send_us)
{
    poll_incoming();

    uint64_t now = now_us();
    int stale = !found || now - last_status_us > STATUS_TIMEOUT_US;
    if (stale && now - last_discovery_us >= DISCOVERY_INTERVAL_US) {
        last_discovery_us = now;
        send_discovery();
    }
    if (!found) return;

    pthread_mutex_lock(&state_lock);
    pad_packet_t st = cur;
    int changed = cur_changed;
    cur_changed = 0;
    pthread_mutex_unlock(&state_lock);
    if (changed || now - *last_send_us >= RESEND_US) {
        send_state(&st);
        *last_send_us = now;
    }
}

static void *sender_main(void *arg)
{
    (void) arg;
    uint64_t last_send = 0;
    while (sender_run) {
        network_tick(&last_send);
        sceKernelDelayThread(SENDER_TICK_US);
    }
    return NULL;
}

void pad_wifi_submit(uint32_t buttons, uint32_t sticks, uint8_t touch_buttons, int active)
{
    if (sock < 0) return;

    pad_packet_t p;
    memset(&p, 0, sizeof(p));
    memcpy(p.magic, "AVP1", 4);
    p.buttons = active ? buttons : 0;
    p.lx = active ? (uint8_t) sticks : 128;
    p.ly = active ? (uint8_t) (sticks >> 8) : 128;
    p.rx = active ? (uint8_t) (sticks >> 16) : 128;
    p.ry = active ? (uint8_t) (sticks >> 24) : 128;
    p.touch = active ? touch_buttons : (touch_buttons & 0xC0);   /* keep only the swap options */
    p.flags = active ? 1 : 0;

    pthread_mutex_lock(&state_lock);
    if (memcmp(&p, &cur, sizeof(p))) {
        cur = p;
        cur_changed = 1;
    }
    pthread_mutex_unlock(&state_lock);

    if (!sender_run) {   /* no thread: send from here, once per frame */
        static uint64_t last_send;
        network_tick(&last_send);
    }
}

int pad_wifi_ready(void)
{
    return sock >= 0 && found && !rejected && usb_ok && now_us() - last_status_us <= STATUS_TIMEOUT_US;
}

void pad_wifi_get_status(char *out, int out_len)
{
    char pad_name_c[48], pad_ip_c[32];
    pthread_mutex_lock(&state_lock);
    snprintf(pad_name_c, sizeof(pad_name_c), "%s", pad_name);
    snprintf(pad_ip_c, sizeof(pad_ip_c), "%s", pad_ip_str);
    pthread_mutex_unlock(&state_lock);
    if (sock < 0) {
        snprintf(out, out_len, TR("Manette Wi-Fi : réseau indisponible", "Wi-Fi controller: no network"));
    } else if (!found) {
        snprintf(out, out_len, TR("Manette Wi-Fi : recherche de l'adaptateur AirVita Pad...", "Wi-Fi controller: looking for the AirVita Pad adapter..."));
    } else if (now_us() - last_status_us > STATUS_TIMEOUT_US) {
        snprintf(out, out_len, TR("Manette Wi-Fi : \"%s\" (%s) ne répond plus", "Wi-Fi controller: \"%s\" (%s) does not answer any more"), pad_name_c, pad_ip_c);
    } else if (rejected) {
        snprintf(out, out_len, TR("Manette Wi-Fi : adaptateur associé à une autre Vita (maintenir BOOT 3 s)", "Wi-Fi controller: adapter paired with another Vita (hold BOOT 3 s)"));
    } else if (!usb_ok) {
        snprintf(out, out_len, TR("Manette Wi-Fi : \"%s\" trouvé, mais pas reconnu par le Mac (USB)", "Wi-Fi controller: \"%s\" found, but not seen by the Mac (USB)"), pad_name_c);
    } else {
        snprintf(out, out_len, TR("Manette Wi-Fi : \"%s\" (%s) prêt, manette PS4 filaire sur le Mac", "Wi-Fi controller: \"%s\" (%s) ready, wired PS4 controller on the Mac"),
                 pad_name_c, pad_ip_c);
    }
}
