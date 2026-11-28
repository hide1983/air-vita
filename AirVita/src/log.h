#ifndef AIRVITA_LOG_H
#define AIRVITA_LOG_H

#define AIRVITA_DATA_DIR "ux0:data/AirVita"
#define AIRVITA_LOG_PATH AIRVITA_DATA_DIR "/log.txt"

void log_init(void);
void log_close(void);
void log_write(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* last line, shown in the overlay */
void log_last_line(char *out, int out_len);

#define LOG(...) log_write(__VA_ARGS__)

#endif
