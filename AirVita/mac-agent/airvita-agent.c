/*
 * airvita-agent - lets AirVita (PS Vita) open and quit applications on this Mac.
 *
 *   TCP 47800 : one text command per line
 *       HELLO 2 <id> <vita name>     (secure pairing, see common/avsec.h)
 *           known Vita: -> CHAL <nonce>, <- AUTH <hmac>  -> OK <mac name> | DENIED
 *           new Vita:   -> PAIR, <- KEY <key>, dialog showing the pairing code
 *                                                         -> OK <mac name> | DENIED
 *       (HELLO 1 from an older AirVita -> ERR: the key went over the network each time)
 *       LIST                         -> APP <0|1> <name> ... END
 *       OPEN <name>                  -> OK | ERR <reason>
 *       QUIT <name>                  -> OK | ERR <reason>
 *       SHOW <name>                  -> OK <detail> | ERR <reason>
 *           (window moved to the Vita screen and put in full screen)
 *       RUNNING                      -> RUN <pid> <name> ... END   (open applications)
 *       SHOWPID <pid> / QUITPID <pid>-> OK <detail> | ERR <reason>
 *       ICON <name> / ICONPID <pid>  -> PNG <bytes>, then <bytes> of PNG | ERR <reason>
 *       SUNPIN <4 digits> <name>     -> OK | ERR <reason>
 *           (the Vita's built-in Moonlight client is pairing: type its PIN into
 *            Sunshine through its web API, login in sunshine.netrc)
 *           (48x48 application icon, for the Vita list)
 *       MIRROR <0|1>                 -> OK <detail> | ERR <reason>
 *           (start / stop AirPlay screen mirroring to this Vita)
 *       AIRPLAYS                     -> DEV <on 0|1> <name> ..., END   (AirPlay screens seen by the Mac)
 *       TARGET                       -> TARGET <name>   (screen the applications go to: the Vita
 *                                       or the AirPlay screen the mirroring was moved to)
 *       AIRPLAY <name>               -> OK <detail> | ERR <reason>
 *           (mirror to that AirPlay screen instead of this Vita; its own name = back to the Vita).
 *           While mirroring goes to another screen, SHOW / SHOWPID move the
 *           applications to that screen (airplay_target.txt).
 *       SCREENS                      -> SCREEN <id> <main> <w> <h> <name> ...
 *                                       VITA <id|0> <mirrored screen|0>, CUR <choice>, END
 *       SCREEN <main|ext|sharp|id|auto> -> OK <detail> | ERR <reason>
 *           (Mac screen copied on the Vita, or ext = separate display; kept in
 *            screen.txt and applied again after each MIRROR 1; auto = let macOS choose)
 *       LANG <fr|en>                 -> OK   (language of the answers, French by default)
 *       PING                         -> PONG
 *       BYE
 *   UDP 47801 : discovery, "AIRVITA? 1" -> "AIRVITA! 1 47800 <mac name>"
 *   UDP 47820 / 47821 : virtual controller (airvita-vpad, if macOS allows it)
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
#include <strings.h>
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
#include <CoreFoundation/CoreFoundation.h>
#include <mach-o/dyld.h>
#endif

#include "airvita-window.h"
#include "avsec.h"

extern char **environ;

#define TCP_PORT     47800
#define UDP_PORT     47801
#define MAX_APPS     12
#define MAX_LINE     512
#define TOKEN_LEN    32
#define ICON_SIZE    48
#define ICON_MAX     (256 * 1024)

typedef struct {
    char name[64];       /* shown on the Vita */
    char target[512];    /* name for "open -a", or a full path to a .app */
    int is_path;
} app_t;

static char data_dir[1024];
static char apps_path[1200];
static char tokens_path[1200];
static char icons_dir[1200];
static char sunshine_netrc[1200];
static char screen_path[1200];
static char target_path[1200];   /* airplay_target.txt: AirPlay screen the mirroring was moved to */
static pthread_mutex_t target_lock = PTHREAD_MUTEX_INITIALIZER;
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

/* run argv[0] with argv, capture stdout+stderr; returns the exit status or -1.
 * lang >= 0: AIRVITA_LANG=fr (0) / en (1) for the helper messages */
static int run_capture_lang(char *const argv[], char *out, size_t out_len, int lang)
{
    char *envp_buf[256];
    char **envp = environ;
    char lang_var[] = "AIRVITA_LANG=fr";
    if (lang >= 0) {
        int k = 0;
        for (char **e = environ; *e && k < 254; e++)
            if (strncmp(*e, "AIRVITA_LANG=", 13)) envp_buf[k++] = *e;
        if (lang) memcpy(lang_var + 13, "en", 2);
        envp_buf[k++] = lang_var;
        envp_buf[k] = NULL;
        envp = envp_buf;
    }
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
    int err = posix_spawn(&pid, argv[0], &fa, NULL, argv, envp);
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

static int run_capture(char *const argv[], char *out, size_t out_len)
{
    return run_capture_lang(argv, out, out_len, -1);
}

/* language on the Mac (dialogs, apps.txt): lang.txt written by the installer
 * ("fr" / "en"), otherwise the first preferred language of macOS */
static char lang_path[1200];

static int mac_lang_en(void)
{
    char buf[16] = "";
    FILE *f = fopen(lang_path, "r");
    if (f) {
        if (!fgets(buf, sizeof(buf), f)) buf[0] = 0;
        fclose(f);
        if (!strncmp(buf, "en", 2)) return 1;
        if (!strncmp(buf, "fr", 2)) return 0;
    }
#ifdef __APPLE__
    int en = 0;
    CFArrayRef langs = CFLocaleCopyPreferredLanguages();
    if (langs) {
        if (CFArrayGetCount(langs) > 0) {
            char code[16] = "";
            CFStringRef l = CFArrayGetValueAtIndex(langs, 0);
            if (CFStringGetCString(l, code, sizeof(code), kCFStringEncodingUTF8)) en = strncmp(code, "fr", 2) != 0;
        }
        CFRelease(langs);
    }
    return en;
#else
    const char *l = getenv("LANG");
    return l && strncmp(l, "fr", 2);
#endif
}

#define TRL(en_flag, fr, en) ((en_flag) ? (en) : (fr))

static void first_line(char *s)
{
    s[strcspn(s, "\r\n")] = 0;
    trim(s);
}

static int ask_user(const char *vita_name, const char *ip, unsigned code)
{
    int en = mac_lang_en();
    const char *deny = TRL(en, "Refuser", "Deny"), *allow = TRL(en, "Autoriser", "Allow");
    char msg[400], out[256], script[400], expect[64];
    snprintf(msg, sizeof(msg),
             TRL(en, "« %s » (%s) veut ouvrir et fermer des applications sur ce Mac et s'en servir de manette.\n\n"
                     "Code d'appairage : %03u %03u\n\n"
                     "Autoriser seulement si la PS Vita affiche exactement le même code. "
                     "Seules les applications de apps.txt sont concernées.",
                     "\"%s\" (%s) wants to open and quit applications on this Mac and use it as a controller.\n\n"
                     "Pairing code: %03u %03u\n\n"
                     "Allow only if the PS Vita shows exactly the same code. "
                     "Only the applications of apps.txt are concerned."),
             vita_name, ip, code / 1000, code % 1000);
    snprintf(script, sizeof(script),
             "display dialog (item 1 of argv) buttons {\"%s\", \"%s\"} "
             "default button \"%s\" cancel button \"%s\" with title \"AirVita\" "
             "with icon caution giving up after 60", deny, allow, allow, deny);
    char *argv[] = {
        "/usr/bin/osascript",
        "-e", "on run argv",
        "-e", script,
        "-e", "end run",
        msg, NULL
    };
    run_capture(argv, out, sizeof(out));
    snprintf(expect, sizeof(expect), "button returned:%s", allow);
    return strstr(out, expect) && !strstr(out, "gave up:true");
}

/* ------------------------------------------------------------------ */
/* files                                                              */
/* ------------------------------------------------------------------ */

static const char default_apps_en[] =
    "# Applications the PS Vita can open and quit, one per line (12 at most).\n"
    "# Write the name of the .app file without \".app\" (Safari, Steam, Music, \"App Store\"...)\n"
    "# or a full path: /Applications/Games/MyGame.app\n"
    "# Changes are used right away (REFRESH on the Vita).\n"
    "Safari\n"
    "Steam\n"
    "Music\n";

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
            fputs(mac_lang_en() ? default_apps_en : default_apps, f);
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
            /* "target|name shown on the Vita" (written by the installer) */
            char label[64] = "";
            char *bar = strchr(line, '|');
            if (bar) {
                *bar = 0;
                snprintf(label, sizeof(label), "%s", bar + 1);
                trim(label);
                trim(line);
                if (!line[0]) continue;
            }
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
            if (label[0]) snprintf(a->name, sizeof(a->name), "%s", label);
            n++;
        }
        fclose(f);
    }
    pthread_mutex_unlock(&file_lock);
    return n;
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

int airvita_airplay_list_main(void)
{
    printf("DEV 1 PS Vita\nDEV 0 Salon\nOK 2\n");   /* host test only */
    return 0;
}

int airvita_displays_main(void)
{
    static int calls;   /* host test: a new display shows up on the third call */
    printf("IDS 1,9%s\nOK\n", ++calls >= 3 ? ",12" : "");
    return 0;
}

int airvita_screens_main(const char *hint)
{
    (void) hint;
    printf("SCREEN 1 1 1512 982 Écran intégré\nSCREEN 7 0 2560 1440 DELL U2723QE\nVITA 9 1\nOK 2\n");   /* host test only */
    return 0;
}

int airvita_screen_main(const char *hint, const char *choice, int wait_s)
{
    (void) hint; (void) wait_s;
    printf("# test %s\nOK test %s\n", choice, choice);
    return 0;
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

int airvita_icon_main(const char *target, int is_path, pid_t pid, int size, const char *out_path)
{
    (void) target; (void) is_path; (void) pid; (void) size; (void) out_path;
    printf("ERR ICON needs macOS\n");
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
static int run_helper(char *const argv[], const char *what, char *reply, size_t reply_len, int en)
{
    char out[8192];
    int ret = run_capture_lang(argv, out, sizeof(out), en);
    reply[0] = 0;
    char *save = NULL;
    for (char *l = strtok_r(out, "\n", &save); l; l = strtok_r(NULL, "\n", &save)) {
        trim(l);
        if (!l[0]) continue;
        logmsg("  %s: %s", what, l);
        if (!strncmp(l, "OK", 2) || !strncmp(l, "ERR", 3)) snprintf(reply, reply_len, "%s", l);
    }
    if (!reply[0]) snprintf(reply, reply_len, TRL(en, "ERR %s impossible (code %d)", "ERR %s failed (code %d)"), what, ret);
    return ret;
}

/* POST /api/pin to Sunshine (https://localhost:47990), retried while the Vita's
 * pairing request reaches Sunshine. Login: "machine localhost login .. password .."
 * in sunshine.netrc, written by the installer. Recent Sunshine wants a CSRF token. */
static const char sunpin_script[] =
    "pin=\"$1\"; name=\"$2\"; netrc=\"$3\"; base=https://localhost:47990\n"
    "if [ \"$AIRVITA_LANG\" = en ]; then\n"
    "  m_nologin=\"ERR Sunshine login unknown: enter it in the installer (Remote step), or type the code in Sunshine\"\n"
    "  m_badlogin=\"ERR Sunshine login refused (fix it in the installer)\"; m_ok=\"OK code accepted by Sunshine\"\n"
    "  m_fail=\"ERR Sunshine did not take the code: type it in Sunshine > PIN\"\n"
    "else\n"
    "  m_nologin=\"ERR identifiant Sunshine inconnu : le saisir dans l'assistant (étape À distance), ou taper le code dans Sunshine\"\n"
    "  m_badlogin=\"ERR identifiant Sunshine refusé (le corriger dans l'assistant)\"; m_ok=\"OK code accepté par Sunshine\"\n"
    "  m_fail=\"ERR Sunshine n'a pas pris le code : le taper dans Sunshine > PIN\"\n"
    "fi\n"
    "[ -f \"$netrc\" ] || { echo \"$m_nologin\"; exit 0; }\n"
    "i=0; out=\n"
    "while [ $i -lt 25 ]; do\n"
    "  tok=$(/usr/bin/curl -sk --max-time 5 --netrc-file \"$netrc\" \"$base/api/csrf-token\" 2>/dev/null"
    " | /usr/bin/sed -n 's/.*\"[A-Za-z_]*[Tt]oken\"[ ]*:[ ]*\"\\([^\"]*\\)\".*/\\1/p')\n"
    "  out=$(/usr/bin/curl -sk --max-time 5 --netrc-file \"$netrc\" -w ' HTTP%{http_code}'"
    " -H 'Content-Type: application/json' ${tok:+-H \"X-CSRF-Token: $tok\"}"
    " -X POST -d \"{\\\"pin\\\":\\\"$pin\\\",\\\"name\\\":\\\"$name\\\"}\" \"$base/api/pin\" 2>&1)\n"
    "  case \"$out\" in *HTTP401*) echo \"$m_badlogin\"; exit 0;; esac\n"
    "  case \"$out\" in *true*) echo \"$m_ok\"; exit 0;; esac\n"
    "  i=$((i+1)); sleep 1\n"
    "done\n"
    "echo \"$m_fail ($(echo \"$out\" | tr -d '\\n' | cut -c1-80))\"\n";

static int show_app(const app_t *a, const char *vita_name, char *reply, size_t reply_len, int en)
{
    char *argv[] = { self_path, "--show", (char *) a->target, a->is_path ? "1" : "0",
                     (char *) vita_name, NULL };
    return run_helper(argv, "show", reply, reply_len, en);
}

static pthread_mutex_t mirror_lock = PTHREAD_MUTEX_INITIALIZER;

static int mirror(const char *vita_name, int on, char *reply, size_t reply_len, int en)
{
    char *argv[] = { self_path, "--mirror", (char *) vita_name, on ? "1" : "0", NULL };
    /* one Control Center automation at a time */
    pthread_mutex_lock(&mirror_lock);
    int ret = run_helper(argv, "mirror", reply, reply_len, en);
    pthread_mutex_unlock(&mirror_lock);
    return ret;
}

/* ---- which Mac screen the Vita shows (screen.txt: main | ext | sharp | <display id>) ---- */

static int valid_screen_choice(const char *c)
{
    if (!strcmp(c, "main") || !strcmp(c, "ext") || !strcmp(c, "sharp")) return 1;
    if (!c[0] || strlen(c) > 10) return 0;
    for (const char *p = c; *p; p++) if (!isdigit((unsigned char) *p)) return 0;
    return strtoul(c, NULL, 10) != 0;
}

/* 1 if the user chose a screen, otherwise macOS decides */
static int load_screen_choice(char *out, size_t len)
{
    out[0] = 0;
    FILE *f = fopen(screen_path, "r");
    if (!f) return 0;
    if (!fgets(out, (int) len, f)) out[0] = 0;
    fclose(f);
    trim(out);
    if (!valid_screen_choice(out)) out[0] = 0;
    return out[0] != 0;
}

static int save_screen_choice(const char *choice)
{
    if (!choice) return unlink(screen_path) == 0 || errno == ENOENT ? 0 : -1;
    FILE *f = fopen(screen_path, "w");
    if (!f) return -1;
    fprintf(f, "%s\n", choice);
    return fclose(f);
}

/* returns the helper status (4: the Vita display is not there) */
static int apply_screen(const char *vita_name, const char *choice, int wait_s, char *reply, size_t reply_len,
                        int en)
{
    char wait[16];
    snprintf(wait, sizeof(wait), "%d", wait_s);
    char *argv[] = { self_path, "--screen", (char *) vita_name, (char *) choice, wait, NULL };
    pthread_mutex_lock(&mirror_lock);
    int ret = run_helper(argv, "screen", reply, reply_len, en);
    pthread_mutex_unlock(&mirror_lock);
    return ret;
}

/* after MIRROR 1: wait for the AirPlay display, then apply the saved choice */
static void *screen_after_mirror(void *arg)
{
    char *vita_name = arg;
    char choice[32], reply[300];
    if (load_screen_choice(choice, sizeof(choice))) {
        apply_screen(vita_name, choice, 20, reply, sizeof(reply), 0);
        logmsg("screen \"%s\" for \"%s\" after mirroring: %s", choice, vita_name, reply);
    }
    free(vita_name);
    return NULL;
}

/* polite quit of the running application (helper --quitpid), never launches it */
static int quit_app(const app_t *a, char *err, size_t err_len, int en)
{
    pid_t pids[16];
    int n = airvita_find_app_pids(a->target, a->is_path, pids, 16);
    if (n <= 0) {
        snprintf(err, err_len, TRL(en, "%s n'est pas ouverte", "%s is not open"), a->name);
        return 1;
    }
    char reply[300] = "";
    for (int i = 0; i < n; i++) {
        char pidstr[16];
        snprintf(pidstr, sizeof(pidstr), "%d", (int) pids[i]);
        char *argv[] = { self_path, "--quitpid", pidstr, NULL };
        run_helper(argv, "quitpid", reply, sizeof(reply), en);
        if (!strncmp(reply, "OK", 2)) {
            err[0] = 0;
            return 0;
        }
    }
    /* helpers of the app are not "regular" applications: keep the last reason */
    snprintf(err, err_len, "%s", !strncmp(reply, "ERR ", 4) ? reply + 4 : reply);
    return 1;
}

/* ------------------------------------------------------------------ */
/* TCP sessions                                                       */
/* ------------------------------------------------------------------ */

typedef struct {
    int fd;
    char ip[INET_ADDRSTRLEN];
    char vita_name[64];
    int en;              /* LANG en: English answers */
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

static int send_all(client_t *c, const void *data, size_t len)
{
    const char *p = data;
    while (len) {
        ssize_t r = send(c->fd, p, len, 0);
        if (r <= 0) {
            if (r < 0 && errno == EINTR) continue;
            return -1;
        }
        p += r;
        len -= (size_t) r;
    }
    return 0;
}

/* cache file name of an apps.txt entry: icons/<hash>.png */
static void icon_cache_path(const app_t *a, char *out, size_t out_len)
{
    unsigned long long h = 1469598103934665603ULL;   /* FNV-1a */
    for (const unsigned char *p = (const unsigned char *) a->target; *p; p++) {
        h ^= *p;
        h *= 1099511628211ULL;
    }
    snprintf(out, out_len, "%s/%016llx-%d.png", icons_dir, h, ICON_SIZE);
}

static void sunshine_pin(client_t *c, const char *args)
{
    char pin[8] = "", name[64] = "PS Vita", reply[300];
    int n = 0;
    while (args[n] >= '0' && args[n] <= '9' && n < 4) {
        pin[n] = args[n];
        n++;
    }
    pin[n] = 0;
    if (n != 4 || (args[4] && args[4] != ' ')) {
        send_str(c, "%s", TRL(c->en, "ERR code invalide", "ERR invalid code"));
        return;
    }
    if (args[4] == ' ') {
        /* name goes into JSON: keep plain characters only */
        size_t k = 0;
        for (const char *p = args + 5; *p && k < sizeof(name) - 1; p++)
            if (*p != '"' && *p != '\\' && (unsigned char) *p >= 0x20) name[k++] = *p;
        if (k) name[k] = 0;
    }
    char *argv[] = { "/bin/sh", "-c", (char *) sunpin_script, "sh", pin, name, sunshine_netrc, NULL };
    run_helper(argv, "sunpin", reply, sizeof(reply), c->en);
    send_str(c, "%s", reply);
}

/* make the PNG with the helper process if needed, then send "PNG <n>" + data */
static void send_icon(client_t *c, const app_t *a, pid_t pid)
{
    char path[1400], reply[300], sizestr[8], pidstr[16];
    struct stat st;
    mkdir(icons_dir, 0755);
    if (a) icon_cache_path(a, path, sizeof(path));
    else snprintf(path, sizeof(path), "%s/pid-%d.png", icons_dir, (int) pid);

    if (!a || stat(path, &st) < 0 || st.st_size <= 0) {
        snprintf(sizestr, sizeof(sizestr), "%d", ICON_SIZE);
        snprintf(pidstr, sizeof(pidstr), "%d", a ? 0 : (int) pid);
        char *argv[] = { self_path, "--icon", a ? (char *) a->target : "", a && a->is_path ? "1" : "0",
                         pidstr, sizestr, path, NULL };
        run_helper(argv, "icon", reply, sizeof(reply), c->en);
        if (strncmp(reply, "OK", 2)) {
            send_str(c, "%s", reply);
            return;
        }
    }

    FILE *f = fopen(path, "rb");
    unsigned char *data = NULL;
    long n = -1;
    if (f) {
        if (fseek(f, 0, SEEK_END) == 0) n = ftell(f);
        rewind(f);
        if (n > 0 && n <= ICON_MAX && (data = malloc(n)) && fread(data, 1, n, f) != (size_t) n) n = -1;
        fclose(f);
    }
    if (!a) unlink(path);   /* per-pid icons are not kept */
    if (!data || n <= 0 || n > ICON_MAX) {
        send_str(c, "%s", TRL(c->en, "ERR icône illisible", "ERR icon unreadable"));
    } else if (send_str(c, "PNG %ld", n) == 0) {
        send_all(c, data, (size_t) n);
    }
    free(data);
}

static void sanitize_name(char *s, size_t max)
{
    if (strlen(s) >= max) s[max - 1] = 0;
    for (char *p = s; *p; p++)
        if ((unsigned char) *p < 0x20 || *p == '"' || *p == '\\') *p = ' ';
    trim(s);
    if (!s[0]) snprintf(s, max, "PS Vita");
}

/* key of an approved Vita, found by its id (tokens.txt keeps the keys); 1 if found */
static int key_for_id(const uint8_t id[AVSEC_ID_LEN], uint8_t key[AVSEC_KEY_LEN])
{
    int found = 0;
    pthread_mutex_lock(&file_lock);
    FILE *f = fopen(tokens_path, "r");
    if (f) {
        char line[256];
        while (!found && fgets(line, sizeof(line), f)) {
            uint8_t k[AVSEC_KEY_LEN], kid[AVSEC_ID_LEN];
            if (strlen(line) < TOKEN_LEN || avsec_unhex(line, k, sizeof(k))) continue;
            avsec_id(k, kid);
            if (avsec_equal(kid, id, sizeof(kid))) {
                memcpy(key, k, sizeof(k));
                found = 1;
            }
        }
        fclose(f);
    }
    pthread_mutex_unlock(&file_lock);
    return found;
}

/* menu bar "Forget": removes a Vita (key_hex) or all of them (NULL) from tokens.txt */
static int forget_vita(const char *key_hex)
{
    int removed = 0, ret = -1;
    pthread_mutex_lock(&file_lock);
    FILE *in = fopen(tokens_path, "r");
    char tmp_path[1300];
    snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", tokens_path);
    FILE *out = fopen(tmp_path, "w");
    if (in && out) {
        char line[256];
        while (fgets(line, sizeof(line), in)) {
            if (!key_hex || !strncasecmp(line, key_hex, TOKEN_LEN)) {
                char *nl = strchr(line, '\n');
                if (nl) *nl = 0;
                logmsg("forgotten from the menu bar: %s", strlen(line) > TOKEN_LEN ? line + TOKEN_LEN + 1 : "?");
                removed++;
                continue;
            }
            fputs(line, out);
        }
    }
    if (in) fclose(in);
    if (out) {
        fclose(out);
        chmod(tmp_path, 0600);
        if (in && rename(tmp_path, tokens_path) == 0) ret = 0;
        else unlink(tmp_path);
    }
    pthread_mutex_unlock(&file_lock);
    if (ret == 0 && !removed) logmsg("forget: nothing to remove");
    return ret;
}

/* HELLO 2 <id> <name> (see the protocol at the top and common/avsec.h) */
static int handshake(client_t *c, const char *line)
{
    char name[64], id_hex[AVSEC_ID_LEN * 2 + 1], reply[160];
    uint8_t id[AVSEC_ID_LEN], key[AVSEC_KEY_LEN];

    if (!strncmp(line, "HELLO 1 ", 8)) {
        logmsg("%s: older AirVita (no secure pairing), update it", c->ip);
        send_str(c, "ERR update AirVita on the Vita");
        return -1;
    }
    if (strncmp(line, "HELLO 2 ", 8) || strlen(line) < 8 + AVSEC_ID_LEN * 2 ||
        avsec_unhex(line + 8, id, sizeof(id)) || (line[24] && line[24] != ' ')) {
        send_str(c, "ERR bad hello");
        return -1;
    }
    avsec_hex(id, sizeof(id), id_hex);
    const char *n = line + 8 + AVSEC_ID_LEN * 2;
    while (*n == ' ') n++;
    snprintf(name, sizeof(name), "%.63s", n);
    sanitize_name(name, sizeof(name));
    snprintf(c->vita_name, sizeof(c->vita_name), "%s", name);

    if (key_for_id(id, key)) {
        /* approved before: the Vita proves it has the key, which stays on the Vita */
        uint8_t nonce[AVSEC_NONCE_LEN], expect[AVSEC_AUTH_LEN], got[AVSEC_AUTH_LEN];
        char nonce_hex[AVSEC_NONCE_LEN * 2 + 1];
        arc4random_buf(nonce, sizeof(nonce));
        avsec_hex(nonce, sizeof(nonce), nonce_hex);
        if (send_str(c, "CHAL %s", nonce_hex) < 0 || recv_line(c, reply, sizeof(reply)) <= 0) return -1;
        avsec_auth(key, nonce, expect);
        if (strncmp(reply, "AUTH ", 5) || strlen(reply) < 5 + AVSEC_AUTH_LEN * 2 ||
            avsec_unhex(reply + 5, got, sizeof(got)) || !avsec_equal(expect, got, sizeof(got))) {
            logmsg("\"%s\" (%s): wrong answer to the challenge, refused", name, c->ip);
            send_str(c, "DENIED");
            return -1;
        }
        return send_str(c, "OK %s", mac_name);
    }

    /* a new Vita: it sends its key once, the user compares the code on both screens */
    if (send_str(c, "PAIR") < 0 || recv_line(c, reply, sizeof(reply)) <= 0) return -1;
    uint8_t kid[AVSEC_ID_LEN];
    if (strncmp(reply, "KEY ", 4) || strlen(reply) < 4 + TOKEN_LEN || avsec_unhex(reply + 4, key, sizeof(key))) {
        send_str(c, "ERR bad key");
        return -1;
    }
    avsec_id(key, kid);
    if (!avsec_equal(kid, id, sizeof(kid))) {
        send_str(c, "ERR bad key");
        return -1;
    }
    char key_hex[TOKEN_LEN + 1];
    avsec_hex(key, sizeof(key), key_hex);

    pthread_mutex_lock(&dialog_lock);
    int allowed = 0;
    uint8_t again[AVSEC_KEY_LEN];
    if (key_for_id(id, again)) {
        allowed = 1;   /* approved while we were waiting for the lock */
    } else if (!strcmp(id_hex, last_denied) && time(NULL) - last_denied_time < 60) {
        allowed = 0;   /* do not show the dialog again right away */
    } else {
        unsigned code = (unsigned) avsec_code(key);
        logmsg("asking the user about \"%s\" (%s), code %06u", name, c->ip, code);
        allowed = ask_user(name, c->ip, code);
        if (allowed) {
            token_add(key_hex, name, c->ip);
        } else {
            snprintf(last_denied, sizeof(last_denied), "%s", id_hex);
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
    return send_str(c, "OK %s", mac_name);
}

/* AirPlay screen the mirroring was moved to ("" = the Vita itself), kept across
 * restarts: its name, and the display id macOS gave it (0 if not seen) */
static void set_airplay_target(const char *name, unsigned display_id)
{
    pthread_mutex_lock(&target_lock);
    if (name && name[0]) {
        FILE *f = fopen(target_path, "w");
        if (f) {
            fprintf(f, "%s\n%u\n", name, display_id);
            fclose(f);
        }
    } else {
        unlink(target_path);
    }
    pthread_mutex_unlock(&target_lock);
}

/* name of the target ("" = the Vita) and its display id */
static void get_airplay_target(char *name, size_t len, unsigned *display_id)
{
    char buf[80] = "", id[32] = "";
    pthread_mutex_lock(&target_lock);
    FILE *f = fopen(target_path, "r");
    if (f) {
        if (!fgets(buf, sizeof(buf), f)) buf[0] = 0;
        if (!fgets(id, sizeof(id), f)) id[0] = 0;
        fclose(f);
    }
    pthread_mutex_unlock(&target_lock);
    trim(buf);
    snprintf(name, len, "%s", buf);
    *display_id = (unsigned) strtoul(id, NULL, 10);
}

/* screen hint for SHOW: "@<display id>:<name>" for the AirPlay screen the
 * mirroring was moved to, its name if its id is unknown, otherwise the Vita */
static void show_hint(const client_t *c, char *out, size_t len)
{
    char name[80];
    unsigned id = 0;
    get_airplay_target(name, sizeof(name), &id);
    if (!name[0]) snprintf(out, len, "%s", c->vita_name);
    else if (id) snprintf(out, len, "@%u:%.63s", id, name);
    else snprintf(out, len, "%s", name);
}

/* display ids online right now (fresh helper process), comma separated */
static void online_displays(char *out, size_t len)
{
    char buf[1024];
    char *argv[] = { self_path, "--displays", NULL };
    out[0] = 0;
    run_capture(argv, buf, sizeof(buf));
    char *l = strstr(buf, "IDS ");
    if (!l) return;
    l += 4;
    l[strcspn(l, "\r\n")] = 0;
    snprintf(out, len, "%s", l);
}

static int id_in_list(const char *list, unsigned id)
{
    char tmp[1024];
    snprintf(tmp, sizeof(tmp), "%s", list);
    char *save = NULL;
    for (char *t = strtok_r(tmp, ",", &save); t; t = strtok_r(NULL, ",", &save))
        if ((unsigned) strtoul(t, NULL, 10) == id) return 1;
    return 0;
}

/* the display that appeared since "before" (the AirPlay screen), 0 after wait_ms */
static unsigned wait_new_display(const char *before, int wait_ms)
{
    for (int t = 0; t <= wait_ms; t += 700) {
        char now[1024], tmp[1024];
        online_displays(now, sizeof(now));
        snprintf(tmp, sizeof(tmp), "%s", now);
        char *save = NULL;
        for (char *tok = strtok_r(tmp, ",", &save); tok; tok = strtok_r(NULL, ",", &save)) {
            unsigned id = (unsigned) strtoul(tok, NULL, 10);
            if (id && !id_in_list(before, id)) return id;
        }
        usleep(700 * 1000);
    }
    return 0;
}

/* AirPlay screens seen by the Mac (Control Center list), from a fresh helper */
static void send_airplays(client_t *c)
{
    char out[8192];
    char *argv[] = { self_path, "--airplay-list", NULL };
    pthread_mutex_lock(&mirror_lock);
    int ret = run_capture_lang(argv, out, sizeof(out), c->en);
    pthread_mutex_unlock(&mirror_lock);
    char *save = NULL, err[300] = "";
    int n = 0;
    for (char *l = strtok_r(out, "\n", &save); l; l = strtok_r(NULL, "\n", &save)) {
        trim(l);
        int on = 0, off = 0;
        if (sscanf(l, "DEV %d %n", &on, &off) >= 1 && off > 0 && n < 12) {
            send_str(c, "DEV %d %.63s", on ? 1 : 0, l + off);
            n++;
        } else if (!strncmp(l, "ERR", 3)) {
            snprintf(err, sizeof(err), "%.250s", l);
        } else if (l[0] == '#') {
            logmsg("  airplay: %s", l + 1);
        }
    }
    logmsg("airplay list for %s: %d screen(s), status %d", c->ip, n, ret);
    if (!n && err[0]) send_str(c, "%s", err);
    else send_str(c, "END");
}

/* mirroring goes to another AirPlay screen; the Vita's own name brings it back */
static void switch_airplay(client_t *c, const char *target)
{
    char reply[300], reply2[300], before[1024] = "";
    int back = !strcasecmp(target, c->vita_name);
    if (!back) online_displays(before, sizeof(before));
    mirror(target, 1, reply, sizeof(reply), c->en);
    logmsg("airplay to \"%s\" for %s: %s", target, c->ip, reply);
    if (strncmp(reply, "OK", 2)) {
        send_str(c, "%s", reply);
        return;
    }
    unsigned display_id = 0;
    if (!back) {
        /* the AirPlay display shows up a few seconds later: its id finds it
         * again for SHOW, whatever name macOS gives it */
        display_id = wait_new_display(before, 15000);
        logmsg("  AirPlay screen \"%s\": display %u (before: %s)", target, display_id, before);
    }
    set_airplay_target(back ? NULL : target, display_id);
    if (back) {
        /* the screen chosen on the Vita, once the AirPlay display is there */
        pthread_t t;
        char *name = strdup(c->vita_name);
        if (name && pthread_create(&t, NULL, screen_after_mirror, name) == 0) pthread_detach(t);
        else free(name);
        send_str(c, "%s", TRL(c->en, "OK recopie revenue sur la Vita", "OK mirroring back on the Vita"));
        return;
    }
    /* macOS may mirror to both: stop the Vita */
    sleep(1);
    mirror(c->vita_name, 0, reply2, sizeof(reply2), c->en);
    logmsg("  then stop \"%s\": %s", c->vita_name, reply2);
    send_str(c, TRL(c->en, "OK recopie passée sur « %.60s »", "OK mirroring moved to \"%.60s\""), target);
}

/* screen list for the Vita, from a fresh helper process */
static void send_screens(client_t *c)
{
    char out[8192], choice[32];
    char *argv[] = { self_path, "--screens", c->vita_name, NULL };
    run_capture_lang(argv, out, sizeof(out), c->en);
    char *save = NULL;
    int n = 0;
    for (char *l = strtok_r(out, "\n", &save); l; l = strtok_r(NULL, "\n", &save)) {
        trim(l);
        unsigned id = 0, a = 0;
        int main_screen = 0, w = 0, h = 0, off = 0;
        if (sscanf(l, "SCREEN %u %d %d %d %n", &id, &main_screen, &w, &h, &off) >= 4 && off > 0 && n < 8) {
            send_str(c, "SCREEN %u %d %d %d %.60s", id, main_screen, w, h, l + off);
            n++;
        } else if (sscanf(l, "VITA %u %u", &id, &a) == 2) {
            send_str(c, "VITA %u %u", id, a);
        } else if (strncmp(l, "OK", 2) && l[0]) {
            logmsg("  screens: %s", l);
        }
    }
    send_str(c, "CUR %s", load_screen_choice(choice, sizeof(choice)) ? choice : "auto");
    send_str(c, "END");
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
        } else if (!strncmp(line, "LANG ", 5)) {
            c->en = !strncmp(line + 5, "en", 2);
            send_str(c, "OK");
        } else if (!strcmp(line, "LIST")) {
            int n = load_apps(apps);
            for (int i = 0; i < n; i++) send_str(c, "APP %d %s", app_running(&apps[i]), apps[i].name);
            send_str(c, "END");
        } else if (!strncmp(line, "SHOW ", 5)) {
            int n = load_apps(apps);
            const app_t *a = find_app(apps, n, line + 5);
            char reply[300];
            if (!a) {
                send_str(c, "%s", TRL(c->en, "ERR non autorisée (absente de apps.txt)", "ERR not allowed (not in apps.txt)"));
                continue;
            }
            char where[100];
            show_hint(c, where, sizeof(where));
            show_app(a, where, reply, sizeof(reply), c->en);
            logmsg("show \"%s\" on \"%s\" for %s: %s", a->name, where, c->ip, reply);
            send_str(c, "%s", reply);
        } else if (!strcmp(line, "RUNNING")) {
            send_running(c);
        } else if (!strncmp(line, "ICON ", 5)) {
            int n = load_apps(apps);
            const app_t *a = find_app(apps, n, line + 5);
            if (a) send_icon(c, a, 0);
            else send_str(c, "%s", TRL(c->en, "ERR non autorisée (absente de apps.txt)", "ERR not allowed (not in apps.txt)"));
        } else if (!strncmp(line, "SUNPIN ", 7)) {
            logmsg("sunpin for %s", c->ip);
            sunshine_pin(c, line + 7);
        } else if (!strncmp(line, "ICONPID ", 8)) {
            int pid = atoi(line + 8);
            if (pid > 1) send_icon(c, NULL, (pid_t) pid);
            else send_str(c, "%s", TRL(c->en, "ERR pid invalide", "ERR invalid pid"));
        } else if (!strncmp(line, "SHOWPID ", 8) || !strncmp(line, "QUITPID ", 8)) {
            int show = line[0] == 'S';
            int pid = atoi(line + 8);
            char reply[300], pidstr[16];
            if (pid <= 1) {
                send_str(c, "%s", TRL(c->en, "ERR pid invalide", "ERR invalid pid"));
                continue;
            }
            snprintf(pidstr, sizeof(pidstr), "%d", pid);
            char where[100];
            show_hint(c, where, sizeof(where));
            char *argv_show[] = { self_path, "--showpid", pidstr, where, NULL };
            char *argv_quit[] = { self_path, "--quitpid", pidstr, NULL };
            run_helper(show ? argv_show : argv_quit, show ? "showpid" : "quitpid", reply, sizeof(reply), c->en);
            logmsg("%s %d for %s: %s", show ? "show" : "quit", pid, c->ip, reply);
            send_str(c, "%s", reply);
        } else if (!strncmp(line, "MIRROR ", 7)) {
            char reply[300];
            int on = atoi(line + 7) != 0;
            mirror(c->vita_name, on, reply, sizeof(reply), c->en);
            logmsg("mirror %s to \"%s\" for %s: %s", on ? "on" : "off", c->vita_name, c->ip, reply);
            send_str(c, "%s", reply);
            if (on && !strncmp(reply, "OK", 2)) {
                set_airplay_target(NULL, 0);
                /* the screen chosen on the Vita, once the AirPlay display is there */
                pthread_t t;
                char *name = strdup(c->vita_name);
                if (name && pthread_create(&t, NULL, screen_after_mirror, name) == 0) pthread_detach(t);
                else free(name);
            }
        } else if (!strcmp(line, "TARGET")) {
            char name[80];
            unsigned id = 0;
            get_airplay_target(name, sizeof(name), &id);
            send_str(c, "TARGET %.63s", name[0] ? name : c->vita_name);
        } else if (!strcmp(line, "AIRPLAYS")) {
            send_airplays(c);
        } else if (!strncmp(line, "AIRPLAY ", 8)) {
            const char *target = line + 8;
            int bad = !target[0] || strlen(target) > 63;
            for (const char *p = target; *p && !bad; p++) if ((unsigned char) *p < 32) bad = 1;
            if (bad) send_str(c, "%s", TRL(c->en, "ERR nom d'écran invalide", "ERR invalid screen name"));
            else switch_airplay(c, target);
        } else if (!strcmp(line, "SCREENS")) {
            send_screens(c);
        } else if (!strncmp(line, "SCREEN ", 7)) {
            const char *choice = line + 7;
            char reply[300];
            if (!strcmp(choice, "auto")) {
                save_screen_choice(NULL);
                logmsg("screen: macOS chooses again (for %s)", c->ip);
                send_str(c, "%s", TRL(c->en, "OK réglage de macOS (à la prochaine recopie)",
                                          "OK macOS setting (from the next mirroring)"));
                continue;
            }
            if (!valid_screen_choice(choice)) {
                send_str(c, "%s", TRL(c->en, "ERR choix d'écran invalide", "ERR invalid screen choice"));
                continue;
            }
            if (save_screen_choice(choice) < 0) logmsg("cannot write %s: %s", screen_path, strerror(errno));
            int ret = apply_screen(c->vita_name, choice, 2, reply, sizeof(reply), c->en);
            logmsg("screen \"%s\" for \"%s\" (%s): %s", choice, c->vita_name, c->ip, reply);
            if (ret == 4) send_str(c, "%s", TRL(c->en, "OK choix enregistré : appliqué au lancement de la recopie",
                                                "OK choice saved: applied when mirroring starts"));
            else send_str(c, "%s", reply);
        } else if (!strncmp(line, "OPEN ", 5) || !strncmp(line, "QUIT ", 5)) {
            int open = line[0] == 'O';
            int n = load_apps(apps);
            const app_t *a = find_app(apps, n, line + 5);
            char err[256];
            if (!a) {
                send_str(c, "%s", TRL(c->en, "ERR non autorisée (absente de apps.txt)", "ERR not allowed (not in apps.txt)"));
                logmsg("%s refused: \"%s\" is not in apps.txt", open ? "open" : "quit", line + 5);
                continue;
            }
            int ret = open ? open_app(a, err, sizeof(err)) : quit_app(a, err, sizeof(err), c->en);
            logmsg("%s \"%s\" for %s: %s%s%s", open ? "open" : "quit", a->name, c->ip,
                   ret == 0 ? "ok" : "failed", err[0] ? " - " : "", err);
            if (ret == 0) send_str(c, "OK");
            else send_str(c, "ERR %.200s", err[0] ? err : open ? TRL(c->en, "impossible d'ouvrir", "cannot open")
                                                               : TRL(c->en, "impossible de fermer", "cannot quit"));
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
/* virtual controller (AirVita Pad.app, next to this program)         */
/* ------------------------------------------------------------------ */

/* The Mac plays the part of the AirVita Pad adapter when macOS allows virtual
 * controllers (Apple's com.apple.developer.hid.virtual.device authorization).
 * It is a separate program: without that authorization macOS kills it at
 * launch, and this agent goes on (adapter only). virtualpad.txt = "off" turns it off. */
static pthread_mutex_t vpad_lock = PTHREAD_MUTEX_INITIALIZER;
static int vpad_state;   /* 0 starting, 1 running, 2 off, 3 missing, 4 not allowed by macOS, 5 given up */

static void set_vpad_state(int st)
{
    pthread_mutex_lock(&vpad_lock);
    vpad_state = st;
    pthread_mutex_unlock(&vpad_lock);
}

static void menubar_status(char *out, size_t len)
{
    int en = mac_lang_en();
    pthread_mutex_lock(&vpad_lock);
    int st = vpad_state;
    pthread_mutex_unlock(&vpad_lock);
    static const char *fr[] = { "démarrage", "prête", "désactivée", "absente",
                                "pas autorisée par macOS (adaptateur ESP32)", "arrêtée" };
    static const char *eng[] = { "starting", "ready", "turned off", "missing",
                                 "not allowed by macOS (ESP32 adapter)", "stopped" };
    if (st == 3) { if (len) out[0] = 0; return; }   /* not installed: no line in the menu */
    snprintf(out, len, "%s", (en ? eng : fr)[st >= 0 && st <= 5 ? st : 0]);
}

static void *vpad_thread(void *arg)
{
    (void) arg;
    char path[PATH_MAX], conf[1200], line[16] = "";
    snprintf(conf, sizeof(conf), "%s/virtualpad.txt", data_dir);
    FILE *f = fopen(conf, "r");
    if (f) {
        if (!fgets(line, sizeof(line), f)) line[0] = 0;
        fclose(f);
    }
    if (!strncasecmp(line, "off", 3)) {
        logmsg("virtual controller turned off (virtualpad.txt)");
        set_vpad_state(2);
        return NULL;
    }
    snprintf(path, sizeof(path), "%s", self_path);
    char *slash = strrchr(path, '/');
    if (!slash) return NULL;
    /* "AirVita Pad.app" (signed with Apple's provisioning profile), else the
     * bare program of older installs / development (SIP and AMFI off) */
    size_t room = sizeof(path) - (size_t) (slash + 1 - path);
    snprintf(slash + 1, room, "AirVita Pad.app/Contents/MacOS/airvita-vpad");
    if (access(path, X_OK) != 0)
        snprintf(slash + 1, room, "airvita-vpad");
    if (access(path, X_OK) != 0) {
        logmsg("no airvita-vpad next to the agent: controller through the AirVita Pad adapter only");
        set_vpad_state(3);
        return NULL;
    }
    for (int tries = 0; tries < 20; tries++) {
        char *argv[] = { path, mac_name, NULL };
        pid_t pid;
        time_t start = time(NULL);
        int err = posix_spawn(&pid, path, NULL, NULL, argv, environ);
        if (err) {
            logmsg("cannot start airvita-vpad: %s", strerror(err));
            set_vpad_state(5);
            return NULL;
        }
        set_vpad_state(1);
        int st = 0;
        while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
        if (WIFSIGNALED(st) && WTERMSIG(st) == SIGKILL && time(NULL) - start < 5) {
            logmsg("airvita-vpad stopped by macOS at launch (Apple authorization for virtual "
                   "controllers missing, or provisioning profile expired / not matching): "
                   "controller through the AirVita Pad adapter only");
            set_vpad_state(4);
            return NULL;
        }
        if (WIFEXITED(st) && WEXITSTATUS(st) == 3) {
            logmsg("virtual controller not allowed by macOS: controller through the AirVita Pad adapter only");
            set_vpad_state(4);
            return NULL;
        }
        if (WIFEXITED(st))
            logmsg("airvita-vpad ended (code %d), started again in 5 s", WEXITSTATUS(st));
        else
            logmsg("airvita-vpad ended (signal %d), started again in 5 s", WIFSIGNALED(st) ? WTERMSIG(st) : 0);
        set_vpad_state(0);
        sleep(5);
    }
    logmsg("airvita-vpad keeps stopping: given up");
    set_vpad_state(5);
    return NULL;
}

/* ------------------------------------------------------------------ */

int main(int argc, char **argv_main)
{
    if (argc >= 5 && !strcmp(argv_main[1], "--show"))
        return airvita_show_main(argv_main[2], atoi(argv_main[3]), argv_main[4]);
    if (argc >= 4 && !strcmp(argv_main[1], "--mirror"))
        return airvita_mirror_main(argv_main[2], atoi(argv_main[3]));
    if (argc >= 2 && !strcmp(argv_main[1], "--displays"))
        return airvita_displays_main();
    if (argc >= 2 && !strcmp(argv_main[1], "--airplay-list"))
        return airvita_airplay_list_main();
    if (argc >= 3 && !strcmp(argv_main[1], "--screens"))
        return airvita_screens_main(argv_main[2]);
    if (argc >= 5 && !strcmp(argv_main[1], "--screen"))
        return airvita_screen_main(argv_main[2], argv_main[3], atoi(argv_main[4]));
    if (argc >= 2 && !strcmp(argv_main[1], "--running"))
        return airvita_running_main();
    if (argc >= 3 && !strcmp(argv_main[1], "--quitpid"))
        return airvita_quit_pid_main((pid_t) atoi(argv_main[2]));
    if (argc >= 4 && !strcmp(argv_main[1], "--showpid"))
        return airvita_show_pid_main((pid_t) atoi(argv_main[2]), argv_main[3]);
    if (argc >= 7 && !strcmp(argv_main[1], "--icon"))
        return airvita_icon_main(argv_main[2], atoi(argv_main[3]), (pid_t) atoi(argv_main[4]),
                                 atoi(argv_main[5]), argv_main[6]);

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
    snprintf(icons_dir, sizeof(icons_dir), "%s/icons", data_dir);
    snprintf(sunshine_netrc, sizeof(sunshine_netrc), "%s/sunshine.netrc", data_dir);
    snprintf(screen_path, sizeof(screen_path), "%s/screen.txt", data_dir);
    snprintf(target_path, sizeof(target_path), "%s/airplay_target.txt", data_dir);
    snprintf(lang_path, sizeof(lang_path), "%s/lang.txt", data_dir);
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
    pthread_t vpad;
    if (pthread_create(&vpad, NULL, vpad_thread, NULL) == 0) pthread_detach(vpad);
    /* the TCP server in its own thread: the main thread runs the menu bar icon */
    pthread_t tcp;
    if (pthread_create(&tcp, NULL, tcp_thread, NULL) != 0) {
        tcp_thread(NULL);
        return 0;
    }
    pthread_detach(tcp);
    static char log_path[1200];
    snprintf(log_path, sizeof(log_path), "%s/Library/Logs/airvita-agent.log", home);
    airvita_menubar_t mb = {
        .tokens_path = tokens_path,
        .data_dir = data_dir,
        .log_path = log_path,
        .lang_en = mac_lang_en,
        .forget = forget_vita,
        .status = menubar_status,
    };
    airvita_menubar_run(&mb);   /* never returns */
    return 0;
}
