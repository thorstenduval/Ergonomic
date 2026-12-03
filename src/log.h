/* Logging: one printf-style entry point, tagged by subsystem. */
#ifndef ERGO_LOG_H
#define ERGO_LOG_H

#include <stdarg.h>

void log_set_file(const char *path);
void logf_(const char *tag, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
#define LOG(tag, ...) logf_(tag, __VA_ARGS__)

#endif
