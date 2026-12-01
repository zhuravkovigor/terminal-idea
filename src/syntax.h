#ifndef TED_SYNTAX_H
#define TED_SYNTAX_H

#include "util.h"

#include <stddef.h>
#include <stdint.h>

/*
 * Syntax highlighting driven by data.
 *
 * A language is not code: it is a small text file describing its comments,
 * strings, keywords and so on (format: docs/syntax.md). One generic engine
 * highlights every language from such a description, so adding a language
 * means adding a file:
 *   - runtime/syntax/<lang>.syntax  built into the binary at compile time;
 *   - files in ~/.config/ted/syntax/ loaded at start-up, no rebuild needed;
 *     a file with the same `name` as a built-in one replaces it.
 *
 * The engine knows token kinds shared by most programming languages: line
 * and (nested) block comments, strings (escapes, multi-line, one-character
 * literals), numbers, keyword / type / constant words, preprocessor
 * directives and function calls.
 */

typedef enum {
    HL_NONE,
    HL_COMMENT,
    HL_STRING,
    HL_NUMBER,
    HL_KEYWORD,
    HL_TYPE,
    HL_CONSTANT,
    HL_PREPROC,
    HL_FUNCTION,
    HL_COUNT
} HlClass;

/* A highlighted byte range [start, end) of one line. */
typedef struct {
    size_t start, end;
    HlClass cls;
} HlSpan;

typedef struct {
    HlSpan *v;
    size_t n, cap;
} HlSpans;

void hl_spans_free(HlSpans *spans);

/* Carried from the end of one line to the start of the next: 0 is plain
 * code, anything else means "inside a multi-line comment or string". */
typedef uint32_t HlState;

typedef struct Syntax Syntax;

/* Parse a description. On error returns nullptr and appends
 * "<source>:<line>: <message>" to *error. */
[[nodiscard]] Syntax *syntax_parse(const char *text, size_t len, const char *source, Str *error);
void syntax_free(Syntax *syn);
const char *syntax_name(const Syntax *syn);

/* Does the language apply to this file (name pattern or #! interpreter)? */
bool syntax_matches(const Syntax *syn, const char *path, const char *first_line, size_t first_len);

/*
 * Highlight one line (without its line break), starting in state `in`.
 * If `out` is not nullptr it receives the spans (sorted, non-overlapping).
 * Returns the state at the end of the line.
 */
HlState syntax_line(const Syntax *syn, const char *s, size_t n, HlState in, HlSpans *out);

/* ---- Registry of known languages ---- */

/* Load the built-in languages, then the user's directory ($TED_SYNTAX_DIR,
 * or $XDG_CONFIG_HOME/ted/syntax, or ~/.config/ted/syntax). Problems with
 * user files are appended to *errors, one per line. Safe to call again. */
void syntax_init(Str *errors);

/* Load every *.syntax file in `dir`; later definitions replace earlier ones
 * with the same name. Returns the number of languages loaded. */
size_t syntax_load_dir(const char *dir, Str *errors);

/* The language for a file, or nullptr. User languages win over built-in ones. */
const Syntax *syntax_find(const char *path, const char *first_line, size_t first_len);
const Syntax *syntax_by_name(const char *name);
size_t syntax_count(void);

/* Forget all languages (tests). */
void syntax_shutdown(void);

/* Built-in descriptions, generated from runtime/syntax by scripts/embed_syntax.sh. */
typedef struct {
    const char *file;
    const char *const *lines;
} BuiltinSyntax;

extern const BuiltinSyntax builtin_syntaxes[];

#endif
