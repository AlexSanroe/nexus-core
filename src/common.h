#ifndef NEXUS_COMMON_H
#define NEXUS_COMMON_H

#define __USE_MINGW_ANSI_STDIO 1

#include <ctype.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    int line;
    int col;
} Span;

typedef enum {
    NX_DIAG_NOTE = 0,
    NX_DIAG_WARNING,
    NX_DIAG_ERROR
} NxDiagLevel;

typedef enum {
    NX_MODE_PERF = 0,
    NX_MODE_SIZE,
    NX_MODE_DEBUG,
    NX_MODE_LOWPOWER
} NxBuildMode;

void *nx_alloc(size_t size);
void *nx_realloc(void *ptr, size_t size);
char *nx_strdup_n(const char *s, size_t n);
char *nx_strdup(const char *s);
char *nx_read_file(const char *path);

void nx_diag_register_source(const char *file, const char *src);
void nx_diag_emit(NxDiagLevel level, const char *code, const char *file, Span span, const char *fmt, ...);
void nx_warn(const char *file, Span span, const char *fmt, ...);
void nx_note(const char *file, Span span, const char *fmt, ...);
void nx_fatal(const char *file, Span span, const char *fmt, ...);
void nx_fatal_code(const char *code, const char *file, Span span, const char *fmt, ...);
size_t nx_diag_error_count(void);
size_t nx_diag_warning_count(void);

#endif