/* Tests for syntax highlighting: the engine (src/syntax.c), every built-in
 * language description, the incremental cache (src/highlight.c) and the
 * editor integration. */
#include "editor.h"
#include "highlight.h"
#include "syntax.h"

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

static const char *const class_names[HL_COUNT] = {
    "none", "comment", "string", "number", "keyword", "type", "constant", "preproc", "function",
};

/* Class of the byte at `pos` in the spans. */
static HlClass class_at(const HlSpans *sp, size_t pos) {
    for (size_t i = 0; i < sp->n; i++)
        if (pos >= sp->v[i].start && pos < sp->v[i].end) return sp->v[i].cls;
    return HL_NONE;
}

/*
 * Highlight `line` with `lang` and check that the first occurrence of each
 * `needle` (all its bytes) has class `want`.
 */
static HlState hl(const char *lang, const char *line, HlState in, HlSpans *sp) {
    const Syntax *syn = syntax_by_name(lang);
    if (!syn) {
        fprintf(stderr, "  no language %s\n", lang);
        return 0;
    }
    return syntax_line(syn, line, strlen(line), in, sp);
}

static bool is(int line_no, const char *line, const HlSpans *sp, const char *needle, HlClass want) {
    const char *p = strstr(line, needle);
    if (!p) {
        fprintf(stderr, "%s:%d: '%s' not in the line\n", __FILE__, line_no, needle);
        return false;
    }
    size_t at = (size_t)(p - line);
    for (size_t k = 0; k < strlen(needle); k++) {
        HlClass got = class_at(sp, at + k);
        if (got != want) {
            fprintf(stderr, "%s:%d: '%s' in \"%s\": byte %zu is %s, want %s\n", __FILE__, line_no,
                    needle, line, k, class_names[got], class_names[want]);
            return false;
        }
    }
    return true;
}
#define IS(line, sp, needle, want) CHECK(is(__LINE__, (line), (sp), (needle), (want)))

/* ---- Built-in languages ------------------------------------------------- */

static void test_builtins_load(void) {
    Str errors = {};
    syntax_init(&errors);
    CHECK(errors.len == 0);
    if (errors.len) fprintf(stderr, "%s", errors.data);
    size_t n = 0;
    for (const BuiltinSyntax *b = builtin_syntaxes; b->file; b++) n++;
    CHECK(n >= 14 && syntax_count() == n); /* every description parsed */
    str_free(&errors);
}

static const char *lang_of(const char *path, const char *first_line) {
    const Syntax *syn = syntax_find(path, first_line, first_line ? strlen(first_line) : 0);
    return syn ? syntax_name(syn) : "-";
}

static void test_detection(void) {
    CHECK(!strcmp(lang_of("main.c", nullptr), "C"));
    CHECK(!strcmp(lang_of("src/util.h", nullptr), "C"));
    CHECK(!strcmp(lang_of("/home/x/app.cpp", nullptr), "C++"));
    CHECK(!strcmp(lang_of("lib.rs", nullptr), "Rust"));
    CHECK(!strcmp(lang_of("view.tsx", nullptr), "TypeScript"));
    CHECK(!strcmp(lang_of("Makefile", nullptr), "Makefile"));
    CHECK(!strcmp(lang_of(".bashrc", nullptr), "Shell"));
    CHECK(!strcmp(lang_of("notes.txt", nullptr), "-"));
    CHECK(!strcmp(lang_of(nullptr, nullptr), "-"));
    /* by the #! line */
    CHECK(!strcmp(lang_of("deploy", "#!/bin/bash"), "Shell"));
    CHECK(!strcmp(lang_of("tool", "#!/usr/bin/env python3.12"), "Python"));
    CHECK(!strcmp(lang_of("tool", "#!/usr/bin/env -S node --flag"), "JavaScript"));
    CHECK(!strcmp(lang_of("tool", "#!/usr/bin/perl"), "-"));
}

static void test_c(void) {
    HlSpans sp = {};
    const char *l = "int main(void) { return 0x1Fu + 1e-5; } // done";
    CHECK(hl("C", l, 0, &sp) == 0);
    IS(l, &sp, "int", HL_TYPE);
    IS(l, &sp, "main", HL_FUNCTION);
    IS(l, &sp, "void", HL_TYPE);
    IS(l, &sp, "return", HL_KEYWORD);
    IS(l, &sp, "0x1Fu", HL_NUMBER);
    IS(l, &sp, "1e-5", HL_NUMBER);
    IS(l, &sp, "// done", HL_COMMENT);
    IS(l, &sp, "{", HL_NONE);

    l = "    #include \"util.h\" /* note */";
    hl("C", l, 0, &sp);
    IS(l, &sp, "#include", HL_PREPROC);
    IS(l, &sp, "\"util.h\"", HL_STRING);
    IS(l, &sp, "/* note */", HL_COMMENT);

    l = "s = \"a\\\"b\" + 'x' + '\\n'; p = NULL; x = a/b;";
    hl("C", l, 0, &sp);
    IS(l, &sp, "\"a\\\"b\"", HL_STRING); /* escaped quote stays inside */
    IS(l, &sp, "'x'", HL_STRING);
    IS(l, &sp, "'\\n'", HL_STRING);
    IS(l, &sp, "NULL", HL_CONSTANT);
    IS(l, &sp, "a/b", HL_NONE);
    hl_spans_free(&sp);
}

static void test_multiline_comment(void) {
    HlSpans sp = {};
    const char *l1 = "x = 1; /* starts", *l2 = "   still inside", *l3 = "ends */ y";
    HlState st = hl("C", l1, 0, &sp);
    CHECK(st != 0);
    IS(l1, &sp, "/* starts", HL_COMMENT);
    st = hl("C", l2, st, &sp);
    CHECK(st != 0);
    IS(l2, &sp, "still inside", HL_COMMENT);
    st = hl("C", l3, st, &sp);
    CHECK(st == 0);
    IS(l3, &sp, "ends */", HL_COMMENT);
    IS(l3, &sp, "y", HL_NONE);
    hl_spans_free(&sp);
}

static void test_rust(void) {
    HlSpans sp = {};
    const char *l = "fn f<'a>(x: &'a str) -> char { 'x' }";
    hl("Rust", l, 0, &sp);
    IS(l, &sp, "fn", HL_KEYWORD);
    IS(l, &sp, "'a>", HL_NONE); /* a lifetime, not a string */
    IS(l, &sp, "'x'", HL_STRING);
    IS(l, &sp, "char", HL_TYPE);

    l = "/* a /* b */ c */ d";
    CHECK(hl("Rust", l, 0, &sp) == 0);
    IS(l, &sp, "/* a /* b */ c */", HL_COMMENT); /* nested */
    IS(l, &sp, "d", HL_NONE);

    l = "/* a /* b c"; /* two comments open */
    HlState st = hl("Rust", l, 0, &sp);
    CHECK(st != 0);
    st = hl("Rust", "*/ still */ x", st, &sp); /* depth 2: two closings needed */
    CHECK(st == 0);
    IS("*/ still */ x", &sp, "*/ still */", HL_COMMENT);
    hl_spans_free(&sp);
}

static void test_python(void) {
    HlSpans sp = {};
    const char *l1 = "def f(): return \"\"\"doc", *l2 = "more # not a comment\"\"\" + 1 # real";
    HlState st = hl("Python", l1, 0, &sp);
    CHECK(st != 0);
    IS(l1, &sp, "def", HL_KEYWORD);
    IS(l1, &sp, "\"\"\"doc", HL_STRING);
    st = hl("Python", l2, st, &sp);
    CHECK(st == 0);
    IS(l2, &sp, "more # not a comment\"\"\"", HL_STRING);
    IS(l2, &sp, "1", HL_NUMBER);
    IS(l2, &sp, "# real", HL_COMMENT);
    l1 = "x = None if self else True";
    hl("Python", l1, 0, &sp);
    IS(l1, &sp, "None", HL_CONSTANT);
    IS(l1, &sp, "self", HL_CONSTANT);
    hl_spans_free(&sp);
}

static void test_shell_lua_misc(void) {
    HlSpans sp = {};
    const char *l = "echo ${#arr} \"$HOME\" # note";
    hl("Shell", l, 0, &sp);
    IS(l, &sp, "${#arr}", HL_NONE); /* # inside a word is not a comment */
    IS(l, &sp, "\"$HOME\"", HL_STRING);
    IS(l, &sp, "# note", HL_COMMENT);

    l = "local x = --[[ block ]] 1 -- line";
    hl("Lua", l, 0, &sp);
    IS(l, &sp, "local", HL_KEYWORD);
    IS(l, &sp, "--[[ block ]]", HL_COMMENT);
    IS(l, &sp, "1", HL_NUMBER);
    IS(l, &sp, "-- line", HL_COMMENT);

    l = "{\"key\": [true, null, 1.5]}";
    hl("JSON", l, 0, &sp);
    IS(l, &sp, "\"key\"", HL_STRING);
    IS(l, &sp, "true", HL_CONSTANT);
    IS(l, &sp, "1.5", HL_NUMBER);

    l = "const $el = `x ${y}`;";
    hl("JavaScript", l, 0, &sp);
    IS(l, &sp, "$el", HL_NONE); /* $ is part of the name */
    IS(l, &sp, "`x ${y}`", HL_STRING);
    hl_spans_free(&sp);
}

/* ---- Description format --------------------------------------------------- */

static bool parse_fails(const char *text, const char *want_error) {
    Str err = {};
    Syntax *syn = syntax_parse(text, strlen(text), "test.syntax", &err);
    bool ok = syn == nullptr && err.data && strstr(err.data, want_error) != nullptr;
    if (!ok)
        fprintf(stderr, "  error: got \"%s\", want \"%s\"\n", err.data ? err.data : "", want_error);
    syntax_free(syn);
    str_free(&err);
    return ok;
}

static void test_format_errors(void) {
    CHECK(parse_fails("name = X\nbogus = 1\n", "test.syntax:2: unknown key 'bogus'"));
    CHECK(parse_fails("files = *.x\n", "test.syntax:1: missing 'name = ...'"));
    CHECK(parse_fails("name = X\nblock_comment = /*\n", ":2: block_comment needs"));
    CHECK(
        parse_fails("name = X\nstring = \" \" sparkly\n", ":2: string: unknown option 'sparkly'"));
    CHECK(parse_fails("name = X\nfunctions = maybe\n", ":2: functions: expected yes or no"));
    CHECK(parse_fails("name = X\njust words\n", ":2: expected 'key = value'"));

    const char *sql = "# comment line\n\nname = SQL\nfiles = *.sql\nignore_case = yes\n"
                      "line_comment = --\nkeywords = select from where\n";
    Str err = {};
    Syntax *syn = syntax_parse(sql, strlen(sql), "sql", &err);
    CHECK(syn != nullptr);
    if (syn) {
        HlSpans sp = {};
        const char *l = "SeLeCt name FROM t -- all";
        syntax_line(syn, l, strlen(l), 0, &sp);
        IS(l, &sp, "SeLeCt", HL_KEYWORD);
        IS(l, &sp, "FROM", HL_KEYWORD);
        IS(l, &sp, "-- all", HL_COMMENT);
        hl_spans_free(&sp);
    }
    syntax_free(syn);
    str_free(&err);
}

/* A user's directory adds languages and overrides built-in ones. */
static void test_user_languages(void) {
    char dir[] = "/tmp/ted-syntax-test-XXXXXX";
    if (!mkdtemp(dir)) {
        CHECK(0);
        return;
    }
    char path[512];
    snprintf(path, sizeof path, "%s/mine.syntax", dir);
    FILE *f = fopen(path, "w");
    fputs("name = Foo\nfiles = *.foo\nkeywords = frob\n", f);
    fclose(f);
    snprintf(path, sizeof path, "%s/c.syntax", dir);
    f = fopen(path, "w");
    fputs("name = C\nfiles = *.c\nkeywords = banana\n", f);
    fclose(f);
    snprintf(path, sizeof path, "%s/broken.syntax", dir);
    f = fopen(path, "w");
    fputs("name = Broken\nwhat\n", f);
    fclose(f);

    Str errors = {};
    CHECK(syntax_load_dir(dir, &errors) == 2);
    CHECK(errors.data && strstr(errors.data, "broken.syntax:2:") != nullptr);
    CHECK(!strcmp(lang_of("x.foo", nullptr), "Foo"));
    HlSpans sp = {};
    const char *l = "banana int";
    hl("C", l, 0, &sp); /* the user's C replaced the built-in one */
    IS(l, &sp, "banana", HL_KEYWORD);
    IS(l, &sp, "int", HL_NONE);
    hl_spans_free(&sp);
    str_free(&errors);

    unlink(path);
    snprintf(path, sizeof path, "%s/c.syntax", dir);
    unlink(path);
    snprintf(path, sizeof path, "%s/mine.syntax", dir);
    unlink(path);
    rmdir(dir);

    /* back to the built-ins for the remaining tests */
    syntax_shutdown();
    syntax_init(nullptr);
}

/* ---- Incremental cache ------------------------------------------------------ */

static void test_highlighter_cache(void) {
    const char *text = "a /*\nb\n*/ c\nd";
    Buffer *b = buffer_from_mem(text, strlen(text));
    Highlighter h;
    highlighter_init(&h, syntax_by_name("C"));

    /* Asking for a later line first computes the states before it. */
    const HlSpans *sp = highlighter_line(&h, b, 3, "d", 1);
    CHECK(class_at(sp, 0) == HL_NONE);
    sp = highlighter_line(&h, b, 1, "b", 1);
    CHECK(class_at(sp, 0) == HL_COMMENT);

    /* Remove the comment opener: line 1 is no longer inside a comment. */
    size_t from;
    CHECK(!buffer_take_change(b, &from));
    buffer_delete(b, 2, 2);
    CHECK(buffer_take_change(b, &from) && from == 2);
    CHECK(!buffer_take_change(b, &from)); /* reported once */
    highlighter_invalidate(&h, buffer_line_of(b, from));
    sp = highlighter_line(&h, b, 1, "b", 1);
    CHECK(class_at(sp, 0) == HL_NONE);

    /* Undo is a change too. */
    buffer_undo(b, nullptr);
    CHECK(buffer_take_change(b, &from) && from == 2);
    highlighter_invalidate(&h, buffer_line_of(b, from));
    sp = highlighter_line(&h, b, 1, "b", 1);
    CHECK(class_at(sp, 0) == HL_COMMENT);

    highlighter_free(&h);
    buffer_free(b);
}

/* ---- In the editor -------------------------------------------------------- */

static void test_editor_colours(void) {
    const char *text = "int x; /* note\nstill */ return 1;\n";
    Editor *e = editor_new("demo.c", text, strlen(text));
    editor_resize(e, 6, 60);
    Screen *s = screen_new(6, 60);
    editor_draw(e, s);
    int x0 = 3;                                      /* gutter " 1 " */
    CHECK(screen_cell(s, 0, x0)->style.fg != 0);     /* int: a type */
    CHECK(screen_cell(s, 0, x0 + 4)->style.fg == 0); /* x: plain */
    CHECK(screen_cell(s, 1, x0)->style.fg == screen_cell(s, 0, x0 + 7)->style.fg); /* comment */
    CHECK(screen_cell(s, 1, x0 + 9)->style.fg != screen_cell(s, 1, x0)->style.fg); /* return */
    Str dump = {};
    screen_dump(s, &dump);
    CHECK(strstr(dump.data, "C  Ln 1, Col 1") != nullptr);
    str_free(&dump);

    /* Typing a comment closer at the start of line 2 recolours what follows. */
    InputEvent down = {.type = EV_KEY, .key = KEY_DOWN};
    editor_handle(e, &down);
    InputEvent home = {.type = EV_KEY, .key = KEY_HOME};
    editor_handle(e, &home);
    InputEvent close_c = {.type = EV_KEY, .key = '*'};
    InputEvent slash = {.type = EV_KEY, .key = '/'};
    editor_handle(e, &close_c); /* line 2 now starts with a star */
    editor_handle(e, &slash);   /* ...and a slash: the comment ends before "still" */
    editor_draw(e, s);
    CHECK(screen_cell(s, 1, x0 + 2)->style.fg != screen_cell(s, 0, x0 + 7)->style.fg); /* "s" */
    screen_free(s);
    editor_free(e);
}

int main(void) {
    setenv("TED_SYNTAX_DIR", "/nonexistent/ted-tests", 1); /* ignore the user's own files */
    test_builtins_load();
    test_detection();
    test_c();
    test_multiline_comment();
    test_rust();
    test_python();
    test_shell_lua_misc();
    test_format_errors();
    test_user_languages();
    test_highlighter_cache();
    test_editor_colours();
    syntax_shutdown();

    printf("test_syntax: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
