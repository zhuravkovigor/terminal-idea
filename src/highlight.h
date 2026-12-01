#ifndef TED_HIGHLIGHT_H
#define TED_HIGHLIGHT_H

#include "buffer.h"
#include "syntax.h"

/*
 * Highlighting a buffer incrementally.
 *
 * A line's colours depend on whether it starts inside a multi-line comment or
 * string, i.e. on the state at the end of the previous line. Those states are
 * cached for every line start. After an edit only the states from the edited
 * line on are dropped, and they are recomputed lazily, up to the lines that
 * are actually drawn.
 */
typedef struct {
    const Syntax *syn; /* nullptr: plain text */
    HlState *states;   /* states[l] = state at the start of line l, for l < valid */
    size_t valid, cap;
    Str line;      /* scratch */
    HlSpans spans; /* result of the last highlighter_line() */
} Highlighter;

void highlighter_init(Highlighter *h, const Syntax *syn);
void highlighter_free(Highlighter *h);

/* Line `line` changed: the states of the lines after it are stale. */
void highlighter_invalidate(Highlighter *h, size_t line);

/* Spans for line `line`, whose text (without the line break) is s[0..n).
 * Valid until the next call. */
const HlSpans *highlighter_line(Highlighter *h, const Buffer *b, size_t line, const char *s,
                                size_t n);

#endif
