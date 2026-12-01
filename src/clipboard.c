#include "clipboard.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

enum {
    OSC52_MAX = 1 << 20,   /* terminals drop larger payloads; skip OSC 52 then */
    TOOL_TIMEOUT_MS = 1000 /* a clipboard tool that hangs must not freeze the editor */
};

void base64_encode(const unsigned char *data, size_t len, Str *out) {
    static const char table[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    char quad[4];
    size_t i = 0;
    for (; i + 3 <= len; i += 3) {
        unsigned v = (unsigned)data[i] << 16 | (unsigned)data[i + 1] << 8 | data[i + 2];
        quad[0] = table[v >> 18 & 63];
        quad[1] = table[v >> 12 & 63];
        quad[2] = table[v >> 6 & 63];
        quad[3] = table[v & 63];
        str_append(out, quad, 4);
    }
    if (i < len) {
        unsigned v = (unsigned)data[i] << 16 | (i + 1 < len ? (unsigned)data[i + 1] << 8 : 0u);
        quad[0] = table[v >> 18 & 63];
        quad[1] = table[v >> 12 & 63];
        quad[2] = i + 1 < len ? table[v >> 6 & 63] : '=';
        quad[3] = '=';
        str_append(out, quad, 4);
    }
}

void clipboard_osc52(const char *text, size_t len, Str *out) {
    if (len > OSC52_MAX) return;
    str_puts(out, "\x1b]52;c;");
    base64_encode((const unsigned char *)text, len, out);
    str_puts(out, "\x07");
}

/* ------------------------------------------------------------------------ */
/* Local clipboard tools                                                     */
/* ------------------------------------------------------------------------ */

typedef struct {
    const char *needs_env; /* only tried when this variable is set (nullptr: always) */
    const char *copy[6];
    const char *paste[6];
} Tool;

static const Tool tools[] = {
#ifdef __APPLE__
    {nullptr, {"pbcopy"}, {"pbpaste"}},
#endif
    {"WAYLAND_DISPLAY", {"wl-copy"}, {"wl-paste", "--no-newline"}},
    {"DISPLAY",
     {"xclip", "-selection", "clipboard", "-in"},
     {"xclip", "-selection", "clipboard", "-out"}},
    {"DISPLAY", {"xsel", "--clipboard", "--input"}, {"xsel", "--clipboard", "--output"}},
};

static long long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* Wait for the child, killing it if it takes too long. True if it exited with 0. */
static bool wait_child(pid_t pid, long long deadline) {
    int status;
    for (;;) {
        pid_t r = waitpid(pid, &status, WNOHANG);
        if (r == pid) return WIFEXITED(status) && WEXITSTATUS(status) == 0;
        if (r < 0 && errno != EINTR) return false;
        if (now_ms() > deadline) {
            kill(pid, SIGKILL);
            while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
            }
            return false;
        }
        struct timespec pause = {.tv_nsec = 5 * 1000 * 1000};
        nanosleep(&pause, nullptr);
    }
}

/*
 * Start argv in a child process with the given stdin / stdout (-1: /dev/null);
 * its stderr goes to /dev/null, so it never writes over the editor's screen.
 * `parent_end` is the parent's end of the pipe, closed in the child.
 */
static pid_t spawn(const char *const *argv, int child_in, int child_out, int parent_end) {
    pid_t pid = fork();
    if (pid != 0) return pid; /* parent, or fork failed */

    int null = open("/dev/null", O_RDWR);
    if (null < 0) _exit(127);
    dup2(child_in >= 0 ? child_in : null, STDIN_FILENO);
    dup2(child_out >= 0 ? child_out : null, STDOUT_FILENO);
    dup2(null, STDERR_FILENO);
    /* Close the other copies of the pipe: while the child itself still holds
     * the write end of its stdin, it would never see end of input. */
    int fds[] = {child_in, child_out, parent_end, null};
    for (size_t i = 0; i < sizeof fds / sizeof fds[0]; i++)
        if (fds[i] > STDERR_FILENO) close(fds[i]);

    char *args[8];
    size_t n = 0;
    for (; argv[n] && n < 7; n++) { /* execvp wants char*, not const char* */
        args[n] = strdup(argv[n]);
        if (!args[n]) _exit(127);
    }
    args[n] = nullptr;
    if (n == 0) _exit(127);
    execvp(args[0], args);
    _exit(127);
}

/* Run a tool with `text` on its stdin. */
static bool tool_write(const char *const *argv, const char *text, size_t len) {
    int p[2];
    if (pipe(p) < 0) return false;
    pid_t pid = spawn(argv, p[0], -1, p[1]);
    close(p[0]);
    if (pid < 0) {
        close(p[1]);
        return false;
    }
    long long deadline = now_ms() + TOOL_TIMEOUT_MS;

    /* A tool that exits early gives EPIPE instead of killing us with SIGPIPE. */
    struct sigaction ignore = {.sa_handler = SIG_IGN}, saved;
    sigemptyset(&ignore.sa_mask);
    sigaction(SIGPIPE, &ignore, &saved);
    bool ok = true;
    size_t done = 0;
    while (done < len && ok) {
        ssize_t w = write(p[1], text + done, len - done);
        if (w < 0 && errno == EINTR) continue;
        if (w < 0)
            ok = false;
        else
            done += (size_t)w;
    }
    close(p[1]);
    sigaction(SIGPIPE, &saved, nullptr);
    return wait_child(pid, deadline) && ok;
}

/* Run a tool and collect its stdout into `out`. */
static bool tool_read(const char *const *argv, Str *out) {
    int p[2];
    if (pipe(p) < 0) return false;
    pid_t pid = spawn(argv, -1, p[1], p[0]);
    close(p[1]);
    if (pid < 0) {
        close(p[0]);
        return false;
    }
    long long deadline = now_ms() + TOOL_TIMEOUT_MS;

    bool ok = true;
    char buf[4096];
    for (;;) {
        long long left = deadline - now_ms();
        struct pollfd pfd = {.fd = p[0], .events = POLLIN};
        int r = left > 0 ? poll(&pfd, 1, (int)left) : 0;
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) {
            ok = false; /* timed out */
            break;
        }
        ssize_t n = read(p[0], buf, sizeof buf);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        str_append(out, buf, (size_t)n);
    }
    close(p[0]);
    return wait_child(pid, deadline) && ok;
}

static bool tool_available(const Tool *t) {
    if (!t->needs_env) return true;
    const char *v = getenv(t->needs_env);
    return v && *v;
}

void clipboard_copy(const char *text, size_t len, Str *out) {
    clipboard_osc52(text, len, out);
    for (size_t i = 0; i < sizeof tools / sizeof tools[0]; i++)
        if (tool_available(&tools[i]) && tool_write(tools[i].copy, text, len)) return;
}

bool clipboard_paste(Str *out) {
    for (size_t i = 0; i < sizeof tools / sizeof tools[0]; i++) {
        if (!tool_available(&tools[i])) continue;
        str_clear(out);
        if (tool_read(tools[i].paste, out)) return true;
    }
    str_clear(out);
    return false;
}
