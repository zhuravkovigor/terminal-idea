/* Tests for editing behaviour (src/editor.c) and line layout (src/layout.c),
 * driven by input events without a terminal. */
#include "editor.h"
#include "layout.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int checks, failures;

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        checks++;                                                                                  \
        if (!(cond)) {                                                                             \
            failures++;                                                                            \
            fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond);               \
        }                                                                                          \
    } while (0)

/* ---- Helpers ------------------------------------------------------------ */

static Editor *open_text(const char *text) {
    Editor *e = editor_new(nullptr, text, strlen(text));
    editor_resize(e, 10, 40);
    return e;
}

static void key(Editor *e, uint32_t k, unsigned mods) {
    InputEvent ev = {.type = EV_KEY, .key = k, .mods = mods};
    editor_handle(e, &ev);
}

static void press(Editor *e, uint32_t k, int times) {
    while (times-- > 0) key(e, k, 0);
}

static void type(Editor *e, const char *s) {
    for (size_t i = 0; s[i];) { /* one UTF-8 character per key event */
        if (s[i] == '\n' || s[i] == '\t') {
            key(e, s[i] == '\n' ? KEY_ENTER : KEY_TAB, 0);
            i++;
            continue;
        }
        uint32_t cp = (unsigned char)s[i];
        size_t n = cp >= 0xF0 ? 4 : cp >= 0xE0 ? 3 : cp >= 0xC0 ? 2 : 1;
        if (n > 1) cp &= 0x7Fu >> n; /* payload bits of the lead byte */
        for (size_t k = 1; k < n; k++) cp = (cp << 6) | ((unsigned char)s[i + k] & 0x3Fu);
        key(e, cp, 0);
        i += n;
    }
}

static bool text_is(Editor *e, const char *want) {
    char *got = buffer_text(editor_buffer(e), 0, SIZE_MAX);
    bool ok = strcmp(got, want) == 0;
    if (!ok) fprintf(stderr, "  text: got \"%s\", want \"%s\"\n", got, want);
    free(got);
    return ok;
}

static bool cursor_is(Editor *e, size_t want) {
    bool ok = editor_cursor(e) == want;
    if (!ok) fprintf(stderr, "  cursor: got %zu, want %zu\n", editor_cursor(e), want);
    return ok;
}

/* Draw a frame and return its text (caller frees). The size must match the
 * last editor_resize(): resizing re-scrolls the view to the cursor. */
static char *frame(Editor *e, int rows, int cols) {
    Screen *s = screen_new(rows, cols);
    editor_draw(e, s);
    Str out = {};
    screen_dump(s, &out);
    screen_free(s);
    return out.data;
}

/* ---- Layout ------------------------------------------------------------- */

static void test_layout(void) {
    const char *s = "a\tя漢e\xcc\x81x"; /* a, tab, я(2 bytes), 漢(3), e+◌́(3), x */
    size_t n = strlen(s);
    CHECK(layout_col_of(s, n, 0, 4) == 0);
    CHECK(layout_col_of(s, n, 1, 4) == 1);  /* tab starts at column 1 */
    CHECK(layout_col_of(s, n, 2, 4) == 4);  /* ...and ends at the tab stop */
    CHECK(layout_col_of(s, n, 4, 4) == 5);  /* 漢 after я */
    CHECK(layout_col_of(s, n, 7, 4) == 7);  /* é after a wide char */
    CHECK(layout_col_of(s, n, 10, 4) == 8); /* x */
    CHECK(layout_col_of(s, n, n, 4) == 9);
    CHECK(layout_byte_at(s, n, 2, 4) == 1); /* inside the tab */
    CHECK(layout_byte_at(s, n, 6, 4) == 4); /* right half of 漢 */
    CHECK(layout_byte_at(s, n, 99, 4) == n);
    CHECK(layout_next_boundary(s, n, 7) == 10); /* over e + combining mark */
    CHECK(layout_prev_boundary(s, n, 10) == 7);
    CHECK(layout_next_boundary(s, n, 8) == 10); /* from inside a cluster */

    const char *w = "foo bar.baz  qux";
    size_t wn = strlen(w), p = 0;
    size_t right[] = {3, 7, 8, 11, 16, 16};
    for (size_t i = 0; i < sizeof right / sizeof right[0]; i++) {
        p = layout_word_right(w, wn, p);
        CHECK(p == right[i]);
    }
    size_t from, to;
    layout_word_bounds(w, wn, 5, &from, &to);
    CHECK(from == 4 && to == 7); /* "bar" */
    layout_word_bounds(w, wn, 7, &from, &to);
    CHECK(from == 7 && to == 8); /* "." */
    layout_word_bounds(w, wn, 12, &from, &to);
    CHECK(from == 11 && to == 13); /* the blanks */
    layout_word_bounds(w, wn, wn, &from, &to);
    CHECK(from == 13 && to == 16); /* end of line: the last word */

    size_t left[] = {13, 8, 7, 4, 0, 0};
    for (size_t i = 0; i < sizeof left / sizeof left[0]; i++) {
        p = layout_word_left(w, wn, p);
        CHECK(p == left[i]);
    }
}

/* ---- Editing ------------------------------------------------------------ */

static void test_typing_and_enter(void) {
    Editor *e = open_text("    int x;");
    key(e, KEY_END, 0);
    key(e, KEY_ENTER, 0); /* keeps the indentation */
    type(e, "y = 1;");
    CHECK(text_is(e, "    int x;\n    y = 1;"));
    CHECK(cursor_is(e, 21));
    CHECK(buffer_is_modified(editor_buffer(e)));

    key(e, KEY_HOME, MOD_CTRL);
    type(e, "// привет\n");
    CHECK(text_is(e, "// привет\n    int x;\n    y = 1;"));
    editor_free(e);
}

static void test_backspace_delete_join(void) {
    Editor *e = open_text("ab\ncd");
    key(e, KEY_DOWN, 0); /* line 1, column 0 */
    key(e, KEY_BACKSPACE, 0);
    CHECK(text_is(e, "abcd") && cursor_is(e, 2));
    key(e, KEY_DELETE, 0);
    CHECK(text_is(e, "abd"));
    key(e, KEY_END, 0);
    key(e, KEY_DELETE, 0); /* nothing after the last character */
    CHECK(text_is(e, "abd"));
    key(e, KEY_HOME, MOD_CTRL);
    key(e, KEY_BACKSPACE, 0); /* nothing before the start */
    CHECK(text_is(e, "abd") && cursor_is(e, 0));
    editor_free(e);
}

static void test_vertical_keeps_column(void) {
    Editor *e = open_text("abcdef\nab\nabcdef");
    press(e, KEY_RIGHT, 5);
    key(e, KEY_DOWN, 0);
    CHECK(cursor_is(e, 9)); /* end of "ab" */
    key(e, KEY_DOWN, 0);
    CHECK(cursor_is(e, 15)); /* back to column 5 */
    key(e, KEY_DOWN, 0);     /* last line: go to its end */
    CHECK(cursor_is(e, 16));
    key(e, KEY_UP, MOD_CTRL);
    editor_free(e);

    /* Columns, not bytes: wide and Cyrillic characters line up visually. */
    e = open_text("漢字x\nабвгд");
    press(e, KEY_RIGHT, 2); /* column 4 */
    key(e, KEY_DOWN, 0);
    CHECK(cursor_is(e, 8 + 8)); /* after "абвг" (4 x 2 bytes) */
    editor_free(e);
}

static void test_home_end_words(void) {
    Editor *e = open_text("    foo(bar, baz);");
    key(e, KEY_END, 0);
    CHECK(cursor_is(e, 18));
    key(e, KEY_HOME, 0);
    CHECK(cursor_is(e, 4)); /* first non-blank */
    key(e, KEY_HOME, 0);
    CHECK(cursor_is(e, 0));
    key(e, KEY_HOME, 0);
    CHECK(cursor_is(e, 4));
    key(e, KEY_RIGHT, MOD_CTRL);
    CHECK(cursor_is(e, 7)); /* end of "foo" */
    key(e, KEY_RIGHT, MOD_CTRL);
    CHECK(cursor_is(e, 8)); /* "(" */
    key(e, KEY_BACKSPACE, MOD_CTRL);
    CHECK(text_is(e, "    foobar, baz);"));
    key(e, KEY_DELETE, MOD_CTRL);
    CHECK(text_is(e, "    foo, baz);"));
    editor_free(e);
}

static void test_unicode_cursor(void) {
    Editor *e = open_text("aяe\xcc\x81z");
    press(e, KEY_RIGHT, 2);
    CHECK(cursor_is(e, 3)); /* over я (2 bytes) */
    key(e, KEY_RIGHT, 0);
    CHECK(cursor_is(e, 6)); /* over e + combining mark */
    key(e, KEY_BACKSPACE, 0);
    CHECK(text_is(e, "aяz")); /* the whole cluster goes */
    key(e, KEY_BACKSPACE, 0);
    CHECK(text_is(e, "az"));
    editor_free(e);
}

static void test_indentation(void) {
    Editor *e = open_text("x");
    key(e, KEY_TAB, 0);
    CHECK(text_is(e, "    x"));
    type(e, "ab");
    key(e, KEY_TAB, 0); /* to the next tab stop */
    CHECK(text_is(e, "    ab  x"));
    key(e, KEY_TAB, MOD_SHIFT);
    CHECK(text_is(e, "ab  x") && cursor_is(e, 4));
    editor_free(e);

    /* Backspace in space indentation goes back a whole indent level. */
    e = open_text("        x");
    press(e, KEY_RIGHT, 8);
    key(e, KEY_BACKSPACE, 0);
    CHECK(text_is(e, "    x"));
    editor_free(e);

    /* A tab-indented file gets tabs. */
    e = open_text("\tint a;\n\tint b;\n");
    key(e, KEY_END, 0);
    key(e, KEY_ENTER, 0);
    key(e, KEY_TAB, 0);
    CHECK(text_is(e, "\tint a;\n\t\t\n\tint b;\n"));
    editor_free(e);
}

static void test_crlf(void) {
    Editor *e = open_text("a\r\nb\r\n");
    key(e, KEY_END, 0);
    CHECK(cursor_is(e, 1)); /* before the \r */
    key(e, KEY_ENTER, 0);
    CHECK(text_is(e, "a\r\n\r\nb\r\n"));
    key(e, KEY_BACKSPACE, 0); /* removes the whole \r\n */
    CHECK(text_is(e, "a\r\nb\r\n"));
    InputEvent paste = {.type = EV_PASTE, .text = "x\ny", .text_len = 3};
    editor_handle(e, &paste);
    CHECK(text_is(e, "ax\r\ny\r\nb\r\n"));
    key(e, KEY_RIGHT, 0); /* from end of line to the next line, skipping \r\n */
    CHECK(cursor_is(e, 7));
    editor_free(e);
}

static void test_undo_redo_keys(void) {
    Editor *e = open_text("");
    type(e, "hello world");
    key(e, 'z', MOD_CTRL);
    CHECK(text_is(e, "hello") && cursor_is(e, 5));
    key(e, 'y', MOD_CTRL);
    CHECK(text_is(e, "hello world"));
    key(e, 'z', MOD_CTRL);
    key(e, 'z', MOD_CTRL | MOD_SHIFT); /* Ctrl+Shift+Z redoes too */
    CHECK(text_is(e, "hello world"));

    /* Typing after moving the cursor is a separate step. */
    key(e, KEY_HOME, 0);
    type(e, ">");
    key(e, 'z', MOD_CTRL);
    CHECK(text_is(e, "hello world"));

    /* Paste is one step. */
    InputEvent paste = {.type = EV_PASTE, .text = "one two\nthree", .text_len = 13};
    editor_handle(e, &paste);
    key(e, 'z', MOD_CTRL);
    CHECK(text_is(e, "hello world"));
    editor_free(e);
}

static void test_save_and_quit(void) {
    char dir[] = "/tmp/ted-editor-test-XXXXXX";
    if (!mkdtemp(dir)) {
        CHECK(0);
        return;
    }
    char path[256];
    snprintf(path, sizeof path, "%s/new.c", dir);

    Editor *e = editor_open(path); /* does not exist yet */
    CHECK(e != nullptr);
    editor_resize(e, 10, 40);
    type(e, "int main(void) {}\n");

    /* Unsaved changes: the first Ctrl+Q only warns. */
    key(e, 'q', MOD_CTRL);
    CHECK(!editor_should_quit(e) && strstr(editor_message(e), "Unsaved") != nullptr);
    key(e, KEY_LEFT, 0); /* any other key disarms it */
    key(e, 'q', MOD_CTRL);
    CHECK(!editor_should_quit(e));

    key(e, 's', MOD_CTRL);
    CHECK(strstr(editor_message(e), "Saved new.c") != nullptr);
    CHECK(!buffer_is_modified(editor_buffer(e)));
    FILE *f = fopen(path, "r");
    char got[64] = {};
    CHECK(f && fread(got, 1, sizeof got - 1, f) == 18 && strcmp(got, "int main(void) {}\n") == 0);
    if (f) fclose(f);

    key(e, 'q', MOD_CTRL); /* saved: quits at once */
    CHECK(editor_should_quit(e));
    editor_free(e);

    /* Untitled buffers cannot be saved yet: a clear message, no crash. */
    e = open_text("");
    type(e, "x");
    key(e, 's', MOD_CTRL);
    CHECK(strstr(editor_message(e), "No file name") != nullptr);
    key(e, 'q', MOD_CTRL);
    key(e, 'q', MOD_CTRL); /* second Ctrl+Q quits without saving */
    CHECK(editor_should_quit(e));
    editor_free(e);

    unlink(path);
    rmdir(dir);
}

static void test_scrolling_and_mouse(void) {
    Str text = {};
    for (int i = 1; i <= 30; i++) str_printf(&text, "line %d\n", i);
    Editor *e = editor_new(nullptr, text.data, text.len);
    editor_resize(e, 10, 40);
    str_free(&text);

    key(e, KEY_END, MOD_CTRL); /* to the end: the view follows */
    char *f = frame(e, 10, 40);
    CHECK(strstr(f, "30 line 30") != nullptr && strstr(f, "Ln 31, Col 1") != nullptr);
    CHECK(strstr(f, " 1 line 1\n") == nullptr);
    free(f);

    /* Mouse wheel scrolls without moving the cursor. */
    InputEvent wheel = {.type = EV_MOUSE, .mouse = {.button = MOUSE_WHEEL_UP}};
    for (int i = 0; i < 10; i++) editor_handle(e, &wheel);
    f = frame(e, 10, 40);
    CHECK(strncmp(f, "  1 line 1", 10) == 0);
    free(f);
    CHECK(cursor_is(e, buffer_length(editor_buffer(e))));

    /* Click: row 2, column 3 of the text (the gutter is 4 columns wide). */
    InputEvent click = {.type = EV_MOUSE, .mouse = {.x = 4 + 3, .y = 2, .button = MOUSE_LEFT}};
    editor_handle(e, &click);
    CHECK(cursor_is(e, buffer_line_start(editor_buffer(e), 2) + 3));
    editor_free(e);
}

static void test_horizontal_scroll(void) {
    Editor *e = open_text("0123456789abcdefghijklmnopqrstuvwxyz-END");
    editor_resize(e, 4, 20);
    key(e, KEY_END, 0);
    char *f = frame(e, 4, 20); /* 16 text columns */
    CHECK(strstr(f, "-END") != nullptr && strstr(f, "0123") == nullptr);
    free(f);
    key(e, KEY_HOME, 0);
    f = frame(e, 4, 20);
    CHECK(strstr(f, "0123") != nullptr);
    free(f);
    editor_free(e);
}

static void test_status_bar(void) {
    Editor *e = open_text("abc");
    editor_resize(e, 4, 60);
    char *f = frame(e, 4, 60);
    CHECK(strstr(f, "[untitled]") != nullptr && strstr(f, "Ln 1, Col 1") != nullptr);
    CHECK(strstr(f, "●") == nullptr);
    free(f);
    type(e, "x");
    f = frame(e, 4, 60);
    CHECK(strstr(f, "[untitled] ●") != nullptr && strstr(f, "Ln 1, Col 2") != nullptr);
    free(f);
    editor_free(e);
}

/* ---- Selection and clipboard ---------------------------------------------- */

static bool sel_is(Editor *e, size_t from, size_t to) {
    size_t a = 0, b = 0;
    bool has = editor_selection(e, &a, &b);
    bool ok = from == to ? !has : has && a == from && b == to;
    if (!ok)
        fprintf(stderr, "  selection: got %s[%zu, %zu), want [%zu, %zu)\n", has ? "" : "none ", a,
                b, from, to);
    return ok;
}

static void mouse(Editor *e, MouseAction action, int x, int y, unsigned mods) {
    InputEvent ev = {.type = EV_MOUSE,
                     .mods = mods,
                     .mouse = {.x = x, .y = y, .button = MOUSE_LEFT, .action = action}};
    editor_handle(e, &ev);
}

static void test_shift_selection(void) {
    Editor *e = open_text("abcdef\nghij");
    key(e, KEY_RIGHT, MOD_SHIFT);
    key(e, KEY_RIGHT, MOD_SHIFT);
    key(e, KEY_RIGHT, MOD_SHIFT);
    CHECK(sel_is(e, 0, 3));
    type(e, "X"); /* typing replaces the selection */
    CHECK(text_is(e, "Xdef\nghij") && sel_is(e, 0, 0));
    key(e, 'z', MOD_CTRL); /* ...as one undo step */
    CHECK(text_is(e, "abcdef\nghij"));

    /* Left / Right collapse to the selection's edges. */
    key(e, KEY_HOME, MOD_CTRL);
    key(e, KEY_RIGHT, 0);
    key(e, KEY_END, MOD_SHIFT);
    CHECK(sel_is(e, 1, 6));
    key(e, KEY_LEFT, 0);
    CHECK(cursor_is(e, 1) && sel_is(e, 0, 0));
    key(e, KEY_END, MOD_SHIFT);
    key(e, KEY_RIGHT, 0);
    CHECK(cursor_is(e, 6));

    /* Across lines, then Backspace deletes the selection. */
    key(e, KEY_HOME, MOD_CTRL);
    press(e, KEY_RIGHT, 2);
    key(e, KEY_DOWN, MOD_SHIFT);
    CHECK(sel_is(e, 2, 9));
    key(e, KEY_BACKSPACE, 0);
    CHECK(text_is(e, "abij") && cursor_is(e, 2));

    /* Ctrl+A, Esc */
    key(e, 'a', MOD_CTRL);
    CHECK(sel_is(e, 0, 4));
    key(e, KEY_ESC, 0);
    CHECK(sel_is(e, 0, 0));
    key(e, 'a', MOD_CTRL);
    key(e, KEY_DELETE, 0);
    CHECK(text_is(e, ""));
    editor_free(e);
}

static void test_copy_cut_paste(void) {
    Editor *e = open_text("one two\nthree\n");
    const char *clip;
    size_t clip_len;
    CHECK(!editor_take_copy(e, &clip, &clip_len));

    key(e, KEY_RIGHT, MOD_CTRL | MOD_SHIFT); /* select "one" */
    key(e, 'c', MOD_CTRL);
    CHECK(editor_take_copy(e, &clip, &clip_len) && clip_len == 3 && memcmp(clip, "one", 3) == 0);
    CHECK(!editor_take_copy(e, &clip, &clip_len)); /* only once */
    CHECK(strstr(editor_message(e), "Copied 3 characters") != nullptr);

    key(e, KEY_END, MOD_CTRL);
    key(e, 'v', MOD_CTRL);
    CHECK(text_is(e, "one two\nthree\none"));

    /* Paste over a selection replaces it. */
    key(e, KEY_HOME, 0);
    key(e, KEY_END, MOD_SHIFT);
    key(e, 'v', MOD_CTRL);
    CHECK(text_is(e, "one two\nthree\none"));

    /* Cut a selection. */
    key(e, KEY_HOME, MOD_CTRL);
    press(e, KEY_RIGHT, 3);
    key(e, KEY_END, MOD_SHIFT); /* " two" */
    key(e, 'x', MOD_CTRL);
    CHECK(text_is(e, "one\nthree\none"));
    CHECK(strstr(editor_message(e), "Cut 4 characters") != nullptr);
    key(e, 'z', MOD_CTRL);
    CHECK(text_is(e, "one two\nthree\none"));
    editor_free(e);
}

static void test_line_copy(void) {
    /* Without a selection, Ctrl+C / Ctrl+X take the whole line and Ctrl+V
     * puts it above the current line. */
    Editor *e = open_text("alpha\nbeta\ngamma");
    key(e, KEY_RIGHT, 0);
    key(e, 'c', MOD_CTRL);
    CHECK(strstr(editor_message(e), "Copied the line") != nullptr);
    key(e, KEY_DOWN, 0); /* "beta", column 1 */
    key(e, 'v', MOD_CTRL);
    CHECK(text_is(e, "alpha\nalpha\nbeta\ngamma"));
    CHECK(cursor_is(e, 12 + 1)); /* still on "beta", same column */

    key(e, KEY_END, MOD_CTRL); /* last line, no trailing newline */
    key(e, 'x', MOD_CTRL);
    CHECK(text_is(e, "alpha\nalpha\nbeta\n"));
    key(e, KEY_HOME, MOD_CTRL);
    key(e, 'v', MOD_CTRL);
    CHECK(text_is(e, "gamma\nalpha\nalpha\nbeta\n"));
    editor_free(e);

    /* Pasting in a CRLF file does not double the \r. */
    e = open_text("a\r\nb\r\n");
    key(e, 'c', MOD_CTRL);
    key(e, KEY_DOWN, 0);
    key(e, 'v', MOD_CTRL);
    CHECK(text_is(e, "a\r\na\r\nb\r\n"));
    editor_free(e);
}

static void test_indent_selection(void) {
    Editor *e = open_text("a\n\nb\nc");
    key(e, KEY_DOWN, MOD_SHIFT);
    key(e, KEY_DOWN, MOD_SHIFT);
    key(e, KEY_RIGHT, MOD_SHIFT); /* lines 0..2 */
    key(e, KEY_TAB, 0);
    CHECK(text_is(e, "    a\n\n    b\nc")); /* empty lines stay empty */
    CHECK(sel_is(e, 0, 12));
    key(e, KEY_TAB, MOD_SHIFT);
    CHECK(text_is(e, "a\n\nb\nc"));
    key(e, KEY_TAB, 0);
    key(e, 'z', MOD_CTRL); /* one undo step */
    CHECK(text_is(e, "a\n\nb\nc"));

    /* A selection within one line is replaced by the indent. */
    key(e, KEY_HOME, MOD_CTRL);
    key(e, KEY_RIGHT, MOD_SHIFT);
    key(e, KEY_TAB, 0);
    CHECK(text_is(e, "    \n\nb\nc"));
    editor_free(e);
}

static void test_mouse_selection(void) {
    Editor *e = open_text("hello world\nsecond line");
    int x0 = 3; /* gutter: " 2 " */
    mouse(e, MOUSE_PRESS, x0 + 1, 0, 0);
    mouse(e, MOUSE_DRAG, x0 + 5, 1, 0);
    CHECK(sel_is(e, 1, 12 + 5));
    mouse(e, MOUSE_RELEASE, x0 + 5, 1, 0);
    CHECK(sel_is(e, 1, 12 + 5));

    mouse(e, MOUSE_PRESS, x0 + 2, 1, 0); /* a click clears it */
    CHECK(sel_is(e, 0, 0) && cursor_is(e, 14));
    mouse(e, MOUSE_PRESS, x0 + 8, 0, MOD_SHIFT); /* Shift+click extends */
    CHECK(sel_is(e, 8, 14));

    mouse(e, MOUSE_PRESS, x0 + 7, 0, 0); /* double click: the word */
    mouse(e, MOUSE_PRESS, x0 + 7, 0, 0);
    CHECK(sel_is(e, 6, 11));
    mouse(e, MOUSE_PRESS, x0 + 7, 0, 0); /* triple click: the line */
    CHECK(sel_is(e, 0, 12));
    editor_free(e);
}

static void test_selection_drawn(void) {
    Editor *e = open_text("abc\ndef");
    editor_resize(e, 4, 60);
    key(e, KEY_RIGHT, 0);
    key(e, KEY_DOWN, MOD_SHIFT);
    char *f = frame(e, 4, 60);
    CHECK(strstr(f, "(4 selected)") != nullptr); /* "bc", "\n", "d" */
    free(f);

    Screen *s = screen_new(4, 60);
    editor_draw(e, s);
    const Cell *a = screen_cell(s, 0, 3), *b = screen_cell(s, 0, 4), *brk = screen_cell(s, 0, 6);
    CHECK(a->style.bg == 0 && b->style.bg != 0); /* 'a' plain, 'b' highlighted */
    CHECK(brk->style.bg != 0);                   /* the line break is highlighted too */
    screen_free(s);
    editor_free(e);
}

int main(void) {
    test_layout();
    test_typing_and_enter();
    test_backspace_delete_join();
    test_vertical_keeps_column();
    test_home_end_words();
    test_unicode_cursor();
    test_indentation();
    test_crlf();
    test_undo_redo_keys();
    test_save_and_quit();
    test_scrolling_and_mouse();
    test_horizontal_scroll();
    test_status_bar();
    test_shift_selection();
    test_copy_cut_paste();
    test_line_copy();
    test_indent_selection();
    test_mouse_selection();
    test_selection_drawn();

    printf("test_editor: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
