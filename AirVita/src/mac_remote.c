/*
 * AirVita - open / quit Mac applications from the Vita (see mac_remote.h)
 *
 * Copyright (c) 2026 AirVita contributors. GPL-3.0-or-later.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdarg.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#include <psp2/kernel/threadmgr.h>

#include "mac_remote.h"
#include "avsec.h"
#include "i18n.h"
#include "log.h"

#define CONNECT_TIMEOUT_MS   1500
#define REPLY_TIMEOUT_MS     5000
#define APPROVAL_TIMEOUT_MS  75000   /* the Mac shows a dialog the first time */
#define DISCOVERY_TIMEOUT_MS 1500
#define ICON_TIMEOUT_MS      8000    /* the Mac makes the PNG the first time */
#define ICON_SLOTS           48
#define ICON_MAX_BYTES       (128 * 1024)

enum { ICON_EMPTY = 0, ICON_PNG, ICON_TEX, ICON_NONE };

typedef struct {
    char name[64];
    int state;
    unsigned char *png;      /* ICON_PNG: received, not decoded yet */
    int png_len;
    vita2d_texture *tex;     /* ICON_TEX */
} icon_t;

static icon_t icons[ICON_SLOTS];

enum { REQ_NONE = 0, REQ_LIST, REQ_OPEN, REQ_QUIT, REQ_SHOW, REQ_DISCOVER, REQ_MIRROR,
       REQ_RUNNING, REQ_SHOWPID, REQ_QUITPID, REQ_SUNPIN, REQ_SCREENS, REQ_SCREEN, REQ_AIRPLAYS, REQ_AIRPLAY };

static SceKernelLwMutexWork lock;
static SceUID thread_id = -1;
static volatile int running;
static volatile int busy;

static int req_type;
static char req_name[64];
static int req_pid;
static volatile int list_running;   /* the page shows the open applications */

static char dev_name[64];
static char dev_token[40];
/* code shown in big while the Mac asks the user (first pairing), -1 otherwise */
static volatile int pairing_code = -1;
static char ip_override[32];
static char ip_airplay[32];
static char ip_discovered[32];
static int agent_port = MAC_REMOTE_TCP_PORT;
static volatile int show_after_open = 1;

static mac_app_t apps[MAC_REMOTE_MAX_APPS];
static int app_count;
static char status[128];
static char mac_name[64];
static char detected_name[64];
static char detected_ip[32];

static mac_airplay_t airplays[MAC_REMOTE_MAX_AIRPLAY];
static char show_target[64];   /* "" = this Vita */
static int airplay_count = -1;

static mac_screen_t screens[MAC_REMOTE_MAX_SCREENS];
static int screen_count = -1;
static char screen_choice[16] = "auto";
static unsigned int screen_shown;
static int screen_vita_on;

static void lock_acquire(void) { sceKernelLockLwMutex(&lock, 1, NULL); }
static void lock_release(void) { sceKernelUnlockLwMutex(&lock, 1); }

static void set_status(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

static void set_status(const char *fmt, ...)
{
    char tmp[128];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    lock_acquire();
    snprintf(status, sizeof(status), "%s", tmp);
    lock_release();
    LOG("mac: %s", tmp);
}

static int valid_ipv4(const char *s)
{
    unsigned a, b, c, d;
    char extra;
    if (!s || !s[0]) return 0;
    if (sscanf(s, "%u.%u.%u.%u%c", &a, &b, &c, &d, &extra) != 4) return 0;
    return a <= 255 && b <= 255 && c <= 255 && d <= 255 && a != 0 && a != 127;
}

/* ------------------------------------------------------------------ */
/* sockets                                                            */
/* ------------------------------------------------------------------ */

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

static int wait_fd(int fd, int for_write, int timeout_ms)
{
    fd_set set;
    struct timeval tv;
    FD_ZERO(&set);
    FD_SET(fd, &set);
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
    return select(fd + 1, for_write ? NULL : &set, for_write ? &set : NULL, NULL, &tv);
}

static int tcp_connect(const char *ip, int port)
{
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons(port);
    if (inet_pton(AF_INET, ip, &sa.sin_addr) != 1) return -1;

    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    set_nonblocking(fd);

    int ret = connect(fd, (struct sockaddr *) &sa, sizeof(sa));
    if (ret < 0) {
        if (errno != EINPROGRESS && errno != EWOULDBLOCK && errno != EAGAIN && errno != EALREADY) {
            close(fd);
            return -1;
        }
        if (wait_fd(fd, 1, CONNECT_TIMEOUT_MS) <= 0) {
            close(fd);
            return -1;
        }
        int err = 0;
        socklen_t len = sizeof(err);
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len) < 0 || err != 0) {
            close(fd);
            return -1;
        }
    }
    return fd;
}

typedef struct {
    int fd;
    char buf[1024];
    int len;
} conn_t;

static int send_line(conn_t *c, const char *line)
{
    char tmp[256];
    int n = snprintf(tmp, sizeof(tmp), "%s\n", line);
    if (n <= 0 || n >= (int) sizeof(tmp)) return -1;
    int off = 0;
    while (off < n) {
        int r = send(c->fd, tmp + off, n - off, 0);
        if (r > 0) {
            off += r;
        } else if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            if (wait_fd(c->fd, 1, REPLY_TIMEOUT_MS) <= 0) return -1;
        } else {
            return -1;
        }
    }
    return 0;
}

/* 1 = line read, 0 = timeout, -1 = closed/error */
static int read_line(conn_t *c, char *out, int out_len, int timeout_ms)
{
    for (;;) {
        char *nl = memchr(c->buf, '\n', c->len);
        if (nl) {
            int n = nl - c->buf;
            int copy = n < out_len - 1 ? n : out_len - 1;
            memcpy(out, c->buf, copy);
            out[copy] = 0;
            if (copy > 0 && out[copy - 1] == '\r') out[copy - 1] = 0;
            memmove(c->buf, nl + 1, c->len - n - 1);
            c->len -= n + 1;
            return 1;
        }
        if (c->len >= (int) sizeof(c->buf) - 1) c->len = 0;   /* overlong line: drop */
        int w = wait_fd(c->fd, 0, timeout_ms);
        if (w == 0) return 0;
        if (w < 0) return -1;
        int r = recv(c->fd, c->buf + c->len, sizeof(c->buf) - 1 - c->len, 0);
        if (r > 0) {
            c->len += r;
        } else if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            continue;
        } else {
            return -1;
        }
    }
}

/* exactly len bytes (binary payload after a header line); 0 = ok */
static int read_bytes(conn_t *c, unsigned char *out, int len, int timeout_ms)
{
    int got = c->len < len ? c->len : len;
    memcpy(out, c->buf, got);
    memmove(c->buf, c->buf + got, c->len - got);
    c->len -= got;
    while (got < len) {
        if (wait_fd(c->fd, 0, timeout_ms) <= 0) return -1;
        int r = recv(c->fd, out + got, len - got, 0);
        if (r > 0) got += r;
        else if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) continue;
        else return -1;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* icons                                                              */
/* ------------------------------------------------------------------ */

/* lock held */
static icon_t *icon_find(const char *name)
{
    for (int i = 0; i < ICON_SLOTS; i++)
        if (icons[i].state != ICON_EMPTY && !strcmp(icons[i].name, name)) return &icons[i];
    return NULL;
}

/* lock held */
static icon_t *icon_free_slot(void)
{
    for (int i = 0; i < ICON_SLOTS; i++)
        if (icons[i].state == ICON_EMPTY) return &icons[i];
    return NULL;
}

/* ask the agent for the icons of the list that are not known yet;
 * stops as soon as the user asks for something else */
static int fetch_icons(conn_t *c, const mac_app_t *list, int count, int open_list)
{
    char line[256];
    int fetched = 0;
    for (int i = 0; i < count && running; i++) {
        lock_acquire();
        int skip = req_type != REQ_NONE || icon_find(list[i].name) || !icon_free_slot();
        lock_release();
        if (skip) {
            if (req_type != REQ_NONE) break;
            continue;
        }
        if (open_list) snprintf(line, sizeof(line), "ICONPID %d", list[i].pid);
        else snprintf(line, sizeof(line), "ICON %.63s", list[i].name);
        if (send_line(c, line) < 0) return -1;
        if (read_line(c, line, sizeof(line), ICON_TIMEOUT_MS) <= 0) return -1;

        unsigned char *png = NULL;
        int len = 0;
        if (sscanf(line, "PNG %d", &len) == 1) {
            if (len <= 8 || len > ICON_MAX_BYTES) return -1;   /* cannot resync the stream */
            /* zero padding: the PNG decoder reads from memory without a length */
            png = calloc(1, len + 4096);
            if (!png) return -1;
            if (read_bytes(c, png, len, ICON_TIMEOUT_MS) < 0) {
                free(png);
                return -1;
            }
            if (memcmp(png, "\x89PNG\r\n\x1a\n", 8)) {
                free(png);
                png = NULL;
            }
        }
        lock_acquire();
        icon_t *slot = icon_find(list[i].name) ? NULL : icon_free_slot();
        if (slot) {
            snprintf(slot->name, sizeof(slot->name), "%.63s", list[i].name);
            slot->png = png;
            slot->png_len = png ? len : 0;
            slot->tex = NULL;
            slot->state = png ? ICON_PNG : ICON_NONE;   /* "ERR ...": the Mac has no icon */
            png = NULL;
            fetched++;
        }
        lock_release();
        free(png);
    }
    return fetched;
}

vita2d_texture *mac_remote_get_icon(const char *name)
{
    if (!running || !name || !name[0]) return NULL;
    vita2d_texture *tex = NULL;
    lock_acquire();
    icon_t *ic = icon_find(name);
    if (ic && ic->state == ICON_PNG) {
        ic->tex = vita2d_load_PNG_buffer(ic->png);
        free(ic->png);
        ic->png = NULL;
        ic->png_len = 0;
        if (ic->tex) {
            vita2d_texture_set_filters(ic->tex, SCE_GXM_TEXTURE_FILTER_LINEAR, SCE_GXM_TEXTURE_FILTER_LINEAR);
            ic->state = ICON_TEX;
        } else {
            ic->state = ICON_NONE;
            LOG("mac: bad icon PNG for \"%s\"", name);
        }
    }
    if (ic && ic->state == ICON_TEX) tex = ic->tex;
    lock_release();
    return tex;
}

void mac_remote_free_icons(void)
{
    if (!running) return;
    lock_acquire();
    for (int i = 0; i < ICON_SLOTS; i++) {
        if (icons[i].tex) vita2d_free_texture(icons[i].tex);
        free(icons[i].png);
        memset(&icons[i], 0, sizeof(icons[i]));
    }
    lock_release();
}

/* UDP broadcast "AIRVITA? 1" -> "AIRVITA! 1 <port> <name>" */
static int discover(char *ip_out, int ip_len, int *port_out, char *name_out, int name_len)
{
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return -1;
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));

    struct sockaddr_in to;
    memset(&to, 0, sizeof(to));
    to.sin_family = AF_INET;
    to.sin_port = htons(MAC_REMOTE_UDP_PORT);
    to.sin_addr.s_addr = htonl(INADDR_BROADCAST);

    const char *probe = "AIRVITA? 1\n";
    int found = -1;
    for (int attempt = 0; attempt < 2 && found < 0; attempt++) {
        if (sendto(fd, probe, strlen(probe), 0, (struct sockaddr *) &to, sizeof(to)) < 0) {
            LOG("mac: discovery sendto failed (errno %d)", errno);
            break;
        }
        while (wait_fd(fd, 0, DISCOVERY_TIMEOUT_MS / 2) > 0) {
            char buf[160];
            struct sockaddr_in from;
            socklen_t flen = sizeof(from);
            int r = recvfrom(fd, buf, sizeof(buf) - 1, 0, (struct sockaddr *) &from, &flen);
            if (r <= 0) break;
            buf[r] = 0;
            int port = 0, off = 0;
            if (sscanf(buf, "AIRVITA! 1 %d %n", &port, &off) >= 1 && port > 0 && port < 65536) {
                inet_ntop(AF_INET, &from.sin_addr, ip_out, ip_len);
                *port_out = port;
                buf[strcspn(buf, "\r\n")] = 0;
                snprintf(name_out, name_len, "%s", off > 0 ? buf + off : "Mac");
                found = 0;
                break;
            }
        }
    }
    close(fd);
    return found;
}

static int connect_agent(conn_t *c, char *ip_used, int ip_len)
{
    const char *candidates[3];
    int n = 0;
    lock_acquire();
    static char a[32], b[32], d[32];
    snprintf(a, sizeof(a), "%s", ip_override);
    snprintf(b, sizeof(b), "%s", ip_airplay);
    snprintf(d, sizeof(d), "%s", ip_discovered);
    lock_release();
    if (valid_ipv4(a)) candidates[n++] = a;
    if (valid_ipv4(b) && strcmp(b, a)) candidates[n++] = b;
    if (valid_ipv4(d) && strcmp(d, a) && strcmp(d, b)) candidates[n++] = d;

    for (int i = 0; i < n; i++) {
        set_status(TR("Connexion à %s...", "Connecting to %s..."), candidates[i]);
        c->fd = tcp_connect(candidates[i], agent_port);
        if (c->fd >= 0) {
            snprintf(ip_used, ip_len, "%s", candidates[i]);
            return 0;
        }
    }

    set_status(TR("Recherche de l'agent sur le réseau...", "Looking for the agent on the network..."));
    char ip[32], name[64];
    int port = 0;
    if (discover(ip, sizeof(ip), &port, name, sizeof(name)) == 0) {
        lock_acquire();
        snprintf(ip_discovered, sizeof(ip_discovered), "%s", ip);
        snprintf(detected_ip, sizeof(detected_ip), "%s", ip);
        snprintf(detected_name, sizeof(detected_name), "%s", name);
        agent_port = port;
        lock_release();
        c->fd = tcp_connect(ip, port);
        if (c->fd >= 0) {
            snprintf(ip_used, ip_len, "%s", ip);
            return 0;
        }
    }
    return -1;
}

/* ------------------------------------------------------------------ */
/* one request = one short TCP session                                */
/* ------------------------------------------------------------------ */

static void do_discover(void)
{
    char ip[32], name[64];
    int port = 0;
    if (discover(ip, sizeof(ip), &port, name, sizeof(name)) == 0) {
        lock_acquire();
        if (strcmp(detected_ip, ip) || strcmp(detected_name, name)) LOG("mac: agent found on \"%s\" (%s)", name, ip);
        snprintf(ip_discovered, sizeof(ip_discovered), "%s", ip);
        snprintf(detected_ip, sizeof(detected_ip), "%s", ip);
        snprintf(detected_name, sizeof(detected_name), "%s", name);
        agent_port = port;
        lock_release();
    } else {
        lock_acquire();
        detected_name[0] = detected_ip[0] = 0;
        lock_release();
    }
}

static void do_request(int type, const char *name, int pid)
{
    conn_t c;
    char ip[32], line[256];
    memset(&c, 0, sizeof(c));
    c.fd = -1;

    if (type == REQ_DISCOVER) {
        do_discover();
        return;
    }

    if (connect_agent(&c, ip, sizeof(ip)) < 0) {
        set_status(TR("Agent introuvable : lancer airvita-agent sur le Mac (voir README)", "Agent not found: start airvita-agent on the Mac (see README)"));
        return;
    }

    /* HELLO 2: the key never goes over the network once paired (avsec.h) */
    uint8_t key[AVSEC_KEY_LEN], id[AVSEC_ID_LEN];
    char id_hex[AVSEC_ID_LEN * 2 + 1];
    if (avsec_unhex(dev_token, key, sizeof(key))) {
        set_status("%s", TR("Identifiant de la Vita invalide (agent_token dans config.txt)", "Invalid Vita identifier (agent_token in config.txt)"));
        goto out;
    }
    avsec_id(key, id);
    avsec_hex(id, sizeof(id), id_hex);
    snprintf(line, sizeof(line), "HELLO 2 %s %s", id_hex, dev_name);
    if (send_line(&c, line) < 0) goto io_error;
    int r = read_line(&c, line, sizeof(line), REPLY_TIMEOUT_MS);
    if (r <= 0) goto io_error;
    if (!strncmp(line, "CHAL ", 5)) {
        /* already paired: prove we have the key */
        uint8_t nonce[AVSEC_NONCE_LEN], auth[AVSEC_AUTH_LEN];
        char auth_hex[AVSEC_AUTH_LEN * 2 + 1];
        if (strlen(line + 5) < AVSEC_NONCE_LEN * 2 || avsec_unhex(line + 5, nonce, sizeof(nonce))) {
            set_status(TR("Réponse inattendue : %.60s", "Unexpected answer: %.60s"), line);
            goto out;
        }
        avsec_auth(key, nonce, auth);
        avsec_hex(auth, sizeof(auth), auth_hex);
        snprintf(line, sizeof(line), "AUTH %s", auth_hex);
        if (send_line(&c, line) < 0) goto io_error;
        r = read_line(&c, line, sizeof(line), REPLY_TIMEOUT_MS);
    } else if (!strncmp(line, "PAIR", 4)) {
        /* first time: the key goes once, the user checks the same code on both screens */
        unsigned code = (unsigned) avsec_code(key);
        set_status(TR("Code d'appairage %03u %03u : autoriser sur le Mac seulement s'il affiche le même code",
                      "Pairing code %03u %03u: allow on the Mac only if it shows the same code"),
                   code / 1000, code % 1000);
        LOG("mac: pairing with the agent, code %06u", code);
        char key_hex[AVSEC_KEY_LEN * 2 + 1];
        avsec_hex(key, sizeof(key), key_hex);
        snprintf(line, sizeof(line), "KEY %s", key_hex);
        if (send_line(&c, line) < 0) goto io_error;
        pairing_code = (int) code;
        r = read_line(&c, line, sizeof(line), APPROVAL_TIMEOUT_MS);
        pairing_code = -1;
    } else if (!strncmp(line, "ERR", 3)) {
        set_status("%s", TR("Agent du Mac trop ancien : le mettre à jour avec l'assistant AirVita",
                            "The Mac agent is too old: update it with the AirVita installer"));
        goto out;
    }
    if (r <= 0) goto io_error;
    if (!strncmp(line, "DENIED", 6)) {
        set_status("%s", TR("Refusé sur le Mac (l'assistant AirVita gère les Vitas autorisées)",
                            "Refused on the Mac (the AirVita installer manages the allowed Vitas)"));
        goto out;
    }
    if (strncmp(line, "OK", 2)) {
        set_status(TR("Réponse inattendue : %.60s", "Unexpected answer: %.60s"), line);
        goto out;
    }
    lock_acquire();
    snprintf(mac_name, sizeof(mac_name), "%.63s", line[2] == ' ' ? line + 3 : ip);
    lock_release();

    /* the agent answers in the language of the Vita (an older agent says ERR: fine) */
    snprintf(line, sizeof(line), "LANG %s", i18n_en ? "en" : "fr");
    if (send_line(&c, line) < 0 || read_line(&c, line, sizeof(line), REPLY_TIMEOUT_MS) <= 0) goto io_error;

    /* where the applications go: this Vita, or the AirPlay screen the mirroring was moved to */
    if (send_line(&c, "TARGET") < 0 || read_line(&c, line, sizeof(line), REPLY_TIMEOUT_MS) <= 0) goto io_error;
    lock_acquire();
    if (!strncmp(line, "TARGET ", 7) && strcasecmp(line + 7, dev_name))
        snprintf(show_target, sizeof(show_target), "%.63s", line + 7);
    else
        show_target[0] = 0;
    lock_release();

    if (type == REQ_SUNPIN) {
        /* the built-in Moonlight client is pairing: let the agent type the PIN into Sunshine */
        snprintf(line, sizeof(line), "SUNPIN %s", name);
        if (send_line(&c, line) < 0) goto io_error;
        if (read_line(&c, line, sizeof(line), 60000) <= 0) goto io_error;
        LOG("mac: SUNPIN -> %s", line);
        set_status(TR("Sunshine : %.100s", "Sunshine: %.100s"), !strncmp(line, "OK", 2) && line[2] == ' ' ? line + 3 : line);
        send_line(&c, "BYE");
        goto out;
    }

    if (type == REQ_AIRPLAY) {
        set_status(TR("Recopie vers « %.60s »... (le Mac ouvre le Centre de contrôle)",
                      "Mirroring to \"%.60s\"... (the Mac opens Control Center)"), name);
        snprintf(line, sizeof(line), "AIRPLAY %s", name);
        if (send_line(&c, line) < 0) goto io_error;
        if (read_line(&c, line, sizeof(line), 75000) <= 0) goto io_error;
        LOG("mac: AIRPLAY %s -> %s", name, line);
        if (!strncmp(line, "OK", 2)) {
            lock_acquire();
            snprintf(show_target, sizeof(show_target), "%s", strcasecmp(name, dev_name) ? name : "");
            lock_release();
        }
        set_status(TR("Mac : %.100s", "Mac: %.100s"), !strncmp(line, "OK ", 3) ? line + 3 : line);
        type = REQ_AIRPLAYS;   /* then refresh the list */
    }

    if (type == REQ_AIRPLAYS) {
        if (!name[0]) set_status("%s", TR("Liste des écrans AirPlay (le Mac ouvre le Centre de contrôle)...",
                                          "AirPlay screen list (the Mac opens Control Center)..."));
        if (send_line(&c, "AIRPLAYS") < 0) goto io_error;
        mac_airplay_t list[MAC_REMOTE_MAX_AIRPLAY];
        int count = 0;
        for (;;) {
            if (read_line(&c, line, sizeof(line), 45000) <= 0) goto io_error;
            if (!strcmp(line, "END")) break;
            if (!strncmp(line, "ERR", 3)) {
                if (!strncmp(line, "ERR unknown", 11))
                    set_status(TR("Mac : %.100s (mettre à jour l'agent avec l'assistant)",
                                  "Mac: %.100s (update the agent with the installer)"), line);
                else
                    set_status(TR("Mac : %.100s", "Mac: %.100s"), line + (line[3] == ' ' ? 4 : 3));
                break;
            }
            int on = 0, off = 0;
            if (sscanf(line, "DEV %d %n", &on, &off) >= 1 && off > 0 && count < MAC_REMOTE_MAX_AIRPLAY) {
                list[count].on = on != 0;
                snprintf(list[count].name, sizeof(list[count].name), "%s", line + off);
                count++;
            }
        }
        lock_acquire();
        memcpy(airplays, list, sizeof(list[0]) * count);
        airplay_count = count;
        lock_release();
        if (!name[0] && !strncmp(line, "END", 3))
            set_status(TR("%d écran(s) AirPlay vu(s) par %s", "%d AirPlay screen(s) seen by %s"), count, mac_name);
        send_line(&c, "BYE");
        goto out;
    }

    if (type == REQ_SCREEN) {
        set_status(TR("Changement d'écran sur %s...", "Changing screen on %s..."), mac_name);
        snprintf(line, sizeof(line), "SCREEN %s", name);
        if (send_line(&c, line) < 0) goto io_error;
        if (read_line(&c, line, sizeof(line), 30000) <= 0) goto io_error;
        LOG("mac: SCREEN %s -> %s", name, line);
        if (!strncmp(line, "OK", 2)) set_status(TR("Mac : %.100s", "Mac: %.100s"), line[2] == ' ' ? line + 3 : "ok");
        else set_status(TR("Mac : %.100s", "Mac: %.100s"), line);
        type = REQ_SCREENS;   /* then refresh the list */
    }

    if (type == REQ_SCREENS) {
        if (send_line(&c, "SCREENS") < 0) goto io_error;
        mac_screen_t list[MAC_REMOTE_MAX_SCREENS];
        int count = 0, vita_on = 0;
        unsigned int shown = 0;
        char choice[16] = "auto";
        for (;;) {
            if (read_line(&c, line, sizeof(line), REPLY_TIMEOUT_MS * 2) <= 0) goto io_error;
            if (!strcmp(line, "END")) break;
            if (!strncmp(line, "ERR", 3)) {   /* older agent: no SCREENS command */
                set_status(TR("Mac : %.100s (mettre à jour l'agent avec l'assistant)", "Mac: %.100s (update the agent with the installer)"), line);
                send_line(&c, "BYE");
                goto out;
            }
            unsigned int id = 0, mirror = 0;
            int main_screen = 0, w = 0, h = 0, off = 0;
            if (sscanf(line, "SCREEN %u %d %d %d %n", &id, &main_screen, &w, &h, &off) >= 4 && off > 0) {
                if (count >= MAC_REMOTE_MAX_SCREENS) continue;
                list[count].id = id;
                list[count].main = main_screen;
                list[count].w = w;
                list[count].h = h;
                snprintf(list[count].name, sizeof(list[count].name), "%s", line + off);
                count++;
            } else if (sscanf(line, "VITA %u %u", &id, &mirror) == 2) {
                vita_on = id != 0;
                shown = mirror;
            } else if (!strncmp(line, "CUR ", 4)) {
                snprintf(choice, sizeof(choice), "%.15s", line + 4);
            }
        }
        lock_acquire();
        memcpy(screens, list, sizeof(list[0]) * count);
        screen_count = count;
        snprintf(screen_choice, sizeof(screen_choice), "%s", choice);
        screen_shown = shown;
        screen_vita_on = vita_on;
        lock_release();
        /* after SCREEN <choice> (name set), keep the answer of the Mac on screen */
        if (!name[0])
            set_status(TR("%d écran(s) sur %s%s", "%d screen(s) on %s%s"), count, mac_name,
                       vita_on ? "" : TR("  ·  sans recopie : le choix servira au prochain lancement", "  ·  not mirroring: the choice is used next time"));
        send_line(&c, "BYE");
        goto out;
    }

    if (type == REQ_MIRROR) {
        int on = name[0] == '1';
        set_status(TR("%s de la recopie sur %s...", "%s mirroring on %s..."), on ? TR("Lancement", "Starting") : TR("Arrêt", "Stopping"), mac_name);
        snprintf(line, sizeof(line), "MIRROR %d", on);
        if (send_line(&c, line) < 0) goto io_error;
        /* the Mac drives Control Center: a few seconds */
        if (read_line(&c, line, sizeof(line), 30000) <= 0) goto io_error;
        if (!strncmp(line, "OK", 2)) set_status(TR("Mac : %.100s", "Mac: %.100s"), line[2] == ' ' ? line + 3 : "ok");
        else set_status(TR("Mac : %.100s", "Mac: %.100s"), line);
        send_line(&c, "BYE");
        goto out;
    }

    if (type == REQ_OPEN || type == REQ_QUIT) {
        snprintf(line, sizeof(line), "%s %s", type == REQ_OPEN ? "OPEN" : "QUIT", name);
        if (send_line(&c, line) < 0) goto io_error;
        if (read_line(&c, line, sizeof(line), 20000) <= 0) goto io_error;
        if (!strncmp(line, "OK", 2)) {
            set_status(TR("%s : %s", "%s: %s"), name, type == REQ_OPEN ? TR("ouverture demandée", "opening") : TR("fermeture demandée", "quitting"));
        } else {
            set_status(TR("%s : %.80s", "%s: %.80s"), name, line);
        }
        if (type == REQ_QUIT || !show_after_open || strncmp(line, "OK", 2))
            sceKernelDelayThread(1500 * 1000);   /* let the app start/stop before refreshing */
    }

    if (type == REQ_SHOW || (type == REQ_OPEN && show_after_open && !strncmp(line, "OK", 2))) {
        set_status(TR("%s : placement sur l'écran de la Vita...", "%s: moving to the Vita screen..."), name);
        snprintf(line, sizeof(line), "SHOW %s", name);
        if (send_line(&c, line) < 0) goto io_error;
        /* the Mac waits up to 15 s for the app, then 45 s for its window (games) */
        if (read_line(&c, line, sizeof(line), 75000) <= 0) goto io_error;
        if (!strncmp(line, "OK", 2)) set_status(TR("%s : %.90s", "%s: %.90s"), name, line[2] == ' ' ? line + 3 : TR("affichée", "shown"));
        else set_status(TR("%s : %.90s", "%s: %.90s"), name, line);
    }

    if (type == REQ_SHOWPID || type == REQ_QUITPID) {
        int show = type == REQ_SHOWPID;
        set_status(TR("%s : %s...", "%s: %s..."), name, show ? TR("placement sur l'écran de la Vita", "moving to the Vita screen") : TR("fermeture", "quitting"));
        snprintf(line, sizeof(line), "%s %d", show ? "SHOWPID" : "QUITPID", pid);
        if (send_line(&c, line) < 0) goto io_error;
        if (read_line(&c, line, sizeof(line), 75000) <= 0) goto io_error;
        if (!strncmp(line, "OK", 2)) set_status(TR("%s : %.90s", "%s: %.90s"), name, line[2] == ' ' ? line + 3 : "ok");
        else set_status(TR("%s : %.90s", "%s: %.90s"), name, line);
    }

    /* refresh the list shown on the page */
    int open_list = list_running;
    if (send_line(&c, open_list ? "RUNNING" : "LIST") < 0) goto io_error;
    mac_app_t list[MAC_REMOTE_MAX_APPS];
    int count = 0;
    for (;;) {
        /* RUNNING starts a helper process on the Mac: allow a little longer */
        if (read_line(&c, line, sizeof(line), REPLY_TIMEOUT_MS * 2) <= 0) goto io_error;
        if (!strcmp(line, "END")) break;
        int num = 0, off = 0;
        if (count >= MAC_REMOTE_MAX_APPS) continue;
        if (!open_list && sscanf(line, "APP %d %n", &num, &off) >= 1 && off > 0) {
            snprintf(list[count].name, sizeof(list[count].name), "%s", line + off);
            list[count].running = num;
            list[count].pid = 0;
            count++;
        } else if (open_list && sscanf(line, "RUN %d %n", &num, &off) >= 1 && off > 0 && num > 1) {
            snprintf(list[count].name, sizeof(list[count].name), "%s", line + off);
            list[count].running = 1;
            list[count].pid = num;
            count++;
        }
    }
    lock_acquire();
    if (open_list == list_running) {   /* the user may have switched lists meanwhile */
        memcpy(apps, list, sizeof(list[0]) * count);
        app_count = count;
    }
    lock_release();
    if (type == REQ_LIST) {
        if (count) set_status(TR("%d application(s) sur %s", "%d application(s) on %s"), count, mac_name);
        else set_status(TR("Aucune application : éditer apps.txt sur le Mac", "No application: edit apps.txt on the Mac"));
    } else if (type == REQ_RUNNING) {
        set_status(TR("%d application(s) ouverte(s) sur %s", "%d open application(s) on %s"), count, mac_name);
    }
    /* icons last: the list is already on screen */
    if (fetch_icons(&c, list, count, open_list) < 0) {
        LOG("mac: icons interrupted (%s)", ip);
        goto out;   /* the stream may be out of sync: just close it */
    }
    send_line(&c, "BYE");
    goto out;

io_error:
    set_status(TR("Connexion perdue avec l'agent (%s)", "Connection to the agent lost (%s)"), ip);
out:
    if (c.fd >= 0) close(c.fd);
}

static int worker(SceSize args, void *argp)
{
    (void) args; (void) argp;
    while (running) {
        int type, pid;
        char name[64];
        lock_acquire();
        type = req_type;
        pid = req_pid;
        snprintf(name, sizeof(name), "%s", req_name);
        req_type = REQ_NONE;
        lock_release();
        if (type == REQ_NONE) {
            sceKernelDelayThread(20 * 1000);
            continue;
        }
        do_request(type, name, pid);
        lock_acquire();
        busy = req_type != REQ_NONE;   /* a request may have been queued meanwhile */
        lock_release();
    }
    return sceKernelExitThread(0);
}

/* ------------------------------------------------------------------ */
/* public API                                                         */
/* ------------------------------------------------------------------ */

int mac_remote_get_pairing_code(void)
{
    return pairing_code;
}

int mac_remote_init(const char *device_name, const char *token, const char *mac_ip, int port)
{
    snprintf(dev_name, sizeof(dev_name), "%s", device_name && device_name[0] ? device_name : "PS Vita");
    snprintf(dev_token, sizeof(dev_token), "%s", token ? token : "");
    snprintf(ip_override, sizeof(ip_override), "%s", mac_ip ? mac_ip : "");
    snprintf(status, sizeof(status), "%s", TR("Appuyer sur ACTUALISER", "Press REFRESH"));
    if (port > 0 && port < 65536) agent_port = port;
    /* the name goes at the end of the HELLO line: no newline */
    for (char *p = dev_name; *p; p++) if (*p == '\n' || *p == '\r') *p = ' ';

    sceKernelCreateLwMutex(&lock, "airvita_mac", 0, 0, NULL);
    running = 1;
    thread_id = sceKernelCreateThread("airvita_mac", worker, 0x10000100 + 16, 0x8000, 0, 0, NULL);
    if (thread_id < 0 || sceKernelStartThread(thread_id, 0, NULL) < 0) {
        LOG("mac: cannot start the worker thread: 0x%08X", thread_id);
        running = 0;
        sceKernelDeleteLwMutex(&lock);
        return -1;
    }
    return 0;
}

void mac_remote_fini(void)
{
    if (!running) return;
    running = 0;
    /* a pending request can wait up to a minute for the Mac dialog: in that
     * case do not block the exit, the process exit ends the thread */
    if (!busy) {
        sceKernelWaitThreadEnd(thread_id, NULL, NULL);
        sceKernelDeleteThread(thread_id);
        sceKernelDeleteLwMutex(&lock);
    }
    thread_id = -1;
}

void mac_remote_set_airplay_ip(const char *ip)
{
    if (!running || !valid_ipv4(ip)) return;
    lock_acquire();
    if (strcmp(ip_airplay, ip)) {
        snprintf(ip_airplay, sizeof(ip_airplay), "%s", ip);
        LOG("mac: AirPlay client at %s", ip);
    }
    lock_release();
}

static void request_pid(int type, const char *name, int pid)
{
    if (!running) return;
    lock_acquire();
    if (req_type != REQ_NONE) {   /* one request pending at a time */
        lock_release();
        return;
    }
    req_type = type;
    snprintf(req_name, sizeof(req_name), "%s", name ? name : "");
    req_pid = pid;
    if (type == REQ_LIST) list_running = 0;
    if (type == REQ_RUNNING) list_running = 1;
    if (type == REQ_LIST || type == REQ_RUNNING) app_count = 0;   /* do not show the other list */
    busy = 1;
    lock_release();
}

static void request(int type, const char *name) { request_pid(type, name, 0); }

int mac_remote_request_sunshine_pin(const char *pin, const char *client_name)
{
    if (!running || !pin || strlen(pin) != 4) return -1;
    lock_acquire();
    int free_slot = req_type == REQ_NONE;
    lock_release();
    if (!free_slot) return -1;
    char arg[64];
    snprintf(arg, sizeof(arg), "%s %.40s", pin, client_name ? client_name : "PS Vita");
    request(REQ_SUNPIN, arg);
    lock_acquire();
    int queued = req_type == REQ_SUNPIN;
    lock_release();
    return queued ? 0 : -1;
}

void mac_remote_request_list(void) { request(REQ_LIST, NULL); }
void mac_remote_request_open(const char *name) { request(REQ_OPEN, name); }
void mac_remote_request_quit(const char *name) { request(REQ_QUIT, name); }
void mac_remote_request_show(const char *name) { request(REQ_SHOW, name); }
void mac_remote_set_show_after_open(int enabled) { show_after_open = enabled ? 1 : 0; }
void mac_remote_request_discover(void) { request(REQ_DISCOVER, NULL); }
void mac_remote_request_running(void) { request(REQ_RUNNING, NULL); }
void mac_remote_request_show_pid(int pid, const char *name) { if (pid > 1) request_pid(REQ_SHOWPID, name, pid); }
void mac_remote_request_quit_pid(int pid, const char *name) { if (pid > 1) request_pid(REQ_QUITPID, name, pid); }
void mac_remote_request_mirror(int on) { request(REQ_MIRROR, on ? "1" : "0"); }
void mac_remote_request_screens(void) { request(REQ_SCREENS, NULL); }
void mac_remote_request_airplays(void) { request(REQ_AIRPLAYS, NULL); }

void mac_remote_request_airplay(const char *name)
{
    if (!name || !name[0]) return;
    request(REQ_AIRPLAY, name);
}

int mac_remote_get_show_target(char *out, int out_len)
{
    lock_acquire();
    int other = show_target[0] != 0;
    if (out && out_len > 0) snprintf(out, out_len, "%s", show_target);
    lock_release();
    return other;
}

int mac_remote_get_airplays(mac_airplay_t *out, int max)
{
    lock_acquire();
    int n = airplay_count < max ? airplay_count : max;
    if (out && n > 0) memcpy(out, airplays, sizeof(airplays[0]) * n);
    lock_release();
    return n;
}

void mac_remote_request_screen(const char *choice)
{
    if (!choice || !choice[0] || strlen(choice) > 15) return;
    request(REQ_SCREEN, choice);
}

int mac_remote_get_screens(mac_screen_t *out, int max, char *choice, int choice_len,
                           unsigned int *shown, int *vita_on)
{
    lock_acquire();
    int n = screen_count < max ? screen_count : max;
    if (out && n > 0) memcpy(out, screens, sizeof(screens[0]) * n);
    if (choice && choice_len > 0) snprintf(choice, choice_len, "%s", screen_choice);
    if (shown) *shown = screen_shown;
    if (vita_on) *vita_on = screen_vita_on;
    lock_release();
    return n;
}

void mac_remote_get_screen_label(char *out, int out_len)
{
    lock_acquire();
    if (screen_count < 0) {
        snprintf(out, out_len, TR("Toucher pour choisir", "Touch to choose"));
    } else if (!strcmp(screen_choice, "auto")) {
        snprintf(out, out_len, TR("Réglage du Mac", "Mac setting"));
    } else if (!strcmp(screen_choice, "ext")) {
        snprintf(out, out_len, TR("Écran séparé", "Separate display"));
    } else if (!strcmp(screen_choice, "main")) {
        snprintf(out, out_len, TR("Écran principal", "Main screen"));
    } else if (!strcmp(screen_choice, "sharp")) {
        snprintf(out, out_len, TR("Netteté maximale", "Maximum sharpness"));
    } else {
        unsigned int id = (unsigned int) strtoul(screen_choice, NULL, 10);
        snprintf(out, out_len, TR("Écran %u", "Screen %u"), id);
        for (int i = 0; i < screen_count; i++)
            if (screens[i].id == id) snprintf(out, out_len, "%s", screens[i].name);
    }
    lock_release();
}

int mac_remote_get_detected(char *name, int name_len, char *ip, int ip_len)
{
    if (!running) return 0;
    lock_acquire();
    int found = detected_ip[0] != 0;
    if (name) snprintf(name, name_len, "%s", detected_name);
    if (ip) snprintf(ip, ip_len, "%s", detected_ip);
    lock_release();
    return found;
}

int mac_remote_busy(void) { return busy; }

int mac_remote_get_apps(mac_app_t *out, int max)
{
    if (!running) return 0;
    lock_acquire();
    int n = app_count < max ? app_count : max;
    memcpy(out, apps, sizeof(apps[0]) * n);
    lock_release();
    return n;
}

void mac_remote_get_status(char *out, int out_len)
{
    if (!running) {
        snprintf(out, out_len, "Indisponible");
        return;
    }
    lock_acquire();
    snprintf(out, out_len, "%s", status);
    lock_release();
}

void mac_remote_get_mac_name(char *out, int out_len)
{
    if (!running) {
        out[0] = 0;
        return;
    }
    lock_acquire();
    snprintf(out, out_len, "%s", mac_name);
    lock_release();
}
