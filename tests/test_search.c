/* Tests for find: matching (src/search.c) and the find bar in the editor. */
#include "editor.h"
#include "search.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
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

/* ---- Matching --------------------------------------------------------------- */

static size_t count(const char *text, const char *q, bool icase, bool word) {
    Buffer *b = buffer_from_mem(text, strlen(text));
    Matches m = {};
    matches_find(&m, b, q, strlen(q), icase, word);
    size_t n = m.n;
    matches_free(&m);
    buffer_free(b);
    return n;
}

static void test_matching(void) {
    CHECK(count("foo bar foo", "foo", false, false) == 2);
    CHECK(count("foo bar foo", "Foo", false, false) == 0);
    CHECK(count("Foo bar FOO", "foo", true, false) == 2);
    CHECK(count("aaaa", "aa", false, false) == 2); /* no overlaps */
    CHECK(count("foo foobar barfoo foo_x foo", "foo", false, true) == 2);
    CHECK(count("", "x", false, false) == 0);
    CHECK(count("abc", "", false, false) == 0);
    CHECK(count("Привет, привет, ПРИВЕТ", "привет", true, false) == 3);
    CHECK(count("Ёлка ёлка", "ёлка", true, false) == 2);
    CHECK(count("ÀÉ àé", "àé", true, false) == 2);

    /* A match that spans pieces of the piece table. */
    Buffer *b = buffer_from_mem("hello world", 11);
    buffer_insert(b, 5, ",", 1);  /* "hello, world": three pieces */
    buffer_insert(b, 0, "> ", 2); /* "> hello, world" */
    Matches m = {};
    matches_find(&m, b, "o, w", 4, false, false);
    CHECK(m.n == 1 && m.pos[0] == 6);
    CHECK(matches_at_or_after(&m, 0) == 0 && matches_at_or_after(&m, 7) == 1);
    CHECK(matches_ending_after(&m, 9) == 0 && matches_ending_after(&m, 10) == 1);

    /* The snapshot is refreshed after an edit, and when the case mode changes. */
    buffer_insert(b, 0, "o, w ", 5);
    matches_find(&m, b, "o, w", 4, false, false);
    CHECK(m.n == 2 && m.pos[0] == 0 && m.pos[1] == 11);
    matches_find(&m, b, "O, W", 4, true, false);
    CHECK(m.n == 2);
    matches_find(&m, b, "O, W", 4, false, false);
    CHECK(m.n == 0);
    buffer_undo(b, nullptr);
    matches_find(&m, b, "o, w", 4, false, false);
    CHECK(m.n == 1);
    matches_free(&m);
    buffer_free(b);

    char s[] = "ABC Привет ÉCOLE Ωmega ×";
    search_fold(s, strlen(s));
    CHECK(strcmp(s, "abc привет école ωmega ×") == 0);
    CHECK(search_has_upper("Foo", 3) && !search_has_upper("foo", 3));
    CHECK(search_has_upper("Ж", strlen("Ж")) && !search_has_upper("ж", strlen("ж")));
}

/* ---- Find bar --------------------------------------------------------------- */

static Editor *open_text(const char *text) {
    Editor *e = editor_new(nullptr, text, strlen(text));
    editor_resize(e, 10, 100);
    return e;
}

static void key(Editor *e, uint32_t k, unsigned mods) {
    InputEvent ev = {.type = EV_KEY, .key = k, .mods = mods};
    editor_handle(e, &ev);
}

static void type(Editor *e, const char *s) {
    for (size_t i = 0; s[i];) {
        uint32_t cp = (unsigned char)s[i];
        size_t n = cp >= 0xF0 ? 4 : cp >= 0xE0 ? 3 : cp >= 0xC0 ? 2 : 1;
        if (n > 1) cp &= 0x7Fu >> n;
        for (size_t k = 1; k < n; k++) cp = (cp << 6) | ((unsigned char)s[i + k] & 0x3Fu);
        key(e, cp, 0);
        i += n;
    }
}

static bool sel_is(Editor *e, size_t from, size_t to) {
    size_t a = 0, b = 0;
    bool has = editor_selection(e, &a, &b);
    bool ok = from == to ? !has : has && a == from && b == to;
    if (!ok)
        fprintf(stderr, "  selection: got %s[%zu, %zu), want [%zu, %zu)\n", has ? "" : "none ", a,
                b, from, to);
    return ok;
}

static bool text_is(Editor *e, const char *want) {
    char *got = buffer_text(editor_buffer(e), 0, SIZE_MAX);
    bool ok = strcmp(got, want) == 0;
    if (!ok) fprintf(stderr, "  text: got \"%s\", want \"%s\"\n", got, want);
    free(got);
    return ok;
}

static char *status_line(Editor *e) {
    Screen *s = screen_new(10, 100);
    editor_draw(e, s);
    Str out = {};
    screen_dump(s, &out);
    screen_free(s);
    char *last = out.data;
    for (char *p = out.data; *p; p++) /* last non-empty line */
        if (*p == '\n' && p[1]) last = p + 1;
    char *copy = strdup(last);
    if (!copy) abort();
    str_free(&out);
    return copy;
}

static void test_find_bar(void) {
    /*                      0         1         2         3
     *                      0123456789012345678901234567890 */
    Editor *e = open_text("one two three\ntwo four\nTwo!");
    key(e, KEY_DOWN, 0); /* start on line 2 */
    key(e, 'f', MOD_CTRL);
    type(e, "two");
    CHECK(sel_is(e, 14, 17)); /* incremental: the first match from the cursor */
    char *st = status_line(e);
    CHECK(strstr(st, "Find: two") != nullptr && strstr(st, "2 of 3") != nullptr);
    free(st);

    key(e, KEY_ENTER, 0);
    CHECK(sel_is(e, 23, 26)); /* "Two": smart case, lower-case query ignores case */
    key(e, KEY_ENTER, 0);
    CHECK(sel_is(e, 4, 7)); /* wrapped to the top */
    st = status_line(e);
    CHECK(strstr(st, "wrapped to the top") != nullptr);
    free(st);
    key(e, KEY_ENTER, MOD_SHIFT);
    CHECK(sel_is(e, 23, 26)); /* back, wrapping to the bottom */
    key(e, KEY_UP, 0);
    CHECK(sel_is(e, 14, 17));

    /* An upper-case letter makes the search case-sensitive. */
    key(e, KEY_BACKSPACE, MOD_CTRL);
    type(e, "Two");
    CHECK(sel_is(e, 23, 26));
    st = status_line(e);
    CHECK(strstr(st, "1 of 1") != nullptr);
    free(st);

    /* Esc keeps the match selected: typing replaces it. */
    key(e, KEY_ESC, 0);
    type(e, "2");
    CHECK(text_is(e, "one two three\ntwo four\n2!"));
    editor_free(e);
}

static void test_find_edge_cases(void) {
    Editor *e = open_text("alpha beta");
    key(e, KEY_RIGHT, 0);
    key(e, KEY_RIGHT, 0);
    key(e, 'f', MOD_CTRL);
    type(e, "zzz"); /* no match: the cursor stays put */
    CHECK(sel_is(e, 0, 0) && editor_cursor(e) == 2);
    char *st = status_line(e);
    CHECK(strstr(st, "No matches") != nullptr);
    free(st);
    key(e, KEY_ESC, 0);
    CHECK(editor_cursor(e) == 2);

    /* The selection becomes the query; Ctrl+F remembers the last one. */
    key(e, KEY_HOME, 0);
    key(e, KEY_RIGHT, MOD_CTRL | MOD_SHIFT); /* "alpha" */
    key(e, 'f', MOD_CTRL);
    st = status_line(e);
    CHECK(strstr(st, "Find: alpha") != nullptr && strstr(st, "1 of 1") != nullptr);
    free(st);
    key(e, KEY_ESC, 0);
    key(e, KEY_END, 0);
    key(e, 'f', MOD_CTRL);
    st = status_line(e);
    CHECK(strstr(st, "Find: alpha") != nullptr);
    free(st);
    type(e, "b"); /* a prefilled query is replaced by typing */
    CHECK(sel_is(e, 6, 7));
    key(e, KEY_ESC, 0);

    /* F3 / Shift+F3 repeat the last search with the bar closed. */
    key(e, KEY_HOME, MOD_CTRL);
    key(e, KEY_F3, 0);
    CHECK(sel_is(e, 6, 7));
    key(e, KEY_F3, MOD_SHIFT);
    CHECK(sel_is(e, 6, 7)); /* the only match */

    /* Whole words, Alt+W. */
    key(e, 'f', MOD_CTRL);
    type(e, "alp");
    CHECK(sel_is(e, 0, 3));
    key(e, 'w', MOD_ALT);
    CHECK(sel_is(e, 0, 0));
    key(e, 'w', MOD_ALT);
    CHECK(sel_is(e, 0, 3));

    /* Another command closes the bar and runs: Ctrl+Z here. */
    key(e, KEY_ESC, 0);
    type(e, "X");
    key(e, 'f', MOD_CTRL);
    key(e, 'z', MOD_CTRL);
    CHECK(text_is(e, "alpha beta"));
    st = status_line(e);
    CHECK(strstr(st, "Find:") == nullptr);
    free(st);

    /* Pasting into the bar: the first line only. */
    key(e, 'f', MOD_CTRL);
    InputEvent paste = {.type = EV_PASTE, .text = "beta\nignored", .text_len = 12};
    editor_handle(e, &paste);
    CHECK(sel_is(e, 6, 10));
    CHECK(text_is(e, "alpha beta")); /* nothing was inserted into the text */
    editor_free(e);
}

static void test_matches_drawn(void) {
    Editor *e = open_text("ab ab ab");
    key(e, 'f', MOD_CTRL);
    type(e, "ab");
    Screen *s = screen_new(10, 100);
    editor_draw(e, s);
    int x0 = 3;
    const Cell *current = screen_cell(s, 0, x0), *other = screen_cell(s, 0, x0 + 3),
               *plain = screen_cell(s, 0, x0 + 2);
    CHECK(current->style.bg != 0 && other->style.bg != 0 && current->style.bg != other->style.bg);
    CHECK(plain->style.bg == 0);
    key(e, KEY_ESC, 0); /* matches are only drawn while the bar is open */
    editor_draw(e, s);
    CHECK(screen_cell(s, 0, x0 + 3)->style.bg == 0);
    screen_free(s);
    editor_free(e);
}

int main(void) {
    setenv("TED_SYNTAX_DIR", "/nonexistent/ted-tests", 1);
    test_matching();
    test_find_bar();
    test_find_edge_cases();
    test_matches_drawn();

    printf("test_search: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
