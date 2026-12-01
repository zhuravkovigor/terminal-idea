#include "editor.h"
#include "layout.h"
#include "term.h"
#include "utf8.h"
#include "util.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum {
    TAB_WIDTH = 4,
    WHEEL_LINES = 3,
    UNDO_PAUSE_MS = 1000,   /* a pause in typing starts a new undo step */
    INDENT_SCAN_LINES = 200 /* lines inspected to guess tabs vs spaces */
};

static const Style STYLE_TEXT = {};
static const Style STYLE_GUTTER = {.fg = COLOR_IDX(243)};
static const Style STYLE_GUTTER_CURRENT = {.fg = COLOR_IDX(252)};
static const Style STYLE_EMPTY = {.fg = COLOR_IDX(238)};
static const Style STYLE_STATUS = {.fg = COLOR_IDX(253), .bg = COLOR_IDX(237)};
static const Style STYLE_STATUS_NAME = {
    .fg = COLOR_IDX(255), .bg = COLOR_IDX(237), .attrs = ATTR_BOLD};
static const Style STYLE_STATUS_MODIFIED = {
    .fg = COLOR_IDX(214), .bg = COLOR_IDX(237), .attrs = ATTR_BOLD};
static const Style STYLE_STATUS_ERROR = {
    .fg = COLOR_IDX(210), .bg = COLOR_IDX(237), .attrs = ATTR_BOLD};
static const Style STYLE_STATUS_HINT = {.fg = COLOR_IDX(234), .bg = COLOR_IDX(110)};

struct Editor {
    Buffer *buf;
    char *path;       /* nullptr for an untitled buffer */
    const char *name; /* shown in the status bar */
    bool is_new;      /* the file does not exist on disk yet */
    bool crlf;        /* Enter inserts "\r\n" */
    bool use_tabs;    /* Tab inserts '\t' instead of spaces */

    size_t cur;   /* cursor: byte offset, always on a glyph boundary */
    int want_col; /* column kept by Up/Down; -1 = use the cursor's */
    size_t top;   /* first visible line */
    int left;     /* first visible column (horizontal scroll) */
    int rows, cols;

    char message[160];
    bool message_error;
    bool quit, quit_armed;
    long long last_edit_ms;
    Str line; /* scratch: text of one line */
};

/* ------------------------------------------------------------------------ */
/* Helpers                                                                   */
/* ------------------------------------------------------------------------ */

static long long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

PRINTF_LIKE(3, 4) static void set_message(Editor *e, bool error, const char *fmt, ...);
static void set_message(Editor *e, bool error, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(e->message, sizeof e->message, fmt, ap);
    va_end(ap);
    e->message_error = error;
}

static int digits(size_t n) { /* 1..20 */
    int d = 1;
    while (n >= 10 && d < 20) {
        n /= 10;
        d++;
    }
    return d;
}

static int append_chunk(const char *data, size_t len, void *ud) {
    str_append(ud, data, len);
    return 0;
}

/* End of a line's text, before its "\n" or "\r\n". */
static size_t line_content_end(const Editor *e, size_t line) {
    size_t start = buffer_line_start(e->buf, line), end = buffer_line_end(e->buf, line);
    if (end > start && end < buffer_length(e->buf)) {
        char c;
        if (buffer_read(e->buf, end - 1, &c, 1) == 1 && c == '\r') end--;
    }
    return end;
}

/* Load a line's text (without the line break) into e->line; returns its start offset. */
static size_t load_line(Editor *e, size_t line) {
    size_t start = buffer_line_start(e->buf, line), end = line_content_end(e, line);
    str_clear(&e->line);
    str_append(&e->line, "", 0); /* make sure data is allocated */
    buffer_for_each_chunk(e->buf, start, end - start, append_chunk, &e->line);
    return start;
}

static size_t cur_line(const Editor *e) {
    return buffer_line_of(e->buf, e->cur);
}

/* Screen column of a buffer position within its line. */
static int col_at(Editor *e, size_t pos) {
    size_t start = load_line(e, buffer_line_of(e->buf, pos));
    return layout_col_of(e->line.data, e->line.len, pos - start, TAB_WIDTH);
}

static int text_rows(const Editor *e) {
    return e->rows > 1 ? e->rows - 1 : 1; /* the last row is the status bar */
}

static int gutter_width(const Editor *e) {
    return digits(buffer_line_count(e->buf)) + 2; /* " 123 " */
}

static int text_cols(const Editor *e) {
    int w = e->cols - gutter_width(e);
    return w > 1 ? w : 1;
}

static size_t max_top(const Editor *e) {
    size_t lines = buffer_line_count(e->buf), rows = (size_t)text_rows(e);
    return lines > rows ? lines - rows : 0;
}

static void scroll_by(Editor *e, long delta) {
    if (delta < 0)
        e->top = e->top > (size_t)-delta ? e->top - (size_t)-delta : 0;
    else
        e->top += (size_t)delta;
    if (e->top > max_top(e)) e->top = max_top(e);
}

/* Keep the cursor inside the buffer and off the '\r' of a CRLF line break. */
static void clamp_cursor(Editor *e) {
    size_t len = buffer_length(e->buf);
    if (e->cur > len) e->cur = len;
    size_t end = line_content_end(e, cur_line(e));
    if (e->cur > end) e->cur = end;
}

static void ensure_visible(Editor *e) {
    size_t line = cur_line(e), rows = (size_t)text_rows(e);
    if (line < e->top)
        e->top = line;
    else if (line >= e->top + rows)
        e->top = line - rows + 1;

    int col = col_at(e, e->cur), width = text_cols(e);
    if (col < e->left)
        e->left = col;
    else if (col >= e->left + width)
        e->left = col - width + 1;
}

/* ------------------------------------------------------------------------ */
/* Cursor movement                                                           */
/* ------------------------------------------------------------------------ */

static void move_to(Editor *e, size_t pos) {
    e->cur = pos;
    e->want_col = -1;
    clamp_cursor(e);
}

static void move_left(Editor *e) {
    size_t line = cur_line(e), start = load_line(e, line);
    if (e->cur == start) {
        if (line > 0) move_to(e, line_content_end(e, line - 1));
        return;
    }
    move_to(e, start + layout_prev_boundary(e->line.data, e->line.len, e->cur - start));
}

static void move_right(Editor *e) {
    size_t line = cur_line(e), start = load_line(e, line);
    if (e->cur - start >= e->line.len) {
        if (line + 1 < buffer_line_count(e->buf)) move_to(e, buffer_line_start(e->buf, line + 1));
        return;
    }
    move_to(e, start + layout_next_boundary(e->line.data, e->line.len, e->cur - start));
}

static void move_vertical(Editor *e, long delta) {
    size_t line = cur_line(e), count = buffer_line_count(e->buf), target;
    if (delta < 0) {
        if (line == 0) { /* Up on the first line: go to its start */
            move_to(e, 0);
            return;
        }
        target = line > (size_t)-delta ? line - (size_t)-delta : 0;
    } else {
        if (line + 1 >= count) { /* Down on the last line: go to its end */
            move_to(e, line_content_end(e, line));
            return;
        }
        target = line + (size_t)delta < count ? line + (size_t)delta : count - 1;
    }
    if (e->want_col < 0) e->want_col = col_at(e, e->cur); /* kept across Up/Down */
    size_t start = load_line(e, target);
    e->cur = start + layout_byte_at(e->line.data, e->line.len, e->want_col, TAB_WIDTH);
}

/* Home goes to the first non-blank character, pressed again to column 0. */
static void move_home(Editor *e) {
    size_t start = load_line(e, cur_line(e)), indent = 0;
    while (indent < e->line.len && (e->line.data[indent] == ' ' || e->line.data[indent] == '\t'))
        indent++;
    move_to(e, e->cur == start + indent ? start : start + indent);
}

static void move_end(Editor *e) {
    move_to(e, line_content_end(e, cur_line(e)));
}

/* Ctrl+Left / Ctrl+Right target; crosses line breaks. */
static size_t word_target(Editor *e, bool right) {
    size_t line = cur_line(e), start = load_line(e, line), off = e->cur - start;
    if (right) {
        if (off >= e->line.len)
            return line + 1 < buffer_line_count(e->buf) ? buffer_line_start(e->buf, line + 1)
                                                        : e->cur;
        return start + layout_word_right(e->line.data, e->line.len, off);
    }
    if (off == 0) return line > 0 ? line_content_end(e, line - 1) : 0;
    return start + layout_word_left(e->line.data, e->line.len, off);
}

/* ------------------------------------------------------------------------ */
/* Editing                                                                   */
/* ------------------------------------------------------------------------ */

static void before_edit(Editor *e) {
    long long now = now_ms();
    if (now - e->last_edit_ms > UNDO_PAUSE_MS) buffer_undo_break(e->buf);
    e->last_edit_ms = now;
}

static void insert(Editor *e, const char *s, size_t n) {
    if (n == 0) return;
    buffer_insert(e->buf, e->cur, s, n);
    e->cur += n;
    e->want_col = -1;
}

static void erase(Editor *e, size_t from, size_t to) {
    if (to > from) buffer_delete(e->buf, from, to - from);
    e->cur = from;
    e->want_col = -1;
}

static void backspace(Editor *e) {
    if (e->cur == 0) return;
    size_t line = cur_line(e), start = load_line(e, line), off = e->cur - start;
    if (off == 0) { /* join with the previous line */
        erase(e, line_content_end(e, line - 1), start);
        return;
    }
    /* In space indentation, go back to the previous tab stop. */
    bool only_spaces = !e->use_tabs;
    for (size_t i = 0; i < off && only_spaces; i++) only_spaces = e->line.data[i] == ' ';
    if (only_spaces) {
        size_t n = off % (size_t)TAB_WIDTH ? off % (size_t)TAB_WIDTH : (size_t)TAB_WIDTH;
        erase(e, e->cur - n, e->cur);
        return;
    }
    erase(e, start + layout_prev_boundary(e->line.data, e->line.len, off), e->cur);
}

static void delete_forward(Editor *e) {
    size_t line = cur_line(e), start = load_line(e, line), off = e->cur - start;
    if (off >= e->line.len) { /* join with the next line */
        if (line + 1 < buffer_line_count(e->buf))
            erase(e, e->cur, buffer_line_start(e->buf, line + 1));
        return;
    }
    erase(e, e->cur, start + layout_next_boundary(e->line.data, e->line.len, off));
}

/* Enter keeps the indentation of the current line. */
static void newline(Editor *e) {
    size_t start = load_line(e, cur_line(e)), off = e->cur - start, indent = 0;
    while (indent < off && (e->line.data[indent] == ' ' || e->line.data[indent] == '\t')) indent++;
    Str s = {};
    str_puts(&s, e->crlf ? "\r\n" : "\n");
    str_append(&s, e->line.data, indent);
    insert(e, s.data, s.len);
    str_free(&s);
}

static void indent(Editor *e) {
    if (e->use_tabs) {
        insert(e, "\t", 1);
        return;
    }
    int n = TAB_WIDTH - col_at(e, e->cur) % TAB_WIDTH;
    insert(e, "        ", (size_t)n);
}

static void outdent(Editor *e) {
    size_t start = load_line(e, cur_line(e)), n = 0;
    if (e->line.len > 0 && e->line.data[0] == '\t')
        n = 1;
    else
        while (n < (size_t)TAB_WIDTH && n < e->line.len && e->line.data[n] == ' ') n++;
    if (n == 0) return;
    size_t cur = e->cur;
    buffer_delete(e->buf, start, n);
    e->cur = cur >= start + n ? cur - n : start;
    e->want_col = -1;
}

static void type_char(Editor *e, uint32_t cp) {
    char u[4];
    insert(e, u, utf8_encode(cp, u));
}

/* Pasted text is one undo step; line breaks follow the file's style. */
static void paste(Editor *e, const char *text, size_t len) {
    Str s = {};
    size_t from = 0;
    for (size_t i = 0; i < len; i++) {
        if (text[i] == '\n' && e->crlf) {
            str_append(&s, text + from, i - from);
            str_puts(&s, "\r\n");
            from = i + 1;
        }
    }
    str_append(&s, text + from, len - from);
    buffer_undo_break(e->buf);
    insert(e, s.data, s.len);
    buffer_undo_break(e->buf);
    str_free(&s);
}

/* ------------------------------------------------------------------------ */
/* Commands                                                                  */
/* ------------------------------------------------------------------------ */

static void save(Editor *e) {
    if (!e->path) {
        set_message(e, true, "No file name: start ted with a path to save");
        return;
    }
    if (buffer_save_file(e->buf, e->path) < 0) {
        set_message(e, true, "Could not save %s: %s", e->name, strerror(errno));
        return;
    }
    e->is_new = false;
    set_message(e, false, "Saved %s (%zu bytes)", e->name, buffer_length(e->buf));
}

static void request_quit(Editor *e) {
    if (!buffer_is_modified(e->buf) || e->quit_armed) {
        e->quit = true;
        return;
    }
    e->quit_armed = true;
    set_message(e, true, "Unsaved changes! Ctrl+S saves, Ctrl+Q again quits without saving");
}

static void undo(Editor *e, bool redo) {
    size_t at;
    if (!(redo ? buffer_redo(e->buf, &at) : buffer_undo(e->buf, &at))) {
        set_message(e, false, redo ? "Nothing to redo" : "Nothing to undo");
        return;
    }
    move_to(e, at);
}

static void handle_key(Editor *e, uint32_t key, unsigned mods) {
    bool ctrl = mods & MOD_CTRL, alt = mods & MOD_ALT, shift = mods & MOD_SHIFT;

    if (key == 'q' && ctrl && !alt) {
        request_quit(e);
        return;
    }
    e->quit_armed = false;

    if (ctrl && !alt) {
        switch (key) {
        case 's': save(e); return;
        case 'z': undo(e, shift); return;
        case 'y': undo(e, true); return;
        case 'h': /* many terminals send Ctrl+Backspace as Ctrl+H */
            before_edit(e);
            erase(e, word_target(e, false), e->cur);
            return;
        default: break;
        }
    }

    long page = text_rows(e) > 1 ? text_rows(e) - 1 : 1;
    bool moved = true;
    switch (key) {
    case KEY_LEFT:
        if (ctrl || alt)
            move_to(e, word_target(e, false));
        else
            move_left(e);
        break;
    case KEY_RIGHT:
        if (ctrl || alt)
            move_to(e, word_target(e, true));
        else
            move_right(e);
        break;
    case KEY_UP: move_vertical(e, -1); break;
    case KEY_DOWN: move_vertical(e, 1); break;
    case KEY_PAGE_UP:
        scroll_by(e, -page);
        move_vertical(e, -page);
        break;
    case KEY_PAGE_DOWN:
        scroll_by(e, page);
        move_vertical(e, page);
        break;
    case KEY_HOME:
        if (ctrl)
            move_to(e, 0);
        else
            move_home(e);
        break;
    case KEY_END:
        if (ctrl)
            move_to(e, buffer_length(e->buf));
        else
            move_end(e);
        break;
    default: moved = false; break;
    }
    if (moved) {
        buffer_undo_break(e->buf); /* typing after a jump is a new undo step */
        return;
    }

    switch (key) {
    case KEY_BACKSPACE:
        before_edit(e);
        if (ctrl || alt)
            erase(e, word_target(e, false), e->cur);
        else
            backspace(e);
        break;
    case KEY_DELETE:
        before_edit(e);
        if (ctrl || alt)
            erase(e, e->cur, word_target(e, true));
        else
            delete_forward(e);
        break;
    case KEY_ENTER:
        before_edit(e);
        newline(e);
        break;
    case KEY_TAB:
        before_edit(e);
        if (shift)
            outdent(e);
        else
            indent(e);
        break;
    default:
        if (key >= 0x20 && key < KEY_SPECIAL && key != 0x7F &&
            !(mods & (MOD_CTRL | MOD_ALT | MOD_SUPER))) {
            before_edit(e);
            type_char(e, key);
        }
        break;
    }
}

static void handle_mouse(Editor *e, const InputEvent *ev, bool *follow) {
    if (ev->mouse.button == MOUSE_WHEEL_UP || ev->mouse.button == MOUSE_WHEEL_DOWN) {
        scroll_by(e, ev->mouse.button == MOUSE_WHEEL_UP ? -WHEEL_LINES : WHEEL_LINES);
        *follow = false; /* scrolling the view does not move the cursor */
        return;
    }
    if (ev->mouse.button != MOUSE_LEFT || ev->mouse.y >= text_rows(e)) return;
    if (ev->mouse.action != MOUSE_PRESS && ev->mouse.action != MOUSE_DRAG) return;

    size_t line = e->top + (size_t)ev->mouse.y, count = buffer_line_count(e->buf);
    if (line >= count) line = count - 1;
    int col = ev->mouse.x - gutter_width(e) + e->left;
    size_t start = load_line(e, line);
    move_to(e, start + layout_byte_at(e->line.data, e->line.len, col < 0 ? 0 : col, TAB_WIDTH));
    buffer_undo_break(e->buf);
}

void editor_handle(Editor *e, const InputEvent *ev) {
    bool follow = true;
    switch (ev->type) {
    case EV_KEY:
        e->message[0] = '\0';
        handle_key(e, ev->key, ev->mods);
        break;
    case EV_PASTE:
        e->message[0] = '\0';
        e->quit_armed = false;
        paste(e, ev->text, ev->text_len);
        break;
    case EV_MOUSE: handle_mouse(e, ev, &follow); break;
    case EV_RESIZE: break;
    case EV_FOCUS:
    case EV_UNKNOWN:
    case EV_NONE: follow = false; break;
    }
    clamp_cursor(e);
    if (follow) ensure_visible(e);
}

/* ------------------------------------------------------------------------ */
/* Drawing                                                                   */
/* ------------------------------------------------------------------------ */

/* Draw a line's visible part: columns [left, left + width) at screen column x0. */
static void draw_line(Editor *e, Screen *s, int row, int x0, int width, size_t line) {
    load_line(e, line);
    size_t pos = 0;
    int col = 0;
    Glyph g;
    int right = e->left + width;
    while (layout_next(e->line.data, e->line.len, &pos, &col, TAB_WIDTH, &g)) {
        if (g.col + g.width <= e->left) continue;
        if (g.col >= right) break;
        bool cut = g.col < e->left || g.col + g.width > right; /* a wide glyph cut by an edge */
        if (g.tab || cut) continue; /* blank cells: the screen is already cleared */
        screen_put(s, row, x0 + g.col - e->left, e->line.data + g.start, g.len, STYLE_TEXT);
    }
}

static void draw_status(Editor *e, Screen *s) {
    int row = screen_rows(s) - 1, cols = screen_cols(s);
    screen_fill(s, row, 0, cols, STYLE_STATUS);

    int col = screen_put(s, row, 1, e->name, strlen(e->name), STYLE_STATUS_NAME);
    if (buffer_is_modified(e->buf))
        col = screen_put(s, row, col, " ●", strlen(" ●"), STYLE_STATUS_MODIFIED);
    if (e->message[0]) {
        col = screen_put(s, row, col + 2, e->message, strlen(e->message),
                         e->message_error ? STYLE_STATUS_ERROR : STYLE_STATUS);
    } else if (e->is_new) {
        col = screen_put(s, row, col, "  [new file]", strlen("  [new file]"), STYLE_STATUS);
    }

    /* Right part: cursor position, then the key hint if there is room for it.
     * It wins over the left part, which is cut with an ellipsis. */
    char pos[64];
    int n = snprintf(pos, sizeof pos, "  Ln %zu, Col %d ", cur_line(e) + 1, col_at(e, e->cur) + 1);
    if (n <= 0) return;
    const char *hint = " Ctrl+S save  Ctrl+Q quit ";
    int hint_len = (int)strlen(hint);
    /* The hint is the least important part: drop it before cutting anything else. */
    if (cols - n - hint_len < cols / 3 || col > cols - n - hint_len) hint_len = 0;
    int right_col = cols - hint_len - n;
    if (right_col <= 1) return;
    if (col > right_col) screen_put(s, row, right_col - 1, "…", strlen("…"), STYLE_STATUS);
    screen_put(s, row, right_col, pos, (size_t)n, STYLE_STATUS);
    if (hint_len) screen_put(s, row, cols - hint_len, hint, (size_t)hint_len, STYLE_STATUS_HINT);
}

void editor_draw(Editor *e, Screen *s) {
    screen_clear(s);
    size_t lines = buffer_line_count(e->buf), current = cur_line(e);
    int number_width = digits(lines), x0 = gutter_width(e), width = text_cols(e);

    for (int r = 0; r < screen_rows(s) - 1; r++) {
        size_t line = e->top + (size_t)r;
        if (line >= lines) {
            screen_put(s, r, number_width, "~", 1, STYLE_EMPTY);
            continue;
        }
        char num[32];
        int w = number_width < 1 ? 1 : number_width > 20 ? 20 : number_width; /* for the compiler */
        int n = snprintf(num, sizeof num, "%*zu", w, line + 1);
        if (n > 0)
            screen_put(s, r, 1, num, (size_t)n,
                       line == current ? STYLE_GUTTER_CURRENT : STYLE_GUTTER);
        draw_line(e, s, r, x0, width, line);
    }
    draw_status(e, s);

    int row = (int)(current - e->top), col = x0 + col_at(e, e->cur) - e->left;
    bool visible = current >= e->top && row < text_rows(e) && col >= x0 && col < screen_cols(s);
    screen_set_cursor(s, visible ? row : 0, visible ? col : 0, visible);
}

/* ------------------------------------------------------------------------ */
/* Lifecycle                                                                 */
/* ------------------------------------------------------------------------ */

static const char *base_name(const char *path) {
    const char *slash = strrchr(path, '/');
    return slash && slash[1] ? slash + 1 : path;
}

/* Guess line endings and tabs-vs-spaces from the file itself. */
static void detect_style(Editor *e) {
    size_t lines = buffer_line_count(e->buf);
    e->crlf = lines > 1 && line_content_end(e, 0) < buffer_line_end(e->buf, 0);

    size_t tabs = 0, spaces = 0;
    for (size_t l = 0; l < lines && l < INDENT_SCAN_LINES; l++) {
        char c[2];
        size_t n = buffer_read(e->buf, buffer_line_start(e->buf, l), c, 2);
        if (n >= 1 && c[0] == '\t') tabs++;
        if (n == 2 && c[0] == ' ' && c[1] == ' ') spaces++;
    }
    const char *name = e->name;
    size_t len = strlen(name);
    bool makefile = strcmp(name, "Makefile") == 0 || strcmp(name, "makefile") == 0 ||
                    strcmp(name, "GNUmakefile") == 0 ||
                    (len > 3 && strcmp(name + len - 3, ".mk") == 0);
    e->use_tabs = makefile || tabs > spaces;
}

static Editor *editor_alloc(const char *path, Buffer *buf, bool is_new) {
    Editor *e = xmalloc(sizeof *e);
    *e = (Editor){.buf = buf, .is_new = is_new, .want_col = -1, .rows = 24, .cols = 80};
    if (path) {
        e->path = xmalloc(strlen(path) + 1);
        strcpy(e->path, path);
        e->name = base_name(e->path);
    } else {
        e->name = "[untitled]";
    }
    detect_style(e);
    return e;
}

Editor *editor_open(const char *path) {
    Buffer *buf = path ? buffer_load_file(path) : nullptr;
    bool is_new = false;
    if (!buf) {
        if (path && errno != ENOENT) return nullptr;
        buf = buffer_new();
        is_new = true;
    }
    return editor_alloc(path, buf, is_new);
}

Editor *editor_new(const char *path, const char *text, size_t len) {
    return editor_alloc(path, buffer_from_mem(text, len), false);
}

void editor_free(Editor *e) {
    if (!e) return;
    buffer_free(e->buf);
    str_free(&e->line);
    free(e->path);
    free(e);
}

void editor_resize(Editor *e, int rows, int cols) {
    e->rows = rows;
    e->cols = cols;
    if (e->top > max_top(e)) e->top = max_top(e);
    ensure_visible(e);
}

bool editor_should_quit(const Editor *e) {
    return e->quit;
}

Buffer *editor_buffer(Editor *e) {
    return e->buf;
}

size_t editor_cursor(const Editor *e) {
    return e->cur;
}

const char *editor_message(const Editor *e) {
    return e->message;
}

/* For end-to-end tests: TED_SCREEN_DUMP=<file> saves the last frame as text. */
static void dump_screen(const Screen *s) {
    const char *path = getenv("TED_SCREEN_DUMP");
    if (!path || !*path) return;
    Str text = {};
    screen_dump(s, &text);
    FILE *f = fopen(path, "w");
    if (f) {
        fwrite(text.data, 1, text.len, f);
        fclose(f);
    }
    str_free(&text);
}

int editor_run(const char *path) {
    Editor *e = editor_open(path);
    if (!e) {
        fprintf(stderr, "ted: %s: %s\n", path, strerror(errno));
        return 1;
    }
    if (term_init() < 0) {
        fprintf(stderr, "ted: needs an interactive terminal\n");
        editor_free(e);
        return 1;
    }
    term_setup(TERM_ALL);
    input_init();

    int rows, cols;
    term_get_size(&rows, &cols);
    Screen *s = screen_new(rows, cols);
    editor_resize(e, rows, cols);
    Str out = {};

    while (!editor_should_quit(e)) {
        editor_draw(e, s);
        screen_render(s, &out);
        if (term_write(out.data, out.len) < 0) break;
        str_clear(&out);

        InputEvent ev;
        int r = input_read(&ev, -1);
        if (r < 0) break; /* terminal gone. TODO: write a recovery file first */
        if (r == 0) continue;
        if (ev.type == EV_RESIZE) {
            term_get_size(&rows, &cols);
            screen_resize(s, rows, cols);
            editor_resize(e, rows, cols);
        }
        if (ev.type == EV_FOCUS && ev.focused) screen_invalidate(s); /* someone drew over us */
        editor_handle(e, &ev);
    }

    input_free();
    term_shutdown();
    dump_screen(s);
    str_free(&out);
    screen_free(s);
    editor_free(e);
    return 0;
}
