#ifndef TED_UTIL_H
#define TED_UTIL_H

#include <stddef.h>

/* printf-style format checking (C23 attribute syntax, gcc/clang vendor attribute). */
#define PRINTF_LIKE(fmt_idx, args_idx) [[gnu::format(printf, fmt_idx, args_idx)]]

/* Allocation wrappers: never return nullptr, abort via fatal() on OOM. */
[[nodiscard]] void *xmalloc(size_t n);
[[nodiscard]] void *xrealloc(void *ptr, size_t n);

/* Restore the terminal, print "ted: <message>" to stderr and exit(1). */
[[noreturn]] PRINTF_LIKE(1, 2) void fatal(const char *fmt, ...);

/*
 * Append formatted text to buf[len..cap) and return the new length.
 * Output is truncated (never overflows) and buf stays NUL-terminated.
 * Requires len < cap.
 */
[[nodiscard]] PRINTF_LIKE(4, 5) size_t
    bprintf(char *buf, size_t cap, size_t len, const char *fmt, ...);

#endif
