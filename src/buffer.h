#ifndef TED_BUFFER_H
#define TED_BUFFER_H

#include <stddef.h>

/*
 * Text buffer: a piece table stored in a balanced tree (treap).
 *
 * The text is never edited in place. It is described by a sequence of pieces,
 * each pointing into one of two append-only sources:
 *   - ORIGINAL: the file contents as loaded,
 *   - ADD:      every piece of text ever inserted.
 * Insert = append to ADD + splice a piece in. Delete = drop pieces.
 *
 * The pieces live in a treap ordered by position. Every node keeps the total
 * length and newline count of its subtree, so position and line lookups,
 * inserts and deletes are all O(log pieces), independent of file size.
 *
 * Because sources are immutable, a deleted range can be restored from its
 * pieces without copying text, which is what undo will build on.
 *
 * Positions are byte offsets. Lines are split on '\n' only; CRLF handling and
 * UTF-8 awareness belong to the layers above.
 */
typedef struct Buffer Buffer;

Buffer *buffer_new(void);
Buffer *buffer_from_mem(const char *data, size_t len); /* copies data */
void buffer_free(Buffer *b);

/* Load a file. Returns NULL with errno set on failure (ENOENT: no such file). */
Buffer *buffer_load_file(const char *path);

/*
 * Save atomically: write to a temporary file in the same directory, fsync,
 * then rename over the target. A crash or full disk never leaves a half-written
 * file. Keeps the permissions of an existing file and follows symlinks.
 * Returns 0, or -1 with errno set.
 */
int buffer_save_file(const Buffer *b, const char *path);

size_t buffer_length(const Buffer *b);
size_t buffer_line_count(const Buffer *b); /* number of '\n' + 1 */

/* Edits. Positions past the end are clamped. */
void buffer_insert(Buffer *b, size_t pos, const char *text, size_t len);
void buffer_delete(Buffer *b, size_t pos, size_t len);

/* Copy up to len bytes starting at pos into out. Returns bytes copied. */
size_t buffer_read(const Buffer *b, size_t pos, char *out, size_t len);

/* Like buffer_read, into a new NUL-terminated string. Free with free(). */
char *buffer_text(const Buffer *b, size_t pos, size_t len);

/*
 * Visit [pos, pos+len) as contiguous chunks without copying.
 * fn returns non-zero to stop early; that value is returned.
 */
typedef int (*BufferChunkFn)(const char *data, size_t len, void *userdata);
int buffer_for_each_chunk(const Buffer *b, size_t pos, size_t len, BufferChunkFn fn,
                          void *userdata);

/* Line <-> offset. Lines are 0-based. */
size_t buffer_line_start(const Buffer *b, size_t line); /* line past the end -> length */
size_t buffer_line_end(const Buffer *b, size_t line);   /* offset of its '\n' or length */
size_t buffer_line_of(const Buffer *b, size_t pos);     /* line containing pos */

/* Number of pieces (for tests and debugging). */
size_t buffer_piece_count(const Buffer *b);

#endif
