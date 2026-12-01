#ifndef TED_SEARCH_H
#define TED_SEARCH_H

#include "buffer.h"
#include "util.h"

#include <stddef.h>

/*
 * Finding text in a buffer.
 *
 * The buffer is copied into one flat array (a few milliseconds even for
 * large files), so matches that straddle piece-table boundaries are found
 * like any other. A query never contains a line break, so neither does a
 * match.
 */

enum { SEARCH_MAX_MATCHES = 1000000 };

typedef struct {
    Str text;              /* snapshot of the buffer, case-folded when ignoring case */
    const Buffer *snap_of; /* the snapshot is reused while the buffer is unchanged */
    size_t snap_version;
    bool snap_folded;
    size_t *pos; /* start offsets of the matches, ascending */
    size_t n, cap;
    bool capped; /* stopped at SEARCH_MAX_MATCHES */
    size_t len;  /* length of every match in bytes */
} Matches;

/* Find every occurrence of needle[0..n) in the buffer. */
void matches_find(Matches *m, const Buffer *b, const char *needle, size_t n, bool ignore_case,
                  bool whole_word);
void matches_free(Matches *m);

/* Index of the first match starting at or after `from` (m->n if none). */
size_t matches_at_or_after(const Matches *m, size_t from);

/* Index of the first match that ends after `from` (for drawing a line). */
size_t matches_ending_after(const Matches *m, size_t from);

/* Lower-case ASCII, Latin-1, Greek and Cyrillic letters in place. Every
 * mapping keeps the UTF-8 length, so offsets stay valid. */
void search_fold(char *s, size_t n);

/* Does the text contain an upper-case letter? (smart case: a query with one
 * is matched case-sensitively). */
bool search_has_upper(const char *s, size_t n);

#endif
