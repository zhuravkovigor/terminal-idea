/* Unit tests for the piece table (src/buffer.c). */
#include "buffer.h"

#include <dirent.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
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

#define INS(b, pos, lit) buffer_insert((b), (pos), (lit), sizeof(lit) - 1)

static int text_is(const Buffer *b, const char *want, size_t want_len) {
    char *got = buffer_text(b, 0, SIZE_MAX);
    int ok = buffer_length(b) == want_len && memcmp(got, want, want_len) == 0;
    if (!ok) fprintf(stderr, "  text: got \"%s\", want \"%.*s\"\n", got, (int)want_len, want);
    free(got);
    return ok;
}
#define TEXT_IS(b, lit) text_is((b), (lit), sizeof(lit) - 1)

static void test_empty(void) {
    Buffer *b = buffer_new();
    CHECK(buffer_length(b) == 0);
    CHECK(buffer_line_count(b) == 1);
    CHECK(buffer_line_start(b, 0) == 0);
    CHECK(buffer_line_end(b, 0) == 0);
    CHECK(buffer_line_of(b, 0) == 0);
    CHECK(buffer_piece_count(b) == 0);
    CHECK(TEXT_IS(b, ""));
    buffer_delete(b, 0, 10); /* no-op */
    CHECK(buffer_length(b) == 0);
    buffer_free(b);
}

static void test_lines(void) {
    Buffer *b = buffer_from_mem("hello\nworld\n", 12);
    CHECK(buffer_line_count(b) == 3);
    CHECK(buffer_line_start(b, 0) == 0);
    CHECK(buffer_line_start(b, 1) == 6);
    CHECK(buffer_line_start(b, 2) == 12);
    CHECK(buffer_line_start(b, 99) == 12);
    CHECK(buffer_line_end(b, 0) == 5);
    CHECK(buffer_line_end(b, 1) == 11);
    CHECK(buffer_line_end(b, 2) == 12);
    CHECK(buffer_line_of(b, 0) == 0);
    CHECK(buffer_line_of(b, 5) == 0); /* the '\n' belongs to its line */
    CHECK(buffer_line_of(b, 6) == 1);
    CHECK(buffer_line_of(b, 11) == 1);
    CHECK(buffer_line_of(b, 12) == 2);
    buffer_free(b);
}

static void test_edits(void) {
    Buffer *b = buffer_from_mem("hello world", 11);
    INS(b, 5, ",");
    CHECK(TEXT_IS(b, "hello, world"));
    INS(b, 0, ">> ");
    INS(b, buffer_length(b), "!");
    CHECK(TEXT_IS(b, ">> hello, world!"));
    buffer_delete(b, 0, 3);
    CHECK(TEXT_IS(b, "hello, world!"));
    buffer_delete(b, 4, 3); /* spans original and added pieces */
    CHECK(TEXT_IS(b, "hellworld!"));
    INS(b, 1000, "?"); /* clamped to the end */
    CHECK(TEXT_IS(b, "hellworld!?"));
    buffer_delete(b, 9, 1000); /* clamped */
    CHECK(TEXT_IS(b, "hellworld"));
    INS(b, 4, "o\n");
    CHECK(TEXT_IS(b, "hello\nworld"));
    CHECK(buffer_line_count(b) == 2);
    CHECK(buffer_line_start(b, 1) == 6);
    buffer_delete(b, 0, buffer_length(b));
    CHECK(TEXT_IS(b, ""));
    CHECK(buffer_piece_count(b) == 0);
    CHECK(buffer_line_count(b) == 1);
    buffer_free(b);
}

static void test_typing_extends_piece(void) {
    Buffer *b = buffer_new();
    for (int i = 0; i < 1000; i++) INS(b, buffer_length(b), "x");
    CHECK(buffer_length(b) == 1000);
    CHECK(buffer_piece_count(b) == 1);
    buffer_free(b);

    /* Typing in the middle of a file: original splits in two + one added piece */
    b = buffer_from_mem("abc\ndef", 7);
    for (size_t i = 0; i < 100; i++) buffer_insert(b, 4 + i, i % 10 == 9 ? "\n" : "y", 1);
    CHECK(buffer_piece_count(b) == 3);
    CHECK(buffer_line_count(b) == 12);
    buffer_free(b);
}

static int count_chunk(const char *data, size_t len, void *ud) {
    (void)data;
    (void)len;
    int *n = ud;
    return ++*n == 2 ? 7 : 0;
}

static void test_read_and_chunks(void) {
    Buffer *b = buffer_from_mem("0123456789", 10);
    INS(b, 5, "abc"); /* 01234abc56789 */
    char out[16] = {};
    CHECK(buffer_read(b, 3, out, 5) == 5 && memcmp(out, "34abc", 5) == 0);
    CHECK(buffer_read(b, 11, out, 100) == 2 && memcmp(out, "89", 2) == 0);
    CHECK(buffer_read(b, 100, out, 5) == 0);

    char *s = buffer_text(b, 4, 3);
    CHECK(strcmp(s, "4ab") == 0);
    free(s);

    int n = 0;
    CHECK(buffer_for_each_chunk(b, 0, SIZE_MAX, count_chunk, &n) == 7 && n == 2);
    buffer_free(b);
}

/* ---- Randomised comparison against a plain string ---------------------- */

static uint64_t rng = 0x1234567890ABCDEFULL;
static size_t rnd(size_t n) {
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return n ? (size_t)(rng % n) : 0;
}

static size_t ref_line_start(const char *s, size_t len, size_t line) {
    if (line == 0) return 0;
    for (size_t i = 0; i < len; i++)
        if (s[i] == '\n' && --line == 0) return i + 1;
    return len;
}

static size_t ref_line_of(const char *s, size_t pos) {
    size_t n = 0;
    for (size_t i = 0; i < pos; i++) n += s[i] == '\n';
    return n;
}

static void test_random_against_reference(void) {
    static const char alphabet[] = "abcd\n\n \xd1\x8f"; /* includes UTF-8 bytes */
    size_t cap = 1 << 16, len = 0, lines = 1;
    char *ref = malloc(cap);
    if (!ref) abort();
    Buffer *b = buffer_new();
    int bad = 0;

    for (int op = 0; op < 20000 && !bad; op++) {
        if (rnd(10) < 6 || len == 0) {
            char text[16];
            size_t n = 1 + rnd(8);
            for (size_t i = 0; i < n; i++) text[i] = alphabet[rnd(sizeof alphabet - 1)];
            size_t pos = rnd(len + 1);
            if (len + n > cap) break;
            memmove(ref + pos + n, ref + pos, len - pos);
            memcpy(ref + pos, text, n);
            len += n;
            for (size_t i = 0; i < n; i++) lines += text[i] == '\n';
            buffer_insert(b, pos, text, n);
        } else {
            size_t pos = rnd(len), n = 1 + rnd(12);
            if (n > len - pos) n = len - pos;
            for (size_t i = 0; i < n; i++) lines -= ref[pos + i] == '\n';
            memmove(ref + pos, ref + pos + n, len - pos - n);
            len -= n;
            buffer_delete(b, pos, n);
        }

        if (buffer_length(b) != len || buffer_line_count(b) != lines) {
            fprintf(stderr, "  op %d: length %zu/%zu lines %zu/%zu\n", op, buffer_length(b), len,
                    buffer_line_count(b), lines);
            bad = 1;
        }
        if (op % 97 == 0 || bad) {
            if (!text_is(b, ref, len)) bad = 1;
            for (size_t l = 0; l <= lines && !bad; l++) {
                size_t want = ref_line_start(ref, len, l);
                if (buffer_line_start(b, l) != want) {
                    fprintf(stderr, "  op %d: line_start(%zu) = %zu, want %zu\n", op, l,
                            buffer_line_start(b, l), want);
                    bad = 1;
                }
            }
            for (int k = 0; k < 20 && !bad; k++) {
                size_t pos = rnd(len + 1);
                if (buffer_line_of(b, pos) != ref_line_of(ref, pos)) {
                    fprintf(stderr, "  op %d: line_of(%zu) wrong\n", op, pos);
                    bad = 1;
                }
            }
        }
    }
    CHECK(!bad);
    CHECK(text_is(b, ref, len));
    buffer_free(b);
    free(ref);
}

/* ---- Files -------------------------------------------------------------- */

static char tmpdir[256];

static char *tpath(const char *name) {
    static char buf[2][512];
    static int which;
    which ^= 1;
    snprintf(buf[which], sizeof buf[which], "%s/%s", tmpdir, name);
    return buf[which];
}

static int count_dir_entries(void) {
    DIR *d = opendir(tmpdir);
    int n = 0;
    struct dirent *e;
    while (d && (e = readdir(d)) != nullptr)
        if (strcmp(e->d_name, ".") != 0 && strcmp(e->d_name, "..") != 0) n++;
    if (d) closedir(d);
    return n;
}

static int file_is(const char *path, const char *want) {
    Buffer *b = buffer_load_file(path);
    if (!b) return 0;
    int ok = text_is(b, want, strlen(want));
    buffer_free(b);
    return ok;
}

static void test_files(void) {
    const char *base = getenv("TMPDIR");
    snprintf(tmpdir, sizeof tmpdir, "%s/ted-test-XXXXXX", base && *base ? base : "/tmp");
    if (!mkdtemp(tmpdir)) {
        perror("mkdtemp");
        CHECK(0);
        return;
    }
    umask(022);

    errno = 0;
    CHECK(buffer_load_file(tpath("missing.txt")) == nullptr && errno == ENOENT);
    CHECK(buffer_load_file(tmpdir) == nullptr && errno == EISDIR);

    /* New file: content round-trips, default permissions, no temp files left */
    Buffer *b = buffer_from_mem("one\ntwo\n", 8);
    INS(b, 4, "1.5\n");
    CHECK(buffer_save_file(b, tpath("a.txt")) == 0);
    CHECK(file_is(tpath("a.txt"), "one\n1.5\ntwo\n"));
    struct stat st;
    CHECK(stat(tpath("a.txt"), &st) == 0 && (st.st_mode & 0777) == 0644);
    CHECK(count_dir_entries() == 1);

    /* Existing file keeps its permissions */
    CHECK(chmod(tpath("a.txt"), 0640) == 0);
    buffer_delete(b, 0, 4);
    CHECK(buffer_save_file(b, tpath("a.txt")) == 0);
    CHECK(file_is(tpath("a.txt"), "1.5\ntwo\n"));
    CHECK(stat(tpath("a.txt"), &st) == 0 && (st.st_mode & 0777) == 0640);

    /* Saving through a symlink updates the target and keeps the link */
    CHECK(symlink("a.txt", tpath("link")) == 0);
    INS(b, 0, "zero\n");
    CHECK(buffer_save_file(b, tpath("link")) == 0);
    CHECK(lstat(tpath("link"), &st) == 0 && S_ISLNK(st.st_mode));
    CHECK(file_is(tpath("a.txt"), "zero\n1.5\ntwo\n"));
    CHECK(count_dir_entries() == 2);
    buffer_free(b);

    /* Empty buffer -> empty file */
    b = buffer_new();
    CHECK(buffer_save_file(b, tpath("empty.txt")) == 0);
    CHECK(stat(tpath("empty.txt"), &st) == 0 && st.st_size == 0);
    buffer_free(b);

    /* Saving into a missing directory fails cleanly */
    b = buffer_from_mem("x", 1);
    CHECK(buffer_save_file(b, tpath("no/such/dir.txt")) == -1 && errno == ENOENT);
    buffer_free(b);

    unlink(tpath("link"));
    unlink(tpath("a.txt"));
    unlink(tpath("empty.txt"));
    CHECK(rmdir(tmpdir) == 0);
}

int main(void) {
    test_empty();
    test_lines();
    test_edits();
    test_typing_extends_piece();
    test_read_and_chunks();
    test_random_against_reference();
    test_files();

    printf("test_buffer: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
