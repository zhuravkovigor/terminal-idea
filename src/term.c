#include "term.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

static struct termios orig_termios;
static volatile sig_atomic_t raw_enabled = 0;
static int resize_pipe[2] = {-1, -1};
static int atexit_registered = 0;

/* Escape sequence that undoes term_setup(); written from signal handlers too. */
static char restore_seq[256];
static volatile sig_atomic_t restore_len = 0;

/* Async-signal-safe: only write() and tcsetattr(). */
static void restore_now(void) {
    if (restore_len > 0) {
        if (write(STDOUT_FILENO, restore_seq, (size_t)restore_len) < 0) { /* nothing to do */
        }
        restore_len = 0;
    }
    if (raw_enabled) {
        tcsetattr(STDIN_FILENO, TCSAFLUSH, &orig_termios);
        raw_enabled = 0;
    }
}

static void on_winch(int sig) {
    (void)sig;
    int saved = errno;
    char c = 1;
    if (write(resize_pipe[1], &c, 1) < 0) { /* pipe full: a resize is already pending */
    }
    errno = saved;
}

static void on_fatal(int sig) {
    /* SA_RESETHAND already restored the default action; re-raise after cleanup. */
    restore_now();
    raise(sig);
}

static int set_nonblock_cloexec(int fd) {
    int fl = fcntl(fd, F_GETFL);
    if (fl < 0 || fcntl(fd, F_SETFL, fl | O_NONBLOCK) < 0) return -1;
    int fdfl = fcntl(fd, F_GETFD);
    if (fdfl < 0 || fcntl(fd, F_SETFD, fdfl | FD_CLOEXEC) < 0) return -1;
    return 0;
}

static void install_signals(void) {
    struct sigaction sa;

    memset(&sa, 0, sizeof sa);
    sigemptyset(&sa.sa_mask);
    sa.sa_handler = on_winch;
    sa.sa_flags = SA_RESTART;
    sigaction(SIGWINCH, &sa, nullptr);

    /* A clipboard tool that exits early must not kill the editor with SIGPIPE. */
    sa.sa_handler = SIG_IGN;
    sa.sa_flags = 0;
    sigaction(SIGPIPE, &sa, nullptr);

    /* TODO: on SIGHUP (lost SSH connection) write a recovery file first. */
    static const int fatal_signals[] = {SIGTERM, SIGHUP, SIGINT, SIGQUIT, SIGSEGV,
                                        SIGBUS,  SIGFPE, SIGILL, SIGABRT};
    memset(&sa, 0, sizeof sa);
    sigemptyset(&sa.sa_mask);
    sa.sa_handler = on_fatal;
    sa.sa_flags = (int)SA_RESETHAND;
    for (size_t i = 0; i < sizeof fatal_signals / sizeof fatal_signals[0]; i++)
        sigaction(fatal_signals[i], &sa, nullptr);
}

int term_init(void) {
    if (raw_enabled) return 0;
    if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)) {
        errno = ENOTTY;
        return -1;
    }
    if (tcgetattr(STDIN_FILENO, &orig_termios) < 0) return -1;

    if (resize_pipe[0] < 0) {
        if (pipe(resize_pipe) < 0) return -1;
        if (set_nonblock_cloexec(resize_pipe[0]) < 0 || set_nonblock_cloexec(resize_pipe[1]) < 0)
            return -1;
    }

    struct termios raw = orig_termios;
    /* IXON off: Ctrl+S / Ctrl+Q reach us instead of freezing the terminal. */
    raw.c_iflag &= ~(tcflag_t)(BRKINT | ICRNL | INPCK | ISTRIP | IXON | IXOFF);
    raw.c_oflag &= ~(tcflag_t)OPOST;
    raw.c_cflag |= CS8;
    /* ISIG off: Ctrl+C / Ctrl+Z are ordinary keys (copy / undo). */
    raw.c_lflag &= ~(tcflag_t)(ECHO | ICANON | IEXTEN | ISIG);
    raw.c_cc[VMIN] = 0;
    raw.c_cc[VTIME] = 0;

    install_signals();
    if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw) < 0) return -1;
    raw_enabled = 1;

    if (!atexit_registered) {
        atexit(term_shutdown);
        atexit_registered = 1;
    }
    return 0;
}

static void append(char *dst, size_t cap, size_t *len, const char *s) {
    size_t n = strlen(s);
    if (*len + n < cap) {
        memcpy(dst + *len, s, n);
        *len += n;
    }
}

void term_setup(unsigned f) {
    /* The Linux VT misinterprets the CSI > ... sequences (e.g. as SGR). */
    const char *term = getenv("TERM");
    if (term && strcmp(term, "linux") == 0) f &= ~(unsigned)(TERM_EXT_KEYS | TERM_BAR_CURSOR);

    char on[256];
    size_t on_len = 0;
    if (f & TERM_ALT_SCREEN) append(on, sizeof on, &on_len, "\x1b[?1049h");
    if (f & TERM_MOUSE) append(on, sizeof on, &on_len, "\x1b[?1000h\x1b[?1002h\x1b[?1006h");
    if (f & TERM_PASTE) append(on, sizeof on, &on_len, "\x1b[?2004h");
    if (f & TERM_FOCUS) append(on, sizeof on, &on_len, "\x1b[?1004h");
    if (f & TERM_BAR_CURSOR) append(on, sizeof on, &on_len, "\x1b[6 q");
    /* kitty: push "disambiguate" flag; xterm: modifyOtherKeys level 1.
     * Pushed after the alt screen because kitty keeps a stack per screen. */
    if (f & TERM_EXT_KEYS) append(on, sizeof on, &on_len, "\x1b[>4;1m\x1b[>1u");

    /* Build the restore sequence first so a crash mid-setup still cleans up. */
    char off[sizeof restore_seq];
    size_t off_len = 0;
    if (f & TERM_EXT_KEYS) append(off, sizeof off, &off_len, "\x1b[<u\x1b[>4;0m");
    if (f & TERM_BAR_CURSOR) append(off, sizeof off, &off_len, "\x1b[0 q");
    if (f & TERM_FOCUS) append(off, sizeof off, &off_len, "\x1b[?1004l");
    if (f & TERM_PASTE) append(off, sizeof off, &off_len, "\x1b[?2004l");
    if (f & TERM_MOUSE) append(off, sizeof off, &off_len, "\x1b[?1006l\x1b[?1002l\x1b[?1000l");
    append(off, sizeof off, &off_len, "\x1b[0m\x1b[?25h");
    if (f & TERM_ALT_SCREEN) append(off, sizeof off, &off_len, "\x1b[?1049l");

    restore_len = 0;
    memcpy(restore_seq, off, off_len);
    restore_len = (sig_atomic_t)off_len;

    term_write(on, on_len);
}

void term_shutdown(void) {
    restore_now();
}

int term_write(const void *buf, size_t len) {
    const char *p = buf;
    while (len > 0) {
        ssize_t n = write(STDOUT_FILENO, p, len);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        p += n;
        len -= (size_t)n;
    }
    return 0;
}

void term_get_size(int *rows, int *cols) {
    struct winsize ws;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_row > 0 && ws.ws_col > 0) {
        *rows = ws.ws_row;
        *cols = ws.ws_col;
        return;
    }
    *rows = 24;
    *cols = 80;
}

int term_resize_fd(void) {
    return resize_pipe[0];
}

void term_drain_resize(void) {
    char buf[64];
    if (resize_pipe[0] < 0) return;
    while (read(resize_pipe[0], buf, sizeof buf) > 0) {
    }
}
