#ifndef TED_TERM_H
#define TED_TERM_H

#include <stddef.h>

/* Optional terminal features enabled by term_setup(). */
enum {
    TERM_ALT_SCREEN = 1u << 0, /* switch to the alternate screen (restored on exit) */
    TERM_MOUSE = 1u << 1,      /* mouse clicks, drags and wheel (SGR 1006 encoding) */
    TERM_PASTE = 1u << 2,      /* bracketed paste */
    TERM_FOCUS = 1u << 3,      /* focus in/out events */
    TERM_EXT_KEYS = 1u << 4,   /* kitty keyboard protocol + xterm modifyOtherKeys */
    TERM_BAR_CURSOR = 1u << 5, /* thin bar cursor, like GUI editors */
    TERM_ALL = 0x3Fu,
};

/*
 * Put the controlling terminal into raw mode and install signal handlers that
 * restore it on exit, crash (SIGSEGV, SIGABRT, ...) or hang-up.
 * Returns -1 (errno set) if stdin/stdout is not a terminal.
 */
[[nodiscard]] int term_init(void);

/* Enable features (TERM_* flags). Call once after term_init(). */
void term_setup(unsigned features);

/* Undo everything term_init()/term_setup() did. Safe to call many times. */
void term_shutdown(void);

/* Write all bytes to stdout, retrying on EINTR. Returns 0 or -1. */
int term_write(const void *buf, size_t len);

/* Current window size; falls back to 24x80. */
void term_get_size(int *rows, int *cols);

/* Read end of the SIGWINCH self-pipe (for poll), or -1 before term_init(). */
int term_resize_fd(void);

/* Drain pending resize notifications. */
void term_drain_resize(void);

#endif
