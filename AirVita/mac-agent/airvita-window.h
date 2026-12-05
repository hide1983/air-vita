#ifndef AIRVITA_WINDOW_H
#define AIRVITA_WINDOW_H

#include <sys/types.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* helper processes: language of the messages for the Vita, AIRVITA_LANG=en|fr
 * set by the agent from the LANG command of the Vita (French by default) */
static inline int airvita_lang_en(void)
{
    const char *l = getenv("AIRVITA_LANG");
    return l && !strncmp(l, "en", 2);
}
#define TR(fr, en) (airvita_lang_en() ? (en) : (fr))

/* airvita-agent.c: pids whose executable is inside the application */
int airvita_find_app_pids(const char *target, int is_path, pid_t *out, int max);

/*
 * Run in a fresh helper process ("airvita-agent --show ..."), so that the
 * screen list and the running applications are up to date:
 * moves the main window of the application to the screen whose name
 * contains screen_hint (the AirPlay display of the Vita when it is used as
 * a separate display) and puts it in full screen.
 * Prints "# ..." diagnostic lines, then "OK <detail>" or "ERR <reason>".
 * Returns the process exit status.
 */
int airvita_show_main(const char *target, int is_path, const char *screen_hint);

/*
 * Helper process ("airvita-agent --mirror <device> <0|1>", airvita-mirror.m):
 * starts or stops AirPlay screen mirroring to <device> through Control Center.
 * Same output convention as airvita_show_main.
 */
int airvita_mirror_main(const char *device, int on);
/* "airvita-agent --airplay-list": AirPlay screens of Screen Mirroring,
 * "DEV <on 0|1> <name>" lines then "OK <n>" */
int airvita_airplay_list_main(void);

/* ordinary running applications, sorted by name: "RUN <pid> <name>" lines, then "OK <n>" */
#define AIRVITA_MAX_RUNNING 16
int airvita_running_main(void);
/* quit (politely) or show on the Vita screen one running application */
int airvita_quit_pid_main(pid_t pid);
int airvita_show_pid_main(pid_t pid, const char *screen_hint);

/*
 * "airvita-agent --icon <target> <is_path> <pid> <size> <out.png>":
 * writes the icon of the application (pid > 0: that running application,
 * otherwise target) as a size x size PNG file. Prints "OK <bytes>" or "ERR <reason>".
 */
int airvita_icon_main(const char *target, int is_path, pid_t pid, int size, const char *out_path);

/*
 * airvita-screens.m: which Mac screen the Vita shows.
 * "airvita-agent --screens <vita name>": SCREEN / VITA lines, then "OK <n>".
 * "airvita-agent --screen <vita name> <main|ext|id> <wait s>": the Vita mirrors
 * that screen (main: the main screen) or becomes a separate display (ext).
 * Exit status 4 when the Vita display is not there.
 */
int airvita_screens_main(const char *hint);
int airvita_screen_main(const char *hint, const char *choice, int wait_s);
/* display id (CGDirectDisplayID) of the Vita, 0 if absent; *mirror_of: the
 * screen in its mirror set, 0 when it is a separate display */
uint32_t airvita_vita_display(const char *hint, uint32_t *mirror_of);
/* "airvita-agent --displays": "IDS <id>,<id>,...", every online display */
int airvita_displays_main(void);

/*
 * airvita-menubar.m: icon in the menu bar (allowed Vitas, forget one, log).
 * Runs the application on the main thread and never returns.
 */
typedef struct {
    const char *tokens_path;
    const char *data_dir;
    const char *log_path;
    int (*lang_en)(void);
    /* removes a Vita from tokens.txt (key: 32 hex), or every Vita (NULL); 0 on success */
    int (*forget)(const char *key_hex);
    /* one short line about the virtual controller (airvita-vpad) */
    void (*status)(char *out, size_t len);
} airvita_menubar_t;
void airvita_menubar_run(const airvita_menubar_t *cfg);

#endif
