#ifndef GR_LOG_H
#define GR_LOG_H

#include <stdarg.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    GR_LOG_DEBUG = 0,
    GR_LOG_INFO  = 1,
    GR_LOG_WARN  = 2,
    GR_LOG_ERROR = 3,
};

/* Initialize file logging at log_file_path (e.g. <externalFilesDir>/gravityport.log).
 * Safe to call gr_log() before gr_log_init(); logcat still receives messages. */
void gr_log_init(const char *log_file_path);

/* Log formatted line to both logcat (tag "GravityPort") and log file with flush. */
void gr_log(int level, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void gr_log_v(int level, const char *fmt, va_list ap);
void gr_log_line(int level, const char *line);

/* Flush buffered output and fsync the log file to disk. */
void gr_log_flush(void);

/* Path to the active log file, or "" if file logging is not initialized. */
const char *gr_log_get_path(void);

/* Raw POSIX fd for async-signal-safe crash logging (-1 if unopened). */
int gr_log_get_fd(void);

void gr_log_shutdown(void);

#ifdef __cplusplus
}
#endif

#endif /* GR_LOG_H */
