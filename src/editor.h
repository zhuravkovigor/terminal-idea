#ifndef TED_EDITOR_H
#define TED_EDITOR_H

/*
 * Open `path` (or an empty buffer if path is nullptr or the file does not
 * exist yet) full-screen and run until the user quits.
 * Returns the process exit code.
 *
 * Currently a read-only preview: scrolling with arrows, PgUp/PgDn,
 * Ctrl+Home/End and the mouse wheel; Ctrl+Q quits. Editing comes next.
 */
[[nodiscard]] int editor_run(const char *path);

#endif
