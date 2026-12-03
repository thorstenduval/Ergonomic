#include "log.h"

#include <stdio.h>

static FILE *g_out;

void log_set_file(const char *path) {
    g_out = fopen(path, "w");
}

void logf_(const char *tag, const char *fmt, ...) {
    FILE *f = g_out ? g_out : stderr;
    va_list ap;
    fprintf(f, "[%s] ", tag);
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fflush(f);
}
