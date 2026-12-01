#ifndef TED_UTIL_H
#define TED_UTIL_H

#include <stddef.h>

#if defined(__GNUC__) || defined(__clang__)
#define PRINTF_LIKE(fmt_idx, args_idx) __attribute__((format(printf, fmt_idx, args_idx)))
#else
#define PRINTF_LIKE(fmt_idx, args_idx)
#endif

/* Allocation wrappers: never return NULL, abort via fatal() on OOM. */
void *xmalloc(size_t n);
void *xrealloc(void *ptr, size_t n);

/* Restore the terminal, print "ted: <message>" to stderr and exit(1). */
_Noreturn void fatal(const char *fmt, ...) PRINTF_LIKE(1, 2);

/*
 * Append formatted text to buf[len..cap) and return the new length.
 * Output is truncated (never overflows) and buf stays NUL-terminated.
 * Requires len < cap.
 */
size_t bprintf(char *buf, size_t cap, size_t len, const char *fmt, ...) PRINTF_LIKE(4, 5);

#endif
