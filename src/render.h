#ifndef TED_RENDER_H
#define TED_RENDER_H

#include "util.h"

#include <stddef.h>
#include <stdint.h>

/*
 * Screen: a double-buffered grid of cells.
 *
 * Each frame the UI draws into the back buffer from scratch (screen_clear,
 * screen_put, ...). screen_render() compares it with what the terminal shows
 * (the front buffer) and emits only the escape sequences for cells that
 * changed, wrapped in synchronized-output markers so the terminal paints the
 * frame at once, without flicker or tearing.
 */

/* Colours: 0 = terminal default, an index into the 256-colour palette, or 24-bit RGB. */
#define COLOR_DEFAULT 0u
#define COLOR_IDX(n)  (0x01000000u | (uint32_t)(n))
#define COLOR_RGB(r, g, b)                                                                         \
    (0x02000000u | ((uint32_t)(r) << 16) | ((uint32_t)(g) << 8) | (uint32_t)(b))

enum {
    ATTR_BOLD = 1u << 0,
    ATTR_DIM = 1u << 1,
    ATTR_ITALIC = 1u << 2,
    ATTR_UNDERLINE = 1u << 3,
    ATTR_REVERSE = 1u << 4,
};

typedef struct {
    uint32_t fg, bg;
    uint8_t attrs;
} Style;

#define CELL_TEXT_MAX 15

/*
 * One terminal cell. A wide character occupies two cells: the head holds the
 * text and width 2, the cell to its right is a continuation (empty text,
 * width 0). A grapheme keeps its combining marks / ZWJ sequence in `text`.
 */
typedef struct {
    char text[CELL_TEXT_MAX + 1];
    uint8_t width;
    Style style;
} Cell;

typedef struct Screen Screen;

[[nodiscard]] Screen *screen_new(int rows, int cols);
void screen_free(Screen *s);

/* Change the size; the next render repaints everything. */
void screen_resize(Screen *s, int rows, int cols);
int screen_rows(const Screen *s);
int screen_cols(const Screen *s);

/* Force a full repaint on the next render (e.g. after the terminal was disturbed). */
void screen_invalidate(Screen *s);

/* ---- Drawing into the back buffer ---- */

/* Fill the whole back buffer with blanks in the default style. */
void screen_clear(Screen *s);

/*
 * Draw UTF-8 text starting at (row, col). Combining marks attach to the
 * previous character; control characters are shown as '?'. Text is clipped at
 * the right edge; a wide character that does not fit is replaced by a space.
 * Returns the column after the last cell drawn.
 */
int screen_put(Screen *s, int row, int col, const char *text, size_t len, Style style);

/* Paint n blank cells with the given style (status bars, selections). */
void screen_fill(Screen *s, int row, int col, int n, Style style);

/* Where the terminal cursor should be after the frame, and whether it is shown. */
void screen_set_cursor(Screen *s, int row, int col, bool visible);

/* Read back a cell (tests, debugging). */
const Cell *screen_cell(const Screen *s, int row, int col);

/* Append the back buffer as plain text, one line per row, trailing blanks
 * trimmed (tests, debugging). */
void screen_dump(const Screen *s, Str *out);

/* ---- Output ---- */

/* Append the escape sequences that bring the terminal up to date with the
 * back buffer to out, and remember the result as the new front buffer. */
void screen_render(Screen *s, Str *out);

#endif
