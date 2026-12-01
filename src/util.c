#include "util.h"
#include "term.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void *xmalloc(size_t n) {
    void *p = malloc(n ? n : 1);
    if (!p) fatal("out of memory (%zu bytes)", n);
    return p;
}

void *xrealloc(void *ptr, size_t n) {
    void *p = realloc(ptr, n ? n : 1);
    if (!p) fatal("out of memory (%zu bytes)", n);
    return p;
}

[[noreturn]] void fatal(const char *fmt, ...) {
    term_shutdown();
    fputs("ted: ", stderr);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    exit(1);
}

size_t bprintf(char *buf, size_t cap, size_t len, const char *fmt, ...) {
    if (len >= cap) return len;
    va_list ap;
    va_start(ap, fmt);
    int r = vsnprintf(buf + len, cap - len, fmt, ap);
    va_end(ap);
    if (r < 0) return len;
    size_t avail = cap - len - 1;
    return len + ((size_t)r < avail ? (size_t)r : avail);
}

static void str_reserve(Str *s, size_t extra) {
    if (s->len + extra + 1 <= s->cap) return;
    size_t cap = s->cap ? s->cap : 256;
    while (cap < s->len + extra + 1) cap *= 2;
    s->data = xrealloc(s->data, cap);
    s->cap = cap;
}

void str_append(Str *s, const void *data, size_t n) {
    str_reserve(s, n);
    if (n) memcpy(s->data + s->len, data, n);
    s->len += n;
    s->data[s->len] = '\0';
}

void str_puts(Str *s, const char *text) {
    str_append(s, text, strlen(text));
}

void str_printf(Str *s, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(nullptr, 0, fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    str_reserve(s, (size_t)n);
    va_start(ap, fmt);
    vsnprintf(s->data + s->len, (size_t)n + 1, fmt, ap);
    va_end(ap);
    s->len += (size_t)n;
}

void str_clear(Str *s) {
    s->len = 0;
    if (s->data) s->data[0] = '\0';
}

void str_free(Str *s) {
    free(s->data);
    *s = (Str){};
}
