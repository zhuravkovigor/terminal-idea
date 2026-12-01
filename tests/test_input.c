/* Unit tests for the input parser (src/input.c). */
#include "input.h"

#include <stdio.h>
#include <string.h>

static int checks, failures;

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        checks++;                                                                                  \
        if (!(cond)) {                                                                             \
            failures++;                                                                            \
            fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond);               \
        }                                                                                          \
    } while (0)

/* String literal -> (pointer, length), keeps embedded NULs. */
#define S(lit) (lit), (sizeof(lit) - 1)

/* Feed bytes into a fresh parser and decode one event (force = 1). */
static int first_event(const char *bytes, size_t n, InputEvent *ev, size_t *left) {
    InputParser p;
    parser_init(&p);
    parser_feed(&p, bytes, n);
    int r = parser_next(&p, ev, 1);
    *left = p.len;
    parser_free(&p);
    ev->text = nullptr; /* would dangle */
    return r;
}

static void expect_key(int line, const char *bytes, size_t n, uint32_t key, unsigned mods) {
    InputEvent ev;
    size_t left;
    int r = first_event(bytes, n, &ev, &left);
    checks++;
    if (r != 1 || ev.type != EV_KEY || ev.key != key || ev.mods != mods || left != 0) {
        failures++;
        fprintf(
            stderr, "%s:%d: got r=%d type=%d key=0x%x mods=%u left=%zu; want key=0x%x mods=%u\n",
            __FILE__, line, r, (int)ev.type, (unsigned)ev.key, ev.mods, left, (unsigned)key, mods);
    }
}
#define EXPECT_KEY(lit, key, mods) expect_key(__LINE__, S(lit), (key), (mods))

static void expect_desc(int line, const char *bytes, size_t n, const char *want) {
    InputEvent ev;
    size_t left;
    char got[128];
    first_event(bytes, n, &ev, &left);
    input_describe(&ev, got, sizeof got);
    checks++;
    if (strcmp(got, want) != 0) {
        failures++;
        fprintf(stderr, "%s:%d: describe: got \"%s\", want \"%s\"\n", __FILE__, line, got, want);
    }
}
#define EXPECT_DESC(lit, want) expect_desc(__LINE__, S(lit), (want))

static void test_plain_and_control(void) {
    EXPECT_KEY("a", 'a', 0);
    EXPECT_KEY("A", 'A', 0);
    EXPECT_KEY("\x01", 'a', MOD_CTRL);
    EXPECT_KEY("\x11", 'q', MOD_CTRL);
    EXPECT_KEY("\x13", 's', MOD_CTRL);
    EXPECT_KEY("\x1a", 'z', MOD_CTRL);
    EXPECT_KEY("\x1f", '/', MOD_CTRL);
    EXPECT_KEY("\x00", ' ', MOD_CTRL);
    EXPECT_KEY("\r", KEY_ENTER, 0);
    EXPECT_KEY("\t", KEY_TAB, 0);
    EXPECT_KEY("\x7f", KEY_BACKSPACE, 0);
    EXPECT_KEY("\x1b", KEY_ESC, 0);
}

static void test_csi_and_ss3(void) {
    EXPECT_KEY("\x1b[A", KEY_UP, 0);
    EXPECT_KEY("\x1b[B", KEY_DOWN, 0);
    EXPECT_KEY("\x1b[1;5C", KEY_RIGHT, MOD_CTRL);
    EXPECT_KEY("\x1b[1;6D", KEY_LEFT, MOD_CTRL | MOD_SHIFT);
    EXPECT_KEY("\x1b[1;3H", KEY_HOME, MOD_ALT);
    EXPECT_KEY("\x1b[F", KEY_END, 0);
    EXPECT_KEY("\x1bOA", KEY_UP, 0);
    EXPECT_KEY("\x1bOP", KEY_F1, 0);
    EXPECT_KEY("\x1b[1;2P", KEY_F1, MOD_SHIFT);
    EXPECT_KEY("\x1b[13~", KEY_F3, 0);
    EXPECT_KEY("\x1b[15;2~", KEY_F5, MOD_SHIFT);
    EXPECT_KEY("\x1b[24~", KEY_F12, 0);
    EXPECT_KEY("\x1b[2~", KEY_INSERT, 0);
    EXPECT_KEY("\x1b[3~", KEY_DELETE, 0);
    EXPECT_KEY("\x1b[3;5~", KEY_DELETE, MOD_CTRL);
    EXPECT_KEY("\x1b[5~", KEY_PAGE_UP, 0);
    EXPECT_KEY("\x1b[6~", KEY_PAGE_DOWN, 0);
    EXPECT_KEY("\x1b[Z", KEY_TAB, MOD_SHIFT);
    EXPECT_KEY("\x1b[[A", KEY_F1, 0);            /* Linux console */
    EXPECT_KEY("\x1b[3^", KEY_DELETE, MOD_CTRL); /* rxvt */
    EXPECT_KEY("\x1bOa", KEY_UP, MOD_CTRL);      /* rxvt */
}

static void test_alt(void) {
    EXPECT_KEY("\x1bx", 'x', MOD_ALT);
    EXPECT_KEY("\x1bX", 'x', MOD_ALT | MOD_SHIFT);
    EXPECT_KEY("\x1b\x7f", KEY_BACKSPACE, MOD_ALT);
    EXPECT_KEY("\x1b\xd1\x8f", 0x44F, MOD_ALT); /* Alt+я */
}

static void test_kitty_and_modify_other_keys(void) {
    EXPECT_KEY("\x1b[97;5u", 'a', MOD_CTRL);
    EXPECT_KEY("\x1b[97;6u", 'a', MOD_CTRL | MOD_SHIFT);
    EXPECT_KEY("\x1b[97:65;6u", 'a', MOD_CTRL | MOD_SHIFT); /* with shifted-key sub-param */
    EXPECT_KEY("\x1b[97;69u", 'a', MOD_CTRL);               /* Caps Lock bit ignored */
    EXPECT_KEY("\x1b[105;5u", 'i', MOD_CTRL);               /* distinct from Tab */
    EXPECT_KEY("\x1b[27u", KEY_ESC, 0);
    EXPECT_KEY("\x1b[13;5u", KEY_ENTER, MOD_CTRL);
    EXPECT_KEY("\x1b[57414u", KEY_ENTER, 0); /* keypad Enter */
    EXPECT_KEY("\x1b[27;6;65~", 'a', MOD_CTRL | MOD_SHIFT);
    EXPECT_KEY("\x1b[27;5;13~", KEY_ENTER, MOD_CTRL);
}

static void test_utf8(void) {
    EXPECT_KEY("я", 0x44F, 0);
    EXPECT_KEY("€", 0x20AC, 0);
    EXPECT_KEY("😀", 0x1F600, 0);
    EXPECT_KEY("\xff", 0xFFFD, 0);
    EXPECT_KEY("\xc0", 0xFFFD, 0);         /* never valid as a lead byte */
    EXPECT_KEY("\xe0\x80\xaf", 0xFFFD, 0); /* overlong encoding of '/' */
    EXPECT_KEY("\xed\xa0\x80", 0xFFFD, 0); /* UTF-16 surrogate */
}

static void test_incremental(void) {
    InputParser p;
    InputEvent ev;
    parser_init(&p);

    /* An escape sequence arriving in pieces */
    parser_feed(&p, S("\x1b"));
    CHECK(parser_next(&p, &ev, 0) == 0);
    CHECK(parser_pending(&p));
    parser_feed(&p, S("[1;5"));
    CHECK(parser_next(&p, &ev, 0) == 0);
    parser_feed(&p, S("A"));
    CHECK(parser_next(&p, &ev, 0) == 1 && ev.key == KEY_UP && ev.mods == MOD_CTRL);
    CHECK(p.len == 0);

    /* UTF-8 split across reads */
    parser_feed(&p, S("\xd1"));
    CHECK(parser_next(&p, &ev, 0) == 0);
    parser_feed(&p, S("\x8f"));
    CHECK(parser_next(&p, &ev, 0) == 1 && ev.key == 0x44F);

    /* ESC [ with nothing after it: Alt+[ once the timeout expires */
    parser_feed(&p, S("\x1b["));
    CHECK(parser_next(&p, &ev, 0) == 0);
    CHECK(parser_next(&p, &ev, 1) == 1 && ev.key == '[' && ev.mods == MOD_ALT);

    /* Several events in one read */
    parser_feed(&p, S("ab\x1b[B"));
    CHECK(parser_next(&p, &ev, 0) == 1 && ev.key == 'a');
    CHECK(parser_next(&p, &ev, 0) == 1 && ev.key == 'b');
    CHECK(parser_next(&p, &ev, 0) == 1 && ev.key == KEY_DOWN);
    CHECK(parser_next(&p, &ev, 0) == 0);

    /* Unknown but well-formed sequence is consumed as one event */
    parser_feed(&p, S("\x1b[99xq"));
    CHECK(parser_next(&p, &ev, 0) == 1 && ev.type == EV_UNKNOWN && ev.raw_len == 5);
    CHECK(parser_next(&p, &ev, 0) == 1 && ev.key == 'q');

    /* Raw bytes are recorded */
    parser_feed(&p, S("\x1b[3~"));
    CHECK(parser_next(&p, &ev, 0) == 1 && ev.raw_len == 4 && memcmp(ev.raw, "\x1b[3~", 4) == 0);

    parser_free(&p);
}

static void test_paste(void) {
    InputParser p;
    InputEvent ev;
    parser_init(&p);

    parser_feed(&p, S("\x1b[200~hello\r\nworld\rend\x1b[201~x"));
    CHECK(parser_next(&p, &ev, 0) == 1 && ev.type == EV_PASTE);
    CHECK(ev.text_len == 15 && strcmp(ev.text, "hello\nworld\nend") == 0);
    CHECK(parser_next(&p, &ev, 0) == 1 && ev.key == 'x');

    /* End marker split across reads */
    parser_feed(&p, S("\x1b[200~ab\x1b[2"));
    CHECK(parser_next(&p, &ev, 0) == 0);
    CHECK(!parser_pending(&p)); /* inside a paste: no Esc timeout */
    parser_feed(&p, S("01~"));
    CHECK(parser_next(&p, &ev, 0) == 1 && ev.type == EV_PASTE && strcmp(ev.text, "ab") == 0);

    /* Escape sequences inside a paste are text, not keys */
    parser_feed(&p, S("\x1b[200~\x1b[A\x1b[201~"));
    CHECK(parser_next(&p, &ev, 0) == 1 && ev.type == EV_PASTE && strcmp(ev.text, "\x1b[A") == 0);

    /* \r and \n split across reads still make one newline */
    parser_feed(&p, S("\x1b[200~a\r"));
    CHECK(parser_next(&p, &ev, 0) == 0);
    parser_feed(&p, S("\nb\x1b[201~"));
    CHECK(parser_next(&p, &ev, 0) == 1 && strcmp(ev.text, "a\nb") == 0);

    /* Empty paste */
    parser_feed(&p, S("\x1b[200~\x1b[201~"));
    CHECK(parser_next(&p, &ev, 0) == 1 && ev.type == EV_PASTE && ev.text_len == 0 &&
          ev.text[0] == '\0');

    /* Paste larger than the parser buffer */
    parser_feed(&p, S("\x1b[200~"));
    size_t total = 0;
    char chunk[1000];
    memset(chunk, 'z', sizeof chunk);
    for (int i = 0; i < 20; i++) {
        parser_feed(&p, chunk, sizeof chunk);
        total += sizeof chunk;
        CHECK(parser_next(&p, &ev, 0) == 0);
    }
    parser_feed(&p, S("\x1b[201~"));
    CHECK(parser_next(&p, &ev, 0) == 1 && ev.type == EV_PASTE && ev.text_len == total);

    parser_free(&p);
}

static void test_mouse(void) {
    InputEvent ev;
    size_t left;

    CHECK(first_event(S("\x1b[<0;10;5M"), &ev, &left) == 1 && ev.type == EV_MOUSE);
    CHECK(ev.mouse.button == MOUSE_LEFT && ev.mouse.action == MOUSE_PRESS);
    CHECK(ev.mouse.x == 9 && ev.mouse.y == 4 && ev.mods == 0 && left == 0);

    first_event(S("\x1b[<0;10;5m"), &ev, &left);
    CHECK(ev.mouse.button == MOUSE_LEFT && ev.mouse.action == MOUSE_RELEASE);

    first_event(S("\x1b[<32;3;4M"), &ev, &left);
    CHECK(ev.mouse.button == MOUSE_LEFT && ev.mouse.action == MOUSE_DRAG);

    first_event(S("\x1b[<35;5;5M"), &ev, &left);
    CHECK(ev.mouse.button == MOUSE_NONE && ev.mouse.action == MOUSE_MOVE);

    first_event(S("\x1b[<2;1;1M"), &ev, &left);
    CHECK(ev.mouse.button == MOUSE_RIGHT);

    first_event(S("\x1b[<64;1;1M"), &ev, &left);
    CHECK(ev.mouse.button == MOUSE_WHEEL_UP);

    first_event(S("\x1b[<65;1;1M"), &ev, &left);
    CHECK(ev.mouse.button == MOUSE_WHEEL_DOWN);

    first_event(S("\x1b[<16;2;2M"), &ev, &left);
    CHECK(ev.mouse.button == MOUSE_LEFT && ev.mods == MOD_CTRL);

    /* Legacy X10 encoding */
    CHECK(first_event(S("\x1b[M !!"), &ev, &left) == 1 && ev.type == EV_MOUSE);
    CHECK(ev.mouse.button == MOUSE_LEFT && ev.mouse.x == 0 && ev.mouse.y == 0 && left == 0);
}

static void test_focus(void) {
    InputEvent ev;
    size_t left;
    CHECK(first_event(S("\x1b[I"), &ev, &left) == 1 && ev.type == EV_FOCUS && ev.focused == 1);
    CHECK(first_event(S("\x1b[O"), &ev, &left) == 1 && ev.type == EV_FOCUS && ev.focused == 0);
}

static void test_describe(void) {
    EXPECT_DESC("a", "a");
    EXPECT_DESC("A", "A");
    EXPECT_DESC("\x01", "Ctrl+A");
    EXPECT_DESC("\x1b[1;6D", "Ctrl+Shift+Left");
    EXPECT_DESC("\x1b[97;6u", "Ctrl+Shift+A");
    EXPECT_DESC("\x1bx", "Alt+X");
    EXPECT_DESC(" ", "Space");
    EXPECT_DESC("\x00", "Ctrl+Space");
    EXPECT_DESC("я", "я");
    EXPECT_DESC("\x1b[15~", "F5");
    EXPECT_DESC("\x1b", "Esc");
    EXPECT_DESC("\x1b[<0;10;5M", "Left press (9,4)");
    EXPECT_DESC("\x1b[<64;1;1M", "WheelUp (0,0)");
    EXPECT_DESC("\x1b[I", "Focus in");
}

int main(void) {
    test_plain_and_control();
    test_csi_and_ss3();
    test_alt();
    test_kitty_and_modify_other_keys();
    test_utf8();
    test_incremental();
    test_paste();
    test_mouse();
    test_focus();
    test_describe();

    printf("test_input: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
