#ifndef TED_LAYOUT_H
#define TED_LAYOUT_H

#include <stddef.h>

/*
 * Layout of one line of text on screen columns.
 *
 * A line is split into glyphs: a grapheme cluster (a character plus its
 * combining marks, or a ZWJ emoji sequence) or a tab. The cursor always sits
 * on a glyph boundary, so it never lands inside "é" or "👨‍👩‍👧".
 * All positions are byte offsets within the line; columns start at 0.
 */

typedef struct {
    size_t start, len; /* bytes */
    int col, width;    /* screen columns; a tab extends to the next tab stop */
    bool tab;
} Glyph;

/* Iterate glyphs: start with *pos = 0, *col = 0. Returns false at the end. */
bool layout_next(const char *s, size_t n, size_t *pos, int *col, int tab_width, Glyph *g);

/* Screen column of byte offset `byte` (the start of the glyph containing it). */
int layout_col_of(const char *s, size_t n, size_t byte, int tab_width);

/* Byte offset of the glyph covering column `col`; past the end -> n. */
size_t layout_byte_at(const char *s, size_t n, int col, int tab_width);

/* Neighbouring glyph boundaries. */
size_t layout_next_boundary(const char *s, size_t n, size_t pos);
size_t layout_prev_boundary(const char *s, size_t n, size_t pos);

/* Word movement within a line, like Ctrl+Left / Ctrl+Right in most editors:
 * skip blanks, then a run of word characters or a run of punctuation. */
size_t layout_word_right(const char *s, size_t n, size_t pos);
size_t layout_word_left(const char *s, size_t n, size_t pos);

/* The run of same-class characters (word, punctuation or blanks) at pos, as
 * [*from, *to): what a double click selects. At the end of the line, the run
 * just before pos. */
void layout_word_bounds(const char *s, size_t n, size_t pos, size_t *from, size_t *to);

#endif
