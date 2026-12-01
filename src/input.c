#include "input.h"
#include "term.h"
#include "utf8.h"
#include "util.h"

#include <assert.h>
#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define ESC 0x1b

/* How long to wait after a lone ESC before deciding it is the Esc key. */
#define ESC_TIMEOUT_MS 25

/* Longer CSI sequences are treated as garbage. */
#define CSI_MAX_LEN 64

static const char PASTE_END[] = "\x1b[201~";
#define PASTE_END_LEN (sizeof PASTE_END - 1)

/* The CSI parser reports "bracketed paste begins" as EV_PASTE with text == nullptr;
 * real paste events always carry text. */
static bool is_paste_begin(const InputEvent *ev) {
    return ev->type == EV_PASTE && ev->text == nullptr;
}

/* ------------------------------------------------------------------------ */
/* Helpers                                                                   */
/* ------------------------------------------------------------------------ */

static void set_key(InputEvent *ev, uint32_t key, unsigned mods) {
    if (key >= 'A' && key <= 'Z' && (mods & (MOD_CTRL | MOD_ALT))) {
        key += 'a' - 'A';
        mods |= MOD_SHIFT;
    }
    ev->type = EV_KEY;
    ev->key = key;
    ev->mods = mods;
}

/* xterm/kitty modifier parameter: 1 + bitmask (shift=1, alt=2, ctrl=4, super=8).
 * Caps Lock / Num Lock bits (64, 128) are ignored. */
static unsigned mods_from_param(int v) {
    return v > 1 ? (unsigned)(v - 1) & 0x0Fu : 0;
}

/* Number in "CSI <n> ~" -> key. */
static uint32_t tilde_key(int n) {
    switch (n) {
    case 1:
    case 7: return KEY_HOME;
    case 2: return KEY_INSERT;
    case 3: return KEY_DELETE;
    case 4:
    case 8: return KEY_END;
    case 5: return KEY_PAGE_UP;
    case 6: return KEY_PAGE_DOWN;
    case 11: return KEY_F1;
    case 12: return KEY_F2;
    case 13: return KEY_F3;
    case 14: return KEY_F4;
    case 15: return KEY_F5;
    case 17: return KEY_F6;
    case 18: return KEY_F7;
    case 19: return KEY_F8;
    case 20: return KEY_F9;
    case 21: return KEY_F10;
    case 23: return KEY_F11;
    case 24: return KEY_F12;
    default: return 0;
    }
}

/* Key code from kitty "CSI <code> u" or xterm "CSI 27 ; <mods> ; <code> ~". */
static uint32_t kitty_key(int code) {
    if (code >= 57399 && code <= 57408) return (uint32_t)('0' + (code - 57399)); /* keypad 0-9 */
    switch (code) {
    case 9: return KEY_TAB;
    case 13: return KEY_ENTER;
    case 27: return KEY_ESC;
    case 127: return KEY_BACKSPACE;
    case 57409: return '.';
    case 57410: return '/';
    case 57411: return '*';
    case 57412: return '-';
    case 57413: return '+';
    case 57414: return KEY_ENTER;
    case 57415: return '=';
    case 57417: return KEY_LEFT;
    case 57418: return KEY_RIGHT;
    case 57419: return KEY_UP;
    case 57420: return KEY_DOWN;
    case 57421: return KEY_PAGE_UP;
    case 57422: return KEY_PAGE_DOWN;
    case 57423: return KEY_HOME;
    case 57424: return KEY_END;
    case 57425: return KEY_INSERT;
    case 57426: return KEY_DELETE;
    default: break;
    }
    if (code <= 0 || code > 0x10FFFF) return 0;
    return (uint32_t)code;
}

/* A single byte below 0x20 (except ESC) or DEL. */
static void parse_control(unsigned char c, InputEvent *ev) {
    switch (c) {
    case 0x00: set_key(ev, ' ', MOD_CTRL); return;
    case 0x09: set_key(ev, KEY_TAB, 0); return;
    case 0x0d: set_key(ev, KEY_ENTER, 0); return;
    case 0x7f: set_key(ev, KEY_BACKSPACE, 0); return;
    case 0x1c: set_key(ev, '\\', MOD_CTRL); return;
    case 0x1d: set_key(ev, ']', MOD_CTRL); return;
    case 0x1e: set_key(ev, '^', MOD_CTRL); return;
    case 0x1f: set_key(ev, '/', MOD_CTRL); return; /* Ctrl+/ and Ctrl+_ send the same */
    default: set_key(ev, (uint32_t)('a' + c - 1), MOD_CTRL); return; /* 0x01..0x1a */
    }
}

/* cb: SGR button byte; x, y: 1-based. */
static void fill_mouse(InputEvent *ev, int cb, int x, int y, bool released) {
    if (cb < 0) cb = 0;
    ev->type = EV_MOUSE;
    ev->mods = 0;
    if (cb & 4) ev->mods |= MOD_SHIFT;
    if (cb & 8) ev->mods |= MOD_ALT;
    if (cb & 16) ev->mods |= MOD_CTRL;
    ev->mouse.x = x > 0 ? x - 1 : 0;
    ev->mouse.y = y > 0 ? y - 1 : 0;

    int btn = cb & 3;
    if (cb & 64) {
        ev->mouse.button = (MouseButton)(MOUSE_WHEEL_UP + btn);
        ev->mouse.action = MOUSE_PRESS;
    } else if (cb & 128) { /* buttons 8-11: not supported */
        ev->mouse.button = MOUSE_NONE;
        ev->mouse.action = released ? MOUSE_RELEASE : MOUSE_PRESS;
    } else if (cb & 32) {
        ev->mouse.button = btn == 3 ? MOUSE_NONE : (MouseButton)btn;
        ev->mouse.action = btn == 3 ? MOUSE_MOVE : MOUSE_DRAG;
    } else {
        ev->mouse.button = btn == 3 ? MOUSE_NONE : (MouseButton)btn;
        ev->mouse.action = released ? MOUSE_RELEASE : MOUSE_PRESS;
    }
}

/* ------------------------------------------------------------------------ */
/* Escape sequence parsers. Each returns bytes consumed, or 0 = need more.  */
/* ------------------------------------------------------------------------ */

static size_t parse_one(const unsigned char *b, size_t n, InputEvent *ev, bool force);

/* b starts with ESC [ */
static size_t parse_csi(const unsigned char *b, size_t n, InputEvent *ev) {
    size_t i = 2;
    if (n <= i) return 0;

    /* Linux console F1..F5: ESC [ [ A..E */
    if (b[2] == '[') {
        if (n < 4) return 0;
        if (b[3] >= 'A' && b[3] <= 'E')
            set_key(ev, KEY_F1 + (uint32_t)(b[3] - 'A'), 0);
        else
            ev->type = EV_UNKNOWN;
        return 4;
    }

    unsigned char prefix = 0;
    if (b[i] >= 0x3c && b[i] <= 0x3f) prefix = b[i++]; /* < = > ? */

    int p[8] = {};
    size_t np = 0;
    int any = 0, sub = 0, overflow = 0;
    unsigned char final = 0;

    for (; i < n; i++) {
        if (i >= CSI_MAX_LEN) {
            ev->type = EV_UNKNOWN;
            return i;
        }
        unsigned char c = b[i];
        if (c >= '0' && c <= '9') {
            any = 1;
            if (!sub && !overflow && p[np] < 10000000) p[np] = p[np] * 10 + (c - '0');
        } else if (c == ';') {
            any = 1;
            sub = 0;
            if (np < 7)
                np++;
            else
                overflow = 1;
        } else if (c == ':') {
            sub = 1; /* kitty sub-parameters: keep only the first one */
        } else if (c == '$' && !prefix) {
            final = c; /* rxvt: Shift + <tilde key> */
            break;
        } else if (c >= 0x20 && c <= 0x2f) {
            continue; /* intermediate bytes */
        } else if (c >= 0x40 && c <= 0x7e) {
            final = c;
            break;
        } else {
            /* Control byte inside a CSI: drop the sequence, re-parse that byte. */
            ev->type = EV_UNKNOWN;
            return i;
        }
    }
    if (!final) return 0;

    size_t len = i + 1;
    size_t count = any ? np + 1 : 0;
#define P(k) ((k) < count ? p[k] : 0)

    if (prefix == '<') { /* SGR mouse: CSI < b ; x ; y M/m */
        if ((final == 'M' || final == 'm') && count >= 3)
            fill_mouse(ev, p[0], p[1], p[2], final == 'm');
        else
            ev->type = EV_UNKNOWN;
        return len;
    }
    if (prefix) {
        ev->type = EV_UNKNOWN;
        return len;
    }

    unsigned mods = mods_from_param(P(1));
    switch (final) {
    case 'A': set_key(ev, KEY_UP, mods); break;
    case 'B': set_key(ev, KEY_DOWN, mods); break;
    case 'C': set_key(ev, KEY_RIGHT, mods); break;
    case 'D': set_key(ev, KEY_LEFT, mods); break;
    case 'H': set_key(ev, KEY_HOME, mods); break;
    case 'F': set_key(ev, KEY_END, mods); break;
    case 'P': set_key(ev, KEY_F1, mods); break;
    case 'Q': set_key(ev, KEY_F2, mods); break;
    case 'R': set_key(ev, KEY_F3, mods); break;
    case 'S': set_key(ev, KEY_F4, mods); break;
    case 'a': set_key(ev, KEY_UP, MOD_SHIFT); break; /* rxvt Shift+arrows */
    case 'b': set_key(ev, KEY_DOWN, MOD_SHIFT); break;
    case 'c': set_key(ev, KEY_RIGHT, MOD_SHIFT); break;
    case 'd': set_key(ev, KEY_LEFT, MOD_SHIFT); break;
    case 'Z': set_key(ev, KEY_TAB, mods | MOD_SHIFT); break;
    case 'I':
        ev->type = EV_FOCUS;
        ev->focused = true;
        break;
    case 'O':
        ev->type = EV_FOCUS;
        ev->focused = false;
        break;

    case 'M': /* legacy X10 mouse: CSI M <b> <x> <y>, each byte offset by 32 */
        if (count) {
            ev->type = EV_UNKNOWN;
            break;
        }
        if (n < len + 3) return 0;
        {
            int cb = b[len] - 32, x = b[len + 1] - 32, y = b[len + 2] - 32;
            bool released = (cb & 3) == 3 && !(cb & (32 | 64));
            fill_mouse(ev, cb, x, y, released);
        }
        return len + 3;

    case 'u': { /* kitty keyboard protocol */
        uint32_t k = kitty_key(P(0));
        if (k)
            set_key(ev, k, mods);
        else
            ev->type = EV_UNKNOWN;
        break;
    }

    case '~':
    case '^':
    case '@':
    case '$': {
        int code = P(0);
        if (final == '~' && code == 200) {
            ev->type = EV_PASTE; /* begin marker, see is_paste_begin() */
            break;
        }
        if (final == '~' && code == 27) { /* xterm modifyOtherKeys */
            uint32_t k = kitty_key(P(2));
            if (k)
                set_key(ev, k, mods);
            else
                ev->type = EV_UNKNOWN;
            break;
        }
        uint32_t k = tilde_key(code);
        if (!k) {
            ev->type = EV_UNKNOWN;
            break;
        }
        if (final == '^') mods |= MOD_CTRL; /* rxvt */
        if (final == '@') mods |= MOD_CTRL | MOD_SHIFT;
        if (final == '$') mods |= MOD_SHIFT;
        set_key(ev, k, mods);
        break;
    }

    default: ev->type = EV_UNKNOWN; break;
    }
#undef P
    return len;
}

/* b starts with ESC O, n >= 3 */
static size_t parse_ss3(const unsigned char *b, InputEvent *ev) {
    switch (b[2]) {
    case 'A': set_key(ev, KEY_UP, 0); break;
    case 'B': set_key(ev, KEY_DOWN, 0); break;
    case 'C': set_key(ev, KEY_RIGHT, 0); break;
    case 'D': set_key(ev, KEY_LEFT, 0); break;
    case 'H': set_key(ev, KEY_HOME, 0); break;
    case 'F': set_key(ev, KEY_END, 0); break;
    case 'P': set_key(ev, KEY_F1, 0); break;
    case 'Q': set_key(ev, KEY_F2, 0); break;
    case 'R': set_key(ev, KEY_F3, 0); break;
    case 'S': set_key(ev, KEY_F4, 0); break;
    case 'M': set_key(ev, KEY_ENTER, 0); break;     /* keypad Enter */
    case 'a': set_key(ev, KEY_UP, MOD_CTRL); break; /* rxvt Ctrl+arrows */
    case 'b': set_key(ev, KEY_DOWN, MOD_CTRL); break;
    case 'c': set_key(ev, KEY_RIGHT, MOD_CTRL); break;
    case 'd': set_key(ev, KEY_LEFT, MOD_CTRL); break;
    default: ev->type = EV_UNKNOWN; break;
    }
    return 3;
}

/* b starts with ESC */
static size_t parse_escape(const unsigned char *b, size_t n, InputEvent *ev, bool force) {
    if (n < 2) {
        if (!force) return 0;
        set_key(ev, KEY_ESC, 0);
        return 1;
    }
    if (b[1] == '[') {
        size_t r = parse_csi(b, n, ev);
        if (r || !force) return r;
        set_key(ev, '[', MOD_ALT); /* timed out: it was Alt+[ */
        return 2;
    }
    if (b[1] == 'O') {
        if (n >= 3) return parse_ss3(b, ev);
        if (!force) return 0;
        set_key(ev, 'O', MOD_ALT);
        return 2;
    }
    if (b[1] == ESC) { /* Esc pressed twice: emit one, keep the other */
        set_key(ev, KEY_ESC, 0);
        return 1;
    }
    /* ESC <key> = Alt+<key> */
    size_t r = parse_one(b + 1, n - 1, ev, force);
    if (!r) return 0;
    set_key(ev, ev->key, ev->mods | MOD_ALT); /* re-normalise: ESC X -> Alt+Shift+x */
    return r + 1;
}

static size_t parse_one(const unsigned char *b, size_t n, InputEvent *ev, bool force) {
    unsigned char c = b[0];
    if (c == ESC) return parse_escape(b, n, ev, force);
    if (c < 0x20 || c == 0x7f) {
        parse_control(c, ev);
        return 1;
    }
    if (c < 0x80) {
        set_key(ev, c, 0);
        return 1;
    }
    uint32_t cp;
    size_t r = utf8_decode(b, n, &cp);
    if (r == 0) {
        if (!force) return 0;
        cp = UTF8_REPLACEMENT;
        r = n;
    }
    set_key(ev, cp, 0);
    return r;
}

/* ------------------------------------------------------------------------ */
/* Parser                                                                    */
/* ------------------------------------------------------------------------ */

void parser_init(InputParser *p) {
    memset(p, 0, sizeof *p);
}

void parser_free(InputParser *p) {
    free(p->paste);
    memset(p, 0, sizeof *p);
}

size_t parser_space(const InputParser *p) {
    return INPUT_BUF_SIZE - p->len;
}

size_t parser_feed(InputParser *p, const void *data, size_t n) {
    size_t space = parser_space(p);
    if (n > space) n = space;
    memcpy(p->buf + p->len, data, n);
    p->len += n;
    return n;
}

bool parser_pending(const InputParser *p) {
    return p->len > 0 && !p->in_paste;
}

static void consume(InputParser *p, size_t n) {
    memmove(p->buf, p->buf + n, p->len - n);
    p->len -= n;
}

/* Append pasted bytes, turning \r\n and lone \r into \n. */
static void paste_append(InputParser *p, const unsigned char *s, size_t n) {
    if (n == 0) return;
    if (p->paste_len + n + 1 > p->paste_cap) {
        size_t cap = p->paste_cap ? p->paste_cap : 256;
        while (cap < p->paste_len + n + 1) cap *= 2;
        p->paste = xrealloc(p->paste, cap);
        p->paste_cap = cap;
    }
    for (size_t i = 0; i < n; i++) {
        unsigned char c = s[i];
        if (c == '\n' && p->paste_last_cr) {
            p->paste_last_cr = false;
            continue;
        }
        p->paste_last_cr = c == '\r';
        p->paste[p->paste_len++] = c == '\r' ? '\n' : (char)c;
    }
    p->paste[p->paste_len] = '\0';
}

static size_t find_paste_end(const unsigned char *s, size_t n) {
    for (size_t i = 0; i + PASTE_END_LEN <= n; i++)
        if (s[i] == ESC && memcmp(s + i, PASTE_END, PASTE_END_LEN) == 0) return i;
    return SIZE_MAX;
}

/* Length of the longest suffix of s that is a proper prefix of PASTE_END. */
static size_t paste_end_partial(const unsigned char *s, size_t n) {
    size_t k = n < PASTE_END_LEN - 1 ? n : PASTE_END_LEN - 1;
    for (; k > 0; k--)
        if (memcmp(s + n - k, PASTE_END, k) == 0) return k;
    return 0;
}

static bool next_paste(InputParser *p, InputEvent *ev) {
    size_t end = find_paste_end(p->buf, p->len);
    if (end != SIZE_MAX) {
        paste_append(p, p->buf, end);
        consume(p, end + PASTE_END_LEN);
        p->in_paste = false;
        ev->type = EV_PASTE;
        ev->text = p->paste ? p->paste : "";
        ev->text_len = p->paste_len;
        return 1;
    }
    size_t keep = paste_end_partial(p->buf, p->len);
    paste_append(p, p->buf, p->len - keep);
    consume(p, p->len - keep);
    return 0;
}

bool parser_next(InputParser *p, InputEvent *ev, bool force) {
    for (;;) {
        memset(ev, 0, sizeof *ev);
        if (p->in_paste) return next_paste(p, ev);
        if (p->len == 0) return 0;

        size_t used = parse_one(p->buf, p->len, ev, force);
        if (used == 0) return 0;

        ev->raw_len = used < INPUT_RAW_MAX ? used : INPUT_RAW_MAX;
        memcpy(ev->raw, p->buf, ev->raw_len);
        consume(p, used);

        if (is_paste_begin(ev)) {
            p->in_paste = true;
            p->paste_len = 0;
            p->paste_last_cr = false;
            if (p->paste) p->paste[0] = '\0';
            continue;
        }
        return 1;
    }
}

/* ------------------------------------------------------------------------ */
/* Terminal input                                                            */
/* ------------------------------------------------------------------------ */

static InputParser g_in;

void input_init(void) {
    parser_init(&g_in);
}

void input_free(void) {
    parser_free(&g_in);
}

int input_read(InputEvent *ev, int timeout_ms) {
    for (;;) {
        if (parser_next(&g_in, ev, false)) return 1;

        bool pending = parser_pending(&g_in);
        int wait = timeout_ms;
        if (pending && (wait < 0 || wait > ESC_TIMEOUT_MS)) wait = ESC_TIMEOUT_MS;

        struct pollfd fds[2] = {
            {.fd = STDIN_FILENO, .events = POLLIN},
            {.fd = term_resize_fd(), .events = POLLIN},
        };
        nfds_t nfds = fds[1].fd >= 0 ? 2 : 1;

        int r = poll(fds, nfds, wait);
        if (r < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (r == 0) {
            /* Nothing more arrived: whatever is buffered is complete as-is. */
            if (pending && parser_next(&g_in, ev, true)) return 1;
            return 0;
        }
        if (nfds == 2 && (fds[1].revents & POLLIN)) {
            term_drain_resize();
            memset(ev, 0, sizeof *ev);
            ev->type = EV_RESIZE;
            return 1;
        }
        if (fds[0].revents & (POLLIN | POLLHUP | POLLERR)) {
            ssize_t k = read(STDIN_FILENO, g_in.buf + g_in.len, parser_space(&g_in));
            if (k < 0) {
                if (errno == EINTR || errno == EAGAIN) continue;
                return -1;
            }
            if (k == 0) return -1; /* EOF: terminal is gone */
            g_in.len += (size_t)k;
        }
    }
}

/* ------------------------------------------------------------------------ */
/* Description                                                               */
/* ------------------------------------------------------------------------ */

static_assert(KEY_SPECIAL > 0x10FFFF, "special keys must not collide with Unicode");

static const char *const special_names[] = {
    "Esc", "Enter",  "Tab",      "Backspace", "Up",     "Down", "Left", "Right", "Home",
    "End", "PageUp", "PageDown", "Insert",    "Delete", "F1",   "F2",   "F3",    "F4",
    "F5",  "F6",     "F7",       "F8",        "F9",     "F10",  "F11",  "F12",
};

static_assert(sizeof special_names / sizeof special_names[0] == KEY_SPECIAL_END - KEY_SPECIAL,
              "special_names must list every special key");

static size_t describe_mods(char *out, size_t size, size_t len, unsigned mods) {
    if (mods & MOD_CTRL) len = bprintf(out, size, len, "Ctrl+");
    if (mods & MOD_ALT) len = bprintf(out, size, len, "Alt+");
    if (mods & MOD_SHIFT) len = bprintf(out, size, len, "Shift+");
    if (mods & MOD_SUPER) len = bprintf(out, size, len, "Super+");
    return len;
}

static size_t describe_key(char *out, size_t size, size_t len, uint32_t key, unsigned mods) {
    len = describe_mods(out, size, len, mods);
    if (key >= KEY_SPECIAL && key < KEY_SPECIAL_END)
        return bprintf(out, size, len, "%s", special_names[key - KEY_SPECIAL]);
    if (key == ' ') return bprintf(out, size, len, "Space");
    if (key >= 'a' && key <= 'z' && (mods & (MOD_CTRL | MOD_ALT)))
        return bprintf(out, size, len, "%c", (char)(key - 'a' + 'A'));
    if (key < 0x20 || key == 0x7f || (key >= 0x80 && key < 0xA0) ||
        (key >= 0xE000 && key <= 0xF8FF)) /* control or private use */
        return bprintf(out, size, len, "U+%04X", (unsigned)key);
    char u[5];
    size_t ulen = utf8_encode(key, u);
    u[ulen] = '\0';
    return bprintf(out, size, len, "%s", u);
}

size_t input_describe(const InputEvent *ev, char *out, size_t size) {
    static const char *const buttons[] = {"Left",    "Middle",    "Right",     "Mouse",
                                          "WheelUp", "WheelDown", "WheelLeft", "WheelRight"};
    static const char *const actions[] = {"press", "release", "drag", "move"};
    size_t len = 0;
    if (size == 0) return 0;
    out[0] = '\0';

    switch (ev->type) {
    case EV_KEY: return describe_key(out, size, 0, ev->key, ev->mods);
    case EV_MOUSE:
        len = describe_mods(out, size, len, ev->mods);
        len = bprintf(out, size, len, "%s", buttons[ev->mouse.button]);
        if (ev->mouse.button < MOUSE_WHEEL_UP || ev->mouse.action != MOUSE_PRESS)
            len = bprintf(out, size, len, " %s", actions[ev->mouse.action]);
        return bprintf(out, size, len, " (%d,%d)", ev->mouse.x, ev->mouse.y);
    case EV_PASTE: return bprintf(out, size, 0, "Paste (%zu bytes)", ev->text_len);
    case EV_RESIZE: return bprintf(out, size, 0, "Resize");
    case EV_FOCUS: return bprintf(out, size, 0, ev->focused ? "Focus in" : "Focus out");
    case EV_UNKNOWN: return bprintf(out, size, 0, "Unknown sequence");
    case EV_NONE: break;
    }
    return bprintf(out, size, 0, "None");
}
