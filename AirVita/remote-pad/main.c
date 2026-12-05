/*
 * AirVita remote pad - taiHEN user plugin for Moonlight (title XYZZ00002).
 *
 * Sunshine on macOS does not create a virtual gamepad, so the buttons that
 * Moonlight sends never reach the games. This plugin runs inside Moonlight
 * and sends the Vita buttons, sticks and rear touchpad to the "AirVita Pad"
 * adapter (ESP32-S3, esp32-pad/) plugged into the Mac, which presents itself
 * to macOS as a wired DualShock 4. Same signed 40-byte packets as AirVita
 * (pad_wifi.c, protocol version 2 in common/avsec.h). The plugin never sends
 * the Vita's key: pair the adapter at home with AirVita first.
 *
 * Settings, read from ux0:data/AirVita/config.txt (written by AirVita and by
 * the installer):
 *   agent_token=<32 hex>        identifies this Vita (the adapter pairs with it)
 *   remote_pad_host=<ip|name>   home address seen from the Internet (box public
 *                               IP or a dynamic DNS name); empty = local only
 *   remote_pad_port=47820       port forwarded by the box to the adapter
 *   pad_ip=<ip>                 adapter address on the local network (optional)
 *   remote_pad=0                disables the plugin
 *   swap_l / swap_r             same options as in AirVita
 *
 * On the local network the adapter is found by broadcast ("AVPAD? 1" to UDP
 * 47821); otherwise the packets go straight to remote_pad_host:remote_pad_port
 * and the adapter answers on the same path (NAT friendly).
 * Log: ux0:data/AirVita/remote_pad.log
 *
 * No libc: only Sce* functions, the plugin lives in another program.
 *
 * Copyright (c) 2026 AirVita contributors. GPL-3.0-or-later.
 */
#include <stdint.h>
#include <stdarg.h>
#include <stddef.h>

#include <psp2/kernel/modulemgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/clib.h>
#include <psp2/io/fcntl.h>
#include <psp2/ctrl.h>
#include <psp2/touch.h>
#include <psp2/net/net.h>
#include <psp2/rtc.h>

#include "touch_map.h"
#include "avsec.h"

#define CONFIG_PATH "ux0:data/AirVita/config.txt"
#define LOG_PATH    "ux0:data/AirVita/remote_pad.log"

#define DATA_PORT       47820
#define DISCOVERY_PORT  47821

#define LOOP_US            8000      /* buttons read 125 times a second */
#define KEEPALIVE_US       50000     /* the adapter releases everything after 400 ms */
#define LAN_SEARCH_US      1500000   /* broadcast this long before trying the Internet */
#define DISCOVERY_EVERY_US 1000000
#define STATUS_TIMEOUT_US  8000000   /* no "AVPAD+" for that long: look again */
#define RESOLVE_EVERY_US   30000000

typedef avsec_pad_packet_t pad_packet_t;

/* without libc, gcc still calls memset/memcpy for zeroed arrays and struct
 * copies: provide them */
void *memset(void *s, int c, size_t n) { return sceClibMemset(s, c, n); }
void *memcpy(void *d, const void *s, size_t n) { return sceClibMemcpy(d, s, n); }

static volatile int running;
static SceUID thread_id = -1;

/* settings */
static uint8_t token[AVSEC_KEY_LEN];      /* this Vita's key */
static uint8_t key_id[AVSEC_ID_LEN];
static uint32_t session;
static int have_token;
static char remote_host[128];
static int remote_port = DATA_PORT;
static char lan_ip[32];
static int disabled;
static int pad_wifi;
static uint8_t options;

/* ------------------------------------------------------------------ */
/* small helpers                                                      */
/* ------------------------------------------------------------------ */

static uint64_t now_us(void) { return sceKernelGetProcessTimeWide(); }

static void plog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void plog(const char *fmt, ...)
{
    char line[256];
    va_list ap;
    va_start(ap, fmt);
    int n = sceClibVsnprintf(line, sizeof(line) - 2, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if (n > (int) sizeof(line) - 2) n = sizeof(line) - 2;
    line[n++] = '\n';
    SceUID fd = sceIoOpen(LOG_PATH, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND, 0666);
    if (fd < 0) return;
    sceIoWrite(fd, line, n);
    sceIoClose(fd);
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int atoi_simple(const char *s)
{
    int v = 0;
    while (*s >= '0' && *s <= '9') v = v * 10 + (*s++ - '0');
    return v;
}

static void copy_value(char *dst, int dst_len, const char *src)
{
    int i = 0;
    while (src[i] && src[i] != '\r' && src[i] != '\n' && src[i] != ' ' && i < dst_len - 1) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = 0;
}

static int starts_with(const char *s, const char *prefix)
{
    return sceClibStrncmp(s, prefix, sceClibStrnlen(prefix, 64)) == 0;
}

/* ------------------------------------------------------------------ */
/* config.txt                                                         */
/* ------------------------------------------------------------------ */

static void load_config(void)
{
    static char buf[4096];
    SceUID fd = sceIoOpen(CONFIG_PATH, SCE_O_RDONLY, 0);
    if (fd < 0) {
        plog("config.txt introuvable (%s) : lancer AirVita une fois", CONFIG_PATH);
        return;
    }
    int n = sceIoRead(fd, buf, sizeof(buf) - 1);
    sceIoClose(fd);
    if (n <= 0) return;
    buf[n] = 0;

    char *line = buf;
    while (line && *line) {
        char *next = line;
        while (*next && *next != '\n') next++;
        if (*next) *next++ = 0; else next = 0;

        if (starts_with(line, "agent_token=")) {
            const char *v = line + 12;
            have_token = 1;
            for (int i = 0; i < 16; i++) {
                int hi = hexval(v[i * 2]), lo = hi < 0 ? -1 : hexval(v[i * 2 + 1]);
                if (hi < 0 || lo < 0) {
                    have_token = 0;
                    break;
                }
                token[i] = (uint8_t) (hi << 4 | lo);
            }
        } else if (starts_with(line, "remote_pad_host=")) {
            copy_value(remote_host, sizeof(remote_host), line + 16);
        } else if (starts_with(line, "remote_pad_port=")) {
            int p = atoi_simple(line + 16);
            if (p > 0 && p < 65536) remote_port = p;
        } else if (starts_with(line, "remote_pad=")) {
            disabled = line[11] == '0';
        } else if (starts_with(line, "pad_ip=")) {
            copy_value(lan_ip, sizeof(lan_ip), line + 7);
        } else if (starts_with(line, "pad=")) {
            pad_wifi = starts_with(line + 4, "wifi");
        } else if (starts_with(line, "swap_l=")) {
            if (line[7] == '1') options |= VITA_NS_TOUCH_SWAP_LEFT;
        } else if (starts_with(line, "swap_r=")) {
            if (line[7] == '1') options |= VITA_NS_TOUCH_SWAP_RIGHT;
        }
        line = next;
    }
}

/* ------------------------------------------------------------------ */
/* network                                                            */
/* ------------------------------------------------------------------ */

static int sock = -1;

/* Moonlight initializes the network itself: just retry until it did */
static int open_socket(void)
{
    int s = sceNetSocket("airvita_remote_pad", SCE_NET_AF_INET, SCE_NET_SOCK_DGRAM, SCE_NET_IPPROTO_UDP);
    if (s < 0) return -1;
    int one = 1;
    sceNetSetsockopt(s, SCE_NET_SOL_SOCKET, SCE_NET_SO_BROADCAST, &one, sizeof(one));
    sceNetSetsockopt(s, SCE_NET_SOL_SOCKET, SCE_NET_SO_NBIO, &one, sizeof(one));
    SceNetSockaddrIn any;
    sceClibMemset(&any, 0, sizeof(any));
    any.sin_len = sizeof(any);
    any.sin_family = SCE_NET_AF_INET;
    any.sin_port = 0;
    any.sin_addr.s_addr = SCE_NET_INADDR_ANY;
    sceNetBind(s, (SceNetSockaddr *) &any, sizeof(any));
    return s;
}

static void make_addr(SceNetSockaddrIn *a, unsigned int ip_be, int port)
{
    sceClibMemset(a, 0, sizeof(*a));
    a->sin_len = sizeof(*a);
    a->sin_family = SCE_NET_AF_INET;
    a->sin_port = sceNetHtons((unsigned short) port);
    a->sin_addr.s_addr = ip_be;
}

static void ip_to_str(unsigned int ip_be, char *out, int out_len)
{
    const uint8_t *b = (const uint8_t *) &ip_be;
    sceClibSnprintf(out, out_len, "%d.%d.%d.%d", b[0], b[1], b[2], b[3]);
}

/* numeric address or DNS name; 0 on failure */
static unsigned int resolve(const char *host)
{
    SceNetInAddr addr;
    if (sceNetInetPton(SCE_NET_AF_INET, host, &addr) == 1) return addr.s_addr;
    int rid = sceNetResolverCreate("airvita_remote_pad", NULL, 0);
    if (rid < 0) {
        plog("résolveur indisponible (0x%08X)", rid);
        return 0;
    }
    int r = sceNetResolverStartNtoa(rid, host, &addr, 5 * 1000 * 1000, 2, 0);
    sceNetResolverDestroy(rid);
    if (r < 0) {
        plog("adresse « %s » introuvable (0x%08X)", host, r);
        return 0;
    }
    return addr.s_addr;
}

static void send_discovery(unsigned int ip_be)
{
    static const char probe[] = "AVPAD? 2\n";
    SceNetSockaddrIn to;
    make_addr(&to, ip_be, DISCOVERY_PORT);
    sceNetSendto(sock, probe, sizeof(probe) - 1, 0, (SceNetSockaddr *) &to, sizeof(to));
}

/* ------------------------------------------------------------------ */
/* input                                                              */
/* ------------------------------------------------------------------ */

/* rear touchpad -> ZL / ZR / L3 / R3, as in AirVita */
static uint8_t rear_touch_buttons(void)
{
    SceTouchData rear;
    sceClibMemset(&rear, 0, sizeof(rear));
    if (sceTouchPeek(SCE_TOUCH_PORT_BACK, &rear, 1) < 1) return 0;
    uint8_t b = 0;
    for (SceUInt32 i = 0; i < rear.reportNum && i < SCE_TOUCH_MAX_REPORT; i++) {
        int left = rear.report[i].x < 960;
        int top = rear.report[i].y < 500;
        if (top) b |= left ? VITA_NS_TOUCH_ZL : VITA_NS_TOUCH_ZR;
        else b |= left ? VITA_NS_TOUCH_L3 : VITA_NS_TOUCH_R3;
    }
    return b;
}

static void read_input(pad_packet_t *p)
{
    SceCtrlData pad;
    sceClibMemset(&pad, 0, sizeof(pad));
    if (sceCtrlPeekBufferPositive(0, &pad, 1) < 1) {
        pad.buttons = 0;
        pad.lx = pad.ly = pad.rx = pad.ry = 128;
    }
    p->buttons = pad.buttons;
    p->lx = pad.lx;
    p->ly = pad.ly;
    p->rx = pad.rx;
    p->ry = pad.ry;
    p->touch = rear_touch_buttons() | options;
    p->flags = 1;
}

/* ------------------------------------------------------------------ */
/* main loop                                                          */
/* ------------------------------------------------------------------ */

enum { MODE_SEARCH_LAN = 0, MODE_REMOTE, MODE_FOUND };

static int pad_thread(SceSize args, void *argp)
{
    (void) args; (void) argp;

    /* wait for Moonlight to start the network */
    while (running && (sock = open_socket()) < 0) sceKernelDelayThread(500 * 1000);
    if (!running) return sceKernelExitDeleteThread(0);
    sceTouchSetSamplingState(SCE_TOUCH_PORT_BACK, SCE_TOUCH_SAMPLING_STATE_START);
    plog("réseau prêt, recherche de l'adaptateur AirVita Pad");

    unsigned int lan_fixed = 0;
    if (lan_ip[0]) {
        SceNetInAddr a;
        if (sceNetInetPton(SCE_NET_AF_INET, lan_ip, &a) == 1) lan_fixed = a.s_addr;
    }

    int mode = MODE_SEARCH_LAN;
    uint64_t mode_since = now_us(), last_discovery = 0, last_status = 0, last_resolve = 0, last_send = 0;
    unsigned int remote_ip = 0;
    SceNetSockaddrIn target;
    sceClibMemset(&target, 0, sizeof(target));
    char where[48] = "";

    pad_packet_t p, last;
    sceClibMemset(&last, 0, sizeof(last));
    uint32_t seq = 0;
    unsigned int send_errors = 0;
    int answered = 0, silent_logged = 0;

    while (running) {
        uint64_t now = now_us();

        /* answers from the adapter */
        for (int i = 0; i < 8; i++) {
            char buf[128];
            SceNetSockaddrIn from;
            unsigned int flen = sizeof(from);
            int r = sceNetRecvfrom(sock, buf, sizeof(buf) - 1, SCE_NET_MSG_DONTWAIT, (SceNetSockaddr *) &from, &flen);
            if (r <= 0) break;
            buf[r] = 0;
            if (starts_with(buf, "AVPAD! ")) {
                /* "AVPAD! 2 <port> <paired> <name>" */
                int version = atoi_simple(buf + 7);
                const char *q = buf + 7;
                while (*q >= '0' && *q <= '9') q++;
                while (*q == ' ') q++;
                int port = atoi_simple(q);
                while (*q >= '0' && *q <= '9') q++;
                while (*q == ' ') q++;
                int paired = *q == '0' ? 0 : 1;
                if (port <= 0 || port >= 65536) continue;
                if (version < 2) {
                    if (now - last_status > 5000000)
                        plog("adaptateur avec un programme trop ancien : le mettre à jour avec l'assistant AirVita");
                    last_status = now;
                    continue;
                }
                if (!paired && now - last_status > 5000000)
                    plog("adaptateur pas encore appairé : ouvrir AirVita une fois à la maison pour l'appairer");
                if (mode != MODE_FOUND || from.sin_addr.s_addr != target.sin_addr.s_addr) {
                    ip_to_str(from.sin_addr.s_addr, where, sizeof(where));
                    plog("adaptateur trouvé sur le réseau local : %s:%d", where, port);
                }
                make_addr(&target, from.sin_addr.s_addr, port);
                mode = MODE_FOUND;
                last_status = now;
            } else if (starts_with(buf, "AVPAD+ ")) {
                if (!answered || now - last_status > STATUS_TIMEOUT_US)
                    plog("l'adaptateur répond (%s)", where);
                answered = 1;
                silent_logged = 0;
                last_status = now;
            } else if (starts_with(buf, "AVPAD- ")) {
                if (now - last_status > 5000000)
                    plog("l'adaptateur est associé à une autre Vita (maintenir BOOT 3 s sur l'ESP32)");
                last_status = now;
            }
        }

        /* where to send */
        if (mode == MODE_SEARCH_LAN) {
            if (now - last_discovery >= DISCOVERY_EVERY_US / 2) {
                last_discovery = now;
                send_discovery(lan_fixed ? lan_fixed : SCE_NET_INADDR_BROADCAST);
            }
            if (remote_host[0] && now - mode_since >= LAN_SEARCH_US) {
                mode = MODE_REMOTE;
                mode_since = now;
                last_status = now;   /* give the Internet path its chance */
                last_resolve = 0;
            }
        } else if (mode == MODE_REMOTE) {
            /* a DNS name may follow a new box address: resolve it again from time to time */
            SceNetInAddr numeric;
            int is_name = sceNetInetPton(SCE_NET_AF_INET, remote_host, &numeric) != 1;
            if (remote_ip && is_name && now - last_resolve >= RESOLVE_EVERY_US * 4) remote_ip = 0;
            if (!remote_ip && (!last_resolve || now - last_resolve >= RESOLVE_EVERY_US)) {
                last_resolve = now;
                remote_ip = resolve(remote_host);
                if (remote_ip) {
                    make_addr(&target, remote_ip, remote_port);
                    char ip[24];
                    ip_to_str(remote_ip, ip, sizeof(ip));
                    sceClibSnprintf(where, sizeof(where), "%s:%d", ip, remote_port);
                    plog("envoi par Internet vers %s (%s)", remote_host, where);
                }
            }
            /* the local network may have it after all (Moonlight at home) */
            if (now - last_discovery >= DISCOVERY_EVERY_US * 5) {
                last_discovery = now;
                send_discovery(lan_fixed ? lan_fixed : SCE_NET_INADDR_BROADCAST);
            }
        }
        if (mode == MODE_FOUND && now - last_status > STATUS_TIMEOUT_US) {
            plog("plus de réponse de l'adaptateur (%s), nouvelle recherche", where);
            mode = MODE_SEARCH_LAN;
            mode_since = now;
            answered = 0;
        } else if (mode == MODE_REMOTE && remote_ip && now - last_status > STATUS_TIMEOUT_US) {
            /* keep sending (the answers may be lost on the way back), but say it once */
            if (!silent_logged)
                plog("pas de réponse par Internet de %s : vérifier la redirection UDP %d de la box vers l'ESP32",
                     where, remote_port);
            silent_logged = 1;
            answered = 0;
        }

        /* send the controller state: on change, and every 50 ms anyway */
        int can_send = mode == MODE_FOUND || (mode == MODE_REMOTE && remote_ip);
        if (can_send) {
            sceClibMemset(&p, 0, sizeof(p));
            read_input(&p);
            int changed = p.buttons != last.buttons || p.lx != last.lx || p.ly != last.ly ||
                          p.rx != last.rx || p.ry != last.ry || p.touch != last.touch;
            if (changed || now - last_send >= KEEPALIVE_US) {
                sceClibMemcpy(p.magic, "AVP2", 4);
                p.seq = ++seq;
                p.session = session;
                sceClibMemcpy(p.id, key_id, sizeof(key_id));
                avsec_packet_sign(token, (uint8_t *) &p);
                int r = sceNetSendto(sock, &p, sizeof(p), 0, (SceNetSockaddr *) &target, sizeof(target));
                if (r != (int) sizeof(p) && send_errors++ < 5) plog("envoi impossible (0x%08X)", r);
                last = p;
                last_send = now;
            }
        }

        sceKernelDelayThread(LOOP_US);
    }

    /* leave the controller released on the Mac */
    if (sock >= 0) {
        if (target.sin_family) {
            sceClibMemset(&p, 0, sizeof(p));
            sceClibMemcpy(p.magic, "AVP2", 4);
            p.seq = ++seq;
            p.session = session;
            sceClibMemcpy(p.id, key_id, sizeof(key_id));
            p.lx = p.ly = p.rx = p.ry = 128;
            p.touch = options;
            avsec_packet_sign(token, (uint8_t *) &p);
            sceNetSendto(sock, &p, sizeof(p), 0, (SceNetSockaddr *) &target, sizeof(target));
        }
        sceNetSocketClose(sock);
        sock = -1;
    }
    return sceKernelExitDeleteThread(0);
}

/* ------------------------------------------------------------------ */

void _start() __attribute__((weak, alias("module_start")));

int module_start(SceSize argc, const void *args)
{
    (void) argc; (void) args;
    load_config();
    if (disabled) {
        plog("désactivé (remote_pad=0)");
        return SCE_KERNEL_START_NO_RESIDENT;
    }
    if (!have_token) {
        plog("pas d'identifiant (agent_token) : lancer AirVita une fois");
        return SCE_KERNEL_START_NO_RESIDENT;
    }
    if (!pad_wifi && !remote_host[0] && !lan_ip[0]) {
        plog("manette Wi-Fi non configurée (pad=wifi ou remote_pad_host) : rien à faire");
        return SCE_KERNEL_START_NO_RESIDENT;
    }
    avsec_id(token, key_id);
    /* a new session each launch (the receivers drop replayed packets) */
    SceRtcTick tick;
    sceClibMemset(&tick, 0, sizeof(tick));
    sceRtcGetCurrentTick(&tick);
    session = (uint32_t) (tick.tick ^ (tick.tick >> 32) ^ sceKernelGetProcessTimeWide()) | 1;
    plog("--- démarrage dans Moonlight%s%s", remote_host[0] ? ", adresse Internet : " : "", remote_host);

    running = 1;
    thread_id = sceKernelCreateThread("airvita_remote_pad", pad_thread, 0x10000100 + 20, 0x4000, 0, 0, NULL);
    if (thread_id < 0 || sceKernelStartThread(thread_id, 0, NULL) < 0) {
        plog("thread impossible (0x%08X)", thread_id);
        running = 0;
        return SCE_KERNEL_START_NO_RESIDENT;
    }
    return SCE_KERNEL_START_SUCCESS;
}

int module_stop(SceSize argc, const void *args)
{
    (void) argc; (void) args;
    if (running) {
        running = 0;
        SceUInt timeout = 500 * 1000;
        sceKernelWaitThreadEnd(thread_id, NULL, &timeout);
    }
    return SCE_KERNEL_STOP_SUCCESS;
}
