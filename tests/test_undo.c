/* Unit tests for undo/redo (src/undo.c). */
#include "buffer.h"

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

static int text_eq(const Buffer *b, const char *want, size_t want_len) {
    char *got = buffer_text(b, 0, SIZE_MAX);
    int ok = buffer_length(b) == want_len && memcmp(got, want, want_len) == 0;
    if (!ok) fprintf(stderr, "  text: got \"%s\", want \"%.*s\"\n", got, (int)want_len, want);
    free(got);
    return ok;
}
#define TEXT_IS(b, lit) text_eq((b), (lit), sizeof(lit) - 1)

/* Type a string one byte at a time at pos, like a user would. */
static void type(Buffer *b, size_t pos, const char *s) {
    for (size_t i = 0; s[i]; i++) buffer_insert(b, pos + i, s + i, 1);
}

static void test_typing_groups_by_word(void) {
    Buffer *b = buffer_new();
    size_t cur = 99;
    CHECK(!buffer_can_undo(b) && !buffer_undo(b, &cur));

    type(b, 0, "hello world");
    CHECK(buffer_undo(b, &cur) && TEXT_IS(b, "hello") && cur == 5);
    CHECK(buffer_undo(b, &cur) && TEXT_IS(b, "") && cur == 0);
    CHECK(!buffer_can_undo(b));
    CHECK(buffer_redo(b, &cur) && TEXT_IS(b, "hello") && cur == 5);
    CHECK(buffer_redo(b, &cur) && TEXT_IS(b, "hello world") && cur == 11);
    CHECK(!buffer_can_redo(b) && !buffer_redo(b, &cur));
    buffer_free(b);
}

static void test_newline_starts_step(void) {
    Buffer *b = buffer_new();
    type(b, 0, "ab\ncd");
    CHECK(buffer_undo(b, nullptr) && TEXT_IS(b, "ab\n"));
    CHECK(buffer_undo(b, nullptr) && TEXT_IS(b, "ab"));
    CHECK(buffer_undo(b, nullptr) && TEXT_IS(b, ""));
    buffer_free(b);
}

static void test_backspace_and_delete_runs(void) {
    Buffer *b = buffer_from_mem("hello world", 11);
    size_t cur;
    buffer_delete(b, 10, 1); /* Backspace x3 from the end */
    buffer_delete(b, 9, 1);
    buffer_delete(b, 8, 1);
    CHECK(TEXT_IS(b, "hello wo"));
    CHECK(buffer_undo(b, &cur) && TEXT_IS(b, "hello world") && cur == 11);
    CHECK(!buffer_can_undo(b));

    buffer_delete(b, 0, 1); /* Delete x3 at the start */
    buffer_delete(b, 0, 1);
    buffer_delete(b, 0, 1);
    CHECK(TEXT_IS(b, "lo world"));
    CHECK(buffer_undo(b, &cur) && TEXT_IS(b, "hello world") && cur == 3);
    CHECK(buffer_line_count(b) == 1);
    buffer_free(b);
}

static void test_separate_steps(void) {
    Buffer *b = buffer_from_mem("mid", 3);
    buffer_insert(b, 0, "a", 1);
    buffer_insert(b, 4, "z", 1); /* not where typing left off */
    CHECK(TEXT_IS(b, "amidz"));
    CHECK(buffer_undo(b, nullptr) && TEXT_IS(b, "amid"));
    CHECK(buffer_undo(b, nullptr) && TEXT_IS(b, "mid"));

    type(b, 3, "ab");
    buffer_undo_break(b);
    type(b, 5, "cd");
    CHECK(buffer_undo(b, nullptr) && TEXT_IS(b, "midab"));

    /* typing then Backspace are different steps */
    buffer_delete(b, 4, 1);
    CHECK(buffer_undo(b, nullptr) && TEXT_IS(b, "midab"));
    buffer_free(b);
}

static void test_explicit_group(void) {
    Buffer *b = buffer_from_mem("one\ntwo\n", 8);
    buffer_undo_begin(b);
    buffer_insert(b, 0, "# ", 2);
    buffer_undo_begin(b); /* nested */
    buffer_insert(b, 6, "# ", 2);
    buffer_undo_end(b);
    buffer_delete(b, 2, 1);
    buffer_undo_end(b);
    CHECK(TEXT_IS(b, "# ne\n# two\n"));
    CHECK(buffer_undo(b, nullptr) && TEXT_IS(b, "one\ntwo\n"));
    CHECK(!buffer_can_undo(b));
    CHECK(buffer_redo(b, nullptr) && TEXT_IS(b, "# ne\n# two\n"));

    /* an empty group records nothing */
    buffer_undo_begin(b);
    buffer_undo_end(b);
    CHECK(buffer_undo(b, nullptr) && TEXT_IS(b, "one\ntwo\n"));
    buffer_free(b);
}

static void test_new_edit_drops_redo(void) {
    Buffer *b = buffer_new();
    type(b, 0, "abc");
    CHECK(buffer_undo(b, nullptr) && buffer_can_redo(b));
    type(b, 0, "x");
    CHECK(!buffer_can_redo(b));
    CHECK(buffer_undo(b, nullptr) && TEXT_IS(b, ""));
    buffer_free(b);
}

static void test_modified_flag(void) {
    Buffer *b = buffer_from_mem("text", 4);
    CHECK(!buffer_is_modified(b));
    buffer_insert(b, 4, "!", 1);
    CHECK(buffer_is_modified(b));
    buffer_undo(b, nullptr);
    CHECK(!buffer_is_modified(b)); /* back to the loaded state */
    buffer_redo(b, nullptr);
    CHECK(buffer_is_modified(b));
    buffer_mark_saved(b);
    CHECK(!buffer_is_modified(b));
    buffer_undo(b, nullptr);
    CHECK(buffer_is_modified(b));
    buffer_redo(b, nullptr);
    CHECK(!buffer_is_modified(b));

    /* typing after a save does not merge into the saved step */
    buffer_insert(b, 5, "?", 1);
    CHECK(buffer_is_modified(b));
    CHECK(buffer_undo(b, nullptr) && TEXT_IS(b, "text!") && !buffer_is_modified(b));

    /* the saved state becomes unreachable: modified forever */
    buffer_undo(b, nullptr);
    buffer_insert(b, 0, ">", 1);
    CHECK(buffer_is_modified(b));
    buffer_undo(b, nullptr);
    CHECK(TEXT_IS(b, "text") && buffer_is_modified(b));
    buffer_free(b);
}

/* ---- Randomised: edits, undo and redo checked against snapshots -------- */

static uint64_t rng = 0xC0FFEE1234567ULL;
static size_t rnd(size_t n) {
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return n ? (size_t)(rng % n) : 0;
}

typedef struct {
    char *s;
    size_t len;
} Snap;

static Snap snapshot(const Buffer *b) {
    Snap s = {buffer_text(b, 0, SIZE_MAX), buffer_length(b)};
    return s;
}

static void random_edit(Buffer *b) {
    static const char alphabet[] = "ab \n\xd1\x8f";
    size_t len = buffer_length(b);
    if (rnd(3) > 0 || len == 0) {
        char text[8];
        size_t n = 1 + rnd(sizeof text);
        for (size_t i = 0; i < n; i++) text[i] = alphabet[rnd(sizeof alphabet - 1)];
        buffer_insert(b, rnd(len + 1), text, n);
    } else {
        size_t pos = rnd(len);
        buffer_delete(b, pos, 1 + rnd(10));
    }
}

static void test_random_history(void) {
    enum { STEPS = 3000, MAXS = STEPS + 1 };
    Snap *snaps = calloc(MAXS, sizeof *snaps);
    if (!snaps) abort();
    Buffer *b = buffer_from_mem("seed text\nline two\n", 19);
    size_t at = 0, top = 0; /* snaps[0..top] reachable, buffer == snaps[at] */
    snaps[0] = snapshot(b);
    int bad = 0;

    for (int i = 0; i < STEPS && !bad; i++) {
        size_t r = rnd(10);
        if (r < 5) { /* one step = one or several edits */
            buffer_undo_begin(b);
            size_t edits = 1 + rnd(3);
            for (size_t k = 0; k < edits; k++) random_edit(b);
            buffer_undo_end(b);
            for (size_t k = at + 1; k <= top; k++) free(snaps[k].s);
            snaps[++at] = snapshot(b);
            top = at;
        } else if (r < 8) {
            int did = buffer_undo(b, nullptr);
            if (did != (at > 0)) bad = 1;
            if (did) at--;
        } else {
            int did = buffer_redo(b, nullptr);
            if (did != (at < top)) bad = 1;
            if (did) at++;
        }
        if (bad) {
            fprintf(stderr, "  step %d: undo/redo availability wrong\n", i);
            break;
        }
        if (!text_eq(b, snaps[at].s, snaps[at].len)) {
            fprintf(stderr, "  step %d: text differs from snapshot %zu\n", i, at);
            bad = 1;
        }
        size_t lines = 1;
        for (size_t k = 0; k < snaps[at].len; k++) lines += snaps[at].s[k] == '\n';
        if (buffer_line_count(b) != lines) {
            fprintf(stderr, "  step %d: line count %zu, want %zu\n", i, buffer_line_count(b),
                    lines);
            bad = 1;
        }
    }
    CHECK(!bad);

    /* Undo everything: back to the seed text and unmodified. */
    while (buffer_undo(b, nullptr)) {
    }
    CHECK(TEXT_IS(b, "seed text\nline two\n"));
    CHECK(!buffer_is_modified(b));

    for (size_t k = 0; k <= top; k++) free(snaps[k].s);
    free(snaps);
    buffer_free(b);
}

int main(void) {
    test_typing_groups_by_word();
    test_newline_starts_step();
    test_backspace_and_delete_runs();
    test_separate_steps();
    test_explicit_group();
    test_new_edit_drops_redo();
    test_modified_flag();
    test_random_history();

    printf("test_undo: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
