#include "editor.h"
#include "input.h"
#include "term.h"
#include "util.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TED_VERSION "0.0.1"

static void usage(FILE *out) {
    fputs("Usage: ted [options] [file]\n"
          "\n"
          "Options:\n"
          "  --keys         interactive key tester: shows how your terminal reports\n"
          "                 keys, mouse and paste (Ctrl+Q to quit)\n"
          "  -h, --help     show this help\n"
          "  -v, --version  show version\n",
          out);
}

static const char *event_kind(EventType t) {
    switch (t) {
    case EV_KEY: return "KEY";
    case EV_MOUSE: return "MOUSE";
    case EV_PASTE: return "PASTE";
    case EV_RESIZE: return "RESIZE";
    case EV_FOCUS: return "FOCUS";
    case EV_UNKNOWN: return "???";
    case EV_NONE: break;
    }
    return "NONE";
}

PRINTF_LIKE(1, 2) static void say(const char *fmt, ...);
static void say(const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    term_write(buf, (size_t)n < sizeof buf ? (size_t)n : sizeof buf - 1);
}

static void print_event(const InputEvent *ev) {
    char desc[128];
    char line[1024];
    size_t len = 0;

    input_describe(ev, desc, sizeof desc);
    len = bprintf(line, sizeof line, len, "\x1b[1m%-7s\x1b[0m %-28s", event_kind(ev->type), desc);

    if (ev->type == EV_RESIZE) {
        int rows, cols;
        term_get_size(&rows, &cols);
        len = bprintf(line, sizeof line, len, " %dx%d", cols, rows);
    }

    if (ev->type == EV_PASTE) {
        len = bprintf(line, sizeof line, len, " \"");
        for (size_t i = 0; i < ev->text_len; i++) {
            unsigned char c = (unsigned char)ev->text[i];
            if (i >= 60 && (c & 0xC0) != 0x80) { /* don't cut a UTF-8 char in half */
                len = bprintf(line, sizeof line, len, "...");
                break;
            }
            if (c == '\n')
                len = bprintf(line, sizeof line, len, "\\n");
            else if (c == '\t')
                len = bprintf(line, sizeof line, len, "\\t");
            else if (c < 0x20 || c == 0x7f)
                len = bprintf(line, sizeof line, len, "\\x%02x", c);
            else
                len = bprintf(line, sizeof line, len, "%c", c);
        }
        len = bprintf(line, sizeof line, len, "\"");
    }

    if (ev->raw_len) {
        len = bprintf(line, sizeof line, len, "  \x1b[2mraw:");
        for (size_t i = 0; i < ev->raw_len; i++)
            len = bprintf(line, sizeof line, len, " %02x", ev->raw[i]);
        len = bprintf(line, sizeof line, len, "\x1b[0m");
    }

    len = bprintf(line, sizeof line, len, "\r\n");
    term_write(line, len);
}

static int run_key_tester(void) {
    if (term_init() < 0) {
        fprintf(stderr, "ted: --keys needs an interactive terminal\n");
        return 1;
    }
    term_setup(TERM_MOUSE | TERM_PASTE | TERM_FOCUS | TERM_EXT_KEYS);
    input_init();

    int rows, cols;
    term_get_size(&rows, &cols);
    const char *tname = getenv("TERM");
    say("\x1b[1mted key tester\x1b[0m: press keys, click, scroll, paste. "
        "\x1b[1mCtrl+Q\x1b[0m quits.\r\n");
    say("TERM=%s, size %dx%d\r\n\r\n", tname ? tname : "(unset)", cols, rows);

    InputEvent ev;
    for (;;) {
        int r = input_read(&ev, -1);
        if (r < 0) break;
        if (r == 0) continue;
        print_event(&ev);
        if (ev.type == EV_KEY && ev.key == 'q' && ev.mods == MOD_CTRL) break;
    }

    input_free();
    term_shutdown();
    return 0;
}

int main(int argc, char **argv) {
    const char *file = nullptr;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
            usage(stdout);
            return 0;
        }
        if (strcmp(a, "-v") == 0 || strcmp(a, "--version") == 0) {
            printf("ted %s\n", TED_VERSION);
            return 0;
        }
        if (strcmp(a, "--keys") == 0) return run_key_tester();
        if (a[0] == '-' && a[1] != '\0') {
            fprintf(stderr, "ted: unknown option '%s'\n\n", a);
            usage(stderr);
            return 2;
        }
        if (file) {
            fprintf(stderr, "ted: only one file can be opened for now\n");
            return 2;
        }
        file = a;
    }
    return editor_run(file);
}
