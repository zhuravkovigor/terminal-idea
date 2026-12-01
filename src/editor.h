#ifndef TED_EDITOR_H
#define TED_EDITOR_H

#include "buffer.h"
#include "input.h"
#include "render.h"

#include <stddef.h>

/*
 * The editor: a buffer, a cursor and a viewport.
 *
 * The logic is separate from terminal I/O: editor_handle() takes an input
 * event, editor_draw() paints a frame into a Screen. editor_run() wires them
 * to the real terminal; tests drive the same functions directly.
 *
 * Keys (no modes, nothing to learn):
 *   arrows, Home/End, PgUp/PgDn, Ctrl+Home/End    move
 *   Ctrl+Left/Right                               move by word
 *   Backspace/Delete, Ctrl+Backspace/Delete       delete char / word
 *   Enter (keeps indentation), Tab, Shift+Tab     edit, indent, outdent
 *   Ctrl+S save, Ctrl+Z undo, Ctrl+Y / Ctrl+Shift+Z redo, Ctrl+Q quit
 *   mouse: click to place the cursor, wheel to scroll; paste works as one step.
 */
typedef struct Editor Editor;

/* Open a file; a missing file becomes a new, empty buffer saved on Ctrl+S.
 * path == nullptr opens an untitled buffer. Returns nullptr with errno set. */
[[nodiscard]] Editor *editor_open(const char *path);

/* Editor over in-memory text (tests). `path` is used for saving and may be nullptr. */
[[nodiscard]] Editor *editor_new(const char *path, const char *text, size_t len);

void editor_free(Editor *e);

/* Screen size the editor lays itself out for (the status bar takes the last row). */
void editor_resize(Editor *e, int rows, int cols);

void editor_handle(Editor *e, const InputEvent *ev);
void editor_draw(Editor *e, Screen *s);

bool editor_should_quit(const Editor *e);
Buffer *editor_buffer(Editor *e);
size_t editor_cursor(const Editor *e);
const char *editor_message(const Editor *e); /* status-bar message, "" if none */

/* Run full-screen on the terminal until the user quits. Returns the exit code. */
[[nodiscard]] int editor_run(const char *path);

#endif
