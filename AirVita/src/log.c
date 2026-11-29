/*
 * AirVita: thread-safe logging to ux0:data/AirVita/log.txt
 * Copyright (c) 2026 AirVita contributors. GPL-3.0-or-later.
 */
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <pthread.h>

#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>

#include "log.h"

static FILE *log_file;
static pthread_mutex_t log_lock = PTHREAD_MUTEX_INITIALIZER;
static char last_line[128];

void log_init(void)
{
    sceIoMkdir(AIRVITA_DATA_DIR, 0777);
    log_file = fopen(AIRVITA_LOG_PATH, "w");
}

void log_close(void)
{
    pthread_mutex_lock(&log_lock);
    if (log_file) fclose(log_file);
    log_file = NULL;
    pthread_mutex_unlock(&log_lock);
}

void log_write(const char *fmt, ...)
{
    char line[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);

    unsigned int ms = (unsigned int) (sceKernelGetProcessTimeWide() / 1000);
    pthread_mutex_lock(&log_lock);
    if (log_file) {
        fprintf(log_file, "[%7u.%03u] %s\n", ms / 1000, ms % 1000, line);
        fflush(log_file);
    }
    snprintf(last_line, sizeof(last_line), "%.127s", line);
    pthread_mutex_unlock(&log_lock);
}

void log_last_line(char *out, int out_len)
{
    pthread_mutex_lock(&log_lock);
    snprintf(out, out_len, "%s", last_line);
    pthread_mutex_unlock(&log_lock);
}
