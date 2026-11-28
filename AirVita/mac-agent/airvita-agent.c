/*
 * airvita-agent - lets AirVita (PS Vita) open and quit applications on this Mac.
 *
 *   TCP 47800 : one text command per line
 *       HELLO 1 <token> <vita name>  -> OK <mac name> | DENIED
 *       LIST                         -> APP <0|1> <name> ... END
 *       OPEN <name>                  -> OK | ERR <reason>
 *       QUIT <name>                  -> OK | ERR <reason>
 *       SHOW <name>                  -> OK <detail> | ERR <reason>
 *           (window moved to the Vita screen and put in full screen)
 *       RUNNING                      -> RUN <pid> <name> ... END   (open applications)
 *       SHOWPID <pid> / QUITPID <pid>-> OK <detail> | ERR <reason>
 *       MIRROR <0|1>                 -> OK <detail> | ERR <reason>
 *           (start / stop AirPlay screen mirroring to this Vita)
 *       PING                         -> PONG
 *       BYE
 *   UDP 47801 : discovery, "AIRVITA? 1" -> "AIRVITA! 1 47800 <mac name>"
 *
 * Only the applications listed in
 *   ~/Library/Application Support/AirVita/apps.txt
 * can be opened or quit, and only by a Vita approved once in a dialog
 * (approved Vitas are kept in tokens.txt in the same folder).
 *
 * Build: cc -O2 -Wall -o airvita-agent airvita-agent.c   (see install.sh)
 *
 * Copyright (c) 2026 AirVita contributors. GPL-3.0-or-later.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <ctype.h>
#include <errno.h>
#include <signal.h>
#include <time.h>
#include <unistd.h>
#include <fcntl.h>
#include <pthread.h>
#include <spawn.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <limits.h>
#ifdef __APPLE__
#include <libproc.h>
#include <mach-o/dyld.h>
#endif

#include "airvita-window.h"

extern char **environ;

#define TCP_PORT     47800
#define UDP_PORT     47801
#define MAX_APPS     12
#define MAX_LINE     512
#define TOKEN_LEN    32

typedef struct {
    char name[64];       /* shown on the Vita */
    char target[512];    /* name for "open -a", or a full path to a .app */
    int is_path;
} app_t;

static char data_dir[1024];
static char apps_path[1200];
static char tokens_path[1200];
static char mac_name[128] = "Mac";
static char self_path[PATH_MAX];

static pthread_mutex_t file_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t dialog_lock = PTHREAD_MUTEX_INITIALIZER;
static char last_denied[TOKEN_LEN + 1];
static time_t last_denied_time;

static void logmsg(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void logmsg(const char *fmt, ...)
{
    char ts[32];
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", &tm);
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "[%s] ", ts);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}

static void trim(char *s)
{
    size_t n = strlen(s);
    while (n && isspace((unsigned char) s[n - 1])) s[--n] = 0;
    size_t i = 0;
    while (s[i] && isspace((unsigned char) s[i])) i++;
    if (i) memmove(s, s + i, n - i + 1);
}

/* ------------------------------------------------------------------ */
/* helper processes (open, osascript)                                 */
/* ------------------------------------------------------------------ */

/* run argv[0] with argv, capture stdout+stderr; returns the exit status or -1 */
static int run_capture(char *const argv[], char *out, size_t out_len)
{
    int pipefd[2];
    if (out && out_len) out[0] = 0;
    if (pipe(pipefd) < 0) return -1;

    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, pipefd[1], 1);
    posix_spawn_file_actions_adddup2(&fa, pipefd[1], 2);
    posix_spawn_file_actions_addclose(&fa, pipefd[0]);
    posix_spawn_file_actions_addclose(&fa, pipefd[1]);

    pid_t pid;
    int err = posix_spawn(&pid, argv[0], &fa, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    close(pipefd[1]);
    if (err) {
        close(pipefd[0]);
        return -1;
    }

    size_t used = 0;
    char buf[512];
    ssize_t r;
    while ((r = read(pipefd[0], buf, sizeof(buf))) > 0) {
        if (out && used + 1 < out_len) {
            size_t copy = (size_t) r < out_len - 1 - used ? (size_t) r : out_len - 1 - used;
            memcpy(out + used, buf, copy);
            used += copy;
            out[used] = 0;
        }
    }
    close(pipefd[0]);

    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

static void first_line(char *s)
{
    s[strcspn(s, "\r\n")] = 0;
    trim(s);
}

static int ask_user(const char *vita_name, const char *ip)
{
    char msg[400], out[256];
    snprintf(msg, sizeof(msg),
             "« %s » (%s) veut ouvrir et fermer des applications sur ce Mac.\n\n"
             "Seules les applications de apps.txt sont concernées. Autoriser cette PS Vita ?",
             vita_name, ip);
    char *argv[] = {
        "/usr/bin/osascript",
        "-e", "on run argv",
        "-e", "display dialog (item 1 of argv) buttons {\"Refuser\", \"Autoriser\"} "
              "default button \"Autoriser\" cancel button \"Refuser\" with title \"AirVita\" "
              "with icon caution giving up after 60",
        "-e", "end run",
        msg, NULL
    };
    run_capture(argv, out, sizeof(out));
    return strstr(out, "button returned:Autoriser") && !strstr(out, "gave up:true");
}

/* ------------------------------------------------------------------ */
/* files                                                              */
/* ------------------------------------------------------------------ */

static const char default_apps[] =
    "# Applications que la PS Vita peut ouvrir et fermer, une par ligne (12 au maximum).\n"
    "# Mettre le nom du fichier .app sans \".app\" (Safari, Steam, Music, \"App Store\"...)\n"
    "# ou un chemin complet : /Applications/Jeux/MonJeu.app\n"
    "# Les modifications sont prises en compte tout de suite (ACTUALISER sur la Vita).\n"
    "Safari\n"
    "Steam\n"
    "Music\n";

static void ensure_files(void)
{
    mkdir(data_dir, 0755);
    struct stat st;
    if (stat(apps_path, &st) < 0) {
        FILE *f = fopen(apps_path, "w");
        if (f) {
            fputs(default_apps, f);
            fclose(f);
            logmsg("created %s", apps_path);
        }
    }
}

static int load_apps(app_t *apps)
{
    int n = 0;
    pthread_mutex_lock(&file_lock);
    ensure_files();
    FILE *f = fopen(apps_path, "r");
    if (f) {
        char line[600];
        while (n < MAX_APPS && fgets(line, sizeof(line), f)) {
            trim(line);
            if (!line[0] || line[0] == '#') continue;
            size_t len = strlen(line);
            if (len > 4 && !strcmp(line + len - 4, ".app") && line[0] != '/') line[len - 4] = 0;
            app_t *a = &apps[n];
            memset(a, 0, sizeof(*a));
            snprintf(a->target, sizeof(a->target), "%s", line);
            a->is_path = line[0] == '/';
            if (a->is_path) {
                const char *base = strrchr(line, '/');
                base = base ? base + 1 : line;
                snprintf(a->name, sizeof(a->name), "%s", base);
                size_t bl = strlen(a->name);
                if (bl > 4 && !strcmp(a->name + bl - 4, ".app")) a->name[bl - 4] = 0;
            } else {
                snprintf(a->name, sizeof(a->name), "%s", line);
            }
            n++;
        }
        fclose(f);
    }
    pthread_mutex_unlock(&file_lock);
    return n;
}

static int token_known(const char *token)
{
    int found = 0;
    pthread_mutex_lock(&file_lock);
    FILE *f = fopen(tokens_path, "r");
    if (f) {
        char line[256];
        while (!found && fgets(line, sizeof(line), f)) {
            if (!strncmp(line, token, TOKEN_LEN) && (line[TOKEN_LEN] == ' ' || line[TOKEN_LEN] == '\n'))
                found = 1;
        }
        fclose(f);
    }
    pthread_mutex_unlock(&file_lock);
    return found;
}

static void token_add(const char *token, const char *vita_name, const char *ip)
{
    pthread_mutex_lock(&file_lock);
    FILE *f = fopen(tokens_path, "a");
    if (f) {
        fprintf(f, "%s %s (%s)\n", token, vita_name, ip);
        fclose(f);
        chmod(tokens_path, 0600);
    }
    pthread_mutex_unlock(&file_lock);
}

/* ------------------------------------------------------------------ */
/* applications                                                       */
/* ------------------------------------------------------------------ */

/* processes whose executable is <app>.app/Contents/MacOS/... */
int airvita_find_app_pids(const char *target, int is_path, pid_t *out, int max)
{
#ifdef __APPLE__
    char needle[600];
    if (is_path) snprintf(needle, sizeof(needle), "%s/Contents/MacOS/", target);
    else snprintf(needle, sizeof(needle), "/%s.app/Contents/MacOS/", target);

    int count = proc_listallpids(NULL, 0);
    if (count <= 0) return 0;
    pid_t *pids = calloc(count + 64, sizeof(pid_t));
    if (!pids) return 0;
    count = proc_listallpids(pids, (count + 64) * (int) sizeof(pid_t));
    int found = 0;
    char path[PROC_PIDPATHINFO_MAXSIZE];
    for (int i = 0; i < count && found < max; i++) {
        if (pids[i] <= 0) continue;
        if (proc_pidpath(pids[i], path, sizeof(path)) > 0 && strstr(path, needle)) out[found++] = pids[i];
    }
    free(pids);
    return found;
#else
    (void) target; (void) is_path; (void) out; (void) max;
    return 0;
#endif
}

#ifndef __APPLE__
int airvita_show_main(const char *target, int is_path, const char *screen_hint)
{
    (void) target; (void) is_path; (void) screen_hint;
    printf("ERR SHOW needs macOS\n");
    return 1;
}

int airvita_mirror_main(const char *device, int on)
{
    (void) device; (void) on;
    printf("ERR MIRROR needs macOS\n");
    return 1;
}

int airvita_running_main(void)
{
    printf("RUN 4242 Test App\nRUN 4343 Autre\nOK 2\n");   /* host test only */
    return 0;
}

int airvita_quit_pid_main(pid_t pid)
{
    printf("ERR QUITPID %d needs macOS\n", (int) pid);
    return 1;
}

int airvita_show_pid_main(pid_t pid, const char *screen_hint)
{
    (void) screen_hint;
    printf("ERR SHOWPID %d needs macOS\n", (int) pid);
    return 1;
}
#endif

static int app_running(const app_t *a)
{
    pid_t pid;
    return airvita_find_app_pids(a->target, a->is_path, &pid, 1) > 0;
}

static const app_t *find_app(const app_t *apps, int n, const char *name)
{
    for (int i = 0; i < n; i++)
        if (!strcmp(apps[i].name, name)) return &apps[i];
    return NULL;
}

static int open_app(const app_t *a, char *err, size_t err_len)
{
    char *argv[] = { "/usr/bin/open", "-a", (char *) a->target, NULL };
    int ret = run_capture(argv, err, err_len);
    first_line(err);
    return ret;
}

/* helper process (airvita-window.m, airvita-mirror.m): logs its "# ..."
 * lines and returns its last OK / ERR line */
static int run_helper(char *const argv[], const char *what, char *reply, size_t reply_len)
{
    char out[8192];
    int ret = run_capture(argv, out, sizeof(out));
    reply[0] = 0;
    char *save = NULL;
    for (char *l = strtok_r(out, "\n", &save); l; l = strtok_r(NULL, "\n", &save)) {
        trim(l);
        if (!l[0]) continue;
        logmsg("  %s: %s", what, l);
        if (!strncmp(l, "OK", 2) || !strncmp(l, "ERR", 3)) snprintf(reply, reply_len, "%s", l);
    }
    if (!reply[0]) snprintf(reply, reply_len, "ERR %s impossible (code %d)", what, ret);
    return ret;
}

static int show_app(const app_t *a, const char *vita_name, char *reply, size_t reply_len)
{
    char *argv[] = { self_path, "--show", (char *) a->target, a->is_path ? "1" : "0",
                     (char *) vita_name, NULL };
    return run_helper(argv, "show", reply, reply_len);
}

static pthread_mutex_t mirror_lock = PTHREAD_MUTEX_INITIALIZER;

static int mirror(const char *vita_name, int on, char *reply, size_t reply_len)
{
    char *argv[] = { self_path, "--mirror", (char *) vita_name, on ? "1" : "0", NULL };
    /* one Control Center automation at a time */
    pthread_mutex_lock(&mirror_lock);
    int ret = run_helper(argv, "mirror", reply, reply_len);
    pthread_mutex_unlock(&mirror_lock);
    return ret;
}

static int quit_app(const app_t *a, char *err, size_t err_len)
{
    char *argv[] = {
        "/usr/bin/osascript",
        "-e", "on run argv",
        "-e", "tell application (item 1 of argv) to quit",
        "-e", "end run",
        (char *) a->name, NULL
    };
    int ret = run_capture(argv, err, err_len);
    first_line(err);
    return ret;
}

/* ------------------------------------------------------------------ */
/* TCP sessions                                                       */
/* ------------------------------------------------------------------ */

typedef struct {
    int fd;
    char ip[INET_ADDRSTRLEN];
    char vita_name[64];
    char buf[2048];
    size_t len;
} client_t;

static int send_str(client_t *c, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static int send_str(client_t *c, const char *fmt, ...)
{
    char tmp[MAX_LINE + 8];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof(tmp) - 1, fmt, ap);
    va_end(ap);
    if (n < 0) return -1;
    if (n > (int) sizeof(tmp) - 2) n = sizeof(tmp) - 2;
    tmp[n++] = '\n';
    int off = 0;
    while (off < n) {
        ssize_t r = send(c->fd, tmp + off, n - off, 0);
        if (r <= 0) {
            if (r < 0 && errno == EINTR) continue;
            return -1;
        }
        off += r;
    }
    return 0;
}

static int recv_line(client_t *c, char *out, size_t out_len)
{
    for (;;) {
        char *nl = memchr(c->buf, '\n', c->len);
        if (nl) {
            size_t n = nl - c->buf;
            size_t copy = n < out_len - 1 ? n : out_len - 1;
            memcpy(out, c->buf, copy);
            out[copy] = 0;
            if (copy && out[copy - 1] == '\r') out[copy - 1] = 0;
            memmove(c->buf, nl + 1, c->len - n - 1);
            c->len -= n + 1;
            return 1;
        }
        if (c->len >= sizeof(c->buf) - 1) return -1;   /* line too long */
        ssize_t r = recv(c->fd, c->buf + c->len, sizeof(c->buf) - 1 - c->len, 0);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return -1;
        c->len += r;
    }
}

static int token_valid(const char *t)
{
    for (int i = 0; i < TOKEN_LEN; i++)
        if (!isxdigit((unsigned char) t[i])) return 0;
    return t[TOKEN_LEN] == 0 || t[TOKEN_LEN] == ' ';
}

static void sanitize_name(char *s, size_t max)
{
    if (strlen(s) >= max) s[max - 1] = 0;
    for (char *p = s; *p; p++)
        if ((unsigned char) *p < 0x20 || *p == '"' || *p == '\\') *p = ' ';
    trim(s);
    if (!s[0]) snprintf(s, max, "PS Vita");
}

/* HELLO 1 <token> <name> */
static int handshake(client_t *c, const char *line)
{
    char token[TOKEN_LEN + 1], name[64];
    if (strncmp(line, "HELLO 1 ", 8) || strlen(line) < 8 + TOKEN_LEN || !token_valid(line + 8)) {
        send_str(c, "ERR bad hello");
        return -1;
    }
    memcpy(token, line + 8, TOKEN_LEN);
    token[TOKEN_LEN] = 0;
    const char *n = line + 8 + TOKEN_LEN;
    while (*n == ' ') n++;
    snprintf(name, sizeof(name), "%.63s", n);
    sanitize_name(name, sizeof(name));
    snprintf(c->vita_name, sizeof(c->vita_name), "%s", name);

    if (!token_known(token)) {
        pthread_mutex_lock(&dialog_lock);
        int allowed = 0;
        if (token_known(token)) {
            allowed = 1;   /* approved while we were waiting for the lock */
        } else if (!strcmp(token, last_denied) && time(NULL) - last_denied_time < 60) {
            allowed = 0;   /* do not show the dialog again right away */
        } else {
            logmsg("asking the user about \"%s\" (%s)", name, c->ip);
            allowed = ask_user(name, c->ip);
            if (allowed) {
                token_add(token, name, c->ip);
            } else {
                snprintf(last_denied, sizeof(last_denied), "%s", token);
                last_denied_time = time(NULL);
            }
        }
        pthread_mutex_unlock(&dialog_lock);
        if (!allowed) {
            logmsg("\"%s\" (%s) refused", name, c->ip);
            send_str(c, "DENIED");
            return -1;
        }
        logmsg("\"%s\" (%s) approved", name, c->ip);
    }
    return send_str(c, "OK %s", mac_name);
}

/* open applications, from a fresh helper process */
static void send_running(client_t *c)
{
    char out[8192];
    char *argv[] = { self_path, "--running", NULL };
    run_capture(argv, out, sizeof(out));
    char *save = NULL;
    int n = 0;
    for (char *l = strtok_r(out, "\n", &save); l; l = strtok_r(NULL, "\n", &save)) {
        int pid = 0, off = 0;
        if (sscanf(l, "RUN %d %n", &pid, &off) >= 1 && pid > 1 && off > 0 && n < AIRVITA_MAX_RUNNING) {
            send_str(c, "RUN %d %.60s", pid, l + off);
            n++;
        } else if (strncmp(l, "OK", 2)) {
            logmsg("  running: %s", l);
        }
    }
    send_str(c, "END");
}

static void *client_thread(void *arg)
{
    client_t *c = arg;
    char line[MAX_LINE];
    app_t apps[MAX_APPS];

    if (recv_line(c, line, sizeof(line)) <= 0 || handshake(c, line) < 0) goto done;

    while (recv_line(c, line, sizeof(line)) > 0) {
        if (!strcmp(line, "BYE")) break;
        if (!strcmp(line, "PING")) {
            send_str(c, "PONG");
        } else if (!strcmp(line, "LIST")) {
            int n = load_apps(apps);
            for (int i = 0; i < n; i++) send_str(c, "APP %d %s", app_running(&apps[i]), apps[i].name);
            send_str(c, "END");
        } else if (!strncmp(line, "SHOW ", 5)) {
            int n = load_apps(apps);
            const app_t *a = find_app(apps, n, line + 5);
            char reply[300];
            if (!a) {
                send_str(c, "ERR non autorisée (absente de apps.txt)");
                continue;
            }
            show_app(a, c->vita_name, reply, sizeof(reply));
            logmsg("show \"%s\" on \"%s\" for %s: %s", a->name, c->vita_name, c->ip, reply);
            send_str(c, "%s", reply);
        } else if (!strcmp(line, "RUNNING")) {
            send_running(c);
        } else if (!strncmp(line, "SHOWPID ", 8) || !strncmp(line, "QUITPID ", 8)) {
            int show = line[0] == 'S';
            int pid = atoi(line + 8);
            char reply[300], pidstr[16];
            if (pid <= 1) {
                send_str(c, "ERR pid invalide");
                continue;
            }
            snprintf(pidstr, sizeof(pidstr), "%d", pid);
            char *argv_show[] = { self_path, "--showpid", pidstr, c->vita_name, NULL };
            char *argv_quit[] = { self_path, "--quitpid", pidstr, NULL };
            run_helper(show ? argv_show : argv_quit, show ? "showpid" : "quitpid", reply, sizeof(reply));
            logmsg("%s %d for %s: %s", show ? "show" : "quit", pid, c->ip, reply);
            send_str(c, "%s", reply);
        } else if (!strncmp(line, "MIRROR ", 7)) {
            char reply[300];
            int on = atoi(line + 7) != 0;
            mirror(c->vita_name, on, reply, sizeof(reply));
            logmsg("mirror %s to \"%s\" for %s: %s", on ? "on" : "off", c->vita_name, c->ip, reply);
            send_str(c, "%s", reply);
        } else if (!strncmp(line, "OPEN ", 5) || !strncmp(line, "QUIT ", 5)) {
            int open = line[0] == 'O';
            int n = load_apps(apps);
            const app_t *a = find_app(apps, n, line + 5);
            char err[256];
            if (!a) {
                send_str(c, "ERR non autorisée (absente de apps.txt)");
                logmsg("%s refused: \"%s\" is not in apps.txt", open ? "open" : "quit", line + 5);
                continue;
            }
            int ret = open ? open_app(a, err, sizeof(err)) : quit_app(a, err, sizeof(err));
            logmsg("%s \"%s\" for %s: %s%s%s", open ? "open" : "quit", a->name, c->ip,
                   ret == 0 ? "ok" : "failed", err[0] ? " - " : "", err);
            if (ret == 0) send_str(c, "OK");
            else send_str(c, "ERR %.200s", err[0] ? err : (open ? "impossible d'ouvrir" : "impossible de fermer"));
        } else {
            send_str(c, "ERR unknown command");
        }
    }
done:
    close(c->fd);
    free(c);
    return NULL;
}

static void *tcp_thread(void *arg)
{
    (void) arg;
    int s = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons(TCP_PORT);
    sa.sin_addr.s_addr = htonl(INADDR_ANY);
    if (s < 0 || bind(s, (struct sockaddr *) &sa, sizeof(sa)) < 0 || listen(s, 8) < 0) {
        logmsg("cannot listen on TCP %d: %s", TCP_PORT, strerror(errno));
        exit(1);
    }
    logmsg("listening on TCP %d", TCP_PORT);
    for (;;) {
        struct sockaddr_in from;
        socklen_t flen = sizeof(from);
        int fd = accept(s, (struct sockaddr *) &from, &flen);
        if (fd < 0) {
            if (errno != EINTR) logmsg("accept: %s", strerror(errno));
            continue;
        }
#ifdef SO_NOSIGPIPE
        setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
        /* a client that goes silent must not keep a thread forever */
        struct timeval tv = { 120, 0 };
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

        client_t *c = calloc(1, sizeof(*c));
        if (!c) {
            close(fd);
            continue;
        }
        c->fd = fd;
        inet_ntop(AF_INET, &from.sin_addr, c->ip, sizeof(c->ip));
        pthread_t th;
        if (pthread_create(&th, NULL, client_thread, c) != 0) {
            close(fd);
            free(c);
            continue;
        }
        pthread_detach(th);
    }
    return NULL;
}

/* ------------------------------------------------------------------ */
/* UDP discovery                                                      */
/* ------------------------------------------------------------------ */

static void *udp_thread(void *arg)
{
    (void) arg;
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons(UDP_PORT);
    sa.sin_addr.s_addr = htonl(INADDR_ANY);
    if (s < 0 || bind(s, (struct sockaddr *) &sa, sizeof(sa)) < 0) {
        logmsg("cannot listen on UDP %d: %s (discovery disabled)", UDP_PORT, strerror(errno));
        return NULL;
    }
    logmsg("discovery on UDP %d", UDP_PORT);
    for (;;) {
        char buf[128];
        struct sockaddr_in from;
        socklen_t flen = sizeof(from);
        ssize_t r = recvfrom(s, buf, sizeof(buf) - 1, 0, (struct sockaddr *) &from, &flen);
        if (r <= 0) continue;
        buf[r] = 0;
        if (strncmp(buf, "AIRVITA? 1", 10)) continue;
        char reply[200];
        int n = snprintf(reply, sizeof(reply), "AIRVITA! 1 %d %s\n", TCP_PORT, mac_name);
        sendto(s, reply, n, 0, (struct sockaddr *) &from, flen);
    }
    return NULL;
}

/* ------------------------------------------------------------------ */

int main(int argc, char **argv_main)
{
    if (argc >= 5 && !strcmp(argv_main[1], "--show"))
        return airvita_show_main(argv_main[2], atoi(argv_main[3]), argv_main[4]);
    if (argc >= 4 && !strcmp(argv_main[1], "--mirror"))
        return airvita_mirror_main(argv_main[2], atoi(argv_main[3]));
    if (argc >= 2 && !strcmp(argv_main[1], "--running"))
        return airvita_running_main();
    if (argc >= 3 && !strcmp(argv_main[1], "--quitpid"))
        return airvita_quit_pid_main((pid_t) atoi(argv_main[2]));
    if (argc >= 4 && !strcmp(argv_main[1], "--showpid"))
        return airvita_show_pid_main((pid_t) atoi(argv_main[2]), argv_main[3]);

    signal(SIGPIPE, SIG_IGN);
    setvbuf(stderr, NULL, _IOLBF, 0);

    /* own path, to start the --show helper */
#ifdef __APPLE__
    char exe[PATH_MAX];
    uint32_t exe_len = sizeof(exe);
    if (_NSGetExecutablePath(exe, &exe_len) != 0 || !realpath(exe, self_path))
        snprintf(self_path, sizeof(self_path), "%s", argv_main[0]);
#else
    if (!realpath("/proc/self/exe", self_path)) snprintf(self_path, sizeof(self_path), "%s", argv_main[0]);
#endif

    const char *home = getenv("HOME");
    if (!home) {
        fprintf(stderr, "HOME is not set\n");
        return 1;
    }
    snprintf(data_dir, sizeof(data_dir), "%s/Library/Application Support/AirVita", home);
    snprintf(apps_path, sizeof(apps_path), "%s/apps.txt", data_dir);
    snprintf(tokens_path, sizeof(tokens_path), "%s/tokens.txt", data_dir);
    ensure_files();

    char out[128];
    char *argv[] = { "/usr/sbin/scutil", "--get", "ComputerName", NULL };
    if (run_capture(argv, out, sizeof(out)) == 0) {
        first_line(out);
        if (out[0]) snprintf(mac_name, sizeof(mac_name), "%s", out);
    } else {
        gethostname(mac_name, sizeof(mac_name) - 1);
    }
    for (char *p = mac_name; *p; p++) if (*p == '\n' || *p == '\r') *p = ' ';
    logmsg("airvita-agent started on \"%s\", files in %s", mac_name, data_dir);

    pthread_t udp;
    pthread_create(&udp, NULL, udp_thread, NULL);
    tcp_thread(NULL);
    return 0;
}
