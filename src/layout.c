#include "layout.h"
#include "utf8.h"

#include <stdint.h>

static uint32_t decode(const char *s, size_t n, size_t i, size_t *len) {
    uint32_t cp;
    size_t k = utf8_decode((const unsigned char *)s + i, n - i, &cp);
    if (k == 0) { /* truncated sequence at the end of the line */
        k = n - i;
        cp = UTF8_REPLACEMENT;
    }
    *len = k;
    return cp;
}

bool layout_next(const char *s, size_t n, size_t *pos, int *col, int tab_width, Glyph *g) {
    size_t i = *pos;
    if (i >= n) return false;

    size_t k;
    uint32_t cp = decode(s, n, i, &k);
    *g = (Glyph){.start = i, .col = *col};
    if (cp == '\t') {
        g->tab = true;
        g->width = tab_width - *col % tab_width;
    } else {
        int w = utf8_width(cp);
        g->width = w == 2 ? 2 : 1; /* controls show as '?', a stray mark as a blank */
    }
    i += k;

    /* Absorb combining marks and ZWJ-joined code points into the cluster. */
    bool join = cp == 0x200D;
    while (!g->tab && i < n) {
        uint32_t next = decode(s, n, i, &k);
        if (utf8_width(next) != 0 && !join) break;
        join = next == 0x200D;
        i += k;
    }

    g->len = i - g->start;
    *col += g->width;
    *pos = i;
    return true;
}

int layout_col_of(const char *s, size_t n, size_t byte, int tab_width) {
    size_t pos = 0;
    int col = 0;
    Glyph g;
    while (layout_next(s, n, &pos, &col, tab_width, &g))
        if (byte < g.start + g.len) return g.col;
    return col;
}

size_t layout_byte_at(const char *s, size_t n, int col, int tab_width) {
    size_t pos = 0;
    int c = 0;
    Glyph g;
    while (layout_next(s, n, &pos, &c, tab_width, &g))
        if (col < g.col + g.width) return g.start;
    return n;
}

size_t layout_next_boundary(const char *s, size_t n, size_t pos) {
    size_t p = 0;
    int col = 0;
    Glyph g;
    while (layout_next(s, n, &p, &col, 8, &g))
        if (g.start + g.len > pos) return g.start + g.len; /* end of the glyph at or after pos */
    return n;
}

size_t layout_prev_boundary(const char *s, size_t n, size_t pos) {
    size_t p = 0, prev = 0;
    int col = 0;
    Glyph g;
    while (layout_next(s, n, &p, &col, 8, &g)) {
        if (g.start >= pos) break;
        prev = g.start;
    }
    return prev;
}

/* 0 = blank, 1 = word (letters, digits, '_', any non-ASCII), 2 = punctuation. */
static int char_class(unsigned char c) {
    if (c == ' ' || c == '\t') return 0;
    if (c >= 0x80 || c == '_' || (c >= '0' && c <= '9') || ((c | 0x20) >= 'a' && (c | 0x20) <= 'z'))
        return 1;
    return 2;
}

size_t layout_word_right(const char *s, size_t n, size_t pos) {
    while (pos < n && char_class((unsigned char)s[pos]) == 0) pos++;
    if (pos >= n) return n;
    int cls = char_class((unsigned char)s[pos]);
    while (pos < n && char_class((unsigned char)s[pos]) == cls) pos++;
    return pos;
}

size_t layout_word_left(const char *s, size_t n, size_t pos) {
    if (pos > n) pos = n;
    while (pos > 0 && char_class((unsigned char)s[pos - 1]) == 0) pos--;
    if (pos == 0) return 0;
    int cls = char_class((unsigned char)s[pos - 1]);
    while (pos > 0 && char_class((unsigned char)s[pos - 1]) == cls) pos--;
    return pos;
}

void layout_word_bounds(const char *s, size_t n, size_t pos, size_t *from, size_t *to) {
    if (n == 0) {
        *from = *to = 0;
        return;
    }
    if (pos >= n) pos = n - 1;
    int cls = char_class((unsigned char)s[pos]);
    size_t a = pos, b = pos;
    while (a > 0 && char_class((unsigned char)s[a - 1]) == cls) a--;
    while (b < n && char_class((unsigned char)s[b]) == cls) b++;
    *from = a;
    *to = b;
}
