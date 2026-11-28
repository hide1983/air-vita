#ifndef AIRVITA_WINDOW_H
#define AIRVITA_WINDOW_H

#include <sys/types.h>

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

/* ordinary running applications, sorted by name: "RUN <pid> <name>" lines, then "OK <n>" */
#define AIRVITA_MAX_RUNNING 16
int airvita_running_main(void);
/* quit (politely) or show on the Vita screen one running application */
int airvita_quit_pid_main(pid_t pid);
int airvita_show_pid_main(pid_t pid, const char *screen_hint);

#endif
