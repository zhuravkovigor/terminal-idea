#ifndef TED_INPUT_H
#define TED_INPUT_H

#include <stddef.h>
#include <stdint.h>

/*
 * A key is a single uint32_t: either a Unicode code point ('a', 'я', ...) or one
 * of the special keys below, which live above the Unicode range.
 *
 * Normalisation rules (so keymaps can be simple):
 *   - Ctrl/Alt + letter is always reported as the lowercase letter, with
 *     MOD_SHIFT added if Shift was held:  Ctrl+Shift+A -> key 'a', CTRL|SHIFT.
 *   - Plain typed text keeps its case and has no MOD_SHIFT: 'A', mods 0.
 */
enum {
    KEY_SPECIAL = 0x110000,
    KEY_ESC = KEY_SPECIAL,
    KEY_ENTER,
    KEY_TAB,
    KEY_BACKSPACE,
    KEY_UP,
    KEY_DOWN,
    KEY_LEFT,
    KEY_RIGHT,
    KEY_HOME,
    KEY_END,
    KEY_PAGE_UP,
    KEY_PAGE_DOWN,
    KEY_INSERT,
    KEY_DELETE,
    KEY_F1,
    KEY_F2,
    KEY_F3,
    KEY_F4,
    KEY_F5,
    KEY_F6,
    KEY_F7,
    KEY_F8,
    KEY_F9,
    KEY_F10,
    KEY_F11,
    KEY_F12,
    KEY_SPECIAL_END
};

enum {
    MOD_SHIFT = 1u << 0,
    MOD_ALT = 1u << 1,
    MOD_CTRL = 1u << 2,
    MOD_SUPER = 1u << 3,
};

typedef enum {
    EV_NONE,
    EV_KEY,
    EV_MOUSE,
    EV_PASTE,  /* bracketed paste: text/text_len */
    EV_RESIZE, /* terminal resized: query term_get_size() */
    EV_FOCUS,  /* focused = true (gained) or false (lost) */
    EV_UNKNOWN /* a well-formed but unsupported escape sequence (see raw) */
} EventType;

typedef enum {
    MOUSE_LEFT,
    MOUSE_MIDDLE,
    MOUSE_RIGHT,
    MOUSE_NONE,
    MOUSE_WHEEL_UP,
    MOUSE_WHEEL_DOWN,
    MOUSE_WHEEL_LEFT,
    MOUSE_WHEEL_RIGHT,
} MouseButton;

typedef enum { MOUSE_PRESS, MOUSE_RELEASE, MOUSE_DRAG, MOUSE_MOVE } MouseAction;

#define INPUT_RAW_MAX 32

typedef struct {
    EventType type;
    uint32_t key;  /* EV_KEY */
    unsigned mods; /* EV_KEY, EV_MOUSE: MOD_* bits */
    struct {
        int x, y; /* 0-based cell coordinates */
        MouseButton button;
        MouseAction action;
    } mouse;
    bool focused;                     /* EV_FOCUS */
    const char *text;                 /* EV_PASTE: NUL-terminated, newlines normalised to \n; */
    size_t text_len;                  /*           valid until the next parser/input call   */
    unsigned char raw[INPUT_RAW_MAX]; /* bytes the event was decoded from (debugging) */
    size_t raw_len;
} InputEvent;

/* ---- Pure parser: bytes in, events out. No I/O, fully unit-testable. ---- */

#define INPUT_BUF_SIZE 4096

typedef struct {
    unsigned char buf[INPUT_BUF_SIZE];
    size_t len;
    bool in_paste;
    char *paste;
    size_t paste_len, paste_cap;
    bool paste_last_cr;
} InputParser;

void parser_init(InputParser *p);
void parser_free(InputParser *p);

/* Append bytes; returns how many fit (see parser_space()). */
size_t parser_feed(InputParser *p, const void *data, size_t n);
size_t parser_space(const InputParser *p);

/* True if there are buffered bytes that may be an incomplete sequence. */
bool parser_pending(const InputParser *p);

/*
 * Decode the next event. Returns true and fills *ev, or false if more bytes are needed.
 * force = true means "no more bytes are coming soon": a lone ESC becomes the Esc
 * key, ESC [ becomes Alt+[, a truncated UTF-8 sequence becomes U+FFFD.
 */
[[nodiscard]] bool parser_next(InputParser *p, InputEvent *ev, bool force);

/* ---- Reading from the terminal (stdin + resize notifications). ---- */

void input_init(void);
void input_free(void);

/*
 * Wait up to timeout_ms (-1 = forever) for an event.
 * Returns 1 = event, 0 = timeout, -1 = EOF or error.
 */
[[nodiscard]] int input_read(InputEvent *ev, int timeout_ms);

/* Human-readable description, e.g. "Ctrl+Shift+Left". Returns its length. */
size_t input_describe(const InputEvent *ev, char *out, size_t size);

#endif
