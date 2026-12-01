#include "syntax.h"

#include <dirent.h>
#include <errno.h>
#include <fnmatch.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

enum {
    MAX_DELIMS = 64,    /* per kind; the state encodes the index in 8 bits */
    MAX_DEPTH = 0xFFFF, /* nesting of block comments, 16 bits of the state */
    SINGLE_ESCAPE = 12, /* longest escape in a one-character literal: '\u{10FFFF}' */
    MAX_LINE = 4096,    /* longest line in a description file */
    MAX_TOKENS = 512    /* words on one line of a description file */
};

enum { STATE_COMMENT = 1, STATE_STRING = 2 };

static HlState make_state(unsigned kind, size_t index, unsigned depth) {
    return (HlState)kind << 24 | (HlState)index << 16 | (HlState)depth;
}

/* ------------------------------------------------------------------------ */
/* Data                                                                      */
/* ------------------------------------------------------------------------ */

typedef struct {
    char *open, *close;
    char escape;    /* 0 = none */
    bool multiline; /* strings: may continue on the next line (block comments always can) */
    bool nested;    /* block comments: open/close pairs nest */
    bool single;    /* a one-character literal: 'a', '\n'; Rust lifetimes ('a) are not strings */
    bool word;      /* line comments: only at the start of a word, as # in shell */
} Delim;

typedef struct {
    Delim *v;
    size_t n, cap;
} DelimList;

typedef struct {
    char *text;
    size_t len;
    HlClass cls;
} Word;

typedef struct {
    char **v;
    size_t n, cap;
} StrList;

struct Syntax {
    char *name;
    StrList files, shebangs;
    DelimList line_comments, block_comments, strings;
    char *preproc;
    Word *words;
    size_t nwords, capwords;
    bool ignore_case, functions;
    char word_chars[16];
};

static char *dup_n(const char *s, size_t n) {
    char *d = xmalloc(n + 1);
    memcpy(d, s, n);
    d[n] = '\0';
    return d;
}

static char *dup(const char *s) {
    return dup_n(s, strlen(s));
}

static void list_push(StrList *l, const char *s) {
    if (l->n == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 8;
        l->v = xrealloc(l->v, l->cap * sizeof *l->v);
    }
    l->v[l->n++] = dup(s);
}

static void list_free(StrList *l) {
    for (size_t i = 0; i < l->n; i++) free(l->v[i]);
    free(l->v);
}

static void delims_free(DelimList *l) {
    for (size_t i = 0; i < l->n; i++) {
        free(l->v[i].open);
        free(l->v[i].close);
    }
    free(l->v);
}

void syntax_free(Syntax *syn) {
    if (!syn) return;
    free(syn->name);
    list_free(&syn->files);
    list_free(&syn->shebangs);
    delims_free(&syn->line_comments);
    delims_free(&syn->block_comments);
    delims_free(&syn->strings);
    free(syn->preproc);
    for (size_t i = 0; i < syn->nwords; i++) free(syn->words[i].text);
    free(syn->words);
    free(syn);
}

const char *syntax_name(const Syntax *syn) {
    return syn->name;
}

void hl_spans_free(HlSpans *spans) {
    free(spans->v);
    *spans = (HlSpans){};
}

/* ------------------------------------------------------------------------ */
/* Words                                                                     */
/* ------------------------------------------------------------------------ */

static int lower(int c) {
    return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c;
}

static int compare(const char *a, size_t al, const char *b, size_t bl, bool icase) {
    size_t n = al < bl ? al : bl;
    for (size_t i = 0; i < n; i++) {
        int ca = (unsigned char)a[i], cb = (unsigned char)b[i];
        if (icase) {
            ca = lower(ca);
            cb = lower(cb);
        }
        if (ca != cb) return ca - cb;
    }
    return (al > bl) - (al < bl);
}

static int word_cmp_exact(const void *a, const void *b) {
    const Word *x = a, *y = b;
    return compare(x->text, x->len, y->text, y->len, false);
}

static int word_cmp_icase(const void *a, const void *b) {
    const Word *x = a, *y = b;
    return compare(x->text, x->len, y->text, y->len, true);
}

static HlClass lookup(const Syntax *syn, const char *s, size_t n) {
    size_t lo = 0, hi = syn->nwords;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        int c = compare(syn->words[mid].text, syn->words[mid].len, s, n, syn->ignore_case);
        if (c == 0) return syn->words[mid].cls;
        if (c < 0)
            lo = mid + 1;
        else
            hi = mid;
    }
    return HL_NONE;
}

/* ------------------------------------------------------------------------ */
/* Parsing description files                                                 */
/* ------------------------------------------------------------------------ */

typedef struct {
    const char *source;
    size_t line;
    Str *error;
    bool failed;
} Parser;

PRINTF_LIKE(2, 3) static void fail(Parser *p, const char *fmt, ...);
static void fail(Parser *p, const char *fmt, ...) {
    if (p->failed) return;
    p->failed = true;
    char msg[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    if (p->error) str_printf(p->error, "%s:%zu: %s\n", p->source, p->line, msg);
}

static bool parse_bool(Parser *p, const char *key, const char *v, bool *out) {
    if (!strcmp(v, "yes") || !strcmp(v, "true") || !strcmp(v, "on")) {
        *out = true;
        return true;
    }
    if (!strcmp(v, "no") || !strcmp(v, "false") || !strcmp(v, "off")) {
        *out = false;
        return true;
    }
    fail(p, "%s: expected yes or no, got '%s'", key, v);
    return false;
}

static bool is_flag(const char *t) {
    return !strcmp(t, "multiline") || !strcmp(t, "nested") || !strcmp(t, "single") ||
           !strcmp(t, "word") || !strcmp(t, "noescape") || !strncmp(t, "escape=", 7);
}

/* "<open> [<close>] [flags]" for line_comment, block_comment and string. */
static void parse_delim(Parser *p, Syntax *syn, const char *key, char **tok, size_t ntok) {
    bool is_line = !strcmp(key, "line_comment"), is_block = !strcmp(key, "block_comment");
    DelimList *list = is_line    ? &syn->line_comments
                      : is_block ? &syn->block_comments
                                 : &syn->strings;
    if (ntok == 0) {
        fail(p, "%s: missing delimiter", key);
        return;
    }
    if (list->n == MAX_DELIMS) {
        fail(p, "%s: too many (at most %d)", key, MAX_DELIMS);
        return;
    }
    Delim d = {.escape = is_line || is_block ? 0 : '\\'};
    size_t i = 1;
    const char *close = nullptr;
    if (!is_line && ntok > 1 && !is_flag(tok[1])) close = tok[i++];
    if (is_block && !close) {
        fail(p, "block_comment needs an opening and a closing delimiter");
        return;
    }
    for (; i < ntok; i++) {
        const char *f = tok[i];
        bool ok = true;
        if (!strcmp(f, "multiline") && !is_line && !is_block)
            d.multiline = true;
        else if (!strcmp(f, "single") && !is_line && !is_block)
            d.single = true;
        else if (!strcmp(f, "noescape") && !is_line && !is_block)
            d.escape = 0;
        else if (!strncmp(f, "escape=", 7) && strlen(f) == 8 && !is_line && !is_block)
            d.escape = f[7];
        else if (!strcmp(f, "nested") && is_block)
            d.nested = true;
        else if (!strcmp(f, "word") && is_line)
            d.word = true;
        else
            ok = false;
        if (!ok) {
            fail(p, "%s: unknown option '%s'", key, f);
            return;
        }
    }
    d.open = dup(tok[0]);
    d.close = dup(close ? close : tok[0]);
    if (list->n == list->cap) {
        list->cap = list->cap ? list->cap * 2 : 4;
        list->v = xrealloc(list->v, list->cap * sizeof *list->v);
    }
    list->v[list->n++] = d;
}

static void add_words(Syntax *syn, char **tok, size_t ntok, HlClass cls) {
    for (size_t i = 0; i < ntok; i++) {
        if (syn->nwords == syn->capwords) {
            syn->capwords = syn->capwords ? syn->capwords * 2 : 64;
            syn->words = xrealloc(syn->words, syn->capwords * sizeof *syn->words);
        }
        size_t len = strlen(tok[i]);
        syn->words[syn->nwords++] = (Word){.text = dup_n(tok[i], len), .len = len, .cls = cls};
    }
}

static void parse_line(Parser *p, Syntax *syn, char *line) {
    char *s = line;
    while (*s == ' ' || *s == '\t') s++;
    if (*s == '\0' || *s == '#') return; /* blank or comment */

    char *eq = strchr(s, '=');
    if (!eq) {
        fail(p, "expected 'key = value'");
        return;
    }
    char *key_end = eq;
    while (key_end > s && (key_end[-1] == ' ' || key_end[-1] == '\t')) key_end--;
    *key_end = '\0';
    const char *key = s;
    char *value = eq + 1;

    char *tok[MAX_TOKENS];
    size_t ntok = 0;
    for (char *t = strtok(value, " \t\r"); t; t = strtok(nullptr, " \t\r")) {
        if (ntok == MAX_TOKENS) {
            fail(p, "too many words on one line (at most %d)", MAX_TOKENS);
            return;
        }
        tok[ntok++] = t;
    }

    if (!strcmp(key, "name")) {
        if (ntok != 1) {
            fail(p, "name: expected one word");
            return;
        }
        free(syn->name);
        syn->name = dup(tok[0]);
    } else if (!strcmp(key, "files")) {
        for (size_t i = 0; i < ntok; i++) list_push(&syn->files, tok[i]);
    } else if (!strcmp(key, "shebang")) {
        for (size_t i = 0; i < ntok; i++) list_push(&syn->shebangs, tok[i]);
    } else if (!strcmp(key, "line_comment") || !strcmp(key, "block_comment") ||
               !strcmp(key, "string")) {
        parse_delim(p, syn, key, tok, ntok);
    } else if (!strcmp(key, "preprocessor")) {
        if (ntok != 1) {
            fail(p, "preprocessor: expected one marker, like #");
            return;
        }
        free(syn->preproc);
        syn->preproc = dup(tok[0]);
    } else if (!strcmp(key, "keywords")) {
        add_words(syn, tok, ntok, HL_KEYWORD);
    } else if (!strcmp(key, "types")) {
        add_words(syn, tok, ntok, HL_TYPE);
    } else if (!strcmp(key, "constants")) {
        add_words(syn, tok, ntok, HL_CONSTANT);
    } else if (!strcmp(key, "word_chars")) {
        size_t len = 0;
        for (size_t i = 0; i < ntok; i++) len += strlen(tok[i]);
        if (len >= sizeof syn->word_chars) {
            fail(p, "word_chars: at most %zu characters", sizeof syn->word_chars - 1);
            return;
        }
        syn->word_chars[0] = '\0';
        for (size_t i = 0; i < ntok; i++) strcat(syn->word_chars, tok[i]);
    } else if (!strcmp(key, "ignore_case") || !strcmp(key, "functions")) {
        if (ntok != 1) {
            fail(p, "%s: expected yes or no", key);
            return;
        }
        parse_bool(p, key, tok[0], !strcmp(key, "functions") ? &syn->functions : &syn->ignore_case);
    } else {
        fail(p, "unknown key '%s'", key);
    }
}

Syntax *syntax_parse(const char *text, size_t len, const char *source, Str *error) {
    Syntax *syn = xmalloc(sizeof *syn);
    *syn = (Syntax){.functions = true};
    Parser p = {.source = source, .error = error};

    size_t i = 0;
    while (i < len && !p.failed) {
        p.line++;
        size_t end = i;
        while (end < len && text[end] != '\n') end++;
        if (end - i >= MAX_LINE) {
            fail(&p, "line too long (at most %d bytes)", MAX_LINE - 1);
            break;
        }
        char line[MAX_LINE];
        memcpy(line, text + i, end - i);
        line[end - i] = '\0';
        parse_line(&p, syn, line);
        i = end + 1;
    }
    if (!p.failed && !syn->name) {
        p.line = 1;
        fail(&p, "missing 'name = ...'");
    }
    if (p.failed) {
        syntax_free(syn);
        return nullptr;
    }
    qsort(syn->words, syn->nwords, sizeof *syn->words,
          syn->ignore_case ? word_cmp_icase : word_cmp_exact);
    return syn;
}

/* ------------------------------------------------------------------------ */
/* File matching                                                             */
/* ------------------------------------------------------------------------ */

/* "python3.12" matches "python3": the rest is a version number. */
static bool interpreter_matches(const char *have, size_t len, const char *want) {
    size_t wl = strlen(want);
    if (len < wl || memcmp(have, want, wl) != 0) return false;
    for (size_t i = wl; i < len; i++)
        if (!((have[i] >= '0' && have[i] <= '9') || have[i] == '.')) return false;
    return true;
}

bool syntax_matches(const Syntax *syn, const char *path, const char *first_line, size_t first_len) {
    if (path) {
        const char *slash = strrchr(path, '/');
        const char *base = slash ? slash + 1 : path;
        for (size_t i = 0; i < syn->files.n; i++)
            if (fnmatch(syn->files.v[i], base, 0) == 0) return true;
    }
    if (!first_line || first_len < 3 || first_line[0] != '#' || first_line[1] != '!') return false;

    /* "#!/usr/bin/env -S python3 -u" -> "python3" */
    const char *s = first_line + 2, *end = first_line + first_len;
    const char *words[4];
    size_t lens[4], n = 0;
    while (s < end && n < 4) {
        while (s < end && (*s == ' ' || *s == '\t')) s++;
        const char *w = s;
        while (s < end && *s != ' ' && *s != '\t' && *s != '\r') s++;
        if (s > w) {
            words[n] = w;
            lens[n++] = (size_t)(s - w);
        }
    }
    for (size_t k = 0; k < n; k++) {
        const char *w = words[k];
        size_t wl = lens[k];
        for (size_t j = wl; j > 0; j--)
            if (w[j - 1] == '/') {
                w += j;
                wl -= j;
                break;
            }
        if (wl == 3 && !memcmp(w, "env", 3)) continue;
        if (wl > 0 && w[0] == '-') continue; /* env options */
        for (size_t i = 0; i < syn->shebangs.n; i++)
            if (interpreter_matches(w, wl, syn->shebangs.v[i])) return true;
        return false;
    }
    return false;
}

/* ------------------------------------------------------------------------ */
/* Highlighting a line                                                       */
/* ------------------------------------------------------------------------ */

static void emit(HlSpans *out, size_t a, size_t b, HlClass cls) {
    if (!out || a >= b || cls == HL_NONE) return;
    if (out->n == out->cap) {
        out->cap = out->cap ? out->cap * 2 : 32;
        out->v = xrealloc(out->v, out->cap * sizeof *out->v);
    }
    out->v[out->n++] = (HlSpan){.start = a, .end = b, .cls = cls};
}

static bool starts(const char *s, size_t n, size_t i, const char *tok) {
    size_t k = strlen(tok);
    return k > 0 && i + k <= n && memcmp(s + i, tok, k) == 0;
}

static bool ident_start(const Syntax *syn, unsigned char c) {
    return c == '_' || (lower(c) >= 'a' && lower(c) <= 'z') || c >= 0x80 ||
           (c != '\0' && strchr(syn->word_chars, c) != nullptr);
}

static bool ident_char(const Syntax *syn, unsigned char c) {
    return ident_start(syn, c) || (c >= '0' && c <= '9');
}

/*
 * Scan the body of a comment or string from i. Returns the index just after
 * the closing delimiter, or n with *closed = false if the line ends first.
 */
static size_t scan_close(const char *s, size_t n, size_t i, const Delim *d, unsigned *depth,
                         bool *closed) {
    size_t open_len = strlen(d->open), close_len = strlen(d->close);
    while (i < n) {
        if (d->escape && s[i] == d->escape) {
            i = i + 2 < n ? i + 2 : n;
            continue;
        }
        if (starts(s, n, i, d->close)) {
            i += close_len;
            if (!d->nested || --*depth == 0) {
                *closed = true;
                return i;
            }
            continue;
        }
        if (d->nested && starts(s, n, i, d->open)) {
            if (*depth < MAX_DEPTH) ++*depth;
            i += open_len;
            continue;
        }
        i++;
    }
    *closed = false;
    return n;
}

/* A one-character literal after its opening quote: 'x', '\n', '\u{1F600}'.
 * Returns the end, or 0 if this is not one (like the lifetime 'a in Rust). */
static size_t scan_single(const char *s, size_t n, size_t i, const Delim *d) {
    if (i >= n) return 0;
    if (d->escape && s[i] == d->escape) {
        for (size_t j = i + 2; j < n && j <= i + SINGLE_ESCAPE; j++)
            if (starts(s, n, j, d->close)) return j + strlen(d->close);
        return 0;
    }
    size_t j = i + 1;
    while (j < n && ((unsigned char)s[j] & 0xC0) == 0x80) j++; /* one UTF-8 character */
    return starts(s, n, j, d->close) ? j + strlen(d->close) : 0;
}

static size_t scan_number(const char *s, size_t n, size_t i) {
    size_t j = i + 1;
    while (j < n) {
        unsigned char c = (unsigned char)s[j];
        bool exp = (c == 'e' || c == 'E' || c == 'p' || c == 'P') && j + 1 < n &&
                   (s[j + 1] == '+' || s[j + 1] == '-');
        if (exp)
            j += 2;
        else if (c == '_' || c == '.' || (c >= '0' && c <= '9') ||
                 (lower(c) >= 'a' && lower(c) <= 'z'))
            j++;
        else
            break;
    }
    return j;
}

HlState syntax_line(const Syntax *syn, const char *s, size_t n, HlState in, HlSpans *out) {
    if (out) out->n = 0;
    size_t i = 0;

    /* Continue a comment or string from the previous line. */
    if (in) {
        unsigned kind = in >> 24, depth = in & 0xFFFF;
        size_t index = in >> 16 & 0xFF;
        const DelimList *list = kind == STATE_COMMENT ? &syn->block_comments : &syn->strings;
        if (index < list->n) {
            bool closed;
            i = scan_close(s, n, 0, &list->v[index], &depth, &closed);
            emit(out, 0, i, kind == STATE_COMMENT ? HL_COMMENT : HL_STRING);
            if (!closed) return make_state(kind, index, depth); /* still inside */
        }
    }

    bool line_start = true;
    while (i < n) {
        unsigned char c = (unsigned char)s[i];
        if (c == ' ' || c == '\t') {
            i++;
            continue;
        }

        if (line_start && syn->preproc && starts(s, n, i, syn->preproc)) { /* #include */
            size_t j = i + strlen(syn->preproc);
            while (j < n && (s[j] == ' ' || s[j] == '\t')) j++;
            while (j < n && ident_char(syn, (unsigned char)s[j])) j++;
            emit(out, i, j, HL_PREPROC);
            i = j;
            line_start = false;
            continue;
        }
        line_start = false;

        bool matched = false;
        /* Block comments first: Lua's --[[ must win over its -- line comment. */
        for (size_t k = 0; k < syn->block_comments.n && !matched; k++) {
            const Delim *d = &syn->block_comments.v[k];
            if (!starts(s, n, i, d->open)) continue;
            unsigned depth = 1;
            bool closed;
            size_t end = scan_close(s, n, i + strlen(d->open), d, &depth, &closed);
            emit(out, i, end, HL_COMMENT);
            if (!closed) return make_state(STATE_COMMENT, k, d->nested ? depth : 0);
            i = end;
            matched = true;
        }
        if (matched) continue;

        for (size_t k = 0; k < syn->line_comments.n; k++) {
            const Delim *d = &syn->line_comments.v[k];
            if (d->word && i > 0 && s[i - 1] != ' ' && s[i - 1] != '\t') continue;
            if (starts(s, n, i, d->open)) {
                emit(out, i, n, HL_COMMENT);
                return 0;
            }
        }

        for (size_t k = 0; k < syn->strings.n && !matched; k++) {
            const Delim *d = &syn->strings.v[k];
            if (!starts(s, n, i, d->open)) continue;
            size_t body = i + strlen(d->open);
            if (d->single) {
                size_t end = scan_single(s, n, body, d);
                if (end == 0) continue; /* not a literal: try other rules */
                emit(out, i, end, HL_STRING);
                i = end;
                matched = true;
                continue;
            }
            unsigned depth = 0;
            bool closed;
            size_t end = scan_close(s, n, body, d, &depth, &closed);
            emit(out, i, end, HL_STRING);
            if (!closed) return d->multiline ? make_state(STATE_STRING, k, 0) : 0;
            i = end;
            matched = true;
        }
        if (matched) continue;

        if ((c >= '0' && c <= '9') ||
            (c == '.' && i + 1 < n && s[i + 1] >= '0' && s[i + 1] <= '9')) {
            size_t end = scan_number(s, n, i);
            emit(out, i, end, HL_NUMBER);
            i = end;
            continue;
        }

        if (ident_start(syn, c)) {
            size_t end = i + 1;
            while (end < n && ident_char(syn, (unsigned char)s[end])) end++;
            HlClass cls = lookup(syn, s + i, end - i);
            if (cls == HL_NONE && syn->functions) { /* name( is a call or a definition */
                size_t k = end;
                while (k < n && s[k] == ' ') k++;
                if (k < n && s[k] == '(') cls = HL_FUNCTION;
            }
            emit(out, i, end, cls);
            i = end;
            continue;
        }
        i++; /* operators and punctuation stay plain */
    }
    return 0;
}

/* ------------------------------------------------------------------------ */
/* Registry                                                                  */
/* ------------------------------------------------------------------------ */

static Syntax **registry;
static size_t reg_n, reg_cap;
static bool reg_ready;

/* Add a language; one with the same name is replaced and the new one moves
 * to the end, so it is found first. */
static void registry_add(Syntax *syn) {
    for (size_t i = 0; i < reg_n; i++) {
        if (strcasecmp(registry[i]->name, syn->name) != 0) continue;
        syntax_free(registry[i]);
        memmove(&registry[i], &registry[i + 1], (reg_n - i - 1) * sizeof *registry);
        reg_n--;
        break;
    }
    if (reg_n == reg_cap) {
        reg_cap = reg_cap ? reg_cap * 2 : 32;
        registry = xrealloc(registry, reg_cap * sizeof *registry);
    }
    registry[reg_n++] = syn;
}

static int name_cmp(const void *a, const void *b) {
    return strcmp(*(char *const *)a, *(char *const *)b);
}

static bool read_file(const char *path, Str *out) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    char buf[4096];
    size_t n;
    str_append(out, "", 0);
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) str_append(out, buf, n);
    bool ok = !ferror(f);
    fclose(f);
    return ok;
}

size_t syntax_load_dir(const char *dir, Str *errors) {
    DIR *d = opendir(dir);
    if (!d) return 0;
    StrList names = {};
    struct dirent *ent;
    while ((ent = readdir(d)) != nullptr) {
        size_t len = strlen(ent->d_name);
        if (len > 7 && !strcmp(ent->d_name + len - 7, ".syntax")) list_push(&names, ent->d_name);
    }
    closedir(d);
    if (names.n) qsort(names.v, names.n, sizeof *names.v, name_cmp); /* deterministic order */

    size_t loaded = 0;
    for (size_t i = 0; i < names.n; i++) {
        Str path = {}, text = {};
        str_printf(&path, "%s/%s", dir, names.v[i]);
        if (!read_file(path.data, &text)) {
            if (errors) str_printf(errors, "%s: %s\n", path.data, strerror(errno));
        } else {
            Syntax *syn = syntax_parse(text.data, text.len, path.data, errors);
            if (syn) {
                registry_add(syn);
                loaded++;
            }
        }
        str_free(&path);
        str_free(&text);
    }
    list_free(&names);
    return loaded;
}

static bool user_dir(Str *out) {
    const char *v;
    if ((v = getenv("TED_SYNTAX_DIR")) && *v)
        str_puts(out, v);
    else if ((v = getenv("XDG_CONFIG_HOME")) && *v)
        str_printf(out, "%s/ted/syntax", v);
    else if ((v = getenv("HOME")) && *v)
        str_printf(out, "%s/.config/ted/syntax", v);
    else
        return false;
    return true;
}

void syntax_init(Str *errors) {
    if (reg_ready) return;
    reg_ready = true;
    for (const BuiltinSyntax *b = builtin_syntaxes; b->file; b++) {
        Str text = {};
        str_append(&text, "", 0);
        for (const char *const *line = b->lines; *line; line++) {
            str_puts(&text, *line);
            str_puts(&text, "\n");
        }
        Syntax *syn = syntax_parse(text.data, text.len, b->file, errors);
        if (syn) registry_add(syn);
        str_free(&text);
    }
    Str dir = {};
    if (user_dir(&dir)) syntax_load_dir(dir.data, errors);
    str_free(&dir);
}

const Syntax *syntax_find(const char *path, const char *first_line, size_t first_len) {
    for (size_t i = reg_n; i > 0; i--)
        if (syntax_matches(registry[i - 1], path, first_line, first_len)) return registry[i - 1];
    return nullptr;
}

const Syntax *syntax_by_name(const char *name) {
    for (size_t i = reg_n; i > 0; i--)
        if (strcasecmp(registry[i - 1]->name, name) == 0) return registry[i - 1];
    return nullptr;
}

size_t syntax_count(void) {
    return reg_n;
}

void syntax_shutdown(void) {
    for (size_t i = 0; i < reg_n; i++) syntax_free(registry[i]);
    free(registry);
    registry = nullptr;
    reg_n = reg_cap = 0;
    reg_ready = false;
}
