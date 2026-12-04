#ifndef STEAM_PANEL_DIAGNOSTIC_LOG_H
#define STEAM_PANEL_DIAGNOSTIC_LOG_H

int diagnostic_log_start(const char *path);
int diagnostic_log_stop(void);
int diagnostic_log_clear(const char *path, int keep_logging);
void diagnostic_log_event(const char *format, ...) __attribute__((format(printf, 1, 2)));

#endif
