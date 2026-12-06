#include "common.h"

typedef struct {
    char *file;
    char *src;
} NxSourceEntry;

static NxSourceEntry *g_sources = NULL;
static size_t g_source_count = 0;
static size_t g_source_cap = 0;
static size_t g_error_count = 0;
static size_t g_warning_count = 0;

void *nx_alloc(size_t size) {
    void *p = calloc(1, size ? size : 1);
    if (!p) {
        fprintf(stderr, "nexusc: out of memory\n");
        exit(1);
    }
    return p;
}

void *nx_realloc(void *ptr, size_t size) {
    void *p = realloc(ptr, size ? size : 1);
    if (!p) {
        fprintf(stderr, "nexusc: out of memory\n");
        exit(1);
    }
    return p;
}

char *nx_strdup_n(const char *s, size_t n) {
    char *p = (char *)nx_alloc(n + 1);
    if (n > 0 && s) memcpy(p, s, n);
    p[n] = '\0';
    return p;
}

char *nx_strdup(const char *s) {
    return nx_strdup_n(s ? s : "", s ? strlen(s) : 0);
}

void nx_diag_register_source(const char *file, const char *src) {
    if (!file || !src) return;
    for (size_t i = 0; i < g_source_count; i++) {
        if (strcmp(g_sources[i].file, file) == 0) {
            free(g_sources[i].src);
            g_sources[i].src = nx_strdup(src);
            return;
        }
    }
    if (g_source_count == g_source_cap) {
        g_source_cap = g_source_cap ? g_source_cap * 2 : 16;
        g_sources = (NxSourceEntry *)nx_realloc(g_sources, g_source_cap * sizeof(NxSourceEntry));
    }
    g_sources[g_source_count].file = nx_strdup(file);
    g_sources[g_source_count].src = nx_strdup(src);
    g_source_count++;
}

static const char *diag_find_source(const char *file) {
    if (!file) return NULL;
    for (size_t i = 0; i < g_source_count; i++) {
        if (strcmp(g_sources[i].file, file) == 0) return g_sources[i].src;
    }
    FILE *f = fopen(file, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    if (sz < 0) sz = 0;
    rewind(f);
    char *buf = (char *)nx_alloc((size_t)sz + 1);
    size_t n = fread(buf, 1, (size_t)sz, f);
    buf[n] = '\0';
    fclose(f);
    nx_diag_register_source(file, buf);
    free(buf);
    return g_sources[g_source_count - 1].src;
}

char *nx_read_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "nexusc: cannot open '%s'\n", path);
        exit(1);
    }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    if (sz < 0) sz = 0;
    rewind(f);
    char *buf = (char *)nx_alloc((size_t)sz + 1);
    size_t n = fread(buf, 1, (size_t)sz, f);
    buf[n] = '\0';
    fclose(f);
    nx_diag_register_source(path, buf);
    return buf;
}

static void diag_print_snippet(const char *file, Span span) {
    if (!file || span.line <= 0) return;
    const char *src = diag_find_source(file);
    if (!src) return;

    int cur_line = 1;
    const char *p = src;
    while (*p && cur_line < span.line) {
        if (*p == '\n') cur_line++;
        p++;
    }
    if (cur_line != span.line) return;

    const char *end = p;
    while (*end && *end != '\n' && *end != '\r') end++;
    size_t line_len = (size_t)(end - p);
    if (line_len > 160) line_len = 160;

    fprintf(stderr, "  %4d | %.*s\n", span.line, (int)line_len, p);
    fprintf(stderr, "       | ");
    int target_col = span.col > 1 ? span.col - 1 : 0;
    if (target_col > (int)line_len) target_col = (int)line_len;
    for (int i = 0; i < target_col; i++) {
        fputc(p[i] == '\t' ? '\t' : ' ', stderr);
    }
    fputs("^\n", stderr);
}

static void diag_emit_v(NxDiagLevel level, const char *code, const char *file, Span span, const char *fmt, va_list ap) {
    const char *lvl_name = (level == NX_DIAG_ERROR) ? "error"
                         : (level == NX_DIAG_WARNING) ? "warning" : "note";
    if (level == NX_DIAG_ERROR) g_error_count++;
    else if (level == NX_DIAG_WARNING) g_warning_count++;

    fprintf(stderr, "%s:%d:%d: %s", file ? file : "<input>", span.line, span.col, lvl_name);
    if (code && code[0]) fprintf(stderr, "[%s]", code);
    fputs(": ", stderr);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    diag_print_snippet(file, span);
}

void nx_diag_emit(NxDiagLevel level, const char *code, const char *file, Span span, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    diag_emit_v(level, code, file, span, fmt, ap);
    va_end(ap);
}

void nx_warn(const char *file, Span span, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    diag_emit_v(NX_DIAG_WARNING, NULL, file, span, fmt, ap);
    va_end(ap);
}

void nx_note(const char *file, Span span, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    diag_emit_v(NX_DIAG_NOTE, NULL, file, span, fmt, ap);
    va_end(ap);
}

void nx_fatal(const char *file, Span span, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    diag_emit_v(NX_DIAG_ERROR, NULL, file, span, fmt, ap);
    va_end(ap);
    exit(1);
}

void nx_fatal_code(const char *code, const char *file, Span span, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    diag_emit_v(NX_DIAG_ERROR, code, file, span, fmt, ap);
    va_end(ap);
    exit(1);
}

size_t nx_diag_error_count(void) { return g_error_count; }
size_t nx_diag_warning_count(void) { return g_warning_count; }