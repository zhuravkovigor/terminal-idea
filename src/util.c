#include "util.h"
#include "term.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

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
