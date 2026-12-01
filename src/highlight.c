#include "highlight.h"

#include <stdlib.h>

void highlighter_init(Highlighter *h, const Syntax *syn) {
    *h = (Highlighter){.syn = syn};
}

void highlighter_free(Highlighter *h) {
    free(h->states);
    str_free(&h->line);
    hl_spans_free(&h->spans);
    *h = (Highlighter){};
}

void highlighter_invalidate(Highlighter *h, size_t line) {
    if (h->valid > line + 1) h->valid = line + 1; /* the line's own start state still holds */
}

static int append_chunk(const char *data, size_t len, void *ud) {
    str_append(ud, data, len);
    return 0;
}

/* Text of a line without its "\n" or "\r\n". */
static void read_line(Highlighter *h, const Buffer *b, size_t line) {
    size_t start = buffer_line_start(b, line), end = buffer_line_end(b, line);
    str_clear(&h->line);
    str_append(&h->line, "", 0);
    buffer_for_each_chunk(b, start, end - start, append_chunk, &h->line);
    if (end < buffer_length(b) && h->line.len > 0 && h->line.data[h->line.len - 1] == '\r')
        h->line.len--;
}

static void push_state(Highlighter *h, HlState st) {
    if (h->valid == h->cap) {
        h->cap = h->cap ? h->cap * 2 : 256;
        h->states = xrealloc(h->states, h->cap * sizeof *h->states);
    }
    h->states[h->valid++] = st;
}

const HlSpans *highlighter_line(Highlighter *h, const Buffer *b, size_t line, const char *s,
                                size_t n) {
    h->spans.n = 0;
    if (!h->syn) return &h->spans;

    if (h->valid == 0) push_state(h, 0);
    while (h->valid <= line) { /* bring the cached states up to this line */
        size_t l = h->valid - 1;
        read_line(h, b, l);
        push_state(h, syntax_line(h->syn, h->line.data, h->line.len, h->states[l], nullptr));
    }
    syntax_line(h->syn, s, n, h->states[line], &h->spans);
    return &h->spans;
}
