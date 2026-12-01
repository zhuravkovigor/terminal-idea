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

[[nodiscard]] Buffer *buffer_new(void);
[[nodiscard]] Buffer *buffer_from_mem(const char *data, size_t len); /* copies data */
void buffer_free(Buffer *b);

/* Load a file. Returns nullptr with errno set on failure (ENOENT: no such file). */
[[nodiscard]] Buffer *buffer_load_file(const char *path);

/*
 * Save atomically: write to a temporary file in the same directory, fsync,
 * then rename over the target. A crash or full disk never leaves a half-written
 * file. Keeps the permissions of an existing file and follows symlinks.
 * Returns 0, or -1 with errno set. On success the buffer is marked unmodified.
 */
[[nodiscard]] int buffer_save_file(Buffer *b, const char *path);

size_t buffer_length(const Buffer *b);
size_t buffer_line_count(const Buffer *b); /* number of '\n' + 1 */

/* Edits. Positions past the end are clamped. */
void buffer_insert(Buffer *b, size_t pos, const char *text, size_t len);
void buffer_delete(Buffer *b, size_t pos, size_t len);

/* Copy up to len bytes starting at pos into out. Returns bytes copied. */
size_t buffer_read(const Buffer *b, size_t pos, char *out, size_t len);

/* Like buffer_read, into a new NUL-terminated string. Free with free(). */
[[nodiscard]] char *buffer_text(const Buffer *b, size_t pos, size_t len);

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

/*
 * Undo / redo.
 *
 * Every insert and delete is recorded. Edits are grouped into undo steps:
 *   - typing merges into one step until a word boundary (a space after a
 *     word) or a new line, so undo removes roughly a word at a time;
 *   - Backspace / Delete runs merge into one step;
 *   - everything between buffer_undo_begin() and buffer_undo_end() is one
 *     step (multi-cursor edits, replace all, auto-indent, ...);
 *   - buffer_undo_break() ends the current step (the editor calls it on
 *     cursor jumps and after a pause in typing).
 * A new edit after undo discards the redo history.
 *
 * Undo and redo return true and set *cursor to where the cursor should go
 * (end of the restored text), or return false if there is nothing to do.
 */
bool buffer_undo(Buffer *b, size_t *cursor);
bool buffer_redo(Buffer *b, size_t *cursor);
bool buffer_can_undo(const Buffer *b);
bool buffer_can_redo(const Buffer *b);
void buffer_undo_break(Buffer *b);
void buffer_undo_begin(Buffer *b);
void buffer_undo_end(Buffer *b);

/* True if the text differs from the last save (or load). Undoing back to the
 * saved state makes it unmodified again. */
bool buffer_is_modified(const Buffer *b);

/* The lowest offset changed (by edits, undo or redo) since the previous call;
 * false if nothing changed. Used by the highlighter to know which lines to
 * re-highlight: everything before that offset is untouched. */
bool buffer_take_change(Buffer *b, size_t *from);

/* Changes every time the text changes: lets caches tell whether they are stale. */
size_t buffer_version(const Buffer *b);
void buffer_mark_saved(Buffer *b);

#endif
