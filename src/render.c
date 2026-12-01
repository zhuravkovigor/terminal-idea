#include "render.h"
#include "utf8.h"

#include <stdlib.h>
#include <string.h>

struct Screen {
    int rows, cols;
    Cell *front; /* what the terminal shows */
    Cell *back;  /* the frame being drawn */
    bool full;   /* next render repaints everything */
    int cur_row, cur_col;
    bool cur_visible;
};

static const Cell BLANK = {.text = " ", .width = 1};

static bool style_eq(Style a, Style b) {
    return a.fg == b.fg && a.bg == b.bg && a.attrs == b.attrs;
}

static bool cell_eq(const Cell *a, const Cell *b) {
    return a->width == b->width && style_eq(a->style, b->style) && strcmp(a->text, b->text) == 0;
}

static bool is_blank(const Cell *c) {
    return cell_eq(c, &BLANK);
}

static size_t cells(int rows, int cols) {
    return (size_t)rows * (size_t)cols;
}

static void fill_blank(Cell *c, size_t n) {
    for (size_t i = 0; i < n; i++) c[i] = BLANK;
}

static Cell *at(const Screen *s, Cell *buf, int row, int col) {
    (void)s;
    return &buf[(size_t)row * (size_t)s->cols + (size_t)col];
}

Screen *screen_new(int rows, int cols) {
    Screen *s = xmalloc(sizeof *s);
    *s = (Screen){};
    screen_resize(s, rows, cols);
    return s;
}

void screen_free(Screen *s) {
    if (!s) return;
    free(s->front);
    free(s->back);
    free(s);
}

void screen_resize(Screen *s, int rows, int cols) {
    if (rows < 1) rows = 1;
    if (cols < 1) cols = 1;
    size_t n = cells(rows, cols);
    s->front = xrealloc(s->front, n * sizeof *s->front);
    s->back = xrealloc(s->back, n * sizeof *s->back);
    s->rows = rows;
    s->cols = cols;
    fill_blank(s->front, n);
    fill_blank(s->back, n);
    s->full = true;
    if (s->cur_row >= rows) s->cur_row = rows - 1;
    if (s->cur_col >= cols) s->cur_col = cols - 1;
}

int screen_rows(const Screen *s) {
    return s->rows;
}

int screen_cols(const Screen *s) {
    return s->cols;
}

void screen_invalidate(Screen *s) {
    s->full = true;
}

void screen_clear(Screen *s) {
    fill_blank(s->back, cells(s->rows, s->cols));
}

const Cell *screen_cell(const Screen *s, int row, int col) {
    if (row < 0 || row >= s->rows || col < 0 || col >= s->cols) return nullptr;
    return at(s, s->back, row, col);
}

void screen_dump(const Screen *s, Str *out) {
    for (int row = 0; row < s->rows; row++) {
        size_t start = out->len, keep = out->len;
        for (int col = 0; col < s->cols; col++) {
            const Cell *c = at(s, s->back, row, col);
            if (c->width == 0) continue;
            str_puts(out, c->text);
            if (!is_blank(c) && strcmp(c->text, " ") != 0) keep = out->len;
        }
        out->len = keep > start ? keep : start; /* trim trailing blanks */
        str_append(out, "\n", 1);
    }
}

/*
 * Write one cell, keeping wide characters consistent: a wide character that
 * is partly overwritten loses its other half (which becomes a blank).
 */
static void set_cell(Screen *s, int row, int col, const char *text, size_t len, int width,
                     Style style) {
    Cell *c = at(s, s->back, row, col);
    if (c->width == 0 && col > 0) *at(s, s->back, row, col - 1) = BLANK;
    if (c->width == 2 && col + 1 < s->cols) *at(s, s->back, row, col + 1) = BLANK;
    if (width == 2) {
        Cell *next = at(s, s->back, row, col + 1);
        if (next->width == 2 && col + 2 < s->cols) *at(s, s->back, row, col + 2) = BLANK;
        *next = (Cell){.text = "", .width = 0, .style = style};
    }
    *c = (Cell){.width = (uint8_t)width, .style = style};
    memcpy(c->text, text, len);
    c->text[len] = '\0';
}

/* Append a combining mark / joined code point to an existing cell, if it fits. */
static void attach(Cell *c, const char *bytes, size_t n) {
    size_t len = strlen(c->text);
    if (len + n > CELL_TEXT_MAX) return;
    memcpy(c->text + len, bytes, n);
    c->text[len + n] = '\0';
}

int screen_put(Screen *s, int row, int col, const char *text, size_t len, Style style) {
    if (row < 0 || row >= s->rows || col < 0) return col;
    const unsigned char *p = (const unsigned char *)text;
    size_t i = 0;
    int prev = -1;     /* column of the last cell drawn by this call */
    bool join = false; /* previous code point was ZWJ: the next one joins the cluster */

    while (i < len) {
        uint32_t cp;
        size_t n = utf8_decode(p + i, len - i, &cp);
        if (n == 0) break; /* truncated sequence at the end */
        const char *bytes = text + i;
        i += n;

        int w = utf8_width(cp);
        if (w == 0 || join) {
            if (prev >= 0) attach(at(s, s->back, row, prev), bytes, n);
            join = cp == 0x200D;
            continue;
        }
        if (col >= s->cols) break;
        if (w < 0) { /* control character */
            bytes = "?";
            n = 1;
            w = 1;
        }
        if (w == 2 && col + 1 >= s->cols) { /* wide char does not fit at the edge */
            set_cell(s, row, col, " ", 1, 1, style);
            col++;
            break;
        }
        set_cell(s, row, col, bytes, n, w, style);
        prev = col;
        col += w;
    }
    return col;
}

void screen_fill(Screen *s, int row, int col, int n, Style style) {
    if (row < 0 || row >= s->rows) return;
    if (col < 0) {
        n += col;
        col = 0;
    }
    for (int end = col + n < s->cols ? col + n : s->cols; col < end; col++)
        set_cell(s, row, col, " ", 1, 1, style);
}

void screen_set_cursor(Screen *s, int row, int col, bool visible) {
    s->cur_row = row < 0 ? 0 : row >= s->rows ? s->rows - 1 : row;
    s->cur_col = col < 0 ? 0 : col >= s->cols ? s->cols - 1 : col;
    s->cur_visible = visible;
}

/* ------------------------------------------------------------------------ */
/* Rendering                                                                 */
/* ------------------------------------------------------------------------ */

static void emit_color(Str *out, int base, uint32_t c) {
    if (c == COLOR_DEFAULT) return;
    if ((c & 0xFF000000u) == 0x01000000u)
        str_printf(out, ";%d;5;%u", base, c & 0xFFu);
    else
        str_printf(out, ";%d;2;%u;%u;%u", base, (c >> 16) & 0xFFu, (c >> 8) & 0xFFu, c & 0xFFu);
}

/* SGR always starts from a reset, so the result never depends on prior state. */
static void emit_style(Str *out, Style st) {
    str_puts(out, "\x1b[0");
    if (st.attrs & ATTR_BOLD) str_puts(out, ";1");
    if (st.attrs & ATTR_DIM) str_puts(out, ";2");
    if (st.attrs & ATTR_ITALIC) str_puts(out, ";3");
    if (st.attrs & ATTR_UNDERLINE) str_puts(out, ";4");
    if (st.attrs & ATTR_REVERSE) str_puts(out, ";7");
    emit_color(out, 38, st.fg);
    emit_color(out, 48, st.bg);
    str_puts(out, "m");
}

typedef struct {
    Str *out;
    int row, col; /* terminal cursor; col = -1 when unknown */
    Style style;
    bool style_known;
} Pen;

static void pen_move(Pen *pen, int row, int col) {
    if (pen->row == row && pen->col == col) return;
    str_printf(pen->out, "\x1b[%d;%dH", row + 1, col + 1);
    pen->row = row;
    pen->col = col;
}

static void pen_style(Pen *pen, Style st) {
    if (pen->style_known && style_eq(pen->style, st)) return;
    emit_style(pen->out, st);
    pen->style = st;
    pen->style_known = true;
}

/* A narrow cell holding exactly one code point: every terminal advances by 1. */
static bool single_narrow(const Cell *c) {
    if (c->width != 1) return false;
    size_t len = strlen(c->text);
    uint32_t cp;
    return utf8_decode((const unsigned char *)c->text, len, &cp) == len;
}

/*
 * Get the terminal cursor to (row, col). A short gap of unchanged cells is
 * cheaper to print again than to jump over: a cursor move costs 6-8 bytes.
 */
enum { MAX_REPRINT_GAP = 4 };

static void skip_or_move(Pen *pen, const Cell *back_row, int row, int col) {
    if (pen->row == row && pen->col >= 0 && col > pen->col && col - pen->col <= MAX_REPRINT_GAP &&
        pen->style_known) {
        bool reprint = true;
        for (int k = pen->col; k < col && reprint; k++)
            reprint = single_narrow(&back_row[k]) && style_eq(back_row[k].style, pen->style);
        if (reprint) {
            for (int k = pen->col; k < col; k++) str_puts(pen->out, back_row[k].text);
            pen->col = col;
            return;
        }
    }
    pen_move(pen, row, col);
}

static void render_row(Screen *s, Pen *pen, int row) {
    Cell *front = at(s, s->front, row, 0);
    Cell *back = at(s, s->back, row, 0);
    int cols = s->cols;

    /* From `tail` on, the new row is blank: one "erase to end of line" does it. */
    int tail = cols;
    while (tail > 0 && is_blank(&back[tail - 1])) tail--;

    for (int col = 0; col < cols; col++) {
        if (col >= tail) {
            bool dirty = false;
            for (int k = col; k < cols && !dirty; k++) dirty = !is_blank(&front[k]);
            if (dirty) {
                pen_move(pen, row, col);
                pen_style(pen, BLANK.style);
                str_puts(pen->out, "\x1b[K");
                fill_blank(&front[col], (size_t)(cols - col));
            }
            return;
        }

        Cell *b = &back[col];
        if (b->width == 0) continue; /* continuation: drawn with its head */
        bool changed = !cell_eq(b, &front[col]) || (b->width == 2 && col + 1 < cols &&
                                                    !cell_eq(&back[col + 1], &front[col + 1]));
        if (!changed) continue;

        skip_or_move(pen, back, row, col);
        pen_style(pen, b->style);
        str_puts(pen->out, b->text);
        front[col] = *b;
        if (b->width == 2) front[col + 1] = back[col + 1];

        /* Track where the terminal cursor went. After the last column it is in
         * the "pending wrap" state, and the width a terminal gives to wide or
         * composed characters may differ from ours: re-sync with an explicit
         * move in those cases. */
        pen->col += b->width;
        if (pen->col >= cols || !single_narrow(b)) pen->col = -1;
    }
}

void screen_render(Screen *s, Str *out) {
    Pen pen = {.out = out, .row = -1, .col = -1};

    str_puts(out, "\x1b[?2026h\x1b[?25l"); /* begin synchronized update, hide cursor */
    if (s->full) {
        pen_style(&pen, BLANK.style);
        str_puts(out, "\x1b[2J");
        fill_blank(s->front, cells(s->rows, s->cols));
        s->full = false;
    }
    for (int row = 0; row < s->rows; row++) render_row(s, &pen, row);

    pen_move(&pen, s->cur_row, s->cur_col);
    if (s->cur_visible) str_puts(out, "\x1b[?25h");
    str_puts(out, "\x1b[?2026l"); /* end synchronized update */
}
